# Checks for the pinned upstream compute cases. Keep the expected commands
# independent of the ICD trace, including repeated offsets and empty grids.
. (Join-Path $PSScriptRoot 'YukariSharedEvidence.ps1')
. (Join-Path $PSScriptRoot 'YukariBoundsEvidence.ps1')
. (Join-Path $PSScriptRoot 'YukariLaneEvidence.ps1')
. (Join-Path $PSScriptRoot 'YukariReplayEvidence.ps1')

function Get-ComputeMode($Case, $Text, $Prefix, $Api, [bool]$Disabled,
    $FeatureLevel)
{
    # Derive the expected path from the capability probe and the requested
    # override, not from the command or shader being checked.
    $Case.PointCompute = $Api -ceq 'D3D10'
    $Case.ShaderModel = '4_0'
    if ($FeatureLevel -ceq '11_0')
    {
        if ($Case.PointCompute -or $Disabled -or
            $Text -cmatch ($Prefix + 'DirectCompute 4\.x '))
        {
            throw 'Unexpected downlevel path at FL11_0.'
        }
        $Case.ShaderModel = '5_0'
    }
    elseif ($Api -ceq 'D3D11')
    {
        $Probe = $Prefix + 'DirectCompute 4\.x supported=([01]) disabled=' +
            [int]$Disabled + '\r?$'
        $Probes = [regex]::Matches($Text, $Probe)
        $Support = @($Probes | ForEach-Object { $_.Groups[1].Value } |
            Sort-Object -Unique)
        if ($Probes.Count -ne $Case.Native.Count -or $Support.Count -ne 1)
        {
            throw 'Missing or inconsistent DirectCompute capability probe.'
        }
        $Case.PointCompute = $Disabled -or $Support[0] -ceq '0'
    }
    if ($Case.PointCompute)
    {
        $Case.ComputeProfile = 'vs_4_0'
        $Case.WorkerProfile = 'gs_4_0'
        $Reject = 'Dispatch groups=|\w+ raw readback|DXBC cs_'
        $Mode = 'independent-vertices'
    }
    else
    {
        $Case.ComputeProfile = 'cs_' + $Case.ShaderModel
        $Case.WorkerProfile = $Case.ComputeProfile
        $Reject = 'DrawInstanced groups=|\w+ (point readback|scatter GS)'
        $Mode = 'direct-compute'
    }
    $Reject += '|Compute profile=(?!' + $Case.ComputeProfile + ' )' +
        '|(?:Graphics profile=|DXBC )(?![vcgp]s_' + $Case.ShaderModel + ' )'
    if ($Text -cmatch ($Prefix + "(?:$Reject)"))
    {
        throw 'Unexpected compute path or shader model.'
    }
    return $Mode
}

function Read-IndirectGrid($Node)
{
    $Size = 0
    $Commands = @()
    foreach ($Item in $Node.SelectNodes('.//Text'))
    {
        if ($Item.InnerText -cmatch
            '^GL_DISPATCH_INDIRECT_BUFFER size = (\d+)$')
        {
            $Size = [int]$Matches[1]
        }
        if ($Item.InnerText -cmatch ('^(\d+): offset = (\d+), ' +
            'numWorkGroups = \((\d+), (\d+), (\d+)\)$'))
        {
            if ([int]$Matches[1] -ne $Commands.Count -or
                [int]$Matches[2] % 4 -or [int]$Matches[2] + 12 -gt $Size)
            {
                throw 'Invalid indirect parameters in QPA.'
            }
            $Commands += $Matches[2] + ' groups=' + ($Matches[3,4,5] -join ',')
        }
    }
    if (!$Commands.Count) { throw 'Missing QPA indirect commands.' }
    return [ordered]@{ Bytes = $Size; Commands = $Commands }
}

function Confirm-IndirectGrid($Case, $Text, $Prefix, $Api, $Storage)
{
    $Generated = $Case.Name -clike '*.gen_in_compute.*'
    $Grid = $Case.Qpa.Indirect
    $Items = [regex]::Split($Text, $Prefix + 'Dispatch indirect offset=')
    $Empty = @{
        empty_command = '0,0,0'; empty_command_x = '0,1,1'
        empty_command_y = '1,0,1'; empty_command_z = '1,1,0'
    }[$Case.Name.Split('.')[-1]]
    $Calls = [int]$Generated
    if (!$Empty) { $Calls += $Grid.Commands.Count }
    $Native = if ($Case.PointCompute) { 'DrawInstanced' } else { 'Dispatch' }
    $Read = $Prefix + "$Api $Storage readback bytes="
    $Done = $Prefix + "${Api}_QUERY_EVENT complete"
    $Work = $Prefix + 'Compute work groups='
    $Execute = $Prefix + "$Native groups=1,1,1 "
    $Before = $Items[0]
    if ($Items.Count -ne $Grid.Commands.Count + 1 -or
        $Case.StorageShaders -ne (1 + [int]$Generated) -or
        $Case.Shaders -ne $Case.StorageShaders -or
        $Case.StorageReads -ne $Calls -or
        $Case.Dispatches + $Case.VertexDispatches -ne $Calls -or
        $Case.Completions -ne $Calls -or
        [regex]::Matches($Text, $Work).Count -ne $Calls -or
        [regex]::Matches($Text, $Execute).Count -ne $Calls -or
        ($Empty -and ($Grid.Commands.Count -ne 1 -or
            $Grid.Commands[0] -cne "0 groups=$Empty")))
    {
        throw 'Indirect command, execution or completion count mismatch.'
    }
    if ($Generated)
    {
        $Pattern = $Work + '1,1,1 passes=1 batch=0\r?$[\s\S]*?' + $Execute +
            '[\s\S]*?' + $Done + '[\s\S]*?' + $Read + $Grid.Bytes + '\r?$'
        if ($Before -cnotmatch $Pattern -or ($Case.PointCompute -and
            $Before -cnotmatch ($Prefix + 'SM4 geometry stream parameter ')))
        {
            throw 'Missing GPU generation before indirect parameter read.'
        }
    }
    elseif ($Before -cmatch $Work -or $Before -cmatch $Read)
    {
        throw 'Unexpected compute work before uploaded indirect command.'
    }
    for ($N = 0; $N -lt $Grid.Commands.Count; ++$N)
    {
        $Expected = $Grid.Commands[$N]
        $Part = $Items[$N + 1]
        if ($Part -cnotmatch ('^' + [regex]::Escape($Expected) + '\r?\n'))
        {
            throw 'Indirect parameter read differs from QPA.'
        }
        $Groups = ($Expected -split ' groups=')[1]
        if (!$Empty -and ($Groups -cmatch '(^|,)0(,|$)' -or
            $Part -cnotmatch ($Work + $Groups + ' passes=1 batch=[1-9]') -or
            $Part -cnotmatch ($Execute + '[\s\S]*?' + $Done +
                '[\s\S]*?' + $Read + '16\r?$')))
        {
            throw 'Missing execution of nonempty indirect command.'
        }
    }
    $Case.IndirectReads = $Grid.Commands.Count
    # Only an uploaded, exactly matched empty command has no GPU work.
    return ($Calls -eq 0)
}

function Confirm-OrderedBatches($Case, $Text, $Prefix)
{
    $Works = [regex]::Matches($Text, $Prefix +
        'Compute work groups=([1-9]\d*),([1-9]\d*),([1-9]\d*) ' +
        'passes=([1-9]\d*) batch=(\d+)\r?$')
    $Batches = [regex]::Matches($Text, $Prefix +
        'Ordered batch origin=(\d+),(\d+),(\d+) groups=([1-9]\d*)\r?$')
    $Submits = [regex]::Matches($Text, $Prefix +
        'Compute submit complete dispatches=([1-9]\d*)\r?$')
    $Submitted = 0
    foreach ($Submit in $Submits) { $Submitted += [int]$Submit.Groups[1].Value }
    if ($Works.Count -ne $Submitted -or !$Submitted -or
        $Submits[$Submits.Count - 1].Index -lt $Works[$Submitted - 1].Index)
    {
        throw 'Missing compute work or submission.'
    }
    $Declared = @{}
    foreach ($Match in [regex]::Matches($Text, $Prefix +
        'SM4 ordered [^\r\n]* batch=(\d+)\r?$'))
    {
        $Declared[[long]$Match.Groups[1].Value] = $true
    }
    $ExpectedReads = 0L
    $Next = 0
    foreach ($Work in $Works)
    {
        $X = [long]$Work.Groups[1].Value
        $Y = [long]$Work.Groups[2].Value
        $Count = $X * $Y * [long]$Work.Groups[3].Value
        $Passes = [int]$Work.Groups[4].Value
        $Capacity = [long]$Work.Groups[5].Value
        if ($Passes -gt 1 -and $Text -cnotmatch
            ($Prefix + "Compute storage passes=$Passes\r?$"))
        {
            throw 'Missing output replay.'
        }
        if (!$Capacity)
        {
            $ExpectedReads += $Passes
            continue
        }
        if (!$Declared.ContainsKey($Capacity))
        {
            throw 'Undeclared ordered batch size.'
        }
        for ($First = 0L; $First -lt $Count; $First += $Capacity)
        {
            if ($Next -ge $Batches.Count) { throw 'Missing ordered batch.' }
            $Batch = $Batches[$Next++]
            $A = [long]$Batch.Groups[1].Value
            $B = [long]$Batch.Groups[2].Value
            $C = [long]$Batch.Groups[3].Value
            if ($Batch.Index -lt $Work.Index -or $A -ge $X -or $B -ge $Y -or
                $A + $X * ($B + $Y * $C) -ne $First -or
                [long]$Batch.Groups[4].Value -ne
                    [Math]::Min($Count - $First, $Capacity))
            {
                throw 'Incorrect ordered batch origin or coverage.'
            }
            $ExpectedReads += $Passes
        }
    }
    if ($Next -ne $Batches.Count -or $Case.StorageReads -ne $ExpectedReads)
    {
        throw 'Incorrect batch or storage readback count.'
    }
    $Case.OrderedBatches = $Next
    $Case.ComputeWork = $Submitted
}

function Confirm-DynamicBuffers($Case, $Text, $Prefix)
{
    $Name = $Case.Name
    $Offsets = [regex]::Matches($Text, $Prefix +
        'Dynamic offset set=(\d+) binding=(\d+) element=(\d+) bytes=(\d+)\r?$')
    if ($Name -clike '*.basic.unbound_dynamic_buffer_descriptor_set')
    {
        if ($Offsets.Count -ne 2 -or
            $Offsets[0].Value.TrimEnd() -cnotlike
                '*set=0 binding=0 element=0 bytes=0' -or
            $Offsets[1].Value.TrimEnd() -cnotlike
                '*set=2 binding=0 element=0 bytes=0')
        {
            throw 'Unexpected offsets across an unbound set.'
        }
        return
    }
    $Compute = $Name -clike '*.compute.*'
    $Sets = @(0)
    if ($Name -clike '*.multiple_descriptor_sets.*') { $Sets += 1 }
    if ($Name -clike '*.multiple_discontiguous_descriptor_sets.*')
    {
        $Sets += 2
    }
    $Array = $Name -clike '*.descriptor_array.*'
    $Index = 0
    foreach ($Set in $Sets)
    {
        $First = [int]($Compute -and !$Set)
        $Bindings = @($First)
        if ($Array) { $Bindings += $First }
        if ($Name -clike '*.multiple_arbitrary_descriptors.*')
        {
            $Bindings = @(32766,65534)
        }
        if ($Name -clike '*.multiple_contiguous_descriptors.*')
        {
            $Bindings += $First + 1
        }
        if ($Name -clike '*.multiple_discontiguous_descriptors.*')
        {
            $Bindings += $First + 2
        }
        for ($N = 0; $N -lt $Bindings.Count; ++$N)
        {
            $Element = if ($Array) { $N } else { 0 }
            $Bytes = 512 + 256 * ($Index % 2)
            $Expected = "set=$Set binding=$($Bindings[$N]) " +
                "element=$Element bytes=$Bytes"
            if ($Index -ge $Offsets.Count -or
                !$Offsets[$Index].Value.TrimEnd().EndsWith($Expected))
            {
                throw 'Unexpected dynamic offset order, element or bytes.'
            }
            ++$Index
        }
    }
    if ($Offsets.Count -ne $Index -or ($Array -and $Text -cnotmatch
        ($Prefix + "SM4 descriptor array elements=$Index\r?$")) -or
        (!$Compute -and (!$Case.GraphicsDraws -or !$Case.ImageReads -or
            !$Case.Uniforms)) -or ($Compute -and
            $Name -clike '*.uniform_buffer_dynamic.compute.*' -and
            $Text -cnotmatch ($Prefix + 'Compute uniform slot=')))
    {
        throw 'Missing descriptor array or dynamic binding evidence.'
    }
}

# Inspect the module containing the exchange, not the other copy programs
# in the same QPA. SPIR-V IDs are local to a single module.
function Read-ExchangeUse($Node)
{
    $Programs = @($Node.SelectNodes('.//SpirVAssemblySource') |
        Where-Object { $_.InnerText -cmatch '\bOpAtomicExchange\b' })
    if ($Programs.Count -ne 1) { throw 'Ambiguous exchange program.' }
    $Source = $Programs[0].InnerText
    $Ops = [regex]::Matches($Source,
        '(?m)^(%\d+) = OpAtomicExchange %\d+ (%\d+) %\d+ %\d+ %\d+\r?$')
    if ($Ops.Count -ne 1 -or $Source -cnotmatch ('(?m)^' +
        $Ops[0].Groups[2].Value + ' = OpImageTexelPointer ') -or
        $Source -cnotmatch 'OpTypeImage %\d+ Buffer 0 0 0 2 R32u?i\b')
    {
        throw 'Missing original buffer image atomic exchange.'
    }
    $Id = $Ops[0].Groups[1].Value
    return [regex]::Matches($Source, $Id + '\b').Count -gt 1
}

function Confirm-ExchangeWrites($Case, $Text, $Prefix, $Api, $Storage)
{
    # An exchange with no observer of the old value needs no read SRV.
    # Still require every original invocation, replay, write and completion.
    $Path = $Prefix + 'Compute output set=0 binding=0 bytes=256\r?\n' +
        $Prefix + 'Compute work groups=320,1,1 passes=1 batch=128\r?\n'
    foreach ($First in 0,128,256)
    {
        $Count = [Math]::Min(128, 320 - $First)
        $Path += $Prefix + "Ordered batch origin=$First,0,0 groups=$Count\r?\n"
        if ($Case.PointCompute)
        {
            for ($Skip = 0; $Skip -lt $Count; $Skip += 96)
            {
                $Points = [Math]::Min(97, $Count - $Skip)
                $More = [int]($Points -eq 97)
                $Pixels = if ($Backend -ceq 'warp') { $Points * 4 }
                    else { $Points }
                $Path += $Prefix + 'DrawInstanced groups=1,1,1 expected=1 ' +
                    "VSInvocations=1 PSInvocations=$Pixels draws=1\r?\n" +
                    $Prefix + "${Api}_QUERY_EVENT complete\r?\n" + $Prefix +
                    "$Api scatter GSInvocations=1 points=$Points " +
                    "skip=$Skip more=$More\r?\n"
            }
        }
        else
        {
            $Path += $Prefix + 'Dispatch groups=1,1,1 first=0 logical=1 ' +
                'plane=0/1 planes=1 stripes=1\r?\n' + $Prefix +
                'D3D11_QUERY_EVENT complete\r?\n'
        }
        $Path += $Prefix + "$Api $Storage readback bytes=256\r?\n"
    }
    $Path += $Prefix + 'Compute submit complete dispatches=1\r?$'
    if ($Case.Qpa.ExchangeUsed -isnot [bool] -or $Case.Qpa.ExchangeUsed -or
        $Case.ComputeWork -ne 1 -or $Case.OrderedBatches -ne 3 -or
        $Case.StorageReads -ne 3 -or $Text -cnotmatch $Path)
    {
        throw 'Unverified exchange result use, stores or native batches.'
    }
}

# The upstream overwrite case records four different push states before a
# single submit. Each writes one texel of the same 2x2 RGBA8_UINT image.
function Confirm-PushOverwrite($Case, $Text, $Prefix, $Api, $Storage)
{
    $Native = if ($Case.PointCompute) { 'DrawInstanced' } else { 'Dispatch' }
    $Grid = $Prefix + 'Compute work groups=1,1,1 passes=1 batch=0\r?\n' +
        $Prefix + "$Native groups=1,1,1 [^\r\n]+\r?\n" +
        $Prefix + "${Api}_QUERY_EVENT complete\r?$"
    $Image = 'format=41 width=2 height=2 pitch=8\r?$'
    if ($Case.StorageShaders -ne 1 -or $Case.StorageReads -ne 4 -or
        $Case.Dispatches + $Case.VertexDispatches -ne 4 -or
        $Text -cnotmatch ($Prefix + 'SM4 packed push member=3 words=4\r?$') -or
        $Text -cnotmatch ($Prefix +
            'Compute submit complete dispatches=4\r?$') -or
        $Text -cnotmatch ($Prefix + "$Api image read " + $Image))
    {
        throw 'Missing packed push, storage work, submit or final image.'
    }
    foreach ($Pattern in $Grid,
        ($Prefix + 'Compute integer image extent=2,2 bytes=16 slot=1\r?$'),
        ($Prefix + 'Compute inputs=\d+ push=1 aliases=0 lanes=1 '),
        ($Prefix + "$Api $Storage readback bytes=16\r?$"),
        ($Prefix + "$Api image upload " + $Image))
    {
        if ([regex]::Matches($Text, $Pattern).Count -ne 4)
        {
            throw 'Incomplete push overwrites or storage image publication.'
        }
    }
}

function Confirm-ComputeWork($Case, $Text, $Prefix, $Api, $Storage)
{
    Confirm-SubgroupWork $Case $Text $Prefix $Api $Storage
    $Name = $Case.Name
    if ($Name -ceq ('dEQP-VK.pipeline.monolithic.' +
        'push_constant.compute_pipeline.overwrite'))
    {
        $Case.CheckCompute = $true
        Confirm-PushOverwrite $Case $Text $Prefix $Api $Storage
        return
    }
    $Dynamic = $Name -cmatch ('^dEQP-VK\.binding_model\.shader_access\.' +
        'primary_cmd_buf\.bind\.(with_template\.)?(uniform|storage)' +
        '_buffer_dynamic\.(compute|vertex|fragment)\..*' +
        '\.offset_view_nonzero_dynamic_nonzero$')
    $Formats = @{
        r8g8b8a8_uint=41; r8g8b8a8_sint=42; r8g8b8a8_unorm=37
        r8g8b8a8_snorm=38; a2b10g10r10_unorm_pack32=64
        r16g16b16a16_sfloat=97
        r16g16b16a16_uint=95; r16g16b16a16_sint=96
        r32_uint=98; r32_sint=99; r32_sfloat=100
        r32g32_uint=101; r32g32_sint=102; r32g32_sfloat=103
        r32g32b32a32_uint=107; r32g32b32a32_sint=108; r32g32b32a32_sfloat=109
    }
    $Token = $Name.Split('.')[-1] -creplace
        '(_constant|_single_layer|_minalign(_uniform)?)$',''
    $Format = $Formats[$Token]
    $Unit = if ($Format -in 107,108,109) { 16 }
        elseif ($Format -in 95,96,97,101,102,103) { 8 } else { 4 }
    if ($Format -and $Name -cmatch ('^dEQP-VK\.api\.image_clearing\.core\.' +
        'clear_color_image\.(2d|3d)\.optimal\.single_layer\.\w+_[us]int$'))
    {
        $Volume = $Matches[1] -ceq '3d'
        $Planes = if ($Volume) { 35 } else { 9 }
        $Clears = [regex]::Matches($Text, $Prefix +
            "Integer clear format=$Format level=(\d+) bits=[0-9A-F]{8}\r?$")
        if ($Clears.Count -ne 9 -or $Case.GraphicsDraws -ne $Planes -or
            $Case.ImageReads -ne $Planes -or $Case.Completions -lt $Planes)
        {
            throw 'Missing exact integer clear path.'
        }
        for ($N = 0; $N -lt 9; ++$N)
        {
            $Size = 256 -shr $N
            $Depth = if ($Volume) { [Math]::Max(1, 16 -shr $N) } else { 1 }
            for ($Z = 0; $Z -lt $Depth; ++$Z)
            {
                $Slice = if ($Volume) { " slice=$Z" } else { '' }
                if ([int]$Clears[$N].Groups[1].Value -ne $N -or
                    $Text -cnotmatch ($Prefix + "$Api image read " +
                        "format=$Format width=$Size height=$Size pitch=" +
                        ($Size * $Unit) + $Slice + '\r?$'))
                {
                    throw 'Missing integer mip clear or readback.'
                }
            }
        }
        return
    }
    if ($Dynamic -or
        $Name -clike '*.basic.unbound_dynamic_buffer_descriptor_set')
    {
        Confirm-DynamicBuffers $Case $Text $Prefix
        if ($Dynamic -and $Name -cnotlike '*.compute.*') { return }
    }
    $Indirect = $Name -cmatch ('^dEQP-VK\.compute\.pipeline\.' +
        'indirect_dispatch\.(gen_in_compute|upload_buffer)\.') -and
        $Name -cnotlike '*_device_address'
    $Glsl = $Name -cmatch ('^dEQP-VK\.glsl\.atomic_operations\.' +
        '\w+_(un)?signed_compute(_shared)?$')
    $Asm = $Name -cmatch ('^dEQP-VK\.spirv_assembly\.instruction\.compute\.' +
        '(opatomic(_return_values|_storage_buffer)?\.|signed_op\.\w+atomic)')
    $AtomicImage = $Name -cmatch ('^dEQP-VK\.image\.atomic_operations\.\w+' +
        '\.(1d|2d|3d|1d_array|2d_array|cube|buffer)\.(no)?transfer\.' +
        'normal_read\.normal_img\.r32u?i_' +
        '(end_result|intermediate_values)$')
    $Qualifiers = $Name -cmatch ('^dEQP-VK\.image\.qualifiers\.' +
        '(coherent|volatile)\.2d\.r32u?i$')
    $Typed = $Format -and $Name -cmatch ('^dEQP-VK\.image\.' +
        '(load_store|store)\.with_format\.' +
        '(1d|2d|3d|buffer|1d_array|2d_array|cube)\.\w+$')
    $IntegerLookup = $Name -cmatch ('^dEQP-VK\.glsl\.opaque_type_indexing\.' +
        'sampler\.const_(expression|literal)\.compute\.[iu]sampler' +
        '(1d|2d|3d|cube)(array)?$')
    $Image = $AtomicImage -or $Typed -or $Qualifiers -or $Name -cmatch (
        '\.basic\.(copy_image_to_ssbo|copy_ssbo_to_image|image_)')
    $Layout = $Name -cmatch '^dEQP-VK\.memory_model\.shared\.[a-z_]+\.\d+$'
    $Fence = $Name -cmatch ('^dEQP-VK\.memory_model\.' +
        '(message_passing|write_after_read)\.core11\.u32\.coherent\.' +
        'fence_fence\.atomicwrite\.workgroup\.payload_nonlocal\.workgroup\.' +
        'guard_nonlocal\.workgroup\.comp$')
    $Uniform = $Name -ceq
        'dEQP-VK.graphicsfuzz.two-nested-for-loops-with-returns'
    $Math = $Name -cmatch ('^dEQP-VK\.glsl\.builtin\.function\.common\.' +
        '(isnan|isinf|floatbitstouint|uintbitstofloat)\.' +
        '(float|uint|u?vec[234])_highp_compute$')
    $Group = $Name -cmatch ('^dEQP-VK\.(graphicsfuzz\.' +
        '([^.]*barrier[^.]*|loops-breaks-returns)|' +
        'compute\.pipeline\.basic\.(branch_past_barrier|shared_var_\w+)|' +
        'spirv_assembly\.instruction\.compute\.workgroup_memory\.' +
        '(float32|int32|uint32))$')
    $Views = $Name -cmatch ('^dEQP-VK\.binding_model\.shader_access\.' +
        'primary_cmd_buf\.bind\.(with_template\.)?((combined_image_sampler|' +
        'sampler)_(im)?mutable|storage_image|(uniform|storage)_texel_buffer)' +
        '\.compute\..*\.(offset_(non)?zero|((1d|2d)(_array)?|cube|3d)' +
        '(_base_(slice|mip))?)$')
    $Extra = $Name -cmatch ('^dEQP-VK\.(compute\.pipeline\.builtin_var\.|' +
        'pipeline\.monolithic\.spec_constant\.compute\.|' +
        'spirv_assembly\.instruction\.compute\.(multiple_shaders|' +
        'pointer_parameter|empty_struct|variable_init\.private)\.)')
    $Bounds = $Name -clike 'dEQP-VK.robustness.buffer_access.compute.*' -and
        $Name -cnotlike '*.r64_*'
    $Dimensions = $Name -cmatch ('^dEQP-VK\.image\.image_size\.' +
        '(1d|2d|3d|1d_array|2d_array|cube|buffer)\.' +
        '(readonly|writeonly|readonly_writeonly)_\d+(x\d+){0,2}$')
    $Limits = $Name -clike ('dEQP-VK.pipeline.monolithic.' +
        'descriptor_limits.compute_shader.*')
    if (!$Indirect -and !$Dynamic -and !$Glsl -and !$Asm -and !$Image -and
        !$Group -and !$Views -and !$Extra -and !$Bounds -and !$Limits -and
        !$Dimensions -and !$IntegerLookup -and !$Layout -and !$Fence -and
        !$Math -and !$Uniform -and
        $Name -cnotlike 'dEQP-VK.compute.pipeline.basic.*') { return }
    $Case.CheckCompute = $true
    if ($Name -clike '*.basic.empty_shader') { return }
    $Expected = if ($Layout) { '0 0 0 1 1' }
        elseif ($Fence) { '2 0 0 1 0' }
        elseif ($Glsl -and $Name.EndsWith('_shared')) { '3 0 0 2 0' }
        elseif ($Glsl) { '0 3 0 0 0' }
        elseif ($AtomicImage) { '0 0 1 0 0' }
        elseif ($Qualifiers) { '0 0 0 2 1' }
        elseif ($Name -clike '*.spec_constant.compute.local_size.*')
            { '1 0 0 2 1' }
        elseif ($Name -clike '*.basic.image_atomic_op_*') { '0 0 1 1 1' }
        elseif ($Name -clike '*.basic.shared_atomic_op_*') { '1 0 0 1 0' }
        elseif ($Name -clike '*.basic.atomic_barrier_sum_small') { '3 0 0 2 0' }
        elseif ($Name -clike '*.basic.ssbo_local_barrier_*') { '0 0 0 2 1' }
        elseif ($Name -clike '*.basic.branch_past_barrier') { '0 0 0 1 0' }
        elseif ($Indirect -or $Asm -or $Name -cmatch ('\.basic\.' +
            '(ssbo_cmd_barrier_|image_barrier_|indirect_after_base_dispatch|' +
            'empty_workgroup_)')) { '0 1 0 0 0' }
    if ($Expected)
    {
        $Orders = [regex]::Matches($Text, $Prefix + 'SM4 ordered ' +
            'sharedAtomics=(\d+) bufferAtomics=(\d+) imageAtomics=(\d+) ' +
            'barriers=(\d+) storageFence=(\d+) lanes=[1-9]\d* batch=\d+\r?$')
        if ($Orders.Count -ne 1 -or
            ($Orders[0].Groups[1..5].Value -join ' ') -cne $Expected -or
            $Text -cnotmatch ($Prefix + 'Compute profile=.* phases=1\r?$') -or
            ($Case.PointCompute -and $Text -cnotmatch
                ($Prefix + 'Graphics profile=gs_4_0 verified ')))
        {
            throw 'Missing ordered atomics or barrier phases.'
        }
    }
    if (!$Case.StorageShaders -or ($Case.PointCompute -and !$Case.PixelShaders))
    {
        throw 'Missing reflected storage pipeline.'
    }
    if ($Indirect -and (Confirm-IndirectGrid $Case $Text $Prefix $Api $Storage))
    {
        if ($Text -cmatch ($Prefix + '(Ordered batch |Compute submit |' +
            'Compute output |DrawInstanced |Dispatch groups=)'))
        {
            throw 'Unexpected execution for empty indirect grid.'
        }
        $Case.EmptyIndirect = $true
        return
    }
    Confirm-OrderedBatches $Case $Text $Prefix
    if ($Layout)
    {
        Confirm-SharedLayout $Case $Text $Prefix $Api $Storage
        return
    }
    if ($Fence)
    {
        Confirm-WorkgroupFence $Case $Text $Prefix $Api $Storage
        return
    }
    if ($Math)
    {
        $Width = if ($Name -cmatch 'vec([234])_') { [int]$Matches[1] }
            else { 1 }
        $Bytes = if ($Width -eq 3) { 1600 } else { 400 * $Width }
        if ($Text -cnotmatch ($Prefix + 'DXBC \w+ words=t0\r?$') -or
            $Text -cnotmatch ($Prefix +
                "Compute output set=0 binding=1 bytes=$Bytes\r?$"))
        {
            throw 'Missing FP32 input or storage output.'
        }
        Confirm-SingleGrid $Case $Text $Prefix $Api $Storage 100 1 `
            (100 * $Width) $Bytes 0 0 ($Width -eq 1)
        return
    }
    if ($Uniform)
    {
        $Path = $Prefix + 'Compute work groups=7,3,4 passes=1 batch=0\r?\n'
        if ($Case.PointCompute)
        {
            $Pixels = if ($Backend -ceq 'warp') { 336 } else { 84 }
            $Path += $Prefix + 'DrawInstanced groups=7,3,4 expected=84 ' +
                "VSInvocations=84 PSInvocations=$Pixels draws=1\r?\n"
        }
        else
        {
            $Path += $Prefix + 'Dispatch groups=7,12,1 first=0 logical=7 ' +
                'plane=0/4 planes=4 stripes=1\r?\n'
        }
        $Path += $Prefix + "${Api}_QUERY_EVENT complete\r?\n" + $Prefix +
            "$Api $Storage readback bytes=44\r?\n" + $Prefix +
            'Compute submit complete dispatches=1\r?$'
        if ($Case.StorageReads -ne 1 -or $Text -cnotmatch $Path)
        {
            throw 'Missing uniform invocation grid or storage output.'
        }
    }
    if ($Dimensions)
    {
        Confirm-ImageDimensions $Case $Text $Prefix $Api $Storage
        return
    }
    if ($Bounds)
    {
        Confirm-BufferBounds $Case $Text $Prefix $Api $Storage
        return
    }
    if ($Limits)
    {
        Confirm-DescriptorLimit $Case $Text $Prefix $Api $Storage
        return
    }
    $Native = if ($Case.PointCompute) { 'DrawInstanced' } else { 'Dispatch' }
    $Executed = $Prefix + "$Native groups=[1-9]\d*,[1-9]\d*,[1-9]\d* " +
        '[^\r\n]+\r?\n' + $Prefix + "${Api}_QUERY_EVENT complete\r?$"
    $Completed = [regex]::Matches($Text, $Executed).Count
    if (($Case.OrderedBatches -or $Views -or $Extra -or $Group -or $Typed -or
        $IntegerLookup) -and
        ($Completed -lt $Case.StorageReads -or
            $Completed -ne $Case.Dispatches + $Case.VertexDispatches))
    {
        throw 'Missing completion after ordered native execution.'
    }
    if ($Name -clike '*.basic.empty_workgroup_*')
    {
        $Empty = @{ all='0,0,0'; x='0,2,3'; y='2,0,3'; z='2,3,0' }
        $Grid = $Empty[$Name.Split('_')[-1]]
        if ($Case.ComputeWork -ne 1 -or
            $Text -cnotmatch ($Prefix + "Empty dispatch groups=$Grid\r?$"))
        {
            throw 'Missing empty direct grid or following work.'
        }
    }
    if ($IntegerLookup)
    {
        Confirm-IntegerLookups $Case $Text $Prefix $Api $Storage
    }
    if ($Group)
    {
        Confirm-GroupExecution $Case $Text $Prefix $Api $Storage
    }
    if ($Views)
    {
        Confirm-ComputeViews $Case $Text $Prefix $Api $Storage
    }
    if ($Extra)
    {
        $Plan = switch -Wildcard ($Name)
        {
            '*.pointer_parameter.param_to_*' { 'calls expanded=2 aliased=1' }
            '*.empty_struct.copying.*' { 'composite storage leaves=2' }
            '*.variable_init.private.floatarray'
                { 'composite storage leaves=8' }
            '*.multiple_shaders.shader?'
                { 'compute entries=3 functions=1/3 .*' }
            '*.same_id.test' { 'specialization shared IDs remapped=2' }
            '*.spec_constant.compute.local_size.*'
                { 'shared allocation bytes=4 capacity=32768' }
        }
        if ($Plan -and $Text -cnotmatch ($Prefix + "SM4 $Plan\r?$"))
        {
            throw 'Missing SPIR-V selection, copy, alias or specialization.'
        }
    }
    if (($Name -clike '*.basic.write_ssbo_array' -and
            $Text -cnotmatch ($Prefix + 'SM4 descriptor array elements=2')) -or
        ($Name -cmatch '\.basic\.(webgl_spirv_loop|write_ssbo_array)$' -and
            $Text -cnotmatch ($Prefix + 'SM4 private storage words forwarded')))
    {
        throw 'Missing workgroup or private word forwarding evidence.'
    }
    if (!$Case.StorageReads -or $Case.Completions -lt $Case.StorageReads -or
        $Case.Dispatches + $Case.VertexDispatches -lt $Case.StorageReads -or
        ($Case.PointCompute -and $Text -cnotmatch 'PSInvocations=[1-9]\d*') -or
        (($Glsl -or $Name -clike '*.opatomic_return_values.*' -or
            $Name -clike '*.basic.write_ssbo_array' -or
            ($AtomicImage -and $Name.EndsWith('_intermediate_values'))) -and
            $Text -cnotmatch ($Prefix + 'Compute storage passes=2\r?$')))
    {
        throw 'Missing native storage execution, passes or readback.'
    }
    if ($Name -clike '*.basic.indirect_after_base_dispatch' -and
        ($Case.ComputeWork -ne 2 -or $Text -cnotmatch ($Prefix +
            'vkCmdDispatchBase origin=2,3,4[\s\S]*?readback bytes=4\r?$' +
            '[\s\S]*?' + $Prefix + 'Dispatch indirect offset=0 groups=3,3,1' +
            '[\s\S]*?' + $Prefix + 'Compute work groups=3,3,1 ')))
    {
        throw 'Missing dispatch base or following indirect command.'
    }
    if ($Name -cmatch '\.basic\.(ssbo_cmd|image)_barrier_' -and
        $Case.ComputeWork -ne 2) { throw 'Missing dependent dispatch.' }
    if ($Image)
    {
        if (!$Format)
        {
            $Format = if ($Name -cmatch '\.r32i(_|$)') { 99 } else { 98 }
        }
        if ($Name -clike '*.buffer.*')
        {
            $Offset = if ($Name -clike '*_minalign*') { 4 } else { 0 }
            $Bytes = 64 * $Unit
            $Range = "format=$Format offset=$Offset bytes=$Bytes"
            $Path = $Prefix + 'Compute storage texel '
            $Read = $Text -cmatch ($Path + "$Range write=0\r?$")
            if ($AtomicImage -and $Name -clike '*.exchange.buffer.*')
            {
                if ($Name.EndsWith('_end_result'))
                {
                    Confirm-ExchangeWrites $Case $Text $Prefix $Api $Storage
                }
                elseif (!$Case.Qpa.ExchangeUsed -or !$Read)
                {
                    throw 'Missing observed exchange old value or SRV.'
                }
            }
            elseif ($AtomicImage -and !$Read)
            {
                throw 'Missing atomic texel input.'
            }
            if ($Typed -and $Name -clike '*.load_store.*' -and
                !$Name.EndsWith('_uniform') -and $Text -cnotmatch
                    ($Prefix + "DXBC (gs|vs|cs)_$($Case.ShaderModel) " +
                        'words=t0\r?$'))
            {
                throw 'Missing typed texel word source.'
            }
            if ($Typed -and ($Case.StorageReads -ne 1 -or
                $Text -cnotmatch ($Prefix +
                    'Compute work groups=64,1,1 passes=1 batch=0\r?$') -or
                $Text -cnotmatch ($Prefix +
                    "$Api $Storage readback bytes=$Bytes\r?$")))
            {
                throw 'Missing typed texel dispatch or full output range.'
            }
            if ($Text -cnotmatch ($Path + "$Range write=1\r?$") -or
                ($AtomicImage -and (!$Case.OrderedBatches -or
                    ($Name.EndsWith('_intermediate_values') -and
                        $Text -cnotmatch ($Path + "format=$Format offset=0 " +
                            'bytes=1280 write=1\r?$')))) -or
                ($Name -clike '*.load_store.*' -and
                    ($Name.EndsWith('_uniform') -and
                        ($Text -cnotmatch ($Prefix +
                            "Compute uniform texel t24 $Range\r?$") -or
                        $Text -cnotmatch ($Prefix +
                            "DXBC (cs|vs|gs)_$($Case.ShaderModel) " +
                            'texture=t24 dimension=1\r?$')) -or
                    !$Name.EndsWith('_uniform') -and
                        $Text -cnotmatch ($Path + "$Range write=0\r?$"))))
            {
                throw 'Missing typed texel buffer input or output.'
            }
            return
        }
        $Extent = $Prefix + 'Compute integer image extent=[1-9]\d*,[1-9]\d* '
        $Path = $Prefix + "$Api image "
        if ($Typed -and $Format -in 38,41,42,64,95,96,97,101,102,103)
        {
            Confirm-WordPlanes $Case $Text $Prefix $Api $Storage $Format $Unit
        }
        if (($Format -in 41,42,95,96,98,99,101,102,107,108 -and
                $Text -cnotmatch $Extent) -or
            $Text -cnotmatch ($Path + "read format=$Format ") -or
            $Text -cnotmatch ($Path + "upload format=$Format ") -or
            ($Typed -and $Text -cnotmatch ($Prefix +
                'Compute image view [^\r\n]+ read=0\r?$')))
        {
            throw 'Missing typed integer image transfer or atomic output.'
        }
        if ($AtomicImage)
        {
            Confirm-AtomicView $Case $Text $Prefix $Api $Format
        }
    }
}
