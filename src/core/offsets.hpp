#pragma once
#ifndef ICEFEATHER_CORE_OFFSETS_HPP_
#define ICEFEATHER_CORE_OFFSETS_HPP_

// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: src/core/offsets.hpp
// 职责:
//   集中声明 Build b26568081 (TimeDateStamp = 0x6AF322C1 / 0x6AF2D5E6) 的
//   顶层单例 RVA 与核心子系统结构体成员偏移（含 04 原生 Tab 战术小地图只读矩阵、
//   HUD 屏幕曲率与 EquipmentComponent 地面装备枚举偏移）。
// 证据分级:
//   [A] 已针对 Build b26568081 目标布局逐一核实。
// ============================================================================

#include <cstddef>
#include <cstdint>

namespace icefeather::offsets {

// ============================================================================
// 1. 目标引擎模块 (.data) 全局单例指针 RVA 与哨兵 RVA (Build b26568081)
// ============================================================================

// 证据[A]: Plugin_UpdateGame @ 0x04F6A0F, Fn_hud_curve_amount @ 0x1186D62
inline constexpr std::uint32_t kRvaGameMainContextPtr         = 0x02CE1508u;
// 证据[A]: 0x169EA6C mov r13,[rip..] (DepositComponent 背包储量)
inline constexpr std::uint32_t kRvaDepositComponentPtr        = 0x02CE1798u;
// 证据[A]: 0x169EA5D mov rbp,[rip..] (ShieldComponent 护盾电量)
inline constexpr std::uint32_t kRvaShieldComponentPtr         = 0x02CE17D8u;
// 证据[A]: 0x04FBAC2 mov r11,[rip..] (WeaponMagazineComponent 弹匣与膛内状态)
inline constexpr std::uint32_t kRvaWeaponMagazineComponentPtr = 0x02CE17F8u;
// 证据[A]: 0x169EEAA mov rcx,[rip..] (HealthComponent 防弹护盾耐久)
inline constexpr std::uint32_t kRvaHealthComponentPtr         = 0x02CE1838u;
// 证据[A]: 0x051D860 / 0x0622C6F (ProjectileWeaponComponent infinite_ammo)
inline constexpr std::uint32_t kRvaProjectileWeaponPtr        = 0x02CE1888u;
// 证据[A]: 0x072A650 mov rax,[rip..] (InventoryComponent 装备栏行 0x30)
inline constexpr std::uint32_t kRvaInventoryComponentPtr      = 0x02CE18E8u;
// 证据[A]: 0x169EE51 mov rcx,[rip..] (RechargeComponent 喷气/悬浮充能)
inline constexpr std::uint32_t kRvaRechargeComponentPtr       = 0x02CE1918u;
// 证据[A]: 0x169EDF6 mov r13,[rip..] (ShieldControllerComponent 子护盾网络ID)
inline constexpr std::uint32_t kRvaShieldControllerPtr        = 0x02CE19C0u;
// 证据[A]: WeaponLinkedAmmoManager (map +0x20, rows +0x48 stride 36B)
inline constexpr std::uint32_t kRvaLinkedAmmoComponentPtr     = 0x02CE1C60u;
// 证据[A]: 0x169EF0A mov r9,[rip..] (DisplacementComponent 传送包热量)
inline constexpr std::uint32_t kRvaDisplacementComponentPtr   = 0x02CE1C88u;
// 证据[A]: 0x0506202 mov r11,[rip..] (WeaponRoundsComponent 单发弹仓)
inline constexpr std::uint32_t kRvaWeaponRoundsComponentPtr   = 0x02CE1EB0u;
// 证据[A]: 0x05167E2 mov r11,[rip..] (WeaponHeatComponent 激光热量与散热片)
inline constexpr std::uint32_t kRvaWeaponHeatComponentPtr     = 0x02CE1F08u;
// 证据[A]: 0x0511892 / 0x08CF8B9 / 0x15C9419 (EquipmentComponent 装备挂载与掉落枚举)
inline constexpr std::uint32_t kRvaEquipmentComponentPtr      = 0x02CE1F88u;
// 证据[A]: 0x169EB9C mov r11,[rip..] (WeaponWielderComponent 守卫犬无人机武器)
inline constexpr std::uint32_t kRvaWeaponWielderComponentPtr  = 0x02CE1FD0u;
// 证据[A]: 0x0E699C2 mov rbx,[rip..] (EntitySystemRoot entity/network/unit_handle 映射表)
inline constexpr std::uint32_t kRvaEntitySystemRootPtr        = 0x02CE41B8u;
// 证据[A]: 0x03A9596 / 0x11848E7 / 0x11873DF (HudManager -> MissionHud +0x24E340)
inline constexpr std::uint32_t kRvaHudManagerPtr              = 0x02E28788u;
// 证据[A]: 0x117EA5F mov rax,[rip+0x1CB96FA] (UiModalManager / PresenterManager)
inline constexpr std::uint32_t kRvaUiModalManagerPtr          = 0x02E38160u;

// 全局无效实体 / 无效物品 / 无效网络 GOID 哨兵槽 RVA
// 证据[A]: 0x169EA4A (0x02E3F0D0), 0x04FBAB6 (0x02E3F0D4), 0x09BFC80 (0x02E3F0FC), 0x169EA3C (0x02E3FEB8)
inline constexpr std::uint32_t kRvaInvalidEntitySentinel0     = 0x02E3F0D0u;
inline constexpr std::uint32_t kRvaInvalidEntitySentinel1     = 0x02E3F0D4u;
inline constexpr std::uint32_t kRvaInvalidItemIdSentinel      = 0x02E3F0FCu;
inline constexpr std::uint32_t kRvaInvalidNetworkIdSentinel   = 0x02E3FEB8u;

// ============================================================================
// 2. 04 原生 Tab 战术小地图与 HUD 曲率只读偏移表 (Build b26568081)
//    所有偏移均经 MissionHud::Update (0x117E610)、Minimap (0x1728FD0/0x1739630)、
//    WidgetTransform (0x12E1FA0) 与 Fn_hud_curve_amount (0x1186D30) 机器码实锤。
// ============================================================================
namespace minimap {

// HudManager (*0x02E28788) 内部偏移
// 证据[A]: 0x1184968 (built_flag +0x24E334), 0x11848E7/0x11873DF (MissionHud +0x24E340)
inline constexpr std::uintptr_t kHudMgr_BuiltFlagOff          = 0x0024E334u;
inline constexpr std::uintptr_t kHudMgr_MissionHudOff         = 0x0024E340u;
inline constexpr std::uintptr_t kHudMgr_SelfPanelOff          = 0x0024E3A0u; // MissionHud + 0x60

// MissionHud (owner + 0x24E340) 内部偏移
// 证据[A]: 0x117E86A cmp byte ptr [rsi+0x58], 0 (hud_visible)
inline constexpr std::uintptr_t kHud_VisibleFlagOff           = 0x00000058u;
// 证据[A]: 0x117E618 cmp byte ptr [rcx+0x21F130], 0 (hud_active; 相对旧版偏移 -0x480)
inline constexpr std::uintptr_t kHud_ActiveFlagOff            = 0x0021F130u;
// 证据[A]: 0x117E96C / 0x117EA43 / 0x117EA78 lea rcx,[rsi+0x1A09A8] (minimap 对象; 相对旧版偏移 -0x480)
inline constexpr std::uintptr_t kHud_MinimapOff               = 0x001A09A8u;

// NativeMinimap (hud + 0x1A09A8) 内部偏移
// 证据[A]: 0x172E350 / 0x172EC1C / 0x1739A46 (header 起始 +0x120)
inline constexpr std::uintptr_t kMap_HeaderOff                = 0x00000120u;
inline constexpr std::size_t    kMap_HeaderReadBytes          = 0x000000C8u;
// 证据[A]: 0x1729061 / 0x17290DF cmp byte ptr [rbp+0x194], 0 (= header + 0x74, 对应 Lua 1-based byte(0x75))
inline constexpr std::uintptr_t kMap_ReadyFlagOff             = 0x00000194u;
// 证据[A]: 0x17290EC / 0x172DCC2 (mov [rcx+0x195], 1) / 0x172E063 (mov [rcx+0x195], 0)
inline constexpr std::uintptr_t kMap_OpenFlagOff              = 0x00000195u;

// Header (map + 0x120) 内部浮点与标志偏移
// 证据[A]: 0x1728FD0 (+0x1BC cx, +0x1C0 cy, +0x1C4 radius), 0x172E340 (+0x120 ox, +0x130 panx, +0x134 pany, +0x148 scale)
inline constexpr std::uintptr_t kHeader_OriginXOff            = 0x00000000u; // map + 0x120 (float ox)
inline constexpr std::uintptr_t kHeader_OriginYOff            = 0x00000004u; // map + 0x124 (float oy)
inline constexpr std::uintptr_t kHeader_PanXOff               = 0x00000010u; // map + 0x130 (float panx)
inline constexpr std::uintptr_t kHeader_PanYOff               = 0x00000014u; // map + 0x134 (float pany)
inline constexpr std::uintptr_t kHeader_ScaleOff              = 0x00000028u; // map + 0x148 (float scale)
inline constexpr std::uintptr_t kHeader_ReadyFlagOff          = 0x00000074u; // map + 0x194 (uint8_t ready == 1)
inline constexpr std::uintptr_t kHeader_CenterXOff            = 0x0000009Cu; // map + 0x1BC (float cx, Stingray 左下角 px)
inline constexpr std::uintptr_t kHeader_CenterYOff            = 0x000000A0u; // map + 0x1C0 (float cy, Stingray 左下角 px)
inline constexpr std::uintptr_t kHeader_RadiusOff             = 0x000000A4u; // map + 0x1C4 (float radius, px)

// Widget 2x2 旋转缩放矩阵与仿射平移原点 (map + 0x4BF50, 0xA0B 完整覆盖 +0x64..+0x9F)
// 证据[A]: 0x1727222 / 0x1739E6D lea rbx,[r13+0x4BF50]; 0x12E1FAB..0x12E202C & 0x12EA2F0..0x12EA37A
//         (+0x64 xx, +0x6C yx, +0x84 xy, +0x8C yy, +0x94 tx=map+0x4BFE4, +0x9C ty=map+0x4BFEC)
inline constexpr std::uintptr_t kMap_MatrixOff                = 0x0004BF50u;
inline constexpr std::size_t    kMap_MatrixReadBytes          = 0x000000A0u;
inline constexpr std::uintptr_t kMatrix_XXOff                 = 0x00000064u;
inline constexpr std::uintptr_t kMatrix_YXOff                 = 0x0000006Cu;
inline constexpr std::uintptr_t kMatrix_XYOff                 = 0x00000084u;
inline constexpr std::uintptr_t kMatrix_YYOff                 = 0x0000008Cu;
inline constexpr std::uintptr_t kMatrix_TXOff                 = 0x00000094u; // map + 0x4BFE4 (float tx, 控件仿射平移 X)
inline constexpr std::uintptr_t kMatrix_TYOff                 = 0x0000009Cu; // map + 0x4BFEC (float ty, 控件仿射平移 Y)

// UiModalManager (*0x02E38160) 阻塞模态检查偏移
// 证据[A]: 0x117EA66 cmp dword ptr [rax+0x4294], 0; 0x117EA6F cmp dword ptr [rax+0x4298], 0
inline constexpr std::uintptr_t kModal_PrimaryTypeOff         = 0x00004294u;
inline constexpr std::uintptr_t kModal_SecondaryTypeOff       = 0x00004298u;

// GameMainContext (*0x02CE1508) HUD 屏幕曲率偏移
// 证据[A]: Fn_hud_curve_amount @ 0x1186D87 movss xmm6,[rsi+0xAC55C]; 0x1186D8F mulss [0x2245FF8=0.15f]
inline constexpr std::uintptr_t kMainCtx_HudCurveOff          = 0x000AC55Cu;
inline constexpr float          kHudCurveWarpCoeff            = 0.15f;

} // namespace minimap

// ============================================================================
// 3. EquipmentComponent (*0x02CE1F88) 地面掉落装备枚举偏移表 (Build b26568081)
//    对应原版 04_empty.lua 挂载组件全量遍历逻辑。
// ============================================================================
namespace equipment {

// 证据[A]: 0x15C9428 cmp [r8+0x10], edi (活跃实体数 count)
inline constexpr std::uintptr_t kEquip_CountOff               = 0x00000010u;
// 证据[A]: 0x08CF955 / 0x15C9430 mov rax,[r8+0x38] (EntityDescriptor24* 指针数组)
inline constexpr std::uintptr_t kEquip_HeadsPtrOff            = 0x00000038u;
// 证据[A]: 0x08CF959..0x08CF965 (stride 0x30 挂载行数组)
inline constexpr std::uintptr_t kEquip_RowsPtrOff             = 0x00000040u;
inline constexpr std::uintptr_t kEquip_RowStride              = 0x00000030u;
// 证据[A]: 0x08CF96E mov [r13+0x04], r14d (owner_entity_id)
inline constexpr std::uintptr_t kEquip_RowOwnerOff            = 0x00000004u;
inline constexpr std::uintptr_t kEquip_RowSlotOff             = 0x0000000Cu;
inline constexpr std::uint32_t  kEquip_AttachSlotBackpack     = 6u;

// SelfPanel (+0x24E3A0) 本机支援武器当前备弹观测偏移（原版 observe_local_ammo 兜底）
// 证据[A]: 0x169AF00 / b26568081 SelfPanel
inline constexpr std::uintptr_t kSelfPanel_SlotNumOff         = 0x00005710u;
inline constexpr std::uintptr_t kSelfPanel_SpareVisOff        = 0x00003A60u;
inline constexpr std::uintptr_t kSelfPanel_ReserveOff         = 0x0000568Cu;
inline constexpr std::uintptr_t kSelfPanel_CurrentMagOff      = 0x00005694u;
inline constexpr std::uintptr_t kSelfPanel_AmmoModeOff        = 0x000056ACu;

} // namespace equipment

} // namespace icefeather::offsets

#endif // ICEFEATHER_CORE_OFFSETS_HPP_
