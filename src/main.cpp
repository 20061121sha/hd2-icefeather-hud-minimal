// ============================================================================
// 冰羽绫纱整合包 无背景极简透明版 (C++20 原生极速版 - Build b26568081)
// 文件: src/main.cpp
// 模块: 插件生命周期总控、8页156项中文菜单同步、ESC/F10菜单自动避让与Tab透视预览、
//       D3D12首帧极简双图集(5/6 SRV)上传、无锁三缓冲帧快照调度、0.000ms空闲跳过探针与热重载交接
//
// 开源研究致谢与版权许可声明 (Credits & Open Source Licenses):
//   1. HD2Runtime — Copyright (c) 2026 SkyeShade (https://github.com/SkyeShade/HD2Runtime)
//      Uses code / research from HD2Runtime by SkyeShade (provided "as is",
//      unofficial fan project not affiliated with Arrowhead Game Studios or Sony).
//   2. FireScallion DRIVER HUD: selected field/identity/code contracts; MIT notice included.
//      Copyright (c) 2026 FireScallion (MIT License, preserved in THIRD_PARTY_NOTICES.md).
//   3. 冰羽绫纱 (Icefeather) 原版整合包团队 — 原创 UI 布局与战术交互设计（极简无背景透明重构版）。
//
// 核心安全红线保障:
//   - 跨线程零竞争: OnFrameTick (逻辑线程) 仅写入本地工作快照并原子发布至 SnapshotTripleBuffer；
//     OnHudDraw (D3D12 Present 线程) 仅无锁消费三缓冲最新快照，绝不解引用 GameWorld 指针！
//   - 菜单避让与 Tab 透视预览: 打开 ESC 暂停/模组设置或宿主叠加层面板时自动隐藏战斗 HUD，
//     按住 Tab 键时实时透视预览调参效果，彻底杜绝遮挡模组菜单！
//   - 绝对零空闲开销: OnHudHasWork 在主菜单/加载界面/舰桥自动隐藏/全视觉模块关闭时立即返回 false，
//     使宿主跳过整套 ImGui 帧构建与命令提交 (0.000 ms GPU/CPU 开销)。
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>

#include "host_plugin_api.hpp"

#include "config/settings.hpp"
#include "core/safe_mem.hpp"
#include "core/shared_types.hpp"
#include "render/hud_draw_helpers.hpp"
#include "ui/kill_and_markers_hud.hpp"
#include "ui/squad_hud.hpp"

// ----------------------------------------------------------------------------
// 子模块头文件探测（支持全模块落盘无缝闭环联调）
// ----------------------------------------------------------------------------
#if __has_include("render/embedded_hud_textures.hpp")
#include "render/embedded_hud_textures.hpp"
#define IF_HAS_EMBEDDED_HUD_TEXTURES 1
#else
#define IF_HAS_EMBEDDED_HUD_TEXTURES 0
#endif

#if __has_include("render/d3d12_tex_manager.hpp")
#include "render/d3d12_tex_manager.hpp"
#define IF_HAS_D3D12_TEX_MANAGER 1
#else
#define IF_HAS_D3D12_TEX_MANAGER 0
#endif

#if __has_include("readers/squad_reader.hpp")
#include "readers/squad_reader.hpp"
#define IF_HAS_SQUAD_READER 1
#else
#define IF_HAS_SQUAD_READER 0
#endif

#if __has_include("readers/equipment_reader.hpp")
#include "readers/equipment_reader.hpp"
#define IF_HAS_EQUIPMENT_READER 1
#else
#define IF_HAS_EQUIPMENT_READER 0
#endif

#if __has_include("readers/world_enemies_reader.hpp")
#include "readers/world_enemies_reader.hpp"
#define IF_HAS_WORLD_ENEMIES_READER 1
#else
#define IF_HAS_WORLD_ENEMIES_READER 0
#endif

#if __has_include("modules/tactical_actions.hpp")
#include "modules/tactical_actions.hpp"
#define IF_HAS_TACTICAL_ACTIONS 1
#else
#define IF_HAS_TACTICAL_ACTIONS 0
#endif

#if __has_include("modules/vanilla_hud_hider.hpp")
#include "modules/vanilla_hud_hider.hpp"
#define IF_HAS_VANILLA_HUD_HIDER 1
#else
#define IF_HAS_VANILLA_HUD_HIDER 0
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <type_traits>

namespace {

using namespace icefeather;

// ============================================================================
// 1. 插件全局元数据与必显开源致谢常量定义（kPluginId..kPluginAuthor 复用 settings.hpp 定义）
// ============================================================================
[[maybe_unused]] constexpr const char kOpenSourceCreditsNotice[] =
    "Uses code / research from HD2Runtime by SkyeShade (Copyright (c) 2026 SkyeShade, "
    "https://github.com/SkyeShade/HD2Runtime). "
    "FireScallion DRIVER HUD: selected field/identity/code contracts; MIT notice included "
    "(Copyright (c) 2026 FireScallion, MIT License). "
    "Original Icefeather HUD art & layout by Icefeather Mod Team.";

// Build b26568081 核心全局指针 RVA（用于快速世界存在性与阶段基线兜底检测）
constexpr std::uintptr_t kRvaGameWorldMasterPtr = 0x02E27220u;

// 分频调度步长（逻辑帧约 60Hz：10 帧 ≈ 167ms 更新击杀明细，15 帧 ≈ 250ms 扫描空弹武器；
// gcd(10, 15)=5 且偏移 +4 (mod 5 != 0)，彻底错开模数重合尖峰，叠加同帧顺延 1 帧保护）
constexpr std::uint64_t kKillStatsStrideTicks     = 10u;
constexpr std::uint64_t kEmptyWeaponsStrideTicks  = 15u;
constexpr std::uint64_t kEmptyWeaponsPhaseOffset  = 4u;
constexpr std::uint64_t kBridgeSquadStrideTicks   = 10u; // 舰桥低功耗路径：每 10 帧全量采样小队一次
constexpr std::uint32_t kIdlePublishMaxSkipFrames = 14u; // 舰桥低功耗/空世界无状态变更时最多每 15 帧同步一次 28KB 三缓冲

// 热重载状态缓冲区魔数 ('IFHR' = Icefeather Hot Reload) 与版本号
constexpr std::uint32_t kHotReloadMagic   = 0x49464852u;
constexpr std::uint32_t kHotReloadVersion = 0x00010002u;

// ============================================================================
// 2. 热重载无损状态序列化结构 (纯平凡可拷贝 POD)
// ============================================================================
struct HotReloadStateV1 {
    std::uint32_t      magic{kHotReloadMagic};
    std::uint32_t      version{kHotReloadVersion};
    std::uint32_t      struct_size{static_cast<std::uint32_t>(sizeof(HotReloadStateV1))};
    std::uint32_t      reload_generation{1u};

    std::uint64_t      tick_counter{0u};
    float              mission_time_sec{0.0f};
    GamePhase          last_phase{GamePhase::Unknown};
    bool               kill_hud_hidden_by_key{false};
    bool               mvp_window_expired{false};
    std::uint8_t       reserved_pad[1]{};

    std::int32_t       mvp_slot_index{-1};
    std::int32_t       kill_mvp_slot{-1};
    std::int32_t       heavy_mvp_slot{-1};
    float              mvp_show_remaining_sec{0.0f};
    std::uint32_t      eagle_rearm_triggered_count{0u};
    std::uint32_t      auto_supply_triggered_count{0u};
    std::int32_t       enemy_breakdown_count{0};

    // 完整保留本局 P1~P4 累计击杀、友伤、阵亡、重型 Top 明细及全敌种猎杀矩阵
    PlayerKillStats    saved_kill_stats[kMaxSquadMembers]{};
    EnemyKillMatrixRow saved_enemy_breakdown[kMaxEnemyBreakdownRows]{};

    // 完整保留当前运行期用户调整的全部 8 页 156 项中文配置项
    Settings           saved_settings{};
};

static_assert(std::is_trivially_copyable_v<HotReloadStateV1>,
              "HotReloadStateV1 必须为平凡可拷贝 POD 以安全存入宿主状态缓冲区");

// ============================================================================
// 3. 全局运行态与跨线程同步通道
// ============================================================================
HMODULE                     g_self_module        = nullptr;
const HostPluginApiV1*      g_host               = nullptr;
std::uint64_t               g_hud_handle         = 0u;
HostRegisterHudCallbackFn   g_hud_reg_fn         = nullptr;
HostUnregisterHudCallbackFn g_hud_unreg_fn       = nullptr;
HostIsOverlayMenuVisibleFn  g_overlay_visible_fn = nullptr;
bool                        g_has_d3d12_provider = false;

bool                        g_game_build_ok      = false;

// 跨线程无锁快照三缓冲通道（唯一共享渲染数据源）
SnapshotTripleBuffer                  g_triple_buffer{};

// 原子空闲探针与菜单状态（由逻辑线程更新，供 D3D12 Present 线程 HasWork 0ns 无锁读取）
constexpr std::uint8_t                kTestDemoBitKill  = 0x01u;
constexpr std::uint8_t                kTestDemoBitEmpty = 0x02u;
constexpr std::uint8_t                kTestDemoBitQScan = 0x04u;
constexpr std::uint8_t                kTestDemoBitToast = 0x08u;

[[nodiscard]] inline std::uint64_t PackViewportWH(float w, float h) noexcept {
    std::uint32_t wb = 0u;
    std::uint32_t hb = 0u;
    std::memcpy(&wb, &w, sizeof(wb));
    std::memcpy(&hb, &h, sizeof(hb));
    return (static_cast<std::uint64_t>(wb) << 32) | static_cast<std::uint64_t>(hb);
}

inline void UnpackViewportWH(std::uint64_t packed, float& out_w, float& out_h) noexcept {
    const std::uint32_t wb = static_cast<std::uint32_t>(packed >> 32);
    const std::uint32_t hb = static_cast<std::uint32_t>(packed & 0xFFFFFFFFu);
    std::memcpy(&out_w, &wb, sizeof(out_w));
    std::memcpy(&out_h, &hb, sizeof(out_h));
}

[[nodiscard]] inline std::uint64_t PackFallbackGlyphDiagnostics(const FallbackGlyphDiagnostics& d) noexcept {
    const std::uint64_t flags =
        (d.atlas_ready ? 1ULL : 0ULL) |
        (d.last_upload_ok ? 2ULL : 0ULL) |
        (d.srv_allocated ? 4ULL : 0ULL) |
        8ULL; // bit3 = published
    const std::uint64_t cached    = static_cast<std::uint64_t>(std::min<std::uint32_t>(d.cached_glyphs, 0xFFFFu));
    const std::uint64_t prewarmed = static_cast<std::uint64_t>(std::min<std::uint32_t>(d.prewarmed_glyphs, 0xFFFFu));
    return flags | (cached << 16u) | (prewarmed << 32u);
}

[[nodiscard]] inline FallbackGlyphDiagnostics UnpackFallbackGlyphDiagnostics(std::uint64_t packed) noexcept {
    FallbackGlyphDiagnostics out{};
    out.atlas_ready      = (packed & 1ULL) != 0ULL;
    out.last_upload_ok   = (packed & 2ULL) != 0ULL;
    out.srv_allocated    = (packed & 4ULL) != 0ULL;
    out.cached_glyphs    = static_cast<std::uint32_t>((packed >> 16u) & 0xFFFFULL);
    out.prewarmed_glyphs = static_cast<std::uint32_t>((packed >> 32u) & 0xFFFFULL);
    return out;
}

std::atomic<bool>                     g_plugin_ready{false};
std::atomic<std::uint32_t>            g_active_hud_callbacks{0u};
std::atomic<std::uint8_t>             g_atomic_phase{static_cast<std::uint8_t>(GamePhase::Unknown)};
std::atomic<bool>                     g_atomic_transient_hud_active{false};
std::atomic<bool>                     g_atomic_mvp_banner_active{false};
std::atomic<bool>                     g_atomic_test_demo_active{false};
std::atomic<std::uint8_t>             g_atomic_test_demo_mask{0u};
std::atomic<bool>                     g_atomic_in_pause_or_menu{false};
std::atomic<bool>                     g_atomic_tab_held{false};
std::atomic<std::uint64_t>            g_atomic_viewport_wh{0u};
std::atomic<std::uint64_t>            g_atomic_fallback_glyph_diag{0u};
std::atomic<std::uint32_t>            g_hud_draw_seh_logged_mask{0u};

struct ScopedHudCallbackRef {
    ScopedHudCallbackRef() noexcept {
        g_active_hud_callbacks.fetch_add(1u, std::memory_order_seq_cst);
    }
    ~ScopedHudCallbackRef() noexcept {
        g_active_hud_callbacks.fetch_sub(1u, std::memory_order_release);
    }
    ScopedHudCallbackRef(const ScopedHudCallbackRef&) = delete;
    ScopedHudCallbackRef& operator=(const ScopedHudCallbackRef&) = delete;
};

// 跨线程无锁 4 槽 SeqLock：D3D12 Present 线程发布 SquadHudDrawFeedback，逻辑线程读取或在切世界时清零
class DrawFeedbackSeqLock {
public:
    static constexpr std::size_t kSlotCount = 4u;
    static constexpr std::size_t kWordCount =
        (sizeof(SquadHudDrawFeedback) + sizeof(std::uint64_t) - 1u) / sizeof(std::uint64_t);

    void Publish(const SquadHudDrawFeedback& src) noexcept {
        std::uint64_t packed[kWordCount]{};
        std::memcpy(packed, &src, sizeof(SquadHudDrawFeedback));

        while (writer_lock_.test_and_set(std::memory_order_acquire)) {
            ::YieldProcessor();
        }
        const std::uint64_t min_seq = min_valid_seq_.load(std::memory_order_acquire);
        if (min_seq != 0u && src.frame_seq < min_seq) {
            writer_lock_.clear(std::memory_order_release);
            return;
        }
        WriteSlotLocked(packed);
        published_.store(true, std::memory_order_release);
        writer_lock_.clear(std::memory_order_release);
    }

    void Clear(std::uint64_t min_valid_seq = 0u) noexcept {
        const std::uint64_t zero_packed[kWordCount]{};
        while (writer_lock_.test_and_set(std::memory_order_acquire)) {
            ::YieldProcessor();
        }
        min_valid_seq_.store(min_valid_seq, std::memory_order_release);
        WriteSlotLocked(zero_packed);
        published_.store(false, std::memory_order_release);
        writer_lock_.clear(std::memory_order_release);
    }

    [[nodiscard]] SquadHudDrawFeedback Read() const noexcept {
        if (!published_.load(std::memory_order_acquire)) {
            return SquadHudDrawFeedback{};
        }
        std::uint64_t packed[kWordCount]{};
        for (int attempt = 0; attempt < 64; ++attempt) {
            const std::uint32_t idx =
                active_slot_.load(std::memory_order_acquire) & static_cast<std::uint32_t>(kSlotCount - 1u);
            const Slot& slot = slots_[idx];
            const std::uint64_t s1 = slot.seq.load(std::memory_order_acquire);
            if ((s1 & 1u) != 0u) {
                ::YieldProcessor();
                continue;
            }
            for (std::size_t i = 0; i < kWordCount; ++i) {
                packed[i] = slot.words[i].load(std::memory_order_relaxed);
            }
            std::atomic_thread_fence(std::memory_order_acquire);
            const std::uint64_t s2 = slot.seq.load(std::memory_order_relaxed);
            if (s1 == s2) {
                SquadHudDrawFeedback out{};
                std::memcpy(&out, packed, sizeof(SquadHudDrawFeedback));
                const std::uint64_t min_seq = min_valid_seq_.load(std::memory_order_acquire);
                if (min_seq != 0u && out.frame_seq < min_seq) {
                    return SquadHudDrawFeedback{};
                }
                return out;
            }
            ::YieldProcessor();
        }
        return SquadHudDrawFeedback{};
    }

private:
    struct alignas(64) Slot {
        std::atomic<std::uint64_t> seq{0u};
        std::atomic<std::uint64_t> words[kWordCount]{};
    };

    void WriteSlotLocked(const std::uint64_t (&packed)[kWordCount]) noexcept {
        const std::uint32_t next =
            (active_slot_.load(std::memory_order_relaxed) + 1u) & static_cast<std::uint32_t>(kSlotCount - 1u);
        Slot& slot = slots_[next];

        const std::uint64_t s0 = slot.seq.load(std::memory_order_relaxed);
        slot.seq.store(s0 + 1u, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        for (std::size_t i = 0; i < kWordCount; ++i) {
            slot.words[i].store(packed[i], std::memory_order_relaxed);
        }
        std::atomic_thread_fence(std::memory_order_release);
        slot.seq.store(s0 + 2u, std::memory_order_release);
        active_slot_.store(next, std::memory_order_release);
    }

    std::atomic_flag           writer_lock_ = ATOMIC_FLAG_INIT;
    std::atomic<std::uint32_t> active_slot_{0u};
    std::atomic<bool>          published_{false};
    std::atomic<std::uint64_t> min_valid_seq_{0u};
    Slot                       slots_[kSlotCount]{};
};

DrawFeedbackSeqLock                   g_draw_feedback_channel{};

// 逻辑线程私有工作区（仅在 OnFrameTick / Load / HotReload 访问，不跨线程暴露）
struct LogicRuntimeState {
    std::uint32_t         reload_generation{1u};
    std::uint64_t         tick_counter{0u};
    std::uintptr_t        last_world_ptr{0u};
    GamePhase             prev_phase{GamePhase::Unknown};
    float                 toast_keepalive_sec{0.0f};
    std::uint32_t         prev_eagle_count{0u};
    std::uint32_t         prev_supply_count{0u};
    bool                  force_full_refresh{true};
    bool                  kill_hud_hidden_by_key{false};
    bool                  prev_kill_hide_key_down{false};
    std::int32_t          prev_kill_hide_key_choice{-1};

    // 9 个自复位功能自检开关对应的视觉演示、吐司与重甲播报测试状态（单帧逻辑线程私有）
    std::uint32_t         heavy_notice_test_seq{0u};
    std::uint32_t         test_toast_seq{0u};
    std::uint8_t          test_toast_kind{0u};
    char                  test_toast_detail[96]{};
    float                 kill_demo_remaining_sec{0.0f};
    float                 kill_demo_wall_sec{0.0f};
    float                 empty_demo_remaining_sec{0.0f};
    float                 empty_demo_wall_sec{0.0f};
    float                 qscan_demo_remaining_sec{0.0f};
    float                 qscan_demo_wall_sec{0.0f};
    float                 test_toast_wall_sec{0.0f};
    float                 test_toast_abs_wall_sec{0.0f};
    float                 preview_mock_time_sec{0.0f};
    bool                  logged_enemy_scan_ready{false};
    bool                  logged_enemy_kill_recorded{false};
    std::uint32_t         seh_fault_logged_mask{0u};
    bool                  has_prev_hider_state{false};
    bool                  prev_hider_active{false};
    bool                  prev_hider_fallback_restored{false};
    std::uint64_t         last_hider_diag_log_ms{0u};

    // 三大诊断日志状态与限频时间戳 (严格首轮 + 状态跃迁 + >= 1500ms 限频，绝不刷屏)
    GamePhase             prev_logged_phase{GamePhase::Unknown};
    bool                  has_logged_first_phase{false};
    std::uint64_t         last_phase_diag_log_ms{0u};

    bool                  prev_logged_in_menu{false};
    std::uint32_t         prev_logged_menu_mask{0xFFFFFFFFu};
    bool                  has_logged_first_menu{false};
    std::uint64_t         last_menu_diag_log_ms{0u};

    bool                  has_logged_first_squad_hud{false};
    bool                  prev_squad_hud_local_drawn{false};
    std::int32_t          prev_squad_hud_count{-1};
    bool                  prev_squad_hud_local_valid{false};
    bool                  prev_squad_hud_local_alive{false};
    bool                  prev_squad_hud_sup_valid{false};
    bool                  prev_squad_hud_bp_valid{false};
    std::uint64_t         last_squad_hud_diag_log_ms{0u};

    bool                  has_logged_first_qscan{false};
    bool                  prev_qscan_active{false};
    std::int32_t          prev_qscan_count{-1};
    bool                  prev_qscan_drawn{false};
    const char*           prev_qscan_abort_reason{nullptr};
    bool                  prev_qscan_used_cam_origin{false};
    std::uint64_t         last_qscan_diag_log_ms{0u};

    // 新增两路零刷屏状态跃迁自检日志台账（[飞鹰重装自检] 与 [空弹雷达自检]，>= 1500ms 独立限频）
    bool                  prev_minimap_open_for_scan{false};

    bool                  has_logged_first_eagle{false};
    bool                  prev_eagle_diag_enabled{false};
    std::int32_t          prev_eagle_diag_slot_cnt{-1};
    std::int32_t          prev_eagle_diag_count{-1};
    bool                  prev_eagle_diag_has_rearm_row{false};
    bool                  prev_eagle_diag_cooling{false};
    std::int32_t          prev_eagle_diag_500kg_uses{-99};
    std::int32_t          prev_eagle_diag_total_uses{-99};
    bool                  prev_eagle_diag_suggested{false};
    std::uint32_t         prev_eagle_diag_trig_cnt{0u};
    const char*           prev_eagle_diag_block_reason{nullptr};
    const char*           prev_eagle_diag_seq_state{nullptr};
    std::uint64_t         last_eagle_diag_log_ms{0u};

    bool                  has_logged_first_empty_radar{false};
    bool                  prev_empty_radar_on{false};
    bool                  prev_empty_mm_open{false};
    bool                  prev_empty_mm_matrix_valid{false};
    std::uint8_t          prev_empty_mm_fail_stage{0u};
    std::int32_t          prev_empty_own_gear_cnt{-1};
    std::int32_t          prev_empty_total_empty_cnt{-1};
    std::int32_t          prev_empty_tab_50m_cnt{-1};
    std::uint64_t         last_empty_radar_diag_log_ms{0u};

    bool                  has_logged_first_prox_audio{false};
    std::uint8_t          prev_prox_audio_normal_src{0xFFu};
    std::uint8_t          prev_prox_audio_boss_src{0xFFu};
    std::uint8_t          prev_prox_audio_active_track{0xFFu};
    std::uint8_t          prev_prox_audio_play_phase{0xFFu};
    bool                  prev_prox_audio_mci_ok{false};
    bool                  prev_prox_audio_ps_fallback{false};
    bool                  prev_prox_audio_boss_enabled{true};
    bool                  prev_prox_audio_normal_ready{false};
    bool                  prev_prox_audio_boss_ready{false};
    std::int32_t          prev_prox_audio_vol_mode{-1};
    std::uint32_t         prev_prox_audio_last_err{0u};
    std::uint64_t         last_prox_audio_diag_log_ms{0u};

    bool                  logged_first_minimap_valid_sample{false};

    bool                  has_logged_first_fallback_glyph{false};
    bool                  prev_fb_glyph_atlas_ready{false};
    bool                  prev_fb_glyph_upload_ok{false};
    bool                  prev_fb_glyph_srv_alloc{false};
    std::uint32_t         prev_fb_glyph_cached{0xFFFFFFFFu};
    std::uint32_t         prev_fb_glyph_prewarmed{0xFFFFFFFFu};
    std::uint64_t         last_fb_glyph_diag_log_ms{0u};

    // 主循环错峰顺延、舰桥低功耗跟踪、配置门控缓存与空闲三缓冲发布状态摘要
    bool                  defer_empty_scan_next_tick{false};
    bool                  was_bridge_low_power{false};
    bool                  has_cached_gated_cfg{false};
    std::uint64_t         cached_gated_cfg_rev{0u};
    Settings              cached_gated_cfg{};

    struct IdlePublishDigest {
        bool           valid{false};
        std::uintptr_t world_ptr{0u};
        GamePhase      phase{GamePhase::Unknown};
        bool           in_pause_or_mod_menu{false};
        bool           tab_held{false};
        bool           ctrl_held{false};
        bool           kill_hud_hidden_by_key{false};
        bool           transient_active{false};
        bool           mvp_active{false};
        bool           mvp_window_expired{false};
        bool           test_demo_active{false};
        std::uint8_t   demo_mask{0u};
        bool           preview_mock_data{false};
        bool           hide_in_bridge{true};
        std::int32_t   squad_count{0};
        std::uint32_t  heavy_notice_test_seq{0u};
        std::uint32_t  test_toast_seq{0u};
        std::uint8_t   test_toast_kind{0u};
        std::uint64_t  settings_rev{0u};
        std::uint32_t  skipped_frames{0u};
    };
    IdlePublishDigest     last_publish_digest{};

    WorldHudFrameSnapshot working_snapshot{};
};

LogicRuntimeState g_logic{};

// 渲染线程私有组件与只读配置/缺字预热缓存（仅在 Load/Unload 排空后与单渲染线程 OnHudHasWork/OnHudDraw 访问）
struct PresentRenderCache {
    bool          cfg_valid{false};
    std::uint64_t last_cfg_rev{0u};
    Settings      cached_raw_cfg{};
    Settings      cached_gated_cfg{};

    bool          static_prewarm_done{false};
    std::uint64_t last_prewarm_sig{0u};
    std::uint32_t last_applied_tex_epoch{0u};
    std::uint32_t last_fb_uploaded_count{0u};
    bool          has_published_fb_diag{false};

    void Reset() noexcept {
        cfg_valid              = false;
        last_cfg_rev           = 0u;
        cached_raw_cfg         = Settings{};
        cached_gated_cfg       = Settings{};
        static_prewarm_done    = false;
        last_prewarm_sig       = 0u;
        last_applied_tex_epoch = 0u;
        last_fb_uploaded_count = 0u;
        has_published_fb_diag  = false;
    }
};

PresentRenderCache        g_present_cache{};
SquadHudRenderer          g_squad_hud{};
KillAndMarkersHudRenderer g_kill_hud{};

#if IF_HAS_D3D12_TEX_MANAGER
namespace tex_adapt {
#if defined(ICEFEATHER_D3D12_TEX_MANAGER_TYPE_ALIAS)
using ManagerType = ICEFEATHER_D3D12_TEX_MANAGER_TYPE_ALIAS;
#else
using ManagerType = icefeather::render::D3D12TexManager;
#endif
} // namespace tex_adapt
tex_adapt::ManagerType g_tex_manager{};
#endif

#if IF_HAS_SQUAD_READER
SquadReader g_squad_reader{};
#endif

#if IF_HAS_EQUIPMENT_READER
EquipmentReader g_equipment_reader{};
#endif

#if IF_HAS_WORLD_ENEMIES_READER
WorldEnemiesReader g_enemies_reader{};
#endif

#if IF_HAS_TACTICAL_ACTIONS
TacticalActionsManager g_tactical_actions{};
#endif

#if IF_HAS_VANILLA_HUD_HIDER
VanillaHudHider g_vanilla_hider{};
#endif

bool          g_logged_native_d3d12_tex     = false;
bool          g_logged_d3d12_upload_diag    = false;
std::uint32_t g_d3d12_upload_diag_attempts  = 0u;
bool          g_logged_vanilla_hider_active = false;
bool          g_cached_fg_window            = true;
std::uint64_t g_last_fg_poll_tick           = 0u;

// ============================================================================
// 4. 辅助工具：窗口焦点、菜单可见性、热键边沿、00页开关串联与预览假数据
// ============================================================================
template <std::size_t N>
void CopyFixedUtf8(char (&dst)[N], const char* src) noexcept {
    if constexpr (N == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    std::size_t i = 0;
    while (i + 1 < N && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

// 判断当前游戏进程窗口是否处于操作系统前台焦点
[[nodiscard]] bool IsCurrentProcessForeground() noexcept {
#if IF_HAS_SQUAD_READER
    return SquadReader::IsGameWindowForeground();
#else
    const HWND fg = ::GetForegroundWindow();
    if (!fg) return false;
    DWORD pid = 0u;
    (void)::GetWindowThreadProcessId(fg, &pid);
    return pid != 0u && pid == ::GetCurrentProcessId();
#endif
}

// 安全判断局内聊天输入框是否正处于激活输入态（防止聊天打字误触热键）
[[nodiscard]] bool IsGameChatInputActive() noexcept {
#if IF_HAS_SQUAD_READER
    return SquadReader::IsChatInputActive();
#else
    return false;
#endif
}

// 安全查询宿主叠加层菜单当前是否处于可见状态（通过抽象宿主接口回调，零加载器耦合）
[[nodiscard]] bool QueryHostOverlayMenuVisible() noexcept {
    if (g_overlay_visible_fn != nullptr) {
        bool is_vis = false;
        if (safe_mem::SafeInvokeVoid([&]() noexcept { is_vis = g_overlay_visible_fn(); }, "If_OverlayVis")) {
            return is_vis;
        }
    }
    return false;
}

[[nodiscard]] constexpr const char* PhaseToString(GamePhase phase) noexcept {
    switch (phase) {
        case GamePhase::Unknown:        return "未知/主菜单";
        case GamePhase::ShipBridge:     return "舰桥";
        case GamePhase::Loading:        return "加载中";
        case GamePhase::InMission:      return "局内战斗";
        case GamePhase::PostMissionMvp: return "结算MVP";
        default:                        return "未定义";
    }
}

// 映射 kill.hide_key (0=F12, 1..6=F6..F11, 7=无) 至 Win32 虚拟键码
[[nodiscard]] constexpr int ResolveKillHideVirtualKey(std::int32_t hide_key_choice) noexcept {
    switch (hide_key_choice) {
        case 0:  return VK_F12;
        case 1:  return VK_F6;
        case 2:  return VK_F7;
        case 3:  return VK_F8;
        case 4:  return VK_F9;
        case 5:  return VK_F10;
        case 6:  return VK_F11;
        case 7:
        default: return 0;
    }
}

// 采样物理按键上升沿并更新 kill_hud_hidden_by_key 锁存状态（必须在菜单/F10/聊天判定之后调用）
void UpdateKillHudHideKeyToggle(const Settings& cfg, bool fg_window, bool menu_or_chat_blocked) noexcept {
    const int vk = ResolveKillHideVirtualKey(cfg.kill.hide_key);
    if (vk == 0) {
        // 用户将隐藏键设为 "7=无" 时自动解除隐藏锁存，防止面板永久不可见
        g_logic.kill_hud_hidden_by_key    = false;
        g_logic.prev_kill_hide_key_down   = false;
        g_logic.prev_kill_hide_key_choice = cfg.kill.hide_key;
        return;
    }

    const bool blocked      = menu_or_chat_blocked || !fg_window || IsGameChatInputActive();
    const bool raw_key_down = fg_window && (::GetAsyncKeyState(vk) < 0);

    // 若用户刚刚切换了热键档位，仅同步当前电平而不误触发一次翻转
    if (cfg.kill.hide_key != g_logic.prev_kill_hide_key_choice) {
        g_logic.prev_kill_hide_key_choice = cfg.kill.hide_key;
        g_logic.prev_kill_hide_key_down   = raw_key_down;
        return;
    }

    if (!blocked && raw_key_down && !g_logic.prev_kill_hide_key_down) {
        g_logic.kill_hud_hidden_by_key = !g_logic.kill_hud_hidden_by_key;
    }
    g_logic.prev_kill_hide_key_down = raw_key_down;
}

// 将 `00 冰羽绫纱整合包` 页的 6 大子模块总开关与音频总开关严格向下串联，生成供渲染/逻辑层消费的生效配置
[[nodiscard]] Settings BuildModuleGatedSettings(const Settings& raw) noexcept {
    Settings out = raw;
    if (!out.master.enabled) {
        out.master.audio_enabled        = false;
        out.squad.enabled               = false;
        out.squad.hide_original_hud     = false;
        out.squad.full_hide_original_hud = false;
        out.squad.local_ready_sound     = false;
        out.qscan.enabled               = false;
        out.kill.enabled                = false;
        out.kill.heavy_notice_sound     = false;
        out.proximity.enabled           = false;
        out.proximity.sound_enabled     = false;
        out.eagle.enabled               = false;
        out.eagle.sound_enabled         = false;
        out.eagle.toast_enabled         = false;
        out.empty.enabled               = false;
        out.empty.show_teammate_empty   = false;
        out.empty.minimap_enabled       = false;
        out.empty.screen_marker_enabled = false;
        out.empty.show_all_own_gear     = false;
        out.supply.enabled              = false;
        out.supply.sound_enabled        = false;
        out.supply.toast_enabled        = false;
        return out;
    }
    if (!out.master.audio_enabled) {
        out.proximity.sound_enabled = false;
        out.kill.heavy_notice_sound = false;
        out.squad.local_ready_sound = false;
        out.eagle.sound_enabled     = false;
        out.supply.sound_enabled    = false;
    }
    if (!out.master.mod_proximity) {
        out.proximity.enabled       = false;
        out.proximity.sound_enabled = false;
    }
    if (!out.master.mod_kill) {
        out.kill.enabled            = false;
        out.kill.heavy_notice_sound = false;
    }
    if (!out.master.mod_eagle) {
        out.eagle.enabled       = false;
        out.eagle.sound_enabled = false;
        out.eagle.toast_enabled = false;
    }
    if (!out.master.mod_empty) {
        out.empty.enabled               = false;
        out.empty.show_teammate_empty   = false;
        out.empty.minimap_enabled       = false;
        out.empty.screen_marker_enabled = false;
        out.empty.show_all_own_gear     = false;
    }
    if (!out.master.mod_squad) {
        out.squad.enabled                = false;
        out.squad.hide_original_hud      = false;
        out.squad.full_hide_original_hud = false;
        out.squad.local_ready_sound      = false;
        out.qscan.enabled                = false;
    }
    if (!out.master.mod_supply) {
        out.supply.enabled       = false;
        out.supply.sound_enabled = false;
        out.supply.toast_enabled = false;
    }
    return out;
}

// [D3D12 Present 线程专用] 按原子版本号零拷贝获取缓存配置（仅版本号变化时经 SeqLock 读取并生成门控副本）
[[nodiscard]] inline const Settings& AcquireCachedPresentSettings(const Settings*& out_gated_cfg) noexcept {
    const std::uint64_t cur_rev = config::GetPresentSettingsRevision();
    if (!g_present_cache.cfg_valid || cur_rev != g_present_cache.last_cfg_rev) {
        g_present_cache.cached_raw_cfg   = config::ReadPresentSettingsSnapshot();
        g_present_cache.cached_gated_cfg = BuildModuleGatedSettings(g_present_cache.cached_raw_cfg);
        g_present_cache.last_cfg_rev     = cur_rev;
        g_present_cache.cfg_valid        = true;
    }
    out_gated_cfg = &g_present_cache.cached_gated_cfg;
    return g_present_cache.cached_raw_cfg;
}

// 在地面空弹/掉落装备的非扫描中间帧，利用每帧最新的玩家坐标（或相机位置兜底）做轻量欧氏距离刷新
void ReprojectCachedEmptyWeapons(WorldHudFrameSnapshot& snap) noexcept {
    if (snap.empty_weapon_count <= 0) return;

    const std::int32_t count = std::clamp(
        snap.empty_weapon_count, std::int32_t{0}, static_cast<std::int32_t>(kMaxEmptySupportWeapons));

    const SquadMemberSnapshot* local_m = nullptr;
    for (const auto& sq : snap.squad) {
        if (sq.valid && sq.is_local && sq.is_alive && sq.world_pos_valid) {
            local_m = &sq;
            break;
        }
    }
    if (!local_m && snap.squad[0].valid && snap.squad[0].is_alive && snap.squad[0].world_pos_valid) {
        local_m = &snap.squad[0];
    }

    float ref_x = 0.0f;
    float ref_y = 0.0f;
    float ref_z = 0.0f;
    bool  has_ref_pos = false;
    if (local_m != nullptr &&
        std::isfinite(local_m->world_pos[0]) &&
        std::isfinite(local_m->world_pos[1]) &&
        std::isfinite(local_m->world_pos[2])) {
        ref_x       = local_m->world_pos[0];
        ref_y       = local_m->world_pos[1];
        ref_z       = local_m->world_pos[2];
        has_ref_pos = true;
    } else if (snap.view_proj_valid &&
               std::isfinite(snap.camera_pos[0]) &&
               std::isfinite(snap.camera_pos[1]) &&
               std::isfinite(snap.camera_pos[2])) {
        ref_x       = snap.camera_pos[0];
        ref_y       = snap.camera_pos[1];
        ref_z       = snap.camera_pos[2];
        has_ref_pos = true;
    }

    for (std::int32_t i = 0; i < count; ++i) {
        EmptySupportWeaponItem& item = snap.empty_weapons[i];
        // 归一化屏幕演示条目 (unit_ref == 0 && on_screen) 保留预设演示距离
        if (item.unit_ref == 0ULL && item.on_screen) {
            continue;
        }
        if (!std::isfinite(item.world_pos[0]) ||
            !std::isfinite(item.world_pos[1]) ||
            !std::isfinite(item.world_pos[2])) {
            item.on_screen = false;
            continue;
        }
        if (has_ref_pos &&
            std::fabs(ref_x) < 1.0e6f && std::fabs(ref_y) < 1.0e6f && std::fabs(ref_z) < 1.0e6f &&
            std::fabs(item.world_pos[0]) < 1.0e6f && std::fabs(item.world_pos[1]) < 1.0e6f && std::fabs(item.world_pos[2]) < 1.0e6f) {
            const float dx   = item.world_pos[0] - ref_x;
            const float dy   = item.world_pos[1] - ref_y;
            const float dz   = item.world_pos[2] - ref_z;
            const float d2   = dx * dx + dy * dy + dz * dz;
            const float d2_2 = dx * dx + dy * dy;
            if (std::isfinite(d2) && d2 >= 0.0f) {
                item.distance_m = std::sqrt(d2);
            }
            if (std::isfinite(d2_2) && d2_2 >= 0.0f) {
                item.minimap_dist_2d_m = std::sqrt(d2_2);
            }
        }
    }
}

#if !IF_HAS_WORLD_ENEMIES_READER
// 离线回退：仅当未编译 WorldEnemiesReader 时由 main.cpp 兜底计算双 MVP 与 10 秒倒计时；
// 正式构建中统一由 WorldEnemiesReader 独占驱动 mvp_show_remaining_sec，杜绝双重扣减 dt！
void UpdateSquadMvpEvaluationFallback(WorldHudFrameSnapshot& snap, float dt_sec) noexcept {
    std::int32_t present_count = 0;
    std::int32_t best_slot     = -1;
    std::int32_t best_kills    = 0;
    std::int32_t best_h_slot   = -1;
    std::int32_t best_h_kills  = 0;

    for (std::int32_t i = 0; i < static_cast<std::int32_t>(kMaxSquadMembers); ++i) {
        const PlayerKillStats& ks = snap.kill_stats[i];
        const bool member_present = ks.valid || snap.squad[i].valid;
        if (!member_present) continue;
        ++present_count;

        const std::int32_t slot = snap.squad[i].valid
            ? snap.squad[i].slot_index
            : ((ks.slot_index >= 0 && ks.slot_index < 4) ? ks.slot_index : i);
        if (ks.total_kills > best_kills) {
            best_kills = ks.total_kills;
            best_slot  = slot;
        }
        if (ks.heavy_kills > best_h_kills) {
            best_h_kills = ks.heavy_kills;
            best_h_slot  = slot;
        }
    }

    if (present_count >= 2) {
        snap.kill_mvp_slot  = best_slot;
        snap.heavy_mvp_slot = best_h_slot;
        snap.mvp_slot_index = (best_slot >= 0) ? best_slot : best_h_slot;
    } else {
        snap.kill_mvp_slot  = -1;
        snap.heavy_mvp_slot = -1;
        snap.mvp_slot_index = -1;
    }

    if (snap.phase == GamePhase::PostMissionMvp && g_logic.prev_phase == GamePhase::InMission) {
        if (snap.mvp_slot_index >= 0 && snap.mvp_show_remaining_sec <= 0.0f) {
            snap.mvp_show_remaining_sec = 10.0f;
        }
    } else if (snap.phase == GamePhase::InMission && g_logic.prev_phase != GamePhase::InMission) {
        snap.mvp_show_remaining_sec = 0.0f;
    }

    if (snap.mvp_show_remaining_sec > 0.0f) {
        snap.mvp_show_remaining_sec = std::max(0.0f, snap.mvp_show_remaining_sec - dt_sec);
    }
}
#endif

// 构造舰桥 / 菜单按住 Tab 调参专用的四潜兵高保真演示快照（开启 preview_mock_data 时生效）
void PopulatePreviewMockSnapshot(WorldHudFrameSnapshot& snap, double dt) noexcept {
    const float safe_dt = static_cast<float>(std::clamp(dt, 0.0, 0.1));
    snap.phase             = GamePhase::InMission;
    snap.mission_time_sec += safe_dt;
    snap.squad_count       = 4;
    snap.view_proj_valid   = false;

    const float wave = 0.5f + 0.5f * std::sin(snap.mission_time_sec * 1.6f);

    static constexpr const char* kDemoNames[4] = {
        "冰羽绫纱 [P1-主机]",
        "白玉潜兵 [P2-支援]",
        "超级地球之盾 [P3-重火]",
        "民主铁拳 [P4-突击]"
    };
    static constexpr std::int32_t kDemoLevels[4] = {150, 87, 64, 42};
    static constexpr std::uint64_t kDemoThrowableHashes[4] = {
        0xC5C05FCB5747C799ULL, // P1: G-123 铝热弹
        0x7686544F539BB9B7ULL, // P2: G-16 冲击弹
        0x2968DEBA6D6C2F09ULL, // P3: G-11 铁蒺藜
        0ULL                   // P4: 默认原生 G-12 HE 兜底
    };
    static constexpr std::uint64_t kDemoThrowableIconHashes[4] = {
        0x08BA88203B509433ULL, // G-123 铝热弹原生图标
        0x897F70D97E28705FULL, // G-16 冲击弹原生图标
        0x989C19C7FA076AC2ULL, // G-11 铁蒺藜原生图标
        0ULL                   // 默认原生 G-12 HE 兜底
    };

    for (int i = 0; i < 4; ++i) {
        SquadMemberSnapshot& m = snap.squad[i];
        m             = SquadMemberSnapshot{};
        m.valid       = true;
        m.is_local    = (i == 0);
        m.is_alive    = true;
        m.has_booster = true;
        m.slot_index  = i;
        m.level       = kDemoLevels[i];
        m.unit_ref    = static_cast<std::uint64_t>(0x1000u + i);
        m.peer_id     = static_cast<std::uint64_t>(0xA00001u + i);
        m.booster_id  = static_cast<std::uint32_t>((i % 4) + 1);
        CopyFixedUtf8(m.name_utf8, kDemoNames[i]);

        m.hp_max              = 125.0f;
        m.hp                  = (i == 0) ? (92.0f + 25.0f * wave) : (125.0f - static_cast<float>(i) * 18.0f);
        m.shield_max          = (i == 3) ? 100.0f : 0.0f;
        m.shield              = (i == 3) ? (60.0f + 40.0f * wave) : 0.0f;
        m.stamina_ratio       = (i == 0) ? (0.45f + 0.50f * wave) : 1.0f;
        m.stims_max           = 4;
        m.stims               = (i == 2) ? 1 : (4 - (i % 2));
        m.grenades_max        = 4;
        m.grenades            = 3;
        m.throwable_hash      = kDemoThrowableHashes[i];
        m.throwable_icon_hash = kDemoThrowableIconHashes[i];

        m.primary.valid           = true;
        m.primary.icon_kind       = WeaponIcon_AssaultRifle;
        m.primary.item_hash       = (0x11C27D3BULL << 32u) | 0xABB38956ULL;
        m.primary.rounds_in_mag   = 28 - i * 4;
        m.primary.chambered_round = 1;
        m.primary.mag_capacity    = 35;
        m.primary.spare_mags      = 5 - i;
        m.primary.max_mags        = 7;
        CopyFixedUtf8(m.primary.name_zh, "AR-23P 解放者穿透者");

        m.secondary.valid         = true;
        m.secondary.icon_kind     = WeaponIcon_Pistol;
        m.secondary.item_hash     = (0x1215B58BULL << 32u) | 0x789249D3ULL;
        m.secondary.rounds_in_mag = 1;
        m.secondary.mag_capacity  = 1;
        m.secondary.spare_mags    = 3;
        m.secondary.max_mags      = 4;
        CopyFixedUtf8(m.secondary.name_zh, "GP-31 榴弹手枪");

        m.support.valid = true;
        if (i == 0) {
            m.support.icon_kind      = WeaponIcon_AntiMaterielRifle;
            m.support.item_hash      = 0xB814EECE17533BC4ULL;
            m.support.icon_hash      = 0xFFF4149072208103ULL;
            m.support.is_heat_weapon = false;
            m.support.heat_ratio     = 0.0f;
            m.support.rounds_in_mag  = 4;
            m.support.mag_capacity   = 5;
            m.support.spare_mags     = 3;
            m.support.max_mags       = 4;
            CopyFixedUtf8(m.support.name_zh, "AMW-20 尖峰");
        } else {
            m.support.icon_kind      = (i == 1) ? WeaponIcon_QuasarLaserCannon : WeaponIcon_RecoillessRifle;
            m.support.item_hash      = (i == 1) ? ((0x35A61296ULL << 32u) | 0x619CC47EULL) : ((0x9F80D67AULL << 32u) | 0x12A7E40FULL);
            m.support.is_heat_weapon = (i == 1);
            m.support.heat_ratio     = (i == 1) ? (0.35f + 0.45f * wave) : 0.0f;
            m.support.rounds_in_mag  = (i == 1) ? 0 : 1;
            m.support.mag_capacity   = 1;
            m.support.spare_mags     = (i == 1) ? 2 : 4;
            m.support.max_mags       = (i == 1) ? 3 : 5;
            CopyFixedUtf8(m.support.name_zh, (i == 1) ? "LAS-99 类星体加农炮" : "GR-8 无后坐力炮");
        }

        m.backpack.valid = true;
        if (i == 0) {
            m.backpack.kind            = BackpackKind::AmmoPack_AC_RR_Spear_Airburst;
            m.backpack.item_hash       = 0x0949EEB3DC920324ULL;
            m.backpack.icon_hash       = 0xEC80287D007D6277ULL;
            m.backpack.charges_current = 3;
            m.backpack.charges_max     = 4;
            m.backpack.ratio           = 0.75f;
            CopyFixedUtf8(m.backpack.name_zh, "AMW-20 尖峰弹药包");
        } else if (i == 1) {
            m.backpack.kind            = BackpackKind::SupplyPack;
            m.backpack.item_hash       = 0x4EF9A47109239A58ULL;
            m.backpack.icon_hash       = 0xE91AC7A0F72AC1FDULL;
            m.backpack.charges_current = 3;
            m.backpack.charges_max     = 4;
            m.backpack.ratio           = 0.75f;
            CopyFixedUtf8(m.backpack.name_zh, "B-1 补给背包");
        } else if (i == 2) {
            m.backpack.kind            = BackpackKind::AmmoPack_AC_RR_Spear_Airburst;
            m.backpack.item_hash       = 0x96DFC6542AA22980ULL;
            m.backpack.icon_hash       = 0xAED672DC5680C388ULL;
            m.backpack.charges_current = 4;
            m.backpack.charges_max     = 5;
            m.backpack.ratio           = 0.80f;
            CopyFixedUtf8(m.backpack.name_zh, "GR-8 弹药背包");
        } else {
            m.backpack.kind            = BackpackKind::ShieldPack;
            m.backpack.item_hash       = 0x12C8D71AC3897A5CULL;
            m.backpack.icon_hash       = 0xE2C2F655E0D20D76ULL;
            m.backpack.charges_current = 1;
            m.backpack.charges_max     = 1;
            m.backpack.ratio           = m.shield / 100.0f;
            CopyFixedUtf8(m.backpack.name_zh, "SH-32 护盾生成包");
        }

        m.stratagems[0].valid          = true;
        m.stratagems[0].is_eagle       = true;
        m.stratagems[0].is_ready       = true;
        m.stratagems[0].charges_left   = 1;
        m.stratagems[0].charges_max    = 2;
        m.stratagems[0].stratagem_kind = 3u;
        CopyFixedUtf8(m.stratagems[0].name_zh, "飞鹰500kg炸弹");

        m.stratagems[1].valid              = true;
        m.stratagems[1].is_ready           = false;
        m.stratagems[1].cooldown_remaining = 42.0f;
        m.stratagems[1].cooldown_total     = 120.0f;
        m.stratagems[1].stratagem_kind     = 22u;
        CopyFixedUtf8(m.stratagems[1].name_zh, "轨道激光炮");

        PlayerKillStats& ks = snap.kill_stats[i];
        ks                = PlayerKillStats{};
        ks.valid          = true;
        ks.slot_index     = i;
        ks.total_kills    = 248 - i * 37;
        ks.heavy_kills    = 19 - i * 4;
        ks.friendly_kills = (i == 2) ? 1 : 0;
        ks.deaths         = i;
    }

    PlayerKillStats& local_ks = snap.kill_stats[0];
    CopyFixedUtf8(local_ks.top_heavies[0].name_zh, "吐酸泰坦");
    local_ks.top_heavies[0].count    = 5;
    local_ks.top_heavies[0].is_heavy = true;
    CopyFixedUtf8(local_ks.top_heavies[1].name_zh, "巨兽级强袭虫");
    local_ks.top_heavies[1].count    = 8;
    local_ks.top_heavies[1].is_heavy = true;
    CopyFixedUtf8(local_ks.top_heavies[2].name_zh, "孢子强袭虫");
    local_ks.top_heavies[2].count    = 6;
    local_ks.top_heavies[2].is_heavy = true;

    snap.mvp_slot_index = 0;
    snap.kill_mvp_slot  = 0;
    snap.heavy_mvp_slot = 0;

    // 填充原版分隔线下方多列敌种击杀明细演示行
    struct MockBreakdownDef {
        std::uint64_t hash;
        bool          heavy;
        const char*   zh;
        const char*   en;
        std::int32_t  s0, s1, s2, s3;
    };
    static constexpr MockBreakdownDef kMockRows[4] = {
        {0x9E2E17F2CCCCAFDDULL, true,  "吐酸泰坦",     "Bile Titan",       5,  4,  2,  1},
        {0x3AFF5FD7D5450B99ULL, true,  "巨兽级强袭虫", "Charger Behemoth", 8,  6,  5,  3},
        {0x6B202392F4AB605EULL, true,  "孢子强袭虫",   "Spore Charger",    6,  5,  4,  3},
        {0xF79CD8BB654397DFULL, false, "阿尔法指挥官", "Alpha Commander",  24, 19, 15, 12},
    };
    snap.enemy_breakdown_count = 4;
    for (int r = 0; r < 4; ++r) {
        EnemyKillMatrixRow& row    = snap.enemy_breakdown[r];
        row                        = EnemyKillMatrixRow{};
        row.valid                  = true;
        row.is_heavy               = kMockRows[r].heavy;
        row.on_map                 = true;
        row.type_hash              = kMockRows[r].hash;
        row.slot_kills[0]          = kMockRows[r].s0;
        row.slot_kills[1]          = kMockRows[r].s1;
        row.slot_kills[2]          = kMockRows[r].s2;
        row.slot_kills[3]          = kMockRows[r].s3;
        row.total_kills            = kMockRows[r].s0 + kMockRows[r].s1 + kMockRows[r].s2 + kMockRows[r].s3;
        row.first_seen_mission_sec = 0.0f;
        CopyFixedUtf8(row.name_zh, kMockRows[r].zh);
        CopyFixedUtf8(row.name_en, kMockRows[r].en);
    }

    snap.threat_count          = 2;
    snap.closest_threat_m      = 22.5f;
    snap.threats[0].type_hash  = 0x9E2E17F2CCCCAFDDULL;
    snap.threats[0].tier       = ThreatTier_Apex;
    snap.threats[0].distance_m = 22.5f;
    snap.threats[0].hp         = 4200.0f;
    snap.threats[0].hp_max     = 6000.0f;
    snap.threats[0].on_screen  = true;
    snap.threats[0].screen_x   = 1180.0f;
    snap.threats[0].screen_y   = 410.0f;
    CopyFixedUtf8(snap.threats[0].name_zh, "吐酸泰坦");

    snap.threats[1].type_hash    = 0x3AFF5FD7D5450B99ULL;
    snap.threats[1].tier         = ThreatTier_Heavy;
    snap.threats[1].distance_m   = 16.8f;
    snap.threats[1].hp           = 1600.0f;
    snap.threats[1].hp_max       = 1800.0f;
    snap.threats[1].on_screen    = false;
    snap.threats[1].world_pos[0] = -12.0f;
    snap.threats[1].world_pos[1] = 0.0f;
    snap.threats[1].world_pos[2] = -11.0f;
    CopyFixedUtf8(snap.threats[1].name_zh, "巨兽级强袭虫");

    snap.empty_weapon_count           = 1;
    snap.empty_weapons[0].unit_ref    = 0ULL;
    snap.empty_weapons[0].item_hash   = 0x443110BD9FC09E0AULL;
    snap.empty_weapons[0].distance_m  = 14.2f;
    snap.empty_weapons[0].on_screen   = true;
    snap.empty_weapons[0].screen_x    = 0.40f;
    snap.empty_weapons[0].screen_y    = 0.61f;
    CopyFixedUtf8(snap.empty_weapons[0].name_zh, "EAT-17 一次性反坦克武器");
}

// 将 9 个一次性自复位功能自检开关全部归零（用于热重载保存/恢复防残留）
void ClearOneShotTestSwitchesInSettings(Settings& s) noexcept {
    s.master.test_all_modules     = false;
    s.supply.test_trigger         = false;
    s.proximity.test_alarm        = false;
    s.proximity.test_boss_alarm   = false;
    s.kill.heavy_notice_test      = false;
    s.kill.test_mvp_and_breakdown = false;
    s.eagle.test_trigger          = false;
    s.empty.test_marker           = false;
    s.qscan.test_overlay          = false;
}

// 步骤 A：在 OnFrameTick 最前面检测并消费全部 9 个自复位测试开关，立刻清零并回写宿主
[[nodiscard]] bool ConsumeAndResetTestSwitches(
    Settings& cfg_mut,
    const WorldHudFrameSnapshot& snap) noexcept {
    const bool trig_all         = cfg_mut.master.test_all_modules;
    const bool trig_prox_norm   = cfg_mut.proximity.test_alarm;
    const bool trig_prox_boss   = cfg_mut.proximity.test_boss_alarm;
    const bool trig_heavy_not   = cfg_mut.kill.heavy_notice_test;
    const bool trig_kill_demo   = cfg_mut.kill.test_mvp_and_breakdown;
    const bool trig_eagle_check = cfg_mut.eagle.test_trigger;
    const bool trig_empty_demo  = cfg_mut.empty.test_marker;
    const bool trig_qscan_demo  = cfg_mut.qscan.test_overlay;
    const bool trig_supply_chk  = cfg_mut.supply.test_trigger;

    const bool any_reset =
        trig_all || trig_prox_norm || trig_prox_boss ||
        trig_heavy_not || trig_kill_demo || trig_eagle_check ||
        trig_empty_demo || trig_qscan_demo || trig_supply_chk;
    if (!any_reset) {
        return false;
    }

    // 无论当前阶段、菜单状态或总开关状态如何，立即将 9 个自复位开关归零，杜绝卡在 true
    ClearOneShotTestSwitchesInSettings(cfg_mut);
    config::SyncDerivedFields(cfg_mut);
    config::SyncSettingsToHost(g_host, cfg_mut);
    config::PublishPresentSettings(cfg_mut);

    if (!cfg_mut.master.enabled) {
        return true;
    }

    auto bump_seq = [](std::uint32_t& seq) noexcept {
        ++seq;
        if (seq == 0u) {
            seq = 1u;
        }
    };

    auto push_test_toast = [&](std::uint8_t kind, const char* detail) noexcept {
        bump_seq(g_logic.test_toast_seq);
        g_logic.test_toast_kind = kind;
        CopyFixedUtf8(g_logic.test_toast_detail, detail);
        g_logic.test_toast_wall_sec     = 10.0f;
        g_logic.test_toast_abs_wall_sec = 30.0f;
    };

    // 1. 01 声音：普通重型靠近警报音试听 + 实时探测吐司
    if (trig_prox_norm) {
#if IF_HAS_TACTICAL_ACTIONS
        g_tactical_actions.PlayTestProximitySound(false, cfg_mut);
#endif
        char detail[96]{};
        if (snap.threat_count > 0 && std::isfinite(snap.closest_threat_m) && snap.closest_threat_m < 9000.0f) {
            std::snprintf(
                detail, sizeof(detail),
                "重型探测=%d | 最近=%.1fm | 阈=%.0fm",
                static_cast<int>(snap.threat_count),
                static_cast<double>(snap.closest_threat_m),
                static_cast<double>(cfg_mut.proximity.alert_distance_m));
        } else {
            std::snprintf(
                detail, sizeof(detail),
                "重型探测=0 | 最近=-- | 阈=%.0fm",
                static_cast<double>(cfg_mut.proximity.alert_distance_m));
        }
        push_test_toast(1u, detail);
    }

    // 2. 01 声音：巨型 Boss 专属警报音试听 + 实时阈值吐司
    if (trig_prox_boss) {
#if IF_HAS_TACTICAL_ACTIONS
        g_tactical_actions.PlayTestProximitySound(true, cfg_mut);
#endif
        char detail[96]{};
        std::snprintf(
            detail, sizeof(detail),
            "Boss警报音测试 | 阈值=%.0fm | 当前重型=%d",
            static_cast<double>(cfg_mut.proximity.boss_distance_m),
            static_cast<int>(snap.threat_count));
        push_test_toast(2u, detail);
    }

    // 3. 02 击杀：重甲 10 杀里程碑卡片测试 + 提示音
    if (trig_heavy_not) {
        bump_seq(g_logic.heavy_notice_test_seq);
        g_logic.test_toast_wall_sec     = 10.0f;
        g_logic.test_toast_abs_wall_sec = 30.0f;
#if IF_HAS_TACTICAL_ACTIONS
        if (!trig_all) {
            g_tactical_actions.PlayTestHeavyNoticeChime(cfg_mut);
        }
#endif
    }

    // 4. 02 击杀：演示击杀明细与双 MVP（可见后 10s，绝对上限 30s）
    if (trig_kill_demo) {
        g_logic.kill_demo_remaining_sec = 10.0f;
        g_logic.kill_demo_wall_sec      = 30.0f;
#if IF_HAS_TACTICAL_ACTIONS
        if (!trig_all) {
            g_tactical_actions.PlayTestReadySnap(cfg_mut);
        }
#endif
    }

    // 5. 03 飞鹰：状态与提示自检（严禁发送任何模拟按键）
    if (trig_eagle_check) {
        char detail[96]{};
        std::snprintf(
            detail, sizeof(detail),
            "半径内敌人=%d/%d | 安全半径=%.0fm | %s",
            static_cast<int>(snap.nearby_alive_enemy_count),
            static_cast<int>(cfg_mut.eagle.enemy_limit),
            static_cast<double>(cfg_mut.eagle.safe_radius_m),
            snap.eagle_rearm_suggested ? "建议重装" : "正常待命");
        push_test_toast(3u, detail);
#if IF_HAS_TACTICAL_ACTIONS
        if (!trig_all) {
            g_tactical_actions.PlayTestReadySnap(cfg_mut);
        }
#endif
    }

    // 6. 04 地图：演示空弹武器雷达标记（可见后 8s，绝对上限 30s）
    if (trig_empty_demo) {
        g_logic.empty_demo_remaining_sec = 8.0f;
        g_logic.empty_demo_wall_sec      = 30.0f;
#if IF_HAS_TACTICAL_ACTIONS
        if (!trig_all) {
            g_tactical_actions.PlayTestReadySnap(cfg_mut);
        }
#endif
    }

    // 7. 05 队友：演示 QScan 屏幕敌人标签（可见后 8s，绝对上限 30s）
    if (trig_qscan_demo) {
        g_logic.qscan_demo_remaining_sec = 8.0f;
        g_logic.qscan_demo_wall_sec      = 30.0f;
#if IF_HAS_TACTICAL_ACTIONS
        if (!trig_all) {
            g_tactical_actions.PlayTestReadySnap(cfg_mut);
        }
#endif
    }

    // 8. 06 补给：智能补给包实时资源自检（严禁发送 5 键）
    if (trig_supply_chk) {
        const SquadMemberSnapshot* local_m = nullptr;
        for (const auto& m : snap.squad) {
            if (m.valid && m.is_local) {
                local_m = &m;
                break;
            }
        }
        char detail[96]{};
        if (local_m != nullptr) {
            if (local_m->backpack.valid) {
                std::snprintf(
                    detail, sizeof(detail),
                    "针剂=%d/%d | 手雷=%d/%d | 背包=%d/%d",
                    static_cast<int>(local_m->stims),
                    static_cast<int>(local_m->stims_max),
                    static_cast<int>(local_m->grenades),
                    static_cast<int>(local_m->grenades_max),
                    static_cast<int>(local_m->backpack.charges_current),
                    static_cast<int>(local_m->backpack.charges_max));
            } else {
                std::snprintf(
                    detail, sizeof(detail),
                    "针剂=%d/%d | 手雷=%d/%d | 背包=无",
                    static_cast<int>(local_m->stims),
                    static_cast<int>(local_m->stims_max),
                    static_cast<int>(local_m->grenades),
                    static_cast<int>(local_m->grenades_max));
            }
        } else {
            CopyFixedUtf8(detail, "当前不在战场 | 等待部署后实时采样");
        }
        push_test_toast(4u, detail);
#if IF_HAS_TACTICAL_ACTIONS
        if (!trig_all) {
            g_tactical_actions.PlayTestReadySnap(cfg_mut);
        }
#endif
    }

    // 9. 00 总控：一键激活全部模块视觉演示与诊断摘要吐司（仅播放 1 次重甲提示音防叠音）
    if (trig_all) {
        bump_seq(g_logic.heavy_notice_test_seq);
        g_logic.kill_demo_remaining_sec  = 10.0f;
        g_logic.kill_demo_wall_sec       = 30.0f;
        g_logic.empty_demo_remaining_sec = 8.0f;
        g_logic.empty_demo_wall_sec      = 30.0f;
        g_logic.qscan_demo_remaining_sec = 8.0f;
        g_logic.qscan_demo_wall_sec      = 30.0f;

        char detail[96]{};
#if IF_HAS_WORLD_ENEMIES_READER
        const auto diag = g_enemies_reader.GetDiagnostics();
        std::snprintf(
            detail, sizeof(detail),
            "活跃扫描=%u | 存活敌=%u | 敌种行=%u | 全演示已激活",
            static_cast<unsigned>(diag.last_health_active),
            static_cast<unsigned>(diag.last_classified_alive),
            static_cast<unsigned>(diag.breakdown_rows));
#else
        CopyFixedUtf8(detail, "重甲播报/击杀明细/空弹/QScan 全演示已激活");
#endif
        push_test_toast(5u, detail);
#if IF_HAS_TACTICAL_ACTIONS
        g_tactical_actions.PlayTestHeavyNoticeChime(cfg_mut);
#endif
    }

    return true;
}

// 在发布副本上叠加激活中的演示数据与测试序列号（绝不污染 g_logic.working_snapshot 真实采集状态）
void ApplyActiveTestDemosToSnapshot(
    WorldHudFrameSnapshot& publish_snap,
    const Settings& raw_cfg,
    float dt_f) noexcept {
    // 仅在关闭 ESC/F10 菜单或按住 Tab 透视期间扣减演示可见时长；30s 绝对墙钟始终递减防残留
    const bool allow_demo_countdown = !publish_snap.in_pause_or_mod_menu || publish_snap.tab_held;

    auto step_demo_timer = [&](float& rem_sec, float& wall_sec) noexcept {
        if (wall_sec > 0.0f) {
            wall_sec = std::max(0.0f, wall_sec - dt_f);
            if (wall_sec <= 0.0f) {
                rem_sec = 0.0f;
            }
        }
        if (rem_sec > 0.0f && allow_demo_countdown) {
            rem_sec = std::max(0.0f, rem_sec - dt_f);
            if (rem_sec <= 0.0f) {
                wall_sec = 0.0f;
            }
        }
    };

    step_demo_timer(g_logic.kill_demo_remaining_sec,  g_logic.kill_demo_wall_sec);
    step_demo_timer(g_logic.empty_demo_remaining_sec, g_logic.empty_demo_wall_sec);
    step_demo_timer(g_logic.qscan_demo_remaining_sec, g_logic.qscan_demo_wall_sec);
    step_demo_timer(g_logic.test_toast_wall_sec,      g_logic.test_toast_abs_wall_sec);

    // 只要总开关开启，始终把测试序列号与吐司详情写入发布副本（即使 kill.enabled == false）
    publish_snap.heavy_notice_test_seq = g_logic.heavy_notice_test_seq;
    publish_snap.test_toast_seq        = g_logic.test_toast_seq;
    publish_snap.test_toast_kind       = g_logic.test_toast_kind;
    std::memcpy(publish_snap.test_toast_detail, g_logic.test_toast_detail, sizeof(publish_snap.test_toast_detail));

    // A. 四人演示模式：仅覆盖临时发布副本，绝不污染 working_snapshot 也不重置 WorldEnemiesReader，关闭即秒回真实战斗数据
    if (raw_cfg.squad.preview_mock_data) {
        const GamePhase              saved_phase = publish_snap.phase;
        const bool                   saved_menu  = publish_snap.in_pause_or_mod_menu;
        const bool                   saved_ctrl  = publish_snap.ctrl_held;
        const bool                   saved_tab   = publish_snap.tab_held;
        const bool                   saved_hide  = publish_snap.kill_hud_hidden_by_key;
        const NativeMinimapViewState saved_mm    = publish_snap.minimap_view;

        g_logic.preview_mock_time_sec += dt_f;
        if (g_logic.preview_mock_time_sec > 3600.0f) {
            g_logic.preview_mock_time_sec = std::fmod(g_logic.preview_mock_time_sec, 3600.0f);
        }
        publish_snap.mission_time_sec = g_logic.preview_mock_time_sec;
        PopulatePreviewMockSnapshot(publish_snap, 0.0);

        if (saved_phase == GamePhase::ShipBridge ||
            saved_phase == GamePhase::InMission ||
            saved_phase == GamePhase::PostMissionMvp) {
            publish_snap.phase = saved_phase;
        }
        publish_snap.in_pause_or_mod_menu   = saved_menu;
        publish_snap.ctrl_held              = saved_ctrl;
        publish_snap.tab_held               = saved_tab;
        publish_snap.kill_hud_hidden_by_key = saved_hide;
        publish_snap.minimap_view           = saved_mm;
        publish_snap.heavy_notice_test_seq  = g_logic.heavy_notice_test_seq;
        publish_snap.test_toast_seq         = g_logic.test_toast_seq;
        publish_snap.test_toast_kind        = g_logic.test_toast_kind;
        std::memcpy(publish_snap.test_toast_detail, g_logic.test_toast_detail, sizeof(publish_snap.test_toast_detail));
    } else if (g_logic.kill_demo_remaining_sec > 0.0f) {
        // B. 击杀明细与双 MVP 演示：有真人队伍时保留昵称仅补清晰演示数据，无真人队伍时填充 P1~P4 双 MVP 演示
        publish_snap.kill_hud_hidden_by_key = false;
        if (publish_snap.phase == GamePhase::Unknown) {
            publish_snap.phase = GamePhase::ShipBridge;
        }

        std::int32_t valid_players = 0;
        std::int32_t active_slots[kMaxSquadMembers]{};
        for (std::int32_t i = 0; i < static_cast<std::int32_t>(kMaxSquadMembers); ++i) {
            if (publish_snap.squad[i].valid) {
                active_slots[valid_players++] = std::clamp(publish_snap.squad[i].slot_index, 0, 3);
            }
        }

        if (valid_players == 0) {
            static constexpr const char* kKillDemoNames[4] = {
                "冰羽绫纱 [演示P1]",
                "白玉支援 [演示P2]",
                "民主重火 [演示P3]",
                "自由突击 [演示P4]",
            };
            static constexpr std::int32_t kDemoTot[4]   = {186, 142, 115, 94};
            static constexpr std::int32_t kDemoHeavy[4] = {14,  18,  9,   6};
            static constexpr std::int32_t kDemoFf[4]    = {0,   0,   1,   0};
            static constexpr std::int32_t kDemoDead[4]  = {1,   0,   2,   1};

            publish_snap.squad_count = 4;
            for (std::int32_t i = 0; i < 4; ++i) {
                SquadMemberSnapshot& m = publish_snap.squad[i];
                m            = SquadMemberSnapshot{};
                m.valid      = true;
                m.is_local   = (i == 0);
                m.is_alive   = true;
                m.slot_index = i;
                m.hp         = 125.0f;
                m.hp_max     = 125.0f;
                CopyFixedUtf8(m.name_utf8, kKillDemoNames[i]);

                PlayerKillStats& ks = publish_snap.kill_stats[i];
                ks                = PlayerKillStats{};
                ks.valid          = true;
                ks.slot_index     = i;
                ks.total_kills    = kDemoTot[i];
                ks.heavy_kills    = kDemoHeavy[i];
                ks.friendly_kills = kDemoFf[i];
                ks.deaths         = kDemoDead[i];
            }
            publish_snap.kill_mvp_slot  = 0;
            publish_snap.heavy_mvp_slot = 1;
            publish_snap.mvp_slot_index = 0;
        } else {
            static constexpr std::int32_t kLiveFallbackTot[4]   = {186, 124, 96, 74};
            static constexpr std::int32_t kLiveFallbackHeavy[4] = {18,  9,   8,  5};
            std::int32_t idx = 0;
            for (std::int32_t i = 0; i < static_cast<std::int32_t>(kMaxSquadMembers); ++i) {
                if (!publish_snap.squad[i].valid) continue;
                PlayerKillStats& ks = publish_snap.kill_stats[i];
                ks.valid            = true;
                ks.slot_index       = std::clamp(publish_snap.squad[i].slot_index, 0, 3);
                if (ks.total_kills <= 0 && ks.heavy_kills <= 0) {
                    ks.total_kills = kLiveFallbackTot[idx % 4];
                    ks.heavy_kills = kLiveFallbackHeavy[idx % 4];
                }
                ++idx;
            }
            if (valid_players == 1) {
                // 单人舰桥/单人局演示：保留本地玩家真人昵称与统计，仅在临时发布副本补齐 1 名演示队友以触发双列 BEST MVP 徽章与结算横幅
                const std::int32_t solo_slot = active_slots[0];
                const std::int32_t demo_slot = (solo_slot == 0) ? 1 : 0;
                for (std::int32_t i = 0; i < static_cast<std::int32_t>(kMaxSquadMembers); ++i) {
                    if (publish_snap.squad[i].valid) continue;
                    SquadMemberSnapshot& dm = publish_snap.squad[i];
                    dm            = SquadMemberSnapshot{};
                    dm.valid      = true;
                    dm.is_local   = false;
                    dm.is_alive   = true;
                    dm.slot_index = demo_slot;
                    dm.hp         = 125.0f;
                    dm.hp_max     = 125.0f;
                    CopyFixedUtf8(dm.name_utf8, "白玉支援 [演示队友]");

                    PlayerKillStats& dks = publish_snap.kill_stats[i];
                    dks                = PlayerKillStats{};
                    dks.valid          = true;
                    dks.slot_index     = demo_slot;
                    dks.total_kills    = 124;
                    dks.heavy_kills    = 9;
                    dks.friendly_kills = 0;
                    dks.deaths         = 1;
                    publish_snap.squad_count = std::max(publish_snap.squad_count, std::int32_t{2});
                    break;
                }
                publish_snap.kill_mvp_slot  = solo_slot;
                publish_snap.heavy_mvp_slot = solo_slot;
                publish_snap.mvp_slot_index = solo_slot;
            } else if (valid_players >= 2) {
                if (publish_snap.kill_mvp_slot < 0 && publish_snap.heavy_mvp_slot < 0) {
                    publish_snap.kill_mvp_slot  = active_slots[0];
                    publish_snap.heavy_mvp_slot = active_slots[1];
                }
                if (publish_snap.mvp_slot_index < 0) {
                    publish_snap.mvp_slot_index = (publish_snap.kill_mvp_slot >= 0)
                                                      ? publish_snap.kill_mvp_slot
                                                      : active_slots[0];
                }
            }
        }

        // 同步驱动顶部 10 秒 MVP 嘉奖横幅可见倒计时（绝不覆盖已有真实结算倒计时）
        if (publish_snap.mvp_show_remaining_sec <= 0.0f) {
            publish_snap.mvp_show_remaining_sec = g_logic.kill_demo_remaining_sec;
        }

        // 注入 5 种代表性敌种击杀明细行（喷吐泰坦、强袭虫、穿刺虫、猎手、武斗虫）
        struct KillDemoEnemyRowDef {
            std::uint64_t hash;
            bool          is_heavy;
            const char*   zh;
            const char*   en;
            std::int32_t  kills[4];
        };
        static constexpr KillDemoEnemyRowDef kKillDemoRows[5] = {
            {0x9E2E17F2CCCCAFDDULL, true,  "喷吐泰坦", "Bile Titan", {4,  5,  2,  1}},
            {0x1A7FCDFF98C664B0ULL, true,  "强袭虫",   "Charger",    {6,  8,  4,  3}},
            {0xDCF8E74212FBEE3BULL, true,  "穿刺虫",   "Impaler",    {4,  5,  3,  2}},
            {0xD9511E9F6BD62E3FULL, false, "猎手",     "Hunter",     {68, 46, 39, 31}},
            {0xEACEE39FA017B495ULL, false, "武斗虫",   "Warrior",    {42, 34, 28, 22}},
        };

        publish_snap.enemy_breakdown_count = 5;
        for (int r = 0; r < 5; ++r) {
            EnemyKillMatrixRow& row    = publish_snap.enemy_breakdown[r];
            row                        = EnemyKillMatrixRow{};
            row.valid                  = true;
            row.is_heavy               = kKillDemoRows[r].is_heavy;
            row.on_map                 = true;
            row.type_hash              = kKillDemoRows[r].hash;
            row.first_seen_mission_sec = publish_snap.mission_time_sec;
            std::int32_t sum_k         = 0;
            for (int s = 0; s < 4; ++s) {
                row.slot_kills[s] = kKillDemoRows[r].kills[s];
                sum_k += kKillDemoRows[r].kills[s];
            }
            row.total_kills = sum_k;
            CopyFixedUtf8(row.name_zh, kKillDemoRows[r].zh);
            CopyFixedUtf8(row.name_en, kKillDemoRows[r].en);
        }
    }

    // C. 空弹装备雷达标记演示（归一化 [0..1] 屏幕坐标，兼容任意分辨率）
    if (g_logic.empty_demo_remaining_sec > 0.0f) {
        if (publish_snap.phase == GamePhase::Unknown) {
            publish_snap.phase = GamePhase::ShipBridge;
        }
        if (publish_snap.empty_weapon_count == 0) {
            publish_snap.empty_weapon_count = 2;

            EmptySupportWeaponItem& ew0 = publish_snap.empty_weapons[0];
            ew0             = EmptySupportWeaponItem{};
            ew0.unit_ref    = 0ULL;
            ew0.item_hash   = (0x9F80D67AULL << 32u) | 0x12A7E40FULL;
            ew0.on_screen   = true;
            ew0.screen_x    = 0.38f;
            ew0.screen_y    = 0.64f;
            ew0.distance_m  = 11.5f;
            ew0.is_backpack = false;
            ew0.is_teammate = false;
            CopyFixedUtf8(ew0.name_zh, "GR-8 无后坐力炮 [演示]");

            EmptySupportWeaponItem& ew1 = publish_snap.empty_weapons[1];
            ew1             = EmptySupportWeaponItem{};
            ew1.unit_ref    = 0ULL;
            ew1.item_hash   = 0ULL;
            ew1.on_screen   = true;
            ew1.screen_x    = 0.62f;
            ew1.screen_y    = 0.56f;
            ew1.distance_m  = 14.0f;
            ew1.is_backpack = true;
            ew1.is_teammate = false;
            CopyFixedUtf8(ew1.name_zh, "B-1 补给背包 [演示]");
        }
    }

    // D. QScan 屏幕敌人标签演示（归一化 [0..1] 坐标，跳过相机投影门控）
    if (g_logic.qscan_demo_remaining_sec > 0.0f) {
        if (publish_snap.phase == GamePhase::Unknown) {
            publish_snap.phase = GamePhase::ShipBridge;
        }
        if (publish_snap.qscan_count == 0) {
            publish_snap.qscan_active = true;
            publish_snap.qscan_count  = 3;

            struct QScanDemoDef {
                std::uint64_t hash;
                bool          is_heavy;
                std::uint8_t  tier;
                float         sx;
                float         sy;
                float         dist_m;
                float         hp;
                float         hp_max;
                const char*   zh;
                const char*   en;
            };
            static constexpr QScanDemoDef kQScanDemo[3] = {
                {0x1A7FCDFF98C664B0ULL, true,  ThreatTier_Heavy, 0.35f, 0.36f, 26.0f, 1650.0f, 2400.0f, "强袭虫",   "Charger"},
                {0x9E2E17F2CCCCAFDDULL, true,  ThreatTier_Apex,  0.50f, 0.30f, 42.0f, 4200.0f, 6000.0f, "吐酸泰坦", "Bile Titan"},
                {0xD9511E9F6BD62E3FULL, false, ThreatTier_Light, 0.65f, 0.40f, 18.0f,  120.0f,  175.0f, "猎手",     "Hunter"},
            };

            for (int q = 0; q < 3; ++q) {
                QScanTargetItem& qt = publish_snap.qscan_targets[q];
                qt            = QScanTargetItem{};
                qt.valid      = true;
                qt.is_heavy   = kQScanDemo[q].is_heavy;
                qt.on_screen  = true;
                qt.tier       = kQScanDemo[q].tier;
                qt.is_demo    = true;
                qt.entity_id  = 0u;
                qt.unit_ref   = 0ULL;
                qt.type_hash  = kQScanDemo[q].hash;
                qt.screen_x   = kQScanDemo[q].sx;
                qt.screen_y   = kQScanDemo[q].sy;
                qt.distance_m = kQScanDemo[q].dist_m;
                qt.hp         = kQScanDemo[q].hp;
                qt.hp_max     = kQScanDemo[q].hp_max;
                CopyFixedUtf8(qt.name_zh, kQScanDemo[q].zh);
                CopyFixedUtf8(qt.name_en, kQScanDemo[q].en);
            }
        }
    }
}

// 统一帧发布出口：所有非停机路径均经由本函数叠加演示/测试字段后直接写入三缓冲 BackBuffer 并同步原子探针；
// 在舰桥低功耗态或空世界无状态字段变化时最多每 15 帧同步一次 28KB 副本，任何阶段/菜单/Tab/演示/配置变动零延迟直发
void FinalizeAndPublishFrame(
    const WorldHudFrameSnapshot& raw_snap,
    const Settings& raw_cfg,
    float dt_f,
    bool transient_active,
    bool allow_idle_throttle = false) noexcept {
    const bool any_demo_timer_live =
        (g_logic.kill_demo_remaining_sec > 0.0f) || (g_logic.kill_demo_wall_sec > 0.0f) ||
        (g_logic.empty_demo_remaining_sec > 0.0f) || (g_logic.empty_demo_wall_sec > 0.0f) ||
        (g_logic.qscan_demo_remaining_sec > 0.0f) || (g_logic.qscan_demo_wall_sec > 0.0f) ||
        (g_logic.test_toast_wall_sec > 0.0f) || (g_logic.test_toast_abs_wall_sec > 0.0f);
    const bool raw_mvp_active =
        !raw_snap.mvp_window_expired &&
        std::isfinite(raw_snap.mvp_show_remaining_sec) &&
        (raw_snap.mvp_show_remaining_sec > 0.0f);
    const std::uint64_t cur_cfg_rev = config::GetPresentSettingsRevision();

    if (allow_idle_throttle &&
        !any_demo_timer_live &&
        !raw_cfg.squad.preview_mock_data &&
        !raw_mvp_active &&
        !transient_active &&
        !(raw_snap.in_pause_or_mod_menu && raw_snap.tab_held)) {
        const auto& prev = g_logic.last_publish_digest;
        const bool state_unchanged =
            prev.valid &&
            (prev.world_ptr == raw_snap.world_ptr) &&
            (prev.phase == raw_snap.phase) &&
            (prev.in_pause_or_mod_menu == raw_snap.in_pause_or_mod_menu) &&
            (prev.tab_held == raw_snap.tab_held) &&
            (prev.ctrl_held == raw_snap.ctrl_held) &&
            (prev.kill_hud_hidden_by_key == raw_snap.kill_hud_hidden_by_key) &&
            !prev.transient_active &&
            !prev.mvp_active &&
            (prev.mvp_window_expired == raw_snap.mvp_window_expired) &&
            !prev.test_demo_active &&
            (prev.demo_mask == 0u) &&
            !prev.preview_mock_data &&
            (prev.hide_in_bridge == raw_cfg.master.hide_in_bridge) &&
            (prev.squad_count == raw_snap.squad_count) &&
            (prev.heavy_notice_test_seq == g_logic.heavy_notice_test_seq) &&
            (prev.test_toast_seq == g_logic.test_toast_seq) &&
            (prev.test_toast_kind == g_logic.test_toast_kind) &&
            (prev.settings_rev == cur_cfg_rev);
        if (state_unchanged && g_logic.last_publish_digest.skipped_frames < kIdlePublishMaxSkipFrames) {
            ++g_logic.last_publish_digest.skipped_frames;
            g_atomic_phase.store(static_cast<std::uint8_t>(raw_snap.phase), std::memory_order_relaxed);
            g_atomic_transient_hud_active.store(false, std::memory_order_relaxed);
            g_atomic_mvp_banner_active.store(false, std::memory_order_relaxed);
            g_atomic_test_demo_mask.store(0u, std::memory_order_release);
            g_atomic_test_demo_active.store(false, std::memory_order_release);
            g_atomic_in_pause_or_menu.store(raw_snap.in_pause_or_mod_menu, std::memory_order_relaxed);
            g_atomic_tab_held.store(raw_snap.tab_held, std::memory_order_relaxed);
            g_logic.prev_phase = raw_snap.phase;
            return;
        }
    }

    // 直接写入三缓冲逻辑线程独占 BackBuffer，消除中间 28KB publish_scratch 二次拷贝
    WorldHudFrameSnapshot& publish_snap = g_triple_buffer.BackBuffer();
    publish_snap = raw_snap;
    ApplyActiveTestDemosToSnapshot(publish_snap, raw_cfg, dt_f);

    std::uint8_t demo_mask = 0u;
    if (g_logic.kill_demo_remaining_sec > 0.0f)  demo_mask |= kTestDemoBitKill;
    if (g_logic.empty_demo_remaining_sec > 0.0f) demo_mask |= kTestDemoBitEmpty;
    if (g_logic.qscan_demo_remaining_sec > 0.0f) demo_mask |= kTestDemoBitQScan;
    if (g_logic.test_toast_wall_sec > 0.0f)      demo_mask |= kTestDemoBitToast;
    const bool test_demo_active = (demo_mask != 0u);

    const bool mvp_active =
        !publish_snap.mvp_window_expired &&
        std::isfinite(publish_snap.mvp_show_remaining_sec) &&
        (publish_snap.mvp_show_remaining_sec > 0.0f);

    g_triple_buffer.Publish();

    const bool eff_transient = transient_active || (g_logic.test_toast_wall_sec > 0.0f);
    g_atomic_phase.store(static_cast<std::uint8_t>(publish_snap.phase), std::memory_order_relaxed);
    g_atomic_transient_hud_active.store(eff_transient, std::memory_order_relaxed);
    g_atomic_mvp_banner_active.store(mvp_active, std::memory_order_relaxed);
    // 严格先 release 写入 mask 再 release 写入 active，与渲染线程先 acquire 读 active 再 acquire 读 mask 配对
    g_atomic_test_demo_mask.store(demo_mask, std::memory_order_release);
    g_atomic_test_demo_active.store(test_demo_active, std::memory_order_release);
    g_atomic_in_pause_or_menu.store(publish_snap.in_pause_or_mod_menu, std::memory_order_relaxed);
    g_atomic_tab_held.store(publish_snap.tab_held, std::memory_order_relaxed);

    auto& digest                  = g_logic.last_publish_digest;
    digest.valid                  = true;
    digest.world_ptr              = raw_snap.world_ptr;
    digest.phase                  = raw_snap.phase;
    digest.in_pause_or_mod_menu   = raw_snap.in_pause_or_mod_menu;
    digest.tab_held               = raw_snap.tab_held;
    digest.ctrl_held              = raw_snap.ctrl_held;
    digest.kill_hud_hidden_by_key = raw_snap.kill_hud_hidden_by_key;
    digest.transient_active       = eff_transient;
    digest.mvp_active             = mvp_active;
    digest.mvp_window_expired     = publish_snap.mvp_window_expired;
    digest.test_demo_active       = test_demo_active;
    digest.demo_mask              = demo_mask;
    digest.preview_mock_data      = raw_cfg.squad.preview_mock_data;
    digest.hide_in_bridge         = raw_cfg.master.hide_in_bridge;
    digest.squad_count            = raw_snap.squad_count;
    digest.heavy_notice_test_seq  = g_logic.heavy_notice_test_seq;
    digest.test_toast_seq         = g_logic.test_toast_seq;
    digest.test_toast_kind        = g_logic.test_toast_kind;
    digest.settings_rev           = cur_cfg_rev;
    digest.skipped_frames         = 0u;

    g_logic.prev_phase = raw_snap.phase;
}

void LogFirstLogicSehFault(std::uint32_t bit, const char* tag) noexcept {
    if ((g_logic.seh_fault_logged_mask & bit) != 0u) return;
    g_logic.seh_fault_logged_mask |= bit;
    if (g_host && g_host->LogFmt) {
        g_host->LogFmt(
            HOST_LOG_WARN,
            kPluginId,
            "[冰羽绫纱][子模块异常隔离] %s 捕获 SEH 异常并已隔离，主链路保持运行。",
            tag ? tag : "Unknown");
    }
}

void ResetWorldStateInSubmodules(bool reset_reader_caches, std::uint64_t min_valid_seq = 0u) noexcept {
    g_draw_feedback_channel.Clear(min_valid_seq);
#if IF_HAS_TACTICAL_ACTIONS
    if (!safe_mem::SafeInvokeVoid([&]() noexcept {
            if constexpr (requires { g_tactical_actions.ResetWorldState(); }) {
                g_tactical_actions.ResetWorldState();
            }
        }, "Icefeather_ResetWorldTactical")) {
        LogFirstLogicSehFault(1u << 5, "TacticalActions::ResetWorldState");
    }
#endif
    if (reset_reader_caches) {
#if IF_HAS_SQUAD_READER
        (void)safe_mem::SafeInvokeVoid([&]() noexcept {
            if constexpr (requires { g_squad_reader.ResetTransientCache(); }) {
                g_squad_reader.ResetTransientCache();
            }
        }, "Icefeather_ResetWorldSquad");
#endif
#if IF_HAS_EQUIPMENT_READER
        (void)safe_mem::SafeInvokeVoid([&]() noexcept {
            if constexpr (requires { g_equipment_reader.ResetCache(); }) {
                g_equipment_reader.ResetCache();
            }
        }, "Icefeather_ResetWorldEquip");
#endif
    }
}

// ============================================================================
// 5. C++20 编译期自适应子模块调用桥接层（零虚函数开销）
// ============================================================================
#if IF_HAS_SQUAD_READER
template <typename ReaderT>
void InvokeSquadReader(ReaderT& reader, WorldHudFrameSnapshot& snap, const Settings& cfg, double dt) noexcept {
    if constexpr (requires { reader.Read(snap, cfg, static_cast<float>(dt)); }) {
        (void)reader.Read(snap, cfg, static_cast<float>(dt));
    } else if constexpr (requires { reader.Read(snap, cfg); }) {
        (void)reader.Read(snap, cfg);
    } else if constexpr (requires { reader.Read(snap); }) {
        (void)reader.Read(snap);
    } else if constexpr (requires { reader.Update(snap, cfg, static_cast<float>(dt)); }) {
        (void)reader.Update(snap, cfg, static_cast<float>(dt));
    } else if constexpr (requires { reader.Update(snap, cfg); }) {
        (void)reader.Update(snap, cfg);
    } else if constexpr (requires { reader.Update(snap); }) {
        (void)reader.Update(snap);
    }
}
#endif

#if IF_HAS_EQUIPMENT_READER
template <typename ReaderT>
bool InvokeReadNativeMinimapView(
    ReaderT& reader,
    NativeMinimapViewState& out_view,
    float viewport_w,
    float viewport_h) noexcept {
    if constexpr (requires { reader.ReadNativeMinimapView(out_view, viewport_w, viewport_h); }) {
        return static_cast<bool>(reader.ReadNativeMinimapView(out_view, viewport_w, viewport_h));
    } else if constexpr (requires { ReaderT::ReadNativeMinimapView(out_view, viewport_w, viewport_h); }) {
        return static_cast<bool>(ReaderT::ReadNativeMinimapView(out_view, viewport_w, viewport_h));
    } else if constexpr (requires { reader.ReadNativeMinimapView(out_view); }) {
        out_view.view_w = viewport_w;
        out_view.view_h = viewport_h;
        out_view.aspect = (viewport_h > 1.0f) ? (viewport_w / viewport_h) : 1.7777778f;
        return static_cast<bool>(reader.ReadNativeMinimapView(out_view));
    } else if constexpr (requires { ReaderT::ReadNativeMinimapView(out_view); }) {
        out_view.view_w = viewport_w;
        out_view.view_h = viewport_h;
        out_view.aspect = (viewport_h > 1.0f) ? (viewport_w / viewport_h) : 1.7777778f;
        return static_cast<bool>(ReaderT::ReadNativeMinimapView(out_view));
    } else {
        out_view        = NativeMinimapViewState{};
        out_view.view_w = viewport_w;
        out_view.view_h = viewport_h;
        out_view.aspect = (viewport_h > 1.0f) ? (viewport_w / viewport_h) : 1.7777778f;
        return false;
    }
}

template <typename ReaderT>
void InvokeEquipmentReader(
    ReaderT& reader,
    WorldHudFrameSnapshot& snap,
    const Settings& cfg,
    bool scan_empty_weapons,
    float viewport_w,
    float viewport_h) noexcept {
    if constexpr (requires { reader.Read(snap, cfg, scan_empty_weapons, viewport_w, viewport_h); }) {
        (void)reader.Read(snap, cfg, scan_empty_weapons, viewport_w, viewport_h);
    } else if constexpr (requires { reader.Read(snap, cfg, scan_empty_weapons); }) {
        (void)reader.Read(snap, cfg, scan_empty_weapons);
    } else if constexpr (requires { reader.Update(snap, cfg, scan_empty_weapons); }) {
        (void)reader.Update(snap, cfg, scan_empty_weapons);
    } else if constexpr (requires { reader.Read(snap, cfg); }) {
        (void)reader.Read(snap, cfg);
    } else if constexpr (requires { reader.Update(snap, cfg); }) {
        (void)reader.Update(snap, cfg);
    } else if constexpr (requires { reader.ReadEquipment(snap, cfg); }) {
        (void)reader.ReadEquipment(snap, cfg);
    } else if constexpr (requires { reader.Read(snap); }) {
        (void)reader.Read(snap);
    }
    if (scan_empty_weapons && !snap.empty_gear_scanned_by_reader) {
        if constexpr (requires { reader.ScanEmptySupportWeapons(snap, cfg); }) {
            (void)reader.ScanEmptySupportWeapons(snap, cfg);
        } else if constexpr (requires { ReaderT::ScanEmptySupportWeapons(snap, cfg); }) {
            (void)ReaderT::ScanEmptySupportWeapons(snap, cfg);
        } else if constexpr (requires { reader.ReadGroundEquipment(snap, cfg); }) {
            (void)reader.ReadGroundEquipment(snap, cfg);
        } else if constexpr (requires { ReaderT::ReadGroundEquipment(snap, cfg); }) {
            (void)ReaderT::ReadGroundEquipment(snap, cfg);
        } else if constexpr (requires { reader.ReadEmptyWeapons(snap, cfg); }) {
            (void)reader.ReadEmptyWeapons(snap, cfg);
        } else if constexpr (requires { ReaderT::ReadEmptyWeapons(snap, cfg); }) {
            (void)ReaderT::ReadEmptyWeapons(snap, cfg);
        }
    }
}
#endif

#if IF_HAS_WORLD_ENEMIES_READER
template <typename ReaderT>
[[nodiscard]] bool InvokeEnemiesReader(
    ReaderT& reader,
    WorldHudFrameSnapshot& snap,
    const Settings& cfg,
    bool update_kill_stats,
    double dt,
    float viewport_w,
    float viewport_h) noexcept {
    if constexpr (requires { reader.SetViewportHint(viewport_w, viewport_h); }) {
        if (std::isfinite(viewport_w) && std::isfinite(viewport_h) &&
            viewport_w > 1.0f && viewport_h > 1.0f) {
            reader.SetViewportHint(viewport_w, viewport_h);
        }
    }
    if constexpr (requires {
            { reader.ReadFrame(snap, cfg, static_cast<float>(dt), viewport_w, viewport_h, update_kill_stats) }
                -> std::convertible_to<bool>;
        }) {
        return static_cast<bool>(
            reader.ReadFrame(snap, cfg, static_cast<float>(dt), viewport_w, viewport_h, update_kill_stats));
    } else if constexpr (requires { reader.Read(snap, cfg, update_kill_stats, static_cast<float>(dt)); }) {
        reader.Read(snap, cfg, update_kill_stats, static_cast<float>(dt));
        return true;
    } else if constexpr (requires { reader.Read(snap, cfg, update_kill_stats); }) {
        reader.Read(snap, cfg, update_kill_stats);
        return true;
    } else if constexpr (requires { reader.Update(snap, cfg, update_kill_stats); }) {
        reader.Update(snap, cfg, update_kill_stats);
        return true;
    } else if constexpr (requires { reader.Read(snap, cfg); }) {
        reader.Read(snap, cfg);
        return true;
    } else if constexpr (requires { reader.Update(snap, cfg); }) {
        reader.Update(snap, cfg);
        return true;
    } else if constexpr (requires { reader.Read(snap); }) {
        reader.Read(snap);
        return true;
    }
    return false;
}
#endif

#if IF_HAS_TACTICAL_ACTIONS
template <typename ManagerT>
void InvokeTacticalActions(
    ManagerT& mgr,
    WorldHudFrameSnapshot& snap,
    const Settings& cfg,
    double dt) noexcept {
    if constexpr (requires { mgr.Tick(snap, cfg, static_cast<float>(dt)); }) {
        mgr.Tick(snap, cfg, static_cast<float>(dt));
    } else if constexpr (requires { mgr.Update(snap, cfg, static_cast<float>(dt)); }) {
        mgr.Update(snap, cfg, static_cast<float>(dt));
    } else if constexpr (requires { mgr.Process(snap, cfg, static_cast<float>(dt)); }) {
        mgr.Process(snap, cfg, static_cast<float>(dt));
    }
}

template <typename ManagerT>
[[nodiscard]] EagleRearmDiagnostics QueryEagleRearmDiagnostics(
    const ManagerT& mgr,
    const WorldHudFrameSnapshot& snap,
    const Settings& cfg,
    const SquadMemberSnapshot* local_m) noexcept {
    if constexpr (requires { mgr.GetLastEagleDiagnostics(); }) {
        return mgr.GetLastEagleDiagnostics();
    } else if constexpr (requires { mgr.GetLastEagleRearmDiagnostics(); }) {
        return mgr.GetLastEagleRearmDiagnostics();
    } else {
        EagleRearmDiagnostics fb{};
        fb.eagle_enabled   = cfg.master.enabled && cfg.master.mod_eagle && cfg.eagle.enabled;
        fb.phase_ok        = (snap.phase == GamePhase::InMission);
        fb.menu_ok         = !snap.in_pause_or_mod_menu;
        fb.suggested       = snap.eagle_rearm_suggested;
        fb.nearby_enemies  = snap.nearby_alive_enemy_count;
        fb.enemy_limit     = cfg.eagle.enemy_limit;
        fb.triggered_count = snap.eagle_rearm_triggered_count;
        if (local_m != nullptr && local_m->valid) {
            for (const auto& st : local_m->stratagems) {
                if (!st.valid) continue;
                ++fb.local_slot_count;
                if (st.stratagem_kind == 51u) {
                    fb.has_rearm_row = true;
                    if (!st.is_ready && st.cooldown_remaining > 0.0f) {
                        fb.rearm_cooling          = true;
                        fb.rearm_cooldown_rem_sec = st.cooldown_remaining;
                    }
                }
                if (st.is_eagle) {
                    ++fb.eagle_count;
                    if (st.charges_left >= 0) fb.total_uses += st.charges_left;
                    if (st.charges_max > 0)   fb.total_max  += st.charges_max;
                    if (st.stratagem_kind == 3u) {
                        fb.bomb_500kg_uses = st.charges_left;
                        fb.bomb_500kg_max  = st.charges_max;
                    }
                }
            }
        }
        fb.block_reason = fb.eagle_enabled ? (fb.phase_ok ? "ok" : "not_in_mission") : "disabled";
        fb.seq_state    = "idle";
        return fb;
    }
}

template <typename ManagerT>
[[nodiscard]] ProximityAudioDiagnostics QueryProximityAudioDiagnostics(
    const ManagerT& mgr,
    const Settings& cfg) noexcept {
    if constexpr (requires { mgr.GetLastProximityAudioDiagnostics(); }) {
        return mgr.GetLastProximityAudioDiagnostics();
    } else if constexpr (requires { mgr.GetLastProxAudioDiagnostics(); }) {
        return mgr.GetLastProxAudioDiagnostics();
    } else {
        ProximityAudioDiagnostics fb{};
        fb.boss_enabled = cfg.proximity.boss_sound_enabled;
        fb.vol_mode     = cfg.proximity.volume_mode;
        fb.vol_pct      = cfg.proximity.alarm_volume_pct;
        return fb;
    }
}

template <typename ManagerT>
void SafeStopAndShutdownTacticalActions(ManagerT& mgr) noexcept {
    if constexpr (requires { mgr.StopAllAudio(); }) {
        mgr.StopAllAudio();
    }
    if constexpr (requires { mgr.ReleaseAllScanKeysForTesting(); }) {
        for (int attempt = 0; attempt < 8; ++attempt) {
            if (mgr.ReleaseAllScanKeysForTesting()) {
                break;
            }
            ::SwitchToThread();
            ::Sleep(1);
        }
    }
    if constexpr (requires { mgr.Shutdown(); }) {
        mgr.Shutdown();
    } else if constexpr (requires { mgr.Reset(); }) {
        mgr.Reset();
    }
}
#endif

#if IF_HAS_VANILLA_HUD_HIDER
template <typename HiderT>
void SafeRestoreAllVanillaHud(HiderT& hider) noexcept {
    for (int attempt = 0; attempt < 6; ++attempt) {
        hider.RestoreAll();
        if (hider.GetHiddenWidgetCount() == 0u && !hider.IsMainContextOverrideActive()) {
            return;
        }
        ::SwitchToThread();
        ::Sleep(1);
    }
    if ((hider.GetHiddenWidgetCount() > 0u || hider.IsMainContextOverrideActive()) &&
        g_host && g_host->LogFmt) {
        g_host->LogFmt(
            HOST_LOG_WARN,
            kPluginId,
            "[冰羽绫纱][原版HUD还原告警] 多轮退避还原后仍有未完成条目 (hidden=%zu, main_ctx=%d)。",
            hider.GetHiddenWidgetCount(),
            hider.IsMainContextOverrideActive() ? 1 : 0);
    }
}
#endif

template <typename ObjT>
void ResetSubmoduleIfSupported(ObjT& obj) noexcept {
    if constexpr (requires { obj.Reset(); }) {
        obj.Reset();
    }
}

#if IF_HAS_D3D12_TEX_MANAGER
// 查询某图集指定 Mip 级是否已成功绑定非零 SRV（兼容新旧 D3D12TexManager 头文件）
template <typename TexMgrT>
[[nodiscard]] bool HasMipTextureSlot(
    const TexMgrT& mgr,
    HudSpriteId id,
    std::uint32_t mip_level) noexcept {
    if constexpr (requires { mgr.GetGpuTextureForMip(id, mip_level); }) {
        return mgr.GetGpuTextureForMip(id, mip_level) != ImTextureID{0};
    } else {
        return (mip_level == 0u) && (mgr.GetGpuTexture(id) != ImTextureID{0});
    }
}

// 查询最近一次 D3D12 纹理上传状态/失败阶段标签（绝不返回空指针）
template <typename TexMgrT>
[[nodiscard]] const char* QueryLastUploadFailStage(const TexMgrT& mgr) noexcept {
    if constexpr (requires { mgr.GetLastUploadFailStage(); }) {
        const char* const stage = mgr.GetLastUploadFailStage();
        return (stage != nullptr && stage[0] != '\0') ? stage : "unknown";
    } else {
        return "unknown";
    }
}

// 查询当前是否存在飞行中的 GPU 纹理上传批次
template <typename TexMgrT>
[[nodiscard]] bool QueryHasInFlightUpload(const TexMgrT& mgr) noexcept {
    if constexpr (requires { mgr.HasInFlightUpload(); }) {
        return mgr.HasInFlightUpload();
    } else {
        return false;
    }
}

// 查询后台 CPU 主图集异步解压线程是否仍在准备中（纯无锁原子读取）
template <typename TexMgrT>
[[nodiscard]] bool QueryIsAsyncAtlasPreparing(const TexMgrT& mgr) noexcept {
    if constexpr (requires { mgr.IsAsyncAtlasPreparing(); }) {
        return static_cast<bool>(mgr.IsAsyncAtlasPreparing());
    } else {
        return false;
    }
}

// 查询 Zone B 动态原生图标槽位是否存在待提交 GPU 的 CpuReady 批次（纯无锁原子读取）
template <typename TexMgrT>
[[nodiscard]] bool QueryHasPendingDynamicIconWork(const TexMgrT& mgr) noexcept {
    if constexpr (requires { mgr.HasPendingDynamicIconWork(); }) {
        return static_cast<bool>(mgr.HasPendingDynamicIconWork());
    } else {
        return false;
    }
}

// 增量刷新 Zone B 动态原生图标（仅当存在 CpuReady 槽位时才提交 0ms 增量 GPU 拷贝，0 新增 SRV）
template <typename TexMgrT>
void FlushDynamicNativeIconsOnManager(TexMgrT& mgr, ImDrawList* draw_list) noexcept {
    if constexpr (requires { mgr.FlushDynamicNativeIconsIfNeeded(draw_list); }) {
        (void)mgr.FlushDynamicNativeIconsIfNeeded(draw_list);
    } else if constexpr (requires { mgr.FlushDynamicNativeIconsIfNeeded(); }) {
        (void)mgr.FlushDynamicNativeIconsIfNeeded();
    }
}

// 通过抽象宿主上下文提供器只读查询宿主剩余 SRV 槽数（不可读/未挂载时明确返回 -1）
template <typename TexMgrT>
[[nodiscard]] int QueryHostRemainingSrvSlots(const TexMgrT& mgr) noexcept {
    if constexpr (requires { mgr.QueryHostFreeSrvSlots(); }) {
        const std::size_t free_n = mgr.QueryHostFreeSrvSlots();
        if (free_n > 0u && free_n <= 1000000u) {
            return static_cast<int>(free_n);
        }
    }
    return -1;
}

template <typename TexMgrT>
[[nodiscard]] std::size_t QueryAllocatedSrvSlots(const TexMgrT& mgr) noexcept {
    if constexpr (requires { mgr.GetAllocatedSrvCount(); }) {
        return mgr.GetAllocatedSrvCount();
    } else {
        return 0u;
    }
}

[[maybe_unused]] [[nodiscard]] inline std::uint32_t DecodeNextUtf8CodepointLocal(const char*& p, const char* end) noexcept {
    if (p >= end || *p == '\0') return 0u;
    const auto b0 = static_cast<std::uint8_t>(*p++);
    if (b0 < 0x80u) return b0;
    if ((b0 & 0xE0u) == 0xC0u) {
        if (p >= end) return 0xFFFDu;
        const auto b1 = static_cast<std::uint8_t>(*p);
        if ((b1 & 0xC0u) != 0x80u) return 0xFFFDu;
        ++p;
        const std::uint32_t cp = ((static_cast<std::uint32_t>(b0 & 0x1Fu) << 6u) |
                                   static_cast<std::uint32_t>(b1 & 0x3Fu));
        return (cp >= 0x80u) ? cp : 0xFFFDu;
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        if (end - p < 2) { p = end; return 0xFFFDu; }
        const auto b1 = static_cast<std::uint8_t>(p[0]);
        const auto b2 = static_cast<std::uint8_t>(p[1]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) { ++p; return 0xFFFDu; }
        p += 2;
        const std::uint32_t cp = ((static_cast<std::uint32_t>(b0 & 0x0Fu) << 12u) |
                                  (static_cast<std::uint32_t>(b1 & 0x3Fu) << 6u) |
                                   static_cast<std::uint32_t>(b2 & 0x3Fu));
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return 0xFFFDu;
        return cp;
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        if (end - p < 3) { p = end; return 0xFFFDu; }
        const auto b1 = static_cast<std::uint8_t>(p[0]);
        const auto b2 = static_cast<std::uint8_t>(p[1]);
        const auto b3 = static_cast<std::uint8_t>(p[2]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) {
            ++p;
            return 0xFFFDu;
        }
        p += 3;
        const std::uint32_t cp = ((static_cast<std::uint32_t>(b0 & 0x07u) << 18u) |
                                  (static_cast<std::uint32_t>(b1 & 0x3Fu) << 12u) |
                                  (static_cast<std::uint32_t>(b2 & 0x3Fu) << 6u) |
                                   static_cast<std::uint32_t>(b3 & 0x3Fu));
        return (cp >= 0x10000u && cp <= 0x10FFFFu) ? cp : 0xFFFDu;
    }
    return 0xFFFDu;
}

[[maybe_unused]] [[nodiscard]] inline bool IsGlyphPresentInHostFontLocal(const ImFont* font, std::uint32_t cp) noexcept {
    if (font == nullptr || cp > 0x10FFFFu) {
        return false;
    }
    if constexpr (sizeof(ImWchar) <= 2u) {
        if (cp > 0xFFFFu) {
            return false;
        }
    }
    const ImFontGlyph* g = const_cast<ImFont*>(font)->FindGlyphNoFallback(static_cast<ImWchar>(cp));
    if (g == nullptr) {
        return false;
    }
    if (cp != static_cast<std::uint32_t>(font->FallbackChar) && g == font->FallbackGlyph) {
        return false;
    }
    return true;
}

template <typename TexMgrT>
void PrewarmFallbackStringOnManager(
    TexMgrT& mgr,
    const ImFont* host_font,
    const char* utf8_str,
    bool force_all_non_ascii) noexcept {
    if (!utf8_str || utf8_str[0] == '\0') {
        return;
    }
    if constexpr (requires { mgr.PrewarmFallbackGlyphsUtf8(utf8_str, nullptr, host_font); }) {
        if (!force_all_non_ascii) {
            (void)mgr.PrewarmFallbackGlyphsUtf8(utf8_str, nullptr, host_font);
            return;
        }
    } else if constexpr (requires { mgr.PrewarmFallbackTextUtf8(host_font, utf8_str); }) {
        if (!force_all_non_ascii) {
            mgr.PrewarmFallbackTextUtf8(host_font, utf8_str);
            return;
        }
    }
    if constexpr (requires { mgr.EnsureFallbackGlyph(std::uint32_t{0}); }) {
        const char* p   = utf8_str;
        const char* end = utf8_str + std::strlen(utf8_str);
        while (p < end && *p != '\0') {
            const std::uint32_t cp = DecodeNextUtf8CodepointLocal(p, end);
            if (cp <= 0x7Fu || cp == 0xFFFDu) {
                continue;
            }
            if (force_all_non_ascii || (host_font != nullptr && !IsGlyphPresentInHostFontLocal(host_font, cp))) {
                (void)mgr.EnsureFallbackGlyph(cp);
            }
        }
    }
}

template <typename TexMgrT>
[[nodiscard]] std::uint32_t QueryTexEpoch(const TexMgrT& mgr) noexcept {
    if constexpr (requires { mgr.GetTexEpoch(); }) {
        return static_cast<std::uint32_t>(mgr.GetTexEpoch());
    } else {
        return 0u;
    }
}

template <typename TexMgrT>
[[nodiscard]] bool QueryNeedsFallbackGlyphFlush(const TexMgrT& mgr) noexcept {
    if constexpr (requires { mgr.NeedsFallbackGlyphFlush(); }) {
        return static_cast<bool>(mgr.NeedsFallbackGlyphFlush());
    } else {
        return true;
    }
}

template <typename TexMgrT>
[[nodiscard]] std::uint32_t QueryFallbackUploadedGlyphCount(const TexMgrT& mgr) noexcept {
    if constexpr (requires { mgr.GetFallbackUploadedGlyphCountAtomic(); }) {
        return static_cast<std::uint32_t>(mgr.GetFallbackUploadedGlyphCountAtomic());
    } else {
        return 0u;
    }
}

[[nodiscard]] inline std::uint64_t ComputeFallbackPrewarmSignature(
    const ImFont* host_font,
    const WorldHudFrameSnapshot& snap) noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    auto mix_byte = [&](std::uint8_t b) noexcept {
        h ^= static_cast<std::uint64_t>(b);
        h *= 1099511628211ULL;
    };
    const auto font_bits = reinterpret_cast<std::uintptr_t>(host_font);
    for (std::size_t k = 0u; k < sizeof(font_bits); ++k) {
        mix_byte(static_cast<std::uint8_t>((font_bits >> (k * 8u)) & 0xFFu));
    }
    for (std::size_t i = 0u; i < kMaxSquadMembers; ++i) {
        mix_byte(0xFFu); // 槽位分隔符，防止相邻昵称串接碰撞
        if (snap.squad[i].valid && snap.squad[i].name_utf8[0] != '\0') {
            const char* s = snap.squad[i].name_utf8;
            for (std::size_t j = 0u; j < sizeof(snap.squad[i].name_utf8) && s[j] != '\0'; ++j) {
                mix_byte(static_cast<std::uint8_t>(s[j]));
            }
        }
    }
    return h;
}

template <typename TexMgrT>
void PrewarmAndFlushFallbackGlyphAtlas(
    TexMgrT& mgr,
    ImDrawList* draw_list,
    const WorldHudFrameSnapshot& snap,
    bool do_static_prewarm = true,
    bool do_name_prewarm = true) noexcept {
    static constexpr const char kStaticMissingWarmupUtf8[] =
        "绫纱佳逼犸镇渎埋葬霄唱柔栗翩豆香徽招晰洁评贺夷蟑螂𫚉★◆▲▼";
    const ImFont* host_font =
        (draw_list != nullptr && draw_list->_Data != nullptr) ? draw_list->_Data->Font : nullptr;
    if (do_static_prewarm) {
        if constexpr (requires { mgr.PrewarmStaticFallbackGlyphs(); }) {
            mgr.PrewarmStaticFallbackGlyphs();
        } else {
            PrewarmFallbackStringOnManager(mgr, host_font, kStaticMissingWarmupUtf8, true);
        }
    }
    if (do_name_prewarm) {
        PrewarmFallbackStringOnManager(mgr, host_font, "冰羽绫纱", false);
        for (std::size_t i = 0u; i < kMaxSquadMembers; ++i) {
            if (snap.squad[i].valid && snap.squad[i].name_utf8[0] != '\0') {
                PrewarmFallbackStringOnManager(mgr, host_font, snap.squad[i].name_utf8, false);
            }
        }
    }
    if constexpr (requires { mgr.FlushFallbackGlyphAtlas(draw_list); }) {
        (void)mgr.FlushFallbackGlyphAtlas(draw_list);
    } else if constexpr (requires { mgr.FlushFallbackGlyphAtlas(); }) {
        (void)mgr.FlushFallbackGlyphAtlas();
    }
}

template <typename TexMgrT>
[[nodiscard]] FallbackGlyphDiagnostics QueryFallbackGlyphDiagnostics(const TexMgrT& mgr) noexcept {
    if constexpr (requires { mgr.GetFallbackGlyphDiagnostics(); }) {
        return mgr.GetFallbackGlyphDiagnostics();
    } else if constexpr (requires { mgr.GetLastFallbackGlyphDiagnostics(); }) {
        return mgr.GetLastFallbackGlyphDiagnostics();
    } else {
        FallbackGlyphDiagnostics fb{};
        if constexpr (requires { mgr.HasFallbackGlyphAtlas(); }) {
            fb.atlas_ready = mgr.HasFallbackGlyphAtlas();
        }
        if constexpr (requires { mgr.GetCachedFallbackGlyphCount(); }) {
            fb.cached_glyphs = static_cast<std::uint32_t>(mgr.GetCachedFallbackGlyphCount());
        }
        return fb;
    }
}
#endif

#if IF_HAS_VANILLA_HUD_HIDER
template <typename HiderT>
[[nodiscard]] std::size_t QueryVanillaHiddenWidgetCount(const HiderT& hider) noexcept {
    if constexpr (requires { hider.GetHiddenWidgetCount(); }) {
        return hider.GetHiddenWidgetCount();
    } else {
        return 0u;
    }
}

template <typename HiderT>
[[nodiscard]] bool QueryVanillaMainContextOverride(const HiderT& hider) noexcept {
    if constexpr (requires { hider.IsMainContextOverrideActive(); }) {
        return hider.IsMainContextOverrideActive();
    } else {
        return false;
    }
}
#endif

// ============================================================================
// 6. D3D12 宿主叠加层回调：0.000ms 空闲跳过探针与零堆分配全屏绘制
// ============================================================================

// [D3D12 帧前轻量探针]
// 当返回 false 且宿主叠加层面板处于隐藏态时，宿主完全跳过 ImGui::NewFrame / Render /
// ExecuteCommandLists，达到严格的 0.000 ms GPU 与 CPU 零开销！
bool HOST_CALL OnHudHasWork(void* /*user_data*/) {
    ScopedHudCallbackRef hud_cb_ref{};
    if (!g_plugin_ready.load(std::memory_order_acquire)) {
        return false;
    }

    safe_mem::ScopedMemoryGuardBatchPin mem_guard_batch{};

    // D3D12 Present 线程按原子版本号零拷贝获取缓存只读配置（版本号未变时 0 SeqLock 读取、0 拷贝）
    const Settings* unused_gated_cfg = nullptr;
    const Settings& raw_cfg          = AcquireCachedPresentSettings(unused_gated_cfg);
    if (!raw_cfg.master.enabled) {
        return false;
    }

#if IF_HAS_D3D12_TEX_MANAGER
    // 若已挂载宿主 D3D12 上下文提供器：
    //   1) 存在飞行中 GPU 上传批次（含主图集及缺字图集 FallbackGlyphAtlas1024）且未遇挂死/设备丢失时，
    //      立刻放行 1 帧由 EnsureUploaded 退役释放上传缓冲（绝不令 ~4MB 缺字缓冲滞留舰桥隐身期）；
    //   2) 主图集尚未就绪且后台 CPU 解压未处于 preparing 状态（Idle 待启动或 Ready 待提交）时，
    //      静默放行完成预热；后台 preparing 期间跳过无意义唤醒保持 0.000ms 空闲。
    if (g_has_d3d12_provider) {
        const char* const fail_stage = QueryLastUploadFailStage(g_tex_manager);
        const bool        gpu_healthy =
            (std::strcmp(fail_stage, "gpu_hang") != 0) &&
            (std::strcmp(fail_stage, "device_removed") != 0);
        const bool has_live_in_flight =
            QueryHasInFlightUpload(g_tex_manager) && gpu_healthy;
        const bool has_pending_dynamic_icons =
            g_tex_manager.HasNativeD3D12Textures() &&
            QueryHasPendingDynamicIconWork(g_tex_manager) &&
            gpu_healthy;
        if (has_live_in_flight ||
            has_pending_dynamic_icons ||
            (!g_tex_manager.HasNativeD3D12Textures() &&
             !QueryIsAsyncAtlasPreparing(g_tex_manager) &&
             g_tex_manager.CanAttemptNativeUpload())) {
            return true;
        }
    }
#endif

    const bool         any_visual_module =
        config::HasAnyVisualModuleEnabled(raw_cfg) ||
        (raw_cfg.master.enabled && raw_cfg.master.mod_empty &&
         raw_cfg.empty.show_all_own_gear &&
         (raw_cfg.empty.screen_marker_enabled || raw_cfg.empty.minimap_enabled));
    const bool         test_demo_active  = g_atomic_test_demo_active.load(std::memory_order_acquire);
    const std::uint8_t demo_mask         = test_demo_active
        ? g_atomic_test_demo_mask.load(std::memory_order_acquire)
        : 0u;
    const bool         has_active_demo   = test_demo_active && (demo_mask != 0u);
    const bool mvp_banner_active =
        g_atomic_mvp_banner_active.load(std::memory_order_relaxed) &&
        raw_cfg.master.enabled && raw_cfg.master.mod_kill && raw_cfg.kill.show_mvp;
    const bool has_transient_hud =
        g_atomic_transient_hud_active.load(std::memory_order_relaxed) &&
        ((config::IsEagleModuleActive(raw_cfg) && raw_cfg.eagle.toast_enabled) ||
         (config::IsSupplyModuleActive(raw_cfg) && raw_cfg.supply.toast_enabled) ||
         (config::IsKillModuleActive(raw_cfg) && raw_cfg.kill.show_mvp));

    // ESC 暂停菜单 / 宿主叠加层菜单自动避让与 Tab 键透视预览判断（纯原子/缓存回调读取，零系统调用）
    const bool in_menu =
        g_atomic_in_pause_or_menu.load(std::memory_order_relaxed) ||
        QueryHostOverlayMenuVisible();
    const bool tab_preview =
        g_atomic_tab_held.load(std::memory_order_relaxed);

    if (in_menu) {
        // 打开 ESC / 宿主叠加层菜单且未按住 Tab 时立即返回 false，杜绝遮挡模组菜单；
        // 按住 Tab 时允许透视预览当前调参效果或进行中的功能自检演示！
        return tab_preview && (any_visual_module || has_active_demo);
    }

    // 任意功能自检/演示窗口激活时放行 OnHudDraw（由 OnHudDraw 按 demo_mask 精确隔离各组件，不惊动舰桥隐藏项）
    if (has_active_demo) {
        return true;
    }

    // 若用户开启了四潜兵预览假数据且任一视觉模块开启，允许在舰桥或离线调参时渲染
    if (raw_cfg.squad.preview_mock_data && any_visual_module) {
        return true;
    }

    if (!any_visual_module && !has_transient_hud && !mvp_banner_active) {
        return false;
    }

    const auto phase = static_cast<GamePhase>(g_atomic_phase.load(std::memory_order_relaxed));
    switch (phase) {
        case GamePhase::Unknown:
        case GamePhase::Loading:
            return false;

        case GamePhase::ShipBridge:
            if (mvp_banner_active) {
                return true;
            }
            if (raw_cfg.master.hide_in_bridge) {
                return false;
            }
            return any_visual_module;

        case GamePhase::PostMissionMvp:
            return config::IsKillModuleActive(raw_cfg) || config::IsSquadModuleActive(raw_cfg) || mvp_banner_active;

        case GamePhase::InMission:
            return true;
    }
    return false;
}

// [D3D12 Present 渲染线程回调]
// 绝对红线：严禁在此线程读取 GameWorld 或引擎指针！严禁任何动态堆分配！
void HOST_CALL OnHudDraw(
    ImDrawList* draw_list,
    float viewport_width,
    float viewport_height,
    float dt_sec,
    void* /*user_data*/) {
    ScopedHudCallbackRef hud_cb_ref{};
    if (!draw_list || !g_plugin_ready.load(std::memory_order_acquire)) {
        return;
    }
    if (!std::isfinite(viewport_width) || !std::isfinite(viewport_height) ||
        viewport_width < 64.0f || viewport_height < 64.0f) {
        return;
    }

    safe_mem::ScopedMemoryGuardBatchPin mem_guard_batch{};

    // 发布实时测得的视口尺寸（单次 64 位原子打包，彻底杜绝窗口缩放时宽/高撕裂）
    g_atomic_viewport_wh.store(PackViewportWH(viewport_width, viewport_height), std::memory_order_relaxed);

    // 确保当前模块 ImGui 分配器已绑定至进程默认堆 (与宿主跨 DLL 同源安全)
    render::EnsureProcessHeapAllocatorBound();

    // [关键步骤 1] 首帧 / 设备重建时立即完成 D3D12 原生高清图集上传并按 tex_epoch 变更注入两大渲染器
    // (即使当前帧因菜单打开而跳过 HUD 绘制，也确保宿主 DX12 就绪当帧完成 GPU 纹理绑定)
#if IF_HAS_D3D12_TEX_MANAGER
    (void)g_tex_manager.EnsureUploaded(g_self_module, draw_list);
    if (g_tex_manager.HasNativeD3D12Textures() && QueryHasPendingDynamicIconWork(g_tex_manager)) {
        (void)safe_mem::SafeInvokeVoid([&]() noexcept {
            FlushDynamicNativeIconsOnManager(g_tex_manager, draw_list);
        }, "Icefeather_OnHudDraw_DynamicIconFlush");
    }
    {
        const std::uint32_t epoch_after_ensure       = QueryTexEpoch(g_tex_manager);
        const std::uint32_t fb_uploaded_after_ensure = QueryFallbackUploadedGlyphCount(g_tex_manager);
        const bool          tex_epoch_changed        = (epoch_after_ensure != g_present_cache.last_applied_tex_epoch);
        const bool          fb_uploaded_changed      = (fb_uploaded_after_ensure != g_present_cache.last_fb_uploaded_count);
        if (tex_epoch_changed) {
            g_tex_manager.ApplyToRenderers(g_squad_hud, g_kill_hud);
            g_present_cache.last_applied_tex_epoch = epoch_after_ensure;
        }
        if (tex_epoch_changed || fb_uploaded_changed || !g_present_cache.has_published_fb_diag) {
            g_atomic_fallback_glyph_diag.store(
                PackFallbackGlyphDiagnostics(QueryFallbackGlyphDiagnostics(g_tex_manager)),
                std::memory_order_release);
            g_present_cache.last_fb_uploaded_count = fb_uploaded_after_ensure;
            g_present_cache.has_published_fb_diag  = true;
        }
    }
    if (g_tex_manager.HasNativeD3D12Textures()) {
        g_d3d12_upload_diag_attempts = 0u;
        if (!g_logged_native_d3d12_tex) {
            g_logged_native_d3d12_tex = true;
            if (g_host && g_host->LogFmt) {
                const int         native_m0 = HasMipTextureSlot(g_tex_manager, HudSpriteId::NativeIconsAtlas1024, 0u) ? 1 : 0;
                const int         native_m1 = HasMipTextureSlot(g_tex_manager, HudSpriteId::NativeIconsAtlas1024, 1u) ? 1 : 0;
                const int         native_m2 = HasMipTextureSlot(g_tex_manager, HudSpriteId::NativeIconsAtlas1024, 2u) ? 1 : 0;
                const int         eq_m0     = HasMipTextureSlot(g_tex_manager, HudSpriteId::EquipmentAtlas1024, 0u) ? 1 : 0;
                const int         eq_m1     = HasMipTextureSlot(g_tex_manager, HudSpriteId::EquipmentAtlas1024, 1u) ? 1 : 0;
                const int         fb_m0     = HasMipTextureSlot(g_tex_manager, HudSpriteId::FallbackGlyphAtlas1024, 0u) ? 1 : 0;
                const std::size_t used_srv  = QueryAllocatedSrvSlots(g_tex_manager);
                const int         free_srv  = QueryHostRemainingSrvSlots(g_tex_manager);
                g_host->LogFmt(
                    HOST_LOG_INFO,
                    kPluginId,
                    "[冰羽绫纱][D3D12首帧自检] 极简无背景模式原生多级Mip SRV已绑定 | native_icons(m0=%d,m1=%d,m2=%d) equip(m0=%d,m1=%d) fallback_glyph=%d | 本插件已占SRV=%zu(预期5/6), 宿主剩余SRV槽=%d",
                    native_m0, native_m1, native_m2,
                    eq_m0, eq_m1,
                    fb_m0,
                    used_srv,
                    free_srv);
            }
        }
    } else if (g_has_d3d12_provider && !g_logged_d3d12_upload_diag) {
        const char* const stage     = QueryLastUploadFailStage(g_tex_manager);
        const bool        preparing = QueryIsAsyncAtlasPreparing(g_tex_manager) || (std::strcmp(stage, "preparing") == 0);
        if (!preparing && g_d3d12_upload_diag_attempts < 1000u) {
            ++g_d3d12_upload_diag_attempts;
        }
        const bool        in_flight =
            QueryHasInFlightUpload(g_tex_manager) ||
            (std::strcmp(stage, "in_flight") == 0) ||
            preparing;
        const bool        is_steady_fail =
            !in_flight &&
            (std::strcmp(stage, "ok") != 0) &&
            (std::strcmp(stage, "not_ready") != 0) &&
            (std::strcmp(stage, "preparing") != 0) &&
            (std::strcmp(stage, "unknown") != 0);
        // 避开首帧短暂未就绪、后台异步解压 preparing 或短暂飞行期，在稳态失败/连续未绑定时仅记录 1 次诊断日志（绝不每帧刷屏）
        if ((is_steady_fail && g_d3d12_upload_diag_attempts >= 10u) ||
            (!in_flight && g_d3d12_upload_diag_attempts >= 12u) ||
            (!preparing && g_d3d12_upload_diag_attempts >= 60u)) {
            g_logged_d3d12_upload_diag = true;
            if (g_host && g_host->LogFmt) {
                const std::size_t used_srv = QueryAllocatedSrvSlots(g_tex_manager);
                const int         free_srv = QueryHostRemainingSrvSlots(g_tex_manager);
                g_host->LogFmt(
                    HOST_LOG_WARN,
                    kPluginId,
                    "[冰羽绫纱][D3D12上传诊断] 极简无背景模式 | 阶段=%s | 本插件已占SRV=%zu(预期5/6) | 宿主剩余SRV槽=%d",
                    stage,
                    used_srv,
                    free_srv);
            }
        }
    }
#endif

    // 按原子版本号零拷贝获取当帧只读配置与门控配置（版本号未变时 0 SeqLock 读取、0 拷贝）
    const Settings* gated_cfg_ptr = nullptr;
    const Settings& raw_cfg       = AcquireCachedPresentSettings(gated_cfg_ptr);
    if (!raw_cfg.master.enabled) {
        return;
    }
    const Settings& cfg = *gated_cfg_ptr;

    // 从无锁三缓冲获取逻辑线程最新发布的一帧只读快照（0 自旋、0 锁竞争）
    const WorldHudFrameSnapshot& snapshot = g_triple_buffer.AcquireLatest();

    // [关键步骤 2] ESC 暂停菜单 / 宿主叠加层菜单自动避让与 Tab 键实时透视预览（Present 线程零系统调用）
    const bool in_pause_or_mod_menu =
        snapshot.in_pause_or_mod_menu || QueryHostOverlayMenuVisible();
    const bool tab_held =
        snapshot.tab_held || g_atomic_tab_held.load(std::memory_order_relaxed);

    if (in_pause_or_mod_menu && !tab_held) {
        // 未按住 Tab 时跳过全部战斗 HUD 绘制，100% 避免遮挡 ESC -> 模组设置与宿主叠加层面板
        return;
    }

    const float safe_dt =
        (std::isfinite(dt_sec) && dt_sec >= 0.0f && dt_sec <= 0.5f) ? dt_sec : (1.0f / 60.0f);

    // 默认直接透传只读门控配置指针（0 拷贝）；仅当功能自检演示或菜单按住 Tab 透视预览时才在栈上按需构造局部覆盖副本
    const bool         test_demo_active = g_atomic_test_demo_active.load(std::memory_order_acquire);
    const std::uint8_t demo_mask        = test_demo_active
        ? g_atomic_test_demo_mask.load(std::memory_order_acquire)
        : 0u;
    const bool         has_demo_override    = test_demo_active && (demo_mask != 0u);
    const bool         has_tab_preview_menu = in_pause_or_mod_menu && tab_held;

    std::optional<Settings> squad_override_cfg;
    std::optional<Settings> kill_override_cfg;
    const Settings* squad_draw_cfg_ptr = &cfg;
    const Settings* kill_draw_cfg_ptr  = &cfg;
    if (has_demo_override || has_tab_preview_menu) {
        squad_override_cfg.emplace(cfg);
        kill_override_cfg.emplace(cfg);
        if (has_demo_override) {
            // 仅当击杀/MVP 演示激活时，对 kill_override_cfg 豁免舰桥隐藏并放行击杀明细与 MVP；
            // 吐司/重甲测试/空弹演示由 KillAndMarkersHudRenderer 内部在 hide_combat_on_bridge 分支局部呈现，不拉出空击杀面板！
            if ((demo_mask & kTestDemoBitKill) != 0u) {
                kill_override_cfg->master.hide_in_bridge     = false;
                kill_override_cfg->master.mod_kill           = true;
                kill_override_cfg->kill.enabled              = true;
                kill_override_cfg->kill.show_team            = true;
                kill_override_cfg->kill.show_heavy_breakdown = true;
                kill_override_cfg->kill.show_mvp             = true;
            }
            if ((demo_mask & kTestDemoBitEmpty) != 0u) {
                kill_override_cfg->master.mod_empty            = true;
                kill_override_cfg->empty.enabled               = true;
                kill_override_cfg->empty.minimap_enabled       = true;
                kill_override_cfg->empty.screen_marker_enabled = true;
                kill_override_cfg->empty.show_all_own_gear     = true;
            }
            // squad_override_cfg 严格保留原始 hide_in_bridge（绝不因自检在舰桥闪现左下小队卡）；
            // 仅当 QScan 演示激活时放行 mod_squad 与 qscan.enabled，由 SquadHudRenderer 单独绘制 3 个 QScan 标签
            if ((demo_mask & kTestDemoBitQScan) != 0u) {
                squad_override_cfg->master.mod_squad = true;
                squad_override_cfg->qscan.enabled    = true;
            }
        }
        if (has_tab_preview_menu) {
            squad_override_cfg->master.hide_in_bridge = false;
            kill_override_cfg->master.hide_in_bridge  = false;
        }
        squad_draw_cfg_ptr = &(*squad_override_cfg);
        kill_draw_cfg_ptr  = &(*kill_override_cfg);
    }

    static WorldHudFrameSnapshot s_preview_override_snap{};
    const WorldHudFrameSnapshot* active_snap = &snapshot;
    if (has_tab_preview_menu) {
        s_preview_override_snap = snapshot;
        if (snapshot.phase != GamePhase::InMission && snapshot.phase != GamePhase::PostMissionMvp) {
            const std::uint32_t saved_hn_seq    = snapshot.heavy_notice_test_seq;
            const std::uint32_t saved_toast_seq = snapshot.test_toast_seq;
            const std::uint8_t  saved_toast_knd = snapshot.test_toast_kind;
            char                saved_toast_det[96]{};
            std::memcpy(saved_toast_det, snapshot.test_toast_detail, sizeof(saved_toast_det));
            const bool          keep_demo_qscan = snapshot.qscan_active && snapshot.qscan_count > 0;
            QScanTargetItem     saved_qscan[4]{};
            const std::int32_t  saved_qscan_n   = std::clamp(snapshot.qscan_count, 0, 4);
            if (keep_demo_qscan) {
                for (std::int32_t qi = 0; qi < saved_qscan_n; ++qi) {
                    saved_qscan[qi] = snapshot.qscan_targets[qi];
                }
            }
            PopulatePreviewMockSnapshot(s_preview_override_snap, 0.0);
            s_preview_override_snap.ctrl_held              = snapshot.ctrl_held;
            s_preview_override_snap.kill_hud_hidden_by_key = snapshot.kill_hud_hidden_by_key;
            s_preview_override_snap.heavy_notice_test_seq  = saved_hn_seq;
            s_preview_override_snap.test_toast_seq         = saved_toast_seq;
            s_preview_override_snap.test_toast_kind        = saved_toast_knd;
            std::memcpy(s_preview_override_snap.test_toast_detail, saved_toast_det, sizeof(saved_toast_det));
            if (keep_demo_qscan) {
                s_preview_override_snap.qscan_active = true;
                s_preview_override_snap.qscan_count  = saved_qscan_n;
                for (std::int32_t qi = 0; qi < saved_qscan_n; ++qi) {
                    s_preview_override_snap.qscan_targets[qi] = saved_qscan[qi];
                }
            }
        }
        s_preview_override_snap.in_pause_or_mod_menu = true;
        s_preview_override_snap.tab_held             = true;
        active_snap                                  = &s_preview_override_snap;
    }

#if IF_HAS_D3D12_TEX_MANAGER
    // 仅在首轮、4 名队员 name_utf8 + host_font 指针指纹变动或 NeedsFallbackGlyphFlush() 为真时进入缺字预热/刷新，
    // 稳态帧 0 SafeInvokeVoid、0 重复预热、0 重复 ApplyToRenderers 与 0 诊断加锁
    {
        const ImFont* const host_font =
            (draw_list != nullptr && draw_list->_Data != nullptr) ? draw_list->_Data->Font : nullptr;
        const std::uint64_t cur_prewarm_sig = ComputeFallbackPrewarmSignature(host_font, *active_snap);
        const bool          sig_changed =
            !g_present_cache.static_prewarm_done ||
            (cur_prewarm_sig != g_present_cache.last_prewarm_sig);
        const bool          needs_flush = QueryNeedsFallbackGlyphFlush(g_tex_manager);
        if (sig_changed || needs_flush) {
            const bool do_static_prewarm = !g_present_cache.static_prewarm_done;
            const bool do_name_prewarm   = sig_changed;
            bool       flushed_ok        = false;
            (void)safe_mem::SafeInvokeVoid([&]() noexcept {
                PrewarmAndFlushFallbackGlyphAtlas(
                    g_tex_manager,
                    draw_list,
                    *active_snap,
                    do_static_prewarm,
                    do_name_prewarm);
                flushed_ok = true;
            }, "Icefeather_OnHudDraw_FallbackGlyphFlush");
            if (flushed_ok) {
                g_present_cache.static_prewarm_done = true;
                g_present_cache.last_prewarm_sig    = cur_prewarm_sig;
            }
            const std::uint32_t epoch_after_flush       = QueryTexEpoch(g_tex_manager);
            const std::uint32_t fb_uploaded_after_flush = QueryFallbackUploadedGlyphCount(g_tex_manager);
            if (epoch_after_flush != g_present_cache.last_applied_tex_epoch) {
                g_tex_manager.ApplyToRenderers(g_squad_hud, g_kill_hud);
                g_present_cache.last_applied_tex_epoch = epoch_after_flush;
            }
            g_atomic_fallback_glyph_diag.store(
                PackFallbackGlyphDiagnostics(QueryFallbackGlyphDiagnostics(g_tex_manager)),
                std::memory_order_release);
            g_present_cache.last_fb_uploaded_count = fb_uploaded_after_flush;
            g_present_cache.has_published_fb_diag  = true;
        }
        // 渲染前二次快检：若后台 Stingray 解包线程在同帧内刚落盘 CpuReady 图标，立即提交 0ms 增量拷贝；
        // 若期间触发 DeviceRemoved -> InvalidatePublicSrvHandles -> ++tex_epoch_，立即同步清零渲染器句柄防提交旧 SRV！
        if (g_tex_manager.HasNativeD3D12Textures() && QueryHasPendingDynamicIconWork(g_tex_manager)) {
            (void)safe_mem::SafeInvokeVoid([&]() noexcept {
                FlushDynamicNativeIconsOnManager(g_tex_manager, draw_list);
            }, "Icefeather_OnHudDraw_DynamicIconFlushPreDraw");
            const std::uint32_t post_dyn_epoch = QueryTexEpoch(g_tex_manager);
            if (post_dyn_epoch != g_present_cache.last_applied_tex_epoch) {
                g_tex_manager.ApplyToRenderers(g_squad_hud, g_kill_hud);
                g_present_cache.last_applied_tex_epoch = post_dyn_epoch;
            }
        }
    }
#endif

    const Settings& squad_draw_cfg = *squad_draw_cfg_ptr;
    const Settings& kill_draw_cfg  = *kill_draw_cfg_ptr;

    // 记录初始栈深度，配合独立 SafeInvokeVoid 提供双保险防栈泄漏与故障隔离兜底
    auto restore_draw_list_stacks = [&](int clip_depth, int tex_depth) noexcept {
        while (draw_list->_ClipRectStack.Size > clip_depth) {
            draw_list->PopClipRect();
        }
        while (draw_list->_TextureIdStack.Size > tex_depth) {
            draw_list->PopTextureID();
        }
    };

    const int init_clip_depth = draw_list->_ClipRectStack.Size;
    const int init_tex_depth  = draw_list->_TextureIdStack.Size;

    // 1. 独立护盾绘制左下角极简透明小队战术 HUD 与 QScan 屏幕敌人标签，并回传真实绘制反馈
    SquadHudDrawFeedback draw_fb{};
    draw_fb.world_ptr    = active_snap->world_ptr;
    draw_fb.draw_time_ms = ::GetTickCount64();
    draw_fb.frame_seq    = active_snap->frame_seq;
    bool squad_rendered  = false;

    const bool squad_draw_ok = safe_mem::SafeInvokeVoid([&]() noexcept {
        const bool squad_or_qscan_enabled =
            config::IsSquadModuleActive(squad_draw_cfg) || (squad_draw_cfg.master.mod_squad && squad_draw_cfg.qscan.enabled);
        if (squad_or_qscan_enabled && g_squad_hud.HasWork(*active_snap, squad_draw_cfg)) {
            g_squad_hud.Render(draw_list, viewport_width, viewport_height, safe_dt, *active_snap, squad_draw_cfg);
            squad_rendered = true;
            if constexpr (requires { g_squad_hud.GetLastDrawFeedback(); }) {
                draw_fb = g_squad_hud.GetLastDrawFeedback();
                if (draw_fb.draw_time_ms == 0u) {
                    draw_fb.draw_time_ms = ::GetTickCount64();
                }
                if (draw_fb.world_ptr == 0u && active_snap->world_ptr != 0u &&
                    (draw_fb.local_card_drawn || draw_fb.teammate_cards_drawn)) {
                    draw_fb.world_ptr = active_snap->world_ptr;
                }
                if (draw_fb.frame_seq == 0u) {
                    draw_fb.frame_seq = active_snap->frame_seq;
                }
            } else {
                draw_fb.local_card_drawn = true;
            }
        }
    }, "Icefeather_OnHudDraw_Squad");
    restore_draw_list_stacks(init_clip_depth, init_tex_depth);

    if (!squad_draw_ok) {
        draw_fb.world_ptr            = active_snap->world_ptr;
        draw_fb.draw_time_ms         = ::GetTickCount64();
        draw_fb.frame_seq            = active_snap->frame_seq;
        draw_fb.local_card_drawn     = false;
        draw_fb.teammate_cards_drawn = false;
        draw_fb.qscan_drawn          = false;
        if ((g_hud_draw_seh_logged_mask.fetch_or(1u, std::memory_order_relaxed) & 1u) == 0u &&
            g_host && g_host->LogFmt) {
            g_host->LogFmt(HOST_LOG_WARN, kPluginId,
                "[冰羽绫纱][渲染隔离] SquadHudRenderer 捕获 SEH 异常并已隔离，已撤销原版HUD隐藏反馈。");
        }
    } else if (!squad_rendered) {
        draw_fb.local_card_drawn     = false;
        draw_fb.teammate_cards_drawn = false;
        draw_fb.qscan_drawn          = false;
    }
    g_draw_feedback_channel.Publish(draw_fb);

    // 2. 独立护盾绘制左上角极简透明竖排击杀面板、重甲10杀里程碑、结算 MVP 横幅、空弹标记与战术吐司
    const int kill_clip_depth = draw_list->_ClipRectStack.Size;
    const int kill_tex_depth  = draw_list->_TextureIdStack.Size;
    const bool kill_draw_ok = safe_mem::SafeInvokeVoid([&]() noexcept {
        if (g_kill_hud.HasWork(*active_snap, kill_draw_cfg)) {
            g_kill_hud.Render(draw_list, viewport_width, viewport_height, safe_dt, *active_snap, kill_draw_cfg);
        }
    }, "Icefeather_OnHudDraw_Kill");
    restore_draw_list_stacks(kill_clip_depth, kill_tex_depth);

    if (!kill_draw_ok) {
        if ((g_hud_draw_seh_logged_mask.fetch_or(2u, std::memory_order_relaxed) & 2u) == 0u &&
            g_host && g_host->LogFmt) {
            g_host->LogFmt(HOST_LOG_WARN, kPluginId,
                "[冰羽绫纱][渲染隔离] KillAndMarkersHudRenderer 捕获 SEH 异常并已隔离，小队HUD不受影响。");
        }
    }
}

// ============================================================================
// 7. 引擎逻辑线程每帧采集与智能分频调度 (OnFrameTick)
// ============================================================================
void HOST_CALL OnFrameTick(double dt) {
    // 整帧批量固定内存守卫槽位，避免帧内千余次 SafeRead/SafeCall 重复触发 seq_cst 原子握手
    safe_mem::ScopedMemoryGuardBatchPin mem_guard_batch{};

    const double        clamped_dt = (std::isfinite(dt) && dt >= 0.0 && dt <= 1.0) ? dt : (1.0 / 60.0);
    const float         dt_f       = static_cast<float>(clamped_dt);
    const std::uint64_t now_ms     = ::GetTickCount64();

    // 1. 先消费 9 个自复位功能测试开关并回写发布，再仅在配置实际变化时同步派生字段与 Present 只读快照
    Settings& cfg_mut = config::GetMutable();
    const bool any_test_switch_consumed = ConsumeAndResetTestSwitches(cfg_mut, g_logic.working_snapshot);
    (void)any_test_switch_consumed;
    config::TickAutoSaveIfDirty(clamped_dt, cfg_mut);
    const std::uint64_t cur_cfg_rev = config::GetPresentSettingsRevision();
    if (!g_logic.has_cached_gated_cfg || g_logic.cached_gated_cfg_rev != cur_cfg_rev) {
        g_logic.cached_gated_cfg     = BuildModuleGatedSettings(cfg_mut);
        g_logic.cached_gated_cfg_rev = cur_cfg_rev;
        g_logic.has_cached_gated_cfg = true;
    }
    const Settings& cfg = g_logic.cached_gated_cfg;

    // 2. 分频采样前台焦点、物理 Tab / Ctrl 与宿主叠加层可见性；
    //    注意：kill.hide_key 必须在 overlay_vis、IsChatInputActive() 与 in_pause_or_mod_menu 判定之后才允许翻转！
    if (g_logic.tick_counter == 0u || (g_logic.tick_counter - g_last_fg_poll_tick) >= 8u) {
        g_cached_fg_window  = IsCurrentProcessForeground();
        g_last_fg_poll_tick = g_logic.tick_counter;
    }
    const bool fg_window     = g_cached_fg_window;
    const bool raw_ctrl_held = fg_window && (::GetAsyncKeyState(VK_CONTROL) < 0);
    const bool raw_tab_held  = fg_window && (::GetAsyncKeyState(VK_TAB) < 0);
    const bool overlay_vis   = QueryHostOverlayMenuVisible();

    ++g_logic.tick_counter;
    WorldHudFrameSnapshot& snap = g_logic.working_snapshot;
    snap.frame_seq              = g_logic.tick_counter;
    snap.qscan_count            = 0;
    snap.view_proj_valid        = false;
    snap.sample_time_ms         = now_ms;
    snap.world_ptr              = 0u;
    snap.ctrl_held              = raw_ctrl_held;
    snap.tab_held               = raw_tab_held;

    // 3. 若全局总开关关闭：立即恢复原版 HUD 透明度、清零活跃阶段与演示标志、释放挂起模拟按键并停止警报音，0.000ms 休眠
    if (!cfg.master.enabled) {
        UpdateKillHudHideKeyToggle(cfg, fg_window, true);
        snap.kill_hud_hidden_by_key      = g_logic.kill_hud_hidden_by_key;
        snap.phase                       = GamePhase::Unknown;
        snap.in_pause_or_mod_menu        = overlay_vis;
        snap.qscan_active                = false;
        snap.minimap_view                  = NativeMinimapViewState{};
        snap.empty_gear_scanned_by_reader  = false;
        g_logic.prev_minimap_open_for_scan = false;
        g_logic.defer_empty_scan_next_tick = false;
        g_logic.was_bridge_low_power       = false;
        g_logic.last_publish_digest.valid  = false;
        g_logic.kill_demo_remaining_sec    = 0.0f;
        g_logic.kill_demo_wall_sec       = 0.0f;
        g_logic.empty_demo_remaining_sec = 0.0f;
        g_logic.empty_demo_wall_sec      = 0.0f;
        g_logic.qscan_demo_remaining_sec = 0.0f;
        g_logic.qscan_demo_wall_sec      = 0.0f;
        g_logic.test_toast_wall_sec      = 0.0f;
        g_logic.test_toast_abs_wall_sec  = 0.0f;
        g_draw_feedback_channel.Clear(g_logic.tick_counter + 1u);
#if IF_HAS_VANILLA_HUD_HIDER
        if (!safe_mem::SafeInvokeVoid([&]() noexcept { g_vanilla_hider.RestoreAll(); }, "Icefeather_HiderRestoreOff")) {
            LogFirstLogicSehFault(1u << 4, "VanillaHudHider::RestoreAll");
        }
#endif
#if IF_HAS_TACTICAL_ACTIONS
        if (!safe_mem::SafeInvokeVoid([&]() noexcept {
                g_tactical_actions.SyncPhaseAndAudio(GamePhase::Unknown, cfg, dt_f);
            }, "Icefeather_TacticalSyncOff")) {
            LogFirstLogicSehFault(1u << 3, "TacticalActions::SyncPhaseAndAudio");
        }
#endif
        g_atomic_phase.store(static_cast<std::uint8_t>(GamePhase::Unknown), std::memory_order_relaxed);
        g_atomic_transient_hud_active.store(false, std::memory_order_relaxed);
        g_atomic_mvp_banner_active.store(false, std::memory_order_relaxed);
        g_atomic_test_demo_active.store(false, std::memory_order_release);
        g_atomic_test_demo_mask.store(0u, std::memory_order_release);
        g_atomic_in_pause_or_menu.store(overlay_vis, std::memory_order_relaxed);
        g_atomic_tab_held.store(raw_tab_held, std::memory_order_relaxed);
        return;
    }

    // 4. 检测真实世界实例是否存在
    std::uintptr_t live_world_ptr = 0u;
    const bool has_live_world =
        g_game_build_ok &&
        safe_mem::IsGameDllBuildVerified() &&
        safe_mem::SafeReadGameGlobalPtr(kRvaGameWorldMasterPtr, live_world_ptr) &&
        (live_world_ptr != 0u);
    snap.world_ptr = has_live_world ? live_world_ptr : 0u;

    // 5. 若版本签名不匹配或处于主菜单 / 切图空世界状态：
    //    立刻重置 TacticalActions 世界追踪并清零绘制反馈、恢复原版 HUD、释放按键与音效
    if (!has_live_world) {
#if IF_HAS_VANILLA_HUD_HIDER
        if (!safe_mem::SafeInvokeVoid([&]() noexcept { g_vanilla_hider.RestoreAll(); }, "Icefeather_HiderRestoreNoWorld")) {
            LogFirstLogicSehFault(1u << 4, "VanillaHudHider::RestoreAll");
        }
#endif
        const bool had_world = (g_logic.last_world_ptr != 0u);
        ResetWorldStateInSubmodules(had_world, g_logic.tick_counter);
        if (had_world) {
            g_logic.last_world_ptr        = 0u;
            g_logic.force_full_refresh    = true;
            snap.squad_count              = 0;
            snap.threat_count             = 0;
            snap.nearby_alive_enemy_count = 0;
            snap.empty_weapon_count       = 0;
            snap.closest_threat_m         = 9999.0f;
            snap.mvp_window_expired       = false;
            for (auto& m : snap.squad) {
                m = SquadMemberSnapshot{};
            }
        }
        snap.qscan_count                   = 0;
        snap.qscan_active                  = false;
        snap.view_proj_valid               = false;
        snap.minimap_view                  = NativeMinimapViewState{};
        snap.empty_gear_scanned_by_reader  = false;
        g_logic.prev_minimap_open_for_scan = false;
        g_logic.defer_empty_scan_next_tick = false;
        g_logic.was_bridge_low_power       = false;
        snap.world_ptr                     = 0u;
        snap.sample_time_ms                = now_ms;
        g_logic.logged_enemy_scan_ready    = false;
        g_logic.logged_enemy_kill_recorded = false;
        snap.phase                         = GamePhase::Unknown;

        bool menu_vis = overlay_vis;
#if IF_HAS_SQUAD_READER
        (void)safe_mem::SafeInvokeVoid([&]() noexcept {
            const auto probe = SquadReader::ProbePauseOrModMenu(GamePhase::Unknown);
            menu_vis = probe.in_menu || overlay_vis;
        }, "Icefeather_NoWorldMenuProbe");
#endif
        snap.in_pause_or_mod_menu = menu_vis;
        UpdateKillHudHideKeyToggle(cfg, fg_window, menu_vis);
        snap.kill_hud_hidden_by_key = g_logic.kill_hud_hidden_by_key;
        snap.ctrl_held              = raw_ctrl_held;
        snap.tab_held               = raw_tab_held;
#if IF_HAS_TACTICAL_ACTIONS
        if (!safe_mem::SafeInvokeVoid([&]() noexcept {
                g_tactical_actions.SyncPhaseAndAudio(GamePhase::Unknown, cfg, dt_f);
            }, "Icefeather_TacticalSyncNoWorld")) {
            LogFirstLogicSehFault(1u << 3, "TacticalActions::SyncPhaseAndAudio");
        }
#endif
        FinalizeAndPublishFrame(snap, cfg_mut, dt_f, false, true);
        return;
    }

    // 侦测到新世界实例挂载（如刚从主菜单进入舰桥，或从舰桥空投切入星球地图）
    if (live_world_ptr != g_logic.last_world_ptr) {
        g_logic.last_world_ptr             = live_world_ptr;
        g_logic.force_full_refresh         = true;
        g_logic.logged_enemy_scan_ready    = false;
        g_logic.logged_enemy_kill_recorded = false;
        g_logic.prev_minimap_open_for_scan = false;
        g_logic.defer_empty_scan_next_tick = false;
        g_logic.was_bridge_low_power       = false;
        g_logic.last_publish_digest.valid  = false;
        ResetWorldStateInSubmodules(true, g_logic.tick_counter);
        snap.threat_count                 = 0;
        snap.qscan_count                  = 0;
        snap.qscan_active                 = false;
        snap.nearby_alive_enemy_count     = 0;
        snap.empty_weapon_count           = 0;
        snap.closest_threat_m             = 9999.0f;
        snap.view_proj_valid              = false;
        snap.mvp_window_expired           = false;
        snap.minimap_view                 = NativeMinimapViewState{};
        snap.empty_gear_scanned_by_reader = false;
    }

    // 6. 计算本帧分频采集掩码（结合 `00` 页子模块总开关；单开 04 空弹雷达也必须采集相机矩阵与 Tab 小地图视图！）
    const bool mod_squad_on  = config::IsSquadModuleActive(cfg);
    const bool mod_qscan_on  = cfg.master.enabled && cfg.master.mod_squad && cfg.qscan.enabled;
    const bool mod_kill_on   = config::IsKillModuleActive(cfg);
    const bool mod_prox_on   = config::IsProximityModuleActive(cfg);
    const bool mod_eagle_on  = config::IsEagleModuleActive(cfg);
    const bool mod_empty_on  =
        config::IsEmptyModuleActive(cfg) ||
        (cfg.master.enabled && cfg.master.mod_empty && cfg.empty.show_all_own_gear);
    const bool mod_supply_on = config::IsSupplyModuleActive(cfg);

    float vp_w = 1920.0f;
    float vp_h = 1080.0f;
    const std::uint64_t packed_vp = g_atomic_viewport_wh.load(std::memory_order_relaxed);
    if (packed_vp != 0u) {
        UnpackViewportWH(packed_vp, vp_w, vp_h);
    }

    const bool scheduled_kill_stats =
        ((g_logic.tick_counter % kKillStatsStrideTicks) == 0u);
    const bool scheduled_empty_scan =
        (((g_logic.tick_counter + kEmptyWeaponsPhaseOffset) % kEmptyWeaponsStrideTicks) == 0u) ||
        g_logic.defer_empty_scan_next_tick;

    bool due_kill_stats = g_logic.force_full_refresh || scheduled_kill_stats;
    bool due_empty_scan = false;
    if (g_logic.force_full_refresh) {
        due_empty_scan                     = true;
        g_logic.defer_empty_scan_next_tick = false;
    } else if (scheduled_empty_scan) {
        if (due_kill_stats) {
            // 常规帧若恰好与击杀统计同帧命中，顺延 1 帧避免单帧叠加重扫描
            g_logic.defer_empty_scan_next_tick = true;
            due_empty_scan                     = false;
        } else {
            g_logic.defer_empty_scan_next_tick = false;
            due_empty_scan                     = true;
        }
    }

    const bool want_squad_or_tactical =
        mod_squad_on || mod_qscan_on || mod_eagle_on || mod_supply_on || mod_kill_on;
    const bool want_enemies_or_kills =
        mod_prox_on || mod_eagle_on || mod_qscan_on || mod_kill_on || mod_empty_on;

    if (snap.phase == GamePhase::Unknown) {
        snap.phase = GamePhase::ShipBridge;
    }

    // 舰桥低功耗路径前置判定：仅在已稳定处于舰桥且无演示/无预览/无 MVP 10s 尾显时启用；
    // 启用期间每帧仍执行轻量 ReadGamePhase + ProbePauseOrModMenu，阶段跃迁/ESC/Tab/测试开关 0 帧延迟响应！
    const bool has_active_demo_now =
        (g_logic.kill_demo_remaining_sec > 0.0f) ||
        (g_logic.empty_demo_remaining_sec > 0.0f) ||
        (g_logic.qscan_demo_remaining_sec > 0.0f) ||
        (g_logic.test_toast_wall_sec > 0.0f);
    const bool mvp_banner_active_now =
        !snap.mvp_window_expired &&
        std::isfinite(snap.mvp_show_remaining_sec) &&
        (snap.mvp_show_remaining_sec > 0.0f);
    const bool bridge_low_power_cfg =
        cfg.master.hide_in_bridge &&
        !cfg.squad.preview_mock_data &&
        !has_active_demo_now &&
        !mvp_banner_active_now;
    const bool try_bridge_low_power_probe =
        !g_logic.force_full_refresh &&
        (g_logic.prev_phase == GamePhase::ShipBridge) &&
        bridge_low_power_cfg;

    // 6A. [独立护盾 1] SquadReader：阶段、菜单暂停状态与 4 人小队/坐标采样
    bool squad_ok                = true;
    bool bridge_low_power_active = false;
    readers::PauseMenuProbeResult menu_probe{};
#if IF_HAS_SQUAD_READER
    squad_ok = safe_mem::SafeInvokeVoid([&]() noexcept {
        if (try_bridge_low_power_probe) {
            const GamePhase probed_phase = SquadReader::ReadGamePhase();
            if (probed_phase == GamePhase::ShipBridge) {
                bridge_low_power_active = true;
                const bool due_bridge_squad =
                    ((g_logic.tick_counter % kBridgeSquadStrideTicks) == 0u);
                if (due_bridge_squad && (want_squad_or_tactical || mod_prox_on || mod_empty_on)) {
                    InvokeSquadReader(g_squad_reader, snap, cfg, clamped_dt);
                    menu_probe = SquadReader::GetLastPauseMenuProbe();
                    if (snap.phase != GamePhase::ShipBridge) {
                        bridge_low_power_active = false;
                    }
                } else {
                    snap.phase                = probed_phase;
                    menu_probe                = SquadReader::ProbePauseOrModMenu(probed_phase);
                    snap.in_pause_or_mod_menu = menu_probe.in_menu;
                }
            } else if (want_squad_or_tactical || mod_prox_on || mod_empty_on) {
                // 阶段已跃迁（如刚离开舰桥进入空投/战斗），立即当帧全量采样，零延迟！
                InvokeSquadReader(g_squad_reader, snap, cfg, clamped_dt);
                menu_probe = SquadReader::GetLastPauseMenuProbe();
            } else {
                snap.phase                = probed_phase;
                menu_probe                = SquadReader::ProbePauseOrModMenu(probed_phase);
                snap.in_pause_or_mod_menu = menu_probe.in_menu;
            }
        } else if (want_squad_or_tactical || mod_prox_on || mod_empty_on) {
            InvokeSquadReader(g_squad_reader, snap, cfg, clamped_dt);
            menu_probe = SquadReader::GetLastPauseMenuProbe();
        } else {
            snap.phase                = SquadReader::ReadGamePhase();
            menu_probe                = SquadReader::ProbePauseOrModMenu(snap.phase);
            snap.in_pause_or_mod_menu = menu_probe.in_menu;
        }
    }, "Icefeather_SquadReader");
    if (!squad_ok) {
        bridge_low_power_active = false;
        LogFirstLogicSehFault(1u << 0, "SquadReader");
    }
#else
    (void)want_squad_or_tactical;
    (void)try_bridge_low_power_probe;
#endif
    const bool leaving_bridge_low_power = g_logic.was_bridge_low_power && !bridge_low_power_active;
    g_logic.was_bridge_low_power        = bridge_low_power_active;
    if (leaving_bridge_low_power) {
        g_logic.force_full_refresh         = true;
        g_logic.defer_empty_scan_next_tick = false;
        due_kill_stats                     = true;
        due_empty_scan                     = true;
    } else if (bridge_low_power_active) {
        g_logic.defer_empty_scan_next_tick = false;
    }
    snap.sample_time_ms = now_ms;
    snap.world_ptr      = live_world_ptr;

    // 每帧稳定更新原生 Tab 小地图只读视图与矩阵 (ReadNativeMinimapView)，并在打开 Tab 小地图瞬间立即触发一次装备扫描
#if IF_HAS_EQUIPMENT_READER
    if (snap.phase == GamePhase::InMission) {
        const bool mm_invoke_ok = safe_mem::SafeInvokeVoid([&]() noexcept {
            (void)InvokeReadNativeMinimapView(g_equipment_reader, snap.minimap_view, vp_w, vp_h);
        }, "Icefeather_MinimapView");
        if (!mm_invoke_ok) {
            snap.minimap_view = NativeMinimapViewState{};
            LogFirstLogicSehFault(1u << 6, "EquipmentReader::ReadNativeMinimapView");
        }
    } else {
        snap.minimap_view = NativeMinimapViewState{};
    }
#else
    snap.minimap_view = NativeMinimapViewState{};
#endif
    const bool minimap_just_opened =
        snap.minimap_view.map_open && !g_logic.prev_minimap_open_for_scan;
    g_logic.prev_minimap_open_for_scan = snap.minimap_view.map_open;
    if (minimap_just_opened) {
        g_logic.defer_empty_scan_next_tick = false;
    }
    const bool want_empty_scan =
        !bridge_low_power_active && mod_empty_on && (due_empty_scan || minimap_just_opened);

    // 合并宿主叠加层可见性至 6-bit 掩码的 bit5 (kPauseMask_OverlayVis = 0x20)
    // 门控铁律：打开局内原生 Tab 战术小地图期间（且未打开 ESC 暂停菜单 Menu891 与宿主叠加层面板），
    //           绝不误判为 in_pause_or_mod_menu，确保 EquipmentReader 采集与 04 小地图红标叠加 100% 畅通！
    const std::uint32_t final_trigger_mask =
        menu_probe.trigger_mask | (overlay_vis ? readers::kPauseMask_OverlayVis : 0u);
    const bool esc_or_overlay_open =
        overlay_vis || ((menu_probe.trigger_mask & readers::kPauseMask_Menu891) != 0u);
    const bool in_native_tab_minimap =
        (snap.phase == GamePhase::InMission) && snap.minimap_view.map_open && !esc_or_overlay_open;
    const bool final_in_menu =
        !in_native_tab_minimap && (menu_probe.in_menu || overlay_vis);
    snap.in_pause_or_mod_menu = final_in_menu;
    snap.ctrl_held            = snap.ctrl_held || raw_ctrl_held;
    snap.tab_held             = snap.tab_held || raw_tab_held;

    // [诊断日志 1A: 阶段变化]（严格首轮 + 状态跃迁 + >= 1500ms 限频，绝不刷屏）
    const bool phase_changed = !g_logic.has_logged_first_phase || (snap.phase != g_logic.prev_logged_phase);
    if (phase_changed) {
        g_logic.has_logged_first_phase = true;
        const GamePhase old_phase = g_logic.prev_logged_phase;
        g_logic.prev_logged_phase = snap.phase;
        if (g_logic.last_phase_diag_log_ms == 0u || (now_ms - g_logic.last_phase_diag_log_ms) >= 1500u) {
            g_logic.last_phase_diag_log_ms = now_ms;
            if (g_host && g_host->LogFmt) {
#if IF_HAS_SQUAD_READER
                const auto pdiag = SquadReader::GetLastPhaseDiagnostics();
                g_host->LogFmt(
                    HOST_LOG_INFO,
                    kPluginId,
                    "[冰羽绫纱][阶段变化] %s(%u) -> %s(%u) | main_ctx=%u mode_act=%u mode_id=%u mission_act=%u stage=%u root_scr=%u top_scr=%u modal=%u",
                    PhaseToString(old_phase), static_cast<unsigned>(old_phase),
                    PhaseToString(snap.phase), static_cast<unsigned>(snap.phase),
                    static_cast<unsigned>(pdiag.main_ctx_phase),
                    static_cast<unsigned>(pdiag.mode_active),
                    static_cast<unsigned>(pdiag.mode_id),
                    static_cast<unsigned>(pdiag.mission_active),
                    static_cast<unsigned>(pdiag.mission_stage),
                    static_cast<unsigned>(pdiag.root_screen),
                    static_cast<unsigned>(pdiag.top_screen),
                    static_cast<unsigned>(pdiag.modal_primary));
#else
                g_host->LogFmt(
                    HOST_LOG_INFO,
                    kPluginId,
                    "[冰羽绫纱][阶段变化] %s(%u) -> %s(%u)",
                    PhaseToString(old_phase), static_cast<unsigned>(old_phase),
                    PhaseToString(snap.phase), static_cast<unsigned>(snap.phase));
#endif
            }
        }
    }

    // [诊断日志 1B: 菜单门控变化]（带 6-bit 触发位含 OverlayVis bit5，严格首轮 + 状态跃迁 + >= 1500ms 限频）
    const bool menu_changed =
        !g_logic.has_logged_first_menu ||
        (final_in_menu != g_logic.prev_logged_in_menu) ||
        (final_trigger_mask != g_logic.prev_logged_menu_mask);
    if (menu_changed) {
        g_logic.has_logged_first_menu = true;
        g_logic.prev_logged_in_menu   = final_in_menu;
        g_logic.prev_logged_menu_mask = final_trigger_mask;
        if (g_logic.last_menu_diag_log_ms == 0u || (now_ms - g_logic.last_menu_diag_log_ms) >= 1500u) {
            g_logic.last_menu_diag_log_ms = now_ms;
            if (g_host && g_host->LogFmt) {
                const int m891   = (final_trigger_mask & readers::kPauseMask_Menu891) != 0u ? 1 : 0;
                const int modal  = (final_trigger_mask & readers::kPauseMask_Modal) != 0u ? 1 : 0;
                const int hud24e = (final_trigger_mask & readers::kPauseMask_Hud24E399) != 0u ? 1 : 0;
                const int uitop  = (final_trigger_mask & readers::kPauseMask_UiTop) != 0u ? 1 : 0;
                const int frui   = (final_trigger_mask & readers::kPauseMask_Frui) != 0u ? 1 : 0;
                const int ovvis  = (final_trigger_mask & readers::kPauseMask_OverlayVis) != 0u ? 1 : 0;
                g_host->LogFmt(
                    HOST_LOG_INFO,
                    kPluginId,
                    "[冰羽绫纱][菜单门控变化] in_menu=%d | mask=0x%02X(M891=%d Modal=%d Hud24E=%d UiTop=%d FRUI=%d OvVis=%d) | modal_p=%u modal_s=%u top_scr=%u",
                    final_in_menu ? 1 : 0,
                    static_cast<unsigned>(final_trigger_mask & 0x3Fu),
                    m891, modal, hud24e, uitop, frui, ovvis,
                    static_cast<unsigned>(menu_probe.modal_primary),
                    static_cast<unsigned>(menu_probe.modal_secondary),
                    static_cast<unsigned>(menu_probe.top_screen));
            }
        }
    }

    // 00 击杀热键严格在 overlay_vis / IsChatInputActive() / in_pause_or_mod_menu 确定之后采样
    UpdateKillHudHideKeyToggle(cfg, fg_window, snap.in_pause_or_mod_menu);
    snap.kill_hud_hidden_by_key = g_logic.kill_hud_hidden_by_key;

    // 6B. [独立护盾 2] VanillaHudHider：传入最新无锁渲染回传 SquadHudDrawFeedback，闭环决定隐藏或紧急恢复原版 HUD
    const SquadHudDrawFeedback draw_feedback = g_draw_feedback_channel.Read();
#if IF_HAS_VANILLA_HUD_HIDER
    const bool hider_ok = safe_mem::SafeInvokeVoid([&]() noexcept {
        if constexpr (requires { g_vanilla_hider.Tick(snap, cfg, dt_f, draw_feedback); }) {
            g_vanilla_hider.Tick(snap, cfg, dt_f, draw_feedback);
        } else {
            g_vanilla_hider.Tick(snap, cfg, dt_f);
        }
    }, "Icefeather_VanillaHudHider");
    if (!hider_ok) {
        LogFirstLogicSehFault(1u << 4, "VanillaHudHider");
    } else {
        const std::size_t hidden_cnt   = QueryVanillaHiddenWidgetCount(g_vanilla_hider);
        const bool        mc_active    = QueryVanillaMainContextOverride(g_vanilla_hider);
        const bool        hider_active = (hidden_cnt > 0u || mc_active);
        const bool        want_hide_now =
            (snap.phase == GamePhase::InMission) &&
            !snap.in_pause_or_mod_menu &&
            config::IsSquadModuleActive(cfg) &&
            (cfg.squad.hide_original_hud || cfg.squad.full_hide_original_hud);
        const bool fallback_restored = want_hide_now && !hider_active;

        if (!g_logged_vanilla_hider_active && hider_active) {
            g_logged_vanilla_hider_active = true;
            if (g_host && g_host->LogFmt) {
                const char* mode_label =
                    cfg.squad.full_hide_original_hud ? "全隐藏" :
                    (cfg.squad.hide_original_hud ? "部分隐藏" : "仅隐藏队友");
                g_host->LogFmt(
                    HOST_LOG_INFO,
                    kPluginId,
                    "[冰羽绫纱][原版HUD隐藏自检] 首轮生效 | 模式=%s | 已隐藏节点数=%zu | MainContext4态接管=%s",
                    mode_label,
                    hidden_cnt,
                    mc_active ? "已激活(1)" : "未激活(0)");
            }
        }

        // [修复 2568-2590 BUG] 状态跃迁立刻无条件更新，仅对 LogFmt 独立限频 1500ms，杜绝吞帧卡死
        const bool state_changed =
            !g_logic.has_prev_hider_state ||
            (hider_active != g_logic.prev_hider_active) ||
            (fallback_restored != g_logic.prev_hider_fallback_restored);
        if (state_changed) {
            g_logic.has_prev_hider_state         = true;
            g_logic.prev_hider_active            = hider_active;
            g_logic.prev_hider_fallback_restored = fallback_restored;
            if (fallback_restored &&
                (g_logic.last_hider_diag_log_ms == 0u || (now_ms - g_logic.last_hider_diag_log_ms) >= 1500u)) {
                g_logic.last_hider_diag_log_ms = now_ms;
                if (g_host && g_host->LogFmt) {
                    g_host->LogFmt(
                        HOST_LOG_WARN,
                        kPluginId,
                        "[冰羽绫纱][原版HUD隐藏状态] 局内异常/未绘制回退放行原版HUD | local_drawn=%d team_drawn=%d fb_world=0x%llx snap_world=0x%llx age=%llums",
                        draw_feedback.local_card_drawn ? 1 : 0,
                        draw_feedback.teammate_cards_drawn ? 1 : 0,
                        static_cast<unsigned long long>(draw_feedback.world_ptr),
                        static_cast<unsigned long long>(snap.world_ptr),
                        static_cast<unsigned long long>(
                            (now_ms >= draw_feedback.draw_time_ms) ? (now_ms - draw_feedback.draw_time_ms) : 0u));
                }
            }
        }
    }
#endif

    // 切回舰桥或未知阶段时重置本场任务的一次性击杀诊断日志标志；
    // 注意：preview_mock_data 不在此处覆写 working_snapshot，而是在 FinalizeAndPublishFrame 副本层叠加
    if (snap.phase == GamePhase::ShipBridge || snap.phase == GamePhase::Unknown) {
        g_logic.logged_enemy_scan_ready    = false;
        g_logic.logged_enemy_kill_recorded = false;
    }

    // 若刚从舰桥进入新一场地面实战任务，重置任务计时器
    if (snap.phase == GamePhase::InMission) {
        if (g_logic.prev_phase == GamePhase::ShipBridge || g_logic.prev_phase == GamePhase::Unknown) {
            snap.mission_time_sec              = 0.0f;
            g_logic.logged_enemy_scan_ready    = false;
            g_logic.logged_enemy_kill_recorded = false;
        } else {
            snap.mission_time_sec += dt_f;
        }
    }

    // 6C. [独立护盾 3] EquipmentReader：三槽武器弹药/热量、全系列背包与地面空弹/全本人装备扫描
    //     舰桥低功耗路径完全跳过 EquipmentReader 采样，零额外内存读取
    bool equip_ok = true;
#if IF_HAS_EQUIPMENT_READER
    if (!bridge_low_power_active && (want_squad_or_tactical || mod_empty_on)) {
        if (want_empty_scan) {
            snap.empty_gear_scanned_by_reader = false;
        }
        equip_ok = safe_mem::SafeInvokeVoid([&]() noexcept {
            InvokeEquipmentReader(g_equipment_reader, snap, cfg, want_empty_scan, vp_w, vp_h);
        }, "Icefeather_EquipmentReader");
        if (!equip_ok) {
            LogFirstLogicSehFault(1u << 1, "EquipmentReader");
        }
    }
#endif
    if (!mod_empty_on || bridge_low_power_active) {
        snap.empty_weapon_count           = 0;
        snap.empty_gear_scanned_by_reader = false;
    }

    // 6D. [独立护盾 4] WorldEnemiesReader：实时相机矩阵、视口纵横比提示、威胁扫描与击杀明细/MVP
    //     舰桥低功耗路径（非 MVP 尾显、非演示）完全跳过 WorldEnemiesReader 扫描与相机矩阵读取
    bool enemies_invoke_ok = true;
    bool enemies_read_ok   = true;
#if IF_HAS_WORLD_ENEMIES_READER
    if (!bridge_low_power_active && want_enemies_or_kills) {
        enemies_invoke_ok = safe_mem::SafeInvokeVoid([&]() noexcept {
            enemies_read_ok = InvokeEnemiesReader(
                g_enemies_reader,
                snap,
                cfg,
                due_kill_stats,
                clamped_dt,
                vp_w,
                vp_h);
        }, "Icefeather_EnemiesReader");
        if (!enemies_invoke_ok) {
            LogFirstLogicSehFault(1u << 2, "WorldEnemiesReader");
        }
        if (!enemies_invoke_ok || !enemies_read_ok) {
            snap.view_proj_valid = false;
            snap.qscan_count     = 0;
            snap.qscan_active    = false;
        }
    } else if (bridge_low_power_active) {
        snap.threat_count             = 0;
        snap.closest_threat_m         = 9999.0f;
        snap.nearby_alive_enemy_count = 0;
        snap.view_proj_valid          = false;
        snap.qscan_count              = 0;
        snap.qscan_active             = false;
    }
    // 每场任务最多输出 2 条一次性击杀明细实时诊断日志，绝不刷屏
    if (enemies_invoke_ok && snap.phase == GamePhase::InMission && g_host && g_host->LogFmt) {
        if (!g_logic.logged_enemy_scan_ready || !g_logic.logged_enemy_kill_recorded) {
            const auto diag = g_enemies_reader.GetDiagnostics();
            if (!g_logic.logged_enemy_scan_ready && diag.last_health_active > 0u) {
                g_logic.logged_enemy_scan_ready = true;
                g_host->LogFmt(
                    HOST_LOG_INFO,
                    kPluginId,
                    "[冰羽绫纱][击杀明细首轮自检] 实体扫描活跃=%u | 已识别存活敌=%u | 阵营4B=%s | 尸体组件=%s",
                    static_cast<unsigned>(diag.last_health_active),
                    static_cast<unsigned>(diag.last_classified_alive),
                    diag.faction_view_ok ? "就绪" : "不可用",
                    diag.corpse_view_ok ? "就绪" : "不可用");
            }
            if (!g_logic.logged_enemy_kill_recorded &&
                (diag.total_deaths_detected > 0u || diag.breakdown_rows > 0u)) {
                g_logic.logged_enemy_kill_recorded = true;
                g_host->LogFmt(
                    HOST_LOG_INFO,
                    kPluginId,
                    "[冰羽绫纱][击杀明细捕获自检] 累计死亡=%u | 尸体实锤=%u | 明细行数=%u | 最近击杀=%s",
                    static_cast<unsigned>(diag.total_deaths_detected),
                    static_cast<unsigned>(diag.corpse_confirmed_deaths),
                    static_cast<unsigned>(diag.breakdown_rows),
                    (diag.last_killed_name_zh[0] != '\0') ? diag.last_killed_name_zh : "无");
            }
        }
    }
#else
    (void)want_enemies_or_kills;
#endif
    if (!bridge_low_power_active && mod_empty_on && !want_empty_scan) {
        ReprojectCachedEmptyWeapons(snap);
    }
    if (!mod_prox_on && !mod_eagle_on) {
        snap.threat_count     = 0;
        snap.closest_threat_m = 9999.0f;
    }

    // 6E. [独立护盾 5] TacticalActionsManager：战备、QScan、飞鹰、补给、空弹过滤与 MCI 报警音
    bool tactical_ok = true;
#if IF_HAS_TACTICAL_ACTIONS
    tactical_ok = safe_mem::SafeInvokeVoid([&]() noexcept {
        InvokeTacticalActions(g_tactical_actions, snap, cfg, clamped_dt);
    }, "Icefeather_TacticalActions");
    if (!tactical_ok) {
        LogFirstLogicSehFault(1u << 3, "TacticalActionsManager");
        snap.qscan_count  = 0;
        snap.qscan_active = false;
    }
#endif
    if (!mod_qscan_on) {
        snap.qscan_active = false;
        snap.qscan_count  = 0;
    }
    if (!mod_eagle_on) {
        snap.eagle_rearm_suggested = false;
    }

    // [诊断日志 2: 小队HUD状态]（对接 @w-hud-render / g_draw_feedback_channel，严格首轮 + 状态跃迁 + >= 1500ms 限频）
    const SquadMemberSnapshot* local_m = nullptr;
    for (const auto& m : snap.squad) {
        if (m.valid && m.is_local) {
            local_m = &m;
            break;
        }
    }
    const bool local_valid = (local_m != nullptr && local_m->valid);
    const bool local_alive = (local_m != nullptr && local_m->is_alive);
    const int  local_hp    = local_m != nullptr ? static_cast<int>(std::round(local_m->hp)) : 0;
    const bool local_pos   = (local_m != nullptr && local_m->world_pos_valid);
    const bool sup_valid   = (local_m != nullptr && local_m->support.valid);
    const bool bp_valid    = (local_m != nullptr && local_m->backpack.valid);
    const bool local_drawn = draw_feedback.local_card_drawn;
    const bool squad_has_work =
        (config::IsSquadModuleActive(cfg) ||
         (cfg.master.enabled && cfg.master.mod_squad && cfg.qscan.enabled && snap.qscan_count > 0)) &&
        (snap.squad_count > 0 || snap.qscan_count > 0);

    const bool squad_hud_changed =
        !g_logic.has_logged_first_squad_hud ||
        (local_drawn != g_logic.prev_squad_hud_local_drawn) ||
        (snap.squad_count != g_logic.prev_squad_hud_count) ||
        (local_valid != g_logic.prev_squad_hud_local_valid) ||
        (local_alive != g_logic.prev_squad_hud_local_alive) ||
        (sup_valid != g_logic.prev_squad_hud_sup_valid) ||
        (bp_valid != g_logic.prev_squad_hud_bp_valid);
    if (squad_hud_changed) {
        g_logic.has_logged_first_squad_hud = true;
        g_logic.prev_squad_hud_local_drawn = local_drawn;
        g_logic.prev_squad_hud_count       = snap.squad_count;
        g_logic.prev_squad_hud_local_valid = local_valid;
        g_logic.prev_squad_hud_local_alive = local_alive;
        g_logic.prev_squad_hud_sup_valid   = sup_valid;
        g_logic.prev_squad_hud_bp_valid    = bp_valid;
        if (g_logic.last_squad_hud_diag_log_ms == 0u || (now_ms - g_logic.last_squad_hud_diag_log_ms) >= 1500u) {
            g_logic.last_squad_hud_diag_log_ms = now_ms;
            if (g_host && g_host->LogFmt) {
                g_host->LogFmt(
                    HOST_LOG_INFO,
                    kPluginId,
                    "[冰羽绫纱][小队HUD状态] has_work=%d | squad_cnt=%d | local(valid=%d alive=%d hp=%d pos=%d) | sup_valid=%d bp_valid=%d | local_drawn=%d",
                    squad_has_work ? 1 : 0,
                    static_cast<int>(snap.squad_count),
                    local_valid ? 1 : 0,
                    local_alive ? 1 : 0,
                    local_hp,
                    local_pos ? 1 : 0,
                    sup_valid ? 1 : 0,
                    bp_valid ? 1 : 0,
                    local_drawn ? 1 : 0);
            }
        }
    }

    // [诊断日志 3: QScan首轮/状态自检]（对接 @w-qscan-tact + @w-enemies-cam，严格首轮 + 状态跃迁 + >= 1500ms 限频）
#if IF_HAS_TACTICAL_ACTIONS
    const auto qdiag = g_tactical_actions.GetLastQScanDiagnostics();
#if IF_HAS_WORLD_ENEMIES_READER
    const auto cam_diag = g_enemies_reader.GetDiagnostics();
#endif
    const bool qscan_drawn = draw_feedback.qscan_drawn;
    const bool reason_changed =
        (qdiag.abort_reason != g_logic.prev_qscan_abort_reason) &&
        (g_logic.prev_qscan_abort_reason == nullptr || qdiag.abort_reason == nullptr ||
         std::strcmp(g_logic.prev_qscan_abort_reason, qdiag.abort_reason) != 0);
    const bool qscan_changed =
        !g_logic.has_logged_first_qscan ||
        (qdiag.qscan_active != g_logic.prev_qscan_active) ||
        (snap.qscan_count != g_logic.prev_qscan_count) ||
        (qscan_drawn != g_logic.prev_qscan_drawn) ||
        reason_changed ||
        (qdiag.used_cam_origin != g_logic.prev_qscan_used_cam_origin);
    if (qscan_changed) {
        g_logic.has_logged_first_qscan      = true;
        g_logic.prev_qscan_active           = qdiag.qscan_active;
        g_logic.prev_qscan_count            = snap.qscan_count;
        g_logic.prev_qscan_drawn            = qscan_drawn;
        g_logic.prev_qscan_abort_reason     = qdiag.abort_reason;
        g_logic.prev_qscan_used_cam_origin = qdiag.used_cam_origin;
        if (g_logic.last_qscan_diag_log_ms == 0u || (now_ms - g_logic.last_qscan_diag_log_ms) >= 1500u) {
            g_logic.last_qscan_diag_log_ms = now_ms;
            if (g_host && g_host->LogFmt) {
#if IF_HAS_WORLD_ENEMIES_READER
                const bool  vp_ok      = cam_diag.camera_ok && snap.view_proj_valid;
                const char* cam_reason = cam_diag.camera_reject_reason;
#else
                const bool  vp_ok      = snap.view_proj_valid;
                const char* cam_reason = vp_ok ? "ok" : "no_cam";
#endif
                g_host->LogFmt(
                    HOST_LOG_INFO,
                    kPluginId,
                    "[冰羽绫纱][QScan状态自检] on=%d auto=%d active=%d | vp_ok=%d(reason=%s abort=%s) | health_live_cnt=%u alive_en=%u matched=%u in_range=%u tracked=%u emitted=%u | drawn=%d",
                    qdiag.qscan_enabled ? 1 : 0,
                    qdiag.auto_scan ? 1 : 0,
                    qdiag.qscan_active ? 1 : 0,
                    vp_ok ? 1 : 0,
                    cam_reason ? cam_reason : "null",
                    qdiag.abort_reason ? qdiag.abort_reason : "null",
                    static_cast<unsigned>(qdiag.health_live_cnt),
                    static_cast<unsigned>(qdiag.alive_enemies),
                    static_cast<unsigned>(qdiag.matched_enemies),
                    static_cast<unsigned>(qdiag.in_range_cnt),
                    static_cast<unsigned>(qdiag.tracked_cnt),
                    static_cast<unsigned>(qdiag.emitted_cnt),
                    qscan_drawn ? 1 : 0);
            }
        }
    }

    // [诊断日志 4: 飞鹰重装自检]（对接 @w-eagle-re-fix EagleRearmDiagnostics，严格首轮 + 状态跃迁 + >= 1500ms 独立限频）
    const EagleRearmDiagnostics ediag = QueryEagleRearmDiagnostics(g_tactical_actions, snap, cfg, local_m);
    const bool eagle_reason_changed =
        (ediag.block_reason != g_logic.prev_eagle_diag_block_reason) &&
        (g_logic.prev_eagle_diag_block_reason == nullptr || ediag.block_reason == nullptr ||
         std::strcmp(g_logic.prev_eagle_diag_block_reason, ediag.block_reason) != 0);
    const bool eagle_seq_changed =
        (ediag.seq_state != g_logic.prev_eagle_diag_seq_state) &&
        (g_logic.prev_eagle_diag_seq_state == nullptr || ediag.seq_state == nullptr ||
         std::strcmp(g_logic.prev_eagle_diag_seq_state, ediag.seq_state) != 0);
    const bool eagle_diag_changed =
        !g_logic.has_logged_first_eagle ||
        (ediag.eagle_enabled != g_logic.prev_eagle_diag_enabled) ||
        (ediag.local_slot_count != g_logic.prev_eagle_diag_slot_cnt) ||
        (ediag.eagle_count != g_logic.prev_eagle_diag_count) ||
        (ediag.has_rearm_row != g_logic.prev_eagle_diag_has_rearm_row) ||
        (ediag.rearm_cooling != g_logic.prev_eagle_diag_cooling) ||
        (ediag.bomb_500kg_uses != g_logic.prev_eagle_diag_500kg_uses) ||
        (ediag.total_uses != g_logic.prev_eagle_diag_total_uses) ||
        (ediag.suggested != g_logic.prev_eagle_diag_suggested) ||
        (ediag.triggered_count != g_logic.prev_eagle_diag_trig_cnt) ||
        eagle_reason_changed ||
        eagle_seq_changed;
    if (eagle_diag_changed) {
        g_logic.has_logged_first_eagle        = true;
        g_logic.prev_eagle_diag_enabled       = ediag.eagle_enabled;
        g_logic.prev_eagle_diag_slot_cnt      = ediag.local_slot_count;
        g_logic.prev_eagle_diag_count         = ediag.eagle_count;
        g_logic.prev_eagle_diag_has_rearm_row = ediag.has_rearm_row;
        g_logic.prev_eagle_diag_cooling       = ediag.rearm_cooling;
        g_logic.prev_eagle_diag_500kg_uses    = ediag.bomb_500kg_uses;
        g_logic.prev_eagle_diag_total_uses    = ediag.total_uses;
        g_logic.prev_eagle_diag_suggested     = ediag.suggested;
        g_logic.prev_eagle_diag_trig_cnt      = ediag.triggered_count;
        g_logic.prev_eagle_diag_block_reason  = ediag.block_reason;
        g_logic.prev_eagle_diag_seq_state     = ediag.seq_state;
        if (g_logic.last_eagle_diag_log_ms == 0u || (now_ms - g_logic.last_eagle_diag_log_ms) >= 1500u) {
            g_logic.last_eagle_diag_log_ms = now_ms;
            if (g_host && g_host->LogFmt) {
                g_host->LogFmt(
                    HOST_LOG_INFO,
                    kPluginId,
                    "[冰羽绫纱][飞鹰重装自检] on=%d | slots=%d eagles=%d rearm_row=%d cooling=%d | 500kg=%d/%d total=%d/%d | nearby=%d/%d | suggest=%d trig=%u | reason=%s seq=%s",
                    ediag.eagle_enabled ? 1 : 0,
                    static_cast<int>(ediag.local_slot_count),
                    static_cast<int>(ediag.eagle_count),
                    ediag.has_rearm_row ? 1 : 0,
                    ediag.rearm_cooling ? 1 : 0,
                    static_cast<int>(ediag.bomb_500kg_uses),
                    static_cast<int>(ediag.bomb_500kg_max),
                    static_cast<int>(ediag.total_uses),
                    static_cast<int>(ediag.total_max),
                    static_cast<int>(ediag.nearby_enemies),
                    static_cast<int>(ediag.enemy_limit),
                    ediag.suggested ? 1 : 0,
                    static_cast<unsigned>(ediag.triggered_count),
                    ediag.block_reason ? ediag.block_reason : "null",
                    ediag.seq_state ? ediag.seq_state : "null");
            }
        }
    }
#endif

    // [诊断日志 5: 空弹雷达自检]（对接 @w-minimap-re NativeMinimapViewState & EmptySupportWeaponItem，严格首轮 + 状态跃迁 + >= 1500ms 独立限频）
    {
        const bool         mm_open       = snap.minimap_view.map_open;
        const bool         mm_matrix_ok  = snap.minimap_view.matrix_valid;
        const bool         mm_ready      = snap.minimap_view.hud_visible && snap.minimap_view.ready;
        const float        tab_max_dist  = std::clamp(cfg.empty.minimap_max_distance_m, 10.0f, 150.0f);
        const std::int32_t clamped_ew_n  = std::clamp(
            snap.empty_weapon_count, std::int32_t{0}, static_cast<std::int32_t>(kMaxEmptySupportWeapons));
        std::int32_t       own_gear_cnt  = 0;
        std::int32_t       empty_cnt     = 0;
        std::int32_t       tab_50m_cnt   = 0;
        for (std::int32_t i = 0; i < clamped_ew_n; ++i) {
            const EmptySupportWeaponItem& item = snap.empty_weapons[i];
            if (!item.is_teammate) {
                ++own_gear_cnt;
            }
            if (item.is_empty) {
                ++empty_cnt;
                const bool  owner_allowed = item.is_teammate ? cfg.empty.show_teammate_empty : cfg.empty.enabled;
                const float eff_tab_dist  = (std::isfinite(item.minimap_dist_2d_m) && item.minimap_dist_2d_m >= 0.0f)
                    ? item.minimap_dist_2d_m
                    : item.distance_m;
                if (owner_allowed &&
                    std::isfinite(eff_tab_dist) &&
                    eff_tab_dist >= 0.0f &&
                    eff_tab_dist <= tab_max_dist) {
                    ++tab_50m_cnt;
                }
            }
        }

        if (mm_matrix_ok && !g_logic.logged_first_minimap_valid_sample) {
            g_logic.logged_first_minimap_valid_sample = true;
            if (g_host && g_host->LogFmt) {
                const float eff_det = (snap.minimap_view.raw_det != 0.0f)
                    ? snap.minimap_view.raw_det
                    : (snap.minimap_view.xx * snap.minimap_view.yy - snap.minimap_view.xy * snap.minimap_view.yx);
                g_host->LogFmt(
                    HOST_LOG_INFO,
                    kPluginId,
                    "[冰羽绫纱][Tab小地图首帧采样] affine=%d tx=%.2f ty=%.2f | cx=%.2f cy=%.2f r=%.2f | scale=%.6g det=%.6g | m=[%.5g,%.5g;%.5g,%.5g]",
                    snap.minimap_view.has_affine_origin ? 1 : 0,
                    static_cast<double>(snap.minimap_view.tx),
                    static_cast<double>(snap.minimap_view.ty),
                    static_cast<double>(snap.minimap_view.cx),
                    static_cast<double>(snap.minimap_view.cy),
                    static_cast<double>(snap.minimap_view.radius),
                    static_cast<double>(snap.minimap_view.scale),
                    static_cast<double>(eff_det),
                    static_cast<double>(snap.minimap_view.xx),
                    static_cast<double>(snap.minimap_view.xy),
                    static_cast<double>(snap.minimap_view.yx),
                    static_cast<double>(snap.minimap_view.yy));
            }
        } else if (snap.phase != GamePhase::InMission) {
            g_logic.logged_first_minimap_valid_sample = false;
        }

        const std::uint8_t mm_fail_stage = snap.minimap_view.fail_stage;
        const bool empty_radar_changed =
            !g_logic.has_logged_first_empty_radar ||
            (mod_empty_on != g_logic.prev_empty_radar_on) ||
            (mm_open != g_logic.prev_empty_mm_open) ||
            (mm_matrix_ok != g_logic.prev_empty_mm_matrix_valid) ||
            (!mm_matrix_ok && (mm_fail_stage != g_logic.prev_empty_mm_fail_stage)) ||
            (own_gear_cnt != g_logic.prev_empty_own_gear_cnt) ||
            (empty_cnt != g_logic.prev_empty_total_empty_cnt) ||
            (tab_50m_cnt != g_logic.prev_empty_tab_50m_cnt);
        if (empty_radar_changed &&
            (g_logic.last_empty_radar_diag_log_ms == 0u || (now_ms - g_logic.last_empty_radar_diag_log_ms) >= 1500u)) {
            g_logic.has_logged_first_empty_radar = true;
            g_logic.prev_empty_radar_on          = mod_empty_on;
            g_logic.prev_empty_mm_open           = mm_open;
            g_logic.prev_empty_mm_matrix_valid   = mm_matrix_ok;
            g_logic.prev_empty_mm_fail_stage     = mm_fail_stage;
            g_logic.prev_empty_own_gear_cnt      = own_gear_cnt;
            g_logic.prev_empty_total_empty_cnt   = empty_cnt;
            g_logic.prev_empty_tab_50m_cnt       = tab_50m_cnt;
            g_logic.last_empty_radar_diag_log_ms = now_ms;
            if (g_host && g_host->LogFmt) {
                std::uint32_t tracked_hist_cnt = 0u;
#if IF_HAS_EQUIPMENT_READER
                if constexpr (requires { EquipmentReader::GetLastDroppedGearDiagnostics(); }) {
                    tracked_hist_cnt = EquipmentReader::GetLastDroppedGearDiagnostics().tracked_history_count;
                }
#endif
                char matrix_fail_suffix[128]{};
                if (!mm_matrix_ok) {
                    std::snprintf(
                        matrix_fail_suffix,
                        sizeof(matrix_fail_suffix),
                        " matrix_fail=%s(%u) raw(r=%.2f s=%.6g det=%.6g)",
                        MinimapFailStageName(mm_fail_stage),
                        static_cast<unsigned>(mm_fail_stage),
                        static_cast<double>(snap.minimap_view.raw_radius),
                        static_cast<double>(snap.minimap_view.raw_scale),
                        static_cast<double>(snap.minimap_view.raw_det));
                }
                g_host->LogFmt(
                    HOST_LOG_INFO,
                    kPluginId,
                    "[冰羽绫纱][空弹雷达自检] on=%d(mm=%d all_own=%d) | map_open=%d matrix_ok=%d ready=%d%s | tracked=%u own_gear=%d empty=%d tab_in_range=%d(<=%.0fm) | total_items=%d",
                    mod_empty_on ? 1 : 0,
                    cfg.empty.minimap_enabled ? 1 : 0,
                    cfg.empty.show_all_own_gear ? 1 : 0,
                    mm_open ? 1 : 0,
                    mm_matrix_ok ? 1 : 0,
                    mm_ready ? 1 : 0,
                    matrix_fail_suffix,
                    static_cast<unsigned>(tracked_hist_cnt),
                    static_cast<int>(own_gear_cnt),
                    static_cast<int>(empty_cnt),
                    static_cast<int>(tab_50m_cnt),
                    static_cast<double>(tab_max_dist),
                    static_cast<int>(clamped_ew_n));
            }
        }
    }

    // [诊断日志 6: 重甲警报音频自检]（对接 @r2-audio-play ProximityAudioDiagnostics，严格首轮 + 状态跃迁 + >= 1500ms 独立限频）
#if IF_HAS_TACTICAL_ACTIONS
    {
        const ProximityAudioDiagnostics pdiag = QueryProximityAudioDiagnostics(g_tactical_actions, cfg);
        const bool prox_audio_changed =
            !g_logic.has_logged_first_prox_audio ||
            (pdiag.normal_src != g_logic.prev_prox_audio_normal_src) ||
            (pdiag.boss_src != g_logic.prev_prox_audio_boss_src) ||
            (pdiag.active_track != g_logic.prev_prox_audio_active_track) ||
            (pdiag.play_phase != g_logic.prev_prox_audio_play_phase) ||
            (pdiag.mci_ok != g_logic.prev_prox_audio_mci_ok) ||
            (pdiag.playsound_fallback != g_logic.prev_prox_audio_ps_fallback) ||
            (pdiag.boss_enabled != g_logic.prev_prox_audio_boss_enabled) ||
            (pdiag.normal_ready != g_logic.prev_prox_audio_normal_ready) ||
            (pdiag.boss_ready != g_logic.prev_prox_audio_boss_ready) ||
            (pdiag.vol_mode != g_logic.prev_prox_audio_vol_mode) ||
            (pdiag.last_mci_err != g_logic.prev_prox_audio_last_err);
        if (prox_audio_changed &&
            (g_logic.last_prox_audio_diag_log_ms == 0u || (now_ms - g_logic.last_prox_audio_diag_log_ms) >= 1500u)) {
            g_logic.has_logged_first_prox_audio  = true;
            g_logic.prev_prox_audio_normal_src   = pdiag.normal_src;
            g_logic.prev_prox_audio_boss_src     = pdiag.boss_src;
            g_logic.prev_prox_audio_active_track = pdiag.active_track;
            g_logic.prev_prox_audio_play_phase   = pdiag.play_phase;
            g_logic.prev_prox_audio_mci_ok       = pdiag.mci_ok;
            g_logic.prev_prox_audio_ps_fallback  = pdiag.playsound_fallback;
            g_logic.prev_prox_audio_boss_enabled = pdiag.boss_enabled;
            g_logic.prev_prox_audio_normal_ready = pdiag.normal_ready;
            g_logic.prev_prox_audio_boss_ready   = pdiag.boss_ready;
            g_logic.prev_prox_audio_vol_mode     = pdiag.vol_mode;
            g_logic.prev_prox_audio_last_err     = pdiag.last_mci_err;
            g_logic.last_prox_audio_diag_log_ms  = now_ms;
            if (g_host && g_host->LogFmt) {
                g_host->LogFmt(
                    HOST_LOG_INFO,
                    kPluginId,
                    "[冰羽绫纱][重甲警报音频自检] on=%d boss_on=%d | normal_src=%s(%u,ready=%d) boss_src=%s(%u,ready=%d) | active_track=%s(%u,phase=%u) | mci_ok=%d playsound_fallback=%d | vol_mode=%d(vol=%d%%) err=%u",
                    mod_prox_on ? 1 : 0,
                    pdiag.boss_enabled ? 1 : 0,
                    ProxAudioSourceName(pdiag.normal_src),
                    static_cast<unsigned>(pdiag.normal_src),
                    pdiag.normal_ready ? 1 : 0,
                    ProxAudioSourceName(pdiag.boss_src),
                    static_cast<unsigned>(pdiag.boss_src),
                    pdiag.boss_ready ? 1 : 0,
                    ProxAudioTrackName(pdiag.active_track),
                    static_cast<unsigned>(pdiag.active_track),
                    static_cast<unsigned>(pdiag.play_phase),
                    pdiag.mci_ok ? 1 : 0,
                    pdiag.playsound_fallback ? 1 : 0,
                    static_cast<int>(pdiag.vol_mode),
                    static_cast<int>(pdiag.vol_pct),
                    static_cast<unsigned>(pdiag.last_mci_err));
            }
        }
    }
#endif

    // [诊断日志 7: 缺字动态字库自检]（从 Present 线程原子发布通道无锁消费，零跨线程数据竞争；且仅在 >= 1500ms 冷却通过后才更新上次状态，绝不吞掉稳态跃迁）
#if IF_HAS_D3D12_TEX_MANAGER
    {
        const FallbackGlyphDiagnostics fdiag =
            UnpackFallbackGlyphDiagnostics(g_atomic_fallback_glyph_diag.load(std::memory_order_acquire));
        const bool fb_glyph_changed =
            !g_logic.has_logged_first_fallback_glyph ||
            (fdiag.atlas_ready != g_logic.prev_fb_glyph_atlas_ready) ||
            (fdiag.last_upload_ok != g_logic.prev_fb_glyph_upload_ok) ||
            (fdiag.srv_allocated != g_logic.prev_fb_glyph_srv_alloc) ||
            (fdiag.cached_glyphs != g_logic.prev_fb_glyph_cached) ||
            (fdiag.prewarmed_glyphs != g_logic.prev_fb_glyph_prewarmed);
        if (fb_glyph_changed &&
            (g_logic.last_fb_glyph_diag_log_ms == 0u || (now_ms - g_logic.last_fb_glyph_diag_log_ms) >= 1500u)) {
            g_logic.has_logged_first_fallback_glyph = true;
            g_logic.prev_fb_glyph_atlas_ready       = fdiag.atlas_ready;
            g_logic.prev_fb_glyph_upload_ok         = fdiag.last_upload_ok;
            g_logic.prev_fb_glyph_srv_alloc         = fdiag.srv_allocated;
            g_logic.prev_fb_glyph_cached            = fdiag.cached_glyphs;
            g_logic.prev_fb_glyph_prewarmed         = fdiag.prewarmed_glyphs;
            g_logic.last_fb_glyph_diag_log_ms       = now_ms;
            if (g_host && g_host->LogFmt) {
                g_host->LogFmt(
                    HOST_LOG_INFO,
                    kPluginId,
                    "[冰羽绫纱][缺字动态字库自检] atlas_ready=%d srv_alloc=%d upload_ok=%d | cached=%u prewarmed=%u",
                    fdiag.atlas_ready ? 1 : 0,
                    fdiag.srv_allocated ? 1 : 0,
                    fdiag.last_upload_ok ? 1 : 0,
                    static_cast<unsigned>(fdiag.cached_glyphs),
                    static_cast<unsigned>(fdiag.prewarmed_glyphs));
            }
        }
    }
#endif

#if IF_HAS_WORLD_ENEMIES_READER
    // MVP 评选与 10 秒倒计时由 WorldEnemiesReader 独占驱动（单一真相，绝不重复扣减 dt）；
    // 仅在击杀模块关闭时清零残留显示字段
    if (!mod_kill_on) {
        snap.mvp_slot_index         = -1;
        snap.kill_mvp_slot          = -1;
        snap.heavy_mvp_slot         = -1;
        snap.mvp_show_remaining_sec = 0.0f;
        snap.mvp_window_expired     = false;
    }
#else
    if (due_kill_stats || snap.phase == GamePhase::PostMissionMvp || snap.mvp_show_remaining_sec > 0.0f) {
        UpdateSquadMvpEvaluationFallback(snap, dt_f);
    }
#endif

    if (squad_ok && equip_ok && (!want_enemies_or_kills || (enemies_invoke_ok && enemies_read_ok)) && tactical_ok) {
        g_logic.force_full_refresh = false;
    }

    // 7. 追踪飞鹰自动重装 / 自动补给计数上升沿，维持 3.5 秒瞬态吐司渲染窗口
    if (snap.eagle_rearm_triggered_count != g_logic.prev_eagle_count ||
        snap.auto_supply_triggered_count != g_logic.prev_supply_count) {
        g_logic.prev_eagle_count    = snap.eagle_rearm_triggered_count;
        g_logic.prev_supply_count   = snap.auto_supply_triggered_count;
        g_logic.toast_keepalive_sec = 3.5f;
    } else if (g_logic.toast_keepalive_sec > 0.0f) {
        g_logic.toast_keepalive_sec = std::max(0.0f, g_logic.toast_keepalive_sec - dt_f);
    }

    const bool transient_active =
        (g_logic.toast_keepalive_sec > 0.0f) ||
        (!snap.mvp_window_expired && snap.mvp_show_remaining_sec > 0.0f) ||
        snap.eagle_rearm_suggested;

    // 8. 统一经由 FinalizeAndPublishFrame 叠加演示/测试字段并原子发布至三缓冲，供 D3D12 Present 线程无锁消费；
    //    在舰桥低功耗态或未知阶段非演示态启用 15 帧无变更节流，避免每帧盲拷 28KB 三缓冲
    const bool allow_idle_publish =
        bridge_low_power_active ||
        (snap.phase == GamePhase::Unknown && !cfg_mut.squad.preview_mock_data);
    FinalizeAndPublishFrame(snap, cfg_mut, dt_f, transient_active, allow_idle_publish);
}

// ============================================================================
// 8. 热重载状态保存与恢复 (OnHotReloadSave / OnHotReloadRestore)
// ============================================================================
bool HOST_CALL OnHotReloadSave(void** out_state, std::size_t* out_len) {
    if (!out_state || !out_len) return false;
    *out_state = nullptr;
    *out_len   = 0u;

    // 热重载保存快照前，先强制释放全部模拟按键/停止音频工作线程，并立即 100% 恢复原版 HUD 不透明度与 MainContext 4 态
#if IF_HAS_TACTICAL_ACTIONS
    SafeStopAndShutdownTacticalActions(g_tactical_actions);
#endif
#if IF_HAS_VANILLA_HUD_HIDER
    SafeRestoreAllVanillaHud(g_vanilla_hider);
#endif
    g_draw_feedback_channel.Clear(0u);

    if (!g_host || !g_host->AllocStateBuffer) {
        return false;
    }

    void* raw_buf = g_host->AllocStateBuffer(sizeof(HotReloadStateV1));
    if (!raw_buf) {
        return false;
    }

    auto* saved_ptr = static_cast<HotReloadStateV1*>(raw_buf);
    std::memset(saved_ptr, 0, sizeof(HotReloadStateV1));
    HotReloadStateV1& saved           = *saved_ptr;
    saved.magic                       = kHotReloadMagic;
    saved.version                     = kHotReloadVersion;
    saved.struct_size                 = static_cast<std::uint32_t>(sizeof(HotReloadStateV1));
    saved.reload_generation           = g_logic.reload_generation;
    saved.tick_counter                = g_logic.tick_counter;
    saved.mission_time_sec            = g_logic.working_snapshot.mission_time_sec;
    saved.last_phase                  = g_logic.working_snapshot.phase;
    saved.kill_hud_hidden_by_key      = g_logic.kill_hud_hidden_by_key;
    saved.mvp_window_expired          = g_logic.working_snapshot.mvp_window_expired;
    saved.mvp_slot_index              = g_logic.working_snapshot.mvp_slot_index;
    saved.kill_mvp_slot               = g_logic.working_snapshot.kill_mvp_slot;
    saved.heavy_mvp_slot              = g_logic.working_snapshot.heavy_mvp_slot;
    saved.mvp_show_remaining_sec      = g_logic.working_snapshot.mvp_show_remaining_sec;
    saved.eagle_rearm_triggered_count = g_logic.working_snapshot.eagle_rearm_triggered_count;
    saved.auto_supply_triggered_count = g_logic.working_snapshot.auto_supply_triggered_count;
    saved.enemy_breakdown_count       = g_logic.working_snapshot.enemy_breakdown_count;

    std::memcpy(
        saved.saved_kill_stats,
        g_logic.working_snapshot.kill_stats,
        sizeof(saved.saved_kill_stats));
    std::memcpy(
        saved.saved_enemy_breakdown,
        g_logic.working_snapshot.enemy_breakdown,
        sizeof(saved.saved_enemy_breakdown));
    Settings& cfg_mut_save = config::GetMutable();
    config::SyncDerivedFields(cfg_mut_save);
    saved.saved_settings = cfg_mut_save;
    ClearOneShotTestSwitchesInSettings(saved.saved_settings);

    *out_state = raw_buf;
    *out_len   = sizeof(HotReloadStateV1);

    if (g_host->LogFmt) {
        g_host->LogFmt(
            HOST_LOG_INFO,
            kPluginId,
            "[冰羽绫纱] 热重载保存成功：代数=%u, 帧计数=%llu, 状态大小=%zu 字节（已恢复原版HUD、释放按键/音频并完整保留击杀矩阵与 8 页配置）。",
            saved.reload_generation,
            static_cast<unsigned long long>(saved.tick_counter),
            sizeof(HotReloadStateV1));
    }
    return true;
}

bool HOST_CALL OnHotReloadRestore(const void* state, std::size_t len) {
    if (!state || len < sizeof(HotReloadStateV1)) {
        return false;
    }

    static HotReloadStateV1 s_incoming{};
    HotReloadStateV1& incoming = s_incoming;
    std::memcpy(&incoming, state, sizeof(HotReloadStateV1));
    if (incoming.magic != kHotReloadMagic ||
        incoming.version != kHotReloadVersion ||
        incoming.struct_size != sizeof(HotReloadStateV1)) {
        return false;
    }

    // 1. 恢复内存配置、执行边界净化与派生字段同步，即时回写宿主 ESC 菜单缓存并发布 Present 只读快照
    Settings& cfg_mut = config::GetMutable();
    cfg_mut           = incoming.saved_settings;
    ClearOneShotTestSwitchesInSettings(cfg_mut);
    config::Sanitize(cfg_mut);
    config::SyncSettingsToHost(g_host, cfg_mut);
    config::PublishPresentSettings(cfg_mut);

    // 2. 完整恢复本局累计击杀统计、敌种猎杀矩阵、热键隐藏锁存与战术动作计数
    g_logic.reload_generation      = incoming.reload_generation + 1u;
    g_logic.tick_counter           = incoming.tick_counter;
    g_logic.prev_phase             = incoming.last_phase;
    g_logic.prev_eagle_count       = incoming.eagle_rearm_triggered_count;
    g_logic.prev_supply_count      = incoming.auto_supply_triggered_count;
    g_logic.kill_hud_hidden_by_key     = incoming.kill_hud_hidden_by_key;
    g_logic.force_full_refresh         = true;
    g_logic.defer_empty_scan_next_tick = false;
    g_logic.was_bridge_low_power       = false;
    g_logic.has_cached_gated_cfg       = false;
    g_logic.last_publish_digest.valid  = false;

    WorldHudFrameSnapshot& snap      = g_logic.working_snapshot;
    snap.frame_seq                   = incoming.tick_counter;
    snap.phase                       = incoming.last_phase;
    snap.mission_time_sec            = incoming.mission_time_sec;
    snap.kill_hud_hidden_by_key      = incoming.kill_hud_hidden_by_key;
    snap.mvp_window_expired          = incoming.mvp_window_expired;
    snap.mvp_slot_index              = incoming.mvp_slot_index;
    snap.kill_mvp_slot               = incoming.kill_mvp_slot;
    snap.heavy_mvp_slot              = incoming.heavy_mvp_slot;
    snap.mvp_show_remaining_sec      = incoming.mvp_show_remaining_sec;
    snap.eagle_rearm_triggered_count = incoming.eagle_rearm_triggered_count;
    snap.auto_supply_triggered_count = incoming.auto_supply_triggered_count;
    snap.enemy_breakdown_count       = std::clamp(
        incoming.enemy_breakdown_count,
        std::int32_t{0},
        static_cast<std::int32_t>(kMaxEnemyBreakdownRows));
    std::memcpy(snap.kill_stats, incoming.saved_kill_stats, sizeof(snap.kill_stats));
    std::memcpy(snap.enemy_breakdown, incoming.saved_enemy_breakdown, sizeof(snap.enemy_breakdown));

    g_draw_feedback_channel.Clear();
    g_triple_buffer.BackBuffer() = snap;
    g_triple_buffer.Publish();
    g_atomic_phase.store(static_cast<std::uint8_t>(snap.phase), std::memory_order_relaxed);
    g_atomic_mvp_banner_active.store(
        !snap.mvp_window_expired && snap.mvp_show_remaining_sec > 0.0f,
        std::memory_order_relaxed);

    if (g_host && g_host->LogFmt) {
        g_host->LogFmt(
            HOST_LOG_INFO,
            kPluginId,
            "[冰羽绫纱] 热重载恢复完成：当前第 %u 代实例，累计猎杀矩阵与 8 页配置已 100%% 无损接管。",
            g_logic.reload_generation);
    }
    return true;
}

// ============================================================================
// 9. 插件加载与卸载主控流程 (OnPluginLoad / OnPluginUnload)
// ============================================================================
bool HOST_CALL OnPluginLoad(const HostPluginApiV1* host) {
    if (!host ||
        host->abi_version != HOST_PLUGIN_ABI_VERSION_V1 ||
        host->struct_size < sizeof(HostPluginApiV1)) {
        return false;
    }

    g_host = host;

    // 步骤 1: 绑定插件侧 Dear ImGui 内存分配器至 Windows 进程默认堆 (GetProcessHeap)，
    //         确保与宿主跨 DLL 共享 ImDrawList 扩容 100% 零堆损坏
    render::EnsureProcessHeapAllocatorBound();

    // 步骤 2: 重置运行态、渲染线程缓存与三缓冲快照通道
    g_logic                       = LogicRuntimeState{};
    g_present_cache.Reset();
    g_logged_native_d3d12_tex     = false;
    g_logged_d3d12_upload_diag    = false;
    g_d3d12_upload_diag_attempts  = 0u;
    g_logged_vanilla_hider_active = false;
    g_cached_fg_window            = true;
    g_last_fg_poll_tick           = 0u;
    g_triple_buffer.Reset();
    g_squad_hud.Reset();
    g_kill_hud.Reset();
#if IF_HAS_VANILLA_HUD_HIDER
    g_vanilla_hider.Reset();
#endif
    g_atomic_phase.store(static_cast<std::uint8_t>(GamePhase::Unknown), std::memory_order_relaxed);
    g_atomic_transient_hud_active.store(false, std::memory_order_relaxed);
    g_atomic_mvp_banner_active.store(false, std::memory_order_relaxed);
    g_atomic_test_demo_active.store(false, std::memory_order_release);
    g_atomic_test_demo_mask.store(0u, std::memory_order_release);
    g_atomic_in_pause_or_menu.store(false, std::memory_order_relaxed);
    g_atomic_tab_held.store(false, std::memory_order_relaxed);
    g_atomic_viewport_wh.store(PackViewportWH(1920.0f, 1080.0f), std::memory_order_relaxed);
    g_atomic_fallback_glyph_diag.store(0u, std::memory_order_release);
    g_hud_draw_seh_logged_mask.store(0u, std::memory_order_relaxed);
    g_draw_feedback_channel.Clear(0u);

    // 步骤 3: 加载持久化配置文件 mods/config/icefeather_hud_minimal.ini（不存在时自动生成默认配置）
    Settings& cfg = config::GetMutable();
    config::ResetToDefaults(cfg);
    const bool ini_existed = config::LoadFromIni(cfg);
    config::Sanitize(cfg);
    if (!ini_existed) {
        (void)config::SaveToIni(cfg);
    }
    g_logic.prev_kill_hide_key_choice = cfg.kill.hide_key;

    // 步骤 4: 向宿主设置菜单注册全部 8 个独立中文分类页（156 项可见控件，每页 <= 32 行）
    (void)config::RegisterAllSettings(host, cfg);

    // 步骤 5: 校验 Build b26568081 二进制签名锁，未命中时自动锁定内存读取通道
    g_game_build_ok = safe_mem::VerifyGameDllBuild(host);
    if (!g_game_build_ok && host->LogFmt) {
        host->LogFmt(
            HOST_LOG_WARN,
            kPluginId,
            "[冰羽绫纱] 未检测到受支持的目标引擎构建 (期望 Build b26568081 / 0x6AF322C1)，已自动锁定内存读取通道以保护进程安全。");
    }

    // 步骤 6: 通过抽象宿主接口绑定 HUD 叠加层回调与可选 D3D12 上下文提供器（零特定加载器耦合）
    g_hud_handle         = 0u;
    g_hud_reg_fn         = host->RegisterHudCallback;
    g_hud_unreg_fn       = host->UnregisterHudCallback;
    g_overlay_visible_fn = host->IsOverlayMenuVisible;
    g_has_d3d12_provider =
        (host->d3d12_provider.query_context_fn != nullptr &&
         host->d3d12_provider.alloc_srv_fn != nullptr &&
         host->d3d12_provider.free_srv_fn != nullptr);

    // 步骤 7: 初始化纹理管线（若此时宿主 DX12 尚未就绪，首帧 Present 回调会自动完成上传）
#if IF_HAS_D3D12_TEX_MANAGER
    if (g_has_d3d12_provider) {
        g_tex_manager.SetHostD3D12ContextProvider(host->d3d12_provider);
    } else {
        g_tex_manager.SetHostD3D12ContextProvider(HostD3D12ContextProvider{});
    }
    (void)g_tex_manager.Initialize();
    g_tex_manager.ApplyToRenderers(g_squad_hud, g_kill_hud);
#endif

    g_plugin_ready.store(true, std::memory_order_release);

    if (g_hud_reg_fn != nullptr) {
        HostHudCallbackDescV1 hud_desc{};
        hud_desc.abi_version = HOST_HUD_API_VERSION_V1;
        hud_desc.plugin_id   = kPluginId;
        hud_desc.has_work_fn = &OnHudHasWork;
        hud_desc.draw_fn     = &OnHudDraw;
        hud_desc.user_data   = nullptr;
        hud_desc.z_order     = 20;
        g_hud_handle         = g_hud_reg_fn(&hud_desc);
    }

    if (host->LogFmt) {
        host->LogFmt(
            HOST_LOG_INFO,
            kPluginId,
            "[冰羽绫纱] %s (%s) 加载完成 | 8页中文菜单可见控件=%zu, 隐藏项=%zu | 版本锁=%s | D3D12句柄=%llu",
            kPluginName,
            kPluginVersion,
            config::GetLastRegisteredVisibleCount(),
            config::GetLastRegisteredHiddenCount(),
            g_game_build_ok ? "已通过(b26568081)" : "安全降级",
            static_cast<unsigned long long>(g_hud_handle));
    }
    return true;
}

void HOST_CALL OnPluginUnload(void) {
    // 1. 先关闭就绪原子门禁（seq_cst 顺序锁），阻止新的渲染或逻辑回调进入
    g_plugin_ready.store(false, std::memory_order_seq_cst);
    g_atomic_phase.store(static_cast<std::uint8_t>(GamePhase::Unknown), std::memory_order_relaxed);
    g_atomic_transient_hud_active.store(false, std::memory_order_relaxed);
    g_atomic_mvp_banner_active.store(false, std::memory_order_relaxed);
    g_atomic_test_demo_active.store(false, std::memory_order_release);
    g_atomic_test_demo_mask.store(0u, std::memory_order_release);
    g_atomic_in_pause_or_menu.store(false, std::memory_order_relaxed);
    g_atomic_tab_held.store(false, std::memory_order_relaxed);
    g_atomic_viewport_wh.store(PackViewportWH(1920.0f, 1080.0f), std::memory_order_relaxed);
    g_atomic_fallback_glyph_diag.store(0u, std::memory_order_release);
    g_hud_draw_seh_logged_mask.store(0u, std::memory_order_relaxed);
    g_draw_feedback_channel.Clear(0u);

    // 2. 100% 注销宿主 D3D12 渲染回调，并等待任何已进入 OnHudHasWork/OnHudDraw 的 Present 线程回调退出
    if (g_hud_handle != 0u && g_hud_unreg_fn != nullptr) {
        (void)g_hud_unreg_fn(g_hud_handle);
    }
    constexpr std::uint64_t kHudCallbackDrainTimeoutMs = 2000u;
    const std::uint64_t     drain_start_ms             = ::GetTickCount64();
    while (g_active_hud_callbacks.load(std::memory_order_acquire) != 0u) {
        if ((::GetTickCount64() - drain_start_ms) >= kHudCallbackDrainTimeoutMs) {
            break;
        }
        ::SwitchToThread();
        ::Sleep(1);
    }
    g_hud_handle   = 0u;
    g_hud_reg_fn   = nullptr;
    g_hud_unreg_fn = nullptr;

    // 3. 严格按依赖逆序清理：
    //    (A) 先停 tactical_actions（100% 松开所有已按下扫描码并安全退出音频工作线程/关闭 MCI）
#if IF_HAS_TACTICAL_ACTIONS
    SafeStopAndShutdownTacticalActions(g_tactical_actions);
#endif
    //    (B) 再执行多轮退避还原 g_vanilla_hider + Reset()，恢复原版 HUD 不透明度与 MainContext 4 态
#if IF_HAS_VANILLA_HUD_HIDER
    SafeRestoreAllVanillaHud(g_vanilla_hider);
    g_vanilla_hider.Reset();
#endif

    //    (C) 仅当 Present 线程回调计数彻底归零时才销毁渲染器与 D3D12 纹理状态；
    //        若超过 2000ms 仍有飞行中回调未退出，则保守跳过易引发 UAF 的渲染/纹理销毁并记录清晰诊断日志。
    const std::uint32_t remaining_hud_cbs = g_active_hud_callbacks.load(std::memory_order_acquire);
    const bool          hud_cbs_drained   = (remaining_hud_cbs == 0u);
    if (hud_cbs_drained) {
        g_overlay_visible_fn = nullptr;
        g_has_d3d12_provider = false;

        // 断开并重置全部 UI 渲染器纹理句柄，再销毁 D3D12 多级 Mip SRV 与 GPU 纹理显存（零悬空 SRV）
        g_squad_hud.SetTextures(ui::SquadHudTextures{});
        g_kill_hud.SetTextures(KillAndMarkersHudTextures{});
        g_squad_hud.Reset();
        g_kill_hud.Reset();
#if IF_HAS_D3D12_TEX_MANAGER
        g_tex_manager.Shutdown();
        g_tex_manager.SetHostD3D12ContextProvider(HostD3D12ContextProvider{});
        if constexpr (requires { render::D3D12TexManager::Instance().Shutdown(); }) {
            render::D3D12TexManager::Instance().Shutdown();
        }
#endif
    } else if (g_host && g_host->LogFmt) {
        g_host->LogFmt(
            HOST_LOG_WARN,
            kPluginId,
            "[冰羽绫纱][卸载防UAF] 等待 Present 渲染回调排空超时 (%llums, 仍有 %u 个活跃回调)；"
            "已优先恢复原版 HUD 并保守跳过 g_squad_hud/g_kill_hud/g_tex_manager.Shutdown() 销毁以杜绝 UAF。",
            static_cast<unsigned long long>(kHudCallbackDrainTimeoutMs),
            static_cast<unsigned int>(remaining_hud_cbs));
    } else if (g_host && g_host->Log) {
        g_host->Log(
            HOST_LOG_WARN,
            kPluginId,
            "[冰羽绫纱][卸载防UAF] 等待 Present 渲染回调排空超时 (2000ms)；已恢复原版 HUD 并保守跳过渲染器与 D3D12 状态销毁以杜绝 UAF。");
    }

    // 4. 重置底层逻辑读取器与一次性诊断日志标志（Present 共享缓冲仅在回调彻底排空后重置）
#if IF_HAS_SQUAD_READER
    ResetSubmoduleIfSupported(g_squad_reader);
#endif
#if IF_HAS_EQUIPMENT_READER
    ResetSubmoduleIfSupported(g_equipment_reader);
#endif
#if IF_HAS_WORLD_ENEMIES_READER
    ResetSubmoduleIfSupported(g_enemies_reader);
#endif
    g_logic                       = LogicRuntimeState{};
    g_logged_native_d3d12_tex     = false;
    g_logged_d3d12_upload_diag    = false;
    g_d3d12_upload_diag_attempts  = 0u;
    g_logged_vanilla_hider_active = false;
    if (hud_cbs_drained) {
        g_triple_buffer.Reset();
        g_present_cache.Reset();
    }

    // 5. 将最新配置原子写盘持久化至 mods/config/icefeather_hud_minimal.ini
    config::UnregisterAndSaveOnUnload(config::GetMutable());

    if (hud_cbs_drained) {
        if (g_host && g_host->Log) {
            g_host->Log(
                HOST_LOG_INFO,
                kPluginId,
                "[冰羽绫纱] 插件已按依赖逆序安全卸载（按键/音频线程/原版HUD/多级Mip SRV/内存守卫引用 已全部释放，INI 配置已保存）。");
        }

        // 6. 排空并释放外部内存守卫引用（须位于全部内存读写模块与 Present 回调彻底退出之后）
        safe_mem::ShutdownMemoryGuard();
        g_host = nullptr;
    }

    g_game_build_ok = false;
}

// ============================================================================
// 10. 通用抽象宿主接口 V1 标准插件导出描述符表
//     注意：OnHotReloadSave 使用 host->AllocStateBuffer 分配宿主托管内存，
//     故 OnHotReloadFree 必须保持为 nullptr，由宿主在 Restore 后统一回收！
// ============================================================================
const HostPluginExportsV1 kPluginExports = {
    HOST_PLUGIN_ABI_VERSION_V1,
    static_cast<std::uint32_t>(sizeof(HostPluginExportsV1)),
    kPluginId,
    kPluginName,
    kPluginVersion,
    kPluginAuthor,
    &OnPluginLoad,
    &OnPluginUnload,
    &OnFrameTick,
    &OnHotReloadSave,
    &OnHotReloadRestore,
    nullptr // OnHotReloadFree: 由宿主释放 AllocStateBuffer 分配的内存
};

} // namespace

// ============================================================================
// DLL 唯一公开 C ABI 导出入口与 Win32 模块入口点
// ============================================================================
HOST_PLUGIN_EXPORT const HostPluginExportsV1* HOST_CALL HostPluginQueryV1(const HostPluginApiV1* host) {
    if (!host || host->abi_version != HOST_PLUGIN_ABI_VERSION_V1) {
        return nullptr;
    }
    return &kPluginExports;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID /*lpReserved*/) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        g_self_module = hModule;
        ::DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}
