// ============================================================================
// 冰羽绫纱整合包 无背景极简透明版 (C++20 原生极速 - Build b26568081)
// 文件: tests/test_ui_headless.cpp
// 职责:
//   Dear ImGui 1.91 真实离屏无头渲染 (Headless Offscreen) 10,000 帧压力与性能基准测试台
//
// 严格断言门禁:
//   (a) 每帧后 draw_list->_ClipRectStack.Size 与 _TextureIdStack.Size 100% 恢复初始值（零栈泄漏）
//   (b) 所有生成的顶点 ImDrawVert::pos 与 uv 严格有限（零 NaN / Inf 坐标），且 16 位索引不溢出
//   (c) 满载 4K (3840x2160) 连续 10,000 帧渲染单帧平均 CPU 耗时严格 < 0.15ms
//   (d) 全程零未受控硬件异常（VEH 监控）与稳态渲染循环零非法堆内存分配审计
//   (e) 极简透明版 0%/50%/100% 背景透明度线性渐隐、font_opacity=0% 静默门控、
//       0%+200% 大字号+LV.xxx+长名省略及 1024x1024 原生图标 UV 全量回归
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>

// ----------------------------------------------------------------------------
// 拦截 Dear ImGui 内部断言（覆盖 third_party/imgui/imconfig.h 默认宏，杜绝静默吞错）
// ----------------------------------------------------------------------------
namespace icefeather::test_detail {
inline std::atomic<std::uint64_t> g_imgui_assert_failures{0};
inline const char*                g_first_assert_expr = nullptr;
inline const char*                g_first_assert_file = nullptr;
inline int                        g_first_assert_line = 0;

inline void RecordImGuiAssertFailure(const char* expr, const char* file, int line) noexcept {
    const std::uint64_t prev = g_imgui_assert_failures.fetch_add(1, std::memory_order_relaxed);
    if (prev == 0) {
        g_first_assert_expr = expr;
        g_first_assert_file = file;
        g_first_assert_line = line;
    }
}
} // namespace icefeather::test_detail

#ifndef IM_ASSERT
#define IM_ASSERT(_EXPR)                                                                             \
    do {                                                                                             \
        if (!(_EXPR)) {                                                                              \
            ::icefeather::test_detail::RecordImGuiAssertFailure(#_EXPR, __FILE__, __LINE__);         \
        }                                                                                            \
    } while (0)
#endif

#include "third_party/imgui/imgui.h"
#include "third_party/imgui/imgui_internal.h"

#include "config/settings.hpp"
#include "core/shared_types.hpp"
#include "render/complete_gun_catalog.hpp"
#include "render/embedded_hud_textures.hpp"
#if __has_include("render/native_icon_atlas_table.hpp")
#include "render/native_icon_atlas_table.hpp"
#endif
#if __has_include("render/lossless_atlas_rc.hpp")
#include "render/lossless_atlas_rc.hpp"
#define IF_HAS_LOSSLESS_ATLAS_RC 1
#else
#define IF_HAS_LOSSLESS_ATLAS_RC 0
#endif

// 动态探测各渲染与 UI 模块是否已落盘
#if __has_include("render/d3d12_tex_manager.hpp")
#include "render/d3d12_tex_manager.hpp"
#define IF_HAS_D3D12_TEX_MANAGER 1
#else
#define IF_HAS_D3D12_TEX_MANAGER 0
#endif

#if __has_include("render/hud_draw_helpers.hpp")
#include "render/hud_draw_helpers.hpp"
#define IF_HAS_HUD_DRAW_HELPERS 1
#else
#define IF_HAS_HUD_DRAW_HELPERS 0
#endif

#if __has_include("ui/squad_hud.hpp")
#include "ui/squad_hud.hpp"
#define IF_HAS_SQUAD_HUD 1
#else
#define IF_HAS_SQUAD_HUD 0
#endif

#if __has_include("ui/kill_and_markers_hud.hpp")
#include "ui/kill_and_markers_hud.hpp"
#define IF_HAS_KILL_MARKERS_HUD 1
#else
#define IF_HAS_KILL_MARKERS_HUD 0
#endif

// ============================================================================
// 全局稳态渲染线程堆分配审计器（捕获绘制循环内的 new / std::string / std::vector）
// ============================================================================
namespace {

std::atomic<bool>          g_audit_heap_allocs{false};
std::atomic<std::uint64_t> g_cpp_heap_alloc_count{0};
std::atomic<std::uint64_t> g_imgui_alloc_count{0};
std::atomic<std::uint64_t> g_veh_exception_count{0};
std::atomic<DWORD>         g_first_exception_code{0};

void* ImGuiTrackedAlloc(size_t sz, void* /*user_data*/) {
    if (g_audit_heap_allocs.load(std::memory_order_relaxed)) {
        g_imgui_alloc_count.fetch_add(1, std::memory_order_relaxed);
    }
    return ::HeapAlloc(::GetProcessHeap(), 0, sz);
}

void ImGuiTrackedFree(void* ptr, void* /*user_data*/) {
    if (ptr != nullptr) {
        ::HeapFree(::GetProcessHeap(), 0, ptr);
    }
}

LONG CALLBACK HeadlessVehWatcher(PEXCEPTION_POINTERS ep) noexcept {
    if (ep && ep->ExceptionRecord) {
        const DWORD code = ep->ExceptionRecord->ExceptionCode;
        // 仅记录致命硬件/内存异常（忽略调试输出异常如 DBG_PRINTEXCEPTION_C）
        if (code == EXCEPTION_ACCESS_VIOLATION ||
            code == EXCEPTION_ARRAY_BOUNDS_EXCEEDED ||
            code == EXCEPTION_FLT_DIVIDE_BY_ZERO ||
            code == EXCEPTION_FLT_INVALID_OPERATION ||
            code == EXCEPTION_INT_DIVIDE_BY_ZERO ||
            code == EXCEPTION_ILLEGAL_INSTRUCTION ||
            code == EXCEPTION_STACK_OVERFLOW) {
            const std::uint64_t prev = g_veh_exception_count.fetch_add(1, std::memory_order_relaxed);
            if (prev == 0) {
                g_first_exception_code.store(code, std::memory_order_relaxed);
            }
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

} // namespace

// 重载全局 operator new 以监控 UI 渲染回调内是否发生 C++ 堆分配
void* operator new(std::size_t size) {
    if (g_audit_heap_allocs.load(std::memory_order_relaxed)) {
        g_cpp_heap_alloc_count.fetch_add(1, std::memory_order_relaxed);
    }
    if (size == 0) size = 1;
    void* p = std::malloc(size);
    if (!p) std::abort();
    return p;
}

void* operator new[](std::size_t size) {
    if (g_audit_heap_allocs.load(std::memory_order_relaxed)) {
        g_cpp_heap_alloc_count.fetch_add(1, std::memory_order_relaxed);
    }
    if (size == 0) size = 1;
    void* p = std::malloc(size);
    if (!p) std::abort();
    return p;
}

void operator delete(void* ptr) noexcept {
    std::free(ptr);
}

void operator delete[](void* ptr) noexcept {
    std::free(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

void operator delete[](void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

namespace {

using namespace icefeather;

// 安全写入固定长度 UTF-8 缓冲区（保证 NUL 结尾）
template <std::size_t N>
void CopyUtf8Safe(char (&dst)[N], const char* src) noexcept {
    std::memset(dst, 0, N);
    if (!src) return;
    std::size_t i = 0;
    while (i + 1 < N && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

// 构造真实的 4x4 透视 View-Projection 矩阵（同时填充 2D 预投影屏幕坐标供双路径核验）
void BuildStandardViewProjMatrix(float out_vp[16], float aspect) noexcept {
    // 摄像机位于原点 (0, 0, 1.8)，朝向 +Z（或 +Y），FOV = 90°
    // 采用标准行主序/列主序兼容非奇异透视矩阵，确保齐次分量 w 非零且正定
    std::memset(out_vp, 0, sizeof(float) * 16);
    const float fov_rad = 1.5707963f; // 90 deg
    const float f       = 1.0f / std::tan(fov_rad * 0.5f);
    const float zn      = 0.1f;
    const float zf      = 1000.0f;

    out_vp[0]  = f / (aspect > 0.01f ? aspect : 1.7777778f);
    out_vp[5]  = f;
    out_vp[10] = zf / (zf - zn);
    out_vp[11] = 1.0f;
    out_vp[14] = (-zn * zf) / (zf - zn);
    out_vp[15] = 0.0f;
}

// ============================================================================
// 构造场景 1：极端满载实战快照
// (4潜兵满配 + C4真实剩余炸药 + 补给包4格 + 32重型威胁同屏/屏外 + 16空弹武器 + MVP横幅)
// ============================================================================
void BuildExtremeFullLoadSnapshot(
    WorldHudFrameSnapshot& snap,
    Settings&              cfg,
    float                  disp_w,
    float                  disp_h,
    std::uint32_t          frame_idx) noexcept {
    snap = WorldHudFrameSnapshot{};

    // 开启全模块（极简透明版：00页6大子开关全开、01声音不画橙框、02无背景极简击杀+敌种明细、05极简小队+QScan）
    // 预热帧 (f < 10) 使用 100% 纯黑背景确保顶点池达到最大稳态容量，随后轮换 0% / 50% / 100% 三档背景透明度压测
    cfg = Settings{};
    const float bg_cycle_pct = (frame_idx < 10u) ? 100.0f
                             : ((frame_idx / 2000u) % 3u == 0u) ? 0.0f
                             : ((frame_idx / 2000u) % 3u == 1u) ? 50.0f : 100.0f;
    cfg.master.enabled                  = true;
    cfg.master.mod_proximity            = true;
    cfg.master.mod_kill                 = true;
    cfg.master.mod_eagle                = true;
    cfg.master.mod_empty                = true;
    cfg.master.mod_squad                = true;
    cfg.master.mod_supply               = true;
    cfg.master.hide_in_bridge           = true;
    cfg.master.hud_language             = ((frame_idx / 2500u) % 2u == 1u) ? 1 : 0; // 轮换覆盖中/英双语渲染
    cfg.squad.enabled                   = true;
    cfg.squad.bg_opacity_pct            = bg_cycle_pct;
    cfg.squad.bg_opacity                = bg_cycle_pct * 0.01f;
    cfg.squad.font_opacity_pct          = 100.0f;
    cfg.squad.text_opacity              = 1.0f;
    cfg.squad.show_teammates            = true;
    cfg.squad.show_stratagems           = true;
    cfg.squad.show_boosters             = true;
    cfg.squad.low_supply_alert          = true;
    cfg.squad.team_backpack_reads       = true;
    cfg.kill.enabled                    = true;
    cfg.kill.opacity_pct                = bg_cycle_pct;
    cfg.kill.bg_opacity                 = bg_cycle_pct * 0.01f;
    cfg.kill.show_team                  = true;
    cfg.kill.show_mvp                   = true;
    cfg.kill.show_heavy_breakdown       = true;
    cfg.kill.text_opacity_pct           = (frame_idx < 10u || ((frame_idx / 1250u) % 2u == 1u)) ? 140.0f : 100.0f; // 预热帧与轮换帧覆盖 140% 提亮字影最大顶点数
    cfg.kill.text_opacity               = cfg.kill.text_opacity_pct * 0.01f;
    cfg.proximity.enabled               = true;
    cfg.proximity.max_markers           = 32;
    cfg.proximity.alert_distance_m      = 30.0f;
    cfg.proximity.boss_distance_m       = 80.0f;
    cfg.proximity.show_offscreen_arrows = false; // 原版 01 声音模块不画屏幕橙框
    cfg.proximity.show_urgent_banner    = false;
    cfg.empty.enabled                   = true;
    cfg.empty.show_teammate_empty       = true;
    cfg.empty.screen_marker_enabled     = true;
    cfg.empty.max_distance_m            = 60.0f;
    cfg.qscan.enabled                   = true;
    cfg.qscan.max_targets               = 15;
    // 第 0 帧即使用最满载的 display_mode = 4，预热期后轮换覆盖 1..4 全部显示模式与重甲独立显示
    cfg.qscan.display_mode              = (frame_idx < 10u) ? 4 : (1 + static_cast<std::int32_t>((frame_idx / 2000u) % 4u));
    cfg.qscan.heavy_detail              = (frame_idx >= 4000u && frame_idx < 6000u);

    const float t_sec = static_cast<float>(frame_idx) * (1.0f / 120.0f);

    snap.frame_seq                   = frame_idx + 1u;
    snap.world_ptr                   = 0x20261116ULL;
    snap.mission_time_sec            = 742.5f + t_sec;
    snap.phase                       = GamePhase::InMission;
    snap.view_proj_valid             = true;
    BuildStandardViewProjMatrix(snap.view_proj, disp_w / disp_h);
    snap.camera_pos[0]               = 0.0f;
    snap.camera_pos[1]               = 1.8f;
    snap.camera_pos[2]               = -2.0f;
    snap.camera_fwd[0]               = 0.0f;
    snap.camera_fwd[1]               = 0.0f;
    snap.camera_fwd[2]               = 1.0f;
    snap.squad_count                 = 4;
    snap.mvp_slot_index              = static_cast<std::int32_t>(frame_idx % 4u);
    snap.kill_mvp_slot               = 0;
    snap.heavy_mvp_slot              = ((frame_idx / 600u) % 2u == 0u) ? 1 : 0; // 轮换分立双MVP与合并BEST MVP
    // 首帧及周期性开启结算 MVP 横幅动画压测，确保第 0 帧预热最大顶点缓冲池
    snap.mvp_show_remaining_sec      = (frame_idx < 10u || (frame_idx % 2000u) < 400u) ? (10.0f - std::fmod(t_sec, 9.5f)) : 0.0f;
    snap.ctrl_held                   = (frame_idx < 10u) || (((frame_idx / 300u) % 2u) == 0u); // 按住 CTRL 展开队友四战备
    snap.nearby_alive_enemy_count    = 14;
    snap.eagle_rearm_suggested       = ((frame_idx / 120u) % 2u) == 0u;
    snap.eagle_rearm_triggered_count = 1u + (frame_idx / 600u);
    snap.auto_supply_triggered_count = 1u + (frame_idx / 750u);

    // ---- 4 名潜兵卡片 (P1..P4) ----
    static constexpr const char* kPlayerNames[4] = {
        "冰羽绫纱_P1指挥官",
        "超级地球潜兵_二号突击手",
        "民主之盾_三号重装支援",
        "自由之翼_四号侦察狙击"
    };

    for (int i = 0; i < 4; ++i) {
        SquadMemberSnapshot& m = snap.squad[i];
        m.valid      = true;
        m.is_local   = (i == 0);
        m.is_alive   = (i != 3) || ((frame_idx % 240u) < 200u); // P4 周期性验证阵亡态渲染
        m.slot_index      = i;
        m.has_booster     = true;
        m.booster_id      = static_cast<std::uint32_t>((i % 10) + 1);
        static constexpr std::uint64_t kTestBoosterHashes[4] = {
            0x94B92EEAC9FD5E9EULL,
            0x489143934B2E3C9BULL,
            0x226CC75BA3A0B3B0ULL,
            0xD52D8C1647A0E126ULL,
        };
        m.booster_hash    = kTestBoosterHashes[i];
        m.peer_id         = 0x202611160000ULL + static_cast<std::uint64_t>(i);
        CopyUtf8Safe(m.name_utf8, kPlayerNames[i]);
        m.unit_ref        = 0x100000u + static_cast<std::uint64_t>(i);
        m.world_pos_valid = true;
        m.world_pos[0]    = static_cast<float>(i) * 4.5f;
        m.world_pos[1] = 0.0f;
        m.world_pos[2] = 0.0f;
        m.hp_max       = 125.0f;

        // 覆盖 5 段生命条全区间：满血 -> 轻伤 -> 中伤黄 -> 濒死脉冲红
        if (!m.is_alive) {
            m.hp = 0.0f;
        } else if (i == 0) {
            m.hp = 96.0f;
            m.shield     = 68.0f;
            m.shield_max = 100.0f;
        } else if (i == 1) {
            m.hp = 125.0f;
        } else if (i == 2) {
            m.hp = 19.0f; // 濒死红闪段
            m.shield     = 0.0f;
            m.shield_max = 100.0f;
        } else {
            m.hp = 58.0f; // 受伤黄段
        }

        m.stamina_ratio = (i == 0) ? (0.15f + 0.80f * std::fabs(std::sin(t_sec * 0.7f))) : 0.85f;
        m.stims         = (i == 2) ? 0 : (3 - (i % 2)); // P3 为 0 针触发红闪
        m.stims_max     = 4;
        m.grenades      = (i == 3) ? 0 : (4 - i);       // P4 为 0 雷触发警示
        m.grenades_max  = 4;

        // 1 号位主武器（常规弹匣 +1 膛内弹 vs 等离子/霰弹）
        m.primary.valid           = true;
        m.primary.is_heat_weapon  = (i == 2);
        m.primary.icon_kind       = (i == 0) ? WeaponIcon_AssaultRifle
                                  : (i == 1) ? WeaponIcon_Shotgun
                                  : (i == 2) ? WeaponIcon_EnergyLaser
                                             : WeaponIcon_MarksmanRifle;
        m.primary.item_hash       = 0xABCD1000ULL + static_cast<std::uint64_t>(i);
        m.primary.rounds_in_mag   = 28 - i * 5;
        m.primary.mag_capacity    = 30;
        m.primary.chambered_round = (i == 0 || i == 3) ? 1 : 0; // 膛内 +1
        m.primary.spare_mags      = 5 - i;
        m.primary.max_mags        = 7;
        m.primary.heat_ratio      = (i == 2) ? (0.78f + 0.18f * std::sin(t_sec * 3.0f)) : 0.0f;
        m.primary.heatsinks_left  = (i == 2) ? 3 : 0;
        CopyUtf8Safe(m.primary.name_zh, (i == 2) ? "LAS-16 镰刀激光步枪" : "AR-23P 解放者穿甲步枪");

        // 2 号位副武器
        m.secondary.valid           = true;
        m.secondary.is_heat_weapon  = false;
        m.secondary.icon_kind       = (i == 0) ? WeaponIcon_Explosive : WeaponIcon_Pistol;
        m.secondary.item_hash       = 0xBCDE2000ULL + static_cast<std::uint64_t>(i);
        m.secondary.rounds_in_mag   = (i == 0) ? 1 : 12;
        m.secondary.mag_capacity    = (i == 0) ? 1 : 15;
        m.secondary.chambered_round = (i == 0) ? 0 : 1;
        m.secondary.spare_mags      = 6 - i;
        m.secondary.max_mags        = 8;
        CopyUtf8Safe(m.secondary.name_zh, (i == 0) ? "GP-31 榴弹手枪" : "P-4 参议员左轮");

        // 3 号位支援重武器（覆盖 R24 C4无线引爆器、热量条激光大炮、机炮、无后坐力炮、磁轨炮/电弧发射器）
        m.support.valid = true;
        if (i == 0 && ((frame_idx / 120u) % 2u) == 1u) {
            // R24 招牌特性压测：手持 C4 无线引爆器 (容量0/弹匣0)，联动背负 C4Pack 显示真实块数
            m.support.is_heat_weapon  = false;
            m.support.icon_kind       = WeaponIcon_Explosive;
            m.support.item_hash       = 0x51F50D6321F52F3DULL;
            m.support.rounds_in_mag   = 0;
            m.support.mag_capacity    = 0;
            m.support.chambered_round = 0;
            m.support.spare_mags      = 0;
            m.support.max_mags        = 0;
            m.support.heat_ratio      = 0.0f;
            m.support.heatsinks_left  = 0;
            CopyUtf8Safe(m.support.name_zh, "C4 无线引爆器");
        } else if (i == 3 && ((frame_idx / 120u) % 2u) == 1u) {
            // 无限弹药充能武器压测：ARC-3 电弧发射器
            m.support.is_heat_weapon  = false;
            m.support.icon_kind       = WeaponIcon_PlasmaArc;
            m.support.item_hash       = 0x96DE9CD50F7306E6ULL;
            m.support.rounds_in_mag   = 0;
            m.support.mag_capacity    = 0;
            m.support.chambered_round = 0;
            m.support.spare_mags      = 0;
            m.support.max_mags        = 0;
            CopyUtf8Safe(m.support.name_zh, "ARC-3 电弧发射器");
        } else {
            m.support.is_heat_weapon  = (i == 0);
            m.support.icon_kind       = (i == 0) ? WeaponIcon_QuasarLaserCannon
                                      : (i == 1) ? WeaponIcon_Autocannon
                                      : (i == 2) ? WeaponIcon_RecoillessRifle
                                                 : WeaponIcon_Railgun;
            m.support.item_hash       = (i == 0) ? 0x35A61296619CC47EULL
                                                 : (0xCDEF3000ULL + static_cast<std::uint64_t>(i));
            m.support.rounds_in_mag   = (i == 1) ? 8 : 1;
            m.support.mag_capacity    = (i == 1) ? 10 : 1;
            m.support.chambered_round = 0;
            m.support.spare_mags      = (i == 3) ? 16 : 5;
            m.support.max_mags        = (i == 3) ? 20 : 6;
            m.support.heat_ratio      = (i == 0) ? (0.65f + 0.30f * std::fabs(std::cos(t_sec * 2.0f))) : 0.0f;
            m.support.heatsinks_left  = (i == 0) ? 2 : 0;
            CopyUtf8Safe(m.support.name_zh,
                         (i == 0) ? "LAS-99 类星体加农炮"
                       : (i == 1) ? "AC-8 机炮"
                       : (i == 2) ? "GR-8 无后坐力炮"
                                  : "RS-422 磁轨炮");
        }

        // 全系列背包覆盖：
        // P1 固定测 R24 招牌 C4 炸药包真实剩余数！
        // P2 固定测 B-1 补给背包 4 格独立方块！
        // P3 固定测 SH-32 能量护盾包！
        // P4 按帧轮换 AmmoPack / JumpPack / HoverPack / GuardDog / PortableHellbomb / LIFT-182传送包！
        m.backpack.valid = true;
        if (i == 0) {
            m.backpack.kind            = BackpackKind::C4Pack;
            m.backpack.is_active       = true;
            m.backpack.deposit_valid   = true;
            m.backpack.entity_id       = 0x30303u;
            m.backpack.charges_current = 5;
            m.backpack.charges_max     = 6;
            m.backpack.ratio           = 5.0f / 6.0f;
            m.backpack.item_hash       = 0x2A18F81C44A26771ULL;
            CopyUtf8Safe(m.backpack.name_zh, "B/MD C4 遥控炸药包");
        } else if (i == 1) {
            m.backpack.kind            = BackpackKind::SupplyPack;
            m.backpack.is_active       = true;
            m.backpack.deposit_valid   = true;
            m.backpack.entity_id       = 0x30313u;
            m.backpack.charges_current = 3;
            m.backpack.charges_max     = 4;
            m.backpack.ratio           = 0.75f;
            m.backpack.item_hash       = 0x4EF9A47109239A58ULL;
            CopyUtf8Safe(m.backpack.name_zh, "B-1 补给背包");
        } else if (i == 2) {
            m.backpack.kind            = BackpackKind::ShieldPack;
            m.backpack.is_active       = ((frame_idx / 90u) % 2u) == 0u;
            m.backpack.deposit_valid   = false;
            m.backpack.entity_id       = 0x30323u;
            m.backpack.charges_current = 1;
            m.backpack.charges_max     = 1;
            m.backpack.ratio           = m.backpack.is_active ? 0.62f : 0.0f;
            m.backpack.cooldown_ratio  = m.backpack.is_active ? 0.0f : 0.45f;
            m.backpack.item_hash       = 0x12C8D71AC3897A5CULL;
            CopyUtf8Safe(m.backpack.name_zh, "SH-32 护盾生成包");
        } else {
            static constexpr BackpackKind kCyclePacks[6] = {
                BackpackKind::AmmoPack_AC_RR_Spear_Airburst,
                BackpackKind::JumpPack,
                BackpackKind::HoverPack,
                BackpackKind::GuardDog,
                BackpackKind::PortableHellbomb,
                BackpackKind::Other
            };
            const std::uint32_t slot_mod = (frame_idx / 50u) % 6u;
            const BackpackKind pk        = kCyclePacks[slot_mod];
            m.backpack.kind              = pk;
            m.backpack.is_active         = true;
            m.backpack.deposit_valid     = (pk == BackpackKind::AmmoPack_AC_RR_Spear_Airburst);
            m.backpack.entity_id         = 0x30333u + slot_mod;
            m.backpack.charges_current   = 5;
            m.backpack.charges_max       = 6;
            m.backpack.ratio             = 0.83f;
            m.backpack.cooldown_ratio    = 0.25f;
            m.backpack.item_hash         = (slot_mod == 5u) ? 0xB49756795D9B0E68ULL : 0xE75CD68E858A12ACULL;
            CopyUtf8Safe(m.backpack.name_zh, (slot_mod == 5u) ? "LIFT-182 传送包" : "RL-77 空爆弹药背包");
        }

        // 6 个战略配备槽（覆盖 arrival_sec 驱动 IN 呼入倒计时）
        for (std::size_t s = 0; s < kMaxStratagemSlots; ++s) {
            StratagemSlotSnapshot& st = m.stratagems[s];
            st.valid              = (s < 5);
            st.is_eagle           = (s < 2);
            st.is_resupply        = (s == 4);
            st.is_ready           = ((s + i) % 2u) == 0u;
            st.charges_left       = st.is_eagle ? static_cast<int>(2 - (s % 2)) : -1;
            st.charges_max        = st.is_eagle ? 2 : 0;
            st.arrival_sec        = (s == 0 && !st.is_ready) ? 4.5f : 0.0f;
            st.cooldown_remaining = st.is_ready ? 0.0f : (42.5f - static_cast<float>(s) * 6.0f);
            st.cooldown_total     = 120.0f;
            st.stratagem_kind     = st.is_eagle ? (s == 0 ? 3u : 18u) : (st.is_resupply ? 1u : 52u);
            st.stratagem_hash     = 0x990000ULL + s;
            CopyUtf8Safe(st.name_zh, st.is_eagle ? "飞鹰500kg" : "轨道激光");
        }

        // 实时击杀与重型猎杀明细（本地玩家重甲击杀随帧阶跃递增，覆盖每10杀里程碑及 39->41 双杀跨整十边界）
        PlayerKillStats& ks = snap.kill_stats[i];
        ks.valid          = true;
        ks.slot_index     = i;
        ks.total_kills    = 386 - i * 64 + static_cast<int>(frame_idx % 7u);
        if (i == 0) {
            const std::uint32_t step = frame_idx / 400u;
            ks.heavy_kills = (step < 3u) ? static_cast<int>(8u + step * 6u) : static_cast<int>(29u + (step - 3u) * 12u);
        } else {
            ks.heavy_kills = 28 - i * 5;
        }
        ks.friendly_kills = (i == 2) ? 2 : 0;
        ks.deaths         = i;
        ks.threat_score   = 1250.0f - static_cast<float>(i) * 210.0f;

        static constexpr const char* kHeavyNames[4] = {
            "强袭虫", "阔步虫", "吐酸泰坦", "巨型抹煞者"
        };
        for (std::size_t h = 0; h < kMaxTopHeavyBreakdown; ++h) {
            ks.top_heavies[h].type_hash = 0x7700ULL + h;
            ks.top_heavies[h].count     = 9 - static_cast<int>(h) * 2;
            ks.top_heavies[h].is_heavy  = true;
            CopyUtf8Safe(ks.top_heavies[h].name_zh, kHeavyNames[h]);
        }
    }

    // ---- 原版 R24 分隔线下方多列具体敌种击杀明细矩阵 (8 行真实敌种，覆盖重甲黄字与普通灰字 + 中英词典) ----
    struct MockBreakdownSpec {
        std::uint64_t hash;
        bool          heavy;
        int           s0, s1, s2, s3;
        const char*   zh;
        const char*   en;
    };
    static constexpr MockBreakdownSpec kMatrixRows[8] = {
        {0x9E2E17F2CCCCAFDDULL, true,  6,  4,  2,  1, "吐酸泰坦",     "Bile Titan"},
        {0x1A7FCDFF98C664B0ULL, true, 14, 11,  8,  5, "强袭虫",       "Charger"},
        {0xDCF8E74212FBEE3BULL, true,  5,  3,  2,  1, "穿刺虫",       "Impaler"},
        {0xD37E8D120D2836E3ULL, true,  3,  2,  1,  0, "移动工厂",     "Factory Strider"},
        {0x96BA14C9EBB49CE1ULL, true,  9,  7,  6,  4, "巨型抹煞者",   "Hulk"},
        {0xF540CA9D9D4A422EULL, false, 18, 12,  9,  7, "追踪虫",      "Stalker"},
        {0xD522FD4748D443A5ULL, false, 32, 26, 19, 15, "虫族指挥官",  "Brood Commander"},
        {0x965EAE5A51ACDD4AULL, true,  4,  3,  2,  2, "猎杀器",       "Harvester"},
    };
    snap.enemy_breakdown_count = 8;
    for (int r = 0; r < 8; ++r) {
        EnemyKillMatrixRow& row    = snap.enemy_breakdown[r];
        const auto&         spec   = kMatrixRows[r];
        row.valid                  = true;
        row.is_heavy               = spec.heavy;
        row.is_structure           = false;
        row.on_map                 = true;
        row.type_hash              = spec.hash;
        row.slot_kills[0]          = spec.s0;
        row.slot_kills[1]          = spec.s1;
        row.slot_kills[2]          = spec.s2;
        row.slot_kills[3]          = spec.s3;
        row.total_kills            = spec.s0 + spec.s1 + spec.s2 + spec.s3;
        row.first_seen_mission_sec = 15.0f + static_cast<float>(r) * 8.0f;
        CopyUtf8Safe(row.name_zh, spec.zh);
        CopyUtf8Safe(row.name_en, spec.en);
    }

    // ---- 原版 05 模块 QScan (长按 T 1.5s) 锁定的 15 个屏幕敌人标签 ----
    snap.qscan_active = true;
    snap.qscan_count  = 15;
    for (int q = 0; q < 15; ++q) {
        QScanTargetItem& qt = snap.qscan_targets[q];
        const auto& spec    = kMatrixRows[q % 8];
        qt.valid            = true;
        qt.is_heavy         = spec.heavy;
        qt.on_screen        = (q < 12); // 12 个视野内目标 + 3 个背后/屏外剔除目标
        qt.tier             = spec.heavy ? ThreatTier_Heavy : ThreatTier_Medium;
        qt.entity_id        = 1000u + static_cast<std::uint32_t>(q);
        qt.unit_ref         = 0x600000ULL + static_cast<std::uint64_t>(q);
        qt.type_hash        = spec.hash;
        qt.distance_m       = 12.0f + static_cast<float>(q) * 4.2f;
        qt.head_offset_z    = spec.heavy ? 2.6f : 1.6f;
        qt.world_pos[0]     = -24.0f + static_cast<float>(q) * 3.8f;
        qt.world_pos[1]     = 1.2f;
        qt.world_pos[2]     = qt.on_screen ? qt.distance_m : -qt.distance_m;
        qt.screen_x         = disp_w * (0.14f + 0.72f * (static_cast<float>(q) / 14.0f));
        qt.screen_y         = disp_h * (0.24f + 0.36f * static_cast<float>(q % 4) / 3.0f);
        qt.hp_max           = spec.heavy ? 2500.0f : 480.0f;
        qt.hp               = qt.hp_max * (0.95f - static_cast<float>(q % 8) * 0.10f);
        CopyUtf8Safe(qt.name_zh, spec.zh);
        CopyUtf8Safe(qt.name_en, spec.en);
    }

    // ---- 32 个重型敌人距离报警 (16 个同屏头顶框 + 16 个屏外 360° 边缘雷达箭头) ----
    snap.threat_count     = 32;
    snap.closest_threat_m = 8.4f;
    static constexpr const char* kThreatNames[6] = {
        "猛犸强袭虫", "毒液泰坦", "移动工厂阔步者", "无畏机甲巨型者", "穿刺虫", "龙蟑螂飞龙"
    };
    for (int t = 0; t < 32; ++t) {
        ProximityThreatItem& th = snap.threats[t];
        th.unit_ref  = 0x500000ULL + static_cast<std::uint64_t>(t);
        th.type_hash = 0x880000ULL + static_cast<std::uint64_t>(t % 6);
        th.distance_m = 8.4f + static_cast<float>(t) * 1.6f;
        th.hp_max     = 1800.0f;
        th.hp         = 1800.0f * (1.0f - static_cast<float>(t % 10) * 0.09f);
        th.tier       = (t % 5 == 0) ? ThreatTier_Apex
                      : (t % 4 == 0) ? ThreatTier_Flying
                                     : ThreatTier_Heavy;
        CopyUtf8Safe(th.name_zh, kThreatNames[t % 6]);

        const float angle = (static_cast<float>(t) / 32.0f) * 6.2831853f + t_sec * 0.35f;
        if (t < 16) {
            // 同屏视野内：正面 +Z 方向，且预填 2D 屏幕坐标
            th.on_screen    = true;
            th.world_pos[0] = std::cos(angle) * (th.distance_m * 0.35f);
            th.world_pos[1] = std::sin(angle) * (th.distance_m * 0.20f);
            th.world_pos[2] = th.distance_m;
            th.screen_x     = disp_w * (0.15f + 0.70f * (static_cast<float>(t) / 15.0f));
            th.screen_y     = disp_h * (0.20f + 0.50f * (static_cast<float>(t % 4) / 3.0f));
        } else {
            // 视野外（背后 -Z 与大角度侧翼），压测屏外椭圆形雷达方向箭头
            th.on_screen    = false;
            th.world_pos[0] = std::cos(angle) * th.distance_m;
            th.world_pos[1] = 1.5f;
            th.world_pos[2] = -std::fabs(std::sin(angle)) * th.distance_m - 5.0f;
            th.screen_x     = disp_w * 0.5f + std::cos(angle) * disp_w * 1.2f;
            th.screen_y     = disp_h * 0.5f + std::sin(angle) * disp_h * 1.2f;
        }
    }

    // ---- 16 把地面空弹支援武器标记 ----
    snap.empty_weapon_count = 16;
    static constexpr const char* kEmptyWeaponNames[4] = {
        "EAT-17 一次性反坦克筒", "MLS-4X 突击兵导弹箱", "AMW-20 尖峰重狙", "RS-422 磁轨炮"
    };
    for (int e = 0; e < 16; ++e) {
        EmptySupportWeaponItem& ew = snap.empty_weapons[e];
        ew.unit_ref     = 0x700000ULL + static_cast<std::uint64_t>(e);
        ew.item_hash    = (e % 4 == 2) ? 0xB814EECE17533BC4ULL : (0x910000ULL + static_cast<std::uint64_t>(e));
        ew.distance_m   = 6.5f + static_cast<float>(e) * 3.1f;
        ew.on_screen    = (e < 14);
        ew.world_pos[0] = -18.0f + static_cast<float>(e) * 2.4f;
        ew.world_pos[1] = -0.8f;
        ew.world_pos[2] = ew.on_screen ? ew.distance_m : -ew.distance_m;
        ew.screen_x     = disp_w * (0.12f + 0.76f * (static_cast<float>(e) / 15.0f));
        ew.screen_y     = disp_h * (0.62f + 0.22f * static_cast<float>(e % 3) * 0.5f);
        CopyUtf8Safe(ew.name_zh, kEmptyWeaponNames[e % 4]);
    }
}

// ============================================================================
// 构造场景 2：极端异常畸形快照
// (hp_max=0 防除零、NaN/Inf 污染输入、超长截断 UTF-8 昵称、相机矩阵退化奇异值、越界计数)
// ============================================================================
void BuildPathologicalSnapshot(
    WorldHudFrameSnapshot& snap,
    Settings&              cfg,
    float                  disp_w,
    float                  disp_h,
    std::uint32_t          frame_idx) noexcept {
    BuildExtremeFullLoadSnapshot(snap, cfg, disp_w, disp_h, frame_idx);

    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();

    // 越界数组长度与非法枚举/槽位注入，检验渲染器是否做 clamp 边界防御
    snap.squad_count            = (frame_idx % 2u == 0u) ? 999 : -7;
    snap.threat_count           = (frame_idx % 2u == 0u) ? 9999 : -15;
    snap.empty_weapon_count     = (frame_idx % 2u == 0u) ? 9999 : -4;
    snap.enemy_breakdown_count  = (frame_idx % 2u == 0u) ? 9999 : -12;
    snap.qscan_count            = (frame_idx % 2u == 0u) ? 9999 : -20;
    snap.mvp_slot_index         = (frame_idx % 3u == 0u) ? 99 : ((frame_idx % 3u == 1u) ? -99 : 0);
    snap.kill_mvp_slot          = (frame_idx % 2u == 0u) ? 88 : -77;
    snap.heavy_mvp_slot         = (frame_idx % 2u == 0u) ? -66 : 55;
    snap.mvp_show_remaining_sec = (frame_idx % 4u == 0u) ? qnan : 99999.0f;
    snap.closest_threat_m       = (frame_idx % 2u == 0u) ? -0.0f : qnan;
    snap.camera_pos[0]          = qnan;
    snap.camera_fwd[0]          = 0.0f;
    snap.camera_fwd[1]          = 0.0f;
    snap.camera_fwd[2]          = 0.0f;

    // 退化奇异相机矩阵轮换：
    // 0: 全零矩阵 (w == 0 除零陷阱)
    // 1: 全 1 秩亏奇异矩阵
    // 2: 含 NaN / Inf 损坏矩阵
    // 3: 极小接近次正规数 (1e-38f) 导致浮点溢出 Inf 陷阱
    snap.view_proj_valid = true;
    const std::uint32_t mat_mode = frame_idx % 4u;
    if (mat_mode == 0u) {
        std::memset(snap.view_proj, 0, sizeof(snap.view_proj));
    } else if (mat_mode == 1u) {
        for (float& v : snap.view_proj) v = 1.0f;
    } else if (mat_mode == 2u) {
        for (int k = 0; k < 16; ++k) {
            snap.view_proj[k] = (k % 3 == 0) ? qnan : ((k % 3 == 1) ? pinf : ninf);
        }
    } else {
        for (float& v : snap.view_proj) v = 1e-38f;
    }

    // 超长多字节中文 UTF-8 填满 63 字节并在末尾故意制造截断的多字节头 (0xE6, 0xB5)
    char long_utf8_64[64]{};
    const char* pattern = "超长极限UTF8潜兵昵称溢出压力边界测试冰羽绫纱整合包";
    std::size_t pos = 0;
    while (pos + 3 < sizeof(long_utf8_64)) {
        const std::size_t plen = std::strlen(pattern);
        const std::size_t take = std::min(plen, sizeof(long_utf8_64) - 3 - pos);
        if (take == 0) break;
        std::memcpy(long_utf8_64 + pos, pattern, take);
        pos += take;
    }
    long_utf8_64[61] = static_cast<char>(0xE6); // 半截 3 字节 UTF-8 引导字节
    long_utf8_64[62] = static_cast<char>(0xB5);
    long_utf8_64[63] = '\0';

    for (int i = 0; i < 4; ++i) {
        SquadMemberSnapshot& m = snap.squad[i];
        m.valid      = true;
        m.slot_index = (i == 0) ? -3 : (i == 3 ? 88 : i);
        std::memcpy(m.name_utf8, long_utf8_64, sizeof(m.name_utf8));

        // 严格防除零与 NaN 血量/护盾/体力/弹匣上限
        m.hp_max        = (i == 0) ? 0.0f : (i == 1 ? -125.0f : (i == 2 ? qnan : 1e-39f));
        m.hp            = (i == 0) ? 125.0f : (i == 1 ? -50.0f : (i == 2 ? pinf : 999999.0f));
        m.shield_max    = 0.0f;
        m.shield        = (i % 2 == 0) ? 100.0f : qnan;
        m.stamina_ratio = (i == 0) ? qnan : (i == 1 ? -99.0f : pinf);
        m.stims         = -5;
        m.stims_max     = 0;
        m.grenades      = 999;
        m.grenades_max  = 0;

        m.primary.mag_capacity    = 0;
        m.primary.max_mags        = 0;
        m.primary.rounds_in_mag   = -10;
        m.primary.chambered_round = 99;
        m.primary.heat_ratio      = (i % 2 == 0) ? qnan : pinf;

        m.support.mag_capacity    = 0;
        m.support.max_mags        = -1;
        m.support.heat_ratio      = -5.0f;

        m.backpack.charges_max    = 0;
        m.backpack.charges_current= (i == 0) ? -3 : 9999;
        m.backpack.ratio          = qnan;
        m.backpack.cooldown_ratio = pinf;

        for (auto& st : m.stratagems) {
            st.cooldown_total     = 0.0f;
            st.cooldown_remaining = (i % 2 == 0) ? qnan : -10.0f;
            st.charges_max        = 0;
        }
    }

    for (int t = 0; t < 32; ++t) {
        ProximityThreatItem& th = snap.threats[t];
        th.hp_max       = (t % 2 == 0) ? 0.0f : -100.0f;
        th.hp           = (t % 3 == 0) ? qnan : 5000.0f;
        th.distance_m   = (t % 4 == 0) ? 0.0f : (t % 4 == 1 ? -25.0f : (t % 4 == 2 ? qnan : pinf));
        th.world_pos[0] = (t % 3 == 0) ? 0.0f : (t % 3 == 1 ? 1e30f : qnan);
        th.world_pos[1] = (t % 3 == 0) ? 0.0f : -1e30f;
        th.world_pos[2] = 0.0f;
        th.screen_x     = (t % 2 == 0) ? qnan : 1e20f;
        th.screen_y     = (t % 2 == 0) ? pinf : -1e20f;
    }

    for (int e = 0; e < 16; ++e) {
        EmptySupportWeaponItem& ew = snap.empty_weapons[e];
        ew.distance_m   = (e % 2 == 0) ? 0.0f : qnan;
        ew.screen_x     = (e % 2 == 0) ? ninf : 0.0f;
        ew.screen_y     = (e % 2 == 0) ? qnan : 0.0f;
        ew.world_pos[0] = qnan;
        ew.world_pos[1] = pinf;
        ew.world_pos[2] = 0.0f;
    }

    for (int q = 0; q < 15; ++q) {
        QScanTargetItem& qt = snap.qscan_targets[q];
        qt.hp_max        = (q % 2 == 0) ? 0.0f : -50.0f;
        qt.hp           = (q % 3 == 0) ? qnan : pinf;
        qt.distance_m   = (q % 2 == 0) ? qnan : -99.0f;
        qt.head_offset_z = (q % 3 == 0) ? qnan : 1e20f;
        qt.screen_x     = (q % 2 == 0) ? qnan : 1e25f;
        qt.screen_y     = (q % 2 == 0) ? ninf : -1e25f;
        qt.world_pos[0] = (q % 2 == 0) ? qnan : 1e30f;
    }
}

// ============================================================================
// 自检桩绘制器（仅当 --self-test 且业务 UI 模块尚未落盘时验证测试台自身管线）
// ============================================================================
void DrawSelfTestProbeHud(
    ImDrawList*                  dl,
    const WorldHudFrameSnapshot& snap,
    float                        /*disp_w*/,
    float                        disp_h) noexcept {
    const float scale = disp_h / 1080.0f;
    const ImVec2 p0(36.0f * scale, disp_h - 220.0f * scale);
    const ImVec2 p1(420.0f * scale, disp_h - 40.0f * scale);
    dl->PushClipRect(p0, p1, true);
    dl->AddRectFilled(p0, p1, IM_COL32(18, 22, 28, 220));
    dl->AddText(ImVec2(p0.x + 12.0f * scale, p0.y + 12.0f * scale),
                IM_COL32(255, 227, 13, 255),
                "冰羽绫纱无头渲染测试台自检 - C4炸药 x3");
    if (snap.squad[0].hp_max > 0.0f && std::isfinite(snap.squad[0].hp) && std::isfinite(snap.squad[0].hp_max)) {
        const float r = std::clamp(snap.squad[0].hp / snap.squad[0].hp_max, 0.0f, 1.0f);
        dl->AddRectFilled(
            ImVec2(p0.x + 12.0f * scale, p0.y + 44.0f * scale),
            ImVec2(p0.x + (12.0f + 320.0f * r) * scale, p0.y + 56.0f * scale),
            IM_COL32(61, 220, 151, 255));
    }
    dl->PopClipRect();
}

// ============================================================================
// 单组 (分辨率 x 快照模式) 10,000 帧执行与统计引擎
// ============================================================================
struct BenchmarkResult {
    const char*   scenario_name = "";
    int           width         = 0;
    int           height        = 0;
    std::uint32_t frames        = 0;
    double        avg_ms        = 0.0;
    double        p50_ms        = 0.0;
    double        p99_ms        = 0.0;
    double        max_ms        = 0.0;
    std::uint32_t last_vtx_cnt  = 0;
    std::uint32_t last_idx_cnt  = 0;
    std::uint32_t last_cmd_cnt  = 0;
    std::uint64_t stack_leaks   = 0;
    std::uint64_t nan_vertices  = 0;
    std::uint64_t idx_overflows = 0;
    std::uint64_t steady_allocs = 0;
    bool          passed        = false;
};

[[nodiscard]] std::uint64_t ValidateDrawListCmdIndicesHeadless(
    const ImDrawList* dl,
    bool allow_vtx_offset,
    bool full_element_scan = true) noexcept {
    if (!dl) return 1u;
    std::uint64_t errs = 0u;
    const std::size_t vtx_sz = static_cast<std::size_t>(std::max(0, dl->VtxBuffer.Size));
    const std::size_t idx_sz = static_cast<std::size_t>(std::max(0, dl->IdxBuffer.Size));
    if (!allow_vtx_offset && sizeof(ImDrawIdx) == 2 && vtx_sz > 65536u) {
        ++errs;
    }
    for (int ci = 0; ci < dl->CmdBuffer.Size; ++ci) {
        const ImDrawCmd& pcmd = dl->CmdBuffer[ci];
        if (pcmd.UserCallback || pcmd.ElemCount == 0u) continue;
        if ((pcmd.ElemCount % 3u) != 0u) {
            ++errs;
            continue;
        }
        if (!allow_vtx_offset && pcmd.VtxOffset != 0u) {
            ++errs;
        }
        const std::size_t idx_off = static_cast<std::size_t>(pcmd.IdxOffset);
        const std::size_t elem_n  = static_cast<std::size_t>(pcmd.ElemCount);
        if (idx_off > idx_sz || elem_n > (idx_sz - idx_off)) {
            ++errs;
            continue;
        }
        if (full_element_scan) {
            for (std::size_t k = 0u; k < elem_n; ++k) {
                const std::size_t raw_idx = static_cast<std::size_t>(dl->IdxBuffer.Data[idx_off + k]);
                const std::size_t v_idx   = raw_idx + static_cast<std::size_t>(pcmd.VtxOffset);
                if (v_idx >= vtx_sz || (!allow_vtx_offset && sizeof(ImDrawIdx) == 2 && v_idx > 65535u)) {
                    ++errs;
                    break;
                }
            }
        }
    }
    return errs;
}

template <typename DrawCallbackFn>
BenchmarkResult RunHeadless10kFrames(
    const char*    scenario_name,
    int            width,
    int            height,
    bool           pathological_mode,
    bool           require_perf_under_015ms,
    std::uint32_t  total_frames,
    DrawCallbackFn&& draw_hud_fn) {
    BenchmarkResult res{};
    res.scenario_name = scenario_name;
    res.width         = width;
    res.height        = height;
    res.frames        = total_frames;

    LARGE_INTEGER qpc_freq{};
    ::QueryPerformanceFrequency(&qpc_freq);
    const double ticks_to_ms = 1000.0 / static_cast<double>(qpc_freq.QuadPart);

    std::vector<double> frame_times_ms;
    frame_times_ms.reserve(total_frames);

    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
    io.DeltaTime   = 1.0f / 120.0f;

    WorldHudFrameSnapshot snap{};
    Settings              cfg{};

    const std::uint64_t alloc_before_cpp   = g_cpp_heap_alloc_count.load(std::memory_order_relaxed);
    const std::uint64_t alloc_before_imgui = g_imgui_alloc_count.load(std::memory_order_relaxed);

    double total_callback_ms = 0.0;

    for (std::uint32_t f = 0; f < total_frames; ++f) {
        if (pathological_mode) {
            BuildPathologicalSnapshot(
                snap, cfg, static_cast<float>(width), static_cast<float>(height), f);
        } else {
            BuildExtremeFullLoadSnapshot(
                snap, cfg, static_cast<float>(width), static_cast<float>(height), f);
        }

        // 同时覆盖 AllowVtxOffset 关闭 (偶帧) 与开启 (奇帧) 两种后端模式
        const bool frame_allow_vtx_offset = ((f & 1u) != 0u);
        if (frame_allow_vtx_offset) {
            io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
        } else {
            io.BackendFlags &= ~ImGuiBackendFlags_RendererHasVtxOffset;
        }

        ImGui::NewFrame();
        ImDrawList* dl = ImGui::GetBackgroundDrawList();

        // 测试台自身在预热期 (f == 0) 预留测试画布缓冲容量，使 f >= 10u 的稳态堆分配审计严格只捕获业务渲染器自身的堆分配
        // （业务渲染器禁止直接调用宿主 reserve 已在门禁 1K-1 使用独立 fresh_dl 严格校验）
        if (f == 0u) {
            dl->VtxBuffer.reserve(65536);
            dl->IdxBuffer.reserve(196608);
            dl->CmdBuffer.reserve(256);
            dl->_Path.reserve(128);
        }

        const int init_clip_depth = dl->_ClipRectStack.Size;
        const int init_tex_depth  = dl->_TextureIdStack.Size;

        // 前 10 帧预热顶点数缓冲池；第 10 帧起严格开启零堆分配监控
        if (f >= 10u) {
            g_audit_heap_allocs.store(true, std::memory_order_relaxed);
        }

        LARGE_INTEGER t0{}, t1{};
        ::QueryPerformanceCounter(&t0);

        draw_hud_fn(dl, snap, cfg, static_cast<float>(width), static_cast<float>(height), 1.0f / 120.0f);

        ::QueryPerformanceCounter(&t1);
        g_audit_heap_allocs.store(false, std::memory_order_relaxed);

        const double dt_ms = static_cast<double>(t1.QuadPart - t0.QuadPart) * ticks_to_ms;
        total_callback_ms += dt_ms;
        frame_times_ms.push_back(dt_ms);

        // 断言 (a): 检查 _ClipRectStack 与 _TextureIdStack 是否严格平衡恢复初始深度
        if (dl->_ClipRectStack.Size != init_clip_depth || dl->_TextureIdStack.Size != init_tex_depth) {
            ++res.stack_leaks;
            if (res.stack_leaks == 1u) {
                std::fprintf(stderr,
                    "[错误] 栈泄漏! 场景=%s 帧=%u ClipStack(%d -> %d) TexStack(%d -> %d)\n",
                    scenario_name, f,
                    init_clip_depth, dl->_ClipRectStack.Size,
                    init_tex_depth, dl->_TextureIdStack.Size);
            }
            // 恢复栈以防后续 ImGui::Render 崩溃
            while (dl->_ClipRectStack.Size > init_clip_depth) dl->PopClipRect();
            while (dl->_TextureIdStack.Size > init_tex_depth) dl->PopTextureID();
        }

        // 断言 (b): 扫描所有生成的顶点坐标与 UV，严禁任何 NaN / Inf
        const int vtx_count = dl->VtxBuffer.Size;
        const ImDrawVert* vtx_ptr = dl->VtxBuffer.Data;
        for (int vi = 0; vi < vtx_count; ++vi) {
            const ImDrawVert& v = vtx_ptr[vi];
            if (!std::isfinite(v.pos.x) || !std::isfinite(v.pos.y) ||
                !std::isfinite(v.uv.x) || !std::isfinite(v.uv.y)) {
                ++res.nan_vertices;
                if (res.nan_vertices == 1u) {
                    std::fprintf(stderr,
                        "[错误] 发现 NaN/Inf 非法顶点! 场景=%s 帧=%u 顶点#%d pos=(%f, %f) uv=(%f, %f)\n",
                        scenario_name, f, vi,
                        static_cast<double>(v.pos.x), static_cast<double>(v.pos.y),
                        static_cast<double>(v.uv.x), static_cast<double>(v.uv.y));
                }
            }
        }

        // 遍历每条 ImDrawCmd 校验索引跨度、顶点下标不越界且闭口模式 (AllowVtxOffset=false) 下标 <= 65535
        res.idx_overflows += ValidateDrawListCmdIndicesHeadless(
            dl, frame_allow_vtx_offset, /*full_element_scan=*/(f < 64u));

        res.last_vtx_cnt = static_cast<std::uint32_t>(dl->VtxBuffer.Size);
        res.last_idx_cnt = static_cast<std::uint32_t>(dl->IdxBuffer.Size);
        res.last_cmd_cnt = static_cast<std::uint32_t>(dl->CmdBuffer.Size);

        ImGui::Render();
    }
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;

    const std::uint64_t cpp_allocs   = g_cpp_heap_alloc_count.load(std::memory_order_relaxed) - alloc_before_cpp;
    const std::uint64_t imgui_allocs = g_imgui_alloc_count.load(std::memory_order_relaxed) - alloc_before_imgui;
    res.steady_allocs = cpp_allocs + imgui_allocs;

    std::sort(frame_times_ms.begin(), frame_times_ms.end());
    res.avg_ms = total_callback_ms / static_cast<double>(total_frames);
    res.p50_ms = frame_times_ms[total_frames / 2u];
    res.p99_ms = frame_times_ms[static_cast<std::size_t>(total_frames * 0.99)];
    res.max_ms = frame_times_ms.back();

    const bool non_empty_ok = pathological_mode ? true : (res.last_vtx_cnt >= 24u);
    const bool perf_ok      = (!require_perf_under_015ms) || (res.avg_ms < 0.15);

    res.passed = (res.stack_leaks == 0u) &&
                 (res.nan_vertices == 0u) &&
                 (res.idx_overflows == 0u) &&
                 (res.steady_allocs == 0u) &&
                 non_empty_ok &&
                 perf_ok;

    std::printf(
        "  [%s] %-26s %4dx%-4d | %5u帧 | 平均: %.4f ms (P50: %.4f, P99: %.4f, Max: %.4f) | "
        "顶点: %5u 批次: %2u | 栈泄漏: %llu NaN顶点: %llu 稳态堆分配: %llu\n",
        res.passed ? "通过" : "失败",
        scenario_name,
        width, height,
        total_frames,
        res.avg_ms, res.p50_ms, res.p99_ms, res.max_ms,
        res.last_vtx_cnt, res.last_cmd_cnt,
        static_cast<unsigned long long>(res.stack_leaks),
        static_cast<unsigned long long>(res.nan_vertices),
        static_cast<unsigned long long>(res.steady_allocs));

    return res;
}

} // namespace

int main(int argc, char** argv) {
    ::SetConsoleOutputCP(CP_UTF8);
    {
        PROCESS_POWER_THROTTLING_STATE proc_throttle{};
        proc_throttle.Version     = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
        proc_throttle.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
        proc_throttle.StateMask   = 0u;
        (void)::SetProcessInformation(
            ::GetCurrentProcess(), ProcessPowerThrottling, &proc_throttle, sizeof(proc_throttle));

        THREAD_POWER_THROTTLING_STATE th_throttle{};
        th_throttle.Version     = THREAD_POWER_THROTTLING_CURRENT_VERSION;
        th_throttle.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
        th_throttle.StateMask   = 0u;
        (void)::SetThreadInformation(
            ::GetCurrentThread(), ThreadPowerThrottling, &th_throttle, sizeof(th_throttle));
    }
    (void)::SetPriorityClass(::GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    (void)::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_HIGHEST);

    bool self_test_mode = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--self-test") == 0) {
            self_test_mode = true;
        }
    }

    std::printf("================================================================================\n");
    std::printf("  冰羽绫纱整合包 无背景极简透明版 (Build b26568081) — Dear ImGui 1.91 离屏 10,000 帧基准测试台\n");
    std::printf("  ImGui 版本: %s | sizeof(ImDrawVert)=%zu | sizeof(ImDrawIdx)=%zu\n",
                IMGUI_VERSION, sizeof(ImDrawVert), sizeof(ImDrawIdx));
    std::printf("================================================================================\n");

    PVOID veh_handle = ::AddVectoredExceptionHandler(1, &HeadlessVehWatcher);

    // 1. 初始化真实的 Dear ImGui 1.91 上下文与简体中文字体图集
    IMGUI_CHECKVERSION();
    ImGui::SetAllocatorFunctions(&ImGuiTrackedAlloc, &ImGuiTrackedFree, nullptr);
    ImGuiContext* ctx = ImGui::CreateContext();
    if (!ctx) {
        std::fprintf(stderr, "[致命错误] 无法创建 Dear ImGui 上下文!\n");
        return 1;
    }

    ImGuiIO& io    = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;

    // 优先加载系统微软雅黑常用简体中文字库，使所有中文昵称/武器名/敌人名生成真实 glyph 顶点
    ImFont* loaded_font = nullptr;
    const DWORD font_attr = ::GetFileAttributesA("C:\\Windows\\Fonts\\msyh.ttc");
    if (font_attr != INVALID_FILE_ATTRIBUTES) {
        ImFontConfig font_cfg{};
        font_cfg.FontNo = 0;
        loaded_font = io.Fonts->AddFontFromFileTTF(
            "C:\\Windows\\Fonts\\msyh.ttc",
            18.0f,
            &font_cfg,
            io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
    }
    if (!loaded_font) {
        loaded_font = io.Fonts->AddFontDefault();
    }

    unsigned char* font_pixels = nullptr;
    int            font_w      = 0;
    int            font_h      = 0;
    io.Fonts->GetTexDataAsRGBA32(&font_pixels, &font_w, &font_h);
    io.Fonts->SetTexID(static_cast<ImTextureID>(0x1001ULL));
    std::printf("[初始化] 离屏字体图集光栅化完成: %dx%d RGBA32 (%s)\n",
                font_w, font_h,
                (font_attr != INVALID_FILE_ATTRIBUTES) ? "微软雅黑简体中文字符集" : "内置默认字符集");

#if !(IF_HAS_SQUAD_HUD && IF_HAS_KILL_MARKERS_HUD)
    if (!self_test_mode) {
        std::fprintf(stderr,
            "[等待集成] UI 模块尚未全部落盘 (squad_hud=%d, kill_and_markers_hud=%d)。\n"
            "           可使用 --self-test 验证离屏 ImGui 1.91 基准测试台基础设施。\n",
            IF_HAS_SQUAD_HUD, IF_HAS_KILL_MARKERS_HUD);
        ImGui::DestroyContext(ctx);
        if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
        return 2;
    }

    std::printf("[自检模式] 正在对离屏 ImGui 1.91 测试管线执行 1080p/1440p/4K x 10,000 帧自检...\n");
    const int kResolutions[3][2] = {{1920, 1080}, {2560, 1440}, {3840, 2160}};
    bool all_ok = true;
    for (const auto& res_pair : kResolutions) {
        const auto r1 = RunHeadless10kFrames(
            "自检桩-满载快照", res_pair[0], res_pair[1], false, (res_pair[0] == 3840), 10000u,
            [](ImDrawList* dl, const WorldHudFrameSnapshot& s, const Settings&, float w, float h, float) {
                DrawSelfTestProbeHud(dl, s, w, h);
            });
        const auto r2 = RunHeadless10kFrames(
            "自检桩-畸形快照", res_pair[0], res_pair[1], true, false, 10000u,
            [](ImDrawList* dl, const WorldHudFrameSnapshot& s, const Settings&, float w, float h, float) {
                DrawSelfTestProbeHud(dl, s, w, h);
            });
        all_ok = all_ok && r1.passed && r2.passed;
    }

    ImGui::DestroyContext(ctx);
    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);

    const std::uint64_t im_asserts = icefeather::test_detail::g_imgui_assert_failures.load();
    const std::uint64_t veh_errs   = g_veh_exception_count.load();
    if (im_asserts > 0 || veh_errs > 0) all_ok = false;

    std::printf("[自检结果] %s (IM_ASSERT=%llu, VEH异常=%llu)\n",
                all_ok ? "全部通过" : "存在失败",
                static_cast<unsigned long long>(im_asserts),
                static_cast<unsigned long long>(veh_errs));
    return all_ok ? 0 : 1;
#else
    if (self_test_mode) {
        std::printf("[自检模式] 正在对离屏 ImGui 1.91 测试管线执行 1080p/1440p/4K x 10,000 帧自检...\n");
        const int kResolutions[3][2] = {{1920, 1080}, {2560, 1440}, {3840, 2160}};
        bool self_ok = true;
        for (const auto& res_pair : kResolutions) {
            const auto r1 = RunHeadless10kFrames(
                "自检桩-满载快照", res_pair[0], res_pair[1], false, (res_pair[0] == 3840), 10000u,
                [](ImDrawList* dl, const WorldHudFrameSnapshot& s, const Settings&, float w, float h, float) {
                    DrawSelfTestProbeHud(dl, s, w, h);
                });
            self_ok = self_ok && r1.passed;
        }
        ImGui::DestroyContext(ctx);
        if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
        return self_ok ? 0 : 1;
    }

    std::printf("[正式门禁] 已绑定 SquadHudRenderer + KillAndMarkersHudRenderer，开始全量离屏压测...\n");

    SquadHudRenderer          squad_hud{};
    KillAndMarkersHudRenderer kill_markers_hud{};

    // 步骤 1: 验证原版 R24/R6.8 四大核心确定性契约门禁
    //   1A: HasWork 空闲跳过与 00 页子开关串联契约
    //   1B: ESC / 模组设置菜单零遮挡自动避让 & 按住 Tab 透视预览契约
    //   1C: kill_hud_hidden_by_key (F12/F6..F11) 热键显隐契约
    //   1D: 内置 R24 中英双语敌种词典 (TranslateEnemyName) 精确映射契约
    {
        WorldHudFrameSnapshot probe_snap{};
        Settings              probe_cfg{};
        BuildExtremeFullLoadSnapshot(probe_snap, probe_cfg, 1920.0f, 1080.0f, 0u);

        const bool work_in_mission      = squad_hud.HasWork(probe_snap, probe_cfg);
        const bool kill_work_in_mission = kill_markers_hud.HasWork(probe_snap, probe_cfg);

        probe_snap.phase                  = GamePhase::ShipBridge;
        probe_snap.mvp_show_remaining_sec = 0.0f; // 正常空闲舰桥（非结算10s MVP尾显窗口）
        probe_cfg.master.hide_in_bridge   = true;
        const bool work_in_bridge         = squad_hud.HasWork(probe_snap, probe_cfg);
        const bool kill_work_in_bridge    = kill_markers_hud.HasWork(probe_snap, probe_cfg);

        probe_snap.phase = GamePhase::InMission;
        probe_cfg.master.enabled = false;
        const bool work_when_disabled      = squad_hud.HasWork(probe_snap, probe_cfg);
        const bool kill_work_when_disabled = kill_markers_hud.HasWork(probe_snap, probe_cfg);
        probe_cfg.master.enabled = true;

        // 校验 00 页子模块开关 mod_squad=false & qscan=false 时 SquadHud 彻底休眠
        Settings sub_off_cfg = probe_cfg;
        sub_off_cfg.master.mod_squad = false;
        sub_off_cfg.qscan.enabled    = false;
        const bool work_when_mod_squad_off = squad_hud.HasWork(probe_snap, sub_off_cfg);

        if (!work_in_mission || !kill_work_in_mission ||
            work_in_bridge || kill_work_in_bridge ||
            work_when_disabled || kill_work_when_disabled ||
            work_when_mod_squad_off) {
            std::fprintf(stderr,
                "[错误] 门禁 1A (HasWork/00页子开关) 失败! squad(Mission=%d Bridge=%d Dis=%d ModOff=%d) kill(Mission=%d Bridge=%d Dis=%d)\n",
                work_in_mission ? 1 : 0, work_in_bridge ? 1 : 0, work_when_disabled ? 1 : 0, work_when_mod_squad_off ? 1 : 0,
                kill_work_in_mission ? 1 : 0, kill_work_in_bridge ? 1 : 0, kill_work_when_disabled ? 1 : 0);
            ImGui::DestroyContext(ctx);
            if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
            return 3;
        }
        std::printf("[门禁 1A] HasWork 空闲跳过与 00 页子开关校验通过\n");

        // 门禁 1B: ESC / 模组设置菜单打开时松开 Tab 零遮挡避让（即使开启 preview_mock_data 也严格 0 顶点）+ 按住 Tab 透视预览激活
        probe_snap.in_pause_or_mod_menu    = true;
        probe_snap.tab_held                = false;
        probe_cfg.squad.preview_mock_data  = true;

        const bool menu_no_tab_squad_work = squad_hud.HasWork(probe_snap, probe_cfg);
        const bool menu_no_tab_kill_work  = kill_markers_hud.HasWork(probe_snap, probe_cfg);

        io.DisplaySize = ImVec2(1920.0f, 1080.0f);
        io.DeltaTime   = 1.0f / 120.0f;
        ImGui::NewFrame();
        ImDrawList* dl_menu = ImGui::GetBackgroundDrawList();
        const int vtx_before_menu = dl_menu->VtxBuffer.Size;
        squad_hud.Render(dl_menu, 1920.0f, 1080.0f, 1.0f / 120.0f, probe_snap, probe_cfg);
        kill_markers_hud.Render(dl_menu, 1920.0f, 1080.0f, 1.0f / 120.0f, probe_snap, probe_cfg);
        const int vtx_menu_hidden = dl_menu->VtxBuffer.Size - vtx_before_menu;
        ImGui::Render();

        // 在菜单内按住 Tab 键 -> 透视预览必须立即激活并输出顶点
        probe_snap.tab_held = true;
        const bool menu_tab_squad_work = squad_hud.HasWork(probe_snap, probe_cfg);
        const bool menu_tab_kill_work  = kill_markers_hud.HasWork(probe_snap, probe_cfg);

        ImGui::NewFrame();
        ImDrawList* dl_tab = ImGui::GetBackgroundDrawList();
        const int vtx_before_tab = dl_tab->VtxBuffer.Size;
        squad_hud.Render(dl_tab, 1920.0f, 1080.0f, 1.0f / 120.0f, probe_snap, probe_cfg);
        kill_markers_hud.Render(dl_tab, 1920.0f, 1080.0f, 1.0f / 120.0f, probe_snap, probe_cfg);
        const int vtx_tab_preview = dl_tab->VtxBuffer.Size - vtx_before_tab;
        ImGui::Render();

        if (menu_no_tab_squad_work || menu_no_tab_kill_work || vtx_menu_hidden != 0 ||
            !menu_tab_squad_work || !menu_tab_kill_work || vtx_tab_preview < 64) {
            std::fprintf(stderr,
                "[错误] 门禁 1B (ESC菜单避让 & Tab透视预览) 失败! 松开Tab(squad=%d kill=%d vtx=%d) 按住Tab(squad=%d kill=%d vtx=%d)\n",
                menu_no_tab_squad_work ? 1 : 0, menu_no_tab_kill_work ? 1 : 0, vtx_menu_hidden,
                menu_tab_squad_work ? 1 : 0, menu_tab_kill_work ? 1 : 0, vtx_tab_preview);
            ImGui::DestroyContext(ctx);
            if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
            return 4;
        }
        std::printf("[门禁 1B] ESC/模组设置菜单零遮挡避让(0顶点) & 按住 Tab 透视预览(%d顶点) 校验通过\n", vtx_tab_preview);

        // 门禁 1C: kill_hud_hidden_by_key 热键切换隐藏面板校验
        probe_snap.in_pause_or_mod_menu   = false;
        probe_snap.tab_held               = false;
        probe_cfg.squad.preview_mock_data = false;

        ImGui::NewFrame();
        ImDrawList* dl_k_vis = ImGui::GetBackgroundDrawList();
        const int vtx_k0 = dl_k_vis->VtxBuffer.Size;
        kill_markers_hud.RenderKillPanel(dl_k_vis, 1920.0f, 1080.0f, probe_snap, probe_cfg);
        const int vtx_kill_shown = dl_k_vis->VtxBuffer.Size - vtx_k0;
        ImGui::Render();

        probe_snap.kill_hud_hidden_by_key = true;
        ImGui::NewFrame();
        ImDrawList* dl_k_hid = ImGui::GetBackgroundDrawList();
        const int vtx_k1 = dl_k_hid->VtxBuffer.Size;
        kill_markers_hud.RenderKillPanel(dl_k_hid, 1920.0f, 1080.0f, probe_snap, probe_cfg);
        const int vtx_kill_hidden = dl_k_hid->VtxBuffer.Size - vtx_k1;
        ImGui::Render();

        if (vtx_kill_shown < 64 || vtx_kill_hidden != 0) {
            std::fprintf(stderr,
                "[错误] 门禁 1C (kill_hud_hidden_by_key) 失败! 正常显示顶点=%d, 热键隐藏后顶点=%d\n",
                vtx_kill_shown, vtx_kill_hidden);
            ImGui::DestroyContext(ctx);
            if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
            return 5;
        }
        std::printf("[门禁 1C] 击杀统计面板隐藏热键显隐校验通过 (显示=%d顶点 -> 热键隐藏=0顶点)\n", vtx_kill_shown);

        // 门禁 1D: 原版 R24 双语敌种词典精确映射校验
        char fb_zh[64]{};
        char fb_en[64]{};
        const char* bt_zh = KillAndMarkersHudRenderer::TranslateEnemyName(0x9E2E17F2CCCCAFDDULL, "", "", false, fb_zh);
        const char* bt_en = KillAndMarkersHudRenderer::TranslateEnemyName(0x9E2E17F2CCCCAFDDULL, "", "", true,  fb_en);
        if (std::strcmp(bt_zh, "吐酸泰坦") != 0 || std::strcmp(bt_en, "Bile Titan") != 0) {
            std::fprintf(stderr,
                "[错误] 门禁 1D (原版双语词典) 失败! 0x9E2E17F2CCCCAFDD -> zh='%s', en='%s'\n",
                bt_zh, bt_en);
            ImGui::DestroyContext(ctx);
            if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
            return 6;
        }
        std::printf("[门禁 1D] 原版 R24 敌种双语词典校验通过 (0x9E2E17F2CCCCAFDD -> '%s' / '%s')\n", bt_zh, bt_en);

        // 门禁 1E: 空主/副/支援武器槽零鬼影 + 多级 Mip2 实际命中校验
        {
            SquadHudTextures mip_probe_tex{};
            mip_probe_tex.native_icons_atlas_1024 = static_cast<ImTextureID>(0x2001ULL);
            mip_probe_tex.native_icons_atlas_mip1 = static_cast<ImTextureID>(0x2011ULL);
            mip_probe_tex.native_icons_atlas_mip2 = static_cast<ImTextureID>(0x2012ULL);
            mip_probe_tex.equipment_atlas_1024    = static_cast<ImTextureID>(0x2004ULL);
            mip_probe_tex.equipment_atlas_mip1    = static_cast<ImTextureID>(0x2014ULL);
            squad_hud.Reset();
            squad_hud.SetTextures(mip_probe_tex);

            Settings s_cfg{};
            s_cfg.master.enabled              = true;
            s_cfg.master.mod_squad            = true;
            s_cfg.squad.enabled               = true;
            s_cfg.squad.show_teammates        = false;
            s_cfg.squad.preview_mock_data     = false;

            auto make_solo_snap = [](bool weapons_valid) {
                WorldHudFrameSnapshot s{};
                s.frame_seq        = 42u;
                s.mission_time_sec = 90.0f;
                s.phase            = GamePhase::InMission;
                s.squad_count      = 1;
                auto& m            = s.squad[0];
                m.valid            = true;
                m.is_local         = true;
                m.is_alive         = true;
                m.slot_index       = 0;
                m.peer_id          = 0x2026112801ULL;
                CopyUtf8Safe(m.name_utf8, "单兵空槽校验");
                m.hp               = 125.0f;
                m.hp_max           = 125.0f;
                m.stims            = 4;
                m.stims_max        = 4;
                m.grenades         = 4;
                m.grenades_max     = 4;
                m.backpack.valid   = false;
                // 故意填满脏残值，测试 valid==false 时绝不渲染任何武器图集命令
                m.primary.valid          = weapons_valid;
                m.primary.icon_kind      = WeaponIcon_AssaultRifle;
                m.primary.item_hash      = 0xA955C4EA6F6D4203ULL;
                m.primary.rounds_in_mag  = 99;
                m.primary.mag_capacity   = 99;
                m.primary.spare_mags     = 5;
                m.primary.max_mags       = 6;
                m.secondary.valid        = weapons_valid;
                m.secondary.icon_kind    = WeaponIcon_Pistol;
                m.secondary.item_hash    = 0x1215B58B789249D3ULL;
                m.secondary.rounds_in_mag = 99;
                m.secondary.mag_capacity = 99;
                m.secondary.spare_mags   = 5;
                m.secondary.max_mags     = 6;
                m.support.valid          = false;
                m.support.icon_kind      = WeaponIcon_Autocannon;
                m.support.item_hash      = 0xA8CFFB316F0B5C5FULL;
                m.support.rounds_in_mag  = 8;
                m.support.mag_capacity   = 10;
                return s;
            };

            auto run_solo_probe = [&](const WorldHudFrameSnapshot& s, int& out_vtx, int& out_equip_cmds, int& out_mip2_cmds) {
                io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                io.DeltaTime   = 1.0f / 60.0f;
                ImGui::NewFrame();
                ImDrawList* dl = ImGui::GetBackgroundDrawList();
                const int v0   = dl->VtxBuffer.Size;
                squad_hud.Render(dl, 1920.0f, 1080.0f, 1.0f / 60.0f, s, s_cfg);
                out_vtx        = dl->VtxBuffer.Size - v0;
                out_equip_cmds = 0;
                out_mip2_cmds  = 0;
                for (int ci = 0; ci < dl->CmdBuffer.Size; ++ci) {
                    const ImDrawCmd& c = dl->CmdBuffer[ci];
                    if (c.ElemCount == 0u) continue;
                    const ImTextureID t = c.GetTexID();
                    if (t == mip_probe_tex.equipment_atlas_1024 || t == mip_probe_tex.equipment_atlas_mip1) {
                        ++out_equip_cmds;
                    }
                    if (t == mip_probe_tex.native_icons_atlas_mip2) {
                        ++out_mip2_cmds;
                    }
                }
                ImGui::Render();
            };

            int vtx_empty = 0, equip_empty = 0, mip2_empty = 0;
            int vtx_valid = 0, equip_valid = 0, mip2_valid = 0;
            run_solo_probe(make_solo_snap(false), vtx_empty, equip_empty, mip2_empty);
            run_solo_probe(make_solo_snap(true),  vtx_valid, equip_valid, mip2_valid);

            if (equip_empty != 0 || vtx_empty >= vtx_valid || equip_valid <= 0 || mip2_valid <= 0) {
                std::fprintf(
                    stderr,
                    "[错误] 门禁 1E (空武器槽零鬼影 + Mip2命中) 失败! 空槽(equip_cmd=%d,vtx=%d) 有效槽(equip_cmd=%d,vtx=%d,mip2_cmd=%d)\n",
                    equip_empty, vtx_empty, equip_valid, vtx_valid, mip2_valid);
                ImGui::DestroyContext(ctx);
                if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                return 7;
            }
            std::printf(
                "[门禁 1E] 空主/副/支援武器槽零鬼影 (equip_cmd=0, vtx=%d < %d) & 多级Mip2命中 (mip2_cmd=%d) 校验通过\n",
                vtx_empty, vtx_valid, mip2_valid);
        }

        // 门禁 1F: 1280x800 (16:10) 画布零越界、零挤压与缩放居中校验
        {
            const float kW1610 = 1280.0f;
            const float kH1610 = 800.0f;
            WorldHudFrameSnapshot snap_1610{};
            Settings dummy_cfg{};
            BuildExtremeFullLoadSnapshot(snap_1610, dummy_cfg, kW1610, kH1610, 100u);
            snap_1610.ctrl_held = true;
            snap_1610.in_pause_or_mod_menu = false;
            snap_1610.qscan_count = 0; // 屏蔽全屏 3D QScan 敌标以精确量测左下小队卡片包络框

            const float test_scales[2] = {100.0f, 150.0f};
            for (float sc_pct : test_scales) {
                Settings cfg_1610{};
                cfg_1610.master.enabled       = true;
                cfg_1610.master.mod_squad     = true;
                cfg_1610.master.mod_kill      = true;
                cfg_1610.squad.enabled        = true;
                cfg_1610.squad.scale_pct      = sc_pct;
                cfg_1610.squad.scale          = sc_pct * 0.01f;
                cfg_1610.squad.show_teammates = true;
                cfg_1610.squad.show_stratagems = true;

                squad_hud.Reset();
                kill_markers_hud.Reset();
                io.DisplaySize = ImVec2(kW1610, kH1610);
                io.DeltaTime   = 1.0f / 60.0f;

                ImGui::NewFrame();
                ImDrawList* dl = ImGui::GetBackgroundDrawList();
                const int clip0 = dl->_ClipRectStack.Size;
                const int tex0  = dl->_TextureIdStack.Size;
                const int v0    = dl->VtxBuffer.Size;
                squad_hud.Render(dl, kW1610, kH1610, 1.0f / 60.0f, snap_1610, cfg_1610);
                const int v_after_squad = dl->VtxBuffer.Size;
                kill_markers_hud.Render(dl, kW1610, kH1610, 1.0f / 60.0f, snap_1610, cfg_1610);
                const int clip_leak = dl->_ClipRectStack.Size - clip0;
                const int tex_leak  = dl->_TextureIdStack.Size - tex0;

                float squad_max_x = -1e9f;
                float squad_max_y = -1e9f;
                bool  any_oob_or_nan = false;
                for (int vi = v0; vi < dl->VtxBuffer.Size; ++vi) {
                    const ImDrawVert& v = dl->VtxBuffer[vi];
                    if (!std::isfinite(v.pos.x) || !std::isfinite(v.pos.y) ||
                        !std::isfinite(v.uv.x) || !std::isfinite(v.uv.y)) {
                        any_oob_or_nan = true;
                        break;
                    }
                    if (vi < v_after_squad) {
                        squad_max_x = std::max(squad_max_x, v.pos.x);
                        squad_max_y = std::max(squad_max_y, v.pos.y);
                    }
                }
                for (int ci = 0; ci < dl->CmdBuffer.Size; ++ci) {
                    const ImDrawCmd& c = dl->CmdBuffer[ci];
                    if (c.ClipRect.x < -2.0f || c.ClipRect.y < -2.0f ||
                        c.ClipRect.z > kW1610 + 2.0f || c.ClipRect.w > kH1610 + 2.0f) {
                        any_oob_or_nan = true;
                        break;
                    }
                }
                ImGui::Render();

                const bool compact_ok = (sc_pct > 105.0f) || (squad_max_x < 640.0f && squad_max_y <= 765.0f);
                if (clip_leak != 0 || tex_leak != 0 || any_oob_or_nan || !compact_ok) {
                    std::fprintf(
                        stderr,
                        "[错误] 门禁 1F (1280x800 16:10 scale=%.0f%%) 失败! clip_leak=%d tex_leak=%d oob_nan=%d squad_max=(%.1f, %.1f)\n",
                        sc_pct, clip_leak, tex_leak, any_oob_or_nan ? 1 : 0, squad_max_x, squad_max_y);
                    ImGui::DestroyContext(ctx);
                    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                    return 8;
                }
            }
            std::printf("[门禁 1F] 1280x800 (16:10) 100%%/150%% 缩放零越界、零挤压与居中画布校验通过\n");
        }

        // 门禁 1G (P1-1): config::Get() 纯只读零写入 + PresentSettingsSeqLock 无锁快照发布/读取校验
        {
            Settings& mut = config::GetMutable();
            const Settings saved_backup = mut;
            mut.kill.text_opacity_pct = 135.0f;
            mut.kill.text_opacity     = 0.77f; // 故意留未同步派生值，验证 config::Get() 绝不偷写！
            const Settings& ro = config::Get();
            const bool get_is_pure_ro = (std::fabs(ro.kill.text_opacity - 0.77f) < 1e-5f);

            config::SyncDerivedFields(mut);
            config::PublishPresentSettings(mut);
            const Settings present_copy = config::ReadPresentSettingsSnapshot();
            const bool seqlock_ok = (std::fabs(present_copy.kill.text_opacity_pct - 135.0f) < 1e-4f) &&
                                    (std::fabs(present_copy.kill.text_opacity - 1.35f) < 1e-4f);

            mut = saved_backup;
            config::PublishPresentSettings(mut);
            if (!get_is_pure_ro || !seqlock_ok) {
                std::fprintf(stderr, "[错误] 门禁 1G (P1-1 config::Get 纯只读 & SeqLock) 失败! ro=%d seqlock=%d\n",
                             get_is_pure_ro ? 1 : 0, seqlock_ok ? 1 : 0);
                ImGui::DestroyContext(ctx);
                if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                return 9;
            }
            std::printf("[门禁 1G] P1-1 config::Get() 纯只读零写入 & SeqLock 无锁快照发布读取校验通过\n");
        }

        // 门禁 1H: 单人 1P 模式 (ncol == 1) + 5 行详细敌种 enemy_breakdown 渲染与文本提交校验
        {
            Settings k1p_cfg{};
            k1p_cfg.master.enabled            = true;
            k1p_cfg.master.mod_kill           = true;
            k1p_cfg.kill.enabled              = true;
            k1p_cfg.kill.show_team            = true;
            k1p_cfg.kill.show_total_kills     = true;
            k1p_cfg.kill.show_heavy_kills     = true;
            k1p_cfg.kill.show_heavy_breakdown = true;
            k1p_cfg.kill.opacity_pct          = 100.0f;
            k1p_cfg.kill.bg_opacity           = 1.0f;
            k1p_cfg.kill.text_opacity_pct     = 100.0f;
            k1p_cfg.kill.text_opacity         = 1.0f;

            auto make_1p_kill_snap = [](int breakdown_rows) {
                WorldHudFrameSnapshot s{};
                s.frame_seq        = 101u;
                s.mission_time_sec = 180.0f;
                s.phase            = GamePhase::InMission;
                s.squad_count      = 1;
                s.squad[0].valid   = true;
                s.squad[0].is_local = true;
                s.squad[0].is_alive = true;
                s.squad[0].slot_index = 0;
                CopyUtf8Safe(s.squad[0].name_utf8, "单人测试潜兵");
                s.kill_stats[0].valid          = true;
                s.kill_stats[0].slot_index     = 0;
                s.kill_stats[0].total_kills    = 48;
                s.kill_stats[0].heavy_kills    = 9;
                s.kill_stats[0].friendly_kills = 0;
                s.kill_stats[0].deaths         = 1;

                const char* kZh[5] = {"强袭虫", "喷吐泰坦", "穿刺虫", "猎手", "武斗虫"};
                const char* kEn[5] = {"Charger", "Bile Titan", "Impaler", "Hunter", "Warrior"};
                const std::uint64_t kHash[5] = {
                    0x1A7FCDFF98C664B0ULL, 0x9E2E17F2CCCCAFDDULL, 0xDCF8E74212FBEE3BULL,
                    0x3D0E03E2D574E1CAULL, 0x0599567911223344ULL
                };
                const int kCnt[5] = {4, 3, 2, 23, 16};
                s.enemy_breakdown_count = breakdown_rows;
                for (int r = 0; r < breakdown_rows; ++r) {
                    auto& er = s.enemy_breakdown[r];
                    er.valid         = true;
                    er.is_heavy      = (r < 3);
                    er.on_map        = true;
                    er.type_hash     = kHash[r];
                    er.total_kills   = kCnt[r];
                    er.slot_kills[0] = kCnt[r];
                    CopyUtf8Safe(er.name_zh, kZh[r]);
                    CopyUtf8Safe(er.name_en, kEn[r]);
                }
                return s;
            };

            auto run_kill_probe = [&](const WorldHudFrameSnapshot& s, const Settings& c,
                                      int& out_vtx, int& out_clip_leak, int& out_tex_leak, bool& out_finite) {
                io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                io.DeltaTime   = 1.0f / 60.0f;
                ImGui::NewFrame();
                ImDrawList* dl = ImGui::GetBackgroundDrawList();
                const int c0 = dl->_ClipRectStack.Size;
                const int t0 = dl->_TextureIdStack.Size;
                const int v0 = dl->VtxBuffer.Size;
                kill_markers_hud.Render(dl, 1920.0f, 1080.0f, 1.0f / 60.0f, s, c);
                out_vtx       = dl->VtxBuffer.Size - v0;
                out_clip_leak = dl->_ClipRectStack.Size - c0;
                out_tex_leak  = dl->_TextureIdStack.Size - t0;
                out_finite    = true;
                for (int vi = v0; vi < dl->VtxBuffer.Size; ++vi) {
                    const ImDrawVert& v = dl->VtxBuffer[vi];
                    if (!std::isfinite(v.pos.x) || !std::isfinite(v.pos.y) ||
                        !std::isfinite(v.uv.x) || !std::isfinite(v.uv.y)) {
                        out_finite = false;
                        break;
                    }
                }
                ImGui::Render();
            };

            kill_markers_hud.Reset();
            int vtx_0 = 0, cl0 = 0, tl0 = 0; bool fin0 = false;
            int vtx_5_team = 0, cl5a = 0, tl5a = 0; bool fin5a = false;
            int vtx_5_solo = 0, cl5b = 0, tl5b = 0; bool fin5b = false;

            run_kill_probe(make_1p_kill_snap(0), k1p_cfg, vtx_0, cl0, tl0, fin0);
            run_kill_probe(make_1p_kill_snap(5), k1p_cfg, vtx_5_team, cl5a, tl5a, fin5a);
            k1p_cfg.kill.show_team = false;
            run_kill_probe(make_1p_kill_snap(5), k1p_cfg, vtx_5_solo, cl5b, tl5b, fin5b);

            if (cl0 != 0 || tl0 != 0 || !fin0 ||
                cl5a != 0 || tl5a != 0 || !fin5a ||
                cl5b != 0 || tl5b != 0 || !fin5b ||
                vtx_5_team <= vtx_0 || vtx_5_team <= 200 ||
                vtx_5_solo <= vtx_0 || vtx_5_solo <= 200) {
                std::fprintf(
                    stderr,
                    "[错误] 门禁 1H (单人1P + 5行敌种明细) 失败! vtx0=%d, vtx5_team=%d, vtx5_solo=%d, leaks=(%d,%d,%d,%d)\n",
                    vtx_0, vtx_5_team, vtx_5_solo, cl5a, tl5a, cl5b, tl5b);
                ImGui::DestroyContext(ctx);
                if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                return 10;
            }
            std::printf("[门禁 1H] 单人 1P 模式 (ncol=1) + 5 行详细敌种明细渲染校验通过 (0行=%d顶点 -> 5行=%d/%d顶点)\n",
                        vtx_0, vtx_5_team, vtx_5_solo);
        }

        // 门禁 1I: heavy_notice_test_seq 上升沿触发原版重甲里程碑播报卡片并在非菜单态持续可见
        {
            Settings hn_cfg{};
            hn_cfg.master.enabled            = true;
            hn_cfg.master.mod_kill           = true;
            hn_cfg.master.hide_in_bridge     = true;
            hn_cfg.kill.enabled              = true;
            hn_cfg.kill.heavy_notice_enabled = true;

            WorldHudFrameSnapshot hn_snap{};
            hn_snap.phase                 = GamePhase::ShipBridge;
            hn_snap.in_pause_or_mod_menu  = false;
            hn_snap.tab_held              = false;
            hn_snap.heavy_notice_test_seq = 0u;

            kill_markers_hud.Reset();
            auto step_hn = [&](const WorldHudFrameSnapshot& s, float dt, int& out_vtx, int& out_leaks, bool& out_fin) {
                io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                io.DeltaTime   = dt;
                ImGui::NewFrame();
                ImDrawList* dl = ImGui::GetBackgroundDrawList();
                const int c0 = dl->_ClipRectStack.Size;
                const int t0 = dl->_TextureIdStack.Size;
                const int v0 = dl->VtxBuffer.Size;
                kill_markers_hud.Render(dl, 1920.0f, 1080.0f, dt, s, hn_cfg);
                out_vtx   = dl->VtxBuffer.Size - v0;
                out_leaks = (dl->_ClipRectStack.Size - c0) + (dl->_TextureIdStack.Size - t0);
                out_fin   = true;
                for (int vi = v0; vi < dl->VtxBuffer.Size; ++vi) {
                    const ImDrawVert& v = dl->VtxBuffer[vi];
                    if (!std::isfinite(v.pos.x) || !std::isfinite(v.pos.y)) {
                        out_fin = false;
                        break;
                    }
                }
                ImGui::Render();
            };

            int vtx_idle = 0, lk0 = 0; bool f0 = false;
            step_hn(hn_snap, 1.0f / 60.0f, vtx_idle, lk0, f0);

            // 菜单开启时触发 rising edge：须先遵守菜单避让（0 顶点），关闭菜单后立即弹出并持续可见
            hn_snap.heavy_notice_test_seq = 1u;
            hn_snap.in_pause_or_mod_menu  = true;
            int vtx_in_menu = 0, lk1 = 0; bool f1 = false;
            step_hn(hn_snap, 1.0f / 60.0f, vtx_in_menu, lk1, f1);

            hn_snap.in_pause_or_mod_menu  = false;
            int vtx_first = 0, lk2 = 0; bool f2 = false;
            step_hn(hn_snap, 1.0f / 60.0f, vtx_first, lk2, f2);

            bool sustained_visible = (vtx_first > 0);
            int  vtx_last = vtx_first;
            int  total_leaks = lk0 + lk1 + lk2;
            bool all_fin = f0 && f1 && f2;
            for (int f = 0; f < 10; ++f) {
                int v = 0, lk = 0; bool fin = false;
                step_hn(hn_snap, 0.2f, v, lk, fin); // 累计 2.0s < 5.0s hold
                vtx_last = v;
                total_leaks += lk;
                all_fin = all_fin && fin;
                if (v <= 0) sustained_visible = false;
            }

            if (vtx_idle != 0 || vtx_in_menu != 0 || vtx_first <= 0 || !sustained_visible || total_leaks != 0 || !all_fin) {
                std::fprintf(
                    stderr,
                    "[错误] 门禁 1I (heavy_notice_test_seq 重甲播报) 失败! idle=%d menu=%d first=%d last=%d leaks=%d fin=%d\n",
                    vtx_idle, vtx_in_menu, vtx_first, vtx_last, total_leaks, all_fin ? 1 : 0);
                ImGui::DestroyContext(ctx);
                if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                return 11;
            }
            std::printf("[门禁 1I] heavy_notice_test_seq 里程碑播报卡片校验通过 (菜单避让=0 -> 退菜单即显=%d顶点, +2.0s持续=%d顶点)\n",
                        vtx_first, vtx_last);
        }

        // 门禁 1J: test_toast_seq (kind 1..5) + 演示模式归一化坐标空弹标记 + 菜单避让/退菜单即显校验
        {
            Settings tt_cfg{};
            tt_cfg.master.enabled             = true;
            tt_cfg.master.mod_kill            = true;
            tt_cfg.master.mod_empty           = true;
            tt_cfg.master.hide_in_bridge      = true;
            tt_cfg.empty.enabled              = true;
            tt_cfg.empty.screen_marker_enabled = true;
            tt_cfg.empty.show_teammate_empty  = true;

            auto step_tt = [&](const WorldHudFrameSnapshot& s, int& out_vtx, int& out_leaks, bool& out_fin) {
                io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                io.DeltaTime   = 1.0f / 60.0f;
                ImGui::NewFrame();
                ImDrawList* dl = ImGui::GetBackgroundDrawList();
                const int c0 = dl->_ClipRectStack.Size;
                const int t0 = dl->_TextureIdStack.Size;
                const int v0 = dl->VtxBuffer.Size;
                kill_markers_hud.Render(dl, 1920.0f, 1080.0f, 1.0f / 60.0f, s, tt_cfg);
                out_vtx   = dl->VtxBuffer.Size - v0;
                out_leaks = (dl->_ClipRectStack.Size - c0) + (dl->_TextureIdStack.Size - t0);
                out_fin   = true;
                for (int vi = v0; vi < dl->VtxBuffer.Size; ++vi) {
                    const ImDrawVert& v = dl->VtxBuffer[vi];
                    if (!std::isfinite(v.pos.x) || !std::isfinite(v.pos.y)) {
                        out_fin = false;
                        break;
                    }
                }
                ImGui::Render();
            };

            // (1) test_toast_seq kind 1..5 逐项测试菜单避让 -> 退出菜单立即绘制
            bool toast_ok = true;
            for (std::uint8_t k = 1u; k <= 5u; ++k) {
                kill_markers_hud.Reset();
                WorldHudFrameSnapshot ts{};
                ts.phase                = GamePhase::ShipBridge;
                ts.in_pause_or_mod_menu = true;
                ts.tab_held             = false;
                ts.test_toast_seq       = static_cast<std::uint32_t>(k);
                ts.test_toast_kind      = k;
                std::snprintf(ts.test_toast_detail, sizeof(ts.test_toast_detail),
                              "模块自检 kind=%u 实时摘要", static_cast<unsigned>(k));

                int v_menu = 0, lk_m = 0; bool fm = false;
                step_tt(ts, v_menu, lk_m, fm);

                ts.in_pause_or_mod_menu = false;
                int v_show = 0, lk_s = 0; bool fs = false;
                step_tt(ts, v_show, lk_s, fs);

                if (v_menu != 0 || v_show <= 0 || lk_m != 0 || lk_s != 0 || !fm || !fs) {
                    std::fprintf(stderr,
                                 "[错误] 门禁 1J test_toast_seq(kind=%u) 失败! menu=%d show=%d leaks=%d/%d fin=%d/%d\n",
                                 static_cast<unsigned>(k), v_menu, v_show, lk_m, lk_s, fm ? 1 : 0, fs ? 1 : 0);
                    toast_ok = false;
                    break;
                }
            }

            // (2) 演示模式归一化坐标空弹标记 (unit_ref==0ULL, on_screen=true, screen_x/y in (0,1))
            kill_markers_hud.Reset();
            WorldHudFrameSnapshot em{};
            em.phase                = GamePhase::ShipBridge;
            em.view_proj_valid      = false;
            em.in_pause_or_mod_menu = true;
            em.tab_held             = false;
            em.empty_weapon_count   = 2;
            em.empty_weapons[0].unit_ref    = 0ULL;
            em.empty_weapons[0].on_screen   = true;
            em.empty_weapons[0].screen_x    = 0.36f;
            em.empty_weapons[0].screen_y    = 0.44f;
            em.empty_weapons[0].distance_m  = 12.0f;
            em.empty_weapons[0].is_backpack = false;
            CopyUtf8Safe(em.empty_weapons[0].name_zh, "空弹 EAT-17");

            em.empty_weapons[1].unit_ref    = 0ULL;
            em.empty_weapons[1].on_screen   = true;
            em.empty_weapons[1].screen_x    = 0.62f;
            em.empty_weapons[1].screen_y    = 0.48f;
            em.empty_weapons[1].distance_m  = 18.0f;
            em.empty_weapons[1].is_backpack = true;
            CopyUtf8Safe(em.empty_weapons[1].name_zh, "空补给背包");

            int v_em_menu = 0, lk_em_m = 0; bool fm_em = false;
            step_tt(em, v_em_menu, lk_em_m, fm_em);

            em.in_pause_or_mod_menu = false;
            int v_em_show = 0, lk_em_s = 0; bool fs_em = false;
            step_tt(em, v_em_show, lk_em_s, fs_em);

            if (!toast_ok || v_em_menu != 0 || v_em_show <= 0 || lk_em_m != 0 || lk_em_s != 0 || !fm_em || !fs_em) {
                std::fprintf(stderr,
                             "[错误] 门禁 1J (自检吐司 / 归一化坐标空弹演示标记) 失败! toast=%d em_menu=%d em_show=%d\n",
                             toast_ok ? 1 : 0, v_em_menu, v_em_show);
                ImGui::DestroyContext(ctx);
                if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                return 12;
            }
            std::printf("[门禁 1J] test_toast_seq(kind 1..5) 与归一化坐标演示空弹标记校验通过 (菜单避让=0 -> 退菜单即显=%d顶点)\n",
                        v_em_show);
        }

        // 门禁 1K (Bug #1 & Bug #2 & 02/04/05 专项回归):
        //   - Bug #1: 同时穿戴背包+支援重武器时 GetLastDrawFeedback().local_card_drawn == true，且绝不调用危险宿主 reserve(65536)
        //   - Bug #2: QScan 移动双帧投影跟随、!qt.is_demo 矩阵失效不回退过期 screen_x/y、squad.enabled==false 仅开 QScan 正常渲染
        //   - 02: 折叠击杀面板 (kill_hud_hidden_by_key==true) 跨 10 杀档位依然弹出 10 杀重甲贺图；结算 10s MVP 到期归零不重弹
        //   - 04: 仅开 show_teammate_empty 单独生效；英文模式输出英文装备名；实战目标无矩阵不编造伪角度
        //   - 05: arrival_sec 驱动 IN 倒计时；不同 booster_id 徽标色与队友手雷 -1 vs 0 警示色区分
        {
            // (1) Bug #1: 验证不调用危险宿主 reserve()，且同时穿戴背包+支援重武器时 local_card_drawn == true
            {
                WorldHudFrameSnapshot b1_snap{};
                Settings              b1_cfg{};
                BuildExtremeFullLoadSnapshot(b1_snap, b1_cfg, 1920.0f, 1080.0f, 0u);
                b1_snap.world_ptr      = 0xABCDEF1234ULL;
                b1_snap.sample_time_ms = static_cast<std::uint64_t>(::GetTickCount64());
                b1_snap.qscan_count    = 0;

                // 先用一个全新零容量 ImDrawList 在菜单避让态调用 Render：容量必须保持为 0（证明已彻底删除 PrewarmDrawListBuffers）
                ImDrawList fresh_dl(ImGui::GetDrawListSharedData());
                b1_snap.in_pause_or_mod_menu = true;
                b1_snap.tab_held             = false;
                squad_hud.Render(&fresh_dl, 1920.0f, 1080.0f, 1.0f / 60.0f, b1_snap, b1_cfg);
                kill_markers_hud.Render(&fresh_dl, 1920.0f, 1080.0f, 1.0f / 60.0f, b1_snap, b1_cfg);
                const int cap_after_noop = fresh_dl.VtxBuffer.Capacity;

                // 初始化帧命令头（此时 VtxBuffer.Capacity 仍为 0），恢复正常实战绘制（P0 同时穿戴 C4Pack/SupplyPack + 支援重武器）：
                // 容量仅按实际图元需求增长 (< 32768，绝非硬 reserve 65536)，且 GetLastDrawFeedback().local_card_drawn == true
                fresh_dl._ResetForNewFrame();
                fresh_dl.PushTextureID(io.Fonts->TexID);
                fresh_dl.PushClipRectFullScreen();
                b1_snap.in_pause_or_mod_menu       = false;
                b1_snap.squad[0].backpack.valid    = true;
                b1_snap.squad[0].support.valid     = true;
                squad_hud.Render(&fresh_dl, 1920.0f, 1080.0f, 1.0f / 60.0f, b1_snap, b1_cfg);
                const int cap_after_draw = fresh_dl.VtxBuffer.Capacity;
                const int vtx_after_draw = fresh_dl.VtxBuffer.Size;
                fresh_dl.PopClipRect();
                fresh_dl.PopTextureID();

                bool fb_ok = false;
                if constexpr (requires { squad_hud.GetLastDrawFeedback(); }) {
                    const SquadHudDrawFeedback fb = squad_hud.GetLastDrawFeedback();
                    fb_ok = fb.local_card_drawn && fb.teammate_cards_drawn &&
                            (fb.world_ptr == b1_snap.world_ptr) && (fb.frame_seq == b1_snap.frame_seq);
                } else {
                    static_assert(requires { squad_hud.GetLastDrawFeedback(); },
                                  "SquadHudRenderer 必须提供 GetLastDrawFeedback() const noexcept");
                }

                if (cap_after_noop != 0 || vtx_after_draw <= 0 || cap_after_draw >= 65536 || !fb_ok) {
                    std::fprintf(stderr,
                                 "[错误] 门禁 1K-1 (Bug#1 reserve移除 & local_card_drawn反馈) 失败! noop_cap=%d draw_vtx=%d draw_cap=%d fb_ok=%d\n",
                                 cap_after_noop, vtx_after_draw, cap_after_draw, fb_ok ? 1 : 0);
                    ImGui::DestroyContext(ctx);
                    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                    return 13;
                }
            }

            // (2) Bug #2: 2 帧移动敌人 QScan 投影跟随 + !qt.is_demo 矩阵失效不回退 screen_x/y + squad.enabled==false 单开 QScan 渲染
            {
                Settings q_cfg{};
                q_cfg.master.enabled     = true;
                q_cfg.master.mod_squad   = true;
                q_cfg.squad.enabled      = false; // 关闭小队状态栏，仅开启 QScan
                q_cfg.qscan.enabled      = true;
                q_cfg.qscan.display_mode = 4;

                auto make_q_snap = [](std::uint64_t seq, bool vp_valid, float wx, float wy, float wz) {
                    WorldHudFrameSnapshot s{};
                    s.frame_seq        = seq;
                    s.sample_time_ms   = static_cast<std::uint64_t>(::GetTickCount64());
                    s.world_ptr        = 0x20261116ULL;
                    s.phase            = GamePhase::InMission;
                    s.view_proj_valid  = vp_valid;
                    if (vp_valid) {
                        BuildStandardViewProjMatrix(s.view_proj, 1920.0f / 1080.0f);
                    }
                    s.camera_pos[0]    = 0.0f;
                    s.camera_pos[1]    = 0.0f;
                    s.camera_pos[2]    = 0.0f;
                    s.camera_fwd[0]    = 0.0f;
                    s.camera_fwd[1]    = 0.0f;
                    s.camera_fwd[2]    = 1.0f;
                    s.squad_count      = 1;
                    s.squad[0].valid   = true;
                    s.squad[0].is_local = true;
                    s.squad[0].is_alive = true;
                    s.squad[0].hp       = 125.0f;
                    s.squad[0].hp_max   = 125.0f;
                    s.qscan_active     = true;
                    s.qscan_count      = 1;
                    auto& qt           = s.qscan_targets[0];
                    qt.valid           = true;
                    qt.is_heavy        = true;
                    qt.on_screen       = true;
                    qt.is_demo         = false;
                    qt.entity_id       = 1001u;
                    qt.unit_ref        = 0x601001ULL;
                    qt.type_hash       = 0x1A7FCDFF98C664B0ULL;
                    qt.world_pos[0]    = wx;
                    qt.world_pos[1]    = wy;
                    qt.world_pos[2]    = wz;
                    qt.head_offset_z   = 1.8f;
                    qt.distance_m      = 24.0f;
                    // 故意填固定过期 screen_x/y，检验 !qt.is_demo 绝不回退到此坐标！
                    qt.screen_x        = 300.0f;
                    qt.screen_y        = 300.0f;
                    qt.hp              = 1200.0f;
                    qt.hp_max          = 1600.0f;
                    CopyUtf8Safe(qt.name_zh, "强袭虫");
                    CopyUtf8Safe(qt.name_en, "Charger");
                    return s;
                };

                auto eval_q_frame = [&](const WorldHudFrameSnapshot& s, int& out_vtx, float& out_cx) {
                    io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                    io.DeltaTime   = 1.0f / 60.0f;
                    ImGui::NewFrame();
                    ImDrawList* dl = ImGui::GetBackgroundDrawList();
                    const int v0 = dl->VtxBuffer.Size;
                    squad_hud.Render(dl, 1920.0f, 1080.0f, 1.0f / 60.0f, s, q_cfg);
                    out_vtx = dl->VtxBuffer.Size - v0;
                    double sx = 0.0;
                    for (int i = v0; i < dl->VtxBuffer.Size; ++i) {
                        sx += dl->VtxBuffer[i].pos.x;
                    }
                    out_cx = (out_vtx > 0) ? static_cast<float>(sx / out_vtx) : 0.0f;
                    ImGui::Render();
                };

                const auto s_frame_a = make_q_snap(1u, true, -10.0f, 1.0f, 25.0f);
                const auto s_frame_b = make_q_snap(2u, true, +12.0f, 1.0f, 25.0f);
                const auto s_bad_vp  = make_q_snap(3u, false, +12.0f, 1.0f, 25.0f);
                const auto s_behind  = make_q_snap(4u, true,  +12.0f, 1.0f, -25.0f);

                const bool q_has_work = squad_hud.HasWork(s_frame_a, q_cfg);
                int vtx_a = 0, vtx_b = 0, vtx_bad_vp = 0, vtx_behind = 0;
                float cx_a = 0.0f, cx_b = 0.0f, cx_bad = 0.0f, cx_behind = 0.0f;
                eval_q_frame(s_frame_a, vtx_a, cx_a);
                bool qscan_only_fb_ok = true;
                if constexpr (requires { squad_hud.GetLastDrawFeedback(); }) {
                    const auto fb_q = squad_hud.GetLastDrawFeedback();
                    qscan_only_fb_ok = (!fb_q.local_card_drawn && !fb_q.teammate_cards_drawn && fb_q.qscan_drawn);
                }
                eval_q_frame(s_frame_b, vtx_b, cx_b);
                eval_q_frame(s_bad_vp,  vtx_bad_vp, cx_bad);
                eval_q_frame(s_behind,  vtx_behind, cx_behind);

                if (!q_has_work || !qscan_only_fb_ok ||
                    vtx_a <= 0 || vtx_b <= 0 || (cx_b - cx_a) < 250.0f ||
                    vtx_bad_vp != 0 || vtx_behind != 0) {
                    std::fprintf(stderr,
                                 "[错误] 门禁 1K-2 (Bug#2 QScan双帧移动/矩阵失效不回退/单开QScan) 失败! "
                                 "has_work=%d fb=%d vtx=(%d,%d) cx=(%.1f->%.1f) bad_vp_vtx=%d behind_vtx=%d\n",
                                 q_has_work ? 1 : 0, qscan_only_fb_ok ? 1 : 0,
                                 vtx_a, vtx_b, cx_a, cx_b, vtx_bad_vp, vtx_behind);
                    ImGui::DestroyContext(ctx);
                    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                    return 14;
                }
            }

            // (3) 02 模块回归：折叠击杀面板 (kill_hud_hidden_by_key==true) 后跨越 10 杀档位依然弹出 10 杀贺图；
            //                  结算 10 秒 MVP 到期归零 (mvp_window_expired==true) 绝不重置重弹
            {
                Settings k02_cfg{};
                k02_cfg.master.enabled            = true;
                k02_cfg.master.mod_kill           = true;
                k02_cfg.master.hide_in_bridge     = true;
                k02_cfg.kill.enabled              = true;
                k02_cfg.kill.heavy_notice_enabled = true;
                k02_cfg.kill.show_mvp             = true;

                WorldHudFrameSnapshot k02_snap{};
                k02_snap.phase                  = GamePhase::InMission;
                k02_snap.squad_count            = 1;
                k02_snap.squad[0].valid         = true;
                k02_snap.squad[0].is_local      = true;
                k02_snap.squad[0].is_alive      = true;
                k02_snap.kill_stats[0].valid    = true;
                k02_snap.kill_stats[0].heavy_kills = 9;
                k02_snap.kill_hud_hidden_by_key = true; // 面板已被热键折叠隐藏

                kill_markers_hud.Reset();
                auto run_k02 = [&](const WorldHudFrameSnapshot& s, int& out_vtx) {
                    io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                    io.DeltaTime   = 1.0f / 60.0f;
                    ImGui::NewFrame();
                    ImDrawList* dl = ImGui::GetBackgroundDrawList();
                    const int v0 = dl->VtxBuffer.Size;
                    kill_markers_hud.Render(dl, 1920.0f, 1080.0f, 1.0f / 60.0f, s, k02_cfg);
                    out_vtx = dl->VtxBuffer.Size - v0;
                    ImGui::Render();
                };

                // 第 1 帧：建立基线 heavy_kills = 9（面板折叠，此时应 0 顶点）
                int vtx_base9 = 0;
                run_k02(k02_snap, vtx_base9);

                // 第 2 帧：面板仍处于折叠状态，但重甲击杀跨越 10 杀档位 (9 -> 10) -> HasWork 必须放行且弹出 10 杀贺图！
                k02_snap.kill_stats[0].heavy_kills = 10;
                const bool work_on_milestone_while_folded = kill_markers_hud.HasWork(k02_snap, k02_cfg);
                int vtx_milestone10 = 0;
                run_k02(k02_snap, vtx_milestone10);

                // 结算 10 秒 MVP 到期归零：mvp_show_remaining_sec == 0.0f && mvp_window_expired == true -> RenderMvpBanner 必须为 0 顶点
                kill_markers_hud.Reset();
                WorldHudFrameSnapshot mvp_exp_snap = k02_snap;
                mvp_exp_snap.phase                  = GamePhase::PostMissionMvp;
                mvp_exp_snap.kill_hud_hidden_by_key = false;
                mvp_exp_snap.kill_mvp_slot          = 0;
                mvp_exp_snap.heavy_mvp_slot         = 0;
                mvp_exp_snap.mvp_show_remaining_sec = 0.0f;
                mvp_exp_snap.mvp_window_expired     = true;

                ImGui::NewFrame();
                ImDrawList* dl_mvp_exp = ImGui::GetBackgroundDrawList();
                const int v0_exp = dl_mvp_exp->VtxBuffer.Size;
                const bool drew_expired_mvp = kill_markers_hud.RenderMvpBanner(dl_mvp_exp, 1920.0f, 1080.0f, mvp_exp_snap, k02_cfg);
                const int vtx_expired_mvp = dl_mvp_exp->VtxBuffer.Size - v0_exp;
                ImGui::Render();

                // 结算 10 秒内切回舰桥 (ShipBridge + hide_in_bridge=true, mvp_show_remaining_sec=5.0f)：仍放行继续播完 MVP 横幅
                WorldHudFrameSnapshot mvp_bridge_snap = mvp_exp_snap;
                mvp_bridge_snap.phase                  = GamePhase::ShipBridge;
                mvp_bridge_snap.mvp_show_remaining_sec = 5.0f;
                mvp_bridge_snap.mvp_window_expired     = false;
                const bool work_bridge_mvp = kill_markers_hud.HasWork(mvp_bridge_snap, k02_cfg);
                int vtx_bridge_mvp = 0;
                run_k02(mvp_bridge_snap, vtx_bridge_mvp);

                if (vtx_base9 != 0 || !work_on_milestone_while_folded || vtx_milestone10 <= 0 ||
                    drew_expired_mvp || vtx_expired_mvp != 0 || !work_bridge_mvp || vtx_bridge_mvp <= 0) {
                    std::fprintf(stderr,
                                 "[错误] 门禁 1K-3 (02折叠弹10杀贺图 & MVP到期不重弹/舰桥尾显) 失败! "
                                 "base9=%d folded_work=%d ms10_vtx=%d exp_drew=%d exp_vtx=%d bridge_work=%d bridge_vtx=%d\n",
                                 vtx_base9, work_on_milestone_while_folded ? 1 : 0, vtx_milestone10,
                                 drew_expired_mvp ? 1 : 0, vtx_expired_mvp, work_bridge_mvp ? 1 : 0, vtx_bridge_mvp);
                    ImGui::DestroyContext(ctx);
                    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                    return 15;
                }
            }

            // (4) 04 模块回归：仅开 show_teammate_empty 单独生效 + 英文模式输出英文名 + 实战无矩阵不编造伪角度
            {
                Settings e04_cfg{};
                e04_cfg.master.enabled             = true;
                e04_cfg.master.mod_empty           = true;
                e04_cfg.master.hud_language        = 1; // English
                e04_cfg.empty.enabled              = false; // 关闭自己空弹
                e04_cfg.empty.show_teammate_empty  = true;  // 仅开队友空弹
                e04_cfg.empty.screen_marker_enabled = true;
                e04_cfg.empty.max_distance_m       = 60.0f;

                WorldHudFrameSnapshot e04_snap{};
                e04_snap.phase              = GamePhase::InMission;
                e04_snap.view_proj_valid    = true;
                BuildStandardViewProjMatrix(e04_snap.view_proj, 1920.0f / 1080.0f);
                e04_snap.empty_weapon_count = 1;
                auto& ew                    = e04_snap.empty_weapons[0];
                ew.unit_ref                 = 0x700001ULL;
                ew.item_hash                = 0x80932FA0ED6901D3ULL; // EAT-17
                ew.world_pos[0]             = 4.0f;
                ew.world_pos[1]             = 1.0f;
                ew.world_pos[2]             = 15.0f;
                ew.distance_m               = 15.0f;
                ew.on_screen                = true;
                ew.screen_x                 = 960.0f;
                ew.screen_y                 = 540.0f;
                ew.is_backpack              = false;
                ew.is_teammate              = false; // 本人掉落 -> 因 empty.enabled==false 应被过滤
                CopyUtf8Safe(ew.name_zh, "EAT-17 一次性反坦克筒");

                auto run_e04 = [&](const WorldHudFrameSnapshot& s, int& out_vtx) {
                    io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                    io.DeltaTime   = 1.0f / 60.0f;
                    ImGui::NewFrame();
                    ImDrawList* dl = ImGui::GetBackgroundDrawList();
                    const int v0 = dl->VtxBuffer.Size;
                    kill_markers_hud.RenderEmptyWeaponsOverlay(dl, 1920.0f, 1080.0f, s, e04_cfg);
                    out_vtx = dl->VtxBuffer.Size - v0;
                    ImGui::Render();
                };

                int vtx_own_filtered = 0;
                run_e04(e04_snap, vtx_own_filtered);

                // 改为队友掉落 (is_teammate = true) -> 仅开 show_teammate_empty 必须正常绘制！
                e04_snap.empty_weapons[0].is_teammate = true;
                const bool team_only_has_work = kill_markers_hud.HasWork(e04_snap, e04_cfg);
                int vtx_team_drawn = 0;
                run_e04(e04_snap, vtx_team_drawn);

                // 实战目标 (unit_ref != 0) 当 view_proj_valid == false 且 screen_x/y 无效时绝不可编造伪屏幕圆环回退
                WorldHudFrameSnapshot e04_no_cam = e04_snap;
                e04_no_cam.view_proj_valid = false;
                e04_no_cam.empty_weapons[0].on_screen = false;
                e04_no_cam.empty_weapons[0].screen_x  = -100.0f;
                e04_no_cam.empty_weapons[0].screen_y  = -100.0f;
                int vtx_no_cam = 0;
                run_e04(e04_no_cam, vtx_no_cam);

                if (vtx_own_filtered != 0 || !team_only_has_work || vtx_team_drawn <= 0 || vtx_no_cam != 0) {
                    std::fprintf(stderr,
                                 "[错误] 门禁 1K-4 (04仅开队友空弹 & 无相机禁伪回退) 失败! own_vtx=%d team_work=%d team_vtx=%d nocam_vtx=%d\n",
                                 vtx_own_filtered, team_only_has_work ? 1 : 0, vtx_team_drawn, vtx_no_cam);
                    ImGui::DestroyContext(ctx);
                    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                    return 16;
                }
            }

            // (4B) Test B (UI): 04 原生 Tab 小地图投影/warp/radius^2 裁剪 + <=50m 显红标/>50m 滤除 + 3D 区分红空弹 vs 青/金有弹武器与背包
            {
                NativeMinimapViewState mv{};
                mv.hud_visible  = true;
                mv.ready        = true;
                mv.map_open     = true;
                mv.matrix_valid = true;
                mv.cx           = 960.0f;
                mv.cy           = 340.0f;
                mv.radius       = 240.0f;
                mv.scale        = 2.0f;
                mv.ox           = 0.0f;
                mv.oy           = 0.0f;
                mv.panx         = 0.0f;
                mv.pany         = 0.0f;
                mv.xx           = 1.0f;
                mv.xy           = 0.0f;
                mv.yx           = 0.0f;
                mv.yy           = 1.0f;
                mv.curve        = 0.5f;
                mv.view_w       = 1920.0f;
                mv.view_h       = 1080.0f;

                // 1) WarpNativeMinimapPoint 正逆往返精确一致
                float wx = 0.0f, wy = 0.0f, ux = 0.0f, uy = 0.0f;
                WarpNativeMinimapPoint(960.0f, 340.0f, 1920.0f, 1080.0f, 0.5f, false, wx, wy);
                WarpNativeMinimapPoint(wx, wy, 1920.0f, 1080.0f, 0.5f, true, ux, uy);

                // 2) ProjectToNativeMinimap + 四角逆 unwarp radius^2 裁剪 + Stingray Y 翻转
                const auto p_center = ProjectToNativeMinimap(mv, 0.0f, 0.0f, 1920.0f, 1080.0f, 1.0f);
                const auto p_edge   = ProjectToNativeMinimap(mv, 114.0f, 0.0f, 1920.0f, 1080.0f, 1.0f); // 114*2=228, +half(14)=242 > 240
                const auto p_out    = ProjectToNativeMinimap(mv, 200.0f, 0.0f, 1920.0f, 1080.0f, 1.0f);

                Settings m_cfg{};
                m_cfg.master.enabled                = true;
                m_cfg.master.mod_empty              = true;
                m_cfg.empty.enabled                 = true;
                m_cfg.empty.show_teammate_empty     = false;
                m_cfg.empty.minimap_enabled         = true;
                m_cfg.empty.minimap_max_distance_m  = 50.0f;
                m_cfg.empty.show_all_own_gear       = true;
                m_cfg.empty.screen_marker_enabled   = true;
                m_cfg.empty.max_distance_m          = 60.0f;

                EmptySupportWeaponItem item_50{};
                item_50.is_empty = true; item_50.is_teammate = false; item_50.distance_m = 50.0f;
                EmptySupportWeaponItem item_50_1 = item_50;
                item_50_1.distance_m = 50.1f;
                EmptySupportWeaponItem item_loaded_wpn{};
                item_loaded_wpn.is_empty = false; item_loaded_wpn.is_backpack = false;
                item_loaded_wpn.is_teammate = false; item_loaded_wpn.distance_m = 20.0f;
                item_loaded_wpn.ammo_cur = 8; item_loaded_wpn.ammo_max = 10;
                EmptySupportWeaponItem item_loaded_pack{};
                item_loaded_pack.is_empty = false; item_loaded_pack.is_backpack = true;
                item_loaded_pack.is_teammate = false; item_loaded_pack.distance_m = 22.0f;
                item_loaded_pack.ammo_cur = 3; item_loaded_pack.ammo_max = 4;
                EmptySupportWeaponItem item_team_loaded = item_loaded_wpn;
                item_team_loaded.is_teammate = true;

                const auto vis_empty = ClassifyGearMarkerVisual(item_50, m_cfg.empty);
                const auto vis_wpn   = ClassifyGearMarkerVisual(item_loaded_wpn, m_cfg.empty);
                const auto vis_pack  = ClassifyGearMarkerVisual(item_loaded_pack, m_cfg.empty);
                const auto vis_tload = ClassifyGearMarkerVisual(item_team_loaded, m_cfg.empty);

                const bool math_ok =
                    std::fabs(ux - 960.0f) < 1e-2f && std::fabs(uy - 340.0f) < 1e-2f &&
                    p_center.valid && p_center.inside_circle &&
                    std::fabs(p_center.screen_y - (1080.0f - p_center.stingray_y)) < 1e-2f &&
                    p_edge.valid && !p_edge.inside_circle &&
                    p_out.valid && !p_out.inside_circle &&
                    ShouldDrawMinimapItem(item_50, m_cfg.empty) &&
                    !ShouldDrawMinimapItem(item_50_1, m_cfg.empty) &&
                    !ShouldDrawMinimapItem(item_loaded_wpn, m_cfg.empty) &&
                    vis_empty.visible && vis_empty.kind == GearMarkerVisualKind::OwnEmpty &&
                    vis_wpn.visible && vis_wpn.kind == GearMarkerVisualKind::OwnLoadedWeapon &&
                    vis_pack.visible && vis_pack.kind == GearMarkerVisualKind::OwnLoadedBackpack &&
                    vis_wpn.icon_col != vis_empty.icon_col && vis_pack.icon_col != vis_empty.icon_col &&
                    !vis_tload.visible && vis_tload.kind == GearMarkerVisualKind::Hidden;

                // 3) DrawList 实测 RenderNativeMinimapOverlay (<=50m 出红标 vs >50m 无顶点) + 3D 全部本人装备
                KillAndMarkersHudTextures m_tex{};
                m_tex.equipment_atlas_1024 = static_cast<ImTextureID>(0x3009ULL);
                kill_markers_hud.SetTextures(m_tex);

                WorldHudFrameSnapshot m_snap{};
                m_snap.phase           = GamePhase::InMission;
                m_snap.minimap_view    = mv;
                m_snap.view_proj_valid = true;
                BuildStandardViewProjMatrix(m_snap.view_proj, 1920.0f / 1080.0f);

                auto run_minimap_draw = [&](const WorldHudFrameSnapshot& s, int& out_vtx, bool& out_has_red_vtx) {
                    io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                    io.DeltaTime   = 1.0f / 60.0f;
                    ImGui::NewFrame();
                    ImDrawList* dl = ImGui::GetBackgroundDrawList();
                    const int v0 = dl->VtxBuffer.Size;
                    kill_markers_hud.RenderNativeMinimapOverlay(dl, 1920.0f, 1080.0f, s, m_cfg);
                    out_vtx = dl->VtxBuffer.Size - v0;
                    out_has_red_vtx = false;
                    for (int vi = v0; vi < dl->VtxBuffer.Size; ++vi) {
                        const ImU32 col = dl->VtxBuffer[vi].col;
                        const unsigned r = (col >> IM_COL32_R_SHIFT) & 0xFFu;
                        const unsigned g = (col >> IM_COL32_G_SHIFT) & 0xFFu;
                        const unsigned b = (col >> IM_COL32_B_SHIFT) & 0xFFu;
                        if (r > 200u && g < 80u && b < 80u) {
                            out_has_red_vtx = true;
                            break;
                        }
                    }
                    ImGui::Render();
                };

                // >50m (55m) 单独存在 -> Tab 小地图严格为 0 顶点
                m_snap.empty_weapon_count = 1;
                m_snap.empty_weapons[0]   = item_50_1;
                m_snap.empty_weapons[0].distance_m   = 55.0f;
                m_snap.empty_weapons[0].item_hash    = 0x80932FA0ED6901D3ULL;
                m_snap.empty_weapons[0].world_pos[0] = 20.0f;
                m_snap.empty_weapons[0].world_pos[1] = 10.0f;
                m_snap.empty_weapons[0].world_pos[2] = 0.0f;
                int vtx_map_over50 = 0; bool red_over50 = false;
                run_minimap_draw(m_snap, vtx_map_over50, red_over50);

                // <=50m (45m) 空弹 -> Tab 小地图必须绘制红色图标顶点
                m_snap.empty_weapons[0].distance_m = 45.0f;
                int vtx_map_under50 = 0; bool red_under50 = false;
                run_minimap_draw(m_snap, vtx_map_under50, red_under50);

                // 3D 标记同时保留本人红空弹 + 本人青/金有弹支援武器与背包
                m_snap.empty_weapon_count = 3;
                m_snap.empty_weapons[0].unit_ref     = 0x710001ULL;
                m_snap.empty_weapons[0].world_pos[0] = -4.0f;
                m_snap.empty_weapons[0].world_pos[1] = 0.5f;
                m_snap.empty_weapons[0].world_pos[2] = 18.0f;
                CopyUtf8Safe(m_snap.empty_weapons[0].name_zh, "EAT-17 一次性反坦克筒");

                m_snap.empty_weapons[1]              = item_loaded_wpn;
                m_snap.empty_weapons[1].unit_ref     = 0x710002ULL;
                m_snap.empty_weapons[1].item_hash    = 0xA8CFFB316F0B5C5FULL;
                m_snap.empty_weapons[1].world_pos[0] = 2.0f;
                m_snap.empty_weapons[1].world_pos[1] = 0.5f;
                m_snap.empty_weapons[1].world_pos[2] = 16.0f;
                CopyUtf8Safe(m_snap.empty_weapons[1].name_zh, "AC-8 机炮");

                m_snap.empty_weapons[2]              = item_loaded_pack;
                m_snap.empty_weapons[2].unit_ref     = 0x710003ULL;
                m_snap.empty_weapons[2].item_hash    = 0x4EF9A47109239A58ULL;
                m_snap.empty_weapons[2].world_pos[0] = 5.0f;
                m_snap.empty_weapons[2].world_pos[1] = 0.5f;
                m_snap.empty_weapons[2].world_pos[2] = 20.0f;
                CopyUtf8Safe(m_snap.empty_weapons[2].name_zh, "B-1 补给背包");

                io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                io.DeltaTime   = 1.0f / 60.0f;
                ImGui::NewFrame();
                ImDrawList* dl3d = ImGui::GetBackgroundDrawList();
                const int v3d0 = dl3d->VtxBuffer.Size;
                kill_markers_hud.RenderEmptyWeaponsOverlay(dl3d, 1920.0f, 1080.0f, m_snap, m_cfg);
                const int vtx_3d_all = dl3d->VtxBuffer.Size - v3d0;
                ImGui::Render();

                kill_markers_hud.SetTextures(KillAndMarkersHudTextures{});
                if (!math_ok || vtx_map_over50 != 0 || vtx_map_under50 <= 0 || !red_under50 || vtx_3d_all <= 0) {
                    std::fprintf(stderr,
                                 "[错误] 门禁 1K-4B (04 Tab小地图投影/50m过滤 & 全本人3D装备区分) 失败! math=%d over50=%d under50=%d red=%d 3d=%d\n",
                                 math_ok ? 1 : 0, vtx_map_over50, vtx_map_under50, red_under50 ? 1 : 0, vtx_3d_all);
                    ImGui::DestroyContext(ctx);
                    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                    return 16;
                }
                std::printf("[门禁 1K-4B] 04 Tab小地图投影/warp/圆裁剪/50m红标过滤 & 3D红空弹vs青/金全装备回归 PASS!\n");
            }

            // (5) 05 模块回归：arrival_sec 驱动 IN 倒计时 + 不同 booster_id 徽标色与队友手雷 -1 vs 0 警示色区分
            {
                squad_hud.Reset();
                squad_hud.SetTextures(SquadHudTextures{});

                WorldHudFrameSnapshot s05{};
                Settings              c05{};
                BuildExtremeFullLoadSnapshot(s05, c05, 1920.0f, 1080.0f, 0u);
                s05.qscan_count          = 0;
                s05.ctrl_held            = true;
                c05.squad.bg_opacity_pct = 0.0f;
                c05.squad.bg_opacity     = 0.0f;

                // 验证 arrival_sec > 0.05f 驱动 IN 倒计时文本生成更多顶点（对比就绪无倒计时）
                WorldHudFrameSnapshot s_ready = s05;
                WorldHudFrameSnapshot s_incoming = s05;
                for (int i = 0; i < 4; ++i) {
                    for (int k = 0; k < 4; ++k) {
                        s_ready.squad[i].stratagems[k].valid              = true;
                        s_ready.squad[i].stratagems[k].is_ready           = true;
                        s_ready.squad[i].stratagems[k].charges_left       = 1;
                        s_ready.squad[i].stratagems[k].arrival_sec        = 0.0f;
                        s_ready.squad[i].stratagems[k].cooldown_remaining = 0.0f;

                        s_incoming.squad[i].stratagems[k]             = s_ready.squad[i].stratagems[k];
                        s_incoming.squad[i].stratagems[k].arrival_sec = 5.5f; // 驱动 "IN 5.5s" (多字符 vs "1")
                    }
                }

                auto count_squad_vtx = [&](const WorldHudFrameSnapshot& s) -> int {
                    ImGui::NewFrame();
                    ImDrawList* dl = ImGui::GetBackgroundDrawList();
                    const int v0 = dl->VtxBuffer.Size;
                    squad_hud.Render(dl, 1920.0f, 1080.0f, 1.0f / 60.0f, s, c05);
                    const int dv = dl->VtxBuffer.Size - v0;
                    ImGui::Render();
                    return dv;
                };
                const int vtx_ready_num  = count_squad_vtx(s_ready);
                const int vtx_in_timer   = count_squad_vtx(s_incoming);

                // 验证不同 booster_id 徽标色与队友手雷 -1 vs 0 警示色
                auto hash_vtx_colors = [&](const WorldHudFrameSnapshot& s, const Settings& c) -> std::uint64_t {
                    ImGui::NewFrame();
                    ImDrawList* dl = ImGui::GetBackgroundDrawList();
                    const int v0 = dl->VtxBuffer.Size;
                    squad_hud.Render(dl, 1920.0f, 1080.0f, 1.0f / 60.0f, s, c);
                    std::uint64_t h = 14695981039346656037ULL;
                    for (int vi = v0; vi < dl->VtxBuffer.Size; ++vi) {
                        h ^= static_cast<std::uint64_t>(dl->VtxBuffer[vi].col);
                        h *= 1099511628211ULL;
                    }
                    ImGui::Render();
                    return h;
                };

                WorldHudFrameSnapshot s05_b1 = s05;
                WorldHudFrameSnapshot s05_b7 = s05;
                for (int i = 0; i < 4; ++i) {
                    s05_b1.squad[i].booster_id   = 1u;
                    s05_b1.squad[i].booster_hash = 0x94B92EEAC9FD5E9EULL;
                    s05_b7.squad[i].booster_id   = 7u;
                    s05_b7.squad[i].booster_hash = 0ULL;
                }
                const std::uint64_t col_hash_b1 = hash_vtx_colors(s05_b1, c05);
                const std::uint64_t col_hash_b7 = hash_vtx_colors(s05_b7, c05);

                // 队友手雷 -1 (未知显示 -- 不标红) vs 0 (耗尽标警示红)
                WorldHudFrameSnapshot s05_g_unk = s05;
                WorldHudFrameSnapshot s05_g_zero = s05;
                s05_g_unk.squad[1].grenades  = -1;
                s05_g_zero.squad[1].grenades = 0;
                const std::uint64_t col_hash_g_unk  = hash_vtx_colors(s05_g_unk, c05);
                const std::uint64_t col_hash_g_zero = hash_vtx_colors(s05_g_zero, c05);

                if (vtx_in_timer <= vtx_ready_num ||
                    col_hash_b1 == col_hash_b7 ||
                    col_hash_g_unk == col_hash_g_zero) {
                    std::fprintf(stderr,
                                 "[错误] 门禁 1K-5 (05 IN倒计时/强化剂区分/队友手雷-1vs0) 失败! "
                                 "vtx_ready=%d vtx_in=%d b_diff=%d g_diff=%d\n",
                                 vtx_ready_num, vtx_in_timer,
                                 (col_hash_b1 != col_hash_b7) ? 1 : 0,
                                 (col_hash_g_unk != col_hash_g_zero) ? 1 : 0);
                    ImGui::DestroyContext(ctx);
                    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                    return 17;
                }
            }

            // (1K-6) Codex C 终审 P1 专项回归 (Aud-C #1 Toast 65530 禁绕回 / Aud-C #2 1280x800 4P+Ctrl+150% 视口与裁剪框反馈 / Aud-C #3 仅自己缺本机禁借队友战绩 / Aud-C #4 原子写 INI 防破坏与失败重试)
            {
                // [Aud-C #1] 关闭 AllowVtxOffset 且 _VtxCurrentIdx == 65530 时渲染 Toast 绝不绕回 16-bit 索引 65538
                kill_markers_hud.Reset();
                io.BackendFlags &= ~ImGuiBackendFlags_RendererHasVtxOffset;
                io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                io.DeltaTime   = 1.0f / 60.0f;
                ImGui::NewFrame();
                ImDrawList* dl_toast = ImGui::GetBackgroundDrawList();
                dl_toast->PrimReserve(6, 65530);
                for (int vi = 0; vi < 65530; ++vi) {
                    dl_toast->PrimWriteVtx(ImVec2(1.0f, 1.0f), ImVec2(0.0f, 0.0f), IM_COL32_WHITE);
                }
                for (int ii = 0; ii < 6; ++ii) {
                    dl_toast->PrimWriteIdx(0);
                }
                const unsigned int idx_before_toast = dl_toast->_VtxCurrentIdx;
                WorldHudFrameSnapshot s_t65k{};
                s_t65k.phase                = GamePhase::InMission;
                s_t65k.in_pause_or_mod_menu = false;
                s_t65k.test_toast_seq       = 101u;
                s_t65k.test_toast_kind      = 1u;
                CopyUtf8Safe(s_t65k.test_toast_detail, "Aud-C #1 65530 顶点边界防回绕");
                Settings c_t65k{};
                c_t65k.master.enabled  = true;
                c_t65k.master.mod_kill = true;
                c_t65k.kill.enabled    = false; // 仅绘制 Toast
                kill_markers_hud.Render(dl_toast, 1920.0f, 1080.0f, 1.0f / 60.0f, s_t65k, c_t65k);
                const std::uint64_t toast_idx_errs = ValidateDrawListCmdIndicesHeadless(dl_toast, /*allow_vtx_offset=*/false, true);
                const int toast_vtx_total = dl_toast->VtxBuffer.Size;
                ImGui::Render();
                io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;

                if (idx_before_toast != 65530u || toast_idx_errs != 0u || toast_vtx_total > 65536) {
                    std::fprintf(stderr,
                                 "[错误] 门禁 1K-6 Aud-C #1 (_VtxCurrentIdx=65530 关闭 AllowVtxOffset 下 Toast 防回绕) 失败! "
                                 "before=%u total_vtx=%d idx_errs=%llu\n",
                                 idx_before_toast, toast_vtx_total, static_cast<unsigned long long>(toast_idx_errs));
                    ImGui::DestroyContext(ctx);
                    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                    return 18;
                }

                // [Aud-C #2] 1280x800 四人存活 + 有效战备 + ctrl_held=true + 150%缩放 + 60%纵移：
                //   a) 全屏裁剪下 4 张卡全部收紧在 [0, 800] 视口内，且 local_card_drawn==true && teammate_cards_drawn==true
                //   b/c) 外部脏 ClipRect ([0,560]..[1280,800] / [1200,0]..[1280,20]) 下，顶层全视口 ScopedClipRect(intersect=false)
                //        必须免疫跨插件脏裁剪，卡片依然完整绘制 (local_card_drawn==true && teammate_cards_drawn==true)，
                //        且退出后 _ClipRectStack.Size 精准恢复至注入前深度！
                WorldHudFrameSnapshot s_1280{};
                Settings              c_1280{};
                BuildExtremeFullLoadSnapshot(s_1280, c_1280, 1280.0f, 800.0f, 1u);
                s_1280.ctrl_held              = true;
                s_1280.in_pause_or_mod_menu   = false;
                c_1280.qscan.enabled          = false;
                c_1280.squad.scale_pct        = 150.0f;
                c_1280.squad.scale            = 1.50f;
                c_1280.squad.pos_y_pct        = 60.0f;
                c_1280.squad.offset_y         = 0.0f;
                for (int i = 0; i < 4; ++i) {
                    s_1280.squad[i].valid    = true;
                    s_1280.squad[i].is_alive = true;
                }

                io.DisplaySize = ImVec2(1280.0f, 800.0f);
                ImGui::NewFrame();
                ImDrawList* dl_1280 = ImGui::GetBackgroundDrawList();
                const int v0_1280 = dl_1280->VtxBuffer.Size;
                squad_hud.Render(dl_1280, 1280.0f, 800.0f, 1.0f / 60.0f, s_1280, c_1280);
                const auto fb_full_1280 = squad_hud.GetLastDrawFeedback();
                bool all_vtx_in_800 = (dl_1280->VtxBuffer.Size > v0_1280);
                for (int vi = v0_1280; vi < dl_1280->VtxBuffer.Size; ++vi) {
                    const float vy = dl_1280->VtxBuffer[vi].pos.y;
                    if (vy < -0.5f || vy > 800.5f) {
                        all_vtx_in_800 = false;
                        break;
                    }
                }
                ImGui::Render();

                ImGui::NewFrame();
                dl_1280 = ImGui::GetBackgroundDrawList();
                dl_1280->PushClipRect(ImVec2(0.0f, 560.0f), ImVec2(1280.0f, 800.0f), true);
                const int depth_partial_before = dl_1280->_ClipRectStack.Size;
                squad_hud.Render(dl_1280, 1280.0f, 800.0f, 1.0f / 60.0f, s_1280, c_1280);
                const int depth_partial_after = dl_1280->_ClipRectStack.Size;
                dl_1280->PopClipRect();
                const auto fb_partial_clip = squad_hud.GetLastDrawFeedback();
                ImGui::Render();

                ImGui::NewFrame();
                dl_1280 = ImGui::GetBackgroundDrawList();
                dl_1280->PushClipRect(ImVec2(1200.0f, 0.0f), ImVec2(1280.0f, 20.0f), true);
                const int depth_off_before = dl_1280->_ClipRectStack.Size;
                squad_hud.Render(dl_1280, 1280.0f, 800.0f, 1.0f / 60.0f, s_1280, c_1280);
                const int depth_off_after = dl_1280->_ClipRectStack.Size;
                dl_1280->PopClipRect();
                const auto fb_off_clip = squad_hud.GetLastDrawFeedback();
                ImGui::Render();

                if (!all_vtx_in_800 ||
                    !fb_full_1280.local_card_drawn || !fb_full_1280.teammate_cards_drawn ||
                    !fb_partial_clip.local_card_drawn || !fb_partial_clip.teammate_cards_drawn ||
                    depth_partial_after != depth_partial_before ||
                    !fb_off_clip.local_card_drawn || !fb_off_clip.teammate_cards_drawn ||
                    depth_off_after != depth_off_before) {
                    std::fprintf(stderr,
                                 "[错误] 门禁 1K-6 Aud-C #2 (1280x800 4P+Ctrl+150%%+60%%Y 视口收紧与顶层脏 ClipRect 免疫) 失败! "
                                 "in800=%d full=(%d,%d) partial=(%d,%d depth=%d->%d) off=(%d,%d depth=%d->%d)\n",
                                 all_vtx_in_800 ? 1 : 0,
                                 fb_full_1280.local_card_drawn ? 1 : 0, fb_full_1280.teammate_cards_drawn ? 1 : 0,
                                 fb_partial_clip.local_card_drawn ? 1 : 0, fb_partial_clip.teammate_cards_drawn ? 1 : 0,
                                 depth_partial_before, depth_partial_after,
                                 fb_off_clip.local_card_drawn ? 1 : 0, fb_off_clip.teammate_cards_drawn ? 1 : 0,
                                 depth_off_before, depth_off_after);
                    ImGui::DestroyContext(ctx);
                    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                    return 19;
                }

                // [Aud-C #3] 仅显示自己 (show_team = false) 且全队无 is_local==true 成员时，绝不盗用第一位队友的名字或击杀数
                WorldHudFrameSnapshot s_self_a{};
                Settings              c_self{};
                BuildExtremeFullLoadSnapshot(s_self_a, c_self, 1920.0f, 1080.0f, 1u);
                s_self_a.in_pause_or_mod_menu    = false;
                s_self_a.mvp_show_remaining_sec  = 0.0f;
                c_self.kill.show_team            = false;
                for (int i = 0; i < 4; ++i) {
                    s_self_a.squad[i].is_local = false;
                }
                WorldHudFrameSnapshot s_self_b = s_self_a;
                CopyUtf8Safe(s_self_a.squad[0].name_utf8, "TeammateAlpha");
                s_self_a.kill_stats[0].total_kills    = 888;
                s_self_a.kill_stats[0].heavy_kills    = 77;
                s_self_a.kill_stats[0].friendly_kills = 9;
                s_self_a.kill_stats[0].deaths         = 8;

                CopyUtf8Safe(s_self_b.squad[0].name_utf8, "X");
                s_self_b.kill_stats[0].total_kills    = 1;
                s_self_b.kill_stats[0].heavy_kills    = 0;
                s_self_b.kill_stats[0].friendly_kills = 0;
                s_self_b.kill_stats[0].deaths         = 0;

                auto render_self_only_sig = [&](const WorldHudFrameSnapshot& s, int& out_vtx) -> std::uint64_t {
                    kill_markers_hud.Reset();
                    io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                    ImGui::NewFrame();
                    ImDrawList* dl = ImGui::GetBackgroundDrawList();
                    const int v0 = dl->VtxBuffer.Size;
                    kill_markers_hud.Render(dl, 1920.0f, 1080.0f, 1.0f / 60.0f, s, c_self);
                    out_vtx = dl->VtxBuffer.Size - v0;
                    std::uint64_t h = 14695981039346656037ULL;
                    for (int vi = v0; vi < dl->VtxBuffer.Size; ++vi) {
                        const auto& v = dl->VtxBuffer[vi];
                        h ^= static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(v.pos.x));
                        h *= 1099511628211ULL;
                        h ^= static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(v.uv.x));
                        h *= 1099511628211ULL;
                    }
                    ImGui::Render();
                    return h;
                };
                int vtx_sa = 0, vtx_sb = 0;
                const std::uint64_t sig_sa = render_self_only_sig(s_self_a, vtx_sa);
                const std::uint64_t sig_sb = render_self_only_sig(s_self_b, vtx_sb);
                if (vtx_sa <= 0 || vtx_sa != vtx_sb || sig_sa != sig_sb) {
                    std::fprintf(stderr,
                                 "[错误] 门禁 1K-6 Aud-C #3 (show_team=false 缺本机时禁借队友战绩) 失败! "
                                 "vtx_a=%d vtx_b=%d sig_eq=%d\n",
                                 vtx_sa, vtx_sb, (sig_sa == sig_sb) ? 1 : 0);
                    ImGui::DestroyContext(ctx);
                    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                    return 20;
                }

                // [Aud-C #4] SaveToIni 原子替换失败时绝不用 CREATE_ALWAYS 破坏原 INI，且解锁后重试成功
                const wchar_t* kTestIniPath    = L"build/audc4_headless_guard.ini";
                const wchar_t* kTestIniTmpPath = L"build/audc4_headless_guard.ini.tmp";
                ::DeleteFileW(kTestIniTmpPath);
                ::DeleteFileW(kTestIniPath);
                Settings s_ini_orig{};
                s_ini_orig.kill.text_opacity_pct = 135.0f;
                const bool init_save_ok = config::SaveToIni(s_ini_orig, kTestIniPath);

                // 独占锁住 .ini.tmp 使 SaveToIni 失败，检验正式 INI 不被破坏覆盖
                HANDLE hLockTmp = ::CreateFileW(
                    kTestIniTmpPath, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                Settings s_ini_new{};
                s_ini_new.kill.text_opacity_pct = 75.0f;
                const bool blocked_save_ok = config::SaveToIni(s_ini_new, kTestIniPath);

                Settings s_ini_verify_orig{};
                const bool reload_orig_ok = config::LoadFromIni(s_ini_verify_orig, kTestIniPath);
                if (hLockTmp != INVALID_HANDLE_VALUE) {
                    ::CloseHandle(hLockTmp);
                }
                ::DeleteFileW(kTestIniTmpPath);

                const bool retry_save_ok = config::SaveToIni(s_ini_new, kTestIniPath);
                Settings s_ini_verify_new{};
                const bool reload_new_ok = config::LoadFromIni(s_ini_verify_new, kTestIniPath);
                ::DeleteFileW(kTestIniPath);

                if (!init_save_ok || blocked_save_ok || !reload_orig_ok ||
                    std::fabs(s_ini_verify_orig.kill.text_opacity_pct - 135.0f) > 0.05f ||
                    !retry_save_ok || !reload_new_ok ||
                    std::fabs(s_ini_verify_new.kill.text_opacity_pct - 75.0f) > 0.05f) {
                    std::fprintf(stderr,
                                 "[错误] 门禁 1K-6 Aud-C #4 (原子保存失败保留原 INI 与重试) 失败! "
                                 "init=%d blocked=%d orig=%.1f retry=%d new=%.1f\n",
                                 init_save_ok ? 1 : 0, blocked_save_ok ? 1 : 0,
                                 s_ini_verify_orig.kill.text_opacity_pct,
                                 retry_save_ok ? 1 : 0,
                                 s_ini_verify_new.kill.text_opacity_pct);
                    ImGui::DestroyContext(ctx);
                    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                    return 21;
                }
                // [回归项 #3] 跨插件脏 ImDrawList ClipRect 免疫回归：
                //   注入 PushClipRect((0,0), (10,10), false) 后分别调用 SquadHudRenderer::Render 与
                //   KillAndMarkersHudRenderer::Render，断言两者均正常产出核心顶点、可见反馈为 true，
                //   且退出后 _ClipRectStack.Size 完美回到注入前深度（再 PopClipRect 收尾回初始深度）。
                {
                    WorldHudFrameSnapshot s_dirty{};
                    Settings              c_dirty{};
                    BuildExtremeFullLoadSnapshot(s_dirty, c_dirty, 1920.0f, 1080.0f, 1u);
                    s_dirty.in_pause_or_mod_menu = false;
                    c_dirty.squad.enabled        = true;
                    c_dirty.qscan.enabled        = true;
                    c_dirty.kill.enabled         = true;
                    c_dirty.empty.enabled        = true;

                    io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                    ImGui::NewFrame();
                    ImDrawList* dl_dirty = ImGui::GetBackgroundDrawList();
                    const int base_clip_depth = dl_dirty->_ClipRectStack.Size;
                    dl_dirty->PushClipRect(ImVec2(0.0f, 0.0f), ImVec2(10.0f, 10.0f), false);
                    const int injected_depth = dl_dirty->_ClipRectStack.Size;

                    const int vtx_sq_before = dl_dirty->VtxBuffer.Size;
                    squad_hud.Render(dl_dirty, 1920.0f, 1080.0f, 1.0f / 60.0f, s_dirty, c_dirty);
                    const int vtx_sq_added = dl_dirty->VtxBuffer.Size - vtx_sq_before;
                    const int depth_after_sq = dl_dirty->_ClipRectStack.Size;
                    const auto fb_dirty_sq = squad_hud.GetLastDrawFeedback();

                    const int vtx_km_before = dl_dirty->VtxBuffer.Size;
                    kill_markers_hud.Render(dl_dirty, 1920.0f, 1080.0f, 1.0f / 60.0f, s_dirty, c_dirty);
                    const int vtx_km_added = dl_dirty->VtxBuffer.Size - vtx_km_before;
                    const int depth_after_km = dl_dirty->_ClipRectStack.Size;

                    dl_dirty->PopClipRect();
                    const int final_clip_depth = dl_dirty->_ClipRectStack.Size;
                    ImGui::Render();

                    if (vtx_sq_added <= 0 || vtx_km_added <= 0 ||
                        !fb_dirty_sq.local_card_drawn || !fb_dirty_sq.teammate_cards_drawn ||
                        depth_after_sq != injected_depth || depth_after_km != injected_depth ||
                        final_clip_depth != base_clip_depth) {
                        std::fprintf(stderr,
                                     "[错误] 门禁 1K-7 跨插件脏 ClipRect(0,0,10,10) 免疫回归失败! "
                                     "vtx_sq=%d vtx_km=%d fb=(%d,%d) depth(base=%d inj=%d sq=%d km=%d final=%d)\n",
                                     vtx_sq_added, vtx_km_added,
                                     fb_dirty_sq.local_card_drawn ? 1 : 0, fb_dirty_sq.teammate_cards_drawn ? 1 : 0,
                                     base_clip_depth, injected_depth, depth_after_sq, depth_after_km, final_clip_depth);
                        ImGui::DestroyContext(ctx);
                        if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                        return 22;
                    }
                }

                // [回归项 #2 UI 侧] 支援武器拾取 -> 开火至空仓 -> 热量过载 -> 阵亡 -> 新 unit_ref 复活全状态机：
                //   断言每个阶段 SquadHudRenderer 本地卡 local_card_drawn == true，全顶点有限无塌陷、无栈泄漏！
                {
                    WorldHudFrameSnapshot s_lc{};
                    Settings              c_lc{};
                    BuildExtremeFullLoadSnapshot(s_lc, c_lc, 1920.0f, 1080.0f, 1u);
                    s_lc.in_pause_or_mod_menu = false;
                    c_lc.qscan.enabled        = false;
                    c_lc.squad.enabled        = true;
                    auto& local_m             = s_lc.squad[0];
                    local_m.valid             = true;
                    local_m.is_local          = true;

                    auto verify_stage = [&](const char* stage_name) -> bool {
                        io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                        ImGui::NewFrame();
                        ImDrawList* dl = ImGui::GetBackgroundDrawList();
                        const int c0   = dl->_ClipRectStack.Size;
                        const int v0   = dl->VtxBuffer.Size;
                        squad_hud.Render(dl, 1920.0f, 1080.0f, 1.0f / 60.0f, s_lc, c_lc);
                        const auto fb  = squad_hud.GetLastDrawFeedback();
                        const int added = dl->VtxBuffer.Size - v0;
                        bool all_finite = (added > 0);
                        for (int vi = v0; vi < dl->VtxBuffer.Size; ++vi) {
                            const auto& pt = dl->VtxBuffer[vi].pos;
                            if (!std::isfinite(pt.x) || !std::isfinite(pt.y)) {
                                all_finite = false;
                                break;
                            }
                        }
                        const int c1 = dl->_ClipRectStack.Size;
                        ImGui::Render();
                        if (!fb.local_card_drawn || !all_finite || c1 != c0) {
                            std::fprintf(stderr,
                                         "[错误] 门禁 1K-8 支援武器生命周期阶段 [%s] 失败! "
                                         "local_drawn=%d added=%d finite=%d clip=%d->%d\n",
                                         stage_name, fb.local_card_drawn ? 1 : 0, added,
                                         all_finite ? 1 : 0, c0, c1);
                            return false;
                        }
                        return true;
                    };

                    // 阶段 1: 拾取联动弹药背包支援武器 (GR-8 无后坐力炮 + 弹药背包) 并开火至空仓
                    local_m.is_alive                     = true;
                    local_m.hp                           = 100.0f;
                    local_m.hp_max                       = 100.0f;
                    local_m.support.valid                = true;
                    local_m.support.item_hash            = 0x2233445566778899ULL;
                    CopyUtf8Safe(local_m.support.name_zh, "GR-8 无后坐力炮");
                    local_m.support.rounds_in_mag        = 1;
                    local_m.support.mag_capacity         = 1;
                    local_m.support.spare_mags           = 5;
                    local_m.support.max_mags             = 5;
                    local_m.support.is_heat_weapon       = false;
                    local_m.backpack.valid               = true;
                    local_m.backpack.kind                = BackpackKind::AmmoPack_AC_RR_Spear_Airburst;
                    local_m.backpack.deposit_valid       = true;
                    local_m.backpack.charges_current     = 5;
                    local_m.backpack.charges_max         = 5;
                    CopyUtf8Safe(local_m.backpack.name_zh, "无后坐力炮弹药包");
                    if (!verify_stage("1-拾取联动支援武器")) {
                        ImGui::DestroyContext(ctx);
                        if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                        return 23;
                    }

                    // 连续开火至空仓
                    local_m.support.rounds_in_mag    = 0;
                    local_m.support.spare_mags       = 0;
                    local_m.backpack.charges_current = 0;
                    if (!verify_stage("2-联动支援武器打空")) {
                        ImGui::DestroyContext(ctx);
                        if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                        return 23;
                    }

                    // 阶段 3: 切换热量冷却武器 (LAS-98 激光大炮) 并过热至 1.0f 空散热片
                    local_m.support.is_heat_weapon = true;
                    local_m.support.heat_ratio     = 1.0f;
                    local_m.support.heatsinks_left = 0;
                    local_m.support.spare_mags     = 0;
                    local_m.support.max_mags       = 2;
                    CopyUtf8Safe(local_m.support.name_zh, "LAS-98 激光大炮");
                    if (!verify_stage("3-热量武器过热")) {
                        ImGui::DestroyContext(ctx);
                        if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                        return 23;
                    }

                    // 阶段 4: 切换单发一次性筒子 (EAT-17) 并击发打空 + 极端脏值容错 (NaN heat / 0容量)
                    local_m.support.is_heat_weapon = false;
                    local_m.support.rounds_in_mag  = 0;
                    local_m.support.mag_capacity   = 1;
                    local_m.support.spare_mags     = 0;
                    local_m.support.max_mags       = 0;
                    local_m.support.heat_ratio     = std::numeric_limits<float>::quiet_NaN();
                    CopyUtf8Safe(local_m.support.name_zh, "EAT-17 消耗性反坦克武器");
                    if (!verify_stage("4-EAT17空仓与脏值")) {
                        ImGui::DestroyContext(ctx);
                        if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                        return 23;
                    }

                    // 阶段 5: 阵亡 (is_alive=false, hp=0, 支援武器掉落)
                    local_m.is_alive       = false;
                    local_m.hp             = 0.0f;
                    local_m.support.valid  = false;
                    local_m.backpack.valid = false;
                    if (!verify_stage("5-阵亡")) {
                        ImGui::DestroyContext(ctx);
                        if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                        return 23;
                    }

                    // 阶段 6: 以新 avatar_entity_id / unit_ref 复活并重新拾取支援武器
                    local_m.unit_ref                 = (static_cast<std::uint64_t>((4u << 22) | 99u) << 32u) | 0x00077777ULL;
                    local_m.is_alive                 = true;
                    local_m.hp                       = 100.0f;
                    local_m.hp_max                   = 100.0f;
                    local_m.support.valid            = true;
                    local_m.support.is_heat_weapon   = false;
                    local_m.support.heat_ratio       = 0.0f;
                    local_m.support.rounds_in_mag    = 10;
                    local_m.support.mag_capacity     = 10;
                    local_m.support.spare_mags       = 50;
                    local_m.support.max_mags         = 50;
                    CopyUtf8Safe(local_m.support.name_zh, "AC-8 机炮");
                    local_m.backpack.valid           = true;
                    local_m.backpack.kind            = BackpackKind::AmmoPack_AC_RR_Spear_Airburst;
                    local_m.backpack.deposit_valid   = true;
                    local_m.backpack.charges_current = 10;
                    local_m.backpack.charges_max     = 10;
                    if (!verify_stage("6-新unit_ref复活重拾支援武器")) {
                        ImGui::DestroyContext(ctx);
                        if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                        return 23;
                    }
                }
            }

            std::printf("[门禁 1K] Bug#1(禁reserve+反馈) / Bug#2(QScan移动双帧+禁过期回退+单开) / 02 / 04 / 05 / Aud-C#1..#4 / 脏ClipRect免疫 / 支援武器全生命周期 UI 专项回归全部通过\n");
        }

        // (1K-7) R2 三大专项 UI 回归：
        //   a) 模拟宿主 4,638 字 ImFont (故意缺失 绫 U+7EEB 与 𫚉 U+2B689) + D3D12TexManager GDI 光栅化 + DrawTextUtf8WithFallback / MeasureTextUtf8WithFallback
        //   b) render::SanitizeUtf8InPlace 半字截断 ("冰羽\xE7\xBB" -> "冰羽") 与 4 字节汉字保留
        //   c) ProjectToNativeMinimap (has_affine_origin=true, tx/ty 仿射投影 + cx/cy/radius 裁剪)
        //   d) AMW-20 尖峰 (0xB814EECE17533BC4) 与 AMW-20 尖峰弹药包 (0x0949EEB3DC920324) UI 图标/名称脱离飞矛
        {
#if IF_HAS_HUD_DRAW_HELPERS && IF_HAS_D3D12_TEX_MANAGER
            // a) 构造故意缺少 绫 (U+7EEB) 与 𫚉 (U+2B689) 的模拟宿主 ImFont
            ImFontAtlas sim_atlas{};
            ImFont* sim_font = nullptr;
            {
                ImFontGlyphRangesBuilder rb;
                rb.AddText("冰羽刺全场最佳重型威胁0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz :");
                static ImVector<ImWchar> s_sim_ranges;
                s_sim_ranges.clear();
                rb.BuildRanges(&s_sim_ranges);
                const DWORD sim_font_attr = ::GetFileAttributesA("C:\\Windows\\Fonts\\msyh.ttc");
                if (sim_font_attr != INVALID_FILE_ATTRIBUTES) {
                    ImFontConfig scfg{};
                    scfg.FontNo = 0;
                    sim_font = sim_atlas.AddFontFromFileTTF("C:\\Windows\\Fonts\\msyh.ttc", 18.0f, &scfg, s_sim_ranges.Data);
                }
                if (!sim_font) {
                    sim_font = sim_atlas.AddFontDefault();
                }
                unsigned char* spx = nullptr;
                int sw = 0, sh = 0;
                sim_atlas.GetTexDataAsRGBA32(&spx, &sw, &sh);
                sim_atlas.SetTexID(static_cast<ImTextureID>(0x1099ULL));
            }

            const bool host_has_bing = icefeather::render::HasHostGlyph(sim_font, 0x51B0u);
            const bool host_has_ling = icefeather::render::HasHostGlyph(sim_font, 0x7EEBu);
            const bool host_has_smp4 = icefeather::render::HasHostGlyph(sim_font, 0x2B689u);
            const bool miss_ling_str = icefeather::render::HasAnyMissingGlyph(sim_font, "冰羽绫纱");
            const bool miss_smp4_str = icefeather::render::HasAnyMissingGlyph(sim_font, "刺𫚉");

            // 启动 D3D12TexManager 外部纹理上传模拟 (5 基础槽 + 第 6 槽 FallbackGlyphAtlas1024)
            static std::vector<ImTextureID> s_fb_created_ids;
            static std::size_t s_fb_destroyed_cnt = 0u;
            s_fb_created_ids.clear();
            s_fb_destroyed_cnt = 0u;
            auto mock_create_tex = [](const void* rgba, std::uint32_t w, std::uint32_t h, void*) noexcept -> ImTextureID {
                if (!rgba || w == 0u || h == 0u) return ImTextureID{0};
                const ImTextureID id = static_cast<ImTextureID>(0x8800ULL + s_fb_created_ids.size());
                s_fb_created_ids.push_back(id);
                return id;
            };
            auto mock_destroy_tex = [](ImTextureID, void*) noexcept {
                ++s_fb_destroyed_cnt;
            };

            icefeather::render::D3D12TexManager fb_mgr{};
            fb_mgr.Initialize();
            fb_mgr.SetExternalTextureUploader(mock_create_tex, mock_destroy_tex, nullptr);
            const std::size_t prewarm_n = fb_mgr.PrewarmStaticFallbackGlyphs();
            const auto* ent_ling = fb_mgr.EnsureFallbackGlyph(0x7EEBu);
            const auto* ent_du   = fb_mgr.EnsureFallbackGlyph(0x6E0Eu);
            const auto* ent_smp4 = fb_mgr.EnsureFallbackGlyph(0x2B689u);
            const bool fb_flush_ok = fb_mgr.FlushFallbackGlyphAtlas(nullptr);
            const auto fb_diag     = fb_mgr.GetFallbackGlyphDiagnostics();
            const ImTextureID fb_tex = fb_mgr.GetFallbackGlyphAtlasTexture();

            // 校验 GDI 光栅化在 CPU 镜像中产生非零直通 Alpha 像素且非豆腐块
            bool gdi_alpha_ok = false;
            if (ent_ling && ent_ling->valid && !ent_ling->is_synthetic &&
                ent_du && ent_du->valid && !ent_du->is_synthetic &&
                ent_smp4 && ent_smp4->valid && !ent_smp4->is_synthetic) {
                bool a_ling = false, a_smp4 = false;
                for (int iy = 0; iy < 32 && !a_ling; ++iy) {
                    for (int ix = 0; ix < 32; ++ix) {
                        const std::uint32_t px = static_cast<std::uint32_t>(ent_ling->u0 * 1024.0f) + static_cast<std::uint32_t>(ix);
                        const std::uint32_t py = static_cast<std::uint32_t>(ent_ling->v0 * 1024.0f) + static_cast<std::uint32_t>(iy);
                        std::uint8_t rgba[4]{};
                        if (fb_mgr.SampleFallbackGlyphAtlasCpuRgba(px, py, rgba) && rgba[3] > 0u) {
                            a_ling = true;
                            break;
                        }
                    }
                }
                for (int iy = 0; iy < 32 && !a_smp4; ++iy) {
                    for (int ix = 0; ix < 32; ++ix) {
                        const std::uint32_t px = static_cast<std::uint32_t>(ent_smp4->u0 * 1024.0f) + static_cast<std::uint32_t>(ix);
                        const std::uint32_t py = static_cast<std::uint32_t>(ent_smp4->v0 * 1024.0f) + static_cast<std::uint32_t>(iy);
                        std::uint8_t rgba[4]{};
                        if (fb_mgr.SampleFallbackGlyphAtlasCpuRgba(px, py, rgba) && rgba[3] > 0u) {
                            a_smp4 = true;
                            break;
                        }
                    }
                }
                gdi_alpha_ok = a_ling && a_smp4;
            }

            // 未上传格 (鮟 U+9B9F，不调用 Flush) 必须被桥接返回 ImTextureID{0}，并由有效宿主字体纹理走 CPU 微矩形回退绘制
            const auto* ent_unuploaded = fb_mgr.EnsureFallbackGlyph(0x9B9Fu);
            const bool unuploaded_gated_ok =
                (ent_unuploaded && ent_unuploaded->valid && !ent_unuploaded->is_synthetic &&
                 icefeather::render::detail::BridgeGetFallbackGlyphAtlasTexture(ent_unuploaded->cell_index) == ImTextureID{0});

            bool used_fb_measure = false;
            const ImVec2 measured_fb = icefeather::render::MeasureTextUtf8WithFallback(
                sim_font, 24.0f, "冰羽绫纱 刺𫚉", nullptr, &used_fb_measure);

            // 使用 sim_font (有效宿主 TexID=0x1099) 驱动 DrawTextUtf8WithFallback，验证同时发出 FallbackGlyphAtlas 图像 Quad +
            // 未上传新格走 CPU 微矩形且全流程 0 条 ImTextureID{0} DrawCmd 与 0 栈泄漏
            io.DisplaySize = ImVec2(1920.0f, 1080.0f);
            io.DeltaTime   = 1.0f / 60.0f;
            ImGui::NewFrame();
            ImDrawList* dl_fb = ImGui::GetBackgroundDrawList();
            const int tex_depth_before = dl_fb->_TextureIdStack.Size;
            const int vtx_fb0 = dl_fb->VtxBuffer.Size;
            icefeather::render::DrawTextUtf8WithFallback(
                dl_fb, sim_font, 24.0f, ImVec2(120.0f, 120.0f), IM_COL32(255, 255, 255, 255), "冰羽绫纱 刺𫚉");
            const int vtx_fb_drawn = dl_fb->VtxBuffer.Size - vtx_fb0;

            const int vtx_unup0 = dl_fb->VtxBuffer.Size;
            icefeather::render::DrawTextUtf8WithFallback(
                dl_fb, sim_font, 24.0f, ImVec2(120.0f, 160.0f), IM_COL32(255, 255, 255, 255), "鮟");
            const int vtx_unup_drawn = dl_fb->VtxBuffer.Size - vtx_unup0;
            const int tex_depth_leak = dl_fb->_TextureIdStack.Size - tex_depth_before;

            bool emitted_fb_tex_cmd = false;
            int  null_tex_cmd_cnt   = 0;
            for (int ci = 0; ci < dl_fb->CmdBuffer.Size; ++ci) {
                if (dl_fb->CmdBuffer[ci].ElemCount > 0u) {
                    const ImTextureID tid = dl_fb->CmdBuffer[ci].GetTexID();
                    if (tid == fb_tex) emitted_fb_tex_cmd = true;
                    if (tid == ImTextureID{0}) ++null_tex_cmd_cnt;
                }
            }
            ImGui::Render();

            fb_mgr.Shutdown();

            // #597 安全守卫：当 fb_tex==0 且 host_font_tex==0 时，DrawTextUtf8WithFallback 绝不可提交任何 ImTextureID{0} DrawCmd！
            sim_atlas.SetTexID(ImTextureID{0});
            ImGui::NewFrame();
            ImDrawList* dl_notex = ImGui::GetBackgroundDrawList();
            icefeather::render::DrawTextUtf8WithFallback(
                dl_notex, sim_font, 24.0f, ImVec2(120.0f, 200.0f), IM_COL32(255, 255, 255, 255), "绫𫚉");
            int zero_tex_path_null_cmds = 0;
            for (int ci = 0; ci < dl_notex->CmdBuffer.Size; ++ci) {
                if (dl_notex->CmdBuffer[ci].ElemCount > 0u && dl_notex->CmdBuffer[ci].GetTexID() == ImTextureID{0}) {
                    ++zero_tex_path_null_cmds;
                }
            }
            ImGui::Render();
            sim_atlas.SetTexID(static_cast<ImTextureID>(0x1099ULL));

            // b) render::SanitizeUtf8InPlace 半字截断清洗 + 完整 4 字节 UTF-8 ("刺𫚉") 保留
            char ui_trunc[32]{};
            std::memcpy(ui_trunc, "冰羽\xE7\xBB", 9u);
            icefeather::render::SanitizeUtf8InPlace(ui_trunc, sizeof(ui_trunc));
            char ui_smp4[32]{};
            std::memcpy(ui_smp4, "刺\xF0\xAB\x9A\x89", 8u);
            icefeather::render::SanitizeUtf8InPlace(ui_smp4, sizeof(ui_smp4));
            const bool utf8_clean_ok =
                (std::strcmp(ui_trunc, "冰羽") == 0) &&
                (std::strcmp(ui_smp4, "刺\xF0\xAB\x9A\x89") == 0);

            if (host_has_ling || host_has_smp4 || !miss_ling_str || !miss_smp4_str ||
                prewarm_n == 0u || !fb_flush_ok || !fb_diag.atlas_ready || fb_tex == ImTextureID{0} ||
                !gdi_alpha_ok || !unuploaded_gated_ok || !used_fb_measure || measured_fb.x < 60.0f ||
                vtx_fb_drawn <= 0 || vtx_unup_drawn <= 0 || tex_depth_leak != 0 ||
                !emitted_fb_tex_cmd || null_tex_cmd_cnt != 0 || zero_tex_path_null_cmds != 0 ||
                s_fb_destroyed_cnt != s_fb_created_ids.size() || !utf8_clean_ok) {
                std::fprintf(stderr,
                             "[错误] 门禁 1K-7a/b (缺字GDI图集+未上传格门控+零ImTextureID0+UTF8清洗) 失败! "
                             "bing=%d ling=%d smp4=%d miss=(%d,%d) pre=%zu flush=%d ready=%d alpha=%d unup_gate=%d "
                             "meas=(%d,%.1f) vtx=(%d,%d) leak=%d fb_cmd=%d null_cmd=(%d,%d) srv=(%zu/%zu) utf8=%d\n",
                             host_has_bing ? 1 : 0, host_has_ling ? 1 : 0, host_has_smp4 ? 1 : 0,
                             miss_ling_str ? 1 : 0, miss_smp4_str ? 1 : 0, prewarm_n,
                             fb_flush_ok ? 1 : 0, fb_diag.atlas_ready ? 1 : 0, gdi_alpha_ok ? 1 : 0,
                             unuploaded_gated_ok ? 1 : 0,
                             used_fb_measure ? 1 : 0, measured_fb.x, vtx_fb_drawn, vtx_unup_drawn,
                             tex_depth_leak, emitted_fb_tex_cmd ? 1 : 0, null_tex_cmd_cnt,
                             zero_tex_path_null_cmds, s_fb_destroyed_cnt, s_fb_created_ids.size(),
                             utf8_clean_ok ? 1 : 0);
                ImGui::DestroyContext(ctx);
                if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                return 24;
            }
            (void)host_has_bing;
#endif

            // c) ProjectToNativeMinimap (非零 tx/ty 控件仿射原点 + 绕 cx/cy/radius 贴边裁剪 + 合法 0,0 原点) + ShouldDrawMinimapItem 2D 平面距离
            {
                NativeMinimapViewState mv_aff{};
                mv_aff.hud_visible       = true;
                mv_aff.ready             = true;
                mv_aff.map_open          = true;
                mv_aff.matrix_valid      = true;
                mv_aff.cx                = 960.0f;
                mv_aff.cy                = 340.0f;
                mv_aff.tx                = 984.0f; // +24px 偏移自 cx
                mv_aff.ty                = 356.0f;
                mv_aff.has_affine_origin = true;
                mv_aff.radius            = 240.0f;
                mv_aff.scale             = 2.0f;
                mv_aff.xx = 1.0f; mv_aff.xy = 0.0f; mv_aff.yx = 0.0f; mv_aff.yy = 1.0f;
                mv_aff.curve = 0.0f; mv_aff.view_w = 1920.0f; mv_aff.view_h = 1080.0f;
                const auto p_aff = ProjectToNativeMinimap(mv_aff, 0.0f, 0.0f, 1920.0f, 1080.0f, 1.0f);
                // 点 (+115m, 0m) -> dx = +230px -> x = 984+230 = 1214 (距 tx 为 230 < 240，但距 cx=960 为 254 > 240 -> 必须出圆被裁剪!)
                const auto p_edge_out = ProjectToNativeMinimap(mv_aff, 115.0f, 0.0f, 1920.0f, 1080.0f, 1.0f);

                // 合法 (tx=0, ty=0, has_affine_origin=true) 时绝不误退回非零 (cx, cy)
                NativeMinimapViewState mv_zero = mv_aff;
                mv_zero.tx = 0.0f;
                mv_zero.ty = 0.0f;
                mv_zero.has_affine_origin = true;
                const auto p_zero = ProjectToNativeMinimap(mv_zero, 0.0f, 0.0f, 1920.0f, 1080.0f, 1.0f);

                // ShouldDrawMinimapItem 优先使用 2D 水平距离 minimap_dist_2d_m (不受高差 3D 距离干扰)
                EmptyWeaponSettings mm_cfg{};
                mm_cfg.enabled                = true;
                mm_cfg.minimap_enabled        = true;
                mm_cfg.minimap_max_distance_m = 50.0f;
                EmptySupportWeaponItem item_2d_in{};
                item_2d_in.is_empty          = true;
                item_2d_in.is_teammate       = false;
                item_2d_in.distance_m        = 62.0f; // 3D 斜距 > 50m
                item_2d_in.minimap_dist_2d_m = 42.0f; // 2D 平面距 <= 50m -> 必须显示!
                EmptySupportWeaponItem item_2d_out = item_2d_in;
                item_2d_out.distance_m        = 42.0f;
                item_2d_out.minimap_dist_2d_m = 56.0f; // 2D 平面距 > 50m -> 必须拒画!
                const bool draw_2d_in  = ShouldDrawMinimapItem(item_2d_in, mm_cfg);
                const bool draw_2d_out = ShouldDrawMinimapItem(item_2d_out, mm_cfg);

                if (!p_aff.valid || !p_aff.inside_circle ||
                    std::fabs(p_aff.screen_x - 984.0f) > 1e-2f ||
                    std::fabs(p_aff.screen_y - (1080.0f - 356.0f)) > 1e-2f ||
                    !p_edge_out.valid || p_edge_out.inside_circle ||
                    !p_zero.valid || std::fabs(p_zero.screen_x - 0.0f) > 1e-2f ||
                    std::fabs(p_zero.screen_y - 1080.0f) > 1e-2f ||
                    !draw_2d_in || draw_2d_out) {
                    std::fprintf(stderr,
                                 "[错误] 门禁 1K-7c (Tab小地图 tx/ty 仿射原点/贴边裁剪/0,0放行/2D距过滤) 失败! "
                                 "aff=(%d,%d,%.1f,%.1f) edge_in=%d zero=(%.1f,%.1f) draw2d=(%d,%d)\n",
                                 p_aff.valid ? 1 : 0, p_aff.inside_circle ? 1 : 0, p_aff.screen_x, p_aff.screen_y,
                                 p_edge_out.inside_circle ? 1 : 0, p_zero.screen_x, p_zero.screen_y,
                                 draw_2d_in ? 1 : 0, draw_2d_out ? 1 : 0);
                    ImGui::DestroyContext(ctx);
                    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                    return 25;
                }
            }

            // d) AMW-20 尖峰 (164u)、AMW-20 尖峰弹药包 (119u 非 100u/102u) 与极速指挥棒 (90u 非 175u) 实际发射图标 UV 验证
            {
                using namespace icefeather::textures::complete_catalog;
                const std::int32_t apex_idx  = LookupExactIconIndex(0xB814EECE17533BC4ULL);
                const std::int32_t apack_idx = LookupExactIconIndex(0x0949EEB3DC920324ULL);
                const std::int32_t baton_idx = LookupExactIconIndex(0x274C93633BAB564BULL);
                const char*        apex_zh   = LookupCatalogNameZh(0xB814EECE17533BC4ULL);
                const char*        apex_en   = LookupCatalogNameEn(0xB814EECE17533BC4ULL);
                if (apex_idx != 164 || apack_idx != -1 || baton_idx != 90 ||
                    !apex_zh || std::strcmp(apex_zh, "AMW-20 尖峰") != 0 ||
                    !apex_en || std::strcmp(apex_en, "AMW-20 Apex") != 0) {
                    std::fprintf(stderr, "[错误] 门禁 1K-7d AMW-20 尖峰/极速指挥棒目录回归失败! (apex=%d apack=%d baton=%d)\n",
                                 apex_idx, apack_idx, baton_idx);
                    ImGui::DestroyContext(ctx);
                    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                    return 26;
                }

                constexpr ImTextureID kMockEquipAtlas = static_cast<ImTextureID>(0x3099ULL);
                SquadHudTextures sq_uv_tex{};
                sq_uv_tex.equipment_atlas_1024 = kMockEquipAtlas;
                KillAndMarkersHudTextures km_uv_tex{};
                km_uv_tex.equipment_atlas_1024 = kMockEquipAtlas;
                squad_hud.SetTextures(sq_uv_tex);
                kill_markers_hud.SetTextures(km_uv_tex);

                WorldHudFrameSnapshot apex_snap{};
                apex_snap.phase              = GamePhase::InMission;
                apex_snap.view_proj_valid    = true;
                BuildStandardViewProjMatrix(apex_snap.view_proj, 1920.0f / 1080.0f);
                apex_snap.squad_count        = 1;
                apex_snap.squad[0].valid     = true;
                apex_snap.squad[0].is_local  = true;
                apex_snap.squad[0].is_alive  = true;
                apex_snap.squad[0].support.valid         = true;
                apex_snap.squad[0].support.item_hash     = 0xB814EECE17533BC4ULL;
                apex_snap.squad[0].support.icon_kind     = WeaponIcon_AntiMaterielRifle;
                apex_snap.squad[0].support.rounds_in_mag = 4;
                apex_snap.squad[0].support.mag_capacity  = 5;
                apex_snap.squad[0].backpack.valid        = true;
                apex_snap.squad[0].backpack.kind         = BackpackKind::AmmoPack_AC_RR_Spear_Airburst;
                apex_snap.squad[0].backpack.item_hash    = 0x0949EEB3DC920324ULL;
                apex_snap.squad[0].backpack.deposit_valid   = true;
                apex_snap.squad[0].backpack.charges_current = 3;
                apex_snap.squad[0].backpack.charges_max     = 4;
                CopyUtf8Safe(apex_snap.squad[0].name_utf8, "冰羽绫纱");

                apex_snap.empty_weapon_count           = 2;
                apex_snap.empty_weapons[0].unit_ref    = 0x720001ULL;
                apex_snap.empty_weapons[0].item_hash   = 0xB814EECE17533BC4ULL;
                apex_snap.empty_weapons[0].is_empty    = false;
                apex_snap.empty_weapons[0].is_backpack = false;
                apex_snap.empty_weapons[0].icon_kind   = WeaponIcon_AntiMaterielRifle;
                apex_snap.empty_weapons[0].ammo_cur    = 4;
                apex_snap.empty_weapons[0].ammo_max    = 5;
                apex_snap.empty_weapons[0].distance_m  = 14.0f;
                apex_snap.empty_weapons[0].minimap_dist_2d_m = 14.0f;
                apex_snap.empty_weapons[0].world_pos[0] = -2.0f;
                apex_snap.empty_weapons[0].world_pos[1] = 0.5f;
                apex_snap.empty_weapons[0].world_pos[2] = 14.0f;
                CopyUtf8Safe(apex_snap.empty_weapons[0].name_zh, "AMW-20 尖峰");

                apex_snap.empty_weapons[1].unit_ref    = 0x720002ULL;
                apex_snap.empty_weapons[1].item_hash   = 0x0949EEB3DC920324ULL;
                apex_snap.empty_weapons[1].is_empty    = true;
                apex_snap.empty_weapons[1].is_backpack = true;
                apex_snap.empty_weapons[1].icon_kind   = static_cast<std::int32_t>(BackpackKind::AmmoPack_AC_RR_Spear_Airburst);
                apex_snap.empty_weapons[1].ammo_cur    = 0;
                apex_snap.empty_weapons[1].ammo_max    = 4;
                apex_snap.empty_weapons[1].distance_m  = 18.0f;
                apex_snap.empty_weapons[1].minimap_dist_2d_m = 18.0f;
                apex_snap.empty_weapons[1].world_pos[0] = 2.0f;
                apex_snap.empty_weapons[1].world_pos[1] = 0.5f;
                apex_snap.empty_weapons[1].world_pos[2] = 18.0f;
                CopyUtf8Safe(apex_snap.empty_weapons[1].name_zh, "AMW-20 尖峰弹药包");

                Settings apex_cfg{};
                apex_cfg.master.enabled                = true;
                apex_cfg.master.mod_squad              = true;
                apex_cfg.master.mod_empty              = true;
                apex_cfg.squad.enabled                 = true;
                apex_cfg.empty.enabled                 = true;
                apex_cfg.empty.show_all_own_gear       = true;
                apex_cfg.empty.screen_marker_enabled   = true;

                io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                io.DeltaTime   = 1.0f / 60.0f;
                ImGui::NewFrame();
                ImDrawList* dl_apex = ImGui::GetBackgroundDrawList();
                const int va0 = dl_apex->VtxBuffer.Size;
                squad_hud.Render(dl_apex, 1920.0f, 1080.0f, 1.0f / 60.0f, apex_snap, apex_cfg);
                kill_markers_hud.RenderEmptyWeaponsOverlay(dl_apex, 1920.0f, 1080.0f, apex_snap, apex_cfg);
                const int va_drawn = dl_apex->VtxBuffer.Size - va0;

                // 直接检查装备图集 (kMockEquipAtlas) 发出的真实顶点 UV：必须命中 164u (尖峰) 与 119u (通用弹药包)，
                // 严禁出现 173u (飞矛)、102u (飞矛包) 或 100u (AC-8 包)！
                const auto& ic_164 = icefeather::textures::kEquipmentIcons[164u];
                const auto& ic_173 = icefeather::textures::kEquipmentIcons[173u];
                const auto& ic_119 = icefeather::textures::kEquipmentIcons[119u];
                const auto& ic_102 = icefeather::textures::kEquipmentIcons[102u];
                const auto& ic_100 = icefeather::textures::kEquipmentIcons[100u];
                auto uv_match = [](const ImVec2& uv, const icefeather::textures::EquipmentIconDesc& d) {
                    return std::fabs(uv.x - d.u0) < 2e-3f && std::fabs(uv.y - d.v0) < 2e-3f;
                };
                bool hit_164 = false, hit_119 = false, bad_173 = false, bad_102 = false, bad_100 = false;
                for (int ci = 0; ci < dl_apex->CmdBuffer.Size; ++ci) {
                    const ImDrawCmd& cmd = dl_apex->CmdBuffer[ci];
                    if (cmd.ElemCount == 0u || cmd.GetTexID() != kMockEquipAtlas) continue;
                    for (unsigned int ei = 0u; ei < cmd.ElemCount; ++ei) {
                        const std::size_t vi = static_cast<std::size_t>(dl_apex->IdxBuffer[cmd.IdxOffset + ei]) +
                                               static_cast<std::size_t>(cmd.VtxOffset);
                        if (vi >= static_cast<std::size_t>(dl_apex->VtxBuffer.Size)) continue;
                        const ImVec2 uv = dl_apex->VtxBuffer[static_cast<int>(vi)].uv;
                        if (uv_match(uv, ic_164)) hit_164 = true;
                        if (uv_match(uv, ic_119)) hit_119 = true;
                        if (uv_match(uv, ic_173)) bad_173 = true;
                        if (uv_match(uv, ic_102)) bad_102 = true;
                        if (uv_match(uv, ic_100)) bad_100 = true;
                    }
                }
                ImGui::Render();

                // 恢复空纹理态，不干扰后续通道 A 压测
                squad_hud.SetTextures(SquadHudTextures{});
                kill_markers_hud.SetTextures(KillAndMarkersHudTextures{});

                if (va_drawn <= 0 || !hit_164 || !hit_119 || bad_173 || bad_102 || bad_100) {
                    std::fprintf(stderr,
                                 "[错误] 门禁 1K-7d AMW-20 尖峰/弹药包实际发射 UV 验证失败! "
                                 "vtx=%d hit164=%d hit119=%d bad(173=%d,102=%d,100=%d)\n",
                                 va_drawn, hit_164 ? 1 : 0, hit_119 ? 1 : 0,
                                 bad_173 ? 1 : 0, bad_102 ? 1 : 0, bad_100 ? 1 : 0);
                    ImGui::DestroyContext(ctx);
                    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                    return 26;
                }

                // e) DrawOutlinedTextFast 前景顶点预算优先守卫（AllowVtxOffset=false 临近 65535 顶点上限时跳过黑描边保底画亮色前景字）
                io.BackendFlags &= ~ImGuiBackendFlags_RendererHasVtxOffset;
                ImGui::NewFrame();
                ImDrawList* dl_bud = ImGui::GetBackgroundDrawList();
                // 预填充至接近 16-bit 65535 安全预算，仅留约 90 个顶点（不足 5*28=140 描边+前景，但足够单份亮色前景文字！）
                while (dl_bud->VtxBuffer.Size < 65010) {
                    dl_bud->AddRectFilled(ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), IM_COL32(0, 0, 0, 255));
                }
                const int vb_before = dl_bud->VtxBuffer.Size;
                WorldHudFrameSnapshot bud_snap{};
                bud_snap.phase              = GamePhase::InMission;
                bud_snap.empty_weapon_count = 1;
                bud_snap.empty_weapons[0].unit_ref    = 0ULL;
                bud_snap.empty_weapons[0].item_hash   = 0xB814EECE17533BC4ULL;
                bud_snap.empty_weapons[0].on_screen   = true;
                bud_snap.empty_weapons[0].screen_x    = 0.50f;
                bud_snap.empty_weapons[0].screen_y    = 0.50f;
                bud_snap.empty_weapons[0].distance_m  = 15.0f;
                bud_snap.empty_weapons[0].is_empty    = false;
                bud_snap.empty_weapons[0].ammo_cur    = 4;
                bud_snap.empty_weapons[0].ammo_max    = 5;
                CopyUtf8Safe(bud_snap.empty_weapons[0].name_zh, "AMW");
                kill_markers_hud.RenderEmptyWeaponsOverlay(dl_bud, 1920.0f, 1080.0f, bud_snap, apex_cfg);
                int bright_fg_vtx = 0;
                for (int vi = vb_before; vi < dl_bud->VtxBuffer.Size; ++vi) {
                    const ImU32 c = dl_bud->VtxBuffer[vi].col;
                    const unsigned r = (c >> IM_COL32_R_SHIFT) & 0xFFu;
                    const unsigned g = (c >> IM_COL32_G_SHIFT) & 0xFFu;
                    const unsigned b = (c >> IM_COL32_B_SHIFT) & 0xFFu;
                    const unsigned a = (c >> IM_COL32_A_SHIFT) & 0xFFu;
                    if (a > 128u && (r + g + b) > 300u) {
                        ++bright_fg_vtx;
                    }
                }
                ImGui::Render();
                io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
                if (bright_fg_vtx <= 0) {
                    std::fprintf(stderr,
                                 "[错误] 门禁 1K-7e 临近 16-bit 顶点上限时前景文字被描边挤占 (bright_fg_vtx=%d)!\n",
                                 bright_fg_vtx);
                    ImGui::DestroyContext(ctx);
                    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                    return 27;
                }
            }

            std::printf("[门禁 1K-7] R2 全项专项 UI 回归 (缺字GDI图集+未上传格门控+零ImTextureID0 / UTF-8 4B / tx,ty裁剪+2D距 / AMW-20真UV / 顶点预算保前景) PASS!\n");
        }

        // ====================================================================
        // 门禁 1K-9 (极简透明版 1024 原生图标 + 200% 最大字号 + LV.150 + UTF-8 省略 + 共享 1024 图集)
        //   a) 原生 3:1 横向 Stim + 多型号手雷 (G-123/G-16/G-11/G/SH-39/默认G-12) + AMW-20 尖峰/弹药包
        //      (同时覆盖 BuildPreviewMockRows 演示模式与手工 4P 快照，及本地低针/低雷告警变色同步)
        //   b) text_size_pct = 100% vs 200% 名字真实顶点字高解锁 (>1.30x 破旧 26*u 死锁) 且 0 碰血条/0 越顶框
        //   c) LV.150 在存活本地 / 存活队友 / 阵亡队友全场景精准渲染 (level=0 不画 LV.) + 超长名安全 "..." 且不挤出右安全区
        //   d) KillAndMarkersHudRenderer 共享 native_icons_atlas_1024 (3D 掉落标 & Tab 小地图命中 AMW-20 尖峰/弹药包) + HasAnyTexture() 新 5 句柄契约
        // ====================================================================
#if IF_HAS_LOSSLESS_ATLAS_RC
        {
            constexpr ImTextureID kMockNative1024     = static_cast<ImTextureID>(0x4101ULL);
            constexpr ImTextureID kMockNative1024Mip1 = static_cast<ImTextureID>(0x4111ULL);
            constexpr ImTextureID kMockNative1024Mip2 = static_cast<ImTextureID>(0x4121ULL);
            constexpr ImTextureID kMockEquip1024_9    = static_cast<ImTextureID>(0x4102ULL);
            constexpr ImTextureID kMockEquip1024Mip1  = static_cast<ImTextureID>(0x4112ULL);

            auto is_native1024_tex = [&](ImTextureID tid) noexcept -> bool {
                return tid == kMockNative1024 || tid == kMockNative1024Mip1 || tid == kMockNative1024Mip2;
            };

            struct QuadInfo {
                ImTextureID tex{0};
                float       x0{0.0f}, y0{0.0f}, x1{0.0f}, y1{0.0f};
                float       u0{0.0f}, v0{0.0f}, u1{0.0f}, v1{0.0f};
                ImU32       col{0u};
            };

            auto collect_quads = [](const ImDrawList* dl, int start_cmd = 0) -> std::vector<QuadInfo> {
                std::vector<QuadInfo> out;
                if (dl == nullptr) return out;
                for (int ci = start_cmd; ci < dl->CmdBuffer.Size; ++ci) {
                    const ImDrawCmd& cmd = dl->CmdBuffer[ci];
                    if (cmd.ElemCount < 6u) continue;
                    const ImTextureID tid = cmd.GetTexID();
                    for (unsigned int ei = 0u; ei + 5u < cmd.ElemCount; ei += 6u) {
                        float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
                        float u0 = 1e30f, v0 = 1e30f, u1 = -1e30f, v1 = -1e30f;
                        ImU32 col = 0u;
                        bool  valid_q = true;
                        for (unsigned int k = 0u; k < 6u; ++k) {
                            const std::size_t vi = static_cast<std::size_t>(dl->IdxBuffer[cmd.IdxOffset + ei + k]) +
                                                   static_cast<std::size_t>(cmd.VtxOffset);
                            if (vi >= static_cast<std::size_t>(dl->VtxBuffer.Size)) {
                                valid_q = false;
                                break;
                            }
                            const ImDrawVert& v = dl->VtxBuffer[static_cast<int>(vi)];
                            if (!std::isfinite(v.pos.x) || !std::isfinite(v.pos.y) ||
                                !std::isfinite(v.uv.x) || !std::isfinite(v.uv.y)) {
                                valid_q = false;
                                break;
                            }
                            x0 = std::min(x0, v.pos.x); y0 = std::min(y0, v.pos.y);
                            x1 = std::max(x1, v.pos.x); y1 = std::max(y1, v.pos.y);
                            u0 = std::min(u0, v.uv.x);  v0 = std::min(v0, v.uv.y);
                            u1 = std::max(u1, v.uv.x);  v1 = std::max(v1, v.uv.y);
                            col = v.col;
                        }
                        if (valid_q && (x1 > x0 + 0.1f) && (y1 > y0 + 0.1f)) {
                            out.push_back(QuadInfo{tid, x0, y0, x1, y1, u0, v0, u1, v1, col});
                        }
                    }
                }
                return out;
            };

            // 判断 quad 的 UV 中心与跨度是否命中 native_icons1024 指定 AtlasPixelBox（严格 1024.0f UV 分母，对半纹素内缩免疫）
            auto uv_hits_box1024 = [](const QuadInfo& q, const icefeather::textures::AtlasPixelBox& box) noexcept -> bool {
                if (box.w == 0u || box.h == 0u) return false;
                const float bu0 = static_cast<float>(box.x) / 1024.0f;
                const float bv0 = static_cast<float>(box.y) / 1024.0f;
                const float bu1 = static_cast<float>(box.x + box.w) / 1024.0f;
                const float bv1 = static_cast<float>(box.y + box.h) / 1024.0f;
                const float cu  = 0.5f * (q.u0 + q.u1);
                const float cv  = 0.5f * (q.v0 + q.v1);
                const float tol = 3.0f / 1024.0f;
                return (cu >= bu0 - tol && cu <= bu1 + tol &&
                        cv >= bv0 - tol && cv <= bv1 + tol &&
                        q.u0 >= bu0 - tol && q.u1 <= bu1 + tol &&
                        q.v0 >= bv0 - tol && q.v1 <= bv1 + tol);
            };

            auto uv_hits_glyph = [](const QuadInfo& q, const ImFontGlyph* g) noexcept -> bool {
                if (g == nullptr) return false;
                return std::fabs(q.u0 - g->U0) < 1e-4f && std::fabs(q.v0 - g->V0) < 1e-4f &&
                       std::fabs(q.u1 - g->U1) < 1e-4f && std::fabs(q.v1 - g->V1) < 1e-4f;
            };

            const auto& kStimBox1024    = icefeather::textures::kNativeIconBoxes[1u];
            const auto& kDefGrenBox1024 = icefeather::textures::kNativeIconBoxes[2u];
            const auto* kG123Box        = icefeather::textures::LookupNativeIconThrowableBox(0xC5C05FCB5747C799ULL, 0ULL);
            const auto* kG16Box         = icefeather::textures::LookupNativeIconThrowableBox(0x7686544F539BB9B7ULL, 0ULL);
            const auto* kG11Box         = icefeather::textures::LookupNativeIconThrowableBox(0x2968DEBA6D6C2F09ULL, 0ULL);
            const auto* kShieldGrenBox  = icefeather::textures::LookupNativeIconThrowableBox(0x1B9AC59697006337ULL, 0ULL);
            const auto* kApexWpnBox     = icefeather::textures::LookupNativeIconGearBox(0xB814EECE17533BC4ULL, 0ULL);
            const auto* kApexPackBox    = icefeather::textures::LookupNativeIconGearBox(0x0949EEB3DC920324ULL, 0ULL);

            if (!kG123Box || !kG16Box || !kG11Box || !kShieldGrenBox || !kApexWpnBox || !kApexPackBox) {
                std::fprintf(stderr, "[错误] 门禁 1K-9 Zone A 静态真图查找表缺失关键条目!\n");
                ImGui::DestroyContext(ctx);
                if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                return 28;
            }

            // ----------------------------------------------------------------
            // 1K-9a: 原生 3:1 横向 Stim + 多型号手雷 + AMW-20 尖峰/弹药包 + 低补给告警着色同步 (1024.0f UV)
            // ----------------------------------------------------------------
            {
                SquadHudTextures sq1024_tex{};
                sq1024_tex.native_icons_atlas_1024 = kMockNative1024;
                sq1024_tex.native_icons_atlas_mip1 = kMockNative1024Mip1;
                sq1024_tex.native_icons_atlas_mip2 = kMockNative1024Mip2;
                sq1024_tex.equipment_atlas_1024    = kMockEquip1024_9;
                sq1024_tex.equipment_atlas_mip1    = kMockEquip1024Mip1;
                squad_hud.SetTextures(sq1024_tex);

                // (i) BuildPreviewMockRows 4P 演示模式验证
                Settings mock_cfg{};
                mock_cfg.master.enabled          = true;
                mock_cfg.master.mod_squad        = true;
                mock_cfg.squad.enabled           = true;
                mock_cfg.squad.show_teammates    = true;
                mock_cfg.squad.preview_mock_data = true;
                mock_cfg.squad.text_size_pct     = 100.0f;
                mock_cfg.squad.text_scale        = 1.0f;

                WorldHudFrameSnapshot mock_snap{};
                mock_snap.phase      = GamePhase::InMission;
                mock_snap.in_pause_or_mod_menu = false;
                mock_snap.frame_seq  = 101u;

                squad_hud.Reset();
                io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                io.DeltaTime   = 1.0f / 60.0f;
                ImGui::NewFrame();
                ImDrawList* dl_mock = ImGui::GetBackgroundDrawList();
                squad_hud.Render(dl_mock, 1920.0f, 1080.0f, 1.0f / 60.0f, mock_snap, mock_cfg);
                const auto mock_quads = collect_quads(dl_mock);
                ImGui::Render();

                int  mock_stim_cnt = 0;
                bool mock_stim_all_wide = true;
                bool mock_hit_g123 = false, mock_hit_g16 = false, mock_hit_g11 = false, mock_hit_defg = false;
                bool mock_hit_apex = false, mock_hit_apack = false;
                for (const auto& q : mock_quads) {
                    // 跳过 +1px 纯黑图标投影 Quad (RGB==0)，严格采前景原生图标
                    if (!is_native1024_tex(q.tex) || (q.col & 0x00FFFFFFu) == 0u) continue;
                    if (uv_hits_box1024(q, kStimBox1024)) {
                        ++mock_stim_cnt;
                        const float aspect = (q.x1 - q.x0) / std::max(0.1f, q.y1 - q.y0);
                        if (aspect < 2.2f || aspect > 3.6f) {
                            mock_stim_all_wide = false;
                        }
                    }
                    if (uv_hits_box1024(q, *kG123Box))       mock_hit_g123  = true;
                    if (uv_hits_box1024(q, *kG16Box))        mock_hit_g16   = true;
                    if (uv_hits_box1024(q, *kG11Box))        mock_hit_g11   = true;
                    if (uv_hits_box1024(q, kDefGrenBox1024)) mock_hit_defg  = true;
                    if (uv_hits_box1024(q, *kApexWpnBox))    mock_hit_apex  = true;
                    if (uv_hits_box1024(q, *kApexPackBox))   mock_hit_apack = true;
                }

                // (ii) 手工 4P 快照：验证本地低针/低雷红告警（含精确 1/4=25% 临界边界）与满补给常规色同步切换 + G/SH-39 盾雷
                auto make_4p_native_snap = [](std::int32_t local_stims, std::int32_t local_stims_max,
                                              std::int32_t local_grens, std::int32_t local_grens_max) {
                    WorldHudFrameSnapshot s{};
                    s.phase       = GamePhase::InMission;
                    s.frame_seq   = 202u;
                    s.squad_count = 4;

                    s.squad[0].valid             = true;
                    s.squad[0].is_local          = true;
                    s.squad[0].is_alive          = true;
                    s.squad[0].slot_index        = 0;
                    s.squad[0].peer_id           = 0xAA01ULL;
                    s.squad[0].level             = 150;
                    s.squad[0].hp                = 100.0f;
                    s.squad[0].hp_max            = 100.0f;
                    s.squad[0].stims             = local_stims;
                    s.squad[0].stims_max         = local_stims_max;
                    s.squad[0].grenades          = local_grens;
                    s.squad[0].grenades_max      = local_grens_max;
                    s.squad[0].throwable_hash    = 0xC5C05FCB5747C799ULL; // G-123
                    s.squad[0].support.valid     = true;
                    s.squad[0].support.item_hash = 0xB814EECE17533BC4ULL; // AMW-20 Apex
                    s.squad[0].support.icon_kind = WeaponIcon_AntiMaterielRifle;
                    s.squad[0].support.rounds_in_mag = 4;
                    s.squad[0].support.mag_capacity  = 5;
                    s.squad[0].backpack.valid           = true;
                    s.squad[0].backpack.kind            = BackpackKind::AmmoPack_AC_RR_Spear_Airburst;
                    s.squad[0].backpack.item_hash       = 0x0949EEB3DC920324ULL; // AMW-20 Apex Ammo Pack
                    s.squad[0].backpack.deposit_valid   = true;
                    s.squad[0].backpack.charges_current = 3;
                    s.squad[0].backpack.charges_max     = 4;
                    CopyUtf8Safe(s.squad[0].name_utf8, "P1_LOCAL");

                    s.squad[1].valid          = true;
                    s.squad[1].is_local       = false;
                    s.squad[1].is_alive       = true;
                    s.squad[1].slot_index     = 1;
                    s.squad[1].peer_id        = 0xAA02ULL;
                    s.squad[1].level          = 87;
                    s.squad[1].hp             = 100.0f;
                    s.squad[1].hp_max         = 100.0f;
                    s.squad[1].stims          = 4;
                    s.squad[1].stims_max      = 4;
                    s.squad[1].grenades       = 4;
                    s.squad[1].grenades_max   = 5;
                    s.squad[1].throwable_hash = 0x2968DEBA6D6C2F09ULL; // G-11 铁蒺藜
                    CopyUtf8Safe(s.squad[1].name_utf8, "P2_CALTROPS");

                    s.squad[2].valid          = true;
                    s.squad[2].is_local       = false;
                    s.squad[2].is_alive       = true;
                    s.squad[2].slot_index     = 2;
                    s.squad[2].peer_id        = 0xAA03ULL;
                    s.squad[2].level          = 64;
                    s.squad[2].hp             = 100.0f;
                    s.squad[2].hp_max         = 100.0f;
                    s.squad[2].stims          = 3;
                    s.squad[2].stims_max      = 4;
                    s.squad[2].grenades       = 3;
                    s.squad[2].grenades_max   = 5;
                    s.squad[2].throwable_hash = 0ULL; // 默认原生 G-12 HE 兜底
                    CopyUtf8Safe(s.squad[2].name_utf8, "P3_DEFGREN");

                    s.squad[3].valid          = true;
                    s.squad[3].is_local       = false;
                    s.squad[3].is_alive       = true;
                    s.squad[3].slot_index     = 3;
                    s.squad[3].peer_id        = 0xAA04ULL;
                    s.squad[3].level          = 42;
                    s.squad[3].hp             = 100.0f;
                    s.squad[3].hp_max         = 100.0f;
                    s.squad[3].stims          = 2;
                    s.squad[3].stims_max      = 4;
                    s.squad[3].grenades       = 2;
                    s.squad[3].grenades_max   = 4;
                    s.squad[3].throwable_hash = 0x1B9AC59697006337ULL; // G/SH-39 盾雷
                    CopyUtf8Safe(s.squad[3].name_utf8, "P4_SHIELD");
                    return s;
                };

                Settings live_cfg{};
                live_cfg.master.enabled           = true;
                live_cfg.master.mod_squad         = true;
                live_cfg.squad.enabled            = true;
                live_cfg.squad.show_teammates     = true;
                live_cfg.squad.preview_mock_data  = false;
                live_cfg.squad.low_supply_alert   = true;
                live_cfg.squad.text_size_pct      = 100.0f;
                live_cfg.squad.text_scale         = 1.0f;

                auto render_and_pick_local_colors = [&](std::int32_t ls, std::int32_t ls_max,
                                                        std::int32_t lg, std::int32_t lg_max,
                                                        ImU32& out_stim_col, ImU32& out_gren_col,
                                                        bool& out_hit_shield, bool& out_hit_g11, bool& out_hit_defg,
                                                        int& out_stim_cnt, bool& out_stim_wide) {
                    const auto snap = make_4p_native_snap(ls, ls_max, lg, lg_max);
                    squad_hud.Reset();
                    io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                    io.DeltaTime   = 1.0f / 60.0f;
                    ImGui::NewFrame();
                    ImDrawList* dl = ImGui::GetBackgroundDrawList();
                    squad_hud.Render(dl, 1920.0f, 1080.0f, 1.0f / 60.0f, snap, live_cfg);
                    const auto qs = collect_quads(dl);
                    ImGui::Render();

                    out_stim_col = 0u;
                    out_gren_col = 0u;
                    out_hit_shield = false;
                    out_hit_g11 = false;
                    out_hit_defg = false;
                    out_stim_cnt = 0;
                    out_stim_wide = true;
                    float lowest_stim_y = -1.0f; // 屏幕 Y 最大即最靠底部的 P1 本地卡
                    for (const auto& q : qs) {
                        // 过滤 +1px 深黑图标投影 Quad (RGB==0)，避免将 P1 Stim/手雷前景告警色误采为阴影黑
                        if (!is_native1024_tex(q.tex) || (q.col & 0x00FFFFFFu) == 0u) continue;
                        if (uv_hits_box1024(q, kStimBox1024)) {
                            ++out_stim_cnt;
                            const float asp = (q.x1 - q.x0) / std::max(0.1f, q.y1 - q.y0);
                            if (asp < 2.2f || asp > 3.6f) out_stim_wide = false;
                            if (q.y1 > lowest_stim_y) {
                                lowest_stim_y = q.y1;
                                out_stim_col  = q.col;
                            }
                        }
                        if (uv_hits_box1024(q, *kG123Box))       out_gren_col   = q.col;
                        if (uv_hits_box1024(q, *kG11Box))        out_hit_g11    = true;
                        if (uv_hits_box1024(q, kDefGrenBox1024)) out_hit_defg   = true;
                        if (uv_hits_box1024(q, *kShieldGrenBox)) out_hit_shield = true;
                    }
                };

                ImU32 full_stim_col = 0u, full_gren_col = 0u;
                ImU32 half_stim_col = 0u, half_gren_col = 0u;
                ImU32 q25_stim_col  = 0u, q25_gren_col  = 0u;
                ImU32 low_stim_col  = 0u, low_gren_col  = 0u;
                bool  hit_shield = false, hit_g11 = false, hit_defg = false;
                int   live_stim_cnt = 0;
                bool  live_stim_wide = false;
                render_and_pick_local_colors(4, 4, 4, 4, full_stim_col, full_gren_col, hit_shield, hit_g11, hit_defg, live_stim_cnt, live_stim_wide);
                render_and_pick_local_colors(2, 4, 2, 4, half_stim_col, half_gren_col, hit_shield, hit_g11, hit_defg, live_stim_cnt, live_stim_wide);
                render_and_pick_local_colors(1, 4, 1, 4, q25_stim_col,  q25_gren_col,  hit_shield, hit_g11, hit_defg, live_stim_cnt, live_stim_wide);
                render_and_pick_local_colors(0, 4, 0, 3, low_stim_col,  low_gren_col,  hit_shield, hit_g11, hit_defg, live_stim_cnt, live_stim_wide);

                auto is_alert_red = [](ImU32 c) noexcept -> bool {
                    const unsigned r = (c >> IM_COL32_R_SHIFT) & 0xFFu;
                    const unsigned g = (c >> IM_COL32_G_SHIFT) & 0xFFu;
                    const unsigned b = (c >> IM_COL32_B_SHIFT) & 0xFFu;
                    const unsigned a = (c >> IM_COL32_A_SHIFT) & 0xFFu;
                    return a > 10u && r >= 230u && g <= 110u && b <= 110u;
                };
                // 校验 0 补给与精确 1/4=25% 临界边界 (cur*4 <= max) 均亮红告警，而 2/4=50% 保持常规色不误红
                const bool low_color_ok =
                    (full_stim_col != 0u && full_gren_col != 0u) &&
                    !is_alert_red(half_stim_col) && !is_alert_red(half_gren_col) &&
                    is_alert_red(q25_stim_col) && is_alert_red(q25_gren_col) &&
                    ((q25_stim_col & 0x00FFFFFFu) != (full_stim_col & 0x00FFFFFFu)) &&
                    ((q25_gren_col & 0x00FFFFFFu) != (full_gren_col & 0x00FFFFFFu)) &&
                    is_alert_red(low_stim_col) && is_alert_red(low_gren_col) &&
                    ((low_stim_col & 0x00FFFFFFu) != (full_stim_col & 0x00FFFFFFu)) &&
                    ((low_gren_col & 0x00FFFFFFu) != (full_gren_col & 0x00FFFFFFu));

                // BuildPreviewMockRows 含 3 名存活成员 (P1/P2/P3) + 1 名阵亡队友 (P4 木叶 LV.42)，
                // 故演示模式应发射 3 个 3:1 横向 Stim 与 G-123/G-16/G-11/AMW-20 尖峰+弹药包，而默认 G-12 HE 兜底在下方 live 4P 存活快照中专项校验
                if (mock_stim_cnt < 3 || !mock_stim_all_wide ||
                    !mock_hit_g123 || !mock_hit_g16 || !mock_hit_g11 ||
                    !mock_hit_apex || !mock_hit_apack ||
                    live_stim_cnt < 4 || !live_stim_wide ||
                    !hit_shield || !hit_g11 || !hit_defg || !low_color_ok) {
                    std::fprintf(stderr,
                                 "[错误] 门禁 1K-9a (3:1原生Stim + 多手雷 + AMW-20 + 低补给含1/4边界同步变色) 失败! "
                                 "mock(stim=%d wide=%d g123=%d g16=%d g11=%d def=%d apex=%d apack=%d) "
                                 "live(stim=%d wide=%d shield=%d g11=%d def=%d low_col=%d "
                                 "sFull=0x%08X sHalf=0x%08X sQ25=0x%08X sLow=0x%08X gFull=0x%08X gHalf=0x%08X gQ25=0x%08X gLow=0x%08X)\n",
                                 mock_stim_cnt, mock_stim_all_wide ? 1 : 0,
                                 mock_hit_g123 ? 1 : 0, mock_hit_g16 ? 1 : 0, mock_hit_g11 ? 1 : 0, mock_hit_defg ? 1 : 0,
                                 mock_hit_apex ? 1 : 0, mock_hit_apack ? 1 : 0,
                                 live_stim_cnt, live_stim_wide ? 1 : 0,
                                 hit_shield ? 1 : 0, hit_g11 ? 1 : 0, hit_defg ? 1 : 0,
                                 low_color_ok ? 1 : 0, full_stim_col, half_stim_col, q25_stim_col, low_stim_col,
                                 full_gren_col, half_gren_col, q25_gren_col, low_gren_col);
                    ImGui::DestroyContext(ctx);
                    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                    return 28;
                }
            }

            // ----------------------------------------------------------------
            // 1K-9b & 1K-9c: 200% 最大字号高度解锁 + LV.150 (本地/队友存活/队友阵亡) + level=0 省略 + 长名 UTF-8 "..."
            // ----------------------------------------------------------------
            {
                squad_hud.SetTextures(SquadHudTextures{});
                ImFont* def_font = (io.Fonts && io.Fonts->Fonts.Size > 0) ? io.Fonts->Fonts[0] : nullptr;
                const ImFontGlyph* gL   = def_font ? def_font->FindGlyph('L') : nullptr;
                const ImFontGlyph* gV   = def_font ? def_font->FindGlyph('V') : nullptr;
                const ImFontGlyph* gDot = def_font ? def_font->FindGlyph('.') : nullptr;
                const ImFontGlyph* g1   = def_font ? def_font->FindGlyph('1') : nullptr;
                const ImFontGlyph* g5   = def_font ? def_font->FindGlyph('5') : nullptr;
                const ImFontGlyph* g0   = def_font ? def_font->FindGlyph('0') : nullptr;
                const ImFontGlyph* gA   = def_font ? def_font->FindGlyph('A') : nullptr;

                // 1920x1080, scale=100%, pos_x=2% (38px), pos_y=5% (54px) -> 极简透明版去头像紧凑本地卡精确边界
                // px = base_x (38), width = 537*u, tx = px + 14*u, card_right_safe = tx + 490*u
                constexpr float kUnitLocal      = 0.65f;
                constexpr float kLocalCardTopSy = 1080.0f - (54.0f + 138.0f * kUnitLocal); // 936.3
                constexpr float kLocalHpTopSy   = 1080.0f - (54.0f + 92.0f * kUnitLocal);  // 966.2
                constexpr float kLocalTx        = 38.0f + 14.0f * kUnitLocal;              // 47.1
                constexpr float kLocalRightSafe = kLocalTx + 490.0f * kUnitLocal;          // 365.6

                auto render_local_header_stats = [&](float pct, std::int32_t level, const char* name, bool with_gear,
                                                     float& out_alpha_h, float& out_hdr_min_y, float& out_hdr_max_y,
                                                     float& out_hdr_max_x, int& out_hdr_font_quads,
                                                     bool& out_has_lv150, int& out_dot_cnt) {
                    WorldHudFrameSnapshot s{};
                    s.phase                 = GamePhase::InMission;
                    s.frame_seq             = 303u;
                    s.squad_count           = 1;
                    s.squad[0].valid        = true;
                    s.squad[0].is_local     = true;
                    s.squad[0].is_alive     = true;
                    s.squad[0].slot_index   = 0;
                    s.squad[0].peer_id      = 0xBB01ULL;
                    s.squad[0].level        = level;
                    s.squad[0].hp           = 100.0f;
                    s.squad[0].hp_max       = 100.0f;
                    s.squad[0].stims        = 4;
                    s.squad[0].stims_max    = 4;
                    s.squad[0].grenades     = 4;
                    s.squad[0].grenades_max = 5;
                    if (with_gear) {
                        s.squad[0].support.valid         = true;
                        s.squad[0].support.item_hash     = 0xB814EECE17533BC4ULL;
                        s.squad[0].support.icon_kind     = WeaponIcon_AntiMaterielRifle;
                        s.squad[0].support.rounds_in_mag = 4;
                        s.squad[0].support.mag_capacity  = 5;
                        s.squad[0].backpack.valid           = true;
                        s.squad[0].backpack.kind            = BackpackKind::AmmoPack_AC_RR_Spear_Airburst;
                        s.squad[0].backpack.item_hash       = 0x0949EEB3DC920324ULL;
                        s.squad[0].backpack.deposit_valid   = true;
                        s.squad[0].backpack.charges_current = 3;
                        s.squad[0].backpack.charges_max     = 4;
                    }
                    CopyUtf8Safe(s.squad[0].name_utf8, name);

                    Settings cfg{};
                    cfg.master.enabled       = true;
                    cfg.master.mod_squad     = true;
                    cfg.squad.enabled        = true;
                    cfg.squad.show_teammates = false;
                    cfg.squad.show_boosters  = false;
                    cfg.squad.pos_x_pct      = 2.0f;
                    cfg.squad.pos_y_pct      = 5.0f;
                    cfg.squad.scale_pct      = 100.0f;
                    cfg.squad.scale          = 1.0f;
                    cfg.squad.text_size_pct  = pct;
                    cfg.squad.text_scale     = pct * 0.01f;

                    squad_hud.Reset();
                    io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                    io.DeltaTime   = 1.0f / 60.0f;
                    ImGui::NewFrame();
                    ImDrawList* dl = ImGui::GetBackgroundDrawList();
                    squad_hud.Render(dl, 1920.0f, 1080.0f, 1.0f / 60.0f, s, cfg);
                    const auto qs = collect_quads(dl);
                    ImGui::Render();

                    out_alpha_h = 0.0f;
                    out_hdr_min_y = 1e30f;
                    out_hdr_max_y = -1e30f;
                    out_hdr_max_x = -1e30f;
                    out_hdr_font_quads = 0;
                    out_dot_cnt = 0;
                    bool hL = false, hV = false, hDot = false, h1 = false, h5 = false, h0 = false;
                    for (const auto& q : qs) {
                        if (q.tex != io.Fonts->TexID) continue;
                        // 仅统计真实字形 Quad（排除使用 TexUvWhitePixel 单点 UV 的卡片框线与血条实心矩形）
                        if ((q.u1 - q.u0) < 1e-5f || (q.v1 - q.v0) < 1e-5f) continue;
                        // 顶行文字带在 [kLocalCardTopSy - 10, kLocalHpTopSy + 4] 且位于文字区左侧起
                        if (q.y0 < kLocalCardTopSy - 12.0f || q.y1 > kLocalHpTopSy + 4.0f) continue;
                        if (q.x0 < kLocalTx - 6.0f) continue;
                        ++out_hdr_font_quads;
                        out_hdr_min_y = std::min(out_hdr_min_y, q.y0);
                        out_hdr_max_y = std::max(out_hdr_max_y, q.y1);
                        out_hdr_max_x = std::max(out_hdr_max_x, q.x1);
                        if (uv_hits_glyph(q, gA)) {
                            out_alpha_h = std::max(out_alpha_h, q.y1 - q.y0);
                        }
                        if (uv_hits_glyph(q, gL))   hL   = true;
                        if (uv_hits_glyph(q, gV))   hV   = true;
                        if (uv_hits_glyph(q, gDot)) { hDot = true; ++out_dot_cnt; }
                        if (uv_hits_glyph(q, g1))   h1   = true;
                        if (uv_hits_glyph(q, g5))   h5   = true;
                        if (uv_hits_glyph(q, g0))   h0   = true;
                    }
                    out_has_lv150 = hL && hV && hDot && h1 && h5 && h0;
                };

                // 1K-9b: 100% vs 200% 字号对比（无顶排装备下短名 ALPHA，不受截断影响，实测字高必然 > 1.30x）
                float h100 = 0.0f, minY100 = 0.0f, maxY100 = 0.0f, maxX100 = 0.0f;
                float h200 = 0.0f, minY200 = 0.0f, maxY200 = 0.0f, maxX200 = 0.0f;
                int   fq100 = 0, fq200 = 0, dot100 = 0, dot200 = 0;
                bool  lv100 = false, lv200 = false;
                render_local_header_stats(100.0f, 150, "ALPHA", false, h100, minY100, maxY100, maxX100, fq100, lv100, dot100);
                render_local_header_stats(200.0f, 150, "ALPHA", false, h200, minY200, maxY200, maxX200, fq200, lv200, dot200);

                const bool scale200_ok =
                    (h100 > 5.0f) && (h200 > h100 * 1.30f) &&
                    (minY200 >= kLocalCardTopSy - 2.0f) &&
                    (maxY200 <= kLocalHpTopSy + 2.0f) &&
                    (maxX200 <= kLocalRightSafe + 2.5f) &&
                    lv100 && lv200;

                // 1K-9c (i): 本地 level=0 严禁绘制 LV.，level=150 准确绘制 LV.150
                float h_lv0 = 0.0f, minY_lv0 = 0.0f, maxY_lv0 = 0.0f, maxX_lv0 = 0.0f;
                int   fq_lv0 = 0, dot_lv0 = 0;
                bool  has_lv_when_zero = false;
                render_local_header_stats(100.0f, 0, "ALPHA", false, h_lv0, minY_lv0, maxY_lv0, maxX_lv0, fq_lv0, has_lv_when_zero, dot_lv0);
                const bool local_lv_ok = (!has_lv_when_zero && lv100 && fq100 >= fq_lv0 + 6);

                // 1K-9c (ii): 存活队友 & 阵亡队友 LV.150 vs level=0 差分验证
                auto check_teammate_level_mode = [&](bool alive, bool& out_lv150_ok, bool& out_lv0_ok) {
                    auto run_tm = [&](std::int32_t lv, int& out_qcnt, bool& out_lv_glyphs) {
                        WorldHudFrameSnapshot s{};
                        s.phase       = GamePhase::InMission;
                        s.frame_seq   = 304u;
                        s.squad_count = 2;
                        s.squad[0].valid = true; s.squad[0].is_local = true; s.squad[0].is_alive = true;
                        s.squad[0].slot_index = 0; s.squad[0].peer_id = 0xCC01ULL;
                        s.squad[0].hp = 100.0f; s.squad[0].hp_max = 100.0f;
                        s.squad[0].level = 0;
                        CopyUtf8Safe(s.squad[0].name_utf8, "ME");

                        s.squad[1].valid = true; s.squad[1].is_local = false; s.squad[1].is_alive = alive;
                        s.squad[1].slot_index = 1; s.squad[1].peer_id = 0xCC02ULL;
                        s.squad[1].hp = alive ? 100.0f : 0.0f; s.squad[1].hp_max = 100.0f;
                        s.squad[1].level = lv;
                        s.squad[1].stims = 4; s.squad[1].stims_max = 4;
                        s.squad[1].grenades = 4; s.squad[1].grenades_max = 5;
                        CopyUtf8Safe(s.squad[1].name_utf8, "BRAVO");

                        Settings cfg{};
                        cfg.master.enabled       = true;
                        cfg.master.mod_squad     = true;
                        cfg.squad.enabled        = true;
                        cfg.squad.show_teammates = true;
                        cfg.squad.show_boosters  = false;
                        cfg.squad.pos_x_pct      = 2.0f;
                        cfg.squad.pos_y_pct      = 5.0f;
                        cfg.squad.scale_pct      = 100.0f;
                        cfg.squad.scale          = 1.0f;
                        cfg.squad.text_size_pct  = 100.0f;
                        cfg.squad.text_scale     = 1.0f;

                        squad_hud.Reset();
                        io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                        io.DeltaTime   = 1.0f / 60.0f;
                        ImGui::NewFrame();
                        ImDrawList* dl = ImGui::GetBackgroundDrawList();
                        squad_hud.Render(dl, 1920.0f, 1080.0f, 1.0f / 60.0f, s, cfg);
                        const auto qs = collect_quads(dl);
                        ImGui::Render();

                        // 队友卡片位于本地卡片上方 (screen y < kLocalCardTopSy - 2.0f)
                        out_qcnt = 0;
                        bool hL = false, hV = false, hDot = false, h1 = false, h5 = false, h0 = false;
                        for (const auto& q : qs) {
                            if (q.tex != io.Fonts->TexID) continue;
                            if ((q.u1 - q.u0) < 1e-5f || (q.v1 - q.v0) < 1e-5f) continue;
                            if (q.y1 > kLocalCardTopSy - 2.0f) continue;
                            ++out_qcnt;
                            if (uv_hits_glyph(q, gL))   hL   = true;
                            if (uv_hits_glyph(q, gV))   hV   = true;
                            if (uv_hits_glyph(q, gDot)) hDot = true;
                            if (uv_hits_glyph(q, g1))   h1   = true;
                            if (uv_hits_glyph(q, g5))   h5   = true;
                            if (uv_hits_glyph(q, g0))   h0   = true;
                        }
                        out_lv_glyphs = hL && hV && hDot && h1 && h5 && h0;
                    };

                    int  q0 = 0, q150 = 0;
                    bool g_lv0 = false, g_lv150 = false;
                    run_tm(0,   q0,   g_lv0);
                    run_tm(150, q150, g_lv150);
                    out_lv0_ok   = !g_lv0;
                    out_lv150_ok = g_lv150 && (q150 >= q0 + 6);
                };

                bool tm_alive_lv150 = false, tm_alive_lv0 = false;
                bool tm_dead_lv150  = false, tm_dead_lv0  = false;
                check_teammate_level_mode(true,  tm_alive_lv150, tm_alive_lv0);
                check_teammate_level_mode(false, tm_dead_lv150,  tm_dead_lv0);

                // 1K-9c (iii): 超长中英混合名字 + 超长 ASCII 名在 200% 字号下安全截断加 "..." 且不挤出 LV.150
                float h_long = 0.0f, minY_long = 0.0f, maxY_long = 0.0f, maxX_long = 0.0f;
                int   fq_long = 0, dot_long = 0;
                bool  lv_long = false;
                // 混合长名（带顶部支援+背包栏压缩 header 宽度）
                render_local_header_stats(
                    200.0f, 150,
                    "HelldiverCommander_雪村千绘莉超级无敌战术补给前辈_UltraLongName9999",
                    true, h_long, minY_long, maxY_long, maxX_long, fq_long, lv_long, dot_long);
                // LV.150 含 1 个 '.' (5 层描边+前景 = 5 个 '.' quad)，"..." 再追加 3 个 '.' quad => dot_long >= 8！
                const bool long_ellipsis_ok =
                    lv_long && (dot_long >= 8) &&
                    (minY_long >= kLocalCardTopSy - 2.0f) &&
                    (maxY_long <= kLocalHpTopSy + 2.0f) &&
                    (maxX_long <= kLocalRightSafe + 2.5f);

                if (!scale200_ok || !local_lv_ok ||
                    !tm_alive_lv150 || !tm_alive_lv0 || !tm_dead_lv150 || !tm_dead_lv0 ||
                    !long_ellipsis_ok) {
                    std::fprintf(stderr,
                                 "[错误] 门禁 1K-9b/c (200%%字号解锁 + LV.150 存活/阵亡 + 长名省略) 失败! "
                                 "scale200=%d(h100=%.1f,h200=%.1f,y=[%.1f,%.1f],maxX=%.1f) "
                                 "local_lv=%d(q0=%d,q150=%d) tmAlive=(%d,%d) tmDead=(%d,%d) "
                                 "long=%d(lv=%d,dots=%d,maxX=%.1f<=%.1f)\n",
                                 scale200_ok ? 1 : 0, h100, h200, minY200, maxY200, maxX200,
                                 local_lv_ok ? 1 : 0, fq_lv0, fq100,
                                 tm_alive_lv150 ? 1 : 0, tm_alive_lv0 ? 1 : 0,
                                 tm_dead_lv150 ? 1 : 0, tm_dead_lv0 ? 1 : 0,
                                 long_ellipsis_ok ? 1 : 0, lv_long ? 1 : 0, dot_long, maxX_long, kLocalRightSafe);
                    ImGui::DestroyContext(ctx);
                    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                    return 29;
                }
            }

            // ----------------------------------------------------------------
            // 1K-9d: KillAndMarkersHudRenderer 共享 native_icons_atlas_1024 (3D 掉落标 & Tab 小地图) + HasAnyTexture() 新 5 句柄契约
            // ----------------------------------------------------------------
            {
                static_assert(std::is_trivially_copyable_v<KillAndMarkersHudTextures>,
                              "KillAndMarkersHudTextures 必须保持 trivially_copyable POD");

                // 新 5 句柄契约：空结构体返回 false；设置 native_icons_atlas_1024 或 equipment_atlas_1024 任一即返回 true
                KillAndMarkersHudTextures km_empty{};
                KillAndMarkersHudTextures km_native_only{};
                km_native_only.native_icons_atlas_1024 = kMockNative1024;
                KillAndMarkersHudTextures km_equip_only{};
                km_equip_only.equipment_atlas_1024 = kMockEquip1024_9;
                const bool has_any_invariant_ok =
                    !km_empty.HasAnyTexture() &&
                    km_native_only.HasAnyTexture() &&
                    km_equip_only.HasAnyTexture();

                KillAndMarkersHudTextures km_shared{};
                km_shared.equipment_atlas_1024    = kMockEquip1024_9;
                km_shared.equipment_atlas_mip1    = kMockEquip1024Mip1;
                km_shared.native_icons_atlas_1024 = kMockNative1024;
                km_shared.native_icons_atlas_mip1 = kMockNative1024Mip1;
                km_shared.native_icons_atlas_mip2 = kMockNative1024Mip2;
                kill_markers_hud.SetTextures(km_shared);

                WorldHudFrameSnapshot km_snap{};
                km_snap.phase           = GamePhase::InMission;
                km_snap.frame_seq       = 404u;
                km_snap.view_proj_valid = true;
                BuildStandardViewProjMatrix(km_snap.view_proj, 1920.0f / 1080.0f);

                km_snap.minimap_view.hud_visible       = true;
                km_snap.minimap_view.ready             = true;
                km_snap.minimap_view.map_open          = true;
                km_snap.minimap_view.matrix_valid      = true;
                km_snap.minimap_view.cx                = 960.0f;
                km_snap.minimap_view.cy                = 340.0f;
                km_snap.minimap_view.tx                = 960.0f;
                km_snap.minimap_view.ty                = 340.0f;
                km_snap.minimap_view.has_affine_origin = true;
                km_snap.minimap_view.radius            = 240.0f;
                km_snap.minimap_view.scale             = 2.0f;
                km_snap.minimap_view.xx = 1.0f; km_snap.minimap_view.xy = 0.0f;
                km_snap.minimap_view.yx = 0.0f; km_snap.minimap_view.yy = 1.0f;
                km_snap.minimap_view.curve = 0.0f;
                km_snap.minimap_view.view_w = 1920.0f; km_snap.minimap_view.view_h = 1080.0f;

                km_snap.empty_weapon_count = 2;
                km_snap.empty_weapons[0].unit_ref          = 0x790001ULL;
                km_snap.empty_weapons[0].item_hash         = 0x0949EEB3DC920324ULL; // AMW-20 尖峰弹药包
                km_snap.empty_weapons[0].is_backpack       = true;
                km_snap.empty_weapons[0].is_empty          = true;
                km_snap.empty_weapons[0].icon_kind         = static_cast<std::int32_t>(BackpackKind::AmmoPack_AC_RR_Spear_Airburst);
                km_snap.empty_weapons[0].ammo_cur          = 0;
                km_snap.empty_weapons[0].ammo_max          = 4;
                km_snap.empty_weapons[0].distance_m        = 18.0f;
                km_snap.empty_weapons[0].minimap_dist_2d_m = 18.0f;
                km_snap.empty_weapons[0].world_pos[0]      = -2.0f;
                km_snap.empty_weapons[0].world_pos[1]      = 0.5f;
                km_snap.empty_weapons[0].world_pos[2]      = 18.0f;
                CopyUtf8Safe(km_snap.empty_weapons[0].name_zh, "AMW-20 尖峰弹药包");

                km_snap.empty_weapons[1].unit_ref          = 0x790002ULL;
                km_snap.empty_weapons[1].item_hash         = 0xB814EECE17533BC4ULL; // AMW-20 尖峰
                km_snap.empty_weapons[1].is_backpack       = false;
                km_snap.empty_weapons[1].is_empty          = true;
                km_snap.empty_weapons[1].icon_kind         = WeaponIcon_AntiMaterielRifle;
                km_snap.empty_weapons[1].ammo_cur          = 0;
                km_snap.empty_weapons[1].ammo_max          = 5;
                km_snap.empty_weapons[1].distance_m        = 20.0f;
                km_snap.empty_weapons[1].minimap_dist_2d_m = 20.0f;
                km_snap.empty_weapons[1].world_pos[0]      = 2.0f;
                km_snap.empty_weapons[1].world_pos[1]      = 0.5f;
                km_snap.empty_weapons[1].world_pos[2]      = 20.0f;
                CopyUtf8Safe(km_snap.empty_weapons[1].name_zh, "AMW-20 尖峰");

                Settings km_cfg{};
                km_cfg.master.enabled               = true;
                km_cfg.master.mod_empty             = true;
                km_cfg.empty.enabled                = true;
                km_cfg.empty.screen_marker_enabled  = true;
                km_cfg.empty.minimap_enabled        = true;
                km_cfg.empty.minimap_max_distance_m = 50.0f;
                km_cfg.empty.show_all_own_gear      = true;

                // 3D 掉落标采样 native_icons_atlas_1024 (1024.0f UV)
                io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                io.DeltaTime   = 1.0f / 60.0f;
                ImGui::NewFrame();
                ImDrawList* dl_3d = ImGui::GetBackgroundDrawList();
                const int clip0_3d = dl_3d->_ClipRectStack.Size;
                const int tex0_3d  = dl_3d->_TextureIdStack.Size;
                kill_markers_hud.RenderEmptyWeaponsOverlay(dl_3d, 1920.0f, 1080.0f, km_snap, km_cfg);
                const bool leak_3d = (dl_3d->_ClipRectStack.Size != clip0_3d || dl_3d->_TextureIdStack.Size != tex0_3d);
                const auto qs_3d   = collect_quads(dl_3d);
                ImGui::Render();

                bool hit_3d_apack = false, hit_3d_apex = false;
                for (const auto& q : qs_3d) {
                    if (!is_native1024_tex(q.tex) || (q.col & 0x00FFFFFFu) == 0u) continue;
                    if (uv_hits_box1024(q, *kApexPackBox)) hit_3d_apack = true;
                    if (uv_hits_box1024(q, *kApexWpnBox))  hit_3d_apex  = true;
                }

                // Tab 小地图采样 native_icons_atlas_1024 (1024.0f UV)
                io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                io.DeltaTime   = 1.0f / 60.0f;
                ImGui::NewFrame();
                ImDrawList* dl_mm = ImGui::GetBackgroundDrawList();
                const int clip0_mm = dl_mm->_ClipRectStack.Size;
                const int tex0_mm  = dl_mm->_TextureIdStack.Size;
                kill_markers_hud.RenderNativeMinimapOverlay(dl_mm, 1920.0f, 1080.0f, km_snap, km_cfg);
                const bool leak_mm = (dl_mm->_ClipRectStack.Size != clip0_mm || dl_mm->_TextureIdStack.Size != tex0_mm);
                const auto qs_mm   = collect_quads(dl_mm);
                ImGui::Render();

                bool hit_mm_apack = false, hit_mm_apex = false;
                for (const auto& q : qs_mm) {
                    if (!is_native1024_tex(q.tex) || (q.col & 0x00FFFFFFu) == 0u) continue;
                    if (uv_hits_box1024(q, *kApexPackBox)) hit_mm_apack = true;
                    if (uv_hits_box1024(q, *kApexWpnBox))  hit_mm_apex  = true;
                }

                // 恢复空纹理态，不干扰后续门禁与通道 A/B 压测
                squad_hud.SetTextures(SquadHudTextures{});
                kill_markers_hud.SetTextures(KillAndMarkersHudTextures{});

                if (!has_any_invariant_ok || leak_3d || leak_mm ||
                    !hit_3d_apack || !hit_3d_apex || !hit_mm_apack || !hit_mm_apex) {
                    std::fprintf(stderr,
                                 "[错误] 门禁 1K-9d (KillHud 共享 native_icons_atlas_1024 3D/Tab + HasAnyTexture) 失败! "
                                 "hasAnyInv=%d leak=(%d,%d) 3d=(apack=%d,apex=%d) mm=(apack=%d,apex=%d)\n",
                                 has_any_invariant_ok ? 1 : 0, leak_3d ? 1 : 0, leak_mm ? 1 : 0,
                                 hit_3d_apack ? 1 : 0, hit_3d_apex ? 1 : 0,
                                 hit_mm_apack ? 1 : 0, hit_mm_apex ? 1 : 0);
                    ImGui::DestroyContext(ctx);
                    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                    return 30;
                }
            }

            std::printf("[门禁 1K-9] 1024原生图标(3:1 Stim/多手雷/AMW-20+告警色) / 200%%字号解锁 / LV.150(存活&阵亡)+长名省略 / KillHud共享1024(3D+Tab) PASS!\n");

            // ================================================================
            // 门禁 1K-10 (无背景极简透明版专项断言):
            //   1K-10a: 小队 HUD 0% 无纯黑底板(左侧玩家细条+暗影+文字完整) / 50% Alpha∈[122,134] /
            //           100% Alpha==255 且顶点数递增 / font_opacity=0%(即使bg=100%) 彻底静默 HasWork==false
            //   1K-10b: 击杀主面板 + 重甲10杀播报 + MVP横幅 0% 无纯黑底板 / 50% Alpha∈[122,134] / 100% Alpha==255
            //   1K-10c: 0% 无背景 + 200% 最大字号 + LV.150/87/64/42 + 超长名省略 + 1024.0f UV 原生 Stim/G-12/AMW-20 联检
            // ================================================================
            {
                struct MinimalQuadAudit {
                    int           pure_black_bg_cnt{0};
                    unsigned int  min_black_bg_a{255u};
                    unsigned int  max_black_bg_a{0u};
                    int           colored_strip_cnt{0};
                    int           dark_shadow_glyphs{0};
                    int           bright_fg_glyphs{0};
                };

                auto audit_minimal_quads = [&](const std::vector<QuadInfo>& qs, float min_bg_w, float min_bg_h) noexcept -> MinimalQuadAudit {
                    MinimalQuadAudit a{};
                    for (const auto& q : qs) {
                        if (q.tex != io.Fonts->TexID) continue;
                        const bool is_glyph = ((q.u1 - q.u0) >= 1e-5f && (q.v1 - q.v0) >= 1e-5f);
                        const unsigned int r  = (q.col >> IM_COL32_R_SHIFT) & 0xFFu;
                        const unsigned int g  = (q.col >> IM_COL32_G_SHIFT) & 0xFFu;
                        const unsigned int b  = (q.col >> IM_COL32_B_SHIFT) & 0xFFu;
                        const unsigned int al = (q.col >> IM_COL32_A_SHIFT) & 0xFFu;
                        const float qw = q.x1 - q.x0;
                        const float qh = q.y1 - q.y0;
                        if (is_glyph) {
                            if (r <= 30u && g <= 30u && b <= 30u && al >= 80u) {
                                ++a.dark_shadow_glyphs;
                            } else if ((r + g + b) >= 200u && al >= 180u) {
                                ++a.bright_fg_glyphs;
                            }
                        } else {
                            if (r == 0u && g == 0u && b == 0u && al > 0u && qw >= min_bg_w && qh >= min_bg_h) {
                                ++a.pure_black_bg_cnt;
                                if (al < a.min_black_bg_a) a.min_black_bg_a = al;
                                if (al > a.max_black_bg_a) a.max_black_bg_a = al;
                            }
                            if (qw >= 1.0f && qw <= 6.5f && qh >= 12.0f && (r + g + b) > 100u && al >= 180u) {
                                ++a.colored_strip_cnt;
                            }
                        }
                    }
                    return a;
                };

                // ------------------------------------------------------------
                // 1K-10a: 小队 HUD 0% / 50% / 100% + font_opacity_pct=0% 静默门控
                // ------------------------------------------------------------
                {
                    SquadHudTextures sq10_tex{};
                    sq10_tex.native_icons_atlas_1024 = kMockNative1024;
                    sq10_tex.native_icons_atlas_mip1 = kMockNative1024Mip1;
                    sq10_tex.native_icons_atlas_mip2 = kMockNative1024Mip2;
                    sq10_tex.equipment_atlas_1024    = kMockEquip1024_9;
                    sq10_tex.equipment_atlas_mip1    = kMockEquip1024Mip1;
                    squad_hud.SetTextures(sq10_tex);

                    WorldHudFrameSnapshot sq_snap{};
                    Settings              sq_base_cfg{};
                    BuildExtremeFullLoadSnapshot(sq_snap, sq_base_cfg, 1920.0f, 1080.0f, 0u);
                    sq_snap.ctrl_held            = true;
                    sq_snap.in_pause_or_mod_menu = false;
                    sq_snap.qscan_count          = 0;
                    sq_base_cfg.qscan.enabled    = false;

                    auto run_sq_mode = [&](float bg_pct, float fg_pct,
                                           bool& out_has_work, int& out_vtx,
                                           SquadHudDrawFeedback& out_fb, MinimalQuadAudit& out_audit) {
                        Settings c = sq_base_cfg;
                        c.squad.bg_opacity_pct   = bg_pct;
                        c.squad.bg_opacity       = bg_pct * 0.01f;
                        c.squad.font_opacity_pct = fg_pct;
                        c.squad.text_opacity     = fg_pct * 0.01f;
                        out_has_work = squad_hud.HasWork(sq_snap, c);

                        squad_hud.Reset();
                        io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                        io.DeltaTime   = 1.0f / 60.0f;
                        ImGui::NewFrame();
                        ImDrawList* dl = ImGui::GetBackgroundDrawList();
                        const int v0 = dl->VtxBuffer.Size;
                        squad_hud.Render(dl, 1920.0f, 1080.0f, 1.0f / 60.0f, sq_snap, c);
                        out_vtx   = dl->VtxBuffer.Size - v0;
                        out_fb    = squad_hud.GetLastDrawFeedback();
                        out_audit = audit_minimal_quads(collect_quads(dl), 180.0f, 35.0f);
                        ImGui::Render();
                    };

                    bool hw0 = false, hw50 = false, hw100 = false, hw_fg0 = true;
                    int vtx0 = 0, vtx50 = 0, vtx100 = 0, vtx_fg0 = -1;
                    SquadHudDrawFeedback fb0{}, fb50{}, fb100{}, fb_fg0{};
                    MinimalQuadAudit a0{}, a50{}, a100{}, a_fg0{};

                    run_sq_mode(0.0f,   100.0f, hw0,    vtx0,    fb0,    a0);
                    run_sq_mode(50.0f,  100.0f, hw50,   vtx50,   fb50,   a50);
                    run_sq_mode(100.0f, 100.0f, hw100,  vtx100,  fb100,  a100);
                    run_sq_mode(100.0f, 0.0f,   hw_fg0, vtx_fg0, fb_fg0, a_fg0);

                    const bool sq10a_ok =
                        hw0 && fb0.local_card_drawn && fb0.teammate_cards_drawn &&
                        vtx0 > 200 && a0.pure_black_bg_cnt == 0 &&
                        a0.colored_strip_cnt >= 4 && a0.dark_shadow_glyphs > 0 && a0.bright_fg_glyphs > 0 &&
                        hw50 && vtx50 > vtx0 && a50.pure_black_bg_cnt >= 4 &&
                        a50.min_black_bg_a >= 122u && a50.max_black_bg_a <= 134u &&
                        hw100 && vtx100 > vtx0 && a100.pure_black_bg_cnt >= 4 &&
                        a100.min_black_bg_a == 255u && a100.max_black_bg_a == 255u &&
                        !hw_fg0 && vtx_fg0 == 0 && !fb_fg0.local_card_drawn && !fb_fg0.teammate_cards_drawn;

                    if (!sq10a_ok) {
                        std::fprintf(stderr,
                                     "[错误] 门禁 1K-10a (小队 HUD 0%%/50%%/100%% 纯黑渐隐与 fg=0%% 静默) 失败! "
                                     "0%%(hw=%d vtx=%d bg=%d strip=%d sh=%d fg=%d fb=%d/%d) "
                                     "50%%(vtx=%d bg=%d a=[%u,%u]) 100%%(vtx=%d bg=%d a=[%u,%u]) "
                                     "fg0%%(hw=%d vtx=%d fb=%d/%d)\n",
                                     hw0 ? 1 : 0, vtx0, a0.pure_black_bg_cnt, a0.colored_strip_cnt,
                                     a0.dark_shadow_glyphs, a0.bright_fg_glyphs,
                                     fb0.local_card_drawn ? 1 : 0, fb0.teammate_cards_drawn ? 1 : 0,
                                     vtx50, a50.pure_black_bg_cnt, a50.min_black_bg_a, a50.max_black_bg_a,
                                     vtx100, a100.pure_black_bg_cnt, a100.min_black_bg_a, a100.max_black_bg_a,
                                     hw_fg0 ? 1 : 0, vtx_fg0,
                                     fb_fg0.local_card_drawn ? 1 : 0, fb_fg0.teammate_cards_drawn ? 1 : 0);
                        ImGui::DestroyContext(ctx);
                        if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                        return 31;
                    }
                }

                // ------------------------------------------------------------
                // 1K-10b: 击杀主面板 + 重甲 10 杀播报 + MVP 横幅 0% / 50% / 100% 线性渐隐校验
                // ------------------------------------------------------------
                {
                    WorldHudFrameSnapshot k_snap{};
                    Settings              k_base_cfg{};
                    BuildExtremeFullLoadSnapshot(k_snap, k_base_cfg, 1920.0f, 1080.0f, 0u);
                    k_snap.in_pause_or_mod_menu   = false;
                    k_snap.kill_hud_hidden_by_key = false;
                    k_snap.mvp_show_remaining_sec = 5.0f; // 处于 10s MVP 满不透明度窗内 (env_alpha == 1.0f)
                    k_snap.mvp_window_expired     = false;
                    k_snap.kill_mvp_slot          = 0;
                    k_snap.heavy_mvp_slot         = 1;

                    auto run_kill_panel_mode = [&](float bg_pct, int& out_vtx, MinimalQuadAudit& out_audit) {
                        Settings c = k_base_cfg;
                        c.kill.opacity_pct      = bg_pct;
                        c.kill.bg_opacity       = bg_pct * 0.01f;
                        c.kill.text_opacity_pct = 100.0f;
                        c.kill.text_opacity     = 1.0f;
                        kill_markers_hud.Reset();
                        io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                        io.DeltaTime   = 1.0f / 60.0f;
                        ImGui::NewFrame();
                        ImDrawList* dl = ImGui::GetBackgroundDrawList();
                        const int v0 = dl->VtxBuffer.Size;
                        kill_markers_hud.RenderKillPanel(dl, 1920.0f, 1080.0f, k_snap, c);
                        out_vtx   = dl->VtxBuffer.Size - v0;
                        out_audit = audit_minimal_quads(collect_quads(dl), 120.0f, 60.0f);
                        ImGui::Render();
                    };

                    auto run_mvp_mode = [&](float bg_pct, bool& out_drew, int& out_vtx, MinimalQuadAudit& out_audit) {
                        Settings c = k_base_cfg;
                        c.kill.opacity_pct      = bg_pct;
                        c.kill.bg_opacity       = bg_pct * 0.01f;
                        c.kill.text_opacity_pct = 100.0f;
                        c.kill.text_opacity     = 1.0f;
                        kill_markers_hud.Reset();
                        io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                        io.DeltaTime   = 1.0f / 60.0f;
                        ImGui::NewFrame();
                        ImDrawList* dl = ImGui::GetBackgroundDrawList();
                        const int v0 = dl->VtxBuffer.Size;
                        out_drew  = kill_markers_hud.RenderMvpBanner(dl, 1920.0f, 1080.0f, k_snap, c);
                        out_vtx   = dl->VtxBuffer.Size - v0;
                        out_audit = audit_minimal_quads(collect_quads(dl), 100.0f, 24.0f);
                        ImGui::Render();
                    };

                    auto run_heavy_notice_mode = [&](float bg_pct, int& out_vtx, MinimalQuadAudit& out_audit) {
                        Settings c{};
                        c.master.enabled            = true;
                        c.master.mod_kill           = true;
                        c.master.hide_in_bridge     = true;
                        c.kill.enabled              = true;
                        c.kill.heavy_notice_enabled = true;
                        c.kill.opacity_pct          = bg_pct;
                        c.kill.bg_opacity           = bg_pct * 0.01f;
                        c.kill.text_opacity_pct     = 100.0f;
                        c.kill.text_opacity         = 1.0f;
                        WorldHudFrameSnapshot hns{};
                        hns.phase                 = GamePhase::ShipBridge;
                        hns.in_pause_or_mod_menu  = false;
                        hns.heavy_notice_test_seq = 1u;
                        kill_markers_hud.Reset();
                        io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                        io.DeltaTime   = 1.0f / 60.0f;
                        ImGui::NewFrame();
                        ImDrawList* dl = ImGui::GetBackgroundDrawList();
                        const int v0 = dl->VtxBuffer.Size;
                        kill_markers_hud.Render(dl, 1920.0f, 1080.0f, 1.0f / 60.0f, hns, c);
                        out_vtx   = dl->VtxBuffer.Size - v0;
                        out_audit = audit_minimal_quads(collect_quads(dl), 100.0f, 24.0f);
                        ImGui::Render();
                    };

                    int kp_v0 = 0, kp_v50 = 0, kp_v100 = 0;
                    MinimalQuadAudit kp0{}, kp50{}, kp100{};
                    run_kill_panel_mode(0.0f,   kp_v0,   kp0);
                    run_kill_panel_mode(50.0f,  kp_v50,  kp50);
                    run_kill_panel_mode(100.0f, kp_v100, kp100);

                    bool mvp_d0 = false, mvp_d50 = false, mvp_d100 = false;
                    int mvp_v0 = 0, mvp_v50 = 0, mvp_v100 = 0;
                    MinimalQuadAudit mvp0{}, mvp50{}, mvp100{};
                    run_mvp_mode(0.0f,   mvp_d0,   mvp_v0,   mvp0);
                    run_mvp_mode(50.0f,  mvp_d50,  mvp_v50,  mvp50);
                    run_mvp_mode(100.0f, mvp_d100, mvp_v100, mvp100);

                    int hn_v0 = 0, hn_v50 = 0, hn_v100 = 0;
                    MinimalQuadAudit hn0{}, hn50{}, hn100{};
                    run_heavy_notice_mode(0.0f,   hn_v0,   hn0);
                    run_heavy_notice_mode(50.0f,  hn_v50,  hn50);
                    run_heavy_notice_mode(100.0f, hn_v100, hn100);

                    const bool kp_ok =
                        kp_v0 > 200 && kp0.pure_black_bg_cnt == 0 && kp0.colored_strip_cnt >= 4 &&
                        kp0.dark_shadow_glyphs > 0 && kp0.bright_fg_glyphs > 0 &&
                        kp_v50 > kp_v0 && kp50.pure_black_bg_cnt >= 1 &&
                        kp50.min_black_bg_a >= 122u && kp50.max_black_bg_a <= 134u &&
                        kp_v100 > kp_v0 && kp100.pure_black_bg_cnt >= 1 && kp100.max_black_bg_a == 255u;

                    const bool mvp_ok =
                        mvp_d0 && mvp_v0 > 20 && mvp0.pure_black_bg_cnt == 0 && mvp0.colored_strip_cnt >= 1 &&
                        mvp0.dark_shadow_glyphs > 0 && mvp0.bright_fg_glyphs > 0 &&
                        mvp_d50 && mvp_v50 > mvp_v0 && mvp50.pure_black_bg_cnt >= 1 &&
                        mvp50.min_black_bg_a >= 122u && mvp50.max_black_bg_a <= 134u &&
                        mvp_d100 && mvp_v100 > mvp_v0 && mvp100.pure_black_bg_cnt >= 1 && mvp100.max_black_bg_a == 255u;

                    const bool hn_ok =
                        hn_v0 > 20 && hn0.pure_black_bg_cnt == 0 && hn0.colored_strip_cnt >= 1 &&
                        hn0.dark_shadow_glyphs > 0 && hn0.bright_fg_glyphs > 0 &&
                        hn_v50 > hn_v0 && hn50.pure_black_bg_cnt >= 1 &&
                        hn50.min_black_bg_a >= 122u && hn50.max_black_bg_a <= 134u &&
                        hn_v100 > hn_v0 && hn100.pure_black_bg_cnt >= 1 && hn100.max_black_bg_a == 255u;

                    if (!kp_ok || !mvp_ok || !hn_ok) {
                        std::fprintf(stderr,
                                     "[错误] 门禁 1K-10b (击杀面板/MVP/重甲播报 0%%/50%%/100%% 渐隐) 失败! "
                                     "kp=%d(v=%d/%d/%d bg=%d/%d/%d a50=[%u,%u] a100=%u strip=%d) "
                                     "mvp=%d(v=%d/%d/%d bg=%d/%d/%d a50=[%u,%u] a100=%u strip=%d) "
                                     "hn=%d(v=%d/%d/%d bg=%d/%d/%d a50=[%u,%u] a100=%u strip=%d)\n",
                                     kp_ok ? 1 : 0, kp_v0, kp_v50, kp_v100,
                                     kp0.pure_black_bg_cnt, kp50.pure_black_bg_cnt, kp100.pure_black_bg_cnt,
                                     kp50.min_black_bg_a, kp50.max_black_bg_a, kp100.max_black_bg_a, kp0.colored_strip_cnt,
                                     mvp_ok ? 1 : 0, mvp_v0, mvp_v50, mvp_v100,
                                     mvp0.pure_black_bg_cnt, mvp50.pure_black_bg_cnt, mvp100.pure_black_bg_cnt,
                                     mvp50.min_black_bg_a, mvp50.max_black_bg_a, mvp100.max_black_bg_a, mvp0.colored_strip_cnt,
                                     hn_ok ? 1 : 0, hn_v0, hn_v50, hn_v100,
                                     hn0.pure_black_bg_cnt, hn50.pure_black_bg_cnt, hn100.pure_black_bg_cnt,
                                     hn50.min_black_bg_a, hn50.max_black_bg_a, hn100.max_black_bg_a, hn0.colored_strip_cnt);
                        ImGui::DestroyContext(ctx);
                        if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                        return 32;
                    }
                }

                // ------------------------------------------------------------
                // 1K-10c: 0% 无背景 + 200% 最大字号 + LV.150/87/64/42 + 超长名省略 +
                //         原生 3:1 水平 Stim / G-12 HE / AMW-20 尖峰与弹药包 1024.0f UV 联合验收
                // ------------------------------------------------------------
                {
                    SquadHudTextures sq10c_tex{};
                    sq10c_tex.native_icons_atlas_1024 = kMockNative1024;
                    sq10c_tex.native_icons_atlas_mip1 = kMockNative1024Mip1;
                    sq10c_tex.native_icons_atlas_mip2 = kMockNative1024Mip2;
                    sq10c_tex.equipment_atlas_1024    = kMockEquip1024_9;
                    sq10c_tex.equipment_atlas_mip1    = kMockEquip1024Mip1;
                    squad_hud.SetTextures(sq10c_tex);

                    WorldHudFrameSnapshot combo{};
                    combo.phase       = GamePhase::InMission;
                    combo.frame_seq   = 505u;
                    combo.squad_count = 4;

                    combo.squad[0].valid             = true;
                    combo.squad[0].is_local          = true;
                    combo.squad[0].is_alive          = true;
                    combo.squad[0].slot_index        = 0;
                    combo.squad[0].peer_id           = 0xDD01ULL;
                    combo.squad[0].level             = 150;
                    combo.squad[0].hp                = 100.0f;
                    combo.squad[0].hp_max            = 100.0f;
                    combo.squad[0].stims             = 3;
                    combo.squad[0].stims_max         = 4;
                    combo.squad[0].grenades          = 4;
                    combo.squad[0].grenades_max      = 4;
                    combo.squad[0].throwable_hash    = 0ULL; // 原生默认 G-12 HE
                    combo.squad[0].support.valid     = true;
                    combo.squad[0].support.item_hash = 0xB814EECE17533BC4ULL; // AMW-20 尖峰
                    combo.squad[0].support.icon_kind = WeaponIcon_AntiMaterielRifle;
                    combo.squad[0].support.rounds_in_mag = 4;
                    combo.squad[0].support.mag_capacity  = 5;
                    combo.squad[0].backpack.valid           = true;
                    combo.squad[0].backpack.kind            = BackpackKind::AmmoPack_AC_RR_Spear_Airburst;
                    combo.squad[0].backpack.item_hash       = 0x0949EEB3DC920324ULL; // AMW-20 尖峰弹药包
                    combo.squad[0].backpack.deposit_valid   = true;
                    combo.squad[0].backpack.charges_current = 3;
                    combo.squad[0].backpack.charges_max     = 4;
                    CopyUtf8Safe(combo.squad[0].name_utf8, "Commander_雪村千绘莉超级无敌战术补给前辈_Minimal200");

                    const int kComboLevels[3] = {87, 64, 42};
                    for (int ti = 1; ti < 4; ++ti) {
                        combo.squad[ti].valid          = true;
                        combo.squad[ti].is_local       = false;
                        combo.squad[ti].is_alive       = (ti != 3); // P4 阵亡保留 LV.42
                        combo.squad[ti].slot_index     = ti;
                        combo.squad[ti].peer_id        = 0xDD01ULL + static_cast<std::uint64_t>(ti);
                        combo.squad[ti].level          = kComboLevels[ti - 1];
                        combo.squad[ti].hp             = combo.squad[ti].is_alive ? 100.0f : 0.0f;
                        combo.squad[ti].hp_max         = 100.0f;
                        combo.squad[ti].stims          = 3;
                        combo.squad[ti].stims_max      = 4;
                        combo.squad[ti].grenades       = 3;
                        combo.squad[ti].grenades_max   = 4;
                        combo.squad[ti].throwable_hash = 0ULL;
                        CopyUtf8Safe(combo.squad[ti].name_utf8,
                                     (ti == 1) ? "自由民主重装护卫队超级长名Bravo"
                                   : (ti == 2) ? "超级地球火力支援先锋Charlie"
                                               : "自由之翼阵亡测试名DeadDiver");
                    }

                    Settings combo_cfg{};
                    combo_cfg.master.enabled         = true;
                    combo_cfg.master.mod_squad       = true;
                    combo_cfg.squad.enabled          = true;
                    combo_cfg.squad.show_teammates   = true;
                    combo_cfg.squad.bg_opacity_pct   = 0.0f;
                    combo_cfg.squad.bg_opacity       = 0.0f;
                    combo_cfg.squad.font_opacity_pct = 100.0f;
                    combo_cfg.squad.text_opacity     = 1.0f;
                    combo_cfg.squad.text_size_pct    = 200.0f;
                    combo_cfg.squad.text_scale       = 2.0f;
                    combo_cfg.squad.pos_x_pct        = 2.0f;
                    combo_cfg.squad.pos_y_pct        = 5.0f;
                    combo_cfg.squad.scale_pct        = 100.0f;
                    combo_cfg.squad.scale            = 1.0f;

                    squad_hud.Reset();
                    io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                    io.DeltaTime   = 1.0f / 60.0f;
                    ImGui::NewFrame();
                    ImDrawList* dl_c = ImGui::GetBackgroundDrawList();
                    const int clip0_c = dl_c->_ClipRectStack.Size;
                    const int tex0_c  = dl_c->_TextureIdStack.Size;
                    squad_hud.Render(dl_c, 1920.0f, 1080.0f, 1.0f / 60.0f, combo, combo_cfg);
                    const bool leak_c = (dl_c->_ClipRectStack.Size != clip0_c || dl_c->_TextureIdStack.Size != tex0_c);
                    const auto qs_c   = collect_quads(dl_c);
                    ImGui::Render();

                    // 仅检测卡片/抽屉级大底板 (>=180x35)，不误伤 5 段血条格紧致 1px 深黑描边 (~62x12)
                    const MinimalQuadAudit ac = audit_minimal_quads(qs_c, 180.0f, 35.0f);
                    int  c_stim = 0;
                    int  c_icon_shadows = 0;
                    bool c_stim_wide = true;
                    bool c_g12 = false, c_apex = false, c_apack = false;
                    ImFont* df = (io.Fonts && io.Fonts->Fonts.Size > 0) ? io.Fonts->Fonts[0] : nullptr;
                    const ImFontGlyph* gL   = df ? df->FindGlyph('L') : nullptr;
                    const ImFontGlyph* gV   = df ? df->FindGlyph('V') : nullptr;
                    const ImFontGlyph* gDot = df ? df->FindGlyph('.') : nullptr;
                    bool c_has_L = false, c_has_V = false;
                    int  c_local_dots = 0;
                    constexpr float kLocalCardTop = 1080.0f - (54.0f + 138.0f * 0.65f);
                    constexpr float kLocalHpTop   = 1080.0f - (54.0f + 92.0f * 0.65f);
                    for (const auto& q : qs_c) {
                        if (is_native1024_tex(q.tex)) {
                            // 区分 +1px 纯黑图标投影 Quad (RGB==0) 与前景图标 Quad
                            if ((q.col & 0x00FFFFFFu) == 0u) {
                                ++c_icon_shadows;
                                continue;
                            }
                            if (uv_hits_box1024(q, kStimBox1024)) {
                                ++c_stim;
                                const float asp = (q.x1 - q.x0) / std::max(0.1f, q.y1 - q.y0);
                                if (asp < 2.2f || asp > 3.6f) c_stim_wide = false;
                            }
                            if (uv_hits_box1024(q, kDefGrenBox1024)) c_g12   = true;
                            if (uv_hits_box1024(q, *kApexWpnBox))    c_apex  = true;
                            if (uv_hits_box1024(q, *kApexPackBox))   c_apack = true;
                        } else if (q.tex == io.Fonts->TexID && (q.u1 - q.u0) >= 1e-5f && (q.v1 - q.v0) >= 1e-5f) {
                            if (uv_hits_glyph(q, gL)) c_has_L = true;
                            if (uv_hits_glyph(q, gV)) c_has_V = true;
                            if (q.y0 >= kLocalCardTop - 12.0f && q.y1 <= kLocalHpTop + 4.0f && uv_hits_glyph(q, gDot)) {
                                ++c_local_dots;
                            }
                        }
                    }

                    squad_hud.SetTextures(SquadHudTextures{});
                    kill_markers_hud.SetTextures(KillAndMarkersHudTextures{});

                    if (leak_c || ac.pure_black_bg_cnt != 0 || ac.colored_strip_cnt < 4 ||
                        c_icon_shadows < 3 || c_stim < 3 || !c_stim_wide || !c_g12 || !c_apex || !c_apack ||
                        !c_has_L || !c_has_V || c_local_dots < 8) {
                        std::fprintf(stderr,
                                     "[错误] 门禁 1K-10c (0%%无背景+200%%字号+LV.xxx+长名省略+1024原生图标联检) 失败! "
                                     "leak=%d bg=%d strip=%d ic_sh=%d stim=%d(wide=%d) g12=%d apex=%d apack=%d lv=(%d,%d) dots=%d\n",
                                     leak_c ? 1 : 0, ac.pure_black_bg_cnt, ac.colored_strip_cnt, c_icon_shadows,
                                     c_stim, c_stim_wide ? 1 : 0, c_g12 ? 1 : 0, c_apex ? 1 : 0, c_apack ? 1 : 0,
                                     c_has_L ? 1 : 0, c_has_V ? 1 : 0, c_local_dots);
                        ImGui::DestroyContext(ctx);
                        if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);
                        return 33;
                    }
                }

                std::printf("[门禁 1K-10] 极简透明版专项断言 (0%%无底板+细条暗影 / 50%%[122..134] / 100%%[255] / fg=0%%静默 / 0%%+200%%+LV+1024原生图标) PASS!\n");
            }
        }
#endif
    }

    const int kResolutions[5][2] = {
        {1280, 800},
        {1600, 900},
        {1920, 1080},
        {2560, 1440},
        {3840, 2160},
    };

    bool   all_passed     = true;
    double full_4k_vec_ms = 0.0;
    double full_4k_tex_ms = 0.0;

    // 步骤 2: 纯矢量/微网格回退通道 — 1080p / 1440p / 4K 各 10,000 帧极端满载与畸形快照压测
    std::printf("\n--- 通道 A: 无外部 SRV 纯矢量/内嵌回退管线 (10,000 帧/场景) ---\n");
    squad_hud.SetTextures(SquadHudTextures{});
    kill_markers_hud.SetTextures(KillAndMarkersHudTextures{});

    for (const auto& res_pair : kResolutions) {
        const int  w     = res_pair[0];
        const int  h     = res_pair[1];
        const bool is_4k = (w == 3840 && h == 2160);

        squad_hud.Reset();
        kill_markers_hud.Reset();
        const BenchmarkResult r_full = RunHeadless10kFrames(
            "满载全HUD(矢量通道)", w, h, false, is_4k, 10000u,
            [&](ImDrawList* dl, const WorldHudFrameSnapshot& s, const Settings& c, float vw, float vh, float dt) {
                squad_hud.Render(dl, vw, vh, dt, s, c);
                kill_markers_hud.Render(dl, vw, vh, dt, s, c);
            });
        if (is_4k) full_4k_vec_ms = r_full.avg_ms;

        squad_hud.Reset();
        kill_markers_hud.Reset();
        const BenchmarkResult r_chaos = RunHeadless10kFrames(
            "畸形异常HUD(防除零/NaN)", w, h, true, is_4k, 10000u,
            [&](ImDrawList* dl, const WorldHudFrameSnapshot& s, const Settings& c, float vw, float vh, float dt) {
                squad_hud.Render(dl, vw, vh, dt, s, c);
                kill_markers_hud.Render(dl, vw, vh, dt, s, c);
            });

        all_passed = all_passed && r_full.passed && r_chaos.passed;
    }

    // 步骤 3: 绑定模拟 D3D12 GPU 1024 原生图集句柄通道 — 5 档分辨率 x 10,000 帧压测（覆盖纹理切换栈与 1024 UV）
    std::printf("\n--- 通道 B: 绑定 D3D12 GPU 1024 原生图集极简透明管线 (10,000 帧/场景) ---\n");
    SquadHudTextures mock_squad_tex{};
    mock_squad_tex.native_icons_atlas_1024 = static_cast<ImTextureID>(0x2001ULL);
    mock_squad_tex.native_icons_atlas_mip1 = static_cast<ImTextureID>(0x2011ULL);
    mock_squad_tex.native_icons_atlas_mip2 = static_cast<ImTextureID>(0x2012ULL);
    mock_squad_tex.equipment_atlas_1024    = static_cast<ImTextureID>(0x2004ULL);
    mock_squad_tex.equipment_atlas_mip1    = static_cast<ImTextureID>(0x2014ULL);

    KillAndMarkersHudTextures mock_kill_tex{};
    mock_kill_tex.equipment_atlas_1024    = static_cast<ImTextureID>(0x3009ULL);
    mock_kill_tex.equipment_atlas_mip1    = static_cast<ImTextureID>(0x3019ULL);
    mock_kill_tex.native_icons_atlas_1024 = static_cast<ImTextureID>(0x2001ULL);
    mock_kill_tex.native_icons_atlas_mip1 = static_cast<ImTextureID>(0x2011ULL);
    mock_kill_tex.native_icons_atlas_mip2 = static_cast<ImTextureID>(0x2012ULL);

    squad_hud.SetTextures(mock_squad_tex);
    kill_markers_hud.SetTextures(mock_kill_tex);

    for (const auto& res_pair : kResolutions) {
        const int  w     = res_pair[0];
        const int  h     = res_pair[1];
        const bool is_4k = (w == 3840 && h == 2160);

        squad_hud.Reset();
        kill_markers_hud.Reset();
        const BenchmarkResult r_tex = RunHeadless10kFrames(
            "满载全HUD(GPU图集通道)", w, h, false, is_4k, 10000u,
            [&](ImDrawList* dl, const WorldHudFrameSnapshot& s, const Settings& c, float vw, float vh, float dt) {
                squad_hud.Render(dl, vw, vh, dt, s, c);
                kill_markers_hud.Render(dl, vw, vh, dt, s, c);
            });
        if (is_4k) full_4k_tex_ms = r_tex.avg_ms;

        squad_hud.Reset();
        kill_markers_hud.Reset();
        const BenchmarkResult r_tex_chaos = RunHeadless10kFrames(
            "畸形HUD(GPU图集通道)", w, h, true, is_4k, 10000u,
            [&](ImDrawList* dl, const WorldHudFrameSnapshot& s, const Settings& c, float vw, float vh, float dt) {
                squad_hud.Render(dl, vw, vh, dt, s, c);
                kill_markers_hud.Render(dl, vw, vh, dt, s, c);
            });

        all_passed = all_passed && r_tex.passed && r_tex_chaos.passed;
    }

    ImGui::DestroyContext(ctx);
    if (veh_handle) ::RemoveVectoredExceptionHandler(veh_handle);

    const std::uint64_t im_asserts = icefeather::test_detail::g_imgui_assert_failures.load();
    const std::uint64_t veh_errs   = g_veh_exception_count.load();
    if (im_asserts > 0u) {
        std::fprintf(stderr, "[错误] Dear ImGui 内部断言触发 %llu 次! 首处: %s (%s:%d)\n",
                     static_cast<unsigned long long>(im_asserts),
                     icefeather::test_detail::g_first_assert_expr ? icefeather::test_detail::g_first_assert_expr : "?",
                     icefeather::test_detail::g_first_assert_file ? icefeather::test_detail::g_first_assert_file : "?",
                     icefeather::test_detail::g_first_assert_line);
        all_passed = false;
    }
    if (veh_errs > 0u) {
        std::fprintf(stderr, "[错误] 捕获到未受控硬件异常 %llu 次! 首个异常码=0x%08lX\n",
                     static_cast<unsigned long long>(veh_errs),
                     static_cast<unsigned long>(g_first_exception_code.load()));
        all_passed = false;
    }

    std::printf("\n================================================================================\n");
    std::printf("  [终极门禁结论] %s\n", all_passed ? "120,000 帧全部分辨率与双通道门禁 100% 通过！" : "未通过门禁，请修复上述问题！");
    std::printf("  - 4K (3840x2160) 满载单帧耗时: 矢量通道 %.4f ms | GPU图集通道 %.4f ms (门禁上限 < 0.1500 ms)\n",
                full_4k_vec_ms, full_4k_tex_ms);
    std::printf("  - ImGui 内部断言触发: %llu 次 | 硬件异常(VEH): %llu 次\n",
                static_cast<unsigned long long>(im_asserts),
                static_cast<unsigned long long>(veh_errs));
    std::printf("================================================================================\n");

    return all_passed ? 0 : 1;
#endif
}
