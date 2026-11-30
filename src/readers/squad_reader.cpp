// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: src/readers/squad_reader.cpp
// 职责:
//   实现 Build b26568081 游戏阶段判定 (ReadGamePhase)、4 人潜兵小队名册解析、
//   角色 3D 世界坐标、生命值/护盾、体力比例、治疗针数量/上限、手雷数量/上限纯安全读取。
// 安全规范:
//   1. 100% 使用 src/core/safe_mem.hpp (SafeRead / SafeReadPtr / SafeReadValue /
//      SafeReadCString / SafeReadGameGlobalPtr)，严禁任何裸指针解引用或引擎函数硬调。
//   2. 所有动态数组与开放寻址哈希表均实施 2 的幂次校验与硬性步数上限保护。
//   3. 所有浮点输出均经过 std::isfinite 与上下界钳制清洗，hp_max 恒 > 0 防除零。
// ============================================================================

#include "readers/squad_reader.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "core/safe_mem.hpp"
#include "readers/native_icon_dl.hpp"

namespace icefeather {

namespace {

// ============================================================================
// 1. 内部结构体偏移与枚举常量（100% 标注 Build b26568081 机器码指令证据）
// ============================================================================

// --- 安全循环与容量上限保护 ---
constexpr std::uint32_t kMaxHashMapCapacity     = 65536u; // ECS 哈希表合理最大桶容量
constexpr std::uint32_t kMaxHashProbeSteps      = 256u;   // 单次开放寻址线性探测最大步数
constexpr std::uint32_t kMaxLobbyRosterEntries  = 8u;     // LobbyRoster 固定 8 槽位上限 (0x1218DF7)
constexpr std::uint32_t kMaxLocalUserSlotRows   = 8u;     // LocalUser 槽位映射表最大扫描行数
constexpr std::uint32_t kMaxStatModifierEntries = 64u;    // 单个被动修改器列表最大扫描项数
constexpr float         kDefaultHelldiverMaxHp  = 125.0f; // 潜兵标准满血基准值
constexpr std::int32_t  kDefaultMaxStims        = 4;      // 潜兵标准治疗针基础上限
constexpr std::int32_t  kDefaultMaxGrenades     = 4;      // 潜兵标准手雷基础上限
constexpr float         kMaxValidWorldCoordAbs  = 1.0e6f; // 有效 3D 世界坐标绝对值上限

// --- MainContext (*0x02CE1508) 偏移 ---
// 证据: MainContext_PhaseCheck @ 0x054A239 (cmp dword ptr [rax + 0xAC29C], 4)
//       3 = 超级驱逐舰舰桥 / 靶场 (Ship / Firing Range)，4 = 地面实战任务世界
constexpr std::uintptr_t kMainCtx_PhaseOffset        = 0x0AC29Cu;
constexpr std::uint32_t  kMainCtx_PhaseShipOrRange   = 3u;
constexpr std::uint32_t  kMainCtx_PhaseActiveWorld   = 4u;

// --- 靶场实弹战斗门控偏移 (b26568081 统一标准) ---
// 证据: ProjectileSystem (*0x02E381E0) @ 0x123FEEF (cmp byte ptr [r12 + 0x28], 0)
//       CameraManager (*0x02E287D0) + 0x44 主相机世界 Z 坐标 (> 55.0f 位于靶场战斗平台)
constexpr std::uintptr_t kProjSys_LiveFlagOffset     = 0x0028u;
constexpr std::uintptr_t kCamMgr_PosZOffset          = 0x0044u;
constexpr float          kFiringRangeMinCamZ         = 55.0f;

// --- 靶场终端 UI 共享内存 (Local\HD2_FiringRange_UiState_v1) ---
constexpr std::uint32_t  kFruiMagicTag                = 0x46525549u; // 'FRUI'
constexpr std::uint64_t  kFruiOpenRetryIntervalMs     = 2000ULL;     // 探测失败退避 2000ms，避免每帧刷 OpenFileMappingW

// --- 前台窗口焦点缓存窗口与昵称缓存刷新周期 ---
constexpr std::uint64_t  kForegroundCacheIntervalMs   = 100ULL;      // 真机前台焦点单调时钟缓存 100ms
constexpr std::uint32_t  kSquadNameCacheRefreshStride = 30u;         // 同 (slot, peer_id) 非空昵称每 30 帧重扫清洗一次

// --- 同世界 InMission 偶发瞬态读 0 人宽限期（单调时钟 <= 400ms 且 <= 24 ticks） ---
constexpr std::uint64_t  kSquadTransientGraceMs       = 400ULL;
constexpr std::uint32_t  kSquadTransientGraceMaxTicks = 24u;

// --- UiScreenManager / MenuSystem (*0x02E38170) 偏移与屏幕枚举 (.rdata @ 0x02061C50 字符串表实锤) ---
// 证据: UiScreen_PopCurrent @ 0x12CFFCD ([rbx + 0x5E8]), @ 0x12CFFD9 ([rax + 0x788] <= 1),
//       @ 0x12CFFE2 ([rax + 0x794]), @ 0x12CFFF3 (dword ptr [rbx + 0x00]),
//       MenuSystem + 0x891: Esc / 选项 / 显示设置菜单激活标志 (Build b26568081)
constexpr std::uintptr_t kUiMgr_CurrentTypeOffset     = 0x0000u;
constexpr std::uintptr_t kUiMgr_TopNodePtrOffset      = 0x05E8u;
constexpr std::uintptr_t kUiMgr_MenuOpenFlagOffset    = 0x0891u;
constexpr std::uintptr_t kUiNode_StateOffset          = 0x0788u;
constexpr std::uintptr_t kUiNode_ScreenTypeOffset     = 0x0794u;

// UiScreenType 官方枚举名称表 (0..34, Build b26568081):
//   [0]=None, [1]=Agreement, [2]=Armory, [3]=Credits, [4]=TutorialIntro,
//   [5]=Store, [6]=Warbond, [7]=Premium, [8]=ServerBrowser, [9]=MissionSummary,
//   [10]=MissionEnd, [11]=Loadout, [12]=Load, [13]=Join, [14]=InGame,
//   [15]=Bindings, [16]=BrightnessSettings, [17..23]=InitialSettings*, [24]=Hologram,
//   [25]=DisconnectPopup, [26]=NetworkErrorPopup, [27]=EosErrorPopup,
//   [28]=GenericPopup, [29]=GameUpdatePopup, [30]=NameShip, [31]=Reward,
//   [32]=PatchNotesPopup, [33]=DemocracySpaceStation, [34]=WeaponCustomization
constexpr std::uint32_t kUiScreen_Agreement           = 1u;
constexpr std::uint32_t kUiScreen_Armory              = 2u;
constexpr std::uint32_t kUiScreen_Credits             = 3u;
constexpr std::uint32_t kUiScreen_Store               = 5u;
constexpr std::uint32_t kUiScreen_ServerBrowser       = 8u;
constexpr std::uint32_t kUiScreen_MissionSummary      = 9u;
constexpr std::uint32_t kUiScreen_MissionEnd          = 10u;
constexpr std::uint32_t kUiScreen_Loadout             = 11u;
constexpr std::uint32_t kUiScreen_Load                = 12u;
constexpr std::uint32_t kUiScreen_Join                = 13u;
constexpr std::uint32_t kUiScreen_InGame              = 14u;
constexpr std::uint32_t kUiScreen_Bindings            = 15u;
constexpr std::uint32_t kUiScreen_BrightnessSettings  = 16u;
constexpr std::uint32_t kUiScreen_InitialLang         = 17u;
constexpr std::uint32_t kUiScreen_InitialFirst        = 23u;
constexpr std::uint32_t kUiScreen_DisconnectPopup     = 25u;
constexpr std::uint32_t kUiScreen_GameUpdatePopup     = 29u;
constexpr std::uint32_t kUiScreen_NameShip            = 30u;
constexpr std::uint32_t kUiScreen_PatchNotesPopup     = 32u;
constexpr std::uint32_t kUiScreen_DemocracyStation    = 33u;
constexpr std::uint32_t kUiScreen_WeaponCustom        = 34u;

// --- PresenterManager / UiModalManager (*0x02E38160) 与 HudManager (*0x02E28788) 偏移 ---
// 证据: PresenterManager 位于 UiModalManager + 0x4288 (@ 0x011B9D29, 0x0135B990..0x0135C5BF):
//   +0x4294 (+0x0C) primary   = current_menu_presenter (MenuPresenterType, .rdata @ 0x02065390, 0..52, 53=Count):
//     [0]=None, [1]=Main(ESC暂停/设置/社交), [2..4]=LoadingMission/Ship/Tutorial,
//     [5]=Armory, [6]=InformationTerminal, [7]=Credits, [8]=ShipManagement,
//     [9..12]=Acquisitions*, [13]=MissionEnd, [14]=Loadout, [15]=Hologram,
//     [16]=DemocracySpaceStation, [17]=TutorialOutro, [18]=InitialSettings, [19]=Title,
//     [20]=ShipNaming, [21]=ShipNamingFirstTime, [22]=WeaponCustomization,
//     [23]=MissionSummary, [24]=Load, [25]=Join, [26]=Bindings,
//     [27..33]=OldInitialSettings*, [34]=OldReward, [35]=OldBrightnessSettings,
//     [36]=OldPremium, [37]=OldWarbond, [38]=OldAgreement, [39..52]=Debug*, [53]=Count
//   +0x4298 (+0x10) secondary = active_popup (PopupPresenterType, .rdata @ 0x02065890, 0..15, 16=Count):
//     [0]=None, [1]=Exit, [2]=Disconnect, [3]=NetworkError, [4]=Generic,
//     [5]=GameUpdateAvailable, [6]=PatchNotes, [7]=UnlockDifficulty, [8]=ItemReceived,
//     [9]=RewardOrder, [10]=Onboarding, [11]=Purchase, [12]=LinkAccount,
//     [13]=WeaponCustomizationUnlock, [14]=Motd, [15]=EosError, [16]=Count
constexpr std::uintptr_t kModalMgr_PrimaryOffset        = 0x4294u;
constexpr std::uintptr_t kModalMgr_SecondaryOffset      = 0x4298u;
constexpr std::uint32_t  kModalMenu_Main                = 1u;
constexpr std::uint32_t  kModalMenu_Armory              = 5u;
constexpr std::uint32_t  kModalMenu_AcqSuperstore       = 12u;
constexpr std::uint32_t  kModalMenu_MissionEnd          = 13u;
constexpr std::uint32_t  kModalMenu_Loadout             = 14u;
constexpr std::uint32_t  kModalMenu_DemocracyStation    = 16u;
constexpr std::uint32_t  kModalMenu_InitialSettings     = 18u;
constexpr std::uint32_t  kModalMenu_WeaponCustom        = 22u;
constexpr std::uint32_t  kModalMenu_MissionSummary      = 23u;
constexpr std::uint32_t  kModalMenu_Bindings            = 26u;
constexpr std::uint32_t  kModalMenu_OldInitialConsent   = 33u;
constexpr std::uint32_t  kModalMenu_OldBrightness       = 35u;
constexpr std::uint32_t  kModalMenu_OldAgreement        = 38u;
constexpr std::uint32_t  kModalPopup_Exit               = 1u;
constexpr std::uint32_t  kModalPopup_PatchNotes         = 6u;
constexpr std::uint32_t  kModalPopup_Purchase           = 11u;
constexpr std::uint32_t  kModalPopup_LinkAccount        = 12u;
constexpr std::uint32_t  kModalPopup_EosError           = 15u;

// 证据: HudChatTransition @ 0x016E0ECD (0FB687 BD390100 -> +80317 = +0x139BD),
//       HudManager+0x24E399 (+0x24E340 mission_hud + 0x59) 由 0x011877C0 MenuSystem::set_hidden 与
//       0x010675D0 (共 85+ 处隐藏/过场/切镜头调用点) 写入，绝非独立暂停态，仅作 bit2 诊断观测！
constexpr std::uintptr_t kHudChat_TransitionOffset      = 80317u;   // +0x139BD
constexpr std::uintptr_t kHudChat_SetHiddenFlagOffset   = 2417561u; // +0x24E399

// --- GameModeManager (*0x02CE1850) 与 EncounterDirector/MissionMgr (*0x02CE1F20) 偏移 ---
// 证据: GameMode_MissionCheck @ 0x0386E45 (cmp dword ptr [rax + 0x08], 0),
//       @ 0x0386E4F..0x0386E57 (mov eax, [rax + 0x40]; dec eax; cmp eax, 6 -> 1..7 为地面任务模式)
constexpr std::uintptr_t kGameMode_ActiveFlagOffset  = 0x0008u;
constexpr std::uintptr_t kGameMode_ModeIdOffset      = 0x0040u;

// EncounterDirector / IntensityDirector (*0x02CE1F20):
//   +0x50 active_count; +0xAC8 (网络同步属性哈希 0xD8DF35AD):
//     0 = 开战前/初始平静
//     1 = 首次交火/遭遇战激活
//     2 = 主线目标完成/撤离巡逻热度倍增
//   注: +0xAC8 值为 1 属于正常实战交火态而非加载阶段，绝不可据此退出 InMission！
constexpr std::uintptr_t kMissionMgr_ActiveOffset    = 0x0050u;
constexpr std::uintptr_t kMissionMgr_StageOffset     = 0x0AC8u;

// --- EntitySystemRoot (*0x02CE41B8) 哈希表、描述符表与静态 DataLibrary 表偏移 ---
// 证据: LookupInventoryStaticByHash @ 0x05120EF (mov r10, [rax + 0xF146C8], 模 0xAC=172, 步长 0x90)
constexpr std::uintptr_t kEntityRoot_InvStaticDlPtr  = 0xF146C8u;
constexpr std::uint32_t  kInvStaticDl_BucketCount    = 0xACu;
constexpr std::uintptr_t kInvStaticDl_ArrayOffset    = 0x0AC0u;
constexpr std::uintptr_t kInvStaticDl_RecordStride   = 0x0090u;

// 证据: LookupThrowableStaticConfig @ 0x051537F (mov r10, [rax + 0xF14758], 模 0x5C=92, 步长 0x168)
constexpr std::uintptr_t kEntityRoot_ThrowStaticDlPtr= 0xF14758u;
constexpr std::uint32_t  kThrowStaticDl_BucketCount  = 0x5Cu;
constexpr std::uintptr_t kThrowStaticDl_ArrayOffset  = 0x05C0u;
constexpr std::uintptr_t kThrowStaticDl_RecordStride = 0x0168u;

// 证据: NetworkIdToEntity @ 0x0E69CA0..0x0E69D50:
//   network_map 位于 +0xF24990, 无效 GOID 哨兵 = 0x7FFF (0x0E69CB1)
//   descriptors 内联数组位于 +0xF349E0, stride = 0x18 (24B, 0x0E69E18: 0xA2314 * 24 = 0xF349E0)
constexpr std::uintptr_t kEntityRoot_NetworkMapOff   = 0xF24990u;
constexpr std::uintptr_t kEntityRoot_DescriptorsOff  = 0xF349E0u;
constexpr std::uintptr_t kEntityDesc_Stride          = 0x0018u;
constexpr std::uint32_t  kInvalidNetworkGoid         = 0x7FFFu;

#pragma pack(push, 1)
// 证据: EntitySystemRoot + 0xF349E0 元素布局 (@ 0x0E69A63, 0x0E69C8F, 0x0E69D50)
struct RawEntityDescriptor24 {
    std::uint64_t type_hash;  // +0x00 实体资源类型 64 位 MurmurHash64A
    std::uint32_t entity_id;  // +0x08 ECS 实体句柄 ID (+0xF349E8)
    std::uint32_t unit_ref;   // +0x0C Stingray 32位渲染/物理单位句柄 (+0xF349EC)
    std::uint32_t network_id; // +0x10 网络同步 GOID (+0xF349F0, 0x7FFF 为无效)
    std::uint32_t flags;      // +0x14 活跃标志位 (+0xF349F4)
};
static_assert(sizeof(RawEntityDescriptor24) == 0x18, "RawEntityDescriptor24 必须为 24 字节");

// EcsEntityHashMap (20B 槽位布局, Build b26568081)
struct RawEcsHashMapHeader {
    std::uintptr_t slots_ptr; // +0x00 指向 {uint32_t key, int32_t val} 数组 (8B/slot)
    std::uint32_t  capacity;  // +0x08 桶容量 (2 的幂次)
    std::uint32_t  empty_key; // +0x0C 空槽哨兵值
    std::uint32_t  hash_mult; // +0x10 乘法哈希种子
};
static_assert(sizeof(RawEcsHashMapHeader) == 0x14, "RawEcsHashMapHeader 必须为 20 字节");

struct RawEcsHashSlot {
    std::uint32_t key;
    std::int32_t  dense_index;
};
static_assert(sizeof(RawEcsHashSlot) == 0x08, "RawEcsHashSlot 必须为 8 字节");
#pragma pack(pop)

// --- PlayerManager (*0x02CE1618) 偏移 ---
// 证据: UI_HUD_Widgets_fn @ 0x1218DBB ([mgr + 0x84] player_count),
//       @ 0x1218DC7 ([mgr + 0xE8 + i*8] EntityDescriptor*),
//       @ 0x1218E0D ([mgr + 0x2C8 + i*0x38] uint64_t peer_id),
//       PlayerAvatarIter @ 0x04E270E & 0x09644AE ([mgr + 0x3A8 + i*0x20] uint32_t avatar_net_id)
constexpr std::uintptr_t kPlayerMgr_CountOffset      = 0x0084u;
constexpr std::uintptr_t kPlayerMgr_DescPtrArrayOff  = 0x00E8u;
constexpr std::uintptr_t kPlayerMgr_PeerRowOff       = 0x02C8u;
constexpr std::uintptr_t kPlayerMgr_LifecycleRowOff  = 0x02E0u; // +736 + 56*i (2 = 玩家已阵亡)
constexpr std::uintptr_t kPlayerMgr_PeerRowStride    = 0x0038u;
constexpr std::uintptr_t kPlayerMgr_AvatarRowOff     = 0x03A8u;
constexpr std::uintptr_t kPlayerMgr_AvatarRowStride  = 0x0020u;

// --- LocalUser (*0x02E38228) 与 LobbyRoster (*0x02E38210) 偏移 ---
// 证据: LocalUser_GetPeerId @ 0x1161DE0 ([local_user + 0xB398]),
//       Network_Lobby_Social @ 0x1218A86..0x1218AE1 ([+0x16390] count, [+0x16398 + s*0x20] peer_id, +0x14 slot_idx)
constexpr std::uintptr_t kLocalUser_PeerIdOffset     = 0x0B398u;
constexpr std::uintptr_t kLocalUser_SlotCountOffset  = 0x16390u;
constexpr std::uintptr_t kLocalUser_SlotRowsOffset   = 0x16398u;
constexpr std::uintptr_t kLocalUser_SlotRowStride    = 0x00020u;
constexpr std::uintptr_t kLocalUser_RowSlotIdxOff    = 0x00014u;

// 证据: LobbyRoster @ 0x1218DF7 & ClearEntry @ 0x1218AED (8 槽, stride = 0xC0: +0x00 peer_id, +0x08 UTF-8 昵称)
//       PlayerLevel @ 0x01628004 (mov eax, [rbx + 0x8C]) & 0x01219B5F / 0x0121A231 / 0x0121A296 (+0x8C uint32_t level, +0x90 xp)
constexpr std::uintptr_t kLobbyRoster_EntryStride    = 0x00C0u;
constexpr std::uintptr_t kLobbyRoster_PeerIdOff      = 0x0000u;
constexpr std::uintptr_t kLobbyRoster_NameUtf8Off    = 0x0008u;
constexpr std::uintptr_t kLobbyRoster_LevelOff       = 0x008Cu;
constexpr std::uint32_t  kLobbyRoster_MinValidLevel  = 1u;
constexpr std::uint32_t  kLobbyRoster_MaxValidLevel  = 300u;

// --- LocalUnitComponent (*0x02CE1E08) 偏移 ---
// 证据: ReallocFn @ 0x09D875D (标准无静态表 SOA 组件哈希表位于 +0x18)
constexpr std::uintptr_t kLocalUnit_HashMapOffset    = 0x0018u;

// --- HealthComponent (*0x02CE1838) 偏移 ---
// 证据: HealthDamage @ 0x0934401 & GetExtRecord @ 0x058F4AA..0x058F52E:
//   哈希表位于 +0x1030; HealthRuntimeState440* 位于 +0x1058 (stride = 0x1B8 = 440B:
//   +0x14 int32_t current_hp, +0x19C uint32_t death_state);
//   扩展上限数组位于 +0x1060 (stride = 0x1C = 28B: +0x14 int32_t max_hp)
constexpr std::uintptr_t kHealth_HashMapOffset       = 0x1030u;
constexpr std::uintptr_t kHealth_StateArrayPtrOff    = 0x1058u;
constexpr std::uintptr_t kHealth_ExtArrayPtrOff      = 0x1060u;
constexpr std::uintptr_t kHealth_StateStride         = 0x01B8u;
constexpr std::uintptr_t kHealth_StateCurHpOff       = 0x0014u;
constexpr std::uintptr_t kHealth_StateDeathOff       = 0x019Cu;
constexpr std::uintptr_t kHealth_ExtStride           = 0x001Cu;
constexpr std::uintptr_t kHealth_ExtMaxHpOff         = 0x0014u;

// --- SyncedHealthComponentManager (*0x02CE1E60) 偏移 ---
// 证据: b26568081 联机队友同步血量管理器:
//   开放寻址哈希表 +0x20 (key = avatar_entity_id);
//   行数组指针 +0x50, 步长 0x10 (16B): +0x00 int32_t synced_hp
constexpr std::uintptr_t kSyncedHealth_HashMapOffset = 0x0020u;
constexpr std::uintptr_t kSyncedHealth_RowsPtrOff    = 0x0050u;
constexpr std::uintptr_t kSyncedHealth_RowStride     = 0x0010u;
constexpr std::uintptr_t kSyncedHealth_CurHpOff      = 0x0000u;

// --- ShieldComponent (*0x02CE17D8) 偏移 ---
// 证据: HudShieldRatio @ 0x0169F076..0x0169F107（运行时 dense 行与配置行是两套独立索引）:
//   运行时哈希表 +0x30 (slots) / +0x38 (cap) / +0x3C (empty) / +0x40 (mult)  @ 0x0169F076..0x0169F093
//   0x0169F0D7: mov rcx,[rbp+0x58]; lea rax,[rdx+rdx*4] -> 运行时行数组 +0x58, stride 20 (0x14)
//   0x0169F0E1: cmp byte [rcx+rax*4+2],0 -> +0x02 u8 破盾标志（非 0 时护盾视为 0）
//   0x0169F0F4: maxss xmm0,[rcx+rax*4+4] -> +0x04 f32 当前护盾值
//   0x0169F0FA: mov rcx,[rbp+0x48]; mov rcx,[rcx+rdx*8] -> +0x48 EntityDescriptor* 回指数组 (stride 8)
//   0x00503723..0x005037B9（GetShieldConfig）: 以 [desc+0x08] entity_id 为键查配置哈希表
//     +0x68 (slots) / +0x70 (cap) / +0x74 (empty) / +0x78 (mult)，命中后 idx*0x158 + [mgr+0xA8]
//   0x005037C5 -> 0x005031A0（未命中回退）: 以 [desc+0x00] 64 位类型哈希查 EntitySystemRoot+0xF14218
//     DataLibrary 静态表（64 位哈希 % 30，记录 = 表 + 0x1E0 + idx*0x158）
//   0x0169F107: divss xmm0,[rax+0x4C] -> 配置记录 +0x4C f32 护盾上限
constexpr std::uintptr_t kShield_HashMapOffset       = 0x0030u;
constexpr std::uintptr_t kShield_DescPtrArrayOff     = 0x0048u;
constexpr std::uintptr_t kShield_RuntimeRowArrayOff  = 0x0058u;
constexpr std::uintptr_t kShield_RuntimeRowStride    = 0x0014u;
constexpr std::uintptr_t kShield_RowBrokenFlagOff    = 0x0002u;
constexpr std::uintptr_t kShield_RowCurValueOff      = 0x0004u;
constexpr std::uintptr_t kShield_CfgHashMapOffset    = 0x0068u;
constexpr std::uintptr_t kShield_CfgArrayPtrOff      = 0x00A8u;
constexpr std::uintptr_t kShield_CfgStride           = 0x0158u;
constexpr std::uintptr_t kShield_CfgMaxValueOff      = 0x004Cu;
constexpr std::uintptr_t kEntityDesc_TypeHashOff     = 0x0000u;
constexpr std::uintptr_t kEntityDesc_EntityIdOff     = 0x0008u;
// 证据: 0x005031AF (mov r10,[rax+0xF14218]), 0x005031C7 (imul eax,edx,0x1E), 0x0050320C..0x00503219
constexpr std::uintptr_t kEntityRoot_ShieldStaticDlPtr = 0xF14218u;
constexpr std::uint32_t  kShieldStaticDl_BucketCount   = 0x1Eu;
constexpr std::uintptr_t kShieldStaticDl_ArrayOffset   = 0x01E0u;
constexpr std::uintptr_t kShieldStaticDl_RecordStride  = 0x0158u;

// --- AvatarManager (*0x02CE1EE0) 体力与所属玩家映射偏移 ---
// 证据: HudStamina @ 0x16A000F..0x16A05F5 & LookupStatModifier @ 0x106B683..0x106B73A:
//   哈希表位于 +0x00F8; 剩余体力比例 float 位于 +0x547894 + idx * 0x78;
//   操控该 Avatar 的 Player 网络 GOID 位于 +0x5478E4 + idx * 0x78
constexpr std::uintptr_t kAvatar_HashMapOffset       = 0x000F8u;
constexpr std::uintptr_t kAvatar_StaminaRowStride    = 0x00078u;
constexpr std::uintptr_t kAvatar_StaminaRatioOff     = 0x547894u;
constexpr std::uintptr_t kAvatar_OwnerPlayerNetIdOff = 0x5478E4u;

// --- InventoryComponent (*0x02CE18E8) 补给数量与静态上限偏移 ---
// 证据: GetMaxGrenades @ 0x09BFA2B..0x09BFABE, GetMaxStims @ 0x09BFB6C..0x09BFBE6,
//       StimRead @ 0x09C2E92, GrenadeRead @ 0x09B93D9, LookupInvStatic @ 0x05125FB..0x051266A:
//   运行时哈希表 +0x28; 描述符指针数组 +0x40; 装备行数组 +0x50 (stride 0x30, +0x28 throwable_hash);
//   补给计数数组 +0x58 (stride 0x08: +0x00 uint32_t grenades, +0x04 uint32_t stims);
//   静态配置哈希表 +0x68; 静态配置数组指针 +0xA8 (stride 0x90: +0x38 int32_t base_max_stims)
constexpr std::uintptr_t kInv_HashMapOffset          = 0x0028u;
constexpr std::uintptr_t kInv_DescPtrArrayOff        = 0x0040u;
constexpr std::uintptr_t kInv_EquipRowArrayOff       = 0x0050u;
constexpr std::uintptr_t kInv_CountsArrayOff         = 0x0058u;
constexpr std::uintptr_t kInv_StaticHashMapOff       = 0x0068u;
constexpr std::uintptr_t kInv_StaticCfgArrayOff      = 0x00A8u;
constexpr std::uintptr_t kInv_EquipRowStride         = 0x0030u;
constexpr std::uintptr_t kInv_EquipThrowableHashOff  = 0x0028u;
constexpr std::uintptr_t kInv_CountsRowStride        = 0x0008u;
constexpr std::uintptr_t kInv_StaticCfgBaseStimsOff  = 0x0038u;
constexpr std::uintptr_t kThrowCfg_BaseGrenadesOff   = 0x0068u;

// --- 角色被动属性修改器 (LookupStatModifier @ 0x106B650..0x106B88C, *0x02CE16A8) ---
// 证据: GetMaxStims @ 0x09BFBD9 (edx = 0x2875F44A 医疗甲治疗针上限修改器),
//       GetMaxGrenades @ 0x09BFAC1 (edx = 0xF6FA9626 工程甲手雷上限修改器),
//       LookupStatModifier @ 0x106B755..0x106B885:
//       哈希表位于 +0x938; 条目步长 0x44, 槽位索引位于 +0x9B0 (bit 0) 与 +0x9AC (bit 1);
//       句柄映射表 +0x30 (int32_t[]), 指针表 +0x20 (ModList*[]), ModList: +0x10 items(16B), +0x18 count
constexpr std::uint32_t  kStatHash_ExtraStims        = 0x2875F44Au;
constexpr std::uint32_t  kStatHash_ExtraGrenades     = 0xF6FA9626u;
constexpr std::uintptr_t kStatHost_ModListPtrArrOff  = 0x0020u;
constexpr std::uintptr_t kStatHost_HandleMapOff      = 0x0030u;
constexpr std::uintptr_t kStatHost_HashMapOff        = 0x0938u;
constexpr std::uintptr_t kStatHost_EntryStride       = 0x0044u;
constexpr std::uintptr_t kStatHost_SlotBOff          = 0x09ACu;
constexpr std::uintptr_t kStatHost_SlotAOff          = 0x09B0u;
// 证据: BoosterSelect @ 0x008828DB..0x00882990 & @ 0x00863EA8:
//   CustomizationManager (*0x02CE16A8): +0x08F0 uint32_t count (<=16), +0x0938 map,
//   +0x0A94 + idx * 0x40 (shl r8, 6; mov eax, [r8 + r11 + 0xA94]) uint32_t booster_id (1..20)
constexpr std::uintptr_t kStatHost_BoosterCountOff   = 0x08F0u;
constexpr std::uintptr_t kStatHost_BoosterRowsOff    = 0x0A94u;
constexpr std::uintptr_t kStatHost_BoosterRowStride  = 0x0040u;
constexpr std::uintptr_t kModList_ItemsPtrOff        = 0x0010u;
constexpr std::uintptr_t kModList_CountOff           = 0x0018u;

#pragma pack(push, 1)
// 证据: LookupStatModifier @ 0x106B820..0x106B829 & ApplyModifier @ 0x09BFAD9..0x09BFB37
struct RawStatModifierItem16 {
    std::uint32_t stat_hash; // +0x00 属性 ThinHash32
    std::uint32_t op_mode;   // +0x04 运算模式: 0=覆盖, 1/3=加法, 2=乘法
    float         value;     // +0x08 修正数值 (如医疗甲/工程甲为 +2.0f)
    std::uint32_t reserved;  // +0x0C 对齐填充
};
static_assert(sizeof(RawStatModifierItem16) == 0x10, "RawStatModifierItem16 必须为 16 字节");
#pragma pack(pop)

// --- helldivers2.exe UnitStorage (*0x01AB76F8) 偏移 ---
// 证据: helldivers2.exe ResolveUnit @ 0x000A06D0..0x000A0724:
//   index = raw & 0x3FFFFF, gen = (raw >> 22) & 0xFF
//   +0x88: UnitObject** units_ptr, +0x98: uint32_t capacity_count, +0xA0: uint8_t* generations_ptr
//   UnitObject + 0x08: uint32_t handle_witness (必须严格等于 unit_ref，杜绝单位池复用幽灵坐标)
//   UnitObject + 0x88: Matrix4x4* world_poses_ptr, 根骨骼平移向量位于 +0x30 (float x, y, z)
constexpr std::uintptr_t kUnitStorage_ObjectsPtrOff   = 0x0088u;
constexpr std::uintptr_t kUnitStorage_CountOff        = 0x0098u;
constexpr std::uintptr_t kUnitStorage_GensPtrOff      = 0x00A0u;
constexpr std::uintptr_t kUnitObject_HandleWitnessOff = 0x0008u;
constexpr std::uintptr_t kUnitObject_WorldPosesOff    = 0x0088u;
constexpr std::uintptr_t kPoseMatrix_TranslationOff   = 0x0030u;

// 单元测试专用模拟 helldivers2.exe 基址与 FRUI 开关存储
std::atomic<std::uintptr_t>& MockExeBaseStorage() noexcept {
    static std::atomic<std::uintptr_t> s_mock_exe_base{0};
    return s_mock_exe_base;
}

std::atomic<int>& MockFruiStateStorage() noexcept {
    static std::atomic<int> s_mock_frui_state{-1}; // -1=真实共享内存, 0=关闭, 1=打开
    return s_mock_frui_state;
}

#if defined(_WIN32)
struct FruiSharedMemCache {
    HANDLE        mapping{nullptr};
    const void*   view{nullptr};
    std::uint64_t last_probe_tick_ms{0};

    void Close() noexcept {
        if (view != nullptr) {
            ::UnmapViewOfFile(view);
            view = nullptr;
        }
        if (mapping != nullptr) {
            ::CloseHandle(mapping);
            mapping = nullptr;
        }
        last_probe_tick_ms = 0;
    }

    ~FruiSharedMemCache() {
        Close();
    }
};

FruiSharedMemCache& GetFruiCache() noexcept {
    static FruiSharedMemCache s_cache{};
    return s_cache;
}
#endif

[[nodiscard]] std::uint64_t GetMonotonicTimeMs() noexcept {
#if defined(_WIN32)
    return ::GetTickCount64();
#else
    return 0ULL;
#endif
}

// 真机前台窗口焦点 100ms 单调时钟无锁缓存：
//   bit 0     : is_foreground
//   bit 1     : valid
//   bits 2..63: sample_time_ms (GetTickCount64)
std::atomic<std::uint64_t>& ForegroundCachePackedStorage() noexcept {
    static std::atomic<std::uint64_t> s_fg_packed{0ULL};
    return s_fg_packed;
}

void ResetForegroundWindowCache() noexcept {
    ForegroundCachePackedStorage().store(0ULL, std::memory_order_relaxed);
}

struct SquadTransientCache {
    struct CachedSlotName {
        std::uint64_t  peer_id{0ULL};
        std::uintptr_t lobby_roster_ptr{0u};
        std::uint32_t  frames_since_refresh{0u};
        std::int32_t   level{0};
        bool           valid{false};
        char           name_utf8[sizeof(SquadMemberSnapshot::name_utf8)]{};
    };

    std::uintptr_t      world_ptr{0u};
    std::uintptr_t      name_world_ptr{0u};
    std::uint64_t       last_valid_time_ms{0ULL};
    std::uint32_t       consecutive_miss_ticks{0u};
    std::int32_t        squad_count{0};
    SquadMemberSnapshot squad[kMaxSquadMembers]{};
    CachedSlotName      slot_names[kMaxSquadMembers]{};
    std::uint64_t       last_input_frame_seq{0ULL};
    std::uint64_t       last_input_sample_ms{0ULL};

    void ClearGraceState() noexcept {
        world_ptr              = 0u;
        last_valid_time_ms     = 0ULL;
        consecutive_miss_ticks = 0u;
        squad_count            = 0;
        for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
            squad[s]            = SquadMemberSnapshot{};
            squad[s].slot_index = static_cast<std::int32_t>(s);
        }
    }

    void ClearNameCache() noexcept {
        name_world_ptr = 0u;
        for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
            slot_names[s] = CachedSlotName{};
        }
    }

    void Clear() noexcept {
        ClearGraceState();
        ClearNameCache();
        last_input_frame_seq = 0ULL;
        last_input_sample_ms = 0ULL;
    }
};

SquadTransientCache& GetSquadTransientCache() noexcept {
    static SquadTransientCache s_cache{};
    return s_cache;
}

// 无锁 C++20 严格内存模型零 UB 原子词 SeqLock 槽位，用于跨线程安全共享最近一次诊断快照
template <typename T>
class AtomicDiagSeqLock {
public:
    static_assert(std::is_trivially_copyable_v<T>, "AtomicDiagSeqLock 仅支持平凡可拷贝 POD");
    static constexpr std::size_t kWordCount = (sizeof(T) + sizeof(std::uint64_t) - 1u) / sizeof(std::uint64_t);

    void Store(const T& val) noexcept {
        std::uint64_t buf[kWordCount]{};
        std::memcpy(buf, &val, sizeof(T));
        const std::uint32_t s = seq_.load(std::memory_order_relaxed);
        seq_.store(s + 1u, std::memory_order_release);
        for (std::size_t i = 0; i < kWordCount; ++i) {
            words_[i].store(buf[i], std::memory_order_relaxed);
        }
        seq_.store(s + 2u, std::memory_order_release);
    }

    [[nodiscard]] T Load() const noexcept {
        std::uint64_t buf[kWordCount]{};
        for (int attempt = 0; attempt < 32; ++attempt) {
            const std::uint32_t s0 = seq_.load(std::memory_order_acquire);
            if ((s0 & 1u) != 0u) {
                continue;
            }
            for (std::size_t i = 0; i < kWordCount; ++i) {
                buf[i] = words_[i].load(std::memory_order_relaxed);
            }
            std::atomic_thread_fence(std::memory_order_acquire);
            const std::uint32_t s1 = seq_.load(std::memory_order_acquire);
            if (s0 == s1) {
                T out{};
                std::memcpy(&out, buf, sizeof(T));
                return out;
            }
        }
        T out{};
        std::memcpy(&out, buf, sizeof(T));
        return out;
    }

private:
    std::atomic<std::uint32_t>                     seq_{0u};
    std::array<std::atomic<std::uint64_t>, kWordCount> words_{};
};

AtomicDiagSeqLock<PhaseDiagnostics>& GetLastPhaseDiagSlot() noexcept {
    static AtomicDiagSeqLock<PhaseDiagnostics> s_slot{};
    return s_slot;
}

AtomicDiagSeqLock<PauseMenuProbeResult>& GetLastPauseProbeSlot() noexcept {
    static AtomicDiagSeqLock<PauseMenuProbeResult> s_slot{};
    return s_slot;
}

// 读取 MainContext (*0x02CE1508) + 0xAC29C 主运行阶段码（3=舰桥/靶场, 4=地面实战世界）
[[nodiscard]] bool ReadMainContextPhase(std::uint32_t& out_phase) noexcept {
    out_phase = 0u;
    if (GetGameDllBase() == 0u) {
        return false;
    }
    std::uintptr_t main_ctx = 0;
    if (!SafeReadGameGlobalPtr(squad_rva::kGameMainContextPtr, main_ctx)) {
        return false;
    }
    return SafeRead(main_ctx + kMainCtx_PhaseOffset, out_phase);
}

[[nodiscard]] bool IsMainContextInShipOrFiringRangePhase() noexcept {
    std::uint32_t main_phase = 0u;
    return ReadMainContextPhase(main_phase) && main_phase == kMainCtx_PhaseShipOrRange;
}

// 检测当前是否满足靶场实弹战斗门控（不依赖主阶段字段的内部指针判定，供 ReadGamePhase 复用）
[[nodiscard]] bool CheckFiringRangeLivePointers() noexcept {
    std::uintptr_t proj_sys = 0;
    if (!SafeReadGameGlobalPtr(squad_rva::kProjectileSystemPtr, proj_sys)) {
        return false;
    }
    std::uint8_t proj_live = 0u;
    if (!SafeRead(proj_sys + kProjSys_LiveFlagOffset, proj_live) || proj_live == 0u) {
        return false;
    }

    std::uintptr_t cam_mgr = 0;
    if (!SafeReadGameGlobalPtr(squad_rva::kCameraManagerPtr, cam_mgr)) {
        return false;
    }
    float cam_z = 0.0f;
    if (!SafeRead(cam_mgr + kCamMgr_PosZOffset, cam_z)) {
        return false;
    }
    return std::isfinite(cam_z) && cam_z > kFiringRangeMinCamZ;
}

// 从 SyncedHealthComponentManager (*0x02CE1E60) 读取联机同步真实生命值
[[nodiscard]] bool ReadSyncedHealthHp(
    std::uint32_t avatar_entity_id,
    std::uint32_t invalid_sentinel,
    std::int32_t& out_synced_hp) noexcept {
    out_synced_hp = 0;
    if (avatar_entity_id == invalid_sentinel) {
        return false;
    }

    std::uintptr_t synced_mgr = 0;
    if (!SafeReadGameGlobalPtr(squad_rva::kSyncedHealthComponentPtr, synced_mgr)) {
        return false;
    }

    std::uint32_t sh_idx = 0u;
    if (!SquadReader::LookupEcsDenseIndex(
            synced_mgr + kSyncedHealth_HashMapOffset,
            avatar_entity_id,
            invalid_sentinel,
            sh_idx)) {
        return false;
    }

    std::uintptr_t rows_ptr = 0;
    if (!SafeReadPtr(synced_mgr + kSyncedHealth_RowsPtrOff, rows_ptr)) {
        return false;
    }

    std::int32_t raw_hp = 0;
    const std::uintptr_t row_addr =
        rows_ptr + static_cast<std::uintptr_t>(sh_idx) * kSyncedHealth_RowStride + kSyncedHealth_CurHpOff;
    if (!SafeRead(row_addr, raw_hp)) {
        return false;
    }
    if (raw_hp < 0 || raw_hp > 100000) {
        return false;
    }

    out_synced_hp = raw_hp;
    return true;
}

[[nodiscard]] constexpr bool IsPowerOfTwoBounded(std::uint32_t cap) noexcept {
    return cap > 0u && cap <= kMaxHashMapCapacity && (cap & (cap - 1u)) == 0u;
}

// 读取 game.dll 全局无效实体 ID 哨兵值（默认 0xFFFFFFFFu）
[[nodiscard]] std::uint32_t ReadInvalidEntitySentinel() noexcept {
    const std::uintptr_t addr = ResolveGameRva(squad_rva::kInvalidEntitySentinel0);
    if (addr == 0) {
        return 0xFFFFFFFFu;
    }
    return SafeReadValue<std::uint32_t>(addr, 0xFFFFFFFFu);
}

// 读取 UiScreenManager 当前活跃屏幕类型：优先检查栈顶有效节点，否则返回主屏幕类型
[[nodiscard]] bool ReadActiveUiScreenTypes(
    std::uint32_t& out_root_screen,
    std::uint32_t& out_top_screen) noexcept {
    out_root_screen = 0u;
    out_top_screen  = 0u;

    std::uintptr_t ui_mgr = 0;
    if (!SafeReadGameGlobalPtr(squad_rva::kUiScreenManagerPtr, ui_mgr)) {
        return false;
    }

    out_root_screen = SafeReadValue<std::uint32_t>(ui_mgr + kUiMgr_CurrentTypeOffset, 0u);
    out_top_screen  = out_root_screen;

    std::uintptr_t top_node = 0;
    if (SafeReadPtr(ui_mgr + kUiMgr_TopNodePtrOffset, top_node)) {
        const std::uint32_t node_state =
            SafeReadValue<std::uint32_t>(top_node + kUiNode_StateOffset, 0xFFu);
        if (node_state <= 1u) {
            out_top_screen =
                SafeReadValue<std::uint32_t>(top_node + kUiNode_ScreenTypeOffset, out_root_screen);
        }
    }
    return true;
}

[[nodiscard]] constexpr bool IsLoadingScreenType(std::uint32_t screen_type) noexcept {
    return screen_type == kUiScreen_Load || screen_type == kUiScreen_Join;
}

[[nodiscard]] constexpr bool IsPostMissionScreenType(std::uint32_t screen_type) noexcept {
    return screen_type == kUiScreen_MissionSummary || screen_type == kUiScreen_MissionEnd;
}

[[nodiscard]] constexpr bool IsStartupMenuScreenType(std::uint32_t screen_type) noexcept {
    return screen_type == kUiScreen_Agreement ||
           (screen_type >= kUiScreen_InitialLang && screen_type <= kUiScreen_InitialFirst);
}

// 仅拦截 .rdata @ 0x02061C50 (0..34) 实锤的全屏菜单/终端/绑定/设置/阻塞错误弹窗屏幕，
// 严格排除 0(None)、4(TutorialIntro)、9/10(MissionSummary/End)、12/13(Load/Join)、
// 14(InGame)、24(Hologram)、31(Reward) 与越界值，杜绝拾取/战术提示误判暂停。
[[nodiscard]] constexpr bool IsFullscreenMenuScreenType(std::uint32_t screen_type) noexcept {
    return screen_type == kUiScreen_Agreement ||
           screen_type == kUiScreen_Armory ||
           screen_type == kUiScreen_Credits ||
           (screen_type >= kUiScreen_Store && screen_type <= kUiScreen_ServerBrowser) ||
           screen_type == kUiScreen_Loadout ||
           screen_type == kUiScreen_Bindings ||
           screen_type == kUiScreen_BrightnessSettings ||
           (screen_type >= kUiScreen_InitialLang && screen_type <= kUiScreen_InitialFirst) ||
           (screen_type >= kUiScreen_DisconnectPopup && screen_type <= kUiScreen_GameUpdatePopup) ||
           screen_type == kUiScreen_NameShip ||
           screen_type == kUiScreen_PatchNotesPopup ||
           screen_type == kUiScreen_DemocracyStation ||
           screen_type == kUiScreen_WeaponCustom;
}

// 依据 .rdata @ 0x02065390 (MenuPresenterType 0..52, 53=Count) 精确白名单拦截阻塞性全屏/暂停/设置/绑定/终端模态：
// 严格排除 0(None)、2..4/24..25(Loading/Load/Join)、13/23(MissionEnd/Summary)、15(Hologram)、
// 17(TutorialOutro)、34(OldReward)、39..52(Debug*) 及 >=53 越界脏值。
[[nodiscard]] constexpr bool IsBlockingMenuPresenter(std::uint32_t modal_primary) noexcept {
    return modal_primary == kModalMenu_Main ||
           (modal_primary >= kModalMenu_Armory && modal_primary <= kModalMenu_AcqSuperstore) ||
           modal_primary == kModalMenu_Loadout ||
           modal_primary == kModalMenu_DemocracyStation ||
           (modal_primary >= kModalMenu_InitialSettings && modal_primary <= kModalMenu_WeaponCustom) ||
           (modal_primary >= kModalMenu_Bindings && modal_primary <= kModalMenu_OldInitialConsent) ||
           (modal_primary >= kModalMenu_OldBrightness && modal_primary <= kModalMenu_OldAgreement);
}

[[nodiscard]] constexpr bool IsPostMissionMenuPresenter(std::uint32_t modal_primary) noexcept {
    return modal_primary == kModalMenu_MissionEnd || modal_primary == kModalMenu_MissionSummary;
}

// 依据 .rdata @ 0x02065890 (PopupPresenterType 0..15, 16=Count) 精确白名单拦截阻塞性确认/错误弹窗：
// 拦截 1(Exit), 2(Disconnect), 3(NetworkError), 4(Generic), 5(GameUpdateAvailable),
// 6(PatchNotes), 11(Purchase), 12(LinkAccount), 15(EosError)；
// 放行 0(None), 7(UnlockDifficulty), 8(ItemReceived), 9(RewardOrder), 10(Onboarding),
// 13(WeaponCustomizationUnlock), 14(Motd) 等非阻塞奖励/引导提示及 >=16 越界值。
[[nodiscard]] constexpr bool IsBlockingPopupPresenter(std::uint32_t modal_secondary) noexcept {
    return (modal_secondary >= kModalPopup_Exit && modal_secondary <= kModalPopup_PatchNotes) ||
           modal_secondary == kModalPopup_Purchase ||
           modal_secondary == kModalPopup_LinkAccount ||
           modal_secondary == kModalPopup_EosError;
}

// 通过 EntitySystemRoot::network_map 将网络同步 GOID 解析为 24B EntityDescriptor
// 证据: 0x0E69CA0..0x0E69CB1 仅将 0x7FFF 视为无效 GOID 哨兵
[[nodiscard]] bool ResolveNetworkIdToDescriptor(
    std::uintptr_t entity_root,
    std::uint32_t network_id,
    RawEntityDescriptor24& out_desc) noexcept {
    out_desc = RawEntityDescriptor24{};
    if (!IsCanonicalUserAddress(entity_root) || network_id == kInvalidNetworkGoid) {
        return false;
    }

    std::uint32_t desc_idx = 0;
    if (!SquadReader::LookupEcsDenseIndex(
            entity_root + kEntityRoot_NetworkMapOff,
            network_id,
            kInvalidNetworkGoid,
            desc_idx)) {
        return false;
    }

    const std::uintptr_t desc_addr =
        entity_root + kEntityRoot_DescriptorsOff +
        static_cast<std::uintptr_t>(desc_idx) * kEntityDesc_Stride;
    if (!SafeRead(desc_addr, out_desc)) {
        return false;
    }
    // 回读校验: 描述符 +0x10 network_id 必须与查询键一致（对应原版 "descriptor key mismatch"），
    // 防止切图期间旧哈希表残留把数据映射到错误实体
    if (out_desc.network_id != network_id) {
        out_desc = RawEntityDescriptor24{};
        return false;
    }
    // 过滤未填充的全零空描述符槽位
    return !(out_desc.type_hash == 0ULL && out_desc.entity_id == 0u &&
             out_desc.unit_ref == 0u && out_desc.flags == 0u);
}

// 在 DataLibrary 固定模数开放寻址静态哈希表中按 64 位类型哈希查找记录索引
// 证据: 0x05120E0 (模 0xAC) 与 0x0515370 (模 0x5C) 桶布局均为 {uint64_t hash, uint32_t index, uint32_t pad}
[[nodiscard]] bool LookupFixedModuloDlTable(
    std::uintptr_t table_base,
    std::uint64_t type_hash,
    std::uint32_t bucket_count,
    std::uintptr_t array_offset,
    std::uintptr_t record_stride,
    std::uintptr_t& out_record_addr) noexcept {
    out_record_addr = 0;
    if (!IsCanonicalUserAddress(table_base) || type_hash == 0ULL || bucket_count == 0u) {
        return false;
    }

    #pragma pack(push, 1)
    struct DlHashBucket16 {
        std::uint64_t key_hash;
        std::uint32_t record_index;
        std::uint32_t pad;
    };
    #pragma pack(pop)
    static_assert(sizeof(DlHashBucket16) == 16, "DlHashBucket16 必须为 16 字节");

    // 证据: 0x005120F6 (movabs 0xBE82FA0BE82FA0BF; mul rcx; shr rdx,7; imul 0xAC) 与
    //       0x00515386 (movabs 0x642C8590B21642C9 ... imul 0x5C) 均为完整 64 位哈希取模
    std::uint32_t bucket = static_cast<std::uint32_t>(type_hash % bucket_count);
    const std::uint32_t max_steps = std::min(bucket_count, kMaxHashProbeSteps);

    for (std::uint32_t step = 0; step < max_steps; ++step) {
        DlHashBucket16 entry{};
        const std::uintptr_t bucket_addr =
            table_base + static_cast<std::uintptr_t>(bucket) * sizeof(DlHashBucket16);
        if (!SafeRead(bucket_addr, entry)) {
            return false;
        }
        if (entry.key_hash == type_hash) {
            if (entry.record_index > 65536u) {
                return false;
            }
            out_record_addr =
                table_base + array_offset +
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

// 在单个 ModList 对象 (+0x10 items, +0x18 count) 中查找匹配 stat_hash 的修改器项
[[nodiscard]] bool SearchModListForHash(
    std::uintptr_t stat_host,
    std::uint32_t slot_id,
    std::uint32_t stat_hash,
    RawStatModifierItem16& out_item) noexcept {
    if (slot_id == 0u || slot_id > 4096u) {
        return false;
    }

    const std::int32_t handle_idx = SafeReadValue<std::int32_t>(
        stat_host + kStatHost_HandleMapOff + static_cast<std::uintptr_t>(slot_id) * sizeof(std::int32_t),
        -1);
    if (handle_idx < 0 || handle_idx > 4096) {
        return false;
    }

    std::uintptr_t ptr_array = 0;
    if (!SafeReadPtr(stat_host + kStatHost_ModListPtrArrOff, ptr_array)) {
        return false;
    }

    std::uintptr_t mod_list = 0;
    if (!SafeReadPtr(ptr_array + static_cast<std::uintptr_t>(handle_idx) * sizeof(std::uintptr_t), mod_list)) {
        return false;
    }

    const std::uint32_t count = SafeReadValue<std::uint32_t>(mod_list + kModList_CountOff, 0u);
    if (count == 0u) {
        return false;
    }

    std::uintptr_t items_ptr = 0;
    if (!SafeReadPtr(mod_list + kModList_ItemsPtrOff, items_ptr)) {
        return false;
    }

    const std::uint32_t clamped_count = std::min(count, kMaxStatModifierEntries);
    for (std::uint32_t i = 0; i < clamped_count; ++i) {
        RawStatModifierItem16 item{};
        if (!SafeRead(items_ptr + static_cast<std::uintptr_t>(i) * sizeof(RawStatModifierItem16), item)) {
            return false;
        }
        if (item.stat_hash == stat_hash) {
            out_item = item;
            return true;
        }
    }
    return false;
}

// 纯内存复现 LookupStatModifier (0x106B650..0x106B88C) 并应用护甲被动属性加成
// 证据: GetMaxGrenades @ 0x09BFACF..0x09BFB39, GetMaxStims @ 0x09BFBE9..0x09BFC5F
[[nodiscard]] std::int32_t ApplyCharacterStatModifier(
    std::uint32_t avatar_entity_id,
    std::uint32_t fallback_player_entity_id,
    std::uintptr_t avatar_mgr,
    std::uintptr_t entity_root,
    std::uint32_t invalid_sentinel,
    std::uint32_t stat_hash,
    std::int32_t base_value) noexcept {
    if (base_value <= 0) {
        return base_value;
    }

    // 第一步: 按 0x106B679..0x106B747 逻辑，优先将 avatar_entity_id 解析为所属 player_entity_id
    std::uint32_t target_entity_id = avatar_entity_id;
    if (IsCanonicalUserAddress(avatar_mgr) && IsCanonicalUserAddress(entity_root) &&
        avatar_entity_id != invalid_sentinel) {
        std::uint32_t avatar_idx = 0;
        if (SquadReader::LookupEcsDenseIndex(
                avatar_mgr + kAvatar_HashMapOffset,
                avatar_entity_id,
                invalid_sentinel,
                avatar_idx)) {
            const std::uint32_t owner_net_id = SafeReadValue<std::uint32_t>(
                avatar_mgr + kAvatar_OwnerPlayerNetIdOff +
                    static_cast<std::uintptr_t>(avatar_idx) * kAvatar_StaminaRowStride,
                kInvalidNetworkGoid);
            RawEntityDescriptor24 player_desc{};
            if (ResolveNetworkIdToDescriptor(entity_root, owner_net_id, player_desc) &&
                player_desc.entity_id != invalid_sentinel) {
                target_entity_id = player_desc.entity_id;
            }
        }
    }
    if ((target_entity_id == invalid_sentinel || target_entity_id == avatar_entity_id) &&
        fallback_player_entity_id != invalid_sentinel) {
        target_entity_id = fallback_player_entity_id;
    }

    std::uintptr_t stat_host = 0;
    if (!SafeReadGameGlobalPtr(squad_rva::kCharacterStatModHostPtr, stat_host)) {
        return base_value;
    }

    std::uint32_t host_idx = 0;
    if (!SquadReader::LookupEcsDenseIndex(
            stat_host + kStatHost_HashMapOff,
            target_entity_id,
            invalid_sentinel,
            host_idx)) {
        return base_value;
    }

    const std::uintptr_t entry_offset =
        static_cast<std::uintptr_t>(host_idx) * kStatHost_EntryStride;
    const std::uint32_t slot_a =
        SafeReadValue<std::uint32_t>(stat_host + kStatHost_SlotAOff + entry_offset, 0u);
    const std::uint32_t slot_b =
        SafeReadValue<std::uint32_t>(stat_host + kStatHost_SlotBOff + entry_offset, 0u);

    RawStatModifierItem16 mod_item{};
    bool found = SearchModListForHash(stat_host, slot_a, stat_hash, mod_item);
    if (!found) {
        found = SearchModListForHash(stat_host, slot_b, stat_hash, mod_item);
    }
    if (!found || !std::isfinite(mod_item.value) || mod_item.value <= 0.0f || mod_item.value > 100.0f) {
        return base_value;
    }

    // 证据: 0x09BFAE6..0x09BFB39 & 0x09BFC00..0x09BFC5F
    //   op_mode == 0          -> 直接覆盖: (int)value
    //   op_mode == 1 或 3     -> 整数相加: base + (int)value (如医疗甲 +2 针, 工程甲 +2 雷)
    //   op_mode == 2          -> 浮点相乘后向零截断: (int)(base * value)
    //                            (0x009BFC34 cvtsi2ss; 0x009BFC39 mulss; 0x009BFC3D cvttss2si)
    std::int32_t result = base_value;
    if (mod_item.op_mode == 0u) {
        result = static_cast<std::int32_t>(mod_item.value);
    } else if (mod_item.op_mode == 1u || mod_item.op_mode == 3u) {
        result = base_value + static_cast<std::int32_t>(mod_item.value);
    } else if (mod_item.op_mode == 2u) {
        result = static_cast<std::int32_t>(static_cast<float>(base_value) * mod_item.value);
    }
    return std::clamp(result, 1, 99);
}

// 读取角色生命值、生命上限、存活标志与直接挂载的护盾值
// 联机增强: 对非本机队友优先采用 SyncedHealthComponentManager (*0x02CE1E60) 同步血量，
//           彻底杜绝非房主客户端队友血量恒满或卡死；本机角色以 HealthComponent 为主、SyncedHealth 兜底。
void ReadHealthAndShieldState(
    std::uint32_t avatar_entity_id,
    std::uint32_t invalid_sentinel,
    bool is_local,
    std::uint32_t player_lifecycle,
    SquadMemberSnapshot& io_member) noexcept {
    io_member.hp         = 0.0f;
    io_member.hp_max     = kDefaultHelldiverMaxHp;
    io_member.is_alive   = false;
    io_member.shield     = 0.0f;
    io_member.shield_max = 0.0f;

    if (avatar_entity_id == invalid_sentinel) {
        return;
    }

    // 1. HealthComponent (*0x02CE1838) 读取本地主血量、上限与死亡态
    bool          has_health_comp = false;
    std::int32_t  cur_hp_i32      = 0;
    std::int32_t  max_hp_i32      = static_cast<std::int32_t>(kDefaultHelldiverMaxHp);
    std::uint32_t death_state     = 0u;

    std::uintptr_t health_mgr = 0;
    if (SafeReadGameGlobalPtr(squad_rva::kHealthComponentPtr, health_mgr)) {
        std::uint32_t hp_idx = 0;
        if (SquadReader::LookupEcsDenseIndex(
                health_mgr + kHealth_HashMapOffset,
                avatar_entity_id,
                invalid_sentinel,
                hp_idx)) {
            std::uintptr_t state_arr = 0;
            if (SafeReadPtr(health_mgr + kHealth_StateArrayPtrOff, state_arr)) {
                const std::uintptr_t state_base =
                    state_arr + static_cast<std::uintptr_t>(hp_idx) * kHealth_StateStride;
                if (SafeRead(state_base + kHealth_StateCurHpOff, cur_hp_i32)) {
                    has_health_comp = true;
                }
                death_state =
                    SafeReadValue<std::uint32_t>(state_base + kHealth_StateDeathOff, 0u);

                std::uintptr_t ext_arr = 0;
                if (SafeReadPtr(health_mgr + kHealth_ExtArrayPtrOff, ext_arr)) {
                    const std::uintptr_t ext_base =
                        ext_arr + static_cast<std::uintptr_t>(hp_idx) * kHealth_ExtStride;
                    const std::int32_t cand_max =
                        SafeReadValue<std::int32_t>(ext_base + kHealth_ExtMaxHpOff, 0);
                    if (cand_max > 0 && cand_max <= 100000) {
                        max_hp_i32 = cand_max;
                    }
                }
            }
        }
    }

    // 1.5 SyncedHealthComponentManager (*0x02CE1E60) 联机同步真实血量校验/优先路径
    //     非房主客户端上队友的 HealthComponent 常恒满不降，SyncedHealth 为权威网络同步源
    std::int32_t synced_hp_i32 = 0;
    const bool has_synced_hp = ReadSyncedHealthHp(avatar_entity_id, invalid_sentinel, synced_hp_i32);

    bool hp_resolved = false;
    std::int32_t final_hp_i32 = 0;
    if (!is_local && has_synced_hp) {
        // 联机队友优先采信 SyncedHealth（若存在有效 HealthComponent 上限则验证 <= max_hp，避免越界脏值）
        if (!has_health_comp || (synced_hp_i32 >= 0 && synced_hp_i32 <= max_hp_i32)) {
            final_hp_i32 = synced_hp_i32;
            hp_resolved  = true;
        }
    }
    if (!hp_resolved && has_health_comp) {
        final_hp_i32 = cur_hp_i32;
        hp_resolved  = true;
    }
    if (!hp_resolved && has_synced_hp) {
        // 本机角色或队友 HealthComponent 暂未就绪时的权威回退
        final_hp_i32 = synced_hp_i32;
        hp_resolved  = true;
    }

    if (hp_resolved) {
        const bool pm_dead = (player_lifecycle == 2u);
        const bool is_dead = pm_dead || (death_state >= 2u);
        const float safe_cur_hp = is_dead
            ? 0.0f
            : static_cast<float>(std::clamp(final_hp_i32, 0, 100000));
        float safe_max_hp = static_cast<float>(max_hp_i32);
        if (!std::isfinite(safe_max_hp) || safe_max_hp <= 0.0f) {
            safe_max_hp = kDefaultHelldiverMaxHp;
        }
        if (safe_cur_hp > safe_max_hp) {
            safe_max_hp = safe_cur_hp;
        }

        io_member.hp       = safe_cur_hp;
        io_member.hp_max   = safe_max_hp;
        io_member.is_alive = !is_dead && (final_hp_i32 > 0);
    }

    // 2. ShieldComponent (*0x02CE17D8) - 若潜兵实体直接挂载护盾状态则安全提取
    //    运行时行 (+0x58, stride 20) 与配置行 (+0xA8, stride 0x158) 使用两套独立索引，严禁混用
    std::uintptr_t shield_mgr = 0;
    if (SafeReadGameGlobalPtr(squad_rva::kShieldComponentPtr, shield_mgr)) {
        std::uint32_t sh_idx = 0;
        if (SquadReader::LookupEcsDenseIndex(
                shield_mgr + kShield_HashMapOffset,
                avatar_entity_id,
                invalid_sentinel,
                sh_idx)) {
            // 2.1 运行时行: +0x02 u8 破盾标志, +0x04 f32 当前值 (0x0169F0D7..0x0169F0F4)
            std::uintptr_t row_arr = 0;
            float cur_sh = 0.0f;
            bool  row_ok = false;
            if (SafeReadPtr(shield_mgr + kShield_RuntimeRowArrayOff, row_arr)) {
                const std::uintptr_t row_base =
                    row_arr + static_cast<std::uintptr_t>(sh_idx) * kShield_RuntimeRowStride;
                std::uint8_t broken = 0xFFu;
                if (SafeRead(row_base + kShield_RowBrokenFlagOff, broken) &&
                    SafeRead(row_base + kShield_RowCurValueOff, cur_sh)) {
                    row_ok = true;
                    if (broken != 0u || !std::isfinite(cur_sh) || cur_sh < 0.0f) {
                        cur_sh = 0.0f;
                    }
                }
            }

            // 2.2 配置行: 以描述符 entity_id 查配置哈希 (+0x68)，未命中则按类型哈希回退静态表
            float max_sh = 0.0f;
            std::uintptr_t desc_arr = 0;
            std::uintptr_t desc_ptr = 0;
            if (row_ok &&
                SafeReadPtr(shield_mgr + kShield_DescPtrArrayOff, desc_arr) &&
                SafeReadPtr(desc_arr + static_cast<std::uintptr_t>(sh_idx) * sizeof(std::uintptr_t), desc_ptr)) {
                std::uintptr_t cfg_record = 0;
                const std::uint32_t cfg_key =
                    SafeReadValue<std::uint32_t>(desc_ptr + kEntityDesc_EntityIdOff, invalid_sentinel);
                std::uint32_t cfg_idx = 0;
                std::uintptr_t cfg_arr = 0;
                if (SquadReader::LookupEcsDenseIndex(
                        shield_mgr + kShield_CfgHashMapOffset,
                        cfg_key,
                        invalid_sentinel,
                        cfg_idx) &&
                    SafeReadPtr(shield_mgr + kShield_CfgArrayPtrOff, cfg_arr)) {
                    cfg_record = cfg_arr + static_cast<std::uintptr_t>(cfg_idx) * kShield_CfgStride;
                } else {
                    const std::uint64_t type_hash =
                        SafeReadValue<std::uint64_t>(desc_ptr + kEntityDesc_TypeHashOff, 0ULL);
                    std::uintptr_t entity_root = 0;
                    std::uintptr_t static_tbl  = 0;
                    if (SafeReadGameGlobalPtr(squad_rva::kEntitySystemRootPtr, entity_root) &&
                        SafeReadPtr(entity_root + kEntityRoot_ShieldStaticDlPtr, static_tbl)) {
                        (void)LookupFixedModuloDlTable(
                            static_tbl, type_hash,
                            kShieldStaticDl_BucketCount,
                            kShieldStaticDl_ArrayOffset,
                            kShieldStaticDl_RecordStride,
                            cfg_record);
                    }
                }
                if (cfg_record != 0) {
                    float cand_max = 0.0f;
                    if (SafeRead(cfg_record + kShield_CfgMaxValueOff, cand_max) &&
                        std::isfinite(cand_max) && cand_max > 0.0f && cand_max <= 50000.0f) {
                        max_sh = cand_max;
                    }
                }
            }

            if (row_ok && max_sh > 0.0f) {
                io_member.shield_max = max_sh;
                io_member.shield     = std::clamp(cur_sh, 0.0f, max_sh);
            }
        }
    }
}

// 读取角色剩余体力比例 [0.0f, 1.0f]
void ReadStaminaState(
    std::uint32_t avatar_entity_id,
    std::uintptr_t avatar_mgr,
    std::uint32_t invalid_sentinel,
    SquadMemberSnapshot& io_member) noexcept {
    if (!io_member.is_alive) {
        io_member.stamina_ratio = 0.0f;
        return;
    }
    io_member.stamina_ratio = 1.0f;

    if (!IsCanonicalUserAddress(avatar_mgr) || avatar_entity_id == invalid_sentinel) {
        return;
    }

    std::uint32_t av_idx = 0;
    if (!SquadReader::LookupEcsDenseIndex(
            avatar_mgr + kAvatar_HashMapOffset,
            avatar_entity_id,
            invalid_sentinel,
            av_idx)) {
        return;
    }

    const std::uintptr_t ratio_addr =
        avatar_mgr + kAvatar_StaminaRatioOff +
        static_cast<std::uintptr_t>(av_idx) * kAvatar_StaminaRowStride;
    float raw_ratio = 1.0f;
    if (SafeRead(ratio_addr, raw_ratio) && std::isfinite(raw_ratio)) {
        io_member.stamina_ratio = std::clamp(raw_ratio, 0.0f, 1.0f);
    }
}

// 读取角色治疗针数量/上限与手雷数量/上限
// 安全约束：读取或校验失败时保持 stims/grenades == -1 且不提交正数上限，
// 防止 06 自动补给误判“0 针紧急补给”按 5，也杜绝 05 小队卡渲染假 0/4。
void ReadSuppliesState(
    std::uint32_t avatar_entity_id,
    std::uint32_t player_entity_id,
    std::uint64_t avatar_type_hash,
    std::uintptr_t avatar_mgr,
    std::uintptr_t entity_root,
    std::uint32_t invalid_sentinel,
    SquadMemberSnapshot& io_member) noexcept {
    io_member.stims             = -1;
    io_member.stims_max         = 0;
    io_member.grenades          = -1;
    io_member.grenades_max      = 0;
    io_member.throwable_hash      = 0ULL;
    io_member.throwable_icon_hash = 0ULL;
    io_member.throwable_max_raw   = 0u;

    if (avatar_entity_id == invalid_sentinel) {
        return;
    }

    std::uintptr_t inv_mgr = 0;
    if (!SafeReadGameGlobalPtr(squad_rva::kInventoryComponentPtr, inv_mgr)) {
        return;
    }

    std::uint32_t inv_idx = 0;
    if (!SquadReader::LookupEcsDenseIndex(
            inv_mgr + kInv_HashMapOffset,
            avatar_entity_id,
            invalid_sentinel,
            inv_idx)) {
        return;
    }

    // 1. 先读入局部临时变量：当前手雷数 (+0x00) 与当前治疗针数 (+0x04)
    // 证据: 0x09B93D9 ([inv+0x58] + idx*8) 与 0x09C2E92 ([inv+0x58] + idx*8 + 4)
    std::int32_t parsed_grenades = -1;
    std::int32_t parsed_stims    = -1;
    std::uintptr_t counts_arr = 0;
    if (SafeReadPtr(inv_mgr + kInv_CountsArrayOff, counts_arr)) {
        struct RawSupplyPair8 {
            std::int32_t grenades;
            std::int32_t stims;
        } pair{};
        if (SafeRead(counts_arr + static_cast<std::uintptr_t>(inv_idx) * kInv_CountsRowStride, pair)) {
            if (pair.grenades >= 0 && pair.grenades <= 99) {
                parsed_grenades = pair.grenades;
            }
            if (pair.stims >= 0 && pair.stims <= 99) {
                parsed_stims = pair.stims;
            }
        }
    }

    // 2. 仅当治疗针当前数量校验通过后，再解析上限并提交 stims / stims_max
    //    (0x09BFB4F -> 0x05125C0 / 0x05120E0: [cfg + 0x38])
    if (parsed_stims >= 0) {
        std::int32_t base_max_stims = kDefaultMaxStims;
        std::uintptr_t inv_static_cfg = 0;
        std::uint32_t static_idx = 0;
        if (SquadReader::LookupEcsDenseIndex(
                inv_mgr + kInv_StaticHashMapOff,
                avatar_entity_id,
                invalid_sentinel,
                static_idx)) {
            std::uintptr_t static_arr = 0;
            if (SafeReadPtr(inv_mgr + kInv_StaticCfgArrayOff, static_arr)) {
                inv_static_cfg =
                    static_arr + static_cast<std::uintptr_t>(static_idx) * kInvStaticDl_RecordStride;
            }
        }
        if (!IsCanonicalUserAddress(inv_static_cfg) && IsCanonicalUserAddress(entity_root)) {
            std::uint64_t lookup_hash = avatar_type_hash;
            if (lookup_hash == 0ULL) {
                std::uintptr_t desc_arr = 0;
                std::uintptr_t desc_ptr = 0;
                if (SafeReadPtr(inv_mgr + kInv_DescPtrArrayOff, desc_arr) &&
                    SafeReadPtr(desc_arr + static_cast<std::uintptr_t>(inv_idx) * sizeof(std::uintptr_t), desc_ptr)) {
                    lookup_hash = SafeReadValue<std::uint64_t>(desc_ptr, 0ULL);
                }
            }
            std::uintptr_t dl_table = 0;
            if (lookup_hash != 0ULL &&
                SafeReadPtr(entity_root + kEntityRoot_InvStaticDlPtr, dl_table)) {
                (void)LookupFixedModuloDlTable(
                    dl_table,
                    lookup_hash,
                    kInvStaticDl_BucketCount,
                    kInvStaticDl_ArrayOffset,
                    kInvStaticDl_RecordStride,
                    inv_static_cfg);
            }
        }
        if (IsCanonicalUserAddress(inv_static_cfg)) {
            const std::int32_t cfg_stims =
                SafeReadValue<std::int32_t>(inv_static_cfg + kInv_StaticCfgBaseStimsOff, 0);
            if (cfg_stims > 0 && cfg_stims <= 32) {
                base_max_stims = cfg_stims;
            }
        }

        // 叠加医疗甲被动加成 (0x2875F44A)
        base_max_stims = ApplyCharacterStatModifier(
            avatar_entity_id,
            player_entity_id,
            avatar_mgr,
            entity_root,
            invalid_sentinel,
            kStatHash_ExtraStims,
            base_max_stims);
        io_member.stims     = parsed_stims;
        io_member.stims_max = std::max({base_max_stims, parsed_stims, 1});
    }

    // 3. 解析投掷物类型哈希与基础手雷上限 (0x09BFA10 -> 0x0515370: [equip_row + 0x28] -> [throw_cfg + 0x68])
    //    仅当手雷当前数量校验通过后再提交 grenades / grenades_max
    std::int32_t base_max_grenades = kDefaultMaxGrenades;
    std::uintptr_t equip_rows = 0;
    if (IsCanonicalUserAddress(entity_root) &&
        SafeReadPtr(inv_mgr + kInv_EquipRowArrayOff, equip_rows)) {
        const std::uintptr_t row_addr =
            equip_rows + static_cast<std::uintptr_t>(inv_idx) * kInv_EquipRowStride;
        const std::uint64_t throwable_hash =
            SafeReadValue<std::uint64_t>(row_addr + kInv_EquipThrowableHashOff, 0ULL);
        io_member.throwable_hash = throwable_hash;
        if (throwable_hash != 0ULL) {
            const NativeIconDlSpecs dl_specs = GetOrResolveNativeIconDlSpecs(GetGameDllBase());
            io_member.throwable_icon_hash =
                ResolveWeaponOrThrowableNativeIcon(entity_root, throwable_hash, dl_specs);
        }
        std::uintptr_t throw_dl_table = 0;
        std::uintptr_t throw_cfg = 0;
        if (throwable_hash != 0ULL &&
            SafeReadPtr(entity_root + kEntityRoot_ThrowStaticDlPtr, throw_dl_table) &&
            LookupFixedModuloDlTable(
                throw_dl_table,
                throwable_hash,
                kThrowStaticDl_BucketCount,
                kThrowStaticDl_ArrayOffset,
                kThrowStaticDl_RecordStride,
                throw_cfg)) {
            const std::int32_t cfg_grenades =
                SafeReadValue<std::int32_t>(throw_cfg + kThrowCfg_BaseGrenadesOff, 0);
            if (cfg_grenades > 0 && cfg_grenades <= 64) {
                base_max_grenades           = cfg_grenades;
                io_member.throwable_max_raw = static_cast<std::uint32_t>(cfg_grenades);
            }
        }
    }

    if (parsed_grenades >= 0) {
        // 叠加工程甲被动加成 (0xF6FA9626)
        base_max_grenades = ApplyCharacterStatModifier(
            avatar_entity_id,
            player_entity_id,
            avatar_mgr,
            entity_root,
            invalid_sentinel,
            kStatHash_ExtraGrenades,
            base_max_grenades);
        io_member.grenades     = parsed_grenades;
        io_member.grenades_max = std::max({base_max_grenades, parsed_grenades, 1});
    }
}

// 读取玩家携带的强化剂编号 (1..20，对齐原版 BABoosters: CustomizationManager +0x8F0/+0x938/+0xA94)
void ReadPlayerBoosterState(
    std::uint32_t player_entity_id,
    std::uint32_t invalid_sentinel,
    SquadMemberSnapshot& io_member) noexcept {
    io_member.has_booster  = false;
    io_member.booster_id   = 0u;
    io_member.booster_hash = 0ULL;

    if (player_entity_id == invalid_sentinel) {
        return;
    }

    std::uintptr_t stat_host = 0;
    if (!SafeReadGameGlobalPtr(squad_rva::kCharacterStatModHostPtr, stat_host)) {
        return;
    }

    const std::uint32_t count =
        SafeReadValue<std::uint32_t>(stat_host + kStatHost_BoosterCountOff, 0u);
    if (count == 0u || count > 16u) {
        return;
    }

    std::uint32_t idx = 0u;
    if (!SquadReader::LookupEcsDenseIndex(
            stat_host + kStatHost_HashMapOff,
            player_entity_id,
            invalid_sentinel,
            idx) ||
        idx >= count) {
        return;
    }

    const std::uint32_t selected = SafeReadValue<std::uint32_t>(
        stat_host + kStatHost_BoosterRowsOff +
            static_cast<std::uintptr_t>(idx) * kStatHost_BoosterRowStride,
        0xFFFFFFFFu);
    if (selected >= 1u && selected <= 20u) {
        io_member.has_booster = true;
        io_member.booster_id  = selected;
    }
}

// 仅清空武器/背包/战略配备保留字段（换人/换受控单位/空槽防串用前任队友旧装备）
void ClearSquadEquipmentFields(SquadMemberSnapshot& member) noexcept {
    member.primary   = WeaponSlotSnapshot{};
    member.secondary = WeaponSlotSnapshot{};
    member.support   = WeaponSlotSnapshot{};
    member.backpack  = BackpackSnapshot{};
    for (auto& st : member.stratagems) {
        st = StratagemSlotSnapshot{};
    }
}

// 严格核验槽位前后是否仍为同一受控单位/同一玩家（任何换人、换体或空槽均判 false）
[[nodiscard]] bool IsSameSquadSlotIdentity(
    bool prev_valid,
    std::uint64_t prev_unit_ref,
    std::uint64_t prev_peer_id,
    bool cur_valid,
    std::uint64_t cur_unit_ref,
    std::uint64_t cur_peer_id) noexcept {
    if (!prev_valid || !cur_valid) {
        return false;
    }
    if (prev_peer_id != 0ULL && cur_peer_id != 0ULL && prev_peer_id != cur_peer_id) {
        return false;
    }
    const bool same_unit = (cur_unit_ref != 0ULL && prev_unit_ref == cur_unit_ref);
    const bool same_peer_when_no_unit =
        (cur_unit_ref == 0ULL && prev_unit_ref == 0ULL &&
         cur_peer_id != 0ULL && prev_peer_id == cur_peer_id);
    return same_unit || same_peer_when_no_unit;
}

// 清空或重置单个小队槽位（可选保留武器/背包/战略配备字段）
void ResetSquadMemberSlot(
    SquadMemberSnapshot& member,
    std::int32_t slot_index,
    bool preserve_equipment_fields) noexcept {
    if (!preserve_equipment_fields) {
        member            = SquadMemberSnapshot{};
        member.slot_index = slot_index;
        return;
    }

    member.valid             = false;
    member.is_local          = false;
    member.is_alive          = false;
    member.has_booster       = false;
    member.slot_index        = slot_index;
    std::memset(member.name_utf8, 0, sizeof(member.name_utf8));
    member.unit_ref          = 0ULL;
    member.peer_id           = 0ULL;
    member.booster_id        = 0u;
    member.throwable_max_raw = 0u;
    member.booster_hash        = 0ULL;
    member.throwable_hash      = 0ULL;
    member.throwable_icon_hash = 0ULL;
    member.level               = 0;
    member.world_pos_valid     = false;
    member.world_pos[0]      = 0.0f;
    member.world_pos[1]      = 0.0f;
    member.world_pos[2]      = 0.0f;
    member.hp                = 0.0f;
    member.hp_max            = kDefaultHelldiverMaxHp;
    member.shield            = 0.0f;
    member.shield_max        = 0.0f;
    member.stamina_ratio     = 1.0f;
    member.stims             = 0;
    member.stims_max         = kDefaultMaxStims;
    member.grenades          = 0;
    member.grenades_max      = kDefaultMaxGrenades;
}

// 仅回填小队核心状态字段（当 preserve_equipment_fields == true 时保留武器/背包/战略配备字段）
void CopySquadCoreFields(
    SquadMemberSnapshot& dst,
    const SquadMemberSnapshot& src) noexcept {
    dst.valid             = src.valid;
    dst.is_local          = src.is_local;
    dst.is_alive          = src.is_alive;
    dst.has_booster       = src.has_booster;
    dst.slot_index        = src.slot_index;
    std::memcpy(dst.name_utf8, src.name_utf8, sizeof(dst.name_utf8));
    dst.unit_ref          = src.unit_ref;
    dst.peer_id           = src.peer_id;
    dst.booster_id        = src.booster_id;
    dst.throwable_max_raw = src.throwable_max_raw;
    dst.booster_hash        = src.booster_hash;
    dst.throwable_hash      = src.throwable_hash;
    dst.throwable_icon_hash = src.throwable_icon_hash;
    dst.level               = src.level;
    dst.world_pos_valid     = src.world_pos_valid;
    dst.world_pos[0]      = src.world_pos[0];
    dst.world_pos[1]      = src.world_pos[1];
    dst.world_pos[2]      = src.world_pos[2];
    dst.hp                = src.hp;
    dst.hp_max            = src.hp_max;
    dst.shield            = src.shield;
    dst.shield_max        = src.shield_max;
    dst.stamina_ratio     = src.stamina_ratio;
    dst.stims             = src.stims;
    dst.stims_max         = src.stims_max;
    dst.grenades          = src.grenades;
    dst.grenades_max      = src.grenades_max;
}

} // namespace

// ============================================================================
// 2. SquadReader 公开接口实现
// ============================================================================

std::uintptr_t SquadReader::GetExeModuleBase() noexcept {
    const std::uintptr_t mock_base = MockExeBaseStorage().load(std::memory_order_acquire);
    if (mock_base != 0u) {
        return mock_base;
    }
    HMODULE hExe = ::GetModuleHandleW(L"helldivers2.exe");
    if (hExe == nullptr) {
        return 0u;
    }
    return reinterpret_cast<std::uintptr_t>(hExe);
}

void SquadReader::SetMockExeBaseForTesting(std::uintptr_t mock_exe_base) noexcept {
    MockExeBaseStorage().store(mock_exe_base, std::memory_order_release);
    ResetForegroundWindowCache();
}

bool SquadReader::LookupEcsDenseIndex(
    std::uintptr_t hash_map_addr,
    std::uint32_t entity_key,
    std::uint32_t invalid_sentinel,
    std::uint32_t& out_dense_index) noexcept {
    out_dense_index = 0u;
    if (!IsCanonicalUserAddress(hash_map_addr) || entity_key == invalid_sentinel) {
        return false;
    }

    RawEcsHashMapHeader hdr{};
    if (!SafeRead(hash_map_addr, hdr)) {
        return false;
    }
    if (!IsPowerOfTwoBounded(hdr.capacity) || !IsCanonicalUserAddress(hdr.slots_ptr)) {
        return false;
    }

    const std::uint32_t mask      = hdr.capacity - 1u;
    const std::uint32_t base_hash = entity_key * hdr.hash_mult;
    const std::uint32_t max_steps = std::min(hdr.capacity, kMaxHashProbeSteps);

    for (std::uint32_t step = 0; step < max_steps; ++step) {
        const std::uint32_t bucket = (base_hash + step) & mask;
        RawEcsHashSlot slot{};
        const std::uintptr_t slot_addr =
            hdr.slots_ptr + static_cast<std::uintptr_t>(bucket) * sizeof(RawEcsHashSlot);
        if (!SafeRead(slot_addr, slot)) {
            return false;
        }
        // 注意: 按 0x09BFA6C..0x09BFAFF 原生机器码语义，先检查 empty_key 终止探测（除非 key 恰好相同）
        if (slot.key == hdr.empty_key) {
            if (slot.key == entity_key && slot.dense_index >= 0) {
                out_dense_index = static_cast<std::uint32_t>(slot.dense_index);
                return true;
            }
            return false;
        }
        if (slot.key == entity_key) {
            if (slot.dense_index < 0 || static_cast<std::uint32_t>(slot.dense_index) >= kMaxHashMapCapacity) {
                return false;
            }
            out_dense_index = static_cast<std::uint32_t>(slot.dense_index);
            return true;
        }
    }
    return false;
}

bool SquadReader::ResolveUnitWorldPosition(
    std::uint32_t stingray_unit_ref,
    float (&out_pos)[3]) noexcept {
    out_pos[0] = 0.0f;
    out_pos[1] = 0.0f;
    out_pos[2] = 0.0f;

    if (stingray_unit_ref == 0u) {
        return false;
    }

    const std::uintptr_t exe_base = GetExeModuleBase();
    if (!IsCanonicalUserAddress(exe_base)) {
        return false;
    }

    // 证据: helldivers2.exe ResolveUnit @ 0x000A06D0..0x000A0724
    std::uintptr_t unit_storage = 0;
    if (!SafeReadPtr(exe_base + squad_rva::kExeUnitStorageGlobalPtr, unit_storage)) {
        return false;
    }

    const std::uint32_t index = stingray_unit_ref & 0x3FFFFFu;
    const std::uint8_t  gen   = static_cast<std::uint8_t>((stingray_unit_ref >> 22u) & 0xFFu);

    const std::uint32_t storage_count =
        SafeReadValue<std::uint32_t>(unit_storage + kUnitStorage_CountOff, 0u);
    if (index >= storage_count || storage_count > 0x400000u) {
        return false;
    }

    std::uintptr_t gens_ptr = 0;
    if (!SafeReadPtr(unit_storage + kUnitStorage_GensPtrOff, gens_ptr)) {
        return false;
    }

    std::uint8_t actual_gen = 0xFFu;
    if (!SafeRead(gens_ptr + static_cast<std::uintptr_t>(index), actual_gen) || actual_gen != gen) {
        return false;
    }

    std::uintptr_t objs_ptr = 0;
    if (!SafeReadPtr(unit_storage + kUnitStorage_ObjectsPtrOff, objs_ptr)) {
        return false;
    }

    std::uintptr_t unit_obj = 0;
    if (!SafeReadPtr(objs_ptr + static_cast<std::uintptr_t>(index) * sizeof(std::uintptr_t), unit_obj)) {
        return false;
    }

    // 强校验单位对象自证句柄 (*(uint32_t*)(unit_obj + 8) == unit_ref)，
    // 防止单位池槽位复用瞬间读到旧实体的幽灵坐标 (b26568081 纯只读双读防撕裂规范)
    std::uint32_t witness_before = 0u;
    if (!SafeRead(unit_obj + kUnitObject_HandleWitnessOff, witness_before) ||
        witness_before != stingray_unit_ref) {
        return false;
    }

    std::uintptr_t world_poses = 0;
    if (!SafeReadPtr(unit_obj + kUnitObject_WorldPosesOff, world_poses)) {
        return false;
    }

    float pos[3]{};
    if (!SafeRead(world_poses + kPoseMatrix_TranslationOff, pos)) {
        return false;
    }

    // 读后复核代数与句柄自证，确保读取坐标期间该单位未被回收重建
    std::uint8_t  gen_after     = 0xFFu;
    std::uint32_t witness_after = 0u;
    if (!SafeRead(gens_ptr + static_cast<std::uintptr_t>(index), gen_after) ||
        gen_after != gen ||
        !SafeRead(unit_obj + kUnitObject_HandleWitnessOff, witness_after) ||
        witness_after != stingray_unit_ref) {
        return false;
    }

    for (int k = 0; k < 3; ++k) {
        if (!std::isfinite(pos[k]) || std::fabs(pos[k]) > kMaxValidWorldCoordAbs) {
            return false;
        }
    }

    out_pos[0] = pos[0];
    out_pos[1] = pos[1];
    out_pos[2] = pos[2];
    return true;
}

bool SquadReader::IsInFiringRangeCombat() noexcept {
    if (!IsMainContextInShipOrFiringRangePhase()) {
        return false;
    }
    return CheckFiringRangeLivePointers();
}

void SquadReader::SetMockFiringRangeUiOpenForTesting(int state) noexcept {
    MockFruiStateStorage().store(state, std::memory_order_relaxed);
}

bool SquadReader::IsFiringRangeUiOpen() noexcept {
    // 严格限定仅在靶场/舰桥阶段 (MainContext + 0xAC29C == 3) 生效：
    // 普通星球实战 (MainContext + 0xAC29C == 4) 或上下文不可读时绝不放任 FRUI 误拦战斗 HUD。
    if (!IsMainContextInShipOrFiringRangePhase()) {
        return false;
    }

    const int mock_state = MockFruiStateStorage().load(std::memory_order_relaxed);
    if (mock_state >= 0) {
        return mock_state != 0;
    }
#if defined(_WIN32)
    // 离线单元测试模拟环境下不访问宿主系统共享内存
    if (MockExeBaseStorage().load(std::memory_order_relaxed) != 0u) {
        return false;
    }

    auto& cache = GetFruiCache();
    if (cache.view == nullptr) {
        const std::uint64_t now_ms = ::GetTickCount64();
        if (cache.last_probe_tick_ms != 0ULL &&
            now_ms >= cache.last_probe_tick_ms &&
            (now_ms - cache.last_probe_tick_ms) < kFruiOpenRetryIntervalMs) {
            return false;
        }
        cache.last_probe_tick_ms = now_ms;

        if (cache.mapping == nullptr) {
            cache.mapping = ::OpenFileMappingW(
                FILE_MAP_READ, FALSE, L"Local\\HD2_FiringRange_UiState_v1");
            if (cache.mapping == nullptr) {
                return false;
            }
        }
        cache.view = ::MapViewOfFile(cache.mapping, FILE_MAP_READ, 0, 0, 16);
        if (cache.view == nullptr) {
            ::CloseHandle(cache.mapping);
            cache.mapping = nullptr;
            return false;
        }
    }

    std::uint32_t header[3]{};
    std::memcpy(header, cache.view, sizeof(header));
    return header[0] == kFruiMagicTag && header[2] != 0u;
#else
    return false;
#endif
}

void SquadReader::ResetTransientCache() noexcept {
    GetSquadTransientCache().Clear();
    ResetForegroundWindowCache();
}

void SquadReader::Reset() noexcept {
    ResetTransientCache();
    ResetNativeIconDlCache();
    GetLastPhaseDiagSlot().Store(PhaseDiagnostics{});
    GetLastPauseProbeSlot().Store(PauseMenuProbeResult{});
#if defined(_WIN32)
    GetFruiCache().Close();
#endif
}

PhaseDiagnostics SquadReader::GetLastPhaseDiagnostics() noexcept {
    return GetLastPhaseDiagSlot().Load();
}

GamePhase SquadReader::ReadGamePhase(PhaseDiagnostics& out_diag) noexcept {
    out_diag = PhaseDiagnostics{};

    const auto commit_phase = [&](GamePhase p) noexcept -> GamePhase {
        out_diag.phase = p;
        GetLastPhaseDiagSlot().Store(out_diag);
        return p;
    };

    // 1. 版本锁未通过或 game.dll 未加载时严格返回 Unknown
    if (GetGameDllBase() == 0u) {
        return commit_phase(GamePhase::Unknown);
    }

    // 2. 读取主实例上下文阶段码 (MainContext + 0xAC29C)
    std::uintptr_t main_ctx = 0;
    if (!SafeReadGameGlobalPtr(squad_rva::kGameMainContextPtr, main_ctx)) {
        return commit_phase(GamePhase::Unknown);
    }

    const std::uint32_t main_phase =
        SafeReadValue<std::uint32_t>(main_ctx + kMainCtx_PhaseOffset, 0u);
    out_diag.main_ctx_phase = main_phase;
    if (main_phase == 0u) {
        return commit_phase(GamePhase::Unknown);
    }

    // 3. 读取 UI 屏幕栈状态与 PresenterManager 主模态，辅助判定加载页、初始菜单与结算页
    std::uint32_t root_screen = 0u;
    std::uint32_t top_screen  = 0u;
    const bool has_ui_screen  = ReadActiveUiScreenTypes(root_screen, top_screen);
    out_diag.has_ui_screen    = has_ui_screen;
    out_diag.root_screen      = root_screen;
    out_diag.top_screen       = top_screen;

    std::uintptr_t modal_mgr = 0;
    if (SafeReadGameGlobalPtr(squad_rva::kUiModalManagerPtr, modal_mgr)) {
        out_diag.modal_primary =
            SafeReadValue<std::uint32_t>(modal_mgr + kModalMgr_PrimaryOffset, 0u);
    }

    if (has_ui_screen && (IsLoadingScreenType(root_screen) || IsLoadingScreenType(top_screen))) {
        return commit_phase(GamePhase::Loading);
    }

    // 若主上下文既非稳定任务世界 (4) 又非舰桥/靶场 (3)，区分启动页与切图加载期
    if (main_phase != kMainCtx_PhaseActiveWorld && main_phase != kMainCtx_PhaseShipOrRange) {
        if (has_ui_screen && (IsStartupMenuScreenType(root_screen) || IsStartupMenuScreenType(top_screen))) {
            return commit_phase(GamePhase::Unknown);
        }
        return commit_phase(GamePhase::Loading);
    }

    // 4. 校验核心世界单例指针：切图析构/重建瞬间任一为空均视为 Loading 保护窗口
    std::uintptr_t game_world  = 0;
    std::uintptr_t entity_root = 0;
    std::uintptr_t player_mgr  = 0;
    if (!SafeReadGameGlobalPtr(squad_rva::kGameWorldMasterPtr, game_world) ||
        !SafeReadGameGlobalPtr(squad_rva::kEntitySystemRootPtr, entity_root) ||
        !SafeReadGameGlobalPtr(squad_rva::kPlayerManagerPtr, player_mgr)) {
        return commit_phase(GamePhase::Loading);
    }
    out_diag.world_ptrs_ready = true;

    // 4.5 舰桥 / 靶场阶段 (MainContext + 0xAC29C == 3):
    //     满足 b26568081 靶场实弹门控 (ProjectileSystem+0x28 != 0 && CameraMgr+0x44 > 55.0f) 时
    //     作为作战状态 (GamePhase::InMission) 进入完整战斗遥测，同时可通过 IsInFiringRangeCombat() 区分真实任务
    if (main_phase == kMainCtx_PhaseShipOrRange) {
        if (has_ui_screen && (IsStartupMenuScreenType(root_screen) || IsStartupMenuScreenType(top_screen))) {
            return commit_phase(GamePhase::Unknown);
        }
        if (CheckFiringRangeLivePointers()) {
            out_diag.firing_range_combat = true;
            return commit_phase(GamePhase::InMission);
        }
        const std::uint32_t ship_players =
            SafeReadValue<std::uint32_t>(player_mgr + kPlayerMgr_CountOffset, 0u);
        std::uintptr_t ship_mgr = 0;
        if (ship_players > 0u || SafeReadGameGlobalPtr(squad_rva::kShipMasterManagerPtr, ship_mgr)) {
            return commit_phase(GamePhase::ShipBridge);
        }
        return commit_phase(GamePhase::Loading);
    }

    // 5. 采集 GameModeManager (*0x02CE1850) 与 EncounterDirector/MissionMgr (*0x02CE1F20) 诊断快照
    // 证据: 0x0386E3B..0x0386E77: [mode_mgr + 0x08] != 0 且 ([mode_mgr + 0x40] - 1u) <= 6u 为地面任务模式
    std::uintptr_t mode_mgr = 0;
    if (SafeReadGameGlobalPtr(squad_rva::kGameModeManagerPtr, mode_mgr)) {
        out_diag.mode_active =
            SafeReadValue<std::uint32_t>(mode_mgr + kGameMode_ActiveFlagOffset, 0u);
        out_diag.mode_id =
            SafeReadValue<std::uint32_t>(mode_mgr + kGameMode_ModeIdOffset, 0u);
    }
    std::uintptr_t mission_mgr = 0;
    if (SafeReadGameGlobalPtr(squad_rva::kMissionManagerPtr, mission_mgr)) {
        out_diag.mission_active =
            SafeReadValue<std::uint32_t>(mission_mgr + kMissionMgr_ActiveOffset, 0u);
        if (out_diag.mission_active != 0u) {
            out_diag.mission_stage =
                SafeReadValue<std::uint32_t>(mission_mgr + kMissionMgr_StageOffset, 0u);
        }
    }

    // 6. 仅在明确弹出任务总结/任务结束结算界面时进入 PostMissionMvp 阶段：
    //    覆盖 UiScreenManager (9=MissionSummary, 10=MissionEnd) 与 PresenterManager (13=MissionEnd, 23=MissionSummary)
    if ((has_ui_screen && (IsPostMissionScreenType(root_screen) || IsPostMissionScreenType(top_screen))) ||
        IsPostMissionMenuPresenter(out_diag.modal_primary)) {
        return commit_phase(GamePhase::PostMissionMvp);
    }

    // 7. 地面任务模式判定：
    //    注: *0x02CE1F20+0xAC8 (属性 0xD8DF35AD) 是遭遇战/主线热度分级
    //    (0=未开战, 1=首次开火/遭遇战激活, 2=主线完成/撤离巡逻热度倍增，全文件从未写 3/4)，
    //    绝不可因 mission_stage == 1 误判 Loading 或因 mission_stage 推进误退 InMission！
    if (out_diag.mode_active != 0u && out_diag.mode_id >= 1u && out_diag.mode_id <= 7u) {
        if ((has_ui_screen && (root_screen == kUiScreen_Loadout || top_screen == kUiScreen_Loadout)) ||
            out_diag.modal_primary == kModalMenu_Loadout) {
            return commit_phase(GamePhase::ShipBridge);
        }
        return commit_phase(GamePhase::InMission);
    }

    // 8. 非地面任务模式：校验玩家管理器或舰桥管理器存在时判定为超级驱逐舰舰桥
    const std::uint32_t player_count =
        SafeReadValue<std::uint32_t>(player_mgr + kPlayerMgr_CountOffset, 0u);
    std::uintptr_t ship_mgr = 0;
    if (player_count > 0u || SafeReadGameGlobalPtr(squad_rva::kShipMasterManagerPtr, ship_mgr)) {
        return commit_phase(GamePhase::ShipBridge);
    }

    return commit_phase(GamePhase::Unknown);
}

GamePhase SquadReader::ReadGamePhase() noexcept {
    PhaseDiagnostics diag{};
    return ReadGamePhase(diag);
}

std::int32_t SquadReader::ReadSquadMembers(
    SquadMemberSnapshot (&out_squad)[kMaxSquadMembers],
    bool preserve_equipment_fields) noexcept {
    // preserve_equipment_fields==true 时先记录调用前各槽成员身份，防止换人/换体后误残留前任队友旧装备
    bool          prev_valid[kMaxSquadMembers]{};
    std::uint64_t prev_unit_ref[kMaxSquadMembers]{};
    std::uint64_t prev_peer_id[kMaxSquadMembers]{};
    if (preserve_equipment_fields) {
        for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
            prev_valid[s]    = out_squad[s].valid;
            prev_unit_ref[s] = out_squad[s].unit_ref;
            prev_peer_id[s]  = out_squad[s].peer_id;
        }
    }

    for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
        ResetSquadMemberSlot(out_squad[s], static_cast<std::int32_t>(s), preserve_equipment_fields);
    }

    if (GetGameDllBase() == 0u) {
        return 0;
    }

    std::uintptr_t game_world  = 0;
    std::uintptr_t entity_root = 0;
    std::uintptr_t player_mgr  = 0;
    if (!SafeReadGameGlobalPtr(squad_rva::kGameWorldMasterPtr, game_world) ||
        !SafeReadGameGlobalPtr(squad_rva::kEntitySystemRootPtr, entity_root) ||
        !SafeReadGameGlobalPtr(squad_rva::kPlayerManagerPtr, player_mgr)) {
        return 0;
    }

    const std::uint32_t raw_player_count =
        SafeReadValue<std::uint32_t>(player_mgr + kPlayerMgr_CountOffset, 0u);
    if (raw_player_count == 0u) {
        return 0;
    }
    // 人数越界（> 4）直接判失败，视为切图期间的脏表（对应原版 "player count out of range"）
    if (raw_player_count > static_cast<std::uint32_t>(kMaxSquadMembers)) {
        return 0;
    }
    const std::uint32_t player_count = raw_player_count;

    const std::uint32_t invalid_sentinel = ReadInvalidEntitySentinel();

    // 读取可选辅助单例 (LocalUser / LobbyRoster / AvatarManager / LocalUnitComponent)
    std::uintptr_t local_user     = 0;
    std::uintptr_t lobby_roster   = 0;
    std::uintptr_t avatar_mgr     = 0;
    std::uintptr_t local_unit_mgr = 0;
    (void)SafeReadGameGlobalPtr(squad_rva::kLocalUserSingletonPtr, local_user);
    (void)SafeReadGameGlobalPtr(squad_rva::kLobbyRosterPtr, lobby_roster);
    (void)SafeReadGameGlobalPtr(squad_rva::kAvatarManagerPtr, avatar_mgr);
    (void)SafeReadGameGlobalPtr(squad_rva::kLocalUnitComponentPtr, local_unit_mgr);

    std::uint64_t local_peer_id = 0ULL;
    std::uint32_t slot_row_cnt  = 0u;
    if (IsCanonicalUserAddress(local_user)) {
        local_peer_id = SafeReadValue<std::uint64_t>(local_user + kLocalUser_PeerIdOffset, 0ULL);
        slot_row_cnt  = std::min(
            SafeReadValue<std::uint32_t>(local_user + kLocalUser_SlotCountOffset, 0u),
            kMaxLocalUserSlotRows);
    }

    struct ParsedPlayerEntry {
        bool          active{false};
        bool          has_player_entity{false};
        bool          has_avatar{false};
        std::int32_t  assigned_slot{-1};
        std::uint64_t peer_id{0};
        std::uint32_t player_lifecycle{0};
        std::uint32_t player_entity_id{0};
        std::uint32_t avatar_entity_id{0};
        std::uint32_t avatar_unit_ref{0};
        std::uint64_t avatar_type_hash{0};
        bool          is_local{false};
    };

    ParsedPlayerEntry entries[kMaxSquadMembers]{};
    bool              slot_taken[kMaxSquadMembers]{};
    bool              any_local_found = false;

    // 第一遍: 解析全部在队玩家的基础句柄与真实槽位分配 (P1..P4)
    for (std::uint32_t i = 0; i < player_count; ++i) {
        auto& e            = entries[i];
        e.player_entity_id = invalid_sentinel;
        e.avatar_entity_id = invalid_sentinel;

        std::uintptr_t player_desc_ptr = 0;
        if (SafeReadPtr(
                player_mgr + kPlayerMgr_DescPtrArrayOff +
                    static_cast<std::uintptr_t>(i) * sizeof(std::uintptr_t),
                player_desc_ptr)) {
            RawEntityDescriptor24 pdesc{};
            if (SafeRead(player_desc_ptr, pdesc) && pdesc.entity_id != invalid_sentinel) {
                e.player_entity_id  = pdesc.entity_id;
                e.has_player_entity = true;
            }
        }

        e.peer_id = SafeReadValue<std::uint64_t>(
            player_mgr + kPlayerMgr_PeerRowOff +
                static_cast<std::uintptr_t>(i) * kPlayerMgr_PeerRowStride,
            0ULL);
        e.player_lifecycle = SafeReadValue<std::uint32_t>(
            player_mgr + kPlayerMgr_LifecycleRowOff +
                static_cast<std::uintptr_t>(i) * kPlayerMgr_PeerRowStride,
            0u);

        const std::uint32_t avatar_net_id = SafeReadValue<std::uint32_t>(
            player_mgr + kPlayerMgr_AvatarRowOff +
                static_cast<std::uintptr_t>(i) * kPlayerMgr_AvatarRowStride,
            kInvalidNetworkGoid);

        RawEntityDescriptor24 avatar_desc{};
        if (ResolveNetworkIdToDescriptor(entity_root, avatar_net_id, avatar_desc) &&
            avatar_desc.entity_id != invalid_sentinel) {
            e.avatar_entity_id = avatar_desc.entity_id;
            e.avatar_unit_ref  = avatar_desc.unit_ref;
            e.avatar_type_hash = avatar_desc.type_hash;
            e.has_avatar       = true;
        }

        // 只要玩家实体描述符、PeerId 或受控 Avatar 任一有效即视为有效在队成员
        if (!e.has_player_entity && e.peer_id == 0ULL && !e.has_avatar) {
            continue;
        }
        e.active = true;

        // 判定本机玩家身份 (优先比对 LocalUser.local_peer_id，其次在尚未命中时检查 LocalUnitComponent，杜绝双本机误标)
        if (local_peer_id != 0ULL && e.peer_id == local_peer_id) {
            e.is_local      = true;
            any_local_found = true;
        } else if (!any_local_found && IsCanonicalUserAddress(local_unit_mgr)) {
            std::uint32_t dummy_idx = 0;
            if ((e.has_avatar &&
                 LookupEcsDenseIndex(
                     local_unit_mgr + kLocalUnit_HashMapOffset,
                     e.avatar_entity_id,
                     invalid_sentinel,
                     dummy_idx)) ||
                (e.has_player_entity &&
                 LookupEcsDenseIndex(
                     local_unit_mgr + kLocalUnit_HashMapOffset,
                     e.player_entity_id,
                     invalid_sentinel,
                     dummy_idx))) {
                e.is_local      = true;
                any_local_found = true;
            }
        }

        // 查询 LocalUser 槽位表 (+0x16398 + s*0x20: +0x00 peer_id, +0x14 slot_index)
        if (e.peer_id != 0ULL && slot_row_cnt > 0u) {
            for (std::uint32_t s = 0; s < slot_row_cnt; ++s) {
                const std::uintptr_t row_addr =
                    local_user + kLocalUser_SlotRowsOffset +
                    static_cast<std::uintptr_t>(s) * kLocalUser_SlotRowStride;
                const std::uint64_t row_peer = SafeReadValue<std::uint64_t>(row_addr, 0ULL);
                if (row_peer == e.peer_id) {
                    const std::uint32_t cand_slot =
                        SafeReadValue<std::uint32_t>(row_addr + kLocalUser_RowSlotIdxOff, 0xFFu);
                    if (cand_slot < kMaxSquadMembers && !slot_taken[cand_slot]) {
                        e.assigned_slot       = static_cast<std::int32_t>(cand_slot);
                        slot_taken[cand_slot] = true;
                    }
                    break;
                }
            }
        }
    }

    // 第二遍: 为未在 LocalUser 槽位表命中的玩家按顺序分配空闲槽位，并填充完整状态
    std::int32_t valid_squad_count = 0;
    for (std::uint32_t i = 0; i < player_count; ++i) {
        auto& e = entries[i];
        if (!e.active) {
            continue;
        }

        if (e.assigned_slot < 0) {
            for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
                if (!slot_taken[s]) {
                    e.assigned_slot = static_cast<std::int32_t>(s);
                    slot_taken[s]   = true;
                    break;
                }
            }
        }
        if (e.assigned_slot < 0 || static_cast<std::size_t>(e.assigned_slot) >= kMaxSquadMembers) {
            continue;
        }

        // 若单机离线训练场下未配置 peer_id，首个活跃玩家回退标记为本机玩家
        if (!any_local_found && valid_squad_count == 0) {
            e.is_local      = true;
            any_local_found = true;
        }

        const auto slot_idx = static_cast<std::size_t>(e.assigned_slot);
        SquadMemberSnapshot& dst = out_squad[slot_idx];
        dst.valid      = true;
        dst.is_local   = e.is_local;
        dst.slot_index = e.assigned_slot;
        dst.unit_ref   = e.has_avatar ? PackSquadUnitHandle(e.avatar_entity_id, e.avatar_unit_ref) : 0ULL;
        dst.peer_id    = e.peer_id;

        if (preserve_equipment_fields &&
            !IsSameSquadSlotIdentity(
                prev_valid[slot_idx], prev_unit_ref[slot_idx], prev_peer_id[slot_idx],
                dst.valid, dst.unit_ref, dst.peer_id)) {
            ClearSquadEquipmentFields(dst);
        }

        // 读取 LobbyRoster (*0x02E38210, 8 槽 * 0xC0) UTF-8 玩家昵称与生涯游戏等级 (+0x8C, 1..300)：
        // 按 (slot, lookup_peer) 在 SquadTransientCache 缓存非空已清洗昵称与等级，每 30 帧重扫清洗一次，
        // 避免命中 30 帧名字缓存时跳过等级读取造成 29/30 帧归零闪烁。
        const std::uint64_t lookup_peer =
            (e.peer_id != 0ULL) ? e.peer_id : (e.is_local ? local_peer_id : 0ULL);
        auto& name_cache = GetSquadTransientCache().slot_names[slot_idx];
        bool name_resolved = false;
        if (lookup_peer != 0ULL &&
            name_cache.valid &&
            name_cache.peer_id == lookup_peer &&
            name_cache.lobby_roster_ptr == lobby_roster &&
            IsCanonicalUserAddress(lobby_roster) &&
            name_cache.name_utf8[0] != '\0' &&
            name_cache.frames_since_refresh < kSquadNameCacheRefreshStride) {
            std::memcpy(dst.name_utf8, name_cache.name_utf8, sizeof(dst.name_utf8));
            dst.name_utf8[sizeof(dst.name_utf8) - 1u] = '\0';
            dst.level = name_cache.level;
            ++name_cache.frames_since_refresh;
            name_resolved = true;
        } else {
            const std::int32_t prev_same_peer_lv =
                (lookup_peer != 0ULL &&
                 name_cache.valid &&
                 name_cache.peer_id == lookup_peer &&
                 name_cache.lobby_roster_ptr == lobby_roster &&
                 IsCanonicalUserAddress(lobby_roster))
                    ? name_cache.level
                    : 0;
            std::int32_t   resolved_level       = 0;
            std::uintptr_t matched_roster_entry = 0u;
            if (IsCanonicalUserAddress(lobby_roster)) {
                if (lookup_peer != 0ULL) {
                    for (std::uint32_t r = 0; r < kMaxLobbyRosterEntries; ++r) {
                        const std::uintptr_t entry_addr =
                            lobby_roster + static_cast<std::uintptr_t>(r) * kLobbyRoster_EntryStride;
                        const std::uint64_t r_peer =
                            SafeReadValue<std::uint64_t>(entry_addr + kLobbyRoster_PeerIdOff, 0ULL);
                        if (r_peer == lookup_peer) {
                            matched_roster_entry = entry_addr;
                            break;
                        }
                    }
                } else if (e.is_local && player_count == 1u) {
                    matched_roster_entry = lobby_roster;
                }

                if (matched_roster_entry != 0u) {
                    if (SafeReadCString(
                            matched_roster_entry + kLobbyRoster_NameUtf8Off,
                            dst.name_utf8,
                            sizeof(dst.name_utf8))) {
                        SanitizeUtf8InPlace(dst.name_utf8, sizeof(dst.name_utf8));
                        bool has_visible = false;
                        for (const char* p = dst.name_utf8; *p != '\0'; ++p) {
                            if (static_cast<unsigned char>(*p) > ' ') {
                                has_visible = true;
                                break;
                            }
                        }
                        if (has_visible) {
                            name_resolved = true;
                        }
                    }

                    const std::uint32_t raw_lv = SafeReadValue<std::uint32_t>(
                        matched_roster_entry + kLobbyRoster_LevelOff,
                        0u);
                    if (raw_lv >= kLobbyRoster_MinValidLevel &&
                        raw_lv <= kLobbyRoster_MaxValidLevel) {
                        resolved_level = static_cast<std::int32_t>(raw_lv);
                    }
                }
            }
            // 同玩家刷新瞬态读 0 时保留上一次有效等级；首次建缓存读到 0 时不锁死 30 帧，下一帧立即重查
            if (resolved_level == 0 &&
                prev_same_peer_lv >= static_cast<std::int32_t>(kLobbyRoster_MinValidLevel) &&
                prev_same_peer_lv <= static_cast<std::int32_t>(kLobbyRoster_MaxValidLevel)) {
                resolved_level = prev_same_peer_lv;
            }
            dst.level = resolved_level;
            if (name_resolved && lookup_peer != 0ULL) {
                name_cache.peer_id              = lookup_peer;
                name_cache.lobby_roster_ptr     = lobby_roster;
                name_cache.frames_since_refresh =
                    (resolved_level > 0) ? 1u : kSquadNameCacheRefreshStride;
                name_cache.level                = resolved_level;
                name_cache.valid                = true;
                std::memcpy(name_cache.name_utf8, dst.name_utf8, sizeof(name_cache.name_utf8));
                name_cache.name_utf8[sizeof(name_cache.name_utf8) - 1u] = '\0';
            } else {
                name_cache = SquadTransientCache::CachedSlotName{};
            }
        }
        if (!name_resolved) {
            std::snprintf(dst.name_utf8, sizeof(dst.name_utf8), "P%d", e.assigned_slot + 1);
        }
        dst.name_utf8[sizeof(dst.name_utf8) - 1u] = '\0';

        // 解析 3D 世界坐标（显式记录 world_pos_valid，失败时绝不将清零后的 (0,0,0) 当作合法坐标）、
        // 生命值/护盾（含联机 SyncedHealth 权威同步）、体力比例以及治疗针/手雷数量与上限
        dst.world_pos[0]    = 0.0f;
        dst.world_pos[1]    = 0.0f;
        dst.world_pos[2]    = 0.0f;
        dst.world_pos_valid = e.has_avatar && ResolveUnitWorldPosition(e.avatar_unit_ref, dst.world_pos);
        ReadHealthAndShieldState(e.avatar_entity_id, invalid_sentinel, e.is_local, e.player_lifecycle, dst);
        ReadStaminaState(e.avatar_entity_id, avatar_mgr, invalid_sentinel, dst);
        ReadSuppliesState(
            e.avatar_entity_id,
            e.player_entity_id,
            e.avatar_type_hash,
            avatar_mgr,
            entity_root,
            invalid_sentinel,
            dst);
        ReadPlayerBoosterState(e.player_entity_id, invalid_sentinel, dst);

        ++valid_squad_count;
    }

    auto& transient_cache = GetSquadTransientCache();
    for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
        if (!slot_taken[s]) {
            transient_cache.slot_names[s] = SquadTransientCache::CachedSlotName{};
            if (preserve_equipment_fields && valid_squad_count > 0) {
                ClearSquadEquipmentFields(out_squad[s]);
            }
        }
    }

    return valid_squad_count;
}

bool SquadReader::IsGameWindowForeground() noexcept {
#if defined(_WIN32)
    static const DWORD kSelfPid = ::GetCurrentProcessId();
    const bool is_mock_env = (MockExeBaseStorage().load(std::memory_order_relaxed) != 0u);
    const std::uint64_t now_ms = is_mock_env ? 0ULL : ::GetTickCount64();

    if (!is_mock_env) {
        const std::uint64_t packed = ForegroundCachePackedStorage().load(std::memory_order_relaxed);
        if ((packed & 2ULL) != 0ULL) {
            const std::uint64_t cached_ms = (packed >> 2u);
            if (now_ms >= cached_ms && (now_ms - cached_ms) < kForegroundCacheIntervalMs) {
                return (packed & 1ULL) != 0ULL;
            }
        }
    }

    bool is_fg = false;
    const HWND fg = ::GetForegroundWindow();
    if (fg != nullptr) {
        DWORD fg_pid = 0u;
        (void)::GetWindowThreadProcessId(fg, &fg_pid);
        is_fg = (fg_pid != 0u && fg_pid == kSelfPid);
    }

    if (!is_mock_env) {
        const std::uint64_t next_packed = (now_ms << 2u) | 2ULL | (is_fg ? 1ULL : 0ULL);
        ForegroundCachePackedStorage().store(next_packed, std::memory_order_relaxed);
    }
    return is_fg;
#else
    return false;
#endif
}

bool SquadReader::IsChatInputActive() noexcept {
    if (GetGameDllBase() == 0u) {
        return false;
    }
    std::uintptr_t hud_mgr = 0;
    if (!SafeReadGameGlobalPtr(squad_rva::kHudChatManagerPtr, hud_mgr)) {
        return false;
    }
    const std::uint8_t chat_state =
        SafeReadValue<std::uint8_t>(hud_mgr + kHudChat_TransitionOffset, 0u);
    return chat_state != 0u;
}

PauseMenuProbeResult SquadReader::GetLastPauseMenuProbe() noexcept {
    return GetLastPauseProbeSlot().Load();
}

PauseMenuProbeResult SquadReader::ProbePauseOrModMenu(GamePhase current_phase) noexcept {
    PauseMenuProbeResult res{};
    if (GetGameDllBase() == 0u) {
        GetLastPauseProbeSlot().Store(res);
        return res;
    }

    // 1. bit0 (Menu891): MenuSystem (*0x02E38170) + 0x891
    //    仅在打开 ESC/选项/设置菜单时置 1，关闭时清 0
    std::uintptr_t ui_mgr = 0;
    if (SafeReadGameGlobalPtr(squad_rva::kUiScreenManagerPtr, ui_mgr)) {
        const std::uint8_t menu_open =
            SafeReadValue<std::uint8_t>(ui_mgr + kUiMgr_MenuOpenFlagOffset, 0u);
        if (menu_open != 0u) {
            res.trigger_mask |= kPauseMask_Menu891;
        }
    }

    // 2. bit1 (Modal): PresenterManager / UiModalManager (*0x02E38160)
    //    +0x4294 primary  = MenuPresenterType  (.rdata @ 0x02065390, 0..52)
    //    +0x4298 secondary = PopupPresenterType (.rdata @ 0x02065890, 0..15)
    //    仅白名单拦截实锤阻塞全屏/暂停/设置/绑定/社交菜单及阻塞确认/错误弹窗，
    //    放行 Hologram(15)、MissionEnd/Summary(13/23)、Debug(39..52)、ItemReceived/RewardOrder/Onboarding 等非阻塞提示！
    std::uintptr_t modal_mgr = 0;
    if (SafeReadGameGlobalPtr(squad_rva::kUiModalManagerPtr, modal_mgr)) {
        res.modal_primary =
            SafeReadValue<std::uint32_t>(modal_mgr + kModalMgr_PrimaryOffset, 0u);
        res.modal_secondary =
            SafeReadValue<std::uint32_t>(modal_mgr + kModalMgr_SecondaryOffset, 0u);
        if (IsBlockingMenuPresenter(res.modal_primary) ||
            IsBlockingPopupPresenter(res.modal_secondary)) {
            res.trigger_mask |= kPauseMask_Modal;
        }
    }

    // 3. bit2 (Hud24E399): HudManager (*0x02E28788) + 0x24E399
    //    由 MenuSystem::set_hidden 写入，
    //    属于通用 HUD 隐藏标志而非可靠暂停态，绝不单独导致 in_menu = true，仅记录到诊断掩码 bit2！
    std::uintptr_t hud_mgr = 0;
    if (SafeReadGameGlobalPtr(squad_rva::kHudChatManagerPtr, hud_mgr)) {
        const std::uint8_t hidden_byte =
            SafeReadValue<std::uint8_t>(hud_mgr + kHudChat_SetHiddenFlagOffset, 0u);
        if (hidden_byte != 0u) {
            res.trigger_mask |= kPauseMask_Hud24E399;
        }
    }

    // 4. bit3 (UiTop): UiScreenManager (*0x02E38170) 活跃栈顶屏幕判定
    //    仅拦截 .rdata @ 0x02061C50 实锤阻塞全屏菜单/绑定/设置/阻塞弹窗，放行 InGame/Hologram/Reward 等非阻塞画面
    std::uint32_t root_screen = 0u;
    std::uint32_t top_screen  = 0u;
    if (ReadActiveUiScreenTypes(root_screen, top_screen)) {
        res.top_screen = top_screen;
        if (current_phase == GamePhase::InMission &&
            top_screen != kUiScreen_InGame &&
            IsFullscreenMenuScreenType(top_screen)) {
            res.trigger_mask |= kPauseMask_UiTop;
        }
    }

    // 5. bit4 (FRUI): 靶场终端配置面板 (Local\HD2_FiringRange_UiState_v1)
    //    严格限定仅在靶场阶段 (MainContext+0xAC29C==3) 生效，绝不在普通星球实战 (MainContext==4) 误拦战斗 HUD
    const bool in_firing_range_stage =
        (current_phase == GamePhase::InMission && IsInFiringRangeCombat()) ||
        (current_phase == GamePhase::ShipBridge && IsMainContextInShipOrFiringRangePhase());
    if (in_firing_range_stage && IsFiringRangeUiOpen()) {
        res.trigger_mask |= kPauseMask_Frui;
    }

    // bit5 (kPauseMask_OverlayVis) 恒保留为 0，由 main.cpp 合并宿主叠加菜单可见态后输出完整 6-bit 掩码。
    // 最终门控严格排除单独 bit2 (Hud24E399)，杜绝非暂停隐藏字节误杀战斗 HUD！
    constexpr std::uint32_t kBlockingPauseMask =
        kPauseMask_Menu891 | kPauseMask_Modal | kPauseMask_UiTop | kPauseMask_Frui;
    res.in_menu = (res.trigger_mask & kBlockingPauseMask) != 0u;

    GetLastPauseProbeSlot().Store(res);
    return res;
}

bool SquadReader::IsInPauseOrModMenu(GamePhase current_phase) noexcept {
    return ProbePauseOrModMenu(current_phase).in_menu;
}

bool SquadReader::ReadSquadSnapshot(
    WorldHudFrameSnapshot& io_snapshot,
    bool preserve_equipment_fields) noexcept {
    const std::uintptr_t prev_snap_world_ptr = io_snapshot.world_ptr;
    const std::uint64_t  prev_snap_sample_ms = io_snapshot.sample_time_ms;
    const std::uint64_t  now_ms              = GetMonotonicTimeMs();

    std::uintptr_t current_world_ptr = 0u;
    if (GetGameDllBase() != 0u) {
        (void)SafeReadGameGlobalPtr(squad_rva::kGameWorldMasterPtr, current_world_ptr);
    }

    auto& cache = GetSquadTransientCache();

    const GamePhase phase = ReadGamePhase();
    io_snapshot.phase                = phase;
    io_snapshot.world_ptr            = current_world_ptr;
    io_snapshot.sample_time_ms       = now_ms;
    io_snapshot.in_pause_or_mod_menu = IsInPauseOrModMenu(phase);

#if defined(_WIN32)
    // 若调用方（如 main.cpp）已在本帧写入新鲜物理输入与时间戳，直接复用，避免重复调 GetForegroundWindow/GetAsyncKeyState
    const bool has_fresh_caller_input =
        (io_snapshot.frame_seq != 0u) &&
        (prev_snap_sample_ms != 0ULL) &&
        (now_ms >= prev_snap_sample_ms) &&
        ((now_ms - prev_snap_sample_ms) <= kForegroundCacheIntervalMs) &&
        (io_snapshot.frame_seq != cache.last_input_frame_seq ||
         prev_snap_sample_ms != cache.last_input_sample_ms);
    if (!has_fresh_caller_input &&
        MockExeBaseStorage().load(std::memory_order_relaxed) == 0u &&
        IsGameWindowForeground()) {
        io_snapshot.ctrl_held = (::GetAsyncKeyState(VK_CONTROL) < 0);
        io_snapshot.tab_held  = (::GetAsyncKeyState(VK_TAB) < 0);
    }
    cache.last_input_frame_seq = io_snapshot.frame_seq;
    cache.last_input_sample_ms = now_ms;
#endif

    if (phase == GamePhase::Unknown || phase == GamePhase::Loading) {
        cache.Clear();
        io_snapshot.squad_count = 0;
        for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
            ResetSquadMemberSlot(io_snapshot.squad[s], static_cast<std::int32_t>(s), false);
        }
        return false;
    }

    // 真实切世界或世界指针清空时立即清空上一世界缓存
    if (current_world_ptr == 0u ||
        (cache.world_ptr != 0u && cache.world_ptr != current_world_ptr) ||
        (cache.name_world_ptr != 0u && cache.name_world_ptr != current_world_ptr)) {
        cache.Clear();
    }

    // 宽限期前保存调用方快照原槽身份，防止宽限恢复时将不同成员的旧装备张冠李戴
    bool          prev_snap_valid[kMaxSquadMembers]{};
    std::uint64_t prev_snap_unit_ref[kMaxSquadMembers]{};
    std::uint64_t prev_snap_peer_id[kMaxSquadMembers]{};
    if (preserve_equipment_fields) {
        for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
            prev_snap_valid[s]    = io_snapshot.squad[s].valid;
            prev_snap_unit_ref[s] = io_snapshot.squad[s].unit_ref;
            prev_snap_peer_id[s]  = io_snapshot.squad[s].peer_id;
        }
    }

    const std::int32_t read_count = ReadSquadMembers(io_snapshot.squad, preserve_equipment_fields);
    if (read_count > 0) {
        io_snapshot.squad_count = read_count;
        cache.name_world_ptr    = current_world_ptr;
        if (phase == GamePhase::InMission && current_world_ptr != 0u) {
            cache.world_ptr              = current_world_ptr;
            cache.last_valid_time_ms     = now_ms;
            cache.consecutive_miss_ticks = 0u;
            cache.squad_count            = read_count;
            for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
                cache.squad[s] = io_snapshot.squad[s];
            }
        } else {
            cache.ClearGraceState();
        }
        return true;
    }

    // 同有效 world_ptr 且处于 InMission（且调用方快照未切换至不同世界）时，
    // 若偶发单帧读 0 人，在 <= 400ms 且 <= 24 ticks 宽限期内保留上一帧有效小队缓存
    const bool snap_world_compatible =
        (prev_snap_world_ptr == 0u || prev_snap_world_ptr == current_world_ptr);
    const bool within_time_grace =
        (now_ms >= cache.last_valid_time_ms) &&
        ((now_ms - cache.last_valid_time_ms) <= kSquadTransientGraceMs);
    const bool within_tick_grace =
        (cache.consecutive_miss_ticks < kSquadTransientGraceMaxTicks);

    if (phase == GamePhase::InMission &&
        current_world_ptr != 0u &&
        snap_world_compatible &&
        cache.world_ptr == current_world_ptr &&
        cache.squad_count > 0 &&
        within_time_grace &&
        within_tick_grace) {
        ++cache.consecutive_miss_ticks;
        io_snapshot.squad_count = cache.squad_count;
        for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
            if (preserve_equipment_fields) {
                if (!IsSameSquadSlotIdentity(
                        prev_snap_valid[s], prev_snap_unit_ref[s], prev_snap_peer_id[s],
                        cache.squad[s].valid, cache.squad[s].unit_ref, cache.squad[s].peer_id)) {
                    ClearSquadEquipmentFields(io_snapshot.squad[s]);
                }
                CopySquadCoreFields(io_snapshot.squad[s], cache.squad[s]);
            } else {
                io_snapshot.squad[s] = cache.squad[s];
            }
        }
        return true;
    }

    cache.Clear();
    io_snapshot.squad_count = 0;
    if (preserve_equipment_fields) {
        for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
            ClearSquadEquipmentFields(io_snapshot.squad[s]);
        }
    }
    return false;
}

void SquadReader::SanitizeUtf8InPlace(char* buf, std::size_t cap) noexcept {
    if (!buf || cap == 0u) {
        return;
    }
    buf[cap - 1u] = '\0';
    const std::size_t max_in = cap - 1u;
    const auto* ubuf = reinterpret_cast<const std::uint8_t*>(buf);
    std::size_t read_idx  = 0u;
    std::size_t write_idx = 0u;

    while (read_idx < max_in && buf[read_idx] != '\0') {
        const std::uint8_t b0 = ubuf[read_idx];
        if (b0 < 0x80u) {
            // ASCII：过滤控制字符（制表符保留，其余 < 0x20 或 DEL 0x7F 过滤为空格）
            if ((b0 < 0x20u && b0 != '\t') || b0 == 0x7Fu) {
                buf[write_idx++] = ' ';
            } else {
                buf[write_idx++] = static_cast<char>(b0);
            }
            ++read_idx;
            continue;
        }

        std::size_t   seq_len = 0u;
        std::uint32_t cp      = 0u;
        std::uint32_t min_cp  = 0u;
        if ((b0 & 0xE0u) == 0xC0u) {
            seq_len = 2u;
            cp      = static_cast<std::uint32_t>(b0 & 0x1Fu);
            min_cp  = 0x80u;
        } else if ((b0 & 0xF0u) == 0xE0u) {
            seq_len = 3u;
            cp      = static_cast<std::uint32_t>(b0 & 0x0Fu);
            min_cp  = 0x800u;
        } else if ((b0 & 0xF8u) == 0xF0u) {
            seq_len = 4u;
            cp      = static_cast<std::uint32_t>(b0 & 0x07u);
            min_cp  = 0x10000u;
        } else {
            // 中段孤立续字节 (0x80..0xBF) 或非法前导 (0xF8..0xFF)：仅跳过该字节，不截断后续合法后缀
            ++read_idx;
            continue;
        }

        if (read_idx + seq_len > max_in) {
            // 缓冲区容量尾部被截断的半个多字节字符：干净截断并结束
            break;
        }

        bool hit_nul  = false;
        bool bad_cont = false;
        for (std::size_t k = 1u; k < seq_len; ++k) {
            const std::uint8_t bk = ubuf[read_idx + k];
            if (bk == 0u) {
                hit_nul = true;
                break;
            }
            if ((bk & 0xC0u) != 0x80u) {
                bad_cont = true;
                break;
            }
            cp = (cp << 6u) | static_cast<std::uint32_t>(bk & 0x3Fu);
        }
        if (hit_nul) {
            // 字符串尾部残缺多字节字符（如 "冰羽\xE7\xBB"）：剥离尾残字节并结束
            break;
        }
        if (bad_cont) {
            // 中段不完整前导后紧跟其他字符：跳过损坏前导字节，保留后续合法字符
            ++read_idx;
            continue;
        }

        // 校验过长编码、UTF-16 代理项、超出 U+10FFFF 与替换符 U+FFFD；合法时原样保留（含 4 字节生僻字）
        if (cp >= min_cp && cp <= 0x10FFFFu && !(cp >= 0xD800u && cp <= 0xDFFFu) && cp != 0xFFFDu) {
            if (write_idx != read_idx) {
                for (std::size_t k = 0u; k < seq_len; ++k) {
                    buf[write_idx + k] = buf[read_idx + k];
                }
            }
            write_idx += seq_len;
        }
        read_idx += seq_len;
    }
    buf[write_idx] = '\0';

    // 剔除末尾多余空白字符
    while (write_idx > 0u && (buf[write_idx - 1u] == ' ' || buf[write_idx - 1u] == '\t')) {
        buf[--write_idx] = '\0';
    }
}

} // namespace icefeather
