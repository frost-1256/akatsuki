// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D12 UMD (epiumd12_vk.dll) - Persistent on-disk VkPipelineCache.
// AppContainer/LPAC-safe: probes %LOCALAPPDATA%, %TEMP%, then C:\ProgramData, rejects reparse points,
// verifies file owner SID, keys on Vulkan pipelineCacheUUID + vendor/device/driverVersion + ICD PE stamp
// + sanitized exe name, and writes atomically via temp file + MoveFileExW(MOVEFILE_REPLACE_EXISTING).
//
// Pure header/file-format helpers compile without Vulkan headers so umd12_host_test.cpp can test them on x64.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <aclapi.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

// ---- File format ----

static constexpr uint32_t EPI_VK12_CACHE_MAGIC     = 0x32435045u; // 'EPC2' (distinct from D3D11 'EVPC')
static constexpr uint32_t EPI_VK12_CACHE_VERSION   = 1u;
static constexpr uint32_t EPI_VK12_CACHE_UUID_SIZE = 16u;
static constexpr uint64_t EPI_VK12_CACHE_MAX_BYTES = 32ULL << 20; // 32 MiB payload cap

#ifdef VK_UUID_SIZE
static_assert(EPI_VK12_CACHE_UUID_SIZE == VK_UUID_SIZE, "UUID size must match VK_UUID_SIZE");
#endif

struct EpiVk12CacheId {
    uint32_t vendorID;
    uint32_t deviceID;
    uint32_t driverVersion;
    uint8_t  uuid[EPI_VK12_CACHE_UUID_SIZE];
    uint32_t icdStamp;
    uint32_t icdBytes;
};

struct EpiVk12CacheHeader {
    uint32_t       magic;
    uint32_t       version;
    EpiVk12CacheId id;
    uint32_t       payloadCrc;
    uint64_t       payloadBytes;
    uint32_t       reserved;
    uint32_t       headerCrc; // IEEE CRC32 of bytes [0 .. offsetof(headerCrc))
};
static_assert(sizeof(EpiVk12CacheId) == 36u, "EpiVk12CacheId size");
static_assert(sizeof(EpiVk12CacheHeader) == 64u, "EpiVk12CacheHeader size");

static inline uint32_t EpiVk12Crc32(const void* data, size_t bytes)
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
            for (uint32_t i = 0; i < 256u; ++i) {
                for (int k = 1; k < 8; ++k) t[k][i] = (t[k - 1][i] >> 8) ^ t[0][t[k - 1][i] & 0xFFu];
            }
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

static inline EpiVk12CacheHeader EpiVk12CacheMakeHeader(const EpiVk12CacheId& id, const void* payload, uint64_t bytes)
{
    EpiVk12CacheHeader h = {};
    h.magic = EPI_VK12_CACHE_MAGIC;
    h.version = EPI_VK12_CACHE_VERSION;
    h.id = id;
    h.payloadBytes = bytes;
    h.payloadCrc = (payload && bytes) ? EpiVk12Crc32(payload, (size_t)bytes) : 0u;
    h.headerCrc = EpiVk12Crc32(&h, offsetof(EpiVk12CacheHeader, headerCrc));
    return h;
}

// Returns nullptr if the header is valid for a file of `fileBytes` on driver `id`, otherwise a short reason string.
static inline const char* EpiVk12CacheCheckHeader(const EpiVk12CacheHeader& h, uint64_t fileBytes, const EpiVk12CacheId& id)
{
    if (h.magic != EPI_VK12_CACHE_MAGIC) return "magic";
    if (h.version != EPI_VK12_CACHE_VERSION) return "version";
    if (h.headerCrc != EpiVk12Crc32(&h, offsetof(EpiVk12CacheHeader, headerCrc))) return "header crc";
    if (memcmp(&h.id, &id, sizeof(id)) != 0) return "other driver";
    if (fileBytes < sizeof(h) || h.payloadBytes == 0 || h.payloadBytes > EPI_VK12_CACHE_MAX_BYTES ||
        h.payloadBytes != fileBytes - sizeof(h)) {
        return "size";
    }
    return nullptr;
}

// ---- VirtualAlloc-backed buffer (avoids contending on the process heap lock) ----

struct EpiVk12CacheBlob {
    uint8_t* data = nullptr;
    size_t   bytes = 0;

    EpiVk12CacheBlob() = default;
    EpiVk12CacheBlob(const EpiVk12CacheBlob&) = delete;
    EpiVk12CacheBlob& operator=(const EpiVk12CacheBlob&) = delete;
    ~EpiVk12CacheBlob() { Free(); }

    void Free()
    {
        if (data) VirtualFree(data, 0, MEM_RELEASE);
        data = nullptr;
        bytes = 0;
    }

    bool Alloc(size_t n)
    {
        Free();
        if (n == 0) return false;
        data = static_cast<uint8_t*>(VirtualAlloc(nullptr, n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        bytes = data ? n : 0;
        return data != nullptr;
    }

    void Swap(EpiVk12CacheBlob& other)
    {
        uint8_t* const d = data;
        const size_t n = bytes;
        data = other.data;
        bytes = other.bytes;
        other.data = d;
        other.bytes = n;
    }
};

// ---- Paths, directory probing, and filename sanitization ----

static constexpr uint32_t EPI_VK12_CACHE_PATH = 520u;
typedef WCHAR EpiVk12CachePath[EPI_VK12_CACHE_PATH];

static inline bool EpiVk12CacheJoin(EpiVk12CachePath& out, const WCHAR* a, const WCHAR* b)
{
    const size_t n = wcslen(a), m = wcslen(b);
    if (n + m >= EPI_VK12_CACHE_PATH) return false;
    memmove(out, a, n * sizeof(WCHAR));
    memcpy(out + n, b, (m + 1u) * sizeof(WCHAR));
    return true;
}

// "C:\tools\EpiD3D12Demo.exe" -> "epid3d12demo.bin". Reserved device names or sanitized names get an FNV-1a prefix.
static inline void EpiVk12CacheFileName(const WCHAR* exePath, WCHAR (&out)[64])
{
    const WCHAR* base = exePath ? exePath : L"";
    for (const WCHAR* p = base; *p; ++p) {
        if (*p == L'\\' || *p == L'/') base = p + 1;
    }
    size_t len = wcslen(base);
    if (len > 4u && _wcsicmp(base + len - 4u, L".exe") == 0) len -= 4u;

    uint32_t hash = 2166136261u;
    uint32_t n = 0;
    bool changed = (len == 0 || len > 40u);
    for (size_t i = 0; i < len; ++i) {
        WCHAR c = base[i];
        if (c >= L'A' && c <= L'Z') c = (WCHAR)(c + 32);
        hash = (hash ^ (uint32_t)c) * 16777619u;
        const bool plain = (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') ||
                           c == L'-' || c == L'_' || (c == L'.' && i != 0);
        if (!plain) changed = true;
        if (n < 40u) out[n++] = plain ? c : L'_';
    }
    out[n] = 0;

    static const WCHAR* const c_Devices[] = { L"con", L"prn", L"aux", L"nul" };
    for (const WCHAR* s : c_Devices) {
        if (wcsncmp(out, s, 3) == 0 && (out[3] == 0 || out[3] == L'.')) changed = true;
    }
    if ((wcsncmp(out, L"com", 3) == 0 || wcsncmp(out, L"lpt", 3) == 0) &&
        out[3] >= L'0' && out[3] <= L'9' && (out[4] == 0 || out[4] == L'.')) {
        changed = true;
    }

    if (changed) {
        WCHAR body[41];
        memcpy(body, out, (n + 1u) * sizeof(WCHAR));
        swprintf_s(out, L"%08x-%s.bin", hash, body);
    } else {
        wcscpy_s(out + n, 64u - n, L".bin");
    }
}

static inline bool EpiVk12CacheIsPlainDir(const WCHAR* path)
{
    const DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT);
}

// Creates & write-probes <root>\Epinephrine\PipelineCache12. Rejects reparse points.
static inline bool EpiVk12CacheUseRoot(const WCHAR* root, EpiVk12CachePath& dir)
{
    if (!root) return false;
    const size_t rlen = wcslen(root);
    if (rlen < 3u || !((root[0] | 32) >= L'a' && (root[0] | 32) <= L'z' && root[1] == L':' && root[2] == L'\\')) {
        return false;
    }
    EpiVk12CachePath parent, probe;
    if (!EpiVk12CacheJoin(parent, root, root[rlen - 1u] == L'\\' ? L"Epinephrine" : L"\\Epinephrine")) return false;
    CreateDirectoryW(parent, nullptr);
    if (!EpiVk12CacheIsPlainDir(parent) || !EpiVk12CacheJoin(dir, parent, L"\\PipelineCache12")) return false;
    CreateDirectoryW(dir, nullptr);
    if (!EpiVk12CacheIsPlainDir(dir)) return false;

    WCHAR name[64];
    swprintf_s(name, L"\\probe-%lu-%lu.tmp", GetCurrentProcessId(), GetCurrentThreadId());
    if (!EpiVk12CacheJoin(probe, dir, name)) return false;
    const HANDLE h = CreateFileW(probe, GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                                 FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

static inline bool EpiVk12CacheFindDir(EpiVk12CachePath& dir, const WCHAR* programData = L"C:\\ProgramData")
{
    static const WCHAR* const c_Vars[] = { L"LOCALAPPDATA", L"TEMP" };
    for (const WCHAR* v : c_Vars) {
        EpiVk12CachePath root;
        const DWORD n = GetEnvironmentVariableW(v, root, EPI_VK12_CACHE_PATH);
        if (n >= 3u && n < EPI_VK12_CACHE_PATH && EpiVk12CacheUseRoot(root, dir)) return true;
    }
    return EpiVk12CacheUseRoot(programData, dir);
}

// HKLM\SOFTWARE\Epinephrine: EpiPipelineCache = 0 disables on-disk caching (AppContainer-readable).
static inline bool EpiVk12CacheEnabled(HKEY root = HKEY_LOCAL_MACHINE, const WCHAR* key = L"SOFTWARE\\Epinephrine")
{
    DWORD v = 1, bytes = sizeof(v);
    if (RegGetValueW(root, key, L"EpiPipelineCache", RRF_RT_REG_DWORD, nullptr, &v, &bytes) != ERROR_SUCCESS) {
        return true;
    }
    return v != 0;
}

// ---- Security & atomic file I/O ----

static inline bool EpiVk12CacheTrustedOwner(HANDLE file)
{
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetSecurityInfo(file, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
                        &owner, nullptr, nullptr, nullptr, &sd) != ERROR_SUCCESS) {
        return false;
    }
    bool ok = owner && (IsWellKnownSid(owner, WinLocalSystemSid) || IsWellKnownSid(owner, WinBuiltinAdministratorsSid));
    HANDLE token = nullptr;
    if (owner && !ok && OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        alignas(TOKEN_USER) BYTE buf[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
        DWORD n = 0;
        if (GetTokenInformation(token, TokenUser, buf, sizeof(buf), &n)) {
            const PSID self = reinterpret_cast<TOKEN_USER*>(buf)->User.Sid;
            const auto isDwm = [](PSID s) {
                static const SID_IDENTIFIER_AUTHORITY c_Nt = SECURITY_NT_AUTHORITY;
                return memcmp(GetSidIdentifierAuthority(s), &c_Nt, sizeof(c_Nt)) == 0 &&
                       *GetSidSubAuthorityCount(s) >= 1 &&
                       *GetSidSubAuthority(s, 0) == SECURITY_WINDOW_MANAGER_BASE_RID;
            };
            ok = EqualSid(owner, self) || (isDwm(owner) && isDwm(self));
        }
        CloseHandle(token);
    }
    if (sd) LocalFree(sd);
    return ok;
}

static inline const char* EpiVk12CacheRead(
    const WCHAR* path, const EpiVk12CacheId& id, EpiVk12CacheBlob& out, const uint32_t* knownCrc = nullptr)
{
    out.Free();
    const HANDLE h = CreateFileW(path, GENERIC_READ | READ_CONTROL, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING,
                                 FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return GetLastError() == ERROR_FILE_NOT_FOUND ? "no file" : "cannot open";
    }
    const char* why = nullptr;
    LARGE_INTEGER size = {};
    EpiVk12CacheHeader head = {};
    DWORD n = 0;
    if (!GetFileSizeEx(h, &size) || size.QuadPart < (LONGLONG)sizeof(head)) why = "truncated";
    else if ((uint64_t)size.QuadPart > EPI_VK12_CACHE_MAX_BYTES + sizeof(head)) why = "too large";
    else if (!EpiVk12CacheTrustedOwner(h)) why = "owner";
    else if (!ReadFile(h, &head, sizeof(head), &n, nullptr) || n != sizeof(head)) why = "read error";
    else why = EpiVk12CacheCheckHeader(head, (uint64_t)size.QuadPart, id);
    if (!why && knownCrc && head.payloadCrc == *knownCrc) why = "known";
    if (!why && !out.Alloc((size_t)size.QuadPart)) why = "no memory";
    if (!why) {
        memcpy(out.data, &head, sizeof(head));
        const DWORD want = (DWORD)head.payloadBytes;
        if (!ReadFile(h, out.data + sizeof(head), want, &n, nullptr) || n != want) why = "read error";
        else if (EpiVk12Crc32(out.data + sizeof(head), want) != head.payloadCrc) why = "payload crc";
        if (why) out.Free();
    }
    CloseHandle(h);
    return why;
}

static inline void EpiVk12CacheSweep(const WCHAR* path)
{
    EpiVk12CachePath pattern;
    if (!EpiVk12CacheJoin(pattern, path, L".*.tmp")) return;
    WIN32_FIND_DATAW f;
    const HANDLE h = FindFirstFileW(pattern, &f);
    if (h == INVALID_HANDLE_VALUE) return;
    const WCHAR* slash = wcsrchr(path, L'\\');
    if (!slash) { FindClose(h); return; }
    const size_t dirLen = (size_t)(slash + 1 - path);
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    const uint64_t now = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    do {
        const uint64_t at = ((uint64_t)f.ftLastWriteTime.dwHighDateTime << 32) | f.ftLastWriteTime.dwLowDateTime;
        EpiVk12CachePath old;
        if (at + 600ULL * 10000000ULL > now || dirLen + wcslen(f.cFileName) >= EPI_VK12_CACHE_PATH) continue;
        memcpy(old, path, dirLen * sizeof(WCHAR));
        wcscpy_s(old + dirLen, EPI_VK12_CACHE_PATH - dirLen, f.cFileName);
        DeleteFileW(old);
    } while (FindNextFileW(h, &f));
    FindClose(h);
}

static inline DWORD EpiVk12CacheWrite(const WCHAR* path, const EpiVk12CacheHeader& head, const uint8_t* payload, bool toDisk)
{
    static volatile LONG s_Serial = 0;
    WCHAR suffix[48];
    swprintf_s(suffix, L".%lu-%ld.tmp", GetCurrentProcessId(), InterlockedIncrement(&s_Serial));
    EpiVk12CachePath tmp;
    if (!EpiVk12CacheJoin(tmp, path, suffix)) return ERROR_FILENAME_EXCED_RANGE;
    DeleteFileW(tmp);
    const HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError();

    DWORD err = ERROR_SUCCESS, n = 0;
    if (!WriteFile(h, &head, sizeof(head), &n, nullptr) || n != sizeof(head)) err = GetLastError();
    for (uint64_t at = 0; err == ERROR_SUCCESS && at < head.payloadBytes; at += n) {
        const DWORD chunk = (DWORD)(head.payloadBytes - at < (1u << 20) ? head.payloadBytes - at : (1u << 20));
        if (!WriteFile(h, payload + at, chunk, &n, nullptr)) err = GetLastError();
        else if (n != chunk) err = ERROR_DISK_FULL;
    }
    if (err == ERROR_SUCCESS && toDisk && !FlushFileBuffers(h)) err = GetLastError();
    CloseHandle(h);
    if (err == ERROR_SUCCESS && !MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING)) err = GetLastError();
    if (err != ERROR_SUCCESS) DeleteFileW(tmp);
    return err;
}

// ---- Device-lifetime VkPipelineCache manager (only when Vulkan headers are included) ----

#ifdef VK_VERSION_1_0

struct EpiVk12CacheFuncs {
    PFN_vkCreatePipelineCache  Create  = nullptr;
    PFN_vkDestroyPipelineCache Destroy = nullptr;
    PFN_vkGetPipelineCacheData GetData = nullptr;
    PFN_vkMergePipelineCaches  Merge   = nullptr;
};

typedef void (*EpiVk12CacheLogFn)(const char* fmt, ...);

struct EpiVk12CacheStore {
    EpiVk12CacheFuncs vk;
    VkDevice          dev = VK_NULL_HANDLE;
    VkPipelineCache   cache = VK_NULL_HANDLE;
    EpiVk12CacheId    id = {};
    EpiVk12CacheLogFn log = nullptr;

    bool             onDisk = false;
    EpiVk12CachePath path = {};
    uint64_t         savedBytes = 0;
    uint32_t         savedCrc = 0;
    bool             savedKnown = false;
    ULONGLONG        loadedAt = 0;
    volatile LONG    compiledNew = 0;

    bool Open(const WCHAR* exePath, bool enabled, const WCHAR* programData = L"C:\\ProgramData")
    {
        if (!dev || !vk.Create || !vk.Destroy) return false;
        const ULONGLONG t0 = GetTickCount64();
        char shown[300] = "";
        VkPipelineCacheCreateInfo ci = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
        EpiVk12CacheBlob blob;
        const char* why = "off";

        if (enabled && vk.GetData) {
            WCHAR name[64];
            EpiVk12CacheFileName(exePath, name);
            EpiVk12CachePath dir;
            onDisk = EpiVk12CacheFindDir(dir, programData) &&
                     EpiVk12CacheJoin(path, dir, L"\\") &&
                     EpiVk12CacheJoin(path, path, name);
            why = onDisk ? EpiVk12CacheRead(path, id, blob) : "no writable directory";
            if (onDisk) {
                EpiVk12CacheSweep(path);
                if (WideCharToMultiByte(CP_UTF8, 0, path, -1, shown, (int)sizeof(shown), nullptr, nullptr) == 0) {
                    shown[0] = 0;
                }
            }
        }

        if (!why && blob.bytes > sizeof(EpiVk12CacheHeader)) {
            ci.initialDataSize = blob.bytes - sizeof(EpiVk12CacheHeader);
            ci.pInitialData = blob.data + sizeof(EpiVk12CacheHeader);
            if (vk.Create(dev, &ci, nullptr, &cache) == VK_SUCCESS) {
                size_t n = 0;
                savedBytes = (vk.GetData(dev, cache, &n, nullptr) == VK_SUCCESS) ? (uint64_t)n : (uint64_t)ci.initialDataSize;
                savedCrc = reinterpret_cast<const EpiVk12CacheHeader*>(blob.data)->payloadCrc;
                savedKnown = true;
                loadedAt = GetTickCount64();
                if (log) {
                    log("PipelineCache12: hit, %llu bytes in %llu ms, %s",
                        (unsigned long long)ci.initialDataSize,
                        (unsigned long long)(loadedAt - t0), shown);
                }
                return true;
            }
            cache = VK_NULL_HANDLE;
            why = "refused by driver";
        }

        ci.initialDataSize = 0;
        ci.pInitialData = nullptr;
        if (vk.Create(dev, &ci, nullptr, &cache) != VK_SUCCESS) {
            cache = VK_NULL_HANDLE;
            onDisk = false;
            return false;
        }
        size_t n = 0;
        if (onDisk && vk.GetData && vk.GetData(dev, cache, &n, nullptr) == VK_SUCCESS) {
            savedBytes = (uint64_t)n;
        }
        if (log) log("PipelineCache12: miss (%s) %s", why, shown);
        return true;
    }

    void NoteCompiled()
    {
        InterlockedIncrement(&compiledNew);
    }

    void OnDeviceLost()
    {
        const ULONGLONG now = GetTickCount64();
        if (onDisk && loadedAt != 0 && now - loadedAt < 60000ULL) {
            DeleteFileW(path);
            if (log) log("PipelineCache12: deleted after early device loss");
        }
        onDisk = false;
        DestroyOnly();
    }

    void DestroyOnly()
    {
        if (cache != VK_NULL_HANDLE && dev && vk.Destroy) {
            vk.Destroy(dev, cache, nullptr);
        }
        cache = VK_NULL_HANDLE;
    }

    void SaveAndDestroy()
    {
        const bool canSave = onDisk && cache != VK_NULL_HANDLE && dev && vk.GetData &&
                             InterlockedCompareExchange(&compiledNew, 0, 0) > 0;
        onDisk = false;

        typedef BOOLEAN (NTAPI* ShutdownFn)();
        const ShutdownFn exiting = reinterpret_cast<ShutdownFn>(
            reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlDllShutdownInProgress")));
        if (exiting && exiting()) {
            cache = VK_NULL_HANDLE;
            return;
        }

        if (canSave) {
            const ULONGLONG t0 = GetTickCount64();
            EpiVk12CacheBlob blob;
            uint64_t liveBytes = 0;
            if (SerializeCache(cache, savedBytes, blob, liveBytes)) {
                uint64_t outBytes = liveBytes;

                // Merge with any newer cache written concurrently by another process with the same exe name.
                EpiVk12CacheBlob other;
                if (vk.Merge && EpiVk12CacheRead(path, id, other, savedKnown ? &savedCrc : nullptr) == nullptr &&
                    other.bytes > sizeof(EpiVk12CacheHeader)) {
                    const uint64_t otherBytes = other.bytes - sizeof(EpiVk12CacheHeader);
                    VkPipelineCache tmp[3] = {
                        CreatePrivateCache(other.data + sizeof(EpiVk12CacheHeader), (size_t)otherBytes),
                        CreatePrivateCache(blob.data, (size_t)liveBytes),
                        CreatePrivateCache(nullptr, 0),
                    };
                    if (tmp[0] && tmp[1] && tmp[2] && vk.Merge(dev, tmp[2], 2, tmp) == VK_SUCCESS) {
                        EpiVk12CacheBlob merged;
                        uint64_t mergedBytes = 0;
                        if (SerializeCache(tmp[2], otherBytes, merged, mergedBytes)) {
                            blob.Swap(merged);
                            outBytes = mergedBytes;
                        }
                    }
                    for (VkPipelineCache c : tmp) {
                        if (c) vk.Destroy(dev, c, nullptr);
                    }
                }

                const EpiVk12CacheHeader head = EpiVk12CacheMakeHeader(id, blob.data, outBytes);
                const DWORD err = EpiVk12CacheWrite(path, head, blob.data, false);
                if (log) {
                    if (err == ERROR_SUCCESS) {
                        log("PipelineCache12: saved %llu bytes (%ld pipelines, %llu ms)",
                            (unsigned long long)outBytes, compiledNew,
                            (unsigned long long)(GetTickCount64() - t0));
                    } else {
                        log("PipelineCache12: save failed err=%lu", err);
                    }
                }
            }
        }

        DestroyOnly();
    }

private:
    VkPipelineCache CreatePrivateCache(const void* data, size_t bytes)
    {
        VkPipelineCacheCreateInfo ci = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
        ci.initialDataSize = bytes;
        ci.pInitialData = data;
        VkPipelineCache c = VK_NULL_HANDLE;
        return (vk.Create(dev, &ci, nullptr, &c) == VK_SUCCESS) ? c : VK_NULL_HANDLE;
    }

    bool SerializeCache(VkPipelineCache c, uint64_t minExclusiveBytes, EpiVk12CacheBlob& blob, uint64_t& outBytes)
    {
        for (int attempt = 0; attempt < 3; ++attempt) {
            size_t n = 0;
            if (vk.GetData(dev, c, &n, nullptr) != VK_SUCCESS) return false;
            if ((uint64_t)n <= minExclusiveBytes || (uint64_t)n > EPI_VK12_CACHE_MAX_BYTES) return false;
            if (!blob.Alloc(n + (64u << 10))) return false;
            size_t got = blob.bytes;
            const VkResult vr = vk.GetData(dev, c, &got, blob.data);
            if (vr == VK_SUCCESS && got > 0 && got <= blob.bytes && (uint64_t)got <= EPI_VK12_CACHE_MAX_BYTES) {
                outBytes = (uint64_t)got;
                return true;
            }
            if (vr != VK_INCOMPLETE) break;
        }
        return false;
    }
};

#endif // VK_VERSION_1_0
