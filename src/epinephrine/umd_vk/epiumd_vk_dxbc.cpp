// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD - DXBC token stream to SPIR-V compiler (via libdxbc_spv.a).

#include "epiumd_vk_dxbc.h"

#include <dxbc/dxbc_api.h>
#include <dxbc/dxbc_container.h>
#include <dxbc/dxbc_signature.h>
#include <spirv/spirv_builder.h>
#include <spirv/spirv_mapping.h>
#include <util/util_byte_stream.h>
#include <util/util_fourcc.h>

#include <stdio.h>
#include <algorithm>

using namespace dxbc_spv;

namespace {

static dxbc::SignatureSysval MapSysval(D3D10_SB_NAME name, bool isPsOutput)
{
    switch (name) {
    case D3D10_SB_NAME_UNDEFINED:
        return isPsOutput ? dxbc::SignatureSysval::eTarget : dxbc::SignatureSysval::eNone;
    case D3D10_SB_NAME_POSITION:                  return dxbc::SignatureSysval::ePosition;
    case D3D10_SB_NAME_CLIP_DISTANCE:             return dxbc::SignatureSysval::eClipDistance;
    case D3D10_SB_NAME_CULL_DISTANCE:             return dxbc::SignatureSysval::eCullDistance;
    case D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX: return dxbc::SignatureSysval::eRenderTargetArrayIndex;
    case D3D10_SB_NAME_VIEWPORT_ARRAY_INDEX:      return dxbc::SignatureSysval::eViewportIndex;
    case D3D10_SB_NAME_VERTEX_ID:                 return dxbc::SignatureSysval::eVertexId;
    case D3D10_SB_NAME_PRIMITIVE_ID:              return dxbc::SignatureSysval::ePrimitiveId;
    case D3D10_SB_NAME_INSTANCE_ID:               return dxbc::SignatureSysval::eInstanceId;
    case D3D10_SB_NAME_IS_FRONT_FACE:             return dxbc::SignatureSysval::eIsFrontFace;
    case D3D10_SB_NAME_SAMPLE_INDEX:              return dxbc::SignatureSysval::eSampleIndex;
    default:                                      return dxbc::SignatureSysval::eNone;
    }
}

static const char* MapSemanticName(D3D10_SB_NAME name, bool isPsOutput)
{
    switch (name) {
    case D3D10_SB_NAME_UNDEFINED:                 return isPsOutput ? "SV_Target" : "TEXCOORD";
    case D3D10_SB_NAME_POSITION:                  return "SV_Position";
    case D3D10_SB_NAME_CLIP_DISTANCE:             return "SV_ClipDistance";
    case D3D10_SB_NAME_CULL_DISTANCE:             return "SV_CullDistance";
    case D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX: return "SV_RenderTargetArrayIndex";
    case D3D10_SB_NAME_VIEWPORT_ARRAY_INDEX:      return "SV_ViewportArrayIndex";
    case D3D10_SB_NAME_VERTEX_ID:                 return "SV_VertexID";
    case D3D10_SB_NAME_PRIMITIVE_ID:              return "SV_PrimitiveID";
    case D3D10_SB_NAME_INSTANCE_ID:               return "SV_InstanceID";
    case D3D10_SB_NAME_IS_FRONT_FACE:             return "SV_IsFrontFace";
    case D3D10_SB_NAME_SAMPLE_INDEX:              return "SV_SampleIndex";
    default:                                      return "TEXCOORD";
    }
}

static ir::ScalarType MapScalarType(D3D10_SB_REGISTER_COMPONENT_TYPE ct)
{
    switch (ct) {
    case D3D10_SB_REGISTER_COMPONENT_UINT32:  return ir::ScalarType::eU32;
    case D3D10_SB_REGISTER_COMPONENT_SINT32:  return ir::ScalarType::eI32;
    case D3D10_SB_REGISTER_COMPONENT_FLOAT32: return ir::ScalarType::eF32;
    default:                                  return ir::ScalarType::eF32;
    }
}

static void PopulateSignature(
    dxbc::Signature& sig,
    const D3D11_1DDIARG_SIGNATURE_ENTRY2* entries,
    UINT count,
    bool isInput,
    bool isPsOutput)
{
    for (UINT i = 0; i < count; ++i) {
        const D3D11_1DDIARG_SIGNATURE_ENTRY2& e = entries[i];
        const uint32_t mask4 = (uint32_t)(e.Mask & 0xFu);
        // Critical: dxbc_io_map masks input declarations by getUsedComponentMask() (bits [11:8]).
        // For outputs, bits [11:8] is the "never written" mask (0 = all written).
        const uint32_t fullMask = isInput ? (mask4 | (mask4 << 8u)) : mask4;
        const dxbc::SignatureSysval sv = MapSysval(e.SystemValue, isPsOutput);
        const char* semName = MapSemanticName(e.SystemValue, isPsOutput);
        const uint32_t semIdx = (e.SystemValue == D3D10_SB_NAME_UNDEFINED) ? e.Register : 0u;
        const ir::ScalarType st = MapScalarType(e.RegisterComponentType);
        sig.add(dxbc::SignatureEntry(
            semName, semIdx, (int32_t)e.Register, (uint32_t)e.Stream, fullMask, sv, st));
    }
}

static bool BuildSyntheticDxbc(
    const UINT* pCode,
    const D3D11_1DDIARG_STAGE_IO_SIGNATURES* pSig,
    bool isPixel,
    std::vector<uint8_t>& outBytes)
{
    if (!pCode) return false;
    const uint32_t codeDwords = pCode[1];
    if (codeDwords < 2u || codeDwords > 1048576u) return false;
    const uint32_t codeBytes = codeDwords * 4u;

    dxbc::Signature isgn(util::FourCC("ISG1"));
    dxbc::Signature osgn(util::FourCC("OSG1"));
    if (pSig) {
        if (pSig->pInputSignature && pSig->NumInputSignatureEntries > 0)
            PopulateSignature(isgn, pSig->pInputSignature, pSig->NumInputSignatureEntries, true, false);
        if (pSig->pOutputSignature && pSig->NumOutputSignatureEntries > 0)
            PopulateSignature(osgn, pSig->pOutputSignature, pSig->NumOutputSignatureEntries, false, isPixel);
    }

    // Serialize ISG1 and OSG1 chunks via dxbc::Signature::write
    util::ByteWriter isgnW;
    if (!isgn.write(isgnW)) return false;
    auto isgnData = std::move(isgnW).extract();

    util::ByteWriter osgnW;
    if (!osgn.write(osgnW)) return false;
    auto osgnData = std::move(osgnW).extract();

    // Build DXBC header + 3 chunk offsets + ISG1 + OSG1 + SHEX
    const uint32_t chunkCount = 3u;
    const uint32_t headerBytes = 32u + chunkCount * 4u;
    const uint32_t offIsgn = headerBytes;
    const uint32_t offOsgn = offIsgn + (uint32_t)isgnData.size();
    const uint32_t offShex = offOsgn + (uint32_t)osgnData.size();
    const uint32_t totalBytes = offShex + 8u + codeBytes;

    outBytes.resize(totalBytes);
    uint8_t* dst = outBytes.data();
    memset(dst, 0, headerBytes);
    memcpy(dst + 0, "DXBC", 4);
    // hash at [4..20) is ignored by Container::parseHeader()
    const uint32_t ver = 1u;
    memcpy(dst + 20, &ver, 4);
    memcpy(dst + 24, &totalBytes, 4);
    memcpy(dst + 28, &chunkCount, 4);
    memcpy(dst + 32, &offIsgn, 4);
    memcpy(dst + 36, &offOsgn, 4);
    memcpy(dst + 40, &offShex, 4);

    memcpy(dst + offIsgn, isgnData.data(), isgnData.size());
    memcpy(dst + offOsgn, osgnData.data(), osgnData.size());

    // SHEX (works for both SM4 and SM5; Container::getCodeChunk checks SHEX first)
    memcpy(dst + offShex + 0, "SHEX", 4);
    memcpy(dst + offShex + 4, &codeBytes, 4);
    memcpy(dst + offShex + 8, pCode, codeBytes);
    return true;
}

class EpiVkResourceMapping : public spirv::ResourceMapping {
public:
    bool isPixel;
    EpiVkBindingKind srvKinds[32];
    std::vector<EpiVkShaderBinding> bindings;

    explicit EpiVkResourceMapping(bool px) : isPixel(px) {
        for (int i = 0; i < 32; ++i) srvKinds[i] = EpiVkBindingKind::SrvImage;
    }

    spirv::DescriptorBinding mapDescriptor(
        ir::ScalarType type, uint32_t /*regSpace*/, uint32_t regIndex) override
    {
        EpiVkBindingKind kind = EpiVkBindingKind::Cbv;
        switch (type) {
        case ir::ScalarType::eCbv:     kind = EpiVkBindingKind::Cbv; break;
        case ir::ScalarType::eSampler: kind = EpiVkBindingKind::Sampler; break;
        case ir::ScalarType::eSrv:
            kind = (regIndex < 32u) ? srvKinds[regIndex] : EpiVkBindingKind::SrvImage;
            break;
        default:
            kind = EpiVkBindingKind::SrvStorageBuffer;
            break;
        }
        const uint32_t bind = EpiVkBindingIndex(isPixel, kind, regIndex);
        const VkShaderStageFlags stg = isPixel ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;

        bool exists = false;
        for (const auto& b : bindings) {
            if (b.binding == bind) { exists = true; break; }
        }
        if (!exists) {
            bindings.push_back({ bind, regIndex, kind, stg });
        }
        return spirv::DescriptorBinding{ 0u, bind };
    }

    uint32_t mapPushData(ir::ShaderStageMask /*stages*/) override { return 0u; }
};

// DXGI_FORMAT_A8_UNORM is backed by VK_FORMAT_R8_UNORM, so component 0 of render target 0 has to receive the alpha the
// shader writes. The converter emits one scalar OutputStore per component, with the component index as a constant
// address; whole-vector stores have no address. Both forms are handled.
static void RewritePsOutputForA8(ir::Builder& builder)
{
    ir::SsaDef alphaDecl = {};
    uint32_t alphaBase = 0, alphaCount = 0;
    std::vector<ir::SsaDef> otherDecls;

    for (const auto& op : builder) {
        if (op.getOpCode() != ir::OpCode::eDclOutput || !op.getType().isBasicType()) continue;
        if (uint32_t(op.getOperand(1u)) != 0u) continue;
        const uint32_t comp = uint32_t(op.getOperand(2u));
        const uint32_t n = op.getType().getBaseType(0u).getVectorSize();
        if (!alphaDecl && comp <= 3u && comp + n > 3u) {
            alphaDecl = op.getDef();
            alphaBase = comp;
            alphaCount = n;
        } else {
            otherDecls.push_back(op.getDef());
        }
    }
    if (!alphaDecl) return;

    std::vector<ir::SsaDef> stores;
    for (const auto& op : builder) {
        if (op.getOpCode() == ir::OpCode::eOutputStore && ir::SsaDef(op.getOperand(0u)) == alphaDecl)
            stores.push_back(op.getDef());
    }

    const uint32_t alphaIndex = 3u - alphaBase;
    const ir::ScalarType sc = builder.getOp(alphaDecl).getType().getBaseType(0u).getBaseType();
    const bool moveDecl = (alphaBase != 0u);

    if (moveDecl) {
        // Alpha is declared apart from .r: shift the other components up and put a scalar alpha output at component 0.
        for (ir::SsaDef def : otherDecls) {
            const ir::Op old = builder.getOp(def);
            ir::Op dcl(ir::OpCode::eDclOutput, old.getType());
            dcl.addOperand(old.getOperand(0u)).addOperand(0u).addOperand(uint32_t(old.getOperand(2u)) + 1u);
            for (uint32_t i = 3u; i < old.getOperandCount(); ++i) dcl.addOperand(old.getOperand(i));
            builder.rewriteOp(def, std::move(dcl));
        }
        const ir::Op old = builder.getOp(alphaDecl);
        ir::Op dcl(ir::OpCode::eDclOutput, ir::BasicType(sc, 1u));
        dcl.addOperand(old.getOperand(0u)).addOperand(0u).addOperand(0u);
        for (uint32_t i = 3u; i < old.getOperandCount(); ++i) dcl.addOperand(old.getOperand(i));
        builder.rewriteOp(alphaDecl, std::move(dcl));
    }

    for (ir::SsaDef stDef : stores) {
        const ir::Op stOp = builder.getOp(stDef);
        const ir::SsaDef addr = ir::SsaDef(stOp.getOperand(1u));
        const ir::SsaDef val = ir::SsaDef(stOp.getOperand(2u));

        if (addr) {
            const ir::Op addrOp = builder.getOp(addr);
            if (!addrOp.isConstant()) continue;
            const uint32_t index = uint32_t(addrOp.getOperand(0u));
            if (moveDecl) {
                if (index == alphaIndex) builder.rewriteOp(stDef, ir::Op::OutputStore(alphaDecl, ir::SsaDef(), val));
                else builder.remove(stDef);
            } else if (index == alphaIndex) {
                builder.addBefore(stDef, ir::Op::OutputStore(alphaDecl, builder.makeConstant(0u), val));
            } else if (index == 0u) {
                builder.remove(stDef);
            }
            continue;
        }

        const ir::Type valType = builder.getOp(val).getType();
        if (!valType.isVectorType() || valType.getBaseType(0u).getVectorSize() != alphaCount) continue;
        const ir::SsaDef alpha = builder.addBefore(stDef, ir::Op::CompositeExtract(sc, val, builder.makeConstant(alphaIndex)));
        if (moveDecl) {
            builder.rewriteOp(stDef, ir::Op::OutputStore(alphaDecl, ir::SsaDef(), alpha));
        } else {
            const ir::SsaDef splat = builder.addBefore(stDef, ir::Op::CompositeConstruct(ir::BasicType(sc, 4u), alpha, alpha, alpha, alpha));
            builder.rewriteOp(stDef, ir::Op::OutputStore(alphaDecl, ir::SsaDef(), splat));
        }
    }
}

} // namespace

bool EpiVkCompileDxbcToSpirv(
    const UINT* pCode,
    const D3D11_1DDIARG_STAGE_IO_SIGNATURES* pSignatures,
    bool isPixel,
    bool dualSource,
    bool a8Rtv0,
    EpiVkCompiledShader* outShader,
    char* errBuf,
    size_t errBufSize)
{
    if (!outShader) return false;
    outShader->spirv.clear();
    outShader->bindings.clear();
    outShader->isPixel = isPixel;
    outShader->dualSource = dualSource;
    outShader->a8Rtv0 = a8Rtv0;

    std::vector<uint8_t> dxbcBytes;
    if (!BuildSyntheticDxbc(pCode, pSignatures, isPixel, dxbcBytes)) {
        if (errBuf && errBufSize) snprintf(errBuf, errBufSize, "BuildSyntheticDxbc failed");
        return false;
    }

    dxbc::Converter::Options convOpts = {};
    convOpts.includeDebugNames = false;
    convOpts.boundCheckShaderIo = true;
    convOpts.lowerIcb = false;

    ir::CompileOptions compOpts = {};
    auto irOpt = dxbc::compileShaderToLegalizedIr(dxbcBytes.data(), dxbcBytes.size(), convOpts, compOpts);
    if (!irOpt) {
        if (errBuf && errBufSize) snprintf(errBuf, errBufSize, "compileShaderToLegalizedIr failed (dwords=%u)", pCode ? pCode[1] : 0u);
        return false;
    }

    if (isPixel && a8Rtv0) {
        RewritePsOutputForA8(*irOpt);
    }

    // Inspect declared SRV resource kinds so DescriptorSetLayout uses exact VkDescriptorType.
    EpiVkResourceMapping mapping(isPixel);
    for (const auto& op : *irOpt) {
        if (op.getOpCode() == ir::OpCode::eDclSrv) {
            const uint32_t regIdx = uint32_t(op.getOperand(2u));
            const auto kind = ir::ResourceKind(op.getOperand(4u));
            if (regIdx < 32u) {
                if (kind == ir::ResourceKind::eBufferRaw || kind == ir::ResourceKind::eBufferStructured)
                    mapping.srvKinds[regIdx] = EpiVkBindingKind::SrvStorageBuffer;
                else if (kind == ir::ResourceKind::eBufferTyped)
                    mapping.srvKinds[regIdx] = EpiVkBindingKind::SrvTexelBuffer;
                else
                    mapping.srvKinds[regIdx] = EpiVkBindingKind::SrvImage;
            }
        }
    }

    spirv::SpirvBuilder::Options spvOpts = {};
    spvOpts.includeDebugNames = false;
    spvOpts.dualSourceBlending = isPixel && dualSource;
    spvOpts.maxCbvCount = -1;

    spirv::SpirvBuilder spvBuilder(*irOpt, mapping, spvOpts);
    spvBuilder.buildSpirvBinary();
    outShader->spirv = spvBuilder.getSpirvBinary();
    outShader->bindings = std::move(mapping.bindings);

    if (outShader->spirv.empty()) {
        if (errBuf && errBufSize) snprintf(errBuf, errBufSize, "SpirvBuilder produced empty SPIR-V");
        return false;
    }
    return true;
}
