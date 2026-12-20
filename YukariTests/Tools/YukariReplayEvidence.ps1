# Execution checks for the pinned precision, indexing and queue tests.
function Read-PrecisionBatch($Node, $Name)
{
    $Programs = $Node.SelectNodes('.//SpirVAssemblySource')
    $Totals = @($Node.SelectNodes('Text') | ForEach-Object {
        if ($_.InnerText -cmatch '^All ([1-9]\d*) inputs passed\.$')
        {
            [int]$Matches[1]
        }
    })
    if ($Programs.Count -ne 1 -or $Totals.Count -ne 1)
    {
        throw 'Missing independent precision input count.'
    }
    $Code = $Programs[0].InnerText
    $Width = if ($Name -cmatch '\.vec([234])$') { [int]$Matches[1] } else { 1 }
    $Words = if ($Name -clike '*.dot.*') { 1 } else { $Width }
    $Arity = if ($Name -clike '*.fma.*') { 3 }
        elseif ($Name -cmatch '\.(div|dot)\.') { 2 } else { 1 }
    $InputBytes = 4 * $Arity * $(if ($Width -eq 3) { 4 } else { $Width })
    $Stride = if ($Words -eq 3) { 16 } else { $Words * 4 }
    # Follow the bindings through both storage blocks to the arrays.
    foreach ($Binding in 0,1)
    {
        $Pattern = "(?m)^OpDecorate (%\d+) Binding $Binding$"
        $Buffer = [regex]::Match($Code, $Pattern).Groups[1].Value
        $Type = [regex]::Match($Code,
            "(?m)^$Buffer = OpVariable (%\d+) Uniform$").Groups[1].Value
        $Block = [regex]::Match($Code,
            "(?m)^$Type = OpTypePointer Uniform (%\d+)$").Groups[1].Value
        $Array = [regex]::Match($Code,
            "(?m)^$Block = OpTypeStruct (%\d+)$").Groups[1].Value
        $Step = if ($Binding) { $Stride } else { $InputBytes }
        $Layout = "(?m)^OpDecorate $Array ArrayStride $Step$"
        if (!$Array -or $Code -cnotmatch $Layout -or
            $Code -cnotmatch "(?m)^$Array = OpTypeRuntimeArray " -or
            $Code -cnotmatch '(?m)^OpExecutionMode %\d+ LocalSize 1 1 1$')
        {
            throw 'Incorrect precision stride or local size.'
        }
    }
    return [ordered]@{ Inputs=$Totals[0]; InputStride=$InputBytes
        Words=$Words; Stride=$Stride }
}

function Confirm-PrecisionBatch($Case, $Text, $Prefix, $Api, $Storage)
{
    $Q = $Case.Qpa.Precision
    $Remaining = [int]$Q.Inputs
    $Batches = [math]::Ceiling($Remaining / 768)
    $Outputs = [regex]::Matches($Text, $Prefix + 'Compute output set=')
    $Inputs = $Prefix + 'Compute inputs=1 push=0 aliases=0 lanes=1 '
    $Stage = if ($Q.Words -gt 1) { $Case.WorkerProfile }
        else { $Case.ComputeProfile }
    $Size = if ($Case.PointCompute) { 512 } else { 464 }
    $Grid = $Prefix + "DXBC $Stage grid=b0 bytes=$Size writable=444 used=1\r?$"
    $Bounded = $Prefix + "SM4 bounded tanh components=$($Q.Words)\r?$"
    if (!$Remaining -or $Outputs.Count -ne $Batches -or
        $Text -cnotmatch $Grid -or
        [regex]::Matches($Text, $Inputs).Count -ne $Batches -or
        ($Case.Name -clike '*.tanh.*' -and $Text -cnotmatch $Bounded) -or
        $Case.StorageShaders -ne 1 -or $Case.StorageReads -ne $Batches -or
        $Case.Dispatches + $Case.VertexDispatches -ne $Batches -or
        $Text -cnotmatch ($Prefix + "DXBC $Stage words=t0\r?$"))
    {
        throw 'Incomplete precision dispatches.'
    }
    foreach ($Output in $Outputs)
    {
        $Rows = [math]::Min(768, $Remaining)
        $Remaining -= $Rows
        $Bytes = $Q.Stride * $Rows
        $Points = $Q.Words * $Rows
        $Scatter = ''
        if ($Case.PointCompute)
        {
            $Pixels = if ($Backend -ceq 'warp') { 4 * $Points } else { $Points }
            $Work = "DrawInstanced groups=$Rows,1,1 expected=$Rows " +
                "VSInvocations=$Rows PSInvocations=$Pixels draws=1"
            if ($Q.Words -gt 1)
            {
                $Scatter = $Prefix + "$Api scatter GSInvocations=$Rows " +
                    "points=$Points skip=0 more=0\r?\n"
            }
        }
        else
        {
            $Work = "Dispatch groups=$Rows,1,1 first=0 logical=$Rows " +
                'plane=0/1 planes=1 stripes=1'
        }
        $Path = '\G' + $Prefix + "Compute output set=0 binding=1 " +
            "bytes=$Bytes\r?\n" + $Prefix + "Compute work groups=$Rows,1,1 " +
            'passes=1 batch=0\r?\n' + $Prefix + $Work + '\r?\n' + $Prefix +
            "${Api}_QUERY_EVENT complete\r?\n" + $Scatter + $Prefix +
            "$Api $Storage readback bytes=$Bytes\r?\n" + $Prefix +
            'Compute submit complete dispatches=1\r?$'
        if (!([regex]$Path).IsMatch($Text, $Output.Index))
        {
            throw 'Missing precision batch or output.'
        }
    }
    $Case.CheckCompute = $true
}

function Confirm-QueueWork($Case, $Text, $Prefix, $Api, $Storage)
{
    $Priority = $Case.Name -cmatch ('^dEQP-VK\.api\.device_init\.' +
        'create_device_queue_priorities\.(basic|concurrent_submission)$')
    $Basic = $Case.Name -cmatch ('^dEQP-VK\.synchronization\.basic\.' +
        'binary_semaphore\.multi_queue(_typed)?$')
    $Copy = $Case.Name -cmatch ('^dEQP-VK\.synchronization\.op\.multi_queue' +
        '\.binary_semaphore\.write_(copy_buffer|fill_buffer|update_buffer|' +
        'ssbo_compute)_read_(copy_buffer|ssbo_compute)\.' +
        'buffer_(16384|262144)_exclusive$')
    if (!$Priority -and !$Basic -and !$Copy)
    {
        if ($Case.Name -clike '*.create_device_various_queue_counts.basic')
        {
            $Handle = 'vkGetDeviceQueue family=0 index='
            $Path = $Prefix + 'vkCreateDevice queues=1 compute=1 ' +
                '[\s\S]*?' + $Prefix + $Handle + '0 valid=1\r?$[\s\S]*?' +
                $Prefix + 'vkCreateDevice queues=2 compute=1 [\s\S]*?' +
                $Prefix + $Handle + '0 valid=1\r?\n' + $Prefix +
                $Handle + '1 valid=1\r?$'
            if ($Text -cnotmatch $Path) { throw 'Missing queue counts.' }
        }
        if ($Case.Name -cmatch '\.basic\.binary_semaphore\.one_queue(_typed)?$')
        {
            $Path = $Prefix + 'Binary wait=0 signal=1\r?\n' + $Prefix +
                'Binary wait=1 signal=0\r?$'
            if ($Text -cnotmatch $Path) { throw 'Missing semaphore pair.' }
        }
        return
    }
    if ($Copy)
    {
        $Ops = $Matches[1], $Matches[2]
        $Bytes = [int]$Matches[3]
    }
    if ($Text -cnotmatch ($Prefix + 'vkCreateDevice queues=2 compute=1 ') -or
        ($Priority -and $Text -cnotmatch ($Prefix +
            'Queue create index=0 priority=0\r?\n' + $Prefix +
            'Queue create index=1 priority=1\r?$')))
    {
        throw 'Missing queue creation or priorities.'
    }
    foreach ($Index in 0,1)
    {
        if ($Text -cnotmatch ($Prefix + 'vkGetDeviceQueue family=0 ' +
            "index=$Index valid=1\r?$")) { throw 'Missing queue handle.' }
    }
    if ($Priority -and $Case.Name.EndsWith('.basic')) { return }
    $Order = if ($Basic) { 0,1,1,0 } else { 0,1 }
    $Fence = [int](!$Copy)
    $Begins = [regex]::Matches($Text, $Prefix + 'Queue index=\d+ commands=')
    $Ends = [regex]::Matches($Text, $Prefix + 'Queue index=\d+ drained=')
    if ($Begins.Count -ne $Order.Count -or $Ends.Count -ne $Order.Count)
    {
        throw 'Missing queue submission or drain.'
    }
    # Contention permits either queue to win the first submission.
    if ($Priority -and $Begins[0].Value.Contains('index=1 '))
    {
        $Order = 1,0
    }
    $Compute = 0
    for ($I = 0; $I -lt $Order.Count; ++$I)
    {
        $Index = $Order[$I]
        $Wait = [int](!$Priority -and $I -gt 0)
        $Signal = [int]($Basic -or ($Copy -and !$I))
        $Start = $Begins[$I].Index
        $End = $Ends[$I].Index
        if ($End -le $Start -or ($I -and $Ends[$I-1].Index -ge $Start))
        {
            throw 'Overlapping native queue executions.'
        }
        $Part = $Text.Substring($Start, $End - $Start)
        $Flags = "wait=$Wait signal=$Signal\r?$"
        $Head = $Prefix + "Queue index=$Index commands=1 $Flags"
        $Tail = $Prefix + "Queue index=$Index drained=1 fence=$Fence\r?$"
        if ($Part -cnotmatch $Head -or
            $Text.Substring($End) -cnotmatch ('\A' + $Tail) -or
            (!$Priority -and $Part -cnotmatch ($Prefix + "Binary $Flags")))
        {
            throw 'Incorrect queue, semaphore or fence order.'
        }
        if ($Basic) { continue }
        if ($Priority)
        {
            $Bytes = 4194304
            $Op = 'fill_buffer'
        }
        else { $Op = $Ops[$I] }
        $Event = $Prefix + "${Api}_QUERY_EVENT complete\r?$"
        if ($Op -ceq 'ssbo_compute')
        {
            ++$Compute
            Confirm-QueueGrid $Case $Part $Prefix $Api $Bytes
            $Native = if ($Case.PointCompute) { 'DrawInstanced' }
                else { 'Dispatch' }
            $Path = $Prefix + "Compute output set=0 binding=1 bytes=$Bytes" +
                '\r?\n' + $Prefix + 'Compute work groups=1,1,1 passes=1 ' +
                'batch=0\r?\n' + $Prefix + "$Native groups=1,1,1 " +
                '[^\r\n]+\r?\n' + $Event + '[\s\S]*?' + $Prefix +
                "$Api $Storage readback bytes=$Bytes\r?\n" + $Prefix +
                'Compute submit complete dispatches=1\r?$'
        }
        else
        {
            $Kind = @{copy_buffer='Copy'; fill_buffer='Fill';
                update_buffer='Update'}[$Op]
            $Path = $Prefix + "Transfer $Kind source=0 destination=0 " +
                "bytes=$Bytes\r?$[\s\S]*?" + $Event
            if ($Index -or $Priority)
            {
                $Path += '\r?\n' + $Prefix +
                    "$Api staging readback bytes=$Bytes\r?$"
            }
        }
        if ($Part -cnotmatch $Path) { throw 'Missing interqueue data path.' }
    }
    if ($Compute -ne $Case.StorageReads -or $Compute -ne $Case.StorageShaders)
    {
        throw 'Incorrect interqueue shader count.'
    }
    $Case.CheckCompute = [bool]$Compute
}

function Confirm-QueueGrid($Case, $Part, $Prefix, $Api, $Bytes)
{
    if (!$Case.PointCompute)
    {
        $Path = $Prefix + 'Dispatch groups=1,1,1 first=0 logical=1 ' +
            'plane=0/1 planes=1 stripes=1\r?\n' + $Prefix +
            'D3D11_QUERY_EVENT complete\r?$'
        if ([regex]::Matches($Part, $Path).Count -ne 1)
        {
            throw 'Missing interqueue dispatch.'
        }
        return
    }
    $Path = $Prefix + 'DrawInstanced groups=1,1,1 expected=1 VSInvocations=1 ' +
        'PSInvocations=(\d+) draws=1\r?\n' + $Prefix +
        "${Api}_QUERY_EVENT complete\r?\n" + $Prefix +
        "$Api scatter GSInvocations=1 points=(\d+) skip=(\d+) more=(\d)\r?$"
    $Rows = [regex]::Matches($Part, $Path)
    $Skip = 0
    $Samples = if ($Backend -ceq 'warp') { 4 } else { 1 }
    foreach ($Row in $Rows)
    {
        $Remain = $Bytes / 4 - $Skip
        $More = [int]($Remain -gt 96)
        $Points = if ($More) { 97 } else { $Remain }
        $V = $Row.Groups
        if ([int]$V[1].Value -ne $Samples * $Points -or
            [int]$V[2].Value -ne $Points -or [int]$V[3].Value -ne $Skip -or
            [int]$V[4].Value -ne $More -or $Remain -le 0)
        {
            throw 'Incorrect interqueue continuation.'
        }
        $Skip += $Points - $More
    }
    if ($Skip * 4 -ne $Bytes) { throw 'Incomplete interqueue scatter.' }
}

function Confirm-ReplayCases($Case, $Text, $Prefix, $Api, $Storage)
{
    $Name = $Case.Name
    if ($Case.Qpa.Contains('Precision'))
    {
        Confirm-PrecisionBatch $Case $Text $Prefix $Api $Storage
    }
    elseif ($Name -cmatch ('^dEQP-VK\.glsl\.indexing\.vector_subscript\.' +
        'vec([234])_dynamic(_loop)?_subscript_write_dynamic(_loop)?_' +
        'subscript_read_(fragment|vertex)$'))
    {
        $Writes = if ($Matches[2]) { 1 } else { [int]$Matches[1] }
        $Reads = if ($Matches[3]) { 1 } else { [int]$Matches[1] }
        $Stage = if ($Matches[4] -ceq 'vertex') { 'vs' } else { 'ps' }
        $Vertices = if ($Stage -ceq 'vs') { 48600 } else { 96 }
        $Path = $Prefix + "SM4 local vector reads=$Reads writes=$Writes" +
            '\r?$[\s\S]*?' + $Prefix +
            "Graphics profile=${Stage}_$($Case.ShaderModel) " +
            'verified bindings=[1-9]\d*\r?$[\s\S]*?' + $Prefix +
            "$Api draw vertices=$Vertices instances=1 depth=0 indexed=1 " +
            'discard=0\r?$[\s\S]*?' + $Prefix +
            "${Api}_QUERY_EVENT complete\r?$[\s\S]*?" + $Prefix +
            "$Api image read format=37 width=128 height=128 pitch=\d+\r?$"
        if ($Case.GraphicsDraws -ne 1 -or $Case.ImageReads -ne 1 -or
            $Text -cnotmatch $Path)
        {
            throw 'Missing vector component execution or image readback.'
        }
    }
    elseif ($Name -cmatch ('^dEQP-VK\.spirv_assembly\.instruction\.compute\.' +
        '(opphi\.(block|induction|nested|swap|wide|vartype_(array|float|' +
        'int|mat4|struct|vec3))|opspecconstantop\.(iequal|inotequal|' +
        'i(add|sub|mul)|u(greater|less)than(equal)?|' +
        'logical(and|or|equal|not|notequal)|select))$'))
    {
        $Spec = $Prefix + 'Specialization id=0 bits=\d+\r?\n' + $Prefix +
            'Specialization id=1 bits=\d+\r?$'
        $NeedsSpec = $Name -clike '*.opspecconstantop.*'
        if (($NeedsSpec -and $Text -cnotmatch $Spec) -or
            $Text -cnotmatch ($Prefix + 'Compute output set=0 binding=1 ' +
                'bytes=400\r?$'))
        {
            throw 'Missing specialization or result binding.'
        }
        $Case.CheckCompute = $true
        $Case.ComputeWork = [regex]::Matches($Text,
            $Prefix + 'Compute work groups=').Count
        Confirm-SingleGrid $Case $Text $Prefix $Api $Storage 100 1 100 400 `
            0 0 $true
    }
    else { Confirm-QueueWork $Case $Text $Prefix $Api $Storage }
}
