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

#define EPI_PREC_ALIGN(n) (((n) + 7u) & ~7u)
