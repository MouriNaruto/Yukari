[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$Tools = Join-Path $PSScriptRoot 'Tools'
. (Join-Path $Tools 'IcdEnvironment.ps1')

# Local Test runs all modes. Actions distributes whole modes, never cases.
$Modes = @(& (Join-Path $Tools 'GetTestModes.ps1'))
$Workers = 1
if ($env:YUKARI_TEST_MODE)
{
    if ($env:GITHUB_ACTIONS -cne 'true' -or
        $env:YUKARI_TEST_BACKEND -ne 'warp')
    {
        throw 'Only the Actions matrix can distribute modes.'
    }
    $Modes = @($Modes | Where-Object { $_.Name -ceq $env:YUKARI_TEST_MODE })
    if ($Modes.Count -ne 1) { throw 'Unknown test mode.' }
    $Workers = [Math]::Min(4, [Environment]::ProcessorCount)
}

# Pin the scripts, plan, installations and binaries for the whole run.
$Files = @($PSCommandPath, (Join-Path $PSScriptRoot 'Vulkan10.plan'),
    (Join-Path $YukariPaths.Cts 'Manifest.json'),
    (Join-Path $YukariPaths.Cts 'BuildResults.json'),
    (Join-Path $YukariPaths.Cts 'deqp-vk.exe'),
    (Join-Path $YukariPaths.Python 'Manifest.json'),
    (Join-Path $YukariPaths.Loader 'Manifest.json'), (Get-TestLoader))
$Files += (Get-ChildItem -LiteralPath $Tools -File).FullName
foreach ($Driver in ($Modes.Driver | Sort-Object -Unique))
{
    $Pair = Get-YukariDriverFiles $Driver
    $Files += @($Pair.Library, $Pair.Manifest, $Pair.Original)
}
$Inputs = Get-FileHash -LiteralPath $Files
$Plans = & (Join-Path $Tools 'GetTestPlans.ps1')

function Invoke-TestMode($Mode)
{
    [string[]]$Names = $Plans[$Mode.FeatureLevel]
    $Remaining = [Collections.Generic.HashSet[string]]::new(
        $Names, [StringComparer]::Ordinal)
    if (!$Names.Count -or $Remaining.Count -ne $Names.Count)
    {
        throw 'Empty or duplicate test plan.'
    }
    $Context = [PSCustomObject]@{
        Mode = $Mode
        Pending = [Collections.Concurrent.ConcurrentQueue[string]]::new($Names)
        Results = [Collections.Concurrent.ConcurrentQueue[object]]::new()
    }
    $Task = {
        param($Tools, $Context)
        . (Join-Path $Tools 'TestYukariCts.ps1')
    }
    $Jobs = @()
    $Failed = 0
    $Label = $Mode.Name
    Write-Host ("{0} Direct {1}: {2} cases on {3}, {4} workers" -f
        $YukariPaths.CtsTag, $Label, $Names.Count, $env:YUKARI_TEST_BACKEND,
        $Workers)
    try
    {
        for ($I = 0; $I -lt $Workers; ++$I)
        {
            $Shell = [PowerShell]::Create()
            $Job = @{ Shell = $Shell; Handle = $null }
            $Jobs += $Job
            $null = $Shell.AddScript($Task.ToString())
            $null = $Shell.AddArgument($Tools).AddArgument($Context)
            $Job.Handle = $Shell.BeginInvoke()
        }
        do
        {
            # Check for completion before draining the queue, so even the
            # final result from the last worker must be accounted for.
            $Running = $false
            foreach ($Job in $Jobs)
            {
                if (!$Job.Handle.IsCompleted) { $Running = $true }
            }
            $Case = $null
            while ($Context.Results.TryDequeue([ref]$Case))
            {
                if (!$Remaining.Remove($Case.Name))
                {
                    throw "Unexpected or repeated CTS case: $($Case.Name)"
                }
                if ($Case.Status -cne 'Pass')
                {
                    ++$Failed
                    Write-Host ("{0} {1}: {2} (exit {3}) {4}" -f $Label,
                        $Case.Name, $Case.Status, $Case.ExitCode, $Case.Detail)
                }
                $Done = $Names.Count - $Remaining.Count
                if (!$Remaining.Count -or $Done % 256 -eq 0)
                {
                    Write-Host ("{0}: {1} passed, {2} non-pass, {3}/{4} run" -f
                        $Label, ($Done - $Failed), $Failed, $Done, $Names.Count)
                }
            }
            if ($Running) { Start-Sleep -Milliseconds 250 }
        } while ($Running)
        foreach ($Job in $Jobs)
        {
            $null = $Job.Shell.EndInvoke($Job.Handle)
        }
    }
    finally
    {
        foreach ($Job in $Jobs) { $Job.Shell.Dispose() }
    }
    if ($Remaining.Count -or !$Context.Pending.IsEmpty)
    {
        throw "Incomplete CTS mode: $Label ($($Remaining.Count) missing)"
    }
    return $Failed
}

$Total = 0
foreach ($Mode in $Modes)
{
    $Total += Invoke-TestMode $Mode
    foreach ($File in $Inputs)
    {
        if ((Get-FileHash -LiteralPath $File.Path).Hash -cne $File.Hash)
        {
            throw "Test input changed during execution: $($File.Path)"
        }
    }
    $null = Read-CtsInstallation
    $null = Get-TestLoader
    $null = Test-ToolManifest $YukariPaths.Python -Exact
}
if ($Total) { throw "Vulkan CTS: $Total cases did not pass." }
