function Confirm-BlendDraws($Case, $Text, $Prefix, $Api)
{
    $Layout = switch ($Case.Name.Split('.')[5])
    {
        'r5g6b5_unorm_pack16' { 1 }
        'a1r5g5b5_unorm_pack16' { 2 }
        default { 0 }
    }
    $Blends = if ($Layout) { 8 } else { 4 }
    if ($Case.Blends -ne $Blends -or !$Case.ImageReads -or
        $Case.GraphicsDraws -ne ($Blends + [int]($Layout -ne 0)))
    {
        throw 'Missing native blend operations or readback.'
    }
    if (!$Layout) { return }

    # A shader clear is not a blend. Each six-vertex draw has two
    # triangles and must restore packed precision after each one.
    $Format = if ($Layout -eq 1) { 4 } else { 8 }
    $End = 'instances=1 depth=0 indexed=0 discard=0'
    $Complete = "${Api}_QUERY_EVENT complete"
    $Pattern = $Prefix + '((Clear format=|SM4 packed |Packed split |' +
        'Blit from=|' +
        "$Api( blend | draw | blit | image read |_QUERY_EVENT )" +
        ')[^\r\n]*)\r?$'
    $Actual = foreach ($Line in [regex]::Matches($Text, $Pattern))
    {
        $Line.Groups[1].Value
    }
    $Expected = @(
        "Clear format=$Format mip=0 slice=4294967295 aspect=1 " +
            'rect=0,0,32x32 draw=1'
        "SM4 packed layout=$Layout operation=0"
        "$Api draw vertices=3 $End"
        foreach ($Mask in 3,6,12,15)
        {
            'Packed split primitives=2 instances=1 width=3'
            foreach ($Part in 0,1)
            {
                "$Api blend mask=$Mask separate=0"
                "$Api draw vertices=3 $End"
                $Complete
                if ($Mask -eq 3 -and !$Part)
                {
                    "SM4 packed layout=$Layout operation=4"
                }
                "Blit from=$Format to=$Format filter=0 size=32x32"
                "$Api blit vertices=3 $End"
                $Complete
            }
        }
        $Complete
        "SM4 packed layout=$Layout operation=2"
        "Blit from=$Format to=74 filter=0 size=32x32"
        "$Api blit vertices=3 $End"
        $Complete
        "$Api image read format=74 width=32 height=32 pitch=64"
        $Complete
    )
    if (($Actual -join "`n") -cne ($Expected -join "`n") -or
        $Case.ImageReads -ne 1 -or $Case.Blits -ne 9 -or
        $Case.Completions -ne 19)
    {
        throw 'Incomplete packed clear, blend, quantization or readback.'
    }
}

function Confirm-FanDraws($Case, $Text, $Prefix, $Api)
{
    # Compare input counts, restart segments and actual list draws. Two
    # submitted vertices and all-restart streams produce no triangles.
    $Name = $Case.Name
    $Calls = 1
    $Unit = $Restart = $Discard = $Indirect = 0
    if ($Name -cmatch ('^dEQP-VK\.draw\.renderpass\.basic_draw\.' +
        'draw(_indexed)?(_indirect)?\.triangle_fan\.(1|3|17|45)' +
        '(_(single|multi)_command)?$'))
    {
        if ($Matches[1]) { $Unit = 4 }
        if ($Matches[5] -ceq 'multi') { $Calls = 2 }
        if ($Matches[2]) { $Indirect = $Calls }
        $Count = 1 + [int]$Matches[3]
        $Parts = @($Count - 2)
    }
    elseif ($Name -cmatch ('^dEQP-VK\.pipeline\.monolithic\.input_assembly\.' +
        'primitive_(restart|topology)\.index_type_uint(16|32)\.' +
        '(no_restart_|restart_all_|restart_disabled_)?triangle_fan$'))
    {
        $Unit = [int]$Matches[2] / 8
        $Restart = [int]($Matches[1] -ceq 'restart' -and
            $Matches[3] -cne 'restart_disabled_')
        $Count = 12
        $Parts = @(10)
        if ($Matches[3] -ceq 'restart_disabled_')
        {
            $Calls = 2; $Count = 4; $Parts = @(2)
        }
        elseif ($Matches[3] -ceq 'restart_all_')
        {
            $Count = 10; $Parts = @()
        }
        elseif ($Restart -and !$Matches[3])
        {
            $Count = 16; $Parts = @(1,3,4)
        }
    }
    elseif ($Name -cmatch ('^dEQP-VK\.rasterization\.(culling\.' +
        '(front|back|both)_triangle_fan(_reverse)?|' +
        '(flatshading|interpolation\.(basic|projected)|' +
        'primitives\.no_stipple)\.triangle_fan)$'))
    {
        $Discard = [int]$Name.Contains('.both_')
        if (!$Name.Contains('.culling.')) { $Calls = 3 }
        $Count = if ($Name.Contains('.primitives.')) { 5 } else { 6 }
        $Parts = @($Count - 2)
    }
    else { return }
    $Indexed = [int]($Unit -ne 0)
    if ($Case.Swizzles)
    {
        $Swizzle = $Prefix + 'BGRA transfer swizzle\r?\n' + $Prefix +
            "$Api draw vertices=3 instances=1 depth=0 indexed=0 discard=0\r?$"
        if (!$Name.EndsWith('restart_disabled_triangle_fan') -or
            $Case.Swizzles -ne 8 -or
            [regex]::Matches($Text, $Swizzle).Count -ne $Case.Swizzles)
        {
            throw 'Missing BGRA transfer or unexpected extra fan pass.'
        }
        $Text = [regex]::Replace($Text, $Swizzle, '')
    }
    $Pattern = $Prefix + '((Assemble list |' +
        "$Api( list stream | draw ))[^\r\n]*)\r?$"
    $Actual = foreach ($Line in [regex]::Matches($Text, $Pattern))
    {
        $Line.Groups[1].Value
    }
    $Draws = 0
    $Expected = foreach ($I in 1..$Calls)
    {
        "Assemble list kind=2 count=$Count indexed=$Indexed " +
            "restart=$Restart unit=$Unit"
        foreach ($Part in $Parts)
        {
            if (!$Part) { continue }
            ++$Draws
            "$Api list stream count=$Part width=3"
            "$Api draw vertices=$($Part * 3) instances=1 depth=0 " +
                "indexed=1 discard=$Discard"
        }
    }
    if (($Actual -join "`n") -cne ($Expected -join "`n") -or
        [regex]::Matches($Text, $Prefix + 'Indirect draw indexed=').Count -ne
            $Indirect -or $Case.GraphicsDraws -ne $Draws -or
        !$Case.ImageReads -or $Case.Completions -lt 2)
    {
        throw 'Missing fan segments, stream output, list draw or readback.'
    }
}

function Confirm-EtcDraw($Case, $Text, $Prefix, $Api)
{
    # These pinned 2D cases, including the *_compute variants, finish
    # with an indexed textured draw. Do not credit a compute dispatch.
    $Kinds = @('etc2_r8g8b8_unorm','etc2_r8g8b8_srgb',
        'etc2_r8g8b8a1_unorm','etc2_r8g8b8a1_srgb',
        'etc2_r8g8b8a8_unorm','etc2_r8g8b8a8_srgb',
        'eac_r11_unorm','eac_r11_snorm','eac_r11g11_unorm','eac_r11g11_snorm')
    $Token = $Case.Name.Split('.')[-1] -creplace '_block_.*$',''
    $Kind = [array]::IndexOf($Kinds, $Token)
    if ($Kind -lt 0) { throw 'Unknown ETC block layout.' }
    $Format = 147 + $Kind
    $Wide = $Kind -in 4,5,8,9
    $Raw = if ($Wide) { 107 } else { 101 }
    $Unit = if ($Wide) { 16 } else { 8 }
    $Npot = $Case.Name.Contains('_npot')
    $Width = if ($Npot) { 51 } else { 128 }
    $Height = if ($Npot) { 65 } else { 64 }
    $Mips = if ($Npot) { 7 } else { 8 }
    $Complete = "${Api}_QUERY_EVENT complete"
    $Pattern = $Prefix + '((ETC decode |Blit from=|Sample slot=|' +
        "$Api( draw | blit | image |_QUERY_EVENT ))[^\r\n]*)\r?$"
    $Actual = foreach ($Line in [regex]::Matches($Text, $Pattern))
    {
        $Line.Groups[1].Value
    }
    $Expected = @(
        $Complete
        for ($I = 0; $I -lt $Mips; ++$I)
        {
            $W = [Math]::Max(1, $Width -shr $I)
            $H = [Math]::Max(1, $Height -shr $I)
            $X = ($W + 3) -shr 2
            $Y = ($H + 3) -shr 2
            "$Api image upload format=$Raw width=$X height=$Y " +
                "pitch=$($X * $Unit)"
            $Complete
            "ETC decode format=$Format mip=$I blocks=${X}x$Y offset=0,0"
            "Blit from=$Raw to=$Format filter=0 size=${W}x$H"
            "$Api blit vertices=3 instances=1 depth=0 indexed=0 discard=0"
            $Complete
        }
        "Sample slot=0 format=$Format"
        "$Api draw vertices=6 instances=1 depth=0 indexed=1 discard=0"
        $Complete
        "$Api image read format=37 width=$Width height=$Height " +
            "pitch=$($Width * 4)"
        $Complete
    )
    if (($Actual -join "`n") -cne ($Expected -join "`n") -or
        $Case.ImageReads -ne 1 -or $Case.GraphicsDraws -ne 1 -or
        $Case.Blits -ne $Mips -or $Case.ImageUploads -ne $Mips -or
        $Case.Samples -ne 1 -or $Case.Completions -ne 2 * $Mips + 3)
    {
        throw 'Missing ETC block transfer, decode, sampling or readback.'
    }
}
