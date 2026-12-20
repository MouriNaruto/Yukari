[CmdletBinding()]
param([switch]$Download)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'IcdEnvironment.ps1')
if (Test-Path -LiteralPath $YukariPaths.Loader)
{
    Write-Host "Reusing verified Vulkan loader: $(Get-TestLoader)"
    return
}

$Root = $YukariPaths.LoaderBuild
$Build = Join-Path $Root 'Build'
$Project = Join-Path (Split-Path $PSScriptRoot -Parent) 'Loader'
Assert-ToolSpace -Paths $Root
New-Item -ItemType Directory -Force $Build | Out-Null
$Source = @{}
$Packages = @(
    @('Vulkan-Loader', $YukariPaths.LoaderRevision,
        '8313A5160FB3A2F91F3A361A07BF4BDFA0E9DCF3B5201E0C5EB8EFEF66C86E16'),
    @('Vulkan-Headers', $YukariPaths.HeadersRevision,
        '72D63F4F67CB8FA21627BE3ABAA0C1174229C66D702F48FF310F5A654FFC3EFD')
)
foreach ($Package in $Packages)
{
    $Name, $Revision, $Digest = $Package
    $Archive = Join-Path $Root "$Name.zip"
    $Url = "https://codeload.github.com/KhronosGroup/$Name/zip/$Revision"
    Get-ToolArchive $Archive $Url $Digest -Download:$Download
    Expand-ToolArchive $Archive $Root
    $Source[$Name] = (Join-Path $Root "$Name-$Revision").Replace('\', '/')
}

$Tools = Get-TestBuildTools
$Options = @(
    (Get-CMakeRefreshOption $Build),
    ('-S "{0}" -B "{1}" -G Ninja' -f $Project, $Build),
    '-DCMAKE_BUILD_TYPE=Release',
    ('"-DCMAKE_MAKE_PROGRAM:FILEPATH={0}"' -f $Tools.Ninja),
    ('"-DYUKARI_HEADERS:PATH={0}"' -f $Source['Vulkan-Headers']),
    ('"-DYUKARI_LOADER:PATH={0}"' -f $Source['Vulkan-Loader'])
)
$Commands = @(
    '@echo off'
    ('call "{0}" -no_logo -arch=x64 -host_arch=x64' -f $Tools.Developer)
    'if errorlevel 1 exit /b %errorlevel%'
    ('"{0}" {1}' -f $Tools.CMake, ($Options -join ' '))
    'if errorlevel 1 exit /b %errorlevel%'
    ('"{0}" --build . --parallel {1} --target vulkan' -f
        $Tools.CMake, (Get-ToolBuildJobs))
    'exit /b %errorlevel%'
)
$Commands | Set-Content -LiteralPath "$Build\Build.cmd" -Encoding OEM
Invoke-ToolProcess -Executable $env:ComSpec -Arguments '/d /c Build.cmd' `
    -WorkingDirectory $Build -LogPrefix "$Root\BuildLoader" `
    -TimeoutSeconds 600 -MinimumFreeBytes 2GB `
    -Environment @{TEMP=$Build; TMP=$Build} | Out-Null

$Stage = Join-Path $Root 'Stage'
New-Item -ItemType Directory -Path $Stage | Out-Null
Copy-Item -LiteralPath "$Build\Loader\loader\vulkan-1.dll",
    (Join-Path $Source['Vulkan-Loader'] 'LICENSE.txt') -Destination $Stage
Write-ToolManifest $Stage ([ordered]@{
    LoaderRevision = $YukariPaths.LoaderRevision
    HeadersRevision = $YukariPaths.HeadersRevision
})
Get-TestLoader $Stage | Out-Null
Publish-ToolDirectory $Stage $YukariPaths.Loader
Write-Host "Installed Vulkan loader: $($YukariPaths.Loader)"
