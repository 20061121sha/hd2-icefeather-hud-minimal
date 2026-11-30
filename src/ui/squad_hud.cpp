// ============================================================================
// 冰羽绫纱整合包 无背景极简透明版 (C++20 原生极速版 - Build b26568081)
// 文件: src/ui/squad_hud.cpp
// 模块: 左下角极简透明小队 HUD 与 QScan 屏幕敌人标签完整实现
//
// 核心准则:
//   - 彻底移除立绘头像、9 段切角框线与随机洗牌逻辑，紧致 537*unit 卡片完整保留
//     文字净宽（tx = base_x + 14*u, card_right_safe = tx + 490*u），无缝兼容 LV.xxx、
//     0%~200% 平滑字号缩放、5 段每格 25HP 血条+掉血红尾、194 款无损装备轮廓与 1024 原生图标、
//     AMW-20 尖峰/弹药包、SH-20 医疗背包、C4 单计数、LIFT-182 传送包 3 格热裕度条与 CTRL 四战备。
//   - 双层透明度精确分离：fg_alpha 控制全部前景文字/血条/图标与左侧 3*u 玩家槽位辨识条
//     并附加清晰 1px 深黑投影；bg_alpha 仅在 >0.001f 时渲染纯黑底板与极细外框，0% 完全无底无框。
//   - 完整保留 QScan 屏幕敌人标签与 D3D12 Present 线程零堆分配/ClipRect 栈平衡红线。
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "ui/squad_hud.hpp"
#include "render/d3d12_tex_manager.hpp"
#include "render/embedded_hud_textures.hpp"
#include "render/hud_draw_helpers.hpp"
#include "render/lossless_atlas_rc.hpp"
#include "render/native_icon_atlas_table.hpp"

#if __has_include("third_party/imgui/imgui_internal.h")
#include "third_party/imgui/imgui_internal.h"
#elif __has_include("imgui_internal.h")
#include "imgui_internal.h"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace icefeather::ui {
namespace {

// ============================================================================
// 1. 基础数学防崩、颜色合成与 RAII 渲染状态守卫
// ============================================================================

inline constexpr float kPi          = 3.14159265358979323846f;
inline constexpr float kTwoPi       = 6.28318530717958647692f;
inline constexpr float kSafeCoordLim = 32768.0f;
inline constexpr int   kKeyVkTab    = 0x09; // VK_TAB
inline constexpr int   kKeyVkCtrl   = 0x11; // VK_CONTROL
inline constexpr std::size_t kCoreCardVtxReserve = 4096u; // 16-bit 索引吃紧时优先留给核心小队卡片底框/血条/文字的安全顶点余量
inline constexpr std::size_t kIconMeshVtxReserve = 2048u; // 微网格装备图标回退时的核心安全顶点余量

[[nodiscard]] inline bool IsFiniteFloat(float v) noexcept {
    return std::isfinite(v);
}

[[nodiscard]] inline float SafeFinite(float v, float fallback = 0.0f) noexcept {
    return std::isfinite(v) ? v : fallback;
}

[[nodiscard]] inline float SafeClamp(float v, float lo, float hi) noexcept {
    if (!std::isfinite(v)) {
        return lo;
    }
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

// 0%~200% 无死区平滑字号映射：<=0.5% 严格静默归零，<=100% 按比例缩至 0，100%~200% 线性平滑放大至 max_u（彻底取消硬封顶死锁）
[[nodiscard]] inline float SmoothScaleSize(float base_u, float max_u, float text_scale) noexcept {
    const float ts = SafeClamp(text_scale, 0.0f, 2.0f);
    if (ts <= 0.005f) {
        return 0.0f;
    }
    if (ts <= 1.0f) {
        return base_u * ts;
    }
    const float t = std::min(1.0f, ts - 1.0f);
    return base_u + (max_u - base_u) * t;
}

[[nodiscard]] inline std::int32_t SafeClampInt(std::int32_t v, std::int32_t lo, std::int32_t hi) noexcept {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

struct RgbColor {
    std::uint8_t r;
    std::uint8_t g;
    std::uint8_t b;
};

[[nodiscard]] inline ImU32 MakeColAlpha255(RgbColor c, float alpha_255) noexcept {
    const float clamped = SafeClamp(alpha_255, 0.0f, 255.0f);
    const auto  a       = static_cast<std::uint8_t>(clamped + 0.5f);
    return IM_COL32(c.r, c.g, c.b, a);
}

[[nodiscard]] inline ImU32 MakeCol01(RgbColor c, float alpha_01) noexcept {
    return MakeColAlpha255(c, SafeClamp(alpha_01, 0.0f, 1.0f) * 255.0f);
}

[[nodiscard]] inline ImVec2 ClampPt(float x, float y) noexcept {
    return ImVec2(
        SafeClamp(x, -kSafeCoordLim, kSafeCoordLim),
        SafeClamp(y, -kSafeCoordLim, kSafeCoordLim));
}

[[nodiscard]] inline bool CanAppendVtxSafe(const ImDrawList* dl, std::size_t add_vtx) noexcept {
    if (dl == nullptr || add_vtx == 0u || add_vtx > 0x7FFFFFFFu) {
        return false;
    }
    if constexpr (sizeof(ImDrawIdx) >= 4u) {
        return true;
    }
    return render::CanSafelyAppendVertices(dl, static_cast<int>(add_vtx));
}

// 当前有效裁剪区域（draw_list->_ClipRectStack 顶与 [0, vw] x [0, vh] 视口的交集）
struct EffectiveClipBox {
    float x0{0.0f};
    float y0{0.0f};
    float x1{0.0f};
    float y1{0.0f};

    [[nodiscard]] bool IsNonEmpty() const noexcept {
        return IsFiniteFloat(x0) && IsFiniteFloat(y0) &&
               IsFiniteFloat(x1) && IsFiniteFloat(y1) &&
               (x1 > x0 + 0.5f) && (y1 > y0 + 0.5f);
    }
};

[[nodiscard]] inline EffectiveClipBox ResolveEffectiveClipBox(
    const ImDrawList* dl,
    float vw,
    float vh) noexcept {
    if (dl == nullptr || !IsFiniteFloat(vw) || !IsFiniteFloat(vh) || vw <= 0.0f || vh <= 0.0f) {
        return EffectiveClipBox{};
    }
    EffectiveClipBox box{0.0f, 0.0f, vw, vh};
    if (dl->_ClipRectStack.Size > 0) {
        const ImVec4& top = dl->_ClipRectStack.back();
        if (!IsFiniteFloat(top.x) || !IsFiniteFloat(top.y) ||
            !IsFiniteFloat(top.z) || !IsFiniteFloat(top.w)) {
            return EffectiveClipBox{};
        }
        box.x0 = std::max(box.x0, top.x);
        box.y0 = std::max(box.y0, top.y);
        box.x1 = std::min(box.x1, top.z);
        box.y1 = std::min(box.y1, top.w);
    }
    return box;
}

// 校验本段绘制向 draw_list 实际提交的顶点包围盒是否与当前生效裁剪框（_ClipRectStack ∩ 视口）具有正面积交集（零假阳性）
[[nodiscard]] inline bool HasSubmittedGeometryInClipBox(
    const ImDrawList* dl,
    int vtx_begin,
    int vtx_end,
    const EffectiveClipBox& clip_box) noexcept {
    if (dl == nullptr || !clip_box.IsNonEmpty() ||
        vtx_begin < 0 || vtx_end <= vtx_begin || vtx_end > dl->VtxBuffer.Size) {
        return false;
    }
    const ImDrawVert* const vtx_data = dl->VtxBuffer.Data;
    float min_x =  1.0e30f;
    float min_y =  1.0e30f;
    float max_x = -1.0e30f;
    float max_y = -1.0e30f;
    for (int i = vtx_begin; i < vtx_end; ++i) {
        const ImVec2 p = vtx_data[i].pos;
        if (IsFiniteFloat(p.x) && IsFiniteFloat(p.y)) {
            if (p.x < min_x) min_x = p.x;
            if (p.y < min_y) min_y = p.y;
            if (p.x > max_x) max_x = p.x;
            if (p.y > max_y) max_y = p.y;
            // 包围盒随扫描单调扩大，一旦与生效裁剪框交集宽/高均超过 0.5px 即可 O(1) 提前返回（与全扫 100% 数学等价）
            if ((std::min(max_x, clip_box.x1) > std::max(min_x, clip_box.x0) + 0.5f) &&
                (std::min(max_y, clip_box.y1) > std::max(min_y, clip_box.y0) + 0.5f)) {
                return true;
            }
        }
    }
    return false;
}

// 校验卡片核心矩形框在当前生效裁剪框内是否具有实质可见覆盖（防止仅露边角或飞出视口顶部仍被判可见）
[[nodiscard]] inline bool IsCardRectVisibleInClipBox(
    float im_x0,
    float im_y0,
    float im_x1,
    float im_y1,
    const EffectiveClipBox& clip_box) noexcept {
    if (!clip_box.IsNonEmpty() ||
        !IsFiniteFloat(im_x0) || !IsFiniteFloat(im_y0) ||
        !IsFiniteFloat(im_x1) || !IsFiniteFloat(im_y1)) {
        return false;
    }
    const float card_w = im_x1 - im_x0;
    const float card_h = im_y1 - im_y0;
    if (card_w <= 0.0f || card_h <= 0.0f) {
        return false;
    }
    const float ix0 = std::max(im_x0, clip_box.x0);
    const float iy0 = std::max(im_y0, clip_box.y0);
    const float ix1 = std::min(im_x1, clip_box.x1);
    const float iy1 = std::min(im_y1, clip_box.y1);
    const float vis_w = ix1 - ix0;
    const float vis_h = iy1 - iy0;
    return (vis_w > 0.0f) && (vis_h > 0.0f) &&
           (vis_w >= card_w * 0.5f) && (vis_h >= card_h * 0.5f);
}

// 兼顾 16:9 / 16:10 / 21:9 的等比缩放基准（对齐 seven-seas: min(vh/1080, vw/1920)）
[[nodiscard]] inline float ComputeCanvasScale(float vw, float vh) noexcept {
    const float sx = vw / 1920.0f;
    const float sy = vh / 1080.0f;
    return SafeClamp(std::min(sx, sy), 0.35f, 4.0f);
}

// 16:10 (<16:9) 垂直居中画布底边偏移，与 Stingray 原生 HUD 安全框 1:1 对齐
[[nodiscard]] inline float ComputeCanvasOriginY(float vw, float vh, float canvas_scale) noexcept {
    if (vh <= 1.0f || (vw / vh) >= (16.0f / 9.0f - 0.001f)) {
        return 0.0f;
    }
    return std::max(0.0f, (vh - 1080.0f * canvas_scale) * 0.5f);
}

// 根据实际选中的 Mip 句柄计算有效图集边长，用于半纹素 UV 内缩防渗色
[[nodiscard]] inline float ResolveEffectiveAtlasDim(
    float base_dim,
    ImTextureID selected,
    ImTextureID mip0,
    ImTextureID mip1,
    ImTextureID mip2) noexcept {
    if (mip2 != ImTextureID{0} && selected == mip2 && mip2 != mip0) {
        return base_dim * 0.25f;
    }
    if (mip1 != ImTextureID{0} && selected == mip1 && mip1 != mip0) {
        return base_dim * 0.5f;
    }
    return base_dim;
}

// 为图集子块 UV 施加半纹素内缩保护（配合 tools_generate_minimal_assets 外扩边，杜绝边缘黑线与邻格串色）
inline void ApplyHalfTexelInset(
    float& u0, float& v0, float& u1, float& v1,
    float effective_atlas_w, float effective_atlas_h) noexcept {
    if (effective_atlas_w <= 1.0f || effective_atlas_h <= 1.0f) {
        return;
    }
    const float span_u = u1 - u0;
    const float span_v = v1 - v0;
    if (span_u > 0.0f) {
        const float du = std::min(0.5f / effective_atlas_w, span_u * 0.15f);
        u0 += du;
        u1 -= du;
    }
    if (span_v > 0.0f) {
        const float dv = std::min(0.5f / effective_atlas_h, span_v * 0.15f);
        v0 += dv;
        v1 -= dv;
    }
}

// RAII 裁剪矩形守卫：确保 PushClipRect / PopClipRect 100% 严格平衡；
// 顶层全视口裁剪传入 intersect_with_current=false 以彻底免疫同进程外置插件残留局部 ClipRect，
// 内部子控件嵌套裁剪保持 intersect_with_current=true。
class ScopedClipRect {
public:
    ScopedClipRect(
        ImDrawList* dl,
        float x0,
        float y0,
        float x1,
        float y1,
        bool intersect_with_current = true) noexcept
        : dl_(dl), active_(false) {
        if (dl_ != nullptr &&
            IsFiniteFloat(x0) && IsFiniteFloat(y0) &&
            IsFiniteFloat(x1) && IsFiniteFloat(y1) &&
            (x1 - x0) > 0.5f && (y1 - y0) > 0.5f) {
            const ImVec2 p0 = ClampPt(x0, y0);
            const ImVec2 p1 = ClampPt(x1, y1);
            if (p1.x > p0.x && p1.y > p0.y) {
                dl_->PushClipRect(p0, p1, intersect_with_current);
                active_ = true;
            }
        }
    }

    ~ScopedClipRect() noexcept {
        if (active_ && dl_ != nullptr) {
            dl_->PopClipRect();
        }
    }

    ScopedClipRect(const ScopedClipRect&) = delete;
    ScopedClipRect& operator=(const ScopedClipRect&) = delete;

private:
    ImDrawList* dl_;
    bool        active_;
};

// RAII 字体图集纹理绑定守卫：确保 AddText 与纯白像素几何体绝不触发 TextureId 断言且严格恢复栈深度
class ScopedFontTexGuard {
public:
    ScopedFontTexGuard(ImDrawList* dl, const ImFont* font) noexcept
        : dl_(dl), pushed_(false) {
        if (dl_ != nullptr && font != nullptr && font->ContainerAtlas != nullptr) {
            const ImTextureID font_tex = font->ContainerAtlas->TexID;
            if (dl_->_CmdHeader.TextureId != font_tex) {
                dl_->PushTextureID(font_tex);
                pushed_ = true;
            }
        }
    }

    ~ScopedFontTexGuard() noexcept {
        if (pushed_ && dl_ != nullptr) {
            dl_->PopTextureID();
        }
    }

    ScopedFontTexGuard(const ScopedFontTexGuard&) = delete;
    ScopedFontTexGuard& operator=(const ScopedFontTexGuard&) = delete;

private:
    ImDrawList* dl_;
    bool        pushed_;
};

// RAII ImDrawListFlags 恢复守卫：在 HUD 渲染期间关闭多余多边形羽化裙边，退出时原样恢复
class ScopedDrawListFlagsGuard {
public:
    explicit ScopedDrawListFlagsGuard(ImDrawList* dl) noexcept
        : dl_(dl), saved_flags_(dl != nullptr ? dl->Flags : ImDrawListFlags_None) {
        if (dl_ != nullptr) {
            dl_->Flags &= ~ImDrawListFlags_AntiAliasedFill;
        }
    }

    ~ScopedDrawListFlagsGuard() noexcept {
        if (dl_ != nullptr) {
            dl_->Flags = saved_flags_;
        }
    }

    ScopedDrawListFlagsGuard(const ScopedDrawListFlagsGuard&) = delete;
    ScopedDrawListFlagsGuard& operator=(const ScopedDrawListFlagsGuard&) = delete;

private:
    ImDrawList*     dl_;
    ImDrawListFlags saved_flags_;
};

[[nodiscard]] inline bool IsPhysicalKeyDown(int vk_code) noexcept {
    return (::GetAsyncKeyState(vk_code) & static_cast<SHORT>(0x8000)) != 0;
}

// ============================================================================
// 2. 零堆分配栈上字符串构建器与 UTF-8 安全度量工具
// ============================================================================

class StackTextBuilder {
public:
    explicit StackTextBuilder(char* buf, std::size_t cap) noexcept
        : buf_(buf), cap_(cap), len_(0) {
        if (buf_ != nullptr && cap_ > 0u) {
            buf_[0] = '\0';
        }
    }

    void Clear() noexcept {
        len_ = 0u;
        if (buf_ != nullptr && cap_ > 0u) {
            buf_[0] = '\0';
        }
    }

    void AppendChar(char c) noexcept {
        if (buf_ == nullptr || len_ + 1u >= cap_) {
            return;
        }
        buf_[len_++] = c;
        buf_[len_]   = '\0';
    }

    void AppendCStr(const char* s) noexcept {
        if (s == nullptr || buf_ == nullptr) {
            return;
        }
        while (*s != '\0' && len_ + 1u < cap_) {
            buf_[len_++] = *s++;
        }
        if (cap_ > 0u) {
            buf_[len_] = '\0';
        }
    }

    void AppendInt(std::int32_t val) noexcept {
        if (buf_ == nullptr || len_ + 1u >= cap_) {
            return;
        }
        std::uint32_t uval = 0u;
        if (val < 0) {
            AppendChar('-');
            uval = static_cast<std::uint32_t>(-(static_cast<std::int64_t>(val)));
        } else {
            uval = static_cast<std::uint32_t>(val);
        }
        char tmp[16]{};
        int  n = 0;
        do {
            tmp[n++] = static_cast<char>('0' + (uval % 10u));
            uval /= 10u;
        } while (uval > 0u && n < 15);
        while (n > 0) {
            AppendChar(tmp[--n]);
        }
    }

    void AppendTwoDigits(std::int32_t val) noexcept {
        const std::int32_t clamped = SafeClampInt(val, 0, 99);
        AppendChar(static_cast<char>('0' + (clamped / 10)));
        AppendChar(static_cast<char>('0' + (clamped % 10)));
    }

    [[nodiscard]] const char* c_str() const noexcept { return buf_; }
    [[nodiscard]] std::size_t size() const noexcept { return len_; }
    [[nodiscard]] bool        empty() const noexcept { return len_ == 0u; }

private:
    char*       buf_;
    std::size_t cap_;
    std::size_t len_;
};

template <std::size_t N>
inline void CopyFixedStr(char (&dst)[N], const char* src) noexcept {
    if constexpr (N == 0u) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    std::size_t i = 0u;
    while (i + 1u < N && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

[[nodiscard]] inline std::uint32_t DecodeNextUtf8(const char*& p, const char* end) noexcept {
    if (p >= end || *p == '\0') {
        return 0u;
    }
    const auto b0 = static_cast<unsigned char>(*p++);
    if (b0 < 0x80u) {
        return b0;
    }
    if ((b0 & 0xE0u) == 0xC0u) {
        if (p < end && (*p & 0xC0) == 0x80) {
            const auto b1 = static_cast<unsigned char>(*p++);
            return ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
        }
        return 0xFFFDu;
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        if (p + 1 < end && (p[0] & 0xC0) == 0x80 && (p[1] & 0xC0) == 0x80) {
            const auto b1 = static_cast<unsigned char>(*p++);
            const auto b2 = static_cast<unsigned char>(*p++);
            return ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
        }
        return 0xFFFDu;
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        if (p + 2 < end && (p[0] & 0xC0) == 0x80 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
            const auto b1 = static_cast<unsigned char>(*p++);
            const auto b2 = static_cast<unsigned char>(*p++);
            const auto b3 = static_cast<unsigned char>(*p++);
            return ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
        }
        return 0xFFFDu;
    }
    return 0xFFFDu;
}

[[nodiscard]] inline ImFont* ResolveFont(const ImDrawList* dl, float& out_base_size) noexcept {
    out_base_size = 16.0f;
    if (dl != nullptr && dl->_Data != nullptr && dl->_Data->Font != nullptr) {
        ImFont*     f  = dl->_Data->Font;
        const float fs = (dl->_Data->FontSize > 1.0f) ? dl->_Data->FontSize : f->FontSize;
        if (fs > 1.0f && IsFiniteFloat(fs)) {
            out_base_size = fs;
        }
        if (f->FontSize > 1.0f && IsFiniteFloat(f->FontSize)) {
            return f;
        }
    }
    return nullptr;
}

// 内部直通助手：单趟完成已清洗 UTF-8 宽度/高度测算与缺字判定（每条文本最多 1 次 UTF-8 缺字扫描）
[[nodiscard]] inline float MeasureCleanUtf8Width(
    const ImDrawList* dl,
    float font_size,
    const char* clean_text,
    std::size_t clean_len,
    bool* out_has_missing = nullptr,
    ImFont* pre_resolved_font = nullptr,
    float* out_height = nullptr) noexcept {
    if (out_has_missing != nullptr) {
        *out_has_missing = false;
    }
    if (out_height != nullptr) {
        *out_height = 0.0f;
    }
    if (clean_text == nullptr || clean_len == 0u || *clean_text == '\0' ||
        font_size <= 0.5f || !IsFiniteFloat(font_size)) {
        return 0.0f;
    }
    ImFont* font = pre_resolved_font;
    if (font == nullptr) {
        float base_sz = 16.0f;
        font = ResolveFont(dl, base_sz);
    }
    const char* const end = clean_text + clean_len;

    if (font != nullptr && font->FontSize > 0.5f && IsFiniteFloat(font->FontSize)) {
        bool has_missing = false;
        const ImVec2 sz = render::MeasureTextUtf8WithFallbackEx(
            font, font_size, clean_text, end, nullptr, &has_missing);
        if (out_has_missing != nullptr) {
            *out_has_missing = has_missing;
        }
        if (out_height != nullptr && IsFiniteFloat(sz.y) && sz.y >= 0.0f) {
            *out_height = SafeClamp(sz.y, 0.0f, kSafeCoordLim);
        }
        if (IsFiniteFloat(sz.x) && sz.x >= 0.0f) {
            return SafeClamp(sz.x, 0.0f, kSafeCoordLim);
        }
    }

    if (out_has_missing != nullptr) {
        *out_has_missing = true;
    }
    const ImVec2 fb_sz = render::MeasureTextUtf8WithFallbackEx(
        static_cast<const ImFont*>(nullptr), font_size, clean_text, end, nullptr, nullptr);
    if (out_height != nullptr && IsFiniteFloat(fb_sz.y) && fb_sz.y >= 0.0f) {
        *out_height = SafeClamp(fb_sz.y, 0.0f, kSafeCoordLim);
    }
    if (IsFiniteFloat(fb_sz.x) && fb_sz.x >= 0.0f) {
        return SafeClamp(fb_sz.x, 0.0f, kSafeCoordLim);
    }

    float       est = 0.0f;
    const char* p   = clean_text;
    while (p < end && *p != '\0') {
        const std::uint32_t cp = DecodeNextUtf8(p, end);
        if (cp == 0u) {
            break;
        }
        est += (cp < 0x80u) ? (font_size * 0.56f) : (font_size * 1.0f);
    }
    if (out_height != nullptr) {
        *out_height = SafeClamp(font_size, 0.0f, kSafeCoordLim);
    }
    return SafeClamp(est, 0.0f, kSafeCoordLim);
}

// 零 GImGui 全局上下文依赖的精确字形宽度测量（单趟直通宿主字库与 FallbackGlyphAtlas 动态缺字度量）
[[nodiscard]] float MeasureTextWidthSafe(const ImDrawList* dl, float font_size, const char* text) noexcept {
    if (text == nullptr || *text == '\0' || font_size <= 0.5f || !IsFiniteFloat(font_size)) {
        return 0.0f;
    }
    float   base_sz = 16.0f;
    ImFont* font    = ResolveFont(dl, base_sz);

    if (font != nullptr && font->FontSize > 0.5f && IsFiniteFloat(font->FontSize)) {
        const ImVec2 sz = render::MeasureTextUtf8WithFallbackEx(font, font_size, text, nullptr, nullptr, nullptr);
        if (IsFiniteFloat(sz.x) && sz.x >= 0.0f) {
            return SafeClamp(sz.x, 0.0f, kSafeCoordLim);
        }
    }

    const ImVec2 fb_sz = render::MeasureTextUtf8WithFallbackEx(
        static_cast<const ImFont*>(nullptr), font_size, text, nullptr, nullptr, nullptr);
    if (IsFiniteFloat(fb_sz.x) && fb_sz.x >= 0.0f) {
        return SafeClamp(fb_sz.x, 0.0f, kSafeCoordLim);
    }

    const char* end = text + std::strlen(text);
    float       est = 0.0f;
    const char* p   = text;
    while (p < end && *p != '\0') {
        const std::uint32_t cp = DecodeNextUtf8(p, end);
        if (cp == 0u) {
            break;
        }
        est += (cp < 0x80u) ? (font_size * 0.56f) : (font_size * 1.0f);
    }
    return SafeClamp(est, 0.0f, kSafeCoordLim);
}

// ============================================================================
// 3. Stingray 自底向上坐标系 -> ImGui 自顶向下坐标系 1:1 逐像素几何映射器
// ============================================================================

inline void DrawStRect(
    ImDrawList* dl,
    float vh,
    float st_x,
    float st_y,
    float st_w,
    float st_h,
    ImU32 col) noexcept {
    if (dl == nullptr ||
        !IsFiniteFloat(vh) || !IsFiniteFloat(st_x) || !IsFiniteFloat(st_y) ||
        !IsFiniteFloat(st_w) || !IsFiniteFloat(st_h) ||
        !(st_w > 0.05f) || !(st_h > 0.05f) ||
        ((col >> IM_COL32_A_SHIFT) & 0xFFu) == 0u) {
        return;
    }
    if (!CanAppendVtxSafe(dl, 4u)) {
        return;
    }
    float base_sz = 16.0f;
    ScopedFontTexGuard tex_guard(dl, ResolveFont(dl, base_sz));

    float x0 = st_x;
    float y0 = vh - (st_y + st_h);
    float x1 = st_x + st_w;
    float y1 = vh - st_y;
    if (!IsFiniteFloat(x0) || !IsFiniteFloat(y0) || !IsFiniteFloat(x1) || !IsFiniteFloat(y1)) {
        return;
    }
    render::SnapPixelRect(x0, y0, x1, y1);
    if (x1 <= x0) {
        x1 = x0 + 1.0f;
    }
    if (y1 <= y0) {
        y1 = y0 + 1.0f;
    }
    dl->AddRectFilled(ClampPt(x0, y0), ClampPt(x1, y1), col, 0.0f);
}

// 内部直通绘制：复用已清洗与单趟测宽/缺字结果，零二次 UTF-8 扫描，带精确裁剪盒不可见短路与可选 1px 深黑投影
inline void DrawStTextCleanMeasured(
    ImDrawList* dl,
    float vh,
    ImFont* font,
    const char* clean_text,
    std::size_t clean_len,
    float st_x,
    float st_y,
    float draw_size,
    float safe_max_w,
    float measured,
    float measured_h,
    bool has_missing,
    ImU32 text_col,
    bool center_in_maxw,
    bool with_shadow = false) noexcept {
    if (dl == nullptr || clean_text == nullptr || clean_len == 0u ||
        ((text_col >> IM_COL32_A_SHIFT) & 0xFFu) == 0u) {
        return;
    }

    if (safe_max_w > 2.0f && measured > safe_max_w && measured > 0.5f) {
        const float prev_size = draw_size;
        draw_size = std::max(4.0f, draw_size * (safe_max_w / measured));
        // 字体宽度与字号严格线性成正比：无需二次重扫 UTF-8 测宽
        if (prev_size > 0.5f) {
            const float ratio = draw_size / prev_size;
            measured   *= ratio;
            measured_h *= ratio;
        }
    }

    float draw_x = st_x;
    if (center_in_maxw && safe_max_w > 0.0f) {
        draw_x = st_x + (safe_max_w - std::min(safe_max_w, measured)) * 0.5f;
    }
    const float draw_y = vh - (st_y + draw_size);
    const float eff_h  = (measured_h > draw_size) ? measured_h : draw_size;

    // 精确裁剪盒可见性短路：完全位于当前生效 ClipRect 之外的文本零顶点提交
    if (dl->_ClipRectStack.Size > 0) {
        const ImVec4& clip = dl->_ClipRectStack.back();
        if (!IsFiniteFloat(clip.x) || !IsFiniteFloat(clip.y) ||
            !IsFiniteFloat(clip.z) || !IsFiniteFloat(clip.w) ||
            clip.z <= clip.x || clip.w <= clip.y ||
            draw_x >= clip.z + 4.0f || (draw_x + measured + 4.0f) <= clip.x ||
            draw_y >= clip.w + 4.0f || (draw_y + eff_h + 4.0f) <= clip.y) {
            return;
        }
    }
    if (!CanAppendVtxSafe(dl, with_shadow ? 512u : 256u)) {
        return;
    }

    ScopedFontTexGuard tex_guard(dl, font);

    // 整数像素对齐；无背景模式增强清晰 1px 深黑投影（透明度随前景 Alpha 等比淡入淡出），保证雪地/亮天锐利可读
    // 无缺字走原生 AddText 快路径；命中宿主缺失汉字/4字节扩展字时无缝切入 FallbackGlyphAtlas 零 '?' 渲染
    const ImVec2 clamped_pos = ClampPt(draw_x, draw_y);
    const ImVec2 aligned_pos(
        render::SnapPixelCoord(clamped_pos.x),
        render::SnapPixelCoord(clamped_pos.y));
    if (with_shadow) {
        const std::uint32_t fg_a     = (text_col >> IM_COL32_A_SHIFT) & 0xFFu;
        const std::uint32_t shadow_a = (fg_a * 224u + 127u) / 255u;
        if (shadow_a > 0u) {
            const ImU32  shadow_col = IM_COL32(0u, 0u, 0u, shadow_a);
            const ImVec2 shadow_pos(aligned_pos.x + 1.0f, aligned_pos.y + 1.0f);
            if (font != nullptr && !has_missing) {
                dl->AddText(font, draw_size, shadow_pos, shadow_col, clean_text, clean_text + clean_len);
            } else {
                render::DrawTextUtf8WithFallbackKnown(
                    dl, font, draw_size, shadow_pos, shadow_col, clean_text, clean_text + clean_len, has_missing);
            }
        }
    }
    if (font != nullptr && !has_missing) {
        dl->AddText(font, draw_size, aligned_pos, text_col, clean_text, clean_text + clean_len);
    } else {
        render::DrawTextUtf8WithFallbackKnown(
            dl, font, draw_size, aligned_pos, text_col, clean_text, clean_text + clean_len, has_missing);
    }
}

// 自适应缩字文本绘制 (支持左对齐与居中，默认开启 1px 深黑投影)
inline void DrawStText(
    ImDrawList* dl,
    float vh,
    const char* text,
    float st_x,
    float st_y,
    float font_size,
    float max_width,
    RgbColor rgb,
    float alpha_01,
    bool center_in_maxw = false) noexcept {
    if (dl == nullptr || text == nullptr || *text == '\0' ||
        !IsFiniteFloat(vh) || !IsFiniteFloat(st_x) || !IsFiniteFloat(st_y) ||
        !IsFiniteFloat(font_size) || !IsFiniteFloat(alpha_01) ||
        !(font_size > 1.0f) || !(alpha_01 > 0.001f)) {
        return;
    }
    const ImU32 text_col = MakeCol01(rgb, SafeClamp(alpha_01, 0.0f, 1.0f));
    if (((text_col >> IM_COL32_A_SHIFT) & 0xFFu) == 0u) {
        return;
    }

    const float draw_size = SafeClamp(font_size, 4.0f, 160.0f);
    // 前置裁剪不可见短路：在 UTF-8 清洗与测宽之前拦截空裁剪区或必然越界项
    if (dl->_ClipRectStack.Size > 0) {
        const ImVec4& clip = dl->_ClipRectStack.back();
        if (!IsFiniteFloat(clip.x) || !IsFiniteFloat(clip.y) ||
            !IsFiniteFloat(clip.z) || !IsFiniteFloat(clip.w) ||
            clip.z <= clip.x || clip.w <= clip.y ||
            st_x >= clip.z + 4.0f || (vh - (st_y + draw_size)) >= clip.w + 4.0f) {
            return;
        }
    }
    if (!CanAppendVtxSafe(dl, 512u)) {
        return;
    }

    // 零堆分配栈上单趟 UTF-8 清洗（CopyUtf8Truncated 保证 NUL 结尾，免 256B 无用零填充）
    char clean_buf[256];
    const std::size_t clean_len = render::CopyUtf8Truncated(text, clean_buf, sizeof(clean_buf));
    if (clean_len == 0u) {
        return;
    }

    float   base_sz     = 16.0f;
    ImFont* font        = ResolveFont(dl, base_sz);
    bool    has_missing = false;
    float   measured_h  = draw_size;
    const float safe_max_w = IsFiniteFloat(max_width) ? std::max(0.0f, max_width) : 0.0f;
    const float measured   = MeasureCleanUtf8Width(
        dl, draw_size, clean_buf, clean_len, &has_missing, font, &measured_h);

    DrawStTextCleanMeasured(
        dl, vh, font, clean_buf, clean_len,
        st_x, st_y, draw_size, safe_max_w,
        measured, measured_h, has_missing, text_col, center_in_maxw, true);
}

// 顶行玩家名保底字号 + UTF-8 码点安全截断追加 "..." 绘制，返回实际绘制宽度供 LV.xxx 紧贴排布
[[nodiscard]] inline float DrawStNameEllipsized(
    ImDrawList* dl,
    float vh,
    ImFont* font,
    const char* disp_name,
    float st_x,
    float st_y,
    float target_sz,
    float min_sz,
    float max_w,
    ImU32 text_col) noexcept {
    if (dl == nullptr || disp_name == nullptr || *disp_name == '\0' ||
        !IsFiniteFloat(vh) || !IsFiniteFloat(st_x) || !IsFiniteFloat(st_y) ||
        !IsFiniteFloat(target_sz) || !IsFiniteFloat(max_w) ||
        !(target_sz > 1.0f) || !(max_w > 2.0f) ||
        ((text_col >> IM_COL32_A_SHIFT) & 0xFFu) == 0u) {
        return 0.0f;
    }

    char clean_name[256];
    const std::size_t clean_len = render::CopyUtf8Truncated(disp_name, clean_name, sizeof(clean_name));
    if (clean_len == 0u) {
        return 0.0f;
    }

    const float draw_target = SafeClamp(target_sz, 4.0f, 160.0f);
    const float draw_min    = SafeClamp(std::min(min_sz, draw_target), 4.0f, draw_target);
    bool        raw_missing = false;
    float       raw_h       = draw_target;
    const float raw_w       = MeasureCleanUtf8Width(
        dl, draw_target, clean_name, clean_len, &raw_missing, font, &raw_h);

    // 1. 完整放得下：按目标字号直接绘制（附 1px 深黑投影）
    if (raw_w <= max_w + 0.5f || raw_w <= 0.5f) {
        DrawStTextCleanMeasured(
            dl, vh, font, clean_name, clean_len,
            st_x, st_y, draw_target, max_w,
            raw_w, raw_h, raw_missing, text_col, false, true);
        return std::min(max_w, raw_w);
    }

    // 2. 在 [draw_min, draw_target] 内等比轻度缩字即可放下：不截断
    const float fit_sz = draw_target * (max_w / raw_w);
    if (fit_sz >= draw_min - 0.05f) {
        const float actual_sz = SafeClamp(fit_sz, draw_min, draw_target);
        const float ratio     = actual_sz / draw_target;
        const float drawn_w   = std::min(max_w, raw_w * ratio);
        const float y_adj     = st_y + (draw_target - actual_sz) * 0.35f;
        DrawStTextCleanMeasured(
            dl, vh, font, clean_name, clean_len,
            st_x, y_adj, actual_sz, max_w,
            raw_w * ratio, raw_h * ratio, raw_missing, text_col, false, true);
        return drawn_w;
    }

    // 3. 在保底字号 draw_min 下仍超出 max_w：按 UTF-8 完整码点二分截断并追加 "..."
    std::size_t cp_ends[256]{};
    std::size_t cp_count = 0u;
    const char* p        = clean_name;
    const char* end      = clean_name + clean_len;
    while (p < end && cp_count < 255u) {
        const char* prev = p;
        if (DecodeNextUtf8(p, end) == 0u || p <= prev) {
            break;
        }
        cp_ends[cp_count++] = static_cast<std::size_t>(p - clean_name);
    }

    bool        ell_missing = false;
    float       ell_h       = draw_min;
    const float ell_w       = MeasureCleanUtf8Width(dl, draw_min, "...", 3u, &ell_missing, font, &ell_h);
    const float avail_prefix_w = std::max(0.0f, max_w - ell_w);

    std::size_t best_bytes = 0u;
    if (cp_count > 0u && avail_prefix_w > 1.0f) {
        std::size_t lo = 0u;
        std::size_t hi = cp_count;
        while (lo < hi) {
            const std::size_t mid   = lo + (hi - lo + 1u) / 2u;
            const std::size_t bytes = cp_ends[mid - 1u];
            const float       pw    = MeasureCleanUtf8Width(dl, draw_min, clean_name, bytes, nullptr, font, nullptr);
            if (pw <= avail_prefix_w + 0.25f) {
                lo = mid;
            } else {
                hi = mid - 1u;
            }
        }
        if (lo > 0u) {
            best_bytes = cp_ends[lo - 1u];
        } else {
            best_bytes = cp_ends[0u]; // 至少保留首字符防仅剩 "..."
        }
    }

    char trunc_buf[264]{};
    if (best_bytes > 255u) {
        best_bytes = 255u;
    }
    if (best_bytes > 0u) {
        std::memcpy(trunc_buf, clean_name, best_bytes);
    }
    std::memcpy(trunc_buf + best_bytes, "...", 4u);
    const std::size_t trunc_len = best_bytes + 3u;

    bool        trunc_missing = false;
    float       trunc_h       = draw_min;
    const float trunc_w       = MeasureCleanUtf8Width(
        dl, draw_min, trunc_buf, trunc_len, &trunc_missing, font, &trunc_h);
    const float y_adj = st_y + (draw_target - draw_min) * 0.35f;
    DrawStTextCleanMeasured(
        dl, vh, font, trunc_buf, trunc_len,
        st_x, y_adj, draw_min, max_w,
        trunc_w, trunc_h, trunc_missing, text_col, false, true);
    return std::min(max_w, trunc_w);
}

// 统一顶行玩家名 + 等级 (LV.xxx) 排版绘制（本地存活 / 队友存活 / 阵亡队友全部共享）：
//   1. 顶行纵坐标在 [bar_y + 14*u, cardh - 2.5*u] 净高带内动态居中（0 碰血条、0 捅顶框）；
//   2. 先预留 LV.xxx 宽度，再把剩余宽度分给名字（保底字号 + UTF-8 安全省略号 + 1px 深黑投影）；
//   3. LV.xxx 紧贴实绘名字右侧 + 1px 四向深黑描边 + 柔和提亮主色，亮雪地/0%透明底依然清晰锐利。
inline void DrawSquadCardHeaderRow(
    ImDrawList* dl,
    float vh,
    const char* disp_name,
    const char* level_str,
    std::size_t level_len,
    float name_start_x,
    float room,
    float card_y,
    float bar_y,
    float cardh,
    float unit,
    float text_scale,
    bool is_local,
    RgbColor ink,
    float fg_alpha) noexcept {
    if (dl == nullptr || !(fg_alpha > 0.001f) || !(room > 4.0f) ||
        !IsFiniteFloat(text_scale) || text_scale <= 0.005f) {
        return;
    }
    const float clamped_alpha = SafeClamp(fg_alpha, 0.0f, 1.0f);
    const ImU32 ink_col       = MakeCol01(ink, clamped_alpha);
    if (((ink_col >> IM_COL32_A_SHIFT) & 0xFFu) == 0u) {
        return;
    }

    const float raw_name_sz  = SmoothScaleSize((is_local ? 24.0f : 26.0f) * unit, 40.0f * unit, text_scale);
    const float raw_grade_sz = SmoothScaleSize((is_local ? 18.0f : 21.0f) * unit, (is_local ? 25.0f : 30.0f) * unit, text_scale);
    const float name_draw_sz  = (raw_name_sz > 1.0f) ? SafeClamp(raw_name_sz, 4.0f, 160.0f) : 0.0f;
    const float grade_draw_sz = (raw_grade_sz > 1.0f) ? SafeClamp(raw_grade_sz, 4.0f, 160.0f) : 0.0f;
    if (!(name_draw_sz > 1.0f) && !(grade_draw_sz > 1.0f)) {
        return;
    }

    float   base_sz = 16.0f;
    ImFont* font    = ResolveFont(dl, base_sz);

    const float top_band_bot = bar_y + 14.0f * unit;
    const float top_band_top = cardh - 2.5f * unit;
    const float max_name_off = std::max(top_band_bot, top_band_top - name_draw_sz);
    const float name_st_y    = card_y + SafeClamp(
        top_band_bot + (top_band_top - top_band_bot - name_draw_sz) * 0.5f,
        top_band_bot,
        max_name_off);
    const float grade_st_y   = name_st_y + (name_draw_sz - grade_draw_sz) * 0.22f;

    const bool has_level = (level_str != nullptr && level_len > 0u && level_str[0] != '\0');
    float raw_grade_w    = 0.0f;
    float grade_h        = grade_draw_sz;
    bool  grade_missing  = false;
    if (has_level && grade_draw_sz > 1.0f) {
        raw_grade_w = MeasureCleanUtf8Width(
            dl, grade_draw_sz, level_str, level_len, &grade_missing, font, &grade_h);
    }
    const float grade_w   = has_level ? std::min(104.0f * unit, raw_grade_w) : 0.0f;
    const float name_room = std::max(56.0f * unit, room - (has_level ? (grade_w + 11.0f * unit) : 0.0f));
    const float min_name_sz = std::max(14.0f * unit, name_draw_sz * 0.72f);

    const float drawn_name_w = DrawStNameEllipsized(
        dl, vh, font, disp_name,
        name_start_x, name_st_y, name_draw_sz, min_name_sz, name_room, ink_col);

    if (has_level && grade_draw_sz > 1.0f && grade_w > 0.5f) {
        const float max_grade_x = name_start_x + std::max(0.0f, room - grade_w - 1.0f * unit);
        const float grade_x     = std::min(max_grade_x, name_start_x + drawn_name_w + 10.0f * unit);
        const float grade_max_w = std::max(grade_w, name_start_x + room - grade_x);

        const RgbColor grade_rgb{
            static_cast<std::uint8_t>(SafeClamp(std::floor(static_cast<float>(ink.r) + (255.0f - static_cast<float>(ink.r)) * 0.32f + 0.5f), 0.0f, 255.0f)),
            static_cast<std::uint8_t>(SafeClamp(std::floor(static_cast<float>(ink.g) + (246.0f - static_cast<float>(ink.g)) * 0.32f + 0.5f), 0.0f, 255.0f)),
            static_cast<std::uint8_t>(SafeClamp(std::floor(static_cast<float>(ink.b) + (224.0f - static_cast<float>(ink.b)) * 0.32f + 0.5f), 0.0f, 255.0f)),
        };
        const ImU32 outline_col = MakeCol01(RgbColor{4u, 6u, 10u}, clamped_alpha * 0.85f);
        const ImU32 grade_col   = MakeCol01(grade_rgb, clamped_alpha);

        // 1px 四向深黑描边 + 提亮槽位主色，保证雪地/亮天空 0% 无背景下 LV.xxx 一目了然
        DrawStTextCleanMeasured(dl, vh, font, level_str, level_len, grade_x - 1.0f, grade_st_y, grade_draw_sz, grade_max_w, raw_grade_w, grade_h, grade_missing, outline_col, false, false);
        DrawStTextCleanMeasured(dl, vh, font, level_str, level_len, grade_x + 1.0f, grade_st_y, grade_draw_sz, grade_max_w, raw_grade_w, grade_h, grade_missing, outline_col, false, false);
        DrawStTextCleanMeasured(dl, vh, font, level_str, level_len, grade_x, grade_st_y - 1.0f, grade_draw_sz, grade_max_w, raw_grade_w, grade_h, grade_missing, outline_col, false, false);
        DrawStTextCleanMeasured(dl, vh, font, level_str, level_len, grade_x, grade_st_y + 1.0f, grade_draw_sz, grade_max_w, raw_grade_w, grade_h, grade_missing, outline_col, false, false);
        DrawStTextCleanMeasured(dl, vh, font, level_str, level_len, grade_x, grade_st_y, grade_draw_sz, grade_max_w, raw_grade_w, grade_h, grade_missing, grade_col, false, false);
    }
}

// ============================================================================
// 4. 原生图标图集 (1024x1024) / 装备图集 (1024x1024) 采样与单次 PrimReserve 微网格回退
// ============================================================================

// 单次 PrimReserve 极速批量发射彩色微网格精灵（零纹理切换、零逐块函数调用开销）
// 返回 true 表示实际提交了微网格；若剩余顶点预算吃紧则自动跳过，优先保障核心卡片底框/血条/文字提交
inline bool EmitColorSpriteBatched(
    ImDrawList* dl,
    const textures::ColorSpriteDesc& sprite,
    float dst_x,
    float dst_y,
    float dst_w,
    float dst_h,
    float opacity_mul,
    std::uint32_t min_area_px = 0u,
    RgbColor tint_rgb = {255u, 255u, 255u},
    std::size_t reserve_for_core = kCoreCardVtxReserve) noexcept {
    if (dl == nullptr || dl->_Data == nullptr ||
        sprite.width == 0u || sprite.height == 0u ||
        dst_w <= 1.0f || dst_h <= 1.0f || opacity_mul <= 0.001f) {
        return false;
    }
    const float clamped_op = SafeClamp(opacity_mul, 0.0f, 1.0f);
    const auto  op_u32     = static_cast<std::uint32_t>(clamped_op * 256.0f + 0.5f);
    const auto  runs       = textures::GetColorRuns(sprite);
    if (op_u32 == 0u || runs.empty()) {
        return false;
    }

    const float safe_dx = SafeClamp(dst_x, -kSafeCoordLim, kSafeCoordLim);
    const float safe_dy = SafeClamp(dst_y, -kSafeCoordLim, kSafeCoordLim);
    const float safe_dw = SafeClamp(dst_w, 1.0f, kSafeCoordLim);
    const float safe_dh = SafeClamp(dst_h, 1.0f, kSafeCoordLim);

    std::size_t valid_count = 0u;
    for (const auto& r : runs) {
        if (min_area_px > 0u && static_cast<std::uint32_t>(r.w) * static_cast<std::uint32_t>(r.h) < min_area_px) {
            continue;
        }
        if (((static_cast<std::uint32_t>(r.a) * op_u32 + 128u) >> 8u) > 0u) {
            ++valid_count;
        }
    }
    if (valid_count == 0u || !CanAppendVtxSafe(dl, valid_count * 4u + reserve_for_core)) {
        return false;
    }

    float base_sz = 16.0f;
    ScopedFontTexGuard tex_guard(dl, ResolveFont(dl, base_sz));
    const ImVec2 white_uv = dl->_Data->TexUvWhitePixel;

    const float sx = safe_dw / static_cast<float>(sprite.width);
    const float sy = safe_dh / static_cast<float>(sprite.height);

    dl->PrimReserve(static_cast<int>(valid_count * 6u), static_cast<int>(valid_count * 4u));
    ImDrawVert*  vtx = dl->_VtxWritePtr;
    ImDrawIdx*   idx = dl->_IdxWritePtr;
    unsigned int cur = dl->_VtxCurrentIdx;

    const bool need_tint = (tint_rgb.r != 255u || tint_rgb.g != 255u || tint_rgb.b != 255u);
    for (const auto& r : runs) {
        if (min_area_px > 0u && static_cast<std::uint32_t>(r.w) * static_cast<std::uint32_t>(r.h) < min_area_px) {
            continue;
        }
        std::uint32_t a = (static_cast<std::uint32_t>(r.a) * op_u32 + 128u) >> 8u;
        if (a == 0u) {
            continue;
        }
        if (a > 255u) a = 255u;
        const std::uint8_t cr = need_tint ? static_cast<std::uint8_t>((static_cast<std::uint32_t>(r.r) * tint_rgb.r + 127u) >> 8u) : r.r;
        const std::uint8_t cg = need_tint ? static_cast<std::uint8_t>((static_cast<std::uint32_t>(r.g) * tint_rgb.g + 127u) >> 8u) : r.g;
        const std::uint8_t cb = need_tint ? static_cast<std::uint8_t>((static_cast<std::uint32_t>(r.b) * tint_rgb.b + 127u) >> 8u) : r.b;
        const ImU32 col = IM_COL32(cr, cg, cb, a);

        const float x0 = safe_dx + static_cast<float>(r.x) * sx;
        const float y0 = safe_dy + static_cast<float>(r.y) * sy;
        const float x1 = safe_dx + static_cast<float>(r.x + r.w) * sx;
        const float y1 = safe_dy + static_cast<float>(r.y + r.h) * sy;

        vtx[0].pos.x = x0; vtx[0].pos.y = y0; vtx[0].uv = white_uv; vtx[0].col = col;
        vtx[1].pos.x = x1; vtx[1].pos.y = y0; vtx[1].uv = white_uv; vtx[1].col = col;
        vtx[2].pos.x = x1; vtx[2].pos.y = y1; vtx[2].uv = white_uv; vtx[2].col = col;
        vtx[3].pos.x = x0; vtx[3].pos.y = y1; vtx[3].uv = white_uv; vtx[3].col = col;

        idx[0] = static_cast<ImDrawIdx>(cur);
        idx[1] = static_cast<ImDrawIdx>(cur + 1u);
        idx[2] = static_cast<ImDrawIdx>(cur + 2u);
        idx[3] = static_cast<ImDrawIdx>(cur);
        idx[4] = static_cast<ImDrawIdx>(cur + 2u);
        idx[5] = static_cast<ImDrawIdx>(cur + 3u);

        vtx += 4;
        idx += 6;
        cur += 4u;
    }

    dl->_VtxWritePtr   = vtx;
    dl->_IdxWritePtr   = idx;
    dl->_VtxCurrentIdx = cur;
    return true;
}

// 单次 PrimReserve 极速批量发射单通道 Alpha 轮廓精灵（用于无 SRV 环境下的 194 款原版武器/背包轮廓）
inline void EmitAlphaRunsBatched(
    ImDrawList* dl,
    const textures::EquipmentIconDesc& icon,
    float box_x,
    float box_y,
    float box_w,
    float box_h,
    ImU32 tint_col) noexcept {
    if (dl == nullptr || dl->_Data == nullptr ||
        icon.width == 0u || icon.height == 0u ||
        box_w <= 1.0f || box_h <= 1.0f) {
        return;
    }
    const std::uint32_t base_a = (tint_col >> IM_COL32_A_SHIFT) & 0xFFu;
    if (base_a == 0u) {
        return;
    }
    const auto runs = textures::GetAlphaRuns(icon);
    if (runs.empty()) {
        return;
    }

    const bool skip_tiny = (runs.size() > 96u);
    std::size_t valid_count = 0u;
    for (const auto& r : runs) {
        if (skip_tiny && r.w == 1u && r.h == 1u && r.a < 160u) {
            continue;
        }
        if (((base_a * static_cast<std::uint32_t>(r.a) + 128u) >> 8u) > 0u) {
            ++valid_count;
        }
    }
    if (valid_count == 0u || !CanAppendVtxSafe(dl, valid_count * 4u + kIconMeshVtxReserve)) {
        return;
    }

    float base_sz = 16.0f;
    ScopedFontTexGuard tex_guard(dl, ResolveFont(dl, base_sz));
    const ImVec2 white_uv = dl->_Data->TexUvWhitePixel;

    const float safe_bx = SafeClamp(box_x, -kSafeCoordLim, kSafeCoordLim);
    const float safe_by = SafeClamp(box_y, -kSafeCoordLim, kSafeCoordLim);
    const float safe_bw = SafeClamp(box_w, 1.0f, kSafeCoordLim);
    const float safe_bh = SafeClamp(box_h, 1.0f, kSafeCoordLim);

    const float scale  = std::min(safe_bw / static_cast<float>(icon.width), safe_bh / static_cast<float>(icon.height));
    const float draw_w = static_cast<float>(icon.width) * scale;
    const float draw_h = static_cast<float>(icon.height) * scale;
    const float ox     = safe_bx + (safe_bw - draw_w) * 0.5f;
    const float oy     = safe_by + (safe_bh - draw_h) * 0.5f;
    const ImU32 rgb_m  = tint_col & ~(0xFFu << IM_COL32_A_SHIFT);

    dl->PrimReserve(static_cast<int>(valid_count * 6u), static_cast<int>(valid_count * 4u));
    ImDrawVert*  vtx = dl->_VtxWritePtr;
    ImDrawIdx*   idx = dl->_IdxWritePtr;
    unsigned int cur = dl->_VtxCurrentIdx;

    for (const auto& r : runs) {
        if (skip_tiny && r.w == 1u && r.h == 1u && r.a < 160u) {
            continue;
        }
        std::uint32_t a = (base_a * static_cast<std::uint32_t>(r.a) + 128u) >> 8u;
        if (a == 0u) {
            continue;
        }
        if (a > 255u) a = 255u;
        const ImU32 col = rgb_m | (a << IM_COL32_A_SHIFT);
        const float x0  = ox + static_cast<float>(r.x) * scale;
        const float y0  = oy + static_cast<float>(r.y) * scale;
        const float x1  = ox + static_cast<float>(r.x + r.w) * scale;
        const float y1  = oy + static_cast<float>(r.y + r.h) * scale;

        vtx[0].pos.x = x0; vtx[0].pos.y = y0; vtx[0].uv = white_uv; vtx[0].col = col;
        vtx[1].pos.x = x1; vtx[1].pos.y = y0; vtx[1].uv = white_uv; vtx[1].col = col;
        vtx[2].pos.x = x1; vtx[2].pos.y = y1; vtx[2].uv = white_uv; vtx[2].col = col;
        vtx[3].pos.x = x0; vtx[3].pos.y = y1; vtx[3].uv = white_uv; vtx[3].col = col;

        idx[0] = static_cast<ImDrawIdx>(cur);
        idx[1] = static_cast<ImDrawIdx>(cur + 1u);
        idx[2] = static_cast<ImDrawIdx>(cur + 2u);
        idx[3] = static_cast<ImDrawIdx>(cur);
        idx[4] = static_cast<ImDrawIdx>(cur + 2u);
        idx[5] = static_cast<ImDrawIdx>(cur + 3u);

        vtx += 4;
        idx += 6;
        cur += 4u;
    }

    dl->_VtxWritePtr   = vtx;
    dl->_IdxWritePtr   = idx;
    dl->_VtxCurrentIdx = cur;
}

// 为原生 GPU 图标发射 4 向 1px 深黑描边 Quad + 前景 Quad（同纹理 0 批次切换；顶点数吃紧时自动降级为单向投影或仅前景）
inline void EmitOutlinedImageQuad(
    ImDrawList* dl,
    ImTextureID tex_id,
    float x0,
    float y0,
    float x1,
    float y1,
    float u0,
    float v0,
    float u1,
    float v1,
    ImU32 fg_col,
    float fg_alpha) noexcept {
    const auto outline_a = static_cast<std::uint8_t>(SafeClamp(fg_alpha, 0.0f, 1.0f) * 205.0f + 0.5f);
    if (outline_a > 0u) {
        const ImU32 outline_col = IM_COL32(0u, 0u, 0u, outline_a);
        if (CanAppendVtxSafe(dl, 20u)) {
            dl->AddImage(tex_id, ClampPt(x0 - 1.0f, y0), ClampPt(x1 - 1.0f, y1), ImVec2(u0, v0), ImVec2(u1, v1), outline_col);
            dl->AddImage(tex_id, ClampPt(x0 + 1.0f, y0), ClampPt(x1 + 1.0f, y1), ImVec2(u0, v0), ImVec2(u1, v1), outline_col);
            dl->AddImage(tex_id, ClampPt(x0, y0 - 1.0f), ClampPt(x1, y1 - 1.0f), ImVec2(u0, v0), ImVec2(u1, v1), outline_col);
            dl->AddImage(tex_id, ClampPt(x0, y0 + 1.0f), ClampPt(x1, y1 + 1.0f), ImVec2(u0, v0), ImVec2(u1, v1), outline_col);
        } else if (CanAppendVtxSafe(dl, 8u)) {
            dl->AddImage(tex_id, ClampPt(x0 + 1.0f, y0 + 1.0f), ClampPt(x1 + 1.0f, y1 + 1.0f), ImVec2(u0, v0), ImVec2(u1, v1), outline_col);
        }
    }
    dl->AddImage(
        tex_id,
        ClampPt(x0, y0),
        ClampPt(x1, y1),
        ImVec2(u0, v0),
        ImVec2(u1, v1),
        fg_col);
}

// 绘制 194 款原版无损装备图标（Stingray 自底向上矩形框 -> GPU 1024 多级 Mip 图集优先 / 内嵌微网格回退）
inline void DrawStEquipmentIcon(
    ImDrawList* dl,
    float vh,
    const textures::EquipmentIconDesc* icon,
    const SquadHudTextures& tex,
    float st_x,
    float st_y,
    float st_w,
    float st_h,
    RgbColor ink,
    float fg_alpha) noexcept {
    if (dl == nullptr || icon == nullptr || icon->width == 0u || icon->height == 0u ||
        !IsFiniteFloat(vh) || !IsFiniteFloat(st_x) || !IsFiniteFloat(st_y) ||
        !IsFiniteFloat(st_w) || !IsFiniteFloat(st_h) || !IsFiniteFloat(fg_alpha) ||
        !(st_w > 1.0f) || !(st_h > 1.0f) || !(fg_alpha > 0.001f)) {
        return;
    }
    const float im_x = st_x;
    const float im_y = vh - (st_y + st_h);
    const ImU32 col  = MakeCol01(ink, fg_alpha);

    if (tex.equipment_atlas_1024 != ImTextureID{0}) {
        if (!CanAppendVtxSafe(dl, 4u)) {
            return;
        }
        const float src_w  = static_cast<float>(icon->width);
        const float src_h  = static_cast<float>(icon->height);
        const float scale  = std::min(st_w / src_w, st_h / src_h);
        const float draw_w = src_w * scale;
        const float draw_h = src_h * scale;
        float x0           = im_x + (st_w - draw_w) * 0.5f;
        float y0           = im_y + (st_h - draw_h) * 0.5f;
        float x1           = x0 + draw_w;
        float y1           = y0 + draw_h;
        render::SnapPixelRect(x0, y0, x1, y1);
        if (x1 <= x0) x1 = x0 + 1.0f;
        if (y1 <= y0) y1 = y0 + 1.0f;

        const ImTextureID chosen_tex = render::SelectSharpMipTexture(
            tex.equipment_atlas_1024,
            tex.equipment_atlas_mip1,
            ImTextureID{0},
            src_w, src_h,
            x1 - x0, y1 - y0);
        const float eff_dim = ResolveEffectiveAtlasDim(
            1024.0f, chosen_tex,
            tex.equipment_atlas_1024, tex.equipment_atlas_mip1, ImTextureID{0});

        float u0 = icon->u0;
        float v0 = icon->v0;
        float u1 = icon->u1;
        float v1 = icon->v1;
        ApplyHalfTexelInset(u0, v0, u1, v1, eff_dim, eff_dim);
        u0 = SafeClamp(u0, 0.0f, 1.0f);
        v0 = SafeClamp(v0, 0.0f, 1.0f);
        u1 = SafeClamp(u1, 0.0f, 1.0f);
        v1 = SafeClamp(v1, 0.0f, 1.0f);

        // 前置 4 向 1px 深黑描边 Quad（同纹理零批次切换），保障 0% 全透明雪地下的装备轮廓四向边缘锐利可读
        EmitOutlinedImageQuad(dl, chosen_tex, x0, y0, x1, y1, u0, v0, u1, v1, col, fg_alpha);
        return;
    }

    EmitAlphaRunsBatched(dl, *icon, im_x, im_y, st_w, st_h, col);
}

// 消费 D3D12TexManager::ResolveUnifiedHudIcon 返回的统一原生图标描述符：
//   - NativeIcons1024Static / NativeIcons1024Dynamic: 优先采样 native_icons_atlas_1024 多级 Mip (0/1/2)
//     + 1024.0f UV 归一化 + 半纹素内缩 + 严格等比居中；无 GPU 1024 原生图集时若附带 equip_desc 则回退装备图集/微网格；
//   - Equipment1024: 委托 DrawStEquipmentIcon；
//   - None: 返回 false 交由调用方回退原生通用图标。
[[nodiscard]] inline bool DrawStResolvedIcon(
    ImDrawList* dl,
    float vh,
    const render::ResolvedHudIconRef& resolved,
    const SquadHudTextures& tex,
    float st_x,
    float st_y,
    float st_w,
    float st_h,
    RgbColor ink,
    float fg_alpha) noexcept {
    if (dl == nullptr ||
        !IsFiniteFloat(vh) || !IsFiniteFloat(st_x) || !IsFiniteFloat(st_y) ||
        !IsFiniteFloat(st_w) || !IsFiniteFloat(st_h) || !IsFiniteFloat(fg_alpha) ||
        !(st_w > 1.0f) || !(st_h > 1.0f) || !(fg_alpha > 0.001f)) {
        return (resolved.source != render::HudIconAtlasSource::None);
    }

    if (resolved.source == render::HudIconAtlasSource::NativeIcons1024Static ||
        resolved.source == render::HudIconAtlasSource::NativeIcons1024Dynamic) {
        const bool can_sample_1024 =
            (resolved.source == render::HudIconAtlasSource::NativeIcons1024Static)
                ? render::D3D12TexManager::IsNativeIconsZoneAUsable(tex.native_icons_atlas_1024)
                : (tex.native_icons_atlas_1024 != ImTextureID{0});
        if (can_sample_1024 &&
            resolved.box1024.w > 0u && resolved.box1024.h > 0u &&
            static_cast<std::uint32_t>(resolved.box1024.x) + static_cast<std::uint32_t>(resolved.box1024.w) <= textures::kNativeIconAtlasDim &&
            static_cast<std::uint32_t>(resolved.box1024.y) + static_cast<std::uint32_t>(resolved.box1024.h) <= textures::kNativeIconAtlasDim) {
            if (!CanAppendVtxSafe(dl, 4u)) {
                return true;
            }
            const float src_w  = static_cast<float>(resolved.box1024.w);
            const float src_h  = static_cast<float>(resolved.box1024.h);
            const float scale  = std::min(st_w / src_w, st_h / src_h);
            const float draw_w = src_w * scale;
            const float draw_h = src_h * scale;
            const float im_x   = st_x;
            const float im_y   = vh - (st_y + st_h);
            float x0           = im_x + (st_w - draw_w) * 0.5f;
            float y0           = im_y + (st_h - draw_h) * 0.5f;
            float x1           = x0 + draw_w;
            float y1           = y0 + draw_h;
            render::SnapPixelRect(x0, y0, x1, y1);
            if (x1 <= x0) x1 = x0 + 1.0f;
            if (y1 <= y0) y1 = y0 + 1.0f;

            constexpr float kAtlasDim = static_cast<float>(textures::kNativeIconAtlasDim);
            const ImTextureID chosen_tex = render::SelectSharpMipTexture(
                tex.native_icons_atlas_1024,
                tex.native_icons_atlas_mip1,
                tex.native_icons_atlas_mip2,
                src_w, src_h,
                x1 - x0, y1 - y0);
            const float eff_dim = ResolveEffectiveAtlasDim(
                kAtlasDim, chosen_tex,
                tex.native_icons_atlas_1024, tex.native_icons_atlas_mip1, tex.native_icons_atlas_mip2);

            const float inv = 1.0f / kAtlasDim;
            float u0 = static_cast<float>(resolved.box1024.x) * inv;
            float v0 = static_cast<float>(resolved.box1024.y) * inv;
            float u1 = static_cast<float>(resolved.box1024.x + resolved.box1024.w) * inv;
            float v1 = static_cast<float>(resolved.box1024.y + resolved.box1024.h) * inv;
            ApplyHalfTexelInset(u0, v0, u1, v1, eff_dim, eff_dim);
            u0 = SafeClamp(u0, 0.0f, 1.0f);
            v0 = SafeClamp(v0, 0.0f, 1.0f);
            u1 = SafeClamp(u1, 0.0f, 1.0f);
            v1 = SafeClamp(v1, 0.0f, 1.0f);

            EmitOutlinedImageQuad(dl, chosen_tex, x0, y0, x1, y1, u0, v0, u1, v1, MakeCol01(ink, fg_alpha), fg_alpha);
            return true;
        }
        if (resolved.equip_desc != nullptr) {
            DrawStEquipmentIcon(dl, vh, resolved.equip_desc, tex, st_x, st_y, st_w, st_h, ink, fg_alpha);
            return true;
        }
        return false;
    }

    if (resolved.source == render::HudIconAtlasSource::Equipment1024 &&
        resolved.equip_desc != nullptr) {
        DrawStEquipmentIcon(dl, vh, resolved.equip_desc, tex, st_x, st_y, st_w, st_h, ink, fg_alpha);
        return true;
    }

    return false;
}

// 绘制原生 1024x1024 四大补给图标 (Ammo / 原生0°水平Stim 96x32 / 原生G-12 HE 52x86 / Backpack)
// 单一真相坐标来自 textures::kNativeIconBoxes[4] (1024.0f UV 归一化；Ammo 铺满，其余按真实宽高比等比居中)
// 离线无 SRV 时无缝回退至内嵌紧凑 ColorRectRun 微网格 (与 DrawColorSpriteImmediate 同源且零 GImGui 依赖、支持着色)
inline void DrawStNativeSupplyIcon(
    ImDrawList* dl,
    float vh,
    textures::HudColorIconId icon_id,
    const SquadHudTextures& tex,
    float st_x,
    float st_y,
    float st_w,
    float st_h,
    RgbColor ink,
    float fg_alpha) noexcept {
    if (dl == nullptr ||
        !IsFiniteFloat(vh) || !IsFiniteFloat(st_x) || !IsFiniteFloat(st_y) ||
        !IsFiniteFloat(st_w) || !IsFiniteFloat(st_h) || !IsFiniteFloat(fg_alpha) ||
        !(st_w > 1.0f) || !(st_h > 1.0f) || !(fg_alpha > 0.001f)) {
        return;
    }

    const auto idx = static_cast<std::size_t>(icon_id) < 4u ? static_cast<std::size_t>(icon_id) : 0u;
    const auto& sp = textures::GetHudColorIconSprite(icon_id);

    if (tex.native_icons_atlas_1024 != ImTextureID{0}) {
        if (!CanAppendVtxSafe(dl, 4u)) {
            return;
        }
        const textures::AtlasPixelBox& b = textures::kNativeIconBoxes[idx];
        float box_x = st_x;
        float box_y = vh - (st_y + st_h);
        float box_w = st_w;
        float box_h = st_h;
        // 除 Ammo 紧裁剪直接铺满目标框外，其余补给图标均按原生像素框宽高比等比居中
        if (icon_id != textures::HudColorIconId::Ammo && b.w > 0u && b.h > 0u) {
            const float k  = std::min(st_w / static_cast<float>(b.w), st_h / static_cast<float>(b.h));
            const float cw = static_cast<float>(b.w) * k;
            const float ch = static_cast<float>(b.h) * k;
            box_x += (st_w - cw) * 0.5f;
            box_y += (st_h - ch) * 0.5f;
            box_w = cw;
            box_h = ch;
        }
        float x0 = box_x;
        float y0 = box_y;
        float x1 = box_x + box_w;
        float y1 = box_y + box_h;
        render::SnapPixelRect(x0, y0, x1, y1);
        if (x1 <= x0) x1 = x0 + 1.0f;
        if (y1 <= y0) y1 = y0 + 1.0f;

        constexpr float kAtlasDim = static_cast<float>(textures::kNativeIconAtlasDim);
        const ImTextureID chosen_tex = render::SelectSharpMipTexture(
            tex.native_icons_atlas_1024,
            tex.native_icons_atlas_mip1,
            tex.native_icons_atlas_mip2,
            static_cast<float>(b.w),
            static_cast<float>(b.h),
            x1 - x0,
            y1 - y0);
        const float eff_dim = ResolveEffectiveAtlasDim(
            kAtlasDim, chosen_tex,
            tex.native_icons_atlas_1024, tex.native_icons_atlas_mip1, tex.native_icons_atlas_mip2);

        const float inv = 1.0f / kAtlasDim;
        float u0 = static_cast<float>(b.x) * inv;
        float v0 = static_cast<float>(b.y) * inv;
        float u1 = static_cast<float>(b.x + b.w) * inv;
        float v1 = static_cast<float>(b.y + b.h) * inv;
        ApplyHalfTexelInset(u0, v0, u1, v1, eff_dim, eff_dim);
        u0 = SafeClamp(u0, 0.0f, 1.0f);
        v0 = SafeClamp(v0, 0.0f, 1.0f);
        u1 = SafeClamp(u1, 0.0f, 1.0f);
        v1 = SafeClamp(v1, 0.0f, 1.0f);

        EmitOutlinedImageQuad(dl, chosen_tex, x0, y0, x1, y1, u0, v0, u1, v1, MakeCol01(ink, fg_alpha), fg_alpha);
        return;
    }

    float draw_w = st_w;
    float draw_h = st_h;
    float im_x   = st_x;
    float im_y   = vh - (st_y + st_h);

    if (icon_id != textures::HudColorIconId::Ammo && sp.width > 0u && sp.height > 0u) {
        const float k = std::min(st_w / static_cast<float>(sp.width), st_h / static_cast<float>(sp.height));
        draw_w = static_cast<float>(sp.width) * k;
        draw_h = static_cast<float>(sp.height) * k;
        im_x += (st_w - draw_w) * 0.5f;
        im_y += (st_h - draw_h) * 0.5f;
    }

    (void)EmitColorSpriteBatched(dl, sp, im_x, im_y, draw_w, draw_h, fg_alpha, 0u, ink, kIconMeshVtxReserve);
}

// ============================================================================
// 5. C++20 编译期内省提取器 (无缝兼容 shared_types.hpp / settings.hpp 扩展字段)
// ============================================================================

template <typename SnapT>
[[nodiscard]] bool ReadSnapshotMenuOpen(const SnapT& snap) noexcept {
    if constexpr (requires { snap.in_pause_or_mod_menu; }) {
        if (snap.in_pause_or_mod_menu) return true;
    }
    if constexpr (requires { snap.menu_open; }) {
        if (snap.menu_open) return true;
    }
    if constexpr (requires { snap.is_menu_open; }) {
        if (snap.is_menu_open) return true;
    }
    return false;
}

template <typename SnapT>
[[nodiscard]] std::int32_t ReadSnapshotReinforcements(const SnapT& snap) noexcept {
    if constexpr (requires { snap.reinforcements_left; }) {
        return static_cast<std::int32_t>(snap.reinforcements_left);
    } else if constexpr (requires { snap.reinforcement_count; }) {
        return static_cast<std::int32_t>(snap.reinforcement_count);
    } else if constexpr (requires { snap.reinforcements; }) {
        return static_cast<std::int32_t>(snap.reinforcements);
    } else {
        return -1; // -1 表示未知，默认展示 "等待增援 / Awaiting Reinforcements"
    }
}

template <typename MemberT>
[[nodiscard]] std::int32_t ReadMemberLevel(const MemberT& m) noexcept {
    if constexpr (requires { m.level; }) {
        return static_cast<std::int32_t>(m.level);
    } else if constexpr (requires { m.player_level; }) {
        return static_cast<std::int32_t>(m.player_level);
    } else if constexpr (requires { m.career_level; }) {
        return static_cast<std::int32_t>(m.career_level);
    } else {
        return 0;
    }
}

template <typename MemberT>
[[nodiscard]] std::uint64_t ReadMemberBoosterHash(const MemberT& m) noexcept {
    if constexpr (requires { m.booster_hash; }) {
        return static_cast<std::uint64_t>(m.booster_hash);
    } else if constexpr (requires { m.booster; }) {
        return static_cast<std::uint64_t>(m.booster);
    } else {
        return 0u;
    }
}

template <typename MemberT>
[[nodiscard]] std::uint64_t ReadMemberThrowableHash(const MemberT& m) noexcept {
    if constexpr (requires { m.throwable_hash; }) {
        return static_cast<std::uint64_t>(m.throwable_hash);
    } else if constexpr (requires { m.grenade_item_hash; }) {
        return static_cast<std::uint64_t>(m.grenade_item_hash);
    } else if constexpr (requires { m.throwable_icon_hash; }) {
        return static_cast<std::uint64_t>(m.throwable_icon_hash);
    } else {
        return 0u;
    }
}

// P1~P4 默认玩家槽位标准调色板
inline constexpr RgbColor kSquadSlotPalette[4] = {
    {255u, 179u,  77u}, // P1 暖橙
    {105u, 182u, 255u}, // P2 天蓝
    {212u, 132u, 255u}, // P3 霓虹紫
    {112u, 220u, 148u}, // P4 薄荷绿
};

template <typename ArrT>
[[nodiscard]] bool TryExtractValidRgbTriplet(const ArrT& arr, RgbColor& out_rgb, bool allow_zero = false) noexcept {
    using ElemT = std::remove_cvref_t<decltype(arr[0])>;
    if constexpr (std::is_floating_point_v<ElemT>) {
        const float r = static_cast<float>(arr[0]);
        const float g = static_cast<float>(arr[1]);
        const float b = static_cast<float>(arr[2]);
        if (!IsFiniteFloat(r) || !IsFiniteFloat(g) || !IsFiniteFloat(b) || r < 0.0f || g < 0.0f || b < 0.0f) {
            return false;
        }
        const float max_c = std::max({r, g, b});
        if (!allow_zero && max_c <= 0.004f) {
            return false;
        }
        if (max_c <= 1.001f) {
            out_rgb = RgbColor{
                static_cast<std::uint8_t>(SafeClamp(r * 255.0f, 0.0f, 255.0f) + 0.5f),
                static_cast<std::uint8_t>(SafeClamp(g * 255.0f, 0.0f, 255.0f) + 0.5f),
                static_cast<std::uint8_t>(SafeClamp(b * 255.0f, 0.0f, 255.0f) + 0.5f),
            };
            return true;
        }
        if (r <= 255.0f && g <= 255.0f && b <= 255.0f) {
            out_rgb = RgbColor{
                static_cast<std::uint8_t>(r + 0.5f),
                static_cast<std::uint8_t>(g + 0.5f),
                static_cast<std::uint8_t>(b + 0.5f),
            };
            return true;
        }
        return false;
    } else {
        const auto r = static_cast<std::int32_t>(arr[0]);
        const auto g = static_cast<std::int32_t>(arr[1]);
        const auto b = static_cast<std::int32_t>(arr[2]);
        if (r < 0 || r > 255 || g < 0 || g > 255 || b < 0 || b > 255) {
            return false;
        }
        if (!allow_zero && r == 0 && g == 0 && b == 0) {
            return false;
        }
        out_rgb = RgbColor{
            static_cast<std::uint8_t>(r),
            static_cast<std::uint8_t>(g),
            static_cast<std::uint8_t>(b),
        };
        return true;
    }
}

template <typename MemberT>
[[nodiscard]] bool TryReadMemberSlotRgb(const MemberT& m, RgbColor& out_rgb) noexcept {
    bool explicit_valid = false;
    bool has_flag_field = false;
    if constexpr (requires { m.has_rgb; }) {
        has_flag_field = true;
        explicit_valid = static_cast<bool>(m.has_rgb);
        if (!explicit_valid) return false;
    } else if constexpr (requires { m.rgb_valid; }) {
        has_flag_field = true;
        explicit_valid = static_cast<bool>(m.rgb_valid);
        if (!explicit_valid) return false;
    }

    if constexpr (requires { m.rgb[0]; m.rgb[1]; m.rgb[2]; }) {
        if (TryExtractValidRgbTriplet(m.rgb, out_rgb, has_flag_field && explicit_valid)) return true;
    }
    if constexpr (requires { m.color_rgb[0]; m.color_rgb[1]; m.color_rgb[2]; }) {
        if (TryExtractValidRgbTriplet(m.color_rgb, out_rgb, has_flag_field && explicit_valid)) return true;
    }
    if constexpr (requires { m.slot_rgb[0]; m.slot_rgb[1]; m.slot_rgb[2]; }) {
        if (TryExtractValidRgbTriplet(m.slot_rgb, out_rgb, has_flag_field && explicit_valid)) return true;
    }
    return false;
}

template <typename MemberT>
[[nodiscard]] bool ReadMemberSupplyCached(const MemberT& m) noexcept {
    if constexpr (requires { m.supply_cached; }) {
        if (m.supply_cached) return true;
    }
    if constexpr (requires { m.stims_cached; }) {
        if (m.stims_cached) return true;
    }
    if constexpr (requires { m.is_supply_cached; }) {
        if (m.is_supply_cached) return true;
    }
    return false;
}

template <typename StratT>
[[nodiscard]] bool ReadStratagemIncoming(const StratT& st, float& out_rem_sec) noexcept {
    out_rem_sec = st.cooldown_remaining;
    if constexpr (requires { st.arrival_sec; }) {
        if (IsFiniteFloat(st.arrival_sec) && st.arrival_sec > 0.05f) {
            out_rem_sec = st.arrival_sec;
            return true;
        }
    }
    if constexpr (requires { st.arrival_remaining; }) {
        if (IsFiniteFloat(st.arrival_remaining) && st.arrival_remaining > 0.05f) {
            out_rem_sec = st.arrival_remaining;
            return true;
        }
    }
    if constexpr (requires { st.is_incoming; }) {
        if (st.is_incoming) return true;
    }
    if constexpr (requires { st.incoming; }) {
        if (st.incoming) return true;
    }
    if constexpr (requires { st.phase; }) {
        if (static_cast<int>(st.phase) == 1) return true;
    }
    if (st.is_ready && IsFiniteFloat(st.cooldown_remaining) && st.cooldown_remaining > 0.05f) {
        return true;
    }
    return false;
}

template <typename SquadCfgT>
[[nodiscard]] bool ReadPreviewEnabled(const SquadCfgT& cfg) noexcept {
    if constexpr (requires { cfg.preview_mock_data; }) {
        if (cfg.preview_mock_data) return true;
    }
    if constexpr (requires { cfg.preview; }) {
        if (cfg.preview) return true;
    }
    return false;
}

template <typename SquadCfgT>
[[nodiscard]] bool ReadCtrlOverride(const SquadCfgT& cfg) noexcept {
    if constexpr (requires { cfg.ctrl_active; }) {
        if (cfg.ctrl_active) return true;
    }
    return false;
}

// ============================================================================
// 6. 配置百分比滑条与双层透明度 (fg_alpha / bg_alpha) 解析器
// ============================================================================

// 自适应读取百分比滑条 (*_pct) 与归一化字段，确保 ESC 滑条拖动与单测直接赋值双路径零延迟生效
[[nodiscard]] inline float ResolveSquadScale(const SquadHudSettings& cfg) noexcept {
    const float pct = SafeFinite(cfg.scale_pct, 100.0f);
    const float raw = SafeFinite(cfg.scale, 1.0f);
    if (std::fabs(pct - 100.0f) > 0.01f) {
        return SafeClamp(pct * 0.01f, 0.0f, 1.50f);
    }
    return SafeClamp(raw, 0.0f, 1.50f);
}

// 背景透明度 (0..1, 默认 0.0 = 完全透明无背景, 1.0 = 纯黑不透明底板)
[[nodiscard]] inline float ResolveSquadBgOpacity(const SquadHudSettings& cfg) noexcept {
    const float pct = SafeFinite(cfg.bg_opacity_pct, 0.0f);
    const float raw = SafeFinite(cfg.bg_opacity, 0.0f);
    if (std::fabs(pct) > 0.01f) {
        return SafeClamp(pct * 0.01f, 0.0f, 1.0f);
    }
    return SafeClamp(raw, 0.0f, 1.0f);
}

// 前景总透明度 (0..1, 默认 1.0 = 文字/血条/图标/左竖条全清晰；0 关闭自定义 HUD)
[[nodiscard]] inline float ResolveSquadFgOpacity(const SquadHudSettings& cfg) noexcept {
    const float pct = SafeFinite(cfg.font_opacity_pct, 100.0f);
    const float raw = SafeFinite(cfg.text_opacity, 1.0f);
    if (std::fabs(pct - 100.0f) > 0.01f) {
        return SafeClamp(pct * 0.01f, 0.0f, 1.0f);
    }
    return SafeClamp(raw, 0.0f, 1.0f);
}

[[nodiscard]] inline float ResolveSquadTextScale(const SquadHudSettings& cfg) noexcept {
    const float pct = SafeFinite(cfg.text_size_pct, 100.0f);
    const float raw = SafeFinite(cfg.text_scale, 1.0f);
    if (std::fabs(pct - 100.0f) > 0.01f) {
        return SafeClamp(pct * 0.01f, 0.0f, 2.0f);
    }
    return SafeClamp(raw, 0.0f, 2.0f);
}

[[nodiscard]] inline float ResolveSquadIconScale(const SquadHudSettings& cfg) noexcept {
    const float pct = SafeFinite(cfg.icon_scale_pct, 100.0f);
    const float raw = SafeFinite(cfg.icon_scale, 1.0f);
    if (std::fabs(pct - 100.0f) > 0.01f) {
        return SafeClamp(pct * 0.01f, 0.50f, 2.0f);
    }
    return SafeClamp(raw, 0.50f, 2.0f);
}

// ============================================================================
// 7. 原版 BAR8OriginalHUD 武器/背包/四战备辅助绘制与状态计算
// ============================================================================

inline constexpr std::uint64_t kHashC4Detonator   = 0x51F50D6321F52F3DULL;
inline constexpr std::uint64_t kHashC4Entity      = 0x9B75217D8312DD67ULL;
inline constexpr std::uint64_t kHashC4PackRes     = 0x2A18F81C44A26771ULL;
inline constexpr std::uint64_t kHashSupplyPack    = 0x4EF9A47109239A58ULL;
inline constexpr std::uint64_t kHashJumpPack      = 0x59C5CA839449B379ULL;
inline constexpr std::uint64_t kHashHoverPack     = 0x5EC80F4F1CDB66CFULL;
inline constexpr std::uint64_t kHashShieldPack    = 0x12C8D71AC3897A5CULL;
inline constexpr std::uint64_t kHashBallisticShd  = 0x967ED15E0BAE363BULL;
inline constexpr std::uint64_t kHashDirShield     = 0xA4E796F84801B40AULL;
inline constexpr std::uint64_t kHashWarpPack      = 0xB49756795D9B0E68ULL;

[[nodiscard]] inline bool IsWarpPack(const BackpackSnapshot& p) noexcept {
    return p.valid && p.item_hash == kHashWarpPack;
}

[[nodiscard]] inline bool IsC4Weapon(const WeaponSlotSnapshot& w) noexcept {
    return w.valid && (w.item_hash == kHashC4Detonator || w.item_hash == kHashC4Entity);
}

// 1:1 复刻 src_05_squad.lua:12965-13006 LIFT-182 传送包 3 格热裕度条绘制
inline void DrawStWarpPackCells(
    ImDrawList* dl,
    float vh,
    const BackpackSnapshot& p,
    float st_x,
    float st_y,
    float st_w,
    float st_h,
    float gap,
    RgbColor team_ink,
    float fg_alpha) noexcept {
    if (dl == nullptr || !p.valid ||
        !IsFiniteFloat(vh) || !IsFiniteFloat(st_x) || !IsFiniteFloat(st_y) ||
        !IsFiniteFloat(st_w) || !IsFiniteFloat(st_h) || !IsFiniteFloat(gap) || !IsFiniteFloat(fg_alpha) ||
        !(st_w > gap * 2.0f + 3.0f) || !(st_h > 1.0f) || !(fg_alpha > 0.002f)) {
        return;
    }

    // 热裕度：cooldown_ratio 表示当前热量比例 [0, 1]，或由 (1 - ratio) 导出（含轻微浮点容差防满裕度闪烁为未知）
    float heat_pct = -1.0f;
    if (IsFiniteFloat(p.cooldown_ratio) && p.cooldown_ratio >= 0.0001f && p.cooldown_ratio <= 1.001f) {
        heat_pct = SafeClamp(p.cooldown_ratio * 100.0f, 0.0f, 100.0f);
    } else if (IsFiniteFloat(p.ratio) && p.ratio >= -0.001f && p.ratio <= 1.001f) {
        heat_pct = SafeClamp((1.0f - SafeClamp(p.ratio, 0.0f, 1.0f)) * 100.0f, 0.0f, 100.0f);
    }
    const bool  known    = (heat_pct >= 0.0f && heat_pct <= 100.0f);
    const float headroom = known ? ((100.0f - heat_pct) * 0.03f) : 0.0f;

    static constexpr RgbColor kWarpCellColors[3] = {
        { 86u, 176u, 255u}, // blue
        {255u, 205u,  80u}, // yellow
        {255u,  90u,  90u}, // red
    };
    static constexpr RgbColor kUnknownCol{130u, 130u, 130u};

    const float cell_w  = (st_w - gap * 2.0f) / 3.0f;
    if (cell_w <= 1.0f) {
        return;
    }
    const float border  = std::max(0.75f, std::min(st_h / 8.0f, cell_w / 4.0f));
    const float inner_w = std::max(0.0f, cell_w - 2.0f * border);
    const float inner_h = std::max(0.0f, st_h - 2.0f * border);
    const float op      = SafeClamp(fg_alpha, 0.0f, 1.0f);

    for (int i = 0; i < 3; ++i) {
        const float frac = known ? SafeClamp(headroom - static_cast<float>(i), 0.0f, 1.0f) : 0.0f;
        const RgbColor col = !known ? kUnknownCol : ((frac >= 1.0f) ? team_ink : kWarpCellColors[i]);
        const float left = st_x + static_cast<float>(i) * (cell_w + gap);

        DrawStRect(dl, vh, left, st_y, cell_w, st_h, MakeColAlpha255(col, 38.0f * op));
        DrawStRect(dl, vh, left, st_y, cell_w, border, MakeColAlpha255(col, 145.0f * op));
        DrawStRect(dl, vh, left, st_y + st_h - border, cell_w, border, MakeColAlpha255(col, 145.0f * op));
        DrawStRect(dl, vh, left, st_y, border, st_h, MakeColAlpha255(col, 145.0f * op));
        DrawStRect(dl, vh, left + cell_w - border, st_y, border, st_h, MakeColAlpha255(col, 145.0f * op));

        if (known) {
            if (frac > 0.0f && inner_w > 0.05f && inner_h > 0.05f) {
                DrawStRect(dl, vh, left + border, st_y + border,
                           inner_w * frac, inner_h,
                           MakeColAlpha255(col, 255.0f * op));
            }
        } else {
            DrawStRect(dl, vh, left + cell_w * 0.3f, st_y + st_h * 0.5f - border * 0.5f,
                       cell_w * 0.4f, border, MakeColAlpha255(col, 145.0f * op));
        }
    }
}

// 1:1 复刻 src_05_squad.lua:13008-13027 & 13758-13764 本地玩家背包文本读数（空背包返回空串，右上角完全留白不画未装备与占位圈）
void FormatLocalBackpackText(
    const SquadMemberSnapshot& m,
    bool /*is_en*/,
    StackTextBuilder& out) noexcept {
    out.Clear();
    const BackpackSnapshot& p = m.backpack;
    if (!p.valid && p.kind == BackpackKind::None) {
        return;
    }

    // 1. B-1 补给背包: amount/capacity（防异常超大值破坏顶排宽度计算）
    if (p.kind == BackpackKind::SupplyPack || p.item_hash == kHashSupplyPack) {
        if (p.charges_current >= 0 && p.charges_current <= 99999 &&
            p.charges_max > 0 && p.charges_max <= 99999) {
            out.AppendInt(p.charges_current);
            out.AppendChar('/');
            out.AppendInt(p.charges_max);
        } else {
            out.AppendCStr("--/--");
        }
        return;
    }

    // 2. 喷气背包 / 悬浮背包: XX%
    if (p.kind == BackpackKind::JumpPack || p.kind == BackpackKind::HoverPack ||
        p.item_hash == kHashJumpPack || p.item_hash == kHashHoverPack) {
        float ready_pct = -1.0f;
        if (IsFiniteFloat(p.ratio) && p.ratio >= 0.0f && p.ratio <= 1.0f && (p.ratio > 0.0f || p.cooldown_ratio <= 0.0f)) {
            ready_pct = p.ratio * 100.0f;
        } else if (IsFiniteFloat(p.cooldown_ratio) && p.cooldown_ratio >= 0.0f && p.cooldown_ratio <= 1.0f) {
            ready_pct = (1.0f - p.cooldown_ratio) * 100.0f;
        }
        if (ready_pct >= 0.0f) {
            out.AppendInt(static_cast<std::int32_t>(SafeClamp(ready_pct, 0.0f, 100.0f)));
            out.AppendChar('%');
        } else {
            out.AppendCStr("--%");
        }
        return;
    }

    // 3. 能量护盾包 / 弹道护盾 / 定向护盾: XX%
    if (p.kind == BackpackKind::ShieldPack ||
        p.item_hash == kHashShieldPack || p.item_hash == kHashBallisticShd || p.item_hash == kHashDirShield) {
        if (IsFiniteFloat(p.ratio) && p.ratio >= 0.0f && p.ratio <= 1.0f) {
            out.AppendInt(static_cast<std::int32_t>(SafeClamp(p.ratio, 0.0f, 1.0f) * 100.0f));
            out.AppendChar('%');
        } else {
            out.AppendCStr("--%");
        }
        return;
    }

    // 4. LIFT-182 传送包文本测量占位 (实际绘制走 DrawStWarpPackCells)
    if (p.item_hash == kHashWarpPack) {
        out.AppendCStr("-- -- --");
        return;
    }

    // 5. C4 炸药包 / 支援武器专用弹药包 / 便携地狱火 / 其他计次背包
    if (p.charges_current >= 0 && p.charges_current <= 99999 &&
        (p.charges_max > 0 || p.kind == BackpackKind::C4Pack ||
         p.kind == BackpackKind::AmmoPack_AC_RR_Spear_Airburst || p.kind == BackpackKind::PortableHellbomb)) {
        out.AppendInt(p.charges_current);
        return;
    }
    out.AppendCStr("--");
}

struct FormattedWeaponAmmo {
    char         text[48]{};
    std::int8_t  tint{0};       // 0=normal(ink), -1=loss(red), 1=gain(ice blue)
    float        opacity{1.0f}; // 低弹量呼吸脉冲透明度
    bool         has_heat_bar{false};
    float        heat_ratio{0.0f};
};

// 1:1 复刻 src_05_squad.lua:13169-13189 BAR8OriginalHUD.ammo 武器读数与闪烁状态计算
FormattedWeaponAmmo EvaluateWeaponAmmo(
    const WeaponSlotSnapshot& w,
    const BackpackSnapshot& pack,
    bool is_en,
    float anim_time_sec,
    std::int32_t& io_last_rounds,
    std::int8_t& io_tint,
    float& io_flash_timer) noexcept {
    FormattedWeaponAmmo res{};
    StackTextBuilder sb(res.text, sizeof(res.text));

    if (!w.valid) {
        sb.AppendCStr("--/--");
        io_last_rounds = -1;
        io_flash_timer = 0.0f;
        return res;
    }

    // 1. 热量武器 (激光步枪/双刃镰/类星体/激光大炮/匕首): "热量 XX%" + 底部热量条
    if (w.is_heat_weapon) {
        const float hr  = SafeClamp(w.heat_ratio, 0.0f, 1.0f);
        const auto  pct = static_cast<std::int32_t>(hr * 100.0f + 0.5f);
        io_last_rounds  = -1;
        io_flash_timer  = 0.0f;
        sb.AppendCStr(is_en ? "Heat " : "热量 ");
        sb.AppendInt(pct);
        sb.AppendChar('%');
        res.tint         = (hr >= 0.995f) ? static_cast<std::int8_t>(-1) : static_cast<std::int8_t>(0);
        res.opacity      = 1.0f;
        res.has_heat_bar = true;
        res.heat_ratio   = hr;
        return res;
    }

    // 2. C4 遥控引爆器 (0x51F50D6321F52F3D): 严格单整数计数，无 C4 包或不可读/异常越界时显示 "--"
    if (IsC4Weapon(w)) {
        const bool has_c4_pack = pack.valid &&
            (pack.kind == BackpackKind::C4Pack || pack.item_hash == kHashC4PackRes || pack.item_hash == kHashC4Entity);
        const std::int32_t raw_c4 = has_c4_pack ? pack.charges_current
                                                : ((w.rounds_in_mag > 0) ? w.rounds_in_mag : -1);
        const std::int32_t c4_count = (raw_c4 >= 0 && raw_c4 <= 999) ? raw_c4 : -1;
        if (c4_count >= 0) {
            if (io_last_rounds >= 0 && c4_count != io_last_rounds) {
                io_tint        = (c4_count < io_last_rounds) ? static_cast<std::int8_t>(-1) : static_cast<std::int8_t>(1);
                io_flash_timer = 0.25f;
            }
            io_last_rounds = c4_count;
            sb.AppendInt(c4_count);
            if (io_flash_timer > 0.0f) {
                res.tint = io_tint;
            }
        } else {
            io_last_rounds = -1;
            io_flash_timer = 0.0f;
            sb.AppendCStr("--");
        }
        return res;
    }

    // 3. 无弹匣容量充能/近战武器 (如电弧发射器 0x96DE9CD50F7306E6 / 近战冷兵器)
    if (w.mag_capacity <= 0 && w.rounds_in_mag <= 0 && w.spare_mags <= 0) {
        io_last_rounds = -1;
        io_flash_timer = 0.0f;
        sb.AppendCStr("--/--");
        return res;
    }

    // 4. 标准弹匣/单发装填武器: rounds/reserve_rounds (64 位算术防有符号溢出)
    const std::int64_t sum_rounds = static_cast<std::int64_t>(w.rounds_in_mag) +
                                    static_cast<std::int64_t>(SafeClampInt(w.chambered_round, 0, 16));
    const std::int32_t cur_rounds = (w.rounds_in_mag >= 0)
                                        ? static_cast<std::int32_t>(std::clamp<std::int64_t>(sum_rounds, 0LL, 999999LL))
                                        : -1;
    if (cur_rounds >= 0) {
        if (io_last_rounds >= 0 && cur_rounds != io_last_rounds) {
            io_tint        = (cur_rounds < io_last_rounds) ? static_cast<std::int8_t>(-1) : static_cast<std::int8_t>(1);
            io_flash_timer = 0.25f;
        }
        io_last_rounds = cur_rounds;
    } else {
        io_last_rounds = -1;
        io_flash_timer = 0.0f;
    }

    const bool low_ammo = (cur_rounds >= 0 && w.mag_capacity > 0 &&
                           static_cast<float>(cur_rounds) < static_cast<float>(w.mag_capacity) * 0.25f);
    if (low_ammo) {
        res.tint    = -1;
        res.opacity = SafeClamp(0.725f + 0.275f * std::cos(SafeFinite(anim_time_sec, 0.0f) * kPi * 4.0f), 0.45f, 1.0f);
    } else if (io_flash_timer > 0.0f) {
        res.tint    = io_tint;
        res.opacity = 1.0f;
    }

    if (cur_rounds >= 0) {
        sb.AppendInt(cur_rounds);
    } else {
        sb.AppendCStr("--");
    }
    sb.AppendChar('/');

    if (w.spare_mags < 0 || w.spare_mags > 999999) {
        sb.AppendCStr("--");
    } else if (w.spare_mags == 0) {
        sb.AppendChar('0');
    } else if (w.mag_capacity > 1 && w.max_mags > 0 && w.max_mags <= 16 && w.spare_mags <= w.max_mags + 2) {
        // spare_mags 为备用弹匣数 -> 换算为原版总备弹发数 (M.reserve_rounds = reserve * capacity)
        const std::int64_t total_reserve = static_cast<std::int64_t>(w.spare_mags) * static_cast<std::int64_t>(w.mag_capacity);
        sb.AppendInt(static_cast<std::int32_t>(std::min<std::int64_t>(total_reserve, 999999LL)));
    } else if (w.mag_capacity <= 0) {
        sb.AppendInt(w.spare_mags);
        sb.AppendCStr(is_en ? " mag" : "匣");
    } else {
        sb.AppendInt(w.spare_mags);
    }
    return res;
}

// 按住 CTRL 展开队友四战备栏时的紧凑像素风战备符号绘制 (46*u x 46*u)
// 对齐 BATabArt 四色调色板与 fg_alpha 直出不压暗规则
void DrawStStratagemSymbol(
    ImDrawList* dl,
    float vh,
    const StratagemSlotSnapshot& st,
    float st_x,
    float st_y,
    float size,
    float fg_alpha) noexcept {
    if (dl == nullptr || size <= 3.0f || fg_alpha <= 0.001f) {
        return;
    }
    const float op = SafeClamp(fg_alpha, 0.0f, 1.0f);
    // BATabArt.palette = {{255,255,239}, {218,106,92}, {88,185,211}, {111,155,90}}
    static constexpr RgbColor kCreamWhite  {255u, 255u, 239u};
    static constexpr RgbColor kOffensiveRed{218u, 106u,  92u};
    static constexpr RgbColor kSupportBlue { 88u, 185u, 211u};
    static constexpr RgbColor kDefenseGreen{111u, 155u,  90u};

    const bool is_defense = (st.name_zh[0] != '\0') &&
        (std::strstr(st.name_zh, "哨戒") != nullptr ||
         std::strstr(st.name_zh, "地雷") != nullptr ||
         std::strstr(st.name_zh, "阵地") != nullptr ||
         std::strstr(st.name_zh, "特斯拉") != nullptr ||
         std::strstr(st.name_zh, "掩体") != nullptr ||
         std::strstr(st.name_zh, "中继") != nullptr);
    const bool is_orbital = !st.is_eagle && !st.is_resupply && !is_defense && (st.name_zh[0] != '\0') &&
        (std::strstr(st.name_zh, "轨道") != nullptr ||
         std::strstr(st.name_zh, "弹幕") != nullptr ||
         std::strstr(st.name_zh, "精准") != nullptr);

    const RgbColor accent_rgb = (st.is_eagle || is_orbital) ? kOffensiveRed
                              : is_defense                  ? kDefenseGreen
                                                            : kSupportBlue;
    const ImU32 accent_col  = MakeCol01(accent_rgb, op);
    const ImU32 core_col    = MakeCol01(kCreamWhite, op);
    const auto  outline_a   = static_cast<std::uint8_t>(SafeClamp(op, 0.0f, 1.0f) * 215.0f + 0.5f);
    const ImU32 outline_col = IM_COL32(0u, 0u, 0u, outline_a);
    const float p           = size / 16.0f;

    // 紧贴每一段几何图形外扩 1px 的深黑轮廓，保证 0% 全透明雪白地面下纯白机身/准星/蓝框格清晰浮出不隐身
    auto draw_outline_rect = [&](float rx, float ry, float rw, float rh) noexcept {
        if (outline_a > 0u) {
            DrawStRect(dl, vh, rx - 1.0f, ry - 1.0f, rw + 2.0f, rh + 2.0f, outline_col);
        }
    };

    if (st.is_eagle) {
        // 飞鹰掠袭三角翼像素徽标 (先绘完整 1px 深黑外轮廓，再叠红橙边翼 + 奶油白机身，内部无黑缝)
        draw_outline_rect(st_x + 2.0f * p, st_y + 5.8f * p, 12.0f * p, 3.2f * p);
        draw_outline_rect(st_x + 5.0f * p, st_y + 2.0f * p,  6.0f * p, 1.6f * p);
        draw_outline_rect(st_x + 5.0f * p, st_y + 5.0f * p,  6.0f * p, 5.0f * p);
        draw_outline_rect(st_x + 7.0f * p, st_y + 3.0f * p,  2.0f * p, 11.0f * p);

        DrawStRect(dl, vh, st_x + 2.0f * p, st_y + 5.8f * p, 12.0f * p, 3.2f * p, accent_col);
        DrawStRect(dl, vh, st_x + 5.0f * p, st_y + 2.0f * p,  6.0f * p, 1.6f * p, accent_col);
        DrawStRect(dl, vh, st_x + 5.0f * p, st_y + 5.0f * p,  6.0f * p, 5.0f * p, core_col);
        DrawStRect(dl, vh, st_x + 7.0f * p, st_y + 3.0f * p,  2.0f * p, 11.0f * p, core_col);
    } else if (st.is_resupply) {
        // 空投补给四格弹药箱像素徽标 (外框 1px 深黑描边 + 饱和主题蓝底 + 内四格各自 1px 深黑分槽)
        draw_outline_rect(st_x + 1.5f * p, st_y + 1.5f * p, 13.0f * p, 13.0f * p);
        DrawStRect(dl, vh, st_x + 1.5f * p, st_y + 1.5f * p, 13.0f * p, 13.0f * p, MakeCol01(accent_rgb, op * 0.68f));
        draw_outline_rect(st_x + 2.5f * p, st_y + 2.5f * p,  4.8f * p,  4.8f * p);
        draw_outline_rect(st_x + 8.7f * p, st_y + 2.5f * p,  4.8f * p,  4.8f * p);
        draw_outline_rect(st_x + 2.5f * p, st_y + 8.7f * p,  4.8f * p,  4.8f * p);
        draw_outline_rect(st_x + 8.7f * p, st_y + 8.7f * p,  4.8f * p,  4.8f * p);
        DrawStRect(dl, vh, st_x + 2.5f * p, st_y + 2.5f * p,  4.8f * p,  4.8f * p, core_col);
        DrawStRect(dl, vh, st_x + 8.7f * p, st_y + 2.5f * p,  4.8f * p,  4.8f * p, core_col);
        DrawStRect(dl, vh, st_x + 2.5f * p, st_y + 8.7f * p,  4.8f * p,  4.8f * p, core_col);
        DrawStRect(dl, vh, st_x + 8.7f * p, st_y + 8.7f * p,  4.8f * p,  4.8f * p, core_col);
    } else {
        // 轨道/支援/哨戒战术准星信标像素徽标 (先绘外框+准星统一 1px 深黑轮廓，保持内部四象限透明透底)
        draw_outline_rect(st_x + 2.6f * p,  st_y + 2.6f * p, 10.8f * p,  1.4f * p);
        draw_outline_rect(st_x + 2.6f * p,  st_y + 12.0f * p, 10.8f * p, 1.4f * p);
        draw_outline_rect(st_x + 2.6f * p,  st_y + 2.6f * p,  1.4f * p, 10.8f * p);
        draw_outline_rect(st_x + 12.0f * p, st_y + 2.6f * p,  1.4f * p, 10.8f * p);
        draw_outline_rect(st_x + 7.2f * p,  st_y + 1.2f * p,  1.6f * p, 13.6f * p);
        draw_outline_rect(st_x + 1.2f * p,  st_y + 7.2f * p, 13.6f * p,  1.6f * p);

        DrawStRect(dl, vh, st_x + 2.6f * p,  st_y + 2.6f * p, 10.8f * p,  1.4f * p, accent_col);
        DrawStRect(dl, vh, st_x + 2.6f * p,  st_y + 12.0f * p, 10.8f * p, 1.4f * p, accent_col);
        DrawStRect(dl, vh, st_x + 2.6f * p,  st_y + 2.6f * p,  1.4f * p, 10.8f * p, accent_col);
        DrawStRect(dl, vh, st_x + 12.0f * p, st_y + 2.6f * p,  1.4f * p, 10.8f * p, accent_col);
        DrawStRect(dl, vh, st_x + 7.2f * p,  st_y + 1.2f * p,  1.6f * p, 13.6f * p, core_col);
        DrawStRect(dl, vh, st_x + 1.2f * p,  st_y + 7.2f * p, 13.6f * p,  1.6f * p, core_col);
    }
}

// 20 种官方强化剂视觉特征表（1..20 严格对齐原版 BABoosterArt，按 booster_id / booster_hash 区分配色、代号与几何纹样）
struct BoosterVisualSpec {
    RgbColor     bg_rgb;
    RgbColor     fg_rgb;
    const char*  code;
    std::uint8_t motif; // 0=四角护角, 1=顶部双翼条, 2=两侧柱饰, 3=上下菱切条
};

inline constexpr BoosterVisualSpec kBoosterVisualSpecs[20] = {
    {{228u,  76u,  86u}, {255u, 236u, 236u}, "HP", 0u}, // 01 Vitality Enhancement
    {{ 78u, 212u, 120u}, {235u, 255u, 242u}, "ST", 1u}, // 02 Stamina Enhancement
    {{236u, 168u,  68u}, {255u, 246u, 224u}, "MS", 2u}, // 03 Muscle Enhancement
    {{ 76u, 198u, 240u}, {232u, 250u, 255u}, "UV", 3u}, // 04 UAV Recon Booster
    {{246u, 206u,  74u}, {255u, 252u, 228u}, "R+", 0u}, // 05 Increased Reinforcement Budget
    {{186u, 224u,  92u}, {245u, 255u, 228u}, "RF", 1u}, // 06 Flexible Reinforcement Budget
    {{244u, 134u,  62u}, {255u, 242u, 230u}, "HO", 2u}, // 07 Hellpod Space Optimization
    {{176u, 118u, 244u}, {244u, 234u, 255u}, "LC", 3u}, // 08 Localization Confusion
    {{ 68u, 206u, 184u}, {230u, 255u, 250u}, "EX", 0u}, // 09 Expert Extraction Pilot
    {{ 96u, 168u, 255u}, {236u, 246u, 255u}, "EK", 1u}, // 10 Motivational Shocks
    {{ 92u, 242u, 212u}, {232u, 255u, 250u}, "EI", 2u}, // 11 Experimental Infusion
    {{250u,  96u,  54u}, {255u, 238u, 230u}, "FB", 3u}, // 12 Firebomb Hellpods
    {{132u, 232u, 116u}, {238u, 255u, 235u}, "SS", 0u}, // 13 Sample Scanner
    {{232u,  82u, 142u}, {255u, 234u, 244u}, "DS", 1u}, // 14 Dead Sprint
    {{226u, 188u,  96u}, {255u, 248u, 230u}, "AR", 2u}, // 15 Armed Resupply Pods
    {{ 74u, 194u, 148u}, {232u, 255u, 244u}, "SE", 3u}, // 16 Sample Extricator
    {{122u, 152u, 252u}, {238u, 242u, 255u}, "SP", 0u}, // 17 Stun Pods
    {{148u, 136u, 208u}, {242u, 240u, 255u}, "CI", 1u}, // 18 Concealed Insertion
    {{146u, 224u, 255u}, {238u, 252u, 255u}, "IE", 2u}, // 19 Integrated Extinguishers
    {{216u, 154u,  72u}, {255u, 245u, 228u}, "AT", 3u}, // 20 Surplus EAT Allocation
};

[[nodiscard]] std::size_t ResolveBoosterVisualIndex(
    std::uint32_t booster_id,
    std::uint64_t booster_hash) noexcept {
    if (booster_id >= 1u && booster_id <= 20u) {
        return static_cast<std::size_t>(booster_id - 1u);
    }
    if ((booster_hash & 0xFFFFFFFFFF000000ULL) == 0ULL &&
        (booster_hash & 0xFF0000ULL) == 0xB00000ULL) {
        const std::uint64_t id = booster_hash & 0xFFFFULL;
        if (id >= 1u && id <= 20u) {
            return static_cast<std::size_t>(id - 1u);
        }
    }
    if (booster_hash >= 1u && booster_hash <= 20u) {
        return static_cast<std::size_t>(booster_hash - 1u);
    }
    // 任意 64 位 booster_hash 确定性雪崩映射到 20 类强化剂视觉样式
    std::uint64_t h = booster_hash ^ (booster_hash >> 33u);
    h *= 0xFF51AFD7ED558CCDULL;
    h ^= (h >> 33u);
    return static_cast<std::size_t>(h % 20u);
}

// 绘制按 20 种强化剂区分底色、纹样与短代号的专属六角战术徽标 (32*u x 32*u)
void DrawStBoosterBadge(
    ImDrawList* dl,
    float vh,
    float st_x,
    float st_y,
    float size,
    std::uint32_t booster_id,
    std::uint64_t booster_hash,
    float fg_alpha,
    float text_alpha) noexcept {
    if (dl == nullptr || size <= 3.0f || fg_alpha <= 0.001f) {
        return;
    }
    const BoosterVisualSpec& spec = kBoosterVisualSpecs[ResolveBoosterVisualIndex(booster_id, booster_hash)];
    const ImU32 fill_col   = MakeCol01(spec.bg_rgb, fg_alpha * 0.36f);
    const ImU32 dark_core  = MakeCol01(RgbColor{14u, 18u, 24u}, fg_alpha * 0.62f);
    const ImU32 border_col = MakeCol01(spec.bg_rgb, fg_alpha * 0.96f);
    const ImU32 accent_col = MakeCol01(spec.fg_rgb, fg_alpha * 0.92f);
    const float p          = size / 12.0f;

    // 暗底 + 主题色光晕层 + 外框
    DrawStRect(dl, vh, st_x + 1.0f * p, st_y + 1.0f * p, 10.0f * p, 10.0f * p, dark_core);
    DrawStRect(dl, vh, st_x + 1.5f * p, st_y + 1.5f * p,  9.0f * p,  9.0f * p, fill_col);
    DrawStRect(dl, vh, st_x + 1.0f * p, st_y + 1.0f * p, 10.0f * p,  1.1f * p, border_col);
    DrawStRect(dl, vh, st_x + 1.0f * p, st_y + 9.9f * p, 10.0f * p,  1.1f * p, border_col);
    DrawStRect(dl, vh, st_x + 1.0f * p, st_y + 1.0f * p,  1.1f * p, 10.0f * p, border_col);
    DrawStRect(dl, vh, st_x + 9.9f * p, st_y + 1.0f * p,  1.1f * p, 10.0f * p, border_col);

    // 4 种几何纹样差异化特征（杜绝千篇一律的白十字框）
    if (spec.motif == 0u) {
        // 四角强化亮角标
        DrawStRect(dl, vh, st_x + 0.6f * p, st_y + 9.2f * p, 2.6f * p, 2.2f * p, accent_col);
        DrawStRect(dl, vh, st_x + 8.8f * p, st_y + 0.6f * p, 2.6f * p, 2.2f * p, accent_col);
    } else if (spec.motif == 1u) {
        // 顶部能量推进冠条
        DrawStRect(dl, vh, st_x + 2.4f * p, st_y + 9.2f * p, 7.2f * p, 1.4f * p, accent_col);
    } else if (spec.motif == 2u) {
        // 两侧战术双柱饰条
        DrawStRect(dl, vh, st_x + 1.8f * p, st_y + 2.8f * p, 1.1f * p, 6.4f * p, accent_col);
        DrawStRect(dl, vh, st_x + 9.1f * p, st_y + 2.8f * p, 1.1f * p, 6.4f * p, accent_col);
    } else {
        // 底部菱切装饰条 + 顶点光点
        DrawStRect(dl, vh, st_x + 2.8f * p, st_y + 1.6f * p, 6.4f * p, 1.3f * p, accent_col);
        DrawStRect(dl, vh, st_x + 5.1f * p, st_y + 9.4f * p, 1.8f * p, 1.4f * p, accent_col);
    }

    // 居中绘制 2 字符强化剂短代号
    const float code_alpha = std::max(text_alpha, fg_alpha * 0.90f);
    if (size >= 10.0f && code_alpha > 0.001f) {
        DrawStText(
            dl, vh, spec.code,
            st_x + 1.4f * p,
            st_y + 2.4f * p,
            std::max(6.0f, size * 0.52f),
            size - 2.8f * p,
            spec.fg_rgb,
            code_alpha,
            true);
    }
}

// ============================================================================
// 8. 原版四人演示模式数据构造器 (1:1 对齐 src_05_squad.lua:13401-13408)
// ============================================================================

struct DisplayRowData {
    SquadMemberSnapshot member{};
    std::int32_t        level{0};
    std::uint64_t       booster_hash{0};
    std::uint64_t       throwable_hash{0};
    std::uint64_t       throwable_icon_hash{0};
    // 队友补给状态覆盖 (-1=自动由快照推导, 0=ok, 1=low, 2=empty)
    std::int8_t         override_ammo_warn{-1};
    std::int8_t         override_stim_warn{-1};
    std::int8_t         override_gren_warn{-1};
    std::int8_t         override_pack_warn{-1};
};

std::int32_t BuildPreviewMockRows(DisplayRowData (&out_rows)[kMaxSquadMembers]) noexcept {
    for (auto& r : out_rows) {
        r = DisplayRowData{};
    }

    // Slot 0 (本地潜兵): 星河 LV.150, HP 94/125, AMW-20 尖峰 + AMW-20 尖峰弹药包 + G-123 铝热弹
    {
        DisplayRowData& r = out_rows[0];
        r.level                     = 150;
        r.member.level              = 150;
        r.member.valid              = true;
        r.member.is_local           = true;
        r.member.is_alive           = true;
        r.member.slot_index         = 0;
        CopyFixedStr(r.member.name_utf8, "星河");
        r.member.unit_ref           = 0xF001ULL;
        r.member.hp                 = 94.0f;
        r.member.hp_max             = 125.0f;
        r.member.stims              = 3;
        r.member.stims_max          = 4;
        r.member.grenades           = 2;
        r.member.grenades_max       = 3;
        r.throwable_hash            = 0xC5C05FCB5747C799ULL; // G-123 铝热弹
        r.throwable_icon_hash       = 0x08BA88203B509433ULL;
        r.member.throwable_hash     = r.throwable_hash;
        r.member.throwable_icon_hash= r.throwable_icon_hash;

        r.member.primary.valid          = true;
        r.member.primary.icon_kind      = WeaponIcon_AssaultRifle;
        r.member.primary.item_hash      = 0xA955C4EA6F6D4203ULL; // AR-23 解放者原版轮廓
        r.member.primary.rounds_in_mag  = 28;
        r.member.primary.mag_capacity   = 45;
        r.member.primary.spare_mags     = 6;
        r.member.primary.max_mags       = 8;

        r.member.secondary.valid         = true;
        r.member.secondary.icon_kind     = WeaponIcon_Pistol;
        r.member.secondary.item_hash     = 0x0452D670DE137A8AULL;
        r.member.secondary.rounds_in_mag = 15;
        r.member.secondary.mag_capacity  = 15;
        r.member.secondary.spare_mags    = 4;
        r.member.secondary.max_mags      = 4;

        r.member.support.valid           = true;
        r.member.support.icon_kind       = WeaponIcon_AntiMaterielRifle;
        r.member.support.item_hash       = 0xB814EECE17533BC4ULL; // AMW-20 尖峰
        r.member.support.icon_hash       = 0xFFF4149072208103ULL;
        r.member.support.is_heat_weapon  = false;
        r.member.support.rounds_in_mag   = 5;
        r.member.support.mag_capacity    = 5;
        r.member.support.spare_mags      = 3;
        r.member.support.max_mags        = 4;

        r.member.backpack.valid           = true;
        r.member.backpack.deposit_valid   = true;
        r.member.backpack.kind            = BackpackKind::AmmoPack_AC_RR_Spear_Airburst;
        r.member.backpack.item_hash       = 0x0949EEB3DC920324ULL; // AMW-20 尖峰弹药包
        r.member.backpack.icon_hash       = 0xEC80287D007D6277ULL;
        r.member.backpack.charges_current = 3;
        r.member.backpack.charges_max     = 4;
        r.member.backpack.ratio           = 0.75f;
        r.member.has_booster              = true;
        r.member.booster_id               = 7u; // Hellpod Space Optimization
        r.booster_hash                    = 0xB00007ULL;
    }

    // Slot 1 (队友 2): 猫猫队长 LV.87, HP 76/100, low_ammo='low', low_stims='ok', G-16 冲击弹, 护盾包 85%
    {
        DisplayRowData& r = out_rows[1];
        r.level                = 87;
        r.member.level         = 87;
        r.override_ammo_warn   = 1; // low (不足)
        r.override_stim_warn   = 0; // ok (正常)
        r.override_pack_warn   = 0; // ok (正常)
        r.member.valid         = true;
        r.member.is_local      = false;
        r.member.is_alive      = true;
        r.member.slot_index    = 1;
        CopyFixedStr(r.member.name_utf8, "猫猫队长");
        r.member.unit_ref      = 0xF002ULL;
        r.member.hp            = 76.0f;
        r.member.hp_max        = 100.0f;
        r.member.stims         = -1;
        r.member.grenades      = 2;
        r.member.grenades_max  = 4;
        r.throwable_hash       = 0x7686544F539BB9B7ULL; // G-16 冲击弹
        r.throwable_icon_hash  = 0x897F70D97E28705FULL;
        r.member.throwable_hash      = r.throwable_hash;
        r.member.throwable_icon_hash = r.throwable_icon_hash;
        r.member.has_booster   = true;
        r.member.booster_id    = 1u; // Vitality Enhancement
        r.booster_hash         = 0xB00001ULL;
        r.member.backpack.valid     = true;
        r.member.backpack.is_active = true;
        r.member.backpack.kind      = BackpackKind::ShieldPack;
        r.member.backpack.ratio     = 0.85f;
        r.member.backpack.item_hash = kHashShieldPack;
    }

    // Slot 2 (队友 3): Alice LV.64, HP 112/150, low_ammo='ok', low_stims='low', G-11 铁蒺藜, 补给包 2/4
    {
        DisplayRowData& r = out_rows[2];
        r.level                = 64;
        r.member.level         = 64;
        r.override_ammo_warn   = 0; // ok (正常)
        r.override_stim_warn   = 1; // low (不足)
        r.override_pack_warn   = 1; // low (不足)
        r.member.valid         = true;
        r.member.is_local      = false;
        r.member.is_alive      = true;
        r.member.slot_index    = 2;
        CopyFixedStr(r.member.name_utf8, "Alice");
        r.member.unit_ref      = 0xF003ULL;
        r.member.hp            = 112.0f;
        r.member.hp_max        = 150.0f;
        r.member.stims         = -1;
        r.member.grenades      = 0;
        r.member.grenades_max  = 4;
        r.throwable_hash       = 0x2968DEBA6D6C2F09ULL; // G-11 铁蒺藜
        r.throwable_icon_hash  = 0x989C19C7FA076AC2ULL;
        r.member.throwable_hash      = r.throwable_hash;
        r.member.throwable_icon_hash = r.throwable_icon_hash;
        r.member.has_booster   = true;
        r.member.booster_id    = 2u; // Stamina Enhancement
        r.booster_hash         = 0xB00002ULL;
        r.member.backpack.valid           = true;
        r.member.backpack.deposit_valid   = true;
        r.member.backpack.kind            = BackpackKind::SupplyPack;
        r.member.backpack.charges_current = 2;
        r.member.backpack.charges_max     = 4;
        r.member.backpack.item_hash       = kHashSupplyPack;
    }

    // Slot 3 (队友 4): 木叶 LV.42, HP 0/100, status='DEAD', throwable_hash=0 (默认 G-12 HE 兜底)
    {
        DisplayRowData& r = out_rows[3];
        r.level             = 42;
        r.member.level      = 42;
        r.member.valid      = true;
        r.member.is_local   = false;
        r.member.is_alive   = false;
        r.member.slot_index = 3;
        CopyFixedStr(r.member.name_utf8, "木叶");
        r.member.unit_ref   = 0xF004ULL;
        r.member.hp         = 0.0f;
        r.member.hp_max     = 100.0f;
        r.throwable_hash    = 0ULL;
        r.throwable_icon_hash = 0ULL;
        r.member.has_booster= true;
        r.member.booster_id = 11u; // Experimental Infusion
        r.booster_hash      = 0xB0000BULL;
    }

    // 为存活队友填充 4 个演示战备槽，方便演示模式下按住 CTRL 预览四战备栏（含 IN 呼入倒计时）
    for (int s = 1; s <= 2; ++s) {
        for (int k = 0; k < 4; ++k) {
            StratagemSlotSnapshot& st = out_rows[s].member.stratagems[k];
            st.valid              = true;
            st.is_eagle           = (k == 0);
            st.is_resupply        = (k == 3);
            st.is_ready           = (k % 2 == 0);
            st.charges_left       = (k == 0) ? 2 : -1;
            st.charges_max        = (k == 0) ? 2 : 0;
            st.cooldown_remaining = st.is_ready ? 0.0f : (38.0f + static_cast<float>(s * 15 + k * 9));
            st.cooldown_total     = 120.0f;
            st.arrival_sec        = (s == 1 && k == 0) ? 3.5f : 0.0f;
        }
    }

    return 4;
}

// ============================================================================
// 9. 原版 QScan 敌人中英文哈希表与 16 种重甲精确判定表 (src_05_squad.lua:11580-12027)
// ============================================================================

struct QScanDictEntry {
    std::uint64_t type_hash;
    const char*   cn;
    const char*   en;
    bool          is_heavy;
};

// 按 type_hash 严格升序排列，支持 O(log N) 二分检索
inline constexpr QScanDictEntry kQScanEnemyDict[] = {
    {0x0002BA767DF856F3ULL, "劫掠者", "Marauder", false},
    {0x01FE503DCD17847BULL, "穿梭舰", "Warp Ship Landed", false},
    {0x0883366204E1CCC5ULL, "凝视者", "Gazer", false},
    {0x089833D2880D9E06ULL, "机枪奇袭者", "Incendiary MG Raider", false},
    {0x08E6FFC2474287BDULL, "崇高监视者", "Overseer MK2", false},
    {0x095686275A113614ULL, "尖啸虫巢", "Shrieker Nest", false},
    {0x09DFB04B2E578BC3ULL, "火箭奇袭者", "Incendiary Rocket Trooper", false},
    {0x09FE0BE51A23396CULL, "激进先锋", "Female Agiator", false},
    {0x0AB7B92B131C228CULL, "爆裂强袭虫", "Rupture Charger", false},
    {0x0ADC9F9173AD8E1DULL, "无票者", "Voteless Medium", false},
    {0x0D382AE7FFEA9D45ULL, "闪电尖塔", "Lightning Spire", false},
    {0x10081ACEF6163EF6ULL, "胆汁武斗虫", "Bile Warrior", false},
    {0x137988CEA16458F7ULL, "巨型碾压者", "Hulk Bruiser", true},
    {0x1448D494665D01A0ULL, "凝视者", "Gazer MK2", false},
    {0x15031543894C3F3CULL, "孢子喷发者", "Spore Spewer TCS", false},
    {0x16023E554FEE830EULL, "湮灭坦克", "Cyborg Tank LMG", true},
    {0x16474112801385B6ULL, "湮灭坦克", "TD-220 Bastion MK XVI", true},
    {0x1897BDD32105D2DCULL, "喷气旅巨型炙炎者", "Hulk Scorcher MK2", true},
    {0x19E18B46EC55D94AULL, "刺魟", "Stingray", false},
    {0x1A7FCDFF98C664B0ULL, "强袭虫", "Charger", true},
    {0x1B5B9AC4F96B36E5ULL, "政委", "Incendiary Commissar", false},
    {0x1C6981CA2FB69508ULL, "移动工厂", "Factory Strider Gatling MK4", true},
    {0x1E66EE1F6F7FD00EULL, "巨型抹煞者", "Hulk Obliterator", true},
    {0x1F0A91729C0004E0ULL, "孢裂追猎虫", "Spore Burst Hunter", false},
    {0x20B9C7734DAEAD65ULL, "证真者", "Veracitor", false},
    {0x215CE160A17BE4CDULL, "喷气旅机械统帅", "Jet Brigade Commissar", false},
    {0x22CC0ED4CEB9CB68ULL, "构筑者", "Fabricator MK2", false},
    {0x24ACA2B4D15D2E2FULL, "发电机", "Power Generator", false},
    {0x257D805CAA7E10C0ULL, "装甲兵", "Shotgun Trooper", false},
    {0x282EB766C1FFA6A1ULL, "炮舰", "Gunship", false},
    {0x298C464F7F4261E3ULL, "指挥碉堡", "Command Bunker Wall", false},
    {0x2A12104F2853AE16ULL, "火箭奇袭者", "Rocket Raider", false},
    {0x2A346BF4552997E2ULL, "侦察步行机", "Scout Strider HMG", false},
    {0x2AD2E055DAD21F6EULL, "穿梭舰", "Warp Ship Invasion", false},
    {0x2C1A7790C435FD67ULL, "机枪阵地", "Automaton LMG Emplacement", false},
    {0x2CF3488C4845F8BDULL, "炮塔", "Cannon Turret", false},
    {0x304C3124208291E9ULL, "光能无人机", "Illuminate Drone", false},
    {0x30CF04B2EC8C9BD4ULL, "装甲兵", "Scout Raider", false},
    {0x30F2DEE2333F227AULL, "移动工厂", "Jammer Factory Strider", true},
    {0x31BAE74D2F064D8DULL, "湮灭坦克", "Annihilator Tank MK2", true},
    {0x32541FC4EC7C9CDCULL, "武斗虫", "Warrior MK3", false},
    {0x32CDEADA234FB8DFULL, "喷气旅巨型碾压者", "Jet Brigade Hulk Bruiser", true},
    {0x33B3E0CE8D179EECULL, "喷气旅蹂躏者", "Jet Brigade Devastator Backpack", false},
    {0x341AF8820251A624ULL, "平民", "Civilian MK5", false},
    {0x34DFD23365472E9EULL, "突入者", "Obtruder", false},
    {0x353C5D1070126899ULL, "平民", "Civilian MK3", false},
    {0x36AA99CCE5E60146ULL, "胆汁喷涌虫", "Bile Spewer", false},
    {0x390E6B3D2F26BD70ULL, "移动工厂", "Factory Strider Gatling MK2 (Left)", true},
    {0x3AAFBA89B53B0F63ULL, "移动工厂", "Factory Strider Gatling (Right)", true},
    {0x3AFF5FD7D5450B99ULL, "巨兽级强袭虫", "Charger Behemoth", true},
    {0x3D0E03E2D574E1CAULL, "追猎虫", "Hunter MK2", false},
    {0x3E0537D606438FEAULL, "巨型炙炎者", "Hulk Scorcher", true},
    {0x4019623142351CB6ULL, "装甲兵", "Trooper MK3", false},
    {0x4232EE48E2CFD24EULL, "大型构筑者", "Bulk Fabricator", false},
    {0x426B3DF007BE9F18ULL, "机枪奇袭者", "MG Raider Backpack", false},
    {0x44458A2C52B002FBULL, "无票者", "Voteless Heavy", false},
    {0x4446E7312B401E69ULL, "扰频电池", "Illuminate Scrambler Battery", false},
    {0x453FE22C634EB30FULL, "御门者", "Gatekeeper", false},
    {0x48C91E42B9F16512ULL, "移动工厂", "Factory Strider Gatling MK3", true},
    {0x49674794A165EDA8ULL, "碎裂坦克", "Shredder Tank Fusion Autocannon", true},
    {0x4ABCF54464695EFAULL, "平民", "Civilian", false},
    {0x4D19A06B81FA744AULL, "平民", "Civilian MK2", false},
    {0x4D1C334D294DFA97ULL, "玩家分身", "Player Clone (Avatar)", false},
    {0x4E342031A9D5C4F9ULL, "利维坦", "Leviathan Beam Turret", false},
    {0x4E97FB073BDC7A4BULL, "武斗虫", "Warrior MK2 (Captive)", false},
    {0x4FB8EB356AC8553EULL, "构筑者", "Fabricator MK4", false},
    {0x5158E582FBEB26BDULL, "构筑者", "Fabricator", false},
    {0x51EEA86BF6997E4EULL, "食腐虫", "Scavenger MK2", false},
    {0x52018DEB9AB6827EULL, "士兵", "Jet Brigade Trooper (Crash)", false},
    {0x53D8919D7B8ABD67ULL, "湮灭坦克", "Annihilator Tank", true},
    {0x54E107DACF6929CBULL, "狂暴者", "Berserker MK2", false},
    {0x57EED0EAC346CD9DULL, "烈火蹂躏者", "Incendiary Devastator", false},
    {0x58B2B86C11369241ULL, "燃烧机枪蹂躏者", "Incendiary MG Devastator", false},
    {0x5CA832447445C0BAULL, "追猎虫", "Hunter MK3", false},
    {0x5D142C3A73EBC634ULL, "铁幕坦克", "Barrager Tank Ballistic Missile", true},
    {0x6021E22338333D88ULL, "抚育喷涌虫", "Nursing Spewer", false},
    {0x604A794EC45BB820ULL, "崇高监视者", "Elevated Overseer", false},
    {0x6293CAF0559BACF6ULL, "SOS 信标", "SOS Beacon", false},
    {0x63DF3D07B7424588ULL, "铁幕坦克", "Barrager Tank", true},
    {0x64090088502435DDULL, "尖啸虫", "Shrieker", false},
    {0x64BA5F030B114EC1ULL, "装甲兵", "Raider", false},
    {0x672F7DA17F3BA34AULL, "触手", "Tentacle", false},
    {0x67DC32DCA4F02D33ULL, "肉瘤体", "Fleshmob", false},
    {0x6A7A54D5FB3A6D17ULL, "移动工厂", "Factory Strider Gatling MK5", true},
    {0x6B09879E8677752DULL, "平民", "Civilian MK4", false},
    {0x6B202392F4AB605EULL, "孢子强袭虫", "Spore Charger", true},
    {0x6DAB2EADF5D8B692ULL, "巨型烈焰轰炸者", "Hulk Firebomber", false},
    {0x6E499C5C95B019FCULL, "指挥碉堡", "Command Bunker", false},
    {0x728421351D440EBCULL, "孢裂武斗虫", "Spore Burst Warrior", false},
    {0x72A83E49CED6DB3DULL, "胆汁吐沫虫", "Bile Spitter", false},
    {0x746A7F3BEDA32699ULL, "惑乱者", "Male Radical", false},
    {0x74E2285C01DA4F71ULL, "穿梭舰", "Warp Ship", false},
    {0x78E1497571012C47ULL, "无票者", "Voteless Light", false},
    {0x7ACB4BD753B71DE0ULL, "利维坦", "Leviathan Beam Turret Right", false},
    {0x7B48CACDBACB3881ULL, "装甲兵", "Trooper MK2", false},
    {0x7EA558204D0FFC29ULL, "监视者", "Overseer Shield", false},
    {0x7ECE5304F868F6B3ULL, "装甲兵", "Trooper (No Package)", false},
    {0x82A87AD8D595B2BAULL, "炙焰装甲兵", "Pyro Trooper", false},
    {0x843D18D4B5512B63ULL, "移动工厂", "Factory Strider Cannon Turret", true},
    {0x84F256FBF7B0BCC1ULL, "大门", "Gate", false},
    {0x856E9710E45E760FULL, "喷气旅装甲兵", "Jet Brigade Raider", false},
    {0x883401AF2A98A5F6ULL, "掠食追猎虫", "Predator Hunter", false},
    {0x8FB47DD28B398CF7ULL, "湮灭坦克", "Annihilator Tank Heavy Fusion Cannon", true},
    {0x8FC2784308E9BA99ULL, "巨型抹煞者", "Hulk Obliterator Flag", true},
    {0x8FF0A839830A7692ULL, "食腐虫", "Scavenger", false},
    {0x905809A4C28D8A45ULL, "粉碎者", "Crusher", false},
    {0x9076EEED17FCEE35ULL, "强化侦察纵步者", "Reinforced Scout Strider", false},
    {0x91EBD77931110AFCULL, "毁灭者", "Heavy Devastator MK3", false},
    {0x9402B0FC52136A70ULL, "平民", "Civilian MK8", false},
    {0x960B48A421A3FAAAULL, "蟑龙", "Dragonroach", false},
    {0x9647B00CC3A9D36FULL, "火箭蹂躏者", "Rocket Devastator", false},
    {0x965EAE5A51ACDD4AULL, "猎杀器", "Harvester", true},
    {0x96BA14C9EBB49CE1ULL, "巨型抹煞者", "Hulk", true},
    {0x98152772A72F7838ULL, "运输舰", "Dropship", false},
    {0x9926876B2375A1BBULL, "碉堡炮塔", "Bunker Turret", false},
    {0x9A8A3AAE287B230CULL, "食腐虫", "Scavenger MK3", false},
    {0x9B75217D8312DD67ULL, "C4", "C4", false},
    {0x9D8827FED763650EULL, "激进先锋", "Male Agitator", false},
    {0x9E2E17F2CCCCAFDDULL, "吐酸泰坦", "Bile Titan", true},
    {0x9EA89CEEA6F8E766ULL, "幼虫容器", "Larva Container", false},
    {0x9F57782F00E6ED20ULL, "装甲兵", "Trooper", false},
    {0xA05BD1EC67B3AC4CULL, "巨兽级强袭虫", "Charger Behemoth MK2", true},
    {0xA1A7B76B29088843ULL, "构筑者", "Fabricator MK5", false},
    {0xA1F37BF2A40FBDE4ULL, "虫窝护卫", "Hive Guard", false},
    {0xA35207C6F2150806ULL, "爆裂武斗虫", "Rupture Warrior", false},
    {0xA381A11C07D3EB94ULL, "爆裂喷涌虫", "Rupture Spewer", false},
    {0xA4552F97033392F4ULL, "机枪奇袭者", "Jet Brigade MG Raider", false},
    {0xA6A68D8AF177F3A1ULL, "狂暴者", "Berserker", false},
    {0xA71AAFD82C6EBC92ULL, "机械统帅", "Commissar", false},
    {0xA98F8B559C7993D8ULL, "机枪阵地", "Automaton HMG Emplacement", false},
    {0xAA28CAF964D05500ULL, "孢子喷发者", "Spore Spewer", false},
    {0xAAB438596F5E8FD9ULL, "猛扑虫", "Pouncer", false},
    {0xABDB2E2A0479D8CAULL, "炮塔", "Cannon Turret MK2", false},
    {0xAC60E78435098C9DULL, "守望者", "Watcher", false},
    {0xADD299F56916AE1FULL, "爆炸桶", "Explosive Barrel", false},
    {0xAE57FCDB49F74E98ULL, "机枪奇袭者", "Trooper MK2 MG", false},
    {0xAE63E525853D7044ULL, "蹂躏者", "Devastator MK3", false},
    {0xAEAEF7A1851E6C9DULL, "防空阵地", "Automaton AA Emplacement", false},
    {0xAF0F9B3A163787A5ULL, "喷气旅装甲兵", "Jet Brigade Trooper", false},
    {0xB056F8FC74ABA02DULL, "特攻奇袭者", "Cannon Trooper", false},
    {0xB2A6FA1E4284C7E6ULL, "武斗虫", "Warrior(Spawned)", false},
    {0xB4ED319B39F5457BULL, "机枪奇袭者", "MG Raider", false},
    {0xB5DBC0C240C921ADULL, "狂暴者", "Incendiary Berserker", false},
    {0xB8580CAC32214FC0ULL, "湮灭坦克", "Cyborg Tank Cannon Turret", true},
    {0xB92435FBF60F0748ULL, "重型蹂躏者", "Heavy Devastator MK2", false},
    {0xB940C889D77F8219ULL, "喷气旅巨型者", "Jet Brigade Hulk Backpack", false},
    {0xBAF9DBD86B22270AULL, "光能者统御舰", "Overship", false},
    {0xBB2984B9B83EBFD1ULL, "猎杀器", "Harvester", true},
    {0xBC242702FB46B7E7ULL, "噪轰引擎", "Vox Engine", false},
    {0xBE39E313A1E46BB9ULL, "武斗虫", "Warrior MK2", false},
    {0xBE743B2FAA3A6E26ULL, "喷气旅蹂躏者", "Jet Brigade Devastator", false},
    {0xC2B9EB21B06F8378ULL, "巨型烈焰轰炸者", "Hulk Firebomber Flag", false},
    {0xC626D2BB495A202DULL, "蹂躏者", "Devastator", false},
    {0xC6449FFD9EA3779CULL, "碎裂坦克", "Shredder Tank", true},
    {0xC9BCCCB0A54A82A4ULL, "燃烧火箭奇袭者", "Incendiary Rocket Devastator", false},
    {0xCBB1BA3366009C3AULL, "惑乱者", "Female Radical", false},
    {0xCC188F0C80505C6CULL, "粉碎者", "Bladed Body Horror", false},
    {0xCC7022FDD172089BULL, "抚育喷涌虫", "Nursing Spewer MK2", false},
    {0xCCAE5264ACD591B7ULL, "胆汁喷涌虫", "Bile Spewer MK2", false},
    {0xCD28A27A79BE53D5ULL, "指挥碉堡", "Command Bunker HMG", false},
    {0xD1E990BAF22D5A52ULL, "掠食追踪虫", "Predator Stalker", false},
    {0xD37E8D120D2836E3ULL, "移动工厂", "Factory Strider", true},
    {0xD465D9C7F77A07CBULL, "霸王虫", "Hivelord", false},
    {0xD522FD4748D443A5ULL, "虫族指挥官", "Brood Commander", false},
    {0xD5792F6856B06BA4ULL, "喷气旅狂暴者", "Jet Brigade Berserker", false},
    {0xD63FCBFF0851B7AFULL, "猎杀器", "Harvester MK2", true},
    {0xD84FFC32A6E640A8ULL, "光能飞船", "Landed Dropship", false},
    {0xD8CBC4A807A6D035ULL, "乱斗者", "Brawler", false},
    {0xD9511E9F6BD62E3FULL, "追猎虫", "Hunter", false},
    {0xDA40BB347C7447F2ULL, "监视者", "Overseer", false},
    {0xDB90077E76FAA025ULL, "运输舰", "Dropship", false},
    {0xDB964631BE1CF501ULL, "孢裂食腐虫", "Spore Burst Scavenger", false},
    {0xDC901B71A3A73B9AULL, "孢子肺", "Spore Lung", false},
    {0xDCF8E74212FBEE3BULL, "穿刺虫", "Impaler", true},
    {0xDF3C4F91E298BFA4ULL, "破巢钻机", "Hive Breaker Drill", false},
    {0xDFBACBD977A948DCULL, "食腐虫", "Scavenger MK2 (Captive)", false},
    {0xE02E6BD34B606A85ULL, "孢子喷发者", "Spore Spewer MK2", false},
    {0xE0353177F1329573ULL, "巨型烈焰轰炸者", "Conflagration Devastator", false},
    {0xE2E62FDD39407FE3ULL, "喷气旅装甲兵", "Jet Brigade Conscript Backpack", false},
    {0xE2E6E77DCC99A1CBULL, "生化处理器", "Bio-Processor", false},
    {0xE44EC9F9B3FE1D2AULL, "喷气旅巨型炙炎者", "Jet Brigade Hulk Scorcher", true},
    {0xE683D2CA5618D74AULL, "炙焰装甲兵", "Incendiary Raider", false},
    {0xE8F19A0AA958E46DULL, "新月监视者", "Crescent Overseer", false},
    {0xEACEE39FA017B495ULL, "武斗虫", "Warrior", false},
    {0xEF04CB84D097A497ULL, "孢裂吐酸泰坦", "Spore Burst Bile Titan", true},
    {0xEF570293245A17C2ULL, "战争纵步者", "War Strider", false},
    {0xF0B26FA9258128D3ULL, "尖啸虫", "Gloom Shrieker", false},
    {0xF0B98FB953B13960ULL, "构筑者", "Fabricator MK3", false},
    {0xF1610AC48CDC5240ULL, "监视者", "Overseer (No Package)", false},
    {0xF196069E7E14C497ULL, "利维坦", "Leviathan Beam Turret Left", false},
    {0xF22D027B37BEF107ULL, "利维坦", "Leviathan", false},
    {0xF540CA9D9D4A422EULL, "追踪虫", "Stalker", false},
    {0xF66D0BAD8693779AULL, "火箭蹂躏者", "Rocket Devastator MK2", false},
    {0xF79CD8BB654397DFULL, "阿尔法指挥官", "Alpha Commander", false},
    {0xF8131632AA867107ULL, "侦察纵步者", "Scout Strider", false},
    {0xF8B5A81A86D5D4EBULL, "重型蹂躏者", "Heavy Devastator", false},
    {0xF96257FCAE258CAAULL, "蹂躏者护盾", "Defeat Devastator Shield", false},
    {0xFB9937035D652C43ULL, "装甲兵", "Trooper", false},
    {0xFC8DEC78BE8AB47DULL, "毁灭者", "Devastator MK2 Spawn", false},
    {0xFDFADE29AE5FE1D0ULL, "爆炸桶", "Illuminate Explosive Barrel", false},
    {0xFEB484EE972469F7ULL, "烈火蹂躏者护盾", "Incendiary Devastator Shield", false},
    {0xFF5CC825B9571052ULL, "迫击炮阵地", "Automaton Mortar Emplacement", false},
};

[[nodiscard]] const QScanDictEntry* LookupQScanDict(std::uint64_t type_hash) noexcept {
    if (type_hash == 0u) {
        return nullptr;
    }
    const auto* begin = std::begin(kQScanEnemyDict);
    const auto* end   = std::end(kQScanEnemyDict);
    const auto* it    = std::lower_bound(
        begin, end, type_hash,
        [](const QScanDictEntry& e, std::uint64_t key) noexcept {
            return e.type_hash < key;
        });
    return (it != end && it->type_hash == type_hash) ? it : nullptr;
}

[[nodiscard]] bool IsKnownQScanHeavyNameZh(const char* name_zh) noexcept {
    if (name_zh == nullptr || *name_zh == '\0') {
        return false;
    }
    // 原版 HEAVY_NAMES 16 项 + 常见中文译名兼容
    static constexpr const char* kHeavyNames[] = {
        "强袭虫", "巨兽级强袭虫", "孢子强袭虫", "吐酸泰坦", "孢裂吐酸泰坦", "穿刺虫",
        "湮灭坦克", "铁幕坦克", "碎裂坦克", "移动工厂", "猎杀器",
        "巨型碾压者", "巨型炙炎者", "巨型抹煞者", "喷气旅巨型碾压者", "喷气旅巨型炙炎者",
        "猛犸强袭虫", "毒液泰坦", "移动工厂阔步者", "无畏机甲巨型者", "巨型者"
    };
    for (const char* h : kHeavyNames) {
        if (std::strcmp(name_zh, h) == 0) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] const char* ResolveQScanEnemyDisplayName(
    std::uint64_t type_hash,
    const char* fallback_zh,
    bool is_en) noexcept {
    if (const auto* d = LookupQScanDict(type_hash)) {
        return is_en ? d->en : d->cn;
    }
    if (!is_en && fallback_zh != nullptr && fallback_zh[0] != '\0') {
        return fallback_zh;
    }
    if (is_en && fallback_zh != nullptr && fallback_zh[0] != '\0') {
        // 常见回退英文映射
        if (std::strstr(fallback_zh, "强袭虫") != nullptr) return "Charger";
        if (std::strstr(fallback_zh, "泰坦") != nullptr) return "Bile Titan";
        if (std::strstr(fallback_zh, "移动工厂") != nullptr) return "Factory Strider";
        if (std::strstr(fallback_zh, "巨型") != nullptr) return "Hulk";
        if (std::strstr(fallback_zh, "穿刺虫") != nullptr) return "Impaler";
        if (std::strstr(fallback_zh, "坦克") != nullptr) return "Tank";
        if (std::strstr(fallback_zh, "猎杀器") != nullptr) return "Harvester";
    }
    return is_en ? "Unknown Enemy" : "未知敌人";
}

// 使用快照 4x4 ViewProjection 矩阵将 3D 世界坐标 (+0.9m Z 偏移) 投影至 ImGui 屏幕坐标
[[nodiscard]] bool ProjectWorldPointPlusZ(
    const float vp[16],
    const float world_pos[3],
    float z_offset,
    float vw,
    float vh,
    float& out_sx,
    float& out_sy) noexcept {
    if (vp == nullptr || world_pos == nullptr || vw <= 1.0f || vh <= 1.0f) {
        return false;
    }
    const float wx = world_pos[0];
    const float wy = world_pos[1];
    const float wz = world_pos[2] + z_offset;
    if (!IsFiniteFloat(wx) || !IsFiniteFloat(wy) || !IsFiniteFloat(wz)) {
        return false;
    }
    for (int i = 0; i < 16; ++i) {
        if (!IsFiniteFloat(vp[i])) {
            return false;
        }
    }

    // 兼容行向量乘列矩阵 (p * M) 与列向量乘行矩阵 (M * p) 两种布局：
    // 严格按矩阵第 4 列/第 4 行范数判定布局，绝不在敌人恰好擦过相机侧平面 (cw≈0) 时误切转置分支
    const float w_col_norm = vp[3] * vp[3] + vp[7] * vp[7] + vp[11] * vp[11];
    const float w_row_norm = vp[12] * vp[12] + vp[13] * vp[13] + vp[14] * vp[14];
    const bool  use_row_major_col_vec =
        (w_col_norm < 1.0e-6f && std::fabs(vp[15]) < 1.0e-6f) ||
        (w_col_norm < 1.0e-4f && w_row_norm > 0.25f);

    float cx = 0.0f;
    float cy = 0.0f;
    float cw = 0.0f;
    if (!use_row_major_col_vec) {
        cx = wx * vp[0] + wy * vp[4] + wz * vp[8]  + vp[12];
        cy = wx * vp[1] + wy * vp[5] + wz * vp[9]  + vp[13];
        cw = wx * vp[3] + wy * vp[7] + wz * vp[11] + vp[15];
    } else {
        cx = vp[0] * wx + vp[1] * wy + vp[2]  * wz + vp[3];
        cy = vp[4] * wx + vp[5] * wy + vp[6]  * wz + vp[7];
        cw = vp[12] * wx + vp[13] * wy + vp[14] * wz + vp[15];
    }

    // 原版 src_05_squad.lua:12200 要求目标位于相机前方 > 0.5m
    if (!IsFiniteFloat(cw) || cw <= 0.5f) {
        return false;
    }
    const float inv_w = 1.0f / cw;
    const float ndc_x = cx * inv_w;
    const float ndc_y = cy * inv_w;
    if (!IsFiniteFloat(ndc_x) || !IsFiniteFloat(ndc_y) ||
        ndc_x < -1.0f || ndc_x > 1.0f || ndc_y < -1.0f || ndc_y > 1.0f) {
        return false;
    }

    out_sx = (ndc_x * 0.5f + 0.5f) * vw;
    out_sy = (0.5f - ndc_y * 0.5f) * vh;
    return IsFiniteFloat(out_sx) && IsFiniteFloat(out_sy) &&
           out_sx >= 0.0f && out_sx <= vw && out_sy >= 0.0f && out_sy <= vh;
}

// 1:1 逐像素绘制单个 QScan 屏幕敌人标签 (src_05_squad.lua:12245-12335)
void DrawSingleQScanMarker(
    ImDrawList* dl,
    float vw,
    float vh,
    float im_item_x,
    float im_item_y,
    const char* enemy_name,
    float hp,
    float hp_max,
    bool is_heavy,
    std::int32_t display_mode,
    bool heavy_detail,
    bool is_demo = false,
    bool is_en = false) noexcept {
    if (dl == nullptr || !IsFiniteFloat(im_item_x) || !IsFiniteFloat(im_item_y)) {
        return;
    }

    // M.display(settings, kind): 重甲独立显示覆盖规则
    bool show_arrow  = false;
    bool show_names  = false;
    bool show_health = false;
    if (heavy_detail) {
        show_arrow  = !is_heavy;
        show_names  = is_heavy;
        show_health = is_heavy;
    } else {
        const std::int32_t mode = SafeClampInt(display_mode, 1, 4);
        show_arrow  = (mode == 1 || mode == 4);
        show_names  = (mode == 2 || mode == 4);
        show_health = (mode == 3 || mode == 4);
    }
    if (!show_arrow && !show_names && !show_health) {
        return;
    }

    const float unit   = ComputeCanvasScale(vw, vh);
    const float bw     = 176.0f * unit;
    const float bh     = 46.0f * unit;
    const float height = (show_names && show_health) ? bh : (26.0f * unit);

    // 转换为 Stingray 自底向上锚点坐标后严格执行原版边界与像素公式
    const float item_x = im_item_x;
    const float item_y = vh - im_item_y;
    const float x      = item_x - bw * 0.5f;
    const float y      = item_y + 24.0f * unit;

    const bool  has_box    = (show_names || show_health);
    // 升级高对比度倒三角箭头几何尺寸：约 20x12px + 1.5px 深黑均匀外描边（雪地/沙尘亮背景一眼醒目）
    const float arrow_w    = 20.0f * unit;
    const float arrow_h    = 12.0f * unit;
    const float half_w     = arrow_w * 0.5f;
    const float outline_px = std::max(1.5f, 1.5f * unit);
    const float hyp_len    = std::sqrt(half_w * half_w + arrow_h * arrow_h);
    const float out_half_w = half_w + outline_px * (hyp_len + half_w) / std::max(1.0f, arrow_h);
    const float out_tip_dn = outline_px * (hyp_len / std::max(1.0f, half_w));
    const float out_top_up = arrow_h + outline_px;

    const float min_x = has_box ? std::min(x, show_arrow ? (item_x - out_half_w) : x) : (item_x - out_half_w);
    const float max_x = has_box ? std::max(x + bw, show_arrow ? (item_x + out_half_w) : (x + bw)) : (item_x + out_half_w);
    const float min_y = show_arrow ? (item_y - out_tip_dn) : y;
    const float max_y = has_box ? (y + height) : (item_y + out_top_up);

    if (min_x < 0.0f || max_x > vw || min_y < 0.0f || max_y > vh) {
        return;
    }

    // 1. 高对比度深黑 1.5px 外描边 + 冰蓝倒三角箭头 (~20x12px，仅 6 顶点零锯齿，普通敌人清晰醒目)
    if (show_arrow && CanAppendVtxSafe(dl, 6u)) {
        float base_sz = 16.0f;
        ScopedFontTexGuard tex_guard(dl, ResolveFont(dl, base_sz));

        const float im_tip_x = item_x;
        const float im_tip_y = vh - item_y;

        const ImVec2 out_tl  = ClampPt(im_tip_x - out_half_w, im_tip_y - out_top_up);
        const ImVec2 out_tr  = ClampPt(im_tip_x + out_half_w, im_tip_y - out_top_up);
        const ImVec2 out_tip = ClampPt(im_tip_x,              im_tip_y + out_tip_dn);

        const ImVec2 in_tl   = ClampPt(im_tip_x - half_w,     im_tip_y - arrow_h);
        const ImVec2 in_tr   = ClampPt(im_tip_x + half_w,     im_tip_y - arrow_h);
        const ImVec2 in_tip  = ClampPt(im_tip_x,              im_tip_y);

        const ImU32 outline_col = IM_COL32(6u, 10u, 16u, 248u);
        const ImU32 arrow_col   = IM_COL32(128u, 220u, 255u, 255u);
        dl->AddTriangleFilled(out_tl, out_tr, out_tip, outline_col);
        dl->AddTriangleFilled(in_tl,  in_tr,  in_tip,  arrow_col);
    }

    // 2. 内缩切角暗底标签框 {12, 16, 22, 130} + 橙红描边 {246, 111, 72, 230}
    if (has_box) {
        const ImU32 bg_col     = IM_COL32(12u, 16u, 22u, 130u);
        const ImU32 border_col = IM_COL32(246u, 111u, 72u, 230u);
        DrawStRect(dl, vh, x + 5.0f * unit, y, bw - 10.0f * unit, height, bg_col);
        DrawStRect(dl, vh, x, y + 5.0f * unit, unit, height - 10.0f * unit, border_col);
        DrawStRect(dl, vh, x + bw - unit, y + 5.0f * unit, unit, height - 10.0f * unit, border_col);
        DrawStRect(dl, vh, x + 5.0f * unit, y, bw - 10.0f * unit, unit, border_col);
        DrawStRect(dl, vh, x + 5.0f * unit, y + height - unit, bw - 10.0f * unit, unit, border_col);
    }

    static constexpr RgbColor kQScanTextCol{244u, 227u, 213u};

    // 3. 敌人名字 (居中绘制于 x + 8*u .. x + bw - 8*u)
    if (show_names && enemy_name != nullptr && enemy_name[0] != '\0') {
        DrawStText(
            dl, vh, enemy_name,
            x + 8.0f * unit,
            y + (show_health ? 26.0f : 8.0f) * unit,
            14.0f * unit,
            bw - 16.0f * unit,
            kQScanTextCol,
            1.0f,
            true);
    }

    // 4. 血量数字 "hp/max" 与底部 2*unit 血条
    if (show_health) {
        char hp_buf[40]{};
        StackTextBuilder sb(hp_buf, sizeof(hp_buf));
        const bool hp_ok  = IsFiniteFloat(hp) && std::fabs(hp) < 1.0e8f;
        const bool max_ok = IsFiniteFloat(hp_max) && hp_max > 0.0f && std::fabs(hp_max) < 1.0e8f;
        if (hp_ok) {
            sb.AppendInt(std::max(0, static_cast<std::int32_t>(std::floor(hp))));
            if (max_ok) {
                sb.AppendChar('/');
                sb.AppendInt(std::max(1, static_cast<std::int32_t>(std::floor(hp_max))));
            }
        } else {
            sb.AppendCStr("--");
        }

        DrawStText(
            dl, vh, sb.c_str(),
            x + 8.0f * unit,
            y + 10.0f * unit,
            12.0f * unit,
            bw - 16.0f * unit,
            kQScanTextCol,
            1.0f,
            false);

        DrawStRect(dl, vh, x + 8.0f * unit, y + 5.0f * unit, bw - 16.0f * unit, 2.0f * unit,
                   IM_COL32(96u, 65u, 54u, 130u));
        if (hp_ok && max_ok) {
            const float ratio = SafeClamp(hp / hp_max, 0.0f, 1.0f);
            if (ratio > 0.0f) {
                DrawStRect(dl, vh, x + 8.0f * unit, y + 5.0f * unit,
                           (bw - 16.0f * unit) * ratio, 2.0f * unit,
                           IM_COL32(246u, 111u, 72u, 255u));
            }
        }
    }

    // 5. 测试自检演示项 (is_demo == true) 附加醒目 [演示]/[DEMO] 徽标，绝不与实战 3D 锁定混淆
    if (is_demo) {
        const float badge_w = 50.0f * unit;
        const float badge_h = 15.0f * unit;
        const float badge_x = has_box ? (x + bw - badge_w - 4.0f * unit) : (item_x - badge_w * 0.5f);
        const float badge_y = std::min(vh - badge_h - 1.0f, (has_box ? (y + height + 2.0f * unit) : (item_y + out_top_up + 3.0f * unit)));
        DrawStRect(dl, vh, badge_x, badge_y, badge_w, badge_h, IM_COL32(20u, 36u, 52u, 220u));
        DrawStRect(dl, vh, badge_x, badge_y, badge_w, std::max(1.0f, unit), IM_COL32(125u, 210u, 255u, 245u));
        DrawStRect(dl, vh, badge_x, badge_y + badge_h - std::max(1.0f, unit), badge_w, std::max(1.0f, unit), IM_COL32(125u, 210u, 255u, 245u));
        DrawStText(
            dl, vh, is_en ? "DEMO" : "演示",
            badge_x + 2.0f * unit, badge_y + 2.0f * unit,
            11.0f * unit, badge_w - 4.0f * unit,
            RgbColor{146u, 228u, 255u}, 1.0f, true);
    }
}

} // namespace

// ============================================================================
// 10. SquadHudRenderer 公共方法与完整主渲染循环实现
// ============================================================================

void SquadHudRenderer::Reset() noexcept {
    anim_time_sec_      = 0.0f;
    last_frame_seq_     = 0u;
    last_draw_feedback_ = SquadHudDrawFeedback{};

    for (auto& anim : slot_anims_) {
        anim = SquadSlotAnimState{};
    }
}

// 仅当 qt.is_demo == true 且具有有效归一化屏幕坐标时才识别为演示项（绝不把实战目标误判为演示）
[[nodiscard]] inline bool IsQScanDemoNormalizedItem(const QScanTargetItem& qt) noexcept {
    return qt.valid &&
           qt.is_demo &&
           qt.on_screen &&
           IsFiniteFloat(qt.screen_x) &&
           IsFiniteFloat(qt.screen_y) &&
           qt.screen_x >= 0.02f && qt.screen_x <= 1.0f &&
           qt.screen_y >= 0.02f && qt.screen_y <= 1.0f;
}

[[nodiscard]] inline bool HasQScanDemoTarget(const WorldHudFrameSnapshot& snapshot) noexcept {
    if (!snapshot.qscan_active || snapshot.qscan_count <= 0) {
        return false;
    }
    const std::int32_t n = SafeClampInt(snapshot.qscan_count, 0, static_cast<std::int32_t>(kMaxQScanTargets));
    for (std::int32_t i = 0; i < n; ++i) {
        if (IsQScanDemoNormalizedItem(snapshot.qscan_targets[i])) {
            return true;
        }
    }
    return false;
}

bool SquadHudRenderer::HasWork(
    const WorldHudFrameSnapshot& snapshot,
    const Settings& settings) const noexcept {
    if (!settings.master.enabled || !settings.master.mod_squad) {
        return false;
    }
    if (HasWork(snapshot, settings.squad, settings.master.hide_in_bridge, true)) {
        return true;
    }
    const bool menu_open    = ReadSnapshotMenuOpen(snapshot);
    const bool tab_on       = snapshot.tab_held || (snapshot.frame_seq == 0u && IsPhysicalKeyDown(kKeyVkTab));
    const bool menu_blocked = menu_open && !tab_on;

    // QScan 测试演示目标：非菜单阻止下直接放行（即使在舰桥且无相机投影矩阵，也不依赖 squad.enabled）
    if (settings.qscan.enabled && !menu_blocked && HasQScanDemoTarget(snapshot)) {
        return true;
    }
    // 单开 QScan（不硬依赖 settings.squad.enabled）：仅当上游单一真相 snapshot.qscan_count > 0 且局内相机有效时绘制
    if (settings.qscan.enabled &&
        snapshot.phase == GamePhase::InMission && snapshot.view_proj_valid &&
        !menu_open &&
        snapshot.qscan_count > 0) {
        return true;
    }
    return false;
}

bool SquadHudRenderer::HasWork(
    const WorldHudFrameSnapshot& snapshot,
    const SquadHudSettings& squad_cfg,
    bool hide_in_bridge,
    bool master_enabled) const noexcept {
    if (!master_enabled || !squad_cfg.enabled) {
        return false;
    }
    // 双层透明度门控：仅检查前景透明度 fg_alpha 与缩放 scale（绝不因 bg_alpha == 0 跳过小队栏绘制！）
    if (ResolveSquadFgOpacity(squad_cfg) <= 0.001f ||
        ResolveSquadScale(squad_cfg) <= 0.001f) {
        return false;
    }

    const bool menu_open = ReadSnapshotMenuOpen(snapshot);
    const bool tab_on    = snapshot.tab_held || (snapshot.frame_seq == 0u && IsPhysicalKeyDown(kKeyVkTab));

    // 菜单打开期间：严格仅在按住 Tab 键时渲染透视预览（即使勾选了 preview_mock_data，松开 Tab 也自动避让防遮挡 ESC 模组设置文字）
    if (menu_open) {
        return tab_on;
    }

    // 开启四人演示模式时无条件有绘制工作（便于在舰桥实时预览极简透明小队栏）
    if (ReadPreviewEnabled(squad_cfg)) {
        return true;
    }

    if (snapshot.phase == GamePhase::Unknown || snapshot.phase == GamePhase::Loading) {
        return false;
    }
    if (hide_in_bridge && snapshot.phase == GamePhase::ShipBridge) {
        return false;
    }

    if (snapshot.squad_count <= 0) {
        return false;
    }
    for (const auto& m : snapshot.squad) {
        if (m.valid && (squad_cfg.show_teammates || m.is_local)) {
            return true;
        }
    }
    return false;
}

void SquadHudRenderer::Render(
    ImDrawList* draw_list,
    float viewport_width,
    float viewport_height,
    float dt_sec,
    const WorldHudFrameSnapshot& snapshot,
    const Settings& settings,
    const SquadHudTextures* override_textures) noexcept {
    last_draw_feedback_              = SquadHudDrawFeedback{};
    last_draw_feedback_.world_ptr    = snapshot.world_ptr;
    last_draw_feedback_.frame_seq    = snapshot.frame_seq;
    last_draw_feedback_.draw_time_ms = static_cast<std::uint64_t>(::GetTickCount64());

    if (!settings.master.enabled || !settings.master.mod_squad) {
        return;
    }
    RenderImpl(
        draw_list,
        viewport_width,
        viewport_height,
        dt_sec,
        snapshot,
        settings.squad,
        &settings.qscan,
        settings.master.hide_in_bridge,
        settings.master.hud_language,
        override_textures);
}

void SquadHudRenderer::Render(
    ImDrawList* draw_list,
    float viewport_width,
    float viewport_height,
    float dt_sec,
    const WorldHudFrameSnapshot& snapshot,
    const SquadHudSettings& squad_cfg,
    bool hide_in_bridge,
    std::int32_t hud_language,
    const SquadHudTextures* override_textures) noexcept {
    last_draw_feedback_              = SquadHudDrawFeedback{};
    last_draw_feedback_.world_ptr    = snapshot.world_ptr;
    last_draw_feedback_.frame_seq    = snapshot.frame_seq;
    last_draw_feedback_.draw_time_ms = static_cast<std::uint64_t>(::GetTickCount64());

    RenderImpl(
        draw_list,
        viewport_width,
        viewport_height,
        dt_sec,
        snapshot,
        squad_cfg,
        nullptr,
        hide_in_bridge,
        hud_language,
        override_textures);
}

void SquadHudRenderer::RenderImpl(
    ImDrawList* draw_list,
    float viewport_width,
    float viewport_height,
    float dt_sec,
    const WorldHudFrameSnapshot& snapshot,
    const SquadHudSettings& squad_cfg,
    const QScanSettings* qscan_cfg,
    bool hide_in_bridge,
    std::int32_t hud_language,
    const SquadHudTextures* override_textures) noexcept {
    // 每次 RenderImpl 入口先复位真实绘制反馈，杜绝任何早退残留上一帧的 true 标志
    last_draw_feedback_              = SquadHudDrawFeedback{};
    last_draw_feedback_.world_ptr    = snapshot.world_ptr;
    last_draw_feedback_.frame_seq    = snapshot.frame_seq;
    last_draw_feedback_.draw_time_ms = static_cast<std::uint64_t>(::GetTickCount64());

    if (draw_list == nullptr) {
        return;
    }
    if (!IsFiniteFloat(viewport_width) || !IsFiniteFloat(viewport_height) ||
        viewport_width < 64.0f || viewport_height < 64.0f) {
        return;
    }

    const float vw        = SafeClamp(viewport_width, 64.0f, 16384.0f);
    const float vh        = SafeClamp(viewport_height, 64.0f, 16384.0f);
    const float safe_dt   = SafeClamp(dt_sec, 0.0f, 0.20f);
    const bool  is_en     = (hud_language == 1);
    const bool  menu_open = ReadSnapshotMenuOpen(snapshot);
    const bool  tab_held  = snapshot.tab_held || (snapshot.frame_seq == 0u && IsPhysicalKeyDown(kKeyVkTab));
    if (menu_open && !tab_held) {
        return;
    }
    const bool  preview   = squad_cfg.enabled &&
                            (ReadPreviewEnabled(squad_cfg) || (menu_open && tab_held && snapshot.squad_count <= 0));

    const bool qscan_demo      = (qscan_cfg != nullptr && qscan_cfg->enabled &&
                                  !(menu_open && !tab_held) && HasQScanDemoTarget(snapshot));
    const bool has_squad_cards = HasWork(snapshot, squad_cfg, hide_in_bridge, true);
    const bool has_qscan_work  = (qscan_cfg != nullptr && qscan_cfg->enabled &&
                                  (qscan_demo ||
                                   (!preview && !menu_open &&
                                    snapshot.phase == GamePhase::InMission &&
                                    snapshot.view_proj_valid &&
                                    snapshot.qscan_count > 0)));

    if (!has_squad_cards && !preview && !has_qscan_work) {
        return;
    }

    // 严禁直接对宿主共享 ImDrawList::VtxBuffer/IdxBuffer 调用 .reserve()，完全交由标准 ImGui API / PrimReserve 安全管理
    ScopedDrawListFlagsGuard flags_guard(draw_list);

    anim_time_sec_ += safe_dt;
    if (anim_time_sec_ > 3600.0f) {
        anim_time_sec_ = std::fmod(anim_time_sec_, kTwoPi * 60.0f);
    }
    last_frame_seq_ = snapshot.frame_seq;

    const SquadHudTextures& tex = (override_textures != nullptr) ? *override_textures : textures_;

    // ========================================================================
    // A. 组装并排序小队行 (本人固定排最底，队友按 slot 升序向上叠放)
    // ========================================================================
    DisplayRowData rows[kMaxSquadMembers]{};
    std::int32_t   row_count = 0;

    if (has_squad_cards || preview) {
        if (preview) {
            row_count = BuildPreviewMockRows(rows);
            if (!squad_cfg.show_teammates) {
                row_count = 1;
            }
        } else {
            for (std::size_t i = 0u; i < kMaxSquadMembers; ++i) {
                const SquadMemberSnapshot& m = snapshot.squad[i];
                if (!m.valid) {
                    continue;
                }
                if (!squad_cfg.show_teammates && !m.is_local) {
                    continue;
                }
                DisplayRowData& dst = rows[row_count++];
                dst.member         = m;
                dst.level          = ReadMemberLevel(m);
                dst.booster_hash   = (m.booster_hash != 0u)
                                         ? m.booster_hash
                                         : ((m.has_booster || m.booster_id > 0u) ? static_cast<std::uint64_t>(m.booster_id | 0xB00000ULL) : 0u);
                dst.throwable_hash      = m.throwable_hash;
                dst.throwable_icon_hash = m.throwable_icon_hash;
                if (row_count >= static_cast<std::int32_t>(kMaxSquadMembers)) {
                    break;
                }
            }
            std::sort(rows, rows + row_count, [](const DisplayRowData& a, const DisplayRowData& b) noexcept {
                if (a.member.is_local != b.member.is_local) {
                    return a.member.is_local;
                }
                return a.member.slot_index < b.member.slot_index;
            });
        }
    }

    if (row_count <= 0 && !has_qscan_work) {
        return;
    }

    // ========================================================================
    // B. 计算全局缩放、双层透明度 (fg_alpha / bg_alpha) 与紧致卡片起点基准
    // ========================================================================
    const float hud_scale       = ResolveSquadScale(squad_cfg);
    const float canvas_scale    = ComputeCanvasScale(vw, vh);
    const float canvas_origin_y = ComputeCanvasOriginY(vw, vh, canvas_scale);
    const float canvas_h        = (canvas_origin_y > 0.0f) ? (1080.0f * canvas_scale) : vh;
    float       baseunit        = 0.65f * canvas_scale * hud_scale;
    const float fg_alpha        = ResolveSquadFgOpacity(squad_cfg);
    const float bg_alpha        = ResolveSquadBgOpacity(squad_cfg);
    const float text_scale      = ResolveSquadTextScale(squad_cfg);
    const float icon_factor     = ResolveSquadIconScale(squad_cfg);
    const float icon_scale      = 2.0f * icon_factor;

    const float pos_x_pct = SafeClamp(squad_cfg.pos_x_pct, 0.0f, 70.0f);
    const float pos_y_pct = SafeClamp(squad_cfg.pos_y_pct, 0.0f, 60.0f);
    const float off_x     = SafeClamp(squad_cfg.offset_x, -800.0f, 800.0f);
    const float off_y     = SafeClamp(squad_cfg.offset_y, -600.0f, 600.0f);

    const float base_x = render::SnapPixelCoord(SafeClamp(vw * (pos_x_pct / 100.0f) + off_x, 2.0f, std::max(2.0f, vw - 120.0f)));
    float       bottom = render::SnapPixelCoord(SafeClamp(canvas_origin_y + canvas_h * (pos_y_pct / 100.0f) - off_y, 2.0f, std::max(2.0f, vh - 48.0f)));
    const bool  ctrl_on = snapshot.ctrl_held || ReadCtrlOverride(squad_cfg) || (snapshot.frame_seq == 0u && IsPhysicalKeyDown(kKeyVkCtrl));
    const std::int32_t reinforcements = ReadSnapshotReinforcements(snapshot);

    // 紧致无头像卡片宽度约束：去掉左侧 144u 头像与 18u 边框预留，分母 699 -> 541
    const float max_unit_for_w = std::max(0.20f, (vw - base_x - 4.0f) / 541.0f);
    if (baseunit > max_unit_for_w) {
        baseunit = max_unit_for_w;
    }

    // 预计算整组卡片的精确垂直跨度（含存活队友按 Ctrl 展开的 84*u 战备栏与卡间 gap）：
    // 先在整组总高超视口时等比收紧 baseunit，再把起始底边 bottom 向下收拢至视口安全区内，
    // 确保 1280x800 + 4人存活 + Ctrl 展战备 + 150%缩放 + 60%纵移时全部有效成员完整留在视口内！
    if (row_count > 0) {
        float total_h_per_baseunit = 0.0f;
        for (std::int32_t i = 0; i < row_count; ++i) {
            const SquadMemberSnapshot& rm = rows[i].member;
            const float rm_scale = rm.is_local ? 1.0f : 0.75f;
            const float rm_hp    = IsFiniteFloat(rm.hp) ? rm.hp : 0.0f;
            const bool  rm_dead  = (!rm.is_local && (!rm.is_alive || rm_hp <= 0.0f));
            int rm_valid_strats  = 0;
            if (!rm_dead && !rm.is_local && squad_cfg.show_stratagems && ctrl_on) {
                for (int s = 0; s < 4; ++s) {
                    if (rm.stratagems[s].valid) {
                        ++rm_valid_strats;
                    }
                }
            }
            const bool rm_show_strat = (rm_valid_strats > 0);
            total_h_per_baseunit += (138.0f + (rm_show_strat ? 84.0f : 0.0f)) * rm_scale;
            if (i + 1 < row_count) {
                total_h_per_baseunit += 17.0f;
            }
        }

        constexpr float kTopSafeMargin    = 4.0f;
        constexpr float kBottomSafeMargin = 2.0f;
        const float     max_stack_h       = std::max(16.0f, vh - kTopSafeMargin - kBottomSafeMargin);
        if (total_h_per_baseunit > 1.0f) {
            const float max_unit_for_h = max_stack_h / total_h_per_baseunit;
            if (baseunit > max_unit_for_h) {
                baseunit = max_unit_for_h;
            }
            const float total_stack_h = total_h_per_baseunit * baseunit;
            const float max_bottom    = std::max(kBottomSafeMargin, vh - kTopSafeMargin - total_stack_h);
            if (bottom > max_bottom) {
                bottom = render::SnapPixelCoord(max_bottom);
            }
        }
    }
    float cursor = bottom;

    // ========================================================================
    // C. 逐卡片极简无背景/纯黑透明渐隐渲染（仅由 fg_alpha > 0.001f 门控）
    // ========================================================================
    if ((has_squad_cards || preview) && row_count > 0 &&
        hud_scale > 0.001f && baseunit > 0.001f && fg_alpha > 0.001f) {
    // 顶层全视口裁剪强制 intersect_with_current=false，彻底免疫同进程外置插件残留局部 ClipRect
    ScopedClipRect viewport_clip(draw_list, 0.0f, 0.0f, vw, vh, false);
    const EffectiveClipBox active_clip_box = ResolveEffectiveClipBox(draw_list, vw, vh);
    std::int32_t expected_teammate_cards = 0;
    std::int32_t visible_teammate_cards  = 0;
    if (!preview && squad_cfg.show_teammates) {
        for (std::int32_t i = 0; i < row_count; ++i) {
            if (!rows[i].member.is_local) {
                ++expected_teammate_cards;
            }
        }
    }
    for (std::int32_t idx = 0; idx < row_count; ++idx) {
        const DisplayRowData&      drow = rows[idx];
        const SquadMemberSnapshot& m    = drow.member;
        // 优先真实玩家槽位 0..3，越界时回退当前行索引 idx
        const std::int32_t slot_0_to_3  = (m.slot_index >= 0 && m.slot_index < 4)
                                              ? m.slot_index
                                              : SafeClampInt(idx, 0, 3);
        SquadSlotAnimState& anim        = slot_anims_[slot_0_to_3];

        const float unit         = baseunit * (m.is_local ? 1.0f : 0.75f);
        const float resourcesize = SmoothScaleSize(
            (m.is_local ? 24.5f : 20.0f) * unit,
            (m.is_local ? 32.0f : 27.0f) * unit,
            text_scale);

        const float raw_hp        = IsFiniteFloat(m.hp) ? m.hp : 0.0f;
        const bool  is_dead_status= !m.is_alive || (raw_hp <= 0.0f);
        const bool  dead_teammate = (!m.is_local && is_dead_status);

        // 阵亡或切换实体时同步清理红尾、闪烁与补给缓存
        if (is_dead_status) {
            anim = SquadSlotAnimState{};
        } else if (!anim.initialized || (m.unit_ref != 0u && anim.last_unit_ref != m.unit_ref)) {
            anim = SquadSlotAnimState{};
            anim.initialized   = true;
            anim.last_unit_ref = m.unit_ref;
            anim.hp_current    = SafeClamp(raw_hp, 0.0f, 1000000.0f);
            anim.hp_trail_top  = anim.hp_current;
        } else {
            anim.stim_gain_timer      = std::max(0.0f, anim.stim_gain_timer - safe_dt);
            anim.grenade_gain_timer   = std::max(0.0f, anim.grenade_gain_timer - safe_dt);
            anim.primary_flash_timer  = std::max(0.0f, anim.primary_flash_timer - safe_dt);
            anim.secondary_flash_timer= std::max(0.0f, anim.secondary_flash_timer - safe_dt);
            anim.support_flash_timer  = std::max(0.0f, anim.support_flash_timer - safe_dt);
        }

        // 统计有效战备数量（最多展示前 4 槽）
        int valid_strats = 0;
        for (int s = 0; s < 4; ++s) {
            if (m.stratagems[s].valid) {
                ++valid_strats;
            }
        }
        const bool show_strat = (!dead_teammate && !m.is_local &&
                                 squad_cfg.show_stratagems && ctrl_on && valid_strats > 0);

        const float icon_size    = std::min(34.0f, 14.0f * icon_scale) * unit;
        const float strat_height = show_strat ? (84.0f * unit) : 0.0f;
        const float resource_y   = 14.0f * unit;
        const float bar_y        = 80.0f * unit;
        const float hp_y         = 48.0f * unit;
        const float head_y       = 104.0f * unit;
        const float cardh        = 138.0f * unit;
        const float width        = 537.0f * unit;
        const float gap          = 17.0f * baseunit;
        const float text_offset  = 14.0f * unit;

        // 优先使用玩家槽位真实颜色 row.rgb，否则使用 P1~P4 标准调色板
        RgbColor ink = kSquadSlotPalette[slot_0_to_3];
        (void)TryReadMemberSlotRgb(m, ink);

        const float y  = cursor + strat_height;
        const float px = base_x;
        cursor         = y + cardh + gap;

        // --------------------------------------------------------------------
        // C.1 按住 CTRL 时在存活队友卡片下方展开 84*u 四战备抽屉
        //     底板与极细外框严格受 bg_alpha 控制（0% 全透明无底无框 -> 100% 纯黑底）
        // --------------------------------------------------------------------
        if (show_strat) {
            const float strat_x     = px;
            const float strat_width = width;
            const float yy          = y - strat_height;
            const float cell        = (strat_width - 24.0f * unit) / 4.0f;
            const float sym_size    = 46.0f * unit;

            if (bg_alpha > 0.001f) {
                const auto strat_bg_a     = static_cast<std::uint8_t>(SafeClamp(bg_alpha, 0.0f, 1.0f) * 255.0f + 0.5f);
                const auto strat_border_a = static_cast<std::uint8_t>(SafeClamp(bg_alpha, 0.0f, 1.0f) * 64.0f + 0.5f);
                if (strat_bg_a > 0u) {
                    DrawStRect(draw_list, vh, strat_x, yy, strat_width, strat_height, IM_COL32(0u, 0u, 0u, strat_bg_a));
                }
                if (strat_border_a > 0u) {
                    const ImU32 strat_border_col = IM_COL32(255u, 255u, 255u, strat_border_a);
                    const float sbt              = std::max(1.0f, unit);
                    DrawStRect(draw_list, vh, strat_x, yy, strat_width, sbt, strat_border_col);
                    if (strat_height > sbt) {
                        DrawStRect(draw_list, vh, strat_x, yy + sbt, sbt, strat_height - sbt, strat_border_col);
                        DrawStRect(draw_list, vh, strat_x + strat_width - sbt, yy + sbt, sbt, strat_height - sbt, strat_border_col);
                    }
                }
            }

            for (int si = 0; si < 4; ++si) {
                const StratagemSlotSnapshot& st = m.stratagems[si];
                const float cell_x = strat_x + 12.0f * unit + static_cast<float>(si) * cell;

                if (st.valid) {
                    const float ix = cell_x + (cell - sym_size) * 0.5f;
                    const float iy = yy + 30.0f * unit;
                    DrawStStratagemSymbol(draw_list, vh, st, ix, iy, sym_size, fg_alpha);
                }

                // 优先消费 StratagemSlotSnapshot::arrival_sec (>0.05s) 绘制真实 "IN X.Xs" 呼入倒计时，其次普通冷却 MM:SS
                char cap_buf[24]{};
                StackTextBuilder csb(cap_buf, sizeof(cap_buf));
                float incoming_rem = 0.0f;
                const bool is_incoming = st.valid && ReadStratagemIncoming(st, incoming_rem);
                const bool is_cooling  = st.valid && !is_incoming && !st.is_ready &&
                                         IsFiniteFloat(st.cooldown_remaining) && st.cooldown_remaining > 0.0f;
                if (!st.valid) {
                    csb.AppendCStr("--");
                } else if (is_incoming) {
                    if (IsFiniteFloat(incoming_rem) && incoming_rem > 0.05f) {
                        csb.AppendCStr("IN ");
                        const float clamped_rem = SafeClamp(incoming_rem, 0.05f, 999.9f);
                        const std::int32_t tenths = static_cast<std::int32_t>(std::floor(clamped_rem * 10.0f + 0.5f));
                        csb.AppendInt(tenths / 10);
                        csb.AppendChar('.');
                        csb.AppendInt(tenths % 10);
                        csb.AppendChar('s');
                    } else {
                        csb.AppendCStr("--");
                    }
                } else if (is_cooling) {
                    if (IsFiniteFloat(st.cooldown_remaining) && st.cooldown_remaining > 0.0f) {
                        const std::int32_t secs = std::min(359999, static_cast<std::int32_t>(std::ceil(st.cooldown_remaining)));
                        csb.AppendTwoDigits(secs / 60);
                        csb.AppendChar(':');
                        csb.AppendTwoDigits(secs % 60);
                    } else {
                        csb.AppendCStr("--");
                    }
                } else if (st.charges_left >= 0 && st.charges_left <= 10000) {
                    csb.AppendInt(st.charges_left);
                } else if (st.is_ready) {
                    csb.AppendCStr((st.charges_left == -1) ? (is_en ? "READY" : "已就绪") : "--");
                } else {
                    csb.AppendCStr("--");
                }

                const RgbColor cap_rgb = is_incoming ? RgbColor{255u, 226u, 118u} : ink;
                DrawStText(
                    draw_list, vh, csb.c_str(),
                    cell_x + 8.0f * unit,
                    yy + 7.0f * unit,
                    SmoothScaleSize(18.0f * unit, 22.0f * unit, text_scale),
                    cell - 16.0f * unit,
                    cap_rgb,
                    fg_alpha,
                    true);
            }
        }

        // 记录本张核心卡片（不含演示/QScan）的起始顶点数，严格按当前生效裁剪框（_ClipRectStack ∩ 视口）校验可见提交
        const int card_core_vtx_begin = draw_list->VtxBuffer.Size;
        const float card_im_x0 = px;
        const float card_im_y0 = vh - (y + cardh);
        const float card_im_x1 = px + width;
        const float card_im_y1 = vh - y;
        auto record_core_card_feedback = [&]() noexcept {
            if (!preview &&
                IsCardRectVisibleInClipBox(card_im_x0, card_im_y0, card_im_x1, card_im_y1, active_clip_box) &&
                HasSubmittedGeometryInClipBox(draw_list, card_core_vtx_begin, draw_list->VtxBuffer.Size, active_clip_box)) {
                if (m.is_local) {
                    last_draw_feedback_.local_card_drawn = true;
                } else {
                    ++visible_teammate_cards;
                }
            }
        };

        // --------------------------------------------------------------------
        // C.2 纯黑到全透明背景底板 (bg_alpha <= 0.001f 完全不画底板与外框) +
        //     常驻左侧 3*unit 玩家槽位辨识竖条 (随 fg_alpha 显隐)
        // --------------------------------------------------------------------
        if (bg_alpha > 0.001f) {
            const auto bg_a     = static_cast<std::uint8_t>(SafeClamp(bg_alpha, 0.0f, 1.0f) * 255.0f + 0.5f);
            const auto border_a = static_cast<std::uint8_t>(SafeClamp(bg_alpha, 0.0f, 1.0f) * 64.0f + 0.5f);
            if (bg_a > 0u) {
                DrawStRect(draw_list, vh, px, y, width, cardh, IM_COL32(0u, 0u, 0u, bg_a));
            }
            if (border_a > 0u) {
                const ImU32 card_border_col = IM_COL32(255u, 255u, 255u, border_a);
                const float bt              = std::max(1.0f, unit);
                DrawStRect(draw_list, vh, px, y, width, bt, card_border_col);
                DrawStRect(draw_list, vh, px, y + cardh - bt, width, bt, card_border_col);
                if (cardh > 2.0f * bt) {
                    DrawStRect(draw_list, vh, px, y + bt, bt, cardh - 2.0f * bt, card_border_col);
                    DrawStRect(draw_list, vh, px + width - bt, y + bt, bt, cardh - 2.0f * bt, card_border_col);
                }
            }
        }
        DrawStRect(draw_list, vh, px, y, 3.0f * unit, cardh, MakeCol01(ink, fg_alpha));

        // --------------------------------------------------------------------
        // C.3 玩家昵称与等级文本准备 (绝不用 P1..P4 前缀覆盖真实名字)
        // --------------------------------------------------------------------
        const char* disp_name = m.name_utf8;
        if (disp_name[0] == '\0' || std::strncmp(disp_name, "Player (", 8) == 0) {
            disp_name = m.is_local ? (is_en ? "You" : "自己") : (is_en ? "Ally" : "队友");
        }

        char level_buf[24]{};
        StackTextBuilder lsb(level_buf, sizeof(level_buf));
        if (drow.level >= 1 && drow.level <= 300) {
            lsb.AppendCStr("LV.");
            lsb.AppendInt(drow.level);
        }

        const float tx = px + text_offset;

        // --------------------------------------------------------------------
        // C.4 阵亡队友态卡片布局 (复用统一顶行 DrawSquadCardHeaderRow)
        // --------------------------------------------------------------------
        if (dead_teammate) {
            const char* dead_label = (reinforcements == 0)
                                         ? (is_en ? "DEAD" : "死亡")
                                         : (is_en ? "Awaiting Reinforcements" : "等待增援");
            const float room = width - text_offset - 22.0f * unit;
            DrawSquadCardHeaderRow(
                draw_list, vh, disp_name, lsb.c_str(), lsb.size(),
                tx, room, y, bar_y, cardh, unit, text_scale,
                false, ink, fg_alpha);
            DrawStText(
                draw_list, vh, dead_label,
                tx, y + 54.0f * unit,
                SmoothScaleSize(24.0f * unit, 32.0f * unit, text_scale), room,
                RgbColor{224u, 224u, 224u}, fg_alpha, true);
            record_core_card_feedback();
            continue;
        }

        // --------------------------------------------------------------------
        // C.5 存活态 5 段空心+实心生命条与掉血红尾
        // --------------------------------------------------------------------
        const float available = (m.is_local ? 220.0f : 290.0f) * unit;
        const float cur_hp    = !is_dead_status ? SafeClamp(raw_hp, 0.0f, 1000000.0f) : 0.0f;
        const float max_hp    = SafeClamp(SafeFinite(m.hp_max, 125.0f), 1.0f, 1000000.0f);

        // 直接使用真实生命值 row.health (每格固定 25 HP，绝不除以 max_hp 归一化)
        if (is_dead_status || cur_hp <= 0.0f || cur_hp > anim.hp_current + 0.05f) {
            anim.hp_current       = cur_hp;
            anim.hp_trail_top     = cur_hp;
            anim.hp_damage_age_sec= -1.0f;
        } else if (cur_hp < anim.hp_current - 0.05f) {
            anim.hp_trail_top     = std::max(anim.hp_trail_top, anim.hp_current);
            anim.hp_current       = cur_hp;
            anim.hp_damage_age_sec= 0.0f;
        } else if (anim.hp_damage_age_sec >= 0.0f) {
            anim.hp_damage_age_sec += safe_dt;
        }

        float trail_top_hp = cur_hp;
        if (!is_dead_status && anim.hp_damage_age_sec >= 0.0f) {
            const float f = SafeClamp(1.0f - std::max(0.0f, anim.hp_damage_age_sec - 0.18f) / 0.45f, 0.0f, 1.0f);
            trail_top_hp = anim.hp_current + (anim.hp_trail_top - anim.hp_current) * f;
            if (f <= 0.0f) {
                anim.hp_damage_age_sec = -1.0f;
                anim.hp_trail_top      = anim.hp_current;
            }
        }

        {
            const float seg_gap     = 3.0f * unit;
            const float seg_w       = std::max(2.0f, (available - 4.0f * seg_gap) / 5.0f);
            const float border_t    = std::max(0.5f, unit);
            const float hh          = std::max(2.0f, 11.0f * unit);
            const float inner_seg_w = std::max(0.0f, seg_w - 2.0f * border_t);
            const float inner_seg_h = std::max(0.0f, hh - 2.0f * border_t);
            const float yy            = y + bar_y;
            const ImU32 bar_col       = MakeCol01(ink, fg_alpha);
            const ImU32 tail_col      = MakeCol01(RgbColor{255u, 72u, 72u}, fg_alpha);
            const auto  seg_outline_a = static_cast<std::uint8_t>(SafeClamp(fg_alpha, 0.0f, 1.0f) * 210.0f + 0.5f);
            const ImU32 seg_outline_col = IM_COL32(0u, 0u, 0u, seg_outline_a);

            for (int seg = 0; seg < 5; ++seg) {
                const float xx = tx + static_cast<float>(seg) * (seg_w + seg_gap);
                // 紧贴单格尺寸的 1px 深黑外描边底框（随 fg_alpha 显隐，不画大底板），确保 0% 全透明雪地上实/空血格边界清晰
                if (seg_outline_a > 0u) {
                    DrawStRect(draw_list, vh, xx - 1.0f, yy - 1.0f, seg_w + 2.0f, hh + 2.0f, seg_outline_col);
                }
                DrawStRect(draw_list, vh, xx, yy, seg_w, border_t, bar_col);
                DrawStRect(draw_list, vh, xx, yy + hh - border_t, seg_w, border_t, bar_col);
                if (inner_seg_h > 0.05f) {
                    DrawStRect(draw_list, vh, xx, yy + border_t, border_t, inner_seg_h, bar_col);
                    DrawStRect(draw_list, vh, xx + seg_w - border_t, yy + border_t, border_t, inner_seg_h, bar_col);
                }

                const float f_lo = SafeClamp((cur_hp - 25.0f * static_cast<float>(seg)) / 25.0f, 0.0f, 1.0f);
                const float f_hi = SafeClamp((trail_top_hp - 25.0f * static_cast<float>(seg)) / 25.0f, 0.0f, 1.0f);
                if (f_lo > 0.0f && inner_seg_w > 0.05f && inner_seg_h > 0.05f) {
                    DrawStRect(draw_list, vh, xx + border_t, yy + border_t,
                               inner_seg_w * f_lo, inner_seg_h, bar_col);
                }
                if (f_hi > f_lo && inner_seg_w > 0.05f && inner_seg_h > 0.05f) {
                    DrawStRect(draw_list, vh,
                               xx + border_t + inner_seg_w * f_lo,
                               yy + border_t,
                               inner_seg_w * (f_hi - f_lo),
                               inner_seg_h,
                               tail_col);
                }
            }
        }

        // 可选强化剂图标 (按 20 种已定义 booster_id / booster_hash 区分底色、几何纹样与短代号；位置微收紧为 38*u)
        float booster_offset = 0.0f;
        if (squad_cfg.show_boosters && (drow.booster_hash != 0u || m.booster_id > 0u)) {
            DrawStBoosterBadge(
                draw_list, vh, tx, y + head_y - 3.0f * unit, 30.0f * unit,
                m.booster_id, drow.booster_hash, fg_alpha, fg_alpha);
            booster_offset = 38.0f * unit;
        }

        // --------------------------------------------------------------------
        // C.6 本地玩家顶排支援武器+背包右锚点自适应测量 & 队友背包详细度优先解析
        // --------------------------------------------------------------------
        char pack_str[40]{};
        StackTextBuilder pack_sb(pack_str, sizeof(pack_str));
        std::int8_t team_pack_warn = 0; // 0=normal, 1=low(orange), 2=empty(red)
        if (m.is_local) {
            FormatLocalBackpackText(m, is_en, pack_sb);
        } else if (squad_cfg.team_backpack_reads && (m.backpack.valid || m.backpack.kind != BackpackKind::None)) {
            const BackpackSnapshot& bp = m.backpack;
            const bool has_trusted_charges = (bp.charges_current >= 0 && bp.charges_current <= 99999) &&
                                             (bp.deposit_valid || bp.charges_current > 0);
            const bool has_valid_max       = (bp.charges_max > 0 && bp.charges_max <= 99999);
            bool wrote_detail = false;

            pack_sb.AppendCStr(is_en ? "Pack " : "背包 ");

            // 1. 补给背包 / 弹药包 / 守卫犬 / 便携地狱火：有可读格数时优先显示 cur/max 或 cur
            if (bp.kind == BackpackKind::SupplyPack || bp.item_hash == kHashSupplyPack) {
                if (has_trusted_charges && has_valid_max) {
                    pack_sb.AppendInt(bp.charges_current);
                    pack_sb.AppendChar('/');
                    pack_sb.AppendInt(bp.charges_max);
                    team_pack_warn = (bp.charges_current <= 0) ? 2 : (bp.charges_current * 2 <= bp.charges_max ? 1 : 0);
                    wrote_detail = true;
                } else if (has_trusted_charges) {
                    pack_sb.AppendInt(bp.charges_current);
                    team_pack_warn = (bp.charges_current <= 0) ? 2 : (bp.charges_current <= 1 ? 1 : 0);
                    wrote_detail = true;
                }
            } else if (bp.kind == BackpackKind::C4Pack ||
                       bp.item_hash == kHashC4PackRes || bp.item_hash == kHashC4Entity) {
                if (has_trusted_charges) {
                    pack_sb.AppendInt(bp.charges_current);
                    team_pack_warn = (bp.charges_current <= 0) ? 2 : (bp.charges_current <= 1 ? 1 : 0);
                    wrote_detail = true;
                }
            } else if (bp.kind == BackpackKind::ShieldPack ||
                       bp.item_hash == kHashShieldPack || bp.item_hash == kHashBallisticShd || bp.item_hash == kHashDirShield) {
                const bool has_ratio = IsFiniteFloat(bp.ratio) && bp.ratio >= 0.0f && bp.ratio <= 1.0f &&
                                       (bp.ratio > 0.001f || bp.is_active || bp.deposit_valid);
                if (has_ratio) {
                    const std::int32_t pct = static_cast<std::int32_t>(SafeClamp(bp.ratio, 0.0f, 1.0f) * 100.0f + 0.5f);
                    pack_sb.AppendInt(pct);
                    pack_sb.AppendChar('%');
                    team_pack_warn = (pct <= 0) ? 2 : (pct < 35 ? 1 : 0);
                    wrote_detail = true;
                }
            } else if (bp.kind == BackpackKind::JumpPack || bp.kind == BackpackKind::HoverPack ||
                       bp.item_hash == kHashJumpPack || bp.item_hash == kHashHoverPack) {
                float ready_pct = -1.0f;
                if (IsFiniteFloat(bp.ratio) && bp.ratio >= 0.0f && bp.ratio <= 1.0f && (bp.ratio > 0.001f || bp.deposit_valid)) {
                    ready_pct = bp.ratio * 100.0f;
                } else if (IsFiniteFloat(bp.cooldown_ratio) && bp.cooldown_ratio > 0.001f && bp.cooldown_ratio <= 1.0f) {
                    ready_pct = (1.0f - bp.cooldown_ratio) * 100.0f;
                }
                if (ready_pct >= 0.0f) {
                    const std::int32_t pct = static_cast<std::int32_t>(SafeClamp(ready_pct, 0.0f, 100.0f) + 0.5f);
                    pack_sb.AppendInt(pct);
                    pack_sb.AppendChar('%');
                    team_pack_warn = (pct < 30) ? 1 : 0;
                    wrote_detail = true;
                }
            } else if (has_trusted_charges) {
                pack_sb.AppendInt(bp.charges_current);
                if (has_valid_max) {
                    pack_sb.AppendChar('/');
                    pack_sb.AppendInt(bp.charges_max);
                    team_pack_warn = (bp.charges_current <= 0) ? 2 : (bp.charges_current * 2 < bp.charges_max ? 1 : 0);
                } else {
                    team_pack_warn = (bp.charges_current <= 0) ? 2 : 0;
                }
                wrote_detail = true;
            }

            // 仅无明细可读时回退「正常/不足/耗尽」
            if (!wrote_detail) {
                std::int8_t pw = drow.override_pack_warn;
                if (pw < 0) {
                    if (bp.deposit_valid && has_valid_max && bp.charges_current >= 0 && bp.charges_current <= 99999) {
                        pw = (bp.charges_current <= 0) ? 2 : (bp.charges_current * 2 < bp.charges_max ? 1 : 0);
                    } else if (bp.charges_current < 0) {
                        pw = 0; // Deposit 不可读绝不报假耗尽
                    } else {
                        pw = (bp.ratio <= 0.01f && !bp.is_active && bp.kind == BackpackKind::ShieldPack) ? 1 : 0;
                    }
                }
                team_pack_warn = pw;
                if (pw == 2) pack_sb.AppendCStr(is_en ? "Empty" : "耗尽");
                else if (pw == 1) pack_sb.AppendCStr(is_en ? "Low" : "不足");
                else pack_sb.AppendCStr(is_en ? "OK" : "正常");
            }
        }

        bool  has_local_equip_bar = false;
        float equip_left          = 0.0f;
        float equip_top_fit       = 1.0f;
        float equip_top_icon_gap  = std::max(4.0f, 6.0f * unit);
        float equip_support_iw    = 0.0f;
        float equip_support_ih    = 0.0f;
        float equip_support_x     = 0.0f;
        float equip_support_room  = 0.0f;
        float equip_support_size  = SafeClamp(SmoothScaleSize(20.0f * unit, 28.0f * unit, text_scale), 0.0f, 160.0f);
        float equip_pack_iw       = 0.0f;
        float equip_pack_x        = 0.0f;
        float equip_pack_room     = 0.0f;
        float equip_pack_size     = SafeClamp(SmoothScaleSize(22.0f * unit, 28.0f * unit, text_scale), 0.0f, 160.0f);
        FormattedWeaponAmmo support_ammo{};

        if (m.is_local && !is_dead_status) {
            const bool support_empty = !m.support.valid;
            const bool pack_empty    = pack_sb.empty();
            if (!support_empty) {
                support_ammo = EvaluateWeaponAmmo(
                    m.support, m.backpack, is_en, anim_time_sec_,
                    anim.last_support_rounds, anim.support_tint, anim.support_flash_timer);
            } else {
                anim.last_support_rounds = -1;
                anim.support_flash_timer = 0.0f;
            }
            const float raw_sup_room = support_empty
                                           ? 0.0f
                                           : SafeClamp(MeasureTextWidthSafe(draw_list, equip_support_size, support_ammo.text) + 2.0f * unit + 2.0f,
                                                       2.0f * unit, 220.0f * unit);
            const float raw_pack_room = pack_empty
                                            ? 0.0f
                                            : (IsWarpPack(m.backpack)
                                                   ? (56.0f * unit)
                                                   : SafeClamp(MeasureTextWidthSafe(draw_list, equip_pack_size, pack_sb.c_str()) + 2.0f * unit + 2.0f,
                                                               2.0f * unit, 160.0f * unit));
            const float raw_sup_iw  = support_empty ? 0.0f : (std::min(136.0f, 40.0f * icon_scale) * unit);
            const float raw_sup_ih  = support_empty ? 0.0f : (std::min(30.0f,  12.0f * icon_scale) * unit);
            const float raw_pack_iw = pack_empty    ? 0.0f : (std::min(32.0f,  16.0f * icon_scale) * unit);

            // 拆除旧 240*u/270*u 墙：按 text_scale 与等级显隐动态保护左侧名字+等级空间，同时严格保留图标->弹药数字最小间距 >= max(4px, 6u)
            const float card_right_safe = tx + 490.0f * unit;
            const float extra_t         = SafeClamp(text_scale - 1.0f, 0.0f, 1.0f);
            const float min_header_w    = !lsb.empty()
                                              ? ((210.0f + 50.0f * extra_t) * unit)
                                              : ((160.0f + 35.0f * extra_t) * unit);
            const float max_header_end  = card_right_safe - 180.0f * unit;
            const float min_equip_left  = std::max(
                tx + booster_offset + 48.0f * unit,
                std::min(max_header_end, tx + booster_offset + min_header_w));
            const float max_top_w       = std::max(32.0f * unit, card_right_safe - min_equip_left);

            float top_icon_gap = std::max(4.0f, 6.0f * unit);
            float top_pair_gap = (!support_empty && !pack_empty) ? std::max(6.0f, 12.0f * unit) : 0.0f;
            float fixed_gaps   = (support_empty ? 0.0f : top_icon_gap) +
                                 (pack_empty ? 0.0f : top_icon_gap) +
                                 top_pair_gap;
            if (fixed_gaps > max_top_w * 0.35f && fixed_gaps > 1.0f) {
                const float gscale = (max_top_w * 0.35f) / fixed_gaps;
                top_icon_gap *= gscale;
                top_pair_gap *= gscale;
                fixed_gaps   *= gscale;
            }
            equip_top_icon_gap = top_icon_gap;

            const float raw_scalable_w   = raw_sup_iw + raw_sup_room + raw_pack_iw + raw_pack_room;
            const float avail_scalable_w = std::max(16.0f * unit, max_top_w - fixed_gaps);
            equip_top_fit = (raw_scalable_w > avail_scalable_w && raw_scalable_w > 1.0f)
                                ? SafeClamp(avail_scalable_w / raw_scalable_w, 0.25f, 1.0f)
                                : 1.0f;

            equip_support_iw   = raw_sup_iw * equip_top_fit;
            equip_support_ih   = raw_sup_ih * equip_top_fit;
            equip_support_room = support_empty ? 0.0f : std::max(1.0f, raw_sup_room * equip_top_fit);
            equip_pack_iw      = raw_pack_iw * equip_top_fit;
            equip_pack_room    = pack_empty ? 0.0f : std::max(1.0f, raw_pack_room * equip_top_fit);

            const float fitted_pack_tot = pack_empty    ? 0.0f : (equip_pack_iw + top_icon_gap + equip_pack_room);
            const float fitted_sup_tot  = support_empty ? 0.0f : (equip_support_iw + top_icon_gap + equip_support_room + top_pair_gap);
            const float total_top_w     = fitted_sup_tot + fitted_pack_tot;

            has_local_equip_bar = (total_top_w > 0.5f);
            equip_left          = std::max(min_equip_left, card_right_safe - total_top_w);
            equip_support_x     = equip_left + equip_support_iw + top_icon_gap;
            equip_pack_x        = equip_left + fitted_sup_tot;
        }

        // --------------------------------------------------------------------
        // C.7 绘制顶排名字 + LV.xxx 等级 与 中排 "生命 cur/max" (0%~200% 平滑字号，0 碰血条)
        // --------------------------------------------------------------------
        {
            const float name_start_x = tx + booster_offset;
            const float room = has_local_equip_bar
                                   ? std::max(56.0f * unit, equip_left - name_start_x - 8.0f * unit)
                                   : ((m.is_local ? 490.0f : 500.0f) * unit - booster_offset);
            DrawSquadCardHeaderRow(
                draw_list, vh, disp_name, lsb.c_str(), lsb.size(),
                name_start_x, room, y, bar_y, cardh, unit, text_scale,
                m.is_local, ink, fg_alpha);

            char hp_buf[40];
            StackTextBuilder hsb(hp_buf, sizeof(hp_buf));
            hsb.AppendCStr(is_en ? "HP " : "生命 ");
            hsb.AppendInt(static_cast<std::int32_t>(std::floor(cur_hp)));
            hsb.AppendChar('/');
            hsb.AppendInt(static_cast<std::int32_t>(std::floor(max_hp)));
            const float hp_sz   = SmoothScaleSize(24.0f * unit, 31.0f * unit, text_scale);
            const float hp_st_y = y + hp_y - std::max(0.0f, (hp_sz - 27.0f * unit) * 0.5f);
            DrawStText(draw_list, vh, hsb.c_str(), tx, hp_st_y, hp_sz, available, ink, fg_alpha, false);
        }

        // --------------------------------------------------------------------
        // C.8 本地玩家存活：主/副/支援三槽武器轮廓与弹药 + 底排三栏自适应缩放
        // --------------------------------------------------------------------
        if (m.is_local && !is_dead_status) {
            // 针剂与手雷文本及闪烁状态 (BAR8OriginalHUD.resource)
            char stim_str[32]{};
            StackTextBuilder stim_sb(stim_str, sizeof(stim_str));
            stim_sb.AppendCStr(is_en ? "Stims " : "针剂 ");
            if (m.stims >= 0 && m.stims_max > 0) {
                stim_sb.AppendInt(m.stims);
                stim_sb.AppendChar('/');
                stim_sb.AppendInt(m.stims_max);
            } else {
                stim_sb.AppendCStr("--");
            }
            if (m.stims >= 0) {
                if (anim.last_stims >= 0 && m.stims > anim.last_stims) {
                    anim.stim_gain_timer = 0.25f;
                }
                anim.last_stims = m.stims;
            }
            const bool  stim_gain = (anim.stim_gain_timer > 0.0f);
            const bool  stim_low  = (m.stims >= 0 && ((m.stims_max > 0 && static_cast<std::int64_t>(m.stims) * 4LL <= static_cast<std::int64_t>(m.stims_max)) || m.stims == 0));
            const float stim_op   = (stim_low && !stim_gain) ? std::max(0.45f, 0.725f + 0.275f * std::cos(anim_time_sec_ * kPi * 4.0f)) : 1.0f;
            const RgbColor stim_col = stim_gain ? RgbColor{164u, 222u, 255u} : (stim_low ? RgbColor{255u, 82u, 82u} : ink);

            char gren_str[32]{};
            StackTextBuilder gren_sb(gren_str, sizeof(gren_str));
            gren_sb.AppendCStr(is_en ? "Nades " : "手雷 ");
            if (m.grenades >= 0 && m.grenades_max > 0) {
                gren_sb.AppendInt(m.grenades);
                gren_sb.AppendChar('/');
                gren_sb.AppendInt(m.grenades_max);
            } else {
                gren_sb.AppendCStr("--");
            }
            if (m.grenades >= 0) {
                if (anim.last_grenades >= 0 && m.grenades > anim.last_grenades) {
                    anim.grenade_gain_timer = 0.25f;
                }
                anim.last_grenades = m.grenades;
            }
            const bool  gren_gain = (anim.grenade_gain_timer > 0.0f);
            const bool  gren_low  = (m.grenades >= 0 && ((m.grenades_max > 0 && static_cast<std::int64_t>(m.grenades) * 4LL <= static_cast<std::int64_t>(m.grenades_max)) || m.grenades == 0));
            const float gren_op   = (gren_low && !gren_gain) ? std::max(0.45f, 0.725f + 0.275f * std::cos(anim_time_sec_ * kPi * 4.0f)) : 1.0f;
            const RgbColor gren_col = gren_gain ? RgbColor{164u, 222u, 255u} : (gren_low ? RgbColor{255u, 82u, 82u} : ink);

            const FormattedWeaponAmmo sec_ammo = EvaluateWeaponAmmo(
                m.secondary, m.backpack, is_en, anim_time_sec_,
                anim.last_secondary_rounds, anim.secondary_tint, anim.secondary_flash_timer);
            const FormattedWeaponAmmo pri_ammo = EvaluateWeaponAmmo(
                m.primary, m.backpack, is_en, anim_time_sec_,
                anim.last_primary_rounds, anim.primary_tint, anim.primary_flash_timer);

            // 底排三栏自适应缩放计算（Stim 采用 3:1 横向宽框适配原生 0° 水平治疗针 96x32；副武器无效时仅排 2 栏防挤占与空槽鬼影）
            // 显式保底图标->文字间距 f_icon_gap >= max(4px, 6u)，杜绝低分辨率/高字号下枪管压进数字
            struct FooterSlot { float x, iw, ih, size, room, number_x; };
            FooterSlot footer[3]{};
            {
                const int   footer_count = m.secondary.valid ? 3 : 2;
                const float sizes[3] = {
                    SmoothScaleSize(24.5f * unit, 32.0f * unit, text_scale),
                    SmoothScaleSize(24.5f * unit, 32.0f * unit, text_scale),
                    SmoothScaleSize(24.5f * unit, 30.0f * unit, text_scale),
                };
                const char* strings[3]  = {stim_sb.c_str(), gren_sb.c_str(), sec_ammo.text};
                const float stim_base_w = std::min(64.0f, 24.0f * icon_scale) * unit;
                const float stim_base_h = stim_base_w / 3.0f;
                const float widths[3]   = {stim_base_w, icon_size, std::min(168.0f, 52.0f * icon_scale) * unit};
                const float heights[3]  = {stim_base_h, icon_size, std::min(30.0f,  14.0f * icon_scale) * unit};
                const float budget      = std::max(16.0f * unit, width - text_offset - 22.0f * unit);

                float f_icon_gap = std::max(4.0f, 6.0f * unit);
                float f_col_gap  = std::max(5.0f, 8.0f * unit);
                float fixed_gaps = static_cast<float>(footer_count) * f_icon_gap +
                                   static_cast<float>(footer_count - 1) * f_col_gap;
                if (fixed_gaps > budget * 0.35f && fixed_gaps > 1.0f) {
                    const float gscale = (budget * 0.35f) / fixed_gaps;
                    f_icon_gap *= gscale;
                    f_col_gap  *= gscale;
                    fixed_gaps *= gscale;
                }

                float scalable_sum = 0.0f;
                float raw_tw[3]{};
                for (int fi = 0; fi < footer_count; ++fi) {
                    raw_tw[fi]    = (sizes[fi] > 1.0f) ? (MeasureTextWidthSafe(draw_list, sizes[fi], strings[fi]) + 2.0f) : 0.0f;
                    scalable_sum += widths[fi] + raw_tw[fi];
                }
                const float avail_scalable = std::max(16.0f * unit, budget - fixed_gaps);
                const float fit = SafeClamp(avail_scalable / std::max(1.0f, scalable_sum), 0.15f, 1.0f);
                float f_cursor  = tx;
                for (int fi = 0; fi < footer_count; ++fi) {
                    const float sz = sizes[fi] * fit;
                    const float iw = widths[fi] * fit;
                    const float ih = heights[fi] * fit;
                    // 字号 >= 4px 区间严格线性成比例，直接复算避免第二轮重复 UTF-8 测宽
                    const float tw = (sizes[fi] >= 4.0f && sz >= 4.0f && sizes[fi] <= 160.0f)
                                         ? SafeClamp(raw_tw[fi] * fit, 0.0f, kSafeCoordLim)
                                         : ((sz > 1.0f) ? (MeasureTextWidthSafe(draw_list, sz, strings[fi]) + 2.0f) : 0.0f);
                    footer[fi] = FooterSlot{
                        f_cursor, iw, ih, sz, tw + unit, f_cursor + iw + f_icon_gap
                    };
                    f_cursor = footer[fi].number_x + tw + f_col_gap;
                }
            }

            // 绘制主武器 (中排 [y+46u, y+86u]) / 副武器 (底排第3栏 [y+11u, y+41u]) / 支援重武器 (顶排右锚点 [y+94u, y+132u])
            // 严格跳过任意 valid==false 的空槽位，且中排主武器先测算右侧弹药宽再严格约束枪管右界 <= ammo_left_x - gap，杜绝枪管压字或上下贴边
            const WeaponSlotSnapshot* w_slots[3] = {&m.primary, &m.secondary, &m.support};
            const FormattedWeaponAmmo* w_ammos[3]= {&pri_ammo, &sec_ammo, &support_ammo};
            for (int wi = 0; wi < 3; ++wi) {
                const bool is_support   = (wi == 2);
                const bool is_secondary = (wi == 1);
                if (!w_slots[wi]->valid) {
                    continue;
                }

                const FormattedWeaponAmmo& wa = *w_ammos[wi];
                const RgbColor num_col = (wa.tint < 0) ? RgbColor{255u, 82u, 82u}
                                       : (wa.tint > 0) ? RgbColor{164u, 222u, 255u}
                                                       : ink;
                const float num_alpha = SafeClamp(fg_alpha * SafeFinite(wa.opacity, 1.0f), 0.0f, 1.0f);

                float iw       = 0.0f;
                float ih       = 0.0f;
                float gun_x    = 0.0f;
                float gun_y    = 0.0f;
                float number_x = 0.0f;
                float number_y = 0.0f;
                float room     = 1.0f;
                float size     = 0.0f;

                if (is_support) {
                    size = has_local_equip_bar
                               ? equip_support_size
                               : SafeClamp(SmoothScaleSize(20.0f * unit, 28.0f * unit, text_scale), 0.0f, 160.0f);
                    room = has_local_equip_bar ? equip_support_room : (58.0f * unit);
                    iw   = has_local_equip_bar ? equip_support_iw : (std::min(136.0f, 40.0f * icon_scale) * unit);
                    ih   = has_local_equip_bar ? equip_support_ih : (std::min(30.0f,  12.0f * icon_scale) * unit);
                    number_x = has_local_equip_bar ? equip_support_x : (tx + 376.0f * unit);
                    gun_x    = has_local_equip_bar ? equip_left : (number_x - iw - std::max(4.0f, 6.0f * unit));
                    gun_y    = y + 94.0f * unit + std::max(0.0f, (38.0f * unit - ih) * 0.5f);
                    number_y = wa.has_heat_bar
                                   ? (y + 96.0f * unit)
                                   : (y + 94.0f * unit + std::max(0.0f, (38.0f * unit - size) * 0.5f));
                } else if (is_secondary) {
                    iw       = footer[2].iw;
                    ih       = footer[2].ih;
                    gun_x    = footer[2].x;
                    number_x = footer[2].number_x;
                    size     = footer[2].size;
                    room     = footer[2].room;
                    gun_y    = y + resource_y - 2.0f * unit + std::max(0.0f, (size - ih) * 0.5f);
                    number_y = y + resource_y;
                } else {
                    // 主武器中排 [y+46u, y+86u]：先按实绘字号测算弹药宽 ammo_w（含投影余量），再以 max_icon_right = ammo_left_x - pri_gap 等比钳制枪身
                    size = SafeClamp(SmoothScaleSize(27.0f * unit, 34.0f * unit, text_scale), 0.0f, 160.0f);
                    const float pri_left_bound  = tx + available + std::max(8.0f, 12.0f * unit);
                    const float pri_right_bound = tx + 496.0f * unit;
                    const float pri_span        = std::max(32.0f, pri_right_bound - pri_left_bound);
                    const float measured_ammo_w = wa.has_heat_bar
                                                      ? (72.0f * unit)
                                                      : ((size > 1.0f) ? (MeasureTextWidthSafe(draw_list, size, wa.text) + 2.0f) : 0.0f);
                    const float max_ammo_room   = std::max(24.0f * unit, std::min(110.0f * unit, pri_span * 0.44f));
                    room                        = (measured_ammo_w > 0.5f)
                                                      ? std::min(max_ammo_room, std::max(24.0f * unit, measured_ammo_w))
                                                      : 1.0f;
                    const float ammo_left_x     = pri_right_bound - room;
                    const float pri_gap         = std::max(5.0f, 7.0f * unit);
                    const float max_icon_right  = ammo_left_x - pri_gap;
                    const float avail_icon_w    = std::max(12.0f, max_icon_right - pri_left_bound);

                    iw = std::min(224.0f, 70.0f * icon_scale) * unit;
                    ih = std::min(34.0f,  17.0f * icon_scale) * unit;
                    if (iw > avail_icon_w && iw > 1.0f) {
                        const float k = avail_icon_w / iw;
                        iw = avail_icon_w;
                        ih = std::max(4.0f, ih * k);
                    }
                    gun_x    = max_icon_right - iw;
                    number_x = ammo_left_x;
                    gun_y    = y + 46.0f * unit + std::max(0.0f, (40.0f * unit - ih) * 0.5f);
                    number_y = wa.has_heat_bar
                                   ? (y + 49.0f * unit)
                                   : (y + 46.0f * unit + std::max(0.0f, (40.0f * unit - size) * 0.5f));
                }

                room = std::max(1.0f, SafeFinite(room, 1.0f));
                size = SafeClamp(size, 0.0f, 160.0f);

                const auto resolved_w = render::D3D12TexManager::Instance().ResolveUnifiedHudIcon(
                    render::HudIconLookupCategory::Weapon,
                    w_slots[wi]->item_hash,
                    w_slots[wi]->icon_hash,
                    static_cast<std::uint32_t>(w_slots[wi]->icon_kind));
                if (!DrawStResolvedIcon(draw_list, vh, resolved_w, tex,
                                        gun_x, gun_y, iw, ih, ink, fg_alpha)) {
                    DrawStNativeSupplyIcon(draw_list, vh, textures::HudColorIconId::Ammo, tex,
                                           gun_x, gun_y, iw, ih, ink, fg_alpha);
                }

                if (wa.has_heat_bar) {
                    const float heat_bar_h = std::max(1.5f, 4.0f * unit);
                    DrawStText(draw_list, vh, wa.text, number_x, number_y + 7.0f * unit,
                               std::min(size, SmoothScaleSize(18.0f * unit, 24.0f * unit, text_scale)), room, num_col, num_alpha, false);
                    DrawStRect(draw_list, vh, number_x, number_y, room, heat_bar_h,
                               MakeColAlpha255(num_col, 65.0f * num_alpha));
                    const float hw = room * SafeClamp(wa.heat_ratio, 0.0f, 1.0f);
                    if (hw > 0.0f) {
                        DrawStRect(draw_list, vh, number_x, number_y, hw, heat_bar_h,
                                   MakeColAlpha255(num_col, 255.0f * num_alpha));
                    }
                } else {
                    DrawStText(draw_list, vh, wa.text, number_x, number_y, size, room, num_col, num_alpha, false);
                }
            }

            // 绘制顶排右侧本地背包图标与读数 / 传送包 3 格热裕度条（严格限定在顶排 [y+94u, y+132u]，杜绝下探撞入 28/150）
            if (!pack_sb.empty()) {
                const float pack_x      = has_local_equip_bar ? equip_pack_x : (tx + 442.0f * unit);
                const float pack_size   = has_local_equip_bar ? equip_pack_iw : (std::min(32.0f, 16.0f * icon_scale) * unit);
                const float pack_icon_y = y + 94.0f * unit + std::max(0.0f, (38.0f * unit - pack_size) * 0.5f);
                const auto resolved_pack = render::D3D12TexManager::Instance().ResolveUnifiedHudIcon(
                    render::HudIconLookupCategory::Backpack,
                    m.backpack.item_hash,
                    m.backpack.icon_hash,
                    static_cast<std::uint32_t>(m.backpack.kind));
                if (!DrawStResolvedIcon(draw_list, vh, resolved_pack, tex,
                                        pack_x, pack_icon_y, pack_size, pack_size, ink, fg_alpha)) {
                    DrawStNativeSupplyIcon(draw_list, vh, textures::HudColorIconId::Backpack, tex,
                                           pack_x, pack_icon_y, pack_size, pack_size, ink, fg_alpha);
                }
                const float pack_gap    = has_local_equip_bar ? equip_top_icon_gap : std::max(4.0f, 6.0f * unit);
                const float pack_text_x = pack_x + pack_size + pack_gap;
                const float pack_room   = std::max(1.0f, has_local_equip_bar ? equip_pack_room : (78.0f * unit - pack_size - pack_gap));
                if (IsWarpPack(m.backpack)) {
                    DrawStWarpPackCells(draw_list, vh, m.backpack, pack_text_x,
                                        y + 94.0f * unit + (38.0f * unit - 8.0f * unit) * 0.5f,
                                        pack_room, 8.0f * unit, 2.0f * unit * (has_local_equip_bar ? equip_top_fit : 1.0f),
                                        ink, fg_alpha);
                } else {
                    const float pack_text_y = y + 94.0f * unit + std::max(0.0f, (38.0f * unit - equip_pack_size) * 0.5f);
                    DrawStText(draw_list, vh, pack_sb.c_str(), pack_text_x, pack_text_y,
                               equip_pack_size, pack_room, ink, fg_alpha, false);
                }
            }

            // 绘制底排第 1 栏 (原生 0° 水平治疗针 3:1 宽框垂直居中 + 告警着色同步) 与第 2 栏 (专属投掷物高清真图 + 告警着色同步)
            const float stim_y = y + resource_y + (footer[0].size - footer[0].ih) * 0.5f;
            DrawStNativeSupplyIcon(draw_list, vh, textures::HudColorIconId::Stim, tex,
                                   footer[0].x, stim_y, footer[0].iw, footer[0].ih,
                                   stim_col, fg_alpha * stim_op);
            DrawStText(draw_list, vh, stim_sb.c_str(), footer[0].number_x, y + resource_y,
                       footer[0].size, footer[0].room, stim_col, fg_alpha * stim_op, false);

            const auto resolved_throw = render::D3D12TexManager::Instance().ResolveUnifiedHudIcon(
                render::HudIconLookupCategory::Throwable,
                drow.throwable_hash,
                drow.throwable_icon_hash);
            if (!DrawStResolvedIcon(draw_list, vh, resolved_throw, tex,
                                    footer[1].x, y + resource_y - 3.0f * unit, footer[1].iw, footer[1].ih,
                                    gren_col, fg_alpha * gren_op)) {
                DrawStNativeSupplyIcon(draw_list, vh, textures::HudColorIconId::Grenade, tex,
                                       footer[1].x, y + resource_y - 3.0f * unit, footer[1].iw, footer[1].ih,
                                       gren_col, fg_alpha * gren_op);
            }
            DrawStText(draw_list, vh, gren_sb.c_str(), footer[1].number_x, y + resource_y,
                       footer[1].size, footer[1].room, gren_col, fg_alpha * gren_op, false);
        } else if (m.is_local && is_dead_status) {
            // 本地潜兵倒地等待增援
            DrawStText(
                draw_list, vh,
                is_en ? "Awaiting Reinforcements" : "倒地 / 等待增援",
                tx, y + resource_y, resourcesize, available, ink, fg_alpha, false);
        } else {
            // ----------------------------------------------------------------
            // C.9 存活队友底排补给提醒（弹药/3:1原生针剂/专属手雷三栏 + 红橙低补给警示）与详细背包读取
            // ----------------------------------------------------------------
            static constexpr RgbColor kAlertRed   {255u,  78u,  78u};
            static constexpr RgbColor kAlertOrange{255u, 168u,  52u};
            auto pick_alert_rgb = [&](std::int8_t warn_level) noexcept -> RgbColor {
                if (warn_level >= 2) return kAlertRed;
                if (warn_level == 1) return kAlertOrange;
                return ink;
            };

            const bool has_team_pack = !pack_sb.empty();
            if (has_team_pack) {
                const float    pack_x    = tx + 356.0f * unit;
                const float    pack_y    = y + resource_y;
                const float    pack_size = std::min(36.0f, 18.0f * icon_scale) * unit;
                const RgbColor pack_col  = pick_alert_rgb(team_pack_warn);
                const auto resolved_pack = render::D3D12TexManager::Instance().ResolveUnifiedHudIcon(
                    render::HudIconLookupCategory::Backpack,
                    m.backpack.item_hash,
                    m.backpack.icon_hash,
                    static_cast<std::uint32_t>(m.backpack.kind));
                if (!DrawStResolvedIcon(draw_list, vh, resolved_pack, tex,
                                        pack_x, pack_y - 3.0f * unit, pack_size, pack_size, pack_col, fg_alpha)) {
                    DrawStNativeSupplyIcon(draw_list, vh, textures::HudColorIconId::Backpack, tex,
                                           pack_x, pack_y - 3.0f * unit, pack_size, pack_size, pack_col, fg_alpha);
                }
                const float pack_gap    = std::max(4.0f, 5.0f * unit);
                const float pack_text_x = pack_x + pack_size + pack_gap;
                const float pack_room   = std::max(unit, 145.0f * unit - pack_size - pack_gap);
                DrawStText(draw_list, vh, pack_sb.c_str(), pack_text_x, pack_y,
                           resourcesize, pack_room, pack_col, fg_alpha, false);
            }

            if (squad_cfg.low_supply_alert) {
                const float col_step = has_team_pack ? (116.0f * unit) : (156.0f * unit);
                const float tm_gap   = std::max(4.0f, 6.0f * unit);
                const float tw_limit = std::max(unit, col_step - icon_size - tm_gap - 8.0f * unit);

                // 第 1 列: 队友弹药状态（不足=警示橙，严重不足/耗尽=警示红）
                std::int8_t ammo_warn = drow.override_ammo_warn;
                if (ammo_warn < 0) {
                    if (m.primary.valid && !m.primary.is_heat_weapon && m.primary.max_mags > 0) {
                        if (m.primary.spare_mags <= 0 && m.primary.rounds_in_mag <= 0) ammo_warn = 2;
                        else if (static_cast<std::int64_t>(m.primary.spare_mags) * 4LL <= static_cast<std::int64_t>(m.primary.max_mags)) ammo_warn = 1;
                        else ammo_warn = 0;
                    } else {
                        ammo_warn = 0;
                    }
                }
                const bool     ammo_severe = (ammo_warn >= 2);
                const float    ammo_sz     = ammo_severe ? SmoothScaleSize(21.5f * unit, 28.0f * unit, text_scale) : resourcesize;
                const RgbColor ammo_col    = pick_alert_rgb(ammo_warn);
                DrawStNativeSupplyIcon(draw_list, vh, textures::HudColorIconId::Ammo, tex,
                                       tx, y + resource_y - 3.0f * unit, icon_size, icon_size, ammo_col, fg_alpha);
                {
                    char t_ammo[36];
                    StackTextBuilder tasb(t_ammo, sizeof(t_ammo));
                    tasb.AppendCStr(is_en ? "Ammo " : "弹药 ");
                    if (ammo_warn == 2) tasb.AppendCStr(is_en ? "Very low" : "严重不足");
                    else if (ammo_warn == 1) tasb.AppendCStr(is_en ? "Low" : "不足");
                    else tasb.AppendCStr(is_en ? "OK" : "正常");
                    DrawStText(draw_list, vh, tasb.c_str(), tx + icon_size + tm_gap, y + resource_y,
                               ammo_sz, tw_limit, ammo_col, fg_alpha, false);
                }

                // 第 2 列: 队友治疗针（独立 3:1 横框 + 垂直居中，保持 col3_x、告警色与 '*' 缓存标记不变）
                const float col2_x = tx + col_step;
                bool stim_cached = ReadMemberSupplyCached(m);
                std::int8_t  stim_warn = 0;
                std::int32_t stim_disp_val = -1;
                bool         stim_use_override = false;

                if (m.stims >= 0 && m.stims_max > 0 && drow.override_stim_warn < 0) {
                    anim.last_stims      = m.stims;
                    anim.stim_gain_timer = 1.0f; // 刷新队友针剂 1.0s 保活缓存窗口
                    stim_disp_val = m.stims;
                    stim_warn = (m.stims <= 0) ? 2 : ((static_cast<std::int64_t>(m.stims) * 4LL <= static_cast<std::int64_t>(m.stims_max) || m.stims <= 1) ? 1 : 0);
                } else if (drow.override_stim_warn < 0 && anim.last_stims >= 0 && anim.stim_gain_timer > 0.0f) {
                    stim_disp_val = anim.last_stims;
                    stim_cached   = true;
                    stim_warn = (anim.last_stims <= 0) ? 2 : ((m.stims_max > 0 && static_cast<std::int64_t>(anim.last_stims) * 4LL <= static_cast<std::int64_t>(m.stims_max)) ? 1 : 0);
                } else if (drow.override_stim_warn >= 0) {
                    anim.last_stims   = -1;
                    stim_warn         = drow.override_stim_warn;
                    stim_use_override = true;
                } else {
                    anim.last_stims = -1;
                    stim_warn = 0; // 未知 (-1) 绝不误报红/橙警报
                }

                const RgbColor stim_col       = pick_alert_rgb(stim_warn);
                const float    t_stim_w       = std::min(has_team_pack ? 44.0f : 52.0f, 22.0f * icon_scale) * unit;
                const float    t_stim_h       = t_stim_w / 3.0f;
                const float    t_stim_y       = y + resource_y + (resourcesize - t_stim_h) * 0.5f;
                const float    t_stim_gap     = std::max(4.0f, 5.0f * unit);
                const float    t_stim_tw_lim  = std::max(unit, col_step - t_stim_w - t_stim_gap - 8.0f * unit);
                DrawStNativeSupplyIcon(draw_list, vh, textures::HudColorIconId::Stim, tex,
                                       col2_x, t_stim_y, t_stim_w, t_stim_h, stim_col, fg_alpha);
                {
                    char t_stim[40];
                    StackTextBuilder tssb(t_stim, sizeof(t_stim));
                    tssb.AppendCStr(is_en ? "Stims " : "针剂 ");
                    if (stim_disp_val >= 0) {
                        tssb.AppendInt(stim_disp_val);
                    } else if (stim_use_override) {
                        if (stim_warn == 2)      tssb.AppendCStr(is_en ? "Empty" : "耗尽");
                        else if (stim_warn == 1) tssb.AppendCStr(is_en ? "Low" : "不足");
                        else                     tssb.AppendCStr(is_en ? "OK" : "正常");
                    } else {
                        tssb.AppendCStr("--");
                    }
                    if (stim_cached) {
                        tssb.AppendCStr(" *");
                    }
                    DrawStText(draw_list, vh, tssb.c_str(), col2_x + t_stim_w + t_stim_gap, y + resource_y,
                               resourcesize, t_stim_tw_lim, stim_col, fg_alpha, false);
                }

                // 第 3 列: 队友手雷状态项（统一原生投掷物高清解析，未知 -1 显示 "--"，不足/耗尽醒目警示橙/红）
                const float col3_x = tx + col_step * 2.0f;
                bool gren_cached = ReadMemberSupplyCached(m);
                std::int8_t  gren_warn = 0;
                std::int32_t gren_disp_val = -1;
                bool         gren_use_override = false;

                if (m.grenades >= 0 && drow.override_gren_warn < 0) {
                    anim.last_grenades      = m.grenades;
                    anim.grenade_gain_timer = 1.0f;
                    gren_disp_val = m.grenades;
                    gren_warn = (m.grenades <= 0)
                                    ? 2
                                    : (((m.grenades_max > 0 && static_cast<std::int64_t>(m.grenades) * 4LL <= static_cast<std::int64_t>(m.grenades_max)) || m.grenades <= 1) ? 1 : 0);
                } else if (drow.override_gren_warn < 0 && anim.last_grenades >= 0 && anim.grenade_gain_timer > 0.0f) {
                    gren_disp_val = anim.last_grenades;
                    gren_cached   = true;
                    gren_warn = (anim.last_grenades <= 0)
                                    ? 2
                                    : (((m.grenades_max > 0 && static_cast<std::int64_t>(anim.last_grenades) * 4LL <= static_cast<std::int64_t>(m.grenades_max)) || anim.last_grenades <= 1) ? 1 : 0);
                } else if (drow.override_gren_warn >= 0) {
                    anim.last_grenades = -1;
                    gren_warn          = drow.override_gren_warn;
                    gren_use_override  = true;
                } else {
                    anim.last_grenades = -1;
                    gren_warn = 0; // 未知 (-1) 显示 "--" 且不误报红/橙警报
                }

                const RgbColor gren_col = pick_alert_rgb(gren_warn);
                const auto resolved_t_throw = render::D3D12TexManager::Instance().ResolveUnifiedHudIcon(
                    render::HudIconLookupCategory::Throwable,
                    drow.throwable_hash,
                    drow.throwable_icon_hash);
                if (!DrawStResolvedIcon(draw_list, vh, resolved_t_throw, tex,
                                        col3_x, y + resource_y - 3.0f * unit, icon_size, icon_size, gren_col, fg_alpha)) {
                    DrawStNativeSupplyIcon(draw_list, vh, textures::HudColorIconId::Grenade, tex,
                                           col3_x, y + resource_y - 3.0f * unit, icon_size, icon_size, gren_col, fg_alpha);
                }
                {
                    char t_gren[40];
                    StackTextBuilder tgsb(t_gren, sizeof(t_gren));
                    tgsb.AppendCStr(is_en ? "Nades " : "手雷 ");
                    if (gren_disp_val >= 0) {
                        tgsb.AppendInt(gren_disp_val);
                    } else if (gren_use_override) {
                        if (gren_warn == 2)      tgsb.AppendCStr(is_en ? "Empty" : "耗尽");
                        else if (gren_warn == 1) tgsb.AppendCStr(is_en ? "Low" : "不足");
                        else                     tgsb.AppendCStr(is_en ? "OK" : "正常");
                    } else {
                        tgsb.AppendCStr("--");
                    }
                    if (gren_cached && m.grenades >= 0) {
                        tgsb.AppendCStr(" *");
                    }
                    DrawStText(draw_list, vh, tgsb.c_str(), col3_x + icon_size + tm_gap, y + resource_y,
                               resourcesize, tw_limit, gren_col, fg_alpha, false);
                }
            }
        }
        record_core_card_feedback();
    }
    // 严格要求全部预期在场队友卡均处于当前生效裁剪框内可见，才置 teammate_cards_drawn = true
    if (!preview && expected_teammate_cards > 0 && visible_teammate_cards == expected_teammate_cards) {
        last_draw_feedback_.teammate_cards_drawn = true;
    }
    }

    // ========================================================================
    // E. 单一真相 QScan 屏幕敌人标签渲染（仅消费 TacticalActionsManager 产出的 snapshot.qscan_targets[]）
    //    - 彻底删除第二套本地 threats[] 状态机与二次 +0.9m 偏移；
    //    - 实战目标 (!qt.is_demo) 严格每帧用最新 snapshot.view_proj 实时投影，禁用过期 screen_x/y 像素回退；
    //    - 非静态环境下样本超过 500ms 过期一律跳过；
    //    - 不再硬依赖 settings.squad.enabled，单开 QScan 局内同样正常绘制！
    // ========================================================================
    if (!has_qscan_work || qscan_cfg == nullptr || !qscan_cfg->enabled) {
        return;
    }

    const std::int32_t upstream_qscan_n = SafeClampInt(snapshot.qscan_count, 0, static_cast<std::int32_t>(kMaxQScanTargets));
    if (upstream_qscan_n <= 0) {
        return;
    }

    // 检查本地潜兵是否存活：若快照已填充本地潜兵且其已阵亡，屏蔽实战 QScan（测试演示项跳过此门控）
    bool local_present = false;
    bool local_alive   = false;
    for (const auto& m : snapshot.squad) {
        if (m.valid && m.is_local) {
            local_present = true;
            if (m.is_alive && SafeFinite(m.hp, 0.0f) > 0.0f) {
                local_alive = true;
            }
            break;
        }
    }
    const bool allow_live_qscan = !preview && !menu_open &&
                                  snapshot.phase == GamePhase::InMission &&
                                  snapshot.view_proj_valid &&
                                  (!local_present || local_alive);

    // 样本新鲜度校验（仅在逻辑线程写入了真实单调时间戳 sample_time_ms > 0 时校验 >500ms 过期）
    const std::uint64_t now_ms = static_cast<std::uint64_t>(::GetTickCount64());
    const bool sample_stale = (snapshot.sample_time_ms > 0u) &&
                              (now_ms > snapshot.sample_time_ms) &&
                              ((now_ms - snapshot.sample_time_ms) > 500ULL);

    const float        scan_range  = SafeClamp(qscan_cfg->range_m, 50.0f, 100.0f);
    const std::int32_t max_targets = SafeClampInt(qscan_cfg->max_targets, 5, static_cast<std::int32_t>(kMaxQScanTrackedTargets));
    const bool         heavy_only  = qscan_cfg->heavy_only;

    const float fwd_len2 = snapshot.camera_fwd[0] * snapshot.camera_fwd[0] +
                           snapshot.camera_fwd[1] * snapshot.camera_fwd[1] +
                           snapshot.camera_fwd[2] * snapshot.camera_fwd[2];
    const bool  has_cam_fwd = IsFiniteFloat(fwd_len2) && (fwd_len2 > 0.25f) &&
                              IsFiniteFloat(snapshot.camera_pos[0]) &&
                              IsFiniteFloat(snapshot.camera_pos[1]) &&
                              IsFiniteFloat(snapshot.camera_pos[2]);
    const float inv_fwd_len = has_cam_fwd ? (1.0f / std::sqrt(fwd_len2)) : 0.0f;
    const float cam_fwd_x   = has_cam_fwd ? (snapshot.camera_fwd[0] * inv_fwd_len) : 0.0f;
    const float cam_fwd_y   = has_cam_fwd ? (snapshot.camera_fwd[1] * inv_fwd_len) : 0.0f;
    const float cam_fwd_z   = has_cam_fwd ? (snapshot.camera_fwd[2] * inv_fwd_len) : 0.0f;

    // QScan 顶层全视口裁剪强制 intersect_with_current=false，彻底免疫同进程外置插件残留局部 ClipRect
    ScopedClipRect qscan_clip(draw_list, 0.0f, 0.0f, vw, vh, false);
    const EffectiveClipBox qscan_clip_box = ResolveEffectiveClipBox(draw_list, vw, vh);
    std::int32_t drawn = 0;
    for (std::int32_t qi = 0; qi < upstream_qscan_n && drawn < max_targets; ++qi) {
        const QScanTargetItem& qt = snapshot.qscan_targets[qi];
        if (!qt.valid) {
            continue;
        }
        const bool  is_demo_item = qt.is_demo;
        const auto* dict_hit     = LookupQScanDict(qt.type_hash);
        const bool  is_heavy     = qt.is_heavy || (dict_hit != nullptr && dict_hit->is_heavy) ||
                                   IsKnownQScanHeavyNameZh(qt.name_zh);
        if (heavy_only && !is_heavy) {
            continue;
        }
        if (!IsFiniteFloat(qt.hp) || qt.hp <= 0.0f) {
            continue;
        }

        float sx      = 0.0f;
        float sy      = 0.0f;
        bool  proj_ok = false;
        if (is_demo_item) {
            // 仅明确标记 is_demo == true 的自检演示项允许使用预设归一化屏幕坐标，并带 [演示]/[DEMO] 徽标
            if (!IsQScanDemoNormalizedItem(qt)) {
                continue;
            }
            sx      = qt.screen_x * vw;
            sy      = qt.screen_y * vh;
            proj_ok = true;
        } else {
            // 实战目标：矩阵无效、非局内、本地已阵亡、样本过期(>500ms)、超距或投影失败一律跳过，绝不回退 screen_x/y！
            if (!allow_live_qscan || sample_stale) {
                continue;
            }
            if (IsFiniteFloat(qt.distance_m) && qt.distance_m > scan_range + 0.5f) {
                continue;
            }
            const float z_off = (IsFiniteFloat(qt.head_offset_z) && qt.head_offset_z >= 0.0f && qt.head_offset_z <= 6.0f)
                                    ? qt.head_offset_z
                                    : 0.9f;
            if (has_cam_fwd) {
                const float dx  = qt.world_pos[0] - snapshot.camera_pos[0];
                const float dy  = qt.world_pos[1] - snapshot.camera_pos[1];
                const float dz  = (qt.world_pos[2] + z_off) - snapshot.camera_pos[2];
                const float dot = dx * cam_fwd_x + dy * cam_fwd_y + dz * cam_fwd_z;
                if (!IsFiniteFloat(dot) || dot <= 0.5f) {
                    continue;
                }
            }
            proj_ok = ProjectWorldPointPlusZ(snapshot.view_proj, qt.world_pos, z_off, vw, vh, sx, sy);
        }
        if (!proj_ok) {
            continue;
        }

        const char* disp_enemy = (is_en && qt.name_en[0] != '\0')
                                     ? qt.name_en
                                     : ((!is_en && qt.name_zh[0] != '\0')
                                            ? qt.name_zh
                                            : ResolveQScanEnemyDisplayName(qt.type_hash, qt.name_zh, is_en));
        const int qscan_vtx_before = draw_list->VtxBuffer.Size;
        DrawSingleQScanMarker(
            draw_list, vw, vh, sx, sy,
            disp_enemy, qt.hp, qt.hp_max, is_heavy,
            qscan_cfg->display_mode, qscan_cfg->heavy_detail,
            is_demo_item, is_en);
        if (HasSubmittedGeometryInClipBox(draw_list, qscan_vtx_before, draw_list->VtxBuffer.Size, qscan_clip_box)) {
            last_draw_feedback_.qscan_drawn = true;
            ++drawn;
        }
    }
}

} // namespace icefeather::ui
