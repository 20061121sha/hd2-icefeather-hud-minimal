#pragma once
#ifndef ICEFEATHER_RENDER_HUD_DRAW_HELPERS_HPP_
#define ICEFEATHER_RENDER_HUD_DRAW_HELPERS_HPP_

// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: src/render/hud_draw_helpers.hpp
// 模块: D3D12 全屏 ImDrawList 高性能战术绘图原语、3D 投影、HDR 与跨 DLL 堆安全底座
//
// 核心安全承诺与性能指标:
//   1. 零堆分配 (Zero Heap Allocation): 所有绘图函数在渲染线程全程仅使用栈上定长数组，
//      绝不构造 std::string / std::vector 或触发动态内存分配。
//   2. 跨 DLL 堆同源锁: 提供 EnsureProcessHeapAllocatorBound() 将插件侧 Dear ImGui
//      分配器统一对齐至 Windows 进程默认堆 (::GetProcessHeap())，彻底杜绝 PrimReserve
//      跨模块扩容释放旧缓冲区时的 CRT 堆不匹配问题。
//   3. 跨 DLL GImGui 零依赖: 插件绝不解引用可能为空的本地 GImGui 全局上下文，所有字形度量
//      与纯白像素 UV 均直接读取宿主传入的 draw_list->_Data。
//   4. 100% 防 NaN / Inf / 除零 / 栈泄漏: 所有坐标写入前均经过有限性净化与范围钳制，
//      裁剪区统一由 ScopedClipRect RAII 严格配对。
// ============================================================================

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#if __has_include("third_party/imgui/imgui.h")
#include "third_party/imgui/imgui.h"
#elif __has_include("imgui.h")
#include "imgui.h"
#else
#error "Dear ImGui 1.91 header (imgui.h) not found"
#endif

#if __has_include("third_party/imgui/imgui_internal.h")
#include "third_party/imgui/imgui_internal.h"
#elif __has_include("imgui_internal.h")
#include "imgui_internal.h"
#else
#error "Dear ImGui 1.91 internal header (imgui_internal.h) not found"
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace icefeather::render {

// ============================================================================
// 1. 数学常量与 100% 防 NaN / Inf 数值净化工具
// ============================================================================
inline constexpr float kPi          = 3.14159265358979323846f;
inline constexpr float kTwoPi       = 6.28318530717958647692f;
inline constexpr float kHalfPi      = 1.57079632679489661923f;
inline constexpr float kCoordLimit  = 32768.0f; // 安全屏幕坐标上下界，防止极端投影溢出光栅化器

[[nodiscard]] inline bool IsFiniteFloat(float v) noexcept {
    return std::isfinite(v);
}

[[nodiscard]] inline float SafeFinite(float v, float fallback = 0.0f) noexcept {
    return std::isfinite(v) ? v : fallback;
}

[[nodiscard]] inline float SafeClamp(float v, float lo, float hi) noexcept {
    if (!std::isfinite(v)) return lo;
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

[[nodiscard]] inline float Clamp01(float v) noexcept {
    return SafeClamp(v, 0.0f, 1.0f);
}

// 安全比例计算：当分母 <= 0 或含 NaN/Inf 时恒返回 0.0f，绝不产生除零 NaN
[[nodiscard]] inline float SafeRatio(float num, float den) noexcept {
    if (!std::isfinite(num) || !std::isfinite(den) || den <= 1e-6f) {
        return 0.0f;
    }
    return Clamp01(num / den);
}

// 净化写入 ImDrawList 的二维坐标，保证 100% 有限且处于合理光栅化范围内
[[nodiscard]] inline ImVec2 SafePos(float x, float y) noexcept {
    return ImVec2(
        SafeClamp(x, -kCoordLimit, kCoordLimit),
        SafeClamp(y, -kCoordLimit, kCoordLimit));
}

[[nodiscard]] inline ImVec2 SafePos(const ImVec2& p) noexcept {
    return SafePos(p.x, p.y);
}

// 规范化矩形对角点，确保 min <= max 且不含 NaN
inline void SanitizeRect(ImVec2& out_min, ImVec2& out_max, const ImVec2& in_a, const ImVec2& in_b) noexcept {
    const float x0 = SafeClamp(in_a.x, -kCoordLimit, kCoordLimit);
    const float y0 = SafeClamp(in_a.y, -kCoordLimit, kCoordLimit);
    const float x1 = SafeClamp(in_b.x, -kCoordLimit, kCoordLimit);
    const float y1 = SafeClamp(in_b.y, -kCoordLimit, kCoordLimit);
    out_min = ImVec2((x0 < x1) ? x0 : x1, (y0 < y1) ? y0 : y1);
    out_max = ImVec2((x0 < x1) ? x1 : x0, (y0 < y1) ? y1 : y0);
}

// ============================================================================
// 1.5 整数像素网格吸附与多级锐利 Mip SRV 自动选择器
//   在宿主静态采样器固定 MinLOD=0 / MaxLOD=0 的场景下，按源图块与屏幕目标框缩比
//   自动切换独立 MostDetailedMip SRV，并对齐整数像素消除半像素发虚。
// ============================================================================

[[nodiscard]] inline float SnapPixelCoord(float v) noexcept {
    if (!std::isfinite(v)) {
        return 0.0f;
    }
    const float clamped = SafeClamp(v, -kCoordLimit, kCoordLimit);
    return std::floor(clamped + 0.5f);
}

inline void SnapPixelRect(float& x0, float& y0, float& x1, float& y1) noexcept {
    const float orig_w = (std::isfinite(x0) && std::isfinite(x1)) ? (x1 - x0) : 0.0f;
    const float orig_h = (std::isfinite(y0) && std::isfinite(y1)) ? (y1 - y0) : 0.0f;
    const float sx0    = SnapPixelCoord(x0);
    const float sy0    = SnapPixelCoord(y0);
    float       sx1    = SnapPixelCoord(x1);
    float       sy1    = SnapPixelCoord(y1);
    if (orig_w > 0.0f && sx1 <= sx0) {
        sx1 = sx0 + 1.0f;
    }
    if (orig_h > 0.0f && sy1 <= sy0) {
        sy1 = sy0 + 1.0f;
    }
    x0 = sx0;
    y0 = sy0;
    x1 = sx1;
    y1 = sy1;
}

[[nodiscard]] inline ImTextureID SelectSharpMipTexture(
    ImTextureID mip0,
    ImTextureID mip1,
    ImTextureID mip2,
    float src_w,
    float src_h,
    float dst_w,
    float dst_h) noexcept {
    if (!std::isfinite(src_w) || !std::isfinite(src_h) ||
        !std::isfinite(dst_w) || !std::isfinite(dst_h) ||
        src_w <= 1e-4f || src_h <= 1e-4f ||
        dst_w <= 1e-4f || dst_h <= 1e-4f) {
        return mip0;
    }
    const float sx    = src_w / dst_w;
    const float sy    = src_h / dst_h;
    const float scale = (sx < sy) ? sx : sy;
    if (!std::isfinite(scale)) {
        return mip0;
    }
    // 严格遵守 Nyquist 无放大铁律：仅当目标缩比 >= 2^mip（即选定 Mip 纹素密度恒 >= 1.0 texel/px）时才切入下一级，
    // 彻底杜绝 1.75..1.99x 反向放大 Mip1 或 3.20..3.99x 反向放大 Mip2 造成的画面发糊！
    if (scale >= 4.0f && mip2 != ImTextureID{0}) {
        return mip2;
    }
    if (scale >= 2.0f && mip1 != ImTextureID{0}) {
        return mip1;
    }
    return mip0;
}

// ============================================================================
// 2. 跨 DLL 堆安全绑定与 ImDrawList 状态守卫
// ============================================================================
namespace detail {

#if defined(_WIN32)
inline void* ProcessHeapAllocFn(std::size_t sz, void* /*user_data*/) noexcept {
    const HANDLE hHeap = ::GetProcessHeap();
    if (!hHeap) return nullptr;
    return ::HeapAlloc(hHeap, 0, (sz > 0) ? sz : 1u);
}

inline void ProcessHeapFreeFn(void* ptr, void* /*user_data*/) noexcept {
    if (!ptr) return;
    const HANDLE hHeap = ::GetProcessHeap();
    if (hHeap) {
        ::HeapFree(hHeap, 0, ptr);
    }
}
#endif

inline std::atomic<bool>& HeapBoundFlag() noexcept {
    static std::atomic<bool> s_bound{false};
    return s_bound;
}

} // namespace detail

// 将当前模块内静态链接的 Dear ImGui 分配器绑定到 Windows 进程默认堆 (GetProcessHeap)，
// 确保与宿主跨 DLL 共享 ImDrawList 扩容时的内存分配器同源安全。
inline void EnsureProcessHeapAllocatorBound() noexcept {
#if defined(_WIN32)
    auto& flag = detail::HeapBoundFlag();
    if (!flag.load(std::memory_order_relaxed)) {
        bool expected = false;
        if (flag.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
            ImGui::SetAllocatorFunctions(&detail::ProcessHeapAllocFn, &detail::ProcessHeapFreeFn, nullptr);
        }
    }
#endif
}

// 检查当前 DrawList 是否可安全追加指定数量的顶点：
// 仅当使用 16-bit ImDrawIdx 且未开启 ImDrawListFlags_AllowVtxOffset 时，累计顶点数才受限于 16-bit 单段上限；
// 开启 AllowVtxOffset 或使用 32-bit 索引时避免假阳性截断（保留 64 顶点安全余量防止单批回绕）。
[[nodiscard]] inline bool CanSafelyAppendVertices(const ImDrawList* dl, int add_vtx_count) noexcept {
    if (!dl || add_vtx_count <= 0) {
        return false;
    }
    constexpr std::uint64_t kMaxSafe16BitIdx = 65472ull; // 65536 - 64 安全预留
    const auto add_u64 = static_cast<std::uint64_t>(add_vtx_count);
    if constexpr (sizeof(ImDrawIdx) == 2u) {
        if ((dl->Flags & ImDrawListFlags_AllowVtxOffset) == 0) {
            return (static_cast<std::uint64_t>(dl->_VtxCurrentIdx) + add_u64) <= kMaxSafe16BitIdx;
        }
        return add_u64 <= kMaxSafe16BitIdx;
    } else {
        return true;
    }
}

// 获取当前 DrawList 的纯白像素 UV（跨 DLL 安全，不访问 GImGui）
[[nodiscard]] inline ImVec2 GetWhitePixelUv(const ImDrawList* dl) noexcept {
    if (dl && dl->_Data) {
        return SafePos(dl->_Data->TexUvWhitePixel);
    }
    return ImVec2(0.0f, 0.0f);
}

// RAII 裁剪区守卫：构造时压栈，析构时自动弹栈，100% 保证 _ClipRectStack 栈平衡
class ScopedClipRect {
public:
    ScopedClipRect(ImDrawList* dl, const ImVec2& clip_min, const ImVec2& clip_max, bool intersect_with_current = true) noexcept
        : dl_(dl), active_(false) {
        if (dl_) {
            ImVec2 cmin{}, cmax{};
            SanitizeRect(cmin, cmax, clip_min, clip_max);
            dl_->PushClipRect(cmin, cmax, intersect_with_current);
            active_ = true;
        }
    }

    ~ScopedClipRect() noexcept {
        if (active_ && dl_) {
            dl_->PopClipRect();
        }
    }

    ScopedClipRect(const ScopedClipRect&) = delete;
    ScopedClipRect& operator=(const ScopedClipRect&) = delete;

private:
    ImDrawList* dl_;
    bool        active_;
};

// RAII 纹理栈守卫：保证 PushTextureID / PopTextureID 100% 严格配对
class ScopedTextureId {
public:
    ScopedTextureId(ImDrawList* dl, ImTextureID tex_id) noexcept
        : dl_(dl), active_(false) {
        if (dl_ && tex_id != static_cast<ImTextureID>(0)) {
            dl_->PushTextureID(tex_id);
            active_ = true;
        }
    }

    ~ScopedTextureId() noexcept {
        if (active_ && dl_) {
            dl_->PopTextureID();
        }
    }

    ScopedTextureId(const ScopedTextureId&) = delete;
    ScopedTextureId& operator=(const ScopedTextureId&) = delete;

private:
    ImDrawList* dl_;
    bool        active_;
};

// ============================================================================
// 3. 分辨率自适应缩放上下文 (1080p 标准设计基准 / 兼容 1440p)
// ============================================================================
struct HudScaleContext {
    float viewport_w{1920.0f}; // 当前视口宽度
    float viewport_h{1080.0f}; // 当前视口高度
    float dpi_scale{1.0f};     // 纯分辨率基准缩放 (viewport_h / 1080.0f)
    float ui_scale{1.0f};      // 综合用户倍率后的最终缩放 (dpi_scale * user_scale)

    // 将 1080p 设计像素映射为当前分辨率浮点长度
    [[nodiscard]] float Px(float design_px) const noexcept {
        return SafeFinite(design_px, 0.0f) * ui_scale;
    }

    // 像素级对齐取整（用于直线边框与字号起点，消除亚像素发虚）
    [[nodiscard]] float Snap(float design_px) const noexcept {
        return std::floor(Px(design_px) + 0.5f);
    }
};

[[nodiscard]] inline float ComputeResolutionScale(
    float display_w,
    float display_h,
    float user_scale = 1.0f,
    float design_base_h = 1080.0f) noexcept {
    (void)display_w;
    const float safe_h    = SafeClamp(display_h, 360.0f, 8640.0f);
    const float safe_base = (std::isfinite(design_base_h) && design_base_h > 100.0f) ? design_base_h : 1080.0f;
    const float safe_user = SafeClamp(user_scale, 0.25f, 4.0f);
    return (safe_h / safe_base) * safe_user;
}

[[nodiscard]] inline HudScaleContext MakeScaleContext(
    float display_w,
    float display_h,
    float user_scale = 1.0f) noexcept {
    HudScaleContext ctx{};
    ctx.viewport_w = SafeClamp(display_w, 480.0f, 15360.0f);
    ctx.viewport_h = SafeClamp(display_h, 360.0f, 8640.0f);
    ctx.dpi_scale  = ctx.viewport_h / 1080.0f;
    ctx.ui_scale   = ctx.dpi_scale * SafeClamp(user_scale, 0.25f, 4.0f);
    return ctx;
}

// ============================================================================
// 4. 冰羽绫纱 × 超级地球战术色板与 HDR 色彩空间转换
// ============================================================================
[[nodiscard]] constexpr ImU32 MakeCol32(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a = 255u) noexcept {
    return IM_COL32(r, g, b, a);
}

[[nodiscard]] inline ImU32 ScaleAlpha(ImU32 col, float alpha_mul) noexcept {
    const float m = Clamp01(alpha_mul);
    const std::uint32_t a = (col >> IM_COL32_A_SHIFT) & 0xFFu;
    const auto na = static_cast<std::uint32_t>(static_cast<float>(a) * m + 0.5f);
    return (col & ~(0xFFu << IM_COL32_A_SHIFT)) | ((na > 255u ? 255u : na) << IM_COL32_A_SHIFT);
}

[[nodiscard]] inline ImU32 WithAlpha(ImU32 col, std::uint8_t alpha_u8) noexcept {
    return (col & ~(0xFFu << IM_COL32_A_SHIFT)) | (static_cast<std::uint32_t>(alpha_u8) << IM_COL32_A_SHIFT);
}

[[nodiscard]] inline ImU32 LerpColorU32(ImU32 c0, ImU32 c1, float t) noexcept {
    const float k = Clamp01(t);
    const float r0 = static_cast<float>((c0 >> IM_COL32_R_SHIFT) & 0xFFu);
    const float g0 = static_cast<float>((c0 >> IM_COL32_G_SHIFT) & 0xFFu);
    const float b0 = static_cast<float>((c0 >> IM_COL32_B_SHIFT) & 0xFFu);
    const float a0 = static_cast<float>((c0 >> IM_COL32_A_SHIFT) & 0xFFu);

    const float r1 = static_cast<float>((c1 >> IM_COL32_R_SHIFT) & 0xFFu);
    const float g1 = static_cast<float>((c1 >> IM_COL32_G_SHIFT) & 0xFFu);
    const float b1 = static_cast<float>((c1 >> IM_COL32_B_SHIFT) & 0xFFu);
    const float a1 = static_cast<float>((c1 >> IM_COL32_A_SHIFT) & 0xFFu);

    return IM_COL32(
        static_cast<int>(r0 + (r1 - r0) * k + 0.5f),
        static_cast<int>(g0 + (g1 - g0) * k + 0.5f),
        static_cast<int>(b0 + (b1 - b0) * k + 0.5f),
        static_cast<int>(a0 + (a1 - a0) * k + 0.5f));
}

namespace palette {
// 中性战术毛玻璃层级底色
inline constexpr ImU32 kPanelDeep    = IM_COL32(11, 15, 22, 224);  // 切角主面板深色底
inline constexpr ImU32 kPanelTop     = IM_COL32(22, 30, 42, 220);  // 顶部微毛玻璃渐变亮底
inline constexpr ImU32 kWellBg       = IM_COL32(8, 11, 16, 200);   // 进度条凹槽底色
inline constexpr ImU32 kBorderSubtle = IM_COL32(190, 225, 255, 42);// 冰羽半透明细高光描边
inline constexpr ImU32 kBorderStrong = IM_COL32(140, 215, 255, 96);// 强化冰晶描边

// 主题强调色
inline constexpr ImU32 kGold         = IM_COL32(255, 227, 13, 255); // 超级地球潜兵金 (#FFE30D)
inline constexpr ImU32 kGoldDim      = IM_COL32(185, 162, 18, 255); // 暗金装饰
inline constexpr ImU32 kIceCyan      = IM_COL32(92, 225, 255, 255); // 冰羽绫纱主题冰晶青
inline constexpr ImU32 kIceFrost     = IM_COL32(225, 246, 255, 255);// 冰羽霜白高光
inline constexpr ImU32 kShieldBlue   = IM_COL32(72, 208, 255, 255); // SH-32 能量护盾亮蓝
inline constexpr ImU32 kOkGreen      = IM_COL32(68, 228, 148, 255); // 安全/满载翠绿
inline constexpr ImU32 kWarnAmber    = IM_COL32(255, 172, 36, 255); // 警戒琥珀橙
inline constexpr ImU32 kDangerRed    = IM_COL32(255, 68, 76, 255);  // 濒死/贴脸危险红
inline constexpr ImU32 kEmptyCrimson = IM_COL32(235, 58, 66, 255);  // 空弹武器警告暗红

// 文本层级
inline constexpr ImU32 kTextPrimary  = IM_COL32(244, 247, 252, 255);// 一级高亮正文
inline constexpr ImU32 kTextSecondary= IM_COL32(174, 186, 204, 255);// 二级辅助文字
inline constexpr ImU32 kTextMuted    = IM_COL32(112, 124, 142, 255);// 三级静默标签
inline constexpr ImU32 kShadowHard   = IM_COL32(4, 6, 10, 230);     // 硬朗战术文字阴影

// Helldivers 2 标准 P1~P4 小队潜兵槽位识别色 (橙 / 蓝 / 粉紫 / 绿)
inline constexpr ImU32 kSquadP1      = IM_COL32(255, 155, 36, 255); // P1 队长橙
inline constexpr ImU32 kSquadP2      = IM_COL32(66, 178, 255, 255); // P2 战术蓝
inline constexpr ImU32 kSquadP3      = IM_COL32(242, 106, 255, 255);// P3 灵动粉紫
inline constexpr ImU32 kSquadP4      = IM_COL32(92, 232, 104, 255); // P4 支援翠绿
} // namespace palette

[[nodiscard]] inline ImU32 GetPlayerSlotColor(int slot_index, float alpha = 1.0f) noexcept {
    ImU32 base = palette::kSquadP1;
    switch (slot_index & 3) {
        case 0: base = palette::kSquadP1; break;
        case 1: base = palette::kSquadP2; break;
        case 2: base = palette::kSquadP3; break;
        case 3: base = palette::kSquadP4; break;
    }
    return ScaleAlpha(base, alpha);
}

// HDR 输出色彩空间枚举与转换辅助
enum class HdrOutputMode : std::uint8_t {
    Srgb8       = 0, // SDR R8G8B8A8_UNORM
    ScRgbLinear = 1, // Windows HDR R16G16B16A16_FLOAT (1.0 = 80 nits)
    Hdr10Pq     = 2, // HDR10 ST.2084 PQ R10G10B10A2_UNORM (Rec.2020)
};

[[nodiscard]] constexpr HdrOutputMode DetectHdrOutputMode(int dxgi_format, bool is_pq_2020 = false) noexcept {
    return (dxgi_format == 10) ? HdrOutputMode::ScRgbLinear
         : (dxgi_format == 24 && is_pq_2020) ? HdrOutputMode::Hdr10Pq
         : HdrOutputMode::Srgb8;
}

[[nodiscard]] inline float SrgbChannelToLinear(float c) noexcept {
    const float v = Clamp01(c);
    return (v <= 0.04045f) ? (v / 12.92f) : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

// 针对用户配置的 text_opacity > 1.0f（例如 1.0~1.5 HDR/高光提亮模式），安全提升暗色饱和与不透明度而不溢出 8-bit ImU32
[[nodiscard]] inline ImU32 BoostReadabilityColor(ImU32 col, float clarity_gain = 1.0f) noexcept {
    const float g = SafeClamp(clarity_gain, 0.0f, 2.0f);
    if (g <= 1.0f) {
        return ScaleAlpha(col, g);
    }
    const float boost = (g - 1.0f) * 0.35f;
    const auto lift = [boost](std::uint32_t ch) noexcept -> int {
        const float f = static_cast<float>(ch) + (255.0f - static_cast<float>(ch)) * boost;
        return static_cast<int>(SafeClamp(f + 0.5f, 0.0f, 255.0f));
    };
    return IM_COL32(
        lift((col >> IM_COL32_R_SHIFT) & 0xFFu),
        lift((col >> IM_COL32_G_SHIFT) & 0xFFu),
        lift((col >> IM_COL32_B_SHIFT) & 0xFFu),
        static_cast<int>((col >> IM_COL32_A_SHIFT) & 0xFFu));
}

// ============================================================================
// 5. UTF-8 边界安全截断、缺字检测与动态缺字图集 (FallbackGlyphAtlas) 无缝绘制
// ============================================================================

// 动态缺字图集 (1024x1024, 32x32=1024 格, 每格 32x32 含 2px 留白 / 28x28 有效区) 归一化度量项
struct FallbackGlyphEntry {
    bool          valid{false};
    bool          gpu_uploaded{false};
    bool          is_synthetic{false};
    std::uint16_t cell_index{0u};
    std::uint32_t codepoint{0u};
    float         u0{0.0f};
    float         v0{0.0f};
    float         u1{0.0f};
    float         v1{0.0f};
    float         offset_x{0.0f};
    float         offset_y{0.0f};
    float         width{0.0f};
    float         height{0.0f};
    float         advance_x{1.0f};
};

// 离线无 GPU SRV 时基于 CPU 光栅化位图的二维贪心微矩形游程（相对于字形紧致包围盒 [0..box_w, 0..box_h]）
struct FallbackGlyphMicroRun {
    std::uint8_t x{0u};
    std::uint8_t y{0u};
    std::uint8_t w{0u};
    std::uint8_t h{0u};
    std::uint8_t a{0u};
};

namespace detail {
// 由 src/render/d3d12_tex_manager.cpp 实现的动态缺字图集桥接接口（零循环头文件依赖）
[[nodiscard]] const FallbackGlyphEntry* BridgeEnsureFallbackGlyph(std::uint32_t codepoint) noexcept;
[[nodiscard]] ImTextureID BridgeGetFallbackGlyphAtlasTexture(std::uint16_t cell_index) noexcept;
[[nodiscard]] const FallbackGlyphMicroRun* BridgeGetFallbackGlyphMicroRuns(
    std::uint16_t cell_index,
    std::uint16_t& out_count,
    std::uint8_t& out_box_w,
    std::uint8_t& out_box_h) noexcept;
} // namespace detail

// 严格校验并解码单个 UTF-8 码点 (1..4 字节)：
//   - 若到达末尾或遇到 '\0' 返回 0u；
//   - 若遇到残缺尾字节、非法前导字节、过长编码、UTF-16 代理项 (0xD800..0xDFFF) 或 > 0x10FFFF，
//     安全跳过异常首字节并返回 0xFFFDu（绝不死循环，调用方自动忽略或过滤 0xFFFDu）。
[[nodiscard]] inline std::uint32_t DecodeNextUtf8Cp(const char*& p, const char* end) noexcept {
    if (!p || (end && p >= end) || *p == '\0') {
        return 0u;
    }
    const auto b0 = static_cast<unsigned char>(*p);
    if (b0 < 0x80u) {
        ++p;
        if (b0 < 0x20u && b0 != '\t' && b0 != '\n' && b0 != '\r') {
            return 0xFFFDu;
        }
        return static_cast<std::uint32_t>(b0);
    }

    std::size_t   seq_len = 0u;
    std::uint32_t cp      = 0u;
    std::uint32_t min_cp  = 0u;
    if ((b0 & 0xE0u) == 0xC0u) {
        seq_len = 2u;
        cp      = b0 & 0x1Fu;
        min_cp  = 0x80u;
    } else if ((b0 & 0xF0u) == 0xE0u) {
        seq_len = 3u;
        cp      = b0 & 0x0Fu;
        min_cp  = 0x800u;
    } else if ((b0 & 0xF8u) == 0xF0u) {
        seq_len = 4u;
        cp      = b0 & 0x07u;
        min_cp  = 0x10000u;
    } else {
        ++p;
        return 0xFFFDu;
    }

    if (end && static_cast<std::size_t>(end - p) < seq_len) {
        p = end;
        return 0xFFFDu;
    }
    for (std::size_t k = 1u; k < seq_len; ++k) {
        const auto cb = static_cast<unsigned char>(p[k]);
        if (cb == 0u || (cb & 0xC0u) != 0x80u) {
            ++p;
            return 0xFFFDu;
        }
        cp = (cp << 6u) | static_cast<std::uint32_t>(cb & 0x3Fu);
    }
    p += seq_len;
    if (cp < min_cp || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        return 0xFFFDu;
    }
    return cp;
}

[[nodiscard]] inline std::uint32_t DecodeNextUtf8(const char*& p, const char* end) noexcept {
    return DecodeNextUtf8Cp(p, end);
}

// 原地清洗定长 UTF-8 缓冲区：
//   - 自动剥离末尾被截断的半个多字节汉字（如 "冰羽\xE7\xBB" -> "冰羽"）；
//   - 自动剔除中间非法字节、过长编码、代理对半字与非法控制字符 (< 0x20 除 \t/\n)，100% 保证 NUL 结尾。
inline std::size_t SanitizeUtf8InPlace(char* buf, std::size_t cap) noexcept {
    if (!buf || cap == 0u) {
        return 0u;
    }
    const std::size_t max_in = cap - 1u;
    std::size_t       r      = 0u;
    std::size_t       w      = 0u;
    while (r < max_in && buf[r] != '\0') {
        const auto b0 = static_cast<unsigned char>(buf[r]);
        if (b0 < 0x80u) {
            if (b0 >= 0x20u || b0 == '\t' || b0 == '\n') {
                buf[w++] = static_cast<char>(b0);
            }
            ++r;
            continue;
        }
        std::size_t   seq_len = 0u;
        std::uint32_t cp      = 0u;
        std::uint32_t min_cp  = 0u;
        if ((b0 & 0xE0u) == 0xC0u) {
            seq_len = 2u; cp = b0 & 0x1Fu; min_cp = 0x80u;
        } else if ((b0 & 0xF0u) == 0xE0u) {
            seq_len = 3u; cp = b0 & 0x0Fu; min_cp = 0x800u;
        } else if ((b0 & 0xF8u) == 0xF0u) {
            seq_len = 4u; cp = b0 & 0x07u; min_cp = 0x10000u;
        } else {
            ++r;
            continue;
        }
        if (r + seq_len > max_in) {
            break; // 缓冲区尾部不足容纳完整多字节码点，干净截断
        }
        bool        valid_cont = true;
        std::size_t bad_at     = 0u;
        for (std::size_t k = 1u; k < seq_len; ++k) {
            const auto cb = static_cast<unsigned char>(buf[r + k]);
            if (cb == 0u || (cb & 0xC0u) != 0x80u) {
                valid_cont = false;
                bad_at     = k;
                break;
            }
            cp = (cp << 6u) | static_cast<std::uint32_t>(cb & 0x3Fu);
        }
        if (!valid_cont) {
            if (buf[r + bad_at] == '\0') {
                break; // 末尾半字残缺，直接丢弃尾残字节并结束
            }
            ++r;
            continue;
        }
        if (cp >= min_cp && cp <= 0x10FFFFu && !(cp >= 0xD800u && cp <= 0xDFFFu) && cp != 0xFFFDu) {
            if (w != r) {
                std::memmove(buf + w, buf + r, seq_len);
            }
            w += seq_len;
        }
        r += seq_len;
    }
    buf[w] = '\0';
    return w;
}

// 查找不超过 max_bytes 的合法完整 UTF-8 字节结尾指针，绝不劈裂多字节汉字，防御无 NUL 超长缓冲
[[nodiscard]] inline const char* FindSafeUtf8End(const char* text, std::size_t max_bytes = 256u) noexcept {
    if (!text || max_bytes == 0u) return text;
    std::size_t i = 0u;
    while (i < max_bytes && text[i] != '\0') {
        const auto lead = static_cast<unsigned char>(text[i]);
        std::size_t   seq_len = 1u;
        std::uint32_t cp      = 0u;
        std::uint32_t min_cp  = 0u;
        if (lead < 0x80u) {
            if (lead < 0x20u && lead != '\t' && lead != '\n' && lead != '\r') {
                break;
            }
            ++i;
            continue;
        } else if ((lead & 0xE0u) == 0xC0u) {
            seq_len = 2u; cp = lead & 0x1Fu; min_cp = 0x80u;
        } else if ((lead & 0xF0u) == 0xE0u) {
            seq_len = 3u; cp = lead & 0x0Fu; min_cp = 0x800u;
        } else if ((lead & 0xF8u) == 0xF0u) {
            seq_len = 4u; cp = lead & 0x07u; min_cp = 0x10000u;
        } else {
            break;
        }
        if (i + seq_len > max_bytes) {
            break; // 剩余空间不足容纳整个 UTF-8 码点，在码点前干净截断
        }
        bool valid_cont = true;
        for (std::size_t k = 1u; k < seq_len; ++k) {
            const auto cb = static_cast<unsigned char>(text[i + k]);
            if (cb == 0u || (cb & 0xC0u) != 0x80u) {
                valid_cont = false;
                break;
            }
            cp = (cp << 6u) | static_cast<std::uint32_t>(cb & 0x3Fu);
        }
        if (!valid_cont || cp < min_cp || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            break;
        }
        i += seq_len;
    }
    return text + i;
}

// 将 UTF-8 字符串按完整码点单趟安全拷贝到栈定长缓冲区、清洗残缺半字并保证 NUL 结尾（支持 src == dst 原地别名）
inline std::size_t CopyUtf8Truncated(const char* src, char* dst, std::size_t dst_cap) noexcept {
    if (!dst || dst_cap == 0u) return 0u;
    if (!src) {
        dst[0] = '\0';
        return 0u;
    }
    const std::size_t max_copy = dst_cap - 1u;
    std::size_t       r        = 0u;
    std::size_t       w        = 0u;
    while (r < max_copy) {
        const auto b0 = static_cast<unsigned char>(src[r]);
        if (b0 == 0u) {
            break;
        }
        if ((b0 & 0x80u) == 0u) {
            if (b0 >= 0x20u || b0 == '\t' || b0 == '\n') {
                dst[w++] = static_cast<char>(b0);
            }
            ++r;
            continue;
        }
        std::size_t   seq_len = 0u;
        std::uint32_t cp      = 0u;
        std::uint32_t min_cp  = 0u;
        if ((b0 & 0xE0u) == 0xC0u) {
            seq_len = 2u; cp = b0 & 0x1Fu; min_cp = 0x80u;
        } else if ((b0 & 0xF0u) == 0xE0u) {
            seq_len = 3u; cp = b0 & 0x0Fu; min_cp = 0x800u;
        } else if ((b0 & 0xF8u) == 0xF0u) {
            seq_len = 4u; cp = b0 & 0x07u; min_cp = 0x10000u;
        } else {
            ++r;
            continue;
        }
        if (r + seq_len > max_copy) {
            break; // 缓冲区尾部不足容纳完整多字节码点，干净截断
        }
        bool        valid_cont = true;
        std::size_t bad_at     = 0u;
        for (std::size_t k = 1u; k < seq_len; ++k) {
            const auto cb = static_cast<unsigned char>(src[r + k]);
            if (cb == 0u || (cb & 0xC0u) != 0x80u) {
                valid_cont = false;
                bad_at     = k;
                break;
            }
            cp = (cp << 6u) | static_cast<std::uint32_t>(cb & 0x3Fu);
        }
        if (!valid_cont) {
            if (src[r + bad_at] == '\0') {
                break; // 末尾半字残缺，直接丢弃尾残字节并结束
            }
            ++r;
            continue;
        }
        if (cp >= min_cp && cp <= 0x10FFFFu && !(cp >= 0xD800u && cp <= 0xDFFFu) && cp != 0xFFFDu) {
            for (std::size_t k = 0u; k < seq_len; ++k) {
                dst[w + k] = src[r + k];
            }
            w += seq_len;
        }
        r += seq_len;
    }
    dst[w] = '\0';
    return w;
}

namespace detail {

// 内联直接读取 ImFont::IndexLookup，跳过跨 TU 的 FindGlyphNoFallback 函数调用，保持与宿主字形判定 100% 等价
[[nodiscard]] inline std::uint32_t ResolveFontFallbackGlyphIndex(const ImFont* font) noexcept {
    if (font == nullptr || font->FallbackGlyph == nullptr ||
        font->Glyphs.Data == nullptr || font->Glyphs.Size <= 0) {
        return 0xFFFFFFFFu;
    }
    const ImFontGlyph* const base = font->Glyphs.Data;
    const ImFontGlyph* const fb   = font->FallbackGlyph;
    if (fb >= base && fb < base + font->Glyphs.Size) {
        return static_cast<std::uint32_t>(fb - base);
    }
    return 0xFFFFFFFFu;
}

[[nodiscard]] inline bool HasHostGlyphIndexFast(
    const ImU16* idx_data,
    int idx_size,
    int glyphs_size,
    std::uint32_t fb_idx,
    std::uint32_t fb_char,
    std::uint32_t cp) noexcept {
    if (cp >= static_cast<std::uint32_t>(idx_size)) {
        return false;
    }
    const ImU16 gi = idx_data[cp];
    if (gi == static_cast<ImU16>(0xFFFFu) || static_cast<int>(gi) >= glyphs_size) {
        return false;
    }
    if (static_cast<std::uint32_t>(gi) == fb_idx && cp != fb_char) {
        return false;
    }
    return true;
}

} // namespace detail

// 检测宿主 ImFont (cn_glyphs=4638) 是否真正包含指定 Unicode 码点：
//   - 若 font == nullptr、未加载或超出当前 ImWchar 表达范围（16-bit ImWchar 下 cp > 0xFFFFu 如 U+2B689 𫚉必缺失；32-bit ImWchar 支持至 0x10FFFFu），返回 false；
//   - 直接内联查询 IndexLookup 与 FallbackGlyph（零跨 TU 函数调用，与 FindGlyphNoFallback 100% 等价）。
[[nodiscard]] inline bool HasHostGlyph(const ImFont* font, std::uint32_t cp) noexcept {
    if (font == nullptr || !font->IsLoaded() || cp == 0u || cp == 0xFFFDu ||
        cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        return false;
    }
    if constexpr (sizeof(ImWchar) <= 2u) {
        if (cp > 0xFFFFu) {
            return false;
        }
    }
    const ImU16* const idx_data    = font->IndexLookup.Data;
    const int          idx_size    = font->IndexLookup.Size;
    const int          glyphs_size = (font->Glyphs.Data != nullptr) ? font->Glyphs.Size : 0;
    if (idx_data == nullptr || idx_size <= 0 || glyphs_size <= 0) {
        return false;
    }
    const std::uint32_t fb_idx  = detail::ResolveFontFallbackGlyphIndex(font);
    const std::uint32_t fb_char = static_cast<std::uint32_t>(font->FallbackChar);
    return detail::HasHostGlyphIndexFast(idx_data, idx_size, glyphs_size, fb_idx, fb_char, cp);
}

// 扫描 UTF-8 区间 [begin, end) 是否包含任何宿主字库缺失的字符（空白控制符除外）
//   - 首遍 ASCII 极速字节扫描：全部字节满足 (b & 0x80u) == 0u 且宿主字体包含对应 ASCII 字形时，
//     直接内联查表并 return false，完全跳过逐字符 UTF-8 解码、strlen 与 FindGlyphNoFallback！
[[nodiscard]] inline bool HasAnyMissingGlyph(
    const ImFont* font,
    const char* begin,
    const char* end = nullptr) noexcept {
    if (!begin || *begin == '\0' || (end && begin >= end)) {
        return false;
    }
    if (font == nullptr || !font->IsLoaded()) {
        return true;
    }
    const ImU16* const  idx_data    = font->IndexLookup.Data;
    const int           idx_size    = (idx_data != nullptr) ? font->IndexLookup.Size : 0;
    const int           glyphs_size = (font->Glyphs.Data != nullptr) ? font->Glyphs.Size : 0;
    const std::uint32_t fb_idx      = detail::ResolveFontFallbackGlyphIndex(font);
    const std::uint32_t fb_char     = static_cast<std::uint32_t>(font->FallbackChar);

    const char* p = begin;
    // ASCII 极速分支：纯 ASCII 前缀/整串直接按字节内联校验，零 UTF-8 解码、零 FindGlyphNoFallback
    if (idx_size >= 128 && glyphs_size > 0) {
        while (!end || p < end) {
            const auto b = static_cast<unsigned char>(*p);
            if (b == 0u) {
                return false;
            }
            if ((b & 0x80u) != 0u) {
                break; // 遇到首个多字节 UTF-8，直接从 p 续扫，绝不重复扫描已通过的 ASCII 前缀
            }
            if (b >= 0x21u) {
                const ImU16 gi = idx_data[b];
                if (gi == static_cast<ImU16>(0xFFFFu) ||
                    static_cast<int>(gi) >= glyphs_size ||
                    (static_cast<std::uint32_t>(gi) == fb_idx && static_cast<std::uint32_t>(b) != fb_char)) {
                    return true;
                }
            } else if (b != ' ' && b != '\t' && b != '\n' && b != '\r') {
                return true;
            }
            ++p;
        }
        if (end && p >= end) {
            return false;
        }
    }

    while ((!end || p < end) && *p != '\0') {
        const auto b0 = static_cast<unsigned char>(*p);
        if ((b0 & 0x80u) == 0u) {
            ++p;
            if (b0 == ' ' || b0 == '\t' || b0 == '\n' || b0 == '\r') {
                continue;
            }
            if (b0 < 0x20u || !detail::HasHostGlyphIndexFast(idx_data, idx_size, glyphs_size, fb_idx, fb_char, static_cast<std::uint32_t>(b0))) {
                return true;
            }
            continue;
        }
        const std::uint32_t cp = DecodeNextUtf8Cp(p, end);
        if (cp == 0u) {
            break;
        }
        if (cp == 0xFFFDu) {
            return true;
        }
        if constexpr (sizeof(ImWchar) <= 2u) {
            if (cp > 0xFFFFu) {
                return true;
            }
        }
        if (!detail::HasHostGlyphIndexFast(idx_data, idx_size, glyphs_size, fb_idx, fb_char, cp)) {
            return true;
        }
    }
    return false;
}

// 跨 DLL 安全的单趟 UTF-8 文本像素尺寸度量 + 缺字/非法字节同步探测（含 ASCII 游程批处理与 FallbackGlyphAtlas 动态缺字精确度量）
//   - out_used_fallback: 若任一可见字符缺失宿主字形并回退至 FallbackGlyphAtlas 则置 true；
//   - out_has_missing_or_invalid: 若需走混合回退路径（含缺字、未加载字体或非法控制符/U+FFFD）则置 true（与 HasAnyMissingGlyph 100% 等价）。
[[nodiscard]] inline ImVec2 MeasureTextUtf8WithFallbackEx(
    const ImFont* font,
    float font_size,
    const char* begin,
    const char* end = nullptr,
    bool* out_used_fallback = nullptr,
    bool* out_has_missing_or_invalid = nullptr) noexcept {
    if (out_used_fallback) {
        *out_used_fallback = false;
    }
    if (out_has_missing_or_invalid) {
        *out_has_missing_or_invalid = false;
    }
    if (!begin || *begin == '\0' || (end && begin >= end)) {
        return ImVec2(0.0f, 0.0f);
    }

    const float safe_sz    = SafeClamp(font_size, 4.0f, 160.0f);
    const bool  font_ready = (font != nullptr && font->IsLoaded() && font->FontSize > 0.5f && IsFiniteFloat(font->FontSize));

    float       max_w                 = 0.0f;
    float       cur_w                 = 0.0f;
    float       tot_h                 = safe_sz;
    bool        used_fb               = false;
    bool        has_missing_or_invalid = !font_ready;
    const char* p                     = begin;

    if (font_ready) {
        const float         scale       = safe_sz / font->FontSize;
        const ImU16* const  idx_data    = font->IndexLookup.Data;
        const int           idx_size    = (idx_data != nullptr) ? font->IndexLookup.Size : 0;
        const float* const  adv_data    = font->IndexAdvanceX.Data;
        const int           adv_size    = (adv_data != nullptr) ? font->IndexAdvanceX.Size : 0;
        const float         fb_adv      = font->FallbackAdvanceX;
        const int           glyphs_size = (font->Glyphs.Data != nullptr) ? font->Glyphs.Size : 0;
        const std::uint32_t fb_idx      = detail::ResolveFontFallbackGlyphIndex(font);
        const std::uint32_t fb_char     = static_cast<std::uint32_t>(font->FallbackChar);

        float run_adv = 0.0f;
        while ((!end || p < end) && *p != '\0') {
            const auto b0 = static_cast<unsigned char>(*p);
            if ((b0 & 0x80u) == 0u) {
                // 连续 ASCII 游程批处理：零 UTF-8 解码、零 FindGlyphNoFallback、整游程合并乘法
                if (idx_size >= 128 && glyphs_size > 0) {
                    do {
                        const auto b = static_cast<unsigned char>(*p);
                        if (b == 0u || (b & 0x80u) != 0u) {
                            break;
                        }
                        ++p;
                        if (b >= 0x21u) {
                            const ImU16 gi = idx_data[b];
                            if (gi != static_cast<ImU16>(0xFFFFu) &&
                                static_cast<int>(gi) < glyphs_size &&
                                (static_cast<std::uint32_t>(gi) != fb_idx || static_cast<std::uint32_t>(b) == fb_char)) {
                                const float adv = (static_cast<int>(b) < adv_size) ? adv_data[b] : fb_adv;
                                if (IsFiniteFloat(adv) && adv > 0.0f) {
                                    run_adv += adv;
                                }
                            } else {
                                used_fb                = true;
                                has_missing_or_invalid = true;
                                const FallbackGlyphEntry* fb = detail::BridgeEnsureFallbackGlyph(static_cast<std::uint32_t>(b));
                                if (fb && fb->valid && IsFiniteFloat(fb->advance_x) && fb->advance_x > 0.0f) {
                                    cur_w += fb->advance_x * safe_sz;
                                } else {
                                    cur_w += safe_sz * 0.56f;
                                }
                            }
                        } else if (b == ' ' || b == '\t') {
                            const ImU16 gi = idx_data[b];
                            if (gi != static_cast<ImU16>(0xFFFFu) &&
                                static_cast<int>(gi) < glyphs_size &&
                                (static_cast<std::uint32_t>(gi) != fb_idx || static_cast<std::uint32_t>(b) == fb_char)) {
                                const float adv = (static_cast<int>(b) < adv_size) ? adv_data[b] : fb_adv;
                                if (IsFiniteFloat(adv) && adv > 0.0f) {
                                    run_adv += adv;
                                }
                            } else {
                                cur_w += safe_sz * 0.35f;
                            }
                        } else if (b == '\n') {
                            cur_w += run_adv * scale;
                            run_adv = 0.0f;
                            max_w = std::max(max_w, cur_w);
                            cur_w = 0.0f;
                            tot_h += safe_sz;
                        } else if (b == '\r') {
                            // 忽略 CR
                        } else {
                            has_missing_or_invalid = true;
                        }
                    } while (!end || p < end);
                    continue;
                }

                // 极小退化字体 (idx_size < 128) 的 ASCII 单字节处理
                ++p;
                if (b0 == '\n') {
                    cur_w += run_adv * scale;
                    run_adv = 0.0f;
                    max_w = std::max(max_w, cur_w);
                    cur_w = 0.0f;
                    tot_h += safe_sz;
                } else if (b0 == '\r') {
                    // 忽略 CR
                } else if (b0 < 0x20u && b0 != '\t') {
                    has_missing_or_invalid = true;
                } else if (detail::HasHostGlyphIndexFast(idx_data, idx_size, glyphs_size, fb_idx, fb_char, static_cast<std::uint32_t>(b0))) {
                    const float adv = (static_cast<int>(b0) < adv_size) ? adv_data[b0] : fb_adv;
                    if (IsFiniteFloat(adv) && adv > 0.0f) {
                        run_adv += adv;
                    }
                } else if (b0 == ' ' || b0 == '\t') {
                    cur_w += safe_sz * 0.35f;
                } else {
                    used_fb                = true;
                    has_missing_or_invalid = true;
                    const FallbackGlyphEntry* fb = detail::BridgeEnsureFallbackGlyph(static_cast<std::uint32_t>(b0));
                    if (fb && fb->valid && IsFiniteFloat(fb->advance_x) && fb->advance_x > 0.0f) {
                        cur_w += fb->advance_x * safe_sz;
                    } else {
                        cur_w += safe_sz * 0.56f;
                    }
                }
                continue;
            }

            // 多字节 UTF-8 码点：单趟内联查表 + 按需回退
            const std::uint32_t cp = DecodeNextUtf8Cp(p, end);
            if (cp == 0u) {
                break;
            }
            if (cp == 0xFFFDu) {
                has_missing_or_invalid = true;
                continue;
            }
            bool has_host = false;
            if constexpr (sizeof(ImWchar) <= 2u) {
                has_host = (cp <= 0xFFFFu) &&
                           detail::HasHostGlyphIndexFast(idx_data, idx_size, glyphs_size, fb_idx, fb_char, cp);
            } else {
                has_host = detail::HasHostGlyphIndexFast(idx_data, idx_size, glyphs_size, fb_idx, fb_char, cp);
            }
            if (has_host) {
                const float adv = (cp < static_cast<std::uint32_t>(adv_size)) ? adv_data[cp] : fb_adv;
                if (IsFiniteFloat(adv) && adv > 0.0f) {
                    run_adv += adv;
                }
            } else {
                used_fb                = true;
                has_missing_or_invalid = true;
                const FallbackGlyphEntry* fb = detail::BridgeEnsureFallbackGlyph(cp);
                if (fb && fb->valid && IsFiniteFloat(fb->advance_x) && fb->advance_x > 0.0f) {
                    cur_w += fb->advance_x * safe_sz;
                } else {
                    cur_w += safe_sz * 1.00f;
                }
            }
        }
        cur_w += run_adv * scale;
    } else {
        while ((!end || p < end) && *p != '\0') {
            const std::uint32_t cp = DecodeNextUtf8Cp(p, end);
            if (cp == 0u) {
                break;
            }
            if (cp == '\n') {
                max_w = std::max(max_w, cur_w);
                cur_w = 0.0f;
                tot_h += safe_sz;
                continue;
            }
            if (cp == '\r' || cp == 0xFFFDu) {
                continue;
            }
            if (cp == ' ' || cp == '\t') {
                cur_w += safe_sz * 0.35f;
            } else {
                used_fb = true;
                const FallbackGlyphEntry* fb = detail::BridgeEnsureFallbackGlyph(cp);
                if (fb && fb->valid && IsFiniteFloat(fb->advance_x) && fb->advance_x > 0.0f) {
                    cur_w += fb->advance_x * safe_sz;
                } else {
                    cur_w += safe_sz * ((cp < 0x80u) ? 0.56f : 1.00f);
                }
            }
        }
    }

    if (out_used_fallback) {
        *out_used_fallback = used_fb;
    }
    if (out_has_missing_or_invalid) {
        *out_has_missing_or_invalid = has_missing_or_invalid;
    }
    max_w = std::max(max_w, cur_w);
    return ImVec2(SafeClamp(max_w, 0.0f, 10000.0f), SafeClamp(tot_h, 0.0f, 512.0f));
}

// 跨 DLL 安全的 UTF-8 文本像素尺寸度量（含 FallbackGlyphAtlas 动态缺字精确度量）
[[nodiscard]] inline ImVec2 MeasureTextUtf8WithFallback(
    const ImFont* font,
    float font_size,
    const char* begin,
    const char* end = nullptr,
    bool* out_used_fallback = nullptr) noexcept {
    return MeasureTextUtf8WithFallbackEx(font, font_size, begin, end, out_used_fallback, nullptr);
}

[[nodiscard]] inline ImVec2 MeasureTextUtf8WithFallback(
    const ImDrawList* dl,
    float font_size,
    const char* begin,
    const char* end = nullptr,
    bool* out_used_fallback = nullptr) noexcept {
    const ImFont* font = (dl && dl->_Data) ? dl->_Data->Font : nullptr;
    return MeasureTextUtf8WithFallbackEx(font, font_size, begin, end, out_used_fallback, nullptr);
}

// 跨 DLL 安全的 UTF-8 文本像素尺寸度量：自动结合宿主字库与 FallbackGlyphAtlas
[[nodiscard]] inline ImVec2 MeasureTextUtf8(
    const ImDrawList* dl,
    float font_size,
    const char* text,
    const char* text_end = nullptr) noexcept {
    return MeasureTextUtf8WithFallbackEx((dl && dl->_Data) ? dl->_Data->Font : nullptr, font_size, text, text_end, nullptr, nullptr);
}

// 已知是否含缺字时的混合无缝文本绘制直通入口（供已完成单趟测宽/检测的调用方跳过重复 HasAnyMissingGlyph 扫描）：
//   - 若 !has_missing_glyph 且宿主字体就绪：直接单次调用 dl->AddText；
//   - 若命中缺字（如 "冰羽绫纱"、"刺𫚉"、"全场最佳"、"重型威胁逼近"）：
//     批处理连续宿主原生/ASCII 游程走单次 AddText，缺失字通过 FallbackGlyphAtlas 发送图像 Quad
//     （离线无 GPU SRV 时自动回退 GDI 光栅化二维贪心微矩形游程），100% 根绝 '?' 并严格恢复 _TextureIdStack 深度！
inline void DrawTextUtf8WithFallbackKnown(
    ImDrawList* dl,
    ImFont* font,
    float font_size,
    const ImVec2& pos,
    ImU32 col,
    const char* begin,
    const char* end,
    bool has_missing_glyph) noexcept {
    if (!dl || !begin || *begin == '\0' || (end && begin >= end)) {
        return;
    }
    if (((col >> IM_COL32_A_SHIFT) & 0xFFu) == 0u) {
        return;
    }
    if (!end) {
        end = begin + std::strlen(begin);
    }
    if (begin >= end) {
        return;
    }
    if (!font && dl->_Data) {
        font = dl->_Data->Font;
    }

    const float  safe_sz    = SafeClamp(font_size, 4.0f, 160.0f);
    const ImVec2 base_pos   = SafePos(pos);
    const bool   font_ready = (font != nullptr && font->IsLoaded() && font->FontSize > 0.5f && IsFiniteFloat(font->FontSize));

    // 1. 快路径：整串无缺字时直接单次 AddText
    if (font_ready && !has_missing_glyph) {
        const ImTextureID fast_tex = (font->ContainerAtlas != nullptr && font->ContainerAtlas->TexID != ImTextureID{0})
                                         ? font->ContainerAtlas->TexID
                                         : dl->_CmdHeader.TextureId;
        if (fast_tex == ImTextureID{0} || !CanSafelyAppendVertices(dl, static_cast<int>(end - begin) * 4)) {
            return;
        }
        bool pushed_tex = false;
        if (dl->_CmdHeader.TextureId != fast_tex) {
            dl->PushTextureID(fast_tex);
            pushed_tex = true;
        }
        dl->AddText(font, safe_sz, base_pos, col, begin, end);
        if (pushed_tex) {
            dl->PopTextureID();
        }
        return;
    }

    // 2. 混合/缺字回退路径：批处理连续宿主原生/ASCII 游程 + FallbackGlyphAtlas 缺字图像 Quad
    const int           init_tex_depth = dl->_TextureIdStack.Size;
    const ImTextureID   host_font_tex  = (font && font->ContainerAtlas && font->ContainerAtlas->TexID != ImTextureID{0})
                                             ? font->ContainerAtlas->TexID
                                             : dl->_CmdHeader.TextureId;
    const float         font_scale     = font_ready ? (safe_sz / font->FontSize) : 1.0f;
    const ImU16* const  idx_data       = (font_ready && font->IndexLookup.Data != nullptr) ? font->IndexLookup.Data : nullptr;
    const int           idx_size       = (idx_data != nullptr) ? font->IndexLookup.Size : 0;
    const float* const  adv_data       = (font_ready && font->IndexAdvanceX.Data != nullptr) ? font->IndexAdvanceX.Data : nullptr;
    const int           adv_size       = (adv_data != nullptr) ? font->IndexAdvanceX.Size : 0;
    const float         fb_adv         = font_ready ? font->FallbackAdvanceX : 0.0f;
    const int           glyphs_size    = (font_ready && font->Glyphs.Data != nullptr) ? font->Glyphs.Size : 0;
    const std::uint32_t fb_idx         = font_ready ? detail::ResolveFontFallbackGlyphIndex(font) : 0xFFFFFFFFu;
    const std::uint32_t fb_char        = font_ready ? static_cast<std::uint32_t>(font->FallbackChar) : 0u;

    auto has_host_cp = [&](std::uint32_t cp) noexcept -> bool {
        if (!font_ready || idx_size <= 0 || glyphs_size <= 0) {
            return false;
        }
        if constexpr (sizeof(ImWchar) <= 2u) {
            if (cp > 0xFFFFu) {
                return false;
            }
        }
        return detail::HasHostGlyphIndexFast(idx_data, idx_size, glyphs_size, fb_idx, fb_char, cp);
    };

    auto get_host_adv = [&](std::uint32_t cp) noexcept -> float {
        const float adv = (cp < static_cast<std::uint32_t>(adv_size)) ? adv_data[cp] : fb_adv;
        return (IsFiniteFloat(adv) && adv > 0.0f) ? adv : 0.0f;
    };

    auto set_active_tex = [&](ImTextureID target_tex) noexcept {
        if (dl->_CmdHeader.TextureId == target_tex) {
            return;
        }
        if (dl->_TextureIdStack.Size > init_tex_depth) {
            dl->PopTextureID();
        }
        if (dl->_CmdHeader.TextureId != target_tex) {
            dl->PushTextureID(target_tex);
        }
    };

    float       cur_x = base_pos.x;
    float       cur_y = base_pos.y;
    const char* p     = begin;

    while (p < end && *p != '\0') {
        const char*   cp_start = p;
        std::uint32_t cp       = 0u;
        const auto    b0       = static_cast<unsigned char>(*p);
        if ((b0 & 0x80u) == 0u) {
            ++p;
            if (b0 == '\n') {
                cur_x = base_pos.x;
                cur_y += safe_sz;
                continue;
            }
            if (b0 == '\r' || (b0 < 0x20u && b0 != '\t')) {
                continue;
            }
            cp = static_cast<std::uint32_t>(b0);
        } else {
            cp = DecodeNextUtf8Cp(p, end);
            if (cp == 0u) {
                break;
            }
            if (cp == 0xFFFDu) {
                continue;
            }
        }

        // 连续宿主可用/ASCII 游程合并为单次 AddText 提交（内联查表 + 整游程单次乘法）
        if (has_host_cp(cp)) {
            const char* span_begin        = cp_start;
            const char* span_end          = p;
            float       span_adv_unscaled = get_host_adv(cp);

            while (p < end) {
                const auto nb = static_cast<unsigned char>(*p);
                if (nb == 0u || nb == '\n' || nb == '\r') {
                    break;
                }
                if ((nb & 0x80u) == 0u) {
                    if (nb < 0x20u && nb != '\t') {
                        break;
                    }
                    const auto ncp = static_cast<std::uint32_t>(nb);
                    if (!has_host_cp(ncp)) {
                        break;
                    }
                    ++p;
                    span_end = p;
                    span_adv_unscaled += get_host_adv(ncp);
                    continue;
                }
                const char*         next_start = p;
                const std::uint32_t next_cp    = DecodeNextUtf8Cp(p, end);
                if (next_cp == 0u || next_cp == 0xFFFDu || !has_host_cp(next_cp)) {
                    p = next_start;
                    break;
                }
                span_end = p;
                span_adv_unscaled += get_host_adv(next_cp);
            }

            if (host_font_tex != ImTextureID{0} && CanSafelyAppendVertices(dl, static_cast<int>(span_end - span_begin) * 4)) {
                set_active_tex(host_font_tex);
                dl->AddText(font, safe_sz, SafePos(cur_x, cur_y), col, span_begin, span_end);
            }
            cur_x += span_adv_unscaled * font_scale;
            continue;
        }

        if (cp == ' ' || cp == '\t') {
            cur_x += safe_sz * 0.35f;
            continue;
        }

        // 缺失汉字/符号：从 FallbackGlyphAtlas 获取 GDI 光栅化度量与纹理/游程
        const FallbackGlyphEntry* entry = detail::BridgeEnsureFallbackGlyph(cp);
        if (!entry || !entry->valid) {
            cur_x += safe_sz * ((cp < 0x80u) ? 0.56f : 1.00f);
            continue;
        }

        const float gx0 = cur_x + entry->offset_x * safe_sz;
        const float gy0 = cur_y + entry->offset_y * safe_sz;
        const float gw  = entry->width * safe_sz;
        const float gh  = entry->height * safe_sz;
        const float gx1 = gx0 + gw;
        const float gy1 = gy0 + gh;

        if (gw > 0.25f && gh > 0.25f) {
            const ImTextureID fb_tex = detail::BridgeGetFallbackGlyphAtlasTexture(entry->cell_index);
            if (fb_tex != ImTextureID{0}) {
                if (CanSafelyAppendVertices(dl, 4)) {
                    set_active_tex(fb_tex);
                    dl->AddImage(
                        fb_tex,
                        SafePos(gx0, gy0),
                        SafePos(gx1, gy1),
                        ImVec2(entry->u0, entry->v0),
                        ImVec2(entry->u1, entry->v1),
                        col);
                }
            } else if (host_font_tex != ImTextureID{0}) {
                // 离线 CPU 软件光栅化、新格尚未上传 GPU 或 SRV 满载回退：
                // 使用 GDI 位图预合并二维微矩形游程（基于有效宿主字体图集纯白像素零纹理切换，严禁提交 ImTextureID{0}！）
                std::uint16_t run_cnt = 0u;
                std::uint8_t  box_w   = 0u;
                std::uint8_t  box_h   = 0u;
                const FallbackGlyphMicroRun* runs = detail::BridgeGetFallbackGlyphMicroRuns(
                    entry->cell_index, run_cnt, box_w, box_h);
                if (runs != nullptr && run_cnt > 0u && box_w > 0u && box_h > 0u) {
                    const std::uint32_t base_a = (col >> IM_COL32_A_SHIFT) & 0xFFu;
                    std::size_t valid_runs = 0u;
                    for (std::uint16_t ri = 0u; ri < run_cnt; ++ri) {
                        if (((base_a * static_cast<std::uint32_t>(runs[ri].a) + 127u) / 255u) != 0u) {
                            ++valid_runs;
                        }
                    }
                    if (valid_runs > 0u && CanSafelyAppendVertices(dl, static_cast<int>(valid_runs * 4u))) {
                        set_active_tex(host_font_tex);
                        const float  sx       = gw / static_cast<float>(box_w);
                        const float  sy       = gh / static_cast<float>(box_h);
                        const ImU32  rgb_mask = col & ~(0xFFu << IM_COL32_A_SHIFT);
                        const ImVec2 white_uv = GetWhitePixelUv(dl);

                        dl->PrimReserve(static_cast<int>(valid_runs * 6u), static_cast<int>(valid_runs * 4u));
                        ImDrawVert*  vtx_dst = dl->_VtxWritePtr;
                        ImDrawIdx*   idx_dst = dl->_IdxWritePtr;
                        unsigned int idx     = dl->_VtxCurrentIdx;

                        for (std::uint16_t ri = 0u; ri < run_cnt; ++ri) {
                            const auto& r = runs[ri];
                            const std::uint32_t a = (base_a * static_cast<std::uint32_t>(r.a) + 127u) / 255u;
                            if (a == 0u) continue;
                            const ImU32 rcol = rgb_mask | (a << IM_COL32_A_SHIFT);
                            const float rx0  = SafeClamp(gx0 + static_cast<float>(r.x) * sx, -kCoordLimit, kCoordLimit);
                            const float ry0  = SafeClamp(gy0 + static_cast<float>(r.y) * sy, -kCoordLimit, kCoordLimit);
                            const float rx1  = SafeClamp(gx0 + static_cast<float>(r.x + r.w) * sx, -kCoordLimit, kCoordLimit);
                            const float ry1  = SafeClamp(gy0 + static_cast<float>(r.y + r.h) * sy, -kCoordLimit, kCoordLimit);

                            vtx_dst[0].pos.x = rx0; vtx_dst[0].pos.y = ry0; vtx_dst[0].uv = white_uv; vtx_dst[0].col = rcol;
                            vtx_dst[1].pos.x = rx1; vtx_dst[1].pos.y = ry0; vtx_dst[1].uv = white_uv; vtx_dst[1].col = rcol;
                            vtx_dst[2].pos.x = rx1; vtx_dst[2].pos.y = ry1; vtx_dst[2].uv = white_uv; vtx_dst[2].col = rcol;
                            vtx_dst[3].pos.x = rx0; vtx_dst[3].pos.y = ry1; vtx_dst[3].uv = white_uv; vtx_dst[3].col = rcol;
                            vtx_dst += 4;

                            idx_dst[0] = static_cast<ImDrawIdx>(idx);
                            idx_dst[1] = static_cast<ImDrawIdx>(idx + 1u);
                            idx_dst[2] = static_cast<ImDrawIdx>(idx + 2u);
                            idx_dst[3] = static_cast<ImDrawIdx>(idx);
                            idx_dst[4] = static_cast<ImDrawIdx>(idx + 2u);
                            idx_dst[5] = static_cast<ImDrawIdx>(idx + 3u);
                            idx_dst += 6;
                            idx     += 4u;
                        }
                        dl->_VtxWritePtr   = vtx_dst;
                        dl->_IdxWritePtr   = idx_dst;
                        dl->_VtxCurrentIdx = idx;
                    }
                }
            }
        }

        cur_x += entry->advance_x * safe_sz;
    }

    while (dl->_TextureIdStack.Size > init_tex_depth) {
        dl->PopTextureID();
    }
}

// 无缺字快路径 + 动态缺字图集 (FallbackGlyphAtlas) 混合无缝文本绘制
inline void DrawTextUtf8WithFallback(
    ImDrawList* dl,
    ImFont* font,
    float font_size,
    const ImVec2& pos,
    ImU32 col,
    const char* begin,
    const char* end = nullptr) noexcept {
    if (!dl || !begin || *begin == '\0' || (end && begin >= end)) {
        return;
    }
    if (((col >> IM_COL32_A_SHIFT) & 0xFFu) == 0u) {
        return;
    }
    if (!font && dl->_Data) {
        font = dl->_Data->Font;
    }
    const bool font_ready  = (font != nullptr && font->IsLoaded() && font->FontSize > 0.5f && IsFiniteFloat(font->FontSize));
    const bool has_missing = !font_ready || HasAnyMissingGlyph(font, begin, end);
    DrawTextUtf8WithFallbackKnown(dl, font, font_size, pos, col, begin, end, has_missing);
}

inline void DrawTextUtf8WithFallback(
    ImDrawList* dl,
    float font_size,
    const ImVec2& pos,
    ImU32 col,
    const char* begin,
    const char* end = nullptr) noexcept {
    ImFont* font = (dl && dl->_Data) ? dl->_Data->Font : nullptr;
    DrawTextUtf8WithFallback(dl, font, font_size, pos, col, begin, end);
}

// 内部底层安全文本提交：自动接入 DrawTextUtf8WithFallback 并严格恢复字体图集 TextureId
inline void SubmitTextRaw(
    ImDrawList* dl,
    float font_size,
    const ImVec2& pos,
    ImU32 col,
    const char* text_begin,
    const char* text_end) noexcept {
    if (!dl || !text_begin || text_begin >= text_end) return;
    ImFont* font = (dl->_Data != nullptr) ? dl->_Data->Font : nullptr;
    DrawTextUtf8WithFallback(dl, font, font_size, pos, col, text_begin, text_end);
}

// 带硬朗战术斜阴影的高可读性 UTF-8 中文绘制（支持可选最大像素宽度自动裁剪；单趟测宽+缺字直通，零重复扫描）
inline ImVec2 DrawShadowText(
    ImDrawList* dl,
    const ImVec2& pos,
    float font_size,
    ImU32 col,
    const char* text,
    float shadow_offset_px = 1.5f,
    float shadow_alpha_mul = 0.85f,
    float max_width_px = 0.0f) noexcept {
    if (!dl || !text || text[0] == '\0') return ImVec2(0.0f, 0.0f);
    const char* text_end = FindSafeUtf8End(text, 256u);
    if (text >= text_end) return ImVec2(0.0f, 0.0f);

    const float  safe_sz = SafeClamp(font_size, 6.0f, 160.0f);
    const ImVec2 p0      = SafePos(pos);
    ImFont*      font    = (dl->_Data != nullptr) ? dl->_Data->Font : nullptr;

    bool has_missing = false;
    const ImVec2 measured = MeasureTextUtf8WithFallbackEx(font, safe_sz, text, text_end, nullptr, &has_missing);
    const std::uint32_t fg_a_u8 = (col >> IM_COL32_A_SHIFT) & 0xFFu;
    if (fg_a_u8 == 0u) {
        return (max_width_px > 1.0f && measured.x > max_width_px) ? ImVec2(max_width_px, measured.y) : measured;
    }

    const float fg_a   = static_cast<float>(fg_a_u8) / 255.0f;
    const ImU32 sh_col = ScaleAlpha(palette::kShadowHard, fg_a * Clamp01(shadow_alpha_mul));
    const float soff   = SafeClamp(shadow_offset_px, 0.5f, 6.0f);

    if (max_width_px > 1.0f && measured.x > max_width_px) {
        ScopedClipRect clip(dl, p0, ImVec2(p0.x + max_width_px, p0.y + safe_sz * 1.45f), true);
        DrawTextUtf8WithFallbackKnown(dl, font, safe_sz, ImVec2(p0.x + soff, p0.y + soff), sh_col, text, text_end, has_missing);
        DrawTextUtf8WithFallbackKnown(dl, font, safe_sz, p0, col, text, text_end, has_missing);
        return ImVec2(max_width_px, measured.y);
    }

    DrawTextUtf8WithFallbackKnown(dl, font, safe_sz, ImVec2(p0.x + soff, p0.y + soff), sh_col, text, text_end, has_missing);
    DrawTextUtf8WithFallbackKnown(dl, font, safe_sz, p0, col, text, text_end, has_missing);
    return measured;
}

// 四向抗锯齿硬描边 UTF-8 文本绘制（适合 3D 世界头顶警告、距离米数与高亮标题；单趟测宽+缺字直通）
inline ImVec2 DrawOutlinedText(
    ImDrawList* dl,
    const ImVec2& pos,
    float font_size,
    ImU32 col,
    ImU32 outline_col,
    const char* text,
    float outline_px = 1.0f,
    float max_width_px = 0.0f) noexcept {
    if (!dl || !text || text[0] == '\0') return ImVec2(0.0f, 0.0f);
    const char* text_end = FindSafeUtf8End(text, 256u);
    if (text >= text_end) return ImVec2(0.0f, 0.0f);

    const float  safe_sz = SafeClamp(font_size, 6.0f, 160.0f);
    const ImVec2 p0      = SafePos(pos);
    const float  d       = SafeClamp(outline_px, 0.5f, 4.0f);
    ImFont*      font    = (dl->_Data != nullptr) ? dl->_Data->Font : nullptr;

    bool has_missing = false;
    const ImVec2 measured = MeasureTextUtf8WithFallbackEx(font, safe_sz, text, text_end, nullptr, &has_missing);
    if (((col | outline_col) & IM_COL32_A_MASK) == 0u) {
        return (max_width_px > 1.0f && measured.x > max_width_px) ? ImVec2(max_width_px, measured.y) : measured;
    }

    auto emit_all = [&]() noexcept {
        if (((outline_col >> IM_COL32_A_SHIFT) & 0xFFu) != 0u) {
            DrawTextUtf8WithFallbackKnown(dl, font, safe_sz, ImVec2(p0.x - d, p0.y), outline_col, text, text_end, has_missing);
            DrawTextUtf8WithFallbackKnown(dl, font, safe_sz, ImVec2(p0.x + d, p0.y), outline_col, text, text_end, has_missing);
            DrawTextUtf8WithFallbackKnown(dl, font, safe_sz, ImVec2(p0.x, p0.y - d), outline_col, text, text_end, has_missing);
            DrawTextUtf8WithFallbackKnown(dl, font, safe_sz, ImVec2(p0.x, p0.y + d), outline_col, text, text_end, has_missing);
        }
        DrawTextUtf8WithFallbackKnown(dl, font, safe_sz, p0, col, text, text_end, has_missing);
    };

    if (max_width_px > 1.0f && measured.x > max_width_px) {
        ScopedClipRect clip(dl, ImVec2(p0.x - d, p0.y - d), ImVec2(p0.x + max_width_px + d, p0.y + safe_sz * 1.45f), true);
        emit_all();
        return ImVec2(max_width_px, measured.y);
    }
    emit_all();
    return measured;
}

// 支持水平对齐（align_x: 0.0=左对齐, 0.5=居中, 1.0=右对齐）的阴影文本绘制（合并单次测宽，避免重复扫描）
inline ImVec2 DrawAlignedShadowText(
    ImDrawList* dl,
    const ImVec2& anchor_pos,
    float font_size,
    ImU32 col,
    const char* text,
    float align_x = 0.5f,
    float align_y = 0.0f,
    float shadow_offset_px = 1.5f) noexcept {
    if (!dl || !text || text[0] == '\0') return ImVec2(0.0f, 0.0f);
    const char* text_end = FindSafeUtf8End(text, 256u);
    if (text >= text_end) return ImVec2(0.0f, 0.0f);

    const float safe_sz = SafeClamp(font_size, 6.0f, 160.0f);
    ImFont*     font    = (dl->_Data != nullptr) ? dl->_Data->Font : nullptr;

    bool has_missing = false;
    const ImVec2 sz = MeasureTextUtf8WithFallbackEx(font, safe_sz, text, text_end, nullptr, &has_missing);
    const std::uint32_t fg_a_u8 = (col >> IM_COL32_A_SHIFT) & 0xFFu;
    if (fg_a_u8 == 0u) {
        return sz;
    }

    const ImVec2 p0 = SafePos(
        anchor_pos.x - sz.x * Clamp01(align_x),
        anchor_pos.y - sz.y * Clamp01(align_y));
    const float fg_a   = static_cast<float>(fg_a_u8) / 255.0f;
    const ImU32 sh_col = ScaleAlpha(palette::kShadowHard, fg_a * 0.85f);
    const float soff   = SafeClamp(shadow_offset_px, 0.5f, 6.0f);
    DrawTextUtf8WithFallbackKnown(dl, font, safe_sz, ImVec2(p0.x + soff, p0.y + soff), sh_col, text, text_end, has_missing);
    DrawTextUtf8WithFallbackKnown(dl, font, safe_sz, p0, col, text, text_end, has_missing);
    return sz;
}

// ============================================================================
// 6. 切角战术面板 (右下 45° 切角、毛玻璃深色渐变底、侧边潜兵色装饰条、细高光描边)
// ============================================================================

// 计算右下 45° 切角五边形顶点（顺时针）
inline void BuildChamferBottomRightPoly(
    const ImVec2& raw_min,
    const ImVec2& raw_max,
    float chamfer_px,
    ImVec2 out_pts[5]) noexcept {
    ImVec2 a{}, b{};
    SanitizeRect(a, b, raw_min, raw_max);
    const float w = b.x - a.x;
    const float h = b.y - a.y;
    const float c = SafeClamp(chamfer_px, 0.0f, std::min(w, h) * 0.48f);

    out_pts[0] = a;
    out_pts[1] = ImVec2(b.x, a.y);
    out_pts[2] = ImVec2(b.x, b.y - c);
    out_pts[3] = ImVec2(b.x - c, b.y);
    out_pts[4] = ImVec2(a.x, b.y);
}

inline void FillChamferRect(
    ImDrawList* dl,
    const ImVec2& min_pos,
    const ImVec2& max_pos,
    float chamfer_px,
    ImU32 fill_col) noexcept {
    if (!dl || ((fill_col >> IM_COL32_A_SHIFT) & 0xFFu) == 0u) return;
    if (!CanSafelyAppendVertices(dl, 12)) return;
    ImVec2 pts[5]{};
    BuildChamferBottomRightPoly(min_pos, max_pos, chamfer_px, pts);
    if ((pts[1].x - pts[0].x) < 0.5f || (pts[4].y - pts[0].y) < 0.5f) return;
    dl->AddConvexPolyFilled(pts, 5, fill_col);
}

inline void StrokeChamferRect(
    ImDrawList* dl,
    const ImVec2& min_pos,
    const ImVec2& max_pos,
    float chamfer_px,
    ImU32 border_col,
    float thickness = 1.0f) noexcept {
    if (!dl || ((border_col >> IM_COL32_A_SHIFT) & 0xFFu) == 0u) return;
    if (!CanSafelyAppendVertices(dl, 24)) return;
    ImVec2 pts[5]{};
    BuildChamferBottomRightPoly(min_pos, max_pos, chamfer_px, pts);
    if ((pts[1].x - pts[0].x) < 0.5f || (pts[4].y - pts[0].y) < 0.5f) return;
    dl->AddPolyline(pts, 5, border_col, ImDrawFlags_Closed, SafeClamp(thickness, 0.5f, 8.0f));
}

// 标准冰羽绫纱 × 超级地球切角战术面板：
// - 右下 45° 切角深色半透明底板 + 顶部微毛玻璃冰青泛光层
// - 左侧金色/潜兵槽位识别色装饰竖条
// - 1px 细高光外描边 + 顶部强调流光线
inline void DrawTacticalPanel(
    ImDrawList* dl,
    const ImVec2& min_pos,
    const ImVec2& max_pos,
    float chamfer_px,
    ImU32 bg_col,
    ImU32 border_col,
    ImU32 accent_col,
    float accent_bar_width = 4.0f,
    bool draw_top_sheen = true) noexcept {
    if (!dl) return;
    EnsureProcessHeapAllocatorBound();

    ImVec2 a{}, b{};
    SanitizeRect(a, b, min_pos, max_pos);
    const float w = b.x - a.x;
    const float h = b.y - a.y;
    if (w < 2.0f || h < 2.0f) return;

    // 1. 切角深色主体底板
    FillChamferRect(dl, a, b, chamfer_px, bg_col);

    // 2. 顶部毛玻璃微泛光层（营造通透冰霜层次感）
    if (draw_top_sheen && h > 8.0f && CanSafelyAppendVertices(dl, 8)) {
        const float bg_alpha = static_cast<float>((bg_col >> IM_COL32_A_SHIFT) & 0xFFu) / 255.0f;
        const ImU32 sheen_top = ScaleAlpha(IM_COL32(140, 215, 255, 34), bg_alpha);
        const ImU32 sheen_btm = IM_COL32(140, 215, 255, 0);
        const float sheen_h   = std::min(h * 0.42f, 44.0f);
        dl->AddRectFilledMultiColor(
            a,
            ImVec2(b.x, a.y + sheen_h),
            sheen_top, sheen_top, sheen_btm, sheen_btm);
    }

    // 3. 左侧潜兵色/金色装饰条
    const float bar_w = SafeClamp(accent_bar_width, 0.0f, w * 0.25f);
    if (bar_w >= 0.5f && ((accent_col >> IM_COL32_A_SHIFT) & 0xFFu) != 0u && CanSafelyAppendVertices(dl, 8)) {
        dl->AddRectFilled(a, ImVec2(a.x + bar_w, b.y), accent_col, 0.0f);
    }

    // 4. 细高光切角描边与顶部冰青亮线
    StrokeChamferRect(dl, a, b, chamfer_px, border_col, 1.0f);
    if (draw_top_sheen && w > bar_w + 6.0f && CanSafelyAppendVertices(dl, 8)) {
        const float top_alpha = static_cast<float>((accent_col >> IM_COL32_A_SHIFT) & 0xFFu) / 255.0f;
        dl->AddLine(
            ImVec2(a.x + bar_w, a.y),
            ImVec2(b.x - std::min(w * 0.25f, 32.0f), a.y),
            ScaleAlpha(accent_col, 0.55f * top_alpha),
            1.2f);
    }
}

// 倾斜流光扫过动效（用于结算 10 秒 MVP 嘉奖横幅或高光提示，纯无状态几何实现，跨 DLL 100% 安全）
inline void DrawTacticalSweepHighlight(
    ImDrawList* dl,
    const ImVec2& min_pos,
    const ImVec2& max_pos,
    float progress_01,
    ImU32 sweep_col = IM_COL32(255, 232, 88, 90)) noexcept {
    if (!dl) return;
    const float p = Clamp01(progress_01);
    if (p <= 0.001f || p >= 0.999f) return;
    if (!CanSafelyAppendVertices(dl, 12)) return;

    ImVec2 a{}, b{};
    SanitizeRect(a, b, min_pos, max_pos);
    const float w = b.x - a.x;
    const float h = b.y - a.y;
    if (w < 4.0f || h < 4.0f) return;

    const float ease = 1.0f - (1.0f - p) * (1.0f - p);
    const float half = w * 0.14f;
    const float lean = h * 0.35f;
    const float cx   = a.x + (-0.25f + 1.50f * ease) * w;

    const ImU32 edge = WithAlpha(sweep_col, 0u);
    const ImU32 core = ScaleAlpha(sweep_col, 1.0f - p * 0.65f);
    const ImVec2 uv  = GetWhitePixelUv(dl);

    ScopedClipRect clip(dl, a, b, true);
    dl->PrimReserve(12, 6);
    const auto base = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
    dl->PrimWriteVtx(SafePos(cx - half + lean, a.y), uv, edge);
    dl->PrimWriteVtx(SafePos(cx + lean, a.y),        uv, core);
    dl->PrimWriteVtx(SafePos(cx + half + lean, a.y), uv, edge);
    dl->PrimWriteVtx(SafePos(cx - half, b.y),        uv, edge);
    dl->PrimWriteVtx(SafePos(cx, b.y),               uv, core);
    dl->PrimWriteVtx(SafePos(cx + half, b.y),        uv, edge);

    static constexpr unsigned short kSweepIdx[12] = {0, 1, 4, 0, 4, 3, 1, 2, 5, 1, 5, 4};
    for (unsigned short idx : kSweepIdx) {
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + idx));
    }
}

// ============================================================================
// 7. 5 段式动态生命条、能量护盾条、激光过热脉冲条与背包格数指示块
// ============================================================================

// 计算 5 段式生命条颜色（满血霜白/翠绿 -> 轻伤黄绿 -> 中伤琥珀黄 -> 重伤橘红 -> 濒死高频红闪）
[[nodiscard]] inline ImU32 EvaluateHealthColor5Stage(
    float hp_ratio,
    float pulse_phase_rad = 0.0f,
    float alpha_mul = 1.0f) noexcept {
    const float r = Clamp01(hp_ratio);
    ImU32 col = palette::kIceFrost;
    if (r > 0.80f) {
        // 第 5 段 (80%~100%)：满血纯净霜白向生机翠绿微过渡
        col = LerpColorU32(IM_COL32(142, 244, 188, 255), IM_COL32(236, 250, 255, 255), (r - 0.80f) * 5.0f);
    } else if (r > 0.60f) {
        // 第 4 段 (60%~80%)：健康战术翠绿
        col = LerpColorU32(IM_COL32(198, 232, 72, 255), IM_COL32(92, 232, 138, 255), (r - 0.60f) * 5.0f);
    } else if (r > 0.40f) {
        // 第 3 段 (40%~60%)：警戒柠檬琥珀黄
        col = LerpColorU32(IM_COL32(255, 186, 36, 255), IM_COL32(238, 224, 52, 255), (r - 0.40f) * 5.0f);
    } else if (r > 0.22f) {
        // 第 2 段 (22%~40%)：负伤亮橘红
        col = LerpColorU32(IM_COL32(255, 94, 48, 255), IM_COL32(255, 152, 36, 255), (r - 0.22f) / 0.18f);
    } else {
        // 第 1 段 (<=22%)：濒死紧急高频呼吸红脉冲
        const float wave = 0.5f + 0.5f * std::sin(SafeFinite(pulse_phase_rad, 0.0f) * 3.0f);
        col = LerpColorU32(IM_COL32(215, 32, 42, 255), IM_COL32(255, 118, 118, 255), wave);
    }
    return ScaleAlpha(col, alpha_mul);
}

// 绘制 5 段式（或多段式）生命条 + 掉血缓降红尾 + 可选能量护盾外覆条
inline void DrawSegmentedHealthBar(
    ImDrawList* dl,
    const ImVec2& min_pos,
    const ImVec2& max_pos,
    float hp,
    float hp_max,
    int segments = 5,
    float trail_hp_ratio = -1.0f,
    float shield_ratio = 0.0f,
    float pulse_phase_rad = 0.0f,
    float alpha_mul = 1.0f) noexcept {
    if (!dl) return;
    ImVec2 a{}, b{};
    SanitizeRect(a, b, min_pos, max_pos);
    const float total_w = b.x - a.x;
    const float total_h = b.y - a.y;
    if (total_w < 3.0f || total_h < 2.0f) return;

    const int   seg_cnt  = std::clamp(segments, 1, 16);
    const float cur_r    = SafeRatio(hp, hp_max);
    const float trl_r    = (trail_hp_ratio >= 0.0f) ? std::max(cur_r, Clamp01(trail_hp_ratio)) : cur_r;
    const float shd_r    = Clamp01(shield_ratio);
    const float gap      = (seg_cnt > 1 && total_w > static_cast<float>(seg_cnt) * 4.0f) ? 2.0f : 0.0f;
    const float seg_w    = (total_w - gap * static_cast<float>(seg_cnt - 1)) / static_cast<float>(seg_cnt);
    if (seg_w <= 0.5f) return;
    if (!CanSafelyAppendVertices(dl, seg_cnt * 16 + 16)) return;

    const ImU32 bg_col    = ScaleAlpha(palette::kWellBg, alpha_mul);
    const ImU32 trail_col = ScaleAlpha(IM_COL32(235, 64, 72, 185), alpha_mul);
    const ImU32 hp_col    = EvaluateHealthColor5Stage(cur_r, pulse_phase_rad, alpha_mul);
    const float inv_segs  = 1.0f / static_cast<float>(seg_cnt);

    for (int i = 0; i < seg_cnt; ++i) {
        const float sx0 = a.x + static_cast<float>(i) * (seg_w + gap);
        const float sx1 = sx0 + seg_w;
        const float r0  = static_cast<float>(i) * inv_segs;

        // 凹槽底色
        dl->AddRectFilled(SafePos(sx0, a.y), SafePos(sx1, b.y), bg_col, 0.0f);

        // 掉血缓降红尾层
        const float seg_trl = Clamp01((trl_r - r0) * static_cast<float>(seg_cnt));
        if (seg_trl > 0.005f && trl_r > cur_r + 0.005f) {
            dl->AddRectFilled(SafePos(sx0, a.y), SafePos(sx0 + seg_w * seg_trl, b.y), trail_col, 0.0f);
        }

        // 当前实血填充层
        const float seg_fill = Clamp01((cur_r - r0) * static_cast<float>(seg_cnt));
        if (seg_fill > 0.005f) {
            dl->AddRectFilled(SafePos(sx0, a.y), SafePos(sx0 + seg_w * seg_fill, b.y), hp_col, 0.0f);
        }
    }

    // 能量护盾顶部冰蓝包裹条（当潜兵携带并激活能量护盾时直观覆盖在血条上沿与外框）
    if (shd_r > 0.005f) {
        const float sh_h   = std::max(2.0f, total_h * 0.28f);
        const ImU32 sh_col = ScaleAlpha(palette::kShieldBlue, alpha_mul);
        dl->AddRectFilled(SafePos(a.x, a.y - 1.0f), SafePos(a.x + total_w * shd_r, a.y + sh_h - 1.0f), sh_col, 0.0f);
        dl->AddRect(
            SafePos(a.x - 1.0f, a.y - 1.0f),
            SafePos(b.x + 1.0f, b.y + 1.0f),
            ScaleAlpha(palette::kShieldBlue, 0.55f * alpha_mul),
            0.0f, 0, 1.0f);
    } else {
        dl->AddRect(a, b, ScaleAlpha(palette::kBorderSubtle, alpha_mul), 0.0f, 0, 1.0f);
    }
}

// 绘制独立护盾条（支持激活态亮青色与破盾过载冷却恢复态琥珀进度）
inline void DrawShieldBar(
    ImDrawList* dl,
    const ImVec2& min_pos,
    const ImVec2& max_pos,
    float shield_ratio,
    float cooldown_ratio = 0.0f,
    bool is_active = true,
    float alpha_mul = 1.0f) noexcept {
    if (!dl || !CanSafelyAppendVertices(dl, 20)) return;
    ImVec2 a{}, b{};
    SanitizeRect(a, b, min_pos, max_pos);
    const float w = b.x - a.x;
    const float h = b.y - a.y;
    if (w < 2.0f || h < 1.5f) return;

    dl->AddRectFilled(a, b, ScaleAlpha(palette::kWellBg, alpha_mul), 0.0f);
    const float sr = Clamp01(shield_ratio);
    const float cr = Clamp01(cooldown_ratio);
    if (is_active && sr > 0.005f) {
        const ImU32 c_left  = ScaleAlpha(IM_COL32(42, 168, 245, 255), alpha_mul);
        const ImU32 c_right = ScaleAlpha(IM_COL32(142, 238, 255, 255), alpha_mul);
        dl->AddRectFilledMultiColor(a, ImVec2(a.x + w * sr, b.y), c_left, c_right, c_right, c_left);
    } else if (cr > 0.005f) {
        const ImU32 cd_col = ScaleAlpha(palette::kWarnAmber, 0.85f * alpha_mul);
        dl->AddRectFilled(a, ImVec2(a.x + w * cr, b.y), cd_col, 0.0f);
    }
    dl->AddRect(a, b, ScaleAlpha(palette::kBorderSubtle, alpha_mul), 0.0f, 0, 1.0f);
}

// 绘制激光/热量武器实时过热脉冲进度条（低温冰青 -> 中温金橙 -> >80% 高热红白频闪告警）
inline void DrawHeatPulseBar(
    ImDrawList* dl,
    const ImVec2& min_pos,
    const ImVec2& max_pos,
    float heat_ratio,
    float pulse_phase_rad = 0.0f,
    float alpha_mul = 1.0f) noexcept {
    if (!dl || !CanSafelyAppendVertices(dl, 20)) return;
    ImVec2 a{}, b{};
    SanitizeRect(a, b, min_pos, max_pos);
    const float w = b.x - a.x;
    const float h = b.y - a.y;
    if (w < 2.0f || h < 1.5f) return;

    dl->AddRectFilled(a, b, ScaleAlpha(palette::kWellBg, alpha_mul), 0.0f);
    const float hr = Clamp01(heat_ratio);
    if (hr > 0.005f) {
        ImU32 fill_col = palette::kIceCyan;
        if (hr < 0.55f) {
            fill_col = LerpColorU32(palette::kIceCyan, palette::kGold, hr / 0.55f);
        } else if (hr < 0.82f) {
            fill_col = LerpColorU32(palette::kGold, palette::kDangerRed, (hr - 0.55f) / 0.27f);
        } else {
            const float wave = 0.5f + 0.5f * std::sin(SafeFinite(pulse_phase_rad, 0.0f) * 5.0f);
            fill_col = LerpColorU32(palette::kDangerRed, IM_COL32(255, 236, 220, 255), wave * 0.7f);
        }
        dl->AddRectFilled(a, ImVec2(a.x + w * hr, b.y), ScaleAlpha(fill_col, alpha_mul), 0.0f);
    }
    const ImU32 border = (hr >= 0.82f) ? palette::kDangerRed : palette::kBorderSubtle;
    dl->AddRect(a, b, ScaleAlpha(border, alpha_mul), 0.0f, 0, 1.0f);
}

// 绘制背包格数离散指示块（如补给包 4 格、C4 炸药 4~6 块、无后坐力炮 6 发；若格数 > 12 自动切换连续比例条防拥挤）
inline void DrawBackpackPips(
    ImDrawList* dl,
    const ImVec2& min_pos,
    const ImVec2& max_pos,
    int current_charges,
    int max_charges,
    ImU32 active_col = palette::kGold,
    ImU32 empty_col = IM_COL32(28, 36, 48, 200),
    float gap_px = 2.5f) noexcept {
    if (!dl) return;
    ImVec2 a{}, b{};
    SanitizeRect(a, b, min_pos, max_pos);
    const float w = b.x - a.x;
    const float h = b.y - a.y;
    if (w < 3.0f || h < 2.0f || max_charges <= 0) return;

    const int safe_cur = std::clamp(current_charges, 0, max_charges);
    if (max_charges > 12) {
        // 大弹链/多发弹药包（如机炮 10 夹 50 发）平滑降级为带外框的高精度连续进度条
        if (!CanSafelyAppendVertices(dl, 16)) return;
        dl->AddRectFilled(a, b, empty_col, 0.0f);
        const float r = SafeRatio(static_cast<float>(safe_cur), static_cast<float>(max_charges));
        if (r > 0.005f) {
            dl->AddRectFilled(a, ImVec2(a.x + w * r, b.y), active_col, 0.0f);
        }
        dl->AddRect(a, b, ScaleAlpha(active_col, 0.45f), 0.0f, 0, 1.0f);
        return;
    }

    if (!CanSafelyAppendVertices(dl, max_charges * 8)) return;
    const float g     = (max_charges > 1) ? SafeClamp(gap_px, 1.0f, w * 0.12f) : 0.0f;
    const float pip_w = (w - g * static_cast<float>(max_charges - 1)) / static_cast<float>(max_charges);
    if (pip_w < 1.0f) return;

    for (int i = 0; i < max_charges; ++i) {
        const float px0 = a.x + static_cast<float>(i) * (pip_w + g);
        const float px1 = px0 + pip_w;
        const bool  lit = (i < safe_cur);
        dl->AddRectFilled(SafePos(px0, a.y), SafePos(px1, b.y), lit ? active_col : empty_col, 0.0f);
        if (lit && h >= 4.0f) {
            dl->AddRect(SafePos(px0, a.y), SafePos(px1, b.y), ScaleAlpha(IM_COL32(255, 255, 255, 110), 1.0f), 0.0f, 0, 1.0f);
        }
    }
}

// ============================================================================
// 8. 3D 世界坐标转 2D 屏幕坐标 & 视野外屏幕边缘椭圆雷达指向箭头
// ============================================================================
// 逆向实证说明 (Build b26568081):
//   对齐 Stingray 引擎 Camera::world_to_screen 透视投影数学约定:
//   Stingray 引擎内部 Matrix4x4 采用【行向量左乘 v_row * M】存储：
//     m[0..3]  为 X 基行，m[4..7] 为 Y 基行，m[8..11] 为 Z 基行，m[12..15] 为平移行；
//     clip_x = wx * m[0] + wy * m[4] + wz * m[8]  + m[12];
//     clip_y = wx * m[1] + wy * m[5] + wz * m[9]  + m[13];
//     clip_z = wx * m[2] + wy * m[6] + wz * m[10] + m[14];
//     clip_w = wx * m[3] + wy * m[7] + wz * m[11] + m[15];
//   同时为兼容外部测试或转置后的【列向量行主序 M_row * v_col】输入，AutoDetect 会根据透视矩阵
//   w 轴方向余弦单位模长不变量 (fx^2 + fy^2 + fz^2 ≈ 1.0) 零开销自动识别两种内存主序！
enum class MatrixLayoutMode : std::uint8_t {
    AutoDetect        = 0, // 自动识别 Stingray 原生行向量矩阵与转置列向量行主序矩阵
    StingrayRowVector = 1, // Stingray 原生: clip_i = wx*m[i] + wy*m[4+i] + wz*m[8+i] + m[12+i]
    TransposedRowMajor= 2, // 转置行主序:   clip_i = wx*m[4*i] + wy*m[4*i+1] + wz*m[4*i+2] + m[4*i+3]
};

// 可配置相机世界位姿轴映射枚举（响应 #33/#34：支持 F10 调整并在实机切换验证，默认采用 Stingray Z-up +Y 前向约定）
enum class CameraAxisMapping : std::uint8_t {
    StingrayZUp_PosYForward   = 0, // 默认: Right=+row0, Forward=+row1, Up=+row2
    StingrayZUp_NegYForward   = 1, // 备选: Right=+row0, Forward=-row1, Up=+row2
    OpenGLYUp_NegZForward     = 2, // 备选: Right=+row0, Up=+row1,      Forward=-row2
    DirectXYUp_PosZForward    = 3, // 备选: Right=+row0, Up=+row1,      Forward=+row2
    AeroZUp_PosXForward       = 4, // 备选: Forward=+row0, Right=-row1, Up=+row2
    InvertedRight_PosYForward = 5, // 备选: Right=-row0, Forward=+row1, Up=+row2
};

// 垂直视场角 (VFOV) 安全校验与可配置回退（响应 #34：当内存读取的原始值越界或无实证时平滑回退至默认 55° VFOV）
[[nodiscard]] inline float SanitizeCameraVerticalFovRad(
    float raw_fov_value,
    float fallback_vfov_deg = 55.0f) noexcept {
    const float safe_fallback_deg = SafeClamp(fallback_vfov_deg, 25.0f, 120.0f);
    const float fallback_rad      = safe_fallback_deg * (kPi / 180.0f);
    if (!std::isfinite(raw_fov_value)) {
        return fallback_rad;
    }
    // 合法弧度制区间: [~20°, ~130°]
    if (raw_fov_value >= 0.34f && raw_fov_value <= 2.27f) {
        return raw_fov_value;
    }
    // 若读取到角度制数值 [25°, 130°]，自动换算为弧度
    if (raw_fov_value >= 25.0f && raw_fov_value <= 130.0f) {
        return raw_fov_value * (kPi / 180.0f);
    }
    return fallback_rad;
}

// 校验相机 4x4 位姿块（4 行 x 16B: row0, row1, row2, translation）是否满足单位模长与两两正交性：
// 自检不通过时必须令 view_proj_valid = false 并停止绘制 3D 标记，杜绝脏内存导致满屏飞框！
[[nodiscard]] inline bool ValidateCameraPoseBasis(const float pose_4x4[16]) noexcept {
    if (!pose_4x4) return false;
    for (int i = 0; i < 15; ++i) {
        if ((i & 3) == 3) continue; // 忽略每行末尾 4B 填充位
        if (!std::isfinite(pose_4x4[i])) return false;
    }

    const float r0x = pose_4x4[0], r0y = pose_4x4[1], r0z = pose_4x4[2];
    const float r1x = pose_4x4[4], r1y = pose_4x4[5], r1z = pose_4x4[6];
    const float r2x = pose_4x4[8], r2y = pose_4x4[9], r2z = pose_4x4[10];
    const float px  = pose_4x4[12], py = pose_4x4[13], pz = pose_4x4[14];

    if (std::fabs(px) > 200000.0f || std::fabs(py) > 200000.0f || std::fabs(pz) > 200000.0f) {
        return false;
    }

    const float n0 = r0x * r0x + r0y * r0y + r0z * r0z;
    const float n1 = r1x * r1x + r1y * r1y + r1z * r1z;
    const float n2 = r2x * r2x + r2y * r2y + r2z * r2z;
    if (n0 < 0.82f || n0 > 1.18f || n1 < 0.82f || n1 > 1.18f || n2 < 0.82f || n2 > 1.18f) {
        return false;
    }

    const float d01 = std::fabs(r0x * r1x + r0y * r1y + r0z * r1z);
    const float d02 = std::fabs(r0x * r2x + r0y * r2y + r0z * r2z);
    const float d12 = std::fabs(r1x * r2x + r1y * r2y + r1z * r2z);
    return (d01 < 0.08f) && (d02 < 0.08f) && (d12 < 0.08f);
}

// 从通过正交性自检的相机位姿构建与 ProjectWorldToScreen (StingrayRowVector) 100% 对齐的 view_proj[16]；
// 若位姿自检失败，自动清零输出并返回 false（调用方应将 snapshot.view_proj_valid 置为 false）。
[[nodiscard]] inline bool BuildValidatedViewProjFromPose(
    const float pose_4x4[16],
    float aspect_w_over_h,
    float raw_fov_value,
    float (&out_vp)[16],
    float (&out_cam_pos)[3],
    CameraAxisMapping axis_mapping = CameraAxisMapping::StingrayZUp_PosYForward,
    float fallback_vfov_deg = 55.0f) noexcept {
    std::memset(out_vp, 0, sizeof(out_vp));
    std::memset(out_cam_pos, 0, sizeof(out_cam_pos));
    if (!ValidateCameraPoseBasis(pose_4x4)) {
        return false;
    }

    auto norm3 = [](float& x, float& y, float& z) noexcept {
        const float len2 = x * x + y * y + z * z;
        if (len2 > 1e-8f) {
            const float inv = 1.0f / std::sqrt(len2);
            x *= inv; y *= inv; z *= inv;
        }
    };

    float r0[3] = {pose_4x4[0], pose_4x4[1], pose_4x4[2]};
    float r1[3] = {pose_4x4[4], pose_4x4[5], pose_4x4[6]};
    float r2[3] = {pose_4x4[8], pose_4x4[9], pose_4x4[10]};
    norm3(r0[0], r0[1], r0[2]);
    norm3(r1[0], r1[1], r1[2]);
    norm3(r2[0], r2[1], r2[2]);

    float right[3]{}, fwd[3]{}, up[3]{};
    switch (axis_mapping) {
        case CameraAxisMapping::StingrayZUp_NegYForward:
            right[0] =  r0[0]; right[1] =  r0[1]; right[2] =  r0[2];
            fwd[0]   = -r1[0]; fwd[1]   = -r1[1]; fwd[2]   = -r1[2];
            up[0]    =  r2[0]; up[1]    =  r2[1]; up[2]    =  r2[2];
            break;
        case CameraAxisMapping::OpenGLYUp_NegZForward:
            right[0] =  r0[0]; right[1] =  r0[1]; right[2] =  r0[2];
            up[0]    =  r1[0]; up[1]    =  r1[1]; up[2]    =  r1[2];
            fwd[0]   = -r2[0]; fwd[1]   = -r2[1]; fwd[2]   = -r2[2];
            break;
        case CameraAxisMapping::DirectXYUp_PosZForward:
            right[0] =  r0[0]; right[1] =  r0[1]; right[2] =  r0[2];
            up[0]    =  r1[0]; up[1]    =  r1[1]; up[2]    =  r1[2];
            fwd[0]   =  r2[0]; fwd[1]   =  r2[1]; fwd[2]   =  r2[2];
            break;
        case CameraAxisMapping::AeroZUp_PosXForward:
            fwd[0]   =  r0[0]; fwd[1]   =  r0[1]; fwd[2]   =  r0[2];
            right[0] = -r1[0]; right[1] = -r1[1]; right[2] = -r1[2];
            up[0]    =  r2[0]; up[1]    =  r2[1]; up[2]    =  r2[2];
            break;
        case CameraAxisMapping::InvertedRight_PosYForward:
            right[0] = -r0[0]; right[1] = -r0[1]; right[2] = -r0[2];
            fwd[0]   =  r1[0]; fwd[1]   =  r1[1]; fwd[2]   =  r1[2];
            up[0]    =  r2[0]; up[1]    =  r2[1]; up[2]    =  r2[2];
            break;
        case CameraAxisMapping::StingrayZUp_PosYForward:
        default:
            right[0] =  r0[0]; right[1] =  r0[1]; right[2] =  r0[2];
            fwd[0]   =  r1[0]; fwd[1]   =  r1[1]; fwd[2]   =  r1[2];
            up[0]    =  r2[0]; up[1]    =  r2[1]; up[2]    =  r2[2];
            break;
    }

    out_cam_pos[0] = pose_4x4[12];
    out_cam_pos[1] = pose_4x4[13];
    out_cam_pos[2] = pose_4x4[14];

    const float vfov_rad = SanitizeCameraVerticalFovRad(raw_fov_value, fallback_vfov_deg);
    const float safe_asp = SafeClamp(aspect_w_over_h, 0.25f, 6.0f);
    const float sy       = 1.0f / std::tan(vfov_rad * 0.5f);
    const float sx       = sy / safe_asp;

    const float tx = -(right[0] * out_cam_pos[0] + right[1] * out_cam_pos[1] + right[2] * out_cam_pos[2]);
    const float ty = -(up[0]    * out_cam_pos[0] + up[1]    * out_cam_pos[1] + up[2]    * out_cam_pos[2]);
    const float tz = -(fwd[0]   * out_cam_pos[0] + fwd[1]   * out_cam_pos[1] + fwd[2]   * out_cam_pos[2]);

    // 按 Stingray 行向量右乘布局填充 (clip_i = wx*m[i] + wy*m[4+i] + wz*m[8+i] + m[12+i])
    out_vp[0]  = right[0] * sx; out_vp[1]  = up[0] * sy; out_vp[2]  = fwd[0]; out_vp[3]  = fwd[0];
    out_vp[4]  = right[1] * sx; out_vp[5]  = up[1] * sy; out_vp[6]  = fwd[1]; out_vp[7]  = fwd[1];
    out_vp[8]  = right[2] * sx; out_vp[9]  = up[2] * sy; out_vp[10] = fwd[2]; out_vp[11] = fwd[2];
    out_vp[12] = tx * sx;       out_vp[13] = ty * sy;    out_vp[14] = tz - 0.1f; out_vp[15] = tz;
    return true;
}

// 校验已生成的 4x4 ViewProjection 矩阵是否非奇异且线性无关（拦截全0、全1共线奇异、次正规数及 NaN 矩阵）
[[nodiscard]] inline bool ValidateViewProjMatrix(
    const float view_proj[16],
    bool* out_use_transposed = nullptr,
    MatrixLayoutMode layout_mode = MatrixLayoutMode::AutoDetect) noexcept {
    if (!view_proj) return false;
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(view_proj[i])) return false;
    }

    bool use_transposed = (layout_mode == MatrixLayoutMode::TransposedRowMajor);
    if (layout_mode == MatrixLayoutMode::AutoDetect) {
        const float col3_norm2 = view_proj[3] * view_proj[3]
                               + view_proj[7] * view_proj[7]
                               + view_proj[11] * view_proj[11];
        const float row3_norm2 = view_proj[12] * view_proj[12]
                               + view_proj[13] * view_proj[13]
                               + view_proj[14] * view_proj[14];
        const float err_stingray   = std::fabs(col3_norm2 - 1.0f);
        const float err_transposed = std::fabs(row3_norm2 - 1.0f);
        if (err_transposed < 0.15f && err_stingray > 0.35f) {
            use_transposed = true;
        }
    }

    float ax[3]{}, ay[3]{}, aw[3]{};
    if (!use_transposed) {
        ax[0] = view_proj[0]; ax[1] = view_proj[4]; ax[2] = view_proj[8];
        ay[0] = view_proj[1]; ay[1] = view_proj[5]; ay[2] = view_proj[9];
        aw[0] = view_proj[3]; aw[1] = view_proj[7]; aw[2] = view_proj[11];
    } else {
        ax[0] = view_proj[0];  ax[1] = view_proj[1];  ax[2] = view_proj[2];
        ay[0] = view_proj[4];  ay[1] = view_proj[5];  ay[2] = view_proj[6];
        aw[0] = view_proj[12]; aw[1] = view_proj[13]; aw[2] = view_proj[14];
    }

    const float nx2 = ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2];
    const float ny2 = ay[0] * ay[0] + ay[1] * ay[1] + ay[2] * ay[2];
    const float nw2 = aw[0] * aw[0] + aw[1] * aw[1] + aw[2] * aw[2];
    if (nx2 < 1e-3f || ny2 < 1e-3f || nw2 < 1e-3f || nx2 > 1e6f || ny2 > 1e6f || nw2 > 1e4f) {
        return false;
    }

    // 检查屏幕 X/Y 投影轴必须非共线（叉积模长平方显著大于 0）
    const float cx = ax[1] * ay[2] - ax[2] * ay[1];
    const float cy = ax[2] * ay[0] - ax[0] * ay[2];
    const float cz = ax[0] * ay[1] - ax[1] * ay[0];
    const float cross2 = cx * cx + cy * cy + cz * cz;
    if (cross2 <= nx2 * ny2 * 0.01f) {
        return false;
    }

    if (out_use_transposed) *out_use_transposed = use_transposed;
    return true;
}

inline bool ProjectWorldToScreen(
    const float world_pos[3],
    const float view_proj[16],
    float display_w,
    float display_h,
    ImVec2& out_pos,
    bool& out_on_screen,
    float& out_edge_angle,
    float screen_margin_px = 0.0f,
    MatrixLayoutMode layout_mode = MatrixLayoutMode::AutoDetect) noexcept {
    out_on_screen  = false;
    out_edge_angle = -kHalfPi;

    const float safe_w = SafeClamp(display_w, 1.0f, 15360.0f);
    const float safe_h = SafeClamp(display_h, 1.0f, 8640.0f);
    out_pos = ImVec2(safe_w * 0.5f, safe_h * 0.5f);

    if (!world_pos || !view_proj || display_w <= 1.0f || display_h <= 1.0f) {
        return false;
    }

    const float wx = world_pos[0];
    const float wy = world_pos[1];
    const float wz = world_pos[2];
    if (!std::isfinite(wx) || !std::isfinite(wy) || !std::isfinite(wz)) {
        return false;
    }
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(view_proj[i])) {
            return false;
        }
    }

    // 确定矩阵主序：在透视 ViewProjection 矩阵中，w 投影轴的三维旋转分量必然是相机前向单位向量 (模长平方 ≈ 1.0)
    bool use_transposed = (layout_mode == MatrixLayoutMode::TransposedRowMajor);
    if (layout_mode == MatrixLayoutMode::AutoDetect) {
        const float col3_norm2 = view_proj[3] * view_proj[3]
                               + view_proj[7] * view_proj[7]
                               + view_proj[11] * view_proj[11];
        const float row3_norm2 = view_proj[12] * view_proj[12]
                               + view_proj[13] * view_proj[13]
                               + view_proj[14] * view_proj[14];
        const float err_stingray   = std::fabs(col3_norm2 - 1.0f);
        const float err_transposed = std::fabs(row3_norm2 - 1.0f);
        // 默认优先采用 Stingray 原生主序；仅当 row3 明显为单位前向轴且 col3 不是时才切换转置布局
        if (err_transposed < 0.15f && err_stingray > 0.35f) {
            use_transposed = true;
        }
    }

    float clip_x = 0.0f, clip_y = 0.0f, clip_z = 0.0f, clip_w = 0.0f;
    if (!use_transposed) {
        clip_x = wx * view_proj[0] + wy * view_proj[4] + wz * view_proj[8]  + view_proj[12];
        clip_y = wx * view_proj[1] + wy * view_proj[5] + wz * view_proj[9]  + view_proj[13];
        clip_z = wx * view_proj[2] + wy * view_proj[6] + wz * view_proj[10] + view_proj[14];
        clip_w = wx * view_proj[3] + wy * view_proj[7] + wz * view_proj[11] + view_proj[15];
    } else {
        clip_x = wx * view_proj[0]  + wy * view_proj[1]  + wz * view_proj[2]  + view_proj[3];
        clip_y = wx * view_proj[4]  + wy * view_proj[5]  + wz * view_proj[6]  + view_proj[7];
        clip_z = wx * view_proj[8]  + wy * view_proj[9]  + wz * view_proj[10] + view_proj[11];
        clip_w = wx * view_proj[12] + wy * view_proj[13] + wz * view_proj[14] + view_proj[15];
    }
    (void)clip_z;

    if (!std::isfinite(clip_x) || !std::isfinite(clip_y) || !std::isfinite(clip_w)) {
        return false;
    }

    // 检查矩阵是否全零奇异退化（例如离线异常快照注入全 0 矩阵）
    const float energy = std::fabs(clip_x) + std::fabs(clip_y) + std::fabs(clip_w);
    if (energy < 1e-6f) {
        return false;
    }

    // 屏幕空间方向向量（X 向右为正，Y 向下为正 -> 取 -clip_y），直接使用未除以负 w 的 clip 分量计算角度，
    // 保证目标从侧前方跨越 w=0 到相机正后方时方位角平滑连续，绝不发生 180° 翻转！
    const float dir_x = clip_x;
    const float dir_y = -clip_y;
    if (std::fabs(dir_x) > 1e-6f || std::fabs(dir_y) > 1e-6f) {
        out_edge_angle = std::atan2(dir_y, dir_x);
    }

    if (clip_w <= 1e-3f) {
        // 目标处于摄像机背后或近裁剪面之后：输出沿该方位角贴靠屏幕边缘的安全点
        out_on_screen = false;
        const float cx = safe_w * 0.5f;
        const float cy = safe_h * 0.5f;
        const float rx = std::max(16.0f, safe_w * 0.45f);
        const float ry = std::max(16.0f, safe_h * 0.42f);
        out_pos = SafePos(cx + std::cos(out_edge_angle) * rx, cy + std::sin(out_edge_angle) * ry);
        return true;
    }

    const float inv_w = 1.0f / clip_w;
    const float ndc_x = clip_x * inv_w;
    const float ndc_y = clip_y * inv_w;

    const float sx = (ndc_x * 0.5f + 0.5f) * safe_w;
    const float sy = (0.5f - ndc_y * 0.5f) * safe_h;
    out_pos = SafePos(sx, sy);

    const float m = SafeClamp(screen_margin_px, -256.0f, 256.0f);
    out_on_screen = (sx >= -m && sx <= safe_w + m && sy >= -m && sy <= safe_h + m);
    return true;
}

// 指针参数重载版本，方便 C 风格或拆分 float 输出调用
inline bool ProjectWorldToScreen(
    const float world_pos[3],
    const float view_proj[16],
    float display_w,
    float display_h,
    float* out_screen_x,
    float* out_screen_y,
    bool* out_on_screen,
    float* out_edge_angle = nullptr) noexcept {
    ImVec2 pos{};
    bool   on_scr = false;
    float  angle  = 0.0f;
    const bool ok = ProjectWorldToScreen(world_pos, view_proj, display_w, display_h, pos, on_scr, angle);
    if (out_screen_x)   *out_screen_x   = pos.x;
    if (out_screen_y)   *out_screen_y   = pos.y;
    if (out_on_screen)  *out_on_screen  = on_scr;
    if (out_edge_angle) *out_edge_angle = angle;
    return ok;
}

// 视野外屏幕边缘椭圆形战术雷达指向箭头绘制函数
// 特性：
//   - 沿屏幕中心椭圆雷达环带定位，绘制带内凹燕尾与高亮描边的锐利双层指向箭头；
//   - 自动将可选的威胁名称与米数（如 "强袭虫 14m"）排布在箭头朝向屏幕中心的内侧，绝不裁出屏幕边缘！
inline void DrawOffscreenThreatArrow(
    ImDrawList* dl,
    float display_w,
    float display_h,
    float edge_angle_rad,
    ImU32 col,
    float scale = 1.0f,
    const char* label_utf8 = nullptr,
    float distance_m = -1.0f,
    float ellipse_rx_ratio = 0.40f,
    float ellipse_ry_ratio = 0.36f) noexcept {
    if (!dl || ((col >> IM_COL32_A_SHIFT) & 0xFFu) == 0u) return;
    if (!CanSafelyAppendVertices(dl, 48)) return;

    const float safe_w = SafeClamp(display_w, 320.0f, 15360.0f);
    const float safe_h = SafeClamp(display_h, 240.0f, 8640.0f);
    const float s      = ComputeResolutionScale(safe_w, safe_h, SafeClamp(scale, 0.4f, 3.0f));
    const float ang    = SafeFinite(edge_angle_rad, -kHalfPi);

    const float cx = safe_w * 0.5f;
    const float cy = safe_h * 0.5f;
    const float rx = safe_w * SafeClamp(ellipse_rx_ratio, 0.15f, 0.47f);
    const float ry = safe_h * SafeClamp(ellipse_ry_ratio, 0.15f, 0.47f);

    const float ca = std::cos(ang);
    const float sa = std::sin(ang);

    // 箭头尖端位于椭圆轨迹上
    const ImVec2 tip  = SafePos(cx + ca * rx, cy + sa * ry);
    const float  len  = 22.0f * s;
    const float  wing = 11.5f * s;
    const ImVec2 fwd(ca, sa);
    const ImVec2 perp(-sa, ca);

    const ImVec2 wing_l = SafePos(tip.x - fwd.x * len + perp.x * wing, tip.y - fwd.y * len + perp.y * wing);
    const ImVec2 notch  = SafePos(tip.x - fwd.x * (len * 0.68f),       tip.y - fwd.y * (len * 0.68f));
    const ImVec2 wing_r = SafePos(tip.x - fwd.x * len - perp.x * wing, tip.y - fwd.y * len - perp.y * wing);

    // 拆分为左右两个凸三角形以兼容 ImDrawList::AddTriangleFilled（燕尾为凹四边形不可直接调 AddConvexPolyFilled）
    const float alpha_f = static_cast<float>((col >> IM_COL32_A_SHIFT) & 0xFFu) / 255.0f;
    const ImU32 dark_outline = ScaleAlpha(palette::kShadowHard, alpha_f);
    dl->AddTriangleFilled(tip, wing_l, notch, col);
    dl->AddTriangleFilled(tip, notch, wing_r, ScaleAlpha(col, 0.85f));

    const ImVec2 outline_pts[4] = {tip, wing_l, notch, wing_r};
    dl->AddPolyline(outline_pts, 4, dark_outline, ImDrawFlags_Closed, std::max(1.2f, 1.5f * s));
    dl->AddPolyline(outline_pts, 4, ScaleAlpha(palette::kIceFrost, 0.45f * alpha_f), ImDrawFlags_Closed, 1.0f);

    // 在箭头向心内侧绘制中文名与距离标签
    if ((label_utf8 && label_utf8[0] != '\0') || (std::isfinite(distance_m) && distance_m >= 0.0f)) {
        char buf[96]{};
        char safe_name[56]{};
        if (label_utf8 && label_utf8[0] != '\0') {
            CopyUtf8Truncated(label_utf8, safe_name, sizeof(safe_name));
        }
        if (safe_name[0] != '\0' && std::isfinite(distance_m) && distance_m >= 0.0f) {
            std::snprintf(buf, sizeof(buf), "%s %.0fm", safe_name, static_cast<double>(SafeClamp(distance_m, 0.0f, 9999.0f)));
        } else if (safe_name[0] != '\0') {
            std::snprintf(buf, sizeof(buf), "%s", safe_name);
        } else {
            std::snprintf(buf, sizeof(buf), "%.0fm", static_cast<double>(SafeClamp(distance_m, 0.0f, 9999.0f)));
        }
        (void)SanitizeUtf8InPlace(buf, sizeof(buf));

        const float font_sz = std::max(12.0f, 15.0f * s);
        const ImVec2 tsz    = MeasureTextUtf8(dl, font_sz, buf);
        const float inward  = len + 12.0f * s + ( std::fabs(ca) * tsz.x * 0.45f + std::fabs(sa) * tsz.y * 0.55f );
        const ImVec2 text_center = SafePos(tip.x - fwd.x * inward, tip.y - fwd.y * inward);
        DrawOutlinedText(
            dl,
            ImVec2(text_center.x - tsz.x * 0.5f, text_center.y - tsz.y * 0.5f),
            font_sz,
            col,
            dark_outline,
            buf,
            std::max(1.0f, 1.2f * s));
    }
}

// 3D 视野内战术四角锁定框 + 顶部菱形标（供重型威胁头顶标记开箱即用）
inline void DrawWorldThreatBracket(
    ImDrawList* dl,
    const ImVec2& center,
    float half_w,
    float half_h,
    ImU32 col,
    float thickness = 1.8f) noexcept {
    if (!dl || ((col >> IM_COL32_A_SHIFT) & 0xFFu) == 0u) return;
    if (!CanSafelyAppendVertices(dl, 48)) return;

    const ImVec2 c  = SafePos(center);
    const float  hw = SafeClamp(half_w, 4.0f, 400.0f);
    const float  hh = SafeClamp(half_h, 4.0f, 400.0f);
    const float  cw = std::min(hw * 0.45f, 14.0f);
    const float  ch = std::min(hh * 0.45f, 14.0f);
    const float  tk = SafeClamp(thickness, 1.0f, 5.0f);

    const float x0 = c.x - hw, x1 = c.x + hw;
    const float y0 = c.y - hh, y1 = c.y + hh;

    // 四个战术直角折线括号
    const ImVec2 tl[3] = {SafePos(x0, y0 + ch), SafePos(x0, y0), SafePos(x0 + cw, y0)};
    const ImVec2 tr[3] = {SafePos(x1 - cw, y0), SafePos(x1, y0), SafePos(x1, y0 + ch)};
    const ImVec2 bl[3] = {SafePos(x0, y1 - ch), SafePos(x0, y1), SafePos(x0 + cw, y1)};
    const ImVec2 br[3] = {SafePos(x1 - cw, y1), SafePos(x1, y1), SafePos(x1, y1 - ch)};

    dl->AddPolyline(tl, 3, col, ImDrawFlags_None, tk);
    dl->AddPolyline(tr, 3, col, ImDrawFlags_None, tk);
    dl->AddPolyline(bl, 3, col, ImDrawFlags_None, tk);
    dl->AddPolyline(br, 3, col, ImDrawFlags_None, tk);
}

// 地面空弹药支援武器红色菱形斜杠禁令图标（供 empty 模块开箱即用）
inline void DrawEmptyWeaponDiamond(
    ImDrawList* dl,
    const ImVec2& center,
    float radius_px,
    ImU32 col = palette::kEmptyCrimson) noexcept {
    if (!dl || ((col >> IM_COL32_A_SHIFT) & 0xFFu) == 0u) return;
    if (!CanSafelyAppendVertices(dl, 32)) return;

    const ImVec2 c = SafePos(center);
    const float  r = SafeClamp(radius_px, 4.0f, 96.0f);
    const ImVec2 diamond[4] = {
        SafePos(c.x,     c.y - r),
        SafePos(c.x + r, c.y),
        SafePos(c.x,     c.y + r),
        SafePos(c.x - r, c.y),
    };
    const float alpha_f = static_cast<float>((col >> IM_COL32_A_SHIFT) & 0xFFu) / 255.0f;
    dl->AddConvexPolyFilled(diamond, 4, ScaleAlpha(IM_COL32(28, 8, 12, 215), alpha_f));
    dl->AddPolyline(diamond, 4, col, ImDrawFlags_Closed, std::max(1.5f, r * 0.16f));
    // 内部交叉斜杠叉号
    const float ir = r * 0.44f;
    dl->AddLine(SafePos(c.x - ir, c.y - ir), SafePos(c.x + ir, c.y + ir), col, std::max(1.5f, r * 0.16f));
    dl->AddLine(SafePos(c.x + ir, c.y - ir), SafePos(c.x - ir, c.y + ir), col, std::max(1.5f, r * 0.16f));
}

} // namespace icefeather::render

// 在根命名空间导出核心绘图 API 别名，便于各 UI 子模块直接访问
namespace icefeather {
using render::BoostReadabilityColor;
using render::BuildValidatedViewProjFromPose;
using render::CameraAxisMapping;
using render::CanSafelyAppendVertices;
using render::Clamp01;
using render::ComputeResolutionScale;
using render::CopyUtf8Truncated;
using render::DecodeNextUtf8;
using render::DecodeNextUtf8Cp;
using render::DetectHdrOutputMode;
using render::DrawAlignedShadowText;
using render::DrawBackpackPips;
using render::DrawEmptyWeaponDiamond;
using render::DrawHeatPulseBar;
using render::DrawOffscreenThreatArrow;
using render::DrawOutlinedText;
using render::DrawSegmentedHealthBar;
using render::DrawShadowText;
using render::DrawShieldBar;
using render::DrawTacticalPanel;
using render::DrawTacticalSweepHighlight;
using render::DrawTextUtf8WithFallback;
using render::DrawTextUtf8WithFallbackKnown;
using render::DrawWorldThreatBracket;
using render::EnsureProcessHeapAllocatorBound;
using render::EvaluateHealthColor5Stage;
using render::FallbackGlyphEntry;
using render::FallbackGlyphMicroRun;
using render::FillChamferRect;
using render::GetPlayerSlotColor;
using render::HasAnyMissingGlyph;
using render::HasHostGlyph;
using render::HdrOutputMode;
using render::HudScaleContext;
using render::MakeScaleContext;
using render::MatrixLayoutMode;
using render::MeasureTextUtf8;
using render::MeasureTextUtf8WithFallback;
using render::MeasureTextUtf8WithFallbackEx;
using render::ProjectWorldToScreen;
using render::SafeClamp;
using render::SafeFinite;
using render::SafePos;
using render::SafeRatio;
using render::SanitizeCameraVerticalFovRad;
using render::ScaleAlpha;
using render::ScopedClipRect;
using render::ScopedTextureId;
using render::SelectSharpMipTexture;
using render::SnapPixelCoord;
using render::SnapPixelRect;
using render::StrokeChamferRect;
using render::ValidateCameraPoseBasis;
using render::ValidateViewProjMatrix;
} // namespace icefeather

#endif // ICEFEATHER_RENDER_HUD_DRAW_HELPERS_HPP_
