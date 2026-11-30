#pragma once
#ifndef ICEFEATHER_UI_SQUAD_HUD_HPP_
#define ICEFEATHER_UI_SQUAD_HUD_HPP_

// ============================================================================
// 冰羽绫纱整合包 无背景极简透明版 (C++20 原生极速版 - Build b26568081)
// 文件: src/ui/squad_hud.hpp
// 模块: 左下角极简透明小队 HUD 与 QScan 屏幕敌人标签原生 D3D12 渲染器
//
// 极简透明版核心设计准则:
//   1. 彻底移除角色立绘头像、斜纹背景卡、9 段科技切角框与 Lehmer LCG 随机洗牌逻辑，
//      紧致卡片净宽完整保留 537*unit（文字起始偏移 14*unit、右安全界 tx + 490*unit），
//      完整容纳 LV.xxx 等级标识与 0%~200% 平滑字号缩放排版。
//   2. 双层透明度精确分离:
//      - fg_alpha (font_opacity_pct / text_opacity, 0..1, 默认 1.0): 控制文字、血条、
//        原生图标与左侧 3*unit 槽位辨识竖条；作为 HasWork 与卡片可见性核心门控；
//      - bg_alpha (bg_opacity_pct / bg_opacity, 0..1, 默认 0.0): 仅当 >0.001f 时绘制
//        纯黑底板与极细外框（CTRL 展开的队友四战备抽屉底板同步绑定）；0% 时完全无底无框。
//   3. 统一 1024x1024 原生纯白透明图标图集 (native_icons_atlas_1024 + Mip1/Mip2) 与
//      1024x1024 无损 194 款装备图集 (equipment_atlas_1024 + Mip1)，支持离线微网格回退。
//   4. 100% 无损保留 QScan 屏幕敌人标签、LV.xxx、生命条+红尾动画、AMW-20 尖峰/弹药包、
//      SH-20 医疗背包、CTRL 队友四战备、热量武器、LIFT-182 传送包 3 格热裕度条与 C4 计数。
//   5. 严守 D3D12 Present 线程红线: 100% 零堆分配、顶层全视口 ClipRect 非交集隔离且栈严格平衡。
// ============================================================================

#include "config/settings.hpp"
#include "core/shared_types.hpp"

#if __has_include("third_party/imgui/imgui.h")
#include "third_party/imgui/imgui.h"
#elif __has_include("imgui.h")
#include "imgui.h"
#else
#error "未找到 Dear ImGui 1.91 头文件 (imgui.h)"
#endif

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace icefeather::ui {

// QScan 最大追踪目标上限
inline constexpr std::size_t kMaxQScanTrackedTargets = 50u;

// ============================================================================
// 小队 HUD GPU 图集纹理句柄绑定表 (极简 5 句柄平凡可拷贝标准布局 POD)
// ============================================================================
struct SquadHudTextures {
    // 1024x1024 原生纯白透明图标图集 (4 枚补给 + 67 枚静态 Zone A + 40 槽动态 Zone B)
    ImTextureID native_icons_atlas_1024{0};
    ImTextureID native_icons_atlas_mip1{0};
    ImTextureID native_icons_atlas_mip2{0};

    // 1024x1024 原版 194 款武器/配对弹药包/全系背包(含C4)/投掷物无损高清轮廓图集
    ImTextureID equipment_atlas_1024{0};
    ImTextureID equipment_atlas_mip1{0};
};

static_assert(std::is_trivially_copyable_v<SquadHudTextures>, "SquadHudTextures 必须为平凡可拷贝 POD");
static_assert(std::is_standard_layout_v<SquadHudTextures>,    "SquadHudTextures 必须为标准内存布局");

// ============================================================================
// 单槽位平滑掉血红尾与补给/弹药闪烁跟踪状态 (对齐 BAR8OriginalHUD.tail/ammo/resource)
// ============================================================================
struct SquadSlotAnimState {
    bool          initialized{false};        // 是否已建立首帧历史基准
    std::int8_t   primary_tint{0};           // 主武器闪烁色调: 0=正常, 1=增益冰蓝, -1=消耗标红
    std::int8_t   secondary_tint{0};         // 副武器闪烁色调
    std::int8_t   support_tint{0};           // 支援武器闪烁色调
    std::uint64_t last_unit_ref{0};          // 绑定的潜兵角色句柄 (重生/换人时清零历史)
    float         hp_current{0.0f};          // 上次记录的真实生命值
    float         hp_trail_top{0.0f};        // 扣血红尾顶部生命值
    float         hp_damage_age_sec{-1.0f};  // 距离最近一次扣血经过的秒数 (<0 表示无红尾动画)
    std::int32_t  last_stims{-1};            // 上一帧治疗针数量
    std::int32_t  last_grenades{-1};         // 上一帧手雷数量
    float         stim_gain_timer{0.0f};     // 治疗针拾取增益 0.25s 冰蓝高亮剩余秒数
    float         grenade_gain_timer{0.0f};  // 手雷拾取增益 0.25s 冰蓝高亮剩余秒数
    std::int32_t  last_primary_rounds{-1};   // 上一帧主武器发数
    std::int32_t  last_secondary_rounds{-1}; // 上一帧副武器发数
    std::int32_t  last_support_rounds{-1};   // 上一帧支援武器发数
    float         primary_flash_timer{0.0f}; // 主武器弹药变化 0.25s 闪烁剩余秒数
    float         secondary_flash_timer{0.0f};
    float         support_flash_timer{0.0f};
};

static_assert(std::is_trivially_copyable_v<SquadSlotAnimState>, "SquadSlotAnimState 必须为平凡可拷贝 POD");

// ============================================================================
// 原版 QScan 本地屏幕敌人标签锁定记录 (纯定长 POD，零动态内存分配)
// ============================================================================
struct QScanTrackedTarget {
    bool          active{false};
    bool          is_heavy{false};
    bool          on_screen{false};
    std::uint8_t  reserved_pad{0};
    std::uint64_t unit_ref{0};
    std::uint64_t type_hash{0};
    float         world_pos[3]{};
    float         screen_x{0.0f};
    float         screen_y{0.0f};
    float         distance_m{0.0f};
    float         hp{0.0f};
    float         hp_max{0.0f};
    char          name_zh[48]{};
};

static_assert(std::is_trivially_copyable_v<QScanTrackedTarget>, "QScanTrackedTarget 必须为 POD");

// ============================================================================
// 左下角无背景极简透明小队 HUD 与 QScan 渲染器主类
// ============================================================================
class SquadHudRenderer {
public:
    SquadHudRenderer() noexcept = default;
    ~SquadHudRenderer() noexcept = default;

    SquadHudRenderer(const SquadHudRenderer&) noexcept = default;
    SquadHudRenderer& operator=(const SquadHudRenderer&) noexcept = default;

    // 重置所有槽位动画与真实绘制反馈状态
    void Reset() noexcept;

    void SetTextures(const SquadHudTextures& textures) noexcept {
        textures_ = textures;
    }

    [[nodiscard]] const SquadHudTextures& GetTextures() const noexcept {
        return textures_;
    }

    [[nodiscard]] SquadHudTextures& MutableTextures() noexcept {
        return textures_;
    }

    [[nodiscard]] std::uint64_t GetLastFrameSeq() const noexcept {
        return last_frame_seq_;
    }

    // 返回最近一次 Render() 调用的真实核心卡片与 QScan 绘制提交反馈（供 VanillaHudHider 守卫）
    [[nodiscard]] SquadHudDrawFeedback GetLastDrawFeedback() const noexcept {
        return last_draw_feedback_;
    }

    // [0.000ms 空闲跳过探针]
    [[nodiscard]] bool HasWork(
        const WorldHudFrameSnapshot& snapshot,
        const Settings& settings) const noexcept;

    [[nodiscard]] bool HasWork(
        const WorldHudFrameSnapshot& snapshot,
        const SquadHudSettings& squad_cfg,
        bool hide_in_bridge = true,
        bool master_enabled = true) const noexcept;

    // [D3D12 Present 线程每帧主入口 - 完整全局配置版 (含 SquadHud + QScan)]
    void Render(
        ImDrawList* draw_list,
        float viewport_width,
        float viewport_height,
        float dt_sec,
        const WorldHudFrameSnapshot& snapshot,
        const Settings& settings,
        const SquadHudTextures* override_textures = nullptr) noexcept;

    // [D3D12 Present 线程每帧重载入口 - 独立小队配置版]
    void Render(
        ImDrawList* draw_list,
        float viewport_width,
        float viewport_height,
        float dt_sec,
        const WorldHudFrameSnapshot& snapshot,
        const SquadHudSettings& squad_cfg,
        bool hide_in_bridge = true,
        std::int32_t hud_language = 0,
        const SquadHudTextures* override_textures = nullptr) noexcept;

private:
    void RenderImpl(
        ImDrawList* draw_list,
        float viewport_width,
        float viewport_height,
        float dt_sec,
        const WorldHudFrameSnapshot& snapshot,
        const SquadHudSettings& squad_cfg,
        const QScanSettings* qscan_cfg,
        bool hide_in_bridge,
        std::int32_t hud_language,
        const SquadHudTextures* override_textures) noexcept;

    float                anim_time_sec_{0.0f};            // 累积动画时钟
    std::uint64_t        last_frame_seq_{0};              // 最近渲染快照帧号
    SquadHudDrawFeedback last_draw_feedback_{};           // 最近一帧核心卡片/QScan 真实绘制提交反馈
    SquadHudTextures     textures_{};                     // 已绑定的 GPU 图集句柄 (5 句柄)
    SquadSlotAnimState   slot_anims_[kMaxSquadMembers]{}; // P1~P4 动画历史
};

} // namespace icefeather::ui

namespace icefeather {
using ui::kMaxQScanTrackedTargets;
using ui::QScanTrackedTarget;
using ui::SquadHudRenderer;
using ui::SquadHudTextures;
using ui::SquadSlotAnimState;
} // namespace icefeather

#endif // ICEFEATHER_UI_SQUAD_HUD_HPP_
