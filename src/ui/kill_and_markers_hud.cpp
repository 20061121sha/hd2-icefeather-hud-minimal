// ============================================================================
// 冰羽绫纱整合包 无背景极简透明版 (C++20 原生极速 Build b26568081)
// 文件: src/ui/kill_and_markers_hud.cpp
// 职责:
//   无背景极简透明版击杀统计面板、重甲 10 杀播报、MVP 横幅与空弹雷达实现：
//     1. 击杀主面板纯黑 <-> 全透明背景滑条 (`cfg.bg_opacity` 0%..100%，默认 0%)：
//        - `op01 > 0.001f` 时线性渲染纯黑底 (`Alpha = round(255 * op01)`) 与微弱中性细轮廓线 (`Alpha = round(38 * op01)`)；
//        - `op01 <= 0.001f` (默认 0%) 时完全不绘制面板黑底与外框，仅保留带高对比四向暗影文字、
//          P1~P4 细 2px 玩家标识色条（随 `tx_base` 淡入淡出）与分割线；
//        - 完整保留顶部 10s 锁定双 MVP 栏、四统计列、多列敌种击杀明细矩阵及完整双语词典。
//     2. 极简透明重甲 10 杀播报与结算 10 秒 MVP 横幅（移除立绘面部裁剪与华丽外框；背景随
//        `op01 * env_alpha` 从 0% 完全无框透明悬浮到 100% 纯黑不透明底，0% 时仅保留紧凑居中带暗影文字
//        与随 `tx_base` 控制透明度的左侧细金条）。
//     3. 原生 Tab 小地图红标与 3D 掉落/空弹装备标记全面迁移至 `native_icons_atlas_1024/mip1/mip2`、
//        `IsNativeIconsZoneAUsable`、`NativeIcons1024Static/Dynamic`、`box1024` 与 `1024.0f` UV 分母，
//        兼顾 AMW-20 尖峰/弹药包、Zone B 40 槽动态热载与 `equipment_atlas_1024`/离线微网格兜底。
//
// 渲染线程铁律:
//   - 全程零堆内存分配（无 std::string / std::vector / ostringstream / malloc / new）。
//   - RAII 作用域严格守护 PushClipRect / PopClipRect 与 PushTextureID / PopTextureID。
//   - 全量数值经有限性校验与安全视口钳制，彻底杜绝除零、NaN / Inf 顶点及 UTF-8 截断乱码。
// ============================================================================

#include "kill_and_markers_hud.hpp"

#if __has_include("third_party/imgui/imgui_internal.h")
#include "third_party/imgui/imgui_internal.h"
#elif __has_include(<imgui_internal.h>)
#include <imgui_internal.h>
#else
#error "无法找到 Dear ImGui 内部头文件 imgui_internal.h"
#endif

#if __has_include("render/hud_draw_helpers.hpp")
#include "render/hud_draw_helpers.hpp"
#elif __has_include("../render/hud_draw_helpers.hpp")
#include "../render/hud_draw_helpers.hpp"
#else
#error "无法找到 render/hud_draw_helpers.hpp"
#endif

#if __has_include("render/embedded_hud_textures.hpp")
#include "render/embedded_hud_textures.hpp"
#define IF_KILL_HUD_HAS_EMBEDDED_TEXTURES 1
#elif __has_include("../render/embedded_hud_textures.hpp")
#include "../render/embedded_hud_textures.hpp"
#define IF_KILL_HUD_HAS_EMBEDDED_TEXTURES 1
#else
#define IF_KILL_HUD_HAS_EMBEDDED_TEXTURES 0
#endif

#if __has_include("render/d3d12_tex_manager.hpp")
#include "render/d3d12_tex_manager.hpp"
#define IF_KILL_HUD_HAS_TEX_MANAGER 1
#elif __has_include("../render/d3d12_tex_manager.hpp")
#include "../render/d3d12_tex_manager.hpp"
#define IF_KILL_HUD_HAS_TEX_MANAGER 1
#else
#define IF_KILL_HUD_HAS_TEX_MANAGER 0
#endif

#if __has_include("core/entity_catalog.hpp")
#include "core/entity_catalog.hpp"
#define IF_KILL_HUD_HAS_CATALOG 1
#else
#define IF_KILL_HUD_HAS_CATALOG 0
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace icefeather {
namespace {

// ============================================================================
// 一、基础数学、有限性防御与零堆分配 UTF-8 栈字符串工具
// ============================================================================

constexpr float kCoordMin = -8192.0f;
constexpr float kCoordMax = 16384.0f;

[[nodiscard]] inline float SanitizeFloat(float v, float fallback = 0.0f) noexcept {
    return std::isfinite(v) ? v : fallback;
}

[[nodiscard]] inline float ClampFloat(float v, float lo, float hi) noexcept {
    if (!std::isfinite(v)) return lo;
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

[[nodiscard]] inline ImVec2 SafePt(float x, float y) noexcept {
    return ImVec2(
        ClampFloat(x, kCoordMin, kCoordMax),
        ClampFloat(y, kCoordMin, kCoordMax));
}

[[nodiscard]] inline std::uint8_t FloatAlphaToU8(float alpha01) noexcept {
    const float clamped = ClampFloat(alpha01, 0.0f, 1.0f);
    return static_cast<std::uint8_t>(clamped * 255.0f + 0.5f);
}

[[nodiscard]] inline ImU32 MakeCol(std::uint8_t r, std::uint8_t g, std::uint8_t b, float alpha01) noexcept {
    return IM_COL32(r, g, b, FloatAlphaToU8(alpha01));
}

[[nodiscard]] inline ImU32 MakeColU8(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) noexcept {
    return IM_COL32(r, g, b, a);
}

[[nodiscard]] inline ImU32 ModulateColAlpha(ImU32 col, float alpha_mul) noexcept {
    const float m = ClampFloat(alpha_mul, 0.0f, 1.0f);
    const std::uint32_t a = (col >> IM_COL32_A_SHIFT) & 0xFFu;
    const std::uint32_t na = static_cast<std::uint32_t>(static_cast<float>(a) * m + 0.5f);
    return (col & ~IM_COL32_A_MASK) | ((na > 255u ? 255u : na) << IM_COL32_A_SHIFT);
}

// 应用原版 src_02_kill.lua L4689..4695 & L4934..4958 的 text_opacity (50%..150%) 提亮增益
[[nodiscard]] inline ImU32 MakeTextGainCol(
    std::uint8_t base_r,
    std::uint8_t base_g,
    std::uint8_t base_b,
    std::uint8_t txa,
    float txgain) noexcept {
    const auto r = static_cast<std::uint8_t>(std::min(255.0f, std::floor(static_cast<float>(base_r) * txgain + 0.5f)));
    const auto g = static_cast<std::uint8_t>(std::min(255.0f, std::floor(static_cast<float>(base_g) * txgain + 0.5f)));
    const auto b = static_cast<std::uint8_t>(std::min(255.0f, std::floor(static_cast<float>(base_b) * txgain + 0.5f)));
    return IM_COL32(r, g, b, txa);
}

// 兼容读取百分比字段与归一化派生字段（防止单测仅改其一时不同步）
[[nodiscard]] inline float ResolveKillScale(const KillHudSettings& k) noexcept {
    if (std::isfinite(k.scale_pct) && std::fabs(k.scale_pct - 100.0f) > 0.05f) {
        return ClampFloat(k.scale_pct * 0.01f, 0.50f, 2.00f);
    }
    if (std::isfinite(k.scale) && std::fabs(k.scale - 1.0f) > 0.001f) {
        return ClampFloat(k.scale, 0.50f, 2.00f);
    }
    return ClampFloat(k.scale_pct * 0.01f, 0.50f, 2.00f);
}

[[nodiscard]] inline float ResolveKillBgOpacityPct(const KillHudSettings& k) noexcept {
    if (std::isfinite(k.opacity_pct) && std::fabs(k.opacity_pct) > 0.05f) {
        return ClampFloat(k.opacity_pct, 0.0f, 100.0f);
    }
    if (std::isfinite(k.bg_opacity) && std::fabs(k.bg_opacity) > 0.001f) {
        return ClampFloat(k.bg_opacity * 100.0f, 0.0f, 100.0f);
    }
    return 0.0f;
}

[[nodiscard]] inline float ResolveKillTextOpacityPct(const KillHudSettings& k) noexcept {
    if (std::isfinite(k.text_opacity_pct) && std::fabs(k.text_opacity_pct - 100.0f) > 0.05f) {
        return ClampFloat(k.text_opacity_pct, 0.0f, 150.0f);
    }
    if (std::isfinite(k.text_opacity) && std::fabs(k.text_opacity - 1.0f) > 0.001f) {
        return ClampFloat(k.text_opacity * 100.0f, 0.0f, 150.0f);
    }
    return std::isfinite(k.text_opacity_pct) ? ClampFloat(k.text_opacity_pct, 0.0f, 150.0f) : 100.0f;
}

// 兼顾 16:9 / 16:10 / 21:9 及低高分辨率 (1280x800 ~ 4K) 的统一画布比例基准
[[nodiscard]] inline float ComputeCanvasScale(float viewport_w, float viewport_h) noexcept {
    const float sx = SanitizeFloat(viewport_w, 1920.0f) / 1920.0f;
    const float sy = SanitizeFloat(viewport_h, 1080.0f) / 1080.0f;
    return ClampFloat(std::min(sx, sy), 0.50f, 3.50f);
}

// 计算高对比黑色描边字影不透明度：默认 text_opacity=100% 即稳固保底 >= 215；0% 时同步归零！
[[nodiscard]] inline std::uint8_t ComputeKillTextShadowAlpha(float txop_pct) noexcept {
    const float clamped = ClampFloat(txop_pct, 0.0f, 150.0f);
    if (clamped <= 0.1f) {
        return 0u;
    }
    const float sh = (clamped < 50.0f)
                         ? (150.0f * (clamped / 50.0f))
                         : ((clamped <= 100.0f)
                                ? (150.0f + 65.0f * ClampFloat((clamped - 50.0f) / 50.0f, 0.0f, 1.0f))
                                : (215.0f + 38.0f * ClampFloat((clamped - 100.0f) / 50.0f, 0.0f, 1.0f)));
    return static_cast<std::uint8_t>(std::clamp(std::floor(sh + 0.5f), 0.0f, 255.0f));
}

[[nodiscard]] inline bool IsKillPanelActive(const Settings& s, const WorldHudFrameSnapshot& snap) noexcept {
    return s.master.enabled && s.master.mod_kill && s.kill.enabled && !snap.kill_hud_hidden_by_key &&
           ResolveKillTextOpacityPct(s.kill) > 0.1f;
}

[[nodiscard]] inline bool IsEmpty3DOverlayActive(const Settings& s) noexcept {
    return s.master.enabled && s.master.mod_empty && s.empty.screen_marker_enabled &&
           (s.empty.enabled || s.empty.show_teammate_empty || s.empty.show_all_own_gear);
}

[[nodiscard]] inline bool IsNativeMinimapOverlayReady(
    const Settings& s,
    const WorldHudFrameSnapshot& snap) noexcept {
    return config::IsEmptyModuleActive(s) &&
           s.empty.minimap_enabled &&
           snap.minimap_view.hud_visible &&
           snap.minimap_view.ready &&
           snap.minimap_view.map_open &&
           snap.minimap_view.matrix_valid;
}

// 顶点索引容量安全守卫（同时兼容 sizeof(ImDrawIdx)==4、ImDrawListFlags_AllowVtxOffset 与防无符号回绕）
[[nodiscard]] inline bool CanAppendVerticesSafe(const ImDrawList* dl, int add_vtx_count) noexcept {
    if (dl == nullptr || add_vtx_count <= 0) return false;
    const auto add_u = static_cast<unsigned int>(add_vtx_count);
    if constexpr (sizeof(ImDrawIdx) >= 4u) {
        constexpr unsigned int kMaxSafe32BitIdx = 0x3FFFFFFFu;
        return dl->_VtxCurrentIdx <= kMaxSafe32BitIdx &&
               add_u <= (kMaxSafe32BitIdx - dl->_VtxCurrentIdx);
    } else {
        constexpr unsigned int kMaxSafe16BitIdx = 65472u;
        if ((dl->Flags & ImDrawListFlags_AllowVtxOffset) != 0) {
            return add_u <= kMaxSafe16BitIdx;
        }
        return dl->_VtxCurrentIdx <= kMaxSafe16BitIdx &&
               add_u <= (kMaxSafe16BitIdx - dl->_VtxCurrentIdx);
    }
}

// RAII 裁剪矩形守卫
class LocalClipGuard {
public:
    LocalClipGuard(ImDrawList* dl, float x0, float y0, float x1, float y1, bool intersect = true) noexcept
        : dl_(dl) {
        if (dl_ != nullptr && std::isfinite(x0) && std::isfinite(y0) &&
            std::isfinite(x1) && std::isfinite(y1)) {
            const float cx0 = ClampFloat(x0, kCoordMin, kCoordMax);
            const float cy0 = ClampFloat(y0, kCoordMin, kCoordMax);
            const float cx1 = ClampFloat(x1, kCoordMin, kCoordMax);
            const float cy1 = ClampFloat(y1, kCoordMin, kCoordMax);
            if (cx1 > cx0 + 0.5f && cy1 > cy0 + 0.5f) {
                dl_->PushClipRect(ImVec2(cx0, cy0), ImVec2(cx1, cy1), intersect);
                active_ = true;
            }
        }
    }

    ~LocalClipGuard() noexcept {
        if (active_ && dl_ != nullptr) {
            dl_->PopClipRect();
        }
    }

    LocalClipGuard(const LocalClipGuard&) = delete;
    LocalClipGuard& operator=(const LocalClipGuard&) = delete;

    [[nodiscard]] bool IsActive() const noexcept { return active_; }

private:
    ImDrawList* dl_{nullptr};
    bool        active_{false};
};

// 顶层全视口裁剪隔离守卫：仅当当前栈顶裁剪框并非 [0, 0, vw, vh] 时以 intersect=false 压栈，
// 既确保 Render() 与各独立公开子渲染入口 100% 免疫同进程外置插件残留局部 ClipRect，
// 又在内部嵌套调用时保持零额外栈操作，退出作用域严格 PopClipRect 恢复原始栈深度。
class ScopedViewportClipGuard {
public:
    ScopedViewportClipGuard(ImDrawList* dl, float vw, float vh, bool force_push = false) noexcept
        : dl_(dl) {
        if (dl_ == nullptr || !std::isfinite(vw) || !std::isfinite(vh)) {
            return;
        }
        const float cx1 = ClampFloat(vw, 0.0f, kCoordMax);
        const float cy1 = ClampFloat(vh, 0.0f, kCoordMax);
        if (cx1 <= 0.5f || cy1 <= 0.5f) {
            return;
        }
        if (!force_push && dl_->_ClipRectStack.Size > 0) {
            const ImVec4& top = dl_->_ClipRectStack.back();
            if (std::isfinite(top.x) && std::isfinite(top.y) &&
                std::isfinite(top.z) && std::isfinite(top.w) &&
                std::fabs(top.x) <= 0.5f && std::fabs(top.y) <= 0.5f &&
                std::fabs(top.z - cx1) <= 0.5f && std::fabs(top.w - cy1) <= 0.5f) {
                return;
            }
        }
        dl_->PushClipRect(ImVec2(0.0f, 0.0f), ImVec2(cx1, cy1), false);
        active_ = true;
    }

    ~ScopedViewportClipGuard() noexcept {
        if (active_ && dl_ != nullptr) {
            dl_->PopClipRect();
        }
    }

    ScopedViewportClipGuard(const ScopedViewportClipGuard&) = delete;
    ScopedViewportClipGuard& operator=(const ScopedViewportClipGuard&) = delete;

private:
    ImDrawList* dl_{nullptr};
    bool        active_{false};
};

// 安全计算单个 UTF-8 码点字节长度
[[nodiscard]] inline std::size_t ValidUtf8CharBytes(const char* s, std::size_t avail) noexcept {
    if (avail == 0 || s == nullptr) return 0;
    const auto b0 = static_cast<unsigned char>(s[0]);
    if (b0 == 0u) return 0;
    if (b0 < 0x80u) return 1;
    if (b0 < 0xC2u) return 0;
    if (b0 < 0xE0u) {
        if (avail < 2) return 0;
        const auto b1 = static_cast<unsigned char>(s[1]);
        return ((b1 & 0xC0u) == 0x80u) ? 2 : 0;
    }
    if (b0 < 0xF0u) {
        if (avail < 3) return 0;
        const auto b1 = static_cast<unsigned char>(s[1]);
        const auto b2 = static_cast<unsigned char>(s[2]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return 0;
        if (b0 == 0xE0u && b1 < 0xA0u) return 0;
        if (b0 == 0xEDu && b1 >= 0xA0u) return 0;
        return 3;
    }
    if (b0 <= 0xF4u) {
        if (avail < 4) return 0;
        const auto b1 = static_cast<unsigned char>(s[1]);
        const auto b2 = static_cast<unsigned char>(s[2]);
        const auto b3 = static_cast<unsigned char>(s[3]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return 0;
        if (b0 == 0xF0u && b1 < 0x90u) return 0;
        if (b0 == 0xF4u && b1 >= 0x90u) return 0;
        return 4;
    }
    return 0;
}

// 零堆分配定长栈字符串构建器
template <std::size_t Capacity>
struct StackText {
    static_assert(Capacity >= 8, "StackText 容量至少为 8 字节");

    char        buf[Capacity]{};
    std::size_t len{0};

    constexpr void Clear() noexcept {
        buf[0] = '\0';
        len    = 0;
    }

    void AppendChar(char c) noexcept {
        if (len + 1 < Capacity) {
            buf[len++] = c;
            buf[len]   = '\0';
        }
    }

    void AppendLiteral(const char* lit) noexcept {
        if (!lit) return;
        while (*lit != '\0' && len + 1 < Capacity) {
            buf[len++] = *lit++;
        }
        buf[len] = '\0';
    }

    void AppendUtf8Bounded(
        const char* src,
        std::size_t src_max_bytes,
        std::size_t max_codepoints,
        bool append_ellipsis = true) noexcept {
        if (!src || src_max_bytes == 0 || max_codepoints == 0) return;

        std::size_t pos        = 0;
        std::size_t codepoints = 0;
        bool        truncated  = false;
        const std::size_t reserve_tail = append_ellipsis ? 4u : 1u;

        while (pos < src_max_bytes && src[pos] != '\0') {
            const std::size_t clen = ValidUtf8CharBytes(src + pos, src_max_bytes - pos);
            if (clen == 0) {
                ++pos;
                continue;
            }
            if (codepoints >= max_codepoints || len + clen + reserve_tail > Capacity) {
                truncated = true;
                break;
            }
            for (std::size_t i = 0; i < clen; ++i) {
                buf[len++] = src[pos + i];
            }
            pos += clen;
            ++codepoints;
        }

        if (truncated && append_ellipsis && len + 4 <= Capacity) {
            buf[len++] = static_cast<char>(0xE2);
            buf[len++] = static_cast<char>(0x80);
            buf[len++] = static_cast<char>(0xA6);
        }
        buf[len] = '\0';
    }

    void AppendUInt32(std::uint32_t val) noexcept {
        char tmp[12]{};
        int  n = 0;
        do {
            tmp[n++] = static_cast<char>('0' + (val % 10u));
            val /= 10u;
        } while (val > 0u && n < 11);

        while (n > 0 && len + 1 < Capacity) {
            buf[len++] = tmp[--n];
        }
        buf[len] = '\0';
    }

    void AppendInt32(std::int32_t val) noexcept {
        if (val < 0) {
            AppendChar('-');
            const std::uint32_t u = static_cast<std::uint32_t>(-(static_cast<std::int64_t>(val)));
            AppendUInt32(u);
        } else {
            AppendUInt32(static_cast<std::uint32_t>(val));
        }
    }

    void AppendDistanceMeters(float meters) noexcept {
        const float clean_m = ClampFloat(meters, 0.0f, 9999.0f);
        const auto  rounded = static_cast<std::int32_t>(clean_m + 0.5f);
        AppendInt32(rounded);
        AppendChar('m');
    }

    [[nodiscard]] const char* Begin() const noexcept { return buf; }
    [[nodiscard]] const char* End() const noexcept { return buf + len; }
    [[nodiscard]] bool        Empty() const noexcept { return len == 0; }
};

template <std::size_t DstCap>
inline void CopyUtf8ToFixedArray(char (&dst)[DstCap], const char* src, std::size_t src_max = 256) noexcept {
    StackText<DstCap> tmp{};
    tmp.AppendUtf8Bounded(src, src_max, DstCap - 1, false);
    std::memcpy(dst, tmp.buf, tmp.len + 1);
}

// ============================================================================
// 二、原版 src_02_kill.lua 敌种中英文双语词典（O(log N) 零堆分配二分查询）
// ============================================================================

// 自动提取自原版 src_02_kill.lua 的敌种双语静态只读查找表（按 key 严格升序，O(log N) 二分查找）
struct EnemyHashI18nEntry { std::uint64_t hash; const char* zh; const char* en; };
struct EnemyNameI18nEntry { const char* key; const char* zh; const char* en; };
struct EnemyZhToEnEntry   { const char* zh;  const char* en; };

inline constexpr EnemyHashI18nEntry kEnemyI18nByHash[379] = {
    {0x0002BA767DF856F3ULL, "劫掠者", "Marauder"},
    {0x019544309FAC4508ULL, "", "AX/AR-23 Guard Dog MK2 (Drone)"},
    {0x01FE503DCD17847BULL, "穿梭舰", "Warp Ship Landed"},
    {0x021EAECF4CA267DCULL, "", "SEAF (City)"},
    {0x073270650F859DD0ULL, "", "Dark Fluid Backpack"},
    {0x0736BEE2D6328726ULL, "", "Lumberer Exosuit Flamer"},
    {0x0807D288AD22601BULL, "", "AX/AR-23 Guard Dog (Hellpod)"},
    {0x0883366204E1CCC5ULL, "凝视者", "Gazer"},
    {0x089833D2880D9E06ULL, "机枪奇袭者", "Incendiary MG Raider"},
    {0x08E6FFC2474287BDULL, "崇高监视者", "Overseer MK2"},
    {0x08F6089289C83D22ULL, "", "Patriot Exosuit Gatling"},
    {0x09183066C4EBCE28ULL, "", "SH-51 Directional Shield (Hellpod)"},
    {0x095686275A113614ULL, "尖啸虫巢", "Shrieker Nest"},
    {0x09DFB04B2E578BC3ULL, "火箭奇袭者", "Incendiary Rocket Trooper"},
    {0x09FE0BE51A23396CULL, "激进先锋", "Female Agiator"},
    {0x0A03761D50BA5121ULL, "", "Emancipator Exosuit Autocannon Right MK2"},
    {0x0A60397B7409995EULL, "", "StA-X3 W.A.S.P. Launcher (Hellpod)"},
    {0x0AB7B92B131C228CULL, "爆裂强袭虫", "Rupture Charger"},
    {0x0AC9CDDBE8C64851ULL, "", "B/MD C4 Pack (Hellpod)"},
    {0x0ADC9F9173AD8E1DULL, "无票者", "Voteless Medium"},
    {0x0BD0F9D59048E9D1ULL, "", "Eagle Fast Strike"},
    {0x0C8257D1C0255593ULL, "", "E/GL-21 Grenadier Battlement"},
    {0x0D382AE7FFEA9D45ULL, "闪电尖塔", "Lightning Spire"},
    {0x0DC7A18342B62BECULL, "", "EAT-17 Expendable Anti-Tank (Hellpod)"},
    {0x0E37A0FA0A978620ULL, "", "Extractable Worker Female"},
    {0x0E977C49DB7604F9ULL, "", "E/MG-101 HMG Emplacement"},
    {0x0FD8B759412815DDULL, "", "MG-206 Heavy Machine Gun (Hellpod)"},
    {0x10081ACEF6163EF6ULL, "胆汁武斗虫", "Bile Warrior"},
    {0x111BEED56922BF4CULL, "", "Extractable Worker Male MK4"},
    {0x130574E0FFFE0058ULL, "", "GATER Oilcan"},
    {0x137988CEA16458F7ULL, "巨型碾压者", "Hulk Bruiser"},
    {0x1448D494665D01A0ULL, "凝视者", "Gazer MK2"},
    {0x15031543894C3F3CULL, "孢子喷发者", "Spore Spewer TCS"},
    {0x16023E554FEE830EULL, "湮灭坦克", "Cyborg Tank LMG"},
    {0x16474112801385B6ULL, "湮灭坦克", "TD-220 Bastion MK XVI"},
    {0x17C5D12D8D5DEE2CULL, "", "Lumberer Exosuit Anti Tank Cannon"},
    {0x1897BDD32105D2DCULL, "喷气旅巨型炙炎者", "Hulk Scorcher MK2"},
    {0x1980D92B619FF5FEULL, "", "E/MG-101 HMG Emplacement (Laser)"},
    {0x19E18B46EC55D94AULL, "刺魟", "Stingray"},
    {0x1A7FCDFF98C664B0ULL, "强袭虫", "Charger"},
    {0x1B3BCADABC7EF8D6ULL, "", "Eagle Air Strike Smoke"},
    {0x1B5B9AC4F96B36E5ULL, "政委", "Incendiary Commissar"},
    {0x1C6981CA2FB69508ULL, "移动工厂", "Factory Strider Gatling MK4"},
    {0x1E66EE1F6F7FD00EULL, "巨型抹煞者", "Hulk Obliterator"},
    {0x1F0A91729C0004E0ULL, "孢裂追猎虫", "Spore Burst Hunter"},
    {0x1FA1F596769225C2ULL, "", "Bastion MK XVI Heavy Cannon"},
    {0x20225DEE487C9F5FULL, "", "GL-21 Grenade Launcher (Hellpod)"},
    {0x20AAFC3A504D2E5FULL, "", "EAT-700 Expendable Napalm (Hellpod)"},
    {0x20B9C7734DAEAD65ULL, "证真者", "Veracitor"},
    {0x215CE160A17BE4CDULL, "喷气旅机械统帅", "Jet Brigade Commissar"},
    {0x22CC0ED4CEB9CB68ULL, "构筑者", "Fabricator MK2"},
    {0x23A60681DD4383ECULL, "", "Eagle Strafe Run"},
    {0x24510E7B16B5F7A5ULL, "", "E/MG-101 HMG Emplacement (Railgun)"},
    {0x24ACA2B4D15D2E2FULL, "发电机", "Power Generator"},
    {0x257D805CAA7E10C0ULL, "装甲兵", "Shotgun Trooper"},
    {0x25A2FD037B6ED25CULL, "", "MD-17 Anti-Tank Mine Deployer"},
    {0x27BB558C893383CCULL, "", "Eagle Napalm Airstrike (Shell)"},
    {0x282EB766C1FFA6A1ULL, "炮舰", "Gunship"},
    {0x298C464F7F4261E3ULL, "指挥碉堡", "Command Bunker Wall"},
    {0x299C0D3DFD2F0994ULL, "", "A/GM-17 Gas Mortar Sentry"},
    {0x29AE906EA485A7FAULL, "", "Starwart Defense Wall"},
    {0x2A12104F2853AE16ULL, "火箭奇袭者", "Rocket Raider"},
    {0x2A346BF4552997E2ULL, "侦察步行机", "Scout Strider HMG"},
    {0x2AD2E055DAD21F6EULL, "穿梭舰", "Warp Ship Invasion"},
    {0x2B11C9E4980EC479ULL, "", "E/AT-12 Anti-Tank Emplacement"},
    {0x2C1A7790C435FD67ULL, "机枪阵地", "Automaton LMG Emplacement"},
    {0x2CF3488C4845F8BDULL, "炮塔", "Cannon Turret"},
    {0x2D85BFE3D8717FE5ULL, "", "M-104 Incinerator FRV"},
    {0x2EA01CB1676ACA29ULL, "", "Eagle Airstrike"},
    {0x2F67BF9C4F560C02ULL, "", "GL-52 De-Escalator (Hellpod)"},
    {0x304C3124208291E9ULL, "光能无人机", "Illuminate Drone"},
    {0x30CF04B2EC8C9BD4ULL, "装甲兵", "Scout Raider"},
    {0x30F2DEE2333F227AULL, "移动工厂", "Jammer Factory Strider"},
    {0x31400A6A3003E29CULL, "", "B-1 Supply Pack (Hellpod)"},
    {0x31BAE74D2F064D8DULL, "湮灭坦克", "Annihilator Tank MK2"},
    {0x31C4DD88C1450282ULL, "", "M-105 Stalwart (Hellpod)"},
    {0x32541FC4EC7C9CDCULL, "武斗虫", "Warrior MK3"},
    {0x32C7063B4BCC4208ULL, "", "Emancipator Exosuit Autocannon Left MK2"},
    {0x32CDEADA234FB8DFULL, "喷气旅巨型碾压者", "Jet Brigade Hulk Bruiser"},
    {0x33B3E0CE8D179EECULL, "喷气旅蹂躏者", "Jet Brigade Devastator Backpack"},
    {0x341AF8820251A624ULL, "平民", "Civilian MK5"},
    {0x34DFD23365472E9EULL, "突入者", "Obtruder"},
    {0x353C5D1070126899ULL, "平民", "Civilian MK3"},
    {0x356DE4A7808EF3E3ULL, "", "Vox Engine Gatling Right"},
    {0x35DBF54F016F3624ULL, "", "EXO-55 Breakthrough Exosuit"},
    {0x36390775D61159EBULL, "", "Annihilator Tank Fusion Repeater"},
    {0x36AA99CCE5E60146ULL, "胆汁喷涌虫", "Bile Spewer"},
    {0x37079568DC86E9C6ULL, "", "A/MLS-4X Rocket Sentry"},
    {0x37CDE43876BA26BBULL, "", "A/MG-43 Machine Gun Sentry"},
    {0x390E6B3D2F26BD70ULL, "移动工厂", "Factory Strider Gatling MK2 (Left)"},
    {0x397792815583DA29ULL, "", "Eagle 110MM Rocket Pods"},
    {0x397FB7E4883AF100ULL, "", "Reinforced Scout Strider Rocke Right"},
    {0x3A50B58B0553056AULL, "", "SH-20 Ballistic Shield Backpack (Hellpod)"},
    {0x3AAFBA89B53B0F63ULL, "移动工厂", "Factory Strider Gatling (Right)"},
    {0x3AFF5FD7D5450B99ULL, "巨兽级强袭虫", "Charger Behemoth"},
    {0x3D0E03E2D574E1CAULL, "追猎虫", "Hunter MK2"},
    {0x3E0537D606438FEAULL, "巨型炙炎者", "Hulk Scorcher"},
    {0x3E3A31261A124454ULL, "", "Emancipator Exosuit Autocannon Right MK3"},
    {0x3F8734AEC15B82ADULL, "", "Pelican MK3"},
    {0x4019623142351CB6ULL, "装甲兵", "Trooper MK3"},
    {0x41436D438139F786ULL, "", "AX/FLAM-75 Hot Dog (Hellpod)"},
    {0x4232EE48E2CFD24EULL, "大型构筑者", "Bulk Fabricator"},
    {0x423FF97D57AB04F5ULL, "", "Ground All-Terrain Extraction Rig"},
    {0x426B3DF007BE9F18ULL, "机枪奇袭者", "MG Raider Backpack"},
    {0x44458A2C52B002FBULL, "无票者", "Voteless Heavy"},
    {0x4446E7312B401E69ULL, "扰频电池", "Illuminate Scrambler Battery"},
    {0x453FE22C634EB30FULL, "御门者", "Gatekeeper"},
    {0x46B9E3BE0AE9972EULL, "", "PLAS-45 Epoch (Hellpod)"},
    {0x48C91E42B9F16512ULL, "移动工厂", "Factory Strider Gatling MK3"},
    {0x49674794A165EDA8ULL, "碎裂坦克", "Shredder Tank Fusion Autocannon"},
    {0x4ABCF54464695EFAULL, "平民", "Civilian"},
    {0x4B071633584E4594ULL, "", "AX/FLAM-75 Hot Dog (Drone)"},
    {0x4C7E4680FF843A1BULL, "", "LIFT-182 Warp Pack (Hellpod)"},
    {0x4CF9D9B3F6813F52ULL, "", "ARC-3 Arc Thrower (Hellpod)"},
    {0x4D19A06B81FA744AULL, "平民", "Civilian MK2"},
    {0x4D1C334D294DFA97ULL, "玩家分身", "Player Clone (Avatar)"},
    {0x4E342031A9D5C4F9ULL, "利维坦", "Leviathan Beam Turret"},
    {0x4E97FB073BDC7A4BULL, "武斗虫", "Warrior MK2 (Captive)"},
    {0x4EA134679A235BE0ULL, "", "SEAF MK7"},
    {0x4FB8EB356AC8553EULL, "构筑者", "Fabricator MK4"},
    {0x5052EC6A928CCF1AULL, "", "Supplies (Hellpod)"},
    {0x5158E582FBEB26BDULL, "构筑者", "Fabricator"},
    {0x51A0812E3BCE2D74ULL, "", "A/M-12 Mortar Sentry"},
    {0x51C6132EC1D10E7EULL, "", "Cyborg Tank Gatling"},
    {0x51EEA86BF6997E4EULL, "食腐虫", "Scavenger MK2"},
    {0x52018DEB9AB6827EULL, "士兵", "Jet Brigade Trooper (Crash)"},
    {0x52DCE8A110418742ULL, "", "LIFT-860 Hover Pack (Hellpod)"},
    {0x53D8919D7B8ABD67ULL, "湮灭坦克", "Annihilator Tank"},
    {0x54D86057F5DACFB9ULL, "", "A/AC-8 Autocannon Sentry"},
    {0x54E107DACF6929CBULL, "狂暴者", "Berserker MK2"},
    {0x56070F36CFFFA8A8ULL, "", "A/LAS-98 Laser Sentry"},
    {0x57EED0EAC346CD9DULL, "烈火蹂躏者", "Incendiary Devastator"},
    {0x57F11209295752B5ULL, "", "Pyro Trooper Backpack"},
    {0x57F27CBD5B71B0CBULL, "", "A/G-16 Gatling Sentry MK4"},
    {0x58B2B86C11369241ULL, "燃烧机枪蹂躏者", "Incendiary MG Devastator"},
    {0x5BEEC97F4C7F4AE9ULL, "", "AX/LAS-5 Rover (Drone)"},
    {0x5CA832447445C0BAULL, "追猎虫", "Hunter MK3"},
    {0x5CAF553BA7EA1429ULL, "", "S-11 Speargun (Hellpod)"},
    {0x5D142C3A73EBC634ULL, "铁幕坦克", "Barrager Tank Ballistic Missile"},
    {0x5F41C4DCABE95421ULL, "", "AC-8 Autocannon (Hellpod)"},
    {0x5F9AEAC72B738298ULL, "", "SH-20 Ballistic Shield Backpack MK2"},
    {0x6021E22338333D88ULL, "抚育喷涌虫", "Nursing Spewer"},
    {0x604A794EC45BB820ULL, "崇高监视者", "Elevated Overseer"},
    {0x611BA777783B08A2ULL, "", "Vox Engine Cannon Turret"},
    {0x61353DF120F27732ULL, "", "LIFT-850 Jump Pack (Hellpod)"},
    {0x6293CAF0559BACF6ULL, "SOS 信标", "SOS Beacon"},
    {0x63DF3D07B7424588ULL, "铁幕坦克", "Barrager Tank"},
    {0x64090088502435DDULL, "尖啸虫", "Shrieker"},
    {0x64BA5F030B114EC1ULL, "装甲兵", "Raider"},
    {0x65489809A8181B96ULL, "", "Breakthrough Exosuit Shield"},
    {0x672F7DA17F3BA34AULL, "触手", "Tentacle"},
    {0x674FB0849F8A1140ULL, "", "Extractable Worker Male MK3"},
    {0x67AC082FF6D142F3ULL, "", "LAS-99 Quasar Cannon (Hellpod)"},
    {0x67DC32DCA4F02D33ULL, "肉瘤体", "Fleshmob"},
    {0x68A34D32A1025F04ULL, "", "A/G-16 Gatling Sentry MK5"},
    {0x6A7A54D5FB3A6D17ULL, "移动工厂", "Factory Strider Gatling MK5"},
    {0x6B09879E8677752DULL, "平民", "Civilian MK4"},
    {0x6B202392F4AB605EULL, "孢子强袭虫", "Spore Charger"},
    {0x6B6E7FE1B931393CULL, "", "Dark Fluid Backpack (Hellpod)"},
    {0x6DAB2EADF5D8B692ULL, "巨型烈焰轰炸者", "Hulk Firebomber"},
    {0x6E499C5C95B019FCULL, "指挥碉堡", "Command Bunker"},
    {0x728421351D440EBCULL, "孢裂武斗虫", "Spore Burst Warrior"},
    {0x72A83E49CED6DB3DULL, "胆汁吐沫虫", "Bile Spitter"},
    {0x72DB04413D4AB0F0ULL, "", "AX/FLAM-75 Hot Dog (Hellpod)"},
    {0x73B63D637973C7A4ULL, "", "M-1000 Maxigun (Hellpod)"},
    {0x74599E56F72F9D7EULL, "", "A/ARC-3 Tesla Tower"},
    {0x746A7F3BEDA32699ULL, "惑乱者", "Male Radical"},
    {0x74E2285C01DA4F71ULL, "穿梭舰", "Warp Ship"},
    {0x75BE82ED8592A6B3ULL, "", "Pelican Transport"},
    {0x76070813B0D1C473ULL, "", "SEAF MK5"},
    {0x76AC2C791CE6EB5BULL, "", "SEAF MK3"},
    {0x77C52E494527AA8AULL, "", "B-100 Portable Hellbomb (Hellpod)"},
    {0x78E1497571012C47ULL, "无票者", "Voteless Light"},
    {0x79E4B3D2DA5E45E3ULL, "", "EXO-45 Patriot Exosuit"},
    {0x7A3637CD33A54E4CULL, "", "SEAF"},
    {0x7ACB4BD753B71DE0ULL, "利维坦", "Leviathan Beam Turret Right"},
    {0x7B0F8449CA9D2DA0ULL, "", "Pelican MK2"},
    {0x7B2326F6FD9C8069ULL, "", "EXO-51 Lumberer Exosuit"},
    {0x7B48CACDBACB3881ULL, "装甲兵", "Trooper MK2"},
    {0x7BB964A9DB5EE774ULL, "", "SEAF MK2"},
    {0x7EA558204D0FFC29ULL, "监视者", "Overseer Shield"},
    {0x7ECE5304F868F6B3ULL, "装甲兵", "Trooper (No Package)"},
    {0x7FA006885812A756ULL, "", "CQC-9 Defoliation Tool (Hellpod)"},
    {0x7FF0FD4572F5996FULL, "", "A/G-16 Gatling Sentry MK2"},
    {0x820CC3BAFE962858ULL, "", "A/FLAM-40 Flame Sentry"},
    {0x824B7E0C4C879EB5ULL, "", "Patriot Exosuit Rocket Launcher"},
    {0x82A87AD8D595B2BAULL, "炙焰装甲兵", "Pyro Trooper"},
    {0x8365609B35EF6672ULL, "", "Pelican Turret"},
    {0x8372619B2702D743ULL, "", "War Strider Cannon Left"},
    {0x843D18D4B5512B63ULL, "移动工厂", "Factory Strider Cannon Turret"},
    {0x84F256FBF7B0BCC1ULL, "大门", "Gate"},
    {0x856E9710E45E760FULL, "喷气旅装甲兵", "Jet Brigade Raider"},
    {0x8633FF89EF4F6788ULL, "", "A/AC-8 Autocannon Sentry Plasma"},
    {0x8661CA5CF58D8162ULL, "", "Extractable Worker Female MK2"},
    {0x87F46B6D12BB016AULL, "", "A/G-16 Gatling Sentry MK3"},
    {0x883401AF2A98A5F6ULL, "掠食追猎虫", "Predator Hunter"},
    {0x888EAAFD58C03C75ULL, "", "Cargo Truck"},
    {0x891ADA7D553B69DBULL, "", "APW-1 Anti-Materiel Rifle (Hellpod)"},
    {0x8A9E543022C18092ULL, "", "EAT-411 Leveller (Hellpod)"},
    {0x8CA4DFA795A473C8ULL, "", "Emancipator Exosuit Autocannon Left MK3"},
    {0x8D435A5C9A304215ULL, "", "Extractable Worker Female MK3"},
    {0x8DB8B823889324F9ULL, "", "CQC-20 Breaching Hammer (Hellpod)"},
    {0x8FB47DD28B398CF7ULL, "湮灭坦克", "Annihilator Tank Heavy Fusion Cannon"},
    {0x8FC2784308E9BA99ULL, "巨型抹煞者", "Hulk Obliterator Flag"},
    {0x8FF0A839830A7692ULL, "食腐虫", "Scavenger"},
    {0x905809A4C28D8A45ULL, "粉碎者", "Crusher"},
    {0x9076EEED17FCEE35ULL, "强化侦察纵步者", "Reinforced Scout Strider"},
    {0x91EBD77931110AFCULL, "毁灭者", "Heavy Devastator MK3"},
    {0x9402B0FC52136A70ULL, "平民", "Civilian MK8"},
    {0x94C5114EBA59AA21ULL, "", "MG-43 Machine Gun (Hellpod)"},
    {0x960B48A421A3FAAAULL, "蟑龙", "Dragonroach"},
    {0x9647B00CC3A9D36FULL, "火箭蹂躏者", "Rocket Devastator"},
    {0x965EAE5A51ACDD4AULL, "猎杀器", "Harvester"},
    {0x967ED15E0BAE363BULL, "", "SH-20 Ballistic Shield Backpack"},
    {0x96BA14C9EBB49CE1ULL, "巨型抹煞者", "Hulk"},
    {0x972BAAC825D4D165ULL, "", "Annihilator Tank Heavy Fusion Repeater"},
    {0x975927D040D1543DULL, "", "SEAF MK8"},
    {0x979E9BC6D48D1FC6ULL, "", "AX/FLAM-75 Hot Dog (Drone)"},
    {0x98152772A72F7838ULL, "运输舰", "Dropship"},
    {0x9872EEB31A5F88FDULL, "", "GATER Turret"},
    {0x9926876B2375A1BBULL, "碉堡炮塔", "Bunker Turret"},
    {0x9A8A3AAE287B230CULL, "食腐虫", "Scavenger MK3"},
    {0x9AB036439F74C115ULL, "", "War Strider Cannon Right"},
    {0x9B2140378640432EULL, "", "M-103 Supply FRV"},
    {0x9B75217D8312DD67ULL, "C4", "C4"},
    {0x9D4F7CB4EB34515DULL, "", "Eagle Cluster Bomb"},
    {0x9D8827FED763650EULL, "激进先锋", "Male Agitator"},
    {0x9E2E17F2CCCCAFDDULL, "吐酸泰坦", "Bile Titan"},
    {0x9E83637BB077E782ULL, "", "M-103 Supply FRV Supply Box"},
    {0x9EA89CEEA6F8E766ULL, "幼虫容器", "Larva Container"},
    {0x9ECFEA53BCB158BFULL, "", "SEAF MK4"},
    {0x9F0245AA414CA45CULL, "", "SEAF MG"},
    {0x9F57782F00E6ED20ULL, "装甲兵", "Trooper"},
    {0xA05BD1EC67B3AC4CULL, "巨兽级强袭虫", "Charger Behemoth MK2"},
    {0xA0E691598F32932FULL, "", "MLS-4X Commando (Hellpod)"},
    {0xA0FF2F9A0CA6992AULL, "", "AX/AR-23 Guard Dog (Drone)"},
    {0xA1A7B76B29088843ULL, "构筑者", "Fabricator MK5"},
    {0xA1F37BF2A40FBDE4ULL, "虫窝护卫", "Hive Guard"},
    {0xA20683199DFC19E8ULL, "", "TM-1 Lure Mine"},
    {0xA35207C6F2150806ULL, "爆裂武斗虫", "Rupture Warrior"},
    {0xA381A11C07D3EB94ULL, "爆裂喷涌虫", "Rupture Spewer"},
    {0xA4552F97033392F4ULL, "机枪奇袭者", "Jet Brigade MG Raider"},
    {0xA4E796F84801B40AULL, "", "SH-51 Directional Shield"},
    {0xA6A68D8AF177F3A1ULL, "狂暴者", "Berserker"},
    {0xA71AAFD82C6EBC92ULL, "机械统帅", "Commissar"},
    {0xA8173FBA5DEC35C3ULL, "", "Reinforced Scout Strider Rocke Left"},
    {0xA970CBA66FBEAA11ULL, "", "E/MG-101 HMG Emplacement MK2"},
    {0xA98F8B559C7993D8ULL, "机枪阵地", "Automaton HMG Emplacement"},
    {0xA9982969137F3D77ULL, "", "MD-8 Gas Mine Deployer"},
    {0xAA28CAF964D05500ULL, "孢子喷发者", "Spore Spewer"},
    {0xAA4564F90CDBF5F1ULL, "", "A/MG-43 Machine Gun Sentry MK2"},
    {0xAAB438596F5E8FD9ULL, "猛扑虫", "Pouncer"},
    {0xABDB2E2A0479D8CAULL, "炮塔", "Cannon Turret MK2"},
    {0xAC60E78435098C9DULL, "守望者", "Watcher"},
    {0xADD299F56916AE1FULL, "爆炸桶", "Explosive Barrel"},
    {0xAE57FCDB49F74E98ULL, "机枪奇袭者", "Trooper MK2 MG"},
    {0xAE63E525853D7044ULL, "蹂躏者", "Devastator MK3"},
    {0xAEAEF7A1851E6C9DULL, "防空阵地", "Automaton AA Emplacement"},
    {0xAF04113302F5621DULL, "", "Medical Supply (Hellpod)"},
    {0xAF0F9B3A163787A5ULL, "喷气旅装甲兵", "Jet Brigade Trooper"},
    {0xAFC719AF96F10DC3ULL, "", "Infested Tower"},
    {0xB056F8FC74ABA02DULL, "特攻奇袭者", "Cannon Trooper"},
    {0xB0C9FAF4AF8903F9ULL, "", "Maelstrom Tank"},
    {0xB2053A1838092F8BULL, "", "A/M-23 EMS Mortar Sentry"},
    {0xB2A6FA1E4284C7E6ULL, "武斗虫", "Warrior(Spawned)"},
    {0xB3F6EC87073AAFECULL, "", "Medic Backpack (Hellpod)"},
    {0xB4ED319B39F5457BULL, "机枪奇袭者", "MG Raider"},
    {0xB52BEAAE4F85C391ULL, "", "Sealed Hellpod"},
    {0xB56FA3F5510000ABULL, "", "SH-51 Directional Shield (Shield)"},
    {0xB5DBC0C240C921ADULL, "狂暴者", "Incendiary Berserker"},
    {0xB62620AE2CD89F49ULL, "", "RS-422 Railgun (Hellpod)"},
    {0xB7791DA91F13488CULL, "", "GL-28 Belt-Fed Grenade Launcher (Hellpod)"},
    {0xB8580CAC32214FC0ULL, "湮灭坦克", "Cyborg Tank Cannon Turret"},
    {0xB92435FBF60F0748ULL, "重型蹂躏者", "Heavy Devastator MK2"},
    {0xB940C889D77F8219ULL, "喷气旅巨型者", "Jet Brigade Hulk Backpack"},
    {0xB971B1141E1CBFACULL, "", "Factory Strider Scrambler"},
    {0xB9BAF571FC8F9959ULL, "", "AX/TX-13 Dog Breath (Drone)"},
    {0xBAF9DBD86B22270AULL, "光能者统御舰", "Overship"},
    {0xBB2984B9B83EBFD1ULL, "猎杀器", "Harvester"},
    {0xBBD57DF3E5B15ED8ULL, "", "TX-41 Sterilizer (Hellpod)"},
    {0xBC242702FB46B7E7ULL, "噪轰引擎", "Vox Engine"},
    {0xBE39E313A1E46BB9ULL, "武斗虫", "Warrior MK2"},
    {0xBE743B2FAA3A6E26ULL, "喷气旅蹂躏者", "Jet Brigade Devastator"},
    {0xBF32E12923A9A252ULL, "", "MD-14 Incendiary Mine Deployer"},
    {0xBF4167FD26917AB1ULL, "", "Emancipator Exosuit Autocannon"},
    {0xC2B9EB21B06F8378ULL, "巨型烈焰轰炸者", "Hulk Firebomber Flag"},
    {0xC2D449ECF7FACAB1ULL, "", "Emancipator Exosuit"},
    {0xC2D93163FDBB14A1ULL, "", "Extractable Worker Male MK2"},
    {0xC57F85252B7D853BULL, "", "FAF-14 Spear (Hellpod)"},
    {0xC626D2BB495A202DULL, "蹂躏者", "Devastator"},
    {0xC6449FFD9EA3779CULL, "碎裂坦克", "Shredder Tank"},
    {0xC6A87C428FD3C7A3ULL, "", "Hellbomb"},
    {0xC87555EED1E9F092ULL, "", "MGX-42 Bullet Storm (Hellpod)"},
    {0xC9BCCCB0A54A82A4ULL, "燃烧火箭奇袭者", "Incendiary Rocket Devastator"},
    {0xCA4F3FC268F449D5ULL, "", "B/FLAM-80 Cremator (Hellpod)"},
    {0xCA6E81E2B3E22B18ULL, "", "RL-77 Airburst Rocket Launcher (Hellpod)"},
    {0xCBB1BA3366009C3AULL, "惑乱者", "Female Radical"},
    {0xCC16FF3A5EEB6D83ULL, "", "Civilian MK6"},
    {0xCC188F0C80505C6CULL, "粉碎者", "Bladed Body Horror"},
    {0xCC21C7FFD3EBEFB9ULL, "", "M-102 Fast Recon Vehicle"},
    {0xCC7022FDD172089BULL, "抚育喷涌虫", "Nursing Spewer MK2"},
    {0xCCAE5264ACD591B7ULL, "胆汁喷涌虫", "Bile Spewer MK2"},
    {0xCD28A27A79BE53D5ULL, "指挥碉堡", "Command Bunker HMG"},
    {0xD108B49CE580B5C5ULL, "", "Pelican SEAF Squad"},
    {0xD1E990BAF22D5A52ULL, "掠食追踪虫", "Predator Stalker"},
    {0xD357DEE3CC202BD3ULL, "", "Gate MK2"},
    {0xD37E8D120D2836E3ULL, "移动工厂", "Factory Strider"},
    {0xD3CD6F0CA83BB51EULL, "", "Reinforced Scout Strider Fullcover Cabin"},
    {0xD465D9C7F77A07CBULL, "霸王虫", "Hivelord"},
    {0xD522FD4748D443A5ULL, "虫族指挥官", "Brood Commander"},
    {0xD5792F6856B06BA4ULL, "喷气旅狂暴者", "Jet Brigade Berserker"},
    {0xD5A6ABA03479CFB8ULL, "", "Extractable Worker Female MK4"},
    {0xD63FCBFF0851B7AFULL, "猎杀器", "Harvester MK2"},
    {0xD84FFC32A6E640A8ULL, "光能飞船", "Landed Dropship"},
    {0xD8CBC4A807A6D035ULL, "乱斗者", "Brawler"},
    {0xD8E278355CF29EF4ULL, "", "AX/TX-13 Dog Breath (Hellpod)"},
    {0xD9511E9F6BD62E3FULL, "追猎虫", "Hunter"},
    {0xDA40BB347C7447F2ULL, "监视者", "Overseer"},
    {0xDB90077E76FAA025ULL, "运输舰", "Dropship"},
    {0xDB964631BE1CF501ULL, "孢裂食腐虫", "Spore Burst Scavenger"},
    {0xDC901B71A3A73B9AULL, "孢子肺", "Spore Lung"},
    {0xDCF8E74212FBEE3BULL, "穿刺虫", "Impaler"},
    {0xDDDB2910FF2B24E9ULL, "", "Mini Missile Silo (Missile, Model)"},
    {0xDDEE9646723E09D3ULL, "", "GR-8 Recoilless Rifle (Hellpod)"},
    {0xDE18775FA447A9BFULL, "", "Mini Missile Silo (Hellpod)"},
    {0xDE6F09BC8EAEBE27ULL, "", "AX/LAS-5 Rover (Hellpod)"},
    {0xDF3C4F91E298BFA4ULL, "破巢钻机", "Hive Breaker Drill"},
    {0xDF51FE8D62F294BEULL, "", "Breakthrough Exosuit Heavy Shotgun"},
    {0xDFBACBD977A948DCULL, "食腐虫", "Scavenger MK2 (Captive)"},
    {0xDFBB9A0D8FA27D85ULL, "", "Eagle Air-To-Air Missiles"},
    {0xE02E6BD34B606A85ULL, "孢子喷发者", "Spore Spewer MK2"},
    {0xE0353177F1329573ULL, "巨型烈焰轰炸者", "Conflagration Devastator"},
    {0xE0E257B37526DBE3ULL, "", "E/MG-101 HMG Emplacement (Flamethrower)"},
    {0xE2E62FDD39407FE3ULL, "喷气旅装甲兵", "Jet Brigade Conscript Backpack"},
    {0xE2E6E77DCC99A1CBULL, "生化处理器", "Bio-Processor"},
    {0xE44B691DC039A505ULL, "", "Eagle 500KG Bomb"},
    {0xE44EC9F9B3FE1D2AULL, "喷气旅巨型炙炎者", "Jet Brigade Hulk Scorcher"},
    {0xE515A723DE95DC3DULL, "", "Civilian MK7"},
    {0xE5F64DCC3BFE9DD1ULL, "", "Emancipator Exosuit Autocannon Left"},
    {0xE683D2CA5618D74AULL, "炙焰装甲兵", "Incendiary Raider"},
    {0xE8E7D998FCBD32F8ULL, "", "Illuminate Tesla Tower"},
    {0xE8F19A0AA958E46DULL, "新月监视者", "Crescent Overseer"},
    {0xE90F771A36FB441EULL, "", "FLAM-40 Flame Thrower (Hellpod)"},
    {0xE9CD1D0D118886AFULL, "", "M-102 Fast Recon Vehicle (Map Spawn)"},
    {0xEA6959232BB47D4BULL, "", "SEAF MK6"},
    {0xEACEE39FA017B495ULL, "武斗虫", "Warrior"},
    {0xEB91B90EEC279745ULL, "", "E/MG-101 HMG Emplacement (Rocket)"},
    {0xEB95609DCBAD53FEULL, "", "CQC-1 One True Flag (Hellpod)"},
    {0xED13DDC480EC6910ULL, "", "FX-12 Shield Generator Relay"},
    {0xEE00BFE8FF769F70ULL, "", "Scout Strider Cabin"},
    {0xEF04CB84D097A497ULL, "孢裂吐酸泰坦", "Spore Burst Bile Titan"},
    {0xEF570293245A17C2ULL, "战争纵步者", "War Strider"},
    {0xEF85D6CF58E31D70ULL, "", "A/G-16 Gatling Sentry"},
    {0xF00C349422E8E320ULL, "", "MD-6 Anti-Personnel Mine Deployer"},
    {0xF0B26FA9258128D3ULL, "尖啸虫", "Gloom Shrieker"},
    {0xF0B98FB953B13960ULL, "构筑者", "Fabricator MK3"},
    {0xF1610AC48CDC5240ULL, "监视者", "Overseer (No Package)"},
    {0xF196069E7E14C497ULL, "利维坦", "Leviathan Beam Turret Left"},
    {0xF22D027B37BEF107ULL, "利维坦", "Leviathan"},
    {0xF2881F5807348116ULL, "", "Vox Engine Gatling Left"},
    {0xF540CA9D9D4A422EULL, "追踪虫", "Stalker"},
    {0xF5C67AED5CB5ACA0ULL, "", "SH-20 Ballistic Shield Backpack MK3"},
    {0xF66D0BAD8693779AULL, "火箭蹂躏者", "Rocket Devastator MK2"},
    {0xF79CD8BB654397DFULL, "阿尔法指挥官", "Alpha Commander"},
    {0xF800D5F62789246CULL, "", "AX/AR-23 Guard Dog MK3 (Drone)"},
    {0xF8131632AA867107ULL, "侦察纵步者", "Scout Strider"},
    {0xF88D61A8FE1E0766ULL, "", "SH-32 Shield Generator Pack (Hellpod)"},
    {0xF8B5A81A86D5D4EBULL, "重型蹂躏者", "Heavy Devastator"},
    {0xF903A153F47AD10FULL, "", "Extractable Worker Male"},
    {0xF96257FCAE258CAAULL, "蹂躏者护盾", "Defeat Devastator Shield"},
    {0xF9D5219640D65EF9ULL, "", "AX/AR-23 Guard Dog MK4 (Drone)"},
    {0xFB293A4018D14EEAULL, "", "Cyberstan Wall Gate"},
    {0xFB9937035D652C43ULL, "装甲兵", "Trooper"},
    {0xFC8DEC78BE8AB47DULL, "毁灭者", "Devastator MK2 Spawn"},
    {0xFDE262593307CA2FULL, "", "LAS-98 Laser Cannon (Hellpod)"},
    {0xFDFADE29AE5FE1D0ULL, "爆炸桶", "Illuminate Explosive Barrel"},
    {0xFEB484EE972469F7ULL, "烈火蹂躏者护盾", "Incendiary Devastator Shield"},
    {0xFF5CC825B9571052ULL, "迫击炮阵地", "Automaton Mortar Emplacement"},
    {0xFF9878576A4C543BULL, "", "Emancipator Exosuit Autocannon Right"},
};

inline constexpr EnemyNameI18nEntry kEnemyI18nByName[382] = {
    {"alpha_commander", "阿尔法指挥官", "Alpha Commander"},
    {"alpha_warrior", "阿尔法武斗虫", "Alpha Warrior"},
    {"ammo_rack", "", "Supplies (Hellpod)"},
    {"annihilator_tank", "湮灭坦克", "Annihilator Tank"},
    {"antitank_emplacement", "", "E/AT-12 Anti-Tank Emplacement"},
    {"appropriator", "证真者", "Veracitor"},
    {"assault_walker", "战争纵步者", "War Strider"},
    {"avatar_helldiver", "", "Player Clone (Avatar)"},
    {"ballistic_shield_backpack", "", "SH-20 Ballistic Shield Backpack"},
    {"ballistic_shield_backpack_mk2", "", "SH-20 Ballistic Shield Backpack MK3"},
    {"ballistic_shield_backpack_small", "", "SH-20 Ballistic Shield Backpack MK2"},
    {"barrager_tank", "铁幕坦克", "Barrager Tank"},
    {"beamer_champion", "新月监视者", "Crescent Overseer"},
    {"behemoth", "巨兽级强袭虫", "Charger Behemoth"},
    {"berserker", "狂暴者", "Berserker"},
    {"berserker_iron_fleet", "狂暴者", "Berserker MK2"},
    {"berserker_ivory_legion", "狂暴者", "Incendiary Berserker"},
    {"berserker_jumppack", "喷气旅狂暴者", "Jet Brigade Berserker"},
    {"big_walker_turret_cannon", "移动工厂", "Factory Strider Cannon Turret"},
    {"bile_spewer", "胆汁喷涌虫", "Bile Spewer"},
    {"bile_spitter", "胆汁吐沫虫", "Bile Spitter"},
    {"bile_titan", "吐酸泰坦", "Bile Titan"},
    {"bile_warrior", "胆汁武斗虫", "Bile Warrior"},
    {"bodyhorror_bladed", "悲怜体", "Piteful"},
    {"bodyhorror_helmetguy", "粉碎者", "Crusher"},
    {"boomer", "胆汁喷涌虫", "Bile Spewer"},
    {"boomer_burrower", "爆裂喷涌虫", "Rupture Spewer"},
    {"boomer_nurser", "抚育喷涌虫", "Nursing Spewer MK2"},
    {"boomer_nurser_mission", "抚育喷涌虫", "Nursing Spewer"},
    {"boomer_tier_2", "胆汁喷涌虫", "Bile Spewer MK2"},
    {"brawler", "乱斗者", "Brawler"},
    {"brood_commander", "虫族指挥官", "Brood Commander"},
    {"bug_fog_generator", "孢子喷发者", "Spore Spewer"},
    {"bug_fog_generator_large", "孢子喷发者", "Spore Spewer MK2"},
    {"bug_fog_generator_tcs", "孢子喷发者", "Spore Spewer TCS"},
    {"bug_larva_container_backpack", "幼虫容器", "Larva Container"},
    {"bug_spawner_shrieker", "尖啸虫巢", "Shrieker Nest"},
    {"bulk_fabricator", "大型构筑者", "Bulk Fabricator"},
    {"c4_charge", "", "C4"},
    {"canister", "爆炸桶", "Illuminate Explosive Barrel"},
    {"cargo_car", "", "Cargo Truck"},
    {"central_core_drill_01", "破巢钻机", "Hive Breaker Drill"},
    {"cha_seaf_city_civ", "平民", "Civilian"},
    {"cha_seaf_civ", "", "SEAF (City)"},
    {"cha_soldier.cha_soldier_jumppack", "喷气旅奇袭者", ""},
    {"cha_soldier_cha_soldier_jumppack", "喷气旅蹂躏者", "Jet Brigade Devastator"},
    {"charger", "强袭虫", "Charger"},
    {"charger_acid", "孢子强袭虫", "Spore Charger"},
    {"charger_behemoth", "巨兽级强袭虫", "Charger Behemoth"},
    {"charger_bull", "巨兽级强袭虫", "Charger Behemoth"},
    {"charger_burrower", "爆裂强袭虫", "Rupture Charger"},
    {"charger_tier2", "巨兽级强袭虫", "Charger Behemoth MK2"},
    {"charger_tier_2", "强袭虫", "Charger"},
    {"colony_spawner_base", "大型构筑者", "Bulk Fabricator"},
    {"combat_walker", "", "EXO-45 Patriot Exosuit"},
    {"combat_walker_anti_tank_cannon", "", "Lumberer Exosuit Anti Tank Cannon"},
    {"combat_walker_autocannon_left", "", "Emancipator Exosuit Autocannon Left"},
    {"combat_walker_autocannon_right", "", "Emancipator Exosuit Autocannon Right"},
    {"combat_walker_breacher", "", "EXO-55 Breakthrough Exosuit"},
    {"combat_walker_flak_cannon", "", "Breakthrough Exosuit Heavy Shotgun"},
    {"combat_walker_flamethrower", "", "Lumberer Exosuit Flamer"},
    {"combat_walker_lumberer", "", "EXO-51 Lumberer Exosuit"},
    {"combat_walker_missle_launcher", "", "Patriot Exosuit Rocket Launcher"},
    {"combat_walker_obsidian", "", "Emancipator Exosuit"},
    {"combat_walker_shield", "", "Breakthrough Exosuit Shield"},
    {"combat_walker_turret", "", "Patriot Exosuit Gatling"},
    {"command_bunker", "指挥碉堡", "Command Bunker"},
    {"command_bunker_side", "指挥碉堡", "Command Bunker Wall"},
    {"commander", "虫族指挥官", "Brood Commander"},
    {"commissar", "机械统帅", "Commissar"},
    {"conscript_backpack_lmg", "机枪奇袭者", "MG Raider Backpack"},
    {"conscript_base", "装甲兵", "Trooper (No Package)"},
    {"conscript_commander", "机械统帅", "Commissar"},
    {"conscript_commander_jump", "喷气旅机械统帅", "Jet Brigade Commissar"},
    {"conscript_elite", "装甲兵", "Trooper MK2"},
    {"conscript_flamer", "炙焰装甲兵", "Pyro Trooper"},
    {"conscript_ivory_legion", "装甲兵", "Trooper"},
    {"conscript_ivory_legion_tier_2", "炙焰装甲兵", "Incendiary Raider"},
    {"conscript_jump", "喷气旅装甲兵", "Jet Brigade Trooper"},
    {"conscript_jump_melee", "喷气旅装甲兵", "Jet Brigade Raider"},
    {"conscript_jumppack", "喷气旅装甲兵", "Jet Brigade Conscript Backpack"},
    {"conscript_melee", "乱斗者", "Brawler"},
    {"conscript_scout", "装甲兵", "Scout Raider"},
    {"conscript_scout_walker_rider", "装甲兵", "Trooper"},
    {"conscript_shotgun", "装甲兵", "Shotgun Trooper"},
    {"conscript_tier_1", "装甲兵", "Trooper MK3"},
    {"conscript_tier_2", "装甲兵", "Raider"},
    {"conscript_tier_3", "劫掠者", "Marauder"},
    {"corrupted", "无票者", "Voteless Light"},
    {"corrupted_v2", "无票者", "Voteless Medium"},
    {"corrupted_v3", "无票者", "Voteless Heavy"},
    {"crescent_overseer", "新月监视者", "Crescent Overseer"},
    {"crusher", "粉碎者", "Crusher"},
    {"cyborg_confuser", "惑乱者", "Confuser"},
    {"cyborg_elite", "激进先锋", "Male Agitator"},
    {"cyborg_elite_female", "激进先锋", "Female Agiator"},
    {"cyborg_elite_rusher", "惑乱者", "Male Radical"},
    {"cyborg_elite_rusher_female", "惑乱者", "Female Radical"},
    {"cyborg_vanguard", "激进先锋", "Agitator"},
    {"devastator", "蹂躏者", "Devastator"},
    {"directional_energy_shield", "", "SH-51 Directional Shield (Shield)"},
    {"directional_energy_shield_backpack", "", "SH-51 Directional Shield"},
    {"dragon", "蟑龙", "Dragonroach"},
    {"dragonroach", "蟑龙", "Dragonroach"},
    {"drone_assault_rifle", "", "AX/AR-23 Guard Dog MK4 (Drone)"},
    {"drone_flamethrower", "", "AX/FLAM-75 Hot Dog (Drone)"},
    {"drone_gas_projector", "", "AX/TX-13 Dog Breath (Drone)"},
    {"drone_laser_rifle", "", "AX/LAS-5 Rover (Drone)"},
    {"drone_mg", "", "AX/AR-23 Guard Dog (Drone)"},
    {"drone_stun", "", "AX/FLAM-75 Hot Dog (Drone)"},
    {"dropship", "运输舰", "Dropship"},
    {"eagle_airstrike", "", "Eagle Airstrike"},
    {"eagle_airstrike_smoke", "", "Eagle Air Strike Smoke"},
    {"eagle_base", "", "Eagle Strafe Run"},
    {"eagle_bomb", "", "Eagle 500KG Bomb"},
    {"eagle_gunpods", "", "Eagle Fast Strike"},
    {"eagle_missile", "", "Eagle Air-To-Air Missiles"},
    {"eagle_napalm", "", "Eagle Napalm Airstrike (Shell)"},
    {"eagle_rocket", "", "Eagle 110MM Rocket Pods"},
    {"elevated_overseer", "崇高监视者", "Elevated Overseer"},
    {"emplacement_hmg", "机枪阵地", "Automaton HMG Emplacement"},
    {"emplacement_mg", "机枪阵地", "Automaton LMG Emplacement"},
    {"energy_shield", "", "FX-12 Shield Generator Relay"},
    {"equipment_backpacks_soldier_jumppack_soldier_jumppack", "喷气旅蹂躏者", "Jet Brigade Devastator Backpack"},
    {"exomech_melee", "证真者", "Veracitor"},
    {"exomech_ranged", "御门者", "Gatekeeper"},
    {"expandable_cover", "", "Starwart Defense Wall"},
    {"expandable_cover_grenade_launcher", "", "E/GL-21 Grenadier Battlement"},
    {"factory_strider", "移动工厂", "Factory Strider"},
    {"flamethrower_turret", "", "A/FLAM-40 Flame Sentry"},
    {"fleshmob", "肉瘤体", "Fleshmob"},
    {"frv", "", "M-102 Fast Recon Vehicle"},
    {"frv_flamer", "", "M-104 Incinerator FRV"},
    {"frv_superearth", "", "M-102 Fast Recon Vehicle (Map Spawn)"},
    {"frv_supply", "", "M-103 Supply FRV"},
    {"frv_supply_rack", "", "M-103 Supply FRV Supply Box"},
    {"gate_02", "", "Gate MK2"},
    {"gatekeeper", "御门者", "Gatekeeper"},
    {"gatling_turret", "", "A/G-16 Gatling Sentry"},
    {"grinder", "生化处理器", "Bio-Processor"},
    {"gunship", "炮舰", "Gunship"},
    {"habs_barrel_fuel", "爆炸桶", "Explosive Barrel"},
    {"harvester", "猎杀器", "Harvester"},
    {"health_pack_rack", "", "Medical Supply (Hellpod)"},
    {"heavy_devastator", "重型蹂躏者", "Heavy Devastator"},
    {"hellbomb", "", "Hellbomb"},
    {"hive_guard", "虫窝护卫", "Hive Guard"},
    {"hive_lord", "霸王虫", "Hivelord"},
    {"hivelord", "霸王虫", "Hivelord"},
    {"hulk", "巨型抹煞者", "Hulk"},
    {"hulk_annihilator", "巨型抹煞者", "Hulk Obliterator"},
    {"hulk_bruiser", "巨型碾压者", "Hulk Bruiser"},
    {"hulk_scorcher", "巨型炙炎者", "Hulk Scorcher"},
    {"hunter", "追猎虫", "Hunter"},
    {"hunter_base", "追猎虫", "Hunter"},
    {"hunter_gloom", "孢裂追猎虫", "Spore Burst Hunter"},
    {"hunter_tier_1", "追猎虫", "Hunter MK2"},
    {"hunter_tier_2", "追猎虫", "Hunter MK3"},
    {"hunter_tier_3", "掠食追猎虫", "Predator Hunter"},
    {"illuminate_attack_ship", "刺魟", "Stingray"},
    {"illuminate_dropship", "穿梭舰", "Warp Ship"},
    {"illuminate_flagship", "光能者统御舰", "Overship"},
    {"illuminate_guy_staff", "监视者", "Overseer"},
    {"illuminate_guy_staff_fake", "监视者", "Overseer (No Package)"},
    {"illuminate_guy_staff_tier_2", "崇高监视者", "Overseer MK2"},
    {"illuminate_turret_wm_cannon", "利维坦", "Leviathan Beam Turret"},
    {"illuminate_turret_wm_cannon_head_l", "利维坦", "Leviathan Beam Turret Left"},
    {"illuminate_turret_wm_cannon_head_r", "利维坦", "Leviathan Beam Turret Right"},
    {"illuminate_war_machine", "利维坦", "Leviathan"},
    {"impaler", "穿刺虫", "Impaler"},
    {"impaler_tentacle", "触手", "Tentacle"},
    {"incineration_devastator", "烈火蹂躏者", "Incendiary Devastator"},
    {"incineration_hulk", "巨型烈焰轰炸者", "Hulk Firebomber"},
    {"incineration_machine_gun_devastator", "燃烧机枪蹂躏者", "Incendiary MG Devastator"},
    {"incineration_rocket_raider", "燃烧火箭奇袭者", "Incendiary Rocket Trooper"},
    {"incineration_trooper", "炙焰装甲兵", "Pyro Trooper"},
    {"intruder", "突入者", "Obtruder"},
    {"jet_brigade_commissar", "喷气旅机械统帅", "Jet Brigade Commissar"},
    {"jet_brigade_devastator", "喷气旅蹂躏者", "Jet Brigade Devastator"},
    {"jet_brigade_hulk_bruiser", "喷气旅巨型碾压者", "Jet Brigade Hulk Bruiser"},
    {"jet_brigade_hulk_scorcher", "喷气旅巨型炙炎者", "Jet Brigade Hulk Scorcher"},
    {"jet_brigade_machine_gun_raider", "喷气旅机枪奇袭者", "Jet Brigade MG Raider"},
    {"jet_brigade_trooper", "喷气旅装甲兵", "Jet Brigade Trooper"},
    {"jet_champion", "崇高监视者", "Elevated Overseer"},
    {"landed_dropship", "光能飞船", "Landed Warp Ship"},
    {"laser_cannon_turret", "", "A/LAS-98 Laser Sentry"},
    {"leviathan", "利维坦", "Leviathan"},
    {"lieutenant_artillery", "巨型抹煞者", "Hulk Obliterator"},
    {"lieutenant_assault", "巨型炙炎者", "Hulk Scorcher"},
    {"lieutenant_base", "巨型抹煞者", "Hulk"},
    {"lieutenant_flag", "巨型抹煞者", "Hulk Obliterator Flag"},
    {"lieutenant_flag_ivory_legion", "巨型烈焰轰炸者", "Hulk Firebomber Flag"},
    {"lieutenant_ivory_legion", "巨型烈焰轰炸者", "Hulk Firebomber"},
    {"lieutenant_ivory_legion_assault", "喷气旅巨型炙炎者", "Hulk Scorcher MK2"},
    {"lieutenant_jetpack", "喷气旅巨型者", "Jet Brigade Hulk Backpack"},
    {"lieutenant_suppressor", "巨型碾压者", "Hulk Bruiser"},
    {"luring_mine", "", "TM-1 Lure Mine"},
    {"machine_gun_raider", "机枪奇袭者", "MG Raider"},
    {"manned_turret", "", "E/MG-101 HMG Emplacement"},
    {"manned_turret_discoverable", "", "E/MG-101 HMG Emplacement MK2"},
    {"marauder", "劫掠者", "Marauder"},
    {"meatglue", "肉瘤体", "Fleshmob"},
    {"mine_launcher", "", "MD-6 Anti-Personnel Mine Deployer"},
    {"mine_launcher_gas", "", "MD-8 Gas Mine Deployer"},
    {"mine_launcher_incendiary", "", "MD-14 Incendiary Mine Deployer"},
    {"mini_missile_silo", "", "Mini Missile Silo (Missile, Model)"},
    {"mortar_turret", "", "A/M-12 Mortar Sentry"},
    {"mortar_turret_staticfield", "", "A/M-23 EMS Mortar Sentry"},
    {"mothership", "光能者统御舰", "Overship"},
    {"nurser", "抚育喷涌虫", "Nursing Spewer"},
    {"nurser_tier_2", "抚育喷涌虫", "Nursing Spewer MK2"},
    {"nursing_spewer", "抚育喷涌虫", "Nursing Spewer"},
    {"observer", "守望者", "Watcher"},
    {"oil_rig", "", "Ground All-Terrain Extraction Rig"},
    {"oilrig_tank", "", "GATER Oilcan"},
    {"overseer", "监视者", "Overseer"},
    {"piteful", "悲怜体", "Piteful"},
    {"pouncer", "猛扑虫", "Pouncer"},
    {"pouncer_tier_2", "猛扑虫", "Pouncer"},
    {"power_generated_gatling_turret", "", "A/G-16 Gatling Sentry MK2"},
    {"power_generator", "发电机", "Power Generator"},
    {"predator_hunter", "掠食追猎虫", "Predator Hunter"},
    {"predator_stalker", "掠食追踪虫", "Predator Stalker"},
    {"raider", "特攻奇袭者", "Cannon Trooper"},
    {"reinforced_scout_strider", "强化侦察纵步者", "Reinforced Scout Strider"},
    {"rocket_devastator", "火箭蹂躏者", "Rocket Devastator"},
    {"rocket_raider", "火箭奇袭者", "Rocket Raider"},
    {"rocket_turret", "", "A/MLS-4X Rocket Sentry"},
    {"rupture_charger", "爆裂强袭虫", "Rupture Charger"},
    {"rupture_spewer", "爆裂喷涌虫", "Rupture Spewer"},
    {"rupture_warrior", "爆裂武斗虫", "Rupture Warrior"},
    {"scavenger", "食腐虫", "Scavenger"},
    {"scavenger_base", "食腐虫", "Scavenger"},
    {"scavenger_gloom", "孢裂食腐虫", "Spore Burst Scavenger"},
    {"scavenger_predator", "猛扑虫", "Pouncer"},
    {"scavenger_spitter", "胆汁吐沫虫", "Bile Spitter"},
    {"scavenger_tier_1", "食腐虫", "Scavenger MK2"},
    {"scavenger_tier_1_captive", "食腐虫", "Scavenger MK2 (Captive)"},
    {"scavenger_tier_2", "食腐虫", "Scavenger MK3"},
    {"scavenger_tier_3", "食腐虫", "Scavenger"},
    {"scout_strider", "侦察纵步者", "Scout Strider"},
    {"shredder_tank", "碎裂坦克", "Shredder Tank"},
    {"shrieker", "尖啸虫", "Shrieker"},
    {"shrieker_big", "尖啸虫", "Shrieker"},
    {"shrieker_gloom", "尖啸虫", "Gloom Shrieker"},
    {"shrieker_tier_2", "尖啸虫", "Shrieker"},
    {"shuttle", "", "Pelican MK3"},
    {"shuttle_dropship", "", "Pelican MK2"},
    {"shuttle_gunship_turret_hmg", "", "Pelican Turret"},
    {"shuttle_transport", "", "Pelican Transport"},
    {"siege_engine", "噪轰引擎", "Vox Engine"},
    {"smasher", "粉碎者", "Crusher"},
    {"soldier", "蹂躏者", "Devastator MK3"},
    {"soldier_iron_fleet", "蹂躏者", "Devastator"},
    {"soldier_ivory_legion", "烈火蹂躏者", "Incendiary Devastator"},
    {"soldier_mg", "重型蹂躏者", "Heavy Devastator MK2"},
    {"soldier_mg_assassinate", "重型蹂躏者", "Heavy Devastator"},
    {"soldier_mg_ivory_legion", "燃烧机枪蹂躏者", "Incendiary MG Devastator"},
    {"soldier_rpg", "火箭蹂躏者", "Rocket Devastator"},
    {"soldier_rpg_assassinate", "火箭蹂躏者", "Rocket Devastator MK2"},
    {"soldier_rpg_ivory_legion", "燃烧火箭奇袭者", "Incendiary Rocket Devastator"},
    {"soldier_shield", "蹂躏者护盾", "Defeat Devastator Shield"},
    {"soldier_shield_ivory_legion", "烈火蹂躏者护盾", "Incendiary Devastator Shield"},
    {"soldier_shotgun_ivory_legion", "巨型烈焰轰炸者", "Conflagration Devastator"},
    {"sos_beacon-6293caf0559bacf6", "SOS 信标", "SOS Beacon"},
    {"spawner", "移动工厂", "Factory Strider"},
    {"spawner_factory_conscript_airborne", "构筑者", "Fabricator"},
    {"spawner_factory_conscript_assault", "构筑者", "Fabricator MK2"},
    {"spawner_factory_conscript_base", "构筑者", "Fabricator MK3"},
    {"spawner_factory_conscript_phalanx", "构筑者", "Fabricator MK5"},
    {"spawner_factory_conscript_standard", "构筑者", "Fabricator MK4"},
    {"spawner_jammer", "移动工厂", "Jammer Factory Strider"},
    {"spitter", "胆汁吐沫虫", "Bile Spitter"},
    {"spore_burst_bile_titan", "孢裂吐酸泰坦", "Spore Burst Bile Titan"},
    {"spore_burst_hunter", "孢裂追猎虫", "Spore Burst Hunter"},
    {"spore_burst_scavenger", "孢裂食腐虫", "Spore Burst Scavenger"},
    {"spore_burst_warrior", "孢裂武斗虫", "Spore Burst Warrior"},
    {"spore_charger", "孢子强袭虫", "Spore Charger"},
    {"spore_lung", "孢子肺", "Spore Lung"},
    {"stalker", "追踪虫", "Stalker"},
    {"stingray", "刺𫚉", "Stingray"},
    {"strider", "吐酸泰坦", "Bile Titan"},
    {"strider_gloom", "孢裂吐酸泰坦", "Spore Burst Bile Titan"},
    {"tank", "湮灭坦克", "TD-220 Bastion MK XVI"},
    {"tank_autocannons", "碎裂坦克", "Shredder Tank"},
    {"tank_base", "湮灭坦克", "Annihilator Tank MK2"},
    {"tank_heavycannon", "湮灭坦克", "Annihilator Tank"},
    {"tank_hull_mg", "湮灭坦克", "Cyborg Tank LMG"},
    {"tank_rocketlauncher", "铁幕坦克", "Barrager Tank"},
    {"tank_storm", "", "Maelstrom Tank"},
    {"tank_turret_autocannons", "碎裂坦克", "Shredder Tank Fusion Autocannon"},
    {"tank_turret_base", "湮灭坦克", "Cyborg Tank Cannon Turret"},
    {"tank_turret_heavycannon", "湮灭坦克", "Annihilator Tank Heavy Fusion Cannon"},
    {"tank_turret_rocketlauncher", "铁幕坦克", "Barrager Tank Ballistic Missile"},
    {"target_turret", "", "A/G-16 Gatling Sentry MK3"},
    {"terminid_dragonroach", "蟑龙", "Dragonroach"},
    {"tesla_turret", "", "A/ARC-3 Tesla Tower"},
    {"titan", "吐酸泰坦", "Bile Titan"},
    {"tripod", "猎杀器", "Harvester"},
    {"tripod_tier_2", "猎杀器", "Harvester MK2"},
    {"trooper", "装甲兵", "Trooper"},
    {"trooper_tier_2", "装甲兵", "Trooper MK2"},
    {"turret_01", "凝视者", "Gazer"},
    {"turret_autocannons", "防空阵地", "Automaton AA Emplacement"},
    {"turret_base", "炮塔", "Cannon Turret MK2"},
    {"turret_command_bunker_hmg", "指挥碉堡", "Command Bunker HMG"},
    {"turret_heavycannon", "炮塔", "Cannon Turret"},
    {"turret_machinegun_gpmg", "", "A/MG-43 Machine Gun Sentry"},
    {"turret_mortar", "迫击炮阵地", "Automaton Mortar Emplacement"},
    {"turret_tactical_obj", "凝视者", "Gazer MK2"},
    {"tutorial_turret", "", "A/G-16 Gatling Sentry MK4"},
    {"veracitor", "证真者", "Veracitor"},
    {"voteless", "无票者", "Voteless"},
    {"vox_engine", "噪轰引擎", "Vox Engine"},
    {"vox_engine_variant", "噪轰引擎", "Vox Engine"},
    {"walker_scout", "侦察纵步者", "Scout Strider"},
    {"war_strider", "战争纵步者", "War Strider"},
    {"warp_ship", "穿梭舰", "Warp Ship"},
    {"warrior", "武斗虫", "Warrior"},
    {"warrior_acid", "胆汁武斗虫", "Bile Warrior"},
    {"warrior_base", "武斗虫", "Warrior"},
    {"warrior_big", "虫族指挥官", "Brood Commander"},
    {"warrior_big_tier2", "阿尔法指挥官", "Alpha Commander"},
    {"warrior_burrower", "爆裂武斗虫", "Rupture Warrior"},
    {"warrior_gloom", "孢裂武斗虫", "Spore Burst Warrior"},
    {"warrior_plus", "虫窝护卫", "Hive Guard"},
    {"warrior_tier_1", "武斗虫", "Warrior MK2"},
    {"warrior_tier_1_captive", "武斗虫", "Warrior MK2 (Captive)"},
    {"warrior_tier_2", "武斗虫", "Warrior MK3"},
    {"warrior_tier_2_guard", "武斗虫", "Warrior(Spawned)"},
    {"warrior_tier_2_guardian", "虫窝护卫", "Hive Guard"},
    {"warrior_tier_3", "武斗虫", "Warrior"},
    {"watcher", "守望者", "Watcher"},
    {"weapon_rack", "", "Sealed Hellpod"},
    {"weapon_rack_air_burst_rocket_launcher", "", "RL-77 Airburst Rocket Launcher (Hellpod)"},
    {"weapon_rack_ammo_backpack", "", "B-1 Supply Pack (Hellpod)"},
    {"weapon_rack_arc_thrower", "", "ARC-3 Arc Thrower (Hellpod)"},
    {"weapon_rack_automatic_cannon", "", "AC-8 Autocannon (Hellpod)"},
    {"weapon_rack_ballistic_shield", "", "SH-20 Ballistic Shield Backpack (Hellpod)"},
    {"weapon_rack_belt_fed_grenade_launcher", "", "GL-28 Belt-Fed Grenade Launcher (Hellpod)"},
    {"weapon_rack_c4_charge_backpack", "", "B/MD C4 Pack (Hellpod)"},
    {"weapon_rack_chem_gun", "", "TX-41 Sterilizer (Hellpod)"},
    {"weapon_rack_darkfluid_backpack", "", "Dark Fluid Backpack (Hellpod)"},
    {"weapon_rack_directional_energy_shield", "", "SH-51 Directional Shield (Hellpod)"},
    {"weapon_rack_displacement_backpack", "", "LIFT-182 Warp Pack (Hellpod)"},
    {"weapon_rack_drone_flamethrower", "", "AX/FLAM-75 Hot Dog (Hellpod)"},
    {"weapon_rack_drone_gas_projector", "", "AX/TX-13 Dog Breath (Hellpod)"},
    {"weapon_rack_drone_laser_rifle", "", "AX/LAS-5 Rover (Hellpod)"},
    {"weapon_rack_drone_mg", "", "AX/AR-23 Guard Dog (Hellpod)"},
    {"weapon_rack_drone_stun", "", "AX/FLAM-75 Hot Dog (Hellpod)"},
    {"weapon_rack_energy_shield", "", "SH-32 Shield Generator Pack (Hellpod)"},
    {"weapon_rack_expendable_machinegun", "", "MGX-42 Bullet Storm (Hellpod)"},
    {"weapon_rack_expendable_massive_rocket_launcher", "", "EAT-411 Leveller (Hellpod)"},
    {"weapon_rack_expendable_napalm_launcher", "", "EAT-700 Expendable Napalm (Hellpod)"},
    {"weapon_rack_faf_missile_launcher", "", "FAF-14 Spear (Hellpod)"},
    {"weapon_rack_faf_missile_launcher_helghast", "", "StA-X3 W.A.S.P. Launcher (Hellpod)"},
    {"weapon_rack_flamethrower", "", "FLAM-40 Flame Thrower (Hellpod)"},
    {"weapon_rack_grenade_launcher", "", "GL-21 Grenade Launcher (Hellpod)"},
    {"weapon_rack_grenade_launcher_tactical", "", "GL-52 De-Escalator (Hellpod)"},
    {"weapon_rack_harpoon_gun", "", "S-11 Speargun (Hellpod)"},
    {"weapon_rack_heavy_flamethrower", "", "B/FLAM-80 Cremator (Hellpod)"},
    {"weapon_rack_heavy_mg", "", "MG-206 Heavy Machine Gun (Hellpod)"},
    {"weapon_rack_hellbomb_backpack", "", "B-100 Portable Hellbomb (Hellpod)"},
    {"weapon_rack_hoverpack_backpack", "", "LIFT-860 Hover Pack (Hellpod)"},
    {"weapon_rack_jumppack_backpack", "", "LIFT-850 Jump Pack (Hellpod)"},
    {"weapon_rack_laser_cannon", "", "LAS-98 Laser Cannon (Hellpod)"},
    {"weapon_rack_laser_guided_missile_launcher", "", "MLS-4X Commando (Hellpod)"},
    {"weapon_rack_laser_pulse_cannon", "", "LAS-99 Quasar Cannon (Hellpod)"},
    {"weapon_rack_lat_oneshot", "", "EAT-17 Expendable Anti-Tank (Hellpod)"},
    {"weapon_rack_lightmachinegun", "", "M-105 Stalwart (Hellpod)"},
    {"weapon_rack_machinegun", "", "MG-43 Machine Gun (Hellpod)"},
    {"weapon_rack_medic_backpack", "", "Medic Backpack (Hellpod)"},
    {"weapon_rack_melee_chainsaw_greatsword", "", "CQC-9 Defoliation Tool (Hellpod)"},
    {"weapon_rack_melee_flag", "", "CQC-1 One True Flag (Hellpod)"},
    {"weapon_rack_melee_sledge_hammer", "", "CQC-20 Breaching Hammer (Hellpod)"},
    {"weapon_rack_mini_missile_silo", "", "Mini Missile Silo (Hellpod)"},
    {"weapon_rack_minigun", "", "M-1000 Maxigun (Hellpod)"},
    {"weapon_rack_plasma_blaster", "", "PLAS-45 Epoch (Hellpod)"},
    {"weapon_rack_railgun", "", "RS-422 Railgun (Hellpod)"},
    {"weapon_rack_recoilless_rifle", "", "GR-8 Recoilless Rifle (Hellpod)"},
    {"weapon_rack_sniper_rifle", "", "APW-1 Anti-Materiel Rifle (Hellpod)"},
    {"zombie", "无票者", "Voteless"},
};

inline constexpr EnemyZhToEnEntry kEnemyZhToEn[122] = {
    {"C4", "C4"},
    {"SOS 信标", "SOS Beacon"},
    {"乱斗者", "Brawler"},
    {"侦察步行机", "Scout Strider HMG"},
    {"侦察纵步者", "Scout Strider"},
    {"光能无人机", "Illuminate Drone"},
    {"光能者统御舰", "Overship"},
    {"光能飞船", "Landed Warp Ship"},
    {"凝视者", "Gazer"},
    {"利维坦", "Leviathan Beam Turret"},
    {"刺魟", "Stingray"},
    {"刺𫚉", "Stingray"},
    {"劫掠者", "Marauder"},
    {"发电机", "Power Generator"},
    {"吐酸泰坦", "Bile Titan"},
    {"喷气旅巨型炙炎者", "Jet Brigade Hulk Scorcher"},
    {"喷气旅巨型碾压者", "Jet Brigade Hulk Bruiser"},
    {"喷气旅巨型者", "Jet Brigade Hulk Backpack"},
    {"喷气旅机枪奇袭者", "Jet Brigade MG Raider"},
    {"喷气旅机械统帅", "Jet Brigade Commissar"},
    {"喷气旅狂暴者", "Jet Brigade Berserker"},
    {"喷气旅装甲兵", "Jet Brigade Trooper"},
    {"喷气旅蹂躏者", "Jet Brigade Devastator"},
    {"噪轰引擎", "Vox Engine"},
    {"士兵", "Jet Brigade Trooper (Crash)"},
    {"大型构筑者", "Bulk Fabricator"},
    {"大门", "Gate"},
    {"孢子喷发者", "Spore Spewer"},
    {"孢子强袭虫", "Spore Charger"},
    {"孢子肺", "Spore Lung"},
    {"孢裂吐酸泰坦", "Spore Burst Bile Titan"},
    {"孢裂武斗虫", "Spore Burst Warrior"},
    {"孢裂追猎虫", "Spore Burst Hunter"},
    {"孢裂食腐虫", "Spore Burst Scavenger"},
    {"守望者", "Watcher"},
    {"尖啸虫", "Shrieker"},
    {"尖啸虫巢", "Shrieker Nest"},
    {"崇高监视者", "Elevated Overseer"},
    {"巨兽强袭虫", "Charger Behemoth"},
    {"巨兽级强袭虫", "Charger Behemoth"},
    {"巨型抹煞者", "Hulk"},
    {"巨型泰坦", "Bile Titan"},
    {"巨型炙炎者", "Hulk Scorcher"},
    {"巨型烈焰轰炸者", "Hulk Firebomber"},
    {"巨型碾压者", "Hulk Bruiser"},
    {"平民", "Civilian"},
    {"幼虫容器", "Larva Container"},
    {"强化侦察纵步者", "Reinforced Scout Strider"},
    {"强袭虫", "Charger"},
    {"御门者", "Gatekeeper"},
    {"悲怜体", "Piteful"},
    {"惑乱者", "Confuser"},
    {"战争纵步者", "War Strider"},
    {"扰频电池", "Illuminate Scrambler Battery"},
    {"抚育喷涌虫", "Nursing Spewer MK2"},
    {"指挥碉堡", "Command Bunker"},
    {"掠食追猎虫", "Predator Hunter"},
    {"掠食追踪虫", "Predator Stalker"},
    {"政委", "Incendiary Commissar"},
    {"新月监视者", "Crescent Overseer"},
    {"无票者", "Voteless Light"},
    {"机枪奇袭者", "MG Raider Backpack"},
    {"机枪阵地", "Automaton HMG Emplacement"},
    {"机械统帅", "Commissar"},
    {"构筑者", "Fabricator"},
    {"武斗虫", "Warrior"},
    {"毁灭者", "Heavy Devastator MK3"},
    {"湮灭坦克", "Annihilator Tank"},
    {"激进先锋", "Male Agitator"},
    {"火箭奇袭者", "Rocket Raider"},
    {"火箭蹂躏者", "Rocket Devastator"},
    {"炙焰装甲兵", "Pyro Trooper"},
    {"炮塔", "Cannon Turret MK2"},
    {"炮舰", "Gunship"},
    {"烈火蹂躏者", "Incendiary Devastator"},
    {"烈火蹂躏者护盾", "Incendiary Devastator Shield"},
    {"燃烧机枪蹂躏者", "Incendiary MG Devastator"},
    {"燃烧火箭奇袭者", "Incendiary Rocket Trooper"},
    {"爆炸桶", "Illuminate Explosive Barrel"},
    {"爆裂喷涌虫", "Rupture Spewer"},
    {"爆裂强袭虫", "Rupture Charger"},
    {"爆裂武斗虫", "Rupture Warrior"},
    {"特攻奇袭者", "Cannon Trooper"},
    {"狂暴者", "Berserker"},
    {"猎杀器", "Harvester"},
    {"猛扑虫", "Pouncer"},
    {"玩家分身", "Player Clone (Avatar)"},
    {"生化处理器", "Bio-Processor"},
    {"监视者", "Overseer"},
    {"破巢钻机", "Hive Breaker Drill"},
    {"碉堡炮塔", "Bunker Turret"},
    {"碎裂坦克", "Shredder Tank"},
    {"移动工厂", "Factory Strider Cannon Turret"},
    {"穿刺虫", "Impaler"},
    {"穿梭舰", "Warp Ship"},
    {"突入者", "Obtruder"},
    {"粉碎者", "Crusher"},
    {"肉瘤体", "Fleshmob"},
    {"胆汁吐沫虫", "Bile Spitter"},
    {"胆汁喷涌虫", "Bile Spewer"},
    {"胆汁武斗虫", "Bile Warrior"},
    {"虫族指挥官", "Brood Commander"},
    {"虫窝护卫", "Hive Guard"},
    {"蟑龙", "Dragonroach"},
    {"装甲兵", "Trooper (No Package)"},
    {"触手", "Tentacle"},
    {"证真者", "Veracitor"},
    {"蹂躏者", "Devastator"},
    {"蹂躏者护盾", "Defeat Devastator Shield"},
    {"运输舰", "Dropship"},
    {"迫击炮阵地", "Automaton Mortar Emplacement"},
    {"追猎虫", "Hunter"},
    {"追踪虫", "Stalker"},
    {"重型蹂躏者", "Heavy Devastator"},
    {"铁幕坦克", "Barrager Tank"},
    {"闪电尖塔", "Lightning Spire"},
    {"阔步虫", "Impaler"},
    {"防空阵地", "Automaton AA Emplacement"},
    {"阿尔法指挥官", "Alpha Commander"},
    {"阿尔法武斗虫", "Alpha Warrior"},
    {"霸王虫", "Hivelord"},
    {"食腐虫", "Scavenger"},
};


[[nodiscard]] inline int CompareCStrUnsigned(const char* a, const char* b) noexcept {
    if (a == b) return 0;
    if (!a) return -1;
    if (!b) return 1;
    const auto* ua = reinterpret_cast<const unsigned char*>(a);
    const auto* ub = reinterpret_cast<const unsigned char*>(b);
    while (*ua != 0u && *ua == *ub) {
        ++ua;
        ++ub;
    }
    return static_cast<int>(*ua) - static_cast<int>(*ub);
}

[[nodiscard]] inline const EnemyHashI18nEntry* FindEnemyI18nByHash(std::uint64_t h) noexcept {
    if (h == 0ULL) return nullptr;
    constexpr std::size_t kCount = sizeof(kEnemyI18nByHash) / sizeof(kEnemyI18nByHash[0]);
    std::size_t lo = 0u;
    std::size_t hi = kCount;
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2u;
        if (kEnemyI18nByHash[mid].hash == h) return &kEnemyI18nByHash[mid];
        if (kEnemyI18nByHash[mid].hash < h) lo = mid + 1u;
        else hi = mid;
    }
    return nullptr;
}

[[nodiscard]] inline const EnemyNameI18nEntry* FindEnemyI18nByNormalizedKey(const char* raw_key) noexcept {
    if (!raw_key || raw_key[0] == '\0') return nullptr;
    // 取最后一个 '/' 之后的尾段，转小写并将空格替换为 '_'
    const char* tail = raw_key;
    for (const char* p = raw_key; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') tail = p + 1;
    }
    char norm[64]{};
    std::size_t n = 0u;
    while (tail[n] != '\0' && n + 1u < sizeof(norm)) {
        char c = tail[n];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        else if (c == ' ') c = '_';
        norm[n++] = c;
    }
    norm[n] = '\0';
    if (n == 0u) return nullptr;

    constexpr std::size_t kCount = sizeof(kEnemyI18nByName) / sizeof(kEnemyI18nByName[0]);
    std::size_t lo = 0u;
    std::size_t hi = kCount;
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2u;
        const int cmp = CompareCStrUnsigned(kEnemyI18nByName[mid].key, norm);
        if (cmp == 0) return &kEnemyI18nByName[mid];
        if (cmp < 0) lo = mid + 1u;
        else hi = mid;
    }
    return nullptr;
}

[[nodiscard]] inline const char* FindEnglishByZh(const char* zh) noexcept {
    if (!zh || zh[0] == '\0') return nullptr;
    constexpr std::size_t kCount = sizeof(kEnemyZhToEn) / sizeof(kEnemyZhToEn[0]);
    std::size_t lo = 0u;
    std::size_t hi = kCount;
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2u;
        const int cmp = CompareCStrUnsigned(kEnemyZhToEn[mid].zh, zh);
        if (cmp == 0) return kEnemyZhToEn[mid].en;
        if (cmp < 0) lo = mid + 1u;
        else hi = mid;
    }
    return nullptr;
}

[[nodiscard]] inline bool HasNonAsciiBytes(const char* s) noexcept {
    if (!s) return false;
    for (const auto* p = reinterpret_cast<const unsigned char*>(s); *p != 0u; ++p) {
        if (*p >= 0x80u) return true;
    }
    return false;
}

// ============================================================================
// 三、跨 DLL 零 GImGui 依赖的字体测量、原版阴影提亮文本与几何原语
// ============================================================================

[[nodiscard]] inline ImFont* GetSafeDrawListFont(const ImDrawList* dl) noexcept {
    if (dl == nullptr || dl->_Data == nullptr) return nullptr;
    ImFont* font = dl->_Data->Font;
    if (font == nullptr || font->ContainerAtlas == nullptr) return nullptr;
    if (!std::isfinite(font->FontSize) || font->FontSize <= 0.0f) return nullptr;
    return font;
}

// RAII 纯白像素字体纹理恢复守卫（用于底板/边框/色条/微网格与纯色矢量绘制，杜绝外置插件/图集残留纹理污染）
class ScopedWhitePixelTextureGuard {
public:
    explicit ScopedWhitePixelTextureGuard(ImDrawList* dl) noexcept : dl_(dl) {
        if (dl_ != nullptr) {
            if (ImFont* font = GetSafeDrawListFont(dl_); font != nullptr && font->ContainerAtlas != nullptr) {
                const ImTextureID font_tex = font->ContainerAtlas->TexID;
                if (dl_->_CmdHeader.TextureId != font_tex) {
                    dl_->PushTextureID(font_tex);
                    active_ = true;
                }
            }
        }
    }

    ~ScopedWhitePixelTextureGuard() noexcept {
        if (active_ && dl_ != nullptr) {
            dl_->PopTextureID();
        }
    }

    ScopedWhitePixelTextureGuard(const ScopedWhitePixelTextureGuard&) = delete;
    ScopedWhitePixelTextureGuard& operator=(const ScopedWhitePixelTextureGuard&) = delete;

private:
    ImDrawList* dl_{nullptr};
    bool        active_{false};
};

[[nodiscard]] inline float EstimateUtf8WidthFallback(
    const char* text_begin,
    const char* text_end,
    float font_size) noexcept {
    if (!text_begin || font_size <= 0.0f) return 0.0f;
    float       w     = 0.0f;
    const char* p     = text_begin;
    const std::size_t limit = text_end ? static_cast<std::size_t>(text_end - text_begin) : 256u;
    std::size_t idx   = 0;
    while (idx < limit && p[idx] != '\0') {
        const auto b = static_cast<unsigned char>(p[idx]);
        if (b < 0x80u) {
            w += font_size * 0.55f;
            idx += 1;
        } else {
            const std::size_t step = (b >= 0xF0u) ? 4u : ((b >= 0xE0u) ? 3u : 2u);
            w += font_size * 1.00f;
            idx += step;
        }
    }
    return w;
}

[[nodiscard]] inline float MeasureTextWidthSafe(
    const ImDrawList* dl,
    float font_size,
    const char* text_begin,
    const char* text_end = nullptr,
    bool* out_has_missing = nullptr) noexcept {
    if (out_has_missing != nullptr) {
        *out_has_missing = false;
    }
    if (!text_begin || text_begin == text_end || *text_begin == '\0') return 0.0f;
    const float clean_fs = ClampFloat(font_size, 6.0f, 120.0f);
    ImFont*     font     = GetSafeDrawListFont(dl);
    if (font != nullptr) {
        bool has_missing = false;
        const ImVec2 sz = render::MeasureTextUtf8WithFallbackEx(
            font, clean_fs, text_begin, text_end, nullptr, &has_missing);
        if (out_has_missing != nullptr) {
            *out_has_missing = has_missing;
        }
        if (std::isfinite(sz.x) && sz.x >= 0.0f) {
            return ClampFloat(sz.x, 0.0f, 8192.0f);
        }
    }
    if (out_has_missing != nullptr) {
        *out_has_missing = true;
    }
    const ImVec2 fb_sz = render::MeasureTextUtf8WithFallbackEx(
        static_cast<const ImFont*>(nullptr), clean_fs, text_begin, text_end, nullptr, nullptr);
    if (std::isfinite(fb_sz.x) && fb_sz.x >= 0.0f) {
        return ClampFloat(fb_sz.x, 0.0f, 8192.0f);
    }
    return EstimateUtf8WidthFallback(text_begin, text_end, clean_fs);
}

// 估算单遍 DrawTextUtf8WithFallback 所需顶点上界（精确覆盖宿主字与 FallbackGlyphAtlas 图像/微矩形游程），
// 确保四向描边前可精准核验剩余顶点预算，绝不在 16-bit 索引接近上限时耗尽预算导致“只留黑边无前景字”！
[[nodiscard]] inline std::size_t EstimateFallbackTextPassVertices(
    const ImDrawList* dl,
    const ImFont* font,
    const char* text_begin,
    const char* text_end) noexcept {
    if (!dl || !text_begin || *text_begin == '\0' || (text_end && text_begin >= text_end)) return 0u;

    const bool font_ready =
        (font != nullptr && font->IsLoaded() && font->FontSize > 0.5f && std::isfinite(font->FontSize));
    const ImTextureID host_font_tex =
        (font && font->ContainerAtlas) ? font->ContainerAtlas->TexID : dl->_CmdHeader.TextureId;

    std::size_t vtx_per_pass = 0u;
    const char* p            = text_begin;
    while ((!text_end || p < text_end) && *p != '\0') {
        const char*   cp_start = p;
        std::uint32_t cp       = 0u;
        const auto    b0       = static_cast<unsigned char>(*p);
        if ((b0 & 0x80u) == 0u) {
            ++p;
            if (b0 == '\n' || b0 == '\r' || b0 == ' ' || b0 == '\t' || b0 < 0x20u) continue;
            cp = static_cast<std::uint32_t>(b0);
        } else {
            cp = render::DecodeNextUtf8Cp(p, text_end);
            if (cp == 0u) break;
            if (cp == 0xFFFDu) continue;
        }

        if (font_ready && render::HasHostGlyph(font, cp)) {
            if (host_font_tex != ImTextureID{0}) {
                // 对齐 DrawTextUtf8WithFallback 字节级顶点预留守卫，保证 5 遍内任一段都不被拦截
                vtx_per_pass += static_cast<std::size_t>(p - cp_start) * 4u;
            }
        } else {
            const render::FallbackGlyphEntry* entry = render::detail::BridgeEnsureFallbackGlyph(cp);
            if (entry != nullptr && entry->valid) {
                const ImTextureID fb_tex = render::detail::BridgeGetFallbackGlyphAtlasTexture(entry->cell_index);
                if (fb_tex != ImTextureID{0}) {
                    vtx_per_pass += 4u;
                } else if (host_font_tex != ImTextureID{0}) {
                    std::uint16_t run_cnt = 0u;
                    std::uint8_t  box_w   = 0u;
                    std::uint8_t  box_h   = 0u;
                    const render::FallbackGlyphMicroRun* runs = render::detail::BridgeGetFallbackGlyphMicroRuns(
                        entry->cell_index, run_cnt, box_w, box_h);
                    if (runs != nullptr && run_cnt > 0u && box_w > 0u && box_h > 0u) {
                        vtx_per_pass += static_cast<std::size_t>(run_cnt) * 4u;
                    }
                }
            }
        }
        if (vtx_per_pass > 65536u) {
            return vtx_per_pass;
        }
    }
    return vtx_per_pass;
}

// 统一判断文本左上起点在当前生效 ClipRect 中是否已完全越界（用于描边/前景绘制前统一短路）
[[nodiscard]] inline bool IsTextOriginClippedOut(
    const ImDrawList* dl,
    const ImVec2& pos,
    float pad_out) noexcept {
    if (dl == nullptr || dl->_ClipRectStack.Size <= 0) {
        return false;
    }
    const ImVec4& clip = dl->_ClipRectStack.back();
    if (!std::isfinite(clip.x) || !std::isfinite(clip.y) ||
        !std::isfinite(clip.z) || !std::isfinite(clip.w) ||
        clip.z <= clip.x || clip.w <= clip.y) {
        return true;
    }
    return ((pos.x - pad_out) >= clip.z + 2.0f) || ((pos.y - pad_out) >= clip.w + 2.0f);
}

// 单次 AddText + 顶点批量平移克隆实现 100% 像素恒等的四方向高对比黑色描边：
//   - 高频前置短路：空文本、零透明前景或裁剪区外文本零扫描直接返回；
//   - 无缺字快路径：合并前景与 5-pass 顶点预算检查，仅执行 1 次 UTF-8 解码与查表，再单次 PrimReserve 克隆 3 描边 + 1 前景；
//   - 缺字回退路径：保留精确 5 * pass_vtx 顶点预算守卫，预算吃紧时放弃描边保底绘出清晰前景字，且 5 遍共享缺字判定零重复扫描！
inline void DrawOutlinedTextFast(
    ImDrawList* dl,
    ImFont* font,
    float clean_fs,
    const ImVec2& pos,
    ImU32 fg_col,
    ImU32 outline_col,
    float out_off,
    const char* text_begin,
    const char* text_end,
    int known_missing = -1) noexcept {
    if (!dl || !text_begin || text_begin == text_end || *text_begin == '\0') return;
    if ((fg_col & IM_COL32_A_MASK) == 0u) return;
    if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(clean_fs) || clean_fs <= 0.5f) return;

    const bool  want_outline = ((outline_col & IM_COL32_A_MASK) != 0u) && (out_off > 0.0f);
    const float pad_out      = want_outline ? out_off : 0.0f;
    if (IsTextOriginClippedOut(dl, pos, pad_out)) return;

    const char* resolved_end = text_end ? text_end : (text_begin + std::strlen(text_begin));
    if (text_begin >= resolved_end) return;

    const bool has_missing =
        (font == nullptr)
            ? true
            : ((known_missing >= 0) ? (known_missing != 0) : render::HasAnyMissingGlyph(font, text_begin, resolved_end));

    if (has_missing) {
        bool draw_outline = false;
        if (want_outline) {
            const std::size_t pass_vtx = EstimateFallbackTextPassVertices(dl, font, text_begin, resolved_end);
            if (pass_vtx == 0u) {
                return;
            }
            const std::size_t need_all = pass_vtx * 5u + 16u;
            if (need_all <= 0x3FFFFFFFu &&
                CanAppendVerticesSafe(dl, static_cast<int>(need_all))) {
                draw_outline = true;
            }
        }
        if (draw_outline) {
            render::DrawTextUtf8WithFallbackKnown(dl, font, clean_fs, SafePt(pos.x - out_off, pos.y - out_off), outline_col, text_begin, resolved_end, true);
            render::DrawTextUtf8WithFallbackKnown(dl, font, clean_fs, SafePt(pos.x + out_off, pos.y - out_off), outline_col, text_begin, resolved_end, true);
            render::DrawTextUtf8WithFallbackKnown(dl, font, clean_fs, SafePt(pos.x - out_off, pos.y + out_off), outline_col, text_begin, resolved_end, true);
            render::DrawTextUtf8WithFallbackKnown(dl, font, clean_fs, SafePt(pos.x + out_off, pos.y + out_off), outline_col, text_begin, resolved_end, true);
        }
        render::DrawTextUtf8WithFallbackKnown(dl, font, clean_fs, pos, fg_col, text_begin, resolved_end, true);
        return;
    }

    const std::size_t raw_bytes = static_cast<std::size_t>(resolved_end - text_begin);
    const int fast_single_vtx   = static_cast<int>(std::clamp<std::size_t>(raw_bytes * 4u, 4u, 4096u));

    // 合并前景与 5-pass 描边顶点预算预检：连单份前景都容不下则直接退出；
    // 容得下前景但不足 5 * fast_single_vtx 时放弃描边，保底绘出清晰前景字！
    if (!CanAppendVerticesSafe(dl, fast_single_vtx)) {
        return;
    }
    if (!want_outline || !CanAppendVerticesSafe(dl, fast_single_vtx * 5)) {
        dl->AddText(font, clean_fs, pos, fg_col, text_begin, resolved_end);
        return;
    }

    const int cmd_count0 = dl->CmdBuffer.Size;
    const int vtx0       = dl->VtxBuffer.Size;
    const int idx0       = dl->IdxBuffer.Size;

    // 第 1 遍：左上描边 (-o, -o) —— 唯一一次执行 UTF-8 解码与字形查表
    dl->AddText(font, clean_fs, SafePt(pos.x - out_off, pos.y - out_off), outline_col, text_begin, resolved_end);

    const int n_vtx = dl->VtxBuffer.Size - vtx0;
    const int n_idx = dl->IdxBuffer.Size - idx0;
    if (n_vtx <= 0) {
        return;
    }

    const int copy_vtx = n_vtx * 4;
    const int copy_idx = n_idx * 4;
    if ((dl->CmdBuffer.Size == cmd_count0 || cmd_count0 == 0) &&
        (n_vtx & 3) == 0 &&
        n_idx == (n_vtx / 4) * 6 &&
        CanAppendVerticesSafe(dl, copy_vtx)) {
        dl->PrimReserve(copy_idx, copy_vtx);

        // 必须在 PrimReserve 之后再取 VtxBuffer.Data，防止扩容重分配引发悬垂指针
        const ImDrawVert* const src_vtx = dl->VtxBuffer.Data + vtx0;
        ImDrawVert*             dst_vtx = dl->_VtxWritePtr;
        ImDrawIdx*              dst_idx = dl->_IdxWritePtr;
        unsigned int            cur     = dl->_VtxCurrentIdx;
        const int               n_quads = n_vtx / 4;

        const float d2       = out_off * 2.0f;
        const float sh_dx[3] = {d2, 0.0f, d2};
        const float sh_dy[3] = {0.0f, d2, d2};

        for (int pass = 0; pass < 3; ++pass) {
            const float dx = sh_dx[pass];
            const float dy = sh_dy[pass];
            for (int k = 0; k < n_vtx; ++k) {
                dst_vtx[k].pos.x = src_vtx[k].pos.x + dx;
                dst_vtx[k].pos.y = src_vtx[k].pos.y + dy;
                dst_vtx[k].uv    = src_vtx[k].uv;
                dst_vtx[k].col   = outline_col;
            }
            dst_vtx += n_vtx;

            for (int q = 0; q < n_quads; ++q) {
                dst_idx[0] = static_cast<ImDrawIdx>(cur);
                dst_idx[1] = static_cast<ImDrawIdx>(cur + 1u);
                dst_idx[2] = static_cast<ImDrawIdx>(cur + 2u);
                dst_idx[3] = static_cast<ImDrawIdx>(cur);
                dst_idx[4] = static_cast<ImDrawIdx>(cur + 2u);
                dst_idx[5] = static_cast<ImDrawIdx>(cur + 3u);
                dst_idx += 6;
                cur += 4u;
            }
        }

        // 第 5 份：主前景文字 (0, 0)，相对第一份 (-o, -o) 偏移 (+o, +o)
        for (int k = 0; k < n_vtx; ++k) {
            dst_vtx[k].pos.x = src_vtx[k].pos.x + out_off;
            dst_vtx[k].pos.y = src_vtx[k].pos.y + out_off;
            dst_vtx[k].uv    = src_vtx[k].uv;
            dst_vtx[k].col   = fg_col;
        }
        dst_vtx += n_vtx;

        for (int q = 0; q < n_quads; ++q) {
            dst_idx[0] = static_cast<ImDrawIdx>(cur);
            dst_idx[1] = static_cast<ImDrawIdx>(cur + 1u);
            dst_idx[2] = static_cast<ImDrawIdx>(cur + 2u);
            dst_idx[3] = static_cast<ImDrawIdx>(cur);
            dst_idx[4] = static_cast<ImDrawIdx>(cur + 2u);
            dst_idx[5] = static_cast<ImDrawIdx>(cur + 3u);
            dst_idx += 6;
            cur += 4u;
        }

        dl->_VtxWritePtr   = dst_vtx;
        dl->_IdxWritePtr   = dst_idx;
        dl->_VtxCurrentIdx = cur;
        return;
    }

    // 极端边界安全回退：至少确保主前景文字清晰绘出
    if (CanAppendVerticesSafe(dl, n_vtx)) {
        dl->AddText(font, clean_fs, pos, fg_col, text_begin, resolved_end);
    }
}

// 高清 UI 级四方向全向黑色描边 + 整数像素吸附文本渲染：
//   - 默认 text_opacity = 100% 时 txshadow >= 215，彻底消除亮粉/浅蓝背景上文字发虚糊团痛点；
//   - 经 DrawOutlinedTextFast 单次 AddText + 顶点批量克隆实现 100% 像素恒等极速绘制。
inline void DrawKillHudText(
    ImDrawList* dl,
    float font_size,
    float x,
    float y,
    std::uint8_t r,
    std::uint8_t g,
    std::uint8_t b,
    std::uint8_t txa,
    float txgain,
    std::uint8_t txshadow,
    float shift_px,
    const char* text_begin,
    const char* text_end = nullptr,
    int known_missing = -1) noexcept {
    if (!dl || !text_begin || text_begin == text_end || *text_begin == '\0' || txa == 0u) return;

    ImFont* font = GetSafeDrawListFont(dl);
    if (font == nullptr) return;

    const float  clean_fs = ClampFloat(font_size, 6.0f, 120.0f);
    const ImVec2 pos      = SafePt(render::SnapPixelCoord(x), render::SnapPixelCoord(y));
    const float  out_off  = ClampFloat(std::floor(shift_px + 0.5f), 1.0f, 2.0f);
    if (IsTextOriginClippedOut(dl, pos, (txshadow > 0u) ? out_off : 0.0f)) return;
    if (!CanAppendVerticesSafe(dl, 4)) return;

    const bool has_atlas    = (font->ContainerAtlas != nullptr);
    const ImTextureID font_tex = has_atlas ? font->ContainerAtlas->TexID : ImTextureID{0};
    const bool need_tex_fix    = has_atlas && (dl->_CmdHeader.TextureId != font_tex);
    if (need_tex_fix) {
        dl->PushTextureID(font_tex);
    }

    const ImU32 fg_col      = MakeTextGainCol(r, g, b, txa, txgain);
    const ImU32 outline_col = (txshadow > 0u) ? MakeColU8(6, 10, 16, txshadow) : 0u;
    DrawOutlinedTextFast(dl, font, clean_fs, pos, fg_col, outline_col, out_off, text_begin, text_end, known_missing);

    if (need_tex_fix) {
        dl->PopTextureID();
    }
}

inline void DrawShadowTextSafe(
    ImDrawList* dl,
    float font_size,
    float x,
    float y,
    ImU32 col,
    const char* text_begin,
    const char* text_end = nullptr,
    float shadow_alpha_mul = 0.86f,
    int known_missing = -1) noexcept {
    if (!dl || !text_begin || text_begin == text_end || *text_begin == '\0') return;
    if ((col & IM_COL32_A_MASK) == 0) return;

    ImFont* font = GetSafeDrawListFont(dl);
    if (font == nullptr) return;

    const float  clean_fs = ClampFloat(font_size, 6.0f, 120.0f);
    const ImVec2 pos      = SafePt(render::SnapPixelCoord(x), render::SnapPixelCoord(y));
    const float  out_off  = ClampFloat(std::floor(clean_fs * 0.065f + 0.55f), 1.0f, 2.0f);
    if (IsTextOriginClippedOut(dl, pos, (shadow_alpha_mul > 0.02f) ? out_off : 0.0f)) return;
    if (!CanAppendVerticesSafe(dl, 4)) return;

    const bool has_atlas    = (font->ContainerAtlas != nullptr);
    const ImTextureID font_tex = has_atlas ? font->ContainerAtlas->TexID : ImTextureID{0};
    const bool need_tex_fix    = has_atlas && (dl->_CmdHeader.TextureId != font_tex);
    if (need_tex_fix) {
        dl->PushTextureID(font_tex);
    }

    ImU32 out_col = 0u;
    if (shadow_alpha_mul > 0.02f) {
        const std::uint32_t fg_a = (col >> IM_COL32_A_SHIFT) & 0xFFu;
        const auto sh_a = static_cast<std::uint8_t>(
            ClampFloat(static_cast<float>(fg_a) * shadow_alpha_mul, 0.0f, 255.0f));
        if (sh_a > 0u) {
            out_col = IM_COL32(6, 10, 16, sh_a);
        }
    }
    DrawOutlinedTextFast(dl, font, clean_fs, pos, col, out_col, out_off, text_begin, text_end, known_missing);

    if (need_tex_fix) {
        dl->PopTextureID();
    }
}

// 自适应缩字号 + UTF-8 整字符截断（还原原版 fit_name / fit_full_name；可选直通输出最终宽度与缺字标记，消除二次扫描）
template <std::size_t Cap>
inline float FitTextInWidth(
    const ImDrawList* dl,
    const char* raw_text,
    std::size_t raw_cap,
    float avail_w,
    float base_fs,
    float min_fs,
    bool append_ellipsis,
    StackText<Cap>& out_text,
    float* out_width = nullptr,
    bool* out_has_missing = nullptr) noexcept {
    out_text.Clear();
    if (out_width != nullptr) *out_width = 0.0f;
    if (out_has_missing != nullptr) *out_has_missing = false;
    if (!raw_text || raw_text[0] == '\0' || avail_w <= 2.0f) {
        return base_fs;
    }

    out_text.AppendUtf8Bounded(raw_text, raw_cap, Cap - 4u, false);
    bool        has_missing = false;
    const float w0          = MeasureTextWidthSafe(dl, base_fs, out_text.Begin(), out_text.End(), &has_missing);
    if (w0 <= avail_w) {
        if (out_width != nullptr) *out_width = w0;
        if (out_has_missing != nullptr) *out_has_missing = has_missing;
        return base_fs;
    }

    float fsz = std::floor(base_fs * avail_w / std::max(1.0f, w0));
    if (fsz < min_fs) fsz = min_fs;

    // 有效字号区间 [6, 120] 宽度严格线性成比例，免除二次 UTF-8 测宽
    const float clamped_base = ClampFloat(base_fs, 6.0f, 120.0f);
    const float clamped_fsz  = ClampFloat(fsz, 6.0f, 120.0f);
    const float w1           = (clamped_base > 0.5f && w0 < 8191.5f)
                                   ? ClampFloat(w0 * (clamped_fsz / clamped_base), 0.0f, 8192.0f)
                                   : MeasureTextWidthSafe(dl, fsz, out_text.Begin(), out_text.End(), &has_missing);
    if (w1 <= avail_w) {
        if (out_width != nullptr) *out_width = w1;
        if (out_has_missing != nullptr) *out_has_missing = has_missing;
        return fsz;
    }

    // 统计总码点数并按比例一步到位收缩，最多微调 3 次，零 O(N^2) 循环测量
    std::size_t total_cp = 0u;
    std::size_t p        = 0u;
    while (p < raw_cap && raw_text[p] != '\0') {
        const std::size_t clen = ValidUtf8CharBytes(raw_text + p, raw_cap - p);
        if (clen == 0u) { ++p; continue; }
        p += clen;
        ++total_cp;
    }
    if (total_cp <= 1u) {
        out_text.Clear();
        out_text.AppendUtf8Bounded(raw_text, raw_cap, 1u, false);
        if (out_width != nullptr || out_has_missing != nullptr) {
            const float w_one = MeasureTextWidthSafe(dl, fsz, out_text.Begin(), out_text.End(), &has_missing);
            if (out_width != nullptr) *out_width = w_one;
            if (out_has_missing != nullptr) *out_has_missing = has_missing;
        }
        return fsz;
    }

    // O(log N) 二分截断（<= 7 次测宽，零堆分配）：彻底杜绝中英混排估算偏差导致右溢
    std::size_t lo           = 1u;
    std::size_t hi           = total_cp;
    std::size_t best_cp      = 1u;
    float       best_w       = 0.0f;
    bool        best_missing = false;
    while (lo <= hi) {
        const std::size_t mid = lo + (hi - lo) / 2u;
        out_text.Clear();
        out_text.AppendUtf8Bounded(raw_text, raw_cap, mid, append_ellipsis && (mid < total_cp));
        bool        mid_missing = false;
        const float mw          = MeasureTextWidthSafe(dl, fsz, out_text.Begin(), out_text.End(), &mid_missing);
        if (mw <= avail_w) {
            best_cp      = mid;
            best_w       = mw;
            best_missing = mid_missing;
            lo           = mid + 1u;
        } else {
            if (mid <= 1u) {
                best_cp      = 1u;
                best_w       = mw;
                best_missing = mid_missing;
                break;
            }
            hi = mid - 1u;
        }
    }
    out_text.Clear();
    out_text.AppendUtf8Bounded(raw_text, raw_cap, best_cp, append_ellipsis && (best_cp < total_cp));
    if (out_width != nullptr) *out_width = best_w;
    if (out_has_missing != nullptr) *out_has_missing = best_missing;
    return fsz;
}

inline void DrawLineDirect(
    ImDrawList* dl,
    const ImVec2& p1,
    const ImVec2& p2,
    ImU32 col,
    float thickness = 1.0f) noexcept {
    if (!dl || (col & IM_COL32_A_MASK) == 0 || !CanAppendVerticesSafe(dl, 12)) return;
    const ImVec2 pts[2] = {
        ImVec2(p1.x + 0.5f, p1.y + 0.5f),
        ImVec2(p2.x + 0.5f, p2.y + 0.5f),
    };
    dl->AddPolyline(pts, 2, col, ImDrawFlags_None, ClampFloat(thickness, 0.5f, 6.0f));
}

inline void DrawTriangleFilledDirect(
    ImDrawList* dl,
    const ImVec2& p1,
    const ImVec2& p2,
    const ImVec2& p3,
    ImU32 col) noexcept {
    if (!dl || (col & IM_COL32_A_MASK) == 0 || !CanAppendVerticesSafe(dl, 12)) return;
    const ImVec2 pts[3] = {p1, p2, p3};
    dl->AddConvexPolyFilled(pts, 3, col);
}

inline void DrawChamferedPanel(
    ImDrawList* dl,
    float x0,
    float y0,
    float x1,
    float y1,
    float cut_br,
    float cut_tl,
    ImU32 fill_col,
    ImU32 border_col,
    float border_thickness = 1.2f) noexcept {
    if (!dl || !CanAppendVerticesSafe(dl, 36)) return;
    const float w = x1 - x0;
    const float h = y1 - y0;
    if (!std::isfinite(w) || !std::isfinite(h) || w < 3.0f || h < 3.0f) return;

    const float max_cut = std::min(w, h) * 0.42f;
    const float c_tl    = ClampFloat(cut_tl, 0.0f, max_cut);
    const float c_br    = ClampFloat(cut_br, 0.0f, max_cut);

    ImVec2 pts[6]{};
    int    n = 0;
    if (c_tl > 0.5f) pts[n++] = SafePt(x0 + c_tl, y0);
    else             pts[n++] = SafePt(x0, y0);
    pts[n++] = SafePt(x1, y0);
    if (c_br > 0.5f) {
        pts[n++] = SafePt(x1, y1 - c_br);
        pts[n++] = SafePt(x1 - c_br, y1);
    } else {
        pts[n++] = SafePt(x1, y1);
    }
    pts[n++] = SafePt(x0, y1);
    if (c_tl > 0.5f) pts[n++] = SafePt(x0, y0 + c_tl);

    if ((fill_col & IM_COL32_A_MASK) != 0) {
        dl->AddConvexPolyFilled(pts, n, fill_col);
    }
    if ((border_col & IM_COL32_A_MASK) != 0 && border_thickness > 0.05f) {
        dl->AddPolyline(pts, n, border_col, ImDrawFlags_Closed, ClampFloat(border_thickness, 0.5f, 6.0f));
    }
}

inline void DrawDiamondMarker(
    ImDrawList* dl,
    float cx,
    float cy,
    float rx,
    float ry,
    ImU32 fill_col,
    ImU32 border_col,
    float thickness = 1.8f) noexcept {
    if (!dl || !CanAppendVerticesSafe(dl, 28)) return;
    const float crx = ClampFloat(rx, 1.5f, 512.0f);
    const float cry = ClampFloat(ry, 1.5f, 512.0f);
    const ImVec2 pts[4] = {
        SafePt(cx, cy - cry),
        SafePt(cx + crx, cy),
        SafePt(cx, cy + cry),
        SafePt(cx - crx, cy),
    };
    if ((fill_col & IM_COL32_A_MASK) != 0) {
        dl->AddConvexPolyFilled(pts, 4, fill_col);
    }
    if ((border_col & IM_COL32_A_MASK) != 0 && thickness > 0.05f) {
        dl->AddPolyline(pts, 4, border_col, ImDrawFlags_Closed, ClampFloat(thickness, 0.5f, 6.0f));
    }
}

// ============================================================================
// 四、原版 P1~P4 标准编号色与功能色板（无背景极简透明版）
// ============================================================================

struct RgbTriplet {
    std::uint8_t r;
    std::uint8_t g;
    std::uint8_t b;
};

// 高对比优化色板（保持 P1~P4 与功能色相一致，抬升暗蓝/暗紫/副灰明度确保 0% 透明与纯黑背景下均清晰可读）
constexpr RgbTriplet kColWhite  = {255, 255, 255};
constexpr RgbTriplet kColOrange = {255, 206,  98}; // 重甲击杀
constexpr RgbTriplet kColGrey   = {194, 200, 212}; // 0 值与表头副色
constexpr RgbTriplet kColGreen  = {128, 240, 140}; // 总击杀表头
constexpr RgbTriplet kColRed    = {255, 108, 108}; // 友军误杀
constexpr RgbTriplet kColDeath  = {124, 212, 255}; // 阵亡次数
constexpr RgbTriplet kColGold   = {255, 212,  76}; // 击杀 MVP / 全场最佳 MVP / 播报左侧细金条
constexpr RgbTriplet kColYellow = {255, 244, 132}; // 重甲 MVP

[[nodiscard]] constexpr RgbTriplet GetPlayerSlotRgb(std::int32_t slot_index) noexcept {
    switch (slot_index) {
        case 0:  return {255, 162,  44}; // P1 亮橙
        case 1:  return { 98, 178, 255}; // P2 亮蓝
        case 2:  return {200, 140, 255}; // P3 亮紫
        case 3:  return {116, 232, 126}; // P4 亮绿
        default: return kColGrey;
    }
}

// ============================================================================
// 五、3D 世界坐标 -> 2D 屏幕坐标投影辅助（供空弹标记与可选调试预警使用）
// ============================================================================

struct ResolvedProjection {
    bool  valid{false};
    bool  on_screen{false};
    float sx{0.0f};
    float sy{0.0f};
    float edge_angle_rad{0.0f};
};

[[nodiscard]] inline bool IsMatrixValidAndNonDegenerate(const float (&m)[16]) noexcept {
    float norm_sq = 0.0f;
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(m[i])) return false;
        norm_sq += m[i] * m[i];
    }
    return norm_sq > 1e-4f && norm_sq < 1e24f;
}

[[nodiscard]] ResolvedProjection ResolveTargetProjection(
    const float (&world_pos)[3],
    float pre_sx,
    float pre_sy,
    bool pre_on_screen,
    bool view_proj_valid,
    const float (&view_proj)[16],
    float viewport_w,
    float viewport_h,
    bool is_demo = false) noexcept {
    ResolvedProjection out{};
    const float cx = viewport_w * 0.5f;
    const float cy = viewport_h * 0.5f;
    const float margin_x = viewport_w * 0.025f;
    const float margin_y = viewport_h * 0.025f;

    if (is_demo) {
        const bool pre_coords_finite = std::isfinite(pre_sx) && std::isfinite(pre_sy);
        const bool pre_coords_nonzero = pre_coords_finite &&
                                        (std::fabs(pre_sx) > 0.01f || std::fabs(pre_sy) > 0.01f);
        if (pre_coords_nonzero) {
            out.valid = true;
            out.sx    = ClampFloat(pre_sx, kCoordMin, kCoordMax);
            out.sy    = ClampFloat(pre_sy, kCoordMin, kCoordMax);
            const bool inside_vp = (out.sx >= margin_x && out.sx <= viewport_w - margin_x &&
                                    out.sy >= margin_y && out.sy <= viewport_h - margin_y);
            out.on_screen = pre_on_screen && inside_vp;
            if (!out.on_screen) {
                float dx = out.sx - cx;
                float dy = out.sy - cy;
                if (dx * dx + dy * dy < 1e-3f) dy = 1.0f;
                out.edge_angle_rad = std::atan2(dy, dx);
            }
            return out;
        }
    }

    const bool world_finite = std::isfinite(world_pos[0]) &&
                              std::isfinite(world_pos[1]) &&
                              std::isfinite(world_pos[2]);
    if (world_finite && view_proj_valid && IsMatrixValidAndNonDegenerate(view_proj)) {
        const float wx = world_pos[0];
        const float wy = world_pos[1];
        const float wz = world_pos[2];

        const float w_col_norm = view_proj[3] * view_proj[3] +
                                 view_proj[7] * view_proj[7] +
                                 view_proj[11] * view_proj[11];
        const float w_row_norm = view_proj[12] * view_proj[12] +
                                 view_proj[13] * view_proj[13] +
                                 view_proj[14] * view_proj[14];
        const bool row_major_mul_col_vec =
            (w_col_norm < 1.0e-6f && std::fabs(view_proj[15]) < 1.0e-6f) ||
            (w_col_norm < 1.0e-4f && w_row_norm > 0.25f);

        float clip_x = 0.0f, clip_y = 0.0f, clip_w = 0.0f;
        if (!row_major_mul_col_vec) {
            clip_x = wx * view_proj[0] + wy * view_proj[4] + wz * view_proj[8] + view_proj[12];
            clip_y = wx * view_proj[1] + wy * view_proj[5] + wz * view_proj[9] + view_proj[13];
            clip_w = wx * view_proj[3] + wy * view_proj[7] + wz * view_proj[11] + view_proj[15];
        } else {
            clip_x = view_proj[0] * wx + view_proj[1] * wy + view_proj[2] * wz + view_proj[3];
            clip_y = view_proj[4] * wx + view_proj[5] * wy + view_proj[6] * wz + view_proj[7];
            clip_w = view_proj[12] * wx + view_proj[13] * wy + view_proj[14] * wz + view_proj[15];
        }

        if (std::isfinite(clip_x) && std::isfinite(clip_y) && std::isfinite(clip_w)) {
            out.valid = true;
            if (clip_w > 0.05f) {
                const float inv_w = 1.0f / clip_w;
                const float ndc_x = clip_x * inv_w;
                const float ndc_y = clip_y * inv_w;
                out.sx = (ndc_x * 0.5f + 0.5f) * viewport_w;
                out.sy = (0.5f - ndc_y * 0.5f) * viewport_h;
                if (std::isfinite(out.sx) && std::isfinite(out.sy) &&
                    out.sx >= margin_x && out.sx <= viewport_w - margin_x &&
                    out.sy >= margin_y && out.sy <= viewport_h - margin_y) {
                    out.on_screen = true;
                } else {
                    out.on_screen = false;
                    float dx = ClampFloat(out.sx, -viewport_w * 4.0f, viewport_w * 5.0f) - cx;
                    float dy = ClampFloat(out.sy, -viewport_h * 4.0f, viewport_h * 5.0f) - cy;
                    if (dx * dx + dy * dy < 1e-3f) dy = 1.0f;
                    out.edge_angle_rad = std::atan2(dy, dx);
                }
                return out;
            } else {
                out.on_screen = false;
                const float dir_x = clip_x;
                const float dir_y = std::fabs(clip_y) + 0.35f * (std::fabs(clip_x) + 1.0f);
                out.edge_angle_rad = std::atan2(dir_y, dir_x);
                out.sx = cx + std::cos(out.edge_angle_rad) * viewport_w * 0.4f;
                out.sy = cy + std::sin(out.edge_angle_rad) * viewport_h * 0.4f;
                return out;
            }
        }
    }

    // 实机活体目标在相机矩阵失效或世界坐标非法时绝不回退到旧像素坐标或编造伪角度
    return out;
}

struct EquipHashEnEntry {
    std::uint64_t hash;
    const char*   en;
};

constexpr EquipHashEnEntry kEquipHashEnTable[] = {
    {0x51F50D6321F52F3DULL, "C4 Detonator"},
    {0x006E44327BB953FEULL, "GL-15 Evictor"},
    {0x615317D300C48763ULL, "GL-15 Evictor"},
    {0xA8CFFB316F0B5C5FULL, "AC-8 Autocannon"},
    {0x9F80D67A12A7E40FULL, "GR-8 Recoilless Rifle"},
    {0x25AA2FD4643CF4EEULL, "FAF-14 Spear"},
    {0x26E40437EA275296ULL, "RL-77 Airburst Rocket"},
    {0xCC786F6491FE7E65ULL, "StA-X3 W.A.S.P."},
    {0x43A58CB89CFA197CULL, "M-1000 Maxigun"},
    {0x0736BEE2D6328726ULL, "EXO-51 Lumberer Exosuit: Left arm"},
    {0x78A8185F63A70795ULL, "B/FLAM-80 Cremator"},
    {0xCB2F401FA0C967B9ULL, "B/FLAM-80 Cremator"},
    {0x88C2D09AD85A7C9FULL, "GL-28 Belt-Fed Grenade Launcher"},
    {0x2B255A29AB3F9D8AULL, "GL-28 Belt-Fed Grenade Launcher"},
    {0xB814EECE17533BC4ULL, "AMW-20 Apex"},
    {0x11C27D3BABB38956ULL, "MG-43 Machine Gun"},
    {0x587878FB76F4B9B1ULL, "MG-43 Machine Gun"},
    {0x89C5493E08CA4207ULL, "APW-1 Anti-Materiel Rifle"},
    {0xA6A735ACCB4A327FULL, "M-105 Stalwart"},
    {0xB43235DBD493750CULL, "M-105 Stalwart"},
    {0xB9606C5AAB32C3C2ULL, "M-105 Stalwart"},
    {0xD53EE03481AE73FDULL, "M-105 Stalwart"},
    {0x70EA67DEAE45B9E9ULL, "M-105 Stalwart"},
    {0x80932FA0ED6901D3ULL, "EAT-17 Expendable AT"},
    {0x5C54E81A4AAA31FCULL, "EAT-17 Expendable AT"},
    {0x443110BD9FC09E0AULL, "EAT-17 Expendable AT"},
    {0x4A76260116B8F806ULL, "EAT-17 Expendable AT"},
    {0xADFC6698BC499B11ULL, "EAT-17 Expendable AT"},
    {0x7617642765AC38C7ULL, "EAT-411 Leveller"},
    {0xB2B5E0D185605F9EULL, "EAT-700 Napalm"},
    {0x5990123D142B16CBULL, "MLS-4X Commando"},
    {0x2E9D0BDC48B09E60ULL, "RS-422 Railgun"},
    {0x39AB99895147A3BFULL, "FLAM-40 Flamethrower"},
    {0x085C1EDB038EC24EULL, "M-102 Gunner FRV: Gun"},
    {0x2152D5147B0AC418ULL, "MG-206 Heavy MG"},
    {0xCD00BDC1149C2928ULL, "MG-206 Heavy MG"},
    {0xB16C9D490AA59B77ULL, "MGX-42 Bullet Storm"},
    {0x02EECD0B1FA49630ULL, "GL-21 Grenade Launcher"},
    {0xFE3B29B2CFA63F9BULL, "GL-52 De-Escalator"},
    {0x15F48049A6EE1C39ULL, "GL-52 De-Escalator"},
    {0xD54B9505C0F72873ULL, "LAS-98 Laser Cannon"},
    {0x1980D92B619FF5FEULL, "LAS-98 Laser Cannon (crewed mount)"},
    {0x56070F36CFFFA8A8ULL, "A/LAS-98 Laser Sentry"},
    {0x35A61296619CC47EULL, "LAS-99 Quasar Cannon"},
    {0x73D84EAAE8C75342ULL, "LAS-44 Nova"},
    {0x96DE9CD50F7306E6ULL, "ARC-3 Arc Thrower"},
    {0x88F61AFFF48AC8A4ULL, "TX-41 Sterilizer"},
    {0x52071F49263415E4ULL, "SG-88 Break-Action Shotgun"},
    {0xE8D5F49AD7780E54ULL, "PLAS-45 Epoch"},
    {0x3828E2051AA9E897ULL, "S-11 Speargun"},
    {0x5CAF553BA7EA1429ULL, "S-11 Speargun"},
    {0xDE18775FA447A9BFULL, "MS-11 Solo Silo"},
    {0xDDDB2910FF2B24E9ULL, "MS-11 Solo Silo"},
    // Backpacks
    {0x4EF9A47109239A58ULL, "B-1 Supply Pack"},
    {0x0A55E504092B981DULL, "Medic Backpack"},
    {0x2A18F81C44A26771ULL, "B/MD C4 Pack"},
    {0x9B75217D8312DD67ULL, "B/MD C4 Pack"},
    {0x0AC9CDDBE8C64851ULL, "B/MD C4 Pack"},
    {0x12C8D71AC3897A5CULL, "SH-32 Shield Pack"},
    {0xA4E796F84801B40AULL, "SH-51 Directional Shield"},
    {0xB56FA3F5510000ABULL, "SH-51 Directional Shield"},
    {0xB05F59624BD97C03ULL, "Heir Apparent Pack"},
    {0x59C5CA839449B379ULL, "LIFT-850 Jump Pack"},
    {0x5EC80F4F1CDB66CFULL, "LIFT-860 Hover Pack"},
    {0x255EBC5767D7CEECULL, "AX/AR-23 Guard Dog"},
    {0xAF9B683CCB6DDC02ULL, "AX/LAS-5 Rover"},
    {0xBFFCB4CD971A8EDAULL, "AX/TX-13 Dog Breath"},
    {0x3015626AA69F8D4DULL, "AX/FLAM-75 Hot Dog"},
    {0xC28DA712B12E3DFAULL, "AX/ARC-3 Guard Dog"},
    {0xDFC8B9519169B67AULL, "AX Guard Dog Pack"},
    {0xE88A5AA58ABB9D81ULL, "AX Guard Dog Pack"},
    {0xE60AE045E0090F4CULL, "AC-8 Ammo Pack"},
    {0x96DFC6542AA22980ULL, "GR-8 Ammo Pack"},
    {0x8EC3026B5F2E579AULL, "FAF-14 Ammo Pack"},
    {0xE75CD68E858A12ACULL, "RL-77 Ammo Pack"},
    {0xB8FEB0CC191C1EF3ULL, "W.A.S.P. Ammo Pack"},
    {0x056DE1C5E21E723EULL, "M-1000 Ammo Pack"},
    {0x43EB1C3C1A1860E0ULL, "B/FLAM-80 Fuel Pack"},
    {0xBB4B15B588F974FDULL, "GL-28 Ammo Pack"},
    {0x0949EEB3DC920324ULL, "AMW-20 Apex Ammo Pack"},
    {0x9ACE8638421ABC8EULL, "B-100 Hellbomb Pack"},
    {0x77C52E494527AA8AULL, "B-100 Hellbomb Pack"},
    {0xB49756795D9B0E68ULL, "LIFT-182 Warp Pack"},
    {0x967ED15E0BAE363BULL, "SH-20 Ballistic Shield"},
    {0x5F9AEAC72B738298ULL, "SH-20 Ballistic Shield"},
    {0xF5C67AED5CB5ACA0ULL, "SH-20 Ballistic Shield"},
};

struct EquipZhEnEntry {
    const char* zh_prefix;
    const char* en;
};

constexpr EquipZhEnEntry kEquipZhEnTable[] = {
    {"C4 无线引爆器",       "C4 Detonator"},
    {"B/MD C4",             "B/MD C4 Pack"},
    {"C4 遥控炸药",         "B/MD C4 Pack"},
    {"B-1 补给背包",        "B-1 Supply Pack"},
    {"战地医疗支援背包",    "Medic Backpack"},
    {"空补给背包",          "Supply Pack"},
    {"空弹 EAT-17",         "EAT-17 Expendable AT"},
    {"EAT-17",              "EAT-17 Expendable AT"},
    {"EAT-411",             "EAT-411 Leveller"},
    {"EAT-700",             "EAT-700 Napalm"},
    {"GR-8 无后坐力炮",     "GR-8 Recoilless Rifle"},
    {"GR-8 无后坐力弹药包", "GR-8 Ammo Pack"},
    {"AC-8 机炮弹药包",     "AC-8 Ammo Pack"},
    {"AC-8 机炮",           "AC-8 Autocannon"},
    {"FAF-14 飞矛导弹包",   "FAF-14 Ammo Pack"},
    {"FAF-14 飞矛",         "FAF-14 Spear"},
    {"RL-77 空爆火箭包",    "RL-77 Ammo Pack"},
    {"RL-77 空爆",          "RL-77 Airburst Rocket"},
    {"StA-X3 W.A.S.P.",     "StA-X3 W.A.S.P."},
    {"W.A.S.P. 弹药包",     "W.A.S.P. Ammo Pack"},
    {"M-1000",              "M-1000 Maxigun"},
    {"EXO-51",              "EXO-51 Lumberer Exosuit: Left arm"},
    {"B/FLAM-80 燃料背包",  "B/FLAM-80 Fuel Pack"},
    {"B/FLAM-80",           "B/FLAM-80 Cremator"},
    {"GL-28 榴弹弹链包",    "GL-28 Ammo Pack"},
    {"GL-28",               "GL-28 Belt-Fed Grenade Launcher"},
    {"AMW-20 尖峰弹药包",   "AMW-20 Apex Ammo Pack"},
    {"AMW-20",              "AMW-20 Apex"},
    {"MG-43",               "MG-43 Machine Gun"},
    {"APW-1",               "APW-1 Anti-Materiel Rifle"},
    {"M-105",               "M-105 Stalwart"},
    {"MLS-4X",              "MLS-4X Commando"},
    {"RS-422",              "RS-422 Railgun"},
    {"FLAM-40",             "FLAM-40 Flamethrower"},
    {"MG-206",              "MG-206 Heavy MG"},
    {"MGX-42",              "MGX-42 Bullet Storm"},
    {"GL-21",               "GL-21 Grenade Launcher"},
    {"GL-52",               "GL-52 De-Escalator"},
    {"GL-15",               "GL-15 Evictor"},
    {"LAS-98",              "LAS-98 Laser Cannon"},
    {"LAS-99",              "LAS-99 Quasar Cannon"},
    {"LAS-44",              "LAS-44 Nova"},
    {"ARC-3",               "ARC-3 Arc Thrower"},
    {"TX-41",               "TX-41 Sterilizer"},
    {"SG-88",               "SG-88 Break-Action Shotgun"},
    {"PLAS-45",             "PLAS-45 Epoch"},
    {"S-11",                "S-11 Speargun"},
    {"MS-11",               "MS-11 Solo Silo"},
    {"SH-32",               "SH-32 Shield Pack"},
    {"SH-51",               "SH-51 Directional Shield"},
    {"SH-20",               "SH-20 Ballistic Shield"},
    {"LIFT-850",            "LIFT-850 Jump Pack"},
    {"LIFT-860",            "LIFT-860 Hover Pack"},
    {"LIFT-182",            "LIFT-182 Warp Pack"},
    {"B-100",               "B-100 Hellbomb Pack"},
    {"AX/AR-23",            "AX/AR-23 Guard Dog"},
    {"AX/LAS-5",            "AX/LAS-5 Rover"},
    {"AX/TX-13",            "AX/TX-13 Dog Breath"},
    {"AX/FLAM-75",          "AX/FLAM-75 Hot Dog"},
    {"AX/ARC-3",            "AX/ARC-3 Guard Dog"},
    {"AX 护卫犬",           "AX Guard Dog Pack"},
    {"继任者护盾",          "Heir Apparent Pack"},
    {"支援弹药背包",        "Support Ammo Pack"},
};

[[nodiscard]] bool StartsWithCStr(const char* s, const char* prefix) noexcept {
    if (!s || !prefix) return false;
    while (*prefix != '\0') {
        if (*s != *prefix) return false;
        ++s;
        ++prefix;
    }
    return true;
}

[[nodiscard]] const char* TranslateEmptyEquipmentName(
    std::uint64_t item_hash,
    const char* raw_zh,
    bool is_backpack,
    bool lang_en,
    char (&out_buf)[64]) noexcept {
    out_buf[0] = '\0';
    if (!lang_en) {
        if (raw_zh && raw_zh[0] != '\0') {
            if (item_hash == 0xB814EECE17533BC4ULL && StartsWithCStr(raw_zh, "AMW-20 尖峰发射器")) {
                CopyUtf8ToFixedArray(out_buf, "AMW-20 尖峰", sizeof(out_buf));
                return out_buf;
            }
            CopyUtf8ToFixedArray(out_buf, raw_zh, sizeof(out_buf));
            return out_buf;
        }
#if IF_KILL_HUD_HAS_EMBEDDED_TEXTURES && ICEFEATHER_TEXTURES_HAS_COMPLETE_CATALOG
        if (item_hash != 0ULL) {
            if (const char* cat_zh = textures::complete_catalog::LookupCatalogNameZh(item_hash)) {
                if (cat_zh[0] != '\0') {
                    CopyUtf8ToFixedArray(out_buf, cat_zh, sizeof(out_buf));
                    return out_buf;
                }
            }
        }
#endif
        return is_backpack ? "支援背包" : "支援武器";
    }

    const char* en_name = nullptr;
    if (item_hash != 0ULL) {
        for (const auto& e : kEquipHashEnTable) {
            if (e.hash == item_hash) {
                en_name = e.en;
                break;
            }
        }
#if IF_KILL_HUD_HAS_EMBEDDED_TEXTURES && ICEFEATHER_TEXTURES_HAS_COMPLETE_CATALOG
        if (en_name == nullptr) {
            if (const char* cat_en = textures::complete_catalog::LookupCatalogNameEn(item_hash)) {
                if (cat_en[0] != '\0') en_name = cat_en;
            }
        }
#endif
#if IF_KILL_HUD_HAS_CATALOG
        if (en_name == nullptr) {
            if (const auto* w = hd2_catalog::FindWeapon(item_hash)) {
                if (w->name_en && w->name_en[0] != '\0') en_name = w->name_en;
            }
        }
        if (en_name == nullptr) {
            if (const auto* ent = hd2_catalog::FindEntity(item_hash)) {
                if (ent->name_en && ent->name_en[0] != '\0') en_name = ent->name_en;
            }
        }
#endif
    }
    if (en_name == nullptr && raw_zh && raw_zh[0] != '\0') {
        for (const auto& e : kEquipZhEnTable) {
            if (StartsWithCStr(raw_zh, e.zh_prefix)) {
                en_name = e.en;
                break;
            }
        }
        if (en_name == nullptr && !HasNonAsciiBytes(raw_zh)) {
            CopyUtf8ToFixedArray(out_buf, raw_zh, sizeof(out_buf));
            return out_buf;
        }
    }
    if (en_name != nullptr) {
        CopyUtf8ToFixedArray(out_buf, en_name, sizeof(out_buf));
        if (raw_zh && std::strstr(raw_zh, "[演示]") != nullptr &&
            std::strlen(out_buf) + 7u < sizeof(out_buf)) {
            std::strcat(out_buf, " [DEMO]");
        }
        return out_buf;
    }
    return is_backpack ? "BACKPACK" : "SUPPORT WEAPON";
}

struct HeavyKillTrackInfo {
    bool          has_local{false};
    std::int32_t  local_heavy{0};
    std::uint64_t local_top_hash{0ULL};
    const char*   local_top_zh{nullptr};
    std::int32_t  slot_heavy[kMaxSquadMembers]{};
    bool          slot_valid[kMaxSquadMembers]{};
};

[[nodiscard]] HeavyKillTrackInfo ExtractHeavyKillTrackInfo(const WorldHudFrameSnapshot& snapshot) noexcept {
    HeavyKillTrackInfo info{};
    for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
        if (snapshot.kill_stats[i].valid) {
            const std::int32_t sl = std::clamp<std::int32_t>(snapshot.kill_stats[i].slot_index, 0, 3);
            const std::int32_t hv = std::max(0, snapshot.kill_stats[i].heavy_kills);
            info.slot_valid[sl] = true;
            info.slot_heavy[sl] = std::max(info.slot_heavy[sl], hv);
        }
        if (snapshot.squad[i].valid && snapshot.squad[i].is_local) {
            info.has_local = true;
            const std::int32_t sl = std::clamp<std::int32_t>(snapshot.squad[i].slot_index, 0, 3);
            const PlayerKillStats* matched_ks = nullptr;
            for (std::size_t k = 0; k < kMaxSquadMembers; ++k) {
                if (snapshot.kill_stats[k].valid &&
                    std::clamp<std::int32_t>(snapshot.kill_stats[k].slot_index, 0, 3) == sl) {
                    matched_ks = &snapshot.kill_stats[k];
                    break;
                }
            }
            if (!matched_ks) {
                matched_ks = &snapshot.kill_stats[sl];
            }
            info.local_heavy = std::max(0, matched_ks->heavy_kills);
            if (matched_ks->top_heavies[0].count > 0 &&
                matched_ks->top_heavies[0].name_zh[0] != '\0') {
                info.local_top_hash = matched_ks->top_heavies[0].type_hash;
                info.local_top_zh   = matched_ks->top_heavies[0].name_zh;
            }
        }
    }
    if (!info.has_local) {
        for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
            if (info.slot_valid[i]) {
                info.local_heavy = info.slot_heavy[i];
                if (snapshot.kill_stats[i].top_heavies[0].count > 0 &&
                    snapshot.kill_stats[i].top_heavies[0].name_zh[0] != '\0') {
                    info.local_top_hash = snapshot.kill_stats[i].top_heavies[0].type_hash;
                    info.local_top_zh   = snapshot.kill_stats[i].top_heavies[0].name_zh;
                }
                break;
            }
        }
    }
    return info;
}

} // namespace

// ============================================================================
// 六、双语敌种译名解析器（公开静态工具）
// ============================================================================

const char* KillAndMarkersHudRenderer::TranslateEnemyName(
    std::uint64_t type_hash,
    const char* raw_zh,
    const char* raw_en,
    bool lang_en,
    char (&out_fallback_buf)[64]) noexcept {
    out_fallback_buf[0] = '\0';

    const EnemyHashI18nEntry* by_hash = FindEnemyI18nByHash(type_hash);
    const EnemyNameI18nEntry* by_en   = FindEnemyI18nByNormalizedKey(raw_en);
    const EnemyNameI18nEntry* by_zh_k = (!HasNonAsciiBytes(raw_zh)) ? FindEnemyI18nByNormalizedKey(raw_zh) : nullptr;

    if (lang_en) {
        if (by_en && by_en->en && by_en->en[0] != '\0') return by_en->en;
        if (by_zh_k && by_zh_k->en && by_zh_k->en[0] != '\0') return by_zh_k->en;
        if (by_hash && by_hash->en && by_hash->en[0] != '\0') return by_hash->en;
        if (raw_en && raw_en[0] != '\0' && raw_en[0] != '?') {
            CopyUtf8ToFixedArray(out_fallback_buf, raw_en, 48);
            return out_fallback_buf;
        }
        if (raw_zh && raw_zh[0] != '\0') {
            if (const char* mapped_en = FindEnglishByZh(raw_zh)) {
                return mapped_en;
            }
            if (!HasNonAsciiBytes(raw_zh)) {
                CopyUtf8ToFixedArray(out_fallback_buf, raw_zh, 48);
                return out_fallback_buf;
            }
        }
        return "Unknown Unit";
    }

    // 中文模式 (lang_en == false)
    if (by_en && by_en->zh && by_en->zh[0] != '\0') return by_en->zh;
    if (by_zh_k && by_zh_k->zh && by_zh_k->zh[0] != '\0') return by_zh_k->zh;
    if (by_hash && by_hash->zh && by_hash->zh[0] != '\0') return by_hash->zh;
    if (raw_zh && raw_zh[0] != '\0') {
        CopyUtf8ToFixedArray(out_fallback_buf, raw_zh, 48);
        return out_fallback_buf;
    }
    if (raw_en && raw_en[0] != '\0') {
        CopyUtf8ToFixedArray(out_fallback_buf, raw_en, 48);
        return out_fallback_buf;
    }
    if (type_hash != 0ULL) {
        StackText<64> unk{};
        unk.AppendLiteral("未知单位·");
        constexpr char kHex[] = "0123456789ABCDEF";
        const std::uint16_t tail = static_cast<std::uint16_t>(type_hash & 0xFFFFULL);
        unk.AppendChar(kHex[(tail >> 12) & 0xFu]);
        unk.AppendChar(kHex[(tail >> 8)  & 0xFu]);
        unk.AppendChar(kHex[(tail >> 4)  & 0xFu]);
        unk.AppendChar(kHex[tail         & 0xFu]);
        std::memcpy(out_fallback_buf, unk.buf, unk.len + 1);
        return out_fallback_buf;
    }
    return "未知单位";
}

// ============================================================================
// 七、KillAndMarkersHudRenderer 核心生命周期
// ============================================================================

void KillAndMarkersHudRenderer::Reset() noexcept {
    anim_time_sec_               = 0.0f;
    baseline_initialized_        = false;
    last_eagle_suggested_        = false;
    eagle_suggest_cooldown_sec_  = 0.0f;
    last_eagle_triggered_count_  = 0;
    last_supply_triggered_count_ = 0;
    last_local_heavy_kills_      = 0;
    for (auto& v : last_slot_heavy_kills_) {
        v = 0;
    }
    last_phase_                  = GamePhase::Unknown;
    last_heavy_notice_test_seq_  = 0u;
    last_test_toast_seq_         = 0u;
    heavy_notice_test_cycle_     = 0u;
    mvp_cache_                   = CachedMvpState{};
    for (auto& slot : toasts_) {
        slot = ToastSlot{};
    }
    for (auto& hn : heavy_notices_) {
        hn = HeavyNoticeCard{};
    }
}

void KillAndMarkersHudRenderer::PushToast(
    ToastKind kind,
    const char* title_utf8,
    const char* detail_utf8,
    ImU32 accent_col,
    float duration_sec) noexcept {
    const float clean_dur = ClampFloat(duration_sec, 0.8f, 10.0f);
    for (auto& slot : toasts_) {
        if (slot.active && slot.kind == kind) {
            slot.pending_reveal = false;
            slot.remaining_sec  = clean_dur;
            slot.duration_sec   = clean_dur;
            slot.wall_age_sec   = 0.0f;
            slot.accent_col     = accent_col;
            CopyUtf8ToFixedArray(slot.title_utf8, title_utf8);
            CopyUtf8ToFixedArray(slot.detail_utf8, detail_utf8);
            return;
        }
    }

    std::size_t target_idx = 0;
    float       min_rem    = 1e9f;
    for (std::size_t i = 0; i < kMaxToastSlots; ++i) {
        if (!toasts_[i].active) {
            target_idx = i;
            break;
        }
        if (toasts_[i].remaining_sec < min_rem) {
            min_rem    = toasts_[i].remaining_sec;
            target_idx = i;
        }
    }

    ToastSlot& dst     = toasts_[target_idx];
    dst.active         = true;
    dst.pending_reveal = false;
    dst.kind           = kind;
    dst.remaining_sec  = clean_dur;
    dst.duration_sec   = clean_dur;
    dst.wall_age_sec   = 0.0f;
    dst.accent_col     = accent_col;
    CopyUtf8ToFixedArray(dst.title_utf8, title_utf8);
    CopyUtf8ToFixedArray(dst.detail_utf8, detail_utf8);
}

void KillAndMarkersHudRenderer::PushHeavyMilestoneNotice(
    std::int32_t count,
    std::uint64_t type_hash,
    const char* name_zh,
    const char* name_en,
    float hold_sec,
    float fade_sec,
    bool is_test) noexcept {
    std::size_t slot_idx = 0;
    bool        found    = false;
    for (std::size_t i = 0; i < kMaxHeavyNotices; ++i) {
        if (!heavy_notices_[i].active) {
            slot_idx = i;
            found    = true;
            break;
        }
    }
    if (!found) {
        // 3 个槽已满：淘汰展示最久的一张
        float max_age = -1.0f;
        for (std::size_t i = 0; i < kMaxHeavyNotices; ++i) {
            if (heavy_notices_[i].elapsed_sec > max_age) {
                max_age  = heavy_notices_[i].elapsed_sec;
                slot_idx = i;
            }
        }
    }

    HeavyNoticeCard& c = heavy_notices_[slot_idx];
    c.active         = true;
    c.pending_reveal = false;
    c.is_test        = is_test;
    c.elapsed_sec    = 0.0f;
    c.wall_age_sec   = 0.0f;
    c.hold_sec       = ClampFloat(hold_sec, 1.0f, 30.0f);
    c.fade_sec       = ClampFloat(fade_sec, 0.0f, 10.0f);
    c.count          = count;
    c.type_hash      = type_hash;
    CopyUtf8ToFixedArray(c.name_zh, name_zh ? name_zh : "重甲单位", 48);
    CopyUtf8ToFixedArray(c.name_en, name_en ? name_en : "", 48);
}

bool KillAndMarkersHudRenderer::HasWork(
    const WorldHudFrameSnapshot& snapshot,
    const Settings& settings) const noexcept {
    if (!settings.master.enabled) {
        return false;
    }

    // ESC 暂停/模组菜单打开且未按住 Tab 透视预览时：0.000ms 隐藏防遮挡（即使开启 preview_mock_data 也在菜单内松开 Tab 时避让）
    if (snapshot.in_pause_or_mod_menu && !snapshot.tab_held) {
        return false;
    }

    const bool has_pending_test_seq =
        (snapshot.heavy_notice_test_seq != 0u && snapshot.heavy_notice_test_seq != last_heavy_notice_test_seq_) ||
        (snapshot.test_toast_seq != 0u && snapshot.test_toast_seq != last_test_toast_seq_);
    bool has_active_toast_or_notice = false;
    for (const auto& slot : toasts_) {
        if (slot.active) {
            has_active_toast_or_notice = true;
            break;
        }
    }
    if (!has_active_toast_or_notice) {
        for (const auto& hn : heavy_notices_) {
            if (hn.active) {
                has_active_toast_or_notice = true;
                break;
            }
        }
    }

    bool has_demo_empty_marker   = false;
    bool has_visible_empty_item  = false;
    if (IsEmpty3DOverlayActive(settings) && snapshot.empty_weapon_count > 0) {
        const std::int32_t ew_count = std::clamp<std::int32_t>(
            snapshot.empty_weapon_count, 0, static_cast<std::int32_t>(kMaxEmptySupportWeapons));
        const float max_dist_m = ClampFloat(settings.empty.max_distance_m, 10.0f, 150.0f);
        for (std::int32_t i = 0; i < ew_count; ++i) {
            const EmptySupportWeaponItem& ew = snapshot.empty_weapons[i];
            if (!ClassifyGearMarkerVisual(ew, settings.empty).visible) continue;
            const float dist_m = SanitizeFloat(ew.distance_m, -1.0f);
            if (dist_m < 0.0f || dist_m > max_dist_m) continue;
            has_visible_empty_item = true;
            if (ew.unit_ref == 0ULL &&
                ew.on_screen &&
                std::isfinite(ew.screen_x) && std::isfinite(ew.screen_y) &&
                ew.screen_x > 0.0f && ew.screen_x <= 1.0f &&
                ew.screen_y > 0.0f && ew.screen_y <= 1.0f) {
                has_demo_empty_marker = true;
            }
        }
    }
    if (!has_visible_empty_item && IsNativeMinimapOverlayReady(settings, snapshot) && snapshot.empty_weapon_count > 0) {
        const std::int32_t ew_count = std::clamp<std::int32_t>(
            snapshot.empty_weapon_count, 0, static_cast<std::int32_t>(kMaxEmptySupportWeapons));
        const bool has_ref_pos = std::isfinite(snapshot.camera_pos[0]) &&
                                 std::isfinite(snapshot.camera_pos[1]) &&
                                 std::isfinite(snapshot.camera_pos[2]) &&
                                 (std::fabs(snapshot.camera_pos[0]) + std::fabs(snapshot.camera_pos[1]) + std::fabs(snapshot.camera_pos[2]) > 0.01f);
        const float* ref_pos = has_ref_pos ? snapshot.camera_pos : nullptr;
        for (std::int32_t i = 0; i < ew_count; ++i) {
            if (ShouldDrawMinimapItem(snapshot.empty_weapons[i], settings.empty, ref_pos)) {
                has_visible_empty_item = true;
                break;
            }
        }
    }

    // 活跃自检吐司 / 重甲测试卡片 / 演示空弹标记：即使在舰桥 hide_in_bridge 也立即放行绘制
    if (has_pending_test_seq || has_active_toast_or_notice || has_demo_empty_marker) {
        return true;
    }

    const float mvp_rem = SanitizeFloat(snapshot.mvp_show_remaining_sec, 0.0f);
    const bool mvp_window_active =
        settings.master.mod_kill && settings.kill.show_mvp &&
        !snapshot.mvp_window_expired && (mvp_rem > 0.0f) &&
        (ResolveKillTextOpacityPct(settings.kill) > 0.1f);

    // 结算 10 秒 MVP 横幅在有效剩余倒计时内即使切回舰桥 + hide_in_bridge 也必须播完
    if (mvp_window_active) {
        return true;
    }

    const bool preview_override = settings.squad.preview_mock_data || snapshot.tab_held;

    if (snapshot.phase == GamePhase::ShipBridge && settings.master.hide_in_bridge && !preview_override) {
        return false;
    }

    if ((snapshot.phase == GamePhase::Unknown || snapshot.phase == GamePhase::Loading) && !preview_override) {
        return false;
    }

    if (IsKillPanelActive(settings, snapshot)) {
        return true;
    }

    if (has_visible_empty_item) {
        return true;
    }

    if (config::IsProximityModuleActive(settings) &&
        (settings.proximity.show_offscreen_arrows || settings.proximity.show_urgent_banner) &&
        snapshot.threat_count > 0) {
        return true;
    }

    if ((config::IsEagleModuleActive(settings) && settings.eagle.toast_enabled) ||
        (config::IsSupplyModuleActive(settings) && settings.supply.toast_enabled) ||
        (settings.master.mod_kill && settings.kill.heavy_notice_enabled)) {
        if (!baseline_initialized_ ||
            snapshot.eagle_rearm_triggered_count != last_eagle_triggered_count_ ||
            snapshot.auto_supply_triggered_count != last_supply_triggered_count_ ||
            snapshot.eagle_rearm_suggested != last_eagle_suggested_ ||
            (last_phase_ != GamePhase::InMission && snapshot.phase == GamePhase::InMission)) {
            return true;
        }
        if (settings.master.mod_kill && settings.kill.heavy_notice_enabled) {
            const HeavyKillTrackInfo hk = ExtractHeavyKillTrackInfo(snapshot);
            if (hk.has_local) {
                if (hk.local_heavy < last_local_heavy_kills_ ||
                    (hk.local_heavy > last_local_heavy_kills_ &&
                     (hk.local_heavy / 10) > (last_local_heavy_kills_ / 10))) {
                    return true;
                }
            } else {
                for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
                    if (!hk.slot_valid[i]) continue;
                    if (hk.slot_heavy[i] < last_slot_heavy_kills_[i] ||
                        (hk.slot_heavy[i] > last_slot_heavy_kills_[i] &&
                         (hk.slot_heavy[i] / 10) > (last_slot_heavy_kills_[i] / 10))) {
                        return true;
                    }
                }
            }
        }
    }

    return false;
}

void KillAndMarkersHudRenderer::Render(
    ImDrawList* draw_list,
    float viewport_w,
    float viewport_h,
    float dt_sec,
    const WorldHudFrameSnapshot& snapshot,
    const Settings& settings,
    const KillAndMarkersHudTextures* override_textures) noexcept {
    if (draw_list == nullptr || !settings.master.enabled) {
        return;
    }

    // ESC 暂停/模组菜单打开且未按住 Tab 透视预览时立即隐藏战斗 HUD，绝不遮挡菜单顶部（即使开启 preview_mock_data 也避让）
    if (snapshot.in_pause_or_mod_menu && !snapshot.tab_held) {
        return;
    }

    const float clean_vw = ClampFloat(SanitizeFloat(viewport_w, 0.0f), 0.0f, kCoordMax);
    const float clean_vh = ClampFloat(SanitizeFloat(viewport_h, 0.0f), 0.0f, kCoordMax);
    if (clean_vw < 64.0f || clean_vh < 64.0f) {
        return;
    }

    // Bug #1 修复：绝不直接调用宿主 ImDrawList::VtxBuffer/IdxBuffer/CmdBuffer/_Path/TempBuffer::reserve()，
    // 统一交由标准 ImGui 提交与 PrimReserve 在首帧安全按需扩容
    struct ScopedFillAaGuard {
        ImDrawList*     dl;
        ImDrawListFlags saved;
        explicit ScopedFillAaGuard(ImDrawList* d) noexcept : dl(d), saved(d->Flags) {
            d->Flags &= ~ImDrawListFlags_AntiAliasedFill;
        }
        ~ScopedFillAaGuard() noexcept { dl->Flags = saved; }
    } fill_aa_guard(draw_list);

    const float clean_dt = ClampFloat(dt_sec, 0.0f, 0.25f);
    anim_time_sec_ += clean_dt;
    if (anim_time_sec_ >= 3600.0f) {
        anim_time_sec_ = std::fmod(anim_time_sec_, 3600.0f);
    }

    const float mvp_rem = SanitizeFloat(snapshot.mvp_show_remaining_sec, 0.0f);
    const bool mvp_window_active =
        settings.master.mod_kill && settings.kill.show_mvp &&
        !snapshot.mvp_window_expired && (mvp_rem > 0.0f);

    // 原版 MVP 评选器：优先采用上游快照锁定的 kill_mvp_slot / heavy_mvp_slot；
    // 若上游未提供（如离线单测直接构造快照），则使用内部每 10 秒锁定的评选器；
    // 结算窗口过期或回到舰桥非 MVP 展示态时清零缓存，杜绝跨局残留
    if (snapshot.kill_mvp_slot >= 0 || snapshot.heavy_mvp_slot >= 0) {
        mvp_cache_.initialized     = true;
        mvp_cache_.best_kill_slot  = snapshot.kill_mvp_slot;
        mvp_cache_.best_heavy_slot = snapshot.heavy_mvp_slot;
    } else if (snapshot.mvp_window_expired ||
               (snapshot.phase == GamePhase::ShipBridge && !mvp_window_active)) {
        mvp_cache_.initialized       = false;
        mvp_cache_.refresh_timer_sec = 0.0f;
        mvp_cache_.best_kill_slot    = -1;
        mvp_cache_.best_heavy_slot   = -1;
    } else if (snapshot.phase != GamePhase::PostMissionMvp) {
        mvp_cache_.refresh_timer_sec -= clean_dt;
        if (!mvp_cache_.initialized || mvp_cache_.refresh_timer_sec <= 0.0f) {
            mvp_cache_.initialized       = true;
            mvp_cache_.refresh_timer_sec = 10.0f;
            mvp_cache_.best_kill_slot    = -1;
            mvp_cache_.best_heavy_slot   = -1;
            std::int32_t present = 0;
            std::int32_t best_k  = 0;
            std::int32_t best_h  = 0;
            for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
                if (!snapshot.kill_stats[i].valid && !snapshot.squad[i].valid) continue;
                ++present;
                const std::int32_t slot = snapshot.squad[i].valid ? snapshot.squad[i].slot_index
                                                                  : snapshot.kill_stats[i].slot_index;
                if (snapshot.kill_stats[i].total_kills > best_k) {
                    best_k                    = snapshot.kill_stats[i].total_kills;
                    mvp_cache_.best_kill_slot = slot;
                }
                if (snapshot.kill_stats[i].heavy_kills > best_h) {
                    best_h                     = snapshot.kill_stats[i].heavy_kills;
                    mvp_cache_.best_heavy_slot = slot;
                }
            }
            if (present < 2) {
                mvp_cache_.best_kill_slot  = -1;
                mvp_cache_.best_heavy_slot = -1;
            }
        }
    }

    const bool has_pending_test_seq =
        (snapshot.heavy_notice_test_seq != 0u && snapshot.heavy_notice_test_seq != last_heavy_notice_test_seq_) ||
        (snapshot.test_toast_seq != 0u && snapshot.test_toast_seq != last_test_toast_seq_);
    bool has_active_toast_or_notice = false;
    for (const auto& slot : toasts_) {
        if (slot.active) {
            has_active_toast_or_notice = true;
            break;
        }
    }
    if (!has_active_toast_or_notice) {
        for (const auto& hn : heavy_notices_) {
            if (hn.active) {
                has_active_toast_or_notice = true;
                break;
            }
        }
    }

    bool has_demo_empty_marker = false;
    if (IsEmpty3DOverlayActive(settings) && snapshot.empty_weapon_count > 0) {
        const std::int32_t ew_count = std::clamp<std::int32_t>(
            snapshot.empty_weapon_count, 0, static_cast<std::int32_t>(kMaxEmptySupportWeapons));
        for (std::int32_t i = 0; i < ew_count; ++i) {
            const EmptySupportWeaponItem& ew = snapshot.empty_weapons[i];
            if (!ClassifyGearMarkerVisual(ew, settings.empty).visible) continue;
            if (ew.unit_ref == 0ULL &&
                ew.on_screen &&
                std::isfinite(ew.screen_x) && std::isfinite(ew.screen_y) &&
                ew.screen_x > 0.0f && ew.screen_x <= 1.0f &&
                ew.screen_y > 0.0f && ew.screen_y <= 1.0f) {
                has_demo_empty_marker = true;
                break;
            }
        }
    }

    const bool preview_override = settings.squad.preview_mock_data || snapshot.tab_held;

    if ((snapshot.phase == GamePhase::Unknown || snapshot.phase == GamePhase::Loading) &&
        !mvp_window_active && !preview_override &&
        !has_pending_test_seq && !has_active_toast_or_notice && !has_demo_empty_marker) {
        return;
    }

    const bool hide_combat_on_bridge =
        (snapshot.phase == GamePhase::ShipBridge && settings.master.hide_in_bridge && !preview_override);

    const KillAndMarkersHudTextures& active_tex =
        (override_textures != nullptr) ? *override_textures : textures_;

    // 顶层全视口裁剪强制 intersect=false，彻底免疫同进程外置插件残留局部 ClipRect；退出作用域自动 PopClipRect 复原
    ScopedViewportClipGuard viewport_clip(draw_list, clean_vw, clean_vh, true);

    if (!hide_combat_on_bridge) {
        if (IsEmpty3DOverlayActive(settings)) {
            RenderEmptyWeaponsOverlayImpl(draw_list, clean_vw, clean_vh, snapshot, settings, active_tex);
        }
        if (IsNativeMinimapOverlayReady(settings, snapshot)) {
            RenderNativeMinimapOverlayImpl(draw_list, clean_vw, clean_vh, snapshot, settings, active_tex);
        }

        const bool mvp_drawn = RenderMvpBanner(draw_list, clean_vw, clean_vh, snapshot, settings);

        // 注意：原版 01 声音模块是纯声音报警，默认 show_offscreen_arrows/show_urgent_banner 均为 false，
        // 绝不绘制非原版橙色大框；仅在单测或用户显式开启这两个辅助开关时绘制
        if (config::IsProximityModuleActive(settings) &&
            (settings.proximity.show_offscreen_arrows || settings.proximity.show_urgent_banner)) {
            RenderProximityOverlay(draw_list, clean_vw, clean_vh, snapshot, settings, mvp_drawn);
        }

        if (IsKillPanelActive(settings, snapshot)) {
            RenderKillPanel(draw_list, clean_vw, clean_vh, snapshot, settings, override_textures);
        }

        // 重甲 10 杀里程碑播报与战术吐司独立于击杀主面板显隐（按原版 L5374 规范）
        UpdateAndRenderActionToasts(draw_list, clean_vw, clean_vh, clean_dt, snapshot, settings);
    } else {
        if (mvp_window_active) {
            (void)RenderMvpBanner(draw_list, clean_vw, clean_vh, snapshot, settings);
        }
        if (has_demo_empty_marker) {
            RenderEmptyWeaponsOverlayImpl(draw_list, clean_vw, clean_vh, snapshot, settings, active_tex);
        }
        if (has_pending_test_seq || has_active_toast_or_notice) {
            UpdateAndRenderActionToasts(draw_list, clean_vw, clean_vh, clean_dt, snapshot, settings);
        }
    }
}

// ============================================================================
// 子系统 1A：无背景极简透明版竖排击杀统计面板（纯黑 <-> 全透明线性渐隐）
// ============================================================================
void KillAndMarkersHudRenderer::RenderKillPanel(
    ImDrawList* draw_list,
    float viewport_w,
    float viewport_h,
    const WorldHudFrameSnapshot& snapshot,
    const Settings& settings,
    const KillAndMarkersHudTextures* override_textures) noexcept {
    (void)override_textures;
    if (!draw_list || !settings.master.enabled || !settings.master.mod_kill ||
        !settings.kill.enabled || snapshot.kill_hud_hidden_by_key) {
        return;
    }
    const float clean_vw = ClampFloat(SanitizeFloat(viewport_w, 0.0f), 0.0f, kCoordMax);
    const float clean_vh = ClampFloat(SanitizeFloat(viewport_h, 0.0f), 0.0f, kCoordMax);
    if (clean_vw < 64.0f || clean_vh < 64.0f) {
        return;
    }
    viewport_w = clean_vw;
    viewport_h = clean_vh;
    ScopedViewportClipGuard viewport_clip(draw_list, viewport_w, viewport_h);

    const bool  lang_en  = (settings.master.hud_language == 1);
    const float dpi      = ComputeCanvasScale(viewport_w, viewport_h);
    const float ui_scale = ResolveKillScale(settings.kill);
    const float op_pct   = ResolveKillBgOpacityPct(settings.kill);
    const float txop_pct = ResolveKillTextOpacityPct(settings.kill);

    // 高清 UI 级文字不透明度与高对比黑色描边字影公式（100% 默认即保底 >= 215，0% 无背景雪地场景依然锐利）
    const float tx_base  = ClampFloat(std::min(100.0f, txop_pct) * 0.01f, 0.0f, 1.0f);
    if (tx_base <= 0.001f) {
        return;
    }
    const auto  txa      = static_cast<std::uint8_t>(std::clamp(std::floor(255.0f * tx_base + 0.5f), 0.0f, 255.0f));
    const float txgain   = std::max(1.0f, txop_pct / 100.0f);
    const auto  txshadow = ComputeKillTextShadowAlpha(txop_pct);
    const float sh_shift = ClampFloat(std::floor(ui_scale * dpi + 0.5f), 1.0f, 2.0f);

    // 原版字号基准 (BASE_FS = 24 @ 1080p, ROW_FS = floor(FONT_SIZE * 3 / 4))
    const float font_size = std::max(10.0f, std::floor(24.0f * dpi * ui_scale + 0.5f));
    const float row_fs    = std::max(8.0f,  std::floor(font_size * 0.75f));
    const float pad       = std::max(4.0f,  std::floor(8.0f * dpi + 0.5f));
    const float step      = row_fs + std::max(4.0f, std::floor(8.0f * dpi + 0.5f));
    const float name_gap  = std::max(1.0f,  std::floor(2.0f * dpi + 0.5f));
    const float card_gap  = std::max(3.0f,  std::floor(6.0f * dpi + 0.5f));

    // 1. 整理在队潜兵列 cols[0..ncol-1]（按 P1..P4 升序排列，支持 show_team 仅显示自己）
    struct PlayerColEntry {
        std::int32_t    slot{0};      // 0..3 -> P1..P4
        bool            has_marker{true};
        bool            is_local{false};
        bool            is_placeholder{false};
        const char*     nickname{nullptr};
        PlayerKillStats stats{};
    };

    PlayerColEntry cols[kMaxSquadMembers]{};
    std::int32_t   ncol       = 0;
    const bool     self_only  = !settings.kill.show_team;

    for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
        const SquadMemberSnapshot& sq = snapshot.squad[i];
        const PlayerKillStats&     ks = snapshot.kill_stats[i];
        if (!sq.valid && !ks.valid) continue;

        const std::int32_t slot = std::clamp<std::int32_t>(
            sq.valid ? sq.slot_index : ks.slot_index, 0, 3);
        const bool is_me = sq.valid && sq.is_local;
        if (self_only && !is_me) continue;

        PlayerColEntry& c = cols[ncol++];
        c.slot            = slot;
        c.has_marker      = true;
        c.is_local        = is_me;
        c.is_placeholder  = false;
        c.nickname        = (sq.valid && sq.name_utf8[0] != '\0') ? sq.name_utf8 : nullptr;
        c.stats           = ks;
        c.stats.total_kills    = std::max(0, c.stats.total_kills);
        c.stats.heavy_kills    = std::max(0, c.stats.heavy_kills);
        c.stats.friendly_kills = std::max(0, c.stats.friendly_kills);
        c.stats.deaths         = std::max(0, c.stats.deaths);
    }

    if (ncol == 0 && self_only) {
        // 仅自己模式下尚未匹配到 is_local==true 时：仅保留本机占位符（显示 "--"），绝不借用队友姓名或战绩！
        bool any_squad_or_stat = false;
        for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
            if (snapshot.kill_stats[i].valid || snapshot.squad[i].valid) {
                any_squad_or_stat = true;
                break;
            }
        }
        if (any_squad_or_stat) {
            PlayerColEntry& c = cols[ncol++];
            c.slot            = 0;
            c.has_marker      = false;
            c.is_local        = true;
            c.is_placeholder  = true;
            c.nickname        = nullptr;
            c.stats           = PlayerKillStats{};
        }
    }
    if (ncol == 0) return;

    for (std::int32_t i = 0; i < ncol - 1; ++i) {
        for (std::int32_t j = i + 1; j < ncol; ++j) {
            if (cols[j].slot < cols[i].slot) {
                const PlayerColEntry tmp = cols[i];
                cols[i]                  = cols[j];
                cols[j]                  = tmp;
            }
        }
    }

    // 2. 整理已开启的统计列（总击杀绿 / 重甲橙黄 / 友伤红 / 阵亡青蓝，严格对齐 src_02_kill.lua L5019..5023 & L5080）
    struct StatColSpec {
        int         kind{0}; // 0=kills, 1=heavy, 2=teamkill, 3=deaths
        const char* label{nullptr};
        RgbTriplet  hdr_rgb{};
        RgbTriplet  val_rgb{};
    };
    StatColSpec stat_specs[4]{};
    int         nvis = 0;
    if (settings.kill.show_total_kills) {
        stat_specs[nvis++] = {0, lang_en ? "Kills" : "总击杀", kColGreen, kColGreen};
    }
    if (settings.kill.show_heavy_kills) {
        stat_specs[nvis++] = {1, lang_en ? "Heavy" : "重甲击杀", kColOrange, kColOrange};
    }
    if (settings.kill.show_friendly_kills) {
        stat_specs[nvis++] = {2, lang_en ? "FF" : "友军误杀", kColRed, kColRed};
    }
    if (settings.kill.show_deaths) {
        stat_specs[nvis++] = {3, lang_en ? "Deaths" : "阵亡次数", kColDeath, kColDeath};
    }

    // 3. 构建分隔线下方敌种击杀明细表（同名自动合并、0 杀超 10s 自动隐藏、按总击杀降序排列）
    struct MergedEnemyRow {
        char         display_name[64]{};
        std::int32_t col_kills[kMaxSquadMembers]{};
        std::int32_t total_kills{0};
        bool         is_heavy{false};
    };

    constexpr std::size_t kMaxShownEnemyRows = 28u;
    MergedEnemyRow enemy_list[kMaxShownEnemyRows]{};
    std::int32_t   nlist = 0;

    if (settings.kill.show_heavy_breakdown) {
        auto upsert_enemy_row = [&](const char* disp, const std::int32_t (&per_slot)[kMaxSquadMembers], bool heavy) noexcept {
            if (!disp || disp[0] == '\0') return;
            std::int32_t row_tot = 0;
            std::int32_t mapped_col_kills[kMaxSquadMembers]{};
            for (std::int32_t ci = 0; ci < ncol; ++ci) {
                if (cols[ci].is_placeholder) {
                    mapped_col_kills[ci] = 0;
                    continue;
                }
                const std::int32_t sl = std::clamp(cols[ci].slot, 0, 3);
                const std::int32_t kv = std::max(0, per_slot[sl]);
                mapped_col_kills[ci]  = kv;
                row_tot += kv;
            }
            // 同显示名合并（还原 src_02_kill.lua L4477..4528）
            for (std::int32_t idx = 0; idx < nlist; ++idx) {
                if (CompareCStrUnsigned(enemy_list[idx].display_name, disp) == 0) {
                    for (std::int32_t ci = 0; ci < ncol; ++ci) {
                        enemy_list[idx].col_kills[ci] += mapped_col_kills[ci];
                    }
                    enemy_list[idx].total_kills += row_tot;
                    enemy_list[idx].is_heavy = enemy_list[idx].is_heavy || heavy;
                    return;
                }
            }
            if (static_cast<std::size_t>(nlist) >= kMaxShownEnemyRows) return;
            MergedEnemyRow& dst = enemy_list[nlist++];
            CopyUtf8ToFixedArray(dst.display_name, disp, 63);
            for (std::int32_t ci = 0; ci < ncol; ++ci) {
                dst.col_kills[ci] = mapped_col_kills[ci];
            }
            dst.total_kills = row_tot;
            dst.is_heavy    = heavy;
        };

        const std::int32_t src_cnt = std::clamp<std::int32_t>(
            snapshot.enemy_breakdown_count, 0, static_cast<std::int32_t>(kMaxEnemyBreakdownRows));

        if (src_cnt > 0) {
            for (std::int32_t i = 0; i < src_cnt; ++i) {
                const EnemyKillMatrixRow& src = snapshot.enemy_breakdown[i];
                if (!src.valid) continue;

                std::int32_t eff_slot_kills[kMaxSquadMembers]{};
                std::int32_t all_slots_tot = 0;
                for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
                    eff_slot_kills[s] = std::max(0, src.slot_kills[s]);
                    all_slots_tot += eff_slot_kills[s];
                }
                // 单人 1P 兜底：若该行仅有 total_kills > 0 且四槽分摊均为 0（如结构物拆毁或单测构造行），直接归属唯一在队槽位
                if (ncol == 1 && !cols[0].is_placeholder && all_slots_tot == 0 && src.total_kills > 0) {
                    eff_slot_kills[std::clamp(cols[0].slot, 0, 3)] = src.total_kills;
                }

                std::int32_t check_tot = 0;
                for (std::int32_t ci = 0; ci < ncol; ++ci) {
                    if (cols[ci].is_placeholder) continue;
                    check_tot += eff_slot_kills[std::clamp(cols[ci].slot, 0, 3)];
                }
                // 0 击杀且首次出现已超过 10s 自动隐藏 (HIDE_ZERO_AFTER = 10.0)
                if (check_tot <= 0) {
                    if (self_only) continue;
                    const float age = SanitizeFloat(snapshot.mission_time_sec - src.first_seen_mission_sec, 0.0f);
                    if (age > 10.0f) continue;
                }

                char fb_buf[64]{};
                const char* disp = TranslateEnemyName(src.type_hash, src.name_zh, src.name_en, lang_en, fb_buf);
                upsert_enemy_row(disp, eff_slot_kills, src.is_heavy);
            }
        } else {
            // 回退聚合：从 P1~P4 各槽位的 top_heavies 自动构建多列敌种击杀明细矩阵
            for (std::int32_t ci = 0; ci < ncol; ++ci) {
                if (cols[ci].is_placeholder) continue;
                const std::int32_t sl = std::clamp(cols[ci].slot, 0, 3);
                const PlayerKillStats& ks = cols[ci].stats;
                for (std::size_t k = 0; k < kMaxTopHeavyBreakdown; ++k) {
                    const EnemyKillBreakdownItem& item = ks.top_heavies[k];
                    if (item.count <= 0 || (item.name_zh[0] == '\0' && item.type_hash == 0ULL)) continue;
                    std::int32_t per_slot[kMaxSquadMembers]{};
                    per_slot[sl] = item.count;
                    char fb_buf[64]{};
                    const char* disp = TranslateEnemyName(item.type_hash, item.name_zh, nullptr, lang_en, fb_buf);
                    upsert_enemy_row(disp, per_slot, item.is_heavy);
                }
            }
        }

        // 按总击杀降序排序，同击杀按名称字典序稳定排列 (src_02_kill.lua L4602..4606)
        for (std::int32_t i = 0; i < nlist - 1; ++i) {
            for (std::int32_t j = i + 1; j < nlist; ++j) {
                const bool swap_needed =
                    (enemy_list[j].total_kills > enemy_list[i].total_kills) ||
                    (enemy_list[j].total_kills == enemy_list[i].total_kills &&
                     CompareCStrUnsigned(enemy_list[j].display_name, enemy_list[i].display_name) < 0);
                if (swap_needed) {
                    const MergedEnemyRow tmp = enemy_list[i];
                    enemy_list[i]            = enemy_list[j];
                    enemy_list[j]            = tmp;
                }
            }
        }

        // 视口垂直高度安全裁剪：保证超多敌种及 16:10 (如 1280x800) 分辨率下也不会超出底边或遮挡小队 HUD
        const float max_enemy_rows_f = std::floor((viewport_h * 0.50f) / std::max(10.0f, step));
        const std::int32_t cap_rows  = std::clamp<std::int32_t>(static_cast<std::int32_t>(max_enemy_rows_f), 3, static_cast<std::int32_t>(kMaxShownEnemyRows));
        if (nlist > cap_rows) {
            nlist = cap_rows;
        }
    }

    // 4. 计算 MVP 栏高度与候选徽章 (src_02_kill.lua L4697..4698 & L5048..5064)
    std::int32_t mvp_kill_slot  = -1;
    std::int32_t mvp_heavy_slot = -1;
    if (ncol >= 2 && settings.kill.show_mvp && mvp_cache_.initialized) {
        for (std::int32_t ci = 0; ci < ncol; ++ci) {
            if (cols[ci].slot == mvp_cache_.best_kill_slot)  mvp_kill_slot  = cols[ci].slot;
            if (cols[ci].slot == mvp_cache_.best_heavy_slot) mvp_heavy_slot = cols[ci].slot;
        }
    }
    const float mvp_h = (ncol >= 2 && settings.kill.show_mvp)
                            ? (row_fs + std::max(2.0f, std::floor(4.0f * dpi + 0.5f)))
                            : 0.0f;

    // 5. 计算面板宽度与三段布局尺寸（100% 移植 src_02_kill.lua L4811..4895 & L2383..2396）
    float max_enemy_name_w = MeasureTextWidthSafe(draw_list, row_fs, lang_en ? "TOTAL KILLS" : "总击杀");
    for (std::int32_t i = 0; i < nlist; ++i) {
        const float w = MeasureTextWidthSafe(draw_list, row_fs, enemy_list[i].display_name);
        if (w > max_enemy_name_w) max_enemy_name_w = w;
    }

    const float num_w    = MeasureTextWidthSafe(draw_list, row_fs, "999");
    float       col_w    = num_w + 26.0f * dpi;
    float       name_col = max_enemy_name_w + 12.0f * dpi;

    // 对齐 src_02_kill.lua L4838..4849 面板最大宽度约束与列宽预收缩
    const float width_limit = std::max(300.0f * dpi, std::floor(viewport_w * 0.36f) - 160.0f * dpi);
    {
        const float need = pad * 2.0f + name_col + col_w * static_cast<float>(ncol);
        if (need > width_limit && ncol > 0) {
            const float room = std::max(40.0f * dpi, width_limit - pad * 2.0f - name_col);
            col_w = std::max(30.0f * dpi, std::floor(room / static_cast<float>(ncol)));
        }
    }
    float       panel_w     = pad * 2.0f + name_col + col_w * static_cast<float>(ncol);

    float stat_width = 0.0f;
    for (int c = 0; c < nvis; ++c) {
        stat_width += MeasureTextWidthSafe(draw_list, row_fs, stat_specs[c].label) + 12.0f * dpi;
    }

    float full_name_width = 0.0f;
    StackText<96> player_titles[kMaxSquadMembers]{};
    for (std::int32_t ci = 0; ci < ncol; ++ci) {
        StackText<96>& t = player_titles[ci];
        if (cols[ci].nickname && cols[ci].has_marker) {
            t.AppendChar('P');
            t.AppendInt32(cols[ci].slot + 1);
            t.AppendLiteral("  ");
            t.AppendUtf8Bounded(cols[ci].nickname, sizeof(SquadMemberSnapshot::name_utf8), 20, true);
        } else if (cols[ci].nickname) {
            t.AppendUtf8Bounded(cols[ci].nickname, sizeof(SquadMemberSnapshot::name_utf8), 20, true);
        } else if (cols[ci].has_marker && !(self_only && !cols[ci].nickname)) {
            t.AppendChar('P');
            t.AppendInt32(cols[ci].slot + 1);
        } else {
            t.AppendLiteral(lang_en ? "YOU" : "我");
        }
        full_name_width = std::max(full_name_width, MeasureTextWidthSafe(draw_list, font_size, t.Begin(), t.End()));
    }

    const float base_table_w        = std::max(panel_w, stat_width + pad * 2.0f);
    const float capped_name_panel_w = std::min(full_name_width + pad * 2.0f, base_table_w + 24.0f * dpi);
    panel_w  = std::min(width_limit, std::max(base_table_w, capped_name_panel_w));
    panel_w  = std::min(panel_w, std::max(140.0f, viewport_w - 16.0f));
    panel_w  = std::max(140.0f, render::SnapPixelCoord(panel_w));
    name_col = std::min(name_col, std::max(40.0f * dpi, panel_w - pad * 2.0f - std::max(36.0f * dpi, num_w + 12.0f * dpi) * static_cast<float>(ncol)));
    if (ncol > 0) {
        col_w = (panel_w - pad * 2.0f - name_col) / static_cast<float>(ncol);
    }

    // 三段垂直高度（名字行高动态计入四向描边与 >= 5*dpi 清晰呼吸间隙，杜绝与下方四项统计数字贴撞）
    const float header_h       = render::SnapPixelCoord(pad * 2.0f + mvp_h + ((nvis > 0) ? row_fs : 0.0f));
    const float name_row_h     = std::max(font_size + name_gap, font_size + sh_shift * 2.0f + std::max(4.0f, std::floor(5.0f * dpi + 0.5f)));
    const float card_h         = (nvis > 0) ? (name_row_h + row_fs) : font_size;
    const float summary_h      = render::SnapPixelCoord(pad * 2.0f + card_h * static_cast<float>(ncol) + card_gap * static_cast<float>(std::max(0, ncol - 1)));
    const float summary_step   = card_h + card_gap;
    const float enemy_header_h = (nlist > 0) ? (row_fs + std::max(2.0f, std::floor(4.0f * dpi + 0.5f))) : 0.0f;
    const float enemy_h        = (nlist > 0) ? render::SnapPixelCoord(pad * 2.0f + enemy_header_h + row_fs + step * static_cast<float>(nlist - 1)) : 0.0f;
    const float section_gap    = (nlist > 0) ? std::max(3.0f, std::floor(6.0f * dpi + 0.5f)) : 0.0f;
    const float enemy_top      = header_h + summary_h + section_gap;
    const float panel_h        = render::SnapPixelCoord(enemy_top + enemy_h);

    // 面板屏幕位置（严格对齐 src_02_kill.lua L4823..4827, L4873..4878, L4884..4894，默认 pos_x=20%, pos_y=4%）
    float base_ox = std::max(150.0f * dpi, std::floor(viewport_w * 0.092f));
    {
        const float right_limit = std::floor(viewport_w * 0.36f) - 10.0f * dpi;
        const float ox_r        = right_limit - panel_w;
        if (ox_r > base_ox) base_ox = ox_r;
        if (base_ox < 150.0f * dpi) base_ox = 150.0f * dpi;
    }
    float base_top = std::max(70.0f * dpi, std::floor(viewport_h * 0.072f));

    const float raw_px_in = SanitizeFloat(settings.kill.pos_x_pct, 20.0f);
    const float raw_py_in = SanitizeFloat(settings.kill.pos_y_pct, 4.0f);
    if (raw_px_in >= 0.0f) {
        const float px_pct = ClampFloat(raw_px_in, 0.0f, 100.0f);
        const float freex  = std::max(1.0f, viewport_w - panel_w - 24.0f * dpi);
        base_ox            = std::floor(12.0f * dpi + freex * (px_pct * 0.01f));
    }
    if (raw_py_in >= 0.0f) {
        const float py_pct = ClampFloat(raw_py_in, 0.0f, 100.0f);
        const float freey  = std::max(1.0f, viewport_h - panel_h - 24.0f * dpi);
        base_top           = std::max(12.0f * dpi, std::floor(12.0f * dpi + freey * (py_pct * 0.01f)));
    }

    const float raw_ox  = base_ox  + SanitizeFloat(settings.kill.offset_x, 0.0f);
    const float raw_top = base_top + SanitizeFloat(settings.kill.offset_y, 0.0f);

    const float ox  = render::SnapPixelCoord(ClampFloat(raw_ox,  4.0f, std::max(4.0f, viewport_w - panel_w - 4.0f)));
    const float top = render::SnapPixelCoord(ClampFloat(raw_top, 4.0f, std::max(4.0f, viewport_h - panel_h - 4.0f)));

    // 6. 无背景极简透明 <-> 纯黑渐隐面板底板、微弱中性细框与分割线
    LocalClipGuard panel_clip(draw_list, ox, top, ox + panel_w, top + panel_h, true);
    if (!panel_clip.IsActive()) return;

    const float op01 = ClampFloat(op_pct * 0.01f, 0.0f, 1.0f);

    if (op01 > 0.001f && tx_base > 0.001f) {
        // 满程线性纯黑背景 Alpha: 0% 完全不绘制 -> 100% 纯黑不透明 (Alpha = 255)；对齐小队卡风格无青条，仅保留极细中性白框
        const auto a_bg    = static_cast<std::uint8_t>(std::clamp(std::floor(255.0f * op01 + 0.5f), 0.0f, 255.0f));
        const auto a_frame = static_cast<std::uint8_t>(std::clamp(std::floor(38.0f * op01 + 0.5f), 0.0f, 255.0f));

        if (CanAppendVerticesSafe(draw_list, 32)) {
            ScopedWhitePixelTextureGuard white_tex_guard(draw_list);
            draw_list->AddRectFilled(
                SafePt(ox, top),
                SafePt(ox + panel_w, top + panel_h),
                MakeColU8(0, 0, 0, a_bg));
            if (a_frame > 0u) {
                draw_list->AddRect(
                    SafePt(ox, top),
                    SafePt(ox + panel_w, top + panel_h),
                    MakeColU8(255, 255, 255, a_frame), 0.0f, 0, 1.0f);
            }
        }
    }

    // 0% 全透明无背景时仍保留分割线（透明度随前景 tx_base 控制）
    if (nlist > 0 && tx_base > 0.001f && CanAppendVerticesSafe(draw_list, 8)) {
        ScopedWhitePixelTextureGuard white_tex_guard(draw_list);
        const float div_y = render::SnapPixelCoord(top + enemy_top - std::max(2.0f, std::floor(3.0f * dpi + 0.5f)));
        const float div_h = std::max(1.0f, std::floor(1.0f * dpi + 0.5f));
        const auto  a_div = static_cast<std::uint8_t>(std::clamp(std::floor(145.0f * tx_base + 0.5f), 0.0f, 255.0f));
        draw_list->AddRectFilled(
            SafePt(ox + pad, div_y),
            SafePt(ox + panel_w - pad, div_y + div_h),
            MakeColU8(165, 175, 190, a_div));
    }

    // 7. 绘制 Header 区：顶部 MVP 徽章行 + 四项统计列标题行 (src_02_kill.lua L5040..5064)
    if (mvp_h > 0.0f && (mvp_kill_slot >= 0 || mvp_heavy_slot >= 0)) {
        const float badge_fs = std::max(8.0f, std::floor(row_fs * 0.75f));
        struct MvpBadgeItem {
            RgbTriplet color{};
            char       text[48]{};
        };
        MvpBadgeItem badges[2]{};
        int          nbadges = 0;

        if (mvp_kill_slot >= 0 && mvp_kill_slot == mvp_heavy_slot) {
            StackText<48> bt{};
            bt.AppendLiteral(lang_en ? "BEST MVP P" : "全场最佳 MVP P");
            bt.AppendInt32(mvp_kill_slot + 1);
            badges[0].color = kColGold;
            CopyUtf8ToFixedArray(badges[0].text, bt.Begin(), 47);
            nbadges = 1;
        } else {
            if (mvp_kill_slot >= 0) {
                StackText<48> bt{};
                bt.AppendLiteral(lang_en ? "KILL MVP P" : "击杀 MVP P");
                bt.AppendInt32(mvp_kill_slot + 1);
                badges[nbadges].color = kColGold;
                CopyUtf8ToFixedArray(badges[nbadges].text, bt.Begin(), 47);
                ++nbadges;
            }
            if (mvp_heavy_slot >= 0) {
                StackText<48> bt{};
                bt.AppendLiteral(lang_en ? "HEAVY MVP P" : "重甲 MVP P");
                bt.AppendInt32(mvp_heavy_slot + 1);
                badges[nbadges].color = kColYellow;
                CopyUtf8ToFixedArray(badges[nbadges].text, bt.Begin(), 47);
                ++nbadges;
            }
        }

        const float badge_cell = (nbadges > 0) ? ((panel_w - pad * 2.0f) / static_cast<float>(nbadges)) : 0.0f;
        for (int bi = 0; bi < nbadges; ++bi) {
            StackText<48> shown{};
            bool          badge_missing = false;
            const float   fsz = FitTextInWidth(
                draw_list, badges[bi].text, sizeof(badges[bi].text), badge_cell - 4.0f * dpi,
                badge_fs, 8.0f, false, shown, nullptr, &badge_missing);
            DrawKillHudText(
                draw_list, fsz,
                ox + pad + static_cast<float>(bi) * badge_cell,
                top + pad,
                badges[bi].color.r, badges[bi].color.g, badges[bi].color.b,
                txa, txgain, txshadow, sh_shift,
                shown.Begin(), shown.End(),
                badge_missing ? 1 : 0);
        }
    }

    const float stat_cell = (nvis > 0) ? ((panel_w - pad * 2.0f) / static_cast<float>(nvis)) : 0.0f;
    for (int c = 0; c < nvis; ++c) {
        StackText<48> shown{};
        float         tw          = 0.0f;
        bool          hdr_missing = false;
        const float   fsz = FitTextInWidth(
            draw_list, stat_specs[c].label, 32u, stat_cell - 6.0f * dpi,
            row_fs, 8.0f, false, shown, &tw, &hdr_missing);
        const float   hx  = ox + pad + static_cast<float>(c) * stat_cell + std::max(0.0f, (stat_cell - tw) * 0.5f);
        const float   hy  = top + pad + mvp_h;
        DrawKillHudText(
            draw_list, fsz, hx, hy,
            stat_specs[c].hdr_rgb.r, stat_specs[c].hdr_rgb.g, stat_specs[c].hdr_rgb.b,
            txa, txgain, txshadow, sh_shift,
            shown.Begin(), shown.End(),
            hdr_missing ? 1 : 0);
    }

    // 8. 绘制 Summary 区：每位潜兵竖排条目（左侧 2px P1..P4 标识色条 + 名称与居中四项数字）
    const float pip_gap           = std::max(1.0f, std::floor(2.0f * dpi));
    const float pip_w             = std::max(2.0f, std::floor(2.0f * dpi + 0.5f));
    const float name_left_pad     = std::max(pad, pip_gap + pip_w + sh_shift + std::max(1.0f, std::floor(2.0f * dpi + 0.5f)));
    const float name_x            = ox + name_left_pad;
    const float name_right_margin = pad * 2.0f + sh_shift * 2.0f + 2.0f * dpi;
    const float avail_nw          = std::max(16.0f, panel_w - name_left_pad - name_right_margin);

    for (std::int32_t pi = 0; pi < ncol; ++pi) {
        const PlayerColEntry& pc       = cols[pi];
        const RgbTriplet      pcol     = pc.has_marker ? GetPlayerSlotRgb(pc.slot) : kColGrey;
        const float           name_y   = top + header_h + pad + static_cast<float>(pi) * summary_step;

        // 0%/50%/100% 统一保留干净的 P1..P4 细 2px 玩家标识色条，透明度随前景 tx_base 控制
        if (tx_base > 0.001f && CanAppendVerticesSafe(draw_list, 8)) {
            ScopedWhitePixelTextureGuard white_tex_guard(draw_list);
            float bx0 = ox + pip_gap;
            float by0 = name_y - pip_gap;
            float by1 = name_y + card_h + pip_gap;
            float bx1 = bx0 + pip_w;
            render::SnapPixelRect(bx0, by0, bx1, by1);
            const auto pip_a = static_cast<std::uint8_t>(std::clamp(std::floor(230.0f * tx_base + 0.5f), 0.0f, 255.0f));
            draw_list->AddRectFilled(
                SafePt(bx0, by0), SafePt(bx1, by1),
                MakeColU8(pcol.r, pcol.g, pcol.b, pip_a));
        }

        StackText<96> shown_name{};
        bool          name_missing = false;
        const float   name_fs = FitTextInWidth(
            draw_list,
            player_titles[pi].Begin(),
            player_titles[pi].len + 1u,
            avail_nw,
            font_size,
            std::max(9.0f, std::floor(font_size * 0.80f)),
            true,
            shown_name,
            nullptr,
            &name_missing);

        DrawKillHudText(
            draw_list, name_fs,
            name_x, name_y,
            pcol.r, pcol.g, pcol.b,
            txa, txgain, txshadow, sh_shift,
            shown_name.Begin(), shown_name.End(),
            name_missing ? 1 : 0);

        // 正下方四项统计数字行（使用 name_row_h 保证名字底描边与统计数字顶描边 >= 5px 干净间隙）
        const float value_y = name_y + name_row_h;
        for (int c = 0; c < nvis; ++c) {
            StackText<20> val_txt{};
            RgbTriplet    ink = stat_specs[c].val_rgb;
            if (pc.is_placeholder) {
                val_txt.AppendLiteral("--");
                ink = kColGrey;
            } else {
                std::int32_t val = 0;
                switch (stat_specs[c].kind) {
                    case 0:
                        val = pc.stats.total_kills;
                        break;
                    case 1:
                        val = pc.stats.heavy_kills;
                        break;
                    case 2:
                        val = pc.stats.friendly_kills;
                        if (val <= 0) ink = kColGrey;
                        break;
                    case 3:
                        val = pc.stats.deaths;
                        if (val <= 0) ink = kColGrey;
                        break;
                    default:
                        break;
                }
                val_txt.AppendInt32(val);
            }
            bool        val_missing = false;
            const float vw = MeasureTextWidthSafe(draw_list, row_fs, val_txt.Begin(), val_txt.End(), &val_missing);
            const float vx = ox + pad + static_cast<float>(c) * stat_cell + std::max(0.0f, (stat_cell - vw) * 0.5f);

            DrawKillHudText(
                draw_list, row_fs, vx, value_y,
                ink.r, ink.g, ink.b,
                txa, txgain, txshadow, sh_shift,
                val_txt.Begin(), val_txt.End(),
                val_missing ? 1 : 0);
        }
    }

    // 9. 绘制 Enemies 区：分隔线下方多列具体敌种击杀明细表
    if (nlist > 0) {
        auto put_num_right = [&](const char* txt_b, const char* txt_e, std::int32_t ci, float y_pos, RgbTriplet col) noexcept {
            const float left        = ox + pad + name_col + static_cast<float>(ci) * col_w;
            bool        num_missing = false;
            const float tw          = MeasureTextWidthSafe(draw_list, row_fs, txt_b, txt_e, &num_missing);
            const float rx          = std::max(left, left + col_w - 8.0f * dpi - tw);
            DrawKillHudText(
                draw_list, row_fs, rx, y_pos,
                col.r, col.g, col.b,
                txa, txgain, txshadow, sh_shift,
                txt_b, txt_e,
                num_missing ? 1 : 0);
        };

        // 明细表头行：左侧「敌人类型 / ENEMY TYPE」，右侧「P1..P4」对应玩家编号色
        const float legend_y = top + enemy_top + pad;

        {
            StackText<48> hdr_shown{};
            bool          ehdr_missing = false;
            const float   h_fs = FitTextInWidth(
                draw_list, lang_en ? "ENEMY TYPE" : "敌人类型", 32u,
                name_col - 6.0f * dpi, row_fs, 8.0f, false, hdr_shown, nullptr, &ehdr_missing);
            DrawKillHudText(
                draw_list, h_fs, ox + pad + 3.0f * dpi, legend_y,
                kColGrey.r, kColGrey.g, kColGrey.b,
                txa, txgain, txshadow, sh_shift,
                hdr_shown.Begin(), hdr_shown.End(),
                ehdr_missing ? 1 : 0);

            for (std::int32_t ci = 0; ci < ncol; ++ci) {
                StackText<12> ptag{};
                ptag.AppendChar('P');
                ptag.AppendInt32(cols[ci].slot + 1);
                put_num_right(ptag.Begin(), ptag.End(), ci, legend_y, GetPlayerSlotRgb(cols[ci].slot));
            }
        }

        // 逐行绘制具体敌种名称与 P1..P4 击杀数字
        const float y3 = top + enemy_top + pad + enemy_header_h;
        for (std::int32_t ri = 0; ri < nlist; ++ri) {
            const MergedEnemyRow& er    = enemy_list[ri];
            const float           row_y = y3 + static_cast<float>(ri) * step;
            const RgbTriplet      ncol_rgb = (er.total_kills > 0) ? kColWhite : kColGrey;

            StackText<64> ename_shown{};
            bool          ename_missing = false;
            const float   e_fs = FitTextInWidth(
                draw_list, er.display_name, sizeof(er.display_name),
                name_col - 6.0f * dpi, row_fs, 8.0f, true, ename_shown, nullptr, &ename_missing);
            DrawKillHudText(
                draw_list, e_fs, ox + pad + 3.0f * dpi, row_y,
                ncol_rgb.r, ncol_rgb.g, ncol_rgb.b,
                txa, txgain, txshadow, sh_shift,
                ename_shown.Begin(), ename_shown.End(),
                ename_missing ? 1 : 0);

            for (std::int32_t ci = 0; ci < ncol; ++ci) {
                const std::int32_t kv = er.col_kills[ci];
                StackText<16>      k_txt{};
                k_txt.AppendInt32(kv);
                put_num_right(k_txt.Begin(), k_txt.End(), ci, row_y, (kv > 0) ? kColWhite : kColGrey);
            }
        }
    }
}

// ============================================================================
// 子系统 1B：任务结算 10 秒极简透明本局 MVP 横幅（0% 无框悬浮 <-> 100% 纯黑不透明）
// ============================================================================
bool KillAndMarkersHudRenderer::RenderMvpBanner(
    ImDrawList* draw_list,
    float viewport_w,
    float viewport_h,
    const WorldHudFrameSnapshot& snapshot,
    const Settings& settings) noexcept {
    if (!draw_list || !settings.master.enabled || !settings.master.mod_kill || !settings.kill.show_mvp) return false;
    if (snapshot.mvp_window_expired) return false;

    const float rem_sec = SanitizeFloat(snapshot.mvp_show_remaining_sec, 0.0f);
    if (rem_sec <= 0.0f) return false;

    std::int32_t kill_slot  = mvp_cache_.initialized ? mvp_cache_.best_kill_slot : snapshot.kill_mvp_slot;
    std::int32_t heavy_slot = mvp_cache_.initialized ? mvp_cache_.best_heavy_slot : snapshot.heavy_mvp_slot;
    if (kill_slot < 0 && heavy_slot < 0 &&
        snapshot.mvp_slot_index >= 0 && snapshot.mvp_slot_index < static_cast<std::int32_t>(kMaxSquadMembers)) {
        kill_slot = snapshot.mvp_slot_index;
    }
    if (kill_slot > 3) kill_slot = -1;
    if (heavy_slot > 3) heavy_slot = -1;
    if (kill_slot < 0 && heavy_slot < 0) return false;

    const bool merged_best = (kill_slot >= 0 && kill_slot == heavy_slot);

    auto find_idx_by_slot = [&snapshot](std::int32_t slot) noexcept -> std::int32_t {
        if (slot < 0) return -1;
        for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
            if (snapshot.squad[i].valid && snapshot.squad[i].slot_index == slot) return static_cast<std::int32_t>(i);
        }
        for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
            if (snapshot.kill_stats[i].valid && snapshot.kill_stats[i].slot_index == slot) return static_cast<std::int32_t>(i);
        }
        return (slot < static_cast<std::int32_t>(kMaxSquadMembers)) ? slot : -1;
    };

    const std::int32_t hero_slot = (kill_slot >= 0) ? kill_slot : heavy_slot;
    const std::int32_t mvp_idx   = find_idx_by_slot(hero_slot);
    const std::int32_t heavy_idx = find_idx_by_slot(heavy_slot);
    if (mvp_idx < 0 || mvp_idx >= static_cast<std::int32_t>(kMaxSquadMembers)) return false;

    const SquadMemberSnapshot& sq = snapshot.squad[mvp_idx];
    const PlayerKillStats&     ks = snapshot.kill_stats[mvp_idx];
    const std::int32_t slot_num   = std::clamp(hero_slot, 0, 3);

    const float clamped_rem = ClampFloat(rem_sec, 0.0f, 10.0f);
    float       env_alpha   = 1.0f;
    if (clamped_rem > 9.65f) {
        env_alpha = ClampFloat((10.0f - clamped_rem) / 0.35f, 0.15f, 1.0f);
    } else if (clamped_rem < 0.85f) {
        env_alpha = ClampFloat(clamped_rem / 0.85f, 0.0f, 1.0f);
    }
    if (env_alpha <= 0.01f) return false;
    const float clean_vw = ClampFloat(SanitizeFloat(viewport_w, 0.0f), 0.0f, kCoordMax);
    const float clean_vh = ClampFloat(SanitizeFloat(viewport_h, 0.0f), 0.0f, kCoordMax);
    if (clean_vw < 64.0f || clean_vh < 64.0f) return false;
    viewport_w = clean_vw;
    viewport_h = clean_vh;
    ScopedViewportClipGuard viewport_clip(draw_list, viewport_w, viewport_h);

    const bool  lang_en   = (settings.master.hud_language == 1);
    const float res_scale = ComputeCanvasScale(viewport_w, viewport_h);
    const float s         = res_scale * ClampFloat(ResolveKillScale(settings.kill), 0.70f, 1.45f);

    const float op01     = ClampFloat(ResolveKillBgOpacityPct(settings.kill) * 0.01f, 0.0f, 1.0f);
    const float txop_pct = ResolveKillTextOpacityPct(settings.kill);
    const float tx_base  = ClampFloat(std::min(100.0f, txop_pct) * 0.01f, 0.0f, 1.0f);
    if (tx_base <= 0.001f) return false;
    const float txgain   = std::max(1.0f, txop_pct / 100.0f);
    const float tx_sh01  = static_cast<float>(ComputeKillTextShadowAlpha(txop_pct)) / 255.0f;
    const float bg_a01   = op01 * env_alpha;
    const float fg_a01   = tx_base * env_alpha;
    const auto  fg_a     = FloatAlphaToU8(fg_a01);
    if (fg_a == 0u) return false;
    const auto  sh_a     = FloatAlphaToU8(tx_sh01 * env_alpha);
    const float sh_shift = ClampFloat(std::floor(s + 0.5f), 1.0f, 2.0f);

    const float hdr_fs   = ClampFloat(std::round(13.5f * s), 9.0f, 34.0f);
    const float name_fs  = ClampFloat(std::round(22.0f * s), 13.0f, 54.0f);
    const float stats_fs = ClampFloat(std::round(15.0f * s), 10.0f, 38.0f);

    const char* title_str = lang_en ? "★ MISSION MVP ★" : "★ 本局 MVP ★";

    StackText<112> hero_line{};
    if (merged_best) {
        hero_line.AppendLiteral(lang_en ? "BEST MVP P" : "全场最佳 MVP P");
    } else if (kill_slot >= 0) {
        hero_line.AppendLiteral(lang_en ? "KILL MVP P" : "击杀 MVP P");
    } else {
        hero_line.AppendLiteral(lang_en ? "HEAVY MVP P" : "重甲 MVP P");
    }
    hero_line.AppendInt32(slot_num + 1);
    hero_line.AppendLiteral("  ");
    if (sq.valid && sq.name_utf8[0] != '\0') {
        hero_line.AppendUtf8Bounded(sq.name_utf8, sizeof(sq.name_utf8), 18);
    } else {
        hero_line.AppendLiteral(lang_en ? "HELLDIVER" : "精锐潜兵");
    }

    StackText<160> metrics_line{};
    metrics_line.AppendLiteral(lang_en ? "KILLS " : "击杀 ");
    metrics_line.AppendInt32(std::max(0, ks.total_kills));
    metrics_line.AppendLiteral(lang_en ? "   |   HEAVY " : "   ·   重甲 ");
    metrics_line.AppendInt32(std::max(0, ks.heavy_kills));
    if (!merged_best && kill_slot >= 0 && heavy_slot >= 0 &&
        heavy_idx >= 0 && heavy_idx < static_cast<std::int32_t>(kMaxSquadMembers)) {
        metrics_line.AppendLiteral(lang_en ? "   |   HEAVY MVP P" : "   ·   重甲 MVP P");
        metrics_line.AppendInt32(heavy_slot + 1);
        metrics_line.AppendLiteral(" ×");
        metrics_line.AppendInt32(std::max(0, snapshot.kill_stats[heavy_idx].heavy_kills));
    }

    const float bar_w        = std::max(2.0f, std::floor(3.0f * s + 0.5f));
    const float pad_x        = std::max(10.0f, std::floor(16.0f * s + 0.5f));
    const float pad_y        = std::max(6.0f,  std::floor(8.0f * s + 0.5f));
    const float gap1         = std::max(3.0f,  std::floor(5.0f * s + 0.5f));
    const float gap2         = std::max(3.0f,  std::floor(6.0f * s + 0.5f));
    const float max_bw       = ClampFloat(540.0f * s, 240.0f, std::max(240.0f, viewport_w - 24.0f));
    const float avail_max_tw = std::max(80.0f, max_bw - bar_w - pad_x * 2.0f);

    bool        title_missing = false;
    const float title_w       = MeasureTextWidthSafe(draw_list, hdr_fs, title_str, nullptr, &title_missing);

    StackText<112> shown_hero{};
    float          hero_w       = 0.0f;
    bool           hero_missing = false;
    const float    hero_fs      = FitTextInWidth(
        draw_list, hero_line.Begin(), hero_line.len + 1u,
        avail_max_tw, name_fs, 11.0f, true, shown_hero, &hero_w, &hero_missing);

    StackText<160> shown_metrics{};
    float          met_w       = 0.0f;
    bool           met_missing = false;
    const float    met_fs      = FitTextInWidth(
        draw_list, metrics_line.Begin(), metrics_line.len + 1u,
        avail_max_tw, stats_fs, 9.0f, true, shown_metrics, &met_w, &met_missing);

    const float content_w = std::max({title_w, hero_w, met_w});
    const float raw_bw    = ClampFloat(content_w + bar_w + pad_x * 2.0f, std::min(max_bw, 220.0f * s), max_bw);
    const float content_h = hdr_fs + gap1 + hero_fs + gap2 + met_fs;
    const float raw_bh    = ClampFloat(content_h + pad_y * 2.0f, 52.0f * s, std::max(52.0f * s, viewport_h * 0.24f));

    float bx0 = ClampFloat((viewport_w - raw_bw) * 0.5f, 8.0f, std::max(8.0f, viewport_w - raw_bw - 8.0f));
    float by0 = ClampFloat(viewport_h * 0.115f, 16.0f, std::max(16.0f, std::min(viewport_h * 0.30f, viewport_h - raw_bh - 16.0f)));
    float bx1 = bx0 + raw_bw;
    float by1 = by0 + raw_bh;
    render::SnapPixelRect(bx0, by0, bx1, by1);
    const float banner_w = std::max(120.0f, bx1 - bx0);
    const float banner_h = std::max(44.0f,  by1 - by0);

    // 1) 背景严格绑定 op01 * env_alpha：0% 完全无框透明悬浮，100% 纯黑不透明底 (Alpha = 255)；文字 0% 透明时同步隐藏空黑框
    if (tx_base > 0.001f && fg_a > 0u) {
        ScopedWhitePixelTextureGuard white_tex_guard(draw_list);
        if (bg_a01 > 0.001f && CanAppendVerticesSafe(draw_list, 24)) {
            const auto a_bg    = FloatAlphaToU8(bg_a01);
            const auto a_frame = static_cast<std::uint8_t>(std::clamp(std::floor(120.0f * bg_a01 + 0.5f), 0.0f, 255.0f));
            draw_list->AddRectFilled(SafePt(bx0, by0), SafePt(bx1, by1), MakeColU8(0, 0, 0, a_bg));
            draw_list->AddRect(SafePt(bx0, by0), SafePt(bx1, by1), MakeColU8(kColGold.r, kColGold.g, kColGold.b, a_frame), 0.0f, 0, 1.0f);
        }

        // 2) 左侧细金条始终保留，透明度随 tx_base * env_alpha 控制
        if (CanAppendVerticesSafe(draw_list, 8)) {
            draw_list->AddRectFilled(
                SafePt(bx0, by0),
                SafePt(bx0 + bar_w, by1),
                MakeColU8(kColGold.r, kColGold.g, kColGold.b, fg_a));
        }
    }

    // 3) 紧凑居中带全向高对比暗影文字
    LocalClipGuard text_clip(draw_list, bx0, by0, bx1, by1, true);
    if (!text_clip.IsActive() || tx_base <= 0.001f || fg_a == 0u) return false;

    const float text_left = bx0 + bar_w;
    const float text_span = std::max(1.0f, banner_w - bar_w);
    const float ty0       = by0 + std::max(3.0f * s, (banner_h - content_h) * 0.5f);
    const float ty1       = ty0 + hdr_fs + gap1;
    const float ty2       = ty1 + hero_fs + gap2;

    DrawKillHudText(
        draw_list, hdr_fs,
        text_left + std::max(4.0f * s, (text_span - title_w) * 0.5f), ty0,
        255, 216, 82, fg_a, txgain, sh_a, sh_shift,
        title_str, nullptr, title_missing ? 1 : 0);

    DrawKillHudText(
        draw_list, hero_fs,
        text_left + std::max(4.0f * s, (text_span - hero_w) * 0.5f), ty1,
        255, 252, 238, fg_a, txgain, sh_a, sh_shift,
        shown_hero.Begin(), shown_hero.End(), hero_missing ? 1 : 0);

    DrawKillHudText(
        draw_list, met_fs,
        text_left + std::max(4.0f * s, (text_span - met_w) * 0.5f), ty2,
        255, 236, 162, fg_a, txgain, sh_a, sh_shift,
        shown_metrics.Begin(), shown_metrics.End(), met_missing ? 1 : 0);

    return true;
}

// ============================================================================
// 子系统 2：兼容保留接口（原版 01 声音模块为纯声音报警，默认不画屏幕橙框！）
// ============================================================================
void KillAndMarkersHudRenderer::RenderProximityOverlay(
    ImDrawList* draw_list,
    float viewport_w,
    float viewport_h,
    const WorldHudFrameSnapshot& snapshot,
    const Settings& settings,
    bool mvp_banner_visible) noexcept {
    // 原版 01 声音不绘制屏幕大橙框（敌人屏幕标签由 05 队友的 QScan 负责）
    if (!draw_list || !settings.proximity.enabled) return;
    if (!settings.proximity.show_offscreen_arrows && !settings.proximity.show_urgent_banner) {
        return;
    }

    const float base_opacity = ClampFloat(settings.proximity.opacity, 0.05f, 1.0f);
    const float res_scale    = ComputeCanvasScale(viewport_w, viewport_h);
    const float marker_scale = ClampFloat(settings.proximity.marker_scale, 0.45f, 2.50f);
    const float urgent_dist  = ClampFloat(settings.proximity.urgent_distance_m, 5.0f, 45.0f);
    const float fast_pulse   = 0.5f + 0.5f * std::sin(anim_time_sec_ * 8.5f);

    const std::int32_t threat_n = std::clamp<std::int32_t>(
        snapshot.threat_count, 0, static_cast<std::int32_t>(kMaxProximityThreats));
    if (threat_n <= 0) return;
    const float clean_vw = ClampFloat(SanitizeFloat(viewport_w, 0.0f), 0.0f, kCoordMax);
    const float clean_vh = ClampFloat(SanitizeFloat(viewport_h, 0.0f), 0.0f, kCoordMax);
    if (clean_vw < 64.0f || clean_vh < 64.0f) return;
    viewport_w = clean_vw;
    viewport_h = clean_vh;
    ScopedViewportClipGuard viewport_clip(draw_list, viewport_w, viewport_h);

    float       nearest_urgent_m    = 99999.0f;
    const char* nearest_urgent_name = nullptr;

    for (std::int32_t idx = 0; idx < threat_n; ++idx) {
        const ProximityThreatItem& th = snapshot.threats[idx];
        const float dist_m = SanitizeFloat(th.distance_m, -1.0f);
        if (dist_m < 0.0f) continue;
        if (dist_m < urgent_dist && dist_m < nearest_urgent_m) {
            nearest_urgent_m    = dist_m;
            nearest_urgent_name = th.name_zh;
        }

        if (!settings.proximity.show_offscreen_arrows) continue;
        const bool is_demo_threat = (th.unit_ref == 0ULL);
        const ResolvedProjection proj = ResolveTargetProjection(
            th.world_pos, th.screen_x, th.screen_y, th.on_screen,
            snapshot.view_proj_valid, snapshot.view_proj,
            viewport_w, viewport_h, is_demo_threat);
        if (!proj.valid || proj.on_screen || !std::isfinite(proj.edge_angle_rad)) continue;

        const float cx    = viewport_w * 0.5f;
        const float cy    = viewport_h * 0.5f;
        const float rx    = ClampFloat(viewport_w * 0.365f, 120.0f, viewport_w * 0.46f);
        const float ry    = ClampFloat(viewport_h * 0.345f, 90.0f,  viewport_h * 0.45f);
        const float dir_x = std::cos(proj.edge_angle_rad);
        const float dir_y = std::sin(proj.edge_angle_rad);
        const float s     = ClampFloat(res_scale * marker_scale, 0.45f, 3.5f);
        const float tip_x = cx + dir_x * rx;
        const float tip_y = cy + dir_y * ry;
        const float alen  = 16.0f * s;
        const float ahw   = 8.5f * s;

        const ImU32 col = (dist_m < urgent_dist)
                              ? MakeCol(255, 72, 64, base_opacity)
                              : MakeCol(255, 184, 62, base_opacity * 0.85f);
        DrawTriangleFilledDirect(
            draw_list,
            SafePt(tip_x, tip_y),
            SafePt(tip_x - dir_x * alen - dir_y * ahw, tip_y - dir_y * alen + dir_x * ahw),
            SafePt(tip_x - dir_x * alen + dir_y * ahw, tip_y - dir_y * alen - dir_x * ahw),
            col);
    }

    if (settings.proximity.show_urgent_banner && nearest_urgent_m < urgent_dist) {
        const bool  lang_en = (settings.master.hud_language == 1);
        const float s       = ClampFloat(res_scale * marker_scale, 0.50f, 3.0f);
        StackText<128> alert_txt{};
        alert_txt.AppendLiteral(lang_en ? "[! HEAVY CLOSING: " : "[! 重型威胁逼近: ");
        if (nearest_urgent_name && nearest_urgent_name[0] != '\0') {
            alert_txt.AppendUtf8Bounded(nearest_urgent_name, sizeof(ProximityThreatItem::name_zh), 12);
        } else {
            alert_txt.AppendLiteral(lang_en ? "HEAVY" : "重甲单位");
        }
        alert_txt.AppendChar(' ');
        alert_txt.AppendDistanceMeters(nearest_urgent_m);
        alert_txt.AppendLiteral(" !]");

        const float fs           = ClampFloat(std::round(15.5f * s), 10.0f, 40.0f);
        bool        alert_missing = false;
        const float text_w       = MeasureTextWidthSafe(draw_list, fs, alert_txt.Begin(), alert_txt.End(), &alert_missing);
        const float bar_w        = ClampFloat(text_w + 32.0f * s, 160.0f * s, viewport_w * 0.85f);
        const float bar_h        = fs + 10.0f * s;
        const float bx0          = (viewport_w - bar_w) * 0.5f;
        const float by0          = viewport_h * (mvp_banner_visible ? 0.255f : 0.215f);
        const float pa           = base_opacity * (0.78f + 0.22f * fast_pulse);

        DrawChamferedPanel(
            draw_list, bx0, by0, bx0 + bar_w, by0 + bar_h, 6.0f * s, 6.0f * s,
            MakeCol(28, 10, 14, pa * 0.80f), MakeCol(255, 68, 74, pa * 0.90f), 1.4f * s);
        DrawShadowTextSafe(
            draw_list, fs, bx0 + (bar_w - text_w) * 0.5f, by0 + (bar_h - fs) * 0.5f,
            MakeCol(255, 232, 232, pa), alert_txt.Begin(), alert_txt.End(), 0.88f, alert_missing ? 1 : 0);
    }
}

// ============================================================================
// 子系统 3A：地面空弹与本人全装备 3D 辅助标记 + 原生 Tab 小地图红标渲染
// ============================================================================
namespace {

// 半纹素 UV 内缩保护（按所选 Mip 有效图集分辨率 eff_dim 防止邻格串色与采样暗边）
inline void ApplyHalfTexelInset(
    float& u0, float& v0, float& u1, float& v1,
    float effective_atlas_w, float effective_atlas_h) noexcept {
    if (effective_atlas_w <= 1.0f || effective_atlas_h <= 1.0f) {
        return;
    }
    const float span_u = u1 - u0;
    const float span_v = v1 - v0;
    if (span_u > 0.0f) {
        const float du = std::min(0.5f / effective_atlas_w, span_u * 0.15f);
        u0 += du;
        u1 -= du;
    }
    if (span_v > 0.0f) {
        const float dv = std::min(0.5f / effective_atlas_h, span_v * 0.15f);
        v0 += dv;
        v1 -= dv;
    }
}

#if IF_KILL_HUD_HAS_EMBEDDED_TEXTURES
// 跨 DLL 安全的离线微网格无损绘制（受 ScopedWhitePixelTextureGuard 与 CanAppendVerticesSafe 双重保护）
inline bool DrawEquipmentMicroMeshSafe(
    ImDrawList* draw_list,
    const textures::EquipmentIconDesc* eq_desc,
    float box_x,
    float box_y,
    float box_w,
    float box_h,
    ImU32 tint_col) noexcept {
    if (!draw_list || !eq_desc || eq_desc->width == 0u || eq_desc->height == 0u ||
        box_w <= 1.0f || box_h <= 1.0f) {
        return false;
    }
    const std::uint32_t base_a = (tint_col >> IM_COL32_A_SHIFT) & 0xFFu;
    if (base_a == 0u) return false;

    const auto runs = textures::GetAlphaRuns(*eq_desc);
    if (runs.empty()) return false;

    int valid_runs = 0;
    for (const auto& r : runs) {
        if (r.w > 0u && r.h > 0u &&
            ((base_a * static_cast<std::uint32_t>(r.a) + 127u) / 255u) != 0u) {
            ++valid_runs;
        }
    }
    if (valid_runs <= 0 || !CanAppendVerticesSafe(draw_list, valid_runs * 4)) {
        return false;
    }

    const float scale = std::min(
        box_w / static_cast<float>(eq_desc->width),
        box_h / static_cast<float>(eq_desc->height));
    const float draw_w   = static_cast<float>(eq_desc->width) * scale;
    const float draw_h   = static_cast<float>(eq_desc->height) * scale;
    const float ox       = box_x + (box_w - draw_w) * 0.5f;
    const float oy       = box_y + (box_h - draw_h) * 0.5f;
    const ImU32 rgb_mask = tint_col & ~IM_COL32_A_MASK;

    ScopedWhitePixelTextureGuard white_tex_guard(draw_list);
    const ImVec2 uv = render::GetWhitePixelUv(draw_list);

    draw_list->PrimReserve(valid_runs * 6, valid_runs * 4);
    ImDrawVert*  vtx_dst = draw_list->_VtxWritePtr;
    ImDrawIdx*   idx_dst = draw_list->_IdxWritePtr;
    unsigned int idx     = draw_list->_VtxCurrentIdx;

    for (const auto& r : runs) {
        if (r.w == 0u || r.h == 0u) continue;
        const std::uint32_t a = (base_a * static_cast<std::uint32_t>(r.a) + 127u) / 255u;
        if (a == 0u) continue;
        const ImU32 col = rgb_mask | ((a > 255u ? 255u : a) << IM_COL32_A_SHIFT);
        const float x0  = ClampFloat(ox + static_cast<float>(r.x) * scale, kCoordMin, kCoordMax);
        const float y0  = ClampFloat(oy + static_cast<float>(r.y) * scale, kCoordMin, kCoordMax);
        const float x1  = ClampFloat(ox + static_cast<float>(static_cast<std::uint32_t>(r.x) + r.w) * scale, kCoordMin, kCoordMax);
        const float y1  = ClampFloat(oy + static_cast<float>(static_cast<std::uint32_t>(r.y) + r.h) * scale, kCoordMin, kCoordMax);

        vtx_dst[0].pos.x = x0; vtx_dst[0].pos.y = y0; vtx_dst[0].uv = uv; vtx_dst[0].col = col;
        vtx_dst[1].pos.x = x1; vtx_dst[1].pos.y = y0; vtx_dst[1].uv = uv; vtx_dst[1].col = col;
        vtx_dst[2].pos.x = x1; vtx_dst[2].pos.y = y1; vtx_dst[2].uv = uv; vtx_dst[2].col = col;
        vtx_dst[3].pos.x = x0; vtx_dst[3].pos.y = y1; vtx_dst[3].uv = uv; vtx_dst[3].col = col;
        vtx_dst += 4;

        idx_dst[0] = static_cast<ImDrawIdx>(idx);
        idx_dst[1] = static_cast<ImDrawIdx>(idx + 1u);
        idx_dst[2] = static_cast<ImDrawIdx>(idx + 2u);
        idx_dst[3] = static_cast<ImDrawIdx>(idx);
        idx_dst[4] = static_cast<ImDrawIdx>(idx + 2u);
        idx_dst[5] = static_cast<ImDrawIdx>(idx + 3u);
        idx_dst += 6;
        idx     += 4u;
    }

    draw_list->_VtxWritePtr   = vtx_dst;
    draw_list->_IdxWritePtr   = idx_dst;
    draw_list->_VtxCurrentIdx = idx;
    return true;
}

// 1024 装备图集/离线微网格兜底解析（专供无 native_icons1024 纹理的离线路径与 test_ui_headless 保持 100% 稳健兼容）
[[nodiscard]] inline const textures::EquipmentIconDesc* ResolveEquipmentIconFallbackForItem(
    const EmptySupportWeaponItem& ew) noexcept {
    // 1) C4 背包实体哈希优先映射到 B/MD C4 Pack 专属轮廓图标
    if (ew.item_hash == 0x9B75217D8312DD67ULL) {
        if (const auto* c4 = textures::FindEquipmentIconByHash(0x2A18F81C44A26771ULL)) {
            return c4;
        }
    }
    // 2) 直接查 194 款无损装备图集精确哈希（先 item_hash，次 icon_hash）
    if (ew.item_hash != 0ULL) {
        if (const auto* exact = textures::FindEquipmentIconByHash(ew.item_hash)) {
            return exact;
        }
    }
    if (ew.icon_hash != 0ULL) {
        if (const auto* by_icon = textures::FindEquipmentIconByHash(ew.icon_hash)) {
            return by_icon;
        }
    }
    // 3) 覆盖无专属 1024 精确图标的弹药/支援/医疗/无人机背包（严格按 Codex-A/B：
    //    AMW-20 尖峰弹药包与 4 款通用支援包均路由至 119u 通用补给弹药背包，绝不误画 100u AC-8 专包或 102u 飞矛包！）
    switch (ew.item_hash) {
        case 0x0A55E504092B981DULL: // BackpackMedic (战地医疗支援背包) -> 无 native_icons1024 图集时保持通用背包矢量轮廓
            return nullptr;
        case 0x0949EEB3DC920324ULL: // AMW-20 尖峰弹药包 -> 119u 通用补给弹药背包轮廓 (非 100u AC-8 / 非 102u 飞矛)
        case 0x1B00BCA55E364292ULL: // BackpackSupport -> 119u 通用补给弹药背包轮廓
        case 0x26BDDF070C31B275ULL: // BackpackSupport
        case 0x35B5AF8B1E859540ULL: // BackpackSupport
        case 0x35F50DEC0EC647C6ULL: // BackpackSupport
            return textures::GetFallbackBackpackIcon(BackpackKind::SupplyPack);
        case 0xDFC8B9519169B67AULL: // BackpackDrone
        case 0xE88A5AA58ABB9D81ULL: // BackpackDrone
            return textures::GetFallbackBackpackIcon(BackpackKind::GuardDog);
        default:
            break;
    }
    // 4) 按背包类别或武器分类 icon_kind 安全回退
    if (ew.is_backpack) {
        switch (static_cast<BackpackKind>(ew.icon_kind)) {
            case BackpackKind::ShieldPack:
                return textures::GetFallbackBackpackIcon(BackpackKind::ShieldPack);
            case BackpackKind::JumpPack:
                return textures::GetFallbackBackpackIcon(BackpackKind::JumpPack);
            case BackpackKind::HoverPack:
                return textures::GetFallbackBackpackIcon(BackpackKind::HoverPack);
            case BackpackKind::C4Pack:
                return textures::GetFallbackBackpackIcon(BackpackKind::C4Pack);
            case BackpackKind::GuardDog:
                return textures::GetFallbackBackpackIcon(BackpackKind::GuardDog);
            case BackpackKind::SupplyPack:
            case BackpackKind::AmmoPack_AC_RR_Spear_Airburst:
                return textures::GetFallbackBackpackIcon(BackpackKind::SupplyPack);
            case BackpackKind::PortableHellbomb:
                return textures::GetFallbackBackpackIcon(BackpackKind::PortableHellbomb);
            case BackpackKind::Other:
            default:
                break;
        }
    } else if (ew.icon_kind > 0 && ew.icon_kind < 21) {
        return textures::GetFallbackWeaponIcon(static_cast<WeaponIconKind>(ew.icon_kind));
    }
    return nullptr;
}

inline bool DrawEquipmentAtlasIconCentered(
    ImDrawList* draw_list,
    const KillAndMarkersHudTextures& active_tex,
    const textures::EquipmentIconDesc* eq_desc,
    float cx,
    float cy,
    float max_w,
    float max_h,
    float min_dim,
    ImU32 fg_tint,
    ImU32 shadow_tint,
    float& out_half_w) noexcept {
    if (!draw_list || !eq_desc || max_w <= 1.0f || max_h <= 1.0f) return false;

    const float src_w = std::max(1.0f, static_cast<float>(eq_desc->width));
    const float src_h = std::max(1.0f, static_cast<float>(eq_desc->height));
    const float fit   = std::min(max_w / src_w, max_h / src_h);
    const float dw    = std::max(min_dim, src_w * fit);
    const float dh    = std::max(min_dim, src_h * fit);

    float ix0 = cx - dw * 0.5f;
    float iy0 = cy - dh * 0.5f;
    float ix1 = ix0 + dw;
    float iy1 = iy0 + dh;
    render::SnapPixelRect(ix0, iy0, ix1, iy1);
    if (ix1 < ix0 + 1.0f) ix1 = ix0 + 1.0f;
    if (iy1 < iy0 + 1.0f) iy1 = iy0 + 1.0f;
    out_half_w = std::max(min_dim * 0.5f, (ix1 - ix0) * 0.52f);

    const bool has_eq_atlas =
        (active_tex.equipment_atlas_1024 != ImTextureID{0}) ||
        (active_tex.equipment_atlas_mip1 != ImTextureID{0});
    if (has_eq_atlas) {
        if (!CanAppendVerticesSafe(draw_list, 16)) {
            return false;
        }
        ImTextureID eq_tex = render::SelectSharpMipTexture(
            active_tex.equipment_atlas_1024,
            active_tex.equipment_atlas_mip1,
            ImTextureID{0},
            src_w, src_h,
            ix1 - ix0, iy1 - iy0);
        if (eq_tex == ImTextureID{0}) {
            eq_tex = active_tex.equipment_atlas_mip1;
        }
        if (eq_tex != ImTextureID{0}) {
            const float eff_dim = (eq_tex == active_tex.equipment_atlas_mip1 &&
                                   active_tex.equipment_atlas_mip1 != ImTextureID{0} &&
                                   eq_tex != active_tex.equipment_atlas_1024)
                                      ? 512.0f
                                      : 1024.0f;
            float eu0 = ClampFloat(eq_desc->u0, 0.0f, 1.0f);
            float ev0 = ClampFloat(eq_desc->v0, 0.0f, 1.0f);
            float eu1 = ClampFloat(eq_desc->u1, 0.0f, 1.0f);
            float ev1 = ClampFloat(eq_desc->v1, 0.0f, 1.0f);
            if (eu0 > eu1) std::swap(eu0, eu1);
            if (ev0 > ev1) std::swap(ev0, ev1);
            ApplyHalfTexelInset(eu0, ev0, eu1, ev1, eff_dim, eff_dim);
            // 先画 1px 暗黑轮廓托底，再画锐利前景色图标，雪地/沙漠亮背景与小地图均清晰可辨
            draw_list->AddImage(
                eq_tex,
                SafePt(ix0 + 1.0f, iy0 + 1.0f),
                SafePt(ix1 + 1.0f, iy1 + 1.0f),
                ImVec2(eu0, ev0),
                ImVec2(eu1, ev1),
                shadow_tint);
            draw_list->AddImage(
                eq_tex,
                SafePt(ix0, iy0),
                SafePt(ix1, iy1),
                ImVec2(eu0, ev0),
                ImVec2(eu1, ev1),
                fg_tint);
            return true;
        }
    }

    return DrawEquipmentMicroMeshSafe(
        draw_list, eq_desc,
        ix0, iy0, ix1 - ix0, iy1 - iy0, fg_tint);
}
#endif

#if IF_KILL_HUD_HAS_TEX_MANAGER
// 统一 5 级原生图标解析入口（复用 D3D12TexManager：Zone A 静态全量真图 / Equipment1024 / Zone B 动态热检新图 / 种类兜底）
[[nodiscard]] inline render::ResolvedHudIconRef ResolveEquipmentIconForItem(
    const EmptySupportWeaponItem& ew) noexcept {
    const render::HudIconLookupCategory cat =
        ew.is_backpack ? render::HudIconLookupCategory::Backpack
                       : render::HudIconLookupCategory::Weapon;

    // C4 背包实体哈希规范化至 B/MD C4 Pack 主哈希以命中 native_icons1024 高清原生图与 120u 精确轮廓
    const std::uint64_t lookup_item_hash =
        (ew.item_hash == 0x9B75217D8312DD67ULL) ? 0x2A18F81C44A26771ULL : ew.item_hash;

    std::uint32_t fallback_kind = 0u;
    if (ew.is_backpack) {
        const auto bk = static_cast<BackpackKind>(ew.icon_kind);
        if (bk != BackpackKind::None && bk != BackpackKind::Other &&
            static_cast<std::uint32_t>(bk) < 10u) {
            fallback_kind = static_cast<std::uint32_t>(bk);
        } else if (ew.item_hash == 0x0949EEB3DC920324ULL) {
            fallback_kind = static_cast<std::uint32_t>(BackpackKind::SupplyPack);
        }
    } else if (ew.icon_kind > 0 && ew.icon_kind < 21) {
        fallback_kind = static_cast<std::uint32_t>(ew.icon_kind);
    }

    render::ResolvedHudIconRef resolved =
        render::D3D12TexManager::Instance().ResolveUnifiedHudIcon(
            cat,
            lookup_item_hash,
            ew.icon_hash,
            fallback_kind,
            true);

#if IF_KILL_HUD_HAS_EMBEDDED_TEXTURES
    // 当离线环境未绑定 native_icons_atlas_1024 时，保证 NativeIcons1024* 仍具备 Equipment1024/微网格兜底描述符可平滑退化
    if (resolved.equip_desc == nullptr &&
        resolved.source != render::HudIconAtlasSource::None) {
        resolved.equip_desc = ResolveEquipmentIconFallbackForItem(ew);
    }
#endif
    return resolved;
}

inline bool DrawUnifiedHudIconCentered(
    ImDrawList* draw_list,
    const KillAndMarkersHudTextures& active_tex,
    const render::ResolvedHudIconRef& resolved,
    float cx,
    float cy,
    float max_w,
    float max_h,
    float min_dim,
    ImU32 fg_tint,
    ImU32 shadow_tint,
    float& out_half_w) noexcept {
    if (!draw_list || max_w <= 1.0f || max_h <= 1.0f) return false;
    if (resolved.source == render::HudIconAtlasSource::None) return false;

    // 路径 1：native_icons_atlas_1024 借用主图集（Zone A 静态全量真图 / Zone B 40 槽动态热检新图，0 新增 SRV）
    // RCDATA 201 降级守护：NativeIcons1024Static 必须经 IsNativeIconsZoneAUsable 确认非合成降级空白图集，
    // NativeIcons1024Dynamic 仅需 native_icons_atlas_1024 != 0 即可安全采样 Zone B 实时增量上传像素。
    const bool is_native1024_box_valid =
        resolved.box1024.w > 0u &&
        resolved.box1024.h > 0u &&
        (static_cast<std::uint32_t>(resolved.box1024.x) + resolved.box1024.w <= 1024u) &&
        (static_cast<std::uint32_t>(resolved.box1024.y) + resolved.box1024.h <= 1024u);
    const bool can_sample_native1024 =
        is_native1024_box_valid &&
        ((resolved.source == render::HudIconAtlasSource::NativeIcons1024Static &&
          render::D3D12TexManager::IsNativeIconsZoneAUsable(active_tex.native_icons_atlas_1024)) ||
         (resolved.source == render::HudIconAtlasSource::NativeIcons1024Dynamic &&
          active_tex.native_icons_atlas_1024 != ImTextureID{0}));

    if (can_sample_native1024 && active_tex.native_icons_atlas_1024 != ImTextureID{0}) {
        const float src_w = std::max(1.0f, static_cast<float>(resolved.box1024.w));
        const float src_h = std::max(1.0f, static_cast<float>(resolved.box1024.h));
        const float fit   = std::min(max_w / src_w, max_h / src_h);
        const float dw    = std::max(2.0f, src_w * fit);
        const float dh    = std::max(2.0f, src_h * fit);

        float ix0 = cx - dw * 0.5f;
        float iy0 = cy - dh * 0.5f;
        float ix1 = ix0 + dw;
        float iy1 = iy0 + dh;
        render::SnapPixelRect(ix0, iy0, ix1, iy1);
        if (ix1 < ix0 + 1.0f) ix1 = ix0 + 1.0f;
        if (iy1 < iy0 + 1.0f) iy1 = iy0 + 1.0f;
        out_half_w = std::max(min_dim * 0.5f, (ix1 - ix0) * 0.52f);

        if (!CanAppendVerticesSafe(draw_list, 16)) {
            return false;
        }

        ImTextureID tex1024 = render::SelectSharpMipTexture(
            active_tex.native_icons_atlas_1024,
            active_tex.native_icons_atlas_mip1,
            active_tex.native_icons_atlas_mip2,
            src_w, src_h,
            ix1 - ix0, iy1 - iy0);
        if (tex1024 == ImTextureID{0}) {
            tex1024 = active_tex.native_icons_atlas_1024;
        }

        float eff_dim = 1024.0f;
        if (tex1024 != active_tex.native_icons_atlas_1024) {
            if (tex1024 == active_tex.native_icons_atlas_mip2 &&
                active_tex.native_icons_atlas_mip2 != ImTextureID{0}) {
                eff_dim = 256.0f;
            } else if (tex1024 == active_tex.native_icons_atlas_mip1 &&
                       active_tex.native_icons_atlas_mip1 != ImTextureID{0}) {
                eff_dim = 512.0f;
            }
        }

        constexpr float kInv1024 = 1.0f / 1024.0f;
        float u0 = ClampFloat(static_cast<float>(resolved.box1024.x) * kInv1024, 0.0f, 1.0f);
        float v0 = ClampFloat(static_cast<float>(resolved.box1024.y) * kInv1024, 0.0f, 1.0f);
        float u1 = ClampFloat(
            static_cast<float>(static_cast<std::uint32_t>(resolved.box1024.x) + resolved.box1024.w) * kInv1024,
            0.0f, 1.0f);
        float v1 = ClampFloat(
            static_cast<float>(static_cast<std::uint32_t>(resolved.box1024.y) + resolved.box1024.h) * kInv1024,
            0.0f, 1.0f);
        if (u0 > u1) std::swap(u0, u1);
        if (v0 > v1) std::swap(v0, v1);
        ApplyHalfTexelInset(u0, v0, u1, v1, eff_dim, eff_dim);

        // 纯白直通 Alpha + 顶点色染色 + 1px 暗影托底（调用方已仅乘一次透明度）
        draw_list->AddImage(
            tex1024,
            SafePt(ix0 + 1.0f, iy0 + 1.0f),
            SafePt(ix1 + 1.0f, iy1 + 1.0f),
            ImVec2(u0, v0),
            ImVec2(u1, v1),
            shadow_tint);
        draw_list->AddImage(
            tex1024,
            SafePt(ix0, iy0),
            SafePt(ix1, iy1),
            ImVec2(u0, v0),
            ImVec2(u1, v1),
            fg_tint);
        return true;
    }

    // 路径 2：Equipment1024 图集或未传入 native_icons1024 纹理时的无缝回退（含离线微网格）
#if IF_KILL_HUD_HAS_EMBEDDED_TEXTURES
    if (resolved.equip_desc != nullptr) {
        return DrawEquipmentAtlasIconCentered(
            draw_list, active_tex, resolved.equip_desc,
            cx, cy, max_w, max_h, min_dim,
            fg_tint, shadow_tint, out_half_w);
    }
#endif
    return false;
}
#endif

} // namespace

void KillAndMarkersHudRenderer::RenderEmptyWeaponsOverlay(
    ImDrawList* draw_list,
    float viewport_w,
    float viewport_h,
    const WorldHudFrameSnapshot& snapshot,
    const Settings& settings) noexcept {
    RenderEmptyWeaponsOverlayImpl(draw_list, viewport_w, viewport_h, snapshot, settings, textures_);
}

void KillAndMarkersHudRenderer::RenderEmptyWeaponsOverlayImpl(
    ImDrawList* draw_list,
    float viewport_w,
    float viewport_h,
    const WorldHudFrameSnapshot& snapshot,
    const Settings& settings,
    const KillAndMarkersHudTextures& active_tex) noexcept {
    if (!draw_list || !IsEmpty3DOverlayActive(settings)) return;

    const float opacity    = ClampFloat(settings.empty.opacity, 0.05f, 1.0f);
    const float max_dist_m = ClampFloat(settings.empty.max_distance_m, 10.0f, 150.0f);
    const float res_scale  = ComputeCanvasScale(viewport_w, viewport_h);
    const float s          = ClampFloat(res_scale * ClampFloat(settings.empty.marker_scale, 0.50f, 2.50f), 0.45f, 3.5f);
    const bool  lang_en    = (settings.master.hud_language == 1);

    const std::int32_t count = std::clamp(
        snapshot.empty_weapon_count, 0, static_cast<std::int32_t>(kMaxEmptySupportWeapons));
    if (count <= 0) return;
    const float clean_vw = ClampFloat(SanitizeFloat(viewport_w, 0.0f), 0.0f, kCoordMax);
    const float clean_vh = ClampFloat(SanitizeFloat(viewport_h, 0.0f), 0.0f, kCoordMax);
    if (clean_vw < 64.0f || clean_vh < 64.0f) return;
    viewport_w = clean_vw;
    viewport_h = clean_vh;
    ScopedViewportClipGuard viewport_clip(draw_list, viewport_w, viewport_h);

    for (std::int32_t i = 0; i < count; ++i) {
        const EmptySupportWeaponItem& ew   = snapshot.empty_weapons[i];
        const GearMarkerVisualSpec    vis  = ClassifyGearMarkerVisual(ew, settings.empty);
        if (!vis.visible) continue;

        const float dist_m = SanitizeFloat(ew.distance_m, -1.0f);
        if (dist_m < 0.0f || dist_m > max_dist_m) continue;

        // 演示空弹/装备标记支持归一化屏幕坐标 (unit_ref == 0 && on_screen && screen_x/y in (0, 1])，跳过 3D 投影裁剪
        const bool is_demo_norm =
            (ew.unit_ref == 0ULL) &&
            ew.on_screen &&
            std::isfinite(ew.screen_x) && std::isfinite(ew.screen_y) &&
            (ew.screen_x > 0.0f && ew.screen_x <= 1.0f) &&
            (ew.screen_y > 0.0f && ew.screen_y <= 1.0f);

        ResolvedProjection proj{};
        if (is_demo_norm) {
            proj.valid     = true;
            proj.on_screen = true;
            proj.sx        = ew.screen_x * viewport_w;
            proj.sy        = ew.screen_y * viewport_h;
        } else {
            proj = ResolveTargetProjection(
                ew.world_pos, ew.screen_x, ew.screen_y, ew.on_screen,
                snapshot.view_proj_valid, snapshot.view_proj,
                viewport_w, viewport_h, false);
        }
        if (!proj.valid || !proj.on_screen) continue;

        const float dist_fade = (dist_m <= 30.0f)
                                    ? 1.0f
                                    : ClampFloat(1.0f - (dist_m - 30.0f) / std::max(15.0f, max_dist_m - 30.0f) * 0.35f, 0.55f, 1.0f);
        const float a  = opacity * dist_fade;
        const float sx = render::SnapPixelCoord(ClampFloat(proj.sx, 14.0f, std::max(14.0f, viewport_w - 14.0f)));
        const float sy = render::SnapPixelCoord(ClampFloat(proj.sy, 14.0f, std::max(14.0f, viewport_h - 14.0f)));

        const ImU32 icon_tint   = ModulateColAlpha(vis.icon_col, a);
        const ImU32 panel_bg    = ModulateColAlpha(vis.bg_col, a * 0.88f);
        const ImU32 panel_edge  = ModulateColAlpha(vis.border_col, a * 0.88f);
        const ImU32 text_col    = ModulateColAlpha(vis.text_col, a);
        const ImU32 sh_tint     = MakeCol(8, 10, 14, a * 0.82f);

        bool drew_equip_icon = false;
        float icon_half_w    = 12.0f * s;
#if IF_KILL_HUD_HAS_TEX_MANAGER
        const render::ResolvedHudIconRef resolved_icon = ResolveEquipmentIconForItem(ew);
        if (resolved_icon.source != render::HudIconAtlasSource::None) {
            drew_equip_icon = DrawUnifiedHudIconCentered(
                draw_list, active_tex, resolved_icon,
                sx, sy, 34.0f * s, 26.0f * s, 10.0f,
                icon_tint, sh_tint, icon_half_w);
            icon_half_w = std::max(9.0f * s, icon_half_w);
        }
#elif IF_KILL_HUD_HAS_EMBEDDED_TEXTURES
        if (const auto* eq_desc = ResolveEquipmentIconFallbackForItem(ew)) {
            drew_equip_icon = DrawEquipmentAtlasIconCentered(
                draw_list, active_tex, eq_desc,
                sx, sy, 34.0f * s, 26.0f * s, 10.0f,
                icon_tint, sh_tint, icon_half_w);
            icon_half_w = std::max(9.0f * s, icon_half_w);
        }
#else
        (void)active_tex;
#endif
        const float r = drew_equip_icon ? icon_half_w : (9.5f * s);
        if (!drew_equip_icon) {
            ScopedWhitePixelTextureGuard white_tex_guard(draw_list);
            if (vis.kind == GearMarkerVisualKind::OwnEmpty || vis.kind == GearMarkerVisualKind::TeammateEmpty) {
                DrawDiamondMarker(
                    draw_list, sx, sy, r, r,
                    MakeCol(64, 12, 16, a * 0.88f), icon_tint, 1.6f * s);
                const float x_arm = 4.0f * s;
                const ImU32 x_col = MakeCol(255, 195, 195, a);
                DrawLineDirect(draw_list, SafePt(sx - x_arm, sy - x_arm), SafePt(sx + x_arm, sy + x_arm), x_col, 1.8f * s);
                DrawLineDirect(draw_list, SafePt(sx - x_arm, sy + x_arm), SafePt(sx + x_arm, sy - x_arm), x_col, 1.8f * s);
            } else if (vis.kind == GearMarkerVisualKind::OwnLoadedBackpack) {
                const float br = 8.0f * s;
                DrawChamferedPanel(
                    draw_list, sx - br, sy - br, sx + br, sy + br, 3.0f * s, 0.0f,
                    MakeCol(34, 24, 8, a * 0.88f), icon_tint, 1.6f * s);
                if (CanAppendVerticesSafe(draw_list, 8)) {
                    draw_list->AddRectFilled(
                        SafePt(sx - 3.0f * s, sy - 2.0f * s),
                        SafePt(sx + 3.0f * s, sy + 2.0f * s),
                        icon_tint);
                }
            } else {
                DrawDiamondMarker(
                    draw_list, sx, sy, r, r,
                    MakeCol(10, 34, 38, a * 0.88f), icon_tint, 1.6f * s);
                if (CanAppendVerticesSafe(draw_list, 8)) {
                    draw_list->AddRectFilled(
                        SafePt(sx - 2.5f * s, sy - 2.5f * s),
                        SafePt(sx + 2.5f * s, sy + 2.5f * s),
                        MakeCol(225, 255, 248, a));
                }
            }
        }

        char equip_name_buf[64]{};
        const char* equip_label = TranslateEmptyEquipmentName(
            ew.item_hash, ew.name_zh, ew.is_backpack, lang_en, equip_name_buf);

        StackText<128> tag_txt{};
        tag_txt.AppendLiteral(lang_en ? vis.badge_en : vis.badge_zh);
        tag_txt.AppendUtf8Bounded(equip_label, 63, 24);

        // 本人有弹/可用支援武器与背包：追加具体余量（如 2/3 发 或 [4/4 格]），与红色空弹清晰区分
        if (!ew.is_empty && ew.ammo_cur >= 0) {
            tag_txt.AppendChar(' ');
            if (ew.is_backpack) {
                tag_txt.AppendChar('[');
                tag_txt.AppendInt32(ew.ammo_cur);
                if (ew.ammo_max > 0) {
                    tag_txt.AppendChar('/');
                    tag_txt.AppendInt32(ew.ammo_max);
                }
                tag_txt.AppendLiteral(lang_en ? "]" : "格]");
            } else {
                tag_txt.AppendInt32(ew.ammo_cur);
                if (ew.ammo_max > 0) {
                    tag_txt.AppendChar('/');
                    tag_txt.AppendInt32(ew.ammo_max);
                }
                if (!lang_en) {
                    tag_txt.AppendLiteral("发");
                }
            }
        }

        tag_txt.AppendChar(' ');
        tag_txt.AppendDistanceMeters(dist_m);

        const float fs          = ClampFloat(std::round(13.0f * s), 9.0f, 32.0f);
        bool        tag_missing = false;
        const float tw          = MeasureTextWidthSafe(draw_list, fs, tag_txt.Begin(), tag_txt.End(), &tag_missing);
        const float pad_x       = 6.0f * s;
        const float box_w       = std::min(tw + pad_x * 2.0f, std::max(80.0f, viewport_w - 16.0f));
        const float box_h       = fs + 5.0f * s;

        float bx0 = sx + r + 5.0f * s;
        if (bx0 + box_w > viewport_w - 8.0f) {
            bx0 = sx - r - 5.0f * s - box_w;
        }
        bx0 = ClampFloat(bx0, 8.0f, std::max(8.0f, viewport_w - box_w - 8.0f));
        float by0 = ClampFloat(sy - box_h * 0.5f, 8.0f, std::max(8.0f, viewport_h - box_h - 8.0f));
        float bx1 = bx0 + box_w;
        float by1 = by0 + box_h;
        render::SnapPixelRect(bx0, by0, bx1, by1);

        DrawChamferedPanel(
            draw_list, bx0, by0, bx1, by1, 4.0f * s, 0.0f,
            panel_bg, panel_edge, 1.0f * s);

        DrawShadowTextSafe(
            draw_list, fs, bx0 + pad_x, by0 + ((by1 - by0) - fs) * 0.5f - 0.5f * s,
            text_col, tag_txt.Begin(), tag_txt.End(), 0.88f, tag_missing ? 1 : 0);
    }
}

// ============================================================================
// 子系统 3A-Map：1:1 复刻 `src_04_empty.lua` 原生 Tab 小地图红标渲染（默认 <= 50m 空弹/空包）
// ============================================================================
void KillAndMarkersHudRenderer::RenderNativeMinimapOverlay(
    ImDrawList* draw_list,
    float viewport_w,
    float viewport_h,
    const WorldHudFrameSnapshot& snapshot,
    const Settings& settings,
    const KillAndMarkersHudTextures* override_textures) noexcept {
    const KillAndMarkersHudTextures& active_tex =
        (override_textures != nullptr) ? *override_textures : textures_;
    RenderNativeMinimapOverlayImpl(draw_list, viewport_w, viewport_h, snapshot, settings, active_tex);
}

void KillAndMarkersHudRenderer::RenderNativeMinimapOverlayImpl(
    ImDrawList* draw_list,
    float viewport_w,
    float viewport_h,
    const WorldHudFrameSnapshot& snapshot,
    const Settings& settings,
    const KillAndMarkersHudTextures& active_tex) noexcept {
    if (!draw_list || !IsNativeMinimapOverlayReady(settings, snapshot)) return;

    const std::int32_t count = std::clamp(
        snapshot.empty_weapon_count, 0, static_cast<std::int32_t>(kMaxEmptySupportWeapons));
    if (count <= 0) return;

    const float clean_vw = ClampFloat(SanitizeFloat(viewport_w, 0.0f), 0.0f, kCoordMax);
    const float clean_vh = ClampFloat(SanitizeFloat(viewport_h, 0.0f), 0.0f, kCoordMax);
    if (clean_vw < 64.0f || clean_vh < 64.0f) return;

    ScopedViewportClipGuard viewport_clip(draw_list, clean_vw, clean_vh);

    const float opacity       = ClampFloat(settings.empty.opacity, 0.05f, 1.0f);
    const auto  alpha_u8      = FloatAlphaToU8(opacity);
    const ImU32 minimap_red   = IM_COL32(255, 46, 46, alpha_u8);
    const ImU32 minimap_sh    = MakeCol(8, 6, 10, opacity * 0.85f);

    const bool has_ref_pos = std::isfinite(snapshot.camera_pos[0]) &&
                             std::isfinite(snapshot.camera_pos[1]) &&
                             std::isfinite(snapshot.camera_pos[2]) &&
                             (std::fabs(snapshot.camera_pos[0]) + std::fabs(snapshot.camera_pos[1]) + std::fabs(snapshot.camera_pos[2]) > 0.01f);
    const float* ref_pos = has_ref_pos ? snapshot.camera_pos : nullptr;

    for (std::int32_t i = 0; i < count; ++i) {
        const EmptySupportWeaponItem& ew = snapshot.empty_weapons[i];
        if (!ShouldDrawMinimapItem(ew, settings.empty, ref_pos)) continue;

        const NativeMinimapProjection proj = ProjectToNativeMinimap(
            snapshot.minimap_view,
            ew.world_pos[0],
            ew.world_pos[1],
            clean_vw,
            clean_vh,
            1.0f);
        if (!proj.valid || !proj.inside_circle) continue;

        const float sx   = render::SnapPixelCoord(ClampFloat(proj.screen_x, 4.0f, std::max(4.0f, clean_vw - 4.0f)));
        const float sy   = render::SnapPixelCoord(ClampFloat(proj.screen_y, 4.0f, std::max(4.0f, clean_vh - 4.0f)));
        const float size = ClampFloat(proj.icon_size, 10.0f, 64.0f);

        bool drew_atlas = false;
        float dummy_hw  = size * 0.5f;
#if IF_KILL_HUD_HAS_TEX_MANAGER
        const render::ResolvedHudIconRef resolved_icon = ResolveEquipmentIconForItem(ew);
        if (resolved_icon.source != render::HudIconAtlasSource::None) {
            drew_atlas = DrawUnifiedHudIconCentered(
                draw_list, active_tex, resolved_icon,
                sx, sy, size, size, 8.0f,
                minimap_red, minimap_sh, dummy_hw);
        }
#elif IF_KILL_HUD_HAS_EMBEDDED_TEXTURES
        if (const auto* eq_desc = ResolveEquipmentIconFallbackForItem(ew)) {
            drew_atlas = DrawEquipmentAtlasIconCentered(
                draw_list, active_tex, eq_desc,
                sx, sy, size, size, 8.0f,
                minimap_red, minimap_sh, dummy_hw);
        }
#else
        (void)active_tex;
#endif
        if (!drew_atlas) {
            ScopedWhitePixelTextureGuard white_tex_guard(draw_list);
            const float rad = std::max(5.0f, size * 0.42f);
            const float th  = std::max(1.4f, size * 0.08f);
            if (ew.is_backpack) {
                DrawChamferedPanel(
                    draw_list, sx - rad, sy - rad, sx + rad, sy + rad, std::max(2.0f, rad * 0.3f), 0.0f,
                    MakeCol(42, 8, 10, opacity * 0.72f), minimap_red, th);
                const float bar = rad * 0.45f;
                DrawLineDirect(draw_list, SafePt(sx - bar, sy), SafePt(sx + bar, sy), minimap_red, th);
            } else {
                DrawDiamondMarker(
                    draw_list, sx, sy, rad, rad,
                    MakeCol(42, 8, 10, opacity * 0.72f), minimap_red, th);
                const float arm = rad * 0.40f;
                DrawLineDirect(draw_list, SafePt(sx - arm, sy - arm), SafePt(sx + arm, sy + arm), minimap_red, th);
                DrawLineDirect(draw_list, SafePt(sx - arm, sy + arm), SafePt(sx + arm, sy - arm), minimap_red, th);
            }
        }
    }
}

// ============================================================================
// 子系统 3B：极简透明重甲 10 杀里程碑播报 + 飞鹰/补给战术吐司
// ============================================================================
void KillAndMarkersHudRenderer::UpdateAndRenderActionToasts(
    ImDrawList* draw_list,
    float viewport_w,
    float viewport_h,
    float dt_sec,
    const WorldHudFrameSnapshot& snapshot,
    const Settings& settings) noexcept {
    if (!draw_list) return;
    const float clean_vw = ClampFloat(SanitizeFloat(viewport_w, 0.0f), 0.0f, kCoordMax);
    const float clean_vh = ClampFloat(SanitizeFloat(viewport_h, 0.0f), 0.0f, kCoordMax);
    if (clean_vw < 64.0f || clean_vh < 64.0f) return;
    viewport_w = clean_vw;
    viewport_h = clean_vh;

    const bool  lang_en        = (settings.master.hud_language == 1);
    const float res_scale      = ComputeCanvasScale(viewport_w, viewport_h);
    const bool  hidden_by_menu = snapshot.in_pause_or_mod_menu && !snapshot.tab_held;

    if (hidden_by_menu) {
        // 菜单打开且未按住 Tab 期间：暂停可见倒计时并仅累计绝对墙钟上限（30s 防残留），不消费测试序列号也不绘制
        for (auto& slot : toasts_) {
            if (!slot.active) continue;
            slot.pending_reveal = true;
            slot.wall_age_sec += dt_sec;
            if (slot.wall_age_sec > 30.0f) {
                slot.active = false;
            }
        }
        for (auto& hn : heavy_notices_) {
            if (!hn.active) continue;
            hn.pending_reveal = true;
            hn.wall_age_sec += dt_sec;
            if (hn.wall_age_sec > 30.0f) {
                hn.active = false;
            }
        }
        return;
    }

    ScopedViewportClipGuard viewport_clip(draw_list, viewport_w, viewport_h);

    if (eagle_suggest_cooldown_sec_ > 0.0f) {
        eagle_suggest_cooldown_sec_ = std::max(0.0f, eagle_suggest_cooldown_sec_ - dt_sec);
    }

    // 消费「测试重甲播报」上升沿（无论在舰桥或实战均即时推入原版 7 种样本循环卡片）
    if (snapshot.heavy_notice_test_seq == 0u) {
        last_heavy_notice_test_seq_ = 0u;
    } else if (snapshot.heavy_notice_test_seq != last_heavy_notice_test_seq_) {
        last_heavy_notice_test_seq_ = snapshot.heavy_notice_test_seq;
        struct HeavyTestSample {
            std::uint64_t type_hash;
            const char*   zh;
            const char*   en;
        };
        static constexpr HeavyTestSample kHeavySamples[7] = {
            {0x1A7FCDFF98C664B0ULL, "强袭虫",     "Charger"},
            {0x9E2E17F2CCCCAFDDULL, "喷吐泰坦",   "Bile Titan"},
            {0xDCF8E74212FBEE3BULL, "穿刺虫",     "Impaler"},
            {0x96BA14C9EBB49CE1ULL, "巨型机器人", "Hulk"},
            {0x53D8919D7B8ABD67ULL, "坦克",       "Tank"},
            {0xD37E8D120D2836E3ULL, "工厂跨步者", "Factory Strider"},
            {0x965EAE5A51ACDD4AULL, "收割者",     "Harvester"},
        };
        const std::uint32_t cycle = heavy_notice_test_cycle_++;
        const auto&         smp   = kHeavySamples[cycle % 7u];
        const std::int32_t  cnt   = static_cast<std::int32_t>(((cycle % 6u) + 1u) * 10u);
        PushHeavyMilestoneNotice(
            cnt,
            smp.type_hash,
            smp.zh,
            smp.en,
            settings.kill.heavy_notice_hold_s,
            settings.kill.heavy_notice_fade_s,
            true);
    }

    // 消费模块自检吐司上升沿 (kind 1..5 -> 中英双语战术自检卡片，持续 4.5s)
    if (snapshot.test_toast_seq == 0u) {
        last_test_toast_seq_ = 0u;
    } else if (snapshot.test_toast_seq != last_test_toast_seq_) {
        last_test_toast_seq_ = snapshot.test_toast_seq;
        const bool has_detail = (snapshot.test_toast_detail[0] != '\0');
        switch (snapshot.test_toast_kind) {
            case 1u:
                PushToast(
                    ToastKind::TestAlert,
                    lang_en ? "PROXIMITY ALERT TEST" : "01 声音 · 重型警报自检",
                    has_detail ? snapshot.test_toast_detail
                               : (lang_en ? "Heavy proximity alert audio active" : "普通重型接近警报音试听中"),
                    IM_COL32(255, 168, 64, 255), 4.5f);
                break;
            case 2u:
                PushToast(
                    ToastKind::TestAlert,
                    lang_en ? "BOSS PROXIMITY TEST" : "01 声音 · Boss 警报自检",
                    has_detail ? snapshot.test_toast_detail
                               : (lang_en ? "Apex boss proximity alert audio active" : "巨型 Boss 专属警报音试听中"),
                    IM_COL32(255, 86, 86, 255), 4.5f);
                break;
            case 3u:
                PushToast(
                    ToastKind::TestStatus,
                    lang_en ? "EAGLE REARM SELF-CHECK" : "03 飞鹰 · 状态自检 (无按键发送)",
                    has_detail ? snapshot.test_toast_detail
                               : (lang_en ? "Eagle rearm monitor standing by" : "飞鹰自动补给监测正常待命"),
                    IM_COL32(82, 212, 255, 255), 4.5f);
                break;
            case 4u:
                PushToast(
                    ToastKind::TestStatus,
                    lang_en ? "SUPPLY PACK SELF-CHECK" : "06 补给 · 背包自检 (无5键发送)",
                    has_detail ? snapshot.test_toast_detail
                               : (lang_en ? "Supply pack monitor standing by" : "智能补给背包监测正常待命"),
                    IM_COL32(110, 235, 138, 255), 4.5f);
                break;
            case 5u:
                PushToast(
                    ToastKind::TestStatus,
                    lang_en ? "SUITE FULL SELF-CHECK" : "00 整合包 · 全功能模块自检",
                    has_detail ? snapshot.test_toast_detail
                               : (lang_en ? "All HUD visual demos & notices active" : "击杀明细/重甲播报/空弹/QScan 全演示已激活"),
                    IM_COL32(170, 224, 255, 255), 4.5f);
                break;
            default:
                PushToast(
                    ToastKind::TestStatus,
                    lang_en ? "MODULE SELF-CHECK" : "冰羽绫纱 · 模块自检",
                    has_detail ? snapshot.test_toast_detail
                               : (lang_en ? "Diagnostic check triggered" : "模块自检已触发"),
                    IM_COL32(140, 212, 255, 255), 4.5f);
                break;
        }
    }

    // 提取本地玩家及各槽位当前重甲击杀与代表敌种
    const HeavyKillTrackInfo hk = ExtractHeavyKillTrackInfo(snapshot);

    const bool counter_reset =
        (snapshot.eagle_rearm_triggered_count < last_eagle_triggered_count_) ||
        (snapshot.auto_supply_triggered_count < last_supply_triggered_count_) ||
        (last_phase_ != GamePhase::InMission && snapshot.phase == GamePhase::InMission);

    if (!baseline_initialized_ || counter_reset) {
        baseline_initialized_        = true;
        last_eagle_triggered_count_  = snapshot.eagle_rearm_triggered_count;
        last_supply_triggered_count_ = snapshot.auto_supply_triggered_count;
        last_eagle_suggested_        = snapshot.eagle_rearm_suggested;
        last_local_heavy_kills_      = hk.local_heavy;
        for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
            last_slot_heavy_kills_[i] = hk.slot_valid[i] ? hk.slot_heavy[i] : 0;
        }
        last_phase_                  = snapshot.phase;
    } else {
        last_phase_ = snapshot.phase;

        if (snapshot.eagle_rearm_triggered_count > last_eagle_triggered_count_) {
            last_eagle_triggered_count_ = snapshot.eagle_rearm_triggered_count;
            if (config::IsEagleModuleActive(settings) && settings.eagle.toast_enabled) {
                PushToast(
                    ToastKind::EagleRearmExec,
                    lang_en ? "EAGLE-1 AUTO REARM" : "飞鹰一号 · 自动重装已触发",
                    lang_en ? "Airspace clear — Eagle returning to rearm" : "空域安全，已自动执行飞鹰返航补给指令",
                    IM_COL32(82, 212, 255, 255), 3.0f);
            }
        }

        if (!last_eagle_suggested_ && snapshot.eagle_rearm_suggested && eagle_suggest_cooldown_sec_ <= 0.01f) {
            eagle_suggest_cooldown_sec_ = 12.0f;
            if (config::IsEagleModuleActive(settings) && settings.eagle.toast_enabled) {
                PushToast(
                    ToastKind::EagleSuggested,
                    lang_en ? "EAGLE REARM READY" : "飞鹰战备 · 建议返航重装",
                    lang_en ? "Primary ordnance depleted — rearm recommended" : "主力轰炸余量达阈值，空档期自动重装就绪",
                    IM_COL32(255, 206, 72, 255), 3.0f);
            }
        }
        last_eagle_suggested_ = snapshot.eagle_rearm_suggested;

        if (snapshot.auto_supply_triggered_count > last_supply_triggered_count_) {
            last_supply_triggered_count_ = snapshot.auto_supply_triggered_count;
            if (config::IsSupplyModuleActive(settings) && settings.supply.toast_enabled) {
                PushToast(
                    ToastKind::AutoSupplyExec,
                    lang_en ? "AUTO RESUPPLY PACK" : "智能补给包 · 自动补给已触发",
                    lang_en ? "Ammunition & stims replenished from pack" : "检测到资源满足补给阈值，已自动触发背包补给",
                    IM_COL32(110, 235, 138, 255), 3.0f);
            }
        }

        // 原版重甲 10 杀里程碑上升沿检测 (step = 10，即使击杀面板被热键折叠依然放行)
        if (hk.has_local) {
            if (hk.local_heavy > last_local_heavy_kills_) {
                if (settings.master.mod_kill && settings.kill.heavy_notice_enabled &&
                    (hk.local_heavy / 10) > (last_local_heavy_kills_ / 10)) {
                    const std::int32_t milestone_cnt = (hk.local_heavy / 10) * 10;
                    PushHeavyMilestoneNotice(
                        milestone_cnt,
                        hk.local_top_hash,
                        hk.local_top_zh ? hk.local_top_zh : "重甲单位",
                        hk.local_top_zh ? "" : "heavy units",
                        settings.kill.heavy_notice_hold_s,
                        settings.kill.heavy_notice_fade_s);
                }
                last_local_heavy_kills_ = hk.local_heavy;
            } else if (hk.local_heavy < last_local_heavy_kills_) {
                last_local_heavy_kills_ = hk.local_heavy;
            }
            for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
                if (hk.slot_valid[i]) {
                    last_slot_heavy_kills_[i] = hk.slot_heavy[i];
                }
            }
        } else {
            for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
                if (!hk.slot_valid[i]) continue;
                const std::int32_t hv = hk.slot_heavy[i];
                if (hv > last_slot_heavy_kills_[i]) {
                    if (settings.master.mod_kill && settings.kill.heavy_notice_enabled &&
                        (hv / 10) > (last_slot_heavy_kills_[i] / 10)) {
                        const std::int32_t milestone_cnt = (hv / 10) * 10;
                        const std::uint64_t top_h = (snapshot.kill_stats[i].top_heavies[0].count > 0)
                            ? snapshot.kill_stats[i].top_heavies[0].type_hash : 0ULL;
                        const char* top_z = (snapshot.kill_stats[i].top_heavies[0].count > 0 &&
                                             snapshot.kill_stats[i].top_heavies[0].name_zh[0] != '\0')
                            ? snapshot.kill_stats[i].top_heavies[0].name_zh : nullptr;
                        PushHeavyMilestoneNotice(
                            milestone_cnt,
                            top_h,
                            top_z ? top_z : "重甲单位",
                            top_z ? "" : "heavy units",
                            settings.kill.heavy_notice_hold_s,
                            settings.kill.heavy_notice_fade_s);
                    }
                    last_slot_heavy_kills_[i] = hv;
                } else if (hv < last_slot_heavy_kills_[i]) {
                    last_slot_heavy_kills_[i] = hv;
                }
            }
            last_local_heavy_kills_ = hk.local_heavy;
        }
    }

    // ------------------------------------------------------------------------
    // 1) 绘制右侧 3 秒战术吐司提示栈（背景严格随 cfg.bg_opacity 0% 全透明无底框 <-> 100% 纯黑平滑过渡）
    // ------------------------------------------------------------------------
    const float toast_op01    = ClampFloat(ResolveKillBgOpacityPct(settings.kill) * 0.01f, 0.0f, 1.0f);
    const float toast_txop    = ResolveKillTextOpacityPct(settings.kill);
    const float toast_tx_base = ClampFloat(std::min(100.0f, toast_txop) * 0.01f, 0.0f, 1.0f);
    const float toast_txgain  = std::max(1.0f, toast_txop / 100.0f);
    const float toast_sh01    = static_cast<float>(ComputeKillTextShadowAlpha(toast_txop)) / 255.0f;
    const float toast_sh_off  = ClampFloat(std::floor(res_scale + 0.5f), 1.0f, 2.0f);

    float toast_y = viewport_h * 0.24f;
    for (std::size_t i = 0; i < kMaxToastSlots; ++i) {
        ToastSlot& slot = toasts_[i];
        if (!slot.active) continue;

        slot.pending_reveal = false;
        slot.remaining_sec -= dt_sec;
        slot.wall_age_sec  += dt_sec;
        if (slot.remaining_sec <= 0.0f || slot.wall_age_sec > 30.0f) {
            slot.active = false;
            continue;
        }

        const float dur      = std::max(0.5f, slot.duration_sec);
        const float elapsed  = ClampFloat(dur - slot.remaining_sec, 0.0f, dur);
        const float eff_elap = (dt_sec <= 1e-5f && elapsed <= 1e-5f) ? 0.18f : elapsed;
        const float slide_in = (eff_elap < 0.18f) ? (eff_elap / 0.18f) : 1.0f;
        const float ease_in  = 1.0f - (1.0f - slide_in) * (1.0f - slide_in);
        const float fade_out = (slot.remaining_sec < 0.45f)
                                   ? ClampFloat(slot.remaining_sec / 0.45f, 0.0f, 1.0f)
                                   : 1.0f;
        const float alpha    = ease_in * fade_out;
        if (alpha <= 0.01f || toast_tx_base <= 0.001f) continue;

        const auto fg_a = FloatAlphaToU8(alpha * toast_tx_base);
        if (fg_a == 0u) continue;
        const auto sh_a = FloatAlphaToU8(alpha * toast_sh01);

        const float title_fs      = ClampFloat(std::round(14.5f * res_scale), 10.0f, 36.0f);
        const float desc_fs       = ClampFloat(std::round(12.5f * res_scale), 9.0f, 30.0f);
        bool        title_missing = false;
        bool        desc_missing  = false;
        const float w_title       = MeasureTextWidthSafe(draw_list, title_fs, slot.title_utf8, nullptr, &title_missing);
        const float w_desc        = MeasureTextWidthSafe(draw_list, desc_fs, slot.detail_utf8, nullptr, &desc_missing);

        const float toast_bar_w = std::max(2.0f, std::floor(3.0f * res_scale + 0.5f));
        const float pad_x       = 12.0f * res_scale;
        const float card_w      = ClampFloat(
            std::max(w_title, w_desc) + pad_x * 2.0f + toast_bar_w + 8.0f * res_scale,
            220.0f * res_scale, viewport_w * 0.45f);
        const float card_h      = title_fs + desc_fs + 16.0f * res_scale;

        const float slide_offset_x = (1.0f - ease_in) * 32.0f * res_scale;
        float cx0 = ClampFloat(
            viewport_w - card_w - 22.0f * res_scale + slide_offset_x,
            8.0f, std::max(8.0f, viewport_w - 8.0f));
        float cy0 = toast_y;
        float cx1 = cx0 + card_w;
        float cy1 = cy0 + card_h;
        render::SnapPixelRect(cx0, cy0, cx1, cy1);
        const float snapped_w = std::max(80.0f, cx1 - cx0);

        {
            ScopedWhitePixelTextureGuard white_tex_guard(draw_list);
            const float bg_a01 = toast_op01 * alpha;
            if (bg_a01 > 0.001f && CanAppendVerticesSafe(draw_list, 24)) {
                const auto a_bg    = FloatAlphaToU8(bg_a01);
                const auto a_frame = static_cast<std::uint8_t>(std::clamp(std::floor(38.0f * bg_a01 + 0.5f), 0.0f, 255.0f));
                draw_list->AddRectFilled(SafePt(cx0, cy0), SafePt(cx1, cy1), MakeColU8(0, 0, 0, a_bg));
                if (a_frame > 0u) {
                    draw_list->AddRect(SafePt(cx0, cy0), SafePt(cx1, cy1), MakeColU8(255, 255, 255, a_frame), 0.0f, 0, 1.0f);
                }
            }

            if (CanAppendVerticesSafe(draw_list, 12)) {
                draw_list->AddRectFilled(
                    SafePt(cx0, cy0), SafePt(cx0 + toast_bar_w, cy1),
                    ModulateColAlpha(slot.accent_col, alpha * toast_tx_base));

                const float ratio  = ClampFloat(slot.remaining_sec / dur, 0.0f, 1.0f);
                const float prog_h = std::max(1.5f, 2.0f * res_scale);
                draw_list->AddRectFilled(
                    SafePt(cx0 + toast_bar_w, cy1 - prog_h),
                    SafePt(cx0 + toast_bar_w + std::max(0.0f, snapped_w - toast_bar_w - 6.0f * res_scale) * ratio, cy1),
                    ModulateColAlpha(slot.accent_col, alpha * toast_tx_base * 0.85f));
            }
        }

        LocalClipGuard toast_clip(draw_list, cx0, cy0, cx1 - 2.0f, cy1, true);
        if (toast_clip.IsActive()) {
            const auto ar = static_cast<std::uint8_t>((slot.accent_col >> IM_COL32_R_SHIFT) & 0xFFu);
            const auto ag = static_cast<std::uint8_t>((slot.accent_col >> IM_COL32_G_SHIFT) & 0xFFu);
            const auto ab = static_cast<std::uint8_t>((slot.accent_col >> IM_COL32_B_SHIFT) & 0xFFu);
            DrawKillHudText(
                draw_list, title_fs, cx0 + pad_x, cy0 + 4.5f * res_scale,
                ar, ag, ab, fg_a, toast_txgain, sh_a, toast_sh_off,
                slot.title_utf8, nullptr, title_missing ? 1 : 0);
            DrawKillHudText(
                draw_list, desc_fs, cx0 + pad_x, cy0 + 6.5f * res_scale + title_fs,
                238, 244, 252, fg_a, toast_txgain, sh_a, toast_sh_off,
                slot.detail_utf8, nullptr, desc_missing ? 1 : 0);
        }

        toast_y += (cy1 - cy0) + 8.0f * res_scale;
    }

    // ------------------------------------------------------------------------
    // 2) 绘制极简透明重甲 10 杀里程碑播报（无立绘、无华丽外框；0% 全透明悬浮 <-> 100% 纯黑不透明）
    // ------------------------------------------------------------------------
    const bool allow_combat_heavy_notice = settings.master.mod_kill && settings.kill.heavy_notice_enabled;
    bool       has_any_heavy_notice      = false;
    for (auto& hn : heavy_notices_) {
        if (!hn.active) continue;
        if (!allow_combat_heavy_notice && !hn.is_test) {
            hn.active = false;
            continue;
        }
        has_any_heavy_notice = true;
    }
    if (!has_any_heavy_notice) {
        return;
    }

    const float factor = ClampFloat(settings.kill.heavy_notice_scale, 0.0f, 1.5f);
    if (factor <= 0.01f) return;

    const float ui_scale = ResolveKillScale(settings.kill);
    const float op01     = ClampFloat(ResolveKillBgOpacityPct(settings.kill) * 0.01f, 0.0f, 1.0f);
    const float txop_pct = ResolveKillTextOpacityPct(settings.kill);
    const float txgain   = std::max(1.0f, txop_pct / 100.0f);
    const float tx_base  = ClampFloat(std::min(100.0f, txop_pct) * 0.01f, 0.0f, 1.0f);
    const float tx_sh01  = static_cast<float>(ComputeKillTextShadowAlpha(txop_pct)) / 255.0f;

    const float font_sz  = std::max(10.0f, std::floor(24.0f * res_scale * ui_scale + 0.5f)) * factor;
    const float base_x   = viewport_w * ClampFloat(settings.kill.heavy_notice_x_pct, 0.0f, 75.0f) * 0.01f;
    const float base_top = viewport_h * ClampFloat(settings.kill.heavy_notice_y_pct, 5.0f, 85.0f) * 0.01f;
    const float bar_w    = std::max(2.0f, std::floor(3.0f * res_scale * factor + 0.5f));
    const float pad_x    = std::max(8.0f, std::floor(14.0f * res_scale * factor + 0.5f));
    const float pad_y    = std::max(6.0f, std::floor(10.0f * res_scale * factor + 0.5f));
    const float line_gap = std::max(3.0f, std::floor(5.0f * res_scale * factor + 0.5f));
    const float max_cw   = std::min(
        std::max(120.0f, viewport_w - 16.0f),
        std::max(120.0f, viewport_w - base_x - 16.0f));
    const float avail_max_tw = std::max(48.0f, max_cw - bar_w - pad_x * 2.0f);

    float offset_y = 0.0f;
    for (std::size_t i = 0; i < kMaxHeavyNotices; ++i) {
        HeavyNoticeCard& hn = heavy_notices_[i];
        if (!hn.active) continue;

        hn.pending_reveal = false;
        hn.elapsed_sec   += dt_sec;
        hn.wall_age_sec  += dt_sec;
        const float total_life = hn.hold_sec + hn.fade_sec;
        if (hn.elapsed_sec >= total_life || hn.wall_age_sec > 30.0f) {
            hn.active = false;
            continue;
        }

        float fade_alpha = 1.0f;
        if (hn.elapsed_sec > hn.hold_sec) {
            fade_alpha = (hn.fade_sec > 0.01f)
                             ? ClampFloat(1.0f - (hn.elapsed_sec - hn.hold_sec) / hn.fade_sec, 0.0f, 1.0f)
                             : 0.0f;
        }
        if (fade_alpha <= 0.01f) continue;

        const auto fg_a = FloatAlphaToU8(fade_alpha * tx_base);
        if (tx_base <= 0.001f || fg_a == 0u) continue;

        char fb_buf[64]{};
        const char* unit_name = TranslateEnemyName(hn.type_hash, hn.name_zh, hn.name_en, lang_en, fb_buf);

        StackText<96> line1{};
        line1.AppendLiteral(lang_en ? "This mission: eliminated" : "本场战斗已击杀");

        StackText<112> line2{};
        line2.AppendInt32(hn.count);
        line2.AppendLiteral(lang_en ? " " : " 个");
        line2.AppendUtf8Bounded(unit_name, 63, 14);

        StackText<96>  s1{};
        StackText<112> s2{};
        float          w1         = 0.0f;
        float          w2         = 0.0f;
        bool           s1_missing = false;
        bool           s2_missing = false;
        const float    fs1        = FitTextInWidth(draw_list, line1.Begin(), line1.len + 1u, avail_max_tw, font_sz, 9.0f, false, s1, &w1, &s1_missing);
        const float    fs2        = FitTextInWidth(draw_list, line2.Begin(), line2.len + 1u, avail_max_tw, font_sz, 9.0f, true,  s2, &w2, &s2_missing);

        const float card_w       = ClampFloat(std::max(w1, w2) + bar_w + pad_x * 2.0f, std::min(max_cw, 180.0f * res_scale * factor), max_cw);
        const float text_block_h = fs1 + line_gap + fs2;
        const float raw_ch       = std::max(44.0f * res_scale * factor, text_block_h + pad_y * 2.0f);

        float cx  = ClampFloat(base_x, 8.0f, std::max(8.0f, viewport_w - card_w - 8.0f));
        float cy  = base_top + offset_y;
        float cx1 = cx + card_w;
        float cy1 = cy + raw_ch;
        render::SnapPixelRect(cx, cy, cx1, cy1);
        const float snapped_cw = std::max(80.0f, cx1 - cx);
        const float snapped_ch = std::max(40.0f, cy1 - cy);
        if (cy + snapped_ch > viewport_h - 12.0f) break;

        LocalClipGuard nclip(draw_list, cx, cy, cx + snapped_cw, cy + snapped_ch, true);
        if (nclip.IsActive()) {
            {
                ScopedWhitePixelTextureGuard white_tex_guard(draw_list);
                // 1) 背景严格绑定 op01 * fade_alpha：0% 完全无框透明悬浮，100% 纯黑不透明底 (Alpha = 255)；文字 0% 透明时同步隐藏空黑框
                const float bg_a01 = op01 * fade_alpha;
                if (tx_base > 0.001f && fg_a > 0u && bg_a01 > 0.001f && CanAppendVerticesSafe(draw_list, 24)) {
                    const auto a_bg    = FloatAlphaToU8(bg_a01);
                    const auto a_frame = static_cast<std::uint8_t>(std::clamp(std::floor(115.0f * bg_a01 + 0.5f), 0.0f, 255.0f));
                    draw_list->AddRectFilled(SafePt(cx, cy), SafePt(cx + snapped_cw, cy + snapped_ch), MakeColU8(0, 0, 0, a_bg));
                    draw_list->AddRect(SafePt(cx, cy), SafePt(cx + snapped_cw, cy + snapped_ch), MakeColU8(kColGold.r, kColGold.g, kColGold.b, a_frame), 0.0f, 0, 1.0f);
                }

                // 2) 左侧细金条始终保留，透明度随 tx_base * fade_alpha 控制
                if (CanAppendVerticesSafe(draw_list, 8)) {
                    draw_list->AddRectFilled(
                        SafePt(cx, cy),
                        SafePt(cx + bar_w, cy + snapped_ch),
                        MakeColU8(kColGold.r, kColGold.g, kColGold.b, fg_a));
                }
            }

            // 3) 紧凑居中暖金色里程碑文案 (250, 240, 120 * gain) + 全向高对比黑色描边
            const auto  sh_a      = FloatAlphaToU8(fade_alpha * tx_sh01);
            const float text_left = cx + bar_w;
            const float text_span = std::max(1.0f, snapped_cw - bar_w);
            const float tx1       = text_left + std::max(4.0f * res_scale, (text_span - w1) * 0.5f);
            const float tx2       = text_left + std::max(4.0f * res_scale, (text_span - w2) * 0.5f);
            const float ty0       = cy + std::max(4.0f * res_scale, (snapped_ch - text_block_h) * 0.5f);
            const float hn_shift  = ClampFloat(std::floor(res_scale * factor + 0.5f), 1.0f, 2.0f);

            DrawKillHudText(draw_list, fs1, tx1, ty0, 250, 240, 120, fg_a, txgain, sh_a, hn_shift, s1.Begin(), s1.End(), s1_missing ? 1 : 0);
            DrawKillHudText(draw_list, fs2, tx2, ty0 + fs1 + line_gap, 250, 240, 120, fg_a, txgain, sh_a, hn_shift, s2.Begin(), s2.End(), s2_missing ? 1 : 0);
        }

        offset_y += snapped_ch + 10.0f * res_scale * ui_scale * factor;
    }
}

} // namespace icefeather
