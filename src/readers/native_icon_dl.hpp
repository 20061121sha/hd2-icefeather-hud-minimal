#pragma once
#ifndef ICEFEATHER_READERS_NATIVE_ICON_DL_HPP_
#define ICEFEATHER_READERS_NATIVE_ICON_DL_HPP_

// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: src/readers/native_icon_dl.hpp
// 职责:
//   1. 纯只读解析 Helldivers 2 双 DL 静态图标映射表：
//        - 表 A: EncyclopediaEntryComponentData (主/副/支援武器与投掷物轮廓)
//        - 表 B: SpottableComponentData         (全部背包/配套弹药包/掉落标独立图标)
//   2. 跨版本唯一 AOB 扫描 + x64 指令自解码 (ResolveNativeIconDlSpecs)：
//        - 首选扫描 0x016B2163 统一调用点唯一 29B AOB，一石二鸟定位两张表查找函数；
//        - 备用三路 SelfPanel 唯一 AOB (Throw / Weapon / Backpack) 自动接管；
//        - 对被调函数体解码 entity_root_rva、dl_ptr_offset、BucketCount、
//          ArrayOffset 及 RecordStride（同时支持 imul 立即数与 MSVC lea 强度削减求值）；
//        - 严格 1-hit 唯一性与边界断言，单测/非 PE/异常情况下 100% 优雅回退
//          Build b26568081 实证默认基线常量，绝不崩溃。
//   3. O(1) 纯只读开放寻址查找 + 256 槽定长 POD 缓存（零堆分配、零 libwinpthread）：
//        - ResolveWeaponOrThrowableNativeIcon: 优先 Encyclopedia(+0x30)，为 0 退 Spottable(+0x38)
//        - ResolveBackpackNativeIcon:          优先 Spottable(+0x38)，规避通用占位图 0x16B157CC1F15AF35
// 安全红线:
//   100% 内存访问经由 src/core/safe_mem.hpp，零裸指针解引用、零动态分配、零写入游戏内存。
// ============================================================================

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

#if __has_include("core/safe_mem.hpp")
#include "core/safe_mem.hpp"
#elif __has_include("../core/safe_mem.hpp")
#include "../core/safe_mem.hpp"
#else
#error "native_icon_dl.hpp 需要将 src/core/safe_mem.hpp 加入头文件搜索路径 (-Isrc)"
#endif

namespace icefeather {

// ============================================================================
// 1. 数据结构与 Build b26568081 实证基线常量
// ============================================================================

// EncyclopediaEntryComponentData +0x30 中全部 24+ 个背包共用的通用占位图哈希
// (mapicon_backpack_generic)，背包解析时绝不能用它覆盖真实独立图标。
inline constexpr std::uint64_t kGenericBackpackIconPlaceholderHash = 0x16B157CC1F15AF35ULL;

struct DlIconTableSpec {
    std::uintptr_t dl_ptr_offset{0u};
    std::uint32_t  bucket_count{0u};
    std::uintptr_t array_offset{0u};
    std::uintptr_t record_stride{0u};
    std::uintptr_t icon_field_off{0u};
    bool           resolved_via_aob{false};
};

struct NativeIconDlSpecs {
    std::uintptr_t  entity_root_rva{0u};
    DlIconTableSpec encyclopedia{};
    DlIconTableSpec spottable{};
};

static_assert(std::is_trivially_copyable_v<DlIconTableSpec>);
static_assert(std::is_standard_layout_v<DlIconTableSpec>);
static_assert(std::is_trivially_copyable_v<NativeIconDlSpecs>);
static_assert(std::is_standard_layout_v<NativeIconDlSpecs>);

// Build b26568081 目标模块默认偏移值
[[nodiscard]] constexpr NativeIconDlSpecs MakeDefaultNativeIconDlSpecs() noexcept {
    return NativeIconDlSpecs{
        0x02CE41B8u,
        DlIconTableSpec{0x00F14190u, 0x546u, 0x5460u, 0x38u, 0x30u, false},
        DlIconTableSpec{0x00F14320u, 0x578u, 0x5780u, 0x48u, 0x38u, false},
    };
}

// 严格合理性断言：校验单张 DL 表参数均在合法工程边界内
[[nodiscard]] constexpr bool IsValidDlIconTableSpec(const DlIconTableSpec& spec) noexcept {
    if (spec.dl_ptr_offset == 0u || spec.dl_ptr_offset > 0x10000000u) {
        return false;
    }
    if (spec.bucket_count < 16u || spec.bucket_count > 65536u) {
        return false;
    }
    if (spec.record_stride < 16u || spec.record_stride > 1024u) {
        return false;
    }
    if (spec.array_offset != static_cast<std::uintptr_t>(spec.bucket_count) * 16u) {
        return false;
    }
    if (spec.icon_field_off < 8u || spec.icon_field_off > spec.record_stride - 8u) {
        return false;
    }
    return true;
}

namespace native_icon_dl_detail {

// ----------------------------------------------------------------------------
// 1.1 基础小端序安全读取与自旋锁（零 libwinpthread 依赖）
// ----------------------------------------------------------------------------

[[nodiscard]] inline std::uint16_t ReadLeU16(const std::uint8_t* p, std::size_t off) noexcept {
    std::uint16_t v = 0u;
    std::memcpy(&v, p + off, sizeof(v));
    return v;
}

[[nodiscard]] inline std::uint32_t ReadLeU32(const std::uint8_t* p, std::size_t off) noexcept {
    std::uint32_t v = 0u;
    std::memcpy(&v, p + off, sizeof(v));
    return v;
}

[[nodiscard]] inline std::int32_t ReadLeS32(const std::uint8_t* p, std::size_t off) noexcept {
    std::int32_t v = 0;
    std::memcpy(&v, p + off, sizeof(v));
    return v;
}

class ScopedAtomicSpinLock {
public:
    explicit ScopedAtomicSpinLock(std::atomic_flag& flag) noexcept : flag_(flag) {
        std::uint32_t spins = 0u;
        while (flag_.test_and_set(std::memory_order_acquire)) {
            ++spins;
            if ((spins & 0x3Fu) == 0u) {
                ::Sleep(0);
            }
        }
    }

    ~ScopedAtomicSpinLock() noexcept {
        flag_.clear(std::memory_order_release);
    }

    ScopedAtomicSpinLock(const ScopedAtomicSpinLock&) = delete;
    ScopedAtomicSpinLock& operator=(const ScopedAtomicSpinLock&) = delete;

private:
    std::atomic_flag& flag_;
};

// ----------------------------------------------------------------------------
// 1.2 安全 PE32+ 头与 .text / .data 节范围解析（全程 SafeReadMemory）
// ----------------------------------------------------------------------------

struct PeRvaRange {
    std::size_t start{0u};
    std::size_t end{0u};
};

struct PeImageLayout {
    std::size_t effective_image_size{0u};
    std::size_t size_of_headers{0u};
    std::size_t text_rva{0u};
    std::size_t text_size{0u};
    PeRvaRange  writable_ranges[8]{};
    std::size_t writable_count{0u};
};

[[nodiscard]] inline bool ParseGamePeLayout(
    std::uintptr_t game_base,
    std::size_t game_image_size,
    PeImageLayout& out_layout) noexcept {
    out_layout = PeImageLayout{};
    if (!safe_mem::IsCanonicalUserAddress(game_base) ||
        !safe_mem::IsReadableRange(game_base, 0x40u)) {
        return false;
    }

    std::uint8_t dos[0x40]{};
    if (!safe_mem::SafeReadMemory(game_base, dos, sizeof(dos))) {
        return false;
    }
    if (ReadLeU16(dos, 0x00u) != 0x5A4Du) { // "MZ"
        return false;
    }

    const std::int32_t e_lfanew = ReadLeS32(dos, 0x3Cu);
    if (e_lfanew < 0x40 || e_lfanew > 0x100000) {
        return false;
    }
    const auto lfanew = static_cast<std::size_t>(e_lfanew);
    if (lfanew > (safe_mem::kMaxCanonicalUserAddr - game_base)) {
        return false;
    }

    // 读取 Signature(4) + FileHeader(20) + OptionalHeader 前 0x58 字节（覆盖 SizeOfHeaders）
    std::uint8_t nt[0x70]{};
    if (!safe_mem::SafeReadMemory(game_base + lfanew, nt, sizeof(nt))) {
        return false;
    }
    if (ReadLeU32(nt, 0x00u) != 0x00004550u || // "PE\0\0"
        ReadLeU16(nt, 0x04u) != 0x8664u ||     // AMD64
        ReadLeU16(nt, 0x18u) != 0x020Bu) {     // PE32+
        return false;
    }

    const std::size_t num_sections = ReadLeU16(nt, 0x06u);
    const std::size_t opt_hdr_size = ReadLeU16(nt, 0x14u);
    const std::size_t size_of_code = ReadLeU32(nt, 0x1Cu);
    const std::size_t base_of_code = ReadLeU32(nt, 0x2Cu);
    const std::size_t pe_img_size  = ReadLeU32(nt, 0x50u);
    const std::size_t hdr_size     = ReadLeU32(nt, 0x54u);

    if (num_sections == 0u || num_sections > 128u ||
        opt_hdr_size < 0x70u || opt_hdr_size > 0x1000u ||
        pe_img_size < 0x2000u || pe_img_size > 0x40000000u ||
        hdr_size == 0u || hdr_size >= pe_img_size) {
        return false;
    }

    const std::size_t eff_size =
        (game_image_size != 0u && game_image_size < pe_img_size) ? game_image_size : pe_img_size;
    if (eff_size < 0x2000u || !safe_mem::IsCanonicalUserRange(game_base, eff_size)) {
        return false;
    }

    out_layout.effective_image_size = eff_size;
    out_layout.size_of_headers      = (hdr_size < eff_size) ? hdr_size : 0x400u;

    const std::size_t sec_table_rva = lfanew + 0x18u + opt_hdr_size;
    bool found_named_text = false;

    for (std::size_t i = 0u; i < num_sections; ++i) {
        const std::size_t sec_rva = sec_table_rva + i * 40u;
        if (sec_rva + 40u > eff_size) {
            break;
        }
        std::uint8_t sec[40]{};
        if (!safe_mem::SafeReadMemory(game_base + sec_rva, sec, sizeof(sec))) {
            break;
        }

        const std::size_t   vsz = ReadLeU32(sec, 0x08u);
        const std::size_t   va  = ReadLeU32(sec, 0x0Cu);
        const std::size_t   rsz = ReadLeU32(sec, 0x10u);
        const std::uint32_t ch  = ReadLeU32(sec, 0x24u);

        if (va == 0u || va >= eff_size) {
            continue;
        }
        const std::size_t raw_span = (vsz != 0u) ? vsz : rsz;
        if (raw_span == 0u) {
            continue;
        }
        const std::size_t span = (raw_span <= (eff_size - va)) ? raw_span : (eff_size - va);

        constexpr std::uint32_t kScnMemExecute   = 0x20000000u;
        constexpr std::uint32_t kScnMemWrite     = 0x80000000u;
        constexpr std::uint32_t kScnDiscardable  = 0x02000000u;

        const bool is_named_text =
            (sec[0] == '.' && sec[1] == 't' && sec[2] == 'e' &&
             sec[3] == 'x' && sec[4] == 't' && sec[5] == '\0');

        if ((ch & kScnDiscardable) == 0u) {
            if (is_named_text) {
                out_layout.text_rva  = va;
                out_layout.text_size = span;
                found_named_text     = true;
            } else if (!found_named_text && out_layout.text_size == 0u &&
                       (ch & kScnMemExecute) != 0u) {
                out_layout.text_rva  = va;
                out_layout.text_size = span;
            }

            if ((ch & kScnMemWrite) != 0u && (ch & kScnMemExecute) == 0u &&
                out_layout.writable_count < 8u) {
                out_layout.writable_ranges[out_layout.writable_count++] = PeRvaRange{va, va + span};
            }
        }
    }

    if (out_layout.text_size == 0u && base_of_code != 0u && base_of_code < eff_size &&
        size_of_code != 0u) {
        out_layout.text_rva  = base_of_code;
        out_layout.text_size = (size_of_code <= (eff_size - base_of_code))
            ? size_of_code
            : (eff_size - base_of_code);
    }

    return out_layout.text_rva >= 0x200u &&
           out_layout.text_size >= 64u &&
           out_layout.text_rva + out_layout.text_size <= out_layout.effective_image_size;
}

[[nodiscard]] inline bool IsValidEntityRootRva(
    const PeImageLayout& layout,
    std::uintptr_t rva) noexcept {
    if (rva < layout.size_of_headers || (rva & 7u) != 0u) {
        return false;
    }
    if (rva > layout.effective_image_size ||
        layout.effective_image_size - rva < sizeof(std::uintptr_t)) {
        return false;
    }
    if (layout.writable_count > 0u) {
        for (std::size_t i = 0u; i < layout.writable_count; ++i) {
            const auto& seg = layout.writable_ranges[i];
            if (rva >= seg.start && (rva + sizeof(std::uintptr_t)) <= seg.end) {
                return true;
            }
        }
        return false;
    }
    // 极简合成 PE 无独立可写节时：至少保证不落入 .text 代码节内部
    return rva < layout.text_rva || rva >= (layout.text_rva + layout.text_size);
}

// ----------------------------------------------------------------------------
// 1.3 四路唯一特征模式定义（对应 Build b26568081）
// ----------------------------------------------------------------------------

// 掩码约定: 0xFF 精确匹配，0x00 通配 (??)
// (1) 主 AOB: 0x016B2163 统一解析站点 (29B)
//     49 8B 0C 24 E8 ?? ?? ?? ?? 48 85 C0 74 ?? 48 83 78 38 00 74 ?? 44 8B 48 40 48 8B 50 38
inline constexpr std::uint8_t kAobUnifiedBytes[29] = {
    0x49, 0x8B, 0x0C, 0x24, 0xE8, 0x00, 0x00, 0x00, 0x00,
    0x48, 0x85, 0xC0, 0x74, 0x00,
    0x48, 0x83, 0x78, 0x38, 0x00, 0x74, 0x00,
    0x44, 0x8B, 0x48, 0x40,
    0x48, 0x8B, 0x50, 0x38,
};
inline constexpr std::uint8_t kAobUnifiedMask[29] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF,
};

// (2) 备用 AOB 1: SelfPanel_Throw @ 0x0169BC2F (44B)
//     48 8B 49 08 E8 ?? ?? ?? ?? 48 8B F0 48 85 C0 74 ?? 48 8B 0D ?? ?? ?? ??
//     48 8B 51 28 48 8B 48 30 4C 8B 82 D8 00 00 00 BA 7E B8 A8 3A
inline constexpr std::uint8_t kAobThrowBytes[44] = {
    0x48, 0x8B, 0x49, 0x08, 0xE8, 0x00, 0x00, 0x00, 0x00,
    0x48, 0x8B, 0xF0, 0x48, 0x85, 0xC0, 0x74, 0x00,
    0x48, 0x8B, 0x0D, 0x00, 0x00, 0x00, 0x00,
    0x48, 0x8B, 0x51, 0x28,
    0x48, 0x8B, 0x48, 0x30,
    0x4C, 0x8B, 0x82, 0xD8, 0x00, 0x00, 0x00,
    0xBA, 0x7E, 0xB8, 0xA8, 0x3A,
};
inline constexpr std::uint8_t kAobThrowMask[44] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00,
    0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
};

// (3) 备用 AOB 2: SelfPanel_Weapon @ 0x0169BDEE (58B)
//     49 8B 0B E8 ?? ?? ?? ?? 49 8B 0B 48 8B F0 E8 ?? ?? ?? ?? 4C 8B E0 48 85 F6
//     0F 84 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ?? 48 8B 51 28 48 8B 4E 30
//     4C 8B 82 D8 00 00 00 BA 7E B8 A8 3A
inline constexpr std::uint8_t kAobWeaponBytes[58] = {
    0x49, 0x8B, 0x0B, 0xE8, 0x00, 0x00, 0x00, 0x00,
    0x49, 0x8B, 0x0B, 0x48, 0x8B, 0xF0, 0xE8, 0x00, 0x00, 0x00, 0x00,
    0x4C, 0x8B, 0xE0, 0x48, 0x85, 0xF6,
    0x0F, 0x84, 0x00, 0x00, 0x00, 0x00,
    0x48, 0x8B, 0x0D, 0x00, 0x00, 0x00, 0x00,
    0x48, 0x8B, 0x51, 0x28,
    0x48, 0x8B, 0x4E, 0x30,
    0x4C, 0x8B, 0x82, 0xD8, 0x00, 0x00, 0x00,
    0xBA, 0x7E, 0xB8, 0xA8, 0x3A,
};
inline constexpr std::uint8_t kAobWeaponMask[58] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
};

// (4) 备用 AOB 3: SelfPanel_Backpack @ 0x0169BCE6 (40B)
//     49 8B 0E E8 ?? ?? ?? ?? 4C 8B E0 48 85 C0 0F 84 ?? ?? ?? ??
//     4C 8B 48 38 4D 85 C9 0F 84 ?? ?? ?? ?? 49 8D B5 ?? ?? 00 00
inline constexpr std::uint8_t kAobBackpackBytes[40] = {
    0x49, 0x8B, 0x0E, 0xE8, 0x00, 0x00, 0x00, 0x00,
    0x4C, 0x8B, 0xE0, 0x48, 0x85, 0xC0,
    0x0F, 0x84, 0x00, 0x00, 0x00, 0x00,
    0x4C, 0x8B, 0x48, 0x38,
    0x4D, 0x85, 0xC9,
    0x0F, 0x84, 0x00, 0x00, 0x00, 0x00,
    0x49, 0x8D, 0xB5, 0x00, 0x00, 0x00, 0x00,
};
inline constexpr std::uint8_t kAobBackpackMask[40] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0x00, 0x00, 0xFF, 0xFF,
};

inline constexpr std::size_t kMaxAobLen = 58u;

[[nodiscard]] inline bool MatchMaskedAob(
    const std::uint8_t* data,
    const std::uint8_t* pat,
    const std::uint8_t* mask,
    std::size_t len) noexcept {
    // 前 3 字节已由快速分发器验证，从索引 3 开始比对
    for (std::size_t i = 3u; i < len; ++i) {
        if ((data[i] & mask[i]) != pat[i]) {
            return false;
        }
    }
    return true;
}

struct AobMatchState {
    std::size_t   first_rva{0u};
    std::uint32_t count{0u};

    void record(std::size_t rva) noexcept {
        if (count == 0u) {
            first_rva = rva;
        }
        if (count < 2u) {
            ++count;
        }
    }
};

struct AobScanResults {
    AobMatchState unified{};
    AobMatchState sp_throw{};
    AobMatchState sp_weapon{};
    AobMatchState sp_backpack{};
};

inline void ScanWindowForAobs(
    const std::uint8_t* window,
    std::size_t valid_len,
    std::size_t scan_limit,
    std::size_t window_base_rva,
    AobScanResults& results) noexcept {
    for (std::size_t i = 0u; i < scan_limit; ++i) {
        // 4 条模式全部满足 b1 == 0x8B 且 b0 in {0x48, 0x49}，单次分支过滤 99.7%+ 字节
        if (i + 3u > valid_len) {
            break;
        }
        if (window[i + 1u] != 0x8Bu) {
            continue;
        }
        const std::uint8_t b0 = window[i];
        const std::uint8_t b2 = window[i + 2u];
        if (b0 == 0x49u) {
            if (b2 == 0x0Cu && (i + sizeof(kAobUnifiedBytes) <= valid_len) &&
                MatchMaskedAob(window + i, kAobUnifiedBytes, kAobUnifiedMask, sizeof(kAobUnifiedBytes))) {
                results.unified.record(window_base_rva + i);
            } else if (b2 == 0x0Bu && (i + sizeof(kAobWeaponBytes) <= valid_len) &&
                       MatchMaskedAob(window + i, kAobWeaponBytes, kAobWeaponMask, sizeof(kAobWeaponBytes))) {
                results.sp_weapon.record(window_base_rva + i);
            } else if (b2 == 0x0Eu && (i + sizeof(kAobBackpackBytes) <= valid_len) &&
                       MatchMaskedAob(window + i, kAobBackpackBytes, kAobBackpackMask, sizeof(kAobBackpackBytes))) {
                results.sp_backpack.record(window_base_rva + i);
            }
        } else if (b0 == 0x48u && b2 == 0x49u &&
                   (i + sizeof(kAobThrowBytes) <= valid_len) &&
                   MatchMaskedAob(window + i, kAobThrowBytes, kAobThrowMask, sizeof(kAobThrowBytes))) {
            results.sp_throw.record(window_base_rva + i);
        }
    }
}

// 全程使用 SafeReadMemory 分块扫描 .text（零堆分配；遇页尾空洞优雅退回 4KB 页级读取）
inline void ScanTextSectionForAobs(
    std::uintptr_t game_base,
    const PeImageLayout& layout,
    AobScanResults& results) noexcept {
    constexpr std::size_t kChunkBytes = 16384u;
    constexpr std::size_t kCarryCap   = kMaxAobLen - 1u;

    std::uint8_t buf[kCarryCap + kChunkBytes]{};
    std::size_t  carry           = 0u;
    std::size_t  window_base_rva = layout.text_rva;
    std::size_t  offset          = 0u;

    auto feed_segment = [&](std::size_t seg_rva, std::size_t seg_len) noexcept {
        if (seg_len == 0u) {
            return;
        }
        if (carry == 0u) {
            window_base_rva = seg_rva;
        }
        if (!safe_mem::SafeReadMemory(game_base + seg_rva, buf + carry, seg_len)) {
            // 遇到不可读空洞：先刷新已读窗口尾部，再重置 carry 跳过该段
            if (carry >= 29u) {
                ScanWindowForAobs(buf, carry, carry, window_base_rva, results);
            }
            carry = 0u;
            return;
        }

        const std::size_t valid_len = carry + seg_len;
        if (valid_len >= kMaxAobLen) {
            const std::size_t scan_limit = valid_len - kCarryCap;
            ScanWindowForAobs(buf, valid_len, scan_limit, window_base_rva, results);
            std::memmove(buf, buf + scan_limit, kCarryCap);
            window_base_rva += scan_limit;
            carry = kCarryCap;
        } else {
            carry = valid_len;
        }
    };

    safe_mem::ScopedMemoryGuardBatchPin batch_pin{};
    while (offset < layout.text_size) {
        const std::size_t rem     = layout.text_size - offset;
        const std::size_t to_read = (rem < kChunkBytes) ? rem : kChunkBytes;
        const std::size_t seg_rva = layout.text_rva + offset;

        if (carry == 0u) {
            window_base_rva = seg_rva;
        }
        if (safe_mem::SafeReadMemory(game_base + seg_rva, buf + carry, to_read)) {
            const std::size_t valid_len = carry + to_read;
            if (valid_len >= kMaxAobLen) {
                const std::size_t scan_limit = valid_len - kCarryCap;
                ScanWindowForAobs(buf, valid_len, scan_limit, window_base_rva, results);
                std::memmove(buf, buf + scan_limit, kCarryCap);
                window_base_rva += scan_limit;
                carry = kCarryCap;
            } else {
                carry = valid_len;
            }
        } else {
            // 16KB 块含未提交页时，降级按 4KB 页边界逐页安全扫描
            std::size_t sub_off = 0u;
            while (sub_off < to_read) {
                const std::uintptr_t cur_addr = game_base + seg_rva + sub_off;
                const std::size_t    page_rem = 0x1000u - static_cast<std::size_t>(cur_addr & 0xFFFu);
                const std::size_t    step     = ((to_read - sub_off) < page_rem) ? (to_read - sub_off) : page_rem;
                feed_segment(seg_rva + sub_off, step);
                sub_off += step;
            }
        }
        offset += to_read;
    }

    // 刷新最后未扫描的 kCarryCap 尾部（如 29B/40B/44B 模式贴近 .text 末尾时）
    if (carry >= 29u) {
        ScanWindowForAobs(buf, carry, carry, window_base_rva, results);
    }
}

// ----------------------------------------------------------------------------
// 1.4 被调函数体自解码 + x64 地址算术小模拟器 (imul / lea 强度削减通解)
// ----------------------------------------------------------------------------

[[nodiscard]] inline bool DecodeCallRel32(
    const std::uint8_t* code,
    std::size_t call_off,
    std::size_t call_rva,
    const PeImageLayout& layout,
    std::size_t& out_target_rva) noexcept {
    out_target_rva = 0u;
    if (code[call_off] != 0xE8u) {
        return false;
    }
    const std::int32_t rel = ReadLeS32(code, call_off + 1u);
    const std::int64_t dst = static_cast<std::int64_t>(call_rva) + 5 + static_cast<std::int64_t>(rel);
    if (dst < static_cast<std::int64_t>(layout.text_rva)) {
        return false;
    }
    const auto target_u = static_cast<std::size_t>(dst);
    if (target_u + 0x90u > layout.text_rva + layout.text_size) {
        return false;
    }
    out_target_rva = target_u;
    return true;
}

// 对 `8B 48 08` (mov ecx, [rax+8]) 之后至 `C3` (ret) 的地址计算指令序列进行静态求值：
//   输入: rcx = idx, r10 = base_r10
//   输出: rax = base_r10 + ArrayOffset + idx * RecordStride
// 同时兼容：
//   - `48 6B C1 <imm8>` / `48 69 C1 <imm32>` + `48 05 <imm32>` + `49 03 C2`
//   - MSVC 任意 `lea` 强度削减链（如 `0x005067D0`: lea+lea+lea 计算 0x48*idx + 0x5780）
//   - `shl` / `add` / `sub` / `mov` 寄存器算术组合
[[nodiscard]] inline bool EmulateTailRecordAddress(
    const std::uint8_t* tail,
    std::size_t tail_len,
    std::uint64_t idx,
    std::uint64_t base_r10,
    std::uint64_t& out_rax) noexcept {
    out_rax = 0ULL;
    std::uint64_t regs[16]{};
    regs[1]  = idx;      // RCX = record_index
    regs[10] = base_r10; // R10 = table_base

    std::size_t ip = 0u;
    for (std::size_t step = 0u; step < 16u && ip < tail_len; ++step) {
        std::uint8_t op = tail[ip++];
        if (op == 0xC3u) { // RET
            out_rax = regs[0];
            return true;
        }
        if (op == 0x90u) { // NOP
            continue;
        }

        std::uint8_t rex = 0u;
        if ((op & 0xF0u) == 0x40u) {
            rex = op;
            if (ip >= tail_len) {
                return false;
            }
            op = tail[ip++];
        }

        const bool         rex_w = (rex & 0x08u) != 0u;
        const std::uint8_t rex_r = (rex & 0x04u) ? 8u : 0u;
        const std::uint8_t rex_x = (rex & 0x02u) ? 8u : 0u;
        const std::uint8_t rex_b = (rex & 0x01u) ? 8u : 0u;

        // ADD RAX, imm32 (48 05 <imm32>)
        if (op == 0x05u) {
            if (!rex_w || ip + 4u > tail_len) {
                return false;
            }
            const auto imm = static_cast<std::int64_t>(ReadLeS32(tail, ip));
            ip += 4u;
            regs[0] += static_cast<std::uint64_t>(imm);
            continue;
        }

        // 其余指令均需 ModRM 字节
        if (ip >= tail_len) {
            return false;
        }
        const std::uint8_t modrm  = tail[ip++];
        const std::uint8_t mod    = (modrm >> 6u) & 3u;
        const std::uint8_t reg_f  = (modrm >> 3u) & 7u;
        const std::uint8_t rm_low = modrm & 7u;

        // LEA r64, [mem] (48..4F 8D ...)
        if (op == 0x8Du) {
            if (!rex_w || mod == 3u) {
                return false;
            }
            const std::uint8_t dst = static_cast<std::uint8_t>(reg_f | rex_r);
            std::uint64_t      ea  = 0ULL;
            bool               need_disp32 = false;

            if (rm_low == 4u) { // SIB
                if (ip >= tail_len) {
                    return false;
                }
                const std::uint8_t sib       = tail[ip++];
                const std::uint8_t scale_sh  = (sib >> 6u) & 3u;
                const std::uint8_t index_low = (sib >> 3u) & 7u;
                const std::uint8_t base_low  = sib & 7u;
                const std::uint8_t index_reg = static_cast<std::uint8_t>(index_low | rex_x);
                const std::uint8_t base_reg  = static_cast<std::uint8_t>(base_low | rex_b);

                if (mod == 0u && base_low == 5u) {
                    need_disp32 = true;
                } else {
                    ea += regs[base_reg];
                }
                if (index_reg != 4u) { // index==RSP 表示无变址；R12(12) 合法
                    ea += regs[index_reg] << scale_sh;
                }
            } else {
                if (mod == 0u && rm_low == 5u) {
                    return false; // RIP-rel 非记录地址算术
                }
                const std::uint8_t base_reg = static_cast<std::uint8_t>(rm_low | rex_b);
                ea += regs[base_reg];
            }

            if (mod == 1u) {
                if (ip >= tail_len) {
                    return false;
                }
                const auto disp8 = static_cast<std::int64_t>(static_cast<std::int8_t>(tail[ip++]));
                ea += static_cast<std::uint64_t>(disp8);
            } else if (mod == 2u || need_disp32) {
                if (ip + 4u > tail_len) {
                    return false;
                }
                const auto disp32 = static_cast<std::int64_t>(ReadLeS32(tail, ip));
                ip += 4u;
                ea += static_cast<std::uint64_t>(disp32);
            }

            regs[dst] = ea;
            continue;
        }

        // 以下均为寄存器到寄存器 (mod == 3) 算术指令
        if (mod != 3u) {
            return false;
        }
        const std::uint8_t reg_full = static_cast<std::uint8_t>(reg_f | rex_r);
        const std::uint8_t rm_full  = static_cast<std::uint8_t>(rm_low | rex_b);

        if (op == 0x6Bu) { // IMUL r64, r64, imm8
            if (!rex_w || ip >= tail_len) {
                return false;
            }
            const auto imm = static_cast<std::int64_t>(static_cast<std::int8_t>(tail[ip++]));
            regs[reg_full] = regs[rm_full] * static_cast<std::uint64_t>(imm);
            continue;
        }
        if (op == 0x69u) { // IMUL r64, r64, imm32
            if (!rex_w || ip + 4u > tail_len) {
                return false;
            }
            const auto imm = static_cast<std::int64_t>(ReadLeS32(tail, ip));
            ip += 4u;
            regs[reg_full] = regs[rm_full] * static_cast<std::uint64_t>(imm);
            continue;
        }
        if (op == 0x83u && (reg_f == 0u || reg_f == 5u)) { // ADD/SUB r64, imm8
            if (!rex_w || ip >= tail_len) {
                return false;
            }
            const auto imm = static_cast<std::int64_t>(static_cast<std::int8_t>(tail[ip++]));
            if (reg_f == 0u) {
                regs[rm_full] += static_cast<std::uint64_t>(imm);
            } else {
                regs[rm_full] -= static_cast<std::uint64_t>(imm);
            }
            continue;
        }
        if (op == 0x81u && (reg_f == 0u || reg_f == 5u)) { // ADD/SUB r64, imm32
            if (!rex_w || ip + 4u > tail_len) {
                return false;
            }
            const auto imm = static_cast<std::int64_t>(ReadLeS32(tail, ip));
            ip += 4u;
            if (reg_f == 0u) {
                regs[rm_full] += static_cast<std::uint64_t>(imm);
            } else {
                regs[rm_full] -= static_cast<std::uint64_t>(imm);
            }
            continue;
        }
        if (op == 0x03u) { // ADD r64, r64
            if (!rex_w) {
                return false;
            }
            regs[reg_full] += regs[rm_full];
            continue;
        }
        if (op == 0x01u) { // ADD r/m64, r64
            if (!rex_w) {
                return false;
            }
            regs[rm_full] += regs[reg_full];
            continue;
        }
        if (op == 0x2Bu) { // SUB r64, r64
            if (!rex_w) {
                return false;
            }
            regs[reg_full] -= regs[rm_full];
            continue;
        }
        if (op == 0x29u) { // SUB r/m64, r64
            if (!rex_w) {
                return false;
            }
            regs[rm_full] -= regs[reg_full];
            continue;
        }
        if (op == 0xC1u && reg_f == 4u) { // SHL r64, imm8
            if (!rex_w || ip >= tail_len) {
                return false;
            }
            const std::uint8_t sh = tail[ip++] & 63u;
            regs[rm_full] <<= sh;
            continue;
        }
        if (op == 0x8Bu) { // MOV r64/r32, r64/r32
            regs[reg_full] = rex_w ? regs[rm_full] : static_cast<std::uint32_t>(regs[rm_full]);
            continue;
        }
        if (op == 0x89u) { // MOV r/m64/r32, r64/r32
            regs[rm_full] = rex_w ? regs[reg_full] : static_cast<std::uint32_t>(regs[reg_full]);
            continue;
        }

        // 未识别指令，保守中止
        return false;
    }

    return false;
}

[[nodiscard]] inline bool DecodeDlLookupFunction(
    std::uintptr_t game_base,
    const PeImageLayout& layout,
    std::size_t fn_rva,
    std::uintptr_t icon_field_off,
    std::uintptr_t& out_entity_root_rva,
    DlIconTableSpec& out_spec) noexcept {
    out_entity_root_rva = 0u;
    out_spec            = DlIconTableSpec{};

    if (fn_rva < layout.text_rva || fn_rva + 0xA0u > layout.text_rva + layout.text_size) {
        return false;
    }

    std::uint8_t fn[0xA0]{};
    if (!safe_mem::SafeReadMemory(game_base + fn_rva, fn, sizeof(fn))) {
        return false;
    }

    // 1. 解码 entity_root_rva: fn + 0x05 处 `48 8B 05 <disp32>` (mov rax, [rip+disp32])
    //    兼容前导 jz 由 2B 变为 6B 的微小偏移浮动（优先命中 +0x05）
    std::size_t root_insn_off = 0xFFu;
    if (fn[0x05u] == 0x48u && fn[0x06u] == 0x8Bu && fn[0x07u] == 0x05u) {
        root_insn_off = 0x05u;
    } else {
        for (std::size_t p = 0x00u; p <= 0x10u; ++p) {
            if (fn[p] == 0x48u && fn[p + 1u] == 0x8Bu && fn[p + 2u] == 0x05u) {
                root_insn_off = p;
                break;
            }
        }
    }
    if (root_insn_off == 0xFFu) {
        return false;
    }
    const std::int32_t root_disp = ReadLeS32(fn, root_insn_off + 3u);
    const std::int64_t root_rva_s =
        static_cast<std::int64_t>(fn_rva + root_insn_off + 7u) + static_cast<std::int64_t>(root_disp);
    if (root_rva_s <= 0) {
        return false;
    }
    const auto entity_root_rva = static_cast<std::uintptr_t>(root_rva_s);
    if (!IsValidEntityRootRva(layout, entity_root_rva)) {
        return false;
    }

    // 2. 解码 dl_ptr_offset: fn + 0x0F 处 `4C 8B 90 <disp32>` (mov r10, [rax+disp32])
    std::size_t dl_insn_off = 0xFFu;
    if (fn[0x0Fu] == 0x4Cu && fn[0x10u] == 0x8Bu && fn[0x11u] == 0x90u) {
        dl_insn_off = 0x0Fu;
    } else {
        for (std::size_t p = root_insn_off + 7u; p <= root_insn_off + 18u && p + 7u <= sizeof(fn); ++p) {
            if (fn[p] == 0x4Cu && fn[p + 1u] == 0x8Bu && fn[p + 2u] == 0x90u) {
                dl_insn_off = p;
                break;
            }
        }
    }
    if (dl_insn_off == 0xFFu) {
        return false;
    }
    const std::uint32_t dl_ptr_offset = ReadLeU32(fn, dl_insn_off + 3u);

    // 3. 扫 `69 C2 <imm32>` (imul eax, edx, BucketCount) 并用 `3D <BucketCount-1>` 双重校验
    std::uint32_t bucket_count = 0u;
    bool          bucket_verified = false;
    for (std::size_t p = 0x18u; p + 6u <= 0x44u; ++p) {
        if (fn[p] != 0x69u || fn[p + 1u] != 0xC2u) {
            continue;
        }
        const std::uint32_t cand = ReadLeU32(fn, p + 2u);
        if (cand < 16u || cand > 65536u) {
            continue;
        }
        const std::uint32_t expected_last = cand - 1u;
        for (std::size_t q = 0x48u; q + 5u <= 0x80u; ++q) {
            if (fn[q] == 0x3Du && ReadLeU32(fn, q + 1u) == expected_last) {
                bucket_count    = cand;
                bucket_verified = true;
                break;
            }
        }
        if (bucket_verified) {
            break;
        }
    }
    if (!bucket_verified) {
        return false;
    }

    // 4. 定位 `8B 48 08` (mov ecx, [rax+8])，对其后至 C3 的地址算术序列求值 f(0)/f(1)/f(2) 与基址校验
    std::size_t tail_off = 0xFFu;
    for (std::size_t p = 0x6Cu; p + 4u <= 0x90u; ++p) {
        if (fn[p] == 0x8Bu && fn[p + 1u] == 0x48u && fn[p + 2u] == 0x08u) {
            tail_off = p + 3u;
            break;
        }
    }
    if (tail_off == 0xFFu || tail_off >= sizeof(fn)) {
        return false;
    }

    constexpr std::uint64_t kProbeBase = 0x0000000100000000ULL;
    std::uint64_t f0 = 0ULL;
    std::uint64_t f1 = 0ULL;
    std::uint64_t f2 = 0ULL;
    std::uint64_t fb = 0ULL;
    const std::size_t tail_len = sizeof(fn) - tail_off;

    if (!EmulateTailRecordAddress(fn + tail_off, tail_len, 0ULL, 0ULL, f0) ||
        !EmulateTailRecordAddress(fn + tail_off, tail_len, 1ULL, 0ULL, f1) ||
        !EmulateTailRecordAddress(fn + tail_off, tail_len, 2ULL, 0ULL, f2) ||
        !EmulateTailRecordAddress(fn + tail_off, tail_len, 0ULL, kProbeBase, fb)) {
        return false;
    }
    if (f1 <= f0 || f2 <= f1 || (f1 - f0) != (f2 - f1) || (fb - f0) != kProbeBase) {
        return false;
    }

    DlIconTableSpec cand_spec{};
    cand_spec.dl_ptr_offset    = static_cast<std::uintptr_t>(dl_ptr_offset);
    cand_spec.bucket_count     = bucket_count;
    cand_spec.array_offset     = static_cast<std::uintptr_t>(f0);
    cand_spec.record_stride    = static_cast<std::uintptr_t>(f1 - f0);
    cand_spec.icon_field_off   = icon_field_off;
    cand_spec.resolved_via_aob = true;

    if (!IsValidDlIconTableSpec(cand_spec)) {
        return false;
    }

    out_entity_root_rva = entity_root_rva;
    out_spec            = cand_spec;
    return true;
}

// ----------------------------------------------------------------------------
// 1.5 DL 开放寻址 16B 哈希桶与 256 槽定长 POD 缓存
// ----------------------------------------------------------------------------

struct DlHashBucket16 {
    std::uint64_t key_hash{0ULL};
    std::uint32_t record_index{0u};
    std::uint32_t reserved{0u};
};
static_assert(sizeof(DlHashBucket16) == 16u);
static_assert(std::is_trivially_copyable_v<DlHashBucket16>);

[[nodiscard]] inline std::uint64_t LookupDlRecordIconHashEx(
    std::uintptr_t entity_root,
    const DlIconTableSpec& spec,
    std::uint64_t item_hash,
    bool& out_clean_read) noexcept {
    out_clean_read = false;
    if (item_hash == 0ULL ||
        !safe_mem::IsCanonicalUserAddress(entity_root) ||
        !IsValidDlIconTableSpec(spec)) {
        return 0ULL;
    }
    if (spec.dl_ptr_offset > (safe_mem::kMaxCanonicalUserAddr - entity_root)) {
        return 0ULL;
    }

    std::uintptr_t table_base = 0u;
    if (!safe_mem::SafeReadPtr(entity_root + spec.dl_ptr_offset, table_base)) {
        return 0ULL;
    }

    const std::uint32_t bucket_count = spec.bucket_count;
    const std::uint32_t start_slot =
        static_cast<std::uint32_t>(item_hash % static_cast<std::uint64_t>(bucket_count));
    const std::uint32_t max_steps = (bucket_count < 256u) ? bucket_count : 256u;

    for (std::uint32_t step = 0u; step < max_steps; ++step) {
        const std::uint32_t slot = (start_slot + step) % bucket_count;
        const std::size_t   bucket_off =
            static_cast<std::size_t>(slot) * sizeof(DlHashBucket16);
        if (bucket_off > (safe_mem::kMaxCanonicalUserAddr - table_base)) {
            return 0ULL;
        }

        DlHashBucket16 entry{};
        if (!safe_mem::SafeRead(table_base + bucket_off, entry)) {
            return 0ULL;
        }
        if (entry.key_hash == 0ULL) {
            out_clean_read = true;
            return 0ULL;
        }
        if (entry.key_hash == item_hash) {
            if (entry.record_index > 65536u) {
                return 0ULL;
            }
            const std::uint64_t rec_off_u64 =
                static_cast<std::uint64_t>(spec.array_offset) +
                static_cast<std::uint64_t>(entry.record_index) *
                    static_cast<std::uint64_t>(spec.record_stride) +
                static_cast<std::uint64_t>(spec.icon_field_off);
            if (rec_off_u64 > static_cast<std::uint64_t>(safe_mem::kMaxCanonicalUserAddr - table_base)) {
                return 0ULL;
            }
            std::uint64_t icon_hash = 0ULL;
            if (!safe_mem::SafeRead(table_base + static_cast<std::uintptr_t>(rec_off_u64), icon_hash)) {
                return 0ULL;
            }
            out_clean_read = true;
            return icon_hash;
        }
    }

    out_clean_read = true;
    return 0ULL;
}

[[nodiscard]] inline std::uint64_t SplitMix64(std::uint64_t x) noexcept {
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30u)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27u)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31u);
}

[[nodiscard]] inline std::uint64_t ComputeLookupContextTag(
    std::uintptr_t entity_root,
    const NativeIconDlSpecs& specs) noexcept {
    std::uint64_t h = SplitMix64(static_cast<std::uint64_t>(entity_root));
    auto mix = [&](std::uint64_t v) noexcept {
        h ^= SplitMix64(v + 0x517CC1B727220A95ULL);
        h = (h << 13u) | (h >> 51u);
    };
    mix(static_cast<std::uint64_t>(specs.encyclopedia.dl_ptr_offset));
    mix(static_cast<std::uint64_t>(specs.encyclopedia.bucket_count));
    mix(static_cast<std::uint64_t>(specs.encyclopedia.array_offset));
    mix(static_cast<std::uint64_t>(specs.encyclopedia.record_stride));
    mix(static_cast<std::uint64_t>(specs.encyclopedia.icon_field_off));
    mix(static_cast<std::uint64_t>(specs.spottable.dl_ptr_offset));
    mix(static_cast<std::uint64_t>(specs.spottable.bucket_count));
    mix(static_cast<std::uint64_t>(specs.spottable.array_offset));
    mix(static_cast<std::uint64_t>(specs.spottable.record_stride));
    mix(static_cast<std::uint64_t>(specs.spottable.icon_field_off));
    return (h == 0ULL) ? 1ULL : h;
}

struct NativeIconCacheSlot {
    std::uint64_t item_hash{0ULL};
    std::uint64_t icon_hash{0ULL};
    std::uint8_t  mode{0u};   // 0 = weapon/throwable, 1 = backpack
    std::uint8_t  used{0u};   // 0 = 空槽, 1 = 已占用
    std::uint8_t  pad[6]{};
};
static_assert(sizeof(NativeIconCacheSlot) == 24u);
static_assert(std::is_trivially_copyable_v<NativeIconCacheSlot>);

struct NativeIconLookupCacheState {
    static constexpr std::size_t   kCapacity     = 256u;
    static constexpr std::size_t   kMask         = kCapacity - 1u;
    static constexpr std::uint32_t kMaxLoadCount = 192u; // <= 75% 装载率，确保 O(1) 短探针链
    static constexpr std::size_t   kMaxProbe     = 24u;

    std::atomic_flag    lock{};
    std::uint64_t       context_tag{0ULL};
    std::uint32_t       used_count{0u};
    NativeIconCacheSlot slots[kCapacity]{};
};

inline NativeIconLookupCacheState& GetLookupCache() noexcept {
    static NativeIconLookupCacheState s_cache{};
    return s_cache;
}

struct SpecsCacheState {
    std::atomic_flag  lock{};
    std::uintptr_t    game_base{0u};
    std::size_t       game_image_size{0u};
    bool              valid{false};
    NativeIconDlSpecs specs{MakeDefaultNativeIconDlSpecs()};
};

inline SpecsCacheState& GetSpecsCache() noexcept {
    static SpecsCacheState s_specs_cache{};
    return s_specs_cache;
}

[[nodiscard]] inline bool CacheFind(
    std::uint64_t context_tag,
    std::uint64_t item_hash,
    std::uint8_t mode,
    std::uint64_t& out_icon_hash) noexcept {
    auto& cache = GetLookupCache();
    ScopedAtomicSpinLock guard(cache.lock);
    if (cache.context_tag != context_tag) {
        return false;
    }

    const std::uint64_t mix_key = item_hash ^ (mode ? 0xA5A5A5A55A5A5A5AULL : 0ULL);
    const std::size_t   start   = static_cast<std::size_t>(SplitMix64(mix_key)) & NativeIconLookupCacheState::kMask;

    for (std::size_t step = 0u; step < NativeIconLookupCacheState::kMaxProbe; ++step) {
        const auto& slot = cache.slots[(start + step) & NativeIconLookupCacheState::kMask];
        if (slot.used == 0u) {
            return false;
        }
        if (slot.item_hash == item_hash && slot.mode == mode) {
            out_icon_hash = slot.icon_hash;
            return true;
        }
    }
    return false;
}

inline void CacheStore(
    std::uint64_t context_tag,
    std::uint64_t item_hash,
    std::uint8_t mode,
    std::uint64_t icon_hash) noexcept {
    auto& cache = GetLookupCache();
    ScopedAtomicSpinLock guard(cache.lock);

    if (cache.context_tag != context_tag ||
        cache.used_count >= NativeIconLookupCacheState::kMaxLoadCount) {
        std::memset(cache.slots, 0, sizeof(cache.slots));
        cache.used_count  = 0u;
        cache.context_tag = context_tag;
    }

    const std::uint64_t mix_key = item_hash ^ (mode ? 0xA5A5A5A55A5A5A5AULL : 0ULL);
    const std::size_t   start   = static_cast<std::size_t>(SplitMix64(mix_key)) & NativeIconLookupCacheState::kMask;

    for (std::size_t step = 0u; step < NativeIconLookupCacheState::kMaxProbe; ++step) {
        auto& slot = cache.slots[(start + step) & NativeIconLookupCacheState::kMask];
        if (slot.used == 0u) {
            slot.item_hash = item_hash;
            slot.icon_hash = icon_hash;
            slot.mode      = mode;
            slot.used      = 1u;
            ++cache.used_count;
            return;
        }
        if (slot.item_hash == item_hash && slot.mode == mode) {
            slot.icon_hash = icon_hash;
            return;
        }
    }
}

} // namespace native_icon_dl_detail

// ============================================================================
// 2. 跨版本唯一 AOB 扫描与指令自解码入口
// ============================================================================

[[nodiscard]] inline NativeIconDlSpecs ResolveNativeIconDlSpecs(
    std::uintptr_t game_base,
    std::size_t game_image_size = 0u) noexcept {
    NativeIconDlSpecs result = MakeDefaultNativeIconDlSpecs();

    native_icon_dl_detail::PeImageLayout layout{};
    if (!native_icon_dl_detail::ParseGamePeLayout(game_base, game_image_size, layout)) {
        return result;
    }

    native_icon_dl_detail::AobScanResults hits{};
    native_icon_dl_detail::ScanTextSectionForAobs(game_base, layout, hits);

    bool            encyc_ok   = false;
    bool            spot_ok    = false;
    std::uintptr_t  encyc_root = 0u;
    std::uintptr_t  spot_root  = 0u;
    DlIconTableSpec encyc_spec{};
    DlIconTableSpec spot_spec{};

    // 路径 1: 首选 0x016B2163 唯一 29B AOB（严格 1 命中，同时定位 Spottable + Encyclopedia）
    if (hits.unified.count == 1u) {
        const std::size_t site_rva = hits.unified.first_rva;
        if (site_rva + 0x60u <= layout.text_rva + layout.text_size) {
            std::uint8_t site[0x60]{};
            if (safe_mem::SafeReadMemory(game_base + site_rva, site, sizeof(site))) {
                // Spottable: +0x04 E8 rel32, +0x11 / +0x1C 验证 icon_field_off
                std::size_t spot_fn_rva = 0u;
                if (site[0x11u] == site[0x1Cu] &&
                    native_icon_dl_detail::DecodeCallRel32(site, 0x04u, site_rva + 0x04u, layout, spot_fn_rva)) {
                    spot_ok = native_icon_dl_detail::DecodeDlLookupFunction(
                        game_base, layout, spot_fn_rva, site[0x11u], spot_root, spot_spec);
                }

                // Encyclopedia: 在 +0x20..+0x48 内扫 `49 8B 0C 24 E8 rel32` + `48 83 78 <off> 00`
                for (std::size_t j = 0x20u; j <= 0x48u && (j + 0x13u) <= sizeof(site); ++j) {
                    if (site[j] == 0x49u && site[j + 1u] == 0x8Bu &&
                        site[j + 2u] == 0x0Cu && site[j + 3u] == 0x24u &&
                        site[j + 4u] == 0xE8u &&
                        site[j + 9u] == 0x48u && site[j + 10u] == 0x85u &&
                        site[j + 11u] == 0xC0u && site[j + 12u] == 0x74u &&
                        site[j + 14u] == 0x48u && site[j + 15u] == 0x83u &&
                        site[j + 16u] == 0x78u && site[j + 18u] == 0x00u) {
                        std::size_t encyc_fn_rva = 0u;
                        if (native_icon_dl_detail::DecodeCallRel32(
                                site, j + 4u, site_rva + j + 4u, layout, encyc_fn_rva)) {
                            encyc_ok = native_icon_dl_detail::DecodeDlLookupFunction(
                                game_base, layout, encyc_fn_rva, site[j + 17u], encyc_root, encyc_spec);
                            if (encyc_ok) {
                                break;
                            }
                        }
                    }
                }
            }
        }
    }

    // 路径 2: 若 Encyclopedia 未由主 AOB 成功解码，依次尝试 SelfPanel_Throw / SelfPanel_Weapon 唯一 AOB
    if (!encyc_ok && hits.sp_throw.count == 1u) {
        std::uint8_t site[sizeof(native_icon_dl_detail::kAobThrowBytes)]{};
        const std::size_t site_rva = hits.sp_throw.first_rva;
        if (safe_mem::SafeReadMemory(game_base + site_rva, site, sizeof(site))) {
            std::size_t fn_rva = 0u;
            if (native_icon_dl_detail::DecodeCallRel32(site, 0x04u, site_rva + 0x04u, layout, fn_rva)) {
                encyc_ok = native_icon_dl_detail::DecodeDlLookupFunction(
                    game_base, layout, fn_rva, site[0x1Fu], encyc_root, encyc_spec);
            }
        }
    }
    if (!encyc_ok && hits.sp_weapon.count == 1u) {
        std::uint8_t site[sizeof(native_icon_dl_detail::kAobWeaponBytes)]{};
        const std::size_t site_rva = hits.sp_weapon.first_rva;
        if (safe_mem::SafeReadMemory(game_base + site_rva, site, sizeof(site))) {
            std::size_t fn_rva = 0u;
            if (native_icon_dl_detail::DecodeCallRel32(site, 0x03u, site_rva + 0x03u, layout, fn_rva)) {
                encyc_ok = native_icon_dl_detail::DecodeDlLookupFunction(
                    game_base, layout, fn_rva, site[0x2Du], encyc_root, encyc_spec);
            }
        }
    }

    // 路径 3: 若 Spottable 未由主 AOB 成功解码，尝试 SelfPanel_Backpack 唯一 AOB
    if (!spot_ok && hits.sp_backpack.count == 1u) {
        std::uint8_t site[sizeof(native_icon_dl_detail::kAobBackpackBytes)]{};
        const std::size_t site_rva = hits.sp_backpack.first_rva;
        if (safe_mem::SafeReadMemory(game_base + site_rva, site, sizeof(site))) {
            std::size_t fn_rva = 0u;
            if (native_icon_dl_detail::DecodeCallRel32(site, 0x03u, site_rva + 0x03u, layout, fn_rva)) {
                spot_ok = native_icon_dl_detail::DecodeDlLookupFunction(
                    game_base, layout, fn_rva, site[0x17u], spot_root, spot_spec);
            }
        }
    }

    // 双表交叉校验：两张表均挂载于同一 entity_root；若矛盾则全部丢弃回退默认值
    if (encyc_ok && spot_ok) {
        if (encyc_root != spot_root) {
            return result;
        }
        result.entity_root_rva = encyc_root;
        result.encyclopedia    = encyc_spec;
        result.spottable       = spot_spec;
        return result;
    }

    if (encyc_ok) {
        result.entity_root_rva = encyc_root;
        result.encyclopedia    = encyc_spec;
    } else if (spot_ok) {
        result.entity_root_rva = spot_root;
        result.spottable       = spot_spec;
    }
    return result;
}

// 进程内惰性缓存版解析器（按 game_base 缓存一次 AOB 扫描结果，避免逐帧扫描 .text）
[[nodiscard]] inline NativeIconDlSpecs GetOrResolveNativeIconDlSpecs(
    std::uintptr_t game_base,
    std::size_t game_image_size = 0u) noexcept {
    if (!safe_mem::IsCanonicalUserAddress(game_base)) {
        return MakeDefaultNativeIconDlSpecs();
    }

    auto& state = native_icon_dl_detail::GetSpecsCache();
    {
        native_icon_dl_detail::ScopedAtomicSpinLock guard(state.lock);
        if (state.valid &&
            state.game_base == game_base &&
            state.game_image_size == game_image_size) {
            return state.specs;
        }
    }

    // AOB 扫描耗时操作放在锁外执行，避免阻塞其他线程
    const NativeIconDlSpecs resolved = ResolveNativeIconDlSpecs(game_base, game_image_size);
    {
        native_icon_dl_detail::ScopedAtomicSpinLock guard(state.lock);
        state.game_base       = game_base;
        state.game_image_size = game_image_size;
        state.specs           = resolved;
        state.valid           = true;
    }
    return resolved;
}

// ============================================================================
// 3. 纯只读 O(1) 双表查找与 256 槽定长 POD 缓存查询接口
// ============================================================================

[[nodiscard]] inline std::uint64_t LookupDlRecordIconHash(
    std::uintptr_t entity_root,
    const DlIconTableSpec& spec,
    std::uint64_t item_hash) noexcept {
    bool clean_read = false;
    return native_icon_dl_detail::LookupDlRecordIconHashEx(entity_root, spec, item_hash, clean_read);
}

// 主/副/支援武器 & 投掷物：优先查 EncyclopediaEntry (+0x30)，为 0 时再退 Spottable (+0x38)
[[nodiscard]] inline std::uint64_t ResolveWeaponOrThrowableNativeIcon(
    std::uintptr_t entity_root,
    std::uint64_t item_hash,
    const NativeIconDlSpecs& specs) noexcept {
    if (item_hash == 0ULL || !safe_mem::IsCanonicalUserAddress(entity_root)) {
        return 0ULL;
    }

    const std::uint64_t ctx_tag =
        native_icon_dl_detail::ComputeLookupContextTag(entity_root, specs);
    std::uint64_t cached = 0ULL;
    if (native_icon_dl_detail::CacheFind(ctx_tag, item_hash, 0u, cached)) {
        return cached;
    }

    bool encyc_clean = false;
    std::uint64_t icon_hash = native_icon_dl_detail::LookupDlRecordIconHashEx(
        entity_root, specs.encyclopedia, item_hash, encyc_clean);

    bool spot_clean = true;
    if (icon_hash == 0ULL) {
        spot_clean = false;
        icon_hash  = native_icon_dl_detail::LookupDlRecordIconHashEx(
            entity_root, specs.spottable, item_hash, spot_clean);
    }

    // 命中非零值或双表均干净读完确认无条目时写入 256 槽缓存；瞬态读失败绝不污染缓存
    if (icon_hash != 0ULL || (encyc_clean && spot_clean)) {
        native_icon_dl_detail::CacheStore(ctx_tag, item_hash, 0u, icon_hash);
    }
    return icon_hash;
}

// 背包 & 配套弹药包：必须优先查 Spottable (+0x38)；仅当为 0 且 Encyclopedia(+0x30) 非通用占位图时再回退
[[nodiscard]] inline std::uint64_t ResolveBackpackNativeIcon(
    std::uintptr_t entity_root,
    std::uint64_t item_hash,
    const NativeIconDlSpecs& specs) noexcept {
    if (item_hash == 0ULL || !safe_mem::IsCanonicalUserAddress(entity_root)) {
        return 0ULL;
    }

    const std::uint64_t ctx_tag =
        native_icon_dl_detail::ComputeLookupContextTag(entity_root, specs);
    std::uint64_t cached = 0ULL;
    if (native_icon_dl_detail::CacheFind(ctx_tag, item_hash, 1u, cached)) {
        return cached;
    }

    bool spot_clean = false;
    std::uint64_t icon_hash = native_icon_dl_detail::LookupDlRecordIconHashEx(
        entity_root, specs.spottable, item_hash, spot_clean);

    bool encyc_clean = true;
    if (icon_hash == 0ULL) {
        encyc_clean = false;
        const std::uint64_t encyc_hash = native_icon_dl_detail::LookupDlRecordIconHashEx(
            entity_root, specs.encyclopedia, item_hash, encyc_clean);
        if (encyc_hash != 0ULL && encyc_hash != kGenericBackpackIconPlaceholderHash) {
            icon_hash = encyc_hash;
        }
    }

    if (icon_hash != 0ULL || (spot_clean && encyc_clean)) {
        native_icon_dl_detail::CacheStore(ctx_tag, item_hash, 1u, icon_hash);
    }
    return icon_hash;
}

// 清空进程内 256 槽图标缓存与惰性 AOB 规格缓存（供热重载与单元测试调用）
inline void ResetNativeIconDlCache() noexcept {
    {
        auto& cache = native_icon_dl_detail::GetLookupCache();
        native_icon_dl_detail::ScopedAtomicSpinLock guard(cache.lock);
        std::memset(cache.slots, 0, sizeof(cache.slots));
        cache.context_tag = 0ULL;
        cache.used_count  = 0u;
    }
    {
        auto& state = native_icon_dl_detail::GetSpecsCache();
        native_icon_dl_detail::ScopedAtomicSpinLock guard(state.lock);
        state.game_base       = 0u;
        state.game_image_size = 0u;
        state.valid           = false;
        state.specs           = MakeDefaultNativeIconDlSpecs();
    }
}

// 命名空间别名导出，同时支持 icefeather::* 与 icefeather::native_icon_dl::* 调用风格
namespace native_icon_dl {
using icefeather::DlIconTableSpec;
using icefeather::GetOrResolveNativeIconDlSpecs;
using icefeather::IsValidDlIconTableSpec;
using icefeather::kGenericBackpackIconPlaceholderHash;
using icefeather::LookupDlRecordIconHash;
using icefeather::MakeDefaultNativeIconDlSpecs;
using icefeather::NativeIconDlSpecs;
using icefeather::ResetNativeIconDlCache;
using icefeather::ResolveBackpackNativeIcon;
using icefeather::ResolveNativeIconDlSpecs;
using icefeather::ResolveWeaponOrThrowableNativeIcon;
} // namespace native_icon_dl

} // namespace icefeather

#endif // ICEFEATHER_READERS_NATIVE_ICON_DL_HPP_
