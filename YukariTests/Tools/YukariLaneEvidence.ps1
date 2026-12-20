# Workgroup evidence from the pinned CTS, independent of the ICD trace.
# Reconstruct the private word count and the original call graph from QPA.
function Read-SharedLayout($Node)
{
    $Modules = $Node.SelectNodes('.//SpirVAssemblySource')
    if ($Modules.Count -ne 1) { throw 'Missing shared assembly.' }
    $Words = @{}
    $Sizes = @{}
    $Labels = @{}
    $Calls = @{}
    $Sites = @{}
    $Total = 0
    $Entry = $null
    $Sync = 0
    foreach ($Line in $Modules[0].InnerText -split '\r?\n')
    {
        if ($Line -cmatch '^OpEntryPoint GLCompute (%\d+) ')
        {
            $Entry = $Matches[1]
        }
        elseif ($Line -cmatch '^Op(Control|Memory)Barrier ')
        {
            $Sync++
        }
        elseif ($Line -cmatch '^(%\d+) = Op(\w+)(?: (.*))?$')
        {
            $Id = $Matches[1]
            $Op = $Matches[2]
            $ArgsList = $Matches[3] -split ' '
            $A = $ArgsList[0]
            $B = if ($ArgsList.Count -gt 1) { $ArgsList[1] }
            switch -CaseSensitive ($Op)
            {
                'TypeBool' { $Words[$Id] = 1 }
                'TypeInt' { if ($A -eq '32') { $Words[$Id] = 1 } }
                'TypeFloat' { if ($A -eq '32') { $Words[$Id] = 1 } }
                'TypeVector' { $Words[$Id] = $Words[$A] * [int]$B }
                'TypeMatrix' { $Words[$Id] = $Words[$A] * [int]$B }
                'TypeArray' { $Words[$Id] = $Words[$A] * $Sizes[$B] }
                'TypeStruct' {
                    $Words[$Id] = 0
                    foreach ($Member in $ArgsList)
                    {
                        if (!$Words[$Member]) { throw 'Unknown member.' }
                        $Words[$Id] += $Words[$Member]
                    }
                }
                'Constant' {
                    if ($B -cmatch '^\d+$') { $Sizes[$Id] = [int]$B }
                }
                'TypePointer' {
                    if ($A -ceq 'Workgroup') { $Words[$Id] = $Words[$B] }
                }
                'Variable' {
                    if ($B -ceq 'Workgroup')
                    {
                        if (!$Words[$A]) { throw 'Unknown shared object.' }
                        $Total += $Words[$A]
                    }
                }
                'Function' {
                    $Current = $Id
                    $Labels[$Id] = 0
                    $Calls[$Id] = @()
                }
                'Label' { $Labels[$Current]++ }
                'FunctionCall' { $Calls[$Current] += $B; $Sites[$B]++ }
            }
        }
    }
    $Queue = [Collections.Generic.Queue[string]]::new()
    $Queue.Enqueue($Entry)
    $Expanded = 0
    $Blocks = 0
    $Isolated = $false
    while ($Queue.Count)
    {
        $Id = $Queue.Dequeue()
        if (!$Labels[$Id] -or $Expanded -gt 4096) { throw 'Bad call graph.' }
        foreach ($Target in $Calls[$Id])
        {
            $Queue.Enqueue($Target)
            $Expanded++
            if ($Labels[$Target] -gt 1)
            {
                $Blocks += $Labels[$Target]
                $Isolated = $Isolated -or $Sites[$Target] -gt 1
            }
        }
    }
    if (!$Expanded -or $Sync -ne 2 -or !$Total -or $Total -gt 4096 -or
        $Modules[0].InnerText -cnotmatch
            'OpControlBarrier .*\nOpMemoryBarrier ')
    {
        throw 'Missing shared objects, calls or barriers.'
    }
    return [ordered]@{ Words = $Total; Helpers = $Calls.Count - 1
        Isolated = $Isolated; Calls = $Expanded; Blocks = $Blocks }
}

function Confirm-SharedLayout($Case, $Text, $Prefix, $Api, $Storage)
{
    $Info = $Case.Qpa.Shared
    $Words = $Info.Words
    $Size = 4 * $Words
    $Base = 4096 - $Words
    $Stage = if ($Api -ceq 'D3D10') { 'gs_4_0' } else { 'cs_4_0' }
    $Plan = if ($Info.Isolated) { "isolated helpers=$($Info.Helpers)" }
        else { "calls expanded=$($Info.Calls) aliased=0" }
    if (!$Info -or $Case.Qpa.Message -cne 'Counter value OK' -or
        $Text -cnotmatch ($Prefix + "SM4 $Plan\r?$") -or
        (!$Info.Isolated -and $Info.Blocks -and $Text -cnotmatch ($Prefix +
            "SM4 helper blocks=$($Info.Blocks) split=[1-9]\d* precise=0\r?$")))
    {
        throw 'Missing helper graph or shared counter.'
    }
    if ($Text -cnotmatch ($Prefix + "SM4 shared allocation bytes=$Size " +
        'capacity=32768\r?\n' + $Prefix + 'SM4 shared registers=1024 ' +
        "words=$Words base=$Base\r?$") -or $Text -cnotmatch ($Prefix +
        "DXBC $Stage words=t0\r?$") -or $Text -cnotmatch ($Prefix +
        'Compute output set=0 binding=0 bytes=4\r?$'))
    {
        throw 'Missing shared layout or counter binding.'
    }
    Confirm-SingleGrid $Case $Text $Prefix $Api $Storage 1 1 1 4 1 128
}

# The compute subgroup runner double buffers its pipelines. Seven grids
# execute, not eight. The last shape includes a partial subgroup; arithmetic
# additionally tests an odd-lane branch using a ballot reference.
function Confirm-SubgroupWork($Case, $Text, $Prefix, $Api, $Storage)
{
    $Name = $Case.Name
    $Root = '^dEQP-VK\.subgroups\.'
    $Arithmetic = $Name -cmatch ($Root + 'arithmetic\.compute\.subgroup' +
        '((in|ex)clusive)?(add|mul|min|max|and|or|xor)_' +
        '(float|int|uint|bool|[iub]?vec[234])$')
    $Builtin = $Name -cmatch ($Root + 'builtin_var\.compute\.' +
        '(subgroup(size|invocationid)_compute|subgroupid|numsubgroups)$')
    $Basic = $Name -cmatch ($Root + 'basic\.compute\.subgroup' +
        '(barrier|elect|memorybarrier(buffer|image|shared)?)$')
    if (!$Basic -and !$Builtin -and !$Arithmetic) { return }
    $Sites = if ($Arithmetic) { 4 } elseif ($Name.EndsWith('elect')) { 2 }
        else { 1 }
    $Phase = [int](!$Builtin)
    $Bytes = if ($Builtin) { 33554432 } else { 8388608 }
    $Native = if ($Api -ceq 'D3D10') { 'DrawInstanced' } else { 'Dispatch' }
    $Calls = $Case.Dispatches + $Case.VertexDispatches
    $Completed = $Prefix + "$Native groups=[^\r\n]+\r?\n" + $Prefix +
        "${Api}_QUERY_EVENT complete\r?$"
    if ($Case.Qpa.Message -cne 'OK' -or $Case.StorageShaders -ne 7 -or
        $Calls -lt $Case.StorageReads -or $Case.StorageReads -lt 7 -or
        [regex]::Matches($Text, $Completed).Count -ne $Calls -or
        [regex]::Matches($Text, $Prefix + 'Compute work groups=4,2,2 ' +
            'passes=[12] batch=\d+\r?$').Count -ne 7)
    {
        throw 'Missing subgroup grid, completion or output.'
    }
    if (!$Builtin -and ([regex]::Matches($Text, $Prefix +
        "SM4 subgroup sites=$Sites states=\d+ lanes=\d+ width=32\r?$"
        ).Count -ne 7 -or $Text -cnotmatch ($Prefix +
        "SM4 subgroup sites=$Sites states=\d+ lanes=105 width=32\r?$")))
    {
        throw 'Missing active-lane sites or partial subgroup.'
    }
    $Parts = [regex]::Split($Text, $Prefix +
        'Compute submit complete dispatches=1\r?$')
    if ($Parts.Count -ne 8) { throw 'Incomplete subgroup submissions.' }
    $I = 0
    foreach ($Size in '1,1,1','32,1,1','1,32,1','1,1,32',
        '32,4,1','1,4,32','3,5,7')
    {
        if ([regex]::Matches($Text, $Prefix + 'Compute profile=\w+ ' +
            "verified local=$Size storage=1 (scatter=[01] )?phases=$Phase" +
            '\r?$').Count -ne 1 -or $Parts[$I] -cnotmatch ($Prefix +
            'Compute work groups=4,2,2 [\s\S]*?' + $Prefix +
            "$Api $Storage readback bytes=$Bytes\r?$"))
        {
            throw "Missing subgroup local size $Size or result buffer."
        }
        ++$I
    }
}

# Both fence/fence variants write ONLY a failure flag. Zero emitted points
# is required on D3D10, not sufficient: verify indexed moves in the DXBC,
# every invocation, every completion and the complete flag buffer instead.
function Confirm-WorkgroupFence($Case, $Text, $Prefix, $Api, $Storage)
{
    $Geometry = $Api -ceq 'D3D10'
    $Stage = if ($Geometry) { 'gs_4_0' } else { 'cs_4_0' }
    $Values = if ($Case.Name -clike '*.message_passing.*') { 5 } else { 4 }
    $Bank = [regex]::Match($Text, $Prefix + "DXBC $Stage " +
        'indexable=(x\d+) rows=1024 components=4\r?$')
    if (!$Bank.Success -or $Text -cnotmatch ($Prefix + "DXBC $Stage bank=" +
        $Bank.Groups[1].Value + ' relativeMoves read=[1-9]\d* write=[1-9]\d*' +
        '\r?$') -or $Text -cnotmatch ($Prefix + "DXBC $Stage " +
        'indexable=x\d+ rows=729 components=4\r?$') -or $Text -cnotmatch (
        $Prefix + 'SM4 shared registers=1024 words=1458 base=2638\r?$') -or
        $Text -cnotmatch ($Prefix + "SM4 private values=$Values " +
            'packedRows=2 scratch=0 lanes=729\r?$') -or
        [regex]::Matches($Text, $Prefix + 'Specialization id=0 bits=27\r?$'
            ).Count -ne 3 -or $Text -cnotmatch ($Prefix +
            'Specialization id=1 bits=8\r?$') -or $Text -cnotmatch ($Prefix +
            'Compute profile=\w+ verified local=27,27,1 storage=1 ' +
            '(scatter=1 )?phases=1\r?$'))
    {
        throw 'Missing fence specialization, bank or lane state.'
    }
    $Path = $Prefix + 'Compute output set=0 binding=2 bytes=186624\r?\n' +
        $Prefix + 'Compute work groups=8,8,1 passes=1 batch=0\r?\n'
    if ($Geometry)
    {
        $Path += $Prefix + 'DrawInstanced groups=8,8,1 expected=64 ' +
            'VSInvocations=64 PSInvocations=0 draws=1\r?\n' + $Prefix +
            'D3D10_QUERY_EVENT complete\r?\n' + $Prefix +
            'D3D10 scatter GSInvocations=64 points=0 skip=0 more=0\r?\n'
    }
    else
    {
        $Path += $Prefix + 'Dispatch groups=8,8,1 first=0 logical=8 ' +
            'plane=0/1 planes=1 stripes=1\r?\n' + $Prefix +
            'D3D11_QUERY_EVENT complete\r?\n'
    }
    $Path += $Prefix + "$Api $Storage readback bytes=186624\r?$"
    $Parts = [regex]::Split($Text, $Prefix +
        'Compute submit complete dispatches=50\r?$')
    if ($Parts.Count -ne 5 -or $Case.StorageReads -ne 200 -or
        $Case.Dispatches + $Case.VertexDispatches -ne 200 -or
        $Case.ComputeWork -ne 200 -or $Case.StorageShaders -ne 1)
    {
        throw 'Incomplete fence submissions.'
    }
    foreach ($Part in $Parts[0..3])
    {
        if ([regex]::Matches($Part, $Path).Count -ne 50)
        {
            throw 'Missing fence work, completion or flag readback.'
        }
    }
}
