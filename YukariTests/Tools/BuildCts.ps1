[CmdletBinding()]
param(
    [switch]$Download,
    [switch]$InstallOnly,
    [ValidateRange(60, 21600)]
    [int]$TimeoutSeconds = 10800,
    [ValidateRange(1, 64)][int]$Jobs
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'ToolSupport.ps1')
if (!$PSBoundParameters.ContainsKey('Jobs'))
{
    $Jobs = Get-ToolBuildJobs
}
$Root = $YukariPaths.CtsBuild
$Source = Join-Path $Root 'Source'
$Build = Join-Path $Root 'Build'
$Logs = Join-Path $Root 'Logs'
$Revision = $YukariPaths.CtsRevision
$ReportPath = Join-Path $Root 'BuildResults.json'
$DestinationRoot = $YukariPaths.Cts
if ($InstallOnly -and $Download)
{
    throw 'InstallOnly is offline; do not specify Download.'
}
if (Test-Path -LiteralPath $DestinationRoot)
{
    Read-CtsInstallation | Out-Null
    Write-Host "Reusing verified Khronos CTS: $DestinationRoot"
    return
}
Assert-ToolSpace -Paths $Root
Test-ToolManifest $YukariPaths.Python | Out-Null
New-Item -ItemType Directory -Force $Logs | Out-Null
$Git = (Get-Command git.exe).Source
$Environment = @{TEMP=$Logs; TMP=$Logs; GIT_TERMINAL_PROMPT='0'}

function Confirm-Checkout
{
    param([string]$Project, [string]$Commit, [string]$Directory,
        [string]$LocalSource)

    $Path = Join-Path $Root $Directory
    if (!(Test-Path -LiteralPath $Path))
    {
        if ($LocalSource)
        {
            $Origin = '--no-local "' + $LocalSource + '"'
        }
        elseif ($Download)
        {
            $Origin = "https://github.com/$Project.git"
        }
        else
        {
            throw "Missing $Project checkout; explicit -Download required."
        }
        Write-Host "Checking out $Project at $Commit."
        $Options = 'clone -c core.longpaths=true -c core.autocrlf=false ' +
            "--depth 1 --no-tags --revision=$Commit $Origin $Directory"
        Invoke-ToolProcess -Executable $Git -Arguments $Options `
            -WorkingDirectory $Root -MinimumFreeBytes 2GB -TimeoutSeconds 900 `
            -Environment $Environment -LogPrefix (Join-Path $Logs (
                'Fetch-' + ($Project -split '/')[-1])) | Out-Null
    }
    if (!(Test-Path -LiteralPath (Join-Path $Path '.git')) -or
        (& $Git -C $Path rev-parse HEAD) -ne $Commit -or $LASTEXITCODE)
    {
        throw "Unexpected $Project checkout: $Path"
    }
    & $Git -C $Path diff --quiet HEAD --
    if ($LASTEXITCODE)
    {
        throw "Modified $Project sources: $Path"
    }
}

# CTS expects dependencies below external/*/src. Populate a separate
# working tree from the gitlink, never the user's submodule checkout.
$Module = $YukariPaths.CtsSubmodule
if (!(Test-Path -LiteralPath (Join-Path $Module '.git')))
{
    throw ('Run git submodule update --init -- ' +
        'YukariTests/VK-GL-CTS from the repository root.')
}
if ((& $Git -C $Module rev-parse HEAD) -cne $Revision -or $LASTEXITCODE)
{
    throw "Expected $($YukariPaths.CtsTag) ($Revision) in $Module"
}
& $Git -C $Module diff --quiet HEAD --
if ($LASTEXITCODE)
{
    throw "Modified CTS submodule: $Module"
}
Confirm-Checkout 'KhronosGroup/VK-GL-CTS' $Revision 'Source' $Module
# Non-video dependencies from this revision's external/fetch_sources.py.
$Projects = @(
    @('spirv-tools', 'KhronosGroup/SPIRV-Tools', '1d0401cd2b68ae34cda9ff625bedd1be4ed6214a'),
    @('spirv-headers', 'KhronosGroup/SPIRV-Headers', 'cb42dec3830d3ac67fa449ecdc0c0f73d5e74498'),
    @('glslang', 'KhronosGroup/glslang', '2ff6f609379ce43c4291c732cf6a19dd2461a680'),
    @('vulkan-docs', 'KhronosGroup/Vulkan-Docs', '01aaacd99480487bf63830959513c5ca8ceb996d'),
    @('amber', 'google/amber', 'c9f1e2871ccbb0b0564c4a33e359801144f6b7c1'),
    @('jsoncpp', 'open-source-parsers/jsoncpp', '89e2973c754a9c02a49974d839779b151e95afd6'),
    @('vulkansc-pcutil', 'KhronosGroup/VulkanSC-pcutil', 'f67d9e8e1c04f179ebeb837d21ab06192ad43fa0')
)
foreach ($Project in $Projects)
{
    Confirm-Checkout $Project[1] $Project[2] "Source/external/$($Project[0])/src"
}
$Packages = @(
    @('zlib', 'zlib-1.2.13.tar.gz',
        'https://github.com/madler/zlib/releases/download/v1.2.13/zlib-1.2.13.tar.gz',
        'b3a24de97a8fdbc835b9833169501030b8977031bcb54b3b3ac13740f846ab30'),
    @('libpng', 'v1.6.50.tar.gz',
        'https://codeload.github.com/pnggroup/libpng/tar.gz/refs/tags/v1.6.50',
        '71158e53cfdf2877bc99bcab33641d78df3f48e6e0daad030afe9cb8c031aa46'),
    @('renderdoc', 'renderdoc_app.h',
        'https://raw.githubusercontent.com/baldurk/renderdoc/v1.1/renderdoc/api/app/renderdoc_app.h',
        'e7b5f0aa5b1b0eadc63a1c624c0ca7f5af133aa857d6a4271b0ef3d0bdb6868e')
)
foreach ($Package in $Packages)
{
    $Name = $Package[0]
    $File = Join-Path $Root ('Packages\' + $Package[1])
    Get-ToolArchive -Path $File -Uri $Package[2] -Sha256 $Package[3] `
        -Download:$Download
    $Destination = Join-Path $Source "external\$Name\src"
    if (!(Test-Path -LiteralPath $Destination))
    {
        New-Item -ItemType Directory -Path $Destination | Out-Null
        if ($Name -eq 'renderdoc')
        {
            Copy-Item -LiteralPath $File -Destination $Destination
        }
        else
        {
            Invoke-ToolProcess -Executable "$env:SystemRoot\System32\tar.exe" `
                -Arguments ('-xf "{0}" --strip-components 1' -f $File) `
                -WorkingDirectory $Destination -LogPrefix (Join-Path $Logs $Name) `
                -MinimumFreeBytes 2GB -Environment $Environment | Out-Null
            if ($Name -eq 'libpng')
            {
                Copy-Item -LiteralPath "$Destination\scripts\pnglibconf.h.prebuilt" `
                    -Destination "$Destination\pnglibconf.h"
            }
        }
        Write-ToolManifest $Destination ([ordered]@{SourceSha256=$Package[3]})
    }
    if ((Test-ToolManifest $Destination).SourceSha256 -ne $Package[3])
    {
        throw "Unexpected $Name package."
    }
}

function Install-Cts
{
    $Record = [IO.File]::ReadAllText($ReportPath) | ConvertFrom-Json
    $Runtime = Join-Path $Build 'external\vulkancts\modules\vulkan'
    $Binary = Join-Path $Runtime 'deqp-vk.exe'
    if ($Record.Status -ne 'Built' -or $Record.Tag -cne $YukariPaths.CtsTag -or
        $Record.Revision -cne $Revision -or
        $Record.BinarySha256 -ne (Get-FileHash -LiteralPath $Binary).Hash)
    {
        throw 'Expected a successful pinned deqp-vk build with matching SHA-256.'
    }
    $Stage = Join-Path $Root 'Stage'
    New-Item -ItemType Directory -Path $Stage | Out-Null
    Copy-Item -LiteralPath $Binary, $ReportPath, "$Source\LICENSE" -Destination $Stage
    # Use the pinned add_data_dir inputs, not leftovers in the Ninja tree.
    $Data = @(Get-Item -LiteralPath "$Source\external\vulkancts\data\vulkan",
        "$Source\external\vulkancts\mustpass\main\vk-default")
    $Data += Get-ChildItem -LiteralPath "$Source\android\cts\main" `
        -Directory -Filter 'vk-*'
    foreach ($Directory in $Data)
    {
        Copy-Item -LiteralPath $Directory.FullName -Destination $Stage -Recurse
    }
    $Licenses = Join-Path $Stage 'Licenses'
    New-Item -ItemType Directory -Path $Licenses | Out-Null
    foreach ($Dependency in $Projects + $Packages)
    {
        $Name = $Dependency[0]
        Get-ChildItem -LiteralPath "$Source\external\$Name\src" -File |
            Where-Object Name -Match '^(LICENSE|COPYING|NOTICE)(\..+)?$' |
            ForEach-Object {
                Copy-Item -LiteralPath $_.FullName -Destination "$Licenses\$Name-$($_.Name)"
            }
    }
    Write-ToolManifest $Stage ([ordered]@{
        Tag = $YukariPaths.CtsTag
        Revision = $Revision
        BinarySha256 = $Record.BinarySha256
        DataDirectories = @($Data.Name)
        VideoTests = $false
    })
    Read-CtsInstallation -Directory $Stage | Out-Null
    Publish-ToolDirectory $Stage $DestinationRoot
    Write-Host "Installed Khronos CTS: $DestinationRoot"
}

if ($InstallOnly)
{
    Install-Cts
    return
}
$Tools = Get-TestBuildTools
$Developer = $Tools.Developer
$CMake = $Tools.CMake
$Ninja = $Tools.Ninja
$Python = $YukariPaths.PythonExe.Replace('\', '/')
$Options = @(
    (Get-CMakeRefreshOption $Build),
    '-S Source -B Build -G Ninja',
    '-DCMAKE_BUILD_TYPE=Release',
    '-DSELECTED_BUILD_TARGETS=deqp-vk',
    '-DDEQP_DISABLE_VK_VIDEO_TESTS=ON',
    ('"-DPYTHON_EXECUTABLE:FILEPATH={0}"' -f $Python),
    ('"-DPython3_EXECUTABLE:FILEPATH={0}"' -f $Python),
    ('"-DCMAKE_MAKE_PROGRAM:FILEPATH={0}"' -f $Ninja)
)
$Commands = [ordered]@{
    Configure = '"{0}" {1}' -f $CMake, ($Options -join ' ')
    Build = '"{0}" --build Build --parallel {1} --target deqp-vk' -f $CMake, $Jobs
}
$Report = [ordered]@{
    Status = 'Running'
    Tag = $YukariPaths.CtsTag
    Revision = $Revision
    Jobs = $Jobs
    BuilderSha256 = (Get-FileHash -LiteralPath $PSCommandPath).Hash
    StartedUtc = [DateTime]::UtcNow.ToString('o')
    Stages = @()
}
try
{
    foreach ($Name in $Commands.Keys)
    {
        Write-Host "${Name}: deqp-vk ($Jobs jobs)."
        $Report | ConvertTo-Json -Depth 6 | Set-Content $ReportPath -Encoding UTF8
        $Batch = Join-Path $Logs ($Name + '.cmd')
        @('@echo off', ('call "{0}" -no_logo -arch=x64 -host_arch=x64' -f $Developer),
            'if errorlevel 1 exit /b %errorlevel%', $Commands[$Name],
            'exit /b %errorlevel%') | Set-Content -LiteralPath $Batch -Encoding OEM
        $Report.Stages += Invoke-ToolProcess -Executable $env:ComSpec `
            -Arguments "/d /c Logs\$Name.cmd" -WorkingDirectory $Root `
            -LogPrefix (Join-Path $Logs $Name) -TimeoutSeconds $TimeoutSeconds `
            -MinimumFreeBytes 2GB -Environment $Environment
    }
    $Exe = Join-Path $Build 'external\vulkancts\modules\vulkan\deqp-vk.exe'
    $Report['BinarySha256'] = (Get-FileHash -LiteralPath $Exe).Hash
    $Report.Status = 'Built'
    Write-Host "Built Khronos deqp-vk: $Exe"
}
catch
{
    $Report.Status = 'Failed'
    $Report['Error'] = $_.Exception.Message
    throw
}
finally
{
    $Report['FinishedUtc'] = [DateTime]::UtcNow.ToString('o')
    $Report | ConvertTo-Json -Depth 6 | Set-Content $ReportPath -Encoding UTF8
}
Install-Cts
