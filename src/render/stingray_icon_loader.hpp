#pragma once
#ifndef ICEFEATHER_RENDER_STINGRAY_ICON_LOADER_HPP_
#define ICEFEATHER_RENDER_STINGRAY_ICON_LOADER_HPP_

// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: src/render/stingray_icon_loader.hpp
// 模块: 纯 C++20 零外部依赖只读 Stingray / Slim NXA (DSAR+DSAA) 原生图标自动解包引擎
//
// 核心特性:
//   1. 严格只读文件访问: 仅调用 Win32 CreateFileW(GENERIC_READ, FILE_SHARE_READ|WRITE|DELETE)，
//      绝不写入或锁定任何游戏目录文件；零第三方依赖、零 <thread>/<mutex> (纯 SRWLOCK)。
//   2. 完整双层容器支持:
//      - 新版 Slim NXA: bundles.nxa (DSAR v3.1 + 内联安全 LZ4 块解压) -> DSAA v1.1 虚拟目录
//        与 chunk 映射表，按需 LRU 缓存最多 4 个 bundles.NN.nxa 只读句柄；
//      - 散装基础归档与 .patch_N 补丁归档: 按整数 N 降序严格覆盖基础归档与 NXA 内容。
//   3. 两阶段惰性索引:
//      - Phase 1 (<2 ms): 优先索引 4 大 UI 归档 (033fd51c / 6a3eecfddce28fe8 / 07f10cad / 007e093c)
//        及其补丁与全部散装文件；
//      - Phase 2 (按需): 当未来新版本出现未知哈希时，扫描其余 DSAA 归档头（按类型表跳过无
//        .material/.texture 归档）。
//   4. 端到端零误差贴图解码:
//      - .material (0xEAC0B497876ADEDF) 解析 +0x40 num_textures / +0x80 parent_shader /
//        +0x88 slot[N] & tex[N]，匹配 0x3AA8B87E ("diffuse_map")；
//      - .texture (0xCD4238C6A0C69E32) 解析 +0xC0 DDS+DX10 头，自动判定 Mip0 位于 .stream
//        或 .gpu_resources，支持 BC1(71/72) / BC3(77/78) / RGBA8(28/29) / BC4(80) 解块；
//      - 自动区分 033fd51c 武器/手雷 (min(R,G) 剥离蓝边) 与 6a3e 背包/战备 (max(R,G) 合并双通道)，
//        执行自适应外框去灰底噪点与紧包围盒裁剪，输出纯白 (255,255,255,A) RGBA8。
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <vector>

namespace icefeather::render {

// 解码并提纯后的纯白 RGBA8 原生图标（紧包围盒裁剪，透明像素 RGB 仍保持 255 防采样黑边）
struct DecodedNativeIconRgba {
    std::uint32_t width{0};
    std::uint32_t height{0};
    bool used_max_channel{false};
    std::vector<std::uint8_t> rgba;
};

// 只读索引与运行状态统计（供诊断日志与单测校验）
struct StingrayIconLoaderStats {
    std::uint32_t dsaa_virtual_files{0};
    std::uint32_t phase1_archives_indexed{0};
    std::uint32_t phase2_archives_indexed{0};
    std::uint32_t indexed_materials{0};
    std::uint32_t indexed_textures{0};
    bool has_nxa_bundle{false};
    bool phase1_done{false};
    bool phase2_done{false};
};

class StingrayIconLoader {
public:
    static constexpr std::uint64_t kTypeHashTexture = 0xCD4238C6A0C69E32ULL;
    static constexpr std::uint64_t kTypeHashMaterial = 0xEAC0B497876ADEDFULL;
    static constexpr std::uint32_t kSlotDiffuseMap = 0x3AA8B87Eu;
    static constexpr std::uint32_t kShaderGuiShadowAlpha = 0x5F8113D2u;
    static constexpr std::uint32_t kShaderStratagemIcon = 0x3461FF0Du;

    StingrayIconLoader() noexcept;
    ~StingrayIconLoader() noexcept;

    StingrayIconLoader(const StingrayIconLoader&) = delete;
    StingrayIconLoader& operator=(const StingrayIconLoader&) = delete;
    StingrayIconLoader(StingrayIconLoader&&) = delete;
    StingrayIconLoader& operator=(StingrayIconLoader&&) = delete;

    // 显式初始化游戏 data 目录路径（支持单测传入合成目录）
    bool InitializeDataDir(const wchar_t* data_dir) noexcept;

    // 自动从主模块可执行路径向上探测 <game_root>\data 目录并初始化
    bool InitializeFromProcessPath() noexcept;

    // Phase 1: 索引 4 大核心 UI 归档及全部散装基础/.patch_N 归档
    bool EnsurePhase1Indexed() noexcept;

    // Phase 2: 按需全量扫描其余 DSAA 虚拟归档头（自动跳过无材质/纹理的归档）
    bool EnsurePhase2Indexed() noexcept;

    // 按 64 位资源哈希（材质或纹理）提取并提纯为纯白 RGBA8 紧包围盒图标
    bool ExtractIconByHash(
        std::uint64_t hash,
        bool is_backpack_hint,
        DecodedNativeIconRgba& out_icon,
        bool allow_phase2 = true) noexcept;

    // 按 64 位资源哈希提取未裁剪原始解码 Mip0 RGBA8（供像素零误差核验与扩展用途）
    bool ExtractRawTextureByHash(
        std::uint64_t hash,
        std::uint32_t& out_width,
        std::uint32_t& out_height,
        std::uint32_t& out_dxgi_format,
        std::uint32_t& out_parent_shader,
        std::vector<std::uint8_t>& out_rgba,
        bool allow_phase2 = true) noexcept;

    // 线程安全关闭所有已打开的只读文件句柄（如卸载前或空闲回收时调用）
    void CloseAllHandles() noexcept;

    // 清空全部索引、块缓存并关闭所有句柄
    void Reset() noexcept;

    // 只读状态查询
    bool IsInitialized() const noexcept;
    StingrayIconLoaderStats GetStats() const noexcept;

    // ---- 独立纯函数原语（零状态，便于单测直接覆盖边界与精度） ----

    // 安全 Raw LZ4 Block 解压（严格越界保护，支持重叠匹配复制）
    static bool Lz4DecompressBlock(
        const std::uint8_t* src,
        std::size_t src_size,
        std::uint8_t* dst,
        std::size_t expected_dst_size) noexcept;

    // BC1 (DXGI 71/72) 截断整数插值解块 -> RGBA8
    static bool DecodeBc1ToRgba8(
        const std::uint8_t* src,
        std::size_t src_size,
        std::uint32_t width,
        std::uint32_t height,
        std::vector<std::uint8_t>& out_rgba) noexcept;

    // BC3 (DXGI 77/78) 截断整数插值解块 -> RGBA8
    static bool DecodeBc3ToRgba8(
        const std::uint8_t* src,
        std::size_t src_size,
        std::uint32_t width,
        std::uint32_t height,
        std::vector<std::uint8_t>& out_rgba) noexcept;

    // BC4 (DXGI 80) 单通道截断整数插值解块 -> 灰阶 RGBA8
    static bool DecodeBc4ToRgba8(
        const std::uint8_t* src,
        std::size_t src_size,
        std::uint32_t width,
        std::uint32_t height,
        std::vector<std::uint8_t>& out_rgba) noexcept;

    // 双通道纯白 Alpha 提纯 + 自适应外框去灰底 + 紧包围盒裁剪
    static bool PostProcessToWhiteIconRgba(
        const std::uint8_t* raw_rgba,
        std::uint32_t width,
        std::uint32_t height,
        std::uint32_t dxgi_format,
        std::uint32_t parent_shader_thinhash,
        bool is_backpack_hint,
        DecodedNativeIconRgba& out_icon) noexcept;

private:
    struct Impl;
    Impl* impl_{nullptr};
};

} // namespace icefeather::render

#endif // ICEFEATHER_RENDER_STINGRAY_ICON_LOADER_HPP_
