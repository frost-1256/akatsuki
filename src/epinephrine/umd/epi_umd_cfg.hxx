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
