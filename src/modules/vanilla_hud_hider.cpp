// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: src/modules/vanilla_hud_hider.cpp
// 模块: Build b26568081 原版左下角 HUD 双引擎隐藏与全量事务性恢复器
//
// 双引擎架构与机器码/离线样本核验依据:
//   机制 A — MainContext (*0x02CE1508) 原生 4 态显示设置联动:
//     - +0xAC590 (生命栏), +0xAC594 (武器/弹药/手雷/治疗针), +0xAC5A8 (体力条)
//     - 4 态枚举: 0=始终显示, 1=动态, 2=仅地图显示(实战仍会绘制!), 3=完全隐藏
//     - 隐藏时先备份原始 uint32 (0..3) 再安全写入 3；关闭/菜单/舰桥/加载/热重载/卸载时精准还原
//   机制 B — MissionHud (*(0x02E28788) + 0x24E340) 7 大核心节点树隐藏:
//     - Built flag: *(uint8_t*)(mgr + 0x24E334) != 0
//     - Slot 0 self_panel : mgr + 0x24E3A0 (mission_hud + 0x60)
//     - Slots 1..4 team   : mgr + 0x26D898, 0x26DE28, 0x2784C8, 0x282B68 (parent == mgr + 0x26D788)
//     - Slots 5..6 sibling: mgr + 0x253AB8 (mission_hud + 0x5778 体力),
//                           mgr + 0x256548 (mission_hud + 0x8208 受伤提示) (parent == self_parent)
//     - 节点布局 (0x100 B): +0x00 flags (refresh=0x04), +0x44 local_opacity,
//                           +0x54 effective_opacity, +0xB8 dirty (opacity_dirty=0x20),
//                           +0xE0 child, +0xE8 sibling, +0xF0 parent, +0xF8 gui_context
//     - 子树遍历上限 <=256，遇到异常/悬空子分支跳过该分支、严禁整树回滚；
//       轮询同时监测 local_opacity (+0x44 != 0.0f) 与 effective_opacity (+0x54 > 0.001f)。
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "modules/vanilla_hud_hider.hpp"
#include "core/safe_mem.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace icefeather {
namespace {

// ============================================================================
// 1. Build b26568081 模块全局 RVA 与结构体内部偏移常量
// ============================================================================

// 目标引擎模块 (.data) 全局单例指针 RVA (Build b26568081, TimeDateStamp = 0x6AF322C1)
constexpr std::uint32_t kRvaMainContextGlobal      = 0x02CE1508u; // MainContext*
constexpr std::uint32_t kRvaHudManagerGlobal       = 0x02E28788u; // HudManager*
constexpr std::uint32_t kRvaCameraManagerGlobal    = 0x02E287D0u; // CameraManager* (靶场高度门控)
constexpr std::uint32_t kRvaProjectileSystemGlobal = 0x02E381E0u; // ProjectileSystem* (靶场实战门控)

// MainContext 内部偏移
constexpr std::uintptr_t kMainCtxOffPhase          = 0x0AC29Cu; // 3=舰桥/靶场, 4=地面实战
constexpr std::uintptr_t kMainCtxOffHudHealth      = 0x0AC590u; // 4态: 生命栏
constexpr std::uintptr_t kMainCtxOffHudWeaponAmmo  = 0x0AC594u; // 4态: 武器/弹药/手雷/治疗针
constexpr std::uintptr_t kMainCtxOffHudStamina     = 0x0AC5A8u; // 4态: 体力条

constexpr std::uint32_t  kMainCtxHudStateMaxValid  = 3u;
constexpr std::uint32_t  kMainCtxHudStateHidden    = 3u; // 绝不可写 2 (仅地图显示在实战中仍会绘制!)

constexpr std::uintptr_t kMainCtxSlotOffsets[VanillaHudHider::kMainCtxSlotCount] = {
    kMainCtxOffHudHealth,     // slot 0: 生命栏 (+0xAC590)
    kMainCtxOffHudWeaponAmmo, // slot 1: 武器/弹药/手雷/治疗针 (+0xAC594)
    kMainCtxOffHudStamina,    // slot 2: 体力条 (+0xAC5A8)
};

// 靶场态势辅助偏移
constexpr std::uintptr_t kProjSysOffActiveFlag     = 0x0028u;
constexpr std::uintptr_t kCamMgrOffPosZ            = 0x0044u;
constexpr float          kFiringRangeMinCamZ       = 55.0f;

// HudManager -> MissionHud 7 大核心节点偏移（以十进制基址 + 相对偏移定义并通过 static_assert 锁定字节精度）
constexpr std::uintptr_t kOffHudBuiltFlag                   = 2417460u; // mgr + 0x24E334 (uint8 != 0)
constexpr std::uintptr_t kOffMissionHud                     = 2417472u; // mgr + 0x24E340
constexpr std::uintptr_t kOffSelfPanelFromMission           = 0x00060u; // -> mgr + 0x24E3A0 (Slot 0)
constexpr std::uintptr_t kOffSelfSiblingStaminaFromMission  = 0x05778u; // -> mgr + 0x253AB8 (Slot 5)
constexpr std::uintptr_t kOffSelfSiblingBodyFromMission     = 0x08208u; // -> mgr + 0x256548 (Slot 6)
constexpr std::uintptr_t kOffTeamRootFromMission            = 0x1F448u; // -> mgr + 0x26D788 (team parent)
constexpr std::uintptr_t kOffTeamSpeakerFromTeamRoot        = 0x00110u; // -> mgr + 0x26D898 (Slot 1)
constexpr std::uintptr_t kOffTeamFirstPanelFromTeamRoot     = 0x006A0u; // -> mgr + 0x26DE28 (Slot 2)
constexpr std::uintptr_t kTeamPanelStride                   = 0x0A6A0u; // 42656u -> +0x2784C8 (Slot 3), +0x282B68 (Slot 4)

static_assert(kOffMissionHud + kOffSelfPanelFromMission == 2417568u, "Slot 0 必须精确等于 mgr + 0x24E3A0");
static_assert(kOffMissionHud + kOffTeamRootFromMission == 2545544u, "team_container 必须精确等于 mgr + 0x26D788");
static_assert(kOffMissionHud + kOffTeamRootFromMission + kOffTeamSpeakerFromTeamRoot == 2545816u,
              "Slot 1 必须精确等于 mgr + 0x26D898");
static_assert(kOffMissionHud + kOffTeamRootFromMission + kOffTeamFirstPanelFromTeamRoot == 2547240u,
              "Slot 2 必须精确等于 mgr + 0x26DE28");
static_assert(kOffMissionHud + kOffTeamRootFromMission + kOffTeamFirstPanelFromTeamRoot + kTeamPanelStride == 2589896u,
              "Slot 3 必须精确等于 mgr + 0x2784C8");
static_assert(kOffMissionHud + kOffTeamRootFromMission + kOffTeamFirstPanelFromTeamRoot + 2u * kTeamPanelStride == 2632552u,
              "Slot 4 必须精确等于 mgr + 0x282B68");
static_assert(kOffMissionHud + kOffSelfSiblingStaminaFromMission == 2439864u, "Slot 5 必须精确等于 mgr + 0x253AB8");
static_assert(kOffMissionHud + kOffSelfSiblingBodyFromMission == 2450760u, "Slot 6 必须精确等于 mgr + 0x256548");

// 部分隐藏模式（hide_original_hud && !full_hide_original_hud）可选子控件偏移（仅作为可选目标，绝不作为前置阻断条件）
constexpr std::uintptr_t kOffSelfHealthWidget      = 0x0B30u; // 2864
constexpr std::uintptr_t kOffWeaponParent          = 0x07B0u; // 1968
constexpr std::uintptr_t kOffThrowableParent       = 0x1598u; // 5528
constexpr std::uintptr_t kOffGrenadeWidget         = 0x20B8u; // 8376
constexpr std::uintptr_t kOffStimWidget            = 0x53C8u; // 21448

struct OffsetParentPair {
    std::uintptr_t offset;
    std::uintptr_t parent_offset;
};

constexpr OffsetParentPair kPartialInventoryFixedParts[2] = {
    {8032u, kOffThrowableParent},
    {9072u, kOffThrowableParent},
};

// Stingray UI Widget (0x100 B) 通用字段偏移
constexpr std::size_t    kWidgetStructSize          = 0x100u;
constexpr std::uintptr_t kWidgetOffFlags            = 0x00u;
constexpr std::uintptr_t kWidgetOffLocalOpacity     = 0x44u;
constexpr std::uintptr_t kWidgetOffEffectiveOpacity = 0x54u;
constexpr std::uintptr_t kWidgetOffDirty            = 0xB8u;
constexpr std::uintptr_t kWidgetOffChild            = 0xE0u;
constexpr std::uintptr_t kWidgetOffSibling          = 0xE8u;
constexpr std::uintptr_t kWidgetOffParent           = 0xF0u;
constexpr std::uintptr_t kWidgetOffGuiContext       = 0xF8u;

// 稳态单次连续只读防回弹探测窗口：[kWidgetOffFlags .. kWidgetOffEffectiveOpacity + 4) = 0x58 (88B)
constexpr std::size_t    kWidgetDriftProbeSize      =
    (kWidgetOffEffectiveOpacity + sizeof(std::uint32_t)) - kWidgetOffFlags;
static_assert(kWidgetOffFlags == 0u, "kWidgetOffFlags 必须为 0");
static_assert(kWidgetDriftProbeSize <= kWidgetStructSize, "连续漂移探测窗口不得超过 Widget 结构体大小");

constexpr std::uint32_t  kFlagRefreshBit            = 0x04u;
constexpr std::uint32_t  kDirtyOpacityBit           = 0x20u;
constexpr std::uint32_t  kFloatOneBits              = 127u << 23u; // 1.0f IEEE754
constexpr float          kEffectiveOpacityThreshold = 0.001f;

constexpr std::size_t    kMaxVisitedNodes           = 256u; // 子树遍历硬上限 <= 256
constexpr std::size_t    kMaxStackNodes             = 256u;
constexpr std::size_t    kMaxAncestorHops           = 32u;

// ============================================================================
// 2. 轻量安全读取与不误杀引擎真实 Widget Flags 的校验工具
// ============================================================================

struct ParsedWidget {
    std::uint32_t  flags{0u};
    std::uint32_t  local_opacity_bits{0u};
    std::uint32_t  effective_opacity_bits{0u};
    std::uint32_t  dirty{0u};
    std::uintptr_t child{0u};
    std::uintptr_t sibling{0u};
    std::uintptr_t parent{0u};
    std::uintptr_t gui_context{0u};

    [[nodiscard]] float LocalOpacity() const noexcept {
        return std::bit_cast<float>(local_opacity_bits);
    }
    [[nodiscard]] float EffectiveOpacity() const noexcept {
        return std::bit_cast<float>(effective_opacity_bits);
    }
    [[nodiscard]] std::uint32_t Kind() const noexcept {
        return (flags >> 18u) & 0x0Fu;
    }
};

// 允许引擎真实合法高位标志（例如 0xE0010000），仅拦截零值与明显释放毒化/销毁哨兵坏值
[[nodiscard]] constexpr bool IsWidgetFlagsPlausible(std::uint32_t flags) noexcept {
    if (flags == 0u) {
        return false;
    }
    switch (flags) {
        case 0xFFFFFFFFu:
        case 0xDEADBEEFu:
        case 0xFEEEFEEEu:
        case 0xDDDDDDDDu:
        case 0xCDCDCDCDu:
        case 0xBAADF00Du:
        case 0xABABABABu:
            return false;
        default:
            return true;
    }
}

[[nodiscard]] constexpr bool IsNullableCanonicalLink(std::uintptr_t ptr) noexcept {
    return (ptr == 0u) || safe_mem::IsCanonicalUserAddress(ptr);
}

// 一次性安全读取 0x100 字节 Stingray Widget 结构体（零裸指针解引用）
[[nodiscard]] bool ReadWidgetRaw(std::uintptr_t addr, ParsedWidget& out) noexcept {
    out = ParsedWidget{};
    if (!safe_mem::IsCanonicalUserRange(addr, kWidgetStructSize)) {
        return false;
    }
    std::uint8_t buf[kWidgetStructSize]{};
    if (!safe_mem::SafeReadMemory(addr, buf, sizeof(buf))) {
        return false;
    }
    std::memcpy(&out.flags,                  buf + kWidgetOffFlags,            sizeof(out.flags));
    std::memcpy(&out.local_opacity_bits,     buf + kWidgetOffLocalOpacity,     sizeof(out.local_opacity_bits));
    std::memcpy(&out.effective_opacity_bits, buf + kWidgetOffEffectiveOpacity, sizeof(out.effective_opacity_bits));
    std::memcpy(&out.dirty,                  buf + kWidgetOffDirty,            sizeof(out.dirty));
    std::memcpy(&out.child,                  buf + kWidgetOffChild,            sizeof(out.child));
    std::memcpy(&out.sibling,                buf + kWidgetOffSibling,          sizeof(out.sibling));
    std::memcpy(&out.parent,                 buf + kWidgetOffParent,           sizeof(out.parent));
    std::memcpy(&out.gui_context,            buf + kWidgetOffGuiContext,       sizeof(out.gui_context));
    return true;
}

// 读取并校验节点身份（不再强制要求 kind==1，不再要求 +0xB30，不再误杀 0xE0010000 flags）
[[nodiscard]] bool ReadVerifiedWidget(
    std::uintptr_t addr,
    ParsedWidget& out_raw,
    VanillaHudHider::WidgetIdentity& out_id) noexcept {
    out_id = VanillaHudHider::WidgetIdentity{};
    if (!ReadWidgetRaw(addr, out_raw)) {
        return false;
    }
    if (!IsWidgetFlagsPlausible(out_raw.flags)) {
        return false;
    }
    if (!safe_mem::IsCanonicalUserAddress(out_raw.gui_context)) {
        return false;
    }
    if (!IsNullableCanonicalLink(out_raw.parent)) {
        return false;
    }
    const float local_op = out_raw.LocalOpacity();
    if (!std::isfinite(local_op) || local_op < -0.05f || local_op > 2.0f) {
        return false;
    }
    out_id.context = out_raw.gui_context;
    out_id.parent  = out_raw.parent;
    out_id.kind    = out_raw.Kind();
    return true;
}

// 计算安全的原始不透明度备份位：原样保存 [0.0f, 1.0f]（含 [0.0f, 0.05f] 与 0.0f）原始透明度，绝不擅自改写为 1.0f
[[nodiscard]] std::uint32_t NormalizeSavedOpacityBits(float cur_opacity) noexcept {
    if (!std::isfinite(cur_opacity)) {
        return kFloatOneBits;
    }
    if (cur_opacity <= 0.0f) {
        return std::bit_cast<std::uint32_t>(0.0f);
    }
    if (cur_opacity >= 1.0f) {
        return kFloatOneBits;
    }
    return std::bit_cast<std::uint32_t>(cur_opacity);
}

// 验证部分模式可选子节点确实归属于 target_ancestor 子树（最多向上追溯 8 层）
[[nodiscard]] bool IsOwnedByAncestor(
    const VanillaHudHider::WidgetIdentity& child_id,
    std::uintptr_t target_ancestor,
    std::uintptr_t expected_ctx,
    int max_depth = 8) noexcept {
    std::uintptr_t anc = child_id.parent;
    for (int depth = 0; depth < max_depth && anc != 0u; ++depth) {
        if (anc == target_ancestor) {
            return true;
        }
        ParsedWidget                    anc_raw{};
        VanillaHudHider::WidgetIdentity anc_id{};
        if (!ReadVerifiedWidget(anc, anc_raw, anc_id) ||
            anc_id.context != expected_ctx ||
            anc_id.parent == anc) {
            return false;
        }
        anc = anc_id.parent;
    }
    return false;
}

// 韧性节点树透明度写入与脏位传播（对齐引擎树节点传播短路语义）：
//   1. 安全写入根节点 local_opacity (+0x44)
//   2. 迭代 DFS 遍历子节点（严格上限 <= 256，仅对后代节点走 sibling，不对根节点走 sibling）
//      - 遇到任何不可读/坏 flags/上下文不匹配的坏子节点，仅跳过该分支，严禁整树回滚！
//      - 采用 SafeWriteU32（受 safe_mem SEH+可写页保护，避免每节点重复 VirtualQuery 内核锁竞争）
//      - 对齐 0x12E42AA：若非根后代节点已同时具备 dirty(0x20) 与 refresh(0x04)，跳过其 child 子树重复遍历（仍展开 sibling）
//   3. 向上遍历 parent (+0xF0) 祖先链（上限 32 层，含防环检测），对齐 0x12E5077：首遇已具备 flags(0x04) 的祖先即终止上溯
[[nodiscard]] bool SetWidgetOpacityTreeResilient(
    std::uintptr_t root_widget,
    std::uintptr_t expected_ctx,
    float target_alpha) noexcept {
    if (!std::isfinite(target_alpha) || target_alpha < 0.0f || target_alpha > 1.0f) {
        return false;
    }
    if (!safe_mem::IsCanonicalUserRange(root_widget, kWidgetStructSize) ||
        !safe_mem::IsCanonicalUserAddress(expected_ctx)) {
        return false;
    }

    // 读取并确认根节点仍属于目标上下文
    ParsedWidget root_raw{};
    if (!ReadWidgetRaw(root_widget, root_raw) ||
        !IsWidgetFlagsPlausible(root_raw.flags) ||
        root_raw.gui_context != expected_ctx ||
        !IsNullableCanonicalLink(root_raw.parent)) {
        return false;
    }

    // 1) 安全写入根节点 local_opacity (+0x44)，受 safe_mem SEH+可写页校验保护
    if (!safe_mem::SafeWriteF32(root_widget + kWidgetOffLocalOpacity, target_alpha)) {
        return false;
    }

    // 2) 迭代遍历子树（上限 <= 256 节点；单分支坏子节点直接跳过，绝不整树回滚）
    std::uintptr_t stack[kMaxStackNodes]{};
    std::uintptr_t visited[kMaxVisitedNodes]{};
    std::size_t    sp            = 0u;
    std::size_t    visited_count = 0u;

    stack[sp++] = root_widget;

    while (sp > 0u && visited_count < kMaxVisitedNodes) {
        const std::uintptr_t cur = stack[--sp];
        if (!safe_mem::IsCanonicalUserRange(cur, kWidgetStructSize)) {
            continue;
        }

        bool already_seen = false;
        for (std::size_t i = 0u; i < visited_count; ++i) {
            if (visited[i] == cur) {
                already_seen = true;
                break;
            }
        }
        if (already_seen) {
            continue;
        }
        visited[visited_count++] = cur;

        ParsedWidget cur_raw{};
        if (!ReadWidgetRaw(cur, cur_raw)) {
            continue; // 坏子节点：跳过该分支，绝不回滚整棵树
        }
        if (!IsWidgetFlagsPlausible(cur_raw.flags) || cur_raw.gui_context != expected_ctx) {
            continue; // 销毁或异上下文节点：跳过该分支
        }

        const bool had_dirty   = (cur_raw.dirty & kDirtyOpacityBit) != 0u;
        const bool had_refresh = (cur_raw.flags & kFlagRefreshBit) != 0u;

        if (!had_dirty) {
            (void)safe_mem::SafeWriteU32(cur + kWidgetOffDirty, cur_raw.dirty | kDirtyOpacityBit);
        }
        if (!had_refresh) {
            (void)safe_mem::SafeWriteU32(cur + kWidgetOffFlags, cur_raw.flags | kFlagRefreshBit);
        }

        // 仅对后代节点继续展开 sibling，不越界触碰根节点的兄弟节点（对齐 0x12E4284）
        if (cur != root_widget && cur_raw.sibling != 0u) {
            if (safe_mem::IsCanonicalUserRange(cur_raw.sibling, kWidgetStructSize) && sp < kMaxStackNodes) {
                stack[sp++] = cur_raw.sibling;
            }
        }
        // 对齐 0x12E42AA：非根后代若已同时置位 dirty(0x20) 与 flags(0x04)，其整棵子树已处于脏待刷状态，无需重复压栈
        if (cur_raw.child != 0u && !(cur != root_widget && had_dirty && had_refresh)) {
            if (safe_mem::IsCanonicalUserRange(cur_raw.child, kWidgetStructSize) && sp < kMaxStackNodes) {
                stack[sp++] = cur_raw.child;
            }
        }
    }

    // 3) 向上遍历祖先链 (+0xF0)，置位 flags (+0x00 |= 0x04)；对齐 0x12E5077 首遇已置位祖先即短路停止
    std::uintptr_t anc_visited[kMaxAncestorHops]{};
    std::uintptr_t anc = root_raw.parent;
    for (std::size_t hop = 0u; hop < kMaxAncestorHops && anc != 0u; ++hop) {
        if (anc == root_widget || !safe_mem::IsCanonicalUserRange(anc, kWidgetStructSize)) {
            break;
        }
        bool cycle = false;
        for (std::size_t i = 0u; i < hop; ++i) {
            if (anc_visited[i] == anc) {
                cycle = true;
                break;
            }
        }
        if (cycle) {
            break;
        }
        anc_visited[hop] = anc;

        ParsedWidget anc_raw{};
        if (!ReadWidgetRaw(anc, anc_raw) ||
            !IsWidgetFlagsPlausible(anc_raw.flags) ||
            anc_raw.gui_context != expected_ctx) {
            break;
        }
        if ((anc_raw.flags & kFlagRefreshBit) != 0u) {
            break; // 该祖先及其更高层祖先均已处于待刷新状态
        }
        (void)safe_mem::SafeWriteU32(anc + kWidgetOffFlags, anc_raw.flags | kFlagRefreshBit);
        if (!IsNullableCanonicalLink(anc_raw.parent) || anc_raw.parent == anc) {
            break;
        }
        anc = anc_raw.parent;
    }

    return true;
}

// 统一靶场实战态势判定（对齐 hd2-native-hud-and-overlay 规范）：
// MainContext+0xAC29C == 3 && *(ProjectileSystem 0x02E381E0)+0x28 != 0 && *(CameraMgr 0x02E287D0)+0x44 > 55.0f
[[nodiscard]] bool IsFiringRangeCombatActive() noexcept {
    if (!safe_mem::IsGameDllBuildVerified()) {
        return false;
    }
    std::uintptr_t main_ctx = 0u;
    if (!safe_mem::SafeReadGameGlobalPtr(kRvaMainContextGlobal, main_ctx) || main_ctx == 0u) {
        return false;
    }
    std::uint32_t ctx_phase = 0u;
    if (!safe_mem::SafeRead(main_ctx + kMainCtxOffPhase, ctx_phase) || ctx_phase != 3u) {
        return false;
    }
    std::uintptr_t proj_sys = 0u;
    if (!safe_mem::SafeReadGameGlobalPtr(kRvaProjectileSystemGlobal, proj_sys) || proj_sys == 0u) {
        return false;
    }
    std::uintptr_t proj_active = 0u;
    if (!safe_mem::SafeRead(proj_sys + kProjSysOffActiveFlag, proj_active) || proj_active == 0u) {
        return false;
    }
    std::uintptr_t cam_mgr = 0u;
    if (!safe_mem::SafeReadGameGlobalPtr(kRvaCameraManagerGlobal, cam_mgr) || cam_mgr == 0u) {
        return false;
    }
    float cam_z = 0.0f;
    if (!safe_mem::SafeRead(cam_mgr + kCamMgrOffPosZ, cam_z) ||
        !std::isfinite(cam_z) || cam_z <= kFiringRangeMinCamZ) {
        return false;
    }
    return true;
}

} // namespace

// ============================================================================
// 3. 只读诊断与单元测试状态查询契约
// ============================================================================

std::size_t VanillaHudHider::GetHiddenWidgetCount() const noexcept {
    std::size_t count = 0u;
    for (const auto& item : saved_) {
        if (item.used) {
            ++count;
        }
    }
    return count;
}

bool VanillaHudHider::IsMainContextOverrideActive() const noexcept {
    for (const auto& slot : main_ctx_backups_) {
        if (slot.backed_up) {
            return true;
        }
    }
    return false;
}

// ============================================================================
// 4. 精准探针：严格区分「指针暂不可读」与「实例明确销毁/换址」
// ============================================================================

VanillaHudHider::GlobalPtrProbe VanillaHudHider::ProbeGameGlobalPtr(
    std::uint32_t rva,
    std::uintptr_t& out_ptr) noexcept {
    out_ptr = 0u;
    if (!safe_mem::IsGameDllBuildVerified()) {
        return GlobalPtrProbe::UnverifiedBuild;
    }
    const std::uintptr_t slot_addr = safe_mem::ResolveGameRva(rva);
    if (slot_addr == 0u) {
        return GlobalPtrProbe::UnverifiedBuild;
    }
    std::uintptr_t raw = 0u;
    if (!safe_mem::SafeRead(slot_addr, raw)) {
        return GlobalPtrProbe::ReadFailed;
    }
    if (raw == 0u) {
        return GlobalPtrProbe::DestroyedOrNull;
    }
    if (!safe_mem::IsCanonicalUserAddress(raw)) {
        return GlobalPtrProbe::ReadFailed;
    }
    out_ptr = raw;
    return GlobalPtrProbe::Live;
}

VanillaHudHider::HudManagerProbe VanillaHudHider::ProbeHudManager(std::uintptr_t& out_manager) noexcept {
    out_manager = 0u;
    std::uintptr_t mgr = 0u;
    const GlobalPtrProbe gp = ProbeGameGlobalPtr(kRvaHudManagerGlobal, mgr);
    if (gp == GlobalPtrProbe::UnverifiedBuild) {
        return HudManagerProbe::UnverifiedBuild;
    }
    if (gp == GlobalPtrProbe::ReadFailed) {
        return HudManagerProbe::ReadFailed;
    }
    if (gp == GlobalPtrProbe::DestroyedOrNull) {
        return HudManagerProbe::Destroyed;
    }
    std::uint8_t built = 0u;
    if (!safe_mem::SafeRead(mgr + kOffHudBuiltFlag, built)) {
        // mgr 指针有效但 built_flag 所在页暂不可读：视为瞬时不可读，绝不误删备份！
        return HudManagerProbe::ReadFailed;
    }
    if (built == 0u) {
        return HudManagerProbe::Destroyed;
    }
    out_manager = mgr;
    return HudManagerProbe::Active;
}

// ============================================================================
// 5. 机制 A：MainContext (*0x02CE1508) 原生 4 态显示设置事务性覆写与保留重试恢复
// ============================================================================

// 返回 true 表示该槽已彻底结案（已确认写回成功、无需恢复或原实例已销毁换址）；
// 返回 false 表示因瞬时不可读或写回失败保留了备份条目，须在下一跳持续重试！
bool VanillaHudHider::RestoreMainContextSlot(
    std::size_t idx,
    GlobalPtrProbe probe,
    std::uintptr_t live_main_ctx) noexcept {
    if (idx >= kMainCtxSlotCount) {
        return true;
    }
    MainCtxSlotBackup& slot = main_ctx_backups_[idx];
    if (!slot.backed_up) {
        return true;
    }

    // 仅当确认全局槽明确读出 0（实例销毁）或读出新的合法不同实例地址时，才直接释放旧备份
    if (probe == GlobalPtrProbe::DestroyedOrNull ||
        (probe == GlobalPtrProbe::Live && live_main_ctx != slot.main_ctx_addr)) {
        slot = MainCtxSlotBackup{};
        return true;
    }

    // 全局槽暂不可读或版本锁未就绪：保留备份待下帧重试，绝不丢弃！
    if (probe != GlobalPtrProbe::Live) {
        return false;
    }

    if (slot.orig_value > kMainCtxHudStateMaxValid) {
        slot = MainCtxSlotBackup{};
        return true;
    }

    std::uint32_t cur_val = 0u;
    if (!safe_mem::SafeRead(live_main_ctx + slot.field_offset, cur_val)) {
        // 目标页暂不可读：保留备份条目，下一跳重试恢复！
        return false;
    }

    if (cur_val == kMainCtxHudStateHidden && slot.orig_value != kMainCtxHudStateHidden) {
        if (!safe_mem::SafeWriteU32(live_main_ctx + slot.field_offset, slot.orig_value)) {
            // 写回失败（如瞬时只读/保护异常）：保留备份条目，下一跳持续重试！
            return false;
        }
    }

    slot = MainCtxSlotBackup{};
    return true;
}

bool VanillaHudHider::RestoreAllMainContext() noexcept {
    if (!IsMainContextOverrideActive()) {
        return true;
    }
    std::uintptr_t live_main_ctx = 0u;
    const GlobalPtrProbe probe = ProbeGameGlobalPtr(kRvaMainContextGlobal, live_main_ctx);
    bool all_resolved = true;
    for (std::size_t i = 0u; i < kMainCtxSlotCount; ++i) {
        if (!RestoreMainContextSlot(i, probe, live_main_ctx)) {
            all_resolved = false;
        }
    }
    return all_resolved;
}

// 返回 true 表示全部待恢复项均已结案；返回 false 表示存在因瞬时读写失败保留待重试的备份项
bool VanillaHudHider::SyncMainContextSettings(bool want_health_stamina, bool want_weapon_ammo) noexcept {
    if (!want_health_stamina && !want_weapon_ammo) {
        return RestoreAllMainContext();
    }

    std::uintptr_t main_ctx = 0u;
    const GlobalPtrProbe probe = ProbeGameGlobalPtr(kRvaMainContextGlobal, main_ctx);
    if (probe == GlobalPtrProbe::UnverifiedBuild || probe == GlobalPtrProbe::ReadFailed) {
        // MainContext 暂不可读：严禁清空已有备份，保留待下一跳重试！
        return !IsMainContextOverrideActive();
    }
    if (probe == GlobalPtrProbe::DestroyedOrNull) {
        // 明确读出全局指针为 0：原实例已销毁，安全释放旧备份
        for (auto& slot : main_ctx_backups_) {
            slot = MainCtxSlotBackup{};
        }
        return true;
    }

    const bool slot_wanted[kMainCtxSlotCount] = {
        want_health_stamina, // slot 0: +0xAC590 生命栏
        want_weapon_ammo,    // slot 1: +0xAC594 武器/弹药/手雷/治疗针
        want_health_stamina, // slot 2: +0xAC5A8 体力条
    };

    bool all_restores_resolved = true;
    for (std::size_t i = 0u; i < kMainCtxSlotCount; ++i) {
        const std::uintptr_t off = kMainCtxSlotOffsets[i];
        MainCtxSlotBackup&   slot = main_ctx_backups_[i];

        // 若 MainContext 实例地址发生变化，确认旧实例已替换，安全丢弃旧实例备份
        if (slot.backed_up && slot.main_ctx_addr != main_ctx) {
            slot = MainCtxSlotBackup{};
        }

        if (!slot_wanted[i]) {
            if (slot.backed_up && !RestoreMainContextSlot(i, probe, main_ctx)) {
                all_restores_resolved = false;
            }
            continue;
        }

        std::uint32_t cur_val = 0u;
        if (!safe_mem::SafeRead(main_ctx + off, cur_val) || cur_val > kMainCtxHudStateMaxValid) {
            continue;
        }

        if (!slot.backed_up) {
            if (cur_val == kMainCtxHudStateHidden) {
                // 原值本身已为 3 (完全隐藏)：核验可写后仅记录备份值 3，不改变玩家原生选择
                if (safe_mem::IsWritableRange(main_ctx + off, sizeof(std::uint32_t))) {
                    slot.backed_up     = true;
                    slot.main_ctx_addr = main_ctx;
                    slot.field_offset  = off;
                    slot.orig_value    = cur_val;
                }
            } else {
                // 原值为 0/1/2：必须先备份原值，再写入 3 (完全隐藏，绝不可写 2!)
                if (safe_mem::SafeWriteU32(main_ctx + off, kMainCtxHudStateHidden)) {
                    slot.backed_up     = true;
                    slot.main_ctx_addr = main_ctx;
                    slot.field_offset  = off;
                    slot.orig_value    = cur_val;
                }
            }
        } else if (cur_val != kMainCtxHudStateHidden) {
            // 若引擎在切配置/重载时重置了字段值，保留首次备份的原始值并重新压回 3
            (void)safe_mem::SafeWriteU32(main_ctx + off, kMainCtxHudStateHidden);
        }
    }
    return all_restores_resolved;
}

// ============================================================================
// 6. 机制 B：MissionHud 7 大核心节点保留重试恢复与主驱动循环
// ============================================================================

// 返回 true 表示该节点已结案（已确认写回成功、身份变更或原实例已销毁）；
// 返回 false 表示因管理器/节点暂不可读或写回失败保留了备份条目，须在下一跳持续重试！
bool VanillaHudHider::RestoreWidgetEntry(
    SavedWidgetEntry& item,
    HudManagerProbe mgr_probe,
    std::uintptr_t live_mgr) noexcept {
    if (!item.used) {
        return true;
    }

    // 仅当确认 HudManager 明确销毁（全局槽为 0 或 built==0）或换址重建时才直接释放旧备份
    if (mgr_probe == HudManagerProbe::Destroyed ||
        (mgr_probe == HudManagerProbe::Active && live_mgr != item.manager_addr)) {
        item = SavedWidgetEntry{};
        return true;
    }

    // 管理器指针或 built 页暂不可读：保留备份待下一跳重试！
    if (mgr_probe != HudManagerProbe::Active) {
        return false;
    }

    ParsedWidget cur_raw{};
    if (!ReadWidgetRaw(item.widget_addr, cur_raw)) {
        // 节点页暂不可读：保留备份条目，下一跳持续重试！
        return false;
    }

    // 节点内存可读：校验节点身份（若已被引擎销毁或复用到异上下文/父节点/类型，说明原组件已不在）
    if (!IsWidgetFlagsPlausible(cur_raw.flags) ||
        cur_raw.gui_context != item.identity.context ||
        cur_raw.parent != item.identity.parent ||
        cur_raw.Kind() != item.identity.kind) {
        item = SavedWidgetEntry{};
        return true;
    }

    if (item.has_saved_opacity) {
        const float cur_local = cur_raw.LocalOpacity();
        if (!std::isfinite(cur_local) ||
            cur_local <= kEffectiveOpacityThreshold ||
            cur_raw.local_opacity_bits != item.orig_alpha_bits) {
            const float orig_alpha = std::bit_cast<float>(item.orig_alpha_bits);
            if (!SetWidgetOpacityTreeResilient(item.widget_addr, item.identity.context, orig_alpha)) {
                // 写回失败（如瞬时只读/保护异常）：保留备份条目，下一跳持续重试！
                return false;
            }
        }
    }

    item = SavedWidgetEntry{};
    return true;
}

bool VanillaHudHider::RestoreAllWidgets() noexcept {
    std::uintptr_t live_mgr = 0u;
    const HudManagerProbe probe = ProbeHudManager(live_mgr);
    bool all_resolved = true;
    for (auto& item : saved_) {
        if (item.used && !RestoreWidgetEntry(item, probe, live_mgr)) {
            all_resolved = false;
        }
    }
    return all_resolved;
}

void VanillaHudHider::RestoreAll() noexcept {
    const bool has_widgets = (GetHiddenWidgetCount() > 0u);
    const bool has_ctx     = IsMainContextOverrideActive();

    bool ctx_ok     = true;
    bool widgets_ok = true;
    if (has_ctx) {
        ctx_ok = RestoreAllMainContext();
    }
    if (has_widgets) {
        widgets_ok = RestoreAllWidgets();
    }

    const bool still_remaining = IsMainContextOverrideActive() || (GetHiddenWidgetCount() > 0u);
    has_pending_restore_       = (!ctx_ok || !widgets_ok) && still_remaining;
    any_hidden_                = still_remaining;
    last_want_self_            = false;
    last_want_full_            = false;
    last_want_team_            = false;
    poll_cooldown_sec_         = 0.0f;
    drift_check_tick_          = 0u;
    firing_range_probe_skip_   = 0u;
    last_firing_range_active_  = false;
}

void VanillaHudHider::PruneConfirmedDestroyedBackups() noexcept {
    std::uintptr_t       live_mc  = 0u;
    const GlobalPtrProbe mc_probe = ProbeGameGlobalPtr(kRvaMainContextGlobal, live_mc);
    for (auto& slot : main_ctx_backups_) {
        if (!slot.backed_up) {
            continue;
        }
        std::uint32_t cur_val = 0u;
        const bool unmapped_or_destroyed =
            (mc_probe == GlobalPtrProbe::DestroyedOrNull) ||
            (mc_probe == GlobalPtrProbe::Live && live_mc != slot.main_ctx_addr) ||
            !safe_mem::IsCanonicalUserRange(slot.main_ctx_addr + slot.field_offset, sizeof(std::uint32_t)) ||
            !safe_mem::SafeRead(slot.main_ctx_addr + slot.field_offset, cur_val);
        if (unmapped_or_destroyed) {
            slot = MainCtxSlotBackup{};
            ++restore_warning_count_;
            ::OutputDebugStringA(
                "[Icefeather][VanillaHudHider][WARN] 经 SafeRead 确认 MainContext 目标已销毁或解映射，停止该槽恢复重试。\n");
        }
    }

    std::uintptr_t        live_mgr  = 0u;
    const HudManagerProbe mgr_probe = ProbeHudManager(live_mgr);
    for (auto& s : saved_) {
        if (!s.used) {
            continue;
        }
        ParsedWidget cur_raw{};
        const bool unmapped_or_destroyed =
            (mgr_probe == HudManagerProbe::Destroyed) ||
            (mgr_probe == HudManagerProbe::Active && live_mgr != s.manager_addr) ||
            !ReadWidgetRaw(s.widget_addr, cur_raw) ||
            !IsWidgetFlagsPlausible(cur_raw.flags) ||
            cur_raw.gui_context != s.identity.context ||
            cur_raw.parent != s.identity.parent ||
            cur_raw.Kind() != s.identity.kind;
        if (unmapped_or_destroyed) {
            s = SavedWidgetEntry{};
            ++restore_warning_count_;
            ::OutputDebugStringA(
                "[Icefeather][VanillaHudHider][WARN] 经 SafeRead 确认 MissionHud 节点已销毁或解映射，停止该节点恢复重试。\n");
        }
    }

    const bool still_remaining = IsMainContextOverrideActive() || (GetHiddenWidgetCount() > 0u);
    has_pending_restore_       = still_remaining;
    any_hidden_                = still_remaining;
}

void VanillaHudHider::Reset() noexcept {
    // 运行期非阻塞复位：严禁调用 Sleep / SwitchToThread！
    // 单次尝试恢复 + 清理确认销毁项，若仍有存活但瞬时不可写项则保留备份交由后续帧异步重试。
    RestoreAll();
    if (has_pending_restore_) {
        PruneConfirmedDestroyedBackups();
    }

    const bool remaining = IsMainContextOverrideActive() || (GetHiddenWidgetCount() > 0u);
    if (!remaining) {
        last_manager_addr_ = 0u;
    }
    has_pending_restore_ = remaining;
    any_hidden_          = remaining;
    last_want_self_      = false;
    last_want_full_      = false;
    last_want_team_      = false;
    poll_cooldown_sec_   = 0.0f;
    drift_check_tick_    = 0u;
    firing_range_probe_skip_  = 0u;
    last_firing_range_active_ = false;
}

void VanillaHudHider::RestoreAllBlocking() noexcept {
    // 仅限插件卸载 / 析构退出路径使用：若首次非阻塞复位残留存活但瞬时不可写的恢复项，允许有限轮让出重试。
    Reset();

    constexpr int kMaxUnloadRestoreRounds = 16;
    for (int retry = 0; retry < kMaxUnloadRestoreRounds && has_pending_restore_; ++retry) {
        if (!::SwitchToThread()) {
            ::Sleep((retry >= 8) ? 1u : 0u);
        }
        RestoreAll();
        if (!has_pending_restore_) {
            break;
        }
        PruneConfirmedDestroyedBackups();
    }

    const bool remaining_after_retries = IsMainContextOverrideActive() || (GetHiddenWidgetCount() > 0u);
    if (remaining_after_retries) {
        ++restore_warning_count_;
        ::OutputDebugStringA(
            "[Icefeather][VanillaHudHider][WARN] RestoreAllBlocking 卸载退出多轮尽力还原后仍有存活节点暂不可写，已保留备份记录！\n");
    } else {
        last_manager_addr_ = 0u;
    }
    has_pending_restore_ = remaining_after_retries;
    any_hidden_          = remaining_after_retries;
    last_want_self_      = false;
    last_want_full_      = false;
    last_want_team_      = false;
    poll_cooldown_sec_   = 0.0f;
    drift_check_tick_    = 0u;
    firing_range_probe_skip_  = 0u;
    last_firing_range_active_ = false;
}

void VanillaHudHider::Tick(
    const WorldHudFrameSnapshot& snap,
    const Settings& cfg,
    float dt_sec,
    const SquadHudDrawFeedback& draw_feedback) noexcept {
    TickInternal(snap, cfg, dt_sec, draw_feedback, snap.world_ptr);
}

void VanillaHudHider::Tick(const WorldHudFrameSnapshot& snap, const Settings& cfg, float dt_sec) noexcept {
    const std::uint64_t  now_ms           = (snap.sample_time_ms != 0u) ? snap.sample_time_ms : ::GetTickCount64();
    const std::uintptr_t compat_world_ptr = (snap.world_ptr != 0u) ? snap.world_ptr : static_cast<std::uintptr_t>(1u);
    SquadHudDrawFeedback compat_fb{};
    compat_fb.world_ptr            = compat_world_ptr;
    compat_fb.draw_time_ms         = now_ms;
    compat_fb.frame_seq            = snap.frame_seq;
    compat_fb.local_card_drawn     = true;
    compat_fb.teammate_cards_drawn = true;
    compat_fb.qscan_drawn          = snap.qscan_active && (snap.qscan_count > 0);
    TickInternal(snap, cfg, dt_sec, compat_fb, compat_world_ptr);
}

void VanillaHudHider::TickInternal(
    const WorldHudFrameSnapshot& snap,
    const Settings& cfg,
    float dt_sec,
    const SquadHudDrawFeedback& draw_feedback,
    std::uintptr_t effective_world_ptr) noexcept {
    const float safe_dt = (std::isfinite(dt_sec) && dt_sec > 0.0f && dt_sec < 0.5f) ? dt_sec : 0.016f;

    // 极速短路：隐藏关闭、总开关/队友模块关闭、菜单遮挡或不可见时，直接跳过 GetTickCount64 与舰桥靶场探测（0 SafeRead）
    // 极简透明版默认 bg_opacity == 0% 全透明无背景，仅以前景/文字透明度与整体缩放门控自定义小队 HUD 是否激活
    const bool hide_enabled = cfg.squad.hide_original_hud || cfg.squad.full_hide_original_hud;
    const bool config_allows_hide =
        hide_enabled &&
        cfg.master.enabled &&
        cfg.master.mod_squad &&
        cfg.squad.enabled &&
        !snap.in_pause_or_mod_menu &&
        (cfg.squad.scale > 0.001f || cfg.squad.scale_pct > 0.1f) &&
        (cfg.squad.text_opacity > 0.001f || cfg.squad.font_opacity_pct > 0.5f) &&
        (snap.phase == GamePhase::InMission || snap.phase == GamePhase::ShipBridge);

    if (!config_allows_hide) {
        firing_range_probe_skip_  = 0u;
        last_firing_range_active_ = false;
        if (any_hidden_ || has_pending_restore_ || IsMainContextOverrideActive() || GetHiddenWidgetCount() > 0u) {
            RestoreAll();
        }
        return;
    }

    // 统计有效小队成员数与非本机队友数（兼顾 squad_count 与 squad[].valid）
    std::size_t valid_member_count   = 0u;
    std::size_t valid_teammate_count = 0u;
    for (const auto& m : snap.squad) {
        if (m.valid) {
            ++valid_member_count;
            if (!m.is_local) {
                ++valid_teammate_count;
            }
        }
    }
    if (valid_member_count == 0u && snap.squad_count > 0) {
        valid_member_count = static_cast<std::size_t>(snap.squad_count);
        if (snap.squad_count > 1) {
            valid_teammate_count = static_cast<std::size_t>(snap.squad_count - 1);
        }
    }
    const bool has_any_squad    = (valid_member_count > 0u);
    const bool solo_local_squad = has_any_squad && (valid_teammate_count == 0u) && (snap.squad_count <= 1);

    // 校验 Present 渲染线程回传的 SquadHudDrawFeedback 是否与当前非零 world_ptr 匹配且处于 <= 600ms 新鲜窗内
    const std::uint64_t tick_ms = ::GetTickCount64();
    std::uint64_t       now_ms  = tick_ms;
    if (snap.sample_time_ms != 0u) {
        if (snap.sample_time_ms < draw_feedback.draw_time_ms &&
            tick_ms >= draw_feedback.draw_time_ms &&
            (tick_ms - snap.sample_time_ms) <= kMaxDrawFeedbackFreshWindowMs) {
            now_ms = tick_ms;
        } else {
            now_ms = snap.sample_time_ms;
        }
    }
    const bool feedback_fresh =
        (effective_world_ptr != 0u) &&
        (draw_feedback.world_ptr == effective_world_ptr) &&
        (draw_feedback.draw_time_ms != 0u) &&
        (now_ms >= draw_feedback.draw_time_ms) &&
        ((now_ms - draw_feedback.draw_time_ms) <= kMaxDrawFeedbackFreshWindowMs);

    const bool draw_prereqs_ok =
        has_any_squad &&
        feedback_fresh &&
        draw_feedback.local_card_drawn;

    // 地面实战 (InMission) 与靶场实战态势 (MainContext+0xAC29C==3) 均允许隐藏；
    // 仅在全部隐藏前提（含本机卡片真实绘制反馈）满足时才在舰桥探测 IsFiringRangeCombatActive()，
    // 非隐藏/未命中靶场态的连续舰桥帧再做 4 帧分频，彻底消除普通舰桥反复读内存！
    bool phase_allows_hide = false;
    if (draw_prereqs_ok) {
        if (snap.phase == GamePhase::InMission) {
            phase_allows_hide         = true;
            firing_range_probe_skip_  = 0u;
            last_firing_range_active_ = false;
        } else if (snap.phase == GamePhase::ShipBridge) {
            if (any_hidden_ || firing_range_probe_skip_ == 0u) {
                last_firing_range_active_ = IsFiringRangeCombatActive();
                firing_range_probe_skip_  = last_firing_range_active_ ? 0u : 3u;
            } else {
                --firing_range_probe_skip_;
            }
            phase_allows_hide = last_firing_range_active_;
        }
    } else {
        firing_range_probe_skip_  = 0u;
        last_firing_range_active_ = false;
    }

    const bool custom_squad_active = draw_prereqs_ok && phase_allows_hide;

    const bool allow_team_hide =
        feedback_fresh &&
        draw_feedback.local_card_drawn &&
        (draw_feedback.teammate_cards_drawn || solo_local_squad);

    const bool want_self    = custom_squad_active && hide_enabled;
    const bool want_full    = custom_squad_active && cfg.squad.full_hide_original_hud;
    const bool want_team    = custom_squad_active && hide_enabled && cfg.squad.show_teammates && allow_team_hide;

    if (!want_self && !want_team) {
        if (any_hidden_ || has_pending_restore_ || IsMainContextOverrideActive() || GetHiddenWidgetCount() > 0u) {
            RestoreAll();
        }
        return;
    }

    const bool mode_changed =
        (want_self != last_want_self_) ||
        (want_full != last_want_full_) ||
        (want_team != last_want_team_);

    // 稳态快速路径：在 0.15s 冷却期内按每 4 帧（~15Hz）对已接管的 MainContext 与 Widget 节点做只读漂移/回弹检测；
    // 每个已隐藏节点仅使用 1 次连续 88B 栈上 SafeReadMemory([kWidgetOffFlags .. kWidgetOffEffectiveOpacity + 4)) 替代 3 次 SafeRead；
    // 一旦检测到 +0x44 != 0.0f 或有效透明度 +0x54 > 0.001f（受击/切枪/打开战备重刷）、MainContext 被重置、
    // 或存在待重试恢复项 (has_pending_restore_)，立刻打破冷却并于本跳重压/重试！
    if (!mode_changed && !has_pending_restore_ && poll_cooldown_sec_ > 0.0f && any_hidden_) {
        poll_cooldown_sec_ -= safe_dt;
        if (poll_cooldown_sec_ > 0.0f) {
            const bool run_drift_check = ((drift_check_tick_++ & 3u) == 0u);
            if (!run_drift_check) {
                return;
            }

            bool all_intact = true;

            // 1) 轻量核查 MainContext 4 态覆写未被重置
            for (const auto& slot : main_ctx_backups_) {
                if (!slot.backed_up) {
                    continue;
                }
                std::uint32_t cur_val = 0u;
                if (!safe_mem::SafeRead(slot.main_ctx_addr + slot.field_offset, cur_val) ||
                    cur_val != kMainCtxHudStateHidden) {
                    all_intact = false;
                    break;
                }
            }

            // 2) 单次连续栈上 SafeReadMemory 核查所有已隐藏 MissionHud 节点未被引擎重刷恢复 (+0x44 != 0.0f 或 +0x54 > 0.001f)
            if (all_intact) {
                std::uint8_t probe_buf[kWidgetDriftProbeSize]{};
                for (const auto& s : saved_) {
                    if (!s.used) {
                        continue;
                    }
                    if (!safe_mem::SafeReadMemory(s.widget_addr + kWidgetOffFlags, probe_buf, sizeof(probe_buf))) {
                        all_intact = false;
                        break;
                    }
                    std::uint32_t cur_flags     = 0u;
                    std::uint32_t cur_local_u32 = 0u;
                    std::uint32_t cur_eff_u32   = 0u;
                    std::memcpy(&cur_flags,     probe_buf + kWidgetOffFlags,            sizeof(cur_flags));
                    std::memcpy(&cur_local_u32, probe_buf + kWidgetOffLocalOpacity,     sizeof(cur_local_u32));
                    std::memcpy(&cur_eff_u32,   probe_buf + kWidgetOffEffectiveOpacity, sizeof(cur_eff_u32));
                    if (!IsWidgetFlagsPlausible(cur_flags)) {
                        all_intact = false;
                        break;
                    }
                    const float cur_local = std::bit_cast<float>(cur_local_u32);
                    const float cur_eff   = std::bit_cast<float>(cur_eff_u32);
                    if (!std::isfinite(cur_local) || cur_local != 0.0f ||
                        !std::isfinite(cur_eff) || cur_eff > kEffectiveOpacityThreshold) {
                        all_intact = false;
                        break;
                    }
                }
            }

            if (all_intact) {
                return;
            }
        }
    }

    poll_cooldown_sec_ = 0.15f;
    drift_check_tick_  = 0u;
    last_want_self_    = want_self;
    last_want_full_    = want_full;
    last_want_team_    = want_team;

    // ------------------------------------------------------------------------
    // 机制 A 驱动：MainContext (*0x02CE1508) 原生 4 态显示设置联动
    //   - 全隐模式：隐藏生命栏 (+0xAC590)、武器/弹药/手雷/治疗针 (+0xAC594)、体力条 (+0xAC5A8)
    //   - 部分模式：仅隐藏生命栏 (+0xAC590) 与体力条 (+0xAC5A8)，保留武器/弹药栏 (+0xAC594) 原值
    // ------------------------------------------------------------------------
    const bool mc_restores_ok = SyncMainContextSettings(want_self, want_full);

    // ------------------------------------------------------------------------
    // 机制 B 驱动：MissionHud (*(0x02E28788) + 0x24E340) 7 大核心节点树隐藏
    // ------------------------------------------------------------------------
    std::uintptr_t manager = 0u;
    const HudManagerProbe mgr_probe = ProbeHudManager(manager);
    if (mgr_probe != HudManagerProbe::Active) {
        if (mgr_probe == HudManagerProbe::Destroyed) {
            // 明确读出 HudManager==0 或 built_flag==0（实例已销毁）：安全清空旧节点表
            for (auto& s : saved_) {
                s = SavedWidgetEntry{};
            }
            last_manager_addr_ = 0u;
        } else {
            // HudManager 暂不可读或版本锁暂不可用：严格保留已有备份条目，下一跳继续重试！
            poll_cooldown_sec_ = 0.0f;
        }
        has_pending_restore_ = !mc_restores_ok || (mgr_probe != HudManagerProbe::Destroyed && GetHiddenWidgetCount() > 0u);
        any_hidden_          = IsMainContextOverrideActive() || (GetHiddenWidgetCount() > 0u);
        return;
    }

    if (last_manager_addr_ != 0u && manager != last_manager_addr_) {
        // HudManager 明确换址重建：原实例已销毁，安全清空旧节点记录
        for (auto& s : saved_) {
            s = SavedWidgetEntry{};
        }
    }
    last_manager_addr_ = manager;

    std::uintptr_t wanted_addrs[kMaxSavedWidgets]{};
    std::size_t    wanted_count = 0u;

    auto apply_hide_target = [&](
        std::uintptr_t widget_addr,
        std::uintptr_t root_ref,
        bool           check_parent,
        std::uintptr_t expected_parent,
        std::uintptr_t expected_ctx) noexcept {
        if (wanted_count >= kMaxSavedWidgets) {
            return;
        }
        ParsedWidget   raw{};
        WidgetIdentity id{};
        if (!ReadVerifiedWidget(widget_addr, raw, id)) {
            return;
        }
        if (expected_ctx != 0u && id.context != expected_ctx) {
            return;
        }
        if (check_parent && id.parent != expected_parent) {
            return;
        }

        // 去重登记到本轮期望隐藏集合
        for (std::size_t i = 0u; i < wanted_count; ++i) {
            if (wanted_addrs[i] == widget_addr) {
                return;
            }
        }
        wanted_addrs[wanted_count++] = widget_addr;

        // 查找已保存槽位（若地址复用但身份或管理器已变则清空旧条目）
        SavedWidgetEntry* slot_ptr = nullptr;
        for (auto& s : saved_) {
            if (s.used && s.widget_addr == widget_addr) {
                if (!(s.identity == id) || s.manager_addr != manager) {
                    s = SavedWidgetEntry{};
                } else {
                    slot_ptr = &s;
                }
                break;
            }
        }

        const float cur_local = raw.LocalOpacity();
        const float cur_eff   = raw.EffectiveOpacity();
        const bool  needs_apply =
            (slot_ptr == nullptr) ||
            !std::isfinite(cur_local) || (cur_local != 0.0f) ||
            !std::isfinite(cur_eff)   || (cur_eff > kEffectiveOpacityThreshold);

        if (needs_apply) {
            const bool already_saved = (slot_ptr != nullptr && slot_ptr->has_saved_opacity);
            const std::uint32_t save_bits = already_saved
                ? slot_ptr->orig_alpha_bits
                : NormalizeSavedOpacityBits(cur_local);
            if (SetWidgetOpacityTreeResilient(widget_addr, id.context, 0.0f)) {
                if (slot_ptr != nullptr) {
                    if (!slot_ptr->has_saved_opacity) {
                        slot_ptr->orig_alpha_bits   = save_bits;
                        slot_ptr->has_saved_opacity = true;
                    }
                } else {
                    for (auto& s : saved_) {
                        if (!s.used) {
                            s.used              = true;
                            s.has_saved_opacity = true;
                            s.widget_addr       = widget_addr;
                            s.manager_addr      = manager;
                            s.root_addr         = root_ref;
                            s.orig_alpha_bits   = save_bits;
                            s.identity          = id;
                            break;
                        }
                    }
                }
            }
        }
    };

    // 读取 Slot 0 self_panel 作为 MissionHud 上下文与父级锚点
    // （放开 kind==1 与 +0xB30 阻断前置条件，仅校验 flags 有效、ctx 有效、self_parent 合法）
    const std::uintptr_t self_panel     = manager + kOffMissionHud + kOffSelfPanelFromMission;
    const std::uintptr_t team_container = manager + kOffMissionHud + kOffTeamRootFromMission;

    ParsedWidget   self_raw{};
    WidgetIdentity self_id{};
    const bool     self_anchor_ok = ReadVerifiedWidget(self_panel, self_raw, self_id);
    if (self_anchor_ok) {
        const std::uintptr_t self_ctx    = self_id.context;
        const std::uintptr_t self_parent = self_id.parent;

        // 1) Slot 0: self_panel (mgr + 0x24E3A0)
        if (want_self && want_full) {
            apply_hide_target(self_panel, self_panel, true, self_parent, self_ctx);
        }

        // 2) Slots 1..4: 队友面板组 (mgr + 0x26D898, 0x26DE28, 0x2784C8, 0x282B68)
        //    严格校验 parent == mgr + 0x26D788 && ctx == self_ctx
        if (want_team) {
            const std::uintptr_t team_slots[4] = {
                team_container + kOffTeamSpeakerFromTeamRoot,
                team_container + kOffTeamFirstPanelFromTeamRoot,
                team_container + kOffTeamFirstPanelFromTeamRoot + kTeamPanelStride,
                team_container + kOffTeamFirstPanelFromTeamRoot + 2u * kTeamPanelStride,
            };
            for (const std::uintptr_t t_addr : team_slots) {
                apply_hide_target(t_addr, team_container, true, team_container, self_ctx);
            }
        }

        // 3) Slots 5..6: self siblings (mgr + 0x253AB8 体力, mgr + 0x256548 受伤提示)
        //    严格校验 parent == self_parent && ctx == self_ctx
        if (want_self) {
            const std::uintptr_t self_siblings[2] = {
                manager + kOffMissionHud + kOffSelfSiblingStaminaFromMission,
                manager + kOffMissionHud + kOffSelfSiblingBodyFromMission,
            };
            for (const std::uintptr_t sib_addr : self_siblings) {
                apply_hide_target(sib_addr, self_panel, true, self_parent, self_ctx);
            }
        }

        // 4) 部分隐藏模式 (want_self && !want_full)：不隐藏整个 self_panel 武器框，
        //    精准尝试隐藏生命/治疗针/手雷/投掷物子控件（全部可选，不因个别偏移缺失而阻塞其他节点）
        if (want_self && !want_full) {
            auto try_partial_child = [&](std::uintptr_t child_addr) noexcept {
                ParsedWidget   c_raw{};
                WidgetIdentity c_id{};
                if (ReadVerifiedWidget(child_addr, c_raw, c_id) &&
                    c_id.context == self_ctx &&
                    IsOwnedByAncestor(c_id, self_panel, self_ctx, 8)) {
                    apply_hide_target(child_addr, self_panel, false, 0u, self_ctx);
                }
            };

            try_partial_child(self_panel + kOffSelfHealthWidget);
            try_partial_child(self_panel + kOffStimWidget);
            try_partial_child(self_panel + kOffGrenadeWidget);
            apply_hide_target(
                self_panel + kOffThrowableParent,
                self_panel,
                true,
                self_panel + kOffWeaponParent,
                self_ctx);
            for (const auto& part : kPartialInventoryFixedParts) {
                apply_hide_target(
                    self_panel + part.offset,
                    self_panel,
                    true,
                    self_panel + part.parent_offset,
                    self_ctx);
            }
        }
    }

    // 5) 仅在锚点节点可读成功时，释放不再位于本轮期望集合中的旧隐藏节点
    //    （若锚点暂不可读则保留旧备份并在下帧重试，若单个节点写回失败同样保留重试）
    bool widget_restores_ok = true;
    if (self_anchor_ok) {
        for (auto& s : saved_) {
            if (!s.used) {
                continue;
            }
            bool keep = false;
            for (std::size_t i = 0u; i < wanted_count; ++i) {
                if (wanted_addrs[i] == s.widget_addr) {
                    keep = true;
                    break;
                }
            }
            if (!keep) {
                if (!RestoreWidgetEntry(s, mgr_probe, manager)) {
                    widget_restores_ok = false;
                }
            }
        }
    } else if (GetHiddenWidgetCount() > 0u) {
        widget_restores_ok = false;
    }

    has_pending_restore_ = !mc_restores_ok || !widget_restores_ok;
    if (has_pending_restore_) {
        poll_cooldown_sec_ = 0.0f;
    }
    any_hidden_ = IsMainContextOverrideActive() || (GetHiddenWidgetCount() > 0u);
}

} // namespace icefeather
