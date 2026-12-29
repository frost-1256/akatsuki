// SPDX-License-Identifier: MIT
typedef struct _EPI_PAGING_REC
{
    ULONG Kind;
    ULONG Bytes;
} EPI_PAGING_REC;

typedef struct _EPI_PTE_REC
{
    EPI_PAGING_REC H;
    ULONGLONG*     Table;        // CPU address of the page table (CPU_VIRTUAL update mode), 8-byte descriptors
    ULONG          Start, Count;
    ULONG          Repeat, Level;
} EPI_PTE_REC;

// Self-contained PFN snapshots. VidMm can reuse the source MDL after BuildPagingBuffer.
#define EPI_PREC_MAP   3
#define EPI_PREC_UNMAP 4
struct EPI_APERTURE_REC
{
    EPI_PAGING_REC H;
    ULONG First, Count;
};

#define EPI_PREC_ALIGN(n) (((n) + 7u) & ~7u)
