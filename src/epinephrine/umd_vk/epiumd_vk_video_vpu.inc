// SPDX-License-Identifier: MIT
// Default SoC-agnostic VPU hardware decode backend (EpiVideoBackend).
// Discovers any compatible VPU driver dynamically via CM_Get_Device_Interface_ListW on EPI_VPU_DEVINTERFACE_GUID
// (with \\.\EpiVenus fallback) and communicates strictly through the generic IOCTL ABI v5.
// Part of epiumd_vk_dev.cpp.

#include "epiumd_vk_vpu_abi.h"

struct EpiVpuBackendCtx {
    WCHAR devicePath[512] = {};
    bool pathValid = false;
    EpiVideoBackendCaps caps = {};
    uint32_t defaultOppIndex = 0;
    uint32_t maxOppIndex = 0;
};

struct EpiVpuSession {
    HANDLE hDev = INVALID_HANDLE_VALUE;
    uint32_t sessionId = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t nv12Size = 0;
    bool decodeOrderActive = false;
    std::vector<uint8_t> submitBuf;
    std::vector<uint8_t> dequeueBuf;
};

static uint32_t EpiVpuMapWireCodecMask(uint32_t wireMask)
{
    uint32_t out = 0u;
    if (wireMask & EPI_VPU_CODEC_H264) out |= EPI_VDEC_CODEC_H264;
    if (wireMask & EPI_VPU_CODEC_HEVC) out |= EPI_VDEC_CODEC_HEVC;
    if (wireMask & EPI_VPU_CODEC_VP9)  out |= EPI_VDEC_CODEC_VP9;
    if (wireMask & EPI_VPU_CODEC_VP8)  out |= EPI_VDEC_CODEC_VP8;
    return out;
}

static uint32_t EpiVpuToWireCodec(uint32_t codec)
{
    switch (codec) {
    case EPI_VDEC_CODEC_H264: return EPI_VPU_CODEC_H264;
    case EPI_VDEC_CODEC_HEVC: return EPI_VPU_CODEC_HEVC;
    case EPI_VDEC_CODEC_VP9:  return EPI_VPU_CODEC_VP9;
    case EPI_VDEC_CODEC_VP8:  return EPI_VPU_CODEC_VP8;
    default:                  return 0u;
    }
}

static bool EpiVpuDiscoverDevicePath(WCHAR outPath[512])
{
    outPath[0] = L'\0';
    typedef ULONG (WINAPI* PFN_CM_LIST_SIZE)(PULONG, LPGUID, PCWSTR, ULONG);
    typedef ULONG (WINAPI* PFN_CM_LIST)(LPGUID, PCWSTR, PWSTR, ULONG, ULONG);

    HMODULE cfg = LoadLibraryExW(L"cfgmgr32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (cfg) {
        auto pSize = reinterpret_cast<PFN_CM_LIST_SIZE>(GetProcAddress(cfg, "CM_Get_Device_Interface_List_SizeW"));
        auto pList = reinterpret_cast<PFN_CM_LIST>(GetProcAddress(cfg, "CM_Get_Device_Interface_ListW"));
        if (pSize && pList) {
            GUID guid = EPI_VPU_DEVINTERFACE_GUID;
            ULONG len = 0;
            if (pSize(&len, &guid, nullptr, 0u /*CM_GET_DEVICE_INTERFACE_LIST_PRESENT*/) == 0u && len > 1u) {
                std::vector<WCHAR> multi(len, L'\0');
                if (pList(&guid, nullptr, multi.data(), len, 0u) == 0u && multi[0] != L'\0') {
                    wcsncpy_s(outPath, 512, multi.data(), _TRUNCATE);
                    FreeLibrary(cfg);
                    return true;
                }
            }
        }
        FreeLibrary(cfg);
    }

    // Fallback symbolic link if cfgmgr32 is unavailable inside a restricted sandbox.
    wcsncpy_s(outPath, 512, L"\\\\.\\EpiVenus", _TRUNCATE);
    return true;
}

static HANDLE EpiVpuOpenHandle(const WCHAR* path)
{
    if (!path || !path[0]) return INVALID_HANDLE_VALUE;
    return CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}

static bool EpiVpuProbeCapabilities(void* ctxVoid, EpiVideoBackendCaps* outCaps)
{
    auto* ctx = static_cast<EpiVpuBackendCtx*>(ctxVoid);
    if (!ctx || !outCaps) return false;
    *outCaps = EpiVideoBackendCaps();

    if (!ctx->pathValid && !EpiVpuDiscoverDevicePath(ctx->devicePath)) return false;
    HANDLE h = EpiVpuOpenHandle(ctx->devicePath);
    if (h == INVALID_HANDLE_VALUE) {
        // Retry symbolic link fallback if PnP interface path failed to open.
        if (_wcsicmp(ctx->devicePath, L"\\\\.\\EpiVenus") != 0) {
            h = EpiVpuOpenHandle(L"\\\\.\\EpiVenus");
            if (h != INVALID_HANDLE_VALUE) wcsncpy_s(ctx->devicePath, 512, L"\\\\.\\EpiVenus", _TRUNCATE);
        }
    }
    if (h == INVALID_HANDLE_VALUE) return false;

    EPI_VPU_INFO_OUT info = {};
    DWORD ret = 0;
    const BOOL ok = DeviceIoControl(h, EPI_VPU_IOCTL_GET_INFO, nullptr, 0u, &info, sizeof(info), &ret, nullptr);
    CloseHandle(h);
    if (!ok || ret < sizeof(info) || info.abiVersion != EPI_VPU_ABI_VERSION) {
        EpiVkLog("VPU probe rejected: ok=%d ret=%lu abi=%u", (int)ok, ret, info.abiVersion);
        return false;
    }

    ctx->pathValid = true;
    ctx->defaultOppIndex = info.defaultOppIndex;
    ctx->maxOppIndex = info.maxOppIndex;
    EpiVideoBackendCaps c = {};
    c.abiVersion = info.abiVersion;
    c.codecMask = EpiVpuMapWireCodecMask(info.supportedDecCodecs);
    c.outputFormatMask = EPI_VDEC_FMT_NV12;
    c.maxWidth = info.maxWidth ? info.maxWidth : 1920u;
    c.maxHeight = info.maxHeight ? info.maxHeight : 1088u;
    c.minDpbBuffers = 4u;
    c.supportsRawBitstream = (c.codecMask != 0u);
    c.supportsDecodeOrder = (info.capFlags & EPI_VPU_CAP_DECODE_ORDER) != 0u;
    ctx->caps = c;
    *outCaps = c;
    EpiVkLog("VPU probe OK: %s abi=%u codecs=0x%X max=%ux%u capFlags=0x%X opp=%u/%u",
             info.socName, info.abiVersion, info.supportedDecCodecs, c.maxWidth, c.maxHeight,
             info.capFlags, info.defaultOppIndex, info.maxOppIndex);
    return c.codecMask != 0u;
}

static bool EpiVpuOpenSession(void* ctxVoid, const EpiVideoSessionDesc* desc,
                              void** outSession, EpiVideoSessionInfo* outInfo)
{
    auto* ctx = static_cast<EpiVpuBackendCtx*>(ctxVoid);
    if (!ctx || !desc || !outSession) return false;
    *outSession = nullptr;
    if (outInfo) *outInfo = EpiVideoSessionInfo();

    const uint32_t wireCodec = EpiVpuToWireCodec(desc->codec);
    if (!wireCodec) return false;

    HANDLE h = EpiVpuOpenHandle(ctx->devicePath);
    if (h == INVALID_HANDLE_VALUE) {
        EpiVkLog("VPU OpenSession: CreateFile failed err=%lu", GetLastError());
        return false;
    }

    const uint32_t preferredOpp = (ctx->maxOppIndex >= 1u) ? 1u : 0u;
    const uint32_t opps[2] = { preferredOpp, 0u };
    const int oppTries = (preferredOpp > 0u) ? 2 : 1;

    EPI_VPU_DEC_OPEN_OUT openOut = {};
    BOOL ok = FALSE;
    DWORD ret = 0;
    for (int i = 0; i < oppTries; ++i) {
        EPI_VPU_DEC_OPEN_IN openIn = {};
        openIn.abiVersion = EPI_VPU_ABI_VERSION;
        openIn.codec = wireCodec;
        openIn.initWidth = desc->width ? desc->width : 1280u;
        openIn.initHeight = desc->height ? desc->height : 720u;
        openIn.oppIndex = opps[i];
        openIn.flags = desc->requestDecodeOrder ? EPI_VPU_OPEN_FLAG_DECODE_ORDER : 0u;
        memset(&openOut, 0, sizeof(openOut));
        ok = DeviceIoControl(h, EPI_VPU_IOCTL_DEC_OPEN, &openIn, sizeof(openIn),
                             &openOut, sizeof(openOut), &ret, nullptr);
        if (ok && ret >= sizeof(openOut) && openOut.ntStatus == 0u && openOut.sessionId != 0u) break;
        EpiVkLog("VPU DEC_OPEN attempt opp=%u failed: ok=%d ret=%lu codec=0x%X %ux%u nt=0x%08X raw=0x%08X step=%u sid=%u err=%lu",
                 opps[i], (int)ok, ret, wireCodec, openIn.initWidth, openIn.initHeight,
                 openOut.ntStatus, openOut.rawError, openOut.failStep, openOut.sessionId, GetLastError());
        ok = FALSE;
    }
    if (!ok) {
        CloseHandle(h);
        return false;
    }

    auto* s = new EpiVpuSession();
    s->hDev = h;
    s->sessionId = openOut.sessionId;
    s->width = openOut.width ? openOut.width : desc->width;
    s->height = openOut.height ? openOut.height : desc->height;
    s->nv12Size = openOut.nv12Size;
    s->decodeOrderActive = (openOut.flags & EPI_VPU_OPEN_OUT_DECODE_ACTIVE) != 0u;
    const size_t minFrame = (size_t)std::max<uint32_t>(s->width, 1280u) *
                            (size_t)std::max<uint32_t>(s->height, 720u) * 3u / 2u;
    s->dequeueBuf.resize(sizeof(EPI_VPU_DEC_DEQUEUE_OUT) + std::max<size_t>(s->nv12Size, minFrame) + 65536u);

    if (outInfo) {
        outInfo->width = s->width;
        outInfo->height = s->height;
        outInfo->nv12Size = s->nv12Size;
        outInfo->decodeOrderActive = s->decodeOrderActive;
    }
    *outSession = s;
    EpiVkLog("VPU DEC_OPEN OK: sid=%u codec=0x%X %ux%u flags=0x%X decodeOrder=%d",
             s->sessionId, wireCodec, s->width, s->height, openOut.flags, (int)s->decodeOrderActive);
    return true;
}

static bool EpiVpuSubmitAccessUnit(void* /*ctxVoid*/, void* sessionVoid, const void* data, size_t size,
                                   uint64_t pts, uint64_t userTag, uint32_t flags, EpiVideoSubmitResult* outRes)
{
    auto* s = static_cast<EpiVpuSession*>(sessionVoid);
    if (outRes) *outRes = EpiVideoSubmitResult();
    if (!s || s->hDev == INVALID_HANDLE_VALUE || (!data && size > 0u)) return false;

    const size_t total = sizeof(EPI_VPU_DEC_SUBMIT_IN) + size;
    if (s->submitBuf.size() < total) s->submitBuf.resize(total);
    EPI_VPU_DEC_SUBMIT_IN hdr = {};
    hdr.sessionId = s->sessionId;
    if (flags & EPI_VDEC_SUBMIT_CONFIG) hdr.flags |= EPI_VPU_FRAME_CODECCONFIG;
    if (flags & EPI_VDEC_SUBMIT_END_OF_SEQ) hdr.flags |= EPI_VPU_FRAME_EOS;
    hdr.timestampUs = pts;
    hdr.dataBytes = (uint32_t)size;
    hdr.timeoutMs = 1500u;
    hdr.userTag = userTag;
    memcpy(s->submitBuf.data(), &hdr, sizeof(hdr));
    if (size > 0u) memcpy(s->submitBuf.data() + sizeof(hdr), data, size);

    EPI_VPU_DEC_SUBMIT_OUT subOut = {};
    DWORD ret = 0;
    const BOOL ok = DeviceIoControl(s->hDev, EPI_VPU_IOCTL_DEC_SUBMIT,
                                    s->submitBuf.data(), (DWORD)total,
                                    &subOut, sizeof(subOut), &ret, nullptr);
    if (!ok || ret < sizeof(subOut) || subOut.ntStatus != 0u) {
        EpiVkLog("VPU DEC_SUBMIT failed: sid=%u bytes=%zu nt=0x%08X step=%u err=%lu",
                 s->sessionId, size, subOut.ntStatus, subOut.failStep, GetLastError());
        return false;
    }
    if (subOut.width && subOut.height) {
        s->width = subOut.width;
        s->height = subOut.height;
    }
    if (subOut.nv12Size) s->nv12Size = subOut.nv12Size;
    if (outRes) {
        outRes->readyFrames = subOut.readyFrames;
        outRes->reconfigCount = subOut.reconfigCount;
        outRes->width = subOut.width;
        outRes->height = subOut.height;
        outRes->nv12Size = subOut.nv12Size;
        outRes->eosReached = subOut.eosReached != 0u;
    }
    return true;
}

static bool EpiVpuDequeueFrame(void* /*ctxVoid*/, void* sessionVoid, EpiVideoFrameOut* outFrame, uint32_t timeoutMs)
{
    auto* s = static_cast<EpiVpuSession*>(sessionVoid);
    if (!s || s->hDev == INVALID_HANDLE_VALUE || !outFrame) return false;
    *outFrame = EpiVideoFrameOut();

    const size_t minNeed = sizeof(EPI_VPU_DEC_DEQUEUE_OUT) +
                           std::max<size_t>(s->nv12Size, (size_t)s->width * s->height * 3u / 2u) + 65536u;
    if (s->dequeueBuf.size() < minNeed) s->dequeueBuf.resize(minNeed);

    EPI_VPU_DEC_DEQUEUE_IN in = {};
    in.sessionId = s->sessionId;
    in.timeoutMs = timeoutMs;
    in.packTightNv12 = 1u;

    for (int attempt = 0; attempt < 3; ++attempt) {
        DWORD ret = 0;
        const BOOL ok = DeviceIoControl(s->hDev, EPI_VPU_IOCTL_DEC_DEQUEUE,
                                        &in, sizeof(in),
                                        s->dequeueBuf.data(), (DWORD)s->dequeueBuf.size(),
                                        &ret, nullptr);
        if (!ok) {
            const DWORD err = GetLastError();
            if (err == ERROR_MORE_DATA || err == ERROR_INSUFFICIENT_BUFFER) {
                s->dequeueBuf.resize(s->dequeueBuf.size() * 2u);
                continue;
            }
            EpiVkLog("VPU DEC_DEQUEUE failed: sid=%u err=%lu", s->sessionId, err);
            return false;
        }
        if (ret < sizeof(EPI_VPU_DEC_DEQUEUE_OUT)) return false;
        EPI_VPU_DEC_DEQUEUE_OUT hdr = {};
        memcpy(&hdr, s->dequeueBuf.data(), sizeof(hdr));
        if (hdr.ntStatus != 0u || !hdr.hasFrame) return false;
        if (ret < sizeof(hdr) + hdr.payloadBytes) return false;
        const uint32_t cw = hdr.width;
        const uint32_t ch = hdr.height;
        const size_t yBytes = (size_t)cw * ch;
        const size_t uvBytes = (size_t)cw * ((ch + 1u) / 2u);
        if (cw == 0u || ch == 0u || hdr.payloadBytes < yBytes + uvBytes) return false;

        const uint8_t* payload = s->dequeueBuf.data() + sizeof(hdr);
        const uint32_t cx = (hdr.cropX < cw) ? hdr.cropX : 0u;
        const uint32_t cy = (hdr.cropY < ch) ? hdr.cropY : 0u;
        const uint32_t visW = hdr.cropW ? std::min(hdr.cropW, cw - cx) : (cw - cx);
        const uint32_t visH = hdr.cropH ? std::min(hdr.cropH, ch - cy) : (ch - cy);
        outFrame->yPlane = payload + (size_t)cy * cw + cx;
        outFrame->uvPlane = payload + yBytes + (size_t)(cy / 2u) * cw + (cx & ~1u);
        outFrame->codedWidth = cw;
        outFrame->codedHeight = ch;
        outFrame->width = visW;
        outFrame->height = visH;
        outFrame->yStride = cw;
        outFrame->uvStride = cw;
        outFrame->pts = hdr.timestampUs;
        outFrame->userTag = hdr.userTag;
        outFrame->pictureType = hdr.pictureType;
        outFrame->flags = hdr.flags;
        outFrame->readyRemaining = hdr.readyRemaining;
        return true;
    }
    return false;
}

static void EpiVpuFlush(void* /*ctxVoid*/, void* sessionVoid)
{
    auto* s = static_cast<EpiVpuSession*>(sessionVoid);
    if (!s || s->hDev == INVALID_HANDLE_VALUE) return;
    EPI_VPU_DEC_SESSION_ID_IN in = { s->sessionId, 0u };
    DWORD ret = 0;
    (void)DeviceIoControl(s->hDev, EPI_VPU_IOCTL_DEC_FLUSH, &in, sizeof(in), nullptr, 0u, &ret, nullptr);
}

static void EpiVpuCloseSession(void* /*ctxVoid*/, void* sessionVoid)
{
    auto* s = static_cast<EpiVpuSession*>(sessionVoid);
    if (!s) return;
    if (s->hDev != INVALID_HANDLE_VALUE) {
        EPI_VPU_DEC_SESSION_ID_IN in = { s->sessionId, 0u };
        DWORD ret = 0;
        (void)DeviceIoControl(s->hDev, EPI_VPU_IOCTL_DEC_CLOSE, &in, sizeof(in), nullptr, 0u, &ret, nullptr);
        CloseHandle(s->hDev);
        s->hDev = INVALID_HANDLE_VALUE;
    }
    delete s;
}

static void EpiVpuDestroy(void* ctxVoid)
{
    delete static_cast<EpiVpuBackendCtx*>(ctxVoid);
}

static bool EpiVpuInitBackend(EpiVideoBackend* out)
{
    if (!out) return false;
    auto* ctx = new EpiVpuBackendCtx();
    EpiVideoBackend b = {};
    b.ctx = ctx;
    b.ProbeCapabilities = EpiVpuProbeCapabilities;
    b.OpenSession = EpiVpuOpenSession;
    b.SubmitAccessUnit = EpiVpuSubmitAccessUnit;
    b.DequeueFrame = EpiVpuDequeueFrame;
    b.Flush = EpiVpuFlush;
    b.CloseSession = EpiVpuCloseSession;
    b.Destroy = EpiVpuDestroy;
    *out = b;
    return true;
}
