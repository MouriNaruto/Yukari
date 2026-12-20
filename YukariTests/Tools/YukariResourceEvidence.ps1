# Verify the actual layout, not just the nominal size in the CTS name.
# The pinned 1 GiB cases shrink the transfer on devices with lower limits.
function Read-LargeTransfer($Node, $Name)
{
    $Copy = $Name.Contains('.large_buffer_to_buffer.')
    $Offset = $Name.EndsWith('_offset')
    $Bind = if ($Name.EndsWith('_suballocated')) { 65536 } else { 0 }
    $From = if ($Offset) { 2048 } else { 0 }
    $To = if ($Offset) { 4096 } else { 0 }
    $Bytes = if ($Name.Contains('2gib_')) { 2GB - 4096 } else { 1GB }
    $Size = $To + $Bytes + 4096
    $Margins = 1 + [int]$Offset
    $Check = "^Transfer size: $Bytes bytes, source offset $From, " +
        "destination offset $To; checking ([1-9]\d*) sampled ranges " +
        "and $Margins untouched margins$"
    $Found = 0
    $Parts = @()
    foreach ($Item in $Node.SelectNodes('.//Text'))
    {
        if ($Item.InnerText -cmatch $Check)
        {
            if ([long]$Matches[1] -lt $Bytes / 1MB)
            {
                throw 'Insufficient large transfer samples.'
            }
            ++$Found
        }
        if ($Item.InnerText -cmatch ('^(Source|Destination) buffer: ' +
            '(\d+) bytes, memory type (\d+) \([^)]+\), heap 0 ' +
            '\(\d+ bytes\), (non-)?dedicated allocation of (\d+) bytes, ' +
            'bound at offset (\d+)$'))
        {
            $InputBuffer = $Copy -and !$Parts.Count
            $Role = if ($InputBuffer) { 'Source' } else { 'Destination' }
            $Length = if ($InputBuffer -and !$Offset) { $Bytes } else { $Size }
            $HostType = if ($InputBuffer) { $Name.Contains('gib_host_to_') }
                else { $Name -cmatch
                    'host(_offset|_suballocated|_non_dedicated)?$' }
            if ($Item.InnerText -cnotmatch ("^$Role buffer: $Length bytes, " +
                "memory type $([int]$HostType) \([^)]+\), heap 0 " +
                "\(\d+ bytes\), (non-)?dedicated allocation of " +
                "$($Length + $Bind) bytes, bound at offset $Bind$"))
            {
                throw 'Unexpected allocation, binding or memory type.'
            }
            $Parts += $Length + $Bind
        }
    }
    if ($Found -ne 1 -or $Parts.Count -ne 1 + [int]$Copy)
    {
        throw 'Missing full-sized QPA transfer and allocation plan.'
    }
    [ordered]@{
        Operation = if ($Copy) { 'Copy' } else { 'Fill' }
        From = if ($Copy) { $From + $Bind } else { 0 }
        To = $To + $Bind
        Bytes = $Bytes
        Parts = $Parts
    }
}

function Confirm-LargeTransfer($Case, $Text, $Prefix, $Api)
{
    $Plan = $Case.Qpa.Large
    $Step = 128MB
    $Spans = [regex]::Matches($Text, $Prefix +
        'Native part offset=(\d+) bytes=(\d+)\r?$')
    $Index = 0
    foreach ($Length in $Plan.Parts)
    {
        for ($At = 0L; $At -lt $Length; $At += $Step)
        {
            $Count = [math]::Min([long]$Step, $Length - $At)
            if ($Index -ge $Spans.Count -or
                [long]$Spans[$Index].Groups[1].Value -ne $At -or
                [long]$Spans[$Index].Groups[2].Value -ne $Count)
            {
                throw 'Incomplete native backing for a large allocation.'
            }
            ++$Index
        }
    }
    $Start = $Prefix + "Transfer $($Plan.Operation) source=$($Plan.From) " +
        "destination=$($Plan.To) bytes=$($Plan.Bytes)\r?$"
    $Commands = [regex]::Matches($Text, $Start)
    if ($Commands.Count -ne 1 -or $Index -ne $Spans.Count -or
        !$Case.Completions -or !$Case.Copies -or !$Case.Readbacks)
    {
        throw 'Missing large command or completion.'
    }
    $Body = $Text.Substring($Commands[0].Index)
    $Path = [regex]::Match($Body, $Prefix + 'Transfer path source=\w+ ' +
        "destination=\w+ bytes=$($Plan.Bytes)\r?$")
    if (!$Path.Success) { throw 'Missing large transfer route.' }
    $Body = $Body.Substring(0, $Path.Index)
    if ($Plan.Operation -ceq 'Fill')
    {
        $Pattern = $Prefix + "$Api CopySubresourceRegion bytes=1048576\r?$"
        if ($Body -cnotmatch ($Prefix + "$Api UpdateSubresource bytes=4\r?$") `
            -or [regex]::Matches($Body, $Pattern).Count -lt
                [math]::Floor($Plan.Bytes / 1MB) - 2)
        {
            throw 'Missing native fill seed or replicated payload.'
        }
        return
    }
    $Copied = 0L
    $Pattern = $Prefix + "$Api CopySubresourceRegion bytes=(\d+)\r?\n" +
        $Prefix + 'Copy part source=(\d+) destination=(\d+) bytes=\1\r?$'
    foreach ($Chunk in [regex]::Matches($Body, $Pattern))
    {
        $From = $Plan.From + $Copied
        $To = $Plan.To + $Copied
        $Count = [long]$Chunk.Groups[1].Value
        if ([long]$Chunk.Groups[2].Value -ne $From -or
            [long]$Chunk.Groups[3].Value -ne $To -or !$Count -or
            $Count -gt $Step - $From % $Step -or
            $Count -gt $Step - $To % $Step)
        {
            throw 'Native copy skipped a range or crossed a segment.'
        }
        $Copied += $Count
    }
    if ($Copied -ne $Plan.Bytes) { throw 'Incomplete native copy.' }
}

function Confirm-StorageArray($Case, $Text, $Prefix, $Api, $Storage)
{
    $Stage = if ($Api -ceq 'D3D10') { 'vs_4_0' } else { 'cs_4_0' }
    $Texels = $Case.Name.EndsWith('storage_texel_buffer_array2')
    # The last three descriptors come from elements 1..3 of the first array.
    $Elements = 0,1,2,3,0,1,2,3,4,1,2,3
    $Views = [regex]::Matches($Text, $Prefix +
        'Compute storage texel format=100 offset=(\d+) bytes=4 write=0\r?$')
    if ($Case.StorageShaders -ne 1 -or $Case.StorageReads -ne 1 -or
        $Case.Dispatches + $Case.VertexDispatches -ne 1 -or
        $Text -cnotmatch ($Prefix + 'Compute inputs=12 push=0 aliases=0 ') -or
        $Text -cnotmatch ($Prefix + 'Compute submit complete dispatches=1') -or
        $Text -cnotmatch ($Prefix + "$Api $Storage readback bytes=4\r?$") -or
        ($Texels -and $Views.Count -ne $Elements.Count))
    {
        throw 'Missing twelve-element descriptor copy execution.'
    }
    for ($I = 0; $I -lt $Elements.Count; ++$I)
    {
        $Image = $Prefix + 'Compute color image extent=64,64 bytes=16384 ' +
            "slot=$($I + 1)\r?$"
        if ($Text -cnotmatch ($Prefix + "DXBC $Stage words=t$I\r?$") -or
            (!$Texels -and $Text -cnotmatch $Image) -or
            ($Texels -and [int]$Views[$I].Groups[1].Value -ne
                256 * $Elements[$I]))
        {
            throw 'Missing reflected SRV or incorrect storage element.'
        }
    }
}
