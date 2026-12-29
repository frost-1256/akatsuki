// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <cassert>
#include <cstdio>
#include <vector>
using ULONG=std::uint32_t; using LONG=long; using LONG64=long long;
using ULONGLONG=std::uint64_t; using UCHAR=unsigned char; using BOOLEAN=bool;
using NTSTATUS=std::int32_t; using PVOID=void*; using VOID=void;
#define TRUE true
#define FALSE false
#define NT_SUCCESS(s) ((s)>=0)
#define STATUS_SUCCESS 0
#define STATUS_DEVICE_NOT_READY (-1)
#define STATUS_UNSUCCESSFUL (-2)
#define STATUS_INVALID_DEVICE_STATE (-3)
#define STATUS_IO_DEVICE_ERROR (-4)
#define STATUS_IO_TIMEOUT (-5)
static ULONG regs[1024],fence[1024],unmasked;
static unsigned reads,writes; static bool sticky,deliver; static ULONGLONG now=1000;
static std::vector<int> events;
static void OnWrite(volatile ULONG*,ULONG);
static ULONG gdscr, gxHm;
inline ULONG READ_REGISTER_ULONG(volatile ULONG* p) {
    if (p!=&gdscr && p!=&gxHm) { ++reads; }
    return *p;
}
inline void WRITE_REGISTER_ULONG(volatile ULONG* p,ULONG v) { ++writes; OnWrite(p,v); }
inline void KeMemoryBarrier() {}
inline LONG InterlockedExchange(volatile LONG* p,LONG v) {LONG old=*p;*p=v;return old;}
inline LONG InterlockedOr(volatile LONG* p,LONG v) {LONG old=*p;*p|=v;return old;}
inline LONG InterlockedIncrement(volatile LONG* p) { return ++*p; }
inline LONG InterlockedCompareExchange(volatile LONG* p,LONG v,LONG c) {LONG old=*p;if(old==c)*p=v;return old;}
inline LONG64 InterlockedExchange64(volatile LONG64* p,LONG64 v) {LONG64 old=*p;*p=v;return old;}
inline LONG64 InterlockedCompareExchange64(volatile LONG64* p,LONG64 v,LONG64 c) {LONG64 old=*p;if(old==c)*p=v;return old;}
inline ULONGLONG KeQueryInterruptTimePrecise(ULONGLONG* qpc) {*qpc=now;return now;}
static void OnStall();
inline void KeStallExecutionProcessor(ULONG us) {now+=us*10;OnStall();}
