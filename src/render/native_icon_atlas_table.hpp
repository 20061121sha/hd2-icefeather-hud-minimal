#pragma once
// ============================================================================
// 由 tools_generate_minimal_assets.py 自动生成 —— 请勿手工编辑！
// 模块: native_icons1024 (1024x1024) 无背景极简透明版原生图标单源真相表
// 布局:
//   - 顶排补给 [0..3]: y ∈ [0, 108) (Ammo / 0°水平Stim 96x32 / G-12 HE 52x86 / Backpack)
//   - 静态 Zone A:     y ∈ [112, 608) (25 投掷物 + 17 武器 + 25 背包 = 67 枚原生纯白图标)
//   - 动态 Zone B:     y ∈ [624, 1024) ({0, 624, 960, 400}, 40 槽 8px 对齐空白预留区)
// 特点: 纯 constexpr POD，O(log N) 二分查找，编译期 consteval 严格升序、界内与零重叠断言。
// ============================================================================

#include <cstddef>
#include <cstdint>

namespace icefeather::textures {

inline constexpr std::uint32_t kNativeIconAtlasDim = 1024u;

struct AtlasPixelBox {
    std::uint16_t x;
    std::uint16_t y;
    std::uint16_t w;
    std::uint16_t h;
};
static_assert(sizeof(AtlasPixelBox) == 8u, "AtlasPixelBox must remain 8-byte POD");

struct NativeIconHashEntry {
    std::uint64_t hash;
    AtlasPixelBox box;
};
static_assert(sizeof(NativeIconHashEntry) == 16u, "NativeIconHashEntry must remain 16-byte POD");
using Squad2048IconHashEntry = NativeIconHashEntry;

// native_icons1024 4 枚补给图标紧致像素框: [0]=Ammo, [1]=Stim(原生0°水平96x32), [2]=Grenade(原生G-12 52x86), [3]=Backpack
inline constexpr AtlasPixelBox kNativeIconBoxes[4] = {
    {5u, 5u, 94u, 94u}, // [0] Ammo
    {112u, 36u, 96u, 32u}, // [1] Stim (0x93B43ADA76587340, 0 deg horizontal)
    {242u, 9u, 52u, 86u}, // [2] Grenade (0x2E3C60FB10962672, G-12 HE)
    {337u, 6u, 54u, 68u}, // [3] Backpack
};
inline constexpr const AtlasPixelBox (&kSquad2048IconBoxes)[4] = kNativeIconBoxes;

inline constexpr AtlasPixelBox kNativeIconZoneA = {0u, 112u, 1024u, 496u};
inline constexpr AtlasPixelBox kNativeIconZoneB = {0u, 624u, 960u, 400u};
inline constexpr std::uint16_t kNativeIconZoneAGuardPad = 4u;

inline constexpr AtlasPixelBox kSquad2048ZoneA = kNativeIconZoneA;
inline constexpr AtlasPixelBox kSquad2048ZoneB = kNativeIconZoneB;
inline constexpr std::uint16_t kSquad2048ZoneAGuardPad = kNativeIconZoneAGuardPad;

// Zone B 40 槽运行时动态热载网格布局 (全部 8px 对齐，构建期严格全 0)
inline constexpr std::uint32_t kNativeIconZoneBWideCount   = 16u;
inline constexpr std::uint32_t kNativeIconZoneBSquareCount = 24u;
inline constexpr std::uint32_t kNativeIconZoneBTotalSlots  = 40u;

[[nodiscard]] constexpr AtlasPixelBox GetNativeIconZoneBCellBox(std::uint32_t slot_idx) noexcept {
    // B1 宽槽 16 个 (160x80): y=624 放 6 槽, y=704 放 6 槽, y=784 放 4 槽
    if (slot_idx < 6u) {
        return AtlasPixelBox{static_cast<std::uint16_t>(slot_idx * 160u), 624u, 160u, 80u};
    }
    if (slot_idx < 12u) {
        return AtlasPixelBox{static_cast<std::uint16_t>((slot_idx - 6u) * 160u), 704u, 160u, 80u};
    }
    if (slot_idx < 16u) {
        return AtlasPixelBox{static_cast<std::uint16_t>((slot_idx - 12u) * 160u), 784u, 160u, 80u};
    }
    // B2 方槽 24 个 (80x80): y=784 放 4 槽 (x=640..880), y=864 放 12 槽 (x=0..880), y=944 放 8 槽 (x=0..560)
    if (slot_idx < 20u) {
        return AtlasPixelBox{static_cast<std::uint16_t>(640u + (slot_idx - 16u) * 80u), 784u, 80u, 80u};
    }
    if (slot_idx < 32u) {
        return AtlasPixelBox{static_cast<std::uint16_t>((slot_idx - 20u) * 80u), 864u, 80u, 80u};
    }
    if (slot_idx < 40u) {
        return AtlasPixelBox{static_cast<std::uint16_t>((slot_idx - 32u) * 80u), 944u, 80u, 80u};
    }
    return AtlasPixelBox{0u, 0u, 0u, 0u};
}

// Zone A 全量原生投掷物映射表（严格按 hash 升序：27 实体哈希 + 25 唯一纹理哈希 + 1 重复别名 = 53 项）
inline constexpr std::size_t kNativeIconThrowableMapCount = 53u;
inline constexpr NativeIconHashEntry kNativeIconThrowableMap[kNativeIconThrowableMapCount] = {
    {0x0019899FD28569B8ULL, {685u, 116u, 36u, 64u}}, // alias_tex G-109 Urchin (G-109 海胆)
    {0x0080869506299773ULL, {591u, 116u, 39u, 64u}}, // entity G-23 Stun (G-23 眩晕弹)
    {0x018AAFBC592D7DDFULL, {815u, 116u, 34u, 64u}}, // tex G-7 Pineapple (G-7 菠萝)
    {0x03F31CAF3A7D8F4EULL, {256u, 116u, 55u, 64u}}, // entity G-142 Pyrotech (G-142 烟花术)
    {0x0416984F4922757BULL, {772u, 116u, 35u, 64u}}, // entity G-4 Gas (G-4 毒气榴弹)
    {0x04653AB33F3FFB44ULL, {142u, 188u, 36u, 60u}}, // entity G-10 Incendiary (G-10 燃烧弹) / [WIP/Unlocalized] emp_grenade
    {0x075B19B068FB1045ULL, {815u, 116u, 34u, 64u}}, // entity G-7 Pineapple (G-7 菠萝)
    {0x08BA88203B509433ULL, {988u, 116u, 17u, 64u}}, // tex G-123 Thermite (G-123 铝热弹) / [WIP/Unlocalized] antitank_grenade
    {0x0D853036C6E71117ULL, {857u, 116u, 26u, 64u}}, // tex G-31 Arc (G-31 电弧)
    {0x14368DC8784220B0ULL, {891u, 116u, 26u, 64u}}, // entity TED-63 Dynamite (TED-63 炸药)
    {0x1B9AC59697006337ULL, {118u, 116u, 64u, 64u}}, // entity G/SH-39 Shield (G/SH-39 盾雷)
    {0x1FF81C46CC79FD34ULL, {142u, 188u, 36u, 60u}}, // entity G-10 Incendiary (G-10 燃烧弹) / [WIP/Unlocalized] emp_grenade
    {0x24BB5293D53430A6ULL, {21u, 188u, 25u, 63u}}, // tex G-13 Incendiary Impact (G-13 燃烧冲击弹)
    {0x2968DEBA6D6C2F09ULL, {4u, 116u, 106u, 64u}}, // entity G-11 Caltrops (G-11 铁蒺藜)
    {0x2D398D1EC35E0838ULL, {54u, 188u, 80u, 62u}}, // entity G-50 Seeker (G-50 寻踪者)
    {0x2E3C60FB10962672ULL, {544u, 116u, 39u, 64u}}, // tex G-12 High Explosive (G-12 高爆弹)
    {0x32BBE2F375DA13C4ULL, {190u, 116u, 58u, 64u}}, // tex G-89 Smokescreen (G-89 烟幕)
    {0x34B9C310B2840888ULL, {256u, 116u, 55u, 64u}}, // tex G-142 Pyrotech (G-142 烟花术)
    {0x3F9622906C4B0F07ULL, {685u, 116u, 36u, 64u}}, // tex G-109 Urchin (G-109 海胆)
    {0x3FA94F58F596BC0BULL, {685u, 116u, 36u, 64u}}, // entity G-109 Urchin (G-109 海胆)
    {0x46333FC9E3D4BD34ULL, {729u, 116u, 35u, 64u}}, // entity G-48 Giga Grenade (G-48 千兆级榴弹)
    {0x4636768D6335074EULL, {54u, 188u, 80u, 62u}}, // tex G-50 Seeker (G-50 寻踪者)
    {0x4C3BEF8BC16021C9ULL, {441u, 116u, 44u, 64u}}, // tex G-6 Frag (G-6 破片弹)
    {0x4C47F37C5C2C89D8ULL, {4u, 188u, 9u, 64u}}, // tex K-2 Throwing Knife (K-2 飞刀)
    {0x4CE9EAB785A79B7BULL, {441u, 116u, 44u, 64u}}, // entity G-6 Frag (G-6 破片弹)
    {0x4E1853B93BFE38FCULL, {591u, 116u, 39u, 64u}}, // tex G-23 Stun (G-23 眩晕弹)
    {0x50B581C091A852F6ULL, {186u, 188u, 81u, 33u}}, // tex [WIP/Unlocalized] unnamed_8d1f833f
    {0x5C14F27759DD3BE0ULL, {925u, 116u, 25u, 64u}}, // entity G-8 Immolation (G-8 焚身)
    {0x5DE8FD02A05B4B0AULL, {638u, 116u, 39u, 64u}}, // entity G-3 Smoke (G-3 烟雾弹)
    {0x5ED42BB594A2D295ULL, {382u, 116u, 51u, 64u}}, // tex G/40-K Melta Mine (G/40-K 热熔地雷)
    {0x6002622114037024ULL, {988u, 116u, 17u, 64u}}, // entity G-123 Thermite (G-123 铝热弹) / [WIP/Unlocalized] antitank_grenade
    {0x6B11FC757618C57EULL, {544u, 116u, 39u, 64u}}, // entity G-12 High Explosive (G-12 高爆弹)
    {0x7686544F539BB9B7ULL, {493u, 116u, 43u, 64u}}, // entity G-16 Impact (G-16 冲击弹)
    {0x897F70D97E28705FULL, {493u, 116u, 43u, 64u}}, // tex G-16 Impact (G-16 冲击弹)
    {0x8D1F833F6A16DE1AULL, {186u, 188u, 81u, 33u}}, // entity [WIP/Unlocalized] unnamed_8d1f833f
    {0x8E325C933E55BF62ULL, {958u, 116u, 22u, 64u}}, // entity G-60 Anti-Tank Seeker (G-60 反坦克追踪者)
    {0x953FDBE02FD0770CULL, {118u, 116u, 64u, 64u}}, // tex G/SH-39 Shield (G/SH-39 盾雷)
    {0x96B951C91DD57C44ULL, {638u, 116u, 39u, 64u}}, // tex G-3 Smoke (G-3 烟雾弹)
    {0x989C19C7FA076AC2ULL, {4u, 116u, 106u, 64u}}, // tex G-11 Caltrops (G-11 铁蒺藜)
    {0x9E9AEFA66C2EF5F5ULL, {925u, 116u, 25u, 64u}}, // tex G-8 Immolation (G-8 焚身)
    {0xA20683199DFC19E8ULL, {319u, 116u, 55u, 64u}}, // entity TM-1 Lure Mine (TM-1 诱饵地雷)
    {0xA4BB0A113FFCD1A2ULL, {729u, 116u, 35u, 64u}}, // tex G-48 Giga Grenade (G-48 千兆级榴弹)
    {0xB6735F8036EFB9AFULL, {891u, 116u, 26u, 64u}}, // tex TED-63 Dynamite (TED-63 炸药)
    {0xC5C05FCB5747C799ULL, {988u, 116u, 17u, 64u}}, // entity G-123 Thermite (G-123 铝热弹) / [WIP/Unlocalized] antitank_grenade
    {0xCB3504D06DB2DF56ULL, {772u, 116u, 35u, 64u}}, // tex G-4 Gas (G-4 毒气榴弹)
    {0xCCCFFC19F5E5670DULL, {319u, 116u, 55u, 64u}}, // tex TM-1 Lure Mine (TM-1 诱饵地雷)
    {0xDAB81B0D80B511C7ULL, {190u, 116u, 58u, 64u}}, // entity G-89 Smokescreen (G-89 烟幕)
    {0xDB922A7AFC42894BULL, {857u, 116u, 26u, 64u}}, // entity G-31 Arc (G-31 电弧)
    {0xE1EBFA9B2CA0963CULL, {142u, 188u, 36u, 60u}}, // tex G-10 Incendiary (G-10 燃烧弹) / [WIP/Unlocalized] emp_grenade
    {0xEB725C39FC38B87CULL, {21u, 188u, 25u, 63u}}, // entity G-13 Incendiary Impact (G-13 燃烧冲击弹)
    {0xEE4C107B941AB7F4ULL, {382u, 116u, 51u, 64u}}, // entity G/40-K Melta Mine (G/40-K 热熔地雷)
    {0xF7297A01C1B88A7FULL, {958u, 116u, 22u, 64u}}, // tex G-60 Anti-Tank Seeker (G-60 反坦克追踪者)
    {0xF7B35A9C5AE340B6ULL, {4u, 188u, 9u, 64u}}, // entity K-2 Throwing Knife (K-2 飞刀)
};
inline constexpr std::size_t kSquad2048ThrowableMapCount = kNativeIconThrowableMapCount;
inline constexpr const NativeIconHashEntry (&kSquad2048ThrowableMap)[kNativeIconThrowableMapCount] = kNativeIconThrowableMap;

// Zone A 新增/纠偏武器与全系原生高清背包映射表（严格按 hash 升序：共 94 项）
inline constexpr std::size_t kNativeIconGearOverrideMapCount = 94u;
inline constexpr NativeIconHashEntry kNativeIconGearOverrideMap[kNativeIconGearOverrideMapCount] = {
    {0x027DEC442CC26A90ULL, {140u, 260u, 120u, 56u}}, // entity P-44 Mist (P-44 迷雾)
    {0x056DE1C5E21E723EULL, {124u, 396u, 42u, 64u}}, // entity Maxigun Backpack (重装机枪背包)
    {0x06C7C90D3F9A95BEULL, {124u, 396u, 42u, 64u}}, // tex Maxigun Backpack (重装机枪背包)
    {0x073270650F859DD0ULL, {868u, 324u, 64u, 64u}}, // entity Chemical Backpack (装有化学武器的背包)
    {0x0949EEB3DC920324ULL, {292u, 468u, 64u, 57u}}, // entity Apex Backpack (尖峰背包)
    {0x0A55E504092B981DULL, {850u, 396u, 64u, 59u}}, // entity SH-20 MEDIC BACKPACK (SH-20 医疗背包)
    {0x11C27D3BABB38956ULL, {779u, 260u, 192u, 54u}}, // entity MG-43 Machine Gun (MG-43 机枪)
    {0x12C8D71AC3897A5CULL, {148u, 468u, 64u, 58u}}, // entity SH-32 Shield Generator Pack (SH-32 防护罩生成包)
    {0x1832A7793911EB74ULL, {490u, 396u, 64u, 61u}}, // tex AX/LAS-5 Rover (AX/LAS-5 漫游车)
    {0x1ABBFF60D26BA391ULL, {275u, 188u, 177u, 56u}}, // entity R/40-K Hot-shot Marksman Rifle (R/40-K 高能精确射手步枪)
    {0x1B00BCA55E364292ULL, {508u, 468u, 64u, 51u}}, // entity Recoilless Rifle Backpack (无后坐力炮背包) / Airburst Rocket Backpack (空爆火箭弹背包)
    {0x1E8F939183A990BDULL, {220u, 468u, 64u, 57u}}, // tex B-100 Portable Hellbomb (B-100 便携式地狱火炸弹)
    {0x2528BBAECBBE722CULL, {204u, 324u, 192u, 43u}}, // tex R-40 Sightliner (R-40 视界者)
    {0x255EBC5767D7CEECULL, {562u, 396u, 64u, 61u}}, // entity AX/AR-23 Guard Dog (AX/AR-23 “护卫犬”)
    {0x25AA2FD4643CF4EEULL, {268u, 260u, 108u, 56u}}, // entity FAF-14 Spear (FAF-14 飞矛)
    {0x26BDDF070C31B275ULL, {778u, 396u, 64u, 59u}}, // entity Autocannon Backpack (机炮背包)
    {0x286AD42DBC7314D0ULL, {706u, 396u, 64u, 59u}}, // tex B/MD C4 Pack (B/MD C4背包)
    {0x2A18F81C44A26771ULL, {706u, 396u, 64u, 59u}}, // entity B/MD C4 Pack (B/MD C4背包)
    {0x3015626AA69F8D4DULL, {634u, 396u, 64u, 60u}}, // entity AX/FLAM-75 Hot Dog (AX/FLAM-75 热狗)
    {0x35B5AF8B1E859540ULL, {436u, 468u, 64u, 54u}}, // entity Spear Backpack (飞矛背包)
    {0x35F50DEC0EC647C6ULL, {922u, 396u, 64u, 59u}}, // entity Resupply (重新补给) / B-1 Supply Pack (B-1 补给背包)
    {0x372481E910C05A76ULL, {804u, 324u, 56u, 28u}}, // entity TACTICAL VIDEO CAMERA (战术摄像机)
    {0x3A8770A208B726A4ULL, {779u, 260u, 192u, 54u}}, // tex MG-43 Machine Gun (MG-43 机枪)
    {0x410965AAB76809ECULL, {4u, 260u, 128u, 56u}}, // tex FLAM-66 Torcher (FLAM-66 火炬手)
    {0x41F2DEF484634B59ULL, {204u, 324u, 192u, 43u}}, // entity R-40 Sightliner (R-40 视界者)
    {0x43EB1C3C1A1860E0ULL, {224u, 396u, 42u, 64u}}, // entity Cremator Backpack (焚燃者背包)
    {0x4518898DF9888368ULL, {4u, 468u, 64u, 58u}}, // tex SH-51 Directional Shield (SH-51 定向护盾)
    {0x4825C710F80DA053ULL, {76u, 468u, 64u, 58u}}, // tex SH-20 Ballistic Shield Backpack (SH-20 防弹护盾背包) / BACKPACK (背包)
    {0x4EF9A47109239A58ULL, {922u, 396u, 64u, 59u}}, // entity Resupply (重新补给) / B-1 Supply Pack (B-1 补给背包)
    {0x4FB0F8C02F55C82BULL, {4u, 260u, 128u, 56u}}, // entity FLAM-66 Torcher (FLAM-66 火炬手)
    {0x51F50D6321F52F3DULL, {535u, 260u, 36u, 56u}}, // entity B/MD C4 Pack (B/MD C4背包)
    {0x54050C5F25FBBDC0ULL, {174u, 396u, 42u, 64u}}, // tex Belt-Fed Grenade Launcher Backpack (弹链式榴弹发射器背包)
    {0x59C5CA839449B379ULL, {274u, 396u, 64u, 63u}}, // entity LIFT-850 Jump Pack (LIFT-850 喷射背包)
    {0x5CCA30861C0B83A9ULL, {460u, 188u, 163u, 56u}}, // tex CQC-72 Entrenchment Tool (CQC-72 堑壕工具)
    {0x5EC80F4F1CDB66CFULL, {66u, 396u, 50u, 64u}}, // entity LIFT-860 HOVER PACK (LIFT-860 悬浮背包)
    {0x5F3EC9BDA2BD8553ULL, {579u, 260u, 192u, 55u}}, // entity CQC-20 Breaching Hammer (CQC-20 破门锤)
    {0x5F9AEAC72B738298ULL, {76u, 468u, 64u, 58u}}, // entity SH-20 Ballistic Shield Backpack (SH-20 防弹护盾背包) / BACKPACK (背包)
    {0x6590A3D51268DBE3ULL, {778u, 396u, 64u, 59u}}, // tex Autocannon Backpack (机炮背包)
    {0x66B3FA38DD02AFCEULL, {275u, 188u, 177u, 56u}}, // tex R/40-K Hot-shot Marksman Rifle (R/40-K 高能精确射手步枪)
    {0x6C030B6F244BE563ULL, {346u, 396u, 64u, 62u}}, // tex AX/ARC-3 K-9 (AX/ARC-3 K-9)
    {0x71066B470BA943A8ULL, {804u, 324u, 56u, 28u}}, // tex TACTICAL VIDEO CAMERA (战术摄像机)
    {0x73D84EAAE8C75342ULL, {404u, 324u, 192u, 43u}}, // entity LAS-44 Nova (LAS-44 新星)
    {0x7664B991F7D9FC22ULL, {140u, 260u, 120u, 56u}}, // tex P-44 Mist (P-44 迷雾)
    {0x7DCDE95869244644ULL, {464u, 260u, 63u, 56u}}, // tex P-11 Stim Pistol (P-11 治疗剂手枪)
    {0x7E1F76163C667E4BULL, {460u, 188u, 163u, 56u}}, // entity CQC-72 Entrenchment Tool (CQC-72 堑壕工具)
    {0x7FD3EC258B1AD92BULL, {631u, 188u, 132u, 56u}}, // tex CQC-1 One True Flag (CQC-1 唯一真旗)
    {0x835D14DEA199741EULL, {562u, 396u, 64u, 61u}}, // tex AX/AR-23 Guard Dog (AX/AR-23 “护卫犬”)
    {0x8EC3026B5F2E579AULL, {436u, 468u, 64u, 54u}}, // entity Spear Backpack (飞矛背包)
    {0x94168B0DDDA263AFULL, {634u, 396u, 64u, 60u}}, // tex AX/FLAM-75 Hot Dog (AX/FLAM-75 热狗)
    {0x949A082511C46DCBULL, {436u, 468u, 64u, 54u}}, // tex Spear Backpack (飞矛背包)
    {0x94E071518262045DULL, {418u, 396u, 64u, 62u}}, // tex AX/TX-13 Dog Breath (AX/TX-13 腐息)
    {0x967ED15E0BAE363BULL, {76u, 468u, 64u, 58u}}, // entity SH-20 Ballistic Shield Backpack (SH-20 防弹护盾背包) / BACKPACK (背包)
    {0x96DFC6542AA22980ULL, {508u, 468u, 64u, 51u}}, // entity Recoilless Rifle Backpack (无后坐力炮背包) / Airburst Rocket Backpack (空爆火箭弹背包)
    {0x98BEFBD3BEBFA2B1ULL, {868u, 324u, 64u, 64u}}, // tex Chemical Backpack (装有化学武器的背包)
    {0x9ACE8638421ABC8EULL, {220u, 468u, 64u, 57u}}, // entity B-100 Portable Hellbomb (B-100 便携式地狱火炸弹)
    {0x9B34A00D7838336BULL, {4u, 396u, 54u, 64u}}, // tex LIFT-182 Warp Pack (LIFT-182 传送背包)
    {0x9E5CDEDE3B2FABB4ULL, {940u, 324u, 64u, 64u}}, // tex Larva Container (幼虫储存器)
    {0x9EA89CEEA6F8E766ULL, {940u, 324u, 64u, 64u}}, // entity Larva Container (幼虫储存器)
    {0xA3AEE1061BCE3251ULL, {850u, 396u, 64u, 59u}}, // tex SH-20 MEDIC BACKPACK (SH-20 医疗背包)
    {0xA4E796F84801B40AULL, {4u, 468u, 64u, 58u}}, // entity SH-51 Directional Shield (SH-51 定向护盾)
    {0xAB5F8F1E258BCF92ULL, {384u, 260u, 72u, 56u}}, // tex P/40-K Bolt Pistol (P/40-K 爆弹手枪)
    {0xAED672DC5680C388ULL, {508u, 468u, 64u, 51u}}, // tex Recoilless Rifle Backpack (无后坐力炮背包) / Airburst Rocket Backpack (空爆火箭弹背包)
    {0xAF9B683CCB6DDC02ULL, {490u, 396u, 64u, 61u}}, // entity AX/LAS-5 Rover (AX/LAS-5 漫游车)
    {0xB0F1B354BA1D38D8ULL, {631u, 188u, 132u, 56u}}, // entity CQC-1 One True Flag (CQC-1 唯一真旗)
    {0xB49756795D9B0E68ULL, {4u, 396u, 54u, 64u}}, // entity LIFT-182 Warp Pack (LIFT-182 传送背包)
    {0xB80951732A5F58F4ULL, {771u, 188u, 129u, 56u}}, // entity AR-23L Liberator Legacy (AR-23L “解放者”传承)
    {0xB814EECE17533BC4ULL, {4u, 324u, 192u, 44u}}, // entity AMW-20 Apex (AMW-20 尖峰)
    {0xB8FEB0CC191C1EF3ULL, {364u, 468u, 64u, 55u}}, // entity W.A.S.P. Launcher Backpack (W.A.S.P.发射器背包)
    {0xBB4B15B588F974FDULL, {174u, 396u, 42u, 64u}}, // entity Belt-Fed Grenade Launcher Backpack (弹链式榴弹发射器背包)
    {0xBFFCB4CD971A8EDAULL, {418u, 396u, 64u, 62u}}, // entity AX/TX-13 Dog Breath (AX/TX-13 腐息)
    {0xC28DA712B12E3DFAULL, {346u, 396u, 64u, 62u}}, // entity AX/ARC-3 K-9 (AX/ARC-3 K-9)
    {0xD209ED31D4E6CFCBULL, {268u, 260u, 108u, 56u}}, // tex FAF-14 Spear (FAF-14 飞矛)
    {0xD6B1FB05B9109353ULL, {464u, 260u, 63u, 56u}}, // entity P-11 Stim Pistol (P-11 治疗剂手枪)
    {0xDBB6C961C59FADC1ULL, {384u, 260u, 72u, 56u}}, // entity P/40-K Bolt Pistol (P/40-K 爆弹手枪)
    {0xDE2F291887C60733ULL, {224u, 396u, 42u, 64u}}, // tex Cremator Backpack (焚燃者背包)
    {0xDE4CC1160D463BE5ULL, {535u, 260u, 36u, 56u}}, // tex B/MD C4 Pack (B/MD C4背包)
    {0xDFC8B9519169B67AULL, {562u, 396u, 64u, 61u}}, // entity AX/AR-23 Guard Dog (AX/AR-23 “护卫犬”)
    {0xDFCF6EC535DEA064ULL, {404u, 324u, 192u, 43u}}, // tex LAS-44 Nova (LAS-44 新星)
    {0xE1F5B60033497830ULL, {579u, 260u, 192u, 55u}}, // tex CQC-20 Breaching Hammer (CQC-20 破门锤)
    {0xE216F57C8B369479ULL, {604u, 324u, 192u, 37u}}, // tex R-72 Censor (R-72 审查官)
    {0xE2C2F655E0D20D76ULL, {148u, 468u, 64u, 58u}}, // tex SH-32 Shield Generator Pack (SH-32 防护罩生成包)
    {0xE4456751DB440DDBULL, {274u, 396u, 64u, 63u}}, // tex LIFT-850 Jump Pack (LIFT-850 喷射背包)
    {0xE46AFBE60635CCDCULL, {364u, 468u, 64u, 55u}}, // tex W.A.S.P. Launcher Backpack (W.A.S.P.发射器背包)
    {0xE60AE045E0090F4CULL, {778u, 396u, 64u, 59u}}, // entity Autocannon Backpack (机炮背包)
    {0xE75CD68E858A12ACULL, {508u, 468u, 64u, 51u}}, // entity Recoilless Rifle Backpack (无后坐力炮背包) / Airburst Rocket Backpack (空爆火箭弹背包)
    {0xE85E623F93F96FB3ULL, {460u, 188u, 163u, 56u}}, // entity CQC-72 Entrenchment Tool (CQC-72 堑壕工具)
    {0xE8630B66197D5150ULL, {771u, 188u, 129u, 56u}}, // tex AR-23L Liberator Legacy (AR-23L “解放者”传承)
    {0xE88A5AA58ABB9D81ULL, {562u, 396u, 64u, 61u}}, // entity AX/AR-23 Guard Dog (AX/AR-23 “护卫犬”)
    {0xE91AC7A0F72AC1FDULL, {922u, 396u, 64u, 59u}}, // tex Resupply (重新补给) / B-1 Supply Pack (B-1 补给背包)
    {0xEC80287D007D6277ULL, {292u, 468u, 64u, 57u}}, // tex Apex Backpack (尖峰背包)
    {0xF0338468DCDB6A6CULL, {604u, 324u, 192u, 37u}}, // entity R-72 Censor (R-72 审查官)
    {0xF245740ED2931B16ULL, {66u, 396u, 50u, 64u}}, // tex LIFT-860 HOVER PACK (LIFT-860 悬浮背包)
    {0xF5C67AED5CB5ACA0ULL, {76u, 468u, 64u, 58u}}, // entity SH-20 Ballistic Shield Backpack (SH-20 防弹护盾背包) / BACKPACK (背包)
    {0xFFF4149072208103ULL, {4u, 324u, 192u, 44u}}, // tex AMW-20 Apex (AMW-20 尖峰)
};
inline constexpr std::size_t kSquad2048GearOverrideMapCount = kNativeIconGearOverrideMapCount;
inline constexpr const NativeIconHashEntry (&kSquad2048GearOverrideMap)[kNativeIconGearOverrideMapCount] = kNativeIconGearOverrideMap;

consteval bool AtlasBoxesEqual(const AtlasPixelBox& a, const AtlasPixelBox& b) noexcept {
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

consteval bool AtlasBoxesOverlapWithPad(
    const AtlasPixelBox& a,
    const AtlasPixelBox& b,
    std::uint32_t pad) noexcept {
    const std::uint32_t ax0 = (a.x >= pad) ? (static_cast<std::uint32_t>(a.x) - pad) : 0u;
    const std::uint32_t ay0 = (a.y >= pad) ? (static_cast<std::uint32_t>(a.y) - pad) : 0u;
    const std::uint32_t ax1 = static_cast<std::uint32_t>(a.x) + a.w + pad;
    const std::uint32_t ay1 = static_cast<std::uint32_t>(a.y) + a.h + pad;
    const std::uint32_t bx0 = (b.x >= pad) ? (static_cast<std::uint32_t>(b.x) - pad) : 0u;
    const std::uint32_t by0 = (b.y >= pad) ? (static_cast<std::uint32_t>(b.y) - pad) : 0u;
    const std::uint32_t bx1 = static_cast<std::uint32_t>(b.x) + b.w + pad;
    const std::uint32_t by1 = static_cast<std::uint32_t>(b.y) + b.h + pad;
    return ax0 < bx1 && bx0 < ax1 && ay0 < by1 && by0 < ay1;
}

consteval bool ValidateNativeIconBoxInZoneA(const AtlasPixelBox& b) noexcept {
    if (b.w == 0u || b.h == 0u) return false;
    const std::uint32_t x0 = b.x;
    const std::uint32_t y0 = b.y;
    const std::uint32_t x1 = x0 + b.w;
    const std::uint32_t y1 = y0 + b.h;
    const std::uint32_t zx0 = static_cast<std::uint32_t>(kNativeIconZoneA.x) + kNativeIconZoneAGuardPad;
    const std::uint32_t zy0 = static_cast<std::uint32_t>(kNativeIconZoneA.y) + kNativeIconZoneAGuardPad;
    const std::uint32_t zx1 = static_cast<std::uint32_t>(kNativeIconZoneA.x) + kNativeIconZoneA.w - kNativeIconZoneAGuardPad;
    const std::uint32_t zy1 = static_cast<std::uint32_t>(kNativeIconZoneA.y) + kNativeIconZoneA.h - kNativeIconZoneAGuardPad;
    if (y1 + kNativeIconZoneAGuardPad > kNativeIconZoneB.y) return false;
    return x0 >= zx0 && y0 >= zy0 && x1 <= zx1 && y1 <= zy1;
}

consteval bool ValidateSquad2048BoxInZoneA(const AtlasPixelBox& b) noexcept {
    return ValidateNativeIconBoxInZoneA(b);
}

consteval bool ValidateNativeIconTables() noexcept {
    if (kNativeIconAtlasDim != 1024u) return false;
    if (kNativeIconZoneB.x != 0u || kNativeIconZoneB.y != 624u ||
        kNativeIconZoneB.w != 960u || kNativeIconZoneB.h != 400u) return false;
    if (static_cast<std::uint32_t>(kNativeIconZoneA.y) + kNativeIconZoneA.h > kNativeIconZoneB.y) return false;

    // 1. 校验 4 枚顶排补给框在 [0, 1024) x [0, 624) 内、带 4px 护边不越界且互不重叠、不碰 Zone A/B
    for (std::size_t i = 0u; i < 4u; ++i) {
        const auto& b = kNativeIconBoxes[i];
        if (b.w == 0u || b.h == 0u) return false;
        if (b.x < kNativeIconZoneAGuardPad || b.y < kNativeIconZoneAGuardPad) return false;
        if (static_cast<std::uint32_t>(b.x) + b.w + kNativeIconZoneAGuardPad > kNativeIconAtlasDim) return false;
        if (static_cast<std::uint32_t>(b.y) + b.h + kNativeIconZoneAGuardPad > kNativeIconZoneA.y) return false;
        for (std::size_t j = i + 1u; j < 4u; ++j) {
            if (AtlasBoxesOverlapWithPad(b, kNativeIconBoxes[j], kNativeIconZoneAGuardPad)) return false;
        }
    }

    // 2. 校验投掷物与装备映射表严格升序、非零哈希、全在 Zone A 界内且绝不触碰 Zone B
    if (kNativeIconThrowableMapCount == 0u || kNativeIconGearOverrideMapCount == 0u) return false;
    for (std::size_t i = 0u; i < kNativeIconThrowableMapCount; ++i) {
        if (kNativeIconThrowableMap[i].hash == 0u) return false;
        if (!ValidateNativeIconBoxInZoneA(kNativeIconThrowableMap[i].box)) return false;
        if (i > 0u && !(kNativeIconThrowableMap[i - 1u].hash < kNativeIconThrowableMap[i].hash)) return false;
    }
    for (std::size_t i = 0u; i < kNativeIconGearOverrideMapCount; ++i) {
        if (kNativeIconGearOverrideMap[i].hash == 0u) return false;
        if (!ValidateNativeIconBoxInZoneA(kNativeIconGearOverrideMap[i].box)) return false;
        if (i > 0u && !(kNativeIconGearOverrideMap[i - 1u].hash < kNativeIconGearOverrideMap[i].hash)) return false;
    }

    // 3. 编译期全量去重 + 4px 护边两两零重叠证明 (允许同图标多哈希共用同一精确像素框)
    AtlasPixelBox unique_boxes[4u + kNativeIconThrowableMapCount + kNativeIconGearOverrideMapCount]{};
    std::size_t unique_count = 0u;
    auto push_unique = [&](const AtlasPixelBox& box) noexcept {
        for (std::size_t k = 0u; k < unique_count; ++k) {
            if (AtlasBoxesEqual(unique_boxes[k], box)) return;
        }
        unique_boxes[unique_count++] = box;
    };
    for (std::size_t i = 0u; i < 4u; ++i) push_unique(kNativeIconBoxes[i]);
    for (std::size_t i = 0u; i < kNativeIconThrowableMapCount; ++i) push_unique(kNativeIconThrowableMap[i].box);
    for (std::size_t i = 0u; i < kNativeIconGearOverrideMapCount; ++i) push_unique(kNativeIconGearOverrideMap[i].box);
    for (std::size_t i = 0u; i < unique_count; ++i) {
        for (std::size_t j = i + 1u; j < unique_count; ++j) {
            if (AtlasBoxesOverlapWithPad(unique_boxes[i], unique_boxes[j], kNativeIconZoneAGuardPad)) {
                return false;
            }
        }
    }

    // 4. 校验底部 Zone B 40 槽全部 8px 对齐、严格在 {0, 624, 960, 400} 内且两两零重叠
    for (std::uint32_t i = 0u; i < kNativeIconZoneBTotalSlots; ++i) {
        const AtlasPixelBox a = GetNativeIconZoneBCellBox(i);
        if (a.w == 0u || a.h == 0u) return false;
        if ((a.x & 7u) != 0u || (a.y & 7u) != 0u || (a.w & 7u) != 0u || (a.h & 7u) != 0u) return false;
        if (a.x < kNativeIconZoneB.x || a.y < kNativeIconZoneB.y) return false;
        if (static_cast<std::uint32_t>(a.x) + a.w > static_cast<std::uint32_t>(kNativeIconZoneB.x) + kNativeIconZoneB.w) return false;
        if (static_cast<std::uint32_t>(a.y) + a.h > static_cast<std::uint32_t>(kNativeIconZoneB.y) + kNativeIconZoneB.h) return false;
        for (std::uint32_t j = i + 1u; j < kNativeIconZoneBTotalSlots; ++j) {
            if (AtlasBoxesOverlapWithPad(a, GetNativeIconZoneBCellBox(j), 0u)) return false;
        }
    }
    return true;
}
static_assert(ValidateNativeIconTables(), "native_icons1024 tables must be strictly sorted, in [0, 624), non-overlapping, and Zone B 8px-aligned");

[[nodiscard]] constexpr const AtlasPixelBox* LookupNativeIconHashInTable(
    const NativeIconHashEntry* table,
    std::size_t count,
    std::uint64_t hash) noexcept {
    if (table == nullptr || count == 0u || hash == 0u) {
        return nullptr;
    }
    std::size_t lo = 0u;
    std::size_t hi = count;
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2u;
        const std::uint64_t cur = table[mid].hash;
        if (cur == hash) {
            return &table[mid].box;
        }
        if (cur < hash) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return nullptr;
}

[[nodiscard]] constexpr const AtlasPixelBox* LookupSquad2048HashInTable(
    const Squad2048IconHashEntry* table,
    std::size_t count,
    std::uint64_t hash) noexcept {
    return LookupNativeIconHashInTable(table, count, hash);
}

[[nodiscard]] constexpr const AtlasPixelBox* LookupNativeIconThrowableBox(
    std::uint64_t item_hash,
    std::uint64_t icon_hash = 0u) noexcept {
    if (const auto* hit = LookupNativeIconHashInTable(kNativeIconThrowableMap, kNativeIconThrowableMapCount, item_hash)) {
        return hit;
    }
    return LookupNativeIconHashInTable(kNativeIconThrowableMap, kNativeIconThrowableMapCount, icon_hash);
}

[[nodiscard]] constexpr const AtlasPixelBox* LookupNativeIconGearBox(
    std::uint64_t item_hash,
    std::uint64_t icon_hash = 0u) noexcept {
    if (const auto* hit = LookupNativeIconHashInTable(kNativeIconGearOverrideMap, kNativeIconGearOverrideMapCount, item_hash)) {
        return hit;
    }
    return LookupNativeIconHashInTable(kNativeIconGearOverrideMap, kNativeIconGearOverrideMapCount, icon_hash);
}

[[nodiscard]] constexpr const AtlasPixelBox* LookupSquad2048ThrowableBox(
    std::uint64_t item_hash,
    std::uint64_t icon_hash = 0u) noexcept {
    return LookupNativeIconThrowableBox(item_hash, icon_hash);
}

[[nodiscard]] constexpr const AtlasPixelBox* LookupSquad2048GearBox(
    std::uint64_t item_hash,
    std::uint64_t icon_hash = 0u) noexcept {
    return LookupNativeIconGearBox(item_hash, icon_hash);
}

} // namespace icefeather::textures
