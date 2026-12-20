[CmdletBinding()]
param([switch]$List)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'ToolSupport.ps1')

$Build = Read-CtsInstallation
if ($Build.Tag -cne 'vulkan-cts-1.4.7.2')
{
    throw 'Review core prerequisites before changing the CTS revision.'
}
$Script = Join-Path $PSScriptRoot 'Catalog.py'
$Options = @('-B', $Script, $YukariPaths.Cts)
if ($List)
{
    $Options += '--list'
}
$Lines = @(& $YukariPaths.PythonExe @Options)
if ($LASTEXITCODE -ne 0 -or !$Lines.Count)
{
    throw 'Cannot expand the Vulkan 1.0 test plan.'
}
if ($List)
{
    $Lines
}
else
{
    $Lines | ConvertFrom-Json
}
