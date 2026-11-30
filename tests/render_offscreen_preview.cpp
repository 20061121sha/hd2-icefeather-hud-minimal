// ============================================================================
// 冰羽绫纱整合包 无背景极简透明版 (C++20 原生极速版 - Build b26568081)
// 文件: tests/render_offscreen_preview.cpp
// 职责:
//   极简透明版多场景多分辨率离屏光栅化核验台 —— 加载单一无损 native_icons1024 (RCDATA 201) +
//   equipment1024 与微软雅黑简体中文矢量字库，同步生成与 D3D12 一致的 Alpha 加权多级 Mipmap
//   (1024 -> 512 -> 256)，在全屏亮雪白/深暗高对比棋盘混排战斗底板上渲染并导出完整视觉验收矩阵
//   至 build/preview_atlases/，同时内置 C++ 像素级硬断言核验 0% 真全透明 / 50% 半透纯黑 / 100% 纯黑：
//     1. minimal_4p_bg0_contrast_1080p.png (+ minimal_crop_bg0_squad.png / minimal_crop_bg0_kill.png)
//     2. minimal_4p_bg50_1080p.png (+ minimal_crop_bg50_squad.png / minimal_crop_bg50_kill.png)
//     3. minimal_4p_bg100_1080p.png (+ minimal_crop_bg100_squad.png / minimal_crop_bg100_kill.png)
//     4. minimal_4p_bg0_text200_1080p.png (+ minimal_crop_bg0_text200_squad.png)
//     5. minimal_1p_bg0_1080p.png (+ minimal_crop_1p_bg0_squad.png / minimal_crop_1p_bg0_kill.png)
//     6. minimal_4p_notice_mvp_bg0_1080p.png + minimal_4p_notice_mvp_bg50_1080p.png
//     7. minimal_4p_tab_minimap_bg0_1080p.png (+ minimal_crop_tab_minimap.png)
//     8. minimal_4p_bg0_1280x800.png
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "third_party/imgui/imgui.h"
#include "third_party/imgui/imgui_internal.h"

#include "config/settings.hpp"
#include "core/shared_types.hpp"
#include "render/d3d12_tex_manager.hpp"
#include "render/embedded_hud_textures.hpp"
#include "render/hud_draw_helpers.hpp"
#include "render/lossless_atlas_rc.hpp"
#include "ui/kill_and_markers_hud.hpp"
#include "ui/squad_hud.hpp"

namespace {

namespace fs = std::filesystem;

struct CpuTexture2D {
    std::uint32_t              w{0};
    std::uint32_t              h{0};
    std::vector<std::uint8_t>  rgba{}; // 4 * w * h
};

std::vector<CpuTexture2D> g_cpu_textures;

ImTextureID __cdecl MockCreateTextureRgba(
    const void* rgba_pixels,
    std::uint32_t width,
    std::uint32_t height,
    void* /*user_ctx*/) {
    if (!rgba_pixels || width == 0 || height == 0) return ImTextureID{0};
    CpuTexture2D tex{};
    tex.w = width;
    tex.h = height;
    tex.rgba.resize(static_cast<std::size_t>(width) * height * 4u);
    std::memcpy(tex.rgba.data(), rgba_pixels, tex.rgba.size());
    g_cpu_textures.push_back(std::move(tex));
    return static_cast<ImTextureID>(g_cpu_textures.size()); // 1-based ID
}

std::vector<std::uint8_t> DownsampleRgba2x2Lanczos(
    const std::vector<std::uint8_t>& src,
    std::uint32_t src_w,
    std::uint32_t src_h,
    int radius_a,
    std::uint32_t& out_w,
    std::uint32_t& out_h) {
    out_w = std::max(1u, src_w >> 1u);
    out_h = std::max(1u, src_h >> 1u);
    std::vector<std::uint8_t> dst(static_cast<std::size_t>(out_w) * out_h * 4u, 0u);
    const bool use_lanczos3 = (radius_a >= 3);
    if (!icefeather::render::D3D12TexManager::DownsampleRgba2xLinearLanczos(
            src.data(), src_w, src_h, dst.data(), out_w * 4u, use_lanczos3)) {
        std::fprintf(stderr, "[错误] DownsampleRgba2xLinearLanczos 失败 (%ux%u)\n", src_w, src_h);
    }
    return dst;
}

bool LoadDeflateFileToRgba(
    const char* path,
    std::size_t raw_bytes,
    std::uint32_t expected_crc32,
    std::vector<std::uint8_t>& out) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) return false;
    const auto sz = static_cast<std::size_t>(ifs.tellg());
    ifs.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> comp(sz);
    if (!ifs.read(reinterpret_cast<char*>(comp.data()), static_cast<std::streamsize>(sz))) return false;
    out.assign(raw_bytes, 0u);
    std::size_t written = 0u;
    if (!icefeather::textures::detail::RawInflateBuffer(comp.data(), comp.size(), out.data(), raw_bytes, &written) ||
        written != raw_bytes) {
        return false;
    }
    const std::uint32_t actual_crc = icefeather::textures::detail::ComputeCrc32(out.data(), written);
    if (actual_crc != expected_crc32) {
        std::fprintf(stderr, "[错误] 图集 %s CRC32 不匹配: 实际=0x%08X, 期望=0x%08X\n",
                     path, actual_crc, expected_crc32);
        return false;
    }
    return true;
}

inline void SampleBilinearRgba(
    const CpuTexture2D& tex,
    float u,
    float v,
    float& out_r,
    float& out_g,
    float& out_b,
    float& out_a) noexcept {
    if (tex.w == 0 || tex.h == 0 || tex.rgba.empty()) {
        out_r = out_g = out_b = out_a = 255.0f;
        return;
    }
    u = std::clamp(u, 0.0f, 1.0f);
    v = std::clamp(v, 0.0f, 1.0f);
    const float fx = u * static_cast<float>(tex.w) - 0.5f;
    const float fy = v * static_cast<float>(tex.h) - 0.5f;
    const int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, static_cast<int>(tex.w) - 1);
    const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, static_cast<int>(tex.h) - 1);
    const int x1 = std::clamp(x0 + 1, 0, static_cast<int>(tex.w) - 1);
    const int y1 = std::clamp(y0 + 1, 0, static_cast<int>(tex.h) - 1);
    const float tx = std::clamp(fx - std::floor(fx), 0.0f, 1.0f);
    const float ty = std::clamp(fy - std::floor(fy), 0.0f, 1.0f);

    auto fetch = [&](int x, int y) noexcept -> const std::uint8_t* {
        return &tex.rgba[(static_cast<std::size_t>(y) * tex.w + static_cast<std::size_t>(x)) * 4u];
    };
    const std::uint8_t* p00 = fetch(x0, y0);
    const std::uint8_t* p10 = fetch(x1, y0);
    const std::uint8_t* p01 = fetch(x0, y1);
    const std::uint8_t* p11 = fetch(x1, y1);

    const float w00 = (1.0f - tx) * (1.0f - ty);
    const float w10 = tx * (1.0f - ty);
    const float w01 = (1.0f - tx) * ty;
    const float w11 = tx * ty;

    out_a = p00[3] * w00 + p10[3] * w10 + p01[3] * w01 + p11[3] * w11;
    const float a00 = p00[3] * w00;
    const float a10 = p10[3] * w10;
    const float a01 = p01[3] * w01;
    const float a11 = p11[3] * w11;
    const float asum = a00 + a10 + a01 + a11;
    if (asum > 1e-3f) {
        const float inv = 1.0f / asum;
        out_r = (p00[0] * a00 + p10[0] * a10 + p01[0] * a01 + p11[0] * a11) * inv;
        out_g = (p00[1] * a00 + p10[1] * a10 + p01[1] * a01 + p11[1] * a11) * inv;
        out_b = (p00[2] * a00 + p10[2] * a10 + p01[2] * a01 + p11[2] * a11) * inv;
    } else {
        out_r = p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11;
        out_g = p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11;
        out_b = p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11;
    }
}

struct BoundsBox {
    int  x0{1000000};
    int  y0{1000000};
    int  x1{-1};
    int  y1{-1};
    bool valid{false};

    void Include(int px, int py) noexcept {
        if (!valid) {
            x0 = x1 = px;
            y0 = y1 = py;
            valid = true;
        } else {
            x0 = std::min(x0, px);
            y0 = std::min(y0, py);
            x1 = std::max(x1, px);
            y1 = std::max(y1, py);
        }
    }
};

struct RasterizeTelemetry {
    std::size_t total_cmds{0u};
    std::size_t total_tris{0u};
    std::size_t nan_vertices{0u};
    std::size_t mip0_cmds{0u};
    std::size_t mip1_cmds{0u};
    std::size_t mip2_cmds{0u};
    std::size_t cmd_index_errors{0u};
    BoundsBox   kill_bounds{};
    BoundsBox   squad_bounds{};
};

struct AtlasMipIdSet {
    ImTextureID native_m0{0}, native_m1{0}, native_m2{0};
    ImTextureID equip_m0{0}, equip_m1{0};
};

[[nodiscard]] std::size_t ValidateDrawListCmdIndices(const ImDrawList* dl, bool allow_vtx_offset) noexcept {
    if (!dl) return 1u;
    std::size_t errs = 0u;
    const std::size_t vtx_sz = static_cast<std::size_t>(std::max(0, dl->VtxBuffer.Size));
    const std::size_t idx_sz = static_cast<std::size_t>(std::max(0, dl->IdxBuffer.Size));
    if (!allow_vtx_offset && sizeof(ImDrawIdx) == 2 && vtx_sz > 65536u) {
        ++errs;
    }
    for (int ci = 0; ci < dl->CmdBuffer.Size; ++ci) {
        const ImDrawCmd& pcmd = dl->CmdBuffer[ci];
        if (pcmd.UserCallback || pcmd.ElemCount == 0u) continue;
        if ((pcmd.ElemCount % 3u) != 0u) {
            ++errs;
            continue;
        }
        if (!allow_vtx_offset && pcmd.VtxOffset != 0u) {
            ++errs;
        }
        const std::size_t idx_off = static_cast<std::size_t>(pcmd.IdxOffset);
        const std::size_t elem_n  = static_cast<std::size_t>(pcmd.ElemCount);
        if (idx_off > idx_sz || elem_n > (idx_sz - idx_off)) {
            ++errs;
            continue;
        }
        for (std::size_t k = 0u; k < elem_n; ++k) {
            const std::size_t raw_idx = static_cast<std::size_t>(dl->IdxBuffer.Data[idx_off + k]);
            const std::size_t v_idx   = raw_idx + static_cast<std::size_t>(pcmd.VtxOffset);
            if (v_idx >= vtx_sz || (!allow_vtx_offset && sizeof(ImDrawIdx) == 2 && v_idx > 65535u)) {
                ++errs;
                break;
            }
        }
    }
    return errs;
}

void RasterizeDrawList(
    const ImDrawList* dl,
    int fb_w,
    int fb_h,
    std::vector<std::uint8_t>& fb_rgba,
    const AtlasMipIdSet& mips,
    RasterizeTelemetry& tel,
    bool allow_vtx_offset = true,
    std::size_t squad_idx_end = 0u) {
    const ImDrawVert* vtx_buf = dl->VtxBuffer.Data;
    const ImDrawIdx*  idx_buf = dl->IdxBuffer.Data;
    const std::size_t vtx_sz  = static_cast<std::size_t>(std::max(0, dl->VtxBuffer.Size));
    const std::size_t idx_sz  = static_cast<std::size_t>(std::max(0, dl->IdxBuffer.Size));
    tel.cmd_index_errors += ValidateDrawListCmdIndices(dl, allow_vtx_offset);

    for (int i = 0; i < dl->VtxBuffer.Size; ++i) {
        const ImDrawVert& v = vtx_buf[i];
        if (!std::isfinite(v.pos.x) || !std::isfinite(v.pos.y) ||
            !std::isfinite(v.uv.x) || !std::isfinite(v.uv.y)) {
            ++tel.nan_vertices;
        }
    }

    for (int cmd_i = 0; cmd_i < dl->CmdBuffer.Size; ++cmd_i) {
        const ImDrawCmd& pcmd = dl->CmdBuffer[cmd_i];
        if (pcmd.UserCallback || pcmd.ElemCount == 0u) continue;
        ++tel.total_cmds;
        const std::size_t idx_off = static_cast<std::size_t>(pcmd.IdxOffset);
        const std::size_t elem_n  = static_cast<std::size_t>(pcmd.ElemCount);
        if ((pcmd.ElemCount % 3u) != 0u || idx_off > idx_sz || elem_n > (idx_sz - idx_off)) {
            continue;
        }

        const ImTextureID tid = pcmd.GetTexID();
        if (tid == mips.native_m0 || tid == mips.equip_m0) ++tel.mip0_cmds;
        if (tid == mips.native_m1 || tid == mips.equip_m1) ++tel.mip1_cmds;
        if (tid == mips.native_m2)                         ++tel.mip2_cmds;

        const auto tex_idx = static_cast<std::size_t>(tid);
        if (tex_idx == 0 || tex_idx > g_cpu_textures.size()) continue;
        const CpuTexture2D& tex = g_cpu_textures[tex_idx - 1u];

        const int clip_x0 = std::max(0, static_cast<int>(std::floor(pcmd.ClipRect.x)));
        const int clip_y0 = std::max(0, static_cast<int>(std::floor(pcmd.ClipRect.y)));
        const int clip_x1 = std::min(fb_w, static_cast<int>(std::ceil(pcmd.ClipRect.z)));
        const int clip_y1 = std::min(fb_h, static_cast<int>(std::ceil(pcmd.ClipRect.w)));
        if (clip_x0 >= clip_x1 || clip_y0 >= clip_y1) continue;

        for (unsigned int elem = 0; elem + 2 < pcmd.ElemCount; elem += 3) {
            const std::size_t vi0 = static_cast<std::size_t>(idx_buf[idx_off + elem + 0]) + static_cast<std::size_t>(pcmd.VtxOffset);
            const std::size_t vi1 = static_cast<std::size_t>(idx_buf[idx_off + elem + 1]) + static_cast<std::size_t>(pcmd.VtxOffset);
            const std::size_t vi2 = static_cast<std::size_t>(idx_buf[idx_off + elem + 2]) + static_cast<std::size_t>(pcmd.VtxOffset);
            if (vi0 >= vtx_sz || vi1 >= vtx_sz || vi2 >= vtx_sz) {
                continue;
            }
            ++tel.total_tris;
            const ImDrawVert& v0 = vtx_buf[vi0];
            const ImDrawVert& v1 = vtx_buf[vi1];
            const ImDrawVert& v2 = vtx_buf[vi2];

            const float min_fx = std::min({v0.pos.x, v1.pos.x, v2.pos.x});
            const float max_fx = std::max({v0.pos.x, v1.pos.x, v2.pos.x});
            const float min_fy = std::min({v0.pos.y, v1.pos.y, v2.pos.y});
            const float max_fy = std::max({v0.pos.y, v1.pos.y, v2.pos.y});

            const int x0 = std::max(clip_x0, static_cast<int>(std::floor(min_fx)));
            const int y0 = std::max(clip_y0, static_cast<int>(std::floor(min_fy)));
            const int x1 = std::min(clip_x1 - 1, static_cast<int>(std::ceil(max_fx)));
            const int y1 = std::min(clip_y1 - 1, static_cast<int>(std::ceil(max_fy)));
            if (x0 > x1 || y0 > y1) continue;

            // 按 squad_idx_end 精确切分小队面板与击杀面板包络框，彻底避免 crop_kill 底边混入 P4 小队卡片！
            const int mid_y = (y0 + y1) / 2;
            if (squad_idx_end > 0u) {
                const std::size_t tri_idx = idx_off + elem;
                if (tri_idx >= squad_idx_end) {
                    if (mid_y < (fb_h * 58) / 100 && x0 < (fb_w * 68) / 100) {
                        tel.kill_bounds.Include(x0, y0);
                        tel.kill_bounds.Include(x1, y1);
                    }
                } else {
                    if (mid_y >= (fb_h * 42) / 100 && x0 < (fb_w * 65) / 100) {
                        tel.squad_bounds.Include(x0, y0);
                        tel.squad_bounds.Include(x1, y1);
                    }
                }
            } else {
                if (mid_y < (fb_h * 58) / 100 && x0 < (fb_w * 70) / 100) {
                    tel.kill_bounds.Include(x0, y0);
                    tel.kill_bounds.Include(x1, y1);
                }
                if (mid_y >= (fb_h * 45) / 100 && x0 < (fb_w * 65) / 100) {
                    tel.squad_bounds.Include(x0, y0);
                    tel.squad_bounds.Include(x1, y1);
                }
            }

            // 严格 D3D12 24.8 定点 Top-Left Fill Rule 光栅化：
            // 1) 将顶点坐标量化至 1/256 亚像素整数网格 (24.8 fixed-point)，保证共斜边 E(A,B,P) == -E(B,A,P) 位级精确反对称；
            // 2) 规范化为 Y-down 屏幕坐标系下的顺时针绕序 (area2 > 0)，共享对角边严格仅归属 Top/Left 一侧三角形，
            //    彻底杜绝半透明矩形双三角形共斜边像素双次 Alpha 混合（及零裂缝）。
            auto to_fp8 = [](float val) noexcept -> std::int64_t {
                return static_cast<std::int64_t>(std::llround(static_cast<double>(val) * 256.0));
            };
            const ImDrawVert* pv0 = &v0;
            const ImDrawVert* pv1 = &v1;
            const ImDrawVert* pv2 = &v2;
            std::int64_t x0_fp = to_fp8(pv0->pos.x), y0_fp = to_fp8(pv0->pos.y);
            std::int64_t x1_fp = to_fp8(pv1->pos.x), y1_fp = to_fp8(pv1->pos.y);
            std::int64_t x2_fp = to_fp8(pv2->pos.x), y2_fp = to_fp8(pv2->pos.y);

            std::int64_t area2 = (x1_fp - x0_fp) * (y2_fp - y0_fp) - (y1_fp - y0_fp) * (x2_fp - x0_fp);
            if (area2 == 0) continue;
            if (area2 < 0) {
                std::swap(pv1, pv2);
                std::swap(x1_fp, x2_fp);
                std::swap(y1_fp, y2_fp);
                area2 = -area2;
            }
            const float inv_area = 1.0f / static_cast<float>(area2);

            // Y-down 顺时针绕序 (area2 > 0) 下的三条边及严格 D3D12 Top-Left 归属判定：
            //   Top Edge:  dy == 0 && dx > 0 (水平顶边，内部在下方)
            //   Left Edge: dy < 0            (向上左边，内部在右侧)
            const std::int64_t dx0 = x2_fp - x1_fp, dy0 = y2_fp - y1_fp; // Edge pv1 -> pv2 (对顶点 pv0)
            const std::int64_t dx1 = x0_fp - x2_fp, dy1 = y0_fp - y2_fp; // Edge pv2 -> pv0 (对顶点 pv1)
            const std::int64_t dx2 = x1_fp - x0_fp, dy2 = y1_fp - y0_fp; // Edge pv0 -> pv1 (对顶点 pv2)
            const std::int64_t bias0 = ((dy0 < 0) || (dy0 == 0 && dx0 > 0)) ? 0 : -1;
            const std::int64_t bias1 = ((dy1 < 0) || (dy1 == 0 && dx1 > 0)) ? 0 : -1;
            const std::int64_t bias2 = ((dy2 < 0) || (dy2 == 0 && dx2 > 0)) ? 0 : -1;

            auto unpack_col = [](ImU32 c, float& r, float& g, float& b, float& a) {
                r = static_cast<float>((c >> IM_COL32_R_SHIFT) & 0xFFu);
                g = static_cast<float>((c >> IM_COL32_G_SHIFT) & 0xFFu);
                b = static_cast<float>((c >> IM_COL32_B_SHIFT) & 0xFFu);
                a = static_cast<float>((c >> IM_COL32_A_SHIFT) & 0xFFu);
            };
            float c0r, c0g, c0b, c0a, c1r, c1g, c1b, c1a, c2r, c2g, c2b, c2a;
            unpack_col(pv0->col, c0r, c0g, c0b, c0a);
            unpack_col(pv1->col, c1r, c1g, c1b, c1a);
            unpack_col(pv2->col, c2r, c2g, c2b, c2a);

            for (int py = y0; py <= y1; ++py) {
                const std::int64_t py_fp = (static_cast<std::int64_t>(py) << 8) + 128;
                for (int px = x0; px <= x1; ++px) {
                    const std::int64_t px_fp = (static_cast<std::int64_t>(px) << 8) + 128;
                    const std::int64_t e0 = dx0 * (py_fp - y1_fp) - dy0 * (px_fp - x1_fp);
                    if (e0 + bias0 < 0) continue;
                    const std::int64_t e1 = dx1 * (py_fp - y2_fp) - dy1 * (px_fp - x2_fp);
                    if (e1 + bias1 < 0) continue;
                    const std::int64_t e2 = dx2 * (py_fp - y0_fp) - dy2 * (px_fp - x0_fp);
                    if (e2 + bias2 < 0) continue;

                    const float w0 = static_cast<float>(e0) * inv_area;
                    const float w1 = static_cast<float>(e1) * inv_area;
                    const float w2 = static_cast<float>(e2) * inv_area;

                    const float u = w0 * pv0->uv.x + w1 * pv1->uv.x + w2 * pv2->uv.x;
                    const float v = w0 * pv0->uv.y + w1 * pv1->uv.y + w2 * pv2->uv.y;

                    float tr, tg, tb, ta;
                    SampleBilinearRgba(tex, u, v, tr, tg, tb, ta);

                    const float vr = w0 * c0r + w1 * c1r + w2 * c2r;
                    const float vg = w0 * c0g + w1 * c1g + w2 * c2g;
                    const float vb = w0 * c0b + w1 * c1b + w2 * c2b;
                    const float va = w0 * c0a + w1 * c1a + w2 * c2a;

                    const float src_a = std::clamp((ta * va) * (1.0f / 65025.0f), 0.0f, 1.0f);
                    if (src_a <= 0.002f) continue;

                    const float src_r = (tr * vr) * (1.0f / 255.0f);
                    const float src_g = (tg * vg) * (1.0f / 255.0f);
                    const float src_b = (tb * vb) * (1.0f / 255.0f);

                    std::uint8_t* dst = &fb_rgba[(static_cast<std::size_t>(py) * fb_w + static_cast<std::size_t>(px)) * 4u];
                    const float inv_a = 1.0f - src_a;
                    dst[0] = static_cast<std::uint8_t>(std::clamp(src_r * src_a + dst[0] * inv_a, 0.0f, 255.0f));
                    dst[1] = static_cast<std::uint8_t>(std::clamp(src_g * src_a + dst[1] * inv_a, 0.0f, 255.0f));
                    dst[2] = static_cast<std::uint8_t>(std::clamp(src_b * src_a + dst[2] * inv_a, 0.0f, 255.0f));
                    dst[3] = 255u;
                }
            }
        }
    }
}

// ============================================================================
// 无损 PNG 输出器（优先动态加载系统 gdiplus.dll 产出紧凑 PNG；失败时自动回退纯 C++ 无依赖 PNG）
// ============================================================================
struct GdiplusStartupInputMin {
    std::uint32_t GdiplusVersion{1u};
    void*         DebugEventCallback{nullptr};
    BOOL          SuppressBackgroundThread{FALSE};
    BOOL          SuppressExternalCodecs{FALSE};
};

bool SaveRgbaPngViaGdiplus(const std::wstring& out_path, const std::uint8_t* rgba, int w, int h) {
    HMODULE hGdip = ::LoadLibraryW(L"gdiplus.dll");
    if (!hGdip) return false;

    using FnStartup     = int(__stdcall*)(ULONG_PTR*, const GdiplusStartupInputMin*, void*);
    using FnShutdown    = void(__stdcall*)(ULONG_PTR);
    using FnCreateBmp   = int(__stdcall*)(int, int, int, int, std::uint8_t*, void**);
    using FnSaveFile    = int(__stdcall*)(void*, const wchar_t*, const CLSID*, const void*);
    using FnDisposeImg  = int(__stdcall*)(void*);

    auto fnStartup    = reinterpret_cast<FnStartup>(reinterpret_cast<void*>(::GetProcAddress(hGdip, "GdiplusStartup")));
    auto fnShutdown   = reinterpret_cast<FnShutdown>(reinterpret_cast<void*>(::GetProcAddress(hGdip, "GdiplusShutdown")));
    auto fnCreateBmp  = reinterpret_cast<FnCreateBmp>(reinterpret_cast<void*>(::GetProcAddress(hGdip, "GdipCreateBitmapFromScan0")));
    auto fnSaveFile   = reinterpret_cast<FnSaveFile>(reinterpret_cast<void*>(::GetProcAddress(hGdip, "GdipSaveImageToFile")));
    auto fnDisposeImg = reinterpret_cast<FnDisposeImg>(reinterpret_cast<void*>(::GetProcAddress(hGdip, "GdipDisposeImage")));
    if (!fnStartup || !fnShutdown || !fnCreateBmp || !fnSaveFile || !fnDisposeImg) {
        ::FreeLibrary(hGdip);
        return false;
    }

    ULONG_PTR token = 0u;
    GdiplusStartupInputMin input{};
    if (fnStartup(&token, &input, nullptr) != 0) {
        ::FreeLibrary(hGdip);
        return false;
    }

    // GDI+ PixelFormat32bppARGB (0x26200A) 在小端 x64 内存序为 B, G, R, A
    const std::size_t pixel_count = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    std::vector<std::uint8_t> bgra(pixel_count * 4u);
    for (std::size_t i = 0u; i < pixel_count; ++i) {
        bgra[i * 4u + 0u] = rgba[i * 4u + 2u];
        bgra[i * 4u + 1u] = rgba[i * 4u + 1u];
        bgra[i * 4u + 2u] = rgba[i * 4u + 0u];
        bgra[i * 4u + 3u] = rgba[i * 4u + 3u];
    }

    constexpr int kPixelFormat32bppARGB = 0x26200A;
    // Windows GDI+ 标准 PNG 编码器 CLSID
    constexpr CLSID kClsidPngEncoder = {
        0x557CF406u, 0x1A04u, 0x11D3u, {0x9Au, 0x73u, 0x00u, 0x00u, 0xF8u, 0x1Eu, 0xF3u, 0x2Eu}};

    void* bmp = nullptr;
    bool ok = false;
    if (fnCreateBmp(w, h, w * 4, kPixelFormat32bppARGB, bgra.data(), &bmp) == 0 && bmp != nullptr) {
        ok = (fnSaveFile(bmp, out_path.c_str(), &kClsidPngEncoder, nullptr) == 0);
        fnDisposeImg(bmp);
    }

    fnShutdown(token);
    ::FreeLibrary(hGdip);
    return ok;
}

std::uint32_t PngCrc32(const std::uint8_t* data, std::size_t len) noexcept {
    std::uint32_t c = 0xFFFFFFFFu;
    for (std::size_t i = 0u; i < len; ++i) {
        c ^= data[i];
        for (int b = 0; b < 8; ++b) {
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1u)) : (c >> 1u);
        }
    }
    return c ^ 0xFFFFFFFFu;
}

void AppendBe32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 24u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 16u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

void AppendPngChunk(std::vector<std::uint8_t>& out, const char type[4], const std::uint8_t* payload, std::size_t len) {
    AppendBe32(out, static_cast<std::uint32_t>(len));
    const std::size_t crc_start = out.size();
    out.insert(out.end(), type, type + 4);
    if (len > 0u && payload != nullptr) {
        out.insert(out.end(), payload, payload + len);
    }
    const std::uint32_t crc = PngCrc32(out.data() + crc_start, 4u + len);
    AppendBe32(out, crc);
}

// 纯 C++ 无依赖 RFC-2083 无损存储块 PNG 回退编码器（确保任何环境 100% 输出合法 PNG）
bool SaveRgbaPngFallbackStored(const std::string& out_path, const std::uint8_t* rgba, int w, int h) {
    const std::size_t row_bytes = 1u + static_cast<std::size_t>(w) * 3u;
    std::vector<std::uint8_t> raw(row_bytes * static_cast<std::size_t>(h));
    for (int y = 0; y < h; ++y) {
        std::uint8_t* dst = raw.data() + static_cast<std::size_t>(y) * row_bytes;
        dst[0] = 0u; // Filter type = None
        const std::uint8_t* src = rgba + static_cast<std::size_t>(y) * static_cast<std::size_t>(w) * 4u;
        for (int x = 0; x < w; ++x) {
            dst[1u + x * 3u + 0u] = src[x * 4u + 0u];
            dst[1u + x * 3u + 1u] = src[x * 4u + 1u];
            dst[1u + x * 3u + 2u] = src[x * 4u + 2u];
        }
    }

    // 计算 Adler-32
    std::uint32_t s1 = 1u, s2 = 0u;
    for (std::uint8_t b : raw) {
        s1 = (s1 + b) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    const std::uint32_t adler = (s2 << 16u) | s1;

    // 封装 zlib 存储块流 (CMF=0x78, FLG=0x01)
    std::vector<std::uint8_t> zbuf;
    zbuf.reserve(raw.size() + (raw.size() / 65535u + 2u) * 5u + 6u);
    zbuf.push_back(0x78u);
    zbuf.push_back(0x01u);
    std::size_t off = 0u;
    while (off < raw.size()) {
        const std::size_t chunk = std::min<std::size_t>(65535u, raw.size() - off);
        const bool is_last = (off + chunk >= raw.size());
        zbuf.push_back(is_last ? 0x01u : 0x00u);
        const auto len16 = static_cast<std::uint16_t>(chunk);
        const auto nlen16 = static_cast<std::uint16_t>(~len16);
        zbuf.push_back(static_cast<std::uint8_t>(len16 & 0xFFu));
        zbuf.push_back(static_cast<std::uint8_t>((len16 >> 8u) & 0xFFu));
        zbuf.push_back(static_cast<std::uint8_t>(nlen16 & 0xFFu));
        zbuf.push_back(static_cast<std::uint8_t>((nlen16 >> 8u) & 0xFFu));
        zbuf.insert(zbuf.end(), raw.data() + off, raw.data() + off + chunk);
        off += chunk;
    }
    AppendBe32(zbuf, adler);

    std::vector<std::uint8_t> png;
    static constexpr std::uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    png.insert(png.end(), kSig, kSig + 8);

    std::vector<std::uint8_t> ihdr;
    AppendBe32(ihdr, static_cast<std::uint32_t>(w));
    AppendBe32(ihdr, static_cast<std::uint32_t>(h));
    ihdr.push_back(8u); // bit depth
    ihdr.push_back(2u); // RGB24
    ihdr.push_back(0u);
    ihdr.push_back(0u);
    ihdr.push_back(0u);
    AppendPngChunk(png, "IHDR", ihdr.data(), ihdr.size());
    AppendPngChunk(png, "IDAT", zbuf.data(), zbuf.size());
    AppendPngChunk(png, "IEND", nullptr, 0u);

    std::ofstream ofs(out_path, std::ios::binary);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return ofs.good();
}

bool SaveRgbaToPng(const std::string& out_path, const std::uint8_t* rgba, int w, int h) {
    if (!rgba || w <= 0 || h <= 0) return false;
    std::wstring wpath;
    const int needed = ::MultiByteToWideChar(CP_UTF8, 0, out_path.c_str(), -1, nullptr, 0);
    if (needed > 1) {
        wpath.resize(static_cast<std::size_t>(needed - 1));
        ::MultiByteToWideChar(CP_UTF8, 0, out_path.c_str(), -1, wpath.data(), needed);
    }
    if (!wpath.empty() && SaveRgbaPngViaGdiplus(wpath, rgba, w, h)) {
        return true;
    }
    return SaveRgbaPngFallbackStored(out_path, rgba, w, h);
}

bool SaveCropPng(
    const std::string& out_path,
    const std::vector<std::uint8_t>& fb,
    int fb_w,
    int fb_h,
    int cx,
    int cy,
    int cw,
    int ch) {
    cx = std::clamp(cx, 0, fb_w - 1);
    cy = std::clamp(cy, 0, fb_h - 1);
    cw = std::clamp(cw, 1, fb_w - cx);
    ch = std::clamp(ch, 1, fb_h - cy);

    std::vector<std::uint8_t> crop(static_cast<std::size_t>(cw) * static_cast<std::size_t>(ch) * 4u);
    for (int y = 0; y < ch; ++y) {
        const std::uint8_t* src = &fb[(static_cast<std::size_t>(cy + y) * fb_w + static_cast<std::size_t>(cx)) * 4u];
        std::uint8_t* dst       = &crop[static_cast<std::size_t>(y) * static_cast<std::size_t>(cw) * 4u];
        std::memcpy(dst, src, static_cast<std::size_t>(cw) * 4u);
    }
    return SaveRgbaToPng(out_path, crop.data(), cw, ch);
}

void FillCombatBackdrop(
    std::vector<std::uint8_t>& fb,
    int w,
    int h,
    const icefeather::NativeMinimapViewState* opt_minimap = nullptr) {
    fb.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
    const bool draw_map = (opt_minimap != nullptr && opt_minimap->map_open && opt_minimap->radius > 1.0f);
    const float map_cx  = draw_map ? opt_minimap->cx : 0.0f;
    const float map_cy  = draw_map ? (static_cast<float>(h) - opt_minimap->cy) : 0.0f;
    const float map_r   = draw_map ? opt_minimap->radius : 0.0f;
    const float map_r2  = map_r * map_r;
    const float inner_r = draw_map ? (50.0f * opt_minimap->scale) : 0.0f;

    for (int y = 0; y < h; ++y) {
        const int ty = y / 44;
        for (int x = 0; x < w; ++x) {
            auto* p = &fb[(static_cast<std::size_t>(y) * w + x) * 4u];
            // 全屏亮雪白/深暗岩高对比棋盘混排（同时完整覆盖左上击杀与左下小队区），
            // 便于一秒辨别 0% 真全透明透底、白字暗描边在雪地亮格上的清晰度及 0% -> 50% -> 100% 纯黑阶梯
            const int tx = x / 44;
            const bool bright_snow = (((tx + ty) & 1) == 0);
            float r = bright_snow ? 232.0f : 38.0f;
            float g = bright_snow ? 238.0f : 48.0f;
            float b = bright_snow ? 244.0f : 58.0f;
            // 在亮雪格与暗岩格上叠加极轻微水平层次渐变（保持亮格严格 >= 220，方便 C++ 像素断言精确核验）
            if (y < h / 2) {
                r = std::min(250.0f, r + (bright_snow ? 6.0f : 8.0f));
                g = std::min(252.0f, g + (bright_snow ? 6.0f : 10.0f));
                b = std::min(255.0f, b + (bright_snow ? 6.0f : 12.0f));
            }

            if (draw_map) {
                const float dx = (static_cast<float>(x) + 0.5f) - map_cx;
                const float dy = (static_cast<float>(y) + 0.5f) - map_cy;
                const float d2 = dx * dx + dy * dy;
                const float d  = std::sqrt(d2);
                if (d2 <= map_r2) {
                    // 模拟原版 Tab 战术小地图深青灰半透明圆形底盘 + 经纬刻度 + 50m 参考环 + 外边框
                    r = r * 0.20f + 16.0f;
                    g = g * 0.20f + 24.0f;
                    b = b * 0.20f + 30.0f;
                    if (std::fabs(dx) < 0.75f || std::fabs(dy) < 0.75f) {
                        r += 18.0f; g += 26.0f; b += 30.0f;
                    }
                    if (inner_r > 8.0f && inner_r < map_r - 4.0f && std::fabs(d - inner_r) < 1.25f) {
                        r += 40.0f; g += 54.0f; b += 58.0f;
                    }
                    if (d >= map_r - 3.0f) {
                        r = 212.0f; g = 228.0f; b = 236.0f;
                    }
                }
            }

            p[0] = static_cast<std::uint8_t>(std::clamp(r, 0.0f, 255.0f));
            p[1] = static_cast<std::uint8_t>(std::clamp(g, 0.0f, 255.0f));
            p[2] = static_cast<std::uint8_t>(std::clamp(b, 0.0f, 255.0f));
            p[3] = 255u;
        }
    }
}

icefeather::WorldHudFrameSnapshot Build1PCompactSnapshot() {
    icefeather::WorldHudFrameSnapshot snap{};
    snap.frame_seq        = 60u;
    snap.mission_time_sec = 185.0f;
    snap.phase            = icefeather::GamePhase::InMission;
    snap.squad_count      = 1;
    snap.kill_mvp_slot    = 0;
    snap.heavy_mvp_slot   = -1;

    auto& m          = snap.squad[0];
    m.valid          = true;
    m.is_local       = true;
    m.is_alive       = true;
    m.slot_index          = 0;
    m.peer_id             = 0x2026112801ULL;
    m.level               = 150;
    m.throwable_hash      = 0xC5C05FCB5747C799ULL; // G-123 铝热弹
    m.throwable_icon_hash = 0x08BA88203B509433ULL;
    std::snprintf(m.name_utf8, sizeof(m.name_utf8), "%s", "冰羽绫纱");
    m.hp_max         = 125.0f;
    m.hp             = 112.0f;
    m.stamina_ratio  = 0.88f;
    m.stims          = 4;
    m.stims_max      = 4;
    m.grenades       = 3;
    m.grenades_max   = 4;

    // 仅装备主武器；副武器与支援武器刻意置 valid=false 且残留非零脏字段，验证绝不画出假武器鬼影！
    m.primary.valid          = true;
    m.primary.icon_kind      = icefeather::WeaponIcon_AssaultRifle;
    m.primary.item_hash      = 0x11C27D3BABB38956ULL;
    m.primary.rounds_in_mag  = 28;
    m.primary.mag_capacity   = 30;
    m.primary.spare_mags     = 5;
    m.primary.max_mags       = 6;

    m.secondary.valid         = false;
    m.secondary.icon_kind     = icefeather::WeaponIcon_Pistol;
    m.secondary.item_hash     = 0x1215B58B789249D3ULL;
    m.secondary.rounds_in_mag = 6;
    m.secondary.mag_capacity  = 6;
    m.secondary.spare_mags    = 4;
    m.secondary.max_mags      = 6;

    m.support.valid          = false;
    m.support.icon_kind      = icefeather::WeaponIcon_Autocannon;
    m.support.item_hash      = 0xA8CFFB316F0B5C5FULL;
    m.support.rounds_in_mag  = 8;
    m.support.mag_capacity   = 10;
    m.support.spare_mags     = 4;
    m.support.max_mags       = 5;

    m.backpack.valid = false;

    auto& ks          = snap.kill_stats[0];
    ks.valid          = true;
    ks.slot_index     = 0;
    ks.total_kills    = 48;
    ks.heavy_kills    = 9;
    ks.friendly_kills = 0;
    ks.deaths         = 0;

    // 1P 单人实战场景：分隔线下方包含 5 行清晰详细敌种击杀明细
    const char* enemy_names_zh[5] = {"强袭虫", "喷吐泰坦", "穿刺虫", "猎手", "武斗虫"};
    const char* enemy_names_en[5] = {"Charger", "Bile Titan", "Impaler", "Hunter", "Warrior"};
    const int   ek_1p[5]          = {4, 3, 2, 23, 16};
    snap.enemy_breakdown_count    = 5;
    for (int r = 0; r < 5; ++r) {
        auto& er          = snap.enemy_breakdown[r];
        er.valid          = true;
        er.is_heavy       = (r < 3);
        er.on_map         = true;
        er.total_kills    = ek_1p[r];
        er.slot_kills[0]  = ek_1p[r];
        std::snprintf(er.name_zh, sizeof(er.name_zh), "%s", enemy_names_zh[r]);
        std::snprintf(er.name_en, sizeof(er.name_en), "%s", enemy_names_en[r]);
    }
    return snap;
}

void BuildPreviewViewProjMatrix(float out_vp[16], float aspect) noexcept {
    std::memset(out_vp, 0, sizeof(float) * 16);
    const float fov_rad = 1.5707963f; // 90 deg
    const float f       = 1.0f / std::tan(fov_rad * 0.5f);
    const float zn      = 0.1f;
    const float zf      = 1000.0f;

    out_vp[0]  = f / (aspect > 0.01f ? aspect : 1.7777778f);
    out_vp[5]  = f;
    out_vp[10] = zf / (zf - zn);
    out_vp[11] = 1.0f;
    out_vp[14] = (-zn * zf) / (zf - zn);
    out_vp[15] = 0.0f;
}

icefeather::WorldHudFrameSnapshot Build4PFullSnapshot() {
    icefeather::WorldHudFrameSnapshot snap{};
    snap.frame_seq        = 120u;
    snap.sample_time_ms   = static_cast<std::uint64_t>(::GetTickCount64());
    snap.world_ptr        = 0x20261116ULL;
    snap.mission_time_sec = 420.0f;
    snap.phase            = icefeather::GamePhase::InMission;
    snap.view_proj_valid  = true;
    BuildPreviewViewProjMatrix(snap.view_proj, 1920.0f / 1080.0f);
    snap.camera_pos[0]    = 0.0f;
    snap.camera_pos[1]    = 1.8f;
    snap.camera_pos[2]    = -2.0f;
    snap.camera_fwd[0]    = 0.0f;
    snap.camera_fwd[1]    = 0.0f;
    snap.camera_fwd[2]    = 1.0f;
    snap.ctrl_held        = true; // 展开队友四战备栏与 IN 呼入倒计时
    snap.squad_count      = 4;
    snap.kill_mvp_slot    = 0;
    snap.heavy_mvp_slot   = 1;

    const char* names[4] = {"冰羽绫纱", "白玉犬耳突击", "民主重装护卫", "自由之翼刺𫚉"};
    const int kills[4][4] = {{168, 24, 0, 1}, {132, 31, 1, 2}, {95, 12, 0, 0}, {84, 9, 0, 3}};
    const std::int32_t levels[4] = {150, 87, 64, 42};
    const std::uint64_t throw_hashes[4] = {
        0xC5C05FCB5747C799ULL, // P1: G-123 铝热弹
        0x7686544F539BB9B7ULL, // P2: G-16 冲击弹
        0x2968DEBA6D6C2F09ULL, // P3: G-11 铁蒺藜
        0ULL,                  // P4: 未携带/未知，测试默认原生 G-12 HE 兜底
    };
    const std::uint64_t throw_icon_hashes[4] = {
        0x08BA88203B509433ULL, // G-123 铝热弹原生图标
        0x897F70D97E28705FULL, // G-16 冲击弹原生图标
        0x989C19C7FA076AC2ULL, // G-11 铁蒺藜原生图标
        0ULL,
    };
    const std::uint64_t prim_hashes[4] = {
        0x11C27D3BABB38956ULL,
        0x018AAFBC592D7DDFULL,
        0x08BA88203B509433ULL,
        0x108B4FD4FCCDDD41ULL,
    };
    // 4 种互异的强化剂 64 位哈希（验证强化剂徽标底色与短代号区分）
    const std::uint64_t booster_hashes[4] = {
        0x94B92EEAC9FD5E9EULL, // 1: 空间优化 (Hellpod Space Optimization)
        0x489143934B2E3C9BULL, // 2: 活力强化 (Vitality Enhancement)
        0x226CC75BA3A0B3B0ULL, // 3: 体力强化 (Stamina Enhancement)
        0xD52D8C1647A0E126ULL, // 4: 实验性注射 (Experimental Infusion)
    };

    for (int i = 0; i < 4; ++i) {
        auto& m               = snap.squad[i];
        m.valid               = true;
        m.is_local            = (i == 0);
        m.is_alive            = (i != 3); // P4 为阵亡队友且携带 level=42，验收阵亡态等级排版
        m.slot_index          = i;
        m.peer_id             = 0x2026111700ULL + static_cast<std::uint64_t>(i);
        m.level               = levels[i];
        m.has_booster         = true;
        m.booster_id          = static_cast<std::uint32_t>(i + 1);
        m.booster_hash        = booster_hashes[i];
        m.throwable_hash      = throw_hashes[i];
        m.throwable_icon_hash = throw_icon_hashes[i];
        m.world_pos_valid     = true;
        m.world_pos[0]        = static_cast<float>(i) * 4.0f;
        m.world_pos[1]        = 0.0f;
        m.world_pos[2]        = 10.0f;
        std::snprintf(m.name_utf8, sizeof(m.name_utf8), "%s", names[i]);
        m.hp_max              = 125.0f;
        m.hp                  = (i == 0) ? 112.0f : (i == 1) ? 125.0f : (i == 2) ? 45.0f : 0.0f;
        m.stamina_ratio       = 0.86f;
        m.stims               = (i == 2) ? 1 : (4 - i);
        m.stims_max           = 4;
        m.grenades            = (i == 0) ? 0 : ((i == 1) ? 3 : ((i == 2) ? 2 : 0)); // P1=0 测试低手雷红闪
        m.grenades_max        = 4;

        m.primary.valid          = true;
        m.primary.icon_kind      = icefeather::WeaponIcon_AssaultRifle;
        m.primary.item_hash      = prim_hashes[i];
        m.primary.rounds_in_mag  = (i == 2) ? 6 : 28;
        m.primary.mag_capacity   = 30;
        m.primary.spare_mags     = (i == 2) ? 1 : 5;
        m.primary.max_mags       = 6;

        m.secondary.valid         = true;
        m.secondary.icon_kind     = icefeather::WeaponIcon_Pistol;
        m.secondary.item_hash     = 0x1215B58B789249D3ULL;
        m.secondary.rounds_in_mag = 6;
        m.secondary.mag_capacity  = 6;
        m.secondary.spare_mags    = 4;
        m.secondary.max_mags      = 6;

        // 本地 P1 携带 AMW-20 尖峰 + 尖峰弹药包；队友携带 B-1 补给包 / SH-20 战地医疗支援背包 / B/MD C4 背包
        m.support.valid          = true;
        if (i == 0) {
            m.support.icon_kind      = icefeather::WeaponIcon_AntiMaterielRifle;
            m.support.item_hash      = 0xB814EECE17533BC4ULL;
            m.support.icon_hash      = 0xFFF4149072208103ULL;
            m.support.rounds_in_mag  = 4;
            m.support.mag_capacity   = 5;
            m.support.spare_mags     = 3;
            m.support.max_mags       = 4;
            std::snprintf(m.support.name_zh, sizeof(m.support.name_zh), "%s", "AMW-20 尖峰");
        } else {
            m.support.icon_kind      = (i == 3) ? icefeather::WeaponIcon_Autocannon : icefeather::WeaponIcon_RecoillessRifle;
            m.support.item_hash      = (i == 3) ? 0xA8CFFB316F0B5C5FULL : 0x6D66E1721E0A16A9ULL;
            m.support.rounds_in_mag  = (i == 3) ? 8 : 1;
            m.support.mag_capacity   = (i == 3) ? 10 : 1;
            m.support.spare_mags     = 4;
            m.support.max_mags       = 5;
        }

        if (i == 0) {
            // 本地 P1: AMW-20 尖峰弹药包（验收 native_icons1024 Zone A 专属原生图标 0xEC80287D007D6277）
            m.backpack.valid           = true;
            m.backpack.kind            = icefeather::BackpackKind::AmmoPack_AC_RR_Spear_Airburst;
            m.backpack.is_active       = true;
            m.backpack.deposit_valid   = true;
            m.backpack.entity_id       = 0x30303u;
            m.backpack.charges_current = 3;
            m.backpack.charges_max     = 4;
            m.backpack.ratio           = 0.75f;
            m.backpack.item_hash       = 0x0949EEB3DC920324ULL;
            m.backpack.icon_hash       = 0xEC80287D007D6277ULL;
            std::snprintf(m.backpack.name_zh, sizeof(m.backpack.name_zh), "%s", "AMW-20 尖峰弹药包");
        } else if (i == 1) {
            // 队友 P2: SH-20 战地医疗支援背包（验收 native_icons1024 Zone A 专属原生图标 0xA3AEE1061BCE3251）
            m.backpack.valid           = true;
            m.backpack.kind            = icefeather::BackpackKind::SupplyPack;
            m.backpack.is_active       = true;
            m.backpack.deposit_valid   = true;
            m.backpack.entity_id       = 0x30313u;
            m.backpack.charges_current = 3;
            m.backpack.charges_max     = 4;
            m.backpack.ratio           = 0.75f;
            m.backpack.item_hash       = 0x0A55E504092B981DULL;
            m.backpack.icon_hash       = 0xA3AEE1061BCE3251ULL;
            std::snprintf(m.backpack.name_zh, sizeof(m.backpack.name_zh), "%s", "战地医疗支援背包");
        } else if (i == 2) {
            // 队友 P3: B-1 补给背包 (2/4 格) + 护盾条
            m.backpack.valid           = true;
            m.backpack.kind            = icefeather::BackpackKind::SupplyPack;
            m.backpack.is_active       = true;
            m.backpack.deposit_valid   = true;
            m.backpack.entity_id       = 0x30323u;
            m.backpack.charges_current = 2;
            m.backpack.charges_max     = 4;
            m.backpack.ratio           = 0.50f;
            m.backpack.item_hash       = 0x4EF9A47109239A58ULL;
            m.backpack.icon_hash       = 0xE91AC7A0F72AC1FDULL;
            m.shield                   = 108.0f;
            m.shield_max               = 150.0f;
        } else if (i == 3) {
            // 阵亡队友 P4: B/MD C4 背包 (5/6)
            m.backpack.valid           = true;
            m.backpack.kind            = icefeather::BackpackKind::C4Pack;
            m.backpack.is_active       = true;
            m.backpack.deposit_valid   = true;
            m.backpack.entity_id       = 0x30333u;
            m.backpack.charges_current = 5;
            m.backpack.charges_max     = 6;
            m.backpack.ratio           = 5.0f / 6.0f;
            m.backpack.item_hash       = 0x2A18F81C44A26771ULL;
            m.backpack.icon_hash       = 0x286AD42DBC7314D0ULL;
        }

        // 战略配备槽：槽 0 正在呼入 (arrival_sec > 0 驱动 IN 倒计时)，槽 1 冷却中，槽 2/3 已就绪
        for (int s = 0; s < 4; ++s) {
            auto& st              = m.stratagems[s];
            st.valid              = true;
            st.is_eagle           = (s == 0 || s == 2);
            st.is_resupply        = (s == 3);
            st.is_ready           = (s >= 2);
            st.charges_left       = st.is_eagle ? 2 : -1;
            st.charges_max        = st.is_eagle ? 2 : 0;
            st.arrival_sec        = (s == 0) ? (4.0f + static_cast<float>(i)) : 0.0f;
            st.cooldown_remaining = (s == 1) ? (28.0f + static_cast<float>(i) * 7.0f) : 0.0f;
            st.cooldown_total     = 120.0f;
            st.stratagem_kind     = (s == 0) ? 3u : (s == 1 ? 52u : (s == 2 ? 18u : 34u));
            std::snprintf(st.name_zh, sizeof(st.name_zh), "%s",
                          (s == 0) ? "飞鹰500kg" : (s == 1 ? "轨道激光" : (s == 2 ? "飞鹰空袭" : "补给")));
        }

        auto& ks          = snap.kill_stats[i];
        ks.valid          = true;
        ks.slot_index     = i;
        ks.total_kills    = kills[i][0];
        ks.heavy_kills    = kills[i][1];
        ks.friendly_kills = kills[i][2];
        ks.deaths         = kills[i][3];
    }

    const char* enemy_names_zh[5] = {"猛犸强袭虫", "喷吐泰坦", "穿刺虫", "猎手", "武斗虫"};
    const char* enemy_names_en[5] = {"Behemoth Charger", "Bile Titan", "Impaler", "Hunter", "Warrior"};
    const int   ek[5][4]          = {{10, 14, 5, 4}, {6, 8, 2, 1}, {5, 6, 3, 2}, {24, 19, 15, 11}, {18, 12, 9, 7}};
    snap.enemy_breakdown_count = 5;
    for (int r = 0; r < 5; ++r) {
        auto& er          = snap.enemy_breakdown[r];
        er.valid          = true;
        er.is_heavy       = (r < 3);
        er.on_map         = true;
        std::snprintf(er.name_zh, sizeof(er.name_zh), "%s", enemy_names_zh[r]);
        std::snprintf(er.name_en, sizeof(er.name_en), "%s", enemy_names_en[r]);
        int sum_k = 0;
        for (int c = 0; c < 4; ++c) {
            er.slot_kills[c] = ek[r][c];
            sum_k += ek[r][c];
        }
        er.total_kills = sum_k;
    }
    return snap;
}

icefeather::WorldHudFrameSnapshot Build4PTestNoticeSnapshot() {
    auto snap = Build4PFullSnapshot();
    // 同局包揽双榜 + 处于 MVP 10 秒展示窗内 -> 同时触发极简重甲播报与 "全场最佳 MVP P1 冰羽绫纱" 横幅
    snap.kill_mvp_slot           = 0;
    snap.heavy_mvp_slot          = 0;
    snap.mvp_slot_index          = 0;
    snap.mvp_window_expired      = false;
    snap.mvp_show_remaining_sec  = 7.5f;
    snap.kill_stats[0].heavy_kills = 36;
    // 触发极简重甲里程碑播报 + 极简 MVP 横幅 + 战术自检吐司 + 紧迫重甲威胁逼近横幅 + 右侧 QScan 3D 标签 + 空弹雷达标记
    snap.heavy_notice_test_seq = 1u;
    snap.test_toast_seq        = 1u;
    snap.test_toast_kind       = 5u;
    std::snprintf(snap.test_toast_detail, sizeof(snap.test_toast_detail),
                  "%s", "全功能自检 | 全场最佳 MVP / 猛犸强袭虫 / 飞鹰2次 / 补给2/4格");

    // 紧迫重甲逼近威胁（触发 "[! 重型威胁逼近: 猛犸强袭虫 12m !]"，直观核验 逼/犸 GDI 缺字融合效果）
    snap.threat_count            = 1;
    snap.threats[0].unit_ref     = 0x600001ULL;
    snap.threats[0].type_hash    = 0x1A7FCDFF98C664B0ULL;
    snap.threats[0].tier         = icefeather::ThreatTier_Heavy;
    snap.threats[0].distance_m   = 12.0f;
    snap.threats[0].world_pos[0] = 6.0f;
    snap.threats[0].world_pos[1] = 1.0f;
    snap.threats[0].world_pos[2] = 10.5f;
    std::snprintf(snap.threats[0].name_zh, sizeof(snap.threats[0].name_zh), "%s", "猛犸强袭虫");

    // 2 个实战 3D 投影 QScan 目标（右侧视野，不遮挡左半屏面板）
    snap.qscan_active = true;
    snap.qscan_count  = 2;
    {
        auto& q0         = snap.qscan_targets[0];
        q0.valid         = true;
        q0.is_heavy      = true;
        q0.on_screen     = true;
        q0.is_demo       = false;
        q0.tier          = icefeather::ThreatTier_Heavy;
        q0.entity_id     = 0x9001u;
        q0.unit_ref      = 0x600001ULL;
        q0.type_hash     = 0x1A7FCDFF98C664B0ULL;
        q0.world_pos[0]  = 18.0f;
        q0.world_pos[1]  = 3.5f;
        q0.world_pos[2]  = 24.0f;
        q0.head_offset_z = 2.0f;
        q0.distance_m    = 28.0f;
        q0.hp            = 1280.0f;
        q0.hp_max        = 1600.0f;
        std::snprintf(q0.name_zh, sizeof(q0.name_zh), "%s", "强袭虫");
        std::snprintf(q0.name_en, sizeof(q0.name_en), "%s", "Charger");

        auto& q1         = snap.qscan_targets[1];
        q1.valid         = true;
        q1.is_heavy      = true;
        q1.on_screen     = true;
        q1.is_demo       = false;
        q1.tier          = icefeather::ThreatTier_Apex;
        q1.entity_id     = 0x9002u;
        q1.unit_ref      = 0x600002ULL;
        q1.type_hash     = 0xF22D027B37BEF107ULL;
        q1.world_pos[0]  = 26.0f;
        q1.world_pos[1]  = -2.0f;
        q1.world_pos[2]  = 34.0f;
        q1.head_offset_z = 2.4f;
        q1.distance_m    = 42.0f;
        q1.hp            = 4800.0f;
        q1.hp_max        = 6000.0f;
        std::snprintf(q1.name_zh, sizeof(q1.name_zh), "%s", "利维坦");
        std::snprintf(q1.name_en, sizeof(q1.name_en), "%s", "Leviathan");
    }

    // 2 个空弹雷达标记（自己空弹 EAT-17 + 队友耗尽补给包）
    snap.empty_weapon_count            = 2;
    snap.empty_weapons[0].unit_ref     = 0ULL;
    snap.empty_weapons[0].item_hash    = 0x80932FA0ED6901D3ULL;
    snap.empty_weapons[0].on_screen    = true;
    snap.empty_weapons[0].screen_x     = 0.78f;
    snap.empty_weapons[0].screen_y     = 0.58f;
    snap.empty_weapons[0].distance_m   = 16.0f;
    snap.empty_weapons[0].is_backpack  = false;
    snap.empty_weapons[0].is_teammate  = false;
    std::snprintf(snap.empty_weapons[0].name_zh, sizeof(snap.empty_weapons[0].name_zh), "%s", "EAT-17 一次性反坦克筒");

    snap.empty_weapons[1].unit_ref     = 0ULL;
    snap.empty_weapons[1].item_hash    = 0x4EF9A47109239A58ULL;
    snap.empty_weapons[1].on_screen    = true;
    snap.empty_weapons[1].screen_x     = 0.86f;
    snap.empty_weapons[1].screen_y     = 0.68f;
    snap.empty_weapons[1].distance_m   = 22.0f;
    snap.empty_weapons[1].is_backpack  = true;
    snap.empty_weapons[1].is_teammate  = true;
    std::snprintf(snap.empty_weapons[1].name_zh, sizeof(snap.empty_weapons[1].name_zh), "%s", "B-1 补给背包");
    return snap;
}

icefeather::WorldHudFrameSnapshot Build4PTabMinimapAndGearSnapshot() {
    auto snap = Build4PFullSnapshot();
    snap.ctrl_held = false;

    // 开启模拟原生 Tab 小地图圆形视图（置于屏幕中上方偏右，避开左下小队与左上击杀面板）
    auto& mv       = snap.minimap_view;
    mv.hud_visible = true;
    mv.ready       = true;
    mv.map_open    = true;
    mv.matrix_valid = true;
    mv.view_w      = 1920.0f;
    mv.view_h      = 1080.0f;
    mv.aspect      = 1920.0f / 1080.0f;
    mv.cx          = 1040.0f;
    mv.cy          = 1080.0f - 360.0f; // ImGui Y = 360.0f
    mv.tx          = mv.cx;
    mv.ty          = mv.cy;
    mv.has_affine_origin = true;
    mv.radius      = 210.0f;
    mv.scale       = 3.0f;
    mv.ox          = 0.0f;
    mv.oy          = 0.0f;
    mv.panx        = 0.0f;
    mv.pany        = 0.0f;
    mv.xx          = 1.0f;
    mv.xy          = 0.0f;
    mv.yx          = 0.0f;
    mv.yy          = 1.0f;
    mv.curve       = 0.0f;

    // 8 类装备对比：
    //   [0] 本人空弹 EAT-17 (18m <= 50m -> Tab 红标 + 3D 亮红)
    //   [1] 本人空包 B-1 补给包 (36m <= 50m -> Tab 红标 + 3D 亮红)
    //   [2] 本人空弹 GR-8 无后坐力 (56m > 50m -> 严格不上 Tab 小地图，仅 3D 亮红)
    //   [3] 本人有弹 AC-8 机炮 8/10 (24m -> 不上 Tab 小地图，3D 青绿高亮带余量)
    //   [4] 本人可用 B-1 补给包 3/4格 (19m -> 不上 Tab 小地图，3D 亮金色高亮带格数)
    //   [5] 队友空弹 EAT-17 (28m <= 50m -> Tab 红标 + 3D 珊瑚红队友空弹)
    //   [6] 本人有弹 AMW-20 尖峰 4/5 (16m -> 3D 清晰反器材狙击原生真图，非飞矛)
    //   [7] 本人空包 AMW-20 尖峰弹药包 (22m <= 50m -> Tab 红标 + 3D 亮红，验证 native_icons1024 Zone A 原生图标!)
    snap.empty_weapon_count = 8;

    auto set_gear = [&](int idx, std::uint64_t hash, std::uint64_t icon_hash, float wx, float wy, float sx, float sy,
                        float dist_m, bool is_empty, bool is_bp, bool is_team,
                        std::int32_t cur, std::int32_t mx, std::int32_t ikind, const char* name) {
        auto& item             = snap.empty_weapons[idx];
        item.unit_ref          = 0ULL; // 使用归一化演示 3D 屏幕坐标，同时 world_pos[0..1] 供 Tab 小地图真实投影
        item.item_hash         = hash;
        item.icon_hash         = icon_hash;
        item.world_pos[0]      = wx;
        item.world_pos[1]      = wy;
        item.world_pos[2]      = 0.0f;
        item.on_screen         = true;
        item.screen_x          = sx;
        item.screen_y          = sy;
        item.distance_m        = dist_m;
        item.minimap_dist_2d_m = dist_m;
        item.is_empty          = is_empty;
        item.is_backpack       = is_bp;
        item.is_teammate       = is_team;
        item.ammo_cur          = cur;
        item.ammo_max          = mx;
        item.icon_kind         = ikind;
        std::snprintf(item.name_zh, sizeof(item.name_zh), "%s", name);
    };

    set_gear(0, 0x80932FA0ED6901D3ULL, 0ULL,                 -18.0f,  15.0f, 0.76f, 0.20f, 18.0f, true,  false, false, 0,  1,  icefeather::WeaponIcon_ExpendableLauncher, "EAT-17 一次性反坦克筒");
    set_gear(1, 0x4EF9A47109239A58ULL, 0xE91AC7A0F72AC1FDULL, 24.0f, -20.0f, 0.76f, 0.29f, 36.0f, true,  true,  false, 0,  4,  static_cast<int>(icefeather::BackpackKind::SupplyPack), "B-1 补给背包");
    set_gear(2, 0x9F80D67A12A7E40FULL, 0ULL,                   0.0f,  35.0f, 0.76f, 0.38f, 56.0f, true,  false, false, 0,  6,  icefeather::WeaponIcon_RecoillessRifle, "GR-8 无后坐力步枪");
    set_gear(3, 0xA8CFFB316F0B5C5FULL, 0ULL,                  12.0f,  12.0f, 0.76f, 0.48f, 24.0f, false, false, false, 8,  10, icefeather::WeaponIcon_Autocannon, "AC-8 自动机炮");
    set_gear(4, 0x4EF9A47109239A58ULL, 0xE91AC7A0F72AC1FDULL,-12.0f, -12.0f, 0.76f, 0.58f, 19.0f, false, true,  false, 3,  4,  static_cast<int>(icefeather::BackpackKind::SupplyPack), "B-1 补给背包");
    set_gear(5, 0x80932FA0ED6901D3ULL, 0ULL,                 -28.0f, -24.0f, 0.76f, 0.68f, 28.0f, true,  false, true,  0,  1,  icefeather::WeaponIcon_ExpendableLauncher, "EAT-17 一次性反坦克筒");
    set_gear(6, 0xB814EECE17533BC4ULL, 0xFFF4149072208103ULL,  6.0f, -14.0f, 0.76f, 0.78f, 16.0f, false, false, false, 4,  5,  icefeather::WeaponIcon_AntiMaterielRifle, "AMW-20 尖峰");
    set_gear(7, 0x0949EEB3DC920324ULL, 0xEC80287D007D6277ULL, 18.0f,  22.0f, 0.76f, 0.88f, 22.0f, true,  true,  false, 0,  4,  static_cast<int>(icefeather::BackpackKind::AmmoPack_AC_RR_Spear_Airburst), "AMW-20 尖峰弹药包");
    return snap;
}

icefeather::WorldHudFrameSnapshot Build4PText200NativeIconsSnapshot() {
    auto snap = Build4PFullSnapshot();
    // 200% 最大文字大小 + 超长中英文混合名字 + LV.150 / LV.87 / LV.64 / LV.42(阵亡) + 低针剂/低手雷高亮
    std::snprintf(snap.squad[0].name_utf8, sizeof(snap.squad[0].name_utf8),
                  "%s", "雪村千绘莉超级无敌战术补给前辈CommanderZero");
    snap.squad[0].level    = 150;
    snap.squad[0].stims    = 1; // 本地低治疗针告警高亮（同步验证 3:1 水平原生 Stim 着色）
    snap.squad[0].grenades = 0; // 本地低手雷红闪告警高亮（同步验证 G-123 铝热原生图着色）

    std::snprintf(snap.squad[1].name_utf8, sizeof(snap.squad[1].name_utf8),
                  "%s", "自由民主重装突击火力支援前锋SquadLeaderBeta");
    snap.squad[1].level = 87;
    snap.squad[1].stims = 1; // 队友低治疗针高亮

    snap.squad[2].level    = 64;
    snap.squad[2].grenades = 0; // 队友低手雷高亮

    std::snprintf(snap.squad[3].name_utf8, sizeof(snap.squad[3].name_utf8),
                  "%s", "自由之翼刺𫚉超长阵亡测试名DeadDiverZero");
    snap.squad[3].is_alive = false;
    snap.squad[3].level    = 42;
    return snap;
}

// 验证 QScan 移动双帧（同一敌人从世界坐标 A 移动到坐标 B 时屏幕投影顶点包围盒真实跟随移动）
bool VerifyQScanTwoFrameMovement(
    ImGuiIO& io,
    const icefeather::ui::SquadHudTextures& sq_tex,
    int W,
    int H) {
    icefeather::ui::SquadHudRenderer squad_hud{};
    squad_hud.SetTextures(sq_tex);

    icefeather::Settings q_cfg{};
    q_cfg.master.enabled   = true;
    q_cfg.master.mod_squad = true;
    q_cfg.squad.enabled    = false; // 仅开 QScan 不开小队卡，同时检验单开 QScan 渲染！
    q_cfg.qscan.enabled    = true;
    q_cfg.qscan.display_mode = 4;

    auto make_qscan_frame = [&](std::uint64_t seq, float wx, float wy, float wz) {
        icefeather::WorldHudFrameSnapshot s{};
        s.frame_seq        = seq;
        s.sample_time_ms   = static_cast<std::uint64_t>(::GetTickCount64());
        s.world_ptr        = 0x20261116ULL;
        s.phase            = icefeather::GamePhase::InMission;
        s.view_proj_valid  = true;
        BuildPreviewViewProjMatrix(s.view_proj, static_cast<float>(W) / static_cast<float>(H));
        s.camera_pos[0]    = 0.0f;
        s.camera_pos[1]    = 0.0f;
        s.camera_pos[2]    = 0.0f;
        s.camera_fwd[0]    = 0.0f;
        s.camera_fwd[1]    = 0.0f;
        s.camera_fwd[2]    = 1.0f;
        s.squad_count      = 1;
        s.squad[0].valid   = true;
        s.squad[0].is_local = true;
        s.squad[0].is_alive = true;
        s.squad[0].hp       = 125.0f;
        s.squad[0].hp_max   = 125.0f;

        s.qscan_active = true;
        s.qscan_count  = 1;
        auto& qt       = s.qscan_targets[0];
        qt.valid         = true;
        qt.is_heavy      = true;
        qt.on_screen     = true;
        qt.is_demo       = false;
        qt.entity_id     = 0x9901u;
        qt.unit_ref      = 0x609901ULL;
        qt.type_hash     = 0x1A7FCDFF98C664B0ULL;
        qt.world_pos[0]  = wx;
        qt.world_pos[1]  = wy;
        qt.world_pos[2]  = wz;
        qt.head_offset_z = 1.8f;
        qt.distance_m    = 25.0f;
        // 故意填固定过期 screen_x/y，验证实战目标绝不钉死在此像素上！
        qt.screen_x      = 120.0f;
        qt.screen_y      = 120.0f;
        qt.hp            = 1200.0f;
        qt.hp_max        = 1600.0f;
        std::snprintf(qt.name_zh, sizeof(qt.name_zh), "%s", "强袭虫");
        std::snprintf(qt.name_en, sizeof(qt.name_en), "%s", "Charger");
        return s;
    };

    auto measure_centroid_x = [&](const icefeather::WorldHudFrameSnapshot& s, int& out_vtx_cnt) -> float {
        io.DisplaySize = ImVec2(static_cast<float>(W), static_cast<float>(H));
        io.DeltaTime   = 1.0f / 60.0f;
        ImGui::NewFrame();
        ImDrawList* bg = ImGui::GetBackgroundDrawList();
        const int v0 = bg->VtxBuffer.Size;
        squad_hud.Render(bg, static_cast<float>(W), static_cast<float>(H), 1.0f / 60.0f, s, q_cfg);
        out_vtx_cnt = bg->VtxBuffer.Size - v0;
        double sum_x = 0.0;
        for (int i = v0; i < bg->VtxBuffer.Size; ++i) {
            sum_x += bg->VtxBuffer[i].pos.x;
        }
        ImGui::Render();
        return (out_vtx_cnt > 0) ? static_cast<float>(sum_x / out_vtx_cnt) : 0.0f;
    };

    int vtx_a = 0, vtx_b = 0;
    const float cx_a = measure_centroid_x(make_qscan_frame(1u, -10.0f, 1.0f, 25.0f), vtx_a);
    const float cx_b = measure_centroid_x(make_qscan_frame(2u, +12.0f, 1.0f, 25.0f), vtx_b);
    if (vtx_a <= 0 || vtx_b <= 0 || (cx_b - cx_a) < 250.0f) {
        std::fprintf(stderr, "[错误] QScan 双帧移动投影验证失败: vtx=(%d,%d), cx_a=%.1f -> cx_b=%.1f\n",
                     vtx_a, vtx_b, cx_a, cx_b);
        return false;
    }
    std::printf("[成功] QScan 移动双帧验证 (单开 QScan, 坐标 A -> B 屏幕 X 质心 %.1f -> %.1f, 顶点数=%d/%d) PASS!\n",
                cx_a, cx_b, vtx_a, vtx_b);
    return true;
}

bool RenderScenarioToFiles(
    ImGuiIO& io,
    const icefeather::ui::SquadHudTextures& sq_tex,
    const icefeather::KillAndMarkersHudTextures& km_tex,
    const AtlasMipIdSet& mips,
    const icefeather::WorldHudFrameSnapshot& snap,
    const icefeather::Settings& cfg,
    int W,
    int H,
    const char* label,
    const std::string& full_png_path,
    const std::string& extra_full_png_path,
    const std::string& raw_rgba_path,
    const std::string& crop_kill_path,
    const std::string& crop_squad_path,
    const std::string& crop_tab_minimap_path = "",
    std::vector<std::uint8_t>* out_fb = nullptr,
    RasterizeTelemetry* out_tel = nullptr) {
    icefeather::ui::SquadHudRenderer      squad_hud{};
    icefeather::KillAndMarkersHudRenderer kill_hud{};
    squad_hud.SetTextures(sq_tex);
    kill_hud.SetTextures(km_tex);

    io.DisplaySize = ImVec2(static_cast<float>(W), static_cast<float>(H));
    io.DeltaTime   = 1.0f / 60.0f;

    // 同时测试 AllowVtxOffset 关闭 (模式 A: 严格 16-bit <= 65535 无 VtxOffset) 与开启 (模式 B) 两种模式，逐帧校验栈平衡
    std::size_t closed_mode_idx_errs = 0u;
    int clip_stack_leak_frames       = 0;
    int tex_stack_leak_frames        = 0;
    io.BackendFlags &= ~ImGuiBackendFlags_RendererHasVtxOffset;
    for (int f = 0; f < 2; ++f) {
        ImGui::NewFrame();
        ImDrawList* bg = ImGui::GetBackgroundDrawList();
        const int clip_before = bg->_ClipRectStack.Size;
        const int tex_before  = bg->_TextureIdStack.Size;
        squad_hud.Render(bg, static_cast<float>(W), static_cast<float>(H), 1.0f / 60.0f, snap, cfg);
        kill_hud.Render(bg, static_cast<float>(W), static_cast<float>(H), 1.0f / 60.0f, snap, cfg);
        if (bg->_ClipRectStack.Size != clip_before) ++clip_stack_leak_frames;
        if (bg->_TextureIdStack.Size != tex_before) ++tex_stack_leak_frames;
        closed_mode_idx_errs += ValidateDrawListCmdIndices(bg, /*allow_vtx_offset=*/false);
        ImGui::Render();
    }
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
    squad_hud.Reset();
    kill_hud.Reset();
    squad_hud.SetTextures(sq_tex);
    kill_hud.SetTextures(km_tex);

    std::size_t final_squad_idx_end = 0u;
    for (int f = 0; f < 4; ++f) {
        ImGui::NewFrame();
        ImDrawList* bg = ImGui::GetBackgroundDrawList();
        const int clip_before = bg->_ClipRectStack.Size;
        const int tex_before  = bg->_TextureIdStack.Size;

        squad_hud.Render(bg, static_cast<float>(W), static_cast<float>(H), 1.0f / 60.0f, snap, cfg);
        final_squad_idx_end = static_cast<std::size_t>(std::max(0, bg->IdxBuffer.Size));
        kill_hud.Render(bg, static_cast<float>(W), static_cast<float>(H), 1.0f / 60.0f, snap, cfg);

        if (bg->_ClipRectStack.Size != clip_before) ++clip_stack_leak_frames;
        if (bg->_TextureIdStack.Size != tex_before) ++tex_stack_leak_frames;
        ImGui::Render();
    }

    if (clip_stack_leak_frames != 0 || tex_stack_leak_frames != 0 || closed_mode_idx_errs != 0u) {
        std::fprintf(stderr, "[错误] 场景 %s 发生逐帧 DrawList 栈泄漏或闭口索引越界 (clip_leaks=%d, tex_leaks=%d, closed_idx_err=%zu)!\n",
                     label, clip_stack_leak_frames, tex_stack_leak_frames, closed_mode_idx_errs);
        return false;
    }

    std::vector<std::uint8_t> fb;
    FillCombatBackdrop(fb, W, H, snap.minimap_view.map_open ? &snap.minimap_view : nullptr);

    RasterizeTelemetry tel{};
    ImDrawData* dd = ImGui::GetDrawData();
    const bool allow_vtx_off = (io.BackendFlags & ImGuiBackendFlags_RendererHasVtxOffset) != 0;
    for (int n = 0; n < dd->CmdListsCount; ++n) {
        const std::size_t split_idx = (n == 0) ? final_squad_idx_end : 0u;
        RasterizeDrawList(dd->CmdLists[n], W, H, fb, mips, tel, allow_vtx_off, split_idx);
    }

    if (tel.nan_vertices > 0u || tel.cmd_index_errors > 0u || tel.total_tris == 0u) {
        std::fprintf(stderr, "[错误] 场景 %s 光栅化异常 (tris=%zu, nan=%zu, idx_err=%zu)!\n",
                     label, tel.total_tris, tel.nan_vertices, tel.cmd_index_errors);
        return false;
    }

    if (!SaveRgbaToPng(full_png_path, fb.data(), W, H)) {
        std::fprintf(stderr, "[错误] 无法写入 PNG: %s\n", full_png_path.c_str());
        return false;
    }
    if (!extra_full_png_path.empty()) {
        if (!SaveRgbaToPng(extra_full_png_path, fb.data(), W, H)) {
            std::fprintf(stderr, "[错误] 无法写入兼容 PNG: %s\n", extra_full_png_path.c_str());
            return false;
        }
    }
    if (!raw_rgba_path.empty()) {
        std::ofstream ofs(raw_rgba_path, std::ios::binary);
        ofs.write(reinterpret_cast<const char*>(fb.data()), static_cast<std::streamsize>(fb.size()));
    }

    constexpr int kPad = 24;
    if (!crop_kill_path.empty()) {
        const int kx = tel.kill_bounds.valid ? std::max(0, tel.kill_bounds.x0 - kPad) : (W * 16) / 100;
        const int ky = tel.kill_bounds.valid ? std::max(0, tel.kill_bounds.y0 - kPad) : (H * 2) / 100;
        const int kw = tel.kill_bounds.valid ? std::min(W - kx, (tel.kill_bounds.x1 - kx) + kPad) : (W * 38) / 100;
        int kill_y1  = tel.kill_bounds.valid ? std::min(H, tel.kill_bounds.y1 + kPad) : (ky + (H * 46) / 100);
        if (tel.squad_bounds.valid && tel.kill_bounds.valid && tel.kill_bounds.y1 < tel.squad_bounds.y0) {
            kill_y1 = std::min(kill_y1, std::max(tel.kill_bounds.y1 + 6, tel.squad_bounds.y0 - 4));
        }
        const int kh = std::max(1, std::min(H - ky, kill_y1 - ky));
        if (!SaveCropPng(crop_kill_path, fb, W, H, kx, ky, kw, kh)) {
            std::fprintf(stderr, "[错误] 无法写入击杀面板特写 PNG: %s\n", crop_kill_path.c_str());
            return false;
        }
    }
    if (!crop_squad_path.empty()) {
        const int sx = tel.squad_bounds.valid ? std::max(0, tel.squad_bounds.x0 - kPad) : 0;
        const int sy = tel.squad_bounds.valid ? std::max(0, tel.squad_bounds.y0 - kPad) : (H * 52) / 100;
        const int sw = tel.squad_bounds.valid ? std::min(W - sx, (tel.squad_bounds.x1 - sx) + kPad) : (W * 48) / 100;
        const int sh = tel.squad_bounds.valid ? std::min(H - sy, (tel.squad_bounds.y1 - sy) + kPad) : (H - sy);
        if (!SaveCropPng(crop_squad_path, fb, W, H, sx, sy, sw, sh)) {
            std::fprintf(stderr, "[错误] 无法写入小队面板特写 PNG: %s\n", crop_squad_path.c_str());
            return false;
        }
    }
    if (!crop_tab_minimap_path.empty()) {
        const int mx = std::max(0, static_cast<int>(snap.minimap_view.cx - snap.minimap_view.radius - 40.0f));
        const int my = std::max(0, static_cast<int>((static_cast<float>(H) - snap.minimap_view.cy) - snap.minimap_view.radius - 40.0f));
        const int mw = std::min(W - mx, W - mx - 12);
        const int mh = std::min(H - my, std::max(static_cast<int>(snap.minimap_view.radius * 2.0f + 160.0f), H - my - 24));
        if (!SaveCropPng(crop_tab_minimap_path, fb, W, H, mx, my, mw, mh)) {
            std::fprintf(stderr, "[错误] 无法写入 Tab小地图与3D装备特写 PNG: %s\n", crop_tab_minimap_path.c_str());
            return false;
        }
    }

    std::printf(
        "[成功] %s (%dx%d) | Cmds=%zu, Tris=%zu, NaN=%zu | Mip统计(Mip0=%zu, Mip1=%zu, Mip2=%zu) -> %s\n",
        label, W, H, tel.total_cmds, tel.total_tris, tel.nan_vertices,
        tel.mip0_cmds, tel.mip1_cmds, tel.mip2_cmds, full_png_path.c_str());
    if (out_fb != nullptr) *out_fb = std::move(fb);
    if (out_tel != nullptr) *out_tel = tel;
    return true;
}

// 内置 C++ 像素级硬断言：对比同一高对比棋盘背景在 0% / 50% / 100% 黑底下的小队与击杀区域，
// 验证：1) bg0 在无文字空白处与原棋盘逐像素零差异（真全透明）且前景正常绘制；
//       2) bg50 在同区域呈精确半透纯黑降亮；
//       3) bg100 在同区域为严格纯黑 (0, 0, 0)。
bool VerifyBgOpacityPixelLadderRegion(
    const char* region_name,
    int W,
    int H,
    const BoundsBox& bounds,
    const std::vector<std::uint8_t>& fb_backdrop,
    const std::vector<std::uint8_t>& fb_bg0,
    const std::vector<std::uint8_t>& fb_bg50,
    const std::vector<std::uint8_t>& fb_bg100) {
    if (!bounds.valid) {
        std::fprintf(stderr, "[像素断言失败] %s 包络框无效!\n", region_name);
        return false;
    }
    const int x0 = std::clamp(bounds.x0, 0, W - 1);
    const int y0 = std::clamp(bounds.y0, 0, H - 1);
    const int x1 = std::clamp(bounds.x1, 0, W - 1);
    const int y1 = std::clamp(bounds.y1, 0, H - 1);

    std::size_t fg_bg0_px              = 0u;
    std::size_t black100_bright_px     = 0u;
    std::size_t exact_bg0_and_half50   = 0u;
    std::size_t bg0_zero_diff_px       = 0u;
    std::size_t bg50_half_match_px     = 0u;
    std::size_t tint_leak_bg0_px       = 0u;
    double      sum_bd_r = 0.0, sum_0_r = 0.0, sum_50_r = 0.0, sum_100_r = 0.0;

    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const std::size_t idx = (static_cast<std::size_t>(y) * static_cast<std::size_t>(W) + static_cast<std::size_t>(x)) * 4u;
            const std::uint8_t* bd  = &fb_backdrop[idx];
            const std::uint8_t* p0  = &fb_bg0[idx];
            const std::uint8_t* p50 = &fb_bg50[idx];
            const std::uint8_t* p10 = &fb_bg100[idx];

            if (p0[0] != bd[0] || p0[1] != bd[1] || p0[2] != bd[2]) {
                ++fg_bg0_px;
            }
            // 锁定“亮雪白棋盘格 && bg100 中严格为纯黑 (0,0,0)”的面板内部纯背景候选像素
            if (bd[0] >= 200u && bd[1] >= 200u && bd[2] >= 200u &&
                p10[0] == 0u && p10[1] == 0u && p10[2] == 0u) {
                ++black100_bright_px;
                const bool zero_diff_0 = (p0[0] == bd[0] && p0[1] == bd[1] && p0[2] == bd[2]);
                if (zero_diff_0) {
                    ++bg0_zero_diff_px;
                } else if (p0[0] >= 160u && p0[1] >= 160u && p0[2] >= 160u) {
                    ++tint_leak_bg0_px;
                }
                const int exp50_r = static_cast<int>(std::lround(bd[0] * (1.0f - 128.0f / 255.0f)));
                const int exp50_g = static_cast<int>(std::lround(bd[1] * (1.0f - 128.0f / 255.0f)));
                const int exp50_b = static_cast<int>(std::lround(bd[2] * (1.0f - 128.0f / 255.0f)));
                const bool half_ok =
                    std::abs(static_cast<int>(p50[0]) - exp50_r) <= 6 &&
                    std::abs(static_cast<int>(p50[1]) - exp50_g) <= 6 &&
                    std::abs(static_cast<int>(p50[2]) - exp50_b) <= 6;
                if (half_ok) {
                    ++bg50_half_match_px;
                }
                if (zero_diff_0 && half_ok) {
                    ++exact_bg0_and_half50;
                    sum_bd_r  += bd[0];
                    sum_0_r   += p0[0];
                    sum_50_r  += p50[0];
                    sum_100_r += p10[0];
                }
            }
        }
    }

    const double ratio = (black100_bright_px > 0u)
                             ? (100.0 * static_cast<double>(exact_bg0_and_half50) / static_cast<double>(black100_bright_px))
                             : 0.0;
    const double avg_bd  = (exact_bg0_and_half50 > 0u) ? (sum_bd_r / static_cast<double>(exact_bg0_and_half50)) : 0.0;
    const double avg_0   = (exact_bg0_and_half50 > 0u) ? (sum_0_r / static_cast<double>(exact_bg0_and_half50)) : 0.0;
    const double avg_50  = (exact_bg0_and_half50 > 0u) ? (sum_50_r / static_cast<double>(exact_bg0_and_half50)) : 0.0;
    const double avg_100 = (exact_bg0_and_half50 > 0u) ? (sum_100_r / static_cast<double>(exact_bg0_and_half50)) : 0.0;

    const bool pass = (fg_bg0_px >= 1500u) &&
                      (black100_bright_px >= 2500u) &&
                      (exact_bg0_and_half50 >= 2000u) &&
                      (ratio >= 65.0) &&
                      (tint_leak_bg0_px <= (black100_bright_px / 20u));
    if (!pass) {
        std::fprintf(
            stderr,
            "[像素断言失败] %s | bounds=(%d,%d)-(%d,%d) | fg_bg0=%zu | black100_bright=%zu | "
            "bg0_exact=%zu | bg50_half=%zu | both=%zu (%.1f%%) | tint_leak_bg0=%zu | R均值(bd=%.1f, 0%%=%.1f, 50%%=%.1f, 100%%=%.1f)\n",
            region_name, x0, y0, x1, y1, fg_bg0_px, black100_bright_px,
            bg0_zero_diff_px, bg50_half_match_px, exact_bg0_and_half50, ratio, tint_leak_bg0_px,
            avg_bd, avg_0, avg_50, avg_100);
        return false;
    }

    std::printf(
        "[像素断言 PASS] %s | fg_bg0=%zu px | 亮格纯黑面板内=%zu px | 0%%零差+50%%半黑精确命中=%zu px (%.1f%%) | "
        "R均值: 底板=%.1f -> 0%%=%.1f (差0) -> 50%%=%.1f -> 100%%=%.1f\n",
        region_name, fg_bg0_px, black100_bright_px, exact_bg0_and_half50, ratio,
        avg_bd, avg_0, avg_50, avg_100);
    return true;
}

} // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    std::error_code ec;
    fs::create_directories("build/preview_atlases", ec);

    IMGUI_CHECKVERSION();
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGuiIO& io       = ImGui::GetIO();
    io.IniFilename    = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;

    // 显式构建模拟宿主 4,638 字表（故意剔除 绫 U+7EEB / 纱 U+7EB1 / 佳 U+4F73 / 逼 U+903C / 犸 U+72B8，且自然不含 4 字节 𫚉 U+2B689）
    // 以实测验证 "冰羽绫纱"、"自由之翼刺𫚉"、"猛犸强袭虫"、"全场最佳 MVP"、"重型威胁逼近" 走 FallbackGlyphAtlas GDI 动态字库渲染绝不出 '?'!
    ImFontGlyphRangesBuilder sim_rb;
    for (const ImWchar* r = io.Fonts->GetGlyphRangesChineseSimplifiedCommon(); r && r[0] && r[1]; r += 2) {
        for (ImWchar cp = r[0]; cp <= r[1]; ++cp) {
            if (cp != 0x7EEBu && cp != 0x7EB1u && cp != 0x4F73u && cp != 0x903Cu && cp != 0x72B8u) {
                sim_rb.AddChar(cp);
            }
        }
    }
    static ImVector<ImWchar> s_sim_host_ranges;
    s_sim_host_ranges.clear();
    sim_rb.BuildRanges(&s_sim_host_ranges);

    ImFontConfig font_cfg{};
    font_cfg.FontNo = 0;
    ImFont* font = io.Fonts->AddFontFromFileTTF(
        "C:\\Windows\\Fonts\\msyh.ttc",
        24.0f,
        &font_cfg,
        s_sim_host_ranges.Data);
    if (!font) font = io.Fonts->AddFontDefault();

    unsigned char* font_px = nullptr;
    int font_w = 0, font_h = 0;
    io.Fonts->GetTexDataAsRGBA32(&font_px, &font_w, &font_h);
    const ImTextureID font_tex_id = MockCreateTextureRgba(
        font_px, static_cast<std::uint32_t>(font_w), static_cast<std::uint32_t>(font_h), nullptr);
    io.Fonts->SetTexID(font_tex_id);

    if (icefeather::render::HasHostGlyph(font, 0x7EEBu) ||
        icefeather::render::HasHostGlyph(font, 0x72B8u) ||
        icefeather::render::HasHostGlyph(font, 0x4F73u) ||
        icefeather::render::HasHostGlyph(font, 0x903Cu) ||
        icefeather::render::HasHostGlyph(font, 0x2B689u)) {
        std::fprintf(stderr, "[错误] 模拟宿主字库应故意缺失 '绫/犸/佳/逼/𫚉'!\n");
        ImGui::DestroyContext(ctx);
        return 1;
    }

    icefeather::render::D3D12TexManager fb_tex_mgr{};
    fb_tex_mgr.Initialize();
    fb_tex_mgr.SetExternalTextureUploader(MockCreateTextureRgba, nullptr, nullptr);
    (void)fb_tex_mgr.PrewarmStaticFallbackGlyphs();
    (void)fb_tex_mgr.PrewarmFallbackGlyphsUtf8(
        "冰羽绫纱 自由之翼刺𫚉 AMW-20 尖峰 猛犸强袭虫 全场最佳 重型威胁逼近 "
        "雪村千绘莉超级无敌战术补给前辈CommanderZero 铝热弹 冲击弹 铁蒺藜 战地医疗支援背包",
        nullptr, font);
    if (!fb_tex_mgr.FlushFallbackGlyphAtlas(nullptr) ||
        fb_tex_mgr.GetFallbackGlyphAtlas1024() == ImTextureID{0}) {
        std::fprintf(stderr, "[错误] FallbackGlyphAtlas1024 离屏预热上传失败!\n");
        fb_tex_mgr.Shutdown();
        ImGui::DestroyContext(ctx);
        return 1;
    }

    // 优先加载可选的无损原生图标图集 native_icons1024 (RCDATA 201)，无外部 blob 时自动使用内嵌矢量回退解码
    std::vector<std::uint8_t> native_rgba, equip_rgba(1024u * 1024u * 4u, 0u);
    bool native_loaded = LoadDeflateFileToRgba("src/render/res_blobs/native_icons1024_rgba.deflate",
                                               icefeather::textures::lossless_rc::kRawBytes_native_icons1024,
                                               icefeather::textures::lossless_rc::kCrc32_native_icons1024,
                                               native_rgba);
    if (!native_loaded) {
        native_rgba.assign(1024u * 1024u * 4u, 0u);
        native_loaded = icefeather::textures::DecodeNativeIconsFallback1024RGBA(native_rgba.data(), false);
        if (native_loaded) {
            std::printf("[提示] 未找到可选资源 src/render/res_blobs/native_icons1024_rgba.deflate，已自动使用内嵌回退图集。\n");
        }
    }
    if (!native_loaded ||
        !icefeather::textures::DecodeEquipmentAtlas1024RGBA(equip_rgba.data(), false)) {
        std::fprintf(stderr, "[错误] 无法加载极简透明版 native_icons1024 / equipment1024 图集!\n");
        fb_tex_mgr.Shutdown();
        ImGui::DestroyContext(ctx);
        return 1;
    }

    // 合成与真实 D3D12 管线完全同构的多级 Lanczos-3 (1024->512) + Lanczos-2 (512->256) Mipmap
    std::uint32_t nat_w1 = 0u, nat_h1 = 0u, nat_w2 = 0u, nat_h2 = 0u;
    const auto native_m1_px = DownsampleRgba2x2Lanczos(native_rgba, 1024u, 1024u, 3, nat_w1, nat_h1);
    const auto native_m2_px = DownsampleRgba2x2Lanczos(native_m1_px, nat_w1, nat_h1, 2, nat_w2, nat_h2);

    std::uint32_t eq_w1 = 0u, eq_h1 = 0u;
    const auto equip_m1_px = DownsampleRgba2x2Lanczos(equip_rgba, 1024u, 1024u, 3, eq_w1, eq_h1);

    AtlasMipIdSet mips{};
    mips.native_m0 = MockCreateTextureRgba(native_rgba.data(), 1024u, 1024u, nullptr);
    mips.native_m1 = MockCreateTextureRgba(native_m1_px.data(), nat_w1, nat_h1, nullptr);
    mips.native_m2 = MockCreateTextureRgba(native_m2_px.data(), nat_w2, nat_h2, nullptr);
    mips.equip_m0  = MockCreateTextureRgba(equip_rgba.data(), 1024u, 1024u, nullptr);
    mips.equip_m1  = MockCreateTextureRgba(equip_m1_px.data(), eq_w1, eq_h1, nullptr);

    icefeather::ui::SquadHudTextures sq_tex{};
    sq_tex.native_icons_atlas_1024 = mips.native_m0;
    sq_tex.native_icons_atlas_mip1 = mips.native_m1;
    sq_tex.native_icons_atlas_mip2 = mips.native_m2;
    sq_tex.equipment_atlas_1024    = mips.equip_m0;
    sq_tex.equipment_atlas_mip1    = mips.equip_m1;

    icefeather::KillAndMarkersHudTextures km_tex{};
    km_tex.equipment_atlas_1024    = mips.equip_m0;
    km_tex.equipment_atlas_mip1    = mips.equip_m1;
    km_tex.native_icons_atlas_1024 = mips.native_m0;
    km_tex.native_icons_atlas_mip1 = mips.native_m1;
    km_tex.native_icons_atlas_mip2 = mips.native_m2;

    // 极简透明版默认基线配置：双 HUD 背景默认 0% 完全透明无背景，前景文字/图标 100% 清晰锐利
    icefeather::Settings cfg_bg0{};
    cfg_bg0.squad.bg_opacity_pct        = 0.0f;
    cfg_bg0.squad.bg_opacity            = 0.0f;
    cfg_bg0.squad.font_opacity_pct      = 100.0f;
    cfg_bg0.squad.text_opacity          = 1.0f;
    cfg_bg0.kill.opacity_pct            = 0.0f;
    cfg_bg0.kill.bg_opacity             = 0.0f;
    cfg_bg0.kill.text_opacity_pct       = 100.0f;
    cfg_bg0.kill.text_opacity           = 1.0f;
    cfg_bg0.kill.show_mvp               = true;
    cfg_bg0.master.mod_proximity        = true;
    cfg_bg0.proximity.enabled           = true;
    cfg_bg0.proximity.show_urgent_banner = true;
    cfg_bg0.proximity.alert_distance_m  = 20.0f;
    cfg_bg0.empty.enabled               = true;
    cfg_bg0.empty.show_teammate_empty   = true;
    cfg_bg0.empty.minimap_enabled       = true;
    cfg_bg0.empty.minimap_max_distance_m = 50.0f;
    cfg_bg0.empty.show_all_own_gear     = true;
    cfg_bg0.empty.screen_marker_enabled = true;

    icefeather::Settings cfg_bg50 = cfg_bg0;
    cfg_bg50.squad.bg_opacity_pct = 50.0f;
    cfg_bg50.squad.bg_opacity     = 0.50f;
    cfg_bg50.kill.opacity_pct     = 50.0f;
    cfg_bg50.kill.bg_opacity      = 0.50f;

    icefeather::Settings cfg_bg100 = cfg_bg0;
    cfg_bg100.squad.bg_opacity_pct = 100.0f;
    cfg_bg100.squad.bg_opacity     = 1.00f;
    cfg_bg100.kill.opacity_pct     = 100.0f;
    cfg_bg100.kill.bg_opacity      = 1.00f;

    const auto snap_1p      = Build1PCompactSnapshot();
    const auto snap_4p      = Build4PFullSnapshot();
    const auto snap_test    = Build4PTestNoticeSnapshot();
    const auto snap_tab_map = Build4PTabMinimapAndGearSnapshot();
    const auto snap_text200 = Build4PText200NativeIconsSnapshot();

    bool ok = true;
    ok = ok && VerifyQScanTwoFrameMovement(io, sq_tex, 1920, 1080);

    std::vector<std::uint8_t> fb_bg0, fb_bg50, fb_bg100;
    RasterizeTelemetry tel_bg0{}, tel_bg50{}, tel_bg100{};

    // 1. 0% 全透明 · 4P 满编（全屏亮雪白/深暗棋盘底）
    ok = ok && RenderScenarioToFiles(
        io, sq_tex, km_tex, mips, snap_4p, cfg_bg0, 1920, 1080,
        "极简4P_0pct全透明高对比棋盘_1080p",
        "build/preview_atlases/minimal_4p_bg0_contrast_1080p.png",
        "",
        "",
        "build/preview_atlases/minimal_crop_bg0_kill.png",
        "build/preview_atlases/minimal_crop_bg0_squad.png",
        "",
        &fb_bg0,
        &tel_bg0);

    // 2. 50% 半透明纯黑底 · 4P 满编（同棋盘底对照）
    ok = ok && RenderScenarioToFiles(
        io, sq_tex, km_tex, mips, snap_4p, cfg_bg50, 1920, 1080,
        "极简4P_50pct半透明黑底_1080p",
        "build/preview_atlases/minimal_4p_bg50_1080p.png",
        "",
        "",
        "build/preview_atlases/minimal_crop_bg50_kill.png",
        "build/preview_atlases/minimal_crop_bg50_squad.png",
        "",
        &fb_bg50,
        &tel_bg50);

    // 3. 100% 纯黑不透明底 · 4P 满编（同棋盘底对照）
    ok = ok && RenderScenarioToFiles(
        io, sq_tex, km_tex, mips, snap_4p, cfg_bg100, 1920, 1080,
        "极简4P_100pct纯黑不透明底_1080p",
        "build/preview_atlases/minimal_4p_bg100_1080p.png",
        "",
        "",
        "build/preview_atlases/minimal_crop_bg100_kill.png",
        "build/preview_atlases/minimal_crop_bg100_squad.png",
        "",
        &fb_bg100,
        &tel_bg100);

    // 内置 C++ 像素硬断言：验证小队与击杀两套 HUD 的 0% 零差异全透明 / 50% 半黑 / 100% 纯黑 (0,0,0)
    if (ok) {
        std::vector<std::uint8_t> fb_backdrop;
        FillCombatBackdrop(fb_backdrop, 1920, 1080, nullptr);
        ok = ok && VerifyBgOpacityPixelLadderRegion(
            "小队HUD (Squad)", 1920, 1080, tel_bg100.squad_bounds, fb_backdrop, fb_bg0, fb_bg50, fb_bg100);
        ok = ok && VerifyBgOpacityPixelLadderRegion(
            "击杀HUD (Kill)", 1920, 1080, tel_bg100.kill_bounds, fb_backdrop, fb_bg0, fb_bg50, fb_bg100);
    }

    // 4. 0% 全透明 + 200% 最大字号 + LV.150/87/64/42(阵亡) + 超长中文名
    {
        icefeather::Settings cfg_text200 = cfg_bg0;
        cfg_text200.squad.text_size_pct = 200.0f;
        cfg_text200.squad.text_scale    = 2.0f;
        ok = ok && RenderScenarioToFiles(
            io, sq_tex, km_tex, mips, snap_text200, cfg_text200, 1920, 1080,
            "极简4P_0pct全透明_200pct超大文字与原生图标_1080p",
            "build/preview_atlases/minimal_4p_bg0_text200_1080p.png",
            "",
            "",
            "",
            "build/preview_atlases/minimal_crop_bg0_text200_squad.png");
    }

    // 5. 0% 全透明 · 1P 单人紧凑实战模式
    ok = ok && RenderScenarioToFiles(
        io, sq_tex, km_tex, mips, snap_1p, cfg_bg0, 1920, 1080,
        "极简1P单人实战_0pct全透明_1080p",
        "build/preview_atlases/minimal_1p_bg0_1080p.png",
        "",
        "",
        "build/preview_atlases/minimal_crop_1p_bg0_kill.png",
        "build/preview_atlases/minimal_crop_1p_bg0_squad.png");

    // 6. 极简重甲 10 杀播报 + MVP 横幅 + 紧迫重甲横幅 + QScan (0% 与 50% 对照)
    ok = ok && RenderScenarioToFiles(
        io, sq_tex, km_tex, mips, snap_test, cfg_bg0, 1920, 1080,
        "极简4P重甲播报与MVP_0pct全透明_1080p",
        "build/preview_atlases/minimal_4p_notice_mvp_bg0_1080p.png",
        "",
        "",
        "",
        "");

    ok = ok && RenderScenarioToFiles(
        io, sq_tex, km_tex, mips, snap_test, cfg_bg50, 1920, 1080,
        "极简4P重甲播报与MVP_50pct半黑底_1080p",
        "build/preview_atlases/minimal_4p_notice_mvp_bg50_1080p.png",
        "",
        "",
        "",
        "");

    // 7. 0% 全透明 · Tab 小地图 50m 红标 + 3D 掉落/空弹装备标
    ok = ok && RenderScenarioToFiles(
        io, sq_tex, km_tex, mips, snap_tab_map, cfg_bg0, 1920, 1080,
        "极简4P_Tab小地图50m红标与3D装备_0pct_1080p",
        "build/preview_atlases/minimal_4p_tab_minimap_bg0_1080p.png",
        "",
        "",
        "",
        "",
        "build/preview_atlases/minimal_crop_tab_minimap.png");

    // 8. 0% 全透明 · 16:10 (1280x800) 4P 自适应对照
    ok = ok && RenderScenarioToFiles(
        io, sq_tex, km_tex, mips, snap_4p, cfg_bg0, 1280, 800,
        "极简4P_0pct全透明_16x10_1280x800",
        "build/preview_atlases/minimal_4p_bg0_1280x800.png",
        "",
        "",
        "",
        "");

    fb_tex_mgr.Shutdown();
    ImGui::DestroyContext(ctx);
    if (!ok) {
        return 1;
    }
    std::printf(">>> 极简透明版全部 19 张离线高清预览 PNG 与像素透明度硬断言 100%% PASS (build/preview_atlases/)!\n");
    return 0;
}
