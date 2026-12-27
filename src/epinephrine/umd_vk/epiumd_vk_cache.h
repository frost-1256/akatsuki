// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD (epiumd_vk.dll) - VkPipelineCache on disk.
// Knows neither D3D nor EpiVkDevice: tools/smmu_test/pipeline_cache_test.cxx runs all of it on the host.
//
// One file per executable. All calls come from the thread that holds the D3D11 device; the only other thread is the one
// that writes the file. DWM and Explorer do not close their devices before a reboot, so the file is also written while
// the process runs.
#pragma once

#include <windows.h>
#include <aclapi.h>
#include <new>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>
#include <vulkan/vulkan_core.h>

// ---- File format ----

static const uint32_t EPI_VK_CACHE_MAGIC = 0x43505645u;            // 'EVPC'
static const uint32_t EPI_VK_CACHE_VERSION = 1u;
static const uint64_t EPI_VK_CACHE_MAX_BYTES = 32ull << 20;        // payload

// Whose binaries the file holds. The UUID of Turnip only covers the file time of its DLL, so the PE header counts too.
struct EpiVkCacheId {
    uint32_t vendorID, deviceID, driverVersion;
    uint8_t uuid[VK_UUID_SIZE];
    uint32_t icdStamp, icdBytes;
};

struct EpiVkCacheHeader {
    uint32_t magic, version;
    EpiVkCacheId id;
    uint32_t payloadCrc;
    uint64_t payloadBytes;
    uint32_t reserved;
    uint32_t headerCrc;        // of everything before
};
static_assert(sizeof(EpiVkCacheId) == 36 && sizeof(EpiVkCacheHeader) == 64, "pipeline cache file format");

static inline uint32_t EpiVkCrc32(const void* data, size_t bytes)
{
    struct Tables {
        uint32_t t[8][256];
        Tables()
        {
            for (uint32_t i = 0; i < 256u; ++i) {
                uint32_t c = i;
                for (int k = 0; k < 8; ++k) c = (c >> 1) ^ ((c & 1u) ? 0xEDB88320u : 0u);
                t[0][i] = c;
            }
            for (uint32_t i = 0; i < 256u; ++i)
                for (int k = 1; k < 8; ++k) t[k][i] = (t[k - 1][i] >> 8) ^ t[0][t[k - 1][i] & 0xFFu];
        }
    };
    static const Tables s;
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint32_t c = 0xFFFFFFFFu;
    for (; bytes >= 8u; bytes -= 8u, p += 8) {
        uint32_t a = 0, b = 0;
        memcpy(&a, p, 4);
        memcpy(&b, p + 4, 4);
        a ^= c;
        c = s.t[7][a & 0xFFu] ^ s.t[6][(a >> 8) & 0xFFu] ^ s.t[5][(a >> 16) & 0xFFu] ^ s.t[4][a >> 24] ^
            s.t[3][b & 0xFFu] ^ s.t[2][(b >> 8) & 0xFFu] ^ s.t[1][(b >> 16) & 0xFFu] ^ s.t[0][b >> 24];
    }
    for (; bytes; --bytes, ++p) c = (c >> 8) ^ s.t[0][(c ^ *p) & 0xFFu];
    return ~c;
}

static inline EpiVkCacheHeader EpiVkCacheMakeHeader(const EpiVkCacheId& id, const void* payload, uint64_t bytes)
{
    EpiVkCacheHeader h = {};
    h.magic = EPI_VK_CACHE_MAGIC;
    h.version = EPI_VK_CACHE_VERSION;
    h.id = id;
    h.payloadBytes = bytes;
    h.payloadCrc = EpiVkCrc32(payload, (size_t)bytes);
    h.headerCrc = EpiVkCrc32(&h, offsetof(EpiVkCacheHeader, headerCrc));
    return h;
}

// nullptr when a file of this size can start with the header, otherwise what is wrong with it
static inline const char* EpiVkCacheCheckHeader(const EpiVkCacheHeader& h, uint64_t fileBytes, const EpiVkCacheId& id)
{
    if (h.magic != EPI_VK_CACHE_MAGIC) return "magic";
    if (h.version != EPI_VK_CACHE_VERSION) return "version";
    if (h.headerCrc != EpiVkCrc32(&h, offsetof(EpiVkCacheHeader, headerCrc))) return "header crc";
    if (memcmp(&h.id, &id, sizeof(id)) != 0) return "other driver";
    if (h.payloadBytes == 0 || h.payloadBytes > EPI_VK_CACHE_MAX_BYTES || h.payloadBytes != fileBytes - sizeof(h)) return "size";
    return nullptr;
}

// ---- Memory: not from the heap, whose lock the application's threads need ----

struct EpiVkCacheBlob {
    uint8_t* data = nullptr;
    size_t bytes = 0;

    EpiVkCacheBlob() = default;
    EpiVkCacheBlob(const EpiVkCacheBlob&) = delete;
    EpiVkCacheBlob& operator=(const EpiVkCacheBlob&) = delete;
    ~EpiVkCacheBlob() { Free(); }
    void Free()
    {
        if (data) VirtualFree(data, 0, MEM_RELEASE);
        data = nullptr;
        bytes = 0;
    }
    bool Alloc(size_t n)
    {
        Free();
        data = static_cast<uint8_t*>(VirtualAlloc(nullptr, n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        bytes = data ? n : 0;
        return data != nullptr;
    }
    void Swap(EpiVkCacheBlob& other)
    {
        uint8_t* const d = data;
        const size_t n = bytes;
        data = other.data;
        bytes = other.bytes;
        other.data = d;
        other.bytes = n;
    }
};

// ---- Names and directories ----

static const uint32_t EPI_VK_CACHE_PATH = 520u;
typedef WCHAR EpiVkCachePath[EPI_VK_CACHE_PATH];

// out = a + b, false when it does not fit
static inline bool EpiVkCacheJoin(EpiVkCachePath& out, const WCHAR* a, const WCHAR* b)
{
    const size_t n = wcslen(a), m = wcslen(b);
    if (n + m >= EPI_VK_CACHE_PATH) return false;
    memmove(out, a, n * sizeof(WCHAR));
    memcpy(out + n, b, (m + 1u) * sizeof(WCHAR));
    return true;
}

// "C:\Windows\SystemSettings.exe" -> "systemsettings.bin". A name that had to be changed gets a hash of the original.
static inline void EpiVkCacheFileName(const WCHAR* exePath, WCHAR (&out)[64])
{
    const WCHAR* base = exePath;
    for (const WCHAR* p = exePath; *p; ++p) if (*p == L'\\' || *p == L'/') base = p + 1;
    size_t len = wcslen(base);
    if (len > 4u && _wcsicmp(base + len - 4u, L".exe") == 0) len -= 4u;
    uint32_t hash = 2166136261u, n = 0;
    bool changed = len == 0 || len > 40u;
    for (size_t i = 0; i < len; ++i) {
        WCHAR c = base[i];
        if (c >= L'A' && c <= L'Z') c = (WCHAR)(c + 32);
        hash = (hash ^ c) * 16777619u;
        const bool plain = (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') || c == L'-' || c == L'_' || (c == L'.' && i != 0);
        if (!plain) changed = true;
        if (n < 40u) out[n++] = plain ? c : L'_';
    }
    out[n] = 0;
    static const WCHAR* const c_Devices[] = { L"con", L"prn", L"aux", L"nul" };   // also with an extension
    for (const WCHAR* s : c_Devices) if (wcsncmp(out, s, 3) == 0 && (out[3] == 0 || out[3] == L'.')) changed = true;
    if ((wcsncmp(out, L"com", 3) == 0 || wcsncmp(out, L"lpt", 3) == 0) && out[3] >= L'0' && out[3] <= L'9') changed = true;
    if (changed) {
        // In front, so that "con" stops being a device
        WCHAR body[41];
        memcpy(body, out, (n + 1u) * sizeof(WCHAR));
        swprintf_s(out, L"%08x-%s.bin", hash, body);
    } else {
        wcscpy_s(out + n, 64u - n, L".bin");
    }
}

static inline bool EpiVkCacheIsPlainDir(const WCHAR* path)
{
    const DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT);
}

// <root>\Epinephrine\PipelineCache, created if necessary. False when this process cannot create files there, or when one
// of the two is a link to somewhere else.
static inline bool EpiVkCacheUseRoot(const WCHAR* root, EpiVkCachePath& dir)
{
    if (!((root[0] | 32) >= L'a' && (root[0] | 32) <= L'z' && root[1] == L':' && root[2] == L'\\')) return false;
    EpiVkCachePath parent, probe;
    if (!EpiVkCacheJoin(parent, root, root[wcslen(root) - 1u] == L'\\' ? L"Epinephrine" : L"\\Epinephrine")) return false;
    CreateDirectoryW(parent, nullptr);
    if (!EpiVkCacheIsPlainDir(parent) || !EpiVkCacheJoin(dir, parent, L"\\PipelineCache")) return false;
    CreateDirectoryW(dir, nullptr);
    if (!EpiVkCacheIsPlainDir(dir)) return false;
    WCHAR name[64];
    swprintf_s(name, L"\\probe-%lu-%lu.tmp", GetCurrentProcessId(), GetCurrentThreadId());
    if (!EpiVkCacheJoin(probe, dir, name)) return false;
    const HANDLE h = CreateFileW(probe, GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                                 FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

// In an AppContainer both variables lead into the folder of the package. DWM has no profile of its own and ends up in
// %TEMP% or ProgramData.
static inline bool EpiVkCacheFindDir(EpiVkCachePath& dir, const WCHAR* programData = L"C:\\ProgramData")
{
    static const WCHAR* const c_Vars[] = { L"LOCALAPPDATA", L"TEMP" };
    for (const WCHAR* v : c_Vars) {
        EpiVkCachePath root;
        const DWORD n = GetEnvironmentVariableW(v, root, EPI_VK_CACHE_PATH);
        if (n >= 3u && n < EPI_VK_CACHE_PATH && EpiVkCacheUseRoot(root, dir)) return true;
    }
    return EpiVkCacheUseRoot(programData, dir);
}

// HKLM\SOFTWARE\Epinephrine: EpiPipelineCache = 0 (DWORD) leaves the disk alone. Sandboxed processes can read it.
static inline bool EpiVkCacheEnabled(HKEY root = HKEY_LOCAL_MACHINE, const WCHAR* key = L"SOFTWARE\\Epinephrine")
{
    DWORD v = 1, bytes = sizeof(v);
    if (RegGetValueW(root, key, L"EpiPipelineCache", RRF_RT_REG_DWORD, nullptr, &v, &bytes) != ERROR_SUCCESS) return true;
    return v != 0;
}

// ---- Files ----

// The payload becomes GPU code and pointers of the driver, and a checksum does not say who wrote it. In a directory that
// several accounts can write to, only files of this account, SYSTEM and administrators count. The accounts of DWM
// (S-1-5-90-0-n) change with the session.
static inline bool EpiVkCacheTrustedOwner(HANDLE file)
{
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetSecurityInfo(file, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION, &owner, nullptr, nullptr, nullptr, &sd) != ERROR_SUCCESS) return false;
    bool ok = owner && (IsWellKnownSid(owner, WinLocalSystemSid) || IsWellKnownSid(owner, WinBuiltinAdministratorsSid));
    HANDLE token = nullptr;
    if (owner && !ok && OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        alignas(TOKEN_USER) BYTE buf[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
        DWORD n = 0;
        if (GetTokenInformation(token, TokenUser, buf, sizeof(buf), &n)) {
            const PSID self = reinterpret_cast<TOKEN_USER*>(buf)->User.Sid;
            const auto isDwm = [](PSID s) {
                static const SID_IDENTIFIER_AUTHORITY c_Nt = SECURITY_NT_AUTHORITY;
                return memcmp(GetSidIdentifierAuthority(s), &c_Nt, sizeof(c_Nt)) == 0 && *GetSidSubAuthorityCount(s) >= 1 &&
                       *GetSidSubAuthority(s, 0) == SECURITY_WINDOW_MANAGER_BASE_RID;
            };
            ok = EqualSid(owner, self) || (isDwm(owner) && isDwm(self));
        }
        CloseHandle(token);
    }
    if (sd) LocalFree(sd);
    return ok;
}

// Reads and checks a file. nullptr: `out` holds header and payload; otherwise the reason why there is none.
// With `knownCrc`, a file whose payload has that checksum is not read: "known".
static inline const char* EpiVkCacheRead(const WCHAR* path, const EpiVkCacheId& id, EpiVkCacheBlob& out, const uint32_t* knownCrc = nullptr)
{
    out.Free();
    const HANDLE h = CreateFileW(path, GENERIC_READ | READ_CONTROL, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND ? "no file" : "cannot open";
    const char* why = nullptr;
    LARGE_INTEGER size = {};
    EpiVkCacheHeader head = {};
    DWORD n = 0;
    if (!GetFileSizeEx(h, &size) || size.QuadPart < (LONGLONG)sizeof(head)) why = "truncated";
    else if ((uint64_t)size.QuadPart > EPI_VK_CACHE_MAX_BYTES + sizeof(head)) why = "too large";
    else if (!EpiVkCacheTrustedOwner(h)) why = "owner";
    else if (!ReadFile(h, &head, sizeof(head), &n, nullptr) || n != sizeof(head)) why = "read error";
    else why = EpiVkCacheCheckHeader(head, (uint64_t)size.QuadPart, id);
    if (!why && knownCrc && head.payloadCrc == *knownCrc) why = "known";
    if (!why && !out.Alloc((size_t)size.QuadPart)) why = "no memory";
    if (!why) {
        memcpy(out.data, &head, sizeof(head));
        const DWORD want = (DWORD)head.payloadBytes;
        if (!ReadFile(h, out.data + sizeof(head), want, &n, nullptr) || n != want) why = "read error";
        else if (EpiVkCrc32(out.data + sizeof(head), want) != head.payloadCrc) why = "payload crc";
        if (why) out.Free();
    }
    CloseHandle(h);
    return why;
}

// Removes what processes that were killed while writing have left behind.
static inline void EpiVkCacheSweep(const WCHAR* path)
{
    EpiVkCachePath pattern;
    if (!EpiVkCacheJoin(pattern, path, L".*.tmp")) return;
    WIN32_FIND_DATAW f;
    const HANDLE h = FindFirstFileW(pattern, &f);
    if (h == INVALID_HANDLE_VALUE) return;
    const size_t dirLen = (size_t)(wcsrchr(path, L'\\') + 1 - path);
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    const uint64_t now = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    do {
        const uint64_t at = ((uint64_t)f.ftLastWriteTime.dwHighDateTime << 32) | f.ftLastWriteTime.dwLowDateTime;
        EpiVkCachePath old;
        if (at + 600ull * 10000000ull > now || dirLen + wcslen(f.cFileName) >= EPI_VK_CACHE_PATH) continue;
        memcpy(old, path, dirLen * sizeof(WCHAR));
        wcscpy_s(old + dirLen, EPI_VK_CACHE_PATH - dirLen, f.cFileName);
        DeleteFileW(old);
    } while (FindNextFileW(h, &f));
    FindClose(h);
}

// Replaces the file in one step. `cancel` (optional) is polled between blocks. Without `toDisk`, a power failure can
// leave a file with a wrong checksum, which counts as none.
static inline DWORD EpiVkCacheWrite(const WCHAR* path, const EpiVkCacheHeader& head, const uint8_t* payload, bool toDisk, const volatile LONG* cancel)
{
    static volatile LONG s_Serial = 0;
    WCHAR suffix[48];
    swprintf_s(suffix, L".%lu-%ld.tmp", GetCurrentProcessId(), InterlockedIncrement(&s_Serial));
    EpiVkCachePath tmp;
    if (!EpiVkCacheJoin(tmp, path, suffix)) return ERROR_FILENAME_EXCED_RANGE;
    DeleteFileW(tmp);   // of an earlier process with the same id
    const HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError();
    DWORD err = ERROR_SUCCESS, n = 0;
    if (!WriteFile(h, &head, sizeof(head), &n, nullptr)) err = GetLastError();
    for (uint64_t at = 0; err == ERROR_SUCCESS && at < head.payloadBytes; at += n) {
        const DWORD chunk = (DWORD)(head.payloadBytes - at < (1u << 20) ? head.payloadBytes - at : (1u << 20));
        if (cancel && *cancel) err = ERROR_CANCELLED;
        else if (!WriteFile(h, payload + at, chunk, &n, nullptr)) err = GetLastError();
        else if (n != chunk) err = ERROR_DISK_FULL;
    }
    if (err == ERROR_SUCCESS && toDisk && !FlushFileBuffers(h)) err = GetLastError();
    CloseHandle(h);
    if (err == ERROR_SUCCESS && cancel && *cancel) err = ERROR_CANCELLED;
    if (err == ERROR_SUCCESS && !MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING)) err = GetLastError();
    if (err != ERROR_SUCCESS) DeleteFileW(tmp);
    return err;
}

// ---- When to save ----

// Many new pipelines are worth an early save, a few of them wait until they are likely to be the last ones.
struct EpiVkCachePolicy {
    static const uint32_t c_Many = 8u;
    static const ULONGLONG c_FirstMs = 5000u, c_ManyMs = 30000u, c_FewMs = 60000u;
    static const uint32_t c_MaxFailures = 3u;

    ULONGLONG last = 0;        // creation of the device, or last attempt
    uint32_t pending = 0;      // pipelines compiled since then
    uint32_t attempts = 0, failures = 0;

    bool Due(ULONGLONG now) const
    {
        if (pending == 0 || failures >= c_MaxFailures) return false;
        const ULONGLONG age = now - last;
        if (pending >= c_Many) return age >= (attempts == 0 ? c_FirstMs : c_ManyMs);
        return age >= c_FewMs;
    }
};

// ---- The cache of one device ----

struct EpiVkCacheFuncs {
    PFN_vkCreatePipelineCache Create = nullptr;
    PFN_vkDestroyPipelineCache Destroy = nullptr;
    PFN_vkGetPipelineCacheData GetData = nullptr;
    PFN_vkMergePipelineCaches Merge = nullptr;
};

typedef void (*EpiVkCacheLogFn)(const char* fmt, ...);

// One save. The device and the thread both hold a reference, so neither has to wait for the other to go away.
struct EpiVkCacheJob {
    volatile LONG refs = 1;
    volatile LONG state = 0;       // 0 not started, 1 running, 2 cancelled before it started
    volatile LONG cancel = 0;      // newer data is going to be written
    volatile LONG finished = 0;    // the results are valid
    HANDLE vkDone = nullptr;       // set when the job does not use the Vulkan device any more
    HMODULE self = nullptr;
    // Input
    EpiVkCacheFuncs vk;
    VkDevice dev = VK_NULL_HANDLE;
    VkPipelineCache cache = VK_NULL_HANDLE;
    EpiVkCacheId id = {};
    EpiVkCachePath path = {};
    uint64_t savedBytes = 0;
    uint32_t savedCrc = 0;
    bool savedKnown = false;
    uint32_t pipelines = 0;
    EpiVkCacheLogFn log = nullptr;
    // Results
    DWORD error = ERROR_SUCCESS;
    bool full = false;
    uint64_t newBytes = 0;         // the three saved* values of the store after this save; 0: unchanged
    uint32_t newCrc = 0;
    bool newKnown = false;
    uint64_t payloadBytes = 0;     // written to the file

    void Release()
    {
        if (InterlockedDecrement(&refs) != 0) return;
        if (vkDone) CloseHandle(vkDone);
        this->~EpiVkCacheJob();
        VirtualFree(this, 0, MEM_RELEASE);
    }

    enum class Data { Ok, NothingNew, Full, Failed };

    // Serializes a cache. NothingNew: it is not larger than `atLeast`.
    Data Serialize(VkPipelineCache c, uint64_t atLeast, EpiVkCacheBlob& blob, uint64_t& bytes)
    {
        for (int attempt = 0; attempt < 3; ++attempt) {
            size_t n = 0;
            if (vk.GetData(dev, c, &n, nullptr) != VK_SUCCESS) { error = ERROR_GEN_FAILURE; return Data::Failed; }
            if (n <= atLeast) return Data::NothingNew;
            if (n > EPI_VK_CACHE_MAX_BYTES) return Data::Full;
            // Room for what is compiled in the meantime
            if (!blob.Alloc(n + (256u << 10))) { error = ERROR_NOT_ENOUGH_MEMORY; return Data::Failed; }
            n = blob.bytes;
            const VkResult vr = vk.GetData(dev, c, &n, blob.data);
            if (vr == VK_SUCCESS && n != 0 && n <= blob.bytes) {
                if (n > EPI_VK_CACHE_MAX_BYTES) return Data::Full;
                bytes = n;
                return Data::Ok;
            }
            if (vr != VK_INCOMPLETE) break;
        }
        error = ERROR_GEN_FAILURE;
        return Data::Failed;
    }

    VkPipelineCache Private(const void* data, size_t bytes)
    {
        VkPipelineCacheCreateInfo ci = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
        ci.initialDataSize = bytes;
        ci.pInitialData = data;
        VkPipelineCache c = VK_NULL_HANDLE;
        return vk.Create(dev, &ci, nullptr, &c) == VK_SUCCESS ? c : VK_NULL_HANDLE;
    }

    // The payload to write, or false when there is nothing (more) to save.
    // The cache of the device is only read. It must not be the destination of vkMergePipelineCaches, which requires external
    // synchronization of that cache, while the device compiles into it on another thread.
    bool Collect(EpiVkCacheBlob& blob)
    {
        uint64_t liveBytes = 0;
        Data r = Serialize(cache, savedBytes, blob, liveBytes);
        if (r != Data::Ok) { full = r == Data::Full; return false; }
        payloadBytes = newBytes = liveBytes;
        newKnown = true;

        // Another device or process with the same name may have written the file since: keep what it has compiled. Our cache
        // does not get those pipelines, so such a file is read again for the next save.
        EpiVkCacheBlob other;
        if (!vk.Merge || EpiVkCacheRead(path, id, other, savedKnown ? &savedCrc : nullptr) != nullptr) return true;
        const uint64_t otherBytes = other.bytes - sizeof(EpiVkCacheHeader);
        // The file, a copy of ours, and the destination
        VkPipelineCache tmp[3] = { Private(other.data + sizeof(EpiVkCacheHeader), (size_t)otherBytes), VK_NULL_HANDLE, VK_NULL_HANDLE };
        if (tmp[0] != VK_NULL_HANDLE) tmp[1] = Private(blob.data, (size_t)liveBytes);
        if (tmp[1] != VK_NULL_HANDLE) tmp[2] = Private(nullptr, 0);
        r = Data::Ok;                              // a file that the driver refuses is replaced by our own data
        if (tmp[2] != VK_NULL_HANDLE) {
            uint64_t bytes = 0;
            EpiVkCacheBlob both;
            if (vk.Merge(dev, tmp[2], 2, tmp) != VK_SUCCESS) { error = ERROR_GEN_FAILURE; r = Data::Failed; }
            else r = Serialize(tmp[2], otherBytes, both, bytes);
            if (r == Data::Ok) {
                blob.Swap(both);
                payloadBytes = bytes;
            }
            newKnown = false;
        } else if (tmp[0] != VK_NULL_HANDLE) { error = ERROR_GEN_FAILURE; r = Data::Failed; }
        for (VkPipelineCache c : tmp) {
            if (c != VK_NULL_HANDLE) vk.Destroy(dev, c, nullptr);
        }
        full = r == Data::Full;
        return r == Data::Ok;                      // NothingNew: the file has all of ours already
    }

    void Run(bool background)
    {
        const ULONGLONG t0 = GetTickCount64();
        EpiVkCacheBlob blob;
        const bool have = Collect(blob);
        if (vkDone) SetEvent(vkDone);
        // Only now: at a low priority the cache lock of the driver would be held for too long.
        if (background) SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
        if (have) {
            const EpiVkCacheHeader head = EpiVkCacheMakeHeader(id, blob.data, payloadBytes);
            newCrc = head.payloadCrc;
            error = EpiVkCacheWrite(path, head, blob.data, background, &cancel);
        }
        if (background) SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
        if (full) log("PipelineCache: more than %u MB, not saved any more", (unsigned)(EPI_VK_CACHE_MAX_BYTES >> 20));
        else if (error == ERROR_CANCELLED) {}
        else if (error != ERROR_SUCCESS) log("PipelineCache: save failed err=%lu", error);
        else if (have) log("PipelineCache: saved %llu bytes, %u new pipelines, %llu ms%s", (unsigned long long)payloadBytes, pipelines,
                           (unsigned long long)(GetTickCount64() - t0), background ? "" : " (at exit)");
        InterlockedExchange(&finished, 1);
    }

    static DWORD WINAPI Thread(void* p)
    {
        EpiVkCacheJob* j = static_cast<EpiVkCacheJob*>(p);
        const HMODULE self = j->self;
        if (InterlockedCompareExchange(&j->state, 1, 0) == 0) j->Run(true);
        j->Release();
        FreeLibraryAndExitThread(self, 0);
    }
};

struct EpiVkCacheStore {
    EpiVkCacheFuncs vk;
    VkDevice dev = VK_NULL_HANDLE;
    VkPipelineCache cache = VK_NULL_HANDLE;
    EpiVkCacheId id = {};
    EpiVkCacheLogFn log = nullptr;

    bool onDisk = false;           // there is a directory, and the registry does not forbid it
    EpiVkCachePath path = {};
    EpiVkCachePolicy policy;
    uint64_t savedBytes = 0;       // size of the cache when it was loaded or saved
    uint32_t savedCrc = 0;         // of the file at that time
    bool savedKnown = false;       // the cache holds everything that is in the file with that checksum
    ULONGLONG loadedAt = 0;        // 0: nothing came from the disk
    uint32_t hits = 0, misses = 0;
    EpiVkCacheJob* job = nullptr;

    // Creates the VkPipelineCache, with the contents of the file if there is a good one. False: no cache at all.
    bool Open(const WCHAR* exePath, bool enabled, const WCHAR* programData = L"C:\\ProgramData")
    {
        policy.last = GetTickCount64();
        char shown[300] = "";      // UTF-8: the user name may not fit the code page
        VkPipelineCacheCreateInfo ci = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
        EpiVkCacheBlob blob;
        const char* why = "off";
        if (enabled && vk.GetData) {
            WCHAR name[64];
            EpiVkCacheFileName(exePath, name);
            EpiVkCachePath dir;
            onDisk = EpiVkCacheFindDir(dir, programData) && EpiVkCacheJoin(path, dir, L"\\") && EpiVkCacheJoin(path, path, name);
            why = onDisk ? EpiVkCacheRead(path, id, blob) : "no writable directory";
            if (onDisk) {
                EpiVkCacheSweep(path);
                if (WideCharToMultiByte(CP_UTF8, 0, path, -1, shown, (int)sizeof(shown), nullptr, nullptr) == 0) shown[0] = 0;
            }
        }
        if (!why) {
            ci.initialDataSize = blob.bytes - sizeof(EpiVkCacheHeader);
            ci.pInitialData = blob.data + sizeof(EpiVkCacheHeader);
            if (vk.Create(dev, &ci, nullptr, &cache) == VK_SUCCESS) {
                size_t n = 0;
                savedBytes = vk.GetData(dev, cache, &n, nullptr) == VK_SUCCESS ? n : ci.initialDataSize;
                savedCrc = reinterpret_cast<const EpiVkCacheHeader*>(blob.data)->payloadCrc;
                savedKnown = true;
                loadedAt = GetTickCount64();
                log("PipelineCache: hit, %llu bytes in %llu ms, %s", (unsigned long long)ci.initialDataSize,
                    (unsigned long long)(loadedAt - policy.last), shown);
                return true;
            }
            cache = VK_NULL_HANDLE;
            why = "refused by the driver";
        }
        ci.initialDataSize = 0;
        ci.pInitialData = nullptr;
        if (vk.Create(dev, &ci, nullptr, &cache) != VK_SUCCESS) { cache = VK_NULL_HANDLE; onDisk = false; return false; }
        // A cache without pipelines is not worth a file.
        size_t n = 0;
        if (onDisk && vk.GetData(dev, cache, &n, nullptr) == VK_SUCCESS) savedBytes = n;
        log("PipelineCache: miss (%s) %s", why, shown);
        return true;
    }

    void Compiled(bool hit)
    {
        if (hit) { ++hits; return; }
        ++misses;
        ++policy.pending;
    }

    EpiVkCacheJob* NewJob()
    {
        void* mem = VirtualAlloc(nullptr, sizeof(EpiVkCacheJob), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!mem) return nullptr;
        EpiVkCacheJob* j = new (mem) EpiVkCacheJob();
        j->vk = vk;
        j->dev = dev;
        j->cache = cache;
        j->id = id;
        memcpy(j->path, path, sizeof(path));
        j->savedBytes = savedBytes;
        j->savedCrc = savedCrc;
        j->savedKnown = savedKnown;
        j->pipelines = policy.pending;
        j->log = log;
        return j;
    }

    // Takes over the results of a finished job.
    void Harvest()
    {
        if (!job || InterlockedCompareExchange(&job->finished, 0, 0) == 0) return;
        if (job->full) onDisk = false;
        else if (job->error != ERROR_SUCCESS) { ++policy.failures; policy.pending += job->pipelines; }
        else {
            policy.failures = 0;
            if (job->newBytes) { savedBytes = job->newBytes; savedCrc = job->newCrc; savedKnown = job->newKnown; }
        }
        job->Release();
        job = nullptr;
    }

    // Called after submits. Starts a save on a thread of its own when it is time for one.
    void Tick(ULONGLONG now)
    {
        if (job) Harvest();
        if (!onDisk || job || !policy.Due(now)) return;
        policy.last = now;
        ++policy.attempts;
        EpiVkCacheJob* j = NewJob();
        if (!j) { ++policy.failures; return; }
        j->vkDone = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        // The thread keeps this DLL loaded until its last instruction.
        if (j->vkDone && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&EpiVkCacheJob::Thread), &j->self)) {
            InterlockedIncrement(&j->refs);
            const HANDLE t = CreateThread(nullptr, 0, &EpiVkCacheJob::Thread, j, 0, nullptr);
            if (t) {
                CloseHandle(t);
                job = j;
                policy.pending = 0;
                return;
            }
            InterlockedDecrement(&j->refs);
            FreeLibrary(j->self);
        }
        j->Release();
        ++policy.failures;
    }

    // The device was lost. Whatever is in the file could be the reason if it was loaded only just now.
    void DeviceLost(ULONGLONG now)
    {
        if (onDisk && loadedAt != 0 && now - loadedAt < 60000u) {
            DeleteFileW(path);
            log("PipelineCache: deleted, the device was lost soon after loading it");
        }
        onDisk = false;
        if (job) InterlockedExchange(&job->cancel, 1);
    }

    // Saves what is new. Afterwards nothing here uses the Vulkan device until Destroy.
    void Stop()
    {
        const bool save = onDisk;
        onDisk = false;
        typedef BOOLEAN (NTAPI* ShutdownFn)();
        const ShutdownFn exiting = reinterpret_cast<ShutdownFn>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlDllShutdownInProgress")));
        if (exiting && exiting()) { job = nullptr; cache = VK_NULL_HANDLE; return; }   // the other threads are gone, with any lock they held
        if (job) {
            // A thread that has not started yet may be unable to before this function returns (loader lock).
            if (InterlockedCompareExchange(&job->state, 2, 0) == 0) {
                policy.pending += job->pipelines;
                job->Release();
                job = nullptr;
            } else {
                WaitForSingleObject(job->vkDone, INFINITE);
                Harvest();
            }
        }
        if (save && policy.pending != 0 && policy.failures < EpiVkCachePolicy::c_MaxFailures) {
            if (job) InterlockedExchange(&job->cancel, 1);
            if (EpiVkCacheJob* j = NewJob()) {
                j->Run(false);
                j->Release();
            }
        }
        if (job) job->Release();   // writes its file without us
        job = nullptr;
    }

    // Not while the GPU may still run the shaders of the cache
    void Destroy()
    {
        if (cache != VK_NULL_HANDLE) vk.Destroy(dev, cache, nullptr);
        cache = VK_NULL_HANDLE;
    }
};
