// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: src/render/stingray_icon_loader.cpp
// 模块: 纯 C++20 零外部依赖只读 Stingray / Slim NXA (DSAR+DSAA) 原生图标自动解包引擎
// ============================================================================

#include "render/stingray_icon_loader.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace icefeather::render {
namespace {

// ---- 容器与格式魔数常量 ----
constexpr std::uint32_t kMagicDsar = 0x52415344u;          // "DSAR"
constexpr std::uint32_t kMagicDsaa = 0x41415344u;          // "DSAA"
constexpr std::uint32_t kMagicStingray = 0xF0000011u;      // Stingray archive v11
constexpr std::uint32_t kMagicDds = 0x20534444u;           // "DDS "
constexpr std::uint32_t kMagicDx10 = 0x30315844u;          // "DX10"

// ---- DXGI_FORMAT 子集常量 ----
constexpr std::uint32_t kDxgiR8G8B8A8Unorm = 28u;
constexpr std::uint32_t kDxgiR8G8B8A8UnormSrgb = 29u;
constexpr std::uint32_t kDxgiBc1Unorm = 71u;
constexpr std::uint32_t kDxgiBc1UnormSrgb = 72u;
constexpr std::uint32_t kDxgiBc3Unorm = 77u;
constexpr std::uint32_t kDxgiBc3UnormSrgb = 78u;
constexpr std::uint32_t kDxgiBc4Unorm = 80u;

// ---- 安全越界上限（防损坏或畸形输入触发越界分配/崩溃） ----
constexpr std::uint32_t kMaxDsarBlocks = 2'000'000u;
constexpr std::uint32_t kMaxDsarBlockBytes = 64u * 1024u * 1024u;
constexpr std::uint64_t kMaxDsaaBytes = 256ULL * 1024ULL * 1024ULL;
constexpr std::uint32_t kMaxDsaaParts = 256u;
constexpr std::uint32_t kMaxDsaaEntries = 2'000'000u;
constexpr std::uint32_t kMaxStingrayTypes = 4096u;
constexpr std::uint32_t kMaxStingrayFiles = 500'000u;
constexpr std::uint32_t kMaxMaterialMainBytes = 2u * 1024u * 1024u;
constexpr std::uint32_t kMaxMaterialTextures = 64u;
constexpr std::uint32_t kMaxTextureMainBytes = 64u * 1024u;
constexpr std::uint32_t kMaxTextureDim = 1024u;
constexpr std::size_t kMaxOpenPartHandles = 4u;
constexpr std::size_t kMaxCachedDecompBlocks = 16u;

// Phase 1 优先扫描的 4 大核心 UI 归档
constexpr std::array<const char*, 4> kPriorityUiArchives = {
    "033fd51c0660afa2", // 任务 HUD 纹理（武器/投掷物/针剂等）
    "6a3eecfddce28fe8", // 共享 UI 纹理（全系 25 款背包/战备/手雷通用图标）
    "07f10cad298067ec", // 任务 HUD 材质
    "007e093ca718ca1a", // 共享 UI 材质
};

// ---- 安全基础工具函数 ----

inline bool CheckedAddU64(std::uint64_t a, std::uint64_t b, std::uint64_t& out) noexcept {
    if (a > (std::numeric_limits<std::uint64_t>::max)() - b) {
        return false;
    }
    out = a + b;
    return true;
}

inline bool CheckedMulU64(std::uint64_t a, std::uint64_t b, std::uint64_t& out) noexcept {
    if (a != 0 && b > (std::numeric_limits<std::uint64_t>::max)() / a) {
        return false;
    }
    out = a * b;
    return true;
}

inline std::uint16_t ReadU16LE(const std::uint8_t* p, std::size_t off) noexcept {
    std::uint16_t v = 0;
    std::memcpy(&v, p + off, sizeof(v));
    return v;
}

inline std::uint32_t ReadU32LE(const std::uint8_t* p, std::size_t off) noexcept {
    std::uint32_t v = 0;
    std::memcpy(&v, p + off, sizeof(v));
    return v;
}

inline std::uint64_t ReadU64LE(const std::uint8_t* p, std::size_t off) noexcept {
    std::uint64_t v = 0;
    std::memcpy(&v, p + off, sizeof(v));
    return v;
}

inline bool IsAsciiHex(char c) noexcept {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

inline char ToAsciiLower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

inline bool IsHex16Name(std::string_view s) noexcept {
    if (s.size() != 16u) {
        return false;
    }
    for (char c : s) {
        if (!IsAsciiHex(c)) {
            return false;
        }
    }
    return true;
}

inline bool IsPriorityUiArchive(std::string_view base_lower) noexcept {
    for (const char* name : kPriorityUiArchives) {
        if (base_lower == name) {
            return true;
        }
    }
    return false;
}

// 解析散装主归档文件名：
//   - "<16hex>"         -> out_base = <16hex>, out_patch_num = -1
//   - "<16hex>.patch_N" -> out_base = <16hex>, out_patch_num = N (>= 0)
// 其余扩展名 (.gpu_resources/.stream/.nxa/.dl_bin 等) 返回 false。
bool ParseLooseMainArchiveName(
    std::string_view name_lower,
    std::string& out_base,
    std::int32_t& out_patch_num) {
    if (name_lower.size() == 16u && IsHex16Name(name_lower)) {
        out_base.assign(name_lower.data(), name_lower.size());
        out_patch_num = -1;
        return true;
    }
    constexpr std::string_view kPatchTag = ".patch_";
    if (name_lower.size() > 16u + kPatchTag.size() &&
        IsHex16Name(name_lower.substr(0, 16u)) &&
        name_lower.substr(16u, kPatchTag.size()) == kPatchTag) {
        std::string_view digits = name_lower.substr(16u + kPatchTag.size());
        if (digits.empty() || digits.size() > 9u) {
            return false;
        }
        std::int32_t val = 0;
        for (char c : digits) {
            if (c < '0' || c > '9') {
                return false;
            }
            val = val * 10 + (c - '0');
        }
        out_base.assign(name_lower.data(), 16u);
        out_patch_num = val;
        return true;
    }
    return false;
}

std::wstring JoinPathAscii(const std::wstring& dir, std::string_view ascii_name) {
    std::wstring full;
    full.reserve(dir.size() + 1u + ascii_name.size());
    full.append(dir);
    if (!full.empty() && full.back() != L'\\' && full.back() != L'/') {
        full.push_back(L'\\');
    }
    for (char c : ascii_name) {
        full.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
    }
    return full;
}

bool WideToAsciiLower(const wchar_t* ws, std::string& out) {
    out.clear();
    if (!ws) {
        return false;
    }
    for (const wchar_t* p = ws; *p != L'\0'; ++p) {
        if (*p > 0x7Fu) {
            return false;
        }
        out.push_back(ToAsciiLower(static_cast<char>(*p)));
    }
    return !out.empty();
}

// ---- Win32 RAII 句柄与锁封装（仅依赖 kernel32.dll） ----

class SrwExclusiveGuard {
public:
    explicit SrwExclusiveGuard(SRWLOCK& lock) noexcept : lock_(lock) {
        ::AcquireSRWLockExclusive(&lock_);
    }
    ~SrwExclusiveGuard() noexcept {
        ::ReleaseSRWLockExclusive(&lock_);
    }
    SrwExclusiveGuard(const SrwExclusiveGuard&) = delete;
    SrwExclusiveGuard& operator=(const SrwExclusiveGuard&) = delete;

private:
    SRWLOCK& lock_;
};

class ScopedWinHandle {
public:
    explicit ScopedWinHandle(HANDLE h = INVALID_HANDLE_VALUE) noexcept : h_(h) {}
    ~ScopedWinHandle() noexcept { Reset(); }

    ScopedWinHandle(const ScopedWinHandle&) = delete;
    ScopedWinHandle& operator=(const ScopedWinHandle&) = delete;

    HANDLE Get() const noexcept { return h_; }
    bool Valid() const noexcept { return h_ != INVALID_HANDLE_VALUE && h_ != nullptr; }

    HANDLE Release() noexcept {
        HANDLE out = h_;
        h_ = INVALID_HANDLE_VALUE;
        return out;
    }

    void Reset(HANDLE nh = INVALID_HANDLE_VALUE) noexcept {
        if (Valid()) {
            ::CloseHandle(h_);
        }
        h_ = nh;
    }

private:
    HANDLE h_{INVALID_HANDLE_VALUE};
};

class ScopedFindHandle {
public:
    explicit ScopedFindHandle(HANDLE h = INVALID_HANDLE_VALUE) noexcept : h_(h) {}
    ~ScopedFindHandle() noexcept {
        if (Valid()) {
            ::FindClose(h_);
        }
    }

    ScopedFindHandle(const ScopedFindHandle&) = delete;
    ScopedFindHandle& operator=(const ScopedFindHandle&) = delete;

    HANDLE Get() const noexcept { return h_; }
    bool Valid() const noexcept { return h_ != INVALID_HANDLE_VALUE && h_ != nullptr; }

private:
    HANDLE h_{INVALID_HANDLE_VALUE};
};

HANDLE OpenReadOnlySharedFile(const std::wstring& path) noexcept {
    return ::CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
}

bool GetFileSizeU64(HANDLE h, std::uint64_t& out_size) noexcept {
    LARGE_INTEGER li{};
    if (!::GetFileSizeEx(h, &li) || li.QuadPart < 0) {
        return false;
    }
    out_size = static_cast<std::uint64_t>(li.QuadPart);
    return true;
}

bool ReadExactAtOffset(HANDLE h, std::uint64_t offset, std::uint8_t* dst, std::size_t size) noexcept {
    if (size == 0u) {
        return true;
    }
    if (offset > static_cast<std::uint64_t>((std::numeric_limits<LONGLONG>::max)())) {
        return false;
    }
    LARGE_INTEGER pos{};
    pos.QuadPart = static_cast<LONGLONG>(offset);
    if (!::SetFilePointerEx(h, pos, nullptr, FILE_BEGIN)) {
        return false;
    }
    std::size_t total = 0u;
    while (total < size) {
        const std::size_t rem = size - total;
        const DWORD chunk = static_cast<DWORD>(
            (std::min)(rem, static_cast<std::size_t>(0x40000000u)));
        DWORD got = 0u;
        if (!::ReadFile(h, dst + total, chunk, &got, nullptr) || got == 0u) {
            return false;
        }
        total += got;
    }
    return true;
}

bool DirectoryExistsW(const std::wstring& path) noexcept {
    const DWORD attr = ::GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0u;
}

bool FileExistsW(const std::wstring& path) noexcept {
    const DWORD attr = ::GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0u;
}

// ---- RGB565 解包工具 ----

inline void DecodeRgb565(std::uint16_t c, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) noexcept {
    const std::uint32_t r5 = (c >> 11) & 31u;
    const std::uint32_t g6 = (c >> 5) & 63u;
    const std::uint32_t b5 = c & 31u;
    r = static_cast<std::uint8_t>((r5 << 3) | (r5 >> 2));
    g = static_cast<std::uint8_t>((g6 << 2) | (g6 >> 4));
    b = static_cast<std::uint8_t>((b5 << 3) | (b5 >> 2));
}

// ---- 内部数据结构 ----

struct DsarBlock {
    std::uint64_t uncomp_offset{0};
    std::uint64_t comp_offset{0};
    std::uint32_t uncomp_size{0};
    std::uint32_t comp_size{0};
    std::uint8_t comp_type{0};
};

struct DsarPart {
    HANDLE handle{INVALID_HANDLE_VALUE};
    std::uint64_t file_size{0};
    std::uint64_t uncomp_size{0};
    std::uint64_t lru_tick{0};
    bool header_parsed{false};
    std::vector<DsarBlock> blocks;
};

struct CachedDecompBlock {
    std::uint32_t part_idx{0xFFFFFFFFu};
    std::uint32_t block_idx{0xFFFFFFFFu};
    std::uint64_t lru_tick{0};
    std::vector<std::uint8_t> data;
};

struct DsaaFileEntry {
    std::uint64_t file_size{0};
    std::uint64_t chunk_table_offset{0};
    std::uint32_t chunk_count{0};
};

struct ArchiveSource {
    std::string name_lower;
    bool is_dsaa{false};
};

struct IndexedResource {
    std::uint32_t source_idx{0};
    std::uint64_t rank{0};
    std::uint64_t main_offset{0};
    std::uint64_t stream_offset{0};
    std::uint64_t gpu_offset{0};
    std::uint32_t main_size{0};
    std::uint32_t stream_size{0};
    std::uint32_t gpu_size{0};
};

inline std::uint64_t ComputeArchiveRank(
    bool is_dsaa,
    bool is_priority_ui,
    std::int32_t patch_num) noexcept {
    // 优先级顺序:
    //   layer: 散装 .patch_N (2) > 散装基础归档 (1) > DSAA 基础归档 (0)
    //   tier : 优先 UI 归档 (1) > 其它归档 (0)
    //   patch: 整数 patch_num 越大越优先（patch_10 > patch_2 > patch_0）
    const std::uint64_t layer = is_dsaa ? 0ULL : (patch_num >= 0 ? 2ULL : 1ULL);
    const std::uint64_t ui_tier = is_priority_ui ? 1ULL : 0ULL;
    const std::uint64_t patch_val = static_cast<std::uint64_t>(
        patch_num >= 0 ? (patch_num + 2) : (is_dsaa ? 0 : 1));
    return (layer << 40) | (ui_tier << 32) | (patch_val & 0xFFFFFFFFULL);
}

// 解析任意 DSAR v3.1 头部与块表
bool ParseDsarHeaderAndBlocks(
    HANDLE h,
    std::uint64_t& out_file_size,
    std::uint64_t& out_uncomp_size,
    std::vector<DsarBlock>& out_blocks) {
    out_blocks.clear();
    if (!GetFileSizeU64(h, out_file_size) || out_file_size < 0x20u) {
        return false;
    }

    std::uint8_t hdr[0x20]{};
    if (!ReadExactAtOffset(h, 0u, hdr, sizeof(hdr))) {
        return false;
    }

    const std::uint32_t magic = ReadU32LE(hdr, 0x00);
    const std::uint16_t major = ReadU16LE(hdr, 0x04);
    const std::uint32_t block_count = ReadU32LE(hdr, 0x08);
    const std::uint32_t data_offset = ReadU32LE(hdr, 0x0C);
    const std::uint64_t uncomp_size = ReadU64LE(hdr, 0x10);

    if (magic != kMagicDsar || major != 3u || block_count == 0u ||
        block_count > kMaxDsarBlocks || uncomp_size == 0u) {
        return false;
    }

    std::uint64_t table_bytes = 0u;
    std::uint64_t table_end = 0u;
    if (!CheckedMulU64(block_count, 0x20ULL, table_bytes) ||
        !CheckedAddU64(0x20ULL, table_bytes, table_end) ||
        table_end > out_file_size ||
        static_cast<std::uint64_t>(data_offset) < table_end) {
        return false;
    }

    std::vector<std::uint8_t> raw_table(static_cast<std::size_t>(table_bytes));
    if (!ReadExactAtOffset(h, 0x20u, raw_table.data(), raw_table.size())) {
        return false;
    }

    out_blocks.resize(block_count);
    std::uint64_t prev_uncomp_end = 0u;
    for (std::uint32_t i = 0u; i < block_count; ++i) {
        const std::size_t off = static_cast<std::size_t>(i) * 0x20u;
        DsarBlock blk{};
        blk.uncomp_offset = ReadU64LE(raw_table.data(), off + 0x00);
        blk.comp_offset = ReadU64LE(raw_table.data(), off + 0x08);
        blk.uncomp_size = ReadU32LE(raw_table.data(), off + 0x10);
        blk.comp_size = ReadU32LE(raw_table.data(), off + 0x14);
        blk.comp_type = raw_table[off + 0x18];

        const std::uint32_t max_blk_bytes =
            (blk.comp_type == 0u) ? 0x7FFFFFFFu : kMaxDsarBlockBytes;
        if ((blk.comp_type != 0u && blk.comp_type != 3u) ||
            blk.uncomp_size == 0u || blk.uncomp_size > max_blk_bytes ||
            blk.comp_size == 0u || blk.comp_size > max_blk_bytes) {
            out_blocks.clear();
            return false;
        }
        if (blk.comp_type == 0u && blk.comp_size != blk.uncomp_size) {
            out_blocks.clear();
            return false;
        }

        std::uint64_t comp_end = 0u;
        std::uint64_t uncomp_end = 0u;
        if (!CheckedAddU64(blk.comp_offset, blk.comp_size, comp_end) ||
            comp_end > out_file_size ||
            !CheckedAddU64(blk.uncomp_offset, blk.uncomp_size, uncomp_end) ||
            uncomp_end > uncomp_size ||
            blk.uncomp_offset < prev_uncomp_end) {
            out_blocks.clear();
            return false;
        }
        prev_uncomp_end = uncomp_end;
        out_blocks[i] = blk;
    }

    out_uncomp_size = uncomp_size;
    return true;
}

} // namespace

// ============================================================================
// StingrayIconLoader::Impl 实现主体
// ============================================================================

struct StingrayIconLoader::Impl {
    mutable SRWLOCK lock = SRWLOCK_INIT;

    bool initialized{false};
    bool has_nxa_bundle{false};
    bool phase1_done{false};
    bool phase2_done{false};

    std::wstring data_dir;

    // 磁盘散装文件小写名集合（初始化时一次 FindFirstFileW 采集）
    std::unordered_set<std::string> loose_files_set;

    // Slim NXA (bundles.nxa -> DSAA + bundles.NN.nxa LRU 句柄)
    std::vector<std::uint8_t> dsaa_blob;
    std::uint32_t dsaa_num_parts{0};
    std::unordered_map<std::string, DsaaFileEntry> dsaa_files;
    std::vector<DsarPart> dsar_parts;
    std::array<CachedDecompBlock, kMaxCachedDecompBlocks> block_cache{};
    std::uint64_t lru_counter{0};

    // 已索引的归档来源与资源哈希表
    std::vector<ArchiveSource> archive_sources;
    std::unordered_set<std::string> indexed_dsaa_archives;
    std::unordered_map<std::uint64_t, IndexedResource> materials;
    std::unordered_map<std::uint64_t, IndexedResource> textures;
    std::uint32_t phase1_archives_indexed{0};
    std::uint32_t phase2_archives_indexed{0};

    ~Impl() noexcept {
        CloseAllHandlesLocked();
    }

    void CloseAllHandlesLocked() noexcept {
        for (DsarPart& part : dsar_parts) {
            if (part.handle != INVALID_HANDLE_VALUE && part.handle != nullptr) {
                ::CloseHandle(part.handle);
                part.handle = INVALID_HANDLE_VALUE;
            }
        }
    }

    void ResetLocked() noexcept {
        CloseAllHandlesLocked();
        initialized = false;
        has_nxa_bundle = false;
        phase1_done = false;
        phase2_done = false;
        data_dir.clear();
        loose_files_set.clear();
        dsaa_blob.clear();
        dsaa_num_parts = 0u;
        dsaa_files.clear();
        dsar_parts.clear();
        for (auto& cb : block_cache) {
            cb.part_idx = 0xFFFFFFFFu;
            cb.block_idx = 0xFFFFFFFFu;
            cb.lru_tick = 0u;
            cb.data.clear();
        }
        lru_counter = 0u;
        archive_sources.clear();
        indexed_dsaa_archives.clear();
        materials.clear();
        textures.clear();
        phase1_archives_indexed = 0u;
        phase2_archives_indexed = 0u;
    }

    // 扫描 data 目录文件清单
    bool ScanLooseDirectoryLocked() {
        loose_files_set.clear();
        std::wstring pattern = data_dir;
        if (!pattern.empty() && pattern.back() != L'\\' && pattern.back() != L'/') {
            pattern.push_back(L'\\');
        }
        pattern.push_back(L'*');

        WIN32_FIND_DATAW fd{};
        ScopedFindHandle hf(::FindFirstFileW(pattern.c_str(), &fd));
        if (!hf.Valid()) {
            return false;
        }
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
                continue;
            }
            std::string ascii_lower;
            if (WideToAsciiLower(fd.cFileName, ascii_lower)) {
                loose_files_set.insert(std::move(ascii_lower));
            }
        } while (::FindNextFileW(hf.Get(), &fd));
        return true;
    }

    // 读取并解压 bundles.nxa -> 解析 DSAA v1.1 目录
    bool LoadDsaaLocked() {
        has_nxa_bundle = false;
        dsaa_blob.clear();
        dsaa_files.clear();
        dsar_parts.clear();
        dsaa_num_parts = 0u;

        if (loose_files_set.find("bundles.nxa") == loose_files_set.end()) {
            return true; // 纯散装目录或旧版客户端，无 NXA 属正常情况
        }

        const std::wstring idx_path = JoinPathAscii(data_dir, "bundles.nxa");
        ScopedWinHandle h(OpenReadOnlySharedFile(idx_path));
        if (!h.Valid()) {
            return false;
        }

        std::uint64_t fsize = 0u;
        std::uint64_t uncomp_size = 0u;
        std::vector<DsarBlock> blocks;
        if (!ParseDsarHeaderAndBlocks(h.Get(), fsize, uncomp_size, blocks)) {
            return false;
        }
        if (uncomp_size < 0x18u || uncomp_size > kMaxDsaaBytes) {
            return false;
        }

        dsaa_blob.resize(static_cast<std::size_t>(uncomp_size));
        std::vector<std::uint8_t> comp_buf;
        for (const DsarBlock& blk : blocks) {
            if (blk.comp_type == 0u) {
                if (!ReadExactAtOffset(
                        h.Get(),
                        blk.comp_offset,
                        dsaa_blob.data() + blk.uncomp_offset,
                        blk.uncomp_size)) {
                    dsaa_blob.clear();
                    return false;
                }
            } else {
                comp_buf.resize(blk.comp_size);
                if (!ReadExactAtOffset(h.Get(), blk.comp_offset, comp_buf.data(), blk.comp_size)) {
                    dsaa_blob.clear();
                    return false;
                }
                if (!StingrayIconLoader::Lz4DecompressBlock(
                        comp_buf.data(),
                        comp_buf.size(),
                        dsaa_blob.data() + blk.uncomp_offset,
                        blk.uncomp_size)) {
                    dsaa_blob.clear();
                    return false;
                }
            }
        }
        h.Reset(); // bundles.nxa 读取完毕立刻关闭句柄

        // 解析 DSAA v1.1 头
        const std::uint32_t magic = ReadU32LE(dsaa_blob.data(), 0x00);
        const std::uint32_t total_size = ReadU32LE(dsaa_blob.data(), 0x08);
        const std::uint32_t num_parts = ReadU32LE(dsaa_blob.data(), 0x0C);
        const std::uint32_t num_entries = ReadU32LE(dsaa_blob.data(), 0x10);
        if (magic != kMagicDsaa || total_size > dsaa_blob.size() ||
            num_parts == 0u || num_parts > kMaxDsaaParts ||
            num_entries > kMaxDsaaEntries) {
            dsaa_blob.clear();
            return false;
        }

        std::uint64_t entries_bytes = 0u;
        std::uint64_t entries_end = 0u;
        if (!CheckedMulU64(num_entries, 0x18ULL, entries_bytes) ||
            !CheckedAddU64(0x18ULL, entries_bytes, entries_end) ||
            entries_end > dsaa_blob.size()) {
            dsaa_blob.clear();
            return false;
        }

        dsaa_files.reserve(num_entries);
        for (std::uint32_t i = 0u; i < num_entries; ++i) {
            const std::size_t off = 0x18u + static_cast<std::size_t>(i) * 0x18u;
            const std::uint64_t file_size = ReadU64LE(dsaa_blob.data(), off + 0x00);
            const std::uint32_t name_off = ReadU32LE(dsaa_blob.data(), off + 0x08);
            const std::uint32_t chunk_cnt = ReadU32LE(dsaa_blob.data(), off + 0x0C);
            const std::uint64_t chunk_off = ReadU64LE(dsaa_blob.data(), off + 0x10);

            if (name_off >= dsaa_blob.size()) {
                continue;
            }
            const std::uint8_t* name_begin = dsaa_blob.data() + name_off;
            constexpr std::size_t kMaxDsaaNameBytes = sizeof("0123456789abcdef.gpu_resources");
            const std::size_t max_name_len = (std::min)(dsaa_blob.size() - name_off, kMaxDsaaNameBytes);
            const void* nul_ptr = std::memchr(name_begin, 0, max_name_len);
            if (!nul_ptr) {
                continue;
            }
            const std::size_t name_len =
                static_cast<std::size_t>(static_cast<const std::uint8_t*>(nul_ptr) - name_begin);
            if (name_len == 0u) {
                continue;
            }

            std::uint64_t chunks_bytes = 0u;
            std::uint64_t chunks_end = 0u;
            if (!CheckedMulU64(chunk_cnt, 16ULL, chunks_bytes) ||
                !CheckedAddU64(chunk_off, chunks_bytes, chunks_end) ||
                chunks_end > dsaa_blob.size()) {
                continue;
            }

            std::string name_lower;
            name_lower.resize(name_len);
            for (std::size_t k = 0u; k < name_len; ++k) {
                name_lower[k] = ToAsciiLower(static_cast<char>(name_begin[k]));
            }

            DsaaFileEntry entry{};
            entry.file_size = file_size;
            entry.chunk_table_offset = chunk_off;
            entry.chunk_count = chunk_cnt;
            dsaa_files.emplace(std::move(name_lower), entry);
        }

        dsaa_num_parts = num_parts;
        dsar_parts.resize(num_parts);
        has_nxa_bundle = true;
        return true;
    }

    // 按需打开分卷 bundles.NN.nxa（最多保留 kMaxOpenPartHandles = 4 个活动句柄）
    DsarPart* GetOrOpenPartLocked(std::uint32_t part_idx) {
        if (part_idx >= dsar_parts.size()) {
            return nullptr;
        }
        DsarPart& part = dsar_parts[part_idx];
        if (part.handle != INVALID_HANDLE_VALUE && part.handle != nullptr && part.header_parsed) {
            part.lru_tick = ++lru_counter;
            return &part;
        }

        // 统计当前已打开的分卷数，超出上限则按 LRU 淘汰最久未用分卷句柄
        std::size_t open_count = 0u;
        std::size_t evict_idx = dsar_parts.size();
        std::uint64_t oldest_tick = (std::numeric_limits<std::uint64_t>::max)();
        for (std::size_t i = 0u; i < dsar_parts.size(); ++i) {
            if (dsar_parts[i].handle != INVALID_HANDLE_VALUE && dsar_parts[i].handle != nullptr) {
                ++open_count;
                if (dsar_parts[i].lru_tick < oldest_tick) {
                    oldest_tick = dsar_parts[i].lru_tick;
                    evict_idx = i;
                }
            }
        }
        if (open_count >= kMaxOpenPartHandles && evict_idx < dsar_parts.size()) {
            ::CloseHandle(dsar_parts[evict_idx].handle);
            dsar_parts[evict_idx].handle = INVALID_HANDLE_VALUE;
        }

        char part_name[32]{};
        const std::uint32_t d1 = (part_idx / 10u) % 10u;
        const std::uint32_t d0 = part_idx % 10u;
        if (part_idx < 100u) {
            part_name[0] = 'b'; part_name[1] = 'u'; part_name[2] = 'n'; part_name[3] = 'd';
            part_name[4] = 'l'; part_name[5] = 'e'; part_name[6] = 's'; part_name[7] = '.';
            part_name[8] = static_cast<char>('0' + d1);
            part_name[9] = static_cast<char>('0' + d0);
            part_name[10] = '.'; part_name[11] = 'n'; part_name[12] = 'x'; part_name[13] = 'a';
            part_name[14] = '\0';
        } else {
            // 兼容 >=100 分卷的未来扩展
            std::string s = "bundles." + std::to_string(part_idx) + ".nxa";
            std::memcpy(part_name, s.c_str(), (std::min)(s.size() + 1u, sizeof(part_name)));
            part_name[sizeof(part_name) - 1u] = '\0';
        }

        const std::wstring full_path = JoinPathAscii(data_dir, part_name);
        ScopedWinHandle h(OpenReadOnlySharedFile(full_path));
        if (!h.Valid()) {
            return nullptr;
        }

        if (!part.header_parsed) {
            if (!ParseDsarHeaderAndBlocks(h.Get(), part.file_size, part.uncomp_size, part.blocks)) {
                return nullptr;
            }
            part.header_parsed = true;
        }
        part.handle = h.Release();
        part.lru_tick = ++lru_counter;
        return &part;
    }

    // 读取单个 DSAR 块（带 16 槽全局解压块 LRU 缓存）
    const std::vector<std::uint8_t>* ReadDsarBlockCachedLocked(
        std::uint32_t part_idx,
        std::uint32_t block_idx) {
        for (auto& cb : block_cache) {
            if (cb.part_idx == part_idx && cb.block_idx == block_idx) {
                cb.lru_tick = ++lru_counter;
                return &cb.data;
            }
        }

        DsarPart* part = GetOrOpenPartLocked(part_idx);
        if (!part || block_idx >= part->blocks.size()) {
            return nullptr;
        }
        const DsarBlock& blk = part->blocks[block_idx];

        // 选择最久未用的缓存槽
        std::size_t slot = 0u;
        std::uint64_t oldest = (std::numeric_limits<std::uint64_t>::max)();
        for (std::size_t i = 0u; i < block_cache.size(); ++i) {
            if (block_cache[i].lru_tick < oldest) {
                oldest = block_cache[i].lru_tick;
                slot = i;
            }
        }

        CachedDecompBlock& target = block_cache[slot];
        target.part_idx = 0xFFFFFFFFu;
        target.block_idx = 0xFFFFFFFFu;
        target.data.resize(blk.uncomp_size);

        if (blk.comp_type == 0u) {
            if (!ReadExactAtOffset(part->handle, blk.comp_offset, target.data.data(), blk.uncomp_size)) {
                target.data.clear();
                return nullptr;
            }
        } else {
            std::vector<std::uint8_t> comp_buf(blk.comp_size);
            if (!ReadExactAtOffset(part->handle, blk.comp_offset, comp_buf.data(), blk.comp_size)) {
                target.data.clear();
                return nullptr;
            }
            if (!StingrayIconLoader::Lz4DecompressBlock(
                    comp_buf.data(),
                    comp_buf.size(),
                    target.data.data(),
                    blk.uncomp_size)) {
                target.data.clear();
                return nullptr;
            }
        }

        target.part_idx = part_idx;
        target.block_idx = block_idx;
        target.lru_tick = ++lru_counter;
        return &target.data;
    }

    // 从指定分卷的未压缩逻辑流读取 [uncomp_off, uncomp_off + size)
    bool ReadDsarPartRangeLocked(
        std::uint32_t part_idx,
        std::uint64_t uncomp_off,
        std::uint8_t* dst,
        std::size_t size) {
        if (size == 0u) {
            return true;
        }
        DsarPart* part = GetOrOpenPartLocked(part_idx);
        if (!part || part->blocks.empty()) {
            return false;
        }
        std::uint64_t end_off = 0u;
        if (!CheckedAddU64(uncomp_off, size, end_off) || end_off > part->uncomp_size) {
            return false;
        }

        std::uint64_t pos = uncomp_off;
        std::size_t written = 0u;
        while (pos < end_off) {
            // 二分查找最后一个 blk.uncomp_offset <= pos
            const auto it = std::upper_bound(
                part->blocks.begin(),
                part->blocks.end(),
                pos,
                [](std::uint64_t value, const DsarBlock& b) noexcept {
                    return value < b.uncomp_offset;
                });
            if (it == part->blocks.begin()) {
                return false;
            }
            const std::uint32_t bi = static_cast<std::uint32_t>((it - part->blocks.begin()) - 1);
            const DsarBlock& blk = part->blocks[bi];
            const std::uint64_t rel = pos - blk.uncomp_offset;
            if (rel >= blk.uncomp_size) {
                return false;
            }
            const std::size_t take = static_cast<std::size_t>(
                (std::min)(end_off - pos, static_cast<std::uint64_t>(blk.uncomp_size) - rel));
            if (blk.comp_type == 0u) {
                // 未压缩大块（实测可达 856 MB 音频/视频块）：直接按偏移精确读取所需字节，绝不整块缓存！
                std::uint64_t phys_off = 0u;
                if (!CheckedAddU64(blk.comp_offset, rel, phys_off) ||
                    !ReadExactAtOffset(part->handle, phys_off, dst + written, take)) {
                    return false;
                }
            } else {
                const std::vector<std::uint8_t>* decomp = ReadDsarBlockCachedLocked(part_idx, bi);
                if (!decomp || decomp->size() != blk.uncomp_size) {
                    return false;
                }
                std::memcpy(dst + written, decomp->data() + rel, take);
            }
            pos += take;
            written += take;
        }
        return true;
    }

    // 统一只读 VFS 读取：优先散装文件，其次 DSAA 虚拟文件
    bool VfsReadRangeLocked(
        const std::string& name_lower,
        bool prefer_dsaa_only,
        std::uint64_t offset,
        std::size_t size,
        std::vector<std::uint8_t>& out) {
        out.clear();
        if (size == 0u) {
            return true;
        }

        if (!prefer_dsaa_only && loose_files_set.find(name_lower) != loose_files_set.end()) {
            const std::wstring full_path = JoinPathAscii(data_dir, name_lower);
            ScopedWinHandle h(OpenReadOnlySharedFile(full_path));
            if (!h.Valid()) {
                return false;
            }
            std::uint64_t fsize = 0u;
            std::uint64_t end_off = 0u;
            if (!GetFileSizeU64(h.Get(), fsize) ||
                !CheckedAddU64(offset, size, end_off) ||
                end_off > fsize) {
                return false;
            }
            out.resize(size);
            if (!ReadExactAtOffset(h.Get(), offset, out.data(), size)) {
                out.clear();
                return false;
            }
            return true;
        }

        if (!has_nxa_bundle) {
            return false;
        }
        const auto it = dsaa_files.find(name_lower);
        if (it == dsaa_files.end()) {
            return false;
        }
        const DsaaFileEntry& fe = it->second;
        std::uint64_t end_off = 0u;
        if (fe.chunk_count == 0u ||
            !CheckedAddU64(offset, size, end_off) ||
            end_off > fe.file_size) {
            return false;
        }

        // 在 chunk 表上二分定位首块 (chunk.virtual_offset <= offset)
        std::uint32_t lo = 0u;
        std::uint32_t hi = fe.chunk_count - 1u;
        while (lo < hi) {
            const std::uint32_t mid = lo + (hi - lo + 1u) / 2u;
            const std::uint64_t voff = ReadU64LE(
                dsaa_blob.data(),
                static_cast<std::size_t>(fe.chunk_table_offset) + static_cast<std::size_t>(mid) * 16u);
            if (voff <= offset) {
                lo = mid;
            } else {
                hi = mid - 1u;
            }
        }

        out.resize(size);
        std::uint32_t ci = lo;
        std::uint64_t pos = offset;
        std::size_t written = 0u;
        while (pos < end_off && ci < fe.chunk_count) {
            const std::size_t coff =
                static_cast<std::size_t>(fe.chunk_table_offset) + static_cast<std::size_t>(ci) * 16u;
            const std::uint64_t cvoff = ReadU64LE(dsaa_blob.data(), coff + 0x00);
            const std::uint64_t packed = ReadU64LE(dsaa_blob.data(), coff + 0x08);
            const std::uint64_t next_voff = (ci + 1u < fe.chunk_count)
                ? ReadU64LE(dsaa_blob.data(), coff + 16u)
                : fe.file_size;
            if (next_voff < cvoff) {
                out.clear();
                return false;
            }
            const std::uint64_t clen = next_voff - cvoff;
            if (clen == 0u || pos >= next_voff) {
                ++ci;
                continue;
            }
            if (pos < cvoff) {
                out.clear();
                return false;
            }

            const std::uint64_t rel = pos - cvoff;
            const std::size_t take = static_cast<std::size_t>(
                (std::min)(end_off - pos, clen - rel));
            const std::uint32_t part_idx = static_cast<std::uint32_t>(packed >> 56);
            const std::uint64_t part_base = packed & 0x00FFFFFFFFFFFFFFULL;
            std::uint64_t part_off = 0u;
            if (!CheckedAddU64(part_base, rel, part_off)) {
                out.clear();
                return false;
            }
            if (!ReadDsarPartRangeLocked(part_idx, part_off, out.data() + written, take)) {
                out.clear();
                return false;
            }
            pos += take;
            written += take;
            ++ci;
        }

        if (written != size) {
            out.clear();
            return false;
        }
        return true;
    }

    // 解析并索引单个 Stingray 归档中的全部 .material 与 .texture 条目
    bool IndexStingrayArchiveLocked(
        const std::string& arch_name_lower,
        bool is_dsaa,
        bool is_priority_ui,
        std::int32_t patch_num) {
        std::vector<std::uint8_t> hdr;
        if (!VfsReadRangeLocked(arch_name_lower, is_dsaa, 0u, 0x48u, hdr) || hdr.size() < 0x48u) {
            return false;
        }

        const std::uint32_t magic = ReadU32LE(hdr.data(), 0x00);
        const std::uint32_t num_types = ReadU32LE(hdr.data(), 0x04);
        const std::uint32_t num_files = ReadU32LE(hdr.data(), 0x08);
        if (magic != kMagicStingray || num_types == 0u || num_types > kMaxStingrayTypes ||
            num_files == 0u || num_files > kMaxStingrayFiles) {
            return false;
        }

        // 先读取类型表：若该归档不含 .texture 且不含 .material 则立刻跳过（极速加速 Phase 2）
        const std::size_t type_bytes = static_cast<std::size_t>(num_types) * 0x20u;
        std::vector<std::uint8_t> types_buf;
        if (!VfsReadRangeLocked(arch_name_lower, is_dsaa, 0x48u, type_bytes, types_buf) ||
            types_buf.size() != type_bytes) {
            return false;
        }

        bool has_mat_or_tex = false;
        for (std::uint32_t i = 0u; i < num_types; ++i) {
            const std::uint64_t th = ReadU64LE(types_buf.data(), static_cast<std::size_t>(i) * 0x20u + 0x08u);
            if (th == StingrayIconLoader::kTypeHashTexture ||
                th == StingrayIconLoader::kTypeHashMaterial) {
                has_mat_or_tex = true;
                break;
            }
        }
        if (!has_mat_or_tex) {
            return true; // 合法归档，但无材质/纹理资源
        }

        const std::uint64_t dir_off = 0x48ULL + static_cast<std::uint64_t>(type_bytes);
        const std::size_t dir_bytes = static_cast<std::size_t>(num_files) * 0x50u;
        std::vector<std::uint8_t> dir_buf;
        if (!VfsReadRangeLocked(arch_name_lower, is_dsaa, dir_off, dir_bytes, dir_buf) ||
            dir_buf.size() != dir_bytes) {
            return false;
        }

        const std::uint32_t src_idx = static_cast<std::uint32_t>(archive_sources.size());
        archive_sources.push_back(ArchiveSource{arch_name_lower, is_dsaa});
        const std::uint64_t rank = ComputeArchiveRank(is_dsaa, is_priority_ui, patch_num);

        for (std::uint32_t i = 0u; i < num_files; ++i) {
            const std::size_t off = static_cast<std::size_t>(i) * 0x50u;
            const std::uint64_t name_hash = ReadU64LE(dir_buf.data(), off + 0x00u);
            const std::uint64_t type_hash = ReadU64LE(dir_buf.data(), off + 0x08u);
            if (type_hash != StingrayIconLoader::kTypeHashTexture &&
                type_hash != StingrayIconLoader::kTypeHashMaterial) {
                continue;
            }

            IndexedResource res{};
            res.source_idx = src_idx;
            res.rank = rank;
            res.main_offset = ReadU64LE(dir_buf.data(), off + 0x10u);
            res.stream_offset = ReadU64LE(dir_buf.data(), off + 0x18u);
            res.gpu_offset = ReadU64LE(dir_buf.data(), off + 0x20u);
            res.main_size = ReadU32LE(dir_buf.data(), off + 0x38u);
            res.stream_size = ReadU32LE(dir_buf.data(), off + 0x3Cu);
            res.gpu_size = ReadU32LE(dir_buf.data(), off + 0x40u);

            auto& table = (type_hash == StingrayIconLoader::kTypeHashTexture) ? textures : materials;
            auto it = table.find(name_hash);
            if (it == table.end() || res.rank > it->second.rank) {
                table[name_hash] = res;
            }
        }
        return true;
    }

    bool EnsurePhase1Locked() {
        if (!initialized) {
            return false;
        }
        if (phase1_done) {
            return true;
        }

        // 1) 优先索引 4 大核心 UI 归档（DSAA 虚拟基础层）
        if (has_nxa_bundle) {
            for (const char* ui_arch : kPriorityUiArchives) {
                std::string name_lower(ui_arch);
                if (dsaa_files.find(name_lower) != dsaa_files.end()) {
                    if (IndexStingrayArchiveLocked(name_lower, /*is_dsaa=*/true, /*is_priority_ui=*/true, -2)) {
                        ++phase1_archives_indexed;
                    }
                    indexed_dsaa_archives.insert(std::move(name_lower));
                }
            }
        }

        // 2) 收集并按 (base, patch_num 升序) 索引全部散装基础归档与 .patch_N
        struct LooseArchiveItem {
            std::string filename;
            std::string base;
            std::int32_t patch_num{-1};
            bool is_priority_ui{false};
        };
        std::vector<LooseArchiveItem> loose_items;
        for (const std::string& fn : loose_files_set) {
            std::string base;
            std::int32_t pnum = -1;
            if (ParseLooseMainArchiveName(fn, base, pnum)) {
                loose_items.push_back(LooseArchiveItem{
                    fn,
                    base,
                    pnum,
                    IsPriorityUiArchive(base),
                });
            }
        }
        std::sort(
            loose_items.begin(),
            loose_items.end(),
            [](const LooseArchiveItem& a, const LooseArchiveItem& b) noexcept {
                if (a.base != b.base) {
                    return a.base < b.base;
                }
                return a.patch_num < b.patch_num;
            });

        for (const LooseArchiveItem& item : loose_items) {
            if (IndexStingrayArchiveLocked(
                    item.filename,
                    /*is_dsaa=*/false,
                    item.is_priority_ui,
                    item.patch_num)) {
                ++phase1_archives_indexed;
            }
        }

        phase1_done = true;
        return true;
    }

    bool EnsurePhase2Locked() {
        if (!EnsurePhase1Locked()) {
            return false;
        }
        if (phase2_done) {
            return true;
        }

        if (has_nxa_bundle) {
            for (const auto& kv : dsaa_files) {
                const std::string& name_lower = kv.first;
                if (!IsHex16Name(name_lower)) {
                    continue;
                }
                if (indexed_dsaa_archives.find(name_lower) != indexed_dsaa_archives.end()) {
                    continue;
                }
                if (IndexStingrayArchiveLocked(name_lower, /*is_dsaa=*/true, /*is_priority_ui=*/false, -2)) {
                    ++phase2_archives_indexed;
                }
                indexed_dsaa_archives.insert(name_lower);
            }
        }

        phase2_done = true;
        return true;
    }

    // 解析 .material -> (diffuse_map texture hash, parent_shader_thinhash)
    bool ResolveMaterialLocked(
        const IndexedResource& mat_res,
        std::uint64_t& out_tex_hash,
        std::uint32_t& out_parent_shader) {
        out_tex_hash = 0u;
        out_parent_shader = 0u;

        if (mat_res.source_idx >= archive_sources.size() ||
            mat_res.main_size < 0x88u ||
            mat_res.main_size > kMaxMaterialMainBytes) {
            return false;
        }
        const ArchiveSource& src = archive_sources[mat_res.source_idx];
        std::vector<std::uint8_t> buf;
        if (!VfsReadRangeLocked(src.name_lower, src.is_dsaa, mat_res.main_offset, mat_res.main_size, buf) ||
            buf.size() < 0x88u) {
            return false;
        }

        const std::uint32_t num_textures = ReadU32LE(buf.data(), 0x40u);
        const std::uint32_t parent_shader = ReadU32LE(buf.data(), 0x80u);
        if (num_textures == 0u || num_textures > kMaxMaterialTextures) {
            return false;
        }

        const std::uint64_t table_end = 0x88ULL + static_cast<std::uint64_t>(num_textures) * 12ULL;
        if (table_end > buf.size()) {
            return false;
        }

        const std::size_t tex_base = 0x88u + static_cast<std::size_t>(num_textures) * 4u;
        std::uint64_t fallback_tex = 0u;
        for (std::uint32_t i = 0u; i < num_textures; ++i) {
            const std::uint32_t slot = ReadU32LE(buf.data(), 0x88u + static_cast<std::size_t>(i) * 4u);
            const std::uint64_t tex = ReadU64LE(buf.data(), tex_base + static_cast<std::size_t>(i) * 8u);
            if (tex == 0u) {
                continue;
            }
            if (slot == StingrayIconLoader::kSlotDiffuseMap) {
                out_tex_hash = tex;
                out_parent_shader = parent_shader;
                return true;
            }
            if (fallback_tex == 0u) {
                fallback_tex = tex;
            }
        }

        if (fallback_tex != 0u) {
            out_tex_hash = fallback_tex;
            out_parent_shader = parent_shader;
            return true;
        }
        return false;
    }

    // 读取并解码单个 .texture 的 Mip0 为原始 RGBA8
    bool DecodeTextureResourceLocked(
        const IndexedResource& tex_res,
        std::uint32_t& out_width,
        std::uint32_t& out_height,
        std::uint32_t& out_dxgi,
        std::vector<std::uint8_t>& out_rgba) {
        out_width = 0u;
        out_height = 0u;
        out_dxgi = 0u;
        out_rgba.clear();

        if (tex_res.source_idx >= archive_sources.size() ||
            tex_res.main_size < 0x154u ||
            tex_res.main_size > kMaxTextureMainBytes) {
            return false;
        }

        const ArchiveSource& src = archive_sources[tex_res.source_idx];
        std::vector<std::uint8_t> hdr;
        if (!VfsReadRangeLocked(src.name_lower, src.is_dsaa, tex_res.main_offset, tex_res.main_size, hdr) ||
            hdr.size() < 0x154u) {
            return false;
        }

        if (ReadU32LE(hdr.data(), 0xC0u) != kMagicDds ||
            ReadU32LE(hdr.data(), 0x114u) != kMagicDx10) {
            return false;
        }

        const std::uint32_t height = ReadU32LE(hdr.data(), 0xCCu);
        const std::uint32_t width = ReadU32LE(hdr.data(), 0xD0u);
        const std::uint32_t dxgi = ReadU32LE(hdr.data(), 0x140u);
        if (width == 0u || width > kMaxTextureDim || height == 0u || height > kMaxTextureDim) {
            return false;
        }

        std::uint64_t mip0_bytes = 0u;
        if (dxgi == kDxgiBc1Unorm || dxgi == kDxgiBc1UnormSrgb || dxgi == kDxgiBc4Unorm) {
            const std::uint64_t bw = (static_cast<std::uint64_t>(width) + 3ULL) / 4ULL;
            const std::uint64_t bh = (static_cast<std::uint64_t>(height) + 3ULL) / 4ULL;
            mip0_bytes = bw * bh * 8ULL;
        } else if (dxgi == kDxgiBc3Unorm || dxgi == kDxgiBc3UnormSrgb) {
            const std::uint64_t bw = (static_cast<std::uint64_t>(width) + 3ULL) / 4ULL;
            const std::uint64_t bh = (static_cast<std::uint64_t>(height) + 3ULL) / 4ULL;
            mip0_bytes = bw * bh * 16ULL;
        } else if (dxgi == kDxgiR8G8B8A8Unorm || dxgi == kDxgiR8G8B8A8UnormSrgb) {
            mip0_bytes = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * 4ULL;
        } else {
            return false;
        }

        // 关键规则：若 .stream 容纳完整 Mip0，优先读 .stream，否则读 .gpu_resources
        std::string payload_name = src.name_lower;
        std::uint64_t payload_off = 0u;
        if (static_cast<std::uint64_t>(tex_res.stream_size) >= mip0_bytes) {
            payload_name.append(".stream");
            payload_off = tex_res.stream_offset;
        } else if (static_cast<std::uint64_t>(tex_res.gpu_size) >= mip0_bytes) {
            payload_name.append(".gpu_resources");
            payload_off = tex_res.gpu_offset;
        } else {
            return false;
        }

        std::vector<std::uint8_t> raw_mip0;
        if (!VfsReadRangeLocked(
                payload_name,
                src.is_dsaa,
                payload_off,
                static_cast<std::size_t>(mip0_bytes),
                raw_mip0) ||
            raw_mip0.size() != mip0_bytes) {
            return false;
        }

        bool ok = false;
        if (dxgi == kDxgiBc1Unorm || dxgi == kDxgiBc1UnormSrgb) {
            ok = StingrayIconLoader::DecodeBc1ToRgba8(raw_mip0.data(), raw_mip0.size(), width, height, out_rgba);
        } else if (dxgi == kDxgiBc3Unorm || dxgi == kDxgiBc3UnormSrgb) {
            ok = StingrayIconLoader::DecodeBc3ToRgba8(raw_mip0.data(), raw_mip0.size(), width, height, out_rgba);
        } else if (dxgi == kDxgiBc4Unorm) {
            ok = StingrayIconLoader::DecodeBc4ToRgba8(raw_mip0.data(), raw_mip0.size(), width, height, out_rgba);
        } else {
            out_rgba = std::move(raw_mip0);
            ok = true;
        }

        if (!ok) {
            out_rgba.clear();
            return false;
        }
        out_width = width;
        out_height = height;
        out_dxgi = dxgi;
        return true;
    }

    // 统一查找并解码原始 Mip0（自动处理 .material -> .texture 或直接 .texture，支持按需触发 Phase 2）
    bool ExtractRawByHashLocked(
        std::uint64_t hash,
        bool allow_phase2,
        std::uint32_t& out_width,
        std::uint32_t& out_height,
        std::uint32_t& out_dxgi,
        std::uint32_t& out_parent_shader,
        std::vector<std::uint8_t>& out_rgba) {
        out_width = 0u;
        out_height = 0u;
        out_dxgi = 0u;
        out_parent_shader = 0u;
        out_rgba.clear();

        if (hash == 0u || !EnsurePhase1Locked()) {
            return false;
        }

        auto try_resolve = [&]() -> bool {
            std::uint64_t tex_hash = hash;
            std::uint32_t parent_shader = 0u;

            // 先检查材质表（即使 Spottable+0x38 直传同名哈希，查材质表也能顺带获知精确 parent_shader）
            const auto mat_it = materials.find(hash);
            if (mat_it != materials.end()) {
                std::uint64_t resolved_tex = 0u;
                std::uint32_t resolved_shader = 0u;
                if (ResolveMaterialLocked(mat_it->second, resolved_tex, resolved_shader)) {
                    tex_hash = resolved_tex;
                    parent_shader = resolved_shader;
                }
            }

            auto tex_it = textures.find(tex_hash);
            if (tex_it == textures.end() && tex_hash != hash) {
                tex_it = textures.find(hash);
            }
            if (tex_it == textures.end()) {
                return false;
            }

            if (!DecodeTextureResourceLocked(tex_it->second, out_width, out_height, out_dxgi, out_rgba)) {
                return false;
            }
            out_parent_shader = parent_shader;
            return true;
        };

        if (try_resolve()) {
            return true;
        }
        if (allow_phase2 && !phase2_done) {
            if (EnsurePhase2Locked()) {
                return try_resolve();
            }
        }
        return false;
    }
};

// ============================================================================
// StingrayIconLoader 公有接口实现
// ============================================================================

StingrayIconLoader::StingrayIconLoader() noexcept {
    impl_ = new (std::nothrow) Impl();
}

StingrayIconLoader::~StingrayIconLoader() noexcept {
    delete impl_;
    impl_ = nullptr;
}

bool StingrayIconLoader::InitializeDataDir(const wchar_t* data_dir) noexcept {
    if (!impl_ || !data_dir || data_dir[0] == L'\0') {
        return false;
    }
    try {
        SrwExclusiveGuard guard(impl_->lock);
        impl_->ResetLocked();

        std::wstring clean(data_dir);
        while (clean.size() > 3u && (clean.back() == L'\\' || clean.back() == L'/')) {
            clean.pop_back();
        }
        if (!DirectoryExistsW(clean)) {
            return false;
        }

        impl_->data_dir = std::move(clean);
        if (!impl_->ScanLooseDirectoryLocked()) {
            impl_->ResetLocked();
            return false;
        }
        if (!impl_->LoadDsaaLocked()) {
            // bundles.nxa 存在但损坏时降级为纯散装模式继续工作，不阻断散装文件读取
            impl_->has_nxa_bundle = false;
            impl_->dsaa_blob.clear();
            impl_->dsaa_files.clear();
            impl_->dsar_parts.clear();
        }
        impl_->initialized = true;
        return true;
    } catch (...) {
        return false;
    }
}

bool StingrayIconLoader::InitializeFromProcessPath() noexcept {
    if (!impl_) {
        return false;
    }
    try {
        std::wstring exe_path(512u, L'\0');
        DWORD len = 0u;
        while (exe_path.size() <= 32768u) {
            len = ::GetModuleFileNameW(nullptr, exe_path.data(), static_cast<DWORD>(exe_path.size()));
            if (len == 0u) {
                return false;
            }
            if (len < exe_path.size() - 1u) {
                exe_path.resize(len);
                break;
            }
            exe_path.resize(exe_path.size() * 2u);
        }

        // 从可执行文件所在目录向上最多探测 4 层查找 <game_root>\data
        std::wstring cur = exe_path;
        std::wstring fallback_data_dir;
        for (int depth = 0; depth < 5; ++depth) {
            const std::size_t sep = cur.find_last_of(L"\\/");
            if (sep == std::wstring::npos || sep == 0u) {
                break;
            }
            cur.resize(sep);

            std::wstring cand = cur + L"\\data";
            if (DirectoryExistsW(cand)) {
                if (FileExistsW(cand + L"\\bundles.nxa") ||
                    FileExistsW(cand + L"\\033fd51c0660afa2") ||
                    FileExistsW(cand + L"\\6a3eecfddce28fe8")) {
                    return InitializeDataDir(cand.c_str());
                }
                if (fallback_data_dir.empty()) {
                    fallback_data_dir = std::move(cand);
                }
            }
        }
        if (!fallback_data_dir.empty()) {
            return InitializeDataDir(fallback_data_dir.c_str());
        }
        return false;
    } catch (...) {
        return false;
    }
}

bool StingrayIconLoader::EnsurePhase1Indexed() noexcept {
    if (!impl_) {
        return false;
    }
    try {
        SrwExclusiveGuard guard(impl_->lock);
        return impl_->EnsurePhase1Locked();
    } catch (...) {
        return false;
    }
}

bool StingrayIconLoader::EnsurePhase2Indexed() noexcept {
    if (!impl_) {
        return false;
    }
    try {
        SrwExclusiveGuard guard(impl_->lock);
        return impl_->EnsurePhase2Locked();
    } catch (...) {
        return false;
    }
}

bool StingrayIconLoader::ExtractRawTextureByHash(
    std::uint64_t hash,
    std::uint32_t& out_width,
    std::uint32_t& out_height,
    std::uint32_t& out_dxgi_format,
    std::uint32_t& out_parent_shader,
    std::vector<std::uint8_t>& out_rgba,
    bool allow_phase2) noexcept {
    if (!impl_) {
        return false;
    }
    try {
        SrwExclusiveGuard guard(impl_->lock);
        return impl_->ExtractRawByHashLocked(
            hash,
            allow_phase2,
            out_width,
            out_height,
            out_dxgi_format,
            out_parent_shader,
            out_rgba);
    } catch (...) {
        out_rgba.clear();
        return false;
    }
}

bool StingrayIconLoader::ExtractIconByHash(
    std::uint64_t hash,
    bool is_backpack_hint,
    DecodedNativeIconRgba& out_icon,
    bool allow_phase2) noexcept {
    out_icon = DecodedNativeIconRgba{};
    if (!impl_) {
        return false;
    }
    try {
        std::uint32_t w = 0u;
        std::uint32_t h = 0u;
        std::uint32_t dxgi = 0u;
        std::uint32_t parent_shader = 0u;
        std::vector<std::uint8_t> raw_rgba;
        {
            SrwExclusiveGuard guard(impl_->lock);
            if (!impl_->ExtractRawByHashLocked(hash, allow_phase2, w, h, dxgi, parent_shader, raw_rgba)) {
                return false;
            }
        }
        if (w == 0u || h == 0u || w > kMaxTextureDim || h > kMaxTextureDim ||
            raw_rgba.size() != static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u) {
            return false;
        }
        return PostProcessToWhiteIconRgba(
            raw_rgba.data(),
            w,
            h,
            dxgi,
            parent_shader,
            is_backpack_hint,
            out_icon);
    } catch (...) {
        out_icon = DecodedNativeIconRgba{};
        return false;
    }
}

void StingrayIconLoader::CloseAllHandles() noexcept {
    if (!impl_) {
        return;
    }
    SrwExclusiveGuard guard(impl_->lock);
    impl_->CloseAllHandlesLocked();
}

void StingrayIconLoader::Reset() noexcept {
    if (!impl_) {
        return;
    }
    SrwExclusiveGuard guard(impl_->lock);
    impl_->ResetLocked();
}

bool StingrayIconLoader::IsInitialized() const noexcept {
    if (!impl_) {
        return false;
    }
    SrwExclusiveGuard guard(impl_->lock);
    return impl_->initialized;
}

StingrayIconLoaderStats StingrayIconLoader::GetStats() const noexcept {
    StingrayIconLoaderStats st{};
    if (!impl_) {
        return st;
    }
    SrwExclusiveGuard guard(impl_->lock);
    st.dsaa_virtual_files = static_cast<std::uint32_t>(impl_->dsaa_files.size());
    st.phase1_archives_indexed = impl_->phase1_archives_indexed;
    st.phase2_archives_indexed = impl_->phase2_archives_indexed;
    st.indexed_materials = static_cast<std::uint32_t>(impl_->materials.size());
    st.indexed_textures = static_cast<std::uint32_t>(impl_->textures.size());
    st.has_nxa_bundle = impl_->has_nxa_bundle;
    st.phase1_done = impl_->phase1_done;
    st.phase2_done = impl_->phase2_done;
    return st;
}

// ============================================================================
// 独立纯函数原语：安全 LZ4 Block / BC1 / BC3 / BC4 / 双通道提纯裁剪
// ============================================================================

bool StingrayIconLoader::Lz4DecompressBlock(
    const std::uint8_t* src,
    std::size_t src_size,
    std::uint8_t* dst,
    std::size_t expected_dst_size) noexcept {
    if (expected_dst_size == 0u) {
        return src_size == 0u;
    }
    if (!src || !dst || src_size == 0u) {
        return false;
    }

    const std::uint8_t* ip = src;
    const std::uint8_t* const iend = src + src_size;
    std::uint8_t* op = dst;
    std::uint8_t* const oend = dst + expected_dst_size;

    while (ip < iend) {
        const std::uint8_t token = *ip++;

        // 1) 字面量段长度与拷贝
        std::size_t lit_len = static_cast<std::size_t>(token >> 4);
        if (lit_len == 15u) {
            std::uint8_t b = 255u;
            while (b == 255u) {
                if (ip >= iend) {
                    return false;
                }
                b = *ip++;
                if (lit_len > static_cast<std::size_t>(oend - op) ||
                    static_cast<std::size_t>(oend - op) - lit_len < b) {
                    return false;
                }
                lit_len += b;
            }
        }
        if (lit_len > static_cast<std::size_t>(iend - ip) ||
            lit_len > static_cast<std::size_t>(oend - op)) {
            return false;
        }
        if (lit_len > 0u) {
            std::memcpy(op, ip, lit_len);
            ip += lit_len;
            op += lit_len;
        }

        // LZ4 规范：块尾以字面量段结束，无后续匹配字段
        if (ip >= iend) {
            break;
        }

        // 2) 回溯匹配偏移与长度
        if (static_cast<std::size_t>(iend - ip) < 2u) {
            return false;
        }
        const std::size_t offset =
            static_cast<std::size_t>(ip[0]) | (static_cast<std::size_t>(ip[1]) << 8);
        ip += 2;
        if (offset == 0u || offset > static_cast<std::size_t>(op - dst)) {
            return false;
        }

        std::size_t match_len = static_cast<std::size_t>(token & 0x0Fu) + 4u;
        if ((token & 0x0Fu) == 15u) {
            std::uint8_t b = 255u;
            while (b == 255u) {
                if (ip >= iend) {
                    return false;
                }
                b = *ip++;
                if (match_len > static_cast<std::size_t>(oend - op) ||
                    static_cast<std::size_t>(oend - op) - match_len < b) {
                    return false;
                }
                match_len += b;
            }
        }
        if (match_len > static_cast<std::size_t>(oend - op)) {
            return false;
        }

        const std::uint8_t* match_src = op - offset;
        if (offset >= match_len) {
            std::memcpy(op, match_src, match_len);
            op += match_len;
        } else {
            for (std::size_t k = 0u; k < match_len; ++k) {
                *op++ = *match_src++;
            }
        }
    }

    return op == oend;
}

bool StingrayIconLoader::DecodeBc1ToRgba8(
    const std::uint8_t* src,
    std::size_t src_size,
    std::uint32_t width,
    std::uint32_t height,
    std::vector<std::uint8_t>& out_rgba) noexcept {
    out_rgba.clear();
    if (!src || width == 0u || height == 0u || width > kMaxTextureDim || height > kMaxTextureDim) {
        return false;
    }

    const std::uint32_t bw = (width + 3u) / 4u;
    const std::uint32_t bh = (height + 3u) / 4u;
    const std::size_t required = static_cast<std::size_t>(bw) * static_cast<std::size_t>(bh) * 8u;
    if (src_size < required) {
        return false;
    }

    try {
        out_rgba.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u, 0u);
    } catch (...) {
        return false;
    }

    std::size_t pos = 0u;
    for (std::uint32_t by = 0u; by < bh; ++by) {
        for (std::uint32_t bx = 0u; bx < bw; ++bx) {
            const std::uint16_t c0 = ReadU16LE(src, pos + 0u);
            const std::uint16_t c1 = ReadU16LE(src, pos + 2u);
            std::uint32_t bits = ReadU32LE(src, pos + 4u);
            pos += 8u;

            std::uint8_t r0 = 0u, g0 = 0u, b0 = 0u;
            std::uint8_t r1 = 0u, g1 = 0u, b1 = 0u;
            DecodeRgb565(c0, r0, g0, b0);
            DecodeRgb565(c1, r1, g1, b1);

            std::uint8_t pal[4][4]{};
            pal[0][0] = r0; pal[0][1] = g0; pal[0][2] = b0; pal[0][3] = 255u;
            pal[1][0] = r1; pal[1][1] = g1; pal[1][2] = b1; pal[1][3] = 255u;
            if (c0 > c1) {
                pal[2][0] = static_cast<std::uint8_t>((2u * r0 + r1) / 3u);
                pal[2][1] = static_cast<std::uint8_t>((2u * g0 + g1) / 3u);
                pal[2][2] = static_cast<std::uint8_t>((2u * b0 + b1) / 3u);
                pal[2][3] = 255u;
                pal[3][0] = static_cast<std::uint8_t>((r0 + 2u * r1) / 3u);
                pal[3][1] = static_cast<std::uint8_t>((g0 + 2u * g1) / 3u);
                pal[3][2] = static_cast<std::uint8_t>((b0 + 2u * b1) / 3u);
                pal[3][3] = 255u;
            } else {
                pal[2][0] = static_cast<std::uint8_t>((static_cast<std::uint32_t>(r0) + r1) / 2u);
                pal[2][1] = static_cast<std::uint8_t>((static_cast<std::uint32_t>(g0) + g1) / 2u);
                pal[2][2] = static_cast<std::uint8_t>((static_cast<std::uint32_t>(b0) + b1) / 2u);
                pal[2][3] = 255u;
                pal[3][0] = 0u; pal[3][1] = 0u; pal[3][2] = 0u; pal[3][3] = 0u;
            }

            for (std::uint32_t py = 0u; py < 4u; ++py) {
                const std::uint32_t yy = by * 4u + py;
                if (yy >= height) {
                    bits >>= 8;
                    continue;
                }
                const std::size_t row_off = static_cast<std::size_t>(yy) * width * 4u;
                for (std::uint32_t px = 0u; px < 4u; ++px) {
                    const std::uint32_t idx = bits & 3u;
                    bits >>= 2;
                    const std::uint32_t xx = bx * 4u + px;
                    if (xx < width) {
                        const std::size_t dst_off = row_off + static_cast<std::size_t>(xx) * 4u;
                        out_rgba[dst_off + 0u] = pal[idx][0];
                        out_rgba[dst_off + 1u] = pal[idx][1];
                        out_rgba[dst_off + 2u] = pal[idx][2];
                        out_rgba[dst_off + 3u] = pal[idx][3];
                    }
                }
            }
        }
    }
    return true;
}

bool StingrayIconLoader::DecodeBc3ToRgba8(
    const std::uint8_t* src,
    std::size_t src_size,
    std::uint32_t width,
    std::uint32_t height,
    std::vector<std::uint8_t>& out_rgba) noexcept {
    out_rgba.clear();
    if (!src || width == 0u || height == 0u || width > kMaxTextureDim || height > kMaxTextureDim) {
        return false;
    }

    const std::uint32_t bw = (width + 3u) / 4u;
    const std::uint32_t bh = (height + 3u) / 4u;
    const std::size_t required = static_cast<std::size_t>(bw) * static_cast<std::size_t>(bh) * 16u;
    if (src_size < required) {
        return false;
    }

    try {
        out_rgba.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u, 0u);
    } catch (...) {
        return false;
    }

    std::size_t pos = 0u;
    for (std::uint32_t by = 0u; by < bh; ++by) {
        for (std::uint32_t bx = 0u; bx < bw; ++bx) {
            const std::uint32_t a0 = src[pos + 0u];
            const std::uint32_t a1 = src[pos + 1u];
            std::uint64_t abits =
                static_cast<std::uint64_t>(src[pos + 2u]) |
                (static_cast<std::uint64_t>(src[pos + 3u]) << 8) |
                (static_cast<std::uint64_t>(src[pos + 4u]) << 16) |
                (static_cast<std::uint64_t>(src[pos + 5u]) << 24) |
                (static_cast<std::uint64_t>(src[pos + 6u]) << 32) |
                (static_cast<std::uint64_t>(src[pos + 7u]) << 40);

            std::uint8_t apal[8]{};
            apal[0] = static_cast<std::uint8_t>(a0);
            apal[1] = static_cast<std::uint8_t>(a1);
            if (a0 > a1) {
                apal[2] = static_cast<std::uint8_t>((6u * a0 + 1u * a1) / 7u);
                apal[3] = static_cast<std::uint8_t>((5u * a0 + 2u * a1) / 7u);
                apal[4] = static_cast<std::uint8_t>((4u * a0 + 3u * a1) / 7u);
                apal[5] = static_cast<std::uint8_t>((3u * a0 + 4u * a1) / 7u);
                apal[6] = static_cast<std::uint8_t>((2u * a0 + 5u * a1) / 7u);
                apal[7] = static_cast<std::uint8_t>((1u * a0 + 6u * a1) / 7u);
            } else {
                apal[2] = static_cast<std::uint8_t>((4u * a0 + 1u * a1) / 5u);
                apal[3] = static_cast<std::uint8_t>((3u * a0 + 2u * a1) / 5u);
                apal[4] = static_cast<std::uint8_t>((2u * a0 + 3u * a1) / 5u);
                apal[5] = static_cast<std::uint8_t>((1u * a0 + 4u * a1) / 5u);
                apal[6] = 0u;
                apal[7] = 255u;
            }

            const std::uint16_t c0 = ReadU16LE(src, pos + 8u);
            const std::uint16_t c1 = ReadU16LE(src, pos + 10u);
            std::uint32_t cbits = ReadU32LE(src, pos + 12u);
            pos += 16u;

            std::uint8_t r0 = 0u, g0 = 0u, b0 = 0u;
            std::uint8_t r1 = 0u, g1 = 0u, b1 = 0u;
            DecodeRgb565(c0, r0, g0, b0);
            DecodeRgb565(c1, r1, g1, b1);

            std::uint8_t cpal[4][3]{};
            cpal[0][0] = r0; cpal[0][1] = g0; cpal[0][2] = b0;
            cpal[1][0] = r1; cpal[1][1] = g1; cpal[1][2] = b1;
            cpal[2][0] = static_cast<std::uint8_t>((2u * r0 + r1) / 3u);
            cpal[2][1] = static_cast<std::uint8_t>((2u * g0 + g1) / 3u);
            cpal[2][2] = static_cast<std::uint8_t>((2u * b0 + b1) / 3u);
            cpal[3][0] = static_cast<std::uint8_t>((r0 + 2u * r1) / 3u);
            cpal[3][1] = static_cast<std::uint8_t>((g0 + 2u * g1) / 3u);
            cpal[3][2] = static_cast<std::uint8_t>((b0 + 2u * b1) / 3u);

            for (std::uint32_t py = 0u; py < 4u; ++py) {
                const std::uint32_t yy = by * 4u + py;
                const std::size_t row_off = static_cast<std::size_t>(yy) * width * 4u;
                for (std::uint32_t px = 0u; px < 4u; ++px) {
                    const std::uint32_t ai = static_cast<std::uint32_t>(abits & 7ULL);
                    abits >>= 3;
                    const std::uint32_t ci = cbits & 3u;
                    cbits >>= 2;
                    const std::uint32_t xx = bx * 4u + px;
                    if (yy < height && xx < width) {
                        const std::size_t dst_off = row_off + static_cast<std::size_t>(xx) * 4u;
                        out_rgba[dst_off + 0u] = cpal[ci][0];
                        out_rgba[dst_off + 1u] = cpal[ci][1];
                        out_rgba[dst_off + 2u] = cpal[ci][2];
                        out_rgba[dst_off + 3u] = apal[ai];
                    }
                }
            }
        }
    }
    return true;
}

bool StingrayIconLoader::DecodeBc4ToRgba8(
    const std::uint8_t* src,
    std::size_t src_size,
    std::uint32_t width,
    std::uint32_t height,
    std::vector<std::uint8_t>& out_rgba) noexcept {
    out_rgba.clear();
    if (!src || width == 0u || height == 0u || width > kMaxTextureDim || height > kMaxTextureDim) {
        return false;
    }

    const std::uint32_t bw = (width + 3u) / 4u;
    const std::uint32_t bh = (height + 3u) / 4u;
    const std::size_t required = static_cast<std::size_t>(bw) * static_cast<std::size_t>(bh) * 8u;
    if (src_size < required) {
        return false;
    }

    try {
        out_rgba.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u, 0u);
    } catch (...) {
        return false;
    }

    std::size_t pos = 0u;
    for (std::uint32_t by = 0u; by < bh; ++by) {
        for (std::uint32_t bx = 0u; bx < bw; ++bx) {
            const std::uint32_t r0 = src[pos + 0u];
            const std::uint32_t r1 = src[pos + 1u];
            std::uint64_t rbits =
                static_cast<std::uint64_t>(src[pos + 2u]) |
                (static_cast<std::uint64_t>(src[pos + 3u]) << 8) |
                (static_cast<std::uint64_t>(src[pos + 4u]) << 16) |
                (static_cast<std::uint64_t>(src[pos + 5u]) << 24) |
                (static_cast<std::uint64_t>(src[pos + 6u]) << 32) |
                (static_cast<std::uint64_t>(src[pos + 7u]) << 40);
            pos += 8u;

            std::uint8_t rpal[8]{};
            rpal[0] = static_cast<std::uint8_t>(r0);
            rpal[1] = static_cast<std::uint8_t>(r1);
            if (r0 > r1) {
                rpal[2] = static_cast<std::uint8_t>((6u * r0 + 1u * r1) / 7u);
                rpal[3] = static_cast<std::uint8_t>((5u * r0 + 2u * r1) / 7u);
                rpal[4] = static_cast<std::uint8_t>((4u * r0 + 3u * r1) / 7u);
                rpal[5] = static_cast<std::uint8_t>((3u * r0 + 4u * r1) / 7u);
                rpal[6] = static_cast<std::uint8_t>((2u * r0 + 5u * r1) / 7u);
                rpal[7] = static_cast<std::uint8_t>((1u * r0 + 6u * r1) / 7u);
            } else {
                rpal[2] = static_cast<std::uint8_t>((4u * r0 + 1u * r1) / 5u);
                rpal[3] = static_cast<std::uint8_t>((3u * r0 + 2u * r1) / 5u);
                rpal[4] = static_cast<std::uint8_t>((2u * r0 + 3u * r1) / 5u);
                rpal[5] = static_cast<std::uint8_t>((1u * r0 + 4u * r1) / 5u);
                rpal[6] = 0u;
                rpal[7] = 255u;
            }

            for (std::uint32_t py = 0u; py < 4u; ++py) {
                const std::uint32_t yy = by * 4u + py;
                const std::size_t row_off = static_cast<std::size_t>(yy) * width * 4u;
                for (std::uint32_t px = 0u; px < 4u; ++px) {
                    const std::uint32_t ri = static_cast<std::uint32_t>(rbits & 7ULL);
                    rbits >>= 3;
                    const std::uint32_t xx = bx * 4u + px;
                    if (yy < height && xx < width) {
                        const std::size_t dst_off = row_off + static_cast<std::size_t>(xx) * 4u;
                        const std::uint8_t v = rpal[ri];
                        out_rgba[dst_off + 0u] = v;
                        out_rgba[dst_off + 1u] = v;
                        out_rgba[dst_off + 2u] = v;
                        out_rgba[dst_off + 3u] = 255u;
                    }
                }
            }
        }
    }
    return true;
}

bool StingrayIconLoader::PostProcessToWhiteIconRgba(
    const std::uint8_t* raw_rgba,
    std::uint32_t width,
    std::uint32_t height,
    std::uint32_t dxgi_format,
    std::uint32_t parent_shader_thinhash,
    bool is_backpack_hint,
    DecodedNativeIconRgba& out_icon) noexcept {
    if (!raw_rgba || width == 0u || height == 0u || width > kMaxTextureDim || height > kMaxTextureDim) {
        out_icon = DecodedNativeIconRgba{};
        return false;
    }

    const std::size_t px_count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    std::vector<std::uint8_t> alpha_buf;
    try {
        alpha_buf.resize(px_count, 0u);
    } catch (...) {
        out_icon = DecodedNativeIconRgba{};
        return false;
    }

    // 检查是否存在原生有效 Alpha 通道 (BC3 / RGBA8 且不全为 255)
    std::uint8_t min_a = 255u;
    for (std::size_t i = 0u; i < px_count; ++i) {
        const std::uint8_t a = raw_rgba[i * 4u + 3u];
        if (a < min_a) {
            min_a = a;
        }
    }

    const bool has_alpha_format =
        (dxgi_format == kDxgiBc3Unorm || dxgi_format == kDxgiBc3UnormSrgb ||
         dxgi_format == kDxgiR8G8B8A8Unorm || dxgi_format == kDxgiR8G8B8A8UnormSrgb);

    bool used_max_channel = false;

    if (has_alpha_format && min_a < 255u) {
        for (std::size_t i = 0u; i < px_count; ++i) {
            alpha_buf[i] = raw_rgba[i * 4u + 3u];
        }
    } else if (dxgi_format == kDxgiBc4Unorm) {
        for (std::size_t i = 0u; i < px_count; ++i) {
            alpha_buf[i] = raw_rgba[i * 4u + 0u];
        }
    } else {
        // 不透明 BC1 (或无变化 Alpha 纹理)：区分双通道编码
        //   - 0x3461FF0D (6a3e 背包/战备): R=主体, G=徽章, R&G 互斥 -> max(R, G)
        //   - 0x5F8113D2 (033f 武器/手雷/针剂): R≈G=前景, B=蓝投影 -> min(R, G)
        bool use_max = false;
        if (parent_shader_thinhash == kShaderStratagemIcon) {
            use_max = true;
        } else if (parent_shader_thinhash == kShaderGuiShadowAlpha) {
            use_max = false;
        } else {
            std::uint64_t cnt_r = 0u;
            std::uint64_t cnt_g = 0u;
            std::uint64_t cnt_both = 0u;
            std::uint64_t cnt_either = 0u;
            for (std::size_t i = 0u; i < px_count; ++i) {
                if (raw_rgba[i * 4u + 3u] == 0u) {
                    continue;
                }
                const bool r_hi = raw_rgba[i * 4u + 0u] > 180u;
                const bool g_hi = raw_rgba[i * 4u + 1u] > 180u;
                if (r_hi) ++cnt_r;
                if (g_hi) ++cnt_g;
                if (r_hi && g_hi) ++cnt_both;
                if (r_hi || g_hi) ++cnt_either;
            }
            if (cnt_r > 0u && cnt_g > 0u && cnt_both * 8ULL < cnt_either) {
                use_max = true;
            } else if (is_backpack_hint && (cnt_both == 0u || cnt_both * 8ULL < cnt_either)) {
                // 未知 shader 且调用方显式指明背包/Spottable 槽位时，即使暗色图标未达 180 高亮阈值也尊重 max(R,G)
                use_max = true;
            }
        }

        used_max_channel = use_max;
        for (std::size_t i = 0u; i < px_count; ++i) {
            if (raw_rgba[i * 4u + 3u] == 0u) {
                alpha_buf[i] = 0u;
                continue;
            }
            const std::uint8_t r = raw_rgba[i * 4u + 0u];
            const std::uint8_t g = raw_rgba[i * 4u + 1u];
            alpha_buf[i] = use_max ? (std::max)(r, g) : (std::min)(r, g);
        }
    }

    // 对齐 tools_generate_minimal_assets.py 透明边缘与灰雾去底规则：
    //   仅当四角像素均 > 0 且最大值 < 64 时认定存在全画幅均匀灰雾 (如 G-4 毒气雷 24、CQC-72 工兵铲 32)，
    //   抬高 floor = max(16, c_hi + 8) 并线性拉伸；
    //   否则保持 floor = 8 原样输出并用 alpha > 12 计算紧包围盒，绝不误裁 K-2 飞刀触边刀尖！
    const std::uint32_t c00 = alpha_buf[0u];
    const std::uint32_t c10 = alpha_buf[width - 1u];
    const std::uint32_t c01 = alpha_buf[static_cast<std::size_t>(height - 1u) * width];
    const std::uint32_t c11 = alpha_buf[static_cast<std::size_t>(height - 1u) * width + (width - 1u)];
    const std::uint32_t c_lo = (std::min)((std::min)(c00, c10), (std::min)(c01, c11));
    const std::uint32_t c_hi = (std::max)((std::max)(c00, c10), (std::max)(c01, c11));
    const bool has_uniform_haze = (c_lo > 0u && c_hi < 64u);

    std::uint32_t min_x = width;
    std::uint32_t min_y = height;
    std::uint32_t max_x = 0u;
    std::uint32_t max_y = 0u;
    bool any_visible = false;

    if (has_uniform_haze) {
        const std::uint32_t floor_val = (std::max)(16u, c_hi + 8u);
        const std::uint32_t denom = 255u - floor_val;
        for (std::uint32_t y = 0u; y < height; ++y) {
            const std::size_t row = static_cast<std::size_t>(y) * width;
            for (std::uint32_t x = 0u; x < width; ++x) {
                const std::uint32_t a = alpha_buf[row + x];
                std::uint8_t out_a = 0u;
                if (a > floor_val) {
                    const std::uint32_t stretched = ((a - floor_val) * 255u + denom / 2u) / denom;
                    out_a = static_cast<std::uint8_t>((std::min)(255u, stretched));
                }
                alpha_buf[row + x] = out_a;
                if (out_a > 12u) {
                    if (x < min_x) min_x = x;
                    if (x > max_x) max_x = x;
                    if (y < min_y) min_y = y;
                    if (y > max_y) max_y = y;
                    any_visible = true;
                }
            }
        }
    } else {
        constexpr std::uint32_t kNoHazeFloor = 8u;
        for (std::uint32_t y = 0u; y < height; ++y) {
            const std::size_t row = static_cast<std::size_t>(y) * width;
            for (std::uint32_t x = 0u; x < width; ++x) {
                const std::uint32_t a = alpha_buf[row + x];
                const std::uint8_t out_a = (a <= kNoHazeFloor) ? 0u : static_cast<std::uint8_t>(a);
                alpha_buf[row + x] = out_a;
                if (out_a > 12u) {
                    if (x < min_x) min_x = x;
                    if (x > max_x) max_x = x;
                    if (y < min_y) min_y = y;
                    if (y > max_y) max_y = y;
                    any_visible = true;
                }
            }
        }
    }

    if (!any_visible) {
        out_icon = DecodedNativeIconRgba{};
        return false;
    }

    // 先写入局部 temp 再移动提交，防止 raw_rgba 指向 out_icon.rgba.data() 时产生悬空读
    const std::uint32_t crop_w = max_x - min_x + 1u;
    const std::uint32_t crop_h = max_y - min_y + 1u;
    DecodedNativeIconRgba temp{};
    try {
        temp.rgba.resize(static_cast<std::size_t>(crop_w) * static_cast<std::size_t>(crop_h) * 4u);
    } catch (...) {
        out_icon = DecodedNativeIconRgba{};
        return false;
    }

    for (std::uint32_t y = 0u; y < crop_h; ++y) {
        const std::size_t src_row = static_cast<std::size_t>(min_y + y) * width + min_x;
        const std::size_t dst_row = static_cast<std::size_t>(y) * crop_w * 4u;
        for (std::uint32_t x = 0u; x < crop_w; ++x) {
            const std::size_t o = dst_row + static_cast<std::size_t>(x) * 4u;
            temp.rgba[o + 0u] = 255u;
            temp.rgba[o + 1u] = 255u;
            temp.rgba[o + 2u] = 255u;
            temp.rgba[o + 3u] = alpha_buf[src_row + x];
        }
    }

    temp.width = crop_w;
    temp.height = crop_h;
    temp.used_max_channel = used_max_channel;
    out_icon = std::move(temp);
    return true;
}

} // namespace icefeather::render
