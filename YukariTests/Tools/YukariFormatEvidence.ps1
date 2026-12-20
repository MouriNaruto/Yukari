# Vulkan 1.0 Table of Required Format Support.
# Check the enumerated bits in the optimal and buffer columns separately.
function Confirm-YukariFormat([Xml.XmlElement]$Node, [string]$Name)
{
    $Token = $Name.Split('.')[-1]
    $Mask = switch -Regex -CaseSensitive ($Token)
    {
        '^(b4g4r4a4_unorm_pack16|e5b9g9r9_ufloat_pack32)$' { 'SBL' }
        '^(r5g6b5|a1r5g5b5)_unorm_pack16$' { 'SBLCDM' }
        '^([rb]8g8[rb]8a8_srgb|a8b8g8r8_srgb_pack32)$' { 'SBLCDM' }
        '^(r8|r8g8|b8g8r8a8)_unorm$' { 'SBLCDMVU' }
        '^(a2b10g10r10_unorm_pack32|r16(g16)?_sfloat)$' { 'SBLCDMVU' }
        '^r8(g8)?_snorm$' { 'SBLVU' }
        '^r(8(g8)?|16(g16)?)_[us]int$' { 'SBCDVU' }
        '^(r8g8b8a8_unorm|r16g16b16a16_sfloat)$' { 'SBLWCDMVUX' }
        '^r8g8b8a8_snorm$' { 'SBLWVUX' }
        '^(r8g8b8a8|r16g16b16a16)_[us]int$' { 'SBWCDVUX' }
        '^r32(g32(b32a32)?)?_sfloat$' { 'SBWCDVUX' }
        '^r32g32(b32a32)?_[us]int$' { 'SBWCDVUX' }
        '^a8b8g8r8_unorm_pack32$' { 'SBLCDMVUX' }
        '^a8b8g8r8_snorm_pack32$' { 'SBLVUX' }
        '^a8b8g8r8_[us]int_pack32$' { 'SBCDVUX' }
        '^a2b10g10r10_uint_pack32$' { 'SBCDU' }
        '^r16(g16(b16a16)?)?_[us]norm$' { 'V' }
        '^r32g32b32_([us]int|sfloat)$' { 'V' }
        '^r32_[us]int$' { 'SBWACDVUXY' }
        '^b10g11r11_ufloat_pack32$' { 'SBLU' }
        '^d16_unorm$' { 'SBT' }
        '^d32_sfloat$' { 'SBT' } # SB plus the D32 attachment choice.
        '^d32_sfloat_s8_uint$' { 'T' }
        '^(etc2|eac)_\w+_block$' { 'SBL' }
        default { return 0 }
    }
    $Names = @{
        S='SAMPLED_IMAGE'; B='BLIT_SRC'; L='SAMPLED_IMAGE_FILTER_LINEAR'
        W='STORAGE_IMAGE'; A='STORAGE_IMAGE_ATOMIC'; C='COLOR_ATTACHMENT'
        D='BLIT_DST'; M='COLOR_ATTACHMENT_BLEND'; T='DEPTH_STENCIL_ATTACHMENT'
        V='VERTEX_BUFFER'; U='UNIFORM_TEXEL_BUFFER'; X='STORAGE_TEXEL_BUFFER'
        Y='STORAGE_TEXEL_BUFFER_ATOMIC'
    }
    $Tables = @($Node.SelectNodes('Text') | Where-Object {
        $_.InnerText.StartsWith('VkFormatProperties = {')
    })
    if ($Tables.Count -ne 1) { throw "Missing format table: $Token" }
    $Columns = @{}
    foreach ($Column in 'optimalTiling','buffer')
    {
        $Values = [regex]::Matches($Tables[0].InnerText,
            "(?m)^[ `t]*${Column}Features = ([^`r`n]*)`r?$")
        if ($Values.Count -ne 1) { throw "Missing format column: $Column" }
        $Columns[$Column] = $Values[0].Groups[1].Value -split '\|'
    }
    foreach ($Symbol in $Mask.ToCharArray())
    {
        $Bit = "VK_FORMAT_FEATURE_$($Names[[string]$Symbol])_BIT"
        $Column = if ('VUXY'.Contains($Symbol)) { 'buffer' }
            else { 'optimalTiling' }
        if ($Columns[$Column] -cnotcontains $Bit)
        {
            throw "Missing format support: $Token $Column $Bit"
        }
    }
    return $Mask.Length
}
