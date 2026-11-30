#pragma once
#ifndef ICEFEATHER_MODULES_TACTICAL_ACTIONS_HPP_
#define ICEFEATHER_MODULES_TACTICAL_ACTIONS_HPP_

// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: src/modules/tactical_actions.hpp
// 职责:
//   100% 对齐原版 R24 / R6.8 全部战术交互、扫描与声音模块：
//   1. [05 队友] P1~P4 战略配备槽位安全只读提取 (StratagemSlotSnapshot[0..5])；
//   2. [05 队友] 原版 QScan（长按物理 T 键满 1.5s / 周期自动扫描）屏幕敌人标签数据源：
//      支持 5..50 目标上限、重甲优先保留替换、仅扫描重甲过滤、相机前方与视野裁剪；
//   3. [01 声音] 大型敌人靠近循环警报音：
//      完整接入 enemy_01..enemy_35 共 35 种大型敌人独立开关哈希过滤、普通重甲(20/30/40m)
//      与 6 种 Boss(60/80/100m) 独立档位、1.10x 迟滞、1.0s Hold / 3.0s Fade，以及
//      volume_mode (0=off 不碰游戏音量 / 1=fade 仅淡出压低 / 2=all 全程控制并退出必恢复)；
//   4. [06 补给] 智能补给背包（原版全部 32 项配置驱动）：
//      支持 5 类资源（主/副/支援/针剂/手雷）各自条件模式/比例/数量/满载覆盖、保留箱数、
//      零针剂紧急自救绕过普通冷却，以及 SendInput 模拟主键盘 5 键 (scan=0x06) 跨帧 0.12s
//      自动释放、1.5s 消耗确认、0.25s 套件动作互斥锁（切图/菜单/失焦/卸载 100% 兜底释放）；
//   5. [03 飞鹰] 飞鹰冷静期自动补给重装（原版全部 14 项配置驱动）：
//      支持 10s 检查周期、safe_radius_m (50..100m) 内活体敌人数严格 < enemy_limit 门控、
//      8 款飞鹰独立阈值与多飞鹰总次数模式，以及按 input_interval_ms (0..250ms) 步进触发
//      飞鹰重新武装按键序列（随时可安全中断并释放全部按键）；
//   6. [04 地图] 地面未装备空弹支援武器与耗尽背包归属追踪扫描。
// 安全红线:
//   所有引擎内存读取 100% 经由 src/core/safe_mem.hpp 保护封装，零裸指针解引用、零引擎函数硬调。
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "config/settings.hpp"
#include "core/shared_types.hpp"

namespace icefeather {

// ============================================================================
// 1. Build b26568081 战略配备、健康组件与时钟 RVA 常量表
// ============================================================================
namespace tactical_rva {

// 证据 [A]: EagleRearmCooldown @ 0x00679584 (mov rax, [0x02CE14F8]; mov rcx, [rax+0x18]),
//           @ 0x006795F4 (divss xmm0, [0x02247738] = 1000000.0f -> 微秒级单调游戏时钟)
inline constexpr std::uint32_t kGameClockSingletonPtr   = 0x02CE14F8u;

// 证据 [A]: PlayerIter @ 0x0060E9C8 & @ 0x01218DBB (PlayerManager: +0x84 count, +0x2C8+i*0x38 peer_id)
inline constexpr std::uint32_t kPlayerManagerPtr        = 0x02CE1618u;

// 证据 [A]: HealthDamage @ 0x00934360, AliveCheck @ 0x00937E90, ExtRecord @ 0x0058F48A
//           (+0x1020 live_count, +0x1030 map, +0x1048 descriptors*, +0x1058 records, +0x1060 ext)
inline constexpr std::uint32_t kHealthComponentPtr      = 0x02CE1838u;

// 证据 [A]: StratagemLookup @ 0x0060E9C8, @ 0x00678149, @ 0x00679442 (mov r10, [0x02E38188]):
//           +0x2D800 uint32_t holder_count; holder stride = 0x16C0 (+0x00 peer_id, +0x38 state);
//           state + 0x788 entry_count, state + 0x188 entries[] (stride = 0x30)
inline constexpr std::uint32_t kStratagemGlobalRootPtr  = 0x02E38188u;

// 证据 [A]: LocalPeerId @ 0x01161DE0 (+0xB398), SquadSlotRows @ 0x01218A86 (+0x16390 / +0x16398)
inline constexpr std::uint32_t kLocalUserSingletonPtr   = 0x02E38228u;

// 证据 [A]: StratagemCheck @ 0x00678190 (lea rsi, [0x031870E0]),
//           GetCode @ 0x005A0B80 (+0x40 code_ptr, +0x48 code_len), GetCooldown @ 0x00886C63 (+0x68 base_cd)
inline constexpr std::uint32_t kStratagemInfoPtrTable   = 0x031870E0u;

// 证据 [A]: EntityLookup @ 0x00E699C2 (EntitySystemRoot: +0xF1C978 entity_map, +0xF349E0 descriptors)
inline constexpr std::uint32_t kEntitySystemRootPtr     = 0x02CE41B8u;

// 证据 [A]: FactionComponentManager @ 0x00653EBB (+0x12050 map, +0x12078 rows, stride 4B)
inline constexpr std::uint32_t kFactionComponentPtr     = 0x02CE1E78u;

// 证据 [A]: GetUpgradedMaxUses @ 0x008869E0 / @ 0x0120DF90 (舰桥升级弹药/飞鹰次数加成只读解析):
//           StatModManager (*0x02CE2040, +0x3930 count, +0x3938 rows stride 16B, type==0x11B),
//           PlayerProgression (*0x02E38230, +0xD1D0C..+0xD1D48, +0xB9CE4, +0x1D70 stat 0x5001F746),
//           StatModHashTable (0x02CA2DB0, 44 * 0x30) & StatModOpTable (0x02CC5C90, +0x28 fval, +0x2C op)
inline constexpr std::uint32_t kStatModManagerPtr       = 0x02CE2040u;
inline constexpr std::uint32_t kPlayerProgressionPtr    = 0x02E38230u;
inline constexpr std::uint32_t kStatModHashTable        = 0x02CA2DB0u;
inline constexpr std::uint32_t kStatModOpTable          = 0x02CC5C90u;

} // namespace tactical_rva

// ============================================================================
// 1.5 QScan 只读诊断快照（POD，供主控首轮/状态变更日志诊断输出）
// ============================================================================
struct QScanDiagnostics {
    bool          qscan_enabled{false};
    bool          auto_scan{false};
    bool          qscan_active{false};
    bool          phase_ok{false};
    bool          menu_ok{false};
    bool          used_cam_origin{false};
    bool          origin_ok{false};
    std::uint32_t health_live_cnt{0u};
    std::uint32_t alive_enemies{0u};
    std::uint32_t matched_enemies{0u};
    std::uint32_t in_range_cnt{0u};
    std::uint32_t tracked_cnt{0u};
    std::uint32_t emitted_cnt{0u};
    const char*   abort_reason{"not_run"};
};
static_assert(std::is_trivially_copyable_v<QScanDiagnostics>,
              "QScanDiagnostics 必须保持 trivially copyable POD");
static_assert(std::is_standard_layout_v<QScanDiagnostics>,
              "QScanDiagnostics 必须保持 standard layout POD");

// ============================================================================
// 2. 战略配备、原版交互动作、QScan 扫描与警报音频总控管理器 (TacticalActionsManager)
// ============================================================================
class TacticalActionsManager {
public:
    TacticalActionsManager() noexcept = default;
    ~TacticalActionsManager() noexcept;

    TacticalActionsManager(const TacticalActionsManager&) = delete;
    TacticalActionsManager& operator=(const TacticalActionsManager&) = delete;

    // ------------------------------------------------------------------------
    // 主帧步进入口（对齐 src/main.cpp InvokeTacticalActions 第一优先级签名）：
    //   - 每帧首步无条件排空/释放任何到期的模拟按键（5 键 / 战备方向键 / Ctrl），绝不卡键；
    //   - 当 phase == GamePhase::InMission 时驱动战备提取、QScan 扫描、飞鹰自动重装、
    //     补给包 32 项智能自用、空弹装备雷达以及 35 种敌人距离警报与里程碑音效；
    //   - 当 phase != GamePhase::InMission 或模块关闭时平滑停止 MCI 警报并还原系统音量。
    // ------------------------------------------------------------------------
    void Tick(
        WorldHudFrameSnapshot& io_snapshot,
        const Settings& cfg,
        float dt_sec) noexcept;

    void Update(
        WorldHudFrameSnapshot& io_snapshot,
        const Settings& cfg,
        float dt_sec) noexcept {
        Tick(io_snapshot, cfg, dt_sec);
    }

    void Process(
        WorldHudFrameSnapshot& io_snapshot,
        const Settings& cfg,
        float dt_sec) noexcept {
        Tick(io_snapshot, cfg, dt_sec);
    }

    // 仅同步阶段与音频/模拟按键释放生命周期
    void SyncPhaseAndAudio(
        GamePhase current_phase,
        const Settings& cfg,
        float dt_sec) noexcept;

    // 重置全部内部状态、释放所有挂起按键、安全退出异步音频线程关闭 MCI 并恢复进程原音量
    void Reset() noexcept;
    // 切换世界或离开实时世界时清空跨局残留（QScan 追踪、自动补给待确认、空弹属主缓存、战备冷却锁存与飞鹰台账）
    void ResetWorldState() noexcept;
    void Shutdown() noexcept;

    // ------------------------------------------------------------------------
    // 纯只读静态提取接口（供离线单元测试或外部独立查询）
    // ------------------------------------------------------------------------
    struct LocalStratagemExtras {
        bool                   found{false};
        bool                   eagle_rearming{false};
        float                  eagle_rearm_rem_sec{0.0f};
        bool                   has_rearm_row{false};
        StratagemSlotSnapshot* all_slots{nullptr};
        std::size_t            all_slots_cap{0u};
        std::size_t            all_slots_count{0u};
    };

    static bool ReadSquadStratagems(WorldHudFrameSnapshot& io_snapshot) noexcept;
    static bool ReadSquadStratagems(
        WorldHudFrameSnapshot& io_snapshot,
        LocalStratagemExtras* out_local_extras) noexcept;

    static bool ReadPlayerStratagemsByPeerId(
        std::uint64_t peer_id,
        StratagemSlotSnapshot (&out_slots)[kMaxStratagemSlots],
        bool* out_eagle_rearming = nullptr,
        float* out_eagle_rearm_rem_sec = nullptr,
        bool* out_has_rearm_row = nullptr) noexcept;

    // ------------------------------------------------------------------------
    // 独立音效控制与单元测试静音/按键模拟拦截接口
    // ------------------------------------------------------------------------
    void PlayHeavyMilestoneChime(float volume_0_1) noexcept;
    void PlayStratagemReadySnap() noexcept;
    void PlayTestProximitySound(bool is_boss, const Settings& cfg) noexcept;
    void PlayTestHeavyNoticeChime(const Settings& cfg) noexcept;
    void PlayTestReadySnap(const Settings& cfg) noexcept;
    void StopAllAudio() noexcept;

    static void SetAudioMutedForTesting(bool muted) noexcept;
    [[nodiscard]] static bool IsAudioMutedForTesting() noexcept;

    using ScanKeySenderFn = bool(*)(std::uint16_t scan_code, bool key_up) noexcept;
    static void SetInputInjectionMutedForTesting(bool muted) noexcept;
    [[nodiscard]] static bool IsInputInjectionMutedForTesting() noexcept;
    static void SetScanKeySenderForTesting(ScanKeySenderFn fn) noexcept;
    // 单元测试专用前台状态覆写：-1=系统真实检测（默认），0=强制失焦，1=强制前台
    static void SetForegroundOverrideForTesting(int state) noexcept;
    // 单元测试专用飞鹰键位覆写（全部传 0 恢复默认/自动读取 input_settings.config）
    static void SetEagleKeyBindingsForTesting(
        std::uint16_t open_scan,
        bool open_toggle,
        std::uint16_t up_scan,
        std::uint16_t right_scan,
        std::uint16_t down_scan,
        std::uint16_t left_scan) noexcept;

    [[nodiscard]] std::size_t GetHeldScanKeyCountForTesting() const noexcept {
        return held_scancode_count_;
    }
    [[nodiscard]] std::size_t GetPendingReleaseScanKeyCountForTesting() const noexcept;
    [[nodiscard]] bool IsAudioWorkerRunningForTesting() const noexcept;
    [[nodiscard]] bool IsProximityAudioPendingForTesting() const noexcept {
        return prox_mci_pending_;
    }
    [[nodiscard]] std::uint64_t GetProxAudioReqSeqForTesting() const noexcept {
        return prox_mci_req_seq_;
    }
    [[nodiscard]] std::uint64_t GetProxAudioAckSeqForTesting() const noexcept;
    [[nodiscard]] std::size_t GetRetiredWaveOutStreamCountForTesting() const noexcept;
    [[nodiscard]] std::size_t GetLoadedProximityPcmBytesForTesting() const noexcept;
    [[nodiscard]] bool IsProximityNormalPcmLoadedForTesting() const noexcept;
    [[nodiscard]] bool IsProximityBossPcmLoadedForTesting() const noexcept;
    [[nodiscard]] std::uint64_t GetProxPcmOpReqSeqForTesting() const noexcept {
        return prox_pcm_op_req_seq_;
    }
    [[nodiscard]] std::uint64_t GetProxPcmOpAckSeqForTesting() const noexcept;
    static void SetForceWaveOutOpenFailForTesting(bool force_fail) noexcept;
    static void SetForceProxPlayFailForTesting(bool force_fail) noexcept;
    [[nodiscard]] static std::uint32_t GetBuiltinBeepCountForTesting() noexcept;
    static void ResetBuiltinBeepCountForTesting() noexcept;
    void RefreshProximityAudioDiagnosticsForTesting(const Settings& cfg) noexcept {
        RefreshProximityAudioDiagnostics(cfg);
    }
    [[nodiscard]] QScanDiagnostics GetLastQScanDiagnostics() const noexcept {
        return last_qscan_diag_;
    }
    [[nodiscard]] EagleRearmDiagnostics GetLastEagleDiagnostics() const noexcept {
        return last_eagle_diag_;
    }
    [[nodiscard]] ProximityAudioDiagnostics GetLastProximityAudioDiagnostics() const noexcept {
        return last_prox_diag_;
    }

    // 单元测试辅助：显式触发受管扫描码按下/全释放/待释放重试，便于验证 KeyUp 失败保留台账与恢复重试
    bool PressScanKeyForTesting(std::uint16_t scan_code) noexcept {
        return PressManagedScanKey(scan_code);
    }
    bool ReleaseAllScanKeysForTesting() noexcept {
        return ReleaseAllManagedScanKeys();
    }
    bool RetryPendingScanKeyReleasesForTesting() noexcept {
        return RetryPendingScanKeyReleases();
    }

private:
    struct AsyncAudioWorker;
    struct ManagedScanKey {
        std::uint16_t scan_code{0u};
        bool          pending_release{false};
    };
    static constexpr std::size_t kMaxHeldScanCodes           = 8u;
    static constexpr std::size_t kMaxReadyTrackSlots         = 32u;
    static constexpr int         kUnloadKeyReleaseMaxAttempts = 16;

    // 本机战备冷却就绪边沿追踪槽
    struct LocalSlotTrack {
        std::uint64_t stratagem_hash{0};
        bool          was_cooling{false};
        bool          initialized{false};
    };

    // 本局曾装备过的支援武器/背包追踪槽（用于检测丢弃地面后的空弹/空包实体）
    struct TrackedGearEntry {
        std::uint32_t entity_id{0};
        std::uint32_t linked_pack_id{0};
        std::uint16_t miss_frames{0};
        bool          used{false};
        bool          is_backpack{false};
        bool          owner_is_local{false};
    };
    static constexpr std::size_t kMaxTrackedGear = 32u;

    // QScan 追踪槽（对齐原版 src_05_squad.lua q.entries / q.order）
    struct QScanTrackedEntry {
        bool          active{false};
        bool          is_heavy{false};
        std::uint8_t  tier{0};
        std::uint32_t entity_id{0};
        std::uint32_t unit_ref_raw{0};
        std::uint32_t network_id{0};
        std::uintptr_t desc_ptr{0};
        std::uint64_t type_hash{0};
        float         world_pos[3]{};
        float         distance_m{0.0f};
        float         hp{0.0f};
        float         hp_max{1.0f};
        double        pos_fail_since{-1.0}; // 瞬态位置解析失败宽限起始时间 (<0 表示当前有效)
        char          name_zh[48]{};
        char          name_en[48]{};
    };

    // 飞鹰单型号最大容量观测记忆（区分机库升级前后 500kg 1发 vs 2发等）
    struct EagleObservedMax {
        std::uint32_t kind{0};
        std::int32_t  max_uses{0};
    };

    // 共享动作互斥锁归属枚举（对齐原版 __suite_action 0.25s 锁）
    enum class SuiteActionOwner : std::uint8_t {
        None   = 0,
        Supply = 1,
        Eagle  = 2,
    };

    // 距离警报音轨位掩码（按需解码/按需释放）
    static constexpr std::uint8_t kProxTrackMaskNormal = 0x01u;
    static constexpr std::uint8_t kProxTrackMaskBoss   = 0x02u;
    static constexpr std::uint8_t kProxTrackMaskAll    = 0x03u;

    // 零成本音频源元数据探测快照（仅 FindResourceW+SizeofResource 或外置路径存在性，0 触页 / 0 PCM 堆占用）
    struct ProxAudioMetadataProbe {
        bool         probed{false};
        std::uint8_t normal_src{ProxAudioSrc_None};
        std::uint8_t boss_src{ProxAudioSrc_None};
        bool         has_ext_normal{false};
        bool         has_ext_boss{false};
        bool         has_ext_tail{false};
        bool         has_rcdata_normal{false};
        bool         has_rcdata_boss{false};
        bool         has_disk_cache_normal{false};
        bool         has_disk_cache_boss{false};
    };

    // 距离警报音轨枚举
    enum class ProxTrackKind : std::uint8_t {
        None   = 0,
        Normal = 1, // 普通重型 (audio_embedded.wav)
        Boss   = 2, // 巨型 Boss (au11dio_embedded.wav)
    };

    // 距离警报播放状态机枚举
    enum class ProxPlayPhase : std::uint8_t {
        Idle    = 0,
        Playing = 1,
        Holding = 2, // 离开范围后维持 1.0s
        Fading  = 3, // 淡出阶段 3.0s
    };

    bool AcquireSuiteAction(SuiteActionOwner who) noexcept;
    void ReleaseSuiteAction(SuiteActionOwner who) noexcept;

    void EraseHeldScanKeyAt(std::size_t index) noexcept;
    void SyncHeldFlagsFromLedger() noexcept;
    bool PressManagedScanKey(std::uint16_t scan_code) noexcept;
    bool ReleaseManagedScanKey(std::uint16_t scan_code) noexcept;
    bool RetryPendingScanKeyReleases() noexcept;
    bool RetryManagedKeyReleasesWithBackoff(int max_attempts) noexcept;
    bool ReleaseAllManagedScanKeys() noexcept;
    [[nodiscard]] bool HasPendingScanKeyReleases() const noexcept;

    void ReleasePendingKey5IfDue(bool force_now) noexcept;
    void AbortEagleInputSequence() noexcept;
    void StepEagleInputSequence(
        WorldHudFrameSnapshot& io_snapshot,
        const SquadMemberSnapshot* local_member,
        const Settings& cfg,
        bool input_blocked) noexcept;

    void UpdateLocalReadySnap(
        const SquadMemberSnapshot* local_member,
        const Settings& cfg) noexcept;

    std::int32_t RefreshAliveEnemiesAndEagleCount(
        const WorldHudFrameSnapshot& snap,
        const SquadMemberSnapshot* local_member,
        float eagle_radius_m) noexcept;

    void UpdateEagleRearmAdvisor(
        WorldHudFrameSnapshot& io_snapshot,
        const SquadMemberSnapshot* local_member,
        bool eagle_rearming_now,
        bool has_rearm_row,
        const Settings& cfg,
        float dt_sec,
        bool input_blocked) noexcept;

    void UpdateAutoSupplyAdvisor(
        WorldHudFrameSnapshot& io_snapshot,
        const SquadMemberSnapshot* local_member,
        const Settings& cfg,
        float dt_sec,
        bool input_blocked) noexcept;

    void UpdateQScanTargets(
        WorldHudFrameSnapshot& io_snapshot,
        const SquadMemberSnapshot* local_member,
        const Settings& cfg,
        float dt_sec) noexcept;

    void ClearQScanTracking(WorldHudFrameSnapshot* opt_snap = nullptr) noexcept;

    void UpdateEmptyWeaponDistances(
        WorldHudFrameSnapshot& io_snapshot,
        const SquadMemberSnapshot* local_member,
        const Settings& cfg) noexcept;

    void UpdateHeavyMilestoneAudio(
        const WorldHudFrameSnapshot& snapshot,
        const SquadMemberSnapshot* local_member,
        const Settings& cfg) noexcept;

    void UpdateProximityAlertAudio(
        const WorldHudFrameSnapshot& snapshot,
        const SquadMemberSnapshot* local_member,
        const Settings& cfg,
        float dt_sec) noexcept;

    bool StartOrSwitchProxTrack(ProxTrackKind kind, const Settings& cfg) noexcept;
    void StepTestProximityPreviewTimer(const Settings& cfg, float safe_dt) noexcept;
    void ApplyProxProcessVolume(int target_pct, int volume_mode) noexcept;
    void RestoreProxProcessVolume() noexcept;
    void StopProxMciDevice() noexcept;
    void EnsureProximityMetadataProbed() noexcept;
    void WarmupProximityAudioPaths(const Settings& cfg) noexcept;
    void ReleaseProximityPcmTracks(std::uint8_t track_mask) noexcept;
    void RefreshProximityAudioDiagnostics(const Settings& cfg) noexcept;

    AsyncAudioWorker* EnsureAudioWorker() noexcept;
    void StopAndJoinAudioWorker() noexcept;

    // --- 内部单线程运行态字段 ---
    double           elapsed_sec_{0.0};
    GamePhase        last_phase_{GamePhase::Unknown};
    std::uintptr_t   last_health_mgr_{0u};
    std::uintptr_t   last_world_ptr_{0u};
    bool             world_awaiting_valid_snap_{false};

    // 统一已按下扫描码台账（确保失焦/菜单/关开关/切世界/卸载 100% 补发 KEYUP；若 KeyUp 失败则保留台账持续重试）
    ManagedScanKey   held_scancodes_[kMaxHeldScanCodes]{};
    std::size_t      held_scancode_count_{0u};

    // 套件级动作互斥锁（防止自动补给 5 键与飞鹰搓招在同一时刻互相抢键）
    SuiteActionOwner action_owner_{SuiteActionOwner::None};
    double           action_cooldown_until_{0.0};

    // 本人战备就绪响指追踪（覆盖自选、共享补给、增援与任务赠送战备）
    LocalSlotTrack        local_strat_tracks_[kMaxReadyTrackSlots]{};
    StratagemSlotSnapshot local_ready_slots_[kMaxReadyTrackSlots]{};
    std::size_t           local_ready_slot_count_{0u};
    bool                  strat_baseline_primed_{false};

    // 全队战备 4 帧稳态分频缓存（首次/切换/飞鹰动作期必读，跳过帧平滑按 safe_dt 递减冷却）
    StratagemSlotSnapshot cached_squad_stratagems_[kMaxSquadMembers][kMaxStratagemSlots]{};
    std::uint64_t         cached_squad_peers_[kMaxSquadMembers]{};
    bool                  cached_squad_valid_[kMaxSquadMembers]{};
    bool                  strat_cache_valid_{false};
    bool                  cached_local_eagle_rearming_{false};
    float                 cached_local_eagle_rearm_cd_{0.0f};
    bool                  cached_local_has_rearm_row_{false};
    std::uint32_t         strat_read_skip_frames_{0u};

    // 06 智能补给包状态机与主键盘 5 键 (scan=0x06) 跨帧释放状态
    bool             key5_pressed_{false};
    double           key5_release_at_{0.0};
    bool             supply_has_low_since_{false};
    double           supply_low_since_{0.0};
    double           supply_next_attempt_at_{0.0};
    double           supply_last_consumed_at_{-1.0};
    bool             supply_pending_{false};
    std::int32_t     supply_pending_before_boxes_{0};
    std::uint32_t    supply_pending_pack_entity_{0u};
    double           supply_pending_sent_at_{0.0};
    std::uint32_t    supply_last_avatar_id_{0};

    // 03 飞鹰自动补给检查周期与战备方向键步进状态机
    EagleObservedMax eagle_maxima_[12]{};
    std::uint64_t    eagle_last_peer_{0};
    double           eagle_next_check_at_{0.0};
    double           eagle_retry_after_{0.0};
    bool             eagle_pending_confirm_{false};
    bool             eagle_pending_saw_rearm_{false};
    std::uint32_t    eagle_pending_kind_{0};
    std::int32_t     eagle_pending_uses_{0};
    float            eagle_pending_cd_baseline_{0.0f};
    double           eagle_pending_sent_at_{0.0};
    bool             eagle_prev_suggested_{false};
    // 飞鹰按键步进作业
    bool             eagle_job_active_{false};
    bool             eagle_ctrl_down_{false};
    bool             eagle_open_toggle_{false};
    bool             eagle_open_tap_held_{false};
    bool             eagle_open_menu_waited_{false};
    std::uint16_t    eagle_open_scan_{0x001Du};
    std::uint16_t    eagle_held_dir_scan_{0};
    std::uint16_t    eagle_dir_scans_[4]{0x0011u, 0x0020u, 0x001Fu, 0x001Eu}; // Up, Right, Down, Left
    std::uint8_t     eagle_code_dirs_[12]{};
    std::uint8_t     eagle_code_len_{0};
    std::uint8_t     eagle_code_idx_{0};
    double           eagle_step_next_at_{0.0};
    double           eagle_job_deadline_{0.0};
    double           eagle_open_sent_at_{0.0};
    double           eagle_binds_next_refresh_at_{0.0};
    bool             eagle_binds_loaded_{false};
    std::uint32_t    eagle_job_chosen_kind_{0};
    std::int32_t     eagle_job_chosen_uses_{0};
    EagleRearmDiagnostics last_eagle_diag_{};

    // 05 QScan（长按 T 1.5s / 自动扫描）追踪表与游标
    QScanTrackedEntry qscan_entries_[kMaxQScanTargets]{};
    std::size_t       qscan_entry_count_{0u};
    std::uint32_t     qscan_discovery_cursor_{0u};
    std::size_t       qscan_track_refresh_idx_{0u};
    bool              qscan_active_{false};
    bool              qscan_had_targets_{false};
    bool              qscan_first_round_done_{false};
    bool              qscan_t_holding_{false};
    bool              qscan_wait_t_release_{false};
    double            qscan_t_hold_start_{0.0};
    bool              qscan_prev_auto_mode_{false};
    float             qscan_prev_auto_period_{10.0f};
    double            qscan_auto_next_at_{0.0};
    double            qscan_next_discovery_at_{0.0};
    std::uintptr_t    qscan_last_health_mgr_{0u};
    std::uintptr_t    qscan_cached_faction_health_mgr_{0u};
    std::uintptr_t    qscan_cached_faction_mgr_{0u};
    std::uintptr_t    qscan_cached_faction_rows_{0u};
    bool              qscan_cached_faction_valid_{false};
    std::uint32_t     qscan_cached_faction_ttl_{0u};
    std::uint32_t     qscan_track_refresh_phase_{0u};
    std::uint32_t     qscan_sweep_alive_{0u};
    std::uint32_t     qscan_sweep_matched_{0u};
    std::uint32_t     qscan_sweep_in_range_{0u};
    std::uint32_t     qscan_last_alive_enemies_{0u};
    std::uint32_t     qscan_last_matched_enemies_{0u};
    std::uint32_t     qscan_last_in_range_cnt_{0u};
    QScanDiagnostics  last_qscan_diag_{};

    // 04 地面空弹支援武器/空背包追踪环形缓冲
    TrackedGearEntry tracked_gear_[kMaxTrackedGear]{};
    std::size_t      tracked_gear_cursor_{0u};

    // 02 重甲每 10 击杀里程碑播报追踪
    std::int32_t     last_local_heavy_kills_{-1};
    double           next_heavy_chime_time_{0.0};
    bool             heavy_chime_warmed_{false};

    // 01 距离接近警报异步音频工作线程与状态机（主线程零阻塞 HWAVEOUT 双缓冲 / MCI / PlaySoundW）
    AsyncAudioWorker*         audio_worker_{nullptr};
    ProxTrackKind             prox_active_track_{ProxTrackKind::None};
    ProxPlayPhase             prox_phase_{ProxPlayPhase::Idle};
    bool                      prox_using_mci_{false};
    bool                      prox_using_playsound_{false};
    bool                      prox_mci_pending_{false};
    std::uint8_t              prox_warmed_mask_{0u};
    bool                      prox_watchdog_latched_{false};
    std::uint64_t             prox_mci_req_seq_{0u};
    std::uint64_t             prox_pcm_op_req_seq_{0u};
    ProxAudioMetadataProbe    prox_meta_{};
    int                       prox_last_sent_vol_pct_{-1};
    int                       prox_last_sent_vol_mode_{-1};
    ProxTrackKind             prox_last_vol_track_{ProxTrackKind::None};
    bool                      prox_tail_playing_{false};
    bool                      prox_volume_overridden_{false};
    bool                      prox_is_test_preview_{false};
    float                     test_prox_audio_remaining_sec_{0.0f};
    float                     prox_hold_elapsed_sec_{0.0f};
    float                     prox_fade_elapsed_sec_{0.0f};
    float                     prox_fallback_beep_cd_sec_{0.0f};
    double                    prox_active_since_{0.0};
    ProximityAudioDiagnostics last_prox_diag_{};
};

namespace modules {
using icefeather::TacticalActionsManager;
} // namespace modules

} // namespace icefeather

#endif // ICEFEATHER_MODULES_TACTICAL_ACTIONS_HPP_
