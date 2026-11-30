// ============================================================================
// 冰羽绫纱整合包 无背景极简透明版 (C++20 原生极速 - Build b26568081)
// 文件: tests/test_vanilla_hud_hider.cpp
// 职责:
//   离线内存模拟全面回归测试 `VanillaHudHider` 双引擎原版 HUD 隐藏与无损恢复：
//     1. 机制 A — MainContext (*0x02CE1508) 4-state (+0xAC590/+0xAC594/+0xAC5A8)
//        枚举覆盖 (0=始终显示, 1=动态, 2=仅地图显示, 3=完全隐藏)，校验隐藏写入 3（绝非 2），
//        以及切换回原值时的 100% 精确备份还原；
//     2. 机制 B — MissionHud (*0x02E28788 + 0x24E340) 7 大核心节点树隐藏：
//        Slot 0 (0x24E3A0), Slots 1..4 (0x26D898, 0x26DE28, 0x2784C8, 0x282B68),
//        Slots 5..6 (0x253AB8, 0x256548)，验证真实引擎高位 Flags (0xE0010000)、
//        不依赖 +0xB30 前置守卫、+0xB8|=0x20、+0x00|=0x04 与祖先链刷新位传播；
//     3. 坏子节点分支与环路注入压力测试：跳过坏分支不崩溃、绝不整树回滚；
//     4. 透明度回弹重压测试：+0x44 被引擎重置回 1.0f 及 +0x54 有效透明度 > 0.001f 回弹重压；
//     5. 生命周期 100% 还原测试：ESC/ModMenu、ShipBridge、Loading、靶场 (MainContext+0xAC29C==3)、
//        关闭开关、模式切换、热重载 (RestoreAll + 重建) 与析构卸载；
//     6. 非法野指针 / PAGE_NOACCESS / 悬空 GUI Context / 未过版本锁 / NaN dt 零崩溃测试；
//     7. 无背景极简透明版门控回归：`bg_opacity_pct=0% + font_opacity_pct=100%` 正常隐藏原版 HUD，
//        `font_opacity_pct=0%`（即使 `bg_opacity_pct=100%`）或 `scale_pct=0%` 立即自动还原不隐藏。
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "config/settings.hpp"
#include "core/safe_mem.hpp"
#include "core/shared_types.hpp"
#include "modules/vanilla_hud_hider.hpp"

#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>

#define VHH_TEST_ASSERT(cond, msg)                                                      \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            std::fprintf(stderr, "[断言失败] %s (文件 %s 行 %d)\n",                     \
                         msg, __FILE__, __LINE__);                                      \
            return 1;                                                                   \
        }                                                                               \
    } while (0)

namespace {

using namespace icefeather;

// Build b26568081 权威偏移常量
constexpr std::uint32_t  kMockGameImageSize     = 0x03382000u;
constexpr std::uint32_t  kExpectedGameTds       = 0x6AF322C1u;

constexpr std::uint32_t  kRvaMainContextGlobal  = 0x02CE1508u;
constexpr std::uint32_t  kRvaHudManagerGlobal   = 0x02E28788u;

// MainContext 字段偏移
constexpr std::size_t    kMainCtxSize           = 0x000C0000u;
constexpr std::uintptr_t kOffMainCtxMode        = 0x000AC29Cu; // 3 == 靶场态势
constexpr std::uintptr_t kOffMainCtxHealthMode  = 0x000AC590u; // 生命栏 0/1/2/3
constexpr std::uintptr_t kOffMainCtxWeaponMode  = 0x000AC594u; // 武器/弹药/手雷/针 0/1/2/3
constexpr std::uintptr_t kOffMainCtxStaminaMode = 0x000AC5A8u; // 体力条 0/1/2/3

// HudManager / MissionHud 字段偏移
constexpr std::size_t    kHudMgrSize            = 0x002A0000u;
constexpr std::uintptr_t kOffHudBuiltFlag       = 0x0024E334u;
constexpr std::uintptr_t kOffMissionHud         = 0x0024E340u;
constexpr std::uintptr_t kOffSelfPanel          = 0x0024E3A0u; // Slot 0: mission_hud + 0x60
constexpr std::uintptr_t kOffSelfSiblingA       = 0x00253AB8u; // Slot 5: mission_hud + 0x5778
constexpr std::uintptr_t kOffSelfSiblingB       = 0x00256548u; // Slot 6: mission_hud + 0x8208
constexpr std::uintptr_t kOffTeamContainer      = 0x0026D788u; // mission_hud + 0x1F448
constexpr std::uintptr_t kOffTeamSpeaker        = 0x0026D898u; // Slot 1: team_container + 0x110
constexpr std::uintptr_t kOffTeamPanel0         = 0x0026DE28u; // Slot 2: team_container + 0x6A0
constexpr std::uintptr_t kOffTeamPanel1         = 0x002784C8u; // Slot 3: team_container + 0x6A0 + 0xA6A0
constexpr std::uintptr_t kOffTeamPanel2         = 0x00282B68u; // Slot 4: team_container + 0x6A0 + 2*0xA6A0

// Widget 字段偏移
constexpr std::uintptr_t kWidgetOffFlags        = 0x00u;
constexpr std::uintptr_t kWidgetOffLocalOpacity = 0x44u;
constexpr std::uintptr_t kWidgetOffEffOpacity   = 0x54u;
constexpr std::uintptr_t kWidgetOffDirty        = 0xB8u;
constexpr std::uintptr_t kWidgetOffChild        = 0xE0u;
constexpr std::uintptr_t kWidgetOffSibling      = 0xE8u;
constexpr std::uintptr_t kWidgetOffParent       = 0xF0u;
constexpr std::uintptr_t kWidgetOffGuiContext   = 0xF8u;

constexpr std::uint32_t  kFlagRefreshBit        = 0x04u;
constexpr std::uint32_t  kDirtyOpacityBit       = 0x20u;

constexpr std::uintptr_t kSevenCoreNodeOffsets[7] = {
    kOffSelfPanel,    // Slot 0
    kOffTeamSpeaker,  // Slot 1
    kOffTeamPanel0,   // Slot 2
    kOffTeamPanel1,   // Slot 3
    kOffTeamPanel2,   // Slot 4
    kOffSelfSiblingA, // Slot 5
    kOffSelfSiblingB, // Slot 6
};

template <typename T>
inline void WriteRaw(std::uintptr_t addr, const T& val) noexcept {
    std::memcpy(reinterpret_cast<void*>(addr), &val, sizeof(T));
}

template <typename T>
inline T ReadRaw(std::uintptr_t addr) noexcept {
    T v{};
    std::memcpy(&v, reinterpret_cast<const void*>(addr), sizeof(T));
    return v;
}

class VirtualRegion {
public:
    explicit VirtualRegion(std::size_t size_bytes, DWORD protect = PAGE_READWRITE) noexcept
        : size_(size_bytes) {
        ptr_ = ::VirtualAlloc(nullptr, size_bytes, MEM_RESERVE | MEM_COMMIT, protect);
    }
    ~VirtualRegion() {
        if (ptr_ != nullptr) {
            ::VirtualFree(ptr_, 0, MEM_RELEASE);
            ptr_ = nullptr;
        }
    }
    VirtualRegion(const VirtualRegion&) = delete;
    VirtualRegion& operator=(const VirtualRegion&) = delete;

    [[nodiscard]] bool Ok() const noexcept { return ptr_ != nullptr; }
    [[nodiscard]] std::uintptr_t Base() const noexcept { return reinterpret_cast<std::uintptr_t>(ptr_); }
    void Clear() noexcept {
        if (ptr_ != nullptr) {
            std::memset(ptr_, 0, size_);
        }
    }

private:
    void*       ptr_{nullptr};
    std::size_t size_{0u};
};

struct MockHudEnvironment {
    VirtualRegion game_img{kMockGameImageSize};
    VirtualRegion main_ctx{kMainCtxSize};
    VirtualRegion hud_mgr{kHudMgrSize};
    VirtualRegion aux_heap{512u * 1024u};
    VirtualRegion no_access_page{0x2000u, PAGE_NOACCESS};

    std::uintptr_t gui_ctx_addr{0u};
    std::uintptr_t gui_ctx_inner_addr{0u};
    std::uintptr_t good_child_a{0u};
    std::uintptr_t bad_child_node{0u};
    std::uintptr_t good_child_b{0u};
    std::uintptr_t cyclic_chain_base{0u};

    float orig_opacities[7]{1.0f, 0.85f, 0.90f, 0.75f, 1.0f, 0.95f, 0.80f};

    [[nodiscard]] bool Ok() const noexcept {
        return game_img.Ok() && main_ctx.Ok() && hud_mgr.Ok() && aux_heap.Ok() && no_access_page.Ok();
    }

    void InitFakePeHeader() noexcept {
        const std::uintptr_t b = game_img.Base();
        WriteRaw<std::uint16_t>(b + 0x00u, 0x5A4Du);
        WriteRaw<std::int32_t>(b + 0x3Cu, 0x80);
        WriteRaw<std::uint32_t>(b + 0x80u, 0x00004550u);
        WriteRaw<std::uint16_t>(b + 0x84u, 0x8664u);
        WriteRaw<std::uint16_t>(b + 0x86u, 1u);
        WriteRaw<std::uint32_t>(b + 0x88u, kExpectedGameTds);
        WriteRaw<std::uint16_t>(b + 0x94u, 0xF0u);
        WriteRaw<std::uint16_t>(b + 0x98u, 0x020Bu);
        WriteRaw<std::uint32_t>(b + 0x98u + 56u, kMockGameImageSize);
    }

    void InitWidget(
        std::uintptr_t addr,
        std::uint32_t flags,
        float local_op,
        float eff_op,
        std::uintptr_t parent,
        std::uintptr_t ctx,
        std::uintptr_t child = 0u,
        std::uintptr_t sibling = 0u) noexcept {
        WriteRaw<std::uint32_t>(addr + kWidgetOffFlags, flags);
        WriteRaw<float>(addr + kWidgetOffLocalOpacity, local_op);
        WriteRaw<float>(addr + kWidgetOffEffOpacity, eff_op);
        WriteRaw<std::uint32_t>(addr + kWidgetOffDirty, 0u);
        WriteRaw<std::uintptr_t>(addr + kWidgetOffChild, child);
        WriteRaw<std::uintptr_t>(addr + kWidgetOffSibling, sibling);
        WriteRaw<std::uintptr_t>(addr + kWidgetOffParent, parent);
        WriteRaw<std::uintptr_t>(addr + kWidgetOffGuiContext, ctx);
    }

    void ResetValidWorld(
        std::uint32_t health_mode,
        std::uint32_t weapon_mode,
        std::uint32_t stamina_mode,
        std::uint32_t main_ctx_mode = 2u) noexcept {
        game_img.Clear();
        main_ctx.Clear();
        hud_mgr.Clear();
        aux_heap.Clear();
        InitFakePeHeader();

        // 挂载全局指针
        WriteRaw<std::uintptr_t>(game_img.Base() + kRvaMainContextGlobal, main_ctx.Base());
        WriteRaw<std::uintptr_t>(game_img.Base() + kRvaHudManagerGlobal, hud_mgr.Base());

        // MainContext 4 态配置与场景模式
        WriteRaw<std::uint32_t>(main_ctx.Base() + kOffMainCtxMode, main_ctx_mode);
        WriteRaw<std::uint32_t>(main_ctx.Base() + kOffMainCtxHealthMode, health_mode);
        WriteRaw<std::uint32_t>(main_ctx.Base() + kOffMainCtxWeaponMode, weapon_mode);
        WriteRaw<std::uint32_t>(main_ctx.Base() + kOffMainCtxStaminaMode, stamina_mode);

        // 构造存活 GUI Context (ctx + 0x08 -> 可读核心对象)
        gui_ctx_addr       = aux_heap.Base() + 0x100u;
        gui_ctx_inner_addr = aux_heap.Base() + 0x200u;
        WriteRaw<std::uintptr_t>(gui_ctx_addr + 0x08u, gui_ctx_inner_addr);
        WriteRaw<std::uint64_t>(gui_ctx_inner_addr, 0x1122334455667788ULL);

        // MissionHud 已构建标志
        WriteRaw<std::uint8_t>(hud_mgr.Base() + kOffHudBuiltFlag, 1u);

        const std::uintptr_t mgr            = hud_mgr.Base();
        const std::uintptr_t self_parent    = mgr + kOffMissionHud;
        const std::uintptr_t team_container = mgr + kOffTeamContainer;

        // 祖先容器节点（刻意使用 0xE0010000 系列真实引擎高位 flags，验证老误杀守卫已解除）
        InitWidget(self_parent, 0xE0010001u, 1.0f, 1.0f, 0u, gui_ctx_addr);
        InitWidget(team_container, 0xE0010002u, 1.0f, 1.0f, self_parent, gui_ctx_addr);

        // 构造 Slot 0 (self_panel) 的混合好/坏子树：
        //   self_panel -> good_child_a -> bad_child_node (含野指针 child=0xDEAD0000) -> good_child_b
        good_child_a   = aux_heap.Base() + 0x1000u;
        bad_child_node = aux_heap.Base() + 0x1200u;
        good_child_b   = aux_heap.Base() + 0x1400u;

        InitWidget(good_child_a, 0xE0010000u, 1.0f, 1.0f, mgr + kOffSelfPanel, gui_ctx_addr, 0u, bad_child_node);
        // 故意注入坏分支节点：flags==0 且 child 为未映射野指针，但 sibling 仍指向合法 good_child_b
        InitWidget(bad_child_node, 0u, 1.0f, 1.0f, mgr + kOffSelfPanel, 0xDEAD0000ULL, 0xDEAD0000ULL, good_child_b);
        InitWidget(good_child_b, 0x00000003u, 1.0f, 1.0f, mgr + kOffSelfPanel, gui_ctx_addr, 0u, 0u);

        // 7 大核心隐藏节点（刻意覆盖不同真实 flags 与不同初始透明度，且不初始化 +0xB30 验证非阻断！）
        const std::uint32_t core_flags[7] = {
            0xE0010000u, // Slot 0: self_panel (非 kind==1 且含高位/bit16)
            0xE0010008u, // Slot 1: team speaker
            0x80040001u, // Slot 2: team panel 0
            0xC0000001u, // Slot 3: team panel 1
            0x00000009u, // Slot 4: team panel 2
            0xE0010000u, // Slot 5: self sibling A (0x253AB8)
            0x40080001u, // Slot 6: self sibling B (0x256548)
        };
        const std::uintptr_t core_parents[7] = {
            self_parent,
            team_container,
            team_container,
            team_container,
            team_container,
            self_parent,
            self_parent,
        };
        const std::uintptr_t core_children[7] = {
            good_child_a,          // Slot 0 带好/坏混合子树
            0u,
            0u,
            0u,
            0u,
            0xFFFFFFFFFFFF0000ULL, // Slot 5 故意直接挂野指针 child，验证跳过不崩溃且根节点仍成功隐藏！
            0u,
        };

        for (std::size_t i = 0u; i < 7u; ++i) {
            InitWidget(
                mgr + kSevenCoreNodeOffsets[i],
                core_flags[i],
                orig_opacities[i],
                orig_opacities[i],
                core_parents[i],
                gui_ctx_addr,
                core_children[i],
                0u);
        }

        safe_mem::SetMockGameDllBaseForTesting(game_img.Base(), true);
    }

    [[nodiscard]] std::uint32_t HealthMode() const noexcept {
        return ReadRaw<std::uint32_t>(main_ctx.Base() + kOffMainCtxHealthMode);
    }
    [[nodiscard]] std::uint32_t WeaponMode() const noexcept {
        return ReadRaw<std::uint32_t>(main_ctx.Base() + kOffMainCtxWeaponMode);
    }
    [[nodiscard]] std::uint32_t StaminaMode() const noexcept {
        return ReadRaw<std::uint32_t>(main_ctx.Base() + kOffMainCtxStaminaMode);
    }
    [[nodiscard]] float NodeLocalOpacity(std::size_t slot) const noexcept {
        return ReadRaw<float>(hud_mgr.Base() + kSevenCoreNodeOffsets[slot] + kWidgetOffLocalOpacity);
    }
    [[nodiscard]] float NodeEffOpacity(std::size_t slot) const noexcept {
        return ReadRaw<float>(hud_mgr.Base() + kSevenCoreNodeOffsets[slot] + kWidgetOffEffOpacity);
    }
    [[nodiscard]] std::uint32_t NodeDirty(std::size_t slot) const noexcept {
        return ReadRaw<std::uint32_t>(hud_mgr.Base() + kSevenCoreNodeOffsets[slot] + kWidgetOffDirty);
    }
    [[nodiscard]] std::uint32_t NodeFlags(std::size_t slot) const noexcept {
        return ReadRaw<std::uint32_t>(hud_mgr.Base() + kSevenCoreNodeOffsets[slot] + kWidgetOffFlags);
    }
};

WorldHudFrameSnapshot MakeMissionSnapshot(int squad_count, GamePhase phase = GamePhase::InMission) noexcept {
    WorldHudFrameSnapshot snap{};
    snap.frame_seq            = 1u;
    snap.sample_time_ms       = static_cast<std::uint64_t>(::GetTickCount64());
    snap.world_ptr            = 0x10002000ULL;
    snap.mission_time_sec     = 120.0f;
    snap.phase                = phase;
    snap.in_pause_or_mod_menu = false;
    snap.squad_count          = squad_count;
    for (int i = 0; i < squad_count && i < 4; ++i) {
        snap.squad[i].valid           = true;
        snap.squad[i].is_local        = (i == 0);
        snap.squad[i].is_alive        = true;
        snap.squad[i].slot_index      = i;
        snap.squad[i].hp              = 125.0f;
        snap.squad[i].hp_max          = 125.0f;
        snap.squad[i].world_pos_valid = true;
    }
    return snap;
}

Settings MakeFullHideSettings() noexcept {
    Settings cfg{};
    cfg.master.enabled               = true;
    cfg.master.mod_squad             = true;
    cfg.squad.enabled                = true;
    cfg.squad.show_teammates         = true;
    cfg.squad.scale                  = 1.0f;
    cfg.squad.scale_pct              = 100.0f;
    cfg.squad.bg_opacity             = 0.0f;
    cfg.squad.bg_opacity_pct         = 0.0f;
    cfg.squad.text_opacity           = 1.0f;
    cfg.squad.font_opacity_pct       = 100.0f;
    cfg.squad.hide_original_hud      = true;
    cfg.squad.full_hide_original_hud = true;
    return cfg;
}

bool FloatBitsEqual(float a, float b) noexcept {
    return std::bit_cast<std::uint32_t>(a) == std::bit_cast<std::uint32_t>(b);
}

// 用多帧推进确保即使内部存在轮询节流也能完成状态收敛
void PumpTicks(
    VanillaHudHider& hider,
    const WorldHudFrameSnapshot& snap,
    const Settings& cfg,
    int count = 12,
    float dt = 0.05f) noexcept {
    for (int i = 0; i < count; ++i) {
        hider.Tick(snap, cfg, dt);
    }
}

int TestMainContext4StateAnd7Nodes(MockHudEnvironment& env) {
    // 覆盖 0 / 1 / 2 / 3 全部 4 种原版设置枚举
    const std::uint32_t kInitialTuples[4][3] = {
        {0u, 1u, 2u},
        {2u, 0u, 1u},
        {1u, 2u, 0u},
        {3u, 3u, 3u},
    };

    const auto snap = MakeMissionSnapshot(4, GamePhase::InMission);
    const auto cfg  = MakeFullHideSettings();

    for (std::size_t t = 0u; t < 4u; ++t) {
        const std::uint32_t h0 = kInitialTuples[t][0];
        const std::uint32_t w0 = kInitialTuples[t][1];
        const std::uint32_t s0 = kInitialTuples[t][2];
        env.ResetValidWorld(h0, w0, s0);

        VanillaHudHider hider{};
        VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() == 0u, "初始隐藏节点数应为 0");
        VHH_TEST_ASSERT(!hider.IsMainContextOverrideActive(), "初始 MainContext 接管态应为 false");

        PumpTicks(hider, snap, cfg, 4, 0.05f);

        // 校验机制 A：全部 3 项必须写入 3（完全隐藏，绝不可写成 2=仅地图显示）
        VHH_TEST_ASSERT(env.HealthMode() == 3u, "MainContext +0xAC590 必须写入 3 (完全隐藏)");
        VHH_TEST_ASSERT(env.WeaponMode() == 3u, "MainContext +0xAC594 必须写入 3 (完全隐藏)");
        VHH_TEST_ASSERT(env.StaminaMode() == 3u, "MainContext +0xAC5A8 必须写入 3 (完全隐藏)");
        if (h0 != 3u || w0 != 3u || s0 != 3u) {
            VHH_TEST_ASSERT(hider.IsMainContextOverrideActive(), "隐藏生效后 IsMainContextOverrideActive 必须为 true");
        }

        // 校验机制 B：全部 7 大核心节点已被置 0.0f，且脏位/刷新位与祖先刷新位均置位
        VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() >= 7u, "4人满编全隐模式必须隐藏全部 7 大核心节点");
        for (std::size_t i = 0u; i < 7u; ++i) {
            VHH_TEST_ASSERT(env.NodeLocalOpacity(i) == 0.0f, "核心节点 local_opacity (+0x44) 必须置 0.0f");
            VHH_TEST_ASSERT((env.NodeDirty(i) & kDirtyOpacityBit) != 0u, "核心节点脏位 (+0xB8) 必须置 0x20");
            VHH_TEST_ASSERT((env.NodeFlags(i) & kFlagRefreshBit) != 0u, "核心节点 flags (+0x00) 必须置 0x04");
        }

        // 祖先容器刷新位校验
        const std::uint32_t self_parent_flags = ReadRaw<std::uint32_t>(env.hud_mgr.Base() + kOffMissionHud + kWidgetOffFlags);
        const std::uint32_t team_cont_flags   = ReadRaw<std::uint32_t>(env.hud_mgr.Base() + kOffTeamContainer + kWidgetOffFlags);
        VHH_TEST_ASSERT((self_parent_flags & kFlagRefreshBit) != 0u, "self_parent 祖先链必须传播 flags |= 0x04");
        VHH_TEST_ASSERT((team_cont_flags & kFlagRefreshBit) != 0u, "team_container 祖先链必须传播 flags |= 0x04");

        // 好子节点脏位校验（证明坏子节点分支被跳过而未整树回滚！）
        const std::uint32_t child_a_dirty = ReadRaw<std::uint32_t>(env.good_child_a + kWidgetOffDirty);
        VHH_TEST_ASSERT((child_a_dirty & kDirtyOpacityBit) != 0u, "good_child_a 必须成功置脏位，不可因 bad_child_node 整树回滚");

        // 校验 RestoreAll 100% 精准还原原始 4-state 与原始不透明度
        hider.RestoreAll();
        VHH_TEST_ASSERT(env.HealthMode() == h0, "RestoreAll 后 +0xAC590 必须精准还原初值");
        VHH_TEST_ASSERT(env.WeaponMode() == w0, "RestoreAll 后 +0xAC594 必须精准还原初值");
        VHH_TEST_ASSERT(env.StaminaMode() == s0, "RestoreAll 后 +0xAC5A8 必须精准还原初值");
        VHH_TEST_ASSERT(!hider.IsMainContextOverrideActive(), "RestoreAll 后 MainContext 接管态必须归零");
        VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() == 0u, "RestoreAll 后隐藏节点计数必须归零");

        for (std::size_t i = 0u; i < 7u; ++i) {
            VHH_TEST_ASSERT(
                FloatBitsEqual(env.NodeLocalOpacity(i), env.orig_opacities[i]),
                "RestoreAll 后 7 大核心节点必须精确恢复各自原始浮点位值");
        }
    }

    std::printf("[通过 1] MainContext 4-state (0/1/2/3) + MissionHud 7 节点树隐藏与精确还原 PASS\n");
    return 0;
}

int TestCyclicAndOversizedChildTree(MockHudEnvironment& env) {
    env.ResetValidWorld(0u, 1u, 2u);

    // 构造 320 个子节点链并在尾部回指头部构成环路（同时插入 2 个野指针坏节点），验证遍历上限 <=256 绝不死循环不崩溃
    const std::uintptr_t self_panel = env.hud_mgr.Base() + kOffSelfPanel;
    const std::uintptr_t pool       = env.aux_heap.Base() + 0x4000u;
    constexpr std::size_t kNodeStride = 0x120u;
    constexpr std::size_t kChainCount = 320u;

    for (std::size_t i = 0u; i < kChainCount; ++i) {
        const std::uintptr_t cur  = pool + i * kNodeStride;
        const std::uintptr_t next = pool + ((i + 1u) % kChainCount) * kNodeStride; // 尾部回指形成环路
        const std::uintptr_t bad_sub = (i == 5u || i == 17u) ? 0xDEAD0000ULL : 0u;
        env.InitWidget(cur, 0xE0010000u, 1.0f, 1.0f, self_panel, env.gui_ctx_addr, bad_sub, next);
    }
    WriteRaw<std::uintptr_t>(self_panel + kWidgetOffChild, pool);

    VanillaHudHider hider{};
    const auto snap = MakeMissionSnapshot(4, GamePhase::InMission);
    const auto cfg  = MakeFullHideSettings();
    PumpTicks(hider, snap, cfg, 3, 0.05f);

    VHH_TEST_ASSERT(env.NodeLocalOpacity(0) == 0.0f, "含 320 节点环路与坏分支时根节点仍必须隐藏成功");
    VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() >= 7u, "含环路子树时 7 大核心节点均须隐藏成功");

    hider.RestoreAll();
    VHH_TEST_ASSERT(FloatBitsEqual(env.NodeLocalOpacity(0), env.orig_opacities[0]), "环路子树场景 RestoreAll 必须完整还原");

    std::printf("[通过 2] 坏子节点跳过 + 320 节点环路防死循环边界测试 PASS\n");
    return 0;
}

int TestEffectiveOpacityReboundRepress(MockHudEnvironment& env) {
    env.ResetValidWorld(1u, 2u, 0u);

    VanillaHudHider hider{};
    const auto snap = MakeMissionSnapshot(4, GamePhase::InMission);
    const auto cfg  = MakeFullHideSettings();

    PumpTicks(hider, snap, cfg, 3, 0.05f);
    VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() >= 7u, "初始隐藏必须成功");

    // 模拟引擎已完成上一轮隐藏渲染：eff_opacity 变为 0.0f，清除脏位和刷新位
    for (std::size_t i = 0u; i < 7u; ++i) {
        const std::uintptr_t w = env.hud_mgr.Base() + kSevenCoreNodeOffsets[i];
        WriteRaw<float>(w + kWidgetOffEffOpacity, 0.0f);
        WriteRaw<std::uint32_t>(w + kWidgetOffDirty, 0u);
        WriteRaw<std::uint32_t>(w + kWidgetOffFlags, ReadRaw<std::uint32_t>(w + kWidgetOffFlags) & ~kFlagRefreshBit);
    }

    // 场景 A: 引擎因受击/切枪将 Slot 0 (+0x44) 回弹为 1.0f
    const std::uintptr_t slot0 = env.hud_mgr.Base() + kOffSelfPanel;
    WriteRaw<float>(slot0 + kWidgetOffLocalOpacity, 1.0f);
    WriteRaw<float>(slot0 + kWidgetOffEffOpacity, 1.0f);

    PumpTicks(hider, snap, cfg, 8, 0.05f);
    VHH_TEST_ASSERT(env.NodeLocalOpacity(0) == 0.0f, "Slot 0 local_opacity (+0x44) 回弹后必须立即重压回 0.0f");
    VHH_TEST_ASSERT((env.NodeDirty(0) & kDirtyOpacityBit) != 0u, "Slot 0 回弹重压后必须重新置脏位 +0xB8 |= 0x20");

    // 场景 B: local_opacity (+0x44) 仍为 0.0f，但引擎强制让有效透明度 (+0x54) 回弹为 0.85f (> 0.001f)
    const std::uintptr_t slot2 = env.hud_mgr.Base() + kOffTeamPanel0;
    const std::uintptr_t slot5 = env.hud_mgr.Base() + kOffSelfSiblingA;
    WriteRaw<std::uint32_t>(slot2 + kWidgetOffDirty, 0u);
    WriteRaw<std::uint32_t>(slot2 + kWidgetOffFlags, ReadRaw<std::uint32_t>(slot2 + kWidgetOffFlags) & ~kFlagRefreshBit);
    WriteRaw<float>(slot2 + kWidgetOffEffOpacity, 0.85f);

    WriteRaw<std::uint32_t>(slot5 + kWidgetOffDirty, 0u);
    WriteRaw<std::uint32_t>(slot5 + kWidgetOffFlags, ReadRaw<std::uint32_t>(slot5 + kWidgetOffFlags) & ~kFlagRefreshBit);
    WriteRaw<float>(slot5 + kWidgetOffEffOpacity, 0.42f);

    // 同时检验 MainContext 若被游戏外部改回 1，下一跳也能稳健重压回 3 且不破坏初始备份值 (1, 2, 0)
    WriteRaw<std::uint32_t>(env.main_ctx.Base() + kOffMainCtxWeaponMode, 1u);

    // 冷却期内仅调用单跳 Tick(0.016f) 即必须立刻重压（无需等待 0.15s 冷却）
    hider.Tick(snap, cfg, 0.016f);
    VHH_TEST_ASSERT(env.NodeLocalOpacity(2) == 0.0f, "单跳重压后 Slot 2 +0x44 必须维持 0.0f");
    VHH_TEST_ASSERT((env.NodeDirty(2) & kDirtyOpacityBit) != 0u, "单跳重压后 Slot 2 +0x54 回弹必须立刻触发脏位 0x20");
    VHH_TEST_ASSERT((env.NodeFlags(2) & kFlagRefreshBit) != 0u, "单跳重压后 Slot 2 +0x54 回弹必须立刻触发刷新位 0x04");
    VHH_TEST_ASSERT((env.NodeDirty(5) & kDirtyOpacityBit) != 0u, "单跳重压后 Slot 5 +0x54 回弹必须立刻触发脏位 0x20");
    VHH_TEST_ASSERT(env.WeaponMode() == 3u, "单跳重压后 MainContext +0xAC594 必须立刻压回 3");

    PumpTicks(hider, snap, cfg, 4, 0.05f);
    VHH_TEST_ASSERT(env.NodeLocalOpacity(2) == 0.0f && env.WeaponMode() == 3u,
                    "多帧稳态推进后重压状态必须持续保持");

    // 还原时仍应精准恢复最初备份值 (1, 2, 0) 与原始透明度！
    hider.RestoreAll();
    VHH_TEST_ASSERT(env.HealthMode() == 1u && env.WeaponMode() == 2u && env.StaminaMode() == 0u,
                    "多次回弹重压后 RestoreAll 仍须精确还原最初备份值 (1, 2, 0)");
    for (std::size_t i = 0u; i < 7u; ++i) {
        VHH_TEST_ASSERT(FloatBitsEqual(env.NodeLocalOpacity(i), env.orig_opacities[i]),
                        "回弹重压后 RestoreAll 必须恢复最初备份的 local_opacity");
    }

    std::printf("[通过 3] +0x44 / +0x54 有效透明度回弹重压与初始备份无损保持 PASS\n");
    return 0;
}

int TestLifecycleTransitionsAndFiringRange(MockHudEnvironment& env) {
    env.ResetValidWorld(0u, 2u, 1u);

    auto snap = MakeMissionSnapshot(4, GamePhase::InMission);
    auto cfg  = MakeFullHideSettings();

    // 使用作用域测试析构卸载自动还原
    {
        VanillaHudHider hider{};
        PumpTicks(hider, snap, cfg, 4, 0.05f);
        VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() >= 7u && hider.IsMainContextOverrideActive(),
                        "进入实战必须生效隐藏");

        // 1) 打开 ESC / 宿主叠加层菜单：必须 100% 还原，避免菜单下原版设置残留
        snap.in_pause_or_mod_menu = true;
        PumpTicks(hider, snap, cfg, 3, 0.05f);
        VHH_TEST_ASSERT(env.HealthMode() == 0u && env.WeaponMode() == 2u && env.StaminaMode() == 1u,
                        "打开 ESC/ModMenu 时必须立即还原 MainContext 3 项设置");
        VHH_TEST_ASSERT(!hider.IsMainContextOverrideActive(), "暂停菜单下 IsMainContextOverrideActive 必须为 false");
        VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() == 0u, "暂停菜单下隐藏节点必须全部还原");
        for (std::size_t i = 0u; i < 7u; ++i) {
            VHH_TEST_ASSERT(FloatBitsEqual(env.NodeLocalOpacity(i), env.orig_opacities[i]),
                            "暂停菜单下 7 大节点不透明度必须全部还原");
        }

        // 2) 关闭菜单回到实战：自动重新隐藏
        snap.in_pause_or_mod_menu = false;
        PumpTicks(hider, snap, cfg, 4, 0.05f);
        VHH_TEST_ASSERT(env.HealthMode() == 3u && env.WeaponMode() == 3u && env.StaminaMode() == 3u,
                        "关闭菜单返回实战必须自动重新隐藏 MainContext");
        VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() >= 7u, "关闭菜单返回实战必须重新隐藏 7 大节点");

        // 3) 切回舰桥 ShipBridge：必须 100% 还原
        snap.phase = GamePhase::ShipBridge;
        PumpTicks(hider, snap, cfg, 3, 0.05f);
        VHH_TEST_ASSERT(env.HealthMode() == 0u && env.WeaponMode() == 2u && env.StaminaMode() == 1u,
                        "切回 ShipBridge 时必须 100% 还原 MainContext");
        VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() == 0u && !hider.IsMainContextOverrideActive(),
                        "ShipBridge 必须清空全部隐藏态");
        for (std::size_t i = 0u; i < 7u; ++i) {
            VHH_TEST_ASSERT(FloatBitsEqual(env.NodeLocalOpacity(i), env.orig_opacities[i]),
                            "ShipBridge 下 7 大节点不透明度必须 100% 还原");
        }

        // 4) 切入 Loading 加载态：保持还原不误触
        snap.phase = GamePhase::Loading;
        PumpTicks(hider, snap, cfg, 3, 0.05f);
        VHH_TEST_ASSERT(env.HealthMode() == 0u && env.WeaponMode() == 2u && env.StaminaMode() == 1u,
                        "Loading 阶段绝不可写入 MainContext 隐藏态");
        VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() == 0u, "Loading 阶段隐藏节点数必须为 0");

        // 5) 靶场态势 (MainContext+0xAC29C == 3, 单人 InMission)：同样干净生效！
        WriteRaw<std::uint32_t>(env.main_ctx.Base() + kOffMainCtxMode, 3u);
        auto range_snap = MakeMissionSnapshot(1, GamePhase::InMission);
        PumpTicks(hider, range_snap, cfg, 4, 0.05f);
        VHH_TEST_ASSERT(env.HealthMode() == 3u && env.WeaponMode() == 3u && env.StaminaMode() == 3u,
                        "靶场态势下 MainContext 隐藏必须正常生效");
        VHH_TEST_ASSERT(env.NodeLocalOpacity(0) == 0.0f &&
                        env.NodeLocalOpacity(5) == 0.0f &&
                        env.NodeLocalOpacity(6) == 0.0f,
                        "靶场态势下单人本人 3 大核心节点必须正常隐藏");

        // 6) 模式切换：全隐 -> 部分隐藏（验证精确恢复武器栏+保持生命/体力/兄弟节点隐藏） -> 关闭隐藏 -> 全隐
        cfg.squad.full_hide_original_hud = false;
        cfg.squad.hide_original_hud      = true;
        PumpTicks(hider, range_snap, cfg, 4, 0.05f);
        VHH_TEST_ASSERT(env.HealthMode() == 3u && env.StaminaMode() == 3u && env.WeaponMode() == 2u,
                        "部分隐藏态必须隐藏生命/体力(=3)并立即还原武器栏为初值(=2)");
        VHH_TEST_ASSERT(hider.IsMainContextOverrideActive(), "部分隐藏态 IsMainContextOverrideActive 必须为 true");
        VHH_TEST_ASSERT(FloatBitsEqual(env.NodeLocalOpacity(0), env.orig_opacities[0]),
                        "部分隐藏态必须恢复 Slot 0 (武器/本人主框) 原始不透明度");
        VHH_TEST_ASSERT(env.NodeLocalOpacity(5) == 0.0f && env.NodeLocalOpacity(6) == 0.0f,
                        "部分隐藏态必须继续隐藏 Slot 5/6 下栏组件");

        cfg.squad.hide_original_hud      = false;
        PumpTicks(hider, range_snap, cfg, 3, 0.05f);
        VHH_TEST_ASSERT(env.HealthMode() == 0u && env.WeaponMode() == 2u && env.StaminaMode() == 1u,
                        "关闭隐藏开关后 MainContext 必须 100% 还原");
        VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() == 0u && !hider.IsMainContextOverrideActive(),
                        "关闭隐藏开关后所有节点必须还原");

        // 6B) 统一靶场门控校验：即使 phase==ShipBridge，当 MainContext+0xAC29C==3 && *(0x02E381E0)+0x28!=0 && *(0x02E287D0)+0x44>55.0f 时仍应隐藏，cam_z 降至 10.0f 后立即 100% 恢复
        {
            constexpr std::uint32_t kRvaProjSys = 0x02E381E0u;
            constexpr std::uint32_t kRvaCamMgr  = 0x02E287D0u;
            const std::uintptr_t fake_proj = env.aux_heap.Base() + 0x2000u;
            const std::uintptr_t fake_cam  = env.aux_heap.Base() + 0x2200u;
            WriteRaw<std::uint32_t>(fake_proj + 0x28u, 1u);
            WriteRaw<float>(fake_cam + 0x44u, 72.0f);
            WriteRaw<std::uintptr_t>(env.game_img.Base() + kRvaProjSys, fake_proj);
            WriteRaw<std::uintptr_t>(env.game_img.Base() + kRvaCamMgr, fake_cam);

            cfg.squad.hide_original_hud      = true;
            cfg.squad.full_hide_original_hud = true;
            auto ship_range_snap = MakeMissionSnapshot(1, GamePhase::ShipBridge);
            PumpTicks(hider, ship_range_snap, cfg, 4, 0.05f);
            VHH_TEST_ASSERT(env.HealthMode() == 3u && env.WeaponMode() == 3u && env.StaminaMode() == 3u,
                            "ShipBridge 下满足统一靶场门控时 MainContext 隐藏必须生效");
            VHH_TEST_ASSERT(env.NodeLocalOpacity(0) == 0.0f && env.NodeLocalOpacity(5) == 0.0f && env.NodeLocalOpacity(6) == 0.0f,
                            "ShipBridge 下满足统一靶场门控时本人核心节点必须隐藏");

            // cam_z 降至 10.0f（离开靶场返回主舰桥）-> 立即 100% 恢复
            WriteRaw<float>(fake_cam + 0x44u, 10.0f);
            PumpTicks(hider, ship_range_snap, cfg, 3, 0.05f);
            VHH_TEST_ASSERT(env.HealthMode() == 0u && env.WeaponMode() == 2u && env.StaminaMode() == 1u,
                            "离开靶场 (cam_z=10.0f) 后 MainContext 必须 100% 还原");
            VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() == 0u && !hider.IsMainContextOverrideActive(),
                            "离开靶场后隐藏状态必须彻底清空");

            WriteRaw<std::uintptr_t>(env.game_img.Base() + kRvaProjSys, 0u);
            WriteRaw<std::uintptr_t>(env.game_img.Base() + kRvaCamMgr, 0u);
        }

        // 7) 模拟热重载链路：激活隐藏 -> OnHotReloadSave 调用 RestoreAll -> 新实例接管 -> 析构卸载自动还原
        cfg.squad.hide_original_hud      = true;
        cfg.squad.full_hide_original_hud = true;
        snap.phase                       = GamePhase::InMission;
        PumpTicks(hider, snap, cfg, 4, 0.05f);
        VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() >= 7u, "热重载前隐藏必须生效");

        hider.RestoreAll();
        hider.Reset();
        VHH_TEST_ASSERT(env.HealthMode() == 0u && env.WeaponMode() == 2u && env.StaminaMode() == 1u,
                        "热重载 RestoreAll+Reset 后 MainContext 必须 100% 还原");
        for (std::size_t i = 0u; i < 7u; ++i) {
            VHH_TEST_ASSERT(FloatBitsEqual(env.NodeLocalOpacity(i), env.orig_opacities[i]),
                            "热重载 RestoreAll 后 7 大节点不透明度必须 100% 还原");
        }

        // 热重载后重新激活，随后离开作用域触发 ~VanillaHudHider() 卸载还原
        PumpTicks(hider, snap, cfg, 4, 0.05f);
        VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() >= 7u, "热重载后新周期隐藏必须再次生效");
    }

    // 析构卸载后验证 100% 还原
    VHH_TEST_ASSERT(env.HealthMode() == 0u && env.WeaponMode() == 2u && env.StaminaMode() == 1u,
                    "~VanillaHudHider 析构卸载后 MainContext 必须 100% 还原");
    for (std::size_t i = 0u; i < 7u; ++i) {
        VHH_TEST_ASSERT(FloatBitsEqual(env.NodeLocalOpacity(i), env.orig_opacities[i]),
                        "~VanillaHudHider 析构卸载后 7 大节点不透明度必须 100% 还原");
    }

    std::printf("[通过 4] ESC菜单/ShipBridge/Loading/靶场/热重载/析构卸载 100%% 还原 PASS\n");
    return 0;
}

int TestWildPointersAndFaultTolerance(MockHudEnvironment& env) {
    const auto snap = MakeMissionSnapshot(4, GamePhase::InMission);
    const auto cfg  = MakeFullHideSettings();

    // 1) 未通过引擎构建版本锁时绝不解引用
    safe_mem::SetMockGameDllBaseForTesting(0u, false);
    {
        VanillaHudHider hider{};
        PumpTicks(hider, snap, cfg, 3, 0.05f);
        VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() == 0u && !hider.IsMainContextOverrideActive(),
                        "版本锁未通过时必须零写入");
    }

    // 2) 野指针与未映射/不可访问页 (0x0, 0xDEAD0000, 0xFFFFFFFFFFFFFFFF, PAGE_NOACCESS)
    env.ResetValidWorld(0u, 1u, 2u);
    const std::uintptr_t hostile_ptrs[4] = {
        0u,
        0xDEAD0000ULL,
        0xFFFFFFFFFFFFFFFFULL,
        env.no_access_page.Base(),
    };

    for (std::uintptr_t bad_ptr : hostile_ptrs) {
        WriteRaw<std::uintptr_t>(env.game_img.Base() + kRvaMainContextGlobal, bad_ptr);
        WriteRaw<std::uintptr_t>(env.game_img.Base() + kRvaHudManagerGlobal, bad_ptr);
        VanillaHudHider hider{};
        hider.Tick(snap, cfg, 0.016f);
        hider.Tick(snap, cfg, std::numeric_limits<float>::quiet_NaN());
        hider.Tick(snap, cfg, std::numeric_limits<float>::infinity());
        hider.Tick(snap, cfg, -1.0f);
        hider.RestoreAll();
        VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() == 0u && !hider.IsMainContextOverrideActive(),
                        "野指针场景下绝不可崩溃且隐藏计数为 0");
    }

    // 3) built_flag == 0 时不触碰 MissionHud 节点
    env.ResetValidWorld(0u, 1u, 2u);
    WriteRaw<std::uint8_t>(env.hud_mgr.Base() + kOffHudBuiltFlag, 0u);
    {
        VanillaHudHider hider{};
        PumpTicks(hider, snap, cfg, 3, 0.05f);
        VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() == 0u, "built_flag==0 时不可隐藏 MissionHud 节点");
        for (std::size_t i = 0u; i < 7u; ++i) {
            VHH_TEST_ASSERT(FloatBitsEqual(env.NodeLocalOpacity(i), env.orig_opacities[i]),
                            "built_flag==0 时节点透明度必须保持不动");
        }
        hider.RestoreAll();
    }

    // 4) 隐藏中途 GUI Context 悬空脱绑（模拟切图销毁）：Tick 与 RestoreAll 均零崩溃并安全释放跟踪
    env.ResetValidWorld(0u, 1u, 2u);
    {
        VanillaHudHider hider{};
        PumpTicks(hider, snap, cfg, 3, 0.05f);
        VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() >= 7u, "前置隐藏应成功");

        // 破坏 gui_ctx + 0x08 使其指向不可访问保护页
        WriteRaw<std::uintptr_t>(env.gui_ctx_addr + 0x08u, env.no_access_page.Base());
        PumpTicks(hider, snap, cfg, 3, 0.05f);
        hider.RestoreAll();
        VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() == 0u, "悬空 Context 清理后隐藏计数必须归零");
    }

    // 5) safe_mem 写与原子接口非法/只读/未对齐/保护页零崩溃全覆盖校验
    const std::uint32_t dummy_val = 0x12345678u;
    VHH_TEST_ASSERT(!safe_mem::SafeWriteMemory(nullptr, &dummy_val, sizeof(dummy_val)), "写 nullptr 必须返回 false");
    VHH_TEST_ASSERT(!safe_mem::SafeWriteMemory(reinterpret_cast<void*>(0xDEADULL), &dummy_val, sizeof(dummy_val)),
                    "写 0xDEAD 必须返回 false");
    VHH_TEST_ASSERT(!safe_mem::SafeWriteMemory(reinterpret_cast<void*>(0xFFFFFFFFFFFFFFFFULL), &dummy_val, sizeof(dummy_val)),
                    "写 0xFFFFFFFFFFFFFFFF 必须返回 false");
    VHH_TEST_ASSERT(!safe_mem::SafeWriteMemory(reinterpret_cast<void*>(env.no_access_page.Base()), &dummy_val, sizeof(dummy_val)),
                    "写 PAGE_NOACCESS 必须返回 false");

    VirtualRegion ro_page{0x1000u, PAGE_READWRITE};
    VHH_TEST_ASSERT(ro_page.Ok(), "分配只读测试页");
    WriteRaw<std::uint32_t>(ro_page.Base(), 0xCAFEBABEu);
    DWORD old_prot = 0u;
    VHH_TEST_ASSERT(::VirtualProtect(reinterpret_cast<LPVOID>(ro_page.Base()), 0x1000u, PAGE_READONLY, &old_prot) != FALSE,
                    "设置 PAGE_READONLY");

    VirtualRegion rw_page{0x1000u, PAGE_READWRITE};
    VHH_TEST_ASSERT(rw_page.Ok(), "分配可读写测试页");
    WriteRaw<std::uint32_t>(rw_page.Base(), 0x00000010u);

    std::uint32_t prev_u32 = 0u;
    // 非法/只读/保护/未对齐地址必须全部安全返回 false 且不篡改只读页
    const std::uintptr_t bad_write_addrs[5] = {
        0u,
        0xDEADULL,
        env.no_access_page.Base(),
        ro_page.Base(),
        rw_page.Base() + 1u, // 未 4B 对齐（仅原子接口拒绝）
    };
    for (std::size_t idx = 0u; idx < 4u; ++idx) {
        VHH_TEST_ASSERT(!safe_mem::SafeWriteU32(bad_write_addrs[idx], 0x11223344u), "SafeWriteU32 非法/只读地址必须返回 false");
        VHH_TEST_ASSERT(!safe_mem::SafeWriteF32(bad_write_addrs[idx], 0.5f), "SafeWriteF32 非法/只读地址必须返回 false");
        VHH_TEST_ASSERT(!safe_mem::SafeAtomicOrU32(bad_write_addrs[idx], 0x20u, prev_u32), "SafeAtomicOrU32 非法/只读地址必须返回 false");
        VHH_TEST_ASSERT(!safe_mem::SafeAtomicExchangeU32(bad_write_addrs[idx], 0x0u, prev_u32), "SafeAtomicExchangeU32 非法/只读地址必须返回 false");
    }
    VHH_TEST_ASSERT(!safe_mem::SafeAtomicOrU32(bad_write_addrs[4], 0x20u, prev_u32), "SafeAtomicOrU32 未对齐地址必须返回 false");
    VHH_TEST_ASSERT(!safe_mem::SafeAtomicExchangeU32(bad_write_addrs[4], 0x0u, prev_u32), "SafeAtomicExchangeU32 未对齐地址必须返回 false");
    VHH_TEST_ASSERT(ReadRaw<std::uint32_t>(ro_page.Base()) == 0xCAFEBABEu, "只读页原值绝不可被篡改");

    // 合法可读写地址写与原子操作往返校验
    VHH_TEST_ASSERT(safe_mem::SafeAtomicOrU32(rw_page.Base(), 0x20u, prev_u32) && prev_u32 == 0x10u &&
                    ReadRaw<std::uint32_t>(rw_page.Base()) == 0x30u, "SafeAtomicOrU32 合法页原子置位校验");
    VHH_TEST_ASSERT(safe_mem::SafeAtomicExchangeU32(rw_page.Base(), 0x55u, prev_u32) && prev_u32 == 0x30u &&
                    ReadRaw<std::uint32_t>(rw_page.Base()) == 0x55u, "SafeAtomicExchangeU32 合法页原子交换校验");
    VHH_TEST_ASSERT(safe_mem::SafeWriteF32(rw_page.Base() + 4u, 0.75f) &&
                    FloatBitsEqual(ReadRaw<float>(rw_page.Base() + 4u), 0.75f), "SafeWriteF32 合法页写入校验");
    VHH_TEST_ASSERT(!safe_mem::IsMemoryGuardBound(), "离线单元测试环境 IsMemoryGuardBound 应安全返回 false");
    // P1-2: 校验 ShutdownMemoryGuard 幂等无崩溃
    safe_mem::ShutdownMemoryGuard();
    safe_mem::ShutdownMemoryGuard();

    safe_mem::SetMockGameDllBaseForTesting(0u, false);
    std::printf("[通过 5] 野指针 / PAGE_NOACCESS / 悬空 GUI Context / NaN dt / ShutdownMemoryGuard 零崩溃测试 PASS\n");
    return 0;
}

// P1-3: 瞬时写回失败（PAGE_READONLY）必须保留备份并在恢复可写后下一跳成功 100% 还原，绝不可永久丢失备份
int TestTransientRestoreFailureRetentionAndRetry(MockHudEnvironment& env) {
    env.ResetValidWorld(0u, 2u, 1u);

    auto snap = MakeMissionSnapshot(4, GamePhase::InMission);
    const auto cfg = MakeFullHideSettings();

    VanillaHudHider hider{};
    PumpTicks(hider, snap, cfg, 4, 0.05f);
    VHH_TEST_ASSERT(env.HealthMode() == 3u && env.WeaponMode() == 3u && env.StaminaMode() == 3u,
                    "P1-3 前置隐藏 MainContext 应生效");
    VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() >= 7u && hider.IsMainContextOverrideActive(),
                    "P1-3 前置隐藏 7 节点与 MainContext 接管态应生效");

    // 临时将 MainContext 所在页与 Slot 0 (self_panel) 所在页置为 PAGE_READONLY，模拟瞬时写回失败（指针仍有效可读）
    DWORD old_mc_prot = 0u;
    DWORD old_wd_prot = 0u;
    void* mc_page = reinterpret_cast<void*>((env.main_ctx.Base() + kOffMainCtxHealthMode) & ~std::uintptr_t{0xFFFu});
    void* wd_page = reinterpret_cast<void*>((env.hud_mgr.Base() + kOffSelfPanel) & ~std::uintptr_t{0xFFFu});
    VHH_TEST_ASSERT(::VirtualProtect(mc_page, 0x1000u, PAGE_READONLY, &old_mc_prot) != FALSE, "锁定 MainContext 页为只读");
    VHH_TEST_ASSERT(::VirtualProtect(wd_page, 0x1000u, PAGE_READONLY, &old_wd_prot) != FALSE, "锁定 SelfPanel 页为只读");

    // 切回舰桥触发恢复：连续 6 帧 (> 旧版 3 次放弃阈值) 页面暂不可写但指针可读，写回失败时备份绝不可被丢弃！
    snap.phase = GamePhase::ShipBridge;
    PumpTicks(hider, snap, cfg, 6, 0.05f);
    VHH_TEST_ASSERT(env.HealthMode() == 3u && env.WeaponMode() == 3u && env.StaminaMode() == 3u,
                    "只读页期间 MainContext 保持未写回状态");
    VHH_TEST_ASSERT(hider.IsMainContextOverrideActive(),
                    "P1-3 / Aud-B #6 连续 >=6 次瞬时写回失败后必须继续保留 MainContext 备份，绝不可在 3 次后丢弃！");
    VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() >= 1u,
                    "P1-3 / Aud-B #6 连续 >=6 次瞬时写回失败后必须继续保留未恢复的 Widget 备份条目！");

    // 解除只读保护，模拟瞬时故障恢复
    DWORD dummy_prot = 0u;
    VHH_TEST_ASSERT(::VirtualProtect(mc_page, 0x1000u, old_mc_prot, &dummy_prot) != FALSE, "恢复 MainContext 页可写");
    VHH_TEST_ASSERT(::VirtualProtect(wd_page, 0x1000u, old_wd_prot, &dummy_prot) != FALSE, "恢复 SelfPanel 页可写");

    // 下一跳在 ShipBridge 下继续 Tick，应自动重试并 100% 精准恢复原值后清空备份！
    PumpTicks(hider, snap, cfg, 3, 0.05f);
    VHH_TEST_ASSERT(env.HealthMode() == 0u && env.WeaponMode() == 2u && env.StaminaMode() == 1u,
                    "P1-3 恢复可写后重试必须 100% 精准还原 MainContext 初值 (0, 2, 1)");
    VHH_TEST_ASSERT(FloatBitsEqual(env.NodeLocalOpacity(0), env.orig_opacities[0]),
                    "P1-3 恢复可写后重试必须 100% 精准还原 SelfPanel 原始不透明度");
    VHH_TEST_ASSERT(!hider.IsMainContextOverrideActive() && hider.GetHiddenWidgetCount() == 0u,
                    "P1-3 重试恢复成功后备份表与隐藏计数必须彻底清零");

    std::printf("[通过 6] P1-3 瞬时恢复写失败保留备份与恢复可写后自动重试 100%% 还原 PASS\n");
    return 0;
}

template <typename HiderT>
void PumpTicksWithFeedback(
    HiderT& hider,
    const WorldHudFrameSnapshot& snap,
    const Settings& cfg,
    const SquadHudDrawFeedback& fb,
    int count = 6,
    float dt = 0.05f) noexcept {
    static_assert(
        requires { hider.Tick(snap, cfg, dt, fb); },
        "VanillaHudHider 必须提供 4 参数 Tick(snap, cfg, dt, draw_feedback) 重载");
    for (int i = 0; i < count; ++i) {
        hider.Tick(snap, cfg, dt, fb);
    }
}

// Bug #1 & 00 专项回归：
//   1. 原版透明度 0.02f / 0.0f / 0.04f (<= 0.05f) 的节点被隐藏再恢复后必须原样还原为 0.02f / 0.0f / 0.04f（绝不能改写成 1.0f）
//   2. SquadHudDrawFeedback.local_card_drawn == false、teammate_cards_drawn == false、反馈超时 (>600ms) 或 world_ptr 不匹配时自动恢复原版 HUD
int TestBug1DrawFeedbackAndLowOpacityRestore(MockHudEnvironment& env) {
    env.ResetValidWorld(0u, 2u, 1u);

    // 将 Slot 0 原始透明度设为 0.02f，Slot 2 设为 0.04f，Slot 5 设为 0.0f，检验 [0.0f, 0.05f] 低透明度无损备份还原
    const float kSavedOrig0 = env.orig_opacities[0];
    const float kSavedOrig2 = env.orig_opacities[2];
    const float kSavedOrig5 = env.orig_opacities[5];
    env.orig_opacities[0] = 0.02f;
    env.orig_opacities[2] = 0.04f;
    env.orig_opacities[5] = 0.0f;
    WriteRaw<float>(env.hud_mgr.Base() + kSevenCoreNodeOffsets[0] + kWidgetOffLocalOpacity, 0.02f);
    WriteRaw<float>(env.hud_mgr.Base() + kSevenCoreNodeOffsets[0] + kWidgetOffEffOpacity,   0.02f);
    WriteRaw<float>(env.hud_mgr.Base() + kSevenCoreNodeOffsets[2] + kWidgetOffLocalOpacity, 0.04f);
    WriteRaw<float>(env.hud_mgr.Base() + kSevenCoreNodeOffsets[2] + kWidgetOffEffOpacity,   0.04f);
    WriteRaw<float>(env.hud_mgr.Base() + kSevenCoreNodeOffsets[5] + kWidgetOffLocalOpacity, 0.0f);
    WriteRaw<float>(env.hud_mgr.Base() + kSevenCoreNodeOffsets[5] + kWidgetOffEffOpacity,   0.0f);

    const std::uint64_t now_ms = static_cast<std::uint64_t>(::GetTickCount64());
    auto snap = MakeMissionSnapshot(4, GamePhase::InMission);
    snap.world_ptr      = 0x77889900ULL;
    snap.sample_time_ms = now_ms;
    const auto cfg      = MakeFullHideSettings();

    SquadHudDrawFeedback fb{};
    fb.world_ptr            = snap.world_ptr;
    fb.draw_time_ms         = now_ms;
    fb.frame_seq            = snap.frame_seq;
    fb.local_card_drawn     = true;
    fb.teammate_cards_drawn = true;

    VanillaHudHider hider{};

    // (1) 正常新鲜反馈：全部隐藏
    PumpTicksWithFeedback(hider, snap, cfg, fb, 4, 0.05f);
    VHH_TEST_ASSERT(env.HealthMode() == 3u && env.WeaponMode() == 3u && env.StaminaMode() == 3u,
                    "Bug#1 新鲜有效反馈下 MainContext 4 态必须写入 3");
    VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() >= 7u,
                    "Bug#1 新鲜有效反馈下 7 大核心节点（含 0.02f/0.0f 节点）必须全部接管隐藏");
    for (std::size_t i = 0u; i < 7u; ++i) {
        VHH_TEST_ASSERT(env.NodeLocalOpacity(i) == 0.0f, "Bug#1 隐藏期间节点透明度必须为 0.0f");
    }

    // (2) local_card_drawn == false（同时 teammate_cards_drawn == false）：必须立刻自动恢复原版 HUD，且 0.02f 节点原样还原为 0.02f！
    SquadHudDrawFeedback fb_no_draw = fb;
    fb_no_draw.local_card_drawn     = false;
    fb_no_draw.teammate_cards_drawn = false;
    PumpTicksWithFeedback(hider, snap, cfg, fb_no_draw, 3, 0.05f);
    VHH_TEST_ASSERT(env.HealthMode() == 0u && env.WeaponMode() == 2u && env.StaminaMode() == 1u,
                    "Bug#1 local_card_drawn==false 时必须自动恢复 MainContext 初值 (0, 2, 1)");
    VHH_TEST_ASSERT(!hider.IsMainContextOverrideActive() && hider.GetHiddenWidgetCount() == 0u,
                    "Bug#1 local_card_drawn==false 时必须清空全部隐藏状态");
    VHH_TEST_ASSERT(FloatBitsEqual(env.NodeLocalOpacity(0), 0.02f),
                    "00修复：原版透明度 0.02f 的节点恢复后必须原样还原为 0.02f（绝不可变成 1.0f）");
    VHH_TEST_ASSERT(FloatBitsEqual(env.NodeLocalOpacity(2), 0.04f),
                    "00修复：原版透明度 0.04f 的节点恢复后必须原样还原为 0.04f（绝不可变成 1.0f）");
    VHH_TEST_ASSERT(FloatBitsEqual(env.NodeLocalOpacity(5), 0.0f),
                    "00修复：原版透明度 0.0f 的节点恢复后必须原样还原为 0.0f（绝不可变成 1.0f）");

    // (3) 重新隐藏后测试 teammate_cards_drawn == false（仅本机卡画出，队友卡未画出）：队友节点 Slots 1..4 必须恢复，本机节点保持隐藏
    PumpTicksWithFeedback(hider, snap, cfg, fb, 4, 0.05f);
    VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() >= 7u, "Bug#1 重新隐藏 7 节点应成功");
    SquadHudDrawFeedback fb_local_only = fb;
    fb_local_only.local_card_drawn     = true;
    fb_local_only.teammate_cards_drawn = false;
    PumpTicksWithFeedback(hider, snap, cfg, fb_local_only, 3, 0.05f);
    VHH_TEST_ASSERT(env.NodeLocalOpacity(0) == 0.0f && env.NodeLocalOpacity(5) == 0.0f && env.NodeLocalOpacity(6) == 0.0f,
                    "Bug#1 local_card_drawn==true 时本机 Slot 0/5/6 仍保持隐藏");
    for (std::size_t slot = 1u; slot <= 4u; ++slot) {
        VHH_TEST_ASSERT(FloatBitsEqual(env.NodeLocalOpacity(slot), env.orig_opacities[slot]),
                        "Bug#1 4人小队 teammate_cards_drawn==false 时队友节点 Slots 1..4 必须自动恢复原始透明度");
    }

    // (4) 重新全量隐藏后测试反馈超时 (> 600ms)：必须自动恢复全部原版 HUD
    const std::uint64_t now_ms2 = static_cast<std::uint64_t>(::GetTickCount64());
    snap.sample_time_ms = now_ms2;
    fb.draw_time_ms     = now_ms2;
    PumpTicksWithFeedback(hider, snap, cfg, fb, 4, 0.05f);
    VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() >= 7u, "Bug#1 超时测试前重新隐藏 7 节点应成功");

    SquadHudDrawFeedback fb_stale = fb;
    fb_stale.draw_time_ms = (now_ms2 > 2000ULL) ? (now_ms2 - 1500ULL) : 1ULL; // > 600ms 超时
    PumpTicksWithFeedback(hider, snap, cfg, fb_stale, 3, 0.05f);
    VHH_TEST_ASSERT(env.HealthMode() == 0u && env.WeaponMode() == 2u && env.StaminaMode() == 1u,
                    "Bug#1 反馈超时 (>600ms) 时必须自动恢复 MainContext");
    VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() == 0u && !hider.IsMainContextOverrideActive(),
                    "Bug#1 反馈超时 (>600ms) 时隐藏节点计数必须归零");
    VHH_TEST_ASSERT(FloatBitsEqual(env.NodeLocalOpacity(0), 0.02f),
                    "Bug#1 反馈超时恢复后 0.02f 节点必须精准还原为 0.02f");

    // (5) 重新全量隐藏后测试 world_ptr 不匹配：必须立即自动恢复原版 HUD
    const std::uint64_t now_ms3 = static_cast<std::uint64_t>(::GetTickCount64());
    snap.sample_time_ms = now_ms3;
    fb.draw_time_ms     = now_ms3;
    PumpTicksWithFeedback(hider, snap, cfg, fb, 4, 0.05f);
    VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() >= 7u, "Bug#1 world_ptr 测试前重新隐藏 7 节点应成功");

    SquadHudDrawFeedback fb_wrong_world = fb;
    fb_wrong_world.world_ptr = snap.world_ptr ^ 0xABCD0000ULL;
    PumpTicksWithFeedback(hider, snap, cfg, fb_wrong_world, 3, 0.05f);
    VHH_TEST_ASSERT(env.HealthMode() == 0u && env.WeaponMode() == 2u && env.StaminaMode() == 1u,
                    "Bug#1 world_ptr 不匹配时必须自动恢复 MainContext");
    VHH_TEST_ASSERT(hider.GetHiddenWidgetCount() == 0u && !hider.IsMainContextOverrideActive(),
                    "Bug#1 world_ptr 不匹配时必须恢复全部 MissionHud 节点");
    VHH_TEST_ASSERT(FloatBitsEqual(env.NodeLocalOpacity(0), 0.02f),
                    "Bug#1 world_ptr 不匹配恢复后 0.02f 节点必须精准还原为 0.02f");

    env.orig_opacities[0] = kSavedOrig0;
    env.orig_opacities[2] = kSavedOrig2;
    env.orig_opacities[5] = kSavedOrig5;

    std::printf("[通过 7] Bug#1 SquadHudDrawFeedback 闭环联动恢复 & 0.02f/0.0f 低透明度无损还原 PASS\n");
    return 0;
}

// 8. 热路径零阻塞回归：验证 Tick() 在局内切换、暂停恢复、反馈回退及瞬时只读故障路径消耗 << 10ms（绝无 Sleep 卡顿）
int TestHotPathZeroBlockingLatency(MockHudEnvironment& env) {
    env.ResetValidWorld(0u, 2u, 1u);

    auto snap = MakeMissionSnapshot(4, GamePhase::InMission);
    const std::uint64_t now_ms = static_cast<std::uint64_t>(::GetTickCount64());
    snap.sample_time_ms = now_ms;
    const auto cfg = MakeFullHideSettings();

    SquadHudDrawFeedback fb{};
    fb.world_ptr            = snap.world_ptr;
    fb.draw_time_ms         = now_ms;
    fb.local_card_drawn     = true;
    fb.teammate_cards_drawn = true;

    VanillaHudHider hider{};
    double worst_tick_ms = 0.0;
    auto timed_tick = [&](const WorldHudFrameSnapshot& s, const SquadHudDrawFeedback& f, float dt) noexcept {
        const auto t0 = std::chrono::steady_clock::now();
        hider.Tick(s, cfg, dt, f);
        const auto t1 = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        if (ms > worst_tick_ms) worst_tick_ms = ms;
        return ms;
    };

    // (a) 局内隐藏启动 + 稳态连跳
    for (int i = 0; i < 6; ++i) {
        snap.sample_time_ms = static_cast<std::uint64_t>(::GetTickCount64());
        fb.draw_time_ms     = snap.sample_time_ms;
        const double ms     = timed_tick(snap, fb, 0.05f);
        VHH_TEST_ASSERT(ms < 10.0, "热路径 Tick(隐藏) 耗时超过 10ms，疑似存在阻塞 Sleep");
    }
    VHH_TEST_ASSERT(hider.IsMainContextOverrideActive() && hider.GetHiddenWidgetCount() >= 7u,
                    "热路径零阻塞前置：应进入隐藏状态");

    // (b) 局内快速暂停/恢复切换（覆盖恢复热路径）
    for (int cycle = 0; cycle < 4; ++cycle) {
        snap.sample_time_ms      = static_cast<std::uint64_t>(::GetTickCount64());
        fb.draw_time_ms          = snap.sample_time_ms;
        snap.in_pause_or_mod_menu = true;
        const double ms_pause     = timed_tick(snap, fb, 0.05f);
        VHH_TEST_ASSERT(ms_pause < 10.0, "热路径 Tick(暂停恢复) 耗时超过 10ms，疑似存在阻塞 Sleep");

        snap.in_pause_or_mod_menu = false;
        const double ms_resume    = timed_tick(snap, fb, 0.05f);
        VHH_TEST_ASSERT(ms_resume < 10.0, "热路径 Tick(恢复重隐) 耗时超过 10ms，疑似存在阻塞 Sleep");
    }

    // (c) 反馈缺失回退恢复 + 重建隐藏
    SquadHudDrawFeedback fb_lost = fb;
    fb_lost.local_card_drawn     = false;
    fb_lost.teammate_cards_drawn = false;
    for (int i = 0; i < 3; ++i) {
        snap.sample_time_ms  = static_cast<std::uint64_t>(::GetTickCount64());
        fb_lost.draw_time_ms = snap.sample_time_ms;
        const double ms_fb   = timed_tick(snap, fb_lost, 0.05f);
        VHH_TEST_ASSERT(ms_fb < 10.0, "热路径 Tick(反馈回退恢复) 耗时超过 10ms，疑似存在阻塞 Sleep");
    }
    for (int i = 0; i < 4; ++i) {
        snap.sample_time_ms = static_cast<std::uint64_t>(::GetTickCount64());
        fb.draw_time_ms     = snap.sample_time_ms;
        const double ms_re  = timed_tick(snap, fb, 0.05f);
        VHH_TEST_ASSERT(ms_re < 10.0, "热路径 Tick(回退后重新隐藏) 耗时超过 10ms，疑似存在阻塞 Sleep");
    }

    // (d) 瞬时 PAGE_READONLY 写失败恢复路径：绝不可在 Tick() 热路径内 Sleep 退避！
    DWORD old_mc_prot = 0u;
    void* mc_page = reinterpret_cast<void*>((env.main_ctx.Base() + kOffMainCtxHealthMode) & ~std::uintptr_t{0xFFFu});
    VHH_TEST_ASSERT(::VirtualProtect(mc_page, 0x1000u, PAGE_READONLY, &old_mc_prot) != FALSE,
                    "热路径测试锁定 MainContext 页只读");
    snap.phase = GamePhase::ShipBridge;
    for (int i = 0; i < 4; ++i) {
        const double ms_ro = timed_tick(snap, fb, 0.05f);
        VHH_TEST_ASSERT(ms_ro < 10.0, "热路径 Tick(瞬时只读恢复重试) 耗时超过 10ms，严禁在 Tick 内调用 Sleep");
    }
    DWORD dummy_prot = 0u;
    VHH_TEST_ASSERT(::VirtualProtect(mc_page, 0x1000u, old_mc_prot, &dummy_prot) != FALSE,
                    "热路径测试恢复 MainContext 页可写");
    for (int i = 0; i < 3; ++i) {
        const double ms_ok = timed_tick(snap, fb, 0.05f);
        VHH_TEST_ASSERT(ms_ok < 10.0, "热路径 Tick(解锁后还原) 耗时超过 10ms，疑似存在阻塞 Sleep");
    }
    VHH_TEST_ASSERT(!hider.IsMainContextOverrideActive() && hider.GetHiddenWidgetCount() == 0u,
                    "热路径零阻塞测试结束后应 100% 还原原版 HUD");

    std::printf("[通过 8] VanillaHudHider 热路径零阻塞回归 PASS (worst Tick = %.3f ms << 10.0 ms)\n",
                worst_tick_ms);
    return 0;
}

// 9. 无背景极简透明版透明度门控专项回归：
//    - bg_opacity_pct=0% (bg_opacity=0.0f) + font_opacity_pct=100% (text_opacity=1.0f) 必须正常隐藏原版左下角 HUD；
//    - font_opacity_pct=0% (text_opacity=0.0f) 即使 bg_opacity_pct=100% (bg_opacity=1.0f) 也必须自动还原且绝不隐藏；
//    - scale_pct=0% (scale=0.0f) 同样必须自动还原不隐藏。
int TestMinimalTransparentBgAndForegroundGating(MockHudEnvironment& env) {
    env.ResetValidWorld(0u, 2u, 1u);

    const auto snap = MakeMissionSnapshot(4, GamePhase::InMission);
    Settings cfg = MakeFullHideSettings();

    // (1) 默认 0% 全透明无背景 + 100% 前景：必须正常隐藏原版左下角 HUD
    VHH_TEST_ASSERT(cfg.squad.bg_opacity_pct == 0.0f && cfg.squad.bg_opacity == 0.0f,
                    "极简透明版默认 bg_opacity_pct / bg_opacity 必须为 0.0f");
    VHH_TEST_ASSERT(cfg.squad.font_opacity_pct == 100.0f && cfg.squad.text_opacity == 1.0f,
                    "极简透明版默认 font_opacity_pct=100% / text_opacity=1.0f");
    VHH_TEST_ASSERT(config::IsSquadModuleActive(cfg),
                    "bg_opacity_pct=0% + font_opacity_pct=100% 时 IsSquadModuleActive 必须返回 true");

    VanillaHudHider hider{};
    PumpTicks(hider, snap, cfg, 4, 0.05f);
    VHH_TEST_ASSERT(env.HealthMode() == 3u && env.WeaponMode() == 3u && env.StaminaMode() == 3u,
                    "bg_opacity_pct=0% + font_opacity_pct=100% 时 MainContext 3 项必须隐藏写入 3");
    VHH_TEST_ASSERT(hider.IsMainContextOverrideActive() && hider.GetHiddenWidgetCount() >= 7u,
                    "bg_opacity_pct=0% + font_opacity_pct=100% 时 7 大核心节点必须全部隐藏");
    for (std::size_t i = 0u; i < 7u; ++i) {
        VHH_TEST_ASSERT(env.NodeLocalOpacity(i) == 0.0f,
                        "bg_opacity_pct=0% + font_opacity_pct=100% 时核心节点 local_opacity 必须为 0.0f");
    }

    // (2) 前景关闭 (font_opacity_pct=0%, text_opacity=0.0f)，哪怕背景拉满 100% (bg_opacity=1.0f)：必须立刻自动还原！
    cfg.squad.bg_opacity_pct   = 100.0f;
    cfg.squad.bg_opacity       = 1.0f;
    cfg.squad.font_opacity_pct = 0.0f;
    cfg.squad.text_opacity     = 0.0f;
    VHH_TEST_ASSERT(!config::IsSquadModuleActive(cfg),
                    "font_opacity_pct=0%（即使 bg_opacity_pct=100%）时 IsSquadModuleActive 必须返回 false");
    PumpTicks(hider, snap, cfg, 3, 0.05f);
    VHH_TEST_ASSERT(env.HealthMode() == 0u && env.WeaponMode() == 2u && env.StaminaMode() == 1u,
                    "font_opacity_pct=0%（即使 bg_opacity_pct=100%）时必须自动还原 MainContext 初值 (0, 2, 1)");
    VHH_TEST_ASSERT(!hider.IsMainContextOverrideActive() && hider.GetHiddenWidgetCount() == 0u,
                    "font_opacity_pct=0% 时必须清空全部隐藏态");
    for (std::size_t i = 0u; i < 7u; ++i) {
        VHH_TEST_ASSERT(FloatBitsEqual(env.NodeLocalOpacity(i), env.orig_opacities[i]),
                        "font_opacity_pct=0% 还原后 7 大核心节点必须精确恢复原始不透明度");
    }

    // (3) 冷启动即处于 font_opacity_pct=0% + bg_opacity_pct=100%：绝不触发任何隐藏写入
    {
        VanillaHudHider cold_hider{};
        PumpTicks(cold_hider, snap, cfg, 4, 0.05f);
        VHH_TEST_ASSERT(env.HealthMode() == 0u && env.WeaponMode() == 2u && env.StaminaMode() == 1u,
                        "冷启动 font_opacity_pct=0% 时绝不可改写 MainContext");
        VHH_TEST_ASSERT(!cold_hider.IsMainContextOverrideActive() && cold_hider.GetHiddenWidgetCount() == 0u,
                        "冷启动 font_opacity_pct=0% 时绝不可隐藏任何节点");
    }

    // (4) 重新恢复为 bg_opacity_pct=0% + font_opacity_pct=100%：再次自动隐藏
    cfg.squad.bg_opacity_pct   = 0.0f;
    cfg.squad.bg_opacity       = 0.0f;
    cfg.squad.font_opacity_pct = 100.0f;
    cfg.squad.text_opacity     = 1.0f;
    PumpTicks(hider, snap, cfg, 4, 0.05f);
    VHH_TEST_ASSERT(env.HealthMode() == 3u && env.WeaponMode() == 3u && env.StaminaMode() == 3u &&
                    hider.GetHiddenWidgetCount() >= 7u,
                    "恢复 bg_opacity_pct=0% + font_opacity_pct=100% 后必须重新隐藏原版 HUD");

    // (5) scale_pct=0% (scale=0.0f) 同样必须自动还原不隐藏
    cfg.squad.scale_pct = 0.0f;
    cfg.squad.scale     = 0.0f;
    VHH_TEST_ASSERT(!config::IsSquadModuleActive(cfg), "scale_pct=0% 时 IsSquadModuleActive 必须返回 false");
    PumpTicks(hider, snap, cfg, 3, 0.05f);
    VHH_TEST_ASSERT(env.HealthMode() == 0u && env.WeaponMode() == 2u && env.StaminaMode() == 1u,
                    "scale_pct=0% 时必须自动还原 MainContext");
    VHH_TEST_ASSERT(!hider.IsMainContextOverrideActive() && hider.GetHiddenWidgetCount() == 0u,
                    "scale_pct=0% 时必须清空全部隐藏状态");

    std::printf("[通过 9] 极简透明版 bg_opacity_pct=0%% 正常隐藏 & font_opacity_pct=0%%/scale_pct=0%% 自动还原门控 PASS\n");
    return 0;
}

} // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    std::printf("============================================================================\n");
    std::printf("  冰羽绫纱整合包 无背景极简透明版 — VanillaHudHider 双引擎隐藏与恢复单元测试\n");
    std::printf("============================================================================\n");

    auto env = std::make_unique<MockHudEnvironment>();
    VHH_TEST_ASSERT(env->Ok(), "VirtualAlloc 分配模拟游戏内存失败");

    if (int rc = TestMainContext4StateAnd7Nodes(*env); rc != 0) return rc;
    if (int rc = TestCyclicAndOversizedChildTree(*env); rc != 0) return rc;
    if (int rc = TestEffectiveOpacityReboundRepress(*env); rc != 0) return rc;
    if (int rc = TestLifecycleTransitionsAndFiringRange(*env); rc != 0) return rc;
    if (int rc = TestWildPointersAndFaultTolerance(*env); rc != 0) return rc;
    if (int rc = TestTransientRestoreFailureRetentionAndRetry(*env); rc != 0) return rc;
    if (int rc = TestBug1DrawFeedbackAndLowOpacityRestore(*env); rc != 0) return rc;
    if (int rc = TestHotPathZeroBlockingLatency(*env); rc != 0) return rc;
    if (int rc = TestMinimalTransparentBgAndForegroundGating(*env); rc != 0) return rc;

    std::printf("----------------------------------------------------------------------------\n");
    std::printf("  >>> VanillaHudHider 全部 9 组单元测试：PASS (0 崩溃、100%% 无损恢复!)\n");
    std::printf("============================================================================\n");
    return 0;
}
