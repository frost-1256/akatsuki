// SPDX-License-Identifier: MIT
// Epinephrine (Akatsuki Project) - DxgkDdiPresent Blt / ColorFill on the CPU engine and the framebuffer probe.
//
// DxgkDdiPresent writes one EPI_PBLT_CMD into the DMA buffer; the WDDM worker runs it when the buffer is submitted
// (wddm/present_blt.inc). A blt whose destination is the primary being scanned out is also written to the UEFI
// framebuffer: there is no flip after such a present, so nothing else would show it.
#pragma once

#define EPI_PBLT_MAGIC     0x544C4250UL   // 'PBLT'
#define EPI_PBLT_BLT       0x1UL
#define EPI_PBLT_FILL      0x2UL
#define EPI_PBLT_SWAP_RB   0x4UL          // source and destination have red and blue in different places

// One surface. Va is used when it is not 0 (GpuMmu contexts; the pages may be scattered), otherwise Seg / Addr.
typedef struct _EPI_PBLT_SIDE
{
    ULONGLONG Va;
    LONGLONG  Addr;
    ULONG     Seg;
    ULONG     Width, Height, Pitch;
    ULONG     Format;
    ULONG     AllocFlags;       // EPI_ALLOC_*
} EPI_PBLT_SIDE;

typedef struct _EPI_PBLT_CMD
{
    ULONG         Magic;
    ULONG         Bytes;        // whole command, rectangles included
    ULONG         Op;           // EPI_PBLT_*
    ULONG         Color;        // EPI_PBLT_FILL
    EPI_PBLT_SIDE Src, Dst;
    LONG          Dx, Dy;       // source position = destination position + (Dx, Dy)
    ULONG         RectCount;
    ULONG         Reserved;
    RECT          Clip;         // destination rectangle of the present
    RECT          Rects[1];     // RectCount entries, destination coordinates
} EPI_PBLT_CMD;

// EpiDiag WddmPresentBlt (REG_BINARY).
#define EPI_PBLT_RECENT 6UL
typedef struct _EPI_PBLT_RECORD
{
    ULONG PresentFlags;         // DXGK_PRESENTFLAGS
    ULONG CtxFlags;             // DXGK_CREATECONTEXTFLAGS
    ULONG DmaSize, SubRects, FirstRect, Rects;
    LONG  DstRect[4], SrcRect[4];
    EPI_PBLT_SIDE Src, Dst;
} EPI_PBLT_RECORD;

typedef struct _EPI_PBLT_DIAG
{
    ULONG Version, Bytes;       // 1, sizeof
    ULONG Presents;             // DxgkDdiPresent calls with Blt or ColorFill
    ULONG BadHandle;            // source or destination is not an allocation this driver opened
    ULONG Multipass;            // presents that needed another DMA buffer
    ULONG Stretch;              // source and destination rectangle sizes differ (not scaled)
    ULONG Runs, RunBad;         // commands run / refused by the worker
    ULONG Rects, Kb;            // copied or filled
    ULONG SrcFail, DstFail;     // a page of the surface could not be reached
    ULONG FbRuns, FbKb;         // destination was the scanned primary: also written to the framebuffer
    ULONG FbHidden;             // same, but the source was not visible or the framebuffer not mapped
    ULONG FbLitChunks;          // chunks (up to one page) sent to the framebuffer with a sampled non-black pixel
    ULONG MaxUs;
    ULONG RecentNext;           // Recent[(RecentNext - 1) % EPI_PBLT_RECENT] is the last present
    EPI_PBLT_RECORD Recent[EPI_PBLT_RECENT];
} EPI_PBLT_DIAG;

// EpiDiag WddmFrame (REG_BINARY), once a second: every EPI_FRAME_STEP-th pixel of every EPI_FRAME_STEP-th line of the
// UEFI framebuffer, read back through its mapping.
#define EPI_FRAME_STEP 10UL
#define EPI_FRAME_THUMB_MAX 32768UL   // samples kept for WddmFrameThumb (opt-in)
typedef struct _EPI_FRAME_DIAG
{
    ULONG Version, Bytes;       // 1, sizeof
    ULONG Probes;               // read-backs done
    ULONG FbPaLow, FbPaHigh, Width, Height, Pitch;
    ULONG Active, Visible;      // framebuffer mapped / VidPN source visible at the last probe
    ULONG Samples, NonBlack;    // last probe
    ULONG Hash, HashChanges;    // FNV-1a of the samples; how often it differed from the probe before
    ULONG LitProbes;            // probes with NonBlack != 0
    ULONG MaxNonBlack;
    ULONG PrimarySamples, PrimaryNonBlack, PrimaryDiffer;   // same grid in the current VidMem primary
    ULONG Rescans;              // full copies after a mode set or a visibility change
} EPI_FRAME_DIAG;
