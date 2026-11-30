// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: src/readers/world_enemies_reader.cpp
// 模块: 敌人 SOA 批量扫描 / 主相机 ViewProjection / 全敌种击杀明细 / P1~P4 双 MVP
//
// 证据分级说明：
//   [A] 已针对 Build b26568081 目标布局逐条核对；
//   [H] 假设，代码中均带自检或回退，失败时自动关闭对应 3D 标记。
//
// 安全红线：
//   - 所有引擎内存读取 100% 走 safe_mem::SafeRead / SafeReadMemory / SafeReadPtr /
//     SafeReadGameGlobalPtr，零裸指针解引用、零引擎函数调用；
//   - 所有哈希探测与遍历循环均有明确上限，运行期零动态堆分配。
// ============================================================================

#include "readers/world_enemies_reader.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>

#include "core/safe_mem.hpp"
#include "readers/squad_reader.hpp"
#include "core/entity_catalog.hpp"
#include "core/hud_spec_constants.hpp"

namespace icefeather {
namespace {

namespace field {

// --- HealthComponent (*0x02CE1838) [A] ---
// 0x0939259: r12d = [rcx+0x1010] (容量)；0x092CFE7..0x092D01C: +0x1048 / +0x1058 / +0x1060 SOA
constexpr std::uintptr_t kHealthCapacity      = 0x1010u;
constexpr std::uintptr_t kHealthActiveCount   = 0x1020u;
constexpr std::uintptr_t kHealthDescArray     = 0x1048u;
constexpr std::uintptr_t kHealthRuntimeArray  = 0x1058u;
constexpr std::uintptr_t kHealthExtArray      = 0x1060u;
constexpr std::size_t    kRuntimeStride       = 0x1B8u; // 440 字节
constexpr std::size_t    kExtStride           = 0x1Cu;  // 28 字节
constexpr std::size_t    kRuntimeHpOff        = 0x14u;  // int32 当前 HP
constexpr std::size_t    kRuntimeDeathOff     = 0x19Cu; // uint32 死亡阶段（>= 2 视为死亡）
constexpr std::size_t    kExtMaxHpOff         = 0x14u;  // int32 最大 HP

struct EntityDescriptorRaw {
    std::uint64_t type_hash;
    std::uint32_t entity_id;
    std::uint32_t unit_ref;
    std::uint32_t network_id;
    std::uint32_t flags;
};
static_assert(sizeof(EntityDescriptorRaw) == 24, "EntityDescriptorRaw 必须为 24 字节");

// --- CameraManager (*0x02E287D0) [A] ---
// +0x00 = CameraObject* (+0x28 nearClip, +0x34 real VFOV rad)
// +0x0C = 4x4 row-major world pose (rows 0..3)
constexpr std::uintptr_t kCamObjPtr           = 0x00u;
constexpr std::uintptr_t kCamPoseRows         = 0x0Cu;
constexpr std::uintptr_t kCamObjNearClipOff   = 0x28u;
constexpr std::uintptr_t kCamObjVfovOff       = 0x34u;

// --- FactionComponent (*0x02CE1E78) [A] ---
// +0x12078 为 uint32_t[] (stride = 4 B)
// 注: 大于 65535 的结构体偏移用十进制书写避免静态 RVA 扫描误判
constexpr std::uintptr_t kFactionEntityMap    = 73808u; // +0x12050 EcsEntityHashMap
constexpr std::uintptr_t kFactionRowsArray    = 73848u; // +0x12078 uint32_t[] rows* (stride = 4 B)
constexpr std::size_t    kFactionRowStride    = 4u;     // 4 B 严格步长（uint32_t 阵营值）
constexpr std::uint32_t  kFactionSuperEarth   = 1u;     // 1 = 超级地球/友方
constexpr std::uint32_t  kFactionTerminid     = 2u;     // 2 = 虫族
constexpr std::uint32_t  kFactionIlluminate   = 4u;     // 4 = 光能族
constexpr std::uint32_t  kFactionAutomaton    = 8u;     // 8 = 机器人
constexpr std::uint32_t  kFactionMaxDenseIdx  = 65536u;

// --- CorpseComponent (*0x02CE1AD8) [A] ---
// CorpseComponent 槽位布局 (Build b26568081)
constexpr std::uintptr_t kCorpseCount         = 0x18u;
constexpr std::uintptr_t kCorpseRowsArray     = 0x48u;
constexpr std::size_t    kCorpseRowStride     = 0x48u;  // 72 B
constexpr std::size_t    kCorpseSourceEidOff  = 0x3Cu;  // uint32_t 源实体 ID
constexpr std::uint32_t  kCorpseMaxScan       = 512u;
static_assert(kCorpseMaxScan == WorldEnemiesReader::kMaxCorpseScan,
              "kCorpseMaxScan 必须与 WorldEnemiesReader::kMaxCorpseScan 一致");

// --- PlayerManager (*0x02CE1618) 与 LocalUser (*0x02E38228) [A] ---
constexpr std::uintptr_t kPmCount             = 0x84u;
constexpr std::uintptr_t kPmInlineFlag        = 0x88u;
constexpr std::uintptr_t kPmDescriptors       = 0xE8u;
constexpr std::uintptr_t kPmPeersBase         = 0x2C8u;
constexpr std::size_t    kPmPeerStride        = 0x38u;
constexpr std::uintptr_t kLuSlotCount         = 0x16390u;
constexpr std::uintptr_t kLuSlotRows          = 0x16398u;
constexpr std::size_t    kLuSlotRowStride     = 0x20u;
constexpr std::uintptr_t kLuSlotIndexOff      = 0x14u;

// --- ScoreManager (*0x02CE1CA0) [A] ---
constexpr std::uintptr_t kScoreEntityMap      = 0x37D58u;
constexpr std::uintptr_t kScoreTableBase      = 0x37D98u;
constexpr std::size_t    kScoreTableStride    = 0x28u;
constexpr std::uintptr_t kScoreDealersPtr     = 0x18u;
constexpr std::size_t    kScoreDealerCount    = 64u;
constexpr std::size_t    kScoreDealerStride   = 0x148u;
constexpr std::size_t    kScoreDealerItems    = 16u;
constexpr std::size_t    kScoreItemStride     = 20u;

// --- helldivers2.exe UnitStorage [A] ---
constexpr std::uintptr_t kUsObjects           = 0x88u;
constexpr std::uintptr_t kUsCount             = 0x98u;
constexpr std::uintptr_t kUsGenerations       = 0xA0u;
constexpr std::uintptr_t kUnitHandleWitness   = 0x08u; // *(uint32_t*)(unit_obj + 0x08) == unit_ref
constexpr std::uintptr_t kUnitPoses           = 0x88u;
constexpr std::uintptr_t kPoseTranslation     = 0x30u;

} // namespace field

constexpr std::uint64_t kAvatarTypeHash         = 0x4D1C334D294DFA97ULL;
constexpr std::uint64_t kHashBileTitan          = 0x9E2E17F2CCCCAFDDULL; // enemy_01 虫族 · 吐酸泰坦
constexpr std::uint64_t kHashLeviathan          = 0xF22D027B37BEF107ULL; // enemy_15 光能族 · 利维坦
constexpr std::uint64_t kHashLeviathanVariant   = 0xF22D027B37BEEBAAULL; // 内置目录同款利维坦变体
constexpr std::uint64_t kHashHarvesterMk1       = 0x965EAE5A51ACDD4AULL; // enemy_16 光能族 · 收割者机甲
constexpr std::uint64_t kHashHarvesterMk2       = 0xD63FCBFF0851B7AFULL; // enemy_17 光能族 · 收割者机甲 MK2
constexpr std::uint64_t kHashHarvesterVariant3  = 0xBB2984B9B83EBFD1ULL; // 内置目录第 3 款 Harvester 重型变体
constexpr std::uint64_t kHashVoxEngine          = 0xBC242702FB46B7E7ULL; // enemy_18 机器人 · 噪轰引擎
constexpr std::uint64_t kHashVoxEngineVariant   = 0xBC242702FB46BD78ULL; // 内置目录噪轰引擎额外哈希
constexpr std::uint64_t kHashDragonroach        = 0x960B48A421A3FAAAULL; // shodan_zh 实锤 · 蟑龙 (Dragonroach)

[[nodiscard]] constexpr bool IsBossThreatHash(std::uint64_t h) noexcept {
    if (spec::proximity::IsBossEnemyHash(h)) {
        return true;
    }
    switch (h) {
        case kHashBileTitan:        // 吐酸泰坦
        case 0xEF04CB84D097A497ULL: // 孢裂吐酸泰坦
        case 0xD465D9C7F77A07CBULL: // 虫巢领主 / 霸王虫
        case kHashLeviathan:        // 利维坦 (enemy_15)
        case kHashLeviathanVariant: // 利维坦 (内置目录变体)
        case 0xD37E8D120D2836E3ULL: // 移动工厂
        case 0x30F2DEE2333F227AULL: // 干扰移动工厂
        case kHashVoxEngine:        // 噪轰引擎 (enemy_18)
        case kHashVoxEngineVariant: // 噪轰引擎 (b26568081 额外哈希)
        case kHashDragonroach:      // 蟑龙 (Dragonroach)
            return true;
        default:
            return false;
    }
}

constexpr float kAnchorLiftHeavy  = 2.0f;
constexpr float kAnchorLiftApex   = 5.0f;
constexpr float kAnchorLiftFlying = 0.0f;

constexpr float        kNoThreatDistance              = 9999.0f;
constexpr double       kMvpRefreshSec                 = static_cast<double>(spec::kill::kMvpRefreshIntervalSeconds);
constexpr double       kMvpShowSec                    = 10.0;
constexpr double       kMvpFreshStatsGraceSec         = 0.8;
constexpr double       kPendingDeathTimeoutSec        = 1.5;
constexpr double       kSoloScoreWaitSec              = 0.35;
constexpr double       kConfirmedCreditTtlSec         = 1.5;
constexpr double       kBaselineRefreshSec            = 1.0;
constexpr double       kNearbyCountIntervalSec        = 0.5;
constexpr double       kCachedThreatPosFailTimeoutSec = 0.05;
constexpr std::uint8_t kCachedThreatPosFailMaxFrames  = 3u;

std::atomic<std::uintptr_t> g_mock_exe_base{0u};
std::atomic<std::uintptr_t> g_cached_exe_base{0u};
std::atomic<bool>           g_exe_checked{false};

[[nodiscard]] double NowSeconds() noexcept {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

[[nodiscard]] bool IsFinite3(const float (&v)[3]) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

[[nodiscard]] float Dot3(const float* a, const float* b) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

[[nodiscard]] float DistanceSq3(const float (&a)[3], const float (&b)[3]) noexcept {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

[[nodiscard]] float Distance3(const float (&a)[3], const float (&b)[3]) noexcept {
    return std::sqrt(DistanceSq3(a, b));
}

template <std::size_t N>
void CopyUtf8(char (&dst)[N], const char* src) noexcept {
    static_assert(N > 0);
    dst[0] = '\0';
    if (src == nullptr) {
        return;
    }
    std::size_t len = 0;
    while (len < N - 1 && src[len] != '\0') {
        ++len;
    }
    if (len == N - 1 && src[len] != '\0') {
        while (len > 0 && (static_cast<unsigned char>(src[len]) & 0xC0u) == 0x80u) {
            --len;
        }
    }
    std::memcpy(dst, src, len);
    dst[len] = '\0';
}

struct RawHashHeader {
    std::uintptr_t slots;
    std::uint32_t  cap;
    std::uint32_t  empty_key;
    std::uint32_t  mult;
};

[[nodiscard]] bool ReadHashHeader(std::uintptr_t addr, std::uint32_t max_cap, RawHashHeader& out) noexcept {
    out = RawHashHeader{};
    if (!safe_mem::SafeReadMemory(addr, &out, 20u)) {
        return false;
    }
    if (out.slots == 0 || out.cap == 0 || out.cap > max_cap || (out.cap & (out.cap - 1u)) != 0u) {
        return false;
    }
    return safe_mem::IsCanonicalUserAddress(out.slots);
}

[[nodiscard]] bool LookupHashChecked(
    std::uintptr_t header_addr,
    std::uint32_t key,
    std::size_t entry_stride,
    std::uint32_t max_cap,
    std::uint32_t& out_value,
    bool& out_found) noexcept {
    out_value = 0u;
    out_found = false;
    RawHashHeader h{};
    if (!ReadHashHeader(header_addr, max_cap, h)) {
        return false;
    }
    const std::uint32_t mask      = h.cap - 1u;
    const std::uint32_t seed      = key * h.mult;
    const std::uint32_t max_probe = std::min<std::uint32_t>(h.cap, 512u);
    for (std::uint32_t step = 0; step < max_probe; ++step) {
        const std::uint32_t idx = (seed + step) & mask;
        std::uint32_t pair[2]{};
        if (!safe_mem::SafeReadMemory(h.slots + static_cast<std::uintptr_t>(idx) * entry_stride, pair, sizeof(pair))) {
            return false;
        }
        if (pair[0] == key) {
            out_value = pair[1];
            out_found = true;
            return true;
        }
        if (pair[0] == h.empty_key) {
            return true;
        }
    }
    return true;
}

[[nodiscard]] bool LookupHash(
    std::uintptr_t header_addr,
    std::uint32_t key,
    std::size_t entry_stride,
    std::uint32_t max_cap,
    std::uint32_t& out_value) noexcept {
    bool found = false;
    return LookupHashChecked(header_addr, key, entry_stride, max_cap, out_value, found) && found;
}

struct FactionView {
    RawHashHeader  map{};
    std::uintptr_t rows{0u};
    bool           valid{false};
};

[[nodiscard]] bool ResolveFactionView(FactionView& out) noexcept {
    out = FactionView{};
    std::uintptr_t mgr = 0u;
    if (!safe_mem::SafeReadGameGlobalPtr(enemies_rva::kFactionComponentSingleton, mgr)) {
        return false;
    }
    RawHashHeader hdr{};
    if (!ReadHashHeader(mgr + field::kFactionEntityMap, field::kFactionMaxDenseIdx, hdr)) {
        return false;
    }
    std::uintptr_t rows_ptr = 0u;
    if (!safe_mem::SafeReadPtr(mgr + field::kFactionRowsArray, rows_ptr)) {
        return false;
    }
    out.map   = hdr;
    out.rows  = rows_ptr;
    out.valid = true;
    return true;
}

[[nodiscard]] bool QueryEntityFaction4B(
    const FactionView& fv,
    std::uint32_t entity_id,
    std::uint32_t& out_faction,
    bool* out_read_error = nullptr) noexcept {
    out_faction = 0u;
    if (out_read_error != nullptr) {
        *out_read_error = false;
    }
    if (!fv.valid || entity_id == 0u || entity_id == fv.map.empty_key) {
        return false;
    }
    const std::uint32_t mask      = fv.map.cap - 1u;
    const std::uint32_t seed      = entity_id * fv.map.mult;
    const std::uint32_t max_probe = std::min<std::uint32_t>(fv.map.cap, 512u);
    std::uint32_t dense_idx = 0u;
    bool found = false;
    for (std::uint32_t step = 0u; step < max_probe; ++step) {
        const std::uint32_t idx = (seed + step) & mask;
        std::uint32_t pair[2]{};
        if (!safe_mem::SafeReadMemory(fv.map.slots + static_cast<std::uintptr_t>(idx) * 8u, pair, sizeof(pair))) {
            if (out_read_error != nullptr) {
                *out_read_error = true;
            }
            return false;
        }
        if (pair[0] == entity_id) {
            dense_idx = pair[1];
            found     = true;
            break;
        }
        if (pair[0] == fv.map.empty_key) {
            return false;
        }
    }
    if (!found) {
        return false;
    }
    if (dense_idx >= field::kFactionMaxDenseIdx) {
        if (out_read_error != nullptr) {
            *out_read_error = true;
        }
        return false;
    }
    // 严格按 4 字节步长读取 FactionComponent uint32_t[] 阵营值
    std::uint32_t fac = 0u;
    if (!safe_mem::SafeRead(
            fv.rows + static_cast<std::uintptr_t>(dense_idx) * field::kFactionRowStride,
            fac)) {
        if (out_read_error != nullptr) {
            *out_read_error = true;
        }
        return false;
    }
    out_faction = fac;
    return true;
}

// 轻量探查 CorpseComponent 单例头部可读性（用于无消失实体帧维持诊断状态准确）
[[nodiscard]] bool ProbeCorpseComponentView() noexcept {
    std::uintptr_t corpse_mgr = 0u;
    if (!safe_mem::SafeReadGameGlobalPtr(enemies_rva::kCorpseComponentSingleton, corpse_mgr)) {
        return false;
    }
    std::uint32_t count = 0u;
    if (!safe_mem::SafeRead(corpse_mgr + field::kCorpseCount, count) || count > 65536u) {
        return false;
    }
    std::uintptr_t rows_ptr = 0u;
    if (!safe_mem::SafeRead(corpse_mgr + field::kCorpseRowsArray, rows_ptr)) {
        return false;
    }
    if (count == 0u) {
        return (rows_ptr == 0u) || safe_mem::IsCanonicalUserAddress(rows_ptr);
    }
    return safe_mem::IsCanonicalUserAddress(rows_ptr);
}

// 懒加载 CorpseComponent 活跃表最多 512 条源实体 ID，排序后供 O(log N) 实锤检索
[[nodiscard]] bool LoadCorpseSourceEids(
    std::array<std::uint32_t, WorldEnemiesReader::kMaxCorpseScan>& out_eids,
    std::size_t& out_count,
    std::uint32_t sentinel0,
    std::uint32_t sentinel1) noexcept {
    out_count = 0u;
    std::uintptr_t corpse_mgr = 0u;
    if (!safe_mem::SafeReadGameGlobalPtr(enemies_rva::kCorpseComponentSingleton, corpse_mgr)) {
        return false;
    }
    std::uint32_t count = 0u;
    if (!safe_mem::SafeRead(corpse_mgr + field::kCorpseCount, count) || count > 65536u) {
        return false;
    }
    if (count == 0u) {
        std::uintptr_t raw_rows = 0u;
        if (!safe_mem::SafeRead(corpse_mgr + field::kCorpseRowsArray, raw_rows)) {
            return false;
        }
        return (raw_rows == 0u) || safe_mem::IsCanonicalUserAddress(raw_rows);
    }

    std::uintptr_t rows_ptr = 0u;
    if (!safe_mem::SafeReadPtr(corpse_mgr + field::kCorpseRowsArray, rows_ptr)) {
        return false;
    }

    const std::uint32_t scan_n = std::min(count, field::kCorpseMaxScan);
    constexpr std::size_t kCorpseChunk = 32u;
    std::array<std::uint8_t, kCorpseChunk * field::kCorpseRowStride> chunk_buf{};

    for (std::uint32_t base = 0u; base < scan_n; base += static_cast<std::uint32_t>(kCorpseChunk)) {
        const std::size_t n = std::min<std::size_t>(kCorpseChunk, scan_n - base);
        const bool chunk_ok = safe_mem::SafeReadMemory(
            rows_ptr + static_cast<std::uintptr_t>(base) * field::kCorpseRowStride,
            chunk_buf.data(),
            n * field::kCorpseRowStride);
        for (std::size_t k = 0; k < n; ++k) {
            std::uint32_t src_eid = 0u;
            if (chunk_ok) {
                std::memcpy(&src_eid,
                            chunk_buf.data() + k * field::kCorpseRowStride + field::kCorpseSourceEidOff,
                            sizeof(src_eid));
            } else {
                const std::uintptr_t row_addr =
                    rows_ptr + (static_cast<std::uintptr_t>(base) + k) * field::kCorpseRowStride;
                if (!safe_mem::SafeRead(row_addr + field::kCorpseSourceEidOff, src_eid)) {
                    continue;
                }
            }
            if (src_eid != 0u && src_eid != sentinel0 && src_eid != sentinel1 &&
                out_count < out_eids.size()) {
                out_eids[out_count++] = src_eid;
            }
        }
    }

    if (out_count > 1u) {
        std::sort(out_eids.begin(), out_eids.begin() + static_cast<std::ptrdiff_t>(out_count));
    }
    return true;
}

[[nodiscard]] bool ContainsCorpseEid(
    const std::array<std::uint32_t, WorldEnemiesReader::kMaxCorpseScan>& sorted_eids,
    std::size_t count,
    std::uint32_t eid) noexcept {
    if (count == 0u || eid == 0u) {
        return false;
    }
    return std::binary_search(
        sorted_eids.begin(),
        sorted_eids.begin() + static_cast<std::ptrdiff_t>(count),
        eid);
}

[[nodiscard]] std::uintptr_t ResolveExeBase() noexcept {
    const std::uintptr_t mock = g_mock_exe_base.load(std::memory_order_acquire);
    if (mock != 0u) {
        return mock;
    }
    if (g_exe_checked.load(std::memory_order_acquire)) {
        return g_cached_exe_base.load(std::memory_order_acquire);
    }
    std::uintptr_t base = reinterpret_cast<std::uintptr_t>(::GetModuleHandleW(L"helldivers2.exe"));
    if (base != 0u) {
        std::uint32_t ts = 0u;
        if (!safe_mem::ReadPeTimeDateStamp(base, ts) || ts != enemies_rva::kExpectedExeTimestamp) {
            base = 0u;
        }
    }
    g_cached_exe_base.store(base, std::memory_order_release);
    g_exe_checked.store(true, std::memory_order_release);
    return base;
}

struct UnitStorageView {
    std::uintptr_t reg{0u};
    std::uintptr_t gens{0u};
    std::uintptr_t objs{0u};
    std::uint32_t  count{0u};
    bool           valid{false};
};

[[nodiscard]] bool ResolveUnitStorageView(std::uintptr_t exe_base, UnitStorageView& out) noexcept {
    out = UnitStorageView{};
    if (exe_base == 0u) {
        return false;
    }
    std::uintptr_t reg = 0u;
    if (!safe_mem::SafeReadPtr(exe_base + enemies_rva::kExeUnitStorageGlobalPtr, reg)) {
        return false;
    }
    constexpr std::uint32_t kMaxUnitCapacity = (1u << 22);
    std::uint32_t count = 0u;
    if (!safe_mem::SafeRead(reg + field::kUsCount, count) || count == 0u || count > kMaxUnitCapacity) {
        return false;
    }
    std::uintptr_t gens = 0u;
    std::uintptr_t objs = 0u;
    if (!safe_mem::SafeReadPtr(reg + field::kUsGenerations, gens) ||
        !safe_mem::SafeReadPtr(reg + field::kUsObjects, objs)) {
        return false;
    }
    out.reg   = reg;
    out.gens  = gens;
    out.objs  = objs;
    out.count = count;
    out.valid = true;
    return true;
}

[[nodiscard]] bool ResolveUnitPositionCached(
    const UnitStorageView& us,
    std::uint32_t unit_ref,
    float (&out)[3],
    bool* out_stale_view = nullptr) noexcept {
    out[0] = out[1] = out[2] = 0.0f;
    if (out_stale_view != nullptr) {
        *out_stale_view = false;
    }
    if (!us.valid || unit_ref == 0u || unit_ref == 0xFFFFFFFFu) {
        return false;
    }
    const std::uint32_t idx = unit_ref & 0x3FFFFFu;
    const auto gen = static_cast<std::uint8_t>(unit_ref >> 22);
    if (idx >= us.count) {
        if (out_stale_view != nullptr) {
            *out_stale_view = true;
        }
        return false;
    }
    // 读前校验：槽位代数 + 单位对象指针 + 自证句柄 (*(uint32_t*)(obj + 0x08) == unit_ref)
    std::uint8_t g_before = 0u;
    if (!safe_mem::SafeRead(us.gens + idx, g_before) || g_before != gen) {
        return false;
    }
    std::uintptr_t obj = 0u;
    if (!safe_mem::SafeReadPtr(us.objs + static_cast<std::uintptr_t>(idx) * 8u, obj)) {
        return false;
    }
    std::uint32_t witness_before = 0u;
    if (!safe_mem::SafeRead(obj + field::kUnitHandleWitness, witness_before) ||
        witness_before != unit_ref) {
        return false;
    }
    std::uintptr_t poses = 0u;
    if (!safe_mem::SafeReadPtr(obj + field::kUnitPoses, poses)) {
        return false;
    }
    float p[3]{};
    if (!safe_mem::SafeReadMemory(poses + field::kPoseTranslation, p, sizeof(p))) {
        return false;
    }
    // 读后复核：确认读取坐标期间 UnitStorage 未扩容重址、槽位未被回收复用且 poses 指针未切换
    if (us.reg != 0u) {
        std::uintptr_t cur_gens = 0u;
        std::uintptr_t cur_objs = 0u;
        if (!safe_mem::SafeReadPtr(us.reg + field::kUsGenerations, cur_gens) ||
            !safe_mem::SafeReadPtr(us.reg + field::kUsObjects, cur_objs) ||
            cur_gens != us.gens || cur_objs != us.objs) {
            if (out_stale_view != nullptr) {
                *out_stale_view = true;
            }
            return false;
        }
    }
    std::uint8_t   g_after       = 0xFFu;
    std::uintptr_t obj_after     = 0u;
    std::uint32_t  witness_after = 0u;
    std::uintptr_t poses_after   = 0u;
    if (!safe_mem::SafeRead(us.gens + idx, g_after) || g_after != gen ||
        !safe_mem::SafeReadPtr(us.objs + static_cast<std::uintptr_t>(idx) * 8u, obj_after) || obj_after != obj ||
        !safe_mem::SafeRead(obj + field::kUnitHandleWitness, witness_after) || witness_after != unit_ref ||
        !safe_mem::SafeReadPtr(obj + field::kUnitPoses, poses_after) || poses_after != poses) {
        return false;
    }
    if (!IsFinite3(p) || std::fabs(p[0]) > 1.0e6f || std::fabs(p[1]) > 1.0e6f || std::fabs(p[2]) > 1.0e6f) {
        return false;
    }
    out[0] = p[0];
    out[1] = p[1];
    out[2] = p[2];
    return true;
}

// ----------------------------------------------------------------------------
// 全敌种双语分类：原版 35 白名单 > 内置 518 实体目录 > 敌方设施目录 > 高血量兜底 > 4B 真实阵营兜底
// ----------------------------------------------------------------------------
struct Classification {
    bool         proximity{false};       // 是否可进入距离预警
    bool         is_whitelist_35{false}; // 是否属于 01 声音模块 35 种独立开关表
    bool         is_boss{false};         // 是否属于 Boss 远距警报优先集合（含利维坦）
    bool         heavy_kill{false};      // 是否计入重甲击杀
    bool         is_enemy{false};        // 是否敌方作战单位（用于飞鹰安全半径计数与击杀明细）
    bool         is_structure{false};    // 是否敌方建筑/飞船设施（仅进明细，不计入总击杀对账）
    std::uint8_t tier{ThreatTier_None};
    const char*  name_zh{nullptr};
    const char*  name_en{nullptr};
};

[[nodiscard]] Classification Classify(
    std::uint64_t type_hash,
    float max_hp,
    std::uint32_t entity_faction = 0u) noexcept {
    Classification c{};
    if (type_hash == 0ULL || type_hash == kAvatarTypeHash || type_hash == hd2_catalog::kHellbombTypeHash) {
        return c;
    }

    const auto* cat = hd2_catalog::FindEntity(type_hash);

    // (1) 原版 r68 35 种距离预警白名单（含利维坦在内的全部 Boss 走 60/80/100m 远距档与优先保留）
    if (const auto* wl = spec::proximity::FindProximityEnemy(type_hash)) {
        const bool is_boss = wl->is_boss || IsBossThreatHash(type_hash);
        c.is_enemy        = true;
        c.is_whitelist_35 = true;
        c.is_boss         = is_boss;
        c.proximity       = true;
        c.tier            = is_boss ? ThreatTier_Apex : ThreatTier_Heavy;
        c.name_zh         = wl->cn_name.data();
        c.name_en         = (cat != nullptr && cat->name_en != nullptr) ? cat->name_en : wl->cn_name.data();
        c.heavy_kill      = !spec::kill::IsCommanderExcludedFromHeavy(type_hash);
        return c;
    }

    // (2) 内置 518 种实体目录（涵盖全部轻/中/重/飞行敌种；对 flags==0x00u 的 162 项未标注哈希继续向下走高血量与 4B 阵营兜底）
    if (cat != nullptr) {
        if (cat->IsAvatar() || cat->IsFriendly()) {
            return c;
        }
        if (type_hash == kHashHarvesterVariant3) {
            c.is_enemy   = true;
            c.proximity  = true;
            c.heavy_kill = true;
            c.tier       = ThreatTier_Heavy;
            c.name_zh    = "\xE7\x8C\x8E\xE6\x9D\x80\xE5\x99\xA8";
            c.name_en    = "Harvester";
            return c;
        }
        if (cat->IsStructure()) {
            // 敌方建筑设施（如虫洞、兵工厂、停机运输舰等）
            if (const auto* fac = hd2_catalog::FindFacility(type_hash)) {
                if (fac->faction != hd2_catalog::FacilityFaction::Se) {
                    c.is_structure = true;
                    c.name_zh      = fac->name_zh_hans;
                    c.name_en      = fac->name_en;
                }
            }
            return c;
        }
        if (cat->IsEnemy()) {
            c.is_enemy = true;
            c.name_zh  = cat->name_zh_hans;
            c.name_en  = cat->name_en;
            if (IsBossThreatHash(type_hash)) {
                c.is_boss    = true;
                c.proximity  = true;
                c.heavy_kill = true;
                c.tier       = ThreatTier_Apex;
                return c;
            }
            const bool commander = spec::kill::IsCommanderExcludedFromHeavy(type_hash);
            switch (cat->tier) {
                case hd2_catalog::EnemyTier::Heavy:
                    c.proximity  = true;
                    c.heavy_kill = !commander;
                    c.tier       = ThreatTier_Heavy;
                    break;
                case hd2_catalog::EnemyTier::Flying:
                    c.proximity  = (max_hp >= WorldEnemiesReader::kUnknownHeavyMinHp);
                    c.heavy_kill = !commander && (max_hp >= spec::kill::kHeavyEnemyMinMaxHealth);
                    c.tier       = ThreatTier_Flying;
                    break;
                default:
                    c.heavy_kill = !commander && (max_hp >= spec::kill::kHeavyEnemyMinMaxHealth);
                    c.tier       = static_cast<std::uint8_t>(cat->tier);
                    break;
            }
            return c;
        }
    }

    // (3) 内置独立敌方建筑设施表（虫洞/构筑者/传送门/炮艇工厂等）
    if (const auto* fac = hd2_catalog::FindFacility(type_hash)) {
        if (fac->faction != hd2_catalog::FacilityFaction::Se) {
            c.is_structure = true;
            c.name_zh      = fac->name_zh_hans;
            c.name_en      = fac->name_en;
        }
        return c;
    }

    // (4) 目录未收录的未来高血量新怪兜底
    if (max_hp >= WorldEnemiesReader::kUnknownHeavyMinHp && max_hp <= 2.5e5f) {
        c.is_enemy   = true;
        c.proximity  = true;
        c.heavy_kill = true;
        if (max_hp >= WorldEnemiesReader::kUnknownApexMinHp) {
            c.is_boss = true;
            c.tier    = ThreatTier_Apex;
            c.name_zh = "未知巨型威胁";
            c.name_en = "Unknown Apex";
        } else {
            c.tier    = ThreatTier_Heavy;
            c.name_zh = "未知重型威胁";
            c.name_en = "Unknown Heavy";
        }
        return c;
    }

    // (5) 未知变体哈希敌人按真实 4B FactionComponent 阵营兜底分类（涵盖低血量小型变种与无 HealthExt 场景）
    if (max_hp >= 0.0f && max_hp <= 1.0e7f) {
        if (entity_faction == field::kFactionTerminid) {
            c.is_enemy   = true;
            c.name_zh    = "虫族单位";
            c.name_en    = "Terminid";
            c.tier       = (max_hp >= 900.0f) ? ThreatTier_Heavy : ThreatTier_Light;
            c.heavy_kill = (max_hp >= spec::kill::kHeavyEnemyMinMaxHealth);
        } else if (entity_faction == field::kFactionIlluminate) {
            c.is_enemy   = true;
            c.name_zh    = "光能单位";
            c.name_en    = "Illuminate";
            c.tier       = (max_hp >= 900.0f) ? ThreatTier_Heavy : ThreatTier_Light;
            c.heavy_kill = (max_hp >= spec::kill::kHeavyEnemyMinMaxHealth);
        } else if (entity_faction == field::kFactionAutomaton) {
            c.is_enemy   = true;
            c.name_zh    = "机器人单位";
            c.name_en    = "Automaton";
            c.tier       = (max_hp >= 900.0f) ? ThreatTier_Heavy : ThreatTier_Light;
            c.heavy_kill = (max_hp >= spec::kill::kHeavyEnemyMinMaxHealth);
        }
    }
    return c;
}

[[nodiscard]] float AnchorLiftForTier(std::uint8_t tier) noexcept {
    switch (tier) {
        case ThreatTier_Apex:   return kAnchorLiftApex;
        case ThreatTier_Flying: return kAnchorLiftFlying;
        default:                return kAnchorLiftHeavy;
    }
}

[[nodiscard]] std::size_t TrackSlotFor(std::uint32_t entity_id) noexcept {
    return static_cast<std::size_t>((entity_id * 0x9E3779B1u) >> 21) & (WorldEnemiesReader::kTrackTableSize - 1u);
}

constexpr int kAxisPerm[6][3] = {
    {0, 1, 2},
    {0, 2, 1},
    {1, 0, 2},
    {1, 2, 0},
    {2, 0, 1},
    {2, 1, 0},
};
constexpr bool kAxisPermOdd[6] = {false, true, true, false, false, true};

} // namespace

// ============================================================================
// 2. 构造 / 重置 / 测试注入
// ============================================================================
WorldEnemiesReader::WorldEnemiesReader() noexcept {
    const int sw = ::GetSystemMetrics(SM_CXSCREEN);
    const int sh = ::GetSystemMetrics(SM_CYSCREEN);
    if (sw > 0 && sh > 0) {
        SetViewportHint(static_cast<float>(sw), static_cast<float>(sh));
    } else {
        viewport_w_hint_ = 1920.0f;
        viewport_h_hint_ = 1080.0f;
        aspect_hint_     = 16.0f / 9.0f;
    }
}

void WorldEnemiesReader::Reset() noexcept {
    const CameraAxisMappingConfig keep_cfg = camera_cfg_;
    const float keep_aspect                = aspect_hint_;
    const float keep_vw                    = viewport_w_hint_;
    const float keep_vh                    = viewport_h_hint_;
    cam_valid_            = false;
    cam_pos_[0] = cam_pos_[1] = cam_pos_[2] = 0.0f;
    cam_fwd_[0] = 0.0f; cam_fwd_[1] = 1.0f; cam_fwd_[2] = 0.0f;
    last_world_ptr_       = 0u;
    prev_phase_           = GamePhase::Unknown;
    adopted_restore_      = false;
    next_nearby_count_s_  = 0.0;
    nearby_alive_enemies_ = -1;
    last_mission_time_sec_ = 0.0f;
    frame_counter_        = 0u;
    cached_us_view_       = {};
    cached_faction_view_  = {};
    last_official_        = {};
    ResetMissionKillTracking();
    ClearTrackTables();
    diag_            = EnemyScanDiagnostics{};
    camera_cfg_      = keep_cfg;
    aspect_hint_     = keep_aspect;
    viewport_w_hint_ = keep_vw;
    viewport_h_hint_ = keep_vh;
}

EnemyScanDiagnostics WorldEnemiesReader::GetDiagnostics() const noexcept {
    return diag_;
}

void WorldEnemiesReader::SetViewportAspectHint(float aspect) noexcept {
    if (std::isfinite(aspect) && aspect > 0.2f && aspect < 10.0f) {
        aspect_hint_ = aspect;
        if (std::isfinite(viewport_h_hint_) && viewport_h_hint_ > 1.0f) {
            viewport_w_hint_ = viewport_h_hint_ * aspect;
        }
    }
}

void WorldEnemiesReader::SetViewportHint(float viewport_width, float viewport_height) noexcept {
    if (!std::isfinite(viewport_width) || !std::isfinite(viewport_height) ||
        !(viewport_width > 1.0f) || !(viewport_height > 1.0f)) {
        return;
    }
    const float aspect = viewport_width / viewport_height;
    if (!std::isfinite(aspect) || aspect <= 0.2f || aspect >= 10.0f) {
        return;
    }
    viewport_w_hint_ = viewport_width;
    viewport_h_hint_ = viewport_height;
    aspect_hint_     = aspect;
}

void WorldEnemiesReader::SetMockExeBaseForTesting(std::uintptr_t mock_exe_base) noexcept {
    g_mock_exe_base.store(mock_exe_base, std::memory_order_release);
}

std::uintptr_t WorldEnemiesReader::GetActiveExeBase() noexcept {
    return ResolveExeBase();
}

void WorldEnemiesReader::ResetSlotKillTracking(std::size_t slot) noexcept {
    if (slot >= kMaxSquadMembers) {
        return;
    }
    slot_heavy_[slot] = SlotHeavyTracker{};
    for (auto& b : matrix_buckets_) {
        if (!b.used) {
            continue;
        }
        const std::int32_t cleared = b.slot_kills[slot];
        if (cleared > 0) {
            b.slot_kills[slot] = 0;
            b.total_kills      = std::max(0, b.total_kills - cleared);
        }
    }
}

void WorldEnemiesReader::ResetMissionKillTracking() noexcept {
    slot_heavy_            = {};
    matrix_buckets_        = {};
    next_encounter_seq_    = 1u;
    pending_               = {};
    staged_deaths_         = {};
    pending_head_          = 0;
    pending_count_         = 0;
    attribution_baseline_      = {};
    confirmed_credit_          = {};
    confirmed_credit_expire_s_ = {};
    slot_official_peer_        = {};
    slot_official_eid_         = {};
    slot_squad_peer_           = {};
    baseline_valid_            = false;
    baseline_refresh_s_    = 0.0;
    last_official_sum_     = 0;
    cached_mvp_slot_       = -1;
    cached_kill_mvp_slot_  = -1;
    cached_heavy_mvp_slot_ = -1;
    next_mvp_eval_s_       = 0.0;
    mvp_latched_           = false;
    mvp_window_expired_    = false;
    mvp_remaining_sec_     = 0.0f;
    mvp_latch_wait_sec_    = 0.0f;
    pending_bridge_reset_  = false;
    diag_.total_deaths_detected   = 0u;
    diag_.corpse_confirmed_deaths = 0u;
    diag_.breakdown_rows          = 0u;
    diag_.last_killed_name_zh[0]  = '\0';
}

void WorldEnemiesReader::ClearTrackTables() noexcept {
    track_a_.fill(TrackedEntity{});
    track_b_.fill(TrackedEntity{});
    track_cur_is_a_          = true;
    cached_threats_          = {};
    cached_threat_meta_      = {};
    cached_threat_count_     = -1;
    cached_closest_threat_m_ = kNoThreatDistance;
    last_health_scan_s_      = -100.0;
}

void WorldEnemiesReader::AdoptRestoredKillStats(const WorldHudFrameSnapshot& snap) noexcept {
    for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
        if (snap.squad[i].valid && snap.squad[i].peer_id != 0ULL) {
            slot_squad_peer_[i] = snap.squad[i].peer_id;
        }
        const PlayerKillStats& ks = snap.kill_stats[i];
        if (!ks.valid || ks.heavy_kills <= 0) {
            continue;
        }
        SlotHeavyTracker& t = slot_heavy_[i];
        t.heavy_kills = std::clamp(ks.heavy_kills, 0, 100000);
        std::size_t b = 0;
        for (const auto& th : ks.top_heavies) {
            if (th.count <= 0 || b >= t.buckets.size()) {
                continue;
            }
            t.buckets[b].type_hash = th.type_hash;
            t.buckets[b].count     = th.count;
            CopyUtf8(t.buckets[b].name_zh, th.name_zh);
            // 同步恢复至敌种明细桶
            EnemyMatrixBucket* mb = TouchEnemyMatrixBucket(
                th.type_hash, th.name_zh, nullptr, true, false, snap.mission_time_sec, false);
            if (mb != nullptr) {
                mb->slot_kills[i] += th.count;
                mb->total_kills   += th.count;
            }
            ++b;
        }
    }
    if (snap.mvp_window_expired) {
        mvp_latched_           = true;
        mvp_window_expired_    = true;
        mvp_remaining_sec_     = 0.0f;
        cached_mvp_slot_       = (snap.mvp_slot_index >= 0 && snap.mvp_slot_index < static_cast<std::int32_t>(kMaxSquadMembers))
                                     ? snap.mvp_slot_index
                                     : -1;
        cached_kill_mvp_slot_  = (snap.kill_mvp_slot >= 0 && snap.kill_mvp_slot < static_cast<std::int32_t>(kMaxSquadMembers))
                                     ? snap.kill_mvp_slot
                                     : -1;
        cached_heavy_mvp_slot_ = (snap.heavy_mvp_slot >= 0 && snap.heavy_mvp_slot < static_cast<std::int32_t>(kMaxSquadMembers))
                                     ? snap.heavy_mvp_slot
                                     : -1;
    } else if (std::isfinite(snap.mvp_show_remaining_sec) && snap.mvp_show_remaining_sec > 0.0f) {
        mvp_latched_           = true;
        mvp_window_expired_    = false;
        mvp_remaining_sec_     = std::clamp(snap.mvp_show_remaining_sec, 0.0f, static_cast<float>(kMvpShowSec));
        cached_mvp_slot_       = (snap.mvp_slot_index >= 0 && snap.mvp_slot_index < static_cast<std::int32_t>(kMaxSquadMembers))
                                     ? snap.mvp_slot_index
                                     : -1;
        cached_kill_mvp_slot_  = (snap.kill_mvp_slot >= 0 && snap.kill_mvp_slot < static_cast<std::int32_t>(kMaxSquadMembers))
                                     ? snap.kill_mvp_slot
                                     : -1;
        cached_heavy_mvp_slot_ = (snap.heavy_mvp_slot >= 0 && snap.heavy_mvp_slot < static_cast<std::int32_t>(kMaxSquadMembers))
                                     ? snap.heavy_mvp_slot
                                     : -1;
    }
}

void WorldEnemiesReader::RecordHeavyKill(std::int32_t slot, std::uint64_t type_hash, const char* name_zh) noexcept {
    if (slot < 0 || slot >= static_cast<std::int32_t>(kMaxSquadMembers)) {
        return;
    }
    SlotHeavyTracker& t = slot_heavy_[static_cast<std::size_t>(slot)];
    ++t.heavy_kills;
    for (auto& b : t.buckets) {
        if (b.count > 0 && b.type_hash == type_hash) {
            ++b.count;
            return;
        }
    }
    for (auto& b : t.buckets) {
        if (b.count == 0) {
            b.type_hash = type_hash;
            b.count     = 1;
            CopyUtf8(b.name_zh, name_zh != nullptr ? name_zh : "重型单位");
            return;
        }
    }
}

// 按中文显示名（同名不同变体哈希自动合并为一行，如多种虫洞/构筑者）查找或创建敌种明细桶
WorldEnemiesReader::EnemyMatrixBucket* WorldEnemiesReader::TouchEnemyMatrixBucket(
    std::uint64_t type_hash,
    const char* name_zh,
    const char* name_en,
    bool is_heavy,
    bool is_structure,
    float mission_time_sec,
    bool mark_on_map) noexcept {
    const char* safe_zh = (name_zh != nullptr && name_zh[0] != '\0') ? name_zh : "未知单位";
    const char* safe_en = (name_en != nullptr && name_en[0] != '\0') ? name_en : safe_zh;

    for (auto& b : matrix_buckets_) {
        if (!b.used) {
            continue;
        }
        if (b.type_hash == type_hash || std::strcmp(b.name_zh, safe_zh) == 0) {
            if (is_heavy) {
                b.is_heavy = true;
            }
            if (mark_on_map) {
                b.on_map = true;
            }
            return &b;
        }
    }

    for (auto& b : matrix_buckets_) {
        if (!b.used) {
            b                      = EnemyMatrixBucket{};
            b.used                 = true;
            b.is_heavy             = is_heavy;
            b.is_structure         = is_structure;
            b.on_map               = mark_on_map;
            b.encounter_seq        = next_encounter_seq_++;
            b.type_hash            = type_hash;
            b.first_seen_mission_sec = std::isfinite(mission_time_sec) ? std::max(0.0f, mission_time_sec) : 0.0f;
            CopyUtf8(b.name_zh, safe_zh);
            CopyUtf8(b.name_en, safe_en);
            return &b;
        }
    }
    return nullptr;
}

void WorldEnemiesReader::RecordEnemyMatrixKill(
    std::int32_t slot,
    std::uint64_t type_hash,
    const char* name_zh,
    const char* name_en,
    bool is_heavy,
    bool is_structure,
    float mission_time_sec) noexcept {
    EnemyMatrixBucket* b = TouchEnemyMatrixBucket(
        type_hash, name_zh, name_en, is_heavy, is_structure, mission_time_sec, false);
    if (b == nullptr) {
        return;
    }
    ++b->total_kills;
    if (slot >= 0 && slot < static_cast<std::int32_t>(kMaxSquadMembers)) {
        ++b->slot_kills[static_cast<std::size_t>(slot)];
    }
    CopyUtf8(diag_.last_killed_name_zh, b->name_zh);
}

void WorldEnemiesReader::ApplySettings(const Settings& settings) noexcept {
    const ProximitySettings& p = settings.proximity;
    camera_cfg_.axis_mode         = std::clamp<std::int32_t>(p.camera_axis_mode, 0, 5);
    camera_cfg_.auto_fov          = p.camera_auto_fov;
    camera_cfg_.fallback_vfov_deg = std::isfinite(p.camera_fov_deg)
                                        ? std::clamp(p.camera_fov_deg, 30.0f, 120.0f)
                                        : 55.0f;
}

// ============================================================================
// 3. 主相机 ViewProjection、3D 世界坐标与前向向量
// ============================================================================
bool WorldEnemiesReader::ReadCameraViewProjection(WorldHudFrameSnapshot& io_snapshot) noexcept {
    io_snapshot.view_proj_valid = false;
    cam_valid_                  = false;
    diag_.camera_ok             = false;
    diag_.camera_reject_reason  = "not_sampled";

    std::uintptr_t cam = 0u;
    if (!safe_mem::SafeReadGameGlobalPtr(enemies_rva::kCameraManagerSingleton, cam)) {
        diag_.camera_reject_reason = "no_cam_mgr";
        return false;
    }

    float rows[4][4]{};
    if (!safe_mem::SafeReadMemory(cam + field::kCamPoseRows, rows, sizeof(rows))) {
        diag_.camera_reject_reason = "pose_read_fail";
        return false;
    }
    for (const auto& row : rows) {
        if (!std::isfinite(row[0]) || !std::isfinite(row[1]) || !std::isfinite(row[2])) {
            diag_.camera_reject_reason = "pose_non_finite";
            return false;
        }
    }

    const int mode = std::clamp<std::int32_t>(camera_cfg_.axis_mode, 0, 5);
    float r[3]{rows[kAxisPerm[mode][0]][0], rows[kAxisPerm[mode][0]][1], rows[kAxisPerm[mode][0]][2]};
    float f[3]{rows[kAxisPerm[mode][1]][0], rows[kAxisPerm[mode][1]][1], rows[kAxisPerm[mode][1]][2]};
    float u[3]{rows[kAxisPerm[mode][2]][0], rows[kAxisPerm[mode][2]][1], rows[kAxisPerm[mode][2]][2]};
    if (kAxisPermOdd[mode]) {
        r[0] = -r[0];
        r[1] = -r[1];
        r[2] = -r[2];
    }
    const float c[3]{rows[3][0], rows[3][1], rows[3][2]};

    // 对齐引擎 CameraSystem_Update 的三轴独立归一化逻辑：
    // 第一人称开镜、支援武器后坐力抖动、FOV 缩放或载具相机节点可能带非单位缩放，
    // 只要三轴平方长度处于安全区间 [0.0625, 16.0]（长度 0.25..4.0）即先单位化，再做正交性与右手系校验。
    const float lr = Dot3(r, r);
    const float lf = Dot3(f, f);
    const float lu = Dot3(u, u);
    if (!std::isfinite(lr) || !std::isfinite(lf) || !std::isfinite(lu) ||
        lr < 0.0625f || lr > 16.0f ||
        lf < 0.0625f || lf > 16.0f ||
        lu < 0.0625f || lu > 16.0f) {
        diag_.camera_reject_reason = "basis_len_out_of_range";
        return false;
    }
    const float inv_lr = 1.0f / std::sqrt(lr);
    const float inv_lf = 1.0f / std::sqrt(lf);
    const float inv_lu = 1.0f / std::sqrt(lu);
    if (!std::isfinite(inv_lr) || !std::isfinite(inv_lf) || !std::isfinite(inv_lu)) {
        diag_.camera_reject_reason = "basis_len_out_of_range";
        return false;
    }
    r[0] *= inv_lr; r[1] *= inv_lr; r[2] *= inv_lr;
    f[0] *= inv_lf; f[1] *= inv_lf; f[2] *= inv_lf;
    u[0] *= inv_lu; u[1] *= inv_lu; u[2] *= inv_lu;

    if (std::fabs(Dot3(r, f)) > 0.15f || std::fabs(Dot3(r, u)) > 0.15f || std::fabs(Dot3(f, u)) > 0.15f) {
        diag_.camera_reject_reason = "basis_not_orthogonal";
        return false;
    }
    const float rxf[3]{r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0]};
    if (Dot3(rxf, u) < 0.8f) {
        diag_.camera_reject_reason = "basis_handedness";
        return false;
    }
    if (std::fabs(c[0]) > 1.0e6f || std::fabs(c[1]) > 1.0e6f || std::fabs(c[2]) > 1.0e6f) {
        diag_.camera_reject_reason = "pos_out_of_range";
        return false;
    }

    const float fallback_vfov_deg = std::isfinite(camera_cfg_.fallback_vfov_deg)
                                        ? std::clamp(camera_cfg_.fallback_vfov_deg, 25.0f, 120.0f)
                                        : 55.0f;
    const float fallback_vfov_rad = std::clamp(fallback_vfov_deg * 0.017453292f, 0.20f, 2.40f);
    const float fallback_near_m   = (std::isfinite(camera_cfg_.near_plane_m) &&
                                     camera_cfg_.near_plane_m >= 0.05f &&
                                     camera_cfg_.near_plane_m <= 2.0f)
                                        ? camera_cfg_.near_plane_m
                                        : 0.10f;

    float vfov_rad = fallback_vfov_rad;
    float near_m   = fallback_near_m;
    if (camera_cfg_.auto_fov) {
        // b26568081 CameraSystem_Update (RVA 0x110B050 @ 0x110B13E/0x110BF80/0x110BFDA):
        // *(CameraManager + 0x00) 为 Stingray Camera* 对象，+0x28 为 nearClip (m)，+0x34 为真实 VFOV (rad)
        std::uintptr_t cam_obj = 0u;
        if (safe_mem::SafeReadPtr(cam + field::kCamObjPtr, cam_obj) &&
            safe_mem::IsCanonicalUserAddress(cam_obj)) {
            float raw_vfov = 0.0f;
            if (safe_mem::SafeRead(cam_obj + field::kCamObjVfovOff, raw_vfov) &&
                std::isfinite(raw_vfov)) {
                if (raw_vfov >= 0.20f && raw_vfov <= 2.40f) {
                    vfov_rad = raw_vfov;
                } else if (raw_vfov >= 20.0f && raw_vfov <= 130.0f) {
                    vfov_rad = raw_vfov * 0.017453292f;
                }
            }
            float raw_near = 0.0f;
            if (safe_mem::SafeRead(cam_obj + field::kCamObjNearClipOff, raw_near) &&
                std::isfinite(raw_near) && raw_near >= 0.05f && raw_near <= 2.0f) {
                near_m = raw_near;
            }
        }
    }
    if (!std::isfinite(vfov_rad) || vfov_rad < 0.20f || vfov_rad > 2.40f) {
        vfov_rad = fallback_vfov_rad;
    }
    if (!std::isfinite(near_m) || near_m < 0.05f || near_m > 2.0f) {
        near_m = fallback_near_m;
    }

    const float aspect = (std::isfinite(aspect_hint_) && aspect_hint_ > 0.2f && aspect_hint_ < 10.0f)
                             ? aspect_hint_
                             : (16.0f / 9.0f);
    const float tan_half = std::tan(vfov_rad * 0.5f);
    if (!std::isfinite(tan_half) || tan_half <= 1.0e-4f) {
        diag_.camera_reject_reason = "bad_fov";
        return false;
    }
    const float sy      = 1.0f / tan_half;
    const float sx      = sy / aspect;
    const float n       = near_m;
    const float far_cfg = std::isfinite(camera_cfg_.far_plane_m) ? camera_cfg_.far_plane_m : 10000.0f;
    const float fz      = std::max(far_cfg, n + 1.0f);
    const float A       = -n / (fz - n);
    const float B       = (fz * n) / (fz - n);

    const float dr = Dot3(c, r);
    const float du = Dot3(c, u);
    const float df = Dot3(c, f);

    float* m = io_snapshot.view_proj;
    m[0]  = r[0] * sx;  m[4]  = r[1] * sx;  m[8]  = r[2] * sx;  m[12] = -dr * sx;
    m[1]  = u[0] * sy;  m[5]  = u[1] * sy;  m[9]  = u[2] * sy;  m[13] = -du * sy;
    m[2]  = f[0] * A;   m[6]  = f[1] * A;   m[10] = f[2] * A;   m[14] = -df * A + B;
    m[3]  = f[0];       m[7]  = f[1];       m[11] = f[2];       m[15] = -df;

    for (int k = 0; k < 16; ++k) {
        if (!std::isfinite(m[k])) {
            diag_.camera_reject_reason = "vp_non_finite";
            return false;
        }
    }

    cam_pos_[0] = c[0];
    cam_pos_[1] = c[1];
    cam_pos_[2] = c[2];
    cam_fwd_[0] = f[0];
    cam_fwd_[1] = f[1];
    cam_fwd_[2] = f[2];
    cam_valid_  = true;

    io_snapshot.camera_pos[0]   = cam_pos_[0];
    io_snapshot.camera_pos[1]   = cam_pos_[1];
    io_snapshot.camera_pos[2]   = cam_pos_[2];
    io_snapshot.camera_fwd[0]   = cam_fwd_[0];
    io_snapshot.camera_fwd[1]   = cam_fwd_[1];
    io_snapshot.camera_fwd[2]   = cam_fwd_[2];
    io_snapshot.view_proj_valid = true;
    diag_.camera_ok             = true;
    diag_.camera_reject_reason  = "ok";
    return true;
}

bool WorldEnemiesReader::ProjectWorldToScreen(
    const float (&view_proj)[16],
    const float (&world_pos)[3],
    float viewport_width,
    float viewport_height,
    float& out_screen_x,
    float& out_screen_y,
    bool& out_on_screen) noexcept {
    out_screen_x  = 0.0f;
    out_screen_y  = 0.0f;
    out_on_screen = false;
    if (!(viewport_width > 1.0f) || !(viewport_height > 1.0f) || !IsFinite3(world_pos)) {
        return false;
    }
    const float* m  = view_proj;
    const float  wx = world_pos[0];
    const float  wy = world_pos[1];
    const float  wz = world_pos[2];
    const float cx = wx * m[0] + wy * m[4] + wz * m[8]  + m[12];
    const float cy = wx * m[1] + wy * m[5] + wz * m[9]  + m[13];
    const float cw = wx * m[3] + wy * m[7] + wz * m[11] + m[15];
    // 近裁剪严格要求 w > 0.05f，杜绝镜头极近或背后实体投影爆炸为长条线条/NaN 顶点
    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(cw) || !(cw > 0.05f)) {
        return false;
    }
    const float inv_w = 1.0f / cw;
    const float ndc_x = cx * inv_w;
    const float ndc_y = cy * inv_w;
    if (!std::isfinite(ndc_x) || !std::isfinite(ndc_y)) {
        return false;
    }
    const bool  on_screen = (ndc_x >= -1.0f && ndc_x <= 1.0f && ndc_y >= -1.0f && ndc_y <= 1.0f);
    const float clamped_nx = std::clamp(ndc_x, -4.0f, 4.0f);
    const float clamped_ny = std::clamp(ndc_y, -4.0f, 4.0f);
    const float sx         = (clamped_nx * 0.5f + 0.5f) * viewport_width;
    const float sy         = (0.5f - clamped_ny * 0.5f) * viewport_height;
    if (!std::isfinite(sx) || !std::isfinite(sy)) {
        return false;
    }
    out_screen_x  = sx;
    out_screen_y  = sy;
    out_on_screen = on_screen;
    return true;
}

// ============================================================================
// 4. HealthComponent 批量扫描：35种威胁预警 + 全敌种死亡追踪 + 飞鹰安全半径计数
// ============================================================================
void WorldEnemiesReader::ScanHealthComponent(
    WorldHudFrameSnapshot& io_snapshot,
    const Settings& settings,
    float viewport_width,
    float viewport_height,
    double now_s,
    bool* out_scan_aborted) noexcept {
    if (out_scan_aborted != nullptr) {
        *out_scan_aborted = false;
    }
    const bool want_threats   = config::IsProximityModuleActive(settings);
    const bool want_breakdown = config::IsKillModuleActive(settings);
    io_snapshot.threat_count     = 0;
    io_snapshot.closest_threat_m = kNoThreatDistance;
    cached_threat_count_         = 0;
    cached_closest_threat_m_     = kNoThreatDistance;
    last_health_scan_s_          = now_s;
    diag_.last_health_active     = 0u;
    diag_.last_classified_alive  = 0u;
    diag_.faction_view_ok        = false;

    // 每轮扫描先清除 on_map 实时在场标记，扫描存活实体时重新置位
    for (auto& b : matrix_buckets_) {
        if (b.used) {
            b.on_map = false;
        }
    }

    std::uintptr_t health = 0u;
    if (!safe_mem::SafeReadGameGlobalPtr(enemies_rva::kHealthComponentSingleton, health)) {
        return;
    }
    std::uint32_t capacity = 0u;
    std::uint32_t active   = 0u;
    if (!safe_mem::SafeRead(health + field::kHealthActiveCount, active)) {
        return;
    }
    if (safe_mem::SafeRead(health + field::kHealthCapacity, capacity) && capacity > 0u && active > capacity) {
        active = capacity;
    }
    active = std::min(active, kMaxActiveHealthScan);
    diag_.last_health_active = active;

    std::uintptr_t desc_arr = 0u;
    std::uintptr_t rt_arr   = 0u;
    std::uintptr_t ext_arr  = 0u;
    const bool has_ext = (active > 0u) && safe_mem::SafeReadPtr(health + field::kHealthExtArray, ext_arr);
    if (active > 0u &&
        (!safe_mem::SafeReadPtr(health + field::kHealthDescArray, desc_arr) ||
         !safe_mem::SafeReadPtr(health + field::kHealthRuntimeArray, rt_arr))) {
        return;
    }

    std::uint32_t sentinel0 = 0xFFFFFFFFu;
    std::uint32_t sentinel1 = 0xFFFFFFFFu;
    (void)safe_mem::SafeRead(safe_mem::ResolveGameRva(enemies_rva::kInvalidEntitySentinel0), sentinel0);
    (void)safe_mem::SafeRead(safe_mem::ResolveGameRva(enemies_rva::kInvalidEntitySentinel1), sentinel1);

    std::uint32_t squad_avatars[kMaxSquadMembers]{};
    float         squad_pos[kMaxSquadMembers][3]{};
    bool          squad_pos_ok[kMaxSquadMembers]{};
    float         ref_pos[3]{};
    bool          have_ref         = false;
    std::int32_t  local_slot       = -1;
    std::int32_t  first_valid_slot = -1;

    for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
        const SquadMemberSnapshot& m = io_snapshot.squad[i];
        if (!m.valid) {
            continue;
        }
        if (first_valid_slot < 0) {
            first_valid_slot = static_cast<std::int32_t>(i);
        }
        if (m.is_local && local_slot < 0) {
            local_slot = static_cast<std::int32_t>(i);
        }
        squad_avatars[i] = static_cast<std::uint32_t>(m.unit_ref & 0xFFFFFFFFULL);
        const float (&wp)[3] = m.world_pos;
        const bool wp_nonzero = (wp[0] != 0.0f || wp[1] != 0.0f || wp[2] != 0.0f);
        if (IsFinite3(wp) && (m.world_pos_valid || wp_nonzero)) {
            squad_pos[i][0] = wp[0];
            squad_pos[i][1] = wp[1];
            squad_pos[i][2] = wp[2];
            squad_pos_ok[i] = true;
            if (m.is_local && !have_ref) {
                ref_pos[0] = wp[0];
                ref_pos[1] = wp[1];
                ref_pos[2] = wp[2];
                have_ref   = true;
            }
        }
    }
    if (local_slot < 0) {
        local_slot = first_valid_slot;
    }
    if (!have_ref && cam_valid_) {
        ref_pos[0] = cam_pos_[0];
        ref_pos[1] = cam_pos_[1];
        ref_pos[2] = cam_pos_[2];
        have_ref   = true;
    }

    const std::uintptr_t exe_base = ResolveExeBase();

    auto refresh_us_view = [&](UnitStorageView& dst) noexcept {
        (void)ResolveUnitStorageView(exe_base, dst);
        cached_us_view_.world_ptr     = last_world_ptr_;
        cached_us_view_.exe_base      = exe_base;
        cached_us_view_.reg           = dst.reg;
        cached_us_view_.gens          = dst.gens;
        cached_us_view_.objs          = dst.objs;
        cached_us_view_.count         = dst.count;
        cached_us_view_.refresh_frame = frame_counter_;
        cached_us_view_.valid         = dst.valid;
    };

    UnitStorageView us_view{};
    bool us_view_refreshed_this_scan = false;
    if (cached_us_view_.valid &&
        last_world_ptr_ != 0u &&
        cached_us_view_.world_ptr == last_world_ptr_ &&
        cached_us_view_.exe_base == exe_base &&
        (frame_counter_ - cached_us_view_.refresh_frame) < kViewCacheRefreshStride) {
        us_view.reg   = cached_us_view_.reg;
        us_view.gens  = cached_us_view_.gens;
        us_view.objs  = cached_us_view_.objs;
        us_view.count = cached_us_view_.count;
        us_view.valid = true;
    } else {
        refresh_us_view(us_view);
        us_view_refreshed_this_scan = true;
    }

    auto refresh_faction_view = [&](FactionView& dst) noexcept {
        (void)ResolveFactionView(dst);
        cached_faction_view_.world_ptr     = last_world_ptr_;
        cached_faction_view_.slots         = dst.map.slots;
        cached_faction_view_.cap           = dst.map.cap;
        cached_faction_view_.empty_key     = dst.map.empty_key;
        cached_faction_view_.mult          = dst.map.mult;
        cached_faction_view_.rows          = dst.rows;
        cached_faction_view_.refresh_frame = frame_counter_;
        cached_faction_view_.valid         = dst.valid;
        diag_.faction_view_ok              = dst.valid;
    };

    FactionView faction_view{};
    bool faction_view_refreshed_this_scan = false;
    if (cached_faction_view_.valid &&
        last_world_ptr_ != 0u &&
        cached_faction_view_.world_ptr == last_world_ptr_ &&
        (frame_counter_ - cached_faction_view_.refresh_frame) < kViewCacheRefreshStride) {
        faction_view.map.slots     = cached_faction_view_.slots;
        faction_view.map.cap       = cached_faction_view_.cap;
        faction_view.map.empty_key = cached_faction_view_.empty_key;
        faction_view.map.mult      = cached_faction_view_.mult;
        faction_view.rows          = cached_faction_view_.rows;
        faction_view.valid         = true;
        diag_.faction_view_ok      = true;
    } else {
        refresh_faction_view(faction_view);
        faction_view_refreshed_this_scan = true;
    }

    const float alert_dist = std::isfinite(settings.proximity.alert_distance_m)
                                 ? std::max(0.0f, settings.proximity.alert_distance_m)
                                 : 20.0f;
    const float boss_alarm_dist = std::isfinite(settings.proximity.boss_distance_m)
                                      ? std::max(0.0f, settings.proximity.boss_distance_m)
                                      : 60.0f;
    const float scan_rad = std::isfinite(settings.proximity.scan_radius_m)
                               ? std::max(0.0f, settings.proximity.scan_radius_m)
                               : 115.0f;
    // 确保 100m 档 Boss 的 110m 离场迟滞完整保留在候选池中（至少 max(115m, boss_alarm_dist + 15m)）
    const float max_radius = std::clamp(
        std::max({115.0f,
                  boss_alarm_dist + 15.0f,
                  alert_dist * 1.25f + 5.0f,
                  scan_rad}),
        115.0f, 300.0f);
    const float max_radius_sq = max_radius * max_radius;

    // 飞鹰安全半径活体敌人数统计（随每次全量 HealthComponent 扫描同步刷新，先比对平方距离再按需开方）
    const bool   do_nearby        = have_ref;
    const float  nearby_radius    = std::clamp(settings.eagle.safe_radius_m, 10.0f, 200.0f);
    const float  nearby_radius_sq = nearby_radius * nearby_radius;
    std::int32_t nearby_count     = 0;

    std::array<TrackedEntity, kTrackTableSize>& cur  = track_cur_is_a_ ? track_a_ : track_b_;
    std::array<TrackedEntity, kTrackTableSize>& next = track_cur_is_a_ ? track_b_ : track_a_;
    next.fill(TrackedEntity{});

    auto find_in_table = [](const std::array<TrackedEntity, kTrackTableSize>& tbl,
                            std::uint32_t eid) noexcept -> const TrackedEntity* {
        std::size_t s = TrackSlotFor(eid);
        for (std::size_t probe = 0; probe < kMaxTrackProbes; ++probe) {
            const TrackedEntity& e = tbl[s];
            if (e.entity_id == 0u) {
                return nullptr;
            }
            if (e.entity_id == eid) {
                return &e;
            }
            s = (s + 1u) & (kTrackTableSize - 1u);
        }
        return nullptr;
    };

    auto compute_nearest_squad = [&](const float (&p)[3],
                                     float& out_dist_m,
                                     std::int32_t& out_slot) noexcept {
        float        best_d_sq = 1.0e18f;
        std::int32_t best_slot = -1;
        for (std::size_t si = 0; si < kMaxSquadMembers; ++si) {
            if (!squad_pos_ok[si]) {
                continue;
            }
            const float d_sq = DistanceSq3(p, squad_pos[si]);
            if (std::isfinite(d_sq) && d_sq < best_d_sq) {
                best_d_sq = d_sq;
                best_slot = static_cast<std::int32_t>(si);
            }
        }
        if (best_slot >= 0) {
            out_dist_m = std::sqrt(best_d_sq);
            out_slot   = best_slot;
        } else if (have_ref) {
            const float d = Distance3(p, ref_pos);
            if (std::isfinite(d)) {
                out_dist_m = d;
            }
            if (out_slot < 0) {
                out_slot = local_slot;
            }
        }
    };

    auto fill_pending_spatial = [&](PendingDeath& pd, const float (&p)[3], bool has_p) noexcept {
        pd.has_death_pos = has_p && IsFinite3(p);
        for (std::size_t si = 0; si < kMaxSquadMembers; ++si) {
            pd.slot_dist_m[si]     = kNoThreatDistance;
            pd.slot_dist_valid[si] = false;
        }
        if (!pd.has_death_pos) {
            pd.death_pos[0] = pd.death_pos[1] = pd.death_pos[2] = 0.0f;
            return;
        }
        pd.death_pos[0] = p[0];
        pd.death_pos[1] = p[1];
        pd.death_pos[2] = p[2];
        for (std::size_t si = 0; si < kMaxSquadMembers; ++si) {
            if (!squad_pos_ok[si]) {
                continue;
            }
            const float d = Distance3(p, squad_pos[si]);
            if (std::isfinite(d)) {
                pd.slot_dist_m[si]     = d;
                pd.slot_dist_valid[si] = true;
            }
        }
    };

    auto resolve_verified_pos = [&](std::uintptr_t desc_ptr,
                                    const field::EntityDescriptorRaw& expect_desc,
                                    float (&out_p)[3]) noexcept -> bool {
        bool stale_view = false;
        bool pos_ok_raw = ResolveUnitPositionCached(us_view, expect_desc.unit_ref, out_p, &stale_view);
        if (!pos_ok_raw && stale_view && !us_view_refreshed_this_scan) {
            refresh_us_view(us_view);
            us_view_refreshed_this_scan = true;
            pos_ok_raw = ResolveUnitPositionCached(us_view, expect_desc.unit_ref, out_p, nullptr);
        }
        if (!pos_ok_raw) {
            return false;
        }
        field::EntityDescriptorRaw desc_after{};
        if (!safe_mem::SafeRead(desc_ptr, desc_after) ||
            desc_after.entity_id != expect_desc.entity_id ||
            desc_after.unit_ref != expect_desc.unit_ref ||
            desc_after.type_hash != expect_desc.type_hash) {
            out_p[0] = out_p[1] = out_p[2] = 0.0f;
            return false;
        }
        return true;
    };

    std::size_t   cand_count         = 0;
    std::uint32_t classified_alive   = 0u;
    std::size_t   staged_death_count = 0;
    std::uint32_t staged_death_diag  = 0u;
    bool          scan_aborted       = false;

    for (std::uint32_t base = 0; base < active; base += static_cast<std::uint32_t>(kHealthChunk)) {
        // 每块读取前复核 HealthComponent 活跃计数与核心 SOA 指针（ext_arr 可选，不阻断扫描）
        std::uint32_t  live_now = 0u;
        std::uintptr_t cur_desc = 0u;
        std::uintptr_t cur_rt   = 0u;
        if (!safe_mem::SafeRead(health + field::kHealthActiveCount, live_now) ||
            !safe_mem::SafeReadPtr(health + field::kHealthDescArray, cur_desc) ||
            !safe_mem::SafeReadPtr(health + field::kHealthRuntimeArray, cur_rt) ||
            cur_desc != desc_arr || cur_rt != rt_arr) {
            scan_aborted = true;
            break;
        }
        const std::uint32_t safe_active = std::min(active, live_now);
        if (base >= safe_active) {
            break;
        }
        const std::size_t n = std::min<std::size_t>(kHealthChunk, safe_active - base);

        const bool desc_chunk_ok = safe_mem::SafeReadMemory(
            desc_arr + static_cast<std::uintptr_t>(base) * sizeof(std::uintptr_t),
            chunk_desc_ptrs_.data(), n * sizeof(std::uintptr_t));
        const bool rt_chunk_ok = safe_mem::SafeReadMemory(
            rt_arr + static_cast<std::uintptr_t>(base) * field::kRuntimeStride,
            chunk_runtime_.data(), n * field::kRuntimeStride);

        std::uintptr_t cur_ext = 0u;
        const bool block_has_ext = has_ext &&
                                   safe_mem::SafeReadPtr(health + field::kHealthExtArray, cur_ext) &&
                                   (cur_ext == ext_arr);
        bool ext_chunk_ok = false;
        if (block_has_ext) {
            ext_chunk_ok = safe_mem::SafeReadMemory(
                ext_arr + static_cast<std::uintptr_t>(base) * field::kExtStride,
                chunk_ext_.data(), n * field::kExtStride);
        }

        for (std::size_t k = 0; k < n; ++k) {
            const std::uintptr_t idx_global = static_cast<std::uintptr_t>(base) + k;

            // 块读失败时逐条安全降级，绝不整块丢弃 32 个实体
            std::uintptr_t dptr = 0u;
            if (desc_chunk_ok) {
                dptr = chunk_desc_ptrs_[k];
            } else if (!safe_mem::SafeReadPtr(desc_arr + idx_global * sizeof(std::uintptr_t), dptr)) {
                continue;
            }
            if (!safe_mem::IsCanonicalUserAddress(dptr)) {
                continue;
            }

            std::int32_t  hp     = 0;
            std::uint32_t dstate = 0u;
            if (rt_chunk_ok) {
                std::memcpy(&hp, chunk_runtime_.data() + k * field::kRuntimeStride + field::kRuntimeHpOff, sizeof(hp));
                std::memcpy(&dstate, chunk_runtime_.data() + k * field::kRuntimeStride + field::kRuntimeDeathOff, sizeof(dstate));
            } else {
                const std::uintptr_t rt_elem = rt_arr + idx_global * field::kRuntimeStride;
                if (!safe_mem::SafeRead(rt_elem + field::kRuntimeHpOff, hp) ||
                    !safe_mem::SafeRead(rt_elem + field::kRuntimeDeathOff, dstate)) {
                    continue;
                }
            }

            std::int32_t max_hp = 0;
            bool         ext_ok = false;
            if (ext_chunk_ok) {
                std::memcpy(&max_hp, chunk_ext_.data() + k * field::kExtStride + field::kExtMaxHpOff, sizeof(max_hp));
                ext_ok = true;
            } else if (block_has_ext) {
                ext_ok = safe_mem::SafeRead(
                    ext_arr + idx_global * field::kExtStride + field::kExtMaxHpOff, max_hp);
            }

            const bool  valid_ext_max_hp = ext_ok && (max_hp > 0) && (max_hp <= 10000000);
            const float max_hp_f = valid_ext_max_hp
                                       ? static_cast<float>(max_hp)
                                       : ((hp > 0 && hp <= 10000000) ? static_cast<float>(hp) : 0.0f);
            const bool  alive    = (hp > 0) && (dstate < 2u);

            field::EntityDescriptorRaw desc{};
            if (!safe_mem::SafeRead(dptr, desc)) {
                continue;
            }
            const std::uint32_t eid = desc.entity_id;
            if (eid == 0u || eid == sentinel0 || eid == sentinel1 || desc.type_hash == 0ULL) {
                continue;
            }

            bool is_squad = false;
            for (const std::uint32_t a : squad_avatars) {
                if (a != 0u && a == eid) {
                    is_squad = true;
                    break;
                }
            }
            if (is_squad) {
                continue;
            }

            // FactionComponent (4B uint32_t 步长) 严格阵营校验：排除超级地球友方单位/炮塔，保留真实阵营供分类兜底
            std::uint32_t entity_faction = 0u;
            if (faction_view.valid) {
                bool fac_read_err = false;
                bool fac_ok       = QueryEntityFaction4B(faction_view, eid, entity_faction, &fac_read_err);
                if (!fac_ok && fac_read_err && !faction_view_refreshed_this_scan) {
                    refresh_faction_view(faction_view);
                    faction_view_refreshed_this_scan = true;
                    if (faction_view.valid) {
                        fac_ok = QueryEntityFaction4B(faction_view, eid, entity_faction, nullptr);
                    }
                }
                if (fac_ok && entity_faction == field::kFactionSuperEarth) {
                    continue;
                }
            }

            const TrackedEntity* prev      = find_in_table(cur, eid);
            const bool           same_prev = (prev != nullptr && prev->type_hash == desc.type_hash);
            const float          effective_max_hp =
                (max_hp_f > 0.0f) ? max_hp_f
                                  : ((same_prev && prev->max_hp > 0.0f) ? prev->max_hp : 0.0f);

            const Classification cls = Classify(desc.type_hash, effective_max_hp, entity_faction);
            if (!cls.is_enemy && !cls.is_structure) {
                continue;
            }

            if (alive) {
                ++classified_alive;
            }

            // 飞鹰安全半径计数 + 追踪位置更新：
            //   - 飞鹰安全半径先比对平方距离 dist_sq <= nearby_radius_sq（免开方）；
            //   - !want_breakdown 时跳过建筑/设施实体的 resolve_verified_pos！
            float        pos[3]{};
            bool         pos_ok               = false;
            float        tracked_dist_m       = same_prev ? prev->last_dist_m : kNoThreatDistance;
            std::int32_t tracked_nearest_slot = same_prev ? prev->nearest_slot : local_slot;
            const bool   skip_structure_pos   = (!want_breakdown && cls.is_structure);

            if (alive && !skip_structure_pos &&
                ((do_nearby && cls.is_enemy) || (want_breakdown && (cls.is_enemy || cls.is_structure)))) {
                pos_ok = resolve_verified_pos(dptr, desc, pos);
                if (pos_ok) {
                    if (do_nearby && cls.is_enemy) {
                        const float dist_sq = DistanceSq3(pos, ref_pos);
                        if (std::isfinite(dist_sq) && dist_sq <= nearby_radius_sq) {
                            ++nearby_count;
                        }
                    }
                    if (want_breakdown || cls.heavy_kill) {
                        compute_nearest_squad(pos, tracked_dist_m, tracked_nearest_slot);
                    }
                }
            }

            // 在场敌种登记（供原版分隔线下方敌种明细 0 杀 10s 内预显与 on_map 标记）
            if (alive && want_breakdown) {
                (void)TouchEnemyMatrixBucket(
                    desc.type_hash,
                    cls.name_zh,
                    cls.name_en,
                    cls.heavy_kill,
                    cls.is_structure,
                    io_snapshot.mission_time_sec,
                    true);
            }

            // ---- 全敌种双缓冲生命周期追踪（检测上一轮存活 -> 本轮死亡跃迁）----
            if (want_breakdown || cls.heavy_kill) {
                TrackedEntity rec{};
                rec.entity_id            = eid;
                rec.unit_ref             = desc.unit_ref;
                rec.type_hash            = desc.type_hash;
                rec.last_hp              = hp;
                rec.max_hp               = same_prev ? std::max(effective_max_hp, prev->max_hp) : effective_max_hp;
                if (pos_ok) {
                    rec.last_pos[0]  = pos[0];
                    rec.last_pos[1]  = pos[1];
                    rec.last_pos[2]  = pos[2];
                    rec.has_last_pos = true;
                } else if (same_prev && prev->has_last_pos) {
                    rec.last_pos[0]  = prev->last_pos[0];
                    rec.last_pos[1]  = prev->last_pos[1];
                    rec.last_pos[2]  = prev->last_pos[2];
                    rec.has_last_pos = true;
                }
                rec.last_dist_m          = tracked_dist_m;
                rec.nearest_slot         = tracked_nearest_slot;
                rec.was_alive            = alive;
                rec.was_damaged          = (rec.max_hp > 0.0f && static_cast<float>(hp) < rec.max_hp) ||
                                           (same_prev && (prev->was_damaged || hp < prev->last_hp));
                rec.counts_as_heavy_kill = cls.heavy_kill;
                rec.is_structure         = cls.is_structure;
                rec.name_zh              = cls.name_zh;
                rec.name_en              = cls.name_en;

                if (alive) {
                    rec.counted_dead = false;
                } else if (same_prev) {
                    rec.counted_dead = prev->counted_dead;
                    if (prev->was_alive && !prev->counted_dead) {
                        rec.counted_dead = true;
                        // 先暂存至本轮本地缓冲 staged_deaths_，仅在完整扫完 (!scan_aborted) 翻转追踪表时原子提交，
                        // 防止后半段 SOA 扩容中止导致未翻表并在下一轮重复计数同一死亡事件
                        if (staged_death_count < kMaxPendingDeaths &&
                            (pending_count_ + staged_death_count) < kMaxPendingDeaths) {
                            // 计算死亡位置与各在队潜兵距离（供同批多人增量距离配对与建筑/超时兜底归属）
                            std::int32_t nearest_slot = tracked_nearest_slot;
                            if (!pos_ok && !skip_structure_pos) {
                                pos_ok = resolve_verified_pos(dptr, desc, pos);
                            }
                            float death_p[3]{};
                            bool  has_death_p = false;
                            if (pos_ok) {
                                death_p[0]  = pos[0];
                                death_p[1]  = pos[1];
                                death_p[2]  = pos[2];
                                has_death_p = true;
                                rec.last_pos[0]  = pos[0];
                                rec.last_pos[1]  = pos[1];
                                rec.last_pos[2]  = pos[2];
                                rec.has_last_pos = true;
                                float death_dist = tracked_dist_m;
                                compute_nearest_squad(pos, death_dist, nearest_slot);
                            } else if (rec.has_last_pos) {
                                death_p[0]  = rec.last_pos[0];
                                death_p[1]  = rec.last_pos[1];
                                death_p[2]  = rec.last_pos[2];
                                has_death_p = true;
                            }
                            if (nearest_slot < 0) {
                                nearest_slot = local_slot;
                            }
                            PendingDeath& pd = staged_deaths_[staged_death_count];
                            pd               = PendingDeath{};
                            pd.type_hash     = desc.type_hash;
                            pd.name_zh       = cls.name_zh;
                            pd.name_en       = cls.name_en;
                            pd.detect_time_s = now_s;
                            pd.nearest_slot  = nearest_slot;
                            fill_pending_spatial(pd, death_p, has_death_p);
                            pd.is_heavy      = cls.heavy_kill;
                            pd.is_structure  = cls.is_structure;
                            pd.soft_vanish   = false;
                            pd.was_damaged   = true;
                            ++staged_death_count;
                            ++staged_death_diag;
                        }
                    }
                } else {
                    rec.counted_dead = true; // 首次见到即已死亡：不重复记杀
                }

                {
                    std::size_t s = TrackSlotFor(eid);
                    for (std::size_t probe = 0; probe < kMaxTrackProbes; ++probe) {
                        if (next[s].entity_id == 0u) {
                            next[s] = rec;
                            break;
                        }
                        s = (s + 1u) & (kTrackTableSize - 1u);
                    }
                }
            }

            // ---- 距离预警候选（严格尊重 01 声音模块 35 种独立开关；Boss 级含利维坦永不被普通怪挤出候选池）----
            if (!want_threats || !alive || !cls.proximity || !have_ref) {
                continue;
            }
            if (cls.is_whitelist_35 && !IsProximityEnemyHashEnabled(settings.proximity, desc.type_hash)) {
                continue;
            }
            if (desc.type_hash == kHashLeviathanVariant &&
                !IsProximityEnemyHashEnabled(settings.proximity, kHashLeviathan)) {
                continue;
            }
            if (desc.type_hash == kHashVoxEngineVariant &&
                !IsProximityEnemyHashEnabled(settings.proximity, kHashVoxEngine)) {
                continue;
            }
            if (desc.type_hash == kHashDragonroach &&
                !IsProximityEnemyHashEnabled(settings.proximity, kHashDragonroach)) {
                continue;
            }
            if (desc.type_hash == kHashHarvesterVariant3 &&
                !IsProximityEnemyHashEnabled(settings.proximity, kHashHarvesterMk1) &&
                !IsProximityEnemyHashEnabled(settings.proximity, kHashHarvesterMk2)) {
                continue;
            }
            const bool is_boss_cand    = cls.is_boss || (cls.tier == ThreatTier_Apex);
            const bool prioritize_boss = settings.proximity.boss_sound_enabled;
            if (!pos_ok && !skip_structure_pos) {
                pos_ok = resolve_verified_pos(dptr, desc, pos);
            }
            if (!pos_ok) {
                continue;
            }
            const float dist_sq = DistanceSq3(pos, ref_pos);
            if (!std::isfinite(dist_sq) || dist_sq > max_radius_sq) {
                continue;
            }
            const float dist = std::sqrt(dist_sq);
            if (!std::isfinite(dist) || dist > max_radius) {
                continue;
            }
            std::size_t target_idx = cand_count;
            if (cand_count < kMaxThreatCandidates) {
                ++cand_count;
            } else if (prioritize_boss) {
                // 开启 Boss 专属音时：候选池满 256 优先保留 Boss；Boss 候选优先替换最远非 Boss（全为 Boss 时替换更远 Boss），
                // 非 Boss 候选仅替换更远的非 Boss，避免近处普通重甲在极密集战场被无故丢弃
                std::size_t evict_idx   = kMaxThreatCandidates;
                float       evict_dist  = -1.0f;
                bool        found_non_b = false;
                for (std::size_t ci = 0; ci < kMaxThreatCandidates; ++ci) {
                    const ThreatCandidate& existing = candidates_[ci];
                    if (!existing.is_boss) {
                        if (is_boss_cand) {
                            if (!found_non_b || existing.dist_m > evict_dist) {
                                found_non_b = true;
                                evict_idx   = ci;
                                evict_dist  = existing.dist_m;
                            }
                        } else if (existing.dist_m > dist && (!found_non_b || existing.dist_m > evict_dist)) {
                            found_non_b = true;
                            evict_idx   = ci;
                            evict_dist  = existing.dist_m;
                        }
                    } else if (is_boss_cand && !found_non_b && existing.dist_m > dist && existing.dist_m > evict_dist) {
                        evict_idx  = ci;
                        evict_dist = existing.dist_m;
                    }
                }
                if (evict_idx >= kMaxThreatCandidates) {
                    continue;
                }
                target_idx = evict_idx;
            } else {
                // 关闭 Boss 专属音时：候选池满 256 严格按距离公平竞争，绝不让 100m 外 Boss 挤掉 20m 内普通重甲
                std::size_t evict_idx  = kMaxThreatCandidates;
                float       evict_dist = dist;
                for (std::size_t ci = 0; ci < kMaxThreatCandidates; ++ci) {
                    if (candidates_[ci].dist_m > evict_dist) {
                        evict_idx  = ci;
                        evict_dist = candidates_[ci].dist_m;
                    }
                }
                if (evict_idx >= kMaxThreatCandidates) {
                    continue;
                }
                target_idx = evict_idx;
            }
            ThreatCandidate& tc = candidates_[target_idx];
            tc.dist_m           = dist;
            tc.is_boss          = is_boss_cand;
            tc.health_dense_idx = static_cast<std::uint32_t>(idx_global);
            tc.has_health_idx   = true;
            tc.item             = ProximityThreatItem{};
            tc.item.unit_ref    = (static_cast<std::uint64_t>(desc.unit_ref) << 32) | eid;
            tc.item.type_hash   = desc.type_hash;
            tc.item.world_pos[0] = pos[0];
            tc.item.world_pos[1] = pos[1];
            tc.item.world_pos[2] = pos[2] + AnchorLiftForTier(cls.tier);
            tc.item.distance_m  = dist;
            tc.item.hp          = static_cast<float>(hp);
            tc.item.hp_max      = (effective_max_hp > 0.0f) ? effective_max_hp : max_hp_f;
            tc.item.tier        = cls.tier;
            CopyUtf8(tc.item.name_zh, cls.name_zh);
        }
    }

    diag_.last_classified_alive = classified_alive;

    if (out_scan_aborted != nullptr) {
        *out_scan_aborted = scan_aborted;
    }

    // 仅在完整扫完（未因 SOA 扩容中途退出）时提交本轮暂存死亡、执行 Vanished Entity 捕获并翻转追踪缓冲
    if (!scan_aborted) {
        for (std::size_t si = 0; si < staged_death_count && pending_count_ < kMaxPendingDeaths; ++si) {
            pending_[(pending_head_ + pending_count_) % kMaxPendingDeaths] = staged_deaths_[si];
            ++pending_count_;
        }
        diag_.total_deaths_detected += staged_death_diag;

        if (want_breakdown) {
            bool        corpse_loaded      = false;
            bool        corpse_view_ok_now = false;
            std::size_t corpse_count       = 0u;

            for (const TrackedEntity& e : cur) {
                if (e.entity_id == 0u || !e.was_alive || e.counted_dead) {
                    continue;
                }
                if (find_in_table(next, e.entity_id) != nullptr) {
                    continue;
                }

                // 懒加载一次 CorpseComponent 活跃表（最多 512 个 source_eid）
                if (!corpse_loaded) {
                    corpse_loaded        = true;
                    corpse_view_ok_now   = LoadCorpseSourceEids(corpse_eids_, corpse_count, sentinel0, sentinel1);
                    diag_.corpse_view_ok = corpse_view_ok_now;
                }

                const bool in_corpse = corpse_view_ok_now && ContainsCorpseEid(corpse_eids_, corpse_count, e.entity_id);
                bool should_enqueue = false;
                bool soft_vanish    = false;

                if (in_corpse) {
                    should_enqueue = true;
                    soft_vanish    = false;
                    ++diag_.corpse_confirmed_deaths;
                } else if (e.is_structure && e.last_dist_m <= 250.0f) {
                    should_enqueue = true;
                    soft_vanish    = false;
                } else if (e.last_dist_m <= 180.0f) {
                    // 未入尸体表的普通敌军瞬消（含受伤后脱战消失与满血瞬消）一律走 soft_vanish，严守官方增量零假杀门槛
                    should_enqueue = true;
                    soft_vanish    = true;
                }

                if (should_enqueue && pending_count_ < kMaxPendingDeaths) {
                    PendingDeath& pd = pending_[(pending_head_ + pending_count_) % kMaxPendingDeaths];
                    pd               = PendingDeath{};
                    pd.type_hash     = e.type_hash;
                    pd.name_zh       = e.name_zh;
                    pd.name_en       = e.name_en;
                    pd.detect_time_s = now_s;
                    pd.nearest_slot  = (e.nearest_slot >= 0 && e.nearest_slot < static_cast<std::int32_t>(kMaxSquadMembers))
                                           ? e.nearest_slot
                                           : local_slot;
                    fill_pending_spatial(pd, e.last_pos, e.has_last_pos);
                    pd.is_heavy      = e.counts_as_heavy_kill;
                    pd.is_structure  = e.is_structure;
                    pd.soft_vanish   = soft_vanish;
                    pd.was_damaged   = e.was_damaged;
                    ++pending_count_;
                    if (!soft_vanish) {
                        ++diag_.total_deaths_detected;
                    }
                }
            }

            if (!corpse_loaded) {
                diag_.corpse_view_ok = ProbeCorpseComponentView();
            }
        }

        track_cur_is_a_ = !track_cur_is_a_;
    }

    if (active == 0u) {
        nearby_alive_enemies_                = 0;
        io_snapshot.nearby_alive_enemy_count = 0;
    } else if (do_nearby && !scan_aborted) {
        nearby_alive_enemies_ = nearby_count;
        next_nearby_count_s_  = now_s + kNearbyCountIntervalSec;
    }
    if (nearby_alive_enemies_ >= 0) {
        io_snapshot.nearby_alive_enemy_count = nearby_alive_enemies_;
    }

    if (scan_aborted) {
        // 中途因 SOA 重址中止：不发布半截扫描威胁，下帧立即重试完整扫描
        cached_threat_count_ = -1;
        last_health_scan_s_  = -100.0;
        return;
    }

    if (!want_threats || cand_count == 0) {
        return;
    }
    const std::size_t out_n = std::min(cand_count, kMaxProximityThreats);
    const bool prioritize_boss_cap = settings.proximity.boss_sound_enabled;
    if (cand_count > kMaxProximityThreats) {
        // 开启 Boss 专属音时：截断至 32 槽前优先保留 Boss 级候选（按距离由近及远），再由近到远填满普通高危目标；
        // 关闭 Boss 专属音时：严格按距离由近及远公平保留最近 32 威胁，杜绝 100m 外 Boss 挤掉 20m 内普通重甲！
        std::partial_sort(candidates_.begin(),
                          candidates_.begin() + static_cast<std::ptrdiff_t>(out_n),
                          candidates_.begin() + static_cast<std::ptrdiff_t>(cand_count),
                          [prioritize_boss_cap](const ThreatCandidate& a, const ThreatCandidate& b) noexcept {
                              if (prioritize_boss_cap && (a.is_boss != b.is_boss)) {
                                  return a.is_boss;
                              }
                              return a.dist_m < b.dist_m;
                          });
    }
    // 对已保留的 <= 32 条威胁统一按距离由近及远排序，保证 closest_threat_m == threats[0].distance_m
    std::sort(candidates_.begin(),
              candidates_.begin() + static_cast<std::ptrdiff_t>(out_n),
              [](const ThreatCandidate& a, const ThreatCandidate& b) noexcept { return a.dist_m < b.dist_m; });

    const bool project = io_snapshot.view_proj_valid && viewport_width > 1.0f && viewport_height > 1.0f;
    for (std::size_t i = 0; i < out_n; ++i) {
        ProximityThreatItem& out = io_snapshot.threats[i];
        out = candidates_[i].item;
        if (project) {
            (void)ProjectWorldToScreen(io_snapshot.view_proj, out.world_pos, viewport_width, viewport_height,
                                       out.screen_x, out.screen_y, out.on_screen);
        }
        cached_threats_[i]                = out;
        CachedThreatMeta& meta            = cached_threat_meta_[i];
        meta                              = CachedThreatMeta{};
        meta.entity_id                    = static_cast<std::uint32_t>(out.unit_ref & 0xFFFFFFFFULL);
        meta.unit_ref                     = static_cast<std::uint32_t>(out.unit_ref >> 32u);
        meta.health_dense_idx             = candidates_[i].health_dense_idx;
        meta.has_health_idx               = candidates_[i].has_health_idx;
    }
    io_snapshot.threat_count     = static_cast<std::int32_t>(out_n);
    io_snapshot.closest_threat_m = candidates_[0].dist_m;
    cached_threat_count_         = io_snapshot.threat_count;
    cached_closest_threat_m_     = io_snapshot.closest_threat_m;
}

void WorldEnemiesReader::ReprojectCachedThreats(
    WorldHudFrameSnapshot& io_snapshot,
    const Settings& settings,
    float viewport_width,
    float viewport_height,
    double now_s,
    float safe_dt) noexcept {
    if (nearby_alive_enemies_ >= 0) {
        io_snapshot.nearby_alive_enemy_count = nearby_alive_enemies_;
    }
    if (!config::IsProximityModuleActive(settings) || cached_threat_count_ <= 0) {
        io_snapshot.threat_count     = 0;
        io_snapshot.closest_threat_m = kNoThreatDistance;
        return;
    }

    float ref_pos[3]{};
    bool  have_ref = false;
    for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
        const SquadMemberSnapshot& m = io_snapshot.squad[i];
        const bool wp_nonzero =
            (m.world_pos[0] != 0.0f || m.world_pos[1] != 0.0f || m.world_pos[2] != 0.0f);
        if (m.valid && m.is_local && IsFinite3(m.world_pos) && (m.world_pos_valid || wp_nonzero)) {
            ref_pos[0] = m.world_pos[0];
            ref_pos[1] = m.world_pos[1];
            ref_pos[2] = m.world_pos[2];
            have_ref   = true;
            break;
        }
    }
    if (!have_ref && cam_valid_) {
        ref_pos[0] = cam_pos_[0];
        ref_pos[1] = cam_pos_[1];
        ref_pos[2] = cam_pos_[2];
        have_ref   = true;
    }

    // 轻量读取 HealthComponent 头指针，供中间帧 O(1) 核验缓存威胁是否已死亡（避免死亡实体残影）
    std::uintptr_t health_desc_arr = 0u;
    std::uintptr_t health_rt_arr   = 0u;
    std::uint32_t  health_active   = 0u;
    bool           health_ok       = false;
    {
        std::uintptr_t health = 0u;
        if (safe_mem::SafeReadGameGlobalPtr(enemies_rva::kHealthComponentSingleton, health) &&
            safe_mem::SafeRead(health + field::kHealthActiveCount, health_active) &&
            health_active > 0u) {
            std::uint32_t capacity = 0u;
            if (safe_mem::SafeRead(health + field::kHealthCapacity, capacity) &&
                capacity > 0u && health_active > capacity) {
                health_active = capacity;
            }
            health_active = std::min(health_active, kMaxActiveHealthScan);
            health_ok = safe_mem::SafeReadPtr(health + field::kHealthDescArray, health_desc_arr) &&
                        safe_mem::SafeReadPtr(health + field::kHealthRuntimeArray, health_rt_arr);
        }
    }

    // 仅当 SquadReader 与本读取器测试 mock exe 基址不一致时，按需懒加载本地 UnitStorage 兜底
    UnitStorageView fallback_us_view{};
    bool            fallback_us_checked = false;

    const std::int32_t n = std::clamp(
        cached_threat_count_, std::int32_t{0}, static_cast<std::int32_t>(kMaxProximityThreats));
    const bool   project = io_snapshot.view_proj_valid && viewport_width > 1.0f && viewport_height > 1.0f;
    float        best_d  = kNoThreatDistance;
    std::int32_t kept_n  = 0;

    for (std::int32_t i = 0; i < n; ++i) {
        ProximityThreatItem item = cached_threats_[static_cast<std::size_t>(i)];
        CachedThreatMeta    meta = cached_threat_meta_[static_cast<std::size_t>(i)];

        // 1) 若能 O(1) 核验到该实体在 HealthComponent 已死亡，立即移除
        if (health_ok && meta.has_health_idx && meta.health_dense_idx < health_active) {
            std::uintptr_t dptr = 0u;
            if (safe_mem::SafeReadPtr(
                    health_desc_arr + static_cast<std::uintptr_t>(meta.health_dense_idx) * sizeof(std::uintptr_t),
                    dptr) &&
                safe_mem::IsCanonicalUserAddress(dptr)) {
                field::EntityDescriptorRaw desc{};
                if (safe_mem::SafeRead(dptr, desc) &&
                    desc.entity_id == meta.entity_id &&
                    desc.type_hash == item.type_hash) {
                    const std::uintptr_t rt_elem =
                        health_rt_arr + static_cast<std::uintptr_t>(meta.health_dense_idx) * field::kRuntimeStride;
                    std::int32_t  hp     = 0;
                    std::uint32_t dstate = 0u;
                    if (safe_mem::SafeRead(rt_elem + field::kRuntimeHpOff, hp) &&
                        safe_mem::SafeRead(rt_elem + field::kRuntimeDeathOff, dstate)) {
                        if (hp <= 0 || dstate >= 2u) {
                            continue; // 单位已死亡：立即剔除
                        }
                        item.hp = static_cast<float>(hp);
                    }
                } else {
                    // 稠密数组可能已压缩换槽，取消快捷索引，交由 ResolveUnitWorldPosition 与下轮全扫判定
                    meta.has_health_idx = false;
                }
            } else {
                meta.has_health_idx = false;
            }
        }

        // 2) 每帧调用 SquadReader::ResolveUnitWorldPosition 刷新最新 3D 世界坐标，杜绝 32-85ms 位置冻结
        const std::uint32_t uref = (meta.unit_ref != 0u)
                                       ? meta.unit_ref
                                       : static_cast<std::uint32_t>(item.unit_ref >> 32u);
        float fresh_ground[3]{};
        bool  pos_refreshed = false;
        if (uref != 0u && uref != 0xFFFFFFFFu) {
            pos_refreshed = SquadReader::ResolveUnitWorldPosition(uref, fresh_ground);
            if (!pos_refreshed) {
                const std::uintptr_t mock_exe = g_mock_exe_base.load(std::memory_order_acquire);
                if (mock_exe != 0u && SquadReader::GetExeModuleBase() != mock_exe) {
                    if (!fallback_us_checked) {
                        fallback_us_checked = true;
                        (void)ResolveUnitStorageView(mock_exe, fallback_us_view);
                    }
                    if (fallback_us_view.valid) {
                        pos_refreshed = ResolveUnitPositionCached(fallback_us_view, uref, fresh_ground);
                    }
                }
            }
        }

        if (pos_refreshed && IsFinite3(fresh_ground) &&
            std::fabs(fresh_ground[0]) <= 1.0e6f &&
            std::fabs(fresh_ground[1]) <= 1.0e6f &&
            std::fabs(fresh_ground[2]) <= 1.0e6f) {
            const float lift = AnchorLiftForTier(item.tier);
            item.world_pos[0]     = fresh_ground[0];
            item.world_pos[1]     = fresh_ground[1];
            item.world_pos[2]     = fresh_ground[2] + lift;
            meta.fail_since_s     = 0.0;
            meta.fail_elapsed_sec = 0.0f;
            meta.fail_count       = 0u;
        } else {
            if (meta.fail_since_s <= 0.0) {
                meta.fail_since_s = now_s;
            }
            if (safe_dt > 0.0f) {
                meta.fail_elapsed_sec += safe_dt;
            }
            if (meta.fail_count < 255u) {
                ++meta.fail_count;
            }
            const bool timed_out =
                (meta.fail_elapsed_sec >= static_cast<float>(kCachedThreatPosFailTimeoutSec)) ||
                ((now_s - meta.fail_since_s) >= kCachedThreatPosFailTimeoutSec) ||
                (meta.fail_count >= kCachedThreatPosFailMaxFrames);
            if (timed_out) {
                continue; // 单位死亡/读取失败且超时：移除缓存威胁，绝不冻结在旧坐标
            }
        }

        if (have_ref && IsFinite3(item.world_pos)) {
            const float lift = AnchorLiftForTier(item.tier);
            const float ground_pos[3]{item.world_pos[0], item.world_pos[1], item.world_pos[2] - lift};
            const float d = Distance3(ground_pos, ref_pos);
            if (std::isfinite(d)) {
                item.distance_m = d;
                best_d          = std::min(best_d, d);
            }
        } else {
            best_d = std::min(best_d, item.distance_m);
        }

        if (project) {
            (void)ProjectWorldToScreen(io_snapshot.view_proj, item.world_pos, viewport_width, viewport_height,
                                       item.screen_x, item.screen_y, item.on_screen);
        } else {
            item.screen_x  = 0.0f;
            item.screen_y  = 0.0f;
            item.on_screen = false;
        }

        const auto dst_idx = static_cast<std::size_t>(kept_n);
        cached_threats_[dst_idx]      = item;
        cached_threat_meta_[dst_idx]  = meta;
        io_snapshot.threats[dst_idx]  = item;
        ++kept_n;
    }

    cached_threat_count_         = kept_n;
    cached_closest_threat_m_     = (kept_n > 0) ? best_d : kNoThreatDistance;
    io_snapshot.threat_count     = kept_n;
    io_snapshot.closest_threat_m = cached_closest_threat_m_;
}

// ============================================================================
// 5. ScoreManager 官方统计（总击杀 / 友伤 / 阵亡）
// ============================================================================
bool WorldEnemiesReader::ReadOfficialStats(
    std::array<OfficialStats, kMaxSquadMembers>& out,
    const WorldHudFrameSnapshot* snap,
    bool* out_any_read_error) noexcept {
    out = {};
    if (out_any_read_error != nullptr) {
        *out_any_read_error = false;
    }
    std::uintptr_t score = 0u;
    if (!safe_mem::SafeReadGameGlobalPtr(enemies_rva::kScoreManagerSingleton, score)) {
        if (out_any_read_error != nullptr) {
            *out_any_read_error = true;
        }
        return false;
    }

    auto read_one_slot = [&](std::uint32_t score_slot, OfficialStats& st) noexcept -> bool {
        const std::uintptr_t table = score + field::kScoreTableBase + score_slot * field::kScoreTableStride;
        std::uint32_t v     = 0u;
        bool          found = false;
        st                  = OfficialStats{};
        if (!LookupHashChecked(table, enemies_rva::kStatHashTotalKills, 20u, 2048u, v, found)) {
            return false;
        }
        if (found) {
            st.total_kills = static_cast<std::int32_t>(v);
        }
        if (!LookupHashChecked(table, enemies_rva::kStatHashFriendlyKills, 20u, 2048u, v, found)) {
            return false;
        }
        if (found) {
            st.friendly_kills = static_cast<std::int32_t>(v);
        }
        if (!LookupHashChecked(table, enemies_rva::kStatHashDeaths, 20u, 2048u, v, found)) {
            return false;
        }
        if (found) {
            st.deaths = static_cast<std::int32_t>(v);
        }

        std::uintptr_t dealers = 0u;
        if (!safe_mem::SafeRead(table + field::kScoreDealersPtr, dealers)) {
            return false;
        }
        if (dealers != 0u) {
            if (!safe_mem::IsCanonicalUserAddress(dealers) ||
                !safe_mem::SafeReadMemory(dealers, dealer_buf_.data(), dealer_buf_.size())) {
                return false;
            }
            for (std::size_t d = 0; d < field::kScoreDealerCount; ++d) {
                const std::uint8_t* blk = dealer_buf_.data() + d * field::kScoreDealerStride;
                std::uint64_t source = 0;
                std::memcpy(&source, blk, sizeof(source));
                if (source == 0ULL) {
                    continue;
                }
                for (std::size_t it = 0; it < field::kScoreDealerItems; ++it) {
                    std::uint32_t ikey = 0u;
                    std::int32_t  ival = 0;
                    std::memcpy(&ikey, blk + 8u + it * field::kScoreItemStride, sizeof(ikey));
                    std::memcpy(&ival, blk + 12u + it * field::kScoreItemStride, sizeof(ival));
                    if (ikey == 0u) {
                        break;
                    }
                    if (ikey == enemies_rva::kStatHashTotalKills) {
                        st.total_kills += ival;
                    } else if (ikey == enemies_rva::kStatHashFriendlyKills) {
                        st.friendly_kills += ival;
                    } else if (ikey == enemies_rva::kStatHashDeaths) {
                        st.deaths += ival;
                    }
                }
            }
        }
        st.total_kills    = std::clamp(st.total_kills, 0, 1000000);
        st.friendly_kills = std::clamp(st.friendly_kills, 0, 100000);
        st.deaths         = std::clamp(st.deaths, 0, 100000);
        st.valid          = true;
        return true;
    };

    std::uint32_t sentinel0 = 0xFFFFFFFFu;
    (void)safe_mem::SafeRead(safe_mem::ResolveGameRva(enemies_rva::kInvalidEntitySentinel0), sentinel0);

    std::uintptr_t pm = 0u;
    std::uintptr_t lu = 0u;
    (void)safe_mem::SafeReadGameGlobalPtr(enemies_rva::kPlayerManagerSingleton, pm);
    (void)safe_mem::SafeReadGameGlobalPtr(enemies_rva::kLocalUserSingleton, lu);

    bool         snap_has_squad   = false;
    std::int32_t snap_valid_count = 0;
    std::int32_t snap_only_slot   = -1;
    if (snap != nullptr) {
        for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
            if (snap->squad[s].valid) {
                snap_has_squad = true;
                ++snap_valid_count;
                snap_only_slot = static_cast<std::int32_t>(s);
            }
        }
    }
    auto slot_conflicts_snap = [&](std::size_t s, std::uint64_t peer) noexcept -> bool {
        if (snap == nullptr || s >= kMaxSquadMembers || !snap->squad[s].valid) {
            return false;
        }
        const std::uint64_t sp = snap->squad[s].peer_id;
        return (sp != 0ULL) && (peer == 0ULL || sp != peer);
    };

    bool any                   = false;
    bool any_read_error        = false;
    bool pm_had_active_entries = false;

    if (pm != 0u) {
        std::uint32_t pm_count  = 0u;
        std::uint8_t  is_inline = 0u;
        if (safe_mem::SafeRead(pm + field::kPmCount, pm_count) &&
            pm_count > 0u && pm_count <= kMaxSquadMembers) {
            (void)safe_mem::SafeRead(pm + field::kPmInlineFlag, is_inline);

            std::uint32_t lu_rows = 0u;
            if (lu != 0u && safe_mem::SafeRead(lu + field::kLuSlotCount, lu_rows)) {
                lu_rows = std::min<std::uint32_t>(lu_rows, 8u);
            } else {
                lu_rows = 0u;
            }

            struct PmScoreEntry {
                bool          active{false};
                std::uint32_t entity_id{0u};
                std::uint32_t score_slot{0u};
                std::uint64_t peer_id{0ULL};
                std::int32_t  hud_slot{-1};
            };
            std::array<PmScoreEntry, kMaxSquadMembers> entries{};
            std::array<bool, kMaxSquadMembers>         slot_taken{};

            for (std::uint32_t i = 0; i < pm_count; ++i) {
                std::uint32_t p_eid = 0u;
                if (is_inline == 0u) {
                    std::uintptr_t pd = 0u;
                    if (!safe_mem::SafeReadPtr(pm + field::kPmDescriptors + i * 8u, pd) ||
                        !safe_mem::SafeRead(pd + 8u, p_eid)) {
                        any_read_error = true;
                        continue;
                    }
                } else {
                    if (!safe_mem::SafeRead(pm + field::kPmDescriptors + i * 24u + 8u, p_eid)) {
                        any_read_error = true;
                        continue;
                    }
                }
                if (p_eid == 0u || p_eid == sentinel0) {
                    continue;
                }

                std::uint32_t score_slot = 0u;
                if (!LookupHash(score + field::kScoreEntityMap, p_eid, 8u, 65536u, score_slot) ||
                    score_slot >= kMaxSquadMembers) {
                    any_read_error = true;
                    continue;
                }

                std::uint64_t peer = 0ULL;
                (void)safe_mem::SafeRead(pm + field::kPmPeersBase + i * field::kPmPeerStride, peer);

                PmScoreEntry& ent = entries[i];
                ent.active        = true;
                ent.entity_id     = p_eid;
                ent.score_slot    = score_slot;
                ent.peer_id       = peer;
                ent.hud_slot      = -1;
                pm_had_active_entries = true;
            }

            // 第一遍 A：优先按 SquadReader 已识别小队快照的 peer_id 1:1 严格对齐槽位
            if (snap != nullptr && snap_has_squad) {
                for (std::uint32_t i = 0; i < pm_count; ++i) {
                    PmScoreEntry& ent = entries[i];
                    if (!ent.active || ent.hud_slot >= 0 || ent.peer_id == 0ULL) {
                        continue;
                    }
                    for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
                        if (!slot_taken[s] && snap->squad[s].valid && snap->squad[s].peer_id == ent.peer_id) {
                            ent.hud_slot  = static_cast<std::int32_t>(s);
                            slot_taken[s] = true;
                            break;
                        }
                    }
                }
            }

            // 第一遍 B：按 LocalUser 槽位表 (+0x16398) 对齐（与 SquadReader 第一遍一致，且禁止覆盖快照中异 peer 槽）
            if (lu_rows > 0u) {
                for (std::uint32_t i = 0; i < pm_count; ++i) {
                    PmScoreEntry& ent = entries[i];
                    if (!ent.active || ent.hud_slot >= 0 || ent.peer_id == 0ULL) {
                        continue;
                    }
                    for (std::uint32_t r = 0; r < lu_rows; ++r) {
                        const std::uintptr_t row_addr = lu + field::kLuSlotRows + r * field::kLuSlotRowStride;
                        std::uint64_t row_peer = 0ULL;
                        std::uint32_t row_slot = 0u;
                        if (safe_mem::SafeRead(row_addr, row_peer) && row_peer == ent.peer_id &&
                            safe_mem::SafeRead(row_addr + field::kLuSlotIndexOff, row_slot) &&
                            row_slot < kMaxSquadMembers) {
                            if (!slot_taken[row_slot] && !slot_conflicts_snap(row_slot, ent.peer_id)) {
                                ent.hud_slot         = static_cast<std::int32_t>(row_slot);
                                slot_taken[row_slot] = true;
                            }
                            break;
                        }
                    }
                }
            }

            // 第一遍 C：按已验证历史 entity_id 对齐（适用于单机无 peer 或短时缺 LocalUser 行）
            for (std::uint32_t i = 0; i < pm_count; ++i) {
                PmScoreEntry& ent = entries[i];
                if (!ent.active || ent.hud_slot >= 0 || ent.entity_id == 0u) {
                    continue;
                }
                for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
                    if (slot_taken[s] || slot_official_eid_[s] != ent.entity_id) {
                        continue;
                    }
                    if (snap_has_squad && !snap->squad[s].valid) {
                        continue;
                    }
                    if (slot_conflicts_snap(s, ent.peer_id)) {
                        continue;
                    }
                    ent.hud_slot  = static_cast<std::int32_t>(s);
                    slot_taken[s] = true;
                    break;
                }
            }

            // 第二遍：仅对无 peer_id 的离线单机/本地玩家对齐至快照中无 peer 的有效槽位；
            // 严禁把未映射玩家静默回落塞入槽 0 或抢占其他槽位
            if (snap != nullptr && snap_has_squad) {
                std::int32_t unresolved_peerless = 0;
                for (std::uint32_t i = 0; i < pm_count; ++i) {
                    if (entries[i].active && entries[i].hud_slot < 0 && entries[i].peer_id == 0ULL) {
                        ++unresolved_peerless;
                    }
                }
                for (std::uint32_t i = 0; i < pm_count; ++i) {
                    PmScoreEntry& ent = entries[i];
                    if (!ent.active || ent.hud_slot >= 0 || ent.peer_id != 0ULL) {
                        continue;
                    }
                    std::int32_t picked = -1;
                    if (unresolved_peerless == 1) {
                        for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
                            if (!slot_taken[s] && snap->squad[s].valid &&
                                snap->squad[s].peer_id == 0ULL && snap->squad[s].is_local) {
                                picked = static_cast<std::int32_t>(s);
                                break;
                            }
                        }
                    }
                    if (picked < 0) {
                        for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
                            if (!slot_taken[s] && snap->squad[s].valid && snap->squad[s].peer_id == 0ULL) {
                                picked = static_cast<std::int32_t>(s);
                                break;
                            }
                        }
                    }
                    if (picked >= 0) {
                        ent.hud_slot                             = picked;
                        slot_taken[static_cast<std::size_t>(picked)] = true;
                    }
                }
            }

            for (std::uint32_t i = 0; i < pm_count; ++i) {
                const PmScoreEntry& ent = entries[i];
                if (!ent.active) {
                    continue;
                }
                if (ent.hud_slot < 0 || static_cast<std::size_t>(ent.hud_slot) >= kMaxSquadMembers) {
                    // 未能与 SquadReader / LocalUser / 历史实体对齐的玩家绝不静默塞入槽 0
                    any_read_error = true;
                    continue;
                }
                const auto hud = static_cast<std::size_t>(ent.hud_slot);
                if (!out[hud].valid && !out[hud].read_failed) {
                    if (read_one_slot(ent.score_slot, out[hud])) {
                        out[hud].peer_id     = ent.peer_id;
                        out[hud].entity_id   = ent.entity_id;
                        out[hud].read_failed = false;
                        any = true;
                    } else {
                        out[hud]             = OfficialStats{};
                        out[hud].read_failed = true;
                        out[hud].peer_id     = ent.peer_id;
                        out[hud].entity_id   = ent.entity_id;
                        any_read_error       = true;
                    }
                }
            }
        }
    }

    if (any) {
        if (out_any_read_error != nullptr) {
            *out_any_read_error = any_read_error;
        }
        return true;
    }

    // 若 PlayerManager 已读出活跃玩家但全部无法安全映射到已识别小队槽位，绝不借 kScoreEntityMap 回退强塞槽 0
    if (pm_had_active_entries) {
        if (out_any_read_error != nullptr) {
            *out_any_read_error = true;
        }
        return false;
    }

    // 进入 kScoreEntityMap 回退前重置，仅按已验证历史 entity_id 或无歧义单人槽位对齐，严禁裸写 score_slot -> 槽 0
    out            = {};
    any_read_error = false;

    RawHashHeader map{};
    if (!ReadHashHeader(score + field::kScoreEntityMap, 256u, map)) {
        if (out_any_read_error != nullptr) {
            *out_any_read_error = true;
        }
        return false;
    }
    std::uint32_t slots[512]{};
    if (!safe_mem::SafeReadMemory(map.slots, slots, static_cast<std::size_t>(map.cap) * 8u)) {
        if (out_any_read_error != nullptr) {
            *out_any_read_error = true;
        }
        return false;
    }
    struct MapEntry {
        std::uint32_t key{0u};
        std::uint32_t score_slot{0u};
    };
    std::array<MapEntry, kMaxSquadMembers> map_entries{};
    std::size_t                            map_entry_count = 0;
    for (std::uint32_t e = 0; e < map.cap; ++e) {
        const std::uint32_t key        = slots[e * 2u];
        const std::uint32_t score_slot = slots[e * 2u + 1u];
        if (key == map.empty_key || key == 0u || key == sentinel0 || score_slot >= kMaxSquadMembers) {
            continue;
        }
        if (map_entry_count < kMaxSquadMembers) {
            map_entries[map_entry_count++] = MapEntry{key, score_slot};
        }
    }

    std::array<bool, kMaxSquadMembers> fallback_taken{};
    for (std::size_t m = 0; m < map_entry_count; ++m) {
        const std::uint32_t key        = map_entries[m].key;
        const std::uint32_t score_slot = map_entries[m].score_slot;
        std::int32_t        hud_slot   = -1;

        for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
            if (!fallback_taken[s] && slot_official_eid_[s] == key &&
                (!snap_has_squad || snap->squad[s].valid)) {
                hud_slot = static_cast<std::int32_t>(s);
                break;
            }
        }
        if (hud_slot < 0 && snap != nullptr && snap_valid_count == 1 && map_entry_count == 1 &&
            snap_only_slot >= 0 && !fallback_taken[static_cast<std::size_t>(snap_only_slot)]) {
            hud_slot = snap_only_slot;
        }
        if (hud_slot < 0) {
            any_read_error = true;
            continue;
        }

        const auto hud = static_cast<std::size_t>(hud_slot);
        fallback_taken[hud] = true;
        if (!out[hud].valid && !out[hud].read_failed) {
            if (read_one_slot(score_slot, out[hud])) {
                out[hud].peer_id     = (snap != nullptr && snap->squad[hud].valid) ? snap->squad[hud].peer_id : 0ULL;
                out[hud].entity_id   = key;
                out[hud].read_failed = false;
                any = true;
            } else {
                out[hud]             = OfficialStats{};
                out[hud].read_failed = true;
                out[hud].entity_id   = key;
                any_read_error       = true;
            }
        }
    }
    if (out_any_read_error != nullptr) {
        *out_any_read_error = any_read_error;
    }
    return any;
}

// ============================================================================
// 6. 死亡事件归属（同步更新重甲猎杀与分隔线下方全敌种明细表）
// ============================================================================
void WorldEnemiesReader::SettleConfirmedCredit(
    const std::array<OfficialStats, kMaxSquadMembers>& stats,
    double now_s) noexcept {
    for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
        if (confirmed_credit_[i] <= 0) {
            continue;
        }
        if (!stats[i].valid) {
            // 槽位暂不可读期间顺延到期计时，避免读失败期间信用过期导致恢复后重复消费迟到官分
            confirmed_credit_expire_s_[i] = std::max(confirmed_credit_expire_s_[i], now_s + 0.5);
            continue;
        }
        if (now_s > confirmed_credit_expire_s_[i]) {
            confirmed_credit_[i]          = 0;
            confirmed_credit_expire_s_[i] = 0.0;
            continue;
        }
        const std::int32_t raw_delta = stats[i].total_kills - attribution_baseline_[i];
        if (raw_delta > 0) {
            const std::int32_t settle = std::min(raw_delta, confirmed_credit_[i]);
            attribution_baseline_[i] += settle;
            confirmed_credit_[i]     -= settle;
            if (confirmed_credit_[i] == 0) {
                confirmed_credit_expire_s_[i] = 0.0;
            }
            baseline_refresh_s_ = now_s;
        }
    }
}

bool WorldEnemiesReader::SyncOfficialStatsState(
    const std::array<OfficialStats, kMaxSquadMembers>& fresh,
    bool any_read_error,
    double now_s,
    bool allow_periodic_refresh) noexcept {
    auto is_same_identity = [](const OfficialStats& prev, const OfficialStats& cur) noexcept -> bool {
        if (prev.peer_id != 0ULL && cur.peer_id != 0ULL) {
            return prev.peer_id == cur.peer_id;
        }
        if (prev.entity_id != 0u && cur.entity_id != 0u) {
            return prev.entity_id == cur.entity_id;
        }
        return false;
    };
    auto is_same_player = [&](const OfficialStats& prev, const OfficialStats& cur) noexcept -> bool {
        return prev.valid && cur.valid && is_same_identity(prev, cur);
    };

    std::array<OfficialStats, kMaxSquadMembers> next_official{};
    std::int32_t effective_sum   = 0;
    bool any_still_valid_nonzero = false;
    bool any_same_player_dropped = false;
    for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
        if (fresh[i].valid) {
            next_official[i] = fresh[i];
            effective_sum += fresh[i].total_kills;
            if (is_same_player(last_official_[i], fresh[i])) {
                if (fresh[i].total_kills > 0) {
                    any_still_valid_nonzero = true;
                }
                if (last_official_[i].total_kills > 0 &&
                    fresh[i].total_kills < last_official_[i].total_kills) {
                    any_same_player_dropped = true;
                }
            }
        } else if (last_official_[i].valid) {
            const bool slot_err_preserve =
                (fresh[i].read_failed &&
                 ((fresh[i].peer_id == 0ULL && fresh[i].entity_id == 0u) ||
                  is_same_identity(last_official_[i], fresh[i]))) ||
                (!fresh[i].read_failed && any_read_error);
            if (slot_err_preserve) {
                next_official[i] = last_official_[i];
                effective_sum += last_official_[i].total_kills;
            } else {
                next_official[i] = OfficialStats{};
            }
        }
    }

    // 仅当确认同身份在线且曾有击杀的玩家全部归零才算新开任务重置；同槽位换人顶替、队友离队或局部单槽读取失败绝不误清本局明细
    const bool mission_reset =
        (effective_sum == 0 && last_official_sum_ > 0 && !any_still_valid_nonzero && any_same_player_dropped);
    if (mission_reset) {
        ResetMissionKillTracking();
        for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
            if (fresh[i].valid) {
                slot_official_peer_[i] = fresh[i].peer_id;
                slot_official_eid_[i]  = fresh[i].entity_id;
            }
        }
    } else {
        for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
            if (!fresh[i].valid) {
                continue;
            }
            const bool peer_changed =
                (slot_official_peer_[i] != 0ULL && fresh[i].peer_id != 0ULL &&
                 slot_official_peer_[i] != fresh[i].peer_id);
            const bool eid_changed =
                (slot_official_peer_[i] == 0ULL || fresh[i].peer_id == 0ULL) &&
                (slot_official_eid_[i] != 0u && fresh[i].entity_id != 0u &&
                 slot_official_eid_[i] != fresh[i].entity_id);
            const bool identity_changed = peer_changed || eid_changed;
            if (identity_changed) {
                // 中途换人：仅重置该槽位的重甲统计与该槽位的敌种击杀矩阵列，防止旧队友战绩串到新队友名下
                ResetSlotKillTracking(i);
                if (!mvp_latched_) {
                    next_mvp_eval_s_ = 0.0;
                }
            }
            if (fresh[i].peer_id != 0ULL) {
                slot_official_peer_[i] = fresh[i].peer_id;
            }
            if (fresh[i].entity_id != 0u) {
                slot_official_eid_[i] = fresh[i].entity_id;
            }
            if (baseline_valid_ &&
                (identity_changed ||
                 !is_same_player(last_official_[i], fresh[i]) ||
                 fresh[i].total_kills < attribution_baseline_[i])) {
                attribution_baseline_[i]      = fresh[i].total_kills;
                confirmed_credit_[i]          = 0;
                confirmed_credit_expire_s_[i] = 0.0;
            }
        }
        if (baseline_valid_) {
            SettleConfirmedCredit(fresh, now_s);
        }
    }

    last_official_sum_ = effective_sum;
    last_official_     = next_official;

    if (!baseline_valid_) {
        for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
            attribution_baseline_[i]      = last_official_[i].valid ? last_official_[i].total_kills : 0;
            confirmed_credit_[i]          = 0;
            confirmed_credit_expire_s_[i] = 0.0;
        }
        baseline_valid_     = true;
        baseline_refresh_s_ = now_s;
    } else if (allow_periodic_refresh &&
               pending_count_ == 0 &&
               (now_s - baseline_refresh_s_) >= kBaselineRefreshSec) {
        for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
            if (fresh[i].valid) {
                attribution_baseline_[i] = fresh[i].total_kills;
            }
        }
        baseline_refresh_s_ = now_s;
    }
    return mission_reset;
}

void WorldEnemiesReader::SyncSquadPeerIdentitySwaps(const WorldHudFrameSnapshot& snap) noexcept {
    for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
        const SquadMemberSnapshot& m = snap.squad[i];
        if (!m.valid || m.peer_id == 0ULL) {
            continue;
        }
        if (slot_squad_peer_[i] != 0ULL && slot_squad_peer_[i] != m.peer_id) {
            ResetSlotKillTracking(i);
            confirmed_credit_[i]          = 0;
            confirmed_credit_expire_s_[i] = 0.0;
            // 同步刷新 slot_official_peer_，防止新队友换人后在下次官分同步前拿到击杀被二次清零
            slot_official_peer_[i]        = m.peer_id;
            slot_official_eid_[i]         = 0u;
            if (last_official_[i].valid &&
                last_official_[i].peer_id != 0ULL &&
                last_official_[i].peer_id != m.peer_id) {
                last_official_[i]        = OfficialStats{};
                attribution_baseline_[i] = 0;
            }
            if (!mvp_latched_) {
                next_mvp_eval_s_ = 0.0;
            }
        }
        slot_squad_peer_[i] = m.peer_id;
    }
}

void WorldEnemiesReader::ResolvePendingDeaths(const WorldHudFrameSnapshot& snap, double now_s) noexcept {
    if (pending_count_ == 0) {
        return;
    }

    std::array<OfficialStats, kMaxSquadMembers> now_stats{};
    bool any_read_error = false;
    const bool stats_ok = ReadOfficialStats(now_stats, &snap, &any_read_error);
    if (stats_ok) {
        if (SyncOfficialStatsState(now_stats, any_read_error, now_s, false)) {
            return; // 若在 update_kill_stats == false 帧恰逢整场官分归零重置，立刻终止防止误记旧局 pending
        }
    }

    std::int32_t only_slot   = -1;
    std::int32_t valid_count = 0;
    float        snap_squad_pos[kMaxSquadMembers][3]{};
    bool         snap_squad_pos_ok[kMaxSquadMembers]{};
    for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
        if (last_official_[i].valid || snap.squad[i].valid) {
            ++valid_count;
            only_slot = static_cast<std::int32_t>(i);
        }
        const SquadMemberSnapshot& m = snap.squad[i];
        const bool wp_nonzero =
            (m.world_pos[0] != 0.0f || m.world_pos[1] != 0.0f || m.world_pos[2] != 0.0f);
        if (m.valid && IsFinite3(m.world_pos) && (m.world_pos_valid || wp_nonzero)) {
            snap_squad_pos[i][0] = m.world_pos[0];
            snap_squad_pos[i][1] = m.world_pos[1];
            snap_squad_pos[i][2] = m.world_pos[2];
            snap_squad_pos_ok[i] = true;
        }
    }
    const bool is_solo = (valid_count == 1 && only_slot >= 0);

    std::int32_t delta[kMaxSquadMembers]{};
    std::int32_t used_delta[kMaxSquadMembers]{};
    if (stats_ok) {
        for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
            if (now_stats[i].valid) {
                delta[i] = std::max(0, now_stats[i].total_kills - attribution_baseline_[i]);
            }
        }
    }

    auto query_slot_dist = [&](const PendingDeath& pd, std::size_t s, float& out_dist) noexcept -> bool {
        if (pd.slot_dist_valid[s] && std::isfinite(pd.slot_dist_m[s])) {
            out_dist = pd.slot_dist_m[s];
            return true;
        }
        if (pd.has_death_pos && snap_squad_pos_ok[s]) {
            const float d = Distance3(pd.death_pos, snap_squad_pos[s]);
            if (std::isfinite(d)) {
                out_dist = d;
                return true;
            }
        }
        out_dist = kNoThreatDistance;
        return false;
    };

    const std::size_t total = std::min(pending_count_, kMaxPendingDeaths);
    bool consumed[kMaxPendingDeaths]{};

    auto pair_batch_with_deltas = [&](auto&& filter_fn, bool count_death_diag) noexcept {
        if (!stats_ok) {
            return;
        }
        for (std::size_t round = 0; round < total; ++round) {
            std::int32_t active_delta_slots = 0;
            std::int32_t single_slot        = -1;
            for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
                if (delta[s] > 0) {
                    ++active_delta_slots;
                    single_slot = static_cast<std::int32_t>(s);
                }
            }
            if (active_delta_slots == 0) {
                break;
            }

            if (active_delta_slots == 1) {
                const auto sidx = static_cast<std::size_t>(single_slot);
                for (std::size_t idx = 0; idx < total && delta[sidx] > 0; ++idx) {
                    if (consumed[idx]) {
                        continue;
                    }
                    const PendingDeath& pd = pending_[(pending_head_ + idx) % kMaxPendingDeaths];
                    if (!filter_fn(pd)) {
                        continue;
                    }
                    if (pd.is_heavy && !pd.is_structure) {
                        RecordHeavyKill(single_slot, pd.type_hash, pd.name_zh);
                    }
                    RecordEnemyMatrixKill(
                        single_slot, pd.type_hash, pd.name_zh, pd.name_en,
                        pd.is_heavy, false, snap.mission_time_sec);
                    --delta[sidx];
                    ++used_delta[sidx];
                    if (count_death_diag) {
                        ++diag_.total_deaths_detected;
                    }
                    consumed[idx] = true;
                }
                break;
            }

            // 同批多人击杀增量距离配对：结合各槽位官方 delta 与死亡点到成员距离做最近匹配
            std::size_t  best_idx   = total;
            std::int32_t best_slot  = -1;
            int          best_tier  = 99;
            float        best_dist  = 1.0e30f;
            std::int32_t best_rem   = -1;
            bool         best_heavy = false;

            for (std::size_t idx = 0; idx < total; ++idx) {
                if (consumed[idx]) {
                    continue;
                }
                const PendingDeath& pd = pending_[(pending_head_ + idx) % kMaxPendingDeaths];
                if (!filter_fn(pd)) {
                    continue;
                }
                for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
                    if (delta[s] <= 0) {
                        continue;
                    }
                    float      d     = kNoThreatDistance;
                    const bool has_d = query_slot_dist(pd, s, d);
                    const int  tier  = has_d ? 0 : ((pd.nearest_slot == static_cast<std::int32_t>(s)) ? 1 : 2);

                    bool better = false;
                    if (best_slot < 0) {
                        better = true;
                    } else if (tier != best_tier) {
                        better = (tier < best_tier);
                    } else if (tier == 0) {
                        if (std::fabs(d - best_dist) > 1.0e-3f) {
                            better = (d < best_dist);
                        } else if (pd.is_heavy != best_heavy) {
                            better = pd.is_heavy;
                        } else if (delta[s] != best_rem) {
                            better = (delta[s] > best_rem);
                        }
                    } else if (tier == 1) {
                        if (pd.is_heavy != best_heavy) {
                            better = pd.is_heavy;
                        } else if (delta[s] != best_rem) {
                            better = (delta[s] > best_rem);
                        }
                    } else {
                        if (delta[s] != best_rem) {
                            better = (delta[s] > best_rem);
                        } else if (pd.is_heavy != best_heavy) {
                            better = pd.is_heavy;
                        }
                    }

                    if (better) {
                        best_idx   = idx;
                        best_slot  = static_cast<std::int32_t>(s);
                        best_tier  = tier;
                        best_dist  = d;
                        best_rem   = delta[s];
                        best_heavy = pd.is_heavy;
                    }
                }
            }

            if (best_slot < 0 || best_idx >= total) {
                break;
            }
            const PendingDeath& pd = pending_[(pending_head_ + best_idx) % kMaxPendingDeaths];
            if (pd.is_heavy && !pd.is_structure) {
                RecordHeavyKill(best_slot, pd.type_hash, pd.name_zh);
            }
            RecordEnemyMatrixKill(
                best_slot, pd.type_hash, pd.name_zh, pd.name_en,
                pd.is_heavy, false, snap.mission_time_sec);
            --delta[static_cast<std::size_t>(best_slot)];
            ++used_delta[static_cast<std::size_t>(best_slot)];
            if (count_death_diag) {
                ++diag_.total_deaths_detected;
            }
            consumed[best_idx] = true;
        }
    };

    // Pass 1a：先结算建筑拆毁（不消耗官方 delta）以及单人局确定死亡
    for (std::size_t idx = 0; idx < total; ++idx) {
        const PendingDeath& pd = pending_[(pending_head_ + idx) % kMaxPendingDeaths];
        if (pd.soft_vanish) {
            continue;
        }

        // 建筑拆毁不计入 ScoreManager.total_kills，也不计入 heavy_kills，100% 记入明细
        if (pd.is_structure) {
            const std::int32_t target_slot = is_solo ? only_slot : pd.nearest_slot;
            RecordEnemyMatrixKill(
                target_slot, pd.type_hash, pd.name_zh, pd.name_en,
                false, true, snap.mission_time_sec);
            consumed[idx] = true;
            continue;
        }

        // 单人局：有 delta 立即消耗；否则最多等待 kSoloScoreWaitSec (0.35s) 官分到账，超时或 !stats_ok 超前记杀并登记信用
        if (is_solo) {
            const auto sidx = static_cast<std::size_t>(only_slot);
            if (stats_ok && delta[sidx] > 0) {
                --delta[sidx];
                ++used_delta[sidx];
                if (pd.is_heavy) {
                    RecordHeavyKill(only_slot, pd.type_hash, pd.name_zh);
                }
                RecordEnemyMatrixKill(
                    only_slot, pd.type_hash, pd.name_zh, pd.name_en,
                    pd.is_heavy, false, snap.mission_time_sec);
                consumed[idx] = true;
            } else if (!stats_ok || (now_s - pd.detect_time_s) >= kSoloScoreWaitSec) {
                if (pd.is_heavy) {
                    RecordHeavyKill(only_slot, pd.type_hash, pd.name_zh);
                }
                RecordEnemyMatrixKill(
                    only_slot, pd.type_hash, pd.name_zh, pd.name_en,
                    pd.is_heavy, false, snap.mission_time_sec);
                if (baseline_valid_) {
                    confirmed_credit_[sidx]          = std::min(confirmed_credit_[sidx] + 1, 32);
                    confirmed_credit_expire_s_[sidx] = now_s + kConfirmedCreditTtlSec;
                }
                consumed[idx] = true;
            }
            continue;
        }
    }

    // Pass 1b：多人局确定死亡 — 结合官方增量与死亡坐标距离做同批配对分配
    if (!is_solo) {
        pair_batch_with_deltas(
            [](const PendingDeath& pd) noexcept { return !pd.soft_vanish && !pd.is_structure; },
            false);

        // Pass 1c：多人局确定死亡超时兜底 — 同步加一 slot_heavy_ 与敌种明细，防止明细与重甲总数撕裂
        for (std::size_t idx = 0; idx < total; ++idx) {
            if (consumed[idx]) {
                continue;
            }
            const PendingDeath& pd = pending_[(pending_head_ + idx) % kMaxPendingDeaths];
            if (pd.soft_vanish || pd.is_structure) {
                continue;
            }
            if (now_s - pd.detect_time_s > kPendingDeathTimeoutSec) {
                std::int32_t fallback_slot = pd.nearest_slot;
                auto is_active_slot = [&](std::int32_t s) noexcept -> bool {
                    return s >= 0 && s < static_cast<std::int32_t>(kMaxSquadMembers) &&
                           (last_official_[static_cast<std::size_t>(s)].valid ||
                            snap.squad[static_cast<std::size_t>(s)].valid);
                };
                if (!is_active_slot(fallback_slot)) {
                    fallback_slot = -1;
                    float best_fb_d = 1.0e30f;
                    for (std::size_t si = 0; si < kMaxSquadMembers; ++si) {
                        if (!last_official_[si].valid && !snap.squad[si].valid) {
                            continue;
                        }
                        float d = kNoThreatDistance;
                        if (query_slot_dist(pd, si, d)) {
                            if (d < best_fb_d) {
                                best_fb_d     = d;
                                fallback_slot = static_cast<std::int32_t>(si);
                            }
                        } else if (fallback_slot < 0) {
                            fallback_slot = static_cast<std::int32_t>(si);
                        }
                    }
                }
                if (fallback_slot >= 0 && fallback_slot < static_cast<std::int32_t>(kMaxSquadMembers)) {
                    if (pd.is_heavy) {
                        RecordHeavyKill(fallback_slot, pd.type_hash, pd.name_zh);
                    }
                    RecordEnemyMatrixKill(
                        fallback_slot, pd.type_hash, pd.name_zh, pd.name_en,
                        pd.is_heavy, false, snap.mission_time_sec);
                    if (baseline_valid_) {
                        const auto sidx = static_cast<std::size_t>(fallback_slot);
                        confirmed_credit_[sidx]          = std::min(confirmed_credit_[sidx] + 1, 32);
                        confirmed_credit_expire_s_[sidx] = now_s + kConfirmedCreditTtlSec;
                    }
                }
                consumed[idx] = true;
            }
        }
    }

    // Pass 2a / 2b：未入尸体表的普通敌军瞬消（soft_vanish == true）
    // 严格零假杀：无论单人局或多人局、是否受过伤，均必须等待官方 delta > 0 才确认记杀；超时或 !stats_ok 一律静默丢弃
    auto run_soft_vanish_pass = [&](bool match_damaged) noexcept {
        pair_batch_with_deltas(
            [match_damaged](const PendingDeath& pd) noexcept {
                return pd.soft_vanish && pd.was_damaged == match_damaged;
            },
            true);
        for (std::size_t idx = 0; idx < total; ++idx) {
            if (consumed[idx]) {
                continue;
            }
            const PendingDeath& pd = pending_[(pending_head_ + idx) % kMaxPendingDeaths];
            if (!pd.soft_vanish || pd.was_damaged != match_damaged) {
                continue;
            }
            if (now_s - pd.detect_time_s > kPendingDeathTimeoutSec) {
                // 超时无官方击杀增量（如受伤/满血怪脱战回收）或 ReadOfficialStats 失败：静默丢弃，绝不产生假击杀
                consumed[idx] = true;
            }
        }
    };
    // Pass 2a：先消费受伤瞬消（高置信度爆碎优先匹配官方增量）
    run_soft_vanish_pass(true);
    // Pass 2b：再消费满血瞬消（一枪秒杀匹配剩余官方增量）
    run_soft_vanish_pass(false);

    // 原地双指针紧缩未结算事件，保持 FIFO 顺序且零堆分配
    std::size_t write_offset = 0;
    for (std::size_t idx = 0; idx < total; ++idx) {
        if (!consumed[idx]) {
            if (write_offset != idx) {
                pending_[(pending_head_ + write_offset) % kMaxPendingDeaths] =
                    pending_[(pending_head_ + idx) % kMaxPendingDeaths];
            }
            ++write_offset;
        }
    }
    pending_count_ = write_offset;
    if (pending_count_ == 0) {
        pending_head_ = 0;
    }

    if (stats_ok) {
        bool any_used = false;
        for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
            if (!now_stats[i].valid) {
                continue;
            }
            if (used_delta[i] > 0) {
                attribution_baseline_[i] = std::min(attribution_baseline_[i] + used_delta[i],
                                                    now_stats[i].total_kills);
                any_used = true;
            } else if (now_stats[i].total_kills < attribution_baseline_[i]) {
                attribution_baseline_[i] = now_stats[i].total_kills;
            }
        }
        if (any_used) {
            baseline_refresh_s_ = now_s;
        } else if (pending_count_ == 0 && (now_s - baseline_refresh_s_) >= kBaselineRefreshSec) {
            for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
                if (now_stats[i].valid) {
                    attribution_baseline_[i] = now_stats[i].total_kills;
                }
            }
            baseline_refresh_s_ = now_s;
        }
    }
}

// ============================================================================
// 7. 写回 kill_stats[0..3] 与 enemy_breakdown[0..enemy_breakdown_count-1]
// ============================================================================
void WorldEnemiesReader::WriteKillStats(
    WorldHudFrameSnapshot& io_snapshot,
    const Settings& settings) noexcept {
    for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
        PlayerKillStats& ks       = io_snapshot.kill_stats[i];
        const OfficialStats& off  = last_official_[i];
        const SlotHeavyTracker& t = slot_heavy_[i];
        const bool valid          = off.valid || io_snapshot.squad[i].valid;

        ks            = PlayerKillStats{};
        ks.slot_index = static_cast<std::int32_t>(i);
        if (!valid) {
            continue;
        }
        ks.valid          = true;
        ks.total_kills    = off.total_kills;
        ks.friendly_kills = off.friendly_kills;
        ks.deaths         = off.deaths;
        ks.heavy_kills    = t.heavy_kills;
        if (off.valid && ks.heavy_kills > ks.total_kills) {
            ks.heavy_kills = ks.total_kills;
        }
        ks.threat_score = static_cast<float>(ks.total_kills) +
                          static_cast<float>(ks.heavy_kills) *
                              static_cast<float>(spec::kill::kHeavyKillWeightPerUnit);

        std::array<const HeavyTypeBucket*, kMaxHeavyTypeBuckets> order{};
        std::size_t cnt = 0;
        for (const auto& b : t.buckets) {
            if (b.count > 0) {
                order[cnt++] = &b;
            }
        }
        std::stable_sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(cnt),
                         [](const HeavyTypeBucket* a, const HeavyTypeBucket* b) noexcept { return a->count > b->count; });
        const std::size_t top = std::min(cnt, kMaxTopHeavyBreakdown);
        for (std::size_t k = 0; k < top; ++k) {
            EnemyKillBreakdownItem& item = ks.top_heavies[k];
            item.type_hash = order[k]->type_hash;
            item.count     = order[k]->count;
            item.is_heavy  = true;
            CopyUtf8(item.name_zh, order[k]->name_zh);
        }
    }

    WriteEnemyBreakdown(io_snapshot, settings);
}

void WorldEnemiesReader::WriteEnemyBreakdown(
    WorldHudFrameSnapshot& io_snapshot,
    const Settings& settings) noexcept {
    io_snapshot.enemy_breakdown_count = 0;
    diag_.breakdown_rows              = 0u;
    if (!settings.kill.show_heavy_breakdown) {
        return;
    }

    std::int32_t local_slot = 0;
    for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
        if (io_snapshot.squad[i].valid && io_snapshot.squad[i].is_local) {
            local_slot = static_cast<std::int32_t>(i);
            break;
        }
    }

    const bool  show_team = settings.kill.show_team;
    const float now_t     = std::isfinite(io_snapshot.mission_time_sec) ? io_snapshot.mission_time_sec : 0.0f;

    struct RowSortCandidate {
        const EnemyMatrixBucket* bucket{nullptr};
        std::int32_t             display_kills{0};
    };

    std::array<RowSortCandidate, kMaxEnemyMatrixBuckets> kept{};
    std::size_t kept_n = 0;

    for (const auto& b : matrix_buckets_) {
        if (!b.used) {
            continue;
        }
        const std::int32_t disp_k = show_team
                                        ? b.total_kills
                                        : b.slot_kills[static_cast<std::size_t>(local_slot)];

        // 对齐原版 src_02_kill.lua HIDE_ZERO_AFTER = 10.0s：
        // 已产生击杀的敌种常驻显示；0 杀的新遭遇敌种仅在地图在场且首见 <= 10 秒内预显
        bool keep = false;
        if (disp_k > 0) {
            keep = true;
        } else if (b.total_kills == 0 && b.on_map) {
            const float age = now_t - b.first_seen_mission_sec;
            if (age <= kHideZeroKillAfterSec) {
                keep = true;
            }
        }
        if (keep && kept_n < kMaxEnemyMatrixBuckets) {
            kept[kept_n++] = RowSortCandidate{&b, disp_k};
        }
    }

    std::stable_sort(kept.begin(), kept.begin() + static_cast<std::ptrdiff_t>(kept_n),
                     [](const RowSortCandidate& a, const RowSortCandidate& b) noexcept {
                         if (a.display_kills != b.display_kills) {
                             return a.display_kills > b.display_kills;
                         }
                         if (a.bucket->is_heavy != b.bucket->is_heavy) {
                             return a.bucket->is_heavy;
                         }
                         return a.bucket->encounter_seq < b.bucket->encounter_seq;
                     });

    const std::size_t out_rows = std::min(kept_n, kMaxEnemyBreakdownRows);
    for (std::size_t r = 0; r < out_rows; ++r) {
        const EnemyMatrixBucket& src = *kept[r].bucket;
        EnemyKillMatrixRow& dst      = io_snapshot.enemy_breakdown[r];
        dst                          = EnemyKillMatrixRow{};
        dst.valid                    = true;
        dst.is_heavy                 = src.is_heavy;
        dst.is_structure             = src.is_structure;
        dst.on_map                   = src.on_map;
        dst.type_hash                = src.type_hash;
        dst.total_kills              = kept[r].display_kills;
        for (std::size_t s = 0; s < kMaxSquadMembers; ++s) {
            dst.slot_kills[s] = src.slot_kills[s];
        }
        dst.first_seen_mission_sec = src.first_seen_mission_sec;
        CopyUtf8(dst.name_zh, src.name_zh);
        CopyUtf8(dst.name_en, src.name_en);
    }
    io_snapshot.enemy_breakdown_count = static_cast<std::int32_t>(out_rows);
    diag_.breakdown_rows              = static_cast<std::uint32_t>(out_rows);
}

// ============================================================================
// 8. 双 MVP（金色总击杀 MVP + 黄色重甲 MVP，同人合并为 BEST MVP）
//    单一计时真相源约定：由 WorldEnemiesReader 独占刷新/倒计时 mvp_show_remaining_sec，
//    每帧仅按安全钳位后的 dt_sec 扣减一次，切入 PostMissionMvp 时重置 10.0s。
// ============================================================================
void WorldEnemiesReader::UpdateMvp(
    WorldHudFrameSnapshot& io_snapshot,
    double now_s,
    float dt_sec,
    bool allow_post_mission_latch) noexcept {
    const GamePhase phase   = io_snapshot.phase;
    const float     safe_dt = (std::isfinite(dt_sec) && dt_sec > 0.0f) ? std::min(dt_sec, 0.25f) : 0.0f;

    auto evaluate = [&]() noexcept {
        std::int32_t players = 0;
        for (const auto& ks : io_snapshot.kill_stats) {
            if (ks.valid) {
                ++players;
            }
        }
        if (players < static_cast<std::int32_t>(spec::kill::kMvpMinSquadPlayers)) {
            cached_mvp_slot_       = -1;
            cached_kill_mvp_slot_  = -1;
            cached_heavy_mvp_slot_ = -1;
            return;
        }
        std::int32_t kill_mvp   = -1;
        std::int32_t heavy_mvp  = -1;
        std::int32_t best_kills = 0;
        std::int32_t best_heavy = 0;
        for (std::size_t i = 0; i < kMaxSquadMembers; ++i) {
            const PlayerKillStats& ks = io_snapshot.kill_stats[i];
            if (!ks.valid) {
                continue;
            }
            if (ks.total_kills > best_kills) {
                best_kills = ks.total_kills;
                kill_mvp   = static_cast<std::int32_t>(i);
            }
            if (ks.heavy_kills > best_heavy) {
                best_heavy = ks.heavy_kills;
                heavy_mvp  = static_cast<std::int32_t>(i);
            }
        }
        cached_kill_mvp_slot_  = kill_mvp;
        cached_heavy_mvp_slot_ = heavy_mvp;
        cached_mvp_slot_       = (kill_mvp >= 0) ? kill_mvp : heavy_mvp;
    };

    bool just_latched = false;
    if (phase == GamePhase::PostMissionMvp) {
        if (!mvp_latched_ && !mvp_window_expired_) {
            if (allow_post_mission_latch) {
                evaluate();
                mvp_latched_        = true;
                mvp_window_expired_ = false;
                mvp_remaining_sec_  = static_cast<float>(kMvpShowSec);
                mvp_latch_wait_sec_ = 0.0f;
                next_mvp_eval_s_    = now_s + kMvpRefreshSec;
                just_latched        = true;
            }
        }
    } else if (phase == GamePhase::InMission) {
        if (mvp_latched_ || mvp_window_expired_ || mvp_latch_wait_sec_ > 0.0f) {
            mvp_latched_        = false;
            mvp_window_expired_ = false;
            mvp_remaining_sec_  = 0.0f;
            mvp_latch_wait_sec_ = 0.0f;
        }
        if (cached_mvp_slot_ < 0 || now_s >= next_mvp_eval_s_) {
            evaluate();
            next_mvp_eval_s_ = now_s + kMvpRefreshSec;
        }
    } else {
        mvp_latch_wait_sec_ = 0.0f;
    }

    float remaining = 0.0f;
    if (mvp_latched_) {
        if (!just_latched && !mvp_window_expired_ && safe_dt > 0.0f) {
            mvp_remaining_sec_ = std::max(0.0f, mvp_remaining_sec_ - safe_dt);
            if (mvp_remaining_sec_ <= 1.0e-4f) {
                mvp_remaining_sec_  = 0.0f;
                mvp_window_expired_ = true;
            }
        }
        remaining = mvp_window_expired_ ? 0.0f : mvp_remaining_sec_;
        if (remaining <= 0.0f && phase != GamePhase::PostMissionMvp) {
            mvp_latched_        = false;
            mvp_remaining_sec_  = 0.0f;
            mvp_window_expired_ = true;
        }
    }
    io_snapshot.mvp_slot_index         = cached_mvp_slot_;
    io_snapshot.kill_mvp_slot          = cached_kill_mvp_slot_;
    io_snapshot.heavy_mvp_slot         = cached_heavy_mvp_slot_;
    io_snapshot.mvp_show_remaining_sec = remaining;
    io_snapshot.mvp_window_expired     = mvp_window_expired_;

    if (pending_bridge_reset_ && remaining <= 0.0f) {
        ResetMissionKillTracking();
        mvp_window_expired_                = true;
        last_official_                     = {};
        io_snapshot.mvp_slot_index         = -1;
        io_snapshot.kill_mvp_slot          = -1;
        io_snapshot.heavy_mvp_slot         = -1;
        io_snapshot.mvp_show_remaining_sec = 0.0f;
        io_snapshot.mvp_window_expired     = true;
        io_snapshot.enemy_breakdown_count  = 0;
    }
}

// ============================================================================
// 9. 主入口
// ============================================================================
void WorldEnemiesReader::Read(
    WorldHudFrameSnapshot& io_snapshot,
    const Settings& settings,
    bool update_kill_stats,
    float dt_sec,
    float viewport_width,
    float viewport_height) noexcept {
    (void)ReadFrame(io_snapshot, settings, dt_sec, viewport_width, viewport_height, update_kill_stats);
}

bool WorldEnemiesReader::ReadFrame(
    WorldHudFrameSnapshot& io_snapshot,
    const Settings& settings,
    float dt_sec,
    float viewport_width,
    float viewport_height,
    bool update_kill_stats) noexcept {
    ++frame_counter_;
    const double now_s   = NowSeconds();
    const float  safe_dt = (std::isfinite(dt_sec) && dt_sec > 0.0f) ? std::min(dt_sec, 0.25f) : 0.0f;
    ApplySettings(settings);
    if (std::isfinite(viewport_width) && std::isfinite(viewport_height) &&
        viewport_width > 1.0f && viewport_height > 1.0f) {
        SetViewportHint(viewport_width, viewport_height);
    }
    const float eff_viewport_w = (std::isfinite(viewport_width) && viewport_width > 1.0f)
                                     ? viewport_width
                                     : viewport_w_hint_;
    const float eff_viewport_h = (std::isfinite(viewport_height) && viewport_height > 1.0f)
                                     ? viewport_height
                                     : viewport_h_hint_;

    if (!adopted_restore_) {
        AdoptRestoredKillStats(io_snapshot);
        adopted_restore_ = true;
    }

    std::uintptr_t world = 0u;
    if (!safe_mem::SafeReadGameGlobalPtr(enemies_rva::kGameWorldMasterPtr, world)) {
        io_snapshot.view_proj_valid          = false;
        io_snapshot.threat_count             = 0;
        io_snapshot.closest_threat_m         = kNoThreatDistance;
        io_snapshot.nearby_alive_enemy_count = 0;
        diag_.camera_ok                      = false;
        diag_.camera_reject_reason           = "no_game_world";
        cached_us_view_                      = {};
        cached_faction_view_                 = {};
        if (last_world_ptr_ != 0u) {
            ClearTrackTables();
            pending_count_             = 0;
            pending_head_              = 0;
            baseline_valid_            = false;
            confirmed_credit_          = {};
            confirmed_credit_expire_s_ = {};
            nearby_alive_enemies_      = -1;
        }
        last_world_ptr_ = 0u;
        cam_valid_      = false;
        if (!mvp_latched_ && !mvp_window_expired_) {
            ResetMissionKillTracking();
            last_official_ = {};
            for (auto& ks : io_snapshot.kill_stats) {
                ks = PlayerKillStats{};
            }
            io_snapshot.enemy_breakdown_count = 0;
        }
        if (config::IsKillModuleActive(settings)) {
            UpdateMvp(io_snapshot, now_s, safe_dt, true);
        } else {
            mvp_latched_                       = false;
            mvp_window_expired_                = false;
            mvp_remaining_sec_                 = 0.0f;
            mvp_latch_wait_sec_                = 0.0f;
            io_snapshot.mvp_show_remaining_sec = 0.0f;
            io_snapshot.mvp_window_expired     = false;
        }
        prev_phase_ = io_snapshot.phase;
        return false;
    }
    if (world != last_world_ptr_) {
        ClearTrackTables();
        cached_us_view_            = {};
        cached_faction_view_       = {};
        pending_count_             = 0;
        pending_head_              = 0;
        baseline_valid_            = false;
        confirmed_credit_          = {};
        confirmed_credit_expire_s_ = {};
        if (!mvp_latched_ || mvp_window_expired_ || mvp_remaining_sec_ <= 0.0f) {
            cached_mvp_slot_       = -1;
            cached_kill_mvp_slot_  = -1;
            cached_heavy_mvp_slot_ = -1;
        }
        nearby_alive_enemies_ = -1;
        last_world_ptr_       = world;
    }

    const GamePhase phase = io_snapshot.phase;
    if (phase == GamePhase::ShipBridge && prev_phase_ != GamePhase::ShipBridge) {
        if (mvp_latched_ && !mvp_window_expired_ && mvp_remaining_sec_ > 0.0f) {
            pending_bridge_reset_ = true;
        } else {
            const bool keep_expired = mvp_window_expired_;
            ResetMissionKillTracking();
            mvp_window_expired_ = keep_expired;
            last_official_ = {};
            for (auto& ks : io_snapshot.kill_stats) {
                ks = PlayerKillStats{};
            }
            io_snapshot.enemy_breakdown_count = 0;
        }
    }

    // 1) 主相机矩阵、位置与前向向量（舰桥隐藏且未开测试预览时跳过相机读取）
    const bool skip_bridge_camera =
        (phase == GamePhase::ShipBridge) &&
        settings.master.hide_in_bridge &&
        !settings.squad.preview_mock_data;
    if (skip_bridge_camera) {
        io_snapshot.view_proj_valid = false;
        cam_valid_                  = false;
        diag_.camera_ok             = false;
        diag_.camera_reject_reason  = "bridge_hidden_skip";
    } else {
        (void)ReadCameraViewProjection(io_snapshot);
    }

    // 2) 实体扫描（地面任务 / 撤离结算阶段：击杀模块开启时 ~18Hz (0.055s)，关闭时 10Hz (0.10s)；
    //    真机运行期不再由 update_kill_stats 强制触发额外无节流全扫，PostMissionMvp 切换与首帧仍立即扫；
    //    离线单测模拟环境 g_mock_exe_base != 0 保留 update_kill_stats 立即扫以兼容零睡眠连续帧测试）
    const bool in_world_phase = (phase == GamePhase::InMission || phase == GamePhase::PostMissionMvp);
    const bool need_scan      = config::IsProximityModuleActive(settings) ||
                                config::IsKillModuleActive(settings) ||
                                config::IsEagleModuleActive(settings);
    const bool hold_mvp_tail =
        pending_bridge_reset_ && mvp_latched_ && !mvp_window_expired_ && (mvp_remaining_sec_ > 0.0f);
    const bool need_mvp_latch_refresh =
        !hold_mvp_tail &&
        (phase == GamePhase::PostMissionMvp) &&
        !mvp_latched_ &&
        !mvp_window_expired_ &&
        config::IsKillModuleActive(settings);

    bool scan_aborted = false;
    if (in_world_phase && need_scan) {
        const double scan_interval = config::IsKillModuleActive(settings) ? 0.055 : 0.10;
        const bool mock_immediate_scan =
            update_kill_stats && (g_mock_exe_base.load(std::memory_order_acquire) != 0u);
        const bool do_full_scan = mock_immediate_scan ||
                                  (need_mvp_latch_refresh && prev_phase_ != GamePhase::PostMissionMvp) ||
                                  cached_threat_count_ < 0 ||
                                  (now_s - last_health_scan_s_) >= scan_interval;
        if (do_full_scan) {
            ScanHealthComponent(io_snapshot, settings, eff_viewport_w, eff_viewport_h, now_s, &scan_aborted);
        } else {
            ReprojectCachedThreats(io_snapshot, settings, eff_viewport_w, eff_viewport_h, now_s, safe_dt);
        }
    } else {
        io_snapshot.threat_count             = 0;
        io_snapshot.closest_threat_m         = kNoThreatDistance;
        io_snapshot.nearby_alive_enemy_count = 0;
    }

    // 3) 官方统计（分频帧、尚未建立归属基线或切入 PostMissionMvp 待锁存 MVP 时立即同步）与死亡事件归属
    //    在舰桥尾显 10s MVP 横幅期间暂缓读取归零后的舰桥 ScoreManager，避免提前触发整场重置截断 MVP 展示
    bool stats_dirty        = false;
    bool mvp_fresh_stats_ok = false;
    if (!hold_mvp_tail &&
        (update_kill_stats || !baseline_valid_ || need_mvp_latch_refresh) &&
        config::IsKillModuleActive(settings)) {
        std::array<OfficialStats, kMaxSquadMembers> fresh{};
        bool any_read_error = false;
        if (ReadOfficialStats(fresh, &io_snapshot, &any_read_error)) {
            (void)SyncOfficialStatsState(fresh, any_read_error, now_s, true);
            mvp_fresh_stats_ok = !any_read_error;
        }
        stats_dirty = true;
    }
    if (!hold_mvp_tail && config::IsKillModuleActive(settings)) {
        SyncSquadPeerIdentitySwaps(io_snapshot);
    }
    if (!hold_mvp_tail && pending_count_ > 0 && config::IsKillModuleActive(settings)) {
        ResolvePendingDeaths(io_snapshot, now_s);
        stats_dirty = true;
    }
    if (stats_dirty || ((in_world_phase || hold_mvp_tail) && config::IsKillModuleActive(settings))) {
        WriteKillStats(io_snapshot, settings);
    }

    // 4) 双 MVP 评选与单一来源 10 秒展示倒计时（切入 PostMissionMvp 必须等待新鲜官分且 pending 结清后再锁存，带安全超时兜底）
    bool allow_mvp_latch = true;
    if (need_mvp_latch_refresh) {
        const bool ready_now = mvp_fresh_stats_ok && (pending_count_ == 0) && !scan_aborted;
        if (ready_now) {
            mvp_latch_wait_sec_ = 0.0f;
            allow_mvp_latch     = true;
        } else {
            mvp_latch_wait_sec_ += safe_dt;
            const float max_wait = (pending_count_ > 0)
                                       ? static_cast<float>(kPendingDeathTimeoutSec + 0.15)
                                       : static_cast<float>(kMvpFreshStatsGraceSec);
            allow_mvp_latch = (mvp_latch_wait_sec_ >= max_wait);
        }
    }
    if (config::IsKillModuleActive(settings)) {
        UpdateMvp(io_snapshot, now_s, safe_dt, allow_mvp_latch);
    } else {
        mvp_latched_                       = false;
        mvp_window_expired_                = false;
        mvp_remaining_sec_                 = 0.0f;
        mvp_latch_wait_sec_                = 0.0f;
        io_snapshot.mvp_show_remaining_sec = 0.0f;
        io_snapshot.mvp_window_expired     = false;
    }

    prev_phase_ = phase;
    return true;
}

} // namespace icefeather
