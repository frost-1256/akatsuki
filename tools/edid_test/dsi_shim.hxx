// SPDX-License-Identifier: MIT
// Host test shim: just enough of the kernel headers for epi_dsi.hxx and the epi_dsi_*.inc files.
#pragma once
#include <cstdint>
#include <cstdio>
#include <sal.h>

typedef uint8_t BOOLEAN, UCHAR; typedef uint32_t ULONG; typedef uint64_t ULONGLONG; typedef void* HANDLE; typedef const wchar_t* PCWSTR; typedef int32_t LONG, NTSTATUS; typedef void VOID, *PVOID;
typedef int FAST_MUTEX; struct EPI_HW_RESOURCES; typedef void* PQUERY_INTERFACE;
#define TRUE 1
#define FALSE 0
#define MAXULONG 0xFFFFFFFFu
#define _IRQL_requires_(x)
#define PASSIVE_LEVEL 0
#define PAGED_CODE()
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define STATUS_SUCCESS            ((NTSTATUS)0)
#define STATUS_DEVICE_NOT_READY   ((NTSTATUS)0xC00000A3)
#define STATUS_DEVICE_BUSY        ((NTSTATUS)0x80000011)
#define STATUS_IO_TIMEOUT         ((NTSTATUS)0xC00000B5)
#define STATUS_NOT_SUPPORTED      ((NTSTATUS)0xC00000BB)
static int g_Locked = 0;
static void ExAcquireFastMutex(FAST_MUTEX*) { ++g_Locked; }
static void ExReleaseFastMutex(FAST_MUTEX*) { --g_Locked; }

#include "../../src/epinephrine/epi_dsi.hxx"
#include "../../src/epinephrine/epi_dsi_regs.hxx"
#include "../../src/epinephrine/epi_dsi_boost.hxx"
