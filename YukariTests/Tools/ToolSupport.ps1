Set-StrictMode -Version Latest

$YukariPaths = & {
    $Tests = Split-Path $PSScriptRoot -Parent
    $Repository = Split-Path $Tests -Parent
    $Output = Join-Path $Repository 'Output\Tests'
    $Python = Join-Path $Output 'Python-3.13.17-x64'
    $LoaderRevision = '7d76ff3c3eac272ed37f606e13915b3bd288c30b'
    $CtsRevision = 'bd3cef040530c66b56a7ad0dbb4d853e44588d5b'
    $LoaderId = $LoaderRevision.Substring(0, 12)
    $CtsId = $CtsRevision.Substring(0, 12)
    [pscustomobject]@{
        Repository = $Repository
        Temp = $Output
        Toolchain = Join-Path $Output 'Toolchain'
        Runs = Join-Path $Output 'Runs'
        LoaderBuild = Join-Path $Output "Loader-$LoaderId"
        Loader = Join-Path $Output "Vulkan-Loader-$LoaderId-x64"
        LoaderRevision = $LoaderRevision
        HeadersRevision = 'd277a0a3cda9c682708c93279f0c72cd6b0ae3f3'
        Cts = Join-Path $Output "VK-GL-CTS-$CtsId-x64"
        CtsTag = 'vulkan-cts-1.4.7.2'
        CtsRevision = $CtsRevision
        CtsSubmodule = Join-Path $Tests 'VK-GL-CTS'
        CtsBuild = Join-Path $Output "Cts-$CtsId"
        Python = $Python
        PythonExe = Join-Path $Python 'python.exe'
    }
}

function Get-ToolBuildJobs
{
    return 4
}

function Get-TestBuildTools
{
    $Locator = Join-Path ${env:ProgramFiles(x86)} `
        'Microsoft Visual Studio\Installer\vswhere.exe'
    $Studio = & $Locator -latest -products '*' -property installationPath `
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
            Microsoft.VisualStudio.Component.VC.CMake.Project
    if ($LASTEXITCODE -or !$Studio)
    {
        throw 'Install the Visual Studio x64 C++ and CMake tools.'
    }
    $Root = Join-Path $Studio 'Common7\IDE\CommonExtensions\Microsoft\CMake'
    return [pscustomobject]@{
        Developer = Join-Path $Studio 'Common7\Tools\VsDevCmd.bat'
        CMake = Join-Path $Root 'CMake\bin\cmake.exe'
        Ninja = (Join-Path $Root 'Ninja\ninja.exe').Replace('\', '/')
    }
}

function New-ToolFileRecord
{
    param([string]$Path, [string]$Root, [string]$Base)

    $Path = [IO.Path]::GetFullPath($Path)
    $Prefix = [IO.Path]::GetFullPath($Root).TrimEnd('\') + '\'
    if (!$Path.StartsWith($Prefix, [StringComparison]::OrdinalIgnoreCase))
    {
        throw "File outside $Base root: $Path"
    }
    return [ordered]@{
        Base = $Base
        Path = $Path.Substring($Prefix.Length)
        Sha256 = (Get-FileHash -LiteralPath $Path).Hash
    }
}

function Assert-ToolSpace
{
    param(
        [string[]]$Paths,
        [long]$MinimumFreeBytes = 2GB
    )

    foreach ($Path in $Paths)
    {
        $Drive = New-Object IO.DriveInfo([IO.Path]::GetPathRoot($Path))
        if ($Drive.AvailableFreeSpace -lt $MinimumFreeBytes)
        {
            throw "Insufficient free space on $($Drive.Name)."
        }
    }
}

function Get-ToolArchive
{
    param(
        [string]$Path,
        [string]$Uri,
        [string]$Sha256,
        [switch]$Download
    )

    if (-not (Test-Path -LiteralPath $Path))
    {
        if (-not $Download)
        {
            throw "Archive absent; explicit -Download required: $Path"
        }
        New-Item -ItemType Directory -Force (
            Split-Path $Path -Parent) | Out-Null
        $Server = [Uri]::new($Uri).Host
        Write-Host "Downloading $(Split-Path $Path -Leaf) from $Server."
        Invoke-WebRequest -UseBasicParsing -Uri $Uri -OutFile $Path `
            -TimeoutSec 120
    }
    $Actual = (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
    if ($Actual -ne $Sha256)
    {
        throw "Archive SHA-256 mismatch: $Path (expected $Sha256, got $Actual)"
    }
}

function Expand-ToolArchive
{
    param(
        [string]$ArchivePath,
        [string]$Directory
    )

    $Directory = [IO.Path]::GetFullPath($Directory).TrimEnd('\')
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $Archive = [IO.Compression.ZipFile]::OpenRead($ArchivePath)
    try
    {
        foreach ($Entry in $Archive.Entries)
        {
            if (-not $Entry.Name)
            {
                continue
            }
            $Path = [IO.Path]::GetFullPath(
                (Join-Path $Directory $Entry.FullName))
            if (-not $Path.StartsWith($Directory + '\',
                    [StringComparison]::OrdinalIgnoreCase))
            {
                throw 'Archive path escapes its destination.'
            }
            New-Item -ItemType Directory -Force (
                Split-Path $Path -Parent) | Out-Null
            [IO.Compression.ZipFileExtensions]::ExtractToFile(
                $Entry, $Path, $true)
        }
    }
    finally
    {
        $Archive.Dispose()
    }
}

function Invoke-ToolProcess
{
    param(
        [string]$Executable,
        [string]$Arguments,
        [string]$WorkingDirectory,
        [string]$LogPrefix,
        [int]$ExpectedExitCode = 0,
        [int]$TimeoutSeconds = 60,
        [long]$MinimumFreeBytes = 0,
        [hashtable]$Environment = @{},
        [Text.Encoding]$OutputEncoding = $null,
        [switch]$RecordMemory
    )

    New-Item -ItemType Directory -Force (
        Split-Path $LogPrefix -Parent) | Out-Null
    Assert-ToolSpace -Paths @($WorkingDirectory) `
        -MinimumFreeBytes $MinimumFreeBytes
    $Drive = New-Object IO.DriveInfo(
        [IO.Path]::GetPathRoot($WorkingDirectory))
    $LowestFreeBytes = $Drive.AvailableFreeSpace
    $Process = New-Object Diagnostics.Process
    $Process.StartInfo.FileName = $Executable
    $Process.StartInfo.Arguments = $Arguments
    $Process.StartInfo.WorkingDirectory = $WorkingDirectory
    $Process.StartInfo.UseShellExecute = $false
    $Process.StartInfo.CreateNoWindow = $true
    $Process.StartInfo.RedirectStandardOutput = $true
    $Process.StartInfo.RedirectStandardError = $true
    if ($null -eq $OutputEncoding -and $Environment['YUKARI_DEBUG'] -eq '1')
    {
        # ICD module paths are UTF-8, regardless of the console code page.
        $OutputEncoding = [Text.Encoding]::UTF8
    }
    if ($null -ne $OutputEncoding)
    {
        $Process.StartInfo.StandardOutputEncoding = $OutputEncoding
        $Process.StartInfo.StandardErrorEncoding = $OutputEncoding
    }
    foreach ($Name in $Environment.Keys)
    {
        $Process.StartInfo.EnvironmentVariables[$Name] = $Environment[$Name]
    }
    $Timer = [Diagnostics.Stopwatch]::StartNew()
    $Started = $false
    $AbortReason = ''
    $MemorySamples = 0
    $MaximumSampledPrivateBytes = 0L
    $ObservedPeakWorkingSetBytes = 0L
    $ObservedPeakPagedBytes = 0L
    $MemorySamplingError = ''
    try
    {
        $Started = $Process.Start()
        if (-not $Started)
        {
            throw "Cannot start $Executable."
        }
        $OutputTask = $Process.StandardOutput.ReadToEndAsync()
        $ErrorTask = $Process.StandardError.ReadToEndAsync()
        while (-not $Process.WaitForExit(1000))
        {
            if ($RecordMemory -and -not $MemorySamplingError)
            {
                try
                {
                    $Process.Refresh()
                    $MaximumSampledPrivateBytes = [Math]::Max(
                        $MaximumSampledPrivateBytes, $Process.PrivateMemorySize64)
                    $ObservedPeakWorkingSetBytes = [Math]::Max(
                        $ObservedPeakWorkingSetBytes, $Process.PeakWorkingSet64)
                    $ObservedPeakPagedBytes = [Math]::Max(
                        $ObservedPeakPagedBytes, $Process.PeakPagedMemorySize64)
                    ++$MemorySamples
                }
                catch
                {
                    if (-not $Process.HasExited)
                    {
                        $MemorySamplingError = $_.Exception.Message
                    }
                }
            }
            $FreeBytes = $Drive.AvailableFreeSpace
            $LowestFreeBytes = [Math]::Min($LowestFreeBytes, $FreeBytes)
            if ($FreeBytes -lt $MinimumFreeBytes)
            {
                $AbortReason = 'Insufficient disk space during execution.'
                break
            }
            if ($Timer.Elapsed.TotalSeconds -ge $TimeoutSeconds)
            {
                $AbortReason = "Timed out after $TimeoutSeconds seconds."
                break
            }
        }
        if ($AbortReason -and -not $Process.HasExited)
        {
            & "$env:SystemRoot\System32\taskkill.exe" /PID $Process.Id /T /F |
                Out-Null
        }
        $Process.WaitForExit()
        $OutputTask.GetAwaiter().GetResult() | Set-Content -Encoding UTF8 `
            -LiteralPath ($LogPrefix + '.stdout.txt')
        $ErrorTask.GetAwaiter().GetResult() | Set-Content -Encoding UTF8 `
            -LiteralPath ($LogPrefix + '.stderr.txt')
        $Result = [ordered]@{
            Executable = $Executable
            Arguments = $Arguments
            ExitCode = $Process.ExitCode
            ExpectedExitCode = $ExpectedExitCode
            Seconds = $Timer.Elapsed.TotalSeconds
            LowestSampledFreeBytes = $LowestFreeBytes
            AbortReason = $AbortReason
        }
        if ($RecordMemory)
        {
            $Result['MemorySamples'] = $MemorySamples
            $Result['MaximumSampledPrivateBytes'] = $MaximumSampledPrivateBytes
            $Result['ObservedPeakWorkingSetBytes'] = $ObservedPeakWorkingSetBytes
            $Result['ObservedPeakPagedBytes'] = $ObservedPeakPagedBytes
            $Result['MemorySamplingError'] = $MemorySamplingError
            $Result['MemoryMetricScope'] =
                'Root process, one-second observations; not process-tree/native GPU budget'
        }
        $Result | ConvertTo-Json | Set-Content -Encoding UTF8 `
            -LiteralPath ($LogPrefix + '.json')
        if ($AbortReason -or $Process.ExitCode -ne $ExpectedExitCode)
        {
            # Build tools redirect diagnostics to either stream. Do not
            # print raw loader traces for individual CTS cases.
            if ($Environment['YUKARI_DEBUG'] -ne '1')
            {
                foreach ($Stream in 'stdout','stderr')
                {
                    $Path = "$LogPrefix.$Stream.txt"
                    Get-Content -LiteralPath $Path -Encoding UTF8 -Tail 32 |
                        ForEach-Object {
                            $Length = [Math]::Min(512, $_.Length)
                            Write-Host "${Stream}: $($_.Substring(0, $Length))"
                        }
                }
            }
            $Tool = Split-Path $Executable -Leaf
            $Phase = Split-Path $LogPrefix -Leaf
            throw "$Phase failed: $Tool exit=$($Process.ExitCode) $AbortReason"
        }
        Write-Host "$(Split-Path $LogPrefix -Leaf) exit=$($Process.ExitCode)"
        return [pscustomobject]$Result
    }
    finally
    {
        if ($Started -and -not $Process.HasExited)
        {
            & "$env:SystemRoot\System32\taskkill.exe" /PID $Process.Id /T /F |
                Out-Null
            $Process.WaitForExit()
        }
        $Process.Dispose()
    }
}

function Publish-ToolDirectory
{
    param([string]$Stage, [string]$Destination)

    New-Item -ItemType Directory -Force (Split-Path $Destination) | Out-Null
    for ($Attempt = 0; ; ++$Attempt)
    {
        try
        {
            [IO.Directory]::Move($Stage, $Destination)
            return
        }
        catch
        {
            $Code = $_.Exception.GetBaseException().HResult -band 0xffff
            if ($Code -notin 5, 32 -or $Attempt -ge 20 -or
                (Test-Path -LiteralPath $Destination))
            {
                throw
            }
            Start-Sleep -Milliseconds 250
        }
    }
}

function Get-CMakeRefreshOption
{
    param([string]$BuildDirectory)

    $Cache = Join-Path $BuildDirectory 'CMakeCache.txt'
    if (Test-Path -LiteralPath $Cache)
    {
        $Current = [IO.Path]::GetFullPath($BuildDirectory).Replace('\', '/')
        $Entry = 'CMAKE_CACHEFILE_DIR:INTERNAL=' + $Current
        if ([IO.File]::ReadAllLines($Cache) -notcontains $Entry)
        {
            return '--fresh'
        }
    }
    return ''
}

function Write-ToolManifest
{
    param(
        [string]$Directory,
        [Collections.IDictionary]$Metadata
    )

    $Path = Join-Path $Directory 'Manifest.json'
    $Files = Get-ChildItem -LiteralPath $Directory -File -Recurse -Force |
        Where-Object { $_.FullName -ne $Path } | Sort-Object FullName
    $Metadata['Files'] = @(foreach ($File in $Files)
    {
        [ordered]@{
            Path = $File.FullName.Substring($Directory.Length + 1)
            Bytes = $File.Length
            Sha256 = (Get-FileHash -LiteralPath $File.FullName -Algorithm SHA256).Hash
        }
    })
    $Metadata | ConvertTo-Json -Depth 8 |
        Set-Content -LiteralPath $Path -Encoding UTF8
}

function Test-ToolManifest
{
    param([string]$Directory, [switch]$Exact)

    $Manifest = [IO.File]::ReadAllText(
        (Join-Path $Directory 'Manifest.json')) | ConvertFrom-Json
    if (@($Manifest.Files).Count -eq 0)
    {
        throw 'Empty tool manifest.'
    }
    if ($Exact)
    {
        $Expected = @{}
        foreach ($File in Get-ChildItem -LiteralPath $Directory -File -Recurse -Force)
        {
            $Expected[$File.FullName] = $true
        }
        $Expected.Remove((Join-Path $Directory 'Manifest.json'))
    }
    foreach ($File in $Manifest.Files)
    {
        $Path = [IO.Path]::GetFullPath((Join-Path $Directory $File.Path))
        if ([IO.Path]::IsPathRooted($File.Path) -or
            -not $Path.StartsWith($Directory.TrimEnd('\') + '\',
                [StringComparison]::OrdinalIgnoreCase))
        {
            throw 'Manifest path escapes its directory.'
        }
        if ($Exact)
        {
            if (!$Expected.ContainsKey($Path))
            {
                throw "Missing or duplicate retained file: $Path"
            }
            $Expected.Remove($Path)
        }
        if ((Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -ne $File.Sha256)
        {
            throw "Retained file SHA-256 mismatch: $Path"
        }
    }
    if ($Exact -and $Expected.Count)
    {
        throw "Unlisted file in retained tool directory: $Directory"
    }
    return $Manifest
}

function Read-CtsInstallation
{
    param([string]$Directory = $YukariPaths.Cts)

    $Manifest = Test-ToolManifest $Directory -Exact
    $Build = [IO.File]::ReadAllText((Join-Path $Directory 'BuildResults.json')) |
        ConvertFrom-Json
    if ($Build.Status -ne 'Built' -or $Build.Tag -cne $YukariPaths.CtsTag -or
        $Build.Revision -cne $YukariPaths.CtsRevision -or
        $Manifest.Tag -cne $Build.Tag -or
        $Manifest.Revision -cne $Build.Revision -or $Manifest.VideoTests -or
        $Manifest.BinarySha256 -ne $Build.BinarySha256 -or
        (Get-FileHash -LiteralPath (Join-Path $Directory 'deqp-vk.exe')).Hash -ne
            $Build.BinarySha256 -or
        $Manifest.DataDirectories -notcontains 'vulkan' -or
        $Manifest.DataDirectories -notcontains 'vk-default')
    {
        throw 'Expected the pinned Khronos deqp-vk installation.'
    }
    foreach ($Name in $Manifest.DataDirectories)
    {
        if (!($Manifest.Files.Path -like "$Name\*"))
        {
            throw "Missing installed CTS data: $Name"
        }
    }
    return $Build
}
