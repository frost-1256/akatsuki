// SPDX-License-Identifier: MIT
// Present Blt / ColorFill command writer and CPU engine (epi_pblt.hxx, wddm/present_blt.inc) against scattered pages.
#include <cassert>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <sal.h>
#include <vector>

using ULONG = unsigned long;
using LONG = long;
using UINT = unsigned int;
using UCHAR = unsigned char;
using PUCHAR = unsigned char*;
using ULONGLONG = unsigned long long;
using LONGLONG = long long;
using SIZE_T = size_t;
using ULONG_PTR = size_t;
using BOOLEAN = unsigned char;
using HANDLE = void*;
using VOID = void;
using NTSTATUS = long;
using PFN_NUMBER = ULONGLONG;
struct RECT { LONG left, top, right, bottom; };
#pragma warning(disable : 4201)   // nameless struct/union, as in d3dkmddi.h
union PHYSICAL_ADDRESS { LONGLONG QuadPart; };
#define TRUE 1
#define FALSE 0
#define PAGE_SIZE 4096
#define __forceinline inline
#define FIELD_OFFSET(t, f) ((LONG)offsetof(t, f))
#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b))
#define RtlCopyMemory(d, s, n) std::memcpy(d, s, n)
#define RtlZeroMemory(d, n) std::memset(d, 0, n)
#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER ((NTSTATUS)0xC01E0001L)
static LONG InterlockedIncrement(volatile LONG* p) { *p = *p + 1; return *p; }
static const void* g_badAddress = nullptr;
static BOOLEAN EpiIsResidentKernelVa(const void* p) { return (p != nullptr && p != g_badAddress) ? TRUE : FALSE; }

enum D3DDDIFORMAT { D3DDDIFMT_A8R8G8B8 = 21, D3DDDIFMT_X8R8G8B8 = 22, D3DDDIFMT_A8B8G8R8 = 32 };
struct DXGK_PRESENTALLOCATIONINFO
{
    HANDLE hDeviceSpecificAllocation; ULONGLONG AllocationVirtualAddress; PHYSICAL_ADDRESS PhysicalAddress;
    ULONG SegmentId; ULONG Pad; ULONGLONG More[4];
};
struct DXGK_ALLOCATIONLIST { HANDLE hDeviceSpecificAllocation; ULONG SegmentId; ULONG Pad; PHYSICAL_ADDRESS PhysicalAddress; };
struct DXGKARG_PRESENT
{
    void* pDmaBuffer; UINT DmaSize;
    union { DXGK_ALLOCATIONLIST* pAllocationList; DXGK_PRESENTALLOCATIONINFO* pAllocationInfo; };
    UINT MultipassOffset; UINT Color; RECT DstRect, SrcRect; UINT SubRectCnt; const RECT* pDstSubRects;
    union { struct { UINT Blt : 1, ColorFill : 1; }; UINT Value; } Flags;
};
#define DXGK_PRESENT_SOURCE_INDEX 1
#define DXGK_PRESENT_DESTINATION_INDEX 2

#define EPI_WDDM_SEG_APERTURE 1
#define EPI_WDDM_SEG_VIDMEM 2
#define EPI_WDDM_APERTURE_PAGES 4096
#define EPI_BATCH_PAGES 64UL
#define EPI_DALLOC_OBJ 0x4F445045u
struct EPI_ALLOC_DESC { ULONG Magic, Flags; UINT Width, Height, Pitch; D3DDDIFORMAT Format; };
struct EPI_DEVICE_ALLOCATION { ULONG Magic; void* Alloc; EPI_ALLOC_DESC Desc; };
struct EPI_DMA_SUB { PUCHAR Buffer; ULONG Size, Start, End; };
struct EPI_BATCH_ITEM { PUCHAR Page; ULONG SysIdx; BOOLEAN Valid; };
struct EPI_WDDM
{
    PHYSICAL_ADDRESS VidMemPa; SIZE_T VidMemSize;
    PFN_NUMBER Aperture[EPI_WDDM_APERTURE_PAGES];
    SIZE_T AperturePages;
    ULONG PbltRow[PAGE_SIZE / 4];
    struct { PFN_NUMBER Pfns[2][EPI_BATCH_PAGES]; EPI_BATCH_ITEM Dst[EPI_BATCH_PAGES], Src[EPI_BATCH_PAGES]; } Batch;
};
#include "../../src/epinephrine/epi_pblt.hxx"
#include "../../src/epinephrine/epi_surface.hxx"

// Physical memory: one host page per page frame. Va -> pa through g_va.
struct alignas(PAGE_SIZE) PAGE { UCHAR Bytes[PAGE_SIZE]; };   // the engine takes page ends from the address
static std::map<ULONGLONG, std::unique_ptr<PAGE>> g_ram;
static std::map<ULONGLONG, ULONGLONG> g_va;
static int g_maps[2];
static bool g_failMap = false;
static PUCHAR page(ULONGLONG pfn)
{
    auto& p = g_ram[pfn];
    if (!p) { p = std::make_unique<PAGE>(); }
    return p->Bytes;
}
static ULONG* pixel(ULONGLONG pa) { return reinterpret_cast<ULONG*>(page(pa / PAGE_SIZE) + pa % PAGE_SIZE); }

static BOOLEAN EpiVaResolve(EPI_WDDM*, const EPI_DMA_SUB*, ULONGLONG Va, ULONGLONG* Pa)
{
    const auto it = g_va.find(Va / PAGE_SIZE);
    if (it == g_va.end()) { return FALSE; }
    *Pa = it->second * PAGE_SIZE + Va % PAGE_SIZE;
    return TRUE;
}
static BOOLEAN EpiBatchPushPa(EPI_WDDM*, EPI_BATCH_ITEM* Item, PFN_NUMBER* Pfns, ULONG* Sys, ULONGLONG Pa, ULONG)
{
    assert(Pa % PAGE_SIZE == 0 && *Sys < EPI_BATCH_PAGES);
    Pfns[(*Sys)++] = Pa / PAGE_SIZE;
    Item->Page = page(Pa / PAGE_SIZE);
    Item->Valid = TRUE;
    return TRUE;
}
static PUCHAR EpiBatchMapSlot(EPI_WDDM*, ULONG Slot, const PFN_NUMBER*, ULONG)
{
    static UCHAR mapping;
    if (g_failMap) { return NULL; }
    assert(++g_maps[Slot] == 1);   // one window per slot at a time
    return &mapping;
}
static VOID EpiBatchUnmapSlot(EPI_WDDM*, ULONG Slot, PUCHAR) { assert(--g_maps[Slot] == 0); }
static PUCHAR EpiBatchItemPtr(const EPI_WDDM*, const EPI_BATCH_ITEM* Item, PUCHAR SysVa)
{
    return (Item->Valid && SysVa != NULL) ? Item->Page : NULL;
}
static ULONG flushes;
static VOID EpiPtCacheFlush(EPI_WDDM*) { ++flushes; }
static ULONG commands;
static VOID EpiPresentCommand(EPI_WDDM*, const EPI_DMA_SUB*, const EPI_PBLT_CMD*) { ++commands; }

#include "../../src/epinephrine/wddm/present_blt.inc"

static EPI_WDDM W;
static EPI_DMA_SUB S;

static EPI_PBLT_SIDE makeSide(ULONG w, ULONG h, ULONG pitch, ULONG format)
{
    EPI_PBLT_SIDE s = {};
    s.Width = w; s.Height = h; s.Pitch = pitch; s.Format = format;
    return s;
}

int main()
{
    EPI_PBLT_CMD sample={};
    EpiWddmRunPresent(&W,&S);
    S.Buffer=reinterpret_cast<PUCHAR>(&sample); S.Size=S.End=sizeof(sample);
    EpiWddmRunPresent(&W,&S); // bad magic
    sample.Magic=EPI_PBLT_MAGIC;
    EpiWddmRunPresent(&W,&S); // short command
    sample.Bytes=sizeof(sample); sample.RectCount=2;
    EpiWddmRunPresent(&W,&S); // truncated rectangles
    assert(flushes==4 && !commands);
    sample.RectCount=1;
    EpiWddmRunPresent(&W,&S);
    assert(flushes==5 && commands==1);
    W.VidMemPa.QuadPart = 0x90000000LL;
    W.VidMemSize = 0x8000000;
    W.AperturePages = EPI_WDDM_APERTURE_PAGES;

    // Segment addresses.
    W.Aperture[3] = 0x1234;
    assert(EpiSegPa(&W, EPI_WDDM_SEG_VIDMEM, 0x1008) == 0x90001008ULL);
    assert(EpiSegPa(&W, EPI_WDDM_SEG_VIDMEM, 0x8000000) == 0 && EpiSegPa(&W, EPI_WDDM_SEG_VIDMEM, -1) == 0);
    assert(EpiSegPa(&W, EPI_WDDM_SEG_APERTURE, 3 * PAGE_SIZE + 20) == 0x1234ULL * PAGE_SIZE + 20);
    assert(EpiSegPa(&W, EPI_WDDM_SEG_APERTURE, 4 * PAGE_SIZE) == 0);
    assert(EpiSegPa(&W, EPI_WDDM_SEG_APERTURE, (LONGLONG)EPI_WDDM_APERTURE_PAGES * PAGE_SIZE) == 0);

    // The command writer reads the member of the union that matches the context, and opened handles only.
    EPI_DEVICE_ALLOCATION src = {EPI_DALLOC_OBJ, nullptr, {0, 1, 1080, 2400, 4320, D3DDDIFMT_X8R8G8B8}};
    EPI_DEVICE_ALLOCATION dst = {EPI_DALLOC_OBJ, nullptr, {0, 2, 1080, 2400, 4352, D3DDDIFMT_A8B8G8R8}};
    DXGK_PRESENTALLOCATIONINFO info[3] = {};
    info[1].hDeviceSpecificAllocation = &src; info[1].AllocationVirtualAddress = 0x100000; info[1].SegmentId = 1;
    info[2].hDeviceSpecificAllocation = &dst; info[2].AllocationVirtualAddress = 0x4000000; info[2].SegmentId = 2;
    std::vector<ULONGLONG> dma(512);
    const RECT subs[5] = {{0, 0, 10, 10}, {10, 0, 20, 10}, {20, 0, 30, 10}, {30, 0, 40, 10}, {40, 0, 50, 10}};
    DXGKARG_PRESENT p = {};
    p.pDmaBuffer = dma.data(); p.DmaSize = (UINT)(dma.size() * 8); p.pAllocationInfo = info; p.Flags.Blt = 1;
    p.DstRect = {0, 0, 1080, 2400}; p.SrcRect = {5, 7, 1085, 2407}; p.SubRectCnt = 5; p.pDstSubRects = subs;
    ULONG written = 0;
    assert(EpiPbltBuild(&p, 0, TRUE, &written) == STATUS_SUCCESS);
    const EPI_PBLT_CMD* c = reinterpret_cast<const EPI_PBLT_CMD*>(dma.data());
    assert(written == sizeof(EPI_PBLT_CMD) + 4 * sizeof(RECT) && c->Bytes == written && c->Magic == EPI_PBLT_MAGIC);
    assert(c->Src.Va == 0x100000 && c->Dst.Va == 0x4000000 && c->Src.Seg == 1 && c->Dst.Pitch == 4352);
    assert(c->Dx == 5 && c->Dy == 7 && c->RectCount == 5 && (c->Op & EPI_PBLT_SWAP_RB));

    DXGK_ALLOCATIONLIST list[3] = {};
    list[1].hDeviceSpecificAllocation = &src; list[1].SegmentId = 1; list[1].PhysicalAddress.QuadPart = 0x2000;
    list[2].hDeviceSpecificAllocation = &dst; list[2].SegmentId = 2; list[2].PhysicalAddress.QuadPart = 0x5000;
    p.pAllocationList = list;
    assert(EpiPbltBuild(&p, 0, FALSE, &written) == STATUS_SUCCESS && written != 0);
    assert(c->Src.Va == 0 && c->Src.Addr == 0x2000 && c->Dst.Addr == 0x5000 && c->Dst.Seg == 2);

    // A handle of another object, or an address that is not resident, gives no command.
    dst.Magic = 0x4F415045u;
    assert(EpiPbltBuild(&p, 0, FALSE, &written) == STATUS_SUCCESS && written == 0 && g_EpiPblt.BadHandle == 1);
    dst.Magic = EPI_DALLOC_OBJ; g_badAddress = &src;
    assert(EpiPbltBuild(&p, 0, FALSE, &written) == STATUS_SUCCESS && written == 0 && g_EpiPblt.BadHandle == 2);
    g_badAddress = nullptr;

    // Rectangles that do not fit go to further buffers; none is lost or repeated.
    p.DmaSize = sizeof(EPI_PBLT_CMD) + sizeof(RECT);
    ULONG passes = 0, got = 0;
    for (;; ++passes)
    {
        const NTSTATUS st = EpiPbltBuild(&p, 0, FALSE, &written);
        assert(written == c->Bytes && written <= p.DmaSize);
        for (ULONG i = 0; i < c->RectCount; ++i, ++got) { assert(c->Rects[i].left == subs[got].left); }
        if (st == STATUS_SUCCESS) { break; }
        assert(st == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && p.MultipassOffset == got);
    }
    assert(passes == 2 && got == 5);
    p.DmaSize = sizeof(EPI_PBLT_CMD) - 1;
    assert(EpiPbltBuild(&p, 0, FALSE, &written) == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && written == 0);

    // Engine: source scattered by the page tables (does not start on a page), destination through the aperture.
    const ULONG w = 700, h = 200, sp = 2816, dp = 2880;
    const ULONGLONG srcVa = 0x100040;
    for (ULONG i = 0; i < 200; ++i) { g_va[srcVa / PAGE_SIZE + i] = 0x20000 + (i * 37) % 200; }
    for (ULONG i = 0; i < 200; ++i) { W.Aperture[100 + i] = 0x30000 + (i * 71) % 200; }
    auto srcPx = [&](ULONG x, ULONG y) {
        ULONGLONG pa = 0;
        assert(EpiVaResolve(&W, &S, srcVa + (ULONGLONG)y * sp + x * 4, &pa));
        return pixel(pa);
    };
    auto dstPx = [&](ULONG x, ULONG y) { return pixel(EpiSegPa(&W, EPI_WDDM_SEG_APERTURE, 100LL * PAGE_SIZE + (LONGLONG)y * dp + x * 4)); };
    for (ULONG y = 0; y < h; ++y) { for (ULONG x = 0; x < w; ++x) { *srcPx(x, y) = 0xFF000000UL | (y << 12) | x; } }

    std::vector<ULONGLONG> mem((sizeof(EPI_PBLT_CMD) + 4 * sizeof(RECT)) / 8 + 1);
    EPI_PBLT_CMD* k = reinterpret_cast<EPI_PBLT_CMD*>(mem.data());
    k->Op = EPI_PBLT_BLT;
    k->Src = makeSide(w, h, sp, D3DDDIFMT_X8R8G8B8); k->Src.Va = srcVa;
    k->Dst = makeSide(w, h, dp, D3DDDIFMT_X8R8G8B8); k->Dst.Seg = EPI_WDDM_SEG_APERTURE; k->Dst.Addr = 100LL * PAGE_SIZE;
    k->Dx = 3; k->Dy = -2;
    k->Clip = {0, 0, 690, 190};
    k->RectCount = 2;
    k->Rects[0] = {-50, -50, 300, 100};
    k->Rects[1] = {310, 90, 0x7FFFFFFF, 0x7FFFFFFF};
    const ULONG fw = 650, fh = 150, fp = 2700;
    std::vector<UCHAR> fbMem((size_t)fp * fh, 0);
    EPI_PBLT_FB fb = {fbMem.data(), fw, fh, fp, 0};
    assert(EpiPbltRun(&W, &S, k, &fb));
    ULONG shown = 0;
    for (ULONG y = 0; y < h; ++y)
    {
        for (ULONG x = 0; x < w; ++x)
        {
            const bool in = (x < 300 && y >= 2 && y < 100) || (x >= 310 && x < 690 && y >= 90 && y < 190);
            const ULONG want = in ? *srcPx(x + 3, y - 2) : 0;
            assert(*dstPx(x, y) == want);
            if (x < fw && y < fh)
            {
                assert(*reinterpret_cast<ULONG*>(fbMem.data() + (size_t)y * fp + x * 4) == want);
                if (in) { ++shown; }
            }
        }
    }
    assert(fb.Bytes == shown * 4 && g_EpiPblt.FbLitChunks != 0 && g_maps[0] == 0 && g_maps[1] == 0);

    // Red and blue swapped, alpha and green kept; color fill.
    EPI_PBLT_FB none = {};
    k->Op |= EPI_PBLT_SWAP_RB; k->Dx = k->Dy = 0; k->RectCount = 1; k->Rects[0] = {0, 0, 4, 4};
    *srcPx(1, 1) = 0x80112233UL;
    assert(EpiPbltRun(&W, &S, k, &none) && *dstPx(1, 1) == 0x80332211UL && none.Bytes == 0);
    k->Op = EPI_PBLT_FILL; k->Color = 0xFF0078D7UL;
    assert(EpiPbltRun(&W, &S, k, &none) && *dstPx(3, 3) == 0xFF0078D7UL && *dstPx(4, 4) != 0xFF0078D7UL);

    // Missing pages, a failed mapping and impossible surfaces stop the command without leaving a mapping behind.
    k->Op = EPI_PBLT_BLT; k->Rects[0] = {0, 0, 690, 190};
    g_va.erase(srcVa / PAGE_SIZE + 40);
    assert(!EpiPbltRun(&W, &S, k, &none) && g_EpiPblt.SrcFail == 1 && g_maps[0] == 0 && g_maps[1] == 0);
    g_failMap = true;
    assert(!EpiPbltRun(&W, &S, k, &none) && g_EpiPblt.DstFail == 1);
    g_failMap = false;
    k->Dst.Pitch = w * 4 - 4;
    assert(!EpiPbltRun(&W, &S, k, &none));

    // Standard surface layout: pitch and rows that d3d10warp.dll 10.0.22621.4249 ARM64 used on the phone.
    static const UINT warpPitch[][2] = {
        {24, 96}, {1025, 4104}, {1026, 4104}, {1028, 4112}, {1030, 4120}};
    for (const auto& known : warpPitch) { assert(EpiSurfacePitch32(known[0]) == known[1]); }
    assert(EpiSurfaceRows(45) == 46 && EpiSurfaceRows(749) == 750 && EpiSurfaceRows(2400) == 2400);
    puts("Present blt: command layouts, handles, multipass, scattered pages, clipping, swap, fill and failures passed");
    return 0;
}
