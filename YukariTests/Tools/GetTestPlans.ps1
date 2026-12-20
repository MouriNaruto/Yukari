[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'IcdEnvironment.ps1')

# Every mode starts with the complete pinned Vulkan 1.0 minimum plan.
# Catalog checks its revision, input lists, membership, order and digest.
$Core = @(& (Join-Path $PSScriptRoot 'GetYukariCore10.ps1') -List)
if ($Core.Count -ne 80625) { throw 'Incomplete Vulkan 1.0 test plan.' }

# These optional core features are outside that plan. The maximum vertex
# input, 2D shadow array, multisample and fine derivative cases are already
# in it. Do not append them a second time or drop them on lower profiles.
$Images = 'dEQP-VK.pipeline.monolithic.image.suballocation.' +
    'sampling_type.combined.view_type.cube_array.format'
$Mask = 'dEQP-VK.renderpasses.renderpass1.suballocation.' +
    'attachment_write_mask'
$Extra = @(
    'dEQP-VK.texture.shadow.cube_array.linear.less_d32_sfloat'
    "$Images.r8g8b8a8_unorm.count_1.size.13x13_array_of_36"
    "$Images.r8g8b8a8_uint.count_1.size.13x13_array_of_36"
    'dEQP-VK.image.image_size.cube_array.readonly_12x12x12'
    'dEQP-VK.image.store.with_format.cube_array.r32_sfloat'
    'dEQP-VK.image.store.with_format.cube_array.r8g8b8a8_unorm'
    "$Mask.attachment_count_2.start_index_1"
    "$Mask.attachment_count_4.start_index_2"
)
$Extended = $Core + $Extra
if ($Extended.Count -ne 80633) { throw 'Incomplete extended test plan.' }
# Resolve against the official vk-default sublists and reject duplicates,
# including any overlap between the two sets, before starting a case.
$null = Resolve-CtsCaseLists -Cases $Extended
@{ '10_0' = $Core; '11_0' = $Extended }
