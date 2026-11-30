// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: src/readers/equipment_reader.cpp
// 职责:
//   实现小队全员主武器、副武器、支援重武器弹药/热量与全系列背包真实状态读取器。
// 安全红线:
//   1. 100% 使用 src/core/safe_mem.hpp (SafeRead / SafeReadPtr / SafeReadValue /
//      SafeReadGameGlobalPtr)，零裸指针解引用、零无界循环；
//   2. 所有 SOA 偏移均对应 Build b26568081 (TimeDateStamp = 0x6AF322C1) 数据布局。
// ============================================================================

#include "readers/equipment_reader.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

#include "core/offsets.hpp"
#include "core/safe_mem.hpp"
#include "core/entity_catalog.hpp"
#include "readers/native_icon_dl.hpp"
#include "readers/squad_reader.hpp"
#include "render/complete_gun_catalog.hpp"
#include "core/hud_spec_constants.hpp"
#define IF_EQUIP_HAS_R68_SPEC 1

namespace icefeather {
namespace {

// ============================================================================
// 1. 安全探测上界与通用数学辅助
// ============================================================================
constexpr std::uint32_t kMaxHashMapCapacity   = 65536u;
constexpr std::uint32_t kMaxHashProbeSteps    = 256u;
constexpr std::uint32_t kMaxSoaDenseIndex     = 65536u;
constexpr std::uint32_t kMaxInventorySlots    = 4096u;  // InventoryComponent 合法最大槽位密度上限
constexpr std::int32_t  kMaxReasonableHeatsinks = 64;   // 散热片/冰盒合理上限（过滤脏内存高数）
constexpr std::uint32_t kDefaultInvalidEntity = 0xFFFFFFFFu;
constexpr std::uint32_t kDefaultInvalidNetId  = 0x00007FFFu;

[[nodiscard]] constexpr bool IsPowerOfTwoBounded(std::uint32_t cap) noexcept {
    return cap > 0u && cap <= kMaxHashMapCapacity && ((cap & (cap - 1u)) == 0u);
}

[[nodiscard]] inline float Clamp01(float v) noexcept {
    if (!std::isfinite(v)) {
        return 0.0f;
    }
    return (v < 0.0f) ? 0.0f : ((v > 1.0f) ? 1.0f : v);
}

[[nodiscard]] inline float SafeRatio01(float num, float den) noexcept {
    if (!std::isfinite(num) || !std::isfinite(den) || den <= 1.0e-5f) {
        return 0.0f;
    }
    return Clamp01(num / den);
}

template <std::size_t N>
inline void CopyUtf8Truncated(char (&dst)[N], const char* src) noexcept {
    if constexpr (N == 0u) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    std::size_t i = 0u;
    while (i + 1u < N && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

// 判断字符串是否为 16 位纯十六进制占位符（如 hd2_catalog 中未命名条目的哈希回显）
[[nodiscard]] bool IsRawHexPlaceholderName(const char* s) noexcept {
    if (s == nullptr || s[0] == '\0') {
        return true;
    }
    std::size_t len = 0u;
    for (; len < 20u && s[len] != '\0'; ++len) {
        const char c = s[len];
        const bool is_hex =
            (c >= '0' && c <= '9') ||
            (c >= 'a' && c <= 'f') ||
            (c >= 'A' && c <= 'F');
        if (!is_hex) {
            return false;
        }
    }
    return len == 16u && s[len] == '\0';
}

// ============================================================================
// 2. Build b26568081 SOA 结构体内部偏移常量
// ============================================================================

// --- EntitySystemRoot (*0x02CE41B8) ---
// 证据[A]:
//   - EntityLookup  @ 0x0E699DF..0x0E69A63: entity_map 位于 +0xF1C978 (cap +0xF1C980, empty +0xF1C984, mult +0xF1C988)
//   - NetworkLookup @ 0x0E69CA0..0x0E69D20: network_map 位于 +0xF24990
//   - UnitLookup    @ 0x0E69AB3..0x0E69AF6: unit_handle_map 位于 +0xF24990 + 0x8018 (+0xF2C9A8)，值直接为 entity_id
//   - Descriptors   @ 0x0E69A5F..0x0E69A63: 内联描述符表位于 +0xF349E0，步长 0x18 (24B)
constexpr std::uintptr_t kEntityRoot_EntityMapOff      = 0x00F1C978u;
constexpr std::uintptr_t kEntityRoot_NetworkMapOff     = 0x00F24990u;
constexpr std::uintptr_t kEntityRoot_UnitHandleMapOff  = kEntityRoot_NetworkMapOff + 0x8018u;
constexpr std::uintptr_t kEntityRoot_DescriptorsOff    = 0x00F349E0u;
constexpr std::uintptr_t kEntityDesc_Stride            = 0x18u;

// --- EntitySystemRoot 内嵌 DataLibrary 静态配置表指针偏移 ---
// 证据[A]:
//   - WeaponMagazine 静态表 @ 0x04FB65F: [Root + 0xF13F50], 552 (0x228) 桶, 记录 +0x2280, 步长 0xA0
//   - Shield         静态表 @ 0x05031AF: [Root + 0xF14218],  30 (0x01E) 桶, 记录 +0x01E0, 步长 0x158
//   - Recharge       静态表 @ 0x0503BFF: [Root + 0xF14240],   6 (0x006) 桶, 记录 +0x0060, 步长 0x04
//   - WeaponRounds   静态表 @ 0x0505DAF: [Root + 0xF142E0],  50 (0x032) 桶, 记录 +0x0320, 步长 0x88
//   - Deposit        静态表 @ 0x050A6EF: [Root + 0xF144C0],  60 (0x03C) 桶, 记录 +0x03C0, 步长 0x98
//   - Equipment      静态表 @ 0x051145F: [Root + 0xF14688], 702 (0x2BE) 桶, 记录 +0x2BE0, 步长 0xE8
//   - WeaponHeat     静态表 @ 0x051631F: [Root + 0xF14790],  60 (0x03C) 桶, 记录 +0x03C0, 步长 0x250
constexpr std::uintptr_t kDlBase_WeaponMagOff          = 0x00F13F50u;
constexpr std::uintptr_t kDlBase_ShieldOff             = kDlBase_WeaponMagOff + 0x02C8u; // +0xF14218
constexpr std::uintptr_t kDlBase_RechargeOff           = kDlBase_WeaponMagOff + 0x02F0u; // +0xF14240
constexpr std::uintptr_t kDlBase_WeaponRoundsOff       = kDlBase_WeaponMagOff + 0x0390u; // +0xF142E0
constexpr std::uintptr_t kDlBase_DepositOff            = kDlBase_WeaponMagOff + 0x0570u; // +0xF144C0
constexpr std::uintptr_t kDlBase_EquipmentOff          = kDlBase_WeaponMagOff + 0x0738u; // +0xF14688
constexpr std::uintptr_t kDlBase_WeaponHeatOff         = kDlBase_WeaponMagOff + 0x0840u; // +0xF14790
constexpr std::uintptr_t kDlBase_ProjWeaponOff         = 0x00F14948u;                    // +0xF14948

// --- InventoryComponent (*0x02CE18E8) ---
// 证据[A]:
//   - 0x09BD5D1..0x09BD6F3 & 0x09BD8B1..0x09BD93E & 0x072A650:
//     容量/活跃计数 +0x08/+0x18; 运行时哈希表 +0x28; 描述符回指 +0x40; 装备行数组 +0x50 (步长 0x30 = 48B);
//     补给计数数组 +0x58 (步长 8B: grenades/stims，用于辅助校验合法槽位边界):
//     行布局: +0x00 primary, +0x04 secondary, +0x08 support, +0x0C backpack,
//             +0x10 grenade, +0x14 paired_backpack, +0x1C active_slot, +0x28 throwable_hash
constexpr std::uintptr_t kInv_CapacityOff              = 0x08u;
constexpr std::uintptr_t kInv_CountOff                 = 0x18u;
constexpr std::uintptr_t kInv_MapOff                   = 0x28u;
constexpr std::uintptr_t kInv_BackDescPtrOff           = 0x40u;
constexpr std::uintptr_t kInv_RowsPtrOff               = 0x50u;
constexpr std::uintptr_t kInv_CountsPtrOff             = 0x58u;
constexpr std::uintptr_t kInv_RowStride                = 0x30u;
constexpr std::uintptr_t kInv_CountsStride             = 0x08u;

// --- WeaponLinkedAmmoComponent (*0x02CE1C60) ---
// 证据[A]: b26568081 4 层联动弹药第 3 层:
//   运行时哈希表 +0x20 (key = weapon_entity); 行数组指针 +0x48 (步长 36B = 0x24: +0x00 uint32_t linked_eid)
constexpr std::uintptr_t kLinkedAmmo_MapOff            = 0x20u;
constexpr std::uintptr_t kLinkedAmmo_RowsPtrOff        = 0x48u;
constexpr std::uintptr_t kLinkedAmmo_RowStride         = 0x24u;
constexpr std::uintptr_t kLinkedAmmo_LinkedEidOff      = 0x00u;

// --- ProjectileWeaponComponent (*0x02CE1888) ---
// 证据[A]: 0x051D860 / 0x0622C6F:
//   配置哈希表 +0x90, 配置数组 +0xD0 (步长 0x268), EntityDL +0xF14948 (556 = 0x22C 桶),
//   +0x24 uint8_t infinite_ammo
constexpr std::uintptr_t kProjWpn_CfgMapOff            = 0x90u;
constexpr std::uintptr_t kProjWpn_CfgArrPtrOff         = 0xD0u;
constexpr std::uintptr_t kProjWpn_CfgStride            = 0x268u;
constexpr std::uintptr_t kProjWpn_CfgInfiniteAmmoOff   = 0x24u;
constexpr std::uint32_t  kProjWpn_DlBuckets            = 0x22Cu; // 556

// --- HudManager (*0x02E28788) 本机第 4 层备弹回退偏移 ---
// 证据[A]: b26568081_hud_telemetry_and_vehicle_parts.md:
//   MissionHud = hud_mgr + 0x24E340; SelfPanel = MissionHud + 0x60 (= hud_mgr + 0x24E3A0):
//   +0x5710 uint32_t active_slot_num, +14944 (+0x3A60) bit 4 visible,
//   +22156 (+0x568C) int32_t reserve_ammo, +22188 (+0x56AC) uint32_t ammo_display_mode (4 = infinite)
constexpr std::uintptr_t kHudMgr_BuiltFlagOff          = 0x24E334u; // 证据[A]: 0x169AF00 MissionHud 构建就绪标志 != 0
constexpr std::uintptr_t kHudMgr_SelfPanelOff          = 0x24E3A0u;
constexpr std::uintptr_t kSelfPanel_SlotNumOff         = 0x5710u;
constexpr std::uintptr_t kSelfPanel_SpareVisOff        = 0x3A60u;
constexpr std::uintptr_t kSelfPanel_ReserveOff         = 0x568Cu;
constexpr std::uintptr_t kSelfPanel_AmmoModeOff        = 0x56ACu;

// --- EquipmentComponent (*0x02CE1F88) ---
// 证据[A]: 0x05118AB..0x0511919: 配置哈希表 +0x50, 配置数组 +0x90 (步长 0xE8), +0x80 uint32_t equipment_type
// 证据[A]: 0x09BD952 / 0x09BFD9E: equipment_type == 0x19 (25) 为槽位 6 手提搬运物 (SSSD 硬盘/炮弹/幼虫罐)，非背负背包
constexpr std::uintptr_t kEquip_CfgMapOff              = 0x50u;
constexpr std::uintptr_t kEquip_CfgArrPtrOff           = 0x90u;
constexpr std::uintptr_t kEquip_CfgStride              = 0xE8u;
constexpr std::uintptr_t kEquip_CfgTypeOff             = 0x80u;
constexpr std::uint32_t  kEquip_DlBuckets              = 0x2BEu; // 702
constexpr std::uint32_t  kEquipType_Carryable          = 0x19u;  // 25 (Carryable objective item)

// --- WeaponMagazineComponent (*0x02CE17F8) ---
// 证据[A]:
//   - 运行态 @ 0x077969C / 0x07797F0 / 0x077A370:
//     哈希表 +0x20, 回指描述符 +0x38, 膛内状态数组 +0x48 (步长 0x10, +0x08 uint32_t chamber_proj),
//     弹匣行数组 +0x50 (步长 0x0C: +0x00 int32_t spare_mags, +0x04 int32_t rounds_in_mag, +0x08 uint8_t chamber_flag)
//   - 配置表 @ 0x04FBADB..0x04FBB4A:
//     哈希表 +0x60, 配置数组 +0xA0 (步长 0xA0):
//     +0x88 int32_t capacity, +0x8C int32_t start_mags, +0x94 int32_t max_mags, +0x9C/+0x9D uint8_t has_chamber
constexpr std::uintptr_t kMag_MapOff                   = 0x20u;
constexpr std::uintptr_t kMag_BackDescPtrOff           = 0x38u;
constexpr std::uintptr_t kMag_ChamberArrPtrOff         = 0x48u;
constexpr std::uintptr_t kMag_ChamberStride            = 0x10u;
constexpr std::uintptr_t kMag_ChamberProjOff           = 0x08u;
constexpr std::uintptr_t kMag_RowsPtrOff               = 0x50u;
constexpr std::uintptr_t kMag_RowStride                = 0x0Cu;
constexpr std::uintptr_t kMag_CfgMapOff                = 0x60u;
constexpr std::uintptr_t kMag_CfgArrPtrOff             = 0xA0u;
constexpr std::uintptr_t kMag_CfgStride                = 0xA0u;
constexpr std::uintptr_t kMag_CfgCapacityOff           = 0x88u;
constexpr std::uintptr_t kMag_CfgStartMagsOff          = 0x8Cu;
constexpr std::uintptr_t kMag_CfgMaxMagsOff            = 0x94u;
constexpr std::uintptr_t kMag_CfgChamberedOff          = 0x9Cu;
constexpr std::uintptr_t kMag_CfgChamberedAltOff       = 0x9Du;
constexpr std::uint32_t  kMag_DlBuckets                = 0x228u; // 552

// --- WeaponRoundsComponent (*0x02CE1EB0) ---
// 证据[A]:
//   - 运行态 @ 0x07862E0 / 0x0786A10 / 0x0786F1A:
//     哈希表 +0x28, 回指描述符 +0x40, 膛内数组 +0x50 (步长 0x18, +0x10 uint32_t chamber_proj),
//     弹仓数组 +0x58 (步长 0x14: +0x00 int32_t reserve_rounds, +0x04 uint32_t selected_tube,
//                               +0x08 int32_t tube0_rounds, +0x0C int32_t tube1_rounds)
//   - 配置表 @ 0x050621B..0x0506289:
//     哈希表 +0x68, 配置数组 +0xA8 (步长 0x88):
//     +0x48 float tube0_cap, +0x4C float tube1_cap, +0x50 int32_t max_reserve, +0x68 uint8_t has_chamber
constexpr std::uintptr_t kRounds_MapOff                = 0x28u;
constexpr std::uintptr_t kRounds_BackDescPtrOff        = 0x40u;
constexpr std::uintptr_t kRounds_ChamberPtrOff         = 0x50u;
constexpr std::uintptr_t kRounds_ChamberStride         = 0x18u;
constexpr std::uintptr_t kRounds_ChamberProjOff        = 0x10u;
constexpr std::uintptr_t kRounds_RowsPtrOff            = 0x58u;
constexpr std::uintptr_t kRounds_RowStride             = 0x14u;
constexpr std::uintptr_t kRounds_CfgMapOff             = 0x68u;
constexpr std::uintptr_t kRounds_CfgArrPtrOff          = 0xA8u;
constexpr std::uintptr_t kRounds_CfgStride             = 0x88u;
constexpr std::uintptr_t kRounds_CfgTube0CapOff        = 0x48u;
constexpr std::uintptr_t kRounds_CfgTube1CapOff        = 0x4Cu;
constexpr std::uintptr_t kRounds_CfgMaxReserveOff      = 0x50u;
constexpr std::uintptr_t kRounds_CfgChamberedOff       = 0x68u;
constexpr std::uint32_t  kRounds_DlBuckets             = 0x32u; // 50

// --- WeaponHeatComponent (*0x02CE1F08) ---
// 证据[A]:
//   - 运行态 @ 0x169ED29..0x169ED52 & 0x07713A3..0x07714DF:
//     哈希表 +0x28, 回指描述符 +0x40,
//     本地模拟热量数组 +0x50 (步长 0x48 = 72B: +0x04 float temp_local, +0x10 uint8_t overheated_local),
//     网络同步主状态行 +0x58 (步长 0x0C = 12B: +0x00 int32_t remaining_sinks,
//                             +0x04 float temp_sync @ 0x077145F, +0x08 uint8_t overheated_sync @ 0x07714A6)
//   - 配置表 @ 0x05167FB..0x0516869:
//     哈希表 +0x68, 配置数组 +0xA8 (步长 0x250):
//     +0x54 int32_t start_sinks, +0x5C int32_t max_sinks, +0x60 float overheat_temp
constexpr std::uintptr_t kHeat_MapOff                  = 0x28u;
constexpr std::uintptr_t kHeat_BackDescPtrOff          = 0x40u;
constexpr std::uintptr_t kHeat_TempArrPtrOff           = 0x50u;
constexpr std::uintptr_t kHeat_TempStride              = 0x48u;
constexpr std::uintptr_t kHeat_CurTempOff              = 0x04u;
constexpr std::uintptr_t kHeat_OverheatedOff           = 0x10u;
constexpr std::uintptr_t kHeat_SinksArrPtrOff          = 0x58u;
constexpr std::uintptr_t kHeat_SinksStride             = 0x0Cu;
constexpr std::uintptr_t kHeat_SyncTempOff             = 0x04u;
constexpr std::uintptr_t kHeat_SyncOverheatedOff       = 0x08u;
constexpr std::uintptr_t kHeat_CfgMapOff               = 0x68u;
constexpr std::uintptr_t kHeat_CfgArrPtrOff            = 0xA8u;
constexpr std::uintptr_t kHeat_CfgStride               = 0x250u;
constexpr std::uintptr_t kHeat_CfgStartSinksOff        = 0x54u;
constexpr std::uintptr_t kHeat_CfgMaxSinksOff          = 0x5Cu;
constexpr std::uintptr_t kHeat_CfgOverheatTempOff      = 0x60u;
constexpr std::uintptr_t kHeat_CfgNeedsReloadOff       = 0x90u;
constexpr std::uint32_t  kHeat_DlBuckets               = 0x3Cu; // 60

// --- DepositComponent (*0x02CE1798) ---
// 证据[A]:
//   - 运行态 @ 0x169EA6C..0x169EDDE & 0x088D5FC..0x088D675:
//     哈希表 +0x20, 回指描述符 +0x38,
//     槽位数组 +0x50 (步长 0x08: +0x00 int32_t amount, +0x04 uint32_t drone_or_child_net_id)
//   - 配置表 @ 0x050AC0B..0x050AC79:
//     哈希表 +0x60, 配置数组 +0xA0 (步长 0x98: +0x00 int32_t capacity, +0x88 uint64_t assisted_reload_weapon_path)
constexpr std::uintptr_t kDep_MapOff                   = 0x20u;
constexpr std::uintptr_t kDep_BackDescPtrOff           = 0x38u;
constexpr std::uintptr_t kDep_RowsPtrOff               = 0x50u;
constexpr std::uintptr_t kDep_RowStride                = 0x08u;
constexpr std::uintptr_t kDep_CfgMapOff                = 0x60u;
constexpr std::uintptr_t kDep_CfgArrPtrOff             = 0xA0u;
constexpr std::uintptr_t kDep_CfgStride                = 0x98u;
constexpr std::uintptr_t kDep_CfgCapacityOff           = 0x00u;
constexpr std::uintptr_t kDep_CfgAssistedWeaponOff     = 0x88u;
constexpr std::uint32_t  kDep_DlBuckets                = 0x3Cu; // 60

// --- ShieldComponent (*0x02CE17D8) & ShieldControllerComponent (*0x02CE19C0) ---
// 证据[A]:
//   - Shield @ 0x169F076..0x169F10C & 0x050374B..0x05037B9:
//     哈希表 +0x30, 回指描述符 +0x48, 运行时数组 +0x58 (步长 0x14 = 20B: +0x02 uint8_t broken, +0x04 float cur_hp),
//     配置哈希表 +0x68, 配置数组 +0xA8 (步长 0x158: +0x4C float max_hp)
//   - ShieldController @ 0x169EFFA..0x169F06C:
//     哈希表 +0x18, 数组 +0x40 (步长 0x08: +0x04 uint32_t child_shield_net_id)
constexpr std::uintptr_t kShield_MapOff                = 0x30u;
constexpr std::uintptr_t kShield_BackDescPtrOff        = 0x48u;
constexpr std::uintptr_t kShield_RowsPtrOff            = 0x58u;
constexpr std::uintptr_t kShield_RowStride             = 0x14u;
constexpr std::uintptr_t kShield_BrokenOff             = 0x02u;
constexpr std::uintptr_t kShield_CurHpOff              = 0x04u;
constexpr std::uintptr_t kShield_CfgMapOff             = 0x68u;
constexpr std::uintptr_t kShield_CfgArrPtrOff          = 0xA8u;
constexpr std::uintptr_t kShield_CfgStride             = 0x158u;
constexpr std::uintptr_t kShield_CfgMaxHpOff           = 0x4Cu;
constexpr std::uint32_t  kShield_DlBuckets             = 0x1Eu; // 30

constexpr std::uintptr_t kShieldCtrl_MapOff            = 0x18u;
constexpr std::uintptr_t kShieldCtrl_RowsPtrOff        = 0x40u;
constexpr std::uintptr_t kShieldCtrl_RowStride         = 0x08u;
constexpr std::uintptr_t kShieldCtrl_ChildNetIdOff     = 0x04u;

// --- RechargeComponent (*0x02CE1918) ---
// 证据[A]:
//   - 运行态 @ 0x169EE51..0x169EEA4 & 0x09FFD00..0x09FFD83:
//     哈希表 +0x20, 回指描述符 +0x38, 剩余冷却秒数数组 +0x48 (步长 0x04, float remaining_sec)
//   - 配置表 @ 0x050400B..0x050407B:
//     哈希表 +0x58, 配置数组 +0x98 (步长 0x04, float total_cooldown_sec)
constexpr std::uintptr_t kRecharge_MapOff              = 0x20u;
constexpr std::uintptr_t kRecharge_BackDescPtrOff      = 0x38u;
constexpr std::uintptr_t kRecharge_TimersPtrOff        = 0x48u;
constexpr std::uintptr_t kRecharge_CfgMapOff           = 0x58u;
constexpr std::uintptr_t kRecharge_CfgArrPtrOff        = 0x98u;
constexpr std::uintptr_t kRecharge_CfgStride           = 0x04u;
constexpr std::uint32_t  kRecharge_DlBuckets           = 0x06u; // 6

// --- HealthComponent (*0x02CE1838) 用于防弹护盾耐久 ---
// 证据[A]: 0x169EEAA..0x169EEF8 & 0x0933472..0x0933480:
//   哈希表 +0x1030, 状态数组 +0x1058 (步长 0x1B8, +0x14 int32_t cur_hp),
//   扩展数组 +0x1060 (步长 0x1C, +0x14 int32_t max_hp)
constexpr std::uintptr_t kHealth_MapOff                = 0x1030u;
constexpr std::uintptr_t kHealth_RecordsPtrOff         = 0x1058u;
constexpr std::uintptr_t kHealth_RecordStride          = 0x01B8u;
constexpr std::uintptr_t kHealth_CurHpOff              = 0x0014u;
constexpr std::uintptr_t kHealth_ExtPtrOff             = 0x1060u;
constexpr std::uintptr_t kHealth_ExtStride             = 0x001Cu;
constexpr std::uintptr_t kHealth_MaxHpOff              = 0x0014u;

// --- DisplacementComponent (*0x02CE1C88) 用于 LIFT-182 传送背包热裕度 ---
// 证据[A]: 0x169EF0A..0x169F1CD:
//   哈希表 +0x20, 浮点数组 +0x50 (步长 0x04: float heat_percent, ratio = 1.0f - min(1.0f, val / 100.0f))
constexpr std::uintptr_t kDisplace_MapOff              = 0x20u;
constexpr std::uintptr_t kDisplace_ValuesPtrOff        = 0x50u;

// --- WeaponWielderComponent (*0x02CE1FD0) 用于守卫犬无人机所持武器 ---
// 证据[A]: 0x169EB9C..0x169ECE1:
//   哈希表 +0x30, 数组 +0x60 (步长 0x1D0: +0x00 uint32_t wielded_weapon_entity)
constexpr std::uintptr_t kWielder_MapOff               = 0x30u;
constexpr std::uintptr_t kWielder_RowsPtrOff           = 0x60u;
constexpr std::uintptr_t kWielder_RowStride            = 0x1D0u;

#pragma pack(push, 1)
struct RawEcsHashMap20 {
    std::uintptr_t slots_ptr;
    std::uint32_t  capacity;
    std::uint32_t  empty_key;
    std::uint32_t  multiplier;
};
static_assert(sizeof(RawEcsHashMap20) == 20, "RawEcsHashMap20 必须为 20 字节");

struct RawHashSlot8 {
    std::uint32_t key;
    std::uint32_t value;
};
static_assert(sizeof(RawHashSlot8) == 8, "RawHashSlot8 必须为 8 字节");

struct RawEntityDescriptor24 {
    std::uint64_t type_hash;  // +0x00 64位 MurmurHash64A 类型哈希
    std::uint32_t entity_id;  // +0x08 ECS 实体 ID
    std::uint32_t unit_ref;   // +0x0C Stingray UnitRef.raw
    std::uint32_t network_id; // +0x10 网络同步 GOID
    std::uint32_t flags;      // +0x14 活跃标志位
};
static_assert(sizeof(RawEntityDescriptor24) == 24, "RawEntityDescriptor24 必须为 24 字节");

struct RawInventoryEquipRow48 {
    std::uint32_t primary;            // +0x00 主武器实体 ID (空槽可为 0 / 0xFFFFFFFF / *0x02E3F0FC)
    std::uint32_t secondary;          // +0x04 副武器实体 ID
    std::uint32_t support;            // +0x08 支援重武器实体 ID
    std::uint32_t backpack;           // +0x0C 背包槽实体 ID
    std::uint32_t grenade;            // +0x10 投掷物/手雷实体 ID
    std::uint32_t paired_backpack;    // +0x14 重武器配对弹药包 ID
    std::uint32_t slot_state_18;      // +0x18 槽位辅助状态
    std::uint32_t active_slot;        // +0x1C 当前手持激活槽位编号 (1=主武, 2=副武, 3=支援, 4=背包, 5=手雷)
    std::uint8_t  slot_state_20[8];   // +0x20..+0x27 槽位辅助状态字节
    std::uint64_t throwable_hash;     // +0x28 携带投掷物 64 位类型哈希 (与 squad_reader.cpp +0x28 对齐)
};
static_assert(sizeof(RawInventoryEquipRow48) == 0x30, "RawInventoryEquipRow48 必须严格为 48 字节 (0x30)");

struct RawMagRuntimeRow12 {
    std::int32_t  spare_mags;      // +0x00
    std::int32_t  rounds_in_mag;   // +0x04
    std::uint8_t  chamber_empty;   // +0x08 证据[A] @ 0x077A82F..0x077A85E: 1=空膛无弹, 0=非空
    std::uint8_t  pad[3];          // +0x09
};
static_assert(sizeof(RawMagRuntimeRow12) == 12, "RawMagRuntimeRow12 必须为 12 字节");

struct RawRoundsRuntimeRow20 {
    std::int32_t  reserve_rounds;  // +0x00
    std::uint32_t selected_tube;   // +0x04
    std::int32_t  tube0_rounds;    // +0x08
    std::int32_t  tube1_rounds;    // +0x0C
    std::uint32_t reserved_10;     // +0x10
};
static_assert(sizeof(RawRoundsRuntimeRow20) == 20, "RawRoundsRuntimeRow20 必须为 20 字节");

struct RawDepositSlot8 {
    std::int32_t  amount;          // +0x00 当前剩余格数/炸药块数/炮弹数
    std::uint32_t child_net_id;    // +0x04 关联无人机网络 GOID (非无人机时常为 0 或 0x7FFF)
};
static_assert(sizeof(RawDepositSlot8) == 8, "RawDepositSlot8 必须为 8 字节");
#pragma pack(pop)

// ============================================================================
// 3. 权威武器与全系列背包哈希、图标分类及简体中文名称目录
// ============================================================================

// C4 炸药包与无线引爆器哈希（R24 核心招牌）
constexpr std::uint64_t kHashC4Detonator      = 0x51F50D6321F52F3DULL;
constexpr std::uint64_t kHashC4PackRes        = 0x2A18F81C44A26771ULL; // 实装背负 C4 炸药包实体资源哈希
constexpr std::uint64_t kHashC4PackMain       = kHashC4PackRes;
constexpr std::uint64_t kHashC4PackStratagem  = 0x9B75217D8312DD67ULL;
constexpr std::uint64_t kHashC4PackVariant    = 0x0AC9CDDBE8C64851ULL;

[[nodiscard]] constexpr bool IsC4BackpackHash(std::uint64_t h) noexcept {
    return h == kHashC4PackMain || h == kHashC4PackStratagem || h == kHashC4PackVariant;
}

// 无限弹药支援武器（电弧发射器 / 类星体加农炮）
constexpr std::uint64_t kHashQuasarLas99      = 0x35A61296619CC47EULL;
constexpr std::uint64_t kHashArcThrowerArc3   = 0x96DE9CD50F7306E6ULL;

// 传送包哈希（走 DisplacementComponent 100% 热量归一化）
constexpr std::uint64_t kHashWarpPackLift182  = 0xB49756795D9B0E68ULL;
// GL-15 驱逐者（Build b26568081 最新榴弹发射器 / Evictor）
constexpr std::uint64_t kHashGl15Evictor      = 0x006E44327BB953FEULL;
// 继任者双组件背包（同时挂载 DepositComponent 弹链与 ShieldComponent 护盾）
constexpr std::uint64_t kHashHeirApparentPack = 0xB05F59624BD97C03ULL;

struct KnownWeaponEntry {
    std::uint64_t  hash;
    WeaponIconKind icon;
    bool           direct_belt_feed; // 外部弹链直供（无独立弹匣组件）
    bool           backpack_reload;  // 经典配对背包备弹装填（Tier 1 联动弹药）
    const char*    name_zh;
};

// 全系列主力支援重武器与常见/新增主副武器精确映射表
constexpr KnownWeaponEntry kKnownWeapons[] = {
    // R24 C4 无线引爆器
    {kHashC4Detonator,            WeaponIcon_Explosive,          true,  true,  "C4 无线引爆器"},
    // 最新武器：GL-15 驱逐者 (Evictor)
    {kHashGl15Evictor,            WeaponIcon_GrenadeLauncher,    false, false, "GL-15 驱逐者"},
    // 配对背包支援重武器 (Tier 1 经典 5 款 + 尖峰 + 外部弹链重武)
    {0xA8CFFB316F0B5C5FULL,       WeaponIcon_Autocannon,         false, true,  "AC-8 机炮"},
    {0x9F80D67A12A7E40FULL,       WeaponIcon_RecoillessRifle,    false, true,  "GR-8 无后坐力炮"},
    {0x25AA2FD4643CF4EEULL,       WeaponIcon_GuidedLauncher,     false, true,  "FAF-14 飞矛"},
    {0x26E40437EA275296ULL,       WeaponIcon_GuidedLauncher,     false, true,  "RL-77 空爆火箭发射器"},
    {0xCC786F6491FE7E65ULL,       WeaponIcon_GuidedLauncher,     false, true,  "StA-X3 W.A.S.P. 发射器"},
    {0x43A58CB89CFA197CULL,       WeaponIcon_MachineGun,         true,  true,  "M-1000 重装机枪"},
    {0x0736BEE2D6328726ULL,       WeaponIcon_Flamethrower,       false, false, "EXO-51 伐木者 喷火武器"},
    {0x78A8185F63A70795ULL,       WeaponIcon_Flamethrower,       true,  true,  "B/FLAM-80 焚燃者"},
    {0xCB2F401FA0C967B9ULL,       WeaponIcon_Flamethrower,       true,  true,  "B/FLAM-80 焚燃者"},
    {0x88C2D09AD85A7C9FULL,       WeaponIcon_GrenadeLauncher,    true,  true,  "GL-28 弹链式榴弹发射器"},
    {0x2B255A29AB3F9D8AULL,       WeaponIcon_GrenadeLauncher,    true,  true,  "GL-28 弹链式榴弹发射器"},
    {0xB814EECE17533BC4ULL,       WeaponIcon_AntiMaterielRifle,  false, true,  "AMW-20 尖峰"},
    // 继任者机枪 (Heir Apparent，与继任者护盾弹链包配对)
    {0xC4B01B148C6BC791ULL,       WeaponIcon_MachineGun,         true,  true,  "继任者机枪"},
    // 独立无背包支援重武器
    {0x11C27D3BABB38956ULL,       WeaponIcon_MachineGun,         false, false, "MG-43 机枪"},
    {0x587878FB76F4B9B1ULL,       WeaponIcon_MachineGun,         false, false, "MG-43 机枪"},
    {0x89C5493E08CA4207ULL,       WeaponIcon_AntiMaterielRifle,  false, false, "APW-1 反器材步枪"},
    {0xA6A735ACCB4A327FULL,       WeaponIcon_MachineGun,         false, false, "M-105 盟友轻机枪"},
    {0xB43235DBD493750CULL,       WeaponIcon_MachineGun,         false, false, "M-105 盟友轻机枪"},
    {0xB9606C5AAB32C3C2ULL,       WeaponIcon_MachineGun,         false, false, "M-105 盟友轻机枪"},
    {0xD53EE03481AE73FDULL,       WeaponIcon_MachineGun,         false, false, "M-105 盟友轻机枪"},
    {0x70EA67DEAE45B9E9ULL,       WeaponIcon_MachineGun,         false, false, "M-105 盟友轻机枪"},
    {0x80932FA0ED6901D3ULL,       WeaponIcon_ExpendableLauncher, false, false, "EAT-17 一次性反坦克"},
    {0x5C54E81A4AAA31FCULL,       WeaponIcon_ExpendableLauncher, false, false, "EAT-17 一次性反坦克"},
    {0x443110BD9FC09E0AULL,       WeaponIcon_ExpendableLauncher, false, false, "EAT-17 一次性反坦克"},
    {0x4A76260116B8F806ULL,       WeaponIcon_ExpendableLauncher, false, false, "EAT-17 一次性反坦克"},
    {0xADFC6698BC499B11ULL,       WeaponIcon_ExpendableLauncher, false, false, "EAT-17 一次性反坦克"},
    {0xB2B5E0D185605F9EULL,       WeaponIcon_ExpendableLauncher, false, false, "EAT-700 消耗性凝固汽油弹"},
    {0x5990123D142B16CBULL,       WeaponIcon_ExpendableLauncher, false, false, "MLS-4X 突击兵"},
    {0x2E9D0BDC48B09E60ULL,       WeaponIcon_Railgun,            false, false, "RS-422 磁轨炮"},
    {0x39AB99895147A3BFULL,       WeaponIcon_Flamethrower,       false, false, "FLAM-40 火焰喷射器"},
    {0x085C1EDB038EC24EULL,       WeaponIcon_MachineGun,         false, false, "M-102 侦察车机枪"},
    {0x2152D5147B0AC418ULL,       WeaponIcon_MachineGun,         false, false, "MG-206 重机枪"},
    {0xCD00BDC1149C2928ULL,       WeaponIcon_MachineGun,         false, false, "MG-206 重机枪"},
    {0x02EECD0B1FA49630ULL,       WeaponIcon_GrenadeLauncher,    false, false, "GL-21 榴弹发射器"},
    {0xFE3B29B2CFA63F9BULL,       WeaponIcon_GrenadeLauncher,    false, false, "GL-52 缓和使者"},
    {0x15F48049A6EE1C39ULL,       WeaponIcon_GrenadeLauncher,    false, false, "GL-52 缓和使者"},
    {0xD54B9505C0F72873ULL,       WeaponIcon_EnergyLaser,        false, false, "LAS-98 激光大炮"},
    {0x1980D92B619FF5FEULL,       WeaponIcon_EnergyLaser,        false, false, "LAS-98 激光大炮(架设)"},
    {0x56070F36CFFFA8A8ULL,       WeaponIcon_EnergyLaser,        false, false, "A/LAS-98 激光哨戒炮"},
    {0x73D84EAAE8C75342ULL,       WeaponIcon_EnergyLaser,        false, false, "LAS-44 新星"},
    {kHashQuasarLas99,            WeaponIcon_QuasarLaserCannon,  false, false, "LAS-99 类星体加农炮"},
    {kHashArcThrowerArc3,         WeaponIcon_PlasmaArc,          false, false, "ARC-3 电弧发射器"},
    {0x88F61AFFF48AC8A4ULL,       WeaponIcon_Flamethrower,       false, false, "TX-41 灭菌器"},
    {0x52071F49263415E4ULL,       WeaponIcon_Shotgun,            false, false, "SG-88 中折式霰弹枪"},
    {0xE8D5F49AD7780E54ULL,       WeaponIcon_PlasmaArc,          false, false, "PLAS-45 纪元重等离子"},
    {0x3828E2051AA9E897ULL,       WeaponIcon_Other,              false, false, "S-11 矛枪"},
    {0xDE18775FA447A9BFULL,       WeaponIcon_GuidedLauncher,     false, false, "MS-11 导弹井引导器"},
    {0xDDDB2910FF2B24E9ULL,       WeaponIcon_GuidedLauncher,     false, false, "MS-11 单兵导弹发射井"},
    {0x7617642765AC38C7ULL,       WeaponIcon_ExpendableLauncher, false, false, "EAT-411 荡平者"},
    {0x6CFCC7F8801A0266ULL,       WeaponIcon_Flamethrower,       false, false, "40-K 热熔枪"},
    {0xB16C9D490AA59B77ULL,       WeaponIcon_MachineGun,         false, false, "MGX-42 子弹风暴"},
    {0x5F3EC9BDA2BD8553ULL,       WeaponIcon_Melee,              false, false, "CQC-20 破门锤"},
    {0x792D5D2A340FD6E6ULL,       WeaponIcon_Melee,              false, false, "CQC-42 砍刀"},
    {0xB0F1B354BA1D38D8ULL,       WeaponIcon_Melee,              false, false, "CQC-1 唯一真旗"},
    {0xBF4CFD2AEABFB5A4ULL,       WeaponIcon_Melee,              false, false, "CQC-9 除叶工具"},
    // Build b26568081 新增主/副/近战武器
    {0xD6B1FB05B9109353ULL,       WeaponIcon_Pistol,             false, false, "P-11 治疗剂手枪"},
    {0xDBB6C961C59FADC1ULL,       WeaponIcon_Pistol,             false, false, "P/40-K 爆弹手枪"},
    {0x027DEC442CC26A90ULL,       WeaponIcon_Pistol,             false, false, "P-44 迷雾"},
    {0x4FB0F8C02F55C82BULL,       WeaponIcon_Flamethrower,       false, false, "FLAM-66 火炬手"},
    {0x1ABBFF60D26BA391ULL,       WeaponIcon_MarksmanRifle,      false, false, "R/40-K 高能精确射手步枪"},
    {0x41F2DEF484634B59ULL,       WeaponIcon_MarksmanRifle,      false, false, "R-40 视界者"},
    {0xF0338468DCDB6A6CULL,       WeaponIcon_MarksmanRifle,      false, false, "R-72 审查官"},
    {0xB80951732A5F58F4ULL,       WeaponIcon_AssaultRifle,       false, false, "AR-23L “解放者”传承"},
    {0x7E1F76163C667E4BULL,       WeaponIcon_Melee,              false, false, "CQC-73 堑壕工具"},
    {0xE85E623F93F96FB3ULL,       WeaponIcon_Melee,              false, false, "CQC-72 堑壕工具"},
    {0x35AE2E64523FAA77ULL,       WeaponIcon_PlasmaArc,          false, false, "PLAS-1 焦土"},
    {0x3781C27A0009851DULL,       WeaponIcon_EnergyLaser,        false, false, "LAS-16 镰刀"},
};

struct KnownBackpackEntry {
    std::uint64_t hash;
    BackpackKind  kind;
    std::int32_t  default_max_charges; // 当配置表为空时的权威默认容量上限
    const char*   name_zh;
};

// 全系列背包精确分类与默认上限表（100% 覆盖补给/C4/护盾/双组件护盾/喷气/悬浮/传送/守卫犬/弹药包/地狱火）
constexpr KnownBackpackEntry kKnownBackpacks[] = {
    // 1. 补给背包 (4格)
    {0x4EF9A47109239A58ULL, BackpackKind::SupplyPack,                    4,   "B-1 补给背包"},
    // 2. C4 遥控炸药背包 (6块)
    {kHashC4PackMain,       BackpackKind::C4Pack,                        6,   "B/MD C4 炸药包"},
    {kHashC4PackStratagem,  BackpackKind::C4Pack,                        6,   "B/MD C4 炸药包"},
    {kHashC4PackVariant,    BackpackKind::C4Pack,                        6,   "B/MD C4 炸药包"},
    // 3. 能量护盾生成包 / 定向能量护盾 / 双组件护盾弹链包
    {0x12C8D71AC3897A5CULL, BackpackKind::ShieldPack,                    0,   "SH-32 护盾生成包"},
    {0xA4E796F84801B40AULL, BackpackKind::ShieldPack,                    0,   "SH-51 定向护盾"},
    {0xB56FA3F5510000ABULL, BackpackKind::ShieldPack,                    0,   "SH-51 定向护盾"},
    {kHashHeirApparentPack, BackpackKind::ShieldPack,                    200, "继任者护盾弹链包"},
    // 4. 喷气背包 / 悬浮背包
    {0x59C5CA839449B379ULL, BackpackKind::JumpPack,                      0,   "LIFT-850 喷气背包"},
    {0x5EC80F4F1CDB66CFULL, BackpackKind::HoverPack,                     0,   "LIFT-860 悬浮背包"},
    // 5. 守卫犬无人机全系列 (实弹/激光/毒气/烈焰/电弧)
    {0x255EBC5767D7CEECULL, BackpackKind::GuardDog,                      8,   "AX/AR-23 护卫犬"},
    {0xAF9B683CCB6DDC02ULL, BackpackKind::GuardDog,                      0,   "AX/LAS-5 激光护卫犬"},
    {0xBFFCB4CD971A8EDAULL, BackpackKind::GuardDog,                      6,   "AX/TX-13 毒气护卫犬"},
    {0x3015626AA69F8D4DULL, BackpackKind::GuardDog,                      6,   "AX/FLAM-75 烈焰护卫犬"},
    {0xC28DA712B12E3DFAULL, BackpackKind::GuardDog,                      0,   "AX/ARC-3 电弧护卫犬"},
    {0xDFC8B9519169B67AULL, BackpackKind::GuardDog,                      6,   "AX 护卫犬背包"},
    {0xE88A5AA58ABB9D81ULL, BackpackKind::GuardDog,                      6,   "AX 护卫犬背包"},
    // 6. 支援重武器专用弹药背包
    {0xE60AE045E0090F4CULL, BackpackKind::AmmoPack_AC_RR_Spear_Airburst, 10,  "AC-8 机炮弹药包"},
    {0x96DFC6542AA22980ULL, BackpackKind::AmmoPack_AC_RR_Spear_Airburst, 5,   "GR-8 无后坐力弹药包"},
    {0x8EC3026B5F2E579AULL, BackpackKind::AmmoPack_AC_RR_Spear_Airburst, 3,   "FAF-14 飞矛导弹包"},
    {0xE75CD68E858A12ACULL, BackpackKind::AmmoPack_AC_RR_Spear_Airburst, 5,   "RL-77 空爆火箭包"},
    {0xB8FEB0CC191C1EF3ULL, BackpackKind::AmmoPack_AC_RR_Spear_Airburst, 4,   "W.A.S.P. 弹药包"},
    {0x056DE1C5E21E723EULL, BackpackKind::AmmoPack_AC_RR_Spear_Airburst, 500, "M-1000 极限弹链包"},
    {0x43EB1C3C1A1860E0ULL, BackpackKind::AmmoPack_AC_RR_Spear_Airburst, 200, "B/FLAM-80 燃料背包"},
    {0xBB4B15B588F974FDULL, BackpackKind::AmmoPack_AC_RR_Spear_Airburst, 40,  "GL-28 榴弹弹链包"},
    {0x0949EEB3DC920324ULL, BackpackKind::AmmoPack_AC_RR_Spear_Airburst, 4,   "AMW-20 尖峰弹药包"},
    {0x0A55E504092B981DULL, BackpackKind::SupplyPack,                    4,   "战地医疗支援背包"},
    {0x1B00BCA55E364292ULL, BackpackKind::AmmoPack_AC_RR_Spear_Airburst, 6,   "支援弹药背包"},
    {0x26BDDF070C31B275ULL, BackpackKind::AmmoPack_AC_RR_Spear_Airburst, 6,   "支援弹药背包"},
    {0x35B5AF8B1E859540ULL, BackpackKind::AmmoPack_AC_RR_Spear_Airburst, 6,   "支援弹药背包"},
    {0x35F50DEC0EC647C6ULL, BackpackKind::AmmoPack_AC_RR_Spear_Airburst, 6,   "支援弹药背包"},
    // 7. B-100 便携式地狱火炸弹
    {0x9ACE8638421ABC8EULL, BackpackKind::PortableHellbomb,              1,   "B-100 便携地狱火"},
    {0x77C52E494527AA8AULL, BackpackKind::PortableHellbomb,              1,   "B-100 便携地狱火"},
    // 8. 其他特种背包 (LIFT-182 传送包 / SH-20 防弹护盾)
    {kHashWarpPackLift182,  BackpackKind::Other,                         0,   "LIFT-182 传送背包"},
    {0x967ED15E0BAE363BULL, BackpackKind::Other,                         0,   "SH-20 防弹护盾"},
    {0x5F9AEAC72B738298ULL, BackpackKind::Other,                         0,   "SH-20 防弹护盾"},
    {0xF5C67AED5CB5ACA0ULL, BackpackKind::Other,                         0,   "SH-20 防弹护盾"},
};

[[nodiscard]] const KnownWeaponEntry* FindKnownWeapon(std::uint64_t hash) noexcept {
    if (hash == 0ULL) {
        return nullptr;
    }
    for (const auto& entry : kKnownWeapons) {
        if (entry.hash == hash) {
            return &entry;
        }
    }
    return nullptr;
}

[[nodiscard]] const KnownBackpackEntry* FindKnownBackpack(std::uint64_t hash) noexcept {
    if (hash == 0ULL) {
        return nullptr;
    }
    for (const auto& entry : kKnownBackpacks) {
        if (entry.hash == hash) {
            return &entry;
        }
    }
    return nullptr;
}

// 精确武器 <-> 配对弹药背包哈希映射（杜绝将无关的 B-1 补给包/C4 包/护卫犬/外骨骼臂误判为支援武器备弹）
[[nodiscard]] constexpr std::uint64_t FindPairedAmmoHash(std::uint64_t weapon_hash) noexcept {
    switch (weapon_hash) {
        case 0xA8CFFB316F0B5C5FULL: return 0xE60AE045E0090F4CULL; // AC-8 机炮 -> AC-8 机炮弹药包
        case 0x9F80D67A12A7E40FULL: return 0x96DFC6542AA22980ULL; // GR-8 无后坐力炮 -> GR-8 无后坐力弹药包
        case 0x25AA2FD4643CF4EEULL: return 0x8EC3026B5F2E579AULL; // FAF-14 飞矛 -> FAF-14 飞矛导弹包
        case 0x26E40437EA275296ULL: return 0xE75CD68E858A12ACULL; // RL-77 空爆火箭 -> RL-77 空爆火箭包
        case 0xCC786F6491FE7E65ULL: return 0xB8FEB0CC191C1EF3ULL; // StA-X3 W.A.S.P. -> W.A.S.P. 弹药包
        case 0x43A58CB89CFA197CULL: return 0x056DE1C5E21E723EULL; // M-1000 重装机枪 -> M-1000 极限弹链包
        case 0x78A8185F63A70795ULL:
        case 0xCB2F401FA0C967B9ULL: return 0x43EB1C3C1A1860E0ULL; // B/FLAM-80 焚燃者 -> B/FLAM-80 燃料背包
        case 0x88C2D09AD85A7C9FULL:
        case 0x2B255A29AB3F9D8AULL: return 0xBB4B15B588F974FDULL; // GL-28 弹链式榴弹 -> GL-28 榴弹弹链包
        case 0xB814EECE17533BC4ULL: return 0x0949EEB3DC920324ULL; // AMW-20 尖峰 -> AMW-20 尖峰弹药包
        case 0xC4B01B148C6BC791ULL: return kHashHeirApparentPack; // 继任者机枪 -> 继任者护盾弹链包
        default:                    return 0ULL;
    }
}

[[nodiscard]] bool ContainsAsciiCaseInsensitive(const char* hay, const char* needle) noexcept {
    if (hay == nullptr || needle == nullptr || needle[0] == '\0') {
        return false;
    }
    for (std::size_t i = 0u; i < 128u && hay[i] != '\0'; ++i) {
        std::size_t j = 0u;
        while (j < 64u && needle[j] != '\0' && hay[i + j] != '\0') {
            char a = hay[i + j];
            char b = needle[j];
            if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + ('a' - 'A'));
            if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + ('a' - 'A'));
            if (a != b) {
                break;
            }
            ++j;
        }
        if (needle[j] == '\0') {
            return true;
        }
    }
    return false;
}

// 根据已知映射表、内置英文型号前缀与槽位号推断精准武器图标分类
[[nodiscard]] WeaponIconKind InferWeaponIconKind(
    std::uint64_t type_hash,
    std::uint32_t slot_index_1based,
    bool is_heat_weapon,
    const char* name_en) noexcept {
    if (const KnownWeaponEntry* kw = FindKnownWeapon(type_hash)) {
        return kw->icon;
    }
    if (name_en != nullptr && name_en[0] != '\0') {
        if (ContainsAsciiCaseInsensitive(name_en, "LAS-99") || ContainsAsciiCaseInsensitive(name_en, "Quasar")) {
            return WeaponIcon_QuasarLaserCannon;
        }
        if (ContainsAsciiCaseInsensitive(name_en, "LAS-") || ContainsAsciiCaseInsensitive(name_en, "Scythe") ||
            ContainsAsciiCaseInsensitive(name_en, "Sickle") || ContainsAsciiCaseInsensitive(name_en, "Dagger")) {
            return WeaponIcon_EnergyLaser;
        }
        if (ContainsAsciiCaseInsensitive(name_en, "PLAS-") || ContainsAsciiCaseInsensitive(name_en, "ARC-") ||
            ContainsAsciiCaseInsensitive(name_en, "Blitzer") || ContainsAsciiCaseInsensitive(name_en, "Scorcher") ||
            ContainsAsciiCaseInsensitive(name_en, "Purifier")) {
            return WeaponIcon_PlasmaArc;
        }
        if (ContainsAsciiCaseInsensitive(name_en, "SG-") || ContainsAsciiCaseInsensitive(name_en, "Breaker") ||
            ContainsAsciiCaseInsensitive(name_en, "Punisher") || ContainsAsciiCaseInsensitive(name_en, "Halt") ||
            ContainsAsciiCaseInsensitive(name_en, "Cookout")) {
            return WeaponIcon_Shotgun;
        }
        if (ContainsAsciiCaseInsensitive(name_en, "SMG-") || ContainsAsciiCaseInsensitive(name_en, "Defender") ||
            ContainsAsciiCaseInsensitive(name_en, "Knight") || ContainsAsciiCaseInsensitive(name_en, "Reprimand") ||
            ContainsAsciiCaseInsensitive(name_en, "Pummeler")) {
            return WeaponIcon_SubmachineGun;
        }
        if (ContainsAsciiCaseInsensitive(name_en, "R-") || ContainsAsciiCaseInsensitive(name_en, "Diligence") ||
            ContainsAsciiCaseInsensitive(name_en, "Constitution") || ContainsAsciiCaseInsensitive(name_en, "Deadeye")) {
            return WeaponIcon_MarksmanRifle;
        }
        if (ContainsAsciiCaseInsensitive(name_en, "CB-") || ContainsAsciiCaseInsensitive(name_en, "JAR-") ||
            ContainsAsciiCaseInsensitive(name_en, "Eruptor") || ContainsAsciiCaseInsensitive(name_en, "Crossbow") ||
            ContainsAsciiCaseInsensitive(name_en, "GP-")) {
            return WeaponIcon_Explosive;
        }
        if (ContainsAsciiCaseInsensitive(name_en, "FLAM-") || ContainsAsciiCaseInsensitive(name_en, "Torcher") ||
            ContainsAsciiCaseInsensitive(name_en, "Crisper") || ContainsAsciiCaseInsensitive(name_en, "TX-")) {
            return WeaponIcon_Flamethrower;
        }
        if (ContainsAsciiCaseInsensitive(name_en, "CQC-") || ContainsAsciiCaseInsensitive(name_en, "Lance") ||
            ContainsAsciiCaseInsensitive(name_en, "Baton") || ContainsAsciiCaseInsensitive(name_en, "Hatchet") ||
            ContainsAsciiCaseInsensitive(name_en, "Saber")) {
            return WeaponIcon_Melee;
        }
        if (ContainsAsciiCaseInsensitive(name_en, "P-") || ContainsAsciiCaseInsensitive(name_en, "Senator") ||
            ContainsAsciiCaseInsensitive(name_en, "Verdict") || ContainsAsciiCaseInsensitive(name_en, "Redeemer") ||
            ContainsAsciiCaseInsensitive(name_en, "Talon") || ContainsAsciiCaseInsensitive(name_en, "Peacemaker")) {
            return WeaponIcon_Pistol;
        }
        if (ContainsAsciiCaseInsensitive(name_en, "AR-") || ContainsAsciiCaseInsensitive(name_en, "BR-") ||
            ContainsAsciiCaseInsensitive(name_en, "Liberator") || ContainsAsciiCaseInsensitive(name_en, "Adjudicator") ||
            ContainsAsciiCaseInsensitive(name_en, "Tenderizer")) {
            return WeaponIcon_AssaultRifle;
        }
    }
    if (is_heat_weapon) {
        return WeaponIcon_EnergyLaser;
    }
    if (slot_index_1based == 2u) {
        return WeaponIcon_Pistol;
    }
    if (slot_index_1based == 3u) {
        return WeaponIcon_MachineGun;
    }
    return WeaponIcon_AssaultRifle;
}

// ============================================================================
// 4. 哨兵读取、ECS 开放寻址哈希查找、描述符身份校验与 DataLibrary 静态表查找
// ============================================================================

struct RuntimeSentinels {
    std::uint32_t invalid_ent0{kDefaultInvalidEntity};
    std::uint32_t invalid_ent1{kDefaultInvalidEntity};
    std::uint32_t invalid_item{kDefaultInvalidEntity};
    std::uint32_t invalid_net{kDefaultInvalidNetId};
};

[[nodiscard]] RuntimeSentinels ReadRuntimeSentinels() noexcept {
    RuntimeSentinels s{};
    const std::uintptr_t a0 = ResolveGameRva(equip_rva::kInvalidEntitySentinel0);
    if (a0 != 0u) {
        s.invalid_ent0 = SafeReadValue<std::uint32_t>(a0, kDefaultInvalidEntity);
    }
    const std::uintptr_t a1 = ResolveGameRva(equip_rva::kInvalidEntitySentinel1);
    if (a1 != 0u) {
        s.invalid_ent1 = SafeReadValue<std::uint32_t>(a1, s.invalid_ent0);
    }
    const std::uintptr_t ai = ResolveGameRva(equip_rva::kInvalidItemIdSentinel);
    if (ai != 0u) {
        s.invalid_item = SafeReadValue<std::uint32_t>(ai, s.invalid_ent0);
    }
    const std::uintptr_t an = ResolveGameRva(equip_rva::kInvalidNetworkIdSentinel);
    if (an != 0u) {
        s.invalid_net = SafeReadValue<std::uint32_t>(an, kDefaultInvalidNetId);
    }
    return s;
}

[[nodiscard]] inline bool IsValidEntityId(std::uint32_t ent, const RuntimeSentinels& s) noexcept {
    return ent != 0u &&
           ent != kDefaultInvalidEntity &&
           ent != s.invalid_ent0 &&
           ent != s.invalid_ent1 &&
           ent != s.invalid_item;
}

[[nodiscard]] inline bool IsValidNetworkId(std::uint32_t net_id, const RuntimeSentinels& s) noexcept {
    return net_id != 0u &&
           net_id != kDefaultInvalidNetId &&
           net_id != kDefaultInvalidEntity &&
           net_id != s.invalid_net;
}

// 通用 20B EcsEntityHashMap 开放寻址查找 (证据[A]: 0x0786A2E..0x0786A89 / 0x088DF50)
[[nodiscard]] bool LookupEcsHashMap(
    std::uintptr_t map_addr,
    std::uint32_t key,
    std::uint32_t& out_val) noexcept {
    out_val = kDefaultInvalidEntity;
    if (!IsCanonicalUserAddress(map_addr)) {
        return false;
    }

    RawEcsHashMap20 hm{};
    if (!SafeRead(map_addr, hm)) {
        return false;
    }
    if (!IsCanonicalUserAddress(hm.slots_ptr) || !IsPowerOfTwoBounded(hm.capacity)) {
        return false;
    }
    if (key == hm.empty_key) {
        return false;
    }

    const std::uint32_t mask      = hm.capacity - 1u;
    const std::uint32_t seed      = key * hm.multiplier;
    const std::uint32_t max_steps = std::min(hm.capacity, kMaxHashProbeSteps);

    for (std::uint32_t step = 0u; step < max_steps; ++step) {
        const std::uint32_t bucket = (seed + step) & mask;
        RawHashSlot8 slot{};
        if (!SafeRead(hm.slots_ptr + static_cast<std::uintptr_t>(bucket) * sizeof(RawHashSlot8), slot)) {
            return false;
        }
        if (slot.key == key) {
            if (slot.value == kDefaultInvalidEntity || slot.value > kMaxSoaDenseIndex) {
                return false;
            }
            out_val = slot.value;
            return true;
        }
        if (slot.key == hm.empty_key) {
            return false;
        }
    }
    return false;
}

// 通过 EntitySystemRoot::entity_map 查找实体 24B 描述符，强制回读校验 desc.entity_id == entity_id
[[nodiscard]] bool ResolveEntityDescriptor(
    std::uintptr_t entity_root,
    std::uint32_t entity_id,
    RawEntityDescriptor24& out_desc) noexcept {
    out_desc = RawEntityDescriptor24{};
    if (!IsCanonicalUserAddress(entity_root) || entity_id == 0u || entity_id == kDefaultInvalidEntity) {
        return false;
    }

    std::uint32_t desc_idx = 0u;
    if (!LookupEcsHashMap(entity_root + kEntityRoot_EntityMapOff, entity_id, desc_idx)) {
        return false;
    }

    const std::uintptr_t desc_addr =
        entity_root + kEntityRoot_DescriptorsOff +
        static_cast<std::uintptr_t>(desc_idx) * kEntityDesc_Stride;
    if (!SafeRead(desc_addr, out_desc)) {
        return false;
    }
    if (out_desc.entity_id != entity_id) {
        out_desc = RawEntityDescriptor24{};
        return false;
    }
    return true;
}

// 通过 EntitySystemRoot::network_map 查找网络 GOID 对应的实体描述符，强制回读校验 desc.network_id == net_id
// 证据[A]: 0x0E69CA0..0x0E69D20 & #42 第4条
[[nodiscard]] bool ResolveNetworkDescriptor(
    std::uintptr_t entity_root,
    std::uint32_t network_id,
    const RuntimeSentinels& sentinels,
    RawEntityDescriptor24& out_desc) noexcept {
    out_desc = RawEntityDescriptor24{};
    if (!IsCanonicalUserAddress(entity_root) || !IsValidNetworkId(network_id, sentinels)) {
        return false;
    }

    std::uint32_t desc_idx = 0u;
    if (!LookupEcsHashMap(entity_root + kEntityRoot_NetworkMapOff, network_id, desc_idx)) {
        return false;
    }

    const std::uintptr_t desc_addr =
        entity_root + kEntityRoot_DescriptorsOff +
        static_cast<std::uintptr_t>(desc_idx) * kEntityDesc_Stride;
    if (!SafeRead(desc_addr, out_desc)) {
        return false;
    }
    if (out_desc.network_id != network_id || !IsValidEntityId(out_desc.entity_id, sentinels)) {
        out_desc = RawEntityDescriptor24{};
        return false;
    }
    return true;
}

// 通过 EntitySystemRoot::unit_handle_map (+0xF2C9A8) 将 Stingray UnitRef.raw 转换为 ECS entity_id
// 证据[A]: 0x0E69A80..0x0E69B22 (slot.value 直接存放 entity_id)
[[nodiscard]] std::uint32_t ResolveUnitHandleToEntityId(
    std::uintptr_t entity_root,
    std::uint32_t unit_handle,
    const RuntimeSentinels& sentinels) noexcept {
    if (!IsCanonicalUserAddress(entity_root) || unit_handle == 0u || unit_handle == kDefaultInvalidEntity) {
        return 0u;
    }
    RawEcsHashMap20 hm{};
    if (!SafeRead(entity_root + kEntityRoot_UnitHandleMapOff, hm)) {
        return 0u;
    }
    if (!IsCanonicalUserAddress(hm.slots_ptr) || !IsPowerOfTwoBounded(hm.capacity) || unit_handle == hm.empty_key) {
        return 0u;
    }

    const std::uint32_t mask      = hm.capacity - 1u;
    const std::uint32_t seed      = unit_handle * hm.multiplier;
    const std::uint32_t max_steps = std::min(hm.capacity, kMaxHashProbeSteps);

    for (std::uint32_t step = 0u; step < max_steps; ++step) {
        const std::uint32_t bucket = (seed + step) & mask;
        RawHashSlot8 slot{};
        if (!SafeRead(hm.slots_ptr + static_cast<std::uintptr_t>(bucket) * sizeof(RawHashSlot8), slot)) {
            return 0u;
        }
        if (slot.key == unit_handle) {
            return IsValidEntityId(slot.value, sentinels) ? slot.value : 0u;
        }
        if (slot.key == hm.empty_key) {
            return 0u;
        }
    }
    return 0u;
}

// 从组件自身的回指描述符数组 (*(mgr + back_ptr_off) + rt_idx * 8) 兜底获取 type_hash
[[nodiscard]] std::uint64_t ReadTypeHashFromBackDescriptor(
    std::uintptr_t mgr_addr,
    std::uintptr_t back_ptr_off,
    std::uint32_t rt_idx,
    std::uint32_t expected_entity_id) noexcept {
    if (!IsCanonicalUserAddress(mgr_addr) || rt_idx > kMaxSoaDenseIndex) {
        return 0ULL;
    }
    std::uintptr_t back_arr = 0u;
    if (!SafeReadPtr(mgr_addr + back_ptr_off, back_arr)) {
        return 0ULL;
    }
    std::uintptr_t desc_ptr = 0u;
    if (!SafeReadPtr(back_arr + static_cast<std::uintptr_t>(rt_idx) * sizeof(std::uintptr_t), desc_ptr)) {
        return 0ULL;
    }
    RawEntityDescriptor24 desc{};
    if (!SafeRead(desc_ptr, desc)) {
        return 0ULL;
    }
    if (desc.entity_id != expected_entity_id) {
        return 0ULL;
    }
    return desc.type_hash;
}

// DataLibrary 固定桶数静态配置表查找（完整 64 位哈希取模：type_hash % bucket_count）
// 证据[A]: 0x04FB666 (mul rcx 64位 % 552)、0x0505DB6 (% 50)、0x050A6F6 (% 60)、
//          0x0511466 (% 702)、0x0516326 (% 60)、0x05031B6 (% 30)、0x0503C06 (% 6)
[[nodiscard]] bool LookupStaticDlRecord(
    std::uintptr_t entity_root,
    std::uintptr_t dl_ptr_offset_in_root,
    std::uint64_t type_hash,
    std::uint32_t bucket_count,
    std::uintptr_t record_stride,
    std::uintptr_t& out_record_addr) noexcept {
    out_record_addr = 0u;
    if (!IsCanonicalUserAddress(entity_root) || type_hash == 0ULL || bucket_count == 0u) {
        return false;
    }

    std::uintptr_t table_base = 0u;
    if (!SafeReadPtr(entity_root + dl_ptr_offset_in_root, table_base)) {
        return false;
    }

    #pragma pack(push, 1)
    struct DlBucket16 {
        std::uint64_t key_hash;
        std::uint32_t record_index;
        std::uint32_t pad;
    };
    #pragma pack(pop)
    static_assert(sizeof(DlBucket16) == 16, "DlBucket16 必须为 16 字节");

    std::uint32_t bucket = static_cast<std::uint32_t>(type_hash % static_cast<std::uint64_t>(bucket_count));
    const std::uint32_t max_steps   = std::min(bucket_count, kMaxHashProbeSteps);
    const std::uintptr_t values_off = static_cast<std::uintptr_t>(bucket_count) * sizeof(DlBucket16);

    for (std::uint32_t step = 0u; step < max_steps; ++step) {
        DlBucket16 entry{};
        if (!SafeRead(table_base + static_cast<std::uintptr_t>(bucket) * sizeof(DlBucket16), entry)) {
            return false;
        }
        if (entry.key_hash == type_hash) {
            if (entry.record_index > kMaxSoaDenseIndex) {
                return false;
            }
            out_record_addr =
                table_base + values_off +
                static_cast<std::uintptr_t>(entry.record_index) * record_stride;
            return IsCanonicalUserAddress(out_record_addr);
        }
        if (entry.key_hash == 0ULL) {
            return false;
        }
        bucket = (bucket + 1u < bucket_count) ? (bucket + 1u) : 0u;
    }
    return false;
}

// 统一解析组件配置记录地址：优先查组件自身配置覆盖表 (entity_id -> cfg_idx)，未命中回退 DataLibrary 静态表
[[nodiscard]] bool ResolveComponentConfigRecord(
    std::uintptr_t mgr_addr,
    std::uintptr_t cfg_map_off,
    std::uintptr_t cfg_arr_ptr_off,
    std::uintptr_t cfg_stride,
    std::uint32_t entity_id,
    std::uintptr_t entity_root,
    std::uintptr_t dl_ptr_off_in_root,
    std::uint32_t dl_buckets,
    std::uint64_t type_hash,
    std::uintptr_t& out_cfg_addr) noexcept {
    out_cfg_addr = 0u;

    if (IsCanonicalUserAddress(mgr_addr) && entity_id != 0u && entity_id != kDefaultInvalidEntity) {
        std::uint32_t cfg_idx = 0u;
        if (LookupEcsHashMap(mgr_addr + cfg_map_off, entity_id, cfg_idx)) {
            std::uintptr_t cfg_arr = 0u;
            if (SafeReadPtr(mgr_addr + cfg_arr_ptr_off, cfg_arr)) {
                const std::uintptr_t candidate =
                    cfg_arr + static_cast<std::uintptr_t>(cfg_idx) * cfg_stride;
                if (IsCanonicalUserAddress(candidate)) {
                    out_cfg_addr = candidate;
                    return true;
                }
            }
        }
    }

    if (dl_buckets > 0u && type_hash != 0ULL) {
        return LookupStaticDlRecord(
            entity_root, dl_ptr_off_in_root, type_hash, dl_buckets, cfg_stride, out_cfg_addr);
    }
    return false;
}

// 查询 EquipmentComponent::equipment_type（17 = 专用弹药背包，18 = 外部弹链供弹武器/背包，0x19 = 搬运物）
// 返回 false 表示读取失败，绝不以 0 冒充合法非搬运物背包类型！
[[nodiscard]] bool TryReadEquipmentType(
    std::uint32_t entity_id,
    std::uint64_t type_hash,
    std::uintptr_t entity_root,
    std::uint32_t& out_type) noexcept {
    out_type = 0u;
    std::uintptr_t equip_mgr = 0u;
    (void)SafeReadGameGlobalPtr(equip_rva::kEquipmentComponentPtr, equip_mgr);

    std::uintptr_t cfg_addr = 0u;
    if (!ResolveComponentConfigRecord(
            equip_mgr,
            kEquip_CfgMapOff,
            kEquip_CfgArrPtrOff,
            kEquip_CfgStride,
            entity_id,
            entity_root,
            kDlBase_EquipmentOff,
            kEquip_DlBuckets,
            type_hash,
            cfg_addr)) {
        return false;
    }
    return SafeRead(cfg_addr + kEquip_CfgTypeOff, out_type);
}

// ============================================================================
// 5. 各子组件精确状态读取器（Deposit / Shield / Recharge / Health / Displacement / Weapon）
// ============================================================================

struct DepositReadout {
    bool          found{false};                   // 仅当储量字段在合法范围 [0, 99999] 内时为 true；负值/脏值保持 false 杜绝误报空包
    bool          row_present{false};             // Deposit 运行时行是否存在（即便 amount 异常也可保留 child_net_id / assisted_reload）
    std::int32_t  current{-1};
    std::int32_t  capacity{0};
    std::uint32_t child_net_id{0};
    std::uint64_t assisted_reload_weapon_hash{0}; // DepositComponent +0x88 辅助装填配对武器哈希
};

// 读取 DepositComponent (*0x02CE1798) 真实剩余数量与容量上限（补给包 / C4 炸药包 / 弹药包 / 护卫犬备用装填）
[[nodiscard]] DepositReadout ReadDepositState(
    std::uint32_t entity_id,
    std::uint64_t& io_type_hash,
    std::uintptr_t entity_root) noexcept {
    DepositReadout res{};
    std::uintptr_t dep_mgr = 0u;
    if (!SafeReadGameGlobalPtr(equip_rva::kDepositComponentPtr, dep_mgr)) {
        return res;
    }

    std::uint32_t rt_idx = 0u;
    if (!LookupEcsHashMap(dep_mgr + kDep_MapOff, entity_id, rt_idx)) {
        return res;
    }

    std::uintptr_t rows_ptr = 0u;
    if (!SafeReadPtr(dep_mgr + kDep_RowsPtrOff, rows_ptr)) {
        return res;
    }

    RawDepositSlot8 slot{};
    if (!SafeRead(rows_ptr + static_cast<std::uintptr_t>(rt_idx) * kDep_RowStride, slot)) {
        return res;
    }

    if (io_type_hash == 0ULL) {
        io_type_hash = ReadTypeHashFromBackDescriptor(dep_mgr, kDep_BackDescPtrOff, rt_idx, entity_id);
    }

    res.row_present  = true;
    res.child_net_id = slot.child_net_id;
    // 严格拒绝负值或越界脏内存：绝不将负值钳成 0 并置 found=true，防止误报红标空包！
    if (slot.amount >= 0 && slot.amount <= 99999) {
        res.found   = true;
        res.current = slot.amount;
    }

    std::uintptr_t cfg_addr = 0u;
    if (ResolveComponentConfigRecord(
            dep_mgr,
            kDep_CfgMapOff,
            kDep_CfgArrPtrOff,
            kDep_CfgStride,
            entity_id,
            entity_root,
            kDlBase_DepositOff,
            kDep_DlBuckets,
            io_type_hash,
            cfg_addr)) {
        const std::int32_t cap = SafeReadValue<std::int32_t>(cfg_addr + kDep_CfgCapacityOff, 0);
        if (cap > 0 && cap <= 99999) {
            res.capacity = cap;
        }
        res.assisted_reload_weapon_hash =
            SafeReadValue<std::uint64_t>(cfg_addr + kDep_CfgAssistedWeaponOff, 0ULL);
    }
    return res;
}

// 第 3 层联动弹药查询：WeaponLinkedAmmoComponent (*0x02CE1C60)
// 证据[A]: map +0x20, rows +0x48 stride 36B (+0x00 uint32_t linked_eid)
[[nodiscard]] bool ReadLinkedAmmoEntity(
    std::uint32_t weapon_entity,
    const RuntimeSentinels& sentinels,
    std::uint32_t& out_linked_eid) noexcept {
    out_linked_eid = 0u;
    std::uintptr_t linked_mgr = 0u;
    if (!SafeReadGameGlobalPtr(equip_rva::kLinkedAmmoComponentPtr, linked_mgr)) {
        return false;
    }

    std::uint32_t rt_idx = 0u;
    if (!LookupEcsHashMap(linked_mgr + kLinkedAmmo_MapOff, weapon_entity, rt_idx)) {
        return false;
    }

    std::uintptr_t rows_ptr = 0u;
    if (!SafeReadPtr(linked_mgr + kLinkedAmmo_RowsPtrOff, rows_ptr)) {
        return false;
    }

    const std::uint32_t linked_eid = SafeReadValue<std::uint32_t>(
        rows_ptr + static_cast<std::uintptr_t>(rt_idx) * kLinkedAmmo_RowStride + kLinkedAmmo_LinkedEidOff,
        0u);
    if (!IsValidEntityId(linked_eid, sentinels) || linked_eid == weapon_entity) {
        return false;
    }

    out_linked_eid = linked_eid;
    return true;
}

// 查询 ProjectileWeaponComponent (*0x02CE1888) 是否标记为无限弹药 (+0x24 uint8_t infinite_ammo)
[[nodiscard]] bool IsProjectileWeaponInfiniteAmmo(
    std::uint32_t weapon_entity,
    std::uint64_t type_hash,
    std::uintptr_t entity_root) noexcept {
    std::uintptr_t proj_mgr = 0u;
    (void)SafeReadGameGlobalPtr(equip_rva::kProjectileWeaponPtr, proj_mgr);

    std::uintptr_t cfg_addr = 0u;
    if (!ResolveComponentConfigRecord(
            proj_mgr,
            kProjWpn_CfgMapOff,
            kProjWpn_CfgArrPtrOff,
            kProjWpn_CfgStride,
            weapon_entity,
            entity_root,
            kDlBase_ProjWeaponOff,
            kProjWpn_DlBuckets,
            type_hash,
            cfg_addr)) {
        return false;
    }
    return SafeReadValue<std::uint8_t>(cfg_addr + kProjWpn_CfgInfiniteAmmoOff, 0u) != 0u;
}

// 第 4 层联动备弹兜底：仅用于本机玩家当前手持槽位，安全读取原生 SelfPanel 备弹控件
// 证据[A]: b26568081_hud_telemetry_and_vehicle_parts.md:
//   built_flag = *(uint8_t*)(hud_mgr + 0x24E334) != 0;
//   self_panel = *(HudManager 0x02E28788) + 0x24E3A0;
//   +0x5710 == slot_num, (+0x3A60 & 0x10) != 0, +0x568C i32 reserve, +0x56AC == 4 (infinite)
void TryApplyLocalSelfPanelFallback(
    std::uint32_t slot_index_1based,
    bool allow_reserve_fallback,
    WeaponSlotSnapshot& io_wpn) noexcept {
    if (!io_wpn.valid || io_wpn.is_heat_weapon) {
        return;
    }

    std::uintptr_t hud_mgr = 0u;
    if (!SafeReadGameGlobalPtr(equip_rva::kHudManagerPtr, hud_mgr) ||
        SafeReadValue<std::uint8_t>(hud_mgr + kHudMgr_BuiltFlagOff, 0u) == 0u) {
        return;
    }
    const std::uintptr_t self_panel = hud_mgr + kHudMgr_SelfPanelOff;

    std::uint32_t panel_slot = 0u;
    if (!SafeRead(self_panel + kSelfPanel_SlotNumOff, panel_slot) || panel_slot != slot_index_1based) {
        return;
    }

    // 检查无限弹药展示模式 (+22188 == 4): 强制备弹真零归位，避免误显高数
    const std::uint32_t ammo_mode =
        SafeReadValue<std::uint32_t>(self_panel + kSelfPanel_AmmoModeOff, 0u);
    if (ammo_mode == 4u) {
        io_wpn.spare_mags = 0;
        io_wpn.max_mags   = 0;
        return;
    }

    // 若 ECS 已明确解析出弹匣/弹仓/背包配对/一次性无备弹规则，尊重真零，防止切枪瞬态把旧武器备弹灌入一次性筒子或无包重武
    if (!allow_reserve_fallback || io_wpn.spare_mags > 0 || io_wpn.max_mags > 0) {
        return;
    }

    const std::uint32_t vis_flags =
        SafeReadValue<std::uint32_t>(self_panel + kSelfPanel_SpareVisOff, 0u);
    if ((vis_flags & 0x10u) == 0u) {
        return;
    }

    const std::int32_t reserve =
        SafeReadValue<std::int32_t>(self_panel + kSelfPanel_ReserveOff, -1);
    if (reserve > 0 && reserve <= 9999) {
        io_wpn.spare_mags = reserve;
        if (io_wpn.max_mags < reserve) {
            io_wpn.max_mags = reserve;
        }
    }
}

// 读取单个护盾实体 ShieldComponent (*0x02CE17D8) 的电量比例与破盾状态
// 证据[A]: 0x169F0D7..0x169F10C & #42 第1条
[[nodiscard]] bool ReadSingleShieldEntity(
    std::uintptr_t shield_mgr,
    std::uint32_t shield_entity,
    std::uintptr_t entity_root,
    float& out_ratio,
    bool& out_is_active) noexcept {
    out_ratio     = 0.0f;
    out_is_active = false;
    if (!IsCanonicalUserAddress(shield_mgr)) {
        return false;
    }

    std::uint32_t rt_idx = 0u;
    if (!LookupEcsHashMap(shield_mgr + kShield_MapOff, shield_entity, rt_idx)) {
        return false;
    }

    std::uintptr_t rows_ptr = 0u;
    if (!SafeReadPtr(shield_mgr + kShield_RowsPtrOff, rows_ptr)) {
        return false;
    }

    const std::uintptr_t row_addr = rows_ptr + static_cast<std::uintptr_t>(rt_idx) * kShield_RowStride;
    std::uint8_t is_broken = 0u;
    float        cur_hp    = 0.0f;
    if (!SafeRead(row_addr + kShield_BrokenOff, is_broken) ||
        !SafeRead(row_addr + kShield_CurHpOff, cur_hp)) {
        return false;
    }

    std::uint64_t shield_type_hash =
        ReadTypeHashFromBackDescriptor(shield_mgr, kShield_BackDescPtrOff, rt_idx, shield_entity);
    if (shield_type_hash == 0ULL) {
        RawEntityDescriptor24 desc{};
        if (ResolveEntityDescriptor(entity_root, shield_entity, desc)) {
            shield_type_hash = desc.type_hash;
        }
    }

    float max_hp = 0.0f;
    std::uintptr_t cfg_addr = 0u;
    if (ResolveComponentConfigRecord(
            shield_mgr,
            kShield_CfgMapOff,
            kShield_CfgArrPtrOff,
            kShield_CfgStride,
            shield_entity,
            entity_root,
            kDlBase_ShieldOff,
            kShield_DlBuckets,
            shield_type_hash,
            cfg_addr)) {
        max_hp = SafeReadValue<float>(cfg_addr + kShield_CfgMaxHpOff, 0.0f);
    }

    if (is_broken != 0u) {
        out_is_active = false;
        out_ratio     = 0.0f;
        return true;
    }

    const float safe_cur = (std::isfinite(cur_hp) && cur_hp > 0.0f) ? cur_hp : 0.0f;
    out_is_active = (safe_cur > 0.01f);
    out_ratio     = (std::isfinite(max_hp) && max_hp > 0.01f)
                        ? SafeRatio01(safe_cur, max_hp)
                        : (out_is_active ? 1.0f : 0.0f);
    return true;
}

// 读取护盾背包（支持直接挂载 ShieldComponent，或经 ShieldControllerComponent *0x02CE19C0 指向子护盾网络实体）
// 证据[A]: 0x169EF96..0x169F10C
[[nodiscard]] bool ReadShieldPackState(
    std::uint32_t pack_entity,
    std::uintptr_t entity_root,
    const RuntimeSentinels& sentinels,
    float& out_ratio,
    bool& out_is_active) noexcept {
    std::uintptr_t shield_mgr = 0u;
    if (!SafeReadGameGlobalPtr(equip_rva::kShieldComponentPtr, shield_mgr)) {
        return false;
    }

    // 路径 1: 背包实体自身就在 ShieldComponent 中
    if (ReadSingleShieldEntity(shield_mgr, pack_entity, entity_root, out_ratio, out_is_active)) {
        return true;
    }

    // 路径 2: 经 ShieldControllerComponent (+0x18 哈希表, +0x40 数组 stride 8, +0x04 child_net_id) 解析子护盾实体
    std::uintptr_t ctrl_mgr = 0u;
    if (!SafeReadGameGlobalPtr(equip_rva::kShieldControllerPtr, ctrl_mgr)) {
        return false;
    }

    std::uint32_t ctrl_idx = 0u;
    if (!LookupEcsHashMap(ctrl_mgr + kShieldCtrl_MapOff, pack_entity, ctrl_idx)) {
        return false;
    }

    std::uintptr_t ctrl_rows = 0u;
    if (!SafeReadPtr(ctrl_mgr + kShieldCtrl_RowsPtrOff, ctrl_rows)) {
        return false;
    }

    const std::uint32_t child_net_id = SafeReadValue<std::uint32_t>(
        ctrl_rows + static_cast<std::uintptr_t>(ctrl_idx) * kShieldCtrl_RowStride + kShieldCtrl_ChildNetIdOff,
        sentinels.invalid_net);

    RawEntityDescriptor24 child_desc{};
    if (!ResolveNetworkDescriptor(entity_root, child_net_id, sentinels, child_desc)) {
        // 护盾控制器存在但子护盾实体暂未生成/已破盾销毁 -> 真实状态为破盾冷却态 (0%)，不可误判满盾
        out_ratio     = 0.0f;
        out_is_active = false;
        return true;
    }

    if (ReadSingleShieldEntity(shield_mgr, child_desc.entity_id, entity_root, out_ratio, out_is_active)) {
        return true;
    }

    out_ratio     = 0.0f;
    out_is_active = false;
    return true;
}

// 读取 RechargeComponent (*0x02CE1918) 充能进度（喷气背包 LIFT-850 / 悬浮背包 LIFT-860 等）
// 证据[A]: 0x09FFCE0..0x09FFD88 (ratio = 1.0f - remaining_sec / total_cooldown_sec)
[[nodiscard]] bool ReadRechargeState(
    std::uint32_t entity_id,
    std::uint64_t& io_type_hash,
    std::uintptr_t entity_root,
    float& out_charge_ratio,
    float& out_cooldown_ratio) noexcept {
    out_charge_ratio   = 1.0f;
    out_cooldown_ratio = 0.0f;

    std::uintptr_t rech_mgr = 0u;
    if (!SafeReadGameGlobalPtr(equip_rva::kRechargeComponentPtr, rech_mgr)) {
        return false;
    }

    std::uint32_t rt_idx = 0u;
    if (!LookupEcsHashMap(rech_mgr + kRecharge_MapOff, entity_id, rt_idx)) {
        return false;
    }

    std::uintptr_t timers_ptr = 0u;
    if (!SafeReadPtr(rech_mgr + kRecharge_TimersPtrOff, timers_ptr)) {
        return false;
    }

    float remaining_sec = 0.0f;
    if (!SafeRead(timers_ptr + static_cast<std::uintptr_t>(rt_idx) * sizeof(float), remaining_sec)) {
        return false;
    }
    if (!std::isfinite(remaining_sec) || remaining_sec < 0.0f) {
        remaining_sec = 0.0f;
    }

    if (io_type_hash == 0ULL) {
        io_type_hash = ReadTypeHashFromBackDescriptor(rech_mgr, kRecharge_BackDescPtrOff, rt_idx, entity_id);
    }

    float total_sec = 0.0f;
    std::uintptr_t cfg_addr = 0u;
    if (ResolveComponentConfigRecord(
            rech_mgr,
            kRecharge_CfgMapOff,
            kRecharge_CfgArrPtrOff,
            kRecharge_CfgStride,
            entity_id,
            entity_root,
            kDlBase_RechargeOff,
            kRecharge_DlBuckets,
            io_type_hash,
            cfg_addr)) {
        total_sec = SafeReadValue<float>(cfg_addr, 0.0f);
    }

    if (std::isfinite(total_sec) && total_sec > 0.01f) {
        out_cooldown_ratio = SafeRatio01(remaining_sec, total_sec);
        out_charge_ratio   = Clamp01(1.0f - out_cooldown_ratio);
    } else {
        out_cooldown_ratio = (remaining_sec > 0.01f) ? 1.0f : 0.0f;
        out_charge_ratio   = 1.0f - out_cooldown_ratio;
    }
    return true;
}

// 读取 HealthComponent (*0x02CE1838) 耐久比例（用于 SH-20 防弹护盾）
// 证据[A]: 0x169EEAA..0x169EEF8 & 0x0933472..0x0933480
[[nodiscard]] bool ReadEntityHealthRatio(std::uint32_t entity_id, float& out_ratio) noexcept {
    out_ratio = 0.0f;
    std::uintptr_t health_mgr = 0u;
    if (!SafeReadGameGlobalPtr(equip_rva::kHealthComponentPtr, health_mgr)) {
        return false;
    }

    std::uint32_t hp_idx = 0u;
    if (!LookupEcsHashMap(health_mgr + kHealth_MapOff, entity_id, hp_idx)) {
        return false;
    }

    std::uintptr_t rec_ptr = 0u;
    std::uintptr_t ext_ptr = 0u;
    if (!SafeReadPtr(health_mgr + kHealth_RecordsPtrOff, rec_ptr) ||
        !SafeReadPtr(health_mgr + kHealth_ExtPtrOff, ext_ptr)) {
        return false;
    }

    const std::int32_t cur_hp = SafeReadValue<std::int32_t>(
        rec_ptr + static_cast<std::uintptr_t>(hp_idx) * kHealth_RecordStride + kHealth_CurHpOff, 0);
    const std::int32_t max_hp = SafeReadValue<std::int32_t>(
        ext_ptr + static_cast<std::uintptr_t>(hp_idx) * kHealth_ExtStride + kHealth_MaxHpOff, 0);
    if (max_hp <= 0) {
        return false;
    }

    out_ratio = SafeRatio01(static_cast<float>(std::max<std::int32_t>(0, cur_hp)), static_cast<float>(max_hp));
    return true;
}

// 读取 DisplacementComponent (*0x02CE1C88) 热裕度比例（用于 LIFT-182 传送背包）
// 证据[A]: 0x169EF0A..0x169F1CD: ratio = 1.0f - min(1.0f, heat_val / 100.0f)
[[nodiscard]] bool ReadDisplacementSafeMargin(std::uint32_t entity_id, float& out_ratio) noexcept {
    out_ratio = 1.0f;
    std::uintptr_t disp_mgr = 0u;
    if (!SafeReadGameGlobalPtr(equip_rva::kDisplacementComponentPtr, disp_mgr)) {
        return false;
    }

    std::uint32_t rt_idx = 0u;
    if (!LookupEcsHashMap(disp_mgr + kDisplace_MapOff, entity_id, rt_idx)) {
        return false;
    }

    std::uintptr_t vals_ptr = 0u;
    if (!SafeReadPtr(disp_mgr + kDisplace_ValuesPtrOff, vals_ptr)) {
        return false;
    }

    float heat_pct = 0.0f;
    if (!SafeRead(vals_ptr + static_cast<std::uintptr_t>(rt_idx) * sizeof(float), heat_pct)) {
        return false;
    }
    if (!std::isfinite(heat_pct) || heat_pct < 0.0f) {
        heat_pct = 0.0f;
    }

    const float norm_heat = std::min(1.0f, heat_pct * 0.01f);
    out_ratio = Clamp01(1.0f - norm_heat);
    return true;
}

// 供掉落装备评估与单测共享的武器附加遥测状态（保留原 WeaponSlotSnapshot ABI 100% 兼容）
struct WeaponExtraTelemetry {
    bool used_rounds{false};
    bool has_extra_rounds_loaded{false};
    bool all_rounds_tubes_valid{true};
    bool heat_overheated{false};
    bool heat_cfg_known{false};
    bool has_valid_ammo_telemetry{false};
};

// 读取激光/热量武器 WeaponHeatComponent (*0x02CE1F08)
// 证据[A]: 0x169ED29..0x169ED52 (+0x50 本地状态) & 0x07713A3..0x07714DF (+0x58 网络同步主状态) & 0x05167C0
[[nodiscard]] bool ReadWeaponHeatState(
    std::uint32_t weapon_entity,
    std::uint64_t& io_type_hash,
    std::uintptr_t entity_root,
    WeaponSlotSnapshot& io_wpn,
    WeaponExtraTelemetry* out_extra = nullptr) noexcept {
    std::uintptr_t heat_mgr = 0u;
    if (!SafeReadGameGlobalPtr(equip_rva::kWeaponHeatComponentPtr, heat_mgr)) {
        return false;
    }

    std::uint32_t rt_idx = 0u;
    if (!LookupEcsHashMap(heat_mgr + kHeat_MapOff, weapon_entity, rt_idx)) {
        return false;
    }

    bool         any_state_read   = false;
    bool         sinks_read_valid = false;
    std::int32_t sinks_left       = 0;
    float        temp_sync        = 0.0f;
    float        temp_local       = 0.0f;
    std::uint8_t overheated_sync  = 0u;
    std::uint8_t overheated_local = 0u;

    // 1) 读取 +0x58 网络同步主状态行 (步长 12B: +0x00 i32 sinks, +0x04 f32 temp_sync, +0x08 u8 overheated_sync)
    std::uintptr_t sinks_arr = 0u;
    if (SafeReadPtr(heat_mgr + kHeat_SinksArrPtrOff, sinks_arr)) {
        const std::uintptr_t sync_entry =
            sinks_arr + static_cast<std::uintptr_t>(rt_idx) * kHeat_SinksStride;
        std::int32_t raw_sinks = 0;
        if (SafeRead(sync_entry, raw_sinks)) {
            // 合法上限过滤：杜绝未配备散热片的无限热武器读出未初始化脏高数
            if (raw_sinks >= 0 && raw_sinks <= kMaxReasonableHeatsinks) {
                sinks_left       = raw_sinks;
                sinks_read_valid = true;
            }
            any_state_read = true;
        }
        float raw_sync_temp = 0.0f;
        if (SafeRead(sync_entry + kHeat_SyncTempOff, raw_sync_temp)) {
            if (std::isfinite(raw_sync_temp) && raw_sync_temp > 0.0f) {
                temp_sync = raw_sync_temp;
            }
            any_state_read = true;
        }
        (void)SafeRead(sync_entry + kHeat_SyncOverheatedOff, overheated_sync);
    }

    // 2) 读取可选的 +0x50 本地模拟热量行 (步长 72B: +0x04 f32 temp_local, +0x10 u8 overheated_local)
    std::uintptr_t temp_arr = 0u;
    if (SafeReadPtr(heat_mgr + kHeat_TempArrPtrOff, temp_arr)) {
        const std::uintptr_t temp_entry =
            temp_arr + static_cast<std::uintptr_t>(rt_idx) * kHeat_TempStride;
        float raw_local_temp = 0.0f;
        if (SafeRead(temp_entry + kHeat_CurTempOff, raw_local_temp)) {
            if (std::isfinite(raw_local_temp) && raw_local_temp > 0.0f) {
                temp_local = raw_local_temp;
            }
            any_state_read = true;
        }
        (void)SafeRead(temp_entry + kHeat_OverheatedOff, overheated_local);
    }

    if (!any_state_read) {
        return false;
    }

    const float cur_temp   = std::max(temp_sync, temp_local);
    const bool  overheated = (overheated_sync != 0u) || (overheated_local != 0u);

    if (io_type_hash == 0ULL) {
        io_type_hash = ReadTypeHashFromBackDescriptor(heat_mgr, kHeat_BackDescPtrOff, rt_idx, weapon_entity);
    }

    float        overheat_temp = 1.0f;
    std::int32_t start_sinks   = 0;
    std::int32_t max_sinks     = 0;
    std::uint8_t needs_reload  = 0u;
    std::uintptr_t cfg_addr    = 0u;
    const bool has_cfg = ResolveComponentConfigRecord(
            heat_mgr,
            kHeat_CfgMapOff,
            kHeat_CfgArrPtrOff,
            kHeat_CfgStride,
            weapon_entity,
            entity_root,
            kDlBase_WeaponHeatOff,
            kHeat_DlBuckets,
            io_type_hash,
            cfg_addr);
    if (has_cfg) {
        overheat_temp = SafeReadValue<float>(cfg_addr + kHeat_CfgOverheatTempOff, 1.0f);
        const std::int32_t raw_start = SafeReadValue<std::int32_t>(cfg_addr + kHeat_CfgStartSinksOff, 0);
        const std::int32_t raw_max   = SafeReadValue<std::int32_t>(cfg_addr + kHeat_CfgMaxSinksOff, 0);
        start_sinks  = (raw_start > 0 && raw_start <= kMaxReasonableHeatsinks) ? raw_start : 0;
        max_sinks    = (raw_max > 0 && raw_max <= kMaxReasonableHeatsinks) ? raw_max : 0;
        needs_reload = SafeReadValue<std::uint8_t>(cfg_addr + kHeat_CfgNeedsReloadOff, 0u);
    }

    float ratio = 0.0f;
    if (std::isfinite(overheat_temp) && overheat_temp > 1.0e-4f) {
        ratio = SafeRatio01(cur_temp, overheat_temp);
    }
    if (overheated && ratio <= 0.0f) {
        ratio = 1.0f;
    }

    // 热武器真零归位规则 (Build b26568081):
    // 当配置存在且 max_sinks == 0 && !(needs_reload && start_sinks > 0)（如 LAS-99 类星体、
    // LAS-17 双刃镰等无备用散热片热武器）时，强制 heatsinks_left/spare_mags/max_mags 归真零！
    std::int32_t final_sinks     = sinks_read_valid ? sinks_left : -1;
    std::int32_t final_max_sinks = sinks_read_valid ? sinks_left : 0;
    bool         uses_replaceable_sinks = true;
    if (has_cfg) {
        uses_replaceable_sinks = (max_sinks > 0) || (needs_reload != 0u && start_sinks > 0);
        if (!uses_replaceable_sinks) {
            final_sinks     = 0;
            final_max_sinks = 0;
        } else {
            const std::int32_t sink_cap = std::max(max_sinks, start_sinks);
            final_sinks     = sinks_read_valid ? std::clamp<std::int32_t>(sinks_left, 0, sink_cap) : -1;
            final_max_sinks = sink_cap;
        }
    }

    io_wpn.is_heat_weapon = true;
    io_wpn.heat_ratio     = ratio;
    io_wpn.heatsinks_left = (final_sinks >= 0) ? final_sinks : 0;
    io_wpn.spare_mags     = (final_sinks >= 0) ? final_sinks : 0;
    io_wpn.max_mags       = final_max_sinks;
    if (out_extra != nullptr) {
        out_extra->heat_overheated = overheated;
        out_extra->heat_cfg_known  = has_cfg;
        if (sinks_read_valid || (has_cfg && !uses_replaceable_sinks)) {
            out_extra->has_valid_ammo_telemetry = true;
        }
    }
    return true;
}

// 读取标准弹匣武器 WeaponMagazineComponent (*0x02CE17F8)
// 证据[A]: 0x077969C / 0x077A370 / 0x077A82F..0x077A85E / 0x04FBAA0 (含膛内 +1 高精度分离)
[[nodiscard]] bool ReadWeaponMagazineState(
    std::uint32_t weapon_entity,
    std::uint64_t& io_type_hash,
    std::uintptr_t entity_root,
    const RuntimeSentinels& sentinels,
    WeaponSlotSnapshot& io_wpn,
    WeaponExtraTelemetry* out_extra = nullptr) noexcept {
    std::uintptr_t mag_mgr = 0u;
    if (!SafeReadGameGlobalPtr(equip_rva::kWeaponMagazineComponentPtr, mag_mgr)) {
        return false;
    }

    std::uint32_t rt_idx = 0u;
    if (!LookupEcsHashMap(mag_mgr + kMag_MapOff, weapon_entity, rt_idx)) {
        return false;
    }

    std::uintptr_t rows_ptr = 0u;
    if (!SafeReadPtr(mag_mgr + kMag_RowsPtrOff, rows_ptr)) {
        return false;
    }

    RawMagRuntimeRow12 row{};
    if (!SafeRead(rows_ptr + static_cast<std::uintptr_t>(rt_idx) * kMag_RowStride, row)) {
        return false;
    }

    if (io_type_hash == 0ULL) {
        io_type_hash = ReadTypeHashFromBackDescriptor(mag_mgr, kMag_BackDescPtrOff, rt_idx, weapon_entity);
    }

    std::int32_t mag_cap     = 0;
    std::int32_t max_mags    = 0;
    bool         can_chamber = true;

    std::uintptr_t cfg_addr = 0u;
    if (ResolveComponentConfigRecord(
            mag_mgr,
            kMag_CfgMapOff,
            kMag_CfgArrPtrOff,
            kMag_CfgStride,
            weapon_entity,
            entity_root,
            kDlBase_WeaponMagOff,
            kMag_DlBuckets,
            io_type_hash,
            cfg_addr)) {
        mag_cap = std::clamp<std::int32_t>(
            SafeReadValue<std::int32_t>(cfg_addr + kMag_CfgCapacityOff, 0), 0, 9999);
        max_mags = std::clamp<std::int32_t>(
            SafeReadValue<std::int32_t>(cfg_addr + kMag_CfgMaxMagsOff, 0), 0, 9999);
        if (max_mags == 0) {
            max_mags = std::clamp<std::int32_t>(
                SafeReadValue<std::int32_t>(cfg_addr + kMag_CfgStartMagsOff, 0), 0, 9999);
        }
        const std::uint8_t ch_a = SafeReadValue<std::uint8_t>(cfg_addr + kMag_CfgChamberedOff, 0u);
        const std::uint8_t ch_b = SafeReadValue<std::uint8_t>(cfg_addr + kMag_CfgChamberedAltOff, 0u);
        can_chamber = (ch_a != 0u) || (ch_b != 0u);
    }

    // 膛内 +1 判定（证据[A] @ 0x077A82F..0x077A85E）：
    // +0x50 行内 +0x08 为 chamber_empty (1=空膛无弹, 0=非空)；仅当允许膛弹且 chamber_empty == 0 时，
    // 检查 +0x48 膛内状态数组 (+0x08 chamb_proj 非零且非无效哨兵) 判定 +1 膛弹。
    bool has_chambered_round = false;
    bool chamber_probe_failed = false;
    if (can_chamber && row.chamber_empty == 0u) {
        std::uintptr_t chamb_arr = 0u;
        std::uint32_t  chamb_proj = 0u;
        if (SafeReadPtr(mag_mgr + kMag_ChamberArrPtrOff, chamb_arr) &&
            SafeRead(chamb_arr + static_cast<std::uintptr_t>(rt_idx) * kMag_ChamberStride + kMag_ChamberProjOff,
                     chamb_proj)) {
            if (IsValidEntityId(chamb_proj, sentinels)) {
                has_chambered_round = true;
            }
        } else {
            chamber_probe_failed = true;
        }
    }

    const bool infinite_ammo = IsProjectileWeaponInfiniteAmmo(weapon_entity, io_type_hash, entity_root);
    const std::int32_t rounds_cap = (mag_cap > 0) ? std::max(mag_cap * 2, mag_cap + 16) : 9999;
    const std::int32_t spares_cap = (max_mags > 0) ? std::max(max_mags * 2, max_mags + 8) : 999;

    const bool rounds_valid = (row.rounds_in_mag >= 0 && row.rounds_in_mag <= rounds_cap);
    const bool spares_valid = infinite_ammo || (row.spare_mags >= 0 && row.spare_mags <= spares_cap);

    const std::int32_t rounds = rounds_valid ? row.rounds_in_mag : 0;
    const std::int32_t spares = infinite_ammo ? 0 : (spares_valid ? row.spare_mags : 0);

    io_wpn.rounds_in_mag   = rounds;
    io_wpn.mag_capacity    = mag_cap;
    io_wpn.chambered_round = has_chambered_round ? 1 : 0;
    io_wpn.spare_mags      = spares;
    io_wpn.max_mags        = infinite_ammo ? 0 : ((max_mags > 0) ? std::max(max_mags, spares) : 0);
    if (out_extra != nullptr) {
        // 仅当弹量/备弹字段合法且膛内探针未因读失败丢失潜在膛弹时，才认可本次零弹药读数！
        const bool any_positive = (rounds > 0) || has_chambered_round || (spares > 0);
        if (any_positive || (rounds_valid && spares_valid && !chamber_probe_failed)) {
            out_extra->has_valid_ammo_telemetry = true;
        }
    }
    return true;
}

// 读取单发装填霰弹枪 / 筒装重武器 / 一次消耗筒 WeaponRoundsComponent (*0x02CE1EB0)
// 证据[A]: 0x07862E0 / 0x0786A10 / 0x05061E0 (支持 SG-20 Halt 双弹仓切换与膛内 +1)
[[nodiscard]] bool ReadWeaponRoundsState(
    std::uint32_t weapon_entity,
    std::uint64_t& io_type_hash,
    std::uintptr_t entity_root,
    const RuntimeSentinels& sentinels,
    WeaponSlotSnapshot& io_wpn,
    WeaponExtraTelemetry* out_extra = nullptr) noexcept {
    std::uintptr_t rds_mgr = 0u;
    if (!SafeReadGameGlobalPtr(equip_rva::kWeaponRoundsComponentPtr, rds_mgr)) {
        return false;
    }

    std::uint32_t rt_idx = 0u;
    if (!LookupEcsHashMap(rds_mgr + kRounds_MapOff, weapon_entity, rt_idx)) {
        return false;
    }

    std::uintptr_t rows_ptr = 0u;
    if (!SafeReadPtr(rds_mgr + kRounds_RowsPtrOff, rows_ptr)) {
        return false;
    }

    RawRoundsRuntimeRow20 row{};
    if (!SafeRead(rows_ptr + static_cast<std::uintptr_t>(rt_idx) * kRounds_RowStride, row)) {
        return false;
    }

    if (io_type_hash == 0ULL) {
        io_type_hash = ReadTypeHashFromBackDescriptor(rds_mgr, kRounds_BackDescPtrOff, rt_idx, weapon_entity);
    }

    const bool         selected_tube_valid   = (row.selected_tube <= 1u);
    const bool         use_tube1             = (row.selected_tube == 1u);
    const std::int32_t raw_active_tube       = use_tube1 ? row.tube1_rounds : row.tube0_rounds;
    const std::int32_t raw_other_tube        = use_tube1 ? row.tube0_rounds : row.tube1_rounds;
    const bool         active_tube_valid     = (raw_active_tube >= 0 && raw_active_tube <= 9999);
    const bool         other_tube_valid      = (raw_other_tube >= 0 && raw_other_tube <= 9999);
    const std::int32_t cur_tube_rounds       = (selected_tube_valid && active_tube_valid) ? raw_active_tube : 0;
    const bool         other_tube_has_rounds = (selected_tube_valid && other_tube_valid && raw_other_tube > 0);

    std::int32_t tube_cap    = 0;
    std::int32_t max_reserve = 0;
    bool         can_chamber = false;

    std::uintptr_t cfg_addr = 0u;
    if (ResolveComponentConfigRecord(
            rds_mgr,
            kRounds_CfgMapOff,
            kRounds_CfgArrPtrOff,
            kRounds_CfgStride,
            weapon_entity,
            entity_root,
            kDlBase_WeaponRoundsOff,
            kRounds_DlBuckets,
            io_type_hash,
            cfg_addr)) {
        const float cap0 = SafeReadValue<float>(cfg_addr + kRounds_CfgTube0CapOff, 0.0f);
        const float cap1 = SafeReadValue<float>(cfg_addr + kRounds_CfgTube1CapOff, 0.0f);
        const float chosen_cap = (use_tube1 && std::isfinite(cap1) && cap1 > 0.5f) ? cap1 : cap0;
        if (std::isfinite(chosen_cap) && chosen_cap > 0.0f && chosen_cap <= 9999.0f) {
            tube_cap = static_cast<std::int32_t>(chosen_cap + 0.5f);
        }
        max_reserve = std::clamp<std::int32_t>(
            SafeReadValue<std::int32_t>(cfg_addr + kRounds_CfgMaxReserveOff, 0), 0, 9999);
        can_chamber = (SafeReadValue<std::uint8_t>(cfg_addr + kRounds_CfgChamberedOff, 0u) != 0u);
    }

    std::int32_t chambered = 0;
    bool         chamber_probe_failed = false;
    if (can_chamber) {
        std::uintptr_t chamb_ptr = 0u;
        std::uint32_t  proj      = 0u;
        if (SafeReadPtr(rds_mgr + kRounds_ChamberPtrOff, chamb_ptr) &&
            SafeRead(chamb_ptr + static_cast<std::uintptr_t>(rt_idx) * kRounds_ChamberStride + kRounds_ChamberProjOff,
                     proj)) {
            if (IsValidEntityId(proj, sentinels)) {
                chambered = 1;
            }
        } else {
            chamber_probe_failed = true;
        }
    }

    const bool infinite_ammo = IsProjectileWeaponInfiniteAmmo(weapon_entity, io_type_hash, entity_root);
    const std::int32_t reserve_cap = (max_reserve > 0) ? std::max(max_reserve * 2, max_reserve + 16) : 9999;
    const bool reserve_valid = infinite_ammo || (row.reserve_rounds >= 0 && row.reserve_rounds <= reserve_cap);
    const std::int32_t safe_reserve = infinite_ammo ? 0 : (reserve_valid ? row.reserve_rounds : 0);

    io_wpn.rounds_in_mag   = cur_tube_rounds;
    io_wpn.mag_capacity    = tube_cap;
    io_wpn.chambered_round = chambered;
    io_wpn.spare_mags      = safe_reserve;
    io_wpn.max_mags        = infinite_ammo ? 0 : ((max_reserve > 0) ? std::max(max_reserve, safe_reserve) : 0);
    if (out_extra != nullptr) {
        out_extra->used_rounds             = true;
        out_extra->has_extra_rounds_loaded = other_tube_has_rounds;
        // 零弹认证必须同时确认弹仓选择位、主弹仓、副弹仓、备弹与膛内探针全部合法，防止副弹仓非法值落入 false 误判 Empty！
        const bool all_sources_valid =
            selected_tube_valid && active_tube_valid && other_tube_valid && reserve_valid && !chamber_probe_failed;
        out_extra->all_rounds_tubes_valid = all_sources_valid;
        const bool any_positive =
            (cur_tube_rounds > 0) || (chambered > 0) || (safe_reserve > 0) || other_tube_has_rounds;
        if (any_positive || all_sources_valid) {
            out_extra->has_valid_ammo_telemetry = true;
        }
    }
    return true;
}

// ============================================================================
// 5.5 同成员同槽位轻量保活缓存（防拾取背包/支援武器切换瞬间指针重排闪断）
// ============================================================================
constexpr std::uint64_t kSlotCacheKeepAliveMs = 400ULL;
constexpr std::size_t   kMaxCachedMemberSlots = 8u;
constexpr std::uint32_t kLocalEquipReadStride = 2u; // 本机稳态每 2 帧全读一次
constexpr std::uint32_t kTeamEquipReadStride  = 6u; // 队友稳态每 6 帧全读一次

struct CachedWeaponSlot {
    std::uint32_t      entity_id{0u};
    std::uint64_t      last_ok_ms{0ULL};
    WeaponSlotSnapshot snapshot{};
};

struct CachedBackpackSlot {
    std::uint32_t    entity_id{0u};
    std::uint64_t    last_ok_ms{0ULL};
    BackpackSnapshot snapshot{};
};

struct MemberEquipCacheEntry {
    bool               used{false};
    bool               stride_ready{false};
    bool               stride_is_local{false};
    std::uintptr_t     game_base{0u};
    std::uintptr_t     stride_world_ptr{0u};
    std::uint64_t      unit_ref{0ULL};
    std::uint32_t      avatar_entity{0u};
    std::uint32_t      stride_call_count{0u};
    std::uint64_t      last_any_ok_ms{0ULL};
    CachedWeaponSlot   primary{};
    CachedWeaponSlot   secondary{};
    CachedWeaponSlot   support{};
    CachedBackpackSlot backpack{};
};

SRWLOCK               g_equip_cache_lock = SRWLOCK_INIT;
MemberEquipCacheEntry g_member_equip_cache[kMaxCachedMemberSlots]{};
std::uint32_t         g_member_cache_cursor = 0u;

void ClearAllEquipCache() noexcept {
    ::AcquireSRWLockExclusive(&g_equip_cache_lock);
    for (auto& e : g_member_equip_cache) {
        e = MemberEquipCacheEntry{};
    }
    g_member_cache_cursor = 0u;
    ::ReleaseSRWLockExclusive(&g_equip_cache_lock);
}

[[nodiscard]] MemberEquipCacheEntry* FindCacheEntryLocked(
    std::uintptr_t game_base,
    std::uint64_t unit_ref) noexcept {
    if (unit_ref == 0ULL) {
        return nullptr;
    }
    for (auto& e : g_member_equip_cache) {
        if (e.used && e.game_base == game_base && e.unit_ref == unit_ref) {
            return &e;
        }
    }
    return nullptr;
}

[[nodiscard]] MemberEquipCacheEntry* FindOrAllocCacheEntryLocked(
    std::uintptr_t game_base,
    std::uint64_t unit_ref,
    std::uint64_t now_ms) noexcept {
    if (MemberEquipCacheEntry* existing = FindCacheEntryLocked(game_base, unit_ref)) {
        return existing;
    }
    for (auto& e : g_member_equip_cache) {
        if (!e.used) {
            e           = MemberEquipCacheEntry{};
            e.used      = true;
            e.game_base = game_base;
            e.unit_ref  = unit_ref;
            return &e;
        }
    }
    for (auto& e : g_member_equip_cache) {
        if (now_ms >= e.last_any_ok_ms && (now_ms - e.last_any_ok_ms) > kSlotCacheKeepAliveMs) {
            e           = MemberEquipCacheEntry{};
            e.used      = true;
            e.game_base = game_base;
            e.unit_ref  = unit_ref;
            return &e;
        }
    }
    MemberEquipCacheEntry& victim =
        g_member_equip_cache[g_member_cache_cursor % kMaxCachedMemberSlots];
    ++g_member_cache_cursor;
    victim           = MemberEquipCacheEntry{};
    victim.used      = true;
    victim.game_base = game_base;
    victim.unit_ref  = unit_ref;
    return &victim;
}

template <typename CachedSlotT, typename SnapshotT>
void SyncSlotWithCache(
    CachedSlotT& cached_slot,
    std::uint32_t slot_eid,
    bool read_ok,
    SnapshotT& io_snap,
    std::uint64_t now_ms) noexcept {
    if (slot_eid == 0u) {
        cached_slot = CachedSlotT{};
        io_snap     = SnapshotT{};
        return;
    }
    if (read_ok && io_snap.valid) {
        cached_slot.entity_id  = slot_eid;
        cached_slot.last_ok_ms = now_ms;
        cached_slot.snapshot   = io_snap;
        return;
    }
    if (cached_slot.entity_id == slot_eid &&
        cached_slot.snapshot.valid &&
        now_ms >= cached_slot.last_ok_ms &&
        (now_ms - cached_slot.last_ok_ms) <= kSlotCacheKeepAliveMs) {
        io_snap = cached_slot.snapshot;
        return;
    }
    cached_slot = CachedSlotT{};
    io_snap     = SnapshotT{};
}

// ============================================================================
// 5.6 实时原生 64 位 HUD 图标哈希解析（复用 native_icon_dl.hpp 惰性 AOB + 256 槽 O(1) POD 缓存）
// ============================================================================
[[nodiscard]] std::uintptr_t ResolveEffectiveEntityRootForNativeIcon(
    std::uintptr_t existing_entity_root,
    const NativeIconDlSpecs& specs) noexcept {
    if (IsCanonicalUserAddress(existing_entity_root)) {
        return existing_entity_root;
    }
    if (specs.entity_root_rva != 0u && specs.entity_root_rva <= 0xFFFFFFFFu) {
        std::uintptr_t root = 0u;
        if (SafeReadGameGlobalPtr(static_cast<std::uint32_t>(specs.entity_root_rva), root)) {
            return root;
        }
    }
    return 0u;
}

[[nodiscard]] std::uint64_t ResolveWeaponNativeIconHash(
    std::uintptr_t entity_root,
    std::uint64_t raw_type_hash) noexcept {
    if (raw_type_hash == 0ULL) {
        return 0ULL;
    }
    const NativeIconDlSpecs specs = GetOrResolveNativeIconDlSpecs(GetGameDllBase(), 0u);
    const std::uintptr_t    root  = ResolveEffectiveEntityRootForNativeIcon(entity_root, specs);
    if (root == 0u) {
        return 0ULL;
    }
    return ResolveWeaponOrThrowableNativeIcon(root, raw_type_hash, specs);
}

[[nodiscard]] std::uint64_t ResolveBackpackNativeIconHash(
    std::uintptr_t entity_root,
    std::uint64_t raw_type_hash) noexcept {
    if (raw_type_hash == 0ULL) {
        return 0ULL;
    }
    const NativeIconDlSpecs specs = GetOrResolveNativeIconDlSpecs(GetGameDllBase(), 0u);
    const std::uintptr_t    root  = ResolveEffectiveEntityRootForNativeIcon(entity_root, specs);
    if (root == 0u) {
        return 0ULL;
    }
    std::uint64_t icon_hash = ResolveBackpackNativeIcon(root, raw_type_hash, specs);
    if (icon_hash == 0ULL && IsC4BackpackHash(raw_type_hash) && raw_type_hash != kHashC4PackMain) {
        icon_hash = ResolveBackpackNativeIcon(root, kHashC4PackMain, specs);
    }
    return icon_hash;
}

} // namespace

// ============================================================================
// 6. EquipmentReader 公开接口实现
// ============================================================================

const char* EquipmentReader::LookupItemNameZh(std::uint64_t type_hash) noexcept {
    if (type_hash == 0ULL) {
        return nullptr;
    }

    if (const KnownWeaponEntry* kw = FindKnownWeapon(type_hash)) {
        return kw->name_zh;
    }
    if (const KnownBackpackEntry* kb = FindKnownBackpack(type_hash)) {
        return kb->name_zh;
    }
    if (const char* cat_zh = textures::complete_catalog::LookupCatalogNameZh(type_hash)) {
        return cat_zh;
    }

    if (const auto* ws = hd2_catalog::FindWeapon(type_hash)) {
        if (!IsRawHexPlaceholderName(ws->name_zh_hans)) {
            return ws->name_zh_hans;
        }
        if (!IsRawHexPlaceholderName(ws->name_en)) {
            return ws->name_en;
        }
    }

    if (const auto* ent = hd2_catalog::FindEntity(type_hash)) {
        if (!IsRawHexPlaceholderName(ent->name_zh_hans)) {
            return ent->name_zh_hans;
        }
        if (!IsRawHexPlaceholderName(ent->name_en)) {
            return ent->name_en;
        }
    }

    return nullptr;
}

bool EquipmentReader::ResolveInventorySlots(
    std::uint64_t unit_ref,
    InventorySlots& out_slots) noexcept {
    out_slots = InventorySlots{};
    if (unit_ref == 0ULL || !IsGameDllBuildVerified()) {
        return false;
    }

    std::uintptr_t inv_mgr = 0u;
    if (!SafeReadGameGlobalPtr(equip_rva::kInventoryComponentPtr, inv_mgr)) {
        return false;
    }

    std::uintptr_t rows_ptr = 0u;
    if (!SafeReadPtr(inv_mgr + kInv_RowsPtrOff, rows_ptr)) {
        return false;
    }

    // 合法槽位数上限检查：优先尊重 InventoryComponent 运行时容量/计数，硬上界 kMaxInventorySlots (4096)
    std::uint32_t valid_slot_limit = kMaxInventorySlots;
    const std::uint32_t raw_cap    = SafeReadValue<std::uint32_t>(inv_mgr + kInv_CapacityOff, 0u);
    const std::uint32_t raw_count  = SafeReadValue<std::uint32_t>(inv_mgr + kInv_CountOff, 0u);
    if (raw_cap > 0u && raw_cap <= kMaxInventorySlots) {
        valid_slot_limit = std::min(valid_slot_limit, raw_cap);
    }
    if (raw_count > 0u && raw_count <= kMaxInventorySlots) {
        valid_slot_limit = std::min(valid_slot_limit, raw_count);
    }

    const RuntimeSentinels sentinels = ReadRuntimeSentinels();

    std::uintptr_t entity_root = 0u;
    (void)SafeReadGameGlobalPtr(equip_rva::kEntitySystemRootPtr, entity_root);

    const auto low32  = static_cast<std::uint32_t>(unit_ref & 0xFFFFFFFFULL);
    const auto high32 = static_cast<std::uint32_t>(unit_ref >> 32u);

    // 依次尝试：(1) 低32位直接作为 avatar_entity_id；(2) 高32位 UnitRef 换算；(3) 低32位当作 UnitRef 换算
    std::uint32_t candidates[3]{};
    std::size_t   cand_count = 0u;

    if (IsValidEntityId(low32, sentinels)) {
        candidates[cand_count++] = low32;
    }
    if (high32 != 0u) {
        const std::uint32_t from_hi = ResolveUnitHandleToEntityId(entity_root, high32, sentinels);
        if (IsValidEntityId(from_hi, sentinels)) {
            candidates[cand_count++] = from_hi;
        }
    }
    if (low32 != 0u) {
        const std::uint32_t from_lo = ResolveUnitHandleToEntityId(entity_root, low32, sentinels);
        if (IsValidEntityId(from_lo, sentinels) && from_lo != low32) {
            candidates[cand_count++] = from_lo;
        }
    }

    // 逐个端到端验证候选 (哈希命中 -> 槽位越界检查 -> 反向描述符匹配 -> 计数槽可读 -> 装备行可读) 后才接受，
    // 防止无效低 32 位候选提前锁定并遮蔽真正合法的高 32 位 UnitRef 候选！
    std::uint32_t          resolved_av = 0u;
    RawInventoryEquipRow48 raw{};
    bool                   found_valid_row = false;

    std::uintptr_t back_arr = 0u;
    const bool has_back_arr = SafeReadPtr(inv_mgr + kInv_BackDescPtrOff, back_arr);
    std::uintptr_t counts_ptr = 0u;
    const bool has_counts_ptr = SafeReadPtr(inv_mgr + kInv_CountsPtrOff, counts_ptr);

    for (std::size_t i = 0u; i < cand_count; ++i) {
        const std::uint32_t cand_eid = candidates[i];
        bool dup_cand = false;
        for (std::size_t p = 0u; p < i; ++p) {
            if (candidates[p] == cand_eid) {
                dup_cand = true;
                break;
            }
        }
        if (dup_cand) {
            continue;
        }

        std::uint32_t inv_idx = 0u;
        if (!LookupEcsHashMap(inv_mgr + kInv_MapOff, cand_eid, inv_idx) || inv_idx >= valid_slot_limit) {
            continue;
        }

        if (has_back_arr) {
            std::uintptr_t desc_ptr = 0u;
            if (SafeReadPtr(back_arr + static_cast<std::uintptr_t>(inv_idx) * sizeof(std::uintptr_t), desc_ptr)) {
                RawEntityDescriptor24 back_desc{};
                if (!SafeRead(desc_ptr, back_desc) || back_desc.entity_id != cand_eid) {
                    continue;
                }
            }
        }

        if (has_counts_ptr) {
            std::uint64_t counts_probe = 0ULL;
            if (!SafeRead(counts_ptr + static_cast<std::uintptr_t>(inv_idx) * kInv_CountsStride, counts_probe)) {
                continue;
            }
        }

        RawInventoryEquipRow48 cand_raw{};
        if (!SafeRead(rows_ptr + static_cast<std::uintptr_t>(inv_idx) * kInv_RowStride, cand_raw)) {
            continue;
        }

        resolved_av     = cand_eid;
        raw             = cand_raw;
        found_valid_row = true;
        break;
    }

    if (!found_valid_row) {
        return false;
    }

    auto sanitize = [&](std::uint32_t id) noexcept -> std::uint32_t {
        return IsValidEntityId(id, sentinels) ? id : 0u;
    };

    out_slots.avatar_entity   = resolved_av;
    out_slots.primary         = sanitize(raw.primary);
    out_slots.secondary       = sanitize(raw.secondary);
    out_slots.support         = sanitize(raw.support);
    out_slots.backpack        = sanitize(raw.backpack);
    out_slots.grenade         = sanitize(raw.grenade);
    out_slots.paired_backpack = sanitize(raw.paired_backpack);
    out_slots.active_slot     = (raw.active_slot <= 8u) ? raw.active_slot : 0u;
    return true;
}

static bool ReadWeaponEntityInternal(
    std::uint32_t weapon_entity,
    std::uint32_t backpack_entity,
    std::uint32_t slot_index_1based,
    WeaponSlotSnapshot& out_weapon,
    bool& out_allow_panel_reserve_fallback,
    WeaponExtraTelemetry* out_extra = nullptr) noexcept {
    out_weapon                       = WeaponSlotSnapshot{};
    out_allow_panel_reserve_fallback = false;
    if (out_extra != nullptr) {
        *out_extra = WeaponExtraTelemetry{};
    }
    if (!IsGameDllBuildVerified()) {
        return false;
    }

    const RuntimeSentinels sentinels = ReadRuntimeSentinels();
    if (!IsValidEntityId(weapon_entity, sentinels)) {
        return false;
    }

    std::uintptr_t entity_root = 0u;
    (void)SafeReadGameGlobalPtr(equip_rva::kEntitySystemRootPtr, entity_root);

    std::uint64_t type_hash = 0ULL;
    RawEntityDescriptor24 desc{};
    if (ResolveEntityDescriptor(entity_root, weapon_entity, desc)) {
        type_hash = desc.type_hash;
    }

    // 分支 1: R24 招牌 C4 无线引爆器 — 本身无弹匣，仅在确认背负 C4 炸药包全系变体时读取 Deposit 余量
    if (type_hash == kHashC4Detonator) {
        out_weapon.valid     = true;
        out_weapon.item_hash = type_hash;
        out_weapon.icon_hash = ResolveWeaponNativeIconHash(entity_root, type_hash);
        out_weapon.icon_kind = WeaponIcon_Explosive;
        CopyUtf8Truncated(out_weapon.name_zh, "C4 无线引爆器");

        if (IsValidEntityId(backpack_entity, sentinels)) {
            std::uint64_t bp_hash = 0ULL;
            RawEntityDescriptor24 bp_desc{};
            if (ResolveEntityDescriptor(entity_root, backpack_entity, bp_desc)) {
                bp_hash = bp_desc.type_hash;
            }
            if (IsC4BackpackHash(bp_hash)) {
                const DepositReadout dep = ReadDepositState(backpack_entity, bp_hash, entity_root);
                if (dep.found) {
                    const std::int32_t max_c4 = (dep.capacity > 0) ? dep.capacity : std::max<std::int32_t>(6, dep.current);
                    out_weapon.rounds_in_mag = dep.current;
                    out_weapon.mag_capacity  = max_c4;
                    out_weapon.spare_mags    = dep.current;
                    out_weapon.max_mags      = max_c4;
                    if (out_extra != nullptr) {
                        out_extra->has_valid_ammo_telemetry = true;
                    }
                }
            }
        }
        return true;
    }

    // 分支 2: 依次读取弹匣组件、单发弹仓组件与激光热量组件（双组件武器如激光大炮同时具备热量与备用冰盒）
    WeaponExtraTelemetry local_extra{};
    const bool has_mag    = ReadWeaponMagazineState(weapon_entity, type_hash, entity_root, sentinels, out_weapon, &local_extra);
    const bool has_rounds = !has_mag && ReadWeaponRoundsState(weapon_entity, type_hash, entity_root, sentinels, out_weapon, &local_extra);
    const bool has_heat   = ReadWeaponHeatState(weapon_entity, type_hash, entity_root, out_weapon, &local_extra);

    // 分支 3: 4 层联动弹药解析（第 1~3 层：WeaponLinkedAmmoComponent 动态关联优先 / 精确配对哈希表 / Deposit+0x88 assisted_reload）
    //   - 外部弹链直供武器 (M-1000 / B/FLAM-80 / GL-28 / 继任者): 优先检查动态关联实例 (0x02CE1C60)，防止历史配对残留覆盖真实现场链接；
    //   - 有弹匣/单发筒的背包供弹重武器 (GR-8 / FAF-14 / RL-77 / AC-8 / StA-X3 / AMW-20 等): 补齐 spare_mags/max_mags
    bool has_linked_pack_ammo = false;
    const KnownWeaponEntry* kw = FindKnownWeapon(type_hash);
    const bool is_direct_belt = (kw != nullptr && kw->direct_belt_feed);
    const bool is_backpack_reload_only =
        (kw != nullptr && !kw->direct_belt_feed && kw->backpack_reload);
    const bool is_expendable_launcher =
        (kw != nullptr && kw->icon == WeaponIcon_ExpendableLauncher);
    const bool need_belt_feed  = (!has_mag && !has_rounds && !has_heat && !is_backpack_reload_only);
    const bool need_pack_spare = !has_heat && out_weapon.spare_mags == 0 &&
                                 (has_mag || has_rounds || is_backpack_reload_only);

    if (need_belt_feed || need_pack_spare) {
        DepositReadout linked_dep{};
        std::uint64_t  linked_bp_hash = 0ULL;
        bool           link_matched   = false;

        auto try_dynamic_linked_ammo = [&]() noexcept {
            std::uint32_t linked_eid = 0u;
            if (ReadLinkedAmmoEntity(weapon_entity, sentinels, linked_eid)) {
                std::uint64_t la_hash = 0ULL;
                RawEntityDescriptor24 la_desc{};
                if (ResolveEntityDescriptor(entity_root, linked_eid, la_desc)) {
                    la_hash = la_desc.type_hash;
                }
                const DepositReadout dep = ReadDepositState(linked_eid, la_hash, entity_root);
                if (dep.found) {
                    linked_dep     = dep;
                    linked_bp_hash = la_hash;
                    link_matched   = true;
                }
            }
        };

        auto try_backpack_paired_ammo = [&]() noexcept {
            if (!IsValidEntityId(backpack_entity, sentinels)) {
                return;
            }
            RawEntityDescriptor24 bp_desc{};
            if (ResolveEntityDescriptor(entity_root, backpack_entity, bp_desc)) {
                linked_bp_hash = bp_desc.type_hash;
            }
            const DepositReadout dep = ReadDepositState(backpack_entity, linked_bp_hash, entity_root);
            if (dep.found) {
                const std::uint64_t expected_pack_hash = FindPairedAmmoHash(type_hash);
                const bool tier1_match =
                    (expected_pack_hash != 0ULL) && (linked_bp_hash == expected_pack_hash);
                const bool tier2_match =
                    (type_hash != 0ULL && dep.assisted_reload_weapon_hash == type_hash);
                if (tier1_match || tier2_match) {
                    linked_dep   = dep;
                    link_matched = true;
                }
            }
        };

        // 外部弹链直供武器优先核验动态关联组件 (0x02CE1C60)，其次再看传入背包实体；
        // 经典背包供弹武器按 Tier1/2 背包实体 -> Tier3 动态关联。
        if (is_direct_belt) {
            try_dynamic_linked_ammo();
            if (!link_matched) {
                try_backpack_paired_ammo();
            }
        } else {
            try_backpack_paired_ammo();
            if (!link_matched) {
                try_dynamic_linked_ammo();
            }
        }

        if (link_matched && linked_dep.found) {
            std::int32_t cap = linked_dep.capacity;
            if (cap <= 0) {
                if (const KnownBackpackEntry* kb = FindKnownBackpack(linked_bp_hash)) {
                    cap = kb->default_max_charges;
                }
            }
            if (need_belt_feed) {
                out_weapon.rounds_in_mag = linked_dep.current;
                out_weapon.mag_capacity  = std::max(cap, linked_dep.current);
                has_linked_pack_ammo     = true;
                local_extra.has_valid_ammo_telemetry = true;
            } else if (need_pack_spare) {
                out_weapon.spare_mags = linked_dep.current;
                out_weapon.max_mags   = std::max(cap, linked_dep.current);
                has_linked_pack_ammo  = true;
                if (linked_dep.current > 0 || !has_rounds || local_extra.all_rounds_tubes_valid) {
                    local_extra.has_valid_ammo_telemetry = true;
                }
            }
        }
    }

    // 若既无实体描述符 type_hash 又未命中任何武器组件，则视为无效实体
    if (type_hash == 0ULL && !has_mag && !has_rounds && !has_heat && !has_linked_pack_ammo) {
        out_weapon = WeaponSlotSnapshot{};
        if (out_extra != nullptr) {
            *out_extra = WeaponExtraTelemetry{};
        }
        return false;
    }

    // 分支 4: ARC-3 电弧发射器或 ProjectileWeapon::infinite_ammo 无限充能武器（避免无弹匣武器误闪红色 0 发警告）
    const bool is_infinite_charge =
        (!has_mag && !has_rounds && !has_heat && !has_linked_pack_ammo) &&
        (type_hash == kHashArcThrowerArc3 || IsProjectileWeaponInfiniteAmmo(weapon_entity, type_hash, entity_root));
    if (is_infinite_charge) {
        out_weapon.rounds_in_mag = 1;
        out_weapon.mag_capacity  = 1;
        out_weapon.spare_mags    = 0;
        out_weapon.max_mags      = 0;
        local_extra.has_valid_ammo_telemetry = true;
    }

    if (out_extra != nullptr) {
        *out_extra = local_extra;
    }

    // 仅当武器未走无限充能/一次性筒子/仅配对背包供弹规则，且 ECS 未能给出备弹配置时，才允许第 4 层 SelfPanel 备弹兜底
    out_allow_panel_reserve_fallback =
        !has_heat && !is_infinite_charge && !is_backpack_reload_only && !is_expendable_launcher &&
        !has_linked_pack_ammo && !(has_mag && out_weapon.max_mags > 0) && !(has_rounds && out_weapon.max_mags > 0) &&
        !(has_mag || has_rounds);

    out_weapon.valid     = true;
    out_weapon.item_hash = type_hash;
    out_weapon.icon_hash = ResolveWeaponNativeIconHash(entity_root, type_hash);

    const char* name_en = nullptr;
    if (const auto* ws = hd2_catalog::FindWeapon(type_hash)) {
        name_en = ws->name_en;
    } else if (const auto* ent = hd2_catalog::FindEntity(type_hash)) {
        name_en = ent->name_en;
    }

    out_weapon.icon_kind = static_cast<std::uint32_t>(
        InferWeaponIconKind(type_hash, slot_index_1based, out_weapon.is_heat_weapon, name_en));

    if (const char* zh = EquipmentReader::LookupItemNameZh(type_hash)) {
        CopyUtf8Truncated(out_weapon.name_zh, zh);
    } else {
        out_weapon.name_zh[0] = '\0';
    }

    return true;
}

bool EquipmentReader::ReadWeaponEntity(
    std::uint32_t weapon_entity,
    std::uint32_t backpack_entity,
    std::uint32_t slot_index_1based,
    WeaponSlotSnapshot& out_weapon) noexcept {
    bool allow_panel_fallback = false;
    return ReadWeaponEntityInternal(
        weapon_entity, backpack_entity, slot_index_1based, out_weapon, allow_panel_fallback);
}

// 读取守卫犬无人机 (Guard Dog) 机载武器三态弹药与续航比例
// 证据[A]: 0x169EB86..0x169ED9A (child_net_id -> network_map -> WeaponWielder *0x02CE1FD0 -> wielded_weapon)
// 严格三态：读取失败或容量未知且无正弹量返回 Unknown，绝不把未知容量误合成 ratio=1 报有弹，也不把读失败合并为 Empty！
static bool ReadGuardDogDroneState(
    std::uint32_t drone_net_id,
    std::uintptr_t entity_root,
    const RuntimeSentinels& sentinels,
    float& out_ratio,
    EquipmentReader::DroneAmmoState& out_state) noexcept {
    out_ratio = 0.0f;
    out_state = EquipmentReader::DroneAmmoState::Unknown;

    RawEntityDescriptor24 drone_desc{};
    if (!ResolveNetworkDescriptor(entity_root, drone_net_id, sentinels, drone_desc)) {
        return false;
    }

    std::uintptr_t wielder_mgr = 0u;
    if (!SafeReadGameGlobalPtr(equip_rva::kWeaponWielderComponentPtr, wielder_mgr)) {
        return false;
    }

    std::uint32_t w_idx = 0u;
    if (!LookupEcsHashMap(wielder_mgr + kWielder_MapOff, drone_desc.entity_id, w_idx)) {
        return false;
    }

    std::uintptr_t w_rows = 0u;
    if (!SafeReadPtr(wielder_mgr + kWielder_RowsPtrOff, w_rows)) {
        return false;
    }

    const std::uint32_t drone_wpn_entity = SafeReadValue<std::uint32_t>(
        w_rows + static_cast<std::uintptr_t>(w_idx) * kWielder_RowStride, 0u);
    if (!IsValidEntityId(drone_wpn_entity, sentinels)) {
        return false;
    }

    WeaponSlotSnapshot   drone_wpn{};
    bool                 dummy_fb = false;
    WeaponExtraTelemetry drone_extra{};
    if (!ReadWeaponEntityInternal(drone_wpn_entity, 0u, 1u, drone_wpn, dummy_fb, &drone_extra) ||
        !drone_wpn.valid) {
        return false;
    }

    if (drone_wpn.is_heat_weapon) {
        // 官方 HUD 0x169ED45..0x169ED4E: (overheat - cur_temp) / overheat = 1.0f - heat_ratio
        out_ratio = Clamp01(1.0f - drone_wpn.heat_ratio);
        const bool confirmed_unlimited = drone_extra.heat_cfg_known && (drone_wpn.max_mags <= 0);
        if (confirmed_unlimited || drone_wpn.heatsinks_left > 0 || drone_wpn.spare_mags > 0 ||
            !drone_extra.heat_overheated) {
            out_state = EquipmentReader::DroneAmmoState::HasAmmo;
            return true;
        }
        if (drone_extra.has_valid_ammo_telemetry && drone_wpn.max_mags > 0 && drone_extra.heat_overheated) {
            out_state = EquipmentReader::DroneAmmoState::Empty;
            out_ratio = 0.0f;
            return true;
        }
        out_state = EquipmentReader::DroneAmmoState::Unknown;
        return false;
    }

    const std::int32_t total_cur =
        std::max<std::int32_t>(0, drone_wpn.rounds_in_mag) +
        std::max<std::int32_t>(0, drone_wpn.chambered_round);
    const std::int32_t total_spare = std::max<std::int32_t>(0, drone_wpn.spare_mags);
    const bool has_positive =
        (total_cur > 0) || (total_spare > 0) || drone_extra.has_extra_rounds_loaded;

    if (has_positive) {
        out_state = EquipmentReader::DroneAmmoState::HasAmmo;
        out_ratio = (drone_wpn.mag_capacity > 0)
            ? SafeRatio01(static_cast<float>(total_cur), static_cast<float>(drone_wpn.mag_capacity))
            : 1.0f;
        return true;
    }

    const bool rounds_ok = !drone_extra.used_rounds || drone_extra.all_rounds_tubes_valid;
    if (drone_wpn.mag_capacity > 0 && drone_extra.has_valid_ammo_telemetry && rounds_ok) {
        out_state = EquipmentReader::DroneAmmoState::Empty;
        out_ratio = 0.0f;
        return true;
    }

    out_state = EquipmentReader::DroneAmmoState::Unknown;
    out_ratio = 0.0f;
    return false;
}

static bool ReadBackpackEntityInternal(
    std::uint32_t backpack_entity,
    BackpackSnapshot& out_pack,
    const DepositReadout* pre_read_dep = nullptr,
    EquipmentReader::DroneAmmoState* out_drone_state = nullptr) noexcept {
    out_pack = BackpackSnapshot{};
    if (out_drone_state != nullptr) {
        *out_drone_state = EquipmentReader::DroneAmmoState::Unknown;
    }
    if (!IsGameDllBuildVerified()) {
        return false;
    }

    const RuntimeSentinels sentinels = ReadRuntimeSentinels();
    if (!IsValidEntityId(backpack_entity, sentinels)) {
        return false;
    }

    std::uintptr_t entity_root = 0u;
    (void)SafeReadGameGlobalPtr(equip_rva::kEntitySystemRootPtr, entity_root);

    std::uint64_t type_hash = 0ULL;
    RawEntityDescriptor24 desc{};
    if (ResolveEntityDescriptor(entity_root, backpack_entity, desc)) {
        type_hash = desc.type_hash;
    }

    // 预取 Deposit 状态（支持外部单次读取复用，防止同一候选二次读取产生跨帧撕裂）
    const DepositReadout dep =
        (pre_read_dep != nullptr) ? *pre_read_dep : ReadDepositState(backpack_entity, type_hash, entity_root);

    const KnownBackpackEntry* known_bp = FindKnownBackpack(type_hash);
    BackpackKind kind = (known_bp != nullptr) ? known_bp->kind : BackpackKind::None;
    const std::int32_t fallback_max = (known_bp != nullptr) ? known_bp->default_max_charges : 0;

    // 预检护盾组件（支持双组件背包如 Heir Apparent 同时拥有 DepositComponent 与 ShieldComponent，不被 Deposit 屏蔽！）
    float probed_sh_ratio = 0.0f;
    bool  probed_sh_act   = false;
    bool  probed_sh_done  = false;
    bool  probed_sh_found = false;
    auto probe_shield = [&]() noexcept -> bool {
        if (!probed_sh_done) {
            probed_sh_done  = true;
            probed_sh_found = ReadShieldPackState(
                backpack_entity, entity_root, sentinels, probed_sh_ratio, probed_sh_act);
        }
        return probed_sh_found;
    };

    // 若哈希未在静态目录命中，按挂载的运行时组件自动识别背包种类
    if (kind == BackpackKind::None) {
        if (probe_shield()) {
            kind = BackpackKind::ShieldPack;
        } else if (dep.row_present) {
            if (IsValidNetworkId(dep.child_net_id, sentinels)) {
                kind = BackpackKind::GuardDog;
            } else {
                std::uint32_t eq_type = 0u;
                const bool has_eq_type = TryReadEquipmentType(backpack_entity, type_hash, entity_root, eq_type);
                if ((has_eq_type && (eq_type == 17u || eq_type == 18u)) || dep.capacity > 0 ||
                    (dep.found && dep.current > 0)) {
                    kind = BackpackKind::AmmoPack_AC_RR_Spear_Airburst;
                } else {
                    kind = BackpackKind::Other;
                }
            }
        } else {
            float chg_r = 0.0f;
            float cd_r  = 0.0f;
            if (ReadRechargeState(backpack_entity, type_hash, entity_root, chg_r, cd_r)) {
                out_pack.kind           = BackpackKind::JumpPack;
                out_pack.valid          = true;
                out_pack.is_active      = (cd_r <= 0.001f);
                out_pack.deposit_valid  = dep.found;
                out_pack.ratio          = chg_r;
                out_pack.cooldown_ratio = cd_r;
                out_pack.entity_id      = backpack_entity;
                out_pack.item_hash      = type_hash;
                out_pack.icon_hash      = ResolveBackpackNativeIconHash(entity_root, type_hash);
                if (const char* zh = EquipmentReader::LookupItemNameZh(type_hash)) {
                    CopyUtf8Truncated(out_pack.name_zh, zh);
                }
                return true;
            }

            if (type_hash == 0ULL) {
                return false;
            }
            // 排除槽位 6 (+0x14) 手提任务搬运物（SSSD 硬盘 / SEAF 炮弹 / 幼虫罐，equipment_type == 0x19）：
            // 若该实体既无护盾/储量/充能，又无传送热量与独立耐久组件，则绝不误报为有效背负背包
            std::uint32_t eq_type = 0u;
            if (TryReadEquipmentType(backpack_entity, type_hash, entity_root, eq_type) &&
                eq_type == kEquipType_Carryable) {
                float dummy_margin = 1.0f;
                float dummy_hp     = 1.0f;
                if (!ReadDisplacementSafeMargin(backpack_entity, dummy_margin) &&
                    !ReadEntityHealthRatio(backpack_entity, dummy_hp)) {
                    return false;
                }
            }
            kind = BackpackKind::Other;
        }
    }

    out_pack.kind          = kind;
    out_pack.valid         = true;
    out_pack.deposit_valid = dep.found;
    out_pack.entity_id     = backpack_entity;
    out_pack.item_hash     = type_hash;
    out_pack.icon_hash     = ResolveBackpackNativeIconHash(entity_root, type_hash);
    if (const char* zh = EquipmentReader::LookupItemNameZh(type_hash)) {
        CopyUtf8Truncated(out_pack.name_zh, zh);
    }

    switch (kind) {
        case BackpackKind::SupplyPack:
        case BackpackKind::C4Pack:
        case BackpackKind::AmmoPack_AC_RR_Spear_Airburst: {
            if (dep.found) {
                const std::int32_t cur = dep.current;
                std::int32_t       cap = (dep.capacity > 0) ? dep.capacity : fallback_max;
                if (cap > 0 && cur > cap) {
                    cap = cur;
                }
                out_pack.charges_current = cur;
                out_pack.charges_max     = cap;
                out_pack.is_active       = (cur > 0);
                out_pack.ratio           = (cap > 0) ? SafeRatio01(static_cast<float>(cur), static_cast<float>(cap))
                                                     : ((cur > 0) ? 1.0f : 0.0f);
            } else {
                // Deposit 读取失败或出现负值脏内存时保持未知状态 (-1, deposit_valid=false)，绝不填 0 造成 04/06 假空包
                out_pack.charges_current = -1;
                out_pack.charges_max     = 0;
                out_pack.is_active       = false;
                out_pack.ratio           = 0.0f;
            }
            break;
        }

        case BackpackKind::ShieldPack: {
            // 双组件护盾包 (SH-32 / SH-51 / Heir Apparent):
            // 同时解析 ShieldController->Shield 能量比、Recharge 冷却进度与可选 Deposit 弹量
            const bool sh_ok = probe_shield();
            if (sh_ok) {
                out_pack.ratio     = probed_sh_ratio;
                out_pack.is_active = probed_sh_act;
            } else {
                out_pack.ratio     = 1.0f;
                out_pack.is_active = true;
            }

            float chg_r = 1.0f;
            float cd_r  = 0.0f;
            if (ReadRechargeState(backpack_entity, type_hash, entity_root, chg_r, cd_r)) {
                out_pack.cooldown_ratio = cd_r;
                if (cd_r > 0.001f && (!sh_ok || !out_pack.is_active)) {
                    out_pack.is_active = false;
                    out_pack.ratio     = 0.0f;
                }
            }

            if (dep.found) {
                const std::int32_t cur = dep.current;
                std::int32_t       cap = (dep.capacity > 0) ? dep.capacity : fallback_max;
                if (cap > 0 && cur > cap) {
                    cap = cur;
                }
                out_pack.charges_current = cur;
                out_pack.charges_max     = cap;
            } else if (fallback_max > 0) {
                out_pack.charges_current = -1;
                out_pack.charges_max     = 0;
            }
            break;
        }

        case BackpackKind::JumpPack:
        case BackpackKind::HoverPack: {
            float chg_r = 1.0f;
            float cd_r  = 0.0f;
            if (ReadRechargeState(backpack_entity, type_hash, entity_root, chg_r, cd_r)) {
                out_pack.ratio          = chg_r;
                out_pack.cooldown_ratio = cd_r;
                out_pack.is_active      = (cd_r <= 0.001f);
            } else {
                out_pack.ratio     = 1.0f;
                out_pack.is_active = true;
            }
            break;
        }

        case BackpackKind::GuardDog: {
            if (dep.found) {
                const std::int32_t cur = dep.current;
                const std::int32_t cap = (dep.capacity > 0) ? std::max(dep.capacity, cur)
                                                            : ((fallback_max > 0) ? std::max(fallback_max, cur) : 0);
                out_pack.charges_current = cur;
                out_pack.charges_max     = cap;
            } else if (fallback_max > 0) {
                // 需要 Deposit 计次的护卫犬备匣（实弹/毒气/烈焰）在 Deposit 读取失败时标为未知 (-1)
                out_pack.charges_current = -1;
                out_pack.charges_max     = 0;
            }

            float drone_ratio = 0.0f;
            EquipmentReader::DroneAmmoState drone_state = EquipmentReader::DroneAmmoState::Unknown;
            if (dep.row_present &&
                ReadGuardDogDroneState(dep.child_net_id, entity_root, sentinels, drone_ratio, drone_state)) {
                out_pack.is_active = (drone_state == EquipmentReader::DroneAmmoState::HasAmmo) ||
                                     (dep.found && out_pack.charges_current > 0);
                out_pack.ratio     = drone_ratio;
            } else if (dep.found && out_pack.charges_max > 0) {
                out_pack.is_active = (out_pack.charges_current > 0);
                out_pack.ratio     = SafeRatio01(
                    static_cast<float>(out_pack.charges_current),
                    static_cast<float>(out_pack.charges_max));
            } else {
                // 激光/电弧护卫犬或 Deposit 未知但未明确耗尽的护卫犬，视作就绪而非空包
                out_pack.is_active = true;
                out_pack.ratio     = 1.0f;
            }
            if (out_drone_state != nullptr) {
                *out_drone_state = drone_state;
            }
            break;
        }

        case BackpackKind::PortableHellbomb: {
            float chg_r = 1.0f;
            float cd_r  = 0.0f;
            if (ReadRechargeState(backpack_entity, type_hash, entity_root, chg_r, cd_r) && cd_r > 0.001f) {
                // 激活倒计时进行中
                out_pack.is_active      = true;
                out_pack.cooldown_ratio = cd_r;
                out_pack.ratio          = Clamp01(1.0f - cd_r);
            } else {
                out_pack.is_active       = false;
                out_pack.charges_current = dep.found ? std::max<std::int32_t>(0, dep.current) : 1;
                out_pack.charges_max     = 1;
                out_pack.ratio           = 1.0f;
            }
            break;
        }

        case BackpackKind::Other:
        default: {
            float margin_r = 1.0f;
            float hp_r     = 1.0f;
            const bool has_disp = ReadDisplacementSafeMargin(backpack_entity, margin_r);
            if (type_hash == kHashWarpPackLift182 || has_disp) {
                if (has_disp) {
                    out_pack.ratio          = margin_r;
                    out_pack.cooldown_ratio = Clamp01(1.0f - margin_r);
                    out_pack.is_active      = (margin_r > 0.01f);
                } else {
                    out_pack.ratio          = 1.0f;
                    out_pack.cooldown_ratio = 0.0f;
                    out_pack.is_active      = true;
                }
            } else if (ReadEntityHealthRatio(backpack_entity, hp_r)) {
                out_pack.ratio     = hp_r;
                out_pack.is_active = (hp_r > 0.005f);
            } else if (dep.found) {
                out_pack.charges_current = dep.current;
                out_pack.charges_max     = std::max(dep.capacity, dep.current);
                out_pack.ratio           = (out_pack.charges_max > 0)
                                               ? SafeRatio01(static_cast<float>(dep.current),
                                                             static_cast<float>(out_pack.charges_max))
                                               : 1.0f;
                out_pack.is_active       = (dep.current > 0);
            } else {
                out_pack.ratio     = 1.0f;
                out_pack.is_active = true;
            }
            break;
        }
    }

    return true;
}

bool EquipmentReader::ReadBackpackEntity(
    std::uint32_t backpack_entity,
    BackpackSnapshot& out_pack) noexcept {
    return ReadBackpackEntityInternal(backpack_entity, out_pack, nullptr, nullptr);
}

bool EquipmentReader::ReadMemberEquipment(SquadMemberSnapshot& member) noexcept {
    return ReadMemberEquipment(member, 0u, /*enable_stride=*/false, /*force_refresh=*/true);
}

bool EquipmentReader::ReadMemberEquipment(
    SquadMemberSnapshot& member,
    std::uintptr_t world_ptr,
    bool enable_stride,
    bool force_refresh) noexcept {
    if (!member.valid || member.unit_ref == 0ULL || !IsGameDllBuildVerified()) {
        member.primary   = WeaponSlotSnapshot{};
        member.secondary = WeaponSlotSnapshot{};
        member.support   = WeaponSlotSnapshot{};
        member.backpack  = BackpackSnapshot{};
        return false;
    }

    const std::uint64_t  expected_unit_ref = member.unit_ref;
    const std::uintptr_t game_base         = GetGameDllBase();
    const std::uint64_t  now_ms            = ::GetTickCount64();

    // 稳态分频快路径：首次 (cnt==0)、unit_ref/world 变化、强刷或缓存过期时立即全读；
    // 稳态本机每 2 帧、队友每 6 帧全读一次，跳过帧复用该成员最近有效武器/背包快照。
    if (enable_stride && !force_refresh) {
        const std::uint32_t stride = member.is_local ? kLocalEquipReadStride : kTeamEquipReadStride;
        ::AcquireSRWLockExclusive(&g_equip_cache_lock);
        if (MemberEquipCacheEntry* ce = FindCacheEntryLocked(game_base, expected_unit_ref)) {
            const bool world_match = (ce->stride_world_ptr == world_ptr);
            const bool role_match  = (ce->stride_is_local == member.is_local);
            const bool fresh_time  = (ce->last_any_ok_ms != 0ULL) &&
                                     (now_ms >= ce->last_any_ok_ms) &&
                                     ((now_ms - ce->last_any_ok_ms) <= kSlotCacheKeepAliveMs);
            const bool has_valid_snap =
                ce->primary.snapshot.valid || ce->secondary.snapshot.valid ||
                ce->support.snapshot.valid || ce->backpack.snapshot.valid;
            if (ce->stride_ready && world_match && role_match && fresh_time && has_valid_snap) {
                const bool should_skip =
                    (ce->stride_call_count != 0u) && ((ce->stride_call_count % stride) != 0u);
                if (should_skip) {
                    ++ce->stride_call_count;
                    member.primary   = ce->primary.snapshot;
                    member.secondary = ce->secondary.snapshot;
                    member.support   = ce->support.snapshot;
                    member.backpack  = ce->backpack.snapshot;
                    ::ReleaseSRWLockExclusive(&g_equip_cache_lock);
                    return true;
                }
            }
        }
        ::ReleaseSRWLockExclusive(&g_equip_cache_lock);
    }

    // 当读取前后校验失败或 InventorySlots 瞬态不可读时：
    // 严格核对 (game_base, expected_unit_ref) 专属 400ms 保活缓存：
    //   - 若复用的 member 残留旧阵亡 avatar 脏字段（expected_unit_ref 无新鲜缓存），先清零防止跨复活串号；
    //   - 若 expected_unit_ref 自身缓存处于 <= 400ms 新鲜窗内，则平滑保活恢复
    auto try_restore_fresh_cache_on_abort = [&]() noexcept {
        const bool had_preexisting =
            member.primary.valid || member.secondary.valid ||
            member.support.valid || member.backpack.valid;
        ::AcquireSRWLockExclusive(&g_equip_cache_lock);
        const MemberEquipCacheEntry* ce = FindCacheEntryLocked(game_base, expected_unit_ref);
        const bool has_fresh_owner_cache =
            (ce != nullptr) && (ce->last_any_ok_ms != 0u) &&
            (now_ms >= ce->last_any_ok_ms) && ((now_ms - ce->last_any_ok_ms) <= kSlotCacheKeepAliveMs);
        if (had_preexisting) {
            if (!has_fresh_owner_cache) {
                member.primary   = WeaponSlotSnapshot{};
                member.secondary = WeaponSlotSnapshot{};
                member.support   = WeaponSlotSnapshot{};
                member.backpack  = BackpackSnapshot{};
            }
            ::ReleaseSRWLockExclusive(&g_equip_cache_lock);
            return;
        }
        if (ce != nullptr) {
            auto restore_wpn = [&](const CachedWeaponSlot& cs, WeaponSlotSnapshot& dst) noexcept {
                if (cs.entity_id != 0u && cs.snapshot.valid &&
                    now_ms >= cs.last_ok_ms && (now_ms - cs.last_ok_ms) <= kSlotCacheKeepAliveMs) {
                    dst = cs.snapshot;
                }
            };
            restore_wpn(ce->primary, member.primary);
            restore_wpn(ce->secondary, member.secondary);
            restore_wpn(ce->support, member.support);
            if (ce->backpack.entity_id != 0u && ce->backpack.snapshot.valid &&
                now_ms >= ce->backpack.last_ok_ms &&
                (now_ms - ce->backpack.last_ok_ms) <= kSlotCacheKeepAliveMs) {
                member.backpack = ce->backpack.snapshot;
            }
        }
        ::ReleaseSRWLockExclusive(&g_equip_cache_lock);
    };

    InventorySlots slots_before{};
    if (!ResolveInventorySlots(expected_unit_ref, slots_before) || slots_before.avatar_entity == 0u) {
        try_restore_fresh_cache_on_abort();
        return false;
    }

    // 证据[A] @ 0x09BD922..0x09BD959 & 0x09BFD7C..0x09BFDB4：
    //   +0x0C (backpack) 为真实背负背包槽（含补给/护盾/喷气/守卫犬/C4炸药包/无后坐力及机炮弹药包）；
    //   +0x14 (paired_backpack) 为槽位 6 手提搬运物（SSSD 硬盘/炮弹 equip_type==0x19）或极端兜底槽。
    // 必须两者均优先取 +0x0C，避免单手提 SSSD 时覆盖背上的 C4 炸药包或配对弹药包！
    const std::uint32_t active_pack_ent =
        (slots_before.backpack != 0u) ? slots_before.backpack : slots_before.paired_backpack;
    const std::uint32_t support_linked_pack =
        (slots_before.backpack != 0u) ? slots_before.backpack : slots_before.paired_backpack;

    std::uintptr_t entity_root_before = 0u;
    (void)SafeReadGameGlobalPtr(equip_rva::kEntitySystemRootPtr, entity_root_before);

    RawEntityDescriptor24 av_desc_before{};
    RawEntityDescriptor24 pri_desc_before{};
    RawEntityDescriptor24 sec_desc_before{};
    RawEntityDescriptor24 sup_desc_before{};
    RawEntityDescriptor24 pack_desc_before{};
    RawEntityDescriptor24 linked_desc_before{};

    const bool has_av_desc = ResolveEntityDescriptor(entity_root_before, slots_before.avatar_entity, av_desc_before);
    const bool has_pri_desc =
        (slots_before.primary != 0u) && ResolveEntityDescriptor(entity_root_before, slots_before.primary, pri_desc_before);
    const bool has_sec_desc =
        (slots_before.secondary != 0u) && ResolveEntityDescriptor(entity_root_before, slots_before.secondary, sec_desc_before);
    const bool has_sup_desc =
        (slots_before.support != 0u) && ResolveEntityDescriptor(entity_root_before, slots_before.support, sup_desc_before);
    const bool has_pack_desc =
        (active_pack_ent != 0u) && ResolveEntityDescriptor(entity_root_before, active_pack_ent, pack_desc_before);
    const bool has_linked_desc =
        (support_linked_pack != 0u && support_linked_pack != active_pack_ent) &&
        ResolveEntityDescriptor(entity_root_before, support_linked_pack, linked_desc_before);

    // 仅写入临时结构体，全部校验通过前绝不修改 member
    WeaponSlotSnapshot tmp_primary{};
    WeaponSlotSnapshot tmp_secondary{};
    WeaponSlotSnapshot tmp_support{};
    BackpackSnapshot   tmp_backpack{};

    bool ok_primary        = false;
    bool ok_secondary      = false;
    bool ok_support        = false;
    bool ok_backpack       = false;
    bool fb_allow_primary  = false;
    bool fb_allow_secondary = false;
    bool fb_allow_support  = false;

    if (slots_before.primary != 0u) {
        ok_primary = ReadWeaponEntityInternal(
                         slots_before.primary, 0u, 1u, tmp_primary, fb_allow_primary) &&
                     tmp_primary.valid;
    }
    if (slots_before.secondary != 0u) {
        ok_secondary = ReadWeaponEntityInternal(
                           slots_before.secondary, 0u, 2u, tmp_secondary, fb_allow_secondary) &&
                       tmp_secondary.valid;
    }
    if (slots_before.support != 0u) {
        ok_support = ReadWeaponEntityInternal(
                         slots_before.support, support_linked_pack, 3u, tmp_support, fb_allow_support) &&
                     tmp_support.valid;
    }
    if (active_pack_ent != 0u) {
        ok_backpack = ReadBackpackEntity(active_pack_ent, tmp_backpack) && tmp_backpack.valid;
    }

    // 第 4 层本机备弹/无限模式兜底（严格限定 member.is_local，绝不污染队友快照）
    if (member.is_local) {
        if (ok_primary) {
            TryApplyLocalSelfPanelFallback(1u, fb_allow_primary, tmp_primary);
        }
        if (ok_secondary) {
            TryApplyLocalSelfPanelFallback(2u, fb_allow_secondary, tmp_secondary);
        }
        if (ok_support) {
            TryApplyLocalSelfPanelFallback(3u, fb_allow_support, tmp_support);
        }
    }

    // 读取后双重校验：确认 unit_ref、avatar_entity、全部槽位实体 ID 与描述符 type_hash 未在读期间发生并发撕裂
    InventorySlots slots_after{};
    if (!member.valid ||
        member.unit_ref != expected_unit_ref ||
        !ResolveInventorySlots(expected_unit_ref, slots_after) ||
        slots_after.avatar_entity != slots_before.avatar_entity ||
        slots_after.primary != slots_before.primary ||
        slots_after.secondary != slots_before.secondary ||
        slots_after.support != slots_before.support ||
        slots_after.backpack != slots_before.backpack ||
        slots_after.paired_backpack != slots_before.paired_backpack) {
        try_restore_fresh_cache_on_abort();
        return false;
    }

    std::uintptr_t entity_root_after = 0u;
    (void)SafeReadGameGlobalPtr(equip_rva::kEntitySystemRootPtr, entity_root_after);
    auto desc_unchanged = [&](std::uint32_t eid, bool had_before, const RawEntityDescriptor24& before_d) noexcept -> bool {
        if (eid == 0u || !had_before) {
            return true;
        }
        RawEntityDescriptor24 after_d{};
        if (!ResolveEntityDescriptor(entity_root_after, eid, after_d)) {
            return false;
        }
        return after_d.entity_id == before_d.entity_id &&
               after_d.type_hash == before_d.type_hash;
    };

    if (!desc_unchanged(slots_before.avatar_entity, has_av_desc, av_desc_before) ||
        !desc_unchanged(slots_before.primary, has_pri_desc, pri_desc_before) ||
        !desc_unchanged(slots_before.secondary, has_sec_desc, sec_desc_before) ||
        !desc_unchanged(slots_before.support, has_sup_desc, sup_desc_before) ||
        !desc_unchanged(active_pack_ent, has_pack_desc, pack_desc_before) ||
        !desc_unchanged(support_linked_pack, has_linked_desc, linked_desc_before)) {
        try_restore_fresh_cache_on_abort();
        return false;
    }

    // 身份校验全部通过：按 (unit_ref + slot_entity_id) 更新/保活槽位缓存（仅 entity_id == 0 时立即清零）
    ::AcquireSRWLockExclusive(&g_equip_cache_lock);
    if (MemberEquipCacheEntry* ce = FindOrAllocCacheEntryLocked(game_base, expected_unit_ref, now_ms)) {
        ce->avatar_entity  = slots_after.avatar_entity;
        ce->last_any_ok_ms = now_ms;
        SyncSlotWithCache(ce->primary, slots_after.primary, ok_primary, tmp_primary, now_ms);
        SyncSlotWithCache(ce->secondary, slots_after.secondary, ok_secondary, tmp_secondary, now_ms);
        SyncSlotWithCache(ce->support, slots_after.support, ok_support, tmp_support, now_ms);
        SyncSlotWithCache(ce->backpack, active_pack_ent, ok_backpack, tmp_backpack, now_ms);
        const bool any_valid_slot =
            tmp_primary.valid || tmp_secondary.valid || tmp_support.valid || tmp_backpack.valid;
        ce->stride_world_ptr  = world_ptr;
        ce->stride_is_local   = member.is_local;
        ce->stride_ready      = enable_stride && any_valid_slot;
        ce->stride_call_count = (enable_stride && any_valid_slot) ? 1u : 0u;
    }
    ::ReleaseSRWLockExclusive(&g_equip_cache_lock);

    member.primary   = tmp_primary;
    member.secondary = tmp_secondary;
    member.support   = tmp_support;
    member.backpack  = tmp_backpack;
    return true;
}

namespace {

// ============================================================================
// 8. 04 原生 Tab 战术小地图只读读取 & 地面掉落全量装备追踪器 (Build b26568081)
// ============================================================================

constexpr std::size_t   kMaxGearHistoryEntries = 256u;
constexpr std::uint32_t kMaxEquipEnumCount     = 16384u;
constexpr std::uint32_t kMaxGcChecksPerScan    = 8u;
constexpr std::uint8_t  kMaxHistoryMissCount   = 3u;
constexpr std::uint64_t kMaxObservedAmmoAgeMs  = 60000ULL; // SelfPanel 观测兜底有效期上限 (60s)

enum class TrackedGearRole : std::uint8_t {
    Unknown   = 0u,
    Primary   = 1u,
    Secondary = 2u,
    Support   = 3u,
    Backpack  = 4u,
};

enum class AttachmentState : std::uint8_t {
    Unknown       = 0u, // 未核实或挂载行读取失败（严禁走历史回退生成掉落候选！）
    Attached      = 1u, // 确认由成员持有或挂载
    Dropped       = 2u, // 确认在 EquipmentComponent 中 owner 无效（已掉落）
    NotInEquipMgr = 3u, // EquipmentComponent 完整无损遍历且未见此实体（允许历史回退，如掉落 C4 背包）
};

struct TrackedGearHistoryEntry {
    bool            used{false};
    bool            owner_is_local{false};
    bool            has_observed_ammo{false};
    bool            observed_empty{false};
    bool            is_c4_pack{false};
    TrackedGearRole role{TrackedGearRole::Unknown};
    AttachmentState attach_state{AttachmentState::Unknown};
    std::uint8_t    miss_count{0u};
    std::uint32_t   entity_id{0u};
    std::uint32_t   last_unit_ref{0u};
    std::uint32_t   observed_unit_ref{0u};
    std::uint32_t   paired_backpack_id{0u};
    std::uint32_t   paired_weapon_id{0u};
    std::uint64_t   type_hash{0ULL};
    std::uint64_t   paired_weapon_hash{0ULL};
    std::uint64_t   owner_peer_id{0ULL};
    std::uint64_t   observed_owner_peer{0ULL};
    std::uint64_t   observed_type_hash{0ULL};
    std::uint64_t   observed_time_ms{0ULL};
    std::uint64_t   last_seen_ms{0ULL};
};

[[nodiscard]] constexpr bool IsValidGearUnitRef(std::uint32_t unit_ref) noexcept {
    return unit_ref != 0u && unit_ref != kDefaultInvalidEntity;
}

inline void ClearObservedAmmo(TrackedGearHistoryEntry& e) noexcept {
    e.has_observed_ammo   = false;
    e.observed_empty      = false;
    e.observed_owner_peer = 0ULL;
    e.observed_type_hash  = 0ULL;
    e.observed_unit_ref   = 0u;
    e.observed_time_ms    = 0ULL;
}

[[nodiscard]] inline bool IsObservedAmmoFreshForInstance(
    const TrackedGearHistoryEntry& e,
    std::uint64_t cur_type_hash,
    std::uint32_t cur_unit_ref,
    std::uint64_t now_ms) noexcept {
    if (!e.has_observed_ammo || e.observed_time_ms == 0ULL) {
        return false;
    }
    if (now_ms < e.observed_time_ms || (now_ms - e.observed_time_ms) > kMaxObservedAmmoAgeMs) {
        return false;
    }
    if (e.observed_owner_peer != e.owner_peer_id) {
        return false;
    }
    if (e.observed_type_hash == 0ULL || e.observed_type_hash != cur_type_hash) {
        return false;
    }
    if (!IsValidGearUnitRef(e.observed_unit_ref) || !IsValidGearUnitRef(cur_unit_ref) ||
        e.observed_unit_ref != cur_unit_ref) {
        return false;
    }
    return true;
}

SRWLOCK                                  g_gear_history_lock      = SRWLOCK_INIT;
std::uintptr_t                           g_gear_history_world_ptr = 0u;
std::uintptr_t                           g_gear_history_game_base = 0u;
std::size_t                              g_gear_gc_cursor         = 0u;
TrackedGearHistoryEntry                  g_gear_history[kMaxGearHistoryEntries]{};
EquipmentReader::DroppedGearDiagnostics  g_last_gear_diag{};

struct DroppedCandidate {
    std::uint32_t entity_id{0u};
    std::uint32_t unit_ref{0u};
    std::uint32_t linked_pack_id{0u};
    std::uint64_t type_hash{0ULL};
    std::uint64_t paired_weapon_hash{0ULL};
    bool          is_backpack{false};
    bool          owner_is_local{false};
    bool          has_observed_empty{false};
    bool          observed_empty{false};
};

struct EvaluatedEntry {
    EmptySupportWeaponItem       item{};
    std::uint32_t                entity_id{0u};
    std::uint64_t                raw_type_hash{0ULL};
    float                        planar_dist_m{0.0f};
    EquipmentReader::AmmoVerdict verdict{EquipmentReader::AmmoVerdict::Unknown};
};

// 可复用持久化扫描缓冲：稳态 0 heap allocs，上限保护防止偶发极大场面无限膨胀，卸载/Reset 时彻底释放
struct ScanDroppedGearScratch {
    static constexpr std::size_t kInitCandidatesCap  = 128u;
    static constexpr std::size_t kInitIdsCap         = 256u;
    static constexpr std::size_t kInitEvalCap        = 64u;
    static constexpr std::size_t kMaxRetainedCandCap = 2048u;
    static constexpr std::size_t kMaxRetainedIdsCap  = 4096u;
    static constexpr std::size_t kMaxRetainedEvalCap = 2048u;

    std::vector<DroppedCandidate> raw_candidates;
    std::vector<std::uint32_t>    attached_ids;
    std::vector<std::uint32_t>    seen_in_equip_ids;
    std::vector<EvaluatedEntry>   evaluated;

    void Prepare() noexcept {
        raw_candidates.clear();
        attached_ids.clear();
        seen_in_equip_ids.clear();
        evaluated.clear();
        if (raw_candidates.capacity() < kInitCandidatesCap) {
            raw_candidates.reserve(kInitCandidatesCap);
        }
        if (attached_ids.capacity() < kInitIdsCap) {
            attached_ids.reserve(kInitIdsCap);
        }
        if (seen_in_equip_ids.capacity() < kInitIdsCap) {
            seen_in_equip_ids.reserve(kInitIdsCap);
        }
        if (evaluated.capacity() < kInitEvalCap) {
            evaluated.reserve(kInitEvalCap);
        }
    }

    void TrimExcess() noexcept {
        if (raw_candidates.capacity() > kMaxRetainedCandCap) {
            std::vector<DroppedCandidate>{}.swap(raw_candidates);
        } else {
            raw_candidates.clear();
        }
        if (attached_ids.capacity() > kMaxRetainedIdsCap) {
            std::vector<std::uint32_t>{}.swap(attached_ids);
        } else {
            attached_ids.clear();
        }
        if (seen_in_equip_ids.capacity() > kMaxRetainedIdsCap) {
            std::vector<std::uint32_t>{}.swap(seen_in_equip_ids);
        } else {
            seen_in_equip_ids.clear();
        }
        if (evaluated.capacity() > kMaxRetainedEvalCap) {
            std::vector<EvaluatedEntry>{}.swap(evaluated);
        } else {
            evaluated.clear();
        }
    }

    void ReleaseAll() noexcept {
        std::vector<DroppedCandidate>{}.swap(raw_candidates);
        std::vector<std::uint32_t>{}.swap(attached_ids);
        std::vector<std::uint32_t>{}.swap(seen_in_equip_ids);
        std::vector<EvaluatedEntry>{}.swap(evaluated);
    }
};

SRWLOCK                g_scan_scratch_lock = SRWLOCK_INIT;
ScanDroppedGearScratch g_scan_scratch{};

struct ScopedScanScratchLock {
    ScopedScanScratchLock() noexcept {
        ::AcquireSRWLockExclusive(&g_scan_scratch_lock);
        g_scan_scratch.Prepare();
    }
    ~ScopedScanScratchLock() noexcept {
        g_scan_scratch.TrimExcess();
        ::ReleaseSRWLockExclusive(&g_scan_scratch_lock);
    }
    ScopedScanScratchLock(const ScopedScanScratchLock&)            = delete;
    ScopedScanScratchLock& operator=(const ScopedScanScratchLock&) = delete;
};

void ReleaseDroppedGearScratch() noexcept {
    ::AcquireSRWLockExclusive(&g_scan_scratch_lock);
    g_scan_scratch.ReleaseAll();
    ::ReleaseSRWLockExclusive(&g_scan_scratch_lock);
}

void ClearDroppedGearHistory() noexcept {
    ::AcquireSRWLockExclusive(&g_gear_history_lock);
    for (auto& e : g_gear_history) {
        e = TrackedGearHistoryEntry{};
    }
    g_gear_history_world_ptr = 0u;
    g_gear_history_game_base = 0u;
    g_gear_gc_cursor         = 0u;
    g_last_gear_diag         = EquipmentReader::DroppedGearDiagnostics{};
    ::ReleaseSRWLockExclusive(&g_gear_history_lock);
}

[[nodiscard]] constexpr bool IsSingleTubeExternalLauncher(std::uint64_t type_hash) noexcept {
    return type_hash == 0x9F80D67A12A7E40FULL || // GR-8 无后坐力炮
           type_hash == 0x26E40437EA275296ULL || // RL-77 空爆火箭发射器
           type_hash == 0x25AA2FD4643CF4EEULL;   // FAF-14 飞矛
}

[[nodiscard]] constexpr bool IsKnownUnlimitedSupportWeapon(std::uint64_t type_hash) noexcept {
    return type_hash == kHashQuasarLas99 || type_hash == kHashArcThrowerArc3;
}

// 精确区分 kKnownWeapons 中的「手持支援重武器」与「主/副武器/载具/外骨骼/哨戒武器」
[[nodiscard]] bool IsKnownSupportWeaponHash(std::uint64_t type_hash) noexcept {
    const KnownWeaponEntry* kw = FindKnownWeapon(type_hash);
    if (kw == nullptr) {
        return false;
    }
    switch (type_hash) {
        case 0xD6B1FB05B9109353ULL: // P-11 治疗剂手枪 (副武器)
        case 0xDBB6C961C59FADC1ULL: // P/40-K 爆弹手枪 (副武器)
        case 0x027DEC442CC26A90ULL: // P-44 迷雾 (副武器)
        case 0x792D5D2A340FD6E6ULL: // CQC-42 砍刀 (副武器)
        case 0x7E1F76163C667E4BULL: // CQC-73 堑壕工具 (副武器)
        case 0x4FB0F8C02F55C82BULL: // FLAM-66 火炬手 (主武器)
        case 0x1ABBFF60D26BA391ULL: // R/40-K 高能精确射手步枪 (主武器)
        case 0x41F2DEF484634B59ULL: // R-40 视界者 (主武器)
        case 0xF0338468DCDB6A6CULL: // R-72 审查官 (主武器)
        case 0xB80951732A5F58F4ULL: // AR-23L “解放者”传承 (主武器)
        case 0x35AE2E64523FAA77ULL: // PLAS-1 焦土 (主武器)
        case 0x3781C27A0009851DULL: // LAS-16 镰刀 (主武器)
        case 0x0736BEE2D6328726ULL: // EXO-51 伐木者 喷火武器 (外骨骼左臂)
        case 0x085C1EDB038EC24EULL: // M-102 侦察车机枪 (载具)
        case 0x1980D92B619FF5FEULL: // LAS-98 激光大炮(架设)
        case 0x56070F36CFFFA8A8ULL: // A/LAS-98 激光哨戒炮
            return false;
        default:
            return true;
    }
}

enum class ExternalTubeState : std::uint8_t {
    Unknown = 0u,
    Loaded  = 1u,
    Empty   = 2u,
};

// 对齐 src_04_empty.lua:206-214：三态直接读取 WeaponMagazine (+0x48 stride 0x10 +0x08) 判断外置单发筒 (GR-8/RL-77/FAF-14)
// 读取失败返回 Unknown，绝不把读失败误报成 Empty！
[[nodiscard]] ExternalTubeState ProbeExternalMagazineLoadedDirect(
    std::uint32_t weapon_entity,
    const RuntimeSentinels& sentinels) noexcept {
    std::uintptr_t mag_mgr = 0u;
    if (!SafeReadGameGlobalPtr(equip_rva::kWeaponMagazineComponentPtr, mag_mgr)) {
        return ExternalTubeState::Unknown;
    }
    std::uint32_t rt_idx = 0u;
    if (!LookupEcsHashMap(mag_mgr + kMag_MapOff, weapon_entity, rt_idx)) {
        return ExternalTubeState::Unknown;
    }
    std::uintptr_t chamb_arr = 0u;
    if (!SafeReadPtr(mag_mgr + kMag_ChamberArrPtrOff, chamb_arr)) {
        return ExternalTubeState::Unknown;
    }
    std::uint32_t loaded_raw = 0u;
    if (!SafeRead(
            chamb_arr + static_cast<std::uintptr_t>(rt_idx) * kMag_ChamberStride + kMag_ChamberProjOff,
            loaded_raw)) {
        return ExternalTubeState::Unknown;
    }
    return IsValidEntityId(loaded_raw, sentinels) ? ExternalTubeState::Loaded : ExternalTubeState::Empty;
}

[[nodiscard]] constexpr std::uint64_t FindPairedWeaponHashByPackHash(std::uint64_t pack_hash) noexcept {
    if (IsC4BackpackHash(pack_hash)) {
        return kHashC4Detonator;
    }
    switch (pack_hash) {
        case 0xE60AE045E0090F4CULL: return 0xA8CFFB316F0B5C5FULL; // AC-8 机炮弹药包 -> AC-8
        case 0x96DFC6542AA22980ULL: return 0x9F80D67A12A7E40FULL; // GR-8 弹药包 -> GR-8
        case 0x8EC3026B5F2E579AULL: return 0x25AA2FD4643CF4EEULL; // FAF-14 导弹包 -> FAF-14
        case 0xE75CD68E858A12ACULL: return 0x26E40437EA275296ULL; // RL-77 火箭包 -> RL-77
        case 0xB8FEB0CC191C1EF3ULL: return 0xCC786F6491FE7E65ULL; // W.A.S.P. 弹药包 -> StA-X3
        case 0x056DE1C5E21E723EULL: return 0x43A58CB89CFA197CULL; // M-1000 弹链包 -> M-1000
        case 0x43EB1C3C1A1860E0ULL: return 0x78A8185F63A70795ULL; // B/FLAM-80 燃料包 -> B/FLAM-80 焚燃者
        case 0xBB4B15B588F974FDULL: return 0x88C2D09AD85A7C9FULL; // GL-28 榴弹链包 -> GL-28
        case 0x0949EEB3DC920324ULL: return 0xB814EECE17533BC4ULL; // AMW-20 尖峰弹药包 -> AMW-20 尖峰
        case kHashHeirApparentPack: return 0xC4B01B148C6BC791ULL; // 继任者护盾弹链包 -> 继任者机枪
        default:                    return 0ULL;
    }
}

// 规范化装备哈希（严格遵守 Codex #A1 原则：绝不抹掉原始 item_hash）：
//   1. 唯一特例：0x9B75217D8312DD67 / 0x0AC9CDDBE8C64851 (C4 背包策略/变体哈希) 规范化至
//      实装 C4 背包主哈希 kHashC4PackMain (0x2A18F81C44A26771)，保持现有单测与 C4 图标兼容；
//   2. 其余全部武器与背包（含 AMW-20 尖峰 0xB814EECE17533BC4、AMW-20 尖峰弹药包 0x0949EEB3DC920324、
//      SH-20 战地医疗支援背包 0x0A55E504092B981D 及未来游戏更新出现的任何未收录新装备）
//      一律完整保留原始 type_hash，绝不用替代轮廓的 item_hash 覆写！
[[nodiscard]] std::uint64_t ResolveCanonicalGearIconHash(
    std::uint64_t type_hash,
    std::uint64_t /*paired_weapon_hash*/,
    bool /*is_backpack*/,
    BackpackKind /*bp_kind*/) noexcept {
    if (IsC4BackpackHash(type_hash)) {
        return kHashC4PackMain;
    }
    return type_hash;
}

[[nodiscard]] TrackedGearHistoryEntry* FindGearHistoryLocked(std::uint32_t entity_id) noexcept {
    if (entity_id == 0u) {
        return nullptr;
    }
    for (auto& e : g_gear_history) {
        if (e.used && e.entity_id == entity_id) {
            return &e;
        }
    }
    return nullptr;
}

[[nodiscard]] TrackedGearHistoryEntry* FindOrAllocGearHistoryLocked(
    std::uint32_t entity_id,
    std::uint64_t type_hash,
    std::uint32_t unit_ref,
    std::uint64_t now_ms) noexcept {
    if (entity_id == 0u) {
        return nullptr;
    }
    const bool has_valid_ur = IsValidGearUnitRef(unit_ref);
    TrackedGearHistoryEntry* free_slot   = nullptr;
    TrackedGearHistoryEntry* oldest_slot = &g_gear_history[0];
    for (auto& e : g_gear_history) {
        if (e.used && e.entity_id == entity_id) {
            // 同实体 ID 若 type_hash 或 unit_ref 变化（含同 ID/同类型/同持有者实例替换），立即清空旧归属与旧空弹快照！
            const bool type_changed =
                (type_hash != 0ULL && e.type_hash != 0ULL && e.type_hash != type_hash);
            const bool unit_changed =
                (has_valid_ur && IsValidGearUnitRef(e.last_unit_ref) && e.last_unit_ref != unit_ref);
            if (type_changed || unit_changed) {
                e = TrackedGearHistoryEntry{};
                e.used          = true;
                e.entity_id     = entity_id;
                e.type_hash     = type_hash;
                e.last_unit_ref = has_valid_ur ? unit_ref : 0u;
                e.last_seen_ms  = now_ms;
            } else {
                if (type_hash != 0ULL && e.type_hash == 0ULL) {
                    e.type_hash = type_hash;
                }
                if (has_valid_ur && !IsValidGearUnitRef(e.last_unit_ref)) {
                    e.last_unit_ref = unit_ref;
                }
                e.miss_count   = 0u;
                e.last_seen_ms = now_ms;
            }
            return &e;
        }
        if (!e.used && free_slot == nullptr) {
            free_slot = &e;
        }
        if (e.used && e.last_seen_ms < oldest_slot->last_seen_ms) {
            oldest_slot = &e;
        }
    }
    TrackedGearHistoryEntry* dst = (free_slot != nullptr) ? free_slot : oldest_slot;
    *dst               = TrackedGearHistoryEntry{};
    dst->used          = true;
    dst->entity_id     = entity_id;
    dst->type_hash     = type_hash;
    dst->last_unit_ref = has_valid_ur ? unit_ref : 0u;
    dst->last_seen_ms  = now_ms;
    return dst;
}

struct CarriedIdSet {
    std::uint32_t ids[kMaxSquadMembers * 6u]{};
    std::size_t   count{0u};

    void Add(std::uint32_t eid, const RuntimeSentinels& s) noexcept {
        if (!IsValidEntityId(eid, s)) {
            return;
        }
        for (std::size_t i = 0u; i < count; ++i) {
            if (ids[i] == eid) {
                return;
            }
        }
        if (count < (kMaxSquadMembers * 6u)) {
            ids[count++] = eid;
        }
    }

    [[nodiscard]] bool Contains(std::uint32_t eid) const noexcept {
        for (std::size_t i = 0u; i < count; ++i) {
            if (ids[i] == eid) {
                return true;
            }
        }
        return false;
    }
};

struct SquadOwnerMap {
    struct Entry {
        std::uint32_t avatar_entity{0u};
        std::uint64_t peer_id{0ULL};
        bool          is_local{false};
    };
    Entry       entries[kMaxSquadMembers]{};
    std::size_t count{0u};

    void Add(std::uint32_t avatar_eid, std::uint64_t peer_id, bool is_local) noexcept {
        if (avatar_eid == 0u || count >= kMaxSquadMembers) {
            return;
        }
        entries[count++] = Entry{avatar_eid, peer_id, is_local};
    }

    [[nodiscard]] const Entry* FindByAvatar(std::uint32_t avatar_eid) const noexcept {
        if (avatar_eid == 0u) {
            return nullptr;
        }
        for (std::size_t i = 0u; i < count; ++i) {
            if (entries[i].avatar_entity == avatar_eid) {
                return &entries[i];
            }
        }
        return nullptr;
    }
};

// 对齐 src_04_empty.lua:221-241 observe_local_ammo 与 SelfPanel 可见位 (+0x3A60 & 0x10)：
// 仅在本机玩家当前活动槽位确实为 3 号位、SelfPanel 显示 3 号位非无限弹药且备弹控件可见位有效、
// 并在读完 SelfPanel 计数后同次复核 InventorySlots(active_slot==3, support==eid) + EntityDescriptor(type_hash, unit_ref)
// + SelfPanel(slot==3, vis&0x10) 完全一致时，才绑定活动武器实例 (entity_id, type_hash, unit_ref, owner, timestamp) 记录观测！
void ObserveLocalSupportAmmoLocked(
    std::uint64_t local_member_unit_ref,
    std::uint32_t local_support_eid,
    std::uint64_t local_support_type_hash,
    std::uint32_t local_support_unit_ref,
    std::uint32_t local_active_slot,
    std::uint64_t local_owner_peer,
    std::uintptr_t entity_root,
    std::uint64_t now_ms) noexcept {
    if (local_member_unit_ref == 0ULL || local_support_eid == 0u ||
        local_support_type_hash == 0ULL || !IsValidGearUnitRef(local_support_unit_ref) ||
        local_active_slot != 3u) {
        return;
    }
    std::uintptr_t hud_mgr = 0u;
    if (!SafeReadGameGlobalPtr(offsets::kRvaHudManagerPtr, hud_mgr) ||
        SafeReadValue<std::uint8_t>(hud_mgr + offsets::minimap::kHudMgr_BuiltFlagOff, 0u) == 0u) {
        return;
    }
    const std::uintptr_t self_panel = hud_mgr + offsets::minimap::kHudMgr_SelfPanelOff;

    std::uint32_t selected_slot = 0u;
    if (!SafeRead(self_panel + offsets::equipment::kSelfPanel_SlotNumOff, selected_slot) ||
        selected_slot != 3u) {
        return;
    }
    std::uint32_t ammo_mode = 0u;
    if (!SafeRead(self_panel + offsets::equipment::kSelfPanel_AmmoModeOff, ammo_mode) ||
        ammo_mode == 4u) {
        return;
    }
    // 校验备弹控件可见位 (+0x3A60 & 0x10)，防止切枪/未刷新瞬态把隐藏槽位旧 0 写入历史
    std::uint32_t vis_flags = 0u;
    if (!SafeRead(self_panel + offsets::equipment::kSelfPanel_SpareVisOff, vis_flags) ||
        (vis_flags & 0x10u) == 0u) {
        return;
    }
    std::int32_t cur_cnt = -1;
    std::int32_t reserve = -1;
    if (!SafeRead(self_panel + offsets::equipment::kSelfPanel_CurrentMagOff, cur_cnt) ||
        !SafeRead(self_panel + offsets::equipment::kSelfPanel_ReserveOff, reserve) ||
        cur_cnt < 0 || reserve < 0 || cur_cnt > 100000 || reserve > 100000) {
        return;
    }

    // 同次读取后复核：确认 Inventory 槽位 3、实体描述符 (type_hash + unit_ref) 与 SelfPanel 仍指向同一实例
    EquipmentReader::InventorySlots slots_after{};
    if (!EquipmentReader::ResolveInventorySlots(local_member_unit_ref, slots_after) ||
        slots_after.active_slot != 3u || slots_after.support != local_support_eid) {
        return;
    }
    RawEntityDescriptor24 desc_after{};
    if (!ResolveEntityDescriptor(entity_root, local_support_eid, desc_after) ||
        desc_after.entity_id != local_support_eid ||
        desc_after.type_hash != local_support_type_hash ||
        desc_after.unit_ref != local_support_unit_ref) {
        return;
    }
    std::uint32_t selected_slot_after = 0u;
    std::uint32_t vis_flags_after     = 0u;
    if (!SafeRead(self_panel + offsets::equipment::kSelfPanel_SlotNumOff, selected_slot_after) ||
        selected_slot_after != 3u ||
        !SafeRead(self_panel + offsets::equipment::kSelfPanel_SpareVisOff, vis_flags_after) ||
        (vis_flags_after & 0x10u) == 0u) {
        return;
    }

    if (TrackedGearHistoryEntry* entry = FindGearHistoryLocked(local_support_eid)) {
        if (entry->owner_is_local &&
            entry->owner_peer_id == local_owner_peer &&
            entry->type_hash == local_support_type_hash &&
            (!IsValidGearUnitRef(entry->last_unit_ref) || entry->last_unit_ref == local_support_unit_ref)) {
            entry->last_unit_ref       = local_support_unit_ref;
            entry->has_observed_ammo   = true;
            entry->observed_empty      = (cur_cnt == 0 && reserve == 0);
            entry->observed_owner_peer = local_owner_peer;
            entry->observed_type_hash  = local_support_type_hash;
            entry->observed_unit_ref   = local_support_unit_ref;
            entry->observed_time_ms    = now_ms;
        }
    }
}

void RefreshGearHistoryLocked(
    const WorldHudFrameSnapshot& snapshot,
    std::uintptr_t entity_root,
    const RuntimeSentinels& sentinels,
    std::uint64_t now_ms,
    CarriedIdSet& out_carried,
    SquadOwnerMap& out_owners) noexcept {
    const std::uintptr_t game_base = GetGameDllBase();
    if ((g_gear_history_game_base != 0u && g_gear_history_game_base != game_base) ||
        (snapshot.world_ptr != 0u && g_gear_history_world_ptr != 0u && g_gear_history_world_ptr != snapshot.world_ptr)) {
        for (auto& e : g_gear_history) {
            e = TrackedGearHistoryEntry{};
        }
        g_gear_gc_cursor = 0u;
    }
    g_gear_history_game_base = game_base;
    if (snapshot.world_ptr != 0u) {
        g_gear_history_world_ptr = snapshot.world_ptr;
    }

    std::uint64_t local_member_unit_ref   = 0ULL;
    std::uint32_t local_support_eid       = 0u;
    std::uint64_t local_support_type_hash = 0ULL;
    std::uint32_t local_support_unit_ref  = 0u;
    std::uint32_t local_active_slot       = 0u;
    std::uint64_t local_owner_peer        = 0ULL;

    for (std::size_t s = 0u; s < kMaxSquadMembers; ++s) {
        const SquadMemberSnapshot& m = snapshot.squad[s];
        if (!m.valid || m.unit_ref == 0ULL) {
            continue;
        }
        EquipmentReader::InventorySlots slots{};
        if (!EquipmentReader::ResolveInventorySlots(m.unit_ref, slots) || slots.avatar_entity == 0u) {
            continue;
        }

        const std::uint64_t effective_peer =
            (m.peer_id != 0ULL) ? m.peer_id : (m.is_local ? 1ULL : (0x100ULL + static_cast<std::uint64_t>(s)));
        out_owners.Add(slots.avatar_entity, effective_peer, m.is_local);

        auto record_slot = [&](std::uint32_t eid, TrackedGearRole role) noexcept -> TrackedGearHistoryEntry* {
            if (!IsValidEntityId(eid, sentinels)) {
                return nullptr;
            }
            out_carried.Add(eid, sentinels);
            RawEntityDescriptor24 desc{};
            const bool has_desc = ResolveEntityDescriptor(entity_root, eid, desc);
            const std::uint64_t desc_hash = has_desc ? desc.type_hash : 0ULL;
            const std::uint32_t desc_ur   = has_desc ? desc.unit_ref : 0u;
            TrackedGearHistoryEntry* entry = FindOrAllocGearHistoryLocked(eid, desc_hash, desc_ur, now_ms);
            if (entry != nullptr) {
                const bool holder_changed =
                    (entry->owner_peer_id != 0ULL && entry->owner_peer_id != effective_peer) ||
                    (entry->owner_peer_id != 0ULL && entry->owner_is_local != m.is_local);
                if (holder_changed) {
                    // 换手时立即失效旧持有者的 HUD 备弹观测与旧配对记录
                    ClearObservedAmmo(*entry);
                    entry->paired_backpack_id = 0u;
                    entry->paired_weapon_id   = 0u;
                    entry->paired_weapon_hash = 0ULL;
                }
                entry->owner_peer_id  = effective_peer;
                entry->owner_is_local = m.is_local;
                entry->role           = role;
                entry->attach_state   = AttachmentState::Attached;
                if (has_desc && IsValidGearUnitRef(desc.unit_ref)) {
                    entry->last_unit_ref = desc.unit_ref;
                }
                if (role == TrackedGearRole::Backpack && IsC4BackpackHash(entry->type_hash)) {
                    entry->is_c4_pack = true;
                }
            }
            return entry;
        };

        (void)record_slot(slots.primary, TrackedGearRole::Primary);
        (void)record_slot(slots.secondary, TrackedGearRole::Secondary);
        out_carried.Add(slots.grenade, sentinels);

        TrackedGearHistoryEntry* sup_entry  = record_slot(slots.support, TrackedGearRole::Support);
        TrackedGearHistoryEntry* pack_entry = record_slot(slots.backpack, TrackedGearRole::Backpack);
        if (IsValidEntityId(slots.paired_backpack, sentinels) && slots.paired_backpack != slots.backpack) {
            out_carried.Add(slots.paired_backpack, sentinels);
        }

        if (m.is_local && sup_entry != nullptr && sup_entry->type_hash != 0ULL &&
            IsValidGearUnitRef(sup_entry->last_unit_ref)) {
            local_member_unit_ref   = m.unit_ref;
            local_support_eid       = slots.support;
            local_support_type_hash = sup_entry->type_hash;
            local_support_unit_ref  = sup_entry->last_unit_ref;
            local_active_slot       = slots.active_slot;
            local_owner_peer        = effective_peer;
        }

        // 配对记录（对齐 src_04_empty.lua:291-294 state.pairs[weapon] = backpack）
        if (sup_entry != nullptr && pack_entry != nullptr) {
            sup_entry->paired_backpack_id = slots.backpack;
            pack_entry->paired_weapon_id  = slots.support;
            if (sup_entry->type_hash != 0ULL) {
                pack_entry->paired_weapon_hash = sup_entry->type_hash;
            }
        }
    }

    ObserveLocalSupportAmmoLocked(
        local_member_unit_ref,
        local_support_eid,
        local_support_type_hash,
        local_support_unit_ref,
        local_active_slot,
        local_owner_peer,
        entity_root,
        now_ms);
}

[[nodiscard]] bool ReadSafeFloatFromBuf(
    const std::uint8_t* buf,
    std::size_t buf_size,
    std::uintptr_t off,
    float& out_val) noexcept {
    if (buf == nullptr || off + sizeof(float) > buf_size) {
        return false;
    }
    float v = 0.0f;
    std::memcpy(&v, buf + off, sizeof(float));
    if (!std::isfinite(v) || std::fabs(v) > 1.0e6f) {
        return false;
    }
    out_val = v;
    return true;
}

} // namespace

// ============================================================================
// 9. EquipmentReader 新增公共接口实现
// ============================================================================

bool EquipmentReader::ReadNativeMinimapView(
    NativeMinimapViewState& out,
    float view_w,
    float view_h) const noexcept {
    return ReadNativeMinimapViewStatic(out, view_w, view_h);
}

bool EquipmentReader::ReadNativeMinimapViewStatic(
    NativeMinimapViewState& out,
    float view_w,
    float view_h) noexcept {
    out = NativeMinimapViewState{};
    const float safe_w = (std::isfinite(view_w) && view_w > 1.0f && view_w <= 16384.0f) ? view_w : 1920.0f;
    const float safe_h = (std::isfinite(view_h) && view_h > 1.0f && view_h <= 16384.0f) ? view_h : 1080.0f;
    out.view_w = safe_w;
    out.view_h = safe_h;
    out.aspect = safe_w / safe_h;

    if (!IsGameDllBuildVerified()) {
        out.fail_stage = MinimapFail_Build;
        return false;
    }

    // 1. HudManager (*0x02E28788) -> MissionHud (+0x24E340) -> NativeMinimap (+0x1A09A8)
    std::uintptr_t owner = 0u;
    if (!SafeReadGameGlobalPtr(offsets::kRvaHudManagerPtr, owner)) {
        out.fail_stage = MinimapFail_HudPtr;
        return false;
    }
    const std::uintptr_t hud = owner + offsets::minimap::kHudMgr_MissionHudOff;
    const std::uintptr_t map = hud + offsets::minimap::kHud_MinimapOff;

    static_assert(
        offsets::minimap::kMap_HeaderOff + offsets::minimap::kHeader_ReadyFlagOff ==
            offsets::minimap::kMap_ReadyFlagOff,
        "NativeMinimap header ready flag offset must match kMap_ReadyFlagOff");
    static_assert(
        offsets::minimap::kMap_OpenFlagOff >= offsets::minimap::kMap_HeaderOff &&
            (offsets::minimap::kMap_OpenFlagOff - offsets::minimap::kMap_HeaderOff) <
                offsets::minimap::kMap_HeaderReadBytes,
        "NativeMinimap header read must cover kMap_OpenFlagOff");

    struct MinimapRawSample {
        float ox{0.0f}, oy{0.0f}, panx{0.0f}, pany{0.0f}, scale{0.0f};
        float cx{0.0f}, cy{0.0f}, radius{0.0f};
        float xx{0.0f}, xy{0.0f}, yx{0.0f}, yy{0.0f};
        float tx{0.0f}, ty{0.0f};
        bool  affine_origin_valid{false};
    };

    auto read_raw_f32 = [](const std::uint8_t* buf, std::size_t sz, std::uintptr_t off) noexcept -> float {
        float v = 0.0f;
        if (buf != nullptr && off + sizeof(float) <= sz) {
            std::memcpy(&v, buf + off, sizeof(float));
        }
        return v;
    };

    auto capture_snapshot = [&](MinimapRawSample& s) noexcept -> bool {
        // 1) 极速早退：先检查 Tab 小地图打开标志 (+0x195 == 1)，关图时零额外 HUD/矩阵/圆窗/模态读取！
        std::uint8_t open_flag = 0u;
        if (!SafeRead(map + offsets::minimap::kMap_OpenFlagOff, open_flag) || open_flag != 1u) {
            out.map_open   = false;
            out.fail_stage = MinimapFail_MapOpen;
            return false;
        }

        // 2) 校验 HUD 可见/激活标志（未就绪时保持 out.map_open == false，不放行遮挡）
        std::uint8_t vis_flag = 0u;
        std::uint8_t act_flag = 0u;
        if (!SafeRead(hud + offsets::minimap::kHud_VisibleFlagOff, vis_flag) ||
            !SafeRead(hud + offsets::minimap::kHud_ActiveFlagOff, act_flag)) {
            out.hud_visible = false;
            out.map_open    = false;
            out.fail_stage  = MinimapFail_HudVis;
            return false;
        }
        out.hud_visible = (vis_flag == 1u) && (act_flag == 1u);
        if (!out.hud_visible) {
            out.map_open   = false;
            out.fail_stage = MinimapFail_HudVis;
            return false;
        }
        out.map_open = true;

        // 3) 批量安全读取 Header (map + 0x120, 0xC8B) 与 Widget 2x2 Matrix + Affine Origin (map + 0x4BF50, 0xA0B)
        std::uint8_t header[offsets::minimap::kMap_HeaderReadBytes]{};
        std::uint8_t matrix[offsets::minimap::kMap_MatrixReadBytes]{};
        if (!SafeReadMemory(map + offsets::minimap::kMap_HeaderOff, header, sizeof(header)) ||
            !SafeReadMemory(map + offsets::minimap::kMap_MatrixOff, matrix, sizeof(matrix))) {
            out.fail_stage = MinimapFail_HdrRead;
            return false;
        }

        // 同步核对 Header 内嵌的 open (+0x75) 与 ready (+0x74) 标志
        const bool header_open =
            (header[offsets::minimap::kMap_OpenFlagOff - offsets::minimap::kMap_HeaderOff] == 1u);
        if (!header_open) {
            out.map_open   = false;
            out.fail_stage = MinimapFail_MapOpen;
            return false;
        }
        const bool header_ready = (header[offsets::minimap::kHeader_ReadyFlagOff] == 1u);
        if (!header_ready) {
            out.ready      = false;
            out.fail_stage = MinimapFail_HdrReady;
            return false;
        }

        // 4) UiModalManager (*0x02E38160) 无阻塞模态窗口 (+0x4294 == 0 && +0x4298 == 0，指令证据 @ 0x117EA5F)
        bool modal_clear = false;
        std::uintptr_t modal_mgr = 0u;
        if (SafeReadGameGlobalPtr(offsets::kRvaUiModalManagerPtr, modal_mgr)) {
            std::uint32_t modal_pair[2]{1u, 1u};
            if (SafeReadMemory(modal_mgr + offsets::minimap::kModal_PrimaryTypeOff, modal_pair, sizeof(modal_pair))) {
                modal_clear = (modal_pair[0] == 0u) && (modal_pair[1] == 0u);
            }
        }
        out.ready = header_ready && modal_clear;
        if (!out.ready) {
            out.fail_stage = MinimapFail_Modal;
            return false;
        }

        // 5) 提取原始诊断值并逐项校验 12 个投影浮点 + 2 个仿射平移原点 (tx=widget+0x94, ty=widget+0x9C)
        const float raw_r  = read_raw_f32(header, sizeof(header), offsets::minimap::kHeader_RadiusOff);
        const float raw_s  = read_raw_f32(header, sizeof(header), offsets::minimap::kHeader_ScaleOff);
        const float raw_xx = read_raw_f32(matrix, sizeof(matrix), offsets::minimap::kMatrix_XXOff);
        const float raw_xy = read_raw_f32(matrix, sizeof(matrix), offsets::minimap::kMatrix_XYOff);
        const float raw_yx = read_raw_f32(matrix, sizeof(matrix), offsets::minimap::kMatrix_YXOff);
        const float raw_yy = read_raw_f32(matrix, sizeof(matrix), offsets::minimap::kMatrix_YYOff);
        const double raw_det_d = static_cast<double>(raw_xx) * static_cast<double>(raw_yy) -
                                 static_cast<double>(raw_xy) * static_cast<double>(raw_yx);

        out.raw_radius = raw_r;
        out.raw_scale  = raw_s;
        out.raw_det    = static_cast<float>(raw_det_d);

        if (!ReadSafeFloatFromBuf(header, sizeof(header), offsets::minimap::kHeader_OriginXOff, s.ox) ||
            !ReadSafeFloatFromBuf(header, sizeof(header), offsets::minimap::kHeader_OriginYOff, s.oy) ||
            !ReadSafeFloatFromBuf(header, sizeof(header), offsets::minimap::kHeader_PanXOff, s.panx) ||
            !ReadSafeFloatFromBuf(header, sizeof(header), offsets::minimap::kHeader_PanYOff, s.pany) ||
            !ReadSafeFloatFromBuf(header, sizeof(header), offsets::minimap::kHeader_ScaleOff, s.scale) ||
            !ReadSafeFloatFromBuf(header, sizeof(header), offsets::minimap::kHeader_CenterXOff, s.cx) ||
            !ReadSafeFloatFromBuf(header, sizeof(header), offsets::minimap::kHeader_CenterYOff, s.cy) ||
            !ReadSafeFloatFromBuf(header, sizeof(header), offsets::minimap::kHeader_RadiusOff, s.radius) ||
            !ReadSafeFloatFromBuf(matrix, sizeof(matrix), offsets::minimap::kMatrix_XXOff, s.xx) ||
            !ReadSafeFloatFromBuf(matrix, sizeof(matrix), offsets::minimap::kMatrix_XYOff, s.xy) ||
            !ReadSafeFloatFromBuf(matrix, sizeof(matrix), offsets::minimap::kMatrix_YXOff, s.yx) ||
            !ReadSafeFloatFromBuf(matrix, sizeof(matrix), offsets::minimap::kMatrix_YYOff, s.yy)) {
            out.fail_stage = MinimapFail_Floats;
            return false;
        }

        // 读取控件仿射平移原点 tx/ty (map+0x4BFE4 / map+0x4BFEC，证据[A]: 0x12EA2F0..0x12EA37A)
        // 任意有限且在界内 (|v| <= 1e6f) 的 (tx, ty)（包含 (0, 0) 与小偏移）均合法，绝不误判缺失并退回圆心！
        float tx = 0.0f, ty = 0.0f;
        const bool tx_ok = ReadSafeFloatFromBuf(matrix, sizeof(matrix), offsets::minimap::kMatrix_TXOff, tx);
        const bool ty_ok = ReadSafeFloatFromBuf(matrix, sizeof(matrix), offsets::minimap::kMatrix_TYOff, ty);
        s.affine_origin_valid = tx_ok && ty_ok;
        s.tx                  = s.affine_origin_valid ? tx : s.cx;
        s.ty                  = s.affine_origin_valid ? ty : s.cy;

        // 几何与相对行列式容差校验：
        //   - radius > 0.0f (像素裁剪半径必须为正)
        //   - scale != 0.0f (有限非零投影缩放)
        //   - |det| > (32 * FLT_EPSILON) * max(|xx|,|xy|,|yx|,|yy|)^2（根治小缩放可逆矩阵如 det=1e-10 误拒！）
        const double det_d = static_cast<double>(s.xx) * static_cast<double>(s.yy) -
                             static_cast<double>(s.xy) * static_cast<double>(s.yx);
        const double max_coeff = std::max({
            std::fabs(static_cast<double>(s.xx)),
            std::fabs(static_cast<double>(s.xy)),
            std::fabs(static_cast<double>(s.yx)),
            std::fabs(static_cast<double>(s.yy)),
        });
        constexpr double kDetRelTol =
            32.0 * static_cast<double>(std::numeric_limits<float>::epsilon());
        if (!(s.radius > 0.0f) || !(std::fabs(s.scale) > 0.0f) || !std::isfinite(det_d) ||
            !(max_coeff > 0.0) || std::fabs(det_d) <= kDetRelTol * max_coeff * max_coeff) {
            out.fail_stage = MinimapFail_RangeDet;
            return false;
        }
        return true;
    };

    auto f32_same = [](float a, float b) noexcept -> bool {
        return !(a < b) && !(b < a);
    };
    auto samples_match = [&](const MinimapRawSample& a, const MinimapRawSample& b) noexcept -> bool {
        return f32_same(a.ox, b.ox) && f32_same(a.oy, b.oy) &&
               f32_same(a.panx, b.panx) && f32_same(a.pany, b.pany) &&
               f32_same(a.scale, b.scale) &&
               f32_same(a.cx, b.cx) && f32_same(a.cy, b.cy) && f32_same(a.radius, b.radius) &&
               f32_same(a.xx, b.xx) && f32_same(a.xy, b.xy) &&
               f32_same(a.yx, b.yx) && f32_same(a.yy, b.yy) &&
               (a.affine_origin_valid == b.affine_origin_valid) &&
               (!a.affine_origin_valid || (f32_same(a.tx, b.tx) && f32_same(a.ty, b.ty)));
    };

    MinimapRawSample sample{};
    if (!capture_snapshot(sample)) {
        return false;
    }

    // 末尾双读一致性复核（含至多 1 次自动重试）：彻底杜绝开关图/平移/缩放过程中的 Header-Matrix 跨帧撕裂！
    bool consistent = false;
    constexpr int kMaxAntiTearChecks = 2;
    for (int attempt = 0; attempt < kMaxAntiTearChecks; ++attempt) {
        MinimapRawSample verify{};
        if (!capture_snapshot(verify)) {
            return false;
        }
        if (samples_match(sample, verify)) {
            sample     = verify;
            consistent = true;
            break;
        }
        sample = verify;
    }
    if (!consistent) {
        out.fail_stage   = MinimapFail_HdrRead;
        out.matrix_valid = false;
        return false;
    }

    // 6. 读取 MainContext (*0x02CE1508) + 0xAC55C HUD 屏幕曲率 (失败默认 0.0f)
    float curve = 0.0f;
    std::uintptr_t main_ctx = 0u;
    if (SafeReadGameGlobalPtr(offsets::kRvaGameMainContextPtr, main_ctx)) {
        float raw_curve = 0.0f;
        if (SafeRead(main_ctx + offsets::minimap::kMainCtx_HudCurveOff, raw_curve) &&
            std::isfinite(raw_curve) && std::fabs(raw_curve) <= 10.0f) {
            curve = raw_curve;
        }
    }

    out.cx           = sample.cx;
    out.cy           = sample.cy;
    out.radius       = sample.radius;
    out.scale        = sample.scale;
    out.panx         = sample.panx;
    out.pany         = sample.pany;
    out.ox           = sample.ox;
    out.oy           = sample.oy;
    out.xx           = sample.xx;
    out.xy           = sample.xy;
    out.yx           = sample.yx;
    out.yy           = sample.yy;
    out.curve        = curve;
    if constexpr (requires { out.tx; out.ty; out.has_affine_origin; }) {
        out.tx                = sample.tx;
        out.ty                = sample.ty;
        out.has_affine_origin = sample.affine_origin_valid;
    }
    out.fail_stage   = MinimapFail_Ok;
    out.matrix_valid = true;
    return true;
}

EquipmentReader::GearEvalResult EquipmentReader::EvaluateDroppedGearState(
    const GearEvalInput& in) noexcept {
    GearEvalResult res{};
    if (in.type_hash == 0ULL && !in.has_weapon_snapshot && !in.has_backpack_snapshot) {
        return res;
    }

    const std::uint64_t type_hash = in.type_hash;

    if (in.is_backpack) {
        const KnownBackpackEntry* known_bp = FindKnownBackpack(type_hash);
        const BackpackKind kind = (in.has_backpack_snapshot && in.backpack.kind != BackpackKind::None)
            ? in.backpack.kind
            : ((known_bp != nullptr) ? known_bp->kind : BackpackKind::Other);
        const std::int32_t default_max = (known_bp != nullptr) ? known_bp->default_max_charges : 0;

        const std::uint64_t paired_wpn =
            (in.paired_weapon_hash != 0ULL) ? in.paired_weapon_hash : FindPairedWeaponHashByPackHash(type_hash);

        res.valid     = true;
        res.icon_kind = static_cast<std::int32_t>(kind);
        res.icon_hash = ResolveCanonicalGearIconHash(type_hash, paired_wpn, true, kind);
        if (paired_wpn != 0ULL) {
            res.pair_kind = static_cast<std::int32_t>(InferWeaponIconKind(paired_wpn, 3u, false, nullptr));
        }

        const bool is_consumable_pack =
            (kind == BackpackKind::SupplyPack) ||
            (kind == BackpackKind::C4Pack) ||
            (kind == BackpackKind::AmmoPack_AC_RR_Spear_Airburst) ||
            (kind == BackpackKind::PortableHellbomb) ||
            (type_hash == kHashHeirApparentPack);

        if (is_consumable_pack) {
            if (in.has_backpack_snapshot && in.backpack.deposit_valid && in.backpack.charges_current >= 0) {
                const std::int32_t cur     = std::max<std::int32_t>(0, in.backpack.charges_current);
                const std::int32_t raw_max = (in.backpack.charges_max > 0) ? in.backpack.charges_max : default_max;
                res.ammo_cur = cur;
                res.ammo_max = std::max(raw_max, cur);
                if (cur > 0) {
                    res.verdict  = AmmoVerdict::Usable;
                    res.is_empty = false;
                } else if (res.ammo_max > 0) {
                    res.verdict  = AmmoVerdict::Empty;
                    res.is_empty = true;
                } else {
                    res.verdict  = AmmoVerdict::Unknown;
                    res.is_empty = false;
                }
            } else if (IsC4BackpackHash(type_hash) && in.has_weapon_snapshot && in.weapon.valid &&
                       (in.weapon.rounds_in_mag > 0 || in.weapon.mag_capacity > 0 || in.weapon.max_mags > 0)) {
                // 对齐 src_04_empty.lua:186-189：C4 背包若 Deposit 缺失，回退检查 C4 实例武器弹药记录
                const std::int32_t cur = std::max<std::int32_t>(0, in.weapon.rounds_in_mag);
                const std::int32_t cap = std::max<std::int32_t>(in.weapon.mag_capacity, in.weapon.max_mags);
                res.ammo_cur = cur;
                res.ammo_max = std::max(cap, cur);
                if (cur > 0) {
                    res.verdict  = AmmoVerdict::Usable;
                    res.is_empty = false;
                } else if (res.ammo_max > 0) {
                    res.verdict  = AmmoVerdict::Empty;
                    res.is_empty = true;
                } else {
                    res.verdict  = AmmoVerdict::Unknown;
                    res.is_empty = false;
                }
            } else {
                // 缺遥测保持 AmmoVerdict::Unknown，绝不误判为空红标！
                res.verdict  = AmmoVerdict::Unknown;
                res.is_empty = false;
                res.ammo_cur = -1;
                res.ammo_max = -1;
            }
        } else if (kind == BackpackKind::GuardDog) {
            // 护卫犬：严格三态区分机载武器状态 (Unknown / HasAmmo / Empty)；
            // 激光/电弧护卫犬永为 Unlimited；实弹/毒气/烈焰护卫犬仅当备匣与机载均明确归零才标红 Empty！
            if (known_bp != nullptr && known_bp->default_max_charges == 0) {
                res.verdict      = AmmoVerdict::Unlimited;
                res.is_unlimited = true;
                res.is_empty     = false;
                res.ammo_cur     = -1;
                res.ammo_max     = -1;
                return res;
            }

            const DroneAmmoState eff_drone =
                (in.drone_ammo_state != DroneAmmoState::Unknown)
                    ? in.drone_ammo_state
                    : (in.has_drone_ammo ? DroneAmmoState::HasAmmo : DroneAmmoState::Unknown);

            if (eff_drone == DroneAmmoState::HasAmmo) {
                res.verdict  = AmmoVerdict::Usable;
                res.is_empty = false;
                if (in.has_backpack_snapshot && in.backpack.deposit_valid && in.backpack.charges_current >= 0) {
                    res.ammo_cur = std::max<std::int32_t>(0, in.backpack.charges_current);
                    res.ammo_max = std::max(in.backpack.charges_max, res.ammo_cur);
                }
            } else if (in.has_backpack_snapshot && in.backpack.deposit_valid &&
                       in.backpack.charges_max > 0 && in.backpack.charges_current >= 0) {
                const std::int32_t cur = std::max<std::int32_t>(0, in.backpack.charges_current);
                res.ammo_cur = cur;
                res.ammo_max = std::max(in.backpack.charges_max, cur);
                if (cur > 0) {
                    res.verdict  = AmmoVerdict::Usable;
                    res.is_empty = false;
                } else if (eff_drone == DroneAmmoState::Empty) {
                    res.verdict  = AmmoVerdict::Empty;
                    res.is_empty = true;
                } else {
                    // 备匣为 0 但机载武器遥测缺失/容量未知 -> 保持 Unknown，绝不误报空包红标！
                    res.verdict  = AmmoVerdict::Unknown;
                    res.is_empty = false;
                }
            } else if (default_max > 0 || !in.has_backpack_snapshot || eff_drone == DroneAmmoState::Empty) {
                // 消耗型护卫犬缺失 Deposit 或未知护卫犬缺少有效快照 -> 保持 Unknown，不误标空或无限
                res.verdict  = AmmoVerdict::Unknown;
                res.is_empty = false;
                res.ammo_cur = -1;
                res.ammo_max = -1;
            } else {
                res.verdict      = AmmoVerdict::Unlimited;
                res.is_unlimited = true;
                res.is_empty     = false;
                res.ammo_cur     = -1;
                res.ammo_max     = -1;
            }
        } else {
            // 护盾包/喷气包/悬浮包/传送包/防弹护盾：按冷却或耐久运行，绝不因充能计时或某槽读 0 误标为红色空弹
            res.verdict      = AmmoVerdict::Unlimited;
            res.is_unlimited = true;
            res.is_empty     = false;
            res.ammo_cur     = -1;
            res.ammo_max     = -1;
        }
        return res;
    }

    // 支援武器分支
    const KnownWeaponEntry* kw = FindKnownWeapon(type_hash);
    const WeaponIconKind wpn_icon = (in.has_weapon_snapshot && in.weapon.icon_kind != WeaponIcon_None)
        ? static_cast<WeaponIconKind>(in.weapon.icon_kind)
        : InferWeaponIconKind(type_hash, 3u, in.has_weapon_snapshot && in.weapon.is_heat_weapon, nullptr);

    res.valid     = true;
    res.icon_kind = static_cast<std::int32_t>(wpn_icon);
    res.icon_hash = ResolveCanonicalGearIconHash(type_hash, 0ULL, false, BackpackKind::None);
    if (FindPairedAmmoHash(type_hash) != 0ULL || type_hash == kHashC4Detonator) {
        res.pair_kind = static_cast<std::int32_t>(wpn_icon);
    }

    // 1. 无限弹药 / 近战支援武器（类星体 / 电弧发射器 / 铲子 / 破门锤 / 旗帜 / 配置确认为无备用冰盒热武器）：永不标红空弹
    const bool heat_confirmed_unlimited =
        in.has_weapon_snapshot && in.weapon.valid && in.weapon.is_heat_weapon &&
        in.weapon.max_mags <= 0 && in.heat_cfg_known;
    const bool is_unlimited =
        IsKnownUnlimitedSupportWeapon(type_hash) ||
        (wpn_icon == WeaponIcon_QuasarLaserCannon) ||
        (wpn_icon == WeaponIcon_Melee) ||
        heat_confirmed_unlimited;
    if (is_unlimited) {
        res.verdict      = AmmoVerdict::Unlimited;
        res.is_unlimited = true;
        res.is_empty     = false;
        res.ammo_cur     = -1;
        res.ammo_max     = -1;
        return res;
    }

    // 2. 单发外置弹药包发射筒（GR-8 无后坐力 / RL-77 空爆 / FAF-14 飞矛）：
    //    独立三态直接探针 (Loaded / Empty / Unknown) + 通用快照，绝不把探针读失败误报为空！
    if (IsSingleTubeExternalLauncher(type_hash)) {
        const std::int32_t snap_loaded = (in.has_weapon_snapshot && in.weapon.valid)
            ? (std::max<std::int32_t>(0, in.weapon.rounds_in_mag) +
               std::max<std::int32_t>(0, in.weapon.chambered_round))
            : 0;
        const std::int32_t snap_cap = (in.has_weapon_snapshot && in.weapon.valid)
            ? std::max<std::int32_t>(1, in.weapon.mag_capacity)
            : 1;

        if (snap_loaded > 0 || (in.has_ext_tube_probe && in.ext_tube_loaded)) {
            const std::int32_t cur = std::max<std::int32_t>(1, snap_loaded);
            res.verdict  = AmmoVerdict::Usable;
            res.is_empty = false;
            res.ammo_cur = cur;
            res.ammo_max = std::max(snap_cap, cur);
            return res;
        }
        if (in.has_ext_tube_probe && !in.ext_tube_loaded) {
            res.verdict  = AmmoVerdict::Empty;
            res.is_empty = true;
            res.ammo_cur = 0;
            res.ammo_max = snap_cap;
            return res;
        }
        if (in.has_weapon_snapshot && in.weapon.valid && in.weapon.mag_capacity > 0) {
            res.verdict  = AmmoVerdict::Empty;
            res.is_empty = true;
            res.ammo_cur = 0;
            res.ammo_max = snap_cap;
            return res;
        }
        if (in.has_observed_empty) {
            res.verdict  = in.observed_empty ? AmmoVerdict::Empty : AmmoVerdict::Usable;
            res.is_empty = in.observed_empty;
            res.ammo_cur = in.observed_empty ? 0 : -1;
            res.ammo_max = -1;
            return res;
        }
        res.verdict  = AmmoVerdict::Unknown;
        res.is_empty = false;
        return res;
    }

    if (!in.has_weapon_snapshot || !in.weapon.valid) {
        if (in.has_observed_empty) {
            res.verdict  = in.observed_empty ? AmmoVerdict::Empty : AmmoVerdict::Usable;
            res.is_empty = in.observed_empty;
            res.ammo_cur = in.observed_empty ? 0 : -1;
            res.ammo_max = -1;
        } else {
            res.verdict  = AmmoVerdict::Unknown;
            res.is_empty = false;
        }
        return res;
    }

    const WeaponSlotSnapshot& ws = in.weapon;
    const std::int32_t loaded =
        std::max<std::int32_t>(0, ws.rounds_in_mag) + std::max<std::int32_t>(0, ws.chambered_round);
    const std::int32_t spare = std::max<std::int32_t>(0, ws.spare_mags);

    // 3. 含可替换冰盒的热武器（如 LAS-98 激光大炮）：
    //    只有备用散热片与备弹均归零且当前在膛散热片已烧毁 (heat_overheated) 才为空；当前散热片未烧毁时仍可继续射击冷却！
    if (ws.is_heat_weapon) {
        const std::int32_t sinks = std::max<std::int32_t>(0, ws.heatsinks_left);
        if (ws.max_mags > 0) {
            res.ammo_cur = sinks;
            res.ammo_max = std::max(ws.max_mags, sinks);
            if (sinks > 0 || spare > 0) {
                res.verdict  = AmmoVerdict::Usable;
                res.is_empty = false;
            } else if (in.heat_overheated) {
                res.verdict  = AmmoVerdict::Empty;
                res.is_empty = true;
            } else {
                // 0 备用散热片但当前装枪散热片未过热烧毁 -> 仍可使用
                res.verdict  = AmmoVerdict::Usable;
                res.is_empty = false;
            }
        } else {
            res.verdict  = AmmoVerdict::Unknown;
            res.is_empty = false;
            res.ammo_cur = -1;
            res.ammo_max = -1;
        }
        return res;
    }

    // 4. 外部弹链直供武器（M-1000 / B/FLAM-80 / GL-28 / 继任者 / C4 引爆器）：
    //    同时纳入 chambered_round 与 spare_mags，任一来源 > 0 即判 Usable
    if (kw != nullptr && kw->direct_belt_feed) {
        const std::int32_t cur_belt = (type_hash == kHashC4Detonator) ? loaded : (loaded + spare);
        const std::int32_t cap_belt = std::max(ws.mag_capacity, ws.max_mags);
        if (cur_belt > 0) {
            res.verdict  = AmmoVerdict::Usable;
            res.is_empty = false;
            res.ammo_cur = cur_belt;
            res.ammo_max = (cap_belt > 0) ? std::max(cap_belt, cur_belt) : cur_belt;
        } else if (cap_belt > 0) {
            res.verdict  = AmmoVerdict::Empty;
            res.is_empty = true;
            res.ammo_cur = 0;
            res.ammo_max = cap_belt;
        } else if (in.has_observed_empty) {
            res.verdict  = in.observed_empty ? AmmoVerdict::Empty : AmmoVerdict::Usable;
            res.is_empty = in.observed_empty;
            res.ammo_cur = in.observed_empty ? 0 : -1;
            res.ammo_max = -1;
        } else {
            res.verdict  = AmmoVerdict::Unknown;
            res.is_empty = false;
        }
        return res;
    }

    // 5. WeaponRounds 弹仓型武器（EAT-17 / 突击兵 / 磁轨炮 / AC-8 机炮 / 双管猎枪 / 缓和使者 / 矛枪 / MS-11）：
    //    先接受任一可信正弹量（含副管 has_extra_rounds_loaded）；
    //    零弹认证必须满足 rounds_telemetry_complete==true（主/副弹仓、选择位、备弹与膛内全部合法），否则保持 Unknown！
    if (in.used_weapon_rounds) {
        const std::int32_t total_cur = loaded + spare;
        const std::int32_t total_cap =
            std::max<std::int32_t>(0, ws.mag_capacity) + std::max<std::int32_t>(0, ws.max_mags);
        if (total_cur > 0 || in.has_extra_rounds_loaded) {
            const std::int32_t cur = std::max<std::int32_t>(1, total_cur);
            res.verdict  = AmmoVerdict::Usable;
            res.is_empty = false;
            res.ammo_cur = cur;
            res.ammo_max = (total_cap > 0) ? std::max(total_cap, cur) : cur;
        } else if (!in.rounds_telemetry_complete) {
            res.verdict  = AmmoVerdict::Unknown;
            res.is_empty = false;
            res.ammo_cur = -1;
            res.ammo_max = -1;
        } else if (total_cap > 0) {
            res.verdict  = AmmoVerdict::Empty;
            res.is_empty = true;
            res.ammo_cur = 0;
            res.ammo_max = total_cap;
        } else if (in.has_observed_empty) {
            res.verdict  = in.observed_empty ? AmmoVerdict::Empty : AmmoVerdict::Usable;
            res.is_empty = in.observed_empty;
            res.ammo_cur = in.observed_empty ? 0 : -1;
            res.ammo_max = -1;
        } else {
            res.verdict  = AmmoVerdict::Unknown;
            res.is_empty = false;
        }
        return res;
    }

    // 6. 标准 WeaponMagazine 弹匣型武器（MG-43 / 盟友 / 重机枪 / APW-1 / AMW-20 尖峰 / 喷火器 / 灭菌器 / GL-21 / GL-15 / WASP / 纪元）：
    //    修复旧版 mag_capacity==0 && max_mags>0 时忽略 loaded 导致有弹枪被误判空的 Bug！
    if (loaded > 0 || spare > 0) {
        res.verdict  = AmmoVerdict::Usable;
        res.is_empty = false;
        if (ws.mag_capacity > 0) {
            const std::int32_t cap = ws.mag_capacity;
            res.ammo_cur = loaded + spare * cap;
            res.ammo_max = std::max(cap + std::max<std::int32_t>(0, ws.max_mags) * cap, res.ammo_cur);
        } else if (ws.max_mags > 0 && spare > 0) {
            res.ammo_cur = spare;
            res.ammo_max = std::max(ws.max_mags, spare);
        } else {
            res.ammo_cur = loaded + spare;
            res.ammo_max = std::max(res.ammo_cur, std::max(ws.mag_capacity, ws.max_mags));
        }
    } else if (ws.mag_capacity > 0) {
        const std::int32_t cap = ws.mag_capacity;
        res.verdict  = AmmoVerdict::Empty;
        res.is_empty = true;
        res.ammo_cur = 0;
        res.ammo_max = cap + std::max<std::int32_t>(0, ws.max_mags) * cap;
    } else if (ws.max_mags > 0) {
        res.verdict  = AmmoVerdict::Empty;
        res.is_empty = true;
        res.ammo_cur = 0;
        res.ammo_max = ws.max_mags;
    } else if (in.has_observed_empty) {
        res.verdict  = in.observed_empty ? AmmoVerdict::Empty : AmmoVerdict::Usable;
        res.is_empty = in.observed_empty;
        res.ammo_cur = in.observed_empty ? 0 : -1;
        res.ammo_max = -1;
    } else {
        res.verdict  = AmmoVerdict::Unknown;
        res.is_empty = false;
    }
    return res;
}

void EquipmentReader::UpdateGearOwnershipHistory(const WorldHudFrameSnapshot& snapshot) noexcept {
    if (!IsGameDllBuildVerified()) {
        return;
    }
    if (snapshot.phase == GamePhase::Unknown || snapshot.phase == GamePhase::Loading) {
        ClearDroppedGearHistory();
        return;
    }

    std::uintptr_t entity_root = 0u;
    if (!SafeReadGameGlobalPtr(offsets::kRvaEntitySystemRootPtr, entity_root)) {
        return;
    }
    const RuntimeSentinels sentinels = ReadRuntimeSentinels();
    const std::uint64_t    now_ms    = ::GetTickCount64();

    CarriedIdSet  carried{};
    SquadOwnerMap owners{};
    ::AcquireSRWLockExclusive(&g_gear_history_lock);
    RefreshGearHistoryLocked(snapshot, entity_root, sentinels, now_ms, carried, owners);
    ::ReleaseSRWLockExclusive(&g_gear_history_lock);
}

std::int32_t EquipmentReader::ScanDroppedGear(
    WorldHudFrameSnapshot& io_snapshot,
    const DroppedGearScanOptions& opts) noexcept {
    // 离线单测或未命中真实 game.dll 版本锁时绝不覆盖合成快照，保持旧单测 100% 兼容
    if (!IsGameDllBuildVerified()) {
        return 0;
    }

    if (io_snapshot.phase == GamePhase::Unknown || io_snapshot.phase == GamePhase::Loading) {
        ClearDroppedGearHistory();
        io_snapshot.empty_weapon_count           = 0;
        io_snapshot.empty_gear_scanned_by_reader = false;
        return 0;
    }

    std::uintptr_t entity_root = 0u;
    if (!SafeReadGameGlobalPtr(offsets::kRvaEntitySystemRootPtr, entity_root)) {
        return 0;
    }

    // 定位本地玩家世界坐标（支持 camera_pos 回退，防单帧坐标抖动）
    const SquadMemberSnapshot* local_member = nullptr;
    for (std::size_t i = 0u; i < kMaxSquadMembers; ++i) {
        if (io_snapshot.squad[i].valid && io_snapshot.squad[i].is_local) {
            local_member = &io_snapshot.squad[i];
            break;
        }
    }

    auto is_bounded_world_pos = [](const float p[3]) noexcept -> bool {
        return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]) &&
               std::fabs(p[0]) <= 1.0e6f && std::fabs(p[1]) <= 1.0e6f && std::fabs(p[2]) <= 1.0e6f;
    };

    float lx = 0.0f, ly = 0.0f, lz = 0.0f;
    bool  local_pos_valid = false;
    if (local_member != nullptr && local_member->world_pos_valid &&
        is_bounded_world_pos(local_member->world_pos)) {
        lx              = local_member->world_pos[0];
        ly              = local_member->world_pos[1];
        lz              = local_member->world_pos[2];
        local_pos_valid = true;
    } else if (io_snapshot.view_proj_valid &&
               is_bounded_world_pos(io_snapshot.camera_pos)) {
        lx              = io_snapshot.camera_pos[0];
        ly              = io_snapshot.camera_pos[1];
        lz              = io_snapshot.camera_pos[2];
        local_pos_valid = true;
    }

    const RuntimeSentinels sentinels     = ReadRuntimeSentinels();
    const std::uint64_t    now_ms        = ::GetTickCount64();
    const float            max_3d_dist   = std::clamp(opts.max_distance_m, 10.0f, 300.0f);
    const float            minimap_limit = std::clamp(opts.minimap_max_distance_m, 10.0f, 150.0f);

    CarriedIdSet  carried{};
    SquadOwnerMap owners{};

    // 复用持久扫描缓冲（稳态 0 heap allocs，上限保护防止无限膨胀）
    constexpr std::size_t kHardCandidateLimit = 2048u;
    ScopedScanScratchLock scratch_guard{};
    auto& raw_candidates    = g_scan_scratch.raw_candidates;
    auto& attached_ids      = g_scan_scratch.attached_ids;
    auto& seen_in_equip_ids = g_scan_scratch.seen_in_equip_ids;
    auto& evaluated         = g_scan_scratch.evaluated;
    auto mark_attached = [&](std::uint32_t eid) {
        attached_ids.push_back(eid);
    };
    auto is_attached = [&](std::uint32_t eid) noexcept -> bool {
        return std::binary_search(attached_ids.begin(), attached_ids.end(), eid);
    };
    auto already_in_raw = [&](std::uint32_t eid, std::uint64_t thash) noexcept -> bool {
        for (const auto& c : raw_candidates) {
            if (c.entity_id == eid && (c.type_hash == thash || thash == 0ULL)) {
                return true;
            }
        }
        return false;
    };

    DroppedGearDiagnostics diag{};

    ::AcquireSRWLockExclusive(&g_gear_history_lock);

    // 先重置本轮挂载态（持有中条目标记为 Attached，其余置 Unknown 等待本轮枚举核实）
    for (auto& e : g_gear_history) {
        if (e.used) {
            e.attach_state = AttachmentState::Unknown;
        }
    }

    // 1. 更新全队槽位归属、配对与本机支援武器备弹观测
    RefreshGearHistoryLocked(io_snapshot, entity_root, sentinels, now_ms, carried, owners);

    // 2. 枚举 EquipmentComponent (*0x02CE1F88) 全部挂载与掉落装备（按 32 槽块预读 heads/rows，失败单条降级）
    bool equip_mgr_ok     = false;
    bool equip_enum_clean = false;
    std::uintptr_t equip_mgr = 0u;
    if (SafeReadGameGlobalPtr(offsets::kRvaEquipmentComponentPtr, equip_mgr)) {
        std::uint32_t  count     = 0u;
        std::uintptr_t heads_ptr = 0u;
        std::uintptr_t rows_ptr  = 0u;
        if (SafeRead(equip_mgr + offsets::equipment::kEquip_CountOff, count)) {
            if (count == 0u) {
                equip_mgr_ok     = true;
                equip_enum_clean = true;
            } else if (SafeReadPtr(equip_mgr + offsets::equipment::kEquip_HeadsPtrOff, heads_ptr) &&
                       SafeReadPtr(equip_mgr + offsets::equipment::kEquip_RowsPtrOff, rows_ptr)) {
                equip_mgr_ok = true;
                bool any_head_fail = (count > kMaxEquipEnumCount);
                const std::uint32_t bounded_count = std::min(count, kMaxEquipEnumCount);

                static_assert(
                    offsets::equipment::kEquip_RowStride == 48u,
                    "EquipmentComponent row stride must be 48B");
                static_assert(
                    offsets::equipment::kEquip_RowOwnerOff + sizeof(std::uint32_t) <=
                        offsets::equipment::kEquip_RowStride &&
                    offsets::equipment::kEquip_RowSlotOff + sizeof(std::uint32_t) <=
                        offsets::equipment::kEquip_RowStride,
                    "EquipmentComponent row field offsets must fit within row stride");

                constexpr std::uint32_t kEquipChunkSlots = 32u;
                std::uintptr_t heads_chunk[kEquipChunkSlots]{};
                std::uint8_t   rows_chunk[kEquipChunkSlots * offsets::equipment::kEquip_RowStride]{};

                for (std::uint32_t chunk_base = 0u; chunk_base < bounded_count; chunk_base += kEquipChunkSlots) {
                    const std::uint32_t chunk_n = std::min(kEquipChunkSlots, bounded_count - chunk_base);
                    const bool heads_chunk_ok = SafeReadMemory(
                        heads_ptr + static_cast<std::uintptr_t>(chunk_base) * sizeof(std::uintptr_t),
                        heads_chunk,
                        static_cast<std::size_t>(chunk_n) * sizeof(std::uintptr_t));
                    const bool rows_chunk_ok = SafeReadMemory(
                        rows_ptr + static_cast<std::uintptr_t>(chunk_base) * offsets::equipment::kEquip_RowStride,
                        rows_chunk,
                        static_cast<std::size_t>(chunk_n) * offsets::equipment::kEquip_RowStride);

                    for (std::uint32_t c = 0u; c < chunk_n; ++c) {
                        const std::uint32_t idx = chunk_base + c;
                        std::uintptr_t desc_ptr = 0u;
                        if (heads_chunk_ok) {
                            desc_ptr = heads_chunk[c];
                            if (!IsCanonicalUserAddress(desc_ptr)) {
                                any_head_fail = true;
                                continue;
                            }
                        } else if (!SafeReadPtr(
                                       heads_ptr + static_cast<std::uintptr_t>(idx) * sizeof(std::uintptr_t),
                                       desc_ptr)) {
                            any_head_fail = true;
                            continue;
                        }
                        RawEntityDescriptor24 desc{};
                        if (!SafeRead(desc_ptr, desc)) {
                            any_head_fail = true;
                            continue;
                        }
                        if (!IsValidEntityId(desc.entity_id, sentinels) || desc.type_hash == 0ULL) {
                            continue;
                        }

                        // 只要实体在 EquipmentComponent 中出现，即登记为 seen；若挂载行读取失败则保持 Unknown，严禁走历史回退！
                        seen_in_equip_ids.push_back(desc.entity_id);

                        std::uint32_t owner_eid   = 0u;
                        std::uint32_t attach_slot = 0u;
                        if (rows_chunk_ok) {
                            const std::uint8_t* row_bytes =
                                rows_chunk + static_cast<std::size_t>(c) * offsets::equipment::kEquip_RowStride;
                            std::memcpy(&owner_eid, row_bytes + offsets::equipment::kEquip_RowOwnerOff, sizeof(owner_eid));
                            std::memcpy(&attach_slot, row_bytes + offsets::equipment::kEquip_RowSlotOff, sizeof(attach_slot));
                        } else {
                            const std::uintptr_t row_addr =
                                rows_ptr + static_cast<std::uintptr_t>(idx) * offsets::equipment::kEquip_RowStride;
                            if (!SafeRead(row_addr + offsets::equipment::kEquip_RowOwnerOff, owner_eid) ||
                                !SafeRead(row_addr + offsets::equipment::kEquip_RowSlotOff, attach_slot)) {
                                if (TrackedGearHistoryEntry* failed_tracked = FindGearHistoryLocked(desc.entity_id)) {
                                    failed_tracked->attach_state = AttachmentState::Unknown;
                                }
                                continue;
                            }
                        }

                    const bool is_owned_now = IsValidEntityId(owner_eid, sentinels);
                    if (is_owned_now) {
                        mark_attached(desc.entity_id);
                    }

                    const SquadOwnerMap::Entry* holder = is_owned_now ? owners.FindByAvatar(owner_eid) : nullptr;
                    const bool known_bp     = (FindKnownBackpack(desc.type_hash) != nullptr) || IsC4BackpackHash(desc.type_hash);
                    const bool known_wpn    = IsKnownSupportWeaponHash(desc.type_hash);
                    const bool is_bp_slot   = (attach_slot == offsets::equipment::kEquip_AttachSlotBackpack);

                    TrackedGearHistoryEntry* tracked = FindGearHistoryLocked(desc.entity_id);
                    if (tracked != nullptr) {
                        const bool type_mismatch =
                            (tracked->type_hash != 0ULL && tracked->type_hash != desc.type_hash);
                        const bool unit_mismatch =
                            (IsValidGearUnitRef(desc.unit_ref) && IsValidGearUnitRef(tracked->last_unit_ref) &&
                             tracked->last_unit_ref != desc.unit_ref);
                        if (type_mismatch || unit_mismatch) {
                            *tracked = TrackedGearHistoryEntry{};
                            tracked  = nullptr;
                        }
                    }

                    // 当玩家身上挂载已知支援武器/背包/槽位6新式弹药包时，补记归属与角色；
                    // 对未知槽 6 对象必须实测 TryReadEquipmentType 成功且非搬运物，绝不因读取失败返回 0 误判为背包！
                    if (holder != nullptr) {
                        bool verified_unknown_bp = false;
                        if (is_bp_slot && !known_bp && !(tracked != nullptr && tracked->role == TrackedGearRole::Backpack)) {
                            std::uint32_t eq_type = 0u;
                            verified_unknown_bp =
                                TryReadEquipmentType(desc.entity_id, desc.type_hash, entity_root, eq_type) &&
                                eq_type != 0u &&
                                eq_type != kEquipType_Carryable;
                        }
                        if (is_bp_slot &&
                            (known_bp || (tracked != nullptr && tracked->role == TrackedGearRole::Backpack) || verified_unknown_bp)) {
                            tracked = FindOrAllocGearHistoryLocked(desc.entity_id, desc.type_hash, desc.unit_ref, now_ms);
                            if (tracked != nullptr) {
                                if (tracked->owner_peer_id != 0ULL &&
                                    (tracked->owner_peer_id != holder->peer_id || tracked->owner_is_local != holder->is_local)) {
                                    ClearObservedAmmo(*tracked);
                                    tracked->paired_weapon_id   = 0u;
                                    tracked->paired_weapon_hash = 0ULL;
                                }
                                tracked->owner_peer_id  = holder->peer_id;
                                tracked->owner_is_local = holder->is_local;
                                tracked->role           = TrackedGearRole::Backpack;
                                tracked->attach_state   = AttachmentState::Attached;
                                if (IsValidGearUnitRef(desc.unit_ref)) {
                                    tracked->last_unit_ref = desc.unit_ref;
                                }
                                if (IsC4BackpackHash(desc.type_hash)) {
                                    tracked->is_c4_pack = true;
                                }
                            }
                        } else if (known_wpn &&
                                   !(tracked != nullptr &&
                                     (tracked->role == TrackedGearRole::Primary || tracked->role == TrackedGearRole::Secondary))) {
                            tracked = FindOrAllocGearHistoryLocked(desc.entity_id, desc.type_hash, desc.unit_ref, now_ms);
                            if (tracked != nullptr) {
                                if (tracked->owner_peer_id != 0ULL &&
                                    (tracked->owner_peer_id != holder->peer_id || tracked->owner_is_local != holder->is_local)) {
                                    ClearObservedAmmo(*tracked);
                                    tracked->paired_backpack_id = 0u;
                                }
                                tracked->owner_peer_id  = holder->peer_id;
                                tracked->owner_is_local = holder->is_local;
                                tracked->role           = TrackedGearRole::Support;
                                tracked->attach_state   = AttachmentState::Attached;
                                if (IsValidGearUnitRef(desc.unit_ref)) {
                                    tracked->last_unit_ref = desc.unit_ref;
                                }
                            }
                        }
                        continue;
                    }

                    if (is_owned_now || carried.Contains(desc.entity_id)) {
                        if (tracked != nullptr) {
                            tracked->attach_state = AttachmentState::Attached;
                        }
                        continue;
                    }

                    if (tracked == nullptr) {
                        if (known_bp || known_wpn) {
                            ++diag.unknown_owner_count;
                        }
                        continue;
                    }

                    tracked->attach_state = AttachmentState::Dropped;

                    if (tracked->role == TrackedGearRole::Primary || tracked->role == TrackedGearRole::Secondary) {
                        ++diag.excluded_primary_secondary;
                        continue;
                    }

                    if (tracked->owner_peer_id == 0ULL && !tracked->owner_is_local) {
                        ++diag.unknown_owner_count;
                        continue;
                    }

                    if (IsValidGearUnitRef(desc.unit_ref)) {
                        tracked->last_unit_ref = desc.unit_ref;
                    }
                    tracked->miss_count = 0u;
                    const bool obs_fresh =
                        IsObservedAmmoFreshForInstance(*tracked, desc.type_hash, desc.unit_ref, now_ms);
                    if (!obs_fresh && tracked->has_observed_ammo) {
                        ClearObservedAmmo(*tracked);
                    }
                    if (!already_in_raw(desc.entity_id, desc.type_hash) && raw_candidates.size() < kHardCandidateLimit) {
                        DroppedCandidate cand{};
                        cand.entity_id          = desc.entity_id;
                        cand.unit_ref           = desc.unit_ref;
                        cand.linked_pack_id     = tracked->paired_backpack_id;
                        cand.type_hash          = desc.type_hash;
                        cand.paired_weapon_hash = tracked->paired_weapon_hash;
                        cand.is_backpack        = (tracked->role == TrackedGearRole::Backpack) || known_bp;
                        cand.owner_is_local     = tracked->owner_is_local;
                        cand.has_observed_empty = obs_fresh;
                        cand.observed_empty     = obs_fresh ? tracked->observed_empty : false;
                        raw_candidates.push_back(cand);
                    }
                    }
                }
                equip_enum_clean = !any_head_fail;
            }
        }
    }

    std::sort(attached_ids.begin(), attached_ids.end());
    std::sort(seen_in_equip_ids.begin(), seen_in_equip_ids.end());

    // 仅当 EquipmentComponent 本轮完整无损遍历时，才把未出现在 EquipmentComponent 且非持有中的历史记录标记为 NotInEquipMgr；
    // 任何挂载行读取失败或遍历受损条目都保持 AttachmentState::Unknown，绝不走历史回退误报掉落！
    if (equip_mgr_ok && equip_enum_clean) {
        for (auto& e : g_gear_history) {
            if (!e.used || e.attach_state != AttachmentState::Unknown) {
                continue;
            }
            if (carried.Contains(e.entity_id) ||
                is_attached(e.entity_id) ||
                std::binary_search(seen_in_equip_ids.begin(), seen_in_equip_ids.end(), e.entity_id)) {
                continue;
            }
            e.attach_state = AttachmentState::NotInEquipMgr;
        }
    }

    // 3. 历史回退扫描：仅捕获已确认未进入 EquipmentComponent (NotInEquipMgr) 的掉落 C4 背包 / 支援武器与背包
    //    AttachmentState::Unknown（挂载行读失败或表损坏）严格禁止落入回退路径！
    for (auto& e : g_gear_history) {
        if (!e.used) {
            continue;
        }
        ++diag.tracked_history_count;
        if (e.role != TrackedGearRole::Support && e.role != TrackedGearRole::Backpack) {
            continue;
        }
        if (e.attach_state != AttachmentState::NotInEquipMgr ||
            carried.Contains(e.entity_id) ||
            is_attached(e.entity_id) ||
            already_in_raw(e.entity_id, e.type_hash)) {
            continue;
        }
        RawEntityDescriptor24 desc{};
        const bool desc_ok = ResolveEntityDescriptor(entity_root, e.entity_id, desc);
        if (!desc_ok) {
            if (++e.miss_count >= kMaxHistoryMissCount) {
                e = TrackedGearHistoryEntry{};
            }
            continue;
        }
        if ((e.type_hash != 0ULL && desc.type_hash != e.type_hash) || desc.type_hash == 0ULL) {
            e = TrackedGearHistoryEntry{};
            continue;
        }
        if (!IsValidGearUnitRef(desc.unit_ref)) {
            if (++e.miss_count >= kMaxHistoryMissCount) {
                e = TrackedGearHistoryEntry{};
            }
            continue;
        }
        if (IsValidGearUnitRef(e.last_unit_ref) && desc.unit_ref != e.last_unit_ref) {
            // 同实体 ID + 同类型哈希但 unit_ref 变更 -> 实例已替换，立即作废旧历史与旧观测！
            e = TrackedGearHistoryEntry{};
            continue;
        }
        e.miss_count    = 0u;
        e.last_unit_ref = desc.unit_ref;
        const bool obs_fresh =
            IsObservedAmmoFreshForInstance(e, desc.type_hash, desc.unit_ref, now_ms);
        if (!obs_fresh && e.has_observed_ammo) {
            ClearObservedAmmo(e);
        }
        if (raw_candidates.size() < kHardCandidateLimit) {
            DroppedCandidate cand{};
            cand.entity_id          = e.entity_id;
            cand.unit_ref           = desc.unit_ref;
            cand.linked_pack_id     = e.paired_backpack_id;
            cand.type_hash          = desc.type_hash;
            cand.paired_weapon_hash = e.paired_weapon_hash;
            cand.is_backpack        = (e.role == TrackedGearRole::Backpack);
            cand.owner_is_local     = e.owner_is_local;
            cand.has_observed_empty = obs_fresh;
            cand.observed_empty     = obs_fresh ? e.observed_empty : false;
            raw_candidates.push_back(cand);
        }
    }

    // 4. 渐进式垃圾回收（每次最多抽检 8 条非持有记录，连续失联或类型/实例变更才释放）
    for (std::uint32_t gc_step = 0u; gc_step < kMaxGcChecksPerScan; ++gc_step) {
        const std::size_t slot_idx = g_gear_gc_cursor % kMaxGearHistoryEntries;
        ++g_gear_gc_cursor;
        TrackedGearHistoryEntry& e = g_gear_history[slot_idx];
        if (!e.used || carried.Contains(e.entity_id) || e.attach_state == AttachmentState::Attached) {
            continue;
        }
        RawEntityDescriptor24 desc{};
        if (!ResolveEntityDescriptor(entity_root, e.entity_id, desc)) {
            if (++e.miss_count >= kMaxHistoryMissCount) {
                e = TrackedGearHistoryEntry{};
            }
        } else if ((e.type_hash != 0ULL && desc.type_hash != e.type_hash) ||
                   (IsValidGearUnitRef(e.last_unit_ref) && IsValidGearUnitRef(desc.unit_ref) &&
                    desc.unit_ref != e.last_unit_ref)) {
            e = TrackedGearHistoryEntry{};
        } else {
            e.miss_count = 0u;
        }
    }

    ::ReleaseSRWLockExclusive(&g_gear_history_lock);

    // 5. 在无锁态对全部候选执行实例复核、3D/2D 平面分离距离裁剪、精准 4 态评估与确定性排序
    //    evaluated 已由 ScopedScanScratchLock 复用持久缓冲并清空，稳态 0 heap allocs
    for (const DroppedCandidate& cand : raw_candidates) {
        // 快速归属门控
        if (cand.owner_is_local && !opts.own_empty && !opts.show_all_own_gear) {
            continue;
        }
        if (!cand.owner_is_local && !opts.team_empty) {
            continue;
        }

        // 排除手提任务物品 (SSSD / SEAF 炮弹 / 幼虫罐, equipment_type == 0x19)
        if (cand.is_backpack &&
            FindKnownBackpack(cand.type_hash) == nullptr &&
            !IsC4BackpackHash(cand.type_hash)) {
            std::uint32_t eq_type = 0u;
            if (TryReadEquipmentType(cand.entity_id, cand.type_hash, entity_root, eq_type) &&
                eq_type == kEquipType_Carryable) {
                continue;
            }
        }

        // 无锁读取前再复核一次实体描述符，防止解锁瞬间实体被销毁或复用到不同类型/不同实例 (unit_ref)
        RawEntityDescriptor24 live_desc{};
        std::uint32_t live_unit_ref = cand.unit_ref;
        if (ResolveEntityDescriptor(entity_root, cand.entity_id, live_desc)) {
            if (live_desc.type_hash != cand.type_hash) {
                continue;
            }
            if (IsValidGearUnitRef(live_desc.unit_ref)) {
                if (IsValidGearUnitRef(cand.unit_ref) && live_desc.unit_ref != cand.unit_ref) {
                    continue;
                }
                live_unit_ref = live_desc.unit_ref;
            }
        }

        // 解析 3D 世界坐标：移除 |x|+|y|+|z| < 0.01f 误杀（地图原点附近也是合法坐标！）
        float wpos[3]{};
        if (!SquadReader::ResolveUnitWorldPosition(live_unit_ref, wpos) ||
            !is_bounded_world_pos(wpos)) {
            continue;
        }

        if (!local_pos_valid) {
            continue;
        }
        const double dx_d      = static_cast<double>(wpos[0]) - static_cast<double>(lx);
        const double dy_d      = static_cast<double>(wpos[1]) - static_cast<double>(ly);
        const double dz_d      = static_cast<double>(wpos[2]) - static_cast<double>(lz);
        const double dist_2d_d = std::hypot(dx_d, dy_d);
        const double dist_3d_d = std::sqrt(dx_d * dx_d + dy_d * dy_d + dz_d * dz_d);
        if (!std::isfinite(dist_3d_d) || !std::isfinite(dist_2d_d) || dist_3d_d < 0.0 || dist_2d_d < 0.0) {
            continue;
        }
        const float dist_3d = static_cast<float>(dist_3d_d);
        const float dist_2d = static_cast<float>(dist_2d_d);
        // 分离 3D 距离与小地图 2D 平面距离门槛，防止高度差导致地图漏项
        if (dist_3d > max_3d_dist && dist_2d > minimap_limit) {
            continue;
        }

        GearEvalInput eval_in{};
        eval_in.type_hash          = cand.type_hash;
        eval_in.paired_weapon_hash = cand.paired_weapon_hash;
        eval_in.is_backpack        = cand.is_backpack;
        eval_in.has_observed_empty = cand.has_observed_empty;
        eval_in.observed_empty     = cand.observed_empty;

        char item_name[48]{};

        if (cand.is_backpack) {
            // 同一背包候选仅读取一次 Deposit，避免配对信息和弹量跨帧撕裂
            std::uint64_t dep_hash = cand.type_hash;
            const DepositReadout dep = ReadDepositState(cand.entity_id, dep_hash, entity_root);
            if (dep.row_present && dep.assisted_reload_weapon_hash != 0ULL && eval_in.paired_weapon_hash == 0ULL) {
                eval_in.paired_weapon_hash = dep.assisted_reload_weapon_hash;
            }
            DroneAmmoState drone_state = DroneAmmoState::Unknown;
            if (ReadBackpackEntityInternal(cand.entity_id, eval_in.backpack, &dep, &drone_state) &&
                eval_in.backpack.valid) {
                eval_in.has_backpack_snapshot = true;
                eval_in.drone_ammo_state      = drone_state;
                eval_in.has_drone_ammo        = (drone_state == DroneAmmoState::HasAmmo);
                CopyUtf8Truncated(item_name, eval_in.backpack.name_zh);
            }
            if (IsC4BackpackHash(cand.type_hash) && (!eval_in.has_backpack_snapshot || !eval_in.backpack.deposit_valid)) {
                bool dummy_fb = false;
                WeaponExtraTelemetry c4_extra{};
                if (ReadWeaponEntityInternal(cand.entity_id, 0u, 3u, eval_in.weapon, dummy_fb, &c4_extra) &&
                    eval_in.weapon.valid && c4_extra.has_valid_ammo_telemetry) {
                    eval_in.has_weapon_snapshot       = true;
                    eval_in.used_weapon_rounds        = c4_extra.used_rounds;
                    eval_in.has_extra_rounds_loaded   = c4_extra.has_extra_rounds_loaded;
                    eval_in.rounds_telemetry_complete = !c4_extra.used_rounds || c4_extra.all_rounds_tubes_valid;
                }
            }
        } else {
            const KnownWeaponEntry* kw = FindKnownWeapon(cand.type_hash);
            // 仅对外部弹链直供武器 / C4 引爆器传入配对背包；单发筒 (GR-8/RL-77/FAF-14) 与 AC-8/AMW-20 独立判武器本体弹量
            const std::uint32_t query_pack_eid =
                (kw != nullptr && kw->direct_belt_feed) ? cand.linked_pack_id : 0u;
            bool dummy_fb = false;
            WeaponExtraTelemetry wpn_extra{};
            const bool wpn_ok =
                ReadWeaponEntityInternal(cand.entity_id, query_pack_eid, 3u, eval_in.weapon, dummy_fb, &wpn_extra) &&
                eval_in.weapon.valid;
            if (wpn_ok) {
                CopyUtf8Truncated(item_name, eval_in.weapon.name_zh);
                eval_in.used_weapon_rounds        = wpn_extra.used_rounds;
                eval_in.has_extra_rounds_loaded   = wpn_extra.has_extra_rounds_loaded;
                eval_in.rounds_telemetry_complete = !wpn_extra.used_rounds || wpn_extra.all_rounds_tubes_valid;
                eval_in.heat_overheated           = wpn_extra.heat_overheated;
                eval_in.heat_cfg_known            = wpn_extra.heat_cfg_known;
                if (wpn_extra.has_valid_ammo_telemetry ||
                    (wpn_extra.used_rounds && !wpn_extra.all_rounds_tubes_valid)) {
                    // WeaponRounds 读出非法副弹仓时保留 has_weapon_snapshot + rounds_telemetry_complete=false，
                    // 确保 EvaluateDroppedGearState 明确判 Unknown 而不回退旧 observed_empty！
                    eval_in.has_weapon_snapshot = true;
                }
            }
            // 对齐 src_04_empty.lua:208-214：GR-8/RL-77/FAF-14 外置弹匣筒始终独立运行三态膛内探针（不依赖通用快照成功）
            if (IsSingleTubeExternalLauncher(cand.type_hash)) {
                const ExternalTubeState probe = ProbeExternalMagazineLoadedDirect(cand.entity_id, sentinels);
                if (probe != ExternalTubeState::Unknown) {
                    eval_in.has_ext_tube_probe = true;
                    eval_in.ext_tube_loaded    = (probe == ExternalTubeState::Loaded);
                }
            }
        }

        const GearEvalResult eval = EvaluateDroppedGearState(eval_in);
        if (!eval.valid) {
            ++diag.unreadable_ammo_count;
            continue;
        }
        if (eval.verdict == AmmoVerdict::Unknown) {
            ++diag.unreadable_ammo_count;
        }

        // 最终显隐策略门控：
        //   - 队友装备：仅显示已确认耗尽的空弹/空包 (opts.team_empty && eval.verdict == AmmoVerdict::Empty)
        //   - 本人装备：空弹需 own_empty || show_all_own_gear；有弹/可用/无限/未知需 show_all_own_gear
        const bool is_teammate = !cand.owner_is_local;
        if (is_teammate) {
            if (!opts.team_empty || eval.verdict != AmmoVerdict::Empty) {
                continue;
            }
        } else {
            if (eval.is_empty) {
                if (!opts.own_empty && !opts.show_all_own_gear) {
                    continue;
                }
            } else {
                if (!opts.show_all_own_gear) {
                    continue;
                }
            }
        }

        const bool eligible_for_minimap =
            eval.is_empty && (dist_2d <= minimap_limit) && (is_teammate ? opts.team_empty : opts.own_empty);
        if (dist_3d > max_3d_dist && !eligible_for_minimap) {
            continue;
        }

        if (item_name[0] == '\0') {
            const char* zh = LookupItemNameZh(cand.type_hash);
            if (zh == nullptr && eval.icon_hash != 0ULL && eval.icon_hash != cand.type_hash) {
                zh = LookupItemNameZh(eval.icon_hash);
            }
            CopyUtf8Truncated(
                item_name,
                (zh != nullptr) ? zh : (cand.is_backpack ? "支援背包" : "支援武器"));
        }

        // 实时解析地面掉落装备的 64 位原生 HUD 图标哈希（背包走 Spottable+0x38 优先，武器走 EncyclopediaEntry+0x30 优先）
        std::uint64_t native_icon_hash = 0ULL;
        if (cand.is_backpack) {
            native_icon_hash = eval_in.backpack.icon_hash;
            if (native_icon_hash == 0ULL && cand.type_hash != 0ULL) {
                native_icon_hash = ResolveBackpackNativeIconHash(entity_root, cand.type_hash);
            }
        } else {
            native_icon_hash = eval_in.weapon.icon_hash;
            if (native_icon_hash == 0ULL && cand.type_hash != 0ULL) {
                native_icon_hash = ResolveWeaponNativeIconHash(entity_root, cand.type_hash);
            }
        }

        EmptySupportWeaponItem item{};
        item.unit_ref     = PackSquadUnitHandle(cand.entity_id, live_unit_ref);
        item.item_hash    = (eval.icon_hash != 0ULL) ? eval.icon_hash : cand.type_hash;
        item.icon_hash    = native_icon_hash;
        item.world_pos[0] = wpos[0];
        item.world_pos[1] = wpos[1];
        item.world_pos[2] = wpos[2];
        item.distance_m   = dist_3d;
        if constexpr (requires { item.minimap_dist_2d_m; }) {
            item.minimap_dist_2d_m = dist_2d;
        }
        item.on_screen    = false;
        item.is_empty     = eval.is_empty;
        item.is_backpack  = cand.is_backpack;
        item.is_teammate  = is_teammate;
        item.ammo_cur     = eval.ammo_cur;
        item.ammo_max     = eval.ammo_max;
        item.icon_kind    = eval.icon_kind;
        item.pair_kind    = eval.pair_kind;
        CopyUtf8Truncated(item.name_zh, item_name);

        // 严格按已验证实体实例键 (entity_id, raw_type_hash) 去重（绝不按 unit_ref 误盖不同实体！）
        bool dup = false;
        for (const auto& ex : evaluated) {
            if (ex.entity_id == cand.entity_id && ex.raw_type_hash == cand.type_hash) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            EvaluatedEntry entry{};
            entry.item          = item;
            entry.entity_id     = cand.entity_id;
            entry.raw_type_hash = cand.type_hash;
            entry.planar_dist_m = dist_2d;
            entry.verdict       = eval.verdict;
            evaluated.push_back(entry);
        }
    }

    // 6. 溢出免疫的 5cm 距离桶 + 严格弱序全序排序再截断至 kMaxEmptySupportWeapons (32)：
    //    优先保送所有命中 Tab 小地图 2D 平面门槛 (<= minimap_limit) 的空弹/空包，防止 32+ 有弹武器把地图红标挤出槽位！
    auto dist_bucket = [](float d) noexcept -> std::int64_t {
        if (!std::isfinite(d)) {
            return std::numeric_limits<std::int64_t>::max();
        }
        constexpr double kMaxBucketMeters = 1.0e9; // 20 * 1e9 = 2e10 << INT64_MAX，杜绝转换 UB
        const double clamped_m = std::clamp(static_cast<double>(d), 0.0, kMaxBucketMeters);
        return static_cast<std::int64_t>(std::floor(clamped_m * 20.0 + 0.5));
    };
    struct SortKey {
        std::uint8_t  minimap_tier{1u};      // 0 = 命中 Tab 小地图空弹红标优先层，1 = 其余 3D 标记
        std::int64_t  primary_bucket{0};     // tier 0 按 2D 平面距离桶，tier 1 按 3D 距离桶
        std::uint8_t  not_empty{1u};         // 0 = 空弹优先，1 = 有弹/未知/无限
        std::uint8_t  teammate_rank{0u};     // 0 = 本人优先，1 = 队友
        std::int64_t  secondary_bucket{0};   // 次级距离桶
        std::uint32_t entity_id{0u};
        std::uint64_t raw_type_hash{0ULL};
    };
    auto make_sort_key = [&](const EvaluatedEntry& ev) noexcept -> SortKey {
        const bool is_minimap_prio =
            ev.item.is_empty && (ev.planar_dist_m <= minimap_limit) &&
            (ev.item.is_teammate ? opts.team_empty : opts.own_empty);
        SortKey k{};
        k.minimap_tier     = is_minimap_prio ? 0u : 1u;
        k.primary_bucket   = is_minimap_prio ? dist_bucket(ev.planar_dist_m) : dist_bucket(ev.item.distance_m);
        k.not_empty        = ev.item.is_empty ? 0u : 1u;
        k.teammate_rank    = ev.item.is_teammate ? 1u : 0u;
        k.secondary_bucket = is_minimap_prio ? dist_bucket(ev.item.distance_m) : dist_bucket(ev.planar_dist_m);
        k.entity_id        = ev.entity_id;
        k.raw_type_hash    = ev.raw_type_hash;
        return k;
    };
    std::sort(
        evaluated.begin(),
        evaluated.end(),
        [&](const EvaluatedEntry& a, const EvaluatedEntry& b) noexcept {
            const SortKey ka = make_sort_key(a);
            const SortKey kb = make_sort_key(b);
            if (ka.minimap_tier != kb.minimap_tier)         return ka.minimap_tier < kb.minimap_tier;
            if (ka.primary_bucket != kb.primary_bucket)     return ka.primary_bucket < kb.primary_bucket;
            if (ka.not_empty != kb.not_empty)               return ka.not_empty < kb.not_empty;
            if (ka.teammate_rank != kb.teammate_rank)       return ka.teammate_rank < kb.teammate_rank;
            if (ka.secondary_bucket != kb.secondary_bucket) return ka.secondary_bucket < kb.secondary_bucket;
            if (ka.entity_id != kb.entity_id)               return ka.entity_id < kb.entity_id;
            return ka.raw_type_hash < kb.raw_type_hash;
        });

    const std::int32_t final_cnt = std::min<std::int32_t>(
        static_cast<std::int32_t>(evaluated.size()),
        static_cast<std::int32_t>(kMaxEmptySupportWeapons));

    for (std::int32_t i = 0; i < final_cnt; ++i) {
        const EvaluatedEntry& ev = evaluated[static_cast<std::size_t>(i)];
        io_snapshot.empty_weapons[i] = ev.item;
        ++diag.emitted_total;
        if (ev.item.is_teammate) {
            ++diag.emitted_team_empty;
        } else if (ev.verdict == AmmoVerdict::Empty) {
            ++diag.emitted_own_empty;
        } else {
            ++diag.emitted_own_loaded;
            if (ev.verdict == AmmoVerdict::Unknown) {
                ++diag.emitted_own_unknown;
            } else if (ev.verdict == AmmoVerdict::Unlimited) {
                ++diag.emitted_own_unlimited;
            }
        }
        if (ev.item.is_empty && ev.planar_dist_m <= minimap_limit) {
            ++diag.emitted_within_minimap_dist;
        }
    }
    io_snapshot.empty_weapon_count           = final_cnt;
    io_snapshot.empty_gear_scanned_by_reader = true;

    ::AcquireSRWLockExclusive(&g_gear_history_lock);
    g_last_gear_diag = diag;
    ::ReleaseSRWLockExclusive(&g_gear_history_lock);

    return final_cnt;
}

EquipmentReader::DroppedGearDiagnostics EquipmentReader::GetLastDroppedGearDiagnostics() noexcept {
    ::AcquireSRWLockShared(&g_gear_history_lock);
    const DroppedGearDiagnostics copy = g_last_gear_diag;
    ::ReleaseSRWLockShared(&g_gear_history_lock);
    return copy;
}

std::int32_t EquipmentReader::ReadSquadEquipment(
    WorldHudFrameSnapshot& io_snapshot,
    bool read_team_backpacks,
    bool enable_stride,
    bool force_refresh) noexcept {
    if (io_snapshot.phase == GamePhase::Unknown || io_snapshot.phase == GamePhase::Loading) {
        ClearAllEquipCache();
        ClearDroppedGearHistory();
        for (auto& m : io_snapshot.squad) {
            m.primary   = WeaponSlotSnapshot{};
            m.secondary = WeaponSlotSnapshot{};
            m.support   = WeaponSlotSnapshot{};
            m.backpack  = BackpackSnapshot{};
        }
        return 0;
    }

    std::int32_t updated_count = 0;
    for (std::size_t i = 0u; i < kMaxSquadMembers; ++i) {
        SquadMemberSnapshot& m = io_snapshot.squad[i];
        if (!m.valid) {
            m.primary   = WeaponSlotSnapshot{};
            m.secondary = WeaponSlotSnapshot{};
            m.support   = WeaponSlotSnapshot{};
            m.backpack  = BackpackSnapshot{};
            continue;
        }
        if (ReadMemberEquipment(m, io_snapshot.world_ptr, enable_stride, force_refresh)) {
            ++updated_count;
        }
        if (!read_team_backpacks && !m.is_local) {
            m.backpack = BackpackSnapshot{};
        }
    }
    return updated_count;
}

void EquipmentReader::Reset() noexcept {
    ClearAllEquipCache();
    ClearDroppedGearHistory();
    ReleaseDroppedGearScratch();
    ResetNativeIconDlCache();
}

void EquipmentReader::ResetCache() noexcept {
    ClearAllEquipCache();
    ClearDroppedGearHistory();
    ReleaseDroppedGearScratch();
}

} // namespace icefeather
