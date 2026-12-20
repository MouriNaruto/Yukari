[CmdletBinding()]
param([switch]$Download)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$Tools = Join-Path $PSScriptRoot 'Tools'
. (Join-Path $Tools 'ToolSupport.ps1')

if (![Environment]::Is64BitProcess)
{
    throw 'Use 64-bit Windows PowerShell for Vulkan CTS.'
}
if (!(Test-Path -LiteralPath $YukariPaths.Cts) -and
    !(Test-Path -LiteralPath (Join-Path $YukariPaths.CtsSubmodule '.git')))
{
    throw ('Run git submodule update --init -- ' +
        'YukariTests/VK-GL-CTS from the repository root.')
}
Assert-ToolSpace -Paths $YukariPaths.Temp -MinimumFreeBytes 3GB
if (!(Test-Path -LiteralPath $YukariPaths.Python) -and
    ($Download -or !(Test-Path -LiteralPath $YukariPaths.Cts)))
{
    Write-Host 'Preparing the isolated Python interpreter.'
    & (Join-Path $Tools 'PreparePython.ps1') -Download:$Download
}
if (Test-Path -LiteralPath $YukariPaths.Python)
{
    Test-ToolManifest $YukariPaths.Python -Exact | Out-Null
}
Write-Host 'Preparing the Vulkan loader.'
& (Join-Path $Tools 'PrepareLoader.ps1') -Download:$Download
Write-Host "Preparing Khronos $($YukariPaths.CtsTag)."
& (Join-Path $Tools 'BuildCts.ps1') -Download:$Download
