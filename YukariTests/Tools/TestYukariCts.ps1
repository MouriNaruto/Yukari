[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)]
    [ValidateSet('Yukari10','Yukari11')][string]$Driver,
    [ValidateSet('hardware','warp')][string]$Backend = 'hardware',
    [uint32]$AdapterIndex = 0,
    [ValidateSet('10_0','11_0')][string]$FeatureLevel = '10_0',
    [switch]$DisableDirectCompute,
    [string[]]$Cases = @('dEQP-VK.info.physical_devices'),
    [ValidateRange(15,600)][int]$TimeoutSeconds = 120,
    [ValidatePattern('^[a-zA-Z0-9][a-zA-Z0-9_-]*$')][string]$RunName
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'IcdEnvironment.ps1')
. (Join-Path $PSScriptRoot 'YukariComputeEvidence.ps1')
. (Join-Path $PSScriptRoot 'YukariResourceEvidence.ps1')
. (Join-Path $PSScriptRoot 'YukariLimitsEvidence.ps1')
. (Join-Path $PSScriptRoot 'YukariFormatEvidence.ps1')
. (Join-Path $PSScriptRoot 'YukariColorEvidence.ps1')

function Read-Result
{
    param([string]$Path, [string]$Name, [string]$Log)

    $Text = [IO.File]::ReadAllText($Path)
    $Pattern = '(?ms)^#beginTestCaseResult ([^\r\n]+)\r?\n' +
        '(.*?)^#endTestCaseResult\r?$'
    $Blocks = [regex]::Matches($Text, $Pattern)
    if ($Blocks.Count -ne 1 -or $Blocks[0].Groups[1].Value -cne $Name -or
        [regex]::Matches($Text, '(?m)^#beginTestCaseResult ').Count -ne 1 -or
        [regex]::Matches($Text, '(?m)^#endTestCaseResult\r?$').Count -ne 1)
    {
        throw "Expected one complete QPA case: $Name"
    }
    $Document = New-Object Xml.XmlDocument
    $Document.XmlResolver = $null
    $Document.LoadXml($Blocks[0].Groups[2].Value.Trim())
    $Node = $Document.DocumentElement
    if ($Node.Name -cne 'TestCaseResult' -or
        $Node.GetAttribute('CasePath') -cne $Name -or
        $Node.SelectNodes('Result').Count -ne 1)
    {
        throw 'Unexpected QPA XML.'
    }
    $Result = $Node.SelectSingleNode('Result')
    if (!$Result.GetAttribute('StatusCode'))
    {
        throw 'Missing QPA status.'
    }
    $Session = [regex]::Match($Text,
        '(?m)^#sessionInfo vendorID (0x[\da-f]+)\r?\n' +
        '#sessionInfo deviceID (0x[\da-f]+)\r?$')
    $ExpectedName = Get-YukariDeviceName $Driver $Backend $Log
    $Names = [regex]::Matches($Text, '(?m)^#sessionInfo deviceName ([^\r\n]+)')
    if (!$Session.Success -or
        $Text -cnotmatch ("(?m)^#sessionInfo releaseName " +
            $Build.Revision + '\r?$') -or
        $Names.Count -ne 1 -or $Names[0].Groups[1].Value -cne $ExpectedName)
    {
        throw 'Unexpected QPA session identity.'
    }
    $QpaResult = [ordered]@{
        Vendor = [Convert]::ToUInt32($Session.Groups[1].Value, 16)
        Device = [Convert]::ToUInt32($Session.Groups[2].Value, 16)
        DeviceName = $Names[0].Groups[1].Value
        Status = $Result.GetAttribute('StatusCode')
        Message = $Result.InnerText
    }
    if ($QpaResult.Status -ceq 'Pass' -and $Name -clike
        'dEQP-VK.compute.pipeline.indirect_dispatch.*' -and
        $Name -cnotlike '*_device_address')
    {
        $QpaResult.Indirect = Read-IndirectGrid $Node
    }
    if ($QpaResult.Status -ceq 'Pass' -and $Name -clike
        'dEQP-VK.robustness.buffer_access.compute.*' -and
        $Name -cnotlike '*.r64_*')
    {
        $QpaResult.Bounds = Read-BufferBounds $Node
    }
    if ($QpaResult.Status -ceq 'Pass' -and $Name -cmatch (
        '^dEQP-VK\.image\.atomic_operations\.exchange\.buffer\.' +
        '(no)?transfer\.normal_read\.normal_img\.r32u?i_' +
        '(end_result|intermediate_values)$'))
    {
        $QpaResult.ExchangeUsed = Read-ExchangeUse $Node
    }
    if ($QpaResult.Status -ceq 'Pass' -and $Name -cmatch (
        '^dEQP-VK\.glsl\.opaque_type_indexing\.sampler\.' +
        'const_(expression|literal)\.compute\.[iu]sampler(1d|2d|3d|cube)' +
        '(array)?$'))
    {
        $QpaResult.Lookups = @(Read-IntegerLookups $Node)
    }
    if ($QpaResult.Status -ceq 'Pass' -and $Name -cmatch
        '^dEQP-VK\.memory_model\.shared\.[a-z_]+\.\d+$')
    {
        $QpaResult.Shared = Read-SharedLayout $Node
    }
    if ($QpaResult.Status -ceq 'Pass' -and $Name -cmatch (
        '^dEQP-VK\.glsl\.builtin\.precision\.(div|dot|exp2?|fma|' +
        'inversesqrt|log2?|sqrt|tanh)\.highp\.(scalar|vec[234])$'))
    {
        $QpaResult.Precision = Read-PrecisionBatch $Node $Name
    }
    if ($QpaResult.Status -ceq 'Pass' -and $Name -ceq
        'dEQP-VK.info.device_properties')
    {
        $Version = [Diagnostics.FileVersionInfo]::GetVersionInfo($Library)
        $Packed = ($Version.FileMajorPart -shl 22) -bor
            ($Version.FileMinorPart -shl 12) -bor $Version.FileBuildPart
        if ($Node.InnerText -cnotmatch "(?m)^\s*driverVersion = $Packed\r?$")
        {
            throw 'Vulkan driver version does not match the DLL version.'
        }
        $QpaResult.LimitFields = Confirm-YukariLimits $Node
    }
    if ($QpaResult.Status -ceq 'Pass' -and $Name -cmatch
        '^dEQP-VK\.api\.info\.format_properties\.\w+$')
    {
        $QpaResult.RequiredBits = Confirm-YukariFormat $Node $Name
    }
    if ($QpaResult.Status -ceq 'Pass' -and $Name -ceq
        'dEQP-VK.info.device_features')
    {
        foreach ($Key in 'robustBufferAccess','textureCompressionETC2',
            'shaderInt16')
        {
            $Rows = [regex]::Matches($Node.InnerText, "(?m)^\s*$Key = (\d+)$")
            if ($Rows.Count -ne 1 -or $Rows[0].Groups[1].Value -cne '1')
            {
                throw "Missing enabled device feature: $Key"
            }
        }
    }
    if ($QpaResult.Status -ceq 'Pass' -and $Name -ceq
        'dEQP-VK.info.device_queue_family_properties')
    {
        $Family = '(?m)^\s*queueFlags = VK_QUEUE_COMPUTE_BIT\|' +
            'VK_QUEUE_GRAPHICS_BIT\|VK_QUEUE_TRANSFER_BIT\s*queueCount = 2$'
        if ($Node.InnerText -cnotmatch $Family -or
            [regex]::Matches($Node.InnerText, 'queueCount = ').Count -ne 1)
        {
            throw 'Incorrect queue family properties.'
        }
    }
    if ($QpaResult.Status -ceq 'Pass' -and $Name -cmatch (
        '^dEQP-VK\.api\.(copy_and_blit\.core\.large_buffer_to_buffer\.' +
        '[12]gib_(host|device)_to_|fill_and_update_buffer\.large_buffer\.' +
        'fill_[12]gib_)(host|device)(_offset|_non_dedicated|_suballocated)?$'))
    {
        $QpaResult.Large = Read-LargeTransfer $Node $Name
    }
    return $QpaResult
}

function Confirm-DrawInputs($Case, [string]$Text, [string]$Prefix, [string]$Api)
{
    if ($Case.Name -cmatch ('^dEQP-VK\.pipeline\.monolithic\.vertex_input\.' +
        'single_attribute\.(float|u?int|[iu]?vec[234])\.' +
        'as_(r32(?:g32(?:b32(?:a32)?)?)?)_\w+_rate_instance$'))
    {
        $Stride = $Matches[2].Length / 3 * 4
        if ($Case.GraphicsDraws -ne 1 -or $Case.ImageReads -ne 1 -or
            $Text -cnotmatch ($Prefix + 'Specialization id=0 bits=1\r?$') -or
            $Text -cnotmatch ($Prefix +
                "Instance fetch slot=0 stride=$Stride start=0\r?$") -or
            $Text -cnotmatch ($Prefix + 'Vertex base=0 instance=0 indexed=0' +
                '\r?\n' + $Prefix + "$Api draw vertices=4 instances=2 " +
                'depth=0 indexed=0 discard=0\r?\n' + $Prefix +
                "${Api}_QUERY_EVENT complete\r?$") -or
            $Text -cnotmatch ($Prefix + "$Api image read format=37 " +
                'width=16 height=16 pitch=64\r?$'))
        {
            throw 'Missing instance attribute, specialization or draw.'
        }
    }
    if ($Case.Name -cmatch ('^dEQP-VK\.pipeline\.monolithic\.' +
        'descriptor_limits\.fragment_shader\.(samplers|sampled_images|' +
        'uniform_buffers|storage_buffers|storage_images)_(\d+)$'))
    {
        $Kind = $Matches[1]
        $Last = [int]$Matches[2] - 1
        $Type, $Read = switch ($Kind)
        {
            'samplers' { 1; 'Sample slot=0 format=37' }
            'sampled_images' { 2; 'Graphics image t0 format=37 storage=0' }
            'storage_images' { 3; 'Graphics image t0 format=37 storage=1' }
            'uniform_buffers' { 6; 'Uniform slot=0 bytes=16' }
            'storage_buffers' { 7; 'Graphics storage t48 bytes=16' }
        }
        if ($Case.GraphicsDraws -ne 1 -or !$Case.ImageReads -or
            $Text -cnotmatch ($Prefix + 'SM4 descriptor set=0 ' +
                "binding=$Last element=0 type=$Type\r?$") -or
            $Text -cnotmatch ($Prefix + "$Read\r?$") -or
            $Text -cnotmatch ($Prefix + "$Api draw vertices=6 instances=1 " +
                'depth=0 indexed=0 discard=0\r?$') -or
            $Text -cnotmatch ($Prefix + "$Api image read format=37 " +
                'width=32 height=32 pitch=128\r?$'))
        {
            throw 'Missing graphics descriptor, last binding or draw.'
        }
    }
    if ($Case.Name -cmatch ('^dEQP-VK\.binding_model\.shader_access\.' +
        'primary_cmd_buf\.bind\.(with_template\.)?(combined_image_)?' +
        'sampler_(im)?mutable\.(vertex|fragment)\.' +
        '(single_descriptor|descriptor_array)\.'))
    {
        $Array = $Case.Name -clike '*.descriptor_array.*'
        $Separate = $Case.Name -cmatch '\.sampler_(im)?mutable\.'
        $Fixed = [int]($Case.Name -clike '*_immutable.*')
        if ($Case.GraphicsDraws -ne 1 -or !$Case.ImageReads -or
            $Text -cnotmatch ($Prefix + "$Api draw vertices=24 instances=1 " +
                'depth=0 indexed=0 discard=0\r?$') -or
            $Text -cnotmatch ($Prefix + "$Api image read format=37 " +
                'width=128 height=128 pitch=512\r?$') -or
            ($Separate -and $Text -cnotmatch ($Prefix +
                'Graphics image t0 format=37 storage=0\r?$')) -or
            (!$Separate -and $Array -and $Text -cnotmatch ($Prefix +
                'Pixel array slot=0 textures=2 states=2\r?$')) -or
            (!$Separate -and !$Array -and !$Case.Samples))
        {
            throw 'Missing graphics sample, array, draw or result.'
        }
        for ($N = 0; $Separate -and $N -le [int]$Array; ++$N)
        {
            $Slot = 15 - $N
            if ($Text -cnotmatch ($Prefix + "Graphics sampler s$Slot " +
                "immutable=$Fixed element=$N\r?$"))
            {
                throw 'Missing graphics sampler or wrong array element.'
            }
        }
    }
    $Assembly = $Case.Name -cmatch (
        '^dEQP-VK\.pipeline\.monolithic\.input_assembly\.' +
        'primitive_(restart|topology)\.index_type_uint(16|32)\.' +
        '(no_restart_|restart_all_|restart_disabled_)?triangle_strip$')
    $Bytes = 4
    $Restart = 0
    if ($Assembly)
    {
        $Bytes = [int]$Matches[2] / 8
        $Restart = [int]($Matches[1] -ceq 'restart' -and
            $Matches[3] -cne 'restart_disabled_')
    }
    $Basic = $Case.Name -cmatch (
        '^dEQP-VK\.draw\.renderpass\.basic_draw\.draw_indexed\.' +
        'triangle_strip\.\d+$')
    $Indexed = $Case.Name -cmatch (
        '^dEQP-VK\.draw\.renderpass\.indexed_draw\.draw_(instanced_)?' +
        'indexed_triangle_(strip|list)(_offset_(minus_one|negative_large))?' +
        '(_with_bind_offset)?(_with_alloc_offset)?$')
    $Simple = $Case.Name -cmatch (
        '^dEQP-VK\.draw\.renderpass\.simple_draw\.simple_draw_' +
        '(instanced_)?triangle_(strip|list)$')
    if (!($Assembly -or $Basic -or $Indexed -or $Simple)) { return }
    if (!$Case.GraphicsDraws -or !$Case.ImageReads -or !$Case.Completions)
    {
        throw 'Missing draw, image readback or completion.'
    }
    if (!$Simple -and $Case.Name.Contains('triangle_strip'))
    {
        $Pattern = $Prefix + 'Indexed strip count=(\d+) ' +
            "indexBytes=$Bytes restart=$Restart\r?$"
        $Strips = [regex]::Matches($Text, $Pattern)
        $Widen = $Bytes -eq 2 -and !$Restart
        $Stream = $Prefix + "$Api stream output R16 to R32 count="
        $Expected = if ($Widen) { $Strips.Count } else { 0 }
        if ($Strips.Count -ne $Case.GraphicsDraws -or
            [regex]::Matches($Text, $Stream).Count -ne $Expected)
        {
            throw 'Missing indexed strip or inconsistent stream output.'
        }
        foreach ($Strip in $Strips)
        {
            $Count = $Strip.Groups[1].Value
            if (($Widen -and $Text -cnotmatch ($Stream + "$Count\r?$")) -or
                $Text -cnotmatch ($Prefix + "$Api draw vertices=$Count " +
                    'instances=\d+ depth=\d indexed=1 discard=0\r?$'))
            {
                throw 'Missing matching GPU index conversion or indexed draw.'
            }
        }
    }
    if ($Indexed -or $Simple)
    {
        $Base = if ($Simple) { 2 }
            elseif ($Case.Name.Contains('offset_minus_one')) { -1 }
            elseif ($Case.Name.Contains('offset_negative_large')) { -13 }
            else { 13 }
        $Instance = if ($Case.Name.Contains('instanced')) { 2 } else { 0 }
        if ($Text -cnotmatch ($Prefix + "Vertex base=$Base " +
            "instance=$Instance indexed=$([int]$Indexed)\r?$"))
        {
            throw 'Missing vertex or instance base.'
        }
    }
}

function Confirm-DepthImages($Case, $Text, $Prefix, $Api)
{
    $Name = $Case.Name
    $Mips = $Name -cmatch ('^dEQP-VK\.pipeline\.monolithic\.render_to_image\.' +
        'core\.2d\.mipmap\.(r8g8b8a8_unorm|r32g32b32a32_sfloat)(_d16_unorm)?$')
    if ($Mips)
    {
        $Depth = $Name.EndsWith('_d16_unorm')
        $Color, $Stride = if ($Name.Contains('r8g8b8a8')) { 37, 4 }
            else { 109, 16 }
        if ($Case.GraphicsDraws -ne 6 -or $Case.DepthDraws -ne 6 * [int]$Depth)
        {
            throw 'Missing mip level draws.'
        }
        for ($Level = 0; $Level -lt 6; ++$Level)
        {
            $W = [Math]::Max(1, 44 -shr $Level)
            $H = [Math]::Max(1, 23 -shr $Level)
            $Size = "mip=$Level size=${W}x$H\r?$"
            if ($Text -cnotmatch ($Prefix +
                "Framebuffer format=$Color $Size") -or
                ($Depth -and $Text -cnotmatch ($Prefix +
                    "Framebuffer format=124 $Size")) -or
                $Text -cnotmatch ($Prefix + "$Api image read format=$Color " +
                    "width=$W height=$H pitch=$($W * $Stride)\r?$"))
            {
                throw "Missing mip attachment or readback: $Level"
            }
        }
        if (!$Depth) { return }
    }
    $Precise = $Name -cmatch (
        '^dEQP-VK\.glsl\.precise\.extended_instructions\.' +
        '(cross|distance|dot|mix|smoothstep)_highp_highp$')
    $Compare = $Name -cmatch (
        '^dEQP-VK\.pipeline\.monolithic\.depth\.format\.' +
        '(d16_unorm|d32_sfloat)\.compare_ops\.triangle_list_(?!.*bounds)')
    $Sample = $Name -cmatch ('^dEQP-VK\.pipeline\.monolithic\.sampler\.' +
        'view_type\.2d\.format\.(d16_unorm|d32_sfloat)\.' +
        '(mag_filter|min_filter|mipmap|address_modes)\.(?!.*compute)')
    $Array = $Name -cmatch ('\.core\.image_to_image\.array\.' +
        'array_to_array_whole_mipmap_(d16_unorm|d32_sfloat)$')
    $Copy = $Name -cmatch ('\.core\.(image_to_image|blit_image)\.' +
        'all_formats\.depth_stencil\.(2d|2d_to_2d)\.' +
        '(d16_unorm_d16_unorm|d32_sfloat_d32_sfloat)\.')
    $Shadow = $Name -cmatch ('^dEQP-VK\.texture\.shadow\.2d\.[^.]+\.' +
        '(?!sparse_)(\w+)_(d16_unorm|d32_sfloat)$')
    if ($Shadow)
    {
        $Operations = 'never','less','equal','less_or_equal','greater',
            'not_equal','greater_or_equal','always'
        $Op = 1 + [array]::IndexOf($Operations, $Matches[1])
        if (!$Op -or $Text -cnotmatch ($Prefix +
            "$Api comparison sampler op=$Op\r?$"))
        {
            throw 'Missing native depth comparison sampler.'
        }
    }
    if (!($Precise -or $Compare -or $Sample -or $Array -or $Copy -or
        $Shadow -or $Mips))
    {
        return
    }
    $Format, $Resource, $View, $Bytes = 126, 39, 40, 4
    if ($Name.Contains('d16_unorm'))
    {
        $Format, $Resource, $View, $Bytes = 124, 53, 55, 2
    }
    $Dsv = $Prefix + "$Api depth format=$Format resource=$Resource " +
        "dsv=$View mip=0\r?$"
    if ($Text -cnotmatch $Dsv -or !$Case.ImageReads -or !$Case.Completions)
    {
        throw 'Missing native depth view, readback or completion.'
    }
    if ($Precise -or $Compare)
    {
        $Draws = if ($Precise) { 2 } else { 4 }
        if ($Case.DepthDraws -ne $Draws -or $Text -cnotmatch ($Prefix +
            "Framebuffer format=$Format mip=0 ") -or $Text -cnotmatch (
            $Prefix + "$Api image read format=37 "))
        {
            throw 'Missing depth attachment, draws or color readback.'
        }
    }
    if (($Sample -or $Shadow) -and (!$Case.GraphicsDraws -or
        !$Case.ImageUploads -or $Text -cnotmatch ($Prefix +
            "Sample slot=\d+ format=$Format\r?$")))
    {
        throw 'Missing depth sampling evidence.'
    }
    if ($Compare -or $Copy -or $Array)
    {
        $Reads = [regex]::Matches($Text, $Prefix + "$Api image read " +
            "format=$Format width=(\d+) height=\d+ pitch=(\d+)\r?$")
        if (!$Reads.Count -or ($Reads | Where-Object {
            [uint32]$_.Groups[2].Value -ne $Bytes * [uint32]$_.Groups[1].Value
        }))
        {
            throw 'Missing or incorrectly sized depth readback.'
        }
    }
    if (($Array -or $Copy) -and (!$Case.ImageUploads -or !$Case.Blits -or
        $Text -cnotmatch ($Prefix + "Blit from=$Format to=$Format filter=0 ")))
    {
        throw 'Missing nearest depth transfer.'
    }
    if ($Copy -and $Name.Contains('.image_to_image.') -and
        $Text -cnotmatch ($Prefix + "Depth copy format=$Format srcMip=0 " +
            'dstMip=0\r?$'))
    {
        throw 'Missing depth copy.'
    }
    if ($Array)
    {
        for ($Level = 0; $Level -lt 6; ++$Level)
        {
            $Pattern = $Prefix + "Depth copy format=$Format " +
                "srcMip=$Level dstMip=$Level\r?$"
            if ([regex]::Matches($Text, $Pattern).Count -ne 16)
            {
                throw 'Missing depth array layer or mip copy.'
            }
        }
    }
}

function Confirm-Execution
{
    param($Case, [string]$Text)

    $Case.InstanceChain = $Text.Contains(
        'vkCreateInstance layer callstack setup to:')
    $Case.DeviceChain = $Text.Contains(
        'vkCreateDevice layer callstack setup to:')
    $Case.LayerObserved = $Text -match (
        'Loading layer library|Insert(?:ed)? (?:instance|device) layer')
    $Case.Fatal = [regex]::Match($Text, '(?m)^FATAL ERROR: [^\r\n]+').Value
    $Api = 'D3D' + $Driver.Substring(6)
    $Prefix = "(?m)^\[$Api\] "
    $Case.InstanceModules = @([regex]::Matches($Text,
        $Prefix + 'Module instance ([^\r\n]+)') |
        ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
    $Case.DeviceModules = @([regex]::Matches($Text,
        $Prefix + 'Module device ([^\r\n]+)') |
        ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
    $Case.CompilerModules = @([regex]::Matches($Text,
        $Prefix + 'Module compiler ([^\r\n]+)') |
        ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
    $Adapters = [regex]::Matches($Text, $Prefix + 'Adapter (type=[^\r\n]+)')
    $Case.AdapterErrors = @([regex]::Matches($Text,
        $Prefix + 'Adapter selection failed: (0x[\dA-Fa-f]+)') |
        ForEach-Object { $_.Groups[1].Value })
    $Case.Adapters = @($Adapters | ForEach-Object {
        $_.Groups[1].Value } | Sort-Object -Unique)
    $Instance = $Prefix + 'vkCreateInstance api=1\.1 '
    $Case.Instances = [regex]::Matches($Text, $Instance).Count
    $Case.Properties2Instances = [regex]::Matches($Text,
        $Instance + 'properties2=1').Count
    $Case.Features2Queries = [regex]::Matches($Text,
        $Prefix + 'vkGetPhysicalDeviceFeatures2KHR').Count
    $Case.CoreFeatures2 = [regex]::Matches($Text,
        $Prefix + 'vkGetPhysicalDeviceFeatures2 core\r?$').Count
    $Case.CoreProperties2 = [regex]::Matches($Text,
        $Prefix + 'vkGetPhysicalDeviceProperties2 core api=1\.1\.0\r?$').Count
    $Group = $Prefix + 'vkEnumeratePhysicalDeviceGroupsKHR groups=1 devices=1'
    $Case.DeviceGroups = [regex]::Matches($Text, $Group).Count
    $Case.Devices = [regex]::Matches($Text,
        $Prefix + 'vkCreateDevice queues=').Count
    $Case.Enumerations = [regex]::Matches($Text,
        $Prefix + 'vkEnumeratePhysicalDevices count=1').Count
    $Case.Native = @([regex]::Matches($Text,
        $Prefix + 'D3D1[01]CreateDevice[^\r\n]+') |
        ForEach-Object { $_.Value })
    $Mode = Get-ComputeMode $Case $Text $Prefix $Api `
        $DisableDirectCompute $FeatureLevel
    $Modes = [regex]::Matches($Text, $Prefix + 'Compute mode=([^\r\n]+)')
    $Case.ComputeModes = @($Modes | ForEach-Object {
        $_.Groups[1].Value } | Sort-Object -Unique)
    $Profile = $Case.ComputeProfile
    $Case.Shaders = [regex]::Matches($Text,
        $Prefix + "Compute profile=$Profile verified local=").Count
    $Case.Dispatches = [regex]::Matches($Text,
        $Prefix + 'Dispatch groups=').Count
    $Draws = [regex]::Matches($Text, $Prefix +
        'DrawInstanced groups=\d+,\d+,\d+ expected=(\d+) VSInvocations=(\d+)')
    $Case.VertexDispatches = $Draws.Count
    $Storage = if ($Case.PointCompute) { 'point' } else { 'raw' }
    $Case.StorageReads = [regex]::Matches($Text,
        $Prefix + "$Api $Storage readback bytes=[1-9]\d*").Count
    $Case.StorageShaders = [regex]::Matches($Text,
        $Prefix + "Compute profile=$Profile verified local=.+ storage=1").Count
    $Case.Completions = [regex]::Matches($Text,
        $Prefix + "${Api}_QUERY_EVENT complete").Count
    $Case.VertexShaders = [regex]::Matches($Text,
        $Prefix + "Graphics profile=vs_$($Case.ShaderModel) verified").Count
    $Case.PixelShaders = [regex]::Matches($Text,
        $Prefix + "Graphics profile=ps_$($Case.ShaderModel) verified").Count
    $Case.ImageBlits = [regex]::Matches($Text,
        $Prefix + 'Image blit complete srcMip=').Count
    $Case.Blits = [regex]::Matches($Text,
        $Prefix + "$Api blit vertices=3 instances=1 ").Count
    $Case.Blends = [regex]::Matches($Text,
        $Prefix + "$Api blend mask=").Count
    $Case.SeparateAlpha = [regex]::Matches($Text,
        $Prefix + "$Api blend mask=\d+ separate=1").Count
    $Case.Swizzles = [regex]::Matches($Text,
        $Prefix + 'BGRA transfer swizzle').Count
    $Case.GraphicsDraws = [regex]::Matches($Text,
        $Prefix + "$Api draw vertices=").Count - $Case.Swizzles
    $Case.IndexedStrips = [regex]::Matches($Text,
        $Prefix + 'Indexed strip count=').Count
    $Case.WidenedIndices = [regex]::Matches($Text,
        $Prefix + "$Api stream output R16 to R32 count=").Count
    $Case.VertexBases = [regex]::Matches($Text, $Prefix + 'Vertex base=').Count
    $Case.DiscardDraws = [regex]::Matches($Text,
        $Prefix + "$Api draw vertices=.* discard=1").Count
    $Case.CacheHits = [regex]::Matches($Text,
        $Prefix + 'Graphics DXBC cache hit stage=').Count
    $Case.Texels = [regex]::Matches($Text,
        $Prefix + 'Uniform texel slot=').Count
    $Case.DepthDraws = [regex]::Matches($Text,
        $Prefix + "$Api draw vertices=\d+ instances=\d+ depth=1").Count
    $Case.ImageUploads = [regex]::Matches($Text,
        $Prefix + "$Api image upload format=").Count
    $Case.ImageReads = [regex]::Matches($Text,
        $Prefix + "$Api image read format=").Count
    $Case.Uniforms = [regex]::Matches($Text, $Prefix + 'Uniform slot=').Count
    $Case.Samples = [regex]::Matches($Text, $Prefix + 'Sample slot=').Count
    $Case.PixelArrays = [regex]::Matches($Text,
        $Prefix + 'Pixel array slot=\d+ textures=\d+ states=[1-9]\d*').Count
    $Case.Templates = [regex]::Matches($Text,
        $Prefix + 'vkUpdateDescriptorSetWithTemplate entries=[1-9]\d*').Count
    $Case.Surfaces = [regex]::Matches($Text, $Prefix + 'Win32 surface ').Count
    $Case.Swapchains = [regex]::Matches($Text,
        $Prefix + 'DXGI swapchain \d').Count
    $Case.Acquires = [regex]::Matches($Text, $Prefix + 'Acquire image=').Count
    $Case.BinarySubmits = [regex]::Matches($Text,
        $Prefix + 'Binary wait=').Count
    $Case.Presents = [regex]::Matches($Text, $Prefix + 'DXGI Present hr=').Count
    $Case.PresentOk = [regex]::Matches($Text,
        $Prefix + 'DXGI Present hr=0x00000000\r?$').Count
    $Case.Allocations = [regex]::Matches($Text,
        $Prefix + 'Native allocation bytes=').Count
    $Case.Frees = [regex]::Matches($Text,
        $Prefix + 'Free allocation bytes=').Count
    $Case.Mappings = [regex]::Matches($Text, $Prefix + 'Map offset=').Count
    $Case.Uploads = [regex]::Matches($Text,
        $Prefix + "$Api UpdateSubresource bytes=").Count
    $Case.Copies = [regex]::Matches($Text,
        $Prefix + "$Api CopySubresourceRegion bytes=").Count
    $Transfers = [regex]::Matches($Text, $Prefix +
        'Transfer (Copy|Fill|Update) source=\d+ destination=\d+ bytes=(\d+)')
    $Case.TransferBytes = 0L
    $Case.Transfers = @($Transfers | ForEach-Object {
        $Case.TransferBytes += [long]$_.Groups[2].Value
        $_.Groups[1].Value
    })
    $Paths = [regex]::Matches($Text, $Prefix +
        'Transfer path source=(visible|local|inline) ' +
        'destination=(visible|local) bytes=(\d+)')
    $Case.LocalCopies = 0
    $Case.VisibleBytes = 0L
    foreach ($Route in $Paths)
    {
        if ($Route.Groups[2].Value -ceq 'visible')
        {
            $Case.VisibleBytes += [long]$Route.Groups[3].Value
        }
        elseif ($Route.Groups[1].Value -ceq 'local')
        {
            ++$Case.LocalCopies
        }
    }
    $Case.MirrorBytes = 0L
    foreach ($Read in [regex]::Matches($Text, $Prefix +
        'Local mirror download offset=\d+ bytes=(\d+)'))
    {
        $Case.MirrorBytes += [long]$Read.Groups[1].Value
    }
    $Reads = [regex]::Matches($Text,
        $Prefix + "$Api staging readback bytes=(\d+)")
    $Case.Readbacks = $Reads.Count
    $Case.ReadbackBytes = 0L
    foreach ($Read in $Reads)
    {
        $Case.ReadbackBytes += [long]$Read.Groups[1].Value
    }
    $Entry = $Api + 'CreateDevice'
    $Level = if ($FeatureLevel -ceq '11_0') { '0xB000' } else { '0xA000' }
    $Expected = "[$Api] $Entry requested=$Level actual=$Level"
    $Selection = if ($Index.Length) { "hardware index=$Index" } else { 'warp' }
    $Selected = $Prefix + "Selected $Selection\r?$"
    $AdapterPattern = "^type=$Backend vendor=0x.+ luid=.+ compute=[01] name=.+"
    if (!$Case.InstanceChain -or $Case.LayerObserved -or !$Case.Instances -or
        !$Case.Enumerations -or $Case.AdapterErrors.Count -or
        $Case.Adapters.Count -ne 1 -or
        $Case.Adapters[0] -notmatch $AdapterPattern -or
        $Modes.Count -ne $Case.Native.Count -or
        $Case.ComputeModes.Count -ne 1 -or
        $Case.ComputeModes[0] -cnotin @($Mode,'unavailable') -or
        ($Case.Adapters[0].Contains(' compute=1 ') -ne
            ($Case.ComputeModes[0] -ceq $Mode)) -or
        [regex]::Matches($Text, $Selected).Count -ne $Case.Instances -or
        $Adapters.Count -ne $Case.Native.Count -or
        $Case.Native.Count -ne ($Case.Instances + $Case.Devices) -or
        @($Case.Native | Where-Object { $_ -cne $Expected }).Count -or
        (Compare-Object $ExpectedModules $Case.InstanceModules))
    {
        throw 'Unverified loader, layers, modules, adapter or feature level.'
    }
    $Request = 'vkCreateInstance: applicationName: "deqp"' +
        '.*apiVersion: ([0-9.]+)'
    $Case.InstanceRequest = [regex]::Match($Text, $Request).Groups[1].Value
    if ($Text.Contains('[CTS-INSTANCE10]') -or $Text.Contains('[CTS-PROPERTIES2]') -or
        $Case.InstanceRequest -cne '1.4.0' -or
        !$Case.CoreProperties2 -or !$Case.CoreFeatures2)
    {
        throw 'Missing original CTS instance request or Vulkan 1.1 core queries.'
    }
    $Case.InstanceVerified = $true
    if (!$Case.Devices -or
        (Compare-Object $ExpectedModules $Case.DeviceModules))
    {
        throw 'No verified logical device.'
    }
    $Case.Isolation = Assert-IcdLayerIsolation $Text
    if ($Case.Qpa)
    {
        $Identity = 'vendor=0x{0:X4} device=0x{1:X4}' -f `
            $Case.Qpa.Vendor, $Case.Qpa.Device
        if (!$Case.Adapters[0].Contains($Identity))
        {
            throw 'QPA and DXGI adapter identities differ.'
        }
    }
    if ($Case.Qpa -and $Case.Qpa.Status -ceq 'Pass')
    {
        if ($Case.CompilerModules.Count -or $Case.Shaders -or
            $Case.VertexShaders -or $Case.PixelShaders)
        {
            $Allowed = foreach ($Directory in @([Environment]::SystemDirectory,
                (Split-Path $Library -Parent)))
            {
                Join-Path $Directory 'D3DCompiler_47.dll'
                Join-Path $Directory 'D3DCompiler_43.dll'
            }
            if ($Case.CompilerModules.Count -ne 1 -or
                $Case.CompilerModules[0] -notin $Allowed)
            {
                throw 'Missing, mixed or unexpected shader compiler module.'
            }
        }
        if ($Case.Presents -ne $Case.PresentOk)
        {
            throw 'Not all DXGI presents returned S_OK.'
        }
        if ($Case.Name -ceq 'dEQP-VK.wsi.win32.swapchain.render.basic' -and
            (!$Case.Surfaces -or !$Case.Swapchains -or
                $Case.Acquires -ne 600 -or $Case.GraphicsDraws -ne 600 -or
                $Case.BinarySubmits -ne 600 -or $Case.PresentOk -ne 600 -or
                $Case.Completions -lt 1200))
        {
            throw 'Incomplete 600-frame swapchain rendering evidence.'
        }
        Confirm-DrawInputs $Case $Text $Prefix $Api
        Confirm-FanDraws $Case $Text $Prefix $Api
        Confirm-DepthImages $Case $Text $Prefix $Api
        Confirm-PointDraw $Case $Text $Prefix $Api
        $Internal = $Case.Swizzles + $Case.Blits
        # The nocolor stencil cases have no fragment shader. Verify their
        # actual face draws, DSV and stencil readback rather than assuming
        # every non-discarding graphics pipeline needs a pixel stage.
        $StencilOnly = $Case.Name -clike ('dEQP-VK.pipeline.monolithic.' +
            'stencil.nocolor.format.d32_sfloat_s8_uint.states.*')
        if ($StencilOnly -and ($Case.PixelShaders -or $Internal -or
            $Case.VertexShaders -ne 4 -or $Case.DepthDraws -ne 16 -or
            $Case.GraphicsDraws -ne 16 -or $Case.Completions -lt 2 -or
            $Text -cnotmatch ($Prefix + "$Api image read format=130 " +
                'width=32 height=32 pitch=32\r?$') -or
            [regex]::Matches($Text, $Prefix +
                'Stencil split triangles=2 instances=1\r?$').Count -ne 4))
        {
            throw 'Missing stencil-only face coverage.'
        }
        if ($Case.GraphicsDraws -lt $Case.DiscardDraws -or
            (($Case.GraphicsDraws -or $Internal) -and
                (!$Case.VertexShaders -or !$Case.Completions)) -or
            (($Case.GraphicsDraws -gt $Case.DiscardDraws -or
                $Internal) -and !$Case.PixelShaders -and !$StencilOnly))
        {
            throw 'Missing reflected graphics stages or completion.'
        }
        if ($Case.Name -match '^dEQP-VK\.memory\.allocation\.basic\.' -and
            ($Case.Name -notmatch '\.count_(\d+)$' -or
                $Case.Allocations -lt [int]$Matches[1] -or
                $Case.Frees -ne $Case.Allocations))
        {
            throw 'Missing native allocation or matching free.'
        }
        if ($Case.Name -match '\.core\.blit_image\.' -and
            (!$Case.ImageBlits -or $Case.Blits -lt $Case.ImageBlits -or
                !$Case.ImageReads -or !$Case.ImageUploads -or
                $Case.Blits -ne [regex]::Matches($Text,
                    $Prefix + 'Blit from=').Count))
        {
            throw 'Missing native blit or readback.'
        }
        if ($Case.Name -match '\.monolithic\.blend\.format\..+\.states\.')
        {
            Confirm-BlendDraws $Case $Text $Prefix $Api
        }
        if ($Case.Name -cmatch ('^dEQP-VK\.texture\.compressed\.' +
            '(etc2|eac)_\w+_block_2d_(compute_)?n?pot(_mip1)?(_compute)?$'))
        {
            Confirm-EtcDraw $Case $Text $Prefix $Api
        }
        if ($Case.Name -match
            '\.(buffer_to_image|image_to_buffer)\.2d_images\.' -and
            (!$Case.ImageUploads -or !$Case.ImageReads -or !$Case.Completions))
        {
            throw 'Missing native image upload, readback or completion.'
        }
        if ($Case.Name -match '^dEQP-VK\.binding_model\.shader_access\.' -and
            $Case.Name -match '\.primary_cmd_buf\.bind\.' -and
            $Case.Name -match '\.(vertex|fragment)\.single_descriptor\.' -and
            (!$Case.GraphicsDraws -or !$Case.ImageReads -or
                ($Case.Name -match '\.uniform_buffer\.' -and !$Case.Uniforms) -or
                ($Case.Name -match '\.uniform_texel_buffer\.' -and
                    !$Case.Texels) -or
                ($Case.Name -match '\.combined_image_sampler_' -and
                    !$Case.Samples)))
        {
            throw 'Missing descriptor binding, draw or image readback.'
        }
        if ($Case.Name -like 'dEQP-VK.binding_model.shader_access.*' -and
            $Case.Name -like '*.primary_cmd_buf.bind.with_template.*' -and
            (!$Case.Templates -or ($Case.Name -match
                '\.combined_image_sampler_\w+\.fragment\.descriptor_array\.' -and
                (!$Case.PixelArrays -or !$Case.GraphicsDraws -or
                    !$Case.ImageReads))))
        {
            throw 'Missing template update or sampled array execution.'
        }
        if ($Case.Name -ceq 'dEQP-VK.compute.pipeline.device_group.dispatch_base' -and
            ($Text -cnotmatch ($Prefix + 'vkCmdDispatchBase origin=.*[1-9]') -or
                $Text -cnotmatch ($Prefix + 'Compute uniform slot=') -or
                $Text -cnotmatch ($Prefix + 'Compute submit complete dispatches=') -or
                !$Case.StorageReads))
        {
            throw 'Missing dispatch origin, uniform, submit or GPU output.'
        }
        if ($Case.Name -like 'dEQP-VK.memory.mapping.*' -and !$Case.Mappings)
        {
            throw 'Missing host mapping.'
        }
        foreach ($Draw in $Draws)
        {
            if ($Draw.Groups[1].Value -eq '0' -or
                $Draw.Groups[1].Value -cne $Draw.Groups[2].Value)
            {
                throw "$Api pipeline statistics do not match dispatch."
            }
        }
        $Store = $Case.Name -cmatch (
            '^dEQP-VK\.image\.store\.with_format\.(1d|2d|3d|buffer)\.' +
            '(r32_sfloat|r8g8b8a8_unorm)(_constant|_minalign)?$')
        $Buffers = $Case.Name -cmatch (
            '^dEQP-VK\.compute\.pipeline\.basic\.(copy_ssbo|ssbo_rw)_')
        $Push = $Case.Name -ceq ('dEQP-VK.pipeline.monolithic.' +
            'push_constant.compute_pipeline.simple_test')
        if (($Buffers -or $Push) -and
            ($Text -notmatch ($Prefix + 'Compute submit complete dispatches=') -or
                ($Buffers -and $Text -notmatch ($Prefix +
                    'Compute inputs=[1-9]\d* ')) -or
                ($Push -and $Text -notmatch ($Prefix +
                    'Compute inputs=\d+ push=1 '))))
        {
            throw 'Missing SSBO input, compute push or submission.'
        }
        if (($Store -or $Buffers -or $Push -or
            $Case.Name -like '*.basic.max_local_size_*') -and
            (!$Case.StorageReads -or !$Case.StorageShaders -or
                ($Case.PointCompute -and (!$Case.PixelShaders -or
                    $Text -notmatch 'PSInvocations=[1-9]\d*'))))
        {
            throw 'Missing GPU storage or readback evidence.'
        }
        $Case.CheckCompute = $false
        $Case.EmptyIndirect = $false
        Confirm-ComputeWork $Case $Text $Prefix $Api $Storage
        Confirm-ReplayCases $Case $Text $Prefix $Api $Storage
        if ($Case.Name -cmatch ('^dEQP-VK\.binding_model\.descriptor_copy\.' +
            'compute\.storage_(image|texel_buffer)_array2$'))
        {
            $Case.CheckCompute = $true
            Confirm-StorageArray $Case $Text $Prefix $Api $Storage
        }
        if ($Case.Qpa.Contains('Large'))
        {
            Confirm-LargeTransfer $Case $Text $Prefix $Api
        }
        if (($Store -or $Case.CheckCompute -or
            $Case.Name -like 'dEQP-VK.compute.*') -and
            (!$Case.Shaders -or $Case.ComputeModes.Count -ne 1 -or
                $Case.ComputeModes[0] -cne $Mode -or
                (!$Case.EmptyIndirect -and (!$Case.Completions -or
                    ($Case.PointCompute -and !$Case.VertexDispatches) -or
                    (!$Case.PointCompute -and !$Case.Dispatches)))))
        {
            throw "Missing reflected $Profile, native execution or completion."
        }
        $Operation = if ($Case.Name -like '*.buffer_to_buffer*.*') { 'Copy' }
            elseif ($Case.Name -like '*.fill_buffer_*') { 'Fill' }
            elseif ($Case.Name -like '*.update_buffer_*') { 'Update' }
        if ($Operation -and $Case.Transfers -cnotcontains $Operation)
        {
            throw "Missing $Operation transfer."
        }
        $Copies = @($Case.Transfers | Where-Object { $_ -ceq 'Copy' }).Count
        if ($Paths.Count -ne $Transfers.Count -or
            $Case.Completions -lt $Case.Readbacks -or
            $Case.VisibleBytes + $Case.MirrorBytes -ne $Case.ReadbackBytes -or
            $Case.Copies -lt ($Case.Readbacks + $Copies))
        {
            throw 'Missing transfer route, completion or staging readback.'
        }
        $LastEvent = $Text.LastIndexOf("[$Api] ${Api}_QUERY_EVENT complete")
        for ($N = 0; $N -lt $Transfers.Count; ++$N)
        {
            $Start = $Transfers[$N].Index
            $Route = $Paths[$N]
            $Source = $Route.Groups[1].Value
            $IsCopy = $Case.Transfers[$N] -ceq 'Copy'
            if ($Start -ge $Route.Index -or $Route.Index -ge $LastEvent -or
                ($N -and $Start -le $Paths[$N-1].Index) -or
                $Route.Groups[3].Value -cne $Transfers[$N].Groups[2].Value -or
                $IsCopy -eq ($Source -ceq 'inline'))
            {
                throw 'Unverified transfer route or GPU completion.'
            }
            $Body = $Text.Substring($Start, $Route.Index - $Start)
            if (($Source -cne 'local' -and
                !$Body.Contains("[$Api] $Api UpdateSubresource bytes=")) -or
                ($IsCopy -and
                    !$Body.Contains("[$Api] $Api CopySubresourceRegion bytes=")))
            {
                throw 'Missing native upload or copy.'
            }
        }
    }
    $Case.DeviceVerified = $true
}

if ($Backend -eq 'warp' -and $PSBoundParameters.ContainsKey('AdapterIndex'))
{
    throw 'AdapterIndex applies only to hardware.'
}
if (!$Cases.Count -or @($Cases | Sort-Object -Unique).Count -ne $Cases.Count)
{
    throw 'Specify distinct CTS cases.'
}
if ($FeatureLevel -ceq '11_0' -and
    ($Driver -ne 'Yukari11' -or $DisableDirectCompute))
{
    throw 'FL11_0 requires Yukari11 with DirectCompute.'
}
$Backend = $Backend.ToLowerInvariant()
$Driver = 'Yukari' + $Driver.Substring(6)
$Index = ''
if ($Backend -eq 'hardware')
{
    $Index = $AdapterIndex.ToString(
        [Globalization.CultureInfo]::InvariantCulture)
}
if (!$RunName)
{
    $Stamp = [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmssfff')
    $RunName = "$Driver-$Stamp"
}
$Root = Join-Path $YukariPaths.Runs $RunName
if (Test-Path -LiteralPath $Root)
{
    throw 'Choose a fresh CTS run name.'
}
$Repository = $YukariPaths.Repository
$Cts = $YukariPaths.Cts
$Build = Read-CtsInstallation
$Executable = Join-Path $Cts 'deqp-vk.exe'
$Package = $YukariPaths.Loader
$Loader = Get-TestLoader
$DriverFiles = Get-YukariDriverFiles $Driver
$Library = $DriverFiles.Library
$Manifest = $DriverFiles.Manifest
$Inputs = @($Library, $Manifest, $DriverFiles.Original,
    $Loader, $Executable, $PSCommandPath,
    (Join-Path $PSScriptRoot 'YukariComputeEvidence.ps1'),
    (Join-Path $PSScriptRoot 'YukariResourceEvidence.ps1'),
    (Join-Path $PSScriptRoot 'YukariLimitsEvidence.ps1'),
    (Join-Path $PSScriptRoot 'YukariFormatEvidence.ps1'),
    (Join-Path $PSScriptRoot 'YukariColorEvidence.ps1'),
    (Join-Path $PSScriptRoot 'YukariSharedEvidence.ps1'),
    (Join-Path $PSScriptRoot 'YukariLaneEvidence.ps1'),
    (Join-Path $PSScriptRoot 'YukariReplayEvidence.ps1'),
    (Join-Path $PSScriptRoot 'YukariBoundsEvidence.ps1'),
    (Join-Path $PSScriptRoot 'IcdEnvironment.ps1'),
    (Join-Path $PSScriptRoot 'ToolSupport.ps1'),
    (Join-Path $Package 'Manifest.json'), (Join-Path $Cts 'Manifest.json'),
    (Join-Path $Cts 'BuildResults.json'))
$Inputs += @(Resolve-CtsCaseLists -Cases $Cases)
Assert-ToolSpace -Paths $Root
New-Item -ItemType Directory -Path $Root | Out-Null
$ExpectedModules = @($Executable, $Loader, $Library)
$ReportPath = Join-Path $Root 'Results.json'
$Report = [ordered]@{
    Scope = 'Isolated Vulkan CTS cases, not a conformance submission'
    Status = 'Running'
    Tag = $Build.Tag
    Revision = $Build.Revision
    Driver = $Driver
    Backend = $Backend
    AdapterIndex = $Index
    FeatureLevel = $FeatureLevel
    DisableDirectCompute = [bool]$DisableDirectCompute
    EntryMode = 'Direct'
    DeviceApi = $DriverFiles.ApiVersion
    Inputs = @(foreach ($Path in $Inputs | Sort-Object -Unique)
    {
        New-ToolFileRecord $Path $Repository 'Repository'
    })
    Cases = @()
}
foreach ($Name in $Cases)
{
    $Directory = Join-Path $Root ('Case{0:D3}' -f $Report.Cases.Count)
    $Prefix = Join-Path $Directory 'Process'
    $Qpa = Join-Path $Directory 'Case.qpa'
    $Case = [ordered]@{
        Name = $Name
        Status = 'Incomplete'
        Errors = @()
        Qpa = $null
        Fatal = ''
        Devices = 0
        InstanceVerified = $false
        DeviceVerified = $false
    }
    $Environment = Get-IcdEnvironment -Manifest $Manifest -Backend $Backend `
        -FeatureLevel $FeatureLevel -AdapterIndex $Index
    if ($DisableDirectCompute) { $Environment.YUKARI_DISABLE_DIRECTCOMPUTE = '1' }
    $Environment.VK_LOADER_DEBUG = 'all'
    $Environment.TEMP = $Directory
    $Environment.TMP = $Directory
    $Arguments = ('--deqp-case={0} --deqp-log-filename=Case.qpa ' +
        '--deqp-vk-library-path="{1}" --deqp-vk-device-id=1 ' +
        '--deqp-archive-dir="{2}"') -f $Name, $Loader, $Cts
    try
    {
        Invoke-ToolProcess -Executable $Executable -Arguments $Arguments `
            -WorkingDirectory $Directory -LogPrefix $Prefix `
            -Environment $Environment -TimeoutSeconds $TimeoutSeconds `
            -MinimumFreeBytes 2GB | Out-Null
    }
    catch
    {
        if (!(Test-Path -LiteralPath "$Prefix.json"))
        {
            throw
        }
    }
    $Process = [IO.File]::ReadAllText("$Prefix.json") | ConvertFrom-Json
    $Case.ExitCode = $Process.ExitCode
    $Case.AbortReason = $Process.AbortReason
    $Log = [IO.File]::ReadAllText("$Prefix.stderr.txt")
    $Case.QpaPresent = Test-Path -LiteralPath $Qpa
    if ($Case.QpaPresent)
    {
        $Case.QpaBytes = (Get-Item -LiteralPath $Qpa).Length
        try
        {
            $Case.Qpa = Read-Result $Qpa $Name $Log
        }
        catch
        {
            $Case.Errors += $_.Exception.Message
        }
    }
    try
    {
        Confirm-Execution $Case $Log
    }
    catch
    {
        $Case.Errors += $_.Exception.Message
    }
    if ($Process.AbortReason)
    {
        $Case.Status = 'Aborted'
    }
    elseif ($Process.ExitCode -eq -1 -and $Case.Fatal -and !$Case.Devices)
    {
        $Case.Status = 'StartupFailed'
    }
    elseif ($Process.ExitCode -lt 0)
    {
        $Case.Status = 'ProcessException'
        $Case.ExceptionCode = '0x{0:X8}' -f $Process.ExitCode
    }
    elseif (!$Case.Qpa)
    {
        $Case.Status = 'NoCaseResult'
    }
    elseif ($Case.Qpa.Status -cne 'Pass')
    {
        $Case.Status = $Case.Qpa.Status
    }
    elseif (!$Process.ExitCode -and !$Case.Errors.Count -and
        $Case.DeviceVerified -and !$Case.Fatal)
    {
        $Case.Status = 'Pass'
    }
    $Case.Files = @(foreach ($Path in @("$Prefix.json", "$Prefix.stdout.txt",
        "$Prefix.stderr.txt", $Qpa))
    {
        if (Test-Path -LiteralPath $Path)
        {
            New-ToolFileRecord $Path $Root 'Run'
        }
    })
    $Report.Cases += $Case
    $Report | ConvertTo-Json -Depth 8 |
        Set-Content -LiteralPath $ReportPath -Encoding UTF8
    Write-Host "$Name : $($Case.Status) (exit $($Case.ExitCode))"
}
foreach ($File in $Report.Inputs)
{
    $Path = Join-Path $Repository $File.Path
    if ((Get-FileHash -LiteralPath $Path).Hash -ne $File.Sha256)
    {
        $Report.Status = 'InputsChanged'
        $Report | ConvertTo-Json -Depth 8 |
            Set-Content -LiteralPath $ReportPath -Encoding UTF8
        throw "Input changed during execution: $($File.Path)"
    }
}
$Other = @($Report.Cases | Where-Object { $_.Status -cne 'Pass' })
$Report.Status = if ($Other.Count) { 'NotAllPassed' }
    else { 'Passed' }
$Report | ConvertTo-Json -Depth 8 |
    Set-Content -LiteralPath $ReportPath -Encoding UTF8
if ($Other.Count)
{
    throw "CTS cases not passed: $($Other.Count); review $ReportPath"
}
Write-Host "$($Report.Status): $ReportPath"
