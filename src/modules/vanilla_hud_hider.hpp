#pragma once
#ifndef ICEFEATHER_MODULES_VANILLA_HUD_HIDER_HPP_
#define ICEFEATHER_MODULES_VANILLA_HUD_HIDER_HPP_

// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: src/modules/vanilla_hud_hider.hpp
// 职责:
//   Build b26568081 原版左下角 HUD 双引擎隐藏与全量事务性恢复器：
//     - 机制 A — MainContext (*0x02CE1508) 原生 4 态显示设置联动：
//       * +0xAC590（生命栏）、+0xAC594（武器/弹药/手雷/治疗针）、+0xAC5A8（体力条）；
//       * 严格遵循 4 态枚举 (0=始终显示, 1=动态, 2=仅地图显示[实战仍绘制], 3=完全隐藏)，
//         备份原始 uint32 后写入 3（绝不写 2）；在全隐模式隐藏三项，部分模式仅隐藏生命与体力；
//       * 关闭隐藏、打开 ESC/宿主叠加菜单、返回舰桥 (ShipBridge)、加载中 (Loading)、
//         热重载保存或卸载插件时 100% 精准恢复备份值，绝不污染玩家原生设置。
//     - 机制 B — MissionHud (*(0x02E28788) + 0x24E340) 7 大核心节点树隐藏：
//       * Slot 0 self_panel (+0x24E3A0)，Slots 1..4 队友组 (+0x26D898/+0x26DE28/+0x2784C8/+0x282B68)，
//         Slots 5..6 本人兄弟节点 (+0x253AB8 体力 / +0x256548 受伤提示)；
//       * 兼容引擎真实 flags (如 0xE0010000)、不以 kind==1 或 +0xB30 误杀、兼容所有可写提交页；
//       * 子树遍历上限 <=256，单分支异常直接跳过绝不整树回滚；
//       * 轮询同时监测 local_opacity (+0x44 != 0.0f) 与 effective_opacity (+0x54 > 0.001f)，
//         受击/切枪/战备刷新回弹时下一跳立刻重压隐藏，兼容地面实战与超级驱逐舰靶场态势。
// ============================================================================

#include "config/settings.hpp"
#include "core/shared_types.hpp"

#include <cstddef>
#include <cstdint>

namespace icefeather {

class VanillaHudHider {
public:
    static constexpr std::size_t   kMaxSavedWidgets              = 48u;
    static constexpr std::size_t   kMainCtxSlotCount             = 3u;
    static constexpr std::uint64_t kMaxDrawFeedbackFreshWindowMs = 600u;

    struct WidgetIdentity {
        std::uintptr_t context{0u};
        std::uintptr_t parent{0u};
        std::uint32_t  kind{0u};

        [[nodiscard]] constexpr bool Valid() const noexcept {
            return context >= 0x10000u;
        }
        [[nodiscard]] constexpr bool operator==(const WidgetIdentity& rhs) const noexcept {
            return context == rhs.context && parent == rhs.parent && kind == rhs.kind;
        }
    };

    VanillaHudHider() noexcept = default;
    ~VanillaHudHider() noexcept { RestoreAllBlocking(); }

    VanillaHudHider(const VanillaHudHider&) = delete;
    VanillaHudHider& operator=(const VanillaHudHider&) = delete;

    // 逻辑线程每帧轻量驱动（带 Present 渲染线程 SquadHudDrawFeedback 闭环门控：
    // 仅当 world_ptr 匹配非零且反馈处于 <= 600ms 新鲜窗内时，按 local_card_drawn / teammate_cards_drawn
    // 精确隐藏原版 SelfPanel / MainContext 与队友节点；一旦停绘或反馈超时立即恢复原版 HUD）
    void Tick(
        const WorldHudFrameSnapshot& snap,
        const Settings& cfg,
        float dt_sec,
        const SquadHudDrawFeedback& draw_feedback) noexcept;

    // 兼容既有单测的 3 参数驱动重载（内部构造与当前快照匹配的兼容反馈转发至 4 参数闭环逻辑）
    void Tick(const WorldHudFrameSnapshot& snap, const Settings& cfg, float dt_sec) noexcept;

    // 立即事务性无损恢复 MainContext 4 态备份值与所有已隐藏的 MissionHud 节点（切换世界 / 菜单 / 关闭 / 热重载 / 卸载）
    // 注：全程 100% 非阻塞，若目标页瞬时不可读或写回失败，保留备份条目并在后续调用中持续重试，直至恢复成功或确认实例已销毁换址
    void RestoreAll() noexcept;

    // 运行期非阻塞显式复位（零 Sleep / 零 SwitchToThread：执行单次 RestoreAll + 已解映射/已销毁目标清理，
    // 仍存活但瞬时只读的未完成恢复项继续保留备份供后续逻辑帧无阻塞重试，严禁卡顿逻辑帧！）
    void Reset() noexcept;

    // 仅限插件卸载 / 析构退出路径使用的尽力阻塞恢复（允许有限轮线程让步重试，严禁在逻辑帧 Tick 热路径调用）
    void RestoreAllBlocking() noexcept;
    void Shutdown() noexcept { RestoreAllBlocking(); }

    // 诊断与测试只读契约：返回当前是否存在待补救恢复项与累计卸载恢复告警次数
    [[nodiscard]] bool HasPendingRestore() const noexcept { return has_pending_restore_; }
    [[nodiscard]] std::uint32_t GetRestoreWarningCount() const noexcept { return restore_warning_count_; }

    // 诊断与测试只读契约：返回当前已接管隐藏的 MissionHud 节点总数
    [[nodiscard]] std::size_t GetHiddenWidgetCount() const noexcept;

    // 诊断与测试只读契约：返回当前是否已激活 MainContext (*0x02CE1508) 4 态显示设置覆写
    [[nodiscard]] bool IsMainContextOverrideActive() const noexcept;

private:
    enum class GlobalPtrProbe : std::uint8_t {
        UnverifiedBuild = 0,
        ReadFailed      = 1,
        DestroyedOrNull = 2,
        Live            = 3,
    };

    enum class HudManagerProbe : std::uint8_t {
        UnverifiedBuild = 0,
        ReadFailed      = 1,
        Destroyed       = 2,
        Active          = 3,
    };

    struct SavedWidgetEntry {
        bool           used{false};
        bool           has_saved_opacity{false};
        std::uintptr_t widget_addr{0u};
        std::uintptr_t manager_addr{0u};
        std::uintptr_t root_addr{0u};
        std::uint32_t  orig_alpha_bits{0u};
        WidgetIdentity identity{};
    };

    struct MainCtxSlotBackup {
        bool           backed_up{false};
        std::uintptr_t main_ctx_addr{0u};
        std::uintptr_t field_offset{0u};
        std::uint32_t  orig_value{0u};
    };

    [[nodiscard]] static GlobalPtrProbe  ProbeGameGlobalPtr(std::uint32_t rva, std::uintptr_t& out_ptr) noexcept;
    [[nodiscard]] static HudManagerProbe ProbeHudManager(std::uintptr_t& out_manager) noexcept;

    void TickInternal(
        const WorldHudFrameSnapshot& snap,
        const Settings& cfg,
        float dt_sec,
        const SquadHudDrawFeedback& draw_feedback,
        std::uintptr_t effective_world_ptr) noexcept;

    [[nodiscard]] bool RestoreMainContextSlot(std::size_t idx, GlobalPtrProbe probe, std::uintptr_t live_main_ctx) noexcept;
    [[nodiscard]] bool RestoreAllMainContext() noexcept;
    [[nodiscard]] bool SyncMainContextSettings(bool want_health_stamina, bool want_weapon_ammo) noexcept;
    [[nodiscard]] bool RestoreWidgetEntry(SavedWidgetEntry& item, HudManagerProbe mgr_probe, std::uintptr_t live_mgr) noexcept;
    [[nodiscard]] bool RestoreAllWidgets() noexcept;
    void               PruneConfirmedDestroyedBackups() noexcept;

    SavedWidgetEntry  saved_[kMaxSavedWidgets]{};
    MainCtxSlotBackup main_ctx_backups_[kMainCtxSlotCount]{};
    float             poll_cooldown_sec_{0.0f};
    std::uint32_t     drift_check_tick_{0u};
    std::uint32_t     firing_range_probe_skip_{0u};
    std::uintptr_t    last_manager_addr_{0u};
    bool              last_want_self_{false};
    bool              last_want_full_{false};
    bool              last_want_team_{false};
    bool              last_firing_range_active_{false};
    bool              any_hidden_{false};
    bool              has_pending_restore_{false};
    std::uint32_t     restore_warning_count_{0u};
};

} // namespace icefeather

#endif // ICEFEATHER_MODULES_VANILLA_HUD_HIDER_HPP_
