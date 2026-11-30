#pragma once
#ifndef ICEFEATHER_RENDER_COMPLETE_GUN_CATALOG_HPP_
#define ICEFEATHER_RENDER_COMPLETE_GUN_CATALOG_HPP_

// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: src/render/complete_gun_catalog.hpp
// 职责:
//   1. 完整 64 位 MurmurHash64A -> 194 槽装备图集精确索引表 (严格升序无重复，O(log N) 二分查找);
//   2. 覆盖既有 320 条全系列主/副/支援/背包目录，并补齐 GL-15 驱逐者 (0x006E44327BB953FE -> 51u)、
//      Build b26568081 新增武器与 命运HUD.dll 扩展武器/双组件护盾背包哈希及中英双语命名;
//   3. 内置编译期 consteval 校验，确保所有哈希严格递增零冲突且 icon_index 均在 [0, 193] 内。
// ============================================================================

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace icefeather::textures::complete_catalog {

inline constexpr std::uint32_t kMaxEquipmentAtlasIconCount = 194u;
inline constexpr std::uint64_t kHashWeaponGl15Evictor      = 0x006E44327BB953FEULL;
inline constexpr std::uint32_t kIconIndexGl15Evictor       = 51u;

struct ExactHashIconEntry {
    std::uint64_t item_hash;
    std::uint32_t icon_index;
};

inline constexpr std::size_t kCompleteItemHashCount = 395u;
inline constexpr ExactHashIconEntry kCompleteItemHashMap[kCompleteItemHashCount] = {
    {0x0019899FD28569B8ULL, 0u},
    {0x006E44327BB953FEULL, 51u}, // GL-15 驱逐者 (Evictor)
    {0x0080869506299773ULL, 40u}, // G-23 眩晕弹 (G-23 Stun)
    {0x018AAFBC592D7DDFULL, 1u},
    {0x027DEC442CC26A90ULL, 149u}, // P-44 迷雾 (P-44 Mist) [手枪代用轮廓: P-2 Peacemaker]
    {0x02CD7321CD8445F5ULL, 91u}, // AR/GL-21 幺二 下挂榴弹发射器 [下挂代用轮廓: GP-31]
    {0x02EECD0B1FA49630ULL, 4u},
    {0x03D66D0507630193ULL, 2u},
    {0x03E67A19B07C6523ULL, 146u},
    {0x03F31CAF3A7D8F4EULL, 27u}, // G-142 烟花术 (G-142 Pyrotech)
    {0x0416984F4922757BULL, 132u}, // G-4 毒气榴弹 (G-4 Gas)
    {0x0452D670DE137A8AULL, 3u},
    {0x04653AB33F3FFB44ULL, 141u}, // G-10 燃烧弹 (G-10 Incendiary)
    {0x056DE1C5E21E723EULL, 105u},
    {0x05D8D8C073B9D502ULL, 69u},
    {0x05E4E5C2DB6E44A2ULL, 149u},
    {0x075B19B068FB1045ULL, 1u}, // G-7 菠萝 (G-7 Pineapple)
    {0x07651A5C67186150ULL, 4u},
    {0x076DD5D4F4360204ULL, 138u},
    {0x0807AEA5217E4767ULL, 73u},
    {0x085C1EDB038EC24EULL, 64u}, // M-102 快速侦查载具 车载重机枪 (M-102 Gunner FRV: Gun) [武器家族代用轮廓: MG-206]
    {0x08BA88203B509433ULL, 5u},
    {0x08BF285D3F4FA702ULL, 6u},
    {0x0A60397B7409995EULL, 192u},
    {0x0AC9CDDBE8C64851ULL, 120u},
    {0x0B6A14C35AF5F4E4ULL, 7u},
    {0x0B882808C6F498E8ULL, 32u},
    {0x0D853036C6E71117ULL, 8u},
    {0x0DC7A18342B62BECULL, 170u},
    {0x0F83639AB8C86165ULL, 155u},
    {0x0FD8B759412815DDULL, 183u},
    {0x108B4FD4FCCDDD41ULL, 9u},
    {0x11C27D3BABB38956ULL, 184u},
    {0x1215B58B789249D3ULL, 10u},
    {0x12C8D71AC3897A5CULL, 125u},
    {0x12DC6522AB6D6061ULL, 11u},
    {0x14368DC8784220B0ULL, 109u}, // TED-63 炸药 (TED-63 Dynamite)
    {0x14D5D4506056C7A4ULL, 89u},
    {0x15C88B5F326110A2ULL, 12u},
    {0x15F48049A6EE1C39ULL, 131u}, // GL-52 缓和使者 (GL-52 De-Escalator)
    {0x1680CB4EAFADE6E5ULL, 13u},
    {0x16B8D2C732CD4F85ULL, 14u},
    {0x186EA95DE7306B1AULL, 29u},
    {0x1980D92B619FF5FEULL, 15u}, // E/MG-101 重机枪部署支架 (激光) (LAS-98 Laser Cannon crewed mount) [武器家族代用轮廓: LAS-98]
    {0x1A437158E1B8D2A1ULL, 21u},
    {0x1ABBFF60D26BA391ULL, 146u}, // R/40-K 高能精确射手步枪 (R/40-K Hot-Shot Marksman Rifle) [代用轮廓: R-63]
    {0x1B00BCA55E364292ULL, 104u}, // GR-8 无后坐力炮弹药包 (变体 2) (GR-8 Recoilless Rifle Ammo Pack)
    {0x1B9AC59697006337ULL, 82u}, // G/SH-39 盾雷 (G/SH-39 Shield)
    {0x1EDB6BB4BECA787EULL, 15u},
    {0x1F76F1CE65EA87B2ULL, 16u},
    {0x20225DEE487C9F5FULL, 175u},
    {0x2099B39874F6EB94ULL, 17u},
    {0x20AAFC3A504D2E5FULL, 172u},
    {0x2152D5147B0AC418ULL, 64u},
    {0x227975F91A9479B0ULL, 178u}, // 狼头火箭筒 (Gjallarhorn)
    {0x232CA5AA2E7C16E3ULL, 175u}, // 混沌无序 (Anarchy / Chaos)
    {0x23EE2B25DE113613ULL, 18u},
    {0x2431028BD338D823ULL, 19u},
    {0x24BB5293D53430A6ULL, 20u},
    {0x255EBC5767D7CEECULL, 113u},
    {0x25AA2FD4643CF4EEULL, 173u}, // FAF-14 飞矛 (FAF-14 Spear)
    {0x26BDDF070C31B275ULL, 100u}, // AC-8 机炮弹药包 (变体 2) (AC-8 Autocannon Ammo Pack)
    {0x26E40437EA275296ULL, 97u},
    {0x274C93633BAB564BULL, 90u}, // 极速指挥棒 (Velocity Baton) [近战棍棒代用轮廓: 9d80f1076bd65c82 CQC-30 眩晕短棍]
    {0x27EE1ED8F6FB6356ULL, 63u},
    {0x295BEB26DC4F8FF1ULL, 57u},
    {0x2968DEBA6D6C2F09ULL, 85u}, // G-11 铁蒺藜 (G-11 Caltrops)
    {0x2A18F81C44A26771ULL, 120u},
    {0x2B255A29AB3F9D8AULL, 135u}, // GL-28 弹链式榴弹发射器 (GL-28 Belt-Fed Grenade Launcher)
    {0x2B28E17FFED05F7CULL, 145u},
    {0x2B3C367B280F4094ULL, 70u},
    {0x2CFC9FFBB92DC519ULL, 21u},
    {0x2D398D1EC35E0838ULL, 36u}, // G-50 寻踪者 (G-50 Seeker)
    {0x2E3C60FB10962672ULL, 22u},
    {0x2E9D0BDC48B09E60ULL, 11u},
    {0x2F67BF9C4F560C02ULL, 177u},
    {0x30061F91AF477F5EULL, 160u},
    {0x3015626AA69F8D4DULL, 115u},
    {0x302A2A727A43CFA4ULL, 23u},
    {0x30BB29C985FAE4B8ULL, 24u},
    {0x31C4DD88C1450282ULL, 182u},
    {0x32BBE2F375DA13C4ULL, 25u},
    {0x347E4A303F9648B0ULL, 26u},
    {0x34B9C310B2840888ULL, 27u},
    {0x3575AABC5F1F9326ULL, 129u},
    {0x35A61296619CC47EULL, 48u},
    {0x35AE2E64523FAA77ULL, 19u}, // PLAS-1 焦土 (PLAS-1 Scorcher)
    {0x35B5AF8B1E859540ULL, 102u}, // FAF-14 飞矛导弹包 (变体 2) (FAF-14 Spear Ammo Pack)
    {0x35F50DEC0EC647C6ULL, 119u}, // B-1 补给背包 (变体) (B-1 Supply Pack)
    {0x3781C27A0009851DULL, 153u}, // LAS-16 镰刀 (LAS-16 Sickle)
    {0x37C29B439B0CE4BBULL, 28u},
    {0x3828E2051AA9E897ULL, 76u}, // S-11 矛枪 (S-11 Speargun)
    {0x39AB99895147A3BFULL, 156u},
    {0x39D0051ECF8B026CULL, 29u},
    {0x3A8770A208B726A4ULL, 30u},
    {0x3B6859DE0E9F5DC8ULL, 31u},
    {0x3C465ED7459AAB04ULL, 32u},
    {0x3C86E871923F3970ULL, 9u},
    {0x3F92BA65EF65CCA9ULL, 16u},
    {0x3F9622906C4B0F07ULL, 33u},
    {0x3FA94F58F596BC0BULL, 33u}, // G-109 海胆 (G-109 Urchin)
    {0x416D053372C4E433ULL, 127u},
    {0x41EAC4A03987FAA0ULL, 69u},
    {0x41F2DEF484634B59ULL, 23u}, // R-40 视界者 (R-40 Sightliner) [精确射手代用轮廓: R-63CS]
    {0x43A58CB89CFA197CULL, 65u}, // M-1000 重装机枪 (M-1000 Maxigun)
    {0x43CB1033961A2276ULL, 161u},
    {0x43E6AA7D0470907CULL, 34u},
    {0x43EB1C3C1A1860E0ULL, 101u},
    {0x443110BD9FC09E0AULL, 50u}, // EAT-17 一次性反坦克 (EAT-17 Expendable Anti-Tank)
    {0x444880F62CA7EAE8ULL, 14u}, // B/FLAM-80 焚燃者 (车载变体) (B/FLAM-80 Cremator)
    {0x44D15B3258B2C325ULL, 35u},
    {0x46183B50961D1328ULL, 26u},
    {0x46333FC9E3D4BD34ULL, 94u}, // G-48 千兆级榴弹 (G-48 Giga Grenade)
    {0x4636768D6335074EULL, 36u},
    {0x46B9E3BE0AE9972EULL, 188u},
    {0x482F153DC3E0DF40ULL, 37u},
    {0x4A76260116B8F806ULL, 50u}, // EAT-17 一次性反坦克 (EAT-17 Expendable Anti-Tank)
    {0x4BA41B6F9F405CC2ULL, 67u},
    {0x4C3BEF8BC16021C9ULL, 38u},
    {0x4C47F37C5C2C89D8ULL, 39u},
    {0x4C786785C79D44E7ULL, 23u},
    {0x4CE9EAB785A79B7BULL, 38u}, // G-6 破片弹 (G-6 Frag)
    {0x4CF9D9B3F6813F52ULL, 165u},
    {0x4D58C77087B774C5ULL, 150u},
    {0x4DBD74F49C8FFC13ULL, 152u},
    {0x4E1853B93BFE38FCULL, 40u},
    {0x4E310B1FE4C52B52ULL, 75u},
    {0x4E4A613EB9BF5C24ULL, 148u},
    {0x4E52F730432CDB1EULL, 162u},
    {0x4EF9A47109239A58ULL, 119u},
    {0x4F749E2EE26F532DULL, 69u},
    {0x4FB0F8C02F55C82BULL, 156u}, // FLAM-66 火炬手 (FLAM-66 Torcher) [代用轮廓: FLAM-40]
    {0x4FB1ED5D22E31ED0ULL, 41u},
    {0x506EB1F978E2ABFAULL, 42u},
    {0x508D6365CDA87343ULL, 59u}, // 薄荷脉冲 (Mint Pulse)
    {0x50B581C091A852F6ULL, 43u},
    {0x516478CA11E4ED80ULL, 44u},
    {0x51F50D6321F52F3DULL, 120u},
    {0x52071F49263415E4ULL, 88u}, // SG-88 中折式霰弹枪 (SG-88 Break-Action Shotgun)
    {0x5283A37B44E43E23ULL, 146u}, // 引力长矛 (Graviton Lance)
    {0x52CDBFBACA3CB397ULL, 90u},
    {0x52DBE6D951E5C495ULL, 45u},
    {0x52E4334E6A128CAFULL, 91u},
    {0x56070F36CFFFA8A8ULL, 15u}, // A/LAS-98 激光哨戒炮 (A/LAS-98 Laser Sentry) [武器家族代用轮廓: LAS-98]
    {0x587878FB76F4B9B1ULL, 184u},
    {0x5990123D142B16CBULL, 62u},
    {0x59C5CA839449B379ULL, 122u},
    {0x5A76F8D776BA3898ULL, 46u},
    {0x5AAE5F36C992CCB3ULL, 47u},
    {0x5B61D11264A43FE6ULL, 48u},
    {0x5C14F27759DD3BE0ULL, 92u}, // G-8 焚身 (G-8 Immolation)
    {0x5C54E81A4AAA31FCULL, 50u},
    {0x5CAF553BA7EA1429ULL, 191u}, // S-11 矛枪 投放舱 (S-11 Speargun Pod)
    {0x5DE8FD02A05B4B0AULL, 84u}, // G-3 烟雾弹 (G-3 Smoke)
    {0x5EBAEA70C0D060B9ULL, 81u},
    {0x5EC80F4F1CDB66CFULL, 123u},
    {0x5ED42BB594A2D295ULL, 49u},
    {0x5F3EC9BDA2BD8553ULL, 168u}, // CQC-20 破门锤 (CQC-20 Breaching Hammer)
    {0x5F41C4DCABE95421ULL, 163u},
    {0x5F9AEAC72B738298ULL, 124u}, // SH-20 防弹护盾 (SH-20 Ballistic Shield)
    {0x5FECAB819F96A3E8ULL, 6u},
    {0x612F1192925142EBULL, 50u},
    {0x615317D300C48763ULL, 51u}, // GL-15 驱逐者 (GL-15 Evictor)
    {0x6339F317E3B31789ULL, 52u},
    {0x678FD804989ADE0EULL, 53u},
    {0x67AC082FF6D142F3ULL, 180u},
    {0x6AD4FA91BB8B62CDULL, 54u},
    {0x6B11FC757618C57EULL, 22u}, // G-12 高爆弹 (G-12 High Explosive)
    {0x6CFCC7F8801A0266ULL, 46u},
    {0x6F8053A1F8E0F7D4ULL, 55u},
    {0x708EA298C82093D0ULL, 133u},
    {0x70EA67DEAE45B9E9ULL, 2u}, // M-105 盟友轻机枪 (M-105 Stalwart)
    {0x71B3E9BBDF44BB9BULL, 56u},
    {0x72170A55A1F37FF1ULL, 52u},
    {0x729A14F4479713BDULL, 57u},
    {0x72F4F4968F5A0CC2ULL, 58u},
    {0x731C19E0B30F79E4ULL, 59u},
    {0x731EE6B49D5A6F12ULL, 60u},
    {0x73B63D637973C7A4ULL, 181u},
    {0x73D84EAAE8C75342ULL, 179u}, // LAS-44 新星 (LAS-44 Nova) [支援激光代用轮廓: weapon:las98lasercannon]
    {0x74E9FB57960A868BULL, 61u},
    {0x752DC3E797C23B45ULL, 62u},
    {0x75816077C139C850ULL, 60u},
    {0x75DF12FBA6937F19ULL, 63u},
    {0x7617642765AC38C7ULL, 12u}, // EAT-411 荡平者 (EAT-411 Leveller)
    {0x7686544F539BB9B7ULL, 72u}, // G-16 冲击弹 (G-16 Impact)
    {0x77C52E494527AA8AULL, 118u}, // B-100 便携地狱火 (B-100 Portable Hellbomb)
    {0x787E77D2F3C85D09ULL, 64u},
    {0x78A8185F63A70795ULL, 14u}, // B/FLAM-80 焚燃者 (B/FLAM-80 Cremator)
    {0x792D5D2A340FD6E6ULL, 45u}, // CQC-42 砍刀 (CQC-42 Machete)
    {0x7B06196E90154C88ULL, 70u},
    {0x7B75E5132FFD4CA6ULL, 58u},
    {0x7E1F76163C667E4BULL, 60u}, // CQC-72 堑壕工具 (CQC-72 Entrenchment Tool) [代用轮廓: CQC-5]
    {0x7E3145A5BAA4B948ULL, 66u},
    {0x7E71404B010B8BB6ULL, 65u},
    {0x7ED0078D2037CD4DULL, 66u},
    {0x7FA006885812A756ULL, 169u},
    {0x7FA1C8F00B2E5938ULL, 67u},
    {0x80932FA0ED6901D3ULL, 50u},
    {0x80F1A156D9FA1E36ULL, 136u},
    {0x821498E29475E391ULL, 149u}, // 埋葬血脉 (Buried Bloodline)
    {0x8248984F3ED06DA7ULL, 68u},
    {0x82B41AA53FED989BULL, 69u},
    {0x8307C1A486543264ULL, 70u},
    {0x831574BADC429337ULL, 71u},
    {0x84354339522C932DULL, 13u},
    {0x8645F167B3C813A2ULL, 153u},
    {0x88C2D09AD85A7C9FULL, 135u}, // GL-28 弹链式榴弹发射器 (GL-28 Belt-Fed Grenade Launcher)
    {0x88F61AFFF48AC8A4ULL, 74u},
    {0x891ADA7D553B69DBULL, 164u},
    {0x897F70D97E28705FULL, 72u},
    {0x89C5493E08CA4207ULL, 99u},
    {0x8A307BD1811A5FE9ULL, 78u},
    {0x8A3B1C294B6391E8ULL, 73u},
    {0x8A9E543022C18092ULL, 171u},
    {0x8ADEFFD2B7242C3EULL, 74u},
    {0x8B25747C1F710B9EULL, 75u},
    {0x8B32B454725BD24CULL, 179u}, // 微观世界 (Microcosm)
    {0x8BE1B939542CAEA8ULL, 184u}, // 雷神机枪 (Thunderlord)
    {0x8D3D52A3B2F19402ULL, 47u},
    {0x8D5C8DF20AE656A8ULL, 76u},
    {0x8DB8B823889324F9ULL, 168u},
    {0x8E325C933E55BF62ULL, 158u}, // G-60 反坦克追踪者 (G-60 Anti-Tank Seeker)
    {0x8E65F41CE36E98D9ULL, 77u},
    {0x8EC3026B5F2E579AULL, 102u}, // FAF-14 飞矛导弹包 (FAF-14 Spear Ammo Pack)
    {0x8FB311AD25233526ULL, 78u},
    {0x90DDC374F4E3D756ULL, 95u},
    {0x91A3DCFF5135FB1CULL, 79u},
    {0x94BD931B5FB4EE95ULL, 42u},
    {0x94C5114EBA59AA21ULL, 184u}, // MG-43 机枪 投放舱 (MG-43 Machine Gun Hellpod)
    {0x94E5122A36EED856ULL, 80u},
    {0x94F9FEF8E3346DF8ULL, 81u},
    {0x953FDBE02FD0770CULL, 82u},
    {0x9571CA51F0DAF35BULL, 28u},
    {0x967ED15E0BAE363BULL, 124u},
    {0x968211C0033DCE64ULL, 59u},
    {0x96AA6CA137F70588ULL, 83u},
    {0x96B951C91DD57C44ULL, 84u},
    {0x96DE9CD50F7306E6ULL, 151u},
    {0x96DFC6542AA22980ULL, 104u},
    {0x989C19C7FA076AC2ULL, 85u},
    {0x992B6F65A5BAB53DULL, 16u}, // SMG/FLAM-34 司炉者 下挂喷火器 [下挂代用轮廓: P-72]
    {0x996FBFA2959CFEF0ULL, 86u},
    {0x99B9C9A7F27F027CULL, 87u},
    {0x9ACE8638421ABC8EULL, 118u},
    {0x9B1A5B66F0D384DDULL, 88u},
    {0x9B75217D8312DD67ULL, 120u}, // B/MD C4背包 (B/MD C4 Pack)
    {0x9C008826A405642AULL, 89u},
    {0x9D80F1076BD65C82ULL, 90u},
    {0x9DDF3FD6BF0196DEULL, 91u},
    {0x9E9AEFA66C2EF5F5ULL, 92u},
    {0x9EB160830321BFD6ULL, 56u},
    {0x9F80D67A12A7E40FULL, 143u},
    {0xA0E691598F32932FULL, 186u},
    {0xA20683199DFC19E8ULL, 134u}, // TM-1 诱饵地雷 (TM-1 Lure Mine)
    {0xA418BCAAAE22DED3ULL, 93u},
    {0xA4BB0A113FFCD1A2ULL, 94u},
    {0xA4E796F84801B40AULL, 126u},
    {0xA5083ADCC3979FD5ULL, 181u}, // 旋转风暴 (Whirling)
    {0xA6A735ACCB4A327FULL, 2u},
    {0xA7B40908445C39CBULL, 95u},
    {0xA7EE1EBF58FCDF1FULL, 87u},
    {0xA7FE7C281969F621ULL, 96u},
    {0xA834B0F9EDFBCBD7ULL, 47u}, // 烈日弹丸 (Sunshot)
    {0xA87F72C1E0CCF73AULL, 97u},
    {0xA8A91EB54892B6B2ULL, 24u},
    {0xA8CFFB316F0B5C5FULL, 37u},
    {0xA955C4EA6F6D4203ULL, 35u},
    {0xAA69A60D74A3EC54ULL, 144u},
    {0xAABE1FC846A6A61FULL, 98u},
    {0xAB6A77032D6639A6ULL, 99u},
    {0xADFC6698BC499B11ULL, 50u}, // EAT-17 一次性反坦克 (EAT-17 Expendable Anti-Tank)
    {0xAF9B683CCB6DDC02ULL, 116u},
    {0xB05F59624BD97C03ULL, 125u}, // 继任者护盾弹链包 (Heir Apparent Shield Pack)
    {0xB0B25E14CEB30609ULL, 59u}, // 全面爆发 (Outbreak Perfected)
    {0xB0F1B354BA1D38D8ULL, 167u},
    {0xB16C9D490AA59B77ULL, 10u}, // MGX-42 子弹风暴 (MGX-42 Bullet Storm)
    {0xB2B5E0D185605F9EULL, 137u},
    {0xB2FDA3D6E36DD6ADULL, 183u}, // 异星噬菌体 (Xenophage)
    {0xB43235DBD493750CULL, 2u},
    {0xB49756795D9B0E68ULL, 121u},
    {0xB4C2ADDB3C18F2ABULL, 108u},
    {0xB56FA3F5510000ABULL, 126u}, // SH-51 定向护盾 (SH-51 Directional Shield)
    {0xB62620AE2CD89F49ULL, 190u},
    {0xB6735F8036EFB9AFULL, 109u},
    {0xB6AFF2195568767FULL, 159u},
    {0xB7791DA91F13488CULL, 176u},
    {0xB80951732A5F58F4ULL, 59u}, // AR-23L “解放者”传承 (AR-23L Liberator Legacy) [解放者家族代用轮廓: AR-23]
    {0xB814EECE17533BC4ULL, 164u}, // AMW-20 尖峰 (AMW-20 Apex) [反器材步枪代用轮廓: weapon:apw1antimaterielrifle]
    {0xB8FEB0CC191C1EF3ULL, 107u},
    {0xB9606C5AAB32C3C2ULL, 2u},
    {0xB96889E0D082D26EULL, 110u},
    {0xB99D067823958C2EULL, 111u},
    {0xB9A60093F06E748DULL, 112u},
    {0xBB4B15B588F974FDULL, 103u},
    {0xBBD57DF3E5B15ED8ULL, 193u},
    {0xBC29613666DF696BULL, 108u},
    {0xBC4C9016A7BA6D00ULL, 127u},
    {0xBDE1F2534280300DULL, 54u}, // P-41 巡察者（变体 2） (P-41 Ombudsman)
    {0xBE70EE0D8D44028EULL, 139u},
    {0xBF4CFD2AEABFB5A4ULL, 55u},
    {0xBFFCB4CD971A8EDAULL, 117u},
    {0xC0096D13BECA05DEULL, 128u},
    {0xC095C3F011CEE04CULL, 129u},
    {0xC12A34F375BD5A87ULL, 61u},
    {0xC28DA712B12E3DFAULL, 114u},
    {0xC41A2C29837D7D42ULL, 130u},
    {0xC4B01B148C6BC791ULL, 181u}, // 继任者机枪 (Heir Apparent)
    {0xC57F85252B7D853BULL, 173u},
    {0xC5C05FCB5747C799ULL, 5u}, // G-123 铝热弹 (G-123 Thermite)
    {0xC700430E7FA49CB1ULL, 131u},
    {0xC780BCD79547DA0FULL, 130u},
    {0xC85F576D5E086147ULL, 154u},
    {0xC87555EED1E9F092ULL, 185u},
    {0xCA4BBEF63C869C18ULL, 148u},
    {0xCA4F3FC268F449D5ULL, 166u},
    {0xCA6E81E2B3E22B18ULL, 189u},
    {0xCB2F401FA0C967B9ULL, 14u}, // B/FLAM-80 焚燃者 别名 (B/FLAM-80 Cremator)
    {0xCB3504D06DB2DF56ULL, 132u},
    {0xCBD5F9036CB1B4CFULL, 133u},
    {0xCC786F6491FE7E65ULL, 147u},
    {0xCCCFFC19F5E5670DULL, 134u},
    {0xCD00BDC1149C2928ULL, 64u},
    {0xCDF28BE026BB7D84ULL, 41u},
    {0xCE063AA33D95A812ULL, 17u},
    {0xCF4D29EEAB9DBE52ULL, 135u},
    {0xCF5F176E0E322BE1ULL, 53u},
    {0xCF8934FF6567A42DULL, 77u},
    {0xD2CF805C547B38EEULL, 136u},
    {0xD323DE60855898ACULL, 111u},
    {0xD53EE03481AE73FDULL, 2u},
    {0xD54B9505C0F72873ULL, 15u},
    {0xD6B1FB05B9109353ULL, 150u}, // P-11 治疗剂手枪 (P-11 Stim Pistol) [代用轮廓: M6C/SOCOM]
    {0xD6D6392B6297ECFEULL, 137u},
    {0xDAB81B0D80B511C7ULL, 25u}, // G-89 烟幕 (G-89 Smokescreen)
    {0xDB922A7AFC42894BULL, 8u}, // G-31 电弧 (G-31 Arc)
    {0xDBB6C961C59FADC1ULL, 149u}, // P/40-K 爆弹手枪 (P/40-K Bolt Pistol) [代用轮廓: P-2]
    {0xDC8B4C5DCF02B3F8ULL, 138u},
    {0xDCD1C835407EF7BAULL, 96u},
    {0xDD42AB9A9CD21040ULL, 139u},
    {0xDD43B25CCB828139ULL, 47u}, // 渎职手炮 (Malfeasance)
    {0xDDDB2910FF2B24E9ULL, 187u}, // MS-11 单兵导弹发射井 (MS-11 Solo Silo)
    {0xDDEE9646723E09D3ULL, 178u},
    {0xDE18775FA447A9BFULL, 187u},
    {0xDE4CC1160D463BE5ULL, 140u},
    {0xDF61026A8E425E51ULL, 59u}, // 赫沃斯托夫 (Khvostov 7G-0X)
    {0xDFC8B9519169B67AULL, 113u}, // AX/AR-23 “护卫犬” (变体 2) (AX/AR-23 Guard Dog)
    {0xE1EBFA9B2CA0963CULL, 141u},
    {0xE1F5B60033497830ULL, 142u},
    {0xE24A828C83F5CC4EULL, 143u},
    {0xE2C9F41F2F6944D2ULL, 144u},
    {0xE3B6AEDD07FCB464ULL, 83u},
    {0xE5796355A8FD67E0ULL, 31u},
    {0xE60AE045E0090F4CULL, 100u},
    {0xE6D932BE83729076ULL, 110u},
    {0xE75CD68E858A12ACULL, 106u},
    {0xE7F65BC67E9AD6ACULL, 145u},
    {0xE819876FCF697178ULL, 164u}, // 云霄打击 (Cloudstrike)
    {0xE85E623F93F96FB3ULL, 60u}, // CQC-72 堑壕工具 (CQC-72 Entrenchment Tool) [代用轮廓: CQC-5]
    {0xE88A5AA58ABB9D81ULL, 113u}, // AX/AR-23 “护卫犬” (变体 3) (AX/AR-23 Guard Dog)
    {0xE8D5F49AD7780E54ULL, 68u},
    {0xE8E06C3E30D3E19DULL, 146u},
    {0xE90F771A36FB441EULL, 174u},
    {0xE91F569C2AD8AF01ULL, 112u},
    {0xE9A9ED09FA784042ULL, 147u},
    {0xEA7B94FC7317EBF7ULL, 148u},
    {0xEA8DB749083C9F79ULL, 149u},
    {0xEB725C39FC38B87CULL, 20u}, // G-13 燃烧冲击弹 (G-13 Incendiary Impact)
    {0xEB95609DCBAD53FEULL, 167u},
    {0xEE4C107B941AB7F4ULL, 49u}, // G/40-K 热熔地雷 (G/40-K Melta Mine)
    {0xEEA5E3CEF1E12C14ULL, 19u},
    {0xEEFB4141E2B83C75ULL, 150u},
    {0xF014CED110BDA2BCULL, 151u},
    {0xF0338468DCDB6A6CULL, 23u}, // R-72 审查官 (R-72 Censor) [精确射手代用轮廓: R-63CS]
    {0xF08F99763666D621ULL, 152u},
    {0xF0D54F530316A826ULL, 153u},
    {0xF192966A03AD746DULL, 154u},
    {0xF32EAC08EC23DB5DULL, 155u},
    {0xF49227A0630A3F7FULL, 71u},
    {0xF5C67AED5CB5ACA0ULL, 124u}, // SH-20 防弹护盾 (SH-20 Ballistic Shield)
    {0xF61D0F1DF7FAFC44ULL, 156u},
    {0xF652211CD0A7D473ULL, 157u},
    {0xF7297A01C1B88A7FULL, 158u},
    {0xF7B35A9C5AE340B6ULL, 39u}, // K-2 飞刀 (K-2 Throwing Knife)
    {0xF8DB4613B34DDCB1ULL, 19u}, // 独唱团 (Choir of One)
    {0xF992CE97577C8A7FULL, 80u},
    {0xFB3A19078694708AULL, 86u},
    {0xFB7EA60822D71315ULL, 159u},
    {0xFBE75EC44E7C9A50ULL, 187u},
    {0xFC13460592CA79AAULL, 128u}, // MS-11 单兵导弹发射井定位遥控器 (MS-11 Solo Silo Targeting Remote)
    {0xFCC002D6FF63461FULL, 160u},
    {0xFCD8A6E67EAC635AULL, 18u},
    {0xFDE262593307CA2FULL, 179u},
    {0xFE3B29B2CFA63F9BULL, 131u},
    {0xFE83A951448DDFD3ULL, 161u},
};

struct CatalogNameEntry {
    std::uint64_t item_hash;
    const char*   name_zh;
    const char*   name_en;
};

inline constexpr std::size_t kCatalogNameEntryCount = 101u;
inline constexpr CatalogNameEntry kCatalogNameMap[kCatalogNameEntryCount] = {
    {0x006E44327BB953FEULL, "GL-15 驱逐者", "GL-15 Evictor"},
    {0x0080869506299773ULL, "G-23 眩晕弹", "G-23 Stun"},
    {0x027DEC442CC26A90ULL, "P-44 迷雾", "P-44 Mist"},
    {0x02CD7321CD8445F5ULL, "AR/GL-21 幺二 下挂榴弹发射器", "AR/GL-21 One-Two (grenade launcher)"},
    {0x03F31CAF3A7D8F4EULL, "G-142 烟花术", "G-142 Pyrotech"},
    {0x0416984F4922757BULL, "G-4 毒气榴弹", "G-4 Gas"},
    {0x04653AB33F3FFB44ULL, "G-10 燃烧弹", "G-10 Incendiary"},
    {0x0736BEE2D6328726ULL, "EXO-51 伐木者 喷火武器", "EXO-51 Lumberer Exosuit: Left arm"},
    {0x075B19B068FB1045ULL, "G-7 菠萝", "G-7 Pineapple"},
    {0x085C1EDB038EC24EULL, "M-102 快速侦查载具 车载重机枪", "M-102 Gunner FRV: Gun"},
    {0x0949EEB3DC920324ULL, "AMW-20 尖峰弹药包", "AMW-20 Apex Ammo Pack"},
    {0x0A55E504092B981DULL, "战地医疗支援背包", "Medic Backpack"},
    {0x14368DC8784220B0ULL, "TED-63 炸药", "TED-63 Dynamite"},
    {0x15F48049A6EE1C39ULL, "GL-52 缓和使者", "GL-52 De-Escalator"},
    {0x1980D92B619FF5FEULL, "E/MG-101 重机枪部署支架 (激光)", "LAS-98 Laser Cannon (crewed mount)"},
    {0x1ABBFF60D26BA391ULL, "R/40-K 高能精确射手步枪", "R/40-K Hot-Shot Marksman Rifle"},
    {0x1B00BCA55E364292ULL, "GR-8 无后坐力炮弹药包", "GR-8 Recoilless Rifle Ammo Pack"},
    {0x1B9AC59697006337ULL, "G/SH-39 盾雷", "G/SH-39 Shield"},
    {0x227975F91A9479B0ULL, "狼头火箭筒", "Gjallarhorn"},
    {0x232CA5AA2E7C16E3ULL, "混沌无序", "Anarchy / Chaos"},
    {0x25AA2FD4643CF4EEULL, "FAF-14 飞矛", "FAF-14 Spear"},
    {0x26BDDF070C31B275ULL, "AC-8 机炮弹药包", "AC-8 Autocannon Ammo Pack"},
    {0x274C93633BAB564BULL, "极速指挥棒", "Velocity Baton"},
    {0x2968DEBA6D6C2F09ULL, "G-11 铁蒺藜", "G-11 Caltrops"},
    {0x2B255A29AB3F9D8AULL, "GL-28 弹链式榴弹发射器", "GL-28 Belt-Fed Grenade Launcher"},
    {0x2D398D1EC35E0838ULL, "G-50 寻踪者", "G-50 Seeker"},
    {0x35AE2E64523FAA77ULL, "PLAS-1 焦土", "PLAS-1 Scorcher"},
    {0x35B5AF8B1E859540ULL, "FAF-14 飞矛导弹包", "FAF-14 Spear Ammo Pack"},
    {0x35F50DEC0EC647C6ULL, "B-1 补给背包", "B-1 Supply Pack"},
    {0x372481E910C05A76ULL, "战术摄像机", "Tactical Video Camera"},
    {0x3781C27A0009851DULL, "LAS-16 镰刀", "LAS-16 Sickle"},
    {0x3828E2051AA9E897ULL, "S-11 矛枪", "S-11 Speargun"},
    {0x3FA94F58F596BC0BULL, "G-109 海胆", "G-109 Urchin"},
    {0x41F2DEF484634B59ULL, "R-40 视界者", "R-40 Sightliner"},
    {0x43A58CB89CFA197CULL, "M-1000 重装机枪", "M-1000 Maxigun"},
    {0x443110BD9FC09E0AULL, "EAT-17 一次性反坦克", "EAT-17 Expendable Anti-Tank"},
    {0x444880F62CA7EAE8ULL, "B/FLAM-80 焚燃者", "B/FLAM-80 Cremator"},
    {0x46333FC9E3D4BD34ULL, "G-48 千兆级榴弹", "G-48 Giga Grenade"},
    {0x4A76260116B8F806ULL, "EAT-17 一次性反坦克", "EAT-17 Expendable Anti-Tank"},
    {0x4CE9EAB785A79B7BULL, "G-6 破片弹", "G-6 Frag"},
    {0x4FB0F8C02F55C82BULL, "FLAM-66 火炬手", "FLAM-66 Torcher"},
    {0x508D6365CDA87343ULL, "薄荷脉冲", "Mint Pulse"},
    {0x52071F49263415E4ULL, "SG-88 中折式霰弹枪", "SG-88 Break-Action Shotgun"},
    {0x5283A37B44E43E23ULL, "引力长矛", "Graviton Lance"},
    {0x56070F36CFFFA8A8ULL, "A/LAS-98 激光哨戒炮", "A/LAS-98 Laser Sentry"},
    {0x5C14F27759DD3BE0ULL, "G-8 焚身", "G-8 Immolation"},
    {0x5DE8FD02A05B4B0AULL, "G-3 烟雾弹", "G-3 Smoke"},
    {0x5F3EC9BDA2BD8553ULL, "CQC-20 破门锤", "CQC-20 Breaching Hammer"},
    {0x5F9AEAC72B738298ULL, "SH-20 防弹护盾", "SH-20 Ballistic Shield"},
    {0x615317D300C48763ULL, "GL-15 驱逐者", "GL-15 Evictor"},
    {0x6B11FC757618C57EULL, "G-12 高爆弹", "G-12 High Explosive"},
    {0x70EA67DEAE45B9E9ULL, "M-105 盟友轻机枪", "M-105 Stalwart"},
    {0x73D84EAAE8C75342ULL, "LAS-44 新星", "LAS-44 Nova"},
    {0x7617642765AC38C7ULL, "EAT-411 荡平者", "EAT-411 Leveller"},
    {0x7686544F539BB9B7ULL, "G-16 冲击弹", "G-16 Impact"},
    {0x77C52E494527AA8AULL, "B-100 便携地狱火", "B-100 Portable Hellbomb"},
    {0x78A8185F63A70795ULL, "B/FLAM-80 焚燃者", "B/FLAM-80 Cremator"},
    {0x792D5D2A340FD6E6ULL, "CQC-42 砍刀", "CQC-42 Machete"},
    {0x7E1F76163C667E4BULL, "CQC-72 堑壕工具", "CQC-72 Entrenchment Tool"},
    {0x821498E29475E391ULL, "埋葬血脉", "Buried Bloodline"},
    {0x88C2D09AD85A7C9FULL, "GL-28 弹链式榴弹发射器", "GL-28 Belt-Fed Grenade Launcher"},
    {0x8B32B454725BD24CULL, "微观世界", "Microcosm"},
    {0x8BE1B939542CAEA8ULL, "雷神机枪", "Thunderlord"},
    {0x8E325C933E55BF62ULL, "G-60 反坦克追踪者", "G-60 Anti-Tank Seeker"},
    {0x8EC3026B5F2E579AULL, "FAF-14 飞矛导弹包", "FAF-14 Spear Ammo Pack"},
    {0x992B6F65A5BAB53DULL, "SMG/FLAM-34 司炉者 下挂喷火器", "SMG/FLAM-34 Stoker (underbarrel flamer)"},
    {0x9B75217D8312DD67ULL, "B/MD C4背包", "B/MD C4 Pack"},
    {0xA20683199DFC19E8ULL, "TM-1 诱饵地雷", "TM-1 Lure Mine"},
    {0xA5083ADCC3979FD5ULL, "旋转风暴", "Whirling"},
    {0xA834B0F9EDFBCBD7ULL, "烈日弹丸", "Sunshot"},
    {0xADFC6698BC499B11ULL, "EAT-17 一次性反坦克", "EAT-17 Expendable Anti-Tank"},
    {0xB05F59624BD97C03ULL, "继任者护盾弹链包", "Heir Apparent Shield Pack"},
    {0xB0B25E14CEB30609ULL, "全面爆发", "Outbreak Perfected"},
    {0xB16C9D490AA59B77ULL, "MGX-42 子弹风暴", "MGX-42 Bullet Storm"},
    {0xB2FDA3D6E36DD6ADULL, "异星噬菌体", "Xenophage"},
    {0xB56FA3F5510000ABULL, "SH-51 定向护盾", "SH-51 Directional Shield"},
    {0xB80951732A5F58F4ULL, "AR-23L “解放者”传承", "AR-23L Liberator Legacy"},
    {0xB814EECE17533BC4ULL, "AMW-20 尖峰", "AMW-20 Apex"},
    {0xB9C209B4F99B5335ULL, "AR-11 仲裁者 下挂霰弹", "AR-11 Arbitrator (underbarrel shotgun)"},
    {0xBDE1F2534280300DULL, "P-41 巡察者（变体 2）", "P-41 Ombudsman (variant 2)"},
    {0xC4B01B148C6BC791ULL, "继任者机枪", "Heir Apparent"},
    {0xC5C05FCB5747C799ULL, "G-123 铝热弹", "G-123 Thermite"},
    {0xCB2F401FA0C967B9ULL, "B/FLAM-80 焚燃者", "B/FLAM-80 Cremator"},
    {0xD6B1FB05B9109353ULL, "P-11 治疗剂手枪", "P-11 Stim Pistol"},
    {0xDAB81B0D80B511C7ULL, "G-89 烟幕", "G-89 Smokescreen"},
    {0xDB922A7AFC42894BULL, "G-31 电弧", "G-31 Arc"},
    {0xDBB6C961C59FADC1ULL, "P/40-K 爆弹手枪", "P/40-K Bolt Pistol"},
    {0xDD43B25CCB828139ULL, "渎职手炮", "Malfeasance"},
    {0xDDDB2910FF2B24E9ULL, "MS-11 单兵导弹发射井", "MS-11 Solo Silo"},
    {0xDF61026A8E425E51ULL, "赫沃斯托夫", "Khvostov 7G-0X"},
    {0xDFC8B9519169B67AULL, "AX/AR-23 “护卫犬”", "AX/AR-23 Guard Dog"},
    {0xE819876FCF697178ULL, "云霄打击", "Cloudstrike"},
    {0xE85E623F93F96FB3ULL, "CQC-72 堑壕工具", "CQC-72 Entrenchment Tool"},
    {0xE88A5AA58ABB9D81ULL, "AX/AR-23 “护卫犬”", "AX/AR-23 Guard Dog"},
    {0xEB725C39FC38B87CULL, "G-13 燃烧冲击弹", "G-13 Incendiary Impact"},
    {0xEE4C107B941AB7F4ULL, "G/40-K 热熔地雷", "G/40-K Melta Mine"},
    {0xF0338468DCDB6A6CULL, "R-72 审查官", "R-72 Censor"},
    {0xF5C67AED5CB5ACA0ULL, "SH-20 防弹护盾", "SH-20 Ballistic Shield"},
    {0xF7B35A9C5AE340B6ULL, "K-2 飞刀", "K-2 Throwing Knife"},
    {0xF8DB4613B34DDCB1ULL, "独唱团", "Choir of One"},
    {0xFC13460592CA79AAULL, "MS-11 单兵导弹发射井定位遥控器", "MS-11 Solo Silo Targeting Remote"},
};

// 编译期严格升序、零重复与图集索引越界守护
consteval bool ValidateCompleteGunCatalog() noexcept {
    for (std::size_t i = 0u; i < kCompleteItemHashCount; ++i) {
        if (kCompleteItemHashMap[i].icon_index >= kMaxEquipmentAtlasIconCount) {
            return false;
        }
        if (i > 0u && kCompleteItemHashMap[i - 1u].item_hash >= kCompleteItemHashMap[i].item_hash) {
            return false;
        }
    }
    for (std::size_t i = 1u; i < kCatalogNameEntryCount; ++i) {
        if (kCatalogNameMap[i - 1u].item_hash >= kCatalogNameMap[i].item_hash) {
            return false;
        }
    }
    return true;
}
static_assert(ValidateCompleteGunCatalog(), "complete_gun_catalog.hpp 哈希表必须严格升序无重复且 icon_index < 194");

[[nodiscard]] inline std::int32_t LookupExactIconIndex(std::uint64_t item_hash) noexcept {
    if (item_hash == 0ULL) return -1;
    const auto* b = kCompleteItemHashMap;
    const auto* e = kCompleteItemHashMap + kCompleteItemHashCount;
    const auto* it = std::lower_bound(b, e, item_hash,
        [](const ExactHashIconEntry& x, std::uint64_t k) noexcept { return x.item_hash < k; });
    return (it != e && it->item_hash == item_hash) ? static_cast<std::int32_t>(it->icon_index) : -1;
}

[[nodiscard]] inline const char* LookupCatalogNameZh(std::uint64_t item_hash) noexcept {
    if (item_hash == 0ULL) return nullptr;
    const auto* b = kCatalogNameMap;
    const auto* e = kCatalogNameMap + kCatalogNameEntryCount;
    const auto* it = std::lower_bound(b, e, item_hash,
        [](const CatalogNameEntry& x, std::uint64_t k) noexcept { return x.item_hash < k; });
    return (it != e && it->item_hash == item_hash) ? it->name_zh : nullptr;
}

[[nodiscard]] inline const char* LookupCatalogNameEn(std::uint64_t item_hash) noexcept {
    if (item_hash == 0ULL) return nullptr;
    const auto* b = kCatalogNameMap;
    const auto* e = kCatalogNameMap + kCatalogNameEntryCount;
    const auto* it = std::lower_bound(b, e, item_hash,
        [](const CatalogNameEntry& x, std::uint64_t k) noexcept { return x.item_hash < k; });
    return (it != e && it->item_hash == item_hash) ? it->name_en : nullptr;
}

} // namespace icefeather::textures::complete_catalog

#endif // ICEFEATHER_RENDER_COMPLETE_GUN_CATALOG_HPP_
