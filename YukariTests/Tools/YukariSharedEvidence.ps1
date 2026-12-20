# Additional checks for the original compute cases. The oracle for logical
# sizes, barrier counts and view ranges is the pinned CTS, not the driver.
function Confirm-GroupExecution($Case, $Text, $Prefix, $Api, $Storage)
{
    # Local size, group grid, number of barriers, output bytes, stores/group.
    $Work = switch ($Case.Name.Split('.')[-1])
    {
        'shared_var_single_group' { '3,2,5 1,1,1 1 120 30' }
        'shared_var_multiple_groups' { '3,4,1 2,7,3 1 2016 12' }
        'shared_var_single_invocation' { '1,1,1 1,1,1 1 4 1' }
        'shared_var_multiple_invocations' { '1,1,1 2,5,4 1 160 1' }
        'branch_past_barrier' { '128,1,1 2,1,1 1 1024 128' }
        'barrier-in-loop-with-break' { '16,1,1 1,1,1 1 132 1' }
        'loops-breaks-returns' { '100,1,1 1,1,1 0 20 200' }
        'dead-barriers-in-loops' { '1,1,1 1,1,1 6 4 1' }
        'early-return-and-barrier' { '1,1,1 1,1,1 1 4 1' }
        'two-for-loops-with-barrier-function' { '1,18,6 1,6,2 2 40 108' }
        'unreachable-barrier-in-loops' { '1,1,1 3,1,1 1 16 4' }
        default { '16,4,2 1,1,1 1 512 128' }
    }
    $Local, $Grid, $Barriers, $Bytes, $Points = $Work.Split(' ')
    $A, $B, $C = [int[]]$Local.Split(',')
    $Lanes = $A * $B * $C
    $X, $Y, $Z = [int[]]$Grid.Split(',')
    $Groups = $X * $Y * $Z
    $Stage = if ($Api -ceq 'D3D10') { 'gs_4_0' } else { 'cs_4_0' }
    $Profile = if ($Api -ceq 'D3D10') { 'vs_4_0' } else { 'cs_4_0' }
    $Scatter = if ($Api -ceq 'D3D10') { ' scatter=1' } else { '' }
    $Fuzz = $Case.Name -clike 'dEQP-VK.graphicsfuzz.*'
    if ($Fuzz)
    {
        $Schedule = if ($Case.Name -cmatch
            '\.(dead-barriers-in-loops|early-return-and-barrier)$')
        {
            "single lane barriers=$Barriers"
        }
        else
        {
            "resumable states=[1-9]\d* barriers=$Barriers lanes=$Lanes"
        }
        $State = switch ($Case.Name.Split('.')[-1])
        {
            'loops-breaks-returns' { 'values=0 packedRows=0 scratch=2' }
            'barrier-in-loop-with-break' { 'values=3 packedRows=1 scratch=0' }
            'two-for-loops-with-barrier-function' {
                # One loop-local value no longer crosses a PC transition.
                'values=4 packedRows=3 scratch=2'
            }
        }
        if ($State -and ($Text -cnotmatch ($Prefix +
            "SM4 private $State lanes=$Lanes\r?$") -or ($Barriers -ne '0' -and
            $Text -cnotmatch ($Prefix + "DXBC $Stage indexable=x\d+ " +
                "rows=$Lanes components=4\r?$"))))
        {
            throw 'Missing private lane state.'
        }
        if ($Text -cnotmatch ($Prefix + "SM4 $Schedule\r?$"))
        {
            throw 'Missing resumable or single-lane control flow.'
        }
    }
    else
    {
        $Size = $Lanes * 4
        if ($Text -cnotmatch ($Prefix +
            "SM4 shared allocation bytes=$Size capacity=32768\r?$"))
        {
            throw 'Incorrect workgroup allocation.'
        }
        if ($Lanes -eq 1)
        {
            if ($Text -cnotmatch ($Prefix + 'SM4 workgroup phases lanes=1 '))
            {
                throw 'Missing scalar workgroup phases.'
            }
        }
        else
        {
            $Base = 4096 - $Lanes
            $Bank = [regex]::Matches($Text, $Prefix + "DXBC $Stage " +
                'indexable=(x\d+) rows=1024 components=4\r?$')
            if ($Text -cnotmatch ($Prefix + 'SM4 shared registers=1024 ' +
                "words=$Lanes base=$Base\r?$") -or $Bank.Count -ne 1 -or
                $Text -cnotmatch ($Prefix + "DXBC $Stage bank=" +
                    $Bank[0].Groups[1].Value +
                    ' relativeMoves read=[1-9]\d* write=[1-9]\d*\r?$'))
            {
                throw 'Missing packed bank, address range or indexed moves.'
            }
        }
    }
    if (($Fuzz -or $Lanes -gt 1) -and $Text -cnotmatch ($Prefix +
        'SM4 ordered sharedAtomics=0 bufferAtomics=0 imageAtomics=0 ' +
        "barriers=$Barriers storageFence=0 lanes=$Lanes batch=0\r?$"))
    {
        throw 'Missing ordered workgroup phases.'
    }
    $Pattern = $Prefix + "Compute profile=$Profile verified local=$Local " +
        "storage=1$Scatter phases=1\r?$[\s\S]*?" + $Prefix +
        "Compute work groups=$Grid passes=1 batch=0\r?\n"
    if ($Api -ceq 'D3D10')
    {
        if ($Text -cnotmatch ($Prefix + 'Graphics profile=gs_4_0 verified '))
        {
            throw 'Missing workgroup geometry stage.'
        }
        for ($Skip = 0; $Skip -lt [int]$Points; $Skip += 96)
        {
            $Remaining = [int]$Points - $Skip
            $More = [int]($Remaining -gt 96)
            $Count = $Groups * [Math]::Min(97, $Remaining)
            # WARP counts all four lanes of each rasterization quad.
            # Validate emitted points separately, without that multiplier.
            $Pixels = if ($Backend -eq 'warp') { 4 * $Count } else { $Count }
            $Pattern += '[\s\S]*?' + $Prefix + "DrawInstanced groups=$Grid " +
                "expected=$Groups VSInvocations=$Groups " +
                "PSInvocations=$Pixels draws=1\r?\n" + $Prefix +
                'D3D10_QUERY_EVENT complete\r?\n' +
                $Prefix + "D3D10 scatter GSInvocations=$Groups points=$Count " +
                "skip=$Skip more=$More\r?\n"
        }
    }
    else
    {
        $Height = $Y * $Z
        $Pattern += '[\s\S]*?' + $Prefix + "Dispatch groups=$X,$Height,1 " +
            "first=0 logical=$X plane=0/$Z planes=$Z stripes=1\r?\n" +
            $Prefix + 'D3D11_QUERY_EVENT complete\r?\n'
    }
    $Pattern += $Prefix + "$Api $Storage readback bytes=$Bytes\r?\n" +
        $Prefix + 'Compute submit complete dispatches=1\r?$'
    if ($Case.StorageReads -ne 1 -or $Case.StorageShaders -ne 1 -or
        $Text -cnotmatch $Pattern)
    {
        throw 'Incorrect workgroup execution, replay or readback.'
    }
}

function Confirm-ComputeViews($Case, $Text, $Prefix, $Api, $Storage)
{
    $Name = $Case.Name
    $Stage = if ($Api -ceq 'D3D10') { 'gs_4_0' } else { 'cs_4_0' }
    $Shape = $Name.Split('.')[-1]
    $Array = $Name -clike '*.descriptor_array.*'
    $Sets = if ($Name -cmatch '\.multiple_(discontiguous_)?descriptor_sets\.')
        { 2 } else { 1 }
    $Each = if ($Name -clike '*.single_descriptor.*') { 1 } else { 2 }
    $Count = $Sets * $Each
    $Separate = $Name -cmatch '\.sampler_(im)?mutable\.compute\.'
    $Images = if ($Separate) { $Sets } else { $Count }
    $Immutable = [int]($Name -clike '*_immutable.compute.*')
    if ($Case.StorageReads -ne 1 -or $Case.StorageShaders -ne 1 -or
        $Text -cnotmatch ($Prefix + 'Compute work groups=4,1,1 passes=1 ' +
            'batch=0\r?$') -or $Text -cnotmatch ($Prefix +
            "$Api $Storage readback bytes=64\r?$") -or
        ($Array -and $Text -cnotmatch ($Prefix +
            "SM4 descriptor array elements=$Count\r?$")) -or
        ($Api -ceq 'D3D10' -and ($Text -cnotmatch ($Prefix +
            'Graphics profile=gs_4_0 verified ') -or $Text -cnotmatch
            ($Prefix + 'D3D10 scatter GSInvocations=4 points=16 skip=0 ' +
                'more=0\r?$'))))
    {
        throw 'Missing compute descriptor work, array or output.'
    }
    Confirm-SingleGrid $Case $Text $Prefix $Api $Storage 4 1 16 64
    $TypeId = if ($Separate) { 0 }
        elseif ($Name -clike '*.storage_image.*') { 3 }
        elseif ($Name -clike '*.uniform_texel_buffer.*') { 4 }
        elseif ($Name -clike '*.storage_texel_buffer.*') { 5 }
        else { 1 }
    for ($I = 0; $I -lt $Sets; ++$I)
    {
        $Set = if ($I -and $Name -clike
            '*.multiple_discontiguous_descriptor_sets.*') { 2 } else { $I }
        $Start = [int](!$Set)
        $Pair = $Prefix + "SM4 descriptor set=$Set binding="
        if ($Separate)
        {
            if ($Text -cnotmatch ($Pair + "$Start element=0 type=2\r?$"))
            {
                throw 'Missing independent sampled image descriptor.'
            }
            ++$Start
        }
        $Bindings = if ($Name -clike '*.multiple_arbitrary_descriptors.*')
            { 32766,65534 }
            elseif ($Name -clike '*.multiple_discontiguous_descriptors.*')
                { $Start,($Start + 2) }
            elseif ($Array) { $Start,$Start }
            else { $Start,($Start + 1) }
        for ($J = 0; $J -lt $Each; ++$J)
        {
            $Element = if ($Array) { $J } else { 0 }
            if ($Text -cnotmatch ($Pair + $Bindings[$J] +
                " element=$Element type=$TypeId\r?$"))
            {
                throw 'Missing descriptor set, sparse binding or element.'
            }
        }
    }
    if ($Shape -clike 'offset_*')
    {
        $Offset = if ($Shape -ceq 'offset_zero') { 0 } else { 4 }
        $Range = "format=37 offset=$Offset bytes=256"
        if ($Name -clike '*.storage_texel_buffer.*')
        {
            if ([regex]::Matches($Text, $Prefix +
                "Compute storage texel $Range write=0\r?$").Count -ne $Count)
            {
                throw 'Missing storage texel views.'
            }
            return
        }
        for ($N = 0; $N -lt $Count; ++$N)
        {
            $Slot = $N + 24
            if ($Text -cnotmatch ($Prefix +
                "Compute uniform texel t$Slot $Range\r?$") -or
                $Text -cnotmatch ($Prefix +
                    "DXBC $Stage texture=t$Slot dimension=1\r?$"))
            {
                throw 'Missing uniform texel SRV or range.'
            }
        }
        return
    }
    $Kind = $Shape -creplace '_base_(mip|slice)$',''
    $Type = @{'1d'=0; '2d'=1; '3d'=2; cube=3; '1d_array'=4; '2d_array'=5}
    $View = $Type[$Kind]
    $Dim = @(2,4,8,9,3,5)[$View]
    $Base = [int]$Shape.EndsWith('_base_mip')
    $First = [int]$Shape.EndsWith('_base_slice')
    $Layers = if ($Kind -ceq 'cube') { $First *= 6; 6 }
        elseif ($Kind.EndsWith('_array')) { 2 - $First } else { 1 }
    $Slice = "type=$View first=$First layers=$Layers"
    if ($Name -clike '*.storage_image.*')
    {
        $Planes = if ($View -eq 2) { 64 -shr $Base } else { $Layers }
        $Width = 64 -shr $Base
        $Height = if ($Kind -clike '1d*') { 1 } else { $Width }
        $Pitch = $Width * 4
        if ([regex]::Matches($Text, $Prefix + "Compute image view $Slice " +
            "base=$Base planes=$Planes stride=[1-9]\d* read=1\r?$").Count -ne
            $Count -or [regex]::Matches($Text, $Prefix +
                "$Api image read format=37 width=$Width height=$Height " +
                "pitch=$Pitch\b").Count -ne $Count * $Planes -or
            $Text -cnotmatch ($Prefix + "Compute inputs=$Count "))
        {
            throw 'Missing storage image subresources or typed reads.'
        }
        return
    }
    if ($View -notin 1,2 -and [regex]::Matches($Text, $Prefix +
        "SM4 sample copy $Slice base=$Base levels=1\r?$").Count -ne $Images)
    {
        throw 'Missing native layer snapshot.'
    }
    for ($N = 0; $N -lt $Images; ++$N)
    {
        $Slot = $N + 24
        $Index = if ($Array -and !$Separate) { $N % 2 } else { 0 }
        if ($Text -cnotmatch ($Prefix +
            "DXBC $Stage texture=t$Slot dimension=$Dim\r?$") -or
            $Text -cnotmatch ($Prefix + "Compute sample t$Slot format=37 " +
                "base=$Base levels=1 element=$Index $Slice\r?$"))
        {
            throw 'Incorrect compute texture dimension, slot, layer or mip.'
        }
    }
    for ($N = 0; $N -lt $Count; ++$N)
    {
        $Index = if ($Array) { $N % 2 } else { 0 }
        if ($Text -cnotmatch ($Prefix + "DXBC $Stage sampler=s$N\r?$") -or
            $Text -cnotmatch ($Prefix + "Compute sampler s$N " +
                "immutable=$Immutable element=$Index\r?$"))
        {
            throw 'Incorrect compute sampler state or array element.'
        }
    }
}

function Confirm-PointDraw($Case, $Text, $Prefix, $Api)
{
    $Root = '^dEQP-VK\.pipeline\.monolithic\.'
    $Exact = $Case.Name -cmatch ($Root + 'sampler\.exact_sampling\.' +
        'r8g8b8a8_uint\.(gradient|solid_color)\.(un)?normalized_coords\.' +
        '(centered|edge_left|edge_right)$')
    $Image = $Case.Name -cmatch ($Root + 'image\.suballocation\.' +
        'sampling_type\.(combined|separate)\.view_type\.(cube|3d)\.' +
        'format\.(r8g8b8a8|r16g16b16a16|r32(g32(b32a32)?)?)_[us]int\.' +
        'count_1\.size\.(13x13|11x11x11)$')
    if (!$Image -and !$Exact) { return }
    $Separate = $Case.Name -clike '*.sampling_type.separate.*'
    $Mask = if ($Separate) { '0x8000' } else { '0x1' }
    $Draws = if ($Exact) { 2 } else { 1 }
    $Vertices = if ($Exact) { 6 } else { 36 }
    $Format = if ($Exact) { 41 } else { 37 }
    if ($Case.GraphicsDraws -ne $Draws -or $Case.ImageReads -ne 1 -or
        !$Case.ImageUploads -or $Text -cnotmatch ($Prefix +
            "SM4 integer point sampling mask=$Mask\r?$") -or
        $Text -cnotmatch ($Prefix + "SM4 point states t60 mask=$Mask\r?$") -or
        $Text -cnotmatch ($Prefix + "$Api draw vertices=$Vertices ") -or
        $Text -cnotmatch ($Prefix + "$Api image read format=$Format ") -or
        ($Separate -and ($Text -cnotmatch ($Prefix +
            'Graphics sampler s15 immutable=0 element=0\r?$') -or
            $Text -cnotmatch ($Prefix +
                'Graphics image t0 format=\d+ storage=0\r?$'))) -or
        (!$Separate -and $Text -cnotmatch ($Prefix + 'Sample slot=0 format=')))
    {
        throw 'Missing integer sampling draw, state table or readback.'
    }
}

function Read-IntegerLookups($Node)
{
    $Shaders = $Node.SelectNodes('.//ComputeShader/ShaderSource')
    if ($Shaders.Count -ne 1) { throw 'Missing sampler array shader.' }
    $Source = $Shaders[0].InnerText
    $Base = [regex]::Match($Source, 'const highp int indexBase = (\d+);')
    $Calls = [regex]::Matches($Source,
        'texture\(texSampler\[(indexBase \+ )?(-?\d+)\], coords\)')
    if ($Calls.Count -ne 4 -or $Source -cnotmatch 'texSampler\[8\];')
    {
        throw 'Unexpected integer sampler array or lookup count.'
    }
    foreach ($Call in $Calls)
    {
        $Element = [int]$Call.Groups[2].Value
        if ($Call.Groups[1].Success)
        {
            if (!$Base.Success) { throw 'Missing index base.' }
            $Element += [int]$Base.Groups[1].Value
        }
        if ($Element -notin 0..7) { throw 'Unexpected sampler index.' }
        $Element
    }
}

function Confirm-IntegerLookups($Case, $Text, $Prefix, $Api, $Storage)
{
    $Elements = @($Case.Qpa.Lookups | Sort-Object -Unique)
    $Count = $Elements.Count
    $Mask = '0x{0:X}' -f ((1 -shl $Count) - 1)
    $Stage = if ($Api -ceq 'D3D10') { 'gs_4_0' } else { 'cs_4_0' }
    $Format = if ($Case.Name -clike '*.isampler*') { 42 } else { 41 }
    $Type = $Case.Name.Split('.')[-1].Substring(8)
    $View = @{'1d'=0;'2d'=1;'3d'=2;cube=3;'1darray'=4;'2darray'=5}[$Type]
    $Dimension = @(2,4,8,5,3,5)[$View]
    $Layers = if ($Type -ceq 'cube') { 6 } else { 1 }
    if (!$Count -or $Case.StorageReads -ne 1 -or
        $Text -cnotmatch ($Prefix +
            "SM4 descriptor array elements=$Count\r?$") -or
        $Text -cnotmatch ($Prefix +
            "SM4 integer point sampling mask=$Mask\r?$") -or
        $Text -cnotmatch ($Prefix + "DXBC $Stage point states=t60\r?$") -or
        $Text -cnotmatch ($Prefix + "SM4 point states t60 mask=$Mask\r?$") -or
        $Text -cnotmatch ($Prefix + 'Compute work groups=64,1,1 passes=1 ') -or
        $Text -cnotmatch ($Prefix +
            "$Api $Storage readback bytes=4096\r?$") -or
        ($Api -ceq 'D3D10' -and $Text -cnotmatch ($Prefix +
            'D3D10 scatter GSInvocations=64 points=1024 skip=0 more=0\r?$')))
    {
        throw 'Missing integer sampler state, execution or storage output.'
    }
    $Seen = @()
    for ($N = 0; $N -lt $Count; ++$N)
    {
        $Slot = 24 + $N
        $Sample = [regex]::Match($Text, $Prefix + "Compute sample t$Slot " +
            "format=$Format base=0 levels=1 element=(\d+) type=$View " +
            "first=0 layers=$Layers\r?$")
        $I = [int]$Sample.Groups[1].Value
        if (!$Sample.Success -or $I -notin $Elements -or $I -in $Seen -or
            $Text -cnotmatch ($Prefix + "DXBC $Stage texture=t$Slot " +
                "dimension=$Dimension\r?$") -or
            $Text -cnotmatch ($Prefix + 'SM4 descriptor set=1 binding=0 ' +
                "element=$I type=1\r?$") -or
            $Text -cnotmatch ($Prefix + "Compute sampler s$N immutable=0 " +
                "element=$I\r?$"))
        {
            throw 'Missing integer lookup or mismatched texture/sampler pair.'
        }
        $Seen += $I
    }
}

function Confirm-WordPlanes($Case, $Text, $Prefix, $Api, $Storage,
    $Format, $Unit)
{
    $Kind = $Case.Name.Split('.')[4]
    $Shape = @{'1d'=0;'2d'=1;'3d'=2;cube=3;'1d_array'=4;'2d_array'=5}[$Kind]
    $Total = @(1,1,8,6,8,8)[$Shape]
    $Single = $Case.Name.EndsWith('_single_layer')
    $Count = if ($Single) { $Total } else { 1 }
    $Planes = $Total / $Count
    $Layers = if ($Shape -eq 2) { 1 } else { $Planes }
    $Height = if ($Shape -in 0,4) { 1 } else { 64 }
    $Pitch = 64 * $Unit
    $Stride = $Height * $Pitch
    $Bytes = $Planes * $Stride
    if ($Single) { $Shape = if ($Height -eq 1) { 0 } else { 1 } }
    $Extent = "format=$Format width=64 height=$Height pitch=$Pitch\b"
    $Y = if ($Shape -eq 4) { $Planes } else { $Height }
    $Z = if ($Shape -eq 4) { 1 } else { $Planes }
    $Grid = "Compute work groups=64,$Y,$Z passes=1 batch=0\r?$"
    if ($Case.StorageReads -ne $Count -or
        [regex]::Matches($Text, $Prefix + $Grid).Count -ne $Count -or
        [regex]::Matches($Text, $Prefix +
            "$Api $Storage readback bytes=$Bytes\r?$").Count -ne $Count -or
        [regex]::Matches($Text, $Prefix +
            "$Api image upload $Extent").Count -lt $Total -or
        [regex]::Matches($Text, $Prefix +
            "$Api image read $Extent").Count -lt (2 * $Total) -or
        ($Case.Name -clike '*.load_store.*' -and
            $Text -cnotmatch ($Prefix + 'DXBC (gs|vs|cs)_4_0 words=t0\r?$')))
    {
        throw 'Missing typed image range, data source or completed readback.'
    }
    for ($N = 0; $N -lt $Count; ++$N)
    {
        $View = $Prefix + "Compute image view type=$Shape first=$N " +
            "layers=$Layers base=0 planes=$Planes stride=$Stride read="
        $Inputs = if ($Case.Name -clike '*.load_store.*') { 2 } else { 1 }
        if ([regex]::Matches($Text, $View + '1\r?$').Count -ne $Inputs -or
            [regex]::Matches($Text, $View + '0\r?$').Count -ne 1)
        {
            throw 'Missing typed image view, stride or publication.'
        }
    }
}

function Confirm-ImageDimensions($Case, $Text, $Prefix, $Api, $Storage)
{
    $Kind = $Case.Name.Split('.')[3]
    $Type = @{'1d'=0; '2d'=1; '3d'=2; cube=3; '1d_array'=4; '2d_array'=5;
        buffer=2147483647}[$Kind]
    $Size = [int[]]$Case.Name.Split('_')[-1].Split('x')
    $X = $Size[0]
    $Y = if ($Size.Count -lt 2 -or $Type -eq 4) { 1 } else { $Size[1] }
    $Z = if ($Type -eq 4) { $Size[1] }
        elseif ($Size.Count -eq 3) { $Size[2] } else { 1 }
    if ($Text -cnotmatch ($Prefix + "Compute dimensions type=$Type " +
        "format=109 extent=$X,$Y,$Z\r?$") -or $Text -cmatch ($Prefix +
            'Compute (storage texel |image view )') -or
        $Text -cnotmatch ($Prefix + 'Compute output set=0 binding=1 bytes=12'))
    {
        throw 'Missing image size metadata or unexpected data transfer.'
    }
    Confirm-SingleGrid $Case $Text $Prefix $Api $Storage 1 1 3 12
}

function Confirm-AtomicView($Case, $Text, $Prefix, $Api, $Format)
{
    $Kind = $Case.Name.Split('.')[4]
    $Type = @{'1d'=0; '2d'=1; '3d'=2; cube=3; '1d_array'=4; '2d_array'=5}
    $View = $Type[$Kind]
    $Width = if ($View -eq 2) { 48 } else { 64 }
    $Height = if ($Kind -clike '1d*') { 1 } else { $Width }
    $Layers = @(1,1,1,6,8,8)[$View]
    $Planes = if ($View -eq 2) { 8 } else { $Layers }
    $X = $Width * 5
    $Y = if ($View -eq 4) { $Layers } else { $Height }
    $Z = if ($View -eq 4) { 1 } else { $Planes }
    $Passes = 1 + [int]$Case.Name.EndsWith('_intermediate_values')
    if (!$Case.OrderedBatches -or $Text -cnotmatch ($Prefix +
        "Compute work groups=$X,$Y,$Z passes=$Passes batch=128\r?$"))
    {
        throw 'Missing atomic grid, batches or passes.'
    }
    for ($I = 0; $I -lt $Passes; ++$I)
    {
        if ($I)
        {
            $Width = $X
            if ($View -eq 3) { $Height = $X }
        }
        $Pitch = $Width * 4
        $Stride = $Pitch * $Height
        $Extent = "width=$Width height=$Height pitch=$Pitch\b"
        $Views = $Prefix + "Compute image view type=$View first=0 " +
            "layers=$Layers base=0 planes=$Planes stride=$Stride read="
        if ($Text -cnotmatch ($Views + '0\r?$') -or
            $Text -cnotmatch ($Views + '1\r?$') -or
            [regex]::Matches($Text, $Prefix +
                "$Api image upload format=$Format $Extent").Count -lt $Planes)
        {
            throw 'Missing atomic image extent, plane or publication.'
        }
    }
}
