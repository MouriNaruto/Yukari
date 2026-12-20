[CmdletBinding()]
param(
    [string]$ArtifactDirectory,
    [string]$ToolDirectory,
    [switch]$Download
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$SupportPath = Join-Path $PSScriptRoot 'ToolSupport.ps1'
. $SupportPath
if (!$ArtifactDirectory)
{
    $ArtifactDirectory = Join-Path $YukariPaths.Toolchain 'Python-3.13.17'
}
if (!$ToolDirectory)
{
    $ToolDirectory = $YukariPaths.Python
}
$ArtifactDirectory = [IO.Path]::GetFullPath($ArtifactDirectory).TrimEnd('\')
$ToolDirectory = [IO.Path]::GetFullPath($ToolDirectory).TrimEnd('\')
Assert-ToolSpace -Paths @($ArtifactDirectory, $ToolDirectory)
if (Test-Path -LiteralPath $ToolDirectory)
{
    throw 'Python directory already exists; do not overwrite a retained tool.'
}
if ($ToolDirectory.StartsWith($ArtifactDirectory + '\',
        [StringComparison]::OrdinalIgnoreCase))
{
    throw 'Keep retained Python outside the temporary build directory.'
}
$ArchivePath = Join-Path $ArtifactDirectory 'Python.zip'
$ArchiveUri = 'https://www.python.org/ftp/python/3.13.17/' +
    'python-3.13.17-embed-amd64.zip'
$ArchiveSha256 = '9E35319BFFEDAB8B36AD44D8F377CB4F1733BCEC257A0B6D04D94F01486DDB38'
Get-ToolArchive -Path $ArchivePath -Uri $ArchiveUri `
    -Sha256 $ArchiveSha256 -Download:$Download
$Stage = Join-Path $ArtifactDirectory 'Stage'
Expand-ToolArchive -ArchivePath $ArchivePath -Directory $Stage
$Signatures = @()
foreach ($Name in @('python.exe', 'python313.dll'))
{
    $Signature = Get-AuthenticodeSignature (Join-Path $Stage $Name)
    if ($Signature.Status -ne 'Valid' -or
        $Signature.SignerCertificate.Subject -notmatch
            'CN=Python Software Foundation')
    {
        throw "Expected a valid Python Software Foundation signature: $Name"
    }
    $Signatures += [ordered]@{
        File = $Name
        Status = $Signature.Status.ToString()
        Signer = $Signature.SignerCertificate.Subject
        CertificateThumbprint = $Signature.SignerCertificate.Thumbprint
    }
}
$Command = 'import sys,json,struct,importlib.util; ' +
    'print(json.dumps(dict(Version=sys.version.split()[0],' +
    'Bits=struct.calcsize(''P'')*8,Isolated=sys.flags.isolated,' +
    'IgnoreEnvironment=sys.flags.ignore_environment,NoSite=sys.flags.no_site,' +
    'PipPresent=importlib.util.find_spec(''pip'') is not None,Path=sys.path)))'
$Arguments = '-B -c "{0}"' -f $Command
$StageLog = Join-Path $ArtifactDirectory 'StagePython'
$StageResult = Invoke-ToolProcess -Executable (Join-Path $Stage 'python.exe') `
    -Arguments $Arguments -WorkingDirectory $ArtifactDirectory `
    -LogPrefix $StageLog
$State = [IO.File]::ReadAllText($StageLog + '.stdout.txt') | ConvertFrom-Json
if ($State.Version -ne '3.13.17' -or $State.Bits -ne 64 -or
    $State.Isolated -ne 1 -or $State.IgnoreEnvironment -ne 1 -or
    $State.NoSite -ne 1 -or $State.PipPresent)
{
    throw 'Unexpected Python version, architecture or isolation configuration.'
}
$Metadata = [ordered]@{
    Project = 'CPython official Windows embeddable package'
    Version = '3.13.17'
    ArchiveUri = $ArchiveUri
    ArchiveSha256 = $ArchiveSha256
    PreparedUtc = [DateTime]::UtcNow.ToString('o')
    BuilderSha256 = (Get-FileHash $PSCommandPath -Algorithm SHA256).Hash
    SupportSha256 = (Get-FileHash $SupportPath -Algorithm SHA256).Hash
    Signatures = $Signatures
    State = $State
    StageTest = $StageResult
}
Write-ToolManifest -Directory $Stage -Metadata $Metadata
Test-ToolManifest -Directory $Stage | Out-Null
Assert-ToolSpace -Paths @($ArtifactDirectory, $ToolDirectory)
if (Test-Path -LiteralPath $ToolDirectory)
{
    throw 'Python destination appeared during preparation; refusing to replace it.'
}
Publish-ToolDirectory -Stage $Stage -Destination $ToolDirectory
Test-ToolManifest -Directory $ToolDirectory | Out-Null
Invoke-ToolProcess -Executable (Join-Path $ToolDirectory 'python.exe') `
    -Arguments $Arguments -WorkingDirectory $ArtifactDirectory `
    -LogPrefix (Join-Path $ArtifactDirectory 'InstalledPython') | Out-Null
Write-Host "Retained isolated Python: $ToolDirectory"
