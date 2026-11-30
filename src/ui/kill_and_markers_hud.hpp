#pragma once
#ifndef ICEFEATHER_UI_KILL_AND_MARKERS_HUD_HPP_
#define ICEFEATHER_UI_KILL_AND_MARKERS_HUD_HPP_

// ============================================================================
// 冰羽绫纱整合包 无背景极简透明版 (C++20 原生极速 Build b26568081)
// 文件: src/ui/kill_and_markers_hud.hpp
// 职责:
//   无背景极简透明版击杀统计面板、重甲 10 杀播报、MVP 横幅与空弹雷达渲染器：
//     1. 纯黑 <-> 全透明线性渐隐击杀统计面板（`bg_opacity` 0%..100%，默认 0% 完全无黑底无外框）：
//        顶部 10s 锁定双 MVP 栏（金色击杀 MVP / 黄色重甲 MVP / 合并全场最佳 MVP）+ 四列标题 +
//        每位在队潜兵独立竖排条目（P1~P4 标准编号色 2px 标识条与昵称 + 正下方总击杀/重甲/友伤/阵亡）+
//        分隔线下方多列具体敌人种类击杀明细矩阵（内置完整 `CN_BY_NAME` / `EN_BY_NAME` 双语词典）+
//        `text_opacity` (50%~150% 提亮与全向深色描边字影) + `hide_key` (`F12/F6..F11`) 热键显隐；
//     2. 极简透明重甲 10 杀里程碑播报与结算 10 秒 MVP 横幅（无立绘、无华丽外框；背景随
//        `op01 * env_alpha` 从 0% 全透明悬浮渐变到 100% 纯黑不透明底，0% 时仅保留紧凑居中带暗影文字
//        与受 `tx_base` 控制透明度的左侧细金条）；
//     3. 原生 Tab 小地图空弹红标与 3D 掉落/空弹支援装备标记（统一采用 1024x1024 `native_icons_atlas_1024`
//        Zone A 静态全量原生图标 / Zone B 40 槽动态热载图标 + `equipment_atlas_1024` / 离线微网格兜底）
//        与飞鹰/补给战术吐司提示。
//
// 严格性能与安全契约：
//   - D3D12 Present 渲染线程每帧零堆内存分配（物理禁用 std::string / std::vector / new / malloc）。
//   - 所有 PushClipRect / PopClipRect 与 PushTextureID / PopTextureID 采用 RAII 严格配对，零栈泄漏。
//   - 全量输入浮点与投影坐标经 isfinite 与视口钳制过滤，零除零异常、零 NaN / Inf 顶点。
// ============================================================================

#if __has_include("core/shared_types.hpp")
#include "core/shared_types.hpp"
#elif __has_include("../core/shared_types.hpp")
#include "../core/shared_types.hpp"
#else
#error "无法找到 core/shared_types.hpp"
#endif

#if __has_include("config/settings.hpp")
#include "config/settings.hpp"
#elif __has_include("../config/settings.hpp")
#include "../config/settings.hpp"
#else
#error "无法找到 config/settings.hpp"
#endif

#if __has_include("third_party/imgui/imgui.h")
#include "third_party/imgui/imgui.h"
#elif __has_include(<imgui.h>)
#include <imgui.h>
#else
#error "无法找到 Dear ImGui 头文件 imgui.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace icefeather {

// ============================================================================
// 04 原生 Tab 小地图投影与 3D 装备视觉分类纯函数契约（供 UI 与单测共用）
// ============================================================================
struct NativeMinimapProjection {
    bool  valid{false};         // 视图与世界坐标均有限且投影有效
    bool  inside_circle{false}; // 四角逆 unwarp 均位于 radius^2 圆形小地图内
    float screen_x{0.0f};       // Dear ImGui 左上角原点 X 像素坐标
    float screen_y{0.0f};       // Dear ImGui 左上角原点 Y 像素坐标 (已转换 view_h - py)
    float stingray_x{0.0f};     // 原始 Stingray 左下角原点 X 像素坐标 (经 warp)
    float stingray_y{0.0f};     // 原始 Stingray 左下角原点 Y 像素坐标 (经 warp)
    float icon_size{24.0f};     // 适配视口尺度的小地图图标边长
};

static_assert(std::is_trivially_copyable_v<NativeMinimapProjection>,
              "NativeMinimapProjection 必须为平凡可拷贝 POD 结构");
static_assert(std::is_standard_layout_v<NativeMinimapProjection>,
              "NativeMinimapProjection 必须为标准内存布局结构");

enum class GearMarkerVisualKind : std::uint8_t {
    Hidden            = 0, // 不绘制
    OwnEmpty          = 1, // 本人空弹/空包：醒目亮红
    TeammateEmpty     = 2, // 队友空弹/空包：柔红/珊瑚红
    OwnLoadedWeapon   = 3, // 本人有弹/可用支援武器：清透青绿高亮 + 余量
    OwnLoadedBackpack = 4, // 本人可用/有余量背包：亮金色高亮 + 余量
};

struct GearMarkerVisualSpec {
    GearMarkerVisualKind kind{GearMarkerVisualKind::Hidden};
    bool                 visible{false};
    ImU32                icon_col{0};   // 基准不透明前景色（渲染时乘以 opacity * dist_fade）
    ImU32                bg_col{0};     // 标签底色
    ImU32                border_col{0}; // 标签边框色
    ImU32                text_col{0};   // 标签文字色
    const char*          badge_zh{""};
    const char*          badge_en{""};
};

// 1:1 复刻 src_04_empty.lua:484-489 的 HUD 弧面畸变 / 逆畸变公式
inline void WarpNativeMinimapPoint(
    float x,
    float y,
    float view_w,
    float view_h,
    float curve,
    bool inverse,
    float& out_x,
    float& out_y) noexcept {
    if (!std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(view_w) || !std::isfinite(view_h) ||
        view_w <= 1.0f || view_h <= 1.0f) {
        out_x = x;
        out_y = y;
        return;
    }
    const float norm = (2.0f * x / view_w) - 1.0f;
    const float c    = std::isfinite(curve) ? curve : 0.0f;
    float factor     = 1.0f - 0.15f * c * (1.0f - norm * norm);
    if (!std::isfinite(factor) || std::fabs(factor) < 0.05f) {
        factor = (factor < 0.0f) ? -0.05f : 0.05f;
    }
    const float middle = view_h * 0.5f;
    out_x = x;
    out_y = middle + (inverse ? ((y - middle) / factor) : ((y - middle) * factor));
}

// 1:1 对齐 Build b26568081 的 Tab 小地图投影与圆窗裁剪：
//   - 当 view.has_affine_origin 为真且 (tx, ty) 有限时，使用控件仿射平移原点 (tx, ty) 投影，否则回退圆形遮罩中心 (cx, cy)；
//   - 四角逆 unwarp 圆形裁剪始终严格围绕 (cx, cy, radius) 执行，支持任意 radius > 0.0f；
//   - view 保持原始 Stingray 左下角原点像素语义，输出同时给出 ImGui 左上角 screen_x/screen_y。
[[nodiscard]] inline NativeMinimapProjection ProjectToNativeMinimap(
    const NativeMinimapViewState& view,
    float world_x,
    float world_y,
    float fallback_viewport_w = 1920.0f,
    float fallback_viewport_h = 1080.0f,
    float icon_scale_mul = 1.0f) noexcept {
    NativeMinimapProjection out{};
    if (!std::isfinite(world_x) || !std::isfinite(world_y) ||
        !std::isfinite(view.ox) || !std::isfinite(view.oy) ||
        !std::isfinite(view.panx) || !std::isfinite(view.pany) ||
        !std::isfinite(view.scale) || !std::isfinite(view.cx) ||
        !std::isfinite(view.cy) || !std::isfinite(view.radius) ||
        !std::isfinite(view.xx) || !std::isfinite(view.xy) ||
        !std::isfinite(view.yx) || !std::isfinite(view.yy) ||
        !(view.radius > 0.0f)) {
        return out;
    }

    const float eff_w = (std::isfinite(view.view_w) && view.view_w >= 64.0f)
                            ? view.view_w
                            : ((std::isfinite(fallback_viewport_w) && fallback_viewport_w >= 64.0f) ? fallback_viewport_w : 0.0f);
    const float eff_h = (std::isfinite(view.view_h) && view.view_h >= 64.0f)
                            ? view.view_h
                            : ((std::isfinite(fallback_viewport_h) && fallback_viewport_h >= 64.0f) ? fallback_viewport_h : 0.0f);
    if (eff_w <= 1.0f || eff_h <= 1.0f) {
        return out;
    }

    const float dst_w = (std::isfinite(fallback_viewport_w) && fallback_viewport_w >= 64.0f) ? fallback_viewport_w : eff_w;
    const float dst_h = (std::isfinite(fallback_viewport_h) && fallback_viewport_h >= 64.0f) ? fallback_viewport_h : eff_h;

    const float ui_scale = std::min(eff_w / 1920.0f, eff_h / 1080.0f);
    const float safe_mul = (std::isfinite(icon_scale_mul) && icon_scale_mul > 0.1f)
                               ? std::clamp(icon_scale_mul, 0.5f, 2.5f)
                               : 1.0f;
    const float size = std::max(8.0f, 24.0f * ui_scale * safe_mul);
    const float half = size * 0.5f;

    const bool  use_affine_origin =
        view.has_affine_origin && std::isfinite(view.tx) && std::isfinite(view.ty);
    const float origin_x = use_affine_origin ? view.tx : view.cx;
    const float origin_y = use_affine_origin ? view.ty : view.cy;

    const float qx     = ((world_x - view.ox) + view.panx) * view.scale;
    const float qy     = ((world_y - view.oy) + view.pany) * view.scale;
    const float raw_px = origin_x + qx * view.xx + qy * view.xy;
    const float raw_py = origin_y + qx * view.yx + qy * view.yy;
    if (!std::isfinite(raw_px) || !std::isfinite(raw_py)) {
        return out;
    }

    float px = 0.0f;
    float py = 0.0f;
    WarpNativeMinimapPoint(raw_px, raw_py, eff_w, eff_h, view.curve, false, px, py);
    if (!std::isfinite(px) || !std::isfinite(py)) {
        return out;
    }

    const float r2 = view.radius * view.radius;
    bool inside    = true;
    for (int ax = -1; ax <= 1; ax += 2) {
        for (int ay = -1; ay <= 1; ay += 2) {
            float ux = 0.0f;
            float uy = 0.0f;
            WarpNativeMinimapPoint(
                px + static_cast<float>(ax) * (half + 2.0f),
                py + static_cast<float>(ay) * (half + 2.0f),
                eff_w, eff_h, view.curve, true, ux, uy);
            const float dcx = ux - view.cx;
            const float dcy = uy - view.cy;
            if (!std::isfinite(dcx) || !std::isfinite(dcy) || (dcx * dcx + dcy * dcy) > r2) {
                inside = false;
            }
        }
    }

    const float scale_x = dst_w / eff_w;
    const float scale_y = dst_h / eff_h;
    out.valid           = true;
    out.inside_circle   = inside;
    out.stingray_x      = px;
    out.stingray_y      = py;
    out.screen_x        = px * scale_x;
    out.screen_y        = (eff_h - py) * scale_y;
    out.icon_size       = std::max(8.0f, size * std::min(scale_x, scale_y));
    return out;
}

// 判定某装备是否应在原生 Tab 真实小地图上绘制红色空弹图标：
// 严格仅限空弹/空包 (is_empty == true)、尊重本人/队友空弹开关、且严格受距离 <= minimap_max_distance_m (默认 50m) 限制；
// 优先使用 Reader 直接产出的 X/Y 水平平面距离 item.minimap_dist_2d_m (>= 0.0f)，不受相机高差与 3D 斜距影响；
// 未填写 (< 0.0f，如旧单测) 时回退至 item.distance_m（若同坐标系参考点 opt_ref_world_pos 与 3D 距吻合则取平面分量）。
[[nodiscard]] inline bool ShouldDrawMinimapItem(
    const EmptySupportWeaponItem& item,
    const EmptyWeaponSettings& cfg,
    const float* opt_ref_world_pos = nullptr) noexcept {
    if (!cfg.minimap_enabled || !item.is_empty) {
        return false;
    }
    if (item.is_teammate) {
        if (!cfg.show_teammate_empty) return false;
    } else {
        if (!cfg.enabled) return false;
    }
    const float max_dist = std::isfinite(cfg.minimap_max_distance_m)
                               ? std::clamp(cfg.minimap_max_distance_m, 10.0f, 150.0f)
                               : 50.0f;
    float check_dist = -1.0f;
    if (std::isfinite(item.minimap_dist_2d_m) && item.minimap_dist_2d_m >= 0.0f) {
        check_dist = item.minimap_dist_2d_m;
    } else if (std::isfinite(item.distance_m) && item.distance_m >= 0.0f) {
        check_dist = item.distance_m;
        if (opt_ref_world_pos != nullptr &&
            std::isfinite(opt_ref_world_pos[0]) && std::isfinite(opt_ref_world_pos[1]) && std::isfinite(opt_ref_world_pos[2]) &&
            std::isfinite(item.world_pos[0]) && std::isfinite(item.world_pos[1]) && std::isfinite(item.world_pos[2])) {
            const float dx = item.world_pos[0] - opt_ref_world_pos[0];
            const float dy = item.world_pos[1] - opt_ref_world_pos[1];
            const float dz = item.world_pos[2] - opt_ref_world_pos[2];
            const float d2 = std::sqrt(dx * dx + dy * dy);
            const float d3 = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (std::isfinite(d2) && std::isfinite(d3) && std::fabs(d3 - item.distance_m) <= 5.0f) {
                check_dist = d2;
            }
        }
    } else {
        return false;
    }
    return check_dist <= max_dist;
}

// 判定 3D 世界/屏幕辅助标记的显隐、视觉类别与区分配色（本人红空弹 vs 本人青绿武器/金色背包 vs 队友空弹，绝不显示队友有弹装备）
[[nodiscard]] inline GearMarkerVisualSpec ClassifyGearMarkerVisual(
    const EmptySupportWeaponItem& item,
    const EmptyWeaponSettings& cfg) noexcept {
    GearMarkerVisualSpec spec{};
    if (item.is_teammate) {
        if (item.is_empty && cfg.show_teammate_empty) {
            spec.kind       = GearMarkerVisualKind::TeammateEmpty;
            spec.visible    = true;
            spec.icon_col   = IM_COL32(255, 92, 84, 255);
            spec.bg_col     = IM_COL32(24, 10, 14, 255);
            spec.border_col = IM_COL32(238, 92, 86, 255);
            spec.text_col   = IM_COL32(255, 226, 218, 255);
            spec.badge_zh   = item.is_backpack ? "[队友空包] " : "[队友空弹] ";
            spec.badge_en   = "[ALLY EMPTY] ";
        }
        return spec;
    }

    if (item.is_empty) {
        if (cfg.enabled) {
            spec.kind       = GearMarkerVisualKind::OwnEmpty;
            spec.visible    = true;
            spec.icon_col   = IM_COL32(255, 46, 46, 255);
            spec.bg_col     = IM_COL32(22, 8, 12, 255);
            spec.border_col = IM_COL32(238, 64, 68, 255);
            spec.text_col   = IM_COL32(255, 224, 224, 255);
            spec.badge_zh   = item.is_backpack ? "[空包] " : "[空弹] ";
            spec.badge_en   = "[EMPTY] ";
        }
        return spec;
    }

    if (cfg.show_all_own_gear) {
        if (item.is_backpack) {
            spec.kind       = GearMarkerVisualKind::OwnLoadedBackpack;
            spec.visible    = true;
            spec.icon_col   = IM_COL32(255, 212, 76, 255);
            spec.bg_col     = IM_COL32(24, 18, 8, 255);
            spec.border_col = IM_COL32(248, 198, 68, 255);
            spec.text_col   = IM_COL32(255, 244, 206, 255);
            spec.badge_zh   = "[背包] ";
            spec.badge_en   = "[PACK] ";
        } else {
            spec.kind       = GearMarkerVisualKind::OwnLoadedWeapon;
            spec.visible    = true;
            spec.icon_col   = IM_COL32(72, 244, 198, 255);
            spec.bg_col     = IM_COL32(8, 22, 26, 255);
            spec.border_col = IM_COL32(68, 228, 188, 255);
            spec.text_col   = IM_COL32(218, 255, 244, 255);
            spec.badge_zh   = "[武器] ";
            spec.badge_en   = "[GEAR] ";
        }
    }
    return spec;
}

// ============================================================================
// 击杀面板与战术标记 GPU 纹理绑定表（无背景极简透明版，由 d3d12_tex_manager 运行时注入）
// 仅保留 5 枚装备与原生图标 SRV 句柄（彻底移除所有立绘/背景图集）；无 SRV 时自动回退微网格/矢量轮廓。
// ============================================================================
struct KillAndMarkersHudTextures {
    // 1024x1024 装备无损图标图集句柄（供地面空弹/掉落支援装备绘制原版轮廓图标，含 Mip1 防缩小失真）
    ImTextureID equipment_atlas_1024{0};
    ImTextureID equipment_atlas_mip1{0};

    // 借用自 native_icons1024 主图集的原生图标 POD 句柄（由 d3d12_tex_manager 复填，0 新增 SRV 槽）
    ImTextureID native_icons_atlas_1024{0};
    ImTextureID native_icons_atlas_mip1{0};
    ImTextureID native_icons_atlas_mip2{0};

    [[nodiscard]] constexpr bool HasAnyTexture() const noexcept {
        return equipment_atlas_1024 != ImTextureID{0} ||
               equipment_atlas_mip1 != ImTextureID{0} ||
               native_icons_atlas_1024 != ImTextureID{0} ||
               native_icons_atlas_mip1 != ImTextureID{0} ||
               native_icons_atlas_mip2 != ImTextureID{0};
    }
};

static_assert(std::is_trivially_copyable_v<KillAndMarkersHudTextures>,
              "KillAndMarkersHudTextures 必须为平凡可拷贝 POD 结构");
static_assert(std::is_standard_layout_v<KillAndMarkersHudTextures>,
              "KillAndMarkersHudTextures 必须为标准内存布局结构");

// ============================================================================
// 无背景极简透明版击杀统计、重甲 10 杀播报、MVP 横幅与空弹雷达渲染器
// ============================================================================
class KillAndMarkersHudRenderer {
public:
    static constexpr std::size_t kMaxToastSlots   = 4;
    static constexpr std::size_t kMaxHeavyNotices = 3;

    KillAndMarkersHudRenderer() noexcept = default;
    ~KillAndMarkersHudRenderer() noexcept = default;

    KillAndMarkersHudRenderer(const KillAndMarkersHudRenderer&) noexcept = default;
    KillAndMarkersHudRenderer& operator=(const KillAndMarkersHudRenderer&) noexcept = default;

    // 注入或清空可选 D3D12 贴图句柄（零开销按值赋值）
    void SetTextures(const KillAndMarkersHudTextures& textures) noexcept {
        textures_ = textures;
    }

    [[nodiscard]] const KillAndMarkersHudTextures& GetTextures() const noexcept {
        return textures_;
    }

    [[nodiscard]] KillAndMarkersHudTextures& MutableTextures() noexcept {
        return textures_;
    }

    // 重置内部动画相位、事件边沿基线与重甲里程碑队列
    void Reset() noexcept;

    // [0.000ms 空闲跳过探针] 判断当前帧本渲染器是否有实际 HUD 绘制工作
    [[nodiscard]] bool HasWork(
        const WorldHudFrameSnapshot& snapshot,
        const Settings& settings) const noexcept;

    // ------------------------------------------------------------------------
    // 核心每帧渲染主入口（D3D12 Present 线程调用，全程零堆分配、noexcept）
    // ------------------------------------------------------------------------
    void Render(
        ImDrawList* draw_list,
        float viewport_w,
        float viewport_h,
        float dt_sec,
        const WorldHudFrameSnapshot& snapshot,
        const Settings& settings,
        const KillAndMarkersHudTextures* override_textures = nullptr) noexcept;

    void Render(
        ImDrawList* draw_list,
        float viewport_w,
        float viewport_h,
        const WorldHudFrameSnapshot& snapshot,
        const Settings& settings,
        float dt_sec = 1.0f / 60.0f) noexcept {
        Render(draw_list, viewport_w, viewport_h, dt_sec, snapshot, settings);
    }

    void Render(
        ImDrawList* draw_list,
        float viewport_w,
        float viewport_h,
        float dt_sec,
        const WorldHudFrameSnapshot& snapshot) noexcept {
        const Settings default_settings{};
        Render(draw_list, viewport_w, viewport_h, dt_sec, snapshot, default_settings);
    }

    void Draw(
        ImDrawList* draw_list,
        float viewport_w,
        float viewport_h,
        float dt_sec,
        const WorldHudFrameSnapshot& snapshot,
        const Settings& settings) noexcept {
        Render(draw_list, viewport_w, viewport_h, dt_sec, snapshot, settings);
    }

    void Draw(
        ImDrawList* draw_list,
        float viewport_w,
        float viewport_h,
        const WorldHudFrameSnapshot& snapshot,
        const Settings& settings,
        float dt_sec = 1.0f / 60.0f) noexcept {
        Render(draw_list, viewport_w, viewport_h, dt_sec, snapshot, settings);
    }

    void Draw(
        ImDrawList* draw_list,
        float viewport_w,
        float viewport_h,
        float dt_sec,
        const WorldHudFrameSnapshot& snapshot) noexcept {
        Render(draw_list, viewport_w, viewport_h, dt_sec, snapshot);
    }

    // ------------------------------------------------------------------------
    // 模块化子渲染接口（供精细化无头单测与独立基准测试调用）
    // ------------------------------------------------------------------------
    // 1A. 无背景极简透明版竖排击杀统计面板 + 全敌种击杀明细矩阵
    void RenderKillPanel(
        ImDrawList* draw_list,
        float viewport_w,
        float viewport_h,
        const WorldHudFrameSnapshot& snapshot,
        const Settings& settings,
        const KillAndMarkersHudTextures* override_textures = nullptr) noexcept;

    // 1B. 任务结算 10 秒极简透明本局 MVP 横幅
    bool RenderMvpBanner(
        ImDrawList* draw_list,
        float viewport_w,
        float viewport_h,
        const WorldHudFrameSnapshot& snapshot,
        const Settings& settings) noexcept;

    // 2. 兼容保留接口（注：原版 01 声音模块为纯声音报警，默认不画非原版屏幕橙框；
    //    仅当显式开启 show_offscreen_arrows / show_urgent_banner 时按需绘制）
    void RenderProximityOverlay(
        ImDrawList* draw_list,
        float viewport_w,
        float viewport_h,
        const WorldHudFrameSnapshot& snapshot,
        const Settings& settings,
        bool mvp_banner_visible = false) noexcept;

    // 3A. 地面空弹与本人全装备 3D 辅助标记叠加层
    void RenderEmptyWeaponsOverlay(
        ImDrawList* draw_list,
        float viewport_w,
        float viewport_h,
        const WorldHudFrameSnapshot& snapshot,
        const Settings& settings) noexcept;

    // 3A-Map. 1:1 复刻 04_empty.lua 原生 Tab 小地图红标叠加层（默认 <= 50m 空弹/空包）
    void RenderNativeMinimapOverlay(
        ImDrawList* draw_list,
        float viewport_w,
        float viewport_h,
        const WorldHudFrameSnapshot& snapshot,
        const Settings& settings,
        const KillAndMarkersHudTextures* override_textures = nullptr) noexcept;

    // 3B. 极简透明重甲 10 杀里程碑播报 + 飞鹰重装/自动补给战术吐司提示
    void UpdateAndRenderActionToasts(
        ImDrawList* draw_list,
        float viewport_w,
        float viewport_h,
        float dt_sec,
        const WorldHudFrameSnapshot& snapshot,
        const Settings& settings) noexcept;

    // 双语敌种名称静态查询接口（内置完整原版 CN_BY_NAME / EN_BY_NAME / HASH 词典）
    [[nodiscard]] static const char* TranslateEnemyName(
        std::uint64_t type_hash,
        const char* raw_zh,
        const char* raw_en,
        bool lang_en,
        char (&out_fallback_buf)[64]) noexcept;

private:
    enum class ToastKind : std::uint8_t {
        None           = 0,
        EagleRearmExec = 1,
        EagleSuggested = 2,
        AutoSupplyExec = 3,
        TestAlert      = 4,
        TestStatus     = 5,
    };

    struct ToastSlot {
        bool      active{false};
        bool      pending_reveal{false};
        ToastKind kind{ToastKind::None};
        float     remaining_sec{0.0f};
        float     duration_sec{3.0f};
        float     wall_age_sec{0.0f};
        ImU32     accent_col{0};
        char      title_utf8[48]{};
        char      detail_utf8[96]{};
    };

    // 极简透明重甲 10 杀里程碑播报槽位（最多同时激活 3 条，独立于主面板显隐）
    struct HeavyNoticeCard {
        bool          active{false};
        bool          pending_reveal{false};
        bool          is_test{false};
        float         elapsed_sec{0.0f};
        float         wall_age_sec{0.0f};
        float         hold_sec{5.0f};
        float         fade_sec{2.0f};
        std::int32_t  count{0};
        std::uint64_t type_hash{0};
        char          name_zh[48]{};
        char          name_en[48]{};
    };

    // 每 10 秒评选并锁定的实时/结算双 MVP 槽位缓存
    struct CachedMvpState {
        bool         initialized{false};
        float        refresh_timer_sec{0.0f};
        std::int32_t best_kill_slot{-1};
        std::int32_t best_heavy_slot{-1};
    };

    void PushToast(
        ToastKind kind,
        const char* title_utf8,
        const char* detail_utf8,
        ImU32 accent_col,
        float duration_sec = 3.0f) noexcept;

    void PushHeavyMilestoneNotice(
        std::int32_t count,
        std::uint64_t type_hash,
        const char* name_zh,
        const char* name_en,
        float hold_sec,
        float fade_sec,
        bool is_test = false) noexcept;

    void RenderEmptyWeaponsOverlayImpl(
        ImDrawList* draw_list,
        float viewport_w,
        float viewport_h,
        const WorldHudFrameSnapshot& snapshot,
        const Settings& settings,
        const KillAndMarkersHudTextures& active_tex) noexcept;

    void RenderNativeMinimapOverlayImpl(
        ImDrawList* draw_list,
        float viewport_w,
        float viewport_h,
        const WorldHudFrameSnapshot& snapshot,
        const Settings& settings,
        const KillAndMarkersHudTextures& active_tex) noexcept;

    KillAndMarkersHudTextures textures_{};
    float                     anim_time_sec_{0.0f};

    // 战术动作与重甲里程碑事件上升沿追踪状态
    bool          baseline_initialized_{false};
    bool          last_eagle_suggested_{false};
    float         eagle_suggest_cooldown_sec_{0.0f};
    std::uint32_t last_eagle_triggered_count_{0};
    std::uint32_t last_supply_triggered_count_{0};
    std::int32_t  last_local_heavy_kills_{0};
    std::int32_t  last_slot_heavy_kills_[kMaxSquadMembers]{};
    GamePhase     last_phase_{GamePhase::Unknown};

    // 模块功能自检与重甲播报测试序列号上升沿追踪
    std::uint32_t last_heavy_notice_test_seq_{0u};
    std::uint32_t last_test_toast_seq_{0u};
    std::uint32_t heavy_notice_test_cycle_{0u};

    ToastSlot       toasts_[kMaxToastSlots]{};
    HeavyNoticeCard heavy_notices_[kMaxHeavyNotices]{};
    CachedMvpState  mvp_cache_{};
};

namespace ui {
using icefeather::ClassifyGearMarkerVisual;
using icefeather::GearMarkerVisualKind;
using icefeather::GearMarkerVisualSpec;
using icefeather::KillAndMarkersHudRenderer;
using icefeather::KillAndMarkersHudTextures;
using icefeather::NativeMinimapProjection;
using icefeather::ProjectToNativeMinimap;
using icefeather::ShouldDrawMinimapItem;
using icefeather::WarpNativeMinimapPoint;
} // namespace ui

} // namespace icefeather

#endif // ICEFEATHER_UI_KILL_AND_MARKERS_HUD_HPP_
