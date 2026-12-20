. (Join-Path $PSScriptRoot 'ToolSupport.ps1')

function Get-TestLoader
{
    param([string]$Directory = $YukariPaths.Loader)

    $Manifest = Test-ToolManifest $Directory -Exact
    if ($Manifest.LoaderRevision -cne $YukariPaths.LoaderRevision -or
        $Manifest.HeadersRevision -cne $YukariPaths.HeadersRevision -or
        $Manifest.Files.Path -notcontains 'vulkan-1.dll')
    {
        throw 'Unexpected Vulkan loader installation.'
    }
    return Join-Path $Directory 'vulkan-1.dll'
}

function Get-YukariDriverFiles
{
    param(
        [Parameter(Mandatory=$true)]
        [ValidateSet('Yukari10','Yukari11')][string]$Driver
    )

    $Driver = 'Yukari' + $Driver.Substring(6)
    $Sources = $YukariPaths.Repository
    $Directory = Join-Path $Sources 'Output\Binaries\Release\x64'
    $Library = Join-Path $Directory "$Driver.dll"
    $Manifest = Join-Path $Directory "$Driver.json"
    $Original = Join-Path $Sources "$Driver\$Driver.json"
    if (![IO.File]::Exists($Library) -or ![IO.File]::Exists($Manifest))
    {
        throw "Missing $Driver x64 Release DLL or manifest."
    }
    $Text = [IO.File]::ReadAllText($Manifest).Trim()
    $Json = $Text | ConvertFrom-Json
    if ($Json.ICD.library_path -cne ".\$Driver.dll" -or
        $Json.ICD.api_version -cne '1.1.0' -or $Text -match '[\r\n]' -or
        (Get-FileHash -LiteralPath $Manifest).Hash -cne
            (Get-FileHash -LiteralPath $Original).Hash)
    {
        throw "Unexpected or outdated $Driver manifest."
    }
    return [pscustomobject]@{
        Directory = $Directory
        Library = $Library
        Manifest = $Manifest
        Original = $Original
        ApiVersion = $Json.ICD.api_version
    }
}

# Call only after Read-CtsInstallation has verified the retained package.
# The pinned mustpass tree splits some groups across nested sublists and
# spells underscores in group names with hyphens in the file system.
function Resolve-CtsCaseLists
{
    param([string[]]$Cases)

    $Root = Join-Path $YukariPaths.Cts 'vk-default'
    $Groups = @{}
    foreach ($Name in $Cases)
    {
        if ($Name -cnotmatch '^dEQP-VK\.([a-z0-9_]+)(?:\.[a-zA-Z0-9_-]+)+$')
        {
            throw "Expected a literal CTS case: $Name"
        }
        $Directory = $Root
        $List = $null
        $Parts = $Name.Split('.')
        for ($Index = 1; $Index -lt $Parts.Length - 1; ++$Index)
        {
            $Stem = Join-Path $Directory ($Parts[$Index] -replace '_', '-')
            if ([IO.File]::Exists("$Stem.txt"))
            {
                $List = "$Stem.txt"
                break
            }
            if (![IO.Directory]::Exists($Stem))
            {
                break
            }
            $Directory = $Stem
        }
        if (!$List)
        {
            throw "No pinned vk-default sublist for: $Name"
        }
        if (!$Groups.ContainsKey($List))
        {
            $Groups[$List] = [Collections.Generic.HashSet[string]]::new(
                [StringComparer]::Ordinal)
        }
        if (!$Groups[$List].Add($Name))
        {
            throw "Duplicate CTS case: $Name"
        }
    }
    foreach ($List in $Groups.Keys | Sort-Object)
    {
        $Missing = $Groups[$List]
        $Missing.ExceptWith([IO.File]::ReadLines($List))
        if ($Missing.Count)
        {
            throw "Not in the pinned vk-default list: $($Missing -join ', ')"
        }
        $List
    }
}

function Get-YukariDeviceName
{
    param(
        [Parameter(Mandatory=$true)]
        [ValidateSet('Yukari10','Yukari11')][string]$Driver,
        [Parameter(Mandatory=$true)]
        [ValidateSet('hardware','warp')][string]$Backend,
        [Parameter(Mandatory=$true)][string]$Log
    )

    # Derive the expected name from D3D's adapter, not the client's output.
    $Api = 'D3D' + $Driver.Substring(6)
    $Pattern = "(?m)^\[$Api\] Adapter type=$Backend " +
        'vendor=0x[0-9A-F]+ device=0x[0-9A-F]+ luid=[0-9A-F:]+ ' +
        'compute=[01] name=([^\r\n]+)(?=\r?$)'
    $Adapters = [regex]::Matches($Log, $Pattern)
    if (!$Adapters.Count -or $Adapters.Count -ne [regex]::Matches(
            $Log, '(?m)^\[D3D1[01]\] Adapter type=').Count)
    {
        throw 'Missing or inconsistent DXGI adapter description.'
    }
    foreach ($Adapter in $Adapters)
    {
        if (![string]::Equals($Adapters[0].Value, $Adapter.Value,
                [StringComparison]::Ordinal))
        {
            throw 'DXGI adapter identity changed during execution.'
        }
    }
    # VK_MAX_PHYSICAL_DEVICE_NAME_SIZE includes the trailing zero. Take
    # the longest complete UTF-8 prefix that fits between the ASCII labels.
    $Prefix = 'Yukari for Direct3D ' + $Driver.Substring(6) + ' ('
    $Suffix = ', NOT CONFORMANT)'
    $Name = $Adapters[0].Groups[1].Value
    $Encoding = [Text.UTF8Encoding]::new($false, $true)
    $Bytes = $Encoding.GetBytes($Name)
    $Limit = 255 - $Prefix.Length - $Suffix.Length
    if ($Bytes.Length -gt $Limit)
    {
        while (($Bytes[$Limit] -band 0xc0) -eq 0x80) { --$Limit }
        $Name = $Encoding.GetString($Bytes, 0, $Limit)
    }
    return $Prefix + $Name + $Suffix
}

function Get-IcdEnvironment
{
    param(
        [Parameter(Mandatory=$true)][string]$Manifest,
        [ValidateSet('hardware','warp')][string]$Backend = 'hardware',
        [ValidateSet('10_0','11_0')][string]$FeatureLevel = '10_0',
        [string]$AdapterIndex = '',
        [string]$TraceDirectory = ''
    )

    if (-not [Environment]::Is64BitProcess)
    {
        throw 'Use 64-bit PowerShell to avoid redirected native module paths.'
    }
    $Identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    try
    {
        $Principal = New-Object Security.Principal.WindowsPrincipal($Identity)
        if ($Principal.IsInRole(
                [Security.Principal.WindowsBuiltInRole]::Administrator))
        {
            throw 'Use a non-elevated terminal: the loader ignores VK_DRIVER_FILES at high integrity.'
        }
    }
    finally
    {
        $Identity.Dispose()
    }
    $Environment = @{}
    foreach ($Name in [Environment]::GetEnvironmentVariables().Keys)
    {
        if ($Name -like 'VK_*' -or $Name -like 'YUKARI_*')
        {
            $Environment[$Name] = ''
        }
    }
    $Environment.VK_DRIVER_FILES = [IO.Path]::GetFullPath($Manifest)
    $Environment.VK_LOADER_LAYERS_DISABLE = '~all~'
    $Environment.VK_LOADER_DEBUG = 'error,warn,driver'
    $Environment.YUKARI_DEBUG = '1'
    $Environment.YUKARI_BACKEND = $Backend
    $Environment.YUKARI_ADAPTER_INDEX = $AdapterIndex
    $Environment.YUKARI_FEATURE_LEVEL = $FeatureLevel
    $Environment.YUKARI_TRACE_DIRECTORY = $TraceDirectory
    return $Environment
}

function Assert-IcdLayerIsolation
{
    param([Parameter(Mandatory=$true)][string]$LoaderLog)

    if ($LoaderLog -notmatch 'vkCreateInstance layer callstack setup to:' -or
        $LoaderLog -notmatch 'vkCreateDevice layer callstack setup to:')
    {
        throw 'Missing loader call-chain diagnostics; use the paired loader and VK_LOADER_DEBUG=all.'
    }
    if ($LoaderLog -match 'Loading layer library|Insert(?:ed)? (?:instance|device) layer')
    {
        throw 'Loader loaded or inserted a Vulkan layer despite the requested isolation; inspect the loader log.'
    }
    return [pscustomobject][ordered]@{
        InstanceChainObserved = $true
        DeviceChainObserved = $true
        LayerLibraryLoadsObserved = 0
        LayerInsertionsObserved = 0
        Scope = 'Loader log evidence, not a ban on vendor D3D DLLs or all OS module loads'
    }
}
