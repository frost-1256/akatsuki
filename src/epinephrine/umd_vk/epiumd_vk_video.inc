// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD - D3D11.1 / WDDM 2.0 Video DDI (VideoProcessor + Decoder scaffolding).
// Part of epiumd_vk_dev.cpp.

#include "epiumd_vk_video_shaders.h"
#include "epiumd_vk_h264_dxva.h"
#include "epiumd_vk_hevc_dxva.h"
#include "epiumd_vk_video_vpu.inc"

// {463707f8-a1d0-4585-876d-83aa6d60b89e} D3D11_DECODER_PROFILE_VP9_VLD_PROFILE0
static const GUID EPI_GUID_VP9_VLD_PROFILE0 =
    { 0x463707f8u, 0xa1d0u, 0x4585u, { 0x87, 0x6d, 0x83, 0xaa, 0x6d, 0x60, 0xb8, 0x9e } };
// {1b81be68-a0c7-11d3-b984-00c04f2e73c5} D3D11_DECODER_PROFILE_H264_VLD_NOFGT
static const GUID EPI_GUID_H264_VLD_NOFGT =
    { 0x1b81be68u, 0xa0c7u, 0x11d3u, { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 } };
// {5b11d51b-2f4c-4452-bcc3-09f2a1160cc0} D3D11_DECODER_PROFILE_HEVC_VLD_MAIN
static const GUID EPI_GUID_HEVC_VLD_MAIN =
    { 0x5b11d51bu, 0x2f4cu, 0x4452u, { 0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0 } };
// {1b81bed0-a0c7-11d3-b984-00c04f2e73c5} DXVA_NoEncrypt
static const GUID EPI_GUID_DXVA_NOENCRYPT =
    { 0x1b81bed0u, 0xa0c7u, 0x11d3u, { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 } };

static const UINT EPI_VK_VP_MAX_STREAMS = 4u;

struct EpiVkVpCbData {
    float dstRect[4];    // ndcLeft, ndcTop, ndcRight, ndcBottom
    float srcUvRect[4];  // u0, v0, u1, v1
    float rowR[4];
    float rowG[4];
    float rowB[4];
    float misc[4];       // x=isRgb, y=alphaScale, z=forceOpaque, w=rotMode
    float flip[4];       // x=flipH, y=flipV, z=outRgbScale, w=outRgbBias
};
static_assert(sizeof(EpiVkVpCbData) == 112u, "VpParams cbuffer size mismatch");

struct EpiVkVpColorSpace {
    EpiVkYcbcrMatrix matrix = EpiVkYcbcrMatrix::Bt601;
    bool fullRangeYcbcr = false; // studio [16..235] by default (D3D11 Nominal_Range=0)
    bool fullRangeRgb = true;    // full [0..255] by default (D3D11 RGB_Range=0)
};

struct EpiVkVpStreamState {
    bool srcRectEnabled = false;
    RECT srcRect = {};
    bool dstRectEnabled = false;
    RECT dstRect = {};
    EpiVkVpColorSpace colorSpace;
    bool alphaEnabled = false;
    float alpha = 1.0f;
    bool rotEnabled = false;
    D3D11_1DDI_VIDEO_PROCESSOR_ROTATION rot = D3D11_1DDI_VIDEO_PROCESSOR_ROTATION_IDENTITY;
    bool mirrorEnabled = false;
    bool flipH = false;
    bool flipV = false;
    D3D11_1DDI_VIDEO_FRAME_FORMAT frameFormat = D3D11_1DDI_VIDEO_FRAME_FORMAT_PROGRESSIVE;
};

struct EpiVkVpEnum {
    ULONG magic = 0x45505645u; // 'EVPE'
    D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC desc = {};
};

struct EpiVkVp {
    ULONG magic = 0x50505645u; // 'EVPP'
    EpiVkVpEnum* vpEnum = nullptr;
    UINT rateIdx = 0;
    bool outTargetRectEnabled = false;
    RECT outTargetRect = {};
    bool outBgEnabled = false;
    bool outBgYcbcr = false;
    D3D11_1DDI_VIDEO_COLOR outBgColor = {};
    EpiVkVpColorSpace outColorSpace;
    D3D11_1DDI_VIDEO_PROCESSOR_ALPHA_FILL_MODE alphaFillMode = D3D11_1DDI_VIDEO_PROCESSOR_ALPHA_FILL_MODE_OPAQUE;
    UINT alphaFillStream = 0;
    EpiVkVpStreamState streams[EPI_VK_VP_MAX_STREAMS];
};

struct EpiVkVpInputView {
    ULONG magic = 0x49505645u; // 'EVPI'
    EpiVkResource* res = nullptr;
    UINT fourCc = 0;
    UINT mipSlice = 0;
    UINT firstArraySlice = 0;
    UINT arraySize = 1;
    VkImageView yView = VK_NULL_HANDLE;
    VkImageView uvView = VK_NULL_HANDLE;
    VkImage viewedImg = VK_NULL_HANDLE;
    VkImage viewedUvImg = VK_NULL_HANDLE;
};

struct EpiVkVpOutputView {
    ULONG magic = 0x4F505645u; // 'EVPO'
    EpiVkResource* res = nullptr;
    UINT mipSlice = 0;
    UINT firstArraySlice = 0;
    UINT arraySize = 1;
    VkImageView rtView = VK_NULL_HANDLE;
    VkImage viewedImg = VK_NULL_HANDLE;
};

struct EpiVkVideoDecoder {
    ULONG magic = 0x44445645u; // 'EVDD'
    SRWLOCK lock = SRWLOCK_INIT;
    D3D11_1DDI_VIDEO_DECODER_DESC desc = {};
    D3D11_1DDI_VIDEO_DECODER_CONFIG config = {};
    uint32_t codec = 0; // EPI_VDEC_CODEC_VP9, EPI_VDEC_CODEC_H264, or EPI_VDEC_CODEC_HEVC
    void* session = nullptr;
    EpiVideoSessionInfo sessionInfo = {};
    EpiVkResource* activeOutput = nullptr;
    UINT activeSlice = 0;
    bool inFrame = false;
    bool lastSubmitHadBs = false;
    bool lastShowFrame = true;
    uint32_t lastReadyFrames = 0;
    uint32_t lastVp9Width = 0;
    uint32_t lastVp9Height = 0;
    uint64_t submitSeq = 0;
    bool hasH264Pic = false;
    EpiDxvaPicParamsH264 h264Pic = {};
    bool hasH264Qm = false;
    EpiDxvaQmatrixH264 h264Qm = {};
    std::vector<EpiDxvaSliceH264Short> h264Slices;
    EpiH264DxvaAssembler h264Asm;
    bool hasHevcPic = false;
    EpiDxvaPicParamsHEVC hevcPic = {};
    bool hasHevcQm = false;
    EpiDxvaQmatrixHEVC hevcQm = {};
    std::vector<EpiDxvaSliceShort> hevcSlices;
    EpiHevcDxvaAssembler hevcAsm;
    std::vector<uint8_t> auBuf;
};

struct EpiVkDecoderOutputView {
    ULONG magic = 0x4F445645u; // 'EVDO'
    EpiVkResource* res = nullptr;
    GUID profile = {};
    UINT mipSlice = 0;
    UINT firstArraySlice = 0;
    UINT arraySize = 1;
};

// ---- Helpers ----

static bool IsSupportedVpInputFormat(DXGI_FORMAT fmt)
{
    switch (fmt) {
    case DXGI_FORMAT_NV12:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
        return true;
    default:
        return false;
    }
}

static bool IsSupportedVpOutputFormat(DXGI_FORMAT fmt)
{
    switch (fmt) {
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
        return true;
    default:
        return false;
    }
}

static void ParseVpColorSpace(const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE* cs, EpiVkVpColorSpace& out)
{
    if (!cs) return;
    out.matrix = cs->YCbCr_Matrix ? EpiVkYcbcrMatrix::Bt709 : EpiVkYcbcrMatrix::Bt601;
    out.fullRangeYcbcr = (cs->Nominal_Range == D3D11_1DDI_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255);
    out.fullRangeRgb = (cs->RGB_Range == 0);
}

static void ParseColorSpace1(D3DDDI_COLOR_SPACE_TYPE cs, EpiVkVpColorSpace& out)
{
    switch (cs) {
    case D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709:
    case D3DDDI_COLOR_SPACE_RGB_FULL_G10_NONE_P709:
    case D3DDDI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020:
    case D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P2020:
    case D3DDDI_COLOR_SPACE_RGB_FULL_G10_NONE_P2020:
        out.fullRangeRgb = true;
        break;
    case D3DDDI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P709:
    case D3DDDI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P2020:
    case D3DDDI_COLOR_SPACE_RGB_STUDIO_G24_NONE_P709:
    case D3DDDI_COLOR_SPACE_RGB_STUDIO_G24_NONE_P2020:
        out.fullRangeRgb = false;
        break;
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601:
        out.matrix = EpiVkYcbcrMatrix::Bt601; out.fullRangeYcbcr = false; break;
    case D3DDDI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601:
    case D3DDDI_COLOR_SPACE_YCBCR_FULL_G22_NONE_P709_X601:
        out.matrix = EpiVkYcbcrMatrix::Bt601; out.fullRangeYcbcr = true; break;
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709:
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G24_LEFT_P709:
        out.matrix = EpiVkYcbcrMatrix::Bt709; out.fullRangeYcbcr = false; break;
    case D3DDDI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709:
        out.matrix = EpiVkYcbcrMatrix::Bt709; out.fullRangeYcbcr = true; break;
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P2020:
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020:
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_TOPLEFT_P2020:
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G2084_TOPLEFT_P2020:
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_GHLG_TOPLEFT_P2020:
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G24_LEFT_P2020:
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G24_TOPLEFT_P2020:
        out.matrix = EpiVkYcbcrMatrix::Bt2020; out.fullRangeYcbcr = false; break;
    case D3DDDI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P2020:
    case D3DDDI_COLOR_SPACE_YCBCR_FULL_GHLG_TOPLEFT_P2020:
        out.matrix = EpiVkYcbcrMatrix::Bt2020; out.fullRangeYcbcr = true; break;
    default:
        break;
    }
}

static bool InitVideoObjects(EpiVkDevice* d)
{
    EpiVkVideoState& v = d->video;
    if (v.initTried) return v.ready;
    v.initTried = true;

    EpiVkCompiledShader vsCode, psCode;
    char err[192] = {};
    if (!EpiVkCompileDxbcContainer(EpiVkStage::Vs, g_EpiVkVpVsDxbc, sizeof(g_EpiVkVpVsDxbc), d->shaderCaps, &vsCode, err, sizeof(err))) {
        EpiVkLog("VideoProcessor VS compile failed: %s", err);
        return false;
    }
    if (!EpiVkCompileDxbcContainer(EpiVkStage::Ps, g_EpiVkVpPsDxbc, sizeof(g_EpiVkVpPsDxbc), d->shaderCaps, &psCode, err, sizeof(err))) {
        EpiVkLog("VideoProcessor PS compile failed: %s", err);
        return false;
    }

    VkShaderModuleCreateInfo sci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    sci.codeSize = vsCode.spirv.size() * sizeof(uint32_t);
    sci.pCode = vsCode.spirv.data();
    VkResult vr = d->vk.CreateShaderModule(d->dev, &sci, nullptr, &v.vs);
    if (vr != VK_SUCCESS) { EpiVkLog("VideoProcessor VS module -> %d", (int)vr); return false; }

    sci.codeSize = psCode.spirv.size() * sizeof(uint32_t);
    sci.pCode = psCode.spirv.data();
    vr = d->vk.CreateShaderModule(d->dev, &sci, nullptr, &v.ps);
    if (vr != VK_SUCCESS) { EpiVkLog("VideoProcessor PS module -> %d", (int)vr); return false; }

    std::vector<VkDescriptorSetLayoutBinding> dslBinds;
    auto addBinds = [&](const std::vector<EpiVkShaderBinding>& list) {
        for (const EpiVkShaderBinding& b : list) {
            auto it = std::find_if(dslBinds.begin(), dslBinds.end(),
                                   [&](const VkDescriptorSetLayoutBinding& x) { return x.binding == b.binding; });
            if (it != dslBinds.end()) {
                it->stageFlags |= StageBit(b.stage);
                continue;
            }
            dslBinds.push_back({ b.binding, DescriptorType(b.kind), 1u, (VkShaderStageFlags)StageBit(b.stage), nullptr });
            v.bindings.push_back(b);
        }
    };
    addBinds(vsCode.bindings);
    addBinds(psCode.bindings);

    VkDescriptorSetLayoutCreateInfo dslCi = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    dslCi.bindingCount = (uint32_t)dslBinds.size();
    dslCi.pBindings = dslBinds.data();
    vr = d->vk.CreateDescriptorSetLayout(d->dev, &dslCi, nullptr, &v.dsl);
    if (vr != VK_SUCCESS) { EpiVkLog("VideoProcessor DSL -> %d", (int)vr); return false; }

    VkPipelineLayoutCreateInfo plCi = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    plCi.setLayoutCount = 1u;
    plCi.pSetLayouts = &v.dsl;
    vr = d->vk.CreatePipelineLayout(d->dev, &plCi, nullptr, &v.layout);
    if (vr != VK_SUCCESS) { EpiVkLog("VideoProcessor PipelineLayout -> %d", (int)vr); return false; }

    VkSamplerCreateInfo smpCi = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    smpCi.magFilter = VK_FILTER_LINEAR;
    smpCi.minFilter = VK_FILTER_LINEAR;
    smpCi.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    smpCi.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    smpCi.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    smpCi.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    smpCi.maxLod = 0.0f;
    vr = d->vk.CreateSampler(d->dev, &smpCi, nullptr, &v.sampler);
    if (vr != VK_SUCCESS) { EpiVkLog("VideoProcessor Sampler -> %d", (int)vr); return false; }

    v.ready = true;
    EpiVkLogVerbose("VideoProcessor initialized (%u bindings)", (UINT)v.bindings.size());
    return true;
}

static VkPipeline GetVideoPipeline(EpiVkDevice* d, VkFormat dstFmt, bool blend)
{
    if (!InitVideoObjects(d)) return VK_NULL_HANDLE;
    EpiVkVideoState& v = d->video;
    for (const EpiVkVpPipeEntry& e : v.pipes) {
        if (e.dstFmt == dstFmt && e.blend == blend) return e.pipeline;
    }

    const uint32_t samples = 1u;
    const VkSpecializationMapEntry specEntry = { EPI_VK_SPEC_SAMPLES, 0, sizeof(samples) };
    const VkSpecializationInfo spec = { 1, &specEntry, sizeof(samples), &samples };
    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = v.vs;
    stages[0].pName = "main";
    stages[0].pSpecializationInfo = &spec;
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = v.ps;
    stages[1].pName = "main";
    stages[1].pSpecializationInfo = &spec;

    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = 1u;
    vp.scissorCount = 1u;
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo dss = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };

    VkPipelineColorBlendAttachmentState att = {};
    att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    if (blend) {
        att.blendEnable = VK_TRUE;
        att.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        att.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        att.colorBlendOp = VK_BLEND_OP_ADD;
        att.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        att.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        att.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    cb.attachmentCount = 1u;
    cb.pAttachments = &att;

    const VkDynamicState dynStates[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dyn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dyn.dynamicStateCount = 2u;
    dyn.pDynamicStates = dynStates;

    VkPipelineRenderingCreateInfo ri = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    ri.colorAttachmentCount = 1u;
    ri.pColorAttachmentFormats = &dstFmt;

    VkGraphicsPipelineCreateInfo gpi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    gpi.pNext = &ri;
    gpi.stageCount = 2u;
    gpi.pStages = stages;
    gpi.pVertexInputState = &vi;
    gpi.pInputAssemblyState = &ia;
    gpi.pViewportState = &vp;
    gpi.pRasterizationState = &rs;
    gpi.pMultisampleState = &ms;
    gpi.pDepthStencilState = &dss;
    gpi.pColorBlendState = &cb;
    gpi.pDynamicState = &dyn;
    gpi.layout = v.layout;

    VkPipeline pipe = VK_NULL_HANDLE;
    const VkResult vr = d->vk.CreateGraphicsPipelines(d->dev, d->pipeStore.cache, 1u, &gpi, nullptr, &pipe);
    if (vr != VK_SUCCESS) {
        EpiVkLog("VideoProcessor CreateGraphicsPipelines(fmt=%u, blend=%d) -> %d", (UINT)dstFmt, (int)blend, (int)vr);
        return VK_NULL_HANDLE;
    }
    v.pipes.push_back({ dstFmt, blend, pipe });
    return pipe;
}

static bool EnsureVpInputViews(EpiVkDevice* d, EpiVkVpInputView* iv)
{
    if (!iv || !iv->res || !iv->res->b.img) return false;
    if (iv->res->isNv12 && !iv->res->b.nv12UvImg) return false;
    const VkImage curY = iv->res->b.img;
    const VkImage curUv = iv->res->isNv12 ? iv->res->b.nv12UvImg : iv->res->b.img;
    if (iv->viewedImg == curY && iv->viewedUvImg == curUv && iv->yView && iv->uvView) return true;

    Discard(d, VK_OBJECT_TYPE_IMAGE_VIEW, iv->yView);
    Discard(d, VK_OBJECT_TYPE_IMAGE_VIEW, iv->uvView);
    iv->viewedImg = curY;
    iv->viewedUvImg = curUv;
    const VkImageSubresourceRange rng = { VK_IMAGE_ASPECT_COLOR_BIT, iv->mipSlice, 1u, iv->firstArraySlice, 1u };
    if (iv->res->isNv12) {
        iv->yView = NewImageView(d, curY, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8_UNORM, {}, rng, VK_IMAGE_USAGE_SAMPLED_BIT);
        iv->uvView = NewImageView(d, curUv, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8_UNORM, {}, rng, VK_IMAGE_USAGE_SAMPLED_BIT);
    } else {
        iv->yView = NewImageView(d, curY, VK_IMAGE_VIEW_TYPE_2D, iv->res->fmtInfo.vkFmt, iv->res->fmtInfo.swizzle,
                                 rng, VK_IMAGE_USAGE_SAMPLED_BIT);
        iv->uvView = NewImageView(d, curUv, VK_IMAGE_VIEW_TYPE_2D, iv->res->fmtInfo.vkFmt, iv->res->fmtInfo.swizzle,
                                  rng, VK_IMAGE_USAGE_SAMPLED_BIT);
    }
    return iv->yView != VK_NULL_HANDLE && iv->uvView != VK_NULL_HANDLE;
}

static VkImageView EnsureVpOutputView(EpiVkDevice* d, EpiVkVpOutputView* ov)
{
    if (!ov || !ov->res || !ov->res->b.img) return VK_NULL_HANDLE;
    if (ov->viewedImg == ov->res->b.img && ov->rtView) return ov->rtView;
    Discard(d, VK_OBJECT_TYPE_IMAGE_VIEW, ov->rtView);
    ov->viewedImg = ov->res->b.img;
    ov->rtView = CreateTargetView(d, ov->res->b.img, ov->res->fmtInfo.vkFmt, ov->mipSlice, ov->firstArraySlice);
    return ov->rtView;
}

static void WriteVpDescriptorSet(EpiVkDevice* d, VkDescriptorSet set, uint64_t cbOffset, VkImageView yView, VkImageView uvView)
{
    const EpiVkVideoState& v = d->video;
    const size_t n = v.bindings.size();
    d->writes.resize(n);
    d->writeBufs.resize(n);
    d->writeImgs.resize(n);
    d->writeViews.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const EpiVkShaderBinding& b = v.bindings[i];
        d->writeBufs[i] = { VK_NULL_HANDLE, 0, VK_WHOLE_SIZE };
        d->writeImgs[i] = { VK_NULL_HANDLE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL };
        d->writeViews[i] = VK_NULL_HANDLE;
        VkWriteDescriptorSet& w = d->writes[i];
        w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        w.dstSet = set;
        w.dstBinding = b.binding;
        w.descriptorCount = 1u;
        w.descriptorType = DescriptorType(b.kind);
        w.pBufferInfo = &d->writeBufs[i];
        w.pImageInfo = &d->writeImgs[i];
        w.pTexelBufferView = &d->writeViews[i];
        if (b.kind == EpiVkBindingKind::Cbv) {
            d->writeBufs[i] = { d->ring.buf, cbOffset, sizeof(EpiVkVpCbData) };
        } else if (b.kind == EpiVkBindingKind::Sampler) {
            d->writeImgs[i].sampler = v.sampler;
        } else if (b.kind == EpiVkBindingKind::SrvImage) {
            d->writeImgs[i].imageView = (b.d3dSlot == 1u) ? uvView : yView;
        }
    }
    d->vk.UpdateDescriptorSets(d->dev, (uint32_t)n, d->writes.data(), 0u, nullptr);
}

static void EpiVkVideoDestroy(EpiVkDevice* d)
{
    EpiVkVideoState& v = d->video;
    if (v.backend.Destroy) v.backend.Destroy(v.backend.ctx);
    v.backend = EpiVideoBackend();
    v.backendCaps = EpiVideoBackendCaps();
    v.decodeProbed = false;
    for (EpiVkVpPipeEntry& e : v.pipes) Discard(d, VK_OBJECT_TYPE_PIPELINE, e.pipeline);
    v.pipes.clear();
    Discard(d, VK_OBJECT_TYPE_PIPELINE_LAYOUT, v.layout);
    Discard(d, VK_OBJECT_TYPE_DESCRIPTOR_SET_LAYOUT, v.dsl);
    Discard(d, VK_OBJECT_TYPE_SHADER_MODULE, v.vs);
    Discard(d, VK_OBJECT_TYPE_SHADER_MODULE, v.ps);
    Discard(d, VK_OBJECT_TYPE_SAMPLER, v.sampler);
    v.bindings.clear();
    v.ready = false;
}

static bool EpiVkReadVideoDecodeEnabled()
{
    return GetPrivateProfileIntW(L"umd", L"VideoDecode", 1, L"C:\\ProgramData\\Epinephrine\\umd.cfg") != 0;
}

// ---- SoC-agnostic VPU backend discovery ----
static uint32_t CodecFromProfileGuid(const GUID* g)
{
    if (!g) return 0u;
    if (memcmp(g, &EPI_GUID_VP9_VLD_PROFILE0, sizeof(GUID)) == 0) return EPI_VDEC_CODEC_VP9;
    if (memcmp(g, &EPI_GUID_H264_VLD_NOFGT, sizeof(GUID)) == 0)   return EPI_VDEC_CODEC_H264;
    if (memcmp(g, &EPI_GUID_HEVC_VLD_MAIN, sizeof(GUID)) == 0)    return EPI_VDEC_CODEC_HEVC;
    return 0u;
}

static bool IsProfileEnabled(const EpiVideoBackendCaps& caps, const GUID* g)
{
    if (!caps.supportsRawBitstream || !(caps.outputFormatMask & EPI_VDEC_FMT_NV12)) return false;
    const uint32_t codec = CodecFromProfileGuid(g);
    return codec != 0u && (caps.codecMask & codec) != 0u;
}

static bool EnsureVideoBackendProbed(EpiVkDevice* d)
{
    if (!d) return false;
    EpiVkVideoState& v = d->video;
    if (v.decodeProbed) return v.decodeEnabled && v.backend.IsValid() && v.backendCaps.codecMask != 0u;
    v.decodeProbed = true;
    v.decodeEnabled = EpiVkReadVideoDecodeEnabled();
    v.backendCaps = EpiVideoBackendCaps();
    if (!v.decodeEnabled) return false;
    if (!v.backend.IsValid()) {
        if (!EpiVpuInitBackend(&v.backend)) return false;
    }
    if (!v.backend.ProbeCapabilities(v.backend.ctx, &v.backendCaps)) {
        v.backendCaps = EpiVideoBackendCaps();
        return false;
    }
    return v.backendCaps.codecMask != 0u;
}

// ---- Video Decoder DDI (routed through EpiVideoBackend; reports 0 profiles when disabled or absent) ----

static VOID APIENTRY VkGetVideoDecoderProfileCount(D3D10DDI_HDEVICE hDev, UINT* pCount)
{
    if (!pCount) return;
    EpiVkDevice* d = Dev(hDev);
    if (!EnsureVideoBackendProbed(d)) {
        *pCount = 0u;
        return;
    }
    *pCount = EpiVideoCountProfiles(d->video.backendCaps);
}

static VOID APIENTRY VkGetVideoDecoderProfile(D3D10DDI_HDEVICE hDev, UINT idx, GUID* pProfile)
{
    if (!pProfile) return;
    memset(pProfile, 0, sizeof(*pProfile));
    EpiVkDevice* d = Dev(hDev);
    if (!EnsureVideoBackendProbed(d)) return;
    UINT cur = 0u;
    if (d->video.backendCaps.codecMask & EPI_VDEC_CODEC_VP9) {
        if (cur++ == idx) { *pProfile = EPI_GUID_VP9_VLD_PROFILE0; return; }
    }
    if (d->video.backendCaps.codecMask & EPI_VDEC_CODEC_H264) {
        if (cur++ == idx) { *pProfile = EPI_GUID_H264_VLD_NOFGT; return; }
    }
    if (d->video.backendCaps.codecMask & EPI_VDEC_CODEC_HEVC) {
        if (cur++ == idx) { *pProfile = EPI_GUID_HEVC_VLD_MAIN; return; }
    }
}

static VOID APIENTRY VkCheckVideoDecoderFormat(D3D10DDI_HDEVICE hDev, const GUID* pProfile, DXGI_FORMAT fmt, BOOL* pSupported)
{
    if (!pSupported) return;
    *pSupported = FALSE;
    EpiVkDevice* d = Dev(hDev);
    if (fmt != DXGI_FORMAT_NV12 || !EnsureVideoBackendProbed(d)) {
        EpiVkLogVerbose("CheckVideoDecoderFormat fmt=%u -> FALSE (probed=%d en=%d mask=0x%X)",
                        (UINT)fmt, (int)d->video.decodeProbed, (int)d->video.decodeEnabled, d->video.backendCaps.codecMask);
        return;
    }
    *pSupported = IsProfileEnabled(d->video.backendCaps, pProfile) ? TRUE : FALSE;
    EpiVkLogVerbose("CheckVideoDecoderFormat {%08lX-%04X-%04X} fmt=%u -> %d",
                    pProfile ? (unsigned long)pProfile->Data1 : 0ul,
                    pProfile ? pProfile->Data2 : 0u, pProfile ? pProfile->Data3 : 0u,
                    (UINT)fmt, (int)*pSupported);
}

static VOID APIENTRY VkGetVideoDecoderConfigCount(D3D10DDI_HDEVICE hDev, const D3D11_1DDI_VIDEO_DECODER_DESC* pDesc, UINT* pCount)
{
    if (!pCount) return;
    *pCount = 0u;
    EpiVkDevice* d = Dev(hDev);
    if (!pDesc || pDesc->OutputFormat != DXGI_FORMAT_NV12 || !EnsureVideoBackendProbed(d)) {
        EpiVkLogVerbose("GetVideoDecoderConfigCount -> 0 (pDesc=%p fmt=%u)", pDesc, pDesc ? (UINT)pDesc->OutputFormat : 0u);
        return;
    }
    if (!IsProfileEnabled(d->video.backendCaps, &pDesc->Guid)) {
        EpiVkLogVerbose("GetVideoDecoderConfigCount -> 0 (profile {%08lX} disabled)", (unsigned long)pDesc->Guid.Data1);
        return;
    }
    if (pDesc->SampleWidth == 0u || pDesc->SampleHeight == 0u ||
        pDesc->SampleWidth > d->video.backendCaps.maxWidth ||
        pDesc->SampleHeight > d->video.backendCaps.maxHeight) {
        EpiVkLogVerbose("GetVideoDecoderConfigCount -> 0 (%ux%u > max %ux%u)",
                        pDesc->SampleWidth, pDesc->SampleHeight, d->video.backendCaps.maxWidth, d->video.backendCaps.maxHeight);
        return;
    }
    *pCount = 1u;
    EpiVkLogVerbose("GetVideoDecoderConfigCount {%08lX} %ux%u fmt=%u -> 1",
                    (unsigned long)pDesc->Guid.Data1, pDesc->SampleWidth, pDesc->SampleHeight, (UINT)pDesc->OutputFormat);
}

static VOID APIENTRY VkGetVideoDecoderConfig(D3D10DDI_HDEVICE hDev, const D3D11_1DDI_VIDEO_DECODER_DESC* pDesc, UINT idx,
                                             D3D11_1DDI_VIDEO_DECODER_CONFIG* pCfg)
{
    if (!pCfg) return;
    memset(pCfg, 0, sizeof(*pCfg));
    EpiVkDevice* d = Dev(hDev);
    if (idx != 0u || !pDesc || !EnsureVideoBackendProbed(d)) return;
    const uint32_t codec = CodecFromProfileGuid(&pDesc->Guid);
    if (!codec || !(d->video.backendCaps.codecMask & codec)) return;
    pCfg->guidConfigBitstreamEncryption = EPI_GUID_DXVA_NOENCRYPT;
    pCfg->guidConfigMBcontrolEncryption = EPI_GUID_DXVA_NOENCRYPT;
    pCfg->guidConfigResidDiffEncryption = EPI_GUID_DXVA_NOENCRYPT;
    // VP9 uses raw compressed frames (1); H.264/HEVC use DXVA short slice control + bitstream (2).
    pCfg->ConfigBitstreamRaw = (codec == EPI_VDEC_CODEC_H264 || codec == EPI_VDEC_CODEC_HEVC) ? 2u : 1u;
    pCfg->ConfigMinRenderTargetBuffCount = (USHORT)std::max<UINT>(d->video.backendCaps.minDpbBuffers, 4u);
    EpiVkLogVerbose("GetVideoDecoderConfig idx=%u codec=0x%X raw=%u minRT=%u",
                    idx, codec, pCfg->ConfigBitstreamRaw, (UINT)pCfg->ConfigMinRenderTargetBuffCount);
}

static VOID APIENTRY VkGetVideoDecoderBufferTypeCount(D3D10DDI_HDEVICE hDev, const D3D11_1DDI_VIDEO_DECODER_DESC* pDesc, UINT* pCount)
{
    if (!pCount) return;
    *pCount = 0u;
    EpiVkDevice* d = Dev(hDev);
    if (!pDesc || !EnsureVideoBackendProbed(d)) {
        EpiVkLogVerbose("GetVideoDecoderBufferTypeCount -> 0");
        return;
    }
    const uint32_t codec = CodecFromProfileGuid(&pDesc->Guid);
    if (codec == EPI_VDEC_CODEC_VP9)       *pCount = 2u;
    else if (codec == EPI_VDEC_CODEC_H264) *pCount = 4u;
    else if (codec == EPI_VDEC_CODEC_HEVC) *pCount = 4u;
    EpiVkLogVerbose("GetVideoDecoderBufferTypeCount codec=0x%X -> %u", codec, *pCount);
}

static VOID APIENTRY VkGetVideoDecoderBufferInfo(D3D10DDI_HDEVICE hDev, const D3D11_1DDI_VIDEO_DECODER_DESC* pDesc, UINT idx,
                                                 D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO* pInfo)
{
    if (!pInfo) return;
    memset(pInfo, 0, sizeof(*pInfo));
    EpiVkDevice* d = Dev(hDev);
    if (!pDesc || !EnsureVideoBackendProbed(d)) return;
    const uint32_t codec = CodecFromProfileGuid(&pDesc->Guid);
    if (codec == EPI_VDEC_CODEC_VP9) {
        if (idx == 0u)      { pInfo->Type = D3D11_1DDI_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS; pInfo->Size = sizeof(EpiDxvaPicParamsVP9); }
        else if (idx == 1u) { pInfo->Type = D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM;          pInfo->Size = 2u * 1024u * 1024u; }
    } else if (codec == EPI_VDEC_CODEC_H264) {
        if (idx == 0u)      { pInfo->Type = D3D11_1DDI_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS;          pInfo->Size = sizeof(EpiDxvaPicParamsH264); }
        else if (idx == 1u) { pInfo->Type = D3D11_1DDI_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX; pInfo->Size = sizeof(EpiDxvaQmatrixH264); }
        else if (idx == 2u) { pInfo->Type = D3D11_1DDI_VIDEO_DECODER_BUFFER_SLICE_CONTROL;               pInfo->Size = 64u * 1024u; }
        else if (idx == 3u) { pInfo->Type = D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM;                   pInfo->Size = 2u * 1024u * 1024u; }
    } else if (codec == EPI_VDEC_CODEC_HEVC) {
        if (idx == 0u)      { pInfo->Type = D3D11_1DDI_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS;          pInfo->Size = sizeof(EpiDxvaPicParamsHEVC); }
        else if (idx == 1u) { pInfo->Type = D3D11_1DDI_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX; pInfo->Size = sizeof(EpiDxvaQmatrixHEVC); }
        else if (idx == 2u) { pInfo->Type = D3D11_1DDI_VIDEO_DECODER_BUFFER_SLICE_CONTROL;               pInfo->Size = 64u * 1024u; }
        else if (idx == 3u) { pInfo->Type = D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM;                   pInfo->Size = 2u * 1024u * 1024u; }
    }
    if (pInfo->Type != D3D11_1DDI_VIDEO_DECODER_BUFFER_UNKNOWN) {
        // Despite MSDN docs mentioning D3D11_1DDI_VIDEO_USAGE, d3d11.dll validates Usage as D3D10_DDI_RESOURCE_USAGE
        // and rejects DEFAULT (0) with E_UNEXPECTED because decoder buffers must be CPU-mappable (DYNAMIC=2 / STAGING=3).
        pInfo->Usage = D3D10_DDI_USAGE_DYNAMIC;
    }
    EpiVkLogVerbose("GetVideoDecoderBufferInfo codec=0x%X idx=%u -> type=%u size=%u usage=%u",
                    codec, idx, (UINT)pInfo->Type, pInfo->Size, pInfo->Usage);
}

static SIZE_T APIENTRY VkCalcPrivateVideoDecoderSize(D3D10DDI_HDEVICE, const D3D11_1DDIARG_CREATEVIDEODECODER* c)
{
    EpiVkLogVerbose("CalcPrivateVideoDecoderSize -> %zu (codec=%08lX %ux%u raw=%u)",
                    sizeof(EpiVkVideoDecoder),
                    c ? (unsigned long)c->Desc.Guid.Data1 : 0ul,
                    c ? c->Desc.SampleWidth : 0u, c ? c->Desc.SampleHeight : 0u,
                    c ? c->Config.ConfigBitstreamRaw : 0u);
    return sizeof(EpiVkVideoDecoder);
}

static HRESULT APIENTRY VkCreateVideoDecoder(D3D10DDI_HDEVICE hDev, const D3D11_1DDIARG_CREATEVIDEODECODER* c,
                                             D3D11_1DDI_HDECODE hDec, D3D11_1DDI_HRTDECODE)
{
    EpiVkLogVerbose("CreateVideoDecoder ENTER c=%p hDec=%p", c, hDec.pDrvPrivate);
    EpiVkDevice* d = Dev(hDev);
    if (!d || !c) {
        EpiVkLog("CreateVideoDecoder: invalid args d=%p c=%p", d, c);
        return E_INVALIDARG;
    }
    if (!EnsureVideoBackendProbed(d)) {
        EpiVkLog("CreateVideoDecoder: backend unavailable (enabled=%d probed=%d valid=%d mask=0x%X)",
                 (int)d->video.decodeEnabled, (int)d->video.decodeProbed,
                 (int)d->video.backend.IsValid(), d->video.backendCaps.codecMask);
        return E_FAIL;
    }
    if (c->Desc.OutputFormat != DXGI_FORMAT_NV12 || !IsProfileEnabled(d->video.backendCaps, &c->Desc.Guid)) {
        EpiVkLog("CreateVideoDecoder: unsupported fmt=%u or profile {%08lX-%04X-%04X-...} %ux%u (mask=0x%X)",
                 (UINT)c->Desc.OutputFormat, (unsigned long)c->Desc.Guid.Data1, c->Desc.Guid.Data2, c->Desc.Guid.Data3,
                 c->Desc.SampleWidth, c->Desc.SampleHeight, d->video.backendCaps.codecMask);
        return E_INVALIDARG;
    }
    const uint32_t codec = CodecFromProfileGuid(&c->Desc.Guid);
    if (c->Config.ConfigBitstreamRaw == 0u) {
        EpiVkLog("CreateVideoDecoder: ConfigBitstreamRaw==0 for codec=0x%X", codec);
        return E_INVALIDARG;
    }

    EpiVideoSessionDesc sd = {};
    sd.codec = codec;
    sd.outputFormat = EPI_VDEC_FMT_NV12;
    sd.width = c->Desc.SampleWidth;
    sd.height = c->Desc.SampleHeight;
    sd.dpbCount = std::max<uint32_t>(d->video.backendCaps.minDpbBuffers, 4u);
    sd.requestDecodeOrder = true;

    void* session = nullptr;
    EpiVideoSessionInfo sinfo = {};
    if (!d->video.backend.OpenSession(d->video.backend.ctx, &sd, &session, &sinfo)) {
        EpiVkLog("CreateVideoDecoder: OpenSession failed codec=0x%X %ux%u raw=%u",
                 codec, c->Desc.SampleWidth, c->Desc.SampleHeight, c->Config.ConfigBitstreamRaw);
        return E_FAIL;
    }

    EpiVkVideoDecoder* dec = new (hDec.pDrvPrivate) EpiVkVideoDecoder();
    dec->desc = c->Desc;
    dec->config = c->Config;
    dec->codec = codec;
    dec->session = session;
    dec->sessionInfo = sinfo;
    dec->lastVp9Width = c->Desc.SampleWidth;
    dec->lastVp9Height = c->Desc.SampleHeight;
    EpiVkLogVerbose("CreateVideoDecoder OK codec=0x%X %ux%u raw=%u decodeOrder=%d",
                    codec, c->Desc.SampleWidth, c->Desc.SampleHeight, c->Config.ConfigBitstreamRaw, (int)sinfo.decodeOrderActive);
    return S_OK;
}

static VOID APIENTRY VkDestroyVideoDecoder(D3D10DDI_HDEVICE hDev, D3D11_1DDI_HDECODE hDec)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkVideoDecoder* dec = static_cast<EpiVkVideoDecoder*>(hDec.pDrvPrivate);
    if (!dec || dec->magic != 0x44445645u) return;
    AcquireSRWLockExclusive(&dec->lock);
    if (dec->session && d && d->video.backend.CloseSession) {
        d->video.backend.CloseSession(d->video.backend.ctx, dec->session);
        dec->session = nullptr;
    }
    ReleaseSRWLockExclusive(&dec->lock);
    dec->~EpiVkVideoDecoder();
}

static HRESULT APIENTRY VkVideoDecoderExtension(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE, const D3D11_1DDIARG_VIDEODECODEREXTENSION*)
{
    return E_NOTIMPL;
}

static HRESULT APIENTRY VkVideoDecoderBeginFrame(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE hDec, const D3D11_1DDIARG_VIDEODECODERBEGINFRAME* pArg)
{
    EpiVkVideoDecoder* dec = static_cast<EpiVkVideoDecoder*>(hDec.pDrvPrivate);
    if (!dec || dec->magic != 0x44445645u || !pArg || !pArg->hOutputView.pDrvPrivate) return E_INVALIDARG;
    auto* ov = static_cast<EpiVkDecoderOutputView*>(pArg->hOutputView.pDrvPrivate);
    if (!ov->res || !ov->res->isNv12) return E_INVALIDARG;
    AcquireSRWLockExclusive(&dec->lock);
    dec->activeOutput = ov->res;
    dec->activeSlice = ov->firstArraySlice;
    dec->inFrame = true;
    dec->lastSubmitHadBs = false;
    dec->lastShowFrame = true;
    dec->lastReadyFrames = 0u;
    dec->hasH264Pic = false;
    dec->hasH264Qm = false;
    dec->h264Slices.clear();
    dec->hasHevcPic = false;
    dec->hasHevcQm = false;
    dec->hevcSlices.clear();
    ReleaseSRWLockExclusive(&dec->lock);
    return S_OK;
}

static const uint8_t* MapDecoderBufferCpu(EpiVkDevice* d, D3D10DDI_HRESOURCE hRes, UINT offset, UINT size)
{
    if (size == 0u) return nullptr;
    EpiVkResource* bufRes = Res(hRes);
    if (!bufRes || !bufRes->isBuffer || !bufRes->b.store.map) return nullptr;
    if (bufRes->b.lastWrite > d->completed) EnsureSerialDone(d, bufRes->b.lastWrite, "vdec buf");
    if (d->deviceLost) return nullptr;
    if (offset >= bufRes->b.store.bytes || size > bufRes->b.store.bytes - offset) return nullptr;
    return bufRes->b.store.map + offset;
}

struct EpiVkDecoderBufSlice {
    D3D10DDI_HRESOURCE hResource;
    D3D11_1DDI_VIDEO_DECODER_BUFFER_TYPE type;
    UINT offset;
    UINT size;
};

static HRESULT SubmitDecoderBuffersCommon(EpiVkDevice* d, D3D11_1DDI_HDECODE hDec, UINT count,
                                          const EpiVkDecoderBufSlice* slices)
{
    EpiVkVideoDecoder* dec = static_cast<EpiVkVideoDecoder*>(hDec.pDrvPrivate);
    if (!d || !dec || dec->magic != 0x44445645u || !dec->session) return E_INVALIDARG;
    if (!slices || count == 0u) return S_OK;

    AcquireSRWLockExclusive(&dec->lock);
    const uint8_t* bsPtr = nullptr;
    UINT bsSize = 0u;
    for (UINT i = 0u; i < count; ++i) {
        const auto& b = slices[i];
        const uint8_t* ptr = MapDecoderBufferCpu(d, b.hResource, b.offset, b.size);
        if (!ptr) continue;
        switch (b.type) {
        case D3D11_1DDI_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS:
            if (dec->codec == EPI_VDEC_CODEC_VP9 && b.size >= sizeof(EpiDxvaPicParamsVP9)) {
                EpiDxvaPicParamsVP9 vp9 = {};
                memcpy(&vp9, ptr, sizeof(vp9));
                dec->lastShowFrame = (vp9.show_frame != 0u);
                if (vp9.width && vp9.height) {
                    dec->lastVp9Width = vp9.width;
                    dec->lastVp9Height = vp9.height;
                }
            } else if (dec->codec == EPI_VDEC_CODEC_H264 && b.size >= sizeof(EpiDxvaPicParamsH264)) {
                memcpy(&dec->h264Pic, ptr, sizeof(dec->h264Pic));
                dec->hasH264Pic = true;
            } else if (dec->codec == EPI_VDEC_CODEC_HEVC && b.size >= sizeof(EpiDxvaPicParamsHEVC)) {
                memcpy(&dec->hevcPic, ptr, sizeof(dec->hevcPic));
                dec->hasHevcPic = true;
            }
            break;
        case D3D11_1DDI_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX:
            if (dec->codec == EPI_VDEC_CODEC_H264 && b.size >= sizeof(EpiDxvaQmatrixH264)) {
                memcpy(&dec->h264Qm, ptr, sizeof(dec->h264Qm));
                dec->hasH264Qm = true;
            } else if (dec->codec == EPI_VDEC_CODEC_HEVC && b.size >= sizeof(EpiDxvaQmatrixHEVC)) {
                memcpy(&dec->hevcQm, ptr, sizeof(dec->hevcQm));
                dec->hasHevcQm = true;
            }
            break;
        case D3D11_1DDI_VIDEO_DECODER_BUFFER_SLICE_CONTROL:
            if (dec->codec == EPI_VDEC_CODEC_H264 && b.size >= sizeof(EpiDxvaSliceH264Short)) {
                const size_t n = b.size / sizeof(EpiDxvaSliceH264Short);
                dec->h264Slices.resize(n);
                memcpy(dec->h264Slices.data(), ptr, n * sizeof(EpiDxvaSliceH264Short));
            } else if (dec->codec == EPI_VDEC_CODEC_HEVC && b.size >= sizeof(EpiDxvaSliceShort)) {
                const size_t n = b.size / sizeof(EpiDxvaSliceShort);
                dec->hevcSlices.resize(n);
                memcpy(dec->hevcSlices.data(), ptr, n * sizeof(EpiDxvaSliceShort));
            }
            break;
        case D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM:
            bsPtr = ptr;
            bsSize = b.size;
            break;
        default:
            break;
        }
    }

    HRESULT hr = S_OK;
    if (bsPtr && bsSize > 0u) {
        const uint64_t seq = ++dec->submitSeq;
        const uint64_t tag = (seq << 8) | (dec->activeSlice & 0xFFu);
        EpiVideoSubmitResult subRes = {};
        bool ok = false;
        if (dec->codec == EPI_VDEC_CODEC_VP9) {
            ok = d->video.backend.SubmitAccessUnit(d->video.backend.ctx, dec->session, bsPtr, bsSize,
                                                   seq * 16667ULL, tag, 0u, &subRes);
        } else if (dec->codec == EPI_VDEC_CODEC_H264) {
            const uint8_t* submitPtr = bsPtr;
            size_t submitSize = bsSize;
            if (dec->hasH264Pic && !dec->h264Slices.empty()) {
                if (dec->h264Asm.Assemble(dec->h264Pic, dec->hasH264Qm ? &dec->h264Qm : nullptr,
                                          dec->h264Slices.data(), dec->h264Slices.size(),
                                          bsPtr, bsSize, dec->desc.SampleWidth, dec->desc.SampleHeight,
                                          dec->auBuf)) {
                    submitPtr = dec->auBuf.data();
                    submitSize = dec->auBuf.size();
                }
            }
            ok = d->video.backend.SubmitAccessUnit(d->video.backend.ctx, dec->session, submitPtr, submitSize,
                                                   seq * 16667ULL, tag, 0u, &subRes);
        } else if (dec->codec == EPI_VDEC_CODEC_HEVC) {
            const uint8_t* submitPtr = bsPtr;
            size_t submitSize = bsSize;
            if (dec->hasHevcPic && !dec->hevcSlices.empty()) {
                if (dec->hevcAsm.Assemble(dec->hevcPic, dec->hasHevcQm ? &dec->hevcQm : nullptr,
                                          dec->hevcSlices.data(), dec->hevcSlices.size(),
                                          bsPtr, bsSize, dec->desc.SampleWidth, dec->desc.SampleHeight,
                                          dec->auBuf)) {
                    submitPtr = dec->auBuf.data();
                    submitSize = dec->auBuf.size();
                }
            }
            ok = d->video.backend.SubmitAccessUnit(d->video.backend.ctx, dec->session, submitPtr, submitSize,
                                                   seq * 16667ULL, tag, 0u, &subRes);
        }
        if (ok) {
            dec->lastSubmitHadBs = true;
            dec->lastReadyFrames = subRes.readyFrames;
        } else {
            hr = E_FAIL;
        }
    }
    ReleaseSRWLockExclusive(&dec->lock);
    return hr;
}

static HRESULT APIENTRY VkVideoDecoderSubmitBuffers(D3D10DDI_HDEVICE hDev, D3D11_1DDI_HDECODE hDec, UINT count,
                                                    const D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC* pBufs)
{
    if (!pBufs || count == 0u) return S_OK;
    std::vector<EpiVkDecoderBufSlice> tmp(count);
    for (UINT i = 0u; i < count; ++i) {
        tmp[i] = { pBufs[i].hResource, pBufs[i].BufferType, pBufs[i].DataOffset, pBufs[i].DataSize };
    }
    return SubmitDecoderBuffersCommon(Dev(hDev), hDec, count, tmp.data());
}

static HRESULT APIENTRY VkVideoDecoderSubmitBuffers1(D3D10DDI_HDEVICE hDev, D3D11_1DDI_HDECODE hDec, UINT count,
                                                     const D3DWDDM2_0DDI_VIDEO_DECODER_BUFFER_DESC1* pBufs)
{
    if (!pBufs || count == 0u) return S_OK;
    std::vector<EpiVkDecoderBufSlice> tmp(count);
    for (UINT i = 0u; i < count; ++i) {
        tmp[i] = { pBufs[i].hResource, pBufs[i].BufferType, pBufs[i].DataOffset, pBufs[i].DataSize };
    }
    return SubmitDecoderBuffersCommon(Dev(hDev), hDec, count, tmp.data());
}

static VOID APIENTRY VkVideoDecoderEndFrame(D3D10DDI_HDEVICE hDev, D3D11_1DDI_HDECODE hDec)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkVideoDecoder* dec = static_cast<EpiVkVideoDecoder*>(hDec.pDrvPrivate);
    if (!d || !dec || dec->magic != 0x44445645u || !dec->session) return;

    AcquireSRWLockExclusive(&dec->lock);
    const bool hadBs = dec->lastSubmitHadBs;
    const bool show = dec->lastShowFrame;
    const uint32_t ready = dec->lastReadyFrames;
    EpiVkResource* dst = dec->activeOutput;
    const UINT dstSlice = dec->activeSlice;
    dec->inFrame = false;
    dec->lastSubmitHadBs = false;

    if (hadBs && dst && dst->isNv12 && (show || ready > 0u)) {
        EpiVideoFrameOut frame = {};
        const uint32_t timeoutMs = (show || ready > 0u) ? 1000u : 0u;
        if (d->video.backend.DequeueFrame(d->video.backend.ctx, dec->session, &frame, timeoutMs)) {
            UploadTextureNv12Planes(d, dst, dstSlice, frame.yPlane, frame.yStride,
                                    frame.uvPlane, frame.uvStride, frame.width, frame.height);
        } else if (show) {
            EpiVkLogVerbose("VideoDecoderEndFrame: no frame dequeued for slice=%u", dstSlice);
        }
    }
    ReleaseSRWLockExclusive(&dec->lock);
}

static HRESULT APIENTRY VkVideoDecoderGetHandle(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE, HANDLE* pHandle)
{
    if (pHandle) *pHandle = nullptr;
    return E_NOTIMPL;
}

static HRESULT APIENTRY VkVideoDecoderEnableDownsampling(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE, D3DDDI_COLOR_SPACE_TYPE,
                                                         const D3D11_1DDI_VIDEO_DECODER_DESC*, D3DDDI_COLOR_SPACE_TYPE, UINT)
{
    return E_NOTIMPL;
}

static HRESULT APIENTRY VkVideoDecoderUpdateDownsampling(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE,
                                                         const D3D11_1DDI_VIDEO_DECODER_DESC*, D3DDDI_COLOR_SPACE_TYPE)
{
    return E_NOTIMPL;
}

static SIZE_T APIENTRY VkCalcPrivateVideoDecoderOutputViewSize(D3D10DDI_HDEVICE, const D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW*)
{
    return sizeof(EpiVkDecoderOutputView);
}

static HRESULT APIENTRY VkCreateVideoDecoderOutputView(D3D10DDI_HDEVICE, const D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW* c,
                                                       D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hView, D3D11_1DDI_HRTVIDEODECODEROUTPUTVIEW)
{
    if (!c) return E_INVALIDARG;
    EpiVkResource* r = Res(c->hDrvResource);
    if (!r || r->isBuffer || !r->b.img || c->FirstArraySlice >= r->arraySize || c->MipSlice >= r->mipLevels) {
        return E_INVALIDARG;
    }
    EpiVkDecoderOutputView* ov = new (hView.pDrvPrivate) EpiVkDecoderOutputView();
    ov->res = r;
    ov->profile = c->DecodeProfile;
    ov->mipSlice = c->MipSlice;
    ov->firstArraySlice = c->FirstArraySlice;
    ov->arraySize = std::max(1u, c->ArraySize);
    return S_OK;
}

static VOID APIENTRY VkDestroyVideoDecoderOutputView(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hView)
{
    EpiVkDecoderOutputView* ov = static_cast<EpiVkDecoderOutputView*>(hView.pDrvPrivate);
    if (ov) ov->~EpiVkDecoderOutputView();
}

// ---- Video Processor DDI ----

static SIZE_T APIENTRY VkCalcPrivateVideoProcessorEnumSize(D3D10DDI_HDEVICE, const D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM*)
{
    return sizeof(EpiVkVpEnum);
}

static HRESULT APIENTRY VkCreateVideoProcessorEnum(D3D10DDI_HDEVICE, const D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM* c,
                                                   D3D11_1DDI_HVIDEOPROCESSORENUM hEnum, D3D11_1DDI_HRTVIDEOPROCESSORENUM)
{
    if (!c || c->Desc.InputWidth == 0 || c->Desc.InputHeight == 0 || c->Desc.OutputWidth == 0 || c->Desc.OutputHeight == 0) {
        return E_INVALIDARG;
    }
    EpiVkVpEnum* e = new (hEnum.pDrvPrivate) EpiVkVpEnum();
    e->desc = c->Desc;
    return S_OK;
}

static VOID APIENTRY VkDestroyVideoProcessorEnum(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM hEnum)
{
    EpiVkVpEnum* e = static_cast<EpiVkVpEnum*>(hEnum.pDrvPrivate);
    if (e) e->~EpiVkVpEnum();
}

static VOID APIENTRY VkCheckVideoProcessorFormat(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM, DXGI_FORMAT fmt, UINT* pFlags)
{
    if (!pFlags) return;
    UINT flags = 0u;
    if (IsSupportedVpInputFormat(fmt)) flags |= D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT;
    if (IsSupportedVpOutputFormat(fmt)) flags |= D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT;
    *pFlags = flags;
}

static VOID APIENTRY VkCheckVideoProcessorFormatConversion(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM,
                                                           D3DWDDM2_0DDI_CHECK_VIDEO_PROCESSOR_FORMAT_CONVERSION* pConv)
{
    if (!pConv) return;
    pConv->Supported = (IsSupportedVpInputFormat(pConv->InputFormat) && IsSupportedVpOutputFormat(pConv->OutputFormat))
        ? TRUE : FALSE;
}

static VOID APIENTRY VkGetVideoProcessorCaps(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM, D3D11_1DDI_VIDEO_PROCESSOR_CAPS* pCaps)
{
    if (!pCaps) return;
    memset(pCaps, 0, sizeof(*pCaps));
    pCaps->DeviceCaps = D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS_RGB_RANGE_CONVERSION |
                        D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS_YCbCr_MATRIX_CONVERSION |
                        D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS_NOMINAL_RANGE;
    pCaps->FeatureCaps = D3D11_1DDI_VIDEO_PROCESSOR_FEATURE_CAPS_ALPHA_FILL |
                         D3D11_1DDI_VIDEO_PROCESSOR_FEATURE_CAPS_ROTATION |
                         D3D11_1DDI_VIDEO_PROCESSOR_FEATURE_CAPS_MIRROR |
                         D3D11_1DDI_VIDEO_PROCESSOR_FEATURE_CAPS_SHADER_USAGE;
    pCaps->RateConversionCapsCount = 1u;
    pCaps->MaxInputStreams = EPI_VK_VP_MAX_STREAMS;
    pCaps->MaxStreamStates = EPI_VK_VP_MAX_STREAMS;
}

static VOID APIENTRY VkGetVideoProcessorRateConversionCaps(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM, UINT,
                                                           D3D11_1DDI_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS* pCaps)
{
    if (!pCaps) return;
    memset(pCaps, 0, sizeof(*pCaps));
    pCaps->ConversionCaps = D3D11_1DDI_VIDEO_PROCESSOR_CONVERSION_CAPS_DEINTERLACE_BOB;
}

static VOID APIENTRY VkGetVideoProcessorCustomRate(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM, UINT, UINT,
                                                   D3D11_1DDI_VIDEO_PROCESSOR_CUSTOM_RATE* pRate)
{
    if (pRate) memset(pRate, 0, sizeof(*pRate));
}

static VOID APIENTRY VkGetVideoProcessorFilterRange(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM,
                                                    D3D11_1DDI_VIDEO_PROCESSOR_FILTER, D3D11_1DDI_VIDEO_PROCESSOR_FILTER_RANGE* pRange)
{
    if (pRange) memset(pRange, 0, sizeof(*pRange));
}

static SIZE_T APIENTRY VkCalcPrivateVideoProcessorSize(D3D10DDI_HDEVICE, const D3D11_1DDIARG_CREATEVIDEOPROCESSOR*)
{
    return sizeof(EpiVkVp);
}

static HRESULT APIENTRY VkCreateVideoProcessor(D3D10DDI_HDEVICE hDev, const D3D11_1DDIARG_CREATEVIDEOPROCESSOR* c,
                                               D3D11_1DDI_HVIDEOPROCESSOR hVp, D3D11_1DDI_HRTVIDEOPROCESSOR)
{
    EpiVkDevice* d = Dev(hDev);
    if (!c || !InitVideoObjects(d)) return E_FAIL;
    EpiVkVp* vp = new (hVp.pDrvPrivate) EpiVkVp();
    vp->vpEnum = static_cast<EpiVkVpEnum*>(c->hVideoProcessorEnum.pDrvPrivate);
    vp->rateIdx = c->RateConversionCapsIndex;
    return S_OK;
}

static VOID APIENTRY VkDestroyVideoProcessor(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hVp)
{
    EpiVkVp* vp = static_cast<EpiVkVp*>(hVp.pDrvPrivate);
    if (vp) vp->~EpiVkVp();
}

static VOID APIENTRY VkVpSetOutputTargetRect(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hVp, BOOL enable, const RECT* pRect)
{
    EpiVkVp* vp = static_cast<EpiVkVp*>(hVp.pDrvPrivate);
    if (!vp) return;
    vp->outTargetRectEnabled = enable && pRect != nullptr;
    if (vp->outTargetRectEnabled) vp->outTargetRect = *pRect;
}

static VOID APIENTRY VkVpSetOutputBackgroundColor(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hVp, BOOL isYcbcr,
                                                  const D3D11_1DDI_VIDEO_COLOR* pColor)
{
    EpiVkVp* vp = static_cast<EpiVkVp*>(hVp.pDrvPrivate);
    if (!vp || !pColor) return;
    vp->outBgEnabled = true;
    vp->outBgYcbcr = isYcbcr != FALSE;
    vp->outBgColor = *pColor;
}

static VOID APIENTRY VkVpSetOutputColorSpace(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hVp,
                                             const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE* pCs)
{
    EpiVkVp* vp = static_cast<EpiVkVp*>(hVp.pDrvPrivate);
    if (vp) ParseVpColorSpace(pCs, vp->outColorSpace);
}

static VOID APIENTRY VkVpSetOutputColorSpace1(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hVp, D3DDDI_COLOR_SPACE_TYPE cs)
{
    EpiVkVp* vp = static_cast<EpiVkVp*>(hVp.pDrvPrivate);
    if (vp) ParseColorSpace1(cs, vp->outColorSpace);
}

static VOID APIENTRY VkVpSetOutputAlphaFillMode(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hVp,
                                                D3D11_1DDI_VIDEO_PROCESSOR_ALPHA_FILL_MODE mode, UINT streamIdx)
{
    EpiVkVp* vp = static_cast<EpiVkVp*>(hVp.pDrvPrivate);
    if (!vp) return;
    vp->alphaFillMode = mode;
    vp->alphaFillStream = streamIdx;
}

static VOID APIENTRY VkVpSetOutputConstriction(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, BOOL, SIZE) {}
static VOID APIENTRY VkVpSetOutputStereoMode(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, BOOL) {}
static VOID APIENTRY VkVpSetOutputShaderUsage(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, BOOL) {}
static HRESULT APIENTRY VkVpSetOutputExtension(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, const GUID*, UINT, void*) { return E_NOTIMPL; }
static HRESULT APIENTRY VkVpGetOutputExtension(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, const GUID*, UINT, void*) { return E_NOTIMPL; }

static VOID APIENTRY VkVpSetStreamFrameFormat(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hVp, UINT idx, D3D11_1DDI_VIDEO_FRAME_FORMAT fmt)
{
    EpiVkVp* vp = static_cast<EpiVkVp*>(hVp.pDrvPrivate);
    if (vp && idx < EPI_VK_VP_MAX_STREAMS) vp->streams[idx].frameFormat = fmt;
}

static VOID APIENTRY VkVpSetStreamColorSpace(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hVp, UINT idx,
                                             const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE* pCs)
{
    EpiVkVp* vp = static_cast<EpiVkVp*>(hVp.pDrvPrivate);
    if (vp && idx < EPI_VK_VP_MAX_STREAMS) ParseVpColorSpace(pCs, vp->streams[idx].colorSpace);
}

static VOID APIENTRY VkVpSetStreamColorSpace1(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hVp, UINT idx, D3DDDI_COLOR_SPACE_TYPE cs)
{
    EpiVkVp* vp = static_cast<EpiVkVp*>(hVp.pDrvPrivate);
    if (vp && idx < EPI_VK_VP_MAX_STREAMS) ParseColorSpace1(cs, vp->streams[idx].colorSpace);
}

static VOID APIENTRY VkVpSetStreamOutputRate(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT,
                                             D3D11_1DDI_VIDEO_PROCESSOR_OUTPUT_RATE, BOOL, const DXGI_RATIONAL*) {}

static VOID APIENTRY VkVpSetStreamSourceRect(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hVp, UINT idx, BOOL enable, const RECT* pRect)
{
    EpiVkVp* vp = static_cast<EpiVkVp*>(hVp.pDrvPrivate);
    if (!vp || idx >= EPI_VK_VP_MAX_STREAMS) return;
    vp->streams[idx].srcRectEnabled = enable && pRect != nullptr;
    if (vp->streams[idx].srcRectEnabled) vp->streams[idx].srcRect = *pRect;
}

static VOID APIENTRY VkVpSetStreamDestRect(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hVp, UINT idx, BOOL enable, const RECT* pRect)
{
    EpiVkVp* vp = static_cast<EpiVkVp*>(hVp.pDrvPrivate);
    if (!vp || idx >= EPI_VK_VP_MAX_STREAMS) return;
    vp->streams[idx].dstRectEnabled = enable && pRect != nullptr;
    if (vp->streams[idx].dstRectEnabled) vp->streams[idx].dstRect = *pRect;
}

static VOID APIENTRY VkVpSetStreamAlpha(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hVp, UINT idx, BOOL enable, FLOAT alpha)
{
    EpiVkVp* vp = static_cast<EpiVkVp*>(hVp.pDrvPrivate);
    if (!vp || idx >= EPI_VK_VP_MAX_STREAMS) return;
    vp->streams[idx].alphaEnabled = enable != FALSE;
    vp->streams[idx].alpha = alpha;
}

static VOID APIENTRY VkVpSetStreamPalette(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, UINT, const UINT*) {}
static VOID APIENTRY VkVpSetStreamPixelAspectRatio(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, BOOL, const DXGI_RATIONAL*, const DXGI_RATIONAL*) {}
static VOID APIENTRY VkVpSetStreamLumaKey(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, BOOL, FLOAT, FLOAT) {}
static VOID APIENTRY VkVpSetStreamStereoFormat(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, BOOL,
                                                D3D11_1DDI_VIDEO_PROCESSOR_STEREO_FORMAT, BOOL, BOOL,
                                                D3D11_1DDI_VIDEO_PROCESSOR_STEREO_FLIP_MODE, int) {}
static VOID APIENTRY VkVpSetStreamAutoProcessingMode(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, BOOL) {}
static VOID APIENTRY VkVpSetStreamFilter(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, D3D11_1DDI_VIDEO_PROCESSOR_FILTER, BOOL, int) {}

static VOID APIENTRY VkVpSetStreamRotation(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hVp, UINT idx, BOOL enable,
                                           D3D11_1DDI_VIDEO_PROCESSOR_ROTATION rot)
{
    EpiVkVp* vp = static_cast<EpiVkVp*>(hVp.pDrvPrivate);
    if (!vp || idx >= EPI_VK_VP_MAX_STREAMS) return;
    vp->streams[idx].rotEnabled = enable != FALSE;
    vp->streams[idx].rot = rot;
}

static VOID APIENTRY VkVpSetStreamMirror(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hVp, UINT idx, BOOL enable, BOOL flipH, BOOL flipV)
{
    EpiVkVp* vp = static_cast<EpiVkVp*>(hVp.pDrvPrivate);
    if (!vp || idx >= EPI_VK_VP_MAX_STREAMS) return;
    vp->streams[idx].mirrorEnabled = enable != FALSE;
    vp->streams[idx].flipH = flipH != FALSE;
    vp->streams[idx].flipV = flipV != FALSE;
}

static HRESULT APIENTRY VkVpSetStreamExtension(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, const GUID*, UINT, void*) { return E_NOTIMPL; }
static HRESULT APIENTRY VkVpGetStreamExtension(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, const GUID*, UINT, void*) { return E_NOTIMPL; }

static HRESULT APIENTRY VkVpGetBehaviorHints(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, UINT, DXGI_FORMAT,
                                             UINT, const D3DWDDM2_0DDI_VIDEO_PROCESSOR_STREAM_BEHAVIOR_HINT*, UINT* pHints)
{
    if (pHints) *pHints = 0u;
    return S_OK;
}

static SIZE_T APIENTRY VkCalcPrivateVpInputViewSize(D3D10DDI_HDEVICE, const D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW*)
{
    return sizeof(EpiVkVpInputView);
}

static HRESULT APIENTRY VkCreateVpInputView(D3D10DDI_HDEVICE, const D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW* c,
                                            D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW hView, D3D11_1DDI_HRTVIDEOPROCESSORINPUTVIEW)
{
    if (!c) { EpiVkLog("CreateVpInputView: null args"); return E_INVALIDARG; }
    EpiVkResource* r = Res(c->hDrvResource);
    if (!r || r->isBuffer || !r->b.img || (r->isNv12 && !r->b.nv12UvImg) ||
        c->FirstArraySlice >= r->arraySize || c->MipSlice >= r->mipLevels) {
        EpiVkLog("CreateVpInputView rejected: r=%p buf=%d img=%p nv12=%d uv=%p mip=%u/%u slice=%u/%u fourcc=0x%X",
                 r, r ? (int)r->isBuffer : -1, r ? (void*)r->b.img : nullptr,
                 r ? (int)r->isNv12 : -1, r ? (void*)r->b.nv12UvImg : nullptr,
                 c->MipSlice, r ? r->mipLevels : 0u, c->FirstArraySlice, r ? r->arraySize : 0u, c->FourCC);
        return E_INVALIDARG;
    }
    EpiVkVpInputView* iv = new (hView.pDrvPrivate) EpiVkVpInputView();
    iv->res = r;
    iv->fourCc = c->FourCC;
    iv->mipSlice = c->MipSlice;
    iv->firstArraySlice = c->FirstArraySlice;
    iv->arraySize = std::max(1u, c->ArraySize);
    return S_OK;
}

static VOID APIENTRY VkDestroyVpInputView(D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW hView)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkVpInputView* iv = static_cast<EpiVkVpInputView*>(hView.pDrvPrivate);
    if (!iv) return;
    Discard(d, VK_OBJECT_TYPE_IMAGE_VIEW, iv->yView);
    Discard(d, VK_OBJECT_TYPE_IMAGE_VIEW, iv->uvView);
    iv->~EpiVkVpInputView();
}

static SIZE_T APIENTRY VkCalcPrivateVpOutputViewSize(D3D10DDI_HDEVICE, const D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW*)
{
    return sizeof(EpiVkVpOutputView);
}

static HRESULT APIENTRY VkCreateVpOutputView(D3D10DDI_HDEVICE, const D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW* c,
                                             D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW hView, D3D11_1DDI_HRTVIDEOPROCESSOROUTPUTVIEW)
{
    if (!c) { EpiVkLog("CreateVpOutputView: null args"); return E_INVALIDARG; }
    EpiVkResource* r = Res(c->hDrvResource);
    if (!r || r->isBuffer || r->isNv12 || !r->b.img ||
        c->FirstArraySlice >= r->arraySize || c->MipSlice >= r->mipLevels) {
        EpiVkLog("CreateVpOutputView rejected: r=%p buf=%d nv12=%d img=%p mip=%u/%u slice=%u/%u",
                 r, r ? (int)r->isBuffer : -1, r ? (int)r->isNv12 : -1, r ? (void*)r->b.img : nullptr,
                 c->MipSlice, r ? r->mipLevels : 0u, c->FirstArraySlice, r ? r->arraySize : 0u);
        return E_INVALIDARG;
    }
    EpiVkVpOutputView* ov = new (hView.pDrvPrivate) EpiVkVpOutputView();
    ov->res = r;
    ov->mipSlice = c->MipSlice;
    ov->firstArraySlice = c->FirstArraySlice;
    ov->arraySize = std::max(1u, c->ArraySize);
    return S_OK;
}

static VOID APIENTRY VkDestroyVpOutputView(D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW hView)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkVpOutputView* ov = static_cast<EpiVkVpOutputView*>(hView.pDrvPrivate);
    if (!ov) return;
    Discard(d, VK_OBJECT_TYPE_IMAGE_VIEW, ov->rtView);
    ov->~EpiVkVpOutputView();
}

static VOID APIENTRY VkVpInputViewReadAfterWriteHazard(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW, D3D10DDI_HRESOURCE) {}

static VkClearColorValue ResolveVpBgColor(const EpiVkVp* vp)
{
    VkClearColorValue cv = {};
    if (!vp->outBgEnabled) {
        cv.float32[3] = 1.0f;
        return cv;
    }
    if (vp->outBgYcbcr) {
        const EpiVkVideoMatrix mat = EpiVkBuildYuvToRgbMatrix(vp->outColorSpace.matrix, vp->outColorSpace.fullRangeYcbcr,
                                                              vp->outColorSpace.fullRangeRgb);
        EpiVkEvalYuvToRgb(mat, vp->outBgColor.YCbCr.Y, vp->outBgColor.YCbCr.Cb, vp->outBgColor.YCbCr.Cr, cv.float32);
        cv.float32[3] = vp->outBgColor.YCbCr.A;
    } else {
        cv.float32[0] = vp->outBgColor.RGBA.R;
        cv.float32[1] = vp->outBgColor.RGBA.G;
        cv.float32[2] = vp->outBgColor.RGBA.B;
        cv.float32[3] = vp->outBgColor.RGBA.A;
    }
    return cv;
}

static HRESULT APIENTRY VkVideoProcessorBlt(D3D10DDI_HDEVICE hDev, D3D11_1DDI_HVIDEOPROCESSOR hVp,
                                            D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW hOutView, UINT /*outputFrame*/,
                                            UINT streamCount, const D3D11_1DDI_VIDEO_PROCESSOR_STREAM* pStreams)
{
    EpiVkDevice* d = Dev(hDev);
    EpiVkVp* vp = static_cast<EpiVkVp*>(hVp.pDrvPrivate);
    EpiVkVpOutputView* ov = static_cast<EpiVkVpOutputView*>(hOutView.pDrvPrivate);
    if (!d || d->deviceLost) return D3DDDIERR_DEVICEREMOVED;
    if (!vp || !ov || !ov->res || !ov->res->b.img || !InitVideoObjects(d)) return E_INVALIDARG;

    EpiVkResource* dstRes = ov->res;
    const UINT outW = EpiVkMipDim(dstRes->width, ov->mipSlice);
    const UINT outH = EpiVkMipDim(dstRes->height, ov->mipSlice);
    const VkFormat dstFmt = dstRes->fmtInfo.vkFmt;

    VkRect2D clip = { { 0, 0 }, { outW, outH } };
    if (vp->outTargetRectEnabled) {
        const LONG l = std::max<LONG>(0, std::min<LONG>(vp->outTargetRect.left, (LONG)outW));
        const LONG t = std::max<LONG>(0, std::min<LONG>(vp->outTargetRect.top, (LONG)outH));
        const LONG r = std::max<LONG>(l, std::min<LONG>(vp->outTargetRect.right, (LONG)outW));
        const LONG b = std::max<LONG>(t, std::min<LONG>(vp->outTargetRect.bottom, (LONG)outH));
        clip = { { l, t }, { (uint32_t)(r - l), (uint32_t)(b - t) } };
    }
    const bool fullClip = (clip.offset.x == 0 && clip.offset.y == 0 &&
                           clip.extent.width == outW && clip.extent.height == outH);

    EndRendering(d);
    if (!EnsureImage(d, dstRes, vp->outBgEnabled && fullClip)) return d->deviceLost ? D3DDDIERR_DEVICEREMOVED : E_FAIL;
    VkImageView rtView = EnsureVpOutputView(d, ov);
    if (rtView == VK_NULL_HANDLE) return E_FAIL;

    const VkClearColorValue bg = ResolveVpBgColor(vp);
    bool cleared = false;
    UINT drawn = 0u;

    for (UINT i = 0u; i < streamCount && pStreams; ++i) {
        const D3D11_1DDI_VIDEO_PROCESSOR_STREAM& st = pStreams[i];
        if (!st.Enable || !st.hInputSurface.pDrvPrivate) continue;
        EpiVkVpInputView* iv = static_cast<EpiVkVpInputView*>(st.hInputSurface.pDrvPrivate);
        if (!iv->res || !iv->res->b.img || (iv->res->isNv12 && !iv->res->b.nv12UvImg)) continue;

        EpiVkResource* srcRes = iv->res;
        if (!EnsureImage(d, srcRes, false) || !EnsureVpInputViews(d, iv)) continue;

        const UINT sIdx = std::min<UINT>(i, EPI_VK_VP_MAX_STREAMS - 1u);
        const EpiVkVpStreamState& ss = vp->streams[sIdx];
        const UINT srcW = EpiVkMipDim(srcRes->width, iv->mipSlice);
        const UINT srcH = EpiVkMipDim(srcRes->height, iv->mipSlice);

        RECT sr = { 0, 0, (LONG)srcW, (LONG)srcH };
        if (ss.srcRectEnabled) {
            sr.left = std::max<LONG>(0, std::min<LONG>(ss.srcRect.left, (LONG)srcW));
            sr.top = std::max<LONG>(0, std::min<LONG>(ss.srcRect.top, (LONG)srcH));
            sr.right = std::max<LONG>(sr.left, std::min<LONG>(ss.srcRect.right, (LONG)srcW));
            sr.bottom = std::max<LONG>(sr.top, std::min<LONG>(ss.srcRect.bottom, (LONG)srcH));
        }
        if (sr.right <= sr.left || sr.bottom <= sr.top) continue;

        RECT dr = { 0, 0, (LONG)outW, (LONG)outH };
        if (ss.dstRectEnabled) dr = ss.dstRect;
        if (dr.right <= dr.left || dr.bottom <= dr.top) continue;

        const bool isRgb = !srcRes->isNv12;
        const bool useBlend = (drawn > 0u || vp->outBgEnabled) && (ss.alphaEnabled || isRgb);
        VkPipeline pipe = GetVideoPipeline(d, dstFmt, useBlend);
        if (pipe == VK_NULL_HANDLE) return E_FAIL;

        EpiVkVpCbData cb = {};
        cb.dstRect[0] = (float)dr.left / (float)outW * 2.0f - 1.0f;
        cb.dstRect[1] = 1.0f - (float)dr.top / (float)outH * 2.0f;
        cb.dstRect[2] = (float)dr.right / (float)outW * 2.0f - 1.0f;
        cb.dstRect[3] = 1.0f - (float)dr.bottom / (float)outH * 2.0f;

        if (sr.left == 0 && sr.top == 0 && sr.right == (LONG)srcW && sr.bottom == (LONG)srcH) {
            cb.srcUvRect[0] = 0.0f; cb.srcUvRect[1] = 0.0f;
            cb.srcUvRect[2] = 1.0f; cb.srcUvRect[3] = 1.0f;
        } else {
            cb.srcUvRect[0] = ((float)sr.left + 0.5f) / (float)srcW;
            cb.srcUvRect[1] = ((float)sr.top + 0.5f) / (float)srcH;
            cb.srcUvRect[2] = ((float)sr.right - 0.5f) / (float)srcW;
            cb.srcUvRect[3] = ((float)sr.bottom - 0.5f) / (float)srcH;
        }

        const EpiVkVideoMatrix mat = EpiVkBuildYuvToRgbMatrix(ss.colorSpace.matrix, ss.colorSpace.fullRangeYcbcr,
                                                              vp->outColorSpace.fullRangeRgb);
        memcpy(cb.rowR, mat.rowR, sizeof(cb.rowR));
        memcpy(cb.rowG, mat.rowG, sizeof(cb.rowG));
        memcpy(cb.rowB, mat.rowB, sizeof(cb.rowB));
        cb.misc[0] = isRgb ? 1.0f : 0.0f;
        cb.misc[1] = ss.alphaEnabled ? ss.alpha : 1.0f;
        cb.misc[2] = (dstRes->fmtInfo.isX8 || vp->alphaFillMode == D3D11_1DDI_VIDEO_PROCESSOR_ALPHA_FILL_MODE_OPAQUE) ? 1.0f : 0.0f;
        cb.misc[3] = ss.rotEnabled ? (float)(UINT)ss.rot : 0.0f;
        cb.flip[0] = (ss.mirrorEnabled && ss.flipH) ? 1.0f : 0.0f;
        cb.flip[1] = (ss.mirrorEnabled && ss.flipV) ? 1.0f : 0.0f;
        cb.flip[2] = isRgb ? 0.0f : mat.outRgbScale;
        cb.flip[3] = isRgb ? 0.0f : mat.outRgbBias;

        if (!EnsureCmd(d)) return d->deviceLost ? D3DDDIERR_DEVICEREMOVED : E_FAIL;
        VkDescriptorSet set = AllocateSet(d, d->video.dsl);
        if (set == VK_NULL_HANDLE) {
            if (!SubmitAsync(d, "vp descriptors")) return d->deviceLost ? D3DDDIERR_DEVICEREMOVED : E_FAIL;
            if (!EnsureCmd(d)) return d->deviceLost ? D3DDDIERR_DEVICEREMOVED : E_FAIL;
            set = AllocateSet(d, d->video.dsl);
            if (set == VK_NULL_HANDLE) return E_OUTOFMEMORY;
        }

        uint64_t cbOff = 0;
        uint8_t* cbPtr = RingAlloc(d, sizeof(cb), 256u, &cbOff);
        if (!cbPtr) return d->deviceLost ? D3DDDIERR_DEVICEREMOVED : E_OUTOFMEMORY;
        memcpy(cbPtr, &cb, sizeof(cb));
        WriteVpDescriptorSet(d, set, cbOff, iv->yView, iv->uvView);

        if (EpiVkNeedsBarrier(srcRes->b.use, d->epoch, false) || EpiVkNeedsBarrier(dstRes->b.use, d->epoch, true)) {
            Barrier(d);
            if (!d->cmdRecording) return d->deviceLost ? D3DDDIERR_DEVICEREMOVED : E_FAIL;
        }
        Touch(d, srcRes->b, false);
        Touch(d, dstRes->b, true);
        ImageWritten(dstRes);

        VkRenderingAttachmentInfo att = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
        att.imageView = rtView;
        att.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        if (vp->outBgEnabled && !cleared && fullClip) {
            att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            att.clearValue.color = bg;
            cleared = true;
        } else {
            att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        }
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;

        VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
        ri.renderArea.extent = { outW, outH };
        ri.layerCount = 1u;
        ri.colorAttachmentCount = 1u;
        ri.pColorAttachments = &att;
        d->vk.CmdBeginRendering(d->cmd, &ri);

        // If a target sub-rect was requested with background color, clear inside the clip rect before drawing stream 0.
        if (vp->outBgEnabled && !cleared && clip.extent.width > 0 && clip.extent.height > 0) {
            VkClearAttachment ca = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, {} };
            ca.clearValue.color = bg;
            VkClearRect cr = { clip, 0u, 1u };
            d->vk.CmdClearAttachments(d->cmd, 1u, &ca, 1u, &cr);
            cleared = true;
        }

        const VkViewport vkVp = { 0.0f, (float)outH, (float)outW, -(float)outH, 0.0f, 1.0f };
        d->vk.CmdBindPipeline(d->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        d->vk.CmdBindDescriptorSets(d->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, d->video.layout, 0u, 1u, &set, 0u, nullptr);
        d->vk.CmdSetViewport(d->cmd, 0u, 1u, &vkVp);
        d->vk.CmdSetScissor(d->cmd, 0u, 1u, &clip);
        d->vk.CmdDraw(d->cmd, 4u, 1u, 0u, 0u);
        d->vk.CmdEndRendering(d->cmd);
        ++drawn;
    }

    if (vp->outBgEnabled && !cleared && clip.extent.width > 0 && clip.extent.height > 0) {
        if (!BeginTransfer(d, &dstRes->b.use, nullptr)) return d->deviceLost ? D3DDDIERR_DEVICEREMOVED : E_FAIL;
        Touch(d, dstRes->b, true);
        ImageWritten(dstRes);
        VkRenderingAttachmentInfo att = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
        att.imageView = rtView;
        att.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        att.loadOp = fullClip ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        att.clearValue.color = bg;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
        ri.renderArea.extent = { outW, outH };
        ri.layerCount = 1u;
        ri.colorAttachmentCount = 1u;
        ri.pColorAttachments = &att;
        d->vk.CmdBeginRendering(d->cmd, &ri);
        if (!fullClip) {
            VkClearAttachment ca = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, {} };
            ca.clearValue.color = bg;
            VkClearRect cr = { clip, 0u, 1u };
            d->vk.CmdClearAttachments(d->cmd, 1u, &ca, 1u, &cr);
        }
        d->vk.CmdEndRendering(d->cmd);
    }

    // Internal render pass modified bound pipeline, descriptors, viewport, and scissor.
    d->boundPipe = nullptr;
    d->boundCompute = nullptr;
    d->dirty |= EpiVkDirtyAll;
    ++d->cntVpBlts;
    return S_OK;
}

// ---- Video capabilities & Crypto/Auth stubs ----

static VOID APIENTRY VkQueryVideoCapabilities(D3D10DDI_HDEVICE hDev, D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY query,
                                              UINT dataSize, VOID* pData)
{
    if (!pData) return;
    EpiVkDevice* d = Dev(hDev);
    switch (query) {
    case D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_CAPS:
        if (dataSize >= sizeof(D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_CAPS)) {
            auto* q = static_cast<D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_CAPS*>(pData);
            const bool ok = EnsureVideoBackendProbed(d) &&
                            IsProfileEnabled(d->video.backendCaps, &q->DecodeProfile) &&
                            q->SampleWidth <= d->video.backendCaps.maxWidth &&
                            q->SampleHeight <= d->video.backendCaps.maxHeight &&
                            q->pCryptoType == nullptr;
            q->Caps = ok ? 0u : D3DWDDM2_0DDI_VIDEO_DECODER_CAP_UNSUPPORTED;
            EpiVkLogVerbose("QueryVideoCapabilities(DECODER_CAPS) {%08lX} %ux%u crypto=%p -> 0x%X",
                            (unsigned long)q->DecodeProfile.Data1, q->SampleWidth, q->SampleHeight, q->pCryptoType, q->Caps);
        }
        break;
    case D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_DOWNSAMPLING:
        if (dataSize >= sizeof(D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLING)) {
            auto* q = static_cast<D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLING*>(pData);
            q->Supported = FALSE;
            q->RealTime = FALSE;
        }
        break;
    case D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT:
        if (dataSize >= sizeof(D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT)) {
            static_cast<D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT*>(pData)->Supported = FALSE;
        }
        break;
    default:
        break;
    }
}

static HRESULT APIENTRY VkGetContentProtectionCaps(D3D10DDI_HDEVICE, const GUID*, const GUID*,
                                                   D3D11_1DDI_VIDEO_CONTENT_PROTECTION_CAPS* pCaps)
{
    if (pCaps) {
        memset(pCaps, 0, sizeof(*pCaps));
        pCaps->Caps = D3D11_1DDI_CONTENT_PROTECTION_CAPS_SOFTWARE;
    }
    return S_OK;
}

static HRESULT APIENTRY VkGetCryptoKeyExchangeType(D3D10DDI_HDEVICE, const GUID*, const GUID*, UINT, GUID*)
{
    return E_NOTIMPL;
}

static VOID APIENTRY VkGetCryptoSessionPrivateDataSize(D3D10DDI_HDEVICE, const GUID*, const GUID*, const GUID*,
                                                      UINT* pInSize, UINT* pOutSize)
{
    if (pInSize) *pInSize = 0u;
    if (pOutSize) *pOutSize = 0u;
}

static VOID APIENTRY VkCheckCryptoSessionStatus(D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION,
                                                D3DWDDM2_0DDI_CRYPTO_SESSION_STATUS* pStatus)
{
    if (pStatus) *pStatus = D3DWDDM2_0DDI_CRYPTO_SESSION_STATUS_OK;
}

static VOID APIENTRY VkDestroyCryptoSessionStub(D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION) {}
static VOID APIENTRY VkGetCertificateSizeStub(D3D10DDI_HDEVICE, const D3D11_1DDI_CERTIFICATE_INFO*, UINT* pSize) { if (pSize) *pSize = 0u; }
static VOID APIENTRY VkGetCertificateStub(D3D10DDI_HDEVICE, const D3D11_1DDI_CERTIFICATE_INFO*, UINT, BYTE*) {}
static VOID APIENTRY VkEncryptionBltStub(D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION, D3D10DDI_HRESOURCE, D3D10DDI_HRESOURCE, UINT, const VOID*) {}
static VOID APIENTRY VkDecryptionBltStub(D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION, D3D10DDI_HRESOURCE, D3D10DDI_HRESOURCE, const D3D11_1DDI_ENCRYPTED_BLOCK_INFO*, UINT, const VOID*, UINT, const VOID*) {}
static VOID APIENTRY VkStartSessionKeyRefreshStub(D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION, UINT, VOID*) {}
static VOID APIENTRY VkFinishSessionKeyRefreshStub(D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION) {}
static VOID APIENTRY VkGetEncryptionBltKeyStub(D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION, UINT, VOID*) {}
static VOID APIENTRY VkDestroyAuthChannelStub(D3D10DDI_HDEVICE, D3D11_1DDI_HAUTHCHANNEL) {}
static VOID APIENTRY VkGetCaptureHandleStub(D3D10DDI_HDEVICE, D3D11_1DDI_GETCAPTUREHANDLEDATA* p)
{
    if (p) { p->hAllocation = 0u; p->DataOffset = 0u; p->DataSize = 0u; }
}

// ---- Function table fill & RetrieveSubObject ----

template <typename T>
static void FillVideoBaseFuncs(T* f)
{
    FillTable(f, &EpiVkStubVoid);

    // Decoder
    f->pfnGetVideoDecoderProfileCount = VkGetVideoDecoderProfileCount;
    f->pfnGetVideoDecoderProfile = VkGetVideoDecoderProfile;
    f->pfnCheckVideoDecoderFormat = VkCheckVideoDecoderFormat;
    f->pfnGetVideoDecoderConfigCount = VkGetVideoDecoderConfigCount;
    f->pfnGetVideoDecoderConfig = VkGetVideoDecoderConfig;
    f->pfnGetVideoDecoderBufferTypeCount = VkGetVideoDecoderBufferTypeCount;
    f->pfnGetVideoDecoderBufferInfo = VkGetVideoDecoderBufferInfo;
    f->pfnCalcPrivateVideoDecoderSize = VkCalcPrivateVideoDecoderSize;
    f->pfnCreateVideoDecoder = VkCreateVideoDecoder;
    f->pfnDestroyVideoDecoder = VkDestroyVideoDecoder;
    f->pfnVideoDecoderExtension = VkVideoDecoderExtension;
    f->pfnVideoDecoderBeginFrame = VkVideoDecoderBeginFrame;
    f->pfnVideoDecoderEndFrame = VkVideoDecoderEndFrame;
    f->pfnVideoDecoderSubmitBuffers = VkVideoDecoderSubmitBuffers;
    f->pfnCalcPrivateVideoDecoderOutputViewSize = VkCalcPrivateVideoDecoderOutputViewSize;
    f->pfnCreateVideoDecoderOutputView = VkCreateVideoDecoderOutputView;
    f->pfnDestroyVideoDecoderOutputView = VkDestroyVideoDecoderOutputView;
    f->pfnVideoDecoderGetHandle = VkVideoDecoderGetHandle;

    // Video Processor
    f->pfnCalcPrivateVideoProcessorEnumSize = VkCalcPrivateVideoProcessorEnumSize;
    f->pfnCreateVideoProcessorEnum = VkCreateVideoProcessorEnum;
    f->pfnDestroyVideoProcessorEnum = VkDestroyVideoProcessorEnum;
    f->pfnCheckVideoProcessorFormat = VkCheckVideoProcessorFormat;
    f->pfnGetVideoProcessorCaps = VkGetVideoProcessorCaps;
    f->pfnGetVideoProcessorRateConversionCaps = VkGetVideoProcessorRateConversionCaps;
    f->pfnGetVideoProcessorCustomRate = VkGetVideoProcessorCustomRate;
    f->pfnGetVideoProcessorFilterRange = VkGetVideoProcessorFilterRange;
    f->pfnCalcPrivateVideoProcessorSize = VkCalcPrivateVideoProcessorSize;
    f->pfnCreateVideoProcessor = VkCreateVideoProcessor;
    f->pfnDestroyVideoProcessor = VkDestroyVideoProcessor;
    f->pfnVideoProcessorSetOutputTargetRect = VkVpSetOutputTargetRect;
    f->pfnVideoProcessorSetOutputBackgroundColor = VkVpSetOutputBackgroundColor;
    f->pfnVideoProcessorSetOutputColorSpace = VkVpSetOutputColorSpace;
    f->pfnVideoProcessorSetOutputAlphaFillMode = VkVpSetOutputAlphaFillMode;
    f->pfnVideoProcessorSetOutputConstriction = VkVpSetOutputConstriction;
    f->pfnVideoProcessorSetOutputStereoMode = VkVpSetOutputStereoMode;
    f->pfnVideoProcessorSetOutputExtension = VkVpSetOutputExtension;
    f->pfnVideoProcessorGetOutputExtension = VkVpGetOutputExtension;
    f->pfnVideoProcessorSetStreamFrameFormat = VkVpSetStreamFrameFormat;
    f->pfnVideoProcessorSetStreamColorSpace = VkVpSetStreamColorSpace;
    f->pfnVideoProcessorSetStreamOutputRate = VkVpSetStreamOutputRate;
    f->pfnVideoProcessorSetStreamSourceRect = VkVpSetStreamSourceRect;
    f->pfnVideoProcessorSetStreamDestRect = VkVpSetStreamDestRect;
    f->pfnVideoProcessorSetStreamAlpha = VkVpSetStreamAlpha;
    f->pfnVideoProcessorSetStreamPalette = VkVpSetStreamPalette;
    f->pfnVideoProcessorSetStreamPixelAspectRatio = VkVpSetStreamPixelAspectRatio;
    f->pfnVideoProcessorSetStreamLumaKey = VkVpSetStreamLumaKey;
    f->pfnVideoProcessorSetStreamStereoFormat = VkVpSetStreamStereoFormat;
    f->pfnVideoProcessorSetStreamAutoProcessingMode = VkVpSetStreamAutoProcessingMode;
    f->pfnVideoProcessorSetStreamFilter = VkVpSetStreamFilter;
    f->pfnVideoProcessorSetStreamExtension = VkVpSetStreamExtension;
    f->pfnVideoProcessorGetStreamExtension = VkVpGetStreamExtension;
    f->pfnVideoProcessorSetStreamRotation = VkVpSetStreamRotation;
    f->pfnVideoProcessorBlt = VkVideoProcessorBlt;
    f->pfnCalcPrivateVideoProcessorInputViewSize = VkCalcPrivateVpInputViewSize;
    f->pfnCreateVideoProcessorInputView = VkCreateVpInputView;
    f->pfnDestroyVideoProcessorInputView = VkDestroyVpInputView;
    f->pfnCalcPrivateVideoProcessorOutputViewSize = VkCalcPrivateVpOutputViewSize;
    f->pfnCreateVideoProcessorOutputView = VkCreateVpOutputView;
    f->pfnDestroyVideoProcessorOutputView = VkDestroyVpOutputView;
    f->pfnVideoProcessorInputViewReadAfterWriteHazard = VkVpInputViewReadAfterWriteHazard;

    // Crypto / Auth stubs (no HW DRM)
    f->pfnGetContentProtectionCaps = VkGetContentProtectionCaps;
    f->pfnGetCryptoKeyExchangeType = VkGetCryptoKeyExchangeType;
    f->pfnCalcPrivateCryptoSessionSize = reinterpret_cast<PFND3D11_1DDI_CALCPRIVATECRYPTOSESSIONSIZE>(&EpiVkStubSize);
    f->pfnCreateCryptoSession = reinterpret_cast<PFND3D11_1DDI_CREATECRYPTOSESSION>(&EpiVkStubNotImpl);
    f->pfnDestroyCryptoSession = VkDestroyCryptoSessionStub;
    f->pfnGetCertificateSize = VkGetCertificateSizeStub;
    f->pfnGetCertificate = VkGetCertificateStub;
    f->pfnNegotiateCryptoSessionKeyExchange = reinterpret_cast<PFND3D11_1DDI_NEGOTIATECRYPTOSESSIONKEYESCHANGE>(&EpiVkStubNotImpl);
    f->pfnEncryptionBlt = VkEncryptionBltStub;
    f->pfnDecryptionBlt = VkDecryptionBltStub;
    f->pfnStartSessionKeyRefresh = VkStartSessionKeyRefreshStub;
    f->pfnFinishSessionKeyRefresh = VkFinishSessionKeyRefreshStub;
    f->pfnGetEncryptionBltKey = VkGetEncryptionBltKeyStub;
    f->pfnCalcPrivateAuthenticatedChannelSize = reinterpret_cast<PFND3D11_1DDI_CALCPRIVATEAUTHENTICATEDCHANNELSIZE>(&EpiVkStubSize);
    f->pfnCreateAuthenticatedChannel = reinterpret_cast<PFND3D11_1DDI_CREATEAUTHENTICATEDCHANNEL>(&EpiVkStubNotImpl);
    f->pfnDestroyAuthenticatedChannel = VkDestroyAuthChannelStub;
    f->pfnNegotiateAuthenticatedChannelKeyExchange = reinterpret_cast<PFND3D11_1DDI_NEGOTIATEAUTHENTICATEDCHANNELKEYEXCHANGE>(&EpiVkStubNotImpl);
    f->pfnQueryAuthenticatedChannel = reinterpret_cast<PFND3D11_1DDI_QUERYAUTHENTICATEDCHANNEL>(&EpiVkStubNotImpl);
    f->pfnConfigureAuthenticatedChannel = reinterpret_cast<PFND3D11_1DDI_CONFIGUREAUTHENTICATEDCHANNEL>(&EpiVkStubNotImpl);
    f->pfnCryptoSessionGetHandle = reinterpret_cast<PFND3D11_1DDI_CRYPTOSESSIONGETHANDLE>(&EpiVkStubNotImpl);
    f->pfnGetCaptureHandle = VkGetCaptureHandleStub;
}

static void FillVideoFuncs11_1(D3D11_1DDI_VIDEODEVICEFUNCS* f)
{
    FillVideoBaseFuncs(f);
}

static void FillVideoFuncs20(D3DWDDM2_0DDI_VIDEODEVICEFUNCS* f)
{
    FillVideoBaseFuncs(f);
    f->pfnGetDataForNewHardwareKey = reinterpret_cast<PFND3DWDDM2_0DDI_GETDATAFORNEWHARDWAREKEY>(&EpiVkStubNotImpl);
    f->pfnCheckCryptoSessionStatus = VkCheckCryptoSessionStatus;
    f->pfnVideoDecoderSubmitBuffers1 = VkVideoDecoderSubmitBuffers1;
    f->pfnQueryVideoCapabilities = VkQueryVideoCapabilities;
    f->pfnCheckVideoProcessorFormatConversion = VkCheckVideoProcessorFormatConversion;
    f->pfnVideoDecoderEnableDownsampling = VkVideoDecoderEnableDownsampling;
    f->pfnVideoDecoderUpdateDownsampling = VkVideoDecoderUpdateDownsampling;
    f->pfnVideoProcessorSetStreamMirror = VkVpSetStreamMirror;
    f->pfnVideoProcessorSetOutputColorSpace1 = VkVpSetOutputColorSpace1;
    f->pfnVideoProcessorSetStreamColorSpace1 = VkVpSetStreamColorSpace1;
    f->pfnVideoProcessorSetOutputShaderUsage = VkVpSetOutputShaderUsage;
    f->pfnVideoProcessorGetBehaviorHints = VkVpGetBehaviorHints;
    f->pfnGetCryptoSessionPrivateDataSize = VkGetCryptoSessionPrivateDataSize;
}

static HRESULT APIENTRY VkRetrieveSubObject(D3D10DDI_HDEVICE /*hDev*/, UINT32 subDeviceID,
                                            SIZE_T paramSize, void* pParams,
                                            SIZE_T /*outputParamSize*/, void* /*pOutputParamsBuffer*/)
{
    EpiVkLogVerbose("RetrieveSubObject id=%u paramSize=%zu", subDeviceID, paramSize);
    if (subDeviceID == D3D11_1DDI_VIDEO_FUNCTIONS) {
        if (!pParams || paramSize < sizeof(D3D11_1DDI_VIDEO_INPUT)) return E_INVALIDARG;
        auto* in = static_cast<D3D11_1DDI_VIDEO_INPUT*>(pParams);
        if (!in->p11VideoDeviceFuncs) return E_INVALIDARG;
        FillVideoFuncs11_1(in->p11VideoDeviceFuncs);
        return S_OK;
    }
    if (subDeviceID == D3DWDDM2_0DDI_VIDEO_FUNCTIONS) {
        if (!pParams || paramSize < sizeof(D3DWDDM2_0DDI_VIDEO_INPUT)) return E_INVALIDARG;
        auto* in = static_cast<D3DWDDM2_0DDI_VIDEO_INPUT*>(pParams);
        if (!in->pWDDM2_0VideoDeviceFuncs) return E_INVALIDARG;
        FillVideoFuncs20(in->pWDDM2_0VideoDeviceFuncs);
        return S_OK;
    }
    return E_NOINTERFACE;
}
