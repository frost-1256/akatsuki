// SPDX-License-Identifier: MIT
// Host-only test for WDDM GpuMmu sparse capabilities, DXGK_PTE -> ARMv8 LPAE translation
// (Zero, ReadOnly, Invalid, Repeat 64 KiB tile fill), paging buffer overflow, and TLB flush sequencing.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using ULONG = unsigned long;
using UINT = unsigned int;
using LONG = long;
using ULONGLONG = unsigned long long;
using SIZE_T = size_t;
using ULONG_PTR = size_t;
using PFN_NUMBER = ULONGLONG;
using BOOLEAN = bool;
constexpr BOOLEAN TRUE = true;
constexpr BOOLEAN FALSE = false;

#define PAGE_SIZE  4096u
#define PAGE_SHIFT 12u

#define EPI_WDDM_SEG_APERTURE        1u
#define EPI_WDDM_SEG_VIDMEM          2u
#define EPI_WDDM_PAGING_BUFFER_SIZE  65536u
#define EPI_GPUVA_BITS               36u
#define EPI_PT_LEVELS                3u
#define EPI_PT_LEAF_BITS             9u
#define EPI_PT_ROOT_BITS             6u
#define EPI_PT_INDEX_BITS_AT(l)      ((l) == EPI_PT_LEVELS - 1 ? EPI_PT_ROOT_BITS : EPI_PT_LEAF_BITS)
#define EPI_PT_ENTRIES_AT(l)         (1u << EPI_PT_INDEX_BITS_AT(l))
#define EPI_PT_BYTES_AT(l)           (EPI_PT_ENTRIES_AT(l) * 8u)

#define EPI_LPAE_VALID               3ULL
#define EPI_LPAE_NS                  (1ULL << 5)
#define EPI_LPAE_AP_EL0              (1ULL << 6)
#define EPI_LPAE_AP_RO               (1ULL << 7)
#define EPI_LPAE_SH_OUTER            (2ULL << 8)
#define EPI_LPAE_AF                  (1ULL << 10)
#define EPI_LPAE_NG                  (1ULL << 11)
#define EPI_LPAE_PXN                 (1ULL << 53)
#define EPI_LPAE_UXN                 (1ULL << 54)
#define EPI_LPAE_NSTABLE             (1ULL << 63)
#define EPI_LPAE_PA_MASK             0x0000FFFFFFFFF000ULL

#pragma warning(push)
#pragma warning(disable : 4201)
struct DXGK_PTE {
    union {
        struct {
            ULONGLONG Valid                : 1;
            ULONGLONG Zero                 : 1;
            ULONGLONG CacheCoherent        : 1;
            ULONGLONG ReadOnly             : 1;
            ULONGLONG NoExecute            : 1;
            ULONGLONG Segment              : 5;
            ULONGLONG LargePage            : 1;
            ULONGLONG PhysicalAdapterIndex : 6;
            ULONGLONG PageTablePageSize    : 2;
            ULONGLONG SystemReserved0      : 1;
            ULONGLONG BlockAccessMode      : 2;
            ULONGLONG Reserved             : 42;
        };
        ULONGLONG Flags;
    };
    union {
        ULONGLONG PageAddress;
        ULONGLONG PageTableAddress;
    };
};
#pragma warning(pop)
static_assert(sizeof(DXGK_PTE) == 16, "DXGK_PTE must be 16 bytes");

#define EPI_PREC_OP  1u
#define EPI_PREC_PTE 2u

#define RtlCopyMemory(d, s, n) std::memcpy((d), (s), (n))
#define RtlZeroMemory(d, n)    std::memset((d), 0, (n))
#include "../../src/epinephrine/wddm/paging_layout.inc"
#pragma warning(push)
#pragma warning(disable : 4505)
#include "../../src/epinephrine/wddm/paging_records.inc"
#pragma warning(pop)
#include "../../src/epinephrine/wddm/paging_store.inc"

struct MockWddm {
    ULONGLONG VidMemPa;
    SIZE_T VidMemSize;
    PFN_NUMBER* Aperture;
    SIZE_T AperturePages;
    ULONGLONG ZeroPagePa;
    ULONG PtInvalid, PtTable, PtZero, PtPage, PtSys, PtVidMem, PtAperture, PtPaBad;
    ULONG PtEntries, W2CacheCleans, TlbFlushes;
    std::vector<std::string> Events;
};

static ULONGLONG TestEpiPtePa(MockWddm* W, UINT Segment, ULONGLONG Address)
{
    if (Segment == 0) { ++W->PtSys; return Address; }
    if (Segment == EPI_WDDM_SEG_VIDMEM)
    {
        if (Address >= W->VidMemSize) { return 0; }
        ++W->PtVidMem;
        return W->VidMemPa + Address;
    }
    if (Segment == EPI_WDDM_SEG_APERTURE)
    {
        const ULONGLONG idx = Address / PAGE_SIZE;
        if (W->Aperture == nullptr || idx >= W->AperturePages || W->Aperture[idx] == 0) { return 0; }
        ++W->PtAperture;
        return ((ULONGLONG)W->Aperture[idx] << PAGE_SHIFT) | (Address & (PAGE_SIZE - 1));
    }
    return 0;
}

// Mirrors EpiPteToDesc in src/epinephrine/wddm/paging.inc
static ULONGLONG TestEpiPteToDesc(MockWddm* W, const DXGK_PTE& e, ULONG Level)
{
    if (!e.Valid && !(Level == 0 && e.Zero)) { ++W->PtInvalid; return 0; }
    if (Level != 0)
    {
        const ULONGLONG pa = TestEpiPtePa(W, (UINT)e.Segment, e.PageTableAddress << PAGE_SHIFT);
        if (pa == 0 || pa >= (1ULL << 36) || (pa & (PAGE_SIZE - 1)) != 0) { ++W->PtPaBad; return 0; }
        ++W->PtTable;
        return (pa & EPI_LPAE_PA_MASK) | EPI_LPAE_VALID | EPI_LPAE_NSTABLE;
    }
    ULONGLONG pa;
    BOOLEAN readOnly = e.ReadOnly ? TRUE : FALSE;
    if (e.Zero)
    {
        ++W->PtZero;
        pa = W->ZeroPagePa;
        readOnly = TRUE;
    }
    else
    {
        pa = TestEpiPtePa(W, (UINT)e.Segment, e.PageAddress << PAGE_SHIFT);
    }
    if (pa == 0 || pa >= (1ULL << 36) || (pa & (PAGE_SIZE - 1)) != 0) { ++W->PtPaBad; return 0; }
    ++W->PtPage;
    ULONGLONG d = (pa & EPI_LPAE_PA_MASK) | EPI_LPAE_VALID | EPI_LPAE_NS | EPI_LPAE_AP_EL0 |
                  EPI_LPAE_SH_OUTER | EPI_LPAE_AF | EPI_LPAE_NG;
    if (readOnly) { d |= EPI_LPAE_AP_RO; }
    if (e.NoExecute) { d |= EPI_LPAE_PXN | EPI_LPAE_UXN; }
    return d;
}

static void TestEpiRunPteUpdate(MockWddm* W, const EPI_PTE_REC* R)
{
    const DXGK_PTE* src = reinterpret_cast<const DXGK_PTE*>(R + 1);
    ULONGLONG* dst = R->Table + R->Start;
    if (R->Repeat)
    {
        const ULONGLONG d = TestEpiPteToDesc(W, src[0], R->Level);
        for (ULONG i = 0; i < R->Count; ++i) { dst[i] = d; }
    }
    else
    {
        for (ULONG i = 0; i < R->Count; ++i) { dst[i] = TestEpiPteToDesc(W, src[i], R->Level); }
    }
    ++W->W2CacheCleans;
    W->PtEntries += R->Count;
    W->Events.push_back(R->Repeat ? "PTE_REPEAT+CLEAN" : "PTE_LIST+CLEAN");
}

static void testGpuMmuCapsInAdapterSource()
{
    std::ifstream f("../../src/epinephrine/wddm/adapter.inc");
    if (!f.is_open()) {
        f.open("src/epinephrine/wddm/adapter.inc");
    }
    assert(f.is_open());
    std::string src((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const auto capsPos = src.find("case DXGKQAITYPE_GPUMMUCAPS:");
    assert(capsPos != std::string::npos);
    const auto nextPos = src.find("case DXGKQAITYPE_PAGETABLELEVELDESC:", capsPos);
    assert(nextPos != std::string::npos);
    const std::string block = src.substr(capsPos, nextPos - capsPos);
    assert(block.find("m->ZeroInPteSupported = 1;") != std::string::npos);
    assert(block.find("m->ReadOnlyMemorySupported = 1;") != std::string::npos);
    assert(block.find("m->DualPteSupported = 0;") != std::string::npos);
    assert(block.find("m->CacheCoherentMemorySupported = 1;") != std::string::npos);
    assert(block.find("m->LeafPageTableSizeFor64KPagesInBytes = 0;") != std::string::npos);

    // Also verify paging.inc accepts Valid==0 && Zero==1 on leaf PTEs
    std::ifstream pf("../../src/epinephrine/wddm/paging.inc");
    if (!pf.is_open()) {
        pf.open("src/epinephrine/wddm/paging.inc");
    }
    assert(pf.is_open());
    std::string psrc((std::istreambuf_iterator<char>(pf)), std::istreambuf_iterator<char>());
    assert(psrc.find("if (!e.Valid && !(Level == 0 && e.Zero))") != std::string::npos);
}

static void testPteTranslation()
{
    PFN_NUMBER aperture[8] = { 0, 0x10100ULL, 0x10101ULL, 0 };
    MockWddm w{};
    w.VidMemPa = 0x90000000ULL;
    w.VidMemSize = 128ULL * 1024 * 1024;
    w.Aperture = aperture;
    w.AperturePages = 8;
    w.ZeroPagePa = 0x88004000ULL;

    const ULONGLONG baseLeafBits = EPI_LPAE_VALID | EPI_LPAE_NS | EPI_LPAE_AP_EL0 |
                                   EPI_LPAE_SH_OUTER | EPI_LPAE_AF | EPI_LPAE_NG;

    // 1. Invalid leaf PTE (Valid=0, Zero=0) -> 0
    DXGK_PTE inv{};
    assert(TestEpiPteToDesc(&w, inv, 0) == 0);
    assert(w.PtInvalid == 1);

    // 2. Zero leaf PTE with Valid=1, Zero=1 -> ZeroPagePa + AP_RO
    DXGK_PTE z1{};
    z1.Valid = 1;
    z1.Zero = 1;
    const ULONGLONG dZ1 = TestEpiPteToDesc(&w, z1, 0);
    assert(dZ1 == (w.ZeroPagePa | baseLeafBits | EPI_LPAE_AP_RO));
    assert(w.PtZero == 1 && w.PtPage == 1);

    // 3. Zero leaf PTE with Valid=0, Zero=1 (standard WDDM ZeroInPteSupported representation) -> ZeroPagePa + AP_RO
    DXGK_PTE z0{};
    z0.Valid = 0;
    z0.Zero = 1;
    const ULONGLONG dZ0 = TestEpiPteToDesc(&w, z0, 0);
    assert(dZ0 == dZ1);
    assert(w.PtZero == 2 && w.PtPage == 2 && w.PtInvalid == 1);

    // 4. Non-leaf (Level 1) with Valid=0, Zero=1 must remain invalid (never treat ZeroPage as page table)
    assert(TestEpiPteToDesc(&w, z0, 1) == 0);
    assert(w.PtInvalid == 2);

    // 5. ReadOnly leaf PTE -> PA + AP_RO
    DXGK_PTE ro{};
    ro.Valid = 1;
    ro.ReadOnly = 1;
    ro.Segment = 0;
    ro.PageAddress = 0x81234ULL; // PA 0x81234000
    const ULONGLONG dRo = TestEpiPteToDesc(&w, ro, 0);
    assert(dRo == (0x81234000ULL | baseLeafBits | EPI_LPAE_AP_RO));

    // 6. ReadWrite + NoExecute leaf PTE via aperture segment
    DXGK_PTE rwNx{};
    rwNx.Valid = 1;
    rwNx.NoExecute = 1;
    rwNx.Segment = EPI_WDDM_SEG_APERTURE;
    rwNx.PageAddress = 2; // aperture[2] = 0x10101 -> PA 0x10101000
    const ULONGLONG dRwNx = TestEpiPteToDesc(&w, rwNx, 0);
    assert(dRwNx == (0x10101000ULL | baseLeafBits | EPI_LPAE_PXN | EPI_LPAE_UXN));
    assert((dRwNx & EPI_LPAE_AP_RO) == 0);

    // 7. VidMem leaf PTE
    DXGK_PTE vm{};
    vm.Valid = 1;
    vm.Segment = EPI_WDDM_SEG_VIDMEM;
    vm.PageAddress = 16; // offset 64 KiB
    assert(TestEpiPteToDesc(&w, vm, 0) == ((w.VidMemPa + 0x10000ULL) | baseLeafBits));

    // 8. Table descriptor at Level 1
    DXGK_PTE tbl{};
    tbl.Valid = 1;
    tbl.Segment = 0;
    tbl.PageTableAddress = 0x80010ULL;
    assert(TestEpiPteToDesc(&w, tbl, 1) == (0x80010000ULL | EPI_LPAE_VALID | EPI_LPAE_NSTABLE));
    assert(w.PtTable == 1);

    // 9. Out-of-range PA (>= 36-bit) rejected
    DXGK_PTE oob{};
    oob.Valid = 1;
    oob.Segment = 0;
    oob.PageAddress = (1ULL << (36 - 12)); // 64 GiB boundary
    assert(TestEpiPteToDesc(&w, oob, 0) == 0);
    assert(w.PtPaBad == 1);
}

static void testSparseTileRepeatRemapAndTlbOrder()
{
    static EPI_PAGING_STORE store{};
    MockWddm w{};
    w.ZeroPagePa = 0x88004000ULL;

    ULONGLONG leafTable[512]{};
    const ULONGLONG baseLeafBits = EPI_LPAE_VALID | EPI_LPAE_NS | EPI_LPAE_AP_EL0 |
                                   EPI_LPAE_SH_OUTER | EPI_LPAE_AF | EPI_LPAE_NG;
    const ULONGLONG expectedZeroDesc = w.ZeroPagePa | baseLeafBits | EPI_LPAE_AP_RO;

    // Build a paging buffer containing:
    //   [rec 0] Repeat 16-page (64 KiB tile) fill to ZeroPagePa at Start=32..47
    //   [rec 1] FLUSH_TLB op record
    unsigned char buf[256]{};
    const ULONG pteBytes = EPI_PREC_ALIGN(static_cast<ULONG>(sizeof(EPI_PTE_REC) + sizeof(DXGK_PTE)));
    auto* r0 = reinterpret_cast<EPI_PTE_REC*>(buf);
    r0->H.Kind = EPI_PREC_PTE;
    r0->H.Bytes = pteBytes;
    r0->Table = leafTable;
    r0->Start = 32;
    r0->Count = 16; // 64 KiB sparse tile = 16 x 4 KiB pages
    r0->Repeat = 1;
    r0->Level = 0;
    DXGK_PTE zeroPte{};
    zeroPte.Valid = 0;
    zeroPte.Zero = 1;
    std::memcpy(r0 + 1, &zeroPte, sizeof(zeroPte));
    assert(EpiValidPteRecord(&r0->H));

    const ULONG flushBytes = EPI_PREC_ALIGN(static_cast<ULONG>(sizeof(EPI_PAGING_REC) + 8));
    auto* r1 = reinterpret_cast<EPI_PAGING_REC*>(buf + pteBytes);
    r1->Kind = EPI_PREC_OP;
    r1->Bytes = flushBytes;

    // Stage both records in PagingStore and claim as one submission
    assert(EpiStageRecord(&store, 0x200000ULL, 0x5000ULL, 0, r0, pteBytes, 0xCAFEULL));
    assert(EpiStageRecord(&store, 0x200000ULL, 0x5000ULL, pteBytes, r1, flushBytes, 0xCAFEULL));

    ULONG start = 0, matches = 0;
    EPI_PAGING_SLOT* slot = EpiClaimRange(&store, 0x200000ULL, pteBytes + flushBytes, 0, &start, &matches, 0xCAFEULL);
    assert(slot && start == 0 && matches == 1);

    // Execute records in order (mirrors EpiWddmRunPagingInner)
    ULONG pos = start;
    const ULONG end = start + pteBytes + flushBytes;
    while (pos < end)
    {
        const auto* h = reinterpret_cast<const EPI_PAGING_REC*>(slot->Data + pos);
        pos += h->Bytes;
        if (h->Kind == EPI_PREC_PTE)
        {
            assert(EpiValidPteRecord(h));
            TestEpiRunPteUpdate(&w, reinterpret_cast<const EPI_PTE_REC*>(h));
        }
        else if (h->Kind == EPI_PREC_OP)
        {
            ++w.TlbFlushes;
            w.Events.push_back("FLUSH_TLB");
        }
    }
    EpiFinishRange(slot, start, end, false);

    // Verify all 16 entries in [32..47] equal ZeroPagePa (RO) and neighbors [31], [48] are untouched (0)
    assert(leafTable[31] == 0 && leafTable[48] == 0);
    for (ULONG i = 32; i < 48; ++i) { assert(leafTable[i] == expectedZeroDesc); }
    assert(w.PtEntries == 16 && w.W2CacheCleans == 1 && w.TlbFlushes == 1);
    assert(w.Events.size() == 2 && w.Events[0] == "PTE_REPEAT+CLEAN" && w.Events[1] == "FLUSH_TLB");

    // Remap the same 64 KiB tile [32..47] to 16 distinct writable physical pages (non-repeat), then unmap to Invalid
    unsigned char mapBuf[512]{};
    const ULONG mapBytes = EPI_PREC_ALIGN(static_cast<ULONG>(sizeof(EPI_PTE_REC) + 16 * sizeof(DXGK_PTE)));
    auto* rm = reinterpret_cast<EPI_PTE_REC*>(mapBuf);
    rm->H.Kind = EPI_PREC_PTE;
    rm->H.Bytes = mapBytes;
    rm->Table = leafTable;
    rm->Start = 32;
    rm->Count = 16;
    rm->Repeat = 0;
    rm->Level = 0;
    auto* ptes = reinterpret_cast<DXGK_PTE*>(rm + 1);
    for (ULONG i = 0; i < 16; ++i)
    {
        ptes[i] = {};
        ptes[i].Valid = 1;
        ptes[i].Segment = 0;
        ptes[i].PageAddress = 0xA0000ULL + i;
    }
    assert(EpiValidPteRecord(&rm->H));
    TestEpiRunPteUpdate(&w, rm);
    for (ULONG i = 0; i < 16; ++i)
    {
        assert(leafTable[32 + i] == (((0xA0000ULL + i) << PAGE_SHIFT) | baseLeafBits));
    }

    // Unmap [32..47] with Repeat invalid PTE -> all 16 descriptors become 0
    DXGK_PTE invalidPte{};
    std::memcpy(r0 + 1, &invalidPte, sizeof(invalidPte));
    TestEpiRunPteUpdate(&w, r0);
    for (ULONG i = 32; i < 48; ++i) { assert(leafTable[i] == 0); }

    // Overflow boundary check: a full 512-entry non-repeat PTE update is 32 + 512*16 = 8224 bytes;
    // when remaining DmaSize < 8224 it must trigger STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER.
    const ULONG fullLeafBytes = EPI_PREC_ALIGN(static_cast<ULONG>(sizeof(EPI_PTE_REC) + 512 * sizeof(DXGK_PTE)));
    assert(fullLeafBytes == 8224u);
    assert(fullLeafBytes <= EPI_WDDM_PAGING_BUFFER_SIZE);
    assert(EpiPublishPagingRange(true, EPI_WDDM_PAGING_BUFFER_SIZE - fullLeafBytes, fullLeafBytes));
    assert(!EpiPublishPagingRange(true, EPI_WDDM_PAGING_BUFFER_SIZE - fullLeafBytes + 8, fullLeafBytes));
}

int main()
{
    testGpuMmuCapsInAdapterSource();
    testPteTranslation();
    testSparseTileRepeatRemapAndTlbOrder();
    puts("Sparse GpuMmu: caps, Zero/ReadOnly/Invalid PTEs, 64 KiB Repeat tile fill/remap/unmap, TLB flush order passed");
    return 0;
}
