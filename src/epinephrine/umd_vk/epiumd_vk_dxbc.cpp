// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD - DXBC token stream to SPIR-V compiler (via libdxbc_spv.a).

#include "epiumd_vk_dxbc.h"

#include <dxbc/dxbc_api.h>
#include <dxbc/dxbc_container.h>
#include <dxbc/dxbc_signature.h>
#include <ir/passes/ir_pass_lower_io.h>
#include <spirv/spirv_builder.h>
#include <spirv/spirv_mapping.h>
#include <util/util_byte_stream.h>
#include <util/util_fourcc.h>
#include <util/util_log.h>

#include <stdio.h>
#include <algorithm>
#include <optional>

using namespace dxbc_spv;

namespace {

// Keeps the first error of the compiler for the log
class ErrorLog : public util::Logger {
public:
    char text[160] = {};
    void message(util::LogLevel severity, const char* message) override
    {
        if (severity == util::LogLevel::eError && !text[0]) snprintf(text, sizeof(text), "%s", message);
    }
    util::LogLevel getMinimumSeverity() override { return util::LogLevel::eError; }
};

struct SysvalInfo {
    dxbc::SignatureSysval sysval;
    const char* name;
};

// The converter takes system values from the declarations in the code. The signature adds types, component masks and
// stream numbers, and it has to identify the clip and cull distances.
static SysvalInfo MapSysval(D3D10_SB_NAME name, bool isPsOutput)
{
    using S = dxbc::SignatureSysval;
    switch ((UINT)name) {
    case D3D10_SB_NAME_UNDEFINED:                 return isPsOutput ? SysvalInfo{ S::eTarget, "SV_Target" } : SysvalInfo{ S::eNone, "TEXCOORD" };
    case D3D10_SB_NAME_POSITION:                  return { S::ePosition, "SV_Position" };
    case D3D10_SB_NAME_CLIP_DISTANCE:             return { S::eClipDistance, "SV_ClipDistance" };
    case D3D10_SB_NAME_CULL_DISTANCE:             return { S::eCullDistance, "SV_CullDistance" };
    case D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX: return { S::eRenderTargetArrayIndex, "SV_RenderTargetArrayIndex" };
    case D3D10_SB_NAME_VIEWPORT_ARRAY_INDEX:      return { S::eViewportIndex, "SV_ViewportArrayIndex" };
    case D3D10_SB_NAME_VERTEX_ID:                 return { S::eVertexId, "SV_VertexID" };
    case D3D10_SB_NAME_PRIMITIVE_ID:              return { S::ePrimitiveId, "SV_PrimitiveID" };
    case D3D10_SB_NAME_INSTANCE_ID:               return { S::eInstanceId, "SV_InstanceID" };
    case D3D10_SB_NAME_IS_FRONT_FACE:             return { S::eIsFrontFace, "SV_IsFrontFace" };
    case D3D10_SB_NAME_SAMPLE_INDEX:              return { S::eSampleIndex, "SV_SampleIndex" };
    default:                                      return { S::eNone, "TEXCOORD" };
    }
}

static ir::ScalarType MapScalarType(D3D10_SB_REGISTER_COMPONENT_TYPE ct)
{
    switch (ct) {
    case D3D10_SB_REGISTER_COMPONENT_UINT32:  return ir::ScalarType::eU32;
    case D3D10_SB_REGISTER_COMPONENT_SINT32:  return ir::ScalarType::eI32;
    default:                                  return ir::ScalarType::eF32;
    }
}

static bool IsPlainName(D3D10_SB_NAME name) { return MapSysval(name, false).sysval == dxbc::SignatureSysval::eNone; }

// Semantic index of an entry. The runtime does not pass the original names, only registers, so they are numbered in a
// way that keeps every variable distinct: stream output finds its variables by name.
static uint32_t SemanticIndex(const std::vector<D3D11_1DDIARG_SIGNATURE_ENTRY2>& entries, size_t index, bool isPsOutput)
{
    const D3D11_1DDIARG_SIGNATURE_ENTRY2& e = entries[index];
    if (e.SystemValue == D3D10_SB_NAME_CLIP_DISTANCE || e.SystemValue == D3D10_SB_NAME_CULL_DISTANCE) {
        // Four array elements per register, in register order
        uint32_t lower[32], n = 0;
        for (const auto& o : entries) {
            if (o.SystemValue != e.SystemValue || o.Stream != e.Stream || o.Register >= e.Register) continue;
            if (std::find(lower, lower + n, o.Register) == lower + n && n < 32u) lower[n++] = o.Register;
        }
        return n;
    }
    if (!IsPlainName(e.SystemValue)) return 0u;
    if (isPsOutput) return e.Register;
    uint32_t first = 0;
    while (first < 3u && !(e.Mask & (1u << first))) ++first;
    return e.Register * 4u + first;
}

static void PopulateSignature(dxbc::Signature& sig, const std::vector<D3D11_1DDIARG_SIGNATURE_ENTRY2>& entries,
                              bool isInput, bool isPsOutput)
{
    for (size_t i = 0; i < entries.size(); ++i) {
        const D3D11_1DDIARG_SIGNATURE_ENTRY2& e = entries[i];
        const uint32_t mask4 = (uint32_t)(e.Mask & 0xFu);
        // Critical: dxbc_io_map masks input declarations by getUsedComponentMask() (bits [11:8]).
        // For outputs, bits [11:8] is the "never written" mask (0 = all written).
        const uint32_t fullMask = isInput ? (mask4 | (mask4 << 8u)) : mask4;
        const SysvalInfo sv = MapSysval(e.SystemValue, isPsOutput);
        sig.add(dxbc::SignatureEntry(sv.name, SemanticIndex(entries, i, isPsOutput), (int32_t)e.Register,
                                     (uint32_t)e.Stream, fullMask, sv.sysval, MapScalarType(e.RegisterComponentType)));
    }
}

static bool AppendChunk(std::vector<std::vector<uint8_t>>& chunks, const char* tag,
                        const std::vector<D3D11_1DDIARG_SIGNATURE_ENTRY2>& entries, bool isInput, bool isPsOutput)
{
    dxbc::Signature sig(util::FourCC(tag[0], tag[1], tag[2], tag[3]));
    PopulateSignature(sig, entries, isInput, isPsOutput);
    util::ByteWriter writer;
    if (!sig.write(writer)) return false;
    chunks.push_back(std::move(writer).extract());
    return true;
}

// Wraps the token stream and the signatures from the runtime in a DXBC container, which is what the converter reads.
static bool BuildContainer(const EpiVkShaderSource& src, const std::vector<D3D11_1DDIARG_SIGNATURE_ENTRY2>& outSig,
                           std::vector<uint8_t>& out)
{
    if (src.code.size() < 2u) return false;

    std::vector<std::vector<uint8_t>> chunks;
    const bool isPs = (src.stage == EpiVkStage::Ps);
    if (src.stage != EpiVkStage::Cs) {
        if (!AppendChunk(chunks, "ISG1", src.in, true, false) || !AppendChunk(chunks, "OSG1", outSig, false, isPs)) return false;
        if (src.stage == EpiVkStage::Hs || src.stage == EpiVkStage::Ds) {
            if (!AppendChunk(chunks, "PSG1", src.patch, src.stage == EpiVkStage::Ds, false)) return false;
        }
    }
    // SHEX works for both SM4 and SM5
    const uint32_t codeBytes = (uint32_t)(src.code.size() * sizeof(UINT));
    std::vector<uint8_t> shex(8u + codeBytes);
    memcpy(shex.data(), "SHEX", 4);
    memcpy(shex.data() + 4, &codeBytes, 4);
    memcpy(shex.data() + 8, src.code.data(), codeBytes);
    chunks.push_back(std::move(shex));

    const uint32_t count = (uint32_t)chunks.size();
    uint32_t total = 32u + count * 4u;
    std::vector<uint32_t> offsets;
    for (const auto& c : chunks) { offsets.push_back(total); total += (uint32_t)c.size(); }

    out.assign(total, 0u);   // the hash at [4..20) is not checked
    const uint32_t version = 1u;
    memcpy(out.data(), "DXBC", 4);
    memcpy(out.data() + 20, &version, 4);
    memcpy(out.data() + 24, &total, 4);
    memcpy(out.data() + 28, &count, 4);
    memcpy(out.data() + 32, offsets.data(), count * 4u);
    for (uint32_t i = 0; i < count; ++i) memcpy(out.data() + offsets[i], chunks[i].data(), chunks[i].size());
    return true;
}

class EpiVkResourceMapping : public spirv::ResourceMapping {
public:
    EpiVkStage stage;
    EpiVkBindingKind srvKinds[EPI_VK_SRV_SLOTS];
    EpiVkBindingKind uavKinds[EPI_VK_UAV_SLOTS];
    std::vector<EpiVkShaderBinding> bindings;

    explicit EpiVkResourceMapping(EpiVkStage s) : stage(s)
    {
        for (auto& k : srvKinds) k = EpiVkBindingKind::SrvImage;
        for (auto& k : uavKinds) k = EpiVkBindingKind::UavImage;
    }

    void AddKinds(const ir::Builder& builder)
    {
        for (const auto& op : builder) {
            const bool srv = op.getOpCode() == ir::OpCode::eDclSrv, uav = op.getOpCode() == ir::OpCode::eDclUav;
            if (!srv && !uav) continue;
            const uint32_t reg = uint32_t(op.getOperand(2u));
            const auto kind = ir::ResourceKind(op.getOperand(4u));
            const bool storage = kind == ir::ResourceKind::eBufferRaw || kind == ir::ResourceKind::eBufferStructured;
            const bool typed = kind == ir::ResourceKind::eBufferTyped;
            if (srv && reg < EPI_VK_SRV_SLOTS) {
                srvKinds[reg] = storage ? EpiVkBindingKind::SrvStorageBuffer
                              : typed ? EpiVkBindingKind::SrvTexelBuffer : EpiVkBindingKind::SrvImage;
            } else if (uav && reg < EPI_VK_UAV_SLOTS) {
                uavKinds[reg] = storage ? EpiVkBindingKind::UavStorageBuffer
                              : typed ? EpiVkBindingKind::UavTexelBuffer : EpiVkBindingKind::UavImage;
            }
        }
    }

    spirv::DescriptorBinding mapDescriptor(ir::ScalarType type, uint32_t /*regSpace*/, uint32_t regIndex) override
    {
        EpiVkBindingKind kind;
        switch (type) {
        case ir::ScalarType::eCbv:        kind = EpiVkBindingKind::Cbv; break;
        case ir::ScalarType::eSampler:    kind = EpiVkBindingKind::Sampler; break;
        case ir::ScalarType::eUav:        kind = uavKinds[regIndex % EPI_VK_UAV_SLOTS]; break;
        case ir::ScalarType::eUavCounter: kind = EpiVkBindingKind::UavCounter; break;
        default:                          kind = srvKinds[regIndex % EPI_VK_SRV_SLOTS]; break;
        }
        const uint32_t bind = EpiVkBindingIndex(stage, kind, regIndex);
        const bool known = std::any_of(bindings.begin(), bindings.end(), [bind](const EpiVkShaderBinding& b) { return b.binding == bind; });
        if (!known) bindings.push_back({ bind, regIndex, kind, stage });
        return spirv::DescriptorBinding{ 0u, bind };
    }

    uint32_t mapPushData(ir::ShaderStageMask /*stages*/) override { return 0u; }
};

static ir::CompileOptions LegalizeOptions(const EpiVkShaderCaps& caps)
{
    ir::CompileOptions o = {};
    o.arithmeticOptions.lowerDot = true;
    o.arithmeticOptions.lowerMsad = true;
    o.arithmeticOptions.lowerUdiv = true;
    o.arithmeticOptions.lowerGsVertexCountIn = false;
    o.resourceOptions.structuredCbv = true;
    o.resourceOptions.structuredSrvUav = true;
    o.bufferOptions.useTypedForRaw = caps.ssboAlign > 16u;
    o.bufferOptions.useTypedForStructured = caps.ssboAlign > 4u;
    o.bufferOptions.useTypedForSparseFeedback = true;
    o.bufferOptions.useRawForTypedAtomic = caps.ssboAlign <= 4u;
    o.bufferOptions.minStructureAlignment = caps.ssboAlign;
    o.scalarizeOptions.subDwordVectors = true;
    o.syncOptions.insertRovLocks = true;
    o.derivativeOptions.hoistNontrivialDerivativeOps = true;
    o.derivativeOptions.hoistNontrivialImplicitLodOps = false;
    o.derivativeOptions.hoistDescriptorLoads = true;
    o.cseOptions.relocateDescriptorLoad = true;
    o.cseOptions.resolveOverlappingLoads = true;
    o.bufferIndexing.allowDynamicIndexing = true;
    return o;
}

// The D3D11 runtime omits non-rasterized GS streams from pOutputSignature (empty when RasterizedStream is
// D3D11_SO_NO_RASTERIZED_STREAM). Synthesize missing entries from the SO decl so dxbc-spirv emits Op::Semantic
// and XfbEntries can bind every streamed output register.
static std::vector<D3D11_1DDIARG_SIGNATURE_ENTRY2> CompleteOutputSignature(
    const EpiVkShaderSource& src, const EpiVkShaderSource* so)
{
    std::vector<D3D11_1DDIARG_SIGNATURE_ENTRY2> sig = src.out;
    if (!so) return sig;
    uint8_t covered[4][32] = {};
    for (const auto& s : sig) {
        if (s.Stream < 4u && s.Register < 32u) covered[s.Stream][s.Register] |= (uint8_t)(s.Mask & 0xFu);
    }
    for (const auto& e : so->so) {
        if (e.stream >= 4u || e.reg >= 32u || e.slot >= 4u) continue;
        const uint8_t mask = (uint8_t)((e.mask & 0xFu) ? (e.mask & 0xFu) : ((e.mask >> 4u) & 0xFu));
        uint8_t missing = mask & (uint8_t)~covered[e.stream][e.reg];
        while (missing) {
            const uint32_t first = util::tzcnt((uint32_t)missing);
            uint8_t run = 0;
            for (uint32_t c = first; c < 4u && (missing & (1u << c)); ++c) run |= (uint8_t)(1u << c);
            D3D11_1DDIARG_SIGNATURE_ENTRY2 entry = {};
            entry.SystemValue = D3D10_SB_NAME_UNDEFINED;
            entry.Register = e.reg;
            entry.Mask = run;
            entry.Stream = (BYTE)e.stream;
            entry.RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
            sig.push_back(entry);
            covered[e.stream][e.reg] |= run;
            missing &= (uint8_t)~run;
        }
    }
    return sig;
}

static std::optional<ir::Builder> BuildIr(const EpiVkShaderSource& src,
                                          const std::vector<D3D11_1DDIARG_SIGNATURE_ENTRY2>& outSig)
{
    std::vector<uint8_t> container;
    if (!BuildContainer(src, outSig, container)) {
        util::Logger::err("no valid container");
        return std::nullopt;
    }
    dxbc::Converter::Options convOpts = {};
    convOpts.includeDebugNames = false;
    convOpts.boundCheckShaderIo = true;
    convOpts.lowerIcb = false;
    return dxbc::compileShaderToIr(container.data(), container.size(), convOpts);
}

// The compiler looks up stream output variables by semantic name, and gives each one its own buffer offset.
static std::vector<ir::IoXfbInfo> XfbEntries(const EpiVkShaderSource& so, const std::vector<D3D11_1DDIARG_SIGNATURE_ENTRY2>& sig)
{
    std::vector<ir::IoXfbInfo> out;
    uint32_t offset[4] = {};
    for (const auto& e : so.so) {
        if (e.slot >= 4u) continue;
        const uint32_t mask = (e.mask & 0xFu) ? (e.mask & 0xFu) : ((e.mask >> 4u) & 0xFu);
        for (size_t i = 0; i < sig.size() && e.reg < 32u; ++i) {
            const uint32_t shared = (sig[i].Mask & 0xFu) & mask;
            if (sig[i].Register != e.reg || sig[i].Stream != e.stream || !shared) continue;
            ir::IoXfbInfo x = {};
            x.semanticName = MapSysval(sig[i].SystemValue, false).name;
            x.semanticIndex = (uint8_t)SemanticIndex(sig, i, false);
            x.componentMask = (uint8_t)(shared >> util::tzcnt((uint32_t)(sig[i].Mask & 0xFu)));
            x.stream = (uint8_t)e.stream;
            x.buffer = (uint8_t)e.slot;
            x.offset = (uint16_t)(offset[e.slot] + 4u * util::popcnt(mask & ((shared & (0u - shared)) - 1u)));
            x.stride = (uint16_t)so.soStride[e.slot];
            out.push_back(std::move(x));
        }
        offset[e.slot] += 4u * util::popcnt(mask);
    }
    return out;
}

// Geometry shader outputs carry a stream number, which the pass for transform feedback expects in every stage.
static void AddStreamOperands(ir::Builder& builder)
{
    std::vector<ir::SsaDef> outputs;
    for (const auto& op : builder) {
        if (op.getOpCode() == ir::OpCode::eDclOutput || op.getOpCode() == ir::OpCode::eDclOutputBuiltIn) outputs.push_back(op.getDef());
    }
    for (ir::SsaDef def : outputs) {
        ir::Op op = builder.getOp(def);
        const uint32_t operands = (op.getOpCode() == ir::OpCode::eDclOutput) ? 4u : 3u;
        if (op.getOperandCount() >= operands) continue;
        op.addOperand(0u);
        builder.rewriteOp(def, std::move(op));
    }
}

static bool CompileToSpirv(const EpiVkShaderSource& src, const EpiVkShaderVariant& var, const EpiVkShaderCaps& caps,
                           EpiVkCompiledShader* out)
{
    const EpiVkShaderSource* so = (src.stage == EpiVkStage::Gs && src.hasSo) ? &src : var.so;
    const auto outSig = CompleteOutputSignature(src, so);
    auto irOpt = BuildIr(src, outSig);
    if (!irOpt) return false;
    ir::Builder& builder = *irOpt;

    if (so) {
        if (src.stage != EpiVkStage::Gs) AddStreamOperands(builder);
        const auto entries = XfbEntries(*so, outSig);
        ir::LowerIoPass pass(builder);
        if (!pass.resolveXfbOutputs(entries.size(), entries.data(), so->rasterStream)) return false;
        out->hasXfb = !entries.empty();
    }

    const ir::CompileOptions options = LegalizeOptions(caps);
    ir::legalizeIr(builder, options);

    {
        ir::LowerIoPass pass(builder);
        if (src.stage == EpiVkStage::Ps) {
            pass.resolveUnwrittenPsOutputs();
            if (var.dualSource) {
                ir::IoMap io = {};
                io.add(ir::IoLocation(ir::IoEntryType::ePerVertex, 0u, 0xFu), ir::IoSemantic());
                io.add(ir::IoLocation(ir::IoEntryType::ePerVertex, 1u, 0xFu), ir::IoSemantic());
                pass.resolveUnusedOutputs(io);
            }
            // DXGI_FORMAT_A8_UNORM is backed by VK_FORMAT_R8_UNORM: red has to receive the alpha the shader writes.
            std::array<ir::IoOutputSwizzle, 8u> swizzles = {};
            for (uint32_t i = 0; i < 8u; ++i) {
                if (var.a8Mask & (1u << i)) swizzles[i].x = ir::IoOutputComponent::eW;
            }
            if (!pass.swizzleOutputs(8u, swizzles.data())) return false;
        } else if (src.stage == EpiVkStage::Hs) {
            // Vulkan has one set of locations for control points and patch constants, D3D has two.
            if (!pass.resolvePatchConstantLocations(ir::IoMap::forOutputs(builder, 0u))) return false;
        } else if (src.stage == EpiVkStage::Ds && var.hull) {
            auto hull = BuildIr(*var.hull, var.hull->out);
            if (!hull) return false;
            ir::legalizeIr(*hull, options);
            if (!pass.resolvePatchConstantLocations(ir::IoMap::forOutputs(*hull, 0u))) return false;
        }
        if (src.stage != EpiVkStage::Cs) pass.lowerSampleCountToSpecConstant(EPI_VK_SPEC_SAMPLES);
    }

    for (const auto& op : builder) {
        if (op.getOpCode() == ir::OpCode::eDclOutputBuiltIn && ir::BuiltIn(op.getOperand(1u)) == ir::BuiltIn::eViewportIndex)
            out->writesViewport = true;
    }

    EpiVkResourceMapping mapping(src.stage);
    mapping.AddKinds(builder);

    spirv::SpirvBuilder::Options spvOpts = {};
    spvOpts.includeDebugNames = false;
    spvOpts.dualSourceBlending = (src.stage == EpiVkStage::Ps) && var.dualSource;
    spvOpts.maxCbvCount = -1;
    spvOpts.maxTessFactor = caps.maxTessFactor;
    spvOpts.supportsZeroInfNanPreserveF32 = caps.szInfNan32;
    if (caps.independentDenorms && caps.rte32 && caps.denormFlush32) {
        spvOpts.supportedRoundModesF32 |= ir::RoundMode::eNearestEven;
        if (caps.rtz32) spvOpts.supportedRoundModesF32 |= ir::RoundMode::eZero;
        spvOpts.supportedDenormModesF32 |= ir::DenormMode::eFlush;
        if (caps.denormPreserve32) spvOpts.supportedDenormModesF32 |= ir::DenormMode::ePreserve;
    }

    spirv::SpirvBuilder spvBuilder(builder, mapping, spvOpts);
    spvBuilder.buildSpirvBinary();
    out->spirv = spvBuilder.getSpirvBinary();
    out->bindings = std::move(mapping.bindings);
    if (out->spirv.empty()) util::Logger::err("empty SPIR-V");
    return !out->spirv.empty();
}

} // namespace

bool EpiVkCompileShader(const EpiVkShaderSource& src, const EpiVkShaderVariant& variant, const EpiVkShaderCaps& caps,
                        EpiVkCompiledShader* outShader, char* errBuf, size_t errBufSize)
{
    *outShader = EpiVkCompiledShader();
    ErrorLog log;
    const bool ok = CompileToSpirv(src, variant, caps, outShader);
    if (!ok && errBuf && errBufSize)
        snprintf(errBuf, errBufSize, "%s (dwords=%u)", log.text[0] ? log.text : "unknown error", (UINT)src.code.size());
    return ok;
}

static bool CompileContainerToSpirv(EpiVkStage stage, const void* dxbcBytes, size_t dxbcSize,
                                    const EpiVkShaderCaps& caps, EpiVkCompiledShader* out)
{
    if (!dxbcBytes || dxbcSize < 32u) {
        util::Logger::err("invalid container");
        return false;
    }
    dxbc::Converter::Options convOpts = {};
    convOpts.includeDebugNames = false;
    convOpts.boundCheckShaderIo = true;
    convOpts.lowerIcb = false;
    auto irOpt = dxbc::compileShaderToIr(dxbcBytes, dxbcSize, convOpts);
    if (!irOpt) return false;
    ir::Builder& builder = *irOpt;

    const ir::CompileOptions options = LegalizeOptions(caps);
    ir::legalizeIr(builder, options);

    {
        ir::LowerIoPass pass(builder);
        if (stage == EpiVkStage::Ps) pass.resolveUnwrittenPsOutputs();
        if (stage != EpiVkStage::Cs) pass.lowerSampleCountToSpecConstant(EPI_VK_SPEC_SAMPLES);
    }

    EpiVkResourceMapping mapping(stage);
    mapping.AddKinds(builder);

    spirv::SpirvBuilder::Options spvOpts = {};
    spvOpts.includeDebugNames = false;
    spvOpts.maxCbvCount = -1;
    spvOpts.maxTessFactor = caps.maxTessFactor;
    spvOpts.supportsZeroInfNanPreserveF32 = caps.szInfNan32;
    if (caps.independentDenorms && caps.rte32 && caps.denormFlush32) {
        spvOpts.supportedRoundModesF32 |= ir::RoundMode::eNearestEven;
        if (caps.rtz32) spvOpts.supportedRoundModesF32 |= ir::RoundMode::eZero;
        spvOpts.supportedDenormModesF32 |= ir::DenormMode::eFlush;
        if (caps.denormPreserve32) spvOpts.supportedDenormModesF32 |= ir::DenormMode::ePreserve;
    }

    spirv::SpirvBuilder spvBuilder(builder, mapping, spvOpts);
    spvBuilder.buildSpirvBinary();
    out->spirv = spvBuilder.getSpirvBinary();
    out->bindings = std::move(mapping.bindings);
    if (out->spirv.empty()) util::Logger::err("empty SPIR-V");
    return !out->spirv.empty();
}

bool EpiVkCompileDxbcContainer(EpiVkStage stage, const void* dxbcBytes, size_t dxbcSize, const EpiVkShaderCaps& caps,
                               EpiVkCompiledShader* outShader, char* errBuf, size_t errBufSize)
{
    *outShader = EpiVkCompiledShader();
    ErrorLog log;
    const bool ok = CompileContainerToSpirv(stage, dxbcBytes, dxbcSize, caps, outShader);
    if (!ok && errBuf && errBufSize)
        snprintf(errBuf, errBufSize, "%s (bytes=%zu)", log.text[0] ? log.text : "unknown error", dxbcSize);
    return ok;
}
