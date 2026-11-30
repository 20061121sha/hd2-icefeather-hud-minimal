# Icefeather HUD Minimal (C++20 Transparent Edition)

**冰羽绫纱整合包 — 无背景极简透明版 (C++20 原生零 Lua 源码仓)**

[English](#english) | [简体中文](#简体中文)

---

## English

### Overview

**Icefeather HUD Minimal** is a native C++20 HUD overlay & tactical telemetry suite designed for **Helldivers 2 (Build `b26568081`)**. The Minimal Transparent Edition removes all opaque card textures, character portraits, and decorative artwork in favor of a clean, crisp, ultra-low-overhead tactical HUD with **0% default background opacity** and full **`0% ~ 100%` opacity sliders** for both card backgrounds and HUD typography.

This repository is a **self-contained C++20 source release**:
- **Zero standalone binary files**: No `.dll`, `.exe`, `.deflate`, `.wav`, or `.png` payloads are checked into the repository. (For self-contained offline fallback operation, `src/audio/embedded_sfx.hpp` embeds ~149 KB of C++ byte arrays for 3 short tactical PCM chimes and `src/render/embedded_hud_textures.hpp` embeds C++ micro-mesh geometry tables.)
- **Zero prerequisite loader coupling**: Integrates with any compatible Win64 C++20 plugin host solely through clean, open-source abstract C ABI headers ([`include/host_plugin_api.hpp`](include/host_plugin_api.hpp) and [`include/host_setting_meta.hpp`](include/host_setting_meta.hpp)).
- **Built-in offline fallbacks**: Retains full `RawInflateBuffer` decompression and `DecodeNativeIconsFallback1024RGBA` + micro-mesh (`ColorRectRun` / `AlphaRectRun`) fallback rendering so every module compiles and runs cleanly even without optional `.deflate` resource blobs.

### Key Features

- **Minimal Transparent Aesthetics (`0% ~ 100%` Opacity Control)**:
  - Default `0%` background opacity for zero visual clutter on any bright or dark biome; smoothly adjustable from `0%` (pure transparent) through `50%` (translucent black) to `100%` (solid black), alongside independent font opacity (`0% ~ 100%`) and text scaling.
- **Tactical HUD Modules**:
  - **Squad HUD (`src/ui/squad_hud.*`)**: Real-time 4-player vitals, shields, stamina, stims, grenades, primary/secondary/support ammo & heat gauges, backpack charges, stratagem cooldowns, and QScan on-screen enemy health tags.
  - **Kill & Markers HUD (`src/ui/kill_and_markers_hud.*`)**: Vertical team kill breakdown, heavy enemy breakdown matrix, dual MVP badges & 10-second post-mission banner, heavy proximity warning cards, empty support weapon screen/minimap markers, and tactical toasts.
  - **Vanilla HUD Hider (`src/modules/vanilla_hud_hider.*`)**: Closed-loop hiding of overlapping vanilla HUD widgets with fail-safe automatic restoration on pause menus, ship bridge, loading screens, unload, or draw-feedback timeout.
  - **Tactical Actions (`src/modules/tactical_actions.*`)**: Eagle rearm suggestion/automation, smart supply pack prompts, proximity alert audio worker, and QScan filtering.
- **Lightweight D3D12 Texture Pipeline (`src/render/d3d12_tex_manager.*`)**:
  - Pure abstract `HostD3D12ContextProvider` (external device, standard COM Direct `ID3D12CommandQueue`, shader-visible CBV/SRV/UAV `ID3D12DescriptorHeap`, and `alloc_srv_fn` / `free_srv_fn` callbacks) plus `SetExternalTextureUploader` for headless/offscreen rendering.
  - Ultra-lean **5/6 SRV slot budget** across 3 managed atlas slots (`NativeIconsAtlas1024` Mip0..2 + `EquipmentAtlas1024` Mip0..1 + optional `FallbackGlyphAtlas1024`), with IEC 61966-2-1 linear-light premultiplied **Lanczos-3 / Lanczos-2 Mipmaps**, **Slot-0 font descriptor guard**, **8-batch Fence retirement ledger**, **Zone B 40-slot 8px-aligned dynamic Stingray icon atlas**, and **GDI dynamic fallback glyph atlas** (supporting BMP & UTF-16 surrogate pairs).
- **Lock-Free Cross-Thread Architecture**:
  - `SnapshotTripleBuffer` decouples the logic thread (`OnFrameTick`) from the render thread (`OnHudDraw`), paired with a 0.000 ms idle-skip probe (`OnHudHasWork`) and a 4-slot SeqLock draw-feedback channel.
  - `src/core/safe_mem.hpp` provides double-slot RCU optional external memory guard binding plus built-in Win32 SEH/VEH/`ReadProcessMemory`/`VirtualQuery` protection and PE `TimeDateStamp` build verification (`0x6AF322C1`).

### Repository Structure

```text
.
├── include/
│   ├── host_plugin_api.hpp          # Generic open-source C ABI host lifecycle, HUD & D3D12 provider contract
│   └── host_setting_meta.hpp        # Generic setting UI metadata & display-info extension contract
├── src/
│   ├── main.cpp                     # Plugin entry (HostPluginQueryV1), triple-buffer scheduler & hot-reload
│   ├── mod_assets.rc                # Win32 VERSIONINFO + conditional #ifdef ICEFEATHER_EMBED_RCDATA_BLOBS
│   ├── audio/                       # Embedded short PCM chimes (~149 KB C++ arrays), CRC32 & raw DEFLATE inflate
│   ├── config/                      # 8-page settings model, INI persistence & abstract host registration
│   ├── core/                        # safe_mem, shared_types, offsets, entity_catalog, hud_spec_constants
│   ├── modules/                     # vanilla_hud_hider, tactical_actions
│   ├── readers/                     # squad_reader, equipment_reader, world_enemies_reader, native_icon_dl
│   ├── render/                      # d3d12_tex_manager, stingray_icon_loader, hud_draw_helpers, icon tables
│   └── ui/                          # squad_hud, kill_and_markers_hud
├── tests/
│   ├── test_vanilla_hud_hider.cpp   # Vanilla HUD hider state-machine, menu/unload restore & fault-injection tests
│   ├── test_readers.cpp             # Mock-world SOA reader verification, fuzzing & RCU memory-guard tests
│   ├── test_ui_headless.cpp         # Dear ImGui 10,000-frame headless stress, opacity & stack-leak tests
│   └── render_offscreen_preview.cpp # Multi-scene CPU rasterizer & pixel-assertion preview harness
├── third_party/imgui/               # Upstream Dear ImGui v1.91.8 (MIT License, IMGUI_USE_WCHAR32 enabled)
├── build.py                         # Generic C++20 build & unit-test driver (Zig / Clang auto-discovery)
├── tools_generate_minimal_assets.py # Optional 1024x1024 native icon atlas builder from user-extracted PNGs
├── LICENSE                          # MIT License (for original C++20 source in this repository)
├── THIRD_PARTY_NOTICES.md           # Full upstream notices & licenses (Dear ImGui, DRIVER HUD, HD2Runtime)
└── README.md
```

### Abstract Host Interface & Dear ImGui ABI Alignment

To host this plugin in any Win64 C++20 runtime, resolve the single exported symbol `HostPluginQueryV1` and pass a populated `HostPluginApiV1` table ([`include/host_plugin_api.hpp`](include/host_plugin_api.hpp)):

- **Lifecycle & Settings**: `GetModuleBase`, `AllocStateBuffer`/`FreeStateBuffer`, `Log`/`LogFmt`, and `Register{Bool,Float,Int}Setting` / `RegisterButtonAction` (optionally extended via `HostPluginApiV1Extended` in [`include/host_setting_meta.hpp`](include/host_setting_meta.hpp)).
- **Overlay Callbacks**: `RegisterHudCallback` / `UnregisterHudCallback` (consuming `HostHudCallbackDescV1` with `has_work_fn` & `draw_fn`) and `IsOverlayMenuVisible` for automatic menu avoidance.
- **D3D12 Context Provider (`HostD3D12ContextProvider`)**: Optional `query_context_fn`, `alloc_srv_fn`, and `free_srv_fn` callbacks supplying a standard COM `ID3D12Device*`, Direct `ID3D12CommandQueue*`, and shader-visible CBV/SRV/UAV `ID3D12DescriptorHeap*`. When omitted (e.g., headless tests), `D3D12TexManager` automatically falls back to micro-mesh rendering or `SetExternalTextureUploader`.
- **Host ABI & Dear ImGui Layout Contract**:
  - Architecture / ABI: **Win64 x86_64** (`HOST_CALL` = `__cdecl`), 64-bit `ImTextureID`, 16-bit `ImDrawIdx`.
  - Dear ImGui Layout: Any host passing `ImDrawList*` into `HostHudDrawFn` **MUST** use an ABI-compatible **Dear ImGui v1.91.8** layout with **`IMGUI_USE_WCHAR32`** enabled (`sizeof(ImWchar) == 4`, `sizeof(ImDrawList) == 216`, `alignof(ImDrawList) == 8`; statically asserted by `build.py`).
  - Shared Allocator: Because `ImDrawList` internal vectors may grow across the host/plugin DLL boundary, both host and plugin **MUST** configure Dear ImGui's allocator (`ImGui::SetAllocatorFunctions`) to use the Win32 shared process heap (`GetProcessHeap()` / `HeapAlloc` / `HeapFree`).

### Building & Testing

**Core Build & Test Requirements**:
- Windows x64 (or cross-targeting `x86_64-windows-gnu`)
- Python 3.9+ (standard library only for `build.py`)
- [Zig 0.14+](https://ziglang.org/) (`zig` on `PATH` or `ZIG_EXE=/path/to/zig.exe`) **or** Clang/LLVM (`clang++` on `PATH` or `CXX=/path/to/clang++`, targeting `x86_64-windows-gnu`)

```bash
# 1. Strict C++20 compile check (-Wall -Wextra -Werror) for all src/ files + Win64 ABI guard
python build.py check

# 2. Build and run all pure C++20 unit tests (hider, readers/fuzz, headless UI + preview compile check)
python build.py test-all

# 3. Build / run a single unit test (optional --no-run, --debug, or -- <test_args>)
python build.py test tests/test_vanilla_hud_hider.cpp

# 4. Build the standalone x64 plugin DLL (build/icefeather_hud_suite.dll)
python build.py plugin
```

#### Optional RCDATA Resource Compilation

`src/mod_assets.rc` guards its optional binary `RCDATA` entries (`201`, `204`, `205`) behind `#ifdef ICEFEATHER_EMBED_RCDATA_BLOBS`:
- **Default pure-source build**: Compiles `VERSIONINFO` cleanly with zero `.deflate` files required; at runtime, `D3D12TexManager` uses `DecodeNativeIconsFallback1024RGBA` and built-in micro-mesh/chime fallbacks.
- **Optional full-atlas build** (requires **Python 3.10+**, `numpy`, and `Pillow` for `tools_generate_minimal_assets.py`): Supply your own extracted game icon PNGs to `python tools_generate_minimal_assets.py --assets-dir <dir>` (or set `ICEFEATHER_ASSETS_DIR`) to generate `src/render/res_blobs/native_icons1024_rgba.deflate`, place optional audio blobs in `src/audio/res_blobs/`, and run `python build.py plugin --embed-blobs` (fails immediately if any blob or resource compiler is missing).

---

## 简体中文

### 项目简介

**冰羽绫纱整合包 — 无背景极简透明版**是一套面向 **Helldivers 2（Build `b26568081`）** 的原生 C++20 HUD 与战术遥测源码套件。极简透明版彻底去除了厚重卡片底图、立绘与角色头像，默认采用 **0% 纯透明无背景**风格，并支持卡片背景与文字 **`0% ~ 100%` 丝滑透明度调节**，兼顾极限视野清晰度与零 Lua 原生性能。

本仓库为**独立可编译的开源 C++20 源码发布版本**：
- **零独立二进制载荷文件**：不包含任何 `.dll`、`.exe`、`.deflate`、`.wav`、`.png` 独立二进制资源或外部打包产物。（为保障纯源码构建的离线自足回退，[`src/audio/embedded_sfx.hpp`](src/audio/embedded_sfx.hpp) 内嵌约 `149 KB` 的 3 段短战术提示音 C++ 字节数组，[`src/render/embedded_hud_textures.hpp`](src/render/embedded_hud_textures.hpp) 内嵌纯 C++ 微网格几何表。）
- **零前置加载器耦合**：仅依赖仓库内自建的纯抽象通用 C ABI 接口头文件 [`include/host_plugin_api.hpp`](include/host_plugin_api.hpp) 与 [`include/host_setting_meta.hpp`](include/host_setting_meta.hpp)，不绑定任何特定私有加载器实现。
- **内置无资源回退**：完整保留 `RawInflateBuffer` 解压能力与 `DecodeNativeIconsFallback1024RGBA` + 微网格（`ColorRectRun` / `AlphaRectRun`）回退渲染路径，不依赖 `.deflate` 载荷即可直接编译与运行单元测试。

### 核心特性

- **无背景极简透明视觉（`0% ~ 100%` 透明调节）**：
  - 默认 `0%` 背景透明度，雪地/暗夜高对比场景零遮挡；支持 `0%`（纯透明）~ `50%`（半透纯黑）~ `100%`（纯黑）平滑调节与字体透明度、缩放独立控制。
- **核心功能模块**：
  - **小队战术 HUD (`src/ui/squad_hud.*`)**：实时展示 4 人血量、护盾、体力、治疗针、投掷物、三槽武器弹药/热量、背包充能、战备冷却及 QScan 屏幕敌人状态标签。
  - **击杀与雷达标记 HUD (`src/ui/kill_and_markers_hud.*`)**：竖排小队击杀明细、全敌种重甲矩阵、双 MVP 徽章与 10 秒结算横幅、重甲逼近告警、空弹支援武器屏幕/小地图雷达与战术吐司。
  - **原版 HUD 闭环隐藏器 (`src/modules/vanilla_hud_hider.*`)**：结合渲染回传反馈精确隐藏冲突的原版 HUD 节点，在 ESC 暂停菜单、舰桥、加载界面、卸载或渲染超时时自动 100% 还原。
  - **战术辅助动作 (`src/modules/tactical_actions.*`)**：飞鹰自动重装建议、智能补给提示、重甲/Boss 近距警报音频线程与 QScan 过滤。
- **轻量 D3D12 原生纹理管线 (`src/render/d3d12_tex_manager.*`)**：
  - 通过抽象 `HostD3D12ContextProvider` 接收标准 COM `ID3D12Device*`、Direct `ID3D12CommandQueue*`、着色器可见 `ID3D12DescriptorHeap*` 及描述符分配/释放回调，同时提供 `SetExternalTextureUploader` 供离屏预览与单元测试使用。
  - 仅占 **5/6 个 SRV 槽位**（3 个图集槽位：`NativeIconsAtlas1024` Mip0..2 + `EquipmentAtlas1024` Mip0..1 + 可选 `FallbackGlyphAtlas1024`），内置线性光预乘 **Lanczos-3 / Lanczos-2 多级 Mipmap**、**0 号字体槽位硬件守卫**、**8 槽 Fence 延迟退役账本**、**Zone B 40 槽 8px 对齐动态图标图集**及 **GDI 动态缺字图集**（支持 BMP 与 UTF-16 代理对）。
- **无锁跨线程与异常隔离底座**：
  - 通过 `SnapshotTripleBuffer` 将逻辑采集线程（`OnFrameTick`）与渲染线程（`OnHudDraw`）彻底解耦，配合 `OnHudHasWork` 0.000 ms 空闲跳过探针与 4 槽 SeqLock 绘制反馈通道。
  - `src/core/safe_mem.hpp` 内置双槽 RCU 外部内存守卫挂载接口、Win32 SEH/VEH/`ReadProcessMemory`/`VirtualQuery` 保护与 PE `TimeDateStamp` (`0x6AF322C1`) 构建版本锁。

### 抽象宿主接口与 ImGui ABI 对齐要求

1. **宿主接口**：插件唯一导出符号为 `HostPluginQueryV1`（定义于 [`include/host_plugin_api.hpp`](include/host_plugin_api.hpp)）。宿主实现 `HostPluginApiV1`（以及可选的 `HostPluginApiV1Extended` 与 `HostD3D12ContextProvider`）即可驱动插件生命周期、设置注册、HUD 绘制回调与热重载。
2. **Dear ImGui ABI 与进程堆对齐要求**：
   - 宿主与插件均须为 **Win64 x86_64**（`HOST_CALL` = `__cdecl`）；
   - 向 `HostHudDrawFn` 传入 `ImDrawList*` 的宿主须使用布局同构的 **Dear ImGui v1.91.8** 并启用 **`IMGUI_USE_WCHAR32`**（`sizeof(ImWchar) == 4`，`sizeof(ImDrawList) == 216`，由 `build.py` 编译期 `static_assert` 锁死校验）；
   - 因 `ImDrawList` 内部缓冲可能跨 DLL 边界扩容，宿主与插件双方均须将 ImGui 分配器（`ImGui::SetAllocatorFunctions`）绑定至共享 Win32 进程默认堆 **`GetProcessHeap()`**。
3. **资源脚本条件编译**：[`src/mod_assets.rc`](src/mod_assets.rc) 中的 `RCDATA` 201/204/205 条目由 `#ifdef ICEFEATHER_EMBED_RCDATA_BLOBS` 条件保护：
   - **默认纯源码构建**：无需 `.deflate` 文件，`build.py plugin` 仅编译 `VERSIONINFO`，运行期自动启用内建矢量/微网格回退。
   - **可选全图集构建**（`tools_generate_minimal_assets.py` 需 **Python 3.10+**、`numpy` 与 `Pillow`，默认纯源码编译与单测不依赖这些包）：本地自提取高清 PNG 后运行 `python tools_generate_minimal_assets.py --assets-dir <你的解包纹理目录>` 生成 `.deflate` 载荷，再执行 `python build.py plugin --embed-blobs`（缺少任一载荷或 RC 编译器将直接报错退出）。

### 编译与测试

确保环境已安装 Python 3.9+ 与 Zig 0.14+（`PATH` 或设置 `ZIG_EXE`）或 Clang/LLVM（`PATH` 或设置 `CXX`，默认 `-target x86_64-windows-gnu`）：

```bash
# 全源码 C++20 严格编译检查 (-Wall -Wextra -Werror) + Win64 ABI 静态断言校验
python build.py check

# 编译并运行全部离线 C++20 单元测试（原版HUD隐藏器 / 读取器与Fuzz / 无头UI压力测试）
python build.py test-all

# 编译并运行单个单元测试（支持 --no-run / --debug / -- <测试参数>）
python build.py test tests/test_ui_headless.cpp

# 编译独立的 x64 插件 DLL (build/icefeather_hud_suite.dll)
python build.py plugin
```

---

## License & Third-Party Notices / 开源许可与第三方致谢

- **Original Code in This Repository / 本仓原创代码**：本仓库内的原创 C++20 源码、构建脚本与文档采用 **MIT License** 开源（详见 [`LICENSE`](LICENSE)）。
- **Third-Party Notices / 上游归属与第三方许可**：详见 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)，完整保留以下上游项目的归属与许可声明：
  - **Dear ImGui v1.91.8** — Copyright (c) 2014–2025 **Omar Cornut** (<https://github.com/ocornut/imgui>, MIT License)，纯净源码位于 [`third_party/imgui/`](third_party/imgui/)。
  - **DRIVER HUD** — Copyright (c) 2026 **FireScallion** (MIT License)，部分字段语义、实体标识与 HUD 布局契约参考并保留 MIT 许可声明。
  - **HD2Runtime** — Copyright (c) 2026 **SkyeShade** (<https://github.com/SkyeShade/HD2Runtime>)，部分游戏数据结构与实体目录研究致谢。
