// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: src/modules/tactical_actions.cpp
// 职责:
//   100% 完整实现原版 R24 / R6.8 全部战术交互、扫描与声音模块：
//   - [05 队友] P1~P4 战略配备槽位只读提取 + 本人战备冷却就绪响指 + QScan (长按 T 1.5s/自动扫描)
//   - [01 声音] 35 种大型敌人独立开关过滤 + 普通/Boss 距离档 + 1.10x 迟滞 + volume_mode (off/fade/all)
//   - [06 补给] 32 项配置驱动的 5 类资源评估 + SendInput 模拟主键盘 5 键 (scan=0x06) 跨帧安全释放
//   - [03 飞鹰] 10s 检查周期 + 半径内活体敌人数 < enemy_limit + 8 款飞鹰阈值 + 战备方向键步进模拟
//   - [04 地图] 本人/队友掉落的地面空弹支援武器与空背包归属追踪扫描
// 安全红线:
//   100% 走 src/core/safe_mem.hpp 保护封装，零裸指针解引用、零引擎内部函数硬调。
// ============================================================================

#include "modules/tactical_actions.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <new>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>
static_assert(sizeof(INPUT) == 40u, "x64 Windows INPUT 结构体大小必须为 40 字节");
static_assert(sizeof(WAVEFORMATEX) == 18u, "x64 WAVEFORMATEX 结构体大小必须为 18 字节");
static_assert(sizeof(WAVEHDR) == 48u, "x64 WAVEHDR 结构体大小必须为 48 字节");
#endif

#include "audio/embedded_sfx.hpp"
#include "core/safe_mem.hpp"

#if !defined(IF_TACTICAL_STANDALONE_NO_READERS) && \
    __has_include("readers/equipment_reader.hpp") && \
    __has_include("readers/squad_reader.hpp")
#include "readers/equipment_reader.hpp"
#include "readers/squad_reader.hpp"
#define IF_TACTICAL_HAS_EQUIP_AND_SQUAD 1
#else
#define IF_TACTICAL_HAS_EQUIP_AND_SQUAD 0
#endif

#if __has_include("core/entity_catalog.hpp")
#include "core/entity_catalog.hpp"
#define IF_TACTICAL_HAS_HD2_CATALOG 1
#else
#define IF_TACTICAL_HAS_HD2_CATALOG 0
#endif

#if __has_include("core/hud_spec_constants.hpp")
#include "core/hud_spec_constants.hpp"
#define IF_TACTICAL_HAS_R68_CONSTANTS 1
#else
#define IF_TACTICAL_HAS_R68_CONSTANTS 0
#endif

namespace icefeather {

namespace {

// ============================================================================
// 1. 内部结构体偏移与协议边界常量（Build b26568081）
//    注: 大于 65535 的结构体内部字节偏移在代码字面量中使用十进制表示，
//        避免静态 RVA 扫描器误判为模块代码段 RVA；十六进制偏移均在注释标明。
// ============================================================================

// --- GameClock (*0x02CE14F8) 偏移 ---
// 证据 [A]: 0x00679584..0x006795F4 (mov rcx, [rax + 0x18]; divss [0x02247738] = 1000000.0f)
constexpr std::uintptr_t kClock_NowMicrosOffset       = 0x0018u;
constexpr double         kMicrosToSeconds             = 1.0e-6;
constexpr std::uint64_t  kMaxExactDoubleTimestampUs   = (1ULL << 53u);

// --- SharedResourceManager / 战备持有者全局表 (*0x02E38188) 偏移 ---
// 证据 [A]: 0x0060E9D9 & 0x0067944B (+0x2D800 = 186368u holder_count, stride 0x16C0)
//           0x00676F23 (+0x47710 = 292624u 16项 {kind, max_uses} 全局上限覆写表)
constexpr std::uintptr_t kStratRoot_HolderCountOffset = 186368u; // +0x2D800
constexpr std::uintptr_t kStratRoot_MaxUsesTblOffset  = 292624u; // +0x47710 (16 * 8B: {kind, max_uses})
constexpr std::uint32_t  kStratRoot_MaxUsesTblCap     = 16u;
constexpr std::uint32_t  kStratRoot_MaxHolders        = 32u;
constexpr std::uintptr_t kStratHolder_Stride          = 0x16C0u; // 5824B
constexpr std::uintptr_t kStratHolder_PeerIdOffset    = 0x0000u;
constexpr std::uintptr_t kStratHolder_StateOffset     = 0x0038u; // 56B
constexpr std::uintptr_t kStratState_EntriesOffset    = 0x0188u; // 392B
constexpr std::uintptr_t kStratState_EntryCountOffset = 0x0788u; // 1928B
constexpr std::uintptr_t kStratState_PeerIdOffset     = 0x09F8u; // 2552B (0x06771B1)
constexpr std::uint32_t  kStratState_MaxEntries       = 32u;
constexpr std::uintptr_t kStratEntry_Stride           = 0x0030u; // 48B
constexpr std::uint32_t  kStratType_Count             = 154u;    // 有效枚举 1..153

// --- StratagemInfo (*0x031870E0[kind]) 字段偏移 ---
// 证据 [A]: 0x005A0B80 (+0x40 code_ptr, +0x48 code_len), 0x00886C63 (f32 @ +0x68 base_cooldown)
//           0x008869E0 (+0x50 max_uses_per_mission, +0x94 cooldown_type, +0x10C parent_kind, +0x110 bit0)
constexpr std::uintptr_t kStratInfo_KindOffset        = 0x0000u;
constexpr std::uintptr_t kStratInfo_StableIdOffset    = 0x0004u;
constexpr std::uintptr_t kStratInfo_CodePtrOffset     = 0x0040u;
constexpr std::uintptr_t kStratInfo_CodeLenOffset     = 0x0048u;
constexpr std::uintptr_t kStratInfo_MaxUsesOffset     = 0x0050u;
constexpr std::uintptr_t kStratInfo_BaseCooldownOff   = 0x0068u;
constexpr std::uintptr_t kStratInfo_CooldownTypeOff   = 0x0094u;
constexpr std::uintptr_t kStratInfo_ParentKindOff     = 0x010Cu;
constexpr std::uintptr_t kStratInfo_ParentFlagOff     = 0x0110u;

// --- GetUpgradedMaxUses (*0x02CE2040 / *0x02E38230 / 0x02CA2DB0 / 0x02CC5C90) 偏移 ---
// 证据 [A]: 0x008869E0, 0x01208A50, 0x0120DF90 (0x5001F746 = StratagemMaxUses 舰桥升级词条)
constexpr std::uint32_t  kStatHash_StratagemMaxUses   = 0x5001F746u;
constexpr std::uint32_t  kStatModType_StratagemUses   = 0x011Bu;
constexpr std::uintptr_t kStatModMgr_CountOffset      = 0x3930u;
constexpr std::uintptr_t kStatModMgr_EntriesOffset    = 0x3938u; // 16B/项: +0x00 ptr, +0x08 uint32 type
constexpr std::uintptr_t kStatModEntry_Stride         = 16u;
constexpr std::uintptr_t kProg_LocMapStartOffset      = 859404u; // +0xD1D0C
constexpr std::uintptr_t kProg_LocMapEndOffset        = 859408u; // +0xD1D10
constexpr std::uintptr_t kProg_LocMapSlotsOffset      = 859464u; // +0xD1D48
constexpr std::uintptr_t kProg_SlotMetaBaseOffset     = 761060u; // +0xB9CE4 (stride 0x18, +0x08 loc_id)
constexpr std::uintptr_t kProg_SlotMetaStride         = 0x18u;
constexpr std::uintptr_t kProg_SlotStatsBaseOffset    = 7536u;   // +0x1D70 (stride 0xB8, +0x00 cnt, +0x04 hashes[])
constexpr std::uintptr_t kProg_SlotStatsStride        = 0xB8u;
constexpr std::uintptr_t kStatModTable_Stride         = 0x30u;
constexpr std::uint32_t  kStatModTable_Count          = 44u;

// --- AvatarManager (*0x02CE1EE0) 战备菜单打开位 (0x00AAA210) ---
constexpr std::uintptr_t kAvatarMgr_MapOffset         = 0x00F8u;
constexpr std::uintptr_t kAvatarMgr_Stride            = 0x1240u;
constexpr std::uintptr_t kAvatarMgr_MenuFlagsOffset   = 5499024u; // +0x53E890 (bit 9 = 战备菜单活跃)

// --- PlayerManager (*0x02CE1618) 与 LocalUser (*0x02E38228) 槽位关联偏移 ---
constexpr std::uintptr_t kPlayerMgr_CountOffset       = 0x0084u;
constexpr std::uintptr_t kPlayerMgr_PeerRowOffset     = 0x02C8u;
constexpr std::uintptr_t kPlayerMgr_PeerRowStride     = 0x0038u;
constexpr std::uintptr_t kLocalUser_LocalPeerOffset   = 45976u;  // +0x0B398
constexpr std::uintptr_t kLocalUser_SlotCountOffset   = 91024u;  // +0x16390
constexpr std::uintptr_t kLocalUser_SlotRowsOffset    = 91032u;  // +0x16398
constexpr std::uintptr_t kLocalUser_SlotRowStride     = 0x0020u;
constexpr std::uintptr_t kLocalUser_RowSlotIdxOffset  = 0x0014u;
constexpr std::uint32_t  kMaxLocalUserSlotRows        = 8u;

// --- HealthComponent (*0x02CE1838) 偏移（供飞鹰周围活体敌人数统计与 QScan 分批扫描）---
// 证据 [A]: 0x00934360 & 0x0058F4AA & 0x00939259:
//   +0x1010 uint32_t capacity, +0x1020 uint32_t live_count (<= 8192), +0x1030 map,
//   +0x1048 descriptors**, +0x1058 HealthRuntimeState440* (stride 0x1B8: +0x14 int32 hp,
//   +0x19C uint32 death_state), +0x1060 HealthExt28* (stride 0x1C: +0x14 int32 max_hp)
constexpr std::uintptr_t kHealth_CapacityOffset       = 0x1010u;
constexpr std::uintptr_t kHealth_LiveCountOffset      = 0x1020u;
constexpr std::uintptr_t kHealth_HashMapOffset        = 0x1030u;
constexpr std::uintptr_t kHealth_DescPtrArrayOff      = 0x1048u;
constexpr std::uintptr_t kHealth_StateArrayPtrOff     = 0x1058u;
constexpr std::uintptr_t kHealth_ExtArrayPtrOff       = 0x1060u;
constexpr std::uintptr_t kHealth_StateStride          = 0x01B8u;
constexpr std::uintptr_t kHealth_StateCurHpOff        = 0x0014u;
constexpr std::uintptr_t kHealth_StateDeathOff        = 0x019Cu;
constexpr std::uintptr_t kHealth_ExtStride            = 0x001Cu;
constexpr std::uintptr_t kHealth_ExtMaxHpOff          = 0x0014u;
constexpr std::uint32_t  kMaxHealthLiveScanCap        = 8192u;
constexpr std::uint32_t  kQScanFirstRoundBatchSize    = 512u;
constexpr std::uint32_t  kQScanIncrementalBatchSize   = 96u;

// --- FactionComponent (*0x02CE1E78) 偏移（严格 4B 步长）---
constexpr std::uintptr_t kFaction_EntityMapOffset     = 73808u; // +0x12050 EcsEntityHashMap
constexpr std::uintptr_t kFaction_RowsArrayOffset     = 73848u; // +0x12078 rows* (stride 4B)
constexpr std::size_t    kFaction_RowStride           = 4u;
constexpr std::uint32_t  kFaction_SuperEarth          = 1u;
constexpr std::uint32_t  kFaction_Terminid            = 2u;
constexpr std::uint32_t  kFaction_Illuminate          = 4u;
constexpr std::uint32_t  kFaction_Automaton           = 8u;
constexpr std::uint32_t  kFaction_MaxDenseIdx         = 65536u;

constexpr std::uint64_t  kQScanAvatarTypeHash         = 0x4D1C334D294DFA97ULL;
constexpr std::uint64_t  kQScanHellbombTypeHash       = 0xC6A87C428FD3C7A3ULL;
constexpr float          kQScanHeavyMaxHpThreshold    = 900.0f;

// --- 硬件键盘扫描码常量 (Windows Set 1 Scancode) ---
constexpr std::uint16_t  kScanCode_Key5               = 0x0006u; // 主键盘 '5'（自用背包默认键位）
constexpr std::uint16_t  kScanCode_LeftCtrl           = 0x001Du; // 左 Ctrl（战备菜单呼出）
constexpr std::uint16_t  kScanCode_KeyW               = 0x0011u; // W / 上 (dir=1)
constexpr std::uint16_t  kScanCode_KeyD               = 0x0020u; // D / 右 (dir=2)
constexpr std::uint16_t  kScanCode_KeyS               = 0x001Fu; // S / 下 (dir=3)
constexpr std::uint16_t  kScanCode_KeyA               = 0x001Eu; // A / 左 (dir=4)

#pragma pack(push, 1)
struct RawStratagemEntry48 {
    std::uint32_t kind;          // +0x00 StratagemType (1..153)
    std::uint32_t raw_uses;      // +0x04 剩余可用次数 (0xFFFFFFFFu = 无限)
    std::uint8_t  flags_08;      // +0x08 内部状态字节 (0x0678DDD)
    std::uint8_t  granted_09;    // +0x09: 0=玩家自选携带槽, 1=默认/任务统一配发槽 (state+0x191)
    std::uint8_t  granted_0a;    // +0x0A 兼容旧单元测试合成布局
    std::uint8_t  flags_hi[5];   // +0x0B 对齐与状态位
    std::uint64_t activation_us; // +0x10 本次冷却开始微秒时间戳
    std::uint64_t finish_us;     // +0x18 本次冷却结束微秒时间戳
    std::uint64_t arrival_us;    // +0x20 空投信标到达微秒时间戳
    std::uint64_t reserved_tail; // +0x28 尾部保留
};
static_assert(sizeof(RawStratagemEntry48) == 0x30, "RawStratagemEntry48 必须为 48 字节");

struct RawEntityDesc24 {
    std::uint64_t type_hash;  // +0x00 64 位类型哈希
    std::uint32_t entity_id;  // +0x08 ECS 实体 ID
    std::uint32_t unit_ref;   // +0x0C Stingray UnitRef.raw
    std::uint32_t network_id; // +0x10 网络同步 GOID
    std::uint32_t flags;      // +0x14 活跃标志
};
static_assert(sizeof(RawEntityDesc24) == 0x18, "RawEntityDesc24 必须为 24 字节");
#pragma pack(pop)

// ============================================================================
// 2. StratagemType 枚举常量（Build b26568081 注册表映射）
// ============================================================================
enum StratagemKindId : std::uint32_t {
    kKind_Eagle500kg         = 3u,   // EagleBomb (基础1次，升级2次)
    kKind_OrbitalGatling     = 4u,
    kKind_Commando           = 6u,
    kKind_FlameSentry        = 8u,
    kKind_AtEmplacement      = 9u,
    kKind_EmancipatorExo     = 10u,
    kKind_AtMines            = 12u,
    kKind_Stalwart           = 13u,
    kKind_C4Pack             = 14u,
    kKind_SoloSilo           = 16u,
    kKind_EagleAirstrike     = 18u,  // EagleAirstrike (基础2次，升级3次)
    kKind_OrbitalWalking     = 21u,
    kKind_ShieldRelay        = 22u,
    kKind_LaserSentry        = 23u,
    kKind_WarpPack           = 24u,
    kKind_Autocannon         = 25u,
    kKind_SupplyFrv          = 26u,
    kKind_PatriotExo         = 27u,
    kKind_Amr                = 28u,
    kKind_Eagle110mmCas      = 31u,  // EagleCAS (基础2/3次)
    kKind_HeavyMg            = 33u,
    kKind_AmmoRackResupply   = 34u,  // AmmoRack (标准补给战备)
    kKind_OrbitalEms         = 35u,
    kKind_EagleStrafe        = 36u,  // EagleStrafe (基础4次，升级5次)
    kKind_EagleSmoke         = 39u,  // EagleAirstrikeSmoke (基础2次，升级3次)
    kKind_EatNapalm          = 40u,
    kKind_OrbitalGas         = 42u,
    kKind_Hellbomb           = 43u,
    kKind_ShieldPack         = 44u,
    kKind_EmsMortarSentry    = 45u,
    kKind_EpochPlasma        = 46u,
    kKind_GasMines           = 47u,
    kKind_EagleRearm         = 51u,  // EagleRearm (飞鹰返航重装)
    kKind_GasMortarSentry    = 54u,
    kKind_RocketSentry       = 55u,
    kKind_AirburstLauncher   = 56u,
    kKind_HoverPack          = 57u,
    kKind_Railgun            = 58u,
    kKind_GuardDogFlame      = 59u,
    kKind_OrbitalRailcannon  = 60u,
    kKind_GrenadierWall      = 61u,
    kKind_Sterilizer         = 63u,
    kKind_LaserCannon        = 65u,
    kKind_QuasarCannon       = 66u,
    kKind_EagleCluster       = 68u,  // EagleClusterbombs (基础4次，升级5次)
    kKind_GatlingSentry      = 69u,
    kKind_DirectionalShield  = 70u,
    kKind_ArcThrower         = 71u,
    kKind_GuardDogRover      = 76u,
    kKind_OrbitalSmoke       = 77u,
    kKind_Spear              = 78u,
    kKind_GrenadeLauncher    = 83u,
    kKind_OrbitalPrecision   = 86u,
    kKind_MachineGun         = 95u,
    kKind_BallisticShield    = 99u,
    kKind_WaspLauncher       = 100u,
    kKind_SupplyBackpack     = 104u,
    kKind_OrbitalAirburst    = 106u,
    kKind_TeslaTower         = 107u,
    kKind_ReconFrv           = 108u,
    kKind_OrbitalNapalm      = 109u,
    kKind_OrbitalLaser       = 110u,
    kKind_AmmoRackReward     = 112u,
    kKind_Maxigun            = 113u,
    kKind_Flamethrower       = 115u,
    kKind_GuardDogLaser      = 118u,
    kKind_MortarSentry       = 120u,
    kKind_Orbital120mm       = 121u,
    kKind_ApMines            = 122u,
    kKind_PortableHellbomb   = 123u,
    kKind_MgSentry           = 124u,
    kKind_Reinforce          = 127u,
    kKind_Orbital380mm       = 128u,
    kKind_EagleGas           = 129u, // EagleAirstrikeGas (基础2次，升级3次)
    kKind_BeltGrenade        = 130u,
    kKind_Recoilless         = 133u,
    kKind_DeEscalator        = 134u,
    kKind_EagleNapalm        = 136u, // EagleAirstrikeNapalm (基础2次，升级3次)
    kKind_JumpPack           = 137u,
    kKind_AutocannonSentry   = 140u,
    kKind_IncendiaryMines    = 142u,
    kKind_EagleRocketAlt     = 143u, // EagleRocket (110mm Rocket Pods, 基础3次)
    kKind_GuardDogGas        = 146u,
    kKind_HmgEmplacement     = 148u,
    kKind_SosBeacon          = 149u,
    kKind_EagleMissileAlt    = 150u, // EagleMissile
    kKind_Eat17              = 151u,
};

struct StaticStratagemMeta {
    std::uint32_t kind;
    bool          is_eagle;
    bool          is_resupply;
    std::int32_t  base_min_max_uses; // 未升级机库时的保底满载次数（对齐 src_03_eagle.lua EAGLE[k].max）
    float         default_cd_sec;
    std::uint64_t icon_hash;         // 对齐原版 catalog.stratagem_icons 64 位哈希
    const char*   name_zh;
};

constexpr StaticStratagemMeta kKnownStratagems[] = {
    // --- 全部飞鹰系列战备（base_min_max_uses 严格对齐 src_03_eagle.lua L44-53，避免未升级机库 1/1 误判重装）---
    {kKind_Eagle500kg,        true,  false,  1, 8.0f,   0xF96A659EBFFDFBE4ULL, "500kg"},
    {kKind_EagleAirstrike,    true,  false,  2, 8.0f,   0xAE1FF433380F2B1AULL, "飞鹰空袭"},
    {kKind_Eagle110mmCas,     true,  false,  2, 8.0f,   0x3AEDE94D73A6369BULL, "110mm火箭"},
    {kKind_EagleStrafe,       true,  false,  4, 8.0f,   0x39032A0EE6990E4AULL, "飞鹰扫射"},
    {kKind_EagleSmoke,        true,  false,  2, 8.0f,   0xE768C8E161674303ULL, "飞鹰烟雾"},
    {kKind_EagleCluster,      true,  false,  4, 8.0f,   0x9665EAA5EBB73B41ULL, "集束炸弹"},
    {kKind_EagleGas,          true,  false,  2, 8.0f,   0x0D3C8F39571EAEA9ULL, "飞鹰毒气"},
    {kKind_EagleNapalm,       true,  false,  2, 8.0f,   0x3EC6A98542325181ULL, "汽油弹空袭"},
    {kKind_EagleRocketAlt,    true,  false,  3, 8.0f,   0x3AEDE94D73A6369BULL, "110mm火箭"},
    {kKind_EagleMissileAlt,   true,  false,  2, 8.0f,   0x3AEDE94D73A6369BULL, "飞鹰导弹"},

    // --- 共享补给与任务配发/增援战备 ---
    {kKind_AmmoRackResupply,  false, true,  -1, 160.0f, 0x89FB769B9CF03E58ULL, "补给"},
    {kKind_AmmoRackReward,    false, true,  -1, 160.0f, 0x89FB769B9CF03E58ULL, "补给"},
    {kKind_Reinforce,         false, false, -1, 120.0f, 0ULL,                  "增援"},
    {kKind_SosBeacon,         false, false, -1, 120.0f, 0ULL,                  "SOS信标"},
    {kKind_Hellbomb,          false, false, -1, 30.0f,  0ULL,                  "地狱火炸弹"},

    // --- 常见轨道/支援/背包/哨戒炮战备 ---
    {kKind_OrbitalGatling,    false, false, -1, 70.0f,  0xCC1AE3EE1883F5E4ULL, "轨道加特林"},
    {kKind_OrbitalWalking,    false, false, -1, 240.0f, 0x94AE892DADB6ABEDULL, "游走弹幕"},
    {kKind_OrbitalEms,        false, false, -1, 75.0f,  0x866864809C2204C9ULL, "轨道电磁"},
    {kKind_OrbitalGas,        false, false, -1, 75.0f,  0x78F1E50B852CFB79ULL, "轨道毒气"},
    {kKind_OrbitalRailcannon, false, false, -1, 210.0f, 0x802BAE2545D65292ULL, "轨道电磁炮"},
    {kKind_OrbitalSmoke,      false, false, -1, 100.0f, 0xA9944FD09947310FULL, "轨道烟雾"},
    {kKind_OrbitalPrecision,  false, false, -1, 90.0f,  0x53031033EE7A60E3ULL, "精准攻击"},
    {kKind_OrbitalAirburst,   false, false, -1, 100.0f, 0xAF257D46099B5B1BULL, "轨道空爆"},
    {kKind_OrbitalNapalm,     false, false, -1, 240.0f, 0x1393C79C3A21BC90ULL, "汽油弹幕"},
    {kKind_OrbitalLaser,      false, false,  3, 300.0f, 0x5E4086C313B3BB84ULL, "轨道激光"},
    {kKind_Orbital120mm,      false, false, -1, 180.0f, 0x9C9B3DCE316F1256ULL, "120mm弹幕"},
    {kKind_Orbital380mm,      false, false, -1, 240.0f, 0x90080A083B5CB566ULL, "380mm弹幕"},
    {kKind_Eat17,             false, false, -1, 70.0f,  0xCF20900C57479CA6ULL, "EAT-17"},
    {kKind_EatNapalm,         false, false, -1, 70.0f,  0xA211B6A2D5A3B5C9ULL, "燃烧筒"},
    {kKind_Commando,          false, false, -1, 120.0f, 0x8FA2534B83773256ULL, "突击兵"},
    {kKind_Recoilless,        false, false, -1, 480.0f, 0x938467B5FB78F74BULL, "无后坐力炮"},
    {kKind_Autocannon,        false, false, -1, 480.0f, 0xBB3D4D369252C9D2ULL, "机炮"},
    {kKind_Amr,               false, false, -1, 480.0f, 0xE9EE8E33BD31752EULL, "反器材"},
    {kKind_Stalwart,          false, false, -1, 480.0f, 0x2927B1EAA64D86FBULL, "盟友机枪"},
    {kKind_MachineGun,        false, false, -1, 480.0f, 0x4AC3CCFFFBA4FA71ULL, "MG-43"},
    {kKind_HeavyMg,           false, false, -1, 480.0f, 0x267AF54D199B9B65ULL, "重机枪"},
    {kKind_Railgun,           false, false, -1, 480.0f, 0x5A963EB78223547EULL, "磁轨炮"},
    {kKind_QuasarCannon,      false, false, -1, 480.0f, 0x9493D2068B2ED250ULL, "类星体"},
    {kKind_LaserCannon,       false, false, -1, 480.0f, 0xC423870A1F604D7EULL, "激光大炮"},
    {kKind_ArcThrower,        false, false, -1, 480.0f, 0xD29B6F004139C1EAULL, "电弧发射器"},
    {kKind_Flamethrower,      false, false, -1, 480.0f, 0x37666BD2F5547999ULL, "火焰喷射器"},
    {kKind_Sterilizer,        false, false, -1, 480.0f, 0x5952182C76B51D1CULL, "消毒喷射器"},
    {kKind_GrenadeLauncher,   false, false, -1, 480.0f, 0xC7CD49C76480B2B3ULL, "榴弹发射器"},
    {kKind_BeltGrenade,       false, false, -1, 480.0f, 0x58DF9B0FEBA4D998ULL, "弹链榴弹"},
    {kKind_DeEscalator,       false, false, -1, 480.0f, 0xE2191F8010434FDDULL, "镇暴榴弹"},
    {kKind_Spear,             false, false, -1, 480.0f, 0xFB05212C348660B8ULL, "长矛"},
    {kKind_AirburstLauncher,  false, false, -1, 480.0f, 0x840B878E77D6F2D2ULL, "空爆火箭"},
    {kKind_WaspLauncher,      false, false, -1, 480.0f, 0x80083F2A80F0A521ULL, "WASP"},
    {kKind_EpochPlasma,       false, false, -1, 480.0f, 0x45660FC429E7D2D4ULL, "纪元等离子"},
    {kKind_Maxigun,           false, false, -1, 480.0f, 0x64B93CCD55290E82ULL, "加特林机枪"},
    {kKind_SoloSilo,          false, false, -1, 300.0f, 0x90DEA232B10303D4ULL, "单兵发射井"},
    {kKind_SupplyBackpack,    false, false, -1, 480.0f, 0xE91AC7A0F72AC1FDULL, "补给背包"},
    {kKind_C4Pack,            false, false, -1, 480.0f, 0x286AD42DBC7314D0ULL, "C4背包"},
    {kKind_ShieldPack,        false, false, -1, 480.0f, 0xE2C2F655E0D20D76ULL, "护盾背包"},
    {kKind_DirectionalShield, false, false, -1, 480.0f, 0x4518898DF9888368ULL, "定向护盾"},
    {kKind_BallisticShield,   false, false, -1, 300.0f, 0x4825C710F80DA053ULL, "防弹盾"},
    {kKind_JumpPack,          false, false, -1, 480.0f, 0xE4456751DB440DDBULL, "喷气背包"},
    {kKind_HoverPack,         false, false, -1, 480.0f, 0xF245740ED2931B16ULL, "悬浮背包"},
    {kKind_WarpPack,          false, false, -1, 480.0f, 0x9B34A00D7838336BULL, "跃迁背包"},
    {kKind_PortableHellbomb,  false, false, -1, 300.0f, 0x1E8F939183A990BDULL, "便携地狱火"},
    {kKind_GuardDogRover,     false, false, -1, 480.0f, 0x835D14DEA199741EULL, "护卫犬"},
    {kKind_GuardDogLaser,     false, false, -1, 480.0f, 0x1832A7793911EB74ULL, "激光护卫犬"},
    {kKind_GuardDogGas,       false, false, -1, 480.0f, 0x94E071518262045DULL, "毒气护卫犬"},
    {kKind_GuardDogFlame,     false, false, -1, 480.0f, 0x94168B0DDDA263AFULL, "烈焰护卫犬"},
    {kKind_MgSentry,          false, false, -1, 90.0f,  0x2D59FD6C06DDFECBULL, "机枪哨戒"},
    {kKind_GatlingSentry,     false, false, -1, 150.0f, 0x4B577C74635A7555ULL, "加特林哨戒"},
    {kKind_MortarSentry,      false, false, -1, 180.0f, 0x564C07B6A4144FB3ULL, "迫击炮哨戒"},
    {kKind_EmsMortarSentry,   false, false, -1, 180.0f, 0xF33C816DF715686AULL, "电磁迫击炮"},
    {kKind_GasMortarSentry,   false, false, -1, 180.0f, 0x42EA13ED9EF15021ULL, "毒气迫击炮"},
    {kKind_AutocannonSentry,  false, false, -1, 150.0f, 0xDCCA83A50E2BBB6FULL, "机炮哨戒"},
    {kKind_RocketSentry,      false, false, -1, 150.0f, 0x07B12E63DE39AAC9ULL, "火箭哨戒"},
    {kKind_FlameSentry,       false, false, -1, 150.0f, 0x89509CECADFF38E7ULL, "火焰哨戒"},
    {kKind_LaserSentry,       false, false, -1, 150.0f, 0xEE6A25E8C10F59B0ULL, "激光哨戒"},
    {kKind_TeslaTower,        false, false, -1, 120.0f, 0xC494423C82545847ULL, "特斯拉塔"},
    {kKind_HmgEmplacement,    false, false, -1, 180.0f, 0xBD881825D4655014ULL, "重机枪阵地"},
    {kKind_AtEmplacement,     false, false, -1, 180.0f, 0x6BE43825767C4437ULL, "反坦炮阵地"},
    {kKind_GrenadierWall,     false, false, -1, 120.0f, 0x605B3025CA4368BFULL, "榴弹掩体"},
    {kKind_ShieldRelay,       false, false, -1, 90.0f,  0xCF6EE0FF5BAAA7D9ULL, "护盾中继器"},
    {kKind_ApMines,           false, false, -1, 120.0f, 0x70FFBE63C3C5252AULL, "反步兵地雷"},
    {kKind_IncendiaryMines,   false, false, -1, 120.0f, 0xA3B1D523ADCFA2C3ULL, "燃烧地雷"},
    {kKind_AtMines,           false, false, -1, 120.0f, 0xBBC50C4F93B693D2ULL, "反坦克地雷"},
    {kKind_GasMines,          false, false, -1, 120.0f, 0xDFCA79C9DCA2B66DULL, "毒气地雷"},
    {kKind_PatriotExo,        false, false,  2, 600.0f, 0x396ECA60A6E80E17ULL, "爱国者机甲"},
    {kKind_EmancipatorExo,    false, false,  2, 600.0f, 0xCCA47E13FC4682E8ULL, "解放者机甲"},
    {kKind_ReconFrv,          false, false, -1, 480.0f, 0x4269783E5C3F1157ULL, "侦察车"},
    {kKind_SupplyFrv,         false, false, -1, 480.0f, 0xF8A54F24DB5FAF1DULL, "补给侦察车"},
};

[[nodiscard]] const StaticStratagemMeta* FindStaticStratagemMeta(std::uint32_t kind) noexcept {
    for (const auto& m : kKnownStratagems) {
        if (m.kind == kind) {
            return &m;
        }
    }
    return nullptr;
}

// ============================================================================
// 3. 原版 01 声音 7 大 Boss 哈希表（含利维坦 enemy_15）& 05 QScan 可击杀敌军中英文与重甲真值表
//    (逐项对齐 src_01_proximity.lua L54-61 与 src_05_squad.lua L11620-12035)
// ============================================================================
[[nodiscard]] constexpr bool IsProximityBossTypeHash(std::uint64_t h) noexcept {
    switch (h) {
        case 0x9E2E17F2CCCCAFDDULL: // 吐酸泰坦 (enemy_01)
        case 0xEF04CB84D097A497ULL: // 孢裂吐酸泰坦 (enemy_02)
        case 0xD465D9C7F77A07CBULL: // 虫巢领主 / 霸王虫 (enemy_03)
        case 0xD37E8D120D2836E3ULL: // 移动工厂 (enemy_16)
        case 0x30F2DEE2333F227AULL: // 噪轰引擎 / 干扰移动工厂 (enemy_17)
        case 0xBC242702FB46B7E7ULL: // 噪轰引擎 (enemy_18)
        case 0xBC242702FB46BD78ULL: // 噪轰引擎 (b26568081 额外哈希)
        case 0xF22D027B37BEF107ULL: // 利维坦 (enemy_15 主哈希)
        case 0xF22D027B37BEEBAAULL: // 利维坦 (enemy_15 b26568081 目录变体哈希)
        case 0x960B48A421A3FAAAULL: // 蟑龙 (Dragonroach)
            return true;
        default:
            return false;
    }
}

[[nodiscard]] bool IsConfiguredProximityThreatEnabled(
    const ProximitySettings& s,
    std::uint64_t type_hash) noexcept {
    switch (type_hash) {
        case 0xF22D027B37BEEBAAULL: // 利维坦变体 -> enemy_15
        case 0xBC242702FB46BD78ULL: // 噪轰引擎额外哈希 -> enemy_18
        case 0x960B48A421A3FAAAULL: // 蟑龙 -> enemy_01/02/35
        case 0xBB2984B9B83EBFD1ULL: // 猎杀器变体 3 -> enemy_13/14
            return IsProximityEnemyHashEnabled(s, type_hash);
        case 0x137988CEA16458E2ULL: // 巨型碾压者变体 -> enemy_22
            return IsProximityEnemyHashEnabled(s, 0x137988CEA16458F7ULL);
        case 0x1897BDD32105D2DCULL: // 巨型炙炎者 MK2 -> enemy_20 / enemy_25
            return IsProximityEnemyHashEnabled(s, 0x3E0537D606438FEAULL) ||
                   IsProximityEnemyHashEnabled(s, 0xE44EC9F9B3FE1D2AULL);
        default:
            break;
    }
    for (std::size_t i = 0u; i < kProximityEnemyCount; ++i) {
        if (kProximityEnemyHashes[i] == type_hash) {
            return s.enemy_enabled[i];
        }
    }
    return true;
}

struct QScanEnemyCatalogEntry {
    std::uint64_t hash;
    bool          is_qscan_heavy; // 严格对齐 src_05_squad.lua HEAVY_NAMES
    std::uint8_t  tier;
    const char*   name_zh;
    const char*   name_en;
};

// 原版可扫描敌方战斗单位名录（已剔除平民、爆炸桶、纯建筑结构物，对齐 info.kind=='enemy' / kill==true）
constexpr QScanEnemyCatalogEntry kQScanEnemyCatalog[] = {
    // --- 重甲与超重型核心目标 (HEAVY_NAMES) ---
    {0x9E2E17F2CCCCAFDDULL, true,  ThreatTier_Apex,   "吐酸泰坦",         "Bile Titan"},
    {0xEF04CB84D097A497ULL, true,  ThreatTier_Apex,   "孢裂吐酸泰坦",     "Spore Burst Bile Titan"},
    {0xD465D9C7F77A07CBULL, true,  ThreatTier_Apex,   "霸王虫",           "Hivelord"},
    {0x1A7FCDFF98C664B0ULL, true,  ThreatTier_Heavy,  "强袭虫",           "Charger"},
    {0x3AFF5FD7D5450B99ULL, true,  ThreatTier_Heavy,  "巨兽级强袭虫",     "Charger Behemoth"},
    {0xA05BD1EC67B3AC4CULL, true,  ThreatTier_Heavy,  "巨兽级强袭虫",     "Charger Behemoth MK2"},
    {0x0AB7B92B131C228CULL, true,  ThreatTier_Heavy,  "爆裂强袭虫",       "Rupture Charger"},
    {0x6B202392F4AB605EULL, true,  ThreatTier_Heavy,  "孢子强袭虫",       "Spore Charger"},
    {0xDCF8E74212FBEE3BULL, true,  ThreatTier_Heavy,  "穿刺虫",           "Impaler"},
    {0x965EAE5A51ACDD4AULL, true,  ThreatTier_Heavy,  "猎杀器",           "Harvester"},
    {0xD63FCBFF0851B7AFULL, true,  ThreatTier_Heavy,  "猎杀器",           "Harvester MK2"},
    {0xBB2984B9B83EBFD1ULL, true,  ThreatTier_Heavy,  "猎杀器",           "Harvester"},
    {0xF22D027B37BEF107ULL, true,  ThreatTier_Apex,   "利维坦",           "Leviathan"},
    {0xF22D027B37BEEBAAULL, true,  ThreatTier_Apex,   "利维坦",           "Leviathan"},
    {0xD37E8D120D2836E3ULL, true,  ThreatTier_Apex,   "移动工厂",         "Factory Strider"},
    {0x30F2DEE2333F227AULL, true,  ThreatTier_Apex,   "移动工厂",         "Jammer Factory Strider"},
    {0xBC242702FB46B7E7ULL, true,  ThreatTier_Apex,   "噪轰引擎",         "Vox Engine"},
    {0x96BA14C9EBB49CE1ULL, true,  ThreatTier_Heavy,  "巨型抹煞者",       "Hulk"},
    {0x1E66EE1F6F7FD00EULL, true,  ThreatTier_Heavy,  "巨型抹煞者",       "Hulk Obliterator"},
    {0x3E0537D606438FEAULL, true,  ThreatTier_Heavy,  "巨型炙炎者",       "Hulk Scorcher"},
    {0x137988CEA16458F7ULL, true,  ThreatTier_Heavy,  "巨型碾压者",       "Hulk Bruiser"},
    {0x6DAB2EADF5D8B692ULL, true,  ThreatTier_Heavy,  "巨型烈焰轰炸者",   "Hulk Firebomber"},
    {0xE0353177F1329573ULL, true,  ThreatTier_Heavy,  "巨型烈焰轰炸者",   "Conflagration Devastator"},
    {0xC2B9EB21B06F8378ULL, true,  ThreatTier_Heavy,  "巨型烈焰轰炸者",   "Hulk Firebomber Flag"},
    {0x32CDEADA234FB8DFULL, true,  ThreatTier_Heavy,  "喷气旅巨型碾压者", "Jet Brigade Hulk Bruiser"},
    {0xE44EC9F9B3FE1D2AULL, true,  ThreatTier_Heavy,  "喷气旅巨型炙炎者", "Jet Brigade Hulk Scorcher"},
    {0x1897BDD32105D2DCULL, true,  ThreatTier_Heavy,  "喷气旅巨型炙炎者", "Hulk Scorcher MK2"},
    {0x53D8919D7B8ABD67ULL, true,  ThreatTier_Heavy,  "湮灭坦克",         "Annihilator Tank"},
    {0x31BAE74D2F064D8DULL, true,  ThreatTier_Heavy,  "湮灭坦克",         "Annihilator Tank MK2"},
    {0x16023E554FEE830EULL, true,  ThreatTier_Heavy,  "湮灭坦克",         "Cyborg Tank LMG"},
    {0x8FB47DD28B398CF7ULL, true,  ThreatTier_Heavy,  "湮灭坦克",         "Annihilator Tank Heavy Fusion Cannon"},
    {0xB8580CAC32214FC0ULL, true,  ThreatTier_Heavy,  "湮灭坦克",         "Cyborg Tank Cannon Turret"},
    {0xC6449FFD9EA3779CULL, true,  ThreatTier_Heavy,  "碎裂坦克",         "Shredder Tank"},
    {0x49674794A165EDA8ULL, true,  ThreatTier_Heavy,  "碎裂坦克",         "Shredder Tank Fusion Autocannon"},
    {0x63DF3D07B7424588ULL, true,  ThreatTier_Heavy,  "铁幕坦克",         "Barrager Tank"},
    {0x5D142C3A73EBC634ULL, true,  ThreatTier_Heavy,  "铁幕坦克",         "Barrager Tank Ballistic Missile"},
    {0xEF570293245A17C2ULL, false, ThreatTier_Heavy,  "战争纵步者",       "War Strider"},
    {0x2CF3488C4845F8BDULL, false, ThreatTier_Heavy,  "炮塔",             "Cannon Turret"},
    {0xABDB2E2A0479D8CAULL, false, ThreatTier_Heavy,  "炮塔",             "Cannon Turret MK2"},
    {0x282EB766C1FFA6A1ULL, false, ThreatTier_Flying, "炮舰",             "Gunship"},

    // --- 中型与轻型可击杀敌军单位 ---
    {0xF79CD8BB654397DFULL, false, ThreatTier_Medium, "阿尔法指挥官",     "Alpha Commander"},
    {0xD522FD4748D443A5ULL, false, ThreatTier_Medium, "虫族指挥官",       "Brood Commander"},
    {0xF540CA9D9D4A422EULL, false, ThreatTier_Medium, "追踪虫",           "Stalker"},
    {0xD1E990BAF22D5A52ULL, false, ThreatTier_Medium, "掠食追踪虫",       "Predator Stalker"},
    {0x883401AF2A98A5F6ULL, false, ThreatTier_Light,  "掠食追猎虫",       "Predator Hunter"},
    {0x36AA99CCE5E60146ULL, false, ThreatTier_Medium, "胆汁喷涌虫",       "Bile Spewer"},
    {0xCCAE5264ACD591B7ULL, false, ThreatTier_Medium, "胆汁喷涌虫",       "Bile Spewer MK2"},
    {0x6021E22338333D88ULL, false, ThreatTier_Medium, "抚育喷涌虫",       "Nursing Spewer"},
    {0xCC7022FDD172089BULL, false, ThreatTier_Medium, "抚育喷涌虫",       "Nursing Spewer MK2"},
    {0xA381A11C07D3EB94ULL, false, ThreatTier_Medium, "爆裂喷涌虫",       "Rupture Spewer"},
    {0xA1F37BF2A40FBDE4ULL, false, ThreatTier_Medium, "虫窝护卫",         "Hive Guard"},
    {0xEACEE39FA017B495ULL, false, ThreatTier_Light,  "武斗虫",           "Warrior"},
    {0xBE39E313A1E46BB9ULL, false, ThreatTier_Light,  "武斗虫",           "Warrior MK2"},
    {0x32541FC4EC7C9CDCULL, false, ThreatTier_Light,  "武斗虫",           "Warrior MK3"},
    {0x4E97FB073BDC7A4BULL, false, ThreatTier_Light,  "武斗虫",           "Warrior MK2"},
    {0xB2A6FA1E4284C7E6ULL, false, ThreatTier_Light,  "武斗虫",           "Warrior"},
    {0x10081ACEF6163EF6ULL, false, ThreatTier_Light,  "胆汁武斗虫",       "Bile Warrior"},
    {0x728421351D440EBCULL, false, ThreatTier_Light,  "孢裂武斗虫",       "Spore Burst Warrior"},
    {0xA35207C6F2150806ULL, false, ThreatTier_Light,  "爆裂武斗虫",       "Rupture Warrior"},
    {0xD9511E9F6BD62E3FULL, false, ThreatTier_Light,  "追猎虫",           "Hunter"},
    {0x3D0E03E2D574E1CAULL, false, ThreatTier_Light,  "追猎虫",           "Hunter MK2"},
    {0x5CA832447445C0BAULL, false, ThreatTier_Light,  "追猎虫",           "Hunter MK3"},
    {0x1F0A91729C0004E0ULL, false, ThreatTier_Light,  "孢裂追猎虫",       "Spore Burst Hunter"},
    {0xAAB438596F5E8FD9ULL, false, ThreatTier_Light,  "猛扑虫",           "Pouncer"},
    {0x8FF0A839830A7692ULL, false, ThreatTier_Light,  "食腐虫",           "Scavenger"},
    {0x51EEA86BF6997E4EULL, false, ThreatTier_Light,  "食腐虫",           "Scavenger MK2"},
    {0x9A8A3AAE287B230CULL, false, ThreatTier_Light,  "食腐虫",           "Scavenger MK3"},
    {0xDFBACBD977A948DCULL, false, ThreatTier_Light,  "食腐虫",           "Scavenger MK2"},
    {0xDB964631BE1CF501ULL, false, ThreatTier_Light,  "孢裂食腐虫",       "Spore Burst Scavenger"},
    {0x72A83E49CED6DB3DULL, false, ThreatTier_Light,  "胆汁吐沫虫",       "Bile Spitter"},
    {0x64090088502435DDULL, false, ThreatTier_Flying, "尖啸虫",           "Shrieker"},
    {0xF0B26FA9258128D3ULL, false, ThreatTier_Flying, "尖啸虫",           "Gloom Shrieker"},
    {0x960B48A421A3FAAAULL, true,  ThreatTier_Apex,   "蟑龙",             "Dragonroach"},

    // --- 机器人中轻型战斗单位 ---
    {0xC626D2BB495A202DULL, false, ThreatTier_Medium, "蹂躏者",           "Devastator"},
    {0xAE63E525853D7044ULL, false, ThreatTier_Medium, "蹂躏者",           "Devastator MK3"},
    {0xF8B5A81A86D5D4EBULL, false, ThreatTier_Medium, "重型蹂躏者",       "Heavy Devastator"},
    {0xB92435FBF60F0748ULL, false, ThreatTier_Medium, "重型蹂躏者",       "Heavy Devastator MK2"},
    {0x91EBD77931110AFCULL, false, ThreatTier_Medium, "重型蹂躏者",       "Heavy Devastator MK3"},
    {0x9647B00CC3A9D36FULL, false, ThreatTier_Medium, "火箭蹂躏者",       "Rocket Devastator"},
    {0xF66D0BAD8693779AULL, false, ThreatTier_Medium, "火箭蹂躏者",       "Rocket Devastator MK2"},
    {0x57EED0EAC346CD9DULL, false, ThreatTier_Medium, "烈火蹂躏者",       "Incendiary Devastator"},
    {0x58B2B86C11369241ULL, false, ThreatTier_Medium, "燃烧机枪蹂躏者",   "Incendiary MG Devastator"},
    {0xC9BCCCB0A54A82A4ULL, false, ThreatTier_Medium, "燃烧火箭奇袭者",   "Incendiary Rocket Devastator"},
    {0xBE743B2FAA3A6E26ULL, false, ThreatTier_Medium, "喷气旅蹂躏者",     "Jet Brigade Devastator"},
    {0x33B3E0CE8D179EECULL, false, ThreatTier_Medium, "喷气旅蹂躏者",     "Jet Brigade Devastator"},
    {0xA6A68D8AF177F3A1ULL, false, ThreatTier_Medium, "狂暴者",           "Berserker"},
    {0x54E107DACF6929CBULL, false, ThreatTier_Medium, "狂暴者",           "Berserker MK2"},
    {0xB5DBC0C240C921ADULL, false, ThreatTier_Medium, "狂暴者",           "Incendiary Berserker"},
    {0xD5792F6856B06BA4ULL, false, ThreatTier_Medium, "喷气旅狂暴者",     "Jet Brigade Berserker"},
    {0xF8131632AA867107ULL, false, ThreatTier_Medium, "侦察纵步者",       "Scout Strider"},
    {0x2A346BF4552997E2ULL, false, ThreatTier_Medium, "侦察纵步者",       "Scout Strider HMG"},
    {0x9076EEED17FCEE35ULL, false, ThreatTier_Medium, "强化侦察纵步者",   "Reinforced Scout Strider"},
    {0x0002BA767DF856F3ULL, false, ThreatTier_Light,  "劫掠者",           "Marauder"},
    {0x64BA5F030B114EC1ULL, false, ThreatTier_Light,  "装甲兵",           "Raider"},
    {0x9F57782F00E6ED20ULL, false, ThreatTier_Light,  "装甲兵",           "Trooper"},
    {0x7B48CACDBACB3881ULL, false, ThreatTier_Light,  "装甲兵",           "Trooper MK2"},
    {0x4019623142351CB6ULL, false, ThreatTier_Light,  "装甲兵",           "Trooper MK3"},
    {0x7ECE5304F868F6B3ULL, false, ThreatTier_Light,  "装甲兵",           "Trooper"},
    {0xFB9937035D652C43ULL, false, ThreatTier_Light,  "装甲兵",           "Trooper"},
    {0x257D805CAA7E10C0ULL, false, ThreatTier_Light,  "装甲兵",           "Shotgun Trooper"},
    {0x30CF04B2EC8C9BD4ULL, false, ThreatTier_Light,  "装甲兵",           "Scout Raider"},
    {0xA71AAFD82C6EBC92ULL, false, ThreatTier_Light,  "机械统帅",         "Commissar"},
    {0x215CE160A17BE4CDULL, false, ThreatTier_Light,  "喷气旅机械统帅",   "Jet Brigade Commissar"},
    {0xAF0F9B3A163787A5ULL, false, ThreatTier_Light,  "喷气旅装甲兵",     "Jet Brigade Trooper"},
    {0x856E9710E45E760FULL, false, ThreatTier_Light,  "喷气旅装甲兵",     "Jet Brigade Raider"},
    {0xA4552F97033392F4ULL, false, ThreatTier_Light,  "机枪奇袭者",       "Jet Brigade MG Raider"},
    {0xB4ED319B39F5457BULL, false, ThreatTier_Light,  "机枪奇袭者",       "MG Raider"},
    {0xAE57FCDB49F74E98ULL, false, ThreatTier_Light,  "机枪奇袭者",       "Trooper MK2 MG"},
    {0x426B3DF007BE9F18ULL, false, ThreatTier_Light,  "机枪奇袭者",       "MG Raider Backpack"},
    {0x2A12104F2853AE16ULL, false, ThreatTier_Light,  "火箭奇袭者",       "Rocket Raider"},
    {0xB056F8FC74ABA02DULL, false, ThreatTier_Light,  "特攻奇袭者",       "Cannon Trooper"},
    {0x82A87AD8D595B2BAULL, false, ThreatTier_Light,  "炙焰装甲兵",       "Pyro Trooper"},
    {0xE683D2CA5618D74AULL, false, ThreatTier_Light,  "炙焰装甲兵",       "Incendiary Raider"},
    {0xFC8DEC78BE8AB47DULL, false, ThreatTier_Medium, "毁灭者",           "Devastator MK2"},

    // --- 光能族战斗单位 ---
    {0xDA40BB347C7447F2ULL, false, ThreatTier_Medium, "监视者",           "Overseer"},
    {0xF1610AC48CDC5240ULL, false, ThreatTier_Medium, "监视者",           "Overseer"},
    {0x08E6FFC2474287BDULL, false, ThreatTier_Medium, "崇高监视者",       "Overseer MK2"},
    {0x604A794EC45BB820ULL, false, ThreatTier_Flying, "崇高监视者",       "Elevated Overseer"},
    {0xE8F19A0AA958E46DULL, false, ThreatTier_Medium, "新月监视者",       "Crescent Overseer"},
    {0xAC60E78435098C9DULL, false, ThreatTier_Flying, "守望者",           "Watcher"},
    {0x19E18B46EC55D94AULL, false, ThreatTier_Flying, "刺魟",             "Stingray"},
    {0x67DC32DCA4F02D33ULL, false, ThreatTier_Medium, "肉瘤体",           "Fleshmob"},
    {0x905809A4C28D8A45ULL, false, ThreatTier_Medium, "粉碎者",           "Crusher"},
    {0xCC188F0C80505C6CULL, false, ThreatTier_Medium, "粉碎者",           "Bladed Body Horror"},
    {0x78E1497571012C47ULL, false, ThreatTier_Light,  "无票者",           "Voteless Light"},
    {0x0ADC9F9173AD8E1DULL, false, ThreatTier_Light,  "无票者",           "Voteless Medium"},
    {0x44458A2C52B002FBULL, false, ThreatTier_Light,  "无票者",           "Voteless Heavy"},
    {0xD8CBC4A807A6D035ULL, false, ThreatTier_Light,  "乱斗者",           "Brawler"},
    {0x09FE0BE51A23396CULL, false, ThreatTier_Medium, "激进先锋",         "Female Agiator"},
    {0x9D8827FED763650EULL, false, ThreatTier_Medium, "激进先锋",         "Male Agitator"},
    {0x746A7F3BEDA32699ULL, false, ThreatTier_Light,  "惑乱者",           "Male Radical"},
    {0xCBB1BA3366009C3AULL, false, ThreatTier_Light,  "惑乱者",           "Female Radical"},
    {0x20B9C7734DAEAD65ULL, false, ThreatTier_Medium, "证真者",           "Veracitor"},
    {0x453FE22C634EB30FULL, false, ThreatTier_Medium, "御门者",           "Gatekeeper"},
};

[[nodiscard]] const QScanEnemyCatalogEntry* FindQScanEnemyCatalog(std::uint64_t type_hash) noexcept {
    for (const auto& e : kQScanEnemyCatalog) {
        if (e.hash == type_hash) {
            return &e;
        }
    }
    return nullptr;
}

struct QScanEnemyMatch {
    bool         is_heavy{false};
    std::uint8_t tier{ThreatTier_None};
    const char*  name_zh{nullptr};
    const char*  name_en{nullptr};
};

[[nodiscard]] bool IsNonEnemyHardExcluded(std::uint64_t type_hash) noexcept {
    if (type_hash == 0ULL ||
        type_hash == kQScanAvatarTypeHash ||
        type_hash == kQScanHellbombTypeHash) {
        return true;
    }
#if IF_TACTICAL_HAS_HD2_CATALOG
    if (type_hash == hd2_catalog::kHellbombTypeHash) {
        return true;
    }
    if (const auto* ecat = hd2_catalog::FindEntity(type_hash)) {
        if (ecat->IsAvatar() || ecat->IsFriendly()) {
            return true;
        }
        // 注: IsStructure() 必须延后至 Tier 1 精确表/35白名单之后判定（0xBB2984B9B83EBFD1 猎杀器为 0x08）；
        //     flags == 0x00u 未标注变体不可在此处误杀，需穿透至目录/4B 阵营兜底。
    }
#endif
    return false;
}

// 3 级 QScan / 飞鹰敌军统一识别链（与 WorldEnemiesReader::Classify 一致）：
//   1) 35 种重甲预警表 / 精确静态目录 kQScanEnemyCatalog（优先于 IsStructure/FindFacility）
//   2) hd2_catalog::FindEntity(518 实体目录，flags==0x00u 未标注变体穿透向下兜底)
//   3) FactionComponent 4B 阵营兜底 (2=虫族, 4=光能, 8=机器人)
[[nodiscard]] bool ClassifyQScanEnemy(
    std::uint64_t type_hash,
    float eff_max_hp,
    std::uint32_t entity_faction,
    QScanEnemyMatch& out) noexcept {
    out = QScanEnemyMatch{};
    if (entity_faction == kFaction_SuperEarth || IsNonEnemyHardExcluded(type_hash)) {
        return false;
    }

    // Tier 1a: 原版 110+ QScan 精确战斗单位目录
    if (const QScanEnemyCatalogEntry* exact = FindQScanEnemyCatalog(type_hash)) {
        out.is_heavy = exact->is_qscan_heavy;
        out.tier     = exact->tier;
        out.name_zh  = exact->name_zh;
        out.name_en  = exact->name_en;
        return true;
    }

    // Tier 1b: 35 种大型威胁预警白名单（含 #35 未知重型单位及 0xBB2984B9B83EBFD1 猎杀器等）
#if IF_TACTICAL_HAS_R68_CONSTANTS
    if (const auto* wl = spec::proximity::FindProximityEnemy(type_hash)) {
        const bool is_boss = wl->is_boss || IsProximityBossTypeHash(type_hash);
        out.tier           = is_boss ? ThreatTier_Apex : ThreatTier_Heavy;
        out.is_heavy       = !spec::kill::IsCommanderExcludedFromHeavy(type_hash);
        out.name_zh        = wl->cn_name.data();
        out.name_en        = wl->cn_name.data();
#if IF_TACTICAL_HAS_HD2_CATALOG
        if (const auto* ecat = hd2_catalog::FindEntity(type_hash)) {
            if (ecat->name_en != nullptr && ecat->name_en[0] != '\0') {
                out.name_en = ecat->name_en;
            }
        }
#endif
        return true;
    }
#endif

    // Tier 2: 内置 518 实体目录（先排除建筑结构/独立设施表；flags == 0x00u 变体绝不提前返回，穿透到 Tier 3！）
#if IF_TACTICAL_HAS_HD2_CATALOG
    if (const auto* ecat = hd2_catalog::FindEntity(type_hash)) {
        if (ecat->IsStructure()) {
            return false;
        }
        if (ecat->IsEnemy()) {
            if (hd2_catalog::FindFacility(type_hash) != nullptr) {
                return false;
            }
            const bool excluded_cmd =
#if IF_TACTICAL_HAS_R68_CONSTANTS
                spec::kill::IsCommanderExcludedFromHeavy(type_hash);
#else
                false;
#endif
            const float heavy_thr =
#if IF_TACTICAL_HAS_R68_CONSTANTS
                spec::kill::kHeavyEnemyMinMaxHealth;
#else
                kQScanHeavyMaxHpThreshold;
#endif
            out.is_heavy = (ecat->tier == hd2_catalog::EnemyTier::Heavy) ||
                           (!excluded_cmd && eff_max_hp >= heavy_thr);
            switch (ecat->tier) {
                case hd2_catalog::EnemyTier::Heavy:  out.tier = ThreatTier_Heavy; break;
                case hd2_catalog::EnemyTier::Flying: out.tier = ThreatTier_Flying; break;
                case hd2_catalog::EnemyTier::Medium: out.tier = ThreatTier_Medium; break;
                case hd2_catalog::EnemyTier::Light:  out.tier = ThreatTier_Light; break;
                default:
                    out.tier = out.is_heavy ? ThreatTier_Heavy : ThreatTier_Light;
                    break;
            }
            out.name_zh = (ecat->name_zh_hans != nullptr && ecat->name_zh_hans[0] != '\0')
                ? ecat->name_zh_hans : "未知敌军";
            out.name_en = (ecat->name_en != nullptr && ecat->name_en[0] != '\0')
                ? ecat->name_en : "Unknown Enemy";
            return true;
        }
    }
    if (hd2_catalog::FindFacility(type_hash) != nullptr) {
        return false;
    }
#endif

    // Tier 3: 全变体模组敌人 4B FactionComponent 阵营兜底 (2=虫族, 4=光能, 8=机器人)
    if (eff_max_hp >= 1.0f && eff_max_hp <= 1.0e7f) {
        const bool is_heavy = (eff_max_hp >= kQScanHeavyMaxHpThreshold);
        if (entity_faction == kFaction_Terminid) {
            out.is_heavy = is_heavy;
            out.tier     = is_heavy ? ThreatTier_Heavy : ThreatTier_Light;
            out.name_zh  = "虫族单位";
            out.name_en  = "Terminid";
            return true;
        }
        if (entity_faction == kFaction_Illuminate) {
            out.is_heavy = is_heavy;
            out.tier     = is_heavy ? ThreatTier_Heavy : ThreatTier_Light;
            out.name_zh  = "光能单位";
            out.name_en  = "Illuminate";
            return true;
        }
        if (entity_faction == kFaction_Automaton) {
            out.is_heavy = is_heavy;
            out.tier     = is_heavy ? ThreatTier_Heavy : ThreatTier_Light;
            out.name_zh  = "机器人单位";
            out.name_en  = "Automaton";
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool ReadClampedHealthLiveCount(
    std::uintptr_t health_mgr,
    std::uint32_t& out_live_cnt) noexcept {
    out_live_cnt = 0u;
    const std::uint32_t raw_live =
        SafeReadValue<std::uint32_t>(health_mgr + kHealth_LiveCountOffset, 0xFFFFFFFFu);
    if (raw_live > kMaxHealthLiveScanCap) {
        return false;
    }
    std::uint32_t capacity = 0u;
    std::uint32_t live     = raw_live;
    if (SafeRead(health_mgr + kHealth_CapacityOffset, capacity) &&
        capacity > 0u &&
        capacity <= kMaxHealthLiveScanCap &&
        live > capacity) {
        live = capacity;
    }
    out_live_cnt = live;
    return true;
}

void CopySafeUtf8(char* dst, std::size_t dst_cap, const char* src) noexcept {
    if (dst == nullptr || dst_cap == 0u) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    std::size_t i = 0u;
    for (; i + 1u < dst_cap && src[i] != '\0'; ++i) {
        dst[i] = src[i];
    }
    dst[i] = '\0';
}

// 依据战备 kind 或 icon_hash 获取用户配置的 8 款飞鹰单项剩余阈值（严格限制 1..2，对齐 src_03_eagle.lua L602）
[[nodiscard]] std::int32_t GetConfiguredSingleEagleThreshold(
    const StratagemSlotSnapshot& st,
    const EagleRearmSettings& eagle_cfg) noexcept {
    auto clamp12 = [](std::int32_t v, std::int32_t def) noexcept {
        return std::clamp(v > 0 ? v : def, 1, 2);
    };
    switch (st.stratagem_kind) {
        case kKind_Eagle500kg:      return clamp12(eagle_cfg.uses_bomb_500kg,   1);
        case kKind_EagleAirstrike:  return clamp12(eagle_cfg.uses_airstrike,    1);
        case kKind_EagleStrafe:     return clamp12(eagle_cfg.uses_strafing_run, 2);
        case kKind_EagleCluster:    return clamp12(eagle_cfg.uses_cluster_bomb, 2);
        case kKind_Eagle110mmCas:
        case kKind_EagleRocketAlt:
        case kKind_EagleMissileAlt: return clamp12(eagle_cfg.uses_rocket_pods,  1);
        case kKind_EagleNapalm:     return clamp12(eagle_cfg.uses_napalm,       1);
        case kKind_EagleSmoke:      return clamp12(eagle_cfg.uses_smoke,        1);
        case kKind_EagleGas:        return clamp12(eagle_cfg.uses_gas,          1);
        default: break;
    }
    switch (st.stratagem_hash) {
        case 0xF96A659EBFFDFBE4ULL: return clamp12(eagle_cfg.uses_bomb_500kg,   1);
        case 0xAE1FF433380F2B1AULL: return clamp12(eagle_cfg.uses_airstrike,    1);
        case 0x39032A0EE6990E4AULL: return clamp12(eagle_cfg.uses_strafing_run, 2);
        case 0x9665EAA5EBB73B41ULL: return clamp12(eagle_cfg.uses_cluster_bomb, 2);
        case 0x3AEDE94D73A6369BULL: return clamp12(eagle_cfg.uses_rocket_pods,  1);
        case 0x3EC6A98542325181ULL: return clamp12(eagle_cfg.uses_napalm,       1);
        case 0xE768C8E161674303ULL: return clamp12(eagle_cfg.uses_smoke,        1);
        case 0x0D3C8F39571EAEA9ULL: return clamp12(eagle_cfg.uses_gas,          1);
        default: break;
    }
    return 1;
}

// ============================================================================
// 4. WinMM 音频桥与 SendInput 安全扫描码按键桥（音频静音与按键注入完全解耦）
// ============================================================================
std::atomic<bool>& AudioMutedFlag() noexcept {
    static std::atomic<bool> s_muted{false};
    return s_muted;
}

std::atomic<bool>& ForceWaveOutOpenFailFlag() noexcept {
    static std::atomic<bool> s_force_fail{false};
    return s_force_fail;
}

std::atomic<bool>& ForceProxPlayFailFlag() noexcept {
    static std::atomic<bool> s_force_fail{false};
    return s_force_fail;
}

std::atomic<std::uint32_t>& BuiltinBeepCountFlag() noexcept {
    static std::atomic<std::uint32_t> s_count{0u};
    return s_count;
}

std::atomic<std::uint64_t>& GlobalAudioWorkerEpoch() noexcept {
    static std::atomic<std::uint64_t> s_epoch{0u};
    return s_epoch;
}

std::atomic<bool>& InputInjectionMutedFlag() noexcept {
    static std::atomic<bool> s_input_muted{false};
    return s_input_muted;
}

std::atomic<TacticalActionsManager::ScanKeySenderFn>& ScanKeySenderHook() noexcept {
    static std::atomic<TacticalActionsManager::ScanKeySenderFn> s_hook{nullptr};
    return s_hook;
}

std::atomic<int>& ForegroundOverrideFlag() noexcept {
    static std::atomic<int> s_fg_override{-1};
    return s_fg_override;
}

// 前台窗口状态 100ms 无锁打包缓存（bits 0..1: 0=未初始化, 1=非前台, 2=前台; bits 2..63: GetTickCount64() ms）
std::atomic<std::uint64_t>& ForegroundCachePacked() noexcept {
    static std::atomic<std::uint64_t> s_packed{0u};
    return s_packed;
}

struct EagleKeyBindOverrideState {
    std::atomic<bool>          active{false};
    std::atomic<bool>          open_toggle{false};
    std::atomic<std::uint16_t> open_scan{0x001Du};
    std::atomic<std::uint16_t> up_scan{0x0011u};
    std::atomic<std::uint16_t> right_scan{0x0020u};
    std::atomic<std::uint16_t> down_scan{0x001Fu};
    std::atomic<std::uint16_t> left_scan{0x001Eu};
};

EagleKeyBindOverrideState& EagleKeyBindOverride() noexcept {
    static EagleKeyBindOverrideState s_ov{};
    return s_ov;
}

#if defined(_WIN32)
using PlaySoundAFn          = BOOL(WINAPI*)(LPCSTR pszSound, HMODULE hmod, DWORD fdwSound);
using PlaySoundWFn          = BOOL(WINAPI*)(LPCWSTR pszSound, HMODULE hmod, DWORD fdwSound);
using MciSendStringWFn      = DWORD(WINAPI*)(LPCWSTR lpszCommand, LPWSTR lpszReturnString, UINT cchReturn, HWND hwndCallback);
using WaveOutGetVolumeFn    = UINT(WINAPI*)(HWAVEOUT hwo, DWORD* pdwVolume);
using WaveOutSetVolumeFn    = UINT(WINAPI*)(HWAVEOUT hwo, DWORD dwVolume);
using WaveOutOpenFn         = MMRESULT(WINAPI*)(LPHWAVEOUT phwo, UINT uDeviceID, LPCWAVEFORMATEX pwfx, DWORD_PTR dwCallback, DWORD_PTR dwInstance, DWORD fdwOpen);
using WaveOutPrepareHdrFn   = MMRESULT(WINAPI*)(HWAVEOUT hwo, LPWAVEHDR pwh, UINT cbwh);
using WaveOutUnprepareHdrFn = MMRESULT(WINAPI*)(HWAVEOUT hwo, LPWAVEHDR pwh, UINT cbwh);
using WaveOutWriteFn        = MMRESULT(WINAPI*)(HWAVEOUT hwo, LPWAVEHDR pwh, UINT cbwh);
using WaveOutResetFn        = MMRESULT(WINAPI*)(HWAVEOUT hwo);
using WaveOutCloseFn        = MMRESULT(WINAPI*)(HWAVEOUT hwo);

struct WinMmProcs {
    PlaySoundAFn          play_sound_a{nullptr};
    PlaySoundWFn          play_sound_w{nullptr};
    MciSendStringWFn      mci_send_w{nullptr};
    WaveOutGetVolumeFn    wave_get_vol{nullptr};
    WaveOutSetVolumeFn    wave_set_vol{nullptr};
    WaveOutOpenFn         wave_open{nullptr};
    WaveOutPrepareHdrFn   wave_prepare_hdr{nullptr};
    WaveOutUnprepareHdrFn wave_unprepare_hdr{nullptr};
    WaveOutWriteFn        wave_write{nullptr};
    WaveOutResetFn        wave_reset{nullptr};
    WaveOutCloseFn        wave_close{nullptr};
    bool                  resolved{false};
};

BOOL CALLBACK InitWinMmProcsOnce(PINIT_ONCE /*init_once*/, PVOID param, PVOID* /*context*/) noexcept {
    auto* procs = static_cast<WinMmProcs*>(param);
    if (procs == nullptr) {
        return TRUE;
    }
    HMODULE mod = ::GetModuleHandleW(L"winmm.dll");
    if (mod == nullptr) {
        mod = ::LoadLibraryW(L"winmm.dll");
    }
    if (mod != nullptr) {
        procs->play_sound_a = reinterpret_cast<PlaySoundAFn>(
            reinterpret_cast<void*>(::GetProcAddress(mod, "PlaySoundA")));
        procs->play_sound_w = reinterpret_cast<PlaySoundWFn>(
            reinterpret_cast<void*>(::GetProcAddress(mod, "PlaySoundW")));
        procs->mci_send_w = reinterpret_cast<MciSendStringWFn>(
            reinterpret_cast<void*>(::GetProcAddress(mod, "mciSendStringW")));
        procs->wave_get_vol = reinterpret_cast<WaveOutGetVolumeFn>(
            reinterpret_cast<void*>(::GetProcAddress(mod, "waveOutGetVolume")));
        procs->wave_set_vol = reinterpret_cast<WaveOutSetVolumeFn>(
            reinterpret_cast<void*>(::GetProcAddress(mod, "waveOutSetVolume")));
        procs->wave_open = reinterpret_cast<WaveOutOpenFn>(
            reinterpret_cast<void*>(::GetProcAddress(mod, "waveOutOpen")));
        procs->wave_prepare_hdr = reinterpret_cast<WaveOutPrepareHdrFn>(
            reinterpret_cast<void*>(::GetProcAddress(mod, "waveOutPrepareHeader")));
        procs->wave_unprepare_hdr = reinterpret_cast<WaveOutUnprepareHdrFn>(
            reinterpret_cast<void*>(::GetProcAddress(mod, "waveOutUnprepareHeader")));
        procs->wave_write = reinterpret_cast<WaveOutWriteFn>(
            reinterpret_cast<void*>(::GetProcAddress(mod, "waveOutWrite")));
        procs->wave_reset = reinterpret_cast<WaveOutResetFn>(
            reinterpret_cast<void*>(::GetProcAddress(mod, "waveOutReset")));
        procs->wave_close = reinterpret_cast<WaveOutCloseFn>(
            reinterpret_cast<void*>(::GetProcAddress(mod, "waveOutClose")));
    }
    procs->resolved = true;
    return TRUE;
}

const WinMmProcs& GetWinMmProcs() noexcept {
    static INIT_ONCE  s_once  = INIT_ONCE_STATIC_INIT;
    static WinMmProcs s_procs{};
    (void)::InitOnceExecuteOnce(&s_once, &InitWinMmProcsOnce, &s_procs, nullptr);
    return s_procs;
}

bool SafePlayMemoryWavOnWorker(const std::uint8_t* wav_bytes, std::uint32_t flags) noexcept {
    if (wav_bytes == nullptr || AudioMutedFlag().load(std::memory_order_relaxed)) {
        return false;
    }
    const WinMmProcs& mm = GetWinMmProcs();
    if (mm.play_sound_a != nullptr) {
        // 强制非阻塞异步播放（禁止 SND_SYNC）
        const DWORD async_flags = (static_cast<DWORD>(flags) | SND_ASYNC | SND_NODEFAULT | SND_MEMORY);
        return mm.play_sound_a(reinterpret_cast<LPCSTR>(wav_bytes), nullptr, async_flags) != FALSE;
    }
    return false;
}

bool SafePlayLoopingWavOnWorker(
    const wchar_t* file_path,
    const std::uint8_t* mem_wav,
    bool* out_used_mem = nullptr) noexcept {
    if (out_used_mem != nullptr) {
        *out_used_mem = false;
    }
    if (AudioMutedFlag().load(std::memory_order_relaxed)) {
        return false;
    }
    const WinMmProcs& mm = GetWinMmProcs();
    if (mm.play_sound_w == nullptr) {
        return false;
    }
    if (file_path != nullptr && file_path[0] != L'\0') {
        const DWORD f_flags = SND_FILENAME | SND_ASYNC | SND_LOOP | SND_NODEFAULT;
        if (mm.play_sound_w(file_path, nullptr, f_flags) != FALSE) {
            return true;
        }
    }
    if (mem_wav != nullptr) {
        const DWORD m_flags = SND_MEMORY | SND_ASYNC | SND_LOOP | SND_NODEFAULT;
        if (mm.play_sound_w(reinterpret_cast<LPCWSTR>(mem_wav), nullptr, m_flags) != FALSE) {
            if (out_used_mem != nullptr) {
                *out_used_mem = true;
            }
            return true;
        }
    }
    return false;
}

DWORD SafeMciCommandOnWorker(const wchar_t* cmd, wchar_t* ret_buf = nullptr, UINT ret_cap = 0u) noexcept {
    if (cmd == nullptr || AudioMutedFlag().load(std::memory_order_relaxed)) {
        return 1u;
    }
    const WinMmProcs& mm = GetWinMmProcs();
    if (mm.mci_send_w == nullptr) {
        return 1u;
    }
    return mm.mci_send_w(cmd, ret_buf, ret_cap, nullptr);
}

[[nodiscard]] bool IsCurrentProcessForegroundSafe() noexcept {
    const int ov = ForegroundOverrideFlag().load(std::memory_order_acquire);
    if (ov >= 0) {
        return ov > 0;
    }
    const std::uint64_t now_ms = ::GetTickCount64();
    const std::uint64_t packed = ForegroundCachePacked().load(std::memory_order_acquire);
    const std::uint64_t state  = packed & 0x3ULL;
    const std::uint64_t ts_ms  = packed >> 2u;
    if (state != 0ULL && now_ms >= ts_ms && (now_ms - ts_ms) < 100ULL) {
        return state == 2ULL;
    }

    bool is_fg = false;
#if IF_TACTICAL_HAS_EQUIP_AND_SQUAD
    is_fg = SquadReader::IsGameWindowForeground();
#else
    const HWND fg = ::GetForegroundWindow();
    if (fg != nullptr) {
        DWORD pid = 0u;
        (void)::GetWindowThreadProcessId(fg, &pid);
        is_fg = (pid != 0u && pid == ::GetCurrentProcessId());
    }
#endif
    const std::uint64_t next_packed = (now_ms << 2u) | (is_fg ? 2ULL : 1ULL);
    ForegroundCachePacked().store(next_packed, std::memory_order_release);
    return is_fg;
}

// 发送硬件扫描码按键事件（对齐原版 src_06_supply.lua send_five: KEYEVENTF_SCANCODE = 0x0008, UP = 0x000A）
// 铁律:
//   - 与 AudioMutedFlag 完全解耦（测试可通过 SetScanKeySenderForTesting / SetInputInjectionMutedForTesting 独立控制）；
//   - KeyDown 仅允许在前台发送；KeyUp 释放事件即使窗口已失焦也必须无条件尝试发出，失败时返回 false 由台账持续重试！
bool SendHardwareScanKey(std::uint16_t scan_code, bool key_up) noexcept {
    if (scan_code == 0u) {
        return false;
    }
    if (const auto hook = ScanKeySenderHook().load(std::memory_order_acquire); hook != nullptr) {
        return hook(scan_code, key_up);
    }
    if (InputInjectionMutedFlag().load(std::memory_order_relaxed)) {
        return false;
    }
    if (!key_up && !IsCurrentProcessForegroundSafe()) {
        return false;
    }
    const bool is_ext = ((scan_code & 0xFF00u) == 0xE000u);
    INPUT inp{};
    inp.type       = INPUT_KEYBOARD;
    inp.ki.wVk     = 0u;
    inp.ki.wScan   = static_cast<WORD>(scan_code & 0x00FFu);
    inp.ki.dwFlags = KEYEVENTF_SCANCODE |
        (is_ext ? KEYEVENTF_EXTENDEDKEY : 0u) |
        (key_up ? KEYEVENTF_KEYUP : 0u);
    return ::SendInput(1u, &inp, static_cast<int>(sizeof(INPUT))) == 1u;
}

[[nodiscard]] bool AsciiEqualInsensitive(const char* a, const char* b) noexcept {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        char ca = *a++;
        char cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
        if (ca != cb) {
            return false;
        }
    }
    return *a == '\0' && *b == '\0';
}

[[nodiscard]] std::uint16_t MapInputConfigKeyToScanCode(const char* key_name, std::uint32_t fixed_layout_id) noexcept {
    if (key_name != nullptr && key_name[0] != '\0') {
        struct KeyNameScanPair {
            const char*   name;
            std::uint16_t scan;
        };
        static constexpr KeyNameScanPair kTable[] = {
            {"up", 0xE048u}, {"up arrow", 0xE048u}, {"uparrow", 0xE048u},
            {"right", 0xE04Du}, {"right arrow", 0xE04Du}, {"rightarrow", 0xE04Du},
            {"down", 0xE050u}, {"down arrow", 0xE050u}, {"downarrow", 0xE050u},
            {"left", 0xE04Bu}, {"left arrow", 0xE04Bu}, {"leftarrow", 0xE04Bu},
            {"left ctrl", 0x001Du}, {"lctrl", 0x001Du}, {"left control", 0x001Du}, {"lcontrol", 0x001Du},
            {"right ctrl", 0xE01Du}, {"rctrl", 0xE01Du}, {"right control", 0xE01Du}, {"rcontrol", 0xE01Du},
            {"left shift", 0x002Au}, {"lshift", 0x002Au},
            {"right shift", 0x0036u}, {"rshift", 0x0036u},
            {"left alt", 0x0038u}, {"lalt", 0x0038u},
            {"right alt", 0xE038u}, {"ralt", 0xE038u},
            {"space", 0x0039u}, {"tab", 0x000Fu}, {"caps lock", 0x003Au}, {"capslock", 0x003Au},
            {"enter", 0x001Cu}, {"return", 0x001Cu}, {"backspace", 0x000Eu}, {"backtick", 0x0029u},
            {"grave", 0x0029u}, {"esc", 0x0001u}, {"escape", 0x0001u},
            {"insert", 0xE052u}, {"delete", 0xE053u}, {"home", 0xE047u}, {"end", 0xE04Fu},
            {"page up", 0xE049u}, {"pageup", 0xE049u}, {"page down", 0xE051u}, {"pagedown", 0xE051u},
            {"numpad 0", 0x0052u}, {"numpad 1", 0x004Fu}, {"numpad 2", 0x0050u}, {"numpad 3", 0x0051u},
            {"numpad 4", 0x004Bu}, {"numpad 5", 0x004Cu}, {"numpad 6", 0x004Du}, {"numpad 7", 0x0047u},
            {"numpad 8", 0x0048u}, {"numpad 9", 0x0049u},
            {"num 0", 0x0052u}, {"num 1", 0x004Fu}, {"num 2", 0x0050u}, {"num 3", 0x0051u},
            {"num 4", 0x004Bu}, {"num 5", 0x004Cu}, {"num 6", 0x004Du}, {"num 7", 0x0047u},
            {"num 8", 0x0048u}, {"num 9", 0x0049u},
            {"f1", 0x003Bu}, {"f2", 0x003Cu}, {"f3", 0x003Du}, {"f4", 0x003Eu},
            {"f5", 0x003Fu}, {"f6", 0x0040u}, {"f7", 0x0041u}, {"f8", 0x0042u},
            {"f9", 0x0043u}, {"f10", 0x0044u}, {"f11", 0x0057u}, {"f12", 0x0058u},
            {"a", 0x001Eu}, {"b", 0x0030u}, {"c", 0x002Eu}, {"d", 0x0020u}, {"e", 0x0012u},
            {"f", 0x0021u}, {"g", 0x0022u}, {"h", 0x0023u}, {"i", 0x0017u}, {"j", 0x0024u},
            {"k", 0x0025u}, {"l", 0x0026u}, {"m", 0x0032u}, {"n", 0x0031u}, {"o", 0x0018u},
            {"p", 0x0019u}, {"q", 0x0010u}, {"r", 0x0013u}, {"s", 0x001Fu}, {"t", 0x0014u},
            {"u", 0x0016u}, {"v", 0x002Fu}, {"w", 0x0011u}, {"x", 0x002Du}, {"y", 0x0015u},
            {"z", 0x002Cu},
            {"1", 0x0002u}, {"2", 0x0003u}, {"3", 0x0004u}, {"4", 0x0005u}, {"5", 0x0006u},
            {"6", 0x0007u}, {"7", 0x0008u}, {"8", 0x0009u}, {"9", 0x000Au}, {"0", 0x000Bu},
            {",", 0x0033u}, {".", 0x0034u}, {"/", 0x0035u}, {";", 0x0027u}, {"'", 0x0028u},
            {"[", 0x001Au}, {"]", 0x001Bu}, {"\\", 0x002Bu}, {"-", 0x000Cu}, {"=", 0x000Du},
        };
        for (const auto& kv : kTable) {
            if (AsciiEqualInsensitive(key_name, kv.name)) {
                return kv.scan;
            }
        }
    }
    if (fixed_layout_id > 0u && fixed_layout_id <= 0xFFFFu) {
        return static_cast<std::uint16_t>(fixed_layout_id);
    }
    return 0u;
}

void ParseStratagemBindingsFromConfigText(
    const char* text,
    std::size_t len,
    std::uint16_t& io_open_scan,
    bool& io_open_toggle,
    std::uint16_t (&io_dir_scans)[4]) noexcept {
    if (text == nullptr || len == 0u) {
        return;
    }
    auto skip_ws_and_comments = [&](std::size_t& p) noexcept {
        while (p < len) {
            const char c = text[p];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++p;
                continue;
            }
            if (c == '/' && (p + 1u) < len && text[p + 1u] == '/') {
                p += 2u;
                while (p < len && text[p] != '\n') {
                    ++p;
                }
                continue;
            }
            break;
        }
    };
    auto read_ident = [&](std::size_t& p, char* out, std::size_t cap) noexcept -> bool {
        skip_ws_and_comments(p);
        std::size_t n = 0u;
        while (p < len) {
            const char c = text[p];
            const bool ok_ch = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                               (c >= '0' && c <= '9') || c == '_';
            if (!ok_ch) {
                break;
            }
            if (n + 1u < cap) {
                out[n++] = c;
            }
            ++p;
        }
        out[n] = '\0';
        return n > 0u;
    };
    auto read_quoted = [&](std::size_t& p, char* out, std::size_t cap) noexcept -> bool {
        skip_ws_and_comments(p);
        if (p >= len || text[p] != '"') {
            return false;
        }
        ++p;
        std::size_t n = 0u;
        while (p < len && text[p] != '"') {
            if (text[p] == '\\' && (p + 1u) < len) {
                ++p;
            }
            if (n + 1u < cap) {
                out[n++] = text[p];
            }
            ++p;
        }
        if (p < len && text[p] == '"') {
            ++p;
        }
        out[n] = '\0';
        return true;
    };

    // 搜索顶层 `Stratagem = { ... }` 块
    std::size_t p = 0u;
    int brace_depth = 0;
    bool in_stratagem_block = false;
    int strat_depth = 0;

    char cur_action[32]{};
    bool in_action_arr = false;
    int  action_bracket_depth = 0;
    bool in_entry_obj = false;
    int  entry_obj_depth = 0;

    char entry_device[32]{};
    char entry_input[48]{};
    char entry_trigger[32]{};
    std::uint32_t entry_layout_id = 0u;

    auto commit_entry = [&]() noexcept {
        if (!AsciiEqualInsensitive(entry_device, "Keyboard")) {
            return;
        }
        const std::uint16_t sc = MapInputConfigKeyToScanCode(entry_input, entry_layout_id);
        if (sc == 0u) {
            return;
        }
        if (AsciiEqualInsensitive(cur_action, "Open")) {
            io_open_scan = sc;
            io_open_toggle =
                AsciiEqualInsensitive(entry_trigger, "Press") ||
                AsciiEqualInsensitive(entry_trigger, "Tap") ||
                AsciiEqualInsensitive(entry_trigger, "Toggle");
        } else if (AsciiEqualInsensitive(cur_action, "Up")) {
            io_dir_scans[0] = sc;
        } else if (AsciiEqualInsensitive(cur_action, "Right")) {
            io_dir_scans[1] = sc;
        } else if (AsciiEqualInsensitive(cur_action, "Down")) {
            io_dir_scans[2] = sc;
        } else if (AsciiEqualInsensitive(cur_action, "Left")) {
            io_dir_scans[3] = sc;
        }
    };

    while (p < len) {
        skip_ws_and_comments(p);
        if (p >= len) {
            break;
        }
        const char ch = text[p];
        if (ch == '"') {
            char dummy[64]{};
            (void)read_quoted(p, dummy, sizeof(dummy));
            continue;
        }
        if (ch == '{') {
            ++brace_depth;
            if (in_stratagem_block && in_action_arr && !in_entry_obj) {
                in_entry_obj    = true;
                entry_obj_depth = brace_depth;
                entry_device[0] = '\0';
                entry_input[0]  = '\0';
                entry_trigger[0]= '\0';
                entry_layout_id = 0u;
            }
            ++p;
            continue;
        }
        if (ch == '}') {
            if (in_entry_obj && brace_depth == entry_obj_depth) {
                commit_entry();
                in_entry_obj = false;
            }
            if (in_stratagem_block && brace_depth == strat_depth) {
                in_stratagem_block = false;
                break;
            }
            if (brace_depth > 0) {
                --brace_depth;
            }
            ++p;
            continue;
        }
        if (ch == '[') {
            if (in_stratagem_block && cur_action[0] != '\0') {
                if (!in_action_arr) {
                    in_action_arr        = true;
                    action_bracket_depth = 1;
                } else {
                    ++action_bracket_depth;
                }
            }
            ++p;
            continue;
        }
        if (ch == ']') {
            if (in_action_arr) {
                --action_bracket_depth;
                if (action_bracket_depth <= 0) {
                    in_action_arr = false;
                    cur_action[0] = '\0';
                }
            }
            ++p;
            continue;
        }

        char ident[48]{};
        if (!read_ident(p, ident, sizeof(ident))) {
            ++p;
            continue;
        }
        skip_ws_and_comments(p);
        if (p >= len || text[p] != '=') {
            continue;
        }
        ++p; // skip '='
        skip_ws_and_comments(p);

        if (!in_stratagem_block && brace_depth == 0 && AsciiEqualInsensitive(ident, "Stratagem")) {
            if (p < len && text[p] == '{') {
                ++brace_depth;
                strat_depth        = brace_depth;
                in_stratagem_block = true;
                ++p;
            }
            continue;
        }
        if (in_stratagem_block && !in_action_arr && brace_depth == strat_depth) {
            if (AsciiEqualInsensitive(ident, "Open") ||
                AsciiEqualInsensitive(ident, "Up") ||
                AsciiEqualInsensitive(ident, "Right") ||
                AsciiEqualInsensitive(ident, "Down") ||
                AsciiEqualInsensitive(ident, "Left")) {
                std::size_t k = 0u;
                while (k + 1u < sizeof(cur_action) && ident[k] != '\0') {
                    cur_action[k] = ident[k];
                    ++k;
                }
                cur_action[k] = '\0';
            }
            continue;
        }
        if (in_entry_obj) {
            if (AsciiEqualInsensitive(ident, "device_type")) {
                (void)read_quoted(p, entry_device, sizeof(entry_device));
            } else if (AsciiEqualInsensitive(ident, "input")) {
                (void)read_quoted(p, entry_input, sizeof(entry_input));
            } else if (AsciiEqualInsensitive(ident, "trigger")) {
                (void)read_quoted(p, entry_trigger, sizeof(entry_trigger));
            } else if (AsciiEqualInsensitive(ident, "fixed_layout_id")) {
                std::uint32_t val = 0u;
                while (p < len && text[p] >= '0' && text[p] <= '9') {
                    val = val * 10u + static_cast<std::uint32_t>(text[p] - '0');
                    ++p;
                }
                entry_layout_id = val;
            }
        }
    }
}

[[nodiscard]] bool EndsWithInsensitiveW(const wchar_t* s, const wchar_t* suffix) noexcept {
    if (s == nullptr || suffix == nullptr) {
        return false;
    }
    const std::size_t sl = std::wcslen(s);
    const std::size_t su = std::wcslen(suffix);
    if (sl < su) {
        return false;
    }
    const wchar_t* a = s + (sl - su);
    for (std::size_t i = 0u; i < su; ++i) {
        wchar_t ca = a[i];
        wchar_t cb = suffix[i];
        if (ca >= L'A' && ca <= L'Z') ca = static_cast<wchar_t>(ca - L'A' + L'a');
        if (cb >= L'A' && cb <= L'Z') cb = static_cast<wchar_t>(cb - L'A' + L'a');
        if (ca != cb) {
            return false;
        }
    }
    return true;
}

void LoadRealGameEagleKeyBindings(
    std::uint16_t& out_open_scan,
    bool& out_open_toggle,
    std::uint16_t (&out_dir_scans)[4]) noexcept {
    out_open_scan   = kScanCode_LeftCtrl;
    out_open_toggle = false;
    out_dir_scans[0] = kScanCode_KeyW;
    out_dir_scans[1] = kScanCode_KeyD;
    out_dir_scans[2] = kScanCode_KeyS;
    out_dir_scans[3] = kScanCode_KeyA;

    const auto& ov = EagleKeyBindOverride();
    if (ov.active.load(std::memory_order_acquire)) {
        out_open_scan    = ov.open_scan.load(std::memory_order_relaxed);
        out_open_toggle  = ov.open_toggle.load(std::memory_order_relaxed);
        out_dir_scans[0] = ov.up_scan.load(std::memory_order_relaxed);
        out_dir_scans[1] = ov.right_scan.load(std::memory_order_relaxed);
        out_dir_scans[2] = ov.down_scan.load(std::memory_order_relaxed);
        out_dir_scans[3] = ov.left_scan.load(std::memory_order_relaxed);
        return;
    }

    // 仅在真实 helldivers2.exe 游戏进程中读取 Steam/AppData input_settings.config，避免污染离线单测
    wchar_t exe_path[520]{};
    const DWORD exe_len = ::GetModuleFileNameW(nullptr, exe_path, 519u);
    if (exe_len == 0u || exe_len >= 519u || !EndsWithInsensitiveW(exe_path, L"\\helldivers2.exe")) {
        return;
    }

    wchar_t best_path[520]{};
    ULONGLONG best_mtime = 0ULL;
    auto consider_file = [&](const wchar_t* path) noexcept {
        if (path == nullptr || path[0] == L'\0') {
            return;
        }
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!::GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) {
            return;
        }
        if ((fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
            return;
        }
        const ULONGLONG ft =
            (static_cast<ULONGLONG>(fad.ftLastWriteTime.dwHighDateTime) << 32u) |
            static_cast<ULONGLONG>(fad.ftLastWriteTime.dwLowDateTime);
        if (best_path[0] == L'\0' || ft >= best_mtime) {
            best_mtime = ft;
            std::wcsncpy(best_path, path, 519u);
            best_path[519] = L'\0';
        }
    };
    auto scan_steam_userdata = [&](const wchar_t* steam_root) noexcept {
        if (steam_root == nullptr || steam_root[0] == L'\0') {
            return;
        }
        wchar_t pattern[520]{};
        const int pn = std::swprintf(pattern, 520u, L"%ls\\userdata\\*", steam_root);
        if (pn <= 0 || pn >= 520) {
            return;
        }
        pattern[519] = L'\0';
        WIN32_FIND_DATAW fd{};
        HANDLE hFind = ::FindFirstFileW(pattern, &fd);
        if (hFind == INVALID_HANDLE_VALUE) {
            return;
        }
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0u ||
                fd.cFileName[0] == L'.') {
                continue;
            }
            wchar_t cand[520]{};
            const int cn = std::swprintf(
                cand,
                520u,
                L"%ls\\userdata\\%ls\\553850\\remote\\input_settings.config",
                steam_root,
                fd.cFileName);
            if (cn > 0 && cn < 520) {
                cand[519] = L'\0';
                consider_file(cand);
            }
        } while (::FindNextFileW(hFind, &fd));
        (void)::FindClose(hFind);
    };

    // 1) %APPDATA%\Arrowhead\Helldivers2\saves\input_settings.config
    wchar_t appdata[400]{};
    const DWORD ad_len = ::GetEnvironmentVariableW(L"APPDATA", appdata, 399u);
    if (ad_len > 0u && ad_len < 399u) {
        wchar_t cand[520]{};
        const int cn = std::swprintf(cand, 520u, L"%ls\\Arrowhead\\Helldivers2\\saves\\input_settings.config", appdata);
        if (cn > 0 && cn < 520) {
            cand[519] = L'\0';
            consider_file(cand);
        }
    }

    // 2) 从 helldivers2.exe 目录向上回溯 Steam 根目录 (<SteamRoot>\steamapps\common\Helldivers 2\bin\helldivers2.exe)
    {
        wchar_t root[520]{};
        std::wcsncpy(root, exe_path, 519u);
        root[519] = L'\0';
        for (int up = 0; up < 5; ++up) {
            wchar_t* sep = nullptr;
            for (wchar_t* q = root; *q != L'\0'; ++q) {
                if (*q == L'\\' || *q == L'/') {
                    sep = q;
                }
            }
            if (sep == nullptr) {
                break;
            }
            *sep = L'\0';
            scan_steam_userdata(root);
        }
    }

    // 3) 动态查询注册表 HKCU\Software\Valve\Steam\SteamPath（零静态 advapi32 依赖）
    using RegOpenKeyExWFn = LONG(WINAPI*)(HKEY, LPCWSTR, DWORD, REGSAM, PHKEY);
    using RegQueryValueExWFn = LONG(WINAPI*)(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
    using RegCloseKeyFn = LONG(WINAPI*)(HKEY);
    HMODULE adv = ::GetModuleHandleW(L"advapi32.dll");
    bool loaded_adv = false;
    if (adv == nullptr) {
        adv        = ::LoadLibraryW(L"advapi32.dll");
        loaded_adv = (adv != nullptr);
    }
    if (adv != nullptr) {
        const auto pOpen  = reinterpret_cast<RegOpenKeyExWFn>(reinterpret_cast<void*>(::GetProcAddress(adv, "RegOpenKeyExW")));
        const auto pQuery = reinterpret_cast<RegQueryValueExWFn>(reinterpret_cast<void*>(::GetProcAddress(adv, "RegQueryValueExW")));
        const auto pClose = reinterpret_cast<RegCloseKeyFn>(reinterpret_cast<void*>(::GetProcAddress(adv, "RegCloseKey")));
        HKEY hKey = nullptr;
        if (pOpen != nullptr && pQuery != nullptr && pClose != nullptr &&
            pOpen(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", 0u, KEY_READ, &hKey) == 0 &&
            hKey != nullptr) {
            wchar_t steam_path[400]{};
            DWORD cb = sizeof(steam_path) - sizeof(wchar_t);
            DWORD type = 0u;
            if (pQuery(hKey, L"SteamPath", nullptr, &type, reinterpret_cast<LPBYTE>(steam_path), &cb) == 0 &&
                (type == REG_SZ || type == REG_EXPAND_SZ)) {
                steam_path[399] = L'\0';
                for (wchar_t* q = steam_path; *q != L'\0'; ++q) {
                    if (*q == L'/') *q = L'\\';
                }
                scan_steam_userdata(steam_path);
            }
            (void)pClose(hKey);
        }
        if (loaded_adv) {
            (void)::FreeLibrary(adv);
        }
    }

    if (best_path[0] == L'\0') {
        return;
    }

    HANDLE hFile = ::CreateFileW(best_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return;
    }
    LARGE_INTEGER fsz{};
    if (::GetFileSizeEx(hFile, &fsz) && fsz.QuadPart > 0 && fsz.QuadPart <= 512 * 1024) {
        const std::size_t buf_sz = static_cast<std::size_t>(fsz.QuadPart);
        char* buf = new (std::nothrow) char[buf_sz + 1u];
        if (buf != nullptr) {
            DWORD bytes_read = 0u;
            if (::ReadFile(hFile, buf, static_cast<DWORD>(buf_sz), &bytes_read, nullptr) && bytes_read > 0u) {
                buf[bytes_read] = '\0';
                ParseStratagemBindingsFromConfigText(
                    buf,
                    static_cast<std::size_t>(bytes_read),
                    out_open_scan,
                    out_open_toggle,
                    out_dir_scans);
            }
            delete[] buf;
        }
    }
    (void)::CloseHandle(hFile);
}

[[nodiscard]] bool IsScanKeyPhysicallyUpWin32(std::uint16_t scan_code) noexcept {
    if (scan_code == 0u) {
        return true;
    }
    const UINT vk = ::MapVirtualKeyW(static_cast<UINT>(scan_code), MAPVK_VSC_TO_VK_EX);
    if (vk == 0u) {
        return false;
    }
    return (::GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) == 0;
}

[[nodiscard]] bool IsChatBoxActiveSafe() noexcept {
#if IF_TACTICAL_HAS_EQUIP_AND_SQUAD
    return SquadReader::IsChatInputActive();
#else
    return false;
#endif
}

void QueryForegroundClientViewport(float& out_w, float& out_h) noexcept {
    out_w = 1920.0f;
    out_h = 1080.0f;
    const HWND fg = ::GetForegroundWindow();
    if (fg == nullptr) {
        return;
    }
    DWORD pid = 0u;
    (void)::GetWindowThreadProcessId(fg, &pid);
    if (pid == ::GetCurrentProcessId()) {
        RECT rc{};
        if (::GetClientRect(fg, &rc) && (rc.right - rc.left) >= 320 && (rc.bottom - rc.top) >= 200) {
            out_w = static_cast<float>(rc.right - rc.left);
            out_h = static_cast<float>(rc.bottom - rc.top);
        }
    }
}

[[nodiscard]] bool IsValidDiskRiffWavW(const wchar_t* path) noexcept {
    if (path == nullptr || path[0] == L'\0') {
        return false;
    }
    const HANDLE hFile = ::CreateFileW(
        path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER fsz{};
    bool ok = false;
    if (::GetFileSizeEx(hFile, &fsz) && fsz.QuadPart > 44 && fsz.QuadPart <= 64LL * 1024LL * 1024LL) {
        std::uint8_t hdr[12]{};
        DWORD got = 0u;
        if (::ReadFile(hFile, hdr, 12u, &got, nullptr) != FALSE && got == 12u) {
            ok = (std::memcmp(hdr, "RIFF", 4u) == 0) && (std::memcmp(hdr + 8u, "WAVE", 4u) == 0);
        }
    }
    (void)::CloseHandle(hFile);
    return ok;
}

[[nodiscard]] bool LoadDiskWavToHeap(
    const wchar_t* path,
    std::uint8_t*& out_heap,
    sfx::Pcm16TrackView& out_pcm) noexcept {
    out_pcm = sfx::Pcm16TrackView{};
    if (out_heap != nullptr) {
        if (const HANDLE heap = ::GetProcessHeap()) {
            (void)::HeapFree(heap, 0, out_heap);
        }
        out_heap = nullptr;
    }
    if (path == nullptr || path[0] == L'\0') {
        return false;
    }
    const HANDLE hFile = ::CreateFileW(
        path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER fsz{};
    if (!::GetFileSizeEx(hFile, &fsz) || fsz.QuadPart <= 44 || fsz.QuadPart > 64LL * 1024LL * 1024LL) {
        (void)::CloseHandle(hFile);
        return false;
    }
    const auto byte_sz = static_cast<std::size_t>(fsz.QuadPart);
    const HANDLE heap = ::GetProcessHeap();
    auto* buf = heap ? static_cast<std::uint8_t*>(::HeapAlloc(heap, 0, byte_sz)) : nullptr;
    if (buf == nullptr) {
        (void)::CloseHandle(hFile);
        return false;
    }
    DWORD got = 0u;
    const BOOL r_ok = ::ReadFile(hFile, buf, static_cast<DWORD>(byte_sz), &got, nullptr);
    (void)::CloseHandle(hFile);
    if (r_ok == FALSE || static_cast<std::size_t>(got) != byte_sz ||
        !sfx::ParseRiffPcmWav(sfx::WavView{buf, byte_sz}, out_pcm)) {
        (void)::HeapFree(heap, 0, buf);
        out_pcm = sfx::Pcm16TrackView{};
        return false;
    }
    out_heap = buf;
    return true;
}

[[nodiscard]] const wchar_t* FindSubstrInsensitiveW(const wchar_t* hay, const wchar_t* needle) noexcept {
    if (hay == nullptr || needle == nullptr || needle[0] == L'\0') {
        return nullptr;
    }
    for (const wchar_t* p = hay; *p != L'\0'; ++p) {
        const wchar_t* h = p;
        const wchar_t* n = needle;
        while (*h != L'\0' && *n != L'\0') {
            wchar_t ch = *h;
            wchar_t cn = *n;
            if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
            if (cn >= L'A' && cn <= L'Z') cn = static_cast<wchar_t>(cn - L'A' + L'a');
            if (ch == L'/') ch = L'\\';
            if (cn == L'/') cn = L'\\';
            if (ch != cn) break;
            ++h;
            ++n;
        }
        if (*n == L'\0') {
            return p;
        }
    }
    return nullptr;
}

[[nodiscard]] HMODULE ResolveSelfModuleHandle(void* self_module) noexcept {
    HMODULE self_mod = static_cast<HMODULE>(self_module);
    if (self_mod == nullptr) {
        (void)::GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&ResolveSelfModuleHandle),
            &self_mod);
    }
    return self_mod;
}

// 零触页探测 .rsrc RT_RCDATA 资源是否存在：仅调用 FindResourceW + SizeofResource，
// 严禁调用 LoadResource / LockResource 触页或提前解压 5.6MB+7.5MB WAV！
[[nodiscard]] bool HasRcDataResourceNoPageTouch(HMODULE hMod, int rc_id) noexcept {
    if (hMod == nullptr) {
        return false;
    }
    HRSRC hRes = ::FindResourceW(hMod, MAKEINTRESOURCEW(rc_id), MAKEINTRESOURCEW(10)); // RT_RCDATA = 10
    if (hRes == nullptr) {
        return false;
    }
    return ::SizeofResource(hMod, hRes) > 0u;
}

[[nodiscard]] bool IsRegularFileFastW(const wchar_t* path) noexcept {
    if (path == nullptr || path[0] == L'\0') {
        return false;
    }
    const DWORD attrs = ::GetFileAttributesW(path);
    return (attrs != INVALID_FILE_ATTRIBUTES) && ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0u);
}

// 零堆占用校验磁盘上已存在的纯 ASCII 缓存 WAV 大小与 12B RIFF/WAVE 头（用于无 .rsrc 的独立测试 EXE 元数据探测）
[[nodiscard]] bool IsExistingDiskCacheWavCandidateW(
    const wchar_t* path,
    std::size_t expected_raw_bytes) noexcept {
    if (path == nullptr || path[0] == L'\0' || expected_raw_bytes <= 44u) {
        return false;
    }
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!::GetFileAttributesExW(path, GetFileExInfoStandard, &fad) ||
        (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
        return false;
    }
    const std::uint64_t fsize =
        (static_cast<std::uint64_t>(fad.nFileSizeHigh) << 32u) |
        static_cast<std::uint64_t>(fad.nFileSizeLow);
    if (fsize != static_cast<std::uint64_t>(expected_raw_bytes)) {
        return false;
    }
    return IsValidDiskRiffWavW(path);
}

template <typename Fn>
void ForEachExternalAudioDir(HMODULE self_mod, Fn&& fn) noexcept {
    if (self_mod != nullptr) {
        wchar_t mod_path[520]{};
        const DWORD len = ::GetModuleFileNameW(self_mod, mod_path, 519u);
        if (len > 0u && len < 519u) {
            // 1) <dll_parent_of_mods>/mods/plugins/icefeather_hud_suite/audio/
            const wchar_t* mods_seg = FindSubstrInsensitiveW(mod_path, L"\\mods\\");
            if (mods_seg != nullptr) {
                const auto root_len = static_cast<std::size_t>(mods_seg - mod_path);
                if (root_len > 0u && root_len < 420u) {
                    wchar_t audio_dir[520]{};
                    const int an = std::swprintf(
                        audio_dir,
                        520u,
                        L"%.*ls\\%ls",
                        static_cast<int>(root_len),
                        mod_path,
                        sfx::kProxReleaseSubDir);
                    if (an > 0 && an < 520) {
                        audio_dir[519] = L'\0';
                        fn(audio_dir);
                    }
                }
            }
        }
    }

    // 2) <exe_dir>/mods/plugins/icefeather_hud_suite/audio/ & 3) <exe_parent_if_bin>/mods/plugins/icefeather_hud_suite/audio/
    {
        wchar_t exe_path[520]{};
        const DWORD elen = ::GetModuleFileNameW(nullptr, exe_path, 519u);
        if (elen > 0u && elen < 519u) {
            wchar_t* last_sep = nullptr;
            for (wchar_t* p = exe_path; *p != L'\0'; ++p) {
                if (*p == L'\\' || *p == L'/') {
                    last_sep = p;
                }
            }
            if (last_sep != nullptr) {
                *last_sep = L'\0';
                wchar_t exe_audio[520]{};
                const int en = std::swprintf(exe_audio, 520u, L"%ls\\%ls", exe_path, sfx::kProxReleaseSubDir);
                if (en > 0 && en < 520) {
                    exe_audio[519] = L'\0';
                    fn(exe_audio);
                }

                // 检查 exe_dir 是否以 /bin 结尾
                wchar_t* bin_sep = nullptr;
                for (wchar_t* p = exe_path; *p != L'\0'; ++p) {
                    if (*p == L'\\' || *p == L'/') {
                        bin_sep = p;
                    }
                }
                if (bin_sep != nullptr &&
                    ((bin_sep[1] == L'b' || bin_sep[1] == L'B') &&
                     (bin_sep[2] == L'i' || bin_sep[2] == L'I') &&
                     (bin_sep[3] == L'n' || bin_sep[3] == L'N') &&
                     bin_sep[4] == L'\0')) {
                    *bin_sep = L'\0';
                    wchar_t parent_audio[520]{};
                    const int pn = std::swprintf(parent_audio, 520u, L"%ls\\%ls", exe_path, sfx::kProxReleaseSubDir);
                    if (pn > 0 && pn < 520) {
                        parent_audio[519] = L'\0';
                        fn(parent_audio);
                    }
                }
            }
        }
    }

    // 4) <dll_dir>/icefeather_hud_suite/audio/ & 5) <dll_dir>/audio/
    if (self_mod != nullptr) {
        wchar_t mod_path[520]{};
        const DWORD len = ::GetModuleFileNameW(self_mod, mod_path, 519u);
        if (len > 0u && len < 519u) {
            wchar_t* last_sep = nullptr;
            for (wchar_t* p = mod_path; *p != L'\0'; ++p) {
                if (*p == L'\\' || *p == L'/') {
                    last_sep = p;
                }
            }
            if (last_sep != nullptr) {
                *last_sep = L'\0';
                wchar_t sub_a[520]{};
                const int sa = std::swprintf(sub_a, 520u, L"%ls\\icefeather_hud_suite\\audio", mod_path);
                if (sa > 0 && sa < 520) {
                    sub_a[519] = L'\0';
                    fn(sub_a);
                }
                wchar_t sub_b[520]{};
                const int sb = std::swprintf(sub_b, 520u, L"%ls\\audio", mod_path);
                if (sb > 0 && sb < 520) {
                    sub_b[519] = L'\0';
                    fn(sub_b);
                }
            }
        }
    }

    // 6) 工作目录相对路径兜底
    fn(sfx::kProxReleaseSubDir);
}

// 零成本启动/舰桥音频元数据探测：0 B RCDATA 触页、0 B PCM 堆分配、0 inflate！
void ProbeProximityMetadataOnly(
    void* self_module,
    std::uint8_t& out_normal_src,
    std::uint8_t& out_boss_src,
    bool& out_has_ext_normal,
    bool& out_has_ext_boss,
    bool& out_has_ext_tail,
    bool& out_has_rcdata_normal,
    bool& out_has_rcdata_boss,
    bool& out_has_disk_cache_normal,
    bool& out_has_disk_cache_boss,
    wchar_t (*opt_tail_path)[520] = nullptr) noexcept {
    out_normal_src            = ProxAudioSrc_None;
    out_boss_src              = ProxAudioSrc_None;
    out_has_ext_normal        = false;
    out_has_ext_boss          = false;
    out_has_ext_tail          = false;
    out_has_rcdata_normal     = false;
    out_has_rcdata_boss       = false;
    out_has_disk_cache_normal = false;
    out_has_disk_cache_boss   = false;
    if (opt_tail_path != nullptr) {
        (*opt_tail_path)[0] = L'\0';
    }

    HMODULE self_mod = ResolveSelfModuleHandle(self_module);

    ForEachExternalAudioDir(self_mod, [&](const wchar_t* dir_prefix) noexcept {
        if (dir_prefix == nullptr || dir_prefix[0] == L'\0') {
            return;
        }
        if (!out_has_ext_normal) {
            wchar_t cand_n[520]{};
            const int n = std::swprintf(cand_n, 520u, L"%ls\\%ls", dir_prefix, sfx::kProxNormalFileName);
            if (n > 0 && n < 520) {
                cand_n[519] = L'\0';
                if (IsRegularFileFastW(cand_n) && IsValidDiskRiffWavW(cand_n)) {
                    out_has_ext_normal = true;
                    out_normal_src     = ProxAudioSrc_External;
                }
            }
        }
        if (!out_has_ext_boss) {
            wchar_t cand_b[520]{};
            const int n = std::swprintf(cand_b, 520u, L"%ls\\%ls", dir_prefix, sfx::kProxBossFileName);
            if (n > 0 && n < 520) {
                cand_b[519] = L'\0';
                if (IsRegularFileFastW(cand_b) && IsValidDiskRiffWavW(cand_b)) {
                    out_has_ext_boss = true;
                    out_boss_src     = ProxAudioSrc_External;
                }
            }
        }
        if (!out_has_ext_tail) {
            wchar_t cand_t[520]{};
            const int n = std::swprintf(cand_t, 520u, L"%ls\\%ls", dir_prefix, sfx::kProxTailFileName);
            if (n > 0 && n < 520) {
                cand_t[519] = L'\0';
                if (IsRegularFileFastW(cand_t) && IsValidDiskRiffWavW(cand_t)) {
                    out_has_ext_tail = true;
                    if (opt_tail_path != nullptr) {
                        std::wcsncpy(*opt_tail_path, cand_t, 519u);
                        (*opt_tail_path)[519] = L'\0';
                    }
                }
            }
        }
    });

    out_has_rcdata_normal = HasRcDataResourceNoPageTouch(self_mod, sfx::kRcIdProxNormalWav);
    out_has_rcdata_boss   = HasRcDataResourceNoPageTouch(self_mod, sfx::kRcIdProxBossWav);

    if (out_normal_src == ProxAudioSrc_None && out_has_rcdata_normal) {
        out_normal_src = ProxAudioSrc_RcdataCache;
    }
    if (out_boss_src == ProxAudioSrc_None && out_has_rcdata_boss) {
        out_boss_src = ProxAudioSrc_RcdataCache;
    }

    // 仅当既无外置文件又无内嵌 RCDATA（例如无 .rsrc 的独立测试 EXE）时，轻量检查纯 ASCII 磁盘缓存是否存在
    if (out_normal_src == ProxAudioSrc_None || out_boss_src == ProxAudioSrc_None) {
        wchar_t cache_dir[520]{};
        if (sfx::ResolveAsciiSafeSfxCacheDir(cache_dir)) {
            if (out_normal_src == ProxAudioSrc_None) {
                wchar_t cand_n[520]{};
                const int cn = std::swprintf(cand_n, 520u, L"%ls\\%ls", cache_dir, sfx::kProxNormalFileName);
                if (cn > 0 && cn < 520) {
                    cand_n[519] = L'\0';
                    if (IsExistingDiskCacheWavCandidateW(cand_n, sfx::kProxNormalRawBytes)) {
                        out_has_disk_cache_normal = true;
                        out_normal_src            = ProxAudioSrc_RcdataCache;
                    }
                }
            }
            if (out_boss_src == ProxAudioSrc_None) {
                wchar_t cand_b[520]{};
                const int cb = std::swprintf(cand_b, 520u, L"%ls\\%ls", cache_dir, sfx::kProxBossFileName);
                if (cb > 0 && cb < 520) {
                    cand_b[519] = L'\0';
                    if (IsExistingDiskCacheWavCandidateW(cand_b, sfx::kProxBossRawBytes)) {
                        out_has_disk_cache_boss = true;
                        out_boss_src            = ProxAudioSrc_RcdataCache;
                    }
                }
            }
        }
    }
}

// 仅在 HWAVEOUT 失败、需落盘供 MCI / PlaySoundW(SND_FILENAME) 播放时，使用已解压的 worker 内存缓冲原子落盘，
// 绝不调用 sfx::GetProx*WavMemory() 造成进程级 13MB 永久驻留！
[[nodiscard]] bool WriteWavBufferToAsciiCacheOnDisk(
    const std::uint8_t* wav_bytes,
    std::size_t wav_len,
    std::uint32_t expected_crc32,
    const wchar_t* file_name,
    wchar_t (&out_path)[520]) noexcept {
    if (wav_bytes == nullptr || wav_len <= 44u || file_name == nullptr || file_name[0] == L'\0') {
        return false;
    }
    wchar_t cache_dir[520]{};
    if (!sfx::ResolveAsciiSafeSfxCacheDir(cache_dir)) {
        return false;
    }
    wchar_t target[520]{};
    const int n = std::swprintf(target, 520u, L"%ls\\%ls", cache_dir, file_name);
    if (n <= 0 || n >= 519) {
        return false;
    }
    target[519] = L'\0';
    if (sfx::VerifyDiskWavFileCrc32(target, wav_len, expected_crc32)) {
        std::wcsncpy(out_path, target, 519u);
        out_path[519] = L'\0';
        return true;
    }

    wchar_t tmp_path[520]{};
    const int tn = std::swprintf(tmp_path, 520u, L"%ls.tmp.%lu", target, ::GetCurrentProcessId());
    if (tn <= 0 || tn >= 519) {
        return false;
    }
    const HANDLE hOut = ::CreateFileW(
        tmp_path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hOut == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0u;
    const BOOL w_ok = ::WriteFile(hOut, wav_bytes, static_cast<DWORD>(wav_len), &written, nullptr);
    (void)::CloseHandle(hOut);
    if (!w_ok || static_cast<std::size_t>(written) != wav_len) {
        (void)::DeleteFileW(tmp_path);
        return false;
    }
    if (!::MoveFileExW(tmp_path, target, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        (void)::DeleteFileW(tmp_path);
        if (!sfx::VerifyDiskWavFileCrc32(target, wav_len, expected_crc32)) {
            return false;
        }
    }
    std::wcsncpy(out_path, target, 519u);
    out_path[519] = L'\0';
    return true;
}

// 按需单轨解码到 AsyncAudioWorker 自有可释放堆缓冲（绝不污染 embedded_sfx 永久静态缓存）：
//   - 优先外置目录 WAV -> 其次 DLL .rsrc RCDATA 204/205 -> 其次已有纯 ASCII 磁盘缓存 -> 最终非 PCM 外置 MCI 降级路径
void DecodeSingleProximityTrackToHeap(
    void* self_module,
    bool is_boss,
    wchar_t (&out_wav_path)[520],
    bool& out_has_wav,
    std::uint8_t& out_src,
    std::uint8_t*& out_heap,
    std::size_t& out_heap_bytes,
    sfx::Pcm16TrackView& out_pcm) noexcept {
    if (const HANDLE heap = ::GetProcessHeap(); heap != nullptr && out_heap != nullptr) {
        (void)::HeapFree(heap, 0, out_heap);
        out_heap = nullptr;
    }
    out_wav_path[0] = L'\0';
    out_has_wav     = false;
    out_src         = ProxAudioSrc_None;
    out_heap_bytes  = 0u;
    out_pcm         = sfx::Pcm16TrackView{};

    const wchar_t*      file_name          = is_boss ? sfx::kProxBossFileName  : sfx::kProxNormalFileName;
    const int           rc_id              = is_boss ? sfx::kRcIdProxBossWav   : sfx::kRcIdProxNormalWav;
    const std::size_t   expected_raw_bytes = is_boss ? sfx::kProxBossRawBytes  : sfx::kProxNormalRawBytes;
    const std::uint32_t expected_crc32     = is_boss ? sfx::kProxBossCrc32     : sfx::kProxNormalCrc32;

    wchar_t mci_only_path[520]{};
    HMODULE self_mod = ResolveSelfModuleHandle(self_module);

    // 1) 外置目录优先（仅在命中常规文件时才读盘解析）
    ForEachExternalAudioDir(self_mod, [&](const wchar_t* dir_prefix) noexcept {
        if (out_pcm.pcm_data != nullptr || dir_prefix == nullptr || dir_prefix[0] == L'\0') {
            return;
        }
        wchar_t cand[520]{};
        const int n = std::swprintf(cand, 520u, L"%ls\\%ls", dir_prefix, file_name);
        if (n <= 0 || n >= 520) {
            return;
        }
        cand[519] = L'\0';
        if (!IsRegularFileFastW(cand)) {
            return;
        }
        if (LoadDiskWavToHeap(cand, out_heap, out_pcm)) {
            std::wcsncpy(out_wav_path, cand, 519u);
            out_wav_path[519] = L'\0';
            out_has_wav       = true;
            out_src           = ProxAudioSrc_External;
            out_heap_bytes    = out_pcm.wav_bytes;
        } else if (mci_only_path[0] == L'\0' && IsValidDiskRiffWavW(cand)) {
            std::wcsncpy(mci_only_path, cand, 519u);
            mci_only_path[519] = L'\0';
        }
    });

    if (out_pcm.pcm_data != nullptr) {
        return;
    }

    // 2) 从自身 DLL .rsrc RCDATA 204/205 解压至 worker 独占堆缓冲（退出战斗可 100% 释放，0 磁盘冗余写）
    if (HasRcDataResourceNoPageTouch(self_mod, rc_id)) {
        if (const HANDLE heap = ::GetProcessHeap(); heap != nullptr) {
            auto* buf = static_cast<std::uint8_t*>(::HeapAlloc(heap, 0, expected_raw_bytes));
            if (buf != nullptr) {
                if (sfx::InflateRcDataWavToBuffer(self_mod, rc_id, buf, expected_raw_bytes, expected_crc32) &&
                    sfx::ParseRiffPcmWav(sfx::WavView{buf, expected_raw_bytes}, out_pcm)) {
                    out_heap       = buf;
                    out_heap_bytes = expected_raw_bytes;
                    out_has_wav    = true;
                    out_src        = ProxAudioSrc_RcdataCache;
                    return;
                }
                (void)::HeapFree(heap, 0, buf);
                out_pcm = sfx::Pcm16TrackView{};
            }
        }
    }

    // 3) 若自身二进制未嵌入 .rsrc（如独立测试 EXE），尝试读取已落盘的纯 ASCII 缓存文件并校验 CRC32
    {
        wchar_t cache_dir[520]{};
        if (sfx::ResolveAsciiSafeSfxCacheDir(cache_dir)) {
            wchar_t cand[520]{};
            const int cn = std::swprintf(cand, 520u, L"%ls\\%ls", cache_dir, file_name);
            if (cn > 0 && cn < 520) {
                cand[519] = L'\0';
                if (IsExistingDiskCacheWavCandidateW(cand, expected_raw_bytes)) {
                    if (LoadDiskWavToHeap(cand, out_heap, out_pcm)) {
                        if (out_pcm.wav_bytes == expected_raw_bytes &&
                            sfx::ComputeCrc32(out_heap, expected_raw_bytes) == expected_crc32) {
                            std::wcsncpy(out_wav_path, cand, 519u);
                            out_wav_path[519] = L'\0';
                            out_has_wav       = true;
                            out_src           = ProxAudioSrc_RcdataCache;
                            out_heap_bytes    = expected_raw_bytes;
                            return;
                        }
                        if (const HANDLE heap = ::GetProcessHeap(); heap != nullptr && out_heap != nullptr) {
                            (void)::HeapFree(heap, 0, out_heap);
                            out_heap = nullptr;
                        }
                        out_pcm = sfx::Pcm16TrackView{};
                    }
                }
            }
        }
    }

    // 4) 若上述均未拿到 PCM16 但外置存在非 PCM RIFF WAV，保留供 MCI / PlaySoundW 降级尝试
    if (mci_only_path[0] != L'\0') {
        std::wcsncpy(out_wav_path, mci_only_path, 519u);
        out_wav_path[519] = L'\0';
        out_has_wav       = true;
        out_src           = ProxAudioSrc_External;
    }
}
#endif // defined(_WIN32)

#if IF_TACTICAL_HAS_EQUIP_AND_SQUAD
struct FactionComponentView {
    std::uintptr_t mgr{0u};
    std::uintptr_t rows{0u};
    bool           valid{false};
};

[[nodiscard]] bool ResolveFactionComponentView(FactionComponentView& out) noexcept {
    out = FactionComponentView{};
    std::uintptr_t mgr = 0u;
    if (!SafeReadGameGlobalPtr(tactical_rva::kFactionComponentPtr, mgr)) {
        return false;
    }
    std::uintptr_t rows_ptr = 0u;
    if (!SafeReadPtr(mgr + kFaction_RowsArrayOffset, rows_ptr)) {
        return false;
    }
    out.mgr   = mgr;
    out.rows  = rows_ptr;
    out.valid = true;
    return true;
}

[[nodiscard]] bool QueryEntityFaction4B(
    const FactionComponentView& fv,
    std::uint32_t entity_id,
    std::uint32_t inv_sentinel,
    std::uint32_t& out_faction,
    bool* out_read_error = nullptr) noexcept {
    out_faction = 0u;
    if (out_read_error != nullptr) {
        *out_read_error = false;
    }
    if (!fv.valid || entity_id == 0u || entity_id == inv_sentinel || entity_id == 0xFFFFFFFFu) {
        return false;
    }
    std::uint32_t dense = 0u;
    if (!SquadReader::LookupEcsDenseIndex(fv.mgr + kFaction_EntityMapOffset, entity_id, inv_sentinel, dense)) {
        return false;
    }
    if (dense >= kFaction_MaxDenseIdx) {
        if (out_read_error != nullptr) {
            *out_read_error = true;
        }
        return false;
    }
    std::uint32_t faction = 0u;
    if (!SafeRead(fv.rows + static_cast<std::uintptr_t>(dense) * kFaction_RowStride, faction)) {
        if (out_read_error != nullptr) {
            *out_read_error = true;
        }
        return false;
    }
    out_faction = faction;
    return true;
}
#endif

// ============================================================================
// 5. 战备时钟与小队战备槽提取辅助函数
// ============================================================================
[[nodiscard]] bool ReadGameClockMicros(std::uint64_t& out_now_us) noexcept {
    out_now_us = 0ULL;
    std::uintptr_t clock_ptr = 0;
    if (!SafeReadGameGlobalPtr(tactical_rva::kGameClockSingletonPtr, clock_ptr)) {
        return false;
    }
    std::uint64_t val = 0ULL;
    if (!SafeRead(clock_ptr + kClock_NowMicrosOffset, val)) {
        return false;
    }
    if (val > kMaxExactDoubleTimestampUs) {
        return false;
    }
    out_now_us = val;
    return true;
}

void ResolveSquadSlotPeerIds(
    std::uint64_t (&out_slot_peers)[kMaxSquadMembers],
    std::uint64_t* opt_local_peer = nullptr) noexcept {
    for (std::size_t s = 0u; s < kMaxSquadMembers; ++s) {
        out_slot_peers[s] = 0ULL;
    }
    if (opt_local_peer != nullptr) {
        *opt_local_peer = 0ULL;
    }

    std::uintptr_t player_mgr = 0;
    if (!SafeReadGameGlobalPtr(tactical_rva::kPlayerManagerPtr, player_mgr)) {
        if (opt_local_peer != nullptr) {
            std::uintptr_t local_user = 0;
            if (SafeReadGameGlobalPtr(tactical_rva::kLocalUserSingletonPtr, local_user)) {
                *opt_local_peer = SafeReadValue<std::uint64_t>(local_user + kLocalUser_LocalPeerOffset, 0ULL);
            }
        }
        return;
    }

    const std::uint32_t player_count =
        SafeReadValue<std::uint32_t>(player_mgr + kPlayerMgr_CountOffset, 0u);

    std::uintptr_t local_user   = 0;
    std::uint64_t  local_peer   = 0ULL;
    std::uint32_t  slot_row_cnt = 0u;
    if (SafeReadGameGlobalPtr(tactical_rva::kLocalUserSingletonPtr, local_user)) {
        local_peer   = SafeReadValue<std::uint64_t>(local_user + kLocalUser_LocalPeerOffset, 0ULL);
        slot_row_cnt = std::min(
            SafeReadValue<std::uint32_t>(local_user + kLocalUser_SlotCountOffset, 0u),
            kMaxLocalUserSlotRows);
    }
    if (opt_local_peer != nullptr) {
        *opt_local_peer = local_peer;
    }
    if (player_count == 0u || player_count > static_cast<std::uint32_t>(kMaxSquadMembers)) {
        return;
    }

    std::uint64_t raw_peers[kMaxSquadMembers]{};
    std::int32_t  assigned[kMaxSquadMembers]{-1, -1, -1, -1};
    bool          slot_taken[kMaxSquadMembers]{};

    for (std::uint32_t i = 0u; i < player_count; ++i) {
        std::uint64_t peer = SafeReadValue<std::uint64_t>(
            player_mgr + kPlayerMgr_PeerRowOffset +
                static_cast<std::uintptr_t>(i) * kPlayerMgr_PeerRowStride,
            0ULL);
        if (peer == 0ULL && player_count == 1u && local_peer != 0ULL) {
            peer = local_peer;
        }
        raw_peers[i] = peer;

        if (peer != 0ULL && slot_row_cnt > 0u) {
            for (std::uint32_t s = 0u; s < slot_row_cnt; ++s) {
                const std::uintptr_t row_addr =
                    local_user + kLocalUser_SlotRowsOffset +
                    static_cast<std::uintptr_t>(s) * kLocalUser_SlotRowStride;
                if (SafeReadValue<std::uint64_t>(row_addr, 0ULL) == peer) {
                    const std::uint32_t cand =
                        SafeReadValue<std::uint32_t>(row_addr + kLocalUser_RowSlotIdxOffset, 0xFFu);
                    if (cand < kMaxSquadMembers && !slot_taken[cand]) {
                        assigned[i]      = static_cast<std::int32_t>(cand);
                        slot_taken[cand] = true;
                    }
                    break;
                }
            }
        }
    }

    for (std::uint32_t i = 0u; i < player_count; ++i) {
        if (assigned[i] < 0) {
            for (std::size_t s = 0u; s < kMaxSquadMembers; ++s) {
                if (!slot_taken[s]) {
                    assigned[i]   = static_cast<std::int32_t>(s);
                    slot_taken[s] = true;
                    break;
                }
            }
        }
        if (assigned[i] >= 0 && static_cast<std::size_t>(assigned[i]) < kMaxSquadMembers) {
            out_slot_peers[assigned[i]] = raw_peers[i];
        }
    }
}

[[nodiscard]] bool QueryAvatarStratagemMenuActive(
    std::uint32_t avatar_entity_id,
    bool& out_menu_active) noexcept {
    out_menu_active = false;
#if IF_TACTICAL_HAS_EQUIP_AND_SQUAD
    if (avatar_entity_id == 0u || avatar_entity_id == 0xFFFFFFFFu || GetGameDllBase() == 0u) {
        return false;
    }
    std::uintptr_t avatar_mgr = 0u;
    if (!SafeReadGameGlobalPtr(squad_rva::kAvatarManagerPtr, avatar_mgr)) {
        return false;
    }
    const std::uintptr_t inv_sent_addr = ResolveGameRva(squad_rva::kInvalidEntitySentinel0);
    const std::uint32_t inv_sentinel = (inv_sent_addr != 0u)
        ? SafeReadValue<std::uint32_t>(inv_sent_addr, 0xFFFFFFFFu)
        : 0xFFFFFFFFu;
    if (avatar_entity_id == inv_sentinel) {
        return false;
    }
    std::uint32_t dense = 0u;
    if (!SquadReader::LookupEcsDenseIndex(
            avatar_mgr + kAvatarMgr_MapOffset,
            avatar_entity_id,
            inv_sentinel,
            dense) ||
        dense >= 4096u) {
        return false;
    }
    std::uint32_t flags = 0u;
    if (!SafeRead(
            avatar_mgr + kAvatarMgr_MenuFlagsOffset +
                static_cast<std::uintptr_t>(dense) * kAvatarMgr_Stride,
            flags)) {
        return false;
    }
    out_menu_active = ((flags >> 9u) & 1u) != 0u;
    return true;
#else
    (void)avatar_entity_id;
    return false;
#endif
}

[[nodiscard]] std::uint64_t ReadLocalUserPeerIdSafe() noexcept {
    std::uintptr_t local_user = 0u;
    if (!SafeReadGameGlobalPtr(tactical_rva::kLocalUserSingletonPtr, local_user)) {
        return 0ULL;
    }
    return SafeReadValue<std::uint64_t>(local_user + kLocalUser_LocalPeerOffset, 0ULL);
}

// 只读计算带舰桥升级词条 (0x5001F746) 的真实最大携带次数
[[nodiscard]] std::int32_t ReadGameUpgradedStratagemMaxUses(
    std::uint64_t peer_id,
    std::uint32_t kind,
    std::uintptr_t info_table_base,
    std::uintptr_t strat_root,
    int depth = 0) noexcept {
    if (depth > 2 || kind == 0u || kind >= kStratType_Count || !IsCanonicalUserAddress(info_table_base)) {
        return -1;
    }
    std::uintptr_t info_ptr = 0u;
    if (!SafeReadPtr(info_table_base + static_cast<std::uintptr_t>(kind) * sizeof(std::uintptr_t), info_ptr)) {
        return -1;
    }
    const std::uint32_t info_kind = SafeReadValue<std::uint32_t>(info_ptr + kStratInfo_KindOffset, 0u);
    if (info_kind != kind) {
        return -1;
    }

    const std::int32_t raw_base_max =
        SafeReadValue<std::int32_t>(info_ptr + kStratInfo_MaxUsesOffset, -1);
    if (raw_base_max <= 0 || raw_base_max > 1000) {
        return -1;
    }

    std::int32_t parent_bonus = 0;
    if (depth == 0) {
        const std::uint32_t parent_kind =
            SafeReadValue<std::uint32_t>(info_ptr + kStratInfo_ParentKindOff, 0u);
        const std::uint8_t parent_flag =
            SafeReadValue<std::uint8_t>(info_ptr + kStratInfo_ParentFlagOff, 0u);
        if (parent_kind != 0u && parent_kind != kind && (parent_flag & 1u) != 0u) {
            std::uintptr_t p_info = 0u;
            if (SafeReadPtr(info_table_base + static_cast<std::uintptr_t>(parent_kind) * sizeof(std::uintptr_t), p_info)) {
                const std::int32_t p_base =
                    SafeReadValue<std::int32_t>(p_info + kStratInfo_MaxUsesOffset, -1);
                const std::int32_t p_upg =
                    ReadGameUpgradedStratagemMaxUses(peer_id, parent_kind, info_table_base, strat_root, depth + 1);
                if (p_base > 0 && p_upg > p_base) {
                    parent_bonus = p_upg - p_base;
                }
            }
        }
    }

    float eff_uses = static_cast<float>(raw_base_max + parent_bonus);

    // 优先核对 SharedResourceManager + 0x47710 全局/任务覆盖表 (0x00676F23)
    const std::uint32_t cd_type = SafeReadValue<std::uint32_t>(info_ptr + kStratInfo_CooldownTypeOff, 0u);
    if (cd_type != 0u && IsCanonicalUserAddress(strat_root)) {
        for (std::uint32_t i = 0u; i < kStratRoot_MaxUsesTblCap; ++i) {
            const std::uintptr_t entry = strat_root + kStratRoot_MaxUsesTblOffset +
                static_cast<std::uintptr_t>(i) * 8u;
            const std::uint32_t tbl_kind = SafeReadValue<std::uint32_t>(entry, 0u);
            if (tbl_kind == kind) {
                const std::int32_t tbl_max = SafeReadValue<std::int32_t>(entry + 4u, 0);
                if (tbl_max > 0 && tbl_max <= 1000) {
                    return tbl_max;
                }
                break;
            }
        }
    }

    std::uintptr_t stat_mgr = 0u;
    std::uintptr_t prog_mgr = 0u;
    if (!SafeReadGameGlobalPtr(tactical_rva::kStatModManagerPtr, stat_mgr) ||
        !SafeReadGameGlobalPtr(tactical_rva::kPlayerProgressionPtr, prog_mgr)) {
        return -1;
    }

    const std::uint32_t loc_id = SafeReadValue<std::uint32_t>(info_ptr + kStratInfo_StableIdOffset, 0u);
    if (loc_id == 0u) {
        return static_cast<std::int32_t>(eff_uses);
    }

    // 1. 在 PlayerProgression (+0xD1D0C..+0xD1D48 -> +0xB9CE4) 查找该战备是否注册了 0x5001F746 词条
    const std::uint32_t map_start = SafeReadValue<std::uint32_t>(prog_mgr + kProg_LocMapStartOffset, 0u);
    const std::uint32_t map_end   = SafeReadValue<std::uint32_t>(prog_mgr + kProg_LocMapEndOffset, 0u);
    if (map_end <= map_start || (map_end - map_start) > 1024u) {
        return static_cast<std::int32_t>(eff_uses);
    }
    std::uint32_t prog_slot = 0xFFFFFFFFu;
    for (std::uint32_t d = map_start; d < map_end; ++d) {
        const std::uint32_t cand_slot =
            SafeReadValue<std::uint32_t>(prog_mgr + kProg_LocMapSlotsOffset + static_cast<std::uintptr_t>(d) * 4u, 0xFFFFFFFFu);
        if (cand_slot >= 2048u) {
            continue;
        }
        const std::uint32_t cand_loc = SafeReadValue<std::uint32_t>(
            prog_mgr + kProg_SlotMetaBaseOffset + static_cast<std::uintptr_t>(cand_slot) * kProg_SlotMetaStride + 8u,
            0u);
        if (cand_loc == loc_id) {
            prog_slot = cand_slot;
            break;
        }
    }
    if (prog_slot == 0xFFFFFFFFu) {
        return static_cast<std::int32_t>(eff_uses);
    }

    const std::uintptr_t stats_base =
        prog_mgr + kProg_SlotStatsBaseOffset + static_cast<std::uintptr_t>(prog_slot) * kProg_SlotStatsStride;
    const std::uint32_t stat_cnt = std::min(SafeReadValue<std::uint32_t>(stats_base, 0u), 45u);
    bool has_max_uses_stat = false;
    for (std::uint32_t k = 0u; k < stat_cnt; ++k) {
        if (SafeReadValue<std::uint32_t>(stats_base + 4u + static_cast<std::uintptr_t>(k) * 4u, 0u) ==
            kStatHash_StratagemMaxUses) {
            has_max_uses_stat = true;
            break;
        }
    }
    if (!has_max_uses_stat) {
        return static_cast<std::int32_t>(eff_uses);
    }

    // 2. 在静态表 StatModHashTable (0x02CA2DB0) 定位 0x5001F746 的位索引及数值算子
    const std::uintptr_t hash_tbl = ResolveGameRva(tactical_rva::kStatModHashTable);
    const std::uintptr_t op_tbl   = ResolveGameRva(tactical_rva::kStatModOpTable);
    if (!IsCanonicalUserAddress(hash_tbl) || !IsCanonicalUserAddress(op_tbl)) {
        return static_cast<std::int32_t>(eff_uses);
    }
    std::uint32_t bit_idx = kStatModTable_Count;
    for (std::uint32_t i = 0u; i < kStatModTable_Count; ++i) {
        if (SafeReadValue<std::uint32_t>(hash_tbl + static_cast<std::uintptr_t>(i) * kStatModTable_Stride, 0u) ==
            kStatHash_StratagemMaxUses) {
            bit_idx = i;
            break;
        }
    }
    if (bit_idx >= kStatModTable_Count) {
        return static_cast<std::int32_t>(eff_uses);
    }
    const float mod_fval = SafeReadValue<float>(
        op_tbl + static_cast<std::uintptr_t>(bit_idx) * kStatModTable_Stride + 0x28u,
        0.0f);
    const std::uint32_t mod_op = SafeReadValue<std::uint32_t>(
        op_tbl + static_cast<std::uintptr_t>(bit_idx) * kStatModTable_Stride + 0x2Cu,
        1u);
    if (!std::isfinite(mod_fval)) {
        return static_cast<std::int32_t>(eff_uses);
    }

    // 3. 在 StatModManager (+0x3930 / +0x3938) 遍历 0x11B 修改器并核对玩家 peer_id 位集
    const std::uint64_t target_peer = (peer_id != 0ULL) ? peer_id : ReadLocalUserPeerIdSafe();
    if (target_peer == 0ULL) {
        return static_cast<std::int32_t>(eff_uses);
    }
    const std::uint32_t mod_cnt = std::min(SafeReadValue<std::uint32_t>(stat_mgr + kStatModMgr_CountOffset, 0u), 128u);
    for (std::uint32_t i = 0u; i < mod_cnt; ++i) {
        const std::uintptr_t row = stat_mgr + kStatModMgr_EntriesOffset +
            static_cast<std::uintptr_t>(i) * kStatModEntry_Stride;
        if (SafeReadValue<std::uint32_t>(row + 8u, 0u) != kStatModType_StratagemUses) {
            continue;
        }
        std::uintptr_t mod_obj = 0u;
        if (!SafeReadPtr(row, mod_obj)) {
            continue;
        }
        for (std::uint32_t s = 0u; s < 8u; ++s) {
            const std::uintptr_t p_slot = mod_obj + static_cast<std::uintptr_t>(s) * 0x20u;
            if (SafeReadValue<std::uint64_t>(p_slot, 0ULL) == target_peer) {
                const std::uintptr_t word_addr = p_slot + 0x10u + static_cast<std::uintptr_t>(bit_idx >> 6u) * 8u;
                const std::uint64_t bits = SafeReadValue<std::uint64_t>(word_addr, 0ULL);
                if (((bits >> (bit_idx & 63u)) & 1ULL) != 0ULL) {
                    eff_uses = (mod_op == 0u) ? (eff_uses * mod_fval) : (eff_uses + mod_fval);
                }
                break;
            }
        }
    }

    const std::int32_t final_max = static_cast<std::int32_t>(eff_uses);
    return (final_max > 0 && final_max <= 1000) ? final_max : -1;
}

bool ParseHolderStratagemState(
    std::uintptr_t state_addr,
    std::uint64_t now_us,
    std::uintptr_t info_table_base,
    std::uintptr_t strat_root,
    std::uint64_t owner_peer_id,
    StratagemSlotSnapshot (&out_slots)[kMaxStratagemSlots],
    bool* out_eagle_rearming,
    float* out_eagle_rearm_rem_sec,
    bool* out_has_rearm_row,
    StratagemSlotSnapshot* opt_all_slots = nullptr,
    std::size_t opt_all_cap = 0u,
    std::size_t* opt_all_count = nullptr) noexcept {
    for (std::size_t i = 0u; i < kMaxStratagemSlots; ++i) {
        out_slots[i] = StratagemSlotSnapshot{};
    }
    if (out_eagle_rearming != nullptr) {
        *out_eagle_rearming = false;
    }
    if (out_eagle_rearm_rem_sec != nullptr) {
        *out_eagle_rearm_rem_sec = 0.0f;
    }
    if (out_has_rearm_row != nullptr) {
        *out_has_rearm_row = false;
    }
    if (opt_all_count != nullptr) {
        *opt_all_count = 0u;
    }

    const std::uint32_t entry_count =
        SafeReadValue<std::uint32_t>(state_addr + kStratState_EntryCountOffset, 0u);
    if (entry_count > kStratState_MaxEntries) {
        return false;
    }
    if (entry_count == 0u) {
        return true;
    }

    std::size_t selected_count    = 0u;
    bool        has_resupply_slot = false;
    StratagemSlotSnapshot resupply_slot{};
    StratagemSlotSnapshot mission_slots[kMaxStratagemSlots]{};
    std::size_t mission_count     = 0u;
    std::size_t all_count         = 0u;
    bool        has_rearm_row     = false;
    bool        eagle_rearming    = false;
    float       eagle_rearm_rem   = 0.0f;
    float       eagle_rearm_tot   = 120.0f;

    for (std::uint32_t idx = 0u; idx < entry_count; ++idx) {
        RawStratagemEntry48 raw{};
        const std::uintptr_t entry_addr =
            state_addr + kStratState_EntriesOffset +
            static_cast<std::uintptr_t>(idx) * kStratEntry_Stride;
        if (!SafeRead(entry_addr, raw)) {
            return false;
        }

        if (raw.granted_09 > 1u) {
            return false;
        }
        const bool is_granted = (raw.granted_09 == 1u) || (raw.granted_0a == 1u);
        if (raw.kind == 0u || raw.kind >= kStratType_Count) {
            continue;
        }
        if (raw.activation_us > kMaxExactDoubleTimestampUs ||
            raw.finish_us > kMaxExactDoubleTimestampUs ||
            raw.arrival_us > kMaxExactDoubleTimestampUs) {
            return false;
        }

        if (raw.kind == kKind_EagleRearm) {
            has_rearm_row = true;
            if (raw.finish_us > now_us) {
                eagle_rearming  = true;
                eagle_rearm_rem = std::clamp(
                    static_cast<float>(static_cast<double>(raw.finish_us - now_us) * kMicrosToSeconds),
                    0.0f,
                    3600.0f);
                if (raw.activation_us > 0ULL && raw.finish_us > raw.activation_us) {
                    eagle_rearm_tot = std::clamp(
                        static_cast<float>(static_cast<double>(raw.finish_us - raw.activation_us) * kMicrosToSeconds),
                        1.0f,
                        3600.0f);
                }
            }
            continue;
        }

        float runtime_base_cd = 0.0f;
        std::uint32_t stable_id = raw.kind;
        bool info_verified = false;
        if (IsCanonicalUserAddress(info_table_base)) {
            std::uintptr_t info_ptr = 0;
            if (SafeReadPtr(
                    info_table_base + static_cast<std::uintptr_t>(raw.kind) * sizeof(std::uintptr_t),
                    info_ptr)) {
                const std::uint32_t info_kind =
                    SafeReadValue<std::uint32_t>(info_ptr + kStratInfo_KindOffset, 0u);
                const std::uint32_t info_id =
                    SafeReadValue<std::uint32_t>(info_ptr + kStratInfo_StableIdOffset, 0u);
                if (info_kind == raw.kind && info_id != 0u) {
                    stable_id     = info_id;
                    info_verified = true;
                    const float cand_cd =
                        SafeReadValue<float>(info_ptr + kStratInfo_BaseCooldownOff, 0.0f);
                    if (std::isfinite(cand_cd) && cand_cd > 0.0f && cand_cd <= 3600.0f) {
                        runtime_base_cd = cand_cd;
                    }
                }
            }
        }

        const StaticStratagemMeta* meta = FindStaticStratagemMeta(raw.kind);

        const bool is_shared_resupply =
            is_granted &&
            (raw.kind == kKind_AmmoRackResupply || raw.kind == kKind_AmmoRackReward);
        const bool is_reinforce =
            is_granted && (raw.kind == kKind_Reinforce);
        const bool is_verified_mission =
            is_granted && (is_reinforce || meta != nullptr || info_verified);

        if (is_granted && !is_shared_resupply && !is_verified_mission) {
            continue;
        }

        std::int32_t uses_left = -1;
        if (raw.raw_uses == 0xFFFFFFFFu) {
            uses_left = -1;
        } else if (raw.raw_uses <= 10000u) {
            uses_left = static_cast<std::int32_t>(raw.raw_uses);
        } else {
            return false;
        }

        const std::uint64_t state_peer = (owner_peer_id != 0ULL)
            ? owner_peer_id
            : SafeReadValue<std::uint64_t>(state_addr + kStratState_PeerIdOffset, 0ULL);
        const std::int32_t runtime_max_uses =
            ReadGameUpgradedStratagemMaxUses(state_peer, raw.kind, info_table_base, strat_root, 0);

        StratagemSlotSnapshot slot{};
        slot.valid          = true;
        slot.is_eagle       = (meta != nullptr) ? meta->is_eagle : false;
        slot.is_resupply    = is_shared_resupply || ((meta != nullptr) ? meta->is_resupply : false);
        slot.stratagem_kind = raw.kind;
        slot.charges_left   = uses_left;
        slot.charges_max    = (meta != nullptr) ? meta->base_min_max_uses : uses_left;
        if (runtime_max_uses > 0 && runtime_max_uses > slot.charges_max) {
            slot.charges_max = runtime_max_uses;
        }
        if (uses_left > 0 && uses_left > slot.charges_max) {
            slot.charges_max = uses_left;
        }

        float arrival_sec = 0.0f;
        if (raw.arrival_us > now_us) {
            arrival_sec = std::clamp(
                static_cast<float>(static_cast<double>(raw.arrival_us - now_us) * kMicrosToSeconds),
                0.0f,
                3600.0f);
        }

        float cd_rem = 0.0f;
        if (raw.finish_us > now_us) {
            cd_rem = std::clamp(
                static_cast<float>(static_cast<double>(raw.finish_us - now_us) * kMicrosToSeconds),
                0.0f,
                3600.0f);
        }

        float cd_tot = runtime_base_cd;
        if (raw.activation_us > 0ULL && raw.finish_us > raw.activation_us) {
            cd_tot = std::clamp(
                static_cast<float>(static_cast<double>(raw.finish_us - raw.activation_us) * kMicrosToSeconds),
                0.1f,
                3600.0f);
        } else if (cd_tot <= 0.0f && meta != nullptr) {
            cd_tot = meta->default_cd_sec;
        }
        if (cd_rem > cd_tot) {
            cd_tot = cd_rem;
        }

        slot.cooldown_remaining = cd_rem;
        slot.cooldown_total     = cd_tot;
        slot.arrival_sec        = arrival_sec;
        slot.is_ready           = (cd_rem <= 0.05f) && (arrival_sec <= 0.05f) && (uses_left != 0);
        slot.stratagem_hash     = (meta != nullptr && meta->icon_hash != 0ULL)
            ? meta->icon_hash
            : (0x5354524100000000ULL | static_cast<std::uint64_t>(stable_id));

        if (meta != nullptr && meta->name_zh != nullptr) {
            CopySafeUtf8(slot.name_zh, sizeof(slot.name_zh), meta->name_zh);
        } else {
            std::snprintf(slot.name_zh, sizeof(slot.name_zh), "战备#%u", raw.kind);
        }

        if (opt_all_slots != nullptr && all_count < opt_all_cap) {
            opt_all_slots[all_count++] = slot;
        }

        if (!is_granted) {
            if (selected_count < 4u) {
                out_slots[selected_count++] = slot;
            }
        } else if (is_shared_resupply && !has_resupply_slot) {
            resupply_slot     = slot;
            has_resupply_slot = true;
        } else if (is_verified_mission && mission_count < kMaxStratagemSlots) {
            mission_slots[mission_count++] = slot;
        }
    }

    if (eagle_rearming) {
        for (std::size_t i = 0u; i < selected_count; ++i) {
            if (out_slots[i].valid && out_slots[i].is_eagle) {
                out_slots[i].is_ready           = false;
                out_slots[i].cooldown_remaining = std::max(out_slots[i].cooldown_remaining, eagle_rearm_rem);
                out_slots[i].cooldown_total     = std::max(out_slots[i].cooldown_total, eagle_rearm_tot);
            }
        }
        if (opt_all_slots != nullptr) {
            for (std::size_t i = 0u; i < all_count; ++i) {
                if (opt_all_slots[i].valid && opt_all_slots[i].is_eagle) {
                    opt_all_slots[i].is_ready           = false;
                    opt_all_slots[i].cooldown_remaining = std::max(opt_all_slots[i].cooldown_remaining, eagle_rearm_rem);
                    opt_all_slots[i].cooldown_total     = std::max(opt_all_slots[i].cooldown_total, eagle_rearm_tot);
                }
            }
        }
    }

    if (has_resupply_slot && selected_count < kMaxStratagemSlots) {
        out_slots[selected_count++] = resupply_slot;
    }
    for (std::size_t m = 0u; m < mission_count && selected_count < kMaxStratagemSlots; ++m) {
        out_slots[selected_count++] = mission_slots[m];
    }
    if (opt_all_count != nullptr) {
        *opt_all_count = all_count;
    }

    if (out_eagle_rearming != nullptr) {
        *out_eagle_rearming = eagle_rearming;
    }
    if (out_eagle_rearm_rem_sec != nullptr) {
        *out_eagle_rearm_rem_sec = eagle_rearm_rem;
    }
    if (out_has_rearm_row != nullptr) {
        *out_has_rearm_row = has_rearm_row;
    }
    return true;
}

// 从 StratagemInfo[51] (+0x40/+0x48) 读取 EagleRearm 方向键序列；未初始化则回退标准 [1,1,4,1,2] (上上左上右)
void ReadEagleRearmCodeDirections(
    std::uint8_t (&out_dirs)[12],
    std::uint8_t& out_len) noexcept {
    // 标准飞鹰重新武装按键指令: 上(1), 上(1), 左(4), 上(1), 右(2)
    constexpr std::uint8_t kDefaultRearmDirs[5] = {1u, 1u, 4u, 1u, 2u};
    for (std::size_t i = 0u; i < 5u; ++i) {
        out_dirs[i] = kDefaultRearmDirs[i];
    }
    out_len = 5u;

    const std::uintptr_t tbl_base = ResolveGameRva(tactical_rva::kStratagemInfoPtrTable);
    if (!IsCanonicalUserAddress(tbl_base)) {
        return;
    }
    std::uintptr_t info_ptr = 0;
    if (!SafeReadPtr(tbl_base + static_cast<std::uintptr_t>(kKind_EagleRearm) * sizeof(std::uintptr_t), info_ptr)) {
        return;
    }
    const std::uint32_t len = SafeReadValue<std::uint32_t>(info_ptr + kStratInfo_CodeLenOffset, 0u);
    std::uintptr_t code_ptr = 0;
    if (len < 1u || len > 12u || !SafeReadPtr(info_ptr + kStratInfo_CodePtrOffset, code_ptr)) {
        return;
    }

    std::uint8_t parsed[12]{};
    for (std::uint32_t i = 0u; i < len; ++i) {
        const std::uint32_t dir =
            SafeReadValue<std::uint32_t>(code_ptr + static_cast<std::uintptr_t>(i) * sizeof(std::uint32_t), 0u);
        if (dir < 1u || dir > 4u) {
            return;
        }
        parsed[i] = static_cast<std::uint8_t>(dir);
    }

    for (std::uint32_t i = 0u; i < len; ++i) {
        out_dirs[i] = parsed[i];
    }
    out_len = static_cast<std::uint8_t>(len);
}

[[nodiscard]] std::uint16_t DirectionToScanCode(std::uint8_t dir) noexcept {
    switch (dir) {
        case 1u: return kScanCode_KeyW; // Up
        case 2u: return kScanCode_KeyD; // Right
        case 3u: return kScanCode_KeyS; // Down
        case 4u: return kScanCode_KeyA; // Left
        default: return 0u;
    }
}

[[nodiscard]] const SquadMemberSnapshot* FindLocalSquadMember(
    const WorldHudFrameSnapshot& snap) noexcept {
    for (std::size_t i = 0u; i < kMaxSquadMembers; ++i) {
        if (snap.squad[i].valid && snap.squad[i].is_local) {
            return &snap.squad[i];
        }
    }
    return nullptr;
}

// ============================================================================
// 6. 原版 06 智能补给背包 32 项配置精确资源评估器 (对齐 src_06_supply.lua L223-265)
// ============================================================================
enum class SupplyResourceState : std::uint8_t {
    Valid   = 0,
    Missing = 1, // 空槽
    Unknown = 2, // 不可读或非弹匣武器（热量/无限弹药/近战）
};

struct SupplyEvalItem {
    SupplyResourceState state{SupplyResourceState::Missing};
    std::int32_t        current{0};
    std::int32_t        max{0};
};

[[nodiscard]] SupplyEvalItem BuildWeaponSupplyItem(
    const WeaponSlotSnapshot& w,
    std::int32_t ammo_basis_raw,
    std::int32_t max_override) noexcept {
    SupplyEvalItem out{};
    if (!w.valid) {
        out.state = SupplyResourceState::Missing;
        return out;
    }
    // 近战、激光热量或类星体/电弧无限弹药武器属于 unsupported_feed (Unknown)
    if (w.is_heat_weapon ||
        w.icon_kind == WeaponIcon_Melee ||
        w.icon_kind == WeaponIcon_QuasarLaserCannon ||
        w.item_hash == 0x35A61296619CC47EULL ||
        w.item_hash == 0x96DE9CD50F7306E6ULL) {
        out.state = SupplyResourceState::Unknown;
        return out;
    }

    // 原版 1 基口径: 1=备用弹匣(默认), 2=携带总发数, 3=当前弹匣 (兼容旧版传 0 映射为 1)
    const std::int32_t basis = (ammo_basis_raw <= 0) ? 1 : std::clamp(ammo_basis_raw, 1, 3);
    if ((basis == 1 && w.spare_mags < 0) ||
        (basis == 2 && (w.spare_mags < 0 || w.rounds_in_mag < 0)) ||
        (basis == 3 && w.rounds_in_mag < 0)) {
        out.state = SupplyResourceState::Unknown;
        return out;
    }

    const std::int32_t loaded = std::max(0, w.rounds_in_mag + std::max(0, w.chambered_round));
    const std::int32_t spare  = std::max(0, w.spare_mags);

    if (basis == 1) {
        if (w.max_mags <= 0 && max_override <= 0) {
            out.state = SupplyResourceState::Unknown;
            return out;
        }
        out.current = spare;
        out.max     = (max_override > 0) ? max_override : w.max_mags;
    } else if (basis == 2) {
        if (w.mag_capacity <= 0 || (w.max_mags <= 0 && max_override <= 0)) {
            out.state = SupplyResourceState::Unknown;
            return out;
        }
        out.current = spare * w.mag_capacity + loaded;
        out.max     = (max_override > 0) ? max_override : ((w.max_mags + 1) * w.mag_capacity);
    } else {
        if (w.mag_capacity <= 0 && max_override <= 0) {
            out.state = SupplyResourceState::Unknown;
            return out;
        }
        out.current = loaded;
        out.max     = (max_override > 0) ? max_override : w.mag_capacity;
    }

    out.state = (out.max > 0) ? SupplyResourceState::Valid : SupplyResourceState::Unknown;
    return out;
}

// 返回值: -1 = 不参与(Skip), 0 = 充足或阻止(False), 1 = 资源不足满足条件(True)
[[nodiscard]] int MatchSingleSupplyCategory(
    const SupplyEvalItem& item,
    bool is_weapon_cat,
    std::int32_t preset_raw,
    std::int32_t read_policy_raw,
    std::int32_t cat_mode_raw,
    std::int32_t cat_percent_raw,
    std::int32_t cat_count_raw) noexcept {
    const std::int32_t preset      = (preset_raw <= 0) ? 1 : std::clamp(preset_raw, 1, 4);
    const std::int32_t read_policy = std::clamp(read_policy_raw, 1, 3);
    const std::int32_t mode        = (cat_mode_raw <= 0) ? 1 : std::clamp(cat_mode_raw, 1, 4);

    // mode == 2: 不参与 (SKIP)，适用于所有方案
    if (mode == 2) {
        return -1;
    }
    if (item.state == SupplyResourceState::Missing) {
        return (read_policy != 2) ? -1 : 0;
    }
    if (item.state == SupplyResourceState::Unknown) {
        if (is_weapon_cat && read_policy == 3) {
            return -1;
        }
        return 0;
    }
    if (item.current < 0) {
        return 0;
    }

    // 逐项自定义 (preset == 4) + 自定数量 (mode == 4): 采用小于或等于 (<=)
    if (preset == 4 && mode == 4) {
        return (item.current <= std::max(0, cat_count_raw)) ? 1 : 0;
    }
    if (item.max <= 0) {
        return 0;
    }

    double ratio = 0.5;
    if (preset == 2) {
        ratio = 1.0 / 3.0;
    } else if (preset == 3) {
        ratio = 0.25;
    }
    if (preset == 4 && mode == 3) {
        ratio = static_cast<double>(std::clamp(cat_percent_raw, 1, 100)) * 0.01;
    }

    // 原版比例严格小于 (<): item.current < item.max * ratio
    return (static_cast<double>(item.current) < static_cast<double>(item.max) * ratio) ? 1 : 0;
}

[[nodiscard]] bool QScanEntryBetter(
    bool a_heavy, float a_dist, std::uint32_t a_ent,
    bool b_heavy, float b_dist, std::uint32_t b_ent) noexcept {
    if (a_heavy != b_heavy) {
        return a_heavy;
    }
    if (a_dist != b_dist) {
        return a_dist < b_dist;
    }
    return a_ent < b_ent;
}

} // namespace

// ============================================================================
// 6.5 独立异步音频工作线程（严禁在 TID_SIM / 主逻辑帧直接调用阻塞 WinMM/MCI）
//     - 纯 Win32 CRITICAL_SECTION + CONDITION_VARIABLE + CreateThread，零 libwinpthread 依赖；
//     - 首选独享 HWAVEOUT 三缓冲 PCM 流（真正无缝无限循环、零 setaudio 261、零触摸系统音量、不与 PlaySound 互掐）；
//     - 次选 MCI waveaudio（忽略 setaudio 错误）与 PlaySoundW 真脑叶 WAV，极低概率全失才兜底蜂鸣；
//     - Reset/Shutdown/析构时安全排空关闭句柄、恢复进程音量并限时退出线程。
// ============================================================================
struct TacticalActionsManager::AsyncAudioWorker {
    enum class CmdKind : std::uint8_t {
        None = 0,
        WarmupProxPaths,
        ReleaseProxPcm,
        PlayHeavyChime,
        PlayMemoryWav,
        StartProxTrack,
        SetProxVolume,
        RestoreProxVolume,
        StartProxTail,
        StopProxTailOnly,
        StopProxMci,
        StopAll,
    };

    struct Cmd {
        CmdKind             kind{CmdKind::None};
        const std::uint8_t* wav_ptr{nullptr};
        std::uint32_t       wav_flags{0u};
        ProxTrackKind       prox_track{ProxTrackKind::None};
        int                 param_a{0}; // vol_pct / target_pct
        int                 param_b{0}; // vol_mode | bit8=allow_beep | bit9=force_restart | bit10=is_fading | bits12..22=pcm_gain_milli
        std::uint64_t       seq_id{0u};
    };

    static constexpr std::size_t kQueueCap     = 32u;
    static constexpr std::size_t kWaveBufCount = 3u;
    static constexpr std::size_t kWaveBufBytes = 8192u; // 256ms @ 16kHz 16-bit mono (3 buffers = 768ms ring)

#if defined(_WIN32)
    struct WaveOutStreamNode {
        HWAVEOUT           hwo{nullptr};
        WAVEFORMATEX       fmt{};
        WAVEHDR            hdrs[kWaveBufCount]{};
        std::uint8_t*      bufs[kWaveBufCount]{};
        bool               hdr_prepared[kWaveBufCount]{};
        bool               hdr_in_flight[kWaveBufCount]{};
        WaveOutStreamNode* next{nullptr};
    };

    CRITICAL_SECTION           cs_{};
    CONDITION_VARIABLE         cv_{};
    HANDLE                     thread_{nullptr};
    HMODULE                    self_mod_{nullptr};
    std::uint64_t              my_epoch_{0u};
    std::atomic<std::uint32_t> cleanup_owner_{0u}; // 0=活跃, 1=工作线程先收尾, 2=调用方超时分离交由工作线程自清
    std::atomic<std::uint64_t> prox_ack_seq{0u};
    std::atomic<bool>          prox_ack_mci_ok{false};
    std::atomic<bool>          prox_ack_playsound{false};
    std::atomic<bool>          prox_mci_live{false};
    std::atomic<std::uint8_t>  diag_normal_src{ProxAudioSrc_None};
    std::atomic<std::uint8_t>  diag_boss_src{ProxAudioSrc_None};
    std::atomic<std::uint32_t> diag_last_err{0u};
    std::atomic<std::size_t>   retired_stream_count{0u};
    std::atomic<std::size_t>   loaded_pcm_bytes{0u};
    std::atomic<bool>          normal_pcm_loaded{false};
    std::atomic<bool>          boss_pcm_loaded{false};
    std::atomic<std::uint64_t> prox_pcm_op_ack_seq{0u};
    bool                       sync_inited_{false};
    bool                       running_{false};
    bool                       stopping_{false};

    Cmd         queue_[kQueueCap]{};
    std::size_t head_{0u};
    std::size_t tail_{0u};
    std::size_t count_{0u};

    // 以下字段仅由音频工作线程独占读写，天然零数据竞争
    bool               tail_probed_{false};
    bool               normal_decoded_{false};
    bool               boss_decoded_{false};
    bool               has_normal_wav_{false};
    bool               has_boss_wav_{false};
    bool               has_tail_wav_{false};
    std::uint8_t       normal_src_{ProxAudioSrc_None};
    std::uint8_t       boss_src_{ProxAudioSrc_None};
    wchar_t            normal_wav_path_[520]{};
    wchar_t            boss_wav_path_[520]{};
    wchar_t            tail_wav_path_[520]{};
    std::uint8_t*      ext_normal_heap_{nullptr};
    std::uint8_t*      ext_boss_heap_{nullptr};
    std::size_t        normal_wav_bytes_{0u};
    std::size_t        boss_wav_bytes_{0u};
    sfx::Pcm16TrackView normal_pcm_{};
    sfx::Pcm16TrackView boss_pcm_{};
    std::uint8_t       playsound_mem_mask_{0u}; // 位掩码: bit0=Normal, bit1=Boss 曾交给 PlaySoundW(SND_MEMORY) 且尚未解绑

    // 独享 HWAVEOUT 三缓冲流状态（节点所有权 + 延迟退役链表，严禁在 WAVERR_STILLPLAYING 后覆写或释放缓冲）
    WaveOutStreamNode* active_stream_{nullptr};
    WaveOutStreamNode* retired_streams_{nullptr};
    bool               wave_playing_{false};
    ProxTrackKind      wave_active_track_{ProxTrackKind::None};
    std::size_t        wave_pcm_cursor_{0u};
    float              wave_target_gain_{1.0f};
    float              wave_current_gain_{1.0f};

    // MCI / PlaySoundW 降级通道状态
    bool          mci_main_open_{false};
    bool          mci_tail_open_{false};
    bool          mci_setaudio_supported_{true};
    ProxTrackKind mci_active_track_{ProxTrackKind::None};
    bool          playsound_fallback_active_{false};
    ProxTrackKind playsound_active_track_{ProxTrackKind::None};
    bool          vol_overridden_{false};
    DWORD         saved_wave_vol_{0xFFFFFFFFu};

    [[nodiscard]] bool IsEpochCurrent() const noexcept {
        return my_epoch_ != 0u && my_epoch_ == GlobalAudioWorkerEpoch().load(std::memory_order_acquire);
    }

    static void FreeStreamNode(WaveOutStreamNode* node) noexcept {
        if (node == nullptr) {
            return;
        }
        const HANDLE heap = ::GetProcessHeap();
        if (heap != nullptr) {
            for (std::size_t i = 0u; i < kWaveBufCount; ++i) {
                if (node->bufs[i] != nullptr) {
                    (void)::HeapFree(heap, 0, node->bufs[i]);
                    node->bufs[i] = nullptr;
                }
            }
        }
        delete node;
    }

    ~AsyncAudioWorker() noexcept {
        // 若驱动仍持续返回 WAVERR_STILLPLAYING，宁可保留极小退役流节点不释放也绝不触发内核/WinMM UAF
        if (active_stream_ != nullptr) {
            if (TryFinalizeStreamNode(active_stream_, 2)) {
                active_stream_ = nullptr;
            }
        }
        if (retired_streams_ != nullptr) {
            ReapRetiredStreamsOnWorker(2);
        }
        FreeWorkerHeaps();
    }

    // 若当前仍处于活跃 Epoch，无条件同步调用 PlaySoundW/A(nullptr, nullptr, 0) 解绑 WinMM 异步内存指针
    // （绝不受 AudioMutedFlag 阻断！停播已开启的 SND_MEMORY 不会发声，而是防止后续 HeapFree UAF）。
    // 返回 true 表示确认已解绑（或原本未绑定）；返回 false 表示已过期分离 (!IsEpochCurrent)，严禁 HeapFree 对应堆块！
    [[nodiscard]] bool TryUnbindPlaySoundMemOnWorker() noexcept {
        if (playsound_mem_mask_ == 0u) {
            return true;
        }
        if (!IsEpochCurrent()) {
            return false;
        }
        const WinMmProcs& mm = GetWinMmProcs();
        if (mm.play_sound_w != nullptr) {
            (void)mm.play_sound_w(nullptr, nullptr, 0u);
            playsound_mem_mask_ = 0u;
            return true;
        }
        if (mm.play_sound_a != nullptr) {
            (void)mm.play_sound_a(nullptr, nullptr, 0u);
            playsound_mem_mask_ = 0u;
            return true;
        }
        return false;
    }

    void AdvancePcmOpAckSeqOnWorker(std::uint64_t seq) noexcept {
        if (seq == 0u) {
            return;
        }
        const std::uint64_t cur = prox_pcm_op_ack_seq.load(std::memory_order_relaxed);
        if (seq > cur) {
            prox_pcm_op_ack_seq.store(seq, std::memory_order_release);
        }
    }

    void FreeWorkerHeaps() noexcept {
        (void)TryUnbindPlaySoundMemOnWorker();
        const HANDLE heap = ::GetProcessHeap();
        if (ext_normal_heap_ != nullptr) {
            // 极端超时分离 (!IsEpochCurrent) 且曾走 SND_MEMORY 降级时：宁可保留该堆块不 HeapFree 也绝不触发 WinMM UAF！
            if ((playsound_mem_mask_ & kProxTrackMaskNormal) == 0u && heap != nullptr) {
                (void)::HeapFree(heap, 0, ext_normal_heap_);
            }
            ext_normal_heap_ = nullptr;
        }
        if (ext_boss_heap_ != nullptr) {
            if ((playsound_mem_mask_ & kProxTrackMaskBoss) == 0u && heap != nullptr) {
                (void)::HeapFree(heap, 0, ext_boss_heap_);
            }
            ext_boss_heap_ = nullptr;
        }
        normal_wav_bytes_ = 0u;
        boss_wav_bytes_   = 0u;
        normal_pcm_       = sfx::Pcm16TrackView{};
        boss_pcm_         = sfx::Pcm16TrackView{};
        normal_decoded_   = false;
        boss_decoded_     = false;
        loaded_pcm_bytes.store(0u, std::memory_order_release);
        normal_pcm_loaded.store(false, std::memory_order_release);
        boss_pcm_loaded.store(false, std::memory_order_release);
    }

    bool Start() noexcept {
        if (running_) {
            return true;
        }
        if (!sync_inited_) {
            ::InitializeCriticalSection(&cs_);
            ::InitializeConditionVariable(&cv_);
            sync_inited_ = true;
        }
        stopping_ = false;
        cleanup_owner_.store(0u, std::memory_order_release);
        head_     = 0u;
        tail_     = 0u;
        count_    = 0u;

        // 持有自身 DLL 模块引用计数，确保即使驱动阻塞导致超时分离，宿主 FreeLibrary 也不会提前卸载代码段；
        // 严禁忽略 GetModuleHandleExW 返回值：拿不到有效模块引用时绝不启动无锚定保护的后台线程！
        self_mod_ = nullptr;
        if (!::GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&AsyncAudioWorker::ThreadProc),
                &self_mod_) ||
            self_mod_ == nullptr) {
            if (self_mod_ != nullptr) {
                ::FreeLibrary(self_mod_);
                self_mod_ = nullptr;
            }
            return false;
        }

        // 分配进程级单调播放时代（Epoch）：若旧分离线程未来苏醒，将感知 Epoch 过期并安静退出，绝不干扰新线程的全局 WinMM 状态
        my_epoch_ = GlobalAudioWorkerEpoch().fetch_add(1u, std::memory_order_acq_rel) + 1u;

        thread_ = ::CreateThread(nullptr, 0u, &AsyncAudioWorker::ThreadProc, this, 0u, nullptr);
        if (thread_ == nullptr) {
            ::FreeLibrary(self_mod_);
            self_mod_ = nullptr;
            my_epoch_ = 0u;
            return false;
        }
        running_ = true;
        return true;
    }

    bool Enqueue(const Cmd& cmd) noexcept {
        if (!running_ || !sync_inited_) {
            return false;
        }
        ::EnterCriticalSection(&cs_);
        if (stopping_) {
            ::LeaveCriticalSection(&cs_);
            return false;
        }
        // 高频淡出调音命令合并覆盖队尾，防止 32 槽溢出
        if (cmd.kind == CmdKind::SetProxVolume && count_ > 0u) {
            const std::size_t last_idx = (tail_ + kQueueCap - 1u) % kQueueCap;
            if (queue_[last_idx].kind == CmdKind::SetProxVolume) {
                queue_[last_idx] = cmd;
                ::WakeConditionVariable(&cv_);
                ::LeaveCriticalSection(&cs_);
                return true;
            }
        }
        // 若排入 ReleaseProxPcm，同步剥离队列中尚未执行的 WarmupProxPaths 对应位，避免刚退场仍做无用解压
        if (cmd.kind == CmdKind::ReleaseProxPcm && count_ > 0u) {
            for (std::size_t i = 0u; i < count_; ++i) {
                Cmd& q = queue_[(head_ + i) % kQueueCap];
                if (q.kind == CmdKind::WarmupProxPaths) {
                    q.param_a &= ~cmd.param_a;
                }
            }
        }
        // 停止命令拥有最高优先级：清空挂起队列，立即执行；
        // 但必须保留已排队的 ReleaseProxPcm 位掩码（防漏释放 ~13MB），
        // 且对 StopProxMci 保留未被释放取消的残余 WarmupProxPaths（对 StopAll 同步推进丢弃的 pcm_op seq），
        // 彻底杜绝 prox_warmed_mask_ 与 prox_pcm_op_ack_seq 失步！
        Cmd           cmd_to_push            = cmd;
        int           preserved_release_mask = 0;
        std::uint64_t preserved_release_seq  = 0u;
        int           preserved_warmup_mask  = 0;
        std::uint64_t preserved_warmup_seq   = 0u;
        if (cmd.kind == CmdKind::StopAll || cmd.kind == CmdKind::StopProxMci) {
            for (std::size_t i = 0u; i < count_; ++i) {
                const Cmd& q = queue_[(head_ + i) % kQueueCap];
                if (q.kind == CmdKind::ReleaseProxPcm) {
                    preserved_release_mask |= q.param_a;
                    if (q.seq_id > preserved_release_seq) {
                        preserved_release_seq = q.seq_id;
                    }
                } else if (q.kind == CmdKind::WarmupProxPaths) {
                    preserved_warmup_mask |= q.param_a;
                    if (q.seq_id > preserved_warmup_seq) {
                        preserved_warmup_seq = q.seq_id;
                    }
                }
            }
            if (cmd.kind == CmdKind::StopAll) {
                if (preserved_warmup_seq > cmd_to_push.seq_id) {
                    cmd_to_push.seq_id = preserved_warmup_seq;
                }
                preserved_warmup_mask = 0;
                preserved_warmup_seq  = 0u;
            } else {
                preserved_warmup_mask &= ~preserved_release_mask;
                if (preserved_warmup_mask == 0 && preserved_warmup_seq > 0u) {
                    if (preserved_release_mask != 0) {
                        if (preserved_warmup_seq > preserved_release_seq) {
                            preserved_release_seq = preserved_warmup_seq;
                        }
                    } else if (preserved_warmup_seq > cmd_to_push.seq_id) {
                        cmd_to_push.seq_id = preserved_warmup_seq;
                    }
                    preserved_warmup_seq = 0u;
                }
            }
            head_  = 0u;
            tail_  = 0u;
            count_ = 0u;
        }
        if (count_ >= kQueueCap) {
            head_ = (head_ + 1u) % kQueueCap;
            --count_;
        }
        queue_[tail_] = cmd_to_push;
        tail_         = (tail_ + 1u) % kQueueCap;
        ++count_;
        if (preserved_release_mask != 0 && count_ < kQueueCap) {
            Cmd rel{};
            rel.kind    = CmdKind::ReleaseProxPcm;
            rel.param_a = preserved_release_mask;
            rel.seq_id  = preserved_release_seq;
            queue_[tail_] = rel;
            tail_         = (tail_ + 1u) % kQueueCap;
            ++count_;
        }
        if (preserved_warmup_mask != 0 && count_ < kQueueCap) {
            Cmd warm{};
            warm.kind    = CmdKind::WarmupProxPaths;
            warm.param_a = preserved_warmup_mask;
            warm.seq_id  = preserved_warmup_seq;
            queue_[tail_] = warm;
            tail_         = (tail_ + 1u) % kQueueCap;
            ++count_;
        }
        ::WakeConditionVariable(&cv_);
        ::LeaveCriticalSection(&cs_);
        return true;
    }

    // 返回 true 表示工作线程已退出且由调用方释放对象；
    // 返回 false 表示极端驱动阻塞超时并已原子交接给工作线程在唤醒后自清 cs_ + delete this + FreeLibraryAndExitThread！
    // 严禁在调用线程直接调 WinMM/PlaySound，全部退音由工作线程自己执行，保证 2.5s 限时等待绝不卡死调方线程！
    bool StopAndJoin() noexcept {
        if (!sync_inited_) {
            return true;
        }
        if (!running_) {
            ::DeleteCriticalSection(&cs_);
            sync_inited_ = false;
            return true;
        }

        ::EnterCriticalSection(&cs_);
        stopping_ = true;
        head_     = 0u;
        tail_     = 0u;
        count_    = 0u;
        ::WakeAllConditionVariable(&cv_);
        ::LeaveCriticalSection(&cs_);

        // 提前提取句柄到栈局部变量并清零成员；一旦经 cleanup_owner_.exchange(2u) 移交所有权，
        // 调用线程严禁再读写任何 this 成员，彻底消除与工作线程 delete self 的边界 UAF！
        const HANDLE local_thread = thread_;
        thread_                   = nullptr;
        running_                  = false;

        if (local_thread != nullptr) {
            const DWORD wait_rc = ::WaitForSingleObject(local_thread, 2500u);
            if (wait_rc == WAIT_OBJECT_0) {
                ::CloseHandle(local_thread);
                ::DeleteCriticalSection(&cs_);
                sync_inited_ = false;
                return true;
            }
            // 超时分离前推进全局 Epoch，确保旧分离线程醒来后绝不触碰进程全局 PlaySound / MCI / 音量！
            (void)GlobalAudioWorkerEpoch().fetch_add(1u, std::memory_order_acq_rel);

            // 超时：通过原子 exchange(2u) 与 ThreadProc 末尾 exchange(1u) 无锁交接清理所有权
            const std::uint32_t prev = cleanup_owner_.exchange(2u, std::memory_order_acq_rel);
            if (prev == 1u) {
                // 工作线程刚好已越过收尾点，短等其 OS 退出后由调用方安全释放
                (void)::WaitForSingleObject(local_thread, 500u);
                ::CloseHandle(local_thread);
                ::DeleteCriticalSection(&cs_);
                sync_inited_ = false;
                return true;
            }
            // prev == 0u：已移交所有权给工作线程，此后绝不触碰任何 this 成员！
            ::CloseHandle(local_thread);
            return false;
        }

        ::DeleteCriticalSection(&cs_);
        sync_inited_ = false;
        return true;
    }

    void ApplyMciTrackVolumeOnWorker(int target_pct) noexcept {
        if (!IsEpochCurrent() || AudioMutedFlag().load(std::memory_order_relaxed) || !mci_setaudio_supported_) {
            return;
        }
        const int clamped_pct = std::clamp(target_pct, 0, 100);
        const int mci_vol     = clamped_pct * 10; // MCI volume 区间 0..1000
        if (mci_main_open_) {
            wchar_t cmd_buf[96]{};
            std::swprintf(cmd_buf, 96u, L"setaudio hd2_proximity_alert volume to %d", mci_vol);
            if (SafeMciCommandOnWorker(cmd_buf) != 0u) {
                // Win10/11 waveaudio 不支持 setaudio (错误 261)：静默禁用后续 setaudio，绝不中止播放！
                mci_setaudio_supported_ = false;
            }
        }
        if (mci_tail_open_ && mci_setaudio_supported_) {
            wchar_t tail_buf[96]{};
            std::swprintf(tail_buf, 96u, L"setaudio pa_tail volume to %d", mci_vol);
            (void)SafeMciCommandOnWorker(tail_buf);
        }
    }

    void ApplyWaveOutVolumeOnWorker(int target_pct) noexcept {
        if (!IsEpochCurrent() || AudioMutedFlag().load(std::memory_order_relaxed)) {
            return;
        }
        const WinMmProcs& mm = GetWinMmProcs();
        if (mm.wave_set_vol == nullptr) {
            return;
        }
        if (!vol_overridden_) {
            DWORD cur_vol = 0xFFFFFFFFu;
            if (mm.wave_get_vol != nullptr && mm.wave_get_vol(nullptr, &cur_vol) == 0u) {
                saved_wave_vol_ = cur_vol;
            } else {
                saved_wave_vol_ = 0xFFFFFFFFu;
            }
            vol_overridden_ = true;
        }
        const DWORD base = (saved_wave_vol_ < 0x00020002u) ? 0xFFFFFFFFu : saved_wave_vol_;
        const std::uint32_t base_l = base & 0xFFFFu;
        const std::uint32_t base_r = (base >> 16u) & 0xFFFFu;
        const int clamped_pct = std::clamp(target_pct, 0, 100);
        const std::uint32_t out_l = (base_l * static_cast<std::uint32_t>(clamped_pct) + 50u) / 100u;
        const std::uint32_t out_r = (base_r * static_cast<std::uint32_t>(clamped_pct) + 50u) / 100u;
        const DWORD packed = (out_l & 0xFFFFu) | ((out_r & 0xFFFFu) << 16u);
        (void)mm.wave_set_vol(nullptr, packed);
    }

    void ApplyVolumeOnWorker(int target_pct, int vol_mode_and_flags) noexcept {
        const int  vol_mode  = vol_mode_and_flags & 0xFF;
        const bool is_fading = ((vol_mode_and_flags >> 10) & 1) != 0;
        const int  gain_milli_raw = (vol_mode_and_flags >> 12) & 0x7FF;
        const float target_gain = (gain_milli_raw > 0 || is_fading || (vol_mode_and_flags >= (1 << 12)))
            ? (static_cast<float>(std::clamp(gain_milli_raw, 0, 1000)) * 0.001f)
            : ((vol_mode == 2) ? (static_cast<float>(std::clamp(target_pct, 0, 100)) * 0.01f) : 1.0f);

        if (wave_playing_) {
            wave_target_gain_ = target_gain;
            if (vol_overridden_) {
                RestoreVolumeOnWorker();
            }
            return;
        }

        if (!IsEpochCurrent()) {
            return;
        }
        // 仅在 MCI / PlaySoundW 降级通道时才考虑调节通道音量；vol_mode == 0 绝不碰系统/进程音量！
        if (vol_mode != 0) {
            ApplyMciTrackVolumeOnWorker(target_pct);
        }
        if (vol_mode == 2 || (vol_mode == 1 && is_fading)) {
            ApplyWaveOutVolumeOnWorker(target_pct);
        } else if (vol_overridden_) {
            RestoreVolumeOnWorker();
        }
    }

    void RestoreVolumeOnWorker() noexcept {
        if (!vol_overridden_) {
            return;
        }
        if (IsEpochCurrent() && !AudioMutedFlag().load(std::memory_order_relaxed)) {
            const WinMmProcs& mm = GetWinMmProcs();
            if (mm.wave_set_vol != nullptr) {
                (void)mm.wave_set_vol(nullptr, saved_wave_vol_);
            }
        }
        vol_overridden_ = false;
    }

    [[nodiscard]] bool TryFinalizeStreamNode(WaveOutStreamNode* node, int max_retries) noexcept {
        if (node == nullptr) {
            return true;
        }
        if (node->hwo == nullptr) {
            for (std::size_t i = 0u; i < kWaveBufCount; ++i) {
                if (node->hdr_prepared[i]) {
                    return false;
                }
            }
            FreeStreamNode(node);
            return true;
        }

        const WinMmProcs& mm = GetWinMmProcs();
        if (mm.wave_reset == nullptr || mm.wave_unprepare_hdr == nullptr || mm.wave_close == nullptr) {
            return false;
        }

        const int retries = (max_retries < 0) ? 0 : max_retries;
        for (int attempt = 0; attempt <= retries; ++attempt) {
            if (attempt > 0) {
                ::Sleep(4u);
            }
            const MMRESULT rst_rc = mm.wave_reset(node->hwo);
            if (rst_rc != MMSYSERR_NOERROR) {
                diag_last_err.store(static_cast<std::uint32_t>(rst_rc), std::memory_order_release);
            }

            bool any_prepared = false;
            for (std::size_t i = 0u; i < kWaveBufCount; ++i) {
                if (!node->hdr_prepared[i]) {
                    continue;
                }
                if (node->hdr_in_flight[i] &&
                    (node->hdrs[i].dwFlags & WHDR_DONE) != 0u &&
                    (node->hdrs[i].dwFlags & WHDR_INQUEUE) == 0u) {
                    node->hdr_in_flight[i] = false;
                }
                const MMRESULT unp_rc = mm.wave_unprepare_hdr(node->hwo, &node->hdrs[i], sizeof(WAVEHDR));
                if (unp_rc == MMSYSERR_NOERROR) {
                    node->hdr_prepared[i]  = false;
                    node->hdr_in_flight[i] = false;
                } else {
                    any_prepared = true;
                    diag_last_err.store(static_cast<std::uint32_t>(unp_rc), std::memory_order_release);
                }
            }

            if (any_prepared) {
                continue;
            }

            const MMRESULT cls_rc = mm.wave_close(node->hwo);
            if (cls_rc == MMSYSERR_NOERROR) {
                node->hwo = nullptr;
                FreeStreamNode(node);
                return true;
            }
            diag_last_err.store(static_cast<std::uint32_t>(cls_rc), std::memory_order_release);
        }
        return false;
    }

    void ReapRetiredStreamsOnWorker(int max_retries_per_node) noexcept {
        std::size_t remaining = 0u;
        WaveOutStreamNode** pp = &retired_streams_;
        while (*pp != nullptr) {
            WaveOutStreamNode* cur  = *pp;
            WaveOutStreamNode* next = cur->next;
            if (TryFinalizeStreamNode(cur, max_retries_per_node)) {
                *pp = next;
            } else {
                pp = &cur->next;
                ++remaining;
            }
        }
        retired_stream_count.store(remaining, std::memory_order_release);
    }

    void CloseWaveOutOnWorker(int max_retries = 5) noexcept {
        wave_playing_      = false;
        wave_active_track_ = ProxTrackKind::None;
        wave_pcm_cursor_   = 0u;
        if (retired_streams_ != nullptr) {
            ReapRetiredStreamsOnWorker(0);
        }
        if (active_stream_ != nullptr) {
            WaveOutStreamNode* node = active_stream_;
            active_stream_          = nullptr;
            if (!TryFinalizeStreamNode(node, max_retries)) {
                // 驱动持续返回 WAVERR_STILLPLAYING：挂入延迟退役链表，绝不释放或复用其缓冲！
                node->next       = retired_streams_;
                retired_streams_ = node;
                retired_stream_count.fetch_add(1u, std::memory_order_acq_rel);
            }
        }
    }

    void StopPlaySoundFallbackOnWorker() noexcept {
        if (playsound_fallback_active_) {
            if (IsEpochCurrent()) {
                const WinMmProcs& mm = GetWinMmProcs();
                if (mm.play_sound_w != nullptr) {
                    (void)mm.play_sound_w(nullptr, nullptr, 0u);
                    playsound_mem_mask_ = 0u;
                } else if (mm.play_sound_a != nullptr) {
                    (void)mm.play_sound_a(nullptr, nullptr, 0u);
                    playsound_mem_mask_ = 0u;
                }
            }
            // 注：若 !IsEpochCurrent()（超时分离线程）未实际调用 PlaySoundW(nullptr,0)，
            // 严禁清零 playsound_mem_mask_，确保后续 Release/FreeWorkerHeaps 不对可能仍在播的堆块执行 HeapFree！
            playsound_fallback_active_ = false;
            playsound_active_track_    = ProxTrackKind::None;
            prox_ack_playsound.store(false, std::memory_order_release);
        }
    }

    void CloseTailOnWorker() noexcept {
        if (mci_tail_open_) {
            if (IsEpochCurrent()) {
                (void)SafeMciCommandOnWorker(L"stop pa_tail");
                (void)SafeMciCommandOnWorker(L"close pa_tail");
            }
            mci_tail_open_ = false;
        }
    }

    void CloseMainOnWorker() noexcept {
        if (mci_main_open_) {
            if (IsEpochCurrent()) {
                (void)SafeMciCommandOnWorker(L"stop hd2_proximity_alert");
                (void)SafeMciCommandOnWorker(L"close hd2_proximity_alert");
            }
            mci_main_open_ = false;
        }
        mci_active_track_ = ProxTrackKind::None;
    }

    void StopProxMciOnWorker() noexcept {
        CloseWaveOutOnWorker(5);
        CloseMainOnWorker();
        CloseTailOnWorker();
        StopPlaySoundFallbackOnWorker();
        RestoreVolumeOnWorker();
        prox_mci_live.store(false, std::memory_order_release);
    }

    void StopAllOnWorker() noexcept {
        StopProxMciOnWorker();
        if (retired_streams_ != nullptr) {
            ReapRetiredStreamsOnWorker(5);
        }
        // 若仍有已绑定 SND_MEMORY 指针，无条件按 Epoch 解绑（不受 AudioMutedFlag 阻断）
        if (playsound_mem_mask_ != 0u) {
            (void)TryUnbindPlaySoundMemOnWorker();
        } else if (IsEpochCurrent() && !AudioMutedFlag().load(std::memory_order_relaxed)) {
            const WinMmProcs& mm = GetWinMmProcs();
            if (mm.play_sound_w != nullptr) {
                (void)mm.play_sound_w(nullptr, nullptr, 0u);
            } else if (mm.play_sound_a != nullptr) {
                (void)mm.play_sound_a(nullptr, nullptr, 0u);
            }
        }
    }

    void EnsureTailPathProbedOnWorker() noexcept {
        if (tail_probed_) {
            return;
        }
        std::uint8_t n_src = ProxAudioSrc_None;
        std::uint8_t b_src = ProxAudioSrc_None;
        bool has_ext_n = false, has_ext_b = false, has_ext_t = false;
        bool has_rc_n = false, has_rc_b = false, has_dc_n = false, has_dc_b = false;
        ProbeProximityMetadataOnly(
            self_mod_,
            n_src,
            b_src,
            has_ext_n,
            has_ext_b,
            has_ext_t,
            has_rc_n,
            has_rc_b,
            has_dc_n,
            has_dc_b,
            &tail_wav_path_);
        has_tail_wav_ = has_ext_t && (tail_wav_path_[0] != L'\0');
        if (normal_src_ == ProxAudioSrc_None && n_src != ProxAudioSrc_None) {
            normal_src_ = n_src;
            diag_normal_src.store(normal_src_, std::memory_order_release);
        }
        if (boss_src_ == ProxAudioSrc_None && b_src != ProxAudioSrc_None) {
            boss_src_ = b_src;
            diag_boss_src.store(boss_src_, std::memory_order_release);
        }
        tail_probed_ = true;
    }

    void PublishLoadedPcmMetricsOnWorker() noexcept {
        loaded_pcm_bytes.store(normal_wav_bytes_ + boss_wav_bytes_, std::memory_order_release);
        normal_pcm_loaded.store(normal_pcm_.pcm_data != nullptr, std::memory_order_release);
        boss_pcm_loaded.store(boss_pcm_.pcm_data != nullptr, std::memory_order_release);
    }

    void EnsureTrackDecodedOnWorker(ProxTrackKind kind) noexcept {
        if (kind == ProxTrackKind::Normal) {
            if (normal_decoded_) {
                return;
            }
            DecodeSingleProximityTrackToHeap(
                self_mod_,
                false,
                normal_wav_path_,
                has_normal_wav_,
                normal_src_,
                ext_normal_heap_,
                normal_wav_bytes_,
                normal_pcm_);
            normal_decoded_ = true;
            if (normal_src_ != ProxAudioSrc_None) {
                diag_normal_src.store(normal_src_, std::memory_order_release);
            }
            PublishLoadedPcmMetricsOnWorker();
        } else if (kind == ProxTrackKind::Boss) {
            if (boss_decoded_) {
                return;
            }
            DecodeSingleProximityTrackToHeap(
                self_mod_,
                true,
                boss_wav_path_,
                has_boss_wav_,
                boss_src_,
                ext_boss_heap_,
                boss_wav_bytes_,
                boss_pcm_);
            boss_decoded_ = true;
            if (boss_src_ != ProxAudioSrc_None) {
                diag_boss_src.store(boss_src_, std::memory_order_release);
            }
            PublishLoadedPcmMetricsOnWorker();
        }
    }

    void ReleasePcmTracksOnWorker(std::uint8_t track_mask) noexcept {
        const bool rel_norm = (track_mask & kProxTrackMaskNormal) != 0u;
        const bool rel_boss = (track_mask & kProxTrackMaskBoss) != 0u;
        if (!rel_norm && !rel_boss) {
            return;
        }

        // 安全防 UAF：若正在播放的流或 PlaySound 降级轨属于待释放音轨，必须先同步停止播放再 HeapFree！
        const bool playing_released =
            (wave_playing_ &&
             ((rel_norm && wave_active_track_ == ProxTrackKind::Normal) ||
              (rel_boss && wave_active_track_ == ProxTrackKind::Boss))) ||
            (mci_main_open_ &&
             ((rel_norm && mci_active_track_ == ProxTrackKind::Normal) ||
              (rel_boss && mci_active_track_ == ProxTrackKind::Boss))) ||
            (playsound_fallback_active_ &&
             ((rel_norm && playsound_active_track_ == ProxTrackKind::Normal) ||
              (rel_boss && playsound_active_track_ == ProxTrackKind::Boss))) ||
            (rel_norm && rel_boss && (wave_playing_ || mci_main_open_ || mci_tail_open_ || playsound_fallback_active_));

        if (playing_released) {
            StopProxMciOnWorker();
        }
        // 若待释放音轨仍可能被 PlaySoundW(SND_MEMORY) 持有，必须先无条件同步解绑（不受 AudioMutedFlag 阻断）；
        // 仅确认解绑成功时才执行 HeapFree，若处于过期分离态 (!IsEpochCurrent) 则保留堆块置空指针严防 UAF！
        if ((playsound_mem_mask_ & track_mask) != 0u) {
            (void)TryUnbindPlaySoundMemOnWorker();
        }

        const HANDLE heap = ::GetProcessHeap();
        if (rel_norm) {
            if (ext_normal_heap_ != nullptr) {
                if ((playsound_mem_mask_ & kProxTrackMaskNormal) == 0u && heap != nullptr) {
                    (void)::HeapFree(heap, 0, ext_normal_heap_);
                }
                ext_normal_heap_ = nullptr;
            }
            normal_wav_bytes_ = 0u;
            normal_pcm_       = sfx::Pcm16TrackView{};
            normal_decoded_   = false;
        }
        if (rel_boss) {
            if (ext_boss_heap_ != nullptr) {
                if ((playsound_mem_mask_ & kProxTrackMaskBoss) == 0u && heap != nullptr) {
                    (void)::HeapFree(heap, 0, ext_boss_heap_);
                }
                ext_boss_heap_ = nullptr;
            }
            boss_wav_bytes_ = 0u;
            boss_pcm_       = sfx::Pcm16TrackView{};
            boss_decoded_   = false;
        }
        // 注：有意保留 diag_normal_src / diag_boss_src，退场回舰桥释放 ~13MB 后诊断仍报告 normal_ready=1/boss_ready=1！
        PublishLoadedPcmMetricsOnWorker();
    }

    [[nodiscard]] bool FillAndWriteWaveBuf(std::size_t idx) noexcept {
        WaveOutStreamNode* s = active_stream_;
        if (s == nullptr || s->hwo == nullptr || idx >= kWaveBufCount ||
            s->bufs[idx] == nullptr || !s->hdr_prepared[idx]) {
            return false;
        }
        // 严禁覆写仍在驱动队列中未标记 WHDR_DONE 的 WAVEHDR / PCM 缓冲
        if (s->hdr_in_flight[idx]) {
            if ((s->hdrs[idx].dwFlags & WHDR_DONE) == 0u || (s->hdrs[idx].dwFlags & WHDR_INQUEUE) != 0u) {
                return false;
            }
            s->hdr_in_flight[idx] = false;
        }
        const sfx::Pcm16TrackView& trk = (wave_active_track_ == ProxTrackKind::Boss) ? boss_pcm_ : normal_pcm_;
        if (trk.pcm_data == nullptr || trk.block_align == 0u || trk.pcm_bytes < trk.block_align) {
            return false;
        }
        const std::size_t total_pcm = trk.pcm_bytes - (trk.pcm_bytes % trk.block_align);
        const std::size_t chunk_cap = kWaveBufBytes - (kWaveBufBytes % trk.block_align);
        if (total_pcm == 0u || chunk_cap == 0u) {
            return false;
        }
        if (wave_pcm_cursor_ >= total_pcm) {
            wave_pcm_cursor_ = 0u;
        }

        std::size_t filled = 0u;
        while (filled < chunk_cap) {
            const std::size_t rem  = total_pcm - wave_pcm_cursor_;
            const std::size_t step = std::min(chunk_cap - filled, rem);
            std::memcpy(s->bufs[idx] + filled, trk.pcm_data + wave_pcm_cursor_, step);
            filled += step;
            wave_pcm_cursor_ += step;
            if (wave_pcm_cursor_ >= total_pcm) {
                wave_pcm_cursor_ = 0u;
            }
        }

        // 在 PCM 样本上平滑施加独立音量乘子（1s Hold -> 3s Fade 零系统音量干扰）
        const float target = std::clamp(wave_target_gain_, 0.0f, 1.0f);
        float       cur    = wave_current_gain_;
        const bool  need_scale = (cur < 0.9995f) || (target < 0.9995f);
        if (need_scale) {
            const float step_gain = 0.0035f; // ~18ms 平滑爬坡防爆音
            if (trk.bits_per_sample == 16u) {
                for (std::size_t off = 0u; off + 1u < chunk_cap; off += 2u) {
                    if (cur < target) {
                        cur = std::min(target, cur + step_gain);
                    } else if (cur > target) {
                        cur = std::max(target, cur - step_gain);
                    }
                    std::int16_t sample_v = 0;
                    std::memcpy(&sample_v, s->bufs[idx] + off, 2u);
                    const int scaled = std::clamp(
                        static_cast<int>(std::lround(static_cast<float>(sample_v) * cur)),
                        -32768,
                        32767);
                    const auto out_s = static_cast<std::int16_t>(scaled);
                    std::memcpy(s->bufs[idx] + off, &out_s, 2u);
                }
            } else if (trk.bits_per_sample == 8u) {
                for (std::size_t off = 0u; off < chunk_cap; ++off) {
                    if (cur < target) {
                        cur = std::min(target, cur + step_gain);
                    } else if (cur > target) {
                        cur = std::max(target, cur - step_gain);
                    }
                    const int sample_v = static_cast<int>(s->bufs[idx][off]) - 128;
                    const int scaled = std::clamp(
                        128 + static_cast<int>(std::lround(static_cast<float>(sample_v) * cur)),
                        0,
                        255);
                    s->bufs[idx][off] = static_cast<std::uint8_t>(scaled);
                }
            }
            wave_current_gain_ = cur;
        } else {
            wave_current_gain_ = target;
        }

        const WinMmProcs& mm = GetWinMmProcs();
        if (mm.wave_write == nullptr) {
            return false;
        }
        s->hdrs[idx].lpData         = reinterpret_cast<LPSTR>(s->bufs[idx]);
        s->hdrs[idx].dwBufferLength = static_cast<DWORD>(chunk_cap);
        s->hdrs[idx].dwFlags       &= ~static_cast<DWORD>(WHDR_DONE);
        s->hdr_in_flight[idx]       = true;
        const MMRESULT wr = mm.wave_write(s->hwo, &s->hdrs[idx], sizeof(WAVEHDR));
        if (wr != MMSYSERR_NOERROR) {
            if ((s->hdrs[idx].dwFlags & WHDR_INQUEUE) == 0u) {
                s->hdr_in_flight[idx] = false;
            }
            diag_last_err.store(static_cast<std::uint32_t>(wr), std::memory_order_release);
            return false;
        }
        return true;
    }

    [[nodiscard]] bool OpenAndStartWaveOutOnWorker(
        ProxTrackKind kind,
        float initial_gain,
        bool force_restart) noexcept {
        if (AudioMutedFlag().load(std::memory_order_relaxed)) {
            return false;
        }
        if (ForceWaveOutOpenFailFlag().load(std::memory_order_relaxed) ||
            ForceProxPlayFailFlag().load(std::memory_order_relaxed)) {
            diag_last_err.store(static_cast<std::uint32_t>(MMSYSERR_NODRIVER), std::memory_order_release);
            return false;
        }
        const sfx::Pcm16TrackView& trk = (kind == ProxTrackKind::Boss) ? boss_pcm_ : normal_pcm_;
        if (trk.pcm_data == nullptr || trk.block_align == 0u || trk.pcm_bytes < trk.block_align) {
            return false;
        }
        const WinMmProcs& mm = GetWinMmProcs();
        if (mm.wave_open == nullptr || mm.wave_prepare_hdr == nullptr ||
            mm.wave_unprepare_hdr == nullptr || mm.wave_write == nullptr ||
            mm.wave_reset == nullptr || mm.wave_close == nullptr) {
            return false;
        }

        const HANDLE heap = ::GetProcessHeap();
        if (heap == nullptr) {
            return false;
        }

        if (retired_streams_ != nullptr) {
            ReapRetiredStreamsOnWorker(0);
        }

        const bool same_fmt =
            (active_stream_ != nullptr) &&
            (active_stream_->hwo != nullptr) &&
            (active_stream_->fmt.nChannels == trk.channels) &&
            (active_stream_->fmt.nSamplesPerSec == trk.sample_rate) &&
            (active_stream_->fmt.wBitsPerSample == trk.bits_per_sample) &&
            (active_stream_->fmt.nBlockAlign == trk.block_align);

        if (same_fmt && wave_playing_ && wave_active_track_ == kind && !force_restart) {
            wave_target_gain_ = std::clamp(initial_gain, 0.0f, 1.0f);
            return true;
        }

        bool reuse_active_stream = false;
        if (same_fmt) {
            wave_playing_ = false;
            bool reset_ok = false;
            for (int attempt = 0; attempt <= 5; ++attempt) {
                if (attempt > 0) {
                    ::Sleep(4u);
                }
                const MMRESULT rst_rc = mm.wave_reset(active_stream_->hwo);
                if (rst_rc != MMSYSERR_NOERROR) {
                    diag_last_err.store(static_cast<std::uint32_t>(rst_rc), std::memory_order_release);
                    continue;
                }
                bool all_returned = true;
                for (std::size_t i = 0u; i < kWaveBufCount; ++i) {
                    const DWORD fl = active_stream_->hdrs[i].dwFlags;
                    if ((fl & WHDR_INQUEUE) != 0u ||
                        (active_stream_->hdr_in_flight[i] && (fl & WHDR_DONE) == 0u)) {
                        all_returned = false;
                        break;
                    }
                }
                if (all_returned) {
                    for (std::size_t i = 0u; i < kWaveBufCount; ++i) {
                        active_stream_->hdr_in_flight[i] = false;
                    }
                    reset_ok = true;
                    break;
                }
            }
            if (reset_ok) {
                reuse_active_stream = true;
            } else {
                // waveOutReset 失败或缓冲仍被驱动占用：将旧流节点挂入延迟退役链表，绝不覆写旧缓冲！
                CloseWaveOutOnWorker(5);
            }
        }

        if (!reuse_active_stream) {
            CloseWaveOutOnWorker(5);
            auto* fresh = new (std::nothrow) WaveOutStreamNode{};
            if (fresh == nullptr) {
                return false;
            }
            for (std::size_t i = 0u; i < kWaveBufCount; ++i) {
                fresh->bufs[i] = static_cast<std::uint8_t*>(::HeapAlloc(heap, 0, kWaveBufBytes));
                if (fresh->bufs[i] == nullptr) {
                    FreeStreamNode(fresh);
                    return false;
                }
            }

            WAVEFORMATEX wfx{};
            wfx.wFormatTag      = WAVE_FORMAT_PCM;
            wfx.nChannels       = trk.channels;
            wfx.nSamplesPerSec  = trk.sample_rate;
            wfx.nBlockAlign     = trk.block_align;
            wfx.nAvgBytesPerSec = trk.sample_rate * static_cast<DWORD>(trk.block_align);
            wfx.wBitsPerSample  = trk.bits_per_sample;
            wfx.cbSize          = 0u;

            const MMRESULT open_rc = mm.wave_open(&fresh->hwo, WAVE_MAPPER, &wfx, 0u, 0u, CALLBACK_NULL);
            if (open_rc != MMSYSERR_NOERROR || fresh->hwo == nullptr) {
                diag_last_err.store(static_cast<std::uint32_t>(open_rc), std::memory_order_release);
                fresh->hwo = nullptr;
                FreeStreamNode(fresh);
                return false;
            }
            fresh->fmt     = wfx;
            active_stream_ = fresh;
            for (std::size_t i = 0u; i < kWaveBufCount; ++i) {
                fresh->hdrs[i]                = WAVEHDR{};
                fresh->hdrs[i].lpData         = reinterpret_cast<LPSTR>(fresh->bufs[i]);
                fresh->hdrs[i].dwBufferLength = static_cast<DWORD>(kWaveBufBytes);
                const MMRESULT prep_rc = mm.wave_prepare_hdr(fresh->hwo, &fresh->hdrs[i], sizeof(WAVEHDR));
                if (prep_rc != MMSYSERR_NOERROR) {
                    diag_last_err.store(static_cast<std::uint32_t>(prep_rc), std::memory_order_release);
                    CloseWaveOutOnWorker(5);
                    return false;
                }
                fresh->hdr_prepared[i] = true;
            }
        }

        wave_active_track_ = kind;
        wave_pcm_cursor_   = 0u;
        wave_target_gain_  = std::clamp(initial_gain, 0.0f, 1.0f);
        wave_current_gain_ = wave_target_gain_;
        for (std::size_t i = 0u; i < kWaveBufCount; ++i) {
            if (!FillAndWriteWaveBuf(i)) {
                CloseWaveOutOnWorker(5);
                return false;
            }
        }
        wave_playing_ = true;
        diag_last_err.store(0u, std::memory_order_release);
        return true;
    }

    void PumpWaveOutOnWorker() noexcept {
        if (!wave_playing_ || active_stream_ == nullptr || active_stream_->hwo == nullptr) {
            return;
        }
        for (std::size_t i = 0u; i < kWaveBufCount; ++i) {
            const DWORD fl = active_stream_->hdrs[i].dwFlags;
            if ((fl & WHDR_DONE) != 0u && (fl & WHDR_INQUEUE) == 0u) {
                active_stream_->hdr_in_flight[i] = false;
                if (!FillAndWriteWaveBuf(i)) {
                    CloseWaveOutOnWorker(5);
                    prox_mci_live.store(false, std::memory_order_release);
                    return;
                }
            }
        }
    }

    void OnShortPlaySoundSucceeded() noexcept {
        // PlaySoundA 播放成功时会打断同进程内正在循环的 PlaySoundW 降级音轨，立刻同步清除活跃状态并解绑 SND_MEMORY 标记！
        playsound_mem_mask_ = 0u;
        if (playsound_fallback_active_) {
            playsound_fallback_active_ = false;
            playsound_active_track_    = ProxTrackKind::None;
            prox_ack_playsound.store(false, std::memory_order_release);
            if (!wave_playing_ && !mci_main_open_) {
                prox_mci_live.store(false, std::memory_order_release);
            }
        }
    }

    void ExecuteCmdOnWorker(const Cmd& cmd) noexcept {
        switch (cmd.kind) {
            case CmdKind::WarmupProxPaths: {
                const auto mask = static_cast<std::uint8_t>(cmd.param_a & 0xFF);
                if ((mask & kProxTrackMaskNormal) != 0u) {
                    EnsureTrackDecodedOnWorker(ProxTrackKind::Normal);
                }
                if ((mask & kProxTrackMaskBoss) != 0u) {
                    EnsureTrackDecodedOnWorker(ProxTrackKind::Boss);
                }
                AdvancePcmOpAckSeqOnWorker(cmd.seq_id);
                break;
            }
            case CmdKind::ReleaseProxPcm: {
                ReleasePcmTracksOnWorker(static_cast<std::uint8_t>(cmd.param_a & 0xFF));
                AdvancePcmOpAckSeqOnWorker(cmd.seq_id);
                break;
            }
            case CmdKind::PlayHeavyChime: {
                if (!IsEpochCurrent() || AudioMutedFlag().load(std::memory_order_relaxed)) {
                    break;
                }
                const std::uint8_t* wav_buf = sfx::HeavyChimeCache().Get(cmd.param_a);
                if (wav_buf != nullptr && SafePlayMemoryWavOnWorker(wav_buf, cmd.wav_flags)) {
                    OnShortPlaySoundSucceeded();
                }
                break;
            }
            case CmdKind::PlayMemoryWav: {
                if (!IsEpochCurrent()) {
                    break;
                }
                if (SafePlayMemoryWavOnWorker(cmd.wav_ptr, cmd.wav_flags)) {
                    OnShortPlaySoundSucceeded();
                }
                break;
            }
            case CmdKind::StartProxTrack: {
                if (cmd.prox_track == ProxTrackKind::None) {
                    StopProxMciOnWorker();
                    prox_mci_live.store(false, std::memory_order_release);
                    prox_ack_mci_ok.store(false, std::memory_order_release);
                    prox_ack_playsound.store(false, std::memory_order_release);
                    prox_ack_seq.store(cmd.seq_id, std::memory_order_release);
                    break;
                }
                EnsureTrackDecodedOnWorker(cmd.prox_track);
                const int   vol_pct       = cmd.param_a;
                const int   vol_mode      = cmd.param_b & 0xFF;
                const bool  allow_beep    = ((cmd.param_b >> 8) & 1) != 0;
                const bool  force_restart = ((cmd.param_b >> 9) & 1) != 0;
                const float init_gain     = (vol_mode == 2)
                    ? (static_cast<float>(std::clamp(vol_pct, 0, 100)) * 0.01f)
                    : 1.0f;

                // 停止旧的 MCI / PlaySoundW 降级状态；若 HWAVEOUT 同格式已在播则直接在内部安全重置切换
                CloseTailOnWorker();
                CloseMainOnWorker();
                StopPlaySoundFallbackOnWorker();

                // 通道 1（首选）：独享 HWAVEOUT 三缓冲 PCM 流（真正无缝循环 + 零系统音量干扰）
                if (IsEpochCurrent() && OpenAndStartWaveOutOnWorker(cmd.prox_track, init_gain, force_restart)) {
                    if (vol_overridden_) {
                        RestoreVolumeOnWorker();
                    }
                    prox_mci_live.store(true, std::memory_order_release);
                    prox_ack_mci_ok.store(true, std::memory_order_release);
                    prox_ack_playsound.store(false, std::memory_order_release);
                    prox_ack_seq.store(cmd.seq_id, std::memory_order_release);
                    break;
                }
                CloseWaveOutOnWorker(5);

                // 严格按 Normal <-> Boss 独立音轨选定目标路径与内存真 WAV，严禁互相串轨替代！
                const bool is_boss_trk = (cmd.prox_track == ProxTrackKind::Boss);
                const sfx::Pcm16TrackView& mem_trk = is_boss_trk ? boss_pcm_ : normal_pcm_;
                const bool force_prox_fail = ForceProxPlayFailFlag().load(std::memory_order_relaxed);
                // 仅在 HWAVEOUT 失败且实际需要 MCI / PlaySoundW 磁盘路径时才从已解压内存按需落盘（0 静态永久驻留）
                if (!force_prox_fail && !AudioMutedFlag().load(std::memory_order_relaxed) &&
                    mem_trk.wav_base != nullptr && mem_trk.wav_bytes > 44u) {
                    wchar_t (&trk_path)[520] = is_boss_trk ? boss_wav_path_ : normal_wav_path_;
                    if (trk_path[0] == L'\0') {
                        (void)WriteWavBufferToAsciiCacheOnDisk(
                            mem_trk.wav_base,
                            mem_trk.wav_bytes,
                            is_boss_trk ? sfx::kProxBossCrc32 : sfx::kProxNormalCrc32,
                            is_boss_trk ? sfx::kProxBossFileName : sfx::kProxNormalFileName,
                            trk_path);
                    }
                }
                const wchar_t* target_wav = is_boss_trk
                    ? (has_boss_wav_ && boss_wav_path_[0] != L'\0' ? boss_wav_path_ : nullptr)
                    : (has_normal_wav_ && normal_wav_path_[0] != L'\0' ? normal_wav_path_ : nullptr);

                // 通道 2（备选）：MCI waveaudio（setaudio 失败绝不中止播放！）
                bool opened_and_playing = false;
                if (IsEpochCurrent() && !force_prox_fail && target_wav != nullptr &&
                    !AudioMutedFlag().load(std::memory_order_relaxed)) {
                    wchar_t open_cmd[640]{};
                    std::swprintf(
                        open_cmd,
                        640u,
                        L"open \"%ls\" type waveaudio alias hd2_proximity_alert",
                        target_wav);
                    DWORD mci_rc = SafeMciCommandOnWorker(open_cmd);
                    if (mci_rc != 0u) {
                        std::swprintf(open_cmd, 640u, L"open \"%ls\" alias hd2_proximity_alert", target_wav);
                        mci_rc = SafeMciCommandOnWorker(open_cmd);
                    }
                    if (mci_rc == 0u) {
                        mci_main_open_          = true;
                        mci_setaudio_supported_ = true;
                        ApplyVolumeOnWorker(vol_pct, vol_mode);
                        const DWORD play_rc = SafeMciCommandOnWorker(L"play hd2_proximity_alert from 0");
                        if (play_rc == 0u) {
                            mci_active_track_  = cmd.prox_track;
                            opened_and_playing = true;
                            diag_last_err.store(0u, std::memory_order_release);
                        } else {
                            diag_last_err.store(static_cast<std::uint32_t>(play_rc), std::memory_order_release);
                            (void)SafeMciCommandOnWorker(L"close hd2_proximity_alert");
                            mci_main_open_ = false;
                            RestoreVolumeOnWorker();
                        }
                    } else {
                        diag_last_err.store(static_cast<std::uint32_t>(mci_rc), std::memory_order_release);
                    }
                }

                if (opened_and_playing) {
                    prox_mci_live.store(true, std::memory_order_release);
                    prox_ack_mci_ok.store(true, std::memory_order_release);
                    prox_ack_playsound.store(false, std::memory_order_release);
                    prox_ack_seq.store(cmd.seq_id, std::memory_order_release);
                    break;
                }

                // 通道 3（再降级）：PlaySoundW 播放真实脑叶 WAV（磁盘或 RCDATA 内存版，循环不断，绝不无故落入蜂鸣）
                bool used_mem_playsound = false;
                if (IsEpochCurrent() && !force_prox_fail &&
                    (target_wav != nullptr || mem_trk.wav_base != nullptr) &&
                    SafePlayLoopingWavOnWorker(target_wav, mem_trk.wav_base, &used_mem_playsound)) {
                    playsound_fallback_active_ = true;
                    playsound_active_track_    = cmd.prox_track;
                    playsound_mem_mask_        = used_mem_playsound
                        ? (is_boss_trk ? kProxTrackMaskBoss : kProxTrackMaskNormal)
                        : 0u;
                    prox_mci_live.store(true, std::memory_order_release);
                    prox_ack_mci_ok.store(false, std::memory_order_release);
                    prox_ack_playsound.store(true, std::memory_order_release);
                    prox_ack_seq.store(cmd.seq_id, std::memory_order_release);
                    break;
                }

                // 通道 4（严格门控的最终极端兜底）：
                // 只要目标音轨拥有真实外置 WAV 或已加载 RCDATA 204/205，强制禁止落入刺耳 kBuiltinBeep，
                // 且绝不篡改诊断音源字段为 FallbackBeep！仅在内外均无真 WAV 时才允许兜底鸣响！
                const bool has_real_source = (cmd.prox_track == ProxTrackKind::Boss)
                    ? (boss_src_ == ProxAudioSrc_External || boss_src_ == ProxAudioSrc_RcdataCache ||
                       boss_pcm_.pcm_data != nullptr || (has_boss_wav_ && boss_wav_path_[0] != L'\0'))
                    : (normal_src_ == ProxAudioSrc_External || normal_src_ == ProxAudioSrc_RcdataCache ||
                       normal_pcm_.pcm_data != nullptr || (has_normal_wav_ && normal_wav_path_[0] != L'\0'));

                prox_mci_live.store(false, std::memory_order_release);
                prox_ack_mci_ok.store(false, std::memory_order_release);
                prox_ack_playsound.store(false, std::memory_order_release);
                if (!has_real_source) {
                    if (cmd.prox_track == ProxTrackKind::Boss && boss_src_ == ProxAudioSrc_None) {
                        diag_boss_src.store(ProxAudioSrc_FallbackBeep, std::memory_order_release);
                    } else if (cmd.prox_track == ProxTrackKind::Normal && normal_src_ == ProxAudioSrc_None) {
                        diag_normal_src.store(ProxAudioSrc_FallbackBeep, std::memory_order_release);
                    }
                    if (allow_beep && IsEpochCurrent()) {
                        const sfx::WavView beep = sfx::BuiltinBeepWav();
                        if (SafePlayMemoryWavOnWorker(beep.data, sfx::kBuiltinBeepMemoryFlags)) {
                            BuiltinBeepCountFlag().fetch_add(1u, std::memory_order_acq_rel);
                        }
                    }
                }
                prox_ack_seq.store(cmd.seq_id, std::memory_order_release);
                break;
            }
            case CmdKind::SetProxVolume: {
                ApplyVolumeOnWorker(cmd.param_a, cmd.param_b);
                break;
            }
            case CmdKind::RestoreProxVolume: {
                RestoreVolumeOnWorker();
                break;
            }
            case CmdKind::StartProxTail: {
                EnsureTailPathProbedOnWorker();
                CloseWaveOutOnWorker(5);
                CloseMainOnWorker();
                CloseTailOnWorker();
                StopPlaySoundFallbackOnWorker();
                if (IsEpochCurrent() && has_tail_wav_ && !AudioMutedFlag().load(std::memory_order_relaxed)) {
                    wchar_t tail_cmd[640]{};
                    std::swprintf(tail_cmd, 640u, L"open \"%ls\" type waveaudio alias pa_tail", tail_wav_path_);
                    if (SafeMciCommandOnWorker(tail_cmd) == 0u) {
                        mci_tail_open_ = true;
                        if (SafeMciCommandOnWorker(L"play pa_tail from 0") == 0u) {
                            break;
                        }
                        (void)SafeMciCommandOnWorker(L"close pa_tail");
                        mci_tail_open_ = false;
                    }
                }
                RestoreVolumeOnWorker();
                prox_mci_live.store(false, std::memory_order_release);
                break;
            }
            case CmdKind::StopProxTailOnly: {
                CloseTailOnWorker();
                break;
            }
            case CmdKind::StopProxMci: {
                StopProxMciOnWorker();
                AdvancePcmOpAckSeqOnWorker(cmd.seq_id);
                break;
            }
            case CmdKind::StopAll: {
                StopAllOnWorker();
                AdvancePcmOpAckSeqOnWorker(cmd.seq_id);
                break;
            }
            default:
                break;
        }
    }

    void PollMciLoopOnWorker() noexcept {
        if (retired_streams_ != nullptr) {
            ReapRetiredStreamsOnWorker(0);
        }
        if (wave_playing_) {
            PumpWaveOutOnWorker();
        }
        if (!IsEpochCurrent()) {
            return;
        }
        if (mci_main_open_) {
            wchar_t mode_buf[64]{};
            if (SafeMciCommandOnWorker(L"status hd2_proximity_alert mode", mode_buf, 63u) == 0u) {
                bool need_restart =
                    (FindSubstrInsensitiveW(mode_buf, L"stopped") != nullptr) ||
                    (FindSubstrInsensitiveW(mode_buf, L"paused") != nullptr);
                if (!need_restart) {
                    wchar_t pos_buf[32]{};
                    wchar_t len_buf[32]{};
                    if (SafeMciCommandOnWorker(L"status hd2_proximity_alert position", pos_buf, 31u) == 0u &&
                        SafeMciCommandOnWorker(L"status hd2_proximity_alert length", len_buf, 31u) == 0u) {
                        const long pos_ms = std::wcstol(pos_buf, nullptr, 10);
                        const long len_ms = std::wcstol(len_buf, nullptr, 10);
                        if (len_ms > 500 && pos_ms >= (len_ms - 350)) {
                            need_restart = true;
                        }
                    }
                }
                if (need_restart) {
                    if (SafeMciCommandOnWorker(L"play hd2_proximity_alert from 0") != 0u) {
                        CloseMainOnWorker();
                        prox_mci_live.store(false, std::memory_order_release);
                    }
                }
            } else {
                CloseMainOnWorker();
                prox_mci_live.store(false, std::memory_order_release);
            }
        }
        if (mci_tail_open_) {
            wchar_t mode_buf[64]{};
            if (SafeMciCommandOnWorker(L"status pa_tail mode", mode_buf, 63u) == 0u) {
                if (FindSubstrInsensitiveW(mode_buf, L"stopped") != nullptr) {
                    CloseTailOnWorker();
                }
            }
        }
    }

    static DWORD WINAPI ThreadProc(LPVOID param) noexcept {
        auto* self = static_cast<AsyncAudioWorker*>(param);
        if (self == nullptr) {
            return 0u;
        }
        for (;;) {
            Cmd cmd{};
            bool has_cmd = false;
            ::EnterCriticalSection(&self->cs_);
            while (!self->stopping_ && self->count_ == 0u) {
                const DWORD wait_ms = self->wave_playing_
                    ? 50u
                    : ((self->mci_main_open_ || self->mci_tail_open_ || self->retired_streams_ != nullptr)
                           ? 250u
                           : INFINITE);
                if (!::SleepConditionVariableCS(&self->cv_, &self->cs_, wait_ms)) {
                    if (::GetLastError() == ERROR_TIMEOUT) {
                        break;
                    }
                }
            }
            if (self->stopping_) {
                ::LeaveCriticalSection(&self->cs_);
                break;
            }
            if (self->count_ > 0u) {
                cmd           = self->queue_[self->head_];
                self->head_   = (self->head_ + 1u) % kQueueCap;
                --self->count_;
                has_cmd = true;
            }
            ::LeaveCriticalSection(&self->cs_);

            if (!self->IsEpochCurrent()) {
                break;
            }

            if (has_cmd) {
                self->ExecuteCmdOnWorker(cmd);
                if (self->wave_playing_) {
                    self->PumpWaveOutOnWorker();
                }
            } else {
                self->PollMciLoopOnWorker();
            }
        }
        // 线程退出前关闭自有 HWAVEOUT 流与退役节点；仅当仍为当前 Epoch 时才清理全局 MCI/PlaySound 并恢复进程音量
        self->StopAllOnWorker();

        // 无锁交接清理所有权并释放自身 DLL 引用（正常退出由调用方 delete；超时分离由本线程自清后再安全退出）
        const HMODULE mod_to_free = self->self_mod_;
        self->self_mod_ = nullptr;
        const std::uint32_t prev = self->cleanup_owner_.exchange(1u, std::memory_order_acq_rel);
        if (prev == 2u) {
            if (self->sync_inited_) {
                ::DeleteCriticalSection(&self->cs_);
                self->sync_inited_ = false;
            }
            delete self;
        }
        if (mod_to_free != nullptr) {
            ::FreeLibraryAndExitThread(mod_to_free, 0u);
        }
        return 0u;
    }
#endif // defined(_WIN32)
};

// ============================================================================
// 7. TacticalActionsManager 公开与内部方法实现
// ============================================================================

TacticalActionsManager::~TacticalActionsManager() noexcept {
    Shutdown();
}

void TacticalActionsManager::SetAudioMutedForTesting(bool muted) noexcept {
    AudioMutedFlag().store(muted, std::memory_order_release);
}

bool TacticalActionsManager::IsAudioMutedForTesting() noexcept {
    return AudioMutedFlag().load(std::memory_order_acquire);
}

void TacticalActionsManager::SetInputInjectionMutedForTesting(bool muted) noexcept {
    InputInjectionMutedFlag().store(muted, std::memory_order_release);
}

bool TacticalActionsManager::IsInputInjectionMutedForTesting() noexcept {
    return InputInjectionMutedFlag().load(std::memory_order_acquire);
}

void TacticalActionsManager::SetScanKeySenderForTesting(ScanKeySenderFn fn) noexcept {
    ScanKeySenderHook().store(fn, std::memory_order_release);
}

void TacticalActionsManager::SetForegroundOverrideForTesting(int state) noexcept {
    const int normalized = (state < 0) ? -1 : (state > 0 ? 1 : 0);
    ForegroundOverrideFlag().store(normalized, std::memory_order_release);
    ForegroundCachePacked().store(0u, std::memory_order_release);
}

void TacticalActionsManager::SetEagleKeyBindingsForTesting(
    std::uint16_t open_scan,
    bool open_toggle,
    std::uint16_t up_scan,
    std::uint16_t right_scan,
    std::uint16_t down_scan,
    std::uint16_t left_scan) noexcept {
    auto& ov = EagleKeyBindOverride();
    if (open_scan == 0u && up_scan == 0u && right_scan == 0u && down_scan == 0u && left_scan == 0u) {
        ov.active.store(false, std::memory_order_release);
        return;
    }
    ov.open_scan.store(open_scan != 0u ? open_scan : kScanCode_LeftCtrl, std::memory_order_relaxed);
    ov.open_toggle.store(open_toggle, std::memory_order_relaxed);
    ov.up_scan.store(up_scan != 0u ? up_scan : kScanCode_KeyW, std::memory_order_relaxed);
    ov.right_scan.store(right_scan != 0u ? right_scan : kScanCode_KeyD, std::memory_order_relaxed);
    ov.down_scan.store(down_scan != 0u ? down_scan : kScanCode_KeyS, std::memory_order_relaxed);
    ov.left_scan.store(left_scan != 0u ? left_scan : kScanCode_KeyA, std::memory_order_relaxed);
    ov.active.store(true, std::memory_order_release);
}

std::size_t TacticalActionsManager::GetPendingReleaseScanKeyCountForTesting() const noexcept {
    std::size_t n = 0u;
    for (std::size_t i = 0u; i < held_scancode_count_; ++i) {
        if (held_scancodes_[i].pending_release) {
            ++n;
        }
    }
    return n;
}

bool TacticalActionsManager::HasPendingScanKeyReleases() const noexcept {
    for (std::size_t i = 0u; i < held_scancode_count_; ++i) {
        if (held_scancodes_[i].pending_release) {
            return true;
        }
    }
    return false;
}

bool TacticalActionsManager::IsAudioWorkerRunningForTesting() const noexcept {
#if defined(_WIN32)
    return audio_worker_ != nullptr && audio_worker_->running_;
#else
    return false;
#endif
}

std::uint64_t TacticalActionsManager::GetProxAudioAckSeqForTesting() const noexcept {
#if defined(_WIN32)
    return (audio_worker_ != nullptr) ? audio_worker_->prox_ack_seq.load(std::memory_order_acquire) : 0u;
#else
    return prox_mci_req_seq_;
#endif
}

std::size_t TacticalActionsManager::GetRetiredWaveOutStreamCountForTesting() const noexcept {
#if defined(_WIN32)
    return (audio_worker_ != nullptr) ? audio_worker_->retired_stream_count.load(std::memory_order_acquire) : 0u;
#else
    return 0u;
#endif
}

std::size_t TacticalActionsManager::GetLoadedProximityPcmBytesForTesting() const noexcept {
#if defined(_WIN32)
    return (audio_worker_ != nullptr) ? audio_worker_->loaded_pcm_bytes.load(std::memory_order_acquire) : 0u;
#else
    return 0u;
#endif
}

bool TacticalActionsManager::IsProximityNormalPcmLoadedForTesting() const noexcept {
#if defined(_WIN32)
    return (audio_worker_ != nullptr) && audio_worker_->normal_pcm_loaded.load(std::memory_order_acquire);
#else
    return false;
#endif
}

bool TacticalActionsManager::IsProximityBossPcmLoadedForTesting() const noexcept {
#if defined(_WIN32)
    return (audio_worker_ != nullptr) && audio_worker_->boss_pcm_loaded.load(std::memory_order_acquire);
#else
    return false;
#endif
}

std::uint64_t TacticalActionsManager::GetProxPcmOpAckSeqForTesting() const noexcept {
#if defined(_WIN32)
    return (audio_worker_ != nullptr) ? audio_worker_->prox_pcm_op_ack_seq.load(std::memory_order_acquire) : 0u;
#else
    return prox_pcm_op_req_seq_;
#endif
}

void TacticalActionsManager::SetForceWaveOutOpenFailForTesting(bool force_fail) noexcept {
    ForceWaveOutOpenFailFlag().store(force_fail, std::memory_order_release);
}

void TacticalActionsManager::SetForceProxPlayFailForTesting(bool force_fail) noexcept {
    ForceProxPlayFailFlag().store(force_fail, std::memory_order_release);
}

std::uint32_t TacticalActionsManager::GetBuiltinBeepCountForTesting() noexcept {
    return BuiltinBeepCountFlag().load(std::memory_order_acquire);
}

void TacticalActionsManager::ResetBuiltinBeepCountForTesting() noexcept {
    BuiltinBeepCountFlag().store(0u, std::memory_order_release);
}

TacticalActionsManager::AsyncAudioWorker* TacticalActionsManager::EnsureAudioWorker() noexcept {
#if defined(_WIN32)
    if (AudioMutedFlag().load(std::memory_order_relaxed)) {
        return nullptr;
    }
    if (audio_worker_ == nullptr) {
        audio_worker_ = new (std::nothrow) AsyncAudioWorker{};
        if (audio_worker_ == nullptr) {
            return nullptr;
        }
    }
    if (!audio_worker_->running_) {
        if (!audio_worker_->Start()) {
            return nullptr;
        }
    }
    return audio_worker_;
#else
    return nullptr;
#endif
}

void TacticalActionsManager::StopAndJoinAudioWorker() noexcept {
#if defined(_WIN32)
    if (audio_worker_ != nullptr) {
        if (audio_worker_->StopAndJoin()) {
            delete audio_worker_;
        }
        audio_worker_ = nullptr;
    }
#endif
    prox_warmed_mask_ = 0u;
}

bool TacticalActionsManager::AcquireSuiteAction(SuiteActionOwner who) noexcept {
    if (action_owner_ == who) {
        return true;
    }
    if (action_owner_ != SuiteActionOwner::None) {
        return false;
    }
    if (elapsed_sec_ < action_cooldown_until_) {
        return false;
    }
    action_owner_ = who;
    return true;
}

void TacticalActionsManager::ReleaseSuiteAction(SuiteActionOwner who) noexcept {
    if (action_owner_ == who) {
        action_owner_          = SuiteActionOwner::None;
        action_cooldown_until_ = elapsed_sec_ + 0.25; // 原版 0.25s 跨模块动作互斥冷却
    }
}

bool TacticalActionsManager::PressManagedScanKey(std::uint16_t scan_code) noexcept {
#if defined(_WIN32)
    // 若台账中仍有尚未释放成功的按键，禁止叠加按下新键，先等待排空
    if (scan_code == 0u || HasPendingScanKeyReleases()) {
        return false;
    }
    if (!SendHardwareScanKey(scan_code, /*key_up=*/false)) {
        return false;
    }
    for (std::size_t i = 0u; i < held_scancode_count_; ++i) {
        if (held_scancodes_[i].scan_code == scan_code) {
            held_scancodes_[i].pending_release = false;
            return true;
        }
    }
    if (held_scancode_count_ < kMaxHeldScanCodes) {
        held_scancodes_[held_scancode_count_++] = ManagedScanKey{scan_code, false};
    }
    return true;
#else
    (void)scan_code;
    return false;
#endif
}

void TacticalActionsManager::EraseHeldScanKeyAt(std::size_t index) noexcept {
    if (index >= held_scancode_count_) {
        return;
    }
    for (std::size_t j = index + 1u; j < held_scancode_count_; ++j) {
        held_scancodes_[j - 1u] = held_scancodes_[j];
    }
    held_scancodes_[--held_scancode_count_] = ManagedScanKey{};
}

void TacticalActionsManager::SyncHeldFlagsFromLedger() noexcept {
    // 按当前真实台账同步状态机标志位：仅确认台账已移除时才清零对应按下态
    auto is_still_held = [&](std::uint16_t sc) noexcept -> bool {
        if (sc == 0u) {
            return false;
        }
        for (std::size_t i = 0u; i < held_scancode_count_; ++i) {
            if (held_scancodes_[i].scan_code == sc) {
                return true;
            }
        }
        return false;
    };
    if (key5_pressed_ && !is_still_held(kScanCode_Key5)) {
        key5_pressed_    = false;
        key5_release_at_ = 0.0;
    }
    if (eagle_ctrl_down_ && !is_still_held(eagle_open_scan_)) {
        eagle_ctrl_down_ = false;
    }
    if (eagle_held_dir_scan_ != 0u && !is_still_held(eagle_held_dir_scan_)) {
        eagle_held_dir_scan_ = 0u;
    }
    if (!eagle_job_active_ && !eagle_ctrl_down_ && eagle_held_dir_scan_ == 0u) {
        ReleaseSuiteAction(SuiteActionOwner::Eagle);
    }
    if (!key5_pressed_ && !supply_pending_) {
        ReleaseSuiteAction(SuiteActionOwner::Supply);
    }
}

bool TacticalActionsManager::ReleaseManagedScanKey(std::uint16_t scan_code) noexcept {
    if (scan_code == 0u) {
        return true;
    }
#if defined(_WIN32)
    const bool sent = SendHardwareScanKey(scan_code, /*key_up=*/true);
#else
    const bool sent = true;
#endif
    if (sent) {
        for (std::size_t i = 0u; i < held_scancode_count_; ++i) {
            if (held_scancodes_[i].scan_code == scan_code) {
                EraseHeldScanKeyAt(i);
                break;
            }
        }
        return true;
    }

    // KeyUp 发送失败（如 UIPI 完整级别拦截或系统暂拒）：严禁清零台账！保留待释放标记供后续帧持续重试
    for (std::size_t i = 0u; i < held_scancode_count_; ++i) {
        if (held_scancodes_[i].scan_code == scan_code) {
            held_scancodes_[i].pending_release = true;
            return false;
        }
    }
    if (held_scancode_count_ < kMaxHeldScanCodes) {
        held_scancodes_[held_scancode_count_++] = ManagedScanKey{scan_code, true};
    }
    return false;
}

bool TacticalActionsManager::RetryPendingScanKeyReleases() noexcept {
    bool all_released = true;
    // 逆序重试全部 pending_release 扫描码（保证方向键先于 Ctrl 释放）；仅成功发送时才移出台账
    for (std::size_t idx = held_scancode_count_; idx > 0u; --idx) {
        const std::size_t i = idx - 1u;
        if (!held_scancodes_[i].pending_release) {
            continue;
        }
        const std::uint16_t sc = held_scancodes_[i].scan_code;
#if defined(_WIN32)
        const bool sent = (sc == 0u) || SendHardwareScanKey(sc, /*key_up=*/true);
#else
        const bool sent = true;
        (void)sc;
#endif
        if (sent) {
            EraseHeldScanKeyAt(i);
        } else {
            all_released = false;
        }
    }

    SyncHeldFlagsFromLedger();
    return all_released;
}

bool TacticalActionsManager::RetryManagedKeyReleasesWithBackoff(int max_attempts) noexcept {
    if (!HasPendingScanKeyReleases()) {
        return true;
    }

    // 卸载/中止阶段带短暂退避的有上限重试（SwitchToThread + Sleep(1)，绝不永久阻塞）
    for (int attempt = 0; attempt < max_attempts && HasPendingScanKeyReleases(); ++attempt) {
#if defined(_WIN32)
        if (attempt < 4) {
            ::SwitchToThread();
        } else {
            ::Sleep(1u);
        }

        const bool use_direct_os_path =
            (ScanKeySenderHook().load(std::memory_order_acquire) == nullptr) &&
            !InputInjectionMutedFlag().load(std::memory_order_relaxed);
        if (use_direct_os_path) {
            INPUT       batch[kMaxHeldScanCodes]{};
            std::size_t batch_idx[kMaxHeldScanCodes]{};
            bool        confirmed_release[kMaxHeldScanCodes]{};
            UINT        batch_cnt = 0u;

            for (std::size_t idx = held_scancode_count_; idx > 0u; --idx) {
                const std::size_t i = idx - 1u;
                if (!held_scancodes_[i].pending_release) {
                    continue;
                }
                const std::uint16_t sc = held_scancodes_[i].scan_code;
                batch_idx[batch_cnt]   = i;
                if (sc == 0u) {
                    confirmed_release[batch_cnt] = true;
                    ++batch_cnt;
                    continue;
                }
                const bool is_ext = ((sc & 0xFF00u) == 0xE000u);
                batch[batch_cnt].type       = INPUT_KEYBOARD;
                batch[batch_cnt].ki.wVk     = 0u;
                batch[batch_cnt].ki.wScan   = static_cast<WORD>(sc & 0x00FFu);
                batch[batch_cnt].ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP |
                    (is_ext ? KEYEVENTF_EXTENDEDKEY : 0u);
                ++batch_cnt;
            }

            if (batch_cnt > 0u) {
                INPUT send_buf[kMaxHeldScanCodes]{};
                std::size_t send_map[kMaxHeldScanCodes]{};
                UINT        send_cnt = 0u;
                for (UINT k = 0u; k < batch_cnt; ++k) {
                    if (!confirmed_release[k]) {
                        send_buf[send_cnt] = batch[k];
                        send_map[send_cnt] = k;
                        ++send_cnt;
                    }
                }
                UINT sent = 0u;
                if (send_cnt > 0u) {
                    sent = ::SendInput(send_cnt, send_buf, static_cast<int>(sizeof(INPUT)));
                    const UINT ok_cnt = (sent < send_cnt) ? sent : send_cnt;
                    for (UINT s = 0u; s < ok_cnt; ++s) {
                        confirmed_release[send_map[s]] = true;
                    }
                }
                // 仅当 SendInput 接受抬键 OR OS GetAsyncKeyState 确认该键物理弹起时，才移出台账
                for (UINT k = 0u; k < batch_cnt; ++k) {
                    if (!confirmed_release[k]) {
                        const std::uint16_t sc = held_scancodes_[batch_idx[k]].scan_code;
                        if (IsScanKeyPhysicallyUpWin32(sc)) {
                            confirmed_release[k] = true;
                        }
                    }
                }
                // batch_idx 严格按降序收集，逐项删除不会改变更小下标的位置
                for (UINT k = 0u; k < batch_cnt; ++k) {
                    if (confirmed_release[k]) {
                        EraseHeldScanKeyAt(batch_idx[k]);
                    }
                }
                SyncHeldFlagsFromLedger();
            }
            continue;
        }
#endif
        if (RetryPendingScanKeyReleases()) {
            break;
        }
    }

    return !HasPendingScanKeyReleases();
}

bool TacticalActionsManager::ReleaseAllManagedScanKeys() noexcept {
    // 兜底把任何状态机标志位对应的扫描码也纳入台账，避免绕过台账残留按下态
    auto ensure_in_ledger = [&](std::uint16_t sc) noexcept {
        if (sc == 0u) {
            return;
        }
        for (std::size_t i = 0u; i < held_scancode_count_; ++i) {
            if (held_scancodes_[i].scan_code == sc) {
                held_scancodes_[i].pending_release = true;
                return;
            }
        }
        if (held_scancode_count_ < kMaxHeldScanCodes) {
            held_scancodes_[held_scancode_count_++] = ManagedScanKey{sc, true};
        }
    };

    for (std::size_t i = 0u; i < held_scancode_count_; ++i) {
        held_scancodes_[i].pending_release = true;
    }
    if (eagle_ctrl_down_) {
        ensure_in_ledger(eagle_open_scan_);
    }
    if (eagle_held_dir_scan_ != 0u) {
        ensure_in_ledger(eagle_held_dir_scan_);
    }
    if (key5_pressed_) {
        ensure_in_ledger(kScanCode_Key5);
    }

    // 立即终止新的步进序列，绝不再产生新 KeyDown
    eagle_job_active_      = false;
    eagle_open_tap_held_   = false;
    eagle_open_menu_waited_= false;
    eagle_code_len_        = 0u;
    eagle_code_idx_        = 0u;
    if (key5_pressed_) {
        key5_release_at_ = 0.0;
    }

    return RetryPendingScanKeyReleases();
}

void TacticalActionsManager::ReleasePendingKey5IfDue(bool force_now) noexcept {
    if (!key5_pressed_) {
        return;
    }
    if (!force_now && elapsed_sec_ < key5_release_at_) {
        return;
    }
    if (ReleaseManagedScanKey(kScanCode_Key5)) {
        key5_pressed_    = false;
        key5_release_at_ = 0.0;
    } else {
        // KeyUp 失败：保持 key5_pressed_=true 与立即到期，等待下帧重发
        key5_release_at_ = 0.0;
    }
}

void TacticalActionsManager::AbortEagleInputSequence() noexcept {
    eagle_job_active_       = false;
    eagle_open_tap_held_    = false;
    eagle_open_menu_waited_ = false;
    eagle_code_len_         = 0u;
    eagle_code_idx_         = 0u;
    if (eagle_held_dir_scan_ != 0u) {
        if (ReleaseManagedScanKey(eagle_held_dir_scan_)) {
            eagle_held_dir_scan_ = 0u;
        }
    }
    if (eagle_ctrl_down_) {
        if (ReleaseManagedScanKey(eagle_open_scan_)) {
            eagle_ctrl_down_ = false;
        }
    }
    if (!eagle_ctrl_down_ && eagle_held_dir_scan_ == 0u) {
        ReleaseSuiteAction(SuiteActionOwner::Eagle);
    }
}

bool ReadPlayerStratagemsByPeerIdInternal(
    std::uint64_t peer_id,
    StratagemSlotSnapshot (&out_slots)[kMaxStratagemSlots],
    bool* out_eagle_rearming,
    float* out_eagle_rearm_rem_sec,
    bool* out_has_rearm_row,
    StratagemSlotSnapshot* opt_all_slots,
    std::size_t opt_all_cap,
    std::size_t* opt_all_count) noexcept {
    for (std::size_t i = 0u; i < kMaxStratagemSlots; ++i) {
        out_slots[i] = StratagemSlotSnapshot{};
    }
    if (out_eagle_rearming != nullptr) {
        *out_eagle_rearming = false;
    }
    if (out_eagle_rearm_rem_sec != nullptr) {
        *out_eagle_rearm_rem_sec = 0.0f;
    }
    if (out_has_rearm_row != nullptr) {
        *out_has_rearm_row = false;
    }
    if (opt_all_count != nullptr) {
        *opt_all_count = 0u;
    }

    if (GetGameDllBase() == 0u) {
        return false;
    }

    std::uintptr_t strat_root = 0;
    if (!SafeReadGameGlobalPtr(tactical_rva::kStratagemGlobalRootPtr, strat_root)) {
        return false;
    }

    const std::uint32_t holder_count =
        SafeReadValue<std::uint32_t>(strat_root + kStratRoot_HolderCountOffset, 0u);
    if (holder_count == 0u || holder_count > kStratRoot_MaxHolders) {
        return false;
    }

    std::uint64_t clock_before = 0ULL;
    if (!ReadGameClockMicros(clock_before)) {
        return false;
    }

    std::uintptr_t matched_holder = 0;
    for (std::uint32_t h = 0u; h < holder_count; ++h) {
        const std::uintptr_t holder_addr =
            strat_root + static_cast<std::uintptr_t>(h) * kStratHolder_Stride;
        const std::uint64_t holder_peer =
            SafeReadValue<std::uint64_t>(holder_addr + kStratHolder_PeerIdOffset, 0ULL);
        if (peer_id != 0ULL) {
            if (holder_peer == peer_id) {
                matched_holder = holder_addr;
                break;
            }
        } else if (holder_count == 1u) {
            matched_holder = holder_addr;
            break;
        }
    }

    if (matched_holder == 0u) {
        return false;
    }

    const std::uintptr_t info_table_base = ResolveGameRva(tactical_rva::kStratagemInfoPtrTable);
    const std::uint64_t matched_peer =
        SafeReadValue<std::uint64_t>(matched_holder + kStratHolder_PeerIdOffset, peer_id);
    if (!ParseHolderStratagemState(
            matched_holder + kStratHolder_StateOffset,
            clock_before,
            info_table_base,
            strat_root,
            matched_peer,
            out_slots,
            out_eagle_rearming,
            out_eagle_rearm_rem_sec,
            out_has_rearm_row,
            opt_all_slots,
            opt_all_cap,
            opt_all_count)) {
        for (std::size_t i = 0u; i < kMaxStratagemSlots; ++i) {
            out_slots[i] = StratagemSlotSnapshot{};
        }
        if (opt_all_count != nullptr) {
            *opt_all_count = 0u;
        }
        return false;
    }

    std::uint64_t clock_after = 0ULL;
    if (!ReadGameClockMicros(clock_after) ||
        clock_after < clock_before ||
        (clock_after - clock_before) > 200000ULL) {
        for (std::size_t i = 0u; i < kMaxStratagemSlots; ++i) {
            out_slots[i] = StratagemSlotSnapshot{};
        }
        if (out_eagle_rearming != nullptr) {
            *out_eagle_rearming = false;
        }
        if (out_eagle_rearm_rem_sec != nullptr) {
            *out_eagle_rearm_rem_sec = 0.0f;
        }
        if (out_has_rearm_row != nullptr) {
            *out_has_rearm_row = false;
        }
        if (opt_all_count != nullptr) {
            *opt_all_count = 0u;
        }
        return false;
    }

    return true;
}

bool TacticalActionsManager::ReadPlayerStratagemsByPeerId(
    std::uint64_t peer_id,
    StratagemSlotSnapshot (&out_slots)[kMaxStratagemSlots],
    bool* out_eagle_rearming,
    float* out_eagle_rearm_rem_sec,
    bool* out_has_rearm_row) noexcept {
    return ReadPlayerStratagemsByPeerIdInternal(
        peer_id,
        out_slots,
        out_eagle_rearming,
        out_eagle_rearm_rem_sec,
        out_has_rearm_row,
        nullptr,
        0u,
        nullptr);
}

bool TacticalActionsManager::ReadSquadStratagems(WorldHudFrameSnapshot& io_snapshot) noexcept {
    return ReadSquadStratagems(io_snapshot, nullptr);
}

bool TacticalActionsManager::ReadSquadStratagems(
    WorldHudFrameSnapshot& io_snapshot,
    LocalStratagemExtras* out_local_extras) noexcept {
    if (out_local_extras != nullptr) {
        out_local_extras->found               = false;
        out_local_extras->eagle_rearming      = false;
        out_local_extras->eagle_rearm_rem_sec = 0.0f;
        out_local_extras->has_rearm_row       = false;
        out_local_extras->all_slots_count     = 0u;
    }

    if (GetGameDllBase() == 0u || io_snapshot.squad_count <= 0) {
        return false;
    }

    std::uintptr_t strat_root = 0;
    if (!SafeReadGameGlobalPtr(tactical_rva::kStratagemGlobalRootPtr, strat_root)) {
        return false;
    }

    const std::uint32_t holder_count =
        SafeReadValue<std::uint32_t>(strat_root + kStratRoot_HolderCountOffset, 0u);
    if (holder_count == 0u || holder_count > kStratRoot_MaxHolders) {
        return false;
    }

    std::uint64_t clock_before = 0ULL;
    if (!ReadGameClockMicros(clock_before)) {
        return false;
    }

    std::uint64_t slot_peers[kMaxSquadMembers]{};
    std::uint64_t local_user_peer = 0ULL;
    ResolveSquadSlotPeerIds(slot_peers, &local_user_peer);

    // 单次遍历 holder 表缓存所有 holder_peer 到栈上，消除 4 名成员 O(4 * holder_count) 重复内存读取
    std::uint64_t holder_peers[kStratRoot_MaxHolders]{};
    for (std::uint32_t h = 0u; h < holder_count; ++h) {
        const std::uintptr_t holder_addr =
            strat_root + static_cast<std::uintptr_t>(h) * kStratHolder_Stride;
        holder_peers[h] = SafeReadValue<std::uint64_t>(holder_addr + kStratHolder_PeerIdOffset, 0ULL);
    }

    const std::uintptr_t info_table_base = ResolveGameRva(tactical_rva::kStratagemInfoPtrTable);

    StratagemSlotSnapshot staged[kMaxSquadMembers][kMaxStratagemSlots]{};
    bool                  staged_ok[kMaxSquadMembers]{};
    bool                  any_ok = false;

    // 单遍同次顺带暂存本机扩展槽与飞鹰重装行状态，彻底消除第二遍 ReadPlayerStratagemsByPeerIdInternal 扫描！
    StratagemSlotSnapshot staged_local_all[kMaxReadyTrackSlots]{};
    std::size_t           staged_local_all_cnt = 0u;
    bool                  staged_local_found   = false;
    bool                  staged_rearming      = false;
    float                 staged_rearm_cd      = 0.0f;
    bool                  staged_has_rearm_row = false;
    bool                  captured_local_slot  = false;

    for (std::size_t s = 0u; s < kMaxSquadMembers; ++s) {
        if (!io_snapshot.squad[s].valid) {
            continue;
        }
        const bool is_local_slot = io_snapshot.squad[s].is_local;
        std::uint64_t target_peer = io_snapshot.squad[s].peer_id;
        if (target_peer == 0ULL) {
            if (io_snapshot.squad[s].slot_index >= 0 &&
                static_cast<std::size_t>(io_snapshot.squad[s].slot_index) < kMaxSquadMembers) {
                target_peer = slot_peers[io_snapshot.squad[s].slot_index];
            }
            if (target_peer == 0ULL) {
                target_peer = slot_peers[s];
            }
            if (target_peer == 0ULL && is_local_slot) {
                target_peer = local_user_peer;
            }
        }

        std::uintptr_t matched_holder = 0u;
        std::uint64_t  matched_peer   = target_peer;
        for (std::uint32_t h = 0u; h < holder_count; ++h) {
            const std::uintptr_t holder_addr =
                strat_root + static_cast<std::uintptr_t>(h) * kStratHolder_Stride;
            if (target_peer != 0ULL) {
                if (holder_peers[h] == target_peer) {
                    matched_holder = holder_addr;
                    matched_peer   = holder_peers[h];
                    break;
                }
            } else if (is_local_slot && holder_count == 1u) {
                matched_holder = holder_addr;
                matched_peer   = holder_peers[h];
                break;
            }
        }

        if (matched_holder == 0u) {
            continue;
        }

        const bool capture_extras_here =
            (out_local_extras != nullptr) && is_local_slot && !captured_local_slot;
        const std::size_t all_cap =
            capture_extras_here && (out_local_extras->all_slots != nullptr)
                ? std::min(out_local_extras->all_slots_cap, kMaxReadyTrackSlots)
                : 0u;

        if (ParseHolderStratagemState(
                matched_holder + kStratHolder_StateOffset,
                clock_before,
                info_table_base,
                strat_root,
                matched_peer,
                staged[s],
                capture_extras_here ? &staged_rearming : nullptr,
                capture_extras_here ? &staged_rearm_cd : nullptr,
                capture_extras_here ? &staged_has_rearm_row : nullptr,
                (capture_extras_here && all_cap > 0u) ? staged_local_all : nullptr,
                all_cap,
                (capture_extras_here && all_cap > 0u) ? &staged_local_all_cnt : nullptr)) {
            staged_ok[s] = true;
            any_ok       = true;
            if (capture_extras_here) {
                staged_local_found  = true;
                captured_local_slot = true;
            }
        }
    }

    if (!any_ok) {
        return false;
    }

    std::uint64_t clock_after = 0ULL;
    if (!ReadGameClockMicros(clock_after) ||
        clock_after < clock_before ||
        (clock_after - clock_before) > 200000ULL) {
        return false;
    }

    for (std::size_t s = 0u; s < kMaxSquadMembers; ++s) {
        if (staged_ok[s]) {
            for (std::size_t k = 0u; k < kMaxStratagemSlots; ++k) {
                io_snapshot.squad[s].stratagems[k] = staged[s][k];
            }
        }
    }
    if (out_local_extras != nullptr && staged_local_found) {
        out_local_extras->found               = true;
        out_local_extras->eagle_rearming      = staged_rearming;
        out_local_extras->eagle_rearm_rem_sec = staged_rearm_cd;
        out_local_extras->has_rearm_row       = staged_has_rearm_row;
        if (out_local_extras->all_slots != nullptr) {
            const std::size_t copy_n = std::min(staged_local_all_cnt, out_local_extras->all_slots_cap);
            for (std::size_t i = 0u; i < copy_n; ++i) {
                out_local_extras->all_slots[i] = staged_local_all[i];
            }
            out_local_extras->all_slots_count = copy_n;
        }
    }
    return true;
}

void TacticalActionsManager::PlayHeavyMilestoneChime(float volume_0_1) noexcept {
#if defined(_WIN32)
    if (AudioMutedFlag().load(std::memory_order_relaxed)) {
        return;
    }
    if (elapsed_sec_ < next_heavy_chime_time_) {
        return;
    }
    const float clamped = std::isfinite(volume_0_1) ? std::clamp(volume_0_1, 0.0f, 1.0f) : 0.65f;
    const int   vol_pct = static_cast<int>(std::lround(clamped * 100.0f));
    if (vol_pct <= 0) {
        return;
    }
    if (AsyncAudioWorker* worker = EnsureAudioWorker(); worker != nullptr) {
        AsyncAudioWorker::Cmd cmd{};
        cmd.kind      = AsyncAudioWorker::CmdKind::PlayHeavyChime;
        cmd.wav_flags = sfx::kHeavyChimeFlags;
        cmd.param_a   = vol_pct;
        if (worker->Enqueue(cmd)) {
            next_heavy_chime_time_ = elapsed_sec_ + static_cast<double>(sfx::kHeavyChimeMinGap);
        }
    }
#else
    (void)volume_0_1;
#endif
}

void TacticalActionsManager::PlayStratagemReadySnap() noexcept {
#if defined(_WIN32)
    if (AudioMutedFlag().load(std::memory_order_relaxed)) {
        return;
    }
    if (AsyncAudioWorker* worker = EnsureAudioWorker(); worker != nullptr) {
        const sfx::WavView snap_wav = sfx::ReadySnapWav();
        AsyncAudioWorker::Cmd cmd{};
        cmd.kind      = AsyncAudioWorker::CmdKind::PlayMemoryWav;
        cmd.wav_ptr   = snap_wav.data;
        cmd.wav_flags = sfx::kReadySnapMemoryFlags;
        (void)worker->Enqueue(cmd);
    }
#endif
}

void TacticalActionsManager::PlayTestProximitySound(bool is_boss, const Settings& cfg) noexcept {
    if (!cfg.master.audio_enabled || AudioMutedFlag().load(std::memory_order_relaxed)) {
        if (prox_is_test_preview_ || test_prox_audio_remaining_sec_ > 0.0f) {
            StopProxMciDevice();
        }
        RefreshProximityAudioDiagnostics(cfg);
        return;
    }

    const int test_vol = std::clamp(cfg.proximity.alarm_volume_pct, 0, 100);
    if (test_vol <= 0) {
        if (prox_is_test_preview_ || test_prox_audio_remaining_sec_ > 0.0f) {
            StopProxMciDevice();
        }
        RefreshProximityAudioDiagnostics(cfg);
        return;
    }

    const ProxTrackKind target_kind = is_boss ? ProxTrackKind::Boss : ProxTrackKind::Normal;
    prox_watchdog_latched_         = false;
    prox_is_test_preview_          = true;
    test_prox_audio_remaining_sec_ = 2.5f;
    prox_phase_                    = ProxPlayPhase::Playing;
    prox_hold_elapsed_sec_         = 0.0f;
    prox_fade_elapsed_sec_         = 0.0f;

#if defined(_WIN32)
    const int vol_mode = std::clamp(cfg.proximity.volume_mode, 0, 2);

    if (vol_mode != 2 && prox_volume_overridden_) {
        RestoreProxProcessVolume();
    }

    if (AsyncAudioWorker* worker = EnsureAudioWorker(); worker != nullptr) {
        AsyncAudioWorker::Cmd cmd{};
        cmd.kind       = AsyncAudioWorker::CmdKind::StartProxTrack;
        cmd.prox_track = target_kind;
        cmd.param_a    = test_vol;
        // bit8=仅在内外均无真WAV时兜底提示音, bit9=同轨时强制从头重播并清理淡出残态
        cmd.param_b    = (vol_mode & 0xFF) | (1 << 8) | (1 << 9);
        cmd.seq_id     = ++prox_mci_req_seq_;
        if (worker->Enqueue(cmd)) {
            prox_warmed_mask_        |= is_boss ? kProxTrackMaskBoss : kProxTrackMaskNormal;
            prox_using_mci_           = false;
            prox_using_playsound_     = false;
            prox_mci_pending_         = true;
            prox_tail_playing_        = false;
            prox_active_track_        = target_kind;
            prox_active_since_        = elapsed_sec_;
            prox_last_sent_vol_pct_   = test_vol;
            prox_last_sent_vol_mode_  = vol_mode;
            prox_last_vol_track_      = target_kind;
            if (vol_mode == 2) {
                prox_volume_overridden_ = true;
            }
            RefreshProximityAudioDiagnostics(cfg);
            return;
        }
    }

    prox_using_mci_                = false;
    prox_using_playsound_          = false;
    prox_mci_pending_              = false;
    prox_is_test_preview_          = false;
    test_prox_audio_remaining_sec_ = 0.0f;
    prox_active_track_             = ProxTrackKind::None;
    prox_phase_                    = ProxPlayPhase::Idle;
#else
    prox_active_track_             = target_kind;
#endif
    RefreshProximityAudioDiagnostics(cfg);
}

void TacticalActionsManager::PlayTestHeavyNoticeChime(const Settings& cfg) noexcept {
#if defined(_WIN32)
    if (!cfg.master.audio_enabled || AudioMutedFlag().load(std::memory_order_relaxed)) {
        return;
    }
    // 真实遵循音量百分比：0 = 静音，1..100 按实测设置缩放
    float vol = 0.0f;
    if (std::isfinite(cfg.kill.heavy_notice_volume) && std::isfinite(cfg.kill.heavy_notice_volume_pct)) {
        if (cfg.kill.heavy_notice_volume <= 0.0f || cfg.kill.heavy_notice_volume_pct <= 0.0f) {
            vol = 0.0f;
        } else if (std::fabs(cfg.kill.heavy_notice_volume - 0.65f) > 1e-4f &&
                   std::fabs(cfg.kill.heavy_notice_volume_pct - 65.0f) <= 1e-3f) {
            vol = cfg.kill.heavy_notice_volume;
        } else {
            vol = cfg.kill.heavy_notice_volume_pct * 0.01f;
        }
    }
    const int vol_pct = static_cast<int>(std::lround(std::clamp(vol, 0.0f, 1.0f) * 100.0f));
    if (vol_pct <= 0) {
        return;
    }

    if (AsyncAudioWorker* worker = EnsureAudioWorker(); worker != nullptr) {
        AsyncAudioWorker::Cmd cmd{};
        cmd.kind      = AsyncAudioWorker::CmdKind::PlayHeavyChime;
        cmd.wav_flags = sfx::kHeavyChimeFlags;
        cmd.param_a   = vol_pct;
        (void)worker->Enqueue(cmd);
    }
#else
    (void)cfg;
#endif
}

void TacticalActionsManager::PlayTestReadySnap(const Settings& cfg) noexcept {
#if defined(_WIN32)
    if (!cfg.master.audio_enabled || AudioMutedFlag().load(std::memory_order_relaxed)) {
        return;
    }
    PlayStratagemReadySnap();
#else
    (void)cfg;
#endif
}

void TacticalActionsManager::StepTestProximityPreviewTimer(
    const Settings& cfg,
    float safe_dt) noexcept {
    if (!prox_is_test_preview_) {
        return;
    }
    if (!cfg.master.audio_enabled || AudioMutedFlag().load(std::memory_order_relaxed)) {
        StopProxMciDevice();
        return;
    }
    if (safe_dt > 0.0f) {
        test_prox_audio_remaining_sec_ -= safe_dt;
    }
    if (test_prox_audio_remaining_sec_ <= 0.0f) {
        StopProxMciDevice();
    }
}

void TacticalActionsManager::ApplyProxProcessVolume(int target_pct, int volume_mode) noexcept {
#if defined(_WIN32)
    if (AudioMutedFlag().load(std::memory_order_relaxed)) {
        return;
    }
    const int  clamped_pct = std::clamp(target_pct, 0, 100);
    const int  clamped_mod = std::clamp(volume_mode, 0, 2);
    const bool is_fading   = (prox_phase_ == ProxPlayPhase::Fading);
    const int  pcm_gain_milli = (is_fading || clamped_mod == 2) ? (clamped_pct * 10) : 1000;
    if (AsyncAudioWorker* worker = EnsureAudioWorker(); worker != nullptr) {
        AsyncAudioWorker::Cmd cmd{};
        cmd.kind    = AsyncAudioWorker::CmdKind::SetProxVolume;
        cmd.param_a = clamped_pct;
        cmd.param_b = (clamped_mod & 0xFF) | (is_fading ? (1 << 10) : 0) | ((pcm_gain_milli & 0x7FF) << 12);
        if (worker->Enqueue(cmd)) {
            prox_volume_overridden_  = (clamped_mod == 2) || (clamped_mod == 1 && is_fading);
            prox_last_sent_vol_pct_  = clamped_pct;
            prox_last_sent_vol_mode_ = clamped_mod;
            prox_last_vol_track_     = prox_active_track_;
        }
    }
#else
    (void)target_pct;
    (void)volume_mode;
#endif
}

void TacticalActionsManager::RestoreProxProcessVolume() noexcept {
#if defined(_WIN32)
    if (!prox_volume_overridden_) {
        return;
    }
    if (audio_worker_ != nullptr && audio_worker_->running_) {
        AsyncAudioWorker::Cmd cmd{};
        cmd.kind = AsyncAudioWorker::CmdKind::RestoreProxVolume;
        (void)audio_worker_->Enqueue(cmd);
    }
    prox_volume_overridden_ = false;
#endif
}

void TacticalActionsManager::StopProxMciDevice() noexcept {
#if defined(_WIN32)
    if (audio_worker_ != nullptr && audio_worker_->running_ &&
        (prox_using_mci_ || prox_using_playsound_ || prox_mci_pending_ ||
         prox_tail_playing_ || prox_volume_overridden_ ||
         audio_worker_->prox_mci_live.load(std::memory_order_acquire))) {
        AsyncAudioWorker::Cmd cmd{};
        cmd.kind = AsyncAudioWorker::CmdKind::StopProxMci;
        (void)audio_worker_->Enqueue(cmd);
    }
#endif
    prox_using_mci_                = false;
    prox_using_playsound_          = false;
    prox_mci_pending_              = false;
    prox_last_sent_vol_pct_        = -1;
    prox_last_sent_vol_mode_       = -1;
    prox_last_vol_track_           = ProxTrackKind::None;
    prox_tail_playing_             = false;
    prox_volume_overridden_        = false;
    prox_is_test_preview_          = false;
    test_prox_audio_remaining_sec_ = 0.0f;
    prox_active_track_             = ProxTrackKind::None;
    prox_phase_                    = ProxPlayPhase::Idle;
    prox_hold_elapsed_sec_         = 0.0f;
    prox_fade_elapsed_sec_         = 0.0f;
    prox_active_since_             = 0.0;
}

void TacticalActionsManager::StopAllAudio() noexcept {
#if defined(_WIN32)
    if (audio_worker_ != nullptr && audio_worker_->running_) {
        AsyncAudioWorker::Cmd cmd{};
        cmd.kind = AsyncAudioWorker::CmdKind::StopAll;
        (void)audio_worker_->Enqueue(cmd);
        // StopAll 会取消挂起未执行的 WarmupProxPaths，立即按已实际加载的原子态回写 prox_warmed_mask_ 防失步
        prox_warmed_mask_ = static_cast<std::uint8_t>(
            (audio_worker_->normal_pcm_loaded.load(std::memory_order_acquire) ? kProxTrackMaskNormal : 0u) |
            (audio_worker_->boss_pcm_loaded.load(std::memory_order_acquire) ? kProxTrackMaskBoss : 0u));
    } else {
        prox_warmed_mask_ = 0u;
    }
#else
    prox_warmed_mask_ = 0u;
#endif
    prox_using_mci_                = false;
    prox_using_playsound_          = false;
    prox_mci_pending_              = false;
    prox_last_sent_vol_pct_        = -1;
    prox_last_sent_vol_mode_       = -1;
    prox_last_vol_track_           = ProxTrackKind::None;
    prox_tail_playing_             = false;
    prox_volume_overridden_        = false;
    prox_is_test_preview_          = false;
    test_prox_audio_remaining_sec_ = 0.0f;
    prox_active_track_             = ProxTrackKind::None;
    prox_phase_                    = ProxPlayPhase::Idle;
    prox_hold_elapsed_sec_         = 0.0f;
    prox_fade_elapsed_sec_         = 0.0f;
    prox_active_since_             = 0.0;
}

void TacticalActionsManager::EnsureProximityMetadataProbed() noexcept {
    if (prox_meta_.probed) {
        return;
    }
#if defined(_WIN32)
    ProbeProximityMetadataOnly(
        nullptr,
        prox_meta_.normal_src,
        prox_meta_.boss_src,
        prox_meta_.has_ext_normal,
        prox_meta_.has_ext_boss,
        prox_meta_.has_ext_tail,
        prox_meta_.has_rcdata_normal,
        prox_meta_.has_rcdata_boss,
        prox_meta_.has_disk_cache_normal,
        prox_meta_.has_disk_cache_boss,
        nullptr);
#endif
    prox_meta_.probed = true;
}

void TacticalActionsManager::WarmupProximityAudioPaths(const Settings& cfg) noexcept {
#if defined(_WIN32)
    if (!cfg.master.enabled ||
        !cfg.master.audio_enabled ||
        !config::IsProximityModuleActive(cfg) ||
        !cfg.proximity.sound_enabled ||
        AudioMutedFlag().load(std::memory_order_relaxed)) {
        return;
    }
    const std::uint8_t want_mask = static_cast<std::uint8_t>(
        kProxTrackMaskNormal | (cfg.proximity.boss_sound_enabled ? kProxTrackMaskBoss : 0u));

    // 当 boss_sound_enabled == false 且当前未播放 Boss 轨也非试听时，顺带释放已解压的 Boss 7.5MB 缓冲
    if (!cfg.proximity.boss_sound_enabled &&
        prox_active_track_ != ProxTrackKind::Boss &&
        !prox_is_test_preview_ &&
        ((prox_warmed_mask_ & kProxTrackMaskBoss) != 0u || IsProximityBossPcmLoadedForTesting())) {
        ReleaseProximityPcmTracks(kProxTrackMaskBoss);
    }

    const std::uint8_t missing_mask = static_cast<std::uint8_t>(want_mask & ~prox_warmed_mask_);
    if (missing_mask == 0u) {
        return;
    }
    if (AsyncAudioWorker* worker = EnsureAudioWorker(); worker != nullptr) {
        AsyncAudioWorker::Cmd cmd{};
        cmd.kind    = AsyncAudioWorker::CmdKind::WarmupProxPaths;
        cmd.param_a = static_cast<int>(missing_mask);
        cmd.seq_id  = ++prox_pcm_op_req_seq_;
        if (worker->Enqueue(cmd)) {
            prox_warmed_mask_ |= missing_mask;
        }
    }
#else
    (void)cfg;
#endif
}

void TacticalActionsManager::ReleaseProximityPcmTracks(std::uint8_t track_mask) noexcept {
    if (track_mask == 0u) {
        return;
    }
#if defined(_WIN32)
    if (audio_worker_ != nullptr && audio_worker_->running_) {
        const bool need_release =
            ((prox_warmed_mask_ & track_mask) != 0u) ||
            (((track_mask & kProxTrackMaskNormal) != 0u) && audio_worker_->normal_pcm_loaded.load(std::memory_order_acquire)) ||
            (((track_mask & kProxTrackMaskBoss) != 0u) && audio_worker_->boss_pcm_loaded.load(std::memory_order_acquire)) ||
            (track_mask == kProxTrackMaskAll && audio_worker_->loaded_pcm_bytes.load(std::memory_order_acquire) > 0u);
        if (need_release) {
            AsyncAudioWorker::Cmd cmd{};
            cmd.kind    = AsyncAudioWorker::CmdKind::ReleaseProxPcm;
            cmd.param_a = static_cast<int>(track_mask);
            cmd.seq_id  = ++prox_pcm_op_req_seq_;
            if (audio_worker_->Enqueue(cmd)) {
                prox_warmed_mask_ &= static_cast<std::uint8_t>(~track_mask);
            }
            return;
        }
    }
#endif
    prox_warmed_mask_ &= static_cast<std::uint8_t>(~track_mask);
}

void TacticalActionsManager::RefreshProximityAudioDiagnostics(const Settings& cfg) noexcept {
    EnsureProximityMetadataProbed();
#if defined(_WIN32)
    if (audio_worker_ != nullptr) {
        const std::uint64_t ack_seq = audio_worker_->prox_ack_seq.load(std::memory_order_acquire);
        if (prox_mci_pending_ && ack_seq >= prox_mci_req_seq_) {
            prox_mci_pending_     = false;
            prox_using_mci_       = audio_worker_->prox_ack_mci_ok.load(std::memory_order_acquire);
            prox_using_playsound_ = audio_worker_->prox_ack_playsound.load(std::memory_order_acquire);
            if (!prox_using_mci_ && !prox_using_playsound_ && prox_volume_overridden_) {
                RestoreProxProcessVolume();
            }
        } else if (!prox_mci_pending_ && (prox_using_mci_ || prox_using_playsound_) &&
                   !audio_worker_->prox_mci_live.load(std::memory_order_acquire)) {
            prox_using_mci_       = false;
            prox_using_playsound_ = false;
        }
    }
#endif

    ProximityAudioDiagnostics d{};
    d.active_track       = static_cast<std::uint8_t>(prox_active_track_);
    d.play_phase         = static_cast<std::uint8_t>(prox_phase_);
    d.mci_ok             = prox_using_mci_;
    d.playsound_fallback = prox_using_playsound_;
    d.boss_enabled       = cfg.proximity.boss_sound_enabled;
    d.vol_mode           = std::clamp(cfg.proximity.volume_mode, 0, 2);
    d.vol_pct            = std::clamp(cfg.proximity.alarm_volume_pct, 0, 100);
    d.normal_src         = prox_meta_.normal_src;
    d.boss_src           = prox_meta_.boss_src;
#if defined(_WIN32)
    if (audio_worker_ != nullptr) {
        const std::uint8_t w_norm = audio_worker_->diag_normal_src.load(std::memory_order_acquire);
        const std::uint8_t w_boss = audio_worker_->diag_boss_src.load(std::memory_order_acquire);
        if (w_norm != ProxAudioSrc_None) {
            d.normal_src = w_norm;
        }
        if (w_boss != ProxAudioSrc_None) {
            d.boss_src = w_boss;
        }
        d.last_mci_err = audio_worker_->diag_last_err.load(std::memory_order_acquire);
    }
#endif
    d.normal_ready = (d.normal_src == ProxAudioSrc_External || d.normal_src == ProxAudioSrc_RcdataCache);
    d.boss_ready   = (d.boss_src   == ProxAudioSrc_External || d.boss_src   == ProxAudioSrc_RcdataCache);
    last_prox_diag_ = d;
}

void TacticalActionsManager::ClearQScanTracking(WorldHudFrameSnapshot* opt_snap) noexcept {
    for (auto& e : qscan_entries_) {
        e = QScanTrackedEntry{};
    }
    qscan_entry_count_          = 0u;
    qscan_discovery_cursor_     = 0u;
    qscan_track_refresh_idx_    = 0u;
    qscan_track_refresh_phase_  = 0u;
    qscan_active_               = false;
    qscan_had_targets_          = false;
    qscan_first_round_done_     = false;
    qscan_t_holding_            = false;
    qscan_sweep_alive_          = 0u;
    qscan_sweep_matched_        = 0u;
    qscan_sweep_in_range_       = 0u;
    qscan_last_alive_enemies_   = 0u;
    qscan_last_matched_enemies_ = 0u;
    qscan_last_in_range_cnt_    = 0u;
    if (opt_snap != nullptr) {
        opt_snap->qscan_active = false;
        opt_snap->qscan_count  = 0;
        for (auto& qt : opt_snap->qscan_targets) {
            qt = QScanTargetItem{};
        }
    }
}

void TacticalActionsManager::Shutdown() noexcept {
    Reset();
}

void TacticalActionsManager::ResetWorldState() noexcept {
    // 切换世界或退出实时世界时：立即释放全部挂起按键、停音并彻底清空跨局状态
    ReleaseAllManagedScanKeys();
    StopProxMciDevice();
    ClearQScanTracking(nullptr);

    key5_pressed_               = false;
    key5_release_at_            = 0.0;
    eagle_job_active_           = false;
    eagle_ctrl_down_            = false;
    eagle_open_tap_held_        = false;
    eagle_open_menu_waited_     = false;
    eagle_held_dir_scan_        = 0u;
    eagle_code_len_             = 0u;
    eagle_code_idx_             = 0u;
    eagle_open_sent_at_         = 0.0;
    eagle_binds_loaded_         = false;
    eagle_binds_next_refresh_at_= 0.0;
    last_eagle_diag_            = EagleRearmDiagnostics{};

    last_phase_                 = GamePhase::Unknown;
    last_health_mgr_            = 0u;
    last_world_ptr_             = 0u;
    world_awaiting_valid_snap_  = true;
    action_owner_               = SuiteActionOwner::None;
    action_cooldown_until_      = 0.0;

    for (auto& t : local_strat_tracks_) {
        t = LocalSlotTrack{};
    }
    for (auto& s : local_ready_slots_) {
        s = StratagemSlotSnapshot{};
    }
    local_ready_slot_count_     = 0u;
    strat_baseline_primed_      = false;

    for (std::size_t s = 0u; s < kMaxSquadMembers; ++s) {
        for (std::size_t k = 0u; k < kMaxStratagemSlots; ++k) {
            cached_squad_stratagems_[s][k] = StratagemSlotSnapshot{};
        }
        cached_squad_peers_[s] = 0ULL;
        cached_squad_valid_[s] = false;
    }
    strat_cache_valid_           = false;
    cached_local_eagle_rearming_ = false;
    cached_local_eagle_rearm_cd_ = 0.0f;
    cached_local_has_rearm_row_  = false;
    strat_read_skip_frames_      = 0u;

    supply_has_low_since_       = false;
    supply_low_since_           = 0.0;
    supply_next_attempt_at_     = 0.0;
    supply_last_consumed_at_    = -1.0;
    supply_pending_             = false;
    supply_pending_before_boxes_= 0;
    supply_pending_pack_entity_ = 0u;
    supply_pending_sent_at_     = 0.0;
    supply_last_avatar_id_      = 0u;

    for (auto& em : eagle_maxima_) {
        em = EagleObservedMax{};
    }
    eagle_last_peer_            = 0ULL;
    eagle_next_check_at_        = 0.0;
    eagle_retry_after_          = 0.0;
    eagle_pending_confirm_      = false;
    eagle_pending_saw_rearm_    = false;
    eagle_pending_kind_         = 0u;
    eagle_pending_uses_         = 0;
    eagle_pending_cd_baseline_  = 0.0f;
    eagle_pending_sent_at_      = 0.0;
    eagle_prev_suggested_       = false;

    qscan_wait_t_release_       = false;
    qscan_t_hold_start_         = 0.0;
    qscan_prev_auto_mode_       = false;
    qscan_auto_next_at_             = 0.0;
    qscan_next_discovery_at_        = 0.0;
    qscan_last_health_mgr_          = 0u;
    qscan_cached_faction_health_mgr_= 0u;
    qscan_cached_faction_mgr_       = 0u;
    qscan_cached_faction_rows_      = 0u;
    qscan_cached_faction_valid_     = false;
    qscan_cached_faction_ttl_       = 0u;
    qscan_track_refresh_phase_      = 0u;
    last_qscan_diag_                = QScanDiagnostics{};

    for (auto& g : tracked_gear_) {
        g = TrackedGearEntry{};
    }
    tracked_gear_cursor_        = 0u;

    last_local_heavy_kills_     = -1;
    next_heavy_chime_time_      = 0.0;
    heavy_chime_warmed_         = false;
    prox_fallback_beep_cd_sec_  = 0.0f;
    prox_watchdog_latched_      = false;
}

void TacticalActionsManager::Reset() noexcept {
    // 100% 释放全部已按下扫描码并清空输入状态机（卸载/复位执行 16 轮带退避重试 + 物理弹起确认）
    ResetWorldState();
    (void)RetryManagedKeyReleasesWithBackoff(kUnloadKeyReleaseMaxAttempts);
    StopAllAudio();
    // 安全退出异步音频工作线程并关闭所有遗留 MCI 句柄 / 恢复系统音量
    StopAndJoinAudioWorker();

    prox_meta_                  = ProxAudioMetadataProbe{};
    prox_warmed_mask_           = 0u;
    elapsed_sec_                = 0.0;
    last_phase_                 = GamePhase::Unknown;
    qscan_prev_auto_period_     = 10.0f;
}

void TacticalActionsManager::SyncPhaseAndAudio(
    GamePhase current_phase,
    const Settings& cfg,
    float dt_sec) noexcept {
    const float safe_dt = (std::isfinite(dt_sec) && dt_sec > 0.0f) ? std::min(dt_sec, 0.25f) : 0.0f;
    elapsed_sec_ += static_cast<double>(safe_dt);

    // [最高优先级] 优先重试台账内所有尚未释放成功的待释放扫描码，直到全部成功释放
    (void)RetryPendingScanKeyReleases();

    const bool env_lost =
        !cfg.master.enabled ||
        current_phase != GamePhase::InMission ||
        (current_phase != last_phase_ && last_phase_ == GamePhase::InMission)
#if defined(_WIN32)
        || !IsCurrentProcessForegroundSafe() || IsChatBoxActiveSafe()
#endif
        ;

    // 即使在非战斗阶段、失焦或关闭开关后，也无条件尝试释放全部挂起按键（失败则保留台账持续重试）
    if (env_lost) {
        (void)ReleaseAllManagedScanKeys();
    } else {
        ReleasePendingKey5IfDue(!config::IsSupplyModuleActive(cfg));
        if ((eagle_job_active_ || eagle_ctrl_down_ || eagle_held_dir_scan_ != 0u) &&
            !config::IsEagleModuleActive(cfg)) {
            AbortEagleInputSequence();
        }
    }

    // 试听音轨倒计时维护（归零后自动停音并恢复进程音量）
    StepTestProximityPreviewTimer(cfg, safe_dt);
    // 零成本元数据探测（仅 FindResourceW+SizeofResource 或外置路径检查，绝不在启动/舰桥触页或解压 WAV！）
    EnsureProximityMetadataProbed();

    if (!cfg.master.enabled || !cfg.master.audio_enabled || current_phase != GamePhase::InMission) {
        const bool keep_test_preview =
            prox_is_test_preview_ &&
            (test_prox_audio_remaining_sec_ > 0.0f) &&
            cfg.master.audio_enabled &&
            !AudioMutedFlag().load(std::memory_order_relaxed);
        if (!keep_test_preview) {
            if (prox_phase_ != ProxPlayPhase::Idle || prox_using_mci_ || prox_using_playsound_ ||
                prox_mci_pending_ || prox_tail_playing_ || prox_volume_overridden_) {
                StopProxMciDevice();
            }
            // 退出战斗回到 ShipBridge / Unknown（且试听结束）时立即释放 ~13MB 解压 PCM 堆缓冲
            ReleaseProximityPcmTracks(kProxTrackMaskAll);
        }
        if (current_phase != GamePhase::InMission && last_phase_ == GamePhase::InMission) {
            ResetWorldState();
        }
    }
    RefreshProximityAudioDiagnostics(cfg);
    last_phase_ = current_phase;
}

void TacticalActionsManager::Tick(
    WorldHudFrameSnapshot& io_snapshot,
    const Settings& cfg,
    float dt_sec) noexcept {
    const float safe_dt = (std::isfinite(dt_sec) && dt_sec > 0.0f) ? std::min(dt_sec, 0.25f) : 0.0f;
    elapsed_sec_ += static_cast<double>(safe_dt);

    // [最高优先级] 每帧开头优先重试台账内残留的待释放扫描码，直到 100% 释放成功
    (void)RetryPendingScanKeyReleases();

    // 检测世界实例切换（覆盖 phase 切换、kHealthComponentPtr 变化、world_ptr 变化及 ResetWorldState 过渡）
    std::uintptr_t cur_health_mgr = 0u;
    (void)SafeReadGameGlobalPtr(tactical_rva::kHealthComponentPtr, cur_health_mgr);
    const std::uintptr_t cur_world_ptr = io_snapshot.world_ptr;
    const bool health_mgr_switched =
        (last_health_mgr_ != 0u && cur_health_mgr != last_health_mgr_);
    const bool world_ptr_switched =
        (last_world_ptr_ != cur_world_ptr);
    const bool world_switched =
        health_mgr_switched ||
        world_ptr_switched ||
        (io_snapshot.phase != last_phase_);

    const bool input_env_blocked =
        !cfg.master.enabled ||
        io_snapshot.phase != GamePhase::InMission ||
        io_snapshot.in_pause_or_mod_menu ||
        world_switched
#if defined(_WIN32)
        || !IsCurrentProcessForegroundSafe() || IsChatBoxActiveSafe()
#endif
        ;

    // 任意失焦/菜单/切世界/总开关关闭：100% 尝试补发全部已按下扫描码 KEYUP（失败则保留台账持续重试）
    if (input_env_blocked) {
        (void)ReleaseAllManagedScanKeys();
    } else {
        ReleasePendingKey5IfDue(!config::IsSupplyModuleActive(cfg));
        if ((eagle_job_active_ || eagle_ctrl_down_ || eagle_held_dir_scan_ != 0u) &&
            !config::IsEagleModuleActive(cfg)) {
            AbortEagleInputSequence();
        }
    }

    if (!cfg.master.enabled || io_snapshot.phase != GamePhase::InMission) {
        io_snapshot.eagle_rearm_suggested    = false;
        io_snapshot.qscan_active             = false;
        io_snapshot.qscan_count              = 0;
        io_snapshot.nearby_alive_enemy_count = 0;
        if (world_switched && io_snapshot.phase == GamePhase::InMission) {
            ResetWorldState();
        }
        {
            QScanDiagnostics qd{};
            qd.qscan_enabled = cfg.master.enabled && cfg.master.mod_squad && cfg.qscan.enabled;
            qd.auto_scan     = cfg.qscan.auto_scan;
            qd.qscan_active  = false;
            qd.phase_ok      = (io_snapshot.phase == GamePhase::InMission);
            qd.menu_ok       = !io_snapshot.in_pause_or_mod_menu && !cfg.squad.preview_mock_data;
            qd.abort_reason  = !cfg.master.enabled ? "master_disabled"
                             : (!qd.phase_ok ? "not_in_mission" : "module_disabled");
            last_qscan_diag_ = qd;
        }
        {
            EagleRearmDiagnostics ed{};
            ed.eagle_enabled   = config::IsEagleModuleActive(cfg);
            ed.phase_ok        = (io_snapshot.phase == GamePhase::InMission);
            ed.menu_ok         = !io_snapshot.in_pause_or_mod_menu;
            ed.enemy_limit     = std::clamp(cfg.eagle.enemy_limit, 10, 50);
            ed.triggered_count = io_snapshot.eagle_rearm_triggered_count;
            ed.block_reason    = !cfg.master.enabled ? "master_disabled"
                               : (!ed.phase_ok ? "not_in_mission" : "module_disabled");
            ed.seq_state       = "idle";
            last_eagle_diag_   = ed;
        }
        // 舰桥或关闭总开关时同样推进 2.5s 接近音试听倒计时，避免传入 SyncPhaseAndAudio(0.0f) 漏扣时间
        StepTestProximityPreviewTimer(cfg, safe_dt);
        SyncPhaseAndAudio(io_snapshot.phase, cfg, 0.0f);
        last_health_mgr_ = cur_health_mgr;
        last_world_ptr_  = cur_world_ptr;
        return;
    }

    // 刚从舰桥切入新一场地面实战任务或世界切换：清理上一局残留状态并锁定等待新世界有效快照
    if (last_phase_ != GamePhase::InMission || world_switched) {
        ResetWorldState();
        last_health_mgr_             = cur_health_mgr;
        last_world_ptr_              = cur_world_ptr;
        io_snapshot.qscan_active     = false;
        io_snapshot.qscan_count      = 0;
    } else {
        last_health_mgr_             = cur_health_mgr;
        last_world_ptr_              = cur_world_ptr;
    }
    last_phase_ = io_snapshot.phase;

    // 1. 单遍提取 P1~P4 战略配备槽位状态与本机飞鹰/扩展槽信息（非飞鹰作业稳态下 4 帧分频 ~15Hz，跳过帧按 safe_dt 平滑递减冷却）
    bool  local_eagle_rearming = false;
    float local_eagle_rearm_cd = 0.0f;
    bool  local_has_rearm_row  = false;
    if ((config::IsSquadModuleActive(cfg) && cfg.squad.show_stratagems) ||
        config::IsEagleModuleActive(cfg) ||
        (cfg.master.mod_squad && cfg.squad.local_ready_sound)) {
        bool squad_layout_changed = !strat_cache_valid_;
        if (!squad_layout_changed) {
            for (std::size_t s = 0u; s < kMaxSquadMembers; ++s) {
                if (io_snapshot.squad[s].valid != cached_squad_valid_[s] ||
                    io_snapshot.squad[s].peer_id != cached_squad_peers_[s]) {
                    squad_layout_changed = true;
                    break;
                }
            }
        }

        const bool force_live_strat_read =
            squad_layout_changed ||
            eagle_job_active_ ||
            eagle_pending_confirm_ ||
            (strat_read_skip_frames_ == 0u);

        if (force_live_strat_read) {
            local_ready_slot_count_ = 0u;
            LocalStratagemExtras extras{};
            extras.all_slots     = local_ready_slots_;
            extras.all_slots_cap = kMaxReadyTrackSlots;
            if (ReadSquadStratagems(io_snapshot, &extras)) {
                local_eagle_rearming    = extras.eagle_rearming;
                local_eagle_rearm_cd    = extras.eagle_rearm_rem_sec;
                local_has_rearm_row     = extras.has_rearm_row;
                local_ready_slot_count_ = extras.all_slots_count;

                for (std::size_t s = 0u; s < kMaxSquadMembers; ++s) {
                    cached_squad_valid_[s] = io_snapshot.squad[s].valid;
                    cached_squad_peers_[s] = io_snapshot.squad[s].peer_id;
                    for (std::size_t k = 0u; k < kMaxStratagemSlots; ++k) {
                        cached_squad_stratagems_[s][k] = io_snapshot.squad[s].stratagems[k];
                    }
                }
                strat_cache_valid_           = true;
                cached_local_eagle_rearming_ = local_eagle_rearming;
                cached_local_eagle_rearm_cd_ = local_eagle_rearm_cd;
                cached_local_has_rearm_row_  = local_has_rearm_row;
                strat_read_skip_frames_      = (eagle_job_active_ || eagle_pending_confirm_) ? 0u : 3u;
            } else {
                strat_cache_valid_           = false;
                strat_read_skip_frames_      = 0u;
                cached_local_eagle_rearming_ = false;
                cached_local_eagle_rearm_cd_ = 0.0f;
                cached_local_has_rearm_row_  = false;
                local_ready_slot_count_      = 0u;
            }
        } else {
            // 跳过帧：不触碰引擎战备表，平滑按 safe_dt 递减冷却时间与到达倒计时（保持 is_ready 由实读帧权威确认）
            --strat_read_skip_frames_;
            for (std::size_t s = 0u; s < kMaxSquadMembers; ++s) {
                if (!io_snapshot.squad[s].valid) {
                    continue;
                }
                for (std::size_t k = 0u; k < kMaxStratagemSlots; ++k) {
                    StratagemSlotSnapshot& cs = cached_squad_stratagems_[s][k];
                    if (cs.valid) {
                        if (cs.cooldown_remaining > 0.0f) {
                            cs.cooldown_remaining = std::max(0.0f, cs.cooldown_remaining - safe_dt);
                        }
                        if (cs.arrival_sec > 0.0f) {
                            cs.arrival_sec = std::max(0.0f, cs.arrival_sec - safe_dt);
                        }
                    }
                    io_snapshot.squad[s].stratagems[k] = cs;
                }
            }
            for (std::size_t i = 0u; i < local_ready_slot_count_ && i < kMaxReadyTrackSlots; ++i) {
                StratagemSlotSnapshot& ls = local_ready_slots_[i];
                if (ls.valid) {
                    if (ls.cooldown_remaining > 0.0f) {
                        ls.cooldown_remaining = std::max(0.0f, ls.cooldown_remaining - safe_dt);
                    }
                    if (ls.arrival_sec > 0.0f) {
                        ls.arrival_sec = std::max(0.0f, ls.arrival_sec - safe_dt);
                    }
                }
            }
            if (cached_local_eagle_rearm_cd_ > 0.0f) {
                cached_local_eagle_rearm_cd_ = std::max(0.0f, cached_local_eagle_rearm_cd_ - safe_dt);
            }
            local_eagle_rearming = cached_local_eagle_rearming_;
            local_eagle_rearm_cd = cached_local_eagle_rearm_cd_;
            local_has_rearm_row  = cached_local_has_rearm_row_;
        }
    } else {
        local_ready_slot_count_ = 0u;
    }

    const SquadMemberSnapshot* local_member = FindLocalSquadMember(io_snapshot);
    const bool new_world_snap_valid =
        !input_env_blocked &&
        (local_member != nullptr) &&
        local_member->valid &&
        local_member->is_alive;
    if (world_awaiting_valid_snap_ && new_world_snap_valid) {
        world_awaiting_valid_snap_ = false;
    }
    const bool input_blocked = input_env_blocked || world_awaiting_valid_snap_;
    if (input_blocked && !input_env_blocked) {
        (void)ReleaseAllManagedScanKeys();
    }

    // 2. 本人战备冷却就绪响指检测 (ReadySnap)
    UpdateLocalReadySnap(local_member, cfg);

    // 3. 推进飞鹰战备按键步进作业 + 10s 周期评估 (03 飞鹰；严守 !input_blocked)
    last_eagle_diag_.rearm_cooldown_rem_sec = local_eagle_rearm_cd;
    StepEagleInputSequence(io_snapshot, local_member, cfg, input_blocked);
    UpdateEagleRearmAdvisor(
        io_snapshot,
        local_member,
        local_eagle_rearming,
        local_has_rearm_row,
        cfg,
        safe_dt,
        input_blocked);

    // 4. 智能补给背包 32 项评估 + 模拟主键盘 5 键自用 (06 补给；严守 !input_blocked)
    UpdateAutoSupplyAdvisor(io_snapshot, local_member, cfg, safe_dt, input_blocked);

    // 5. 长按物理 T 键 1.5s / 自动扫描 QScan 敌人标签数据源 (05 队友)
    UpdateQScanTargets(io_snapshot, local_member, cfg, safe_dt);

    // 6. 地面空弹支援武器与空背包归属追踪扫描 (04 地图)
    UpdateEmptyWeaponDistances(io_snapshot, local_member, cfg);

    // 7. 重甲猎杀每满 10 里程碑提示音 (02 击杀)
    UpdateHeavyMilestoneAudio(io_snapshot, local_member, cfg);

    // 8. 35 种大型敌人靠近循环警报音与音量控制 (01 声音)
    UpdateProximityAlertAudio(io_snapshot, local_member, cfg, safe_dt);
}

void TacticalActionsManager::UpdateLocalReadySnap(
    const SquadMemberSnapshot* local_member,
    const Settings& cfg) noexcept {
    if (local_member == nullptr || !local_member->valid) {
        return;
    }

    const StratagemSlotSnapshot* src_slots =
        (local_ready_slot_count_ > 0u) ? local_ready_slots_ : local_member->stratagems;
    const std::size_t src_cnt =
        (local_ready_slot_count_ > 0u) ? std::min(local_ready_slot_count_, kMaxReadyTrackSlots) : kMaxStratagemSlots;

    LocalSlotTrack next_tracks[kMaxReadyTrackSlots]{};
    bool prev_used[kMaxReadyTrackSlots]{};
    bool should_play_snap = false;

    for (std::size_t i = 0u; i < src_cnt; ++i) {
        const StratagemSlotSnapshot& st = src_slots[i];
        if (!st.valid || st.stratagem_hash == 0ULL) {
            continue;
        }

        // 优先原位匹配，其次按 stratagem_hash 匹配（适应增援/任务战备槽插入或移位）
        std::size_t matched_idx = kMaxReadyTrackSlots;
        if (!prev_used[i] && local_strat_tracks_[i].initialized &&
            local_strat_tracks_[i].stratagem_hash == st.stratagem_hash) {
            matched_idx = i;
        } else {
            for (std::size_t j = 0u; j < kMaxReadyTrackSlots; ++j) {
                if (!prev_used[j] && local_strat_tracks_[j].initialized &&
                    local_strat_tracks_[j].stratagem_hash == st.stratagem_hash) {
                    matched_idx = j;
                    break;
                }
            }
        }

        const bool cooling_or_incoming_armed =
            !st.is_ready && ((st.cooldown_remaining > 0.10f) || (st.arrival_sec > 0.10f));
        const bool still_counting_down =
            !st.is_ready && ((st.cooldown_remaining > 0.05f) || (st.arrival_sec > 0.05f));

        LocalSlotTrack cur{};
        if (matched_idx == kMaxReadyTrackSlots) {
            cur.stratagem_hash = st.stratagem_hash;
            cur.was_cooling    = cooling_or_incoming_armed;
            cur.initialized    = true;
            next_tracks[i]     = cur;
            continue;
        }

        prev_used[matched_idx] = true;
        cur                    = local_strat_tracks_[matched_idx];

        // 原版规则: 初次就绪不响，同帧多个冷却同时结束合并为一次响指；
        // 锁存一直保留到真正进入 is_ready（110->90->70->50ms 绝不因 <=0.10s 提前清掉）或次数归零重置
        if (st.is_ready) {
            if (strat_baseline_primed_ && cur.was_cooling && st.charges_left != 0) {
                should_play_snap = true;
            }
            cur.was_cooling = false;
        } else if (cooling_or_incoming_armed) {
            cur.was_cooling = true;
        } else if (!still_counting_down || st.charges_left == 0) {
            cur.was_cooling = false;
        }
        next_tracks[i] = cur;
    }

    for (std::size_t i = 0u; i < kMaxReadyTrackSlots; ++i) {
        local_strat_tracks_[i] = next_tracks[i];
    }
    strat_baseline_primed_ = true;

    if (should_play_snap &&
        cfg.master.audio_enabled &&
        cfg.master.mod_squad &&
        cfg.squad.enabled &&
        cfg.squad.local_ready_sound) {
        PlayStratagemReadySnap();
    }
}

// ============================================================================
// 8. [03 飞鹰] 活体敌人数精确快照与自动重装按键步进状态机
// ============================================================================
std::int32_t TacticalActionsManager::RefreshAliveEnemiesAndEagleCount(
    const WorldHudFrameSnapshot& snap,
    const SquadMemberSnapshot* local_member,
    float eagle_radius_m) noexcept {
    if (local_member == nullptr || !local_member->valid) {
        return -1;
    }
    float lx = local_member->world_pos[0];
    float ly = local_member->world_pos[1];
    float lz = local_member->world_pos[2];
    const bool member_pos_finite = std::isfinite(lx) && std::isfinite(ly) && std::isfinite(lz);
    const bool member_pos_nonzero =
        member_pos_finite && (std::fabs(lx) + std::fabs(ly) + std::fabs(lz) > 0.001f);
    bool origin_ok = member_pos_finite &&
        (local_member->world_pos_valid || (GetGameDllBase() == 0u && member_pos_nonzero));
    if (!origin_ok) {
        const float cx = snap.camera_pos[0];
        const float cy = snap.camera_pos[1];
        const float cz = snap.camera_pos[2];
        const bool cam_finite = std::isfinite(cx) && std::isfinite(cy) && std::isfinite(cz);
        const bool cam_nonzero =
            cam_finite && (std::fabs(cx) + std::fabs(cy) + std::fabs(cz) > 0.001f);
        if (cam_finite && (snap.view_proj_valid || cam_nonzero)) {
            lx        = cx;
            ly        = cy;
            lz        = cz;
            origin_ok = true;
        }
    }
    // 离线无 game.dll 单元测试兼容：允许直接传入合法的 snapshot.nearby_alive_enemy_count
    if (GetGameDllBase() == 0u) {
        if (!origin_ok && snap.nearby_alive_enemy_count < 0) {
            return -1;
        }
        return (snap.nearby_alive_enemy_count >= 0) ? snap.nearby_alive_enemy_count : -1;
    }
    if (!origin_ok) {
        return -1;
    }

#if IF_TACTICAL_HAS_EQUIP_AND_SQUAD
    std::uintptr_t health_mgr = 0;
    if (!SafeReadGameGlobalPtr(tactical_rva::kHealthComponentPtr, health_mgr)) {
        return -1;
    }

    std::uint32_t live_before = 0u;
    if (!ReadClampedHealthLiveCount(health_mgr, live_before)) {
        return -1;
    }
    if (live_before == 0u) {
        return 0;
    }

    std::uintptr_t desc_arr  = 0;
    std::uintptr_t state_arr = 0;
    std::uintptr_t ext_arr   = 0;
    if (!SafeReadPtr(health_mgr + kHealth_DescPtrArrayOff, desc_arr) ||
        !SafeReadPtr(health_mgr + kHealth_StateArrayPtrOff, state_arr)) {
        return -1;
    }
    (void)SafeReadPtr(health_mgr + kHealth_ExtArrayPtrOff, ext_arr);

    const std::uintptr_t inv_sent_addr = ResolveGameRva(squad_rva::kInvalidEntitySentinel0);
    const std::uint32_t  inv_sentinel  = (inv_sent_addr != 0u)
        ? SafeReadValue<std::uint32_t>(inv_sent_addr, 0xFFFFFFFFu)
        : 0xFFFFFFFFu;
    const std::uint32_t local_avatar_id = UnpackAvatarEntityId(local_member->unit_ref);
    FactionComponentView faction_view{};
    bool faction_view_from_cache = false;
    if (qscan_cached_faction_valid_ &&
        qscan_cached_faction_health_mgr_ == health_mgr &&
        qscan_cached_faction_ttl_ > 0u) {
        faction_view.mgr        = qscan_cached_faction_mgr_;
        faction_view.rows       = qscan_cached_faction_rows_;
        faction_view.valid      = true;
        faction_view_from_cache = true;
    } else if (ResolveFactionComponentView(faction_view)) {
        qscan_cached_faction_health_mgr_ = health_mgr;
        qscan_cached_faction_mgr_        = faction_view.mgr;
        qscan_cached_faction_rows_       = faction_view.rows;
        qscan_cached_faction_valid_      = true;
        qscan_cached_faction_ttl_        = 29u;
    } else {
        qscan_cached_faction_valid_ = false;
        qscan_cached_faction_ttl_   = 0u;
    }

    const float r2 = eagle_radius_m * eagle_radius_m;
    std::int32_t alive_in_radius = 0;

    for (std::uint32_t i = 0u; i < live_before; ++i) {
        if ((i & 63u) == 0u) {
            std::uint32_t cur_live = 0u;
            std::uintptr_t cur_desc  = 0;
            std::uintptr_t cur_state = 0;
            if (!ReadClampedHealthLiveCount(health_mgr, cur_live) ||
                i >= cur_live ||
                !SafeReadPtr(health_mgr + kHealth_DescPtrArrayOff, cur_desc) ||
                !SafeReadPtr(health_mgr + kHealth_StateArrayPtrOff, cur_state) ||
                cur_desc != desc_arr || cur_state != state_arr) {
                return -1;
            }
        }

        // 先验存活判定 (hp > 0 && death < 2u)，直接跳过全部死亡槽位，消除热路径多余读开销
        const std::uintptr_t st_base =
            state_arr + static_cast<std::uintptr_t>(i) * kHealth_StateStride;
        const std::int32_t cur_hp = SafeReadValue<std::int32_t>(st_base + kHealth_StateCurHpOff, 0);
        const std::uint32_t death = SafeReadValue<std::uint32_t>(st_base + kHealth_StateDeathOff, 2u);
        if (cur_hp <= 0 || death >= 2u) {
            continue;
        }

        std::uintptr_t desc_ptr = 0;
        if (!SafeReadPtr(desc_arr + static_cast<std::uintptr_t>(i) * sizeof(std::uintptr_t), desc_ptr)) {
            continue;
        }
        RawEntityDesc24 desc{};
        if (!SafeRead(desc_ptr, desc) ||
            desc.entity_id == 0u ||
            desc.entity_id == inv_sentinel ||
            desc.entity_id == local_avatar_id ||
            desc.unit_ref == 0u ||
            desc.unit_ref == 0xFFFFFFFFu) {
            continue;
        }

        std::uint32_t entity_faction = 0u;
        bool faction_read_err = false;
        (void)QueryEntityFaction4B(faction_view, desc.entity_id, inv_sentinel, entity_faction, &faction_read_err);
        if (faction_read_err) {
            qscan_cached_faction_valid_ = false;
            qscan_cached_faction_ttl_   = 0u;
            if (faction_view_from_cache) {
                faction_view_from_cache = false;
                if (ResolveFactionComponentView(faction_view)) {
                    qscan_cached_faction_health_mgr_ = health_mgr;
                    qscan_cached_faction_mgr_        = faction_view.mgr;
                    qscan_cached_faction_rows_       = faction_view.rows;
                    qscan_cached_faction_valid_      = true;
                    qscan_cached_faction_ttl_        = 29u;
                    (void)QueryEntityFaction4B(faction_view, desc.entity_id, inv_sentinel, entity_faction);
                }
            }
        }
        float eff_max_hp = static_cast<float>(cur_hp);
        if (ext_arr != 0u) {
            const std::int32_t cand_max = SafeReadValue<std::int32_t>(
                ext_arr + static_cast<std::uintptr_t>(i) * kHealth_ExtStride + kHealth_ExtMaxHpOff,
                0);
            if (cand_max >= cur_hp && cand_max <= 10000000) {
                eff_max_hp = static_cast<float>(cand_max);
            }
        }

        // 与 QScan/WorldEnemiesReader 对齐的 3 级可击杀敌军识别链（兼容全变种刷怪 Mod）
        QScanEnemyMatch cls{};
        if (!ClassifyQScanEnemy(desc.type_hash, eff_max_hp, entity_faction, cls)) {
            continue;
        }

        float pos[3]{};
        if (!SquadReader::ResolveUnitWorldPosition(desc.unit_ref, pos)) {
            continue;
        }
        const float dx = pos[0] - lx;
        const float dy = pos[1] - ly;
        const float dz = pos[2] - lz;
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (std::isfinite(d2) && d2 <= r2) {
            ++alive_in_radius;
        }
    }

    std::uint32_t live_after = 0u;
    if (!ReadClampedHealthLiveCount(health_mgr, live_after)) {
        return -1;
    }
    return alive_in_radius;
#else
    (void)eagle_radius_m;
    return -1;
#endif
}

void TacticalActionsManager::StepEagleInputSequence(
    WorldHudFrameSnapshot& io_snapshot,
    const SquadMemberSnapshot* local_member,
    const Settings& cfg,
    bool input_blocked) noexcept {
    if (input_blocked) {
        if (eagle_job_active_ || eagle_ctrl_down_ || eagle_held_dir_scan_ != 0u) {
            AbortEagleInputSequence();
            eagle_retry_after_          = elapsed_sec_ + 6.0;
            last_eagle_diag_.seq_state  = "aborted";
            last_eagle_diag_.job_active = false;
        }
        return;
    }
    if (!eagle_job_active_) {
        if (eagle_ctrl_down_ || eagle_held_dir_scan_ != 0u) {
            AbortEagleInputSequence();
            last_eagle_diag_.seq_state  = "aborted";
            last_eagle_diag_.job_active = false;
        }
        return;
    }

#if defined(_WIN32)
    // 任意安全前提失效：立即中断并释放菜单键与方向键
    const bool valid_env =
        config::IsEagleModuleActive(cfg) &&
        io_snapshot.phase == GamePhase::InMission &&
        !io_snapshot.in_pause_or_mod_menu &&
        local_member != nullptr &&
        local_member->valid &&
        local_member->is_alive &&
        IsCurrentProcessForegroundSafe() &&
        !IsChatBoxActiveSafe() &&
        elapsed_sec_ <= eagle_job_deadline_;

    if (!valid_env) {
        AbortEagleInputSequence();
        eagle_retry_after_          = elapsed_sec_ + 6.0;
        last_eagle_diag_.seq_state  = "aborted";
        last_eagle_diag_.job_active = false;
        return;
    }

    if (elapsed_sec_ < eagle_step_next_at_) {
        last_eagle_diag_.job_active = true;
        return;
    }

    // 取消 >= 20ms 硬钳制：允许 0..500ms 真实按设置生效；对于 70ms 等常规档位给予 <=45ms 稳健按住时长
    const double step_gap_s =
        static_cast<double>(std::clamp(cfg.eagle.input_interval_ms, 0, 500)) * 0.001;
    const double key_hold_s = (cfg.eagle.input_interval_ms <= 0)
        ? 0.0
        : std::clamp(step_gap_s, 0.005, 0.045);

    // 第一阶段: 若方向键正处于按下保持态，先发送 KeyUp 松开该方向键（失败则保留台账终止本次序列持续重试）
    if (eagle_held_dir_scan_ != 0u) {
        if (!ReleaseManagedScanKey(eagle_held_dir_scan_)) {
            AbortEagleInputSequence();
            eagle_retry_after_          = elapsed_sec_ + 6.0;
            last_eagle_diag_.seq_state  = "aborted";
            last_eagle_diag_.job_active = false;
            return;
        }
        eagle_held_dir_scan_        = 0u;
        ++eagle_code_idx_;
        eagle_step_next_at_         = elapsed_sec_ + step_gap_s;
        last_eagle_diag_.job_active = true;
        last_eagle_diag_.seq_state  = "releasing_dir";
        return;
    }

    // Toggle/Press 模式下：刚按下的菜单切换键先在短按保持后松开
    if (eagle_open_tap_held_) {
        if (!ReleaseManagedScanKey(eagle_open_scan_)) {
            AbortEagleInputSequence();
            eagle_retry_after_          = elapsed_sec_ + 6.0;
            last_eagle_diag_.seq_state  = "aborted";
            last_eagle_diag_.job_active = false;
            return;
        }
        eagle_ctrl_down_            = false;
        eagle_open_tap_held_        = false;
        eagle_step_next_at_         = elapsed_sec_ + std::max(step_gap_s, 0.050);
        last_eagle_diag_.job_active = true;
        last_eagle_diag_.seq_state  = "waiting_menu";
        return;
    }

    // 第二阶段: 若战备菜单尚未打开，按下绑定菜单键 (支持自定义键位与 Hold/Toggle 模式)
    if (!eagle_open_menu_waited_) {
        if (!PressManagedScanKey(eagle_open_scan_)) {
            AbortEagleInputSequence();
            eagle_retry_after_          = elapsed_sec_ + 6.0;
            last_eagle_diag_.seq_state  = "aborted";
            last_eagle_diag_.job_active = false;
            return;
        }
        eagle_ctrl_down_            = true;
        eagle_open_sent_at_         = elapsed_sec_;
        eagle_open_menu_waited_     = true;
        last_eagle_diag_.job_active = true;
        if (eagle_open_toggle_) {
            eagle_open_tap_held_ = true;
            eagle_step_next_at_  = elapsed_sec_ + key_hold_s;
        } else {
            eagle_step_next_at_  = elapsed_sec_ + std::max(step_gap_s, 0.045);
        }
        last_eagle_diag_.seq_state = "opening";
        return;
    }

    // 在真实游戏进程且未使用测试 Hook 时，核对 AvatarManager 战备菜单打开位，最多额外等待 120ms 确认菜单就绪
    if (ScanKeySenderHook().load(std::memory_order_acquire) == nullptr &&
        (elapsed_sec_ - eagle_open_sent_at_) < 0.160) {
        const std::uint32_t av_eid = UnpackAvatarEntityId(local_member->unit_ref);
        bool av_menu_open = false;
        if (QueryAvatarStratagemMenuActive(av_eid, av_menu_open) && !av_menu_open) {
            eagle_step_next_at_         = elapsed_sec_ + 0.015;
            last_eagle_diag_.job_active = true;
            last_eagle_diag_.seq_state  = "waiting_menu";
            return;
        }
    }

    // 第三阶段: 依次发送每个玩家实际绑定方向键的 KeyDown (支持箭头键 EXTENDEDKEY 与 WASD/自定义键)
    if (eagle_code_idx_ < eagle_code_len_) {
        const std::uint8_t dir = eagle_code_dirs_[eagle_code_idx_];
        std::uint16_t dir_scan = 0u;
        if (dir >= 1u && dir <= 4u) {
            dir_scan = eagle_dir_scans_[dir - 1u];
        }
        if (dir_scan == 0u) {
            dir_scan = DirectionToScanCode(dir);
        }
        if (dir_scan == 0u || !PressManagedScanKey(dir_scan)) {
            AbortEagleInputSequence();
            eagle_retry_after_          = elapsed_sec_ + 6.0;
            last_eagle_diag_.seq_state  = "aborted";
            last_eagle_diag_.job_active = false;
            return;
        }
        eagle_held_dir_scan_        = dir_scan;
        eagle_step_next_at_         = elapsed_sec_ + key_hold_s;
        last_eagle_diag_.job_active = true;
        last_eagle_diag_.seq_state  = "pressing_dir";
        return;
    }

    // 第四阶段: 全部方向键发送完毕，松开菜单键（或 Toggle 状态下按需关闭）完成飞鹰重新武装呼叫
    eagle_job_active_       = false;
    eagle_open_menu_waited_ = false;
    if (eagle_ctrl_down_) {
        if (ReleaseManagedScanKey(eagle_open_scan_)) {
            eagle_ctrl_down_ = false;
            ReleaseSuiteAction(SuiteActionOwner::Eagle);
        }
    } else {
        ReleaseSuiteAction(SuiteActionOwner::Eagle);
    }

    // 仅在菜单/聊天/前台/安全校验全通过且完整按键序列下发完成后才触发计数、音效、HUD 通知与短暂确认观察窗
    eagle_pending_confirm_     = true;
    eagle_pending_saw_rearm_   = false;
    eagle_pending_kind_        = eagle_job_chosen_kind_;
    eagle_pending_uses_        = eagle_job_chosen_uses_;
    eagle_pending_cd_baseline_ = 0.0f;
    {
        const StratagemSlotSnapshot* cd_slots =
            (local_ready_slot_count_ > 0u) ? local_ready_slots_ : local_member->stratagems;
        const std::size_t cd_cnt =
            (local_ready_slot_count_ > 0u) ? std::min(local_ready_slot_count_, kMaxReadyTrackSlots) : kMaxStratagemSlots;
        for (std::size_t i = 0u; i < cd_cnt; ++i) {
            const StratagemSlotSnapshot& st = cd_slots[i];
            if (st.valid && st.is_eagle && st.cooldown_remaining > eagle_pending_cd_baseline_) {
                eagle_pending_cd_baseline_ = st.cooldown_remaining;
            }
        }
    }
    eagle_pending_sent_at_ = elapsed_sec_;
    eagle_prev_suggested_  = true;

    if (cfg.eagle.toast_enabled) {
        ++io_snapshot.eagle_rearm_triggered_count;
    }
    io_snapshot.eagle_rearm_suggested = true;
    if (cfg.master.audio_enabled && cfg.eagle.sound_enabled) {
        PlayStratagemReadySnap();
    }
    last_eagle_diag_.job_active      = false;
    last_eagle_diag_.pending_confirm = true;
    last_eagle_diag_.suggested       = true;
    last_eagle_diag_.triggered_count = io_snapshot.eagle_rearm_triggered_count;
    last_eagle_diag_.seq_state       = "confirming";
    last_eagle_diag_.block_reason    = "triggered";
#else
    (void)io_snapshot;
    (void)local_member;
    (void)cfg;
    eagle_job_active_ = false;
#endif
}

void TacticalActionsManager::UpdateEagleRearmAdvisor(
    WorldHudFrameSnapshot& io_snapshot,
    const SquadMemberSnapshot* local_member,
    bool eagle_rearming_now,
    bool has_rearm_row,
    const Settings& cfg,
    float /*dt_sec*/,
    bool input_blocked) noexcept {
    EagleRearmDiagnostics diag{};
    diag.eagle_enabled          = config::IsEagleModuleActive(cfg);
    diag.phase_ok               = (io_snapshot.phase == GamePhase::InMission);
    diag.menu_ok                = !io_snapshot.in_pause_or_mod_menu;
    diag.has_rearm_row          = has_rearm_row;
    diag.rearm_cooling          = eagle_rearming_now;
    diag.job_active             = eagle_job_active_;
    diag.pending_confirm        = eagle_pending_confirm_;
    diag.local_slot_count       = static_cast<std::int32_t>(local_ready_slot_count_);
    diag.enemy_limit            = std::clamp(cfg.eagle.enemy_limit, 10, 50);
    diag.triggered_count        = io_snapshot.eagle_rearm_triggered_count;
    diag.rearm_cooldown_rem_sec = last_eagle_diag_.rearm_cooldown_rem_sec;
    diag.seq_state              = eagle_job_active_
        ? (last_eagle_diag_.seq_state != nullptr ? last_eagle_diag_.seq_state : "stepping")
        : (eagle_pending_confirm_ ? "confirming" : "idle");

    auto commit_diag = [&](const char* reason, bool suggested_val) noexcept {
        diag.suggested            = suggested_val;
        diag.block_reason         = reason;
        diag.job_active           = eagle_job_active_;
        diag.pending_confirm      = eagle_pending_confirm_;
        diag.triggered_count      = io_snapshot.eagle_rearm_triggered_count;
        last_eagle_diag_          = diag;
    };

    if (!diag.eagle_enabled ||
        local_member == nullptr ||
        !local_member->valid ||
        !local_member->is_alive) {
        io_snapshot.eagle_rearm_suggested = false;
        eagle_prev_suggested_             = false;
        const char* r = !diag.eagle_enabled ? "module_disabled"
                      : (local_member == nullptr || !local_member->valid ? "no_local_member" : "local_dead");
        commit_diag(r, false);
        return;
    }

    if (local_member->peer_id != 0ULL && eagle_last_peer_ != local_member->peer_id) {
        for (auto& em : eagle_maxima_) {
            em = EagleObservedMax{};
        }
        eagle_pending_confirm_   = false;
        eagle_pending_saw_rearm_ = false;
        eagle_last_peer_         = local_member->peer_id;
    }

    // 若飞鹰已进入返航重装冷却，代表重装生效，清除挂起等待与建议标志
    if (eagle_rearming_now) {
        io_snapshot.eagle_rearm_suggested = false;
        eagle_prev_suggested_             = false;
        eagle_pending_confirm_            = false;
        eagle_pending_saw_rearm_          = false;
        eagle_retry_after_                = 0.0;
        commit_diag("rearm_cooling", false);
        return;
    }

    // 切世界/菜单/聊天/失焦/等待新世界有效快照阻断帧：严禁新增任何飞鹰重装按键或消耗检查周期
    if (input_blocked) {
        io_snapshot.eagle_rearm_suggested = false;
        eagle_prev_suggested_             = false;
        const char* r = io_snapshot.in_pause_or_mod_menu ? "pause_or_mod_menu"
                      : (!IsCurrentProcessForegroundSafe() ? "not_foreground"
                      : (IsChatBoxActiveSafe() ? "chat_active" : "input_blocked"));
        commit_diag(r, false);
        return;
    }

    // 收集本机携带的全部飞鹰战备：优先消费完整 local_ready_slots_ (最多32格)，并合入 local_member->stratagems 去重兜底
    struct EquippedEagleRow {
        std::uint32_t kind;
        std::int32_t  uses;
        std::int32_t  max_uses;
        std::int32_t  single_thr;
    };
    EquippedEagleRow eagles[kMaxReadyTrackSlots]{};
    std::int32_t     eagle_cnt  = 0;
    std::int32_t     total_uses = 0;
    std::int32_t     total_max  = 0;
    float            cur_max_eagle_cd = 0.0f;

    auto observe_eagle_max = [&](std::uint32_t kind, std::int32_t base_max, std::int32_t cur_uses) noexcept -> std::int32_t {
        std::int32_t best = std::max(base_max, cur_uses);
        if (kind == 0u) {
            return std::max(1, best);
        }
        for (auto& em : eagle_maxima_) {
            if (em.kind == kind) {
                if (best > em.max_uses) {
                    em.max_uses = best;
                }
                return std::max(1, em.max_uses);
            }
        }
        for (auto& em : eagle_maxima_) {
            if (em.kind == 0u) {
                em.kind     = kind;
                em.max_uses = std::max(1, best);
                return em.max_uses;
            }
        }
        return std::max(1, best);
    };

    auto push_eagle_slot = [&](const StratagemSlotSnapshot& st) noexcept {
        if (!st.valid || !st.is_eagle || st.charges_left < 0) {
            return;
        }
        if (st.stratagem_kind != 0u) {
            for (std::int32_t k = 0; k < eagle_cnt; ++k) {
                if (eagles[k].kind == st.stratagem_kind) {
                    return;
                }
            }
        }
        if (eagle_cnt >= static_cast<std::int32_t>(kMaxReadyTrackSlots)) {
            return;
        }
        const std::int32_t uses = st.charges_left;
        const std::int32_t cap  = observe_eagle_max(st.stratagem_kind, std::max(1, st.charges_max), uses);
        cur_max_eagle_cd        = std::max(cur_max_eagle_cd, st.cooldown_remaining);

        if (eagle_pending_confirm_ && st.stratagem_kind == eagle_pending_kind_ && uses > eagle_pending_uses_) {
            eagle_pending_confirm_   = false; // 观测到次数恢复！
            eagle_pending_saw_rearm_ = false;
        }

        if (st.stratagem_kind == kKind_Eagle500kg || st.stratagem_hash == 0xF96A659EBFFDFBE4ULL) {
            diag.bomb_500kg_uses = uses;
            diag.bomb_500kg_max  = cap;
        }

        eagles[eagle_cnt].kind       = st.stratagem_kind;
        eagles[eagle_cnt].uses       = uses;
        eagles[eagle_cnt].max_uses   = cap;
        eagles[eagle_cnt].single_thr = GetConfiguredSingleEagleThreshold(st, cfg.eagle);
        ++eagle_cnt;
        total_uses += uses;
        total_max  += cap;
    };

    const std::size_t ready_n = std::min(local_ready_slot_count_, kMaxReadyTrackSlots);
    for (std::size_t i = 0u; i < ready_n; ++i) {
        push_eagle_slot(local_ready_slots_[i]);
    }
    for (std::size_t i = 0u; i < kMaxStratagemSlots; ++i) {
        push_eagle_slot(local_member->stratagems[i]);
    }

    // 当底层 PlayerProgression + StatModManager 不可读（如单测或未就绪）但已出现未冷却的 EagleRearm 行 (kind=51) 时，
    // 推导出当前已耗过至少 1 次飞鹰使用，避免 500kg 等基础上限=1 永久卡死在 1/1；
    // 若底层明确可读且真实证明未升级 (max_uses==1)，则绝不强行推高，防止满载 1/1 误重装。
    std::uintptr_t prog_probe = 0u;
    std::uintptr_t stat_probe = 0u;
    const bool prog_available =
        (GetGameDllBase() != 0u) &&
        SafeReadGameGlobalPtr(tactical_rva::kPlayerProgressionPtr, prog_probe) &&
        SafeReadGameGlobalPtr(tactical_rva::kStatModManagerPtr, stat_probe) &&
        (local_member->peer_id != 0ULL || ReadLocalUserPeerIdSafe() != 0ULL);
    if (!prog_available && has_rearm_row && !eagle_rearming_now && eagle_cnt > 0) {
        if (eagle_cnt == 1 && eagles[0].uses > 0 && eagles[0].uses >= eagles[0].max_uses) {
            eagles[0].max_uses = eagles[0].uses + 1;
            total_max          = eagles[0].max_uses;
            if (eagles[0].kind == kKind_Eagle500kg) {
                diag.bomb_500kg_max = eagles[0].max_uses;
            }
        } else if (eagle_cnt > 1 && total_uses >= total_max && total_uses > 0) {
            total_max = total_uses + 1;
            for (std::int32_t i = 0; i < eagle_cnt; ++i) {
                if (eagles[i].uses > 0 && eagles[i].uses <= eagles[i].single_thr &&
                    eagles[i].uses >= eagles[i].max_uses) {
                    eagles[i].max_uses = eagles[i].uses + 1;
                }
            }
        }
    }

    diag.eagle_count = eagle_cnt;
    diag.total_uses  = total_uses;
    diag.total_max   = total_max;
    if (diag.local_slot_count == 0) {
        std::int32_t mem_cnt = 0;
        for (std::size_t i = 0u; i < kMaxStratagemSlots; ++i) {
            if (local_member->stratagems[i].valid) {
                ++mem_cnt;
            }
        }
        diag.local_slot_count = mem_cnt;
    }

    if (eagle_cnt <= 0) {
        io_snapshot.eagle_rearm_suggested = false;
        eagle_prev_suggested_             = false;
        commit_diag("no_eagle_equipped", false);
        return;
    }

    if (eagle_pending_confirm_ && cur_max_eagle_cd > (eagle_pending_cd_baseline_ + 1.0f)) {
        eagle_pending_saw_rearm_ = true;
    }

    // 短确认观察窗（4.5s）核对飞鹰重装/冷却变化；若被游戏拒绝或扰乱未生效，13s 短退避后允许重试，绝不锁死 210s！
    constexpr double kEagleConfirmObserveWindowS = 4.5;
    constexpr double kEagleRetryBackoffS         = 13.0;
    if (eagle_pending_confirm_) {
        const bool just_sent_this_tick = (elapsed_sec_ == eagle_pending_sent_at_);
        if ((elapsed_sec_ - eagle_pending_sent_at_) < kEagleConfirmObserveWindowS) {
            if (!just_sent_this_tick) {
                io_snapshot.eagle_rearm_suggested = false;
            }
            commit_diag(just_sent_this_tick ? "triggered" : "pending_confirm", just_sent_this_tick);
            return;
        }
        eagle_pending_confirm_   = false;
        eagle_pending_saw_rearm_ = false;
        eagle_retry_after_       = elapsed_sec_ + kEagleRetryBackoffS;
        io_snapshot.eagle_rearm_suggested = false;
        eagle_prev_suggested_    = false;
        commit_diag("retry_backoff", false);
        return;
    }

    // select_rearm 精确判定 (对齐 src_03_eagle.lua L530-552：仅带 1 款飞鹰如单 500kg 时走该飞鹰自身阈值)
    bool          matched_uses = false;
    bool          all_full     = (total_uses >= total_max);
    std::uint32_t chosen_kind  = 0u;
    std::int32_t  chosen_uses  = 0;

    if (cfg.eagle.multi_total_mode && eagle_cnt > 1) {
        const std::int32_t tot_thr = std::clamp(cfg.eagle.total_uses_threshold, 1, 10);
        if (total_uses <= tot_thr && total_uses < total_max) {
            for (std::int32_t i = 0; i < eagle_cnt; ++i) {
                if (eagles[i].uses < eagles[i].max_uses) {
                    matched_uses = true;
                    chosen_kind  = eagles[i].kind;
                    chosen_uses  = eagles[i].uses;
                    break;
                }
            }
        }
    } else {
        for (std::int32_t i = 0; i < eagle_cnt; ++i) {
            if (eagles[i].uses <= eagles[i].single_thr && eagles[i].uses < eagles[i].max_uses) {
                matched_uses = true;
                chosen_kind  = eagles[i].kind;
                chosen_uses  = eagles[i].uses;
                break;
            }
        }
    }

    diag.chosen_kind = chosen_kind;
    diag.chosen_uses = chosen_uses;

    if (!matched_uses) {
        io_snapshot.eagle_rearm_suggested = false;
        eagle_prev_suggested_             = false;
        commit_diag(all_full ? "eagles_fully_loaded" : "uses_above_threshold", false);
        return;
    }

    // 计算 safe_radius_m (50..100m) 内活体敌人数并执行严格小于 (< enemy_limit) 门控；
    // 敌数读取不可用时（返回 < 0）严格判定为不安全并中止本次自动重装，绝不当成 0 敌人放行！
    const float safe_radius  = std::clamp(cfg.eagle.safe_radius_m, 50.0f, 100.0f);
    const std::int32_t limit = std::clamp(cfg.eagle.enemy_limit, 10, 50);

    const std::int32_t alive_enemies = RefreshAliveEnemiesAndEagleCount(io_snapshot, local_member, safe_radius);
    diag.nearby_enemies = alive_enemies;
    if (alive_enemies < 0) {
        io_snapshot.nearby_alive_enemy_count = 0;
        io_snapshot.eagle_rearm_suggested    = false;
        eagle_prev_suggested_                = false;
        commit_diag("enemy_count_unavailable", false);
        return;
    }
    io_snapshot.nearby_alive_enemy_count = alive_enemies;

    const bool area_safe = (alive_enemies < limit);
    if (!area_safe) {
        io_snapshot.eagle_rearm_suggested = false;
        eagle_prev_suggested_             = false;
        commit_diag("enemy_count_not_low", false);
        return;
    }

    if (eagle_job_active_) {
        io_snapshot.eagle_rearm_suggested = false;
        commit_diag("seq_active", false);
        return;
    }

    const double check_interval = static_cast<double>(std::clamp(cfg.eagle.check_interval_s, 2.0f, 60.0f));
    if (elapsed_sec_ < eagle_retry_after_) {
        io_snapshot.eagle_rearm_suggested = false;
        commit_diag("retry_backoff", false);
        return;
    }
    if (elapsed_sec_ < eagle_next_check_at_) {
        io_snapshot.eagle_rearm_suggested = false;
        commit_diag("check_cooldown", false);
        return;
    }

    // 刷新真实玩家键盘绑定（支持游戏内改键为箭头键/自定义键，仅在 helldivers2.exe 或测试覆写下生效）
    if (EagleKeyBindOverride().active.load(std::memory_order_acquire) ||
        !eagle_binds_loaded_ ||
        elapsed_sec_ >= eagle_binds_next_refresh_at_) {
        LoadRealGameEagleKeyBindings(eagle_open_scan_, eagle_open_toggle_, eagle_dir_scans_);
        eagle_binds_loaded_          = true;
        eagle_binds_next_refresh_at_ = elapsed_sec_ + 10.0;
    }

    const bool effective_has_rearm_row = has_rearm_row || (GetGameDllBase() == 0u);
    if (InputInjectionMutedFlag().load(std::memory_order_relaxed)) {
        io_snapshot.eagle_rearm_suggested = false;
        eagle_prev_suggested_             = false;
        commit_diag("input_muted", false);
        return;
    }
    if (HasPendingScanKeyReleases()) {
        io_snapshot.eagle_rearm_suggested = false;
        eagle_prev_suggested_             = false;
        commit_diag("pending_key_release", false);
        return;
    }
    if (!effective_has_rearm_row) {
        io_snapshot.eagle_rearm_suggested = false;
        eagle_prev_suggested_             = false;
        commit_diag("no_rearm_row", false);
        return;
    }
    if (io_snapshot.in_pause_or_mod_menu) {
        io_snapshot.eagle_rearm_suggested = false;
        eagle_prev_suggested_             = false;
        commit_diag("pause_or_mod_menu", false);
        return;
    }
    if (io_snapshot.ctrl_held) {
        io_snapshot.eagle_rearm_suggested = false;
        eagle_prev_suggested_             = false;
        commit_diag("manual_ctrl_held", false);
        return;
    }
    {
        const std::uint32_t av_eid = UnpackAvatarEntityId(local_member->unit_ref);
        bool av_menu_open = false;
        if (QueryAvatarStratagemMenuActive(av_eid, av_menu_open) && av_menu_open) {
            io_snapshot.eagle_rearm_suggested = false;
            eagle_prev_suggested_             = false;
            commit_diag("manual_stratagem_menu_open", false);
            return;
        }
    }
    if (!IsCurrentProcessForegroundSafe()) {
        io_snapshot.eagle_rearm_suggested = false;
        eagle_prev_suggested_             = false;
        commit_diag("not_foreground", false);
        return;
    }
    if (IsChatBoxActiveSafe()) {
        io_snapshot.eagle_rearm_suggested = false;
        eagle_prev_suggested_             = false;
        commit_diag("chat_active", false);
        return;
    }

    eagle_next_check_at_ = elapsed_sec_ + check_interval;

#if defined(_WIN32)
    if (AcquireSuiteAction(SuiteActionOwner::Eagle)) {
        const double step_gap_s =
            static_cast<double>(std::clamp(cfg.eagle.input_interval_ms, 0, 500)) * 0.001;
        ReadEagleRearmCodeDirections(eagle_code_dirs_, eagle_code_len_);
        eagle_code_idx_         = 0u;
        eagle_ctrl_down_        = false;
        eagle_open_tap_held_    = false;
        eagle_open_menu_waited_ = false;
        eagle_held_dir_scan_    = 0u;
        eagle_job_chosen_kind_  = chosen_kind;
        eagle_job_chosen_uses_  = chosen_uses;
        eagle_step_next_at_     = elapsed_sec_;
        eagle_job_deadline_     = elapsed_sec_ + 3.0 + static_cast<double>(eagle_code_len_) * (step_gap_s + 0.25);
        eagle_job_active_       = true;
        io_snapshot.eagle_rearm_suggested = false;
        diag.seq_state          = "opening";
        commit_diag("ready_to_trigger", false);
        return;
    }
    io_snapshot.eagle_rearm_suggested = false;
    eagle_prev_suggested_             = false;
    commit_diag("suite_action_busy", false);
#else
    io_snapshot.eagle_rearm_suggested = false;
    eagle_prev_suggested_             = false;
    commit_diag("non_win32", false);
#endif
}

// ============================================================================
// 9. [06 补给] 智能补给背包全量 32 项评估 + SendInput 模拟主键盘 5 键自用
// ============================================================================
void TacticalActionsManager::UpdateAutoSupplyAdvisor(
    WorldHudFrameSnapshot& io_snapshot,
    const SquadMemberSnapshot* local_member,
    const Settings& cfg,
    float /*dt_sec*/,
    bool input_blocked) noexcept {
    if (!key5_pressed_ && !supply_pending_) {
        ReleaseSuiteAction(SuiteActionOwner::Supply);
    }

    if (!config::IsSupplyModuleActive(cfg) ||
        local_member == nullptr ||
        !local_member->valid ||
        !local_member->is_alive) {
        ReleasePendingKey5IfDue(/*force_now=*/true);
        supply_has_low_since_       = false;
        supply_pending_             = false;
        supply_pending_pack_entity_ = 0u;
        ReleaseSuiteAction(SuiteActionOwner::Supply);
        return;
    }

#if IF_TACTICAL_HAS_EQUIP_AND_SQUAD
    const std::uint32_t cur_avatar_id = UnpackAvatarEntityId(local_member->unit_ref);
#else
    const std::uint32_t cur_avatar_id = static_cast<std::uint32_t>(local_member->unit_ref & 0xFFFFFFFFULL);
#endif
    if (cur_avatar_id != 0u && supply_last_avatar_id_ != cur_avatar_id) {
        supply_last_avatar_id_      = cur_avatar_id;
        supply_pending_             = false;
        supply_pending_pack_entity_ = 0u;
        supply_has_low_since_       = false;
        supply_next_attempt_at_     = 0.0;
        supply_last_consumed_at_    = -1.0;
    }

    const bool pack_alive =
        local_member->backpack.valid &&
        (local_member->backpack.kind == BackpackKind::SupplyPack);
    const std::uint32_t cur_pack_ent = local_member->backpack.entity_id;
    const std::int32_t  cur_boxes    = local_member->backpack.charges_current;
    const bool          dep_valid    = local_member->backpack.deposit_valid && (cur_boxes >= 0);

    // 1.5s 动作消耗确认状态机（必须在 charges_current < 1 提前返回之前执行，捕获最后一箱 1->0 消耗！
    // 同时核对 backpack.deposit_valid 与 backpack.entity_id == supply_pending_pack_entity_，
    // 绝不将 Deposit 读失败 (-1) 或更换另一只较少格数背包误判为本次补给成功！）
    if (supply_pending_) {
        const bool same_pack =
            (supply_pending_pack_entity_ == 0u && cur_pack_ent == 0u) ||
            (cur_pack_ent != 0u && cur_pack_ent == supply_pending_pack_entity_);
        if (!pack_alive || !same_pack) {
            supply_pending_             = false;
            supply_pending_pack_entity_ = 0u;
            ReleaseSuiteAction(SuiteActionOwner::Supply);
        } else if (dep_valid && cur_boxes < supply_pending_before_boxes_) {
            supply_last_consumed_at_    = elapsed_sec_;
            supply_pending_             = false;
            supply_pending_pack_entity_ = 0u;
            supply_has_low_since_       = false;
            ReleaseSuiteAction(SuiteActionOwner::Supply);
            if (cfg.supply.toast_enabled) {
                ++io_snapshot.auto_supply_triggered_count;
            }
        } else if ((elapsed_sec_ - supply_pending_sent_at_) < 1.5) {
            return; // 等待补给动画完成
        } else {
            // 满 1.5s 未观测到同实体背包格数减少：不加普通冷却，立刻允许重新评估重试
            supply_pending_             = false;
            supply_pending_pack_entity_ = 0u;
            ReleaseSuiteAction(SuiteActionOwner::Supply);
        }
    }

    if (!pack_alive || !dep_valid || cur_boxes < 1) {
        supply_has_low_since_ = false;
        return;
    }

    // 切世界/菜单/聊天/失焦/等待新世界有效快照阻断帧：绝不允许紧急/0ms 延时按下主键盘 5 键
    if (input_blocked) {
        ReleasePendingKey5IfDue(/*force_now=*/true);
        supply_has_low_since_ = false;
        return;
    }

    // 构建 5 类资源快照
    const SupplyEvalItem ev_primary = BuildWeaponSupplyItem(
        local_member->primary, cfg.supply.ammo_basis, cfg.supply.primary_max_override);
    const SupplyEvalItem ev_secondary = BuildWeaponSupplyItem(
        local_member->secondary, cfg.supply.ammo_basis, cfg.supply.secondary_max_override);
    const SupplyEvalItem ev_support = BuildWeaponSupplyItem(
        local_member->support, cfg.supply.ammo_basis, cfg.supply.support_max_override);

    SupplyEvalItem ev_stims{};
    const std::int32_t eff_stims_max =
        (cfg.supply.stims_max_override > 0) ? cfg.supply.stims_max_override : local_member->stims_max;
    ev_stims.state = (local_member->stims >= 0 && eff_stims_max > 0)
        ? SupplyResourceState::Valid
        : SupplyResourceState::Unknown;
    ev_stims.current = (local_member->stims >= 0) ? local_member->stims : 0;
    ev_stims.max     = eff_stims_max;

    SupplyEvalItem ev_grenades{};
    const std::int32_t eff_grenades_max =
        (cfg.supply.grenades_max_override > 0) ? cfg.supply.grenades_max_override : local_member->grenades_max;
    ev_grenades.state = (local_member->grenades >= 0 && eff_grenades_max > 0)
        ? SupplyResourceState::Valid
        : SupplyResourceState::Unknown;
    ev_grenades.current = (local_member->grenades >= 0) ? local_member->grenades : 0;
    ev_grenades.max     = eff_grenades_max;

    // 零针剂紧急补给判定（忽略普通组合、持续延迟和普通冷却）
    const bool emergency =
        cfg.supply.emergency_zero_stim &&
        (ev_stims.state == SupplyResourceState::Valid) &&
        (ev_stims.current <= 0);

    // 普通组合评估 (对齐 src_06_supply.lua ordinary)
    const int m_pri = MatchSingleSupplyCategory(
        ev_primary, true, cfg.supply.preset, cfg.supply.read_policy,
        cfg.supply.primary_mode, cfg.supply.primary_percent, cfg.supply.primary_count);
    const int m_sec = MatchSingleSupplyCategory(
        ev_secondary, true, cfg.supply.preset, cfg.supply.read_policy,
        cfg.supply.secondary_mode, cfg.supply.secondary_percent, cfg.supply.secondary_count);
    const int m_sup = MatchSingleSupplyCategory(
        ev_support, true, cfg.supply.preset, cfg.supply.read_policy,
        cfg.supply.support_mode, cfg.supply.support_percent, cfg.supply.support_count);
    const int m_stm = MatchSingleSupplyCategory(
        ev_stims, false, cfg.supply.preset, cfg.supply.read_policy,
        cfg.supply.stims_mode, cfg.supply.stims_percent, cfg.supply.stims_count);
    const int m_grn = MatchSingleSupplyCategory(
        ev_grenades, false, cfg.supply.preset, cfg.supply.read_policy,
        cfg.supply.grenades_mode, cfg.supply.grenades_percent, cfg.supply.grenades_count);

    const int results[5] = {m_pri, m_sec, m_sup, m_stm, m_grn};
    int matched = 0;
    int total   = 0;
    for (int r : results) {
        if (r >= 0) {
            ++total;
            if (r > 0) {
                ++matched;
            }
        }
    }

    bool ordinary_match = false;
    if (total > 0) {
        const std::int32_t comb = (cfg.supply.combine_mode <= 0) ? 1 : std::clamp(cfg.supply.combine_mode, 1, 3);
        if (comb == 1) {
            ordinary_match = (matched == total);
        } else if (comb == 2) {
            ordinary_match = (matched > 0);
        } else {
            const int req = std::clamp(cfg.supply.min_matches, 1, 5);
            ordinary_match = (total >= req) && (matched >= req);
        }
    }

    if (ordinary_match) {
        if (!supply_has_low_since_) {
            supply_has_low_since_ = true;
            supply_low_since_     = elapsed_sec_;
        }
    } else {
        supply_has_low_since_ = false;
    }

    double delay_s = 0.0;
    switch (cfg.supply.stable_delay_choice) {
        case 1:  delay_s = 0.0; break;
        case 2:  delay_s = 0.5; break;
        case 3:  delay_s = 1.0; break;
        case 4:  delay_s = 2.0; break;
        default: delay_s = static_cast<double>(std::clamp(cfg.supply.sustain_delay_sec, 0.0f, 5.0f)); break;
    }
    const bool normal_ready =
        ordinary_match && supply_has_low_since_ && ((elapsed_sec_ - supply_low_since_) >= delay_s);

    if (!emergency && !normal_ready) {
        return;
    }

    // 最小重试保护间隔 1.0s
    if (elapsed_sec_ < supply_next_attempt_at_) {
        return;
    }

    // 普通补给冷却（紧急零针剂绕过此项！）
    if (!emergency && supply_last_consumed_at_ >= 0.0) {
        const double normal_until =
            supply_last_consumed_at_ + static_cast<double>(std::clamp(cfg.supply.cooldown_sec, 0.0f, 30.0f));
        if (elapsed_sec_ < normal_until) {
            return;
        }
    }

    // 保留箱检查
    const std::int32_t reserved = std::clamp(cfg.supply.keep_reserve_boxes, 0, 3);
    if (cur_boxes <= reserved && !(emergency && cfg.supply.emergency_use_reserve)) {
        supply_has_low_since_ = false;
        return;
    }

    // 暂停菜单、聊天框、非前台、开镜右键 (VK_RBUTTON) 或 R 键换弹期间暂缓自动补给
    const bool ads_or_reload_held =
#if defined(_WIN32)
        ((::GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0) ||
        ((::GetAsyncKeyState(0x52) & 0x8000) != 0);
#else
        false;
#endif
    if (io_snapshot.in_pause_or_mod_menu || IsChatBoxActiveSafe() || ads_or_reload_held) {
        return;
    }

    // 仅提示模式 (activation_mode == 0)
    if (cfg.supply.activation_mode == 0) {
        if (!AcquireSuiteAction(SuiteActionOwner::Supply)) {
            return;
        }
        supply_next_attempt_at_  = elapsed_sec_ + std::max(1.0, static_cast<double>(cfg.supply.cooldown_sec));
        supply_last_consumed_at_ = elapsed_sec_;
        supply_has_low_since_    = false;
        if (cfg.supply.toast_enabled) {
            ++io_snapshot.auto_supply_triggered_count;
        }
        ReleaseSuiteAction(SuiteActionOwner::Supply);
        return;
    }

    // 模式 2（原生严格校检后安全执行）：与模式 1 区分，发送前严格复核背包实体身份、实际余量、
    // 真实补给需求空间 (has_supply_need_space) 及无战备 Ctrl 等阻断动作，全部通过后再走安全执行路径
    if (cfg.supply.activation_mode == 2) {
        if (io_snapshot.ctrl_held || cur_pack_ent == 0u) {
            return;
        }
        const auto has_room = [](const SupplyEvalItem& item) noexcept -> bool {
            return (item.state == SupplyResourceState::Valid) && (item.max > 0) && (item.current < item.max);
        };
        const auto has_weapon_room = [](const WeaponSlotSnapshot& w) noexcept -> bool {
            return w.valid && !w.is_heat_weapon && w.max_mags > 0 && w.spare_mags >= 0 && w.spare_mags < w.max_mags;
        };
        const bool has_supply_need_space =
            has_room(ev_primary) || has_room(ev_secondary) || has_room(ev_support) ||
            has_room(ev_stims) || has_room(ev_grenades) ||
            has_weapon_room(local_member->primary) ||
            has_weapon_room(local_member->secondary) ||
            has_weapon_room(local_member->support);
        if (!has_supply_need_space) {
            return;
        }

#if IF_TACTICAL_HAS_EQUIP_AND_SQUAD
        if (GetGameDllBase() != 0u) {
            EquipmentReader::InventorySlots live_slots{};
            BackpackSnapshot live_bp{};
            if (!EquipmentReader::ResolveInventorySlots(local_member->unit_ref, live_slots) ||
                live_slots.backpack != cur_pack_ent ||
                !EquipmentReader::ReadBackpackEntity(live_slots.backpack, live_bp) ||
                !live_bp.valid ||
                live_bp.kind != BackpackKind::SupplyPack ||
                !live_bp.deposit_valid ||
                live_bp.charges_current != cur_boxes ||
                (live_bp.charges_current <= reserved && !(emergency && cfg.supply.emergency_use_reserve))) {
                return;
            }
        }
#endif
    }

    if (!AcquireSuiteAction(SuiteActionOwner::Supply)) {
        return;
    }

    // 测试禁用按键注入模式（与 AudioMutedFlag 解耦；在模式 2 严格校验通过之后结算）
    if (InputInjectionMutedFlag().load(std::memory_order_relaxed)) {
        supply_next_attempt_at_  = elapsed_sec_ + std::max(1.0, static_cast<double>(cfg.supply.cooldown_sec));
        supply_last_consumed_at_ = elapsed_sec_;
        supply_has_low_since_    = false;
        if (cfg.supply.toast_enabled) {
            ++io_snapshot.auto_supply_triggered_count;
        }
        ReleaseSuiteAction(SuiteActionOwner::Supply);
        return;
    }

#if defined(_WIN32)
    if (!key5_pressed_ && !HasPendingScanKeyReleases() && IsCurrentProcessForegroundSafe()) {
        if (PressManagedScanKey(kScanCode_Key5)) {
            key5_pressed_                = true;
            key5_release_at_             = elapsed_sec_ + 0.12; // 0.12s 跨帧释放
            supply_next_attempt_at_      = elapsed_sec_ + 1.0;
            supply_has_low_since_        = false;
            supply_pending_              = true;
            supply_pending_before_boxes_ = cur_boxes;
            supply_pending_pack_entity_  = cur_pack_ent;
            supply_pending_sent_at_      = elapsed_sec_;
            if (cfg.master.audio_enabled && cfg.supply.sound_enabled) {
                PlayStratagemReadySnap();
            }
            return;
        }
    }
#endif

    supply_next_attempt_at_ = elapsed_sec_ + 1.0;
    ReleaseSuiteAction(SuiteActionOwner::Supply);
}

// ============================================================================
// 10. [05 队友] 原版 QScan（长按物理 T 键满 1.5s / 自动扫描）屏幕敌人标签数据源
// ============================================================================
void TacticalActionsManager::UpdateQScanTargets(
    WorldHudFrameSnapshot& io_snapshot,
    const SquadMemberSnapshot* local_member,
    const Settings& cfg,
    float /*dt_sec*/) noexcept {
#if IF_TACTICAL_HAS_EQUIP_AND_SQUAD
    QScanDiagnostics diag{};
    diag.qscan_enabled = cfg.master.enabled && cfg.master.mod_squad && cfg.qscan.enabled;
    diag.auto_scan     = cfg.qscan.auto_scan;
    diag.phase_ok      = (io_snapshot.phase == GamePhase::InMission);
    diag.menu_ok       = !io_snapshot.in_pause_or_mod_menu && !cfg.squad.preview_mock_data;

    const bool qscan_allowed =
        diag.qscan_enabled &&
        !cfg.squad.preview_mock_data &&
        diag.phase_ok &&
        local_member != nullptr &&
        local_member->valid &&
        local_member->is_alive;

    if (!qscan_allowed) {
        if (qscan_entry_count_ > 0u || qscan_active_ || io_snapshot.qscan_active || io_snapshot.qscan_count > 0) {
            ClearQScanTracking(&io_snapshot);
        }
        diag.abort_reason = !cfg.master.enabled ? "master_disabled"
                          : (!diag.phase_ok ? "not_in_mission"
                          : (!diag.qscan_enabled ? "module_disabled"
                          : (cfg.squad.preview_mock_data ? "preview_mock"
                          : ((local_member == nullptr || !local_member->valid) ? "no_local_member"
                                                                               : "local_dead"))));
        last_qscan_diag_ = diag;
        return;
    }

    std::uintptr_t health_mgr = 0;
    if (!SafeReadGameGlobalPtr(tactical_rva::kHealthComponentPtr, health_mgr)) {
        ClearQScanTracking(&io_snapshot);
        diag.abort_reason = (GetGameDllBase() == 0u) ? "no_game_dll" : "no_health_mgr";
        last_qscan_diag_  = diag;
        return;
    }
    if (qscan_last_health_mgr_ != 0u && qscan_last_health_mgr_ != health_mgr) {
        ClearQScanTracking(&io_snapshot);
        qscan_cached_faction_valid_ = false;
        qscan_cached_faction_ttl_   = 0u;
    }
    qscan_last_health_mgr_ = health_mgr;

    const bool  heavy_only = cfg.qscan.heavy_only;
    const float radius_m   = std::clamp(cfg.qscan.range_m, 50.0f, 100.0f);
    const auto  cap_limit  = static_cast<std::size_t>(std::clamp(cfg.qscan.max_targets, 5, 50));

    // 若开启仅重甲过滤，立即淘汰已追踪列表中非重甲目标
    if (heavy_only && qscan_entry_count_ > 0u) {
        std::size_t dst = 0u;
        for (std::size_t i = 0u; i < qscan_entry_count_; ++i) {
            if (qscan_entries_[i].active && qscan_entries_[i].is_heavy) {
                qscan_entries_[dst++] = qscan_entries_[i];
            }
        }
        qscan_entry_count_ = dst;
    }
    if (qscan_entry_count_ > 0u) {
        qscan_had_targets_ = true;
    }

    // 1. 推进发现触发状态机（auto_scan 首轮加速完整扫描并持续增量扫描）
    const bool  auto_mode   = cfg.qscan.auto_scan;
    const float auto_period = std::clamp(cfg.qscan.auto_interval_s, 5.0f, 30.0f);

    if (auto_mode) {
        qscan_t_holding_      = false;
        qscan_wait_t_release_ = true;
        if (!qscan_prev_auto_mode_) {
            qscan_discovery_cursor_  = 0u;
            qscan_first_round_done_  = false;
            qscan_sweep_alive_       = 0u;
            qscan_sweep_matched_     = 0u;
            qscan_sweep_in_range_    = 0u;
            qscan_auto_next_at_      = elapsed_sec_ + static_cast<double>(auto_period);
        } else if (std::fabs(qscan_prev_auto_period_ - auto_period) > 0.05f) {
            qscan_auto_next_at_ = elapsed_sec_ + static_cast<double>(auto_period);
        }
        qscan_prev_auto_period_ = auto_period;
        qscan_active_           = true;
    } else {
        if (qscan_prev_auto_mode_) {
            qscan_active_           = false;
            qscan_discovery_cursor_ = 0u;
            qscan_first_round_done_ = false;
            qscan_sweep_alive_      = 0u;
            qscan_sweep_matched_    = 0u;
            qscan_sweep_in_range_   = 0u;
            qscan_wait_t_release_   = true;
        }
        bool t_down = false;
#if defined(_WIN32)
        if (!InputInjectionMutedFlag().load(std::memory_order_relaxed) &&
            !io_snapshot.in_pause_or_mod_menu &&
            IsCurrentProcessForegroundSafe()) {
            t_down = (::GetAsyncKeyState(0x54) < 0); // VK_T = 0x54
        }
#endif
        if (qscan_wait_t_release_) {
            if (!t_down) {
                qscan_wait_t_release_ = false;
            }
            t_down = false;
        }
        if (!t_down) {
            qscan_t_holding_        = false;
            qscan_active_           = false;
            qscan_discovery_cursor_ = 0u;
            qscan_first_round_done_ = false;
        } else {
            if (!qscan_t_holding_) {
                qscan_t_holding_    = true;
                qscan_t_hold_start_ = elapsed_sec_;
            }
            const double need_hold = static_cast<double>(std::clamp(cfg.qscan.hold_trigger_s, 0.2f, 5.0f));
            const bool   want_act  = ((elapsed_sec_ - qscan_t_hold_start_) >= need_hold);
            if (want_act && !qscan_active_) {
                qscan_discovery_cursor_ = 0u;
                qscan_first_round_done_ = false;
                qscan_sweep_alive_      = 0u;
                qscan_sweep_matched_    = 0u;
                qscan_sweep_in_range_   = 0u;
            }
            qscan_active_ = want_act;
        }
    }
    qscan_prev_auto_mode_    = auto_mode;
    io_snapshot.qscan_active = qscan_active_;
    diag.qscan_active        = qscan_active_;

    if (!qscan_active_ && qscan_entry_count_ == 0u) {
        io_snapshot.qscan_count = 0;
        for (auto& qt : io_snapshot.qscan_targets) {
            qt = QScanTargetItem{};
        }
        diag.abort_reason = "inactive";
        last_qscan_diag_  = diag;
        return;
    }

    // 测距原点：优先本机 world_pos，无效时无缝回退使用 io_snapshot.camera_pos（仅当两者均无效才中止）
    float ox = local_member->world_pos[0];
    float oy = local_member->world_pos[1];
    float oz = local_member->world_pos[2];
    const float cam_ox = io_snapshot.camera_pos[0];
    const float cam_oy = io_snapshot.camera_pos[1];
    const float cam_oz = io_snapshot.camera_pos[2];
    const bool  cam_finite = std::isfinite(cam_ox) && std::isfinite(cam_oy) && std::isfinite(cam_oz);
    const bool  cam_pos_ok = cam_finite &&
        (io_snapshot.view_proj_valid || (std::fabs(cam_ox) + std::fabs(cam_oy) + std::fabs(cam_oz) > 0.001f));

    bool local_pos_ok = false;
    if (GetGameDllBase() != 0u) {
        local_pos_ok = local_member->world_pos_valid &&
                       std::isfinite(ox) && std::isfinite(oy) && std::isfinite(oz);
    } else {
        local_pos_ok = std::isfinite(ox) && std::isfinite(oy) && std::isfinite(oz) &&
                       (local_member->world_pos_valid || !cam_pos_ok ||
                        (std::fabs(ox) + std::fabs(oy) + std::fabs(oz) > 0.001f));
    }

    bool used_cam_origin = false;
    if (!local_pos_ok) {
        if (cam_pos_ok) {
            ox              = cam_ox;
            oy              = cam_oy;
            oz              = cam_oz;
            used_cam_origin = true;
        } else {
            ClearQScanTracking(&io_snapshot);
            diag.qscan_active    = false;
            diag.used_cam_origin = false;
            diag.origin_ok       = false;
            diag.abort_reason    = "no_origin";
            last_qscan_diag_     = diag;
            return;
        }
    }
    diag.used_cam_origin = used_cam_origin;
    diag.origin_ok       = true;

    const std::uintptr_t inv_sent_addr = ResolveGameRva(squad_rva::kInvalidEntitySentinel0);
    const std::uint32_t  inv_sentinel  = (inv_sent_addr != 0u)
        ? SafeReadValue<std::uint32_t>(inv_sent_addr, 0xFFFFFFFFu)
        : 0xFFFFFFFFu;

    std::uint32_t live_cnt = 0u;
    if (!ReadClampedHealthLiveCount(health_mgr, live_cnt)) {
        ClearQScanTracking(&io_snapshot);
        diag.qscan_active = false;
        diag.abort_reason = "health_bounds_invalid";
        last_qscan_diag_  = diag;
        return;
    }
    diag.health_live_cnt = live_cnt;

    std::uintptr_t desc_arr  = 0;
    std::uintptr_t state_arr = 0;
    std::uintptr_t ext_arr   = 0;
    if (!SafeReadPtr(health_mgr + kHealth_DescPtrArrayOff, desc_arr) ||
        !SafeReadPtr(health_mgr + kHealth_StateArrayPtrOff, state_arr)) {
        ClearQScanTracking(&io_snapshot);
        diag.qscan_active = false;
        diag.abort_reason = "read_arr_failed";
        last_qscan_diag_  = diag;
        return;
    }
    (void)SafeReadPtr(health_mgr + kHealth_ExtArrayPtrOff, ext_arr);

    std::uint32_t squad_avatar_ids[kMaxSquadMembers]{};
    for (std::size_t si = 0u; si < kMaxSquadMembers; ++si) {
        if (io_snapshot.squad[si].valid) {
            squad_avatar_ids[si] = UnpackAvatarEntityId(io_snapshot.squad[si].unit_ref);
        }
    }
    auto is_squad_avatar_id = [&](std::uint32_t eid) noexcept -> bool {
        if (eid == 0u || eid == inv_sentinel || eid == 0xFFFFFFFFu) {
            return true;
        }
        for (std::uint32_t sid : squad_avatar_ids) {
            if (sid != 0u && sid == eid) {
                return true;
            }
        }
        return false;
    };

    // 按 health_mgr 缓存 FactionComponentView（每 30 帧或读错/失败/切换 health_mgr 时立即重查）
    FactionComponentView faction_view{};
    bool faction_view_from_cache = false;
    if (qscan_cached_faction_valid_ &&
        qscan_cached_faction_health_mgr_ == health_mgr &&
        qscan_cached_faction_ttl_ > 0u) {
        --qscan_cached_faction_ttl_;
        faction_view.mgr        = qscan_cached_faction_mgr_;
        faction_view.rows       = qscan_cached_faction_rows_;
        faction_view.valid      = true;
        faction_view_from_cache = true;
    } else if (ResolveFactionComponentView(faction_view)) {
        qscan_cached_faction_health_mgr_ = health_mgr;
        qscan_cached_faction_mgr_        = faction_view.mgr;
        qscan_cached_faction_rows_       = faction_view.rows;
        qscan_cached_faction_valid_      = true;
        qscan_cached_faction_ttl_        = 29u;
    } else {
        qscan_cached_faction_valid_ = false;
        qscan_cached_faction_ttl_   = 0u;
    }

    // 已追踪老目标极速刷新通道：验证 5 字段身份未变后直接复用阵营/名字/cls/max_hp，
    // 只读 cur_hp/death + ResolveUnitWorldPosition + desc_after 复核（砍掉 60%+ 重复内存读与目录查表）
    auto refresh_tracked_enemy_by_dense_idx = [&](std::uint32_t dense_idx,
                                                  std::uint32_t cur_live_cnt,
                                                  QScanTrackedEntry& tr) noexcept -> bool {
        if (dense_idx >= cur_live_cnt || cur_live_cnt > kMaxHealthLiveScanCap) {
            return false;
        }
        if (heavy_only && !tr.is_heavy) {
            return false;
        }

        const std::uintptr_t st_base =
            state_arr + static_cast<std::uintptr_t>(dense_idx) * kHealth_StateStride;
        const std::int32_t  cur_hp = SafeReadValue<std::int32_t>(st_base + kHealth_StateCurHpOff, 0);
        const std::uint32_t death  = SafeReadValue<std::uint32_t>(st_base + kHealth_StateDeathOff, 2u);
        if (cur_hp <= 0 || death >= 2u) {
            return false;
        }

        std::uintptr_t dptr = 0;
        if (!SafeReadPtr(desc_arr + static_cast<std::uintptr_t>(dense_idx) * sizeof(std::uintptr_t), dptr) ||
            dptr != tr.desc_ptr) {
            return false;
        }
        RawEntityDesc24 d{};
        if (!SafeRead(dptr, d) ||
            d.entity_id != tr.entity_id ||
            d.unit_ref != tr.unit_ref_raw ||
            d.type_hash != tr.type_hash ||
            d.network_id != tr.network_id) {
            return false;
        }

        float pos[3]{};
        if (!SquadReader::ResolveUnitWorldPosition(tr.unit_ref_raw, pos) ||
            !std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2])) {
            return false;
        }

        // 读后复核 EntityDescriptor 与存活状态，防同帧槽位复用
        RawEntityDesc24 d_after{};
        const std::int32_t  hp_after    = SafeReadValue<std::int32_t>(st_base + kHealth_StateCurHpOff, 0);
        const std::uint32_t death_after = SafeReadValue<std::uint32_t>(st_base + kHealth_StateDeathOff, 2u);
        if (!SafeRead(dptr, d_after) ||
            d_after.entity_id != d.entity_id ||
            d_after.unit_ref != d.unit_ref ||
            d_after.type_hash != d.type_hash ||
            d_after.network_id != d.network_id ||
            hp_after <= 0 ||
            death_after >= 2u) {
            return false;
        }

        const float dx   = pos[0] - ox;
        const float dy   = pos[1] - oy;
        const float dz   = pos[2] - oz;
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!std::isfinite(dist) || dist > radius_m) {
            return false;
        }

        tr.world_pos[0]   = pos[0];
        tr.world_pos[1]   = pos[1];
        tr.world_pos[2]   = pos[2];
        tr.distance_m     = dist;
        tr.hp             = static_cast<float>(hp_after);
        tr.hp_max         = std::max(1.0f, std::max(tr.hp_max, tr.hp));
        tr.pos_fail_since = -1.0;
        return true;
    };

    // 2. 已追踪目标活跃刷新分频至每 2 帧（~30Hz，首次有目标立即刷新，跳过帧复用坐标并实时重算距离/60Hz 投影）
    const bool do_tracked_refresh =
        (qscan_entry_count_ > 0u) && ((qscan_track_refresh_phase_++ & 1u) == 0u);
    if (do_tracked_refresh) {
        for (std::size_t idx_t = 0u; idx_t < qscan_entry_count_; ++idx_t) {
            QScanTrackedEntry& tr = qscan_entries_[idx_t];
            std::uint32_t hp_idx  = 0u;
            if (!tr.active ||
                !SquadReader::LookupEcsDenseIndex(
                    health_mgr + kHealth_HashMapOffset, tr.entity_id, inv_sentinel, hp_idx) ||
                !refresh_tracked_enemy_by_dense_idx(hp_idx, live_cnt, tr)) {
                tr.active = false;
            }
        }

        // 压实存活目标并按重甲优先、距离由近及远排序裁剪至 cap_limit
        std::size_t dst = 0u;
        for (std::size_t i = 0u; i < qscan_entry_count_; ++i) {
            if (qscan_entries_[i].active) {
                qscan_entries_[dst++] = qscan_entries_[i];
            }
        }
        qscan_entry_count_ = dst;
        std::sort(
            qscan_entries_,
            qscan_entries_ + qscan_entry_count_,
            [](const QScanTrackedEntry& a, const QScanTrackedEntry& b) noexcept {
                return QScanEntryBetter(a.is_heavy, a.distance_m, a.entity_id, b.is_heavy, b.distance_m, b.entity_id);
            });
        if (qscan_entry_count_ > cap_limit) {
            qscan_entry_count_ = cap_limit;
        }
    } else if (qscan_entry_count_ > 0u) {
        // 跳过刷新帧：0 引擎内存读，仅更新与当前测距原点的欧氏距离并维持上限裁剪
        for (std::size_t i = 0u; i < qscan_entry_count_; ++i) {
            QScanTrackedEntry& tr = qscan_entries_[i];
            if (!tr.active) {
                continue;
            }
            const float dx   = tr.world_pos[0] - ox;
            const float dy   = tr.world_pos[1] - oy;
            const float dz   = tr.world_pos[2] - oz;
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (std::isfinite(dist)) {
                tr.distance_m = dist;
            }
        }
        if (qscan_entry_count_ > cap_limit) {
            qscan_entry_count_ = cap_limit;
        }
    }

    auto sample_enemy_by_dense_idx = [&](std::uint32_t dense_idx,
                                         std::uint32_t cur_live_cnt,
                                         QScanTrackedEntry& out_e,
                                         bool* out_alive_cand = nullptr,
                                         bool* out_matched_cand = nullptr,
                                         std::size_t* out_existing_idx = nullptr) noexcept -> bool {
        if (out_existing_idx != nullptr) {
            *out_existing_idx = kMaxQScanTargets;
        }
        if (dense_idx >= cur_live_cnt || cur_live_cnt > kMaxHealthLiveScanCap) {
            return false;
        }

        // 先验存活判定：cur_hp > 0 && death < 2u（death == 1u 仍为活体，>= 2u 才算死亡！）
        const std::uintptr_t st_base =
            state_arr + static_cast<std::uintptr_t>(dense_idx) * kHealth_StateStride;
        const std::int32_t  cur_hp = SafeReadValue<std::int32_t>(st_base + kHealth_StateCurHpOff, 0);
        const std::uint32_t death  = SafeReadValue<std::uint32_t>(st_base + kHealth_StateDeathOff, 2u);
        if (cur_hp <= 0 || death >= 2u) {
            return false;
        }

        std::uintptr_t dptr = 0;
        if (!SafeReadPtr(desc_arr + static_cast<std::uintptr_t>(dense_idx) * sizeof(std::uintptr_t), dptr)) {
            return false;
        }
        RawEntityDesc24 d{};
        if (!SafeRead(dptr, d) ||
            d.entity_id == 0u ||
            d.entity_id == inv_sentinel ||
            is_squad_avatar_id(d.entity_id) ||
            d.unit_ref == 0u ||
            d.unit_ref == 0xFFFFFFFFu) {
            return false;
        }

        // 若该实体 5 字段身份已命中 qscan_entries_ 已追踪老目标，直接复用其已知阵营/名字/cls/max_hp，
        // 跳过 QueryEntityFaction4B、ext_arr max_hp 与目录分类查表！
        for (std::size_t k = 0u; k < qscan_entry_count_; ++k) {
            const QScanTrackedEntry& ex = qscan_entries_[k];
            if (ex.active &&
                ex.desc_ptr == dptr &&
                ex.entity_id == d.entity_id &&
                ex.unit_ref_raw == d.unit_ref &&
                ex.type_hash == d.type_hash &&
                ex.network_id == d.network_id) {
                if (out_alive_cand != nullptr) {
                    *out_alive_cand = true;
                }
                if (heavy_only && !ex.is_heavy) {
                    return false;
                }
                if (out_matched_cand != nullptr) {
                    *out_matched_cand = true;
                }
                if (out_existing_idx != nullptr) {
                    *out_existing_idx = k;
                }
                if (do_tracked_refresh) {
                    // 本帧 Step 2 刚完成该目标的坐标/血量/desc_after 权威刷新，直接零重复读复用！
                    out_e = ex;
                    return (ex.distance_m <= radius_m);
                }
                // 奇数帧跳过 Step 2 时仅做极速位置 + desc_after 复核并原位复用分类元数据
                float pos[3]{};
                if (!SquadReader::ResolveUnitWorldPosition(d.unit_ref, pos) ||
                    !std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2])) {
                    return false;
                }
                RawEntityDesc24 d_after{};
                const std::int32_t  hp_after    = SafeReadValue<std::int32_t>(st_base + kHealth_StateCurHpOff, 0);
                const std::uint32_t death_after = SafeReadValue<std::uint32_t>(st_base + kHealth_StateDeathOff, 2u);
                if (!SafeRead(dptr, d_after) ||
                    d_after.entity_id != d.entity_id ||
                    d_after.unit_ref != d.unit_ref ||
                    d_after.type_hash != d.type_hash ||
                    d_after.network_id != d.network_id ||
                    hp_after <= 0 ||
                    death_after >= 2u) {
                    return false;
                }
                const float dx   = pos[0] - ox;
                const float dy   = pos[1] - oy;
                const float dz   = pos[2] - oz;
                const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (!std::isfinite(dist) || dist > radius_m) {
                    return false;
                }
                out_e                = ex;
                out_e.world_pos[0]   = pos[0];
                out_e.world_pos[1]   = pos[1];
                out_e.world_pos[2]   = pos[2];
                out_e.distance_m     = dist;
                out_e.hp             = static_cast<float>(hp_after);
                out_e.hp_max         = std::max(1.0f, std::max(ex.hp_max, out_e.hp));
                out_e.pos_fail_since = -1.0;
                return true;
            }
        }

        if (IsNonEnemyHardExcluded(d.type_hash)) {
            return false;
        }

        std::uint32_t entity_faction = 0u;
        bool faction_read_err = false;
        (void)QueryEntityFaction4B(faction_view, d.entity_id, inv_sentinel, entity_faction, &faction_read_err);
        if (faction_read_err) {
            qscan_cached_faction_valid_ = false;
            qscan_cached_faction_ttl_   = 0u;
            if (faction_view_from_cache) {
                faction_view_from_cache = false;
                if (ResolveFactionComponentView(faction_view)) {
                    qscan_cached_faction_health_mgr_ = health_mgr;
                    qscan_cached_faction_mgr_        = faction_view.mgr;
                    qscan_cached_faction_rows_       = faction_view.rows;
                    qscan_cached_faction_valid_      = true;
                    qscan_cached_faction_ttl_        = 29u;
                    (void)QueryEntityFaction4B(faction_view, d.entity_id, inv_sentinel, entity_faction);
                }
            }
        }
        if (entity_faction == kFaction_SuperEarth) {
            return false;
        }
        if (out_alive_cand != nullptr) {
            *out_alive_cand = true;
        }

        float max_hp = static_cast<float>(cur_hp);
        if (ext_arr != 0u) {
            const std::int32_t cand_max = SafeReadValue<std::int32_t>(
                ext_arr + static_cast<std::uintptr_t>(dense_idx) * kHealth_ExtStride + kHealth_ExtMaxHpOff,
                0);
            if (cand_max >= cur_hp && cand_max <= 10000000) {
                max_hp = static_cast<float>(cand_max);
            }
        }

        QScanEnemyMatch cls{};
        if (!ClassifyQScanEnemy(d.type_hash, max_hp, entity_faction, cls)) {
            return false;
        }
        if (heavy_only && !cls.is_heavy) {
            return false;
        }
        if (out_matched_cand != nullptr) {
            *out_matched_cand = true;
        }

        // 每帧实时刷新目标位置：拿不到有效新坐标立即返回 false 剔除，绝不卡死在初次位置！
        float pos[3]{};
        if (!SquadReader::ResolveUnitWorldPosition(d.unit_ref, pos) ||
            !std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2])) {
            return false;
        }

        // 读后复核 EntityDescriptor 与存活状态，防同帧槽位复用
        RawEntityDesc24 d_after{};
        const std::int32_t  hp_after    = SafeReadValue<std::int32_t>(st_base + kHealth_StateCurHpOff, 0);
        const std::uint32_t death_after = SafeReadValue<std::uint32_t>(st_base + kHealth_StateDeathOff, 2u);
        if (!SafeRead(dptr, d_after) ||
            d_after.entity_id != d.entity_id ||
            d_after.unit_ref != d.unit_ref ||
            d_after.type_hash != d.type_hash ||
            d_after.network_id != d.network_id ||
            hp_after <= 0 ||
            death_after >= 2u) {
            return false;
        }

        const float dx   = pos[0] - ox;
        const float dy   = pos[1] - oy;
        const float dz   = pos[2] - oz;
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!std::isfinite(dist) || dist > radius_m) {
            return false;
        }

        out_e.active         = true;
        out_e.is_heavy       = cls.is_heavy;
        out_e.tier           = cls.tier;
        out_e.entity_id      = d.entity_id;
        out_e.unit_ref_raw   = d.unit_ref;
        out_e.network_id     = d.network_id;
        out_e.desc_ptr       = dptr;
        out_e.type_hash      = d.type_hash;
        out_e.world_pos[0]   = pos[0];
        out_e.world_pos[1]   = pos[1];
        out_e.world_pos[2]   = pos[2];
        out_e.distance_m     = dist;
        out_e.hp             = static_cast<float>(hp_after);
        out_e.hp_max         = std::max(1.0f, max_hp);
        out_e.pos_fail_since = -1.0;
        CopySafeUtf8(out_e.name_zh, sizeof(out_e.name_zh), cls.name_zh);
        CopySafeUtf8(out_e.name_en, sizeof(out_e.name_en), cls.name_en);
        return true;
    };

    // 3. 活跃发现期扫描：首轮加速大批量完成全表扫描，后续持续高效增量扫描
    if (qscan_active_) {
        if (live_cnt == 0u) {
            qscan_discovery_cursor_     = 0u;
            qscan_last_alive_enemies_   = 0u;
            qscan_last_matched_enemies_ = 0u;
            qscan_last_in_range_cnt_    = 0u;
            qscan_sweep_alive_          = 0u;
            qscan_sweep_matched_        = 0u;
            qscan_sweep_in_range_       = 0u;
            qscan_first_round_done_     = true;
            qscan_had_targets_          = (qscan_entry_count_ > 0u);
        } else {
            if (qscan_discovery_cursor_ >= live_cnt) {
                qscan_discovery_cursor_ = 0u;
                qscan_sweep_alive_      = 0u;
                qscan_sweep_matched_    = 0u;
                qscan_sweep_in_range_   = 0u;
            }
            const std::uint32_t batch_size =
                !qscan_first_round_done_ ? kQScanFirstRoundBatchSize : kQScanIncrementalBatchSize;
            const std::uint32_t stop = std::min(live_cnt, qscan_discovery_cursor_ + batch_size);
            for (std::uint32_t idx = qscan_discovery_cursor_; idx < stop; ++idx) {
                bool        alive_cand   = false;
                bool        matched_cand = false;
                std::size_t existing_idx = kMaxQScanTargets;
                QScanTrackedEntry cand{};
                const bool captured = sample_enemy_by_dense_idx(
                    idx, live_cnt, cand, &alive_cand, &matched_cand, &existing_idx);
                if (alive_cand) {
                    ++qscan_sweep_alive_;
                }
                if (matched_cand) {
                    ++qscan_sweep_matched_;
                }
                if (!captured) {
                    continue;
                }
                ++qscan_sweep_in_range_;

                if (existing_idx < qscan_entry_count_) {
                    if (!do_tracked_refresh) {
                        qscan_entries_[existing_idx] = cand;
                    }
                    continue;
                }

                bool updated_existing = false;
                for (std::size_t k = 0u; k < qscan_entry_count_; ++k) {
                    if (qscan_entries_[k].entity_id == cand.entity_id &&
                        qscan_entries_[k].unit_ref_raw == cand.unit_ref_raw) {
                        qscan_entries_[k] = cand;
                        updated_existing  = true;
                        break;
                    }
                }
                if (updated_existing) {
                    continue;
                }

                if (qscan_entry_count_ < cap_limit) {
                    qscan_entries_[qscan_entry_count_++] = cand;
                } else {
                    std::size_t worst_idx = 0u;
                    for (std::size_t k = 1u; k < qscan_entry_count_; ++k) {
                        if (QScanEntryBetter(
                                qscan_entries_[worst_idx].is_heavy,
                                qscan_entries_[worst_idx].distance_m,
                                qscan_entries_[worst_idx].entity_id,
                                qscan_entries_[k].is_heavy,
                                qscan_entries_[k].distance_m,
                                qscan_entries_[k].entity_id)) {
                            worst_idx = k;
                        }
                    }
                    if (QScanEntryBetter(
                            cand.is_heavy, cand.distance_m, cand.entity_id,
                            qscan_entries_[worst_idx].is_heavy,
                            qscan_entries_[worst_idx].distance_m,
                            qscan_entries_[worst_idx].entity_id)) {
                        qscan_entries_[worst_idx] = cand;
                    }
                }
            }
            if (stop >= live_cnt) {
                qscan_last_alive_enemies_   = qscan_sweep_alive_;
                qscan_last_matched_enemies_ = qscan_sweep_matched_;
                qscan_last_in_range_cnt_    = qscan_sweep_in_range_;
                qscan_sweep_alive_          = 0u;
                qscan_sweep_matched_        = 0u;
                qscan_sweep_in_range_       = 0u;
                qscan_discovery_cursor_     = 0u;
                qscan_first_round_done_     = true;
                qscan_had_targets_          = (qscan_entry_count_ > 0u);
            } else {
                qscan_discovery_cursor_ = stop;
            }
        }
    }
    io_snapshot.qscan_active = qscan_active_;
    diag.qscan_active        = qscan_active_;
    if (qscan_entry_count_ > 0u) {
        qscan_had_targets_ = true;
    }

    // 4. 发布前复核世界与 HealthComponent 指针及数组表仍有效，防止切图竞态发布脏数据
    {
        std::uintptr_t pub_hm    = 0u;
        std::uintptr_t pub_desc  = 0u;
        std::uintptr_t pub_state = 0u;
        std::uint32_t  pub_live  = 0u;
        if (!SafeReadGameGlobalPtr(tactical_rva::kHealthComponentPtr, pub_hm) ||
            pub_hm != health_mgr ||
            !ReadClampedHealthLiveCount(pub_hm, pub_live) ||
            !SafeReadPtr(pub_hm + kHealth_DescPtrArrayOff, pub_desc) ||
            !SafeReadPtr(pub_hm + kHealth_StateArrayPtrOff, pub_state) ||
            pub_desc != desc_arr ||
            pub_state != state_arr) {
            ClearQScanTracking(&io_snapshot);
            diag.qscan_active = false;
            diag.abort_reason = "health_changed_mid_tick";
            last_qscan_diag_  = diag;
            return;
        }
    }

    // 输出排序后的 QScanTargetItem 快照并执行相机前方 & 屏幕裁剪投影
    std::sort(
        qscan_entries_,
        qscan_entries_ + qscan_entry_count_,
        [](const QScanTrackedEntry& a, const QScanTrackedEntry& b) noexcept {
            return QScanEntryBetter(a.is_heavy, a.distance_m, a.entity_id, b.is_heavy, b.distance_m, b.entity_id);
        });

    float vp_w = 1920.0f;
    float vp_h = 1080.0f;
#if defined(_WIN32)
    QueryForegroundClientViewport(vp_w, vp_h);
#endif

    const float cam_x    = io_snapshot.camera_pos[0];
    const float cam_y    = io_snapshot.camera_pos[1];
    const float cam_z    = io_snapshot.camera_pos[2];
    const float fwd_norm = std::sqrt(
        io_snapshot.camera_fwd[0] * io_snapshot.camera_fwd[0] +
        io_snapshot.camera_fwd[1] * io_snapshot.camera_fwd[1] +
        io_snapshot.camera_fwd[2] * io_snapshot.camera_fwd[2]);
    const bool  has_fwd  = std::isfinite(fwd_norm) && (fwd_norm > 0.1f);
    const float fwd_x    = has_fwd ? (io_snapshot.camera_fwd[0] / fwd_norm) : 0.0f;
    const float fwd_y    = has_fwd ? (io_snapshot.camera_fwd[1] / fwd_norm) : 0.0f;
    const float fwd_z    = has_fwd ? (io_snapshot.camera_fwd[2] / fwd_norm) : 0.0f;

    std::int32_t out_cnt = 0;
    for (std::size_t i = 0u; i < qscan_entry_count_ && out_cnt < static_cast<std::int32_t>(kMaxQScanTargets); ++i) {
        QScanTrackedEntry& src = qscan_entries_[i];
        if (!src.active ||
            !std::isfinite(src.world_pos[0]) ||
            !std::isfinite(src.world_pos[1]) ||
            !std::isfinite(src.world_pos[2]) ||
            !std::isfinite(src.distance_m)) {
            src.active = false;
            continue;
        }

        QScanTargetItem dst{};
        dst.valid         = true;
        dst.is_demo       = false;
        dst.is_heavy      = src.is_heavy;
        dst.tier          = src.tier;
        dst.entity_id     = src.entity_id;
        dst.unit_ref      = PackSquadUnitHandle(src.entity_id, src.unit_ref_raw);
        dst.type_hash     = src.type_hash;
        dst.world_pos[0]  = src.world_pos[0];
        dst.world_pos[1]  = src.world_pos[1];
        dst.world_pos[2]  = src.world_pos[2];
        dst.head_offset_z = 0.9f; // 原版 src_05_squad.lua L12199: V(p.x, p.y, p.z + .9)
        dst.distance_m    = src.distance_m;
        dst.hp            = src.hp;
        dst.hp_max        = src.hp_max;
        CopySafeUtf8(dst.name_zh, sizeof(dst.name_zh), src.name_zh);
        CopySafeUtf8(dst.name_en, sizeof(dst.name_en), src.name_en);

        dst.on_screen = false;
        if (io_snapshot.view_proj_valid && !io_snapshot.in_pause_or_mod_menu) {
            const float wx = dst.world_pos[0];
            const float wy = dst.world_pos[1];
            const float wz = dst.world_pos[2] + dst.head_offset_z;

            bool in_front = true;
            if (has_fwd) {
                const float dot = (wx - cam_x) * fwd_x + (wy - cam_y) * fwd_y + (wz - cam_z) * fwd_z;
                in_front = (dot > 0.5f); // 原版 V.dot(wp - cp, fwd) > .5
            }

            if (in_front) {
                const float* m = io_snapshot.view_proj;
                const float w_col_norm = m[3] * m[3] + m[7] * m[7] + m[11] * m[11];
                const float w_row_norm = m[12] * m[12] + m[13] * m[13] + m[14] * m[14];
                const bool  use_row_major_col_vec =
                    (w_col_norm < 1.0e-6f && std::fabs(m[15]) < 1.0e-6f) ||
                    (w_col_norm < 1.0e-4f && w_row_norm > 0.25f);
                const float cx = use_row_major_col_vec
                    ? (m[0] * wx + m[1] * wy + m[2]  * wz + m[3])
                    : (wx * m[0] + wy * m[4] + wz * m[8]  + m[12]);
                const float cy = use_row_major_col_vec
                    ? (m[4] * wx + m[5] * wy + m[6]  * wz + m[7])
                    : (wx * m[1] + wy * m[5] + wz * m[9]  + m[13]);
                const float cw = use_row_major_col_vec
                    ? (m[12] * wx + m[13] * wy + m[14] * wz + m[15])
                    : (wx * m[3] + wy * m[7] + wz * m[11] + m[15]);
                if (std::isfinite(cx) && std::isfinite(cy) && std::isfinite(cw) && cw > 0.5f) {
                    const float inv_w = 1.0f / cw;
                    const float ndc_x = cx * inv_w;
                    const float ndc_y = cy * inv_w;
                    if (std::isfinite(ndc_x) && std::isfinite(ndc_y) &&
                        ndc_x >= -1.0f && ndc_x <= 1.0f &&
                        ndc_y >= -1.0f && ndc_y <= 1.0f) {
                        const float sx = (ndc_x * 0.5f + 0.5f) * vp_w;
                        const float sy = (0.5f - ndc_y * 0.5f) * vp_h;
                        if (std::isfinite(sx) && std::isfinite(sy)) {
                            dst.screen_x  = sx;
                            dst.screen_y  = sy;
                            dst.on_screen = true;
                        }
                    }
                }
            }
        }

        io_snapshot.qscan_targets[out_cnt++] = dst;
    }
    io_snapshot.qscan_count = out_cnt;
    for (std::int32_t zi = out_cnt; zi < static_cast<std::int32_t>(kMaxQScanTargets); ++zi) {
        io_snapshot.qscan_targets[zi] = QScanTargetItem{};
    }

    diag.alive_enemies   = qscan_first_round_done_ ? qscan_last_alive_enemies_ : qscan_sweep_alive_;
    diag.matched_enemies = qscan_first_round_done_ ? qscan_last_matched_enemies_ : qscan_sweep_matched_;
    diag.in_range_cnt    = qscan_first_round_done_ ? qscan_last_in_range_cnt_ : qscan_sweep_in_range_;
    diag.tracked_cnt     = static_cast<std::uint32_t>(qscan_entry_count_);
    diag.emitted_cnt     = static_cast<std::uint32_t>(out_cnt);
    diag.abort_reason    = "ok";
    last_qscan_diag_     = diag;
#else
    QScanDiagnostics diag{};
    diag.qscan_enabled = cfg.master.enabled && cfg.master.mod_squad && cfg.qscan.enabled;
    diag.auto_scan     = cfg.qscan.auto_scan;
    diag.phase_ok      = (io_snapshot.phase == GamePhase::InMission);
    diag.menu_ok       = !io_snapshot.in_pause_or_mod_menu && !cfg.squad.preview_mock_data;
    diag.abort_reason  = "standalone_no_readers";
    last_qscan_diag_   = diag;
    (void)local_member;
#endif
}

// ============================================================================
// 11. [04 地图] 地面未装备空弹支援武器与空背包扫描
// ============================================================================
void TacticalActionsManager::UpdateEmptyWeaponDistances(
    WorldHudFrameSnapshot& io_snapshot,
    const SquadMemberSnapshot* local_member,
    const Settings& cfg) noexcept {
    // 架构分工：若 Step 6C EquipmentReader 已作为权威生产者完成实机全量采集，则绝不覆盖/清空其结果
    if (io_snapshot.empty_gear_scanned_by_reader) {
        return;
    }
    if (!config::IsEmptyModuleActive(cfg) && !cfg.empty.show_teammate_empty) {
        io_snapshot.empty_weapon_count = 0;
        return;
    }
    if (!cfg.master.enabled || !cfg.master.mod_empty) {
        io_snapshot.empty_weapon_count = 0;
        return;
    }

    if (local_member == nullptr || !local_member->valid) {
        io_snapshot.empty_weapon_count = 0;
        return;
    }

    float lx = local_member->world_pos[0];
    float ly = local_member->world_pos[1];
    float lz = local_member->world_pos[2];
    bool local_pos_valid =
        (local_member->world_pos_valid || GetGameDllBase() == 0u) &&
        std::isfinite(lx) && std::isfinite(ly) && std::isfinite(lz) &&
        (local_member->world_pos_valid ||
         (std::fabs(lx) + std::fabs(ly) + std::fabs(lz) > 0.001f));
    if (!local_pos_valid) {
        const float cx = io_snapshot.camera_pos[0];
        const float cy = io_snapshot.camera_pos[1];
        const float cz = io_snapshot.camera_pos[2];
        if (std::isfinite(cx) && std::isfinite(cy) && std::isfinite(cz) &&
            (io_snapshot.view_proj_valid ||
             (std::fabs(cx) + std::fabs(cy) + std::fabs(cz) > 0.001f))) {
            lx              = cx;
            ly              = cy;
            lz              = cz;
            local_pos_valid = true;
        }
    }

    const float max_dist = std::clamp(cfg.empty.max_distance_m, 5.0f, 300.0f);

#if IF_TACTICAL_HAS_EQUIP_AND_SQUAD
    // 收集全队全部 6 类装备槽（主/副/支援/背包/手雷/联动背包），杜绝将玩家正持有的装备误标为地面空弹包体
    std::uint32_t equipped_now[kMaxSquadMembers * 6u]{};
    std::size_t   equipped_now_cnt = 0u;

    const std::uintptr_t inv_sent_addr = ResolveGameRva(squad_rva::kInvalidEntitySentinel0);
    const std::uint32_t  inv_sentinel  = (inv_sent_addr != 0u)
        ? SafeReadValue<std::uint32_t>(inv_sent_addr, 0xFFFFFFFFu)
        : 0xFFFFFFFFu;

    auto push_equipped = [&](std::uint32_t ent_id) noexcept {
        if (ent_id == 0u || ent_id == inv_sentinel || ent_id == 0xFFFFFFFFu) {
            return;
        }
        for (std::size_t k = 0u; k < equipped_now_cnt; ++k) {
            if (equipped_now[k] == ent_id) {
                return;
            }
        }
        if (equipped_now_cnt < (kMaxSquadMembers * 6u)) {
            equipped_now[equipped_now_cnt++] = ent_id;
        }
    };

    auto register_tracked = [&](std::uint32_t ent_id,
                                std::uint32_t linked_pack,
                                bool is_pack,
                                bool is_local_owner) noexcept {
        if (ent_id == 0u || ent_id == inv_sentinel || ent_id == 0xFFFFFFFFu) {
            return;
        }
        for (auto& g : tracked_gear_) {
            if (g.used && g.entity_id == ent_id) {
                g.linked_pack_id = linked_pack;
                g.is_backpack    = is_pack;
                g.miss_frames    = 0u;
                // 双向归属更新：队友拾起曾由本机携带过的装备时更新回 false
                g.owner_is_local = is_local_owner;
                return;
            }
        }
        TrackedGearEntry& slot = tracked_gear_[tracked_gear_cursor_ % kMaxTrackedGear];
        ++tracked_gear_cursor_;
        slot.entity_id      = ent_id;
        slot.linked_pack_id = linked_pack;
        slot.miss_frames    = 0u;
        slot.used           = true;
        slot.is_backpack    = is_pack;
        slot.owner_is_local = is_local_owner;
    };

    for (std::size_t s = 0u; s < kMaxSquadMembers; ++s) {
        const SquadMemberSnapshot& m = io_snapshot.squad[s];
        if (!m.valid || m.unit_ref == 0ULL) {
            continue;
        }
        EquipmentReader::InventorySlots slots{};
        if (!EquipmentReader::ResolveInventorySlots(m.unit_ref, slots)) {
            continue;
        }
        push_equipped(slots.primary);
        push_equipped(slots.secondary);
        push_equipped(slots.grenade);
        if (slots.support != 0u && slots.support != inv_sentinel && slots.support != 0xFFFFFFFFu) {
            push_equipped(slots.support);
            register_tracked(slots.support, slots.paired_backpack, false, m.is_local);
        }
        if (slots.backpack != 0u && slots.backpack != inv_sentinel && slots.backpack != 0xFFFFFFFFu) {
            push_equipped(slots.backpack);
            register_tracked(slots.backpack, 0u, true, m.is_local);
        }
        if (slots.paired_backpack != 0u &&
            slots.paired_backpack != inv_sentinel &&
            slots.paired_backpack != 0xFFFFFFFFu &&
            slots.paired_backpack != slots.backpack) {
            push_equipped(slots.paired_backpack);
        }
    }

    auto is_currently_equipped = [&](std::uint32_t ent_id) noexcept -> bool {
        for (std::size_t k = 0u; k < equipped_now_cnt; ++k) {
            if (equipped_now[k] == ent_id) {
                return true;
            }
        }
        return false;
    };

    constexpr std::uintptr_t kEsEntityMapOff   = 15845752u; // +0xF1C978
    constexpr std::uintptr_t kEsDescriptorsOff = 15944160u; // +0xF349E0
    constexpr std::uintptr_t kEsDescStride     = 0x18u;

    EmptySupportWeaponItem scanned[kMaxEmptySupportWeapons]{};
    std::int32_t           scanned_cnt = 0;

    std::uintptr_t entity_root = 0;
    if (local_pos_valid && SafeReadGameGlobalPtr(tactical_rva::kEntitySystemRootPtr, entity_root)) {
        for (auto& g : tracked_gear_) {
            if (!g.used) {
                continue;
            }
            if (g.entity_id == 0u || g.entity_id == inv_sentinel || g.entity_id == 0xFFFFFFFFu) {
                g = TrackedGearEntry{};
                continue;
            }
            if (is_currently_equipped(g.entity_id)) {
                g.miss_frames = 0u;
                continue;
            }
            if (g.owner_is_local && !cfg.empty.enabled) {
                continue;
            }
            if (!g.owner_is_local && !cfg.empty.show_teammate_empty) {
                continue;
            }

            std::uint32_t desc_idx = 0u;
            if (!SquadReader::LookupEcsDenseIndex(
                    entity_root + kEsEntityMapOff,
                    g.entity_id,
                    inv_sentinel,
                    desc_idx)) {
                // ECS 中已不存在：已销毁/回收，立即淘汰
                g = TrackedGearEntry{};
                continue;
            }

            RawEntityDesc24 desc{};
            if (!SafeRead(
                    entity_root + kEsDescriptorsOff + static_cast<std::uintptr_t>(desc_idx) * kEsDescStride,
                    desc) ||
                desc.entity_id != g.entity_id ||
                desc.type_hash == 0ULL ||
                desc.unit_ref == 0u ||
                desc.unit_ref == 0xFFFFFFFFu) {
                // 描述符已失效或被复用：立即淘汰
                g = TrackedGearEntry{};
                continue;
            }

            float wpos[3]{};
            if (!SquadReader::ResolveUnitWorldPosition(desc.unit_ref, wpos) ||
                !std::isfinite(wpos[0]) || !std::isfinite(wpos[1]) || !std::isfinite(wpos[2]) ||
                std::fabs(wpos[0]) > 1.0e6f || std::fabs(wpos[1]) > 1.0e6f || std::fabs(wpos[2]) > 1.0e6f ||
                (std::fabs(wpos[0]) + std::fabs(wpos[1]) + std::fabs(wpos[2]) < 0.01f)) {
                if (++g.miss_frames >= 30u) {
                    g = TrackedGearEntry{};
                }
                continue;
            }
            g.miss_frames = 0u;

            if (!local_pos_valid) {
                continue;
            }
            const float dx   = wpos[0] - lx;
            const float dy   = wpos[1] - ly;
            const float dz   = wpos[2] - lz;
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (!std::isfinite(dist) || dist < 0.0f || dist > max_dist) {
                continue;
            }

            bool is_empty_item = false;
            char item_name[48]{};

            if (!g.is_backpack) {
                if (desc.type_hash == 0x35A61296619CC47EULL || // LAS-99 类星体（无限）
                    desc.type_hash == 0x96DE9CD50F7306E6ULL) { // ARC-3 电弧（无限）
                    continue;
                }
                WeaponSlotSnapshot ws{};
                if (EquipmentReader::ReadWeaponEntity(g.entity_id, g.linked_pack_id, 3u, ws) && ws.valid) {
                    const bool is_unlimited_weapon =
                        (ws.icon_kind == WeaponIcon_Melee) ||
                        (ws.icon_kind == WeaponIcon_QuasarLaserCannon) ||
                        (ws.item_hash == 0x35A61296619CC47EULL) ||
                        (ws.item_hash == 0x96DE9CD50F7306E6ULL);
                    if (is_unlimited_weapon) {
                        continue;
                    }

                    // 对齐 src_04_empty.lua:163,206:
                    // 1) 含可耗尽备用冰盒的热武器（如 LAS-98）：max_mags > 0 且备用冰盒归零即判空
                    // 2) GR-8 / RL-77 / FAF-14 单发筒：按枪内无弹/需要装填准确判定（不因残留配对背包误漏标）
                    // 3) 常规实弹重武器：弹匣与备弹全部归零
                    const bool is_single_tube_launcher =
                        (desc.type_hash == 0x9F80D67A12A7E40FULL) || // GR-8 无后坐力炮
                        (desc.type_hash == 0x26E40437EA275296ULL) || // RL-77 空爆火箭
                        (desc.type_hash == 0x25AA2FD4643CF4EEULL);   // FAF-14 飞矛

                    const bool loaded_known = (ws.rounds_in_mag >= 0) && (ws.chambered_round >= 0);
                    const bool loaded_empty = loaded_known && ((ws.rounds_in_mag + ws.chambered_round) <= 0);

                    if (ws.is_heat_weapon) {
                        if (ws.max_mags > 0 &&
                            ws.heatsinks_left >= 0 &&
                            ws.heatsinks_left <= 0 &&
                            ws.spare_mags <= 0) {
                            is_empty_item = true;
                            CopySafeUtf8(item_name, sizeof(item_name), ws.name_zh);
                        }
                    } else if (is_single_tube_launcher) {
                        if (ws.mag_capacity > 0 && loaded_empty) {
                            is_empty_item = true;
                            CopySafeUtf8(item_name, sizeof(item_name), ws.name_zh);
                        }
                    } else if ((ws.mag_capacity > 0 || ws.max_mags > 0) &&
                               loaded_empty &&
                               (ws.spare_mags == 0)) {
                        is_empty_item = true;
                        CopySafeUtf8(item_name, sizeof(item_name), ws.name_zh);
                    }
                }
            } else {
                BackpackSnapshot bp{};
                if (EquipmentReader::ReadBackpackEntity(g.entity_id, bp) && bp.valid) {
                    const bool consumable_pack =
                        (bp.kind == BackpackKind::SupplyPack) ||
                        (bp.kind == BackpackKind::C4Pack) ||
                        (bp.kind == BackpackKind::AmmoPack_AC_RR_Spear_Airburst) ||
                        (bp.kind == BackpackKind::PortableHellbomb);
                    // 严格仅当 deposit_valid == true 且 charges_current == 0 才判为空包；读失败 (-1 / !deposit_valid) 绝不生成假空包标记！
                    if (consumable_pack && bp.deposit_valid && bp.charges_max > 0 && bp.charges_current == 0) {
                        is_empty_item = true;
                        CopySafeUtf8(item_name, sizeof(item_name), bp.name_zh);
                    }
                }
            }

            if (!is_empty_item) {
                continue;
            }

            if (item_name[0] == '\0') {
                const char* fallback_zh = EquipmentReader::LookupItemNameZh(desc.type_hash);
                CopySafeUtf8(
                    item_name,
                    sizeof(item_name),
                    fallback_zh != nullptr ? fallback_zh : (g.is_backpack ? "空背包" : "空弹支援武器"));
            }

            EmptySupportWeaponItem out_item{};
            out_item.unit_ref     = PackSquadUnitHandle(g.entity_id, desc.unit_ref);
            out_item.item_hash    = desc.type_hash;
            out_item.world_pos[0] = wpos[0];
            out_item.world_pos[1] = wpos[1];
            out_item.world_pos[2] = wpos[2];
            out_item.distance_m   = dist;
            out_item.is_backpack  = g.is_backpack;
            out_item.is_teammate  = !g.owner_is_local;
            CopySafeUtf8(out_item.name_zh, sizeof(out_item.name_zh), item_name);

            // 精准去重：同实体句柄 / 同 unit_ref / 同位置重影包体不重复上报
            bool duplicate = false;
            for (std::int32_t j = 0; j < scanned_cnt; ++j) {
                const EmptySupportWeaponItem& ex = scanned[j];
                const std::uint32_t ex_eid  = static_cast<std::uint32_t>(ex.unit_ref & 0xFFFFFFFFULL);
                const std::uint32_t ex_uref = static_cast<std::uint32_t>(ex.unit_ref >> 32u);
                if (ex.unit_ref == out_item.unit_ref ||
                    ex_eid == g.entity_id ||
                    (ex_uref != 0u && ex_uref == desc.unit_ref)) {
                    duplicate = true;
                    break;
                }
                if (ex.item_hash == out_item.item_hash && ex.is_backpack == out_item.is_backpack) {
                    const float sx = ex.world_pos[0] - out_item.world_pos[0];
                    const float sy = ex.world_pos[1] - out_item.world_pos[1];
                    const float sz = ex.world_pos[2] - out_item.world_pos[2];
                    if ((sx * sx + sy * sy + sz * sz) < 0.0625f) { // < 0.25m 同包体去重
                        duplicate = true;
                        break;
                    }
                }
            }
            if (!duplicate && scanned_cnt < static_cast<std::int32_t>(kMaxEmptySupportWeapons)) {
                scanned[scanned_cnt++] = out_item;
            }
        }
    }

    if (scanned_cnt > 0) {
        std::sort(
            scanned,
            scanned + scanned_cnt,
            [](const EmptySupportWeaponItem& a, const EmptySupportWeaponItem& b) noexcept {
                return a.distance_m < b.distance_m;
            });
        for (std::int32_t i = 0; i < scanned_cnt; ++i) {
            io_snapshot.empty_weapons[i] = scanned[i];
        }
        io_snapshot.empty_weapon_count = scanned_cnt;
        return;
    }
#endif

    const std::int32_t raw_cnt = std::clamp(
        io_snapshot.empty_weapon_count,
        0,
        static_cast<std::int32_t>(kMaxEmptySupportWeapons));
    std::int32_t kept = 0;

    for (std::int32_t i = 0; i < raw_cnt; ++i) {
        EmptySupportWeaponItem item = io_snapshot.empty_weapons[i];
        // 真实 ECS 扫描产出的句柄高 32 位为非零 UnitRef；当本帧 scanned_cnt==0 时必须淘汰旧帧真实残留，
        // 仅保留离线/合成输入（高 32 位为 0）并执行距离与去重过滤。
        if ((item.unit_ref >> 32u) != 0ULL) {
            continue;
        }
#if IF_TACTICAL_HAS_EQUIP_AND_SQUAD
        const std::uint32_t low_eid = static_cast<std::uint32_t>(item.unit_ref & 0xFFFFFFFFULL);
        if (low_eid != 0u && is_currently_equipped(low_eid)) {
            continue;
        }
#endif
        if (local_pos_valid &&
            std::isfinite(item.world_pos[0]) &&
            std::isfinite(item.world_pos[1]) &&
            std::isfinite(item.world_pos[2])) {
            const float dx = item.world_pos[0] - lx;
            const float dy = item.world_pos[1] - ly;
            const float dz = item.world_pos[2] - lz;
            item.distance_m = std::sqrt(dx * dx + dy * dy + dz * dz);
        }
        if (!std::isfinite(item.distance_m) || item.distance_m < 0.0f || item.distance_m > max_dist) {
            continue;
        }
        bool dup = false;
        for (std::int32_t j = 0; j < kept; ++j) {
            const EmptySupportWeaponItem& ex = io_snapshot.empty_weapons[j];
            if (ex.item_hash == item.item_hash && ex.is_backpack == item.is_backpack) {
                const float sx = ex.world_pos[0] - item.world_pos[0];
                const float sy = ex.world_pos[1] - item.world_pos[1];
                const float sz = ex.world_pos[2] - item.world_pos[2];
                if ((sx * sx + sy * sy + sz * sz) < 0.0625f) {
                    dup = true;
                    break;
                }
            }
        }
        if (!dup) {
            io_snapshot.empty_weapons[kept++] = item;
        }
    }

    io_snapshot.empty_weapon_count = kept;
}

// ============================================================================
// 12. [02 击杀] 重甲每 10 击杀里程碑提示音 & [01 声音] 35 种敌人靠近警报
// ============================================================================
void TacticalActionsManager::UpdateHeavyMilestoneAudio(
    const WorldHudFrameSnapshot& snapshot,
    const SquadMemberSnapshot* local_member,
    const Settings& cfg) noexcept {
    if (local_member == nullptr || !local_member->valid ||
        local_member->slot_index < 0 ||
        static_cast<std::size_t>(local_member->slot_index) >= kMaxSquadMembers) {
        return;
    }

    const PlayerKillStats& ks = snapshot.kill_stats[local_member->slot_index];
    if (!ks.valid) {
        return;
    }

    const std::int32_t cur_heavy = std::max(0, ks.heavy_kills);
    if (last_local_heavy_kills_ < 0) {
        last_local_heavy_kills_ = cur_heavy;
        return;
    }

    if (cur_heavy > last_local_heavy_kills_ &&
        (cur_heavy / 10) > (last_local_heavy_kills_ / 10)) {
        if (cfg.master.audio_enabled &&
            config::IsKillModuleActive(cfg) &&
            cfg.kill.heavy_notice_enabled &&
            cfg.kill.heavy_notice_sound) {
            PlayHeavyMilestoneChime(cfg.kill.heavy_notice_volume);
        }
    }
    last_local_heavy_kills_ = cur_heavy;
}

bool TacticalActionsManager::StartOrSwitchProxTrack(
    ProxTrackKind kind,
    const Settings& cfg) noexcept {
    if (kind == ProxTrackKind::None) {
        StopProxMciDevice();
        RefreshProximityAudioDiagnostics(cfg);
        return false;
    }

#if defined(_WIN32)
    const int vol_mode = std::clamp(cfg.proximity.volume_mode, 0, 2);
    const int base_vol = std::clamp(cfg.proximity.alarm_volume_pct, 0, 100);

    if (prox_active_track_ == kind && (prox_using_mci_ || prox_using_playsound_)) {
        if (prox_last_sent_vol_pct_ != base_vol ||
            prox_last_sent_vol_mode_ != vol_mode ||
            prox_last_vol_track_ != kind ||
            (vol_mode != 2 && prox_volume_overridden_)) {
            ApplyProxProcessVolume(base_vol, vol_mode);
        }
        RefreshProximityAudioDiagnostics(cfg);
        return true;
    }

    const bool allow_beep = (prox_fallback_beep_cd_sec_ <= 0.0f);
    if (allow_beep) {
        prox_fallback_beep_cd_sec_ = std::max(2.2f, std::clamp(cfg.proximity.sound_cooldown_sec, 0.35f, 10.0f));
    }

    // 全部 HWAVEOUT / MCI / PlaySoundW 均投递至异步音频工作线程，TID_SIM 主线程零阻塞！
    if (AsyncAudioWorker* worker = EnsureAudioWorker(); worker != nullptr) {
        AsyncAudioWorker::Cmd cmd{};
        cmd.kind       = AsyncAudioWorker::CmdKind::StartProxTrack;
        cmd.prox_track = kind;
        cmd.param_a    = base_vol;
        cmd.param_b    = (vol_mode & 0xFF) | (allow_beep ? (1 << 8) : 0);
        cmd.seq_id     = ++prox_mci_req_seq_;
        if (worker->Enqueue(cmd)) {
            prox_warmed_mask_       |= (kind == ProxTrackKind::Boss) ? kProxTrackMaskBoss : kProxTrackMaskNormal;
            prox_using_mci_          = false;
            prox_using_playsound_    = false;
            prox_mci_pending_        = true;
            prox_tail_playing_       = false;
            prox_active_track_       = kind;
            prox_active_since_       = elapsed_sec_;
            prox_last_sent_vol_pct_  = base_vol;
            prox_last_sent_vol_mode_ = vol_mode;
            prox_last_vol_track_     = kind;
            prox_volume_overridden_  = (vol_mode == 2);
            RefreshProximityAudioDiagnostics(cfg);
            return true;
        }
    }

    prox_using_mci_       = false;
    prox_using_playsound_ = false;
    prox_mci_pending_     = false;
    prox_active_track_    = ProxTrackKind::None;
    prox_phase_           = ProxPlayPhase::Idle;
    RefreshProximityAudioDiagnostics(cfg);
    return false;
#else
    (void)cfg;
    prox_active_track_ = kind;
    RefreshProximityAudioDiagnostics(cfg);
    return true;
#endif
}

void TacticalActionsManager::UpdateProximityAlertAudio(
    const WorldHudFrameSnapshot& snapshot,
    const SquadMemberSnapshot* local_member,
    const Settings& cfg,
    float dt_sec) noexcept {
    if (prox_fallback_beep_cd_sec_ > 0.0f) {
        prox_fallback_beep_cd_sec_ = std::max(0.0f, prox_fallback_beep_cd_sec_ - dt_sec);
    }

    RefreshProximityAudioDiagnostics(cfg);

    if (!cfg.master.audio_enabled || AudioMutedFlag().load(std::memory_order_relaxed)) {
        if (prox_phase_ != ProxPlayPhase::Idle || prox_using_mci_ || prox_using_playsound_ ||
            prox_mci_pending_ || prox_tail_playing_ || prox_volume_overridden_ || prox_is_test_preview_) {
            StopProxMciDevice();
        }
        ReleaseProximityPcmTracks(kProxTrackMaskAll);
        prox_watchdog_latched_ = false;
        RefreshProximityAudioDiagnostics(cfg);
        return;
    }

    const bool prox_sound_active = config::IsProximityModuleActive(cfg) && cfg.proximity.sound_enabled;
    if (!prox_sound_active ||
        local_member == nullptr ||
        !local_member->valid ||
        !local_member->is_alive) {
        if (prox_is_test_preview_) {
            StepTestProximityPreviewTimer(cfg, dt_sec);
            if (!prox_is_test_preview_ && !prox_sound_active) {
                ReleaseProximityPcmTracks(kProxTrackMaskAll);
            }
            RefreshProximityAudioDiagnostics(cfg);
            return;
        }
        if (prox_phase_ != ProxPlayPhase::Idle || prox_using_mci_ || prox_using_playsound_ ||
            prox_mci_pending_ || prox_tail_playing_ || prox_volume_overridden_) {
            StopProxMciDevice();
        }
        if (!prox_sound_active) {
            ReleaseProximityPcmTracks(kProxTrackMaskAll);
        }
        prox_watchdog_latched_ = false;
        RefreshProximityAudioDiagnostics(cfg);
        return;
    }

    const int   vol_mode     = std::clamp(cfg.proximity.volume_mode, 0, 2);
    const int   base_vol_pct = std::clamp(cfg.proximity.alarm_volume_pct, 0, 100);
    const float normal_enter = std::clamp(cfg.proximity.alert_distance_m, 10.0f, 150.0f);
    const float boss_enter   = std::clamp(cfg.proximity.boss_distance_m,   20.0f, 250.0f);
    const float normal_exit  = normal_enter * sfx::kProxHysteresis; // 1.10x 离开迟滞
    const float boss_exit    = boss_enter   * sfx::kProxHysteresis;

    const float eff_boss_thr =
        (prox_active_track_ == ProxTrackKind::Boss && prox_phase_ == ProxPlayPhase::Playing)
            ? boss_exit
            : boss_enter;
    const float eff_norm_thr =
        (prox_active_track_ == ProxTrackKind::Normal && prox_phase_ == ProxPlayPhase::Playing)
            ? normal_exit
            : normal_enter;

    const std::int32_t threat_n = std::clamp(
        snapshot.threat_count,
        0,
        static_cast<std::int32_t>(kMaxProximityThreats));

    bool boss_in_range   = false;
    bool normal_in_range = false;

    for (std::int32_t i = 0; i < threat_n; ++i) {
        const ProximityThreatItem& th = snapshot.threats[i];
        if (!std::isfinite(th.distance_m) || th.distance_m < 0.0f) {
            continue;
        }

        // 若携带真实 64 位类型哈希，严格按 enemy_01..enemy_35 独立开关过滤（含利维坦/噪轰引擎/蟑龙变体）
        bool is_boss_target = false;
        if (th.type_hash != 0ULL) {
            if (!IsConfiguredProximityThreatEnabled(cfg.proximity, th.type_hash)) {
                continue;
            }
            is_boss_target = IsProximityBossTypeHash(th.type_hash);
        } else {
            is_boss_target = (th.tier == ThreatTier_Apex);
            if (!is_boss_target && th.tier < ThreatTier_Heavy) {
                continue;
            }
        }

        // boss_sound_enabled == false 时按普通距离档 eff_norm_thr (20m) 判定，绝不借用 Boss 60m 距离！
        if (is_boss_target && cfg.proximity.boss_sound_enabled) {
            if (th.distance_m <= eff_boss_thr) {
                boss_in_range = true;
                break;
            }
        } else if (th.distance_m <= eff_norm_thr) {
            normal_in_range = true;
        }
    }

    const ProxTrackKind desired_track = boss_in_range
        ? ProxTrackKind::Boss
        : (normal_in_range ? ProxTrackKind::Normal : ProxTrackKind::None);

    // 情况 A: 范围内存在勾选的大型敌人或 Boss
    if (desired_track != ProxTrackKind::None) {
        prox_is_test_preview_          = false;
        test_prox_audio_remaining_sec_ = 0.0f;

        if (prox_watchdog_latched_) {
            RefreshProximityAudioDiagnostics(cfg);
            return;
        }

        const bool was_fading     = (prox_phase_ == ProxPlayPhase::Fading);
        const bool was_tail_fade  = was_fading && prox_tail_playing_;
        if (was_tail_fade) {
#if defined(_WIN32)
            if (audio_worker_ != nullptr && audio_worker_->running_) {
                AsyncAudioWorker::Cmd cmd{};
                cmd.kind = AsyncAudioWorker::CmdKind::StopProxTailOnly;
                (void)audio_worker_->Enqueue(cmd);
            }
#endif
            prox_tail_playing_    = false;
            prox_using_mci_       = false;
            prox_using_playsound_ = false;
            prox_mci_pending_     = false;
        }

        prox_hold_elapsed_sec_ = 0.0f;
        prox_fade_elapsed_sec_ = 0.0f;
        prox_phase_            = ProxPlayPhase::Playing;

        const bool stream_active = prox_using_mci_ || prox_using_playsound_;
        if (was_fading && stream_active) {
            ApplyProxProcessVolume(base_vol_pct, vol_mode);
        }

        // 5 分钟单次持续报警看门狗保护 (对齐 src_01_proximity.lua L1447)，离开范围后立即解锁刷新
        if (stream_active && prox_active_since_ > 0.0 && (elapsed_sec_ - prox_active_since_) > 300.0) {
            StopProxMciDevice();
            prox_watchdog_latched_ = true;
            RefreshProximityAudioDiagnostics(cfg);
            return;
        }

        if (was_tail_fade ||
            prox_active_track_ != desired_track ||
            (!prox_mci_pending_ && !stream_active && prox_fallback_beep_cd_sec_ <= 0.0f)) {
            (void)StartOrSwitchProxTrack(desired_track, cfg);
        } else if (stream_active) {
            if (prox_last_sent_vol_pct_ != base_vol_pct ||
                prox_last_sent_vol_mode_ != vol_mode ||
                prox_last_vol_track_ != prox_active_track_ ||
                (vol_mode != 2 && prox_volume_overridden_)) {
                ApplyProxProcessVolume(base_vol_pct, vol_mode);
            }
        }
        WarmupProximityAudioPaths(cfg);
        RefreshProximityAudioDiagnostics(cfg);
        return;
    }

    // 离开全部威胁范围：立刻解除 5 分钟看门狗锁存，保证下次重新进入范围正常再响
    prox_watchdog_latched_ = false;

    // 情况 B: 范围内已清空；若当前为试听音轨则仅推进 2.5s 试听倒计时，否则执行 1.0s Hold -> 3.0s Fade 状态机
    if (prox_is_test_preview_) {
        StepTestProximityPreviewTimer(cfg, dt_sec);
        RefreshProximityAudioDiagnostics(cfg);
        return;
    }

    // 用户关闭 Boss 专属音时，若当前仍在播放/维持/淡出 Boss 专属轨且无普通重甲接管，立即停播而非继续走 Hold/Fade！
    if (!cfg.proximity.boss_sound_enabled && prox_active_track_ == ProxTrackKind::Boss) {
        StopProxMciDevice();
        WarmupProximityAudioPaths(cfg);
        RefreshProximityAudioDiagnostics(cfg);
        return;
    }

    WarmupProximityAudioPaths(cfg);

    if (prox_phase_ == ProxPlayPhase::Idle) {
        RefreshProximityAudioDiagnostics(cfg);
        return;
    }

    if (prox_phase_ == ProxPlayPhase::Playing) {
        prox_phase_            = ProxPlayPhase::Holding;
        prox_hold_elapsed_sec_ = 0.0f;
    }

    if (prox_phase_ == ProxPlayPhase::Holding) {
        prox_hold_elapsed_sec_ += dt_sec;
        if (prox_hold_elapsed_sec_ < sfx::kProxHoldS) {
            RefreshProximityAudioDiagnostics(cfg);
            return;
        }

        prox_phase_            = ProxPlayPhase::Fading;
        prox_fade_elapsed_sec_ = 0.0f;

#if defined(_WIN32)
        if (prox_using_mci_) {
            // HWAVEOUT 首选路径：3.0s 内平滑线性降采样增益至 0，vol_mode==0 也零触碰系统/游戏音量！
            const int start_pct = (vol_mode == 2) ? base_vol_pct : 100;
            ApplyProxProcessVolume(start_pct, vol_mode);
        } else if (vol_mode == 0) {
            // MCI / PlaySoundW 降级路径下的 off 模式：有 tail 则播 tail，无 tail 则停止
            if (AsyncAudioWorker* worker = EnsureAudioWorker(); worker != nullptr) {
                AsyncAudioWorker::Cmd cmd{};
                cmd.kind    = AsyncAudioWorker::CmdKind::StartProxTail;
                cmd.param_a = base_vol_pct;
                (void)worker->Enqueue(cmd);
                prox_using_mci_       = false;
                prox_using_playsound_ = false;
                prox_mci_pending_     = false;
                prox_tail_playing_    = true;
                prox_last_sent_vol_pct_  = -1;
                prox_last_sent_vol_mode_ = -1;
                RefreshProximityAudioDiagnostics(cfg);
                return;
            }
            StopProxMciDevice();
        } else {
            const int start_pct = (vol_mode == 2) ? base_vol_pct : 100;
            ApplyProxProcessVolume(start_pct, vol_mode);
        }
#else
        StopProxMciDevice();
#endif
        RefreshProximityAudioDiagnostics(cfg);
        return;
    }

    if (prox_phase_ == ProxPlayPhase::Fading) {
        prox_fade_elapsed_sec_ += dt_sec;
        const float frac = prox_fade_elapsed_sec_ / sfx::kProxFadeS;
        if (frac >= 1.0f || prox_fade_elapsed_sec_ > (sfx::kProxFadeS + 2.0f)) {
            StopProxMciDevice();
            RefreshProximityAudioDiagnostics(cfg);
            return;
        }
        if (prox_using_mci_ || vol_mode != 0) {
            const float base_fade = (vol_mode == 2) ? static_cast<float>(base_vol_pct) : 100.0f;
            const int   faded_vol = static_cast<int>(std::lround(base_fade * std::max(0.0f, 1.0f - frac)));
            ApplyProxProcessVolume(faded_vol, vol_mode);
        }
    }
    RefreshProximityAudioDiagnostics(cfg);
}

} // namespace icefeather
