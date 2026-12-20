$ErrorActionPreference = 'Stop'
$Tools = Join-Path $PSScriptRoot 'Tools'
. (Join-Path $Tools 'IcdEnvironment.ps1')

# MSBuild owns only these fresh Direct runs. Never scan or clean siblings.
function Remove-TestRun
{
    param([string]$Root)

    if (!(Test-Path -LiteralPath $Root)) { return }
    $Parent = [IO.DirectoryInfo]::new($Root)
    while ($Parent.FullName -ne $YukariPaths.Repository)
    {
        if ($Parent.Attributes -band [IO.FileAttributes]::ReparsePoint)
        {
            throw "Unexpected link: $($Parent.FullName)"
        }
        $Parent = $Parent.Parent
    }
    $Directories = @()
    $Files = @()
    foreach ($Entry in Get-ChildItem -LiteralPath $Root -Force)
    {
        if ($Entry.Attributes -band [IO.FileAttributes]::ReparsePoint)
        {
            throw "Unexpected link: $($Entry.FullName)"
        }
        if (!$Entry.PSIsContainer -and $Entry.Name -ceq 'Results.json')
        {
            $Files += $Entry.FullName
            continue
        }
        if (!$Entry.PSIsContainer -or $Entry.Name -cnotmatch '^Case\d{3}$')
        {
            throw "Unexpected CTS entry: $($Entry.FullName)"
        }
        $Directories += $Entry.FullName
        foreach ($File in Get-ChildItem -LiteralPath $Entry.FullName -Force)
        {
            if ($File.PSIsContainer -or
                ($File.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
                $File.Name -cnotin @('Case.qpa','Process.json',
                    'Process.stdout.txt','Process.stderr.txt',
                    'shadercache.bin'))
            {
                throw "Unexpected CTS entry: $($File.FullName)"
            }
            $Files += $File.FullName
        }
    }
    if ($Files.Count) { Remove-Item -LiteralPath $Files -Force }
    foreach ($Path in $Directories + $Root)
    {
        [IO.Directory]::Delete($Path, $false)
    }
}

function Invoke-CtsBatch
{
    param([string]$Driver, [string[]]$Names)

    $Run = "MSBuild-$Driver-" + [Guid]::NewGuid().ToString('N')
    $Root = Join-Path $YukariPaths.Runs $Run
    if (Test-Path -LiteralPath $Root) { throw "Run already exists: $Root" }
    try
    {
        # Keep the existing loader, QPA, native work and input checks.
        # A failed official case is reported below; setup errors are fatal.
        try
        {
            & (Join-Path $Tools 'TestYukariCts.ps1') @Options `
                -Driver $Driver -Cases $Names -RunName $Run 6>$null
        }
        catch
        {
            if ($_.Exception.Message -notlike 'CTS cases not passed:*')
            {
                throw
            }
        }
        $Report = [IO.File]::ReadAllText((Join-Path $Root 'Results.json')) |
            ConvertFrom-Json
        if ($Report.EntryMode -cne 'Direct' -or $Report.Driver -cne $Driver -or
            $Report.Backend -ne $Options.Backend -or
            $Report.FeatureLevel -cne $Options.FeatureLevel -or
            $Report.DisableDirectCompute -ne $Options.DisableDirectCompute -or
            $Report.Tag -cne $YukariPaths.CtsTag -or
            $Report.Revision -cne $YukariPaths.CtsRevision -or
            ($Report.Cases.Name -join '|') -cne ($Names -join '|'))
        {
            throw "Unexpected CTS run: $Driver"
        }
        $Failed = 0
        foreach ($Case in $Report.Cases)
        {
            if ($Case.Status -ceq 'Pass') { continue }
            ++$Failed
            $Reason = @($Case.AbortReason, $Case.Fatal) + $Case.Errors
            if ($Case.Qpa) { $Reason += $Case.Qpa.Message }
            $Detail = ($Reason | Where-Object { $_ }) -join '; '
            Write-Host ("{0} {1}: {2} (exit {3}) {4}" -f $Driver,
                $Case.Name, $Case.Status, $Case.ExitCode, $Detail)
        }
        if (!$Failed -and $Report.Status -cne 'Passed')
        {
            throw "Incomplete CTS run: $Driver"
        }
        return $Failed
    }
    finally
    {
        Remove-TestRun $Root
    }
}

$Options = @{
    Backend = $env:YUKARI_TEST_BACKEND
    FeatureLevel = $env:YUKARI_TEST_FEATURE_LEVEL
    DisableDirectCompute = $env:YUKARI_TEST_DISABLE_DIRECTCOMPUTE -eq 'true'
    TimeoutSeconds = [int]$env:YUKARI_TEST_TIMEOUT
}
if ($env:YUKARI_TEST_ADAPTER)
{
    $Options.AdapterIndex = [uint32]$env:YUKARI_TEST_ADAPTER
}
$Drivers = if ($env:YUKARI_TEST_DRIVER -eq 'Both')
{
    'Yukari10','Yukari11'
}
else
{
    'Yukari' + $env:YUKARI_TEST_DRIVER.Substring(6)
}
$Cases = if ($env:YUKARI_TEST_SUITE -eq 'Regression')
{
    $Selected = @(& (Join-Path $Tools 'GetYukariCore10.ps1') -List -Regression)
    foreach ($Name in $env:YUKARI_TEST_SMOKE.Split('|'))
    {
        if ($Name -cnotin $Selected) { throw "Missing smoke case: $Name" }
    }
    $Selected
}
elseif ($env:YUKARI_TEST_PREFIX)
{
    if (!(Test-Path -LiteralPath $YukariPaths.PythonExe))
    {
        throw 'TestPrefix requires YukariTests\Tools\PreparePython.ps1.'
    }
    & (Join-Path $Tools 'GetYukariCore10.ps1') -List `
        -Prefix $env:YUKARI_TEST_PREFIX
}
elseif ($env:YUKARI_TEST_CASE)
{
    $env:YUKARI_TEST_CASE
}
elseif ($env:YUKARI_TEST_SMOKE)
{
    $env:YUKARI_TEST_SMOKE.Split('|')
}
$Cases = @($Cases)
if (!$Cases.Count -or !$Cases[0]) { throw 'Empty Vulkan CTS selection.' }
$null = Read-CtsInstallation
$null = Resolve-CtsCaseLists -Cases $Cases
$Inputs = foreach ($Driver in $Drivers)
{
    $Pair = Get-YukariDriverFiles $Driver
    Get-FileHash -LiteralPath $Pair.Library, $Pair.Manifest
}
Write-Host ("{0} Direct FL{1}: {2} cases per driver on {3}" -f
    $YukariPaths.CtsTag, $Options.FeatureLevel, $Cases.Count, $Options.Backend)
if ($Options.DisableDirectCompute) { Write-Host 'DirectCompute disabled.' }
$Total = 0
foreach ($Driver in $Drivers)
{
    $Failed = 0
    # Limit temporary data and report serialization even for large prefixes.
    for ($First = 0; $First -lt $Cases.Count; $First += 32)
    {
        $End = [Math]::Min($First + 32, $Cases.Count)
        $Failed += Invoke-CtsBatch $Driver $Cases[$First..($End - 1)]
        Write-Host ("{0} Vulkan CTS: {1} passed, {2} non-pass, {3}/{4} run" -f
            $Driver, ($End - $Failed), $Failed, $End, $Cases.Count)
    }
    $Total += $Failed
}
foreach ($File in $Inputs)
{
    if ((Get-FileHash -LiteralPath $File.Path).Hash -cne $File.Hash)
    {
        throw "Build output changed during CTS: $($File.Path)"
    }
}
if ($Total) { throw "Vulkan CTS: $Total cases did not pass." }
