#pragma once
#ifndef ICEFEATHER_RENDER_D3D12_TEX_MANAGER_HPP_
#define ICEFEATHER_RENDER_D3D12_TEX_MANAGER_HPP_

// ============================================================================
// 冰羽绫纱整合包 无背景极简透明版 (C++20 原生极速版 - Build b26568081)
// 文件: src/render/d3d12_tex_manager.hpp
// 模块: 真 D3D12 原生高清 1024 图集上传管线 + Zone B 动态热载 + 离线微网格双保险管理器
//
// 架构设计:
//   1. 通道 A [抽象宿主 D3D12 上下文提供器 (HostD3D12ContextProvider)]:
//      - 由宿主通过 SetHostD3D12ContextProvider() 注入抽象设备/命令队列/SRV 堆/描述符分配释放回调，
//        零特定加载器模块名耦合、零二进制特征码扫探；
//      - 内置 0 号字体槽位硬件守卫 (IsProtectedFontSlot0) 与堆身份/槽位范围见证 (SrvHeapBindingIdentity)，
//        严格核验描述符界内对齐，杜绝覆写宿主 0 号字体槽位；
//      - 通过纯 COM 虚表创建 DEFAULT 2D RGBA8 多级 Lanczos Mipmap 纹理、UPLOAD 缓冲与 Fence 同步上传
//        极简透明版双核心 1024 图集（NativeIconsAtlas1024 Mip0..2 = 3 SRV + EquipmentAtlas1024
//        Mip0..1 = 2 SRV，叠加可选 FallbackGlyphAtlas1024 = 1 SRV，总 SRV 仅占 5/6 槽），
//        卸载或设备/堆重建时经 8 槽 Fence 退役账本全量归还 SRV 槽位并 Release 显存资源。
//   2. 通道 B [外部上传器回调 / 离线无头测试微网格回退通道]:
//      - 支持 SetExternalTextureUploader() 注入自定义 RGBA 纹理回调（适用于离屏预览或自定义后端）；
//      - 未挂载 GPU 通道时自动回退使用 embedded_hud_textures.hpp 的 4 枚补给彩色游程
//        ColorRectRun 与 194 款装备 AlphaRectRun 微网格，零纹理依赖。
// ============================================================================

#include "host_plugin_api.hpp"
#include "core/shared_types.hpp"
#include "render/hud_draw_helpers.hpp"

#if __has_include("render/embedded_hud_textures.hpp")
#include "render/embedded_hud_textures.hpp"
#elif __has_include("embedded_hud_textures.hpp")
#include "embedded_hud_textures.hpp"
#endif

#if __has_include("render/native_icon_atlas_table.hpp")
#include "render/native_icon_atlas_table.hpp"
#elif __has_include("native_icon_atlas_table.hpp")
#include "native_icon_atlas_table.hpp"
#endif

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace icefeather::ui {
struct SquadHudTextures;
class SquadHudRenderer;
} // namespace icefeather::ui

namespace icefeather {
struct KillAndMarkersHudTextures;
class KillAndMarkersHudRenderer;
namespace textures {
struct EquipmentIconDesc;
enum class HudColorIconId : std::uint8_t;
} // namespace textures
} // namespace icefeather

namespace icefeather::render {

// ============================================================================
// 0. 统一原生 HUD 图标解析与 Zone B 动态热载公共契约 (1024x1024 单源真相表)
// ============================================================================
enum class HudIconAtlasSource : std::uint8_t {
    None                   = 0,
    Equipment1024          = 1,
    NativeIcons1024Static  = 2,
    NativeIcons1024Dynamic = 3,
};

enum class HudIconLookupCategory : std::uint8_t {
    Weapon    = 0,
    Backpack  = 1,
    Throwable = 2,
};

struct ResolvedHudIconRef {
    HudIconAtlasSource                 source{HudIconAtlasSource::None};
    const textures::EquipmentIconDesc* equip_desc{nullptr};
    textures::AtlasPixelBox            box1024{};
    std::uint32_t                      generation{0u};
};

// ============================================================================
// 1. 极简透明版整张 GPU 图集槽位枚举（仅 3 槽，总 SRV 占用 5/6）
// ============================================================================
enum class HudSpriteId : std::uint8_t {
    // 1024x1024 原生 HUD 图标与 Zone B 40 槽动态热载主图集 (RCDATA 201, Mip0+Mip1+Mip2 = 3 SRV)
    NativeIconsAtlas1024   = 0,
    // 1024x1024 原版 194 款无损武器/背包/手雷高清图标图集 (Mip0+Mip1 = 2 SRV)
    EquipmentAtlas1024     = 1,
    // D3D12 动态缺字图集槽位 (1024x1024 RGBA8, 32x32=1024 格, 仅占 1 个宿主 SRV 槽)
    FallbackGlyphAtlas1024 = 2,

    Count                  = 3
};

// ============================================================================
// 2. 战术矢量辅助图标标识枚举 (保留向下兼容)
// ============================================================================
enum class TacticalIconId : std::uint8_t {
    Stim            = 0,
    Grenade         = 1,
    Eagle           = 2,
    Resupply        = 3,
    Stratagem       = 4,
    HeavySkull      = 5,
    FlyingThreat    = 6,
    ApexSkull       = 7,
    EmptyWeapon     = 8,
    MvpCrest        = 9,
    IcefeatherCrest = 10,
};

// ============================================================================
// 3. 外部自定义纹理上传回调原型 (供离屏单元测试验证 GPU 图集通道)
// ============================================================================
using HostCreateTextureRgbaFn = ImTextureID(__cdecl*)(
    const void* rgba_pixels,
    std::uint32_t width,
    std::uint32_t height,
    void* user_ctx);

using HostDestroyTextureFn = void(__cdecl*)(
    ImTextureID tex_id,
    void* user_ctx);

// 紧凑 8 字节二维合并色块描述（与 textures::ColorRectRun 严格同构）
struct BakedMicroRect {
    std::uint8_t x;
    std::uint8_t y;
    std::uint8_t w;
    std::uint8_t h;
    std::uint8_t r;
    std::uint8_t g;
    std::uint8_t b;
    std::uint8_t a;
};

static_assert(sizeof(BakedMicroRect) == 8, "BakedMicroRect 必须严格为 8 字节紧凑结构");

// ============================================================================
// 4. 抽象宿主 D3D12 上下文提供器类型导出 (来自 include/host_plugin_api.hpp)
// ============================================================================
using ::HostAllocSrvDescriptorFn;
using ::HostD3D12ContextProvider;
using ::HostD3D12ContextSnapshot;
using ::HostFreeSrvDescriptorFn;
using ::HostQueryD3D12ContextFn;

// ============================================================================
// 5. D3D12 原生高清 1024 图集与微网格双保险管理器
// ============================================================================
class D3D12TexManager {
public:
    static constexpr std::size_t   kSpriteSlotCount      = static_cast<std::size_t>(HudSpriteId::Count);
    static constexpr std::size_t   kMaxDynamicMicroRects = 384u;
    static constexpr std::uint32_t kMaxMipSrvLevels      = 3u; // Mip 0 / Mip 1 / Mip 2 独立 MostDetailedMip SRV

    // 获取全局共享实例（注意：若调用方自持局部实例也会在 ApplyToRenderers/Draw 中透明共享 GPU 图集）
    static D3D12TexManager& Instance() noexcept;

    D3D12TexManager() noexcept = default;
    ~D3D12TexManager() noexcept { Shutdown(); }

    D3D12TexManager(const D3D12TexManager&) = delete;
    D3D12TexManager& operator=(const D3D12TexManager&) = delete;

    // 初始化纹理管线：绑定同源进程堆并在宿主 D3D12 提供器就绪时预热双核心图集
    bool Initialize() noexcept;

    // 注入抽象宿主 D3D12 上下文与 SRV 分配器提供器（零特定加载器耦合）
    void SetHostD3D12ContextProvider(const HostD3D12ContextProvider& provider) noexcept;
    [[nodiscard]] bool HasHostD3D12ContextProvider() const noexcept {
        return d3d12_provider_.query_context_fn != nullptr &&
               d3d12_provider_.alloc_srv_fn != nullptr &&
               d3d12_provider_.free_srv_fn != nullptr;
    }

    // Present 渲染线程每帧幂等入口：
    //   - 若 OnPluginLoad 时宿主 DX12 尚未就绪，首帧进入 Present 时自动完成上传；
    //   - 若宿主因全屏切换/Resize 重建了 SRV Heap，自动安全释放旧资源并在新 Heap 上透明重传；
    //   - 稳态帧仅做 2 次轻量原子/内存比对，O(1) 零开销返回。
    bool EnsureUploaded(void* self_module = nullptr, ImDrawList* draw_list = nullptr) noexcept;
    void TickRenderThread(ImDrawList* draw_list = nullptr) noexcept { (void)EnsureUploaded(nullptr, draw_list); }

    // 卸载释放全部 GPU 纹理资源并归还宿主 SRV 描述符槽位（OnPluginUnload 调用，100% 零泄漏）
    void Shutdown() noexcept;
    void ReleaseAllGpuTextures() noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return initialized_; }
    [[nodiscard]] bool HasHostGpuTextureApi() const noexcept {
        return using_external_uploader_.load(std::memory_order_acquire) ||
               native_d3d12_ready_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool HasNativeD3D12Textures() const noexcept {
        return embedded_atlases_uploaded_ &&
               gpu_textures_[static_cast<std::size_t>(HudSpriteId::NativeIconsAtlas1024)] != ImTextureID{0} &&
               gpu_textures_[static_cast<std::size_t>(HudSpriteId::EquipmentAtlas1024)] != ImTextureID{0};
    }
    [[nodiscard]] bool HasOptionalMipTextures() const noexcept {
        return optional_mips_uploaded_;
    }
    [[nodiscard]] bool CanAttemptNativeUpload() const noexcept;

    // 注入自定义 GPU 纹理创建/销毁回调（供离线单元测试模拟 GPU 图集通道）
    void SetExternalTextureUploader(
        HostCreateTextureRgbaFn create_fn,
        HostDestroyTextureFn destroy_fn,
        void* user_ctx = nullptr) noexcept;

    // 注册或更新单个精灵槽位的 RGBA8 像素数据（支持原生 D3D12 直传 + 微网格双备份）
    bool RegisterRgbaSprite(
        HudSpriteId id,
        const std::uint8_t* rgba_pixels,
        std::uint32_t width,
        std::uint32_t height) noexcept;

    // 查询指定槽位的 GPU 纹理句柄 ImTextureID（未就绪或无 GPU 环境时返回 0）
    [[nodiscard]] ImTextureID GetGpuTexture(HudSpriteId id) const noexcept;

    // 查询指定槽位在指定 Mip 级 (0=Mip0, 1=Mip1, 2=Mip2) 的独立 MostDetailedMip SRV 句柄
    // 若该 Mip 级未分配或超出上限则返回 ImTextureID{0}（供 SelectSharpMipTexture 安全回退）
    [[nodiscard]] ImTextureID GetGpuTextureForMip(HudSpriteId id, std::uint32_t mip_level) const noexcept;

    // 诊断只读接口：查询本管理器当前持有的总 SRV 槽位数、宿主 SRV 堆剩余空闲槽位数、防 UAF 延迟释放计数
    // 与最近一次上传阶段/失败诊断标签（绝不返回空悬指针）
    [[nodiscard]] std::size_t GetAllocatedSrvCount() const noexcept { return allocated_srv_count_; }
    [[nodiscard]] std::size_t QueryHostFreeSrvSlots() const noexcept;
    [[nodiscard]] std::uint32_t GetDeferredUnsafeReleaseCount() const noexcept { return deferred_unsafe_release_count_; }
    [[nodiscard]] bool HasInFlightUpload() const noexcept;
    [[nodiscard]] std::size_t GetPendingRetiredBatchCount() const noexcept;
    [[nodiscard]] std::uint64_t GetHeapGeneration() const noexcept { return bound_heap_generation_; }
    [[nodiscard]] const char* GetLastUploadFailStage() const noexcept;
    [[nodiscard]] std::uint32_t GetTexEpoch() const noexcept { return tex_epoch_; }
    [[nodiscard]] std::uint32_t GetUploadFailCount() const noexcept { return upload_fail_count_; }
    [[nodiscard]] std::size_t GetPreparedCpuStagingBytes() const noexcept;
    [[nodiscard]] bool IsAsyncAtlasPreparing() const noexcept;

    // 仅供单元测试加速超时守卫回归验证（生产默认 1200ms，严禁 0ms 跳过阻塞同步）
    void SetBlockingWaitTimeoutMsForTesting(std::uint32_t timeout_ms) noexcept {
        blocking_wait_timeout_ms_ = (timeout_ms < 1u) ? 1u : ((timeout_ms > 15000u) ? 15000u : timeout_ms);
    }

    // 极简透明版核心 1024 图集便捷访问器
    [[nodiscard]] ImTextureID GetNativeIconsAtlas1024() const noexcept {
        return GetGpuTexture(HudSpriteId::NativeIconsAtlas1024);
    }
    [[nodiscard]] ImTextureID GetEquipmentAtlas1024() const noexcept {
        return GetGpuTexture(HudSpriteId::EquipmentAtlas1024);
    }
    [[nodiscard]] ImTextureID GetFallbackGlyphAtlas1024() const noexcept {
        return GetGpuTexture(HudSpriteId::FallbackGlyphAtlas1024);
    }

    [[nodiscard]] bool HasSpriteVisual(HudSpriteId id) const noexcept;

    // ------------------------------------------------------------------------
    // 统一 5 级原生图标解析与 Zone B (40 槽 8px 对齐，y ∈ [624, 1024)，0 新增 SRV) 动态热载管线
    // ------------------------------------------------------------------------
    // 查询给定 NativeIconsAtlas1024 纹理句柄是否来自完整无损 RCDATA 201（Zone A 静态原生图标可用）；
    // 仅当无损 1024 资源解包失败并退回兜底合成图集时返回 false（Zone B 动态槽不受影响）。
    [[nodiscard]] static bool IsNativeIconsZoneAUsable(ImTextureID tex_id) noexcept;

    [[nodiscard]] ResolvedHudIconRef ResolveUnifiedHudIcon(
        HudIconLookupCategory cat,
        std::uint64_t item_hash,
        std::uint64_t icon_hash,
        std::uint32_t fallback_kind = 0u,
        bool enqueue_dynamic = true) noexcept;

    [[nodiscard]] bool HasPendingDynamicIconWork() const noexcept;
    bool FlushDynamicNativeIconsIfNeeded(ImDrawList* draw_list = nullptr) noexcept;

    // 仅供 D3D12 硬件/离线单测注入 Zone B 动态原生图标 RGBA8，验证 Mip0..3 上传、0 新增 SRV 与重建回放
    bool InjectDynamicIconRgbaForTest(
        std::uint64_t icon_hash,
        bool is_wide,
        const std::uint8_t* rgba,
        std::uint32_t w,
        std::uint32_t h) noexcept;

    // 导出已上传的 GPU 图集句柄至小队 HUD 与击杀面板纹理表（仅导出 5 个原生图标 + 装备图集句柄）
    void ExportSquadHudTextures(ui::SquadHudTextures& out_textures) const noexcept;
    void ExportKillHudTextures(KillAndMarkersHudTextures& out_textures) const noexcept;

    [[nodiscard]] ui::SquadHudTextures BuildSquadHudTextures() const noexcept;
    [[nodiscard]] KillAndMarkersHudTextures BuildKillHudTextures() const noexcept;
    [[nodiscard]] ui::SquadHudTextures GetSquadTextures() const noexcept;
    [[nodiscard]] KillAndMarkersHudTextures GetKillTextures() const noexcept;

    // 按纹理代次变更智能同步句柄至两大 HUD 渲染器
    void ApplyToRenderers(
        ui::SquadHudRenderer& squad_hud,
        KillAndMarkersHudRenderer& kill_hud) const noexcept;

    // ------------------------------------------------------------------------
    // 双保险精灵与补给/装备图标绘制接口（GPU 1-Quad 优先，离线自动回退微网格）
    // ------------------------------------------------------------------------
    bool DrawSprite(
        ImDrawList* dl,
        HudSpriteId id,
        const ImVec2& min_pos,
        const ImVec2& max_pos,
        float alpha_mul = 1.0f,
        ImU32 tint_col = IM_COL32(255, 255, 255, 255)) const noexcept;

    // 绘制小队四大原生补给图标（Ammo / 0°水平Stim / 原生G-12手雷 / Backpack）
    bool DrawNativeSupplyColorIcon(
        ImDrawList* dl,
        textures::HudColorIconId icon_id,
        const ImVec2& min_pos,
        const ImVec2& max_pos,
        float alpha_mul = 1.0f,
        ImU32 tint_col = IM_COL32(255, 255, 255, 255)) const noexcept;

    // ------------------------------------------------------------------------
    // 原版 194 款无损武器/背包/手雷高清图标绘制
    //   - 当 EquipmentAtlas1024 GPU 纹理已就绪：1 个 AddImage Quad 原生高清采样；
    //   - 当处于离线无头测试：使用 AlphaRectRun 零纹理切换微网格无损绘制！
    // ------------------------------------------------------------------------
    static bool DrawEquipmentIconDesc(
        ImDrawList* dl,
        const textures::EquipmentIconDesc* icon,
        const ImVec2& min_pos,
        const ImVec2& max_pos,
        ImU32 col = palette::kTextPrimary,
        ImTextureID explicit_equip_atlas = ImTextureID{0}) noexcept;

    static bool DrawEquipmentByHash(
        ImDrawList* dl,
        std::uint64_t item_hash,
        const ImVec2& min_pos,
        const ImVec2& max_pos,
        ImU32 col = palette::kTextPrimary) noexcept;

    static void DrawWeaponIcon(
        ImDrawList* dl,
        std::uint32_t weapon_icon_kind,
        const ImVec2& min_pos,
        const ImVec2& max_pos,
        ImU32 col = palette::kTextPrimary) noexcept;

    static void DrawBackpackIcon(
        ImDrawList* dl,
        BackpackKind kind,
        const ImVec2& min_pos,
        const ImVec2& max_pos,
        ImU32 col = palette::kIceCyan,
        bool is_active = true) noexcept;

    static void DrawTacticalIcon(
        ImDrawList* dl,
        TacticalIconId icon,
        const ImVec2& min_pos,
        const ImVec2& max_pos,
        ImU32 col = palette::kGold) noexcept;

    // 线性光 (IEC 61966-2-1 sRGB <-> Linear) + Alpha 预乘保护 + 4x4 邻域防振铃钳制 2x 锐利降采样
    // 供 D3D12 多级 Mip 生成与离线色彩/清晰度单测验证（零 CRT 堆分配）
    static bool DownsampleRgba2xLinearLanczos(
        const std::uint8_t* src_rgba,
        std::uint32_t src_w,
        std::uint32_t src_h,
        std::uint8_t* dst_rgba,
        std::uint32_t dst_row_pitch,
        bool use_lanczos3 = true) noexcept;

    // ------------------------------------------------------------------------
    // D3D12 动态缺字图集 (FallbackGlyphAtlas, 1024x1024 RGBA8, 32x32=1024 格)
    //   - 纯动态加载 gdi32.dll (LoadLibraryW + GetProcAddress, 0 新增静态 PE 导入)
    //   - ExtTextOutW 支持 BMP 与 4 字节 UTF-16 代理对 (如 U+7EEB 绫 / U+7EB1 纱 / U+2B689 𫚉)
    //   - 仅多占 1 个宿主 SRV 槽 (5 -> 6 / 63)，增量 CopyTextureRegion 上传脏格行并受 Fence/0号槽守卫保护
    // ------------------------------------------------------------------------
    static constexpr std::uint32_t kFallbackAtlasWidth  = 1024u;
    static constexpr std::uint32_t kFallbackAtlasHeight = 1024u;
    static constexpr std::uint32_t kFallbackCellSize    = 32u;
    static constexpr std::uint32_t kFallbackGridCols    = 32u;
    static constexpr std::uint32_t kFallbackGridRows    = 32u;
    static constexpr std::uint32_t kFallbackMaxGlyphs   = 1024u;
    static constexpr std::uint32_t kFallbackCellPad     = 2u;

    const FallbackGlyphEntry* EnsureFallbackGlyph(std::uint32_t codepoint) noexcept;
    std::size_t PrewarmStaticFallbackGlyphs() noexcept;
    std::size_t PrewarmFallbackGlyphsUtf8(
        const char* text_begin,
        const char* text_end = nullptr,
        const ImFont* host_font = nullptr) noexcept;
    // 纯无锁原子查询：供 main.cpp OnHudDraw 跳过无意义的缺字预热/加锁与重复 Flush 探测
    [[nodiscard]] bool NeedsFallbackGlyphFlush() const noexcept;
    bool FlushFallbackGlyphAtlas(ImDrawList* draw_list = nullptr) noexcept;

    [[nodiscard]] bool QueryFallbackGlyphCpuEntry(
        std::uint32_t codepoint,
        FallbackGlyphEntry& out_entry) noexcept;
    [[nodiscard]] bool QueryFallbackGlyphCpuEntry(
        std::uint32_t codepoint,
        FallbackGlyphEntry& out_entry) const noexcept;
    [[nodiscard]] const std::uint8_t* GetFallbackGlyphAtlasCpuRgba() const noexcept;
    [[nodiscard]] bool SampleFallbackGlyphAtlasCpuRgba(
        std::uint32_t x,
        std::uint32_t y,
        std::uint8_t (&out_rgba)[4]) const noexcept;
    [[nodiscard]] std::uint8_t SampleFallbackGlyphCpuAlpha(
        std::uint32_t codepoint,
        float norm_u,
        float norm_v) noexcept;
    [[nodiscard]] ImTextureID GetFallbackGlyphAtlasTexture() const noexcept {
        return GetFallbackGlyphAtlas1024();
    }
    [[nodiscard]] ImTextureID GetFallbackGlyphAtlasTextureAtomic() const noexcept {
        return static_cast<ImTextureID>(fallback_atlas_tex_atomic_.load(std::memory_order_acquire));
    }
    [[nodiscard]] std::uint32_t GetFallbackUploadedGlyphCountAtomic() const noexcept {
        return fallback_uploaded_glyph_count_.load(std::memory_order_acquire);
    }
    [[nodiscard]] FallbackGlyphDiagnostics GetFallbackGlyphDiagnostics() const noexcept;

private:
    static constexpr std::size_t kMaxRetiredBatches = 8u;

    // SRV 描述符堆完整绑定身份与槽位范围见证（防同址重建堆把旧堆描述符错还给新堆分配器）
    struct SrvHeapBindingIdentity {
        std::uintptr_t device_ptr{0u};
        std::uintptr_t srv_heap_ptr{0u};
        std::uint64_t  heap_generation{0u};
        std::uint64_t  cpu_base{0u};
        std::uint64_t  gpu_base{0u};
        std::uint32_t  descriptor_inc{0u};
        std::uint32_t  heap_capacity{64u};

        [[nodiscard]] constexpr bool Valid() const noexcept {
            return device_ptr != 0u &&
                   srv_heap_ptr != 0u &&
                   heap_generation != 0u &&
                   cpu_base != 0u &&
                   gpu_base != 0u &&
                   descriptor_inc != 0u &&
                   heap_capacity != 0u;
        }

        [[nodiscard]] constexpr bool MatchesLiveHeap(const SrvHeapBindingIdentity& live) const noexcept {
            return Valid() &&
                   live.Valid() &&
                   device_ptr == live.device_ptr &&
                   srv_heap_ptr == live.srv_heap_ptr &&
                   heap_generation == live.heap_generation &&
                   cpu_base == live.cpu_base &&
                   gpu_base == live.gpu_base &&
                   descriptor_inc == live.descriptor_inc &&
                   heap_capacity == live.heap_capacity;
        }

        [[nodiscard]] constexpr bool IsDescriptorInValidRange(
            std::uint64_t cpu_ptr,
            std::uint64_t gpu_ptr) const noexcept {
            if (!Valid() || cpu_ptr <= cpu_base || gpu_ptr <= gpu_base || descriptor_inc == 0u) {
                return false;
            }
            const std::uint64_t cpu_off = cpu_ptr - cpu_base;
            const std::uint64_t gpu_off = gpu_ptr - gpu_base;
            if ((cpu_off % descriptor_inc) != 0u || (gpu_off % descriptor_inc) != 0u) {
                return false;
            }
            const std::uint64_t cpu_slot = cpu_off / descriptor_inc;
            const std::uint64_t gpu_slot = gpu_off / descriptor_inc;
            return (cpu_slot == gpu_slot) && (cpu_slot >= 1u) && (cpu_slot < heap_capacity);
        }
    };

    // 单个已上传原生 D3D12 GPU 纹理的资源与多级 Mip SRV 描述符记录（卸载时逐级核对堆身份与范围后全量归还）
    struct NativeGpuTextureSlot {
        void*                  d3d12_resource{nullptr};         // ID3D12Resource*（单份含 Mip 0..3 显存资源）
        std::uint32_t          mip_count{0u};                   // 实际创建的 Mip 层数 (1 或 4)
        std::uint64_t          srv_cpu_ptr[kMaxMipSrvLevels]{}; // 各 Mip 级独立 SRV CPU 句柄 (0=Mip0, 1=Mip1, 2=Mip2)
        std::uint64_t          srv_gpu_ptr[kMaxMipSrvLevels]{}; // 各 Mip 级独立 SRV GPU 句柄
        SrvHeapBindingIdentity heap_identity{};                 // 分配该槽位时的堆身份见证
    };

    struct DynamicMicroMeshSlot {
        bool           has_custom{false};
        std::uint8_t   grid_w{0};
        std::uint8_t   grid_h{0};
        std::uint16_t  rect_count{0};
        BakedMicroRect rects[kMaxDynamicMicroRects]{};
    };

    // 飞行中未完成 GPU 传输批次保活结构（保活 UPLOAD 缓冲与命令列表直到 Fence 完成，杜绝 GPU Use-After-Free）
    struct InFlightUploadBatch {
        static constexpr std::size_t   kMaxBatchItems          = 8u;
        static constexpr std::uint32_t kFallbackSafePollFrames = 8u;
        std::uintptr_t device_ptr{0u};                   // 本批实际提交所用的 ID3D12Device*（严禁跨队列错认）
        std::uintptr_t queue_ptr{0u};                    // 本批实际提交所用的 ID3D12CommandQueue*
        std::uintptr_t srv_heap_ptr{0u};                 // 本批关联的 ID3D12DescriptorHeap*
        void*          upload_buffers[kMaxBatchItems]{}; // ID3D12Resource* (UPLOAD 堆临时缓冲)
        std::size_t    upload_buffer_count{0u};
        void*          cmd_allocator{nullptr};           // ID3D12CommandAllocator*
        void*          cmd_list{nullptr};                // ID3D12GraphicsCommandList*
        void*          fence{nullptr};                   // ID3D12Fence*
        std::uint64_t  fence_target_value{0u};
        std::uint32_t  fallback_frames_waited{0u};
        std::size_t    staged_slots[kMaxBatchItems]{};
        std::uint64_t  staged_gpu_ptrs[kMaxBatchItems][kMaxMipSrvLevels]{};
        std::size_t    staged_count{0u};
        std::uint32_t  staged_fallback_glyph_count{0u};
        std::uint32_t  staged_fallback_row_mask{0u};
        std::uint64_t  staged_dynamic_slot_mask{0u};
        bool           has_staged_fallback{false};
        bool           active{false};
    };

    // 设备/SRV 堆切换时暂未退休的旧 GPU 纹理与描述符延迟释放批次（8 槽固定队列 + 单复用 Fence，等 GPU Fence 退休后再释放）
    struct RetiredTextureBatch {
        bool                    active{false};
        SrvHeapBindingIdentity  heap_identity{};
        std::uintptr_t          queue_ptr{0u};
        void*                   srv_user_ctx{nullptr};
        HostFreeSrvDescriptorFn free_srv_fn{nullptr};
        std::size_t             held_srv_count{0u};
        void*                   retire_fence{nullptr}; // ID3D12Fence*（每批次仅 Signal 一次并持久轮询 GetCompletedValue）
        std::uint64_t           retire_fence_target{1u};
        bool                    retire_fence_signaled{false};
        InFlightUploadBatch     in_flight{};
        NativeGpuTextureSlot    slots[kSpriteSlotCount]{};
    };

    [[nodiscard]] SrvHeapBindingIdentity CaptureCurrentHeapIdentity(void* raw_dev, void* raw_heap) const noexcept;
    [[nodiscard]] SrvHeapBindingIdentity ProbeLiveHeapIdentity(void* raw_dev, void* raw_heap) const noexcept;
    void InvalidatePublicSrvHandles() noexcept;
    bool TryRetireSingleBatch(RetiredTextureBatch& batch, bool wait_blocking) noexcept;
    bool TryRetirePendingLedger(bool wait_blocking) noexcept;
    bool ParkUnretiredIntoPendingLedger(bool same_heap) noexcept;
    [[nodiscard]] bool DetectDeviceOrHeapSwitch(ImDrawList* draw_list, bool* out_transient_unready = nullptr) const noexcept;
    [[nodiscard]] bool AreOptionalMipsUploaded() const noexcept;
    [[nodiscard]] bool IsRetryCooldownElapsed() const noexcept;
    bool AdvanceAndCheckRetryCooldown() noexcept;
    void RecordUploadFailure(const char* stage) noexcept;
    void ResetUploadRetryBackoff() noexcept;

    bool PollInFlightUpload(bool wait_blocking) noexcept;
    [[nodiscard]] bool CanAllocateHostSrvSlot() const noexcept;
    [[nodiscard]] bool IsProtectedFontSlot0(std::uint64_t cpu_ptr, std::uint64_t gpu_ptr) const noexcept;
    bool RefreshNativeD3D12Context(
        HostD3D12ContextSnapshot& out_ctx,
        HostAllocSrvDescriptorFn& out_alloc_fn,
        HostFreeSrvDescriptorFn& out_free_fn) noexcept;
    bool UploadNativeTextureSlot(
        std::size_t slot,
        const std::uint8_t* rgba_pixels,
        std::uint32_t width,
        std::uint32_t height) noexcept;
    void TryLoadEmbeddedAssets(void* self_module = nullptr, ImDrawList* draw_list = nullptr) noexcept;

    // 后台一次性主图集 CPU 解压 + Lanczos Mip 预计算状态机（严禁在后台线程触碰任何 COM / ImGui 对象）
    enum class AsyncAtlasPrepState : std::uint8_t {
        Idle      = 0u,
        Preparing = 1u,
        Ready     = 2u,
        Failed    = 3u,
    };

    struct PreparedCpuAtlasItem {
        static constexpr std::uint32_t kMaxPrecomputedMips = 4u;
        void*         arena_mem{nullptr};
        std::size_t   arena_bytes{0u};
        std::uint32_t width{0u};
        std::uint32_t height{0u};
        std::uint32_t mip_count{0u};
        std::uint32_t mip_w[kMaxPrecomputedMips]{};
        std::uint32_t mip_h[kMaxPrecomputedMips]{};
        std::uint32_t row_bytes[kMaxPrecomputedMips]{};
        std::uint8_t* mip_ptrs[kMaxPrecomputedMips]{};
        bool          ready{false};
    };

    struct AsyncAtlasPrepContext {
        static constexpr std::size_t kIdxNativeIcons = 0u;
        static constexpr std::size_t kIdxEquip       = 1u;
        static constexpr std::size_t kAtlasCount     = 2u;

        std::atomic<std::uint8_t> state{static_cast<std::uint8_t>(AsyncAtlasPrepState::Idle)};
        std::atomic<bool>         cancel_requested{false};
        std::atomic<std::size_t>  staging_bytes{0u};
        void*                     thread_handle{nullptr}; // Win32 HANDLE (零 libwinpthread 依赖)
        void*                     self_module_hint{nullptr};
        std::uint8_t              requested_mask{0u};
        std::uint8_t              prepared_mask{0u};
        bool                      native_icons_from_rc{false};
        PreparedCpuAtlasItem      items[kAtlasCount]{};
    };

    static unsigned long __stdcall AsyncAtlasPrepThreadProc(void* param) noexcept;
    void ClearInFlightState() noexcept;
    void MarkInFlightActive() noexcept;
    bool StartAsyncAtlasPrep(void* self_module, std::uint8_t needed_mask) noexcept;
    void ReapFinishedAsyncPrepThreadNonBlocking() noexcept;
    void CancelAndJoinAsyncAtlasPrep() noexcept;
    void FreePreparedAtlasItem(std::size_t idx) noexcept;
    void FreeAllPreparedCpuAtlases() noexcept;
    void ReleaseUploadedPreparedCpuBuffers() noexcept;
    void MarkPublishedDynamicIconsForReupload() noexcept;
    void PublishCompletedDynamicIcons(std::uint64_t slot_mask) noexcept;
    void ShutdownDynamicIconWorkerAndCache() noexcept;

    bool                       initialized_{false};
    std::atomic<bool>          using_external_uploader_{false};
    std::atomic<bool>          native_d3d12_ready_{false};
    bool                       embedded_atlases_uploaded_{false};
    bool                       optional_mips_uploaded_{false};
    bool                       optional_backfill_blocked_by_slot0_{false};
    bool                       dynamic_cache_owned_{false};
    bool                       native_icons_from_rc_{false};
    std::atomic<bool>          gpu_hang_detected_{false};
    std::atomic<bool>          in_flight_active_atomic_{false};
    mutable std::uint32_t      heap_inplace_probe_frames_{0u};
    std::uint32_t              upload_fail_count_{0u};
    std::uint64_t              next_upload_retry_tick_ms_{0u};
    std::uint64_t              last_retry_poll_tick_ms_{0u};
    std::uint32_t              retry_skip_polls_remaining_{0u};
    std::size_t                last_failed_free_srv_slots_{0u};
    std::uint32_t              deferred_unsafe_release_count_{0u};
    std::uint32_t              blocking_wait_timeout_ms_{1200u};

    void*                      last_self_module_{nullptr};
    HostD3D12ContextProvider   d3d12_provider_{};
    void*                      bound_srv_user_ctx_{nullptr};
    HostAllocSrvDescriptorFn   bound_alloc_srv_fn_{nullptr};
    HostFreeSrvDescriptorFn    bound_free_srv_fn_{nullptr};
    std::uint64_t              bound_heap_start_cpu_{0u};
    std::uint64_t              bound_heap_start_gpu_{0u};
    std::uint32_t              bound_descriptor_inc_{0u};
    std::uint32_t              bound_heap_capacity_{64u};
    std::uint64_t              bound_heap_generation_{0u};
    std::uint64_t              bound_provider_heap_gen_{0u};
    std::uint64_t              next_heap_generation_{1u};
    const char*                last_upload_fail_stage_{"not_ready"};
    std::uintptr_t             bound_device_ptr_{0u};
    std::uintptr_t             bound_queue_ptr_{0u};
    std::uintptr_t             bound_srv_heap_ptr_{0u};

    HostCreateTextureRgbaFn    create_tex_fn_{nullptr};
    HostDestroyTextureFn       destroy_tex_fn_{nullptr};
    void*                      uploader_user_ctx_{nullptr};
    std::uint32_t              tex_epoch_{1u};
    std::size_t                allocated_srv_count_{0u};
    std::atomic<std::uint32_t> fallback_uploaded_glyph_count_{0u};
    std::atomic<std::uint32_t> fallback_uploaded_row_mask_{0u};
    std::atomic<bool>          fallback_last_upload_ok_{false};
    std::atomic<bool>          fallback_srv_allocated_{false};
    std::atomic<std::uint64_t> fallback_atlas_tex_atomic_{0u};

    mutable std::uint32_t                    last_applied_epoch_{0u};
    mutable const ui::SquadHudRenderer*      last_applied_squad_{nullptr};
    mutable const KillAndMarkersHudRenderer* last_applied_kill_{nullptr};

    AsyncAtlasPrepContext      async_prep_{};
    InFlightUploadBatch        in_flight_{};
    RetiredTextureBatch        retired_batches_[kMaxRetiredBatches]{};
    ImTextureID                gpu_textures_[kSpriteSlotCount]{};
    ImTextureID                gpu_mip_textures_[kSpriteSlotCount][kMaxMipSrvLevels]{};
    NativeGpuTextureSlot       native_slots_[kSpriteSlotCount]{};
    DynamicMicroMeshSlot       dynamic_meshes_[kSpriteSlotCount]{};
};

} // namespace icefeather::render

namespace icefeather {
using render::BakedMicroRect;
using render::D3D12TexManager;
using render::HostD3D12ContextProvider;
using render::HostD3D12ContextSnapshot;
using render::HudIconAtlasSource;
using render::HudIconLookupCategory;
using render::HudSpriteId;
using render::ResolvedHudIconRef;
using render::TacticalIconId;
} // namespace icefeather

#endif // ICEFEATHER_RENDER_D3D12_TEX_MANAGER_HPP_
