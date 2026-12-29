// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D12 UMD (epiumd12_vk.dll) - DXIL/DXBC -> SPIR-V compiler wrapper via dxil-spirv.
// Uses Vulkan 1.1+ negative viewport height (VK_KHR_maintenance1 core) so shaders require no Y-flip.
#pragma once

#include "epiumd12_vk_rs.h"
#include <dxil_spirv_c.h>

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include <string>
#include <unordered_map>
#include <vector>

struct EpiVk12DxilOptions {
    bool scalarBlockLayout = true;
    bool demoteToHelper = true;
    bool typedUavReadWithoutFormat = false;
    uint32_t ssboAlignment = 1u;
};

struct EpiVk12RawSigElem {
    uint32_t systemValue = 0;
    uint32_t regIndex = 0;
    uint8_t mask = 0xF;
    uint8_t stream = 0;
    uint32_t componentType = 3; // float32
    uint32_t minPrecision = 0;
};

struct EpiVk12RawIoSigs {
    std::vector<EpiVk12RawSigElem> inputs;
    std::vector<EpiVk12RawSigElem> outputs;
};

struct EpiVk12CompiledSpv {
    std::vector<uint32_t> words;
    std::string entryPoint;
    EpiVk12ShaderStage stage = EpiVk12ShaderStage::Unknown;
    uint32_t workgroupSize[3] = { 0, 0, 0 };
    std::string logMessages;
};

namespace epi_dxil_detail {

struct AllocatorGuard {
    AllocatorGuard() { dxil_spv_begin_thread_allocator_context(); }
    ~AllocatorGuard() { dxil_spv_end_thread_allocator_context(); }
    AllocatorGuard(const AllocatorGuard&) = delete;
    AllocatorGuard& operator=(const AllocatorGuard&) = delete;
};

static inline void LogCallback(void* userdata, dxil_spv_log_level level, const char* msg)
{
    if (!userdata || !msg) return;
    auto* logStr = static_cast<std::string*>(userdata);
    if (logStr->size() > 4096u) return;
    const char* tag = (level == DXIL_SPV_LOG_LEVEL_ERROR) ? "[E] "
                    : (level == DXIL_SPV_LOG_LEVEL_WARN)  ? "[W] "
                                                          : "[D] ";
    logStr->append(tag);
    logStr->append(msg);
    if (logStr->empty() || logStr->back() != '\n') logStr->push_back('\n');
}

static inline uint32_t ClassifySubSlot(dxil_spv_resource_kind kind, dxil_spv_vulkan_descriptor_type& outDescType)
{
    switch (kind) {
    case DXIL_SPV_RESOURCE_KIND_RAW_BUFFER:
    case DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER:
        outDescType = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO;
        return 1u;
    case DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER:
    case DXIL_SPV_RESOURCE_KIND_TBUFFER:
        outDescType = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_TEXEL_BUFFER;
        return 2u;
    default:
        outDescType = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
        return 0u;
    }
}

static inline dxil_spv_bool CbvRemapper(
    void* userdata, const dxil_spv_d3d_binding* d3d, dxil_spv_cbv_vulkan_binding* vk)
{
    if (!d3d || !vk) return DXIL_SPV_FALSE;
    memset(vk, 0, sizeof(*vk));
    const auto* plan = static_cast<const EpiVk12RsPlan*>(userdata);
    if (!plan) return DXIL_SPV_FALSE;

    bool isPush = false;
    uint32_t pushWordOff = 0, set = 0, binding = 0;
    const auto stage = static_cast<EpiVk12ShaderStage>(d3d->stage);
    if (!plan->FindCbv(stage, d3d->register_space, d3d->register_index, d3d->range_size,
                       isPush, pushWordOff, set, binding)) {
        return DXIL_SPV_FALSE;
    }
    if (isPush) {
        vk->push_constant = DXIL_SPV_TRUE;
        vk->vulkan.push_constant.offset_in_words = pushWordOff;
    } else {
        vk->push_constant = DXIL_SPV_FALSE;
        vk->vulkan.uniform_binding.set = set;
        vk->vulkan.uniform_binding.binding = binding;
        vk->vulkan.uniform_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_UBO;
    }
    return DXIL_SPV_TRUE;
}

static inline dxil_spv_bool SrvRemapper(
    void* userdata, const dxil_spv_d3d_binding* d3d, dxil_spv_srv_vulkan_binding* vk)
{
    if (!d3d || !vk) return DXIL_SPV_FALSE;
    memset(vk, 0, sizeof(*vk));
    const auto* plan = static_cast<const EpiVk12RsPlan*>(userdata);
    if (!plan) return DXIL_SPV_FALSE;

    dxil_spv_vulkan_descriptor_type descType = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
    const uint32_t subSlot = ClassifySubSlot(d3d->kind, descType);
    uint32_t set = 0, binding = 0;
    const auto stage = static_cast<EpiVk12ShaderStage>(d3d->stage);
    if (!plan->FindSrvOrUav(false, stage, d3d->register_space, d3d->register_index, d3d->range_size,
                            subSlot, set, binding)) {
        return DXIL_SPV_FALSE;
    }
    vk->buffer_binding.set = set;
    vk->buffer_binding.binding = binding;
    vk->buffer_binding.descriptor_type = descType;
    vk->buffer_binding.bindless.use_heap = DXIL_SPV_FALSE;
    return DXIL_SPV_TRUE;
}

static inline dxil_spv_bool UavRemapper(
    void* userdata, const dxil_spv_uav_d3d_binding* d3dUav, dxil_spv_uav_vulkan_binding* vk)
{
    if (!d3dUav || !vk) return DXIL_SPV_FALSE;
    memset(vk, 0, sizeof(*vk));
    const auto* plan = static_cast<const EpiVk12RsPlan*>(userdata);
    if (!plan) return DXIL_SPV_FALSE;

    const dxil_spv_d3d_binding& d3d = d3dUav->d3d_binding;
    dxil_spv_vulkan_descriptor_type descType = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
    const uint32_t subSlot = ClassifySubSlot(d3d.kind, descType);
    uint32_t set = 0, binding = 0;
    const auto stage = static_cast<EpiVk12ShaderStage>(d3d.stage);
    if (!plan->FindSrvOrUav(true, stage, d3d.register_space, d3d.register_index, d3d.range_size,
                            subSlot, set, binding)) {
        return DXIL_SPV_FALSE;
    }
    vk->buffer_binding.set = set;
    vk->buffer_binding.binding = binding;
    vk->buffer_binding.descriptor_type = descType;
    vk->buffer_binding.bindless.use_heap = DXIL_SPV_FALSE;
    return DXIL_SPV_TRUE;
}

static inline dxil_spv_bool SamplerRemapper(
    void* userdata, const dxil_spv_d3d_binding* d3d, dxil_spv_vulkan_binding* vk)
{
    if (!d3d || !vk) return DXIL_SPV_FALSE;
    memset(vk, 0, sizeof(*vk));
    const auto* plan = static_cast<const EpiVk12RsPlan*>(userdata);
    if (!plan) return DXIL_SPV_FALSE;

    uint32_t set = 0, binding = 0;
    const auto stage = static_cast<EpiVk12ShaderStage>(d3d->stage);
    if (!plan->FindSampler(stage, d3d->register_space, d3d->register_index, d3d->range_size, set, binding)) {
        return DXIL_SPV_FALSE;
    }
    vk->set = set;
    vk->binding = binding;
    vk->descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
    vk->bindless.use_heap = DXIL_SPV_FALSE;
    return DXIL_SPV_TRUE;
}

// Synthesize an ISGN/OSGN chunk from D3D12DDIARG_STAGE_IO_SIGNATURES for raw SM 5.1 SHEX streams.
static inline std::vector<uint8_t> BuildSigChunk(const std::vector<EpiVk12RawSigElem>& elems, bool isOutput)
{
    std::vector<uint8_t> buf;
    const uint32_t n = (uint32_t)elems.size();
    const uint32_t headerBytes = 8u + n * 24u;
    buf.resize(headerBytes, 0);

    auto writeU32 = [&](size_t off, uint32_t v) { memcpy(buf.data() + off, &v, 4u); };
    writeU32(0, n);
    writeU32(4, 8u);

    for (uint32_t i = 0; i < n; ++i) {
        const auto& e = elems[i];
        const char* sem = "TEXCOORD";
        uint32_t semIdx = e.regIndex;
        switch (e.systemValue) {
        case 1:  sem = "SV_Position"; semIdx = 0; break;
        case 6:  sem = "SV_VertexID"; semIdx = 0; break;
        case 7:  sem = "SV_PrimitiveID"; semIdx = 0; break;
        case 8:  sem = "SV_InstanceID"; semIdx = 0; break;
        case 9:  sem = "SV_IsFrontFace"; semIdx = 0; break;
        case 64: sem = "SV_Target"; semIdx = e.regIndex; break;
        case 65: sem = "SV_Depth"; semIdx = 0; break;
        default: sem = isOutput ? "TEXCOORD" : "TEXCOORD"; break;
        }
        const uint32_t strOff = (uint32_t)buf.size();
        const size_t slen = strlen(sem) + 1u;
        buf.insert(buf.end(), sem, sem + slen);
        const size_t off = 8u + (size_t)i * 24u;
        writeU32(off + 0u, strOff);
        writeU32(off + 4u, semIdx);
        writeU32(off + 8u, e.systemValue);
        writeU32(off + 12u, e.componentType);
        writeU32(off + 16u, e.regIndex);
        const uint32_t maskWord = (uint32_t)(e.mask & 0xFu) | ((uint32_t)(e.mask & 0xFu) << 8);
        writeU32(off + 20u, maskWord);
    }
    while ((buf.size() & 3u) != 0u) buf.push_back(0);
    return buf;
}

static inline std::vector<uint8_t> WrapRawShexInDxbc(
    const uint8_t* shexData, size_t shexSize, const EpiVk12RawIoSigs* ioSigs)
{
    struct Chunk { uint32_t fourcc; std::vector<uint8_t> data; };
    std::vector<Chunk> chunks;
    if (ioSigs && !ioSigs->inputs.empty()) {
        chunks.push_back({ epi_rs_detail::MakeFourCC('I', 'S', 'G', 'N'), BuildSigChunk(ioSigs->inputs, false) });
    }
    if (ioSigs && !ioSigs->outputs.empty()) {
        chunks.push_back({ epi_rs_detail::MakeFourCC('O', 'S', 'G', 'N'), BuildSigChunk(ioSigs->outputs, true) });
    }
    chunks.push_back({ epi_rs_detail::MakeFourCC('S', 'H', 'E', 'X'), std::vector<uint8_t>(shexData, shexData + shexSize) });

    const uint32_t partCount = (uint32_t)chunks.size();
    const uint32_t headerSize = 32u + partCount * 4u;
    uint32_t totalSize = headerSize;
    std::vector<uint32_t> partOffsets(partCount);
    for (uint32_t i = 0; i < partCount; ++i) {
        partOffsets[i] = totalSize;
        totalSize += 8u + (uint32_t)chunks[i].data.size();
    }

    std::vector<uint8_t> out(totalSize, 0);
    auto writeU32 = [&](size_t off, uint32_t v) { memcpy(out.data() + off, &v, 4u); };
    writeU32(0u, epi_rs_detail::MakeFourCC('D', 'X', 'B', 'C'));
    writeU32(20u, 1u); // major=1, minor=0
    writeU32(24u, totalSize);
    writeU32(28u, partCount);
    for (uint32_t i = 0; i < partCount; ++i) {
        writeU32(32u + (size_t)i * 4u, partOffsets[i]);
        writeU32(partOffsets[i] + 0u, chunks[i].fourcc);
        writeU32(partOffsets[i] + 4u, (uint32_t)chunks[i].data.size());
        if (!chunks[i].data.empty()) {
            memcpy(out.data() + partOffsets[i] + 8u, chunks[i].data.data(), chunks[i].data.size());
        }
    }
    return out;
}

} // namespace epi_dxil_detail

// Inspect the byte size of a D3D12 DDI pShaderCode pointer (supports DXBC container, DxilProgramHeader, and raw SHEX).
static inline size_t EpiVk12MeasureDdiShaderCodeBytes(const uint32_t* pShaderCode)
{
    if (!pShaderCode) return 0;
    if (pShaderCode[0] == epi_rs_detail::MakeFourCC('D', 'X', 'B', 'C')) {
        return (size_t)pShaderCode[6];
    }
    // Both DxilProgramHeader (SM 6.0+) and SHEX/SHDR token stream (SM 4/5) store total DWORD count in pShaderCode[1].
    const uint32_t dwords = pShaderCode[1];
    if (dwords < 2u || dwords > (64u * 1024u * 1024u)) return 0;
    return (size_t)dwords * 4u;
}

// Compile DXIL/DXBC shader bytecode into SPIR-V using dxil-spirv and our Root Signature plan.
static inline bool EpiVk12CompileShaderToSpirv(
    const void* bytecode,
    size_t bytecodeSize,
    const EpiVk12RsPlan* rsPlan,
    const EpiVk12DxilOptions& opts,
    EpiVk12CompiledSpv& out,
    const EpiVk12RawIoSigs* rawIoSigs = nullptr)
{
    out = {};
    if (!bytecode || bytecodeSize < 8u) {
        out.logMessages = "Shader bytecode null or too small";
        return false;
    }

    epi_dxil_detail::AllocatorGuard allocGuard;
    dxil_spv_set_thread_log_callback(&epi_dxil_detail::LogCallback, &out.logMessages);

    const auto* bytes = static_cast<const uint8_t*>(bytecode);
    uint32_t w0 = 0, w1 = 0, w2 = 0;
    memcpy(&w0, bytes + 0u, 4u);
    memcpy(&w1, bytes + 4u, 4u);
    if (bytecodeSize >= 12u) memcpy(&w2, bytes + 8u, 4u);

    dxil_spv_parsed_blob parsed = nullptr;
    dxil_spv_result res = DXIL_SPV_ERROR_PARSER;

    if (w0 == epi_rs_detail::MakeFourCC('D', 'X', 'B', 'C')) {
        res = dxil_spv_parse_dxil_blob(bytecode, bytecodeSize, &parsed);
    } else if (bytecodeSize >= 24u && w2 == epi_rs_detail::MakeFourCC('D', 'X', 'I', 'L')) {
        // Runtime-stripped DxilProgramHeader: [0]=ProgramVersion [1]=SizeInUint32 [2]='DXIL' [3]=DxilVersion [4]=BitcodeOff [5]=BitcodeSize
        uint32_t bcOff = 0, bcSize = 0;
        memcpy(&bcOff, bytes + 16u, 4u);
        memcpy(&bcSize, bytes + 20u, 4u);
        const size_t absOff = 8u + (size_t)bcOff;
        if (absOff <= bytecodeSize && bcSize <= bytecodeSize - absOff) {
            res = dxil_spv_parse_dxil(bytes + absOff, bcSize, &parsed);
        } else {
            out.logMessages += "[E] DxilProgramHeader bitcode range out of bounds\n";
        }
    } else if (w0 == 0xDEC04342u) {
        // Raw LLVM bitcode ('B','C',0xC0,0xDE)
        res = dxil_spv_parse_dxil(bytecode, bytecodeSize, &parsed);
    } else if (((w0 >> 4) & 0xFu) <= 5u && (size_t)w1 * 4u <= bytecodeSize) {
        // Raw SM 4.x / 5.x SHEX token stream passed by Windows D3D12 runtime
        std::vector<uint8_t> wrapped = epi_dxil_detail::WrapRawShexInDxbc(bytes, (size_t)w1 * 4u, rawIoSigs);
        res = dxil_spv_parse_dxil_blob(wrapped.data(), wrapped.size(), &parsed);
    } else {
        out.logMessages += "[E] Unrecognized shader bytecode header\n";
    }

    if (res != DXIL_SPV_SUCCESS || !parsed) {
        dxil_spv_set_thread_log_callback(nullptr, nullptr);
        return false;
    }

    out.stage = static_cast<EpiVk12ShaderStage>(dxil_spv_parsed_blob_get_shader_stage(parsed));

    dxil_spv_converter conv = nullptr;
    res = dxil_spv_create_converter(parsed, &conv);
    if (res != DXIL_SPV_SUCCESS || !conv) {
        dxil_spv_parsed_blob_free(parsed);
        dxil_spv_set_thread_log_callback(nullptr, nullptr);
        return false;
    }

    EpiVk12RsPlan emptyPlan;
    const EpiVk12RsPlan* effectivePlan = rsPlan ? rsPlan : &emptyPlan;
    void* ud = const_cast<EpiVk12RsPlan*>(effectivePlan);

    dxil_spv_converter_set_root_descriptor_count(conv, 0u);
    dxil_spv_converter_set_root_constant_word_count(conv, effectivePlan->totalPushWords);
    dxil_spv_converter_set_cbv_remapper(conv, &epi_dxil_detail::CbvRemapper, ud);
    dxil_spv_converter_set_srv_remapper(conv, &epi_dxil_detail::SrvRemapper, ud);
    dxil_spv_converter_set_uav_remapper(conv, &epi_dxil_detail::UavRemapper, ud);
    dxil_spv_converter_set_sampler_remapper(conv, &epi_dxil_detail::SamplerRemapper, ud);

    // Adreno 642L Turnip Vulkan 1.3 codegen options
    {
        dxil_spv_option_scalar_block_layout opt = { { DXIL_SPV_OPTION_SCALAR_BLOCK_LAYOUT },
                                                    opts.scalarBlockLayout ? DXIL_SPV_TRUE : DXIL_SPV_FALSE,
                                                    DXIL_SPV_FALSE };
        (void)dxil_spv_converter_add_option(conv, &opt.base);
    }
    {
        dxil_spv_option_ssbo_alignment opt = { { DXIL_SPV_OPTION_SSBO_ALIGNMENT },
                                               opts.ssboAlignment ? opts.ssboAlignment : 1u };
        (void)dxil_spv_converter_add_option(conv, &opt.base);
    }
    {
        dxil_spv_option_shader_demote_to_helper opt = { { DXIL_SPV_OPTION_SHADER_DEMOTE_TO_HELPER },
                                                        opts.demoteToHelper ? DXIL_SPV_TRUE : DXIL_SPV_FALSE };
        (void)dxil_spv_converter_add_option(conv, &opt.base);
    }
    {
        dxil_spv_option_typed_uav_read_without_format opt = {
            { DXIL_SPV_OPTION_TYPED_UAV_READ_WITHOUT_FORMAT },
            opts.typedUavReadWithoutFormat ? DXIL_SPV_TRUE : DXIL_SPV_FALSE
        };
        (void)dxil_spv_converter_add_option(conv, &opt.base);
    }
    {
        dxil_spv_option_dead_code_eliminate opt = { { DXIL_SPV_OPTION_DEAD_CODE_ELIMINATE }, DXIL_SPV_TRUE };
        (void)dxil_spv_converter_add_option(conv, &opt.base);
    }

    res = dxil_spv_converter_run(conv);
    bool ok = false;
    if (res == DXIL_SPV_SUCCESS) {
        dxil_spv_compiled_spirv spv = {};
        if (dxil_spv_converter_get_compiled_spirv(conv, &spv) == DXIL_SPV_SUCCESS &&
            spv.data && spv.size >= 20u && (spv.size % 4u) == 0u) {
            out.words.resize(spv.size / 4u);
            memcpy(out.words.data(), spv.data, spv.size);
            // Read the actual SPIR-V OpEntryPoint name (dxil-spirv defaults SPIR-V entry point to "main"
            // while dxil_spv_converter_get_compiled_entry_point reports the original HLSL entry name).
            out.entryPoint = "main";
            if (out.words.size() >= 5u && out.words[0] == 0x07230203u) {
                size_t wi = 5u;
                while (wi < out.words.size()) {
                    const uint32_t hdr = out.words[wi];
                    const uint32_t wc = hdr >> 16;
                    const uint32_t op = hdr & 0xFFFFu;
                    if (wc == 0u || wi + wc > out.words.size()) break;
                    if (op == 15u && wc >= 4u) { // OpEntryPoint
                        const char* namePtr = reinterpret_cast<const char*>(&out.words[wi + 3u]);
                        const size_t maxBytes = (wc - 3u) * 4u;
                        size_t len = 0;
                        while (len < maxBytes && namePtr[len] != '\0') ++len;
                        if (len > 0u) out.entryPoint.assign(namePtr, len);
                        break;
                    }
                    wi += wc;
                }
            }
            if (out.stage == EpiVk12ShaderStage::Compute) {
                unsigned wx = 0, wy = 0, wz = 0;
                if (dxil_spv_converter_get_compute_workgroup_dimensions(conv, &wx, &wy, &wz) == DXIL_SPV_SUCCESS) {
                    out.workgroupSize[0] = wx;
                    out.workgroupSize[1] = wy;
                    out.workgroupSize[2] = wz;
                }
            }
            ok = (out.words[0] == 0x07230203u);
        }
    }

    dxil_spv_converter_free(conv);
    dxil_spv_parsed_blob_free(parsed);
    dxil_spv_set_thread_log_callback(nullptr, nullptr);
    return ok;
}

// Lightweight SPIR-V inspection helper for host tests & diagnostics.
struct EpiVk12SpvBindingInfo {
    uint32_t varId = 0;
    uint32_t descSet = 0;
    uint32_t binding = 0;
    bool hasSet = false;
    bool hasBinding = false;
};

struct EpiVk12SpvInspection {
    bool validMagic = false;
    uint32_t executionModel = 0xFFFFFFFFu;
    std::string entryPoint;
    bool hasPushConstant = false;
    std::vector<EpiVk12SpvBindingInfo> bindings;
};

static inline EpiVk12SpvInspection EpiVk12InspectSpirv(const std::vector<uint32_t>& words)
{
    EpiVk12SpvInspection info = {};
    if (words.size() < 5u || words[0] != 0x07230203u) return info;
    info.validMagic = true;

    std::unordered_map<uint32_t, EpiVk12SpvBindingInfo> varMap;
    size_t i = 5u;
    while (i < words.size()) {
        const uint32_t hdr = words[i];
        const uint32_t wc = hdr >> 16;
        const uint32_t op = hdr & 0xFFFFu;
        if (wc == 0u || i + wc > words.size()) break;

        if (op == 15u && wc >= 4u) { // OpEntryPoint
            info.executionModel = words[i + 1u];
            const char* namePtr = reinterpret_cast<const char*>(&words[i + 3u]);
            const size_t maxBytes = (wc - 3u) * 4u;
            size_t len = 0;
            while (len < maxBytes && namePtr[len] != '\0') ++len;
            info.entryPoint.assign(namePtr, len);
        } else if (op == 59u && wc >= 4u) { // OpVariable
            if (words[i + 3u] == 9u) info.hasPushConstant = true; // StorageClassPushConstant = 9
        } else if (op == 71u && wc >= 4u) { // OpDecorate
            const uint32_t target = words[i + 1u];
            const uint32_t dec = words[i + 2u];
            if (dec == 34u) { // DescriptorSet
                auto& b = varMap[target];
                b.varId = target;
                b.descSet = words[i + 3u];
                b.hasSet = true;
            } else if (dec == 33u) { // Binding
                auto& b = varMap[target];
                b.varId = target;
                b.binding = words[i + 3u];
                b.hasBinding = true;
            }
        }
        i += wc;
    }

    for (const auto& kv : varMap) {
        if (kv.second.hasSet || kv.second.hasBinding) info.bindings.push_back(kv.second);
    }
    return info;
}
