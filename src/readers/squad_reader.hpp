#pragma once
#ifndef ICEFEATHER_READERS_SQUAD_READER_HPP_
#define ICEFEATHER_READERS_SQUAD_READER_HPP_

// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: src/readers/squad_reader.hpp
// 职责:
//   1. 游戏阶段判定 (ReadGamePhase)：精确区分未知/主菜单、超级驱逐舰舰桥、
//      切图潜入加载中、地面实战任务中、撤离/任务结束 MVP 结算阶段；
//      确保切图与退回舰桥期间指针切换 100% 免疫崩溃并精准控制 HUD 显隐。
//   2. 4 人潜兵小队槽位与名册读取：解析 P1~P4 (slot_index 0..3) 真实在队玩家、
//      UTF-8 昵称、本机身份 (is_local)、存活状态、潜兵角色双模句柄与 3D 世界坐标。
//   3. 角色生存与随身补给读取：通过 HealthComponent / ShieldComponent /
//      AvatarManager / InventoryComponent / 护甲被动修改器纯只读安全解析
//      HP/上限、护盾/上限、体力比例、治疗针数量/上限、手雷数量/上限。
// 安全红线:
//   所有引擎内存读取 100% 经由 src/core/safe_mem.hpp 保护封装，零裸指针解引用。
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "core/shared_types.hpp"

namespace icefeather {

// ============================================================================
// 1. Build b26568081 RVA 与结构体偏移常量表
// ============================================================================
namespace squad_rva {

// --- 目标引擎模块顶层全局单例指针 RVA (TimeDateStamp = 0x6AF322C1) ---
// 证据: Plugin_UpdateGame @ 0x04F6A0F (mov rcx, [0x02CE1508]), PhaseCheck @ 0x054A232
inline constexpr std::uint32_t kGameMainContextPtr      = 0x02CE1508u;
// 证据: UI_HUD_Widgets @ 0x1218D9A, PlayerIter @ 0x04E26F4, AliveCheck @ 0x096449B
inline constexpr std::uint32_t kPlayerManagerPtr        = 0x02CE1618u;
// 证据: LookupStatModifier @ 0x106B755 (mov r9, [0x02CE16A8] 角色被动属性修改器映射表)
inline constexpr std::uint32_t kCharacterStatModHostPtr = 0x02CE16A8u;
// 证据: ShieldLookup @ 0x04B8831 (mov r13, [0x02CE17D8] ShieldComponent 单例)
inline constexpr std::uint32_t kShieldComponentPtr      = 0x02CE17D8u;
// 证据: HealthDamage @ 0x0934360, AliveCheck @ 0x0937E90, ExtRecord @ 0x058F48A
inline constexpr std::uint32_t kHealthComponentPtr      = 0x02CE1838u;
// 证据: GameModeCheck @ 0x0386E3B (mov rax, [0x02CE1850] GameModeManager 单例)
inline constexpr std::uint32_t kGameModeManagerPtr      = 0x02CE1850u;
// 证据: GetMaxGrenades @ 0x09BFA10, GetMaxStims @ 0x09BFB4F, StimCount @ 0x09C2D90
inline constexpr std::uint32_t kInventoryComponentPtr   = 0x02CE18E8u;
// 证据: ShipBridgeCheck @ 0x099075B, IsOnBridge @ 0x0A0957A (mov r9, [0x02CE1D90])
inline constexpr std::uint32_t kShipMasterManagerPtr    = 0x02CE1D90u;
// 证据: GameWorld 绑定表 kLocalUnitComponent @ 0x02CE1E08 (ReallocFn @ 0x09D875D)
inline constexpr std::uint32_t kLocalUnitComponentPtr   = 0x02CE1E08u;
// 证据: SyncedHealthComponentManager @ 0x02CE1E60 (联机客户端队友同步真实血量: map +0x20, rows +0x50 stride 16B)
inline constexpr std::uint32_t kSyncedHealthComponentPtr= 0x02CE1E60u;
// 证据: StaminaUpdate @ 0x0840780, HudStamina @ 0x169FFF6 (mov r10, [0x02CE1EE0])
inline constexpr std::uint32_t kAvatarManagerPtr        = 0x02CE1EE0u;
// 证据: MissionCheck @ 0x0386E5D (mov rax, [0x02CE1F20] GameModeMissionManager / EncounterDirector 单例,
//       +0x50 active, +0xAC8 实锤为遭遇战/主线热度分级 0=开战前, 1=已交火/遭遇战, 2=主线完成/撤离热度，非 Loading/PostMission!)
inline constexpr std::uint32_t kMissionManagerPtr       = 0x02CE1F20u;
// 证据: EntityLookup @ 0x0E699C0, NetworkLookup @ 0x0E69CA0, UnitLookup @ 0x0E69A80
inline constexpr std::uint32_t kEntitySystemRootPtr     = 0x02CE41B8u;
// 证据: GameWorld_Setup @ 0x05711D0 (主世界实例指针 g_GameWorld_MasterPtr)
inline constexpr std::uint32_t kGameWorldMasterPtr      = 0x02E27220u;
// 证据: HudChatManager @ 0x03A9596 (mov rcx, [0x02E28788], +0x139BD 聊天框过渡态;
//       +0x24E399 由 0x011877C0 MenuSystem::set_hidden 写入，仅作诊断观测 bit2，绝不单独判暂停!)
inline constexpr std::uint32_t kHudChatManagerPtr       = 0x02E28788u;
// 证据: CameraManager @ 0x02E287D0 (+0x44 主相机世界 Z 坐标，用于靶场战斗门控 > 55.0f)
inline constexpr std::uint32_t kCameraManagerPtr        = 0x02E287D0u;
// 证据: PresenterManager @ 0x011B9D1F..0x0135C5BF (mov rax, [0x02E38160],
//       +0x4294 MenuPresenterType [.rdata @ 0x02065390, 0..52], +0x4298 PopupPresenterType [.rdata @ 0x02065890, 0..15])
inline constexpr std::uint32_t kUiModalManagerPtr       = 0x02E38160u;
// 证据: UiScreen_PopCurrent @ 0x12CFFC6, UiScreen_Check @ 0x12D00AA, MenuSystem::open @ 0x012CF8E0 (mov rbx, [0x02E38170], +0x891 Esc/选项菜单标志)
inline constexpr std::uint32_t kUiScreenManagerPtr      = 0x02E38170u;
// 证据: ProjectileSystem @ 0x123FEDF (mov r12, [0x02E381E0]; cmp byte ptr [r12+0x28], 0 靶场实弹活跃标志)
inline constexpr std::uint32_t kProjectileSystemPtr     = 0x02E381E0u;
// 证据: RosterLookup @ 0x1218D90 & 0x1218E3B (mov r8, [0x02E38210] 8槽位大厅玩家昵称表)
inline constexpr std::uint32_t kLobbyRosterPtr          = 0x02E38210u;
// 证据: LocalPeerId @ 0x1161DE0 (+0xB398), SquadSlotAssign @ 0x1218A86 (+0x16390/+0x16398)
inline constexpr std::uint32_t kLocalUserSingletonPtr   = 0x02E38228u;

// --- 目标引擎模块全局无效实体哨兵 RVA ---
// 证据: GetMaxGrenades @ 0x09BFA16, GetMaxStims @ 0x09BFB5F, HealthExt @ 0x058F484
inline constexpr std::uint32_t kInvalidEntitySentinel0  = 0x02E3F0D0u;

// --- helldivers2.exe 单位存储全局指针 RVA (TimeDateStamp = 0x6AF2D5E6) ---
// 证据: helldivers2.exe ResolveUnit @ 0x000A06DF (mov rsi, [0x01AB76F8])
inline constexpr std::uint32_t kExeUnitStorageGlobalPtr = 0x01AB76F8u;

} // namespace squad_rva

// ============================================================================
// 2. SquadMemberSnapshot::unit_ref 64位双模句柄无损打包/解包辅助函数
//    约定:
//      - 低 32 位 [31:0]  : 潜兵角色 ECS avatar_entity_id (供武器/背包/战备 SOA 查表)
//      - 高 32 位 [63:32] : 潜兵角色 Stingray UnitRef.raw (供 EXE UnitStorage 3D 坐标解析)
// ============================================================================
[[nodiscard]] constexpr std::uint64_t PackSquadUnitHandle(
    std::uint32_t avatar_entity_id,
    std::uint32_t stingray_unit_ref) noexcept {
    return (static_cast<std::uint64_t>(stingray_unit_ref) << 32u) |
           static_cast<std::uint64_t>(avatar_entity_id);
}

[[nodiscard]] constexpr std::uint32_t UnpackAvatarEntityId(std::uint64_t packed_unit_ref) noexcept {
    return static_cast<std::uint32_t>(packed_unit_ref & 0xFFFFFFFFULL);
}

[[nodiscard]] constexpr std::uint32_t UnpackStingrayUnitRef(std::uint64_t packed_unit_ref) noexcept {
    return static_cast<std::uint32_t>(packed_unit_ref >> 32u);
}

// ============================================================================
// 2.5 无副作用阶段判定与暂停/模态门控诊断结构（不改 shared_types.hpp）
//     供主控诊断日志 (main.cpp) 与回归测试无锁只读查询。
// ============================================================================
struct PhaseDiagnostics {
    GamePhase     phase{GamePhase::Unknown}; // 最终判定的游戏阶段
    bool          has_ui_screen{false};      // UiScreenManager (*0x02E38170) 是否可读
    bool          world_ptrs_ready{false};   // GameWorld / EntityRoot / PlayerMgr 三大世界指针是否全部就绪
    bool          firing_range_combat{false};// 是否命中靶场实弹三条件门控
    std::uint32_t main_ctx_phase{0u};        // MainContext (*0x02CE1508) + 0xAC29C (3=舰桥/靶场, 4=地面实战)
    std::uint32_t mode_active{0u};           // GameModeManager (*0x02CE1850) + 0x08
    std::uint32_t mode_id{0u};               // GameModeManager (*0x02CE1850) + 0x40 (1..7=地面任务模式)
    std::uint32_t mission_active{0u};        // EncounterDirector/MissionMgr (*0x02CE1F20) + 0x50
    std::uint32_t mission_stage{0u};         // EncounterDirector/MissionMgr (*0x02CE1F20) + 0xAC8 (0=未开战, 1=已交火/遭遇战, 2=主线完成)
    std::uint32_t root_screen{0u};           // UiScreenManager + 0x00 根屏幕类型 (.rdata @ 0x02061C50)
    std::uint32_t top_screen{0u};            // UiScreenManager + 0x5E8 栈顶活跃屏幕类型
    std::uint32_t modal_primary{0u};         // PresenterManager/UiModalManager (*0x02E38160) + 0x4294 (.rdata @ 0x02065390)
};
static_assert(std::is_trivially_copyable_v<PhaseDiagnostics>,
              "PhaseDiagnostics 必须为平凡可拷贝 POD 结构");

// Pause/Modal 门控 6-bit 触发掩码常量（bit0..bit4 由 SquadReader 填充，bit5 保留 0 供 main.cpp 合并 OverlayVis）
inline constexpr std::uint32_t kPauseMask_Menu891    = (1u << 0u); // bit0: MenuSystem (*0x02E38170) + 0x891 != 0
inline constexpr std::uint32_t kPauseMask_Modal      = (1u << 1u); // bit1: PresenterManager (+0x4294/+0x4298) 命中实锤阻塞全屏/暂停/设置/弹窗模态
inline constexpr std::uint32_t kPauseMask_Hud24E399  = (1u << 2u); // bit2: HudManager (*0x02E28788) + 0x24E399 != 0 (MenuSystem::set_hidden 仅诊断观测，绝不单独判暂停)
inline constexpr std::uint32_t kPauseMask_UiTop      = (1u << 3u); // bit3: UiScreenManager 栈顶命中实锤阻塞全屏菜单屏幕
inline constexpr std::uint32_t kPauseMask_Frui       = (1u << 4u); // bit4: 靶场阶段 FRUI 共享内存配置面板打开
inline constexpr std::uint32_t kPauseMask_OverlayVis = (1u << 5u); // bit5: 保留位 (SquadReader 恒置 0，供 main.cpp 合并宿主叠加菜单可见态)

struct PauseMenuProbeResult {
    bool          in_menu{false};       // 最终是否判定为暂停/全屏菜单遮挡（绝不由 bit2 Hud24E399 单独触发）
    std::uint8_t  reserved_pad[3]{};    // 显式对齐填充
    std::uint32_t trigger_mask{0u};     // 6-bit 触发掩码 (bit0=Menu891, bit1=Modal, bit2=Hud24E399, bit3=UiTop, bit4=FRUI, bit5=保留0)
    std::uint32_t modal_primary{0u};    // UiModalManager + 0x4294 (MenuPresenterType 0..52, .rdata @ 0x02065390)
    std::uint32_t modal_secondary{0u};  // UiModalManager + 0x4298 (PopupPresenterType 0..15, .rdata @ 0x02065890)
    std::uint32_t top_screen{0u};       // UiScreenManager 活跃栈顶屏幕类型 (.rdata @ 0x02061C50)
};
static_assert(std::is_trivially_copyable_v<PauseMenuProbeResult>,
              "PauseMenuProbeResult 必须为平凡可拷贝 POD 结构");

// ============================================================================
// 3. 小队与角色状态安全读取器 (SquadReader)
// ============================================================================
class SquadReader {
public:
    SquadReader() noexcept = default;

    // ------------------------------------------------------------------------
    // 判定当前游戏运行阶段：
    //   Unknown        : 未加载世界 / 主菜单 / 版本锁未就绪
    //   ShipBridge     : 超级驱逐舰舰桥（含空投配装准备阶段）
    //   Loading        : 空投潜入 / 加入战局 / 切图卸载加载过渡期
    //   InMission      : 地面实战任务战斗进行中（含靶场实弹战斗，绝不因 EncounterDirector+0xAC8 交火分级误退）
    //   PostMissionMvp : 任务结束结算界面展示阶段（仅在明确结算界面 MissionSummary/MissionEnd 时进入）
    // ------------------------------------------------------------------------
    [[nodiscard]] static GamePhase ReadGamePhase() noexcept;
    [[nodiscard]] static GamePhase ReadGamePhase(PhaseDiagnostics& out_diag) noexcept;
    [[nodiscard]] static PhaseDiagnostics GetLastPhaseDiagnostics() noexcept;

    // ------------------------------------------------------------------------
    // 探测当前是否打开了 ESC 暂停菜单、选项设置页、确认的阻塞模态弹窗或靶场终端 UI (FRUI)：
    //   - bit0 (Menu891)  : MenuSystem (*0x02E38170)+0x891 != 0（实锤可靠）
    //   - bit1 (Modal)    : PresenterManager (+0x4294 MenuPresenterType / +0x4298 PopupPresenterType)
    //                       仅拦截经 .rdata 0x02065390 / 0x02065890 实锤的阻塞全屏菜单与阻塞错误/确认弹窗
    //   - bit2 (Hud24E399): HudManager (*0x02E28788)+0x24E399 (MenuSystem::set_hidden 隐藏字节)，
    //                       仅记录在诊断掩码 bit2，绝不单独令 in_menu = true 误杀战斗 HUD！
    //   - bit3 (UiTop)    : UiScreenManager 栈顶命中实锤阻塞全屏菜单屏幕
    //   - bit4 (FRUI)     : 靶场阶段 (MainContext+0xAC29C==3) FRUI 共享内存面板打开
    //   - bit5 (保留0)    : 保留给 main.cpp 合并宿主叠加菜单可见态
    // ------------------------------------------------------------------------
    [[nodiscard]] static PauseMenuProbeResult ProbePauseOrModMenu(GamePhase current_phase) noexcept;
    [[nodiscard]] static PauseMenuProbeResult ProbePauseOrModMenu() noexcept {
        return ProbePauseOrModMenu(ReadGamePhase());
    }
    [[nodiscard]] static PauseMenuProbeResult GetLastPauseMenuProbe() noexcept;

    [[nodiscard]] static bool IsInPauseOrModMenu(GamePhase current_phase) noexcept;
    [[nodiscard]] static bool IsInPauseOrModMenu() noexcept {
        return IsInPauseOrModMenu(ReadGamePhase());
    }

    // ------------------------------------------------------------------------
    // 靶场实弹战斗门控 (b26568081 统一标准)：
    //   MainContext+0xAC29C == 3 && *(uint8_t*)(ProjectileSystem+0x28) != 0 &&
    //   *(float*)(CameraManager+0x44) > 55.0f
    //   用于将靶场训练识别为作战状态 (ReadGamePhase 返回 InMission)，同时供 UI 与
    //   VanillaHudHider 精确区分「真实行星任务」与「舰内靶场训练」。
    // ------------------------------------------------------------------------
    [[nodiscard]] static bool IsInFiringRangeCombat() noexcept;

    // 区分当前是否处于真实行星任务（非靶场）
    [[nodiscard]] static bool IsRealMission(GamePhase current_phase) noexcept {
        return current_phase == GamePhase::InMission && !IsInFiringRangeCombat();
    }
    [[nodiscard]] static bool IsRealMission() noexcept {
        return IsRealMission(ReadGamePhase());
    }

    // 检测靶场终端配置面板共享内存 (Local\HD2_FiringRange_UiState_v1, magic == 0x46525549 'FRUI')
    [[nodiscard]] static bool IsFiringRangeUiOpen() noexcept;

    // 离线单元测试专用：覆盖 FRUI 终端面板状态（-1=自动读取共享内存，0=关闭，1=打开）
    static void SetMockFiringRangeUiOpenForTesting(int state) noexcept;

    // 检测局内聊天输入框是否处于激活/过渡状态（供自动补给与飞鹰重装防误触按键调用）
    [[nodiscard]] static bool IsChatInputActive() noexcept;

    // 检测当前游戏进程窗口是否位于操作系统前台焦点
    [[nodiscard]] static bool IsGameWindowForeground() noexcept;

    // ------------------------------------------------------------------------
    // 读取 P1~P4 (slot_index 0..3) 小队成员名册、血量护盾、体力、治疗针与手雷状态。
    // 参数:
    //   out_squad                 : 输出的 4 槽位小队快照数组
    //   preserve_equipment_fields : 若为 true，保留 out_squad 中已有的主/副/支援武器、
    //                               背包与战略配备字段不被清空；默认为 false（重置整槽）。
    // 返回:
    //   当前真实有效在队人数 (0..4)
    // ------------------------------------------------------------------------
    static std::int32_t ReadSquadMembers(
        SquadMemberSnapshot (&out_squad)[kMaxSquadMembers],
        bool preserve_equipment_fields = false) noexcept;

    // ------------------------------------------------------------------------
    // 一键更新整帧快照中的游戏阶段 (phase)、world_ptr、sample_time_ms、
    // 在队人数 (squad_count) 与小队数组 (squad[0..3])。
    // 当处于 Unknown 或 Loading 阶段时自动清空小队槽位与瞬态缓存并返回 false；
    // 当同世界 InMission 偶发单帧读 0 人时在 <=400ms / 24 ticks 宽限期内保留上一帧有效小队。
    // ------------------------------------------------------------------------
    static bool ReadSquadSnapshot(
        WorldHudFrameSnapshot& io_snapshot,
        bool preserve_equipment_fields = false) noexcept;

    // 清空同世界瞬态小队缓存（切世界、退回主菜单或单测隔离调用）
    static void ResetTransientCache() noexcept;

    // ------------------------------------------------------------------------
    // 对齐 src/main.cpp InvokeSquadReader / ResetSubmoduleIfSupported 编译期概念接口：
    // 支持实例调用 g_squad_reader.Read(snap, cfg, dt) / Read(snap) / Update(snap) / Reset()
    // ------------------------------------------------------------------------
    bool Read(WorldHudFrameSnapshot& io_snapshot) const noexcept {
        return ReadSquadSnapshot(io_snapshot, false);
    }

    template <typename SettingsT>
    bool Read(
        WorldHudFrameSnapshot& io_snapshot,
        const SettingsT& /*cfg*/,
        float /*dt_sec*/ = 0.0f) const noexcept {
        return ReadSquadSnapshot(io_snapshot, false);
    }

    bool Update(WorldHudFrameSnapshot& io_snapshot) const noexcept {
        return ReadSquadSnapshot(io_snapshot, false);
    }

    template <typename SettingsT>
    bool Update(
        WorldHudFrameSnapshot& io_snapshot,
        const SettingsT& /*cfg*/,
        float /*dt_sec*/ = 0.0f) const noexcept {
        return ReadSquadSnapshot(io_snapshot, false);
    }

    void Reset() noexcept;

    // ------------------------------------------------------------------------
    // 通用 ECS 开放寻址哈希表 (EcsEntityHashMap, 20B) 安全探测查找函数：
    // 校验桶容量必须为 [1, 65536] 内的 2 的幂次，单次最多探测 256 步防畸形死循环。
    // ------------------------------------------------------------------------
    [[nodiscard]] static bool LookupEcsDenseIndex(
        std::uintptr_t hash_map_addr,
        std::uint32_t entity_key,
        std::uint32_t invalid_sentinel,
        std::uint32_t& out_dense_index) noexcept;

    // ------------------------------------------------------------------------
    // 通过 helldivers2.exe 的 UnitStorage 单例 (+0x01AB76F8) 安全解析 32 位 UnitRef
    // 对应的根骨骼 3D 世界坐标 (X, Y, Z)。失败时清零 out_pos 并返回 false。
    // ------------------------------------------------------------------------
    [[nodiscard]] static bool ResolveUnitWorldPosition(
        std::uint32_t stingray_unit_ref,
        float (&out_pos)[3]) noexcept;

    // ------------------------------------------------------------------------
    // 获取当前进程 helldivers2.exe 模块基址；支持离线单元测试注入模拟基址。
    // ------------------------------------------------------------------------
    [[nodiscard]] static std::uintptr_t GetExeModuleBase() noexcept;
    static void SetMockExeBaseForTesting(std::uintptr_t mock_exe_base) noexcept;

    // ------------------------------------------------------------------------
    // 对 UTF-8 字符串执行严格的原地码点合法性校验与修剪：
    // 过滤非法控制字符，修剪末尾残缺的多字节截断序列，确保 100% 格式纯净。
    // ------------------------------------------------------------------------
    static void SanitizeUtf8InPlace(char* buf, std::size_t cap) noexcept;
};

// 顶层便捷自由函数包装，方便主控生命周期或测试直接调用
[[nodiscard]] inline GamePhase ReadGamePhase() noexcept {
    return SquadReader::ReadGamePhase();
}

[[nodiscard]] inline PhaseDiagnostics GetLastPhaseDiagnostics() noexcept {
    return SquadReader::GetLastPhaseDiagnostics();
}

[[nodiscard]] inline PauseMenuProbeResult ProbePauseOrModMenu(GamePhase current_phase) noexcept {
    return SquadReader::ProbePauseOrModMenu(current_phase);
}

[[nodiscard]] inline PauseMenuProbeResult GetLastPauseMenuProbe() noexcept {
    return SquadReader::GetLastPauseMenuProbe();
}

inline std::int32_t ReadSquadMembers(
    SquadMemberSnapshot (&out_squad)[kMaxSquadMembers],
    bool preserve_equipment_fields = false) noexcept {
    return SquadReader::ReadSquadMembers(out_squad, preserve_equipment_fields);
}

inline bool ReadSquadSnapshot(
    WorldHudFrameSnapshot& io_snapshot,
    bool preserve_equipment_fields = false) noexcept {
    return SquadReader::ReadSquadSnapshot(io_snapshot, preserve_equipment_fields);
}

inline void SanitizeUtf8InPlace(char* buf, std::size_t cap) noexcept {
    SquadReader::SanitizeUtf8InPlace(buf, cap);
}

namespace readers {
using icefeather::GetLastPauseMenuProbe;
using icefeather::GetLastPhaseDiagnostics;
using icefeather::kPauseMask_Frui;
using icefeather::kPauseMask_Hud24E399;
using icefeather::kPauseMask_Menu891;
using icefeather::kPauseMask_Modal;
using icefeather::kPauseMask_OverlayVis;
using icefeather::kPauseMask_UiTop;
using icefeather::PackSquadUnitHandle;
using icefeather::PauseMenuProbeResult;
using icefeather::PhaseDiagnostics;
using icefeather::ProbePauseOrModMenu;
using icefeather::ReadGamePhase;
using icefeather::ReadSquadMembers;
using icefeather::ReadSquadSnapshot;
using icefeather::SanitizeUtf8InPlace;
using icefeather::SquadReader;
using icefeather::UnpackAvatarEntityId;
using icefeather::UnpackStingrayUnitRef;
namespace squad_rva = icefeather::squad_rva;
} // namespace readers

} // namespace icefeather

#endif // ICEFEATHER_READERS_SQUAD_READER_HPP_
