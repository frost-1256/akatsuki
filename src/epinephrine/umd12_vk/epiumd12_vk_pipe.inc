// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D12 UMD - Root Signature, State Sub-Objects, DXIL->SPIR-V Shaders & Graphics/Compute PSOs.
// Included by epiumd12_vk_dev.cpp.

// ---- D3D12 DDI -> Vulkan state conversion helpers ----

static VkBlendFactor ConvertBlendFactor(D3D12DDI_BLEND b)
{
    switch (b) {
    case D3D12DDI_BLEND_ZERO:             return VK_BLEND_FACTOR_ZERO;
    case D3D12DDI_BLEND_ONE:              return VK_BLEND_FACTOR_ONE;
    case D3D12DDI_BLEND_SRC_COLOR:        return VK_BLEND_FACTOR_SRC_COLOR;
    case D3D12DDI_BLEND_INV_SRC_COLOR:    return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case D3D12DDI_BLEND_SRC_ALPHA:        return VK_BLEND_FACTOR_SRC_ALPHA;
    case D3D12DDI_BLEND_INV_SRC_ALPHA:    return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case D3D12DDI_BLEND_DEST_ALPHA:       return VK_BLEND_FACTOR_DST_ALPHA;
    case D3D12DDI_BLEND_INV_DEST_ALPHA:   return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case D3D12DDI_BLEND_DEST_COLOR:       return VK_BLEND_FACTOR_DST_COLOR;
    case D3D12DDI_BLEND_INV_DEST_COLOR:   return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case D3D12DDI_BLEND_SRC_ALPHASAT:     return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case D3D12DDI_BLEND_BLEND_FACTOR:     return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case D3D12DDI_BLEND_INVBLEND_FACTOR:  return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case D3D12DDI_BLEND_SRC1_COLOR:       return VK_BLEND_FACTOR_SRC1_COLOR;
    case D3D12DDI_BLEND_INV_SRC1_COLOR:   return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case D3D12DDI_BLEND_SRC1_ALPHA:       return VK_BLEND_FACTOR_SRC1_ALPHA;
    case D3D12DDI_BLEND_INV_SRC1_ALPHA:   return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    case D3D12DDI_BLEND_ALPHA_FACTOR:     return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case D3D12DDI_BLEND_INV_ALPHA_FACTOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    default:                              return VK_BLEND_FACTOR_ONE;
    }
}

static VkBlendOp ConvertBlendOp(D3D12DDI_BLEND_OP op)
{
    switch (op) {
    case D3D12DDI_BLEND_OP_SUBTRACT:     return VK_BLEND_OP_SUBTRACT;
    case D3D12DDI_BLEND_OP_REV_SUBTRACT: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case D3D12DDI_BLEND_OP_MIN:          return VK_BLEND_OP_MIN;
    case D3D12DDI_BLEND_OP_MAX:          return VK_BLEND_OP_MAX;
    default:                             return VK_BLEND_OP_ADD;
    }
}

static VkLogicOp ConvertLogicOp(D3D12DDI_LOGIC_OP op)
{
    switch (op) {
    case D3D12DDI_LOGIC_OP_CLEAR:         return VK_LOGIC_OP_CLEAR;
    case D3D12DDI_LOGIC_OP_SET:           return VK_LOGIC_OP_SET;
    case D3D12DDI_LOGIC_OP_COPY:          return VK_LOGIC_OP_COPY;
    case D3D12DDI_LOGIC_OP_COPY_INVERTED: return VK_LOGIC_OP_COPY_INVERTED;
    case D3D12DDI_LOGIC_OP_NOOP:          return VK_LOGIC_OP_NO_OP;
    case D3D12DDI_LOGIC_OP_INVERT:        return VK_LOGIC_OP_INVERT;
    case D3D12DDI_LOGIC_OP_AND:           return VK_LOGIC_OP_AND;
    case D3D12DDI_LOGIC_OP_NAND:          return VK_LOGIC_OP_NAND;
    case D3D12DDI_LOGIC_OP_OR:            return VK_LOGIC_OP_OR;
    case D3D12DDI_LOGIC_OP_NOR:           return VK_LOGIC_OP_NOR;
    case D3D12DDI_LOGIC_OP_XOR:           return VK_LOGIC_OP_XOR;
    case D3D12DDI_LOGIC_OP_EQUIV:         return VK_LOGIC_OP_EQUIVALENT;
    case D3D12DDI_LOGIC_OP_AND_REVERSE:   return VK_LOGIC_OP_AND_REVERSE;
    case D3D12DDI_LOGIC_OP_AND_INVERTED:  return VK_LOGIC_OP_AND_INVERTED;
    case D3D12DDI_LOGIC_OP_OR_REVERSE:    return VK_LOGIC_OP_OR_REVERSE;
    case D3D12DDI_LOGIC_OP_OR_INVERTED:   return VK_LOGIC_OP_OR_INVERTED;
    default:                              return VK_LOGIC_OP_COPY;
    }
}

static VkStencilOp ConvertStencilOp(D3D12DDI_STENCIL_OP op)
{
    switch (op) {
    case D3D12DDI_STENCIL_OP_ZERO:     return VK_STENCIL_OP_ZERO;
    case D3D12DDI_STENCIL_OP_REPLACE:  return VK_STENCIL_OP_REPLACE;
    case D3D12DDI_STENCIL_OP_INCR_SAT: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case D3D12DDI_STENCIL_OP_DECR_SAT: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case D3D12DDI_STENCIL_OP_INVERT:   return VK_STENCIL_OP_INVERT;
    case D3D12DDI_STENCIL_OP_INCR:     return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case D3D12DDI_STENCIL_OP_DECR:     return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    default:                           return VK_STENCIL_OP_KEEP;
    }
}

static VkCullModeFlags ConvertCullMode(D3D12DDI_CULL_MODE c)
{
    switch (c) {
    case D3D12DDI_CULL_MODE_NONE:  return VK_CULL_MODE_NONE;
    case D3D12DDI_CULL_MODE_FRONT: return VK_CULL_MODE_FRONT_BIT;
    case D3D12DDI_CULL_MODE_BACK:  return VK_CULL_MODE_BACK_BIT;
    default:                       return VK_CULL_MODE_BACK_BIT;
    }
}

static VkPrimitiveTopology ConvertTopologyType(D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE t)
{
    switch (t) {
    case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_LINE:  return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH: return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
    default:                                     return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

static VkPrimitiveTopology ConvertDynamicTopology(D3D12DDI_PRIMITIVE_TOPOLOGY t, bool& outIsStrip)
{
    outIsStrip = false;
    switch (t) {
    case D3D12DDI_PRIMITIVE_TOPOLOGY_POINTLIST:         return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_LINELIST:          return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_LINESTRIP:         outIsStrip = true; return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST:      return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:     outIsStrip = true; return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLEFAN:       outIsStrip = true; return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_LINELIST_ADJ:      return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ:     outIsStrip = true; return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ:  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
    case D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ: outIsStrip = true; return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
    default:
        if ((UINT)t >= (UINT)D3D12DDI_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST) {
            return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
        }
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

// ---- Root Signature DDI ----

static SIZE_T APIENTRY Vk12CalcPrivateRootSignatureSize(
    D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013*)
{
    return sizeof(EpiVk12RootSignature);
}

static bool PopulateRsDescFromDdi(const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013* pArg, EpiVk12RsDesc& out)
{
    out = {};
    if (!pArg || !pArg->pRootSignature_1_1) return false;
    const D3D12DDI_ROOT_SIGNATURE_0013& src = *pArg->pRootSignature_1_1;
    out.version = (uint32_t)pArg->Version;
    out.flags = (uint32_t)src.Flags;

    if (src.NumParameters > 64u || src.NumStaticSamplers > 256u) return false;
    out.params.resize(src.NumParameters);
    for (UINT i = 0; i < src.NumParameters; ++i) {
        const auto& sp = src.pRootParameters[i];
        auto& dp = out.params[i];
        dp.type = static_cast<EpiVk12RsParamType>(sp.ParameterType);
        dp.visibility = static_cast<EpiVk12RsVisibility>(sp.ShaderVisibility);

        switch (sp.ParameterType) {
        case D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE: {
            const UINT nr = sp.DescriptorTable.NumDescriptorRanges;
            if (nr > 256u) return false;
            dp.ranges.resize(nr);
            for (UINT r = 0; r < nr; ++r) {
                const auto& sr = sp.DescriptorTable.pDescriptorRanges[r];
                auto& dr = dp.ranges[r];
                dr.type = static_cast<EpiVk12RsRangeType>(sr.RangeType);
                dr.numDescriptors = sr.NumDescriptors;
                dr.baseShaderRegister = sr.BaseShaderRegister;
                dr.registerSpace = sr.RegisterSpace;
                dr.flags = (uint32_t)sr.Flags;
                dr.offsetInTable = sr.OffsetInDescriptorsFromTableStart;
            }
            break;
        }
        case D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
            dp.shaderRegister = sp.Constants.ShaderRegister;
            dp.registerSpace = sp.Constants.RegisterSpace;
            dp.num32BitValues = sp.Constants.Num32BitValues;
            break;
        case D3D12DDI_ROOT_PARAMETER_TYPE_CBV:
        case D3D12DDI_ROOT_PARAMETER_TYPE_SRV:
        case D3D12DDI_ROOT_PARAMETER_TYPE_UAV:
            dp.shaderRegister = sp.Descriptor.ShaderRegister;
            dp.registerSpace = sp.Descriptor.RegisterSpace;
            dp.descriptorFlags = (uint32_t)sp.Descriptor.Flags;
            break;
        default:
            return false;
        }
    }

    out.staticSamplers.resize(src.NumStaticSamplers);
    for (UINT i = 0; i < src.NumStaticSamplers; ++i) {
        const auto& ss = src.pStaticSamplers[i];
        auto& ds = out.staticSamplers[i];
        ds.filter = (uint32_t)ss.Filter;
        ds.addressU = (uint32_t)ss.AddressU;
        ds.addressV = (uint32_t)ss.AddressV;
        ds.addressW = (uint32_t)ss.AddressW;
        ds.mipLodBias = ss.MipLODBias;
        ds.maxAnisotropy = ss.MaxAnisotropy;
        ds.comparisonFunc = (uint32_t)ss.ComparisonFunc;
        ds.borderColor = (uint32_t)ss.BorderColor;
        ds.minLod = ss.MinLOD;
        ds.maxLod = ss.MaxLOD;
        ds.shaderRegister = ss.ShaderRegister;
        ds.registerSpace = ss.RegisterSpace;
        ds.visibility = static_cast<EpiVk12RsVisibility>(ss.ShaderVisibility);
    }

    return EpiVk12ResolveTableOffsets(out);
}

static void DestroyRootSignatureResources(EpiVk12Device* d, EpiVk12RootSignature* rs)
{
    if (!d || !rs) return;
    if (rs->pipelineLayout) {
        d->vk.DestroyPipelineLayout(d->dev, rs->pipelineLayout, nullptr);
        rs->pipelineLayout = VK_NULL_HANDLE;
    }
    if (rs->setLayout) {
        d->vk.DestroyDescriptorSetLayout(d->dev, rs->setLayout, nullptr);
        rs->setLayout = VK_NULL_HANDLE;
    }
    for (VkSampler s : rs->staticSamplers) {
        if (s) d->vk.DestroySampler(d->dev, s, nullptr);
    }
    rs->staticSamplers.clear();
}

static HRESULT APIENTRY Vk12CreateRootSignature(
    D3D12DDI_HDEVICE hDev,
    const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013* pArg,
    D3D12DDI_HROOTSIGNATURE hRs)
{
    EpiVk12Device* d = Dev(hDev);
    if (!d || d->deviceLost) return DXGI_ERROR_DEVICE_REMOVED;
    if (!pArg || !hRs.pDrvPrivate) return E_INVALIDARG;

    auto* rs = new (hRs.pDrvPrivate) EpiVk12RootSignature();
    if (!PopulateRsDescFromDdi(pArg, rs->desc)) {
        EpiVk12Log("CreateRootSignature: invalid DDI root signature desc");
        rs->~EpiVk12RootSignature();
        return E_INVALIDARG;
    }

    EpiVk12BuildRootSigPlan(rs->desc, rs->plan);

    // Create immutable VkSamplers for all static samplers.
    rs->staticSamplers.resize(rs->desc.staticSamplers.size(), VK_NULL_HANDLE);
    for (size_t i = 0; i < rs->desc.staticSamplers.size(); ++i) {
        const auto& s = rs->desc.staticSamplers[i];
        const auto filt = static_cast<D3D12DDI_FILTER>(s.filter);
        VkSamplerCreateInfo ci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        ci.minFilter = (D3D12DDI_DECODE_MIN_FILTER(filt) == D3D12DDI_FILTER_TYPE_LINEAR) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        ci.magFilter = (D3D12DDI_DECODE_MAG_FILTER(filt) == D3D12DDI_FILTER_TYPE_LINEAR) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        ci.mipmapMode = (D3D12DDI_DECODE_MIP_FILTER(filt) == D3D12DDI_FILTER_TYPE_LINEAR)
                            ? VK_SAMPLER_MIPMAP_MODE_LINEAR
                            : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        ci.addressModeU = ConvertAddressMode(static_cast<D3D12DDI_TEXTURE_ADDRESS_MODE>(s.addressU));
        ci.addressModeV = ConvertAddressMode(static_cast<D3D12DDI_TEXTURE_ADDRESS_MODE>(s.addressV));
        ci.addressModeW = ConvertAddressMode(static_cast<D3D12DDI_TEXTURE_ADDRESS_MODE>(s.addressW));
        ci.mipLodBias = s.mipLodBias;
        ci.anisotropyEnable = (D3D12DDI_DECODE_IS_ANISOTROPIC_FILTER(filt) && d->feats.samplerAnisotropy) ? VK_TRUE : VK_FALSE;
        ci.maxAnisotropy = (float)(s.maxAnisotropy ? s.maxAnisotropy : 1u);
        const auto reduction = D3D12DDI_DECODE_FILTER_REDUCTION(filt);
        ci.compareEnable = (reduction == D3D12DDI_FILTER_REDUCTION_TYPE_COMPARISON) ? VK_TRUE : VK_FALSE;
        ci.compareOp = ConvertCompareFunc(s.comparisonFunc);
        ci.minLod = s.minLod;
        ci.maxLod = s.maxLod;
        ci.borderColor = ConvertStaticBorderColor(s.borderColor);

        VkSamplerReductionModeCreateInfo redCi = { VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO };
        if (d->hasSamplerFilterMinmax &&
            (reduction == D3D12DDI_FILTER_REDUCTION_TYPE_MINIMUM || reduction == D3D12DDI_FILTER_REDUCTION_TYPE_MAXIMUM)) {
            redCi.reductionMode = (reduction == D3D12DDI_FILTER_REDUCTION_TYPE_MINIMUM)
                                      ? VK_SAMPLER_REDUCTION_MODE_MIN
                                      : VK_SAMPLER_REDUCTION_MODE_MAX;
            ci.pNext = &redCi;
        }

        const VkResult vr = d->vk.CreateSampler(d->dev, &ci, nullptr, &rs->staticSamplers[i]);
        if (vr != VK_SUCCESS) {
            EpiVk12Log("CreateRootSignature: vkCreateSampler[%zu] -> %d", i, (int)vr);
            DestroyRootSignatureResources(d, rs);
            rs->~EpiVk12RootSignature();
            return E_OUTOFMEMORY;
        }
    }

    // Create Set 0 VkDescriptorSetLayout if the root signature has any descriptors/samplers.
    if (!rs->plan.set0Bindings.empty()) {
        std::vector<VkDescriptorSetLayoutBinding> vkBindings(rs->plan.set0Bindings.size());
        std::vector<VkDescriptorBindingFlags> vkFlags(rs->plan.set0Bindings.size(), 0u);
        for (size_t i = 0; i < rs->plan.set0Bindings.size(); ++i) {
            const auto& src = rs->plan.set0Bindings[i];
            auto& dst = vkBindings[i];
            dst.binding = src.binding;
            dst.descriptorType = static_cast<VkDescriptorType>(src.vkDescType);
            dst.descriptorCount = src.descriptorCount;
            dst.stageFlags = VK_SHADER_STAGE_ALL;
            if (src.immutableSamplerIdx >= 0 && (size_t)src.immutableSamplerIdx < rs->staticSamplers.size()) {
                dst.pImmutableSamplers = &rs->staticSamplers[(size_t)src.immutableSamplerIdx];
                vkFlags[i] = 0u;
            } else {
                dst.pImmutableSamplers = nullptr;
                vkFlags[i] = d->hasDescriptorPartiallyBound ? VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT : 0u;
            }
        }

        VkDescriptorSetLayoutBindingFlagsCreateInfo flagsCi = {
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO
        };
        flagsCi.bindingCount = (uint32_t)vkFlags.size();
        flagsCi.pBindingFlags = vkFlags.data();

        VkDescriptorSetLayoutCreateInfo dslCi = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        if (d->hasDescriptorPartiallyBound) dslCi.pNext = &flagsCi;
        dslCi.bindingCount = (uint32_t)vkBindings.size();
        dslCi.pBindings = vkBindings.data();

        const VkResult vr = d->vk.CreateDescriptorSetLayout(d->dev, &dslCi, nullptr, &rs->setLayout);
        if (vr != VK_SUCCESS) {
            EpiVk12Log("CreateRootSignature: vkCreateDescriptorSetLayout(n=%zu) -> %d", vkBindings.size(), (int)vr);
            DestroyRootSignatureResources(d, rs);
            rs->~EpiVk12RootSignature();
            return E_OUTOFMEMORY;
        }
    }

    // Create VkPipelineLayout (Set 0 + push constants).
    VkPushConstantRange pcr = {};
    uint32_t pushBytes = rs->plan.totalPushWords * 4u;
    if (pushBytes > 0u) {
        const uint32_t maxPush = d->limits.maxPushConstantsSize ? d->limits.maxPushConstantsSize : 128u;
        if (pushBytes > maxPush) {
            EpiVk12Log("CreateRootSignature: push constant bytes %u exceeds device limit %u; clamping", pushBytes, maxPush);
            pushBytes = maxPush;
        }
        pcr.stageFlags = VK_SHADER_STAGE_ALL;
        pcr.offset = 0;
        pcr.size = pushBytes;
    }

    VkPipelineLayoutCreateInfo plCi = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    plCi.setLayoutCount = rs->setLayout ? 1u : 0u;
    plCi.pSetLayouts = rs->setLayout ? &rs->setLayout : nullptr;
    plCi.pushConstantRangeCount = pushBytes ? 1u : 0u;
    plCi.pPushConstantRanges = pushBytes ? &pcr : nullptr;

    const VkResult vr = d->vk.CreatePipelineLayout(d->dev, &plCi, nullptr, &rs->pipelineLayout);
    if (vr != VK_SUCCESS) {
        EpiVk12Log("CreateRootSignature: vkCreatePipelineLayout -> %d", (int)vr);
        DestroyRootSignatureResources(d, rs);
        rs->~EpiVk12RootSignature();
        return E_OUTOFMEMORY;
    }

    InterlockedIncrement(&d->cntRootSigs);
    EpiVk12LogVerbose("CreateRootSignature S_OK params=%zu staticSamplers=%zu bindings=%zu pushWords=%u",
                      rs->desc.params.size(), rs->desc.staticSamplers.size(),
                      rs->plan.set0Bindings.size(), rs->plan.totalPushWords);
    return S_OK;
}

static void APIENTRY Vk12DestroyRootSignature(D3D12DDI_HDEVICE hDev, D3D12DDI_HROOTSIGNATURE hRs)
{
    EpiVk12Device* d = Dev(hDev);
    auto* rs = static_cast<EpiVk12RootSignature*>(hRs.pDrvPrivate);
    if (!rs) return;
    if (d) DestroyRootSignatureResources(d, rs);
    rs->~EpiVk12RootSignature();
}

// ---- Element Layout, Blend, DepthStencil, Rasterizer Sub-Objects ----

static SIZE_T APIENTRY Vk12CalcPrivateElementLayoutSize(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATEELEMENTLAYOUT_0010*)
{
    return sizeof(EpiVk12ElementLayout);
}

static void APIENTRY Vk12CreateElementLayout(
    D3D12DDI_HDEVICE, const D3D12DDIARG_CREATEELEMENTLAYOUT_0010* p, D3D12DDI_HELEMENTLAYOUT hEl)
{
    if (!hEl.pDrvPrivate) return;
    auto* el = new (hEl.pDrvPrivate) EpiVk12ElementLayout();
    if (p && p->NumElements > 0 && p->pVertexElements) {
        el->elements.assign(p->pVertexElements, p->pVertexElements + p->NumElements);
    }
}

static void APIENTRY Vk12DestroyElementLayout(D3D12DDI_HDEVICE, D3D12DDI_HELEMENTLAYOUT hEl)
{
    auto* el = static_cast<EpiVk12ElementLayout*>(hEl.pDrvPrivate);
    if (el) el->~EpiVk12ElementLayout();
}

static SIZE_T APIENTRY Vk12CalcPrivateBlendStateSize(D3D12DDI_HDEVICE, const D3D12DDI_BLEND_DESC_0010*)
{
    return sizeof(EpiVk12BlendState);
}

static void APIENTRY Vk12CreateBlendState(
    D3D12DDI_HDEVICE, const D3D12DDI_BLEND_DESC_0010* p, D3D12DDI_HBLENDSTATE hBs)
{
    if (!hBs.pDrvPrivate) return;
    auto* bs = new (hBs.pDrvPrivate) EpiVk12BlendState();
    if (p) bs->desc = *p;
}

static void APIENTRY Vk12DestroyBlendState(D3D12DDI_HDEVICE, D3D12DDI_HBLENDSTATE hBs)
{
    auto* bs = static_cast<EpiVk12BlendState*>(hBs.pDrvPrivate);
    if (bs) bs->~EpiVk12BlendState();
}

static SIZE_T APIENTRY Vk12CalcPrivateDepthStencilStateSize(D3D12DDI_HDEVICE, const D3D12DDI_DEPTH_STENCIL_DESC_0010*)
{
    return sizeof(EpiVk12DepthStencilState);
}

static void APIENTRY Vk12CreateDepthStencilState(
    D3D12DDI_HDEVICE, const D3D12DDI_DEPTH_STENCIL_DESC_0010* p, D3D12DDI_HDEPTHSTENCILSTATE hDs)
{
    if (!hDs.pDrvPrivate) return;
    auto* ds = new (hDs.pDrvPrivate) EpiVk12DepthStencilState();
    if (p) ds->desc = *p;
}

static void APIENTRY Vk12DestroyDepthStencilState(D3D12DDI_HDEVICE, D3D12DDI_HDEPTHSTENCILSTATE hDs)
{
    auto* ds = static_cast<EpiVk12DepthStencilState*>(hDs.pDrvPrivate);
    if (ds) ds->~EpiVk12DepthStencilState();
}

static SIZE_T APIENTRY Vk12CalcPrivateRasterizerStateSize(D3D12DDI_HDEVICE, const D3D12DDI_RASTERIZER_DESC_0010*)
{
    return sizeof(EpiVk12RasterizerState);
}

static void APIENTRY Vk12CreateRasterizerState(
    D3D12DDI_HDEVICE, const D3D12DDI_RASTERIZER_DESC_0010* p, D3D12DDI_HRASTERIZERSTATE hRs)
{
    if (!hRs.pDrvPrivate) return;
    auto* rs = new (hRs.pDrvPrivate) EpiVk12RasterizerState();
    if (p) rs->desc = *p;
}

static void APIENTRY Vk12DestroyRasterizerState(D3D12DDI_HDEVICE, D3D12DDI_HRASTERIZERSTATE hRs)
{
    auto* rs = static_cast<EpiVk12RasterizerState*>(hRs.pDrvPrivate);
    if (rs) rs->~EpiVk12RasterizerState();
}

// ---- Shader Sub-Objects (stores DDI shader code for compilation at CreatePipelineState time) ----

static SIZE_T APIENTRY Vk12CalcPrivateShaderSize(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_SHADER_0010*)
{
    return sizeof(EpiVk12Shader);
}

static void CreateShaderCommon(
    EpiVk12ShaderStage stage, const D3D12DDIARG_CREATE_SHADER_0010* p, D3D12DDI_HSHADER hSh)
{
    if (!hSh.pDrvPrivate) return;
    auto* sh = new (hSh.pDrvPrivate) EpiVk12Shader();
    sh->stage = stage;
    if (!p) return;
    sh->hRootSig = p->hRootSignature;
    if (p->pShaderCode) {
        const size_t bytes = EpiVk12MeasureDdiShaderCodeBytes(p->pShaderCode);
        if (bytes >= 8u) {
            const auto* raw = reinterpret_cast<const uint8_t*>(p->pShaderCode);
            sh->bytecode.assign(raw, raw + bytes);
        }
    }
    if (stage != EpiVk12ShaderStage::Compute && p->IOSignatures.Standard) {
        const auto* io = p->IOSignatures.Standard;
        if (io->pInputSignature && io->NumInputSignatureEntries <= 64u) {
            sh->ioSigs.inputs.resize(io->NumInputSignatureEntries);
            for (UINT i = 0; i < io->NumInputSignatureEntries; ++i) {
                const auto& e = io->pInputSignature[i];
                sh->ioSigs.inputs[i] = {
                    (uint32_t)e.SystemValue, e.Register, e.Mask, e.Stream,
                    (uint32_t)e.RegisterComponentType, (uint32_t)e.MinPrecision
                };
            }
        }
        if (io->pOutputSignature && io->NumOutputSignatureEntries <= 64u) {
            sh->ioSigs.outputs.resize(io->NumOutputSignatureEntries);
            for (UINT i = 0; i < io->NumOutputSignatureEntries; ++i) {
                const auto& e = io->pOutputSignature[i];
                sh->ioSigs.outputs[i] = {
                    (uint32_t)e.SystemValue, e.Register, e.Mask, e.Stream,
                    (uint32_t)e.RegisterComponentType, (uint32_t)e.MinPrecision
                };
            }
        }
    }
}

static void APIENTRY Vk12CreateVertexShader(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_SHADER_0010* p, D3D12DDI_HSHADER h)
{
    CreateShaderCommon(EpiVk12ShaderStage::Vertex, p, h);
}

static void APIENTRY Vk12CreatePixelShader(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_SHADER_0010* p, D3D12DDI_HSHADER h)
{
    CreateShaderCommon(EpiVk12ShaderStage::Pixel, p, h);
}

static void APIENTRY Vk12CreateComputeShader(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_SHADER_0010* p, D3D12DDI_HSHADER h)
{
    CreateShaderCommon(EpiVk12ShaderStage::Compute, p, h);
}

static void APIENTRY Vk12CreateGeometryShader(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_SHADER_0010* p, D3D12DDI_HSHADER h)
{
    CreateShaderCommon(EpiVk12ShaderStage::Geometry, p, h);
}

static void APIENTRY Vk12CreateHullShader(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_SHADER_0010* p, D3D12DDI_HSHADER h)
{
    CreateShaderCommon(EpiVk12ShaderStage::Hull, p, h);
}

static void APIENTRY Vk12CreateDomainShader(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_SHADER_0010* p, D3D12DDI_HSHADER h)
{
    CreateShaderCommon(EpiVk12ShaderStage::Domain, p, h);
}

static void APIENTRY Vk12DestroyShader(D3D12DDI_HDEVICE, D3D12DDI_HSHADER h)
{
    auto* sh = static_cast<EpiVk12Shader*>(h.pDrvPrivate);
    if (sh) sh->~EpiVk12Shader();
}

// ---- Pipeline State Objects (Graphics & Compute via Vulkan 1.3 Dynamic Rendering) ----

static bool CompileShaderToVkModule(
    EpiVk12Device* d,
    const EpiVk12Shader* sh,
    const EpiVk12RootSignature* rs,
    VkShaderModule* outMod,
    std::string* outEntry)
{
    *outMod = VK_NULL_HANDLE;
    if (!d || !sh || sh->bytecode.empty()) return false;

    EpiVk12DxilOptions opts = {};
    opts.scalarBlockLayout = d->hasScalarBlockLayout;
    opts.demoteToHelper = d->hasDemoteToHelper;
    opts.typedUavReadWithoutFormat = d->hasStorageImageReadWithoutFormat;
    opts.ssboAlignment = 1u;

    EpiVk12CompiledSpv spv;
    const EpiVk12RsPlan* plan = rs ? &rs->plan : nullptr;
    if (!EpiVk12CompileShaderToSpirv(sh->bytecode.data(), sh->bytecode.size(), plan, opts, spv, &sh->ioSigs)) {
        EpiVk12Log("dxil-spirv compile failed (stage=%u bytes=%zu): %s",
                   (UINT)sh->stage, sh->bytecode.size(), spv.logMessages.c_str());
        return false;
    }

    VkShaderModuleCreateInfo smCi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    smCi.codeSize = spv.words.size() * sizeof(uint32_t);
    smCi.pCode = spv.words.data();
    const VkResult vr = d->vk.CreateShaderModule(d->dev, &smCi, nullptr, outMod);
    if (vr != VK_SUCCESS) {
        EpiVk12Log("vkCreateShaderModule(stage=%u words=%zu) -> %d", (UINT)sh->stage, spv.words.size(), (int)vr);
        return false;
    }

    if (outEntry) *outEntry = spv.entryPoint.empty() ? "main" : spv.entryPoint;
    const auto insp = EpiVk12InspectSpirv(spv.words);
    uint32_t w0 = 0, w1 = 0;
    if (sh->bytecode.size() >= 8u) {
        memcpy(&w0, sh->bytecode.data(), 4u);
        memcpy(&w1, sh->bytecode.data() + 4u, 4u);
    }
    EpiVk12LogVerbose("CompileShader stage=%u raw=(0x%08X,0x%08X,%zuB) spv=(%zuw ver=0x%X model=%u ep=%s)",
                      (UINT)sh->stage, w0, w1, sh->bytecode.size(), spv.words.size(),
                      spv.words.size() > 1 ? spv.words[1] : 0u, insp.executionModel, insp.entryPoint.c_str());
    return true;
}

static SIZE_T APIENTRY Vk12CalcPrivatePipelineStateSize(
    D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_PIPELINE_STATE_0010*)
{
    return sizeof(EpiVk12PipelineState);
}

static HRESULT APIENTRY Vk12CreatePipelineState(
    D3D12DDI_HDEVICE hDev,
    const D3D12DDIARG_CREATE_PIPELINE_STATE_0010* p,
    D3D12DDI_HPIPELINESTATE hPso,
    D3D12DDI_HRTPIPELINESTATE)
{
    EpiVk12Device* d = Dev(hDev);
    if (!d || d->deviceLost) return DXGI_ERROR_DEVICE_REMOVED;
    if (!p || !hPso.pDrvPrivate) return E_INVALIDARG;

    auto* pso = new (hPso.pDrvPrivate) EpiVk12PipelineState();
    auto* rs = static_cast<EpiVk12RootSignature*>(p->hRootSignature.pDrvPrivate);
    pso->rootSig = rs;

    if (rs && rs->pipelineLayout) {
        pso->layout = rs->pipelineLayout;
        pso->ownsLayout = false;
    } else {
        VkPipelineLayoutCreateInfo plCi = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        if (d->vk.CreatePipelineLayout(d->dev, &plCi, nullptr, &pso->layout) != VK_SUCCESS) {
            pso->~EpiVk12PipelineState();
            return E_OUTOFMEMORY;
        }
        pso->ownsLayout = true;
    }

    // ---- Compute Pipeline ----
    if (p->hComputeShader.pDrvPrivate) {
        pso->isCompute = true;
        auto* cs = static_cast<EpiVk12Shader*>(p->hComputeShader.pDrvPrivate);
        VkShaderModule csMod = VK_NULL_HANDLE;
        std::string csEntry;
        if (!CompileShaderToVkModule(d, cs, rs, &csMod, &csEntry)) {
            if (pso->ownsLayout && pso->layout) d->vk.DestroyPipelineLayout(d->dev, pso->layout, nullptr);
            pso->~EpiVk12PipelineState();
            return E_FAIL;
        }

        VkComputePipelineCreateInfo cpCi = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        cpCi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpCi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpCi.stage.module = csMod;
        cpCi.stage.pName = csEntry.c_str();
        cpCi.layout = pso->layout;

        const VkResult vr = d->vk.CreateComputePipelines(d->dev, d->pipeCache.cache, 1, &cpCi, nullptr, &pso->pipeline);
        d->vk.DestroyShaderModule(d->dev, csMod, nullptr);
        if (vr != VK_SUCCESS) {
            EpiVk12Log("CreatePipelineState(CS): vkCreateComputePipelines -> %d", (int)vr);
            if (pso->ownsLayout && pso->layout) d->vk.DestroyPipelineLayout(d->dev, pso->layout, nullptr);
            pso->~EpiVk12PipelineState();
            return E_FAIL;
        }

        d->pipeCache.NoteCompiled();
        InterlockedIncrement(&d->cntPsos);
        EpiVk12LogVerbose("CreatePipelineState(CS) S_OK entry=%s", csEntry.c_str());
        return S_OK;
    }

    // ---- Graphics Pipeline ----
    pso->isCompute = false;
    pso->ibStripCut = p->IBStripCutValue;
    pso->topoType = p->PrimitiveTopologyType;

    auto* vs = static_cast<EpiVk12Shader*>(p->hVertexShader.pDrvPrivate);
    auto* ps = static_cast<EpiVk12Shader*>(p->hPixelShader.pDrvPrivate);
    if (!vs) {
        EpiVk12Log("CreatePipelineState(GFX): missing vertex shader");
        if (pso->ownsLayout && pso->layout) d->vk.DestroyPipelineLayout(d->dev, pso->layout, nullptr);
        pso->~EpiVk12PipelineState();
        return E_INVALIDARG;
    }

    VkShaderModule vsMod = VK_NULL_HANDLE;
    VkShaderModule psMod = VK_NULL_HANDLE;
    std::string vsEntry, psEntry;

    if (!CompileShaderToVkModule(d, vs, rs, &vsMod, &vsEntry)) {
        if (pso->ownsLayout && pso->layout) d->vk.DestroyPipelineLayout(d->dev, pso->layout, nullptr);
        pso->~EpiVk12PipelineState();
        return E_FAIL;
    }
    if (ps && !ps->bytecode.empty()) {
        if (!CompileShaderToVkModule(d, ps, rs, &psMod, &psEntry)) {
            d->vk.DestroyShaderModule(d->dev, vsMod, nullptr);
            if (pso->ownsLayout && pso->layout) d->vk.DestroyPipelineLayout(d->dev, pso->layout, nullptr);
            pso->~EpiVk12PipelineState();
            return E_FAIL;
        }
    }

    VkPipelineShaderStageCreateInfo stages[2] = {};
    uint32_t stageCount = 0;
    stages[stageCount].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[stageCount].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[stageCount].module = vsMod;
    stages[stageCount].pName = vsEntry.c_str();
    ++stageCount;

    if (psMod) {
        stages[stageCount].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[stageCount].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[stageCount].module = psMod;
        stages[stageCount].pName = psEntry.c_str();
        ++stageCount;
    }

    // Vertex Input (stride supplied dynamically via VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE + vkCmdBindVertexBuffers2)
    std::vector<VkVertexInputBindingDescription> vBindings;
    std::vector<VkVertexInputAttributeDescription> vAttribs;
    if (auto* el = static_cast<EpiVk12ElementLayout*>(p->hElementLayout.pDrvPrivate)) {
        uint32_t slotRunningOff[32] = {};
        bool slotSeen[32] = {};
        for (const auto& e : el->elements) {
            const EpiVk12FormatInfo fi = EpiVk12GetFormatInfo((uint32_t)e.Format);
            if (fi.vkFmt == 0u || e.InputSlot >= 32u) continue;
            uint32_t off = e.AlignedByteOffset;
            if (off == 0xFFFFFFFFu) off = slotRunningOff[e.InputSlot];
            slotRunningOff[e.InputSlot] = off + fi.blockBytes;

            if (!slotSeen[e.InputSlot]) {
                slotSeen[e.InputSlot] = true;
                VkVertexInputBindingDescription bd = {};
                bd.binding = e.InputSlot;
                bd.stride = 0u; // dynamic via vkCmdBindVertexBuffers2
                bd.inputRate = (e.InputSlotClass == D3D12DDI_INPUT_CLASSIFICIATION_PER_INSTANCE_DATA)
                                   ? VK_VERTEX_INPUT_RATE_INSTANCE
                                   : VK_VERTEX_INPUT_RATE_VERTEX;
                vBindings.push_back(bd);
            }
            VkVertexInputAttributeDescription ad = {};
            ad.location = e.InputRegister;
            ad.binding = e.InputSlot;
            ad.format = static_cast<VkFormat>(fi.vkFmt);
            ad.offset = off;
            vAttribs.push_back(ad);
        }
    }
    pso->numVertexBindings = (uint32_t)vBindings.size();

    VkPipelineVertexInputStateCreateInfo viCi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    viCi.vertexBindingDescriptionCount = (uint32_t)vBindings.size();
    viCi.pVertexBindingDescriptions = vBindings.empty() ? nullptr : vBindings.data();
    viCi.vertexAttributeDescriptionCount = (uint32_t)vAttribs.size();
    viCi.pVertexAttributeDescriptions = vAttribs.empty() ? nullptr : vAttribs.data();

    VkPipelineInputAssemblyStateCreateInfo iaCi = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    iaCi.topology = ConvertTopologyType(p->PrimitiveTopologyType);
    iaCi.primitiveRestartEnable = VK_FALSE; // dynamic via VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE

    VkPipelineViewportStateCreateInfo vpCi = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vpCi.viewportCount = 1;
    vpCi.scissorCount = 1;

    // Rasterizer (negative viewport height preserves D3D12 CW=front without flipping frontFace)
    auto* rast = static_cast<EpiVk12RasterizerState*>(p->hRasterizerState.pDrvPrivate);
    VkPipelineRasterizationStateCreateInfo rsCi = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rsCi.depthClampEnable = (rast && !rast->desc.DepthClipEnable && d->feats.depthClamp) ? VK_TRUE : VK_FALSE;
    rsCi.rasterizerDiscardEnable = VK_FALSE;
    rsCi.polygonMode = (rast && rast->desc.FillMode == D3D12DDI_FILL_MODE_WIREFRAME && d->feats.fillModeNonSolid)
                           ? VK_POLYGON_MODE_LINE
                           : VK_POLYGON_MODE_FILL;
    rsCi.cullMode = rast ? ConvertCullMode(rast->desc.CullMode) : VK_CULL_MODE_BACK_BIT;
    rsCi.frontFace = (rast && rast->desc.FrontCounterClockwise)
                         ? VK_FRONT_FACE_COUNTER_CLOCKWISE
                         : VK_FRONT_FACE_CLOCKWISE;
    rsCi.depthBiasEnable = (rast && (rast->desc.DepthBias != 0 || rast->desc.SlopeScaledDepthBias != 0.0f))
                               ? VK_TRUE
                               : VK_FALSE;
    rsCi.depthBiasConstantFactor = rast ? (float)rast->desc.DepthBias : 0.0f;
    rsCi.depthBiasClamp = (rast && d->feats.depthBiasClamp) ? rast->desc.DepthBiasClamp : 0.0f;
    rsCi.depthBiasSlopeFactor = rast ? rast->desc.SlopeScaledDepthBias : 0.0f;
    rsCi.lineWidth = 1.0f;

    // Multisample
    auto* blend = static_cast<EpiVk12BlendState*>(p->hBlendState.pDrvPrivate);
    const VkSampleMask sampleMask = p->SampleMask ? p->SampleMask : 0xFFFFFFFFu;
    VkPipelineMultisampleStateCreateInfo msCi = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    msCi.rasterizationSamples = static_cast<VkSampleCountFlagBits>(p->SampleDesc.Count ? p->SampleDesc.Count : 1u);
    msCi.alphaToCoverageEnable = (blend && blend->desc.AlphaToCoverageEnable) ? VK_TRUE : VK_FALSE;
    msCi.pSampleMask = &sampleMask;

    // Depth-Stencil
    auto* ds = static_cast<EpiVk12DepthStencilState*>(p->hDepthStencilState.pDrvPrivate);
    VkPipelineDepthStencilStateCreateInfo dsCi = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    if (ds) {
        dsCi.depthTestEnable = ds->desc.DepthEnable ? VK_TRUE : VK_FALSE;
        dsCi.depthWriteEnable = (ds->desc.DepthEnable && ds->desc.DepthWriteMask == D3D12DDI_DEPTH_WRITE_MASK_ALL)
                                    ? VK_TRUE
                                    : VK_FALSE;
        dsCi.depthCompareOp = ConvertCompareFunc((uint32_t)ds->desc.DepthFunc);
        dsCi.stencilTestEnable = ds->desc.StencilEnable ? VK_TRUE : VK_FALSE;
        auto fillStencil = [&](const D3D12DDI_DEPTH_STENCILOP_DESC& s) {
            VkStencilOpState o = {};
            o.failOp = ConvertStencilOp(s.StencilFailOp);
            o.passOp = ConvertStencilOp(s.StencilPassOp);
            o.depthFailOp = ConvertStencilOp(s.StencilDepthFailOp);
            o.compareOp = ConvertCompareFunc((uint32_t)s.StencilFunc);
            o.compareMask = ds->desc.StencilReadMask;
            o.writeMask = ds->desc.StencilWriteMask;
            o.reference = 0; // dynamic via VK_DYNAMIC_STATE_STENCIL_REFERENCE
            return o;
        };
        dsCi.front = fillStencil(ds->desc.FrontFace);
        dsCi.back = fillStencil(ds->desc.BackFace);
    }

    // Dynamic Rendering formats & Color Blend attachments
    const uint32_t numRtv = p->NumRenderTargets > 8u ? 8u : p->NumRenderTargets;
    pso->numRenderTargets = numRtv;
    VkFormat rtvFormats[8] = {};
    VkPipelineColorBlendAttachmentState cbAtts[8] = {};
    for (uint32_t i = 0; i < numRtv; ++i) {
        const EpiVk12FormatInfo fi = EpiVk12GetFormatInfo((uint32_t)p->RTVFormats[i]);
        rtvFormats[i] = static_cast<VkFormat>(fi.vkFmt);

        auto& a = cbAtts[i];
        if (blend) {
            const auto& rt = blend->desc.IndependentBlendEnable
                                 ? blend->desc.RenderTarget[i]
                                 : blend->desc.RenderTarget[0];
            a.blendEnable = rt.BlendEnable ? VK_TRUE : VK_FALSE;
            a.srcColorBlendFactor = ConvertBlendFactor(rt.SrcBlend);
            a.dstColorBlendFactor = ConvertBlendFactor(rt.DestBlend);
            a.colorBlendOp = ConvertBlendOp(rt.BlendOp);
            a.srcAlphaBlendFactor = ConvertBlendFactor(rt.SrcBlendAlpha);
            a.dstAlphaBlendFactor = ConvertBlendFactor(rt.DestBlendAlpha);
            a.alphaBlendOp = ConvertBlendOp(rt.BlendOpAlpha);
            a.colorWriteMask = rt.RenderTargetWriteMask & 0xFu;
        } else {
            a.blendEnable = VK_FALSE;
            a.colorWriteMask = 0xFu;
        }
    }

    VkPipelineColorBlendStateCreateInfo cbCi = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    if (blend && blend->desc.RenderTarget[0].LogicOpEnable && d->feats.logicOp) {
        cbCi.logicOpEnable = VK_TRUE;
        cbCi.logicOp = ConvertLogicOp(blend->desc.RenderTarget[0].LogicOp);
    }
    cbCi.attachmentCount = numRtv;
    cbCi.pAttachments = numRtv ? cbAtts : nullptr;

    const EpiVk12FormatInfo dsvFi = EpiVk12GetFormatInfo((uint32_t)p->DSVFormat);
    VkPipelineRenderingCreateInfo rendCi = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    rendCi.colorAttachmentCount = numRtv;
    rendCi.pColorAttachmentFormats = numRtv ? rtvFormats : nullptr;
    rendCi.depthAttachmentFormat = dsvFi.isDepth ? static_cast<VkFormat>(dsvFi.vkFmt) : VK_FORMAT_UNDEFINED;
    rendCi.stencilAttachmentFormat = dsvFi.isStencil ? static_cast<VkFormat>(dsvFi.vkFmt) : VK_FORMAT_UNDEFINED;

    static const VkDynamicState c_DynStates[] = {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR,
        VK_DYNAMIC_STATE_BLEND_CONSTANTS,
        VK_DYNAMIC_STATE_STENCIL_REFERENCE,
        VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
        VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
        VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE,
    };
    VkPipelineDynamicStateCreateInfo dynCi = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dynCi.dynamicStateCount = (uint32_t)(sizeof(c_DynStates) / sizeof(c_DynStates[0]));
    dynCi.pDynamicStates = c_DynStates;

    VkGraphicsPipelineCreateInfo gpCi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    gpCi.pNext = &rendCi;
    gpCi.stageCount = stageCount;
    gpCi.pStages = stages;
    gpCi.pVertexInputState = &viCi;
    gpCi.pInputAssemblyState = &iaCi;
    gpCi.pViewportState = &vpCi;
    gpCi.pRasterizationState = &rsCi;
    gpCi.pMultisampleState = &msCi;
    gpCi.pDepthStencilState = &dsCi;
    gpCi.pColorBlendState = &cbCi;
    gpCi.pDynamicState = &dynCi;
    gpCi.layout = pso->layout;
    gpCi.renderPass = VK_NULL_HANDLE;
    gpCi.subpass = 0;

    const VkResult vr = d->vk.CreateGraphicsPipelines(d->dev, d->pipeCache.cache, 1, &gpCi, nullptr, &pso->pipeline);
    d->vk.DestroyShaderModule(d->dev, vsMod, nullptr);
    if (psMod) d->vk.DestroyShaderModule(d->dev, psMod, nullptr);
    if (vr != VK_SUCCESS) {
        EpiVk12Log("CreatePipelineState(GFX): vkCreateGraphicsPipelines(rtvs=%u dsv=%u stages=%u vs=%s(%zuB) ps=%s(%zuB) topo=%u samp=%u vbs=%zu attribs=%zu) -> %d",
                   numRtv, (UINT)p->DSVFormat, stageCount, vsEntry.c_str(), vs->bytecode.size(),
                   psMod ? psEntry.c_str() : "none", ps ? ps->bytecode.size() : 0u,
                   (UINT)p->PrimitiveTopologyType, (UINT)p->SampleDesc.Count, vBindings.size(), vAttribs.size(), (int)vr);
        if (pso->ownsLayout && pso->layout) d->vk.DestroyPipelineLayout(d->dev, pso->layout, nullptr);
        pso->~EpiVk12PipelineState();
        return E_FAIL;
    }

    d->pipeCache.NoteCompiled();
    InterlockedIncrement(&d->cntPsos);
    EpiVk12LogVerbose("CreatePipelineState(GFX) S_OK vs=%s ps=%s rtvs=%u vbs=%u",
                      vsEntry.c_str(), psMod ? psEntry.c_str() : "(none)", numRtv, pso->numVertexBindings);
    return S_OK;
}

static void APIENTRY Vk12DestroyPipelineState(D3D12DDI_HDEVICE hDev, D3D12DDI_HPIPELINESTATE hPso)
{
    EpiVk12Device* d = Dev(hDev);
    auto* pso = static_cast<EpiVk12PipelineState*>(hPso.pDrvPrivate);
    if (!pso) return;
    if (d) {
        if (pso->pipeline) d->vk.DestroyPipeline(d->dev, pso->pipeline, nullptr);
        if (pso->ownsLayout && pso->layout) d->vk.DestroyPipelineLayout(d->dev, pso->layout, nullptr);
    }
    pso->~EpiVk12PipelineState();
}
