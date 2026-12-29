// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD - shaders, state objects, pipelines, descriptors, draws and dispatches.
// Part of epiumd_vk_dev.cpp.

static const uint32_t EPI_VK_DESC_SETS = 1024u;     // per pool
static const uint32_t EPI_VK_DESC_POOLS = 8u;

static EpiVkShader* StageShader(const EpiVkDevice* d, EpiVkStage s) { return d->stage[(uint32_t)s].sh; }

// ---- Pipeline lifetime ----

static void DiscardPipeline(EpiVkDevice* d, EpiVkPipeEntry& e)
{
    Discard(d, VK_OBJECT_TYPE_PIPELINE, e.pipeline);
    Discard(d, VK_OBJECT_TYPE_PIPELINE_LAYOUT, e.layout);
    Discard(d, VK_OBJECT_TYPE_DESCRIPTOR_SET_LAYOUT, e.dsl);
}

// Removes the pipelines that were made from a state object or shader. Its address may be used for another one later.
static void DropPipelines(EpiVkDevice* d, const void* object)
{
    for (auto it = d->pipeCache.begin(); it != d->pipeCache.end();) {
        const EpiVkPipeKey& k = it->first;
        if (k.il != object && k.blend != object && k.dss != object && k.rast != object &&
            std::find(std::begin(k.shader), std::end(k.shader), object) == std::end(k.shader)) {
            ++it;
            continue;
        }
        if (d->pipe == &it->second) { d->pipe = nullptr; d->dirty |= EpiVkDirtyPipeline; }
        if (d->boundPipe == &it->second) d->boundPipe = nullptr;
        DiscardPipeline(d, it->second);
        it = d->pipeCache.erase(it);
    }
}

// ---- Shaders ----

static SIZE_T APIENTRY VkCalcPrivateShaderSize(D3D10DDI_HDEVICE, const UINT*, const D3D11_1DDIARG_STAGE_IO_SIGNATURES*) { return sizeof(EpiVkShader); }
static SIZE_T APIENTRY VkCalcPrivateGsSoSize(D3D10DDI_HDEVICE, const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT*,
                                             const D3D11_1DDIARG_STAGE_IO_SIGNATURES*) { return sizeof(EpiVkShader); }
static SIZE_T APIENTRY VkCalcPrivateTessShaderSize(D3D10DDI_HDEVICE, const UINT*, const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES*) { return sizeof(EpiVkShader); }

static const char* StageName(EpiVkStage s)
{
    static const char* const c_Names[EPI_VK_STAGES] = { "VS", "PS", "GS", "HS", "DS", "CS" };
    return c_Names[(uint32_t)s];
}

// The code of a shader for one kind of pipeline, or nullptr when it cannot be compiled
static EpiVkVariant* GetVariant(EpiVkDevice* d, EpiVkShader* sh, const EpiVkVariantKey& key, const EpiVkShader* hull, const EpiVkShader* so)
{
    for (auto& v : sh->variants) {
        if (v->key == key) return v->module ? v.get() : nullptr;
    }
    sh->variants.push_back(std::make_unique<EpiVkVariant>());
    EpiVkVariant* v = sh->variants.back().get();
    v->key = key;
    EpiVkShaderVariant sv;
    sv.dualSource = key.dualSource;
    sv.a8Mask = key.a8Mask;
    sv.hull = hull ? &hull->src : nullptr;
    sv.so = so ? &so->src : nullptr;
    char err[192] = {};
    if (!EpiVkCompileShader(sh->src, sv, d->shaderCaps, &v->code, err, sizeof(err))) {
        EpiVkLog("%s #%u does not compile (dual=%d a8=0x%X hull=%u so=%u): %s", StageName(sh->src.stage), sh->id, (int)key.dualSource,
                 key.a8Mask, key.hullId, key.soId, err);
        return nullptr;
    }
    VkShaderModuleCreateInfo ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    ci.codeSize = v->code.spirv.size() * sizeof(uint32_t);
    ci.pCode = v->code.spirv.data();
    const VkResult vr = d->vk.CreateShaderModule(d->dev, &ci, nullptr, &v->module);
    std::vector<uint32_t>().swap(v->code.spirv);
    if (vr == VK_SUCCESS) return v;
    EpiVkLog("vkCreateShaderModule (%s) -> %d", StageName(sh->src.stage), (int)vr);
    v->module = VK_NULL_HANDLE;
    return nullptr;
}

static EpiVkShader* InitShader(EpiVkDevice* d, D3D10DDI_HSHADER h, EpiVkStage stage, const UINT* code)
{
    EpiVkShader* sh = new (h.pDrvPrivate) EpiVkShader();
    sh->id = ++d->shaderIds;
    sh->src.stage = stage;
    if (code && code[1] >= 2u && code[1] <= 1048576u) sh->src.code.assign(code, code + code[1]);
    return sh;
}

// Compiles what most pipelines need, so that broken shaders fail here and not in a draw.
static void FinishShader(EpiVkDevice* d, EpiVkShader* sh)
{
    if (!sh->src.code.empty() && GetVariant(d, sh, {}, nullptr, nullptr)) return;
    if (sh->src.code.empty()) EpiVkLog("%s without code", StageName(sh->src.stage));
    SetError(d, E_OUTOFMEMORY);
}

template <typename Entry, typename Vec> static void AssignSignature(Vec& to, const Entry* p, UINT n)
{
    if (p && n) to.assign(p, p + n);
}

static void CreateShader(EpiVkDevice* d, EpiVkStage stage, const UINT* code, D3D10DDI_HSHADER h, const D3D11_1DDIARG_STAGE_IO_SIGNATURES* sig)
{
    EpiVkShader* sh = InitShader(d, h, stage, code);
    if (sig) {
        AssignSignature(sh->src.in, sig->pInputSignature, sig->NumInputSignatureEntries);
        AssignSignature(sh->src.out, sig->pOutputSignature, sig->NumOutputSignatureEntries);
    }
    FinishShader(d, sh);
}

static void CreateTessShader(EpiVkDevice* d, EpiVkStage stage, const UINT* code, D3D10DDI_HSHADER h,
                             const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES* sig)
{
    EpiVkShader* sh = InitShader(d, h, stage, code);
    if (sig) {
        AssignSignature(sh->src.in, sig->pInputSignature, sig->NumInputSignatureEntries);
        AssignSignature(sh->src.out, sig->pOutputSignature, sig->NumOutputSignatureEntries);
        AssignSignature(sh->src.patch, sig->pPatchConstantSignature, sig->NumPatchConstantSignatureEntries);
    }
    // A domain shader needs to know the hull shader, so it is compiled for the first draw.
    if (stage == EpiVkStage::Hs || sh->src.code.empty()) FinishShader(d, sh);
}

static void APIENTRY VkCreateVs(D3D10DDI_HDEVICE hDev, const UINT* pCode, D3D10DDI_HSHADER hSh, D3D10DDI_HRTSHADER,
                                const D3D11_1DDIARG_STAGE_IO_SIGNATURES* pSig) { CreateShader(Dev(hDev), EpiVkStage::Vs, pCode, hSh, pSig); }
static void APIENTRY VkCreatePs(D3D10DDI_HDEVICE hDev, const UINT* pCode, D3D10DDI_HSHADER hSh, D3D10DDI_HRTSHADER,
                                const D3D11_1DDIARG_STAGE_IO_SIGNATURES* pSig) { CreateShader(Dev(hDev), EpiVkStage::Ps, pCode, hSh, pSig); }
static void APIENTRY VkCreateGs(D3D10DDI_HDEVICE hDev, const UINT* pCode, D3D10DDI_HSHADER hSh, D3D10DDI_HRTSHADER,
                                const D3D11_1DDIARG_STAGE_IO_SIGNATURES* pSig) { CreateShader(Dev(hDev), EpiVkStage::Gs, pCode, hSh, pSig); }
static void APIENTRY VkCreateCs(D3D10DDI_HDEVICE hDev, const UINT* pCode, D3D10DDI_HSHADER hSh, D3D10DDI_HRTSHADER) { CreateShader(Dev(hDev), EpiVkStage::Cs, pCode, hSh, nullptr); }
static void APIENTRY VkCreateHs(D3D10DDI_HDEVICE hDev, const UINT* pCode, D3D10DDI_HSHADER hSh, D3D10DDI_HRTSHADER,
                                const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES* pSig) { CreateTessShader(Dev(hDev), EpiVkStage::Hs, pCode, hSh, pSig); }
static void APIENTRY VkCreateDs(D3D10DDI_HDEVICE hDev, const UINT* pCode, D3D10DDI_HSHADER hSh, D3D10DDI_HRTSHADER,
                                const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES* pSig) { CreateTessShader(Dev(hDev), EpiVkStage::Ds, pCode, hSh, pSig); }

static void APIENTRY VkCreateGsSo(D3D10DDI_HDEVICE hDev, const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT* c,
                                  D3D10DDI_HSHADER hSh, D3D10DDI_HRTSHADER, const D3D11_1DDIARG_STAGE_IO_SIGNATURES* pSig)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkShader* sh = InitShader(d, hSh, EpiVkStage::Gs, c->pShaderCode);
    if (pSig) {
        AssignSignature(sh->src.in, pSig->pInputSignature, pSig->NumInputSignatureEntries);
        AssignSignature(sh->src.out, pSig->pOutputSignature, pSig->NumOutputSignatureEntries);
    }
    sh->src.hasSo = true;
    for (UINT i = 0; i < c->NumEntries; ++i) {
        const auto& e = c->pOutputStreamDecl[i];
        sh->src.so.push_back({ e.Stream, e.OutputSlot, e.RegisterIndex, e.RegisterMask });
    }
    for (UINT i = 0; i < std::min(c->NumStrides, 4u); ++i) sh->src.soStride[i] = c->BufferStridesInBytes[i];
    sh->src.rasterStream = c->RasterizedStream > 3u ? -1 : (int32_t)c->RasterizedStream;
    // The code may also be that of the vertex or domain shader in front, or missing: stream output without a geometry shader.
    sh->soOnly = sh->src.code.empty() || (sh->src.code[0] >> 16) != 2u;
    if (!d->hasXfb) {
        EpiVkLog("stream output is not available");
        SetError(d, E_OUTOFMEMORY);
    } else if (!sh->soOnly) {
        FinishShader(d, sh);
    }
}

static void APIENTRY VkDestroyShader(D3D10DDI_HDEVICE hDev, D3D10DDI_HSHADER hSh)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkShader* sh = static_cast<EpiVkShader*>(hSh.pDrvPrivate);
    if (!sh) return;
    for (EpiVkStageBind& s : d->stage) {
        if (s.sh == sh) { s.sh = nullptr; d->dirty |= EpiVkDirtyPipeline | EpiVkDirtyCompute; }
    }
    DropPipelines(d, sh);
    auto cs = d->computeCache.find(sh);
    if (cs != d->computeCache.end()) {
        if (d->boundCompute == &cs->second) d->boundCompute = nullptr;
        DiscardPipeline(d, cs->second);
        d->computeCache.erase(cs);
    }
    for (auto& v : sh->variants) Discard(d, VK_OBJECT_TYPE_SHADER_MODULE, v->module);
    sh->~EpiVkShader();
}

// ---- State objects ----

static SIZE_T APIENTRY VkCalcPrivateIlSize(D3D10DDI_HDEVICE, const D3D10DDIARG_CREATEELEMENTLAYOUT*) { return sizeof(EpiVkInputLayout); }
static void APIENTRY VkCreateIl(D3D10DDI_HDEVICE, const D3D10DDIARG_CREATEELEMENTLAYOUT* c, D3D10DDI_HELEMENTLAYOUT h, D3D10DDI_HRTELEMENTLAYOUT)
{
    EpiVkInputLayout* il = new (h.pDrvPrivate) EpiVkInputLayout();
    for (UINT i = 0; i < c->NumElements; ++i) {
        const D3D10DDIARG_INPUT_ELEMENT_DESC& e = c->pVertexElements[i];
        if (e.InputSlot >= 32u || e.InputRegister >= 32u) continue;
        il->elems.push_back(e);
        il->slotMask |= 1u << e.InputSlot;
    }
}

static SIZE_T APIENTRY VkCalcPrivateBlendSize(D3D10DDI_HDEVICE, const D3D11_1_DDI_BLEND_DESC*) { return sizeof(EpiVkBlendState); }
static void APIENTRY VkCreateBlend(D3D10DDI_HDEVICE, const D3D11_1_DDI_BLEND_DESC* c, D3D10DDI_HBLENDSTATE h, D3D10DDI_HRTBLENDSTATE)
{
    EpiVkBlendState* bs = new (h.pDrvPrivate) EpiVkBlendState();
    bs->desc = *c;
    const auto& rt = c->RenderTarget[0];
    bs->usesDualSource = rt.BlendEnable && (EpiVkBlendUsesSrc1(rt.SrcBlend) || EpiVkBlendUsesSrc1(rt.DestBlend) ||
                                            EpiVkBlendUsesSrc1(rt.SrcBlendAlpha) || EpiVkBlendUsesSrc1(rt.DestBlendAlpha));
}

static SIZE_T APIENTRY VkCalcPrivateDssSize(D3D10DDI_HDEVICE, const D3D10_DDI_DEPTH_STENCIL_DESC*) { return sizeof(EpiVkDepthStencilState); }
static void APIENTRY VkCreateDss(D3D10DDI_HDEVICE, const D3D10_DDI_DEPTH_STENCIL_DESC* c, D3D10DDI_HDEPTHSTENCILSTATE h, D3D10DDI_HRTDEPTHSTENCILSTATE)
{
    (new (h.pDrvPrivate) EpiVkDepthStencilState())->desc = *c;
}

static SIZE_T APIENTRY VkCalcPrivateRastSize(D3D10DDI_HDEVICE, const D3DWDDM2_0DDI_RASTERIZER_DESC*) { return sizeof(EpiVkRasterizerState); }
static void APIENTRY VkCreateRast(D3D10DDI_HDEVICE, const D3DWDDM2_0DDI_RASTERIZER_DESC* c, D3D10DDI_HRASTERIZERSTATE h, D3D10DDI_HRTRASTERIZERSTATE)
{
    (new (h.pDrvPrivate) EpiVkRasterizerState())->desc = *c;
}

template <typename T> static void DestroyState(EpiVkDevice* d, T*& bound, void* object)
{
    T* s = static_cast<T*>(object);
    if (!s) return;
    if (bound == s) { bound = nullptr; d->dirty |= EpiVkDirtyPipeline; }
    DropPipelines(d, s);
    s->~T();
}
static void APIENTRY VkDestroyIl(D3D10DDI_HDEVICE hDev, D3D10DDI_HELEMENTLAYOUT h)       { DestroyState(Dev(hDev), Dev(hDev)->il, h.pDrvPrivate); }
static void APIENTRY VkDestroyBlend(D3D10DDI_HDEVICE hDev, D3D10DDI_HBLENDSTATE h)       { DestroyState(Dev(hDev), Dev(hDev)->blend, h.pDrvPrivate); }
static void APIENTRY VkDestroyDss(D3D10DDI_HDEVICE hDev, D3D10DDI_HDEPTHSTENCILSTATE h)  { DestroyState(Dev(hDev), Dev(hDev)->dss, h.pDrvPrivate); }
static void APIENTRY VkDestroyRast(D3D10DDI_HDEVICE hDev, D3D10DDI_HRASTERIZERSTATE h)   { DestroyState(Dev(hDev), Dev(hDev)->rast, h.pDrvPrivate); }

static SIZE_T APIENTRY VkCalcPrivateSamplerSize(D3D10DDI_HDEVICE, const D3D10_DDI_SAMPLER_DESC*) { return sizeof(EpiVkSampler); }
static void APIENTRY VkCreateSampler(D3D10DDI_HDEVICE hDev, const D3D10_DDI_SAMPLER_DESC* c, D3D10DDI_HSAMPLER h, D3D10DDI_HRTSAMPLER)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkSampler* s = new (h.pDrvPrivate) EpiVkSampler();
    const UINT flt = (UINT)c->Filter;
    const bool aniso = (flt & 0x40u) != 0;
    const UINT reduction = (flt >> D3DWDDM1_3DDI_FILTER_REDUCTION_TYPE_SHIFT) & D3DWDDM1_3DDI_FILTER_REDUCTION_TYPE_MASK;
    VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sci.minFilter = (aniso || (flt & 0x10u)) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sci.magFilter = (aniso || (flt & 0x04u)) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sci.mipmapMode = (aniso || (flt & 0x01u)) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = EpiVkAddressMode(c->AddressU);
    sci.addressModeV = EpiVkAddressMode(c->AddressV);
    sci.addressModeW = EpiVkAddressMode(c->AddressW);
    sci.mipLodBias = std::max(-d->limits.maxSamplerLodBias, std::min(d->limits.maxSamplerLodBias, c->MipLODBias));
    sci.anisotropyEnable = (aniso && d->feats.samplerAnisotropy && c->MaxAnisotropy > 1u) ? VK_TRUE : VK_FALSE;
    sci.maxAnisotropy = (float)std::max(1u, std::min(c->MaxAnisotropy, 16u));
    sci.compareEnable = (reduction == D3DWDDM1_3DDI_FILTER_REDUCTION_TYPE_COMPARISON) ? VK_TRUE : VK_FALSE;
    sci.compareOp = EpiVkCompareOp(c->ComparisonFunc);
    sci.minLod = c->MinLOD;
    sci.maxLod = std::max(c->MinLOD, c->MaxLOD);

    VkSamplerReductionModeCreateInfo redInfo = { VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO };
    const bool useReduction = d->hasSamplerFilterMinmax &&
        (reduction == D3DWDDM1_3DDI_FILTER_REDUCTION_TYPE_MINIMUM || reduction == D3DWDDM1_3DDI_FILTER_REDUCTION_TYPE_MAXIMUM);
    if (useReduction) {
        redInfo.reductionMode = (reduction == D3DWDDM1_3DDI_FILTER_REDUCTION_TYPE_MINIMUM)
            ? VK_SAMPLER_REDUCTION_MODE_MIN : VK_SAMPLER_REDUCTION_MODE_MAX;
        sci.pNext = &redInfo;
    }

    const float* bc = c->BorderColor;
    const bool black = bc[0] == 0.0f && bc[1] == 0.0f && bc[2] == 0.0f, white = bc[0] == 1.0f && bc[1] == 1.0f && bc[2] == 1.0f;
    sci.borderColor = (white || (!black && bc[0] > 0.5f)) ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE
                    : bc[3] > 0.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    const bool border = c->AddressU == D3D10_DDI_TEXTURE_ADDRESS_BORDER || c->AddressV == D3D10_DDI_TEXTURE_ADDRESS_BORDER ||
                        c->AddressW == D3D10_DDI_TEXTURE_ADDRESS_BORDER;
    const bool standard = (black && (bc[3] == 0.0f || bc[3] == 1.0f)) || (white && bc[3] == 1.0f);
    VkSamplerCustomBorderColorCreateInfoEXT custom = { VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT };
    if (border && !standard && d->hasCustomBorder) {
        memcpy(custom.customBorderColor.float32, bc, sizeof(custom.customBorderColor.float32));
        const VkBorderColor nearest = sci.borderColor;
        sci.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
        custom.pNext = useReduction ? &redInfo : nullptr;
        sci.pNext = &custom;
        if (d->vk.CreateSampler(d->dev, &sci, nullptr, &s->sampler) == VK_SUCCESS) return;
        s->sampler = VK_NULL_HANDLE;   // there is a limited number of custom colours
        sci.pNext = useReduction ? &redInfo : nullptr;
        sci.borderColor = nearest;
    }
    const VkResult vr = d->vk.CreateSampler(d->dev, &sci, nullptr, &s->sampler);
    if (vr != VK_SUCCESS) {
        EpiVkLog("vkCreateSampler -> %d", (int)vr);
        s->sampler = VK_NULL_HANDLE;
        SetError(d, E_OUTOFMEMORY);
    }
}

static void APIENTRY VkDestroySampler(D3D10DDI_HDEVICE hDev, D3D10DDI_HSAMPLER h)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkSampler* s = static_cast<EpiVkSampler*>(h.pDrvPrivate);
    if (!s) return;
    for (EpiVkStageBind& b : d->stage) std::replace(std::begin(b.smp), std::end(b.smp), s, (EpiVkSampler*)nullptr);
    Discard(d, VK_OBJECT_TYPE_SAMPLER, s->sampler);
    s->~EpiVkSampler();
}

// ---- State setters ----

template <typename T> static void Set(EpiVkDevice* d, T& slot, T value, uint32_t dirty)
{
    if (slot == value) return;
    slot = value;
    d->dirty |= dirty;
}

template <EpiVkStage S> static constexpr uint32_t BindDirty() { return S == EpiVkStage::Cs ? EpiVkDirtyCompute : EpiVkDirtyBindings; }

template <EpiVkStage S> static void APIENTRY VkSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s)
{
    EpiVkDevice* d = Dev(h);
    Set(d, d->stage[(uint32_t)S].sh, static_cast<EpiVkShader*>(s.pDrvPrivate),
        S == EpiVkStage::Cs ? (uint32_t)EpiVkDirtyCompute : (uint32_t)EpiVkDirtyPipeline);
}
template <EpiVkStage S> static void APIENTRY VkSetShaderIfaces(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER s, UINT, const UINT*, const D3D11DDIARG_POINTERDATA*)
{
    VkSetShader<S>(h, s);
}

template <EpiVkStage S> static void APIENTRY VkSetConstantBuffers(D3D10DDI_HDEVICE h, UINT start, UINT num, const D3D10DDI_HRESOURCE* pBufs,
                                                                  const UINT* pFirst, const UINT* pCount)
{
    EpiVkDevice* d = Dev(h);
    EpiVkStageBind& s = d->stage[(uint32_t)S];
    for (UINT i = 0; i < num && start + i < EPI_VK_CB_SLOTS; ++i) {
        Set(d, s.cb[start + i], pBufs ? Res(pBufs[i]) : nullptr, BindDirty<S>());
        Set(d, s.cbFirst[start + i], pFirst ? pFirst[i] : 0u, BindDirty<S>());
        Set(d, s.cbCount[start + i], pCount ? pCount[i] : 0u, BindDirty<S>());
    }
}

template <EpiVkStage S> static void APIENTRY VkSetShaderResources(D3D10DDI_HDEVICE h, UINT start, UINT num, const D3D10DDI_HSHADERRESOURCEVIEW* pViews)
{
    EpiVkDevice* d = Dev(h);
    for (UINT i = 0; i < num && start + i < EPI_VK_SRV_SLOTS; ++i)
        Set(d, d->stage[(uint32_t)S].srv[start + i], pViews ? static_cast<EpiVkView*>(pViews[i].pDrvPrivate) : nullptr, BindDirty<S>());
}

template <EpiVkStage S> static void APIENTRY VkSetSamplers(D3D10DDI_HDEVICE h, UINT start, UINT num, const D3D10DDI_HSAMPLER* pSmps)
{
    EpiVkDevice* d = Dev(h);
    for (UINT i = 0; i < num && start + i < EPI_VK_SMP_SLOTS; ++i)
        Set(d, d->stage[(uint32_t)S].smp[start + i], pSmps ? static_cast<EpiVkSampler*>(pSmps[i].pDrvPrivate) : nullptr, BindDirty<S>());
}

static void SetUavs(EpiVkDevice* d, EpiVkView** slots, UINT start, UINT num, const D3D11DDI_HUNORDEREDACCESSVIEW* pViews,
                    const UINT* pCounts, uint32_t dirty)
{
    for (UINT i = 0; i < num && start + i < EPI_VK_UAV_SLOTS; ++i) {
        EpiVkView* v = pViews ? static_cast<EpiVkView*>(pViews[i].pDrvPrivate) : nullptr;
        Set(d, slots[start + i], v, dirty);
        if (v && v->counter && pCounts && pCounts[i] != 0xFFFFFFFFu) SetCounter(d, v->counter, pCounts[i]);
    }
}

static void APIENTRY VkCsSetUavs(D3D10DDI_HDEVICE h, UINT start, UINT num, const D3D11DDI_HUNORDEREDACCESSVIEW* pViews, const UINT* pCounts)
{
    SetUavs(Dev(h), Dev(h)->csUav, start, num, pViews, pCounts, EpiVkDirtyCompute);
}

static void APIENTRY VkIaSetInputLayout(D3D10DDI_HDEVICE h, D3D10DDI_HELEMENTLAYOUT l)
{
    EpiVkDevice* d = Dev(h);
    Set(d, d->il, static_cast<EpiVkInputLayout*>(l.pDrvPrivate), EpiVkDirtyPipeline | EpiVkDirtyVertex);
}
static void APIENTRY VkIaSetTopology(D3D10DDI_HDEVICE h, D3D10_DDI_PRIMITIVE_TOPOLOGY t) { Set(Dev(h), Dev(h)->topology, t, EpiVkDirtyPipeline); }

static void APIENTRY VkIaSetVertexBuffers(D3D10DDI_HDEVICE h, UINT start, UINT num, const D3D10DDI_HRESOURCE* pBufs,
                                          const UINT* pStrides, const UINT* pOffsets)
{
    EpiVkDevice* d = Dev(h);
    for (UINT i = 0; i < num && start + i < 32u; ++i) {
        Set(d, d->vb[start + i], pBufs ? Res(pBufs[i]) : nullptr, EpiVkDirtyVertex);
        Set(d, d->vbStride[start + i], pStrides ? pStrides[i] : 0u, EpiVkDirtyPipeline | EpiVkDirtyVertex);
        Set(d, d->vbOffset[start + i], pOffsets ? pOffsets[i] : 0u, EpiVkDirtyVertex);
    }
}

static void APIENTRY VkIaSetIndexBuffer(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE hBuf, DXGI_FORMAT fmt, UINT off)
{
    EpiVkDevice* d = Dev(h);
    Set(d, d->ib, Res(hBuf), EpiVkDirtyVertex);
    Set(d, d->ibFormat, fmt, EpiVkDirtyVertex);
    Set(d, d->ibOffset, off, EpiVkDirtyVertex);
}

static void APIENTRY VkSetBlendState(D3D10DDI_HDEVICE h, D3D10DDI_HBLENDSTATE s, const FLOAT factor[4], UINT mask)
{
    EpiVkDevice* d = Dev(h);
    Set(d, d->blend, static_cast<EpiVkBlendState*>(s.pDrvPrivate), EpiVkDirtyPipeline);
    Set(d, d->sampleMask, mask, EpiVkDirtyPipeline);
    for (UINT i = 0; factor && i < 4u; ++i) Set(d, d->blendFactor[i], factor[i], EpiVkDirtyDynamic);
}

static void APIENTRY VkSetDepthStencilState(D3D10DDI_HDEVICE h, D3D10DDI_HDEPTHSTENCILSTATE s, UINT ref)
{
    EpiVkDevice* d = Dev(h);
    Set(d, d->dss, static_cast<EpiVkDepthStencilState*>(s.pDrvPrivate), EpiVkDirtyPipeline);
    Set(d, d->stencilRef, ref, EpiVkDirtyDynamic);
}

static void APIENTRY VkSetRasterizerState(D3D10DDI_HDEVICE h, D3D10DDI_HRASTERIZERSTATE s)
{
    EpiVkDevice* d = Dev(h);
    Set(d, d->rast, static_cast<EpiVkRasterizerState*>(s.pDrvPrivate), EpiVkDirtyPipeline | EpiVkDirtyDynamic);
}

static void APIENTRY VkSetViewports(D3D10DDI_HDEVICE h, UINT num, UINT /*clear*/, const D3D10_DDI_VIEWPORT* pVps)
{
    EpiVkDevice* d = Dev(h);
    d->vpCount = pVps ? std::min(num, 16u) : 0u;
    if (d->vpCount) memcpy(d->viewports, pVps, d->vpCount * sizeof(D3D10_DDI_VIEWPORT));
    d->dirty |= EpiVkDirtyDynamic;
}

static void APIENTRY VkSetScissorRects(D3D10DDI_HDEVICE h, UINT num, UINT /*clear*/, const D3D10_DDI_RECT* pRects)
{
    EpiVkDevice* d = Dev(h);
    d->scCount = pRects ? std::min(num, 16u) : 0u;
    if (d->scCount) memcpy(d->scissors, pRects, d->scCount * sizeof(D3D10_DDI_RECT));
    d->dirty |= EpiVkDirtyDynamic;
}

static void APIENTRY VkSetRenderTargets(D3D10DDI_HDEVICE h, const D3D10DDI_HRENDERTARGETVIEW* pRtvs, UINT numRtvs, UINT /*clearSlots*/,
                                        D3D10DDI_HDEPTHSTENCILVIEW hDsv, const D3D11DDI_HUNORDEREDACCESSVIEW* pUavs, const UINT* pCounts,
                                        UINT uavStart, UINT numUavs, UINT uavRangeStart, UINT uavRangeSize)
{
    EpiVkDevice* d = Dev(h);
    EpiVkView* rtv[8] = {};
    const UINT count = pRtvs ? std::min(numRtvs, 8u) : 0u;
    for (UINT i = 0; i < count; ++i) rtv[i] = static_cast<EpiVkView*>(pRtvs[i].pDrvPrivate);
    EpiVkView* dsv = static_cast<EpiVkView*>(hDsv.pDrvPrivate);
    if (count != d->rtvCount || dsv != d->dsv || memcmp(rtv, d->rtv, sizeof(rtv)) != 0) {
        EndRendering(d);
        memcpy(d->rtv, rtv, sizeof(rtv));
        d->rtvCount = count;
        d->dsv = dsv;
        d->dirty |= EpiVkDirtyPipeline;
    }
    // [uavRangeStart, uavRangeStart + uavRangeSize) is the full window of updated UAV slots (including NULLs);
    // slots outside that window (e.g. D3D11_KEEP_UNORDERED_ACCESS_VIEWS where uavRangeSize == 0) stay bound.
    for (UINT i = 0; i < count; ++i) Set(d, d->omUav[i], (EpiVkView*)nullptr, EpiVkDirtyBindings);
    const UINT setStart = std::min(uavStart, EPI_VK_UAV_SLOTS);
    const UINT setEnd = setStart + std::min(numUavs, EPI_VK_UAV_SLOTS - setStart);
    const UINT rngStart = std::min(uavRangeStart, EPI_VK_UAV_SLOTS);
    const UINT rngEnd = rngStart + std::min(uavRangeSize, EPI_VK_UAV_SLOTS - rngStart);
    for (UINT i = rngStart; i < rngEnd; ++i) {
        if (i < setStart || i >= setEnd) Set(d, d->omUav[i], (EpiVkView*)nullptr, EpiVkDirtyBindings);
    }
    SetUavs(d, d->omUav, setStart, setEnd - setStart, pUavs, pCounts, EpiVkDirtyBindings);
}

static void APIENTRY VkSoSetTargets(D3D10DDI_HDEVICE h, UINT num, UINT /*clear*/, const D3D10DDI_HRESOURCE* pBufs, const UINT* pOffsets)
{
    EpiVkDevice* d = Dev(h);
    for (UINT i = 0; i < 4u; ++i) {
        EpiVkResource* r = (i < num && pBufs) ? Res(pBufs[i]) : nullptr;
        d->so[i] = r;
        if (!r) continue;
        const bool fresh = r->soCounter == 0;
        if (fresh) r->soCounter = AllocCounter(d);
        const UINT off = pOffsets ? pOffsets[i] : 0xFFFFFFFFu;   // -1: append to what is there
        if (r->soCounter && (fresh || off != 0xFFFFFFFFu)) SetCounter(d, r->soCounter, off == 0xFFFFFFFFu ? 0u : off);
    }
}

// ---- Pipelines ----

static VkShaderStageFlagBits StageBit(EpiVkStage s)
{
    static const VkShaderStageFlagBits c_Bits[EPI_VK_STAGES] = {
        VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_GEOMETRY_BIT,
        VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, VK_SHADER_STAGE_COMPUTE_BIT };
    return c_Bits[(uint32_t)s];
}

static VkDescriptorType DescriptorType(EpiVkBindingKind k)
{
    switch (k) {
    case EpiVkBindingKind::Cbv:              return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    case EpiVkBindingKind::SrvImage:         return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    case EpiVkBindingKind::SrvTexelBuffer:   return VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
    case EpiVkBindingKind::Sampler:          return VK_DESCRIPTOR_TYPE_SAMPLER;
    case EpiVkBindingKind::UavImage:         return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    case EpiVkBindingKind::UavTexelBuffer:   return VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
    default:                                 return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    }
}

static bool IsUav(EpiVkBindingKind k)
{
    return k == EpiVkBindingKind::UavImage || k == EpiVkBindingKind::UavTexelBuffer || k == EpiVkBindingKind::UavStorageBuffer ||
           k == EpiVkBindingKind::UavCounter;
}

// Descriptor set layout and pipeline layout for the given shaders
static bool CreateLayout(EpiVkDevice* d, EpiVkPipeEntry& e, EpiVkVariant* const* code, uint32_t count)
{
    std::vector<VkDescriptorSetLayoutBinding> binds;
    for (uint32_t i = 0; i < count; ++i) {
        for (const EpiVkShaderBinding& b : code[i]->code.bindings) {
            e.writesUav |= IsUav(b.kind);
            // Several stages can use the same UAV.
            auto same = std::find_if(binds.begin(), binds.end(), [&](const VkDescriptorSetLayoutBinding& x) { return x.binding == b.binding; });
            if (same != binds.end()) { same->stageFlags |= StageBit(b.stage); continue; }
            binds.push_back({ b.binding, DescriptorType(b.kind), 1, (VkShaderStageFlags)StageBit(b.stage), nullptr });
            e.bindings.push_back(b);
        }
    }
    VkDescriptorSetLayoutCreateInfo si = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    si.bindingCount = (uint32_t)binds.size();
    si.pBindings = binds.data();
    if (d->vk.CreateDescriptorSetLayout(d->dev, &si, nullptr, &e.dsl) != VK_SUCCESS) { e.dsl = VK_NULL_HANDLE; return false; }
    VkPipelineLayoutCreateInfo li = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    li.setLayoutCount = 1;
    li.pSetLayouts = &e.dsl;
    if (d->vk.CreatePipelineLayout(d->dev, &li, nullptr, &e.layout) != VK_SUCCESS) { e.layout = VK_NULL_HANDLE; return false; }
    return true;
}

struct EpiVkVertexState {
    std::vector<VkVertexInputBindingDescription> bindings;
    std::vector<VkVertexInputAttributeDescription> attributes;
    std::vector<VkVertexInputBindingDivisorDescriptionEXT> divisors;
};

static void FillVertexState(const EpiVkDevice* d, const EpiVkPipeKey& key, EpiVkVertexState& s)
{
    if (!d->il) return;
    uint32_t slots = 0, registers = 0;
    for (const D3D10DDIARG_INPUT_ELEMENT_DESC& e : d->il->elems) {
        if (!(slots & (1u << e.InputSlot))) {
            slots |= 1u << e.InputSlot;
            const bool instance = e.InputSlotClass == D3D10_DDI_INPUT_PER_INSTANCE_DATA;
            s.bindings.push_back({ e.InputSlot, key.fallbackStride[e.InputSlot], instance ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX });
            if (instance && e.InstanceDataStepRate != 1u && d->hasDivisor) s.divisors.push_back({ e.InputSlot, e.InstanceDataStepRate });
        }
        const VkFormat f = EpiVkGetFormatInfo(e.Format).vkFmt;
        if ((registers & (1u << e.InputRegister)) || f == VK_FORMAT_UNDEFINED) continue;
        registers |= 1u << e.InputRegister;
        s.attributes.push_back({ e.InputRegister, e.InputSlot, f, e.AlignedByteOffset });
    }
}

static VkPipelineColorBlendAttachmentState BlendAttachment(const EpiVkDevice* d, const EpiVkPipeKey& key, UINT i)
{
    VkPipelineColorBlendAttachmentState a = {};
    if (key.rtvFmt[i] == VK_FORMAT_UNDEFINED) return a;
    const bool a8 = (key.a8Mask >> i) & 1u, x8 = (key.x8Mask >> i) & 1u;
    if (!d->blend) {
        a.colorWriteMask = 0xFu;
        return a;
    }
    const auto& rt = d->blend->desc.RenderTarget[d->blend->desc.IndependentBlendEnable ? i : 0u];
    const auto factor = x8 ? EpiVkBlendFactorX8 : a8 ? EpiVkBlendFactorA8 : EpiVkBlendFactor;
    a.blendEnable = rt.BlendEnable && EpiVkNumericKind(key.rtvFmt[i]) == EpiVkNumeric::Float;
    a.srcColorBlendFactor = factor(a8 ? rt.SrcBlendAlpha : rt.SrcBlend);
    a.dstColorBlendFactor = factor(a8 ? rt.DestBlendAlpha : rt.DestBlend);
    a.colorBlendOp = EpiVkBlendOp(a8 ? rt.BlendOpAlpha : rt.BlendOp);
    a.srcAlphaBlendFactor = factor(rt.SrcBlendAlpha);
    a.dstAlphaBlendFactor = factor(rt.DestBlendAlpha);
    a.alphaBlendOp = EpiVkBlendOp(rt.BlendOpAlpha);
    a.colorWriteMask = a8 ? ((rt.RenderTargetWriteMask & 8u) ? VK_COLOR_COMPONENT_R_BIT : 0u) : (VkColorComponentFlags)(rt.RenderTargetWriteMask & 0xFu);
    return a;
}

static VkPipelineDepthStencilStateCreateInfo DepthStencil(const EpiVkDevice* d, const EpiVkPipeKey& key)
{
    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    ds.depthCompareOp = VK_COMPARE_OP_LESS;
    if (key.dsvFmt == VK_FORMAT_UNDEFINED) return ds;
    if (!d->dss) {
        ds.depthTestEnable = VK_TRUE;
        ds.depthWriteEnable = !(key.readOnlyDs & 1u);
        return ds;
    }
    const D3D10_DDI_DEPTH_STENCIL_DESC& s = d->dss->desc;
    ds.depthTestEnable = s.DepthEnable ? VK_TRUE : VK_FALSE;
    ds.depthWriteEnable = s.DepthEnable && s.DepthWriteMask != D3D10_DDI_DEPTH_WRITE_MASK_ZERO && !(key.readOnlyDs & 1u);
    ds.depthCompareOp = EpiVkCompareOp(s.DepthFunc);
    ds.stencilTestEnable = s.StencilEnable ? VK_TRUE : VK_FALSE;
    const auto face = [&](const D3D10_DDI_DEPTH_STENCILOP_DESC& f) {
        VkStencilOpState o = {};
        o.failOp = EpiVkStencilOp(f.StencilFailOp);
        o.passOp = EpiVkStencilOp(f.StencilPassOp);
        o.depthFailOp = EpiVkStencilOp(f.StencilDepthFailOp);
        o.compareOp = EpiVkCompareOp(f.StencilFunc);
        o.compareMask = s.StencilReadMask;
        o.writeMask = (key.readOnlyDs & 2u) ? 0u : s.StencilWriteMask;
        return o;
    };
    ds.front = face(s.FrontFace);
    ds.back = face(s.BackFace);
    return ds;
}

static VkPipelineRasterizationStateCreateInfo Rasterization(const EpiVkDevice* d)
{
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_BACK_BIT;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rs.lineWidth = 1.0f;
    if (!d->rast) return rs;
    const D3DWDDM2_0DDI_RASTERIZER_DESC& r = d->rast->desc;
    if (r.FillMode == D3D10_DDI_FILL_WIREFRAME && d->feats.fillModeNonSolid) rs.polygonMode = VK_POLYGON_MODE_LINE;
    rs.cullMode = r.CullMode == D3D10_DDI_CULL_NONE ? VK_CULL_MODE_NONE : r.CullMode == D3D10_DDI_CULL_FRONT ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT;
    rs.frontFace = r.FrontCounterClockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    rs.depthClampEnable = !r.DepthClipEnable && d->feats.depthClamp;
    rs.depthBiasEnable = r.DepthBias != 0 || r.SlopeScaledDepthBias != 0.0f;
    rs.depthBiasConstantFactor = (float)r.DepthBias;
    rs.depthBiasClamp = d->feats.depthBiasClamp ? r.DepthBiasClamp : 0.0f;
    rs.depthBiasSlopeFactor = r.SlopeScaledDepthBias;
    return rs;
}

static void CountPipeline(EpiVkDevice* d, VkResult vr, uint64_t us, const VkPipelineCreationFeedback& fb, uint32_t stages)
{
    ++d->cntPipelines;
    if (vr != VK_SUCCESS) return;
    // Mesa Turnip (tu_pipeline.cc) leaves application_cache_hit=true when it breaks on a shader miss and sets
    // APPLICATION_PIPELINE_CACHE_HIT_BIT without checking cache_hit, so every graphics pipeline miss looks like a hit.
    // Always schedule a check; EpiVkCacheJob::Collect() compares vkGetPipelineCacheData size against savedBytes and
    // skips the disk write when nothing new was added.
    const bool hit = (d->pipeStore.loadedAt != 0) &&
                     (fb.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT) &&
                     (fb.flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT);
    d->pipeStore.Compiled(false);
    if (us >= 30000u) {
        EpiVkLog("SlowPipeline #%ld %llu ms (stages=%u, %s)", d->cntPipelines, (unsigned long long)(us / 1000u), stages,
                 hit ? "cache loaded" : "cache miss");
    }
}

static void CreateGraphicsPipeline(EpiVkDevice* d, const EpiVkPipeKey& key, EpiVkPipeEntry& e)
{
    EpiVkShader* const vs = StageShader(d, EpiVkStage::Vs);
    EpiVkShader* const ps = StageShader(d, EpiVkStage::Ps);
    EpiVkShader* const gs = StageShader(d, EpiVkStage::Gs);
    const UINT patch = EpiVkPatchPoints(d->topology);
    EpiVkShader* const hs = patch ? StageShader(d, EpiVkStage::Hs) : nullptr;
    EpiVkShader* const ds = patch ? StageShader(d, EpiVkStage::Ds) : nullptr;
    const EpiVkShader* const so = gs && gs->soOnly ? gs : nullptr;

    EpiVkVariant* code[5] = {};
    VkPipelineShaderStageCreateInfo stages[5] = {};
    uint32_t n = 0;
    const uint32_t samples = key.samples;
    const VkSpecializationMapEntry entry = { EPI_VK_SPEC_SAMPLES, 0, sizeof(samples) };
    const VkSpecializationInfo spec = { 1, &entry, sizeof(samples), &samples };
    const auto add = [&](EpiVkShader* sh, const EpiVkVariantKey& vk, const EpiVkShader* hull, const EpiVkShader* out) {
        EpiVkVariant* v = GetVariant(d, sh, vk, hull, out);
        if (!v) return false;
        stages[n].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[n].stage = StageBit(sh->src.stage);
        stages[n].module = v->module;
        stages[n].pName = "main";
        stages[n].pSpecializationInfo = &spec;
        code[n++] = v;
        e.hasXfb |= v->code.hasXfb;
        if (v->code.writesViewport) e.viewports = 16u;
        return true;
    };
    EpiVkVariantKey vk, dk, pk;
    if (so) (ds ? dk : vk).soId = so->id;
    if (hs) dk.hullId = hs->id;
    pk.dualSource = key.dualSource != 0;
    pk.a8Mask = key.a8Mask;
    if (!add(vs, vk, nullptr, ds ? nullptr : so)) return;
    if (hs && !add(hs, {}, nullptr, nullptr)) return;
    if (ds && !add(ds, dk, hs, so)) return;
    if (gs && !so && !add(gs, {}, nullptr, nullptr)) return;
    if (ps && !add(ps, pk, nullptr, nullptr)) return;
    if (!d->feats.multiViewport) e.viewports = 1u;
    if (!CreateLayout(d, e, code, n)) return;

    EpiVkVertexState vertex;
    FillVertexState(d, key, vertex);
    e.staticStride = key.staticStride != 0;
    VkPipelineVertexInputDivisorStateCreateInfoEXT div = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT };
    div.vertexBindingDivisorCount = (uint32_t)vertex.divisors.size();
    div.pVertexBindingDivisors = vertex.divisors.data();
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    if (!vertex.divisors.empty()) vi.pNext = &div;
    vi.vertexBindingDescriptionCount = (uint32_t)vertex.bindings.size();
    vi.pVertexBindingDescriptions = vertex.bindings.data();
    vi.vertexAttributeDescriptionCount = (uint32_t)vertex.attributes.size();
    vi.pVertexAttributeDescriptions = vertex.attributes.data();

    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = EpiVkTopology(d->topology);
    ia.primitiveRestartEnable = EpiVkTopologyRestarts(ia.topology);

    VkPipelineTessellationStateCreateInfo ts = { VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO };
    ts.patchControlPoints = patch;

    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = e.viewports;
    vp.scissorCount = e.viewports;

    VkPipelineRasterizationStateCreateInfo rs = Rasterization(d);
    if (gs && gs->src.hasSo && gs->src.rasterStream < 0) rs.rasterizerDiscardEnable = VK_TRUE;

    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    const VkSampleMask mask = key.sampleMask;
    ms.rasterizationSamples = (VkSampleCountFlagBits)key.samples;
    ms.pSampleMask = &mask;
    ms.alphaToCoverageEnable = d->blend && d->blend->desc.AlphaToCoverageEnable;

    const VkPipelineDepthStencilStateCreateInfo dss = DepthStencil(d, key);
    VkPipelineColorBlendAttachmentState att[8] = {};
    for (UINT i = 0; i < key.rtvCount; ++i) att[i] = BlendAttachment(d, key, i);
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    cb.attachmentCount = key.rtvCount;
    cb.pAttachments = att;
    if (d->blend && d->blend->desc.RenderTarget[0].LogicOpEnable && d->feats.logicOp) {
        cb.logicOpEnable = VK_TRUE;
        cb.logicOp = EpiVkLogicOp(d->blend->desc.RenderTarget[0].LogicOp);
    }

    const VkDynamicState dynStates[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                                         VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE };
    VkPipelineDynamicStateCreateInfo dyn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dyn.dynamicStateCount = (uint32_t)(sizeof(dynStates) / sizeof(dynStates[0])) - (e.staticStride ? 1u : 0u); // stride is last
    dyn.pDynamicStates = dynStates;

    VkPipelineRenderingCreateInfo ri = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    ri.colorAttachmentCount = key.rtvCount;
    ri.pColorAttachmentFormats = key.rtvFmt;
    if (d->dsv && key.dsvFmt != VK_FORMAT_UNDEFINED) {
        if (d->dsv->fmtInfo.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ri.depthAttachmentFormat = key.dsvFmt;
        if (d->dsv->fmtInfo.aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ri.stencilAttachmentFormat = key.dsvFmt;
    }

    VkGraphicsPipelineCreateInfo pi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    pi.stageCount = n;
    pi.pStages = stages;
    pi.pVertexInputState = &vi;
    pi.pInputAssemblyState = &ia;
    pi.pTessellationState = patch ? &ts : nullptr;
    pi.pViewportState = &vp;
    pi.pRasterizationState = &rs;
    pi.pMultisampleState = &ms;
    pi.pDepthStencilState = &dss;
    pi.pColorBlendState = &cb;
    pi.pDynamicState = &dyn;
    pi.layout = e.layout;
    VkPipelineCreationFeedback fb = {};
    const VkPipelineCreationFeedbackCreateInfo fi = { VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO, &ri, &fb, 0, nullptr };
    pi.pNext = &fi;
    const uint64_t t0 = NowUs();
    const VkResult vr = d->vk.CreateGraphicsPipelines(d->dev, d->pipeStore.cache, 1, &pi, nullptr, &e.pipeline);
    CountPipeline(d, vr, NowUs() - t0, fb, n);
    e.msrtssSamples = key.msrtssSamples;
    if (vr != VK_SUCCESS) {
        e.pipeline = VK_NULL_HANDLE;
        EpiVkLog("vkCreateGraphicsPipelines -> %d (stages=%u rtv=%u dsv=%u samples=%u msrtss=%u)", (int)vr, n, key.rtvCount, (UINT)key.dsvFmt, key.samples, key.msrtssSamples);
    }
}

// Largest supported power-of-2 sample count bit <= requested (at least 1).
static uint8_t ClampSampleCount(UINT requested, VkSampleCountFlags supported)
{
    uint8_t best = 1u;
    for (uint32_t s = 1u; s <= 16u && s <= requested; s <<= 1u) {
        if (supported & s) best = (uint8_t)s;
    }
    return best;
}

// Pipeline for the current state, or nullptr when nothing can be drawn with it
static EpiVkPipeEntry* GetPipeline(EpiVkDevice* d)
{
    const EpiVkShader* const vs = StageShader(d, EpiVkStage::Vs);
    const EpiVkShader* const hs = StageShader(d, EpiVkStage::Hs);
    const EpiVkShader* const ds = StageShader(d, EpiVkStage::Ds);
    const bool patch = EpiVkPatchPoints(d->topology) != 0;
    if (!vs || patch != (hs && ds) || (!patch && (hs || ds))) return nullptr;

    EpiVkPipeKey key;
    memset(&key, 0, sizeof(key));
    for (uint32_t s = 0; s < 5u; ++s) key.shader[s] = d->stage[s].sh;
    key.il = d->il;
    if (d->il) {
        for (const auto& a : d->il->elems) {
            if (EpiVkDynamicStrideFits(d->vbStride[a.InputSlot], a.AlignedByteOffset, EpiVkGetFormatInfo(a.Format).blockBytes)) continue;
            // D3D allows overlapping records. Bake all bindings for this layout in that case.
            key.staticStride = 1;
            for (const auto& b : d->il->elems) key.fallbackStride[b.InputSlot] = d->vbStride[b.InputSlot];
            break;
        }
    }
    key.blend = d->blend;
    key.dss = d->dss;
    key.rast = d->rast;
    key.topology = (uint32_t)d->topology;
    key.rtvCount = (uint8_t)d->rtvCount;
    key.samples = 1;
    bool hasRtv = false;
    bool allRtvMsrtss = true;
    for (UINT i = 0; i < d->rtvCount; ++i) {
        const EpiVkView* v = d->rtv[i];
        if (!HasImage(v)) continue;
        hasRtv = true;
        key.rtvFmt[i] = v->fmtInfo.vkFmt;
        key.samples = (uint8_t)v->res->samples;
        if (v->res->samples != 1u || !v->res->msrtssCapable) allRtvMsrtss = false;
        if (v->fmtInfo.isA8) key.a8Mask |= (uint8_t)(1u << i);
        if (v->fmtInfo.isX8) key.x8Mask |= (uint8_t)(1u << i);
    }
    if (HasImage(d->dsv)) {
        key.dsvFmt = d->dsv->fmtInfo.vkFmt;
        key.samples = (uint8_t)d->dsv->res->samples;
        key.readOnlyDs = (uint8_t)((d->dsv->readOnlyDepth ? 1u : 0u) | (d->dsv->readOnlyStencil ? 2u : 0u));
    } else if (!hasRtv && d->rast && d->rast->desc.ForcedSampleCount) {
        // UAV-only rendering with ForcedSampleCount (clamped to supported no-attachment sample counts).
        key.samples = ClampSampleCount(d->rast->desc.ForcedSampleCount, d->limits.framebufferNoAttachmentsSampleCounts);
    } else if (hasRtv && allRtvMsrtss && d->rast && d->rast->desc.ForcedSampleCount > 1u && d->hasMsrtss) {
        // Target-Independent Rasterization (TIR) onto 1x RTV(s) without DSV via MSRTSS.
        VkSampleCountFlags supported = d->limits.framebufferColorSampleCounts;
        for (UINT i = 0; i < d->rtvCount; ++i) {
            if (HasImage(d->rtv[i])) supported &= SampleCounts(d, d->rtv[i]->format);
        }
        const uint8_t ms = ClampSampleCount(d->rast->desc.ForcedSampleCount, supported);
        if (ms > 1u) {
            key.samples = ms;
            key.msrtssSamples = ms;
        }
    }
    key.sampleMask = EpiVkSampleMask(d->sampleMask, key.samples);
    key.dualSource = d->blend && d->blend->usesDualSource && d->feats.dualSrcBlend;

    auto it = d->pipeCache.find(key);
    if (it == d->pipeCache.end()) {
        it = d->pipeCache.emplace(key, EpiVkPipeEntry()).first;
        CreateGraphicsPipeline(d, key, it->second);
    }
    return &it->second;
}

static EpiVkPipeEntry* GetComputePipeline(EpiVkDevice* d)
{
    EpiVkShader* const cs = StageShader(d, EpiVkStage::Cs);
    if (!cs) return nullptr;
    auto it = d->computeCache.find(cs);
    if (it != d->computeCache.end()) return &it->second;
    EpiVkPipeEntry& e = d->computeCache.emplace(cs, EpiVkPipeEntry()).first->second;
    EpiVkVariant* v = GetVariant(d, cs, {}, nullptr, nullptr);
    if (!v || !CreateLayout(d, e, &v, 1)) return &e;
    VkComputePipelineCreateInfo ci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = v->module;
    ci.stage.pName = "main";
    ci.layout = e.layout;
    VkPipelineCreationFeedback fb = {};
    const VkPipelineCreationFeedbackCreateInfo fi = { VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO, nullptr, &fb, 0, nullptr };
    ci.pNext = &fi;
    const uint64_t t0 = NowUs();
    const VkResult vr = d->vk.CreateComputePipelines(d->dev, d->pipeStore.cache, 1, &ci, nullptr, &e.pipeline);
    CountPipeline(d, vr, NowUs() - t0, fb, 1);
    if (vr != VK_SUCCESS) {
        e.pipeline = VK_NULL_HANDLE;
        EpiVkLog("vkCreateComputePipelines -> %d", (int)vr);
    }
    return &e;
}

// ---- Descriptors ----

static EpiVkView* BoundView(const EpiVkDevice* d, const EpiVkShaderBinding& b)
{
    if (IsUav(b.kind)) return b.d3dSlot < EPI_VK_UAV_SLOTS ? (b.stage == EpiVkStage::Cs ? d->csUav : d->omUav)[b.d3dSlot] : nullptr;
    return b.d3dSlot < EPI_VK_SRV_SLOTS ? d->stage[(uint32_t)b.stage].srv[b.d3dSlot] : nullptr;
}

static bool IsImage(EpiVkBindingKind k) { return k == EpiVkBindingKind::SrvImage || k == EpiVkBindingKind::UavImage; }

static VkDescriptorPool NewDescriptorPool(EpiVkDevice* d)
{
    const VkDescriptorPoolSize sizes[] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4u * EPI_VK_DESC_SETS },
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 4u * EPI_VK_DESC_SETS },
        { VK_DESCRIPTOR_TYPE_SAMPLER, 4u * EPI_VK_DESC_SETS },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2u * EPI_VK_DESC_SETS },
        { VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, EPI_VK_DESC_SETS },
        { VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, EPI_VK_DESC_SETS / 2u },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, EPI_VK_DESC_SETS / 2u },
    };
    VkDescriptorPoolCreateInfo ci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    ci.maxSets = EPI_VK_DESC_SETS;
    ci.poolSizeCount = (uint32_t)(sizeof(sizes) / sizeof(sizes[0]));
    ci.pPoolSizes = sizes;
    VkDescriptorPool p = VK_NULL_HANDLE;
    const VkResult vr = d->vk.CreateDescriptorPool(d->dev, &ci, nullptr, &p);
    if (vr != VK_SUCCESS) { EpiVkLog("vkCreateDescriptorPool -> %d", (int)vr); return VK_NULL_HANDLE; }
    d->slots[d->curSlot].descPools.push_back(p);
    return p;
}

// VK_NULL_HANDLE when all pools in the current slot are used up; submitting switches to a fresh slot.
static VkDescriptorSet AllocateSet(EpiVkDevice* d, VkDescriptorSetLayout dsl)
{
    EpiVkFrameSlot& slot = d->slots[d->curSlot];
    for (;;) {
        if (slot.descPool >= slot.descPools.size() && (slot.descPools.size() >= EPI_VK_DESC_POOLS || !NewDescriptorPool(d))) return VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        ai.descriptorPool = slot.descPools[slot.descPool];
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &dsl;
        VkDescriptorSet s = VK_NULL_HANDLE;
        if (d->vk.AllocateDescriptorSets(d->dev, &ai, &s) == VK_SUCCESS) return s;
        ++slot.descPool;
    }
}

static VkDescriptorSet WriteDescriptors(EpiVkDevice* d, const EpiVkPipeEntry& e)
{
    const VkDescriptorSet set = AllocateSet(d, e.dsl);
    const size_t n = e.bindings.size();
    if (set == VK_NULL_HANDLE || n == 0) return set;
    d->writes.resize(n);
    d->writeBufs.resize(n);
    d->writeImgs.resize(n);
    d->writeViews.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const EpiVkShaderBinding& b = e.bindings[i];
        VkDescriptorBufferInfo& buf = d->writeBufs[i];
        VkDescriptorImageInfo& img = d->writeImgs[i];
        buf = { VK_NULL_HANDLE, 0, VK_WHOLE_SIZE };                    // null descriptor: reads return 0
        img = { VK_NULL_HANDLE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL };
        d->writeViews[i] = VK_NULL_HANDLE;
        VkWriteDescriptorSet& w = d->writes[i];
        w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        w.dstSet = set;
        w.dstBinding = b.binding;
        w.descriptorCount = 1;
        w.descriptorType = DescriptorType(b.kind);
        w.pBufferInfo = &buf;
        w.pImageInfo = &img;
        w.pTexelBufferView = &d->writeViews[i];

        const EpiVkStageBind& s = d->stage[(uint32_t)b.stage];
        if (b.kind == EpiVkBindingKind::Cbv) {
            const EpiVkResource* cb = b.d3dSlot < EPI_VK_CB_SLOTS ? s.cb[b.d3dSlot] : nullptr;
            if (!cb || !cb->b.store.buf) continue;
            const EpiVkByteRange r = EpiVkViewRange(s.cbFirst[b.d3dSlot], s.cbCount[b.d3dSlot] ? s.cbCount[b.d3dSlot] : 4096u, 16u, cb->b.store.bytes);
            if (r.bytes) buf = { cb->b.store.buf, cb->b.store.offset + r.offset, std::min<uint64_t>(r.bytes, 65536u) };
            continue;
        }
        if (b.kind == EpiVkBindingKind::Sampler) {
            const EpiVkSampler* smp = b.d3dSlot < EPI_VK_SMP_SLOTS ? s.smp[b.d3dSlot] : nullptr;
            img.sampler = smp && smp->sampler ? smp->sampler : d->defaultSampler;
            continue;
        }
        EpiVkView* v = BoundView(d, b);
        if (!v || !v->res) continue;
        if (b.kind == EpiVkBindingKind::UavCounter) {
            buf = { d->counters.buf, (uint64_t)v->counter * EPI_VK_COUNTER_STRIDE, 4 };
        } else if (IsImage(b.kind)) {
            if (v->res->b.img) img.imageView = ImageView(d, v);
        } else if (v->res->isBuffer) {
            if (b.kind == EpiVkBindingKind::SrvTexelBuffer || b.kind == EpiVkBindingKind::UavTexelBuffer) {
                d->writeViews[i] = BufferView(d, v);
            } else {
                const EpiVkByteRange r = ViewRange(v);
                if (r.bytes) buf = { v->res->b.store.buf, v->res->b.store.offset + r.offset, r.bytes };
            }
        }
    }
    d->vk.UpdateDescriptorSets(d->dev, (uint32_t)n, d->writes.data(), 0, nullptr);
    return set;
}

// ---- Resources used by a draw or dispatch ----

// Gives all images that the shaders use defined and current contents. May end the pass and submit.
static bool EnsureBindings(EpiVkDevice* d, const EpiVkPipeEntry& e)
{
    for (const EpiVkShaderBinding& b : e.bindings) {
        if (!IsImage(b.kind)) continue;
        const EpiVkView* v = BoundView(d, b);
        if (!HasImage(v) || (d->inRendering && v->res->b.passId == d->passId)) continue;
        if (!EnsureImage(d, v->res, false)) return false;
    }
    return true;
}

static void AddUse(EpiVkDevice* d, EpiVkResource* r, bool write)
{
    if (r) d->uses.push_back({ r, write });
}

static void CollectBindings(EpiVkDevice* d, const EpiVkPipeEntry& e)
{
    for (const EpiVkShaderBinding& b : e.bindings) {
        if (b.kind == EpiVkBindingKind::Sampler) continue;
        if (b.kind == EpiVkBindingKind::UavCounter) { d->usesCounters = d->writesCounters = true; continue; }
        if (b.kind == EpiVkBindingKind::Cbv) {
            if (b.d3dSlot < EPI_VK_CB_SLOTS) AddUse(d, d->stage[(uint32_t)b.stage].cb[b.d3dSlot], false);
            continue;
        }
        const EpiVkView* v = BoundView(d, b);
        // A read-only depth buffer may be bound to a shader at the same time.
        if (!v || !v->res || (v->res->b.img && d->inRendering && v->res->b.passId == d->passId)) continue;
        AddUse(d, v->res, IsUav(b.kind));
    }
}

static bool UsesNeedBarrier(const EpiVkDevice* d)
{
    if (d->usesCounters && EpiVkNeedsBarrier(d->counterUse, d->epoch, d->writesCounters)) return true;
    for (const EpiVkAccess& u : d->uses) {
        if (EpiVkNeedsBarrier(u.res->b.use, d->epoch, u.write)) return true;
    }
    return false;
}

static void MarkUses(EpiVkDevice* d)
{
    for (const EpiVkAccess& u : d->uses) {
        Touch(d, u.res->b, u.write);
        if (u.write) ImageWritten(u.res);
    }
    if (d->usesCounters) TouchCounters(d, d->writesCounters);
}

static void ResetUses(EpiVkDevice* d)
{
    d->uses.clear();
    d->usesCounters = d->writesCounters = false;
}

// ---- Draws ----

static void SetDynamicState(EpiVkDevice* d, const EpiVkPipeEntry& e)
{
    VkViewport vp[16];
    VkRect2D sc[16];
    for (UINT i = 0; i < e.viewports; ++i) {
        vp[i] = { 0.0f, 1.0f, 1.0f, -1.0f, 0.0f, 1.0f };
        sc[i] = {};
        if (i >= d->vpCount) continue;
        const D3D10_DDI_VIEWPORT& v = d->viewports[i];
        if (!(v.Width > 0.0f) || !(v.Height > 0.0f)) continue;         // nothing is visible, and Vulkan forbids a width of 0
        // A negative height turns the Y axis around, which points up in D3D clip space.
        vp[i] = { v.TopLeftX, v.TopLeftY + v.Height, v.Width, -v.Height, v.MinDepth, v.MaxDepth };
        LONG l = 0, t = 0, r = 16384, b = 16384;
        if (d->rast && d->rast->desc.ScissorEnable) {
            const D3D10_DDI_RECT none = {};
            const D3D10_DDI_RECT& q = i < d->scCount ? d->scissors[i] : none;
            l = std::max<LONG>(l, std::min<LONG>(q.left, 16384));
            t = std::max<LONG>(t, std::min<LONG>(q.top, 16384));
            r = std::max<LONG>(l, std::min<LONG>(q.right, 16384));
            b = std::max<LONG>(t, std::min<LONG>(q.bottom, 16384));
        }
        sc[i] = { { l, t }, { (uint32_t)(r - l), (uint32_t)(b - t) } };
    }
    d->vk.CmdSetViewport(d->cmd, 0, e.viewports, vp);
    d->vk.CmdSetScissor(d->cmd, 0, e.viewports, sc);
    d->vk.CmdSetBlendConstants(d->cmd, d->blendFactor);
    d->vk.CmdSetStencilReference(d->cmd, VK_STENCIL_FACE_FRONT_AND_BACK, d->stencilRef);
}

static void BindVertexState(EpiVkDevice* d, bool staticStride)
{
    const uint32_t mask = d->il ? d->il->slotMask : 0u;
    for (uint32_t s = 0; s < 32u; ++s) {
        if (!((mask >> s) & 1u)) continue;
        const EpiVkResource* r = d->vb[s];
        VkBuffer buf = VK_NULL_HANDLE;
        VkDeviceSize off = 0, size = VK_WHOLE_SIZE;
        if (r && r->b.store.buf && d->vbOffset[s] < r->b.store.bytes) {
            buf = r->b.store.buf;
            off = r->b.store.offset + d->vbOffset[s];
            size = r->b.store.bytes - d->vbOffset[s];
        }
        const VkDeviceSize stride = buf ? d->vbStride[s] : 0u;
        d->vk.CmdBindVertexBuffers2(d->cmd, s, 1, &buf, &off, &size, staticStride ? nullptr : &stride);
    }
    if (d->ib && d->ib->b.store.buf && d->ibOffset < d->ib->b.store.bytes) {
        d->vk.CmdBindIndexBuffer(d->cmd, d->ib->b.store.buf, d->ib->b.store.offset + d->ibOffset,
                                 d->ibFormat == DXGI_FORMAT_R32_UINT ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
    }
}

// Area that the viewports cover, for passes without render targets
static VkExtent2D ViewportArea(const EpiVkDevice* d)
{
    float w = 1.0f, h = 1.0f;
    for (UINT i = 0; i < d->vpCount; ++i) {
        w = std::max(w, d->viewports[i].TopLeftX + d->viewports[i].Width);
        h = std::max(h, d->viewports[i].TopLeftY + d->viewports[i].Height);
    }
    return { (uint32_t)std::min(w + 0.999f, 16384.0f), (uint32_t)std::min(h + 0.999f, 16384.0f) };
}

enum class EpiVkPrepared { Ready, Nothing, Retry };

static EpiVkPrepared TryPrepareDraw(EpiVkDevice* d, EpiVkResource* indirect, bool readsCounter)
{
    if (d->dirty & EpiVkDirtyPipeline) d->pipe = GetPipeline(d);
    EpiVkPipeEntry* const e = d->pipe;
    if (!e || !e->pipeline) return EpiVkPrepared::Nothing;
    if (d->inRendering && d->passMsrtssSamples != e->msrtssSamples) EndRendering(d);

    // Inside a pass, only a new binding or a shader that writes memory can bring a dependency on earlier commands.
    const uint32_t binds = EpiVkDirtyPipeline | EpiVkDirtyVertex | EpiVkDirtyBindings;
    const bool xfb = e->hasXfb && (d->so[0] || d->so[1] || d->so[2] || d->so[3]);
    const bool check = !d->inRendering || (d->dirty & binds) || e->writesUav || xfb || indirect || readsCounter;
    if (check && !EnsureBindings(d, *e)) return EpiVkPrepared::Nothing;
    if (!d->inRendering) {
        ReserveQuerySlots(d);
        if (!EnsureTargets(d, BoundTargets(d), nullptr)) return EpiVkPrepared::Nothing;
    }
    if (!EnsureCmd(d)) return EpiVkPrepared::Nothing;

    VkDescriptorSet set = VK_NULL_HANDLE;
    const bool newSet = e != d->boundPipe || (d->dirty & EpiVkDirtyBindings);
    if (newSet) {
        set = WriteDescriptors(d, *e);
        if (set == VK_NULL_HANDLE) return EpiVkPrepared::Retry;
    }
    if (check) {
        ResetUses(d);
        CollectBindings(d, *e);
        for (uint32_t s = 0; d->il && s < 32u; ++s) {
            if ((d->il->slotMask >> s) & 1u) AddUse(d, d->vb[s], false);
        }
        AddUse(d, d->ib, false);
        AddUse(d, indirect, false);
        d->usesCounters |= readsCounter;
        if (xfb) {
            for (EpiVkResource* r : d->so) AddUse(d, r, true);
            d->usesCounters = d->writesCounters = true;
        }
        if (UsesNeedBarrier(d) || (!d->inRendering && TargetsNeedBarrier(d, BoundTargets(d)))) Barrier(d);
        MarkUses(d);
    }
    if (!d->inRendering && !StartPass(d, BoundTargets(d), nullptr, ViewportArea(d), e->msrtssSamples)) return EpiVkPrepared::Nothing;

    if (e != d->boundPipe) d->vk.CmdBindPipeline(d->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, e->pipeline);
    if (newSet) d->vk.CmdBindDescriptorSets(d->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, e->layout, 0, 1, &set, 0, nullptr);
    if (e != d->boundPipe || (d->dirty & EpiVkDirtyDynamic)) SetDynamicState(d, *e);
    if (e != d->boundPipe || (d->dirty & EpiVkDirtyVertex)) BindVertexState(d, e->staticStride);
    d->boundPipe = e;
    d->dirty &= EpiVkDirtyCompute;
    return EpiVkPrepared::Ready;
}

// Records everything that a draw needs. False: there is nothing to draw.
static bool PrepareDraw(EpiVkDevice* d, EpiVkResource* indirect = nullptr, bool readsCounter = false)
{
    if (d->deviceLost || PredicateSkips(d)) return false;
    EpiVkPrepared p = TryPrepareDraw(d, indirect, readsCounter);
    if (p == EpiVkPrepared::Retry) {
        SubmitAsync(d, "descriptors");
        p = d->deviceLost ? EpiVkPrepared::Nothing : TryPrepareDraw(d, indirect, readsCounter);
    }
    if (p != EpiVkPrepared::Ready) return false;
    ++d->cntDraws;
    return true;
}

// Runs a draw with stream output if the shaders have any.
template <typename Fn> static void RecordDraw(EpiVkDevice* d, Fn draw)
{
    const bool xfb = d->pipe->hasXfb && (d->so[0] || d->so[1] || d->so[2] || d->so[3]);
    if (!xfb) { draw(); return; }
    VkBuffer counters[4] = {};
    VkDeviceSize at[4] = {};
    for (uint32_t i = 0; i < 4u; ++i) {
        const EpiVkResource* r = d->so[i];
        // Slots without a buffer write into the unused counter 0.
        VkBuffer buf = d->counters.buf;
        VkDeviceSize off = 0, size = EPI_VK_COUNTER_STRIDE;
        if (r && r->soCounter) {
            buf = r->b.store.buf;
            off = r->b.store.offset;
            size = r->b.store.bytes;
            counters[i] = d->counters.buf;
            at[i] = (VkDeviceSize)r->soCounter * EPI_VK_COUNTER_STRIDE;
        }
        d->vk.CmdBindTransformFeedbackBuffersEXT(d->cmd, i, 1, &buf, &off, &size);
    }
    d->vk.CmdBeginTransformFeedbackEXT(d->cmd, 0, 4, counters, at);
    draw();
    d->vk.CmdEndTransformFeedbackEXT(d->cmd, 0, 4, counters, at);
}

static void APIENTRY VkDrawInstanced(D3D10DDI_HDEVICE hDev, UINT vertexCount, UINT instanceCount, UINT startVertex, UINT startInstance)
{
    EpiVkDevice* d = Dev(hDev);
    if (!vertexCount || !instanceCount || !PrepareDraw(d)) return;
    RecordDraw(d, [&] { d->vk.CmdDraw(d->cmd, vertexCount, instanceCount, startVertex, startInstance); });
}

static void APIENTRY VkDraw(D3D10DDI_HDEVICE hDev, UINT vertexCount, UINT startVertex) { VkDrawInstanced(hDev, vertexCount, 1, startVertex, 0); }

static void APIENTRY VkDrawIndexedInstanced(D3D10DDI_HDEVICE hDev, UINT indexCount, UINT instanceCount, UINT startIndex, INT baseVertex, UINT startInstance)
{
    EpiVkDevice* d = Dev(hDev);
    if (!d->ib || d->ibOffset >= d->ib->b.store.bytes || !indexCount || !instanceCount || !PrepareDraw(d)) return;
    RecordDraw(d, [&] { d->vk.CmdDrawIndexed(d->cmd, indexCount, instanceCount, startIndex, baseVertex, startInstance); });
}

static void APIENTRY VkDrawIndexed(D3D10DDI_HDEVICE hDev, UINT indexCount, UINT startIndex, INT baseVertex)
{
    VkDrawIndexedInstanced(hDev, indexCount, 1, startIndex, baseVertex, 0);
}

static void APIENTRY VkDrawInstancedIndirect(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hArgs, UINT offset)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* args = Res(hArgs);
    if (!args || !args->isBuffer || offset + 16ull > args->b.store.bytes || !PrepareDraw(d, args)) return;
    RecordDraw(d, [&] { d->vk.CmdDrawIndirect(d->cmd, args->b.store.buf, args->b.store.offset + offset, 1, 0); });
}

static void APIENTRY VkDrawIndexedInstancedIndirect(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hArgs, UINT offset)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* args = Res(hArgs);
    if (!args || !args->isBuffer || offset + 20ull > args->b.store.bytes || !d->ib || d->ibOffset >= d->ib->b.store.bytes || !PrepareDraw(d, args)) return;
    RecordDraw(d, [&] { d->vk.CmdDrawIndexedIndirect(d->cmd, args->b.store.buf, args->b.store.offset + offset, 1, 0); });
}

// Draws what stream output has put into vertex buffer 0.
static void APIENTRY VkDrawAuto(D3D10DDI_HDEVICE hDev)
{
    EpiVkDevice* d = Dev(hDev);
    const EpiVkResource* vb = d->vb[0];
    if (!d->hasXfb || !vb || !vb->soCounter || !d->vbStride[0] || !PrepareDraw(d, nullptr, true)) return;
    RecordDraw(d, [&] {
        d->vk.CmdDrawIndirectByteCountEXT(d->cmd, 1, 0, d->counters.buf, (VkDeviceSize)vb->soCounter * EPI_VK_COUNTER_STRIDE, d->vbOffset[0], d->vbStride[0]);
    });
}

// ---- Dispatches ----

static EpiVkPrepared TryPrepareDispatch(EpiVkDevice* d, EpiVkResource* indirect)
{
    EpiVkPipeEntry* const e = GetComputePipeline(d);
    if (!e || !e->pipeline) return EpiVkPrepared::Nothing;
    EndRendering(d);
    if (!EnsureBindings(d, *e) || !EnsureCmd(d)) return EpiVkPrepared::Nothing;
    VkDescriptorSet set = VK_NULL_HANDLE;
    const bool rebind = e != d->boundCompute || (d->dirty & EpiVkDirtyCompute);
    if (rebind) {
        set = WriteDescriptors(d, *e);
        if (set == VK_NULL_HANDLE) return EpiVkPrepared::Retry;
    }
    ResetUses(d);
    CollectBindings(d, *e);
    AddUse(d, indirect, false);
    if (UsesNeedBarrier(d)) Barrier(d);
    MarkUses(d);
    if (rebind) {
        d->vk.CmdBindPipeline(d->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, e->pipeline);
        d->vk.CmdBindDescriptorSets(d->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, e->layout, 0, 1, &set, 0, nullptr);
    }
    d->boundCompute = e;
    d->dirty &= ~(uint32_t)EpiVkDirtyCompute;
    return EpiVkPrepared::Ready;
}

static bool PrepareDispatch(EpiVkDevice* d, EpiVkResource* indirect)
{
    if (d->deviceLost || PredicateSkips(d)) return false;
    EpiVkPrepared p = TryPrepareDispatch(d, indirect);
    if (p == EpiVkPrepared::Retry) {
        SubmitAsync(d, "descriptors");
        p = d->deviceLost ? EpiVkPrepared::Nothing : TryPrepareDispatch(d, indirect);
    }
    if (p != EpiVkPrepared::Ready) return false;
    ++d->cntDispatches;
    return true;
}

static void APIENTRY VkDispatch(D3D10DDI_HDEVICE hDev, UINT x, UINT y, UINT z)
{
    EpiVkDevice* d = Dev(hDev);
    if (x && y && z && PrepareDispatch(d, nullptr)) d->vk.CmdDispatch(d->cmd, x, y, z);
}

static void APIENTRY VkDispatchIndirect(D3D10DDI_HDEVICE hDev, D3D10DDI_HRESOURCE hArgs, UINT offset)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkResource* args = Res(hArgs);
    if (!args || !args->isBuffer || offset + 12ull > args->b.store.bytes || !PrepareDispatch(d, args)) return;
    d->vk.CmdDispatchIndirect(d->cmd, args->b.store.buf, args->b.store.offset + offset);
}
