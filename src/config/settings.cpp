// ============================================================================
// 冰羽绫纱整合包 无背景极简透明版 (C++20 原生极速 Build b26568081)
// 文件: src/config/settings.cpp
// 职责:
//   1. 通过抽象 HostPluginApiV1 接口注册 8 个独立中文菜单页（共 156 项）：
//      - "00 冰羽绫纱整合包"          (13 行: 总开关 + 6子模块开关 + 语言 + 舰桥隐藏 + 音频 + 2自检开关 + 重置按钮)
//      - "01 声音 · 距离报警 1/2"     (26 行: 开关/普通距离/Boss距离/音量模式/音量% + enemy_01..20 + 试听警报)
//      - "01 声音 · 距离报警 2/2"     (17 行: Boss独立音效开关 + enemy_21..35 + 试听Boss警报)
//      - "02 击杀 · 实时统计"         (19 行: 击杀统计与重甲10杀播报 + 2测试开关；背景默认 0% 全透明)
//      - "03 飞鹰 · 自动补给"         (15 行: 原版 settings_eagle 全部 14 项 + 飞鹰自检开关)
//      - "04 地图 · 空弹雷达"         ( 8 行: 自己空弹/队友空弹/Tab小地图红标/小地图50m距离/屏幕3D标记/本人全部装备/最大距离 + 空弹演示开关)
//      - "05 队友 · 小队状态栏"       (26 行: 极简透明小队状态栏 + 背景/前景独立透明度 + QScan 8项 + 四人演示与自检)
//      - "06 补给 · 智能补给包"       (32 行: 原版 settings_supply 全部 32 项)
//   2. 彻底废除 HOST_META_FLAG_HIDDEN 隐藏截断与单一英文 plugin_id 页面：
//      每页 mod_id UTF-8 长度严格 < 60 字节，单页总行数严格 <= 32 行。
//   3. 128KB 零堆分配 INI 原子读写持久化 + 百分比派生字段自动同步。
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "config/settings.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace icefeather::config {

namespace {

enum class ValueKind : uint8_t {
    Bool  = 0,
    Int   = 1,
    Float = 2,
};

// 单项配置元数据描述符
struct SettingEntrySpec {
    const char*           menu_mod_id;   // 宿主菜单左侧栏中文分类名（nullptr 表示仅 INI 内部微调项）
    const char*           section;       // INI 段落名（如 "master", "squad", "supply"）
    const char*           ini_key;       // INI 键名
    const char*           host_key;      // HostPluginApiV1 全局唯一键名 (< 96 字节)
    const char*           label_zh;      // 菜单显示标签 (< 128 字节)
    const char*           group_zh;      // HostSettingMetaV1 分组标题
    const char*           desc_zh;       // 详细悬停说明
    const char*           unit_zh;       // 单位后缀（如 "%", "m", "ms", "s"）
    ValueKind             kind;          // 字段基础类型
    HostSettingWidget     widget;        // 扩展宿主控件提示
    size_t                byte_offset;   // 在 Settings POD 中的标准字节偏移
    bool                  def_bool;
    int32_t               def_int;
    int32_t               min_int;
    int32_t               max_int;
    float                 def_float;
    float                 min_float;
    float                 max_float;
    float                 step_float;
    int32_t               decimals;
    const char* const*    choices;       // 可选枚举下拉标签表（<= HOST_SETTING_MAX_CHOICES = 16）
    uint32_t              choice_count;
};

// ----------------------------------------------------------------------------
// 枚举选项静态文本表（每项严格 < HOST_SETTING_MAX_CHOICE_LEN = 32 字节 UTF-8）
// ----------------------------------------------------------------------------
constexpr const char* kChoicesLanguage[] = {
    "0 · 简体中文",
    "1 · English",
};

constexpr const char* kChoicesVolumeMode[] = {
    "0 · 关闭控制",
    "1 · 仅淡出控制",
    "2 · 全程控制",
};

constexpr const char* kChoicesHideKey[] = {
    "0 · F12",
    "1 · F6",
    "2 · F7",
    "3 · F8",
    "4 · F9",
    "5 · F10",
    "6 · F11",
    "7 · 无",
};

constexpr const char* kChoicesQScanDisplay[] = {
    "1 · 仅箭头",
    "2 · 仅名字",
    "3 · 仅血量",
    "4 · 全部显示",
};

constexpr const char* kChoicesSupplyPreset[] = {
    "1 · 低于 1/2",
    "2 · 低于 1/3",
    "3 · 低于 1/4",
    "4 · 逐项自定义",
};

constexpr const char* kChoicesSupplyCombine[] = {
    "1 · 全部满足",
    "2 · 任意满足",
    "3 · 至少 N 项",
};

constexpr const char* kChoicesSupplyActMode[] = {
    "0 · 仅提示",
    "1 · 按 5 键触发",
    "2 · 安全接口",
};

constexpr const char* kChoicesSupplyDelay[] = {
    "1 · 0.0 秒",
    "2 · 0.5 秒",
    "3 · 1.0 秒",
    "4 · 2.0 秒",
};

constexpr const char* kChoicesSupplyReadPolicy[] = {
    "1 · 忽略空槽",
    "2 · 严格阻止",
    "3 · 忽略不可读",
};

constexpr const char* kChoicesSupplyAmmoBasis[] = {
    "1 · 备用弹匣",
    "2 · 携带总发数",
    "3 · 当前弹匣",
};

constexpr const char* kChoicesSupplyItemMode[] = {
    "1 · 跟随方案",
    "2 · 不参与 (关)",
    "3 · 自定比例 %",
    "4 · 自定数量",
};

// 便捷构造宏
#define IF_BOOL_ENTRY(mod_page, sec, ikey, skey, lbl, grp, desc, field, defv) \
    SettingEntrySpec{ \
        mod_page, sec, ikey, skey, lbl, grp, desc, "", \
        ValueKind::Bool, HOST_WIDGET_TOGGLE, offsetof(Settings, field), \
        defv, 0, 0, 0, 0.0f, 0.0f, 0.0f, 1.0f, 0, nullptr, 0u \
    }

#define IF_INT_ENTRY(mod_page, sec, ikey, skey, lbl, grp, desc, unit, field, defv, minv, maxv, stepv) \
    SettingEntrySpec{ \
        mod_page, sec, ikey, skey, lbl, grp, desc, unit, \
        ValueKind::Int, HOST_WIDGET_SLIDER, offsetof(Settings, field), \
        false, defv, minv, maxv, 0.0f, 0.0f, 0.0f, static_cast<float>(stepv), 0, nullptr, 0u \
    }

#define IF_ENUM_ENTRY(mod_page, sec, ikey, skey, lbl, grp, desc, field, defv, minv, maxv, arr) \
    SettingEntrySpec{ \
        mod_page, sec, ikey, skey, lbl, grp, desc, "", \
        ValueKind::Int, HOST_WIDGET_STEPPER, offsetof(Settings, field), \
        false, defv, minv, maxv, 0.0f, 0.0f, 0.0f, 1.0f, 0, \
        arr, static_cast<uint32_t>(sizeof(arr) / sizeof((arr)[0])) \
    }

#define IF_FLOAT_ENTRY(mod_page, sec, ikey, skey, lbl, grp, desc, unit, field, defv, minv, maxv, stepv, dec) \
    SettingEntrySpec{ \
        mod_page, sec, ikey, skey, lbl, grp, desc, unit, \
        ValueKind::Float, HOST_WIDGET_SLIDER, offsetof(Settings, field), \
        false, 0, 0, 0, defv, minv, maxv, stepv, dec, nullptr, 0u \
    }

// 系统维护按钮键名
constexpr const char* kResetButtonHostKey = "icefeather.master.reset_defaults";

// ----------------------------------------------------------------------------
// 全量配置元数据总表（严格对齐 8 个中文菜单页，单页均 <= 32 行！）
// ----------------------------------------------------------------------------
const SettingEntrySpec* GetSpecTable(size_t& out_count) noexcept {
    static const SettingEntrySpec kSpecs[] = {
        // ====================================================================
        // [页面 00] "00 冰羽绫纱整合包" (12 项设置 + 1 个重置按钮 = 13 行 <= 32)
        // ====================================================================
        IF_BOOL_ENTRY(kMenuMod_00_Suite, "master", "enabled", "icefeather.master.enabled",
            "启用冰羽绫纱整合包 / Master Enable", "00 总控",
            "全局总开关。关闭后停止所有子模块绘制与自动化逻辑。",
            master.enabled, true),
        IF_BOOL_ENTRY(kMenuMod_00_Suite, "master", "mod_proximity", "icefeather.master.mod_proximity",
            "01 声音 · 距离报警 / Alerts", "00 子模块开关",
            "启用或关闭 01 大型敌人靠近声音报警模块。",
            master.mod_proximity, true),
        IF_BOOL_ENTRY(kMenuMod_00_Suite, "master", "mod_kill", "icefeather.master.mod_kill",
            "02 击杀 · 实时统计 / Kills", "00 子模块开关",
            "启用或关闭 02 实时击杀统计、敌种明细与结算双 MVP 面板。",
            master.mod_kill, true),
        IF_BOOL_ENTRY(kMenuMod_00_Suite, "master", "mod_eagle", "icefeather.master.mod_eagle",
            "03 飞鹰 · 自动补给 / Eagle", "00 子模块开关",
            "启用或关闭 03 飞鹰战备冷静期自动返航重装模块。",
            master.mod_eagle, true),
        IF_BOOL_ENTRY(kMenuMod_00_Suite, "master", "mod_empty", "icefeather.master.mod_empty",
            "04 地图 · 空弹雷达 / Radar", "00 子模块开关",
            "启用或关闭 04 地面空弹药支援武器与耗尽背包标记模块。",
            master.mod_empty, true),
        IF_BOOL_ENTRY(kMenuMod_00_Suite, "master", "mod_squad", "icefeather.master.mod_squad",
            "05 队友 · 小队状态栏 / Squad", "00 子模块开关",
            "启用或关闭 05 左下角无背景极简透明小队状态栏与长按 T 键 QScan 标签。",
            master.mod_squad, true),
        IF_BOOL_ENTRY(kMenuMod_00_Suite, "master", "mod_supply", "icefeather.master.mod_supply",
            "06 补给 · 智能补给包 / Supply", "00 子模块开关",
            "启用或关闭 06 背负 B-1 补给背包时的智能自动补给模块。",
            master.mod_supply, true),
        IF_ENUM_ENTRY(kMenuMod_00_Suite, "master", "hud_language", "icefeather.master.hud_language",
            "HUD 界面语言 (0=中文 1=English)", "00 显示与音频",
            "切换游戏内 HUD 面板（击杀表/小队栏/敌人标签）显示语言：0=中文，1=English。",
            master.hud_language, 0, 0, 1, kChoicesLanguage),
        IF_BOOL_ENTRY(kMenuMod_00_Suite, "master", "hide_in_bridge", "icefeather.master.hide_in_bridge",
            "舰桥自动隐藏战斗 HUD / Hide on Bridge", "00 显示与音频",
            "处于超级驱逐舰舰桥且未开启四人演示时自动隐藏 HUD（0.000ms 空闲跳过）。",
            master.hide_in_bridge, true),
        IF_BOOL_ENTRY(kMenuMod_00_Suite, "master", "audio_enabled", "icefeather.master.audio_enabled",
            "全局战术提示音总开关 / Master Audio", "00 显示与音频",
            "统一控制靠近报警音、重甲10杀提示音与本地战备就绪音效。",
            master.audio_enabled, true),
        IF_BOOL_ENTRY(kMenuMod_00_Suite, "master", "test_all_modules", "icefeather.master.test_all_modules",
            "[测试] 一键检测全部功能 / Test All Modules", "00 功能自检",
            "一键自检全部 6 大子模块可视化演示与核心提示音（触发后自动复位）。",
            master.test_all_modules, false),
        IF_BOOL_ENTRY(kMenuMod_00_Suite, "supply", "test_trigger", "icefeather.supply.test_trigger",
            "[测试] 06 智能补给自检提示 / Test Auto Supply", "00 功能自检",
            "触发 06 智能补给背包实时状态自检与提示吐司（不消耗真实补给格，触发后自动复位）。",
            supply.test_trigger, false),

        // ====================================================================
        // [页面 01A] "01 声音 · 距离报警 1/2" (5 项基础 + enemy_01..20 + 1 项试听 = 26 行 <= 32)
        // ====================================================================
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity", "sound_enabled", "icefeather.proximity.sound_enabled",
            "启用大型敌人靠近警报音 / Enable Alert", "01 警报核心",
            "当下方开启的白名单大型敌人进入警戒半径时播放原生警报音效。",
            proximity.sound_enabled, true),
        IF_FLOAT_ENTRY(kMenuMod_01_ProxA, "proximity", "alert_distance_m", "icefeather.proximity.alert_distance_m",
            "普通重甲报警距离 (20/30/40m)", "01 警报核心",
            "普通大型重甲单位触发靠近警报的距离阈值（原版档位 20 / 30 / 40 米，默认 20 米）。", "m",
            proximity.alert_distance_m, 20.0f, 20.0f, 40.0f, 10.0f, 0),
        IF_FLOAT_ENTRY(kMenuMod_01_ProxA, "proximity", "boss_distance_m", "icefeather.proximity.boss_distance_m",
            "Boss 级单位报警距离 (60/80/100m)", "01 警报核心",
            "霸王虫、利维坦、移动工厂等巨型 Boss 单位报警距离（原版档位 60 / 80 / 100 米，默认 60 米）。", "m",
            proximity.boss_distance_m, 60.0f, 60.0f, 100.0f, 20.0f, 0),
        IF_ENUM_ENTRY(kMenuMod_01_ProxA, "proximity", "volume_mode", "icefeather.proximity.volume_mode",
            "音量控制模式 (0=关 1=淡出 2=全程)", "01 警报核心",
            "原版默认 0（完全不改动游戏自身音量总线）；1=仅淡出控制；2=全程按下方百分比缩放。",
            proximity.volume_mode, 0, 0, 2, kChoicesVolumeMode),
        IF_INT_ENTRY(kMenuMod_01_ProxA, "proximity", "alarm_volume_pct", "icefeather.proximity.alarm_volume_pct",
            "警报音量百分比 (%) / Alarm Volume", "01 警报核心",
            "靠近警报播放音量百分比（1% ~ 100%，原版默认 6%）。", "%",
            proximity.alarm_volume_pct, 6, 1, 100, 1),

        // enemy_01 .. enemy_20 (严格对应 00_suite_header.lua L452..L491)
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_01", "icefeather.proximity.enemy_01",
            "虫族 · 吐酸泰坦 / Bile Titan", "01 敌人开关 1/2", "吐酸泰坦靠近声音报警开关。",
            proximity.enemy_enabled[0], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_02", "icefeather.proximity.enemy_02",
            "虫族 · 孢裂吐酸泰坦 / Spore Bile Titan", "01 敌人开关 1/2", "孢裂吐酸泰坦靠近声音报警开关。",
            proximity.enemy_enabled[1], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_03", "icefeather.proximity.enemy_03",
            "虫族 · 霸王虫 / Hivelord", "01 敌人开关 1/2", "霸王虫靠近声音报警开关。",
            proximity.enemy_enabled[2], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_04", "icefeather.proximity.enemy_04",
            "虫族 · 强袭虫 / Charger", "01 敌人开关 1/2", "普通强袭虫靠近声音报警开关。",
            proximity.enemy_enabled[3], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_05", "icefeather.proximity.enemy_05",
            "虫族 · 巨兽级强袭虫 / Charger Behemoth", "01 敌人开关 1/2", "巨兽级强袭虫靠近声音报警开关。",
            proximity.enemy_enabled[4], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_06", "icefeather.proximity.enemy_06",
            "虫族 · 巨兽级强袭虫 MK2 / Behemoth MK2", "01 敌人开关 1/2", "巨兽级强袭虫 MK2 靠近声音报警开关。",
            proximity.enemy_enabled[5], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_07", "icefeather.proximity.enemy_07",
            "虫族 · 爆裂强袭虫 / Rupture Charger", "01 敌人开关 1/2", "爆裂强袭虫靠近声音报警开关。",
            proximity.enemy_enabled[6], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_08", "icefeather.proximity.enemy_08",
            "虫族 · 孢子强袭虫 / Spore Charger", "01 敌人开关 1/2", "孢子强袭虫靠近声音报警开关。",
            proximity.enemy_enabled[7], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_09", "icefeather.proximity.enemy_09",
            "虫族 · 穿刺虫 / Impaler", "01 敌人开关 1/2", "穿刺虫靠近声音报警开关。",
            proximity.enemy_enabled[8], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_10", "icefeather.proximity.enemy_10",
            "虫族 · 阿尔法指挥官 / Alpha Commander", "01 敌人开关 1/2", "阿尔法指挥官靠近声音报警开关。",
            proximity.enemy_enabled[9], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_11", "icefeather.proximity.enemy_11",
            "虫族 · 虫族指挥官 / Brood Commander", "01 敌人开关 1/2", "虫族指挥官靠近声音报警开关。",
            proximity.enemy_enabled[10], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_12", "icefeather.proximity.enemy_12",
            "虫族 · 追踪虫 / Stalker", "01 敌人开关 1/2", "隐身追踪虫靠近声音报警开关。",
            proximity.enemy_enabled[11], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_13", "icefeather.proximity.enemy_13",
            "光能族 · 猎杀器 / Harvester", "01 敌人开关 1/2", "光能族三脚猎杀器靠近声音报警开关。",
            proximity.enemy_enabled[12], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_14", "icefeather.proximity.enemy_14",
            "光能族 · 猎杀器 MK2 / Harvester MK2", "01 敌人开关 1/2", "光能族猎杀器 MK2 靠近声音报警开关。",
            proximity.enemy_enabled[13], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_15", "icefeather.proximity.enemy_15",
            "光能族 · 利维坦 (Boss) / Leviathan", "01 敌人开关 1/2", "光能族利维坦（Boss 级，适用 Boss 距离档与 Boss 音效）靠近声音报警开关。",
            proximity.enemy_enabled[14], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_16", "icefeather.proximity.enemy_16",
            "机器人 · 移动工厂 / Factory Strider", "01 敌人开关 1/2", "机器人移动工厂靠近声音报警开关。",
            proximity.enemy_enabled[15], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_17", "icefeather.proximity.enemy_17",
            "机器人 · 干扰移动工厂 / Jammer Strider", "01 敌人开关 1/2", "干扰型移动工厂靠近声音报警开关。",
            proximity.enemy_enabled[16], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_18", "icefeather.proximity.enemy_18",
            "机器人 · 噪轰引擎 / Vox Engine", "01 敌人开关 1/2", "噪轰引擎靠近声音报警开关。",
            proximity.enemy_enabled[17], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_19", "icefeather.proximity.enemy_19",
            "机器人 · 巨型抹煞者 / Hulk", "01 敌人开关 1/2", "标准巨型者靠近声音报警开关。",
            proximity.enemy_enabled[18], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity_enemies", "enemy_20", "icefeather.proximity.enemy_20",
            "机器人 · 巨型炙炎者 / Hulk Scorcher", "01 敌人开关 1/2", "喷火巨型炙炎者靠近声音报警开关。",
            proximity.enemy_enabled[19], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxA, "proximity", "test_alarm", "icefeather.proximity.test_alarm",
            "[测试] 试听重型接近警报音 / Test Alarm Sound", "01 声音试听测试",
            "立即试听 2.5 秒普通重型敌人靠近警报音（菜单与舰桥均可试听，触发后自动复位）。",
            proximity.test_alarm, false),

        // ====================================================================
        // [页面 01B] "01 声音 · 距离报警 2/2" (1 项 Boss 开关 + enemy_21..35 + 1 项试听 = 17 行 <= 32)
        // ====================================================================
        IF_BOOL_ENTRY(kMenuMod_01_ProxB, "proximity", "boss_sound_enabled", "icefeather.proximity.boss_sound_enabled",
            "启用 Boss 级独立警报音 / Boss Alert", "01 Boss 警报",
            "为霸王虫、利维坦、移动工厂等超巨型单位启用独立远距警报音。",
            proximity.boss_sound_enabled, true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxB, "proximity_enemies", "enemy_21", "icefeather.proximity.enemy_21",
            "机器人 · 巨型烈焰轰炸者 / Hulk Firebomber", "01 敌人开关 2/2", "巨型烈焰轰炸者靠近声音报警开关。",
            proximity.enemy_enabled[20], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxB, "proximity_enemies", "enemy_22", "icefeather.proximity.enemy_22",
            "机器人 · 巨型碾压者 / Hulk Bruiser", "01 敌人开关 2/2", "巨型碾压者靠近声音报警开关。",
            proximity.enemy_enabled[21], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxB, "proximity_enemies", "enemy_23", "icefeather.proximity.enemy_23",
            "机器人 · 巨型抹煞者重炮 / Hulk Obliterator", "01 敌人开关 2/2", "巨型抹煞者靠近声音报警开关。",
            proximity.enemy_enabled[22], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxB, "proximity_enemies", "enemy_24", "icefeather.proximity.enemy_24",
            "机器人 · 喷气旅巨型碾压者 / Jet Hulk Bruiser", "01 敌人开关 2/2", "喷气旅巨型碾压者靠近声音报警开关。",
            proximity.enemy_enabled[23], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxB, "proximity_enemies", "enemy_25", "icefeather.proximity.enemy_25",
            "机器人 · 喷气旅巨型炙炎者 / Jet Hulk Scorcher", "01 敌人开关 2/2", "喷气旅巨型炙炎者靠近声音报警开关。",
            proximity.enemy_enabled[24], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxB, "proximity_enemies", "enemy_26", "icefeather.proximity.enemy_26",
            "机器人 · 湮灭坦克 / Annihilator Tank", "01 敌人开关 2/2", "湮灭坦克靠近声音报警开关。",
            proximity.enemy_enabled[25], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxB, "proximity_enemies", "enemy_27", "icefeather.proximity.enemy_27",
            "机器人 · 湮灭坦克 MK2 / Annihilator MK2", "01 敌人开关 2/2", "湮灭坦克 MK2 靠近声音报警开关。",
            proximity.enemy_enabled[26], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxB, "proximity_enemies", "enemy_28", "icefeather.proximity.enemy_28",
            "机器人 · 碎裂坦克 / Shredder Tank", "01 敌人开关 2/2", "防空碎裂坦克靠近声音报警开关。",
            proximity.enemy_enabled[27], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxB, "proximity_enemies", "enemy_29", "icefeather.proximity.enemy_29",
            "机器人 · 铁幕坦克 / Barrager Tank", "01 敌人开关 2/2", "火箭铁幕坦克靠近声音报警开关。",
            proximity.enemy_enabled[28], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxB, "proximity_enemies", "enemy_30", "icefeather.proximity.enemy_30",
            "机器人 · 铁幕弹道导弹坦克 / Ballistic Tank", "01 敌人开关 2/2", "铁幕弹道导弹坦克靠近声音报警开关。",
            proximity.enemy_enabled[29], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxB, "proximity_enemies", "enemy_31", "icefeather.proximity.enemy_31",
            "机器人 · 炮塔 / Cannon Turret", "01 敌人开关 2/2", "重型激光炮塔靠近声音报警开关。",
            proximity.enemy_enabled[30], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxB, "proximity_enemies", "enemy_32", "icefeather.proximity.enemy_32",
            "机器人 · 炮塔 MK2 / Cannon Turret MK2", "01 敌人开关 2/2", "重型炮塔 MK2 靠近声音报警开关。",
            proximity.enemy_enabled[31], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxB, "proximity_enemies", "enemy_33", "icefeather.proximity.enemy_33",
            "机器人 · 炮舰 / Gunship", "01 敌人开关 2/2", "空中巡逻炮舰靠近声音报警开关。",
            proximity.enemy_enabled[32], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxB, "proximity_enemies", "enemy_34", "icefeather.proximity.enemy_34",
            "机器人 · 战争纵步者 / War Strider", "01 敌人开关 2/2", "战争纵步者靠近声音报警开关。",
            proximity.enemy_enabled[33], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxB, "proximity_enemies", "enemy_35", "icefeather.proximity.enemy_35",
            "待确认 · 未确认大型单位 / Unconfirmed Unit", "01 敌人开关 2/2", "未确认大型精英单位靠近声音报警开关。",
            proximity.enemy_enabled[34], true),
        IF_BOOL_ENTRY(kMenuMod_01_ProxB, "proximity", "test_boss_alarm", "icefeather.proximity.test_boss_alarm",
            "[测试] 试听巨型 Boss 警报音 / Test Boss Sound", "01 声音试听测试",
            "立即试听 2.5 秒巨型 Boss 专属警报音（菜单与舰桥均可试听，触发后自动复位）。",
            proximity.test_boss_alarm, false),

        // ====================================================================
        // [页面 02] "02 击杀 · 实时统计" (19 行 <= 32，无背景极简透明版)
        // ====================================================================
        IF_BOOL_ENTRY(kMenuMod_02_Kill, "kill", "enabled", "icefeather.kill.enabled",
            "显示 HUD / Show HUD", "02 实时击杀",
            "显示实时击杀统计面板与任务结束 10 秒 MVP 高光统计对比。",
            kill.enabled, true),
        IF_FLOAT_ENTRY(kMenuMod_02_Kill, "kill", "scale_pct", "icefeather.kill.scale_pct",
            "界面缩放 (%) / UI Scale", "02 布局位置",
            "调整击杀统计面板整体大小（80% ~ 150%，默认 100%）。", "%",
            kill.scale_pct, 100.0f, 80.0f, 150.0f, 10.0f, 0),
        IF_FLOAT_ENTRY(kMenuMod_02_Kill, "kill", "pos_x_pct", "icefeather.kill.pos_x_pct",
            "水平位置 (%) / Position X", "02 布局位置",
            "调整面板距离屏幕左边缘的百分比位置（0% ~ 100%，默认 20%）。", "%",
            kill.pos_x_pct, 20.0f, 0.0f, 100.0f, 1.0f, 0),
        IF_FLOAT_ENTRY(kMenuMod_02_Kill, "kill", "pos_y_pct", "icefeather.kill.pos_y_pct",
            "垂直位置 (%) / Position Y", "02 布局位置",
            "调整面板距离屏幕上边缘的百分比位置（0% ~ 100%，默认 4%）。", "%",
            kill.pos_y_pct, 4.0f, 0.0f, 100.0f, 1.0f, 0),
        IF_ENUM_ENTRY(kMenuMod_02_Kill, "kill", "hide_key", "icefeather.kill.hide_key",
            "隐藏快捷键 (0=F12 1..6=F6..F11 7=无)", "02 布局位置",
            "在战斗中一键折叠/展开击杀统计面板的热键：0=F12, 1=F6 .. 6=F11, 7=禁用。",
            kill.hide_key, 0, 0, 7, kChoicesHideKey),
        IF_BOOL_ENTRY(kMenuMod_02_Kill, "kill", "show_team", "icefeather.kill.show_team",
            "显示全队统计 / Show squad stats", "02 统计行开关",
            "开启时展示 P1~P4 全队多列对比；关闭时仅展示本机单列数据。",
            kill.show_team, true),
        IF_BOOL_ENTRY(kMenuMod_02_Kill, "kill", "show_total_kills", "icefeather.kill.show_total_kills",
            "显示总击杀数 / Show total kills", "02 统计行开关",
            "显示每位潜兵本局累计总击杀数。",
            kill.show_total_kills, true),
        IF_BOOL_ENTRY(kMenuMod_02_Kill, "kill", "show_heavy_kills", "icefeather.kill.show_heavy_kills",
            "显示重甲击杀 / Show heavy kills", "02 统计行开关",
            "显示每位潜兵本局重甲/精英敌人击杀数。",
            kill.show_heavy_kills, true),
        IF_BOOL_ENTRY(kMenuMod_02_Kill, "kill", "show_friendly_kills", "icefeather.kill.show_friendly_kills",
            "显示友军误杀 / Show friendly fire", "02 统计行开关",
            "显示每位潜兵本局友军误伤击杀次数。",
            kill.show_friendly_kills, true),
        IF_BOOL_ENTRY(kMenuMod_02_Kill, "kill", "show_deaths", "icefeather.kill.show_deaths",
            "显示阵亡次数 / Show deaths", "02 统计行开关",
            "显示每位潜兵本局阵亡次数。",
            kill.show_deaths, true),
        IF_BOOL_ENTRY(kMenuMod_02_Kill, "kill", "show_heavy_breakdown", "icefeather.kill.show_heavy_breakdown",
            "显示敌人明细 / Show enemy breakdown", "02 统计行开关",
            "在分隔线下方按本局遭遇顺序实时展开各敌种击杀明细列表。",
            kill.show_heavy_breakdown, true),
        IF_BOOL_ENTRY(kMenuMod_02_Kill, "kill", "show_mvp", "icefeather.kill.show_mvp",
            "显示 MVP 标志 / Show MVP badges", "02 统计行开关",
            "任务结束时展示 10 秒金色总击杀 MVP / 黄色重甲 MVP（双冠合并为 BEST MVP）。",
            kill.show_mvp, true),
        IF_FLOAT_ENTRY(kMenuMod_02_Kill, "kill", "opacity_pct", "icefeather.kill.opacity_pct",
            "背景透明度 (%) / Background Opacity", "02 外观与播报",
            "击杀面板、重甲播报与MVP纯黑背景不透明度（0%=完全透明无背景，100%=纯黑不透明，默认 0%）。", "%",
            kill.opacity_pct, 0.0f, 0.0f, 100.0f, 5.0f, 0),
        IF_FLOAT_ENTRY(kMenuMod_02_Kill, "kill", "text_opacity_pct", "icefeather.kill.text_opacity_pct",
            "文字显示锐度 (%) / Text Clarity", "02 外观与播报",
            "调整统计文字不透明度与描边锐度（50% ~ 150%，默认 100%）。", "%",
            kill.text_opacity_pct, 100.0f, 50.0f, 150.0f, 5.0f, 0),
        IF_BOOL_ENTRY(kMenuMod_02_Kill, "kill", "heavy_notice_enabled", "icefeather.kill.heavy_notice_enabled",
            "启用重甲 10 杀里程碑播报 / Heavy 10-Kill", "02 外观与播报",
            "个人重甲击杀每满 10 的倍数时弹出专属里程碑播报。",
            kill.heavy_notice_enabled, true),
        IF_BOOL_ENTRY(kMenuMod_02_Kill, "kill", "heavy_notice_sound", "icefeather.kill.heavy_notice_sound",
            "启用重甲 10 杀提示音 / Milestone Sound", "02 外观与播报",
            "触发重甲 10 杀里程碑时播放专属庆祝音效。",
            kill.heavy_notice_sound, true),
        IF_FLOAT_ENTRY(kMenuMod_02_Kill, "kill", "heavy_notice_volume_pct", "icefeather.kill.heavy_notice_volume_pct",
            "重甲里程碑音量 (%) / Milestone Volume", "02 外观与播报",
            "重甲 10 杀庆祝音效音量百分比（0% ~ 100%，默认 65%）。", "%",
            kill.heavy_notice_volume_pct, 65.0f, 0.0f, 100.0f, 5.0f, 0),
        IF_BOOL_ENTRY(kMenuMod_02_Kill, "kill", "heavy_notice_test", "icefeather.kill.heavy_notice_test",
            "测试重甲播报 / TEST NOTICE", "02 外观与播报",
            "立即测试重甲 10 杀里程碑播报与庆祝提示音（触发后自动复位）。",
            kill.heavy_notice_test, false),
        IF_BOOL_ENTRY(kMenuMod_02_Kill, "kill", "test_mvp_and_breakdown", "icefeather.kill.test_mvp_and_breakdown",
            "[测试] 演示击杀明细与 MVP / Test Kill & MVP", "02 外观与播报",
            "立即演示实时击杀明细表与结算双 MVP 标志效果（触发后自动复位）。",
            kill.test_mvp_and_breakdown, false),

        // ====================================================================
        // [页面 03] "03 飞鹰 · 自动补给" (原版全部 14 行 + 1 项自检 = 15 行 <= 32)
        // ====================================================================
        IF_BOOL_ENTRY(kMenuMod_03_Eagle, "eagle", "enabled", "icefeather.eagle.enabled",
            "启用自动补给 / ENABLE", "03 飞鹰重装",
            "周围安全且携带的飞鹰已产生消耗并降至阈值时，自动输入 ↑↑←↑→ 呼叫飞鹰重装。",
            eagle.enabled, true),
        IF_FLOAT_ENTRY(kMenuMod_03_Eagle, "eagle", "safe_radius_m", "icefeather.eagle.safe_radius_m",
            "安全检测半径 (米) / Safe Radius", "03 安全门控",
            "检测本机周围活体敌人的安全半径（50 ~ 100 米，步进 5，默认 75 米）。", "m",
            eagle.safe_radius_m, 75.0f, 50.0f, 100.0f, 5.0f, 0),
        IF_INT_ENTRY(kMenuMod_03_Eagle, "eagle", "enemy_limit", "icefeather.eagle.enemy_limit",
            "周围敌人数上限 / Enemy Limit", "03 安全门控",
            "仅当安全半径内活体敌人数严格小于此阈值时才触发自动重装（10 ~ 50，默认 30）。", "",
            eagle.enemy_limit, 30, 10, 50, 5),
        IF_BOOL_ENTRY(kMenuMod_03_Eagle, "eagle", "multi_total_mode", "icefeather.eagle.multi_total_mode",
            "多飞鹰总次数模式 / TOTAL MODE", "03 次数阈值",
            "携带 >=2 款飞鹰时合并计算剩余总次数；关闭则要求携带的每款飞鹰各自降至对应阈值。",
            eagle.multi_total_mode, true),
        IF_INT_ENTRY(kMenuMod_03_Eagle, "eagle", "total_uses_threshold", "icefeather.eagle.total_uses_threshold",
            "多飞鹰总剩余次数阈值 (1..2)", "03 次数阈值",
            "多飞鹰总次数模式下，全部飞鹰剩余次数之和 <= 此值时触发重装（默认 2）。", "",
            eagle.total_uses_threshold, 2, 1, 2, 1),
        IF_INT_ENTRY(kMenuMod_03_Eagle, "eagle", "uses_airstrike", "icefeather.eagle.uses_airstrike",
            "飞鹰空袭 剩余阈值 / Airstrike (1..2)", "03 单项飞鹰阈值",
            "[18] 飞鹰空袭 剩余可用次数 <= 此值时可触发重装（默认 1）。", "",
            eagle.uses_airstrike, 1, 1, 2, 1),
        IF_INT_ENTRY(kMenuMod_03_Eagle, "eagle", "uses_strafing_run", "icefeather.eagle.uses_strafing_run",
            "飞鹰机枪扫射 剩余阈值 / Strafing (1..2)", "03 单项飞鹰阈值",
            "[30] 飞鹰机枪扫射 剩余可用次数 <= 此值时可触发重装（默认 2）。", "",
            eagle.uses_strafing_run, 2, 1, 2, 1),
        IF_INT_ENTRY(kMenuMod_03_Eagle, "eagle", "uses_bomb_500kg", "icefeather.eagle.uses_bomb_500kg",
            "飞鹰500千克炸弹 剩余阈值 / 500kg (1..2)", "03 单项飞鹰阈值",
            "[3] 飞鹰500千克炸弹 剩余可用次数 <= 此值时可触发重装（默认 1）。", "",
            eagle.uses_bomb_500kg, 1, 1, 2, 1),
        IF_INT_ENTRY(kMenuMod_03_Eagle, "eagle", "uses_cluster_bomb", "icefeather.eagle.uses_cluster_bomb",
            "飞鹰集束炸弹 剩余阈值 / Cluster (1..2)", "03 单项飞鹰阈值",
            "[65] 飞鹰集束炸弹 剩余可用次数 <= 此值时可触发重装（默认 2）。", "",
            eagle.uses_cluster_bomb, 2, 1, 2, 1),
        IF_INT_ENTRY(kMenuMod_03_Eagle, "eagle", "uses_rocket_pods", "icefeather.eagle.uses_rocket_pods",
            "飞鹰110mm火箭巢 剩余阈值 / Pods (1..2)", "03 单项飞鹰阈值",
            "[140] 飞鹰110毫米火箭巢 剩余可用次数 <= 此值时可触发重装（默认 1）。", "",
            eagle.uses_rocket_pods, 1, 1, 2, 1),
        IF_INT_ENTRY(kMenuMod_03_Eagle, "eagle", "uses_napalm", "icefeather.eagle.uses_napalm",
            "飞鹰凝固汽油弹 剩余阈值 / Napalm (1..2)", "03 单项飞鹰阈值",
            "[133] 飞鹰凝固汽油弹空袭 剩余可用次数 <= 此值时可触发重装（默认 1）。", "",
            eagle.uses_napalm, 1, 1, 2, 1),
        IF_INT_ENTRY(kMenuMod_03_Eagle, "eagle", "uses_smoke", "icefeather.eagle.uses_smoke",
            "飞鹰烟雾空袭 剩余阈值 / Smoke (1..2)", "03 单项飞鹰阈值",
            "[38] 飞鹰烟雾空袭 剩余可用次数 <= 此值时可触发重装（默认 1）。", "",
            eagle.uses_smoke, 1, 1, 2, 1),
        IF_INT_ENTRY(kMenuMod_03_Eagle, "eagle", "uses_gas", "icefeather.eagle.uses_gas",
            "飞鹰毒气空袭 剩余阈值 / Gas (1..2)", "03 单项飞鹰阈值",
            "[126] 飞鹰毒气空袭 剩余可用次数 <= 此值时可触发重装（默认 1）。", "",
            eagle.uses_gas, 1, 1, 2, 1),
        IF_INT_ENTRY(kMenuMod_03_Eagle, "eagle", "input_interval_ms", "icefeather.eagle.input_interval_ms",
            "按键输入间隔 (毫秒) / Input Interval", "03 输入时序",
            "自动按键之间的间隔毫秒数（0 ~ 250ms，支持 0ms 起精确控制，步进 5ms，默认 70ms）。", "ms",
            eagle.input_interval_ms, 70, 0, 250, 5),
        IF_BOOL_ENTRY(kMenuMod_03_Eagle, "eagle", "test_trigger", "icefeather.eagle.test_trigger",
            "[测试] 飞鹰重装状态与提示自检 / Test Eagle Rearm", "03 功能自检",
            "触发飞鹰自动补给实时状态摘要吐司与就绪音效自检（不模拟真实按键，触发后自动复位）。",
            eagle.test_trigger, false),

        // ====================================================================
        // [页面 04] "04 地图 · 空弹雷达" (8 行 <= 32)
        // ====================================================================
        IF_BOOL_ENTRY(kMenuMod_04_Empty, "empty", "enabled", "icefeather.empty.enabled",
            "自己的空弹药装备 / OWN EMPTY GEAR", "04 空弹雷达",
            "检测并标记本机遗落在地面上的支援武器与背包（可独立开启）。",
            empty.enabled, true),
        IF_BOOL_ENTRY(kMenuMod_04_Empty, "empty", "show_teammate_empty", "icefeather.empty.show_teammate_empty",
            "队友的空弹药装备 / TEAM EMPTY GEAR", "04 空弹雷达",
            "检测并标记队友遗落在地面上的耗尽支援装备（可独立开启，默认关闭）。",
            empty.show_teammate_empty, false),
        IF_BOOL_ENTRY(kMenuMod_04_Empty, "empty", "minimap_enabled", "icefeather.empty.minimap_enabled",
            "原版 Tab 小地图空弹红标 / Native Minimap Icon", "04 原版小地图",
            "打开原版 Tab 战术小地图时，在限定距离内绘制红色空弹支援武器与空背包图标。",
            empty.minimap_enabled, true),
        IF_FLOAT_ENTRY(kMenuMod_04_Empty, "empty", "minimap_max_distance_m", "icefeather.empty.minimap_max_distance_m",
            "Tab 小地图显示距离 (米) / Minimap Max Dist", "04 原版小地图",
            "仅在原版 Tab 小地图上显示距本机不超过此距离的空弹装备（10 ~ 150 米，步进 5 米，默认 50 米，防止全图常驻杂乱）。", "m",
            empty.minimap_max_distance_m, 50.0f, 10.0f, 150.0f, 5.0f, 0),
        IF_BOOL_ENTRY(kMenuMod_04_Empty, "empty", "screen_marker_enabled", "icefeather.empty.screen_marker_enabled",
            "屏幕 3D 空弹辅助标记 / Screen 3D Tag", "04 3D 辅助标记",
            "在地面掉落支援装备 3D 世界坐标处显示图标、名称与距离辅助标记。",
            empty.screen_marker_enabled, true),
        IF_BOOL_ENTRY(kMenuMod_04_Empty, "empty", "show_all_own_gear", "icefeather.empty.show_all_own_gear",
            "3D 标记显示本人全部支援武器与背包 / All Own Gear", "04 3D 辅助标记",
            "开启后 3D 屏幕标记同时显示本人掉落的有弹/可用支援武器与背包（空弹为红色，有弹/可用为高亮青金并带余量）。",
            empty.show_all_own_gear, true),
        IF_FLOAT_ENTRY(kMenuMod_04_Empty, "empty", "max_distance_m", "icefeather.empty.max_distance_m",
            "3D 标记最大距离 (米) / Max 3D Distance", "04 3D 辅助标记",
            "地面支援装备 3D 屏幕辅助标记的最大显示距离（15 ~ 150 米，默认 60 米）。", "m",
            empty.max_distance_m, 60.0f, 15.0f, 150.0f, 5.0f, 0),
        IF_BOOL_ENTRY(kMenuMod_04_Empty, "empty", "test_marker", "icefeather.empty.test_marker",
            "[测试] 演示空弹武器雷达标记 / Test Empty Radar", "04 空弹雷达",
            "在屏幕上临时演示空弹支援武器与背包的雷达标记样式（触发后自动复位）。",
            empty.test_marker, false),

        // ====================================================================
        // [页面 05] "05 队友 · 小队状态栏" (26 行 <= 32，无背景极简透明版)
        // ====================================================================
        IF_BOOL_ENTRY(kMenuMod_05_Squad, "squad", "enabled", "icefeather.squad.enabled",
            "启用自定义 HUD / Enable HUD", "05 小队状态栏",
            "启用左下角无背景极简透明小队状态栏（含 3 槽武器弹药/热量、全系列背包、血条、强化剂与战备）。",
            squad.enabled, true),
        IF_BOOL_ENTRY(kMenuMod_05_Squad, "qscan", "enabled", "icefeather.qscan.enabled",
            "长按T1.5秒本地敌人标签 / Hold T 1.5s", "05 QScan 敌人扫描",
            "按住物理 T 键满 1.5 秒触发周围敌人扫描，在屏幕内敌人头顶显示箭头/名字/血条。",
            qscan.enabled, true),
        IF_BOOL_ENTRY(kMenuMod_05_Squad, "qscan", "auto_scan", "icefeather.qscan.auto_scan",
            "自动周期扫描 / Auto scan", "05 QScan 敌人扫描",
            "无需手按 T 键，按设定间隔自动刷新周围敌人头顶标签（默认关闭）。",
            qscan.auto_scan, false),
        IF_FLOAT_ENTRY(kMenuMod_05_Squad, "qscan", "auto_interval_s", "icefeather.qscan.auto_interval_s",
            "自动扫描间隔 (秒) / Auto interval", "05 QScan 敌人扫描",
            "开启自动扫描时的刷新周期秒数（5 ~ 30 秒，默认 10 秒）。", "s",
            qscan.auto_interval_s, 10.0f, 5.0f, 30.0f, 1.0f, 0),
        IF_INT_ENTRY(kMenuMod_05_Squad, "qscan", "max_targets", "icefeather.qscan.max_targets",
            "最多标记敌人数量 / Max targets", "05 QScan 敌人扫描",
            "单次扫描最多锁定的敌人数量上限（5 ~ 50，默认 15，优先保留重甲单位）。", "",
            qscan.max_targets, 15, 5, 50, 1),
        IF_ENUM_ENTRY(kMenuMod_05_Squad, "qscan", "display_mode", "icefeather.qscan.display_mode",
            "标记显示 (1=箭头 2=名字 3=血量 4=全部)", "05 QScan 敌人扫描",
            "头顶标签元素组合：1=仅箭头，2=仅名字，3=仅血条，4=箭头+名字+血条（默认 4）。",
            qscan.display_mode, 4, 1, 4, kChoicesQScanDisplay),
        IF_BOOL_ENTRY(kMenuMod_05_Squad, "qscan", "heavy_detail", "icefeather.qscan.heavy_detail",
            "重甲独立显示 (重甲=名字+血条,其他=箭头)", "05 QScan 敌人扫描",
            "开启后已知重甲目标显示完整名字与血条，普通轻中甲杂兵仅显示简短小箭头。",
            qscan.heavy_detail, false),
        IF_BOOL_ENTRY(kMenuMod_05_Squad, "qscan", "heavy_only", "icefeather.qscan.heavy_only",
            "仅扫描附近重甲 / Heavy enemies only", "05 QScan 敌人扫描",
            "过滤所有普通杂兵，仅锁定并显示附近重甲/精英敌人标签。",
            qscan.heavy_only, false),
        IF_FLOAT_ENTRY(kMenuMod_05_Squad, "qscan", "range_m", "icefeather.qscan.range_m",
            "敌人扫描半径 (米) / Scan range", "05 QScan 敌人扫描",
            "长按 T 键或自动扫描的最大索敌半径（50 ~ 100 米，步进 5，默认 75 米）。", "m",
            qscan.range_m, 75.0f, 50.0f, 100.0f, 5.0f, 0),
        IF_BOOL_ENTRY(kMenuMod_05_Squad, "squad", "show_teammates", "icefeather.squad.show_teammates",
            "显示队友信息 / Show teammates", "05 队伍信息",
            "显示 P2~P4 在队队友的极简状态栏、生命补给与三槽武器背包状态。",
            squad.show_teammates, true),
        IF_BOOL_ENTRY(kMenuMod_05_Squad, "squad", "show_stratagems", "icefeather.squad.show_stratagems",
            "队友四战备与冷却 (按CTRL) / Stratagems", "05 队伍信息",
            "按住左 CTRL 展开战备面板时，在队友卡上方显示 4 战备高清彩标与实时倒计时。",
            squad.show_stratagems, true),
        IF_BOOL_ENTRY(kMenuMod_05_Squad, "squad", "local_ready_sound", "icefeather.squad.local_ready_sound",
            "本人战备冷却就绪音效 / Ready sound", "05 队伍信息",
            "本机携带的战略配备冷却完毕恢复就绪时播放清脆提示音。",
            squad.local_ready_sound, true),
        IF_BOOL_ENTRY(kMenuMod_05_Squad, "squad", "show_boosters", "icefeather.squad.show_boosters",
            "本人和队友强化剂图标 / Squad boosters", "05 队伍信息",
            "在每位潜兵状态栏旁显示本局携带的六边形强化剂高清彩标。",
            squad.show_boosters, true),
        IF_FLOAT_ENTRY(kMenuMod_05_Squad, "squad", "pos_x_pct", "icefeather.squad.pos_x_pct",
            "横向位置 (%) / Position X", "05 位置与缩放",
            "左下角小队面板距离屏幕左边缘百分比（0% ~ 70%，默认 2%）。", "%",
            squad.pos_x_pct, 2.0f, 0.0f, 70.0f, 1.0f, 0),
        IF_FLOAT_ENTRY(kMenuMod_05_Squad, "squad", "pos_y_pct", "icefeather.squad.pos_y_pct",
            "距离底部 (%) / Position Y", "05 位置与缩放",
            "左下角小队面板距离屏幕下边缘百分比（0% ~ 60%，默认 5%）。", "%",
            squad.pos_y_pct, 5.0f, 0.0f, 60.0f, 1.0f, 0),
        IF_FLOAT_ENTRY(kMenuMod_05_Squad, "squad", "bg_opacity_pct", "icefeather.squad.bg_opacity_pct",
            "背景透明度 (%) / Background Opacity", "05 位置与缩放",
            "小队面板纯黑背景不透明度（0%=完全透明无背景，100%=纯黑不透明，默认 0%）。", "%",
            squad.bg_opacity_pct, 0.0f, 0.0f, 100.0f, 5.0f, 0),
        IF_FLOAT_ENTRY(kMenuMod_05_Squad, "squad", "font_opacity_pct", "icefeather.squad.font_opacity_pct",
            "前景与文字透明度 (%) / Foreground & Text", "05 位置与缩放",
            "前景文字、血条、战备冷却与原生图标总不透明度（0% ~ 100%，默认 100%；调为 0% 等效关闭 HUD）。", "%",
            squad.font_opacity_pct, 100.0f, 0.0f, 100.0f, 5.0f, 0),
        IF_FLOAT_ENTRY(kMenuMod_05_Squad, "squad", "text_size_pct", "icefeather.squad.text_size_pct",
            "文字大小 (%) / Text size", "05 位置与缩放",
            "弹药与状态栏文字独立缩放百分比（0% ~ 200%，默认 100%）。", "%",
            squad.text_size_pct, 100.0f, 0.0f, 200.0f, 5.0f, 0),
        IF_FLOAT_ENTRY(kMenuMod_05_Squad, "squad", "icon_scale_pct", "icefeather.squad.icon_scale_pct",
            "图标大小 (%) / Icon scale", "05 位置与缩放",
            "战备、强化剂与武器小图标独立缩放百分比（50% ~ 200%，默认 100%）。", "%",
            squad.icon_scale_pct, 100.0f, 50.0f, 200.0f, 5.0f, 0),
        IF_FLOAT_ENTRY(kMenuMod_05_Squad, "squad", "scale_pct", "icefeather.squad.scale_pct",
            "整体缩放 (%) / Overall scale", "05 位置与缩放",
            "小队状态栏整体等比缩放（0% ~ 150%，默认 100%；调为 0% 等效关闭 HUD）。", "%",
            squad.scale_pct, 100.0f, 0.0f, 150.0f, 5.0f, 0),
        IF_BOOL_ENTRY(kMenuMod_05_Squad, "squad", "low_supply_alert", "icefeather.squad.low_supply_alert",
            "队友低补给提醒 / Team supply alerts", "05 状态与预览",
            "当队友治疗针、手雷或弹药濒临耗尽时以醒目红橙色高亮提示。",
            squad.low_supply_alert, true),
        IF_BOOL_ENTRY(kMenuMod_05_Squad, "squad", "team_backpack_reads", "icefeather.squad.team_backpack_reads",
            "队友背包状态读取 / Team backpack reads", "05 状态与预览",
            "实时显示队友补给包格数、C4块数、护盾电量、机炮/无后坐力炮弹药与守卫犬状态。",
            squad.team_backpack_reads, true),
        IF_BOOL_ENTRY(kMenuMod_05_Squad, "squad", "hide_original_hud", "icefeather.squad.hide_original_hud",
            "隐藏原版本人资源栏 / Hide native resources", "05 状态与预览",
            "原版 HUD 隐藏模式（部分隐藏）：与下方完整隐藏双关=关闭隐藏；仅开本项=部分隐藏左下角血条/资源栏。",
            squad.hide_original_hud, true),
        IF_BOOL_ENTRY(kMenuMod_05_Squad, "squad", "full_hide_original_hud", "icefeather.squad.full_hide_original_hud",
            "完整隐藏原版本人面板 / Hide native self", "05 状态与预览",
            "原版 HUD 隐藏模式（全隐藏）：开启后完整隐藏原版左下角个人面板区域，关闭并同时关闭上项即完全恢复原版 HUD。",
            squad.full_hide_original_hud, true),
        IF_BOOL_ENTRY(kMenuMod_05_Squad, "squad", "preview_mock_data", "icefeather.squad.preview_mock_data",
            "四人演示 (非真实数据) / Preview (mock)", "05 状态与预览",
            "立即在舰桥或任务中生成完整 P1~P4 四人演示数据，方便实时调校位置与透明度。",
            squad.preview_mock_data, false),
        IF_BOOL_ENTRY(kMenuMod_05_Squad, "qscan", "test_overlay", "icefeather.qscan.test_overlay",
            "[测试] 演示 QScan 敌人标签与音效 / Test QScan & Sound", "05 状态与预览",
            "临时演示 QScan 敌人头顶箭头/名字/血条标签并试听战备就绪音效（触发后自动复位）。",
            qscan.test_overlay, false),

        // ====================================================================
        // [页面 06] "06 补给 · 智能补给包" (原版全部 32 行 == 32，严丝合缝！)
        // ====================================================================
        IF_BOOL_ENTRY(kMenuMod_06_Supply, "supply", "enabled", "icefeather.supply.enabled",
            "启用自动补给 / ENABLE", "06 智能补给",
            "背负 B-1 补给背包且仍有剩余补给格时，按下方条件自动自用一格补给。",
            supply.enabled, true),
        IF_ENUM_ENTRY(kMenuMod_06_Supply, "supply", "preset", "icefeather.supply.preset",
            "触发方案 (1=<1/2 2=<1/3 3=<1/4 4=自定)", "06 触发策略",
            "全局预设比例：1=低于1/2(<50%)，2=低于1/3，3=低于1/4，4=全部按下方单项自定。",
            supply.preset, 1, 1, 4, kChoicesSupplyPreset),
        IF_ENUM_ENTRY(kMenuMod_06_Supply, "supply", "combine_mode", "icefeather.supply.combine_mode",
            "普通触发组合 (1=全满足 2=任一 3=至少N项)", "06 触发策略",
            "多项参与资源之间的逻辑组合：1=全部满足(ALL)，2=任意一项满足(ANY)，3=至少满足 N 项。",
            supply.combine_mode, 1, 1, 3, kChoicesSupplyCombine),
        IF_INT_ENTRY(kMenuMod_06_Supply, "supply", "min_matches", "icefeather.supply.min_matches",
            "至少满足项数 N (1..5) / Min Matches", "06 触发策略",
            "当组合模式设为 3（至少满足 N 项）时所需的满足资源项数（默认 3）。", "",
            supply.min_matches, 3, 1, 5, 1),
        IF_BOOL_ENTRY(kMenuMod_06_Supply, "supply", "emergency_zero_stim", "icefeather.supply.emergency_zero_stim",
            "0 针剂紧急立即补给 / Emergency 0-Stim", "06 触发策略",
            "治疗针耗尽为 0 时无视组合条件立即触发紧急自补给。",
            supply.emergency_zero_stim, true),
        IF_ENUM_ENTRY(kMenuMod_06_Supply, "supply", "activation_mode", "icefeather.supply.activation_mode",
            "触发动作 (0=仅提示 1=按5键 2=安全接口)", "06 触发动作",
            "0=仅弹出提示；1=SendInput 模拟物理 5 键自用补给包（默认，带防卡键保护）；2=严密校验背包实体/余量/需求后触发。",
            supply.activation_mode, 1, 0, 2, kChoicesSupplyActMode),
        IF_INT_ENTRY(kMenuMod_06_Supply, "supply", "keep_reserve_boxes", "icefeather.supply.keep_reserve_boxes",
            "保留补给箱格数 (0..3) / Reserve Boxes", "06 触发动作",
            "为队友预留不自动消耗的补给包格数（0 ~ 3 格，默认 0）。", "",
            supply.keep_reserve_boxes, 0, 0, 3, 1),
        IF_BOOL_ENTRY(kMenuMod_06_Supply, "supply", "emergency_use_reserve", "icefeather.supply.emergency_use_reserve",
            "紧急补给允许动用保留箱 / Override Reserve", "06 触发动作",
            "0 针紧急触发时允许突破上方保留格数限制救命。",
            supply.emergency_use_reserve, true),
        IF_FLOAT_ENTRY(kMenuMod_06_Supply, "supply", "cooldown_sec", "icefeather.supply.cooldown_sec",
            "普通补给冷却秒数 (0..30s) / Cooldown", "06 触发动作",
            "两次自动补给之间的最小冷却间隔秒数（0 ~ 30 秒，默认 0 秒）。", "s",
            supply.cooldown_sec, 0.0f, 0.0f, 30.0f, 1.0f, 0),
        IF_ENUM_ENTRY(kMenuMod_06_Supply, "supply", "stable_delay_choice", "icefeather.supply.stable_delay_choice",
            "条件持续稳定档位 (1=0s 2=0.5s 3=1s 4=2s)", "06 触发动作",
            "资源低于阈值需持续稳定的时间档位：1=0s，2=0.5s，3=1s，4=2s（防换弹瞬间误触）。",
            supply.stable_delay_choice, 1, 1, 4, kChoicesSupplyDelay),
        IF_ENUM_ENTRY(kMenuMod_06_Supply, "supply", "read_policy", "icefeather.supply.read_policy",
            "空槽策略 (1=忽略空槽 2=阻止 3=忽略不可读)", "06 触发动作",
            "未携带支援武器或热量武器时的处理策略（默认 3=自动忽略空槽及不可补给项）。",
            supply.read_policy, 3, 1, 3, kChoicesSupplyReadPolicy),
        IF_ENUM_ENTRY(kMenuMod_06_Supply, "supply", "ammo_basis", "icefeather.supply.ammo_basis",
            "弹药计算口径 (1=备匣 2=总发数 3=当前匣)", "06 触发动作",
            "武器弹药充足度口径：1=备用弹匣数（默认），2=携带总子弹数，3=当前弹匣内子弹。",
            supply.ammo_basis, 1, 1, 3, kChoicesSupplyAmmoBasis),

        // 5 大资源细项 (13..27)
        IF_ENUM_ENTRY(kMenuMod_06_Supply, "supply", "primary_mode", "icefeather.supply.primary_mode",
            "主武器条件 (1=跟方案 2=关 3=比例 4=数量)", "06 主武器",
            "主武器参与判定方式：1=跟随预设方案，2=不参与，3=按自定比例%，4=按剩余数量。",
            supply.primary_mode, 1, 1, 4, kChoicesSupplyItemMode),
        IF_INT_ENTRY(kMenuMod_06_Supply, "supply", "primary_percent", "icefeather.supply.primary_percent",
            "主武器自定比例 (%) / Primary %", "06 主武器",
            "主武器条件设为 3 时的触发百分比阈值（1% ~ 100%，默认 50%）。", "%",
            supply.primary_percent, 50, 1, 100, 5),
        IF_INT_ENTRY(kMenuMod_06_Supply, "supply", "primary_count", "icefeather.supply.primary_count",
            "主武器自定剩余数量 / Primary Count", "06 主武器",
            "主武器条件设为 4 时的触发剩余弹匣/发数阈值（0 ~ 1000，默认 2）。", "",
            supply.primary_count, 2, 0, 1000, 1),

        IF_ENUM_ENTRY(kMenuMod_06_Supply, "supply", "secondary_mode", "icefeather.supply.secondary_mode",
            "副武器条件 (1=跟方案 2=关 3=比例 4=数量)", "06 副武器",
            "副武器参与判定方式：1=跟随预设方案，2=不参与，3=按自定比例%，4=按剩余数量。",
            supply.secondary_mode, 1, 1, 4, kChoicesSupplyItemMode),
        IF_INT_ENTRY(kMenuMod_06_Supply, "supply", "secondary_percent", "icefeather.supply.secondary_percent",
            "副武器自定比例 (%) / Secondary %", "06 副武器",
            "副武器条件设为 3 时的触发百分比阈值（1% ~ 100%，默认 50%）。", "%",
            supply.secondary_percent, 50, 1, 100, 5),
        IF_INT_ENTRY(kMenuMod_06_Supply, "supply", "secondary_count", "icefeather.supply.secondary_count",
            "副武器自定剩余数量 / Secondary Count", "06 副武器",
            "副武器条件设为 4 时的触发剩余弹匣/发数阈值（0 ~ 1000，默认 2）。", "",
            supply.secondary_count, 2, 0, 1000, 1),

        IF_ENUM_ENTRY(kMenuMod_06_Supply, "supply", "support_mode", "icefeather.supply.support_mode",
            "支援武器条件 (1=跟方案 2=关 3=比例 4=数量)", "06 支援武器",
            "支援武器参与判定方式：1=跟随预设方案，2=不参与，3=按自定比例%，4=按剩余数量。",
            supply.support_mode, 1, 1, 4, kChoicesSupplyItemMode),
        IF_INT_ENTRY(kMenuMod_06_Supply, "supply", "support_percent", "icefeather.supply.support_percent",
            "支援武器自定比例 (%) / Support %", "06 支援武器",
            "支援武器条件设为 3 时的触发百分比阈值（1% ~ 100%，默认 50%）。", "%",
            supply.support_percent, 50, 1, 100, 5),
        IF_INT_ENTRY(kMenuMod_06_Supply, "supply", "support_count", "icefeather.supply.support_count",
            "支援武器自定剩余数量 / Support Count", "06 支援武器",
            "支援武器条件设为 4 时的触发剩余弹匣/发数阈值（0 ~ 1000，默认 2）。", "",
            supply.support_count, 2, 0, 1000, 1),

        IF_ENUM_ENTRY(kMenuMod_06_Supply, "supply", "stims_mode", "icefeather.supply.stims_mode",
            "治疗针条件 (1=跟方案 2=关 3=比例 4=数量)", "06 治疗针",
            "治疗针参与判定方式：1=跟随预设方案，2=不参与，3=按自定比例%，4=按剩余针数。",
            supply.stims_mode, 1, 1, 4, kChoicesSupplyItemMode),
        IF_INT_ENTRY(kMenuMod_06_Supply, "supply", "stims_percent", "icefeather.supply.stims_percent",
            "治疗针自定比例 (%) / Stims %", "06 治疗针",
            "治疗针条件设为 3 时的触发百分比阈值（1% ~ 100%，默认 50%）。", "%",
            supply.stims_percent, 50, 1, 100, 5),
        IF_INT_ENTRY(kMenuMod_06_Supply, "supply", "stims_count", "icefeather.supply.stims_count",
            "治疗针自定剩余数量 / Stims Count", "06 治疗针",
            "治疗针条件设为 4 时的触发剩余数量阈值（0 ~ 32，默认 1）。", "",
            supply.stims_count, 1, 0, 32, 1),

        IF_ENUM_ENTRY(kMenuMod_06_Supply, "supply", "grenades_mode", "icefeather.supply.grenades_mode",
            "手雷条件 (1=跟方案 2=关 3=比例 4=数量)", "06 手雷投掷物",
            "手雷参与判定方式：1=跟随预设方案，2=不参与，3=按自定比例%，4=按剩余雷数。",
            supply.grenades_mode, 1, 1, 4, kChoicesSupplyItemMode),
        IF_INT_ENTRY(kMenuMod_06_Supply, "supply", "grenades_percent", "icefeather.supply.grenades_percent",
            "手雷自定比例 (%) / Grenades %", "06 手雷投掷物",
            "手雷条件设为 3 时的触发百分比阈值（1% ~ 100%，默认 50%）。", "%",
            supply.grenades_percent, 50, 1, 100, 5),
        IF_INT_ENTRY(kMenuMod_06_Supply, "supply", "grenades_count", "icefeather.supply.grenades_count",
            "手雷自定剩余数量 / Grenades Count", "06 手雷投掷物",
            "手雷条件设为 4 时的触发剩余数量阈值（0 ~ 99，默认 1）。", "",
            supply.grenades_count, 1, 0, 99, 1),

        // 5 大满载容量覆盖 (28..32)
        IF_INT_ENTRY(kMenuMod_06_Supply, "supply", "stims_max_override", "icefeather.supply.stims_max_override",
            "治疗针满载上限覆盖 (0=自动) / Stims Max", "06 容量覆盖",
            "手动指定治疗针满载上限（0=自动读取基础 4 针及医疗甲加成）。", "",
            supply.stims_max_override, 0, 0, 32, 1),
        IF_INT_ENTRY(kMenuMod_06_Supply, "supply", "grenades_max_override", "icefeather.supply.grenades_max_override",
            "手雷满载上限覆盖 (0=自动) / Grenades Max", "06 容量覆盖",
            "手动指定手雷满载上限（0=自动读取投掷物上限及工程甲加成）。", "",
            supply.grenades_max_override, 0, 0, 99, 1),
        IF_INT_ENTRY(kMenuMod_06_Supply, "supply", "primary_max_override", "icefeather.supply.primary_max_override",
            "主武器满载容量覆盖 (0=自动) / Primary Max", "06 容量覆盖",
            "手动指定主武器满载备弹上限（0=自动读取实时上限）。", "",
            supply.primary_max_override, 0, 0, 1000, 1),
        IF_INT_ENTRY(kMenuMod_06_Supply, "supply", "secondary_max_override", "icefeather.supply.secondary_max_override",
            "副武器满载容量覆盖 (0=自动) / Secondary Max", "06 容量覆盖",
            "手动指定副武器满载备弹上限（0=自动读取实时上限）。", "",
            supply.secondary_max_override, 0, 0, 1000, 1),
        IF_INT_ENTRY(kMenuMod_06_Supply, "supply", "support_max_override", "icefeather.supply.support_max_override",
            "支援武器满载覆盖 (0=自动) / Support Max", "06 容量覆盖",
            "手动指定支援武器满载备弹上限（0=自动读取实时上限）。", "",
            supply.support_max_override, 0, 0, 1000, 1),

        // ====================================================================
        // [仅 INI 精细校准项] (menu_mod_id = nullptr，不占菜单 32 行名额)
        // ====================================================================
        IF_FLOAT_ENTRY(nullptr, "squad", "offset_x", "icefeather.squad.offset_x",
            "小队栏像素偏移 X", "99 内部校准", "小队面板精细水平像素微调。", "px",
            squad.offset_x, 0.0f, -600.0f, 600.0f, 1.0f, 0),
        IF_FLOAT_ENTRY(nullptr, "squad", "offset_y", "icefeather.squad.offset_y",
            "小队栏像素偏移 Y", "99 内部校准", "小队面板精细垂直像素微调。", "px",
            squad.offset_y, 0.0f, -600.0f, 600.0f, 1.0f, 0),
        IF_FLOAT_ENTRY(nullptr, "kill", "offset_x", "icefeather.kill.offset_x",
            "击杀表像素偏移 X", "99 内部校准", "击杀面板精细水平像素微调。", "px",
            kill.offset_x, 0.0f, -800.0f, 800.0f, 1.0f, 0),
        IF_FLOAT_ENTRY(nullptr, "kill", "offset_y", "icefeather.kill.offset_y",
            "击杀表像素偏移 Y", "99 内部校准", "击杀面板精细垂直像素微调。", "px",
            kill.offset_y, 0.0f, -600.0f, 600.0f, 1.0f, 0),
        IF_INT_ENTRY(nullptr, "proximity", "camera_axis_mode", "icefeather.proximity.camera_axis_mode",
            "3D相机矩阵轴向预设 (0..5)", "99 内部校准", "3D 世界投影相机轴向预设。", "",
            proximity.camera_axis_mode, 0, 0, 5, 1),
        IF_FLOAT_ENTRY(nullptr, "proximity", "camera_fov_deg", "icefeather.proximity.camera_fov_deg",
            "3D相机回退垂直 FOV (度)", "99 内部校准", "无法直读实时 FOV 时的回退角度。", "deg",
            proximity.camera_fov_deg, 55.0f, 35.0f, 110.0f, 1.0f, 0),
        IF_BOOL_ENTRY(nullptr, "proximity", "camera_auto_fov", "icefeather.proximity.camera_auto_fov",
            "自动读取游戏实时相机 FOV", "99 内部校准", "优先读取引擎实时 FOV。",
            proximity.camera_auto_fov, true),
    };

    out_count = sizeof(kSpecs) / sizeof(kSpecs[0]);
    return kSpecs;
}

#undef IF_BOOL_ENTRY
#undef IF_INT_ENTRY
#undef IF_ENUM_ENTRY
#undef IF_FLOAT_ENTRY

// 全局运行态静态绑定区
Settings                   g_settings{};
const HostPluginApiV1*     g_host                = nullptr;
Settings*                  g_bound_settings      = &g_settings;
uint64_t                   g_last_persisted_hash  = 0;
double                     g_dirty_accum_sec      = 0.0;
double                     g_hash_check_accum_sec = 0.0;
bool                       g_autosave_dirty_known = false;
Settings                   g_last_synced_settings{};
const Settings*            g_last_synced_ptr      = nullptr;
bool                       g_has_synced_settings  = false;
size_t                     g_last_visible_count   = 0;
size_t                     g_last_hidden_count    = 0;

// 指针偏移读写工具
inline bool& BoolAt(Settings& s, size_t off) noexcept {
    return *reinterpret_cast<bool*>(reinterpret_cast<char*>(&s) + off);
}
inline const bool& BoolAt(const Settings& s, size_t off) noexcept {
    return *reinterpret_cast<const bool*>(reinterpret_cast<const char*>(&s) + off);
}
inline int32_t& IntAt(Settings& s, size_t off) noexcept {
    return *reinterpret_cast<int32_t*>(reinterpret_cast<char*>(&s) + off);
}
inline const int32_t& IntAt(const Settings& s, size_t off) noexcept {
    return *reinterpret_cast<const int32_t*>(reinterpret_cast<const char*>(&s) + off);
}
inline float& FloatAt(Settings& s, size_t off) noexcept {
    return *reinterpret_cast<float*>(reinterpret_cast<char*>(&s) + off);
}
inline const float& FloatAt(const Settings& s, size_t off) noexcept {
    return *reinterpret_cast<const float*>(reinterpret_cast<const char*>(&s) + off);
}

// 9 个一次性自复位功能自检开关（严禁在 Sanitize 清零，但加载/保存强制归零且不参与脏哈希）
void ResetOneShotTestSwitches(Settings& s) noexcept {
    s.master.test_all_modules     = false;
    s.supply.test_trigger         = false;
    s.proximity.test_alarm        = false;
    s.proximity.test_boss_alarm   = false;
    s.kill.heavy_notice_test      = false;
    s.kill.test_mvp_and_breakdown = false;
    s.eagle.test_trigger          = false;
    s.empty.test_marker           = false;
    s.qscan.test_overlay          = false;
}

[[nodiscard]] bool IsOneShotTestSwitchOffset(size_t off) noexcept {
    return off == offsetof(Settings, master.test_all_modules) ||
           off == offsetof(Settings, supply.test_trigger) ||
           off == offsetof(Settings, proximity.test_alarm) ||
           off == offsetof(Settings, proximity.test_boss_alarm) ||
           off == offsetof(Settings, kill.heavy_notice_test) ||
           off == offsetof(Settings, kill.test_mvp_and_breakdown) ||
           off == offsetof(Settings, eagle.test_trigger) ||
           off == offsetof(Settings, empty.test_marker) ||
           off == offsetof(Settings, qscan.test_overlay);
}

// 计算全部持久化配置字段的确定性 FNV-1a 64位指纹（跳过 9 个一次性自复位测试开关，避免触发无谓 INI 写盘）
uint64_t ComputeSettingsHash(const Settings& s) noexcept {
    uint64_t h = 14695981039346656037ULL;
    auto mix_bytes = [&](const void* p, size_t len) noexcept {
        const auto* b = static_cast<const uint8_t*>(p);
        for (size_t i = 0; i < len; ++i) {
            h ^= static_cast<uint64_t>(b[i]);
            h *= 1099511628211ULL;
        }
    };

    size_t count = 0;
    const SettingEntrySpec* specs = GetSpecTable(count);
    for (size_t i = 0; i < count; ++i) {
        const auto& sp = specs[i];
        if (IsOneShotTestSwitchOffset(sp.byte_offset)) {
            continue;
        }
        if (sp.kind == ValueKind::Bool) {
            const uint8_t v = BoolAt(s, sp.byte_offset) ? 1u : 0u;
            mix_bytes(&v, sizeof(v));
        } else if (sp.kind == ValueKind::Int) {
            const int32_t v = IntAt(s, sp.byte_offset);
            mix_bytes(&v, sizeof(v));
        } else {
            const float v = FloatAt(s, sp.byte_offset);
            mix_bytes(&v, sizeof(v));
        }
    }
    return h;
}

bool StrEqIgnoreCase(const char* a, const char* b) noexcept {
    if (!a || !b) return false;
    while (*a && *b) {
        char ca = *a++;
        char cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return *a == '\0' && *b == '\0';
}

char* TrimAsciiInPlace(char* str) noexcept {
    if (!str) return str;
    while (*str == ' ' || *str == '\t' || *str == '\r' || *str == '\n') {
        ++str;
    }
    size_t len = std::strlen(str);
    while (len > 0) {
        const char c = str[len - 1];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            str[--len] = '\0';
        } else {
            break;
        }
    }
    return str;
}

bool ParseBoolValue(const char* val_str, bool& out_v) noexcept {
    if (!val_str || !*val_str) return false;
    if (StrEqIgnoreCase(val_str, "true") || StrEqIgnoreCase(val_str, "1") ||
        StrEqIgnoreCase(val_str, "on") || StrEqIgnoreCase(val_str, "yes")) {
        out_v = true;
        return true;
    }
    if (StrEqIgnoreCase(val_str, "false") || StrEqIgnoreCase(val_str, "0") ||
        StrEqIgnoreCase(val_str, "off") || StrEqIgnoreCase(val_str, "no")) {
        out_v = false;
        return true;
    }
    return false;
}

bool ParseIntValue(const char* val_str, int32_t& out_v) noexcept {
    if (!val_str || !*val_str) return false;
    char* end_ptr = nullptr;
    const long parsed = std::strtol(val_str, &end_ptr, 10);
    if (end_ptr == val_str) return false;
    while (*end_ptr == ' ' || *end_ptr == '\t') ++end_ptr;
    if (*end_ptr != '\0') return false;
    out_v = static_cast<int32_t>(parsed);
    return true;
}

bool ParseFloatValue(const char* val_str, float& out_v) noexcept {
    if (!val_str || !*val_str) return false;
    char* end_ptr = nullptr;
    const float parsed = std::strtof(val_str, &end_ptr);
    if (end_ptr == val_str || !std::isfinite(parsed)) return false;
    while (*end_ptr == ' ' || *end_ptr == '\t') ++end_ptr;
    if (*end_ptr != '\0') return false;
    out_v = parsed;
    return true;
}

void EnsureParentDirectoriesW(const wchar_t* file_path) noexcept {
    if (!file_path) return;
    wchar_t dir_buf[MAX_PATH]{};
    size_t len = 0;
    while (file_path[len] != L'\0' && len + 1 < MAX_PATH) {
        dir_buf[len] = file_path[len];
        ++len;
    }
    dir_buf[len] = L'\0';

    for (size_t i = 0; i < len; ++i) {
        if (dir_buf[i] == L'\\' || dir_buf[i] == L'/') {
            if (i == 0 || (i == 2 && dir_buf[1] == L':')) continue;
            const wchar_t saved = dir_buf[i];
            dir_buf[i] = L'\0';
            ::CreateDirectoryW(dir_buf, nullptr);
            dir_buf[i] = saved;
        }
    }
}

void SyncToHost(const HostPluginApiV1* host, const Settings& s) noexcept {
    if (!host || host->abi_version != HOST_PLUGIN_ABI_VERSION_V1) return;

    size_t count = 0;
    const SettingEntrySpec* specs = GetSpecTable(count);
    for (size_t i = 0; i < count; ++i) {
        const auto& sp = specs[i];
        if (!sp.menu_mod_id) continue;
        if (sp.kind == ValueKind::Bool && host->SetBoolSetting) {
            host->SetBoolSetting(sp.host_key, BoolAt(s, sp.byte_offset));
        } else if (sp.kind == ValueKind::Int && host->SetIntSetting) {
            host->SetIntSetting(sp.host_key, IntAt(s, sp.byte_offset));
        } else if (sp.kind == ValueKind::Float && host->SetFloatSetting) {
            host->SetFloatSetting(sp.host_key, FloatAt(s, sp.byte_offset));
        }
    }
}

// 按钮回调：`00 冰羽绫纱整合包` -> `[系统] 重置全部默认设置`
void HOST_CALL OnResetDefaultsAction(const char* /*key*/, void* /*user_data*/) {
    if (!g_bound_settings) return;
    ResetToDefaults(*g_bound_settings);

    SyncToHost(g_host, *g_bound_settings);
    PublishPresentSettings(*g_bound_settings);
    const bool saved_ok = SaveToIni(*g_bound_settings, kDefaultIniPathW);
    if (saved_ok) {
        g_last_persisted_hash  = ComputeSettingsHash(*g_bound_settings);
        g_dirty_accum_sec      = 0.0;
        g_hash_check_accum_sec = 0.0;
        g_autosave_dirty_known = false;
    } else {
        g_autosave_dirty_known = true;
        g_dirty_accum_sec      = 0.0;
        g_hash_check_accum_sec = 0.0;
    }

    if (g_host && g_host->Log) {
        g_host->Log(
            saved_ok ? HOST_LOG_INFO : HOST_LOG_WARN,
            kPluginId,
            saved_ok
                ? "[配置中心] 已一键恢复全部 8 页极简透明版默认设置并保存 INI。"
                : "[配置中心] 已一键恢复全部 8 页极简透明版默认设置（INI 暂未写入成功，将自动重试落盘）。");
    }
}

inline float SafeClampFloat(float v, float lo, float hi, float def_v) noexcept {
    if (!std::isfinite(v)) {
        return def_v;
    }
    return std::clamp(v, lo, hi);
}

// 跨线程无锁 4 槽原子字 SeqLock 环形快照：
//   - 逻辑线程通过 Publish() 轮转写入下一个独立缓存行槽位并原子切换 active_slot_；
//   - D3D12 Present 线程通过 ReadSnapshot() 纯只读无锁读取当前活跃槽位，零写入、零数据竞争、
//     零堆分配，即使极端高频写压测下也几乎 100% 单次命中、绝不回退默认配置！
class PresentSettingsSeqLock {
public:
    static constexpr size_t kSlotCount = 4u;
    static constexpr size_t kWordCount =
        (sizeof(Settings) + sizeof(uint64_t) - 1u) / sizeof(uint64_t);
    static_assert((kSlotCount & (kSlotCount - 1u)) == 0u, "kSlotCount 必须为 2 的幂");
    static_assert(std::atomic<uint64_t>::is_always_lock_free,
                  "x64 平台 std::atomic<uint64_t> 必须严格无锁以保障 Present 线程实时性");

    void Publish(const Settings& src) noexcept {
        Settings clean = src;
        SyncDerivedFields(clean);

        uint64_t packed[kWordCount]{};
        std::memcpy(packed, &clean, sizeof(Settings));

        while (writer_lock_.test_and_set(std::memory_order_acquire)) {
            ::YieldProcessor();
        }

        const uint32_t next =
            (active_slot_.load(std::memory_order_relaxed) + 1u) & static_cast<uint32_t>(kSlotCount - 1u);
        Slot& slot = slots_[next];

        const uint64_t s0 = slot.seq.load(std::memory_order_relaxed);
        slot.seq.store(s0 + 1u, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);

        for (size_t i = 0; i < kWordCount; ++i) {
            slot.words[i].store(packed[i], std::memory_order_relaxed);
        }

        std::atomic_thread_fence(std::memory_order_release);
        slot.seq.store(s0 + 2u, std::memory_order_release);
        active_slot_.store(next, std::memory_order_release);
        published_.store(true, std::memory_order_release);
        revision_.fetch_add(1u, std::memory_order_release);
        writer_lock_.clear(std::memory_order_release);
    }

    [[nodiscard]] uint64_t Revision() const noexcept {
        return revision_.load(std::memory_order_acquire);
    }

    [[nodiscard]] Settings ReadSnapshot() const noexcept {
        if (!published_.load(std::memory_order_acquire)) {
            Settings def{};
            SyncDerivedFields(def);
            return def;
        }

        uint64_t packed[kWordCount]{};
        for (int attempt = 0; attempt < 2048; ++attempt) {
            const uint32_t idx =
                active_slot_.load(std::memory_order_acquire) & static_cast<uint32_t>(kSlotCount - 1u);
            const Slot& slot = slots_[idx];
            const uint64_t s1 = slot.seq.load(std::memory_order_acquire);
            if ((s1 & 1u) != 0u) {
                ::YieldProcessor();
                continue;
            }
            for (size_t i = 0; i < kWordCount; ++i) {
                packed[i] = slot.words[i].load(std::memory_order_relaxed);
            }
            std::atomic_thread_fence(std::memory_order_acquire);
            const uint64_t s2 = slot.seq.load(std::memory_order_relaxed);
            if (s1 == s2) {
                Settings out{};
                std::memcpy(&out, packed, sizeof(Settings));
                return out;
            }
            ::YieldProcessor();
        }

        Settings fallback{};
        SyncDerivedFields(fallback);
        return fallback;
    }

private:
    struct alignas(64) Slot {
        std::atomic<uint64_t> seq{0u};
        std::atomic<uint64_t> words[kWordCount]{};
    };

    std::atomic_flag      writer_lock_ = ATOMIC_FLAG_INIT;
    std::atomic<uint32_t> active_slot_{0u};
    std::atomic<bool>     published_{false};
    std::atomic<uint64_t> revision_{0u};
    Slot                  slots_[kSlotCount]{};
};

PresentSettingsSeqLock g_present_settings_seqlock{};

} // namespace

// ----------------------------------------------------------------------------
// 公开 API 实现
// ----------------------------------------------------------------------------
void SyncSettingsToHost(const HostPluginApiV1* host, const Settings& s) noexcept {
    SyncToHost(host, s);
}

void PublishPresentSettings(const Settings& s) noexcept {
    g_present_settings_seqlock.Publish(s);
}

std::uint64_t GetPresentSettingsRevision() noexcept {
    return g_present_settings_seqlock.Revision();
}

Settings ReadPresentSettingsSnapshot() noexcept {
    return g_present_settings_seqlock.ReadSnapshot();
}

void SyncDerivedFields(Settings& s) noexcept {
    // 1. 小队状态栏百分比 -> 归一化倍率（全量 isfinite 防 NaN 保护；极简版纯黑背景默认 0.00f）
    s.squad.scale        = SafeClampFloat(s.squad.scale_pct * 0.01f, 0.0f, 1.50f, 1.00f);
    s.squad.bg_opacity   = SafeClampFloat(s.squad.bg_opacity_pct * 0.01f, 0.0f, 1.00f, 0.00f);
    s.squad.text_opacity = SafeClampFloat(s.squad.font_opacity_pct * 0.01f, 0.0f, 1.00f, 1.00f);
    s.squad.text_scale   = SafeClampFloat(s.squad.text_size_pct * 0.01f, 0.0f, 2.00f, 1.00f);
    s.squad.icon_scale   = SafeClampFloat(s.squad.icon_scale_pct * 0.01f, 0.50f, 2.00f, 1.00f);

    // 2. 实时击杀统计百分比 -> 归一化倍率（极简版纯黑背景默认 0.00f）
    s.kill.scale               = SafeClampFloat(s.kill.scale_pct * 0.01f, 0.80f, 1.50f, 1.00f);
    s.kill.bg_opacity          = SafeClampFloat(s.kill.opacity_pct * 0.01f, 0.0f, 1.00f, 0.00f);
    s.kill.text_opacity        = SafeClampFloat(s.kill.text_opacity_pct * 0.01f, 0.50f, 1.50f, 1.00f);
    s.kill.heavy_notice_volume = SafeClampFloat(s.kill.heavy_notice_volume_pct * 0.01f, 0.0f, 1.00f, 0.65f);

    // 3. 声音报警音量百分比与最大扫描半径同步
    const int32_t safe_vol_pct = std::clamp(s.proximity.alarm_volume_pct, 1, 100);
    s.proximity.sound_volume   = SafeClampFloat(static_cast<float>(safe_vol_pct) * 0.01f, 0.01f, 1.00f, 0.06f);
    const float safe_alert_m   = SafeClampFloat(s.proximity.alert_distance_m, 20.0f, 40.0f, 20.0f);
    const float safe_boss_m    = SafeClampFloat(s.proximity.boss_distance_m, 60.0f, 100.0f, 60.0f);
    s.proximity.scan_radius_m  = std::max({115.0f, safe_alert_m + 15.0f, safe_boss_m + 15.0f});

    // 4. 智能补给包持续稳定秒数档位映射 (1=0s, 2=0.5s, 3=1.0s, 4=2.0s)
    switch (s.supply.stable_delay_choice) {
        case 2:  s.supply.sustain_delay_sec = 0.5f; break;
        case 3:  s.supply.sustain_delay_sec = 1.0f; break;
        case 4:  s.supply.sustain_delay_sec = 2.0f; break;
        default: s.supply.sustain_delay_sec = 0.0f; break;
    }
    switch (s.supply.preset) {
        case 1:  s.supply.custom_ratio_pct = 50.0f; break;
        case 2:  s.supply.custom_ratio_pct = 33.3333f; break;
        case 3:  s.supply.custom_ratio_pct = 25.0f; break;
        default: s.supply.custom_ratio_pct = static_cast<float>(std::clamp(s.supply.primary_percent, 1, 100)); break;
    }
}

const Settings& Get() noexcept {
    // 严格纯只读：绝不在此处写共享结构体，消除跨线程 C++ 数据竞争！
    const Settings* active = g_bound_settings ? g_bound_settings : &g_settings;
    return *active;
}

Settings& GetMutable() noexcept {
    Settings* active = g_bound_settings ? g_bound_settings : &g_settings;
    return *active;
}

void ResetToDefaults(Settings& s) noexcept {
    std::memset(&s, 0, sizeof(Settings));
    s = Settings{};
    SyncDerivedFields(s);
}

void Sanitize(Settings& s) noexcept {
    size_t count = 0;
    const SettingEntrySpec* specs = GetSpecTable(count);
    for (size_t i = 0; i < count; ++i) {
        const auto& sp = specs[i];
        if (sp.kind == ValueKind::Int) {
            int32_t& v = IntAt(s, sp.byte_offset);
            if (v < sp.min_int) v = sp.min_int;
            if (v > sp.max_int) v = sp.max_int;
        } else if (sp.kind == ValueKind::Float) {
            float& v = FloatAt(s, sp.byte_offset);
            if (!std::isfinite(v)) {
                v = sp.def_float;
            } else {
                if (v < sp.min_float) v = sp.min_float;
                if (v > sp.max_float) v = sp.max_float;
            }
        }
    }

    // 净化未直接暴露给 ESC 滑条的内部时序/缩放字段，杜绝热重载或外部内存污染注入 NaN/Inf
    s.squad.teammate_font_mul      = SafeClampFloat(s.squad.teammate_font_mul, 0.50f, 2.50f, 1.3333334f);
    s.kill.heavy_notice_hold_s     = SafeClampFloat(s.kill.heavy_notice_hold_s, 0.5f, 30.0f, 5.0f);
    s.kill.heavy_notice_fade_s     = SafeClampFloat(s.kill.heavy_notice_fade_s, 0.1f, 10.0f, 2.0f);
    s.kill.heavy_notice_x_pct      = SafeClampFloat(s.kill.heavy_notice_x_pct, 0.0f, 75.0f, 3.0f);
    s.kill.heavy_notice_y_pct      = SafeClampFloat(s.kill.heavy_notice_y_pct, 5.0f, 85.0f, 45.0f);
    s.kill.heavy_notice_scale      = SafeClampFloat(s.kill.heavy_notice_scale, 0.25f, 2.0f, 1.00f);
    s.proximity.urgent_distance_m  = SafeClampFloat(s.proximity.urgent_distance_m, 5.0f, 100.0f, 15.0f);
    s.proximity.max_markers        = std::clamp(s.proximity.max_markers, 1, 32);
    s.proximity.marker_scale       = SafeClampFloat(s.proximity.marker_scale, 0.50f, 2.00f, 1.00f);
    s.proximity.opacity            = SafeClampFloat(s.proximity.opacity, 0.0f, 1.00f, 0.95f);
    s.proximity.sound_cooldown_sec = SafeClampFloat(s.proximity.sound_cooldown_sec, 0.10f, 10.0f, 0.35f);
    // proximity.enabled 未独立暴露到 ESC 菜单（由 00 页 master.mod_proximity 与 01 页 proximity.sound_enabled 控制），
    // 净化时确保其不会因历史结构残留 false 导致 01 警报被静默锁死
    if (s.master.mod_proximity && s.proximity.sound_enabled) {
        s.proximity.enabled = true;
    }
    s.eagle.check_interval_s       = SafeClampFloat(s.eagle.check_interval_s, 1.0f, 60.0f, 10.0f);
    s.eagle.step_timer_ms          = std::clamp(s.eagle.step_timer_ms, 10, 500);
    s.eagle.confirm_timeout_s      = SafeClampFloat(s.eagle.confirm_timeout_s, 10.0f, 600.0f, 210.0f);
    s.eagle.cooldown_debounce_s    = SafeClampFloat(s.eagle.cooldown_debounce_s, 0.5f, 60.0f, 6.0f);
    s.empty.minimap_max_distance_m = SafeClampFloat(s.empty.minimap_max_distance_m, 10.0f, 150.0f, 50.0f);
    s.empty.max_distance_m         = SafeClampFloat(s.empty.max_distance_m, 15.0f, 150.0f, 60.0f);
    s.empty.marker_scale           = SafeClampFloat(s.empty.marker_scale, 0.50f, 2.00f, 1.00f);
    s.empty.opacity                = SafeClampFloat(s.empty.opacity, 0.0f, 1.00f, 0.95f);
    s.qscan.hold_trigger_s         = SafeClampFloat(s.qscan.hold_trigger_s, 0.2f, 5.0f, 1.5f);

    SyncDerivedFields(s);
}

bool LoadFromIni(Settings& s, const wchar_t* rel_path) noexcept {
    if (!rel_path || !*rel_path) return false;

    HANDLE hFile = ::CreateFileW(
        rel_path,
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        ResetOneShotTestSwitches(s);
        Sanitize(s);
        return false;
    }

    static char s_ini_read_buf[131072];
    LARGE_INTEGER file_sz{};
    if (!::GetFileSizeEx(hFile, &file_sz) || file_sz.QuadPart <= 0 ||
        file_sz.QuadPart >= static_cast<LONGLONG>(sizeof(s_ini_read_buf))) {
        ::CloseHandle(hFile);
        ResetOneShotTestSwitches(s);
        Sanitize(s);
        return false;
    }

    const DWORD to_read = static_cast<DWORD>(file_sz.QuadPart);
    DWORD bytes_read = 0;
    const BOOL ok = ::ReadFile(hFile, s_ini_read_buf, to_read, &bytes_read, nullptr);
    ::CloseHandle(hFile);
    if (!ok || bytes_read == 0) {
        ResetOneShotTestSwitches(s);
        Sanitize(s);
        return false;
    }
    s_ini_read_buf[bytes_read] = '\0';

    char* cursor = s_ini_read_buf;
    if (bytes_read >= 3 &&
        static_cast<uint8_t>(cursor[0]) == 0xEFu &&
        static_cast<uint8_t>(cursor[1]) == 0xBBu &&
        static_cast<uint8_t>(cursor[2]) == 0xBFu) {
        cursor += 3;
    }

    size_t spec_count = 0;
    const SettingEntrySpec* specs = GetSpecTable(spec_count);
    char current_section[64]{};

    while (*cursor != '\0') {
        char* line_start = cursor;
        while (*cursor != '\0' && *cursor != '\n') {
            ++cursor;
        }
        if (*cursor == '\n') {
            *cursor++ = '\0';
        }

        char* line = TrimAsciiInPlace(line_start);
        if (*line == '\0' || *line == ';' || *line == '#') {
            continue;
        }

        if (*line == '[') {
            char* close_br = std::strchr(line + 1, ']');
            if (close_br) {
                *close_br = '\0';
                const char* sec_name = TrimAsciiInPlace(line + 1);
                std::snprintf(current_section, sizeof(current_section), "%s", sec_name);
            }
            continue;
        }

        char* eq = std::strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char* key_part = TrimAsciiInPlace(line);
        char*       val_raw  = TrimAsciiInPlace(eq + 1);

        for (char* p = val_raw; *p != '\0'; ++p) {
            if ((*p == ';' || *p == '#') && (p == val_raw || *(p - 1) == ' ' || *(p - 1) == '\t')) {
                *p = '\0';
                val_raw = TrimAsciiInPlace(val_raw);
                break;
            }
        }
        if (*key_part == '\0' || *val_raw == '\0') continue;

        bool matched_spec = false;
        for (size_t i = 0; i < spec_count; ++i) {
            const auto& sp = specs[i];
            const bool match_sec_key =
                (current_section[0] != '\0' &&
                 StrEqIgnoreCase(current_section, sp.section) &&
                 StrEqIgnoreCase(key_part, sp.ini_key));
            const bool match_full_key = StrEqIgnoreCase(key_part, sp.host_key);
            if (!match_sec_key && !match_full_key) continue;

            if (sp.kind == ValueKind::Bool) {
                bool bv = false;
                if (ParseBoolValue(val_raw, bv)) BoolAt(s, sp.byte_offset) = bv;
            } else if (sp.kind == ValueKind::Int) {
                int32_t iv = 0;
                if (ParseIntValue(val_raw, iv)) {
                    IntAt(s, sp.byte_offset) = iv;
                } else if (sp.byte_offset == offsetof(Settings, proximity.volume_mode)) {
                    if (StrEqIgnoreCase(val_raw, "off")) {
                        s.proximity.volume_mode = 0;
                    } else if (StrEqIgnoreCase(val_raw, "fade")) {
                        s.proximity.volume_mode = 1;
                    } else if (StrEqIgnoreCase(val_raw, "all") || StrEqIgnoreCase(val_raw, "process")) {
                        s.proximity.volume_mode = 2;
                    }
                }
            } else {
                float fv = 0.0f;
                if (ParseFloatValue(val_raw, fv)) FloatAt(s, sp.byte_offset) = fv;
            }
            matched_spec = true;
            break;
        }
        // 兼容原版 Lua proximity_alert.cfg 的别名键（boss_enabled / volume / distance_m）
        if (!matched_spec && StrEqIgnoreCase(current_section, "proximity")) {
            if (StrEqIgnoreCase(key_part, "boss_enabled")) {
                bool bv = true;
                if (ParseBoolValue(val_raw, bv)) s.proximity.boss_sound_enabled = bv;
            } else if (StrEqIgnoreCase(key_part, "volume")) {
                int32_t iv = 6;
                if (ParseIntValue(val_raw, iv)) s.proximity.alarm_volume_pct = iv;
            } else if (StrEqIgnoreCase(key_part, "distance_m")) {
                float fv = 20.0f;
                if (ParseFloatValue(val_raw, fv)) s.proximity.alert_distance_m = fv;
            }
        }
    }

    // 加载完成后强制将 9 个一次性自复位测试开关归零，杜绝上次异常残留触发
    ResetOneShotTestSwitches(s);
    Sanitize(s);
    return true;
}

bool SaveToIni(const Settings& s, const wchar_t* rel_path) noexcept {
    if (!rel_path || !*rel_path) return false;

    Settings clean = s;
    Sanitize(clean);
    // 写入磁盘前始终将 9 个一次性测试开关清零，绝不将瞬态自检开关持久化为开启态
    ResetOneShotTestSwitches(clean);

    EnsureParentDirectoriesW(rel_path);

    static char s_ini_write_buf[131072];
    size_t pos = 0;
    auto append_fmt = [&](const char* fmt, ...) noexcept {
        if (pos + 512 >= sizeof(s_ini_write_buf)) return;
        va_list args;
        va_start(args, fmt);
        const int n = std::vsnprintf(s_ini_write_buf + pos, sizeof(s_ini_write_buf) - pos, fmt, args);
        va_end(args);
        if (n > 0) {
            const size_t added = static_cast<size_t>(n);
            if (pos + added < sizeof(s_ini_write_buf)) {
                pos += added;
            } else {
                pos = sizeof(s_ini_write_buf) - 1;
            }
        }
    };

    append_fmt("; ============================================================================\r\n");
    append_fmt("; 冰羽绫纱整合包 无背景极简透明版 (C++20 原生极速 Build b26568081) 全量持久化配置文件\r\n");
    append_fmt("; 插件 ID: %s | 版本: %s\r\n", kPluginId, kPluginVersion);
    append_fmt("; 开源致谢: Uses code / research from HD2Runtime by SkyeShade (https://github.com/SkyeShade/HD2Runtime)\r\n");
    append_fmt(";           FireScallion DRIVER HUD: selected field/identity/code contracts; MIT notice included.\r\n");
    append_fmt("; 说明: 游戏内 ESC -> 选项 -> 模组设置 (MODS) 提供完整 8 个中文分类页面实时调整。\r\n");
    append_fmt("; ============================================================================\r\n\r\n");

    size_t spec_count = 0;
    const SettingEntrySpec* specs = GetSpecTable(spec_count);

    // 按唯一 INI 段落名首次出现顺序归组输出，杜绝重复 [squad]/[kill]/[proximity] 段落头
    constexpr size_t kMaxUniqueSections = 16;
    const char* unique_sections[kMaxUniqueSections]{};
    size_t unique_section_count = 0;
    for (size_t i = 0; i < spec_count; ++i) {
        const char* sec = specs[i].section;
        bool seen = false;
        for (size_t s_idx = 0; s_idx < unique_section_count; ++s_idx) {
            if (StrEqIgnoreCase(unique_sections[s_idx], sec)) {
                seen = true;
                break;
            }
        }
        if (!seen && unique_section_count < kMaxUniqueSections) {
            unique_sections[unique_section_count++] = sec;
        }
    }

    for (size_t s_idx = 0; s_idx < unique_section_count; ++s_idx) {
        const char* sec = unique_sections[s_idx];
        if (s_idx > 0) append_fmt("\r\n");
        append_fmt("[%s]\r\n", sec);

        for (size_t i = 0; i < spec_count; ++i) {
            const auto& sp = specs[i];
            if (!StrEqIgnoreCase(sp.section, sec)) {
                continue;
            }

            if (sp.kind == ValueKind::Bool) {
                append_fmt("%s = %s ; %s\r\n",
                           sp.ini_key,
                           BoolAt(clean, sp.byte_offset) ? "true" : "false",
                           sp.label_zh);
            } else if (sp.kind == ValueKind::Int) {
                append_fmt("%s = %d ; %s [%d..%d]\r\n",
                           sp.ini_key,
                           IntAt(clean, sp.byte_offset),
                           sp.label_zh,
                           sp.min_int,
                           sp.max_int);
            } else {
                append_fmt("%s = %.4f ; %s [%.2f..%.2f]\r\n",
                           sp.ini_key,
                           static_cast<double>(FloatAt(clean, sp.byte_offset)),
                           sp.label_zh,
                           static_cast<double>(sp.min_float),
                           static_cast<double>(sp.max_float));
            }
        }
    }

    wchar_t tmp_path[MAX_PATH + 16]{};
    std::swprintf(tmp_path, MAX_PATH + 15, L"%ls.tmp", rel_path);

    auto write_all_bytes_flush = [](const wchar_t* target_path, const char* data, DWORD len) noexcept -> bool {
        HANDLE h = ::CreateFileW(
            target_path,
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        DWORD written = 0;
        const BOOL wr_ok    = ::WriteFile(h, data, len, &written, nullptr);
        const BOOL flush_ok = (wr_ok && written == len) ? ::FlushFileBuffers(h) : FALSE;
        const BOOL close_ok = ::CloseHandle(h);
        return wr_ok && (written == len) && flush_ok && close_ok;
    };

    const DWORD total_bytes = static_cast<DWORD>(pos);
    if (!write_all_bytes_flush(tmp_path, s_ini_write_buf, total_bytes)) {
        ::DeleteFileW(tmp_path);
        return false;
    }

    if (::MoveFileExW(tmp_path, rel_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return true;
    }

    // 若正式文件存在，尝试 ReplaceFileW 原子替换；严禁降级 CREATE_ALWAYS 覆盖损坏既有正式文件
    if (::GetFileAttributesW(rel_path) != INVALID_FILE_ATTRIBUTES &&
        ::ReplaceFileW(rel_path, tmp_path, nullptr, REPLACEFILE_WRITE_THROUGH, nullptr, nullptr)) {
        return true;
    }

    ::DeleteFileW(tmp_path);
    return false;
}

size_t GetLastRegisteredVisibleCount() noexcept {
    return g_last_visible_count;
}

size_t GetLastRegisteredHiddenCount() noexcept {
    return g_last_hidden_count;
}

size_t RegisterAllSettings(const HostPluginApiV1* host, Settings& bound_settings) noexcept {
    g_host               = host;
    g_bound_settings     = &bound_settings;
    g_last_visible_count = 0;
    g_last_hidden_count  = 0;
    Sanitize(bound_settings);

    if (!host || host->abi_version != HOST_PLUGIN_ABI_VERSION_V1) {
        PublishPresentSettings(bound_settings);
        std::memcpy(&g_last_synced_settings, &bound_settings, sizeof(Settings));
        g_last_synced_ptr      = &bound_settings;
        g_has_synced_settings  = true;
        g_last_persisted_hash  = ComputeSettingsHash(bound_settings);
        g_dirty_accum_sec      = 0.0;
        g_hash_check_accum_sec = 0.0;
        g_autosave_dirty_known = false;
        return 0;
    }

    // 探测宿主是否支持可选 HostSettingMetaV1 扩展表
    HostRegisterSettingMetaFn reg_meta_fn    = nullptr;
    HostRegisterDisplayInfoFn reg_display_fn = nullptr;

    constexpr size_t kMinSizeForMeta =
        offsetof(HostPluginApiV1Extended, RegisterSettingMeta) + sizeof(HostRegisterSettingMetaFn);
    constexpr size_t kMinSizeForDisplay =
        offsetof(HostPluginApiV1Extended, RegisterDisplayInfo) + sizeof(HostRegisterDisplayInfoFn);

    const auto* ext = reinterpret_cast<const HostPluginApiV1Extended*>(host);
    if (host->struct_size >= kMinSizeForMeta && ext->RegisterSettingMeta != nullptr) {
        reg_meta_fn = ext->RegisterSettingMeta;
    }
    if (host->struct_size >= kMinSizeForDisplay && ext->RegisterDisplayInfo != nullptr) {
        reg_display_fn = ext->RegisterDisplayInfo;
    }

    if (reg_display_fn) {
        static constexpr const char* kAllPages[][2] = {
            { kMenuMod_00_Suite,  "冰羽绫纱整合包 无背景极简透明版全局总控、子模块独立开关与语言设置" },
            { kMenuMod_01_ProxA,  "大型敌人靠近声音报警：距离档位、音量与前 20 种敌人开关" },
            { kMenuMod_01_ProxB,  "大型敌人靠近声音报警：Boss 独立音效与后 15 种敌人开关" },
            { kMenuMod_02_Kill,   "实时击杀统计、敌种遭遇明细、纯黑透明背景调节与结算双 MVP 统计对比" },
            { kMenuMod_03_Eagle,  "飞鹰战备冷静期自动重装：安全半径、敌限与 8 款飞鹰阈值" },
            { kMenuMod_04_Empty,  "地面空弹药支援武器与耗尽背包标记过滤" },
            { kMenuMod_05_Squad,  "左下角无背景极简透明小队状态栏、QScan 扫描与四人演示" },
            { kMenuMod_06_Supply, "B-1 补给背包全量 32 项智能自用触发条件与容量覆盖" },
        };
        for (const auto& pg : kAllPages) {
            HostDisplayInfoV1 disp{};
            disp.struct_size  = sizeof(HostDisplayInfoV1);
            disp.display_name = pg[0];
            disp.category     = "冰羽绫纱整合包";
            disp.summary      = pg[1];
            reg_display_fn(pg[0], &disp);
        }
    }

    size_t spec_count = 0;
    const SettingEntrySpec* specs = GetSpecTable(spec_count);
    size_t esc_visible_registered = 0;
    int32_t order_counter = 10;

    auto attach_meta = [&](const SettingEntrySpec& sp) noexcept {
        if (!reg_meta_fn) return;
        HostSettingMetaV1 meta{};
        meta.struct_size = sizeof(HostSettingMetaV1);
        meta.flags       = 0u; // 严禁对菜单项打 HOST_META_FLAG_HIDDEN
        meta.group       = sp.group_zh;
        meta.description = sp.desc_zh;
        meta.unit        = (sp.unit_zh && sp.unit_zh[0] != '\0') ? sp.unit_zh : nullptr;
        meta.step        = sp.step_float;
        meta.decimals    = sp.decimals;
        meta.widget      = sp.widget;
        meta.order       = order_counter;
        order_counter   += 10;
        if (sp.choices != nullptr && sp.choice_count > 0u) {
            const uint32_t n = (sp.choice_count <= HOST_SETTING_MAX_CHOICES)
                                   ? sp.choice_count
                                   : static_cast<uint32_t>(HOST_SETTING_MAX_CHOICES);
            meta.choice_count  = n;
            meta.choice_labels = sp.choices;
        }
        reg_meta_fn(sp.host_key, &meta);
    };

    for (size_t i = 0; i < spec_count; ++i) {
        const auto& sp = specs[i];
        // 内部像素微调项仅走 INI 持久化，不注册到菜单页面
        if (sp.menu_mod_id == nullptr) {
            continue;
        }

        bool ok = false;
        if (sp.kind == ValueKind::Bool && host->RegisterBoolSetting) {
            bool& target = BoolAt(bound_settings, sp.byte_offset);
            ok = host->RegisterBoolSetting(sp.menu_mod_id, sp.host_key, sp.label_zh, target, &target);
        } else if (sp.kind == ValueKind::Int && host->RegisterIntSetting) {
            int32_t& target = IntAt(bound_settings, sp.byte_offset);
            ok = host->RegisterIntSetting(
                sp.menu_mod_id, sp.host_key, sp.label_zh, target, sp.min_int, sp.max_int, &target);
        } else if (sp.kind == ValueKind::Float && host->RegisterFloatSetting) {
            float& target = FloatAt(bound_settings, sp.byte_offset);
            ok = host->RegisterFloatSetting(
                sp.menu_mod_id, sp.host_key, sp.label_zh, target, sp.min_float, sp.max_float, &target);
        }

        if (ok) {
            ++esc_visible_registered;
            attach_meta(sp);
        }
    }

    // 在 `00 冰羽绫纱整合包` 末尾注册一键重置默认设置按钮（第 13 行）
    if (host->RegisterButtonAction != nullptr) {
        if (host->RegisterButtonAction(
                kMenuMod_00_Suite,
                kResetButtonHostKey,
                "[系统] 重置全部默认设置 / Reset Defaults",
                &OnResetDefaultsAction,
                nullptr)) {
            ++esc_visible_registered;
            if (reg_meta_fn) {
                HostSettingMetaV1 btn_meta{};
                btn_meta.struct_size = sizeof(HostSettingMetaV1);
                btn_meta.flags       = 0u;
                btn_meta.group       = "00 系统维护";
                btn_meta.description = "一键将全部 8 个页面的配置恢复为极简透明版默认值并写入 INI。";
                btn_meta.widget      = HOST_WIDGET_BUTTON;
                btn_meta.order       = order_counter;
                order_counter       += 10;
                reg_meta_fn(kResetButtonHostKey, &btn_meta);
            }
        }
    }

    g_last_visible_count = esc_visible_registered;
    g_last_hidden_count  = 0;

    // 宿主可能在注册瞬间从历史缓存回填了上次保存的数值：强制将 9 个一次性测试开关归零并回写宿主，
    // 随后同步百分比派生字段、发布 Present 只读快照并持久化落盘
    ResetOneShotTestSwitches(bound_settings);
    Sanitize(bound_settings);
    SyncToHost(host, bound_settings);
    PublishPresentSettings(bound_settings);
    std::memcpy(&g_last_synced_settings, &bound_settings, sizeof(Settings));
    g_last_synced_ptr     = &bound_settings;
    g_has_synced_settings = true;
    if (SaveToIni(bound_settings, kDefaultIniPathW)) {
        g_last_persisted_hash  = ComputeSettingsHash(bound_settings);
        g_autosave_dirty_known = false;
    } else {
        g_autosave_dirty_known = true;
    }
    g_dirty_accum_sec      = 0.0;
    g_hash_check_accum_sec = 0.0;

    return esc_visible_registered;
}

void TickAutoSaveIfDirty(double dt_sec, Settings& current_settings) noexcept {
    // 仅当首次同步、尚未发布、绑定对象切换或内存字节相对上次同步确实发生变动时，
    // 才重算派生字段并无锁发布至 Present 只读快照（稳态帧零派生重算、零 SeqLock 写入）
    const bool need_sync =
        !g_has_synced_settings ||
        (GetPresentSettingsRevision() == 0u) ||
        (g_last_synced_ptr != &current_settings) ||
        (std::memcmp(&current_settings, &g_last_synced_settings, sizeof(Settings)) != 0);
    if (need_sync) {
        SyncDerivedFields(current_settings);
        PublishPresentSettings(current_settings);
        std::memcpy(&g_last_synced_settings, &current_settings, sizeof(Settings));
        g_last_synced_ptr     = &current_settings;
        g_has_synced_settings = true;
    }
    TickAutoSaveIfDirty(dt_sec, static_cast<const Settings&>(current_settings));
}

void TickAutoSaveIfDirty(double dt_sec, const Settings& current_settings) noexcept {
    // 哈希检查降频至 1.0s，写盘防抖 1.5s（保存失败保留脏标志并在 1.5s 后自动重试）
    constexpr double kHashCheckIntervalSec = 1.0 - 1.0e-6;
    constexpr double kDiskSaveDebounceSec  = 1.5 - 1.0e-6;

    const double safe_dt = (dt_sec > 0.0 && dt_sec < 1.0) ? dt_sec : 0.016;
    if (!g_autosave_dirty_known) {
        g_hash_check_accum_sec += safe_dt;
        if (g_hash_check_accum_sec < kHashCheckIntervalSec) {
            return;
        }
        const uint64_t now_hash = ComputeSettingsHash(current_settings);
        if (now_hash == g_last_persisted_hash) {
            g_hash_check_accum_sec = 0.0;
            g_dirty_accum_sec      = 0.0;
            return;
        }
        g_autosave_dirty_known = true;
        g_dirty_accum_sec      = g_hash_check_accum_sec;
        g_hash_check_accum_sec = 0.0;
    } else {
        g_dirty_accum_sec += safe_dt;
    }

    if (g_dirty_accum_sec < kDiskSaveDebounceSec) {
        return;
    }

    const uint64_t now_hash = ComputeSettingsHash(current_settings);
    if (now_hash != g_last_persisted_hash) {
        if (SaveToIni(current_settings, kDefaultIniPathW)) {
            g_last_persisted_hash  = now_hash;
            g_autosave_dirty_known = false;
            g_dirty_accum_sec      = 0.0;
            g_hash_check_accum_sec = 0.0;
        } else {
            // 保存失败时绝不覆盖 g_last_persisted_hash，保留脏标志以便 1.5s 后自动重试落盘
            g_autosave_dirty_known = true;
            g_dirty_accum_sec      = 0.0;
            g_hash_check_accum_sec = 0.0;
        }
    } else {
        g_autosave_dirty_known = false;
        g_dirty_accum_sec      = 0.0;
        g_hash_check_accum_sec = 0.0;
    }
}

void UnregisterAndSaveOnUnload(const Settings& current_settings) noexcept {
    if (SaveToIni(current_settings, kDefaultIniPathW)) {
        g_last_persisted_hash = ComputeSettingsHash(current_settings);
    }
    g_dirty_accum_sec      = 0.0;
    g_hash_check_accum_sec = 0.0;
    g_autosave_dirty_known = false;
    g_has_synced_settings  = false;
    g_last_synced_ptr      = nullptr;
    g_host                 = nullptr;
}

} // namespace icefeather::config
