// SPDX-License-Identifier: MIT
// Epinephrine user-mode drivers - which processes draw with the GPU, and the log files. No DDI types here, so
// tools/smmu_test/umd_cfg_test.cxx runs it on the host.
#pragma once

#include <windows.h>
#include <string.h>
#include <wchar.h>

// umd.cfg VkApps: names of executables, separated by ';' or ','. "*" is every process, "!name.exe" is an exception
// (wherever it stands), "none" is no process. A list with nothing but exceptions means all others.
//
// Everything uses the GPU unless the file says otherwise. Sandboxed processes (AppContainer, the LPAC of the Edge GPU
// process) can only read the file when its ACL allows it, and get the default if it does not.
#define EPI_VK_APPS_DEFAULT L"*"

// umd.cfg D3d12Apps: same list syntax as VkApps, except default is empty (deny all) so inbox OS apps stay on WARP
// D3D12 until explicitly opted in. ForceWarp=1 always overrides D3d12Apps to false.
#define EPI_D3D12_APPS_DEFAULT L""

static inline const WCHAR* EpiBaseName(const WCHAR* Path)
{
    const WCHAR* base = Path;
    for (const WCHAR* p = Path; *p; ++p) { if (*p == L'\\' || *p == L'/') { base = p + 1; } }
    return base;
}

static inline BOOL EpiAppListAllows(const WCHAR* List, const WCHAR* Exe)
{
    BOOL allowed = FALSE, names = FALSE, exceptions = FALSE;
    for (const WCHAR* cur = List; *cur;)
    {
        const size_t len = wcscspn(cur, L";,");
        const WCHAR* start = cur;
        const WCHAR* end = cur + len;
        cur = *end ? end + 1 : end;
        while (start < end && (*start == L' ' || *start == L'\t')) { ++start; }
        while (end > start && (end[-1] == L' ' || end[-1] == L'\t')) { --end; }
        const BOOL except = (start < end && *start == L'!') ? TRUE : FALSE;
        if (except) { ++start; }
        const size_t n = (size_t)(end - start);
        if (n == 0) { continue; }
        const BOOL match = ((n == 1 && *start == L'*') || (wcslen(Exe) == n && _wcsnicmp(start, Exe, n) == 0)) ? TRUE : FALSE;
        if (except)
        {
            if (match) { return FALSE; }
            exceptions = TRUE;
        }
        else
        {
            names = TRUE;
            if (n == 4 && _wcsnicmp(start, L"none", 4) == 0) { return FALSE; }
            if (match) { allowed = TRUE; }
        }
    }
    return (allowed || (exceptions && !names)) ? TRUE : FALSE;
}

static inline bool EpiPickD3d12Backend(const WCHAR* CfgPath, const char* ExeName)
{
    if (CfgPath == NULL || CfgPath[0] == 0 || ExeName == NULL || ExeName[0] == 0) { return false; }

    WCHAR forceWarp[32] = {};
    GetPrivateProfileStringW(L"umd", L"ForceWarp", L"", forceWarp, (DWORD)(sizeof(forceWarp) / sizeof(forceWarp[0])),
                             CfgPath);
    if (forceWarp[0] != 0 && wcstoul(forceWarp, NULL, 0) != 0) { return false; }

    WCHAR list[512] = {};
    GetPrivateProfileStringW(L"umd", L"D3d12Apps", EPI_D3D12_APPS_DEFAULT, list,
                             (DWORD)(sizeof(list) / sizeof(list[0])), CfgPath);
    if (list[0] == 0) { return false; }

    WCHAR exeW[MAX_PATH] = {};
    if (MultiByteToWideChar(CP_UTF8, 0, ExeName, -1, exeW, (int)(sizeof(exeW) / sizeof(exeW[0]))) <= 0)
    {
        return false;
    }
    return EpiAppListAllows(list, EpiBaseName(exeW)) != FALSE;
}

// Opens a log for one more line. A full file becomes OldPath, which replaces the previous one. INVALID_HANDLE_VALUE
// when it is full and this process may not rename it: the line is dropped then, so the two files stay below twice the limit.
static inline HANDLE EpiOpenLog(const WCHAR* Path, const WCHAR* OldPath, LONGLONG MaxBytes)
{
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        // With FILE_SHARE_DELETE the file can be renamed while other processes write into it.
        HANDLE h = CreateFileW(Path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                               OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        LARGE_INTEGER size = {};
        if (h == INVALID_HANDLE_VALUE || !GetFileSizeEx(h, &size) || size.QuadPart < MaxBytes) { return h; }
        CloseHandle(h);
        if (attempt == 0 && !MoveFileExW(Path, OldPath, MOVEFILE_REPLACE_EXISTING)) { break; }
    }
    return INVALID_HANDLE_VALUE;
}

#define EPI_LOG_MAX_BYTES (512 * 1024)

// umd.cfg LogLevel: 0 (default) = errors, warnings, fallbacks and slow submits only; 1 = verbose lifecycle trace.
#define EPI_LOG_LEVEL_DEFAULT 0u

static inline UINT EpiReadLogLevel(const WCHAR* CfgPath)
{
    WCHAR s[32] = {};
    GetPrivateProfileStringW(L"umd", L"LogLevel", L"", s, (DWORD)(sizeof(s) / sizeof(s[0])), CfgPath);
    if (s[0] == 0) { return EPI_LOG_LEVEL_DEFAULT; }
    return (UINT)wcstoul(s, NULL, 0);
}

static inline const char* EpiCachedExeName()
{
    static volatile LONG s_Init = 0;
    static char s_Exe[64] = "?";
    if (InterlockedCompareExchange(&s_Init, 0, 0) == 2) { return s_Exe; }
    if (InterlockedCompareExchange(&s_Init, 1, 0) == 0)
    {
        WCHAR exeW[MAX_PATH] = L"?";
        GetModuleFileNameW(NULL, exeW, MAX_PATH);
        const WCHAR* base = EpiBaseName(exeW);
        char tmp[64] = {};
        if (WideCharToMultiByte(CP_UTF8, 0, base, -1, tmp, (int)sizeof(tmp), NULL, NULL) > 0)
        {
            memcpy(s_Exe, tmp, sizeof(s_Exe));
            s_Exe[sizeof(s_Exe) - 1] = '\0';
        }
        InterlockedExchange(&s_Init, 2);
        return s_Exe;
    }
    return "?";
}
