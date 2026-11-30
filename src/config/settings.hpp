#pragma once
#ifndef ICEFEATHER_CONFIG_SETTINGS_HPP_
#define ICEFEATHER_CONFIG_SETTINGS_HPP_

// ============================================================================
// 冰羽绫纱整合包 无背景极简透明版 (C++20 原生极速 Build b26568081)
// 文件: src/config/settings.hpp
// 职责:
//   1. 完整保留 8 个独立中文菜单页（共 156 项 ESC 可见控件，零立绘头像、默认纯黑背景 0% 全透明）：
//      - "00 冰羽绫纱整合包"          (6 大子模块总开关 + HUD 语言 + 舰桥自动隐藏 + 重置默认)
//      - "01 声音 · 距离报警 1/2"     (开关、普通/Boss距离档、音量模式、音量%、enemy_01..20)
//      - "01 声音 · 距离报警 2/2"     (Boss独立音效开关 + enemy_21..35 全部 35 种大型敌人)
//      - "02 击杀 · 实时统计"         (19 项: 击杀统计与重甲10杀播报，背景透明度默认 0% 无背景)
//      - "03 飞鹰 · 自动补给"         (15 项: 半径/敌限/8款飞鹰阈值/间隔/自检)
//      - "04 地图 · 空弹雷达"         ( 8 项: 自己空弹装备、队友空弹装备、小地图与3D辅助标记)
//      - "05 队友 · 小队状态栏"       (26 项: 极简透明小队栏、前景/背景独立透明度、QScan 8项、四人演示)
//      - "06 补给 · 智能补给包"       (32 项: 5类资源条件/比例/余量/满载覆盖/5键触发)
//   2. 每页中文 mod_id UTF-8 长度严格 < 60 字节，单页注册控件数均 <= 32 行（适配原生 ESC 模组菜单页容量）。
//   3. 保持 Standard Layout / Trivially Copyable POD 特性，支持热重载无损序列化与独立 INI 持久化。
// ============================================================================

#include "host_plugin_api.hpp"
#include "host_setting_meta.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace icefeather {

// 插件全局身份与开源致谢常量（严格对齐 HD2Runtime & DRIVER HUD 许可证要求）
inline constexpr const char* kPluginId      = "com.icefeather.hud_suite.minimal";
inline constexpr const char* kPluginName    = "冰羽绫纱整合包 无背景极简透明版 (C++20 原生极速)";
inline constexpr const char* kPluginVersion = "6.8.6-minimal-cpp20-b26568081";
inline constexpr const char* kPluginAuthor  =
    "Icefeather Suite | Uses code / research from HD2Runtime by SkyeShade (https://github.com/SkyeShade/HD2Runtime) | DRIVER HUD Copyright (c) 2026 FireScallion (MIT)";

// 8 个独立原生 ESC 模组菜单左侧栏中文标题（均 < 60 字节 UTF-8，且单页控件数 <= 32）
inline constexpr const char* kMenuMod_00_Suite  = "00 冰羽绫纱整合包";
inline constexpr const char* kMenuMod_01_ProxA  = "01 声音 · 距离报警 1/2";
inline constexpr const char* kMenuMod_01_ProxB  = "01 声音 · 距离报警 2/2";
inline constexpr const char* kMenuMod_02_Kill   = "02 击杀 · 实时统计";
inline constexpr const char* kMenuMod_03_Eagle  = "03 飞鹰 · 自动补给";
inline constexpr const char* kMenuMod_04_Empty  = "04 地图 · 空弹雷达";
inline constexpr const char* kMenuMod_05_Squad  = "05 队友 · 小队状态栏";
inline constexpr const char* kMenuMod_06_Supply = "06 补给 · 智能补给包";

// 相对游戏工作目录的持久化 INI 路径（与经典立绘版互相独立）
inline constexpr const char*    kDefaultIniPathA = "mods/config/icefeather_hud_minimal.ini";
inline constexpr const wchar_t* kDefaultIniPathW = L"mods\\config\\icefeather_hud_minimal.ini";

// 距离报警白名单大型敌人总数（enemy_01 .. enemy_35）
inline constexpr std::size_t kProximityEnemyCount = 35u;

// 原版 00_suite_header.lua (L452..L520) enemy_01..enemy_35 精确 64 位类型哈希顺序表
inline constexpr std::uint64_t kProximityEnemyHashes[kProximityEnemyCount] = {
    0x9E2E17F2CCCCAFDDULL, // 01 虫族 · 吐酸泰坦 / Bile Titan
    0xEF04CB84D097A497ULL, // 02 虫族 · 孢裂吐酸泰坦 / Spore Burst Bile Titan
    0xD465D9C7F77A07CBULL, // 03 虫族 · 霸王虫 / Hivelord
    0x1A7FCDFF98C664B0ULL, // 04 虫族 · 强袭虫 / Charger
    0x3AFF5FD7D5450B99ULL, // 05 虫族 · 巨兽级强袭虫 / Charger Behemoth
    0xA05BD1EC67B3AC4CULL, // 06 虫族 · 巨兽级强袭虫 / Charger Behemoth MK2
    0x0AB7B92B131C228CULL, // 07 虫族 · 爆裂强袭虫 / Rupture Charger
    0x6B202392F4AB605EULL, // 08 虫族 · 孢子强袭虫 / Spore Charger
    0xDCF8E74212FBEE3BULL, // 09 虫族 · 穿刺虫 / Impaler
    0xF79CD8BB654397DFULL, // 10 虫族 · 阿尔法指挥官 / Alpha Commander
    0xD522FD4748D443A5ULL, // 11 虫族 · 虫族指挥官 / Brood Commander
    0xF540CA9D9D4A422EULL, // 12 虫族 · 追踪虫 / Stalker
    0x965EAE5A51ACDD4AULL, // 13 光能族 · 猎杀器 / Harvester
    0xD63FCBFF0851B7AFULL, // 14 光能族 · 猎杀器 / Harvester MK2
    0xF22D027B37BEF107ULL, // 15 光能族 · 利维坦 / Leviathan
    0xD37E8D120D2836E3ULL, // 16 机器人 · 移动工厂 / Factory Strider
    0x30F2DEE2333F227AULL, // 17 机器人 · 移动工厂 / Jammer Factory Strider
    0xBC242702FB46B7E7ULL, // 18 机器人 · 噪轰引擎 / Vox Engine
    0x96BA14C9EBB49CE1ULL, // 19 机器人 · 巨型抹煞者 / Hulk
    0x3E0537D606438FEAULL, // 20 机器人 · 巨型炙炎者 / Hulk Scorcher
    0x6DAB2EADF5D8B692ULL, // 21 机器人 · 巨型烈焰轰炸者 / Hulk Firebomber
    0x137988CEA16458F7ULL, // 22 机器人 · 巨型碾压者 / Hulk Bruiser
    0x1E66EE1F6F7FD00EULL, // 23 机器人 · 巨型抹煞者 / Hulk Obliterator
    0x32CDEADA234FB8DFULL, // 24 机器人 · 喷气旅巨型碾压者 / Jet Brigade Hulk Bruiser
    0xE44EC9F9B3FE1D2AULL, // 25 机器人 · 喷气旅巨型炙炎者 / Jet Brigade Hulk Scorcher
    0x53D8919D7B8ABD67ULL, // 26 机器人 · 湮灭坦克 / Annihilator Tank
    0x31BAE74D2F064D8DULL, // 27 机器人 · 湮灭坦克 / Annihilator Tank MK2
    0xC6449FFD9EA3779CULL, // 28 机器人 · 碎裂坦克 / Shredder Tank
    0x63DF3D07B7424588ULL, // 29 机器人 · 铁幕坦克 / Barrager Tank
    0x5D142C3A73EBC634ULL, // 30 机器人 · 铁幕坦克 / Barrager Tank Ballistic Missile
    0x2CF3488C4845F8BDULL, // 31 机器人 · 炮塔 / Cannon Turret
    0xABDB2E2A0479D8CAULL, // 32 机器人 · 炮塔 / Cannon Turret MK2
    0x282EB766C1FFA6A1ULL, // 33 机器人 · 炮舰 / Gunship
    0xEF570293245A17C2ULL, // 34 机器人 · 战争纵步者 / War Strider
    0xFD5247653C897803ULL, // 35 待确认 · 未确认大型单位 / Unconfirmed large unit
};

// ----------------------------------------------------------------------------
// 0. 全局整合包总控配置 (`master` -> "00 冰羽绫纱整合包")
// ----------------------------------------------------------------------------
struct MasterSettings {
    bool    enabled          = true; // 整合包全局总开关
    bool    mod_proximity    = true; // 00页子模块开关：01 声音 / Alerts
    bool    mod_kill         = true; // 00页子模块开关：02 击杀 / Kills
    bool    mod_eagle        = true; // 00页子模块开关：03 飞鹰 / Eagle
    bool    mod_empty        = true; // 00页子模块开关：04 地图 / Radar
    bool    mod_squad        = true; // 00页子模块开关：05 队友 / Squad
    bool    mod_supply       = true; // 00页子模块开关：06 补给 / Supply
    bool    hide_in_bridge   = true;  // 超级驱逐舰舰桥自动隐藏战斗 HUD
    bool    audio_enabled    = true;  // 全局战术音频总开关
    bool    test_all_modules = false; // 自复位测试开关：一键检测全部功能
    int32_t hud_language     = 0;     // HUD 语言：0 = 中文 (zh), 1 = English (en)
};

// ----------------------------------------------------------------------------
// 1. 左下角极简透明小队状态栏配置 (`squad` -> "05 队友 · 小队状态栏")
//    注：QScan 的 8 个菜单项也挂在 "05 队友 · 小队状态栏" 页中，对应 `qscan` 子结构
// ----------------------------------------------------------------------------
struct SquadHudSettings {
    bool    enabled                = true;  // 启用自定义 HUD / Enable HUD
    bool    show_teammates         = true;  // 显示队友信息 / Show teammates (team_test)
    bool    show_stratagems        = true;  // 队友四战备与游戏冷却 / Team stratagems (squad_loadout_v0317)
    bool    local_ready_sound      = true;  // 本人战备就绪音效 / Local ready sound (local_ready_snap)
    bool    show_boosters          = true;  // 本人和队友强化剂 / Squad boosters (squad_boosters_v0317)

    // 原版百分比滑条字段（直接绑定 ESC 滑条，显示 0~100 / 0~200 / 50~200 / 0~150）
    float   pos_x_pct              = 2.0f;   // 横向位置 (%) 0..70, 默认 2
    float   pos_y_pct              = 5.0f;   // 距离底部 (%) 0..60, 默认 5
    float   bg_opacity_pct         = 0.0f;   // 背景透明度 0..100%, 默认 0 (完全透明无背景, 100%=纯黑不透明底)
    float   font_opacity_pct       = 100.0f; // 前景与文字透明度 0..100%, 默认 100 (文字/血条/原生图标总透明度；0 关闭 HUD)
    float   text_size_pct          = 100.0f; // 文字大小 0..200%, 默认 100
    float   icon_scale_pct         = 100.0f; // 图标大小 50..200%, 默认 100
    float   scale_pct              = 100.0f; // 整体缩放 0..150%, 默认 100 (0 关闭自定义 HUD)

    // 同步归一化派生字段（由 SyncDerivedFields 保持与 *_pct * 0.01f 一致，兼容读取 0..1 / 0..2 的代码）
    float   scale                  = 1.00f;      // = scale_pct * 0.01f
    float   bg_opacity             = 0.00f;      // = bg_opacity_pct * 0.01f (默认 0.00 = 完全透明无背景)
    float   text_opacity           = 1.00f;      // = font_opacity_pct * 0.01f
    float   text_scale             = 1.00f;      // = text_size_pct * 0.01f
    float   icon_scale             = 1.00f;      // = icon_scale_pct * 0.01f
    float   teammate_font_mul      = 1.3333334f; // R6.5 队友字号 +1/3 放大系数 (4/3)
    float   offset_x               = 0.0f;       // 精细水平像素微调 (F10/INI)
    float   offset_y               = 0.0f;       // 精细垂直像素微调 (F10/INI)

    bool    low_supply_alert       = true;  // 队友低补给提醒 / Team supply alerts (team_supplies)
    bool    team_backpack_reads    = true;  // 队友背包状态读取 / Team backpack reads (team_pack_warning)
    bool    hide_original_hud      = true;  // 隐藏原版本人健康与资源栏 / Hide native resources
    bool    full_hide_original_hud = true;  // 完整隐藏原版本人面板 / Hide native self panel
    bool    preview_mock_data      = false; // 四人演示（非真实数据） / Preview (mock data)
};

// ----------------------------------------------------------------------------
// 2. 实时击杀统计面板配置 (`kill` -> "02 击杀 · 实时统计")
// ----------------------------------------------------------------------------
struct KillHudSettings {
    bool    enabled                = true;   // 显示 HUD / Show HUD
    float   scale_pct              = 100.0f; // 界面缩放 % (80..150, step 10, 默认 100)
    float   pos_x_pct              = 20.0f;  // 水平位置 % (0..100, step 1, 默认 20)
    float   pos_y_pct              = 4.0f;   // 垂直位置 % (0..100, step 1, 默认 4)
    int32_t hide_key               = 0;      // 隐藏键：0=F12, 1=F6, 2=F7, 3=F8, 4=F9, 5=F10, 6=F11, 7=无
    bool    show_team              = true;   // 显示全队统计 / Show squad stats
    bool    show_total_kills       = true;   // 显示总击杀数 / Show total kills (show_kills)
    bool    show_heavy_kills       = true;   // 显示重甲击杀 / Show heavy kills (show_heavy)
    bool    show_friendly_kills    = true;   // 显示友军误杀 / Show friendly fire (show_teamkill)
    bool    show_deaths            = true;   // 显示阵亡次数 / Show deaths
    bool    show_heavy_breakdown   = true;   // 显示敌人明细 / Show enemy breakdown (show_enemies)
    bool    show_mvp               = true;   // 显示 MVP 徽章 / Show MVP badges
    float   opacity_pct            = 0.0f;   // 背景透明度 % (0..100, step 5, 默认 0 = 完全透明无背景, 100 = 纯黑不透明底)
    float   text_opacity_pct       = 100.0f; // 字体不透明度/清晰度 % (50..150, step 5, 默认 100)

    // 同步归一化派生字段（= *_pct * 0.01f）
    float   scale                  = 1.00f;  // = scale_pct * 0.01f (0.80..1.50)
    float   bg_opacity             = 0.00f;  // = opacity_pct * 0.01f (0.00..1.00, 默认 0.00 = 完全透明无背景)
    float   text_opacity           = 1.00f;  // = text_opacity_pct * 0.01f (0.50..1.50)
    float   offset_x               = 0.0f;
    float   offset_y               = 0.0f;

    // 重甲 10 杀里程碑播报配置
    bool    heavy_notice_enabled    = true;  // 启用重甲10杀播报
    bool    heavy_notice_sound      = true;  // 启用重甲10杀提示音
    float   heavy_notice_volume_pct = 65.0f; // 重甲提示音音量 % (0..100, 默认 65)
    float   heavy_notice_volume     = 0.65f; // = heavy_notice_volume_pct * 0.01f
    bool    heavy_notice_test       = false; // 自复位测试开关：测试重甲播报 / TEST NOTICE
    bool    test_mvp_and_breakdown  = false; // 自复位测试开关：演示击杀明细与 MVP
    float   heavy_notice_hold_s     = 5.0f;
    float   heavy_notice_fade_s     = 2.0f;
    float   heavy_notice_x_pct      = 3.0f;
    float   heavy_notice_y_pct      = 45.0f;
    float   heavy_notice_scale      = 1.00f;
};

// ----------------------------------------------------------------------------
// 3. 大型敌人靠近声音报警配置 (`proximity` -> "01 声音 · 距离报警 1/2 & 2/2")
//    注：原版 01 声音模块是纯声音报警；屏幕敌人头顶标签统一走 `05 队友` 的 `qscan`！
// ----------------------------------------------------------------------------
struct ProximitySettings {
    bool    enabled               = true;  // 模块启用状态
    bool    sound_enabled         = true;  // 启用靠近循环警报音
    bool    boss_sound_enabled    = true;  // 启用 Boss 专属警报音 (boss_enabled)
    float   alert_distance_m      = 20.0f; // 普通重甲警报距离档：20 / 30 / 40 米 (默认 20)
    float   boss_distance_m       = 60.0f; // Boss 警报距离档：60 / 80 / 100 米 (默认 60)
    int32_t volume_mode           = 0;     // 音量模式：0=off(完全不碰游戏音量,默认), 1=fade(仅淡出控制), 2=all(全程控制)
    int32_t alarm_volume_pct      = 6;     // 报警音量百分比 1..100% (默认 6%)
    float   sound_volume          = 0.06f; // = alarm_volume_pct * 0.01f

    // enemy_01 .. enemy_35 全部 35 种大型敌人独立开关（默认全部开启，顺序对应 kProximityEnemyHashes[0..34]）
    bool    enemy_enabled[kProximityEnemyCount]{
        true, true, true, true, true, true, true, true, true, true,
        true, true, true, true, true, true, true, true, true, true,
        true, true, true, true, true, true, true, true, true, true,
        true, true, true, true, true
    };

    // 底层扫描与 3D 相机投影辅助参数（注意：原版 01 声音不画屏幕大框，show_offscreen_arrows/show_urgent_banner 默认关闭）
    float   urgent_distance_m     = 15.0f;
    float   scan_radius_m         = 115.0f; // 覆盖最大 Boss 距离档 100m 及其 1.10x 迟滞 (110m)
    int32_t max_markers           = 32;
    bool    show_offscreen_arrows = false;  // 原版无此橙框，默认 false
    bool    show_urgent_banner    = false;  // 原版无此横幅，默认 false
    float   marker_scale          = 1.00f;
    float   opacity               = 0.95f;
    float   sound_cooldown_sec    = 0.35f;
    int32_t camera_axis_mode      = 0;      // 3D 相机矩阵轴向预设 (0..5)
    float   camera_fov_deg        = 55.0f;  // 垂直 FOV 回退度数
    bool    camera_auto_fov       = true;   // 优先读取实时相机 FOV
    bool    test_alarm            = false;  // 自复位测试开关：试听重型接近警报音
    bool    test_boss_alarm       = false;  // 自复位测试开关：试听巨型 Boss 警报音
};

// 查询某 64 位敌人类型哈希是否在 01 声音模块 35 种独立开关中处于启用状态
// （同时透明映射 b26568081 同种 Boss/重甲变体哈希与蟑龙，保持 kProximityEnemyCount=35 与 INI 结构 100% 零破坏）
[[nodiscard]] constexpr bool IsProximityEnemyHashEnabled(
    const ProximitySettings& prox,
    std::uint64_t type_hash) noexcept {
    for (std::size_t i = 0u; i < kProximityEnemyCount; ++i) {
        if (kProximityEnemyHashes[i] == type_hash) {
            return prox.enemy_enabled[i];
        }
    }
    switch (type_hash) {
        case 0xF22D027B37BEEBAAULL: // 光能族 · 利维坦 b26568081 目录变体哈希 -> 绑定 enemy_15 (index 14)
            return prox.enemy_enabled[14];
        case 0xBC242702FB46BD78ULL: // 机器人 · 噪轰引擎 (Vox Engine) 额外哈希 -> 绑定 enemy_18 (index 17)
            return prox.enemy_enabled[17];
        case 0xBB2984B9B83EBFD1ULL: // 光能族 · 猎杀器 (Harvester) 变体哈希 -> 绑定 enemy_13 / enemy_14 (index 12/13)
            return prox.enemy_enabled[12] || prox.enemy_enabled[13];
        case 0x960B48A421A3FAAAULL: // 虫族 · 蟑龙 (Dragonroach) -> 绑定虫族泰坦系 enemy_01/02 或大型单位 enemy_35
            return prox.enemy_enabled[0] || prox.enemy_enabled[1] || prox.enemy_enabled[34];
        default:
            return false;
    }
}

// ----------------------------------------------------------------------------
// 4. 飞鹰自动补给重装配置 (`eagle` -> "03 飞鹰 · 自动补给"，原版全部 14 项)
// ----------------------------------------------------------------------------
struct EagleRearmSettings {
    bool    enabled              = true;  // 启用自动补给 / ENABLE
    float   safe_radius_m        = 75.0f; // 检测半径 50..100m, step 5, 默认 75
    int32_t enemy_limit          = 30;    // 敌人数阈值 10..50, step 5, 默认 30 (半径内活体敌人数严格 < 此值)
    bool    multi_total_mode     = true;  // 多飞鹰总次数 / TOTAL MODE
    int32_t total_uses_threshold = 2;     // 总剩余次数 1..2, 默认 2

    // 8 款飞鹰各自独立剩余次数阈值（范围 1..2，按原版 EAGLE_ORDER: 18,30,3,65,140,133,38,126）
    int32_t uses_airstrike       = 1;     // [18]  飞鹰空袭 (默认 1)
    int32_t uses_strafing_run    = 2;     // [30]  飞鹰机枪扫射 (默认 2)
    int32_t uses_bomb_500kg      = 1;     // [3]   飞鹰500千克炸弹 (默认 1)
    int32_t uses_cluster_bomb    = 2;     // [65]  飞鹰集束炸弹 (默认 2)
    int32_t uses_rocket_pods     = 1;     // [140] 飞鹰110毫米火箭巢 (默认 1)
    int32_t uses_napalm          = 1;     // [133] 飞鹰凝固汽油弹 (默认 1)
    int32_t uses_smoke           = 1;     // [38]  飞鹰烟雾空袭 (默认 1)
    int32_t uses_gas             = 1;     // [126] 飞鹰毒气空袭 (默认 1)

    int32_t input_interval_ms    = 70;    // 输入间隔 0..250ms, step 5, 默认 70

    // 状态机内部时序参数（原版固定时序：10s 检查、50ms 步进、210s 确认超时）
    bool    sound_enabled        = true;
    bool    toast_enabled        = true;
    float   check_interval_s     = 10.0f;
    int32_t step_timer_ms        = 50;
    float   confirm_timeout_s    = 210.0f;
    float   cooldown_debounce_s  = 6.0f;
    bool    test_trigger         = false; // 自复位测试开关：飞鹰重装状态与提示自检
};

// ----------------------------------------------------------------------------
// 5. 空弹药支援雷达配置 (`empty` -> "04 地图 · 空弹雷达")
// ----------------------------------------------------------------------------
struct EmptyWeaponSettings {
    bool    enabled                = true;  // 自己的空弹药装备 / OWN EMPTY GEAR (own_empty)
    bool    show_teammate_empty    = false; // 队友的空弹药装备 / TEAM EMPTY GEAR (team_empty)
    bool    minimap_enabled        = true;  // 原版 Tab 小地图空弹红标开关 (INI: minimap_enabled)
    float   minimap_max_distance_m = 50.0f; // 原版 Tab 小地图最大显示距离 10..150m, 步进 5m, 默认 50m (INI: minimap_max_distance_m)
    bool    screen_marker_enabled  = true;  // 屏幕 3D 辅助标记开关
    bool    show_all_own_gear      = true;  // 3D 辅助标记显示本人全部掉落支援武器与背包（空弹红、有弹高亮带余量，INI: show_all_own_gear）
    float   max_distance_m         = 60.0f; // 3D 屏幕辅助标记最大距离 15..150m (默认 60)
    float   marker_scale           = 1.00f;
    float   opacity                = 0.95f;
    bool    test_marker            = false; // 自复位测试开关：演示空弹武器雷达标记
};

// ----------------------------------------------------------------------------
// 6. 智能补给背包全量 32 项配置 (`supply` -> "06 补给 · 智能补给包")
//    严格对齐原版 src_06_supply.lua (L69..L92) 全部 32 项控件与 1 基枚举约定！
// ----------------------------------------------------------------------------
struct AutoSupplySettings {
    // [控件 01..12] 顶层策略与动作参数
    bool    enabled               = true;  // [01] 启用自动补给 / ENABLE
    int32_t preset                = 1;     // [02] 触发方案 1..4: 1=低于1/2(<50%), 2=低于1/3, 3=低于1/4, 4=逐项自定义
    int32_t combine_mode          = 1;     // [03] 普通触发组合 1..3: 1=全部满足(ALL), 2=任意满足(ANY), 3=至少N项
    int32_t min_matches           = 3;     // [04] 至少满足项数 N (1..5, 默认 3)
    bool    emergency_zero_stim   = true;  // [05] 针剂紧急补给 / EMERGENCY (force_stims)
    int32_t activation_mode       = 1;     // [06] 补给触发方式: 0=仅提示, 1=模拟5键(默认), 2=安全校验触发
    int32_t keep_reserve_boxes    = 0;     // [07] 保留补给数量 / RESERVE (0..3, 默认 0)
    bool    emergency_use_reserve = true;  // [08] 紧急可用保留箱 / OVERRIDE (默认 true)
    float   cooldown_sec          = 0.0f;  // [09] 普通补给冷却秒 / COOLDOWN (0..30s, 默认 0)
    int32_t stable_delay_choice   = 1;     // [10] 普通条件持续秒档位 1..4: 1=0s, 2=0.5s, 3=1s, 4=2s (默认 1)
    int32_t read_policy           = 3;     // [11] 空槽与不可读策略 1..3: 1=忽略空槽, 2=严格阻止, 3=忽略空槽及不可读 (默认 3)
    int32_t ammo_basis            = 1;     // [12] 武器弹药口径 1..3: 1=备用弹匣, 2=携带总发数, 3=当前弹匣 (默认 1)

    // [控件 13..27] 5 大资源类别各自的条件模式 (1=跟随方案, 2=不参与, 3=自定比例, 4=自定数量) + 比例(1..100) + 余量
    int32_t primary_mode          = 1;     // [13] 主武器条件 (1..4, 默认 1)
    int32_t primary_percent       = 50;    // [14] 主武器比例百分数 (1..100, 默认 50)
    int32_t primary_count         = 2;     // [15] 主武器剩余数量 (0..1000, 默认 2)

    int32_t secondary_mode        = 1;     // [16] 副武器条件 (1..4, 默认 1)
    int32_t secondary_percent     = 50;    // [17] 副武器比例百分数 (1..100, 默认 50)
    int32_t secondary_count       = 2;     // [18] 副武器剩余数量 (0..1000, 默认 2)

    int32_t support_mode          = 1;     // [19] 支援武器条件 (1..4, 默认 1)
    int32_t support_percent       = 50;    // [20] 支援武器比例百分数 (1..100, 默认 50)
    int32_t support_count         = 2;     // [21] 支援武器剩余数量 (0..1000, 默认 2)

    int32_t stims_mode            = 1;     // [22] 针剂条件 (1..4, 默认 1)
    int32_t stims_percent         = 50;    // [23] 针剂比例百分数 (1..100, 默认 50)
    int32_t stims_count           = 1;     // [24] 针剂剩余数量 (0..32, 默认 1)

    int32_t grenades_mode         = 1;     // [25] 手雷条件 (1..4, 默认 1)
    int32_t grenades_percent      = 50;    // [26] 手雷比例百分数 (1..100, 默认 50)
    int32_t grenades_count        = 1;     // [27] 手雷剩余数量 (0..99, 默认 1)

    // [控件 28..32] 5 大资源满载容量覆盖 (0 = 自动读取基础容量+护甲加成)
    int32_t stims_max_override     = 0;    // [28] 针剂满载数量覆盖 (0..32, 默认 0)
    int32_t grenades_max_override  = 0;    // [29] 手雷满载数量覆盖 (0..99, 默认 0)
    int32_t primary_max_override   = 0;    // [30] 主武器满载容量覆盖 (0..1000, 默认 0)
    int32_t secondary_max_override = 0;    // [31] 副武器满载容量覆盖 (0..1000, 默认 0)
    int32_t support_max_override   = 0;    // [32] 支援武器满载容量覆盖 (0..1000, 默认 0)

    // 同步辅助派生字段
    float   sustain_delay_sec     = 0.0f;  // 由 stable_delay_choice 映射: {0.0f, 0.5f, 1.0f, 2.0f}
    float   custom_ratio_pct      = 50.0f; // 兼容旧读取器默认百分比
    bool    sound_enabled         = true;
    bool    toast_enabled         = true;
    bool    test_trigger          = false; // 自复位测试开关：06 智能补给自检提示（挂载于 00 页）
};

// ----------------------------------------------------------------------------
// 7. 长按 T 键 1.5s 本地敌人标签扫描配置 (`qscan` -> 注册于 "05 队友 · 小队状态栏" 页)
// ----------------------------------------------------------------------------
struct QScanSettings {
    bool    enabled         = true;  // 长按T1.5秒本地敌人标签 / Hold T 1.5s: labels (enemy_scan)
    bool    auto_scan       = false; // 自动扫描 / Auto scan (enemy_scan_auto)
    float   auto_interval_s = 10.0f; // 自动扫描间隔 5..30s, 默认 10 (enemy_scan_auto_interval)
    int32_t max_targets     = 15;    // 最多标记敌人数量 5..50, 默认 15 (enemy_scan_limit)
    int32_t display_mode    = 4;     // 标记显示模式: 1=仅箭头, 2=仅名字, 3=仅血量, 4=全部 (默认 4)
    bool    heavy_detail    = false; // 重甲独立显示 (已知重甲=名字+HP条，其他=仅箭头)
    bool    heavy_only      = false; // 仅扫描附近重甲
    float   range_m         = 75.0f; // 敌人扫描半径 50..100m, step 5, 默认 75 (enemy_scan_range)
    float   hold_trigger_s  = 1.5f;  // 物理 T 键持续按住触发秒数 (原版固定 1.5s)
    bool    test_overlay    = false; // 自复位测试开关：演示 QScan 敌人标签与音效
};

// ----------------------------------------------------------------------------
// 全局统一 POD 配置总表
// ----------------------------------------------------------------------------
struct Settings {
    MasterSettings      master{};
    SquadHudSettings    squad{};
    KillHudSettings     kill{};
    ProximitySettings   proximity{};
    EagleRearmSettings  eagle{};
    EmptyWeaponSettings empty{};
    AutoSupplySettings  supply{};
    QScanSettings       qscan{};
};

static_assert(std::is_trivially_copyable_v<Settings>, "Settings 必须为 Trivially Copyable POD 以支持无锁快照与热重载！");
static_assert(std::is_standard_layout_v<Settings>, "Settings 必须满足标准内存布局！");

using IcefeatherSettings = Settings;

namespace config {

// 获取绑定至原生 ESC 菜单的全局配置只读引用（纯只读、零写入；D3D12 Present 线程必须调用 ReadPresentSettingsSnapshot()）
[[nodiscard]] const Settings& Get() noexcept;
[[nodiscard]] Settings&       GetMutable() noexcept;
[[nodiscard]] inline Settings& Mutable() noexcept { return GetMutable(); }

// [逻辑线程专用] 将已完成派生同步的配置通过原子 SeqLock 无锁发布给 D3D12 Present 线程（零堆分配）
void PublishPresentSettings(const Settings& s) noexcept;

// [D3D12 Present / 逻辑线程通用] 无锁读取 Present 快照单调递增版本号（每次 PublishPresentSettings 递增）
[[nodiscard]] std::uint64_t GetPresentSettingsRevision() noexcept;

// [D3D12 Present 线程专用] 无锁读取最新不可变配置快照副本（零写入、零 C++ 数据竞争、零堆分配）
[[nodiscard]] Settings ReadPresentSettingsSnapshot() noexcept;

// 同步百分比滑条 (*_pct)、档位枚举与 `00` 页子模块总开关的派生字段，并裁剪越界值
void Sanitize(Settings& s) noexcept;
void SyncDerivedFields(Settings& s) noexcept;

// 重置内存配置为极简透明版默认值（双 HUD 背景透明度严格归 0.0f）
void ResetToDefaults(Settings& s) noexcept;

// 从相对路径 `mods/config/icefeather_hud_minimal.ini` 安全加载配置
bool LoadFromIni(Settings& s, const wchar_t* rel_path = kDefaultIniPathW) noexcept;

// 将当前配置原子写入 `mods/config/icefeather_hud_minimal.ini`
bool SaveToIni(const Settings& s, const wchar_t* rel_path = kDefaultIniPathW) noexcept;

// 向宿主注册全部 8 个独立中文菜单页共 156 项控件，返回成功注册的总条目数
size_t RegisterAllSettings(const HostPluginApiV1* host, Settings& bound_settings) noexcept;

// 将内存中的最新配置同步回宿主 ESC 设置缓存（供热重载恢复与一键重置使用）
void SyncSettingsToHost(const HostPluginApiV1* host, const Settings& s) noexcept;

// 查询最近一次 RegisterAllSettings 注册统计
[[nodiscard]] size_t GetLastRegisteredVisibleCount() noexcept;
[[nodiscard]] size_t GetLastRegisteredHiddenCount() noexcept;

// 卸载插件前注销扩展实例并保存最新配置到 INI
void UnregisterAndSaveOnUnload(const Settings& current_settings) noexcept;

// 轮询检测 bound_ptr 配置是否在游戏内被玩家修改；同步派生字段并防抖自动写入 INI
void TickAutoSaveIfDirty(double dt_sec, Settings& current_settings) noexcept;
void TickAutoSaveIfDirty(double dt_sec, const Settings& current_settings) noexcept;

// 快速判断是否存在任一开启的视觉叠加子模块（结合 00 页模块开关与各页子开关）
// 注：极简透明版默认 bg_opacity_pct == 0% 透明无背景，绝不可检查 bg_opacity_pct！
[[nodiscard]] constexpr bool IsSquadModuleActive(const Settings& s) noexcept {
    return s.master.enabled && s.master.mod_squad && s.squad.enabled &&
           (s.squad.scale_pct > 0.5f) && (s.squad.font_opacity_pct > 0.5f);
}

[[nodiscard]] constexpr bool IsKillModuleActive(const Settings& s) noexcept {
    return s.master.enabled && s.master.mod_kill && s.kill.enabled;
}

[[nodiscard]] constexpr bool IsProximityModuleActive(const Settings& s) noexcept {
    return s.master.enabled && s.master.mod_proximity && s.proximity.enabled &&
           (s.proximity.sound_enabled || s.proximity.show_offscreen_arrows || s.proximity.show_urgent_banner);
}

[[nodiscard]] constexpr bool IsEagleModuleActive(const Settings& s) noexcept {
    return s.master.enabled && s.master.mod_eagle && s.eagle.enabled;
}

[[nodiscard]] constexpr bool IsEmptyModuleActive(const Settings& s) noexcept {
    return s.master.enabled && s.master.mod_empty &&
           (s.empty.enabled || s.empty.show_teammate_empty);
}

[[nodiscard]] constexpr bool IsSupplyModuleActive(const Settings& s) noexcept {
    return s.master.enabled && s.master.mod_supply && s.supply.enabled;
}

[[nodiscard]] constexpr bool HasAnyVisualModuleEnabled(const Settings& s) noexcept {
    if (!s.master.enabled) return false;
    return IsSquadModuleActive(s) ||
           (s.master.mod_squad && s.qscan.enabled) ||
           IsKillModuleActive(s) ||
           (IsEmptyModuleActive(s) && (s.empty.screen_marker_enabled || s.empty.minimap_enabled)) ||
           (s.master.mod_empty && s.empty.show_all_own_gear && s.empty.screen_marker_enabled);
}

} // namespace config
} // namespace icefeather

#endif // ICEFEATHER_CONFIG_SETTINGS_HPP_
