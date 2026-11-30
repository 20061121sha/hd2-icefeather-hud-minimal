#pragma once
#ifndef ICEFEATHER_CORE_HUD_SPEC_CONSTANTS_HPP_
#define ICEFEATHER_CORE_HUD_SPEC_CONSTANTS_HPP_

// ============================================================================
// Icefeather HUD Minimal (C++20) — Core Kill / Proximity Spec Constants
// File: src/core/hud_spec_constants.hpp
//
// Self-contained compile-time constants for heavy/boss enemy classification,
// commander exclusions, and MVP evaluation cadence.
// ============================================================================

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace icefeather::spec {

namespace kill {

// Commander variants excluded from heavy-kill tally despite high HP
inline constexpr std::uint64_t kHashBroodCommander = 0xD522FD4748D443A5ULL;
inline constexpr std::uint64_t kHashAlphaCommander = 0xF79CD8BB654397DFULL;

inline constexpr float         kHeavyEnemyMinMaxHealth    = 900.0f;
inline constexpr std::uint32_t kHeavyKillWeightPerUnit    = 1U;
inline constexpr std::size_t   kMvpMinSquadPlayers        = 2U;
inline constexpr float         kMvpRefreshIntervalSeconds = 10.0f;

[[nodiscard]] constexpr bool IsCommanderExcludedFromHeavy(std::uint64_t unit_hash) noexcept {
    return unit_hash == kHashBroodCommander || unit_hash == kHashAlphaCommander;
}

} // namespace kill

namespace proximity {

inline constexpr std::uint64_t kHashBossBileTitan        = 0x9E2E17F2CCCCAFDDULL;
inline constexpr std::uint64_t kHashBossSporeBileTitan   = 0xEF04CB84D097A497ULL;
inline constexpr std::uint64_t kHashBossHiveLord         = 0xD465D9C7F77A07CBULL;
inline constexpr std::uint64_t kHashBossFactoryStrider   = 0xD37E8D120D2836E3ULL;
inline constexpr std::uint64_t kHashBossJammerStrider    = 0x30F2DEE2333F227AULL;
inline constexpr std::uint64_t kHashBossVoxEngineVariant = 0xBC242702FB46B7E7ULL;

inline constexpr std::array<std::uint64_t, 6> kBossEnemyHashes = {{
    kHashBossBileTitan,
    kHashBossSporeBileTitan,
    kHashBossHiveLord,
    kHashBossFactoryStrider,
    kHashBossJammerStrider,
    kHashBossVoxEngineVariant,
}};

struct ProximityEnemyEntry {
    std::uint64_t    unit_hash;
    bool             is_boss;
    bool             default_enabled;
    std::string_view cn_name;
    std::string_view faction;
};

inline constexpr std::array<ProximityEnemyEntry, 35> kWhitelistEnemies = {{
    // Terminids
    {0x9E2E17F2CCCCAFDDULL, true,  true, "吐酸泰坦",         "虫族"},
    {0xEF04CB84D097A497ULL, true,  true, "孢裂吐酸泰坦",     "虫族"},
    {0xD465D9C7F77A07CBULL, true,  true, "虫巢领主",         "虫族"},
    {0x1A7FCDFF98C664B0ULL, false, true, "强袭虫",           "虫族"},
    {0x3AFF5FD7D5450B99ULL, false, true, "巨兽强袭虫",       "虫族"},
    {0xA05BD1EC67B3AC4CULL, false, true, "巨兽强袭虫 MK2",   "虫族"},
    {0x0AB7B92B131C228CULL, false, true, "爆裂强袭虫",       "虫族"},
    {0x6B202392F4AB605EULL, false, true, "孢子强袭虫",       "虫族"},
    {0xDCF8E74212FBEE3BULL, false, true, "穿刺虫",           "虫族"},
    {0xF79CD8BB654397DFULL, false, true, "阿尔法指挥官",     "虫族"},
    {0xD522FD4748D443A5ULL, false, true, "虫族指挥官",       "虫族"},
    {0xF540CA9D9D4A422EULL, false, true, "隐身追踪虫",       "虫族"},
    // Illuminate
    {0x965EAE5A51ACDD4AULL, false, true, "收割者机甲",       "光能"},
    {0xD63FCBFF0851B7AFULL, false, true, "收割者机甲 MK2",   "光能"},
    {0xF22D027B37BEF107ULL, false, true, "利维坦",           "光能"},
    // Automatons
    {0xD37E8D120D2836E3ULL, true,  true, "移动工厂",         "机器人"},
    {0x30F2DEE2333F227AULL, true,  true, "干扰移动工厂",     "机器人"},
    {0xBC242702FB46B7E7ULL, true,  true, "噪轰引擎变体",     "机器人"},
    {0x96BA14C9EBB49CE1ULL, false, true, "巨型抹煞者(无畏)", "机器人"},
    {0x3E0537D606438FEAULL, false, true, "巨型炙炎者(火无畏)", "机器人"},
    {0x6DAB2EADF5D8B692ULL, false, true, "巨型烈焰轰炸者",   "机器人"},
    {0x137988CEA16458F7ULL, false, true, "巨型碾压者",       "机器人"},
    {0x1E66EE1F6F7FD00EULL, false, true, "巨型歼灭者",       "机器人"},
    {0x32CDEADA234FB8DFULL, false, true, "喷气旅巨型碾压者", "机器人"},
    {0xE44EC9F9B3FE1D2AULL, false, true, "喷气旅巨型炙炎者", "机器人"},
    {0x53D8919D7B8ABD67ULL, false, true, "湮灭坦克",         "机器人"},
    {0x31BAE74D2F064D8DULL, false, true, "湮灭坦克 MK2",     "机器人"},
    {0xC6449FFD9EA3779CULL, false, true, "粉碎防空坦克",     "机器人"},
    {0x63DF3D07B7424588ULL, false, true, "铁幕火箭坦克",     "机器人"},
    {0x5D142C3A73EBC634ULL, false, true, "铁幕导弹坦克变体", "机器人"},
    {0x2CF3488C4845F8BDULL, false, true, "重型加农炮塔",     "机器人"},
    {0xABDB2E2A0479D8CAULL, false, true, "重型加农炮塔 MK2", "机器人"},
    {0x282EB766C1FFA6A1ULL, false, true, "武装炮艇",         "机器人"},
    {0xEF570293245A17C2ULL, false, true, "战争纵步者",       "机器人"},
    {0xFD5247653C897803ULL, false, true, "未知重型单位",     "通用"},
}};

[[nodiscard]] constexpr bool IsBossEnemyHash(std::uint64_t unit_hash) noexcept {
    for (const auto h : kBossEnemyHashes) {
        if (h == unit_hash) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] constexpr const ProximityEnemyEntry* FindProximityEnemy(std::uint64_t unit_hash) noexcept {
    for (const auto& entry : kWhitelistEnemies) {
        if (entry.unit_hash == unit_hash) {
            return &entry;
        }
    }
    return nullptr;
}

} // namespace proximity

} // namespace icefeather::spec

#endif // ICEFEATHER_CORE_HUD_SPEC_CONSTANTS_HPP_
