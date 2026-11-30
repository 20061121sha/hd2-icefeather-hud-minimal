#pragma once
#ifndef ICEFEATHER_CORE_SHARED_TYPES_HPP_
#define ICEFEATHER_CORE_SHARED_TYPES_HPP_

// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: src/core/shared_types.hpp
// 职责:
//   定义全局统一的无锁平凡可拷贝 (Trivially Copyable / Standard Layout POD) 帧快照协议，
//   供底层 SOA 逆向读取器 (Readers)、战术辅助模块 (Modules)、D3D12 HUD 渲染器 (UI)
//   以及生命周期主控 (Main/Settings) 跨线程零分配、零锁竞争共享使用。
// ============================================================================

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace icefeather {

// ============================================================================
// 1. 游戏阶段状态机枚举
// ============================================================================
enum class GamePhase : std::uint8_t {
    Unknown        = 0, // 未知 / 主菜单 / 未进入游戏世界
    ShipBridge     = 1, // 超级驱逐舰舰桥 (Super Destroyer)
    Loading        = 2, // 空投潜入 / 切图加载中
    InMission      = 3, // 地面实战任务进行中
    PostMissionMvp = 4, // 任务结束撤离 / 结算 10 秒 MVP 高光展示阶段
};

// ============================================================================
// 2. 武器槽位图标分类与实时弹药/热量快照
// ============================================================================
enum WeaponIconKind : std::uint32_t {
    WeaponIcon_None               = 0,  // 未知或未装备
    WeaponIcon_AssaultRifle       = 1,  // 突击步枪
    WeaponIcon_MarksmanRifle      = 2,  // 精确射手步枪
    WeaponIcon_SubmachineGun      = 3,  // 冲锋枪
    WeaponIcon_Shotgun            = 4,  // 霰弹枪
    WeaponIcon_Explosive          = 5,  // 爆炸类主副武器（十字弓/爆裂铳/榴弹手枪等）
    WeaponIcon_EnergyLaser        = 6,  // 激光/持续光束热量武器（镰刀/双刃镰/激光大炮/匕首）
    WeaponIcon_PlasmaArc          = 7,  // 等离子/电弧武器（焦土/净化者/电弧发射器/闪电喷）
    WeaponIcon_Pistol             = 8,  // 常规手枪/左轮/微冲副武器
    WeaponIcon_Melee              = 9,  // 近战武器（电击长矛/电击警棍/战斧/军刀）
    WeaponIcon_MachineGun         = 10, // 机枪支援武器（MG-43/盟友/重机枪）
    WeaponIcon_AntiMaterielRifle  = 11, // 反器材步枪 (AMR)
    WeaponIcon_Autocannon         = 12, // 机炮 (AC-8)
    WeaponIcon_RecoillessRifle    = 13, // 无后坐力炮 (GR-8)
    WeaponIcon_ExpendableLauncher = 14, // 一次性反坦克筒 / 突击兵 (EAT-17 / Commando)
    WeaponIcon_Flamethrower       = 15, // 火焰/毒气喷射器
    WeaponIcon_Railgun            = 16, // 磁轨炮 (RS-422)
    WeaponIcon_GrenadeLauncher    = 17, // 榴弹发射器 / 裂片弹发射器
    WeaponIcon_QuasarLaserCannon  = 18, // 类星体加农炮 (LAS-99)
    WeaponIcon_GuidedLauncher     = 19, // 长矛 / 空爆火箭 / WASP 发射器
    WeaponIcon_Other              = 20, // 其他特种支援武器
};

struct WeaponSlotSnapshot {
    bool          valid{false};          // 槽位是否有效装备
    bool          is_heat_weapon{false}; // 是否为激光/热量型武器
    std::uint16_t reserved_pad0{0};      // 显式对齐填充
    std::uint32_t icon_kind{0};          // 武器图标分类 (见 WeaponIconKind)
    std::uint64_t item_hash{0};          // 武器实体或数据源 64 位 MurmurHash64A
    std::uint64_t icon_hash{0};          // 原生 HUD 图标纹理/材质 64 位哈希（来自 DL EncyclopediaEntry/Spottable）
    std::int32_t  rounds_in_mag{0};      // 当前弹匣内剩余子弹数（不含膛内）
    std::int32_t  mag_capacity{0};       // 标准单弹匣容量上限
    std::int32_t  chambered_round{0};    // 膛内子弹数（0 或 1，用于 +1 高精度显示）
    std::int32_t  spare_mags{0};         // 当前剩余备用弹匣数（或备弹总数）
    std::int32_t  max_mags{0};           // 最大备用弹匣上限
    float         heat_ratio{0.0f};      // 实时过热比例 [0.0f, 1.0f]
    std::int32_t  heatsinks_left{0};     // 剩余备用散热片/冰盒数
    char          name_zh[64]{};         // UTF-8 简体中文武器名称（NUL 结尾）
};

// ============================================================================
// 3. 全系列背包分类与真实状态快照（含 R24 招牌 C4 炸药计数与补给包 4 格）
// ============================================================================
enum class BackpackKind : std::uint8_t {
    None                          = 0, // 未装备背包
    SupplyPack                    = 1, // B-1 补给背包（0~4 格真实剩余补给）
    ShieldPack                    = 2, // SH-32 能量护盾生成包 / SH-51 定向护盾
    JumpPack                      = 3, // LIFT-850 喷气背包
    HoverPack                     = 4, // LIFT-860 悬浮背包
    C4Pack                        = 5, // C4 遥控炸药背包（真实剩余炸药块数）
    GuardDog                      = 6, // AX 系列守卫犬无人机背包（实弹/激光/毒气/电弧）
    AmmoPack_AC_RR_Spear_Airburst = 7, // 支援武器专用弹药背包（机炮/无后坐力炮/长矛/空爆/WASP等）
    PortableHellbomb              = 8, // B-100 便携式地狱火炸弹背包
    Other                         = 9, // 其他特种背包（传送包/防弹护盾等）
};

struct BackpackSnapshot {
    BackpackKind  kind{BackpackKind::None}; // 背包具体类型枚举
    bool          valid{false};             // 是否携带有效背包（通常与 kind != None 同步）
    bool          is_active{false};         // 背包是否处于激活/展开/续航工作态
    bool          deposit_valid{false};     // Deposit 储量组件是否成功读出（false 表示未知，绝不当真 0）
    std::int32_t  charges_current{0};       // 当前剩余格数/发数/C4炸药块数（读失败时为 -1）
    std::int32_t  charges_max{0};           // 最大容量格数/发数上限
    float         ratio{0.0f};              // 剩余能量/电量/充能比率 [0.0f, 1.0f]
    float         cooldown_ratio{0.0f};     // 冷却恢复或过载重生进度比率 [0.0f, 1.0f]
    std::uint32_t entity_id{0u};            // 背包实体 ECS ID（用于 06 消耗确认防换包误判与 C4 类型校验）
    std::uint64_t item_hash{0};             // 背包实体 64 位哈希
    std::uint64_t icon_hash{0};             // 原生 HUD 背包图标纹理 64 位哈希（来自 DL SpottableComponent +0x38）
    char          name_zh[64]{};            // UTF-8 简体中文背包名称（NUL 结尾）
};

// ============================================================================
// 4. 战略配备槽位快照
// ============================================================================
struct StratagemSlotSnapshot {
    bool          valid{false};              // 该战备槽是否有效
    bool          is_eagle{false};           // 是否属于飞鹰系列战备
    bool          is_resupply{false};        // 是否属于补给战备
    bool          is_ready{false};           // 当前是否立即可投掷就绪
    std::int32_t  charges_left{0};           // 剩余可用次数（无次数限制战备可填 -1 或 0）
    std::int32_t  charges_max{0};            // 满载最大可用次数
    float         cooldown_remaining{0.0f};  // 当前剩余冷却秒数（就绪时为 0.0f）
    float         cooldown_total{0.0f};      // 标准总冷却秒数
    float         arrival_sec{0.0f};         // 战备呼入投送剩余秒数（由原生 arrival_us 换算，供 IN 倒计时显示）
    std::uint32_t stratagem_kind{0};         // 原生 StratagemType kind (1..153，0 表示未知)
    std::uint64_t stratagem_hash{0};         // 战略配备 64 位图标或静态表标识哈希
    char          name_zh[48]{};             // UTF-8 简体中文战备简称（NUL 结尾）
};

// ============================================================================
// 5. 4 人潜兵小队单成员全量状态快照 (P1..P4 对应 slot_index 0..3)
// ============================================================================
inline constexpr std::size_t kMaxSquadMembers   = 4;
inline constexpr std::size_t kMaxStratagemSlots = 6;

struct SquadMemberSnapshot {
    bool                  valid{false};       // 槽位是否有在队玩家
    bool                  is_local{false};    // 是否为本机操控玩家
    bool                  is_alive{false};    // 当前潜兵角色是否存活
    bool                  has_booster{false}; // 是否已选定有效强化剂 (booster_id > 0)
    std::int32_t          slot_index{0};      // 队伍槽位编号 0..3 (对应 P1/橙, P2/蓝, P3/紫, P4/绿)
    char                  name_utf8[64]{};    // 玩家昵称 UTF-8 字符串（严格 NUL 结尾）
    std::uint64_t         unit_ref{0};        // 潜兵双模句柄 (低32位=avatar_entity_id, 高32位=UnitRef.raw)
    std::uint64_t         peer_id{0};         // 玩家 64 位网络 Peer ID（供头像稳定随机种子与战备匹配）
    std::uint32_t         booster_id{0};      // 携带的强化剂编号 (1..20 对齐原版 BABoosterArt，0=无)
    std::uint32_t         throwable_max_raw{0}; // 备用手雷原始目录容量提示
    std::uint64_t         booster_hash{0};    // 可选：强化剂 64 位图标/类型哈希
    std::uint64_t         throwable_hash{0};  // 携带的手雷/投掷物 64 位类型哈希
    std::uint64_t         throwable_icon_hash{0}; // 携带投掷物的原生 HUD 图标纹理 64 位哈希（来自 DL EncyclopediaEntry +0x30）
    std::int32_t          level{0};           // 潜兵真实游戏等级 (1..150，0 表示未读出或未知，来自 LobbyRoster +0x8C)
    bool                  world_pos_valid{false}; // 潜兵 3D 世界坐标是否真实可读（false 时绝不当作 (0,0,0)）
    std::uint8_t          reserved_pad_pos[3]{}; // 显式对齐填充
    float                 world_pos[3]{};     // 潜兵 3D 世界坐标 (X, Y, Z)
    float                 hp{0.0f};           // 当前生命值
    float                 hp_max{125.0f};     // 最大生命值（潜兵基础通常为 125.0f，必须 > 0 防除零）
    float                 shield{0.0f};       // 当前护盾值
    float                 shield_max{0.0f};   // 最大护盾值
    float                 stamina_ratio{1.0f};// 当前体力比例 [0.0f, 1.0f]
    std::int32_t          stims{0};           // 当前治疗针数量（读取失败为 -1）
    std::int32_t          stims_max{4};       // 治疗针携带上限
    std::int32_t          grenades{0};        // 当前手雷/投掷物数量（读取失败为 -1）
    std::int32_t          grenades_max{4};    // 手雷/投掷物携带上限
    WeaponSlotSnapshot    primary{};          // 1 号位：主武器快照
    WeaponSlotSnapshot    secondary{};        // 2 号位：副武器快照
    WeaponSlotSnapshot    support{};          // 3 号位：支援重武器快照
    BackpackSnapshot      backpack{};         // 背包位快照
    StratagemSlotSnapshot stratagems[kMaxStratagemSlots]{}; // 携带的战略配备槽 (最多 6 槽)
};

// ============================================================================
// 6. 实时击杀统计、双 MVP 与原版分隔线下方全敌种击杀明细表
// ============================================================================
inline constexpr std::size_t kMaxTopHeavyBreakdown  = 4;
inline constexpr std::size_t kMaxEnemyBreakdownRows = 48; // 原版分隔线下方按出现顺序展开的敌种明细上限

struct EnemyKillBreakdownItem {
    std::uint64_t type_hash{0};    // 敌方单位类型 64 位哈希
    std::int32_t  count{0};        // 本局累计击杀该单位数量
    bool          is_heavy{false}; // 是否为重型/精英单位
    std::uint8_t  reserved_pad0[3]{};
    char          name_zh[48]{};   // UTF-8 简体中文单位名（如 "强袭虫"、"吐酸泰坦"）
};

// 对齐原版 src_02_kill.lua 的多列敌种击杀明细行（左侧敌种名 + P1~P4 各列归属击杀数）
struct EnemyKillMatrixRow {
    bool          valid{false};                    // 该明细行是否有效
    bool          is_heavy{false};                 // 是否为重甲单位（黄色高亮）
    bool          is_structure{false};             // 是否为建筑/飞船结构物（不计入玩家总击杀对账）
    bool          on_map{false};                   // 当前地图上是否仍存在该种类单位
    std::uint32_t reserved_pad0{0};                // 显式对齐填充
    std::uint64_t type_hash{0};                    // 敌种代表 64 位类型哈希
    std::int32_t  total_kills{0};                  // 全队（或仅自己模式下本人）累计击杀数
    std::int32_t  slot_kills[kMaxSquadMembers]{};  // P1~P4 (slot 0..3) 各玩家在该敌种上的归属击杀数
    float         first_seen_mission_sec{0.0f};    // 首次出现在地图上的任务秒数（供 0 杀 10s 自动隐藏）
    std::uint32_t reserved_pad1{0};                // 显式对齐填充
    char          name_zh[48]{};                   // UTF-8 简体中文敌种名称
    char          name_en[48]{};                   // UTF-8 英文敌种名称（供 HUD 语言切换为 English 时使用）
};

struct PlayerKillStats {
    bool                   valid{false};       // 该槽位统计是否有效
    std::uint8_t           reserved_pad0[3]{}; // 显式对齐填充
    std::int32_t           slot_index{0};      // 对应小队槽位 0..3 (P1..P4)
    std::int32_t           total_kills{0};     // 本局总敌军击杀数
    std::int32_t           heavy_kills{0};     // 本局重型/精英敌人击杀数
    std::int32_t           friendly_kills{0};  // 本局友军误伤击杀数
    std::int32_t           deaths{0};          // 本局死亡次数
    float                  threat_score{0.0f}; // 综合战术贡献评分
    std::uint32_t          reserved_pad1{0};   // 显式对齐填充
    EnemyKillBreakdownItem top_heavies[kMaxTopHeavyBreakdown]{}; // 猎杀最多的前 4 类重型敌人明细
};

// ============================================================================
// 7. 敌人距离声音预警数据源、原版 QScan (长按 T 1.5s) 屏幕标签目标与空弹支援武器
// ============================================================================
inline constexpr std::size_t kMaxProximityThreats    = 32;
inline constexpr std::size_t kMaxQScanTargets        = 50; // 对齐原版 enemy_scan_limit 5..50 上限
inline constexpr std::size_t kMaxEmptySupportWeapons = 32; // 覆盖本人全部支援武器/背包与空弹装备 (由 16 提升至 32)

// 与 hd2_catalog::EnemyTier 数值保持完全一致 (0=None, 1=Light, 2=Medium, 3=Heavy, 4=Flying, 5=Apex)
enum ThreatTier : std::uint8_t {
    ThreatTier_None   = 0,
    ThreatTier_Light  = 1,
    ThreatTier_Medium = 2,
    ThreatTier_Heavy  = 3,
    ThreatTier_Flying = 4,
    ThreatTier_Apex   = 5,
};

struct ProximityThreatItem {
    std::uint64_t unit_ref{0};       // 敌方单位句柄
    std::uint64_t type_hash{0};      // 单位类型 64 位哈希
    float         world_pos[3]{};    // 敌人 3D 世界坐标
    float         screen_x{0.0f};    // 2D 屏幕 X 坐标
    float         screen_y{0.0f};    // 2D 屏幕 Y 坐标
    float         distance_m{0.0f};  // 距本地潜兵的真实欧氏距离（米）
    float         hp{0.0f};          // 当前剩余生命值
    float         hp_max{1.0f};      // 最大生命值
    bool          on_screen{false};  // 是否处于当前屏幕视野内
    std::uint8_t  tier{ThreatTier_Heavy}; // 威胁等级
    std::uint16_t reserved_pad0{0};  // 显式对齐填充
    char          name_zh[48]{};     // UTF-8 简体中文敌人名称
};

// 原版 05 队友模块 QScan（长按 T 1.5s 或周期自动扫描）锁定的屏幕敌人标签项
struct QScanTargetItem {
    bool          valid{false};      // 目标槽是否有效
    bool          is_heavy{false};   // 是否属于原版已知重甲目标（优先保留、受重甲独立显示控制）
    bool          on_screen{false};  // 当前帧是否位于相机正面屏幕内（屏外与背后不绘制）
    std::uint8_t  tier{0};           // EnemyTier 分级
    bool          is_demo{false};    // true=测试自检固定屏幕坐标演示项，false=实战 3D 动态投影项
    std::uint8_t  reserved_pad0[3]{};
    std::uint32_t entity_id{0};      // ECS 实体 ID（用于存活与血量持续追踪）
    std::uint64_t unit_ref{0};       // Stingray UnitRef 句柄
    std::uint64_t type_hash{0};      // 64 位单位类型哈希
    float         world_pos[3]{};    // 敌人实时 3D 世界坐标（脚底/胸口基准）
    float         head_offset_z{1.8f}; // 头顶标签高度偏移（米）
    float         screen_x{0.0f};    // 演示目标专用屏幕 X 坐标（实战禁用作像素回退）
    float         screen_y{0.0f};    // 演示目标专用屏幕 Y 坐标（实战禁用作像素回退）
    float         distance_m{0.0f};  // 距本地角色距离（米）
    float         hp{0.0f};          // 当前生命值
    float         hp_max{1.0f};      // 最大生命值
    char          name_zh[48]{};     // UTF-8 简体中文名称
    char          name_en[48]{};     // UTF-8 英文名称
};

#define ICEFEATHER_HAS_EMPTY_MINIMAP_DIST_2D 1
struct EmptySupportWeaponItem {
    std::uint64_t unit_ref{0};        // 掉落地面上的支援武器/背包实体句柄 (低32位=entity_id, 高32位=unit_ref)
    union {
        std::uint64_t item_hash{0};   // 装备 64 位类型哈希
        std::uint64_t type_hash;      // 同义别名（方便 Reader/UI 统一按 type_hash 或 item_hash 访问）
    };
    std::uint64_t icon_hash{0};       // 地面掉落装备原生 HUD 图标纹理 64 位哈希（来自 DL Spottable/EncyclopediaEntry）
    float         world_pos[3]{};     // 地面 3D 世界坐标 (X, Y, Z)
    float         screen_x{0.0f};     // 2D 屏幕投影 X 坐标
    float         screen_y{0.0f};     // 2D 屏幕投影 Y 坐标
    float         distance_m{0.0f};   // 距本地潜兵 3D 距离（米）
    bool          on_screen{false};   // 是否位于屏幕正面视野内
    bool          is_empty{true};     // true=已耗尽空弹/空包（红标&可上小地图）, false=本人有弹/可用装备（3D高亮带余量）
    bool          is_backpack{false}; // true=背包类装备, false=支援武器
    bool          is_teammate{false}; // true=队友掉落, false=本人掉落
    std::int32_t  ammo_cur{-1};       // 当前剩余发数/弹匣/补给格数（未知或不适用时为 -1）
    std::int32_t  ammo_max{-1};       // 最大容量上限（未知或不适用时为 -1）
    std::int32_t  icon_kind{0};       // 图标分类（武器为 WeaponIconKind，背包为 BackpackKind）
    std::int32_t  pair_kind{0};       // 配对支援武器/专用弹药包关联标识或图集分类（0=无）
    char          name_zh[48]{};      // UTF-8 简体中文装备名称（NUL 结尾）
    float         minimap_dist_2d_m{-1.0f}; // 距本地潜兵 X/Y 水平平面距离（米）；< 0.0f 表示未填写，UI 自动回退 distance_m
};

// 原版 04_empty.lua 原生 Tab 战术小地图矩阵读取失败阶段枚举（0=ok, 1..9=具体阻塞阶段）
#define ICEFEATHER_HAS_MINIMAP_FAIL_DIAGNOSTICS 1
enum MinimapFailStage : std::uint8_t {
    MinimapFail_Ok       = 0, // 矩阵与投影参数全部有效可读
    MinimapFail_Build    = 1, // 游戏版本哨兵校验未通过
    MinimapFail_HudPtr   = 2, // MissionHud 全局指针为空
    MinimapFail_HudVis   = 3, // hud_visible (+0x58) 或 hud_active (+0x21F130) 未就绪
    MinimapFail_MapOpen  = 4, // map_open (+0x195) 未打开
    MinimapFail_HdrRead  = 5, // 小地图 Header (+0x1A09A8) 内存读取失败
    MinimapFail_HdrReady = 6, // header_ready (+0x194 / +0x74) 未就绪
    MinimapFail_Modal    = 7, // UiModalManager (+0x4294 / +0x4298) 存在模态窗口阻塞
    MinimapFail_Floats   = 8, // 矩阵区 (+0x4BF50) 12 个浮点读取失败或含 NaN/Inf
    MinimapFail_RangeDet = 9, // radius / scale / 2x2 行列式 det 超出有效阈值
};

[[nodiscard]] constexpr const char* MinimapFailStageName(std::uint8_t stage) noexcept {
    switch (stage) {
        case MinimapFail_Ok:       return "ok";
        case MinimapFail_Build:    return "build";
        case MinimapFail_HudPtr:   return "hud_ptr";
        case MinimapFail_HudVis:   return "hud_vis";
        case MinimapFail_MapOpen:  return "map_open";
        case MinimapFail_HdrRead:  return "hdr_read";
        case MinimapFail_HdrReady: return "hdr_ready";
        case MinimapFail_Modal:    return "modal";
        case MinimapFail_Floats:   return "floats";
        case MinimapFail_RangeDet: return "range_det";
        default:                   return "unknown";
    }
}

// 原版 04_empty.lua 原生 Tab 战术小地图只读视图与投影矩阵快照
#define ICEFEATHER_HAS_MINIMAP_AFFINE_ORIGIN 1
struct NativeMinimapViewState {
    bool         hud_visible{false};       // HUD 总显隐标志 (hud + 0x58 == 1)
    bool         ready{false};             // 小地图子系统就绪且无阻塞模态窗口
    bool         map_open{false};          // 原生 Tab 小地图当前是否处于打开状态
    bool         matrix_valid{false};      // 小地图投影参数与 2x2 矩阵是否全部有效可读
    float        cx{0.0f};                 // 小地图圆心屏幕 X 坐标 (px)
    float        cy{0.0f};                 // 小地图圆心屏幕 Y 坐标 (px)
    float        radius{0.0f};             // 小地图圆形裁剪半径 (px)
    float        scale{0.0f};              // 世界坐标 -> 小地图缩放系数
    float        panx{0.0f};               // 地图平移偏移 X
    float        pany{0.0f};               // 地图平移偏移 Y
    float        ox{0.0f};                 // 地图世界原点 X
    float        oy{0.0f};                 // 地图世界原点 Y
    float        xx{1.0f};                 // 2x2 旋转/缩放矩阵 [0,0]
    float        xy{0.0f};                 // 2x2 旋转/缩放矩阵 [0,1]
    float        yx{0.0f};                 // 2x2 旋转/缩放矩阵 [1,0]
    float        yy{1.0f};                 // 2x2 旋转/缩放矩阵 [1,1]
    float        curve{0.0f};              // HUD 曲面畸变系数 (warp factor = 1 - 0.15*curve*(1 - norm^2))
    float        aspect{1.7777778f};       // 视口宽高比 (view_w / view_h)
    float        view_w{1920.0f};          // 采样时参考视口宽度 (px)
    float        view_h{1080.0f};          // 采样时参考视口高度 (px)
    std::uint8_t fail_stage{0};            // 0=ok, 1=build, 2=hud_ptr, 3=hud_vis, 4=map_open, 5=hdr_read, 6=hdr_ready, 7=modal, 8=floats, 9=range_det
    bool         has_affine_origin{false}; // true=已读出控件仿射平移原点 (tx=widget+0x94, ty=widget+0x9C)
    std::uint8_t reserved_pad0[2]{};       // 显式对齐填充
    float        raw_radius{0.0f};         // 原始读取到的 radius（即使 matrix_valid=false 也保留供自检诊断）
    float        raw_scale{0.0f};          // 原始读取到的 scale
    float        raw_det{0.0f};            // 原始计算出的 2x2 行列式 (xx*yy - xy*yx)
    float        tx{0.0f};                 // 控件仿射平移原点 X (map+0x4BFE4 = widget+0x94)
    float        ty{0.0f};                 // 控件仿射平移原点 Y (map+0x4BFEC = widget+0x9C)
};

// D3D12 缺字动态图集 (FallbackGlyphAtlas) 只读诊断快照
#define ICEFEATHER_HAS_FALLBACK_GLYPH_DIAGNOSTICS 1
struct FallbackGlyphDiagnostics {
    bool          atlas_ready{false};      // 1024x1024 动态缺字图集 GPU 纹理与 SRV 是否已就绪
    bool          last_upload_ok{false};   // 最近一次脏格 GPU 增量上传是否成功
    bool          srv_allocated{false};    // 宿主 SRV 空闲栈是否已成功分配该图集槽位
    std::uint8_t  reserved_pad0{0};        // 显式对齐填充
    std::uint32_t cached_glyphs{0u};       // 当前已光栅化缓存的总缺字数 (0..1024)
    std::uint32_t prewarmed_glyphs{0u};    // 首帧静态缺字表预热完成字数
};

// 01 声音模块：脑叶双音轨（普通重甲 audio_embedded.wav / Boss au11dio_embedded.wav）来源枚举与只读诊断快照
#define ICEFEATHER_HAS_PROXIMITY_AUDIO_DIAGNOSTICS 1
enum ProxAudioSource : std::uint8_t {
    ProxAudioSrc_None         = 0, // 未解析或不可用
    ProxAudioSrc_External     = 1, // 外部磁盘 WAV 文件直接加载
    ProxAudioSrc_RcdataCache  = 2, // DLL 内嵌 RCDATA 资源提取缓存 WAV
    ProxAudioSrc_FallbackBeep = 3, // 最终内存合成 WAV 兜底鸣响
};

[[nodiscard]] constexpr const char* ProxAudioSourceName(std::uint8_t src) noexcept {
    switch (src) {
        case ProxAudioSrc_None:         return "none";
        case ProxAudioSrc_External:     return "external";
        case ProxAudioSrc_RcdataCache:  return "rcdata_cache";
        case ProxAudioSrc_FallbackBeep: return "fallback_beep";
        default:                        return "unknown";
    }
}

[[nodiscard]] constexpr const char* ProxAudioTrackName(std::uint8_t track) noexcept {
    switch (track) {
        case 0:  return "none";
        case 1:  return "normal";
        case 2:  return "boss";
        default: return "unknown";
    }
}

struct ProximityAudioDiagnostics {
    std::uint8_t  normal_src{0};            // 普通重甲音轨来源 (0=none, 1=external, 2=rcdata_cache, 3=fallback_beep)
    std::uint8_t  boss_src{0};              // Boss 音轨来源 (0=none, 1=external, 2=rcdata_cache, 3=fallback_beep)
    std::uint8_t  active_track{0};          // 当前激活音轨 (0=none, 1=normal, 2=boss)
    std::uint8_t  play_phase{0};            // 播放状态机阶段 (0=idle, 1=playing, 2=holding, 3=fading)
    bool          mci_ok{false};            // MCI 播放通道当前是否正常活跃
    bool          playsound_fallback{false};// 当前是否已降级至 PlaySoundW 播放真脑叶 WAV
    bool          boss_enabled{true};       // 配置项 proximity.boss_sound_enabled 当前状态
    bool          normal_ready{false};      // 普通重甲真 WAV (external 或 rcdata_cache) 是否已就绪
    bool          boss_ready{false};        // Boss 真 WAV (external 或 rcdata_cache) 是否已就绪
    std::uint8_t  reserved_pad0[3]{};       // 显式对齐填充
    std::int32_t  vol_mode{0};              // 音量控制模式 (0=off, 1=fade, 2=all)
    std::int32_t  vol_pct{6};               // 当前报警音量百分比 (1..100)
    std::uint32_t last_mci_err{0u};         // 最近一次 MCI 错误码 (0=无错误)
};

// 03 飞鹰冷静期自动重装只读诊断快照（供主控状态跃迁零刷屏日志与单元测试核验）
#define ICEFEATHER_HAS_EAGLE_REARM_DIAGNOSTICS 1
struct EagleRearmDiagnostics {
    bool          eagle_enabled{false};          // 00页与03页飞鹰自动补给开关是否开启
    bool          phase_ok{false};               // 是否处于 InMission 实战阶段
    bool          menu_ok{false};                // 是否无暂停/模态菜单阻塞
    bool          has_rearm_row{false};          // 玩家战备表中是否已出现飞鹰重装行 (kind=51)
    bool          rearm_cooling{false};          // 飞鹰当前是否已在返航重装冷却中
    bool          job_active{false};             // 当前是否正在执行 ↑↑←↑→ 按键步进序列
    bool          pending_confirm{false};        // 是否已发完按键等待重装冷却确认
    bool          suggested{false};              // 当前是否判定满足自动重装条件
    std::int32_t  local_slot_count{0};           // 读取到的本机战备总槽位数（含 4 槽外扩展槽）
    std::int32_t  eagle_count{0};                // 当前携带的飞鹰战备种类数
    std::int32_t  total_uses{0};                 // 全部携带飞鹰当前剩余总次数
    std::int32_t  total_max{0};                  // 全部携带飞鹰观测/推导最大总次数
    std::int32_t  bomb_500kg_uses{-1};           // 500kg 炸弹当前剩余次数（未携带为 -1）
    std::int32_t  bomb_500kg_max{-1};            // 500kg 炸弹最大次数（未携带为 -1）
    std::int32_t  nearby_enemies{0};             // 安全半径内活体可击杀敌人数
    std::int32_t  enemy_limit{30};               // 配置的周围敌人数上限阈值
    std::uint32_t chosen_kind{0u};               // 触发重装的代表飞鹰 stratagem_kind
    std::int32_t  chosen_uses{0};                // 触发重装的代表飞鹰剩余次数
    std::uint32_t triggered_count{0u};           // 本局累计已触发飞鹰重装次数
    float         rearm_cooldown_rem_sec{0.0f};  // 飞鹰重装剩余冷却秒数
    const char*   block_reason{"not_run"};       // 未触发或阻塞原因静态字面量
    const char*   seq_state{"idle"};             // 按键序列状态静态字面量 ("idle"/"stepping"/"confirming"等)
};

// ============================================================================
// 8. 全局统一单帧完整 HUD 快照 (OnGameTick 生产 -> D3D12 Present 无锁消费)
// ============================================================================
struct WorldHudFrameSnapshot {
    std::uint64_t          frame_seq{0};                   // 单调递增快照帧序号
    std::uint64_t          sample_time_ms{0};              // 逻辑采样单调时间戳（毫秒，GetTickCount64）
    std::uintptr_t         world_ptr{0};                   // 逻辑帧采集时的真实 GameWorld 指针
    float                  mission_time_sec{0.0f};         // 当前任务进行时长（秒）
    GamePhase              phase{GamePhase::Unknown};      // 当前游戏阶段状态
    bool                   view_proj_valid{false};         // 相机 View-Projection 矩阵是否有效
    bool                   eagle_rearm_suggested{false};   // 飞鹰战备是否建议/待返航重装
    bool                   in_pause_or_mod_menu{false};    // 游戏是否正打开 ESC 暂停/选项菜单或 F10 面板（打开时隐藏战斗 HUD 防遮挡）
    bool                   mvp_window_expired{false};      // 结算 10 秒 MVP 展示窗已到期且不应在同一结算页重弹
    float                  view_proj[16]{};                // 4x4 主摄像机 ViewProjection 矩阵
    float                  camera_pos[3]{};                // 主摄像机 3D 世界位置
    float                  camera_fwd[3]{};                // 主摄像机前向单位向量（供 QScan 排除背后目标）
    std::int32_t           squad_count{0};                 // 当前有效在队人数 (0..4)
    std::int32_t           mvp_slot_index{-1};             // 兼容综合/总击杀 MVP 玩家槽位 (0..3, -1 表示无)
    std::int32_t           kill_mvp_slot{-1};              // 原版 10s 评选：金色总击杀 MVP 槽位 (0..3, -1 无)
    std::int32_t           heavy_mvp_slot{-1};             // 原版 10s 评选：黄色重甲击杀 MVP 槽位 (0..3, -1 无；与 kill_mvp_slot 相同时合并为 BEST MVP)
    float                  mvp_show_remaining_sec{0.0f};   // 结算 MVP 横幅剩余展示倒计时秒数
    std::int32_t           nearby_alive_enemy_count{0};    // 本机飞鹰安全半径 (safe_radius_m) 内活体可击杀敌人数（供 03 飞鹰门控）
    std::int32_t           threat_count{0};                // 当前活跃重型预警数量 (0..32)
    float                  closest_threat_m{9999.0f};      // 最近重型威胁距离（米）
    std::int32_t           empty_weapon_count{0};          // 当前地面支援武器/背包标记数量 (0..32)
    std::uint32_t          eagle_rearm_triggered_count{0}; // 本局累计触发飞鹰重装次数
    std::uint32_t          auto_supply_triggered_count{0}; // 本局累计触发自动补给次数
    bool                   qscan_active{false};            // QScan 当前是否处于扫描发现期（长按 T 满 1.5s 或自动扫描轮次中）
    bool                   ctrl_held{false};               // 玩家当前是否按住 CTRL 键（展开队友四战备与游戏冷却）
    bool                   tab_held{false};                // 玩家当前是否按住 TAB 键（菜单内透视预览 HUD）
    bool                   kill_hud_hidden_by_key{false};  // 击杀统计面板是否被隐藏热键 (F12/F6..F11) 切换隐藏
    std::int32_t           qscan_count{0};                 // 当前 QScan 已追踪锁定的目标数量 (0..50)
    std::int32_t           enemy_breakdown_count{0};       // 分隔线下方敌种击杀明细有效行数 (0..48)
    SquadMemberSnapshot    squad[kMaxSquadMembers]{};      // P1~P4 小队成员完整快照
    PlayerKillStats        kill_stats[kMaxSquadMembers]{}; // P1~P4 实时击杀统计
    EnemyKillMatrixRow     enemy_breakdown[kMaxEnemyBreakdownRows]{}; // 原版分隔线下方按出现顺序排列的敌种击杀明细表
    ProximityThreatItem    threats[kMaxProximityThreats]{};// 按距离由近及远排序的重型敌人表（供声音报警等）
    QScanTargetItem        qscan_targets[kMaxQScanTargets]{}; // 原版 QScan 屏幕标签目标表 (最多 50 个)
    EmptySupportWeaponItem empty_weapons[kMaxEmptySupportWeapons]{}; // 地面空弹/本人支援武器与背包标记表 (最多 32 个)
    NativeMinimapViewState minimap_view{};                 // 原版 04 Tab 原生小地图视图与矩阵状态快照
    std::uint32_t          heavy_notice_test_seq{0};       // 每次触发「测试重甲播报」单调递增
    std::uint32_t          test_toast_seq{0};              // 每次触发模块自检吐司单调递增
    std::uint8_t           test_toast_kind{0};             // 1=01普通警报 2=01Boss警报 3=03飞鹰自检 4=06补给自检 5=全功能自检
    bool                   empty_gear_scanned_by_reader{false}; // true=本帧已由 EquipmentReader 权威采集地面装备表，tactical_actions 跳过重复覆盖
    std::uint8_t           test_reserved_pad[2]{};         // 显式对齐填充
    char                   test_toast_detail[96]{};        // 实时状态摘要（如敌人数/飞鹰余量/针剂与补给包格数）
};

// Present 渲染线程回传给 VanillaHudHider 的真实核心卡片提交确认（防止自定义未画出却把原版藏光）
struct SquadHudDrawFeedback {
    std::uintptr_t world_ptr{0};
    std::uint64_t  draw_time_ms{0};
    std::uint64_t  frame_seq{0};
    bool           local_card_drawn{false};
    bool           teammate_cards_drawn{false};
    bool           qscan_drawn{false};
    std::uint8_t   reserved_pad0[5]{};
};

// ============================================================================
// 9. 编译期 POD / 平凡拷贝与标准内存布局静态断言锁
// ============================================================================
static_assert(std::is_trivially_copyable_v<WeaponSlotSnapshot>,     "WeaponSlotSnapshot 必须为平凡可拷贝类型");
static_assert(std::is_standard_layout_v<WeaponSlotSnapshot>,        "WeaponSlotSnapshot 必须为标准内存布局");
static_assert(std::is_trivially_copyable_v<BackpackSnapshot>,       "BackpackSnapshot 必须为平凡可拷贝类型");
static_assert(std::is_standard_layout_v<BackpackSnapshot>,          "BackpackSnapshot 必须为标准内存布局");
static_assert(std::is_trivially_copyable_v<StratagemSlotSnapshot>,  "StratagemSlotSnapshot 必须为平凡可拷贝类型");
static_assert(std::is_standard_layout_v<StratagemSlotSnapshot>,     "StratagemSlotSnapshot 必须为标准内存布局");
static_assert(std::is_trivially_copyable_v<SquadMemberSnapshot>,    "SquadMemberSnapshot 必须为平凡可拷贝类型");
static_assert(std::is_standard_layout_v<SquadMemberSnapshot>,       "SquadMemberSnapshot 必须为标准内存布局");
static_assert(std::is_trivially_copyable_v<EnemyKillBreakdownItem>, "EnemyKillBreakdownItem 必须为平凡可拷贝类型");
static_assert(std::is_standard_layout_v<EnemyKillBreakdownItem>,    "EnemyKillBreakdownItem 必须为标准内存布局");
static_assert(std::is_trivially_copyable_v<EnemyKillMatrixRow>,     "EnemyKillMatrixRow 必须为平凡可拷贝类型");
static_assert(std::is_standard_layout_v<EnemyKillMatrixRow>,        "EnemyKillMatrixRow 必须为标准内存布局");
static_assert(std::is_trivially_copyable_v<PlayerKillStats>,        "PlayerKillStats 必须为平凡可拷贝类型");
static_assert(std::is_standard_layout_v<PlayerKillStats>,           "PlayerKillStats 必须为标准内存布局");
static_assert(std::is_trivially_copyable_v<ProximityThreatItem>,    "ProximityThreatItem 必须为平凡可拷贝类型");
static_assert(std::is_standard_layout_v<ProximityThreatItem>,       "ProximityThreatItem 必须为标准内存布局");
static_assert(std::is_trivially_copyable_v<QScanTargetItem>,        "QScanTargetItem 必须为平凡可拷贝类型");
static_assert(std::is_standard_layout_v<QScanTargetItem>,           "QScanTargetItem 必须为标准内存布局");
static_assert(std::is_trivially_copyable_v<EmptySupportWeaponItem>, "EmptySupportWeaponItem 必须为平凡可拷贝类型");
static_assert(std::is_standard_layout_v<EmptySupportWeaponItem>,    "EmptySupportWeaponItem 必须为标准内存布局");
static_assert(std::is_trivially_copyable_v<NativeMinimapViewState>,    "NativeMinimapViewState 必须为平凡可拷贝类型");
static_assert(std::is_standard_layout_v<NativeMinimapViewState>,       "NativeMinimapViewState 必须为标准内存布局");
static_assert(std::is_trivially_copyable_v<FallbackGlyphDiagnostics>,  "FallbackGlyphDiagnostics 必须为平凡可拷贝类型");
static_assert(std::is_standard_layout_v<FallbackGlyphDiagnostics>,     "FallbackGlyphDiagnostics 必须为标准内存布局");
static_assert(std::is_trivially_copyable_v<ProximityAudioDiagnostics>, "ProximityAudioDiagnostics 必须为平凡可拷贝类型");
static_assert(std::is_standard_layout_v<ProximityAudioDiagnostics>,    "ProximityAudioDiagnostics 必须为标准内存布局");
static_assert(std::is_trivially_copyable_v<EagleRearmDiagnostics>,     "EagleRearmDiagnostics 必须为平凡可拷贝类型");
static_assert(std::is_standard_layout_v<EagleRearmDiagnostics>,        "EagleRearmDiagnostics 必须为标准内存布局");
static_assert(std::is_trivially_copyable_v<WorldHudFrameSnapshot>,     "WorldHudFrameSnapshot 必须为平凡可拷贝类型");
static_assert(std::is_standard_layout_v<WorldHudFrameSnapshot>,        "WorldHudFrameSnapshot 必须为标准内存布局");
static_assert(std::is_trivially_copyable_v<SquadHudDrawFeedback>,      "SquadHudDrawFeedback 必须为平凡可拷贝类型");
static_assert(std::is_standard_layout_v<SquadHudDrawFeedback>,         "SquadHudDrawFeedback 必须为标准内存布局");

// ============================================================================
// 10. 跨线程零竞争三缓冲快照通道（供 OnGameTick 与 D3D12 DrawHud 无锁传递）
// ============================================================================
class SnapshotTripleBuffer {
public:
    SnapshotTripleBuffer() noexcept = default;
    SnapshotTripleBuffer(const SnapshotTripleBuffer&) = delete;
    SnapshotTripleBuffer& operator=(const SnapshotTripleBuffer&) = delete;

    // [逻辑线程专用] 获取当前可安全覆写的后台槽位引用
    [[nodiscard]] WorldHudFrameSnapshot& BackBuffer() noexcept {
        return buffers_[write_idx_];
    }

    // [逻辑线程专用] 将写满的后台槽位原子发布为最新帧，绝不阻塞渲染线程
    void Publish() noexcept {
        const std::uint8_t prev = shared_state_.exchange(
            static_cast<std::uint8_t>(write_idx_ | kDirtyFlag),
            std::memory_order_acq_rel);
        write_idx_ = static_cast<std::uint8_t>(prev & kIndexMask);
    }

    // [渲染线程专用] 零锁获取最新已发布帧的只读引用（在同一帧渲染回调期间保持稳定不撕裂）
    [[nodiscard]] const WorldHudFrameSnapshot& AcquireLatest() noexcept {
        std::uint8_t cur = shared_state_.load(std::memory_order_acquire);
        if ((cur & kDirtyFlag) != 0u) {
            cur = shared_state_.exchange(
                static_cast<std::uint8_t>(read_idx_),
                std::memory_order_acq_rel);
            read_idx_ = static_cast<std::uint8_t>(cur & kIndexMask);
        }
        return buffers_[read_idx_];
    }

    // 重置全部三块缓冲区（例如在热重载恢复或卸载时调用）
    void Reset() noexcept {
        for (auto& b : buffers_) {
            b = WorldHudFrameSnapshot{};
        }
        write_idx_ = 0;
        shared_state_.store(1, std::memory_order_release);
        read_idx_ = 2;
    }

private:
    static constexpr std::uint8_t kIndexMask = 0x03u;
    static constexpr std::uint8_t kDirtyFlag = 0x04u;

    WorldHudFrameSnapshot     buffers_[3]{};
    std::uint8_t              write_idx_{0};
    std::uint8_t              read_idx_{2};
    std::atomic<std::uint8_t> shared_state_{1};
};

namespace core {
using icefeather::BackpackKind;
using icefeather::BackpackSnapshot;
using icefeather::EagleRearmDiagnostics;
using icefeather::EmptySupportWeaponItem;
using icefeather::EnemyKillBreakdownItem;
using icefeather::EnemyKillMatrixRow;
using icefeather::FallbackGlyphDiagnostics;
using icefeather::GamePhase;
using icefeather::kMaxEmptySupportWeapons;
using icefeather::kMaxEnemyBreakdownRows;
using icefeather::kMaxProximityThreats;
using icefeather::kMaxQScanTargets;
using icefeather::kMaxSquadMembers;
using icefeather::kMaxStratagemSlots;
using icefeather::kMaxTopHeavyBreakdown;
using icefeather::MinimapFailStage;
using icefeather::MinimapFailStageName;
using icefeather::NativeMinimapViewState;
using icefeather::PlayerKillStats;
using icefeather::ProxAudioSource;
using icefeather::ProxAudioSourceName;
using icefeather::ProxAudioTrackName;
using icefeather::ProximityAudioDiagnostics;
using icefeather::ProximityThreatItem;
using icefeather::QScanTargetItem;
using icefeather::SnapshotTripleBuffer;
using icefeather::SquadHudDrawFeedback;
using icefeather::SquadMemberSnapshot;
using icefeather::StratagemSlotSnapshot;
using icefeather::ThreatTier;
using icefeather::WeaponIconKind;
using icefeather::WeaponSlotSnapshot;
using icefeather::WorldHudFrameSnapshot;
} // namespace core

} // namespace icefeather

#endif // ICEFEATHER_CORE_SHARED_TYPES_HPP_
