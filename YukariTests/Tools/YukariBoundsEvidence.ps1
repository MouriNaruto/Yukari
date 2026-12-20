# Pinned buffer access tests use one offsets UBO and a 32 x 32 grid. An
# all-out-of-range write must still run the shader and read back the target.
function Read-BufferBounds($Node)
{
    $Bounds = [ordered]@{}
    foreach ($Item in $Node.SelectNodes('Text'))
    {
        if ($Item.InnerText -cmatch
            '^((in|out)(BufferAllocSize|BufferMaxAccessRange|Index)) = (\d+)$')
        {
            $Bounds.Add($Matches[1], [uint32]$Matches[4])
        }
    }
    if ($Bounds.Count -ne 6) { throw 'Incomplete QPA buffer bounds.' }
    return $Bounds
}

function Confirm-SingleGrid($Case, $Text, $Prefix, $Api, $Storage,
    [int]$Width, [int]$Height, [int]$Points, [int]$Bytes,
    [int]$Phases = 0, [int]$Batch = 0, [bool]$Direct = $false)
{
    $Grid = "$Width,$Height,1"
    $Count = $Width * $Height
    $Geometry = $Api -ceq 'D3D10'
    $Stage = if (!$Geometry) { 'cs_4_0' }
        elseif ($Direct) { 'vs_4_0' } else { 'gs_4_0' }
    $Size = if ($Geometry) { 512 } else { 464 }
    $Profile = if ($Geometry) { 'vs_4_0' } else { 'cs_4_0' }
    $Scatter = if ($Geometry) { ' scatter=' + [int](!$Direct) } else { '' }
    $Path = $Prefix + "DXBC $Stage grid=b0 bytes=$Size writable=444 used=1" +
        '\r?$[\s\S]*?' + $Prefix + "Compute profile=$Profile verified " +
        "local=1,1,1 storage=1$Scatter phases=$Phases\r?$[\s\S]*?" + $Prefix +
        "Compute work groups=$Grid passes=1 batch=$Batch\r?\n"
    if ($Geometry)
    {
        if (!$Direct -and $Text -cnotmatch ($Prefix +
            'Graphics profile=gs_4_0 verified '))
        {
            throw 'Missing scatter shader.'
        }
        $Pixels = if ($Backend -ceq 'warp') { 4 * $Points } else { $Points }
        $Path += '[\s\S]*?' + $Prefix + "DrawInstanced groups=$Grid " +
            "expected=$Count VSInvocations=$Count PSInvocations=$Pixels " +
            'draws=1\r?\n' + $Prefix + 'D3D10_QUERY_EVENT complete\r?\n'
        if (!$Direct)
        {
            $Path += $Prefix + "D3D10 scatter GSInvocations=$Count " +
                "points=$Points skip=0 more=0\r?\n"
        }
    }
    else
    {
        $Path += '[\s\S]*?' + $Prefix + "Dispatch groups=$Grid first=0 " +
            "logical=$Width plane=0/1 planes=1 stripes=1\r?\n" + $Prefix +
            'D3D11_QUERY_EVENT complete\r?\n'
    }
    $Path += $Prefix + "$Api $Storage readback bytes=$Bytes\r?\n" + $Prefix +
        'Compute submit complete dispatches=1\r?$'
    if ($Case.StorageReads -ne 1 -or $Case.StorageShaders -ne 1 -or
        $Case.Dispatches + $Case.VertexDispatches -ne 1 -or
        $Case.ComputeWork -ne 1 -or $Text -cnotmatch $Path)
    {
        throw 'Incorrect dispatch metadata, native work or readback.'
    }
}

function Confirm-BufferBounds($Case, $Text, $Prefix, $Api, $Storage)
{
    $Name = $Case.Name
    $Member = $Name -clike '*.vec4_member_copy.*'
    $Texel = $Name -clike '*.texel_copy.*'
    $Write = $Name -clike '*.oob_storage_write*'
    $Raw = $Name -clike '*.oob_storage_read*'
    $Full = if ($Member) { 16 } else { 64 }
    $Outside = $Name -clike '*.out_of_alloc.*'
    $Index = 0
    if ($Outside)
    {
        $Range = if ($Member) { 8 } else { 16 }
        $Index = if ($Member) { 3 } else { 127 }
    }
    elseif ($Name -cmatch '\.range_(\d+)_(byte|texel)s?$')
    {
        $Range = [int]$Matches[1]
        if ($Texel)
        {
            $Unit = if ($Name -clike '*.a2b10g10r10_unorm_pack32.*')
                { 4 } else { 16 }
            $Range *= $Unit
        }
    }
    else { throw 'Unknown buffer access range.' }
    $Size = if ($Write) { $Full } else { $Range }
    $Target = if ($Write) { $Range } else { $Full }
    $Bytes = [Math]::Max(4, $Target)
    $Q = $Case.Qpa.Bounds
    # The allocation includes the last SM4 storage row; the descriptor
    # must still expose only its original bytes. Uniform sizes do not grow.
    $InAllocation = if ($Raw) { ($Size + 15) -band -16 } else { $Size }
    $OutAllocation = if ($Texel) { $Target } else { ($Target + 15) -band -16 }
    if ($Outside -and $Member -and ($Raw -or $Write) -and
        $Text -cnotmatch ($Prefix + 'Buffer requirements bytes=8 binding=16' +
            '\r?\n' + $Prefix + 'Native allocation bytes=16 reserved=65536 ' +
            'total=\d+ type=1\r?\n' + $Prefix + 'Map offset=0 end=16\r?\n' +
            $Prefix + 'Bind offset=0 bytes=8\r?$'))
    {
        throw 'Missing storage padding or logical size.'
    }
    if ($Q.inBufferMaxAccessRange -ne $Size -or
        $Q.outBufferMaxAccessRange -ne $Target -or
        $Q.inBufferAllocSize -lt $Size -or $Q.outBufferAllocSize -lt $Target -or
        $Q.inIndex -ne ($Index * [int]!$Write) -or
        $Q.outIndex -ne ($Index * [int]$Write) -or
        ($Outside -and ($Q.inBufferAllocSize -ne $InAllocation -or
            $Q.outBufferAllocSize -ne $OutAllocation)))
    {
        throw 'Mismatched QPA allocation, descriptor range or index.'
    }
    $Stage = if ($Api -ceq 'D3D10') { 'gs_4_0' } else { 'cs_4_0' }
    $Discard = $Target -lt 4
    if ($Text -cnotmatch ($Prefix + 'vkGetPhysicalDeviceFeatures ' +
        'robustBufferAccess=1\r?$') -or $Text -cnotmatch ($Prefix +
            'Device robustBufferAccess=1\r?$[\s\S]*?' + $Prefix +
            'Robust uniform range=8 words=2\r?$') -or
        $Text -cnotmatch ($Prefix +
            "DXBC $Stage uniform=b[12] bytes=16\r?$") -or
        $Text -cnotmatch ($Prefix +
            "Compute output set=0 binding=1 bytes=$Bytes\r?$") -or
        [regex]::Matches($Text, $Prefix +
            'Storage discard pass=0 writable=0\r?$').Count -ne [int]$Discard)
    {
        throw 'Missing enabled robustness, offset block or output bounds.'
    }
    if ($Texel)
    {
        $Format = if ($Name -clike '*.a2b10g10r10_unorm_pack32.*') { 64 }
            elseif ($Name -clike '*.r32g32b32a32_uint.*') { 107 }
            elseif ($Name -clike '*.r32g32b32a32_sint.*') { 108 }
            else { 109 }
        $View = "format=$Format offset=0 bytes="
        $Source = if ($Raw) { "storage texel $View$Size write=0" }
            else { "uniform texel t24 $View$Size" }
        $Native = if ($Raw) { 'words=t0' } else { 'texture=t24 dimension=1' }
        if ($Text -cnotmatch ($Prefix + "Compute $Source\r?$") -or
            $Text -cnotmatch ($Prefix + "DXBC $Stage $Native\r?$") -or
            $Text -cnotmatch ($Prefix +
                "Compute storage texel $View$Target write=1\r?$"))
        {
            throw 'Incorrect robust texel buffer format, slot or range.'
        }
    }
    else
    {
        $Words = $Size -shr 2
        $Source = if ($Raw) { "storage range=$Size words=$Words write=0" }
            else { "uniform range=$Size words=$Words" }
        $Expected = 1 + [int]($Source -ceq 'uniform range=8 words=2')
        if ([regex]::Matches($Text, $Prefix + "Robust $Source\r?$").Count -ne
            $Expected -or $Text -cnotmatch ($Prefix +
                "Robust storage range=$Target words=" + ($Target -shr 2) +
                ' write=1\r?$') -or ($Raw -and $Text -cnotmatch
                ($Prefix + "DXBC $Stage words=t0\r?$")) -or
            (!$Raw -and [regex]::Matches($Text, $Prefix +
                "DXBC $Stage uniform=b[12] bytes=").Count -ne 2))
        {
            throw 'Incorrect robust uniform or storage buffer range.'
        }
    }
    $Points = if ($Write -and $Outside) { 0 } else { ($Target -shr 2) * 1024 }
    Confirm-SingleGrid $Case $Text $Prefix $Api $Storage 32 32 $Points $Bytes
}

function Confirm-DescriptorLimit($Case, $Text, $Prefix, $Api, $Storage)
{
    $Name = $Case.Name.Split('.')[-1]
    $Kind = $Name -creplace '_\d+$',''
    $Count = [int]$Name.Split('_')[-1] - [int]($Kind -ceq 'storage_buffers')
    $Last = $Count - 1
    $Type = @{samplers=1; sampled_images=2; storage_images=3;
        uniform_buffers=6; storage_buffers=7}[$Kind]
    $Stage = if ($Api -ceq 'D3D10') { 'gs_4_0' } else { 'cs_4_0' }
    $Resource = switch ($Type)
    {
        1 { 'texture=t24 dimension=4'; 'sampler=s0' }
        2 { 'texture=t24 dimension=4' }
        6 { 'uniform=b1 bytes=16' }
        default { 'words=t0' }
    }
    foreach ($Binding in $Resource)
    {
        if ($Text -cnotmatch ($Prefix + "DXBC $Stage $Binding\r?$"))
        {
            throw 'Missing reflected descriptor limit input.'
        }
    }
    if ($Text -cnotmatch ($Prefix + 'Descriptor layout ' +
        "bindings=$Count slots=$Count last=$Last\r?$") -or
        $Text -cnotmatch ($Prefix + 'SM4 descriptor set=0 ' +
            "binding=$Last element=0 type=$Type\r?$") -or
        $Text -cnotmatch ($Prefix +
            'Compute output set=1 binding=0 bytes=16\r?$'))
    {
        throw 'Missing descriptor layout, last input or result buffer.'
    }
    Confirm-SingleGrid $Case $Text $Prefix $Api $Storage 1 1 4 16
}
