# Check the decimal VkPhysicalDeviceLimits table in the pinned CTS QPA.
# The earlier nested properties dump prints several integers in hex.
# A CTS Pass alone does not check every Vulkan 1.0 no-feature default.
function Confirm-YukariLimits
{
    param([Xml.XmlElement]$Node)

    $Tables = @($Node.SelectNodes('Text') | Where-Object {
        $_.InnerText.StartsWith('VkPhysicalDeviceLimits = {')
    })
    if ($Tables.Count -ne 1)
    {
        throw 'Expected a single decimal limits table.'
    }
    $Values = @{}
    $Pattern = '(?m)^\s*(\w+) =\s*(\{[^{}]+\}|[^\r\n{}]+)\r?$'
    foreach ($Item in [regex]::Matches($Tables[0].InnerText, $Pattern))
    {
        $Key = $Item.Groups[1].Value
        if ($Values.ContainsKey($Key))
        {
            throw "Duplicate limit: $Key"
        }
        $Values[$Key] = $Item.Groups[2].Value.Trim()
    }
    if ($Values.Count -ne 106)
    {
        throw 'Incomplete VkPhysicalDeviceLimits.'
    }
    $Checked = @{}
    function ValueOf([string]$Key)
    {
        if ($Values.Keys -cnotcontains $Key)
        {
            throw "Missing limit: $Key"
        }
        $Checked[$Key] = $true
        return $Values[$Key]
    }
    function NumbersOf([string]$Key, [int]$Count = 1)
    {
        $Raw = ValueOf $Key
        if (($Count -gt 1) -ne ($Raw -cmatch '^\{[^{}]+\}$'))
        {
            throw "Expected vector: $Key"
        }
        $Fields = $Raw.Trim('{} ') -split ',\s*'
        if ($Fields.Count -ne $Count)
        {
            throw "Incorrect width: $Key"
        }
        foreach ($Field in $Fields)
        {
            $Float = $Key -in 'maxSamplerLodBias','maxSamplerAnisotropy',
                'minInterpolationOffset','maxInterpolationOffset',
                'pointSizeRange','lineWidthRange','pointSizeGranularity',
                'lineWidthGranularity','viewportBoundsRange','timestampPeriod'
            if ($Field -cnotmatch '^-?\d+(\.\d+)?$' -or
                (!$Float -and $Field.Contains('.')))
            {
                throw "Invalid number: $Key"
            }
            [double]::Parse($Field,
                [Globalization.CultureInfo]::InvariantCulture)
        }
    }

    # Three shader stages: device layout counts, not per-stage bindings.
    $Minimum = @{
        maxImageDimension1D = 4096
        maxImageDimension2D = 4096
        maxImageDimension3D = 256
        maxImageDimensionCube = 4096
        maxImageArrayLayers = 256
        maxTexelBufferElements = 65536
        maxUniformBufferRange = 16384
        maxStorageBufferRange = 128MB
        maxPushConstantsSize = 128
        maxMemoryAllocationCount = 4096
        maxSamplerAllocationCount = 4000
        maxBoundDescriptorSets = 4
        maxPerStageDescriptorSamplers = 16
        maxPerStageDescriptorUniformBuffers = 12
        maxPerStageDescriptorStorageBuffers = 4
        maxPerStageDescriptorSampledImages = 16
        maxPerStageDescriptorStorageImages = 4
        maxPerStageDescriptorInputAttachments = 4
        maxDescriptorSetSamplers = 48
        maxDescriptorSetUniformBuffers = 36
        maxDescriptorSetUniformBuffersDynamic = 8
        maxDescriptorSetStorageBuffers = 12
        maxDescriptorSetStorageBuffersDynamic = 4
        maxDescriptorSetSampledImages = 48
        maxDescriptorSetStorageImages = 12
        maxDescriptorSetInputAttachments = 4
        maxVertexInputAttributes = 16
        maxVertexInputBindings = 16
        maxVertexInputAttributeOffset = 2047
        maxVertexInputBindingStride = 2048
        maxVertexOutputComponents = 64
        maxFragmentInputComponents = 64
        maxFragmentOutputAttachments = 4
        maxFragmentCombinedOutputResources = 4
        maxComputeSharedMemorySize = 16384
        maxComputeWorkGroupCount = 65535, 65535, 65535
        maxComputeWorkGroupInvocations = 128
        maxComputeWorkGroupSize = 128, 128, 64
        subPixelPrecisionBits = 4
        subTexelPrecisionBits = 4
        mipmapPrecisionBits = 4
        maxDrawIndexedIndexValue = 16777215
        maxDrawIndirectCount = 1
        maxSamplerLodBias = 2
        viewportSubPixelBits = 0
        maxViewportDimensions = 4096, 4096
        maxTexelOffset = 7
        maxFramebufferWidth = 4096
        maxFramebufferHeight = 4096
        maxFramebufferLayers = 256
        maxColorAttachments = 4
        maxSampleMaskWords = 1
        discreteQueuePriorities = 2
    }
    $Total = NumbersOf maxColorAttachments
    foreach ($Kind in 'UniformBuffers','StorageBuffers','SampledImages',
        'StorageImages','InputAttachments')
    {
        $Total += NumbersOf "maxPerStageDescriptor$Kind"
    }
    $Minimum.maxPerStageResources = [Math]::Min(128.0, $Total)
    foreach ($Key in $Minimum.Keys)
    {
        $Floor = @($Minimum[$Key])
        $Val = @(NumbersOf $Key $Floor.Count)
        for ($I = 0; $I -lt $Floor.Count; ++$I)
        {
            if ($Val[$I] -lt $Floor[$I])
            {
                throw "Limit below floor: $Key component $I"
            }
        }
    }
    $Size = NumbersOf maxViewportDimensions 2
    $Bounds = NumbersOf viewportBoundsRange 2
    $Span = 2 * [Math]::Max($Size[0], $Size[1])
    if ($Size[0] -lt (NumbersOf maxFramebufferWidth) -or
        $Size[1] -lt (NumbersOf maxFramebufferHeight) -or
        $Bounds[0] -gt -$Span -or $Bounds[1] -lt $Span - 1 -or
        (NumbersOf minTexelOffset) -gt -8)
    {
        throw 'Insufficient viewport or texel range.'
    }
    $Alignment = @{
        minMemoryMapAlignment = 64, 4294967295
        minTexelBufferOffsetAlignment = 1, 256
        minUniformBufferOffsetAlignment = 1, 256
        minStorageBufferOffsetAlignment = 1, 256
        optimalBufferCopyOffsetAlignment = 1, [long]::MaxValue
        optimalBufferCopyRowPitchAlignment = 1, [long]::MaxValue
        bufferImageGranularity = 1, 131072
        nonCoherentAtomSize = 1, 256
    }
    foreach ($Key in $Alignment.Keys)
    {
        $N = NumbersOf $Key
        if ($N -lt $Alignment[$Key][0] -or $N -gt $Alignment[$Key][1] -or
            [long]$N -ne $N -or ([long]$N -band ([long]$N - 1)))
        {
            throw "Invalid alignment: $Key"
        }
    }
    foreach ($Kind in 'framebufferColor','framebufferDepth',
        'framebufferStencil','framebufferNoAttachments','sampledImageColor',
        'sampledImageDepth','sampledImageStencil','sampledImageInteger',
        'storageImage')
    {
        $Flags = (ValueOf "${Kind}SampleCounts") -split '\|'
        # Yukari has no 2x or 8x path. Integer 4x is optional, and
        # multisampled storage images are disabled on both backends.
        if ($Flags -cnotcontains 'VK_SAMPLE_COUNT_1_BIT' -or
            ($Flags -cnotmatch '^VK_SAMPLE_COUNT_(1|4)_BIT$') -or
            ($Flags | Select-Object -Unique | Measure-Object).Count -ne
                $Flags.Count -or
            ($Kind -eq 'storageImage' -and $Flags.Count -ne 1) -or
            ($Kind -notin 'storageImage','sampledImageInteger' -and
                $Flags -cnotcontains 'VK_SAMPLE_COUNT_4_BIT'))
        {
            throw "Missing sample count: $Kind"
        }
    }
    # Defaults for the current feature selection, not universal maxima.
    foreach ($Key in @(
        'sparseAddressSpaceSize','maxTessellationGenerationLevel'
        'maxTessellationPatchSize'
        'maxTessellationControlPerVertexInputComponents'
        'maxTessellationControlPerVertexOutputComponents'
        'maxTessellationControlPerPatchOutputComponents'
        'maxTessellationControlTotalOutputComponents'
        'maxTessellationEvaluationInputComponents'
        'maxTessellationEvaluationOutputComponents'
        'maxGeometryShaderInvocations'
        'maxGeometryInputComponents','maxGeometryOutputComponents'
        'maxGeometryOutputVertices','maxGeometryTotalOutputComponents'
        'maxFragmentDualSrcAttachments','minTexelGatherOffset'
        'maxTexelGatherOffset','minInterpolationOffset','maxInterpolationOffset'
        'subPixelInterpolationOffsetBits','timestampComputeAndGraphics'
        'timestampPeriod','maxClipDistances','maxCullDistances'
        'maxCombinedClipAndCullDistances','pointSizeGranularity'
        'lineWidthGranularity','strictLines','standardSampleLocations'
    ))
    {
        if ((NumbersOf $Key) -ne 0)
        {
            throw "Unexpected feature default: $Key"
        }
    }
    if ((NumbersOf maxSamplerAnisotropy) -ne 1 -or
        (NumbersOf maxViewports) -ne 1 -or
        (NumbersOf pointSizeRange 2) -ne 1 -or
        (NumbersOf lineWidthRange 2) -ne 1 -or $Checked.Count -ne 106)
    {
        throw 'Unexpected feature range or unchecked limit.'
    }
    return $Checked.Count
}
