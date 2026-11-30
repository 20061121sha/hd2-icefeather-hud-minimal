#pragma once
#ifndef ICEFEATHER_READERS_WORLD_ENEMIES_READER_HPP_
#define ICEFEATHER_READERS_WORLD_ENEMIES_READER_HPP_

// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: src/readers/world_enemies_reader.hpp
// 职责:
//   1. 主摄像机 4x4 ViewProjection 矩阵、3D 位置与前向向量构建与自检 (ReadCameraViewProjection)：
//      - 读取 g_CameraManager_Singleton (0x02E287D0) 内 +0x0C 起 4 行 x 16B 相机位姿；
//      - 写入 camera_pos[3] 与归一化 camera_fwd[3]，行长度/正交性/手性自检不通过时
//        view_proj_valid = false，当帧自动关闭 3D 屏幕标记；
//   2. 微秒级全敌种 SOA 扫描与 35 种靠近警报白名单过滤：
//      - 以 32 个为一块批量读取 HealthComponent (*0x02CE1838) SOA 表（失败时自动逐条降级）；
//      - 实时输出 snapshot.nearby_alive_enemy_count（统计本机 safe_radius_m 内活体敌人数，
//        供 03 飞鹰自动补给重装安全门控使用）；
//      - 结合 IsProximityEnemyHashEnabled 精确过滤 35 种大型敌人距离预警开关；
//   3. P1~P4 局内击杀统计、分隔线下方全敌种多列击杀明细 (enemy_breakdown) 与双 MVP：
//      - ScoreManager (*0x02CE1CA0) 基础统计哈希表 + 64 路 ScoreDealer 增量块求和；
//      - 2048 槽零堆分配双缓冲生命周期表 + CorpseComponent (*0x02CE1AD8) 实锤，精准捕获全敌种
//        （轻/中/重/Boss/敌方建筑/未知变体）原地死亡、尸体转化与爆碎瞬消跃迁，
//        按显示名聚合输出 EnemyKillMatrixRow（支持中英双语、重甲高亮、0杀10s自动隐藏）；
//      - 同时评选并锁存 kill_mvp_slot（金色总击杀 MVP）与 heavy_mvp_slot（黄色重甲 MVP）。
// 安全红线:
//   所有引擎内存读取 100% 经由 src/core/safe_mem.hpp；所有循环均有明确上限，运行期零堆分配。
// ============================================================================

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "config/settings.hpp"
#include "core/shared_types.hpp"

namespace icefeather {

// ============================================================================
// 1. Build b26568081 RVA 与结构体偏移常量
//    证据分级：[A] = 已逐条核对 b26568081 机器码；[H] = 假设（带自检回退）
// ============================================================================
namespace enemies_rva {

// [A] GameWorld 主实例指针（世界存在性门禁）  证据: GameWorld_Setup @ 0x05711D0
inline constexpr std::uint32_t kGameWorldMasterPtr       = 0x02E27220u;
// [A] 相机管理器对象指针  证据: 0x04DC493 / 0x04E826A 读 [rcx+0x0C/+0x1C/+0x3C]
inline constexpr std::uint32_t kCameraManagerSingleton   = 0x02E287D0u;
// [A] PlayerManager  证据: Score_GetPlayerStat @ 0x0639397 (mov r13,[rip->0x02CE1618])
inline constexpr std::uint32_t kPlayerManagerSingleton   = 0x02CE1618u;
// [A] HealthComponent  证据: Health_OnDeath @ 0x092CFF6, Health_ApplyDamage @ 0x0934401
inline constexpr std::uint32_t kHealthComponentSingleton = 0x02CE1838u;
// [A] FactionComponentManager  证据: 0x0653EBB / 0x0653F72 / 0x123CA9B / 0x12571A0，+0x12050 map / +0x12078 uint32_t[] (stride 4B)
inline constexpr std::uint32_t kFactionComponentSingleton = 0x02CE1E78u;
// [A] CorpseComponent (Build b26568081)
inline constexpr std::uint32_t kCorpseComponentSingleton  = 0x02CE1AD8u;
// [A] ScoreManager  证据: Score_GetPlayerStat @ 0x06393A1 (mov rdi,[rip->0x02CE1CA0])
inline constexpr std::uint32_t kScoreManagerSingleton    = 0x02CE1CA0u;
// [A] LocalUser（小队 P1~P4 槽位分配表） 证据: SquadSlotAssign @ 0x1218A86 (+0x16390/+0x16398)
inline constexpr std::uint32_t kLocalUserSingleton       = 0x02E38228u;

// [A] 动态无效实体 ID 哨兵槽 RVA  证据: Health_ApplyDamage @ 0x09343F3 / 0x0934386
inline constexpr std::uint32_t kInvalidEntitySentinel0   = 0x02E3F0D0u;
inline constexpr std::uint32_t kInvalidEntitySentinel1   = 0x02E3F0FCu;

// [A] helldivers2.exe 单位存储全局指针 RVA  证据: ResolveUnit @ 0x000A06DF
inline constexpr std::uint32_t kExeUnitStorageGlobalPtr  = 0x01AB76F8u;
inline constexpr std::uint32_t kExpectedExeTimestamp     = 0x6AF2D5E6u;

// --- ScoreManager 统计项键（32 位，见 0x0639807 / 0x063982C / 0x092D677）---
inline constexpr std::uint32_t kStatHashTotalKills       = 0xD494C5CCu; // 敌军总击杀
inline constexpr std::uint32_t kStatHashFriendlyKills    = 0x9D531956u; // 友军误伤击杀
inline constexpr std::uint32_t kStatHashDeaths           = 0x9D6C8635u; // 阵亡次数

} // namespace enemies_rva

// ============================================================================
// 2. 相机轴映射与投影参数
// ============================================================================
struct CameraAxisMappingConfig {
    std::int32_t axis_mode{0};            // 0..5：行排列预设，0 = Row0 右 / Row1 前 / Row2 上
    bool         auto_fov{true};          // true：读取 *(CameraManager+0x00) 相机对象 +0x34 真实 VFOV，越界则回退
    float        fallback_vfov_deg{55.0f}; // 回退 / 手动垂直视场角（度）
    float        near_plane_m{0.10f};     // 近平面（米）
    float        far_plane_m{10000.0f};   // 远平面（米）
};

// 只读敌人扫描、击杀捕获与相机矩阵诊断快照（平凡可拷贝 POD）
struct EnemyScanDiagnostics {
    std::uint32_t last_health_active{0u};
    std::uint32_t last_classified_alive{0u};
    std::uint32_t total_deaths_detected{0u};
    std::uint32_t corpse_confirmed_deaths{0u};
    std::uint32_t breakdown_rows{0u};
    bool          faction_view_ok{false};
    bool          corpse_view_ok{false};
    bool          camera_ok{false};
    const char*   camera_reject_reason{"not_sampled"};
    char          last_killed_name_zh[48]{};
};
static_assert(std::is_trivially_copyable_v<EnemyScanDiagnostics>, "EnemyScanDiagnostics 必须为平凡可拷贝类型");
static_assert(std::is_standard_layout_v<EnemyScanDiagnostics>,    "EnemyScanDiagnostics 必须为标准内存布局");

// ============================================================================
// 3. 敌人 SOA 扫描、主相机矩阵、敌种击杀明细与小队击杀统计器
// ============================================================================
class WorldEnemiesReader {
public:
    using EnemyScanDiagnostics = icefeather::EnemyScanDiagnostics;
    using Diagnostics          = icefeather::EnemyScanDiagnostics;

    static constexpr std::size_t   kTrackTableSize         = 2048;  // 2 的幂，覆盖全地图敌人生命周期
    static constexpr std::size_t   kMaxTrackProbes         = 64;    // 开放寻址单次最大探测步数
    static constexpr std::size_t   kMaxHeavyTypeBuckets    = 32;    // 每名玩家的重型兵种聚合桶
    static constexpr std::size_t   kMaxEnemyMatrixBuckets  = 96;    // 全局敌种多列击杀明细桶上限
    static constexpr std::size_t   kMaxPendingDeaths       = 256;   // 待归属死亡事件环形队列
    static constexpr std::size_t   kMaxThreatCandidates    = 256;   // 单帧距离排序候选上限
    static constexpr std::size_t   kHealthChunk            = 32;    // SOA 批量读取块大小（降低跨页风险）
    static constexpr std::uint32_t kViewCacheRefreshStride = 30u;   // UnitStorageView / FactionView 按世界指针缓存刷新周期（帧）
    static constexpr std::size_t   kMaxCorpseScan          = 512;   // CorpseComponent 活跃表最大扫描条目数
    static constexpr std::uint32_t kMaxActiveHealthScan    = 2048u; // 单帧最多扫描实体数
    static constexpr float         kUnknownHeavyMinHp      = 650.0f;  // 未收录新怪：重型兜底
    static constexpr float         kUnknownApexMinHp       = 5000.0f; // 未收录新怪：巨型兜底
    static constexpr float         kHideZeroKillAfterSec   = 10.0f;   // 原版 0 击杀遭遇行 10s 后自动隐藏

    WorldEnemiesReader() noexcept;

    void Reset() noexcept;

    void SetCameraConfig(const CameraAxisMappingConfig& cfg) noexcept { camera_cfg_ = cfg; }
    [[nodiscard]] const CameraAxisMappingConfig& GetCameraConfig() const noexcept { return camera_cfg_; }

    void SetViewportAspectHint(float aspect) noexcept;
    void SetViewportHint(float viewport_width, float viewport_height) noexcept;
    [[nodiscard]] float GetViewportAspectHint() const noexcept { return aspect_hint_; }

    static void SetMockExeBaseForTesting(std::uintptr_t mock_exe_base) noexcept;
    [[nodiscard]] static std::uintptr_t GetActiveExeBase() noexcept;

    // 主入口（对接 main.cpp）
    void Read(
        WorldHudFrameSnapshot& io_snapshot,
        const Settings& settings,
        bool update_kill_stats = true,
        float dt_sec = 1.0f / 60.0f,
        float viewport_width = 0.0f,
        float viewport_height = 0.0f) noexcept;

    bool ReadFrame(
        WorldHudFrameSnapshot& io_snapshot,
        const Settings& settings,
        float dt_sec,
        float viewport_width = 0.0f,
        float viewport_height = 0.0f,
        bool update_kill_stats = true) noexcept;

    bool ReadCameraViewProjection(WorldHudFrameSnapshot& io_snapshot) noexcept;

    [[nodiscard]] static bool ProjectWorldToScreen(
        const float (&view_proj)[16],
        const float (&world_pos)[3],
        float viewport_width,
        float viewport_height,
        float& out_screen_x,
        float& out_screen_y,
        bool& out_on_screen) noexcept;

    [[nodiscard]] std::int32_t GetLastNearbyAliveEnemiesCount() const noexcept {
        return nearby_alive_enemies_;
    }

    [[nodiscard]] EnemyScanDiagnostics GetDiagnostics() const noexcept;

private:
    struct TrackedEntity {
        std::uint32_t entity_id{0u};
        std::uint32_t unit_ref{0u};
        std::uint64_t type_hash{0ULL};
        std::int32_t  last_hp{0};
        float         max_hp{0.0f};
        float         last_pos[3]{0.0f, 0.0f, 0.0f};
        bool          has_last_pos{false};
        float         last_dist_m{9999.0f};
        std::int32_t  nearest_slot{-1};
        bool          was_alive{false};
        bool          was_damaged{false};
        bool          counted_dead{false};
        bool          counts_as_heavy_kill{false};
        bool          is_structure{false};
        const char*   name_zh{nullptr};
        const char*   name_en{nullptr};
    };

    struct PendingDeath {
        std::uint64_t type_hash{0ULL};
        const char*   name_zh{nullptr};
        const char*   name_en{nullptr};
        double        detect_time_s{0.0};
        std::int32_t  nearest_slot{-1};
        float         death_pos[3]{0.0f, 0.0f, 0.0f};
        bool          has_death_pos{false};
        float         slot_dist_m[kMaxSquadMembers]{9999.0f, 9999.0f, 9999.0f, 9999.0f};
        bool          slot_dist_valid[kMaxSquadMembers]{};
        bool          is_heavy{false};
        bool          is_structure{false};
        bool          soft_vanish{false};
        bool          was_damaged{false};
    };

    struct HeavyTypeBucket {
        std::uint64_t type_hash{0ULL};
        std::int32_t  count{0};
        char          name_zh[48]{};
    };

    struct SlotHeavyTracker {
        std::int32_t heavy_kills{0};
        std::array<HeavyTypeBucket, kMaxHeavyTypeBuckets> buckets{};
    };

    // 原版分隔线下方多列敌种击杀明细持久桶
    struct EnemyMatrixBucket {
        bool          used{false};
        bool          is_heavy{false};
        bool          is_structure{false};
        bool          on_map{false};
        std::uint32_t encounter_seq{0u};
        std::uint64_t type_hash{0ULL};
        std::int32_t  total_kills{0};
        std::int32_t  slot_kills[kMaxSquadMembers]{};
        float         first_seen_mission_sec{0.0f};
        char          name_zh[48]{};
        char          name_en[48]{};
    };

    struct OfficialStats {
        bool          valid{false};
        bool          read_failed{false};
        std::int32_t  total_kills{0};
        std::int32_t  friendly_kills{0};
        std::int32_t  deaths{0};
        std::uint64_t peer_id{0ULL};
        std::uint32_t entity_id{0u};
    };

    struct ThreatCandidate {
        float               dist_m{0.0f};
        bool                is_boss{false};
        std::uint32_t       health_dense_idx{0u};
        bool                has_health_idx{false};
        ProximityThreatItem item{};
    };

    struct CachedThreatMeta {
        std::uint32_t entity_id{0u};
        std::uint32_t unit_ref{0u};
        std::uint32_t health_dense_idx{0u};
        bool          has_health_idx{false};
        double        fail_since_s{0.0};
        float         fail_elapsed_sec{0.0f};
        std::uint8_t  fail_count{0u};
    };

    struct CachedUnitStorageView {
        std::uintptr_t world_ptr{0u};
        std::uintptr_t exe_base{0u};
        std::uintptr_t reg{0u};
        std::uintptr_t gens{0u};
        std::uintptr_t objs{0u};
        std::uint32_t  count{0u};
        std::uint32_t  refresh_frame{0u};
        bool           valid{false};
    };

    struct CachedFactionView {
        std::uintptr_t world_ptr{0u};
        std::uintptr_t slots{0u};
        std::uint32_t  cap{0u};
        std::uint32_t  empty_key{0u};
        std::uint32_t  mult{0u};
        std::uintptr_t rows{0u};
        std::uint32_t  refresh_frame{0u};
        bool           valid{false};
    };

    void ApplySettings(const Settings& settings) noexcept;
    void ScanHealthComponent(WorldHudFrameSnapshot& io_snapshot,
                             const Settings& settings,
                             float viewport_width,
                             float viewport_height,
                             double now_s,
                             bool* out_scan_aborted = nullptr) noexcept;
    void ReprojectCachedThreats(WorldHudFrameSnapshot& io_snapshot,
                                const Settings& settings,
                                float viewport_width,
                                float viewport_height,
                                double now_s,
                                float safe_dt) noexcept;
    bool ReadOfficialStats(std::array<OfficialStats, kMaxSquadMembers>& out,
                           const WorldHudFrameSnapshot* snap = nullptr,
                           bool* out_any_read_error = nullptr) noexcept;
    void SettleConfirmedCredit(const std::array<OfficialStats, kMaxSquadMembers>& stats, double now_s) noexcept;
    bool SyncOfficialStatsState(const std::array<OfficialStats, kMaxSquadMembers>& fresh,
                                bool any_read_error,
                                double now_s,
                                bool allow_periodic_refresh) noexcept;
    void SyncSquadPeerIdentitySwaps(const WorldHudFrameSnapshot& snap) noexcept;
    void ResetSlotKillTracking(std::size_t slot) noexcept;
    void ResolvePendingDeaths(const WorldHudFrameSnapshot& snap, double now_s) noexcept;
    void WriteKillStats(WorldHudFrameSnapshot& io_snapshot, const Settings& settings) noexcept;
    void WriteEnemyBreakdown(WorldHudFrameSnapshot& io_snapshot, const Settings& settings) noexcept;
    void UpdateMvp(WorldHudFrameSnapshot& io_snapshot,
                   double now_s,
                   float dt_sec,
                   bool allow_post_mission_latch = true) noexcept;
    void ResetMissionKillTracking() noexcept;
    void ClearTrackTables() noexcept;
    void AdoptRestoredKillStats(const WorldHudFrameSnapshot& snap) noexcept;
    void RecordHeavyKill(std::int32_t slot, std::uint64_t type_hash, const char* name_zh) noexcept;
    EnemyMatrixBucket* TouchEnemyMatrixBucket(
        std::uint64_t type_hash,
        const char* name_zh,
        const char* name_en,
        bool is_heavy,
        bool is_structure,
        float mission_time_sec,
        bool mark_on_map) noexcept;
    void RecordEnemyMatrixKill(
        std::int32_t slot,
        std::uint64_t type_hash,
        const char* name_zh,
        const char* name_en,
        bool is_heavy,
        bool is_structure,
        float mission_time_sec) noexcept;

    CameraAxisMappingConfig camera_cfg_{};
    float aspect_hint_{16.0f / 9.0f};
    float viewport_w_hint_{0.0f};
    float viewport_h_hint_{0.0f};

    bool  cam_valid_{false};
    float cam_pos_[3]{0.0f, 0.0f, 0.0f};
    float cam_fwd_[3]{0.0f, 1.0f, 0.0f};

    std::uintptr_t last_world_ptr_{0u};
    GamePhase      prev_phase_{GamePhase::Unknown};
    bool           adopted_restore_{false};
    bool           pending_bridge_reset_{false};
    std::int32_t   last_official_sum_{0};
    std::int32_t   cached_mvp_slot_{-1};
    std::int32_t   cached_kill_mvp_slot_{-1};
    std::int32_t   cached_heavy_mvp_slot_{-1};
    double         next_mvp_eval_s_{0.0};
    float          mvp_remaining_sec_{0.0f};
    float          mvp_latch_wait_sec_{0.0f};
    bool           mvp_latched_{false};
    bool           mvp_window_expired_{false};
    double         next_nearby_count_s_{0.0};
    std::int32_t   nearby_alive_enemies_{-1};
    float          last_mission_time_sec_{0.0f};
    std::uint32_t  next_encounter_seq_{1u};

    std::array<OfficialStats, kMaxSquadMembers> last_official_{};
    std::array<std::int32_t, kMaxSquadMembers>  attribution_baseline_{};
    std::array<std::int32_t, kMaxSquadMembers>  confirmed_credit_{};
    std::array<double, kMaxSquadMembers>        confirmed_credit_expire_s_{};
    std::array<std::uint64_t, kMaxSquadMembers> slot_official_peer_{};
    std::array<std::uint32_t, kMaxSquadMembers> slot_official_eid_{};
    std::array<std::uint64_t, kMaxSquadMembers> slot_squad_peer_{};
    bool                                        baseline_valid_{false};
    double                                      baseline_refresh_s_{0.0};

    std::array<TrackedEntity, kTrackTableSize> track_a_{};
    std::array<TrackedEntity, kTrackTableSize> track_b_{};
    bool                                       track_cur_is_a_{true};

    std::array<PendingDeath, kMaxPendingDeaths>             pending_{};
    std::array<PendingDeath, kMaxPendingDeaths>             staged_deaths_{};
    std::size_t                                             pending_head_{0};
    std::size_t                                             pending_count_{0};

    std::array<SlotHeavyTracker, kMaxSquadMembers>          slot_heavy_{};
    std::array<EnemyMatrixBucket, kMaxEnemyMatrixBuckets>   matrix_buckets_{};

    std::array<std::uintptr_t, kHealthChunk>                chunk_desc_ptrs_{};
    std::array<std::uint8_t, kHealthChunk * 0x1B8u>         chunk_runtime_{};
    std::array<std::uint8_t, kHealthChunk * 0x1Cu>          chunk_ext_{};
    std::array<std::uint32_t, kMaxCorpseScan>               corpse_eids_{};
    std::array<std::uint8_t, 64u * 0x148u>                  dealer_buf_{};
    std::array<ThreatCandidate, kMaxThreatCandidates>       candidates_{};
    std::array<ProximityThreatItem, kMaxProximityThreats>   cached_threats_{};
    std::array<CachedThreatMeta, kMaxProximityThreats>      cached_threat_meta_{};
    std::int32_t                                            cached_threat_count_{-1};
    float                                                   cached_closest_threat_m_{9999.0f};
    double                                                  last_health_scan_s_{-100.0};
    std::uint32_t                                           frame_counter_{0u};
    CachedUnitStorageView                                   cached_us_view_{};
    CachedFactionView                                       cached_faction_view_{};
    EnemyScanDiagnostics                                    diag_{};
};

namespace readers {
using icefeather::CameraAxisMappingConfig;
using icefeather::EnemyScanDiagnostics;
using icefeather::WorldEnemiesReader;
namespace enemies_rva = icefeather::enemies_rva;
} // namespace readers

} // namespace icefeather

#endif // ICEFEATHER_READERS_WORLD_ENEMIES_READER_HPP_
