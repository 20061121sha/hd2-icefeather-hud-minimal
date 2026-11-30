// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: tests/test_readers.cpp
// 职责:
//   对 src/readers/* 与 src/modules/* 全部四个模块（SquadReader /
//   EquipmentReader / WorldEnemiesReader / TacticalActionsManager）执行离线畸形内存
//   Fuzz 压力测试与合法 SOA 模拟世界全字段断言，全程不加载真实引擎 DLL、不运行游戏：
//     A. 全零基址 / 版本锁未通过：四个模块所有接口干净返回默认值；
//     B. 半损坏敌意世界 10,000 次：全局槽位与 SOA 指针随机注入 0xDEAD0000 /
//        0xFFFFFFFFFFFFFFFF / count=99999999 / 2^20 与 4096 全碰撞无终止符哈希表 /
//        非 2 的幂容量，配合看门狗线程证明 0 崩溃、0 死循环（max_iter 生效）；
//     C. 合法 4 人小队 + C4 背包联动 + 激光热量同步行 + 空仓挂机枪膛标志 + 重型敌人
//        距离排序 + ScoreDealer 计分 + 战备冷却 + 地面空弹支援武器自动检测：逐项断言。
// 运行: python build.py test tests/test_readers.cpp
// ============================================================================

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace {

// 线程过滤式全局 C++ 堆分配审计器（供 CaseK 验证稳态 0 堆分配与 ResetCache 0 堆泄漏，隔离后台看门狗线程）
std::atomic<DWORD>         g_heap_audit_tid{0u};
std::atomic<std::uint64_t> g_heap_audit_allocs{0u};
std::atomic<std::uint64_t> g_heap_audit_frees{0u};

struct ScopedHeapAudit {
    ScopedHeapAudit() noexcept {
        g_heap_audit_allocs.store(0u, std::memory_order_relaxed);
        g_heap_audit_frees.store(0u, std::memory_order_relaxed);
        g_heap_audit_tid.store(::GetCurrentThreadId(), std::memory_order_release);
    }
    ~ScopedHeapAudit() noexcept {
        g_heap_audit_tid.store(0u, std::memory_order_release);
    }
    ScopedHeapAudit(const ScopedHeapAudit&) = delete;
    ScopedHeapAudit& operator=(const ScopedHeapAudit&) = delete;

    [[nodiscard]] std::uint64_t Allocs() const noexcept {
        return g_heap_audit_allocs.load(std::memory_order_acquire);
    }
    [[nodiscard]] std::uint64_t Frees() const noexcept {
        return g_heap_audit_frees.load(std::memory_order_acquire);
    }
};

} // namespace

void* operator new(std::size_t size) {
    if (const DWORD tid = g_heap_audit_tid.load(std::memory_order_relaxed);
        tid != 0u && tid == ::GetCurrentThreadId()) {
        g_heap_audit_allocs.fetch_add(1u, std::memory_order_relaxed);
    }
    if (size == 0u) size = 1u;
    void* p = std::malloc(size);
    if (!p) std::abort();
    return p;
}

void* operator new[](std::size_t size) {
    if (const DWORD tid = g_heap_audit_tid.load(std::memory_order_relaxed);
        tid != 0u && tid == ::GetCurrentThreadId()) {
        g_heap_audit_allocs.fetch_add(1u, std::memory_order_relaxed);
    }
    if (size == 0u) size = 1u;
    void* p = std::malloc(size);
    if (!p) std::abort();
    return p;
}

void operator delete(void* ptr) noexcept {
    if (ptr != nullptr) {
        if (const DWORD tid = g_heap_audit_tid.load(std::memory_order_relaxed);
            tid != 0u && tid == ::GetCurrentThreadId()) {
            g_heap_audit_frees.fetch_add(1u, std::memory_order_relaxed);
        }
        std::free(ptr);
    }
}

void operator delete[](void* ptr) noexcept {
    if (ptr != nullptr) {
        if (const DWORD tid = g_heap_audit_tid.load(std::memory_order_relaxed);
            tid != 0u && tid == ::GetCurrentThreadId()) {
            g_heap_audit_frees.fetch_add(1u, std::memory_order_relaxed);
        }
        std::free(ptr);
    }
}

void operator delete(void* ptr, std::size_t) noexcept {
    ::operator delete(ptr);
}

void operator delete[](void* ptr, std::size_t) noexcept {
    ::operator delete[](ptr);
}

#include "config/settings.hpp"
#include "core/safe_mem.hpp"
#include "core/shared_types.hpp"
#include "audio/embedded_sfx.hpp"
#include "render/complete_gun_catalog.hpp"
#include "render/embedded_hud_textures.hpp"
#include "render/native_icon_atlas_table.hpp"
#include "render/stingray_icon_loader.hpp"
#include "readers/native_icon_dl.hpp"

#if __has_include("readers/squad_reader.hpp")
#include "readers/squad_reader.hpp"
#define IF_TEST_HAS_SQUAD 1
#else
#define IF_TEST_HAS_SQUAD 0
#endif

#if __has_include("readers/equipment_reader.hpp")
#include "readers/equipment_reader.hpp"
#define IF_TEST_HAS_EQUIP 1
#else
#define IF_TEST_HAS_EQUIP 0
#endif

#if __has_include("readers/world_enemies_reader.hpp")
#include "readers/world_enemies_reader.hpp"
#define IF_TEST_HAS_ENEMIES 1
#else
#define IF_TEST_HAS_ENEMIES 0
#endif

#if __has_include("modules/tactical_actions.hpp")
#include "modules/tactical_actions.hpp"
#define IF_TEST_HAS_TACTICAL 1
#else
#define IF_TEST_HAS_TACTICAL 0
#endif

namespace mockw {

// ---------------------------------------------------------------------------
// 1. 目标引擎构建 (b26568081) .data 全局指针槽 RVA 模拟布局
// ---------------------------------------------------------------------------
inline constexpr std::uint32_t kImageSize              = 0x03382000u;
inline constexpr std::uint32_t kTimeDateStamp          = 0x6AF322C1u;
inline constexpr std::uint32_t kRva_StratagemClock     = 0x02CE14F8u;
inline constexpr std::uint32_t kRva_GameMainContext    = 0x02CE1508u;
inline constexpr std::uint32_t kRva_PlayerManager      = 0x02CE1618u;
inline constexpr std::uint32_t kRva_StatModHost        = 0x02CE16A8u;
inline constexpr std::uint32_t kRva_Deposit            = 0x02CE1798u;
inline constexpr std::uint32_t kRva_Shield             = 0x02CE17D8u;
inline constexpr std::uint32_t kRva_WeaponMagazine     = 0x02CE17F8u;
inline constexpr std::uint32_t kRva_Health             = 0x02CE1838u;
inline constexpr std::uint32_t kRva_GameModeManager    = 0x02CE1850u;
inline constexpr std::uint32_t kRva_Inventory          = 0x02CE18E8u;
inline constexpr std::uint32_t kRva_Recharge           = 0x02CE1918u;
inline constexpr std::uint32_t kRva_ShieldCtrl         = 0x02CE19C0u;
inline constexpr std::uint32_t kRva_Displacement       = 0x02CE1C88u;
inline constexpr std::uint32_t kRva_ScoreManager       = 0x02CE1CA0u;
inline constexpr std::uint32_t kRva_ShipMaster         = 0x02CE1D90u;
inline constexpr std::uint32_t kRva_LocalUnit          = 0x02CE1E08u;
inline constexpr std::uint32_t kRva_WeaponRounds       = 0x02CE1EB0u;
inline constexpr std::uint32_t kRva_AvatarManager      = 0x02CE1EE0u;
inline constexpr std::uint32_t kRva_WeaponHeat         = 0x02CE1F08u;
inline constexpr std::uint32_t kRva_MissionManager     = 0x02CE1F20u;
inline constexpr std::uint32_t kRva_Equipment          = 0x02CE1F88u;
inline constexpr std::uint32_t kRva_WeaponWielder      = 0x02CE1FD0u;
inline constexpr std::uint32_t kRva_EntitySystemRoot   = 0x02CE41B8u;
inline constexpr std::uint32_t kRva_GameWorldMaster    = 0x02E27220u;
inline constexpr std::uint32_t kRva_CameraManager      = 0x02E287D0u;
inline constexpr std::uint32_t kRva_UiScreenManager    = 0x02E38170u;
inline constexpr std::uint32_t kRva_StratagemRoot      = 0x02E38188u;
inline constexpr std::uint32_t kRva_LobbyRoster        = 0x02E38210u;
inline constexpr std::uint32_t kRva_LocalUser          = 0x02E38228u;
inline constexpr std::uint32_t kRva_InvalidEntity0     = 0x02E3F0D0u;
inline constexpr std::uint32_t kRva_InvalidEntity1     = 0x02E3F0D4u;
inline constexpr std::uint32_t kRva_InvalidEntity2     = 0x02E3F0FCu;
inline constexpr std::uint32_t kRva_InvalidNetId       = 0x02E3FEB8u;
inline constexpr std::uint32_t kRva_StratagemInfoTable = 0x031870E0u;

// helldivers2.exe (TimeDateStamp=0x6AF2D5E6) UnitStorage
inline constexpr std::uint32_t kExeRva_UnitStorage     = 0x01AB76F8u;
inline constexpr std::uint32_t kExeImageSize           = 0x01AB8000u;

// ---------------------------------------------------------------------------
// 2. 结构体内部偏移
// ---------------------------------------------------------------------------
namespace off {
inline constexpr std::uint32_t kPM_Count        = 0x84;
inline constexpr std::uint32_t kPM_Descriptors  = 0xE8;
inline constexpr std::uint32_t kPM_Peers        = 0x2C8;
inline constexpr std::uint32_t kPM_PeerStride   = 0x38;
inline constexpr std::uint32_t kPM_Lifecycle    = 0x2E0;
inline constexpr std::uint32_t kPM_AvatarId     = 0x3A8;
inline constexpr std::uint32_t kPM_AvatarStride = 0x20;
inline constexpr std::uint32_t kLU_LocalPeer    = 0xB398;
inline constexpr std::uint32_t kLU_SlotCount    = 0x16390;
inline constexpr std::uint32_t kLU_SlotRows     = 0x16398;
inline constexpr std::uint32_t kLU_Size         = 0x17000;
inline constexpr std::uint32_t kLR_Stride       = 0xC0;
inline constexpr std::uint32_t kES_EntityMap    = 0xF1C978;
inline constexpr std::uint32_t kES_NetworkMap   = 0xF24990;
inline constexpr std::uint32_t kES_UnitMap      = 0xF2C9A8;
inline constexpr std::uint32_t kES_Descriptors  = 0xF349E0;
inline constexpr std::uint32_t kES_Size         = 0xF38000;
inline constexpr std::uint32_t kHP_Capacity     = 0x1010;
inline constexpr std::uint32_t kHP_Count        = 0x1020;
inline constexpr std::uint32_t kHP_Map          = 0x1030;
inline constexpr std::uint32_t kHP_Descriptors  = 0x1048;
inline constexpr std::uint32_t kHP_Records      = 0x1058;
inline constexpr std::uint32_t kHP_Ext          = 0x1060;
inline constexpr std::uint32_t kHP_Stride       = 0x1B8;
inline constexpr std::uint32_t kHP_Amount       = 0x14;
inline constexpr std::uint32_t kHP_Life         = 0x19C;
inline constexpr std::uint32_t kHP_ExtStride    = 28;
inline constexpr std::uint32_t kHP_ExtMax       = 20;
inline constexpr std::uint32_t kINV_Map         = 0x28;
inline constexpr std::uint32_t kINV_Back        = 0x40;
inline constexpr std::uint32_t kINV_Rows        = 0x50;
inline constexpr std::uint32_t kINV_Counts      = 0x58;
inline constexpr std::uint32_t kINV_StaticMap   = 0x68;
inline constexpr std::uint32_t kINV_StaticCfg   = 0xA8;
inline constexpr std::uint32_t kINV_Stride      = 48;
inline constexpr std::uint32_t kDEP_Map         = 32;
inline constexpr std::uint32_t kDEP_Back        = 56;
inline constexpr std::uint32_t kDEP_Rows        = 80;
inline constexpr std::uint32_t kDEP_ConfigMap   = 96;
inline constexpr std::uint32_t kDEP_Configs     = 160;
inline constexpr std::uint32_t kDEP_ConfigSize  = 152;
inline constexpr std::uint32_t kMAG_Map         = 32;
inline constexpr std::uint32_t kMAG_Back        = 56;
inline constexpr std::uint32_t kMAG_Other       = 72;
inline constexpr std::uint32_t kMAG_Rows        = 80;
inline constexpr std::uint32_t kMAG_OtherStride = 16;
inline constexpr std::uint32_t kMAG_ConfigMap   = 96;
inline constexpr std::uint32_t kMAG_Configs     = 160;
inline constexpr std::uint32_t kMAG_ConfigSize  = 160;
inline constexpr std::uint32_t kHEAT_Map        = 0x28;
inline constexpr std::uint32_t kHEAT_Back       = 0x40;
inline constexpr std::uint32_t kHEAT_TempArr    = 0x50;
inline constexpr std::uint32_t kHEAT_SyncArr    = 0x58;
inline constexpr std::uint32_t kHEAT_CfgMap     = 0x68;
inline constexpr std::uint32_t kHEAT_CfgArr     = 0xA8;
inline constexpr std::uint32_t kHEAT_CfgSize    = 0x250;
inline constexpr std::uint32_t kSC_Map          = 0x37D58;
inline constexpr std::uint32_t kSC_Records      = 0x37D98;
inline constexpr std::uint32_t kSC_Stride       = 40;
inline constexpr std::uint32_t kGM_Phase        = 0xAC29C;
inline constexpr std::uint32_t kMode_Active     = 0x08;
inline constexpr std::uint32_t kMode_Id         = 0x40;
inline constexpr std::uint32_t kMission_Active  = 0x50;
inline constexpr std::uint32_t kMission_Stage   = 0xAC8;
inline constexpr std::uint32_t kAV_Map          = 0xF8;
inline constexpr std::uint32_t kAV_Stamina      = 0x547894;
inline constexpr std::uint32_t kAV_RowStride    = 0x78;
inline constexpr std::uint32_t kAV_Size         = 0x548000;
inline constexpr std::uint32_t kUS_Objects      = 0x88;
inline constexpr std::uint32_t kUS_Count        = 0x98;
inline constexpr std::uint32_t kUS_Gens         = 0xA0;
inline constexpr std::uint32_t kUO_Poses        = 0x88;
inline constexpr std::uint32_t kPose_Trans      = 0x30;
inline constexpr std::uint32_t kCam_PoseRows    = 0x0C;
inline constexpr std::uint32_t kClock_NowUs     = 0x18;
inline constexpr std::uint32_t kStrat_HolderCnt = 0x2D800;
inline constexpr std::uint32_t kStrat_Stride    = 0x16C0;
inline constexpr std::uint32_t kStrat_StateOff  = 0x38;
inline constexpr std::uint32_t kStrat_Entries   = 0x188;
inline constexpr std::uint32_t kStrat_EntryCnt  = 0x788;
} // namespace off

inline constexpr std::uint32_t kScoreKills      = 0xD494C5CCu;
inline constexpr std::uint32_t kScoreTeamKills  = 0x9D531956u;
inline constexpr std::uint32_t kScoreDeaths     = 0x9D6C8635u;
inline constexpr std::uint32_t kScoreDamage     = 0x5C7A2930u;
inline constexpr std::uint32_t kScoreTeamDamage = 0xB5800E01u;

inline constexpr std::uint64_t kTypeAvatar      = 0x4D1C334D294DFA97ull;
inline constexpr std::uint64_t kTypeC4Detonator = 0x51F50D6321F52F3Dull;
inline constexpr std::uint64_t kTypeC4Pack      = 0x2A18F81C44A26771ull;
inline constexpr std::uint64_t kTypeSupplyPack  = 0x4EF9A47109239A58ull;
inline constexpr std::uint64_t kTypeEat17       = 0x80932FA0ED6901D3ull;
inline constexpr std::uint64_t kTypeLaserDagger = 0x56070F36CFFFA8A8ull;
inline constexpr std::uint64_t kTypeUnkHeavy    = 0xCAFEBABE11223344ull;
inline constexpr std::uint64_t kTypeUnkBoss     = 0xCAFEBABE55667788ull;

inline constexpr std::uint32_t kEmptyKey = 0xFFFFFFFFu;

// 合法世界中静态上限、护盾、热量、敌军与战备期望真值
inline constexpr std::int32_t kExpectedBaseStims    = 6;
inline constexpr std::int32_t kExpectedBaseGrenades = 7;
inline constexpr float        kExpectedShieldCur    = 75.5f;
inline constexpr float        kExpectedShieldMax    = 150.0f;
inline constexpr std::int32_t kExpectedDealerBonus0 = 5;
inline constexpr float        kExpectedHeatRatio    = 0.60f;
inline constexpr std::int32_t kExpectedHeatSinks    = 2;
inline constexpr float        kExpectedClosestDist  = 15.0f;
inline constexpr float        kExpectedBossDist     = 35.0f;
inline constexpr float        kExpectedDropDist     = 12.0f;
inline constexpr float        kExpectedEagleRemSec  = 25.0f;

// ---------------------------------------------------------------------------
// 3. VirtualAlloc 线性分配器
// ---------------------------------------------------------------------------
class Arena {
public:
    explicit Arena(std::size_t bytes) noexcept : size_(bytes) {
        base_ = static_cast<std::uint8_t*>(
            ::VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    }
    ~Arena() {
        if (base_ != nullptr) ::VirtualFree(base_, 0, MEM_RELEASE);
    }
    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;

    [[nodiscard]] bool ok() const noexcept { return base_ != nullptr; }
    [[nodiscard]] std::uintptr_t base() const noexcept { return reinterpret_cast<std::uintptr_t>(base_); }

    std::uintptr_t Alloc(std::size_t n, std::size_t align = 64) noexcept {
        const std::size_t cur = (cursor_ + (align - 1)) & ~(align - 1);
        if (base_ == nullptr || cur + n > size_) return 0;
        cursor_ = cur + n;
        std::memset(base_ + cur, 0, n);
        return base() + cur;
    }

private:
    std::uint8_t* base_{nullptr};
    std::size_t   size_{0};
    std::size_t   cursor_{0};
};

template <typename T>
inline void Put(std::uintptr_t addr, const T& v) noexcept {
    std::memcpy(reinterpret_cast<void*>(addr), &v, sizeof(T));
}
template <typename T>
inline T Get(std::uintptr_t addr) noexcept {
    T v{};
    std::memcpy(&v, reinterpret_cast<const void*>(addr), sizeof(T));
    return v;
}

// ---------------------------------------------------------------------------
// 4. 模拟游戏引擎映像 + 模拟可执行体映像 + 堆
// ---------------------------------------------------------------------------
class MockGame {
public:
    static constexpr std::size_t kHeapSize = 128u * 1024u * 1024u;

    MockGame() noexcept : image_(kImageSize), exe_(kExeImageSize), heap_(kHeapSize) {
        if (image_.ok()) WritePeHeader(image_.base(), kTimeDateStamp, kImageSize);
        if (exe_.ok()) WritePeHeader(exe_.base(), 0x6AF2D5E6u, kExeImageSize);
    }
    [[nodiscard]] bool ok() const noexcept { return image_.ok() && exe_.ok() && heap_.ok(); }
    [[nodiscard]] std::uintptr_t base() const noexcept { return image_.base(); }
    [[nodiscard]] std::uintptr_t exe_base() const noexcept { return exe_.base(); }
    [[nodiscard]] std::uintptr_t heap_lo() const noexcept { return heap_.base(); }
    [[nodiscard]] std::uintptr_t heap_hi() const noexcept { return heap_.base() + kHeapSize; }
    Arena& heap() noexcept { return heap_; }

    void SetGlobal(std::uint32_t rva, std::uint64_t value) noexcept { Put<std::uint64_t>(base() + rva, value); }
    void SetGlobal32(std::uint32_t rva, std::uint32_t value) noexcept { Put<std::uint32_t>(base() + rva, value); }
    void SetExeGlobal(std::uint32_t rva, std::uint64_t value) noexcept { Put<std::uint64_t>(exe_base() + rva, value); }

    // 保留玩家 3 的装备行指针、Boss 描述符/血量记录指针与 P0 计分增量指针，方便测试动态事件并回滚
    std::uintptr_t p3_inv_row_addr{0};
    std::uintptr_t boss_desc_addr{0};
    std::uintptr_t boss_hp_rec_addr{0};
    std::uintptr_t p0_dealer_bonus_addr{0};

private:
    static void WritePeHeader(std::uintptr_t b, std::uint32_t ts, std::uint32_t img_sz) noexcept {
        Put<std::uint16_t>(b + 0x00, 0x5A4D);
        Put<std::int32_t>(b + 0x3C, 0x80);
        Put<std::uint32_t>(b + 0x80, 0x00004550);
        Put<std::uint16_t>(b + 0x84, 0x8664);
        Put<std::uint16_t>(b + 0x86, 1);
        Put<std::uint32_t>(b + 0x88, ts);
        Put<std::uint16_t>(b + 0x94, 0xF0);
        Put<std::uint16_t>(b + 0x98, 0x020B);
        Put<std::uint32_t>(b + 0x98 + 56, img_sz);
    }

    Arena image_;
    Arena exe_;
    Arena heap_;
};

// ---------------------------------------------------------------------------
// 5. 开放寻址哈希表构造器（支持 8B 与 20B 槽位步长）
// ---------------------------------------------------------------------------
inline constexpr std::uint32_t kDefaultMult = 0x9E3779B1u;
using KV = std::vector<std::pair<std::uint32_t, std::uint32_t>>;

inline void BuildHashMap(Arena& heap, std::uintptr_t hdr, const KV& kv,
                         std::uint32_t cap = 64, std::uint32_t mult = kDefaultMult,
                         std::size_t stride = 8u) noexcept {
    const std::uintptr_t slots = heap.Alloc(static_cast<std::size_t>(cap) * stride, 16);
    for (std::uint32_t i = 0; i < cap; ++i) {
        Put<std::uint32_t>(slots + i * stride, kEmptyKey);
        Put<std::uint32_t>(slots + i * stride + 4u, 0xFFFFFFFFu);
    }
    for (const auto& [key, dense] : kv) {
        for (std::uint32_t probe = 0; probe < cap; ++probe) {
            const std::uintptr_t cell = slots + ((key * mult + probe) & (cap - 1u)) * stride;
            if (Get<std::uint32_t>(cell) == kEmptyKey) {
                Put<std::uint32_t>(cell, key);
                Put<std::uint32_t>(cell + 4u, dense);
                break;
            }
        }
    }
    Put<std::uint64_t>(hdr + 0x00, static_cast<std::uint64_t>(slots));
    Put<std::uint32_t>(hdr + 0x08, cap);
    Put<std::uint32_t>(hdr + 0x0C, kEmptyKey);
    Put<std::uint32_t>(hdr + 0x10, mult);
}

inline void BuildHostileHashMap(Arena& heap, std::uintptr_t hdr, std::uint32_t cap_log2 = 20) noexcept {
    const std::uint32_t cap = 1u << cap_log2;
    const std::uintptr_t slots = heap.Alloc(static_cast<std::size_t>(cap) * 8u, 16);
    if (slots == 0) {
        Put<std::uint64_t>(hdr, 0xDEAD0000ull);
    } else {
        for (std::uint32_t i = 0; i < cap; ++i) {
            Put<std::uint32_t>(slots + i * 8u, 0x13579BDFu);
            Put<std::uint32_t>(slots + i * 8u + 4u, 0x7FFFFFFFu);
        }
        Put<std::uint64_t>(hdr, static_cast<std::uint64_t>(slots));
    }
    Put<std::uint32_t>(hdr + 0x08, cap);
    Put<std::uint32_t>(hdr + 0x0C, kEmptyKey);
    Put<std::uint32_t>(hdr + 0x10, 1u);
}

inline void BuildCollisionHashMap(Arena& heap, std::uintptr_t hdr) noexcept {
    BuildHostileHashMap(heap, hdr, 12);
}

// ---------------------------------------------------------------------------
// 6. 合法世界期望真值与构造器
// ---------------------------------------------------------------------------
struct ExpectedPlayer {
    std::uint64_t peer;
    std::uint32_t player_entity, avatar_entity, avatar_netid, avatar_unit;
    std::int32_t  hp, max_hp;
    std::uint32_t life;
    std::uint32_t stims, grenades;
    std::uint32_t primary, secondary, support, backpack;
    std::uint64_t support_type, backpack_type;
    std::uint32_t backpack_amount;
    std::uint32_t kills, deaths, team_kills;
    std::uint32_t mag_rounds, mag_spares, mag_capacity;
    std::uint8_t  mag_chamber_empty; // +0x08: 1=空膛无弹, 0=非空
    std::uint32_t slot;
    float         stamina;
    float         pos[3];
    const char*   name;
};

struct ExpectedWorld {
    ExpectedPlayer p[4];
    std::uint32_t  count{4};
    std::uint64_t  local_peer{0};
    std::uint32_t  phase{4};
};

inline ExpectedWorld MakeDefaultExpected() noexcept {
    static const char* const kNames[4] = {"\xE5\x86\xB0\xE7\xBE\xBD", "SkyeShade", "FireScallion", "Helldiver_04"};
    ExpectedWorld w{};
    for (std::uint32_t i = 0; i < 4; ++i) {
        ExpectedPlayer& e   = w.p[i];
        e.peer              = 0x0110000100A0B000ull + i;
        e.player_entity     = 0x00010100u + i;
        e.avatar_entity     = 0x00020200u + i;
        e.avatar_netid      = 100u + i;
        e.avatar_unit       = (3u << 22) | (10u + i);
        e.hp                = (i == 2) ? 0 : static_cast<std::int32_t>(150 - i * 25);
        e.max_hp            = 150;
        e.life              = (i == 2) ? 2u : 0u;
        e.stims             = 4u - i;
        e.grenades          = 3u + i;
        e.primary           = 0x00030300u + i * 0x10u;
        e.secondary         = e.primary + 1u;
        e.support           = e.primary + 2u;
        e.backpack          = e.primary + 3u;
        e.support_type      = (i == 0) ? kTypeC4Detonator : ((i == 3) ? kTypeEat17 : 0x1111222233330000ull + i);
        e.backpack_type     = (i == 0) ? kTypeC4Pack : (i == 1 ? kTypeSupplyPack : 0x5555666677770000ull + i);
        e.backpack_amount   = (i == 0) ? 3u : (i == 1 ? 4u : 0u);
        e.kills             = 120u + i * 7u;
        e.deaths            = i;
        e.team_kills        = (i == 3) ? 1u : 0u;
        // 玩家 2 主武器测试空仓挂机：rounds=0, spares=0, chamber_empty(row+0x08)=1
        e.mag_rounds        = (i == 2) ? 0u : (30u - i);
        e.mag_spares        = (i == 2) ? 0u : (5u + i);
        e.mag_capacity      = 45u;
        e.mag_chamber_empty = (i == 2) ? 1u : 0u;
        e.slot              = (i + 1u) % 4u;
        e.stamina           = 0.8f - 0.1f * static_cast<float>(i);
        e.pos[0]            = 100.0f + static_cast<float>(i);
        e.pos[1]            = -20.5f;
        e.pos[2]            = 3000.25f - static_cast<float>(i) * 10.0f;
        e.name              = kNames[i];
    }
    w.local_peer = w.p[0].peer;
    return w;
}

inline void PutDescriptor(std::uintptr_t at, std::uint64_t type, std::uint32_t entity,
                          std::uint32_t unit, std::uint32_t netid, std::uint32_t flags) noexcept {
    Put<std::uint64_t>(at + 0, type);
    Put<std::uint32_t>(at + 8, entity);
    Put<std::uint32_t>(at + 12, unit);
    Put<std::uint32_t>(at + 16, netid);
    Put<std::uint32_t>(at + 20, flags);
}

inline bool BuildValidWorld(MockGame& g, const ExpectedWorld& w) noexcept {
    Arena& h = g.heap();
    g.SetGlobal32(kRva_InvalidEntity0, 0xFFFFFFFFu);
    g.SetGlobal32(kRva_InvalidEntity1, 0xFFFFFFFFu);
    g.SetGlobal32(kRva_InvalidEntity2, 0xFFFFFFFFu);
    g.SetGlobal32(kRva_InvalidNetId, 0x00007FFFu);

    // 1. GameWorld 主实例 + 阶段 + 地面实战任务模式
    const std::uintptr_t gw      = h.Alloc(0x1000);
    const std::uintptr_t gm      = h.Alloc(off::kGM_Phase + 0x100, 4096);
    const std::uintptr_t mode    = h.Alloc(0x100);
    const std::uintptr_t mission = h.Alloc(0x1000);
    if (!gw || !gm || !mode || !mission) return false;
    g.SetGlobal(kRva_GameWorldMaster, gw);
    g.SetGlobal(kRva_GameMainContext, gm);
    g.SetGlobal(kRva_GameModeManager, mode);
    g.SetGlobal(kRva_MissionManager, mission);
    Put<std::uint32_t>(gm + off::kGM_Phase, w.phase);
    Put<std::uint32_t>(mode + off::kMode_Active, 1u);
    Put<std::uint32_t>(mode + off::kMode_Id, 1u);
    Put<std::uint32_t>(mission + off::kMission_Active, 1u);
    Put<std::uint32_t>(mission + off::kMission_Stage, 2u);

    // 2. CameraManager：单位正交右手系位姿（Row0=右+X, Row1=前+Y, Row2=上+Z, Row3=本机附近位置）
    const std::uintptr_t cam = h.Alloc(0x300);
    if (!cam) return false;
    g.SetGlobal(kRva_CameraManager, cam);
    const float cam_rows[4][4] = {
        {1.0f, 0.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, 1.0f, 0.0f},
        {w.p[0].pos[0], w.p[0].pos[1] - 4.0f, w.p[0].pos[2] + 1.8f, 1.0f},
    };
    std::memcpy(reinterpret_cast<void*>(cam + off::kCam_PoseRows), cam_rows, sizeof(cam_rows));

    // 3. EntitySystemRoot（4 名潜兵 + 全部装备 + 2 名重型/Boss 敌军）
    const std::uintptr_t es = h.Alloc(off::kES_Size, 4096);
    if (es == 0) return false;
    g.SetGlobal(kRva_EntitySystemRoot, es);
    KV ent_kv, net_kv, unit_kv;
    std::uint32_t next = 0;
    auto add_entity = [&](std::uint64_t type, std::uint32_t entity, std::uint32_t unit,
                          std::uint32_t netid, std::uint32_t flags) {
        const std::uint32_t slot = next++;
        PutDescriptor(es + off::kES_Descriptors + slot * 24u, type, entity, unit, netid, flags);
        ent_kv.emplace_back(entity, slot);
        if (netid != 32767u) net_kv.emplace_back(netid, slot);
        if (unit != 0u) unit_kv.emplace_back(unit, entity);
        return slot;
    };
    std::uint32_t avatar_slot[4]{}, primary_slot[4]{}, sec_slot[4]{}, sup_slot[4]{}, pack_slot[4]{};
    const std::uint32_t p3_eat_unit  = (3u << 22) | 22u;
    const std::uint32_t p1_pack_unit = (3u << 22) | 23u;
    for (std::uint32_t i = 0; i < w.count; ++i) {
        const ExpectedPlayer& e = w.p[i];
        avatar_slot[i]  = add_entity(kTypeAvatar, e.avatar_entity, e.avatar_unit, e.avatar_netid, (i == 0) ? 1u : 0u);
        primary_slot[i] = add_entity(0xAAAA000000000000ull + i, e.primary, 0, 32767u, 0u);
        sec_slot[i]     = add_entity((i == 1) ? kTypeLaserDagger : (0xBBBB000000000000ull + i), e.secondary, 0, 32767u, 0u);
        sup_slot[i]     = add_entity(e.support_type, e.support, (i == 3) ? p3_eat_unit : 0u, 32767u, 0u);
        pack_slot[i]    = add_entity(e.backpack_type, e.backpack, (i == 1) ? p1_pack_unit : 0u, 32767u, 0u);
    }
    const std::uint32_t enemy_boss_ent  = 0x00090001u;
    const std::uint32_t enemy_heavy_ent = 0x00090002u;
    const std::uint32_t enemy_boss_unit  = (3u << 22) | 20u;
    const std::uint32_t enemy_heavy_unit = (3u << 22) | 21u;
    const std::uint32_t boss_desc_slot  = add_entity(kTypeUnkBoss, enemy_boss_ent, enemy_boss_unit, 200u, 0u);
    const std::uint32_t heavy_desc_slot = add_entity(kTypeUnkHeavy, enemy_heavy_ent, enemy_heavy_unit, 201u, 0u);

    BuildHashMap(h, es + off::kES_EntityMap, ent_kv, 128);
    BuildHashMap(h, es + off::kES_NetworkMap, net_kv, 128);
    BuildHashMap(h, es + off::kES_UnitMap, unit_kv, 128);

    // 4. PlayerManager + LocalUser + LobbyRoster
    const std::uintptr_t pm = h.Alloc(0x1000);
    const std::uintptr_t lu = h.Alloc(off::kLU_Size);
    const std::uintptr_t lr = h.Alloc(off::kLR_Stride * 8u);
    if (!pm || !lu || !lr) return false;
    g.SetGlobal(kRva_PlayerManager, pm);
    g.SetGlobal(kRva_LocalUser, lu);
    g.SetGlobal(kRva_LobbyRoster, lr);
    Put<std::uint32_t>(pm + off::kPM_Count, w.count);
    Put<std::uint64_t>(lu + off::kLU_LocalPeer, w.local_peer);
    Put<std::uint32_t>(lu + off::kLU_SlotCount, w.count);
    for (std::uint32_t i = 0; i < w.count; ++i) {
        const ExpectedPlayer& e = w.p[i];
        const std::uintptr_t pd = h.Alloc(24, 8);
        PutDescriptor(pd, 0xCCCC000000000000ull, e.player_entity, 0, 32767u, 1u);
        Put<std::uint64_t>(pm + off::kPM_Descriptors + i * 8u, pd);
        Put<std::uint64_t>(pm + off::kPM_Peers + i * off::kPM_PeerStride, e.peer);
        Put<std::uint32_t>(pm + off::kPM_Lifecycle + i * off::kPM_PeerStride, 1u);
        Put<std::uint32_t>(pm + off::kPM_AvatarId + i * off::kPM_AvatarStride, e.avatar_netid);
        const std::uint32_t row = w.count - 1u - i;
        Put<std::uint64_t>(lu + off::kLU_SlotRows + row * 0x20u, e.peer);
        Put<std::uint32_t>(lu + off::kLU_SlotRows + row * 0x20u + 0x14u, e.slot);
        const std::uintptr_t lre = lr + ((i + 2u) % 8u) * off::kLR_Stride;
        Put<std::uint64_t>(lre, e.peer);
        std::memcpy(reinterpret_cast<void*>(lre + 8), e.name, std::strlen(e.name));
    }

    // 5. HealthComponentManager（索引 0..3 为潜兵，索引 4=巨型 Boss 35m，索引 5=重型威胁 15m）
    const std::uintptr_t hp      = h.Alloc(0x1100);
    const std::uintptr_t hp_desc = h.Alloc(8u * 16u);
    const std::uintptr_t hp_rec  = h.Alloc(off::kHP_Stride * 16u);
    const std::uintptr_t hp_ext  = h.Alloc(off::kHP_ExtStride * 16u);
    if (!hp || !hp_desc || !hp_rec || !hp_ext) return false;
    g.SetGlobal(kRva_Health, hp);
    Put<std::uint32_t>(hp + off::kHP_Capacity, 16u);
    Put<std::uint32_t>(hp + off::kHP_Count, 6u);
    Put<std::uint64_t>(hp + off::kHP_Descriptors, hp_desc);
    Put<std::uint64_t>(hp + off::kHP_Records, hp_rec);
    Put<std::uint64_t>(hp + off::kHP_Ext, hp_ext);
    KV hp_kv;
    for (std::uint32_t i = 0; i < w.count; ++i) {
        const ExpectedPlayer& e = w.p[i];
        Put<std::uint64_t>(hp_desc + i * 8u, es + off::kES_Descriptors + avatar_slot[i] * 24u);
        Put<std::int32_t>(hp_rec + i * off::kHP_Stride + off::kHP_Amount, e.hp);
        Put<std::uint32_t>(hp_rec + i * off::kHP_Stride + off::kHP_Life, e.life);
        Put<std::int32_t>(hp_ext + i * off::kHP_ExtStride + off::kHP_ExtMax, e.max_hp);
        hp_kv.emplace_back(e.avatar_entity, i);
    }
    // 索引 4：未知巨型 Boss (max_hp=6000 >= 5000 -> Apex)
    Put<std::uint64_t>(hp_desc + 4u * 8u, es + off::kES_Descriptors + boss_desc_slot * 24u);
    g.boss_desc_addr   = es + off::kES_Descriptors + boss_desc_slot * 24u;
    g.boss_hp_rec_addr = hp_rec + 4u * off::kHP_Stride;
    Put<std::int32_t>(hp_rec + 4u * off::kHP_Stride + off::kHP_Amount, 4500);
    Put<std::uint32_t>(hp_rec + 4u * off::kHP_Stride + off::kHP_Life, 0u);
    Put<std::int32_t>(hp_ext + 4u * off::kHP_ExtStride + off::kHP_ExtMax, 6000);
    hp_kv.emplace_back(enemy_boss_ent, 4u);
    // 索引 5：未知重型威胁 (max_hp=1800 >= 650 -> Heavy)
    Put<std::uint64_t>(hp_desc + 5u * 8u, es + off::kES_Descriptors + heavy_desc_slot * 24u);
    Put<std::int32_t>(hp_rec + 5u * off::kHP_Stride + off::kHP_Amount, 1200);
    Put<std::uint32_t>(hp_rec + 5u * off::kHP_Stride + off::kHP_Life, 0u);
    Put<std::int32_t>(hp_ext + 5u * off::kHP_ExtStride + off::kHP_ExtMax, 1800);
    hp_kv.emplace_back(enemy_heavy_ent, 5u);
    BuildHashMap(h, hp + off::kHP_Map, hp_kv, 64);

    // 6. InventoryComponentManager
    const std::uintptr_t inv      = h.Alloc(0x200);
    const std::uintptr_t inv_back = h.Alloc(8u * 8u);
    const std::uintptr_t inv_rows = h.Alloc(off::kINV_Stride * 8u);
    const std::uintptr_t inv_cnt  = h.Alloc(8u * 8u);
    if (!inv || !inv_back || !inv_rows || !inv_cnt) return false;
    g.SetGlobal(kRva_Inventory, inv);
    Put<std::uint64_t>(inv + off::kINV_Back, inv_back);
    Put<std::uint64_t>(inv + off::kINV_Rows, inv_rows);
    Put<std::uint64_t>(inv + off::kINV_Counts, inv_cnt);
    KV inv_kv;
    for (std::uint32_t i = 0; i < w.count; ++i) {
        const ExpectedPlayer& e = w.p[i];
        const std::uintptr_t r  = inv_rows + i * off::kINV_Stride;
        if (i == 3) g.p3_inv_row_addr = r;
        Put<std::uint64_t>(inv_back + i * 8u, es + off::kES_Descriptors + avatar_slot[i] * 24u);
        Put<std::uint32_t>(r + 0, e.primary);
        Put<std::uint32_t>(r + 4, e.secondary);
        Put<std::uint32_t>(r + 8, e.support);
        Put<std::uint32_t>(r + 12, e.backpack);
        Put<std::uint32_t>(r + 16, e.primary);
        Put<std::uint32_t>(r + 28, 1u);
        Put<std::uint64_t>(r + 40, 0x0DEF000000000001ull + i);
        Put<std::uint32_t>(inv_cnt + i * 8u + 0, e.grenades);
        Put<std::uint32_t>(inv_cnt + i * 8u + 4, e.stims);
        inv_kv.emplace_back(e.avatar_entity, i);
    }
    BuildHashMap(h, inv + off::kINV_Map, inv_kv, 64);
    BuildHashMap(h, inv + off::kINV_StaticMap, {}, 16);

    // 7. DepositComponentManager（P0 C4 炸药包 3/6，P1 B-1 补给包 4/4）
    const std::uintptr_t dep      = h.Alloc(0x200);
    const std::uintptr_t dep_back = h.Alloc(8u * 8u);
    const std::uintptr_t dep_rows = h.Alloc(8u * 8u);
    const std::uintptr_t dep_cfg  = h.Alloc(off::kDEP_ConfigSize * 4u);
    if (!dep || !dep_back || !dep_rows || !dep_cfg) return false;
    g.SetGlobal(kRva_Deposit, dep);
    Put<std::uint64_t>(dep + off::kDEP_Back, dep_back);
    Put<std::uint64_t>(dep + off::kDEP_Rows, dep_rows);
    Put<std::uint64_t>(dep + off::kDEP_Configs, dep_cfg);
    KV dep_kv, dep_cfg_kv;
    std::uint32_t dn = 0;
    for (std::uint32_t i = 0; i < w.count; ++i) {
        const ExpectedPlayer& e = w.p[i];
        if (e.backpack_type != kTypeC4Pack && e.backpack_type != kTypeSupplyPack) continue;
        Put<std::uint64_t>(dep_back + dn * 8u, es + off::kES_Descriptors + pack_slot[i] * 24u);
        Put<std::uint32_t>(dep_rows + dn * 8u + 0, e.backpack_amount);
        Put<std::uint32_t>(dep_rows + dn * 8u + 4, 0u);
        Put<std::int32_t>(dep_cfg + dn * off::kDEP_ConfigSize + 0, (e.backpack_type == kTypeC4Pack) ? 6 : 4);
        dep_kv.emplace_back(e.backpack, dn);
        dep_cfg_kv.emplace_back(e.backpack, dn);
        ++dn;
    }
    BuildHashMap(h, dep + off::kDEP_Map, dep_kv, 32);
    BuildHashMap(h, dep + off::kDEP_ConfigMap, dep_cfg_kv, 32);

    // 8. WeaponMagazineComponentManager（4 把主武器 + P3 的空弹 EAT-17 支援武器）
    const std::uintptr_t mag       = h.Alloc(0x200);
    const std::uintptr_t mag_back  = h.Alloc(8u * 16u);
    const std::uintptr_t mag_rows  = h.Alloc(12u * 16u);
    const std::uintptr_t mag_other = h.Alloc(off::kMAG_OtherStride * 16u);
    const std::uintptr_t mag_cfg   = h.Alloc(off::kMAG_ConfigSize * 16u);
    if (!mag || !mag_back || !mag_rows || !mag_other || !mag_cfg) return false;
    g.SetGlobal(kRva_WeaponMagazine, mag);
    Put<std::uint64_t>(mag + off::kMAG_Back, mag_back);
    Put<std::uint64_t>(mag + off::kMAG_Rows, mag_rows);
    Put<std::uint64_t>(mag + off::kMAG_Other, mag_other);
    Put<std::uint64_t>(mag + off::kMAG_Configs, mag_cfg);
    KV mag_kv;
    for (std::uint32_t i = 0; i < w.count; ++i) {
        const ExpectedPlayer& e = w.p[i];
        Put<std::uint64_t>(mag_back + i * 8u, es + off::kES_Descriptors + primary_slot[i] * 24u);
        Put<std::uint32_t>(mag_rows + i * 12u + 0, e.mag_spares);
        Put<std::uint32_t>(mag_rows + i * 12u + 4, e.mag_rounds);
        // 0x077A858: +0x08 字节为 chamber_empty（1=空膛无弹，0=非空）
        Put<std::uint8_t>(mag_rows + i * 12u + 8, e.mag_chamber_empty);
        // 故意在 P2 (空膛) 的 +0x48 膛内投射物槽留一个残留非零值，验证 chamber_empty==1 必须优先判空！
        Put<std::uint32_t>(mag_other + i * off::kMAG_OtherStride + 8, 1u);
        Put<std::uint32_t>(mag_cfg + i * off::kMAG_ConfigSize + 136, e.mag_capacity);
        Put<std::uint32_t>(mag_cfg + i * off::kMAG_ConfigSize + 148, 8u);
        Put<std::uint8_t>(mag_cfg + i * off::kMAG_ConfigSize + 156, 1u);
        Put<std::uint8_t>(mag_cfg + i * off::kMAG_ConfigSize + 157, 1u);
        mag_kv.emplace_back(e.primary, i);
    }
    // 索引 4：P3 携带的打空 EAT-17 支援武器（rounds=0, spares=0, chamber_empty=1, cap=1）
    Put<std::uint64_t>(mag_back + 4u * 8u, es + off::kES_Descriptors + sup_slot[3] * 24u);
    Put<std::uint32_t>(mag_rows + 4u * 12u + 0, 0u);
    Put<std::uint32_t>(mag_rows + 4u * 12u + 4, 0u);
    Put<std::uint8_t>(mag_rows + 4u * 12u + 8, 1u); // chamber_empty = 1
    Put<std::uint32_t>(mag_cfg + 4u * off::kMAG_ConfigSize + 136, 1u);
    Put<std::uint32_t>(mag_cfg + 4u * off::kMAG_ConfigSize + 148, 0u);
    mag_kv.emplace_back(w.p[3].support, 4u);
    BuildHashMap(h, mag + off::kMAG_Map, mag_kv, 64);
    BuildHashMap(h, mag + off::kMAG_ConfigMap, mag_kv, 64);

    // 9. WeaponHeatComponentManager（P1 副武器激光匕首：仅填充 +0x58 网络同步行，+0x50 置空）
    {
        const std::uintptr_t heat      = h.Alloc(0x200);
        const std::uintptr_t heat_back = h.Alloc(8u * 4u);
        const std::uintptr_t heat_sync = h.Alloc(12u * 4u);
        const std::uintptr_t heat_cfg  = h.Alloc(off::kHEAT_CfgSize * 4u);
        if (!heat || !heat_back || !heat_sync || !heat_cfg) return false;
        g.SetGlobal(kRva_WeaponHeat, heat);
        Put<std::uint64_t>(heat + off::kHEAT_Back, heat_back);
        Put<std::uint64_t>(heat + off::kHEAT_TempArr, 0ull); // +0x50 故意为空，验证仅靠 +0x58 同步行可读出温度
        Put<std::uint64_t>(heat + off::kHEAT_SyncArr, heat_sync);
        Put<std::uint64_t>(heat + off::kHEAT_CfgArr, heat_cfg);
        Put<std::uint64_t>(heat_back + 0, es + off::kES_Descriptors + sec_slot[1] * 24u);
        Put<std::int32_t>(heat_sync + 0, kExpectedHeatSinks);
        Put<float>(heat_sync + 4, 60.0f);
        Put<std::uint8_t>(heat_sync + 8, 1u);
        Put<std::int32_t>(heat_cfg + 0x5C, 3);
        Put<float>(heat_cfg + 0x60, 100.0f);
        BuildHashMap(h, heat + off::kHEAT_Map, {{w.p[1].secondary, 0u}}, 16);
        BuildHashMap(h, heat + off::kHEAT_CfgMap, {{w.p[1].secondary, 0u}}, 16);
    }

    // 10. ScoreManager（0x15A5A20 20B 开放寻址表 + 64×0x148 ScoreDealer 增量块）
    const std::uintptr_t sc = h.Alloc(off::kSC_Records + off::kSC_Stride * 4u + 0x100, 4096);
    if (!sc) return false;
    g.SetGlobal(kRva_ScoreManager, sc);
    KV sc_kv;
    for (std::uint32_t i = 0; i < w.count; ++i) {
        const ExpectedPlayer& e = w.p[i];
        const KV stats_kv = {
            {kScoreKills, e.kills},
            {kScoreDeaths, e.deaths},
            {kScoreTeamKills, e.team_kills},
            {kScoreDamage, e.kills * 100u},
            {kScoreTeamDamage, 0u},
        };
        const std::uintptr_t rec = sc + off::kSC_Records + i * off::kSC_Stride;
        BuildHashMap(h, rec, stats_kv, 16, kDefaultMult, 20u);
        if (i == 0) {
            const std::uintptr_t dealers = h.Alloc(64u * 0x148u, 16);
            if (!dealers) return false;
            Put<std::uint64_t>(dealers + 0, 0xABCDEF01ULL); // 非零来源 ID
            Put<std::uint32_t>(dealers + 8, kScoreKills);
            g.p0_dealer_bonus_addr = dealers + 12;
            Put<std::int32_t>(dealers + 12, kExpectedDealerBonus0);
            Put<std::uint64_t>(rec + 0x18, dealers);
        }
        sc_kv.emplace_back(e.player_entity, i);
    }
    BuildHashMap(h, sc + off::kSC_Map, sc_kv, 16);

    // 11. AvatarManager（体力比例）
    const std::uintptr_t av = h.Alloc(off::kAV_Size, 4096);
    if (!av) return false;
    g.SetGlobal(kRva_AvatarManager, av);
    KV av_kv;
    for (std::uint32_t i = 0; i < w.count; ++i) {
        Put<float>(av + off::kAV_Stamina + i * off::kAV_RowStride, w.p[i].stamina);
        av_kv.emplace_back(w.p[i].avatar_entity, i);
    }
    BuildHashMap(h, av + off::kAV_Map, av_kv, 64);

    // 12. EntitySystemRoot 内 DataLibrary 静态配置表（u64 哈希 % 桶数）
    {
        const std::uintptr_t inv_dl = h.Alloc(0xAC0 + 0x90 * 4u, 16);
        const std::uintptr_t thr_dl = h.Alloc(0x5C0 + 0x168 * 4u, 16);
        if (!inv_dl || !thr_dl) return false;
        Put<std::uint64_t>(es + 0xF146C8u, inv_dl);
        Put<std::uint64_t>(es + 0xF14758u, thr_dl);
        const std::uint32_t b0 = static_cast<std::uint32_t>(kTypeAvatar % 0xACull);
        Put<std::uint64_t>(inv_dl + b0 * 16u, kTypeAvatar);
        Put<std::uint32_t>(inv_dl + b0 * 16u + 8u, 0u);
        Put<std::int32_t>(inv_dl + 0xAC0 + 0x38, kExpectedBaseStims);
        for (std::uint32_t i = 0; i < w.count; ++i) {
            const std::uint64_t th = 0x0DEF000000000001ull + i;
            const std::uint32_t b  = static_cast<std::uint32_t>(th % 0x5Cull);
            Put<std::uint64_t>(thr_dl + b * 16u, th);
            Put<std::uint32_t>(thr_dl + b * 16u + 8u, i);
            Put<std::int32_t>(thr_dl + 0x5C0 + i * 0x168u + 0x68, kExpectedBaseGrenades);
        }
    }

    // 13. ShieldComponentManager
    {
        const std::uintptr_t sh      = h.Alloc(0x200);
        const std::uintptr_t sh_back = h.Alloc(8u * 8u);
        const std::uintptr_t sh_rows = h.Alloc(20u * 8u);
        const std::uintptr_t sh_cfg  = h.Alloc(0x158u * 8u);
        if (!sh || !sh_back || !sh_rows || !sh_cfg) return false;
        g.SetGlobal(kRva_Shield, sh);
        Put<std::uint64_t>(sh + 0x48, sh_back);
        Put<std::uint64_t>(sh + 0x58, sh_rows);
        Put<std::uint64_t>(sh + 0xA8, sh_cfg);
        Put<std::uint64_t>(sh_back + 2u * 8u, es + off::kES_Descriptors + avatar_slot[3] * 24u);
        Put<std::uint8_t>(sh_rows + 2u * 20u + 2u, 0u);
        Put<float>(sh_rows + 2u * 20u + 4u, kExpectedShieldCur);
        Put<float>(sh_cfg + 5u * 0x158u + 0x4C, kExpectedShieldMax);
        Put<std::int32_t>(sh_cfg + 2u * 0x158u + 0, 9999);
        Put<std::int32_t>(sh_cfg + 2u * 0x158u + 4, 12345);
        BuildHashMap(h, sh + 0x30, {{w.p[3].avatar_entity, 2u}}, 16);
        BuildHashMap(h, sh + 0x68, {{w.p[3].avatar_entity, 5u}}, 16);
    }

    // 14. 战略配备全局表 (*0x02E38188) + 游戏微秒时钟 (*0x02CE14F8) + StratagemInfo 表 (0x031870E0)
    {
        const std::uintptr_t clk = h.Alloc(0x80);
        const std::uintptr_t sr  = h.Alloc(off::kStrat_HolderCnt + 0x100, 4096);
        if (!clk || !sr) return false;
        g.SetGlobal(kRva_StratagemClock, clk);
        g.SetGlobal(kRva_StratagemRoot, sr);
        const std::uint64_t now_us = 100'000'000ULL; // 100.0s
        Put<std::uint64_t>(clk + off::kClock_NowUs, now_us);
        Put<std::uint32_t>(sr + off::kStrat_HolderCnt, w.count);

        // 在 StratagemInfoPtrTable[3] 放置 Eagle500kg 定义记录
        const std::uintptr_t info3 = h.Alloc(0x100);
        Put<std::uint32_t>(info3 + 0x00, 3u);
        Put<std::uint32_t>(info3 + 0x04, 1003u);
        Put<float>(info3 + 0x68, 120.0f);
        Put<std::uint64_t>(g.base() + kRva_StratagemInfoTable + 3u * 8u, info3);

        for (std::uint32_t i = 0; i < w.count; ++i) {
            const std::uintptr_t holder = sr + i * off::kStrat_Stride;
            const std::uintptr_t state  = holder + off::kStrat_StateOff;
            Put<std::uint64_t>(holder + 0x00, w.p[i].peer);
            Put<std::uint32_t>(state + off::kStrat_EntryCnt, 2u);
            // 条目 0：Eagle500kg (kind=3, uses=1, granted=0, finish=125s -> 剩余 25s)
            const std::uintptr_t e0 = state + off::kStrat_Entries + 0u * 0x30u;
            Put<std::uint32_t>(e0 + 0x00, 3u);
            Put<std::uint32_t>(e0 + 0x04, 1u);
            Put<std::uint8_t>(e0 + 0x0A, 0u);
            Put<std::uint64_t>(e0 + 0x10, 5'000'000ULL);
            Put<std::uint64_t>(e0 + 0x18, 125'000'000ULL);
            // 条目 1：共享补给 AmmoRack (kind=34, uses=无限, granted=1, 已就绪)
            const std::uintptr_t e1 = state + off::kStrat_Entries + 1u * 0x30u;
            Put<std::uint32_t>(e1 + 0x00, 34u);
            Put<std::uint32_t>(e1 + 0x04, 0xFFFFFFFFu);
            Put<std::uint8_t>(e1 + 0x0A, 1u);
            Put<std::uint64_t>(e1 + 0x10, 0ULL);
            Put<std::uint64_t>(e1 + 0x18, 0ULL);
        }
    }

    // 15. helldivers2.exe UnitStorage（潜兵 0..3 + Boss@35m + Heavy@15m + P3 掉落 EAT-17@12m）
    const std::uintptr_t us      = h.Alloc(0x200);
    const std::uintptr_t us_objs = h.Alloc(8u * 64u);
    const std::uintptr_t us_gens = h.Alloc(64u);
    if (!us || !us_objs || !us_gens) return false;
    g.SetExeGlobal(kExeRva_UnitStorage, us);
    Put<std::uint64_t>(us + off::kUS_Objects, us_objs);
    Put<std::uint32_t>(us + off::kUS_Count, 64u);
    Put<std::uint64_t>(us + off::kUS_Gens, us_gens);

    auto bind_unit_pos = [&](std::uint32_t uref, float x, float y, float z) -> bool {
        const std::uint32_t idx   = uref & 0x3FFFFFu;
        const std::uintptr_t obj  = h.Alloc(0x200);
        const std::uintptr_t pose = h.Alloc(0x100);
        if (!obj || !pose) return false;
        Put<std::uint8_t>(us_gens + idx, static_cast<std::uint8_t>((uref >> 22) & 0xFFu));
        Put<std::uint64_t>(us_objs + idx * 8u, obj);
        Put<std::uint32_t>(obj + 8, uref);
        Put<std::uint64_t>(obj + off::kUO_Poses, pose);
        const float p[3]{x, y, z};
        std::memcpy(reinterpret_cast<void*>(pose + off::kPose_Trans), p, sizeof(p));
        return true;
    };
    for (std::uint32_t i = 0; i < w.count; ++i) {
        const ExpectedPlayer& e = w.p[i];
        if (!bind_unit_pos(e.avatar_unit, e.pos[0], e.pos[1], e.pos[2])) return false;
    }
    if (!bind_unit_pos(enemy_boss_unit,  w.p[0].pos[0], w.p[0].pos[1] + kExpectedBossDist,    w.p[0].pos[2])) return false;
    if (!bind_unit_pos(enemy_heavy_unit, w.p[0].pos[0], w.p[0].pos[1] + kExpectedClosestDist, w.p[0].pos[2])) return false;
    if (!bind_unit_pos(p3_eat_unit,      w.p[0].pos[0] + kExpectedDropDist, w.p[0].pos[1],    w.p[0].pos[2])) return false;
    if (!bind_unit_pos(p1_pack_unit,     w.p[0].pos[0] - 8.0f, w.p[0].pos[1] + 6.0f,          w.p[0].pos[2])) return false;

    return true;
}

// ---------------------------------------------------------------------------
// 7. 半损坏 / 敌意世界（Journal 可撤销写入）
// ---------------------------------------------------------------------------
inline std::uint64_t XorShift(std::uint64_t& s) noexcept {
    s ^= s << 13; s ^= s >> 7; s ^= s << 17;
    return s;
}

inline std::uint64_t PickPoison(std::uint64_t r, std::uintptr_t valid_fallback) noexcept {
    switch (r % 7u) {
        case 0: return 0xDEAD0000ull;
        case 1: return 0xFFFFFFFFFFFFFFFFull;
        case 2: return 0ull;
        case 3: return 0x0000000000001000ull;
        case 4: return 0x00007FFFFFFFFFF8ull;
        case 5: return 0x8000000000000000ull;
        default: return valid_fallback;
    }
}

class Journal {
public:
    void Write64(std::uintptr_t addr, std::uint64_t v) { Save(addr, 8); Put<std::uint64_t>(addr, v); }
    void Write32(std::uintptr_t addr, std::uint32_t v) { Save(addr, 4); Put<std::uint32_t>(addr, v); }
    void WriteBytes(std::uintptr_t addr, const void* src, std::size_t n) {
        Save(addr, n);
        std::memcpy(reinterpret_cast<void*>(addr), src, n);
    }
    void Restore() noexcept {
        for (std::size_t i = items_.size(); i-- > 0;) {
            std::memcpy(reinterpret_cast<void*>(items_[i].addr), items_[i].old, items_[i].n);
        }
        items_.clear();
    }

private:
    struct Item { std::uintptr_t addr; std::size_t n; std::uint8_t old[64]; };
    void Save(std::uintptr_t addr, std::size_t n) {
        Item it{};
        it.addr = addr;
        it.n = n > sizeof(it.old) ? sizeof(it.old) : n;
        std::memcpy(it.old, reinterpret_cast<const void*>(addr), it.n);
        items_.push_back(it);
    }
    std::vector<Item> items_;
};

struct HostileMaps {
    std::uintptr_t huge{0};
    std::uintptr_t collide{0};
};

inline void CorruptWorld(MockGame& g, Journal& j, std::uint64_t seed, const HostileMaps& hm) noexcept {
    std::uint64_t s = (seed * 0x9E3779B97F4A7C15ull) | 1ull;
    const std::uintptr_t lo = g.heap_lo(), hi = g.heap_hi();

    auto poison_mgr = [&](std::uint32_t rva, std::initializer_list<std::uint32_t> ptr_fields,
                          std::initializer_list<std::uint32_t> map_fields,
                          std::initializer_list<std::uint32_t> count_fields) {
        const std::uintptr_t mgr = Get<std::uint64_t>(g.base() + rva);
        if (mgr < lo || mgr >= hi) return;
        for (std::uint32_t f : ptr_fields) {
            const std::uint64_t r = XorShift(s);
            if (r & 1u) j.Write64(mgr + f, PickPoison(r >> 4, Get<std::uint64_t>(mgr + f)));
        }
        for (std::uint32_t f : map_fields) {
            const std::uint64_t r = XorShift(s);
            switch (r & 7u) {
                case 0: j.WriteBytes(mgr + f, reinterpret_cast<const void*>(hm.huge), 20); break;
                case 1: j.WriteBytes(mgr + f, reinterpret_cast<const void*>(hm.collide), 20); break;
                case 2: j.Write32(mgr + f + 8, 0x40000000u); break;
                case 3: j.Write32(mgr + f + 8, 100u); break;
                case 4: j.Write64(mgr + f, PickPoison(r >> 8, 0xDEAD0000ull)); break;
                default: break;
            }
        }
        for (std::uint32_t f : count_fields) {
            const std::uint64_t r = XorShift(s);
            if (r & 1u) j.Write32(mgr + f, (r & 2u) ? 99999999u : 0xFFFFFFFFu);
        }
    };
    poison_mgr(kRva_PlayerManager, {off::kPM_Descriptors, off::kPM_Descriptors + 8, off::kPM_Descriptors + 16},
               {}, {off::kPM_Count, off::kPM_AvatarId, off::kPM_AvatarId + 0x20});
    poison_mgr(kRva_LocalUser, {}, {}, {off::kLU_SlotCount, off::kLU_SlotRows + 0x14});
    poison_mgr(kRva_EntitySystemRoot, {0xF146C8u, 0xF14758u, 0xF13F50u, 0xF144C0u},
               {off::kES_EntityMap, off::kES_NetworkMap, off::kES_UnitMap}, {});
    poison_mgr(kRva_Shield, {0x48u, 0x58u, 0xA8u}, {0x30u, 0x68u}, {});
    poison_mgr(kRva_Health, {off::kHP_Descriptors, off::kHP_Records, off::kHP_Ext}, {off::kHP_Map},
               {off::kHP_Capacity, off::kHP_Count});
    poison_mgr(kRva_Inventory, {off::kINV_Back, off::kINV_Rows, off::kINV_Counts, off::kINV_StaticCfg},
               {off::kINV_Map, off::kINV_StaticMap}, {});
    poison_mgr(kRva_Deposit, {off::kDEP_Back, off::kDEP_Rows, off::kDEP_Configs},
               {off::kDEP_Map, off::kDEP_ConfigMap}, {});
    poison_mgr(kRva_WeaponMagazine, {off::kMAG_Back, off::kMAG_Rows, off::kMAG_Other, off::kMAG_Configs},
               {off::kMAG_Map, off::kMAG_ConfigMap}, {});
    poison_mgr(kRva_WeaponHeat, {off::kHEAT_Back, off::kHEAT_TempArr, off::kHEAT_SyncArr, off::kHEAT_CfgArr},
               {off::kHEAT_Map, off::kHEAT_CfgMap}, {});
    poison_mgr(kRva_ScoreManager, {off::kSC_Records, off::kSC_Records + 0x18, off::kSC_Records + 40},
               {off::kSC_Map}, {off::kSC_Records + 8, off::kSC_Records + 48});
    poison_mgr(kRva_AvatarManager, {}, {off::kAV_Map}, {});
    poison_mgr(kRva_StratagemRoot, {}, {},
               {off::kStrat_HolderCnt, off::kStrat_StateOff + off::kStrat_EntryCnt});
    poison_mgr(kRva_CameraManager, {}, {}, {off::kCam_PoseRows, off::kCam_PoseRows + 16});

    {
        const std::uintptr_t us = Get<std::uint64_t>(g.exe_base() + kExeRva_UnitStorage);
        if (us >= lo && us < hi) {
            const std::uint64_t r = XorShift(s);
            if (r & 1u) j.Write64(us + off::kUS_Objects, PickPoison(r >> 3, Get<std::uint64_t>(us + off::kUS_Objects)));
            if (r & 2u) j.Write32(us + off::kUS_Count, 0x7FFFFFFFu);
            if (r & 4u) j.Write64(us + off::kUS_Gens, PickPoison(r >> 7, Get<std::uint64_t>(us + off::kUS_Gens)));
        }
        const std::uint64_t r2 = XorShift(s);
        if ((r2 & 7u) == 0) j.Write64(g.exe_base() + kExeRva_UnitStorage, PickPoison(r2 >> 3, us));
    }

    const std::uint32_t globals[] = {
        kRva_GameWorldMaster, kRva_CameraManager, kRva_LocalUser, kRva_EntitySystemRoot,
        kRva_PlayerManager, kRva_Health, kRva_Inventory, kRva_Deposit, kRva_WeaponRounds,
        kRva_WeaponMagazine, kRva_WeaponHeat, kRva_Shield, kRva_ScoreManager, kRva_AvatarManager,
        kRva_GameMainContext, kRva_StratagemRoot, kRva_StratagemClock, kRva_GameModeManager,
        kRva_MissionManager, kRva_LobbyRoster, kRva_UiScreenManager, kRva_StatModHost, kRva_LocalUnit,
        kRva_ShipMaster, kRva_Recharge, kRva_ShieldCtrl, kRva_Displacement, kRva_Equipment, kRva_WeaponWielder};
    for (std::uint32_t rva : globals) {
        const std::uint64_t r = XorShift(s);
        if ((r & 3u) == 0) {
            const std::uintptr_t cur = Get<std::uint64_t>(g.base() + rva);
            j.Write64(g.base() + rva, PickPoison(r >> 8, cur));
        }
    }
}

} // namespace mockw

// ============================================================================
// 8. 测试框架：断言计数 + 5s 看门狗
// ============================================================================
namespace {

int g_failures = 0;
int g_checks   = 0;

#define IF_CHECK(cond, ...)                                                            \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!(cond)) {                                                                 \
            ++g_failures;                                                              \
            std::printf("  [失败] %s:%d  %s  -> ", __FILE__, __LINE__, #cond);         \
            std::printf(__VA_ARGS__);                                                  \
            std::printf("\n");                                                         \
        }                                                                              \
    } while (0)

std::atomic<std::uint64_t> g_progress{0};
std::atomic<bool>          g_watchdog_stop{false};
std::atomic<const char*>   g_stage{"初始化"};

DWORD WINAPI WatchdogThread(LPVOID) {
    std::uint64_t last = g_progress.load();
    DWORD stalled_ms = 0;
    while (!g_watchdog_stop.load()) {
        ::Sleep(100);
        const std::uint64_t cur = g_progress.load();
        if (cur != last) {
            last = cur;
            stalled_ms = 0;
        } else {
            stalled_ms += 100;
            if (stalled_ms >= 5000) {
                std::printf("\n[看门狗] 阶段「%s」连续 5 秒无进度（第 %llu 次调用），判定死循环/无界探测！\n",
                            g_stage.load(), static_cast<unsigned long long>(cur));
                std::fflush(stdout);
                ::ExitProcess(3);
            }
        }
    }
    return 0;
}

LONG WINAPI CrashFilter(EXCEPTION_POINTERS* ep) {
    std::printf("\n[崩溃] 阶段「%s」第 %llu 次调用触发未处理异常 0x%08lX @ %p\n", g_stage.load(),
                static_cast<unsigned long long>(g_progress.load()),
                ep->ExceptionRecord->ExceptionCode, ep->ExceptionRecord->ExceptionAddress);
    std::fflush(stdout);
    ::ExitProcess(4);
}

double NowMs() {
    LARGE_INTEGER f{}, c{};
    ::QueryPerformanceFrequency(&f);
    ::QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart);
}

bool FiniteWeapon(const icefeather::WeaponSlotSnapshot& w) {
    return std::isfinite(w.heat_ratio) && w.heat_ratio >= 0.0f && w.heat_ratio <= 1.0f &&
           w.name_zh[sizeof(w.name_zh) - 1] == '\0';
}

bool FiniteBackpack(const icefeather::BackpackSnapshot& b) {
    return std::isfinite(b.ratio) && std::isfinite(b.cooldown_ratio) &&
           b.name_zh[sizeof(b.name_zh) - 1] == '\0';
}

bool FiniteSnapshotInvariants(const icefeather::WorldHudFrameSnapshot& snap) {
    if (snap.squad_count < 0 || snap.squad_count > 4) return false;
    if (snap.threat_count < 0 || snap.threat_count > static_cast<int>(icefeather::kMaxProximityThreats)) return false;
    if (snap.empty_weapon_count < 0 || snap.empty_weapon_count > static_cast<int>(icefeather::kMaxEmptySupportWeapons)) return false;
    if (snap.nearby_alive_enemy_count < 0 || snap.nearby_alive_enemy_count > 100000) return false;
    if (snap.enemy_breakdown_count < 0 || snap.enemy_breakdown_count > static_cast<int>(icefeather::kMaxEnemyBreakdownRows)) return false;
    if (snap.qscan_count < 0 || snap.qscan_count > static_cast<int>(icefeather::kMaxQScanTargets)) return false;
    if (!std::isfinite(snap.closest_threat_m) || !std::isfinite(snap.mvp_show_remaining_sec)) return false;
    if (snap.view_proj_valid) {
        for (float v : snap.view_proj) {
            if (!std::isfinite(v)) return false;
        }
    }
    int valid_members = 0;
    for (const auto& m : snap.squad) {
        if (!std::isfinite(m.hp) || !std::isfinite(m.hp_max) || m.hp_max <= 0.0f ||
            !std::isfinite(m.shield) || !std::isfinite(m.shield_max) || !std::isfinite(m.stamina_ratio) ||
            !std::isfinite(m.world_pos[0]) || !std::isfinite(m.world_pos[1]) || !std::isfinite(m.world_pos[2]) ||
            m.stims < -1 || m.stims > 99 || m.grenades < -1 || m.grenades > 99 ||
            m.slot_index < 0 || m.slot_index > 3 || m.name_utf8[sizeof(m.name_utf8) - 1] != '\0') {
            return false;
        }
        if (!FiniteWeapon(m.primary) || !FiniteWeapon(m.secondary) || !FiniteWeapon(m.support) || !FiniteBackpack(m.backpack)) {
            return false;
        }
        for (const auto& st : m.stratagems) {
            if (!std::isfinite(st.cooldown_remaining) || !std::isfinite(st.cooldown_total) ||
                !std::isfinite(st.arrival_sec) ||
                st.name_zh[sizeof(st.name_zh) - 1] != '\0') {
                return false;
            }
        }
        if (m.valid) ++valid_members;
    }
    for (int i = 0; i < snap.threat_count; ++i) {
        const auto& t = snap.threats[i];
        if (!std::isfinite(t.distance_m) || !std::isfinite(t.hp) || !std::isfinite(t.hp_max) ||
            t.name_zh[sizeof(t.name_zh) - 1] != '\0') {
            return false;
        }
    }
        for (int i = 0; i < snap.empty_weapon_count; ++i) {
        const auto& e = snap.empty_weapons[i];
        if (!std::isfinite(e.distance_m) || e.name_zh[sizeof(e.name_zh) - 1] != '\0') {
            return false;
        }
    }
    for (int i = 0; i < snap.enemy_breakdown_count; ++i) {
        const auto& r = snap.enemy_breakdown[i];
        if (!r.valid || r.total_kills < 0 || !std::isfinite(r.first_seen_mission_sec) ||
            r.name_zh[sizeof(r.name_zh) - 1] != '\0' || r.name_en[sizeof(r.name_en) - 1] != '\0') {
            return false;
        }
    }
    for (int i = 0; i < snap.qscan_count; ++i) {
        const auto& q = snap.qscan_targets[i];
        if (!std::isfinite(q.distance_m) || !std::isfinite(q.hp) || !std::isfinite(q.hp_max) ||
            q.name_zh[sizeof(q.name_zh) - 1] != '\0' || q.name_en[sizeof(q.name_en) - 1] != '\0') {
            return false;
        }
    }
    return valid_members == snap.squad_count;
}

struct AllPipeline {
    icefeather::Settings               cfg{};
#if IF_TEST_HAS_ENEMIES
    icefeather::WorldEnemiesReader     enemies{};
#endif
#if IF_TEST_HAS_TACTICAL
    icefeather::TacticalActionsManager tactical{};
#endif

    AllPipeline() noexcept {
        cfg.empty.show_teammate_empty = true;
#if IF_TEST_HAS_TACTICAL
        icefeather::TacticalActionsManager::SetAudioMutedForTesting(true);
#endif
    }

    void ResetAll() noexcept {
#if IF_TEST_HAS_SQUAD
        if constexpr (requires { icefeather::SquadReader::ResetTransientCache(); }) {
            icefeather::SquadReader::ResetTransientCache();
        }
#endif
#if IF_TEST_HAS_EQUIP
        if constexpr (requires { icefeather::EquipmentReader::ResetCache(); }) {
            icefeather::EquipmentReader::ResetCache();
        }
#endif
#if IF_TEST_HAS_ENEMIES
        enemies.Reset();
#endif
#if IF_TEST_HAS_TACTICAL
        tactical.Reset();
#endif
    }

    icefeather::WorldHudFrameSnapshot Step(float dt = 1.0f / 60.0f) noexcept {
        icefeather::WorldHudFrameSnapshot snap{};
#if IF_TEST_HAS_SQUAD
        icefeather::SquadReader::ReadSquadSnapshot(snap, false);
#endif
#if IF_TEST_HAS_EQUIP
        icefeather::EquipmentReader::ReadSquadEquipment(snap, true);
#endif
#if IF_TEST_HAS_ENEMIES
        enemies.ReadFrame(snap, cfg, dt, 1920.0f, 1080.0f, true);
#endif
#if IF_TEST_HAS_TACTICAL
        tactical.Tick(snap, cfg, dt);
#endif
        return snap;
    }
};

// ----------------------------------------------------------------------------
// 用例 A：全零基址 / 版本锁未通过
// ----------------------------------------------------------------------------
void CaseA_ZeroBase(AllPipeline& pipe) {
    std::printf("\n[用例 A] 全零基址 / 版本锁未通过 —— 四个模块全部接口安全返回默认值\n");
    g_stage.store("A-零基址");
    pipe.ResetAll();
    icefeather::SetMockGameDllBaseForTesting(0, false);
#if IF_TEST_HAS_SQUAD
    icefeather::SquadReader::SetMockExeBaseForTesting(0);
#endif
#if IF_TEST_HAS_ENEMIES
    icefeather::WorldEnemiesReader::SetMockExeBaseForTesting(0);
#endif

    for (int i = 0; i < 1000; ++i) {
        const auto snap = pipe.Step();
        g_progress.fetch_add(1);
        if (i == 0) {
            IF_CHECK(snap.phase == icefeather::GamePhase::Unknown, "phase=%d", static_cast<int>(snap.phase));
            IF_CHECK(snap.squad_count == 0, "squad_count=%d", snap.squad_count);
            IF_CHECK(snap.threat_count == 0, "threat_count=%d", snap.threat_count);
            IF_CHECK(snap.empty_weapon_count == 0, "empty_weapon_count=%d", snap.empty_weapon_count);
            IF_CHECK(!snap.view_proj_valid, "零基址下 view_proj_valid 必须为 false");
            IF_CHECK(FiniteSnapshotInvariants(snap), "零基址快照不变量破坏");
        }
    }

    mockw::Arena fake(0x1000);
    mockw::Put<std::uint16_t>(fake.base(), 0x5A4D);
    mockw::Put<std::int32_t>(fake.base() + 0x3C, 0x80);
    mockw::Put<std::uint32_t>(fake.base() + 0x80, 0x00004550);
    mockw::Put<std::uint16_t>(fake.base() + 0x84, 0x8664);
    mockw::Put<std::uint32_t>(fake.base() + 0x88, 0x6AD7C05Du); // 旧版 Build 26088801 时间戳
    IF_CHECK(!icefeather::VerifyGameDllBuildAtBase(fake.base()), "旧版 26088801 时间戳未被版本锁拒绝");
    IF_CHECK(icefeather::GetGameDllBase() == 0, "版本锁拒绝后基址未清零");
    {
        const auto snap = pipe.Step();
        IF_CHECK(snap.squad_count == 0 && snap.phase == icefeather::GamePhase::Unknown, "旧版映像下仍读出数据");
    }
    std::printf("  完成：四模块零基址 1000 次 + 旧版时间戳拒绝校验\n");
}

// ----------------------------------------------------------------------------
// 用例 C：合法 SOA 模拟世界四模块全字段断言
// ----------------------------------------------------------------------------
void CaseC_ValidWorld(AllPipeline& pipe, mockw::MockGame& g, const mockw::ExpectedWorld& w) {
    std::printf("\n[用例 C] 合法 4 人小队 + C4/补给背包 + 激光同步行 + 空仓挂机 + 重型敌人 + 计分 + 战备 + 地面空重武\n");
    g_stage.store("C-合法世界");
    pipe.ResetAll();
    icefeather::SetMockGameDllBaseForTesting(g.base(), true);
#if IF_TEST_HAS_SQUAD
    icefeather::SquadReader::SetMockExeBaseForTesting(g.exe_base());
#endif
#if IF_TEST_HAS_ENEMIES
    icefeather::WorldEnemiesReader::SetMockExeBaseForTesting(g.exe_base());
#endif

    // 第 1 帧：P3 身上装备着空弹 EAT-17（TacticalActions 记录进追踪表）
    const auto snap = pipe.Step();
    g_progress.fetch_add(1);

    IF_CHECK(FiniteSnapshotInvariants(snap), "合法快照不变量破坏");
    IF_CHECK(snap.phase == icefeather::GamePhase::InMission, "phase=%d", static_cast<int>(snap.phase));
    IF_CHECK(snap.squad_count == 4, "squad_count=%d", snap.squad_count);

    // 1) SquadReader 逐成员断言
    for (std::uint32_t i = 0; i < 4; ++i) {
        const mockw::ExpectedPlayer& e          = w.p[i];
        const icefeather::SquadMemberSnapshot& m = snap.squad[e.slot];
        IF_CHECK(m.valid && m.slot_index == static_cast<std::int32_t>(e.slot), "玩家%u 槽位无效", i);
        IF_CHECK(m.is_local == (i == 0), "玩家%u is_local=%d", i, static_cast<int>(m.is_local));
        IF_CHECK(std::strcmp(m.name_utf8, e.name) == 0, "玩家%u 昵称='%s' 期望='%s'", i, m.name_utf8, e.name);
        IF_CHECK(static_cast<std::int32_t>(m.hp) == (e.hp < 0 ? 0 : e.hp), "玩家%u hp=%.1f", i, m.hp);
        IF_CHECK(static_cast<std::int32_t>(m.hp_max) == e.max_hp, "玩家%u hp_max=%.1f", i, m.hp_max);
        IF_CHECK(m.is_alive == (e.life < 2 && e.hp > 0), "玩家%u is_alive=%d", i, static_cast<int>(m.is_alive));
        IF_CHECK(m.stims == static_cast<std::int32_t>(e.stims) && m.stims_max == mockw::kExpectedBaseStims,
                 "玩家%u 针=%d/%d", i, m.stims, m.stims_max);
        IF_CHECK(m.grenades == static_cast<std::int32_t>(e.grenades) && m.grenades_max == mockw::kExpectedBaseGrenades,
                 "玩家%u 雷=%d/%d", i, m.grenades, m.grenades_max);
        if (i == 3) {
            IF_CHECK(std::fabs(m.shield - mockw::kExpectedShieldCur) < 1e-3f &&
                         std::fabs(m.shield_max - mockw::kExpectedShieldMax) < 1e-3f,
                     "玩家3 护盾=%.2f/%.2f", m.shield, m.shield_max);
        }
    }

#if IF_TEST_HAS_EQUIP
    // 2) EquipmentReader 断言：C4 联动、补给包、空仓挂机 chamber_empty=1 -> chambered_round=0、WeaponHeat +0x58 同步行
    {
        const auto& m0 = snap.squad[w.p[0].slot];
        IF_CHECK(m0.primary.valid && m0.primary.rounds_in_mag == 30 && m0.primary.chambered_round == 1 &&
                     m0.primary.mag_capacity == 45 && m0.primary.spare_mags == 5,
                 "P0 主武器=%d(+%d)/%d 备弹=%d", m0.primary.rounds_in_mag, m0.primary.chambered_round,
                 m0.primary.mag_capacity, m0.primary.spare_mags);
        IF_CHECK(m0.backpack.valid && m0.backpack.kind == icefeather::BackpackKind::C4Pack &&
                     m0.backpack.charges_current == 3 && m0.backpack.charges_max == 6,
                 "P0 C4背包=%d/%d kind=%d", m0.backpack.charges_current, m0.backpack.charges_max,
                 static_cast<int>(m0.backpack.kind));
        IF_CHECK(m0.support.valid && m0.support.item_hash == mockw::kTypeC4Detonator &&
                     m0.support.rounds_in_mag == 3 && m0.support.mag_capacity == 6,
                 "P0 C4引爆器联动=%d/%d", m0.support.rounds_in_mag, m0.support.mag_capacity);

        const auto& m1 = snap.squad[w.p[1].slot];
        IF_CHECK(m1.backpack.valid && m1.backpack.kind == icefeather::BackpackKind::SupplyPack &&
                     m1.backpack.charges_current == 4 && m1.backpack.charges_max == 4,
                 "P1 补给包=%d/%d", m1.backpack.charges_current, m1.backpack.charges_max);
        IF_CHECK(m1.secondary.valid && m1.secondary.is_heat_weapon &&
                     std::fabs(m1.secondary.heat_ratio - mockw::kExpectedHeatRatio) < 1e-3f &&
                     m1.secondary.heatsinks_left == mockw::kExpectedHeatSinks,
                 "P1 副武器激光热量(+0x58同步行)=%.2f 冰盒=%d（期望 %.2f, %d）",
                 m1.secondary.heat_ratio, m1.secondary.heatsinks_left,
                 mockw::kExpectedHeatRatio, mockw::kExpectedHeatSinks);

        const auto& m2 = snap.squad[w.p[2].slot];
        IF_CHECK(m2.primary.valid && m2.primary.rounds_in_mag == 0 && m2.primary.spare_mags == 0 &&
                     m2.primary.chambered_round == 0,
                 "P2 空仓挂机(chamber_empty=1) 弹药=%d(+%d) 备弹=%d（chambered_round 必须为 0！）",
                 m2.primary.rounds_in_mag, m2.primary.chambered_round, m2.primary.spare_mags);
    }
#endif

#if IF_TEST_HAS_ENEMIES
    // 3) WorldEnemiesReader 断言：相机矩阵、重型/Boss 距离排序、ScoreManager + ScoreDealer 统计
    {
        IF_CHECK(snap.view_proj_valid, "合法正交相机位姿下 view_proj_valid 必须为 true");
        IF_CHECK(snap.threat_count == 2, "threat_count=%d 期望 2", snap.threat_count);
        if (snap.threat_count == 2) {
            IF_CHECK(std::fabs(snap.closest_threat_m - mockw::kExpectedClosestDist) < 1e-2f,
                     "closest_threat_m=%.2f 期望 %.2f", snap.closest_threat_m, mockw::kExpectedClosestDist);
            IF_CHECK(snap.threats[0].tier == icefeather::ThreatTier_Heavy &&
                         std::fabs(snap.threats[0].distance_m - mockw::kExpectedClosestDist) < 1e-2f,
                     "threats[0] tier=%u dist=%.2f", snap.threats[0].tier, snap.threats[0].distance_m);
            IF_CHECK(snap.threats[1].tier == icefeather::ThreatTier_Apex &&
                         std::fabs(snap.threats[1].distance_m - mockw::kExpectedBossDist) < 1e-2f &&
                         snap.threats[1].on_screen,
                     "threats[1] tier=%u dist=%.2f on_screen=%d",
                     snap.threats[1].tier, snap.threats[1].distance_m, static_cast<int>(snap.threats[1].on_screen));
        }
        for (std::uint32_t i = 0; i < 4; ++i) {
            const auto& e  = w.p[i];
            const auto& ks = snap.kill_stats[e.slot];
            const int exp_kills = static_cast<int>(e.kills) + ((i == 0) ? mockw::kExpectedDealerBonus0 : 0);
            IF_CHECK(ks.valid && ks.total_kills == exp_kills && ks.deaths == static_cast<int>(e.deaths) &&
                         ks.friendly_kills == static_cast<int>(e.team_kills),
                     "玩家%u(槽%u) 击杀=%d(期望%d) 死亡=%d 友伤=%d", i, e.slot, ks.total_kills, exp_kills,
                     ks.deaths, ks.friendly_kills);
        }
        // 玩家 3 总击杀 141 最高（P0=125, P1=127, P2=134, P3=141），槽位为 (3+1)%4 = 0
        IF_CHECK(snap.mvp_slot_index == static_cast<std::int32_t>(w.p[3].slot),
                 "mvp_slot_index=%d 期望 %u", snap.mvp_slot_index, w.p[3].slot);
        IF_CHECK(snap.kill_mvp_slot == static_cast<std::int32_t>(w.p[3].slot),
                 "kill_mvp_slot=%d 期望 %u", snap.kill_mvp_slot, w.p[3].slot);

        // 飞鹰安全半径 (75m) 内有 Boss(35m) + Heavy(15m) 共 2 只存活敌人
        IF_CHECK(snap.nearby_alive_enemy_count == 2,
                 "nearby_alive_enemy_count=%d 期望 2", snap.nearby_alive_enemy_count);

        // 新遭遇敌种在首见 <= 10s 内自动预显于 enemy_breakdown（2 行，on_map=true）
        IF_CHECK(snap.enemy_breakdown_count == 2 && snap.enemy_breakdown[0].on_map && snap.enemy_breakdown[1].on_map,
                 "首帧在场敌种明细行数=%d（期望 2 且 on_map=true）", snap.enemy_breakdown_count);

        // 测试 01 声音模块 35 种独立开关过滤：将 Boss 哈希设为第 0 项吐酸泰坦 (0x9E2E17F2CCCCAFDD)，关闭 enemy_enabled[0] 后威胁数降为 1
        if (g.boss_desc_addr != 0) {
            mockw::Journal wl_j;
            wl_j.Write64(g.boss_desc_addr, icefeather::kProximityEnemyHashes[0]);
            pipe.cfg.proximity.enemy_enabled[0] = false;
            const auto snap_filtered = pipe.Step();
            pipe.cfg.proximity.enemy_enabled[0] = true;
            wl_j.Restore();
            (void)pipe.Step(); // 还原描述符哈希后同步一帧存活基线
            IF_CHECK(snap_filtered.threat_count == 1,
                     "关闭吐酸泰坦开关后 threat_count=%d（期望 1）", snap_filtered.threat_count);
        }

        // 模拟吐酸泰坦死亡跃迁 + P0 官方击杀 +1：验证重甲击杀、多列 enemy_breakdown 归属与双 MVP 独立评选
        if (g.boss_hp_rec_addr != 0 && g.p0_dealer_bonus_addr != 0) {
            mockw::Journal kill_j;
            kill_j.Write32(g.boss_hp_rec_addr + mockw::off::kHP_Amount, 0u);
            kill_j.Write32(g.boss_hp_rec_addr + mockw::off::kHP_Life, 2u);
            kill_j.Write32(g.p0_dealer_bonus_addr, static_cast<std::uint32_t>(mockw::kExpectedDealerBonus0 + 1));
            auto snap_kill = pipe.Step();
            // 触发一次结算阶段以立即重算双 MVP（P3 总击杀最高=141，P0 重甲击杀最高=1）
            snap_kill.phase = icefeather::GamePhase::PostMissionMvp;
            pipe.enemies.ReadFrame(snap_kill, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            kill_j.Restore();

            const std::uint32_t slot0 = w.p[0].slot;
            IF_CHECK(snap_kill.kill_stats[slot0].heavy_kills == 1,
                     "P0 击杀吐酸泰坦后 heavy_kills=%d（期望 1）", snap_kill.kill_stats[slot0].heavy_kills);
            IF_CHECK(snap_kill.enemy_breakdown_count >= 1 &&
                         snap_kill.enemy_breakdown[0].total_kills == 1 &&
                         snap_kill.enemy_breakdown[0].slot_kills[slot0] == 1 &&
                         snap_kill.enemy_breakdown[0].is_heavy,
                     "enemy_breakdown[0] total=%d slot0=%d heavy=%d",
                     snap_kill.enemy_breakdown[0].total_kills,
                     snap_kill.enemy_breakdown[0].slot_kills[slot0],
                     static_cast<int>(snap_kill.enemy_breakdown[0].is_heavy));
            IF_CHECK(snap_kill.kill_mvp_slot == static_cast<std::int32_t>(w.p[3].slot) &&
                         snap_kill.heavy_mvp_slot == static_cast<std::int32_t>(slot0),
                     "双 MVP 评选：kill_mvp=%d(期望%u) heavy_mvp=%d(期望%u)",
                     snap_kill.kill_mvp_slot, w.p[3].slot, snap_kill.heavy_mvp_slot, slot0);
        }
    }
#endif

#if IF_TEST_HAS_TACTICAL
    // 4) TacticalActionsManager 断言：战备冷却提取 + 第 2 帧脱手空弹 EAT-17 地面检测
    {
        const auto& m0 = snap.squad[w.p[0].slot];
        IF_CHECK(m0.stratagems[0].valid && m0.stratagems[0].is_eagle && !m0.stratagems[0].is_ready &&
                     m0.stratagems[0].charges_left == 1 &&
                     std::fabs(m0.stratagems[0].cooldown_remaining - mockw::kExpectedEagleRemSec) < 0.2f,
                 "P0 战备0 valid=%d eagle=%d ready=%d charges=%d cd=%.2f",
                 static_cast<int>(m0.stratagems[0].valid), static_cast<int>(m0.stratagems[0].is_eagle),
                 static_cast<int>(m0.stratagems[0].is_ready), m0.stratagems[0].charges_left,
                 m0.stratagems[0].cooldown_remaining);

        // 模拟第 2 帧：P3 将空弹 EAT-17 丢弃到地面（support 槽清空为 0），并在运行后恢复原值
        mockw::Journal drop_j;
        drop_j.Write32(g.p3_inv_row_addr + 8u, 0u);
        const auto snap2 = pipe.Step();
        drop_j.Restore();

        IF_CHECK(snap2.empty_weapon_count == 1,
                 "丢弃空弹 EAT-17 后 empty_weapon_count=%d（期望 1）", snap2.empty_weapon_count);
        if (snap2.empty_weapon_count == 1) {
            IF_CHECK(snap2.empty_weapons[0].item_hash == mockw::kTypeEat17 &&
                         std::fabs(snap2.empty_weapons[0].distance_m - mockw::kExpectedDropDist) < 1e-2f,
                     "地面空弹重武 hash=0x%llX dist=%.2f",
                     static_cast<unsigned long long>(snap2.empty_weapons[0].item_hash),
                     snap2.empty_weapons[0].distance_m);
        }
    }
#endif

    std::printf("  四模块合法世界核验完毕：小队=4 | C4=3/6 | 激光热=60%% | 威胁=%d(最近%.1fm) | P0击杀=%d | 战备CD=%.1fs\n",
                snap.threat_count, snap.closest_threat_m,
                snap.kill_stats[w.p[0].slot].total_kills,
                snap.squad[w.p[0].slot].stratagems[0].cooldown_remaining);
}

// ----------------------------------------------------------------------------
// 用例 D：FactionComponent 4B 步长、真实 VFOV + w>0.05 近裁剪、单一 MVP 计时、
//         异步音频启停 / 零卡键台账 / 地面空弹去重专项核验
// ----------------------------------------------------------------------------
void CaseD_EnemiesAndTacticalHardening(AllPipeline& pipe, mockw::MockGame& g, const mockw::ExpectedWorld& w) {
    std::printf("\n[用例 D] FactionComponent 4B / VFOV近裁剪 / 单一MVP计时 / 异步音频与空弹去重核验\n");
    g_stage.store("D-敌情战术加固");
    pipe.ResetAll();
    icefeather::SetMockGameDllBaseForTesting(g.base(), true);
#if IF_TEST_HAS_SQUAD
    icefeather::SquadReader::SetMockExeBaseForTesting(g.exe_base());
#endif
#if IF_TEST_HAS_ENEMIES
    icefeather::WorldEnemiesReader::SetMockExeBaseForTesting(g.exe_base());
#endif

    mockw::Arena& h = g.heap();

#if IF_TEST_HAS_ENEMIES
    // D1: FactionComponent (0x02CE1E78) b26568081 真实 4B uint32_t[] 步长验证
    //     （验证 fac==1 超级地球友方严格排除，fac==2 / 4 / 8 敌方阵营均正常放行并计入探测/击杀）
    {
        constexpr std::uint32_t kRvaFaction    = 0x02CE1E78u;
        constexpr std::uint32_t kEnemyBossEnt  = 0x00090001u;
        constexpr std::uint32_t kEnemyHeavyEnt = 0x00090002u;

        const std::uintptr_t fac_mgr  = h.Alloc(0x13000u, 4096);
        const std::uintptr_t fac_rows = h.Alloc(16u * 4u, 16);
        if (fac_mgr && fac_rows) {
            mockw::BuildHashMap(h, fac_mgr + 73808u /* +0x12050 */,
                                {{kEnemyBossEnt, 0u}, {kEnemyHeavyEnt, 1u}}, 64);
            mockw::Put<std::uint64_t>(fac_mgr + 73848u /* +0x12078 */, fac_rows);

            // 真实 4B uint32_t[] 步长：dense 0 = fac 2 (虫族), dense 1 = fac 1 (超级地球友方)
            mockw::Put<std::uint32_t>(fac_rows + 0u * 4u, 2u);
            mockw::Put<std::uint32_t>(fac_rows + 1u * 4u, 1u);

            mockw::Journal fac_j;
            fac_j.Write64(g.base() + kRvaFaction, fac_mgr);
            const auto snap_one_friendly = pipe.Step();
            IF_CHECK(snap_one_friendly.threat_count == 1 && snap_one_friendly.nearby_alive_enemy_count == 1,
                     "FactionComponent 4B 步长排除友方(fac=1)失败: threat=%d nearby=%d (期望 1/1)",
                     snap_one_friendly.threat_count, snap_one_friendly.nearby_alive_enemy_count);
            IF_CHECK(pipe.enemies.GetDiagnostics().faction_view_ok,
                     "FactionComponent 4B 视图有效标志 faction_view_ok 必须为 true");

            // 将 dense 1 改为机器人敌军 fac=4，验证双敌军均被放行
            mockw::Put<std::uint32_t>(fac_rows + 1u * 4u, 4u);
            pipe.enemies.Reset();
            const auto snap_fac4 = pipe.Step();
            IF_CHECK(snap_fac4.threat_count == 2 && snap_fac4.nearby_alive_enemy_count == 2,
                     "FactionComponent 4B 步长放行敌军(fac=2/4)失败: threat=%d nearby=%d (期望 2/2)",
                     snap_fac4.threat_count, snap_fac4.nearby_alive_enemy_count);

            // 将 dense 1 改为光能族敌军 fac=8，并模拟 dense 0 (fac=2) 击杀，验证探测与击杀均正常放行
            mockw::Put<std::uint32_t>(fac_rows + 1u * 4u, 8u);
            pipe.enemies.Reset();
            const auto snap_fac8 = pipe.Step();
            IF_CHECK(snap_fac8.threat_count == 2 && snap_fac8.nearby_alive_enemy_count == 2,
                     "FactionComponent 4B 步长放行敌军(fac=2/8)失败: threat=%d nearby=%d (期望 2/2)",
                     snap_fac8.threat_count, snap_fac8.nearby_alive_enemy_count);

            if (g.boss_hp_rec_addr != 0u && g.p0_dealer_bonus_addr != 0u) {
                const std::int32_t prev_bonus = mockw::Get<std::int32_t>(g.p0_dealer_bonus_addr);
                fac_j.Write32(g.boss_hp_rec_addr + mockw::off::kHP_Amount, 0u);
                fac_j.Write32(g.boss_hp_rec_addr + mockw::off::kHP_Life, 2u);
                fac_j.Write32(g.p0_dealer_bonus_addr, static_cast<std::uint32_t>(prev_bonus + 1));
                const auto snap_killed = pipe.Step();
                bool found_boss_kill = false;
                for (int r = 0; r < snap_killed.enemy_breakdown_count; ++r) {
                    if (snap_killed.enemy_breakdown[r].valid && snap_killed.enemy_breakdown[r].total_kills >= 1) {
                        found_boss_kill = true;
                        break;
                    }
                }
                IF_CHECK(found_boss_kill,
                         "FactionComponent 4B 放行敌军(fac=2)死亡后应正常计入 enemy_breakdown");
            }

            fac_j.Restore();
        }
    }

    // D2: *(CameraManager+0x00)+0x34 真实 VFOV 与 w > 0.05f 近裁剪防爆点
    {
        const std::uintptr_t cam = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_CameraManager);
        const std::uintptr_t cam_obj = h.Alloc(0x100, 16);
        if (cam && cam_obj) {
            mockw::Put<float>(cam_obj + 0x28u, 0.12f);
            mockw::Put<float>(cam_obj + 0x34u, 1.20f); // 真实 VFOV (rad)

            mockw::Journal cam_j;
            cam_j.Write64(cam + 0x00u, cam_obj);
            const auto snap_cam = pipe.Step();
            cam_j.Restore();

            const float expected_sy = 1.0f / std::tan(0.60f);
            IF_CHECK(snap_cam.view_proj_valid && std::fabs(snap_cam.view_proj[9] - expected_sy) < 1e-3f,
                     "CameraManager+0x00->+0x34 VFOV 未生效: view_proj[9]=%.4f 期望=%.4f",
                     snap_cam.view_proj[9], expected_sy);

            // 基于相机自身位姿测试近裁剪 w <= 0.05f、正前 w > 0.05f 与极端偏角防 NaN/飞线
            const float cx = snap_cam.camera_pos[0];
            const float cy = snap_cam.camera_pos[1];
            const float cz = snap_cam.camera_pos[2];
            float sx = 0.0f, sy = 0.0f;
            bool  on_scr = false;

            const float p_behind[3] = {cx, cy - 2.0f, cz};
            const float p_tooclose[3] = {cx, cy + 0.049f, cz};
            const float p_front[3] = {cx, cy + 0.06f, cz};
            const float p_extreme[3] = {cx + 500.0f, cy + 0.06f, cz};

            IF_CHECK(!icefeather::WorldEnemiesReader::ProjectWorldToScreen(
                         snap_cam.view_proj, p_behind, 1920.0f, 1080.0f, sx, sy, on_scr),
                     "相机背后目标必须被近裁剪剔除");
            IF_CHECK(!icefeather::WorldEnemiesReader::ProjectWorldToScreen(
                         snap_cam.view_proj, p_tooclose, 1920.0f, 1080.0f, sx, sy, on_scr),
                     "w<=0.05f 极近目标必须被近裁剪剔除");
            IF_CHECK(icefeather::WorldEnemiesReader::ProjectWorldToScreen(
                         snap_cam.view_proj, p_front, 1920.0f, 1080.0f, sx, sy, on_scr) && on_scr,
                     "w>0.05f 正前目标必须投影成功且在屏内");
            const bool ext_ok = icefeather::WorldEnemiesReader::ProjectWorldToScreen(
                snap_cam.view_proj, p_extreme, 1920.0f, 1080.0f, sx, sy, on_scr);
            IF_CHECK(ext_ok && !on_scr && std::isfinite(sx) && std::isfinite(sy) &&
                         std::fabs(sx) <= 1920.0f * 5.0f && std::fabs(sy) <= 1080.0f * 5.0f,
                     "极近大偏角目标投影必须有限防飞线: ok=%d on_scr=%d sx=%.1f sy=%.1f",
                     static_cast<int>(ext_ok), static_cast<int>(on_scr), sx, sy);
        }
    }

    // D3: 单一 mvp_show_remaining_sec 倒计时真相源验证（10.0s -> 10x0.2s=8.0s -> ShipBridge 归零）
    {
        icefeather::WorldEnemiesReader mvp_reader;
        icefeather::WorldEnemiesReader::SetMockExeBaseForTesting(g.exe_base());
        icefeather::WorldHudFrameSnapshot mvp_snap = pipe.Step();
        mvp_snap.phase = icefeather::GamePhase::InMission;
        mvp_reader.ReadFrame(mvp_snap, pipe.cfg, 0.1f, 1920.0f, 1080.0f, false);

        mvp_snap.phase = icefeather::GamePhase::PostMissionMvp;
        mvp_reader.ReadFrame(mvp_snap, pipe.cfg, 0.1f, 1920.0f, 1080.0f, false);
        IF_CHECK(std::fabs(mvp_snap.mvp_show_remaining_sec - 10.0f) < 1e-3f,
                 "切入 PostMissionMvp 首帧 mvp_show_remaining_sec=%.3f (期望 10.0)",
                 mvp_snap.mvp_show_remaining_sec);

        for (int i = 0; i < 10; ++i) {
            mvp_reader.ReadFrame(mvp_snap, pipe.cfg, 0.2f, 1920.0f, 1080.0f, false);
        }
        IF_CHECK(std::fabs(mvp_snap.mvp_show_remaining_sec - 8.0f) < 1e-3f,
                 "连跑 10 帧 dt=0.2s 后 mvp_show_remaining_sec=%.3f (期望 8.0，杜绝双重扣减)",
                 mvp_snap.mvp_show_remaining_sec);

        mvp_snap.phase = icefeather::GamePhase::ShipBridge;
        for (int i = 0; i < 40; ++i) {
            mvp_reader.ReadFrame(mvp_snap, pipe.cfg, 0.2f, 1920.0f, 1080.0f, false);
        }
        IF_CHECK(mvp_snap.mvp_show_remaining_sec == 0.0f,
                 "ShipBridge 尾显结束应精确归零: 实际=%.4f", mvp_snap.mvp_show_remaining_sec);
    }
#endif

#if IF_TEST_HAS_TACTICAL
    // D4: TacticalActionsManager 异步音频线程启停 + 零卡键台账 + 地面空弹去重与超距过滤
    {
        icefeather::TacticalActionsManager tac;
        icefeather::TacticalActionsManager::SetAudioMutedForTesting(true);
        IF_CHECK(!tac.IsAudioWorkerRunningForTesting() && tac.GetHeldScanKeyCountForTesting() == 0u,
                 "静音初始态音频线程须惰性未启动且按住键数为 0");

        // 地面空弹武器去重与超距过滤
        icefeather::WorldHudFrameSnapshot dup_snap{};
        dup_snap.phase       = icefeather::GamePhase::InMission;
        dup_snap.squad_count = 1;
        dup_snap.squad[0].valid        = true;
        dup_snap.squad[0].is_local     = true;
        dup_snap.squad[0].is_alive     = true;
        dup_snap.squad[0].world_pos[0] = 1.0f;
        dup_snap.squad[0].world_pos[1] = 0.0f;
        dup_snap.squad[0].world_pos[2] = 0.0f;
        dup_snap.empty_weapon_count    = 3;
        dup_snap.empty_weapons[0].unit_ref     = 0ULL;
        dup_snap.empty_weapons[0].item_hash    = mockw::kTypeEat17;
        dup_snap.empty_weapons[0].world_pos[0] = 6.0f;
        dup_snap.empty_weapons[0].distance_m   = 5.0f;
        // 与 [0] 同哈希同坐标重影（距离 < 0.25m）
        dup_snap.empty_weapons[1].unit_ref     = 0ULL;
        dup_snap.empty_weapons[1].item_hash    = mockw::kTypeEat17;
        dup_snap.empty_weapons[1].world_pos[0] = 6.05f;
        dup_snap.empty_weapons[1].distance_m   = 5.05f;
        // 超距 999m 噪声
        dup_snap.empty_weapons[2].unit_ref     = 0ULL;
        dup_snap.empty_weapons[2].item_hash    = mockw::kTypeEat17;
        dup_snap.empty_weapons[2].world_pos[0] = 1000.0f;
        dup_snap.empty_weapons[2].distance_m   = 999.0f;

        icefeather::Settings dup_cfg = pipe.cfg;
        dup_cfg.eagle.enabled        = false;
        dup_cfg.supply.enabled       = false;
        dup_cfg.proximity.enabled    = false;
        tac.Tick(dup_snap, dup_cfg, 1.0f / 60.0f);
        IF_CHECK(dup_snap.empty_weapon_count == 1,
                 "地面空弹去重与超距过滤后 empty_weapon_count=%d (期望 1)", dup_snap.empty_weapon_count);
        IF_CHECK(tac.GetHeldScanKeyCountForTesting() == 0u, "空弹去重 Tick 后按住键数必须为 0");

        // 异步音频非阻塞入队 (<50ms) + 连续 3 轮启停 Shutdown 干净退出工作线程（验证 P1-5 FreeLibraryAndExitThread 自锁与零泄漏）
        icefeather::TacticalActionsManager::SetAudioMutedForTesting(false);
        for (int cyc = 0; cyc < 3; ++cyc) {
            const double t0 = NowMs();
            tac.PlayStratagemReadySnap();
            const double enqueue_ms = NowMs() - t0;
            IF_CHECK(enqueue_ms < 50.0, "异步音频主线程入队周期#%d 耗时 %.2f ms (期望 <50ms 非阻塞)", cyc + 1, enqueue_ms);
            IF_CHECK(tac.IsAudioWorkerRunningForTesting(), "周期#%d 非静音触发音效后异步音频工作线程必须已运行", cyc + 1);
            tac.Shutdown();
            IF_CHECK(!tac.IsAudioWorkerRunningForTesting() && tac.GetHeldScanKeyCountForTesting() == 0u,
                     "周期#%d Shutdown 后音频工作线程必须干净退出且按住键数为 0", cyc + 1);
        }
        icefeather::TacticalActionsManager::SetAudioMutedForTesting(true);

        // P1-5 修法 B：音频静音与按键注入解耦 + KeyUp 失败保留台账阻断新 KeyDown + 恢复后 Tick 逆序释放归零
        {
            static bool          s_fail_keyup = false;
            static std::uint16_t s_up_seq[8]{};
            static std::size_t   s_up_cnt = 0u;
            s_fail_keyup = true;
            s_up_cnt     = 0u;

            auto mock_sender = [](std::uint16_t scan, bool key_up) noexcept -> bool {
                if (key_up) {
                    if (s_fail_keyup) return false;
                    if (s_up_cnt < 8u) s_up_seq[s_up_cnt++] = scan;
                    return true;
                }
                return true;
            };

            icefeather::TacticalActionsManager::SetAudioMutedForTesting(true);
            icefeather::TacticalActionsManager::SetInputInjectionMutedForTesting(false);
            icefeather::TacticalActionsManager::SetScanKeySenderForTesting(mock_sender);

            IF_CHECK(tac.PressScanKeyForTesting(0x1Du) && tac.PressScanKeyForTesting(0x11u),
                     "P1-5 音频静音下独立按键注入应成功按下 Ctrl(0x1D) 与 W(0x11)");
            IF_CHECK(tac.GetHeldScanKeyCountForTesting() == 2u, "按下两键后台账应为 2");

            // 模拟 UIPI 拦截导致 KeyUp 失败：必须保留台账并阻断新的 KeyDown
            IF_CHECK(!tac.ReleaseAllScanKeysForTesting(), "KeyUp 失败时 ReleaseAll 必须返回 false");
            IF_CHECK(tac.GetHeldScanKeyCountForTesting() == 2u && tac.GetPendingReleaseScanKeyCountForTesting() == 2u,
                     "P1-5 KeyUp 失败后必须保留 2 条待释放台账 (held=%zu, pending=%zu)",
                     tac.GetHeldScanKeyCountForTesting(), tac.GetPendingReleaseScanKeyCountForTesting());
            IF_CHECK(!tac.PressScanKeyForTesting(0x06u), "存在待释放台账时必须阻断新 KeyDown");

            // 解除拦截，通过正常 Tick 自动触发逆序重试（先放 0x11 再放 0x1D）
            s_fail_keyup = false;
            tac.Tick(dup_snap, dup_cfg, 1.0f / 60.0f);
            IF_CHECK(tac.GetHeldScanKeyCountForTesting() == 0u && tac.GetPendingReleaseScanKeyCountForTesting() == 0u,
                     "P1-5 解除拦截后 Tick 必须全部重试释放归零");
            IF_CHECK(s_up_cnt == 2u && s_up_seq[0] == 0x11u && s_up_seq[1] == 0x1Du,
                     "P1-5 必须按逆序先放方向键 0x11 再放 Ctrl 0x1D (cnt=%zu, [0]=0x%X, [1]=0x%X)",
                     s_up_cnt, static_cast<unsigned>(s_up_seq[0]), static_cast<unsigned>(s_up_seq[1]));

            icefeather::TacticalActionsManager::SetScanKeySenderForTesting(nullptr);
            icefeather::TacticalActionsManager::SetInputInjectionMutedForTesting(true);
        }
    }
#endif
    (void)w;
    std::printf("  用例 D 全部专项加固核验完毕！\n");
}

// ----------------------------------------------------------------------------
// 用例 E：SyncedHealthComponentManager 联机队友血量、靶场与菜单精准化、
//         GL-15 驱逐者武器目录与完整编期升序校验
// ----------------------------------------------------------------------------
void CaseE_EquipSquadHardening(AllPipeline& pipe, mockw::MockGame& g, const mockw::ExpectedWorld& w) {
    std::printf("\n[用例 E] SyncedHealth 联机血量 / 靶场与菜单门控 / GL-15 武器目录核验\n");
    g_stage.store("E-装备小队加固");
    pipe.ResetAll();
    icefeather::SetMockGameDllBaseForTesting(g.base(), true);
#if IF_TEST_HAS_SQUAD
    icefeather::SquadReader::SetMockExeBaseForTesting(g.exe_base());
#endif
#if IF_TEST_HAS_ENEMIES
    icefeather::WorldEnemiesReader::SetMockExeBaseForTesting(g.exe_base());
#endif

    // E1: complete_gun_catalog.hpp — GL-15 驱逐者 (0x006E44327BB953FE -> icon 51)
    {
        using namespace icefeather::textures::complete_catalog;
        const std::int32_t gl15_idx = LookupExactIconIndex(kHashWeaponGl15Evictor);
        const char*        gl15_zh  = LookupCatalogNameZh(kHashWeaponGl15Evictor);
        const char*        gl15_en  = LookupCatalogNameEn(kHashWeaponGl15Evictor);
        IF_CHECK(gl15_idx == static_cast<std::int32_t>(kIconIndexGl15Evictor),
                 "GL-15 驱逐者图标索引=%d (期望 %u)", gl15_idx, kIconIndexGl15Evictor);
        IF_CHECK(gl15_zh != nullptr && std::strstr(gl15_zh, "GL-15") != nullptr &&
                 gl15_en != nullptr && std::strstr(gl15_en, "GL-15") != nullptr,
                 "GL-15 驱逐者中英双语映射缺失");
    }

#if IF_TEST_HAS_SQUAD
    // E2: SyncedHealthComponentManager (0x02CE1E60) 覆盖非本机队友真实血量
    {
        constexpr std::uint32_t kRvaSyncedHealth = 0x02CE1E60u;
        mockw::Arena& h = g.heap();
        const std::uintptr_t sh_mgr  = h.Alloc(0x200u, 16);
        const std::uintptr_t sh_rows = h.Alloc(16u * 16u, 16);
        if (sh_mgr && sh_rows) {
            // 将非本机队友 P1 的同步血量设为 42（区别于本地 HealthComponent 中的 95）
            mockw::BuildHashMap(h, sh_mgr + 0x20u, {{w.p[1].avatar_entity, 0u}}, 16);
            mockw::Put<std::uint64_t>(sh_mgr + 0x50u, sh_rows);
            mockw::Put<std::int32_t>(sh_rows + 0u * 16u, 42);

            mockw::Journal sh_j;
            sh_j.Write64(g.base() + kRvaSyncedHealth, sh_mgr);
            const auto snap_sh = pipe.Step();
            sh_j.Restore();

            const auto& tm = snap_sh.squad[w.p[1].slot];
            IF_CHECK(tm.valid && std::fabs(tm.hp - 42.0f) < 1e-2f,
                     "SyncedHealth 覆盖非本机队友 P1 血量失败: hp=%.2f (期望 42.0)", tm.hp);
        }
    }

    // E3: 靶场模式 (MainContext+0xAC29C==3 && ProjSys+0x28!=0 && CamMgr+0x44>55.0f) 与 MenuSystem+0x891 / FRUI
    {
        constexpr std::uint32_t kRvaProjSys = 0x02E381E0u;
        mockw::Arena& h = g.heap();
        const std::uintptr_t gm   = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_GameMainContext);
        const std::uintptr_t mode = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_GameModeManager);
        const std::uintptr_t cam  = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_CameraManager);
        const std::uintptr_t proj = h.Alloc(0x100u, 16);
        const std::uintptr_t menu = h.Alloc(0x1000u, 16);
        if (gm && mode && cam && proj && menu) {
            mockw::Put<std::uint32_t>(proj + 0x28u, 1u);

            mockw::Journal fr_j;
            // 置入靶场态势（非正式任务模式 mode_active=0，但满足三条件靶场门控）
            fr_j.Write32(gm + mockw::off::kGM_Phase, 3u);
            fr_j.Write32(mode + mockw::off::kMode_Active, 0u);
            fr_j.Write64(g.base() + kRvaProjSys, proj);
            fr_j.Write32(cam + 0x44u, std::bit_cast<std::uint32_t>(75.0f));

            const auto fr_phase = icefeather::SquadReader::ReadGamePhase();
            IF_CHECK(fr_phase == icefeather::GamePhase::InMission &&
                         icefeather::SquadReader::IsInFiringRangeCombat() &&
                         !icefeather::SquadReader::IsRealMission(),
                     "靶场三条件门控应判定为 InMission + IsInFiringRangeCombat && !IsRealMission");

            // 验证 MenuSystem (*0x02E38170) + 0x891 与 FRUI 模拟状态可触发 in_pause_or_mod_menu
            mockw::Put<std::uint8_t>(menu + 0x891u, 1u);
            fr_j.Write64(g.base() + mockw::kRva_UiScreenManager, menu);
            IF_CHECK(icefeather::SquadReader::IsInPauseOrModMenu(),
                     "MenuSystem+0x891 == 1 时 IsInPauseOrModMenu 必须为 true");

            mockw::Put<std::uint8_t>(menu + 0x891u, 0u);
            icefeather::SquadReader::SetMockFiringRangeUiOpenForTesting(1);
            IF_CHECK(icefeather::SquadReader::IsInPauseOrModMenu(),
                     "靶场 FRUI 打开时 IsInPauseOrModMenu 必须为 true");
            icefeather::SquadReader::SetMockFiringRangeUiOpenForTesting(-1);

            fr_j.Restore();
        }
    }
#endif
    std::printf("  用例 E 全部专项加固核验完毕！\n");
}

// ----------------------------------------------------------------------------
// 用例 F（需求 E1..E8）：详细敌种击杀明细全链路回归测试
//   E1: HealthExt 可选 (nullptr) & max_hp==0 兼容
//   E2: CorpseComponent (*0x02CE1AD8) 72B 步长 +0x3C source_eid 尸体实锤捕获
//   E3: 受伤爆碎瞬消捕获 (<= 180m 已受伤消失且不在尸体表 + 官方增量确认)
//   E4: 满血瞬消零假杀门槛 (>1.6s 无官方增量不造假杀; 官方 +1 时精准记 1 杀)
//   E5: 未知哈希 (0xCAFEBABE12345678) + 4B FactionComponent==2 归入「虫族单位」
//   E6: 受伤脱战消失无尸体无官分 -> 1P/4P 均零假杀 (P1 #1 回归)
//   E7: 1P 迟到官分 +1 被 confirmed_credit 冲抵，不得被满血瞬消双重消费 (P1 #2 回归)
//   E8: 队友离队 / 0 杀新队友入列绝不误清击杀明细，全员归 0 正确重置 (P1 #3 回归)
// ----------------------------------------------------------------------------
void CaseF_EnemyBreakdownRegression(AllPipeline& pipe, mockw::MockGame& g, const mockw::ExpectedWorld& w) {
    std::printf("\n[用例 E/F] 详细敌种击杀明细全链路回归测试 (E1..E8)\n");
    g_stage.store("F-敌种明细回归");
    pipe.ResetAll();
    icefeather::SetMockGameDllBaseForTesting(g.base(), true);
#if IF_TEST_HAS_SQUAD
    icefeather::SquadReader::SetMockExeBaseForTesting(g.exe_base());
#endif
#if IF_TEST_HAS_ENEMIES
    icefeather::WorldEnemiesReader::SetMockExeBaseForTesting(g.exe_base());
#endif

#if IF_TEST_HAS_ENEMIES && IF_TEST_HAS_SQUAD
    mockw::Arena& h = g.heap();
    constexpr std::uint32_t kRvaFaction    = 0x02CE1E78u;
    constexpr std::uint32_t kRvaCorpse     = 0x02CE1AD8u;
    constexpr std::uint64_t kHashCharger   = 0x1A7FCDFF98C664B0ULL; // 强袭虫 (Heavy)
    constexpr std::uint64_t kHashHunter    = 0x3D0E03E2D574E1CAULL; // 追猎虫 / 猎手 (Light)
    constexpr std::uint64_t kHashUnknown   = 0xCAFEBABE12345678ULL; // 未知变体哈希
    constexpr std::uint32_t kNearUnitRef   = (3u << 22) | 21u;      // BuildValidWorld 已绑定的 15m 近距单位
    constexpr std::uint32_t kMidUnitRef    = (3u << 22) | 20u;      // BuildValidWorld 已绑定的 35m 近距单位
    const std::int32_t      p0_slot        = static_cast<std::int32_t>(w.p[0].slot);

    // 先从完好基础世界采集一次 Squad 快照，供 E1..E5 独立替换 Health/Corpse/Faction 表时复用
    icefeather::WorldHudFrameSnapshot base_snap{};
    icefeather::SquadReader::ReadSquadSnapshot(base_snap, false);
    base_snap.mission_time_sec = 60.0f;

    auto find_breakdown = [](const icefeather::WorldHudFrameSnapshot& snap,
                             std::uint64_t type_hash,
                             const char* name_zh) -> const icefeather::EnemyKillMatrixRow* {
        for (int r = 0; r < snap.enemy_breakdown_count; ++r) {
            const auto& row = snap.enemy_breakdown[r];
            if (!row.valid) continue;
            if (type_hash != 0ULL && row.type_hash == type_hash) return &row;
            if (name_zh != nullptr && std::strcmp(row.name_zh, name_zh) == 0) return &row;
        }
        return nullptr;
    };

    auto alloc_mock_health = [&](std::uint32_t cap, bool with_ext,
                                 std::uintptr_t& out_hp,
                                 std::uintptr_t& out_desc_arr,
                                 std::uintptr_t& out_rt_arr,
                                 std::uintptr_t& out_ext_arr,
                                 std::uintptr_t& out_desc_pool) -> bool {
        out_hp        = h.Alloc(0x1100u, 16);
        out_desc_arr  = h.Alloc(static_cast<std::size_t>(cap) * 8u, 16);
        out_rt_arr    = h.Alloc(static_cast<std::size_t>(cap) * mockw::off::kHP_Stride, 16);
        out_ext_arr   = with_ext ? h.Alloc(static_cast<std::size_t>(cap) * mockw::off::kHP_ExtStride, 16) : 0u;
        out_desc_pool = h.Alloc(static_cast<std::size_t>(cap) * 24u, 16);
        if (!out_hp || !out_desc_arr || !out_rt_arr || !out_desc_pool || (with_ext && !out_ext_arr)) {
            return false;
        }
        mockw::Put<std::uint32_t>(out_hp + mockw::off::kHP_Capacity, cap);
        mockw::Put<std::uint32_t>(out_hp + mockw::off::kHP_Count, 0u);
        mockw::Put<std::uint64_t>(out_hp + mockw::off::kHP_Descriptors, out_desc_arr);
        mockw::Put<std::uint64_t>(out_hp + mockw::off::kHP_Records, out_rt_arr);
        mockw::Put<std::uint64_t>(out_hp + mockw::off::kHP_Ext, out_ext_arr);
        return true;
    };

    auto put_enemy_row = [&](std::uintptr_t desc_arr, std::uintptr_t rt_arr, std::uintptr_t ext_arr,
                             std::uintptr_t desc_pool, std::uint32_t idx,
                             std::uint64_t type_hash, std::uint32_t eid, std::uint32_t unit_ref,
                             std::int32_t cur_hp, std::uint32_t life_state, std::int32_t max_hp) {
        const std::uintptr_t d = desc_pool + static_cast<std::size_t>(idx) * 24u;
        mockw::PutDescriptor(d, type_hash, eid, unit_ref, 300u + idx, 0u);
        mockw::Put<std::uint64_t>(desc_arr + static_cast<std::size_t>(idx) * 8u, d);
        mockw::Put<std::int32_t>(rt_arr + static_cast<std::size_t>(idx) * mockw::off::kHP_Stride + mockw::off::kHP_Amount, cur_hp);
        mockw::Put<std::uint32_t>(rt_arr + static_cast<std::size_t>(idx) * mockw::off::kHP_Stride + mockw::off::kHP_Life, life_state);
        if (ext_arr != 0u) {
            mockw::Put<std::int32_t>(ext_arr + static_cast<std::size_t>(idx) * mockw::off::kHP_ExtStride + mockw::off::kHP_ExtMax, max_hp);
        }
    };

    // ------------------------------------------------------------------------
    // E1: HealthExt 可选 (ext_arr == nullptr) 与 ext[i].max_hp == 0 兼容回归
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        // E1a: HealthComponent + 0x1060 == nullptr
        std::uintptr_t hp = 0, desc_arr = 0, rt_arr = 0, ext_arr = 0, desc_pool = 0;
        if (alloc_mock_health(8u, false, hp, desc_arr, rt_arr, ext_arr, desc_pool)) {
            put_enemy_row(desc_arr, rt_arr, 0u, desc_pool, 0u, kHashCharger, 0x00091001u, kNearUnitRef, 1200, 0u, 0);
            put_enemy_row(desc_arr, rt_arr, 0u, desc_pool, 1u, kHashHunter,  0x00091002u, kMidUnitRef,  160,  0u, 0);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 2u);

            mockw::Journal j;
            j.Write64(g.base() + mockw::kRva_Health, hp);
            j.Write64(g.base() + kRvaCorpse, 0ULL);

            icefeather::WorldEnemiesReader r;
            icefeather::WorldHudFrameSnapshot s1 = base_snap;
            r.ReadFrame(s1, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            const std::int32_t base_p0_kills = s1.kill_stats[p0_slot].total_kills;
            IF_CHECK(r.GetDiagnostics().last_classified_alive >= 2u,
                     "E1a ext_arr==nullptr 时应识别 2 名已知存活敌军 (实际=%u)",
                     r.GetDiagnostics().last_classified_alive);

            // 第 2 帧：强袭虫与猎手均原地死亡，官方 P0 击杀 +2
            mockw::Put<std::int32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 0);
            mockw::Put<std::uint32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);
            mockw::Put<std::int32_t>(rt_arr + 1u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 0);
            mockw::Put<std::uint32_t>(rt_arr + 1u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);
            const std::int32_t prev_bonus = mockw::Get<std::int32_t>(g.p0_dealer_bonus_addr);
            j.Write32(g.p0_dealer_bonus_addr, static_cast<std::uint32_t>(prev_bonus + 2));

            icefeather::WorldHudFrameSnapshot s2 = base_snap;
            r.ReadFrame(s2, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            const auto* row_charger = find_breakdown(s2, kHashCharger, nullptr);
            const auto* row_hunter  = find_breakdown(s2, kHashHunter,  nullptr);
            IF_CHECK(row_charger != nullptr && row_charger->total_kills == 1 && row_charger->is_heavy,
                     "E1a ext_arr==nullptr 强袭虫击杀未正确记入 enemy_breakdown");
            IF_CHECK(row_hunter != nullptr && row_hunter->total_kills == 1 && !row_hunter->is_heavy,
                     "E1a ext_arr==nullptr 猎手击杀未正确记入 enemy_breakdown");
            IF_CHECK(s2.kill_stats[p0_slot].total_kills == base_p0_kills + 2 &&
                         s2.kill_stats[p0_slot].heavy_kills == 1,
                     "E1a ext_arr==nullptr P0 total_kills=%d (期望 %d), heavy_kills=%d (期望 1)",
                     s2.kill_stats[p0_slot].total_kills, base_p0_kills + 2, s2.kill_stats[p0_slot].heavy_kills);
            j.Restore();
        }

        // E1b: ext_arr 有效但表内 max_hp == 0
        if (alloc_mock_health(8u, true, hp, desc_arr, rt_arr, ext_arr, desc_pool)) {
            put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 0u, kHashCharger, 0x00091003u, kNearUnitRef, 950, 0u, 0);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 1u);

            mockw::Journal j;
            j.Write64(g.base() + mockw::kRva_Health, hp);
            j.Write64(g.base() + kRvaCorpse, 0ULL);

            icefeather::WorldEnemiesReader r;
            icefeather::WorldHudFrameSnapshot s1 = base_snap;
            r.ReadFrame(s1, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            mockw::Put<std::int32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 0);
            mockw::Put<std::uint32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);
            const std::int32_t prev_bonus = mockw::Get<std::int32_t>(g.p0_dealer_bonus_addr);
            j.Write32(g.p0_dealer_bonus_addr, static_cast<std::uint32_t>(prev_bonus + 1));

            icefeather::WorldHudFrameSnapshot s2 = base_snap;
            r.ReadFrame(s2, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            const auto* row_charger = find_breakdown(s2, kHashCharger, nullptr);
            IF_CHECK(row_charger != nullptr && row_charger->total_kills == 1 &&
                         s2.kill_stats[p0_slot].heavy_kills == 1,
                     "E1b ext.max_hp==0 强袭虫击杀未记入 enemy_breakdown / heavy_kills");
            j.Restore();
        }
    }

    // ------------------------------------------------------------------------
    // E2: CorpseComponent (*0x02CE1AD8) 72B 步长 +0x3C source_eid 尸体实锤捕获
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        std::uintptr_t hp = 0, desc_arr = 0, rt_arr = 0, ext_arr = 0, desc_pool = 0;
        const std::uintptr_t corpse_mgr  = h.Alloc(0x100u, 16);
        const std::uintptr_t corpse_rows = h.Alloc(8u * 0x48u, 16);
        if (corpse_mgr && corpse_rows && alloc_mock_health(8u, true, hp, desc_arr, rt_arr, ext_arr, desc_pool)) {
            constexpr std::uint32_t kCorpseTargetEid = 0x00091020u;
            put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 0u,
                          kHashCharger, kCorpseTargetEid, kNearUnitRef, 1500, 0u, 1500);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 1u);

            mockw::Put<std::uint32_t>(corpse_mgr + 0x18u, 0u);
            mockw::Put<std::uint64_t>(corpse_mgr + 0x48u, corpse_rows);

            mockw::Journal j;
            j.Write64(g.base() + mockw::kRva_Health, hp);
            j.Write64(g.base() + kRvaCorpse, corpse_mgr);

            icefeather::WorldEnemiesReader r;
            icefeather::WorldHudFrameSnapshot s1 = base_snap;
            r.ReadFrame(s1, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            // 第 2 帧：满血敌人直接从 HealthComponent 消失，且出现在 CorpseComponent (stride 0x48, +0x3C = source_eid)
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 0u);
            mockw::Put<std::uint32_t>(corpse_rows + 0u * 0x48u + 0x3Cu, 0x0009FFFFu); // 行 0 干扰尸体
            mockw::Put<std::uint32_t>(corpse_rows + 1u * 0x48u + 0x3Cu, kCorpseTargetEid); // 行 1 实锤目标
            mockw::Put<std::uint32_t>(corpse_mgr + 0x18u, 2u);
            const std::int32_t prev_bonus = mockw::Get<std::int32_t>(g.p0_dealer_bonus_addr);
            j.Write32(g.p0_dealer_bonus_addr, static_cast<std::uint32_t>(prev_bonus + 1));

            icefeather::WorldHudFrameSnapshot s2 = base_snap;
            r.ReadFrame(s2, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            const auto diag = r.GetDiagnostics();
            const auto* row_charger = find_breakdown(s2, kHashCharger, nullptr);
            IF_CHECK(row_charger != nullptr && row_charger->total_kills == 1 && row_charger->slot_kills[p0_slot] == 1,
                     "E2 CorpseComponent 尸体实锤目标未 100%% 记入 enemy_breakdown");
            IF_CHECK(diag.corpse_view_ok && diag.corpse_confirmed_deaths >= 1u,
                     "E2 GetDiagnostics().corpse_confirmed_deaths=%u, corpse_view_ok=%d (期望 >=1 / true)",
                     diag.corpse_confirmed_deaths, diag.corpse_view_ok ? 1 : 0);
            j.Restore();
        }
    }

    // ------------------------------------------------------------------------
    // E3: 受伤爆碎瞬消捕获（满血 -> 残血 -> 消失且不在 CorpseComponent）
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        std::uintptr_t hp = 0, desc_arr = 0, rt_arr = 0, ext_arr = 0, desc_pool = 0;
        const std::uintptr_t corpse_mgr  = h.Alloc(0x100u, 16);
        const std::uintptr_t corpse_rows = h.Alloc(4u * 0x48u, 16);
        if (corpse_mgr && corpse_rows && alloc_mock_health(8u, true, hp, desc_arr, rt_arr, ext_arr, desc_pool)) {
            constexpr std::uint32_t kGibEid = 0x00091030u;
            put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 0u,
                          kHashHunter, kGibEid, kNearUnitRef, 160, 0u, 160);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 1u);
            mockw::Put<std::uint32_t>(corpse_mgr + 0x18u, 0u);
            mockw::Put<std::uint64_t>(corpse_mgr + 0x48u, corpse_rows);

            mockw::Journal j;
            j.Write64(g.base() + mockw::kRva_Health, hp);
            j.Write64(g.base() + kRvaCorpse, corpse_mgr);

            icefeather::WorldEnemiesReader r;
            // 第 1 帧：近距满血
            icefeather::WorldHudFrameSnapshot s1 = base_snap;
            r.ReadFrame(s1, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            // 第 2 帧：残血受伤
            mockw::Put<std::int32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 35);
            icefeather::WorldHudFrameSnapshot s2 = base_snap;
            r.ReadFrame(s2, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            // 第 3 帧：爆碎直接从 HealthComponent 消失且不在 CorpseComponent
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 0u);
            const std::int32_t prev_bonus = mockw::Get<std::int32_t>(g.p0_dealer_bonus_addr);
            j.Write32(g.p0_dealer_bonus_addr, static_cast<std::uint32_t>(prev_bonus + 1));

            icefeather::WorldHudFrameSnapshot s3 = base_snap;
            r.ReadFrame(s3, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            const auto* row_hunter = find_breakdown(s3, kHashHunter, nullptr);
            IF_CHECK(row_hunter != nullptr && row_hunter->total_kills == 1,
                     "E3 受伤爆碎瞬消敌人未 100%% 记入 enemy_breakdown");
            IF_CHECK(r.GetDiagnostics().total_deaths_detected >= 1u &&
                         r.GetDiagnostics().corpse_confirmed_deaths == 0u,
                     "E3 受伤爆碎路径应计入确定死亡且不依赖尸体表 (deaths=%u, corpse=%u)",
                     r.GetDiagnostics().total_deaths_detected, r.GetDiagnostics().corpse_confirmed_deaths);
            j.Restore();
        }
    }

    // ------------------------------------------------------------------------
    // E4: 满血瞬消零假杀门槛（无官方增量 >1.6s 零假杀；官方 +1 精准记 1 杀）
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        std::uintptr_t hp = 0, desc_arr = 0, rt_arr = 0, ext_arr = 0, desc_pool = 0;
        const std::uintptr_t corpse_mgr  = h.Alloc(0x100u, 16);
        const std::uintptr_t corpse_rows = h.Alloc(4u * 0x48u, 16);
        if (corpse_mgr && corpse_rows && alloc_mock_health(8u, true, hp, desc_arr, rt_arr, ext_arr, desc_pool)) {
            mockw::Put<std::uint32_t>(corpse_mgr + 0x18u, 0u);
            mockw::Put<std::uint64_t>(corpse_mgr + 0x48u, corpse_rows);

            // E4-A: 满血近距消失 + 无官方击杀增长 -> 等待 >1.6s 仍保持零假杀
            {
                constexpr std::uint32_t kDespawnEid = 0x00091040u;
                put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 0u,
                              kHashCharger, kDespawnEid, kNearUnitRef, 1500, 0u, 1500);
                mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 1u);

                mockw::Journal j;
                j.Write64(g.base() + mockw::kRva_Health, hp);
                j.Write64(g.base() + kRvaCorpse, corpse_mgr);

                icefeather::WorldEnemiesReader r;
                icefeather::WorldHudFrameSnapshot s1 = base_snap;
                r.ReadFrame(s1, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

                // 满血消失且不在 CorpseComponent、ScoreManager 无增长
                mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 0u);
                icefeather::WorldHudFrameSnapshot s2 = base_snap;
                r.ReadFrame(s2, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

                // 等待超过 1.6s（分段喂狗避免看门狗误判）
                for (int sl = 0; sl < 17; ++sl) {
                    ::Sleep(100);
                    g_progress.fetch_add(1);
                }
                icefeather::WorldHudFrameSnapshot s3 = base_snap;
                r.ReadFrame(s3, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
                const auto* row_charger = find_breakdown(s3, kHashCharger, nullptr);
                IF_CHECK(s3.enemy_breakdown_count == 0 && row_charger == nullptr &&
                             r.GetDiagnostics().total_deaths_detected == 0u,
                         "E4-A 满血瞬消无官方击杀增量 >1.6s 不得产生假击杀 (rows=%d, deaths=%u)",
                         s3.enemy_breakdown_count, r.GetDiagnostics().total_deaths_detected);
                j.Restore();
            }

            // E4-B: 同场景下 ScoreManager 官方击杀 +1 -> 精准记入 1 杀
            {
                constexpr std::uint32_t kOneShotEid = 0x00091041u;
                put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 0u,
                              kHashCharger, kOneShotEid, kNearUnitRef, 1500, 0u, 1500);
                mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 1u);

                mockw::Journal j;
                j.Write64(g.base() + mockw::kRva_Health, hp);
                j.Write64(g.base() + kRvaCorpse, corpse_mgr);

                icefeather::WorldEnemiesReader r;
                icefeather::WorldHudFrameSnapshot s1 = base_snap;
                r.ReadFrame(s1, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

                mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 0u);
                const std::int32_t prev_bonus = mockw::Get<std::int32_t>(g.p0_dealer_bonus_addr);
                j.Write32(g.p0_dealer_bonus_addr, static_cast<std::uint32_t>(prev_bonus + 1));

                icefeather::WorldHudFrameSnapshot s2 = base_snap;
                r.ReadFrame(s2, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
                const auto* row_charger = find_breakdown(s2, kHashCharger, nullptr);
                IF_CHECK(row_charger != nullptr && row_charger->total_kills == 1 && row_charger->slot_kills[p0_slot] == 1,
                         "E4-B 满血瞬消且官方击杀 +1 时应精准记入该敌种 1 杀");
                j.Restore();
            }
        }
    }

    // ------------------------------------------------------------------------
    // E5: 未知哈希 (0xCAFEBABE12345678ULL) + 4B FactionComponent==2 (虫族) 兜底归入「虫族单位」
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        std::uintptr_t hp = 0, desc_arr = 0, rt_arr = 0, ext_arr = 0, desc_pool = 0;
        const std::uintptr_t fac_mgr  = h.Alloc(0x13000u, 4096);
        const std::uintptr_t fac_rows = h.Alloc(16u * 4u, 16);
        if (fac_mgr && fac_rows && alloc_mock_health(8u, true, hp, desc_arr, rt_arr, ext_arr, desc_pool)) {
            constexpr std::uint32_t kUnknownBugEid = 0x00091050u;
            // max_hp = 320 (>= 50 且 < 650，确保命中第 5 级 4B 真实阵营兜底「虫族单位」而非高血量重型兜底)
            put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 0u,
                          kHashUnknown, kUnknownBugEid, kNearUnitRef, 320, 0u, 320);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 1u);

            mockw::BuildHashMap(h, fac_mgr + 73808u /* +0x12050 */, {{kUnknownBugEid, 2u}}, 64);
            mockw::Put<std::uint64_t>(fac_mgr + 73848u /* +0x12078 */, fac_rows);
            mockw::Put<std::uint32_t>(fac_rows + 2u * 4u, 2u); // dense_idx=2 -> 4B 偏移 +8 写入 fac=2 (虫族)

            mockw::Journal j;
            j.Write64(g.base() + mockw::kRva_Health, hp);
            j.Write64(g.base() + kRvaFaction, fac_mgr);
            j.Write64(g.base() + kRvaCorpse, 0ULL);

            icefeather::WorldEnemiesReader r;
            icefeather::WorldHudFrameSnapshot s1 = base_snap;
            r.ReadFrame(s1, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            IF_CHECK(r.GetDiagnostics().faction_view_ok && r.GetDiagnostics().last_classified_alive >= 1u,
                     "E5 未知哈希 + 4B Faction==2 应正常分类为存活敌军 (fac_ok=%d, alive=%u)",
                     r.GetDiagnostics().faction_view_ok ? 1 : 0, r.GetDiagnostics().last_classified_alive);

            // 第 2 帧：死亡并官方 +1
            mockw::Put<std::int32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 0);
            mockw::Put<std::uint32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);
            const std::int32_t prev_bonus = mockw::Get<std::int32_t>(g.p0_dealer_bonus_addr);
            j.Write32(g.p0_dealer_bonus_addr, static_cast<std::uint32_t>(prev_bonus + 1));

            icefeather::WorldHudFrameSnapshot s2 = base_snap;
            r.ReadFrame(s2, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            const auto* row_unk = find_breakdown(s2, kHashUnknown, "\xE8\x99\xAB\xE6\x97\x8F\xE5\x8D\x95\xE4\xBD\x8D");
            IF_CHECK(row_unk != nullptr &&
                         std::strcmp(row_unk->name_zh, "\xE8\x99\xAB\xE6\x97\x8F\xE5\x8D\x95\xE4\xBD\x8D") == 0 &&
                         row_unk->total_kills == 1,
                     "E5 未知哈希 4B 虫族兜底应归入「虫族单位」并记入 enemy_breakdown (row=%s, kills=%d)",
                     row_unk ? row_unk->name_zh : "null", row_unk ? row_unk->total_kills : -1);
            j.Restore();
        }
    }

    // 构造纯 1P 快照模板（仅保留 P0 槽位，供 E6/E7 严格构造 is_solo == true）
    icefeather::WorldHudFrameSnapshot solo_snap = base_snap;
    for (int si = 0; si < 4; ++si) {
        if (si != p0_slot) {
            solo_snap.squad[si] = icefeather::SquadMemberSnapshot{};
        }
    }
    solo_snap.squad_count = 1;
    const std::uintptr_t pm_addr = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_PlayerManager);

    // ------------------------------------------------------------------------
    // E6 (P1 #1 回归): 受伤敌人 (160->35 HP) 近距消失、无尸体且无官方增量 -> 1P/4P 均零假杀
    // ------------------------------------------------------------------------
    for (int mode = 0; mode < 2; ++mode) {
        g_progress.fetch_add(1);
        const bool is_solo_mode = (mode == 0);
        std::uintptr_t hp = 0, desc_arr = 0, rt_arr = 0, ext_arr = 0, desc_pool = 0;
        const std::uintptr_t corpse_mgr  = h.Alloc(0x100u, 16);
        const std::uintptr_t corpse_rows = h.Alloc(4u * 0x48u, 16);
        if (corpse_mgr && corpse_rows && alloc_mock_health(8u, true, hp, desc_arr, rt_arr, ext_arr, desc_pool)) {
            const std::uint32_t eid = 0x00091060u + static_cast<std::uint32_t>(mode);
            put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 0u,
                          kHashHunter, eid, kNearUnitRef, 160, 0u, 160);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 1u);
            mockw::Put<std::uint32_t>(corpse_mgr + 0x18u, 0u);
            mockw::Put<std::uint64_t>(corpse_mgr + 0x48u, corpse_rows);

            mockw::Journal j;
            j.Write64(g.base() + mockw::kRva_Health, hp);
            j.Write64(g.base() + kRvaCorpse, corpse_mgr);
            if (is_solo_mode && pm_addr != 0u) {
                j.Write32(pm_addr + mockw::off::kPM_Count, 1u);
            }

            const auto& tmpl = is_solo_mode ? solo_snap : base_snap;
            icefeather::WorldEnemiesReader r;

            // 帧 1: 满血 160
            icefeather::WorldHudFrameSnapshot s1 = tmpl;
            r.ReadFrame(s1, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            // 帧 2: 受伤残血 35
            mockw::Put<std::int32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 35);
            icefeather::WorldHudFrameSnapshot s2 = tmpl;
            r.ReadFrame(s2, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            // 帧 3: 近距消失，无尸体且 ScoreManager 无增长
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 0u);
            icefeather::WorldHudFrameSnapshot s3 = tmpl;
            r.ReadFrame(s3, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            // 分段等待 >1.6s 复读
            for (int sl = 0; sl < 17; ++sl) {
                ::Sleep(100);
                g_progress.fetch_add(1);
            }
            icefeather::WorldHudFrameSnapshot s4 = tmpl;
            r.ReadFrame(s4, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            IF_CHECK(s4.enemy_breakdown_count == 0 && r.GetDiagnostics().total_deaths_detected == 0u,
                     "E6(%s) 受伤敌人脱战消失无尸体无官分 >1.6s 必须零假杀 (rows=%d, deaths=%u)",
                     is_solo_mode ? "1P" : "4P",
                     s4.enemy_breakdown_count, r.GetDiagnostics().total_deaths_detected);
            j.Restore();
        }
    }

    // ------------------------------------------------------------------------
    // E7 (P1 #2 回归): 纯 1P 单人局面，迟到官方 +1 被 confirmed_credit 冲抵，不得被满血瞬消借用
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        std::uintptr_t hp = 0, desc_arr = 0, rt_arr = 0, ext_arr = 0, desc_pool = 0;
        const std::uintptr_t corpse_mgr  = h.Alloc(0x100u, 16);
        const std::uintptr_t corpse_rows = h.Alloc(4u * 0x48u, 16);
        if (pm_addr != 0u && corpse_mgr && corpse_rows &&
            alloc_mock_health(8u, true, hp, desc_arr, rt_arr, ext_arr, desc_pool)) {
            constexpr std::uint32_t kSoloChargerEid = 0x00091070u;
            constexpr std::uint32_t kSoloHunterEid1 = 0x00091071u;
            constexpr std::uint32_t kSoloHunterEid2 = 0x00091072u;

            put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 0u,
                          kHashCharger, kSoloChargerEid, kNearUnitRef, 1500, 0u, 1500);
            put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 1u,
                          kHashHunter,  kSoloHunterEid1, kMidUnitRef,  160,  0u, 160);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 2u);
            mockw::Put<std::uint32_t>(corpse_mgr + 0x18u, 0u);
            mockw::Put<std::uint64_t>(corpse_mgr + 0x48u, corpse_rows);

            mockw::Journal j;
            j.Write64(g.base() + mockw::kRva_Health, hp);
            j.Write64(g.base() + kRvaCorpse, corpse_mgr);
            j.Write32(pm_addr + mockw::off::kPM_Count, 1u);

            icefeather::WorldEnemiesReader r;
            // 帧 1: 存活强袭虫 + 存活追猎虫
            icefeather::WorldHudFrameSnapshot s1 = solo_snap;
            r.ReadFrame(s1, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            // 帧 2: 强袭虫原地死亡且官分暂未到账；等待 0.45s (> 0.35s) 读帧确认强袭虫已记 1 杀
            mockw::Put<std::int32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 0);
            mockw::Put<std::uint32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);
            icefeather::WorldHudFrameSnapshot s2a = solo_snap;
            r.ReadFrame(s2a, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            for (int sl = 0; sl < 5; ++sl) {
                ::Sleep(95);
                g_progress.fetch_add(1);
            }
            icefeather::WorldHudFrameSnapshot s2b = solo_snap;
            r.ReadFrame(s2b, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            const auto* ch_after_wait = find_breakdown(s2b, kHashCharger, nullptr);
            IF_CHECK(ch_after_wait != nullptr && ch_after_wait->total_kills == 1,
                     "E7 1P 强袭虫原地死亡等待 0.45s 后应已记 1 杀 (kills=%d)",
                     ch_after_wait ? ch_after_wait->total_kills : -1);

            // 帧 3: 官方 P0 击杀 +1 迟到入账，同时追猎虫满血近距消失（无尸体）
            const std::int32_t prev_bonus = mockw::Get<std::int32_t>(g.p0_dealer_bonus_addr);
            j.Write32(g.p0_dealer_bonus_addr, static_cast<std::uint32_t>(prev_bonus + 1));
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 0u);

            icefeather::WorldHudFrameSnapshot s3 = solo_snap;
            r.ReadFrame(s3, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            const auto* ch_s3 = find_breakdown(s3, kHashCharger, nullptr);
            const auto* hu_s3 = find_breakdown(s3, kHashHunter, nullptr);
            IF_CHECK(ch_s3 != nullptr && ch_s3->total_kills == 1 && hu_s3 == nullptr,
                     "E7 迟到官分 +1 必须被 confirmed_credit 冲抵，追猎虫满血消失绝不可误记 (ch=%d, hu=%p)",
                     ch_s3 ? ch_s3->total_kills : -1, static_cast<const void*>(hu_s3));

            // 帧 4: 新增另一只满血消失追猎虫且官分无新增长，等待超时后仍为 0 杀
            put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 0u,
                          kHashHunter, kSoloHunterEid2, kNearUnitRef, 160, 0u, 160);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 1u);
            icefeather::WorldHudFrameSnapshot s4a = solo_snap;
            r.ReadFrame(s4a, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 0u);
            icefeather::WorldHudFrameSnapshot s4b = solo_snap;
            r.ReadFrame(s4b, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            for (int sl = 0; sl < 17; ++sl) {
                ::Sleep(100);
                g_progress.fetch_add(1);
            }
            icefeather::WorldHudFrameSnapshot s4c = solo_snap;
            r.ReadFrame(s4c, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            const auto* ch_s4 = find_breakdown(s4c, kHashCharger, nullptr);
            const auto* hu_s4 = find_breakdown(s4c, kHashHunter, nullptr);
            IF_CHECK(ch_s4 != nullptr && ch_s4->total_kills == 1 && hu_s4 == nullptr,
                     "E7 后续满血消失追猎虫无新官分增量时仍应保持 0 杀且强袭虫维持 1 杀");
            j.Restore();
        }
    }

    // ------------------------------------------------------------------------
    // E7-B (Option A 回归): !stats_ok 断读超前记杀仍登记 confirmed_credit，恢复官分时冲抵 +1 防双重消费
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        std::uintptr_t hp = 0, desc_arr = 0, rt_arr = 0, ext_arr = 0, desc_pool = 0;
        const std::uintptr_t corpse_mgr  = h.Alloc(0x100u, 16);
        const std::uintptr_t corpse_rows = h.Alloc(4u * 0x48u, 16);
        const std::uintptr_t sc_orig     = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_ScoreManager);
        if (pm_addr != 0u && sc_orig != 0u && corpse_mgr && corpse_rows &&
            alloc_mock_health(8u, true, hp, desc_arr, rt_arr, ext_arr, desc_pool)) {
            constexpr std::uint32_t kE7bChargerEid = 0x00091075u;
            constexpr std::uint32_t kE7bHunterEid  = 0x00091076u;

            put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 0u,
                          kHashCharger, kE7bChargerEid, kNearUnitRef, 1500, 0u, 1500);
            put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 1u,
                          kHashHunter,  kE7bHunterEid,  kMidUnitRef,  160,  0u, 160);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 2u);
            mockw::Put<std::uint32_t>(corpse_mgr + 0x18u, 0u);
            mockw::Put<std::uint64_t>(corpse_mgr + 0x48u, corpse_rows);

            mockw::Journal j;
            j.Write64(g.base() + mockw::kRva_Health, hp);
            j.Write64(g.base() + kRvaCorpse, corpse_mgr);
            j.Write32(pm_addr + mockw::off::kPM_Count, 1u);

            icefeather::WorldEnemiesReader r;
            // 帧 1: 建立基线 (baseline_valid_ == true)
            icefeather::WorldHudFrameSnapshot s1 = solo_snap;
            r.ReadFrame(s1, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            // 帧 2: 临时断开 ScoreManager (!stats_ok)，同时强袭虫原地死亡 -> 立即记 1 杀并挂入信用
            j.Write64(g.base() + mockw::kRva_ScoreManager, 0ULL);
            mockw::Put<std::int32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 0);
            mockw::Put<std::uint32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);
            icefeather::WorldHudFrameSnapshot s2 = solo_snap;
            r.ReadFrame(s2, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            const auto* ch_s2 = find_breakdown(s2, kHashCharger, nullptr);
            IF_CHECK(ch_s2 != nullptr && ch_s2->total_kills == 1,
                     "E7-B !stats_ok 断读帧 1P 强袭虫原地死亡应立即记 1 杀 (kills=%d)",
                     ch_s2 ? ch_s2->total_kills : -1);

            // 帧 3: 恢复 ScoreManager 并让 P0 官分 +1 入账，同时追猎虫满血无尸消失 -> 信用冲抵，追猎虫绝不误记
            mockw::Put<std::uint64_t>(g.base() + mockw::kRva_ScoreManager, sc_orig);
            const std::int32_t prev_bonus = mockw::Get<std::int32_t>(g.p0_dealer_bonus_addr);
            j.Write32(g.p0_dealer_bonus_addr, static_cast<std::uint32_t>(prev_bonus + 1));
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 0u);
            icefeather::WorldHudFrameSnapshot s3 = solo_snap;
            r.ReadFrame(s3, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            const auto* ch_s3 = find_breakdown(s3, kHashCharger, nullptr);
            const auto* hu_s3 = find_breakdown(s3, kHashHunter, nullptr);
            IF_CHECK(ch_s3 != nullptr && ch_s3->total_kills == 1 && hu_s3 == nullptr,
                     "E7-B 官分恢复 +1 必须被断读信用冲抵，追猎虫满血消失不得误记 (ch=%d, hu=%p)",
                     ch_s3 ? ch_s3->total_kills : -1, static_cast<const void*>(hu_s3));

            for (int sl = 0; sl < 17; ++sl) {
                ::Sleep(100);
                g_progress.fetch_add(1);
            }
            icefeather::WorldHudFrameSnapshot s4 = solo_snap;
            r.ReadFrame(s4, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            IF_CHECK(find_breakdown(s4, kHashCharger, nullptr) != nullptr &&
                         find_breakdown(s4, kHashCharger, nullptr)->total_kills == 1 &&
                         find_breakdown(s4, kHashHunter, nullptr) == nullptr,
                     "E7-B 超时复读后强袭虫保持 1 杀且追猎虫保持 0 杀");
            j.Restore();
        }
    }

    // ------------------------------------------------------------------------
    // E8 (P1 #3 回归): 队友离队 / 0 杀新队友入列不误清击杀明细；全员归 0 时正确触发新局重置
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        std::uintptr_t hp = 0, desc_arr = 0, rt_arr = 0, ext_arr = 0, desc_pool = 0;
        const std::uintptr_t sc_sub = h.Alloc(mockw::off::kSC_Records + mockw::off::kSC_Stride * 4u + 0x100u, 4096);
        std::uintptr_t dealer_val_addr[4]{};
        bool sc_ok = (sc_sub != 0u && pm_addr != 0u);
        if (sc_ok) {
            mockw::KV sc_kv;
            const std::int32_t init_kills[4] = {50, 80, 40, 30};
            for (std::uint32_t i = 0; i < 4u; ++i) {
                const std::uintptr_t rec = sc_sub + mockw::off::kSC_Records + i * mockw::off::kSC_Stride;
                mockw::BuildHashMap(h, rec, {{mockw::kScoreKills, 0u}, {mockw::kScoreDeaths, 0u}, {mockw::kScoreTeamKills, 0u}},
                                    16, mockw::kDefaultMult, 20u);
                const std::uintptr_t dealers = h.Alloc(64u * 0x148u, 16);
                if (!dealers) { sc_ok = false; break; }
                mockw::Put<std::uint64_t>(dealers + 0u, 0xCAFE0001ULL + i);
                mockw::Put<std::uint32_t>(dealers + 8u, mockw::kScoreKills);
                mockw::Put<std::int32_t>(dealers + 12u, init_kills[i]);
                dealer_val_addr[i] = dealers + 12u;
                mockw::Put<std::uint64_t>(rec + 0x18u, dealers);
                sc_kv.emplace_back(w.p[i].player_entity, i);
            }
            if (sc_ok) {
                mockw::BuildHashMap(h, sc_sub + mockw::off::kSC_Map, sc_kv, 16);
            }
        }

        if (sc_ok && alloc_mock_health(8u, true, hp, desc_arr, rt_arr, ext_arr, desc_pool)) {
            constexpr std::uint32_t kE8ChargerEid = 0x00091080u;
            put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 0u,
                          kHashCharger, kE8ChargerEid, kNearUnitRef, 1500, 0u, 1500);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 1u);

            mockw::Journal j;
            j.Write64(g.base() + mockw::kRva_Health, hp);
            j.Write64(g.base() + mockw::kRva_ScoreManager, sc_sub);
            j.Write64(g.base() + kRvaCorpse, 0ULL);

            icefeather::WorldEnemiesReader r;
            // 帧 1: 4P 存活强袭虫，P0=50, P1=80, P2=40, P3=30 (sum=200)
            icefeather::WorldHudFrameSnapshot s1 = base_snap;
            r.ReadFrame(s1, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            // 帧 2: P0 击杀强袭虫，P0 官分 50 -> 51
            mockw::Put<std::int32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 0);
            mockw::Put<std::uint32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);
            mockw::Put<std::int32_t>(dealer_val_addr[0], 51);
            icefeather::WorldHudFrameSnapshot s2 = base_snap;
            r.ReadFrame(s2, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            const auto* ch_s2 = find_breakdown(s2, kHashCharger, nullptr);
            IF_CHECK(ch_s2 != nullptr && ch_s2->total_kills == 1 && s2.kill_stats[p0_slot].heavy_kills == 1,
                     "E8 前置条件：P0 击杀强袭虫应记入明细与 heavy_kills==1");

            // 帧 3: 模拟 P1/P2/P3 队友离队（pm_count 4 -> 1，sum 从 201 骤降至 51）
            j.Write32(pm_addr + mockw::off::kPM_Count, 1u);
            icefeather::WorldHudFrameSnapshot s3 = solo_snap;
            r.ReadFrame(s3, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            const auto* ch_s3 = find_breakdown(s3, kHashCharger, nullptr);
            IF_CHECK(ch_s3 != nullptr && ch_s3->total_kills == 1 && s3.kill_stats[p0_slot].heavy_kills == 1,
                     "E8 队友离队导致全队 sum 下降绝不可误清 P0 的 enemy_breakdown 与 heavy_kills");

            // 帧 4: 模拟 0 杀新队友入列 P1 槽位（pm_count 1 -> 2，P1 官分=0，sum 仍为 51）
            mockw::Put<std::int32_t>(dealer_val_addr[1], 0);
            mockw::Put<std::uint32_t>(pm_addr + mockw::off::kPM_Count, 2u);
            icefeather::WorldHudFrameSnapshot s4 = base_snap;
            s4.squad[w.p[2].slot] = icefeather::SquadMemberSnapshot{};
            s4.squad[w.p[3].slot] = icefeather::SquadMemberSnapshot{};
            s4.squad_count = 2;
            r.ReadFrame(s4, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            const auto* ch_s4 = find_breakdown(s4, kHashCharger, nullptr);
            IF_CHECK(ch_s4 != nullptr && ch_s4->total_kills == 1 && s4.kill_stats[p0_slot].heavy_kills == 1,
                     "E8 0 杀新队友入列顶替槽位绝不可误清 P0 的 enemy_breakdown 与 heavy_kills");

            // 帧 5: 仍在场全体玩家官分归 0（新开任务）-> 正确触发 ResetMissionKillTracking()
            mockw::Put<std::int32_t>(dealer_val_addr[0], 0);
            mockw::Put<std::int32_t>(dealer_val_addr[1], 0);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 0u);
            icefeather::WorldHudFrameSnapshot s5 = s4;
            r.ReadFrame(s5, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            IF_CHECK(s5.enemy_breakdown_count == 0 && s5.kill_stats[p0_slot].heavy_kills == 0,
                     "E8 全员在场官分归 0 时应正确触发 ResetMissionKillTracking() 清空明细 (rows=%d, heavy=%d)",
                     s5.enemy_breakdown_count, s5.kill_stats[p0_slot].heavy_kills);
            j.Restore();
        }
    }

    // ------------------------------------------------------------------------
    // E8-B (Option A 回归): 不经过人数下降，同帧直接顶替 P1 为 0 杀新队友（sum: >0 -> 0）绝不误清明细
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        std::uintptr_t hp = 0, desc_arr = 0, rt_arr = 0, ext_arr = 0, desc_pool = 0;
        const std::uintptr_t pm_sub = h.Alloc(0x1000u, 16);
        const std::uintptr_t lu_sub = h.Alloc(mockw::off::kLU_Size, 4096);
        const std::uintptr_t sc_sub = h.Alloc(mockw::off::kSC_Records + mockw::off::kSC_Stride * 4u + 0x100u, 4096);
        const std::uintptr_t pd0    = h.Alloc(24u, 8);
        const std::uintptr_t pd1    = h.Alloc(24u, 8);
        const std::uintptr_t pd1_new = h.Alloc(24u, 8);
        const std::uintptr_t d0_blk = h.Alloc(64u * 0x148u, 16);
        const std::uintptr_t d1_blk = h.Alloc(64u * 0x148u, 16);
        if (pm_sub && lu_sub && sc_sub && pd0 && pd1 && pd1_new && d0_blk && d1_blk &&
            alloc_mock_health(8u, true, hp, desc_arr, rt_arr, ext_arr, desc_pool)) {
            constexpr std::uint32_t kP0Eid     = 0x00018100u;
            constexpr std::uint32_t kP1OldEid  = 0x00018101u;
            constexpr std::uint32_t kP1NewEid  = 0x00018999u;
            constexpr std::uint64_t kP0Peer    = 0x0110000100B00001ULL;
            constexpr std::uint64_t kP1OldPeer = 0x0110000100B00002ULL;
            constexpr std::uint64_t kP1NewPeer = 0x0110000100B09999ULL;
            const std::int32_t      p1_slot    = static_cast<std::int32_t>(w.p[1].slot);

            mockw::PutDescriptor(pd0,     0xCCCC000000000000ULL, kP0Eid,    0u, 32767u, 1u);
            mockw::PutDescriptor(pd1,     0xCCCC000000000000ULL, kP1OldEid, 0u, 32767u, 1u);
            mockw::PutDescriptor(pd1_new, 0xCCCC000000000000ULL, kP1NewEid, 0u, 32767u, 1u);

            mockw::Put<std::uint32_t>(pm_sub + mockw::off::kPM_Count, 2u);
            mockw::Put<std::uint64_t>(pm_sub + mockw::off::kPM_Descriptors + 0u * 8u, pd0);
            mockw::Put<std::uint64_t>(pm_sub + mockw::off::kPM_Descriptors + 1u * 8u, pd1);
            mockw::Put<std::uint64_t>(pm_sub + mockw::off::kPM_Peers + 0u * mockw::off::kPM_PeerStride, kP0Peer);
            mockw::Put<std::uint64_t>(pm_sub + mockw::off::kPM_Peers + 1u * mockw::off::kPM_PeerStride, kP1OldPeer);

            mockw::Put<std::uint64_t>(lu_sub + mockw::off::kLU_LocalPeer, kP0Peer);
            mockw::Put<std::uint32_t>(lu_sub + mockw::off::kLU_SlotCount, 2u);
            mockw::Put<std::uint64_t>(lu_sub + mockw::off::kLU_SlotRows + 0u * 0x20u, kP0Peer);
            mockw::Put<std::uint32_t>(lu_sub + mockw::off::kLU_SlotRows + 0u * 0x20u + 0x14u, static_cast<std::uint32_t>(p0_slot));
            mockw::Put<std::uint64_t>(lu_sub + mockw::off::kLU_SlotRows + 1u * 0x20u, kP1OldPeer);
            mockw::Put<std::uint32_t>(lu_sub + mockw::off::kLU_SlotRows + 1u * 0x20u + 0x14u, static_cast<std::uint32_t>(p1_slot));

            // ScoreManager: P0=0 杀, P1(旧)=50 杀
            const std::uintptr_t rec0 = sc_sub + mockw::off::kSC_Records + 0u * mockw::off::kSC_Stride;
            const std::uintptr_t rec1 = sc_sub + mockw::off::kSC_Records + 1u * mockw::off::kSC_Stride;
            mockw::BuildHashMap(h, rec0, {{mockw::kScoreKills, 0u}, {mockw::kScoreDeaths, 0u}, {mockw::kScoreTeamKills, 0u}}, 16, mockw::kDefaultMult, 20u);
            mockw::BuildHashMap(h, rec1, {{mockw::kScoreKills, 0u}, {mockw::kScoreDeaths, 0u}, {mockw::kScoreTeamKills, 0u}}, 16, mockw::kDefaultMult, 20u);
            mockw::Put<std::uint64_t>(d0_blk + 0u, 0xBEEF0001ULL);
            mockw::Put<std::uint32_t>(d0_blk + 8u, mockw::kScoreKills);
            mockw::Put<std::int32_t>(d0_blk + 12u, 0);
            mockw::Put<std::uint64_t>(rec0 + 0x18u, d0_blk);
            mockw::Put<std::uint64_t>(d1_blk + 0u, 0xBEEF0002ULL);
            mockw::Put<std::uint32_t>(d1_blk + 8u, mockw::kScoreKills);
            mockw::Put<std::int32_t>(d1_blk + 12u, 50);
            mockw::Put<std::uint64_t>(rec1 + 0x18u, d1_blk);
            mockw::BuildHashMap(h, sc_sub + mockw::off::kSC_Map, {{kP0Eid, 0u}, {kP1OldEid, 1u}}, 16);

            constexpr std::uint32_t kE8bChargerEid0 = 0x00091085u;
            constexpr std::uint32_t kE8bChargerEid1 = 0x00091086u;
            put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 0u,
                          kHashCharger, kE8bChargerEid0, kNearUnitRef, 1500, 0u, 1500);
            put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 1u,
                          kHashCharger, kE8bChargerEid1, kNearUnitRef, 1500, 0u, 1500);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 2u);

            icefeather::WorldHudFrameSnapshot snap2p = base_snap;
            snap2p.squad[w.p[2].slot] = icefeather::SquadMemberSnapshot{};
            snap2p.squad[w.p[3].slot] = icefeather::SquadMemberSnapshot{};
            snap2p.squad_count = 2;
            snap2p.squad[p0_slot].peer_id = kP0Peer;
            snap2p.squad[p1_slot].peer_id = kP1OldPeer;

            mockw::Journal j;
            j.Write64(g.base() + mockw::kRva_PlayerManager, pm_sub);
            j.Write64(g.base() + mockw::kRva_LocalUser, lu_sub);
            j.Write64(g.base() + mockw::kRva_ScoreManager, sc_sub);
            j.Write64(g.base() + mockw::kRva_Health, hp);
            j.Write64(g.base() + kRvaCorpse, 0ULL);

            icefeather::WorldEnemiesReader r;
            // 帧 1: 建基线 P0=0, P1(旧)=50 (sum=50)
            icefeather::WorldHudFrameSnapshot s1 = snap2p;
            r.ReadFrame(s1, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            // 帧 2: P0 与 P1(旧) 各击杀 1 只强袭虫 (P0: 0->1, P1: 50->51, sum=52)
            mockw::Put<std::int32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 0);
            mockw::Put<std::uint32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);
            mockw::Put<std::int32_t>(rt_arr + 1u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 0);
            mockw::Put<std::uint32_t>(rt_arr + 1u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);
            mockw::Put<std::int32_t>(d0_blk + 12u, 1);
            mockw::Put<std::int32_t>(d1_blk + 12u, 51);
            icefeather::WorldHudFrameSnapshot s2 = snap2p;
            r.ReadFrame(s2, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            const auto* ch_s2 = find_breakdown(s2, kHashCharger, nullptr);
            IF_CHECK(ch_s2 != nullptr && ch_s2->total_kills == 2 &&
                         s2.kill_stats[p0_slot].heavy_kills == 1 &&
                         s2.kill_stats[p1_slot].heavy_kills == 1,
                     "E8-B 前置条件：P0 与 P1 各击杀 1 只强袭虫应记入 enemy_breakdown 与 heavy_kills==1");

            // 帧 3: 不经过 pm_count 下降，直接同帧把 P1 槽位 peer_id/p_eid/ScoreEntityMap 换为 0 杀新队友（sum: 52 -> 1）
            mockw::Put<std::uint64_t>(pm_sub + mockw::off::kPM_Descriptors + 1u * 8u, pd1_new);
            mockw::Put<std::uint64_t>(pm_sub + mockw::off::kPM_Peers + 1u * mockw::off::kPM_PeerStride, kP1NewPeer);
            mockw::Put<std::uint64_t>(lu_sub + mockw::off::kLU_SlotRows + 1u * 0x20u, kP1NewPeer);
            mockw::Put<std::int32_t>(d1_blk + 12u, 0);
            mockw::BuildHashMap(h, sc_sub + mockw::off::kSC_Map, {{kP0Eid, 0u}, {kP1NewEid, 1u}}, 16);

            icefeather::WorldHudFrameSnapshot s3 = snap2p;
            s3.squad[p1_slot].peer_id = kP1NewPeer;
            r.ReadFrame(s3, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            const auto* ch_s3 = find_breakdown(s3, kHashCharger, nullptr);
            IF_CHECK(ch_s3 != nullptr && ch_s3->total_kills == 1 &&
                         ch_s3->slot_kills[p0_slot] == 1 &&
                         ch_s3->slot_kills[p1_slot] == 0 &&
                         s3.kill_stats[p0_slot].heavy_kills == 1 &&
                         s3.kill_stats[p1_slot].heavy_kills == 0 &&
                         s3.kill_stats[p1_slot].top_heavies[0].count == 0,
                     "E8-B 同槽位无降人直接顶替 0 杀新队友时必须仅清空换人槽 P1 并保留本机 P0 明细 (ch=%d, p0_k=%d, p1_k=%d, p1_top=%d)",
                     ch_s3 ? ch_s3->total_kills : -1,
                     ch_s3 ? ch_s3->slot_kills[p0_slot] : -1,
                     ch_s3 ? ch_s3->slot_kills[p1_slot] : -1,
                     s3.kill_stats[p1_slot].top_heavies[0].count);
            j.Restore();
        }
    }

    // ------------------------------------------------------------------------
    // E8-C (Option A 回归): update_kill_stats==false 帧挂起死亡期间整场官分归 0，立即重置且不漏判
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        std::uintptr_t hp = 0, desc_arr = 0, rt_arr = 0, ext_arr = 0, desc_pool = 0;
        const std::uintptr_t corpse_mgr  = h.Alloc(0x100u, 16);
        const std::uintptr_t corpse_rows = h.Alloc(4u * 0x48u, 16);
        const std::uintptr_t sc_sub      = h.Alloc(mockw::off::kSC_Records + mockw::off::kSC_Stride * 4u + 0x100u, 4096);
        std::uintptr_t dealer_val_addr[4]{};
        bool sc_ok = (sc_sub != 0u && pm_addr != 0u && corpse_mgr && corpse_rows);
        if (sc_ok) {
            mockw::KV sc_kv;
            const std::int32_t init_kills[4] = {50, 80, 0, 0};
            for (std::uint32_t i = 0; i < 2u; ++i) {
                const std::uintptr_t rec = sc_sub + mockw::off::kSC_Records + i * mockw::off::kSC_Stride;
                mockw::BuildHashMap(h, rec, {{mockw::kScoreKills, 0u}, {mockw::kScoreDeaths, 0u}, {mockw::kScoreTeamKills, 0u}},
                                    16, mockw::kDefaultMult, 20u);
                const std::uintptr_t dealers = h.Alloc(64u * 0x148u, 16);
                if (!dealers) { sc_ok = false; break; }
                mockw::Put<std::uint64_t>(dealers + 0u, 0xF00D0001ULL + i);
                mockw::Put<std::uint32_t>(dealers + 8u, mockw::kScoreKills);
                mockw::Put<std::int32_t>(dealers + 12u, init_kills[i]);
                dealer_val_addr[i] = dealers + 12u;
                mockw::Put<std::uint64_t>(rec + 0x18u, dealers);
                sc_kv.emplace_back(w.p[i].player_entity, i);
            }
            if (sc_ok) {
                mockw::BuildHashMap(h, sc_sub + mockw::off::kSC_Map, sc_kv, 16);
            }
        }

        if (sc_ok && alloc_mock_health(8u, true, hp, desc_arr, rt_arr, ext_arr, desc_pool)) {
            constexpr std::uint32_t kE8cChargerEid = 0x00091088u;
            constexpr std::uint32_t kE8cHunterEid  = 0x00091089u;
            put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 0u,
                          kHashCharger, kE8cChargerEid, kNearUnitRef, 1500, 0u, 1500);
            put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 1u,
                          kHashHunter,  kE8cHunterEid,  kMidUnitRef,  160,  0u, 160);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 2u);
            mockw::Put<std::uint32_t>(corpse_mgr + 0x18u, 0u);
            mockw::Put<std::uint64_t>(corpse_mgr + 0x48u, corpse_rows);

            icefeather::WorldHudFrameSnapshot snap2p = base_snap;
            snap2p.squad[w.p[2].slot] = icefeather::SquadMemberSnapshot{};
            snap2p.squad[w.p[3].slot] = icefeather::SquadMemberSnapshot{};
            snap2p.squad_count = 2;

            mockw::Journal j;
            j.Write32(pm_addr + mockw::off::kPM_Count, 2u);
            j.Write64(g.base() + mockw::kRva_ScoreManager, sc_sub);
            j.Write64(g.base() + mockw::kRva_Health, hp);
            j.Write64(g.base() + kRvaCorpse, corpse_mgr);

            icefeather::WorldEnemiesReader r;
            // 帧 1: 建基线 + 两敌存活
            icefeather::WorldHudFrameSnapshot s1 = snap2p;
            r.ReadFrame(s1, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            // 帧 2: P0 击杀强袭虫记入明细
            mockw::Put<std::int32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 0);
            mockw::Put<std::uint32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);
            mockw::Put<std::int32_t>(dealer_val_addr[0], 51);
            icefeather::WorldHudFrameSnapshot s2 = snap2p;
            r.ReadFrame(s2, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            IF_CHECK(find_breakdown(s2, kHashCharger, nullptr) != nullptr &&
                         find_breakdown(s2, kHashCharger, nullptr)->total_kills == 1 &&
                         s2.kill_stats[p0_slot].heavy_kills == 1,
                     "E8-C 前置条件：P0 击杀强袭虫应记入明细");

            // 帧 3: 追猎虫满血近距消失进入 pending_（未结算）
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 0u);
            icefeather::WorldHudFrameSnapshot s3 = snap2p;
            r.ReadFrame(s3, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            // 帧 4: 在 update_kill_stats == false 帧上同身份在线玩家官分全归 0 -> 须立刻由 ResolvePendingDeaths 触发重置
            mockw::Put<std::int32_t>(dealer_val_addr[0], 0);
            mockw::Put<std::int32_t>(dealer_val_addr[1], 0);
            icefeather::WorldHudFrameSnapshot s4 = snap2p;
            r.ReadFrame(s4, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, /*update_kill_stats=*/false);
            IF_CHECK(s4.enemy_breakdown_count == 0 && s4.kill_stats[p0_slot].heavy_kills == 0,
                     "E8-C update_kill_stats==false 帧挂起期间官分归 0 必须立即触发重置 (rows=%d, heavy=%d)",
                     s4.enemy_breakdown_count, s4.kill_stats[p0_slot].heavy_kills);

            // 帧 5: 后续 update_kill_stats == true 帧继续保持 0（无残留、无漏判）
            icefeather::WorldHudFrameSnapshot s5 = snap2p;
            r.ReadFrame(s5, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, /*update_kill_stats=*/true);
            IF_CHECK(s5.enemy_breakdown_count == 0 && s5.kill_stats[p0_slot].heavy_kills == 0,
                     "E8-C 重置后后续 update_kill_stats==true 帧必须继续保持 0 (rows=%d, heavy=%d)",
                     s5.enemy_breakdown_count, s5.kill_stats[p0_slot].heavy_kills);
            j.Restore();
        }
    }

    // ------------------------------------------------------------------------
    // E8-D (最后封口回归): 单人局 ReadOfficialStats 部分计分读取失败（坏哈希表头/坏 dealers 指针）绝不误清明细
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        std::uintptr_t hp = 0, desc_arr = 0, rt_arr = 0, ext_arr = 0, desc_pool = 0;
        const std::uintptr_t sc_sub  = h.Alloc(mockw::off::kSC_Records + mockw::off::kSC_Stride * 4u + 0x100u, 4096);
        const std::uintptr_t dealers = h.Alloc(64u * 0x148u, 16);
        if (sc_sub && dealers && pm_addr != 0u &&
            alloc_mock_health(8u, true, hp, desc_arr, rt_arr, ext_arr, desc_pool)) {
            const std::uintptr_t rec0 = sc_sub + mockw::off::kSC_Records;
            mockw::BuildHashMap(h, rec0,
                                {{mockw::kScoreKills, 0u}, {mockw::kScoreDeaths, 0u}, {mockw::kScoreTeamKills, 0u}},
                                16, mockw::kDefaultMult, 20u);
            mockw::Put<std::uint64_t>(dealers + 0u, 0xD00D0001ULL);
            mockw::Put<std::uint32_t>(dealers + 8u, mockw::kScoreKills);
            mockw::Put<std::int32_t>(dealers + 12u, 50);
            mockw::Put<std::uint64_t>(rec0 + 0x18u, dealers);
            mockw::BuildHashMap(h, sc_sub + mockw::off::kSC_Map, {{w.p[0].player_entity, 0u}}, 16);

            constexpr std::uint32_t kE8dChargerEid = 0x00091090u;
            put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 0u,
                          kHashCharger, kE8dChargerEid, kNearUnitRef, 1500, 0u, 1500);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 1u);

            mockw::Journal j;
            j.Write32(pm_addr + mockw::off::kPM_Count, 1u);
            j.Write64(g.base() + mockw::kRva_ScoreManager, sc_sub);
            j.Write64(g.base() + mockw::kRva_Health, hp);
            j.Write64(g.base() + kRvaCorpse, 0ULL);

            icefeather::WorldEnemiesReader r;
            // 帧 1: 建基线 (P0=50)
            icefeather::WorldHudFrameSnapshot s1 = solo_snap;
            r.ReadFrame(s1, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            // 帧 2: P0 击杀强袭虫，官分 50 -> 51
            mockw::Put<std::int32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 0);
            mockw::Put<std::uint32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);
            mockw::Put<std::int32_t>(dealers + 12u, 51);
            icefeather::WorldHudFrameSnapshot s2 = solo_snap;
            r.ReadFrame(s2, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            IF_CHECK(find_breakdown(s2, kHashCharger, nullptr) != nullptr &&
                         find_breakdown(s2, kHashCharger, nullptr)->total_kills == 1 &&
                         s2.kill_stats[p0_slot].heavy_kills == 1,
                     "E8-D 前置条件：1P 强袭虫击杀应记入 enemy_breakdown 与 heavy_kills==1");

            // 帧 3: ScoreManager/kScoreEntityMap 完好，但破坏 P0 计分哈希表头 (cap=0) 且 dealers=0xDEADu
            const std::uint32_t saved_cap = mockw::Get<std::uint32_t>(rec0 + 0x08u);
            mockw::Put<std::uint32_t>(rec0 + 0x08u, 0u);
            mockw::Put<std::uint64_t>(rec0 + 0x18u, 0xDEADULL);
            icefeather::WorldHudFrameSnapshot s3 = solo_snap;
            r.ReadFrame(s3, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            IF_CHECK(find_breakdown(s3, kHashCharger, nullptr) != nullptr &&
                         find_breakdown(s3, kHashCharger, nullptr)->total_kills == 1 &&
                         s3.kill_stats[p0_slot].heavy_kills == 1,
                     "E8-D 坏计分哈希表头 + 坏 dealers 指针绝不可误清明细与 heavy_kills");

            // 帧 4: 恢复计分哈希表头正常，仅保留 dealers=0xDEADu 无效地址 -> 依然必须拒绝采信伪 0 分
            mockw::Put<std::uint32_t>(rec0 + 0x08u, saved_cap);
            mockw::Put<std::uint64_t>(rec0 + 0x18u, 0xDEADULL);
            icefeather::WorldHudFrameSnapshot s4 = solo_snap;
            r.ReadFrame(s4, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            IF_CHECK(find_breakdown(s4, kHashCharger, nullptr) != nullptr &&
                         find_breakdown(s4, kHashCharger, nullptr)->total_kills == 1 &&
                         s4.kill_stats[p0_slot].heavy_kills == 1,
                     "E8-D 仅 dealers=0xDEADu 读取失败时绝不可误清明细与 heavy_kills");

            // 帧 5: 恢复有效 dealers 并真把 P0 官分清 0 -> 真实整场重置仍正常触发
            mockw::Put<std::uint64_t>(rec0 + 0x18u, dealers);
            mockw::Put<std::int32_t>(dealers + 12u, 0);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 0u);
            icefeather::WorldHudFrameSnapshot s5 = solo_snap;
            r.ReadFrame(s5, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            IF_CHECK(s5.enemy_breakdown_count == 0 && s5.kill_stats[p0_slot].heavy_kills == 0,
                     "E8-D 恢复完好计分并真实归 0 时应正常触发 ResetMissionKillTracking (rows=%d, heavy=%d)",
                     s5.enemy_breakdown_count, s5.kill_stats[p0_slot].heavy_kills);
            j.Restore();
        }
    }

    // ------------------------------------------------------------------------
    // E8-E (终审封口回归): 2P 局面 P0=51 单槽读失败而 P1=0 可读，保留上帧有效分防误抹；
    //                     下帧 P0=0/P1=0 真重置必立即触发 ResetMissionKillTracking
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        std::uintptr_t hp = 0, desc_arr = 0, rt_arr = 0, ext_arr = 0, desc_pool = 0;
        const std::uintptr_t sc_sub = h.Alloc(mockw::off::kSC_Records + mockw::off::kSC_Stride * 4u + 0x100u, 4096);
        const std::uintptr_t d0_blk = h.Alloc(64u * 0x148u, 16);
        const std::uintptr_t d1_blk = h.Alloc(64u * 0x148u, 16);
        if (sc_sub && d0_blk && d1_blk && pm_addr != 0u &&
            alloc_mock_health(8u, true, hp, desc_arr, rt_arr, ext_arr, desc_pool)) {
            const std::uintptr_t rec0 = sc_sub + mockw::off::kSC_Records + 0u * mockw::off::kSC_Stride;
            const std::uintptr_t rec1 = sc_sub + mockw::off::kSC_Records + 1u * mockw::off::kSC_Stride;
            mockw::BuildHashMap(h, rec0,
                                {{mockw::kScoreKills, 0u}, {mockw::kScoreDeaths, 0u}, {mockw::kScoreTeamKills, 0u}},
                                16, mockw::kDefaultMult, 20u);
            mockw::BuildHashMap(h, rec1,
                                {{mockw::kScoreKills, 0u}, {mockw::kScoreDeaths, 0u}, {mockw::kScoreTeamKills, 0u}},
                                16, mockw::kDefaultMult, 20u);
            mockw::Put<std::uint64_t>(d0_blk + 0u, 0xE8E00001ULL);
            mockw::Put<std::uint32_t>(d0_blk + 8u, mockw::kScoreKills);
            mockw::Put<std::int32_t>(d0_blk + 12u, 50);
            mockw::Put<std::uint64_t>(rec0 + 0x18u, d0_blk);

            mockw::Put<std::uint64_t>(d1_blk + 0u, 0xE8E00002ULL);
            mockw::Put<std::uint32_t>(d1_blk + 8u, mockw::kScoreKills);
            mockw::Put<std::int32_t>(d1_blk + 12u, 0);
            mockw::Put<std::uint64_t>(rec1 + 0x18u, d1_blk);

            mockw::BuildHashMap(h, sc_sub + mockw::off::kSC_Map,
                                {{w.p[0].player_entity, 0u}, {w.p[1].player_entity, 1u}}, 16);

            constexpr std::uint32_t kE8eChargerEid = 0x00091095u;
            put_enemy_row(desc_arr, rt_arr, ext_arr, desc_pool, 0u,
                          kHashCharger, kE8eChargerEid, kNearUnitRef, 1500, 0u, 1500);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 1u);

            icefeather::WorldHudFrameSnapshot snap2p = base_snap;
            snap2p.squad[w.p[2].slot] = icefeather::SquadMemberSnapshot{};
            snap2p.squad[w.p[3].slot] = icefeather::SquadMemberSnapshot{};
            snap2p.squad_count = 2;

            mockw::Journal j;
            j.Write32(pm_addr + mockw::off::kPM_Count, 2u);
            j.Write64(g.base() + mockw::kRva_ScoreManager, sc_sub);
            j.Write64(g.base() + mockw::kRva_Health, hp);
            j.Write64(g.base() + kRvaCorpse, 0ULL);

            icefeather::WorldEnemiesReader r;
            // 帧 1: 建基线 (P0=50, P1=0) + 强袭虫存活
            icefeather::WorldHudFrameSnapshot s1 = snap2p;
            r.ReadFrame(s1, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            // 帧 2: P0 击杀强袭虫 (P0=51, P1=0)
            mockw::Put<std::int32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 0);
            mockw::Put<std::uint32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);
            mockw::Put<std::int32_t>(d0_blk + 12u, 51);
            icefeather::WorldHudFrameSnapshot s2 = snap2p;
            r.ReadFrame(s2, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            IF_CHECK(find_breakdown(s2, kHashCharger, nullptr) != nullptr &&
                         find_breakdown(s2, kHashCharger, nullptr)->total_kills == 1 &&
                         s2.kill_stats[p0_slot].heavy_kills == 1,
                     "E8-E 前置条件：2P 局面 P0 击杀强袭虫应记入 enemy_breakdown 与 heavy_kills==1");

            // 帧 3: 保持 P1=0 完好可读，仅破坏 P0 计分哈希表 (cap=0) 并置 P0 dealers=0xDEADu -> 明细与重甲数完整保留
            const std::uint32_t saved_cap = mockw::Get<std::uint32_t>(rec0 + 0x08u);
            mockw::Put<std::uint32_t>(rec0 + 0x08u, 0u);
            mockw::Put<std::uint64_t>(rec0 + 0x18u, 0xDEADULL);
            icefeather::WorldHudFrameSnapshot s3 = snap2p;
            r.ReadFrame(s3, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            IF_CHECK(find_breakdown(s3, kHashCharger, nullptr) != nullptr &&
                         find_breakdown(s3, kHashCharger, nullptr)->total_kills == 1 &&
                         s3.kill_stats[p0_slot].heavy_kills == 1,
                     "E8-E 2P 仅 P0 单槽读失败而 P1=0 可读时必须保留明细与 heavy_kills");

            // 帧 4: 恢复 P0 计分表并将 P0、P1 官方击杀均设为 0 -> 立即触发整场重置
            mockw::Put<std::uint32_t>(rec0 + 0x08u, saved_cap);
            mockw::Put<std::uint64_t>(rec0 + 0x18u, d0_blk);
            mockw::Put<std::int32_t>(d0_blk + 12u, 0);
            mockw::Put<std::int32_t>(d1_blk + 12u, 0);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 0u);
            icefeather::WorldHudFrameSnapshot s4 = snap2p;
            r.ReadFrame(s4, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            IF_CHECK(s4.enemy_breakdown_count == 0 && s4.kill_stats[p0_slot].heavy_kills == 0,
                     "E8-E 恢复 P0 后 P0=0/P1=0 真重置必须立即触发清零 (rows=%d, heavy=%d)",
                     s4.enemy_breakdown_count, s4.kill_stats[p0_slot].heavy_kills);
            j.Restore();
        }
    }
#endif
    std::printf("  用例 E/F 详细敌种击杀明细全链路回归测试 (E1..E8E) 完毕！\n");
}

// ----------------------------------------------------------------------------
// 用例 G：Bug #1 / Bug #2 与 01–06 全模块审计修补专项回归测试
// ----------------------------------------------------------------------------
void CaseG_Bug1Bug2AndFullAuditRegression(AllPipeline& pipe, mockw::MockGame& g, const mockw::ExpectedWorld& w) {
    std::printf("\n[用例 G] Bug #1 / Bug #2 与 01–06 全模块审计修补专项回归测试 (G1..G9)\n");
    g_stage.store("G-Bug1Bug2全审计回归");
    pipe.ResetAll();
    icefeather::SetMockGameDllBaseForTesting(g.base(), true);
#if IF_TEST_HAS_SQUAD
    icefeather::SquadReader::SetMockExeBaseForTesting(g.exe_base());
#endif
#if IF_TEST_HAS_ENEMIES
    icefeather::WorldEnemiesReader::SetMockExeBaseForTesting(g.exe_base());
#endif

    mockw::Arena& h = g.heap();
    const std::int32_t p0_slot = static_cast<std::int32_t>(w.p[0].slot);
    const std::int32_t p1_slot = static_cast<std::int32_t>(w.p[1].slot);

#if IF_TEST_HAS_SQUAD
    // ------------------------------------------------------------------------
    // G1: SquadReader 专项回归
    //   - 针剂/手雷读取失败保持 -1（绝不为假 0）
    //   - 普通星球 InMission (MainContext+0xAC29C==4) 不被 FRUI 误拦
    //   - world_pos_valid 真实可读性校验（UnitStorage 失败时 world_pos_valid == false）
    //   - 同 world_ptr 单帧偶发读 0 人 <=400ms 宽限保活，切世界立即清空
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        pipe.ResetAll();

        // G1-a: 普通星球 InMission 下即便 mock FRUI=1，IsFiringRangeUiOpen 与 IsInPauseOrModMenu 均必须为 false
        icefeather::SquadReader::SetMockFiringRangeUiOpenForTesting(1);
        const auto phase_real = icefeather::SquadReader::ReadGamePhase();
        const bool frui_in_mission = icefeather::SquadReader::IsFiringRangeUiOpen();
        const bool pause_in_mission = icefeather::SquadReader::IsInPauseOrModMenu(phase_real);
        icefeather::SquadReader::SetMockFiringRangeUiOpenForTesting(-1);
        IF_CHECK(phase_real == icefeather::GamePhase::InMission && !frui_in_mission && !pause_in_mission,
                 "G1-a 普通星球 InMission 绝不可被 FRUI 误拦截 (phase=%d, frui=%d, pause=%d)",
                 static_cast<int>(phase_real), frui_in_mission ? 1 : 0, pause_in_mission ? 1 : 0);

        // G1-b: 针剂/手雷读取失败时保持 stims == -1, grenades == -1
        const std::uintptr_t inv = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_Inventory);
        if (inv != 0u) {
            mockw::Journal j;
            j.Write64(inv + mockw::off::kINV_Counts, 0xDEAD0000ULL);
            icefeather::WorldHudFrameSnapshot s_bad_sup{};
            icefeather::SquadReader::ReadSquadSnapshot(s_bad_sup, false);
            j.Restore();

            const auto& m0 = s_bad_sup.squad[p0_slot];
            IF_CHECK(m0.valid && m0.stims == -1 && m0.grenades == -1,
                     "G1-b 针剂/手雷读取失败必须保持 -1 而非假 0 (stims=%d, grenades=%d)",
                     m0.stims, m0.grenades);
            IF_CHECK(m0.world_pos_valid,
                     "G1-c 正常 UnitStorage 下 world_pos_valid 必须为 true");
        }

        // G1-c: 破坏 UnitStorage 使 ResolveUnitWorldPosition 失败 -> world_pos_valid 必须为 false
        {
            mockw::Journal j;
            j.Write64(g.exe_base() + mockw::kExeRva_UnitStorage, 0ULL);
            pipe.ResetAll();
            icefeather::WorldHudFrameSnapshot s_no_pos{};
            icefeather::SquadReader::ReadSquadSnapshot(s_no_pos, false);
            j.Restore();

            const auto& m0 = s_no_pos.squad[p0_slot];
            IF_CHECK(m0.valid && !m0.world_pos_valid,
                     "G1-c UnitStorage 读坐标失败时 world_pos_valid 必须为 false");
        }

        // G1-d: 同有效 world_ptr 在 InMission 单帧偶发读 0 人 -> <=400ms 宽限期内保活上一帧小队，切世界立即清空
        const std::uintptr_t pm = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_PlayerManager);
        if (pm != 0u) {
            pipe.ResetAll();
            icefeather::WorldHudFrameSnapshot s_keep{};
            icefeather::SquadReader::ReadSquadSnapshot(s_keep, false);
            IF_CHECK(s_keep.squad_count == 4 && s_keep.world_ptr != 0u,
                     "G1-d 首帧应读出 4 人且 world_ptr != 0 (cnt=%d)", s_keep.squad_count);

            mockw::Journal j;
            j.Write32(pm + mockw::off::kPM_Count, 0u); // 单帧竞态读出 0 人
            icefeather::SquadReader::ReadSquadSnapshot(s_keep, false);
            IF_CHECK(s_keep.squad_count == 4 && s_keep.squad[p0_slot].valid,
                     "G1-d 同 world_ptr 瞬态读 0 人应在宽限期内保活 4 人小队 (cnt=%d)", s_keep.squad_count);

            // 切换 world_ptr -> 必须立即清空
            j.Write64(g.base() + mockw::kRva_GameWorldMaster, s_keep.world_ptr + 0x1000u);
            icefeather::SquadReader::ReadSquadSnapshot(s_keep, false);
            IF_CHECK(s_keep.squad_count == 0,
                     "G1-d 切换 world_ptr 且无成员时必须立即清空小队缓存 (cnt=%d)", s_keep.squad_count);
            j.Restore();
            pipe.ResetAll();
        }
    }
#endif

#if IF_TEST_HAS_EQUIP && IF_TEST_HAS_SQUAD
    // ------------------------------------------------------------------------
    // G2: EquipmentReader 专项回归
    //   - 背包 + 支援武器组合读取、entity_id 与 deposit_valid 准确写入
    //   - C4 引爆器校验背包类型（背负 B-1 补给包绝不误读 Deposit 到 C4 引爆器）
    //   - Deposit 读失败时 charges_current == -1 且 deposit_valid == false
    //   - 单槽瞬态失败 <=400ms 保活 vs entity_id == 0 丢弃立即清零
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        pipe.ResetAll();
        const auto s_ok = pipe.Step();
        const auto& m0 = s_ok.squad[p0_slot];
        const auto& m1 = s_ok.squad[p1_slot];

        // G2-a: 同时穿戴背包+支援武器组合读取 + entity_id / deposit_valid
        IF_CHECK(m0.backpack.valid && m0.support.valid &&
                     m0.backpack.deposit_valid && m0.backpack.entity_id == w.p[0].backpack &&
                     m0.backpack.charges_current == 3 && m0.support.rounds_in_mag == 3,
                 "G2-a P0 C4背包+引爆器组合: pack_valid=%d sup_valid=%d dep_valid=%d eid=0x%X charges=%d",
                 m0.backpack.valid ? 1 : 0, m0.support.valid ? 1 : 0,
                 m0.backpack.deposit_valid ? 1 : 0, m0.backpack.entity_id, m0.backpack.charges_current);
        IF_CHECK(m1.backpack.valid && m1.support.valid &&
                     m1.backpack.deposit_valid && m1.backpack.entity_id == w.p[1].backpack &&
                     m1.backpack.charges_current == 4,
                 "G2-a P1 补给包+支援武器组合: dep_valid=%d eid=0x%X charges=%d",
                 m1.backpack.deposit_valid ? 1 : 0, m1.backpack.entity_id, m1.backpack.charges_current);

        // G2-b: C4 引爆器配非 C4 背包（如 P1 的 B-1 补给包 w.p[1].backpack，4/4 格）绝不误读 Deposit
        {
            icefeather::WeaponSlotSnapshot c4_with_supply{};
            const bool c4_ok = icefeather::EquipmentReader::ReadWeaponEntity(
                w.p[0].support, w.p[1].backpack /* B-1 补给包而非 C4 包 */, 3u, c4_with_supply);
            IF_CHECK(c4_ok && c4_with_supply.valid &&
                         c4_with_supply.item_hash == mockw::kTypeC4Detonator &&
                         c4_with_supply.rounds_in_mag == 0 &&
                         c4_with_supply.mag_capacity == 0 &&
                         c4_with_supply.spare_mags == 0,
                     "G2-b C4引爆器配 B-1 补给包绝不可误读补给包格数 (rounds=%d, cap=%d, spares=%d)",
                     c4_with_supply.rounds_in_mag, c4_with_supply.mag_capacity, c4_with_supply.spare_mags);

            // [Aud-A #3] GR-8 无后坐力炮 (0x9F80D67A12A7E40FULL) 配 B-1 补给包 (4 格) 绝不可将 4 箱补给当成火箭弹备弹！
            //            而配 GR-8 专属弹药背包 (0x96DFC6542AA22980ULL) 时应准确读出 spare_mags == 4
            const std::uintptr_t es = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_EntitySystemRoot);
            if (es != 0u) {
                // P3 的 sup_slot = 18 (已挂载在 WeaponMagazine 且 spares=0)，P1 的 pack_slot = 9 (B-1 补给包 Deposit=4/4)
                const std::uintptr_t p3_sup_desc  = es + mockw::off::kES_Descriptors + 18u * 24u;
                const std::uintptr_t p1_pack_desc = es + mockw::off::kES_Descriptors + 9u * 24u;
                mockw::Journal j_gr8;
                j_gr8.Write64(p3_sup_desc + 0u, 0x9F80D67A12A7E40FULL); // GR-8 无后坐力炮
                icefeather::WeaponSlotSnapshot gr8_with_b1{};
                const bool ok_b1 = icefeather::EquipmentReader::ReadWeaponEntity(
                    w.p[3].support, w.p[1].backpack /* B-1 补给包 (4/4) */, 3u, gr8_with_b1);

                j_gr8.Write64(p1_pack_desc + 0u, 0x96DFC6542AA22980ULL); // GR-8 专属无后坐力弹药包
                icefeather::WeaponSlotSnapshot gr8_with_rr{};
                const bool ok_rr = icefeather::EquipmentReader::ReadWeaponEntity(
                    w.p[3].support, w.p[1].backpack /* GR-8 弹药包 (4/4) */, 3u, gr8_with_rr);
                j_gr8.Restore();

                IF_CHECK(ok_b1 && gr8_with_b1.valid && gr8_with_b1.spare_mags == 0 && gr8_with_b1.rounds_in_mag == 0 &&
                             ok_rr && gr8_with_rr.valid && gr8_with_rr.spare_mags == 4,
                         "G2-b [Aud-A #3] GR-8 配 B-1 补给包必须 spare_mags==0 (实际=%d)，配 GR-8 弹药包必须 spare_mags==4 (实际=%d)",
                         gr8_with_b1.spare_mags, gr8_with_rr.spare_mags);
            }
        }

        // G2-c: Deposit 读取失败（kDEP_Rows 置空）时，SupplyPack / C4Pack 必须返回 charges_current == -1 且 deposit_valid == false
        const std::uintptr_t dep = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_Deposit);
        if (dep != 0u) {
            mockw::Journal j;
            j.Write64(dep + mockw::off::kDEP_Rows, 0ULL);

            icefeather::BackpackSnapshot bad_c4{};
            icefeather::BackpackSnapshot bad_sup{};
            const bool r_c4  = icefeather::EquipmentReader::ReadBackpackEntity(w.p[0].backpack, bad_c4);
            const bool r_sup = icefeather::EquipmentReader::ReadBackpackEntity(w.p[1].backpack, bad_sup);
            j.Restore();

            IF_CHECK(r_c4 && bad_c4.valid && bad_c4.kind == icefeather::BackpackKind::C4Pack &&
                         !bad_c4.deposit_valid && bad_c4.charges_current == -1 &&
                         bad_c4.entity_id == w.p[0].backpack,
                     "G2-c C4包 Deposit 读失败必须返回 deposit_valid=false, charges_current=-1, entity_id=0x%X (实际 valid=%d, charges=%d)",
                     bad_c4.entity_id, bad_c4.deposit_valid ? 1 : 0, bad_c4.charges_current);
            IF_CHECK(r_sup && bad_sup.valid && bad_sup.kind == icefeather::BackpackKind::SupplyPack &&
                         !bad_sup.deposit_valid && bad_sup.charges_current == -1 &&
                         bad_sup.entity_id == w.p[1].backpack,
                     "G2-c 补给包 Deposit 读失败必须返回 deposit_valid=false, charges_current=-1, entity_id=0x%X (实际 valid=%d, charges=%d)",
                     bad_sup.entity_id, bad_sup.deposit_valid ? 1 : 0, bad_sup.charges_current);
        }

        // G2-d: 丢弃装备 (Inventory 槽位 entity_id == 0) 立即清零对应槽位，绝不残留旧缓存
        if (g.p3_inv_row_addr != 0u) {
            pipe.ResetAll();
            (void)pipe.Step(); // 建立 P3 装备缓存
            mockw::Journal j;
            j.Write32(g.p3_inv_row_addr + 8u,  0u); // 丢弃支援武器
            j.Write32(g.p3_inv_row_addr + 12u, 0u); // 丢弃背包
            icefeather::WorldHudFrameSnapshot s_drop{};
            icefeather::SquadReader::ReadSquadSnapshot(s_drop, false);
            icefeather::EquipmentReader::ReadSquadEquipment(s_drop, true);
            j.Restore();

            const auto& m3 = s_drop.squad[w.p[3].slot];
            IF_CHECK(!m3.support.valid && !m3.backpack.valid,
                     "G2-d 槽位 entity_id==0 丢弃时必须立即清零 support/backpack (sup=%d, pack=%d)",
                     m3.support.valid ? 1 : 0, m3.backpack.valid ? 1 : 0);
            pipe.ResetAll();
        }
    }
#endif

#if IF_TEST_HAS_TACTICAL && IF_TEST_HAS_ENEMIES && IF_TEST_HAS_SQUAD
    // ------------------------------------------------------------------------
    // G3 (Bug #2 专项回归):
    //   - 2 帧移动敌人 QScan 与缓存威胁测试：同一敌人从世界坐标 A 移动到坐标 B 时，
    //     qscan_targets 与 threats 的 world_pos 实时跟随移动而非钉死首次位置；
    //   - ResolveUnitWorldPosition 失败时绝不写出 (0,0,0)，超宽限后从追踪表剔除；
    //   - ResetWorldState() 切世界立即清空 QScan 追踪表。
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        pipe.ResetAll();

        constexpr std::uint32_t kHeavyUnitRef = (3u << 22) | 21u;
        const std::uint32_t     u_idx         = kHeavyUnitRef & 0x3FFFFFu;
        const std::uintptr_t    us            = mockw::Get<std::uint64_t>(g.exe_base() + mockw::kExeRva_UnitStorage);
        const std::uintptr_t    us_objs       = us ? mockw::Get<std::uint64_t>(us + mockw::off::kUS_Objects) : 0u;
        const std::uintptr_t    u_obj         = us_objs ? mockw::Get<std::uint64_t>(us_objs + u_idx * 8u) : 0u;
        const std::uintptr_t    u_pose        = u_obj ? mockw::Get<std::uint64_t>(u_obj + mockw::off::kUO_Poses) : 0u;

        if (u_pose != 0u && g.boss_desc_addr != 0u) {
            mockw::Journal j;
            // 将重型敌人描述符哈希设为已知重甲强袭虫 (0x1A7FCDFF98C664B0ULL)
            const std::uintptr_t es = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_EntitySystemRoot);
            const std::uintptr_t hp = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_Health);
            const std::uintptr_t hp_desc = hp ? mockw::Get<std::uint64_t>(hp + mockw::off::kHP_Descriptors) : 0u;
            const std::uintptr_t heavy_desc = hp_desc ? mockw::Get<std::uint64_t>(hp_desc + 5u * 8u) : 0u;
            if (heavy_desc != 0u) {
                j.Write64(heavy_desc + 0u, 0x1A7FCDFF98C664B0ULL);
            }
            (void)es;

            const float pos_a[3] = {w.p[0].pos[0] + 4.0f, w.p[0].pos[1] + 18.0f, w.p[0].pos[2]};
            const float pos_b[3] = {w.p[0].pos[0] - 9.0f, w.p[0].pos[1] + 26.0f, w.p[0].pos[2] + 3.0f};
            j.WriteBytes(u_pose + mockw::off::kPose_Trans, pos_a, sizeof(pos_a));

            icefeather::Settings q_cfg = pipe.cfg;
            q_cfg.master.enabled       = true;
            q_cfg.master.mod_squad     = true;
            q_cfg.qscan.enabled        = true;
            q_cfg.qscan.auto_scan      = true;
            q_cfg.qscan.auto_interval_s = 10.0f;
            q_cfg.qscan.range_m        = 75.0f;

            icefeather::WorldEnemiesReader     er{};
            icefeather::TacticalActionsManager tm{};

            // 帧 1 (坐标 A)：首次扫描发现并锁定目标
            icefeather::WorldHudFrameSnapshot s_a{};
            icefeather::SquadReader::ReadSquadSnapshot(s_a, false);
            er.ReadFrame(s_a, q_cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            tm.Tick(s_a, q_cfg, 1.0f / 60.0f);

            const icefeather::QScanTargetItem* qt_a = nullptr;
            for (int qi = 0; qi < s_a.qscan_count; ++qi) {
                if (s_a.qscan_targets[qi].valid &&
                    (s_a.qscan_targets[qi].entity_id == 0x00090002u ||
                     (s_a.qscan_targets[qi].unit_ref & 0xFFFFFFFFULL) == kHeavyUnitRef)) {
                    qt_a = &s_a.qscan_targets[qi];
                    break;
                }
            }
            IF_CHECK(qt_a != nullptr && !qt_a->is_demo &&
                         std::fabs(qt_a->world_pos[0] - pos_a[0]) < 1e-2f &&
                         std::fabs(qt_a->world_pos[1] - pos_a[1]) < 1e-2f,
                     "G3 帧1(坐标A) QScan 应锁定敌人于 A(%.1f, %.1f), 实际 found=%d pos=(%.1f, %.1f)",
                     pos_a[0], pos_a[1], qt_a ? 1 : 0,
                     qt_a ? qt_a->world_pos[0] : 0.0f, qt_a ? qt_a->world_pos[1] : 0.0f);

            // 帧 2 (坐标 B)：同一敌人移动至坐标 B，在不触发新一轮 10s 自动重扫的情况下步进
            j.WriteBytes(u_pose + mockw::off::kPose_Trans, pos_b, sizeof(pos_b));
            icefeather::WorldHudFrameSnapshot s_b{};
            icefeather::SquadReader::ReadSquadSnapshot(s_b, false);
            er.ReadFrame(s_b, q_cfg, 1.0f / 120.0f, 1920.0f, 1080.0f, false); // 同时覆盖 ReprojectCachedThreats!
            tm.Tick(s_b, q_cfg, 1.0f / 120.0f);

            const icefeather::QScanTargetItem* qt_b = nullptr;
            for (int qi = 0; qi < s_b.qscan_count; ++qi) {
                if (s_b.qscan_targets[qi].valid &&
                    (s_b.qscan_targets[qi].entity_id == 0x00090002u ||
                     (s_b.qscan_targets[qi].unit_ref & 0xFFFFFFFFULL) == kHeavyUnitRef)) {
                    qt_b = &s_b.qscan_targets[qi];
                    break;
                }
            }
            IF_CHECK(qt_b != nullptr && !qt_b->is_demo &&
                         std::fabs(qt_b->world_pos[0] - pos_b[0]) < 1e-2f &&
                         std::fabs(qt_b->world_pos[1] - pos_b[1]) < 1e-2f &&
                         std::fabs(qt_b->world_pos[2] - pos_b[2]) < 1e-2f,
                     "G3 帧2(坐标B) QScan world_pos 必须跟随移动到 B(%.1f, %.1f, %.1f)，绝不可钉死在 A! 实际=(%.1f, %.1f, %.1f)",
                     pos_b[0], pos_b[1], pos_b[2],
                     qt_b ? qt_b->world_pos[0] : 0.0f, qt_b ? qt_b->world_pos[1] : 0.0f, qt_b ? qt_b->world_pos[2] : 0.0f);

            // 同时校验 WorldEnemiesReader 缓存威胁 ReprojectCachedThreats 也刷新到了坐标 B
            bool threat_moved_to_b = false;
            for (int ti = 0; ti < s_b.threat_count; ++ti) {
                if (((s_b.threats[ti].unit_ref >> 32u) == kHeavyUnitRef) ||
                    ((s_b.threats[ti].unit_ref & 0xFFFFFFFFULL) == 0x00090002u)) {
                    if (std::fabs(s_b.threats[ti].world_pos[0] - pos_b[0]) < 1e-2f &&
                        std::fabs(s_b.threats[ti].world_pos[1] - pos_b[1]) < 1e-2f) {
                        threat_moved_to_b = true;
                    }
                }
            }
            IF_CHECK(threat_moved_to_b,
                     "G3 WorldEnemiesReader::ReprojectCachedThreats 缓存帧也必须实时更新敌人 world_pos 到坐标 B");

            // G3-c: 令该敌人 UnitStorage 对象指针失效 (ResolveUnitWorldPosition 返回 false)：
            //       首先绝不可写出 (0,0,0)，超过宽限期 (>300ms) 后该目标必须被剔除！
            j.Write64(us_objs + u_idx * 8u, 0ULL);
            bool ever_wrote_zero_origin = false;
            bool evicted_after_grace    = false;
            for (int step = 0; step < 12; ++step) {
                ::Sleep(35);
                g_progress.fetch_add(1);
                icefeather::WorldHudFrameSnapshot s_lost{};
                icefeather::SquadReader::ReadSquadSnapshot(s_lost, false);
                er.ReadFrame(s_lost, q_cfg, 0.035f, 1920.0f, 1080.0f, false);
                tm.Tick(s_lost, q_cfg, 0.035f);

                bool still_present = false;
                for (int qi = 0; qi < s_lost.qscan_count; ++qi) {
                    const auto& q = s_lost.qscan_targets[qi];
                    if (!q.valid) continue;
                    if (std::fabs(q.world_pos[0]) < 1e-4f &&
                        std::fabs(q.world_pos[1]) < 1e-4f &&
                        std::fabs(q.world_pos[2]) < 1e-4f) {
                        ever_wrote_zero_origin = true;
                    }
                    if (q.entity_id == 0x00090002u || (q.unit_ref & 0xFFFFFFFFULL) == kHeavyUnitRef) {
                        still_present = true;
                    }
                }
                if (step >= 10 && !still_present) {
                    evicted_after_grace = true;
                }
            }
            IF_CHECK(!ever_wrote_zero_origin,
                     "G3-c ResolveUnitWorldPosition 失败时绝不可将 (0,0,0) 写入 qscan_targets.world_pos");
            IF_CHECK(evicted_after_grace,
                     "G3-c ResolveUnitWorldPosition 持续失败超宽限期后目标必须从 QScan 追踪表剔除");

            // G3-d: 恢复 UnitStorage 对象指针（保留 heavy_desc 强袭虫哈希）并重新锁定后，调用 ResetWorldState() 必须立即清空 QScan 追踪
            j.Write64(us_objs + u_idx * 8u, u_obj);
            icefeather::WorldHudFrameSnapshot s_re{};
            icefeather::SquadReader::ReadSquadSnapshot(s_re, false);
            er.ReadFrame(s_re, q_cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            tm.Tick(s_re, q_cfg, 10.5f);
            IF_CHECK(s_re.qscan_count >= 1, "G3-d ResetWorldState 前应有已追踪 QScan 目标");

            if constexpr (requires { tm.ResetWorldState(); }) {
                tm.ResetWorldState();
            } else {
                static_assert(requires { tm.ResetWorldState(); },
                              "TacticalActionsManager 必须提供 ResetWorldState() noexcept");
            }
            q_cfg.qscan.auto_scan = false; // 关闭自动重扫，验证旧追踪表已被彻底清空
            icefeather::WorldHudFrameSnapshot s_after_reset{};
            icefeather::SquadReader::ReadSquadSnapshot(s_after_reset, false);
            er.ReadFrame(s_after_reset, q_cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, false);
            tm.Tick(s_after_reset, q_cfg, 1.0f / 60.0f);
            IF_CHECK(s_after_reset.qscan_count == 0 && !s_after_reset.qscan_active,
                     "G3-d ResetWorldState() 后 qscan_count 必须立即归零 (实际 cnt=%d, active=%d)",
                     s_after_reset.qscan_count, s_after_reset.qscan_active ? 1 : 0);
            j.Restore();
        }
    }
#endif

#if IF_TEST_HAS_ENEMIES && IF_TEST_HAS_SQUAD
    // ------------------------------------------------------------------------
    // G4 (01 声音距离警报回归):
    //   - 利维坦 (enemy_15 = 0xF22D027B37BEF107ULL) 识别为 Boss 级威胁
    //   - 100m Boss 档位在 105m (1.10x 迟滞区内) 仍不截断，且 32 个近身杂兵不挤掉 Boss！
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        constexpr std::uint64_t kHashLeviathanA = 0xF22D027B37BEF107ULL; // enemy_15 光能族 · 利维坦 (变体A)
        constexpr std::uint64_t kHashLeviathanB = 0xF22D027B37BEEBAAULL; // enemy_15 光能族 · 利维坦 (变体B)
        constexpr std::uint64_t kHashCharger    = 0x1A7FCDFF98C664B0ULL; // enemy_04 强袭虫

        const std::uintptr_t us      = mockw::Get<std::uint64_t>(g.exe_base() + mockw::kExeRva_UnitStorage);
        const std::uintptr_t us_objs = us ? mockw::Get<std::uint64_t>(us + mockw::off::kUS_Objects) : 0u;
        const std::uintptr_t us_gens = us ? mockw::Get<std::uint64_t>(us + mockw::off::kUS_Gens) : 0u;

        // 构造 34 名敌人的 HealthComponent 表：前 32 名为 12m..36.8m 的近身强袭虫，第 33/34 名为 104m/105m 的双变体利维坦 Boss
        const std::uint32_t cap = 64u;
        const std::uintptr_t hp        = h.Alloc(0x1100u, 16);
        const std::uintptr_t desc_arr  = h.Alloc(cap * 8u, 16);
        const std::uintptr_t rt_arr    = h.Alloc(cap * mockw::off::kHP_Stride, 16);
        const std::uintptr_t ext_arr   = h.Alloc(cap * mockw::off::kHP_ExtStride, 16);
        const std::uintptr_t desc_pool = h.Alloc(cap * 24u, 16);

        if (us && us_objs && us_gens && hp && desc_arr && rt_arr && ext_arr && desc_pool) {
            mockw::Journal j;
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Capacity, cap);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 34u);
            mockw::Put<std::uint64_t>(hp + mockw::off::kHP_Descriptors, desc_arr);
            mockw::Put<std::uint64_t>(hp + mockw::off::kHP_Records, rt_arr);
            mockw::Put<std::uint64_t>(hp + mockw::off::kHP_Ext, ext_arr);

            auto bind_temp_unit = [&](std::uint32_t u_idx, float x, float y, float z) -> std::uint32_t {
                const std::uint32_t uref = (3u << 22) | u_idx;
                const std::uintptr_t obj  = h.Alloc(0x200u, 16);
                const std::uintptr_t pose = h.Alloc(0x100u, 16);
                j.WriteBytes(us_gens + u_idx, "\x03", 1);
                j.Write64(us_objs + u_idx * 8u, obj);
                mockw::Put<std::uint32_t>(obj + 8u, uref);
                mockw::Put<std::uint64_t>(obj + mockw::off::kUO_Poses, pose);
                const float p[3]{x, y, z};
                std::memcpy(reinterpret_cast<void*>(pose + mockw::off::kPose_Trans), p, sizeof(p));
                return uref;
            };

            for (std::uint32_t i = 0; i < 32u; ++i) {
                const float dist = 12.0f + static_cast<float>(i) * 0.8f; // 12m .. 36.8m
                const std::uint32_t uref = bind_temp_unit(25u + i, w.p[0].pos[0], w.p[0].pos[1] + dist, w.p[0].pos[2]);
                const std::uintptr_t d = desc_pool + i * 24u;
                mockw::PutDescriptor(d, kHashCharger, 0x00095000u + i, uref, 400u + i, 0u);
                mockw::Put<std::uint64_t>(desc_arr + i * 8u, d);
                mockw::Put<std::int32_t>(rt_arr + i * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 1200);
                mockw::Put<std::uint32_t>(rt_arr + i * mockw::off::kHP_Stride + mockw::off::kHP_Life, 0u);
                mockw::Put<std::int32_t>(ext_arr + i * mockw::off::kHP_ExtStride + mockw::off::kHP_ExtMax, 1500);
            }

            // 第 33 / 34 个敌人 (index 32, 33)：105.0m 与 104.0m 处的利维坦双哈希 (enemy_15)
            const std::uint32_t lev_uref_a = bind_temp_unit(58u, w.p[0].pos[0], w.p[0].pos[1] + 105.0f, w.p[0].pos[2]);
            {
                const std::uintptr_t d = desc_pool + 32u * 24u;
                mockw::PutDescriptor(d, kHashLeviathanA, 0x00095099u, lev_uref_a, 499u, 0u);
                mockw::Put<std::uint64_t>(desc_arr + 32u * 8u, d);
                mockw::Put<std::int32_t>(rt_arr + 32u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 6000);
                mockw::Put<std::uint32_t>(rt_arr + 32u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 0u);
                mockw::Put<std::int32_t>(ext_arr + 32u * mockw::off::kHP_ExtStride + mockw::off::kHP_ExtMax, 6000);
            }
            const std::uint32_t lev_uref_b = bind_temp_unit(59u, w.p[0].pos[0], w.p[0].pos[1] + 104.0f, w.p[0].pos[2]);
            {
                const std::uintptr_t d = desc_pool + 33u * 24u;
                mockw::PutDescriptor(d, kHashLeviathanB, 0x0009509Au, lev_uref_b, 500u, 0u);
                mockw::Put<std::uint64_t>(desc_arr + 33u * 8u, d);
                mockw::Put<std::int32_t>(rt_arr + 33u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 6000);
                mockw::Put<std::uint32_t>(rt_arr + 33u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 0u);
                mockw::Put<std::int32_t>(ext_arr + 33u * mockw::off::kHP_ExtStride + mockw::off::kHP_ExtMax, 6000);
            }

            j.Write64(g.base() + mockw::kRva_Health, hp);

            icefeather::Settings p_cfg = pipe.cfg;
            p_cfg.proximity.enabled            = true;
            p_cfg.proximity.boss_sound_enabled = true;
            p_cfg.proximity.boss_distance_m    = 100.0f; // 100m Boss 档位 (1.10x 迟滞 = 110m，104m/105m 必须被采集!)
            p_cfg.proximity.alert_distance_m   = 40.0f;

            icefeather::WorldEnemiesReader er{};
            icefeather::WorldHudFrameSnapshot s_boss{};
            icefeather::SquadReader::ReadSquadSnapshot(s_boss, false);
            er.ReadFrame(s_boss, p_cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, false);

            bool found_leviathan_a = false;
            bool found_leviathan_b = false;
            for (int ti = 0; ti < s_boss.threat_count; ++ti) {
                if (s_boss.threats[ti].type_hash == kHashLeviathanA &&
                    std::fabs(s_boss.threats[ti].distance_m - 105.0f) < 0.5f) {
                    found_leviathan_a = true;
                }
                if (s_boss.threats[ti].type_hash == kHashLeviathanB &&
                    std::fabs(s_boss.threats[ti].distance_m - 104.0f) < 0.5f) {
                    found_leviathan_b = true;
                }
            }
            IF_CHECK(s_boss.threat_count == 32 && found_leviathan_a && found_leviathan_b,
                     "G4 100m Boss档位下 104m/105m 利维坦双哈希(enemy_15)绝不可被半径截断，且在 32 个近身杂兵下必须优先保留在 threats 中! (cnt=%d, a=%d, b=%d)",
                     s_boss.threat_count, found_leviathan_a ? 1 : 0, found_leviathan_b ? 1 : 0);

            j.Restore();
        }
    }

    // ------------------------------------------------------------------------
    // G5 (02 击杀统计回归):
    //   - 队友中途换 peer_id 清空旧槽位重甲数 (heavy_kills / top_heavies) 与敌种击杀矩阵列 (slot_kills[slot])
    //   - 结算 10 秒 MVP 到期归零后置 mvp_window_expired = true 且绝不重置重弹
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        constexpr std::uint64_t kHashCharger = 0x1A7FCDFF98C664B0ULL;
        constexpr std::uint32_t kNearUnitRef = (3u << 22) | 21u;

        // G5-a: 队友换 peer_id 清空该槽位旧重甲数与矩阵列（保留本机 P0 战绩）
        const std::uintptr_t pm_sub  = h.Alloc(0x1000u, 16);
        const std::uintptr_t lu_sub  = h.Alloc(mockw::off::kLU_Size, 4096);
        const std::uintptr_t sc_sub  = h.Alloc(mockw::off::kSC_Records + mockw::off::kSC_Stride * 4u + 0x100u, 4096);
        const std::uintptr_t pd0     = h.Alloc(24u, 8);
        const std::uintptr_t pd1_old = h.Alloc(24u, 8);
        const std::uintptr_t pd1_new = h.Alloc(24u, 8);
        const std::uintptr_t d0_blk  = h.Alloc(64u * 0x148u, 16);
        const std::uintptr_t d1_blk  = h.Alloc(64u * 0x148u, 16);
        const std::uintptr_t hp      = h.Alloc(0x1100u, 16);
        const std::uintptr_t desc_arr  = h.Alloc(8u * 8u, 16);
        const std::uintptr_t rt_arr    = h.Alloc(8u * mockw::off::kHP_Stride, 16);
        const std::uintptr_t ext_arr   = h.Alloc(8u * mockw::off::kHP_ExtStride, 16);
        const std::uintptr_t desc_pool = h.Alloc(8u * 24u, 16);

        if (pm_sub && lu_sub && sc_sub && pd0 && pd1_old && pd1_new && d0_blk && d1_blk &&
            hp && desc_arr && rt_arr && ext_arr && desc_pool) {
            constexpr std::uint32_t kP0Eid     = 0x00019100u;
            constexpr std::uint32_t kP1OldEid  = 0x00019101u;
            constexpr std::uint32_t kP1NewEid  = 0x00019999u;
            constexpr std::uint64_t kP0Peer    = 0x0110000100C00001ULL;
            constexpr std::uint64_t kP1OldPeer = 0x0110000100C00002ULL;
            constexpr std::uint64_t kP1NewPeer = 0x0110000100C09999ULL;

            mockw::PutDescriptor(pd0,     0xCCCC000000000000ULL, kP0Eid,    0u, 32767u, 1u);
            mockw::PutDescriptor(pd1_old, 0xCCCC000000000000ULL, kP1OldEid, 0u, 32767u, 1u);
            mockw::PutDescriptor(pd1_new, 0xCCCC000000000000ULL, kP1NewEid, 0u, 32767u, 1u);

            mockw::Put<std::uint32_t>(pm_sub + mockw::off::kPM_Count, 2u);
            mockw::Put<std::uint64_t>(pm_sub + mockw::off::kPM_Descriptors + 0u * 8u, pd0);
            mockw::Put<std::uint64_t>(pm_sub + mockw::off::kPM_Descriptors + 1u * 8u, pd1_old);
            mockw::Put<std::uint64_t>(pm_sub + mockw::off::kPM_Peers + 0u * mockw::off::kPM_PeerStride, kP0Peer);
            mockw::Put<std::uint64_t>(pm_sub + mockw::off::kPM_Peers + 1u * mockw::off::kPM_PeerStride, kP1OldPeer);

            mockw::Put<std::uint64_t>(lu_sub + mockw::off::kLU_LocalPeer, kP0Peer);
            mockw::Put<std::uint32_t>(lu_sub + mockw::off::kLU_SlotCount, 2u);
            mockw::Put<std::uint64_t>(lu_sub + mockw::off::kLU_SlotRows + 0u * 0x20u, kP0Peer);
            mockw::Put<std::uint32_t>(lu_sub + mockw::off::kLU_SlotRows + 0u * 0x20u + 0x14u, static_cast<std::uint32_t>(p0_slot));
            mockw::Put<std::uint64_t>(lu_sub + mockw::off::kLU_SlotRows + 1u * 0x20u, kP1OldPeer);
            mockw::Put<std::uint32_t>(lu_sub + mockw::off::kLU_SlotRows + 1u * 0x20u + 0x14u, static_cast<std::uint32_t>(p1_slot));

            const std::uintptr_t rec0 = sc_sub + mockw::off::kSC_Records + 0u * mockw::off::kSC_Stride;
            const std::uintptr_t rec1 = sc_sub + mockw::off::kSC_Records + 1u * mockw::off::kSC_Stride;
            mockw::BuildHashMap(h, rec0, {{mockw::kScoreKills, 0u}, {mockw::kScoreDeaths, 0u}, {mockw::kScoreTeamKills, 0u}}, 16, mockw::kDefaultMult, 20u);
            mockw::BuildHashMap(h, rec1, {{mockw::kScoreKills, 0u}, {mockw::kScoreDeaths, 0u}, {mockw::kScoreTeamKills, 0u}}, 16, mockw::kDefaultMult, 20u);
            mockw::Put<std::uint64_t>(d0_blk + 0u, 0xCA01ULL);
            mockw::Put<std::uint32_t>(d0_blk + 8u, mockw::kScoreKills);
            mockw::Put<std::int32_t>(d0_blk + 12u, 10);
            mockw::Put<std::uint64_t>(rec0 + 0x18u, d0_blk);
            mockw::Put<std::uint64_t>(d1_blk + 0u, 0xCA02ULL);
            mockw::Put<std::uint32_t>(d1_blk + 8u, mockw::kScoreKills);
            mockw::Put<std::int32_t>(d1_blk + 12u, 20);
            mockw::Put<std::uint64_t>(rec1 + 0x18u, d1_blk);
            mockw::BuildHashMap(h, sc_sub + mockw::off::kSC_Map, {{kP0Eid, 0u}, {kP1OldEid, 1u}}, 16);

            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Capacity, 8u);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 2u);
            mockw::Put<std::uint64_t>(hp + mockw::off::kHP_Descriptors, desc_arr);
            mockw::Put<std::uint64_t>(hp + mockw::off::kHP_Records, rt_arr);
            mockw::Put<std::uint64_t>(hp + mockw::off::kHP_Ext, ext_arr);
            for (std::uint32_t idx = 0; idx < 2u; ++idx) {
                const std::uintptr_t d = desc_pool + idx * 24u;
                mockw::PutDescriptor(d, kHashCharger, 0x00096001u + idx, kNearUnitRef, 500u + idx, 0u);
                mockw::Put<std::uint64_t>(desc_arr + idx * 8u, d);
                mockw::Put<std::int32_t>(rt_arr + idx * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 1500);
                mockw::Put<std::uint32_t>(rt_arr + idx * mockw::off::kHP_Stride + mockw::off::kHP_Life, 0u);
                mockw::Put<std::int32_t>(ext_arr + idx * mockw::off::kHP_ExtStride + mockw::off::kHP_ExtMax, 1500);
            }

            icefeather::WorldHudFrameSnapshot snap2p{};
            icefeather::SquadReader::ReadSquadSnapshot(snap2p, false);
            snap2p.squad[w.p[2].slot] = icefeather::SquadMemberSnapshot{};
            snap2p.squad[w.p[3].slot] = icefeather::SquadMemberSnapshot{};
            snap2p.squad_count = 2;
            snap2p.squad[p0_slot].peer_id = kP0Peer;
            snap2p.squad[p1_slot].peer_id = kP1OldPeer;

            mockw::Journal j;
            j.Write64(g.base() + mockw::kRva_PlayerManager, pm_sub);
            j.Write64(g.base() + mockw::kRva_LocalUser, lu_sub);
            j.Write64(g.base() + mockw::kRva_ScoreManager, sc_sub);
            j.Write64(g.base() + mockw::kRva_Health, hp);

            icefeather::WorldEnemiesReader r{};
            icefeather::WorldHudFrameSnapshot s1 = snap2p;
            r.ReadFrame(s1, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            // P0 与 P1(旧) 各杀 1 只强袭虫
            mockw::Put<std::int32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 0);
            mockw::Put<std::uint32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);
            mockw::Put<std::int32_t>(rt_arr + 1u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 0);
            mockw::Put<std::uint32_t>(rt_arr + 1u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);
            mockw::Put<std::int32_t>(d0_blk + 12u, 11);
            mockw::Put<std::int32_t>(d1_blk + 12u, 21);

            icefeather::WorldHudFrameSnapshot s2 = snap2p;
            r.ReadFrame(s2, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            IF_CHECK(s2.kill_stats[p0_slot].heavy_kills == 1 && s2.kill_stats[p1_slot].heavy_kills == 1,
                     "G5-a 换人前 P0 与 P1 均应有 1 个重甲击杀 (p0=%d, p1=%d)",
                     s2.kill_stats[p0_slot].heavy_kills, s2.kill_stats[p1_slot].heavy_kills);

            // 模拟 P1 槽位中途换人 (peer_id -> kP1NewPeer)
            mockw::Put<std::uint64_t>(pm_sub + mockw::off::kPM_Descriptors + 1u * 8u, pd1_new);
            mockw::Put<std::uint64_t>(pm_sub + mockw::off::kPM_Peers + 1u * mockw::off::kPM_PeerStride, kP1NewPeer);
            mockw::Put<std::uint64_t>(lu_sub + mockw::off::kLU_SlotRows + 1u * 0x20u, kP1NewPeer);
            mockw::Put<std::int32_t>(d1_blk + 12u, 0);
            mockw::BuildHashMap(h, sc_sub + mockw::off::kSC_Map, {{kP0Eid, 0u}, {kP1NewEid, 1u}}, 16);

            icefeather::WorldHudFrameSnapshot s3 = snap2p;
            s3.squad[p1_slot].peer_id = kP1NewPeer;
            r.ReadFrame(s3, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);

            IF_CHECK(s3.kill_stats[p1_slot].heavy_kills == 0 &&
                         s3.kill_stats[p1_slot].top_heavies[0].count == 0 &&
                         s3.kill_stats[p0_slot].heavy_kills == 1,
                     "G5-a 队友中途换 peer_id 后必须清空旧槽位重甲数与矩阵列，同时保留 P0 战绩 (p1_heavy=%d, p0_heavy=%d)",
                     s3.kill_stats[p1_slot].heavy_kills, s3.kill_stats[p0_slot].heavy_kills);
            if (s3.enemy_breakdown_count > 0) {
                IF_CHECK(s3.enemy_breakdown[0].slot_kills[p1_slot] == 0 &&
                             s3.enemy_breakdown[0].slot_kills[p0_slot] == 1,
                         "G5-a 队友换 peer_id 后敌种击杀矩阵对应列 slot_kills[p1] 必须清零 (p1=%d, p0=%d)",
                         s3.enemy_breakdown[0].slot_kills[p1_slot], s3.enemy_breakdown[0].slot_kills[p0_slot]);
            }

            j.Restore();
        }

        // G5-b: 结算 10 秒 MVP 到期归零后置 mvp_window_expired = true 且绝不在同场结算重置重弹
        {
            icefeather::WorldEnemiesReader mvp_r{};
            icefeather::WorldHudFrameSnapshot ms = pipe.Step();
            ms.phase = icefeather::GamePhase::InMission;
            mvp_r.ReadFrame(ms, pipe.cfg, 0.1f, 1920.0f, 1080.0f, false);

            ms.phase = icefeather::GamePhase::PostMissionMvp;
            mvp_r.ReadFrame(ms, pipe.cfg, 0.1f, 1920.0f, 1080.0f, false);
            IF_CHECK(ms.mvp_show_remaining_sec > 9.5f && !ms.mvp_window_expired,
                     "G5-b 刚进入 PostMissionMvp 时 mvp_show_remaining_sec=%.2f expired=%d",
                     ms.mvp_show_remaining_sec, ms.mvp_window_expired ? 1 : 0);

            // 推进 60 步 x 0.2s = 12.0s (> 10s)
            for (int step = 0; step < 60; ++step) {
                mvp_r.ReadFrame(ms, pipe.cfg, 0.2f, 1920.0f, 1080.0f, false);
            }
            IF_CHECK(ms.mvp_show_remaining_sec == 0.0f && ms.mvp_window_expired,
                     "G5-b 结算 10s 到期后必须保持 mvp_show_remaining_sec==0 且 mvp_window_expired==true (rem=%.2f, exp=%d)",
                     ms.mvp_show_remaining_sec, ms.mvp_window_expired ? 1 : 0);

            // 继续停留在 PostMissionMvp 20 帧：绝不重置回 10.0f！
            for (int step = 0; step < 20; ++step) {
                mvp_r.ReadFrame(ms, pipe.cfg, 0.2f, 1920.0f, 1080.0f, false);
            }
            IF_CHECK(ms.mvp_show_remaining_sec == 0.0f && ms.mvp_window_expired,
                     "G5-b 结算 10s 到期后继续停留 PostMissionMvp 绝不可重弹 (rem=%.2f, exp=%d)",
                     ms.mvp_show_remaining_sec, ms.mvp_window_expired ? 1 : 0);
        }
    }
#endif

#if IF_TEST_HAS_TACTICAL
    // ------------------------------------------------------------------------
    // G6 (03 飞鹰自动重装回归):
    //   - 附近敌数不可用 (< 0 且 HealthComponent 不可读) 时中止重装且绝不先递增 eagle_rearm_triggered_count
    //   - input_interval_ms 低毫秒档 (< 20ms，如 5ms) 不被硬钳制生效
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        icefeather::TacticalActionsManager tac{};
        icefeather::TacticalActionsManager::SetAudioMutedForTesting(true);

        icefeather::Settings e_cfg{};
        e_cfg.master.enabled            = true;
        e_cfg.master.mod_eagle          = true;
        e_cfg.eagle.enabled             = true;
        e_cfg.eagle.check_interval_s    = 0.05f;
        e_cfg.eagle.input_interval_ms   = 5; // 5ms 低毫秒档

        icefeather::WorldHudFrameSnapshot e_snap{};
        e_snap.phase                    = icefeather::GamePhase::InMission;
        e_snap.squad_count              = 1;
        e_snap.nearby_alive_enemy_count = -1; // 附近敌数不可用
        auto& m0                        = e_snap.squad[0];
        m0.valid                        = true;
        m0.is_local                     = true;
        m0.is_alive                     = true;
        m0.hp                           = 125.0f;
        m0.hp_max                       = 125.0f;
        m0.peer_id                      = w.p[0].peer;
        m0.world_pos_valid              = false; // 本地坐标亦不可用 -> RefreshAliveEnemiesAndEagleCount 返回 < 0

        mockw::Journal j;
        j.Write64(g.base() + mockw::kRva_Health, 0ULL); // HealthComponent 不可读
        for (int t = 0; t < 5; ++t) {
            tac.Tick(e_snap, e_cfg, 0.05f);
        }
        j.Restore();

        IF_CHECK(e_snap.eagle_rearm_triggered_count == 0u,
                 "G6 附近敌数不可用时必须中止飞鹰自动重装且绝不递增 eagle_rearm_triggered_count (实际=%u)",
                 e_snap.eagle_rearm_triggered_count);
    }

    // ------------------------------------------------------------------------
    // G7 (04 空弹雷达回归):
    //   - 背包 Deposit 读取失败 (!deposit_valid 或 charges_current == -1) 绝不生成假空包标记
    //   - 仅开 show_teammate_empty (empty.enabled == false) 时队友空弹装备单独生效
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        pipe.ResetAll();

        // G7-a: P1 携带 B-1 补给包 (已绑定真实 UnitRef p1_pack_unit @ 10m)，第 1 帧登记进 tracked_gear；
        //       先验证当 Deposit=0 (真实耗尽) 并丢弃在地面时确实能检出空包标记（正对照）；
        //       再在同一位置仅破坏 Deposit 读取 (kDEP_Rows=0 -> !deposit_valid / -1) 验证绝不出假空包！
        const std::uintptr_t inv = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_Inventory);
        const std::uintptr_t inv_rows = inv ? mockw::Get<std::uint64_t>(inv + mockw::off::kINV_Rows) : 0u;
        const std::uintptr_t dep = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_Deposit);
        const std::uintptr_t dep_rows = dep ? mockw::Get<std::uint64_t>(dep + mockw::off::kDEP_Rows) : 0u;
        if (inv_rows != 0u && dep != 0u && dep_rows != 0u && g.p3_inv_row_addr != 0u) {
            const std::uintptr_t p1_row = inv_rows + 1u * mockw::off::kINV_Stride;

            icefeather::Settings emp_cfg = pipe.cfg;
            emp_cfg.master.enabled            = true;
            emp_cfg.master.mod_empty          = true;
            emp_cfg.empty.enabled             = false; // 关闭自己空弹
            emp_cfg.empty.show_teammate_empty = true;  // 仅开队友空弹

            // 帧 1：登记队友 P3 的空弹 EAT-17 与 P1 的 B-1 补给包
            (void)pipe.Step();

            // 帧 2 (正对照)：P1 丢弃 B-1 补给包且 Deposit 真实耗尽为 0 格 -> 必须检出地面空背包！
            {
                mockw::Journal j_pos;
                j_pos.Write32(dep_rows + 1u * 8u + 0u, 0u); // P1 B-1 补给包剩余 0 格
                j_pos.Write32(p1_row + 12u, 0u);            // P1 丢弃补给包到地面 (10m 处)

                icefeather::WorldHudFrameSnapshot s_pos{};
                icefeather::SquadReader::ReadSquadSnapshot(s_pos, false);
                icefeather::EquipmentReader::ReadSquadEquipment(s_pos, true);
                pipe.enemies.ReadFrame(s_pos, emp_cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
                pipe.tactical.Tick(s_pos, emp_cfg, 1.0f / 60.0f);
                j_pos.Restore();

                bool found_real_empty_pack = false;
                for (int ei = 0; ei < s_pos.empty_weapon_count; ++ei) {
                    if (s_pos.empty_weapons[ei].is_backpack &&
                        s_pos.empty_weapons[ei].item_hash == mockw::kTypeSupplyPack &&
                        s_pos.empty_weapons[ei].is_teammate) {
                        found_real_empty_pack = true;
                    }
                }
                IF_CHECK(found_real_empty_pack,
                         "G7 正对照：地面 B-1 补给包 Deposit=0 真实耗尽时必须检出队友空背包标记");
            }

            // 帧 3 (负对照)：同一地面 B-1 补给包位置，但 Deposit 损坏读失败 (-1 / !deposit_valid)，同时 P3 丢弃空弹 EAT-17
            mockw::Journal j;
            j.Write32(g.p3_inv_row_addr + 8u, 0u);
            j.Write64(dep + mockw::off::kDEP_Rows, 0ULL); // 令 Deposit 读取失败
            j.Write32(p1_row + 12u, 0u);                  // P1 丢弃补给包

            icefeather::WorldHudFrameSnapshot s_emp{};
            icefeather::SquadReader::ReadSquadSnapshot(s_emp, false);
            icefeather::EquipmentReader::ReadSquadEquipment(s_emp, true);
            pipe.enemies.ReadFrame(s_emp, emp_cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            pipe.tactical.Tick(s_emp, emp_cfg, 1.0f / 60.0f);
            j.Restore();

            bool found_teammate_eat17 = false;
            bool found_false_empty_pack = false;
            for (int ei = 0; ei < s_emp.empty_weapon_count; ++ei) {
                if (s_emp.empty_weapons[ei].item_hash == mockw::kTypeEat17 &&
                    s_emp.empty_weapons[ei].is_teammate) {
                    found_teammate_eat17 = true;
                }
                if (s_emp.empty_weapons[ei].is_backpack) {
                    found_false_empty_pack = true;
                }
            }
            IF_CHECK(found_teammate_eat17,
                     "G7 仅开 show_teammate_empty (empty.enabled==false) 时队友空弹 EAT-17 必须单独生效检出");
            IF_CHECK(!found_false_empty_pack,
                     "G7 Deposit 读失败 (!deposit_valid / charges_current==-1) 时绝不可报假空包标记");
            pipe.ResetAll();
        }
    }

    // ------------------------------------------------------------------------
    // G8 (05 战备回归):
    //   - 原生 arrival_us 换算写入 StratagemSlotSnapshot::arrival_sec
    //   - 110 -> 90 -> 70 -> 50ms 冷却归零就绪响指锁存不漏响
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        const std::uintptr_t sr = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_StratagemRoot);
        if (sr != 0u) {
            const std::uintptr_t holder0 = sr + 0u * mockw::off::kStrat_Stride;
            const std::uintptr_t state0  = holder0 + mockw::off::kStrat_StateOff;
            const std::uintptr_t e0      = state0 + mockw::off::kStrat_Entries + 0u * 0x30u;

            // 在 BuildValidWorld 中 now_us = 100'000'000 (100.0s)，e0 + 0x20 (arrival_us) 设为 104'500'000 (剩余 4.5s)
            mockw::Journal j;
            j.Write64(e0 + 0x10u, 99'000'000ULL);
            j.Write64(e0 + 0x18u, 0ULL);
            j.Write64(e0 + 0x20u, 104'500'000ULL);

            icefeather::WorldHudFrameSnapshot s_arr{};
            icefeather::SquadReader::ReadSquadSnapshot(s_arr, false);
            icefeather::TacticalActionsManager::ReadSquadStratagems(s_arr);
            j.Restore();

            const float arr_sec = s_arr.squad[p0_slot].stratagems[0].arrival_sec;
            IF_CHECK(std::fabs(arr_sec - 4.5f) < 0.25f,
                     "G8 原生 arrival_us 应准确换算为 arrival_sec=4.5s (实际=%.2f)", arr_sec);
        }
    }

    // ------------------------------------------------------------------------
    // G9 (06 智能自动补给回归):
    //   - 针剂读失败 (-1) 绝不误触发紧急补给
    //   - 换包实体 ID 不匹配 (backpack.entity_id != pending_pack_entity) 不误判成功
    //   - 1 -> 0 最后一箱消耗正确计入 auto_supply_triggered_count
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        static std::size_t s_key5_downs = 0u;
        s_key5_downs = 0u;
        auto key5_watcher = [](std::uint16_t scan, bool key_up) noexcept -> bool {
            if (!key_up && scan == 0x06u) {
                ++s_key5_downs;
            }
            return true;
        };

        icefeather::TacticalActionsManager::SetAudioMutedForTesting(true);
        icefeather::TacticalActionsManager::SetInputInjectionMutedForTesting(false);
        icefeather::TacticalActionsManager::SetForegroundOverrideForTesting(1);
        icefeather::TacticalActionsManager::SetScanKeySenderForTesting(key5_watcher);

        icefeather::TacticalActionsManager tac{};
        icefeather::Settings sup_cfg{};
        sup_cfg.master.enabled              = true;
        sup_cfg.master.mod_supply           = true;
        sup_cfg.supply.enabled              = true;
        sup_cfg.supply.toast_enabled        = true;
        sup_cfg.supply.emergency_zero_stim  = true;
        sup_cfg.supply.activation_mode      = 1;
        sup_cfg.supply.stims_max_override   = 4; // 故意开启满载覆盖，检验 stims==-1 仍被严格拦截！
        sup_cfg.supply.primary_mode         = 2; // 不参与
        sup_cfg.supply.secondary_mode       = 2;
        sup_cfg.supply.support_mode         = 2;
        sup_cfg.supply.grenades_mode        = 2;
        sup_cfg.supply.stims_mode           = 1;

        auto make_sup_snap = [&](std::int32_t stims_val, bool dep_valid, std::int32_t boxes, std::uint32_t pack_eid) {
            icefeather::WorldHudFrameSnapshot s{};
            s.phase       = icefeather::GamePhase::InMission;
            s.squad_count = 1;
            auto& m       = s.squad[0];
            m.valid                  = true;
            m.is_local               = true;
            m.is_alive               = true;
            m.slot_index             = 0;
            m.unit_ref               = icefeather::PackSquadUnitHandle(w.p[0].avatar_entity, w.p[0].avatar_unit);
            m.hp                     = 125.0f;
            m.hp_max                 = 125.0f;
            m.stims                  = stims_val;
            m.stims_max              = (stims_val >= 0) ? 4 : 0;
            m.grenades               = 4;
            m.grenades_max           = 4;
            m.backpack.valid         = true;
            m.backpack.kind          = icefeather::BackpackKind::SupplyPack;
            m.backpack.is_active     = true;
            m.backpack.deposit_valid = dep_valid;
            m.backpack.charges_current = boxes;
            m.backpack.charges_max   = 4;
            m.backpack.entity_id     = pack_eid;
            return s;
        };

        // G9-a: stims == -1 (读取失败) -> 绝不误触发紧急补给
        auto s_neg1 = make_sup_snap(-1, true, 2, 0x5001u);
        tac.Tick(s_neg1, sup_cfg, 0.05f);
        IF_CHECK(s_key5_downs == 0u && s_neg1.auto_supply_triggered_count == 0u,
                 "G9-a 针剂读失败 (-1) 时绝不可误触发紧急补给 (key5=%zu, count=%u)",
                 s_key5_downs, s_neg1.auto_supply_triggered_count);

        // G9-b: deposit_valid == false (背包储量未知) -> 绝不误触发补给
        auto s_bad_dep = make_sup_snap(0, false, -1, 0x5001u);
        tac.Tick(s_bad_dep, sup_cfg, 0.05f);
        IF_CHECK(s_key5_downs == 0u && s_bad_dep.auto_supply_triggered_count == 0u,
                 "G9-b 背包 deposit_valid==false 时绝不可误触发补给");

        // G9-c: 正常 0 针剂触发 5 键按下 (entity_id=0x5001, 2 格)，随后换为另一只 1 格背包 (entity_id=0x5002) -> 绝不误判为消耗成功！
        auto s_fire1 = make_sup_snap(0, true, 2, 0x5001u);
        tac.Tick(s_fire1, sup_cfg, 0.05f);
        IF_CHECK(s_key5_downs == 1u, "G9-c 0 针剂应触发 5 键补给按下 (key5=%zu)", s_key5_downs);
        auto s_swapped = make_sup_snap(0, true, 1, 0x5002u); // 换了另一只背包 (0x5002 != 0x5001)
        tac.Tick(s_swapped, sup_cfg, 0.20f);
        IF_CHECK(s_swapped.auto_supply_triggered_count == 0u,
                 "G9-c 换包 entity_id 不匹配 (0x5001 -> 0x5002) 时绝不可误判补给消耗成功 (count=%u)",
                 s_swapped.auto_supply_triggered_count);

        // G9-d: 推进 >1.0s 重试间隔后，使用 0x5002 背包的最后一箱 (1 -> 0)，确认必须正确计入 auto_supply_triggered_count == 1！
        for (int step = 0; step < 6; ++step) {
            auto s_wait = make_sup_snap(2, true, 1, 0x5002u);
            tac.Tick(s_wait, sup_cfg, 0.25f);
        }
        auto s_last_box_fire = make_sup_snap(0, true, 1, 0x5002u);
        tac.Tick(s_last_box_fire, sup_cfg, 0.05f);
        IF_CHECK(s_key5_downs == 2u, "G9-d 最后一箱 (boxes=1) 0 针剂应再次触发 5 键按下 (key5=%zu)", s_key5_downs);
        auto s_last_box_done = make_sup_snap(2, true, 0, 0x5002u); // 同一背包 0x5002 从 1 -> 0
        tac.Tick(s_last_box_done, sup_cfg, 0.20f);
        IF_CHECK(s_last_box_done.auto_supply_triggered_count == 1u,
                 "G9-d 补给背包最后一箱 (1 -> 0) 消耗必须正确计入 auto_supply_triggered_count==1 (实际=%u)",
                 s_last_box_done.auto_supply_triggered_count);

        // G9-e [Aud-B #7]: 切世界阻断帧 (world_ptr 0x1000 -> 0x2000) 即使 0 针剂紧急模式也绝不可按出 5 键，必须等新世界有效帧稳定后才恢复
        for (int step = 0; step < 6; ++step) {
            auto s_w1 = make_sup_snap(2, true, 2, 0x5003u);
            s_w1.world_ptr = 0x1000ULL;
            tac.Tick(s_w1, sup_cfg, 0.25f);
        }
        const std::size_t key5_before_switch = s_key5_downs;
        auto s_switch_frame = make_sup_snap(0, true, 2, 0x5003u);
        s_switch_frame.world_ptr = 0x2000ULL; // world_ptr 切换当帧
        tac.Tick(s_switch_frame, sup_cfg, 0.05f);
        IF_CHECK(s_key5_downs == key5_before_switch,
                 "G9-e [Aud-B #7] world_ptr 切换阻断当帧绝不可在紧急模式下按出 5 键 (before=%zu, after=%zu)",
                 key5_before_switch, s_key5_downs);

        // 新世界下一稳定有效帧恢复触发（此时 5 键处于按下保持态，供 G9-f 检验卸载 16 轮退避释放）
        auto s_new_world_stable = make_sup_snap(0, true, 2, 0x5003u);
        s_new_world_stable.world_ptr = 0x2000ULL;
        tac.Tick(s_new_world_stable, sup_cfg, 0.05f);
        IF_CHECK(s_key5_downs == key5_before_switch + 1u && tac.GetHeldScanKeyCountForTesting() == 1u,
                 "G9-e [Aud-B #7] 新世界稳定有效帧应恢复紧急补给按下 5 键 (downs=%zu, held=%zu)",
                 s_key5_downs, tac.GetHeldScanKeyCountForTesting());

        // G9-f [Aud-B #8]: Shutdown() / Reset() 面对前 6 次 KeyUp 发送失败（突破旧版 3 次放弃阈值），必须经退避重试在第 7 次成功释放归零！
        static std::size_t s_key5_up_attempts = 0u;
        s_key5_up_attempts = 0u;
        auto flaky_keyup_sender = [](std::uint16_t scan, bool key_up) noexcept -> bool {
            if (key_up && scan == 0x06u) {
                ++s_key5_up_attempts;
                return (s_key5_up_attempts >= 7u); // 前 6 次返回 false，第 7 次返回 true
            }
            return true;
        };
        icefeather::TacticalActionsManager::SetScanKeySenderForTesting(flaky_keyup_sender);
        tac.Shutdown();
        IF_CHECK(s_key5_up_attempts == 7u && tac.GetHeldScanKeyCountForTesting() == 0u,
                 "G9-f [Aud-B #8] Shutdown 必须带退避重试 >3 次直至第 7 次成功释放按键台账 (attempts=%zu, held=%zu)",
                 s_key5_up_attempts, tac.GetHeldScanKeyCountForTesting());

        icefeather::TacticalActionsManager::SetForegroundOverrideForTesting(-1);
        icefeather::TacticalActionsManager::SetScanKeySenderForTesting(nullptr);
        icefeather::TacticalActionsManager::SetInputInjectionMutedForTesting(true);
    }
#endif

#if IF_TEST_HAS_ENEMIES && IF_TEST_HAS_SQUAD
    // ------------------------------------------------------------------------
    // G10 (Aud-A #2 / #4 / #5 专项回归):
    //   - Aud-A #4: UnitObject + 8 句柄见证 (unit_ref) 不匹配时拒绝发布错位坐标
    //   - Aud-A #2: LocalUser 缺槽位映射行时按 peer_id 对齐 io_snapshot.squad，绝不强塞 slot 0 撞车
    //   - Aud-A #5: 非积分采集帧 (update_kill_stats==false) 切入 PostMissionMvp 时强制刷新积分并结算挂起死亡后再锁 MVP
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        // [Aud-A #4] 破坏 UnitObject+8 的 unit_ref 见证字段，ResolveUnitWorldPosition 必须返回 false
        const std::uintptr_t us      = mockw::Get<std::uint64_t>(g.exe_base() + mockw::kExeRva_UnitStorage);
        const std::uintptr_t us_objs = us ? mockw::Get<std::uint64_t>(us + mockw::off::kUS_Objects) : 0u;
        const std::uint32_t  u_idx   = w.p[0].avatar_unit & 0x3FFFFFu;
        const std::uintptr_t u_obj   = us_objs ? mockw::Get<std::uint64_t>(us_objs + u_idx * 8u) : 0u;
        if (u_obj != 0u) {
            mockw::Journal j_wit;
            j_wit.Write32(u_obj + 8u, w.p[0].avatar_unit ^ 0x00400000u); // 篡改对象内句柄代数见证
            float bad_pos[3]{};
            const bool resolved = icefeather::SquadReader::ResolveUnitWorldPosition(w.p[0].avatar_unit, bad_pos);
            j_wit.Restore();
            IF_CHECK(!resolved, "G10 [Aud-A #4] UnitObject+8 句柄见证不匹配时 ResolveUnitWorldPosition 必须返回 false");
        }

        // [Aud-A #2 & #5] LocalUser 无槽位映射时按 peer_id 归属 squad[p1_slot]，且 update_kill_stats==false 帧切入 PostMissionMvp 强制刷新结算 MVP
        constexpr std::uint64_t kHashCharger = 0x1A7FCDFF98C664B0ULL;
        constexpr std::uint32_t kNearUnitRef = (3u << 22) | 21u;
        const std::uintptr_t pm_sub = h.Alloc(0x1000u, 16);
        const std::uintptr_t lu_sub = h.Alloc(mockw::off::kLU_Size, 4096);
        const std::uintptr_t sc_sub = h.Alloc(mockw::off::kSC_Records + mockw::off::kSC_Stride * 4u + 0x100u, 4096);
        const std::uintptr_t pd0    = h.Alloc(24u, 8);
        const std::uintptr_t pd1    = h.Alloc(24u, 8);
        const std::uintptr_t d0_blk = h.Alloc(64u * 0x148u, 16);
        const std::uintptr_t d1_blk = h.Alloc(64u * 0x148u, 16);
        const std::uintptr_t hp        = h.Alloc(0x1100u, 16);
        const std::uintptr_t desc_arr  = h.Alloc(8u * 8u, 16);
        const std::uintptr_t rt_arr    = h.Alloc(8u * mockw::off::kHP_Stride, 16);
        const std::uintptr_t ext_arr   = h.Alloc(8u * mockw::off::kHP_ExtStride, 16);
        const std::uintptr_t desc_pool = h.Alloc(8u * 24u, 16);

        if (pm_sub && lu_sub && sc_sub && pd0 && pd1 && d0_blk && d1_blk &&
            hp && desc_arr && rt_arr && ext_arr && desc_pool) {
            constexpr std::uint32_t kP0Eid  = 0x0001A100u;
            constexpr std::uint32_t kP1Eid  = 0x0001A101u;
            constexpr std::uint64_t kP0Peer = 0x0110000100D00001ULL;
            constexpr std::uint64_t kP1Peer = 0x0110000100D00002ULL;

            mockw::PutDescriptor(pd0, 0xCCCC000000000000ULL, kP0Eid, 0u, 32767u, 1u);
            mockw::PutDescriptor(pd1, 0xCCCC000000000000ULL, kP1Eid, 0u, 32767u, 1u);
            mockw::Put<std::uint32_t>(pm_sub + mockw::off::kPM_Count, 2u);
            mockw::Put<std::uint64_t>(pm_sub + mockw::off::kPM_Descriptors + 0u * 8u, pd0);
            mockw::Put<std::uint64_t>(pm_sub + mockw::off::kPM_Descriptors + 1u * 8u, pd1);
            mockw::Put<std::uint64_t>(pm_sub + mockw::off::kPM_Peers + 0u * mockw::off::kPM_PeerStride, kP0Peer);
            mockw::Put<std::uint64_t>(pm_sub + mockw::off::kPM_Peers + 1u * mockw::off::kPM_PeerStride, kP1Peer);

            // 故意令 LocalUser slot_count = 0（无任何槽位映射行），检验是否按 peer_id 对齐 snap.squad 而不全塞入 slot 0！
            mockw::Put<std::uint64_t>(lu_sub + mockw::off::kLU_LocalPeer, kP0Peer);
            mockw::Put<std::uint32_t>(lu_sub + mockw::off::kLU_SlotCount, 0u);

            const std::uintptr_t rec0 = sc_sub + mockw::off::kSC_Records + 0u * mockw::off::kSC_Stride;
            const std::uintptr_t rec1 = sc_sub + mockw::off::kSC_Records + 1u * mockw::off::kSC_Stride;
            mockw::BuildHashMap(h, rec0, {{mockw::kScoreKills, 0u}, {mockw::kScoreDeaths, 0u}, {mockw::kScoreTeamKills, 0u}}, 16, mockw::kDefaultMult, 20u);
            mockw::BuildHashMap(h, rec1, {{mockw::kScoreKills, 0u}, {mockw::kScoreDeaths, 0u}, {mockw::kScoreTeamKills, 0u}}, 16, mockw::kDefaultMult, 20u);
            mockw::Put<std::uint64_t>(d0_blk + 0u, 0xDA01ULL);
            mockw::Put<std::uint32_t>(d0_blk + 8u, mockw::kScoreKills);
            mockw::Put<std::int32_t>(d0_blk + 12u, 10);
            mockw::Put<std::uint64_t>(rec0 + 0x18u, d0_blk);
            mockw::Put<std::uint64_t>(d1_blk + 0u, 0xDA02ULL);
            mockw::Put<std::uint32_t>(d1_blk + 8u, mockw::kScoreKills);
            mockw::Put<std::int32_t>(d1_blk + 12u, 20);
            mockw::Put<std::uint64_t>(rec1 + 0x18u, d1_blk);
            mockw::BuildHashMap(h, sc_sub + mockw::off::kSC_Map, {{kP0Eid, 0u}, {kP1Eid, 1u}}, 16);

            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Capacity, 8u);
            mockw::Put<std::uint32_t>(hp + mockw::off::kHP_Count, 1u);
            mockw::Put<std::uint64_t>(hp + mockw::off::kHP_Descriptors, desc_arr);
            mockw::Put<std::uint64_t>(hp + mockw::off::kHP_Records, rt_arr);
            mockw::Put<std::uint64_t>(hp + mockw::off::kHP_Ext, ext_arr);
            mockw::PutDescriptor(desc_pool, kHashCharger, 0x00097001u, kNearUnitRef, 600u, 0u);
            mockw::Put<std::uint64_t>(desc_arr + 0u, desc_pool);
            mockw::Put<std::int32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 1500);
            mockw::Put<std::uint32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 0u);
            mockw::Put<std::int32_t>(ext_arr + 0u * mockw::off::kHP_ExtStride + mockw::off::kHP_ExtMax, 1500);

            icefeather::WorldHudFrameSnapshot snap2p{};
            icefeather::SquadReader::ReadSquadSnapshot(snap2p, false);
            snap2p.squad[w.p[2].slot] = icefeather::SquadMemberSnapshot{};
            snap2p.squad[w.p[3].slot] = icefeather::SquadMemberSnapshot{};
            snap2p.squad_count = 2;
            snap2p.squad[p0_slot].peer_id = kP0Peer;
            snap2p.squad[p1_slot].peer_id = kP1Peer;

            mockw::Journal j;
            j.Write64(g.base() + mockw::kRva_PlayerManager, pm_sub);
            j.Write64(g.base() + mockw::kRva_LocalUser, lu_sub);
            j.Write64(g.base() + mockw::kRva_ScoreManager, sc_sub);
            j.Write64(g.base() + mockw::kRva_Health, hp);

            icefeather::WorldEnemiesReader r{};
            icefeather::WorldHudFrameSnapshot s1 = snap2p;
            r.ReadFrame(s1, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
            IF_CHECK(s1.kill_stats[p0_slot].total_kills == 10 && s1.kill_stats[p1_slot].total_kills == 20,
                     "G10 [Aud-A #2] LocalUser 缺槽位映射时必须按 peer_id 归属 squad 槽位 (p0=%d, p1=%d)",
                     s1.kill_stats[p0_slot].total_kills, s1.kill_stats[p1_slot].total_kills);

            // P1 击杀强袭虫 (20 -> 21)，下一帧直接以 update_kill_stats=false 切入 PostMissionMvp：
            // 必须强制刷新官方积分并结算该重甲击杀后再锁存 MVP！
            mockw::Put<std::int32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 0);
            mockw::Put<std::uint32_t>(rt_arr + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);
            mockw::Put<std::int32_t>(d1_blk + 12u, 21);

            icefeather::WorldHudFrameSnapshot s_mvp = snap2p;
            s_mvp.phase = icefeather::GamePhase::PostMissionMvp;
            r.ReadFrame(s_mvp, pipe.cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, /*update_kill_stats=*/false);
            IF_CHECK(s_mvp.kill_stats[p1_slot].total_kills == 21 &&
                         s_mvp.kill_stats[p1_slot].heavy_kills == 1 &&
                         s_mvp.kill_mvp_slot == p1_slot &&
                         s_mvp.heavy_mvp_slot == p1_slot,
                     "G10 [Aud-A #5] update_kill_stats==false 帧切入 PostMissionMvp 必须强制刷新积分并结算死亡后再锁 MVP (p1_k=%d, p1_h=%d, kmvp=%d, hmvp=%d)",
                     s_mvp.kill_stats[p1_slot].total_kills,
                     s_mvp.kill_stats[p1_slot].heavy_kills,
                     s_mvp.kill_mvp_slot,
                     s_mvp.heavy_mvp_slot);
            j.Restore();
        }
    }
#endif

    pipe.ResetAll();
    std::printf("  用例 G Bug #1 / Bug #2 与 01–06 全模块审计修补专项回归测试全部完毕！\n");
}

// ----------------------------------------------------------------------------
// 用例 H：实机 7 项核心缺陷全面回归套件 (H1/H2/H4/H5)
//   - H5: 相机微缩放 (0.85x / 0.92x / 1.15x) 归一化容差与退化拒绝 + Diagnostics 诊断字段
//   - H2: 本地潜兵支援武器拾取 -> 开火至空仓 -> 热量武器/单发筒子切换 -> 阵亡 -> 新 avatar_entity_id/unit_ref 复活全状态机
//   - (H1 Menu/Pause 防误杀与 H4 QScan 全量回归待对应模块接口定稿后立即补齐)
// ----------------------------------------------------------------------------
void CaseH_RealMachineRegressionSuite(AllPipeline& pipe, mockw::MockGame& g, const mockw::ExpectedWorld& w) {
    std::printf("\n[用例 H] 实机核心缺陷全面回归套件\n");
    g_stage.store("H-实机全面回归");
    pipe.ResetAll();
    icefeather::SetMockGameDllBaseForTesting(g.base(), true);
#if IF_TEST_HAS_SQUAD
    icefeather::SquadReader::SetMockExeBaseForTesting(g.exe_base());
#endif
#if IF_TEST_HAS_ENEMIES
    icefeather::WorldEnemiesReader::SetMockExeBaseForTesting(g.exe_base());
#endif

#if IF_TEST_HAS_SQUAD
    // ------------------------------------------------------------------------
    // H1: Menu/Pause 防误杀回归 + EncounterDirector mission_stage (0->1->2) 地面开火绝不退回 Loading
    //   - HudManager(*0x02E28788)+0x24E399 == 1 但 MenuSystem+0x891 == 0 且无阻塞模态 -> false (bit2 仅诊断)
    //   - MenuSystem+0x891 == 1 -> true (bit0)
    //   - UiModalManager(*0x02E38160) 放行非阻塞模态 (primary=0/15/34, secondary=0/8/13)，
    //     拦截阻塞模态 (primary=1/18/26, secondary=1/4 -> bit1)
    //   - mission_mgr(*0x02CE1F20)+0xAC8 在地面任务中由 0 -> 1 (首次开火) -> 2 始终保持 InMission
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        constexpr std::uint32_t kRvaHudMgr  = 0x02E28788u;
        constexpr std::uint32_t kRvaModal   = 0x02E38160u;
        constexpr std::uint32_t kOffHudHide = 0x24E399u;
        constexpr std::uint32_t kOffModalP  = 0x4294u;
        constexpr std::uint32_t kOffModalS  = 0x4298u;

        mockw::Arena& h = g.heap();
        const std::uintptr_t hud_mgr = h.Alloc(kOffHudHide + 0x100u, 4096);
        const std::uintptr_t modal   = h.Alloc(kOffModalS + 0x100u, 4096);
        const std::uintptr_t menu    = h.Alloc(0x1000u, 16);
        const std::uintptr_t mission = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_MissionManager);
        if (hud_mgr && modal && menu && mission) {
            mockw::Journal j;
            j.Write64(g.base() + kRvaHudMgr, hud_mgr);
            j.Write64(g.base() + kRvaModal, modal);
            j.Write64(g.base() + mockw::kRva_UiScreenManager, menu);

            // (a) 地面任务中 mission_stage 0 -> 1 (首次开火警戒) -> 2 始终返回 InMission
            for (std::uint32_t st : {0u, 1u, 2u}) {
                j.Write32(mission + mockw::off::kMission_Stage, st);
                icefeather::PhaseDiagnostics pdiag{};
                const auto ph = icefeather::SquadReader::ReadGamePhase(pdiag);
                IF_CHECK(ph == icefeather::GamePhase::InMission && pdiag.phase == icefeather::GamePhase::InMission &&
                             pdiag.mission_stage == st,
                         "H1-a 地面作战 mission_stage=%u 必须保持 InMission (实际 phase=%u)",
                         st, static_cast<unsigned>(ph));
            }

            // (b) HudManager+0x24E399 == 1 但 MenuSystem+0x891 == 0 且无阻塞模态 -> 必须返回 false，仅置诊断 bit2
            mockw::Put<std::uint8_t>(hud_mgr + kOffHudHide, 1u);
            mockw::Put<std::uint8_t>(menu + 0x891u, 0u);
            mockw::Put<std::uint32_t>(modal + kOffModalP, 0u);
            mockw::Put<std::uint32_t>(modal + kOffModalS, 0u);
            {
                const auto probe = icefeather::SquadReader::ProbePauseOrModMenu(icefeather::GamePhase::InMission);
                const bool in_pause = icefeather::SquadReader::IsInPauseOrModMenu(icefeather::GamePhase::InMission);
                IF_CHECK(!in_pause && !probe.in_menu &&
                             (probe.trigger_mask & icefeather::kPauseMask_Hud24E399) != 0u &&
                             (probe.trigger_mask & icefeather::kPauseMask_Menu891) == 0u &&
                             (probe.trigger_mask & icefeather::kPauseMask_Modal) == 0u,
                         "H1-b HudManager+0x24E399==1 单独不得误杀 HUD (in_pause=%d probe=%d mask=0x%X)",
                         in_pause ? 1 : 0, probe.in_menu ? 1 : 0, probe.trigger_mask);
            }

            // (c) 非阻塞模态 (primary=15 Hologram / 34 OldReward; secondary=8 ItemReceived / 13 WeaponCustomizationUnlock) -> false
            const std::uint32_t non_block_p[2] = {15u, 34u};
            for (std::uint32_t mp : non_block_p) {
                mockw::Put<std::uint32_t>(modal + kOffModalP, mp);
                mockw::Put<std::uint32_t>(modal + kOffModalS, 0u);
                IF_CHECK(!icefeather::SquadReader::IsInPauseOrModMenu(icefeather::GamePhase::InMission),
                         "H1-c 非阻塞 primary 模态 %u 不得误判为暂停", mp);
            }
            mockw::Put<std::uint32_t>(modal + kOffModalP, 0u);
            const std::uint32_t non_block_s[2] = {8u, 13u};
            for (std::uint32_t ms : non_block_s) {
                mockw::Put<std::uint32_t>(modal + kOffModalS, ms);
                IF_CHECK(!icefeather::SquadReader::IsInPauseOrModMenu(icefeather::GamePhase::InMission),
                         "H1-c 非阻塞 secondary 弹窗 %u 不得误判为暂停", ms);
            }
            mockw::Put<std::uint32_t>(modal + kOffModalS, 0u);

            // (d) MenuSystem+0x891 == 1 -> true (bit0)
            mockw::Put<std::uint8_t>(hud_mgr + kOffHudHide, 0u);
            mockw::Put<std::uint8_t>(menu + 0x891u, 1u);
            {
                const auto probe = icefeather::SquadReader::ProbePauseOrModMenu(icefeather::GamePhase::InMission);
                IF_CHECK(probe.in_menu && icefeather::SquadReader::IsInPauseOrModMenu(icefeather::GamePhase::InMission) &&
                             (probe.trigger_mask & icefeather::kPauseMask_Menu891) != 0u,
                         "H1-d MenuSystem+0x891==1 必须返回 true 且置 bit0 (probe=%d mask=0x%X)",
                         probe.in_menu ? 1 : 0, probe.trigger_mask);
            }
            mockw::Put<std::uint8_t>(menu + 0x891u, 0u);

            // (e) 确认阻塞模态 (primary=1 Main / 18 InitialSettings / 26 Bindings; secondary=1 Exit / 4 Generic) -> true (bit1)
            for (std::uint32_t mp : {1u, 18u, 26u}) {
                mockw::Put<std::uint32_t>(modal + kOffModalP, mp);
                const auto probe = icefeather::SquadReader::ProbePauseOrModMenu(icefeather::GamePhase::InMission);
                IF_CHECK(probe.in_menu && (probe.trigger_mask & icefeather::kPauseMask_Modal) != 0u &&
                             probe.modal_primary == mp,
                         "H1-e 阻塞 primary 模态 %u 必须返回 true 且置 bit1 (probe=%d mask=0x%X)",
                         mp, probe.in_menu ? 1 : 0, probe.trigger_mask);
            }
            mockw::Put<std::uint32_t>(modal + kOffModalP, 0u);
            for (std::uint32_t ms : {1u, 4u}) {
                mockw::Put<std::uint32_t>(modal + kOffModalS, ms);
                const auto probe = icefeather::SquadReader::ProbePauseOrModMenu(icefeather::GamePhase::InMission);
                IF_CHECK(probe.in_menu && (probe.trigger_mask & icefeather::kPauseMask_Modal) != 0u &&
                             probe.modal_secondary == ms,
                         "H1-e 阻塞 secondary 弹窗 %u 必须返回 true 且置 bit1 (probe=%d mask=0x%X)",
                         ms, probe.in_menu ? 1 : 0, probe.trigger_mask);
            }
            mockw::Put<std::uint32_t>(modal + kOffModalS, 0u);

            // (f) 明确的结算界面 (modal_primary=13 MissionEnd / 23 MissionSummary) -> PostMissionMvp
            for (std::uint32_t mp : {13u, 23u}) {
                mockw::Put<std::uint32_t>(modal + kOffModalP, mp);
                const auto ph = icefeather::SquadReader::ReadGamePhase();
                IF_CHECK(ph == icefeather::GamePhase::PostMissionMvp,
                         "H1-f 结算模态 primary=%u 必须进入 PostMissionMvp (实际 phase=%u)",
                         mp, static_cast<unsigned>(ph));
            }
            mockw::Put<std::uint32_t>(modal + kOffModalP, 0u);

            j.Restore();
        }
    }
#endif

#if IF_TEST_HAS_ENEMIES
    // ------------------------------------------------------------------------
    // H5: 相机矩阵容差与归一化回归 (0.85x / 0.92x / 1.15x 通过, 0.10x / 10.0x 拒绝)
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        const std::uintptr_t cam = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_CameraManager);
        if (cam != 0u) {
            mockw::Journal j;
            icefeather::WorldEnemiesReader er{};
            er.SetViewportHint(1920.0f, 1080.0f);

            auto write_cam_rows = [&](const float (&rows)[4][4]) {
                const auto* bytes = reinterpret_cast<const std::uint8_t*>(rows);
                j.WriteBytes(cam + mockw::off::kCam_PoseRows, bytes, 32u);
                j.WriteBytes(cam + mockw::off::kCam_PoseRows + 32u, bytes + 32u, 32u);
            };

            const float valid_scales[3] = {0.85f, 0.92f, 1.15f};
            for (float sc : valid_scales) {
                const float rows[4][4] = {
                    {sc,   0.0f, 0.0f, 0.0f},
                    {0.0f, sc,   0.0f, 0.0f},
                    {0.0f, 0.0f, sc,   0.0f},
                    {w.p[0].pos[0], w.p[0].pos[1] - 4.0f, w.p[0].pos[2] + 1.8f, 1.0f},
                };
                write_cam_rows(rows);

                icefeather::WorldHudFrameSnapshot snap{};
                const bool ok = er.ReadCameraViewProjection(snap);
                const auto diag = er.GetDiagnostics();
                const float fwd_len = std::sqrt(
                    snap.camera_fwd[0] * snap.camera_fwd[0] +
                    snap.camera_fwd[1] * snap.camera_fwd[1] +
                    snap.camera_fwd[2] * snap.camera_fwd[2]);

                IF_CHECK(ok && snap.view_proj_valid && diag.camera_ok &&
                             diag.camera_reject_reason != nullptr &&
                             std::strcmp(diag.camera_reject_reason, "ok") == 0 &&
                             std::fabs(fwd_len - 1.0f) < 1e-3f,
                         "H5 微缩放 %.2fx 正交相机矩阵必须通过归一化并输出 view_proj_valid==true (ok=%d vp=%d diag_ok=%d reason=%s fwd_len=%.4f)",
                         sc, ok ? 1 : 0, snap.view_proj_valid ? 1 : 0, diag.camera_ok ? 1 : 0,
                         diag.camera_reject_reason ? diag.camera_reject_reason : "null", fwd_len);

                // 验证相机前方 20m 世界点可正常投影到屏幕中心附近
                const float front_pt[3] = {
                    snap.camera_pos[0], snap.camera_pos[1] + 20.0f, snap.camera_pos[2]
                };
                float sx = 0.0f, sy = 0.0f;
                bool on_scr = false;
                const bool proj_ok = icefeather::WorldEnemiesReader::ProjectWorldToScreen(
                    snap.view_proj, front_pt, 1920.0f, 1080.0f, sx, sy, on_scr);
                IF_CHECK(proj_ok && on_scr && std::fabs(sx - 960.0f) < 2.0f && std::fabs(sy - 540.0f) < 2.0f,
                         "H5 微缩放 %.2fx 归一化后前方点投影必须精准居中 (proj=%d on=%d sx=%.1f sy=%.1f)",
                         sc, proj_ok ? 1 : 0, on_scr ? 1 : 0, sx, sy);
            }

            // 退化尺度 (0.10x 与 10.0x) 仍必须被严格拦截，并报告 basis_len_out_of_range
            const float bad_scales[2] = {0.10f, 10.0f};
            for (float sc : bad_scales) {
                const float rows[4][4] = {
                    {sc,   0.0f, 0.0f, 0.0f},
                    {0.0f, sc,   0.0f, 0.0f},
                    {0.0f, 0.0f, sc,   0.0f},
                    {w.p[0].pos[0], w.p[0].pos[1] - 4.0f, w.p[0].pos[2] + 1.8f, 1.0f},
                };
                write_cam_rows(rows);

                icefeather::WorldHudFrameSnapshot snap{};
                const bool ok = er.ReadCameraViewProjection(snap);
                const auto diag = er.GetDiagnostics();
                IF_CHECK(!ok && !snap.view_proj_valid && !diag.camera_ok &&
                             diag.camera_reject_reason != nullptr &&
                             std::strcmp(diag.camera_reject_reason, "basis_len_out_of_range") == 0,
                         "H5 极端退化尺度 %.2fx 必须拒绝并给出 basis_len_out_of_range (ok=%d vp=%d reason=%s)",
                         sc, ok ? 1 : 0, snap.view_proj_valid ? 1 : 0,
                         diag.camera_reject_reason ? diag.camera_reject_reason : "null");
            }
            j.Restore();
        }
    }
#endif

#if IF_TEST_HAS_SQUAD && IF_TEST_HAS_EQUIP
    // ------------------------------------------------------------------------
    // H2 (Reader 侧): 支援武器拾取 -> 连续开火至空仓 -> 阵亡 -> 新 avatar_entity_id/unit_ref 复活全状态机
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        mockw::Arena& h = g.heap();
        const std::uintptr_t pm      = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_PlayerManager);
        const std::uintptr_t es      = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_EntitySystemRoot);
        const std::uintptr_t hp      = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_Health);
        const std::uintptr_t inv     = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_Inventory);
        const std::uintptr_t mag     = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_WeaponMagazine);
        const std::uintptr_t us      = mockw::Get<std::uint64_t>(g.exe_base() + mockw::kExeRva_UnitStorage);
        const std::uintptr_t hp_rec  = hp ? mockw::Get<std::uint64_t>(hp + mockw::off::kHP_Records) : 0u;
        const std::uintptr_t inv_rows = inv ? mockw::Get<std::uint64_t>(inv + mockw::off::kINV_Rows) : 0u;
        const std::uintptr_t mag_rows = mag ? mockw::Get<std::uint64_t>(mag + mockw::off::kMAG_Rows) : 0u;
        const std::uintptr_t mag_other = mag ? mockw::Get<std::uint64_t>(mag + mockw::off::kMAG_Other) : 0u;

        if (pm && es && hp && inv && mag && us && hp_rec && inv_rows && mag_rows && mag_other) {
            mockw::Journal j;
            icefeather::EquipmentReader::ResetCache();

            // 阶段 1: 本地潜兵 P0 拾取支持武器 (切换为 EAT-17 / 弹匣型支援武器) 并连续开火至空仓
            const std::uint32_t p0_slot = w.p[0].slot;
            j.Write32(inv_rows + 0u * mockw::off::kINV_Stride + 8u, w.p[3].support); // P0 装备 EAT-17
            j.Write32(inv_rows + 0u * mockw::off::kINV_Stride + 28u, 3u);            // 切到支援武器槽位

            // 装填 1 发 -> 开火后归 0（mag_rows 布局：+0 spares, +4 rounds, +8 chamber_empty）
            j.Write32(mag_rows + 4u * 12u + 0u, 1u);
            j.Write32(mag_rows + 4u * 12u + 4u, 1u);
            const std::uint8_t chamber_loaded = 0u;
            j.WriteBytes(mag_rows + 4u * 12u + 8u, &chamber_loaded, 1u);
            {
                icefeather::WorldHudFrameSnapshot s1{};
                icefeather::SquadReader::ReadSquadSnapshot(s1, false);
                icefeather::EquipmentReader::ReadSquadEquipment(s1, true);
                const auto& m0 = s1.squad[p0_slot];
                IF_CHECK(m0.valid && m0.is_local && m0.is_alive && m0.support.valid &&
                             m0.support.rounds_in_mag == 1 && FiniteSnapshotInvariants(s1),
                         "H2-1 拾取支援武器后 P0 必须保持存活且支援武器读数准确 (valid=%d alive=%d sup=%d rounds=%d)",
                         m0.valid ? 1 : 0, m0.is_alive ? 1 : 0, m0.support.valid ? 1 : 0, m0.support.rounds_in_mag);
            }

            // 连续开火至空仓 (rounds=0, spares=0, chamber_empty=1)
            j.Write32(mag_rows + 4u * 12u + 0u, 0u);
            j.Write32(mag_rows + 4u * 12u + 4u, 0u);
            const std::uint8_t chamber_empty = 1u;
            j.WriteBytes(mag_rows + 4u * 12u + 8u, &chamber_empty, 1u);
            {
                icefeather::WorldHudFrameSnapshot s2{};
                icefeather::SquadReader::ReadSquadSnapshot(s2, false);
                icefeather::EquipmentReader::ReadSquadEquipment(s2, true);
                const auto& m0 = s2.squad[p0_slot];
                IF_CHECK(m0.valid && m0.is_local && m0.is_alive && m0.support.valid &&
                             m0.support.rounds_in_mag == 0 && FiniteSnapshotInvariants(s2),
                         "H2-2 支援武器开火打空后 P0 不得失联或损坏 (valid=%d alive=%d sup=%d rounds=%d)",
                         m0.valid ? 1 : 0, m0.is_alive ? 1 : 0, m0.support.valid ? 1 : 0, m0.support.rounds_in_mag);
            }

            // 阶段 2: 阵亡 (hp=0, life=2)
            j.Write32(hp_rec + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 0u);
            j.Write32(hp_rec + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);
            {
                icefeather::WorldHudFrameSnapshot s3{};
                icefeather::SquadReader::ReadSquadSnapshot(s3, false);
                icefeather::EquipmentReader::ReadSquadEquipment(s3, true);
                const auto& m0 = s3.squad[p0_slot];
                IF_CHECK(m0.valid && m0.is_local && !m0.is_alive && m0.hp <= 0.0f && FiniteSnapshotInvariants(s3),
                         "H2-3 P0 阵亡期间必须保持 valid+is_local 且 is_alive==false, hp==0 (valid=%d alive=%d hp=%.1f)",
                         m0.valid ? 1 : 0, m0.is_alive ? 1 : 0, m0.hp);
            }

            // 阶段 3: 以全新的 avatar_entity_id / unit_ref / netid 复活！
            const std::uint32_t new_avatar_ent   = 0x00055555u;
            const std::uint32_t new_avatar_netid = 55u;
            const std::uint32_t new_avatar_unit  = (4u << 22) | 30u; // 新 UnitStorage 槽位 30, gen=4
            const std::uint32_t new_desc_slot    = 40u;

            // 注册新 UnitStorage 对象与位姿
            const std::uintptr_t us_objs = mockw::Get<std::uint64_t>(us + mockw::off::kUS_Objects);
            const std::uintptr_t us_gens = mockw::Get<std::uint64_t>(us + mockw::off::kUS_Gens);
            const std::uintptr_t new_uobj  = h.Alloc(0x100, 16);
            const std::uintptr_t new_upose = h.Alloc(0x100, 16);
            if (us_objs && us_gens && new_uobj && new_upose) {
                const float respawn_pos[3] = {w.p[0].pos[0] + 15.0f, w.p[0].pos[1] + 22.0f, w.p[0].pos[2] + 1.0f};
                mockw::Put<std::uint32_t>(new_uobj + 8u, new_avatar_unit); // UnitObject+8 句柄代数见证
                mockw::Put<std::uint64_t>(new_uobj + mockw::off::kUO_Poses, new_upose);
                std::memcpy(reinterpret_cast<void*>(new_upose + mockw::off::kPose_Trans), respawn_pos, sizeof(respawn_pos));
                j.Write64(us_objs + 30u * 8u, new_uobj);
                const std::uint8_t new_gen = 4u;
                j.WriteBytes(us_gens + 30u, &new_gen, 1u); // us_gens 为 uint8_t[] 1B 步长！

                // 在 EntitySystemRoot 注册新 avatar 描述符并更新 PlayerManager[0].avatar_netid
                const std::uintptr_t new_desc_addr = es + mockw::off::kES_Descriptors + new_desc_slot * 24u;
                const std::uint8_t saved_desc[24]{};
                (void)saved_desc;
                j.Write64(new_desc_addr + 0u, mockw::kTypeAvatar);
                j.Write32(new_desc_addr + 8u, new_avatar_ent);
                j.Write32(new_desc_addr + 12u, new_avatar_unit);
                j.Write32(new_desc_addr + 16u, new_avatar_netid);
                j.Write32(new_desc_addr + 20u, 1u);

                // 重建临时 NetworkMap / EntityMap 仅需把新表头写入 Journal 保护的旧位置
                const std::uintptr_t saved_net_map_slots = mockw::Get<std::uint64_t>(es + mockw::off::kES_NetworkMap + 0u);
                (void)saved_net_map_slots;
                mockw::KV net_kv_new = {{new_avatar_netid, new_desc_slot}};
                for (std::uint32_t i = 1u; i < w.count; ++i) {
                    net_kv_new.emplace_back(w.p[i].avatar_netid, i * 5u);
                }
                const std::uintptr_t tmp_net_hdr = h.Alloc(32, 16);
                mockw::BuildHashMap(h, tmp_net_hdr, net_kv_new, 64);
                j.WriteBytes(es + mockw::off::kES_NetworkMap,
                             reinterpret_cast<const void*>(tmp_net_hdr), 32);

                // 更新 HealthComponent[0] 指向新 avatar 并恢复满血存活 (hp=100, life=0)
                const std::uintptr_t hp_desc = mockw::Get<std::uint64_t>(hp + mockw::off::kHP_Descriptors);
                j.Write64(hp_desc + 0u * 8u, new_desc_addr);
                j.Write32(hp_rec + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 100u);
                j.Write32(hp_rec + 0u * mockw::off::kHP_Stride + mockw::off::kHP_Life, 0u);
                mockw::KV hp_kv_new = {{new_avatar_ent, 0u}};
                for (std::uint32_t i = 1u; i < w.count; ++i) {
                    hp_kv_new.emplace_back(w.p[i].avatar_entity, i);
                }
                const std::uintptr_t tmp_hp_hdr = h.Alloc(32, 16);
                mockw::BuildHashMap(h, tmp_hp_hdr, hp_kv_new, 64);
                j.WriteBytes(hp + mockw::off::kHP_Map,
                             reinterpret_cast<const void*>(tmp_hp_hdr), 32);

                // 更新 InventoryComponent[0] 指向新 avatar
                const std::uintptr_t inv_back = mockw::Get<std::uint64_t>(inv + mockw::off::kINV_Back);
                j.Write64(inv_back + 0u * 8u, new_desc_addr);
                mockw::KV inv_kv_new = {{new_avatar_ent, 0u}};
                for (std::uint32_t i = 1u; i < w.count; ++i) {
                    inv_kv_new.emplace_back(w.p[i].avatar_entity, i);
                }
                const std::uintptr_t tmp_inv_hdr = h.Alloc(32, 16);
                mockw::BuildHashMap(h, tmp_inv_hdr, inv_kv_new, 64);
                j.WriteBytes(inv + mockw::off::kINV_Map,
                             reinterpret_cast<const void*>(tmp_inv_hdr), 32);

                // PlayerManager[0] 绑定新 avatar_netid
                j.Write32(pm + mockw::off::kPM_AvatarId + 0u * mockw::off::kPM_AvatarStride, new_avatar_netid);

                icefeather::WorldHudFrameSnapshot s4{};
                icefeather::SquadReader::ReadSquadSnapshot(s4, false);
                icefeather::EquipmentReader::ReadSquadEquipment(s4, true);
                const auto& m0 = s4.squad[p0_slot];
                const std::uint32_t unpacked_ent  = icefeather::UnpackAvatarEntityId(m0.unit_ref);
                const std::uint32_t unpacked_unit = icefeather::UnpackStingrayUnitRef(m0.unit_ref);

                IF_CHECK(m0.valid && m0.is_local && m0.is_alive && m0.hp >= 99.0f &&
                             unpacked_ent == new_avatar_ent && unpacked_unit == new_avatar_unit &&
                             m0.world_pos_valid &&
                             std::fabs(m0.world_pos[0] - respawn_pos[0]) < 1e-2f &&
                             std::fabs(m0.world_pos[1] - respawn_pos[1]) < 1e-2f &&
                             m0.primary.valid && m0.support.valid && FiniteSnapshotInvariants(s4),
                         "H2-4 新 avatar_entity_id/unit_ref 复活后必须立即恢复存活、坐标与装备读数 "
                         "(valid=%d alive=%d hp=%.1f ent=0x%X unit=0x%X pos_ok=%d pri=%d sup=%d)",
                         m0.valid ? 1 : 0, m0.is_alive ? 1 : 0, m0.hp,
                         unpacked_ent, unpacked_unit, m0.world_pos_valid ? 1 : 0,
                         m0.primary.valid ? 1 : 0, m0.support.valid ? 1 : 0);
            }

            j.Restore();
            icefeather::EquipmentReader::ResetCache();
        }
    }
#endif

#if IF_TEST_HAS_TACTICAL && IF_TEST_HAS_ENEMIES && IF_TEST_HAS_SQUAD
    // ------------------------------------------------------------------------
    // H4: QScan 核心逻辑与实时跟随全面回归
    //   - death == 1 活体必被捕获，death == 2 尸体必被过滤
    //   - 未进 110 项静态表但命中 hd2_catalog (0x089833D2880D9E06) 或 4B FactionComponent (2/4/8) 必能入列
    //   - !local_member->world_pos_valid 时自动回退 snapshot.camera_pos 正常运行 (used_cam_origin==true)
    //   - 敌人世界坐标 Frame1 -> Frame2 移动时，连续两帧 QScan world_pos 与投影屏幕坐标同步实时移动
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        constexpr std::uint32_t kRvaFaction      = 0x02CE1E78u;
        constexpr std::uint64_t kHashCatalogOnly = 0x089833D2880D9E06ULL; // Incendiary MG Raider (在 hd2_catalog, 不在旧 110 静态表)
        constexpr std::uint64_t kHashModBug      = 0xCAFEBABE99887766ULL; // 纯 Mod 变种 -> 4B FactionComponent==2 (虫族)
        constexpr std::uint64_t kHashModBot      = 0xCAFEBABE11220044ULL; // 纯 Mod 变种 -> 4B FactionComponent==8 (机器人)
        constexpr std::uint64_t kHashCorpse      = 0x1A7FCDFF98C664B0ULL; // 强袭虫尸体 (death==2)

        constexpr std::uint32_t kEntCat   = 0x000A1001u;
        constexpr std::uint32_t kEntBug   = 0x000A1002u;
        constexpr std::uint32_t kEntBot   = 0x000A1003u;
        constexpr std::uint32_t kEntDead  = 0x000A1004u;

        constexpr std::uint32_t kUnitCat  = (3u << 22) | 41u;
        constexpr std::uint32_t kUnitBug  = (3u << 22) | 42u;
        constexpr std::uint32_t kUnitBot  = (3u << 22) | 43u;
        constexpr std::uint32_t kUnitDead = (3u << 22) | 44u;

        mockw::Arena& h = g.heap();
        const std::uintptr_t us      = mockw::Get<std::uint64_t>(g.exe_base() + mockw::kExeRva_UnitStorage);
        const std::uintptr_t us_objs = us ? mockw::Get<std::uint64_t>(us + mockw::off::kUS_Objects) : 0u;
        const std::uintptr_t us_gens = us ? mockw::Get<std::uint64_t>(us + mockw::off::kUS_Gens) : 0u;
        const std::uintptr_t es      = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_EntitySystemRoot);

        if (us && us_objs && us_gens && es) {
            mockw::Journal j;

            auto bind_enemy_unit = [&](std::uint32_t uref, float x, float y, float z) -> std::uintptr_t {
                const std::uint32_t idx   = uref & 0x3FFFFFu;
                const std::uintptr_t uobj = h.Alloc(0x200, 16);
                const std::uintptr_t pose = h.Alloc(0x100, 16);
                if (!uobj || !pose) return 0u;
                mockw::Put<std::uint32_t>(uobj + 8u, uref);
                mockw::Put<std::uint64_t>(uobj + mockw::off::kUO_Poses, pose);
                const float p[3] = {x, y, z};
                std::memcpy(reinterpret_cast<void*>(pose + mockw::off::kPose_Trans), p, sizeof(p));
                const std::uint8_t gen = static_cast<std::uint8_t>((uref >> 22) & 0xFFu);
                j.Write64(us_objs + idx * 8u, uobj);
                j.WriteBytes(us_gens + idx, &gen, 1u);
                return pose;
            };

            const float pos_cat_f1[3] = {w.p[0].pos[0] - 5.0f, w.p[0].pos[1] + 20.0f, w.p[0].pos[2] + 0.5f};
            const float pos_cat_f2[3] = {w.p[0].pos[0] + 6.0f, w.p[0].pos[1] + 24.0f, w.p[0].pos[2] + 1.0f};
            const std::uintptr_t pose_cat = bind_enemy_unit(kUnitCat, pos_cat_f1[0], pos_cat_f1[1], pos_cat_f1[2]);
            bind_enemy_unit(kUnitBug,  w.p[0].pos[0] + 2.0f, w.p[0].pos[1] + 18.0f, w.p[0].pos[2]);
            bind_enemy_unit(kUnitBot,  w.p[0].pos[0] - 2.0f, w.p[0].pos[1] + 26.0f, w.p[0].pos[2]);
            bind_enemy_unit(kUnitDead, w.p[0].pos[0] + 1.0f, w.p[0].pos[1] + 16.0f, w.p[0].pos[2]);

            // 构造独立 HealthComponent 表（仅放这 4 个测试敌人）
            const std::uintptr_t hp_mgr  = h.Alloc(0x1100, 16);
            const std::uintptr_t hp_desc = h.Alloc(8u * 8u, 16);
            const std::uintptr_t hp_rec  = h.Alloc(mockw::off::kHP_Stride * 8u, 16);
            const std::uintptr_t hp_ext  = h.Alloc(mockw::off::kHP_ExtStride * 8u, 16);
            const std::uintptr_t d_arr   = h.Alloc(24u * 4u, 16);

            // 构造 4B FactionComponent 表 (+0x12050 map, +0x12078 uint32_t[])
            const std::uintptr_t fac_mgr  = h.Alloc(0x13000, 4096);
            const std::uintptr_t fac_rows = h.Alloc(4u * 8u, 16);

            if (pose_cat && hp_mgr && hp_desc && hp_rec && hp_ext && d_arr && fac_mgr && fac_rows) {
                auto put_hp_enemy = [&](std::uint32_t idx, std::uint64_t type_hash, std::uint32_t eid,
                                        std::uint32_t uref, std::int32_t cur_hp, std::int32_t max_hp,
                                        std::uint32_t death_state) {
                    const std::uintptr_t d = d_arr + idx * 24u;
                    mockw::PutDescriptor(d, type_hash, eid, uref, 32767u, 0u);
                    mockw::Put<std::uint64_t>(hp_desc + idx * 8u, d);
                    mockw::Put<std::int32_t>(hp_rec + idx * mockw::off::kHP_Stride + mockw::off::kHP_Amount, cur_hp);
                    mockw::Put<std::uint32_t>(hp_rec + idx * mockw::off::kHP_Stride + mockw::off::kHP_Life, death_state);
                    mockw::Put<std::int32_t>(hp_ext + idx * mockw::off::kHP_ExtStride + mockw::off::kHP_ExtMax, max_hp);
                };

                put_hp_enemy(0u, kHashCatalogOnly, kEntCat,  kUnitCat,  150, 200, 1u); // death==1 活体 + hd2_catalog
                put_hp_enemy(1u, kHashModBug,      kEntBug,  kUnitBug,  250, 300, 0u); // death==0 活体 + Faction==2
                put_hp_enemy(2u, kHashModBot,      kEntBot,  kUnitBot,  200, 300, 1u); // death==1 活体 + Faction==8
                put_hp_enemy(3u, kHashCorpse,      kEntDead, kUnitDead, 500, 1800, 2u); // death==2 尸体 (必过滤)

                mockw::Put<std::uint32_t>(hp_mgr + mockw::off::kHP_Capacity, 8u);
                mockw::Put<std::uint32_t>(hp_mgr + mockw::off::kHP_Count, 4u);
                mockw::Put<std::uint64_t>(hp_mgr + mockw::off::kHP_Descriptors, hp_desc);
                mockw::Put<std::uint64_t>(hp_mgr + mockw::off::kHP_Records, hp_rec);
                mockw::Put<std::uint64_t>(hp_mgr + mockw::off::kHP_Ext, hp_ext);
                mockw::BuildHashMap(h, hp_mgr + mockw::off::kHP_Map,
                                    {{kEntCat, 0u}, {kEntBug, 1u}, {kEntBot, 2u}, {kEntDead, 3u}}, 16);

                mockw::Put<std::uint32_t>(fac_rows + 0u * 4u, 2u); // 虫族
                mockw::Put<std::uint32_t>(fac_rows + 1u * 4u, 8u); // 机器人
                mockw::BuildHashMap(h, fac_mgr + 0x12050u, {{kEntBug, 0u}, {kEntBot, 1u}}, 16);
                mockw::Put<std::uint64_t>(fac_mgr + 0x12078u, fac_rows);

                j.Write64(g.base() + mockw::kRva_Health, hp_mgr);
                j.Write64(g.base() + kRvaFaction, fac_mgr);

                icefeather::Settings q_cfg = pipe.cfg;
                q_cfg.master.enabled        = true;
                q_cfg.master.mod_squad      = true;
                q_cfg.qscan.enabled         = true;
                q_cfg.qscan.auto_scan       = true;
                q_cfg.qscan.auto_interval_s = 10.0f;
                q_cfg.qscan.range_m         = 75.0f;
                q_cfg.qscan.heavy_only      = false;
                q_cfg.qscan.max_targets     = 15;

                icefeather::WorldEnemiesReader er{};
                er.SetViewportHint(1920.0f, 1080.0f);
                icefeather::TacticalActionsManager tm{};

                // Frame 1: 正常本地坐标，验证 death==1/hd2_catalog/4B Faction 全捕获 + death==2 过滤
                icefeather::WorldHudFrameSnapshot s1{};
                icefeather::SquadReader::ReadSquadSnapshot(s1, false);
                // 恢复 P0 存活标记（因为临时替换的 hp_mgr 仅含测试敌人，P0 的 Health 在该表不存在，手动确保测试聚焦 QScan）
                s1.squad[w.p[0].slot].valid           = true;
                s1.squad[w.p[0].slot].is_local        = true;
                s1.squad[w.p[0].slot].is_alive        = true;
                s1.squad[w.p[0].slot].hp              = 100.0f;
                s1.squad[w.p[0].slot].world_pos_valid = true;
                std::memcpy(s1.squad[w.p[0].slot].world_pos, w.p[0].pos, sizeof(w.p[0].pos));

                er.ReadCameraViewProjection(s1);
                tm.Tick(s1, q_cfg, 1.0f / 60.0f);

                auto find_qscan = [](const icefeather::WorldHudFrameSnapshot& s, std::uint32_t eid)
                    -> const icefeather::QScanTargetItem* {
                    for (int i = 0; i < s.qscan_count; ++i) {
                        if (s.qscan_targets[i].valid && s.qscan_targets[i].entity_id == eid) {
                            return &s.qscan_targets[i];
                        }
                    }
                    return nullptr;
                };

                const auto* q_cat_1  = find_qscan(s1, kEntCat);
                const auto* q_bug_1  = find_qscan(s1, kEntBug);
                const auto* q_bot_1  = find_qscan(s1, kEntBot);
                const auto* q_dead_1 = find_qscan(s1, kEntDead);
                const auto qdiag_1   = tm.GetLastQScanDiagnostics();

                IF_CHECK(q_cat_1 != nullptr && q_bug_1 != nullptr && q_bot_1 != nullptr && q_dead_1 == nullptr &&
                             qdiag_1.emitted_cnt >= 3u && qdiag_1.abort_reason != nullptr &&
                             std::strcmp(qdiag_1.abort_reason, "ok") == 0,
                         "H4-1 QScan 必须捕获 death==1+hd2_catalog(%d) / Faction==2(%d) / death==1+Faction==8(%d) 并过滤 death==2(%d) (emitted=%u reason=%s)",
                         q_cat_1 ? 1 : 0, q_bug_1 ? 1 : 0, q_bot_1 ? 1 : 0, q_dead_1 ? 1 : 0,
                         qdiag_1.emitted_cnt, qdiag_1.abort_reason ? qdiag_1.abort_reason : "null");

                float sx1 = 0.0f, sy1 = 0.0f;
                bool on1 = false;
                bool proj1_ok = false;
                if (q_cat_1 != nullptr) {
                    proj1_ok = icefeather::WorldEnemiesReader::ProjectWorldToScreen(
                        s1.view_proj, q_cat_1->world_pos, 1920.0f, 1080.0f, sx1, sy1, on1);
                }

                // Frame 2: 移动 kEntCat 到 pos_cat_f2 且令 !local_member->world_pos_valid (触发 camera_pos 原点回退!)
                std::memcpy(reinterpret_cast<void*>(pose_cat + mockw::off::kPose_Trans), pos_cat_f2, sizeof(pos_cat_f2));

                icefeather::WorldHudFrameSnapshot s2 = s1;
                s2.qscan_count  = 0;
                s2.qscan_active = false;
                s2.squad[w.p[0].slot].world_pos_valid = false;
                s2.squad[w.p[0].slot].world_pos[0]    = 0.0f;
                s2.squad[w.p[0].slot].world_pos[1]    = 0.0f;
                s2.squad[w.p[0].slot].world_pos[2]    = 0.0f;

                er.ReadCameraViewProjection(s2);
                tm.Tick(s2, q_cfg, 1.0f / 60.0f);

                const auto* q_cat_2 = find_qscan(s2, kEntCat);
                const auto qdiag_2  = tm.GetLastQScanDiagnostics();

                float sx2 = 0.0f, sy2 = 0.0f;
                bool on2 = false;
                bool proj2_ok = false;
                if (q_cat_2 != nullptr) {
                    proj2_ok = icefeather::WorldEnemiesReader::ProjectWorldToScreen(
                        s2.view_proj, q_cat_2->world_pos, 1920.0f, 1080.0f, sx2, sy2, on2);
                }

                IF_CHECK(qdiag_2.used_cam_origin && qdiag_2.origin_ok && q_cat_2 != nullptr &&
                             std::fabs(q_cat_2->world_pos[0] - pos_cat_f2[0]) < 1e-2f &&
                             std::fabs(q_cat_2->world_pos[1] - pos_cat_f2[1]) < 1e-2f &&
                             proj1_ok && proj2_ok && on1 && on2 && std::fabs(sx2 - sx1) > 10.0f,
                         "H4-2 !world_pos_valid 必须回退 camera_pos (cam=%d ok=%d) 且 Frame2 移动目标 world_pos=(%.1f,%.1f) 投影 sx=%.1f->%.1f 同步跟随",
                         qdiag_2.used_cam_origin ? 1 : 0, qdiag_2.origin_ok ? 1 : 0,
                         q_cat_2 ? q_cat_2->world_pos[0] : 0.0f, q_cat_2 ? q_cat_2->world_pos[1] : 0.0f,
                         sx1, sx2);
            }

            j.Restore();
        }
    }
#endif

    pipe.ResetAll();
    std::printf("  用例 H 实机核心缺陷全面回归套件执行完毕！\n");
}

// ----------------------------------------------------------------------------
// 用例 I：03 飞鹰 500kg 自动重装全链路 & 04 Tab 小地图/全本人装备读取回归 (Test A + Test B)
// ----------------------------------------------------------------------------
void CaseI_Eagle500kgAndMinimapGearSuite(AllPipeline& pipe, mockw::MockGame& g, const mockw::ExpectedWorld& w) {
    std::printf("\n[用例 I] Test A (03 飞鹰 500kg 自动重装) & Test B (04 Tab 原生小地图 + 全本人装备)\n");
    g_stage.store("I-飞鹰与小地图");
    pipe.ResetAll();
    icefeather::SetMockGameDllBaseForTesting(g.base(), true);
#if IF_TEST_HAS_SQUAD
    icefeather::SquadReader::SetMockExeBaseForTesting(g.exe_base());
#endif
#if IF_TEST_HAS_ENEMIES
    icefeather::WorldEnemiesReader::SetMockExeBaseForTesting(g.exe_base());
#endif

#if IF_TEST_HAS_TACTICAL && IF_TEST_HAS_SQUAD
    // ========================================================================
    // Test A: 03 飞鹰 500kg 自动重装回归
    //   A1: 500kg 仅剩 1 发 + nearby=0 + multi_total_mode=true + 仅见过 max=1 但 has_rearm_row=true
    //       + 战备位于第 5 格 (local_ready_slots_, 超过前 4 格 HUD 窗口) + 玩家改绑方向键 -> 必触发!
    //   A2: nearby >= enemy_limit -> 绝不触发!
    //   A3: rearm_cooling == true -> 绝不触发!
    // ========================================================================
    {
        struct CapturedKeyEvt {
            std::uint16_t scan;
            bool          up;
        };
        static std::vector<CapturedKeyEvt> s_key_events;
        s_key_events.clear();
        auto capture_sender = +[](std::uint16_t sc, bool key_up) noexcept -> bool {
            s_key_events.push_back(CapturedKeyEvt{sc, key_up});
            return true;
        };

        mockw::Arena& h = g.heap();
        const std::uintptr_t sr = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_StratagemRoot);
        const std::uintptr_t clk = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_StratagemClock);
        const std::uintptr_t hp = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_Health);

        if (sr && clk && hp) {
            // 为 EagleRearm (kind=51) 注册真实序列 {Up(1), Up(1), Left(4), Up(1), Right(2)}
            const std::uintptr_t info51 = h.Alloc(0x100, 16);
            const std::uintptr_t code51 = h.Alloc(64, 16);
            if (info51 && code51) {
                const std::uint32_t dirs51[5] = {1u, 1u, 4u, 1u, 2u};
                std::memcpy(reinterpret_cast<void*>(code51), dirs51, sizeof(dirs51));
                mockw::Put<std::uint32_t>(info51 + 0x00, 51u);
                mockw::Put<std::uint64_t>(info51 + 0x40, code51);
                mockw::Put<std::uint32_t>(info51 + 0x48, 5u);
                mockw::Put<float>(info51 + 0x68, 120.0f);
            }

            const std::uintptr_t holder0 = sr + 0u * mockw::off::kStrat_Stride;
            const std::uintptr_t state0  = holder0 + mockw::off::kStrat_StateOff;

            auto write_strat_entry = [](mockw::Journal& j, std::uintptr_t state_addr, std::uint32_t idx,
                                        std::uint32_t kind, std::uint32_t uses,
                                        std::uint8_t granted09, std::uint8_t granted0A,
                                        std::uint64_t finish_us) {
                const std::uintptr_t e = state_addr + mockw::off::kStrat_Entries + idx * 0x30u;
                j.Write32(e + 0x00, kind);
                j.Write32(e + 0x04, uses);
                j.WriteBytes(e + 0x09, &granted09, 1u);
                j.WriteBytes(e + 0x0A, &granted0A, 1u);
                const std::uint64_t dur = (finish_us > 0ULL) ? 5'000'000ULL : 0ULL;
                j.Write64(e + 0x10, dur);
                j.Write64(e + 0x18, finish_us);
            };

            icefeather::Settings e_cfg = pipe.cfg;
            e_cfg.master.enabled            = true;
            e_cfg.master.mod_eagle          = true;
            e_cfg.master.audio_enabled      = false;
            e_cfg.eagle.enabled             = true;
            e_cfg.eagle.safe_radius_m       = 75.0f;
            e_cfg.eagle.enemy_limit         = 30;
            e_cfg.eagle.multi_total_mode    = true;
            e_cfg.eagle.total_uses_threshold = 2;
            e_cfg.eagle.uses_bomb_500kg     = 1;
            e_cfg.eagle.check_interval_s    = 2.0f;
            e_cfg.eagle.input_interval_ms   = 15;
            e_cfg.eagle.toast_enabled       = true;

            // --- A1: 500kg 剩 1 发 (第 5 格 local_ready_slots_) + nearby=0 + has_rearm_row=true + 箭头改键 ---
            {
                mockw::Journal j;
                if (info51 && code51) {
                    j.Write64(g.base() + mockw::kRva_StratagemInfoTable + 51u * 8u, info51);
                }
                // 把 MockGame 原有的 2 个测试敌人置为死亡 (life = 2) -> nearby == 0
                j.Write32(g.boss_hp_rec_addr + mockw::off::kHP_Life, 2u);
                j.Write32(g.boss_hp_rec_addr + mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);

                // 写入 6 个战备：0..3 为普通/补给战备占满前 4 格，第 5 格(idx=4) 为 500kg (uses=1)，第 6 格(idx=5) 为 EagleRearm (kind=51, 可用未冷却)
                j.Write32(state0 + mockw::off::kStrat_EntryCnt, 6u);
                write_strat_entry(j, state0, 0u, 34u, 0xFFFFFFFFu, 1u, 1u, 0ULL);
                write_strat_entry(j, state0, 1u, 34u, 0xFFFFFFFFu, 1u, 1u, 0ULL);
                write_strat_entry(j, state0, 2u, 34u, 0xFFFFFFFFu, 1u, 1u, 0ULL);
                write_strat_entry(j, state0, 3u, 34u, 0xFFFFFFFFu, 1u, 1u, 0ULL);
                write_strat_entry(j, state0, 4u, 3u,  1u,          1u, 1u, 0ULL); // Eagle500kg uses=1 @ slot 5
                write_strat_entry(j, state0, 5u, 51u, 0xFFFFFFFFu, 1u, 1u, 0ULL); // EagleRearm row ready

                icefeather::TacticalActionsManager tac{};
                icefeather::TacticalActionsManager::SetAudioMutedForTesting(true);
                icefeather::TacticalActionsManager::SetInputInjectionMutedForTesting(false);
                icefeather::TacticalActionsManager::SetForegroundOverrideForTesting(1);
                icefeather::TacticalActionsManager::SetScanKeySenderForTesting(capture_sender);
                icefeather::TacticalActionsManager::SetEagleKeyBindingsForTesting(
                    0x1Du, false, 0xE048u, 0xE04Du, 0xE050u, 0xE04Bu);

                icefeather::WorldHudFrameSnapshot snap{};
                icefeather::SquadReader::ReadSquadSnapshot(snap, false);
                bool eagle_in_top4 = false;
                for (int si = 0; si < 4; ++si) {
                    if (snap.squad[w.p[0].slot].stratagems[si].valid &&
                        snap.squad[w.p[0].slot].stratagems[si].is_eagle) {
                        eagle_in_top4 = true;
                    }
                }

                for (int t = 0; t < 160; ++t) {
                    snap.eagle_rearm_suggested = false;
                    tac.Tick(snap, e_cfg, 0.05f);
                }

                const auto ediag = tac.GetLastEagleDiagnostics();
                bool saw_open_down = false, saw_open_up = false;
                bool saw_up = false, saw_left = false, saw_right = false;
                for (const auto& ev : s_key_events) {
                    if (ev.scan == 0x1Du && !ev.up) saw_open_down = true;
                    if (ev.scan == 0x1Du && ev.up)  saw_open_up   = true;
                    if (ev.scan == 0xE048u && !ev.up) saw_up      = true;
                    if (ev.scan == 0xE04Bu && !ev.up) saw_left    = true;
                    if (ev.scan == 0xE04Du && !ev.up) saw_right   = true;
                }

                IF_CHECK(!eagle_in_top4 &&
                             snap.eagle_rearm_triggered_count == 1u &&
                             ediag.has_rearm_row &&
                             ediag.local_slot_count >= 5 &&
                             ediag.eagle_count == 1 &&
                             ediag.bomb_500kg_uses == 1 &&
                             ediag.nearby_enemies == 0 &&
                             saw_open_down && saw_open_up &&
                             saw_up && saw_left && saw_right &&
                             tac.GetHeldScanKeyCountForTesting() == 0u,
                         "Test A1 (500kg剩1+slot>=5+has_rearm_row+multi_total_mode+方向键注入) 失败: top4=%d trig=%u rearm_row=%d slots=%d eagles=%d 500=%d/%d nearby=%d keys(open=%d/%d,dir=%d/%d/%d) held=%zu reason=%s",
                         eagle_in_top4 ? 1 : 0, snap.eagle_rearm_triggered_count,
                         ediag.has_rearm_row ? 1 : 0, ediag.local_slot_count, ediag.eagle_count,
                         ediag.bomb_500kg_uses, ediag.bomb_500kg_max, ediag.nearby_enemies,
                         saw_open_down ? 1 : 0, saw_open_up ? 1 : 0,
                         saw_up ? 1 : 0, saw_left ? 1 : 0, saw_right ? 1 : 0,
                         tac.GetHeldScanKeyCountForTesting(),
                         ediag.block_reason ? ediag.block_reason : "null");

                tac.Reset();
                icefeather::TacticalActionsManager::SetScanKeySenderForTesting(nullptr);
                icefeather::TacticalActionsManager::SetEagleKeyBindingsForTesting(0u, false, 0u, 0u, 0u, 0u);
                icefeather::TacticalActionsManager::SetForegroundOverrideForTesting(-1);
                j.Restore();
            }

            // --- A2: nearby >= enemy_limit 时绝不触发 ---
            {
                s_key_events.clear();
                constexpr std::uint32_t kEnemyCnt = 12u;
                const std::uintptr_t us      = mockw::Get<std::uint64_t>(g.exe_base() + mockw::kExeRva_UnitStorage);
                const std::uintptr_t us_objs = us ? mockw::Get<std::uint64_t>(us + mockw::off::kUS_Objects) : 0u;
                const std::uintptr_t us_gens = us ? mockw::Get<std::uint64_t>(us + mockw::off::kUS_Gens) : 0u;
                const std::uintptr_t hp_mgr  = h.Alloc(0x1100, 16);
                const std::uintptr_t hp_desc = h.Alloc(8u * kEnemyCnt, 16);
                const std::uintptr_t hp_rec  = h.Alloc(mockw::off::kHP_Stride * kEnemyCnt, 16);
                const std::uintptr_t hp_ext  = h.Alloc(mockw::off::kHP_ExtStride * kEnemyCnt, 16);
                const std::uintptr_t d_arr   = h.Alloc(24u * kEnemyCnt, 16);

                if (us_objs && us_gens && hp_mgr && hp_desc && hp_rec && hp_ext && d_arr) {
                    mockw::Journal j;
                    if (info51 && code51) {
                        j.Write64(g.base() + mockw::kRva_StratagemInfoTable + 51u * 8u, info51);
                    }
                    j.Write32(state0 + mockw::off::kStrat_EntryCnt, 6u);
                    write_strat_entry(j, state0, 0u, 34u, 0xFFFFFFFFu, 1u, 1u, 0ULL);
                    write_strat_entry(j, state0, 1u, 34u, 0xFFFFFFFFu, 1u, 1u, 0ULL);
                    write_strat_entry(j, state0, 2u, 34u, 0xFFFFFFFFu, 1u, 1u, 0ULL);
                    write_strat_entry(j, state0, 3u, 34u, 0xFFFFFFFFu, 1u, 1u, 0ULL);
                    write_strat_entry(j, state0, 4u, 3u,  1u,          1u, 1u, 0ULL);
                    write_strat_entry(j, state0, 5u, 51u, 0xFFFFFFFFu, 1u, 1u, 0ULL);

                    std::vector<std::pair<std::uint32_t, std::uint32_t>> hp_kv;
                    for (std::uint32_t ei = 0u; ei < kEnemyCnt; ++ei) {
                        const std::uint32_t idx  = 45u + ei;
                        const std::uint32_t uref = (2u << 22) | idx;
                        const std::uint32_t eid  = 0x000B2000u + ei;
                        const std::uintptr_t uobj = h.Alloc(0x200, 16);
                        const std::uintptr_t pose = h.Alloc(0x100, 16);
                        if (!uobj || !pose) break;
                        mockw::Put<std::uint32_t>(uobj + 8u, uref);
                        mockw::Put<std::uint64_t>(uobj + mockw::off::kUO_Poses, pose);
                        const float ep[3] = {w.p[0].pos[0] + 10.0f + static_cast<float>(ei), w.p[0].pos[1] + 15.0f, w.p[0].pos[2]};
                        std::memcpy(reinterpret_cast<void*>(pose + mockw::off::kPose_Trans), ep, sizeof(ep));
                        const std::uint8_t gen = static_cast<std::uint8_t>((uref >> 22) & 0xFFu);
                        j.Write64(us_objs + idx * 8u, uobj);
                        j.WriteBytes(us_gens + idx, &gen, 1u);

                        const std::uintptr_t d = d_arr + ei * 24u;
                        mockw::PutDescriptor(d, 0x1A7FCDFF98C664B0ULL, eid, uref, 32767u, 0u);
                        mockw::Put<std::uint64_t>(hp_desc + ei * 8u, d);
                        mockw::Put<std::int32_t>(hp_rec + ei * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 1200);
                        mockw::Put<std::uint32_t>(hp_rec + ei * mockw::off::kHP_Stride + mockw::off::kHP_Life, 0u);
                        mockw::Put<std::int32_t>(hp_ext + ei * mockw::off::kHP_ExtStride + mockw::off::kHP_ExtMax, 1600);
                        hp_kv.emplace_back(eid, ei);
                    }
                    mockw::Put<std::uint32_t>(hp_mgr + mockw::off::kHP_Capacity, 16u);
                    mockw::Put<std::uint32_t>(hp_mgr + mockw::off::kHP_Count, kEnemyCnt);
                    mockw::Put<std::uint64_t>(hp_mgr + mockw::off::kHP_Descriptors, hp_desc);
                    mockw::Put<std::uint64_t>(hp_mgr + mockw::off::kHP_Records, hp_rec);
                    mockw::Put<std::uint64_t>(hp_mgr + mockw::off::kHP_Ext, hp_ext);
                    mockw::BuildHashMap(h, hp_mgr + mockw::off::kHP_Map, hp_kv, 32);
                    j.Write64(g.base() + mockw::kRva_Health, hp_mgr);

                    icefeather::Settings e_cfg_lim = e_cfg;
                    e_cfg_lim.eagle.enemy_limit = 10; // nearby=12 >= 10 -> 拦截

                    icefeather::TacticalActionsManager tac_lim{};
                    icefeather::TacticalActionsManager::SetAudioMutedForTesting(true);
                    icefeather::TacticalActionsManager::SetInputInjectionMutedForTesting(false);
                    icefeather::TacticalActionsManager::SetForegroundOverrideForTesting(1);
                    icefeather::TacticalActionsManager::SetScanKeySenderForTesting(capture_sender);

                    icefeather::WorldHudFrameSnapshot snap{};
                    icefeather::SquadReader::ReadSquadSnapshot(snap, false);
                    snap.squad[w.p[0].slot].valid           = true;
                    snap.squad[w.p[0].slot].is_local        = true;
                    snap.squad[w.p[0].slot].is_alive        = true;
                    snap.squad[w.p[0].slot].world_pos_valid = true;
                    std::memcpy(snap.squad[w.p[0].slot].world_pos, w.p[0].pos, sizeof(w.p[0].pos));

                    for (int t = 0; t < 80; ++t) {
                        tac_lim.Tick(snap, e_cfg_lim, 0.05f);
                    }
                    const auto ediag = tac_lim.GetLastEagleDiagnostics();
                    IF_CHECK(snap.eagle_rearm_triggered_count == 0u &&
                                 ediag.nearby_enemies >= 10 &&
                                 ediag.block_reason != nullptr &&
                                 std::strcmp(ediag.block_reason, "enemy_count_not_low") == 0 &&
                                 s_key_events.empty(),
                             "Test A2 (nearby >= enemy_limit 拦截) 失败: trig=%u nearby=%d reason=%s keys=%zu",
                             snap.eagle_rearm_triggered_count, ediag.nearby_enemies,
                             ediag.block_reason ? ediag.block_reason : "null", s_key_events.size());

                    tac_lim.Reset();
                    icefeather::TacticalActionsManager::SetScanKeySenderForTesting(nullptr);
                    icefeather::TacticalActionsManager::SetForegroundOverrideForTesting(-1);
                    j.Restore();
                }
            }

            // --- A3: 正在重装冷却 (rearm_cooling == true) 时绝不触发 ---
            {
                s_key_events.clear();
                mockw::Journal j;
                if (info51 && code51) {
                    j.Write64(g.base() + mockw::kRva_StratagemInfoTable + 51u * 8u, info51);
                }
                j.Write32(g.boss_hp_rec_addr + mockw::off::kHP_Life, 2u);
                j.Write32(g.boss_hp_rec_addr + mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);

                j.Write32(state0 + mockw::off::kStrat_EntryCnt, 6u);
                write_strat_entry(j, state0, 0u, 34u, 0xFFFFFFFFu, 1u, 1u, 0ULL);
                write_strat_entry(j, state0, 1u, 34u, 0xFFFFFFFFu, 1u, 1u, 0ULL);
                write_strat_entry(j, state0, 2u, 34u, 0xFFFFFFFFu, 1u, 1u, 0ULL);
                write_strat_entry(j, state0, 3u, 34u, 0xFFFFFFFFu, 1u, 1u, 0ULL);
                write_strat_entry(j, state0, 4u, 3u,  1u,          1u, 1u, 0ULL);
                write_strat_entry(j, state0, 5u, 51u, 0xFFFFFFFFu, 1u, 1u, 150'000'000ULL); // 冷却剩余 50s

                icefeather::TacticalActionsManager tac_cool{};
                icefeather::TacticalActionsManager::SetAudioMutedForTesting(true);
                icefeather::TacticalActionsManager::SetInputInjectionMutedForTesting(false);
                icefeather::TacticalActionsManager::SetForegroundOverrideForTesting(1);
                icefeather::TacticalActionsManager::SetScanKeySenderForTesting(capture_sender);

                icefeather::WorldHudFrameSnapshot snap{};
                icefeather::SquadReader::ReadSquadSnapshot(snap, false);
                for (int t = 0; t < 80; ++t) {
                    tac_cool.Tick(snap, e_cfg, 0.05f);
                }
                const auto ediag = tac_cool.GetLastEagleDiagnostics();
                IF_CHECK(snap.eagle_rearm_triggered_count == 0u &&
                             ediag.rearm_cooling &&
                             ediag.block_reason != nullptr &&
                             std::strcmp(ediag.block_reason, "rearm_cooling") == 0 &&
                             s_key_events.empty(),
                         "Test A3 (rearm_cooling 拦截) 失败: trig=%u cooling=%d reason=%s keys=%zu",
                         snap.eagle_rearm_triggered_count, ediag.rearm_cooling ? 1 : 0,
                         ediag.block_reason ? ediag.block_reason : "null", s_key_events.size());

                tac_cool.Reset();
                icefeather::TacticalActionsManager::SetScanKeySenderForTesting(nullptr);
                icefeather::TacticalActionsManager::SetForegroundOverrideForTesting(-1);
                j.Restore();
            }

            // --- A4: PlayerProgression + StatModManager 可读且实锤未升级 (max_uses==1) 时，即使 has_rearm_row=true 也绝不误触发 ---
            {
                s_key_events.clear();
                const std::uintptr_t prog_mgr = h.Alloc(0xE0000u, 4096);
                const std::uintptr_t stat_mgr = h.Alloc(0x4000u, 16);
                const std::uintptr_t info3    = h.Alloc(0x100u, 16);
                if (prog_mgr && stat_mgr && info3) {
                    mockw::Put<std::uint32_t>(info3 + 0x00, 3u);
                    mockw::Put<std::uint32_t>(info3 + 0x04, 1003u);
                    mockw::Put<std::uint32_t>(info3 + 0x50, 1u); // 未升级基础次数 = 1
                    mockw::Put<float>(info3 + 0x68, 120.0f);

                    mockw::Journal j;
                    if (info51 && code51) {
                        j.Write64(g.base() + mockw::kRva_StratagemInfoTable + 51u * 8u, info51);
                    }
                    j.Write64(g.base() + mockw::kRva_StratagemInfoTable + 3u * 8u, info3);
                    j.Write64(g.base() + 0x02E38230u, prog_mgr); // kPlayerProgressionPtr
                    j.Write64(g.base() + 0x02CE2040u, stat_mgr); // kStatModManagerPtr
                    j.Write32(g.boss_hp_rec_addr + mockw::off::kHP_Life, 2u);
                    j.Write32(g.boss_hp_rec_addr + mockw::off::kHP_Stride + mockw::off::kHP_Life, 2u);

                    j.Write32(state0 + mockw::off::kStrat_EntryCnt, 6u);
                    write_strat_entry(j, state0, 0u, 34u, 0xFFFFFFFFu, 1u, 1u, 0ULL);
                    write_strat_entry(j, state0, 1u, 34u, 0xFFFFFFFFu, 1u, 1u, 0ULL);
                    write_strat_entry(j, state0, 2u, 34u, 0xFFFFFFFFu, 1u, 1u, 0ULL);
                    write_strat_entry(j, state0, 3u, 34u, 0xFFFFFFFFu, 1u, 1u, 0ULL);
                    write_strat_entry(j, state0, 4u, 3u,  1u,          1u, 1u, 0ULL); // 1/1 满载
                    write_strat_entry(j, state0, 5u, 51u, 0xFFFFFFFFu, 1u, 1u, 0ULL); // has_rearm_row=true

                    icefeather::TacticalActionsManager tac_unupg{};
                    icefeather::TacticalActionsManager::SetAudioMutedForTesting(true);
                    icefeather::TacticalActionsManager::SetInputInjectionMutedForTesting(false);
                    icefeather::TacticalActionsManager::SetForegroundOverrideForTesting(1);
                    icefeather::TacticalActionsManager::SetScanKeySenderForTesting(capture_sender);

                    icefeather::WorldHudFrameSnapshot snap{};
                    icefeather::SquadReader::ReadSquadSnapshot(snap, false);
                    for (int t = 0; t < 80; ++t) {
                        tac_unupg.Tick(snap, e_cfg, 0.05f);
                    }
                    const auto ediag = tac_unupg.GetLastEagleDiagnostics();
                    IF_CHECK(snap.eagle_rearm_triggered_count == 0u &&
                                 ediag.bomb_500kg_uses == 1 &&
                                 ediag.bomb_500kg_max == 1 &&
                                 ediag.block_reason != nullptr &&
                                 std::strcmp(ediag.block_reason, "eagles_fully_loaded") == 0 &&
                                 s_key_events.empty(),
                             "Test A4 (未升级 1/1 满载守卫) 失败: trig=%u 500=%d/%d reason=%s keys=%zu",
                             snap.eagle_rearm_triggered_count, ediag.bomb_500kg_uses, ediag.bomb_500kg_max,
                             ediag.block_reason ? ediag.block_reason : "null", s_key_events.size());

                    tac_unupg.Reset();
                    icefeather::TacticalActionsManager::SetScanKeySenderForTesting(nullptr);
                    icefeather::TacticalActionsManager::SetForegroundOverrideForTesting(-1);
                    j.Restore();
                }
            }
        }
    }
#endif // IF_TEST_HAS_TACTICAL && IF_TEST_HAS_SQUAD

#if IF_TEST_HAS_EQUIP
    // ========================================================================
    // Test B (Reader):
    //   B1: ReadNativeMinimapViewStatic 对 b26568081 HudManager / MissionHud /
    //       NativeMinimap / Matrix / UiModalManager / MainContext(curve) 实测读取
    //   B2: EvaluateDroppedGearState 对空弹/有弹支援武器/背包/无限弹药的分类精度
    // ========================================================================
    {
        mockw::Arena& h = g.heap();
        // HudManager 访问跨度: kHudMgr_MissionHudOff(0x24E340) + kHud_ActiveFlagOff(0x21F130) = 0x46D470
        const std::uintptr_t hud_mgr  = h.Alloc(0x480000u, 4096);
        const std::uintptr_t modal    = h.Alloc(0x5000u, 16);
        const std::uintptr_t main_ctx = h.Alloc(0xB0000u, 4096);
        IF_CHECK(hud_mgr != 0u && modal != 0u && main_ctx != 0u,
                 "Test B1 模拟 HudManager(>=0x480000)/UiModalManager/MainContext 分配必须成功");
        if (hud_mgr && modal && main_ctx) {
            mockw::Journal j;
            const std::uintptr_t hud = hud_mgr + icefeather::offsets::minimap::kHudMgr_MissionHudOff;
            const std::uintptr_t map = hud + icefeather::offsets::minimap::kHud_MinimapOff;
            const std::uintptr_t hdr = map + icefeather::offsets::minimap::kMap_HeaderOff;
            const std::uintptr_t mtx = map + icefeather::offsets::minimap::kMap_MatrixOff;

            mockw::Put<std::uint8_t>(hud_mgr + icefeather::offsets::minimap::kHudMgr_BuiltFlagOff, 1u);
            mockw::Put<std::uint8_t>(hud + icefeather::offsets::minimap::kHud_VisibleFlagOff, 1u);
            mockw::Put<std::uint8_t>(hud + icefeather::offsets::minimap::kHud_ActiveFlagOff, 1u);
            mockw::Put<std::uint8_t>(map + icefeather::offsets::minimap::kMap_ReadyFlagOff, 1u);
            mockw::Put<std::uint8_t>(map + icefeather::offsets::minimap::kMap_OpenFlagOff, 1u);

            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_OriginXOff, 120.0f);
            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_OriginYOff, 240.0f);
            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_PanXOff, 15.0f);
            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_PanYOff, -10.0f);
            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_ScaleOff, 2.5f);
            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_CenterXOff, 960.0f);
            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_CenterYOff, 540.0f);
            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_RadiusOff, 300.0f);

            mockw::Put<float>(mtx + icefeather::offsets::minimap::kMatrix_XXOff, 1.0f);
            mockw::Put<float>(mtx + icefeather::offsets::minimap::kMatrix_YXOff, -0.25f);
            mockw::Put<float>(mtx + icefeather::offsets::minimap::kMatrix_XYOff, 0.25f);
            mockw::Put<float>(mtx + icefeather::offsets::minimap::kMatrix_YYOff, 1.0f);

            mockw::Put<std::uint32_t>(modal + icefeather::offsets::minimap::kModal_PrimaryTypeOff, 0u);
            mockw::Put<std::uint32_t>(modal + icefeather::offsets::minimap::kModal_SecondaryTypeOff, 0u);
            mockw::Put<float>(main_ctx + icefeather::offsets::minimap::kMainCtx_HudCurveOff, 0.45f);

            j.Write64(g.base() + icefeather::offsets::kRvaHudManagerPtr, hud_mgr);
            j.Write64(g.base() + icefeather::offsets::kRvaUiModalManagerPtr, modal);
            j.Write64(g.base() + icefeather::offsets::kRvaGameMainContextPtr, main_ctx);

            icefeather::NativeMinimapViewState mv{};
            const bool ok_open = icefeather::EquipmentReader::ReadNativeMinimapViewStatic(mv, 1920.0f, 1080.0f);
            IF_CHECK(ok_open && mv.hud_visible && mv.ready && mv.map_open && mv.matrix_valid &&
                         std::fabs(mv.cx - 960.0f) < 1e-3f && std::fabs(mv.cy - 540.0f) < 1e-3f &&
                         std::fabs(mv.radius - 300.0f) < 1e-3f && std::fabs(mv.scale - 2.5f) < 1e-3f &&
                         std::fabs(mv.ox - 120.0f) < 1e-3f && std::fabs(mv.oy - 240.0f) < 1e-3f &&
                         std::fabs(mv.xx - 1.0f) < 1e-3f && std::fabs(mv.xy - 0.25f) < 1e-3f &&
                         std::fabs(mv.yx + 0.25f) < 1e-3f && std::fabs(mv.curve - 0.45f) < 1e-3f,
                     "Test B1 NativeMinimapView 读取字段校验失败: ok=%d vis=%d ready=%d open=%d mtx=%d cx=%.1f cy=%.1f curve=%.2f",
                     ok_open ? 1 : 0, mv.hud_visible ? 1 : 0, mv.ready ? 1 : 0,
                     mv.map_open ? 1 : 0, mv.matrix_valid ? 1 : 0, mv.cx, mv.cy, mv.curve);

            // 关闭 map_open -> map_open 必须变 false
            const std::uint8_t zero8 = 0u;
            j.WriteBytes(map + icefeather::offsets::minimap::kMap_OpenFlagOff, &zero8, 1u);
            icefeather::NativeMinimapViewState mv_closed{};
            (void)icefeather::EquipmentReader::ReadNativeMinimapViewStatic(mv_closed, 1920.0f, 1080.0f);
            IF_CHECK(!mv_closed.map_open, "Test B1 map_open==0 时 mv_closed.map_open 必须为 false");

            // 模态窗口打开 -> ready 必须变 false
            const std::uint8_t one8 = 1u;
            j.WriteBytes(map + icefeather::offsets::minimap::kMap_OpenFlagOff, &one8, 1u);
            j.Write32(modal + icefeather::offsets::minimap::kModal_PrimaryTypeOff, 2u);
            icefeather::NativeMinimapViewState mv_modal{};
            (void)icefeather::EquipmentReader::ReadNativeMinimapViewStatic(mv_modal, 1920.0f, 1080.0f);
            IF_CHECK(!mv_modal.ready, "Test B1 UiModalManager 非零时 mv_modal.ready 必须为 false");

            j.Restore();
        }

        // B2: EvaluateDroppedGearState 分类精度（空弹 vs 有弹支援武器 vs 背包 vs 无限弹药）
        {
            icefeather::EquipmentReader::GearEvalInput in_empty_eat{};
            in_empty_eat.type_hash           = mockw::kTypeEat17;
            in_empty_eat.is_backpack         = false;
            in_empty_eat.has_weapon_snapshot = true;
            in_empty_eat.weapon.valid        = true;
            in_empty_eat.weapon.rounds_in_mag = 0;
            in_empty_eat.weapon.spare_mags   = 0;
            in_empty_eat.weapon.mag_capacity = 1;
            const auto r_eat = icefeather::EquipmentReader::EvaluateDroppedGearState(in_empty_eat);
            IF_CHECK(r_eat.valid && r_eat.is_empty && r_eat.ammo_cur == 0,
                     "Test B2 空弹 EAT-17 必须判为 is_empty=true");

            icefeather::EquipmentReader::GearEvalInput in_loaded_ac{};
            in_loaded_ac.type_hash             = 0xA8CFFB316F0B5C5FULL; // AC-8 机炮
            in_loaded_ac.is_backpack           = false;
            in_loaded_ac.has_weapon_snapshot   = true;
            in_loaded_ac.weapon.valid          = true;
            in_loaded_ac.weapon.rounds_in_mag  = 8;
            in_loaded_ac.weapon.mag_capacity   = 10;
            in_loaded_ac.weapon.spare_mags     = 3;
            in_loaded_ac.weapon.max_mags       = 5;
            const auto r_ac = icefeather::EquipmentReader::EvaluateDroppedGearState(in_loaded_ac);
            IF_CHECK(r_ac.valid && !r_ac.is_empty && r_ac.ammo_cur > 0,
                     "Test B2 有弹 AC-8 必须判为 is_empty=false 且 ammo_cur=%d > 0", r_ac.ammo_cur);

            icefeather::EquipmentReader::GearEvalInput in_loaded_pack{};
            in_loaded_pack.type_hash               = mockw::kTypeSupplyPack;
            in_loaded_pack.is_backpack             = true;
            in_loaded_pack.has_backpack_snapshot   = true;
            in_loaded_pack.backpack.valid          = true;
            in_loaded_pack.backpack.kind           = icefeather::BackpackKind::SupplyPack;
            in_loaded_pack.backpack.deposit_valid  = true;
            in_loaded_pack.backpack.charges_current = 3;
            in_loaded_pack.backpack.charges_max    = 4;
            const auto r_pack = icefeather::EquipmentReader::EvaluateDroppedGearState(in_loaded_pack);
            IF_CHECK(r_pack.valid && !r_pack.is_empty && r_pack.ammo_cur == 3 && r_pack.ammo_max == 4,
                     "Test B2 有余量补给包必须判为 is_empty=false 且 ammo=3/4 (实际 %d/%d)",
                     r_pack.ammo_cur, r_pack.ammo_max);

            icefeather::EquipmentReader::GearEvalInput in_empty_pack = in_loaded_pack;
            in_empty_pack.backpack.charges_current = 0;
            const auto r_pack0 = icefeather::EquipmentReader::EvaluateDroppedGearState(in_empty_pack);
            IF_CHECK(r_pack0.valid && r_pack0.is_empty && r_pack0.ammo_cur == 0,
                     "Test B2 0格补给包必须判为 is_empty=true");

            // C4 失真哈希 0x9B75217D8312DD67 映射至实装 C4 图标 0x2A18F81C44A26771
            icefeather::EquipmentReader::GearEvalInput in_c4_alias{};
            in_c4_alias.type_hash               = 0x9B75217D8312DD67ULL;
            in_c4_alias.is_backpack             = true;
            in_c4_alias.has_backpack_snapshot   = true;
            in_c4_alias.backpack.valid          = true;
            in_c4_alias.backpack.kind           = icefeather::BackpackKind::C4Pack;
            in_c4_alias.backpack.deposit_valid  = true;
            in_c4_alias.backpack.charges_current = 4;
            in_c4_alias.backpack.charges_max    = 6;
            const auto r_c4 = icefeather::EquipmentReader::EvaluateDroppedGearState(in_c4_alias);
            IF_CHECK(r_c4.valid && !r_c4.is_empty && r_c4.icon_hash == 0x2A18F81C44A26771ULL,
                     "Test B2 C4 背包哈希 0x9B75217D8312DD67 必须映射为实装图标 0x2A18F81C44A26771 (实际 0x%llX)",
                     static_cast<unsigned long long>(r_c4.icon_hash));

            // 无限弹药类星体 / 护盾背包不得因读数为 0 误判空弹红标
            icefeather::EquipmentReader::GearEvalInput in_quasar{};
            in_quasar.type_hash           = 0x35A61296619CC47EULL; // LAS-99 类星体加农炮 (无限弹药)
            in_quasar.is_backpack         = false;
            in_quasar.has_weapon_snapshot = true;
            in_quasar.weapon.valid        = true;
            in_quasar.weapon.rounds_in_mag = 0;
            in_quasar.weapon.spare_mags    = 0;
            const auto r_quasar = icefeather::EquipmentReader::EvaluateDroppedGearState(in_quasar);
            IF_CHECK(r_quasar.valid && !r_quasar.is_empty && r_quasar.is_unlimited,
                     "Test B2 无限弹药类星体/能量武器绝不能误判空弹红标");

            icefeather::EquipmentReader::GearEvalInput in_shield{};
            in_shield.type_hash                    = 0x6B4B591D6E96A92BULL; // SH-32 护盾包
            in_shield.is_backpack                  = true;
            in_shield.has_backpack_snapshot        = true;
            in_shield.backpack.valid               = true;
            in_shield.backpack.kind                = icefeather::BackpackKind::ShieldPack;
            in_shield.backpack.deposit_valid       = false;
            in_shield.backpack.charges_current     = 0;
            in_shield.backpack.ratio               = 0.0f;
            const auto r_shield = icefeather::EquipmentReader::EvaluateDroppedGearState(in_shield);
            IF_CHECK(r_shield.valid && !r_shield.is_empty && r_shield.is_unlimited,
                     "Test B2 护盾包/冷却型背包绝不能因充能读 0 误判空弹红标");
        }
    }
#endif // IF_TEST_HAS_EQUIP

    pipe.ResetAll();
    std::printf("  用例 I Test A & Test B 读取器回归执行完毕！\n");
}

// ----------------------------------------------------------------------------
// 用例 J：R2 三大新修实锤回归套件
//   J1: 脑叶双音频 RCDATA 204/205 解压逐字节/CRC32 一致 + 双音轨选取 + boss_sound_enabled=false 20m 门限 + Vox/Dragonroach 归 Boss
//   J2: AMW-20 尖峰正名/去飞矛图标 + 0949EEB3DC920324 去 102u + 全目录纠偏回归
//   J3: Tab 小地图小缩放矩阵 (scale=0.0005, det=1e-10) + fail_stage 诊断 + tx/ty 仿射原点 + 4 态 AmmoVerdict + UTF-8 截断清洗
// ----------------------------------------------------------------------------
void CaseJ_R2TripleRegressionSuite(AllPipeline& pipe, mockw::MockGame& g, const mockw::ExpectedWorld& w) {
    std::printf("\n[用例 J] R2 脑叶双音频 / AMW-20 尖峰 / Tab 小地图与 4 态 AmmoVerdict 回归套件\n");
    g_stage.store("J-R2三大新修回归");
    pipe.ResetAll();
    icefeather::SetMockGameDllBaseForTesting(g.base(), true);
#if IF_TEST_HAS_SQUAD
    icefeather::SquadReader::SetMockExeBaseForTesting(g.exe_base());
#endif
#if IF_TEST_HAS_ENEMIES
    icefeather::WorldEnemiesReader::SetMockExeBaseForTesting(g.exe_base());
#endif

    // J1-a: 音频解析器 (CRC32 + RIFF PCM16) 自检 + 可选 .deflate 载荷校验（纯源码仓库默认不含二进制 .deflate 载荷）
    {
        // 构造 44B+32B 最小合法 16kHz 单声道 PCM16 RIFF/WAVE 内存缓冲区验证解析器与 CRC32
        {
            std::vector<std::uint8_t> synth_wav(44u + 32u, 0u);
            auto put_u16 = [&](std::size_t off, std::uint16_t v) {
                synth_wav[off + 0u] = static_cast<std::uint8_t>(v & 0xFFu);
                synth_wav[off + 1u] = static_cast<std::uint8_t>((v >> 8u) & 0xFFu);
            };
            auto put_u32 = [&](std::size_t off, std::uint32_t v) {
                synth_wav[off + 0u] = static_cast<std::uint8_t>(v & 0xFFu);
                synth_wav[off + 1u] = static_cast<std::uint8_t>((v >> 8u) & 0xFFu);
                synth_wav[off + 2u] = static_cast<std::uint8_t>((v >> 16u) & 0xFFu);
                synth_wav[off + 3u] = static_cast<std::uint8_t>((v >> 24u) & 0xFFu);
            };
            std::memcpy(synth_wav.data() + 0u,  "RIFF", 4u);
            put_u32(4u, static_cast<std::uint32_t>(synth_wav.size() - 8u));
            std::memcpy(synth_wav.data() + 8u,  "WAVE", 4u);
            std::memcpy(synth_wav.data() + 12u, "fmt ", 4u);
            put_u32(16u, 16u);
            put_u16(20u, 1u);     // PCM
            put_u16(22u, 1u);     // mono
            put_u32(24u, 16000u); // 16 kHz
            put_u32(28u, 32000u); // byte rate
            put_u16(32u, 2u);     // block align
            put_u16(34u, 16u);    // 16-bit
            std::memcpy(synth_wav.data() + 36u, "data", 4u);
            put_u32(40u, 32u);
            icefeather::sfx::Pcm16TrackView synth_pcm{};
            const bool synth_ok = icefeather::sfx::ParseRiffPcmWav({synth_wav.data(), synth_wav.size()}, synth_pcm);
            const std::uint32_t synth_crc = icefeather::sfx::ComputeCrc32(synth_wav.data(), synth_wav.size());
            IF_CHECK(synth_ok && synth_pcm.sample_rate == 16000u && synth_pcm.channels == 1u &&
                         synth_pcm.bits_per_sample == 16u && synth_crc != 0u,
                     "J1 合成 RIFF PCM16 WAV 解析与 CRC32 基础校验必须通过");
        }

        auto read_bin_file = [](const char* path, std::vector<std::uint8_t>& out) -> bool {
            FILE* fp = std::fopen(path, "rb");
            if (!fp) return false;
            std::fseek(fp, 0, SEEK_END);
            const long sz = std::ftell(fp);
            if (sz <= 0) {
                std::fclose(fp);
                return false;
            }
            std::fseek(fp, 0, SEEK_SET);
            out.resize(static_cast<std::size_t>(sz));
            const std::size_t nread = std::fread(out.data(), 1u, out.size(), fp);
            std::fclose(fp);
            return nread == out.size();
        };

        auto verify_optional_deflate_wav = [&](const char* deflate_path,
                                               std::size_t exp_raw_bytes,
                                               std::uint32_t exp_crc32,
                                               const char* tag) {
            std::vector<std::uint8_t> comp;
            if (!read_bin_file(deflate_path, comp) || comp.empty()) {
                std::printf("  [信息] J1 %s 可选二进制载荷未放置 (%s)，跳过外部文件校验。\n", tag, deflate_path);
                return;
            }

            std::vector<std::uint8_t> raw(exp_raw_bytes, 0u);
            std::size_t written = 0u;
            const bool ok_inf = icefeather::sfx::InflateRawDeflate(
                comp.data(), comp.size(), raw.data(), raw.size(), &written);
            const std::uint32_t crc = icefeather::sfx::ComputeCrc32(raw.data(), written);
            icefeather::sfx::Pcm16TrackView pcm{};
            const bool ok_wav = icefeather::sfx::ParseRiffPcmWav({raw.data(), written}, pcm);

            IF_CHECK(ok_inf && written == exp_raw_bytes && crc == exp_crc32 && ok_wav &&
                         pcm.sample_rate == 16000u && pcm.channels == 1u && pcm.bits_per_sample == 16u,
                     "J1 %s 解压/CRC32/RIFF PCM16 校验失败: inf=%d sz=%zu/%zu crc=0x%08X/0x%08X wav=%d sr=%u",
                     tag, ok_inf ? 1 : 0, written, exp_raw_bytes, crc, exp_crc32, ok_wav ? 1 : 0, pcm.sample_rate);
        };

        verify_optional_deflate_wav(
            "src/audio/res_blobs/proximity_normal_wav.deflate",
            icefeather::sfx::kProxNormalRawBytes,
            icefeather::sfx::kProxNormalCrc32,
            "RCDATA#204(Normal)");
        verify_optional_deflate_wav(
            "src/audio/res_blobs/proximity_boss_wav.deflate",
            icefeather::sfx::kProxBossRawBytes,
            icefeather::sfx::kProxBossCrc32,
            "RCDATA#205(Boss)");
    }

#if IF_TEST_HAS_TACTICAL
    // J1-b: TacticalActionsManager 脑叶双音轨分类选取 + 异步音频线程实际消费/故障注入禁蜂鸣 + Boss 关停即停与公平保留
    {
        icefeather::TacticalActionsManager tac{};
        icefeather::TacticalActionsManager::SetAudioMutedForTesting(false);
        icefeather::TacticalActionsManager::SetForceWaveOutOpenFailForTesting(false);
        icefeather::TacticalActionsManager::SetForceProxPlayFailForTesting(false);
        icefeather::TacticalActionsManager::ResetBuiltinBeepCountForTesting();

        icefeather::Settings acfg = pipe.cfg;
        acfg.master.enabled               = true;
        acfg.master.mod_proximity         = true;
        acfg.master.audio_enabled         = true;
        acfg.proximity.enabled            = true;
        acfg.proximity.sound_enabled      = true;
        acfg.proximity.boss_sound_enabled = true;
        acfg.proximity.alert_distance_m   = 20.0f;
        acfg.proximity.boss_distance_m    = 60.0f;
        acfg.proximity.volume_mode        = 2;
        acfg.proximity.alarm_volume_pct   = 0; // 静音级增益，避免测试过程对外发声

        auto wait_prox_ack = [&](const icefeather::Settings& cfg_ref, std::uint32_t max_ms = 2500u) -> bool {
            const std::uint64_t req = tac.GetProxAudioReqSeqForTesting();
            const std::uint64_t t0  = ::GetTickCount64();
            while (::GetTickCount64() - t0 < max_ms) {
                if (tac.GetProxAudioAckSeqForTesting() >= req) {
                    tac.RefreshProximityAudioDiagnosticsForTesting(cfg_ref);
                    return true;
                }
                ::Sleep(5u);
            }
            tac.RefreshProximityAudioDiagnosticsForTesting(cfg_ref);
            return tac.GetProxAudioAckSeqForTesting() >= req;
        };

        auto make_prox_snap = [&](std::uint64_t type_hash, std::uint8_t tier, float dist_m) {
            icefeather::WorldHudFrameSnapshot s{};
            s.phase             = icefeather::GamePhase::InMission;
            s.squad_count       = 1;
            s.squad[0].valid    = true;
            s.squad[0].is_local = true;
            s.squad[0].is_alive = true;
            s.threat_count      = 1;
            s.threats[0].unit_ref   = 0x7001ULL;
            s.threats[0].type_hash  = type_hash;
            s.threats[0].tier       = tier;
            s.threats[0].distance_m = dist_m;
            return s;
        };

        // 1) 普通重甲 (强袭虫 15m) -> active_track == 1 (Normal)，且后台 worker 真实消费无蜂鸣、Shutdown 后安全退出
        {
            auto s = make_prox_snap(0x1A7FCDFF98C664B0ULL, icefeather::ThreatTier_Heavy, 15.0f);
            tac.Tick(s, acfg, 1.0f / 60.0f);
            const bool worker_up = tac.IsAudioWorkerRunningForTesting();
            const bool ack_ok    = wait_prox_ack(acfg);
            const auto d         = tac.GetLastProximityAudioDiagnostics();
            IF_CHECK(d.active_track == 1u && worker_up && ack_ok &&
                         icefeather::TacticalActionsManager::GetBuiltinBeepCountForTesting() == 0u &&
                         d.normal_src != icefeather::ProxAudioSrc_FallbackBeep,
                     "J1-b 普通重甲 15m 应由后台线程真实消费 track=1(Normal) 且 0 蜂鸣 (track=%u up=%d ack=%d beep=%u src=%u)",
                     static_cast<unsigned>(d.active_track), worker_up ? 1 : 0, ack_ok ? 1 : 0,
                     icefeather::TacticalActionsManager::GetBuiltinBeepCountForTesting(),
                     static_cast<unsigned>(d.normal_src));
            tac.Shutdown();
            IF_CHECK(!tac.IsAudioWorkerRunningForTesting() &&
                         tac.GetRetiredWaveOutStreamCountForTesting() == 0u,
                     "J1-b Shutdown 后音频线程必须退出且退役流计数归零 (up=%d retired=%zu)",
                     tac.IsAudioWorkerRunningForTesting() ? 1 : 0,
                     tac.GetRetiredWaveOutStreamCountForTesting());
        }

        // 2) Boss 全家族验证 -> active_track == 2 (Boss)
        const std::uint64_t boss_hashes[] = {
            0x9E2E17F2CCCCAFDDULL, // 吐酸泰坦
            0xEF04CB84D097A497ULL, // 孢裂吐酸泰坦
            0xD465D9C7F77A07CBULL, // 霸王虫 (虫巢领主)
            0xD37E8D120D2836E3ULL, // 移动工厂
            0xF22D027B37BEF107ULL, // 利维坦 主体
            0xF22D027B37BEEBAAULL, // 利维坦 b26568081 变体
            0xBC242702FB46B7E7ULL, // 噪轰引擎 主体
            0xBC242702FB46BD78ULL, // 噪轰引擎 额外哈希
            0x960B48A421A3FAAAULL, // 蟑龙 (Dragonroach)
        };
        for (std::size_t bi = 0u; bi < (sizeof(boss_hashes) / sizeof(boss_hashes[0])); ++bi) {
            const std::uint64_t bh = boss_hashes[bi];
            auto s = make_prox_snap(bh, icefeather::ThreatTier_Apex, 45.0f);
            tac.Tick(s, acfg, 1.0f / 60.0f);
            if (bi == 0u) {
                const bool ack_boss = wait_prox_ack(acfg);
                IF_CHECK(ack_boss && icefeather::TacticalActionsManager::GetBuiltinBeepCountForTesting() == 0u,
                         "J1-b Boss 首轨后台消费必须完成且 0 蜂鸣 (ack=%d beep=%u)",
                         ack_boss ? 1 : 0, icefeather::TacticalActionsManager::GetBuiltinBeepCountForTesting());
            }
            const auto d = tac.GetLastProximityAudioDiagnostics();
            IF_CHECK(d.active_track == 2u,
                     "J1-b Boss 0x%llX @ 45m 必须选择 track=2(Boss), 实际=%u",
                     static_cast<unsigned long long>(bh), static_cast<unsigned>(d.active_track));
            tac.Shutdown();
        }

        // 3) boss_sound_enabled == false:
        //    (a) 40m Boss 绝不按 60m 触发；(b) 播报 Boss 时动态关闭必须即刻停播；(c) <=20m 触发 Normal
        {
            icefeather::Settings noboss = acfg;
            noboss.proximity.boss_sound_enabled = false;
            auto s40 = make_prox_snap(0x9E2E17F2CCCCAFDDULL, icefeather::ThreatTier_Apex, 40.0f);
            tac.Tick(s40, noboss, 1.0f / 60.0f);
            const auto d40 = tac.GetLastProximityAudioDiagnostics();
            IF_CHECK(d40.active_track == 0u,
                     "J1-b boss_sound_enabled=false 时 40m Boss 绝不可按 60m 触发警报 (track=%u)",
                     static_cast<unsigned>(d40.active_track));

            // 动态切换：先用 boss_sound_enabled=true 启动 Boss 轨，再切 false 必须即刻停播无残留 Hold/Fade
            tac.Tick(s40, acfg, 1.0f / 60.0f);
            IF_CHECK(tac.GetLastProximityAudioDiagnostics().active_track == 2u,
                     "J1-b 动态关闭前 Boss 轨应为 2");
            tac.Tick(s40, noboss, 1.0f / 60.0f);
            IF_CHECK(tac.GetLastProximityAudioDiagnostics().active_track == 0u,
                     "J1-b 播放 Boss 期间关闭 boss_sound_enabled 必须立即停播 (实际=%u)",
                     static_cast<unsigned>(tac.GetLastProximityAudioDiagnostics().active_track));

            auto s15 = make_prox_snap(0x9E2E17F2CCCCAFDDULL, icefeather::ThreatTier_Apex, 15.0f);
            tac.Tick(s15, noboss, 1.0f / 60.0f);
            const auto d15 = tac.GetLastProximityAudioDiagnostics();
            IF_CHECK(d15.active_track == 1u,
                     "J1-b boss_sound_enabled=false 时 15m (<=20m) 应按普通档触发 track=1 (实际=%u)",
                     static_cast<unsigned>(d15.active_track));
            tac.Shutdown();
        }

        // 4) 故障注入：强制 HWAVEOUT 与全 WinMM 播放失败时，绝不可降级到 BuiltinBeepWav 且无崩溃/死锁
        {
            icefeather::TacticalActionsManager::ResetBuiltinBeepCountForTesting();
            icefeather::TacticalActionsManager::SetForceWaveOutOpenFailForTesting(true);
            icefeather::TacticalActionsManager::SetForceProxPlayFailForTesting(true);

            auto s = make_prox_snap(0x1A7FCDFF98C664B0ULL, icefeather::ThreatTier_Heavy, 14.0f);
            tac.Tick(s, acfg, 1.0f / 60.0f);
            const bool ack_fail = wait_prox_ack(acfg);
            const auto d_fail   = tac.GetLastProximityAudioDiagnostics();
            IF_CHECK(ack_fail &&
                         icefeather::TacticalActionsManager::GetBuiltinBeepCountForTesting() == 0u &&
                         d_fail.normal_src != icefeather::ProxAudioSrc_FallbackBeep,
                     "J1-b WinMM 播放失败注入下拥有真实脑叶音源时严禁降级蜂鸣 (ack=%d beep=%u src=%u)",
                     ack_fail ? 1 : 0,
                     icefeather::TacticalActionsManager::GetBuiltinBeepCountForTesting(),
                     static_cast<unsigned>(d_fail.normal_src));
            tac.Shutdown();
            icefeather::TacticalActionsManager::SetForceProxPlayFailForTesting(false);
            icefeather::TacticalActionsManager::SetForceWaveOutOpenFailForTesting(false);
        }

#if IF_TEST_HAS_ENEMIES
        // 5) WorldEnemiesReader 端到端公平 32 槽保留验证：
        //    当 boss_sound_enabled==false 时，33 只 45m..77m 的远距 Boss 绝不可挤掉 12m 近身普通重甲！
        {
            mockw::Arena& eh = g.heap();
            constexpr std::uint32_t kNumBoss   = 33u;
            constexpr std::uint32_t kTotalEnts = kNumBoss + 1u; // 33 Boss + 1 Charger@12m
            const std::uintptr_t hp_m   = eh.Alloc(0x1100u, 64);
            const std::uintptr_t hp_d   = eh.Alloc(8u * 64u, 16);
            const std::uintptr_t hp_r   = eh.Alloc(mockw::off::kHP_Stride * 64u, 16);
            const std::uintptr_t hp_e   = eh.Alloc(mockw::off::kHP_ExtStride * 64u, 16);
            const std::uintptr_t d_pool = eh.Alloc(24u * 64u, 16);
            const std::uintptr_t us_m   = eh.Alloc(0x200u, 64);
            const std::uintptr_t us_o   = eh.Alloc(8u * 128u, 16);
            const std::uintptr_t us_g   = eh.Alloc(128u, 16);
            IF_CHECK(hp_m && hp_d && hp_r && hp_e && d_pool && us_m && us_o && us_g,
                     "J1-b WorldEnemiesReader 公平 32 槽测试模拟内存分配必须成功");
            if (hp_m && hp_d && hp_r && hp_e && d_pool && us_m && us_o && us_g) {
                mockw::Put<std::uint32_t>(hp_m + mockw::off::kHP_Capacity, 64u);
                mockw::Put<std::uint32_t>(hp_m + mockw::off::kHP_Count, kTotalEnts);
                mockw::Put<std::uint64_t>(hp_m + mockw::off::kHP_Descriptors, hp_d);
                mockw::Put<std::uint64_t>(hp_m + mockw::off::kHP_Records, hp_r);
                mockw::Put<std::uint64_t>(hp_m + mockw::off::kHP_Ext, hp_e);
                mockw::Put<std::uint64_t>(us_m + mockw::off::kUS_Objects, us_o);
                mockw::Put<std::uint32_t>(us_m + mockw::off::kUS_Count, 128u);
                mockw::Put<std::uint64_t>(us_m + mockw::off::kUS_Gens, us_g);

                auto bind_pos = [&](std::uint32_t uref, float x, float y, float z) {
                    const std::uint32_t idx   = uref & 0x3FFFFFu;
                    const std::uintptr_t obj  = eh.Alloc(0x200u, 16);
                    const std::uintptr_t pose = eh.Alloc(0x100u, 16);
                    mockw::Put<std::uint8_t>(us_g + idx, static_cast<std::uint8_t>((uref >> 22) & 0xFFu));
                    mockw::Put<std::uint64_t>(us_o + idx * 8u, obj);
                    mockw::Put<std::uint32_t>(obj + 8u, uref);
                    mockw::Put<std::uint64_t>(obj + mockw::off::kUO_Poses, pose);
                    const float p[3]{x, y, z};
                    std::memcpy(reinterpret_cast<void*>(pose + mockw::off::kPose_Trans), p, sizeof(p));
                };

                mockw::KV hp_kv;
                for (std::uint32_t i = 0u; i < kNumBoss; ++i) {
                    const std::uint32_t eid  = 0x000A1000u + i;
                    const std::uint32_t uref = (3u << 22) | (10u + i);
                    mockw::PutDescriptor(d_pool + i * 24u, 0x9E2E17F2CCCCAFDDULL, eid, uref, 300u + i, 0u);
                    mockw::Put<std::uint64_t>(hp_d + i * 8u, d_pool + i * 24u);
                    mockw::Put<std::int32_t>(hp_r + i * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 5000);
                    mockw::Put<std::uint32_t>(hp_r + i * mockw::off::kHP_Stride + mockw::off::kHP_Life, 0u);
                    mockw::Put<std::int32_t>(hp_e + i * mockw::off::kHP_ExtStride + mockw::off::kHP_ExtMax, 6000);
                    bind_pos(uref, w.p[0].pos[0] + 45.0f + static_cast<float>(i), w.p[0].pos[1], w.p[0].pos[2]);
                    hp_kv.emplace_back(eid, i);
                }
                // 第 34 个实体 (index 33): 12m 近身普通重甲强袭虫
                const std::uint32_t chg_eid  = 0x000A2000u;
                const std::uint32_t chg_uref = (3u << 22) | 80u;
                mockw::PutDescriptor(d_pool + kNumBoss * 24u, 0x1A7FCDFF98C664B0ULL, chg_eid, chg_uref, 400u, 0u);
                mockw::Put<std::uint64_t>(hp_d + kNumBoss * 8u, d_pool + kNumBoss * 24u);
                mockw::Put<std::int32_t>(hp_r + kNumBoss * mockw::off::kHP_Stride + mockw::off::kHP_Amount, 1500);
                mockw::Put<std::uint32_t>(hp_r + kNumBoss * mockw::off::kHP_Stride + mockw::off::kHP_Life, 0u);
                mockw::Put<std::int32_t>(hp_e + kNumBoss * mockw::off::kHP_ExtStride + mockw::off::kHP_ExtMax, 1800);
                bind_pos(chg_uref, w.p[0].pos[0] + 12.0f, w.p[0].pos[1], w.p[0].pos[2]);
                hp_kv.emplace_back(chg_eid, kNumBoss);
                mockw::BuildHashMap(eh, hp_m + mockw::off::kHP_Map, hp_kv, 128u);

                mockw::Journal wj;
                wj.Write64(g.base() + mockw::kRva_Health, hp_m);
                wj.Write64(g.exe_base() + mockw::kExeRva_UnitStorage, us_m);
                pipe.enemies.Reset();

                icefeather::Settings fair_cfg = acfg;
                fair_cfg.proximity.boss_sound_enabled = false;
                fair_cfg.proximity.alert_distance_m   = 20.0f;
                fair_cfg.proximity.boss_distance_m    = 90.0f;

                icefeather::WorldHudFrameSnapshot fs{};
                fs.phase             = icefeather::GamePhase::InMission;
                fs.squad_count       = 1;
                fs.squad[0].valid    = true;
                fs.squad[0].is_local = true;
                fs.squad[0].is_alive = true;
                fs.squad[0].world_pos_valid = true;
                std::memcpy(fs.squad[0].world_pos, w.p[0].pos, sizeof(w.p[0].pos));

                pipe.enemies.ReadFrame(fs, fair_cfg, 1.0f / 60.0f, 1920.0f, 1080.0f, true);
                wj.Restore();
                pipe.enemies.Reset();

                bool found_close_charger = false;
                for (int ti = 0; ti < fs.threat_count && ti < static_cast<int>(icefeather::kMaxProximityThreats); ++ti) {
                    if (fs.threats[ti].type_hash == 0x1A7FCDFF98C664B0ULL && fs.threats[ti].distance_m < 15.0f) {
                        found_close_charger = true;
                        break;
                    }
                }
                tac.Tick(fs, fair_cfg, 1.0f / 60.0f);
                const auto d_fair = tac.GetLastProximityAudioDiagnostics();
                tac.Shutdown();
                IF_CHECK(found_close_charger && d_fair.active_track == 1u,
                         "J1-b boss_sound_enabled=false 时 33 只远距 Boss 绝不可挤掉 12m 近身强袭虫 (found=%d cnt=%d track=%u)",
                         found_close_charger ? 1 : 0, fs.threat_count, static_cast<unsigned>(d_fair.active_track));
            }
        }
#endif

        icefeather::TacticalActionsManager::SetAudioMutedForTesting(true);
    }
#endif

    // J2: AMW-20 尖峰、极速指挥棒 (90u 非 GL-21) 与全目录/分类兜底纠偏回归
    {
        using namespace icefeather::textures::complete_catalog;
        constexpr std::uint64_t kHashApex          = 0xB814EECE17533BC4ULL;
        constexpr std::uint64_t kHashApexPack      = 0x0949EEB3DC920324ULL;
        constexpr std::uint64_t kHashSpear         = 0x25AA2FD4643CF4EEULL;
        constexpr std::uint64_t kHashSpearPack     = 0x8EC3026B5F2E579AULL;
        constexpr std::uint64_t kHashVelocityBaton = 0x274C93633BAB564BULL;

        const std::int32_t apex_idx  = LookupExactIconIndex(kHashApex);
        const char*        apex_zh   = LookupCatalogNameZh(kHashApex);
        const char*        apex_en   = LookupCatalogNameEn(kHashApex);
        const auto*        apex_icon = icefeather::textures::FindEquipmentIconByHash(kHashApex);

        const std::int32_t apack_idx  = LookupExactIconIndex(kHashApexPack);
        const char*        apack_zh   = LookupCatalogNameZh(kHashApexPack);
        const char*        apack_en   = LookupCatalogNameEn(kHashApexPack);
        const auto*        apack_icon = icefeather::textures::FindEquipmentIconByHash(kHashApexPack);

        IF_CHECK(apex_idx == 164 && apex_idx != 173 &&
                     apex_icon == &icefeather::textures::kEquipmentIcons[164u] &&
                     apex_icon != &icefeather::textures::kEquipmentIcons[173u] &&
                     apex_icon->id != nullptr && std::strstr(apex_icon->id, "antimateriel") != nullptr &&
                     apex_zh != nullptr && std::strcmp(apex_zh, "AMW-20 尖峰") == 0 &&
                     apex_en != nullptr && std::strcmp(apex_en, "AMW-20 Apex") == 0,
                 "J2 AMW-20 尖峰目录/图标异常: idx=%d icon=%s zh=%s en=%s",
                 apex_idx, (apex_icon && apex_icon->id) ? apex_icon->id : "null",
                 apex_zh ? apex_zh : "null", apex_en ? apex_en : "null");

        IF_CHECK(apack_idx == -1 && apack_icon == nullptr &&
                     apack_zh != nullptr && std::strcmp(apack_zh, "AMW-20 尖峰弹药包") == 0 &&
                     apack_en != nullptr && std::strcmp(apack_en, "AMW-20 Apex Ammo Pack") == 0,
                 "J2 AMW-20 尖峰弹药包必须移出 102u 飞矛包并正名: idx=%d icon_ptr=%p zh=%s en=%s",
                 apack_idx, static_cast<const void*>(apack_icon),
                 apack_zh ? apack_zh : "null", apack_en ? apack_en : "null");

        // 真实飞矛与飞矛包必须完整保留
        IF_CHECK(LookupExactIconIndex(kHashSpear) == 173 && LookupExactIconIndex(kHashSpearPack) == 102,
                 "J2 真实 FAF-14 飞矛 (173u) 与飞矛包 (102u) 不可误删");

        // Codex-A: 极速指挥棒 (0x274C93633BAB564B) 必须为 90u 近战短棍轮廓，严禁再错指 175u GL-21 榴弹发射器！
        const std::int32_t baton_idx = LookupExactIconIndex(kHashVelocityBaton);
        IF_CHECK(baton_idx == 90 && baton_idx != 175,
                 "J2 极速指挥棒 (0x274C93633BAB564B) 必须映射近战棍棒 90u 而非 175u GL-21 (实际=%d)", baton_idx);

        // 分类兜底表跨兵种错配根除验证 (AmmoPack=119u 非 AC-8 100u / Shotgun=69u 非手雷 0u / Pistol=149u 非激光大炮 179u)
        const auto* fb_ammo_pack = icefeather::textures::GetFallbackBackpackIcon(
            icefeather::BackpackKind::AmmoPack_AC_RR_Spear_Airburst);
        const auto* fb_shotgun = icefeather::textures::GetFallbackWeaponIcon(icefeather::WeaponIcon_Shotgun);
        const auto* fb_pistol  = icefeather::textures::GetFallbackWeaponIcon(icefeather::WeaponIcon_Pistol);
        IF_CHECK(fb_ammo_pack == &icefeather::textures::kEquipmentIcons[119u] &&
                     fb_ammo_pack != &icefeather::textures::kEquipmentIcons[100u] &&
                     fb_ammo_pack != &icefeather::textures::kEquipmentIcons[102u] &&
                     fb_shotgun == &icefeather::textures::kEquipmentIcons[69u] &&
                     fb_pistol == &icefeather::textures::kEquipmentIcons[149u],
                 "J2 分类兜底图标表必须指向正确兵种 (AmmoPack=119u, Shotgun=69u, Pistol=149u)");

        // 其余 Codex-2 全表纠偏核验
        IF_CHECK(LookupExactIconIndex(0x9B75217D8312DD67ULL) == 120 &&
                     LookupExactIconIndex(0x94C5114EBA59AA21ULL) == 184 &&
                     LookupExactIconIndex(0xDDDB2910FF2B24E9ULL) == 187 &&
                     LookupExactIconIndex(0x5F3EC9BDA2BD8553ULL) == 168 &&
                     LookupExactIconIndex(0x792D5D2A340FD6E6ULL) == 45 &&
                     LookupExactIconIndex(0x0736BEE2D6328726ULL) == -1 &&
                     LookupExactIconIndex(0x28359CE351CF0D73ULL) == -1,
                 "J2 Codex-2 全武器目录纠偏 (C4=120, MG43=184, MS-11=187, 破门锤=168, 砍刀=45, EXO-51=-1) 失败");

#if IF_TEST_HAS_EQUIP
        const char* er_apex_zh = icefeather::EquipmentReader::LookupItemNameZh(kHashApex);
        IF_CHECK(er_apex_zh != nullptr && std::strcmp(er_apex_zh, "AMW-20 尖峰") == 0,
                 "J2 EquipmentReader::LookupItemNameZh(AMW-20) 必须为 AMW-20 尖峰 (实际=%s)",
                 er_apex_zh ? er_apex_zh : "null");

        // EvaluateDroppedGearState: AMW-20 尖峰与弹药包判定
        icefeather::EquipmentReader::GearEvalInput in_apex{};
        in_apex.type_hash           = kHashApex;
        in_apex.is_backpack         = false;
        in_apex.has_weapon_snapshot = true;
        in_apex.weapon.valid        = true;
        in_apex.weapon.rounds_in_mag = 4;
        in_apex.weapon.mag_capacity  = 5;
        in_apex.weapon.spare_mags    = 0;
        const auto r_apex = icefeather::EquipmentReader::EvaluateDroppedGearState(in_apex);
        IF_CHECK(r_apex.valid && !r_apex.is_empty &&
                     r_apex.verdict == icefeather::EquipmentReader::AmmoVerdict::Usable &&
                     r_apex.icon_kind == icefeather::WeaponIcon_AntiMaterielRifle &&
                     r_apex.pair_kind == static_cast<std::int32_t>(icefeather::WeaponIcon_AntiMaterielRifle),
                 "J2 AMW-20 尖峰有弹评估异常: valid=%d empty=%d kind=%d pair=%d",
                 r_apex.valid ? 1 : 0, r_apex.is_empty ? 1 : 0, r_apex.icon_kind, r_apex.pair_kind);

        icefeather::EquipmentReader::GearEvalInput in_apack{};
        in_apack.type_hash             = kHashApexPack;
        in_apack.is_backpack           = true;
        in_apack.has_backpack_snapshot = true;
        in_apack.backpack.valid        = true;
        in_apack.backpack.kind         = icefeather::BackpackKind::AmmoPack_AC_RR_Spear_Airburst;
        in_apack.backpack.deposit_valid = true;
        in_apack.backpack.charges_current = 2;
        in_apack.backpack.charges_max     = 0; // 验证静态默认容量兜底为 4
        const auto r_apack = icefeather::EquipmentReader::EvaluateDroppedGearState(in_apack);
        IF_CHECK(r_apack.valid && !r_apack.is_empty && r_apack.ammo_cur == 2 && r_apack.ammo_max == 4 &&
                     r_apack.verdict == icefeather::EquipmentReader::AmmoVerdict::Usable,
                 "J2 AMW-20 尖峰弹药包静态容量兜底应为 4 (cur=%d max=%d)", r_apack.ammo_cur, r_apack.ammo_max);

        // CQC-42 砍刀评估归入近战 Unlimited (绝不标空)，且 EXO-51 不得再配对 B/FLAM-80 焚燃者 (pair_kind == 0)
        icefeather::EquipmentReader::GearEvalInput in_machete{};
        in_machete.type_hash   = 0x792D5D2A340FD6E6ULL;
        in_machete.is_backpack = false;
        const auto r_machete = icefeather::EquipmentReader::EvaluateDroppedGearState(in_machete);
        IF_CHECK(r_machete.valid && !r_machete.is_empty &&
                     r_machete.verdict == icefeather::EquipmentReader::AmmoVerdict::Unlimited &&
                     r_machete.icon_kind == icefeather::WeaponIcon_Melee,
                 "J2 副武器 CQC-42 砍刀不得标红空弹 (verdict=%u kind=%d)",
                 static_cast<unsigned>(r_machete.verdict), r_machete.icon_kind);

        icefeather::EquipmentReader::GearEvalInput in_exo{};
        in_exo.type_hash   = 0x0736BEE2D6328726ULL;
        in_exo.is_backpack = false;
        const auto r_exo = icefeather::EquipmentReader::EvaluateDroppedGearState(in_exo);
        IF_CHECK(r_exo.valid && r_exo.pair_kind == 0,
                 "J2 EXO-51 伐木者左臂不得再配对 B/FLAM-80 燃料背包 (pair_kind=%d)", r_exo.pair_kind);

        // 真实 EquipmentComponent 掉落扫描（含正向对照组 AMW-20 尖峰 + 负向 CQC-42 / EXO-51 + AttachmentState::Unknown 防误判 + 同 ID 换实例清空观测）
        {
            mockw::Arena& eh = g.heap();
            const std::uintptr_t eq_mgr  = eh.Alloc(0x100u, 16);
            const std::uintptr_t heads   = eh.Alloc(8u * 8u, 16);
            const std::uintptr_t rows    = eh.Alloc(8u * 0x30u, 16);
            const std::uintptr_t d_pool  = eh.Alloc(8u * 24u, 16);
            IF_CHECK(eq_mgr && heads && rows && d_pool,
                     "J2 ScanDroppedGear 模拟 EquipmentComponent 内存分配必须成功");
            if (eq_mgr && heads && rows && d_pool) {
                icefeather::WorldHudFrameSnapshot reset_s{};
                reset_s.phase = icefeather::GamePhase::Loading;
                icefeather::EquipmentReader::UpdateGearOwnershipHistory(reset_s);

                const std::uint32_t inv_ent     = 0xFFFFFFFFu;
                const std::uint32_t ctrl_uref   = (3u << 22) | 22u; // 复用已有有效位姿 (+12m, 0, 0)
                mockw::PutDescriptor(d_pool + 0u,  0x792D5D2A340FD6E6ULL, 0x91001u, (3u << 22) | 20u, 32767u, 0u);
                mockw::PutDescriptor(d_pool + 24u, 0x0736BEE2D6328726ULL, 0x91002u, (3u << 22) | 21u, 32767u, 0u);
                mockw::PutDescriptor(d_pool + 48u, kHashApex,             0x91003u, ctrl_uref,        32767u, 0u);
                mockw::Put<std::uint64_t>(heads + 0u,  d_pool + 0u);
                mockw::Put<std::uint64_t>(heads + 8u,  d_pool + 24u);
                mockw::Put<std::uint64_t>(heads + 16u, d_pool + 48u);
                // 第 1 帧：本地玩家持有正向对照 AMW-20 尖峰 (0x91003u)，写入归属历史
                mockw::Put<std::uint32_t>(rows + 0u * 0x30u + 0x04u, inv_ent);
                mockw::Put<std::uint32_t>(rows + 0u * 0x30u + 0x0Cu, 1u);
                mockw::Put<std::uint32_t>(rows + 1u * 0x30u + 0x04u, inv_ent);
                mockw::Put<std::uint32_t>(rows + 1u * 0x30u + 0x0Cu, 1u);
                mockw::Put<std::uint32_t>(rows + 2u * 0x30u + 0x04u, w.p[0].avatar_entity);
                mockw::Put<std::uint32_t>(rows + 2u * 0x30u + 0x0Cu, 1u);
                mockw::Put<std::uint32_t>(eq_mgr + 0x10u, 3u);
                mockw::Put<std::uint64_t>(eq_mgr + 0x38u, heads);
                mockw::Put<std::uint64_t>(eq_mgr + 0x40u, rows);

                mockw::Journal ej;
                ej.Write64(g.base() + mockw::kRva_Equipment, eq_mgr);

                auto make_local_es = [&]() {
                    icefeather::WorldHudFrameSnapshot es{};
                    es.phase = icefeather::GamePhase::InMission;
                    es.squad_count = 1;
                    es.squad[0].valid = true;
                    es.squad[0].is_local = true;
                    es.squad[0].is_alive = true;
                    es.squad[0].peer_id  = w.p[0].peer;
                    es.squad[0].unit_ref = (static_cast<std::uint64_t>(w.p[0].avatar_unit) << 32) |
                                           static_cast<std::uint64_t>(w.p[0].avatar_entity);
                    es.squad[0].world_pos_valid = true;
                    std::memcpy(es.squad[0].world_pos, w.p[0].pos, sizeof(w.p[0].pos));
                    return es;
                };

                icefeather::EquipmentReader::DroppedGearScanOptions eopts{};
                eopts.own_empty              = true;
                eopts.show_all_own_gear      = true;
                eopts.max_distance_m         = 60.0f;
                eopts.minimap_max_distance_m = 50.0f;

                auto es_carry = make_local_es();
                (void)icefeather::EquipmentReader::ScanDroppedGear(es_carry, eopts);

                // 第 2 帧：将 AMW-20 尖峰卸下落地，同时与 CQC-42 / EXO-51 同框扫描
                mockw::Put<std::uint32_t>(rows + 2u * 0x30u + 0x04u, inv_ent);
                auto es_drop = make_local_es();
                const std::int32_t drop_n = icefeather::EquipmentReader::ScanDroppedGear(es_drop, eopts);
                const auto ediag = icefeather::EquipmentReader::GetLastDroppedGearDiagnostics();
                IF_CHECK(drop_n == 1 && es_drop.empty_weapon_count == 1 &&
                             es_drop.empty_weapons[0].item_hash == kHashApex &&
                             std::strcmp(es_drop.empty_weapons[0].name_zh, "AMW-20 尖峰") == 0 &&
                             es_drop.empty_weapons[0].minimap_dist_2d_m >= 0.0f &&
                             ediag.unknown_owner_count == 0u,
                         "J2 ScanDroppedGear 必须产出正向对照 AMW-20 尖峰并跳过 CQC-42/EXO-51 "
                         "(n=%d cnt=%d hash=0x%llX name=%s d2d=%.1f unk=%u)",
                         drop_n, es_drop.empty_weapon_count,
                         static_cast<unsigned long long>(es_drop.empty_weapons[0].item_hash),
                         es_drop.empty_weapons[0].name_zh, es_drop.empty_weapons[0].minimap_dist_2d_m,
                         ediag.unknown_owner_count);

                // 第 3 帧：AttachmentState::Unknown 防回退（挂载行基址不可读时绝不可误报掉落！）
                mockw::Put<std::uint64_t>(eq_mgr + 0x40u, 0x0000000000010000ULL);
                auto es_unk = make_local_es();
                const std::int32_t unk_n = icefeather::EquipmentReader::ScanDroppedGear(es_unk, eopts);
                IF_CHECK(unk_n == 0 && es_unk.empty_weapon_count == 0,
                         "J2 EquipmentComponent 挂载行读取失败 (AttachmentState::Unknown) 绝不可误报掉落 (n=%d cnt=%d)",
                         unk_n, es_unk.empty_weapon_count);

                // 第 4 帧：同 entity_id 复用更换新 unit_ref 实例 -> 旧归属历史必须立刻清空，绝不串实例误判本人所有！
                mockw::Put<std::uint64_t>(eq_mgr + 0x40u, rows);
                mockw::PutDescriptor(d_pool + 48u, kHashApex, 0x91003u, (3u << 22) | 23u, 32767u, 0u);
                auto es_reused = make_local_es();
                const std::int32_t reused_n = icefeather::EquipmentReader::ScanDroppedGear(es_reused, eopts);
                const auto diag_reused = icefeather::EquipmentReader::GetLastDroppedGearDiagnostics();
                IF_CHECK(reused_n == 0 && es_reused.empty_weapon_count == 0 && diag_reused.unknown_owner_count >= 1u,
                         "J2 同 entity_id 替换新 unit_ref 实例必须清空历史观测与归属 (n=%d unk=%u)",
                         reused_n, diag_reused.unknown_owner_count);

                ej.Restore();
                icefeather::EquipmentReader::UpdateGearOwnershipHistory(reset_s);
            }
        }
#endif
    }

#if IF_TEST_HAS_EQUIP
    // J3-a: Tab 小地图小缩放矩阵 (scale=0.0005, det=1e-10) + tx/ty (含合法 0,0) 仿射原点 + fail_stage 精确诊断
    {
        mockw::Arena& h = g.heap();
        // HudManager 完整访问跨度 >= 0x46D470，分配 0x480000 彻底杜绝越界
        const std::uintptr_t hud_mgr  = h.Alloc(0x480000u, 4096);
        const std::uintptr_t modal    = h.Alloc(0x5000u, 16);
        const std::uintptr_t main_ctx = h.Alloc(0xB0000u, 4096);
        IF_CHECK(hud_mgr != 0u && modal != 0u && main_ctx != 0u,
                 "J3-a 模拟 HudManager(>=0x480000)/UiModalManager/MainContext 分配必须成功");
        if (hud_mgr && modal && main_ctx) {
            mockw::Journal j;
            const std::uintptr_t hud = hud_mgr + icefeather::offsets::minimap::kHudMgr_MissionHudOff;
            const std::uintptr_t map = hud + icefeather::offsets::minimap::kHud_MinimapOff;
            const std::uintptr_t hdr = map + icefeather::offsets::minimap::kMap_HeaderOff;
            const std::uintptr_t mtx = map + icefeather::offsets::minimap::kMap_MatrixOff;

            mockw::Put<std::uint8_t>(hud_mgr + icefeather::offsets::minimap::kHudMgr_BuiltFlagOff, 1u);
            mockw::Put<std::uint8_t>(hud + icefeather::offsets::minimap::kHud_VisibleFlagOff, 1u);
            mockw::Put<std::uint8_t>(hud + icefeather::offsets::minimap::kHud_ActiveFlagOff, 1u);
            mockw::Put<std::uint8_t>(map + icefeather::offsets::minimap::kMap_ReadyFlagOff, 1u);
            mockw::Put<std::uint8_t>(map + icefeather::offsets::minimap::kMap_OpenFlagOff, 1u);

            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_OriginXOff, 0.0f);
            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_OriginYOff, 0.0f);
            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_PanXOff, 0.0f);
            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_PanYOff, 0.0f);
            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_ScaleOff, 0.0005f);
            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_CenterXOff, 960.0f);
            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_CenterYOff, 540.0f);
            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_RadiusOff, 240.0f);

            // 典型极小可逆矩阵: det = 1e-10 (旧版 |det|<=1e-9 会误判 matrix_ok=0!)
            mockw::Put<float>(mtx + icefeather::offsets::minimap::kMatrix_XXOff, 1.0e-5f);
            mockw::Put<float>(mtx + icefeather::offsets::minimap::kMatrix_YXOff, 0.0f);
            mockw::Put<float>(mtx + icefeather::offsets::minimap::kMatrix_XYOff, 0.0f);
            mockw::Put<float>(mtx + icefeather::offsets::minimap::kMatrix_YYOff, 1.0e-5f);
            mockw::Put<float>(mtx + icefeather::offsets::minimap::kMatrix_TXOff, 972.0f);
            mockw::Put<float>(mtx + icefeather::offsets::minimap::kMatrix_TYOff, 548.0f);

            mockw::Put<std::uint32_t>(modal + icefeather::offsets::minimap::kModal_PrimaryTypeOff, 0u);
            mockw::Put<std::uint32_t>(modal + icefeather::offsets::minimap::kModal_SecondaryTypeOff, 0u);
            mockw::Put<float>(main_ctx + icefeather::offsets::minimap::kMainCtx_HudCurveOff, 0.0f);

            j.Write64(g.base() + icefeather::offsets::kRvaHudManagerPtr, hud_mgr);
            j.Write64(g.base() + icefeather::offsets::kRvaUiModalManagerPtr, modal);
            j.Write64(g.base() + icefeather::offsets::kRvaGameMainContextPtr, main_ctx);

            icefeather::NativeMinimapViewState mv_small{};
            const bool ok_small = icefeather::EquipmentReader::ReadNativeMinimapViewStatic(mv_small, 1920.0f, 1080.0f);
            IF_CHECK(ok_small && mv_small.matrix_valid &&
                         mv_small.fail_stage == icefeather::MinimapFail_Ok &&
                         mv_small.has_affine_origin &&
                         std::fabs(mv_small.tx - 972.0f) < 1e-2f &&
                         std::fabs(mv_small.ty - 548.0f) < 1e-2f,
                     "J3-a 小缩放矩阵 (scale=0.0005, det=1e-10) 必须返回 matrix_valid=true (stage=%u det=%.3e affine=%d)",
                     static_cast<unsigned>(mv_small.fail_stage), mv_small.raw_det, mv_small.has_affine_origin ? 1 : 0);

            // Codex-A Medium #5: 合法的 (tx=0.0f, ty=0.0f) 仿射原点必须被接受，绝不可误拒退回 (cx, cy)
            j.Write32(mtx + icefeather::offsets::minimap::kMatrix_TXOff, std::bit_cast<std::uint32_t>(0.0f));
            j.Write32(mtx + icefeather::offsets::minimap::kMatrix_TYOff, std::bit_cast<std::uint32_t>(0.0f));
            icefeather::NativeMinimapViewState mv_zero_aff{};
            const bool ok_zero_aff = icefeather::EquipmentReader::ReadNativeMinimapViewStatic(mv_zero_aff, 1920.0f, 1080.0f);
            IF_CHECK(ok_zero_aff && mv_zero_aff.matrix_valid && mv_zero_aff.has_affine_origin &&
                         std::fabs(mv_zero_aff.tx) < 1e-5f && std::fabs(mv_zero_aff.ty) < 1e-5f,
                     "J3-a 合法仿射原点 (tx=0, ty=0) 必须置 has_affine_origin=true (ok=%d affine=%d tx=%.3f ty=%.3f)",
                     ok_zero_aff ? 1 : 0, mv_zero_aff.has_affine_origin ? 1 : 0, mv_zero_aff.tx, mv_zero_aff.ty);

            // 奇异矩阵 det=0 -> fail_stage == MinimapFail_RangeDet & matrix_valid == false
            j.Write32(mtx + icefeather::offsets::minimap::kMatrix_XXOff, std::bit_cast<std::uint32_t>(1.0f));
            j.Write32(mtx + icefeather::offsets::minimap::kMatrix_XYOff, std::bit_cast<std::uint32_t>(1.0f));
            j.Write32(mtx + icefeather::offsets::minimap::kMatrix_YXOff, std::bit_cast<std::uint32_t>(1.0f));
            j.Write32(mtx + icefeather::offsets::minimap::kMatrix_YYOff, std::bit_cast<std::uint32_t>(1.0f));
            icefeather::NativeMinimapViewState mv_sing{};
            const bool ok_sing = icefeather::EquipmentReader::ReadNativeMinimapViewStatic(mv_sing, 1920.0f, 1080.0f);
            IF_CHECK(!ok_sing && !mv_sing.matrix_valid &&
                         mv_sing.fail_stage == icefeather::MinimapFail_RangeDet &&
                         std::fabs(mv_sing.raw_radius - 240.0f) < 1e-2f,
                     "J3-a 奇异矩阵必须被拒并报 MinimapFail_RangeDet (ok=%d stage=%u)",
                     ok_sing ? 1 : 0, static_cast<unsigned>(mv_sing.fail_stage));

            // 非有限浮点 NaN -> MinimapFail_Floats
            j.Write32(mtx + icefeather::offsets::minimap::kMatrix_XXOff, 0x7FC00000u);
            icefeather::NativeMinimapViewState mv_nan{};
            const bool ok_nan = icefeather::EquipmentReader::ReadNativeMinimapViewStatic(mv_nan, 1920.0f, 1080.0f);
            IF_CHECK(!ok_nan && mv_nan.fail_stage == icefeather::MinimapFail_Floats,
                     "J3-a NaN 浮点必须报 MinimapFail_Floats (实际=%u)", static_cast<unsigned>(mv_nan.fail_stage));

            j.Restore();
        }
    }

    // J3-b: 4 态 AmmoVerdict + 真 AX/AR-23 护卫犬三态 DroneAmmoState + WeaponRounds 副弹仓不完整判 Unknown + 32 槽小地图保送与极端坐标零 UB
    {
        icefeather::EquipmentReader::GearEvalInput in_unk{};
        in_unk.type_hash             = 0xA8CFFB316F0B5C5FULL; // AC-8
        in_unk.is_backpack           = false;
        in_unk.has_weapon_snapshot   = false;
        in_unk.has_observed_empty    = false;
        const auto r_unk = icefeather::EquipmentReader::EvaluateDroppedGearState(in_unk);
        IF_CHECK(r_unk.valid && !r_unk.is_empty &&
                     r_unk.verdict == icefeather::EquipmentReader::AmmoVerdict::Unknown,
                 "J3-b 缺失武器遥测时必须判 AmmoVerdict::Unknown 且绝不可误标 is_empty=true");

        // mag_capacity==0 但 rounds_in_mag>0 绝不误标空
        icefeather::EquipmentReader::GearEvalInput in_loaded_zero_cap{};
        in_loaded_zero_cap.type_hash            = 0xA8CFFB316F0B5C5FULL;
        in_loaded_zero_cap.is_backpack          = false;
        in_loaded_zero_cap.has_weapon_snapshot  = true;
        in_loaded_zero_cap.weapon.valid         = true;
        in_loaded_zero_cap.weapon.rounds_in_mag = 5;
        in_loaded_zero_cap.weapon.mag_capacity  = 0;
        in_loaded_zero_cap.weapon.spare_mags    = 0;
        const auto r_lzc = icefeather::EquipmentReader::EvaluateDroppedGearState(in_loaded_zero_cap);
        IF_CHECK(r_lzc.valid && !r_lzc.is_empty &&
                     r_lzc.verdict == icefeather::EquipmentReader::AmmoVerdict::Usable,
                 "J3-b rounds_in_mag>0 时即使 mag_capacity==0 也必须判 Usable");

        // WeaponRounds 双管/多仓遥测不完整 (rounds_telemetry_complete==false) 即使有旧 observed_empty 也严格判 Unknown
        icefeather::EquipmentReader::GearEvalInput in_partial_rounds{};
        in_partial_rounds.type_hash                 = 0xA8CFFB316F0B5C5FULL;
        in_partial_rounds.is_backpack               = false;
        in_partial_rounds.has_weapon_snapshot       = true;
        in_partial_rounds.used_weapon_rounds        = true;
        in_partial_rounds.rounds_telemetry_complete = false;
        in_partial_rounds.weapon.valid              = true;
        in_partial_rounds.weapon.rounds_in_mag      = 0;
        in_partial_rounds.weapon.mag_capacity       = 10;
        in_partial_rounds.weapon.spare_mags         = 0;
        in_partial_rounds.has_observed_empty        = true;
        in_partial_rounds.observed_empty            = true;
        const auto r_pr = icefeather::EquipmentReader::EvaluateDroppedGearState(in_partial_rounds);
        IF_CHECK(r_pr.valid && !r_pr.is_empty &&
                     r_pr.verdict == icefeather::EquipmentReader::AmmoVerdict::Unknown,
                 "J3-b WeaponRounds 副弹仓遥测不完整时严禁误判 Empty (verdict=%u empty=%d)",
                 static_cast<unsigned>(r_pr.verdict), r_pr.is_empty ? 1 : 0);

        // 单发筒 (GR-8: 0x9F80D67A12A7E40FULL) 直接膛内探针 ext_tube_loaded==true -> Usable
        icefeather::EquipmentReader::GearEvalInput in_gr8{};
        in_gr8.type_hash           = 0x9F80D67A12A7E40FULL;
        in_gr8.is_backpack         = false;
        in_gr8.has_ext_tube_probe  = true;
        in_gr8.ext_tube_loaded     = true;
        const auto r_gr8 = icefeather::EquipmentReader::EvaluateDroppedGearState(in_gr8);
        IF_CHECK(r_gr8.valid && !r_gr8.is_empty &&
                     r_gr8.verdict == icefeather::EquipmentReader::AmmoVerdict::Usable,
                 "J3-b GR-8 外置膛内探针有弹必须判 Usable");

        // 真实 AX/AR-23 护卫犬 (0x255EBC5767D7CEECULL) 三态 DroneAmmoState 完备回归
        constexpr std::uint64_t kRealGuardDogAr23 = 0x255EBC5767D7CEECULL;
        auto eval_dog = [&](icefeather::EquipmentReader::DroneAmmoState st) {
            icefeather::EquipmentReader::GearEvalInput in_dog{};
            in_dog.type_hash                = kRealGuardDogAr23;
            in_dog.is_backpack              = true;
            in_dog.has_backpack_snapshot    = true;
            in_dog.backpack.valid           = true;
            in_dog.backpack.kind            = icefeather::BackpackKind::GuardDog;
            in_dog.backpack.deposit_valid   = true;
            in_dog.backpack.charges_current = 0;
            in_dog.backpack.charges_max     = 8;
            in_dog.drone_ammo_state         = st;
            return icefeather::EquipmentReader::EvaluateDroppedGearState(in_dog);
        };
        const auto r_dog_unk   = eval_dog(icefeather::EquipmentReader::DroneAmmoState::Unknown);
        const auto r_dog_has   = eval_dog(icefeather::EquipmentReader::DroneAmmoState::HasAmmo);
        const auto r_dog_empty = eval_dog(icefeather::EquipmentReader::DroneAmmoState::Empty);
        IF_CHECK(r_dog_unk.valid && !r_dog_unk.is_empty &&
                     r_dog_unk.verdict == icefeather::EquipmentReader::AmmoVerdict::Unknown,
                 "J3-b AX/AR-23 备匣=0 但机载 Unknown 必须保底 Unknown 绝不误标红 (verdict=%u)",
                 static_cast<unsigned>(r_dog_unk.verdict));
        IF_CHECK(r_dog_has.valid && !r_dog_has.is_empty &&
                     r_dog_has.verdict == icefeather::EquipmentReader::AmmoVerdict::Usable,
                 "J3-b AX/AR-23 机载 HasAmmo 必须判 Usable (verdict=%u)",
                 static_cast<unsigned>(r_dog_has.verdict));
        IF_CHECK(r_dog_empty.valid && r_dog_empty.is_empty &&
                     r_dog_empty.verdict == icefeather::EquipmentReader::AmmoVerdict::Empty,
                 "J3-b AX/AR-23 备匣=0 且机载 Empty 必须判 Empty (verdict=%u)",
                 static_cast<unsigned>(r_dog_empty.verdict));

        // 32 槽小地图空弹红标保送 + minimap_dist_2d_m 平面距离写入 + 极端大坐标零 UB
        {
            mockw::Arena& eh = g.heap();
            constexpr std::uint32_t kLoadedCnt = 34u;
            constexpr std::uint32_t kTotalCnt  = kLoadedCnt + 2u; // 34 LAS-99 + 1 极端Z LAS-99 + 1 空弹 EAT-17
            const std::uintptr_t eq_m = eh.Alloc(0x100u, 16);
            const std::uintptr_t hds  = eh.Alloc(8u * 64u, 16);
            const std::uintptr_t rws  = eh.Alloc(0x30u * 64u, 16);
            const std::uintptr_t dp   = eh.Alloc(24u * 64u, 16);
            const std::uintptr_t us_m = eh.Alloc(0x200u, 64);
            const std::uintptr_t us_o = eh.Alloc(8u * 128u, 16);
            const std::uintptr_t us_g = eh.Alloc(128u, 16);
            IF_CHECK(eq_m && hds && rws && dp && us_m && us_o && us_g,
                     "J3-b 32 槽保送测试模拟内存分配必须成功");
            if (eq_m && hds && rws && dp && us_m && us_o && us_g) {
                mockw::Put<std::uint64_t>(us_m + mockw::off::kUS_Objects, us_o);
                mockw::Put<std::uint32_t>(us_m + mockw::off::kUS_Count, 128u);
                mockw::Put<std::uint64_t>(us_m + mockw::off::kUS_Gens, us_g);
                auto bind_pos = [&](std::uint32_t uref, float x, float y, float z) {
                    const std::uint32_t idx   = uref & 0x3FFFFFu;
                    const std::uintptr_t obj  = eh.Alloc(0x200u, 16);
                    const std::uintptr_t pose = eh.Alloc(0x100u, 16);
                    mockw::Put<std::uint8_t>(us_g + idx, static_cast<std::uint8_t>((uref >> 22) & 0xFFu));
                    mockw::Put<std::uint64_t>(us_o + idx * 8u, obj);
                    mockw::Put<std::uint32_t>(obj + 8u, uref);
                    mockw::Put<std::uint64_t>(obj + mockw::off::kUO_Poses, pose);
                    const float p[3]{x, y, z};
                    std::memcpy(reinterpret_cast<void*>(pose + mockw::off::kPose_Trans), p, sizeof(p));
                };

                icefeather::WorldHudFrameSnapshot reset_s{};
                reset_s.phase = icefeather::GamePhase::Loading;
                icefeather::EquipmentReader::UpdateGearOwnershipHistory(reset_s);

                for (std::uint32_t i = 0u; i < kLoadedCnt; ++i) {
                    const std::uint32_t eid  = 0x00095000u + i;
                    const std::uint32_t uref = (3u << 22) | (30u + i);
                    mockw::PutDescriptor(dp + i * 24u, 0x35A61296619CC47EULL, eid, uref, 32767u, 0u);
                    mockw::Put<std::uint64_t>(hds + i * 8u, dp + i * 24u);
                    mockw::Put<std::uint32_t>(rws + i * 0x30u + 0x04u, w.p[0].avatar_entity);
                    mockw::Put<std::uint32_t>(rws + i * 0x30u + 0x0Cu, 1u);
                    bind_pos(uref, w.p[0].pos[0] + 5.0f + static_cast<float>(i), w.p[0].pos[1], w.p[0].pos[2]);
                }
                // 索引 34: 极端大 Z 坐标武器（测试 5cm 桶夹紧零 int64 UB）
                {
                    const std::uint32_t idx  = kLoadedCnt;
                    const std::uint32_t uref = (3u << 22) | 90u;
                    mockw::PutDescriptor(dp + idx * 24u, 0x35A61296619CC47EULL, 0x00095F00u, uref, 32767u, 0u);
                    mockw::Put<std::uint64_t>(hds + idx * 8u, dp + idx * 24u);
                    mockw::Put<std::uint32_t>(rws + idx * 0x30u + 0x04u, w.p[0].avatar_entity);
                    mockw::Put<std::uint32_t>(rws + idx * 0x30u + 0x0Cu, 1u);
                    bind_pos(uref, w.p[0].pos[0] + 10.0f, w.p[0].pos[1], 1.0e7f);
                }
                // 索引 35: 本人空弹 EAT-17（复用已有空弹 WeaponMagazine 实体 w.p[3].support 及其 EntitySystemRoot 注册的 unit_ref = (3<<22)|22），
                // 水平平面 2D 距离 = 45m <= 50m，高差 Z = +35m (3D = 57m > 50m)
                {
                    const std::uint32_t idx  = kLoadedCnt + 1u;
                    const std::uint32_t uref = (3u << 22) | 22u;
                    mockw::PutDescriptor(dp + idx * 24u, mockw::kTypeEat17, w.p[3].support, uref, 32767u, 0u);
                    mockw::Put<std::uint64_t>(hds + idx * 8u, dp + idx * 24u);
                    mockw::Put<std::uint32_t>(rws + idx * 0x30u + 0x04u, w.p[0].avatar_entity);
                    mockw::Put<std::uint32_t>(rws + idx * 0x30u + 0x0Cu, 1u);
                    bind_pos(uref, w.p[0].pos[0] + 45.0f, w.p[0].pos[1], w.p[0].pos[2] + 35.0f);
                }
                mockw::Put<std::uint32_t>(eq_m + 0x10u, kTotalCnt);
                mockw::Put<std::uint64_t>(eq_m + 0x38u, hds);
                mockw::Put<std::uint64_t>(eq_m + 0x40u, rws);

                mockw::Journal pj;
                pj.Write64(g.base() + mockw::kRva_Equipment, eq_m);
                pj.Write64(g.exe_base() + mockw::kExeRva_UnitStorage, us_m);

                auto make_es = [&]() {
                    icefeather::WorldHudFrameSnapshot es{};
                    es.phase             = icefeather::GamePhase::InMission;
                    es.squad_count       = 1;
                    es.squad[0].valid    = true;
                    es.squad[0].is_local = true;
                    es.squad[0].is_alive = true;
                    es.squad[0].peer_id  = w.p[0].peer;
                    es.squad[0].unit_ref = (static_cast<std::uint64_t>(w.p[0].avatar_unit) << 32) |
                                           static_cast<std::uint64_t>(w.p[0].avatar_entity);
                    es.squad[0].world_pos_valid = true;
                    std::memcpy(es.squad[0].world_pos, w.p[0].pos, sizeof(w.p[0].pos));
                    return es;
                };

                icefeather::EquipmentReader::DroppedGearScanOptions popts{};
                popts.own_empty              = true;
                popts.show_all_own_gear      = true;
                popts.max_distance_m         = 80.0f;
                popts.minimap_max_distance_m = 50.0f;

                auto es1 = make_es();
                (void)icefeather::EquipmentReader::ScanDroppedGear(es1, popts);

                // 全部卸下落地
                for (std::uint32_t i = 0u; i < kTotalCnt; ++i) {
                    mockw::Put<std::uint32_t>(rws + i * 0x30u + 0x04u, 0xFFFFFFFFu);
                }
                auto es2 = make_es();
                const std::int32_t emit_n = icefeather::EquipmentReader::ScanDroppedGear(es2, popts);
                pj.Restore();
                icefeather::EquipmentReader::UpdateGearOwnershipHistory(reset_s);

                IF_CHECK(emit_n == static_cast<std::int32_t>(sizeof(es2.empty_weapons) / sizeof(es2.empty_weapons[0])) &&
                             es2.empty_weapons[0].item_hash == mockw::kTypeEat17 &&
                             es2.empty_weapons[0].is_empty &&
                             std::fabs(es2.empty_weapons[0].minimap_dist_2d_m - 45.0f) < 0.5f &&
                             es2.empty_weapons[0].distance_m > 55.0f,
                         "J3-b 32 槽保送必须把 2D=45m(3D=57m) 空弹 EAT-17 排在 34 把更近非空武器之前 "
                         "(n=%d top_hash=0x%llX empty=%d d2d=%.1f d3d=%.1f)",
                         emit_n, static_cast<unsigned long long>(es2.empty_weapons[0].item_hash),
                         es2.empty_weapons[0].is_empty ? 1 : 0,
                         es2.empty_weapons[0].minimap_dist_2d_m, es2.empty_weapons[0].distance_m);
            }
        }
    }
#endif // IF_TEST_HAS_EQUIP

#if IF_TEST_HAS_SQUAD
    // J3-c: UTF-8 半字截断清洗 ("冰羽\xE7\xBB" -> "冰羽"，完整 4 字节 "刺𫚉" 保留)
    {
        char trunc_buf[32]{};
        std::memcpy(trunc_buf, "冰羽\xE7\xBB", 9u); // "冰羽" (6B) + 不完整 3 字节汉字前缀 2B + '\0'
        icefeather::SquadReader::SanitizeUtf8InPlace(trunc_buf, sizeof(trunc_buf));
        IF_CHECK(std::strcmp(trunc_buf, "冰羽") == 0,
                 "J3-c 半字截断 UTF-8 必须安全修剪为 \"冰羽\" (实际=\"%s\")", trunc_buf);

        char smp4_buf[32]{};
        std::memcpy(smp4_buf, "刺\xF0\xAB\x9A\x89", 8u); // "刺𫚉"
        icefeather::SquadReader::SanitizeUtf8InPlace(smp4_buf, sizeof(smp4_buf));
        IF_CHECK(std::strcmp(smp4_buf, "刺\xF0\xAB\x9A\x89") == 0,
                 "J3-c 合法 4 字节 UTF-8 \"刺𫚉\" 必须完整保留");
    }
#endif

    (void)w;
    pipe.ResetAll();
    std::printf("  用例 J R2 三大新修回归套件执行完毕！\n");
}

// ----------------------------------------------------------------------------
// 用例 K：C++20 性能优化专项回归（safe_mem 批处理固定/可执行节自检 + EquipmentReader 分频/0 堆分配 + 0 泄漏）
// ----------------------------------------------------------------------------
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static void __cdecl K1_SelfTextProbeFn(void* ctx) {
    if (ctx != nullptr) {
        *static_cast<std::uint32_t*>(ctx) = 0x5A5A1234u;
    }
}

struct K1FaultCtx {
    std::uint32_t observed_depth{0u};
    volatile int* bad_ptr{nullptr};
};

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static void __cdecl K1_FaultingNestedBatchFn(void* raw) {
    auto* c = static_cast<K1FaultCtx*>(raw);
    icefeather::safe_mem::ScopedMemoryGuardBatchPin inner_a{};
    icefeather::safe_mem::ScopedMemoryGuardBatchPin inner_b{};
    if (c != nullptr) {
        c->observed_depth = icefeather::safe_mem::ScopedMemoryGuardBatchPin::current_depth();
        *(c->bad_ptr) = 123;
    }
}

static std::atomic<std::uint32_t> g_k1_mock_read_calls{0u};

static bool __cdecl K1_MockGuardRead(const void* src, void* dst, std::size_t size) {
    if (src == nullptr || dst == nullptr || size == 0u) {
        return false;
    }
    g_k1_mock_read_calls.fetch_add(1u, std::memory_order_relaxed);
    std::memcpy(dst, src, size);
    return true;
}

struct K1ShutdownSync {
    std::atomic<int> started{0};
    std::atomic<int> finished{0};
};

static DWORD WINAPI K1_ShutdownWorker(LPVOID param) {
    auto* s = static_cast<K1ShutdownSync*>(param);
    if (s != nullptr) {
        s->started.store(1, std::memory_order_release);
        icefeather::safe_mem::ShutdownMemoryGuard();
        s->finished.store(1, std::memory_order_release);
    }
    return 0u;
}

static int        g_k1_data_var = 0x13572468;
static int        g_k1_bss_var  = 0;
static const char kK1RdataStr[] = "icefeather_k1_rdata_non_exec";

void CaseK_PerfOptimizationRegressionSuite(AllPipeline& pipe, mockw::MockGame& g, const mockw::ExpectedWorld& w) {
    std::printf("\n[用例 K] 性能优化专项回归 (ScopedMemoryGuardBatchPin / IsExecutableCodeAddress / Equipment分频与0堆泄漏)\n");
    g_stage.store("K-性能专项回归");
    pipe.ResetAll();
    icefeather::SetMockGameDllBaseForTesting(g.base(), true);
#if IF_TEST_HAS_SQUAD
    icefeather::SquadReader::SetMockExeBaseForTesting(g.exe_base());
#endif
#if IF_TEST_HAS_ENEMIES
    icefeather::WorldEnemiesReader::SetMockExeBaseForTesting(g.exe_base());
#endif

    // ------------------------------------------------------------------------
    // K1-a: IsExecutableCodeAddress 自身 .text 零系统调用直通 + 外部 DLL 放行 + 严拒空/栈/堆/数据区/只读/不可访问页
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        const auto self_fn_addr = reinterpret_cast<std::uintptr_t>(&K1_SelfTextProbeFn);
        const auto self_ok      = icefeather::safe_mem::IsExecutableCodeAddress(self_fn_addr);
        const auto self_fast    = icefeather::safe_mem::detail::IsSelfModuleExecutableAddress(self_fn_addr);
        IF_CHECK(self_ok && self_fast,
                 "K1-a 自身 .text 函数地址必须通过 IsExecutableCodeAddress 且命中自身无系统调用缓存 (ok=%d fast=%d)",
                 self_ok ? 1 : 0, self_fast ? 1 : 0);

        HMODULE h_k32 = ::GetModuleHandleW(L"kernel32.dll");
        const auto ext_fn_addr = reinterpret_cast<std::uintptr_t>(
            reinterpret_cast<void*>(h_k32 ? ::GetProcAddress(h_k32, "GetCurrentProcessId") : nullptr));
        IF_CHECK(ext_fn_addr != 0u &&
                     icefeather::safe_mem::IsExecutableCodeAddress(ext_fn_addr) &&
                     !icefeather::safe_mem::detail::IsSelfModuleExecutableAddress(ext_fn_addr),
                 "K1-a 外部系统 DLL 可执行入口必须经 VirtualQuery 回退放行且不误判为自身节");

        int   stack_var = 0xCAFE;
        void* heap_mem  = std::malloc(64u);
        void* rw_page   = ::VirtualAlloc(nullptr, 0x1000u, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        void* ro_page   = ::VirtualAlloc(nullptr, 0x1000u, MEM_RESERVE | MEM_COMMIT, PAGE_READONLY);
        void* na_page   = ::VirtualAlloc(nullptr, 0x1000u, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
        HMODULE self_pe = ::GetModuleHandleW(nullptr);
        g_k1_bss_var    = stack_var;

        const bool rej_null   = !icefeather::safe_mem::IsExecutableCodeAddress(0u);
        const bool rej_low    = !icefeather::safe_mem::IsExecutableCodeAddress(0x1000u);
        const bool rej_dead   = !icefeather::safe_mem::IsExecutableCodeAddress(0xDEADu);
        const bool rej_kern   = !icefeather::safe_mem::IsExecutableCodeAddress(0xFFFF800000000000ULL) &&
                                !icefeather::safe_mem::IsExecutableCodeAddress(0xFFFFFFFFFFFFFFFFULL);
        const bool rej_stack  = !icefeather::safe_mem::IsExecutableCodeAddress(reinterpret_cast<std::uintptr_t>(&stack_var));
        const bool rej_heap   = (heap_mem != nullptr) &&
                                !icefeather::safe_mem::IsExecutableCodeAddress(reinterpret_cast<std::uintptr_t>(heap_mem));
        const bool rej_rw     = (rw_page != nullptr) &&
                                !icefeather::safe_mem::IsExecutableCodeAddress(reinterpret_cast<std::uintptr_t>(rw_page));
        const bool rej_ro     = (ro_page != nullptr) &&
                                !icefeather::safe_mem::IsExecutableCodeAddress(reinterpret_cast<std::uintptr_t>(ro_page));
        const bool rej_na     = (na_page != nullptr) &&
                                !icefeather::safe_mem::IsExecutableCodeAddress(reinterpret_cast<std::uintptr_t>(na_page));
        const bool rej_data   = !icefeather::safe_mem::IsExecutableCodeAddress(reinterpret_cast<std::uintptr_t>(&g_k1_data_var));
        const bool rej_bss    = !icefeather::safe_mem::IsExecutableCodeAddress(reinterpret_cast<std::uintptr_t>(&g_k1_bss_var));
        const bool rej_rdata  = !icefeather::safe_mem::IsExecutableCodeAddress(reinterpret_cast<std::uintptr_t>(&kK1RdataStr[0]));
        const bool rej_pe_hdr = (self_pe != nullptr) &&
                                !icefeather::safe_mem::IsExecutableCodeAddress(reinterpret_cast<std::uintptr_t>(self_pe));

        // 顺带验证 SafeWriteMemory(..., unprotect_readonly=false) 仍严格拒绝只读页
        const std::uint32_t probe_val = 0x12345678u;
        const bool ro_write_rejected =
            (ro_page != nullptr) &&
            !icefeather::safe_mem::SafeWriteMemory(ro_page, &probe_val, sizeof(probe_val), false);

        if (heap_mem) std::free(heap_mem);
        if (rw_page)  ::VirtualFree(rw_page, 0, MEM_RELEASE);
        if (ro_page)  ::VirtualFree(ro_page, 0, MEM_RELEASE);
        if (na_page)  ::VirtualFree(na_page, 0, MEM_RELEASE);

        IF_CHECK(rej_null && rej_low && rej_dead && rej_kern &&
                     rej_stack && rej_heap && rej_rw && rej_ro && rej_na &&
                     rej_data && rej_bss && rej_rdata && rej_pe_hdr && ro_write_rejected,
                 "K1-a IsExecutableCodeAddress 必须严拒空/低/内核/栈/堆/RW/RO/NOACCESS/data/bss/rdata/PE头 "
                 "(null=%d stack=%d heap=%d data=%d rdata=%d pe=%d ro_wr=%d)",
                 rej_null ? 1 : 0, rej_stack ? 1 : 0, rej_heap ? 1 : 0,
                 rej_data ? 1 : 0, rej_rdata ? 1 : 0, rej_pe_hdr ? 1 : 0, ro_write_rejected ? 1 : 0);
    }

    // ------------------------------------------------------------------------
    // K1-b: ScopedMemoryGuardBatchPin 嵌套重入 + 跨线程 ShutdownMemoryGuard 阻塞排空 + 同线程零自锁 + VEH 异常回卷零泄漏
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        icefeather::safe_mem::ShutdownMemoryGuard();
        auto& reg = icefeather::safe_mem::detail::GetMemoryGuardRegistry();

        auto bind_mock_slot0 = [&]() noexcept {
            reg.slots[0].in_flight.store(0u, std::memory_order_seq_cst);
            reg.slots[0].module_handle     = nullptr; // 仅验证槽位排空与函数指针释放，不触发无效 FreeLibrary
            reg.slots[0].is_active         = nullptr;
            reg.slots[0].safe_read_memory  = &K1_MockGuardRead;
            reg.slots[0].safe_read_ptr     = nullptr;
            reg.slots[0].safe_write_memory = nullptr;
            reg.slots[0].safe_call_void    = nullptr;
            reg.slots[0].safe_call_u64     = nullptr;
            reg.active_slot.store(0, std::memory_order_seq_cst);
            reg.init_state.store(2, std::memory_order_release);
        };

        // (1) 三层嵌套重入：in_flight 始终保持 1，内层 ScopedMemoryGuardPin 零原子复用 (owns_pin==false)
        bind_mock_slot0();
        g_k1_mock_read_calls.store(0u, std::memory_order_relaxed);
        IF_CHECK(icefeather::safe_mem::ScopedMemoryGuardBatchPin::current_depth() == 0u &&
                     reg.slots[0].in_flight.load(std::memory_order_seq_cst) == 0u,
                 "K1-b 初始 BatchPin 深度与 in_flight 必须为 0");
        {
            icefeather::safe_mem::ScopedMemoryGuardBatchPin b1{};
            IF_CHECK(b1.is_bound() &&
                         icefeather::safe_mem::ScopedMemoryGuardBatchPin::current_depth() == 1u &&
                         reg.slots[0].in_flight.load(std::memory_order_seq_cst) == 1u,
                     "K1-b 第 1 层 BatchPin 应绑定槽 0 且 in_flight==1");
            {
                icefeather::safe_mem::ScopedMemoryGuardBatchPin b2{};
                icefeather::safe_mem::ScopedMemoryGuardBatchPin b3{};
                icefeather::safe_mem::detail::ScopedMemoryGuardPin inner_pin{};
                const std::uint64_t src_v = 0x1122334455667788ULL;
                std::uint64_t       dst_v = 0u;
                const bool rd_ok = icefeather::safe_mem::SafeRead(
                    reinterpret_cast<std::uintptr_t>(&src_v), dst_v);
                IF_CHECK(b2.is_bound() && b3.is_bound() &&
                             icefeather::safe_mem::ScopedMemoryGuardBatchPin::current_depth() == 3u &&
                             reg.slots[0].in_flight.load(std::memory_order_seq_cst) == 1u &&
                             !inner_pin.owns_pin() && inner_pin.get() == &reg.slots[0] &&
                             rd_ok && dst_v == src_v &&
                             g_k1_mock_read_calls.load(std::memory_order_relaxed) >= 1u,
                         "K1-b 3 层嵌套重入必须维持 in_flight==1、inner_pin owns_pin==false 且直通槽 0 读取");
            }
            IF_CHECK(icefeather::safe_mem::ScopedMemoryGuardBatchPin::current_depth() == 1u &&
                         reg.slots[0].in_flight.load(std::memory_order_seq_cst) == 1u,
                     "K1-b 内层析构后深度应回到 1 且仍持有 1 次 in_flight");
        }
        IF_CHECK(icefeather::safe_mem::ScopedMemoryGuardBatchPin::current_depth() == 0u &&
                     reg.slots[0].in_flight.load(std::memory_order_seq_cst) == 0u,
                 "K1-b 最外层析构后深度与 in_flight 必须归零");

        // (2) 跨线程解绑排空安全：主线程持有双层嵌套 BatchPin 时，后台线程 ShutdownMemoryGuard() 必须严格阻塞直到最外层析构！
        K1ShutdownSync sync{};
        HANDLE th = nullptr;
        {
            icefeather::safe_mem::ScopedMemoryGuardBatchPin outer{};
            {
                icefeather::safe_mem::ScopedMemoryGuardBatchPin inner{};
                th = ::CreateThread(nullptr, 0, K1_ShutdownWorker, &sync, 0, nullptr);
                IF_CHECK(th != nullptr, "K1-b 创建跨线程 Shutdown 排空测试线程必须成功");
                const std::uint64_t t_wait = ::GetTickCount64();
                while (sync.started.load(std::memory_order_acquire) == 0 &&
                       (::GetTickCount64() - t_wait) < 1000u) {
                    ::Sleep(1u);
                }
                ::Sleep(25u);
                IF_CHECK(sync.started.load(std::memory_order_acquire) == 1 &&
                             sync.finished.load(std::memory_order_acquire) == 0 &&
                             reg.slots[0].safe_read_memory == &K1_MockGuardRead &&
                             reg.slots[0].in_flight.load(std::memory_order_seq_cst) == 1u,
                         "K1-b 双层 BatchPin 持有期间，跨线程 ShutdownMemoryGuard 必须严格阻塞于 DrainSlotInFlight 且绝不清空槽位");
            }
            // 内层退出后 outer 仍持有 in_flight==1，Shutdown 仍必须继续等待！
            ::Sleep(15u);
            IF_CHECK(sync.finished.load(std::memory_order_acquire) == 0 &&
                         reg.slots[0].safe_read_memory == &K1_MockGuardRead,
                     "K1-b 仅内层退出而外层仍在作用域内时，跨线程 ShutdownMemoryGuard 仍不可释放槽位");
        }
        // 最外层析构归还 in_flight 后，跨线程 ShutdownMemoryGuard 必须立即排空完成并清空槽位
        const DWORD wait_rc = (th != nullptr) ? ::WaitForSingleObject(th, 2000u) : WAIT_FAILED;
        if (th != nullptr) {
            ::CloseHandle(th);
        }
        IF_CHECK(wait_rc == WAIT_OBJECT_0 &&
                     sync.finished.load(std::memory_order_acquire) == 1 &&
                     reg.active_slot.load(std::memory_order_seq_cst) == -1 &&
                     reg.slots[0].safe_read_memory == nullptr &&
                     reg.slots[0].in_flight.load(std::memory_order_seq_cst) == 0u,
                 "K1-b 外层 BatchPin 析构后跨线程 ShutdownMemoryGuard 必须立即完成排空并释放槽 0 (rc=%lu fin=%d active=%d)",
                 static_cast<unsigned long>(wait_rc), sync.finished.load(), reg.active_slot.load());

        // (3) 同线程防自锁：本线程持有嵌套 BatchPin 期间主动调用 BindExternalMemoryGuard / ShutdownMemoryGuard 绝不死锁
        bind_mock_slot0();
        {
            icefeather::safe_mem::ScopedMemoryGuardBatchPin b1{};
            icefeather::safe_mem::ScopedMemoryGuardBatchPin b2{};
            icefeather::safe_mem::BindExternalMemoryGuard(nullptr);
            IF_CHECK(icefeather::safe_mem::ScopedMemoryGuardBatchPin::current_depth() == 2u &&
                         reg.slots[0].in_flight.load(std::memory_order_seq_cst) == 0u,
                     "K1-b 同线程 BatchPin 内调用 BindExternalMemoryGuard 必须零自锁并清空旧槽 in_flight");
        }
        bind_mock_slot0();
        {
            icefeather::safe_mem::ScopedMemoryGuardBatchPin b1{};
            icefeather::safe_mem::ShutdownMemoryGuard();
            const std::uint32_t local_src = 0xAABBCCDDu;
            std::uint32_t       local_dst = 0u;
            const bool fallback_ok = icefeather::safe_mem::SafeRead(
                reinterpret_cast<std::uintptr_t>(&local_src), local_dst);
            IF_CHECK(!b1.is_bound() && fallback_ok && local_dst == local_src &&
                         reg.active_slot.load(std::memory_order_seq_cst) == -1 &&
                         reg.slots[0].in_flight.load(std::memory_order_seq_cst) == 0u,
                     "K1-b 同线程 BatchPin 内调用 ShutdownMemoryGuard 必须零自锁且后续 SafeRead 无缝降级本地回退");
        }

        // (4) VEH/SEH 异常回卷防泄漏：SafeCallVoid 回调内构造嵌套 BatchPin 后发生访问违例，返回后 depth/in_flight 必须 100% 归零
        bind_mock_slot0();
        K1FaultCtx fctx{};
        fctx.bad_ptr = nullptr;
        const bool fault_ret = icefeather::safe_mem::SafeCallVoid(&K1_FaultingNestedBatchFn, &fctx, "k1_fault_rollback");
        IF_CHECK(!fault_ret && fctx.observed_depth == 2u &&
                     icefeather::safe_mem::ScopedMemoryGuardBatchPin::current_depth() == 0u &&
                     reg.slots[0].in_flight.load(std::memory_order_seq_cst) == 0u,
                 "K1-b SafeCallVoid 硬件异常回卷后必须恢复 BatchPin 深度与 in_flight 归零 (ret=%d obs=%u depth=%u inf=%u)",
                 fault_ret ? 1 : 0, fctx.observed_depth,
                 icefeather::safe_mem::ScopedMemoryGuardBatchPin::current_depth(),
                 reg.slots[0].in_flight.load(std::memory_order_seq_cst));
        icefeather::safe_mem::ShutdownMemoryGuard();
    }

#if IF_TEST_HAS_EQUIP && IF_TEST_HAS_SQUAD
    // ------------------------------------------------------------------------
    // K2-a: EquipmentReader::ReadMemberEquipment 首次必读与分频热路径行为不丢武器/背包
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        icefeather::EquipmentReader::ResetCache();
        icefeather::SquadReader::ResetTransientCache();

        const std::uintptr_t mag      = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_WeaponMagazine);
        const std::uintptr_t mag_rows = mag ? mockw::Get<std::uint64_t>(mag + mockw::off::kMAG_Rows) : 0u;
        IF_CHECK(mag_rows != 0u, "K2-a WeaponMagazine rows 地址必须有效");

        auto make_member = [&](std::size_t pi, bool is_local) {
            icefeather::SquadMemberSnapshot m{};
            m.valid    = true;
            m.is_local = is_local;
            m.is_alive = true;
            m.peer_id  = w.p[pi].peer;
            m.unit_ref = (static_cast<std::uint64_t>(w.p[pi].avatar_unit) << 32) |
                         static_cast<std::uint64_t>(w.p[pi].avatar_entity);
            return m;
        };

        constexpr std::uintptr_t kWorldA = 0x11110000ULL;
        constexpr std::uintptr_t kWorldB = 0x22220000ULL;

        // 1) 本机槽 (P0，步长 2 帧)：首次必读 -> 改弹药后第 2 帧分频跳过保留旧快照不丢武器/背包 -> 第 3 帧必刷新！
        auto m0 = make_member(0u, true);
        const bool p0_f1 = icefeather::EquipmentReader::ReadMemberEquipment(m0, kWorldA, true, false);
        IF_CHECK(p0_f1 && m0.primary.valid && m0.support.valid && m0.backpack.valid &&
                     m0.primary.rounds_in_mag == static_cast<std::int32_t>(w.p[0].mag_rounds) &&
                     m0.backpack.charges_current == static_cast<std::int32_t>(w.p[0].backpack_amount),
                 "K2-a 本机首次 ReadMemberEquipment(enable_stride=true) 必须立即全读武器与背包 (ok=%d r=%d pack=%d)",
                 p0_f1 ? 1 : 0, m0.primary.rounds_in_mag, m0.backpack.charges_current);

        if (mag_rows != 0u) {
            mockw::Journal mj;
            const std::uint32_t p0_new_rounds = w.p[0].mag_rounds + 3u;
            mj.Write32(mag_rows + 0u * 12u + 4u, p0_new_rounds);

            // 模拟主循环每帧清空后重填的干净槽位对象，验证跳过帧完整回填历史武器/背包，绝不丢失！
            auto m0_f2 = make_member(0u, true);
            const bool p0_f2 = icefeather::EquipmentReader::ReadMemberEquipment(m0_f2, kWorldA, true, false);
            IF_CHECK(p0_f2 && m0_f2.primary.valid && m0_f2.support.valid && m0_f2.backpack.valid &&
                         m0_f2.primary.rounds_in_mag == static_cast<std::int32_t>(w.p[0].mag_rounds) &&
                         m0_f2.backpack.charges_current == static_cast<std::int32_t>(w.p[0].backpack_amount),
                     "K2-a 本机分频跳过帧必须复用缓存不丢武器/背包 (ok=%d pri=%d sup=%d pack=%d r=%d)",
                     p0_f2 ? 1 : 0, m0_f2.primary.valid ? 1 : 0, m0_f2.support.valid ? 1 : 0,
                     m0_f2.backpack.valid ? 1 : 0, m0_f2.primary.rounds_in_mag);

            auto m0_f3 = make_member(0u, true);
            const bool p0_f3 = icefeather::EquipmentReader::ReadMemberEquipment(m0_f3, kWorldA, true, false);
            IF_CHECK(p0_f3 && m0_f3.primary.valid && m0_f3.support.valid && m0_f3.backpack.valid &&
                         m0_f3.primary.rounds_in_mag == static_cast<std::int32_t>(p0_new_rounds),
                     "K2-a 本机第 3 帧 (stride=2 周期命中) 必须实读更新弹药并保持背包有效 (r=%d exp=%u)",
                     m0_f3.primary.rounds_in_mag, p0_new_rounds);
            mj.Restore();
        }

        // 2) 队友槽 (P1，步长 6 帧)：首次必读 -> 连续 5 跳过帧不丢武器/背包 -> 第 7 帧刷新 -> world_ptr / force_refresh 立即刷新
        auto m1 = make_member(1u, false);
        const bool p1_f1 = icefeather::EquipmentReader::ReadMemberEquipment(m1, kWorldA, true, false);
        IF_CHECK(p1_f1 && m1.primary.valid && m1.support.valid && m1.backpack.valid &&
                     m1.primary.rounds_in_mag == static_cast<std::int32_t>(w.p[1].mag_rounds) &&
                     m1.backpack.charges_current == static_cast<std::int32_t>(w.p[1].backpack_amount),
                 "K2-a 队友首次 ReadMemberEquipment(enable_stride=true) 必须立即全读武器与背包");

        if (mag_rows != 0u) {
            mockw::Journal mj;
            const std::uint32_t p1_r1 = w.p[1].mag_rounds + 5u;
            mj.Write32(mag_rows + 1u * 12u + 4u, p1_r1);

            bool all_skip_kept = true;
            for (int f = 2; f <= 6; ++f) {
                auto mf = make_member(1u, false);
                const bool ok = icefeather::EquipmentReader::ReadMemberEquipment(mf, kWorldA, true, false);
                if (!ok || !mf.primary.valid || !mf.support.valid || !mf.backpack.valid ||
                    mf.primary.rounds_in_mag != static_cast<std::int32_t>(w.p[1].mag_rounds) ||
                    mf.backpack.charges_current != static_cast<std::int32_t>(w.p[1].backpack_amount)) {
                    all_skip_kept = false;
                    break;
                }
            }
            IF_CHECK(all_skip_kept, "K2-a 队友连续 5 个分频跳过帧必须全部保留武器与背包快照 (0 闪烁丢失)");

            auto m1_f7 = make_member(1u, false);
            const bool p1_f7 = icefeather::EquipmentReader::ReadMemberEquipment(m1_f7, kWorldA, true, false);
            IF_CHECK(p1_f7 && m1_f7.primary.valid && m1_f7.backpack.valid &&
                         m1_f7.primary.rounds_in_mag == static_cast<std::int32_t>(p1_r1),
                     "K2-a 队友第 7 帧 (stride=6 周期命中) 必须立即实读更新弹药 (r=%d exp=%u)",
                     m1_f7.primary.rounds_in_mag, p1_r1);

            // 切世界 world_ptr (kWorldA -> kWorldB) 立即刷新（不受跳过步长阻碍）
            const std::uint32_t p1_r2 = w.p[1].mag_rounds + 9u;
            mj.Write32(mag_rows + 1u * 12u + 4u, p1_r2);
            auto m1_world = make_member(1u, false);
            const bool ok_world = icefeather::EquipmentReader::ReadMemberEquipment(m1_world, kWorldB, true, false);
            IF_CHECK(ok_world && m1_world.primary.rounds_in_mag == static_cast<std::int32_t>(p1_r2),
                     "K2-a world_ptr 变化必须立即刷新队友装备 (r=%d exp=%u)",
                     m1_world.primary.rounds_in_mag, p1_r2);

            // force_refresh==true 立即刷新
            const std::uint32_t p1_r3 = w.p[1].mag_rounds + 12u;
            mj.Write32(mag_rows + 1u * 12u + 4u, p1_r3);
            auto m1_force = make_member(1u, false);
            const bool ok_force = icefeather::EquipmentReader::ReadMemberEquipment(m1_force, kWorldB, true, true);
            IF_CHECK(ok_force && m1_force.primary.rounds_in_mag == static_cast<std::int32_t>(p1_r3),
                     "K2-a force_refresh=true 必须立即刷新队友装备 (r=%d exp=%u)",
                     m1_force.primary.rounds_in_mag, p1_r3);

            mj.Restore();
        }
        icefeather::EquipmentReader::ResetCache();
    }

    // ------------------------------------------------------------------------
    // K2-b: ReadNativeMinimapViewStatic & UpdateGearOwnershipHistory / ScanDroppedGear 稳态 0 堆分配与 0 堆泄漏
    // ------------------------------------------------------------------------
    {
        g_progress.fetch_add(1);
        mockw::Arena& h = g.heap();
        const std::uintptr_t hud_mgr  = h.Alloc(0x480000u, 4096);
        const std::uintptr_t modal    = h.Alloc(0x5000u, 16);
        const std::uintptr_t main_ctx = h.Alloc(0xB0000u, 4096);
        const std::uintptr_t eq_mgr   = h.Alloc(0x100u, 16);
        const std::uintptr_t heads    = h.Alloc(8u * 8u, 16);
        const std::uintptr_t rows     = h.Alloc(8u * 0x30u, 16);
        const std::uintptr_t d_pool   = h.Alloc(8u * 24u, 16);

        IF_CHECK(hud_mgr && modal && main_ctx && eq_mgr && heads && rows && d_pool,
                 "K2-b 模拟 Minimap 与 EquipmentComponent 内存分配必须成功");
        if (hud_mgr && modal && main_ctx && eq_mgr && heads && rows && d_pool) {
            mockw::Journal j;
            const std::uintptr_t hud = hud_mgr + icefeather::offsets::minimap::kHudMgr_MissionHudOff;
            const std::uintptr_t map = hud + icefeather::offsets::minimap::kHud_MinimapOff;
            const std::uintptr_t hdr = map + icefeather::offsets::minimap::kMap_HeaderOff;
            const std::uintptr_t mtx = map + icefeather::offsets::minimap::kMap_MatrixOff;

            mockw::Put<std::uint8_t>(hud_mgr + icefeather::offsets::minimap::kHudMgr_BuiltFlagOff, 1u);
            mockw::Put<std::uint8_t>(hud + icefeather::offsets::minimap::kHud_VisibleFlagOff, 1u);
            mockw::Put<std::uint8_t>(hud + icefeather::offsets::minimap::kHud_ActiveFlagOff, 1u);
            mockw::Put<std::uint8_t>(map + icefeather::offsets::minimap::kMap_ReadyFlagOff, 1u);
            mockw::Put<std::uint8_t>(map + icefeather::offsets::minimap::kMap_OpenFlagOff, 0u); // 先测关图短路

            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_ScaleOff, 0.002f);
            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_CenterXOff, 960.0f);
            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_CenterYOff, 540.0f);
            mockw::Put<float>(hdr + icefeather::offsets::minimap::kHeader_RadiusOff, 240.0f);
            mockw::Put<float>(mtx + icefeather::offsets::minimap::kMatrix_XXOff, 0.01f);
            mockw::Put<float>(mtx + icefeather::offsets::minimap::kMatrix_YYOff, 0.01f);
            mockw::Put<float>(mtx + icefeather::offsets::minimap::kMatrix_TXOff, 960.0f);
            mockw::Put<float>(mtx + icefeather::offsets::minimap::kMatrix_TYOff, 540.0f);

            j.Write64(g.base() + icefeather::offsets::kRvaHudManagerPtr, hud_mgr);
            j.Write64(g.base() + icefeather::offsets::kRvaUiModalManagerPtr, modal);
            j.Write64(g.base() + icefeather::offsets::kRvaGameMainContextPtr, main_ctx);

            // (1) ReadNativeMinimapViewStatic 关图快速返回 MinimapFail_MapOpen + 开图 50 轮 0 堆分配/0 堆泄漏
            icefeather::NativeMinimapViewState mv{};
            const bool closed_ok = icefeather::EquipmentReader::ReadNativeMinimapViewStatic(mv, 1920.0f, 1080.0f);
            IF_CHECK(!closed_ok && mv.fail_stage == icefeather::MinimapFail_MapOpen,
                     "K2-b 小地图关闭时 ReadNativeMinimapViewStatic 必须快速返回 MinimapFail_MapOpen (stage=%u)",
                     static_cast<unsigned>(mv.fail_stage));

            mockw::Put<std::uint8_t>(map + icefeather::offsets::minimap::kMap_OpenFlagOff, 1u);
            bool open_all_ok = true;
            std::uint64_t mm_allocs = 0u, mm_frees = 0u;
            {
                ScopedHeapAudit audit{};
                for (int r = 0; r < 50; ++r) {
                    if (!icefeather::EquipmentReader::ReadNativeMinimapViewStatic(mv, 1920.0f, 1080.0f) ||
                        !mv.matrix_valid) {
                        open_all_ok = false;
                        break;
                    }
                }
                mm_allocs = audit.Allocs();
                mm_frees  = audit.Frees();
            }
            IF_CHECK(open_all_ok && mm_allocs == 0u && mm_frees == 0u,
                     "K2-b ReadNativeMinimapViewStatic 50 轮连续读取必须 0 堆分配 0 堆泄漏 (ok=%d allocs=%llu frees=%llu)",
                     open_all_ok ? 1 : 0,
                     static_cast<unsigned long long>(mm_allocs),
                     static_cast<unsigned long long>(mm_frees));

            // (2) UpdateGearOwnershipHistory + ScanDroppedGear 稳态 50 轮 0 堆分配 + 全周期 ResetCache 0 堆泄漏
            constexpr std::uint64_t kHashApex = 0xB814EECE17533BC4ULL;
            const std::uint32_t ctrl_uref     = (3u << 22) | 22u;
            mockw::PutDescriptor(d_pool + 0u, kHashApex, 0x99101u, ctrl_uref, 32767u, 0u);
            mockw::Put<std::uint64_t>(heads + 0u, d_pool + 0u);
            mockw::Put<std::uint32_t>(rows + 0x04u, w.p[0].avatar_entity);
            mockw::Put<std::uint32_t>(rows + 0x0Cu, 1u);
            mockw::Put<std::uint32_t>(eq_mgr + 0x10u, 1u);
            mockw::Put<std::uint64_t>(eq_mgr + 0x38u, heads);
            mockw::Put<std::uint64_t>(eq_mgr + 0x40u, rows);
            j.Write64(g.base() + mockw::kRva_Equipment, eq_mgr);

            icefeather::WorldHudFrameSnapshot es{};
            es.phase             = icefeather::GamePhase::InMission;
            es.squad_count       = 1;
            es.squad[0].valid    = true;
            es.squad[0].is_local = true;
            es.squad[0].is_alive = true;
            es.squad[0].peer_id  = w.p[0].peer;
            es.squad[0].unit_ref = (static_cast<std::uint64_t>(w.p[0].avatar_unit) << 32) |
                                   static_cast<std::uint64_t>(w.p[0].avatar_entity);
            es.squad[0].world_pos_valid = true;
            std::memcpy(es.squad[0].world_pos, w.p[0].pos, sizeof(w.p[0].pos));

            icefeather::EquipmentReader::DroppedGearScanOptions opts{};
            opts.own_empty              = true;
            opts.show_all_own_gear      = true;
            opts.max_distance_m         = 60.0f;
            opts.minimap_max_distance_m = 50.0f;

            // 全生命周期泄漏审计：先清空缓存 -> 冷启动 + 掉落扫描 -> ResetCache 必须 Alloc == Free
            icefeather::EquipmentReader::ResetCache();
            std::uint64_t life_allocs = 0u, life_frees = 0u;
            std::uint64_t steady_allocs = 0u, steady_frees = 0u;
            bool steady_emit_ok = true;
            {
                ScopedHeapAudit life_audit{};
                // 第 1 轮（持有）+ 第 2 轮（落地）：预热持久化 scratch 缓冲
                icefeather::EquipmentReader::UpdateGearOwnershipHistory(es);
                (void)icefeather::EquipmentReader::ScanDroppedGear(es, opts);
                mockw::Put<std::uint32_t>(rows + 0x04u, 0xFFFFFFFFu);
                icefeather::EquipmentReader::UpdateGearOwnershipHistory(es);
                (void)icefeather::EquipmentReader::ScanDroppedGear(es, opts);

                const std::uint64_t before_a = life_audit.Allocs();
                const std::uint64_t before_f = life_audit.Frees();
                for (int r = 0; r < 50; ++r) {
                    icefeather::EquipmentReader::UpdateGearOwnershipHistory(es);
                    const std::int32_t n = icefeather::EquipmentReader::ScanDroppedGear(es, opts);
                    if (n != 1 || es.empty_weapons[0].item_hash != kHashApex) {
                        steady_emit_ok = false;
                        break;
                    }
                }
                steady_allocs = life_audit.Allocs() - before_a;
                steady_frees  = life_audit.Frees() - before_f;

                icefeather::EquipmentReader::ResetCache();
                life_allocs = life_audit.Allocs();
                life_frees  = life_audit.Frees();
            }

            IF_CHECK(steady_emit_ok && steady_allocs == 0u && steady_frees == 0u,
                     "K2-b UpdateGearOwnershipHistory + ScanDroppedGear 50 轮稳态必须 0 堆分配 "
                     "(ok=%d steady_allocs=%llu steady_frees=%llu)",
                     steady_emit_ok ? 1 : 0,
                     static_cast<unsigned long long>(steady_allocs),
                     static_cast<unsigned long long>(steady_frees));
            IF_CHECK(life_allocs == life_frees,
                     "K2-b EquipmentReader 全周期 ResetCache 后必须 0 堆泄漏 (allocs=%llu frees=%llu)",
                     static_cast<unsigned long long>(life_allocs),
                     static_cast<unsigned long long>(life_frees));

            j.Restore();
        }
    }
#endif

    pipe.ResetAll();
    std::printf("  用例 K 性能优化专项回归套件执行完毕！\n");
}

// ----------------------------------------------------------------------------
// 用例 L：Build b26568081 原生图集映射 + LobbyRoster+0x8C 等级 + 双 DL AOB +
//        StingrayIconLoader 合成容器离线全栈回归套件 (Wave C1-Readers)
// ----------------------------------------------------------------------------
void CaseL_NativeIconsLevelAndStingraySuite(
    AllPipeline& pipe,
    mockw::MockGame& g,
    const mockw::ExpectedWorld& w) {
    std::printf("\n[用例 L] 原生图集/目录映射 + LobbyRoster+0x8C 等级 + 双 DL AOB + Stingray 合成容器全栈测试\n");
    g_stage.store("L-原生图标与等级");
    pipe.ResetAll();
    icefeather::ResetNativeIconDlCache();

    // =========================================================================
    // L1: Build b26568081 全量原生图集 (squad2048 Zone A) 与目录映射校验
    // =========================================================================
    {
        using namespace icefeather::textures;
        using namespace icefeather::textures::complete_catalog;

        // 1) G/SH-39 盾雷 (0x1B9AC59697006337) 必须修正为 82u (绝不是 126u)，且命中 squad2048 投掷物表
        constexpr std::uint64_t kHashShieldGrenade = 0x1B9AC59697006337ULL;
        const std::int32_t shield_idx = LookupExactIconIndex(kHashShieldGrenade);
        const auto* shield_eq = FindEquipmentIconByHash(kHashShieldGrenade);
        const auto* shield_2048 = LookupSquad2048ThrowableBox(kHashShieldGrenade, 0ULL);
        IF_CHECK(shield_idx == 82 && shield_idx != 126 &&
                     shield_eq == &kEquipmentIcons[82u] &&
                     shield_eq != &kEquipmentIcons[126u] &&
                     shield_2048 != nullptr && shield_2048->w > 0u && shield_2048->h > 0u,
                 "L1 G/SH-39 盾雷必须为 82u (非 126u) 且命中 squad2048 投掷物表 (idx=%d box=%p)",
                 shield_idx, static_cast<const void*>(shield_2048));

        // 2) 全部 24 款实装投掷物 100% 命中 LookupSquad2048ThrowableBox
        constexpr std::uint64_t kAll24Throwables[24] = {
            0x6B11FC757618C57EULL, // G-12 高爆弹
            0x4CE9EAB785A79B7BULL, // G-6 破片弹
            0x7686544F539BB9B7ULL, // G-16 冲击弹
            0x5DE8FD02A05B4B0AULL, // G-3 烟雾弹
            0x04653AB33F3FFB44ULL, // G-10 燃烧弹
            0x0080869506299773ULL, // G-23 眩晕弹
            0xC5C05FCB5747C799ULL, // G-123 铝热弹
            0xEB725C39FC38B87CULL, // G-13 燃烧冲击弹
            0xF7B35A9C5AE340B6ULL, // K-2 飞刀
            0x0416984F4922757BULL, // G-4 毒气榴弹
            0x2D398D1EC35E0838ULL, // G-50 寻踪者
            0x14368DC8784220B0ULL, // TED-63 炸药
            0x03F31CAF3A7D8F4EULL, // G-142 烟花术
            0x3FA94F58F596BC0BULL, // G-109 海胆
            0xDB922A7AFC42894BULL, // G-31 电弧
            0x075B19B068FB1045ULL, // G-7 菠萝
            0x1B9AC59697006337ULL, // G/SH-39 盾雷
            0xA20683199DFC19E8ULL, // TM-1 诱饵地雷
            0xDAB81B0D80B511C7ULL, // G-89 烟幕
            0x2968DEBA6D6C2F09ULL, // G-11 铁蒺藜
            0x5C14F27759DD3BE0ULL, // G-8 焚身
            0x46333FC9E3D4BD34ULL, // G-48 千兆级榴弹
            0x8E325C933E55BF62ULL, // G-60 反坦克追踪者
            0xEE4C107B941AB7F4ULL, // G/40-K 热熔地雷
        };
        int throw_hits = 0;
        for (std::uint64_t th : kAll24Throwables) {
            const auto* box = LookupSquad2048ThrowableBox(th, 0ULL);
            if (box != nullptr && box->w > 0u && box->h > 0u &&
                box->x >= kSquad2048ZoneA.x &&
                static_cast<std::uint32_t>(box->x) + box->w <= static_cast<std::uint32_t>(kSquad2048ZoneA.x) + kSquad2048ZoneA.w &&
                box->y >= kSquad2048ZoneA.y &&
                static_cast<std::uint32_t>(box->y) + box->h <= static_cast<std::uint32_t>(kSquad2048ZoneA.y) + kSquad2048ZoneA.h) {
                ++throw_hits;
            }
        }
        // 验证 icon_hash 回退查表（如仅知纹理哈希 0x08BA88203B509433 G-123 铝热弹）
        const auto* thermite_by_icon = LookupSquad2048ThrowableBox(0ULL, 0x08BA88203B509433ULL);
        IF_CHECK(throw_hits == 24 && thermite_by_icon != nullptr &&
                     kSquad2048IconBoxes[1].w > 0u && kSquad2048IconBoxes[2].w > 0u,
                 "L1 全部 24 款实装投掷物均须命中 squad2048 Zone A (hits=%d/24, icon_fb=%p)",
                 throw_hits, static_cast<const void*>(thermite_by_icon));

        // 3) AMW-20 尖峰 / AMW-20 尖峰弹药包 / SH-20 医疗背包 + 全部 11 把纠偏真图武器命中 LookupSquad2048GearBox
        constexpr std::uint64_t kGearMustHit[15] = {
            0xB814EECE17533BC4ULL, // AMW-20 尖峰
            0x0949EEB3DC920324ULL, // AMW-20 尖峰弹药包
            0x0A55E504092B981DULL, // SH-20 医疗背包
            0x73D84EAAE8C75342ULL, // LAS-44 新星
            0x1ABBFF60D26BA391ULL, // R/40-K 高能精确射手步枪
            0x41F2DEF484634B59ULL, // R-40 视界者
            0xF0338468DCDB6A6CULL, // R-72 审查官
            0xB80951732A5F58F4ULL, // AR-23L 解放者传承
            0x4FB0F8C02F55C82BULL, // FLAM-66 火炬手
            0x027DEC442CC26A90ULL, // P-44 迷雾
            0xD6B1FB05B9109353ULL, // P-11 治疗剂手枪
            0xDBB6C961C59FADC1ULL, // P/40-K 爆弹手枪
            0x7E1F76163C667E4BULL, // CQC-72 堑壕工具 (副)
            0xE85E623F93F96FB3ULL, // CQC-72 堑壕工具 (支)
            0x372481E910C05A76ULL, // 战术摄像机
        };
        int gear_hits = 0;
        for (std::uint64_t gh : kGearMustHit) {
            const auto* box = LookupSquad2048GearBox(gh, 0ULL);
            if (box != nullptr && box->w > 0u && box->h > 0u) {
                ++gear_hits;
            }
        }
        const auto* apex_pack_by_icon = LookupSquad2048GearBox(0ULL, 0xEC80287D007D6277ULL);
        const auto* medic_pack_by_icon = LookupSquad2048GearBox(0ULL, 0xA3AEE1061BCE3251ULL);
        IF_CHECK(gear_hits == 15 && apex_pack_by_icon != nullptr && medic_pack_by_icon != nullptr,
                 "L1 尖峰/尖峰弹药包/医疗背包与全部 11 把真图武器必须命中 LookupSquad2048GearBox (hits=%d/15)",
                 gear_hits);

        // 4) 历史不变量保持: C4 0x9B75217D8312DD67 保持 120u，0..193 全索引边界无破坏，新增 9 项漏录已就位
        IF_CHECK(LookupExactIconIndex(0x9B75217D8312DD67ULL) == 120 &&
                     FindEquipmentIconByHash(0x9B75217D8312DD67ULL) == &kEquipmentIcons[120u] &&
                     LookupExactIconIndex(0x1B00BCA55E364292ULL) == 104 &&
                     LookupExactIconIndex(0x26BDDF070C31B275ULL) == 100 &&
                     LookupExactIconIndex(0x35B5AF8B1E859540ULL) == 102 &&
                     LookupExactIconIndex(0x35F50DEC0EC647C6ULL) == 119 &&
                     LookupExactIconIndex(0x444880F62CA7EAE8ULL) == 14 &&
                     LookupExactIconIndex(0xBDE1F2534280300DULL) == 54 &&
                     LookupExactIconIndex(0xDFC8B9519169B67AULL) == 113 &&
                     LookupExactIconIndex(0xE88A5AA58ABB9D81ULL) == 113 &&
                     LookupExactIconIndex(0xFC13460592CA79AAULL) == 128,
                 "L1 旧 C4=120u 与新增 9 项漏录目录映射不变量校验失败");
    }

    // =========================================================================
    // L2: LobbyRoster +0x8C 玩家游戏等级读取 + 30 帧缓存零闪烁 + CopySquadCoreFields 保留
    // =========================================================================
#if IF_TEST_HAS_SQUAD
    {
        icefeather::SetMockGameDllBaseForTesting(g.base(), true);
        icefeather::SquadReader::SetMockExeBaseForTesting(g.exe_base());
        icefeather::SquadReader::ResetTransientCache();

        mockw::Journal j;
        const std::uintptr_t lr = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_LobbyRoster);
        const std::uintptr_t pm = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_PlayerManager);
        constexpr std::uint32_t kLevelOff = 0x8Cu;
        constexpr std::uint32_t kTestLevels[4] = {150u, 0u, 301u, 42u};
        constexpr std::int32_t  kExpectLevels[4] = {150, 0, 0, 42};

        std::uintptr_t lre_addrs[4]{};
        for (std::uint32_t i = 0u; i < 4u; ++i) {
            lre_addrs[i] = lr + ((i + 2u) % 8u) * mockw::off::kLR_Stride;
            j.Write32(lre_addrs[i] + kLevelOff, kTestLevels[i]);
        }

        // 1) 首帧读取验证 [1..300] 接收、0 与 301 拒绝归 0
        icefeather::WorldHudFrameSnapshot snap{};
        const bool ok_snap1 = icefeather::SquadReader::ReadSquadSnapshot(snap, false);
        bool lv_match = ok_snap1 && snap.squad_count == 4;
        for (std::uint32_t i = 0u; i < 4u; ++i) {
            const auto slot = w.p[i].slot;
            if (!snap.squad[slot].valid || snap.squad[slot].level != kExpectLevels[i]) {
                lv_match = false;
            }
        }
        IF_CHECK(lv_match,
                 "L2 LobbyRoster+0x8C 首帧等级读取异常: s0=%d s1=%d s2=%d s3=%d (期望 150,0,0,42)",
                 snap.squad[w.p[0].slot].level, snap.squad[w.p[1].slot].level,
                 snap.squad[w.p[2].slot].level, snap.squad[w.p[3].slot].level);

        // 2) 30 帧名字缓存命中期间：即使暂时破坏 +0x8C，连续 28 帧不得归零闪烁
        j.Write32(lre_addrs[0] + kLevelOff, 0u);
        bool cache_no_flicker = true;
        for (int f = 0; f < 28; ++f) {
            icefeather::SquadMemberSnapshot tmp[icefeather::kMaxSquadMembers]{};
            const std::int32_t n = icefeather::SquadReader::ReadSquadMembers(tmp, false);
            if (n != 4 || tmp[w.p[0].slot].level != 150 || tmp[w.p[3].slot].level != 42) {
                cache_no_flicker = false;
                break;
            }
        }
        IF_CHECK(cache_no_flicker,
                 "L2 30 帧名字缓存命中期间绝不可清空 level (0 闪烁不变量)");

        // 3) 跨过第 30 帧缓存周期后，新等级 151 必须正确刷新
        j.Write32(lre_addrs[0] + kLevelOff, 151u);
        icefeather::WorldHudFrameSnapshot snap_refresh{};
        for (int f = 0; f < 4; ++f) {
            (void)icefeather::SquadReader::ReadSquadSnapshot(snap_refresh, false);
        }
        IF_CHECK(snap_refresh.squad_count == 4 && snap_refresh.squad[w.p[0].slot].level == 151,
                 "L2 超过 30 帧缓存期后应刷新为新等级 151 (实际=%d)",
                 snap_refresh.squad[w.p[0].slot].level);

        // 4) 同世界单帧 0 人瞬态宽限触发 CopySquadCoreFields：验证 level=151 与 throwable_icon_hash 均完整保留
        j.Write32(pm + mockw::off::kPM_Count, 0u);
        icefeather::WorldHudFrameSnapshot snap_grace = snap_refresh;
        const bool ok_grace = icefeather::SquadReader::ReadSquadSnapshot(snap_grace, /*preserve_equipment_fields=*/true);
        IF_CHECK(ok_grace && snap_grace.squad_count == 4 &&
                     snap_grace.squad[w.p[0].slot].level == 151 &&
                     snap_grace.squad[w.p[3].slot].level == 42,
                 "L2 CopySquadCoreFields 瞬态宽限必须保留 level (ok=%d cnt=%d lv0=%d lv3=%d)",
                 ok_grace ? 1 : 0, snap_grace.squad_count,
                 snap_grace.squad[w.p[0].slot].level, snap_grace.squad[w.p[3].slot].level);

        j.Restore();
        icefeather::SquadReader::ResetTransientCache();

        // 5) 首帧昵称可读但 level==0 时不被 30 帧缓存锁死：次帧 +0x8C 更新为 88 必须立刻生效
        {
            mockw::Journal j2;
            j2.Write32(lre_addrs[1] + kLevelOff, 0u);

            icefeather::SquadMemberSnapshot lv_sq[icefeather::kMaxSquadMembers]{};
            const std::int32_t n1 = icefeather::SquadReader::ReadSquadMembers(lv_sq, false);
            const auto slot1 = w.p[1].slot;
            const bool f1_ok =
                (n1 == 4) && lv_sq[slot1].valid &&
                (lv_sq[slot1].name_utf8[0] != '\0') &&
                (lv_sq[slot1].level == 0);

            j2.Write32(lre_addrs[1] + kLevelOff, 88u);
            const std::int32_t n2 = icefeather::SquadReader::ReadSquadMembers(lv_sq, false);
            IF_CHECK(f1_ok && n2 == 4 && lv_sq[slot1].level == 88,
                     "L2 首帧 level=0 次帧必须立刻刷新为 88 而不被 30 帧缓存锁死 "
                     "(f1_ok=%d n2=%d lv=%d)",
                     f1_ok ? 1 : 0, n2, lv_sq[slot1].level);

            j2.Restore();
            icefeather::SquadReader::ResetTransientCache();
        }

        // 6) preserve_equipment_fields==true 换人绝不串用前任队友旧装备/icon_hash（含 EquipmentReader 瞬态失败兜底）
        {
            mockw::Journal j3;
            const std::uintptr_t lu = mockw::Get<std::uint64_t>(g.base() + mockw::kRva_LocalUser);
            const auto slot_keep = w.p[0].slot;
            const auto slot_swap = w.p[1].slot;

            icefeather::WorldHudFrameSnapshot snap_swap{};
            const bool ok_init = icefeather::SquadReader::ReadSquadSnapshot(snap_swap, false);
#if IF_TEST_HAS_EQUIP
            icefeather::EquipmentReader::ResetCache();
            (void)icefeather::EquipmentReader::ReadMemberEquipment(snap_swap.squad[slot_swap]);
#endif
            const std::uint64_t prev_unit_a = snap_swap.squad[slot_swap].unit_ref;
            // 在未变成员槽与待换人槽植入可辨识装备与原生 icon_hash
            snap_swap.squad[slot_keep].primary.valid       = true;
            snap_swap.squad[slot_keep].primary.item_hash   = 0x11C27D3BABB38956ULL;
            snap_swap.squad[slot_keep].primary.icon_hash   = 0xAAAABBBBCCCCDDDDULL;
            snap_swap.squad[slot_swap].primary.valid       = true;
            snap_swap.squad[slot_swap].primary.item_hash   = 0xB814EECE17533BC4ULL;
            snap_swap.squad[slot_swap].primary.icon_hash   = 0xFFF4149072208103ULL;
            snap_swap.squad[slot_swap].backpack.valid      = true;
            snap_swap.squad[slot_swap].backpack.item_hash  = 0x0949EEB3DC920324ULL;
            snap_swap.squad[slot_swap].backpack.icon_hash  = 0xEC80287D007D6277ULL;
            snap_swap.squad[slot_swap].stratagems[0].valid = true;
            snap_swap.squad[slot_swap].stratagems[0].stratagem_hash = 0x123456789ABCDEF0ULL;

            // 同槽 slot_swap 换入成员 B (w.p[2] 的 peer_id 与 avatar_netid -> 不同 peer/unit_ref)
            j3.Write32(pm + mockw::off::kPM_Count, 2u);
            j3.Write64(pm + mockw::off::kPM_Peers + 1u * mockw::off::kPM_PeerStride, w.p[2].peer);
            j3.Write32(pm + mockw::off::kPM_AvatarId + 1u * mockw::off::kPM_AvatarStride, w.p[2].avatar_netid);
            const std::uint32_t lu_row_p2 = w.count - 1u - 2u;
            j3.Write32(lu + mockw::off::kLU_SlotRows + lu_row_p2 * 0x20u + 0x14u,
                       static_cast<std::uint32_t>(slot_swap));

            const std::int32_t n_swap =
                icefeather::SquadReader::ReadSquadMembers(snap_swap.squad, /*preserve_equipment_fields=*/true);
            const bool keep_intact =
                snap_swap.squad[slot_keep].primary.valid &&
                snap_swap.squad[slot_keep].primary.item_hash == 0x11C27D3BABB38956ULL &&
                snap_swap.squad[slot_keep].primary.icon_hash == 0xAAAABBBBCCCCDDDDULL;
            const bool swap_cleared_by_squad =
                snap_swap.squad[slot_swap].valid &&
                snap_swap.squad[slot_swap].peer_id == w.p[2].peer &&
                snap_swap.squad[slot_swap].unit_ref != prev_unit_a &&
                !snap_swap.squad[slot_swap].primary.valid &&
                snap_swap.squad[slot_swap].primary.item_hash == 0ULL &&
                snap_swap.squad[slot_swap].primary.icon_hash == 0ULL &&
                !snap_swap.squad[slot_swap].backpack.valid &&
                snap_swap.squad[slot_swap].backpack.item_hash == 0ULL &&
                snap_swap.squad[slot_swap].backpack.icon_hash == 0ULL &&
                !snap_swap.squad[slot_swap].stratagems[0].valid;

            bool equip_fail_clean = true;
#if IF_TEST_HAS_EQUIP
            // 制造 EquipmentReader 瞬态读失败：确认 B 绝不回退或残留 A 的武器/背包/icon_hash
            j3.Write64(g.base() + mockw::kRva_Inventory, 0ULL);
            const bool eq_ok = icefeather::EquipmentReader::ReadMemberEquipment(snap_swap.squad[slot_swap]);
            equip_fail_clean =
                !eq_ok &&
                !snap_swap.squad[slot_swap].primary.valid &&
                snap_swap.squad[slot_swap].primary.item_hash == 0ULL &&
                snap_swap.squad[slot_swap].primary.icon_hash == 0ULL &&
                !snap_swap.squad[slot_swap].backpack.valid &&
                snap_swap.squad[slot_swap].backpack.item_hash == 0ULL &&
                snap_swap.squad[slot_swap].backpack.icon_hash == 0ULL;
            icefeather::EquipmentReader::ResetCache();
#endif

            IF_CHECK(ok_init && n_swap == 2 && keep_intact && swap_cleared_by_squad && equip_fail_clean,
                     "L2 preserve_equipment_fields==true 同槽换人必须清零前任装备与 icon_hash "
                     "(init=%d n=%d keep=%d clr=%d eq_clean=%d)",
                     ok_init ? 1 : 0, n_swap, keep_intact ? 1 : 0,
                     swap_cleared_by_squad ? 1 : 0, equip_fail_clean ? 1 : 0);

            j3.Restore();
            icefeather::SquadReader::ResetTransientCache();
        }
    }
#endif

    // =========================================================================
    // L3: 双 DL 静态表只读查找优先顺序 + 唯一 AOB 单命中/双命中自解码与回退测试
    // =========================================================================
    {
        icefeather::ResetNativeIconDlCache();

        // 3A) 伪造内存 entity_root + EncyclopediaEntry & Spottable 16B 开放寻址双表
        constexpr std::uint32_t kBuckets = 32u;
        constexpr std::uintptr_t kArrayOff = static_cast<std::uintptr_t>(kBuckets) * 16u;
        constexpr std::uintptr_t kEncStride = 0x38u;
        constexpr std::uintptr_t kSpotStride = 0x48u;

        std::vector<std::uint8_t> fake_root(0x400u, 0u);
        std::vector<std::uint8_t> enc_tbl(kArrayOff + 16u * kEncStride, 0u);
        std::vector<std::uint8_t> spot_tbl(kArrayOff + 16u * kSpotStride, 0u);

        const std::uintptr_t root_addr = reinterpret_cast<std::uintptr_t>(fake_root.data());
        const std::uintptr_t enc_addr  = reinterpret_cast<std::uintptr_t>(enc_tbl.data());
        const std::uintptr_t spot_addr = reinterpret_cast<std::uintptr_t>(spot_tbl.data());

        mockw::Put<std::uint64_t>(root_addr + 0x100u, static_cast<std::uint64_t>(enc_addr));
        mockw::Put<std::uint64_t>(root_addr + 0x108u, static_cast<std::uint64_t>(spot_addr));

        auto insert_dl = [](std::vector<std::uint8_t>& tbl,
                            std::uint32_t bcnt,
                            std::uintptr_t stride,
                            std::uintptr_t icon_off,
                            std::uint64_t key_hash,
                            std::uint32_t rec_idx,
                            std::uint64_t icon_hash) {
            const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(tbl.data());
            std::uint32_t slot = static_cast<std::uint32_t>(key_hash % bcnt);
            while (mockw::Get<std::uint64_t>(base + static_cast<std::size_t>(slot) * 16u) != 0ULL) {
                slot = (slot + 1u) % bcnt;
            }
            mockw::Put<std::uint64_t>(base + static_cast<std::size_t>(slot) * 16u, key_hash);
            mockw::Put<std::uint32_t>(base + static_cast<std::size_t>(slot) * 16u + 8u, rec_idx);
            const std::uintptr_t rec = base + static_cast<std::uintptr_t>(bcnt) * 16u + rec_idx * stride;
            mockw::Put<std::uint64_t>(rec + icon_off, icon_hash);
        };

        constexpr std::uint64_t kHashApexPack      = 0x0949EEB3DC920324ULL;
        constexpr std::uint64_t kHashApexPackIcon  = 0xEC80287D007D6277ULL;
        constexpr std::uint64_t kHashPlaceholderBp = 0x123456789ABCDEF0ULL;
        constexpr std::uint64_t kHashApexRifle     = 0xB814EECE17533BC4ULL;
        constexpr std::uint64_t kHashApexRifleEnc  = 0xFFF4149072208103ULL;
        constexpr std::uint64_t kHashApexRifleSpot = 0x55055C3FC1AC3EECULL;
        constexpr std::uint64_t kHashSpotOnlyWpn   = 0x73D84EAAE8C75342ULL;
        constexpr std::uint64_t kHashSpotOnlyIcon  = 0x861192B2399B9F57ULL;
        // 故意与 kHashApexRifle 同桶 (差 32) 验证线性探测碰撞处理
        constexpr std::uint64_t kHashCollideWpn    = kHashApexRifle + 32ULL;
        constexpr std::uint64_t kHashCollideIcon   = 0x1122334455667788ULL;

        insert_dl(enc_tbl,  kBuckets, kEncStride,  0x30u, kHashApexPack,      0u, icefeather::kGenericBackpackIconPlaceholderHash);
        insert_dl(spot_tbl, kBuckets, kSpotStride, 0x38u, kHashApexPack,      0u, kHashApexPackIcon);
        insert_dl(enc_tbl,  kBuckets, kEncStride,  0x30u, kHashPlaceholderBp, 1u, icefeather::kGenericBackpackIconPlaceholderHash);
        insert_dl(enc_tbl,  kBuckets, kEncStride,  0x30u, kHashApexRifle,     2u, kHashApexRifleEnc);
        insert_dl(spot_tbl, kBuckets, kSpotStride, 0x38u, kHashApexRifle,     1u, kHashApexRifleSpot);
        insert_dl(spot_tbl, kBuckets, kSpotStride, 0x38u, kHashSpotOnlyWpn,   2u, kHashSpotOnlyIcon);
        insert_dl(enc_tbl,  kBuckets, kEncStride,  0x30u, kHashCollideWpn,    3u, kHashCollideIcon);

        icefeather::NativeIconDlSpecs fake_specs{};
        fake_specs.entity_root_rva = 0x02CE41B8u;
        fake_specs.encyclopedia    = {0x100u, kBuckets, kArrayOff, kEncStride,  0x30u, true};
        fake_specs.spottable       = {0x108u, kBuckets, kArrayOff, kSpotStride, 0x38u, true};

        std::uint64_t r_bp_apex = 0ULL, r_bp_ph = 0ULL, r_wpn_apex = 0ULL, r_wpn_spot = 0ULL, r_wpn_col = 0ULL;
        std::uint64_t dl_allocs = 0u;
        {
            ScopedHeapAudit audit{};
            r_bp_apex  = icefeather::ResolveBackpackNativeIcon(root_addr, kHashApexPack, fake_specs);
            r_bp_ph    = icefeather::ResolveBackpackNativeIcon(root_addr, kHashPlaceholderBp, fake_specs);
            r_wpn_apex = icefeather::ResolveWeaponOrThrowableNativeIcon(root_addr, kHashApexRifle, fake_specs);
            r_wpn_spot = icefeather::ResolveWeaponOrThrowableNativeIcon(root_addr, kHashSpotOnlyWpn, fake_specs);
            r_wpn_col  = icefeather::ResolveWeaponOrThrowableNativeIcon(root_addr, kHashCollideWpn, fake_specs);
            // 二次命中 256 槽定长 POD 缓存
            const std::uint64_t r_bp_cached = icefeather::ResolveBackpackNativeIcon(root_addr, kHashApexPack, fake_specs);
            IF_CHECK(r_bp_cached == kHashApexPackIcon, "L3-a 缓存二次命中必须返回 0x%llX",
                     static_cast<unsigned long long>(kHashApexPackIcon));
            dl_allocs = audit.Allocs();
        }
        IF_CHECK(r_bp_apex == kHashApexPackIcon &&
                     r_bp_ph == 0ULL &&
                     r_wpn_apex == kHashApexRifleEnc &&
                     r_wpn_spot == kHashSpotOnlyIcon &&
                     r_wpn_col == kHashCollideIcon &&
                     dl_allocs == 0u,
                 "L3-a 双 DL 表优先序/碰撞探测/零堆分配失败: bp=0x%llX ph=0x%llX wpn=0x%llX spot=0x%llX col=0x%llX allocs=%llu",
                 static_cast<unsigned long long>(r_bp_apex),
                 static_cast<unsigned long long>(r_bp_ph),
                 static_cast<unsigned long long>(r_wpn_apex),
                 static_cast<unsigned long long>(r_wpn_spot),
                 static_cast<unsigned long long>(r_wpn_col),
                 static_cast<unsigned long long>(dl_allocs));

        // 3B) 构造合法 PE32+ 伪代码页：验证单命中唯一 AOB 自解码 (imul + MSVC lea) 与双命中歧义安全回退
        constexpr std::size_t kPeSize = 0x8000u;
        void* pe_mem = ::VirtualAlloc(nullptr, kPeSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        IF_CHECK(pe_mem != nullptr, "L3-b VirtualAlloc 伪 PE 映像失败");
        if (pe_mem != nullptr) {
            std::memset(pe_mem, 0, kPeSize);
            const std::uintptr_t pe_base = reinterpret_cast<std::uintptr_t>(pe_mem);
            auto* pe_bytes = static_cast<std::uint8_t*>(pe_mem);

            // DOS + PE32+ 头 (2 节: .text @ 0x1000..0x5000 EXEC, .data @ 0x5000..0x7000 WRITE)
            mockw::Put<std::uint16_t>(pe_base + 0x00u, 0x5A4Du);
            mockw::Put<std::int32_t>(pe_base + 0x3Cu, 0x80);
            mockw::Put<std::uint32_t>(pe_base + 0x80u, 0x00004550u);
            mockw::Put<std::uint16_t>(pe_base + 0x84u, 0x8664u);
            mockw::Put<std::uint16_t>(pe_base + 0x86u, 2u);
            mockw::Put<std::uint16_t>(pe_base + 0x94u, 0xF0u);
            mockw::Put<std::uint16_t>(pe_base + 0x98u, 0x020Bu);
            mockw::Put<std::uint32_t>(pe_base + 0x98u + 0x04u, 0x4000u); // SizeOfCode
            mockw::Put<std::uint32_t>(pe_base + 0x98u + 0x14u, 0x1000u); // BaseOfCode
            mockw::Put<std::uint32_t>(pe_base + 0x98u + 0x38u, static_cast<std::uint32_t>(kPeSize));
            mockw::Put<std::uint32_t>(pe_base + 0x98u + 0x3Cu, 0x400u);  // SizeOfHeaders

            const std::uintptr_t sec0 = pe_base + 0x80u + 0x18u + 0xF0u;
            std::memcpy(reinterpret_cast<void*>(sec0), ".text\0\0\0", 8);
            mockw::Put<std::uint32_t>(sec0 + 0x08u, 0x4000u);
            mockw::Put<std::uint32_t>(sec0 + 0x0Cu, 0x1000u);
            mockw::Put<std::uint32_t>(sec0 + 0x10u, 0x4000u);
            mockw::Put<std::uint32_t>(sec0 + 0x24u, 0x60000020u); // CODE|EXEC|READ

            const std::uintptr_t sec1 = sec0 + 40u;
            std::memcpy(reinterpret_cast<void*>(sec1), ".data\0\0\0", 8);
            mockw::Put<std::uint32_t>(sec1 + 0x08u, 0x2000u);
            mockw::Put<std::uint32_t>(sec1 + 0x0Cu, 0x5000u);
            mockw::Put<std::uint32_t>(sec1 + 0x10u, 0x2000u);
            mockw::Put<std::uint32_t>(sec1 + 0x24u, 0xC0000040u); // DATA|READ|WRITE

            constexpr std::uintptr_t kSynthRootRva = 0x5100u;
            constexpr std::size_t    kFnEncycRva   = 0x1200u;
            constexpr std::size_t    kFnSpotRva    = 0x1400u;

            // 合成 Encyclopedia 被调函数 (imul 路径: dl_off=0x112233, buckets=0x300, array=0x3000, stride=0x40)
            {
                std::uint8_t* fn = pe_bytes + kFnEncycRva;
                fn[0x05] = 0x48u; fn[0x06] = 0x8Bu; fn[0x07] = 0x05u;
                mockw::Put<std::int32_t>(pe_base + kFnEncycRva + 0x08u,
                    static_cast<std::int32_t>(kSynthRootRva - (kFnEncycRva + 0x05u + 7u)));
                fn[0x0F] = 0x4Cu; fn[0x10] = 0x8Bu; fn[0x11] = 0x90u;
                mockw::Put<std::uint32_t>(pe_base + kFnEncycRva + 0x12u, 0x00112233u);
                fn[0x20] = 0x69u; fn[0x21] = 0xC2u;
                mockw::Put<std::uint32_t>(pe_base + kFnEncycRva + 0x22u, 0x00000300u);
                fn[0x50] = 0x3Du;
                mockw::Put<std::uint32_t>(pe_base + kFnEncycRva + 0x51u, 0x000002FFu);
                fn[0x78] = 0x8Bu; fn[0x79] = 0x48u; fn[0x7A] = 0x08u; // mov ecx, [rax+8]
                fn[0x7B] = 0x48u; fn[0x7C] = 0x6Bu; fn[0x7D] = 0xC1u; fn[0x7E] = 0x40u; // imul rax, rcx, 0x40
                fn[0x7F] = 0x48u; fn[0x80] = 0x05u;
                mockw::Put<std::uint32_t>(pe_base + kFnEncycRva + 0x81u, 0x00003000u);  // add rax, 0x3000
                fn[0x85] = 0x49u; fn[0x86] = 0x03u; fn[0x87] = 0xC2u; // add rax, r10
                fn[0x88] = 0xC3u;                                     // ret
            }

            // 合成 Spottable 被调函数 (MSVC lea 强度削减路径: dl_off=0x445566, buckets=0x400, array=0x4000, stride=0x48)
            {
                std::uint8_t* fn = pe_bytes + kFnSpotRva;
                fn[0x05] = 0x48u; fn[0x06] = 0x8Bu; fn[0x07] = 0x05u;
                mockw::Put<std::int32_t>(pe_base + kFnSpotRva + 0x08u,
                    static_cast<std::int32_t>(kSynthRootRva - (kFnSpotRva + 0x05u + 7u)));
                fn[0x0F] = 0x4Cu; fn[0x10] = 0x8Bu; fn[0x11] = 0x90u;
                mockw::Put<std::uint32_t>(pe_base + kFnSpotRva + 0x12u, 0x00445566u);
                fn[0x20] = 0x69u; fn[0x21] = 0xC2u;
                mockw::Put<std::uint32_t>(pe_base + kFnSpotRva + 0x22u, 0x00000400u);
                fn[0x50] = 0x3Du;
                mockw::Put<std::uint32_t>(pe_base + kFnSpotRva + 0x51u, 0x000003FFu);
                fn[0x78] = 0x8Bu; fn[0x79] = 0x48u; fn[0x7A] = 0x08u; // mov ecx, [rax+8]
                // lea rax, [rcx+0x100]; lea rax, [rcx+rax*8]; lea rax, [r10+rax*8]; ret -> r10 + 0x48*rcx + 0x4000
                fn[0x7B] = 0x48u; fn[0x7C] = 0x8Du; fn[0x7D] = 0x81u;
                mockw::Put<std::uint32_t>(pe_base + kFnSpotRva + 0x7Eu, 0x00000100u);
                fn[0x82] = 0x48u; fn[0x83] = 0x8Du; fn[0x84] = 0x04u; fn[0x85] = 0xC1u;
                fn[0x86] = 0x49u; fn[0x87] = 0x8Du; fn[0x88] = 0x04u; fn[0x89] = 0xC2u;
                fn[0x8A] = 0xC3u;
            }

            // 写入单命中主 AOB 调用点 @ RVA 0x2000
            auto write_unified_site = [&](std::size_t site_rva) {
                std::uint8_t* s = pe_bytes + site_rva;
                const std::uint8_t pat[29] = {
                    0x49, 0x8B, 0x0C, 0x24, 0xE8, 0x00, 0x00, 0x00, 0x00,
                    0x48, 0x85, 0xC0, 0x74, 0x10,
                    0x48, 0x83, 0x78, 0x38, 0x00, 0x74, 0x09,
                    0x44, 0x8B, 0x48, 0x40,
                    0x48, 0x8B, 0x50, 0x38,
                };
                std::memcpy(s, pat, sizeof(pat));
                mockw::Put<std::int32_t>(pe_base + site_rva + 0x05u,
                    static_cast<std::int32_t>(kFnSpotRva - (site_rva + 0x04u + 5u)));
                // +0x30: Encyclopedia 调用
                s[0x30] = 0x49u; s[0x31] = 0x8Bu; s[0x32] = 0x0Cu; s[0x33] = 0x24u; s[0x34] = 0xE8u;
                mockw::Put<std::int32_t>(pe_base + site_rva + 0x35u,
                    static_cast<std::int32_t>(kFnEncycRva - (site_rva + 0x34u + 5u)));
                s[0x39] = 0x48u; s[0x3A] = 0x85u; s[0x3B] = 0xC0u; s[0x3C] = 0x74u; s[0x3D] = 0x0Eu;
                s[0x3E] = 0x48u; s[0x3F] = 0x83u; s[0x40] = 0x78u; s[0x41] = 0x30u; s[0x42] = 0x00u;
            };

            write_unified_site(0x2000u);
            const auto single_res = icefeather::ResolveNativeIconDlSpecs(pe_base, kPeSize);
            IF_CHECK(single_res.entity_root_rva == kSynthRootRva &&
                         single_res.encyclopedia.resolved_via_aob &&
                         single_res.encyclopedia.dl_ptr_offset == 0x00112233u &&
                         single_res.encyclopedia.bucket_count == 0x300u &&
                         single_res.encyclopedia.array_offset == 0x3000u &&
                         single_res.encyclopedia.record_stride == 0x40u &&
                         single_res.encyclopedia.icon_field_off == 0x30u &&
                         single_res.spottable.resolved_via_aob &&
                         single_res.spottable.dl_ptr_offset == 0x00445566u &&
                         single_res.spottable.bucket_count == 0x400u &&
                         single_res.spottable.array_offset == 0x4000u &&
                         single_res.spottable.record_stride == 0x48u &&
                         single_res.spottable.icon_field_off == 0x38u,
                     "L3-b 单命中唯一 AOB 自动解码 (imul+MSVC lea) 失败: root=0x%zX enc=(%d,0x%zX,%u,0x%zX) spot=(%d,0x%zX,%u,0x%zX)",
                     single_res.entity_root_rva,
                     single_res.encyclopedia.resolved_via_aob ? 1 : 0, single_res.encyclopedia.dl_ptr_offset,
                     single_res.encyclopedia.bucket_count, single_res.encyclopedia.record_stride,
                     single_res.spottable.resolved_via_aob ? 1 : 0, single_res.spottable.dl_ptr_offset,
                     single_res.spottable.bucket_count, single_res.spottable.record_stride);

            // 复制第二处相同 AOB @ RVA 0x2400 -> 2 命中歧义，必须拒绝并回退 Build b26568081 默认基线！
            write_unified_site(0x2400u);
            const auto dup_res = icefeather::ResolveNativeIconDlSpecs(pe_base, kPeSize);
            const auto def_res = icefeather::MakeDefaultNativeIconDlSpecs();
            IF_CHECK(!dup_res.encyclopedia.resolved_via_aob &&
                         !dup_res.spottable.resolved_via_aob &&
                         dup_res.entity_root_rva == def_res.entity_root_rva &&
                         dup_res.encyclopedia.dl_ptr_offset == def_res.encyclopedia.dl_ptr_offset &&
                         dup_res.spottable.dl_ptr_offset == def_res.spottable.dl_ptr_offset,
                     "L3-b 双命中歧义 AOB 必须安全拒收并回退 b26568081 默认值");

            // 空基址与非法 PE 也必须优雅回退默认常量且不崩溃
            const auto zero_res = icefeather::ResolveNativeIconDlSpecs(0u, 0u);
            IF_CHECK(zero_res.entity_root_rva == def_res.entity_root_rva &&
                         !zero_res.encyclopedia.resolved_via_aob,
                     "L3-b 空基址 AOB 解析必须回退默认值");

            ::VirtualFree(pe_mem, 0, MEM_RELEASE);
        }
        icefeather::ResetNativeIconDlCache();
    }

    // =========================================================================
    // L4: StingrayIconLoader 合成容器离线全栈测试
    //     (DSAR v3.1 + LZ4 + DSAA v1.1 + .patch_10>.patch_2>base + .material 0x3AA8B87E
    //      + BC1/BC3/RGBA8/BC4 + 双通道 min/max + 灰底 24/32 清除 + 恶意越界防崩)
    // =========================================================================
    {
        using icefeather::render::DecodedNativeIconRgba;
        using icefeather::render::StingrayIconLoader;

        // 4A) LZ4 块解压原语与畸形越界输入拒收
        {
            const std::uint8_t rle_src[] = {0x1Cu, 'Z', 0x01u, 0x00u}; // 1 literal 'Z' + match(off=1, len=16) = 17 'Z'
            std::uint8_t rle_dst[17]{};
            bool ok_rle = StingrayIconLoader::Lz4DecompressBlock(rle_src, sizeof(rle_src), rle_dst, sizeof(rle_dst));
            for (std::uint8_t b : rle_dst) ok_rle = ok_rle && (b == 'Z');

            const std::uint8_t bad_off0[]  = {0x10u, 'A', 0x00u, 0x00u};
            const std::uint8_t bad_oob[]   = {0x10u, 'A', 0x09u, 0x00u};
            const std::uint8_t bad_trunc[] = {0x50u, 'A', 'B'};
            IF_CHECK(ok_rle &&
                         !StingrayIconLoader::Lz4DecompressBlock(bad_off0, sizeof(bad_off0), rle_dst, 5u) &&
                         !StingrayIconLoader::Lz4DecompressBlock(bad_oob, sizeof(bad_oob), rle_dst, 5u) &&
                         !StingrayIconLoader::Lz4DecompressBlock(bad_trunc, sizeof(bad_trunc), rle_dst, 5u),
                     "L4-a LZ4 重叠 RLE 解压与畸形越界输入拦截失败");
        }

        // 构造临时合成 data 目录 (%TEMP%\icefeather_stingray_test_<pid>)
        wchar_t temp_root[MAX_PATH]{};
        const DWORD tlen = ::GetTempPathW(MAX_PATH, temp_root);
        std::wstring synth_dir(temp_root, tlen);
        synth_dir += L"icefeather_stingray_test_" + std::to_wstring(::GetCurrentProcessId());
        ::CreateDirectoryW(synth_dir.c_str(), nullptr);

        std::vector<std::wstring> created_files;
        auto write_bin = [&](const std::wstring& fname, const std::vector<std::uint8_t>& bytes) -> bool {
            const std::wstring full = synth_dir + L"\\" + fname;
            HANDLE h = ::CreateFileW(full.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE) return false;
            DWORD wr = 0u;
            const BOOL ok = bytes.empty() ? TRUE : ::WriteFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &wr, nullptr);
            ::CloseHandle(h);
            created_files.push_back(full);
            return ok != FALSE && wr == bytes.size();
        };

        auto put16 = [](std::vector<std::uint8_t>& v, std::size_t o, std::uint16_t x) { std::memcpy(v.data() + o, &x, 2); };
        auto put32 = [](std::vector<std::uint8_t>& v, std::size_t o, std::uint32_t x) { std::memcpy(v.data() + o, &x, 4); };
        auto put64 = [](std::vector<std::uint8_t>& v, std::size_t o, std::uint64_t x) { std::memcpy(v.data() + o, &x, 8); };

        // 极简合法 LZ4 字面量编码器（用于在合成 DSAR 中实测 comp_type=3 LZ4 解压路径）
        auto lz4_encode_literals = [](const std::vector<std::uint8_t>& raw) {
            std::vector<std::uint8_t> out;
            const std::size_t n = raw.size();
            if (n < 15u) {
                out.push_back(static_cast<std::uint8_t>(n << 4));
            } else {
                out.push_back(0xF0u);
                std::size_t rem = n - 15u;
                while (rem >= 255u) { out.push_back(255u); rem -= 255u; }
                out.push_back(static_cast<std::uint8_t>(rem));
            }
            out.insert(out.end(), raw.begin(), raw.end());
            return out;
        };

        // 构造单块或双块 DSAR v3.1 容器（支持混合 comp_type=3 LZ4 与 comp_type=0 未压缩）
        auto build_dsar = [&](const std::vector<std::uint8_t>& payload, bool split_mixed_comp) {
            std::vector<std::pair<std::vector<std::uint8_t>, std::uint8_t>> chunks;
            if (split_mixed_comp && payload.size() > 64u) {
                const std::size_t mid = payload.size() / 2u;
                chunks.emplace_back(std::vector<std::uint8_t>(payload.begin(), payload.begin() + mid), 3u);
                chunks.emplace_back(std::vector<std::uint8_t>(payload.begin() + mid, payload.end()), 0u);
            } else {
                chunks.emplace_back(payload, 3u);
            }
            const std::uint32_t bc = static_cast<std::uint32_t>(chunks.size());
            const std::uint32_t doff = 0x20u + bc * 0x20u;
            std::vector<std::uint8_t> out(doff, 0u);
            put32(out, 0x00, 0x52415344u); // "DSAR"
            put16(out, 0x04, 3u);
            put16(out, 0x06, 1u);
            put32(out, 0x08, bc);
            put32(out, 0x0C, doff);
            put64(out, 0x10, static_cast<std::uint64_t>(payload.size()));
            std::uint64_t uoff = 0u;
            for (std::uint32_t i = 0u; i < bc; ++i) {
                const auto& raw = chunks[i].first;
                const std::uint8_t ctype = chunks[i].second;
                const std::vector<std::uint8_t> comp = (ctype == 3u) ? lz4_encode_literals(raw) : raw;
                const std::uint64_t coff = out.size();
                out.insert(out.end(), comp.begin(), comp.end());
                const std::size_t bo = 0x20u + static_cast<std::size_t>(i) * 0x20u;
                put64(out, bo + 0x00, uoff);
                put64(out, bo + 0x08, coff);
                put32(out, bo + 0x10, static_cast<std::uint32_t>(raw.size()));
                put32(out, bo + 0x14, static_cast<std::uint32_t>(comp.size()));
                out[bo + 0x18] = ctype;
                uoff += raw.size();
            }
            return out;
        };

        auto make_tex_hdr = [&](std::uint32_t tw, std::uint32_t th, std::uint32_t dxgi) {
            std::vector<std::uint8_t> hdr(0x154u, 0u);
            put32(hdr, 0xC0, 0x20534444u); // "DDS "
            put32(hdr, 0xCC, th);
            put32(hdr, 0xD0, tw);
            put32(hdr, 0xDC, 1u);
            put32(hdr, 0x114, 0x30315844u); // "DX10"
            put32(hdr, 0x140, dxgi);
            return hdr;
        };

        auto make_mat_hdr = [&](std::uint32_t parent_sh,
                                const std::vector<std::pair<std::uint32_t, std::uint64_t>>& slots) {
            std::vector<std::uint8_t> m(0x88u + slots.size() * 12u, 0u);
            put32(m, 0x00, 0x120u);
            put32(m, 0x04, 1u);
            put32(m, 0x40, static_cast<std::uint32_t>(slots.size()));
            put32(m, 0x80, parent_sh);
            for (std::size_t i = 0u; i < slots.size(); ++i) {
                put32(m, 0x88u + i * 4u, slots[i].first);
                put64(m, 0x88u + slots.size() * 4u + i * 8u, slots[i].second);
            }
            return m;
        };

        struct SynthRes {
            std::uint64_t nh;
            std::uint64_t th;
            std::vector<std::uint8_t> main_b;
            std::vector<std::uint8_t> stream_b;
            std::vector<std::uint8_t> gpu_b;
        };
        auto build_triad_blobs = [&](const std::vector<SynthRes>& items,
                                     std::vector<std::uint8_t>& out_main,
                                     std::vector<std::uint8_t>& out_stream,
                                     std::vector<std::uint8_t>& out_gpu) {
            std::vector<std::uint64_t> types;
            for (const auto& it : items) {
                if (std::find(types.begin(), types.end(), it.th) == types.end()) types.push_back(it.th);
            }
            const std::size_t dir_off = 0x48u + types.size() * 0x20u;
            out_main.assign(dir_off + items.size() * 0x50u, 0u);
            out_stream.clear();
            out_gpu.clear();
            put32(out_main, 0x00, 0xF0000011u);
            put32(out_main, 0x04, static_cast<std::uint32_t>(types.size()));
            put32(out_main, 0x08, static_cast<std::uint32_t>(items.size()));
            for (std::size_t i = 0u; i < types.size(); ++i) {
                put64(out_main, 0x48u + i * 0x20u + 0x08u, types[i]);
                put64(out_main, 0x48u + i * 0x20u + 0x10u, 1u);
            }
            for (std::size_t i = 0u; i < items.size(); ++i) {
                const auto& it = items[i];
                const std::uint64_t moff = out_main.size();
                out_main.insert(out_main.end(), it.main_b.begin(), it.main_b.end());
                const std::uint64_t soff = out_stream.size();
                out_stream.insert(out_stream.end(), it.stream_b.begin(), it.stream_b.end());
                const std::uint64_t goff = out_gpu.size();
                out_gpu.insert(out_gpu.end(), it.gpu_b.begin(), it.gpu_b.end());
                const std::size_t eo = dir_off + i * 0x50u;
                put64(out_main, eo + 0x00, it.nh);
                put64(out_main, eo + 0x08, it.th);
                put64(out_main, eo + 0x10, moff);
                put64(out_main, eo + 0x18, soff);
                put64(out_main, eo + 0x20, goff);
                put32(out_main, eo + 0x38, static_cast<std::uint32_t>(it.main_b.size()));
                put32(out_main, eo + 0x3C, static_cast<std::uint32_t>(it.stream_b.size()));
                put32(out_main, eo + 0x40, static_cast<std::uint32_t>(it.gpu_b.size()));
            }
        };

        auto pack_rgb565 = [](std::uint8_t r, std::uint8_t g, std::uint8_t b) -> std::uint16_t {
            return static_cast<std::uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        };
        auto append_bc1_solid = [&](std::vector<std::uint8_t>& dst, std::uint16_t c0, std::uint16_t c1, std::uint32_t bits) {
            const std::size_t o = dst.size();
            dst.resize(o + 8u, 0u);
            put16(dst, o + 0, c0);
            put16(dst, o + 2, c1);
            put32(dst, o + 4, bits);
        };

        // 1) NXA 基础归档 033fd51c: 12x12 BC1 武器图（外圈灰底 24 + 蓝投影块 B=255 + 中心 4x4 白块 R=G=255）
        //    + 材质 07f10cad (num_textures=3, 0x3AA8B87E 在槽 2, parent=0x5F8113D2)
        constexpr std::uint64_t kSynthWpnMat  = 0xA001A001A001A001ULL;
        constexpr std::uint64_t kSynthWpnTex  = 0xB001B001B001B001ULL;
        constexpr std::uint64_t kSynthBpTex   = 0xC001C001C001C001ULL; // 直读 6a3e 无材质，测试像素互斥自检！
        constexpr std::uint64_t kSynthBc3Tex  = 0xD001D001D001D001ULL;
        constexpr std::uint64_t kSynthPatchTex = 0xE001E001E001E001ULL;
        constexpr std::uint64_t kSynthBadMat   = 0xF001F001F001F001ULL;

        std::vector<std::uint8_t> wpn_bc1;
        for (int by = 0; by < 3; ++by) {
            for (int bx = 0; bx < 3; ++bx) {
                if (bx == 1 && by == 1) {
                    append_bc1_solid(wpn_bc1, pack_rgb565(255, 255, 255), pack_rgb565(0, 0, 0), 0x00000000u); // 白色前景
                } else if (bx == 0 && by == 1) {
                    append_bc1_solid(wpn_bc1, pack_rgb565(0, 0, 255), pack_rgb565(0, 0, 0), 0x00000000u);     // 蓝投影 (min(R,G)=0)
                } else {
                    append_bc1_solid(wpn_bc1, pack_rgb565(24, 24, 24), pack_rgb565(0, 0, 0), 0x00000000u);    // 外框灰底=24
                }
            }
        }

        // 2) NXA 基础归档 6a3e: 16x16 BC1 背包双通道互斥图（左中 4x4 纯红 R=255,G=0 + 右中 4x4 纯绿 R=0,G=255）+ 8x8 BC3 原生透明图
        std::vector<std::uint8_t> bp_bc1;
        for (int by = 0; by < 4; ++by) {
            for (int bx = 0; bx < 4; ++bx) {
                if (bx == 1 && by == 1) {
                    append_bc1_solid(bp_bc1, pack_rgb565(255, 0, 0), pack_rgb565(0, 0, 0), 0x00000000u); // 红背包主体
                } else if (bx == 2 && by == 1) {
                    append_bc1_solid(bp_bc1, pack_rgb565(0, 255, 0), pack_rgb565(0, 0, 0), 0x00000000u); // 绿徽章角标
                } else {
                    append_bc1_solid(bp_bc1, pack_rgb565(0, 0, 0), pack_rgb565(0, 0, 0), 0x00000000u);
                }
            }
        }
        std::vector<std::uint8_t> bc3_data(4u * 16u, 0u); // 8x8 = 2x2 块，仅右下 (1,1) 块 Alpha=220
        {
            const std::size_t blk3 = 3u * 16u;
            bc3_data[blk3 + 0] = 220u; bc3_data[blk3 + 1] = 0u; // a0=220, all index 0
            put16(bc3_data, blk3 + 8, pack_rgb565(255, 255, 255));
        }

        // 畸形 .material (num_textures=999999) + 畸形 .texture (width=99999) 注入测试防崩
        std::vector<std::uint8_t> bad_mat(0x90u, 0u);
        put32(bad_mat, 0x40, 999999u);
        std::vector<std::uint8_t> bad_tex = make_tex_hdr(99999u, 99999u, 71u);

        std::vector<std::uint8_t> m033, s033, g033, m07f, s07f, g07f, m6a3, s6a3, g6a3;
        build_triad_blobs({
            {kSynthWpnTex, StingrayIconLoader::kTypeHashTexture, make_tex_hdr(12u, 12u, 71u), {}, wpn_bc1},
            {kSynthPatchTex, StingrayIconLoader::kTypeHashTexture, make_tex_hdr(8u, 8u, 28u), {}, std::vector<std::uint8_t>(8u * 8u * 4u, 60u)},
            {kSynthBadMat, StingrayIconLoader::kTypeHashTexture, bad_tex, {}, {}},
        }, m033, s033, g033);
        build_triad_blobs({
            {kSynthWpnMat, StingrayIconLoader::kTypeHashMaterial,
             make_mat_hdr(StingrayIconLoader::kShaderGuiShadowAlpha, {{0x11111111u, 0x1ULL}, {0x22222222u, 0x2ULL}, {StingrayIconLoader::kSlotDiffuseMap, kSynthWpnTex}}),
             {}, {}},
            {kSynthBadMat, StingrayIconLoader::kTypeHashMaterial, bad_mat, {}, {}},
        }, m07f, s07f, g07f);
        build_triad_blobs({
            {kSynthBpTex, StingrayIconLoader::kTypeHashTexture, make_tex_hdr(16u, 16u, 71u), {}, bp_bc1},
            {kSynthBc3Tex, StingrayIconLoader::kTypeHashTexture, make_tex_hdr(8u, 8u, 77u), {}, bc3_data},
        }, m6a3, s6a3, g6a3);

        // 打包入合成 bundles.00.nxa (混合 LZ4+Raw DSAR) + bundles.nxa (DSAA v1.1)
        const std::pair<std::string, const std::vector<std::uint8_t>*> vfiles[] = {
            {"033fd51c0660afa2", &m033}, {"033fd51c0660afa2.gpu_resources", &g033},
            {"07f10cad298067ec", &m07f},
            {"6a3eecfddce28fe8", &m6a3}, {"6a3eecfddce28fe8.gpu_resources", &g6a3},
        };
        std::vector<std::uint8_t> part0_uncomp;
        struct VRec { std::string name; std::uint64_t off; std::uint64_t sz; };
        std::vector<VRec> vrecs;
        for (const auto& vf : vfiles) {
            vrecs.push_back({vf.first, part0_uncomp.size(), vf.second->size()});
            part0_uncomp.insert(part0_uncomp.end(), vf.second->begin(), vf.second->end());
        }

        // 构造 DSAA v1.1 二进制目录
        const std::uint32_t ne = static_cast<std::uint32_t>(vrecs.size());
        std::vector<std::uint8_t> dsaa(0x18u + ne * 0x18u, 0u);
        put32(dsaa, 0x00, 0x41415344u); // "DSAA"
        put16(dsaa, 0x04, 1u);
        put16(dsaa, 0x06, 1u);
        put32(dsaa, 0x0C, 1u);  // num_parts = 1
        put32(dsaa, 0x10, ne);
        for (std::uint32_t i = 0u; i < ne; ++i) {
            const std::uint32_t noff = static_cast<std::uint32_t>(dsaa.size());
            dsaa.insert(dsaa.end(), vrecs[i].name.begin(), vrecs[i].name.end());
            dsaa.push_back(0u);
            const std::uint64_t coff = dsaa.size();
            dsaa.resize(dsaa.size() + 16u, 0u);
            put64(dsaa, static_cast<std::size_t>(coff) + 0x00, 0ULL);          // virtual_offset = 0
            put64(dsaa, static_cast<std::size_t>(coff) + 0x08, vrecs[i].off);  // part=0 | uncomp_off
            const std::size_t eo = 0x18u + static_cast<std::size_t>(i) * 0x18u;
            put64(dsaa, eo + 0x00, vrecs[i].sz);
            put32(dsaa, eo + 0x08, noff);
            put32(dsaa, eo + 0x0C, 1u);
            put64(dsaa, eo + 0x10, coff);
        }
        put32(dsaa, 0x08, static_cast<std::uint32_t>(dsaa.size()));

        const bool wr_nxa_ok =
            write_bin(L"bundles.00.nxa", build_dsar(part0_uncomp, true)) &&
            write_bin(L"bundles.nxa", build_dsar(dsaa, false));

        // 3) 写入散装 .patch_2 (alpha=120) 与 .patch_10 (alpha=250 + 灰底 32 + Mip0 在 .stream!) 验证严格整数覆盖
        auto make_rgba_haze = [](std::uint8_t fg_a, std::uint8_t haze_a) {
            std::vector<std::uint8_t> px(8u * 8u * 4u, 0u);
            for (int y = 0; y < 8; ++y) {
                for (int x = 0; x < 8; ++x) {
                    const std::size_t o = static_cast<std::size_t>(y * 8 + x) * 4u;
                    px[o + 0] = 255u; px[o + 1] = 255u; px[o + 2] = 255u;
                    px[o + 3] = (x >= 2 && x < 6 && y >= 2 && y < 6) ? fg_a : haze_a;
                }
            }
            return px;
        };
        std::vector<std::uint8_t> mp2, sp2, gp2, mp10, sp10, gp10;
        build_triad_blobs({
            {kSynthPatchTex, StingrayIconLoader::kTypeHashTexture, make_tex_hdr(8u, 8u, 28u), {}, make_rgba_haze(120u, 0u)},
        }, mp2, sp2, gp2);
        build_triad_blobs({
            {kSynthPatchTex, StingrayIconLoader::kTypeHashTexture, make_tex_hdr(8u, 8u, 28u), make_rgba_haze(250u, 32u), {1, 2, 3, 4}},
        }, mp10, sp10, gp10);

        const bool wr_patch_ok =
            write_bin(L"033fd51c0660afa2.patch_2", mp2) &&
            write_bin(L"033fd51c0660afa2.patch_2.gpu_resources", gp2) &&
            write_bin(L"033fd51c0660afa2.patch_10", mp10) &&
            write_bin(L"033fd51c0660afa2.patch_10.stream", sp10) &&
            write_bin(L"033fd51c0660afa2.patch_10.gpu_resources", gp10);

        StingrayIconLoader loader;
        const bool ok_init = wr_nxa_ok && wr_patch_ok &&
                             loader.InitializeDataDir(synth_dir.c_str()) &&
                             loader.EnsurePhase1Indexed();
        const auto lst = loader.GetStats();
        IF_CHECK(ok_init && lst.has_nxa_bundle && lst.dsaa_virtual_files == 5u && lst.phase1_done,
                 "L4-b 合成 NXA (DSAR+LZ4+DSAA) 与散装 .patch_N 初始化失败");

        // 4B) 验证 NXA 多槽材质 0x3AA8B87E -> BC1 武器去蓝投影 + 去灰底 24 + 紧裁剪为 4x4 (used_max_channel=false)
        DecodedNativeIconRgba wpn_icon{};
        const bool ok_wpn = loader.ExtractIconByHash(kSynthWpnMat, false, wpn_icon, true);
        IF_CHECK(ok_wpn && !wpn_icon.used_max_channel && wpn_icon.width == 4u && wpn_icon.height == 4u &&
                     wpn_icon.rgba[0] == 255u && wpn_icon.rgba[3] == 255u,
                 "L4-b NXA 材质->BC1 武器去蓝投影与灰底 24 失败 (ok=%d maxCh=%d %ux%u)",
                 ok_wpn ? 1 : 0, wpn_icon.used_max_channel ? 1 : 0, wpn_icon.width, wpn_icon.height);

        // 4C) 验证 NXA 6a3e 背包 BC1 无材质直读：像素互斥自检选 max(R,G)，红主体+绿角标合并为 8x4 (绝不清空！)
        DecodedNativeIconRgba bp_icon{};
        const bool ok_bp = loader.ExtractIconByHash(kSynthBpTex, true, bp_icon, false);
        IF_CHECK(ok_bp && bp_icon.used_max_channel && bp_icon.width == 8u && bp_icon.height == 4u &&
                     bp_icon.rgba[0] == 255u && bp_icon.rgba[3] == 255u &&
                     bp_icon.rgba[(0u * 8u + 7u) * 4u + 3u] == 255u,
                 "L4-b 6a3e 背包双通道互斥 max(R,G) 合并失败 (ok=%d maxCh=%d %ux%u)",
                 ok_bp ? 1 : 0, bp_icon.used_max_channel ? 1 : 0, bp_icon.width, bp_icon.height);

        // 4D) 验证 BC3 原生透明解码 (仅右下 4x4 可见)
        DecodedNativeIconRgba bc3_icon{};
        const bool ok_bc3 = loader.ExtractIconByHash(kSynthBc3Tex, false, bc3_icon, false);
        IF_CHECK(ok_bc3 && !bc3_icon.used_max_channel && bc3_icon.width == 4u && bc3_icon.height == 4u &&
                     bc3_icon.rgba[3] > 200u,
                 "L4-b NXA BC3 原生透明解块与裁剪失败 (ok=%d %ux%u)",
                 ok_bc3 ? 1 : 0, bc3_icon.width, bc3_icon.height);

        // 4E) 验证散装整数覆盖 .patch_10 > .patch_2 > NXA base + .stream 优先 + 灰底 32 清除
        std::uint32_t pw = 0u, ph = 0u, pdxgi = 0u, psh = 0u;
        std::vector<std::uint8_t> praw;
        const bool ok_praw = loader.ExtractRawTextureByHash(kSynthPatchTex, pw, ph, pdxgi, psh, praw, false);
        DecodedNativeIconRgba picon{};
        const bool ok_picon = loader.ExtractIconByHash(kSynthPatchTex, false, picon, false);
        IF_CHECK(ok_praw && pw == 8u && ph == 8u && pdxgi == 28u &&
                     praw[(3u * 8u + 3u) * 4u + 3u] == 250u &&
                     ok_picon && picon.width == 4u && picon.height == 4u && picon.rgba[3] >= 245u,
                 "L4-b 散装 .patch_10 > .patch_2 整数覆盖 / .stream / 灰底 32 清除失败 (raw_a=%u crop=%ux%u)",
                 ok_praw ? static_cast<unsigned>(praw[(3u * 8u + 3u) * 4u + 3u]) : 0u,
                 picon.width, picon.height);

        // 4F) 验证畸形越界材质/纹理安全拒收 + CloseAllHandles 无缝重开
        DecodedNativeIconRgba bad_out{};
        const bool bad_rejected = !loader.ExtractIconByHash(kSynthBadMat, false, bad_out, true) &&
                                  !loader.ExtractIconByHash(0xDEADBEEFCAFEBABEULL, false, bad_out, true);
        loader.CloseAllHandles();
        DecodedNativeIconRgba reopen_icon{};
        const bool ok_reopen = loader.ExtractIconByHash(kSynthWpnMat, false, reopen_icon, false);
        loader.Reset();
        IF_CHECK(bad_rejected && ok_reopen && reopen_icon.width == 4u && reopen_icon.height == 4u,
                 "L4-b 畸形越界防崩拦截或 CloseAllHandles 二次重开失败");

        // 清理临时目录，不留磁盘残留
        for (const auto& fp : created_files) {
            ::DeleteFileW(fp.c_str());
        }
        ::RemoveDirectoryW(synth_dir.c_str());
    }

    pipe.ResetAll();
    std::printf("  用例 L 原生图集/等级/双 DL AOB/Stingray 合成容器全栈测试执行完毕！\n");
}

// ----------------------------------------------------------------------------
// 用例 B：半损坏敌意世界 10,000 次四模块联合 Fuzz
// ----------------------------------------------------------------------------
void CaseB_HostileFuzz(AllPipeline& pipe, mockw::MockGame& g, int iterations) {
    std::printf("\n[用例 B] 半损坏敌意世界四模块联合 Fuzz：%d 次（看门狗 5 秒无进度即判死循环）\n", iterations);
    g_stage.store("B-敌意Fuzz");
    pipe.ResetAll();
    icefeather::SetMockGameDllBaseForTesting(g.base(), true);
#if IF_TEST_HAS_SQUAD
    icefeather::SquadReader::SetMockExeBaseForTesting(g.exe_base());
#endif
#if IF_TEST_HAS_ENEMIES
    icefeather::WorldEnemiesReader::SetMockExeBaseForTesting(g.exe_base());
#endif

    mockw::HostileMaps hm{};
    hm.huge    = g.heap().Alloc(32, 16);
    hm.collide = g.heap().Alloc(32, 16);
    mockw::BuildHostileHashMap(g.heap(), hm.huge, 20);
    mockw::BuildCollisionHashMap(g.heap(), hm.collide);

    mockw::Journal j;
    double worst_ms = 0.0, total_ms = 0.0;
    int invariant_breaks = 0, nonzero_reads = 0;
    for (int it = 0; it < iterations; ++it) {
        mockw::CorruptWorld(g, j, static_cast<std::uint64_t>(it) + 1u, hm);
        const double t0 = NowMs();
        const auto snap = pipe.Step();
        const double dt = NowMs() - t0;
        if (!FiniteSnapshotInvariants(snap)) ++invariant_breaks;
        if (snap.squad_count > 0 || snap.threat_count > 0) ++nonzero_reads;
        total_ms += dt;
        if (dt > worst_ms) worst_ms = dt;
        g_progress.fetch_add(1);
        j.Restore();
    }
    IF_CHECK(invariant_breaks == 0, "Fuzz 期间快照不变量破坏 %d 次", invariant_breaks);
    IF_CHECK(worst_ms < 50.0, "单次最坏耗时 %.3f ms 超过 50ms", worst_ms);
    std::printf("  完成：%d 次 0 崩溃 0 死循环 | 平均 %.4f ms/次 | 最坏 %.3f ms | 部分可读帧 %d | 不变量破坏 %d\n",
                iterations, total_ms / iterations, worst_ms, nonzero_reads, invariant_breaks);
}

} // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    ::SetUnhandledExceptionFilter(CrashFilter);
    std::printf("==============================================================================\n");
    std::printf("[verifier-re] 四大逆向模块畸形内存 Fuzz + 合法 SOA 功能单测 (Build b26568081)\n");
    std::printf("  已启用模块: squad=%d, equip=%d, enemies=%d, tactical=%d\n",
                IF_TEST_HAS_SQUAD, IF_TEST_HAS_EQUIP, IF_TEST_HAS_ENEMIES, IF_TEST_HAS_TACTICAL);
    std::printf("==============================================================================\n");

    HANDLE wd = ::CreateThread(nullptr, 0, WatchdogThread, nullptr, 0, nullptr);

    AllPipeline pipe;
    CaseA_ZeroBase(pipe);

    mockw::MockGame g;
    if (!g.ok()) {
        std::printf("[致命] 模拟映像分配失败\n");
        return 2;
    }
    const mockw::ExpectedWorld w = mockw::MakeDefaultExpected();
    if (!mockw::BuildValidWorld(g, w)) {
        std::printf("[致命] 合法模拟世界构造失败\n");
        return 2;
    }

    CaseC_ValidWorld(pipe, g, w);
    CaseD_EnemiesAndTacticalHardening(pipe, g, w);
    CaseE_EquipSquadHardening(pipe, g, w);
    CaseF_EnemyBreakdownRegression(pipe, g, w);
    CaseG_Bug1Bug2AndFullAuditRegression(pipe, g, w);
    CaseH_RealMachineRegressionSuite(pipe, g, w);
    CaseI_Eagle500kgAndMinimapGearSuite(pipe, g, w);
    CaseJ_R2TripleRegressionSuite(pipe, g, w);
    CaseK_PerfOptimizationRegressionSuite(pipe, g, w);
    CaseL_NativeIconsLevelAndStingraySuite(pipe, g, w);
    CaseB_HostileFuzz(pipe, g, 10000);
    std::printf("\n[用例 C'] Fuzz 后复测合法世界（验证四模块无残留状态污染）\n");
    CaseC_ValidWorld(pipe, g, w);

    g_watchdog_stop.store(true);
    if (wd != nullptr) {
        ::WaitForSingleObject(wd, 2000);
        ::CloseHandle(wd);
    }
    icefeather::SetMockGameDllBaseForTesting(0, false);

    std::printf("\n==============================================================================\n");
    std::printf("[结论] 断言 %d 项，失败 %d 项 —— %s\n", g_checks, g_failures,
                g_failures == 0 ? "✅ 四大逆向模块全部通过" : "❌ 存在缺陷");
    std::printf("==============================================================================\n");
    return g_failures == 0 ? 0 : 1;
}
