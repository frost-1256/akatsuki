// SPDX-License-Identifier: MIT
// VkPipelineCache on disk (umd_vk/epiumd_vk_cache.h) with a simulated driver. Real files and registry values, in a
// directory below %TEMP% and a key below HKCU that are both removed at the end.
#pragma warning(disable : 4201)
#include "../../src/epinephrine/umd_vk/epiumd_vk_cache.h"

#include <mutex>
#include <set>
#include <stdarg.h>
#include <stdio.h>
#include <string>
#include <vector>
#pragma comment(lib, "advapi32.lib")

static int g_Fails = 0, g_Checks = 0;
#define CHECK(cond) do { ++g_Checks; if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); ++g_Fails; } } while (0)

// ---- Simulated driver: a cache is a set of numbers, serialized as UUID and sorted list, padded per entry ----

struct FakeCache { std::mutex lock; std::set<uint32_t> items; };
static size_t g_EntryBytes = 1000;
static volatile LONG g_Live = 0, g_Creates = 0, g_Merges = 0, g_RefuseData = 0;
static HANDLE g_Gate = nullptr;     // GetData with a buffer waits for it
static HANDLE g_InMerge = nullptr, g_MergeGate = nullptr;   // a merge sets the first and waits for the second
static std::mutex g_DeviceLock;
static std::set<VkPipelineCache> g_Device;   // caches that a device compiles into: never part of a merge
static std::mutex g_LogLock;
static std::vector<std::string> g_Log;

static void Log(const char* fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    std::lock_guard<std::mutex> l(g_LogLock);
    g_Log.push_back(line);
}
static int Logged(const char* part)
{
    std::lock_guard<std::mutex> l(g_LogLock);
    int n = 0;
    for (const std::string& s : g_Log) if (s.find(part) != std::string::npos) ++n;
    return n;
}

static FakeCache* C(VkPipelineCache c) { return reinterpret_cast<FakeCache*>(c); }
static VkResult VKAPI_CALL FakeCreate(VkDevice, const VkPipelineCacheCreateInfo* ci, const VkAllocationCallbacks*, VkPipelineCache* out)
{
    InterlockedIncrement(&g_Creates);
    if (ci->initialDataSize && g_RefuseData) return VK_ERROR_INITIALIZATION_FAILED;
    FakeCache* c = new FakeCache();
    const uint8_t* p = static_cast<const uint8_t*>(ci->pInitialData);
    for (size_t at = 36; at + g_EntryBytes <= ci->initialDataSize; at += g_EntryBytes) {
        uint32_t v = 0;
        memcpy(&v, p + at, 4);
        c->items.insert(v);
    }
    InterlockedIncrement(&g_Live);
    *out = reinterpret_cast<VkPipelineCache>(c);
    return VK_SUCCESS;
}
static void VKAPI_CALL FakeDestroy(VkDevice, VkPipelineCache c, const VkAllocationCallbacks*)
{
    { std::lock_guard<std::mutex> l(g_DeviceLock); g_Device.erase(c); }
    delete C(c);
    InterlockedDecrement(&g_Live);
}
static VkResult VKAPI_CALL FakeGetData(VkDevice, VkPipelineCache h, size_t* bytes, void* data)
{
    if (data && g_Gate) WaitForSingleObject(g_Gate, INFINITE);
    FakeCache* c = C(h);
    std::lock_guard<std::mutex> l(c->lock);
    const size_t need = 36 + c->items.size() * g_EntryBytes;
    if (!data) { *bytes = need; return VK_SUCCESS; }
    if (*bytes < need) { *bytes = 0; return VK_INCOMPLETE; }
    memset(data, 0x5A, need);
    size_t at = 36;
    for (uint32_t v : c->items) { memcpy(static_cast<uint8_t*>(data) + at, &v, 4); at += g_EntryBytes; }
    *bytes = need;
    return VK_SUCCESS;
}
static VkResult VKAPI_CALL FakeMerge(VkDevice, VkPipelineCache dst, uint32_t n, const VkPipelineCache* src)
{
    InterlockedIncrement(&g_Merges);
    {
        std::lock_guard<std::mutex> l(g_DeviceLock);
        CHECK(g_Device.count(dst) == 0);
        for (uint32_t i = 0; i < n; ++i) CHECK(g_Device.count(src[i]) == 0 && src[i] != dst);
    }
    if (g_MergeGate) { SetEvent(g_InMerge); WaitForSingleObject(g_MergeGate, INFINITE); }
    std::lock_guard<std::mutex> l(C(dst)->lock);
    for (uint32_t i = 0; i < n; ++i) C(dst)->items.insert(C(src[i])->items.begin(), C(src[i])->items.end());
    return VK_SUCCESS;
}

static const EpiVkCacheId c_Id = { 0x5143u, 0x6030500u, 7u, { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 }, 0x1234u, 0x800000u };

static void Setup(EpiVkCacheStore& s)
{
    s.vk = { &FakeCreate, &FakeDestroy, &FakeGetData, &FakeMerge };
    s.dev = reinterpret_cast<VkDevice>(1);
    s.id = c_Id;
    s.log = &Log;
}
static void Compile(EpiVkCacheStore& s, uint32_t first, uint32_t count)
{
    { std::lock_guard<std::mutex> l(g_DeviceLock); g_Device.insert(s.cache); }
    for (uint32_t i = 0; i < count; ++i) {
        bool fresh;
        { std::lock_guard<std::mutex> l(C(s.cache)->lock); fresh = C(s.cache)->items.insert(first + i).second; }
        s.Compiled(!fresh);
    }
}
static void Close(EpiVkCacheStore& s) { s.Stop(); s.Destroy(); }
static bool Finish(EpiVkCacheStore& s)
{
    for (int i = 0; i < 1000 && s.job; ++i) { if (s.job->finished) { s.Harvest(); break; } Sleep(5); }
    return s.job == nullptr;
}

// ---- Files ----

static std::wstring g_Root, g_File;

static std::vector<uint8_t> ReadAll(const std::wstring& path)
{
    std::vector<uint8_t> v;
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return v;
    v.resize(GetFileSize(h, nullptr));
    DWORD n = 0;
    ReadFile(h, v.data(), (DWORD)v.size(), &n, nullptr);
    CloseHandle(h);
    return v;
}
static void WriteAll(const std::wstring& path, const std::vector<uint8_t>& v)
{
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD n = 0;
    WriteFile(h, v.data(), (DWORD)v.size(), &n, nullptr);
    CloseHandle(h);
}
static int CountFiles(const std::wstring& pattern)
{
    WIN32_FIND_DATAW f;
    const HANDLE h = FindFirstFileW(pattern.c_str(), &f);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do { if (!(f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) ++n; } while (FindNextFileW(h, &f));
    FindClose(h);
    return n;
}
static void RemoveTree(const std::wstring& dir)
{
    WIN32_FIND_DATAW f;
    const HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &f);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring n = f.cFileName, p = dir + L"\\" + n;
            if (n == L"." || n == L"..") continue;
            if (!(f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW(p.c_str());
            else if (f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) RemoveDirectoryW(p.c_str());
            else RemoveTree(p);
        } while (FindNextFileW(h, &f));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}

// ---- Tests ----

static void TestFormat()
{
    CHECK(EpiVkCrc32("123456789", 9) == 0xCBF43926u && EpiVkCrc32("", 0) == 0u);
    std::vector<uint8_t> p(100001);
    for (size_t i = 0; i < p.size(); ++i) p[i] = (uint8_t)(i * 7 + (i >> 8));
    uint32_t c = 0xFFFFFFFFu;   // one byte at a time
    for (uint8_t b : p) { c ^= b; for (int k = 0; k < 8; ++k) c = (c >> 1) ^ ((c & 1u) ? 0xEDB88320u : 0u); }
    CHECK(EpiVkCrc32(p.data(), p.size()) == ~c);

    const EpiVkCacheHeader good = EpiVkCacheMakeHeader(c_Id, p.data(), p.size());
    const uint64_t file = sizeof(good) + p.size();
    CHECK(EpiVkCacheCheckHeader(good, file, c_Id) == nullptr);
    CHECK(EpiVkCacheCheckHeader(good, file - 1, c_Id) && EpiVkCacheCheckHeader(good, file + 1, c_Id));
    for (size_t bit = 0; bit < sizeof(good) * 8; ++bit) {
        EpiVkCacheHeader h = good;
        reinterpret_cast<uint8_t*>(&h)[bit / 8] ^= (uint8_t)(1u << (bit % 8));
        CHECK(EpiVkCacheCheckHeader(h, file, c_Id) != nullptr);
    }
    // Every part of the identity counts, also with a correct checksum.
    for (size_t i = 0; i < sizeof(c_Id); ++i) {
        EpiVkCacheId id = c_Id;
        reinterpret_cast<uint8_t*>(&id)[i] ^= 1;
        CHECK(strcmp(EpiVkCacheCheckHeader(good, file, id), "other driver") == 0);
    }
    EpiVkCacheHeader h = good;
    h.version = 2;
    h.headerCrc = EpiVkCrc32(&h, offsetof(EpiVkCacheHeader, headerCrc));
    CHECK(strcmp(EpiVkCacheCheckHeader(h, file, c_Id), "version") == 0);
    for (uint64_t bytes : { 0ull, EPI_VK_CACHE_MAX_BYTES + 1, ~0ull - 63u }) {
        h = good;
        h.payloadBytes = bytes;
        h.headerCrc = EpiVkCrc32(&h, offsetof(EpiVkCacheHeader, headerCrc));
        CHECK(strcmp(EpiVkCacheCheckHeader(h, bytes + sizeof(h), c_Id), "size") == 0);
    }
}

static void TestNames()
{
    const auto name = [](const WCHAR* exe) { WCHAR n[64]; EpiVkCacheFileName(exe, n); return std::wstring(n); };
    CHECK(name(L"C:\\Windows\\System32\\dwm.exe") == L"dwm.bin");
    CHECK(name(L"C:\\Windows\\Explorer.EXE") == L"explorer.bin");
    CHECK(name(L"C:\\Windows\\ImmersiveControlPanel\\SystemSettings.exe") == L"systemsettings.bin");
    CHECK(name(L"D:/a b/my.app-2_x.exe") == L"my.app-2_x.bin");
    CHECK(name(L"C:\\a b.exe") != name(L"C:\\a_b.exe") && name(L"C:\\a b.exe") != name(L"C:\\a+b.exe"));
    CHECK(name(L"C:\\\x30E1\x30E2.exe") != name(L"C:\\\x30E1\x30E3.exe"));
    for (const WCHAR* bad : { L"con.exe", L"NUL.exe", L"aux.x.exe", L"com1.exe", L"lpt9.exe", L"..", L"", L".exe" }) {
        const std::wstring n = name(bad);
        CHECK(n.size() >= 13 && n[8] == L'-' && n.find_first_of(L"\\/:*?\"<>|") == std::wstring::npos);
    }
    const std::wstring a(200, L'a');
    CHECK(name((a + L"1.exe").c_str()).size() < 64 && name((a + L"1.exe").c_str()) != name((a + L"2.exe").c_str()));
}

static void TestDirectories()
{
    const std::wstring local = g_Root + L"\\local", temp = g_Root + L"\\temp", data = g_Root + L"\\data", none = g_Root + L"\\missing";
    for (const std::wstring& d : { local, temp, data }) CreateDirectoryW(d.c_str(), nullptr);
    EpiVkCachePath dir;
    SetEnvironmentVariableW(L"LOCALAPPDATA", local.c_str());
    SetEnvironmentVariableW(L"TEMP", temp.c_str());
    CHECK(EpiVkCacheFindDir(dir, data.c_str()) && dir == local + L"\\Epinephrine\\PipelineCache" && CountFiles(std::wstring(dir) + L"\\*") == 0);
    // Not writable: a missing root, a file in the way, a link, a relative path, no variable
    SetEnvironmentVariableW(L"LOCALAPPDATA", none.c_str());
    CHECK(EpiVkCacheFindDir(dir, data.c_str()) && dir == temp + L"\\Epinephrine\\PipelineCache");
    SetEnvironmentVariableW(L"LOCALAPPDATA", L"relative\\path");
    SetEnvironmentVariableW(L"TEMP", nullptr);
    CHECK(EpiVkCacheFindDir(dir, data.c_str()) && dir == data + L"\\Epinephrine\\PipelineCache");
    CHECK(!EpiVkCacheFindDir(dir, none.c_str()));
    const std::wstring blocked = g_Root + L"\\blocked", linked = g_Root + L"\\linked";
    CreateDirectoryW(blocked.c_str(), nullptr);
    WriteAll(blocked + L"\\Epinephrine", { 1 });
    CHECK(!EpiVkCacheUseRoot(blocked.c_str(), dir));
    CreateDirectoryW(linked.c_str(), nullptr);
    const std::wstring cmd = L"cmd /c mklink /J \"" + linked + L"\\Epinephrine\" \"" + data + L"\" >nul";
    CHECK(_wsystem(cmd.c_str()) == 0 && !EpiVkCacheUseRoot(linked.c_str(), dir));

    SetEnvironmentVariableW(L"LOCALAPPDATA", local.c_str());
    SetEnvironmentVariableW(L"TEMP", temp.c_str());
    g_File = local + L"\\Epinephrine\\PipelineCache\\app.bin";
}

static const WCHAR c_Exe[] = L"C:\\x\\App.exe";

static void TestSaveAndLoad()
{
    {
        EpiVkCacheStore s;
        Setup(s);
        CHECK(s.Open(c_Exe, true) && s.path == g_File && s.loadedAt == 0 && Logged("miss (no file)") == 1);
        Close(s);
        CHECK(CountFiles(g_File) == 0);                                    // nothing compiled: no file
    }
    {
        EpiVkCacheStore s;
        Setup(s);
        s.Open(c_Exe, true);
        Compile(s, 100, 3);
        Close(s);
        CHECK(CountFiles(g_File + L"*") == 1 && Logged("(at exit)") == 1);
    }
    EpiVkCacheStore s;
    Setup(s);
    CHECK(s.Open(c_Exe, true) && s.loadedAt != 0 && C(s.cache)->items == std::set<uint32_t>({ 100, 101, 102 }) && Logged("hit, ") == 1);
    Compile(s, 100, 3);
    CHECK(s.hits == 3 && s.misses == 0 && s.policy.pending == 0);
    const std::vector<uint8_t> before = ReadAll(g_File);
    Close(s);
    CHECK(ReadAll(g_File) == before && Logged("saved") == 1);              // only hits: not written again
    CHECK(g_Live == 0);
}

static void TestBadFiles()
{
    const std::vector<uint8_t> good = ReadAll(g_File);
    const auto expect = [&](const std::vector<uint8_t>& v, const char* why) {
        WriteAll(g_File, v);
        EpiVkCacheStore s;
        Setup(s);
        const int n = Logged(why);
        CHECK(s.Open(c_Exe, true) && s.loadedAt == 0 && s.cache != VK_NULL_HANDLE && C(s.cache)->items.empty());
        CHECK(Logged(why) == n + 1);
        Close(s);
    };
    std::vector<uint8_t> v;
    expect(v, "miss (truncated)");
    v.assign(good.begin(), good.begin() + 63);
    expect(v, "miss (truncated)");
    v.assign(good.begin(), good.end() - 1);
    expect(v, "miss (size)");
    v = good; v.push_back(0);
    expect(v, "miss (size)");
    v = good; v[sizeof(EpiVkCacheHeader) + 1500] ^= 0x10;
    expect(v, "miss (payload crc)");
    v = good; v[20] ^= 1;
    expect(v, "miss (header crc)");
    v = good; v[0] ^= 1;
    expect(v, "miss (magic)");
    v.assign((size_t)EPI_VK_CACHE_MAX_BYTES + 65u, 0);
    expect(v, "miss (too large)");
    v = good;
    std::fill(v.begin() + 64, v.end(), (uint8_t)0);                        // what a power failure leaves behind
    expect(v, "miss (payload crc)");

    WriteAll(g_File, good);
    {
        EpiVkCacheStore s;                                                 // new driver: rejected, then replaced
        Setup(s);
        s.id.uuid[3] ^= 1;
        CHECK(s.Open(c_Exe, true) && s.loadedAt == 0 && Logged("miss (other driver)") == 1);
        const LONG merges = g_Merges;
        Compile(s, 500, 1);
        Close(s);
        CHECK(g_Merges == merges);
        EpiVkCacheBlob b;
        CHECK(EpiVkCacheRead(g_File.c_str(), s.id, b) == nullptr && b.bytes == 64u + 36u + g_EntryBytes);
        CHECK(strcmp(EpiVkCacheRead(g_File.c_str(), c_Id, b), "other driver") == 0 && b.data == nullptr);
    }
    WriteAll(g_File, good);
    {
        EpiVkCacheStore s;                                                 // the driver refuses the data
        Setup(s);
        g_RefuseData = 1;
        CHECK(s.Open(c_Exe, true) && s.cache != VK_NULL_HANDLE && s.loadedAt == 0);
        g_RefuseData = 0;
        Close(s);
    }
    // A file that somebody else has open for writing
    const HANDLE h = CreateFileW(g_File.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    {
        EpiVkCacheStore s;
        Setup(s);
        CHECK(s.Open(c_Exe, true) && s.loadedAt == 0 && Logged("miss (cannot open)") == 1);
        Compile(s, 1, 1);
        Close(s);
        CHECK(Logged("save failed") == 1 && CountFiles(g_File + L".*.tmp") == 0);
    }
    CloseHandle(h);
    CHECK(ReadAll(g_File) == good);
    CHECK(g_Live == 0);
}

static void TestPolicy()
{
    EpiVkCachePolicy p;
    p.last = 1000;
    CHECK(!p.Due(10000000));
    p.pending = 7;
    CHECK(!p.Due(1000 + 59999) && p.Due(1000 + 60000));
    p.pending = 8;
    CHECK(!p.Due(1000 + 4999) && p.Due(1000 + 5000));
    p.attempts = 1;
    CHECK(!p.Due(1000 + 29999) && p.Due(1000 + 30000));
    p.failures = 3;
    CHECK(!p.Due(100000000));
}

static void TestBackgroundSave()
{
    DeleteFileW(g_File.c_str());
    EpiVkCacheStore s;
    Setup(s);
    s.Open(c_Exe, true);
    const ULONGLONG t = s.policy.last;
    Compile(s, 0, 8);
    s.Tick(t + 4999);
    CHECK(s.job == nullptr);
    g_Gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const ULONGLONG t0 = GetTickCount64();
    s.Tick(t + 5000);
    CHECK(s.job != nullptr && s.policy.pending == 0 && GetTickCount64() - t0 < 1000);   // the device does not wait for the save
    Compile(s, 50, 20);
    s.Tick(t + 100000);
    CHECK(s.policy.attempts == 1 && CountFiles(g_File) == 0);              // one at a time
    SetEvent(g_Gate);
    CHECK(Finish(s) && s.policy.pending == 20 && s.savedBytes == 36u + 28u * g_EntryBytes);
    CHECK(ReadAll(g_File).size() == 64u + 36u + 28u * g_EntryBytes);
    s.Tick(t + 34999);
    CHECK(s.job == nullptr);
    s.Tick(t + 35000);                                                     // all 20 were in the first save already
    CHECK(s.job != nullptr && Finish(s) && s.policy.attempts == 2 && Logged("28036 bytes") == 1);

    // Killed without DestroyDevice (reboot): the file is there and complete.
    {
        EpiVkCacheStore r;
        Setup(r);
        CHECK(r.Open(c_Exe, true) && C(r.cache)->items.size() == 28u);
        Close(r);
    }
    // Two devices of one executable do not lose each other's pipelines.
    EpiVkCacheStore b;
    Setup(b);
    b.Open(c_Exe, true);
    Compile(b, 1000, 2);
    Compile(s, 2000, 2);
    const LONG merges = g_Merges;
    Close(b);
    CHECK(g_Merges == merges);                                             // the file is still the one it has loaded
    s.Tick(t + 35000 + 60000);
    CHECK(Finish(s) && g_Merges == merges + 1 && C(s.cache)->items.count(1001) == 0);   // our own cache is not touched
    CHECK(ReadAll(g_File).size() == 64u + 36u + 32u * g_EntryBytes);
    // Without anything new: neither a merge nor a write. New for us but in the file already: one merge, no write.
    {
        EpiVkCacheStore a;
        Setup(a);
        a.Open(c_Exe, true);
        Compile(s, 3000, 1);
        s.Tick(t + 35000 + 120000);
        CHECK(Finish(s));
        const int saves = Logged("saved");
        const LONG m = g_Merges;
        a.policy.pending = 1;
        a.Tick(a.policy.last + 60000);
        CHECK(Finish(a) && g_Merges == m && Logged("saved") == saves);
        Compile(a, 3000, 1);
        a.Tick(a.policy.last + 60000);
        CHECK(Finish(a) && g_Merges == m + 1 && Logged("saved") == saves);
        a.policy.pending = 1;
        a.Tick(a.policy.last + 60000);
        CHECK(Finish(a) && g_Merges == m + 1 && Logged("saved") == saves);
        Close(a);
    }
    // A second save after a merge must not drop the other device's pipelines, although our cache does not have them.
    // Meanwhile the device compiles: neither side waits for the other or changes the other's cache.
    {
        g_InMerge = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        g_MergeGate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        const size_t before = C(s.cache)->items.size();
        Compile(s, 3100, 1);
        s.Tick(t + 35000 + 180000);
        CHECK(s.job != nullptr && WaitForSingleObject(g_InMerge, 10000) == WAIT_OBJECT_0);
        Compile(s, 3200, 10);
        CHECK(C(s.cache)->items.size() == before + 11u && s.job->finished == 0);
        SetEvent(g_MergeGate);
        CHECK(Finish(s) && C(s.cache)->items.size() == before + 11u && C(s.cache)->items.count(1000) == 0);
        CloseHandle(g_MergeGate); CloseHandle(g_InMerge);
        g_MergeGate = g_InMerge = nullptr;
        EpiVkCacheStore r;
        Setup(r);
        CHECK(r.Open(c_Exe, true) && C(r.cache)->items.count(1000) == 1 && C(r.cache)->items.count(1001) == 1 &&
              C(r.cache)->items.count(3100) == 1 && C(r.cache)->items.count(3200) == 0);
        Close(r);
    }
    // DestroyDevice during a save: waits until the driver is not used any more, then writes what is newer.
    Compile(s, 4000, 8);
    ResetEvent(g_Gate);
    s.Tick(t + 35000 + 240000);
    CHECK(s.job != nullptr);
    Compile(s, 5000, 1);
    const HANDLE opener = CreateThread(nullptr, 0, [](void*) -> DWORD { Sleep(100); SetEvent(g_Gate); return 0; }, nullptr, 0, nullptr);
    Close(s);
    WaitForSingleObject(opener, INFINITE);
    CloseHandle(opener);
    CloseHandle(g_Gate);
    g_Gate = nullptr;
    {
        EpiVkCacheStore r;
        Setup(r);
        CHECK(r.Open(c_Exe, true) && C(r.cache)->items.count(4007) == 1 && C(r.cache)->items.count(5000) == 1 && C(r.cache)->items.count(1001) == 1 &&
              C(r.cache)->items.count(3209) == 1);
        Close(r);
    }
    // After Stop, submits of the teardown must not start another save.
    EpiVkCacheStore e;
    Setup(e);
    e.Open(c_Exe, true);
    e.Stop();
    Compile(e, 6000, 9);
    e.Tick(e.policy.last + 1000000);
    CHECK(e.job == nullptr);
    e.Destroy();
    for (int i = 0; i < 200 && CountFiles(g_File + L".*.tmp"); ++i) Sleep(5);
    CHECK(CountFiles(g_File + L".*.tmp") == 0 && g_Live == 0);
}

static void TestLimits()
{
    DeleteFileW(g_File.c_str());
    g_EntryBytes = 1u << 20;
    EpiVkCacheStore s;
    Setup(s);
    s.Open(c_Exe, true);
    Compile(s, 0, 31);
    s.Tick(s.policy.last + 5000);
    CHECK(Finish(s) && s.onDisk);
    const size_t have = ReadAll(g_File).size();
    CHECK(have == 64u + 36u + 31u * g_EntryBytes);
    Compile(s, 100, 9);                                                    // 40 MB
    s.Tick(s.policy.last + 30000);
    CHECK(Finish(s) && !s.onDisk && Logged("more than 32 MB") == 1);
    Close(s);
    CHECK(ReadAll(g_File).size() == have);                                 // the last good file stays
    g_EntryBytes = 1000;
    DeleteFileW(g_File.c_str());
}

static void TestDeviceLost()
{
    const auto lose = [](ULONGLONG after) {
        { EpiVkCacheStore w; Setup(w); w.Open(c_Exe, true); Compile(w, 0, 2); Close(w); }
        EpiVkCacheStore s;
        Setup(s);
        s.Open(c_Exe, true);
        CHECK(s.loadedAt != 0);
        Compile(s, 10, 8);
        s.DeviceLost(s.loadedAt + after);
        s.Tick(s.policy.last + 1000000);
        CHECK(s.job == nullptr);
        Close(s);
        return CountFiles(g_File);
    };
    CHECK(lose(1000) == 0);
    CHECK(lose(60000) == 1 && ReadAll(g_File).size() == 64u + 36u + 2u * g_EntryBytes);
    CHECK(g_Live == 0);
}

static void TestSweep()
{
    const std::wstring oldTmp = g_File + L".1-1.tmp", newTmp = g_File + L".2-1.tmp";
    WriteAll(oldTmp, { 1 });
    WriteAll(newTmp, { 1 });
    const HANDLE h = CreateFileW(oldTmp.c_str(), FILE_WRITE_ATTRIBUTES, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    FILETIME ft = { 0, 0x01D00000 };
    SetFileTime(h, nullptr, nullptr, &ft);
    CloseHandle(h);
    EpiVkCacheSweep(g_File.c_str());
    CHECK(CountFiles(oldTmp) == 0 && CountFiles(newTmp) == 1);
    DeleteFileW(newTmp.c_str());
}

static void TestKillSwitch()
{
    static const WCHAR c_Key[] = L"SOFTWARE\\EpinephrineCacheTest";
    RegDeleteKeyW(HKEY_CURRENT_USER, c_Key);
    CHECK(EpiVkCacheEnabled(HKEY_CURRENT_USER, c_Key));                    // no key
    const auto set = [](DWORD type, const void* data, DWORD bytes) { RegSetKeyValueW(HKEY_CURRENT_USER, c_Key, L"EpiPipelineCache", type, data, bytes); };
    const DWORD off = 0, on = 1;
    set(REG_DWORD, &off, 4);
    CHECK(!EpiVkCacheEnabled(HKEY_CURRENT_USER, c_Key));
    set(REG_DWORD, &on, 4);
    CHECK(EpiVkCacheEnabled(HKEY_CURRENT_USER, c_Key));
    set(REG_SZ, L"0", 4);
    CHECK(EpiVkCacheEnabled(HKEY_CURRENT_USER, c_Key));                    // wrong type
    RegDeleteKeyW(HKEY_CURRENT_USER, c_Key);

    { EpiVkCacheStore w; Setup(w); w.Open(c_Exe, true); Compile(w, 0, 2); Close(w); }
    const std::vector<uint8_t> before = ReadAll(g_File);
    CHECK(!before.empty());
    EpiVkCacheStore s;
    Setup(s);
    CHECK(s.Open(c_Exe, false) && s.cache != VK_NULL_HANDLE && C(s.cache)->items.empty() && !s.onDisk && Logged("miss (off)") == 1);
    Compile(s, 100, 50);                                                   // the cache in memory works
    CHECK(s.misses == 50);
    s.Tick(s.policy.last + 1000000);
    CHECK(s.job == nullptr);
    Close(s);
    CHECK(ReadAll(g_File) == before);
    // No writable directory: the same, and an ICD without vkGetPipelineCacheData too
    SetEnvironmentVariableW(L"LOCALAPPDATA", nullptr);
    SetEnvironmentVariableW(L"TEMP", nullptr);
    EpiVkCacheStore n;
    Setup(n);
    CHECK(n.Open(c_Exe, true, L"C:\\does\\not\\exist") && n.cache != VK_NULL_HANDLE && !n.onDisk && Logged("no writable directory") == 1);
    Close(n);
    EpiVkCacheStore o;
    Setup(o);
    o.vk.GetData = nullptr;
    CHECK(o.Open(c_Exe, true) && !o.onDisk);
    Close(o);
    CHECK(g_Live == 0);
}

int main()
{
    WCHAR temp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp);
    g_Root = std::wstring(temp) + L"epi-cache-test-" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(g_Root.c_str(), nullptr);
    TestFormat();
    TestNames();
    TestDirectories();
    TestSaveAndLoad();
    TestBadFiles();
    TestPolicy();
    TestBackgroundSave();
    TestLimits();
    TestDeviceLost();
    TestSweep();
    TestKillSwitch();
    RemoveTree(g_Root);
    if (g_Fails) for (const std::string& s : g_Log) printf("  %s\n", s.c_str());
    printf("pipeline_cache_test: %d checks, %d failures\n", g_Checks, g_Fails);
    return g_Fails ? 1 : 0;
}
