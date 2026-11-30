#pragma once
#ifndef ICEFEATHER_READERS_EQUIPMENT_READER_HPP_
#define ICEFEATHER_READERS_EQUIPMENT_READER_HPP_

// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: src/readers/equipment_reader.hpp
// 职责:
//   1. 解析潜兵装备栏 (InventoryComponent 行 0x30 字节) 得到主/副/支援武器与背包实体；
//   2. 读取武器实时弹药 (WeaponMagazine / WeaponRounds) 与激光热量、散热片 (WeaponHeat)；
//   3. 读取全系列背包真实状态：补给包格数、C4 剩余炸药块数、弹药背包发数 (Deposit)、
//      护盾电量 (ShieldController -> Shield)、喷气/悬浮充能 (Recharge)、
//      防弹护盾耐久 (Health)、传送包热量 (Displacement)、守卫犬无人机装载 (WeaponWielder)；
//   4. 100% 纯内存只读实现原版 04_empty.lua 原生 Tab 战术小地图视图与 2x2 矩阵读取
//      (ReadNativeMinimapView)，零写入游戏内存；
//   5. 完整追踪地面掉落支援武器与背包（本人空弹/空包 + 本人有弹/可用装备 + 队友空弹，
//      对齐 04_empty.lua ITEMS / held_history / worn_backpacks / pairs / local ammo snapshot）。
// 安全红线:
//   所有引擎内存读取 100% 经由 src/core/safe_mem.hpp，零裸指针解引用、所有循环有上界。
// 证据分级:
//   [A] 已针对 Build b26568081 目标布局逐条核实；
//   [B] 仅有结构体注释佐证，未完全复核，按假设处理；
//   具体证据写在 src/core/offsets.hpp 与 equipment_reader.cpp 每个常量旁。
// ============================================================================

#include <cstddef>
#include <cstdint>

#include "core/offsets.hpp"
#include "core/shared_types.hpp"

namespace icefeather {

// ============================================================================
// 1. Build b26568081 .data 全局单例槽 RVA（统一转发自 core/offsets.hpp 权威表）
// ============================================================================
namespace equip_rva {

inline constexpr std::uint32_t kGameMainContextPtr         = offsets::kRvaGameMainContextPtr;
inline constexpr std::uint32_t kEntitySystemRootPtr        = offsets::kRvaEntitySystemRootPtr;
inline constexpr std::uint32_t kInventoryComponentPtr      = offsets::kRvaInventoryComponentPtr;
inline constexpr std::uint32_t kWeaponMagazineComponentPtr = offsets::kRvaWeaponMagazineComponentPtr;
inline constexpr std::uint32_t kWeaponRoundsComponentPtr   = offsets::kRvaWeaponRoundsComponentPtr;
inline constexpr std::uint32_t kWeaponHeatComponentPtr     = offsets::kRvaWeaponHeatComponentPtr;
inline constexpr std::uint32_t kEquipmentComponentPtr      = offsets::kRvaEquipmentComponentPtr;
inline constexpr std::uint32_t kDepositComponentPtr        = offsets::kRvaDepositComponentPtr;
inline constexpr std::uint32_t kShieldComponentPtr         = offsets::kRvaShieldComponentPtr;
inline constexpr std::uint32_t kShieldControllerPtr        = offsets::kRvaShieldControllerPtr;
inline constexpr std::uint32_t kRechargeComponentPtr       = offsets::kRvaRechargeComponentPtr;
inline constexpr std::uint32_t kHealthComponentPtr         = offsets::kRvaHealthComponentPtr;
inline constexpr std::uint32_t kProjectileWeaponPtr        = offsets::kRvaProjectileWeaponPtr;
inline constexpr std::uint32_t kLinkedAmmoComponentPtr     = offsets::kRvaLinkedAmmoComponentPtr;
inline constexpr std::uint32_t kDisplacementComponentPtr   = offsets::kRvaDisplacementComponentPtr;
inline constexpr std::uint32_t kWeaponWielderComponentPtr  = offsets::kRvaWeaponWielderComponentPtr;
inline constexpr std::uint32_t kHudManagerPtr              = offsets::kRvaHudManagerPtr;
inline constexpr std::uint32_t kUiModalManagerPtr          = offsets::kRvaUiModalManagerPtr;

// 无效实体 / 无效物品 / 无效网络 ID 哨兵（读取其值比较，不写死）
inline constexpr std::uint32_t kInvalidEntitySentinel0     = offsets::kRvaInvalidEntitySentinel0;
inline constexpr std::uint32_t kInvalidEntitySentinel1     = offsets::kRvaInvalidEntitySentinel1;
inline constexpr std::uint32_t kInvalidItemIdSentinel      = offsets::kRvaInvalidItemIdSentinel;
inline constexpr std::uint32_t kInvalidNetworkIdSentinel   = offsets::kRvaInvalidNetworkIdSentinel;

} // namespace equip_rva

// ============================================================================
// 2. 装备、地面掉落追踪与原版 Tab 小地图读取器
// ============================================================================
class EquipmentReader {
public:
    EquipmentReader() noexcept = default;

    // 原始装备栏行（InventoryComponent 行，stride 0x30）中的实体 ID
    struct InventorySlots {
        std::uint32_t avatar_entity{0};
        std::uint32_t primary{0};         // +0x00
        std::uint32_t secondary{0};       // +0x04
        std::uint32_t support{0};         // +0x08
        std::uint32_t backpack{0};        // +0x0C 随身背负背包槽实体 ID（证据[A] @ 0x09BD93E / 0x09BFD8A）
        std::uint32_t grenade{0};         // +0x10 投掷物/手雷实体 ID
        std::uint32_t paired_backpack{0}; // +0x14 槽位6搬运物(SSSD/炮弹 equip_type=0x19)或辅助实体 ID（证据[A] @ 0x09BD952）
        std::uint32_t active_slot{0};     // +0x1C（1=主 2=副 3=支援 4=背包 5=手雷）
    };

    // 04 地面掉落支援武器与背包扫描配置（对应 EmptyWeaponSettings）
    struct DroppedGearScanOptions {
        bool  own_empty{true};               // 收集本人掉落空弹支援武器/空包
        bool  team_empty{false};             // 收集队友掉落空弹支援武器/空包
        bool  show_all_own_gear{true};       // 同时收集本人掉落的有弹/可用支援武器与背包
        float max_distance_m{60.0f};         // 3D 屏幕标记最大距离（米）
        float minimap_max_distance_m{50.0f}; // Tab 原生小地图最大距离（米，默认 50m）
    };

    // 04 地面装备扫描只读诊断摘要（供 main.cpp [空弹雷达自检] 状态跃迁日志与单测核验）
    struct DroppedGearDiagnostics {
        std::uint32_t tracked_history_count{0u};
        std::uint32_t emitted_total{0u};
        std::uint32_t emitted_own_empty{0u};
        std::uint32_t emitted_own_loaded{0u};
        std::uint32_t emitted_own_unknown{0u};
        std::uint32_t emitted_own_unlimited{0u};
        std::uint32_t emitted_team_empty{0u};
        std::uint32_t emitted_within_minimap_dist{0u};
        std::uint32_t excluded_primary_secondary{0u};
        std::uint32_t unknown_owner_count{0u};
        std::uint32_t unreadable_ammo_count{0u};
    };

    // 地面装备 4 态弹药评估结论：Unknown 绝不误标 Empty
    enum class AmmoVerdict : std::uint8_t {
        Unknown   = 0u, // 缺少可信遥测，禁止误报空弹红标
        Usable    = 1u, // 确认仍有可用弹药/补给/充能
        Empty     = 2u, // 全部适用弹药源均明确归零
        Unlimited = 3u, // 无限弹药/近战/纯冷却或耐久类装备
    };

    // 护卫犬机载武器三态弹药状态：严格区分「读取失败/容量未知 (Unknown)」与「确认零弹 (Empty)」
    enum class DroneAmmoState : std::uint8_t {
        Unknown = 0u, // 无人机网络/武器读取失败或机载容量未知且未读到正弹量
        HasAmmo = 1u, // 确认机载武器仍有实弹或热武器仍可射击
        Empty   = 2u, // 确认机载武器弹药已归零（非零容量且全部弹源均通过校验为 0）
    };

    // 地面掉落支援武器 / 背包状态纯逻辑评估输入与输出（零内存访问，供实机扫描与离线单测共享）
    struct GearEvalInput {
        std::uint64_t      type_hash{0ULL};
        std::uint64_t      paired_weapon_hash{0ULL};
        bool               is_backpack{false};
        bool               has_weapon_snapshot{false};
        bool               used_weapon_rounds{false};
        WeaponSlotSnapshot weapon{};
        bool               has_backpack_snapshot{false};
        BackpackSnapshot   backpack{};
        bool               has_observed_empty{false};
        bool               observed_empty{false};
        // 细粒度遥测补充（均为默认值安全向后兼容旧单测）
        bool               has_extra_rounds_loaded{false};   // WeaponRounds 多管副弹仓仍有实弹
        bool               rounds_telemetry_complete{true};  // WeaponRounds 全部适用弹仓与备弹均通过合法性校验（false 时禁止判 Empty）
        bool               heat_overheated{false};           // 热武器当前散热片已烧毁/需换片
        bool               heat_cfg_known{false};            // 热武器 max_mags==0 是否来自实测配置表
        bool               has_ext_tube_probe{false};        // 外置单发筒 (GR-8/RL-77/FAF-14) 直接膛内探针是否可读
        bool               ext_tube_loaded{false};           // 直接膛内探针结果（仅 has_ext_tube_probe==true 时有效）
        bool               has_drone_ammo{false};            // [兼容旧单测] 守卫犬机载武器仍有可用实弹（等效 DroneAmmoState::HasAmmo）
        DroneAmmoState     drone_ammo_state{DroneAmmoState::Unknown}; // 守卫犬机载武器三态状态（优先于 has_drone_ammo）
    };

    struct GearEvalResult {
        bool          valid{false};
        bool          is_empty{false};
        bool          is_unlimited{false};
        AmmoVerdict   verdict{AmmoVerdict::Unknown};
        std::int32_t  ammo_cur{-1};
        std::int32_t  ammo_max{-1};
        std::int32_t  icon_kind{0};
        std::int32_t  pair_kind{0};
        std::uint64_t icon_hash{0ULL};
    };

    // ------------------------------------------------------------------------
    // 读取单个小队成员的主/副/支援武器与背包。
    // unit_ref 约定见 squad_reader.hpp (#39)：低 32 位 = avatar entity_id，高 32 位 = UnitRef.raw。
    // 若低 32 位查不到装备行，会再尝试把高/低 32 位当作 unit_handle 经 EntitySystemRoot 换算。
    // 失败时四个装备字段保持清零 (valid=false)，返回 false。
    // ------------------------------------------------------------------------
    static bool ReadMemberEquipment(SquadMemberSnapshot& member) noexcept;

    // 支持分频的成员装备读取接口：
    //   - force_refresh==true、首次 (cnt==0)、unit_ref/world_ptr 变化或缓存超时时立即全读；
    //   - 稳态下本机槽 (is_local) 每 2 帧全读一次、队友槽 (!is_local) 每 6 帧全读一次；
    //   - 跳过帧复用该成员最近有效武器/背包快照，Reset()/ResetCache() 自动清零分频计数。
    static bool ReadMemberEquipment(
        SquadMemberSnapshot& member,
        std::uintptr_t world_ptr,
        bool enable_stride,
        bool force_refresh = false) noexcept;

    // 对整帧快照中所有 valid 成员调用 ReadMemberEquipment；返回成功读取的人数。
    // read_team_backpacks=false 时只读取本机玩家的背包状态（队友背包置空）。
    // 默认 enable_stride=false 保持单测全读确定性；实例接口 Read(...) 以 enable_stride=true 运行。
    static std::int32_t ReadSquadEquipment(
        WorldHudFrameSnapshot& io_snapshot,
        bool read_team_backpacks = true,
        bool enable_stride = false,
        bool force_refresh = false) noexcept;

    // 仅解析装备栏实体 ID（供战术模块 / 单测复用）
    static bool ResolveInventorySlots(std::uint64_t unit_ref, InventorySlots& out_slots) noexcept;

    // 读取任意武器实体的弹药/热量状态（供地面空弹/全本人装备扫描模块复用）。
    // backpack_entity 可为 0；非 0 时用于 C4 引爆器 / 弹链直供武器联动背包余量。
    static bool ReadWeaponEntity(
        std::uint32_t weapon_entity,
        std::uint32_t backpack_entity,
        std::uint32_t slot_index_1based,
        WeaponSlotSnapshot& out_weapon) noexcept;

    // 读取任意背包实体的真实状态
    static bool ReadBackpackEntity(std::uint32_t backpack_entity, BackpackSnapshot& out_pack) noexcept;

    // 按 64 位类型哈希给出简体中文名称（内置表 -> entity_catalog），找不到返回 nullptr
    [[nodiscard]] static const char* LookupItemNameZh(std::uint64_t type_hash) noexcept;

    // ------------------------------------------------------------------------
    // 04 原生 Tab 战术小地图纯内存只读视图（零写入 Stingray UI，100% SEH/RPM 保护）
    // 输出原始 Stingray 左下角像素坐标 (cx, cy, radius) 与 2x2 矩阵及屏幕曲率 curve。
    // ------------------------------------------------------------------------
    [[nodiscard]] bool ReadNativeMinimapView(
        NativeMinimapViewState& out,
        float view_w = 1920.0f,
        float view_h = 1080.0f) const noexcept;

    [[nodiscard]] static bool ReadNativeMinimapViewStatic(
        NativeMinimapViewState& out,
        float view_w = 1920.0f,
        float view_h = 1080.0f) noexcept;

    // ------------------------------------------------------------------------
    // 04 地面掉落支援武器与背包权威追踪与扫描：
    //   - UpdateGearOwnershipHistory: 每帧轻量更新全队持有历史、配对与本机备弹观测；
    //   - ScanDroppedGear: 枚举 EquipmentComponent (*0x02CE1F88) + worn_backpacks 历史，
    //     写入 io_snapshot.empty_weapons / empty_weapon_count 并置 empty_gear_scanned_by_reader=true；
    //   - EvaluateDroppedGearState: 纯逻辑判定空弹/余量/图标与配对。
    // ------------------------------------------------------------------------
    static void UpdateGearOwnershipHistory(const WorldHudFrameSnapshot& snapshot) noexcept;

    static std::int32_t ScanDroppedGear(
        WorldHudFrameSnapshot& io_snapshot,
        const DroppedGearScanOptions& opts) noexcept;

    [[nodiscard]] static GearEvalResult EvaluateDroppedGearState(const GearEvalInput& in) noexcept;

    [[nodiscard]] static DroppedGearDiagnostics GetLastDroppedGearDiagnostics() noexcept;

    // ------------------------------------------------------------------------
    // 对齐 src/main.cpp InvokeEquipmentReader 编译期接口：Read(snap, cfg, scan_empty_weapons)
    // ------------------------------------------------------------------------
    template <typename SettingsT>
    bool Read(WorldHudFrameSnapshot& io_snapshot, const SettingsT& cfg, bool scan_empty_weapons) const noexcept {
        bool team_packs = true;
        if constexpr (requires { cfg.squad.team_backpack_reads; }) {
            team_packs = static_cast<bool>(cfg.squad.team_backpack_reads);
        }
        const bool squad_ok =
            ReadSquadEquipment(io_snapshot, team_packs, /*enable_stride=*/true, /*force_refresh=*/false) > 0;

        if (io_snapshot.phase == GamePhase::InMission) {
            if (scan_empty_weapons) {
                DroppedGearScanOptions opts{};
                if constexpr (requires { cfg.empty.enabled; }) {
                    opts.own_empty = static_cast<bool>(cfg.empty.enabled);
                }
                if constexpr (requires { cfg.empty.show_teammate_empty; }) {
                    opts.team_empty = static_cast<bool>(cfg.empty.show_teammate_empty);
                }
                if constexpr (requires { cfg.empty.show_all_own_gear; }) {
                    opts.show_all_own_gear = static_cast<bool>(cfg.empty.show_all_own_gear);
                }
                if constexpr (requires { cfg.empty.max_distance_m; }) {
                    opts.max_distance_m = static_cast<float>(cfg.empty.max_distance_m);
                }
                if constexpr (requires { cfg.empty.minimap_max_distance_m; }) {
                    opts.minimap_max_distance_m = static_cast<float>(cfg.empty.minimap_max_distance_m);
                }
                (void)ScanDroppedGear(io_snapshot, opts);
            } else {
                UpdateGearOwnershipHistory(io_snapshot);
            }
        }
        return squad_ok;
    }

    template <typename SettingsT>
    bool Read(WorldHudFrameSnapshot& io_snapshot, const SettingsT& cfg) const noexcept {
        return Read(io_snapshot, cfg, false);
    }

    bool Read(WorldHudFrameSnapshot& io_snapshot) const noexcept {
        return ReadSquadEquipment(io_snapshot, true, /*enable_stride=*/true, /*force_refresh=*/false) > 0;
    }

    void Reset() noexcept;
    static void ResetCache() noexcept;
};

namespace readers {
using icefeather::EquipmentReader;
namespace equip_rva = icefeather::equip_rva;
} // namespace readers

} // namespace icefeather

#endif // ICEFEATHER_READERS_EQUIPMENT_READER_HPP_
