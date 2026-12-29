// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - Milestone C:
//   1. RM692E5 Visionox <DSIInitSequence> exact 106-command table & LP DMA chunker (W-7b-2 R5)
//   2. EpiDeepStandby 0/1/2/3 boot-strike & rollback state machine (W-7b-2 safety gate)
//   3. C0 FOD Global HBM (0x51 0x0F 0xFE) brightness-preservation & 10 s safety watchdog
//
// Kernel-safe, zero-FP, zero-CRT header: identical logic compiles into Epinephrine.sys and host unit tests.
//
// Source of truth for RM692E5 init sequence:
//   silicium/Device-Binaries/spacewar/RawFiles/Panel_rm692e5_fhd_plus_120hz_dsc_cmd.xml (<DSIInitSequence>)
//   Cross-checked against dsi-panel-rm692e5-visionox-fhd-plus-120hz-cmd.dtsi (qcom,mdss-dsi-on-command).
//   Exact verified count: 106 DCS commands + 2 wait barriers (SLEEP_OUT -> 60 ms, DISPLAY_ON -> 20 ms).
#pragma once

#include "epi_refresh.hxx"

// ============================================================================
// 1. RM692E5 <DSIInitSequence> Table & LP CMD DMA Chunker
// ============================================================================

#define EPI_DCS_TYPE_SHORT_0        0x05u   // DCS short write, 0 parameters
#define EPI_DCS_TYPE_SHORT_1        0x15u   // DCS short write, 1 parameter
#define EPI_DCS_TYPE_LONG           0x39u   // DCS long write (len >= 3)

#define EPI_DSI_DMA_FLAG_LONG       0x40u   // MSM DSI CMD DMA: long packet
#define EPI_DSI_DMA_FLAG_LAST       0x80u   // MSM DSI CMD DMA: last packet in DMA burst
#define EPI_DSI_DMA_MAX_BYTES       4096u   // 1 non-cached page (pDsi->Buf)
#define EPI_DSI_DMA_PAD_BYTE        0xFFu   // matches epi_dsi.cxx:300

struct EPI_DCS_CMD
{
    unsigned char DsiType;   // EPI_DCS_TYPE_SHORT_0 / SHORT_1 / LONG
    unsigned char WaitMs;    // post-command delay barrier in ms (0 = batchable with next command)
    unsigned char Len;       // payload byte count (1..4)
    unsigned char Data[4];   // DCS command + parameters
};

#define EPI_RM692E5_IDX_REFRESH     1u      // Page 0x40, reg 0xBD <00|06|07>
#define EPI_RM692E5_IDX_DSC_START   3u      // Page 0xD2, reg 0x50..0xAA + 0xA0 (88 DSC PPS commands)
#define EPI_RM692E5_DSC_PPS_COUNT   88u
#define EPI_RM692E5_IDX_BRIGHTNESS  103u    // Page 0x00, reg 0x51 <hi> <lo> (3 bytes -> DCS long write 0x39)
#define EPI_RM692E5_IDX_SLEEP_OUT   104u    // DCS 0x11 SLEEP_OUT + 60 ms wait (XML 0x32=50 ms + 10 ms margin)
#define EPI_RM692E5_IDX_DISPLAY_ON  105u    // DCS 0x29 DISPLAY_ON + 20 ms wait

// Exact 106-command RM692E5 Visionox 1080x2400 120 Hz DSC 1.1 init sequence from spacewar PCFG XML.
static const EPI_DCS_CMD g_EpiRm692e5InitSeq[] =
{
    // --- Refresh Rate Page (FE 40) ---
    { 0x15,  0, 2, { 0xFE, 0x40, 0x00, 0x00 } }, // [  0] Page 0x40
    { 0x15,  0, 2, { 0xBD, 0x00, 0x00, 0x00 } }, // [  1] Refresh code (patched: 60Hz=00, 90Hz=06, 120Hz=07)

    // --- DSC 1.1 PPS Page (FE D2): 88 exact register writes (50..56, 58..9F, A2..A7, A9..AA, A0=80) ---
    { 0x15,  0, 2, { 0xFE, 0xD2, 0x00, 0x00 } }, // [  2] Page 0xD2
    { 0x15,  0, 2, { 0x50, 0x11, 0x00, 0x00 } }, // [  3]
    { 0x15,  0, 2, { 0x51, 0xAB, 0x00, 0x00 } }, // [  4]
    { 0x15,  0, 2, { 0x52, 0x30, 0x00, 0x00 } }, // [  5]
    { 0x15,  0, 2, { 0x53, 0x09, 0x00, 0x00 } }, // [  6]
    { 0x15,  0, 2, { 0x54, 0x60, 0x00, 0x00 } }, // [  7]
    { 0x15,  0, 2, { 0x55, 0x04, 0x00, 0x00 } }, // [  8]
    { 0x15,  0, 2, { 0x56, 0x38, 0x00, 0x00 } }, // [  9]
    { 0x15,  0, 2, { 0x58, 0x00, 0x00, 0x00 } }, // [ 10]
    { 0x15,  0, 2, { 0x59, 0x14, 0x00, 0x00 } }, // [ 11]
    { 0x15,  0, 2, { 0x5A, 0x02, 0x00, 0x00 } }, // [ 12]
    { 0x15,  0, 2, { 0x5B, 0x1C, 0x00, 0x00 } }, // [ 13]
    { 0x15,  0, 2, { 0x5C, 0x02, 0x00, 0x00 } }, // [ 14]
    { 0x15,  0, 2, { 0x5D, 0x00, 0x00, 0x00 } }, // [ 15]
    { 0x15,  0, 2, { 0x5E, 0x20, 0x00, 0x00 } }, // [ 16]
    { 0x15,  0, 2, { 0x5F, 0x01, 0x00, 0x00 } }, // [ 17]
    { 0x15,  0, 2, { 0x60, 0xE8, 0x00, 0x00 } }, // [ 18]
    { 0x15,  0, 2, { 0x61, 0x00, 0x00, 0x00 } }, // [ 19]
    { 0x15,  0, 2, { 0x62, 0x07, 0x00, 0x00 } }, // [ 20]
    { 0x15,  0, 2, { 0x63, 0x0C, 0x00, 0x00 } }, // [ 21]
    { 0x15,  0, 2, { 0x64, 0x05, 0x00, 0x00 } }, // [ 22]
    { 0x15,  0, 2, { 0x65, 0x0E, 0x00, 0x00 } }, // [ 23]
    { 0x15,  0, 2, { 0x66, 0x05, 0x00, 0x00 } }, // [ 24]
    { 0x15,  0, 2, { 0x67, 0x16, 0x00, 0x00 } }, // [ 25]
    { 0x15,  0, 2, { 0x68, 0x18, 0x00, 0x00 } }, // [ 26]
    { 0x15,  0, 2, { 0x69, 0x00, 0x00, 0x00 } }, // [ 27]
    { 0x15,  0, 2, { 0x6A, 0x10, 0x00, 0x00 } }, // [ 28]
    { 0x15,  0, 2, { 0x6B, 0xF0, 0x00, 0x00 } }, // [ 29]
    { 0x15,  0, 2, { 0x6C, 0x07, 0x00, 0x00 } }, // [ 30]
    { 0x15,  0, 2, { 0x6D, 0x10, 0x00, 0x00 } }, // [ 31]
    { 0x15,  0, 2, { 0x6E, 0x20, 0x00, 0x00 } }, // [ 32]
    { 0x15,  0, 2, { 0x6F, 0x00, 0x00, 0x00 } }, // [ 33]
    { 0x15,  0, 2, { 0x70, 0x06, 0x00, 0x00 } }, // [ 34]
    { 0x15,  0, 2, { 0x71, 0x0F, 0x00, 0x00 } }, // [ 35]
    { 0x15,  0, 2, { 0x72, 0x0F, 0x00, 0x00 } }, // [ 36]
    { 0x15,  0, 2, { 0x73, 0x33, 0x00, 0x00 } }, // [ 37]
    { 0x15,  0, 2, { 0x74, 0x0E, 0x00, 0x00 } }, // [ 38]
    { 0x15,  0, 2, { 0x75, 0x1C, 0x00, 0x00 } }, // [ 39]
    { 0x15,  0, 2, { 0x76, 0x2A, 0x00, 0x00 } }, // [ 40]
    { 0x15,  0, 2, { 0x77, 0x38, 0x00, 0x00 } }, // [ 41]
    { 0x15,  0, 2, { 0x78, 0x46, 0x00, 0x00 } }, // [ 42]
    { 0x15,  0, 2, { 0x79, 0x54, 0x00, 0x00 } }, // [ 43]
    { 0x15,  0, 2, { 0x7A, 0x62, 0x00, 0x00 } }, // [ 44]
    { 0x15,  0, 2, { 0x7B, 0x69, 0x00, 0x00 } }, // [ 45]
    { 0x15,  0, 2, { 0x7C, 0x70, 0x00, 0x00 } }, // [ 46]
    { 0x15,  0, 2, { 0x7D, 0x77, 0x00, 0x00 } }, // [ 47]
    { 0x15,  0, 2, { 0x7E, 0x79, 0x00, 0x00 } }, // [ 48]
    { 0x15,  0, 2, { 0x7F, 0x7B, 0x00, 0x00 } }, // [ 49]
    { 0x15,  0, 2, { 0x80, 0x7D, 0x00, 0x00 } }, // [ 50]
    { 0x15,  0, 2, { 0x81, 0x7E, 0x00, 0x00 } }, // [ 51]
    { 0x15,  0, 2, { 0x82, 0x01, 0x00, 0x00 } }, // [ 52]
    { 0x15,  0, 2, { 0x83, 0x02, 0x00, 0x00 } }, // [ 53]
    { 0x15,  0, 2, { 0x84, 0x22, 0x00, 0x00 } }, // [ 54]
    { 0x15,  0, 2, { 0x85, 0x00, 0x00, 0x00 } }, // [ 55]
    { 0x15,  0, 2, { 0x86, 0x2A, 0x00, 0x00 } }, // [ 56]
    { 0x15,  0, 2, { 0x87, 0x40, 0x00, 0x00 } }, // [ 57]
    { 0x15,  0, 2, { 0x88, 0x2A, 0x00, 0x00 } }, // [ 58]
    { 0x15,  0, 2, { 0x89, 0xBE, 0x00, 0x00 } }, // [ 59]
    { 0x15,  0, 2, { 0x8A, 0x3A, 0x00, 0x00 } }, // [ 60]
    { 0x15,  0, 2, { 0x8B, 0xFC, 0x00, 0x00 } }, // [ 61]
    { 0x15,  0, 2, { 0x8C, 0x3A, 0x00, 0x00 } }, // [ 62]
    { 0x15,  0, 2, { 0x8D, 0xFA, 0x00, 0x00 } }, // [ 63]
    { 0x15,  0, 2, { 0x8E, 0x3A, 0x00, 0x00 } }, // [ 64]
    { 0x15,  0, 2, { 0x8F, 0xF8, 0x00, 0x00 } }, // [ 65]
    { 0x15,  0, 2, { 0x90, 0x3B, 0x00, 0x00 } }, // [ 66]
    { 0x15,  0, 2, { 0x91, 0x38, 0x00, 0x00 } }, // [ 67]
    { 0x15,  0, 2, { 0x92, 0x3B, 0x00, 0x00 } }, // [ 68]
    { 0x15,  0, 2, { 0x93, 0x78, 0x00, 0x00 } }, // [ 69]
    { 0x15,  0, 2, { 0x94, 0x3B, 0x00, 0x00 } }, // [ 70]
    { 0x15,  0, 2, { 0x95, 0xB6, 0x00, 0x00 } }, // [ 71]
    { 0x15,  0, 2, { 0x96, 0x4B, 0x00, 0x00 } }, // [ 72]
    { 0x15,  0, 2, { 0x97, 0xF6, 0x00, 0x00 } }, // [ 73]
    { 0x15,  0, 2, { 0x98, 0x4C, 0x00, 0x00 } }, // [ 74]
    { 0x15,  0, 2, { 0x99, 0x34, 0x00, 0x00 } }, // [ 75]
    { 0x15,  0, 2, { 0x9A, 0x4C, 0x00, 0x00 } }, // [ 76]
    { 0x15,  0, 2, { 0x9B, 0x74, 0x00, 0x00 } }, // [ 77]
    { 0x15,  0, 2, { 0x9C, 0x5C, 0x00, 0x00 } }, // [ 78]
    { 0x15,  0, 2, { 0x9D, 0x74, 0x00, 0x00 } }, // [ 79]
    { 0x15,  0, 2, { 0x9E, 0x8C, 0x00, 0x00 } }, // [ 80]
    { 0x15,  0, 2, { 0x9F, 0xF4, 0x00, 0x00 } }, // [ 81]
    { 0x15,  0, 2, { 0xA2, 0x02, 0x00, 0x00 } }, // [ 82]
    { 0x15,  0, 2, { 0xA3, 0x1C, 0x00, 0x00 } }, // [ 83]
    { 0x15,  0, 2, { 0xA4, 0x00, 0x00, 0x00 } }, // [ 84]
    { 0x15,  0, 2, { 0xA5, 0x00, 0x00, 0x00 } }, // [ 85]
    { 0x15,  0, 2, { 0xA6, 0x00, 0x00, 0x00 } }, // [ 86]
    { 0x15,  0, 2, { 0xA7, 0x00, 0x00, 0x00 } }, // [ 87]
    { 0x15,  0, 2, { 0xA9, 0x00, 0x00, 0x00 } }, // [ 88]
    { 0x15,  0, 2, { 0xAA, 0x00, 0x00, 0x00 } }, // [ 89]
    { 0x15,  0, 2, { 0xA0, 0x80, 0x00, 0x00 } }, // [ 90] Commit DSC PPS

    // --- Vendor Pages (FE A1, FE D1, FE 38) ---
    { 0x15,  0, 2, { 0xFE, 0xA1, 0x00, 0x00 } }, // [ 91] Page 0xA1
    { 0x15,  0, 2, { 0xCD, 0x6B, 0x00, 0x00 } }, // [ 92]
    { 0x15,  0, 2, { 0xCE, 0xBB, 0x00, 0x00 } }, // [ 93]
    { 0x15,  0, 2, { 0xFE, 0xD1, 0x00, 0x00 } }, // [ 94] Page 0xD1
    { 0x15,  0, 2, { 0xB4, 0x01, 0x00, 0x00 } }, // [ 95]
    { 0x15,  0, 2, { 0xFE, 0x38, 0x00, 0x00 } }, // [ 96] Page 0x38
    { 0x15,  0, 2, { 0x17, 0x0F, 0x00, 0x00 } }, // [ 97]
    { 0x15,  0, 2, { 0x18, 0x0F, 0x00, 0x00 } }, // [ 98]

    // --- User Page (FE 00): DSC on, TE on, Brightness, Sleep Out, Display On ---
    { 0x15,  0, 2, { 0xFE, 0x00, 0x00, 0x00 } }, // [ 99] Page 0x00 (User)
    { 0x15,  0, 2, { 0xFA, 0x01, 0x00, 0x00 } }, // [100] DSC enable
    { 0x15,  0, 2, { 0xC2, 0x08, 0x00, 0x00 } }, // [101] Command mode config
    { 0x15,  0, 2, { 0x35, 0x00, 0x00, 0x00 } }, // [102] TEON (mode 0)
    { 0x39,  0, 3, { 0x51, 0x0D, 0xBB, 0x00 } }, // [103] Brightness 12-bit BE (patched on replay!)
    { 0x05, 60, 1, { 0x11, 0x00, 0x00, 0x00 } }, // [104] SLEEP_OUT -> wait 60 ms
    { 0x05, 20, 1, { 0x29, 0x00, 0x00, 0x00 } }, // [105] DISPLAY_ON -> wait 20 ms
};
#define EPI_RM692E5_INIT_CMD_COUNT ((unsigned int)(sizeof(g_EpiRm692e5InitSeq) / sizeof(g_EpiRm692e5InitSeq[0])))
static_assert(EPI_RM692E5_INIT_CMD_COUNT == 106u, "RM692E5 XML exact DCS command count");

// Byte size of one DCS command encoded in MSM DSI0 CMD DMA memory format (always multiple of 4).
inline unsigned int EpiDsiEncodedCmdBytes(const EPI_DCS_CMD* Cmd)
{
    if (Cmd == nullptr) { return 0u; }
    if (Cmd->DsiType == EPI_DCS_TYPE_SHORT_0 && Cmd->Len == 1u) { return 4u; }
    if (Cmd->DsiType == EPI_DCS_TYPE_SHORT_1 && Cmd->Len == 2u) { return 4u; }
    if (Cmd->DsiType == EPI_DCS_TYPE_LONG && Cmd->Len >= 1u && Cmd->Len <= 4u)
    {
        return 4u + ((unsigned int)(Cmd->Len + 3u) & ~3u);
    }
    return 0u;
}

// Encodes one DCS command into Dst (must have >= EpiDsiEncodedCmdBytes(Cmd) bytes).
// Returns bytes written (4 or 8), or 0 on invalid input.
inline unsigned int EpiDsiEncodeOneDma(unsigned char* Dst, unsigned int DstCap, const EPI_DCS_CMD* Cmd, bool IsLast)
{
    const unsigned int need = EpiDsiEncodedCmdBytes(Cmd);
    if (Dst == nullptr || need == 0u || need > DstCap) { return 0u; }

    const unsigned char lastFlag = IsLast ? (unsigned char)EPI_DSI_DMA_FLAG_LAST : (unsigned char)0x00u;
    if (Cmd->DsiType == EPI_DCS_TYPE_SHORT_0)
    {
        Dst[0] = Cmd->Data[0];
        Dst[1] = 0x00u;
        Dst[2] = (unsigned char)EPI_DCS_TYPE_SHORT_0;
        Dst[3] = lastFlag;
        return 4u;
    }
    if (Cmd->DsiType == EPI_DCS_TYPE_SHORT_1)
    {
        Dst[0] = Cmd->Data[0];
        Dst[1] = Cmd->Data[1];
        Dst[2] = (unsigned char)EPI_DCS_TYPE_SHORT_1;
        Dst[3] = lastFlag;
        return 4u;
    }
    // EPI_DCS_TYPE_LONG (0x39)
    Dst[0] = Cmd->Len;
    Dst[1] = 0x00u;
    Dst[2] = (unsigned char)EPI_DCS_TYPE_LONG;
    Dst[3] = (unsigned char)(EPI_DSI_DMA_FLAG_LONG | lastFlag);
    for (unsigned int i = 0; i < Cmd->Len; ++i) { Dst[4u + i] = Cmd->Data[i]; }
    for (unsigned int i = Cmd->Len; i < need - 4u; ++i) { Dst[4u + i] = (unsigned char)EPI_DSI_DMA_PAD_BYTE; }
    return need;
}

// Packs the next LP DMA chunk from g_EpiRm692e5InitSeq starting at *InOutNextIndex into OutDmaBuf.
// - Dynamically patches RefreshHz (60/90/120 Hz -> BD 00/06/07) and BrightnessLevel (0..4095 -> 51 hi lo).
// - Strictly bounded by min(MaxBufBytes, 4096) and 4-byte aligned.
// - Stops immediately after any command with WaitMs > 0 (returning *OutWaitMs = WaitMs), or before buffer overflow.
// - Sets the LAST flag (0x80) ONLY on the final packet of the emitted chunk.
// Returns:
//   true  with *OutBytes > 0  -> caller must submit OutDmaBuf[0..*OutBytes-1] and then sleep *OutWaitMs ms
//   true  with *OutBytes == 0 -> sequence complete (*InOutNextIndex >= EPI_RM692E5_INIT_CMD_COUNT)
//   false                     -> invalid arguments or buffer too small for next command (overflow rejected!)
inline bool EpiDsiPackColdInitDma(unsigned char* OutDmaBuf, unsigned int MaxBufBytes,
                                  unsigned int* InOutNextIndex, unsigned int RefreshHz, unsigned int BrightnessLevel,
                                  unsigned int* OutBytes, unsigned int* OutWaitMs, unsigned int* OutCmdsPacked = nullptr)
{
    if (OutBytes != nullptr) { *OutBytes = 0u; }
    if (OutWaitMs != nullptr) { *OutWaitMs = 0u; }
    if (OutCmdsPacked != nullptr) { *OutCmdsPacked = 0u; }
    if (OutDmaBuf == nullptr || InOutNextIndex == nullptr || OutBytes == nullptr || OutWaitMs == nullptr)
    {
        return false;
    }

    unsigned int idx = *InOutNextIndex;
    if (idx >= EPI_RM692E5_INIT_CMD_COUNT) { return true; }

    // Hard cap to one 4 KiB DMA page (pDsi->Buf) and require 4-byte granularity.
    const unsigned int cap = (MaxBufBytes > EPI_DSI_DMA_MAX_BYTES) ? EPI_DSI_DMA_MAX_BYTES : (MaxBufBytes & ~3u);
    if (cap < 4u) { return false; }

    const EPI_REFRESH_RATE* rate = EpiRefreshFind(RefreshHz);
    const unsigned char rateCode = (rate != nullptr) ? rate->PanelCode : (unsigned char)0x00u;
    const unsigned int level = (BrightnessLevel > 4095u) ? 4095u : BrightnessLevel;

    unsigned int used = 0u;
    unsigned int packed = 0u;
    unsigned int lastPktOff = 0u;
    unsigned int waitMs = 0u;

    while (idx < EPI_RM692E5_INIT_CMD_COUNT)
    {
        EPI_DCS_CMD cmd = g_EpiRm692e5InitSeq[idx];
        if (idx == EPI_RM692E5_IDX_REFRESH)
        {
            cmd.Data[1] = rateCode;
        }
        else if (idx == EPI_RM692E5_IDX_BRIGHTNESS)
        {
            cmd.Data[1] = (unsigned char)((level >> 8) & 0x0Fu);
            cmd.Data[2] = (unsigned char)(level & 0xFFu);
        }

        const unsigned int need = EpiDsiEncodedCmdBytes(&cmd);
        if (need == 0u) { return false; }
        if (used + need > cap)
        {
            // Single command does not even fit in an empty buffer -> fail-closed overflow rejection!
            if (packed == 0u) { return false; }
            break;
        }

        lastPktOff = used;
        const unsigned int wrote = EpiDsiEncodeOneDma(OutDmaBuf + used, cap - used, &cmd, false);
        if (wrote != need) { return false; }
        used += wrote;
        ++packed;
        ++idx;

        if (cmd.WaitMs != 0u)
        {
            waitMs = cmd.WaitMs;
            break;
        }
    }

    if (packed == 0u) { return false; }

    // Mark ONLY the final packet in this DMA burst with bit 7 (LAST).
    OutDmaBuf[lastPktOff + 3u] = (unsigned char)(OutDmaBuf[lastPktOff + 3u] | EPI_DSI_DMA_FLAG_LAST);

    *InOutNextIndex = idx;
    *OutBytes = used;
    *OutWaitMs = waitMs;
    if (OutCmdsPacked != nullptr) { *OutCmdsPacked = packed; }
    return true;
}

typedef bool (*EpiDsiCommitChunkFn)(void* Ctx, const unsigned char* Buf, unsigned int Bytes);
typedef void (*EpiDsiDelayMsFn)(void* Ctx, unsigned int Ms);

// Convenience runner that replays all 106 RM692E5 init commands across waitMs & buffer boundaries.
inline bool EpiDsiReplayColdInit(unsigned char* DmaBuf, unsigned int MaxBufBytes, unsigned int RefreshHz,
                                 unsigned int BrightnessLevel, EpiDsiCommitChunkFn CommitFn, EpiDsiDelayMsFn DelayMsFn,
                                 void* Ctx, unsigned int* OutChunks = nullptr)
{
    if (CommitFn == nullptr) { return false; }
    unsigned int nextIdx = 0u;
    unsigned int chunks = 0u;
    while (nextIdx < EPI_RM692E5_INIT_CMD_COUNT)
    {
        unsigned int bytes = 0u;
        unsigned int waitMs = 0u;
        if (!EpiDsiPackColdInitDma(DmaBuf, MaxBufBytes, &nextIdx, RefreshHz, BrightnessLevel, &bytes, &waitMs))
        {
            return false;
        }
        if (bytes == 0u) { break; }
        if (!CommitFn(Ctx, DmaBuf, bytes)) { return false; }
        ++chunks;
        if (waitMs != 0u && DelayMsFn != nullptr) { DelayMsFn(Ctx, waitMs); }
    }
    if (OutChunks != nullptr) { *OutChunks = chunks; }
    return nextIdx == EPI_RM692E5_INIT_CMD_COUNT;
}

// ============================================================================
// 2. EpiDeepStandby 0/1/2/3 Safety Ladder & Strike State Machine
//    (Matches EpiDsiBoost Safety Model + Stage C1 Read-Only PoFx Probe)
// ============================================================================

#define EPI_DEEP_STANDBY_OFF            0u  // Default: OFF (100% W-7b-1 behavior, NUMPOWERCOMPONENTS = 0)
#define EPI_DEEP_STANDBY_POFX_PROBE     1u  // Stage C1: Read-only PoFx probe (6 components, Comp 0 pinned F0, no GDSC collapse)
#define EPI_DEEP_STANDBY_ONESHOT        2u  // Stage C2: One-shot GDSC collapse + cold re-init, auto-clears to 0 before collapse
#define EPI_DEEP_STANDBY_PERSISTENT     3u  // Stage C3: Persistent Deep Standby DRIPS, auto-disables to 0 after 2 consecutive strikes
#define EPI_DEEP_STANDBY_STRIKE_LIMIT   2u

#define EPI_DS_REASON_OK                0u
#define EPI_DS_REASON_DISABLED          1u
#define EPI_DS_REASON_BOOT_STRIKE       2u
#define EPI_DS_REASON_STRIKE_LIMIT      3u
#define EPI_DS_REASON_GDSC_FAIL         4u
#define EPI_DS_REASON_PLL_FAIL          5u
#define EPI_DS_REASON_DSI_FAIL          6u
#define EPI_DS_REASON_PANEL_FAIL        7u
#define EPI_DS_REASON_NO_FRAMES         8u
#define EPI_DS_REASON_PROBE_ONLY        9u
#define EPI_DS_REASON_ONESHOT_DONE      10u
#define EPI_DS_REASON_PERSIST_FAIL      11u
#define EPI_DS_REASON_NO_SNAPSHOT       12u
#define EPI_DS_REASON_TEARDOWN_FAIL     13u

struct EPI_DEEP_STANDBY_STATE
{
    unsigned int Mode;            // 0 = Off, 1 = C1 PoFx Probe, 2 = C2 OneShot, 3 = C3 Persistent
    unsigned int Strikes;         // consecutive failed wakes / unfinished boot strikes
    unsigned int InProgress;      // persisted flag: 1 while inside collapse/wake cycle
    unsigned int AttemptActive;   // runtime flag: 1 while an attempt is in-flight
    unsigned int AutoDisabled;    // 1 if rollback forced Mode -> 0
    unsigned int LastReason;      // EPI_DS_REASON_*
    unsigned int SuccessCycles;
    unsigned int FailedCycles;

    void Init(unsigned int InitialMode, unsigned int PersistedStrikes, unsigned int PersistedInProgress)
    {
        Mode = (InitialMode <= EPI_DEEP_STANDBY_PERSISTENT) ? InitialMode : EPI_DEEP_STANDBY_OFF;
        Strikes = PersistedStrikes;
        InProgress = (PersistedInProgress != 0u) ? 1u : 0u;
        AttemptActive = 0u;
        AutoDisabled = 0u;
        LastReason = EPI_DS_REASON_OK;
        SuccessCycles = 0u;
        FailedCycles = 0u;
    }

    // Call once during StartDevice after loading persisted registry values.
    // Returns true if state changed and caller MUST flush Mode/Strikes/InProgress to disk.
    bool CheckBootStrike()
    {
        if (InProgress == 0u)
        {
            if (Mode == EPI_DEEP_STANDBY_PERSISTENT && Strikes >= EPI_DEEP_STANDBY_STRIKE_LIMIT)
            {
                Mode = EPI_DEEP_STANDBY_OFF;
                AutoDisabled = 1u;
                LastReason = EPI_DS_REASON_STRIKE_LIMIT;
                return true;
            }
            return false;
        }

        // Previous deep-standby cycle never completed (crash / hang / hard reset)!
        InProgress = 0u;
        ++FailedCycles;
        if (Mode == EPI_DEEP_STANDBY_ONESHOT)
        {
            Mode = EPI_DEEP_STANDBY_OFF;
            Strikes = 0u;
            AutoDisabled = 1u;
            LastReason = EPI_DS_REASON_BOOT_STRIKE;
            return true;
        }
        if (Mode == EPI_DEEP_STANDBY_PERSISTENT)
        {
            ++Strikes;
            if (Strikes >= EPI_DEEP_STANDBY_STRIKE_LIMIT)
            {
                Mode = EPI_DEEP_STANDBY_OFF;
                AutoDisabled = 1u;
                LastReason = EPI_DS_REASON_STRIKE_LIMIT;
            }
            else
            {
                LastReason = EPI_DS_REASON_BOOT_STRIKE;
            }
            return true;
        }
        LastReason = EPI_DS_REASON_BOOT_STRIKE;
        return true;
    }

    // Call before starting GDSC teardown. Caller MUST persist Mode & InProgress before touching HW!
    // Returns true iff GDSC collapse is permitted for this cycle (Mode 2 or Mode 3 with strikes < limit).
    bool BeginAttempt()
    {
        if (AttemptActive != 0u) { return false; }
        if (Mode == EPI_DEEP_STANDBY_OFF)
        {
            LastReason = EPI_DS_REASON_DISABLED;
            return false;
        }
        if (Mode == EPI_DEEP_STANDBY_POFX_PROBE)
        {
            // Stage C1: Read-only PoFx probe pins Component 0 in F0; GDSC collapse is strictly forbidden.
            LastReason = EPI_DS_REASON_PROBE_ONLY;
            return false;
        }
        if (Mode == EPI_DEEP_STANDBY_PERSISTENT && Strikes >= EPI_DEEP_STANDBY_STRIKE_LIMIT)
        {
            Mode = EPI_DEEP_STANDBY_OFF;
            AutoDisabled = 1u;
            LastReason = EPI_DS_REASON_STRIKE_LIMIT;
            return false;
        }
        if (Mode == EPI_DEEP_STANDBY_ONESHOT)
        {
            // One-shot clears on disk BEFORE hardware teardown (matches EpiDsiBoost mode 1).
            Mode = EPI_DEEP_STANDBY_OFF;
        }
        InProgress = 1u;
        AttemptActive = 1u;
        return true;
    }

    // Call after R6/R7 confirms live frames are scanning out cleanly.
    void CommitSuccess()
    {
        InProgress = 0u;
        AttemptActive = 0u;
        Strikes = 0u;
        LastReason = EPI_DS_REASON_OK;
        ++SuccessCycles;
    }

    // Call if any step of teardown or cold wake fails.
    // Returns true if this failure triggered automatic rollback (Mode -> 0).
    bool RecordFailure(unsigned int Reason)
    {
        InProgress = 0u;
        AttemptActive = 0u;
        ++FailedCycles;
        ++Strikes;
        LastReason = (Reason != EPI_DS_REASON_OK) ? Reason : EPI_DS_REASON_DSI_FAIL;

        if (Mode == EPI_DEEP_STANDBY_ONESHOT)
        {
            Mode = EPI_DEEP_STANDBY_OFF;
            AutoDisabled = 1u;
            return true;
        }
        if (Mode == EPI_DEEP_STANDBY_PERSISTENT && Strikes >= EPI_DEEP_STANDBY_STRIKE_LIMIT)
        {
            Mode = EPI_DEEP_STANDBY_OFF;
            AutoDisabled = 1u;
            LastReason = EPI_DS_REASON_STRIKE_LIMIT;
            return true;
        }
        return false;
    }
};

// ============================================================================
// 3. C0 FOD Global HBM State Machine (0x51 0x0F 0xFE + 10 s Safety Watchdog)
// ============================================================================

#define EPI_FOD_HBM_LEVEL               0x0FFEu  // 4094 (~1018 nits Global HBM on RM692E5)
#define EPI_FOD_HBM_MAX_LEVEL           4095u
#define EPI_FOD_HBM_WATCHDOG_MS         10000ULL // 10 seconds OLED burn-in safety limit

struct EPI_FOD_HBM_STATE
{
    unsigned int       HbmActive;        // 1 while 0x0FFE Global HBM is active
    unsigned int       SavedUserLevel;   // 12-bit user brightness preserved across HBM
    unsigned long long ArmedAtMs;        // monotonic ms timestamp when HBM was enabled/refreshed
    unsigned long long DeadlineMs;       // ArmedAtMs + EPI_FOD_HBM_WATCHDOG_MS
    unsigned int       EnableCount;
    unsigned int       DisableCount;
    unsigned int       WatchdogExpiries;
    unsigned int       D3ForcedOffs;

    static unsigned int ClampLevel(unsigned int Level)
    {
        return (Level > EPI_FOD_HBM_MAX_LEVEL) ? EPI_FOD_HBM_MAX_LEVEL : Level;
    }

    void Init(unsigned int InitialUserLevel = 2048u)
    {
        HbmActive = 0u;
        SavedUserLevel = ClampLevel(InitialUserLevel);
        ArmedAtMs = 0ULL;
        DeadlineMs = 0ULL;
        EnableCount = 0u;
        DisableCount = 0u;
        WatchdogExpiries = 0u;
        D3ForcedOffs = 0u;
    }

    // Enables FOD Global HBM (or refreshes watchdog deadline if already active).
    // Preserves SavedUserLevel; writes 0x0FFE to *OutTargetLevel.
    bool Enable(unsigned long long NowMs, unsigned int* OutTargetLevel)
    {
        if (OutTargetLevel == nullptr) { return false; }
        if (HbmActive == 0u)
        {
            HbmActive = 1u;
            ++EnableCount;
        }
        ArmedAtMs = NowMs;
        DeadlineMs = NowMs + EPI_FOD_HBM_WATCHDOG_MS;
        *OutTargetLevel = EPI_FOD_HBM_LEVEL;
        return true;
    }

    // Called when Windows brightness slider updates. Always updates SavedUserLevel.
    // While HbmActive == 1: *OutApplyNow = false (NEVER overrides 0x0FFE on panel!).
    void UpdateUserBrightness(unsigned int Level, bool* OutApplyNow, unsigned int* OutLevelToSend)
    {
        const unsigned int clamped = ClampLevel(Level);
        SavedUserLevel = clamped;
        if (HbmActive != 0u)
        {
            if (OutApplyNow != nullptr) { *OutApplyNow = false; }
            if (OutLevelToSend != nullptr) { *OutLevelToSend = EPI_FOD_HBM_LEVEL; }
        }
        else
        {
            if (OutApplyNow != nullptr) { *OutApplyNow = true; }
            if (OutLevelToSend != nullptr) { *OutLevelToSend = clamped; }
        }
    }

    // Disables FOD HBM and returns SavedUserLevel to restore. Returns true iff HBM was active.
    bool Disable(unsigned int* OutRestoreLevel)
    {
        if (OutRestoreLevel != nullptr) { *OutRestoreLevel = SavedUserLevel; }
        if (HbmActive == 0u) { return false; }
        HbmActive = 0u;
        ArmedAtMs = 0ULL;
        DeadlineMs = 0ULL;
        ++DisableCount;
        return true;
    }

    // Polls the 10-second OLED safety watchdog. Returns true iff expired (caller MUST restore *OutRestoreLevel!).
    bool CheckWatchdog(unsigned long long NowMs, unsigned int* OutRestoreLevel)
    {
        if (OutRestoreLevel != nullptr) { *OutRestoreLevel = SavedUserLevel; }
        if (HbmActive == 0u) { return false; }
        if ((NowMs - ArmedAtMs) < EPI_FOD_HBM_WATCHDOG_MS) { return false; }
        HbmActive = 0u;
        ArmedAtMs = 0ULL;
        DeadlineMs = 0ULL;
        ++WatchdogExpiries;
        return true;
    }

    // Forced fail-safe on SetPowerState(D3) or StopDevice. Returns true iff HBM was active.
    bool ForceOffOnD3(unsigned int* OutRestoreLevel)
    {
        if (OutRestoreLevel != nullptr) { *OutRestoreLevel = SavedUserLevel; }
        if (HbmActive == 0u) { return false; }
        HbmActive = 0u;
        ArmedAtMs = 0ULL;
        DeadlineMs = 0ULL;
        ++D3ForcedOffs;
        return true;
    }
};
