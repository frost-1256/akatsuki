// SPDX-License-Identifier: MIT
// Which processes draw with the GPU, the log rotation (umd/epi_umd_cfg.hxx) and the surface layout shared by the kernel
// driver and the user-mode drivers (epi_surface.hxx).
#include <stddef.h>
#include <stdio.h>
#include "../../src/epinephrine/umd/epi_umd_cfg.hxx"
#include "../../src/epinephrine/epi_surface.hxx"

static int g_Fails = 0, g_Checks = 0;
#define CHECK(cond) do { ++g_Checks; if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); ++g_Fails; } } while (0)

static void TestAppList()
{
    // umd.cfg missing, unreadable (sandbox), or without the key: everything draws with the GPU.
    CHECK(EpiAppListAllows(EPI_VK_APPS_DEFAULT, L"msedge.exe"));
    CHECK(EpiAppListAllows(EPI_VK_APPS_DEFAULT, L"dwm.exe"));
    CHECK(!EpiAppListAllows(L"none", L"dwm.exe"));
    CHECK(!EpiAppListAllows(L"NONE", L"none"));
    CHECK(!EpiAppListAllows(L"*;none", L"dwm.exe"));
    CHECK(!EpiAppListAllows(L"", L"dwm.exe"));
    CHECK(!EpiAppListAllows(L" ; , \t", L"dwm.exe"));
    // Names
    CHECK(EpiAppListAllows(L"dwm.exe; Notepad.exe", L"notepad.EXE"));
    CHECK(EpiAppListAllows(L" dwm.exe\t,x.exe", L"dwm.exe"));
    CHECK(!EpiAppListAllows(L"dwm.exe;notepad.exe", L"note.exe"));
    CHECK(!EpiAppListAllows(L"dwm.exe", L"dwm.exe2"));
    CHECK(!EpiAppListAllows(L"dwm.ex", L"dwm.exe"));
    // Exceptions win wherever they stand, and alone they mean "all others".
    CHECK(!EpiAppListAllows(L"*;!dwm.exe", L"dwm.exe"));
    CHECK(!EpiAppListAllows(L"!dwm.exe;*", L"DWM.exe"));
    CHECK(EpiAppListAllows(L"*;!dwm.exe", L"explorer.exe"));
    CHECK(EpiAppListAllows(L"!dwm.exe", L"explorer.exe"));
    CHECK(EpiAppListAllows(L" !dwm.exe , !a.exe", L"explorer.exe"));
    CHECK(!EpiAppListAllows(L"!dwm.exe,!a.exe", L"a.exe"));
    CHECK(!EpiAppListAllows(L"!dwm.exe,b.exe", L"explorer.exe"));
    CHECK(EpiAppListAllows(L"!dwm.exe,b.exe", L"b.exe"));
    CHECK(!EpiAppListAllows(L"!*", L"explorer.exe"));
    CHECK(!EpiAppListAllows(L"!", L"explorer.exe"));

    CHECK(wcscmp(EpiBaseName(L"C:\\Windows\\System32\\dwm.exe"), L"dwm.exe") == 0);
    CHECK(wcscmp(EpiBaseName(L"dwm.exe"), L"dwm.exe") == 0);
    CHECK(wcscmp(EpiBaseName(L"\\\\?\\C:/a/b.exe"), L"b.exe") == 0);

    // LogLevel defaults to 0 (quiet) when absent or unreadable, and reads explicit values when present.
    WCHAR dir[MAX_PATH] = {}, cfg[MAX_PATH] = {};
    GetTempPathW(ARRAYSIZE(dir), dir);
    swprintf_s(cfg, L"%sepi_umd_cfg_test_%lu.cfg", dir, GetCurrentProcessId());
    DeleteFileW(cfg);
    CHECK(EpiReadLogLevel(cfg) == 0u);
    WritePrivateProfileStringW(L"umd", L"LogLevel", L"1", cfg);
    CHECK(EpiReadLogLevel(cfg) == 1u);
    WritePrivateProfileStringW(L"umd", L"LogLevel", L"0", cfg);
    CHECK(EpiReadLogLevel(cfg) == 0u);
    DeleteFileW(cfg);
    CHECK(EpiCachedExeName()[0] != '\0');
}

static LONGLONG FileBytes(const WCHAR* path)
{
    WIN32_FILE_ATTRIBUTE_DATA a = {};
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &a)) { return -1; }
    return ((LONGLONG)a.nFileSizeHigh << 32) | a.nFileSizeLow;
}

static bool WriteLine(const WCHAR* path, const WCHAR* old, LONGLONG max, const char* text)
{
    HANDLE h = EpiOpenLog(path, old, max);
    if (h == INVALID_HANDLE_VALUE) { return false; }
    DWORD n = 0;
    const BOOL ok = WriteFile(h, text, (DWORD)strlen(text), &n, NULL);
    CloseHandle(h);
    return ok != FALSE;
}

static void TestLog()
{
    WCHAR dir[MAX_PATH] = {}, path[MAX_PATH] = {}, old[MAX_PATH] = {};
    GetTempPathW(ARRAYSIZE(dir), dir);
    swprintf_s(path, L"%sepi_umd_cfg_test_%lu.log", dir, GetCurrentProcessId());
    swprintf_s(old, L"%s.1", path);
    const char line[] = "0123456789abcde\n";   // 16 bytes
    const LONGLONG max = 64;
    for (int i = 0; i < 4; ++i) { CHECK(WriteLine(path, old, max, line)); }
    CHECK(FileBytes(path) == 64 && FileBytes(old) == -1);
    CHECK(WriteLine(path, old, max, line));    // full: rotated first
    CHECK(FileBytes(path) == 16 && FileBytes(old) == 64);
    for (int i = 0; i < 100; ++i) { CHECK(WriteLine(path, old, max, line)); }
    CHECK(FileBytes(path) <= max && FileBytes(old) == max);

    // Another process that logs at the same time does not block the rotation.
    while (FileBytes(path) < max) { CHECK(WriteLine(path, old, max, line)); }
    HANDLE other = EpiOpenLog(path, old, max + 1);
    CHECK(other != INVALID_HANDLE_VALUE);
    CHECK(WriteLine(path, old, max, line));
    CHECK(FileBytes(path) == 16);
    CloseHandle(other);

    // A program that keeps the old file open without sharing makes the line get lost, not the limit.
    while (FileBytes(path) < max) { CHECK(WriteLine(path, old, max, line)); }
    HANDLE locked = CreateFileW(old, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(locked != INVALID_HANDLE_VALUE);
    CHECK(!WriteLine(path, old, max, line));
    CHECK(FileBytes(path) == max);
    CloseHandle(locked);
    DeleteFileW(path);
    DeleteFileW(old);
}

static void TestSurface()
{
    CHECK(EpiSurfacePitch32(655) == 656u * 4u && EpiSurfacePitch32(656) == 656u * 4u);
    CHECK(EpiSurfaceRows(679) == 680u);
    CHECK(EpiSurfaceBytes32(656, 679, 0) == 2624u * 680u);
    // The trailer starts on a page of its own behind the pixels.
    const unsigned int pixels = 2624u * 680u, bytes = EpiSurfaceBytes32(656, 679, 1);
    CHECK(bytes % 4096u == 0 && bytes - EPI_SURFACE_TRAILER_BYTES >= pixels && bytes - EPI_SURFACE_TRAILER_BYTES < pixels + 4096u);
    CHECK(EpiSurfaceBytes32(1024, 2, 1) == 3u * 4096u);   // the pixels end at a page boundary already
    CHECK(sizeof(EPI_SURFACE_TRAILER) == 16u && offsetof(EPI_SURFACE_TRAILER, Stamp) == 8u);
}

static void TestD3d12Backend()
{
    WCHAR dir[MAX_PATH] = {}, cfg[MAX_PATH] = {};
    GetTempPathW(ARRAYSIZE(dir), dir);
    swprintf_s(cfg, L"%sepi_umd_d3d12_test_%lu.cfg", dir, GetCurrentProcessId());
    DeleteFileW(cfg);

    // Missing file -> deny (false) by default.
    CHECK(!EpiPickD3d12Backend(cfg, "epid3d12demo.exe"));
    CHECK(!EpiPickD3d12Backend(cfg, "dwm.exe"));
    CHECK(!EpiPickD3d12Backend(NULL, "epid3d12demo.exe"));
    CHECK(!EpiPickD3d12Backend(L"", "epid3d12demo.exe"));
    CHECK(!EpiPickD3d12Backend(cfg, NULL));
    CHECK(!EpiPickD3d12Backend(cfg, ""));

    // Empty D3d12Apps= -> deny (false).
    WritePrivateProfileStringW(L"umd", L"D3d12Apps", L"", cfg);
    CHECK(!EpiPickD3d12Backend(cfg, "epid3d12demo.exe"));
    CHECK(!EpiPickD3d12Backend(cfg, "dwm.exe"));

    // Whitespace / separators / none -> deny (false).
    WritePrivateProfileStringW(L"umd", L"D3d12Apps", L" ; , \t", cfg);
    CHECK(!EpiPickD3d12Backend(cfg, "epid3d12demo.exe"));
    WritePrivateProfileStringW(L"umd", L"D3d12Apps", L"none", cfg);
    CHECK(!EpiPickD3d12Backend(cfg, "epid3d12demo.exe"));

    // Exact exe name matches case-insensitively (including full path) and denies others.
    WritePrivateProfileStringW(L"umd", L"D3d12Apps", L"epid3d12demo.exe", cfg);
    CHECK(EpiPickD3d12Backend(cfg, "epid3d12demo.exe"));
    CHECK(EpiPickD3d12Backend(cfg, "EpiD3D12Demo.EXE"));
    CHECK(EpiPickD3d12Backend(cfg, "C:\\tools\\EpiD3D12Demo.exe"));
    CHECK(!EpiPickD3d12Backend(cfg, "dwm.exe"));
    CHECK(!EpiPickD3d12Backend(cfg, "epid3d12demo.exe2"));

    // Comma and semicolon-separated list.
    WritePrivateProfileStringW(L"umd", L"D3d12Apps", L"epid3d12demo.exe, dx12cube.exe; test12.exe", cfg);
    CHECK(EpiPickD3d12Backend(cfg, "epid3d12demo.exe"));
    CHECK(EpiPickD3d12Backend(cfg, "DX12CUBE.EXE"));
    CHECK(EpiPickD3d12Backend(cfg, "test12.exe"));
    CHECK(!EpiPickD3d12Backend(cfg, "explorer.exe"));

    // Wildcard * matches all processes.
    WritePrivateProfileStringW(L"umd", L"D3d12Apps", L"*", cfg);
    CHECK(EpiPickD3d12Backend(cfg, "epid3d12demo.exe"));
    CHECK(EpiPickD3d12Backend(cfg, "dwm.exe"));
    CHECK(EpiPickD3d12Backend(cfg, "explorer.exe"));

    // Wildcard with exclusion: *,!dwm.exe excludes dwm.exe case-insensitively.
    WritePrivateProfileStringW(L"umd", L"D3d12Apps", L"*,!dwm.exe", cfg);
    CHECK(!EpiPickD3d12Backend(cfg, "dwm.exe"));
    CHECK(!EpiPickD3d12Backend(cfg, "DWM.EXE"));
    CHECK(EpiPickD3d12Backend(cfg, "epid3d12demo.exe"));
    CHECK(EpiPickD3d12Backend(cfg, "explorer.exe"));

    // ForceWarp=1 ALWAYS overrides D3d12Apps=* and explicit exe names to false.
    WritePrivateProfileStringW(L"umd", L"D3d12Apps", L"*", cfg);
    WritePrivateProfileStringW(L"umd", L"ForceWarp", L"1", cfg);
    CHECK(!EpiPickD3d12Backend(cfg, "epid3d12demo.exe"));
    CHECK(!EpiPickD3d12Backend(cfg, "dwm.exe"));

    WritePrivateProfileStringW(L"umd", L"D3d12Apps", L"epid3d12demo.exe", cfg);
    CHECK(!EpiPickD3d12Backend(cfg, "epid3d12demo.exe"));

    // ForceWarp=0 restores D3d12Apps matching.
    WritePrivateProfileStringW(L"umd", L"ForceWarp", L"0", cfg);
    CHECK(EpiPickD3d12Backend(cfg, "epid3d12demo.exe"));
    CHECK(!EpiPickD3d12Backend(cfg, "dwm.exe"));

    DeleteFileW(cfg);
}

int main()
{
    TestAppList();
    TestD3d12Backend();
    TestLog();
    TestSurface();
    printf("umd_cfg_test: %d checks, %d failures\n", g_Checks, g_Fails);
    return g_Fails ? 1 : 0;
}
