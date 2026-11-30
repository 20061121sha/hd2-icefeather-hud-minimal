// ============================================================================
// 冰羽绫纱整合包 无背景极简透明版 (C++20 原生极速版 - Build b26568081)
// 文件: src/render/d3d12_tex_manager.cpp
// 模块: 真 D3D12 原生高清 1024 图集上传管线 + Zone B 动态热载 + 离线微网格双保险实现
//
// 核心安全与性能准则:
//   1. 抽象宿主 D3D12 上下文上传管线 (HostD3D12ContextProvider):
//      - 通过外部注入的 HostD3D12ContextProvider 获取 ID3D12Device / ID3D12CommandQueue /
//        SHADER_VISIBLE SRV 堆及描述符分配释放回调，零特定加载器模块耦合、零内存特征码扫描；
//      - 内置 0 号字体槽位硬件守卫与堆身份/范围见证，防止覆写宿主 0 号字体描述符槽位；
//      - 纯 COM 虚表调用上传 1024x1024 原生图标主图集 (RCDATA 201, Mip0..2 = 3 SRV) 与
//        1024x1024 194 款无损装备图集 (Mip0..1 = 2 SRV)，叠加可选 1024x1024 动态缺字图集 (1 SRV)，
//        总 SRV 仅占 5/6 槽，零 d3d12.dll / gdi32.dll 外部符号静态导入！
//   2. Present 渲染线程 100% 零堆分配:
//      - 解码临时缓冲区通过 VirtualAlloc 按 1024x1024 最小工作区分配并在上传后立即 VirtualFree，常驻堆增量 0；
//      - 渲染路径全程零动态内存分配。
//   3. 外部上传回调与离线无头测试微网格回退:
//      - 支持 SetExternalTextureUploader 注入自定义 RGBA 纹理回调；
//      - 当未挂载 GPU 环境时，回退使用 embedded_hud_textures.hpp 的补给彩色游程与装备 Alpha 游程微网格。
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>

#include "render/d3d12_tex_manager.hpp"

#include "core/safe_mem.hpp"
#include "ui/kill_and_markers_hud.hpp"
#include "ui/squad_hud.hpp"

#if __has_include("render/embedded_hud_textures.hpp")
#include "render/embedded_hud_textures.hpp"
#define IF_TEXMGR_HAS_EMBEDDED_TEXTURES 1
#else
#define IF_TEXMGR_HAS_EMBEDDED_TEXTURES 0
#endif

#if __has_include("render/lossless_atlas_rc.hpp")
#include "render/lossless_atlas_rc.hpp"
#define IF_TEXMGR_HAS_LOSSLESS_RC 1
#else
#define IF_TEXMGR_HAS_LOSSLESS_RC 0
#endif

#if __has_include("render/native_icon_atlas_table.hpp")
#include "render/native_icon_atlas_table.hpp"
#define IF_TEXMGR_HAS_NATIVE_ATLAS_TABLE 1
#else
#define IF_TEXMGR_HAS_NATIVE_ATLAS_TABLE 0
#endif

#if __has_include("render/stingray_icon_loader.hpp")
#include "render/stingray_icon_loader.hpp"
#define IF_TEXMGR_HAS_STINGRAY_ICON_LOADER 1
#else
#define IF_TEXMGR_HAS_STINGRAY_ICON_LOADER 0
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace icefeather::render {

#if IF_TEXMGR_HAS_EMBEDDED_TEXTURES
static_assert(sizeof(textures::ColorRectRun) == sizeof(BakedMicroRect),
              "ColorRectRun 与 BakedMicroRect 必须保持 8 字节同构布局");
#endif

namespace {

// 全局最近一个已就绪 GPU 图集的管理器实例指针（使局部实例 g_tex_manager 与静态方法透明共享纹理句柄）
std::atomic<const D3D12TexManager*> g_active_gpu_owner{nullptr};
// 记录已构造的 D3D12TexManager::Instance() 单例地址，避免在 Shutdown()/atexit 期间误触发单例构造
std::atomic<const D3D12TexManager*> g_singleton_instance_ptr{nullptr};
// 仅当 RCDATA 201 (native_icons1024) 无损资源解包失败并退回兜底合成图集时，记录该降级图集的 ImTextureID 底层句柄；
// 正常无损图集或离线单元测试 mock 句柄均为 0 或不匹配，确保 IsNativeIconsZoneAUsable 精准过滤空白 Zone A。
std::atomic<std::uint64_t> g_degraded_native_icons1024_tex_id{0u};

// 内联 D3D12 核心接口 GUID，彻底消除对 dxguid.lib / d3d12.dll 导入表的链接依赖，并支持 QueryInterface 硬身份校验
constexpr GUID kIidD3D12Device              = {0x189819f1u, 0x1db6u, 0x4b57u, {0xbeu, 0x54u, 0x18u, 0x21u, 0x33u, 0x9bu, 0x85u, 0xf7u}};
constexpr GUID kIidD3D12CommandQueue        = {0x0ec870a6u, 0x5d7eu, 0x4c22u, {0x8cu, 0xfcu, 0x5bu, 0xaau, 0xe0u, 0x76u, 0x16u, 0xedu}};
constexpr GUID kIidD3D12DescriptorHeap      = {0x8efb471du, 0x616cu, 0x4f49u, {0x90u, 0xf7u, 0x12u, 0x7bu, 0xb7u, 0x63u, 0xfau, 0x51u}};
constexpr GUID kIidD3D12Resource            = {0x696442beu, 0xa72eu, 0x4059u, {0xbcu, 0x79u, 0x5bu, 0x5cu, 0x98u, 0x04u, 0x0fu, 0xadu}};
constexpr GUID kIidD3D12CommandAllocator    = {0x6102dee4u, 0xaf59u, 0x4b09u, {0xb9u, 0x99u, 0xb4u, 0x4du, 0x73u, 0xf0u, 0x9bu, 0x24u}};
constexpr GUID kIidD3D12GraphicsCommandList = {0x5b160d0fu, 0xac1bu, 0x4185u, {0x8bu, 0xa8u, 0xb3u, 0xaeu, 0x42u, 0xa5u, 0xa4u, 0x55u}};
constexpr GUID kIidD3D12Fence               = {0x0a753dcfu, 0xc4d8u, 0x4b91u, {0xadu, 0xf6u, 0xbeu, 0x5au, 0x60u, 0xd9u, 0x5au, 0x76u}};
// IDXGISwapChain GUID: 用于 100% 反向拦截误填的 SwapChain3 指针
constexpr GUID kIidDxgiSwapChain            = {0x310d36a0u, 0xd2e7u, 0x4c0au, {0xaau, 0x04u, 0x6au, 0x9du, 0x23u, 0xb8u, 0x88u, 0x6au}};

// 最近一次通过真身验证的宿主三元组缓存（避免稳态帧重复校验）
std::uintptr_t g_verified_dev_ptr  = 0u;
std::uintptr_t g_verified_q_ptr    = 0u;
std::uintptr_t g_verified_heap_ptr = 0u;

// 在防崩护盾内通过 IUnknown::QueryInterface 严格核验 COM 指针真实接口类型
[[nodiscard]] bool VerifyComInterfaceGuid(std::uintptr_t raw_ptr, const GUID& expected_iid) noexcept {
    if (raw_ptr == 0u) {
        return false;
    }
    std::uintptr_t vtbl = 0u;
    std::uintptr_t qi_fn = 0u;
    if (!safe_mem::SafeReadPtr(raw_ptr, vtbl) ||
        !safe_mem::SafeReadPtr(vtbl, qi_fn) ||
        !safe_mem::detail::IsExecutableCodeAddress(qi_fn)) {
        return false;
    }
    bool verified = false;
    (void)safe_mem::SafeInvokeVoid([&]() noexcept {
        auto* unk = reinterpret_cast<IUnknown*>(raw_ptr);
        void* queried = nullptr;
        if (SUCCEEDED(unk->QueryInterface(expected_iid, &queried)) && queried != nullptr) {
            static_cast<IUnknown*>(queried)->Release();
            verified = true;
        }
    }, "texmgr_verify_com_iid");
    return verified;
}

// 严格核验候选命令队列指针：
//   1. 绝不允许等于 Device / DescriptorHeap / SwapChain3，且若 QueryInterface(IDXGISwapChain) 成功则立即拒绝；
//   2. 若为原生 ID3D12CommandQueue，校验 Type == DIRECT；
//   3. 若为宿主自定义代理包装队列 (QueryInterface 返回 E_NOINTERFACE)，
//      核验其虚表槽 #10 (+0x50 ExecuteCommandLists) 与 #14 (+0x70 Signal) 均为有效可执行代码地址后安全放行！
[[nodiscard]] bool VerifyDirectCommandQueue(
    std::uintptr_t raw_ptr,
    std::uintptr_t swapchain_ptr = 0u,
    std::uintptr_t dev_ptr = 0u,
    std::uintptr_t heap_ptr = 0u) noexcept {
    if (raw_ptr == 0u || raw_ptr == swapchain_ptr || raw_ptr == dev_ptr || raw_ptr == heap_ptr) {
        return false;
    }
    std::uintptr_t vtbl    = 0u;
    std::uintptr_t qi_fn   = 0u;
    std::uintptr_t exec_fn = 0u;
    std::uintptr_t sig_fn  = 0u;
    if (!safe_mem::SafeReadPtr(raw_ptr, vtbl) ||
        !safe_mem::SafeReadPtr(vtbl + 0x00u, qi_fn) ||
        !safe_mem::SafeReadPtr(vtbl + 0x50u, exec_fn) ||
        !safe_mem::SafeReadPtr(vtbl + 0x70u, sig_fn) ||
        !safe_mem::detail::IsExecutableCodeAddress(qi_fn) ||
        !safe_mem::detail::IsExecutableCodeAddress(exec_fn) ||
        !safe_mem::detail::IsExecutableCodeAddress(sig_fn)) {
        return false;
    }

    bool rejected_other_com = false;
    bool verified_native_q  = false;
    (void)safe_mem::SafeInvokeVoid([&]() noexcept {
        auto* unk = reinterpret_cast<IUnknown*>(raw_ptr);
        void* sc_obj = nullptr;
        if (SUCCEEDED(unk->QueryInterface(kIidDxgiSwapChain, &sc_obj)) && sc_obj != nullptr) {
            static_cast<IUnknown*>(sc_obj)->Release();
            rejected_other_com = true;
            return;
        }
        void* dev_obj = nullptr;
        if (SUCCEEDED(unk->QueryInterface(kIidD3D12Device, &dev_obj)) && dev_obj != nullptr) {
            static_cast<IUnknown*>(dev_obj)->Release();
            rejected_other_com = true;
            return;
        }
        void* heap_obj = nullptr;
        if (SUCCEEDED(unk->QueryInterface(kIidD3D12DescriptorHeap, &heap_obj)) && heap_obj != nullptr) {
            static_cast<IUnknown*>(heap_obj)->Release();
            rejected_other_com = true;
            return;
        }
        void* q_obj = nullptr;
        const HRESULT hr = unk->QueryInterface(kIidD3D12CommandQueue, &q_obj);
        if (SUCCEEDED(hr) && q_obj != nullptr) {
            auto* q = static_cast<ID3D12CommandQueue*>(q_obj);
            const D3D12_COMMAND_QUEUE_DESC desc = q->GetDesc();
            if (desc.Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
                verified_native_q = true;
            } else {
                rejected_other_com = true;
            }
            q->Release();
        }
    }, "texmgr_verify_cmd_queue");

    if (rejected_other_com) {
        return false;
    }
    return verified_native_q;
}

// D3D12 Tier 1/2 Shader-Visible CBV_SRV_UAV 描述符堆规范上限（1,000,000 槽位）
inline constexpr UINT kMaxReasonableSrvHeapDescriptors = 1000000u;

// 核验候选指针确为 SHADER_VISIBLE 的 CBV_SRV_UAV 描述符堆（自动排除 RTV / DSV 堆）
[[nodiscard]] bool VerifyShaderVisibleSrvHeap(std::uintptr_t raw_ptr) noexcept {
    if (!VerifyComInterfaceGuid(raw_ptr, kIidD3D12DescriptorHeap)) {
        return false;
    }
    bool is_srv_visible = false;
    (void)safe_mem::SafeInvokeVoid([&]() noexcept {
        auto* heap = reinterpret_cast<ID3D12DescriptorHeap*>(raw_ptr);
        const D3D12_DESCRIPTOR_HEAP_DESC desc = heap->GetDesc();
        is_srv_visible =
            (desc.Type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) &&
            ((desc.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) != 0);
    }, "texmgr_verify_srv_heap_desc");
    return is_srv_visible;
}

// 兼容 ImTextureID 为整数或指针类型的无警告转换工具
[[nodiscard]] inline ImTextureID GpuPtrToImTexId(std::uint64_t gpu_ptr) noexcept {
    if constexpr (std::is_pointer_v<ImTextureID>) {
        return reinterpret_cast<ImTextureID>(static_cast<std::uintptr_t>(gpu_ptr));
    } else {
        return static_cast<ImTextureID>(gpu_ptr);
    }
}

[[nodiscard]] inline std::uint64_t ImTexIdToGpuPtr(ImTextureID tex_id) noexcept {
    if constexpr (std::is_pointer_v<ImTextureID>) {
        return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(tex_id));
    } else {
        return static_cast<std::uint64_t>(tex_id);
    }
}

inline void RecordNativeIconsZoneAUsability(ImTextureID tex_id, bool from_rc_lossless) noexcept {
    const std::uint64_t raw = ImTexIdToGpuPtr(tex_id);
    if (raw == 0u) {
        return;
    }
    if (from_rc_lossless) {
        g_degraded_native_icons1024_tex_id.store(0u, std::memory_order_release);
    } else {
        g_degraded_native_icons1024_tex_id.store(raw, std::memory_order_release);
    }
}

inline void ClearDegradedNativeIconsIfMatches(ImTextureID tex_id) noexcept {
    const std::uint64_t raw = ImTexIdToGpuPtr(tex_id);
    if (raw == 0u) {
        return;
    }
    std::uint64_t expected = raw;
    (void)g_degraded_native_icons1024_tex_id.compare_exchange_strong(
        expected, 0u, std::memory_order_acq_rel, std::memory_order_acquire);
}

// 轻量级 COM 引用计数 RAII 守卫
template <typename ComT>
class ScopedComPtr {
public:
    ScopedComPtr() noexcept = default;
    ~ScopedComPtr() noexcept { Reset(); }

    ScopedComPtr(const ScopedComPtr&) = delete;
    ScopedComPtr& operator=(const ScopedComPtr&) = delete;

    void Reset(ComT* next = nullptr) noexcept {
        if (ptr_ != nullptr) {
            ptr_->Release();
        }
        ptr_ = next;
    }

    [[nodiscard]] ComT* Get() const noexcept { return ptr_; }
    [[nodiscard]] ComT* operator->() const noexcept { return ptr_; }
    [[nodiscard]] explicit operator bool() const noexcept { return ptr_ != nullptr; }
    [[nodiscard]] void** PutVoid() noexcept {
        Reset();
        return reinterpret_cast<void**>(&ptr_);
    }
    [[nodiscard]] ComT* Detach() noexcept {
        ComT* out = ptr_;
        ptr_      = nullptr;
        return out;
    }

private:
    ComT* ptr_{nullptr};
};

// 诊断告警输出（仅在极端 GPU 队列超时/拒绝不安全强拆时触发，绝不在稳态渲染帧调用）
void LogD3D12DiagnosticWarn(const char* msg) noexcept {
    if (msg != nullptr) {
        ::OutputDebugStringA(msg);
    }
}

// 在防崩护盾内检测 ID3D12Device 是否已发生 Device Removed（设备移除后 GPU 已停机，可安全释放资源）
[[nodiscard]] bool IsDeviceRemoved(ID3D12Device* device) noexcept {
    if (!device) {
        return false;
    }
    bool removed = false;
    (void)safe_mem::SafeInvokeVoid([&]() noexcept {
        removed = (device->GetDeviceRemovedReason() != S_OK);
    }, "texmgr_dev_removed_check");
    return removed;
}

enum class FenceWaitStatus : std::uint8_t {
    Pending       = 0,
    Completed     = 1,
    DeviceRemoved = 2,
};

// 等待或查询指定 Fence 状态：严格区分 Completed / Pending / DeviceRemoved (UINT64_MAX)
// 绝不将 TDR 设备移除返回的 UINT64_MAX 当作正常上传完成！
[[nodiscard]] FenceWaitStatus QueryOrWaitForFenceStatus(
    ID3D12Fence* fence,
    UINT64 target_val,
    DWORD timeout_ms,
    ID3D12Device* optional_dev = nullptr) noexcept {
    if (optional_dev != nullptr && IsDeviceRemoved(optional_dev)) {
        return FenceWaitStatus::DeviceRemoved;
    }
    if (!fence) {
        return FenceWaitStatus::Pending;
    }
    UINT64 completed_val = 0u;
    if (!safe_mem::SafeInvokeVoid([&]() noexcept {
            completed_val = fence->GetCompletedValue();
        }, "texmgr_fence_get_val")) {
        return (optional_dev != nullptr && IsDeviceRemoved(optional_dev))
                   ? FenceWaitStatus::DeviceRemoved
                   : FenceWaitStatus::Pending;
    }
    if (completed_val == UINT64_MAX) {
        return FenceWaitStatus::DeviceRemoved;
    }
    if (completed_val >= target_val) {
        return (optional_dev != nullptr && IsDeviceRemoved(optional_dev))
                   ? FenceWaitStatus::DeviceRemoved
                   : FenceWaitStatus::Completed;
    }
    if (timeout_ms == 0u) {
        return FenceWaitStatus::Pending;
    }
    HANDLE ev = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (ev != nullptr) {
        bool event_armed = false;
        (void)safe_mem::SafeInvokeVoid([&]() noexcept {
            event_armed = SUCCEEDED(fence->SetEventOnCompletion(target_val, ev));
        }, "texmgr_fence_set_event");
        if (event_armed) {
            (void)::WaitForSingleObject(ev, timeout_ms);
        }
        ::CloseHandle(ev);
    }
    if (optional_dev != nullptr && IsDeviceRemoved(optional_dev)) {
        return FenceWaitStatus::DeviceRemoved;
    }
    completed_val = 0u;
    if (!safe_mem::SafeInvokeVoid([&]() noexcept {
            completed_val = fence->GetCompletedValue();
        }, "texmgr_fence_get_val_post")) {
        return (optional_dev != nullptr && IsDeviceRemoved(optional_dev))
                   ? FenceWaitStatus::DeviceRemoved
                   : FenceWaitStatus::Pending;
    }
    if (completed_val == UINT64_MAX) {
        return FenceWaitStatus::DeviceRemoved;
    }
    if (completed_val >= target_val) {
        return FenceWaitStatus::Completed;
    }
    return FenceWaitStatus::Pending;
}

// 等待指定 Fence 真正到达 target_val（仅用于排空释放等待：正常完成或设备已移除返回 true）
bool WaitForFenceValue(ID3D12Fence* fence, UINT64 target_val, DWORD timeout_ms) noexcept {
    const FenceWaitStatus st = QueryOrWaitForFenceStatus(fence, target_val, timeout_ms, nullptr);
    return (st == FenceWaitStatus::Completed) || (st == FenceWaitStatus::DeviceRemoved);
}

// 向真实命令队列提交新 Fence 并严格等待 GPU 排空（仅当真实排空完成或设备已移除时返回 true）
bool WaitForCommandQueueIdle(
    ID3D12Device* device,
    ID3D12CommandQueue* queue,
    DWORD timeout_ms = 1200u) noexcept {
    if (!device) {
        return false;
    }
    if (IsDeviceRemoved(device)) {
        return true;
    }
    if (!queue) {
        return false;
    }
    ScopedComPtr<ID3D12Fence> fence{};
    bool created = false;
    (void)safe_mem::SafeInvokeVoid([&]() noexcept {
        created = SUCCEEDED(device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, kIidD3D12Fence, fence.PutVoid())) &&
                  static_cast<bool>(fence);
    }, "texmgr_create_idle_fence");
    if (!created) {
        return IsDeviceRemoved(device);
    }
    constexpr UINT64 kTargetVal = 1u;
    bool signaled = false;
    (void)safe_mem::SafeInvokeVoid([&]() noexcept {
        signaled = SUCCEEDED(queue->Signal(fence.Get(), kTargetVal));
    }, "texmgr_signal_idle_fence");
    if (!signaled) {
        return IsDeviceRemoved(device);
    }
    return WaitForFenceValue(fence.Get(), kTargetVal, timeout_ms) || IsDeviceRemoved(device);
}

// 线性光预乘 Alpha 浮点中间像素（供可分离 Lanczos 环形行缓冲使用）
struct PremulRgbaFloat {
    float pr;
    float pg;
    float pb;
    float a;
};

// 精确 IEC 61966-2-1 sRGB [0..255] -> 线性光 [0.0f..1.0f] 查找表（零超越函数开销）
constexpr float kSrgbToLinearLut[256] = {
    0.000000000e+00f, 3.035269910e-04f, 6.070539821e-04f, 9.105809731e-04f, 1.214107964e-03f, 1.517634955e-03f, 1.821161946e-03f, 2.124688821e-03f,
    2.428215928e-03f, 2.731742803e-03f, 3.035269910e-03f, 3.346535843e-03f, 3.676507389e-03f, 4.024717025e-03f, 4.391442053e-03f, 4.776953254e-03f,
    5.181516521e-03f, 5.605391692e-03f, 6.048833020e-03f, 6.512090564e-03f, 6.995410193e-03f, 7.499032188e-03f, 8.023193106e-03f, 8.568125777e-03f,
    9.134058841e-03f, 9.721217677e-03f, 1.032982301e-02f, 1.096009370e-02f, 1.161224488e-02f, 1.228648797e-02f, 1.298303250e-02f, 1.370208338e-02f,
    1.444384363e-02f, 1.520851441e-02f, 1.599629410e-02f, 1.680737548e-02f, 1.764195412e-02f, 1.850022003e-02f, 1.938236132e-02f, 2.028856240e-02f,
    2.121900953e-02f, 2.217388526e-02f, 2.315336652e-02f, 2.415763214e-02f, 2.518685907e-02f, 2.624122240e-02f, 2.732089162e-02f, 2.842603996e-02f,
    2.955683507e-02f, 3.071344458e-02f, 3.189603239e-02f, 3.310476616e-02f, 3.433980793e-02f, 3.560131416e-02f, 3.688944876e-02f, 3.820437193e-02f,
    3.954623640e-02f, 4.091519862e-02f, 4.231141135e-02f, 4.373503104e-02f, 4.518620297e-02f, 4.666508734e-02f, 4.817182571e-02f, 4.970656708e-02f,
    5.126945674e-02f, 5.286064744e-02f, 5.448027700e-02f, 5.612849072e-02f, 5.780543014e-02f, 5.951123685e-02f, 6.124605238e-02f, 6.301001459e-02f,
    6.480326504e-02f, 6.662593782e-02f, 6.847816706e-02f, 7.036009431e-02f, 7.227185369e-02f, 7.421357185e-02f, 7.618538290e-02f, 7.818742096e-02f,
    8.021982014e-02f, 8.228270710e-02f, 8.437620848e-02f, 8.650045842e-02f, 8.865558356e-02f, 9.084171057e-02f, 9.305896610e-02f, 9.530746937e-02f,
    9.758734703e-02f, 9.989872575e-02f, 1.022417322e-01f, 1.046164855e-01f, 1.070231050e-01f, 1.094617099e-01f, 1.119324267e-01f, 1.144353747e-01f,
    1.169706658e-01f, 1.195384264e-01f, 1.221387759e-01f, 1.247718185e-01f, 1.274376810e-01f, 1.301364750e-01f, 1.328683197e-01f, 1.356333345e-01f,
    1.384316087e-01f, 1.412632912e-01f, 1.441284716e-01f, 1.470272690e-01f, 1.499597877e-01f, 1.529261470e-01f, 1.559264660e-01f, 1.589608341e-01f,
    1.620293707e-01f, 1.651321948e-01f, 1.682693958e-01f, 1.714411080e-01f, 1.746474057e-01f, 1.778884232e-01f, 1.811642498e-01f, 1.844749898e-01f,
    1.878207773e-01f, 1.912016869e-01f, 1.946178377e-01f, 1.980693191e-01f, 2.015562505e-01f, 2.050787359e-01f, 2.086368650e-01f, 2.122307569e-01f,
    2.158605009e-01f, 2.195262015e-01f, 2.232279629e-01f, 2.269658744e-01f, 2.307400554e-01f, 2.345505804e-01f, 2.383975685e-01f, 2.422811240e-01f,
    2.462013215e-01f, 2.501582801e-01f, 2.541520894e-01f, 2.581828535e-01f, 2.622506618e-01f, 2.663556039e-01f, 2.704977989e-01f, 2.746773064e-01f,
    2.788942754e-01f, 2.831487358e-01f, 2.874408364e-01f, 2.917706370e-01f, 2.961382568e-01f, 3.005437851e-01f, 3.049873114e-01f, 3.094689250e-01f,
    3.139887154e-01f, 3.185467720e-01f, 3.231432140e-01f, 3.277781010e-01f, 3.324515224e-01f, 3.371636271e-01f, 3.419144154e-01f, 3.467040658e-01f,
    3.515326083e-01f, 3.564001322e-01f, 3.613067865e-01f, 3.662526011e-01f, 3.712376952e-01f, 3.762621284e-01f, 3.813260198e-01f, 3.864294291e-01f,
    3.915724754e-01f, 3.967552185e-01f, 4.019777775e-01f, 4.072402120e-01f, 4.125426114e-01f, 4.178850651e-01f, 4.232676625e-01f, 4.286904931e-01f,
    4.341536462e-01f, 4.396571815e-01f, 4.452011883e-01f, 4.507857859e-01f, 4.564110339e-01f, 4.620769918e-01f, 4.677838087e-01f, 4.735314846e-01f,
    4.793201685e-01f, 4.851499498e-01f, 4.910208583e-01f, 4.969329834e-01f, 5.028864741e-01f, 5.088813305e-01f, 5.149176717e-01f, 5.209955573e-01f,
    5.271151066e-01f, 5.332763791e-01f, 5.394794941e-01f, 5.457244515e-01f, 5.520114303e-01f, 5.583403707e-01f, 5.647115111e-01f, 5.711248517e-01f,
    5.775804520e-01f, 5.840784311e-01f, 5.906188488e-01f, 5.972017646e-01f, 6.038273573e-01f, 6.104955673e-01f, 6.172065735e-01f, 6.239603758e-01f,
    6.307571530e-01f, 6.375968456e-01f, 6.444796920e-01f, 6.514056325e-01f, 6.583748460e-01f, 6.653872728e-01f, 6.724431515e-01f, 6.795424819e-01f,
    6.866853237e-01f, 6.938717365e-01f, 7.011018991e-01f, 7.083757520e-01f, 7.156934738e-01f, 7.230551243e-01f, 7.304607630e-01f, 7.379103899e-01f,
    7.454041839e-01f, 7.529422045e-01f, 7.605245113e-01f, 7.681511641e-01f, 7.758222222e-01f, 7.835378051e-01f, 7.912979126e-01f, 7.991027236e-01f,
    8.069522381e-01f, 8.148465753e-01f, 8.227857351e-01f, 8.307698965e-01f, 8.387989998e-01f, 8.468732238e-01f, 8.549926281e-01f, 8.631572127e-01f,
    8.713670969e-01f, 8.796223998e-01f, 8.879231215e-01f, 8.962693810e-01f, 9.046611786e-01f, 9.130986333e-01f, 9.215818644e-01f, 9.301108718e-01f,
    9.386857152e-01f, 9.473065138e-01f, 9.559733272e-01f, 9.646862745e-01f, 9.734452963e-01f, 9.822505713e-01f, 9.911020994e-01f, 1.000000000e+00f,
};

// 精确 IEC 61966-2-1 线性光 -> sRGB [0..255] 四舍五入跳变阈值表（对应 sRGB = (k + 0.5) / 255.0，8 步二分零误差转换）
constexpr float kLinearToSrgbThresholds[255] = {
    1.517634955e-04f, 4.552904866e-04f, 7.588174776e-04f, 1.062344410e-03f, 1.365871402e-03f, 1.669398393e-03f, 1.972925384e-03f, 2.276452491e-03f,
    2.579979366e-03f, 2.883506240e-03f, 3.188300878e-03f, 3.509259317e-03f, 3.848314984e-03f, 4.205747973e-03f, 4.581832793e-03f, 4.976837430e-03f,
    5.391024053e-03f, 5.824650638e-03f, 6.277969573e-03f, 6.751227658e-03f, 7.244668435e-03f, 7.758530322e-03f, 8.293048479e-03f, 8.848452941e-03f,
    9.424970485e-03f, 1.002282556e-02f, 1.064223703e-02f, 1.128342096e-02f, 1.194659248e-02f, 1.263196021e-02f, 1.333973184e-02f, 1.407011226e-02f,
    1.482330263e-02f, 1.559950318e-02f, 1.639891043e-02f, 1.722171530e-02f, 1.806811430e-02f, 1.893829368e-02f, 1.983244345e-02f, 2.075074427e-02f,
    2.169338241e-02f, 2.266053855e-02f, 2.365238965e-02f, 2.466911450e-02f, 2.571088821e-02f, 2.677788213e-02f, 2.787026949e-02f, 2.898821980e-02f,
    3.013190255e-02f, 3.130147979e-02f, 3.249712288e-02f, 3.371898830e-02f, 3.496724367e-02f, 3.624204546e-02f, 3.754355386e-02f, 3.887192532e-02f,
    4.022732005e-02f, 4.160988703e-02f, 4.301978648e-02f, 4.445716366e-02f, 4.592217132e-02f, 4.741496220e-02f, 4.893568531e-02f, 5.048448592e-02f,
    5.206150562e-02f, 5.366689712e-02f, 5.530080199e-02f, 5.696336180e-02f, 5.865471810e-02f, 6.037501246e-02f, 6.212438270e-02f, 6.390297413e-02f,
    6.571091712e-02f, 6.754834950e-02f, 6.941541284e-02f, 7.131223381e-02f, 7.323895395e-02f, 7.519570738e-02f, 7.718261331e-02f, 7.919982076e-02f,
    8.124744147e-02f, 8.332562447e-02f, 8.543448895e-02f, 8.757415414e-02f, 8.974476904e-02f, 9.194643795e-02f, 9.417930245e-02f, 9.644347429e-02f,
    9.873909503e-02f, 1.010662690e-01f, 1.034251302e-01f, 1.058158055e-01f, 1.082383990e-01f, 1.106930450e-01f, 1.131798625e-01f, 1.156989709e-01f,
    1.182504818e-01f, 1.208345219e-01f, 1.234512031e-01f, 1.261006445e-01f, 1.287829578e-01f, 1.314982623e-01f, 1.342466772e-01f, 1.370283067e-01f,
    1.398432702e-01f, 1.426916867e-01f, 1.455736607e-01f, 1.484893113e-01f, 1.514387280e-01f, 1.544220597e-01f, 1.574393809e-01f, 1.604908258e-01f,
    1.635764986e-01f, 1.666964889e-01f, 1.698509306e-01f, 1.730399132e-01f, 1.762635708e-01f, 1.795219779e-01f, 1.828152537e-01f, 1.861435026e-01f,
    1.895068288e-01f, 1.929053515e-01f, 1.963391453e-01f, 1.998083442e-01f, 2.033130378e-01f, 2.068533450e-01f, 2.104293406e-01f, 2.140411437e-01f,
    2.176888436e-01f, 2.213725597e-01f, 2.250923961e-01f, 2.288484275e-01f, 2.326407582e-01f, 2.364695072e-01f, 2.403347790e-01f, 2.442366332e-01f,
    2.481752038e-01f, 2.521505654e-01f, 2.561628520e-01f, 2.602121234e-01f, 2.642984688e-01f, 2.684220374e-01f, 2.725828886e-01f, 2.767811120e-01f,
    2.810167968e-01f, 2.852900922e-01f, 2.896010280e-01f, 2.939497232e-01f, 2.983362973e-01f, 3.027608097e-01f, 3.072233498e-01f, 3.117240369e-01f,
    3.162629604e-01f, 3.208401799e-01f, 3.254558444e-01f, 3.301099837e-01f, 3.348027468e-01f, 3.395341635e-01f, 3.443043828e-01f, 3.491134644e-01f,
    3.539614975e-01f, 3.588485718e-01f, 3.637747765e-01f, 3.687402308e-01f, 3.737449646e-01f, 3.787891269e-01f, 3.838727772e-01f, 3.889960051e-01f,
    3.941588998e-01f, 3.993615210e-01f, 4.046040177e-01f, 4.098864198e-01f, 4.152088165e-01f, 4.205713570e-01f, 4.259740412e-01f, 4.314170182e-01f,
    4.369003475e-01f, 4.424241185e-01f, 4.479884207e-01f, 4.535933137e-01f, 4.592389166e-01f, 4.649252892e-01f, 4.706525207e-01f, 4.764207006e-01f,
    4.822299182e-01f, 4.880802333e-01f, 4.939717650e-01f, 4.999045432e-01f, 5.058786869e-01f, 5.118942857e-01f, 5.179514289e-01f, 5.240501165e-01f,
    5.301905274e-01f, 5.363727212e-01f, 5.425967574e-01f, 5.488626957e-01f, 5.551706553e-01f, 5.615206957e-01f, 5.679128766e-01f, 5.743473172e-01f,
    5.808241367e-01f, 5.873433352e-01f, 5.939049721e-01f, 6.005092263e-01f, 6.071560979e-01f, 6.138457060e-01f, 6.205781102e-01f, 6.273533702e-01f,
    6.341716051e-01f, 6.410328746e-01f, 6.479372382e-01f, 6.548848152e-01f, 6.618756652e-01f, 6.689097881e-01f, 6.759873629e-01f, 6.831084490e-01f,
    6.902731061e-01f, 6.974813342e-01f, 7.047333717e-01f, 7.120291591e-01f, 7.193688154e-01f, 7.267524600e-01f, 7.341800332e-01f, 7.416517735e-01f,
    7.491676807e-01f, 7.567278147e-01f, 7.643322945e-01f, 7.719811201e-01f, 7.796744108e-01f, 7.874122858e-01f, 7.951947451e-01f, 8.030219078e-01f,
    8.108938336e-01f, 8.188105226e-01f, 8.267722130e-01f, 8.347787857e-01f, 8.428304791e-01f, 8.509272933e-01f, 8.590692282e-01f, 8.672565222e-01f,
    8.754890561e-01f, 8.837670684e-01f, 8.920905590e-01f, 9.004595876e-01f, 9.088742137e-01f, 9.173345566e-01f, 9.258406162e-01f, 9.343925714e-01f,
    9.429903626e-01f, 9.516341686e-01f, 9.603240490e-01f, 9.690600038e-01f, 9.778421521e-01f, 9.866705537e-01f, 9.955452681e-01f,
};

[[nodiscard]] constexpr std::uint8_t LinearToSrgbU8(float lin) noexcept {
    if (!(lin > kLinearToSrgbThresholds[0])) {
        return 0u;
    }
    if (lin >= kLinearToSrgbThresholds[254]) {
        return 255u;
    }
    int lo = 0;
    int hi = 255;
    for (int step = 0; step < 8; ++step) {
        const int mid = (lo + hi) >> 1;
        if (lin >= kLinearToSrgbThresholds[mid - 1]) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return static_cast<std::uint8_t>(lo);
}

// D3D12 纹素中心严格对齐的 2x 降采样 Lanczos-3 (12-tap, a=3) 与 Lanczos-2 (8-tap, a=2) 精确归一化权重表：
// 目标像素 d 的中心对应源坐标系 s_center = 2*d + 0.5，偏移 k 满足 x = (k - 0.5) / 2，权重和严格为 1.0f
constexpr float kLanczos3Weights2x[12] = {
     0.00368914f,  0.01505614f, -0.03399863f, -0.06663732f,
     0.13550528f,  0.44638539f,  0.44638539f,  0.13550528f,
    -0.06663732f, -0.03399863f,  0.01505614f,  0.00368914f,
};

constexpr float kLanczos2Weights2x[8] = {
    -0.00886333f, -0.04194003f,  0.11650009f,  0.43430327f,
     0.43430327f,  0.11650009f, -0.04194003f, -0.00886333f,
};

// 高质量线性光 (Linear-Light IEC 61966-2-1) + Alpha 预乘保护 + 4x4 邻域防振铃钳制 Lanczos 2x 降采样器：
//   1. 采用 kTaps 行 L2 缓存驻留环形缓冲 (ring_buf 长度 >= kTaps * dst_w)，零永久堆分配；
//   2. RGB 先由 kSrgbToLinearLut 解码至物理线性光空间，再按预乘 Alpha 卷积、反预乘后经 LinearToSrgbU8 回编 sRGB，
//      彻底消除非线性 sRGB 降采样在二次元眼线/发丝/高反差线条边缘产生的伽马变暗（50/50 黑白精确输出 188 而非 128）；
//   3. 反预乘线性光结果严格钳制于源 4x4 有效像素最小/最大包络内，100% 根绝 Lanczos 过冲白边/黑边并阻断跨格串色！
template <int kTaps>
void DownsampleRgba2xLanczosPremul(
    const std::uint8_t* src_rgba,
    std::uint32_t src_w,
    std::uint32_t src_h,
    std::uint8_t* dst_bytes,
    std::uint32_t dst_row_pitch,
    std::uint32_t dst_w,
    std::uint32_t dst_h,
    const float (&weights)[kTaps],
    PremulRgbaFloat* ring_buf,
    const std::atomic<bool>* cancel_flag = nullptr) noexcept {
    if (!src_rgba || !dst_bytes || !ring_buf || src_w == 0u || src_h == 0u || dst_w == 0u || dst_h == 0u) {
        return;
    }

    constexpr int   kHalf      = kTaps / 2;
    constexpr float kInv255    = 1.0f / 255.0f;
    const int       i_src_w    = static_cast<int>(src_w);
    const int       i_src_h    = static_cast<int>(src_h);
    const std::size_t src_stride = static_cast<std::size_t>(src_w) * 4u;

    auto filter_horiz_row = [&](int sy, PremulRgbaFloat* out_row) noexcept {
        const std::uint8_t* srow = src_rgba + static_cast<std::size_t>(sy) * src_stride;
        for (std::uint32_t dx = 0u; dx < dst_w; ++dx) {
            const int base_x = static_cast<int>(dx) * 2;
            const int x_min  = base_x - (kHalf - 1);
            const int x_max  = base_x + kHalf;
            float pr = 0.0f;
            float pg = 0.0f;
            float pb = 0.0f;
            float pa = 0.0f;

            if (x_min >= 0 && x_max < i_src_w) {
                const std::uint8_t* p = srow + static_cast<std::size_t>(x_min) * 4u;
                for (int t = 0; t < kTaps; ++t) {
                    const float w  = weights[t];
                    const float af = static_cast<float>(p[3]) * kInv255;
                    const float wa = w * af;
                    pr += kSrgbToLinearLut[p[0]] * wa;
                    pg += kSrgbToLinearLut[p[1]] * wa;
                    pb += kSrgbToLinearLut[p[2]] * wa;
                    pa += wa;
                    p += 4;
                }
            } else {
                for (int t = 0; t < kTaps; ++t) {
                    const int sx = std::clamp(x_min + t, 0, i_src_w - 1);
                    const std::uint8_t* p = srow + static_cast<std::size_t>(sx) * 4u;
                    const float w  = weights[t];
                    const float af = static_cast<float>(p[3]) * kInv255;
                    const float wa = w * af;
                    pr += kSrgbToLinearLut[p[0]] * wa;
                    pg += kSrgbToLinearLut[p[1]] * wa;
                    pb += kSrgbToLinearLut[p[2]] * wa;
                    pa += wa;
                }
            }

            out_row[dx] = PremulRgbaFloat{pr, pg, pb, pa};
        }
    };

    int cached_sy[kTaps];
    for (int i = 0; i < kTaps; ++i) {
        cached_sy[i] = -1;
    }

    const PremulRgbaFloat* tap_rows[kTaps]{};
    for (std::uint32_t dy = 0u; dy < dst_h; ++dy) {
        if (cancel_flag != nullptr && (dy & 31u) == 0u && cancel_flag->load(std::memory_order_acquire)) {
            return;
        }
        const int base_y = static_cast<int>(dy) * 2;
        const int y_min  = base_y - (kHalf - 1);

        for (int t = 0; t < kTaps; ++t) {
            const int sy    = std::clamp(y_min + t, 0, i_src_h - 1);
            const int rslot = sy % kTaps;
            PremulRgbaFloat* rptr = ring_buf + static_cast<std::size_t>(rslot) * dst_w;
            if (cached_sy[rslot] != sy) {
                filter_horiz_row(sy, rptr);
                cached_sy[rslot] = sy;
            }
            tap_rows[t] = rptr;
        }

        const int ny_m1 = std::clamp(base_y - 1, 0, i_src_h - 1);
        const int ny_0  = std::clamp(base_y,     0, i_src_h - 1);
        const int ny_1  = std::clamp(base_y + 1, 0, i_src_h - 1);
        const int ny_2  = std::clamp(base_y + 2, 0, i_src_h - 1);
        const std::uint8_t* nb_rows[4] = {
            src_rgba + static_cast<std::size_t>(ny_m1) * src_stride,
            src_rgba + static_cast<std::size_t>(ny_0)  * src_stride,
            src_rgba + static_cast<std::size_t>(ny_1)  * src_stride,
            src_rgba + static_cast<std::size_t>(ny_2)  * src_stride,
        };
        std::uint8_t* dst_row = dst_bytes + static_cast<std::size_t>(dy) * dst_row_pitch;

        for (std::uint32_t dx = 0u; dx < dst_w; ++dx) {
            const int base_x = static_cast<int>(dx) * 2;
            const int nx[4] = {
                std::clamp(base_x - 1, 0, i_src_w - 1),
                std::clamp(base_x,     0, i_src_w - 1),
                std::clamp(base_x + 1, 0, i_src_w - 1),
                std::clamp(base_x + 2, 0, i_src_w - 1),
            };
            const std::uint8_t* p00 = nb_rows[1] + static_cast<std::size_t>(nx[1]) * 4u;
            const std::uint8_t* p10 = nb_rows[1] + static_cast<std::size_t>(nx[2]) * 4u;
            const std::uint8_t* p01 = nb_rows[2] + static_cast<std::size_t>(nx[1]) * 4u;
            const std::uint8_t* p11 = nb_rows[2] + static_cast<std::size_t>(nx[2]) * 4u;

            const std::uint32_t a0    = p00[3];
            const std::uint32_t a1    = p10[3];
            const std::uint32_t a2    = p01[3];
            const std::uint32_t a3    = p11[3];
            const std::uint32_t sum_a = a0 + a1 + a2 + a3;
            std::uint8_t*       out   = dst_row + static_cast<std::size_t>(dx) * 4u;

            if (sum_a == 0u) {
                // 中心 2x2 源足迹全透明：保持 alpha=0 并在线性光空间延续已外扩 RGB，杜绝双线性黑边与槽隙幽灵漏色
                const float lr = 0.25f * (kSrgbToLinearLut[p00[0]] + kSrgbToLinearLut[p10[0]] + kSrgbToLinearLut[p01[0]] + kSrgbToLinearLut[p11[0]]);
                const float lg = 0.25f * (kSrgbToLinearLut[p00[1]] + kSrgbToLinearLut[p10[1]] + kSrgbToLinearLut[p01[1]] + kSrgbToLinearLut[p11[1]]);
                const float lb = 0.25f * (kSrgbToLinearLut[p00[2]] + kSrgbToLinearLut[p10[2]] + kSrgbToLinearLut[p01[2]] + kSrgbToLinearLut[p11[2]]);
                out[0] = LinearToSrgbU8(lr);
                out[1] = LinearToSrgbU8(lg);
                out[2] = LinearToSrgbU8(lb);
                out[3] = 0u;
                continue;
            }

            // 统计局部 4x4 邻域内有效像素通道包络（利用 kSrgbToLinearLut 严格单调性直接做 uint8 极值）
            std::uint8_t min_r = 255u, min_g = 255u, min_b = 255u, min_a = 255u;
            std::uint8_t max_r = 0u,   max_g = 0u,   max_b = 0u,   max_a = 0u;
            for (int ry = 0; ry < 4; ++ry) {
                const std::uint8_t* rptr = nb_rows[ry];
                for (int rx = 0; rx < 4; ++rx) {
                    const std::uint8_t* px = rptr + static_cast<std::size_t>(nx[rx]) * 4u;
                    const std::uint8_t  pa_u8 = px[3];
                    if (pa_u8 < min_a) min_a = pa_u8;
                    if (pa_u8 > max_a) max_a = pa_u8;
                    if (pa_u8 > 0u) {
                        if (px[0] < min_r) min_r = px[0];
                        if (px[0] > max_r) max_r = px[0];
                        if (px[1] < min_g) min_g = px[1];
                        if (px[1] > max_g) max_g = px[1];
                        if (px[2] < min_b) min_b = px[2];
                        if (px[2] > max_b) max_b = px[2];
                    }
                }
            }

            float pr = 0.0f;
            float pg = 0.0f;
            float pb = 0.0f;
            float pa = 0.0f;
            for (int t = 0; t < kTaps; ++t) {
                const float w = weights[t];
                const PremulRgbaFloat& v = tap_rows[t][dx];
                pr += v.pr * w;
                pg += v.pg * w;
                pb += v.pb * w;
                pa += v.a  * w;
            }

            const float min_af    = static_cast<float>(min_a) * kInv255;
            const float max_af    = static_cast<float>(max_a) * kInv255;
            const float a_clamped = std::clamp(pa, min_af, max_af);
            out[3] = static_cast<std::uint8_t>(a_clamped * 255.0f + 0.5f);

            if (pa > 0.004f) {
                const float inv_a = 1.0f / pa;
                const float lr = std::clamp(pr * inv_a, kSrgbToLinearLut[min_r], kSrgbToLinearLut[max_r]);
                const float lg = std::clamp(pg * inv_a, kSrgbToLinearLut[min_g], kSrgbToLinearLut[max_g]);
                const float lb = std::clamp(pb * inv_a, kSrgbToLinearLut[min_b], kSrgbToLinearLut[max_b]);
                out[0] = LinearToSrgbU8(lr);
                out[1] = LinearToSrgbU8(lg);
                out[2] = LinearToSrgbU8(lb);
            } else {
                const float inv_sum_a = 1.0f / static_cast<float>(sum_a);
                const float fa0 = static_cast<float>(a0);
                const float fa1 = static_cast<float>(a1);
                const float fa2 = static_cast<float>(a2);
                const float fa3 = static_cast<float>(a3);
                const float lr = (kSrgbToLinearLut[p00[0]] * fa0 + kSrgbToLinearLut[p10[0]] * fa1 +
                                  kSrgbToLinearLut[p01[0]] * fa2 + kSrgbToLinearLut[p11[0]] * fa3) * inv_sum_a;
                const float lg = (kSrgbToLinearLut[p00[1]] * fa0 + kSrgbToLinearLut[p10[1]] * fa1 +
                                  kSrgbToLinearLut[p01[1]] * fa2 + kSrgbToLinearLut[p11[1]] * fa3) * inv_sum_a;
                const float lb = (kSrgbToLinearLut[p00[2]] * fa0 + kSrgbToLinearLut[p10[2]] * fa1 +
                                  kSrgbToLinearLut[p01[2]] * fa2 + kSrgbToLinearLut[p11[2]] * fa3) * inv_sum_a;
                out[0] = LinearToSrgbU8(lr);
                out[1] = LinearToSrgbU8(lg);
                out[2] = LinearToSrgbU8(lb);
            }
        }
    }
}

// 为已有 ID3D12Resource 的指定 Mip 级创建独立 MostDetailedMip SRV（零额外显存占用，突破宿主 MaxLOD=0 限制）
void CreateShaderResourceViewForMip(
    ID3D12Device* device,
    ID3D12Resource* tex_res,
    std::uint32_t total_mips,
    std::uint32_t most_detailed_mip,
    D3D12_CPU_DESCRIPTOR_HANDLE srv_cpu_handle) noexcept {
    if (!device || !tex_res || srv_cpu_handle.ptr == 0u || most_detailed_mip >= total_mips) {
        return;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc{};
    srv_desc.Format                        = DXGI_FORMAT_R8G8B8A8_UNORM;
    srv_desc.ViewDimension                 = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv_desc.Shader4ComponentMapping       = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv_desc.Texture2D.MostDetailedMip     = most_detailed_mip;
    srv_desc.Texture2D.MipLevels           = total_mips - most_detailed_mip;
    srv_desc.Texture2D.PlaneSlice          = 0u;
    srv_desc.Texture2D.ResourceMinLODClamp = 0.0f;
    device->CreateShaderResourceView(tex_res, &srv_desc, srv_cpu_handle);
}

// 极端无临时页回退：直接从 Mip 0 源像素在线性光空间按 (2^mip)x(2^mip) Alpha 加权盒滤波写入目标行（零 WC 内存回读）
void DownsampleRgbaPow2FromMip0Fallback(
    const std::uint8_t* mip0_rgba,
    std::uint32_t mip0_w,
    std::uint32_t mip0_h,
    std::uint32_t box_side,
    std::uint8_t* dst_bytes,
    std::uint32_t dst_row_pitch,
    std::uint32_t dst_w,
    std::uint32_t dst_h) noexcept {
    if (!mip0_rgba || !dst_bytes || mip0_w == 0u || mip0_h == 0u || box_side == 0u) {
        return;
    }
    const std::size_t   src_stride = static_cast<std::size_t>(mip0_w) * 4u;
    const std::uint32_t sample_cnt = box_side * box_side;
    const std::uint32_t half_cnt   = sample_cnt >> 1u;
    const float         inv_cnt    = 1.0f / static_cast<float>(sample_cnt);

    for (std::uint32_t y = 0u; y < dst_h; ++y) {
        std::uint8_t* dst_row = dst_bytes + static_cast<std::size_t>(y) * dst_row_pitch;
        for (std::uint32_t x = 0u; x < dst_w; ++x) {
            float         wr = 0.0f, wg = 0.0f, wb = 0.0f;
            float         ur = 0.0f, ug = 0.0f, ub = 0.0f;
            std::uint64_t sum_a = 0u;
            for (std::uint32_t dy = 0u; dy < box_side; ++dy) {
                const std::uint32_t sy  = std::min(y * box_side + dy, mip0_h - 1u);
                const std::uint8_t* row = mip0_rgba + static_cast<std::size_t>(sy) * src_stride;
                for (std::uint32_t dx = 0u; dx < box_side; ++dx) {
                    const std::uint32_t sx = std::min(x * box_side + dx, mip0_w - 1u);
                    const std::uint8_t* px = row + static_cast<std::size_t>(sx) * 4u;
                    const std::uint32_t a  = px[3];
                    const float         fa = static_cast<float>(a);
                    const float         lr = kSrgbToLinearLut[px[0]];
                    const float         lg = kSrgbToLinearLut[px[1]];
                    const float         lb = kSrgbToLinearLut[px[2]];
                    wr    += lr * fa;
                    wg    += lg * fa;
                    wb    += lb * fa;
                    sum_a += a;
                    ur    += lr;
                    ug    += lg;
                    ub    += lb;
                }
            }
            std::uint8_t* out = dst_row + static_cast<std::size_t>(x) * 4u;
            if (sum_a > 0u) {
                const float inv_a = 1.0f / static_cast<float>(sum_a);
                out[0] = LinearToSrgbU8(std::clamp(wr * inv_a, 0.0f, 1.0f));
                out[1] = LinearToSrgbU8(std::clamp(wg * inv_a, 0.0f, 1.0f));
                out[2] = LinearToSrgbU8(std::clamp(wb * inv_a, 0.0f, 1.0f));
                out[3] = static_cast<std::uint8_t>((sum_a + half_cnt) / sample_cnt);
            } else {
                out[0] = LinearToSrgbU8(std::clamp(ur * inv_cnt, 0.0f, 1.0f));
                out[1] = LinearToSrgbU8(std::clamp(ug * inv_cnt, 0.0f, 1.0f));
                out[2] = LinearToSrgbU8(std::clamp(ub * inv_cnt, 0.0f, 1.0f));
                out[3] = 0u;
            }
        }
    }
}

// 在已打开的共享 ID3D12GraphicsCommandList 上录制单张 RGBA8888 -> DEFAULT 2D 多级 Mipmap 纹理拷贝 + 状态屏障 + Mip0 SRV 创建，
// 返回新创建的 DEFAULT 纹理、临时 UPLOAD 缓冲区与实际 Mip 层数（UPLOAD 缓冲区须在命令队列 Fence 完成后方可 Release！）
bool StageTexture2DCopyOnCommandList(
    ID3D12Device* device,
    ID3D12GraphicsCommandList* cmd_list,
    const std::uint8_t* rgba_pixels,
    std::uint32_t width,
    std::uint32_t height,
    D3D12_CPU_DESCRIPTOR_HANDLE srv_cpu_handle,
    ID3D12Resource*& out_texture_resource,
    ID3D12Resource*& out_upload_buffer,
    std::uint32_t& out_mip_count) noexcept {
    out_texture_resource = nullptr;
    out_upload_buffer    = nullptr;
    out_mip_count        = 0u;
    if (!device || !cmd_list || !rgba_pixels || width == 0u || height == 0u || srv_cpu_handle.ptr == 0u) {
        return false;
    }

    // 对 >= 512x512 的高清图集生成 4 级高质量 Lanczos 预过滤金字塔 (Mip 0, 1, 2, 3)
    constexpr UINT16 kMaxAtlasMips = 4u;
    const UINT16 mip_count = (width >= 512u && height >= 512u) ? kMaxAtlasMips : 1u;

    std::uint32_t mip_w[kMaxAtlasMips]{};
    std::uint32_t mip_h[kMaxAtlasMips]{};
    UINT          row_bytes[kMaxAtlasMips]{};
    UINT          aligned_pitch[kMaxAtlasMips]{};
    UINT64        mip_offset[kMaxAtlasMips]{};

    UINT64 running_offset = 0u;
    for (UINT16 m = 0u; m < mip_count; ++m) {
        mip_w[m] = (m == 0u) ? width  : std::max(1u, mip_w[m - 1u] >> 1u);
        mip_h[m] = (m == 0u) ? height : std::max(1u, mip_h[m - 1u] >> 1u);
        row_bytes[m] = mip_w[m] * 4u;
        // D3D12 要求行步长严格按 256B 对齐 (D3D12_TEXTURE_DATA_PITCH_ALIGNMENT)
        aligned_pitch[m] = (row_bytes[m] + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u) &
                           ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);
        // D3D12 要求各 Mip 子资源起始偏移按 512B 对齐 (D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT)
        running_offset = (running_offset + static_cast<UINT64>(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT) - 1ull) &
                         ~(static_cast<UINT64>(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT) - 1ull);
        mip_offset[m]  = running_offset;
        running_offset += static_cast<UINT64>(aligned_pitch[m]) * static_cast<UINT64>(mip_h[m]);
    }
    const UINT64 upload_bytes = running_offset;

    // 1. 创建 GPU DEFAULT 堆 2D RGBA8 多级 Mip 纹理资源
    D3D12_HEAP_PROPERTIES default_heap{};
    default_heap.Type                 = D3D12_HEAP_TYPE_DEFAULT;
    default_heap.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    default_heap.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    default_heap.CreationNodeMask     = 1u;
    default_heap.VisibleNodeMask      = 1u;

    D3D12_RESOURCE_DESC tex_desc{};
    tex_desc.Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    tex_desc.Alignment          = 0u;
    tex_desc.Width              = width;
    tex_desc.Height             = height;
    tex_desc.DepthOrArraySize   = 1u;
    tex_desc.MipLevels          = mip_count;
    tex_desc.Format             = DXGI_FORMAT_R8G8B8A8_UNORM;
    tex_desc.SampleDesc.Count   = 1u;
    tex_desc.SampleDesc.Quality = 0u;
    tex_desc.Layout             = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    tex_desc.Flags              = D3D12_RESOURCE_FLAG_NONE;

    ScopedComPtr<ID3D12Resource> tex_res{};
    if (FAILED(device->CreateCommittedResource(
            &default_heap,
            D3D12_HEAP_FLAG_NONE,
            &tex_desc,
            D3D12_RESOURCE_STATE_COPY_DEST,
            nullptr,
            kIidD3D12Resource,
            tex_res.PutVoid())) ||
        !tex_res) {
        return false;
    }

    // 2. 创建临时 UPLOAD 堆线性缓冲区并写入全部 Mip 层像素
    D3D12_HEAP_PROPERTIES upload_heap{};
    upload_heap.Type                 = D3D12_HEAP_TYPE_UPLOAD;
    upload_heap.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    upload_heap.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    upload_heap.CreationNodeMask     = 1u;
    upload_heap.VisibleNodeMask      = 1u;

    D3D12_RESOURCE_DESC buf_desc{};
    buf_desc.Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER;
    buf_desc.Alignment          = 0u;
    buf_desc.Width              = upload_bytes;
    buf_desc.Height             = 1u;
    buf_desc.DepthOrArraySize   = 1u;
    buf_desc.MipLevels          = 1u;
    buf_desc.Format             = DXGI_FORMAT_UNKNOWN;
    buf_desc.SampleDesc.Count   = 1u;
    buf_desc.SampleDesc.Quality = 0u;
    buf_desc.Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    buf_desc.Flags              = D3D12_RESOURCE_FLAG_NONE;

    ScopedComPtr<ID3D12Resource> upload_buf{};
    if (FAILED(device->CreateCommittedResource(
            &upload_heap,
            D3D12_HEAP_FLAG_NONE,
            &buf_desc,
            D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr,
            kIidD3D12Resource,
            upload_buf.PutVoid())) ||
        !upload_buf) {
        return false;
    }

    void* mapped = nullptr;
    const D3D12_RANGE empty_read_range{0u, 0u};
    if (FAILED(upload_buf->Map(0u, &empty_read_range, &mapped)) || !mapped) {
        return false;
    }
    auto* dst_bytes = static_cast<std::uint8_t*>(mapped);

    // 写入 Mip 0
    {
        std::uint8_t* dst_mip0 = dst_bytes + mip_offset[0];
        if (aligned_pitch[0] == row_bytes[0]) {
            std::memcpy(dst_mip0, rgba_pixels, static_cast<std::size_t>(row_bytes[0]) * mip_h[0]);
        } else {
            for (std::uint32_t y = 0u; y < mip_h[0]; ++y) {
                std::memcpy(
                    dst_mip0 + static_cast<std::size_t>(y) * aligned_pitch[0],
                    rgba_pixels + static_cast<std::size_t>(y) * row_bytes[0],
                    row_bytes[0]);
            }
        }
    }

    // 生成并写入 Mip 1..3：使用一次性 VirtualAlloc Cached RAM 中转 + 12 行 L2 驻留 Lanczos 环形缓冲
    //   - Mip 0 -> Mip 1 采用 12-tap Lanczos-3 预乘保护下采样（保留锐利发丝/武器轮廓细线）；
    //   - Mip 1 -> Mip 2 与 Mip 2 -> Mip 3 采用 8-tap Lanczos-2 预乘保护下采样（锐利且严守图集外扩边距不串色）；
    //   - 全程避免回读慢速 UPLOAD WC 内存，且上传后立即 VirtualFree，常驻堆增量严格为 0！
    if (mip_count > 1u) {
        const std::size_t mip1_tight = static_cast<std::size_t>(row_bytes[1]) * mip_h[1];
        const std::size_t mip2_tight = (mip_count > 2u) ? (static_cast<std::size_t>(row_bytes[2]) * mip_h[2]) : 0u;
        const std::size_t ring_off   = (mip1_tight + mip2_tight + 15u) & ~static_cast<std::size_t>(15u);
        const std::size_t ring_bytes = 12u * static_cast<std::size_t>(mip_w[1]) * sizeof(PremulRgbaFloat);
        const std::size_t scratch_sz = ring_off + ring_bytes;
        auto* mip_ram = (scratch_sz > 0u)
                            ? static_cast<std::uint8_t*>(::VirtualAlloc(nullptr, scratch_sz, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE))
                            : nullptr;

        if (mip_ram != nullptr) {
            std::uint8_t*    ram_m1   = mip_ram;
            std::uint8_t*    ram_m2   = mip_ram + mip1_tight;
            auto*            ring_buf = reinterpret_cast<PremulRgbaFloat*>(mip_ram + ring_off);

            // Mip 0 -> Mip 1 (12-tap Lanczos-3 预乘保护)
            DownsampleRgba2xLanczosPremul<12>(
                rgba_pixels, mip_w[0], mip_h[0],
                ram_m1, row_bytes[1], mip_w[1], mip_h[1],
                kLanczos3Weights2x, ring_buf);
            {
                std::uint8_t* dst_m1 = dst_bytes + mip_offset[1];
                if (aligned_pitch[1] == row_bytes[1]) {
                    std::memcpy(dst_m1, ram_m1, mip1_tight);
                } else {
                    for (std::uint32_t y = 0u; y < mip_h[1]; ++y) {
                        std::memcpy(
                            dst_m1 + static_cast<std::size_t>(y) * aligned_pitch[1],
                            ram_m1 + static_cast<std::size_t>(y) * row_bytes[1],
                            row_bytes[1]);
                    }
                }
            }

            // Mip 1 -> Mip 2 (8-tap Lanczos-2 预乘保护)
            if (mip_count > 2u) {
                DownsampleRgba2xLanczosPremul<8>(
                    ram_m1, mip_w[1], mip_h[1],
                    ram_m2, row_bytes[2], mip_w[2], mip_h[2],
                    kLanczos2Weights2x, ring_buf);
                std::uint8_t* dst_m2 = dst_bytes + mip_offset[2];
                if (aligned_pitch[2] == row_bytes[2]) {
                    std::memcpy(dst_m2, ram_m2, mip2_tight);
                } else {
                    for (std::uint32_t y = 0u; y < mip_h[2]; ++y) {
                        std::memcpy(
                            dst_m2 + static_cast<std::size_t>(y) * aligned_pitch[2],
                            ram_m2 + static_cast<std::size_t>(y) * row_bytes[2],
                            row_bytes[2]);
                    }
                }
            }

            // Mip 2 -> Mip 3（最末层无需再回读，直接顺序写入 UPLOAD 缓冲区）
            if (mip_count > 3u) {
                DownsampleRgba2xLanczosPremul<8>(
                    ram_m2, mip_w[2], mip_h[2],
                    dst_bytes + mip_offset[3], aligned_pitch[3],
                    mip_w[3], mip_h[3],
                    kLanczos2Weights2x, ring_buf);
            }

            ::VirtualFree(mip_ram, 0, MEM_RELEASE);
        } else {
            for (UINT16 m = 1u; m < mip_count; ++m) {
                DownsampleRgbaPow2FromMip0Fallback(
                    rgba_pixels, mip_w[0], mip_h[0], 1u << m,
                    dst_bytes + mip_offset[m], aligned_pitch[m],
                    mip_w[m], mip_h[m]);
            }
        }
    }

    const D3D12_RANGE full_write_range{0u, static_cast<SIZE_T>(upload_bytes)};
    upload_buf->Unmap(0u, &full_write_range);

    // 3. 在共享命令列表上逐层录制 CopyTextureRegion + 单次全子资源状态转换屏障
    for (UINT16 m = 0u; m < mip_count; ++m) {
        D3D12_TEXTURE_COPY_LOCATION src_loc{};
        src_loc.pResource                          = upload_buf.Get();
        src_loc.Type                               = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src_loc.PlacedFootprint.Offset             = mip_offset[m];
        src_loc.PlacedFootprint.Footprint.Format   = DXGI_FORMAT_R8G8B8A8_UNORM;
        src_loc.PlacedFootprint.Footprint.Width    = mip_w[m];
        src_loc.PlacedFootprint.Footprint.Height   = mip_h[m];
        src_loc.PlacedFootprint.Footprint.Depth    = 1u;
        src_loc.PlacedFootprint.Footprint.RowPitch = aligned_pitch[m];

        D3D12_TEXTURE_COPY_LOCATION dst_loc{};
        dst_loc.pResource        = tex_res.Get();
        dst_loc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst_loc.SubresourceIndex = static_cast<UINT>(m);

        cmd_list->CopyTextureRegion(&dst_loc, 0u, 0u, 0u, &src_loc, nullptr);
    }

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Flags                  = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    barrier.Transition.pResource   = tex_res.Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    cmd_list->ResourceBarrier(1u, &barrier);

    // 4. 在宿主分配的空闲 CPU 描述符槽位上创建 Mip 0 主 ShaderResourceView
    CreateShaderResourceViewForMip(device, tex_res.Get(), mip_count, 0u, srv_cpu_handle);

    out_texture_resource = tex_res.Detach();
    out_upload_buffer    = upload_buf.Detach();
    out_mip_count        = mip_count;
    return true;
}

// 将后台线程预先完成解压与 Lanczos 降采样的多级 Mip 紧致 RGBA8 像素直接顺序拷贝至 D3D12 UPLOAD 缓冲：
// Present 线程零 deflate、零 CRC32、零 Lanczos 计算、零临时 VirtualAlloc，仅执行极速 memcpy + CopyTextureRegion！
bool StagePreparedMipChainOnCommandList(
    ID3D12Device* device,
    ID3D12GraphicsCommandList* cmd_list,
    const std::uint8_t* const* mip_ptrs,
    const std::uint32_t* mip_w,
    const std::uint32_t* mip_h,
    const std::uint32_t* mip_row_bytes,
    std::uint32_t mip_count_in,
    D3D12_CPU_DESCRIPTOR_HANDLE srv_cpu_handle,
    ID3D12Resource*& out_texture_resource,
    ID3D12Resource*& out_upload_buffer,
    std::uint32_t& out_mip_count) noexcept {
    out_texture_resource = nullptr;
    out_upload_buffer    = nullptr;
    out_mip_count        = 0u;
    constexpr UINT16 kMaxAtlasMips = 4u;
    if (!device || !cmd_list || !mip_ptrs || !mip_w || !mip_h || !mip_row_bytes ||
        mip_count_in == 0u || mip_count_in > kMaxAtlasMips || srv_cpu_handle.ptr == 0u) {
        return false;
    }
    const UINT16 mip_count = static_cast<UINT16>(mip_count_in);
    for (UINT16 m = 0u; m < mip_count; ++m) {
        if (!mip_ptrs[m] || mip_w[m] == 0u || mip_h[m] == 0u || mip_row_bytes[m] != mip_w[m] * 4u) {
            return false;
        }
    }

    UINT   aligned_pitch[kMaxAtlasMips]{};
    UINT64 mip_offset[kMaxAtlasMips]{};
    UINT64 running_offset = 0u;
    for (UINT16 m = 0u; m < mip_count; ++m) {
        aligned_pitch[m] = (mip_row_bytes[m] + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u) &
                           ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);
        running_offset = (running_offset + static_cast<UINT64>(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT) - 1ull) &
                         ~(static_cast<UINT64>(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT) - 1ull);
        mip_offset[m]  = running_offset;
        running_offset += static_cast<UINT64>(aligned_pitch[m]) * static_cast<UINT64>(mip_h[m]);
    }
    const UINT64 upload_bytes = running_offset;

    D3D12_HEAP_PROPERTIES default_heap{};
    default_heap.Type                 = D3D12_HEAP_TYPE_DEFAULT;
    default_heap.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    default_heap.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    default_heap.CreationNodeMask     = 1u;
    default_heap.VisibleNodeMask      = 1u;

    D3D12_RESOURCE_DESC tex_desc{};
    tex_desc.Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    tex_desc.Alignment          = 0u;
    tex_desc.Width              = mip_w[0];
    tex_desc.Height             = mip_h[0];
    tex_desc.DepthOrArraySize   = 1u;
    tex_desc.MipLevels          = mip_count;
    tex_desc.Format             = DXGI_FORMAT_R8G8B8A8_UNORM;
    tex_desc.SampleDesc.Count   = 1u;
    tex_desc.SampleDesc.Quality = 0u;
    tex_desc.Layout             = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    tex_desc.Flags              = D3D12_RESOURCE_FLAG_NONE;

    ScopedComPtr<ID3D12Resource> tex_res{};
    if (FAILED(device->CreateCommittedResource(
            &default_heap,
            D3D12_HEAP_FLAG_NONE,
            &tex_desc,
            D3D12_RESOURCE_STATE_COPY_DEST,
            nullptr,
            kIidD3D12Resource,
            tex_res.PutVoid())) ||
        !tex_res) {
        return false;
    }

    D3D12_HEAP_PROPERTIES upload_heap{};
    upload_heap.Type                 = D3D12_HEAP_TYPE_UPLOAD;
    upload_heap.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    upload_heap.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    upload_heap.CreationNodeMask     = 1u;
    upload_heap.VisibleNodeMask      = 1u;

    D3D12_RESOURCE_DESC buf_desc{};
    buf_desc.Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER;
    buf_desc.Alignment          = 0u;
    buf_desc.Width              = upload_bytes;
    buf_desc.Height             = 1u;
    buf_desc.DepthOrArraySize   = 1u;
    buf_desc.MipLevels          = 1u;
    buf_desc.Format             = DXGI_FORMAT_UNKNOWN;
    buf_desc.SampleDesc.Count   = 1u;
    buf_desc.SampleDesc.Quality = 0u;
    buf_desc.Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    buf_desc.Flags              = D3D12_RESOURCE_FLAG_NONE;

    ScopedComPtr<ID3D12Resource> upload_buf{};
    if (FAILED(device->CreateCommittedResource(
            &upload_heap,
            D3D12_HEAP_FLAG_NONE,
            &buf_desc,
            D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr,
            kIidD3D12Resource,
            upload_buf.PutVoid())) ||
        !upload_buf) {
        return false;
    }

    void* mapped = nullptr;
    const D3D12_RANGE empty_read_range{0u, 0u};
    if (FAILED(upload_buf->Map(0u, &empty_read_range, &mapped)) || !mapped) {
        return false;
    }
    auto* dst_bytes = static_cast<std::uint8_t*>(mapped);
    for (UINT16 m = 0u; m < mip_count; ++m) {
        std::uint8_t* dst_mip = dst_bytes + mip_offset[m];
        if (aligned_pitch[m] == mip_row_bytes[m]) {
            std::memcpy(dst_mip, mip_ptrs[m], static_cast<std::size_t>(mip_row_bytes[m]) * mip_h[m]);
        } else {
            for (std::uint32_t y = 0u; y < mip_h[m]; ++y) {
                std::memcpy(
                    dst_mip + static_cast<std::size_t>(y) * aligned_pitch[m],
                    mip_ptrs[m] + static_cast<std::size_t>(y) * mip_row_bytes[m],
                    mip_row_bytes[m]);
            }
        }
    }
    const D3D12_RANGE full_write_range{0u, static_cast<SIZE_T>(upload_bytes)};
    upload_buf->Unmap(0u, &full_write_range);

    for (UINT16 m = 0u; m < mip_count; ++m) {
        D3D12_TEXTURE_COPY_LOCATION src_loc{};
        src_loc.pResource                          = upload_buf.Get();
        src_loc.Type                               = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src_loc.PlacedFootprint.Offset             = mip_offset[m];
        src_loc.PlacedFootprint.Footprint.Format   = DXGI_FORMAT_R8G8B8A8_UNORM;
        src_loc.PlacedFootprint.Footprint.Width    = mip_w[m];
        src_loc.PlacedFootprint.Footprint.Height   = mip_h[m];
        src_loc.PlacedFootprint.Footprint.Depth    = 1u;
        src_loc.PlacedFootprint.Footprint.RowPitch = aligned_pitch[m];

        D3D12_TEXTURE_COPY_LOCATION dst_loc{};
        dst_loc.pResource        = tex_res.Get();
        dst_loc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst_loc.SubresourceIndex = static_cast<UINT>(m);

        cmd_list->CopyTextureRegion(&dst_loc, 0u, 0u, 0u, &src_loc, nullptr);
    }

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Flags                  = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    barrier.Transition.pResource   = tex_res.Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    cmd_list->ResourceBarrier(1u, &barrier);

    CreateShaderResourceViewForMip(device, tex_res.Get(), mip_count, 0u, srv_cpu_handle);

    out_texture_resource = tex_res.Detach();
    out_upload_buffer    = upload_buf.Detach();
    out_mip_count        = mip_count;
    return true;
}

// ============================================================================
// 内部零警告绘制辅助工具：坐标钳制、纯白像素纹理对齐守卫与微网格高速批处理
// ============================================================================

[[nodiscard]] inline float SafeCoord(float v) noexcept {
    return SafeClamp(SafeFinite(v, 0.0f), -kCoordLimit, kCoordLimit);
}

[[nodiscard]] inline ImU32 ModulateRgbaWithTint(
    std::uint8_t r,
    std::uint8_t g,
    std::uint8_t b,
    std::uint8_t a,
    ImU32 tint_col,
    float alpha_mul) noexcept {
    const std::uint32_t tr = (tint_col >> IM_COL32_R_SHIFT) & 0xFFu;
    const std::uint32_t tg = (tint_col >> IM_COL32_G_SHIFT) & 0xFFu;
    const std::uint32_t tb = (tint_col >> IM_COL32_B_SHIFT) & 0xFFu;
    const std::uint32_t ta = (tint_col >> IM_COL32_A_SHIFT) & 0xFFu;

    const float clamped_mul = Clamp01(alpha_mul);
    const auto  mul_u32     = static_cast<std::uint32_t>(clamped_mul * 255.0f + 0.5f);

    const std::uint32_t nr     = (static_cast<std::uint32_t>(r) * tr + 127u) / 255u;
    const std::uint32_t ng     = (static_cast<std::uint32_t>(g) * tg + 127u) / 255u;
    const std::uint32_t nb     = (static_cast<std::uint32_t>(b) * tb + 127u) / 255u;
    const std::uint32_t na_tmp = (static_cast<std::uint32_t>(a) * ta + 127u) / 255u;
    const std::uint32_t na     = (na_tmp * mul_u32 + 127u) / 255u;

    return IM_COL32(
        nr > 255u ? 255u : nr,
        ng > 255u ? 255u : ng,
        nb > 255u ? 255u : nb,
        na > 255u ? 255u : na);
}

class ScopedWhitePixelTextureGuard {
public:
    explicit ScopedWhitePixelTextureGuard(ImDrawList* dl) noexcept : dl_(dl) {
        if (dl_ && dl_->_Data && dl_->_Data->Font && dl_->_Data->Font->ContainerAtlas) {
            const ImTextureID font_tex = dl_->_Data->Font->ContainerAtlas->TexID;
            if (dl_->_CmdHeader.TextureId != font_tex) {
                dl_->PushTextureID(font_tex);
                active_ = true;
            }
        }
    }

    ~ScopedWhitePixelTextureGuard() noexcept {
        if (active_ && dl_) {
            dl_->PopTextureID();
        }
    }

    ScopedWhitePixelTextureGuard(const ScopedWhitePixelTextureGuard&) = delete;
    ScopedWhitePixelTextureGuard& operator=(const ScopedWhitePixelTextureGuard&) = delete;

private:
    ImDrawList* dl_{nullptr};
    bool        active_{false};
};

// 单次 PrimReserve 极速批量发射微网格矩形（无抗锯齿羽化膨胀，每色块固定 4 顶点）
bool EmitBakedMicroRectsBatch(
    ImDrawList* dl,
    const BakedMicroRect* rects,
    std::size_t rect_count,
    std::uint32_t grid_w,
    std::uint32_t grid_h,
    const ImVec2& p0,
    const ImVec2& p1,
    float alpha_mul,
    ImU32 tint_col) noexcept {
    if (!dl || !rects || rect_count == 0u || grid_w == 0u || grid_h == 0u) {
        return false;
    }

    const float dst_w = p1.x - p0.x;
    const float dst_h = p1.y - p0.y;
    if (dst_w <= 0.5f || dst_h <= 0.5f || alpha_mul <= 0.002f) {
        return false;
    }

    int valid_count = 0;
    for (std::size_t i = 0; i < rect_count; ++i) {
        const BakedMicroRect& rc = rects[i];
        if (rc.w == 0u || rc.h == 0u || rc.a == 0u) continue;
        const ImU32 col = ModulateRgbaWithTint(rc.r, rc.g, rc.b, rc.a, tint_col, alpha_mul);
        if (((col >> IM_COL32_A_SHIFT) & 0xFFu) != 0u) {
            ++valid_count;
        }
    }

    if (valid_count <= 0 || !CanSafelyAppendVertices(dl, valid_count * 4)) {
        return false;
    }

    ScopedWhitePixelTextureGuard tex_guard(dl);
    const ImVec2 uv = GetWhitePixelUv(dl);
    const float  sx = dst_w / static_cast<float>(grid_w);
    const float  sy = dst_h / static_cast<float>(grid_h);

    dl->PrimReserve(valid_count * 6, valid_count * 4);

    ImDrawVert*  vtx_ptr = dl->_VtxWritePtr;
    ImDrawIdx*   idx_ptr = dl->_IdxWritePtr;
    unsigned int vtx_idx = dl->_VtxCurrentIdx;

    for (std::size_t i = 0; i < rect_count; ++i) {
        const BakedMicroRect& rc = rects[i];
        if (rc.w == 0u || rc.h == 0u || rc.a == 0u) continue;

        const ImU32 col = ModulateRgbaWithTint(rc.r, rc.g, rc.b, rc.a, tint_col, alpha_mul);
        if (((col >> IM_COL32_A_SHIFT) & 0xFFu) == 0u) continue;

        const float x0 = SafeCoord(p0.x + static_cast<float>(rc.x) * sx);
        const float y0 = SafeCoord(p0.y + static_cast<float>(rc.y) * sy);
        const float x1 = SafeCoord(p0.x + static_cast<float>(static_cast<std::uint32_t>(rc.x) + rc.w) * sx);
        const float y1 = SafeCoord(p0.y + static_cast<float>(static_cast<std::uint32_t>(rc.y) + rc.h) * sy);

        vtx_ptr[0].pos.x = x0; vtx_ptr[0].pos.y = y0; vtx_ptr[0].uv = uv; vtx_ptr[0].col = col;
        vtx_ptr[1].pos.x = x1; vtx_ptr[1].pos.y = y0; vtx_ptr[1].uv = uv; vtx_ptr[1].col = col;
        vtx_ptr[2].pos.x = x1; vtx_ptr[2].pos.y = y1; vtx_ptr[2].uv = uv; vtx_ptr[2].col = col;
        vtx_ptr[3].pos.x = x0; vtx_ptr[3].pos.y = y1; vtx_ptr[3].uv = uv; vtx_ptr[3].col = col;
        vtx_ptr += 4;

        idx_ptr[0] = static_cast<ImDrawIdx>(vtx_idx);
        idx_ptr[1] = static_cast<ImDrawIdx>(vtx_idx + 1u);
        idx_ptr[2] = static_cast<ImDrawIdx>(vtx_idx + 2u);
        idx_ptr[3] = static_cast<ImDrawIdx>(vtx_idx);
        idx_ptr[4] = static_cast<ImDrawIdx>(vtx_idx + 2u);
        idx_ptr[5] = static_cast<ImDrawIdx>(vtx_idx + 3u);
        idx_ptr += 6;

        vtx_idx += 4u;
    }

    dl->_VtxWritePtr   = vtx_ptr;
    dl->_IdxWritePtr   = idx_ptr;
    dl->_VtxCurrentIdx = vtx_idx;
    return true;
}

#if IF_TEXMGR_HAS_EMBEDDED_TEXTURES
// 计算 1024x1024 原生图标主图集像素框对应的归一化 UV（按当前绑定 Mip 分辨率动态内缩 0.5 纹素防止双线性渗色）
inline void AtlasPixelBoxToUv1024(
    const textures::AtlasPixelBox& box,
    ImVec2& out_uv0,
    ImVec2& out_uv1,
    float eff_dim = 1024.0f) noexcept {
    constexpr float kInv1024 = 1.0f / 1024.0f;
    const float half_uv      = 0.5f / ((eff_dim > 1.0f) ? eff_dim : 1024.0f);
    out_uv0.x = static_cast<float>(box.x) * kInv1024 + half_uv;
    out_uv0.y = static_cast<float>(box.y) * kInv1024 + half_uv;
    out_uv1.x = static_cast<float>(box.x + box.w) * kInv1024 - half_uv;
    out_uv1.y = static_cast<float>(box.y + box.h) * kInv1024 - half_uv;
    if (out_uv0.x > out_uv1.x) {
        const float mid = 0.5f * (out_uv0.x + out_uv1.x);
        out_uv0.x = mid;
        out_uv1.x = mid;
    }
    if (out_uv0.y > out_uv1.y) {
        const float mid = 0.5f * (out_uv0.y + out_uv1.y);
        out_uv0.y = mid;
        out_uv1.y = mid;
    }
}

// 为图集子块归一化 UV 施加半纹素内缩保护（对齐 squad_hud.cpp，杜绝双线性边缘串色/黑线）
inline void ApplyHalfTexelInsetUv(
    float& u0,
    float& v0,
    float& u1,
    float& v1,
    float effective_w,
    float effective_h) noexcept {
    if (effective_w <= 1.0f || effective_h <= 1.0f) {
        return;
    }
    const float span_u = u1 - u0;
    const float span_v = v1 - v0;
    if (span_u > 0.0f) {
        const float du = std::min(0.5f / effective_w, span_u * 0.15f);
        u0 += du;
        u1 -= du;
    }
    if (span_v > 0.0f) {
        const float dv = std::min(0.5f / effective_h, span_v * 0.15f);
        v0 += dv;
        v1 -= dv;
    }
}
#endif

// 将任意 RGBA8 贴图在固定栈缓冲区中下采样合并为微网格（供 RegisterRgbaSprite 动态注册）
std::uint16_t BakeRgbaToMicroMesh(
    const std::uint8_t* rgba,
    std::uint32_t src_w,
    std::uint32_t src_h,
    std::uint8_t& out_gw,
    std::uint8_t& out_gh,
    BakedMicroRect (&out_rects)[D3D12TexManager::kMaxDynamicMicroRects]) noexcept {
    constexpr std::uint32_t kMaxGrid = 24u;
    if (!rgba || src_w == 0u || src_h == 0u) {
        out_gw = 0u;
        out_gh = 0u;
        return 0u;
    }

    std::uint32_t gw = kMaxGrid;
    std::uint32_t gh = kMaxGrid;
    if (src_w > src_h) {
        gh = std::clamp<std::uint32_t>((src_h * kMaxGrid + src_w / 2u) / src_w, 4u, kMaxGrid);
    } else if (src_h > src_w) {
        gw = std::clamp<std::uint32_t>((src_w * kMaxGrid + src_h / 2u) / src_h, 4u, kMaxGrid);
    }
    if (src_w < gw) gw = src_w;
    if (src_h < gh) gh = src_h;

    out_gw = static_cast<std::uint8_t>(gw);
    out_gh = static_cast<std::uint8_t>(gh);

    std::uint8_t grid_rgba[kMaxGrid * kMaxGrid * 4u]{};
    for (std::uint32_t gy = 0; gy < gh; ++gy) {
        const std::uint32_t sy0 = (gy * src_h) / gh;
        const std::uint32_t sy1 = std::max(sy0 + 1u, ((gy + 1u) * src_h) / gh);
        for (std::uint32_t gx = 0; gx < gw; ++gx) {
            const std::uint32_t sx0 = (gx * src_w) / gw;
            const std::uint32_t sx1 = std::max(sx0 + 1u, ((gx + 1u) * src_w) / gw);

            std::uint32_t sr = 0u, sg = 0u, sb = 0u, sa = 0u, cnt = 0u;
            for (std::uint32_t sy = sy0; sy < sy1 && sy < src_h; ++sy) {
                const std::uint8_t* row = rgba + static_cast<std::size_t>(sy) * src_w * 4u;
                for (std::uint32_t sx = sx0; sx < sx1 && sx < src_w; ++sx) {
                    const std::uint8_t* p = row + sx * 4u;
                    sr += p[0];
                    sg += p[1];
                    sb += p[2];
                    sa += p[3];
                    ++cnt;
                }
            }
            std::uint8_t* dst = &grid_rgba[(gy * gw + gx) * 4u];
            if (cnt > 0u) {
                dst[0] = static_cast<std::uint8_t>((sr + cnt / 2u) / cnt);
                dst[1] = static_cast<std::uint8_t>((sg + cnt / 2u) / cnt);
                dst[2] = static_cast<std::uint8_t>((sb + cnt / 2u) / cnt);
                dst[3] = static_cast<std::uint8_t>((sa + cnt / 2u) / cnt);
            }
        }
    }

    constexpr int kTolerances[3] = {18, 32, 56};
    for (int pass = 0; pass < 3; ++pass) {
        const int tol = kTolerances[pass];
        bool used[kMaxGrid * kMaxGrid]{};
        std::size_t count = 0u;
        bool overflow = false;

        auto is_similar = [tol](const std::uint8_t* a, const std::uint8_t* b) noexcept -> bool {
            const int dr = static_cast<int>(a[0]) - static_cast<int>(b[0]);
            const int dg = static_cast<int>(a[1]) - static_cast<int>(b[1]);
            const int db = static_cast<int>(a[2]) - static_cast<int>(b[2]);
            const int da = static_cast<int>(a[3]) - static_cast<int>(b[3]);
            return (dr >= -tol && dr <= tol) &&
                   (dg >= -tol && dg <= tol) &&
                   (db >= -tol && db <= tol) &&
                   (da >= -tol && da <= tol);
        };

        for (std::uint32_t y = 0; y < gh && !overflow; ++y) {
            for (std::uint32_t x = 0; x < gw; ++x) {
                if (used[y * gw + x]) continue;
                const std::uint8_t* seed = &grid_rgba[(y * gw + x) * 4u];
                if (seed[3] < 14u) {
                    used[y * gw + x] = true;
                    continue;
                }

                std::uint32_t rw = 1u;
                while (x + rw < gw &&
                       !used[y * gw + (x + rw)] &&
                       is_similar(seed, &grid_rgba[(y * gw + (x + rw)) * 4u])) {
                    ++rw;
                }

                std::uint32_t rh = 1u;
                while (y + rh < gh) {
                    bool row_ok = true;
                    for (std::uint32_t k = 0; k < rw; ++k) {
                        if (used[(y + rh) * gw + (x + k)] ||
                            !is_similar(seed, &grid_rgba[((y + rh) * gw + (x + k)) * 4u])) {
                            row_ok = false;
                            break;
                        }
                    }
                    if (!row_ok) break;
                    ++rh;
                }

                if (count >= D3D12TexManager::kMaxDynamicMicroRects) {
                    overflow = true;
                    break;
                }

                std::uint32_t ar = 0u, ag = 0u, ab = 0u, aa = 0u, area = 0u;
                for (std::uint32_t dy = 0; dy < rh; ++dy) {
                    for (std::uint32_t dx = 0; dx < rw; ++dx) {
                        used[(y + dy) * gw + (x + dx)] = true;
                        const std::uint8_t* px = &grid_rgba[((y + dy) * gw + (x + dx)) * 4u];
                        ar += px[0];
                        ag += px[1];
                        ab += px[2];
                        aa += px[3];
                        ++area;
                    }
                }

                out_rects[count++] = BakedMicroRect{
                    static_cast<std::uint8_t>(x),
                    static_cast<std::uint8_t>(y),
                    static_cast<std::uint8_t>(rw),
                    static_cast<std::uint8_t>(rh),
                    static_cast<std::uint8_t>((ar + area / 2u) / area),
                    static_cast<std::uint8_t>((ag + area / 2u) / area),
                    static_cast<std::uint8_t>((ab + area / 2u) / area),
                    static_cast<std::uint8_t>((aa + area / 2u) / area),
                };
            }
        }

        if (!overflow || pass == 2) {
            return static_cast<std::uint16_t>(count);
        }
    }
    return 0u;
}

// ----------------------------------------------------------------------------
// 矢量图标几何映射工具（保留兼容备用接口）
// ----------------------------------------------------------------------------
struct IconBox {
    float x0;
    float y0;
    float w;
    float h;
    float unit;

    [[nodiscard]] ImVec2 Pt(float nx, float ny) const noexcept {
        return SafePos(x0 + nx * w, y0 + ny * h);
    }

    [[nodiscard]] float Stroke(float base = 1.6f) const noexcept {
        return SafeClamp(unit * 0.075f * base, 1.0f, 5.0f);
    }
};

[[nodiscard]] bool MakeSquareIconBox(const ImVec2& min_pos, const ImVec2& max_pos, IconBox& out) noexcept {
    const ImVec2 a = SafePos(min_pos);
    const ImVec2 b = SafePos(max_pos);
    const float bw = b.x - a.x;
    const float bh = b.y - a.y;
    if (bw < 3.0f || bh < 3.0f) return false;

    const float side = std::min(bw, bh);
    out.x0   = a.x + (bw - side) * 0.5f;
    out.y0   = a.y + (bh - side) * 0.5f;
    out.w    = side;
    out.h    = side;
    out.unit = side;
    return true;
}

[[nodiscard]] bool MakeAspectIconBox(
    const ImVec2& min_pos,
    const ImVec2& max_pos,
    float target_aspect_w_over_h,
    IconBox& out) noexcept {
    const ImVec2 a = SafePos(min_pos);
    const ImVec2 b = SafePos(max_pos);
    const float bw = b.x - a.x;
    const float bh = b.y - a.y;
    if (bw < 3.0f || bh < 3.0f || target_aspect_w_over_h <= 0.1f) return false;

    float iw = bw;
    float ih = iw / target_aspect_w_over_h;
    if (ih > bh) {
        ih = bh;
        iw = ih * target_aspect_w_over_h;
    }
    out.x0   = a.x + (bw - iw) * 0.5f;
    out.y0   = a.y + (bh - ih) * 0.5f;
    out.w    = iw;
    out.h    = ih;
    out.unit = std::min(iw, ih);
    return true;
}

} // namespace

// ============================================================================
// D3D12TexManager 宿主探测、原生 D3D12 上传与释放实现
// ============================================================================

D3D12TexManager& D3D12TexManager::Instance() noexcept {
    static D3D12TexManager s_instance{};
    g_singleton_instance_ptr.store(&s_instance, std::memory_order_release);
    return s_instance;
}

bool D3D12TexManager::IsNativeIconsZoneAUsable(ImTextureID tex_id) noexcept {
    const std::uint64_t raw = ImTexIdToGpuPtr(tex_id);
    if (tex_id == ImTextureID{0} || raw == 0u) {
        return false;
    }
    return raw != g_degraded_native_icons1024_tex_id.load(std::memory_order_acquire);
}

namespace {

// 经 safe_mem::SafeInvokeVoid 硬件异常护盾安全调用外部注入的 SRV 描述符分配/释放回调
[[nodiscard]] bool InvokeHostAllocSrv(
    HostAllocSrvDescriptorFn fn,
    void* srv_user_ctx,
    D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu,
    D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu) noexcept {
    if (!fn || !out_cpu || !out_gpu ||
        !safe_mem::detail::IsExecutableCodeAddress(reinterpret_cast<std::uintptr_t>(fn))) {
        return false;
    }
    std::uint64_t cpu_raw = 0u;
    std::uint64_t gpu_raw = 0u;
    bool ok = false;
    if (!safe_mem::SafeInvokeVoid(
            [&]() noexcept { ok = fn(srv_user_ctx, &cpu_raw, &gpu_raw); },
            "texmgr_alloc_srv")) {
        return false;
    }
    out_cpu->ptr = static_cast<SIZE_T>(cpu_raw);
    out_gpu->ptr = gpu_raw;
    return ok && cpu_raw != 0u && gpu_raw != 0u;
}

bool InvokeHostFreeSrv(
    HostFreeSrvDescriptorFn fn,
    void* srv_user_ctx,
    std::uint64_t cpu_ptr,
    std::uint64_t gpu_ptr) noexcept {
    if (!fn || cpu_ptr == 0u || gpu_ptr == 0u ||
        !safe_mem::detail::IsExecutableCodeAddress(reinterpret_cast<std::uintptr_t>(fn))) {
        return false;
    }
    return safe_mem::SafeInvokeVoid(
        [&]() noexcept { fn(srv_user_ctx, cpu_ptr, gpu_ptr); },
        "texmgr_free_srv");
}

} // namespace

bool D3D12TexManager::AreOptionalMipsUploaded() const noexcept {
    const auto s_native = static_cast<std::size_t>(HudSpriteId::NativeIconsAtlas1024);
    const auto s_equip  = static_cast<std::size_t>(HudSpriteId::EquipmentAtlas1024);
    return gpu_mip_textures_[s_native][1] != ImTextureID{0} &&
           gpu_mip_textures_[s_native][2] != ImTextureID{0} &&
           gpu_mip_textures_[s_equip][1]  != ImTextureID{0};
}

void D3D12TexManager::ResetUploadRetryBackoff() noexcept {
    next_upload_retry_tick_ms_  = 0u;
    last_retry_poll_tick_ms_    = 0u;
    retry_skip_polls_remaining_ = 0u;
    last_failed_free_srv_slots_ = 0u;
}

void D3D12TexManager::RecordUploadFailure(const char* stage) noexcept {
    if (stage != nullptr) {
        last_upload_fail_stage_ = stage;
    }
    ++upload_fail_count_;
    last_failed_free_srv_slots_ = QueryHostFreeSrvSlots();
    if (upload_fail_count_ < 4u) {
        next_upload_retry_tick_ms_  = 0u;
        retry_skip_polls_remaining_ = 0u;
        return;
    }
    // 累计 >= 4 次失败后启用指数退避与冷却上限（50ms -> 150ms -> 400ms -> 1000ms -> 2000ms -> 3000ms -> 6000ms 封顶），
    // 杜绝旧版 4 次失败永久锁死，在设备/堆切换、空闲槽恢复或退避期满后自动重试恢复上传！
    static constexpr std::uint64_t kBackoffTableMs[7] = {
        50u, 150u, 400u, 1000u, 2000u, 3000u, 6000u
    };
    static constexpr std::uint32_t kBackoffPollTable[7] = {
        3u, 6u, 12u, 24u, 36u, 48u, 60u
    };
    const std::size_t   idx    = std::min<std::size_t>(upload_fail_count_ - 4u, 6u);
    const std::uint64_t now_ms = ::GetTickCount64();
    next_upload_retry_tick_ms_  = now_ms + kBackoffTableMs[idx];
    last_retry_poll_tick_ms_    = now_ms;
    retry_skip_polls_remaining_ = kBackoffPollTable[idx];
}

bool D3D12TexManager::IsRetryCooldownElapsed() const noexcept {
    if (upload_fail_count_ < 4u) {
        return true;
    }
    // 若宿主空闲 SRV 槽位数相较上次失败时已增加（如从 0 槽释放出空闲槽），立即放行重试
    if (!using_external_uploader_ && QueryHostFreeSrvSlots() > last_failed_free_srv_slots_) {
        return true;
    }
    if (retry_skip_polls_remaining_ == 0u) {
        return true;
    }
    if (next_upload_retry_tick_ms_ == 0u) {
        return true;
    }
    return ::GetTickCount64() >= next_upload_retry_tick_ms_;
}

bool D3D12TexManager::AdvanceAndCheckRetryCooldown() noexcept {
    if (IsRetryCooldownElapsed()) {
        next_upload_retry_tick_ms_  = 0u;
        retry_skip_polls_remaining_ = 0u;
        return true;
    }
    if (retry_skip_polls_remaining_ > 0u) {
        --retry_skip_polls_remaining_;
        if (retry_skip_polls_remaining_ == 0u) {
            next_upload_retry_tick_ms_ = 0u;
            return true;
        }
    }
    return false;
}

void D3D12TexManager::InvalidatePublicSrvHandles() noexcept {
    const D3D12TexManager* expected = this;
    (void)g_active_gpu_owner.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);

    const ImTextureID prev_native_tex =
        gpu_textures_[static_cast<std::size_t>(HudSpriteId::NativeIconsAtlas1024)];
    const bool had_native_or_dyn_activity =
        (prev_native_tex != ImTextureID{0}) ||
        embedded_atlases_uploaded_ ||
        (in_flight_.staged_dynamic_slot_mask != 0u);
    ClearDegradedNativeIconsIfMatches(prev_native_tex);

    for (std::size_t i = 0u; i < kSpriteSlotCount; ++i) {
        gpu_textures_[i] = ImTextureID{0};
        for (std::uint32_t m = 0u; m < kMaxMipSrvLevels; ++m) {
            gpu_mip_textures_[i][m] = ImTextureID{0};
        }
    }
    for (std::size_t i = 0u; i < InFlightUploadBatch::kMaxBatchItems; ++i) {
        in_flight_.staged_slots[i] = 0u;
        for (std::uint32_t m = 0u; m < kMaxMipSrvLevels; ++m) {
            in_flight_.staged_gpu_ptrs[i][m] = 0u;
        }
    }
    in_flight_.staged_count                = 0u;
    in_flight_.staged_fallback_glyph_count = 0u;
    in_flight_.staged_fallback_row_mask    = 0u;
    in_flight_.staged_dynamic_slot_mask    = 0u;
    in_flight_.has_staged_fallback         = false;
    embedded_atlases_uploaded_             = false;
    optional_mips_uploaded_                = false;
    heap_inplace_probe_frames_             = 0u;
    const bool owns_dynamic_cache =
        dynamic_cache_owned_ || (this == g_singleton_instance_ptr.load(std::memory_order_acquire));
    if (owns_dynamic_cache && had_native_or_dyn_activity) {
        MarkPublishedDynamicIconsForReupload();
    }
    fallback_atlas_tex_atomic_.store(0u, std::memory_order_release);
    fallback_uploaded_glyph_count_.store(0u, std::memory_order_release);
    fallback_uploaded_row_mask_.store(0u, std::memory_order_release);
    fallback_last_upload_ok_.store(false, std::memory_order_release);
    if (using_external_uploader_) {
        fallback_srv_allocated_.store(false, std::memory_order_release);
    }
    ++tex_epoch_;
    last_applied_epoch_ = 0u;
}

bool D3D12TexManager::CanAttemptNativeUpload() const noexcept {
    if (gpu_hang_detected_) {
        return false;
    }
    if (embedded_atlases_uploaded_) {
        if (optional_mips_uploaded_ || optional_backfill_blocked_by_slot0_) {
            return false;
        }
        if (!IsRetryCooldownElapsed()) {
            return false;
        }
        if (!using_external_uploader_ && !CanAllocateHostSrvSlot()) {
            return false;
        }
    } else if (!IsRetryCooldownElapsed()) {
        return false;
    }
    if (in_flight_.active || (using_external_uploader_ && create_tex_fn_ != nullptr)) {
        return true;
    }
    if (!HasHostD3D12ContextProvider()) {
        return false;
    }
    HostD3D12ContextSnapshot ctx{};
    bool ok = false;
    if (!safe_mem::SafeInvokeVoid(
            [&]() noexcept { ok = d3d12_provider_.query_context_fn(&ctx, d3d12_provider_.user_ctx); },
            "texmgr_can_attempt_ctx")) {
        return false;
    }
    return ok && ctx.dx12_ready && ctx.device != nullptr && ctx.command_queue != nullptr && ctx.srv_heap != nullptr;
}

void D3D12TexManager::ClearInFlightState() noexcept {
    in_flight_ = InFlightUploadBatch{};
    in_flight_active_atomic_.store(false, std::memory_order_release);
}

void D3D12TexManager::MarkInFlightActive() noexcept {
    in_flight_.active = true;
    in_flight_active_atomic_.store(true, std::memory_order_release);
}

bool D3D12TexManager::PollInFlightUpload(bool wait_blocking) noexcept {
    if (!in_flight_.active) {
        return true;
    }

    // 优先使用本批真实提交时绑定的 device/queue/srv_heap 身份，严禁跨队列错认导致 GPU UAF
    const std::uintptr_t batch_dev_ptr  = (in_flight_.device_ptr != 0u) ? in_flight_.device_ptr : bound_device_ptr_;
    const std::uintptr_t batch_q_ptr    = (in_flight_.queue_ptr != 0u) ? in_flight_.queue_ptr : bound_queue_ptr_;
    const std::uintptr_t batch_heap_ptr = (in_flight_.srv_heap_ptr != 0u) ? in_flight_.srv_heap_ptr : bound_srv_heap_ptr_;

    ID3D12Device* bound_dev = nullptr;
    ID3D12CommandQueue* bound_q = nullptr;
    if (batch_dev_ptr != 0u && VerifyComInterfaceGuid(batch_dev_ptr, kIidD3D12Device)) {
        bound_dev = reinterpret_cast<ID3D12Device*>(batch_dev_ptr);
        if (batch_q_ptr != 0u &&
            VerifyDirectCommandQueue(batch_q_ptr, 0u, batch_dev_ptr, batch_heap_ptr)) {
            bound_q = reinterpret_cast<ID3D12CommandQueue*>(batch_q_ptr);
        }
    }

    const DWORD wait_ms = static_cast<DWORD>(blocking_wait_timeout_ms_);
    bool device_removed = IsDeviceRemoved(bound_dev);
    bool completed      = device_removed;

    auto* fence = static_cast<ID3D12Fence*>(in_flight_.fence);
    if (!completed && fence != nullptr) {
        const FenceWaitStatus fst = QueryOrWaitForFenceStatus(
            fence, in_flight_.fence_target_value, wait_blocking ? wait_ms : 0u, bound_dev);
        if (fst == FenceWaitStatus::DeviceRemoved) {
            device_removed = true;
            completed      = true;
        } else if (fst == FenceWaitStatus::Completed) {
            completed = true;
        }
        if (!completed && wait_blocking && bound_dev != nullptr) {
            device_removed = IsDeviceRemoved(bound_dev);
            if (device_removed) {
                completed = true;
            } else if (bound_q != nullptr) {
                // 仅当队列真的排空或设备已移除时才允许判完成，绝不超时强置 completed=true！
                completed = WaitForCommandQueueIdle(bound_dev, bound_q, std::min<DWORD>(wait_ms, 300u));
                device_removed = IsDeviceRemoved(bound_dev);
            }
        }
    } else if (!completed) {
        // 若提交时宿主包装队列 Signal 失败导致 fence == nullptr：
        // 严禁按帧数计数或 Sleep 猜完成，亦严禁每次轮询重复新建 Fence 覆盖前次 Signal！
        // 仅在 in_flight_.fence == nullptr 时补建并持久化保存唯一一个 retry_fence。
        if (wait_blocking) {
            if (bound_dev != nullptr && bound_q != nullptr) {
                completed      = WaitForCommandQueueIdle(bound_dev, bound_q, wait_ms);
                device_removed = IsDeviceRemoved(bound_dev);
            }
        } else if (bound_dev != nullptr && bound_q != nullptr) {
            ScopedComPtr<ID3D12Fence> retry_fence{};
            bool signaled = false;
            (void)safe_mem::SafeInvokeVoid([&]() noexcept {
                if (SUCCEEDED(bound_dev->CreateFence(0u, D3D12_FENCE_FLAG_NONE, kIidD3D12Fence, retry_fence.PutVoid())) &&
                    retry_fence) {
                    signaled = SUCCEEDED(bound_q->Signal(retry_fence.Get(), 1u));
                }
            }, "texmgr_retry_signal_fence");
            if (signaled && retry_fence) {
                in_flight_.fence              = retry_fence.Detach();
                in_flight_.fence_target_value = 1u;
                const FenceWaitStatus fst = QueryOrWaitForFenceStatus(
                    static_cast<ID3D12Fence*>(in_flight_.fence), 1u, 0u, bound_dev);
                if (fst == FenceWaitStatus::DeviceRemoved) {
                    device_removed = true;
                    completed      = true;
                } else if (fst == FenceWaitStatus::Completed) {
                    completed = true;
                }
            } else {
                device_removed = IsDeviceRemoved(bound_dev);
                completed      = device_removed;
            }
        }
    }

    if (!completed) {
        // GPU 仍在执行拷贝命令（或队列极端卡死且设备仍存活）：
        // 绝不越前强拆 UPLOAD 缓冲、命令列表或命令分配器，避免 GPU Use-After-Free！
        if (wait_blocking) {
            ++deferred_unsafe_release_count_;
            gpu_hang_detected_      = true;
            last_upload_fail_stage_ = "gpu_hang";
            LogD3D12DiagnosticWarn(
                "[Icefeather][D3D12TexManager][WARN] PollInFlightUpload 阻塞等待 GPU Fence 超时且设备仍存活，已跳过不安全的 UPLOAD/CommandAllocator 释放以防 GPU UAF。\n");
        }
        return false;
    }

    if (device_removed) {
        // [Aud-B #5] 检测到 GetCompletedValue() == UINT64_MAX 或设备已移除：
        // 必须先按 in_flight_.staged_count 退役清理本批已暂存的失效 GPU 纹理资源与 SRV 计数，
        // 再调用 InvalidatePublicSrvHandles() 清零对外句柄与 staged_count（对齐 TryLoadEmbeddedAssets，杜绝 COM 泄漏）！
        for (std::size_t i = 0u; i < in_flight_.staged_count; ++i) {
            const std::size_t slot = in_flight_.staged_slots[i];
            if (slot < kSpriteSlotCount) {
                NativeGpuTextureSlot& ns = native_slots_[slot];
                if (ns.d3d12_resource != nullptr) {
                    static_cast<ID3D12Resource*>(ns.d3d12_resource)->Release();
                    ns.d3d12_resource = nullptr;
                }
                for (std::uint32_t m = 0u; m < kMaxMipSrvLevels; ++m) {
                    if (ns.srv_cpu_ptr[m] != 0u && ns.srv_gpu_ptr[m] != 0u) {
                        if (allocated_srv_count_ > 0u) {
                            --allocated_srv_count_;
                        }
                    }
                    ns.srv_cpu_ptr[m] = 0u;
                    ns.srv_gpu_ptr[m] = 0u;
                }
                ns = NativeGpuTextureSlot{};
                if (slot == static_cast<std::size_t>(HudSpriteId::FallbackGlyphAtlas1024)) {
                    fallback_srv_allocated_.store(false, std::memory_order_release);
                } else if (slot == static_cast<std::size_t>(HudSpriteId::NativeIconsAtlas1024)) {
                    native_icons_from_rc_ = false;
                }
            }
        }
        InvalidatePublicSrvHandles();
        RecordUploadFailure("device_removed");
    } else if (!wait_blocking &&
               (in_flight_.staged_count > 0u ||
                in_flight_.has_staged_fallback ||
                in_flight_.staged_dynamic_slot_mask != 0u)) {
        // 仅在非卸载渲染路径且设备未移除 (completed_val >= target && != UINT64_MAX) 时，发布 GPU 纹理句柄
        const auto s_fb     = static_cast<std::size_t>(HudSpriteId::FallbackGlyphAtlas1024);
        const auto s_native = static_cast<std::size_t>(HudSpriteId::NativeIconsAtlas1024);
        bool native_base_published = false;
        for (std::size_t i = 0u; i < in_flight_.staged_count; ++i) {
            const std::size_t slot = in_flight_.staged_slots[i];
            if (slot < kSpriteSlotCount) {
                if (slot == s_native) {
                    native_base_published = true;
                }
                if (in_flight_.staged_gpu_ptrs[i][0] != 0u) {
                    gpu_textures_[slot] = GpuPtrToImTexId(in_flight_.staged_gpu_ptrs[i][0]);
                }
                for (std::uint32_t m = 0u; m < kMaxMipSrvLevels; ++m) {
                    if (in_flight_.staged_gpu_ptrs[i][m] != 0u) {
                        gpu_mip_textures_[slot][m] = GpuPtrToImTexId(in_flight_.staged_gpu_ptrs[i][m]);
                    }
                }
            }
        }
        if (native_base_published) {
            if (gpu_textures_[s_native] != ImTextureID{0}) {
                RecordNativeIconsZoneAUsability(gpu_textures_[s_native], native_icons_from_rc_);
            }
            // 新重建的 1024 主图集 Zone B 为空白，标记已缓存的动态槽回放上传（零重新读盘）
            MarkPublishedDynamicIconsForReupload();
        }
        if (in_flight_.staged_dynamic_slot_mask != 0u) {
            PublishCompletedDynamicIcons(in_flight_.staged_dynamic_slot_mask);
        }
        if (in_flight_.has_staged_fallback && gpu_textures_[s_fb] != ImTextureID{0}) {
            // 先发布已上传字数与行掩码，再 release 发布图集句柄，确保 BridgeGetFallbackGlyphAtlasTexture 无竞态读取
            fallback_uploaded_row_mask_.store(
                in_flight_.staged_fallback_row_mask, std::memory_order_release);
            fallback_uploaded_glyph_count_.store(
                in_flight_.staged_fallback_glyph_count, std::memory_order_release);
            fallback_srv_allocated_.store(true, std::memory_order_release);
            fallback_atlas_tex_atomic_.store(
                static_cast<std::uint64_t>(gpu_textures_[s_fb]), std::memory_order_release);
            fallback_last_upload_ok_.store(true, std::memory_order_release);
        }
        g_active_gpu_owner.store(this, std::memory_order_release);
        if (gpu_textures_[static_cast<std::size_t>(HudSpriteId::NativeIconsAtlas1024)] != ImTextureID{0} &&
            gpu_textures_[static_cast<std::size_t>(HudSpriteId::EquipmentAtlas1024)] != ImTextureID{0}) {
            if (!embedded_atlases_uploaded_) {
                heap_inplace_probe_frames_ = 0u;
            }
            embedded_atlases_uploaded_ = true;
            optional_mips_uploaded_    = AreOptionalMipsUploaded();
            upload_fail_count_         = 0u;
            ResetUploadRetryBackoff();
            last_upload_fail_stage_    = "ok";
        }
        ++tex_epoch_;
    }

    // GPU 已确认完成（或设备已移除），安全释放全部临时 UPLOAD 缓冲、命令列表、命令分配器与 Fence
    for (std::size_t i = 0u; i < in_flight_.upload_buffer_count; ++i) {
        if (in_flight_.upload_buffers[i] != nullptr) {
            static_cast<ID3D12Resource*>(in_flight_.upload_buffers[i])->Release();
            in_flight_.upload_buffers[i] = nullptr;
        }
    }
    if (in_flight_.cmd_list != nullptr) {
        static_cast<ID3D12GraphicsCommandList*>(in_flight_.cmd_list)->Release();
        in_flight_.cmd_list = nullptr;
    }
    if (in_flight_.cmd_allocator != nullptr) {
        static_cast<ID3D12CommandAllocator*>(in_flight_.cmd_allocator)->Release();
        in_flight_.cmd_allocator = nullptr;
    }
    if (in_flight_.fence != nullptr) {
        static_cast<ID3D12Fence*>(in_flight_.fence)->Release();
        in_flight_.fence = nullptr;
    }
    ClearInFlightState();
    // 本批 GPU 上传已退役完成：立即清空释放 CPU 侧主图集 RGBA staging 缓冲，将运行期 Working Set 压至最低！
    if (device_removed) {
        if (async_prep_.state.load(std::memory_order_acquire) !=
            static_cast<std::uint8_t>(AsyncAtlasPrepState::Preparing)) {
            ReapFinishedAsyncPrepThreadNonBlocking();
            FreeAllPreparedCpuAtlases();
            async_prep_.state.store(static_cast<std::uint8_t>(AsyncAtlasPrepState::Idle), std::memory_order_release);
        }
    } else if (!wait_blocking) {
        ReleaseUploadedPreparedCpuBuffers();
    }
    return true;
}

bool D3D12TexManager::CanAllocateHostSrvSlot() const noexcept {
    if (bound_heap_start_cpu_ == 0u ||
        bound_heap_start_gpu_ == 0u ||
        !HasHostD3D12ContextProvider()) {
        return false;
    }
    HostD3D12ContextSnapshot ctx{};
    bool ok = false;
    if (!safe_mem::SafeInvokeVoid(
            [&]() noexcept { ok = d3d12_provider_.query_context_fn(&ctx, d3d12_provider_.user_ctx); },
            "texmgr_can_alloc_srv")) {
        return false;
    }
    if (!ok || !ctx.dx12_ready) {
        return false;
    }
    if (ctx.free_srv_slots_known) {
        return ctx.free_srv_slots >= 1u;
    }
    return true;
}

bool D3D12TexManager::IsProtectedFontSlot0(std::uint64_t cpu_ptr, std::uint64_t gpu_ptr) const noexcept {
    if (bound_heap_start_cpu_ == 0u || bound_heap_start_gpu_ == 0u) {
        return true; // 未知堆起址时按最保守策略拒绝一切槽位写入
    }
    return (cpu_ptr == bound_heap_start_cpu_) || (gpu_ptr == bound_heap_start_gpu_);
}

bool D3D12TexManager::RefreshNativeD3D12Context(
    HostD3D12ContextSnapshot& out_ctx,
    HostAllocSrvDescriptorFn& out_alloc_fn,
    HostFreeSrvDescriptorFn& out_free_fn) noexcept {
    out_ctx      = HostD3D12ContextSnapshot{};
    out_alloc_fn = nullptr;
    out_free_fn  = nullptr;

    if (!HasHostD3D12ContextProvider()) {
        native_d3d12_ready_.store(false, std::memory_order_release);
        last_upload_fail_stage_ = "provider_missing";
        return false;
    }

    HostD3D12ContextSnapshot ctx{};
    bool queried = false;
    if (!safe_mem::SafeInvokeVoid(
            [&]() noexcept { queried = d3d12_provider_.query_context_fn(&ctx, d3d12_provider_.user_ctx); },
            "texmgr_query_d3d12_ctx")) {
        native_d3d12_ready_.store(false, std::memory_order_release);
        last_upload_fail_stage_ = "ctx_fail";
        return false;
    }
    if (!queried || !ctx.dx12_ready || !ctx.device || !ctx.command_queue || !ctx.srv_heap) {
        native_d3d12_ready_.store(false, std::memory_order_release);
        last_upload_fail_stage_ = "not_ready";
        return false;
    }

    const auto dev_ptr  = reinterpret_cast<std::uintptr_t>(ctx.device);
    const auto q_ptr    = reinterpret_cast<std::uintptr_t>(ctx.command_queue);
    const auto heap_ptr = reinterpret_cast<std::uintptr_t>(ctx.srv_heap);

    if (dev_ptr != g_verified_dev_ptr ||
        q_ptr != g_verified_q_ptr ||
        heap_ptr != g_verified_heap_ptr) {
        if (!VerifyComInterfaceGuid(dev_ptr, kIidD3D12Device) ||
            !VerifyDirectCommandQueue(q_ptr, 0u, dev_ptr, heap_ptr) ||
            !VerifyShaderVisibleSrvHeap(heap_ptr)) {
            native_d3d12_ready_.store(false, std::memory_order_release);
            last_upload_fail_stage_ = "ctx_fail";
            return false;
        }
        g_verified_dev_ptr  = dev_ptr;
        g_verified_q_ptr    = q_ptr;
        g_verified_heap_ptr = heap_ptr;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE cpu0{0u};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu0{0u};
    UINT inc = 0u;
    UINT cap = 0u;
    const bool ok_heap = safe_mem::SafeInvokeVoid([&]() noexcept {
        auto* heap_com = static_cast<ID3D12DescriptorHeap*>(ctx.srv_heap);
        auto* dev_com  = static_cast<ID3D12Device*>(ctx.device);
        cpu0 = heap_com->GetCPUDescriptorHandleForHeapStart();
        gpu0 = heap_com->GetGPUDescriptorHandleForHeapStart();
        const D3D12_DESCRIPTOR_HEAP_DESC hdesc = heap_com->GetDesc();
        if (hdesc.NumDescriptors > 0u && hdesc.NumDescriptors <= kMaxReasonableSrvHeapDescriptors) {
            cap = hdesc.NumDescriptors;
        }
        inc = dev_com->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }, "texmgr_query_heap_start");

    if (!ok_heap || cpu0.ptr == 0u || gpu0.ptr == 0u || inc == 0u || cap == 0u) {
        native_d3d12_ready_.store(false, std::memory_order_release);
        last_upload_fail_stage_ = "ctx_fail";
        return false;
    }

    const bool heap_changed =
        (bound_heap_generation_ == 0u) ||
        (bound_device_ptr_ != 0u && bound_device_ptr_ != dev_ptr) ||
        (bound_srv_heap_ptr_ != 0u && bound_srv_heap_ptr_ != heap_ptr) ||
        (bound_heap_start_cpu_ != static_cast<std::uint64_t>(cpu0.ptr)) ||
        (bound_heap_start_gpu_ != gpu0.ptr) ||
        (bound_descriptor_inc_ != static_cast<std::uint32_t>(inc)) ||
        (bound_heap_capacity_ != static_cast<std::uint32_t>(cap)) ||
        (ctx.heap_generation != 0u && ctx.heap_generation != bound_provider_heap_gen_);

    if (heap_changed) {
        bound_heap_generation_   = next_heap_generation_++;
        bound_provider_heap_gen_ = ctx.heap_generation;
        bound_heap_start_cpu_    = static_cast<std::uint64_t>(cpu0.ptr);
        bound_heap_start_gpu_    = gpu0.ptr;
        bound_descriptor_inc_    = static_cast<std::uint32_t>(inc);
        bound_heap_capacity_     = static_cast<std::uint32_t>(cap);
    }

    out_ctx      = ctx;
    out_alloc_fn = d3d12_provider_.alloc_srv_fn;
    out_free_fn  = d3d12_provider_.free_srv_fn;
    native_d3d12_ready_.store(true, std::memory_order_release);
    return true;
}

bool D3D12TexManager::UploadNativeTextureSlot(
    std::size_t slot,
    const std::uint8_t* rgba_pixels,
    std::uint32_t width,
    std::uint32_t height) noexcept {
    if (slot >= kSpriteSlotCount || !rgba_pixels || width == 0u || height == 0u) {
        return false;
    }

    (void)PollInFlightUpload(false);
    if (in_flight_.active || gpu_hang_detected_) {
        return false;
    }

    HostD3D12ContextSnapshot ctx{};
    HostAllocSrvDescriptorFn alloc_fn = nullptr;
    HostFreeSrvDescriptorFn  free_fn  = nullptr;
    if (!RefreshNativeD3D12Context(ctx, alloc_fn, free_fn)) {
        return false;
    }
    if (bound_heap_start_cpu_ == 0u || bound_heap_start_gpu_ == 0u) {
        last_upload_fail_stage_ = "ctx_fail";
        return false;
    }
    if (!CanAllocateHostSrvSlot()) {
        last_upload_fail_stage_ = "srv_slots_full";
        return false;
    }

    void* const raw_dev    = ctx.device;
    void* const raw_q      = ctx.command_queue;
    void* const raw_heap   = ctx.srv_heap;
    void* const srv_cb_ctx = ctx.srv_user_ctx;
    auto* device = static_cast<ID3D12Device*>(raw_dev);
    auto* queue  = static_cast<ID3D12CommandQueue*>(raw_q);

    NativeGpuTextureSlot& ns = native_slots_[slot];
    if (ns.d3d12_resource != nullptr ||
        ns.srv_cpu_ptr[0] != 0u || ns.srv_cpu_ptr[1] != 0u || ns.srv_cpu_ptr[2] != 0u) {
        if (slot == static_cast<std::size_t>(HudSpriteId::NativeIconsAtlas1024)) {
            ClearDegradedNativeIconsIfMatches(gpu_textures_[slot]);
        }
        gpu_textures_[slot] = ImTextureID{0};
        for (std::uint32_t m = 0u; m < kMaxMipSrvLevels; ++m) {
            gpu_mip_textures_[slot][m] = ImTextureID{0};
        }
        ++tex_epoch_;
        last_applied_epoch_ = 0u;

        const DWORD replace_wait_ms = std::min<DWORD>(static_cast<DWORD>(blocking_wait_timeout_ms_), 500u);
        const auto  cur_dev_ptr     = reinterpret_cast<std::uintptr_t>(device);
        const auto  cur_q_ptr       = reinterpret_cast<std::uintptr_t>(queue);

        bool old_queue_drained = true;
        if (bound_queue_ptr_ != 0u && bound_queue_ptr_ != cur_q_ptr) {
            const std::uintptr_t old_dev_ptr = (bound_device_ptr_ != 0u) ? bound_device_ptr_ : cur_dev_ptr;
            ID3D12Device* old_dev = nullptr;
            if (old_dev_ptr == cur_dev_ptr) {
                old_dev = device;
            } else if (VerifyComInterfaceGuid(old_dev_ptr, kIidD3D12Device)) {
                old_dev = reinterpret_cast<ID3D12Device*>(old_dev_ptr);
            }

            if (old_dev == nullptr) {
                old_queue_drained = false;
            } else if (IsDeviceRemoved(old_dev)) {
                old_queue_drained = true;
            } else if (VerifyDirectCommandQueue(bound_queue_ptr_, 0u, old_dev_ptr, bound_srv_heap_ptr_)) {
                old_queue_drained =
                    WaitForCommandQueueIdle(old_dev, reinterpret_cast<ID3D12CommandQueue*>(bound_queue_ptr_), replace_wait_ms) ||
                    IsDeviceRemoved(old_dev);
            } else {
                // 原绑定队列指针无效且原设备仍存活，绝不绕过直接强拆旧资源/SRV！
                old_queue_drained = false;
            }
        }

        const bool cur_queue_drained =
            WaitForCommandQueueIdle(device, queue, replace_wait_ms) || IsDeviceRemoved(device);
        if (!old_queue_drained || !cur_queue_drained) {
            ++deferred_unsafe_release_count_;
            gpu_hang_detected_      = true;
            last_upload_fail_stage_ = "gpu_hang";
            LogD3D12DiagnosticWarn(
                "[Icefeather][D3D12TexManager][WARN] UploadNativeTextureSlot 原绑定队列或当前队列排空失败，拒绝提前释放旧槽位纹理/SRV 以防 GPU UAF。\n");
            return false;
        }
        const SrvHeapBindingIdentity live_heap_id = ProbeLiveHeapIdentity(raw_dev, raw_heap);
        for (std::uint32_t m = 0u; m < kMaxMipSrvLevels; ++m) {
            if (ns.srv_cpu_ptr[m] != 0u && ns.srv_gpu_ptr[m] != 0u) {
                if (ns.heap_identity.MatchesLiveHeap(live_heap_id) &&
                    ns.heap_identity.IsDescriptorInValidRange(ns.srv_cpu_ptr[m], ns.srv_gpu_ptr[m])) {
                    (void)InvokeHostFreeSrv(free_fn, srv_cb_ctx, ns.srv_cpu_ptr[m], ns.srv_gpu_ptr[m]);
                }
                if (allocated_srv_count_ > 0u) {
                    --allocated_srv_count_;
                }
            }
            gpu_mip_textures_[slot][m] = ImTextureID{0};
        }
        if (ns.d3d12_resource != nullptr) {
            static_cast<ID3D12Resource*>(ns.d3d12_resource)->Release();
        }
        ns                  = NativeGpuTextureSlot{};
        gpu_textures_[slot] = ImTextureID{0};
    }

    const SrvHeapBindingIdentity cur_heap_id = CaptureCurrentHeapIdentity(raw_dev, raw_heap);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu_h{0u};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_h{0u};
    if (!InvokeHostAllocSrv(alloc_fn, srv_cb_ctx, &cpu_h, &gpu_h) ||
        cpu_h.ptr == 0u || gpu_h.ptr == 0u) {
        last_upload_fail_stage_ = "srv_slots_full";
        return false;
    }
    if (IsProtectedFontSlot0(static_cast<std::uint64_t>(cpu_h.ptr), gpu_h.ptr)) {
        last_upload_fail_stage_ = "slot0_guard";
        LogD3D12DiagnosticWarn(
            "[Icefeather][D3D12TexManager][WARN] UploadNativeTextureSlot 0号字体槽位守卫拦截到 HeapStart 句柄，已中止且绝不覆写 SRV 或误调 FreeSrv。\n");
        return false;
    }
    if (!cur_heap_id.IsDescriptorInValidRange(static_cast<std::uint64_t>(cpu_h.ptr), gpu_h.ptr)) {
        last_upload_fail_stage_ = "srv_range_guard";
        LogD3D12DiagnosticWarn(
            "[Icefeather][D3D12TexManager][WARN] UploadNativeTextureSlot 拦截越界/未对齐/CPU-GPU槽位不匹配 SRV 句柄，已拒绝写入且禁止误调 FreeSrv。\n");
        return false;
    }

    ScopedComPtr<ID3D12CommandAllocator> cmd_alloc{};
    ScopedComPtr<ID3D12GraphicsCommandList> cmd_list{};
    ScopedComPtr<ID3D12Fence> fence{};
    if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, kIidD3D12CommandAllocator, cmd_alloc.PutVoid())) ||
        !cmd_alloc ||
        FAILED(device->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, cmd_alloc.Get(), nullptr, kIidD3D12GraphicsCommandList, cmd_list.PutVoid())) ||
        !cmd_list ||
        FAILED(device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, kIidD3D12Fence, fence.PutVoid())) ||
        !fence) {
        (void)InvokeHostFreeSrv(free_fn, srv_cb_ctx, cpu_h.ptr, gpu_h.ptr);
        return false;
    }

    ID3D12Resource* created_tex = nullptr;
    ID3D12Resource* upload_buf  = nullptr;
    std::uint32_t   mip_count   = 0u;
    if (!StageTexture2DCopyOnCommandList(device, cmd_list.Get(), rgba_pixels, width, height, cpu_h, created_tex, upload_buf, mip_count) ||
        !created_tex || !upload_buf || FAILED(cmd_list->Close())) {
        if (upload_buf) upload_buf->Release();
        if (created_tex) created_tex->Release();
        (void)InvokeHostFreeSrv(free_fn, srv_cb_ctx, cpu_h.ptr, gpu_h.ptr);
        return false;
    }

    ID3D12CommandList* submit_lists[1] = {cmd_list.Get()};
    queue->ExecuteCommandLists(1u, submit_lists);

    constexpr UINT64 kTargetFence = 1u;
    const bool signaled = SUCCEEDED(queue->Signal(fence.Get(), kTargetFence));
    const FenceWaitStatus fence_st = signaled
        ? QueryOrWaitForFenceStatus(fence.Get(), kTargetFence, 35u, device)
        : (IsDeviceRemoved(device) ? FenceWaitStatus::DeviceRemoved : FenceWaitStatus::Pending);

    if (fence_st == FenceWaitStatus::DeviceRemoved) {
        upload_buf->Release();
        created_tex->Release();
        InvalidatePublicSrvHandles();
        last_upload_fail_stage_ = "device_removed";
        return false;
    }

    const bool done_now  = (fence_st == FenceWaitStatus::Completed);
    ns.d3d12_resource    = created_tex;
    ns.mip_count         = mip_count;
    ns.srv_cpu_ptr[0]    = cpu_h.ptr;
    ns.srv_gpu_ptr[0]    = gpu_h.ptr;
    ns.heap_identity     = cur_heap_id;
    ++allocated_srv_count_;
    bound_srv_user_ctx_ = srv_cb_ctx;
    bound_alloc_srv_fn_ = alloc_fn;
    bound_free_srv_fn_  = free_fn;
    bound_device_ptr_   = reinterpret_cast<std::uintptr_t>(raw_dev);
    bound_queue_ptr_    = reinterpret_cast<std::uintptr_t>(raw_q);
    bound_srv_heap_ptr_ = reinterpret_cast<std::uintptr_t>(raw_heap);

    if (slot == static_cast<std::size_t>(HudSpriteId::FallbackGlyphAtlas1024)) {
        fallback_srv_allocated_.store(true, std::memory_order_release);
    } else if (slot == static_cast<std::size_t>(HudSpriteId::NativeIconsAtlas1024)) {
        native_icons_from_rc_ = true;
    }

    if (done_now) {
        upload_buf->Release();
        const ImTextureID tex_id     = GpuPtrToImTexId(gpu_h.ptr);
        gpu_textures_[slot]          = tex_id;
        gpu_mip_textures_[slot][0]   = tex_id;
        if (slot == static_cast<std::size_t>(HudSpriteId::FallbackGlyphAtlas1024)) {
            fallback_atlas_tex_atomic_.store(gpu_h.ptr, std::memory_order_release);
        } else if (slot == static_cast<std::size_t>(HudSpriteId::NativeIconsAtlas1024)) {
            RecordNativeIconsZoneAUsability(tex_id, true);
            // 同步替换 NativeIconsAtlas1024 后 Zone B 为空白，标记已缓存的动态槽回放上传（零重新读盘）
            MarkPublishedDynamicIconsForReupload();
        }
        g_active_gpu_owner.store(this, std::memory_order_release);
    } else {
        in_flight_.device_ptr                  = reinterpret_cast<std::uintptr_t>(raw_dev);
        in_flight_.queue_ptr                   = reinterpret_cast<std::uintptr_t>(raw_q);
        in_flight_.srv_heap_ptr                = reinterpret_cast<std::uintptr_t>(raw_heap);
        in_flight_.upload_buffers[0]           = upload_buf;
        in_flight_.upload_buffer_count         = 1u;
        in_flight_.cmd_allocator               = cmd_alloc.Detach();
        in_flight_.cmd_list                    = cmd_list.Detach();
        in_flight_.fence                       = signaled ? fence.Detach() : nullptr;
        in_flight_.fence_target_value          = kTargetFence;
        in_flight_.fallback_frames_waited      = 0u;
        in_flight_.staged_slots[0]             = slot;
        in_flight_.staged_gpu_ptrs[0][0]       = gpu_h.ptr;
        in_flight_.staged_gpu_ptrs[0][1]       = 0u;
        in_flight_.staged_gpu_ptrs[0][2]       = 0u;
        in_flight_.staged_count                = 1u;
        in_flight_.staged_fallback_glyph_count = 0u;
        in_flight_.staged_fallback_row_mask    = 0u;
        in_flight_.has_staged_fallback         = false;
        MarkInFlightActive();
    }
    return true;
}

bool D3D12TexManager::HasInFlightUpload() const noexcept {
    if (in_flight_active_atomic_.load(std::memory_order_acquire)) {
        return true;
    }
    for (const auto& batch : retired_batches_) {
        if (batch.active && batch.in_flight.active) {
            return true;
        }
    }
    return false;
}

std::size_t D3D12TexManager::GetPendingRetiredBatchCount() const noexcept {
    std::size_t cnt = 0u;
    for (const auto& batch : retired_batches_) {
        if (batch.active) {
            ++cnt;
        }
    }
    return cnt;
}

D3D12TexManager::SrvHeapBindingIdentity D3D12TexManager::CaptureCurrentHeapIdentity(
    void* raw_dev,
    void* raw_heap) const noexcept {
    SrvHeapBindingIdentity id{};
    id.device_ptr      = (raw_dev != nullptr) ? reinterpret_cast<std::uintptr_t>(raw_dev) : bound_device_ptr_;
    id.srv_heap_ptr    = (raw_heap != nullptr) ? reinterpret_cast<std::uintptr_t>(raw_heap) : bound_srv_heap_ptr_;
    id.heap_generation = bound_heap_generation_;
    id.cpu_base        = bound_heap_start_cpu_;
    id.gpu_base        = bound_heap_start_gpu_;
    id.descriptor_inc  = bound_descriptor_inc_;
    id.heap_capacity   = (bound_heap_capacity_ > 0u) ? bound_heap_capacity_ : 64u;
    return id;
}

D3D12TexManager::SrvHeapBindingIdentity D3D12TexManager::ProbeLiveHeapIdentity(
    void* raw_dev,
    void* raw_heap) const noexcept {
    SrvHeapBindingIdentity id{};
    const auto dev_uptr  = reinterpret_cast<std::uintptr_t>(raw_dev);
    const auto heap_uptr = reinterpret_cast<std::uintptr_t>(raw_heap);
    if (dev_uptr == 0u || heap_uptr == 0u ||
        !VerifyComInterfaceGuid(dev_uptr, kIidD3D12Device) ||
        !VerifyComInterfaceGuid(heap_uptr, kIidD3D12DescriptorHeap)) {
        return id;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE cpu0{0u};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu0{0u};
    UINT inc = 0u;
    UINT cap = 0u;
    const bool ok_query = safe_mem::SafeInvokeVoid([&]() noexcept {
        auto* heap_com = static_cast<ID3D12DescriptorHeap*>(raw_heap);
        auto* dev_com  = static_cast<ID3D12Device*>(raw_dev);
        cpu0 = heap_com->GetCPUDescriptorHandleForHeapStart();
        gpu0 = heap_com->GetGPUDescriptorHandleForHeapStart();
        const D3D12_DESCRIPTOR_HEAP_DESC hdesc = heap_com->GetDesc();
        if (hdesc.NumDescriptors > 0u && hdesc.NumDescriptors <= kMaxReasonableSrvHeapDescriptors) {
            cap = hdesc.NumDescriptors;
        }
        inc = dev_com->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }, "texmgr_probe_live_heap_id");
    if (!ok_query || cpu0.ptr == 0u || gpu0.ptr == 0u || inc == 0u || cap == 0u) {
        return id;
    }

    id.device_ptr     = dev_uptr;
    id.srv_heap_ptr   = heap_uptr;
    id.cpu_base       = static_cast<std::uint64_t>(cpu0.ptr);
    id.gpu_base       = gpu0.ptr;
    id.descriptor_inc = static_cast<std::uint32_t>(inc);
    id.heap_capacity  = static_cast<std::uint32_t>(cap);

    if (heap_uptr == bound_srv_heap_ptr_ &&
        id.cpu_base == bound_heap_start_cpu_ &&
        id.gpu_base == bound_heap_start_gpu_ &&
        id.descriptor_inc == bound_descriptor_inc_ &&
        id.heap_capacity == bound_heap_capacity_) {
        id.heap_generation = bound_heap_generation_;
    } else {
        id.heap_generation = 0u;
    }
    return id;
}

bool D3D12TexManager::TryRetireSingleBatch(RetiredTextureBatch& batch, bool wait_blocking) noexcept {
    if (!batch.active) {
        return true;
    }

    ID3D12Device*       ret_dev = nullptr;
    ID3D12CommandQueue* ret_q   = nullptr;
    if (batch.heap_identity.device_ptr != 0u &&
        VerifyComInterfaceGuid(batch.heap_identity.device_ptr, kIidD3D12Device)) {
        ret_dev = reinterpret_cast<ID3D12Device*>(batch.heap_identity.device_ptr);
        if (batch.queue_ptr != 0u &&
            VerifyDirectCommandQueue(batch.queue_ptr, 0u, batch.heap_identity.device_ptr, batch.heap_identity.srv_heap_ptr)) {
            ret_q = reinterpret_cast<ID3D12CommandQueue*>(batch.queue_ptr);
        }
    }

    const DWORD wait_ms   = static_cast<DWORD>(blocking_wait_timeout_ms_);
    bool device_removed   = IsDeviceRemoved(ret_dev);
    bool inflight_cleared = !batch.in_flight.active || device_removed;

    // 1. 若该批次携带旧 in_flight 上传，先按其真实提交队列轮询已有 Fence（绝不每轮重建 Fence 覆盖 Signal，亦绝不跨队列错认！）
    if (!inflight_cleared) {
        const std::uintptr_t if_dev_ptr =
            (batch.in_flight.device_ptr != 0u) ? batch.in_flight.device_ptr : batch.heap_identity.device_ptr;
        const std::uintptr_t if_q_ptr =
            (batch.in_flight.queue_ptr != 0u) ? batch.in_flight.queue_ptr : batch.queue_ptr;
        const std::uintptr_t if_heap_ptr =
            (batch.in_flight.srv_heap_ptr != 0u) ? batch.in_flight.srv_heap_ptr : batch.heap_identity.srv_heap_ptr;

        ID3D12Device*       if_dev = ret_dev;
        ID3D12CommandQueue* if_q   = ret_q;
        if (if_dev_ptr != batch.heap_identity.device_ptr || if_q_ptr != batch.queue_ptr) {
            if_dev = nullptr;
            if_q   = nullptr;
            if (if_dev_ptr != 0u && VerifyComInterfaceGuid(if_dev_ptr, kIidD3D12Device)) {
                if_dev = reinterpret_cast<ID3D12Device*>(if_dev_ptr);
                if (if_q_ptr != 0u && VerifyDirectCommandQueue(if_q_ptr, 0u, if_dev_ptr, if_heap_ptr)) {
                    if_q = reinterpret_cast<ID3D12CommandQueue*>(if_q_ptr);
                }
            }
        }
        if (IsDeviceRemoved(if_dev)) {
            inflight_cleared = true;
        }

        auto* fence = static_cast<ID3D12Fence*>(batch.in_flight.fence);
        if (!inflight_cleared && fence != nullptr) {
            const FenceWaitStatus fst = QueryOrWaitForFenceStatus(
                fence, batch.in_flight.fence_target_value, wait_blocking ? wait_ms : 0u, if_dev);
            if (fst == FenceWaitStatus::DeviceRemoved) {
                if (if_dev == ret_dev) {
                    device_removed = true;
                }
                inflight_cleared = true;
            } else if (fst == FenceWaitStatus::Completed) {
                inflight_cleared = true;
            }
        } else if (!inflight_cleared && if_dev != nullptr && if_q != nullptr) {
            // 仅在 batch.in_flight.fence 为空时补建一次并持久化保存在 batch.in_flight.fence
            ScopedComPtr<ID3D12Fence> once_fence{};
            bool signaled = false;
            (void)safe_mem::SafeInvokeVoid([&]() noexcept {
                if (SUCCEEDED(if_dev->CreateFence(0u, D3D12_FENCE_FLAG_NONE, kIidD3D12Fence, once_fence.PutVoid())) &&
                    once_fence) {
                    signaled = SUCCEEDED(if_q->Signal(once_fence.Get(), 1u));
                }
            }, "texmgr_retire_inflight_once_fence");
            if (signaled && once_fence) {
                batch.in_flight.fence              = once_fence.Detach();
                batch.in_flight.fence_target_value = 1u;
                const FenceWaitStatus fst = QueryOrWaitForFenceStatus(
                    static_cast<ID3D12Fence*>(batch.in_flight.fence),
                    1u,
                    wait_blocking ? wait_ms : 0u,
                    if_dev);
                if (fst == FenceWaitStatus::DeviceRemoved) {
                    if (if_dev == ret_dev) {
                        device_removed = true;
                    }
                    inflight_cleared = true;
                } else if (fst == FenceWaitStatus::Completed) {
                    inflight_cleared = true;
                }
            } else if (IsDeviceRemoved(if_dev)) {
                if (if_dev == ret_dev) {
                    device_removed = true;
                }
                inflight_cleared = true;
            }
        }

        if (inflight_cleared) {
            for (std::size_t i = 0u; i < batch.in_flight.upload_buffer_count; ++i) {
                if (batch.in_flight.upload_buffers[i] != nullptr) {
                    static_cast<ID3D12Resource*>(batch.in_flight.upload_buffers[i])->Release();
                    batch.in_flight.upload_buffers[i] = nullptr;
                }
            }
            if (batch.in_flight.cmd_list != nullptr) {
                static_cast<ID3D12GraphicsCommandList*>(batch.in_flight.cmd_list)->Release();
                batch.in_flight.cmd_list = nullptr;
            }
            if (batch.in_flight.cmd_allocator != nullptr) {
                static_cast<ID3D12CommandAllocator*>(batch.in_flight.cmd_allocator)->Release();
                batch.in_flight.cmd_allocator = nullptr;
            }
            if (batch.in_flight.fence != nullptr) {
                static_cast<ID3D12Fence*>(batch.in_flight.fence)->Release();
                batch.in_flight.fence = nullptr;
            }
            batch.in_flight = InFlightUploadBatch{};
        } else {
            return false;
        }
    }

    // 2. [Aud-B #3] 单复用 retire_fence 机制：每批次仅创建并 Signal 一次，后续轮询仅查同一个 retire_fence->GetCompletedValue()！
    bool queue_safe = device_removed;
    if (!queue_safe && ret_dev != nullptr && ret_q != nullptr) {
        if (batch.retire_fence == nullptr) {
            ScopedComPtr<ID3D12Fence> rf{};
            (void)safe_mem::SafeInvokeVoid([&]() noexcept {
                (void)ret_dev->CreateFence(0u, D3D12_FENCE_FLAG_NONE, kIidD3D12Fence, rf.PutVoid());
            }, "texmgr_create_retire_fence");
            if (rf) {
                batch.retire_fence          = rf.Detach();
                batch.retire_fence_target   = 1u;
                batch.retire_fence_signaled = false;
            }
        }
        if (batch.retire_fence != nullptr && !batch.retire_fence_signaled) {
            bool sig_ok = false;
            (void)safe_mem::SafeInvokeVoid([&]() noexcept {
                sig_ok = SUCCEEDED(ret_q->Signal(
                    static_cast<ID3D12Fence*>(batch.retire_fence),
                    batch.retire_fence_target));
            }, "texmgr_signal_retire_fence_once");
            batch.retire_fence_signaled = sig_ok;
        }
        if (batch.retire_fence != nullptr && batch.retire_fence_signaled) {
            const FenceWaitStatus fst = QueryOrWaitForFenceStatus(
                static_cast<ID3D12Fence*>(batch.retire_fence),
                batch.retire_fence_target,
                wait_blocking ? wait_ms : 0u,
                ret_dev);
            if (fst == FenceWaitStatus::Completed || fst == FenceWaitStatus::DeviceRemoved) {
                queue_safe = true;
            }
        } else if (IsDeviceRemoved(ret_dev)) {
            queue_safe = true;
        }
    }
    if (!queue_safe) {
        return false;
    }

    if (batch.retire_fence != nullptr) {
        static_cast<ID3D12Fence*>(batch.retire_fence)->Release();
        batch.retire_fence = nullptr;
    }

    // 3. [Aud-B #1] 严格核对当前活跃堆身份（device, heap, heap_generation, cpu_base, gpu_base, inc, capacity）
    //    及抽象宿主 D3D12 提供器快照与每个描述符范围，全部匹配时才调用 InvokeHostFreeSrv，否则直接丢弃旧堆脏记录！
    bool host_still_on_batch_heap = (batch.held_srv_count > 0u);
    std::uintptr_t cur_dev_ptr  = (bound_device_ptr_ != 0u) ? bound_device_ptr_ : batch.heap_identity.device_ptr;
    std::uintptr_t cur_heap_ptr = (bound_srv_heap_ptr_ != 0u) ? bound_srv_heap_ptr_ : batch.heap_identity.srv_heap_ptr;

    if (host_still_on_batch_heap && d3d12_provider_.query_context_fn != nullptr) {
        HostD3D12ContextSnapshot cur_ctx{};
        bool queried = false;
        const bool safe_ok = safe_mem::SafeInvokeVoid([&]() noexcept {
            queried = d3d12_provider_.query_context_fn(&cur_ctx, d3d12_provider_.user_ctx);
        }, "texmgr_retire_query_ctx");
        if (!safe_ok || !queried || !cur_ctx.dx12_ready ||
            reinterpret_cast<std::uintptr_t>(cur_ctx.device) != batch.heap_identity.device_ptr ||
            reinterpret_cast<std::uintptr_t>(cur_ctx.srv_heap) != batch.heap_identity.srv_heap_ptr ||
            (cur_ctx.heap_generation != 0u && bound_provider_heap_gen_ != 0u &&
             cur_ctx.heap_generation != bound_provider_heap_gen_)) {
            host_still_on_batch_heap = false;
        } else {
            cur_dev_ptr  = reinterpret_cast<std::uintptr_t>(cur_ctx.device);
            cur_heap_ptr = reinterpret_cast<std::uintptr_t>(cur_ctx.srv_heap);
        }
    }

    SrvHeapBindingIdentity live_heap_id = ProbeLiveHeapIdentity(
        reinterpret_cast<void*>(cur_dev_ptr),
        reinterpret_cast<void*>(cur_heap_ptr));
    if (host_still_on_batch_heap &&
        live_heap_id.heap_generation == 0u &&
        (bound_heap_generation_ == 0u || bound_heap_generation_ == batch.heap_identity.heap_generation) &&
        live_heap_id.device_ptr == batch.heap_identity.device_ptr &&
        live_heap_id.srv_heap_ptr == batch.heap_identity.srv_heap_ptr &&
        live_heap_id.cpu_base == batch.heap_identity.cpu_base &&
        live_heap_id.gpu_base == batch.heap_identity.gpu_base &&
        live_heap_id.descriptor_inc == batch.heap_identity.descriptor_inc &&
        live_heap_id.heap_capacity == batch.heap_identity.heap_capacity) {
        live_heap_id.heap_generation = batch.heap_identity.heap_generation;
    }

    void* const srv_cb_ctx =
        (batch.srv_user_ctx != nullptr) ? batch.srv_user_ctx : d3d12_provider_.user_ctx;
    HostFreeSrvDescriptorFn const free_srv_fn =
        (batch.free_srv_fn != nullptr) ? batch.free_srv_fn : d3d12_provider_.free_srv_fn;

    for (std::size_t i = 0u; i < kSpriteSlotCount; ++i) {
        NativeGpuTextureSlot& ns = batch.slots[i];
        const SrvHeapBindingIdentity& slot_heap_id =
            ns.heap_identity.Valid() ? ns.heap_identity : batch.heap_identity;
        const bool slot_matches_live =
            host_still_on_batch_heap && slot_heap_id.MatchesLiveHeap(live_heap_id);

        for (std::uint32_t m = 0u; m < kMaxMipSrvLevels; ++m) {
            if (slot_matches_live && free_srv_fn != nullptr &&
                ns.srv_cpu_ptr[m] != 0u && ns.srv_gpu_ptr[m] != 0u &&
                slot_heap_id.IsDescriptorInValidRange(ns.srv_cpu_ptr[m], ns.srv_gpu_ptr[m])) {
                (void)InvokeHostFreeSrv(free_srv_fn, srv_cb_ctx, ns.srv_cpu_ptr[m], ns.srv_gpu_ptr[m]);
            }
            ns.srv_cpu_ptr[m] = 0u;
            ns.srv_gpu_ptr[m] = 0u;
        }
        if (ns.d3d12_resource != nullptr) {
            static_cast<ID3D12Resource*>(ns.d3d12_resource)->Release();
            ns.d3d12_resource = nullptr;
        }
        ns = NativeGpuTextureSlot{};
    }

    if (allocated_srv_count_ >= batch.held_srv_count) {
        allocated_srv_count_ -= batch.held_srv_count;
    } else {
        allocated_srv_count_ = 0u;
    }
    batch = RetiredTextureBatch{};
    return true;
}

bool D3D12TexManager::TryRetirePendingLedger(bool wait_blocking) noexcept {
    bool all_cleared = true;
    for (auto& batch : retired_batches_) {
        if (batch.active && !TryRetireSingleBatch(batch, wait_blocking)) {
            all_cleared = false;
        }
    }
    return all_cleared;
}

bool D3D12TexManager::ParkUnretiredIntoPendingLedger(bool same_heap) noexcept {
    (void)TryRetirePendingLedger(false);

    bool        any_active_native = in_flight_.active;
    std::size_t active_srvs       = 0u;
    for (const auto& ns : native_slots_) {
        if (ns.d3d12_resource != nullptr) {
            any_active_native = true;
        }
        for (std::uint32_t m = 0u; m < kMaxMipSrvLevels; ++m) {
            if (ns.srv_cpu_ptr[m] != 0u && ns.srv_gpu_ptr[m] != 0u) {
                any_active_native = true;
                ++active_srvs;
            }
        }
    }

    if (any_active_native) {
        RetiredTextureBatch* target_batch = nullptr;
        for (auto& batch : retired_batches_) {
            if (!batch.active) {
                target_batch = &batch;
                break;
            }
        }
        if (target_batch == nullptr) {
            // 8 槽队列全满时尝试阻塞排空回收一个空槽
            (void)TryRetirePendingLedger(true);
            for (auto& batch : retired_batches_) {
                if (!batch.active) {
                    target_batch = &batch;
                    break;
                }
            }
        }
        if (target_batch == nullptr) {
            // [Aud-B #2] 若 8 槽退役队列全部占满且阻塞排空仍未腾出槽位：
            // 严禁丢弃 native_slots_ COM 指针或清空当前绑定，以防孤立旧 GPU 资源并跨设备混用！
            gpu_hang_detected_      = true;
            last_upload_fail_stage_ = "gpu_hang";
            return false;
        }

        // 成功定位空闲退役批次槽位：完整转移所有 COM 资源与堆身份见证后再清空活跃绑定！
        const std::uintptr_t park_dev_ptr =
            (bound_device_ptr_ != 0u) ? bound_device_ptr_ : in_flight_.device_ptr;
        const std::uintptr_t park_heap_ptr =
            (bound_srv_heap_ptr_ != 0u) ? bound_srv_heap_ptr_ : in_flight_.srv_heap_ptr;
        const std::uintptr_t park_q_ptr =
            (bound_queue_ptr_ != 0u) ? bound_queue_ptr_ : in_flight_.queue_ptr;
        target_batch->active                = true;
        target_batch->heap_identity         = CaptureCurrentHeapIdentity(
            reinterpret_cast<void*>(park_dev_ptr),
            reinterpret_cast<void*>(park_heap_ptr));
        target_batch->queue_ptr             = park_q_ptr;
        target_batch->srv_user_ctx          = bound_srv_user_ctx_;
        target_batch->free_srv_fn           = bound_free_srv_fn_;
        target_batch->held_srv_count        = same_heap ? active_srvs : 0u;
        target_batch->retire_fence          = nullptr;
        target_batch->retire_fence_target   = 1u;
        target_batch->retire_fence_signaled = false;
        target_batch->in_flight             = in_flight_;
        target_batch->in_flight.staged_count                = 0u;
        target_batch->in_flight.staged_fallback_glyph_count = 0u;
        target_batch->in_flight.staged_fallback_row_mask    = 0u;
        target_batch->in_flight.staged_dynamic_slot_mask    = 0u;
        target_batch->in_flight.has_staged_fallback         = false;
        for (std::size_t i = 0u; i < kSpriteSlotCount; ++i) {
            target_batch->slots[i] = native_slots_[i];
            native_slots_[i]       = NativeGpuTextureSlot{};
        }
        native_icons_from_rc_ = false;
        ClearInFlightState();
        heap_inplace_probe_frames_ = 0u;
        fallback_atlas_tex_atomic_.store(0u, std::memory_order_release);
        fallback_srv_allocated_.store(false, std::memory_order_release);
        fallback_uploaded_glyph_count_.store(0u, std::memory_order_release);
        fallback_uploaded_row_mask_.store(0u, std::memory_order_release);
        fallback_last_upload_ok_.store(false, std::memory_order_release);
        // 入队时立即非阻塞尝试首次 Signal 单复用 retire_fence
        (void)TryRetireSingleBatch(*target_batch, false);
    }

    std::size_t total_held_srvs = 0u;
    for (auto& batch : retired_batches_) {
        if (batch.active) {
            if (!same_heap) {
                batch.held_srv_count = 0u;
            }
            total_held_srvs += batch.held_srv_count;
        }
    }

    allocated_srv_count_     = total_held_srvs;
    gpu_hang_detected_       = false;
    bound_srv_user_ctx_      = nullptr;
    bound_alloc_srv_fn_      = nullptr;
    bound_free_srv_fn_       = nullptr;
    bound_device_ptr_        = 0u;
    bound_queue_ptr_         = 0u;
    bound_srv_heap_ptr_      = 0u;
    bound_heap_start_cpu_    = 0u;
    bound_heap_start_gpu_    = 0u;
    bound_descriptor_inc_    = 0u;
    bound_heap_capacity_     = 64u;
    bound_heap_generation_   = 0u;
    bound_provider_heap_gen_ = 0u;
    return true;
}

bool D3D12TexManager::DetectDeviceOrHeapSwitch(
    ImDrawList* draw_list,
    bool* out_transient_unready) const noexcept {
    (void)draw_list;
    if (out_transient_unready != nullptr) {
        *out_transient_unready = false;
    }
    if (using_external_uploader_) {
        return false;
    }
    const std::uintptr_t active_heap_ptr = bound_srv_heap_ptr_;
    if (bound_device_ptr_ == 0u && active_heap_ptr == 0u) {
        return false;
    }

    if (d3d12_provider_.query_context_fn != nullptr) {
        HostD3D12ContextSnapshot cur_ctx{};
        bool queried = false;
        const bool safe_ok = safe_mem::SafeInvokeVoid([&]() noexcept {
            queried = d3d12_provider_.query_context_fn(&cur_ctx, d3d12_provider_.user_ctx);
        }, "texmgr_detect_switch_query_ctx");
        if (!safe_ok || !queried || !cur_ctx.dx12_ready) {
            if (out_transient_unready != nullptr) {
                *out_transient_unready = true;
            }
        } else {
            const auto cur_dev  = reinterpret_cast<std::uintptr_t>(cur_ctx.device);
            const auto cur_q    = reinterpret_cast<std::uintptr_t>(cur_ctx.command_queue);
            const auto cur_heap = reinterpret_cast<std::uintptr_t>(cur_ctx.srv_heap);
            if (cur_dev == 0u ||
                (bound_device_ptr_ != 0u && cur_dev != bound_device_ptr_) ||
                cur_heap == 0u ||
                (active_heap_ptr != 0u && cur_heap != active_heap_ptr) ||
                (bound_queue_ptr_ != 0u && cur_q != 0u && cur_q != bound_queue_ptr_) ||
                (cur_ctx.heap_generation != 0u && bound_provider_heap_gen_ != 0u &&
                 cur_ctx.heap_generation != bound_provider_heap_gen_)) {
                return true;
            }
        }
    } else if (out_transient_unready != nullptr) {
        *out_transient_unready = true;
    }

    // 检查 SRV 描述符堆是否在相同指针地址上被原地销毁重建（cpu0 / gpu0 / NumDescriptors 变化或变为 0）
    // 稳态（embedded_atlases_uploaded_ == true 且无瞬态未就绪/在途上传/卡死）下分频至每 60 帧检 1 次，
    // 消除每帧 COM GUID QueryInterface + GetCPUDescriptorHandleForHeapStart + GetDesc 虚表探针开销；
    // 异常、未就绪或切换时立即检测！
    if (active_heap_ptr != 0u && bound_heap_start_cpu_ != 0u && bound_heap_start_gpu_ != 0u) {
        const bool transient_flag = (out_transient_unready != nullptr && *out_transient_unready);
        bool should_probe_inplace = true;
        if (embedded_atlases_uploaded_ &&
            !in_flight_.active &&
            !gpu_hang_detected_.load(std::memory_order_acquire) &&
            !transient_flag) {
            ++heap_inplace_probe_frames_;
            if (heap_inplace_probe_frames_ < 60u) {
                should_probe_inplace = false;
            } else {
                heap_inplace_probe_frames_ = 0u;
            }
        } else {
            heap_inplace_probe_frames_ = 0u;
        }
        if (should_probe_inplace) {
            if (!VerifyComInterfaceGuid(active_heap_ptr, kIidD3D12DescriptorHeap)) {
                return true;
            }
            D3D12_CPU_DESCRIPTOR_HANDLE cpu0{0u};
            D3D12_GPU_DESCRIPTOR_HANDLE gpu0{0u};
            UINT cap = 0u;
            const bool ok_query = safe_mem::SafeInvokeVoid([&]() noexcept {
                auto* heap_com = reinterpret_cast<ID3D12DescriptorHeap*>(active_heap_ptr);
                cpu0 = heap_com->GetCPUDescriptorHandleForHeapStart();
                gpu0 = heap_com->GetGPUDescriptorHandleForHeapStart();
                const D3D12_DESCRIPTOR_HEAP_DESC hdesc = heap_com->GetDesc();
                if (hdesc.NumDescriptors > 0u && hdesc.NumDescriptors <= kMaxReasonableSrvHeapDescriptors) {
                    cap = hdesc.NumDescriptors;
                }
            }, "texmgr_check_heap_start_switch");
            if (!ok_query ||
                cpu0.ptr == 0u ||
                gpu0.ptr == 0u ||
                cap == 0u ||
                static_cast<std::uint64_t>(cpu0.ptr) != bound_heap_start_cpu_ ||
                gpu0.ptr != bound_heap_start_gpu_ ||
                (bound_heap_capacity_ != 0u && static_cast<std::uint32_t>(cap) != bound_heap_capacity_)) {
                return true;
            }
        }
    }

    return false;
}

void D3D12TexManager::ReleaseAllGpuTextures() noexcept {
    // 1. 第一时间清空所有对外暴露的公共 SRV 句柄（若是外部上传器则先回调销毁），并立即递增 tex_epoch_，
    //    确保即使后续 GPU 队列暂未排空而延迟释放底层 ID3D12Resource，上层也绝不会读到“旧堆脏句柄 + 新 tex_epoch_”！
    const ImTextureID prev_native_tex =
        gpu_textures_[static_cast<std::size_t>(HudSpriteId::NativeIconsAtlas1024)];
    ClearDegradedNativeIconsIfMatches(prev_native_tex);
    if (using_external_uploader_ && destroy_tex_fn_ != nullptr) {
        for (std::size_t i = 0; i < kSpriteSlotCount; ++i) {
            const ImTextureID main_tex = gpu_textures_[i];
            bool main_destroyed = false;
            for (std::uint32_t m = 0u; m < kMaxMipSrvLevels; ++m) {
                const ImTextureID mt = gpu_mip_textures_[i][m];
                if (mt != ImTextureID{0}) {
                    if (mt == main_tex) {
                        if (!main_destroyed) {
                            destroy_tex_fn_(mt, uploader_user_ctx_);
                            main_destroyed = true;
                        }
                    } else {
                        destroy_tex_fn_(mt, uploader_user_ctx_);
                    }
                    gpu_mip_textures_[i][m] = ImTextureID{0};
                }
            }
            if (main_tex != ImTextureID{0} && !main_destroyed) {
                destroy_tex_fn_(main_tex, uploader_user_ctx_);
            }
            gpu_textures_[i] = ImTextureID{0};
        }
    }
    InvalidatePublicSrvHandles();

    const bool retired_cleared   = TryRetirePendingLedger(true);
    const bool in_flight_cleared = PollInFlightUpload(true);

    bool any_native = false;
    for (const auto& ns : native_slots_) {
        if (ns.d3d12_resource != nullptr ||
            ns.srv_cpu_ptr[0] != 0u || ns.srv_cpu_ptr[1] != 0u || ns.srv_cpu_ptr[2] != 0u) {
            any_native = true;
            break;
        }
    }

    if (any_native) {
        // 先在 RefreshNativeD3D12Context 覆盖 bound_heap_start_* 之前快照原绑定堆身份见证！
        const SrvHeapBindingIdentity saved_bound_heap_id = CaptureCurrentHeapIdentity(
            reinterpret_cast<void*>(bound_device_ptr_),
            reinterpret_cast<void*>(bound_srv_heap_ptr_));

        HostD3D12ContextSnapshot live_ctx{};
        HostAllocSrvDescriptorFn live_alloc = nullptr;
        HostFreeSrvDescriptorFn  live_free  = nullptr;
        const char* const saved_stage = last_upload_fail_stage_;
        bool ctx_alive = RefreshNativeD3D12Context(live_ctx, live_alloc, live_free);
        last_upload_fail_stage_ = saved_stage;

        void* live_dev  = live_ctx.device;
        void* live_q    = live_ctx.command_queue;
        void* live_heap = live_ctx.srv_heap;

        if (!ctx_alive && bound_device_ptr_ != 0u && bound_queue_ptr_ != 0u && bound_srv_heap_ptr_ != 0u) {
            bool host_mismatch = false;
            if (d3d12_provider_.query_context_fn != nullptr) {
                HostD3D12ContextSnapshot check_ctx{};
                bool queried = false;
                const bool safe_ok = safe_mem::SafeInvokeVoid([&]() noexcept {
                    queried = d3d12_provider_.query_context_fn(&check_ctx, d3d12_provider_.user_ctx);
                }, "texmgr_release_check_ctx");
                if (safe_ok && queried) {
                    const auto cdev  = reinterpret_cast<std::uintptr_t>(check_ctx.device);
                    const auto cheap = reinterpret_cast<std::uintptr_t>(check_ctx.srv_heap);
                    if ((cdev != 0u && cdev != bound_device_ptr_) ||
                        (cheap != 0u && cheap != bound_srv_heap_ptr_)) {
                        host_mismatch = true;
                    }
                }
            }

            if (!host_mismatch &&
                VerifyComInterfaceGuid(bound_device_ptr_, kIidD3D12Device) &&
                VerifyComInterfaceGuid(bound_srv_heap_ptr_, kIidD3D12DescriptorHeap)) {
                live_dev              = reinterpret_cast<void*>(bound_device_ptr_);
                live_q                = reinterpret_cast<void*>(bound_queue_ptr_);
                live_heap             = reinterpret_cast<void*>(bound_srv_heap_ptr_);
                live_free             = bound_free_srv_fn_;
                live_ctx.srv_user_ctx = bound_srv_user_ctx_;
                ctx_alive             = true;
            }
        }

        // [Aud-B #1] 实时探测 live_heap 的真实 (device, heap, cpu_base, gpu_base, inc, capacity) 并与原绑定身份核对
        SrvHeapBindingIdentity live_heap_id = ProbeLiveHeapIdentity(live_dev, live_heap);
        if (saved_bound_heap_id.Valid() &&
            live_heap_id.heap_generation == 0u &&
            (bound_heap_generation_ == 0u || bound_heap_generation_ == saved_bound_heap_id.heap_generation) &&
            live_heap_id.device_ptr == saved_bound_heap_id.device_ptr &&
            live_heap_id.srv_heap_ptr == saved_bound_heap_id.srv_heap_ptr &&
            live_heap_id.cpu_base == saved_bound_heap_id.cpu_base &&
            live_heap_id.gpu_base == saved_bound_heap_id.gpu_base &&
            live_heap_id.descriptor_inc == saved_bound_heap_id.descriptor_inc &&
            live_heap_id.heap_capacity == saved_bound_heap_id.heap_capacity) {
            live_heap_id.heap_generation = saved_bound_heap_id.heap_generation;
        }
        const bool same_heap = ctx_alive && saved_bound_heap_id.MatchesLiveHeap(live_heap_id);

        // 严格核验归属当前资源的原绑定 GPU 命令队列已真正排空（或设备已进入 DeviceRemoved 态），
        // 绝不忽略 WaitForCommandQueueIdle 返回值，也绝不在 bound_queue_ptr_ 校验失败时换用不相干的新 live_q 假装已排空！
        ID3D12Device* drain_dev = nullptr;
        ID3D12CommandQueue* drain_q = nullptr;
        if (bound_device_ptr_ != 0u && VerifyComInterfaceGuid(bound_device_ptr_, kIidD3D12Device)) {
            drain_dev = reinterpret_cast<ID3D12Device*>(bound_device_ptr_);
            if (bound_queue_ptr_ != 0u) {
                if (VerifyDirectCommandQueue(bound_queue_ptr_, 0u, bound_device_ptr_, bound_srv_heap_ptr_)) {
                    drain_q = reinterpret_cast<ID3D12CommandQueue*>(bound_queue_ptr_);
                }
            } else if (same_heap && live_q != nullptr &&
                       VerifyDirectCommandQueue(reinterpret_cast<std::uintptr_t>(live_q), 0u, bound_device_ptr_, bound_srv_heap_ptr_)) {
                drain_q = static_cast<ID3D12CommandQueue*>(live_q);
            }
        }

        bool gpu_safe_to_release = false;
        if (in_flight_cleared && drain_dev != nullptr) {
            if (IsDeviceRemoved(drain_dev)) {
                gpu_safe_to_release = true;
            } else if (drain_q != nullptr) {
                const DWORD drain_ms = gpu_hang_detected_
                                           ? std::min<DWORD>(static_cast<DWORD>(blocking_wait_timeout_ms_), 50u)
                                           : static_cast<DWORD>(blocking_wait_timeout_ms_);
                gpu_safe_to_release = WaitForCommandQueueIdle(drain_dev, drain_q, drain_ms) ||
                                      IsDeviceRemoved(drain_dev);
            }
        }

        if (!gpu_safe_to_release) {
            // 队列极端卡死且设备仍存活：记录告警并跳过仍被 GPU 占用的纹理/描述符销毁，
            // 保留 native_slots_ / bound_* 台账（等待后续队列恢复后再安全归还，绝不越前强拆导致共存插件复写或 GPU UAF）！
            ++deferred_unsafe_release_count_;
            gpu_hang_detected_      = true;
            last_upload_fail_stage_ = "gpu_hang";
            LogD3D12DiagnosticWarn(
                "[Icefeather][D3D12TexManager][WARN] ReleaseAllGpuTextures GPU 队列排空失败且设备未移除，已跳过不安全的 FreeSrvDescriptor 与 ID3D12Resource::Release 以防止 GPU UAF。\n");
            return;
        }

        gpu_hang_detected_ = false;

        void* const srv_cb_ctx =
            (live_ctx.srv_user_ctx != nullptr)
                ? live_ctx.srv_user_ctx
                : ((bound_srv_user_ctx_ != nullptr) ? bound_srv_user_ctx_ : d3d12_provider_.user_ctx);
        HostFreeSrvDescriptorFn const free_srv_fn =
            (live_free != nullptr)
                ? live_free
                : ((bound_free_srv_fn_ != nullptr) ? bound_free_srv_fn_ : d3d12_provider_.free_srv_fn);

        // GPU 已确认完全排空（或设备已移除）：逐槽核对堆身份与描述符范围后归还 SRV，不匹配旧堆则直接丢弃本地脏记录！
        for (std::size_t i = 0; i < kSpriteSlotCount; ++i) {
            NativeGpuTextureSlot& ns = native_slots_[i];
            const SrvHeapBindingIdentity& slot_heap_id =
                ns.heap_identity.Valid() ? ns.heap_identity : saved_bound_heap_id;
            const bool slot_matches_live = same_heap && slot_heap_id.MatchesLiveHeap(live_heap_id);

            for (std::uint32_t m = 0u; m < kMaxMipSrvLevels; ++m) {
                if (slot_matches_live && free_srv_fn != nullptr &&
                    ns.srv_cpu_ptr[m] != 0u && ns.srv_gpu_ptr[m] != 0u &&
                    slot_heap_id.IsDescriptorInValidRange(ns.srv_cpu_ptr[m], ns.srv_gpu_ptr[m])) {
                    (void)InvokeHostFreeSrv(free_srv_fn, srv_cb_ctx, ns.srv_cpu_ptr[m], ns.srv_gpu_ptr[m]);
                }
                ns.srv_cpu_ptr[m]       = 0u;
                ns.srv_gpu_ptr[m]       = 0u;
                gpu_mip_textures_[i][m] = ImTextureID{0};
            }
            if (ns.d3d12_resource != nullptr) {
                static_cast<ID3D12Resource*>(ns.d3d12_resource)->Release();
                ns.d3d12_resource = nullptr;
            }
            ns               = NativeGpuTextureSlot{};
            gpu_textures_[i] = ImTextureID{0};
        }
        native_icons_from_rc_ = false;
    }

    if (!in_flight_cleared || !retired_cleared) {
        return;
    }

    native_icons_from_rc_           = false;
    gpu_hang_detected_              = false;
    heap_inplace_probe_frames_      = 0u;
    allocated_srv_count_            = 0u;
    fallback_atlas_tex_atomic_.store(0u, std::memory_order_release);
    fallback_srv_allocated_.store(false, std::memory_order_release);
    fallback_uploaded_glyph_count_.store(0u, std::memory_order_release);
    fallback_uploaded_row_mask_.store(0u, std::memory_order_release);
    fallback_last_upload_ok_.store(false, std::memory_order_release);
    bound_srv_user_ctx_      = nullptr;
    bound_alloc_srv_fn_      = nullptr;
    bound_free_srv_fn_       = nullptr;
    bound_device_ptr_        = 0u;
    bound_queue_ptr_         = 0u;
    bound_srv_heap_ptr_      = 0u;
    bound_heap_start_cpu_    = 0u;
    bound_heap_start_gpu_    = 0u;
    bound_descriptor_inc_    = 0u;
    bound_heap_capacity_     = 64u;
    bound_heap_generation_   = 0u;
    bound_provider_heap_gen_ = 0u;
}

namespace {
#if defined(_WIN32) && IF_TEXMGR_HAS_EMBEDDED_TEXTURES && IF_TEXMGR_HAS_LOSSLESS_RC
[[nodiscard]] bool TryInflateLosslessRcAtlas(
    void* self_module,
    int rc_id,
    std::uint8_t* out_rgba,
    std::size_t expected_raw_bytes,
    std::uint32_t expected_crc32) noexcept {
    if (!out_rgba || expected_raw_bytes == 0u) {
        return false;
    }
    HMODULE hMod = static_cast<HMODULE>(self_module);
    if (!hMod) {
        (void)::GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&TryInflateLosslessRcAtlas),
            &hMod);
    }
    if (!hMod) {
        return false;
    }
    HRSRC hRes = ::FindResourceW(hMod, MAKEINTRESOURCEW(rc_id), MAKEINTRESOURCEW(10)); // RT_RCDATA = 10
    if (!hRes) {
        return false;
    }
    const DWORD comp_size = ::SizeofResource(hMod, hRes);
    if (comp_size == 0u) {
        return false;
    }
    HGLOBAL hGlob = ::LoadResource(hMod, hRes);
    if (!hGlob) {
        return false;
    }
    const auto* comp_bytes = static_cast<const std::uint8_t*>(::LockResource(hGlob));
    if (!comp_bytes) {
        return false;
    }
    std::size_t written = 0u;
    if (!textures::detail::RawInflateBuffer(comp_bytes, comp_size, out_rgba, expected_raw_bytes, &written) ||
        written != expected_raw_bytes) {
        return false;
    }
    return textures::detail::ComputeCrc32(out_rgba, written) == expected_crc32;
}
#endif
} // namespace

unsigned long __stdcall D3D12TexManager::AsyncAtlasPrepThreadProc(void* param) noexcept {
    auto* ctx = static_cast<AsyncAtlasPrepContext*>(param);
    if (ctx == nullptr) {
        return 0u;
    }

#if defined(_WIN32) && IF_TEXMGR_HAS_EMBEDDED_TEXTURES
    auto is_cancelled = [&]() noexcept -> bool {
        return ctx->cancel_requested.load(std::memory_order_acquire);
    };

    auto free_item = [&](std::size_t idx) noexcept {
        PreparedCpuAtlasItem& it = ctx->items[idx];
        if (it.arena_mem != nullptr) {
            const std::size_t bytes = it.arena_bytes;
            ::VirtualFree(it.arena_mem, 0u, MEM_RELEASE);
            it = PreparedCpuAtlasItem{};
            if (bytes > 0u) {
                ctx->staging_bytes.fetch_sub(bytes, std::memory_order_release);
            }
        } else {
            it = PreparedCpuAtlasItem{};
        }
    };

    auto free_all_items = [&]() noexcept {
        for (std::size_t i = 0u; i < AsyncAtlasPrepContext::kAtlasCount; ++i) {
            free_item(i);
        }
        ctx->prepared_mask = 0u;
    };

    // 纯 CPU 最小临时工作区（最大 1024->512 降采样仅需 96 KB 环形缓冲，零 BC3/头像工作区，退出前 100% 归还系统）
    constexpr std::size_t kRingBytes = 12u * 512u * sizeof(PremulRgbaFloat);
    auto* ring_buf = static_cast<PremulRgbaFloat*>(
        ::VirtualAlloc(nullptr, kRingBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));

    auto build_atlas_with_mips = [&](std::size_t idx, std::uint32_t w, std::uint32_t h, auto&& decode_mip0_fn) noexcept -> bool {
        if (is_cancelled() || w == 0u || h == 0u) {
            return false;
        }
        const std::uint32_t mip_count = (w >= 512u && h >= 512u) ? 4u : 1u;
        PreparedCpuAtlasItem item{};
        item.width     = w;
        item.height    = h;
        item.mip_count = mip_count;

        std::size_t offsets[PreparedCpuAtlasItem::kMaxPrecomputedMips]{};
        std::size_t total_bytes = 0u;
        for (std::uint32_t m = 0u; m < mip_count; ++m) {
            item.mip_w[m]     = (m == 0u) ? w : std::max(1u, item.mip_w[m - 1u] >> 1u);
            item.mip_h[m]     = (m == 0u) ? h : std::max(1u, item.mip_h[m - 1u] >> 1u);
            item.row_bytes[m] = item.mip_w[m] * 4u;
            total_bytes       = (total_bytes + 15u) & ~static_cast<std::size_t>(15u);
            offsets[m]        = total_bytes;
            total_bytes      += static_cast<std::size_t>(item.row_bytes[m]) * static_cast<std::size_t>(item.mip_h[m]);
        }

        auto* mem = static_cast<std::uint8_t*>(
            ::VirtualAlloc(nullptr, total_bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (mem == nullptr) {
            return false;
        }
        item.arena_mem   = mem;
        item.arena_bytes = total_bytes;
        for (std::uint32_t m = 0u; m < mip_count; ++m) {
            item.mip_ptrs[m] = mem + offsets[m];
        }
        ctx->items[idx] = item;
        ctx->staging_bytes.fetch_add(total_bytes, std::memory_order_release);

        if (!decode_mip0_fn(item.mip_ptrs[0]) || is_cancelled()) {
            free_item(idx);
            return false;
        }

        if (mip_count > 1u) {
            if (ring_buf != nullptr) {
                DownsampleRgba2xLanczosPremul<12>(
                    item.mip_ptrs[0], item.mip_w[0], item.mip_h[0],
                    item.mip_ptrs[1], item.row_bytes[1], item.mip_w[1], item.mip_h[1],
                    kLanczos3Weights2x, ring_buf, &ctx->cancel_requested);
                if (is_cancelled()) {
                    free_item(idx);
                    return false;
                }
                if (mip_count > 2u) {
                    DownsampleRgba2xLanczosPremul<8>(
                        item.mip_ptrs[1], item.mip_w[1], item.mip_h[1],
                        item.mip_ptrs[2], item.row_bytes[2], item.mip_w[2], item.mip_h[2],
                        kLanczos2Weights2x, ring_buf, &ctx->cancel_requested);
                    if (is_cancelled()) {
                        free_item(idx);
                        return false;
                    }
                }
                if (mip_count > 3u) {
                    DownsampleRgba2xLanczosPremul<8>(
                        item.mip_ptrs[2], item.mip_w[2], item.mip_h[2],
                        item.mip_ptrs[3], item.row_bytes[3], item.mip_w[3], item.mip_h[3],
                        kLanczos2Weights2x, ring_buf, &ctx->cancel_requested);
                    if (is_cancelled()) {
                        free_item(idx);
                        return false;
                    }
                }
            } else {
                for (std::uint32_t m = 1u; m < mip_count; ++m) {
                    if (is_cancelled()) {
                        free_item(idx);
                        return false;
                    }
                    DownsampleRgbaPow2FromMip0Fallback(
                        item.mip_ptrs[0], item.mip_w[0], item.mip_h[0], 1u << m,
                        item.mip_ptrs[m], item.row_bytes[m], item.mip_w[m], item.mip_h[m]);
                }
            }
        }

        ctx->items[idx].ready = true;
        ctx->prepared_mask   |= static_cast<std::uint8_t>(1u << idx);
        return true;
    };

    const std::uint8_t req_mask = ctx->requested_mask;
    void* const        self_mod = ctx->self_module_hint;

    // 1. RCDATA 201: 1024x1024 原生 HUD 图标与 Zone B 40 槽主图集 + Mip1..3
    if (!is_cancelled() && (req_mask & (1u << AsyncAtlasPrepContext::kIdxNativeIcons)) != 0u) {
        ctx->native_icons_from_rc = false;
        (void)build_atlas_with_mips(
            AsyncAtlasPrepContext::kIdxNativeIcons,
            textures::kNativeIconsAtlasWidth,
            textures::kNativeIconsAtlasHeight,
            [&](std::uint8_t* dst_mip0) noexcept -> bool {
#if IF_TEXMGR_HAS_LOSSLESS_RC
                if (TryInflateLosslessRcAtlas(
                        self_mod,
                        textures::lossless_rc::kRcId_native_icons1024,
                        dst_mip0,
                        textures::lossless_rc::kRawBytes_native_icons1024,
                        textures::lossless_rc::kCrc32_native_icons1024)) {
                    ctx->native_icons_from_rc = true;
                    return true;
                }
#endif
                ctx->native_icons_from_rc = false;
                return textures::DecodeNativeIconsFallback1024RGBA(dst_mip0, false);
            });
    }

    // 2. 1024x1024 194 款无损装备图标图集 + Mip1..3
    if (!is_cancelled() && (req_mask & (1u << AsyncAtlasPrepContext::kIdxEquip)) != 0u) {
        (void)build_atlas_with_mips(
            AsyncAtlasPrepContext::kIdxEquip,
            textures::kEquipmentAtlasWidth,
            textures::kEquipmentAtlasHeight,
            [&](std::uint8_t* dst_mip0) noexcept -> bool {
                return textures::DecodeEquipmentAtlas1024RGBA(dst_mip0, false);
            });
    }

    if (ring_buf != nullptr) {
        ::VirtualFree(ring_buf, 0u, MEM_RELEASE);
    }

    if (is_cancelled() || ctx->prepared_mask == 0u) {
        free_all_items();
        ctx->state.store(static_cast<std::uint8_t>(AsyncAtlasPrepState::Failed), std::memory_order_release);
        return 0u;
    }

    ctx->state.store(static_cast<std::uint8_t>(AsyncAtlasPrepState::Ready), std::memory_order_release);
#else
    ctx->state.store(static_cast<std::uint8_t>(AsyncAtlasPrepState::Failed), std::memory_order_release);
#endif
    return 0u;
}

void D3D12TexManager::ReapFinishedAsyncPrepThreadNonBlocking() noexcept {
    if (async_prep_.thread_handle != nullptr) {
        auto h = static_cast<HANDLE>(async_prep_.thread_handle);
        if (::WaitForSingleObject(h, 0u) == WAIT_OBJECT_0) {
            ::CloseHandle(h);
            async_prep_.thread_handle = nullptr;
        }
    }
}

void D3D12TexManager::FreePreparedAtlasItem(std::size_t idx) noexcept {
    if (idx >= AsyncAtlasPrepContext::kAtlasCount) {
        return;
    }
    PreparedCpuAtlasItem& it = async_prep_.items[idx];
    if (it.arena_mem != nullptr) {
        const std::size_t bytes = it.arena_bytes;
        ::VirtualFree(it.arena_mem, 0u, MEM_RELEASE);
        it = PreparedCpuAtlasItem{};
        if (bytes > 0u) {
            async_prep_.staging_bytes.fetch_sub(bytes, std::memory_order_release);
        }
    } else {
        it = PreparedCpuAtlasItem{};
    }
    async_prep_.prepared_mask &= static_cast<std::uint8_t>(~(1u << idx));
}

void D3D12TexManager::FreeAllPreparedCpuAtlases() noexcept {
    for (std::size_t i = 0u; i < AsyncAtlasPrepContext::kAtlasCount; ++i) {
        FreePreparedAtlasItem(i);
    }
    async_prep_.requested_mask       = 0u;
    async_prep_.prepared_mask        = 0u;
    async_prep_.native_icons_from_rc = false;
}

void D3D12TexManager::ReleaseUploadedPreparedCpuBuffers() noexcept {
    const auto st = static_cast<AsyncAtlasPrepState>(async_prep_.state.load(std::memory_order_acquire));
    if (st == AsyncAtlasPrepState::Preparing) {
        return;
    }
    ReapFinishedAsyncPrepThreadNonBlocking();
    if (st != AsyncAtlasPrepState::Ready) {
        return;
    }
    // 双核心 1024 图集上传退役完成后立刻释放全部 ~10.6MB CPU 侧 staging 缓冲，将运行期 Working Set 压至 0！
    if (embedded_atlases_uploaded_) {
        FreeAllPreparedCpuAtlases();
        async_prep_.state.store(static_cast<std::uint8_t>(AsyncAtlasPrepState::Idle), std::memory_order_release);
        return;
    }
    static constexpr HudSpriteId kAtlasSlots[AsyncAtlasPrepContext::kAtlasCount] = {
        HudSpriteId::NativeIconsAtlas1024,
        HudSpriteId::EquipmentAtlas1024,
    };
    bool any_remaining = false;
    for (std::size_t i = 0u; i < AsyncAtlasPrepContext::kAtlasCount; ++i) {
        if (gpu_textures_[static_cast<std::size_t>(kAtlasSlots[i])] != ImTextureID{0}) {
            FreePreparedAtlasItem(i);
        } else if (async_prep_.items[i].arena_mem != nullptr) {
            any_remaining = true;
        }
    }
    if (!any_remaining) {
        async_prep_.state.store(static_cast<std::uint8_t>(AsyncAtlasPrepState::Idle), std::memory_order_release);
    }
}

void D3D12TexManager::CancelAndJoinAsyncAtlasPrep() noexcept {
    async_prep_.cancel_requested.store(true, std::memory_order_release);
    if (async_prep_.thread_handle != nullptr) {
        auto h = static_cast<HANDLE>(async_prep_.thread_handle);
        (void)::WaitForSingleObject(h, INFINITE);
        ::CloseHandle(h);
        async_prep_.thread_handle = nullptr;
    }
    FreeAllPreparedCpuAtlases();
    async_prep_.state.store(static_cast<std::uint8_t>(AsyncAtlasPrepState::Idle), std::memory_order_release);
    async_prep_.cancel_requested.store(false, std::memory_order_release);
}

bool D3D12TexManager::StartAsyncAtlasPrep(void* self_module, std::uint8_t needed_mask) noexcept {
    if (needed_mask == 0u || using_external_uploader_.load(std::memory_order_acquire)) {
        return false;
    }
    if (async_prep_.state.load(std::memory_order_acquire) ==
        static_cast<std::uint8_t>(AsyncAtlasPrepState::Preparing)) {
        return true;
    }
    // 确保存量旧线程完全退出并清空旧 CPU 缓冲后再启动新一轮一次性后台线程
    CancelAndJoinAsyncAtlasPrep();
    async_prep_.self_module_hint = self_module;
    async_prep_.requested_mask   = needed_mask;
    async_prep_.prepared_mask    = 0u;
    async_prep_.cancel_requested.store(false, std::memory_order_release);
    async_prep_.state.store(static_cast<std::uint8_t>(AsyncAtlasPrepState::Preparing), std::memory_order_release);

    HANDLE th = ::CreateThread(nullptr, 0u, &D3D12TexManager::AsyncAtlasPrepThreadProc, &async_prep_, 0u, nullptr);
    if (th == nullptr) {
        async_prep_.state.store(static_cast<std::uint8_t>(AsyncAtlasPrepState::Failed), std::memory_order_release);
        return false;
    }
    async_prep_.thread_handle = th;
    return true;
}

std::size_t D3D12TexManager::GetPreparedCpuStagingBytes() const noexcept {
    return async_prep_.staging_bytes.load(std::memory_order_acquire);
}

bool D3D12TexManager::IsAsyncAtlasPreparing() const noexcept {
    return async_prep_.state.load(std::memory_order_acquire) ==
           static_cast<std::uint8_t>(AsyncAtlasPrepState::Preparing);
}

void D3D12TexManager::TryLoadEmbeddedAssets(void* self_module, ImDrawList* draw_list) noexcept {
    (void)draw_list;
    if (self_module != nullptr) {
        last_self_module_ = self_module;
    }
    (void)TryRetirePendingLedger(false);
    (void)PollInFlightUpload(false);
    if (embedded_atlases_uploaded_) {
        optional_mips_uploaded_ = AreOptionalMipsUploaded();
        last_upload_fail_stage_ = "ok";
        if (optional_mips_uploaded_ || optional_backfill_blocked_by_slot0_) {
            return;
        }
    }
    if (gpu_hang_detected_) {
        last_upload_fail_stage_ = "gpu_hang";
        return;
    }
    if (in_flight_.active) {
        last_upload_fail_stage_ = "in_flight";
        return;
    }
    if (!IsRetryCooldownElapsed()) {
        return;
    }

    bool                     can_upload_external = using_external_uploader_ && (create_tex_fn_ != nullptr);
    bool                     can_upload_native   = false;
    HostD3D12ContextSnapshot ctx{};
    HostAllocSrvDescriptorFn alloc_fn            = nullptr;
    HostFreeSrvDescriptorFn  free_fn             = nullptr;
    void*                    raw_dev             = nullptr;
    void*                    raw_q               = nullptr;
    void*                    raw_heap            = nullptr;
    void*                    srv_cb_ctx          = nullptr;

    if (!can_upload_external) {
        // 后台 CPU 预解压进行中且已验证过宿主 DX12 就绪：0.001ms 原子快路径直接返回，避免每帧重复上下文探针
        if (native_d3d12_ready_.load(std::memory_order_acquire) &&
            async_prep_.state.load(std::memory_order_acquire) ==
                static_cast<std::uint8_t>(AsyncAtlasPrepState::Preparing)) {
            if (!embedded_atlases_uploaded_) {
                last_upload_fail_stage_ = "preparing";
            }
            return;
        }
        const std::uintptr_t prev_bound_dev  = bound_device_ptr_;
        const std::uintptr_t prev_bound_heap = bound_srv_heap_ptr_;
        const std::uint64_t  prev_heap_gen   = bound_heap_generation_;

        if (!RefreshNativeD3D12Context(ctx, alloc_fn, free_fn)) {
            if (prev_bound_dev != 0u || prev_bound_heap != 0u || embedded_atlases_uploaded_) {
                InvalidatePublicSrvHandles();
            }
            return;
        }

        raw_dev    = ctx.device;
        raw_q      = ctx.command_queue;
        raw_heap   = ctx.srv_heap;
        srv_cb_ctx = ctx.srv_user_ctx;

        const bool dev_or_heap_changed =
            (prev_bound_dev != 0u && reinterpret_cast<std::uintptr_t>(raw_dev) != prev_bound_dev) ||
            (prev_bound_heap != 0u && reinterpret_cast<std::uintptr_t>(raw_heap) != prev_bound_heap) ||
            (prev_heap_gen != 0u && bound_heap_generation_ != prev_heap_gen);

        if (dev_or_heap_changed) {
            const bool same_heap_gen =
                (prev_bound_heap != 0u &&
                 reinterpret_cast<std::uintptr_t>(raw_heap) == prev_bound_heap &&
                 prev_heap_gen != 0u &&
                 bound_heap_generation_ == prev_heap_gen);
            InvalidatePublicSrvHandles();
            ReleaseAllGpuTextures();
            if (!ParkUnretiredIntoPendingLedger(same_heap_gen)) {
                return;
            }
            optional_backfill_blocked_by_slot0_ = false;
            upload_fail_count_                  = 0u;
            ResetUploadRetryBackoff();
            if (!RefreshNativeD3D12Context(ctx, alloc_fn, free_fn)) {
                last_upload_fail_stage_ = "ctx_fail";
                return;
            }
            raw_dev    = ctx.device;
            raw_q      = ctx.command_queue;
            raw_heap   = ctx.srv_heap;
            srv_cb_ctx = ctx.srv_user_ctx;
        }

        // 严格安全门控：未获知当前堆槽 0 首址时，拒调 AllocSrv 并记为 ctx_fail
        if (bound_heap_start_cpu_ == 0u || bound_heap_start_gpu_ == 0u) {
            if (prev_bound_dev != 0u || prev_bound_heap != 0u || embedded_atlases_uploaded_) {
                InvalidatePublicSrvHandles();
            }
            last_upload_fail_stage_ = "ctx_fail";
            return;
        }

        // [Aud-B #4] 若此前因瞬态上下文探针失联调用过 InvalidatePublicSrvHandles() 清空了公共 SRV 句柄，
        // 但在同一设备与同一堆代数下恢复探针且 Fence 已完成：
        // 逐槽核验堆身份与描述符范围，合法槽位主动重新导出公共 SRV 句柄并递增 tex_epoch_；无法校验的脏槽位彻底清理重建！
        if (!in_flight_.active) {
            const SrvHeapBindingIdentity cur_heap_id = CaptureCurrentHeapIdentity(raw_dev, raw_heap);
            auto* cur_dev_com = static_cast<ID3D12Device*>(raw_dev);
            const bool dev_alive = (cur_dev_com != nullptr) && !IsDeviceRemoved(cur_dev_com);
            bool any_invalid_native_slot = false;
            bool reexported_any          = false;

            for (std::size_t s = 0u; s < kSpriteSlotCount; ++s) {
                const NativeGpuTextureSlot& ns = native_slots_[s];
                if (ns.d3d12_resource == nullptr &&
                    ns.srv_cpu_ptr[0] == 0u && ns.srv_cpu_ptr[1] == 0u && ns.srv_cpu_ptr[2] == 0u) {
                    continue;
                }
                const bool slot_valid =
                    dev_alive &&
                    ns.d3d12_resource != nullptr &&
                    ns.heap_identity.MatchesLiveHeap(cur_heap_id) &&
                    ns.heap_identity.IsDescriptorInValidRange(ns.srv_cpu_ptr[0], ns.srv_gpu_ptr[0]);
                if (!slot_valid) {
                    any_invalid_native_slot = true;
                    break;
                }
            }

            if (any_invalid_native_slot) {
                // 存在无法校验或代数不匹配的残留槽位：统一通过 ReleaseAllGpuTextures + ParkUnretiredIntoPendingLedger
                // 安全排空或停泊至 8 槽退役队列后再重建，绝不未经队列排空直接 Release 存活设备纹理！
                InvalidatePublicSrvHandles();
                ReleaseAllGpuTextures();
                if (!ParkUnretiredIntoPendingLedger(false)) {
                    return;
                }
                optional_backfill_blocked_by_slot0_ = false;
                upload_fail_count_                  = 0u;
                ResetUploadRetryBackoff();
                if (!RefreshNativeD3D12Context(ctx, alloc_fn, free_fn) ||
                    bound_heap_start_cpu_ == 0u || bound_heap_start_gpu_ == 0u) {
                    last_upload_fail_stage_ = "ctx_fail";
                    return;
                }
                raw_dev    = ctx.device;
                raw_q      = ctx.command_queue;
                raw_heap   = ctx.srv_heap;
                srv_cb_ctx = ctx.srv_user_ctx;
            } else {
                for (std::size_t s = 0u; s < kSpriteSlotCount; ++s) {
                    NativeGpuTextureSlot& ns = native_slots_[s];
                    if (ns.d3d12_resource == nullptr &&
                        ns.srv_cpu_ptr[0] == 0u && ns.srv_cpu_ptr[1] == 0u && ns.srv_cpu_ptr[2] == 0u) {
                        continue;
                    }
                    if (gpu_textures_[s] == ImTextureID{0}) {
                        gpu_textures_[s]        = GpuPtrToImTexId(ns.srv_gpu_ptr[0]);
                        gpu_mip_textures_[s][0] = gpu_textures_[s];
                        if (s == static_cast<std::size_t>(HudSpriteId::FallbackGlyphAtlas1024)) {
                            fallback_atlas_tex_atomic_.store(ns.srv_gpu_ptr[0], std::memory_order_release);
                            fallback_srv_allocated_.store(true, std::memory_order_release);
                        } else if (s == static_cast<std::size_t>(HudSpriteId::NativeIconsAtlas1024)) {
                            RecordNativeIconsZoneAUsability(gpu_textures_[s], native_icons_from_rc_);
                        }
                        reexported_any          = true;
                    }
                    for (std::uint32_t m = 1u; m < kMaxMipSrvLevels; ++m) {
                        if (ns.srv_cpu_ptr[m] != 0u && ns.srv_gpu_ptr[m] != 0u) {
                            if (ns.heap_identity.IsDescriptorInValidRange(ns.srv_cpu_ptr[m], ns.srv_gpu_ptr[m])) {
                                if (gpu_mip_textures_[s][m] == ImTextureID{0}) {
                                    gpu_mip_textures_[s][m] = GpuPtrToImTexId(ns.srv_gpu_ptr[m]);
                                    reexported_any          = true;
                                }
                            } else {
                                ns.srv_cpu_ptr[m]       = 0u;
                                ns.srv_gpu_ptr[m]       = 0u;
                                gpu_mip_textures_[s][m] = ImTextureID{0};
                            }
                        }
                    }
                }
            }

            if (reexported_any) {
                g_active_gpu_owner.store(this, std::memory_order_release);
                if (gpu_textures_[static_cast<std::size_t>(HudSpriteId::NativeIconsAtlas1024)] != ImTextureID{0} &&
                    gpu_textures_[static_cast<std::size_t>(HudSpriteId::EquipmentAtlas1024)] != ImTextureID{0}) {
                    embedded_atlases_uploaded_ = true;
                    optional_mips_uploaded_    = AreOptionalMipsUploaded();
                    upload_fail_count_         = 0u;
                    ResetUploadRetryBackoff();
                    last_upload_fail_stage_    = "ok";
                }
                ++tex_epoch_;
                if (embedded_atlases_uploaded_ &&
                    (optional_mips_uploaded_ || optional_backfill_blocked_by_slot0_ || !CanAllocateHostSrvSlot())) {
                    return;
                }
            }
        }

        if (!CanAllocateHostSrvSlot()) {
            if (!embedded_atlases_uploaded_) {
                last_upload_fail_stage_ = "srv_slots_full";
            }
            return;
        }
        can_upload_native = true;
    }

    if (!can_upload_external && !can_upload_native) {
        return;
    }

#if defined(_WIN32) && IF_TEXMGR_HAS_EMBEDDED_TEXTURES
    // 路径 A: 外部注入回调模式（用于离屏预览与单元测试验证：仅分配单份 4 MB 1024 工作区 + 1.34 MB Mip 中转）
    if (can_upload_external) {
        constexpr std::size_t kAtlas1024Bytes = textures::kNativeIconsAtlasRgbaBytes; // 4 MB
        auto* buf_1024 = static_cast<std::uint8_t*>(
            ::VirtualAlloc(nullptr, kAtlas1024Bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (!buf_1024) {
            if (!embedded_atlases_uploaded_) {
                RecordUploadFailure("ctx_fail");
            }
            return;
        }

        bool ext_native_icons_from_rc = false;
        auto decode_native_icons_1024 = [&]() noexcept -> bool {
#if IF_TEXMGR_HAS_LOSSLESS_RC
            if (TryInflateLosslessRcAtlas(
                    last_self_module_,
                    textures::lossless_rc::kRcId_native_icons1024,
                    buf_1024,
                    textures::lossless_rc::kRawBytes_native_icons1024,
                    textures::lossless_rc::kCrc32_native_icons1024)) {
                ext_native_icons_from_rc = true;
                return true;
            }
#endif
            ext_native_icons_from_rc = false;
            return textures::DecodeNativeIconsFallback1024RGBA(buf_1024, false);
        };

        // 分配一次性 Cached RAM 中转以生成与原生 D3D12 完全一致的 Lanczos-3/2 Mip 1 (512) & Mip 2 (256)
        constexpr std::size_t kExtMip1Bytes = 512u * 512u * 4u; // 1 MB
        constexpr std::size_t kExtMip2Bytes = 256u * 256u * 4u; // 256 KB
        constexpr std::size_t kExtRingOff   = (kExtMip1Bytes + kExtMip2Bytes + 15u) & ~static_cast<std::size_t>(15u);
        constexpr std::size_t kExtRingBytes = 12u * 512u * sizeof(PremulRgbaFloat); // 96 KB
        auto* ext_mip_ram = static_cast<std::uint8_t*>(
            ::VirtualAlloc(nullptr, kExtRingOff + kExtRingBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));

        const std::size_t prev_ext_srv_count = allocated_srv_count_;

        auto upload_ext = [&](HudSpriteId id, const std::uint8_t* pixels, std::uint32_t w, std::uint32_t h, std::uint32_t max_extra_mip) noexcept -> bool {
            const auto s = static_cast<std::size_t>(id);
            if (gpu_textures_[s] == ImTextureID{0}) {
                const ImTextureID tex0 = create_tex_fn_(pixels, w, h, uploader_user_ctx_);
                if (tex0 == ImTextureID{0}) {
                    return false;
                }
                gpu_textures_[s]        = tex0;
                gpu_mip_textures_[s][0] = tex0;
                ++allocated_srv_count_;
                g_active_gpu_owner.store(this, std::memory_order_release);
            }

            if (ext_mip_ram != nullptr && max_extra_mip >= 1u && w >= 512u && h >= 512u) {
                const bool need_m1 = (gpu_mip_textures_[s][1] == ImTextureID{0});
                const bool need_m2 = (max_extra_mip >= 2u && gpu_mip_textures_[s][2] == ImTextureID{0});
                if (need_m1 || need_m2) {
                    std::uint8_t*       ram_m1   = ext_mip_ram;
                    std::uint8_t*       ram_m2   = ext_mip_ram + kExtMip1Bytes;
                    auto*               ring_buf = reinterpret_cast<PremulRgbaFloat*>(ext_mip_ram + kExtRingOff);
                    const std::uint32_t w1       = std::max(1u, w >> 1u);
                    const std::uint32_t h1       = std::max(1u, h >> 1u);
                    DownsampleRgba2xLanczosPremul<12>(
                        pixels, w, h, ram_m1, w1 * 4u, w1, h1, kLanczos3Weights2x, ring_buf);
                    if (need_m1) {
                        const ImTextureID tex1 = create_tex_fn_(ram_m1, w1, h1, uploader_user_ctx_);
                        if (tex1 != ImTextureID{0}) {
                            gpu_mip_textures_[s][1] = tex1;
                            ++allocated_srv_count_;
                        }
                    }

                    if (need_m2 && w1 >= 256u && h1 >= 256u) {
                        const std::uint32_t w2 = std::max(1u, w1 >> 1u);
                        const std::uint32_t h2 = std::max(1u, h1 >> 1u);
                        DownsampleRgba2xLanczosPremul<8>(
                            ram_m1, w1, h1, ram_m2, w2 * 4u, w2, h2, kLanczos2Weights2x, ring_buf);
                        const ImTextureID tex2 = create_tex_fn_(ram_m2, w2, h2, uploader_user_ctx_);
                        if (tex2 != ImTextureID{0}) {
                            gpu_mip_textures_[s][2] = tex2;
                            ++allocated_srv_count_;
                        }
                    }
                }
            }
            return true;
        };

        const auto slot_ready_ext = [&](HudSpriteId id) noexcept -> bool {
            return gpu_textures_[static_cast<std::size_t>(id)] != ImTextureID{0};
        };
        const auto slot_full_ready_ext = [&](HudSpriteId id, std::uint32_t max_extra_mip) noexcept -> bool {
            const auto s = static_cast<std::size_t>(id);
            if (gpu_textures_[s] == ImTextureID{0}) {
                return false;
            }
            for (std::uint32_t m = 1u; m <= max_extra_mip && m < kMaxMipSrvLevels; ++m) {
                if (gpu_mip_textures_[s][m] == ImTextureID{0}) {
                    return false;
                }
            }
            return true;
        };

        bool ok_native = slot_ready_ext(HudSpriteId::NativeIconsAtlas1024);
        if (!slot_full_ready_ext(HudSpriteId::NativeIconsAtlas1024, 2u) && decode_native_icons_1024()) {
            ok_native = upload_ext(
                HudSpriteId::NativeIconsAtlas1024,
                buf_1024,
                textures::kNativeIconsAtlasWidth,
                textures::kNativeIconsAtlasHeight,
                2u);
            if (ok_native) {
                RecordNativeIconsZoneAUsability(
                    gpu_textures_[static_cast<std::size_t>(HudSpriteId::NativeIconsAtlas1024)],
                    ext_native_icons_from_rc);
            }
        }

        bool ok_equip = slot_ready_ext(HudSpriteId::EquipmentAtlas1024);
        if (!slot_full_ready_ext(HudSpriteId::EquipmentAtlas1024, 1u) &&
            textures::DecodeEquipmentAtlas1024RGBA(buf_1024, false)) {
            ok_equip = upload_ext(
                HudSpriteId::EquipmentAtlas1024,
                buf_1024,
                textures::kEquipmentAtlasWidth,
                textures::kEquipmentAtlasHeight,
                1u);
        }

        if (ext_mip_ram != nullptr) {
            ::VirtualFree(ext_mip_ram, 0, MEM_RELEASE);
        }
        ::VirtualFree(buf_1024, 0, MEM_RELEASE);

        if (ok_native && ok_equip) {
            const bool made_progress   = (allocated_srv_count_ > prev_ext_srv_count);
            embedded_atlases_uploaded_ = true;
            optional_mips_uploaded_    = AreOptionalMipsUploaded();
            last_upload_fail_stage_    = "ok";
            if (optional_mips_uploaded_ || made_progress) {
                upload_fail_count_ = 0u;
                ResetUploadRetryBackoff();
            } else {
                RecordUploadFailure("ok");
            }
            if (made_progress) {
                ++tex_epoch_;
            }
        } else {
            RecordUploadFailure("ctx_fail");
            if (allocated_srv_count_ > prev_ext_srv_count) {
                ++tex_epoch_;
            }
        }
        return;
    }

    // 路径 B: 原生 D3D12 后台 CPU 异步解压/Mip 预计算 + 单命令列表极速上传 + 0ms 非阻塞交由 in_flight_ 托管
    // 分配优先级：2 张核心 Mip0 (NativeIcons1024 + Equipment1024) -> 3 个锐利 Mip1/Mip2 SRV = 总计 5 SRV（全程严守空闲栈与 0 号字体槽守卫）
    const auto slot_has_gpu_res = [&](HudSpriteId id) noexcept -> bool {
        const auto s = static_cast<std::size_t>(id);
        return native_slots_[s].d3d12_resource != nullptr && gpu_textures_[s] != ImTextureID{0};
    };
    std::uint8_t needed_mask = 0u;
    if (!slot_has_gpu_res(HudSpriteId::NativeIconsAtlas1024)) {
        needed_mask |= static_cast<std::uint8_t>(1u << AsyncAtlasPrepContext::kIdxNativeIcons);
    }
    if (!slot_has_gpu_res(HudSpriteId::EquipmentAtlas1024)) {
        needed_mask |= static_cast<std::uint8_t>(1u << AsyncAtlasPrepContext::kIdxEquip);
    }

    if (needed_mask != 0u) {
        const auto prep_st =
            static_cast<AsyncAtlasPrepState>(async_prep_.state.load(std::memory_order_acquire));
        if (prep_st == AsyncAtlasPrepState::Preparing) {
            if (!embedded_atlases_uploaded_) {
                last_upload_fail_stage_ = "preparing";
            }
            return;
        }
        if (prep_st == AsyncAtlasPrepState::Ready) {
            ReapFinishedAsyncPrepThreadNonBlocking();
            if ((async_prep_.prepared_mask & needed_mask) != needed_mask &&
                (async_prep_.requested_mask & needed_mask) != needed_mask) {
                if (StartAsyncAtlasPrep(last_self_module_, needed_mask)) {
                    if (!embedded_atlases_uploaded_) {
                        last_upload_fail_stage_ = "preparing";
                    }
                } else if (!embedded_atlases_uploaded_) {
                    RecordUploadFailure("ctx_fail");
                }
                return;
            }
        } else {
            if (StartAsyncAtlasPrep(last_self_module_, needed_mask)) {
                if (!embedded_atlases_uploaded_) {
                    last_upload_fail_stage_ = "preparing";
                }
            } else if (!embedded_atlases_uploaded_) {
                RecordUploadFailure("ctx_fail");
            }
            return;
        }
    }

    auto* device = static_cast<ID3D12Device*>(raw_dev);
    auto* queue  = static_cast<ID3D12CommandQueue*>(raw_q);

    ScopedComPtr<ID3D12CommandAllocator> cmd_alloc{};
    ScopedComPtr<ID3D12GraphicsCommandList> cmd_list{};
    ScopedComPtr<ID3D12Fence> fence{};
    if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, kIidD3D12CommandAllocator, cmd_alloc.PutVoid())) ||
        !cmd_alloc ||
        FAILED(device->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, cmd_alloc.Get(), nullptr, kIidD3D12GraphicsCommandList, cmd_list.PutVoid())) ||
        !cmd_list ||
        FAILED(device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, kIidD3D12Fence, fence.PutVoid())) ||
        !fence) {
        if (!embedded_atlases_uploaded_) {
            RecordUploadFailure("ctx_fail");
        }
        return;
    }

    ID3D12Resource* staged_upload_bufs[InFlightUploadBatch::kMaxBatchItems]{};
    std::size_t     staged_upload_cnt = 0u;
    std::size_t     staged_slots[InFlightUploadBatch::kMaxBatchItems]{};
    std::uint64_t   staged_gpu_ptrs[InFlightUploadBatch::kMaxBatchItems][kMaxMipSrvLevels]{};
    std::size_t     staged_tex_cnt = 0u;
    bool            extra_published_immediate = false;
    bool            slot0_guard_hit           = false;
    bool            srv_range_guard_hit       = false;
    bool            srv_alloc_exhausted       = false;

    const SrvHeapBindingIdentity cur_batch_heap_id = CaptureCurrentHeapIdentity(raw_dev, raw_heap);

    auto rollback_staged_batch = [&]() noexcept {
        for (std::size_t i = 0u; i < staged_upload_cnt; ++i) {
            if (staged_upload_bufs[i]) {
                staged_upload_bufs[i]->Release();
                staged_upload_bufs[i] = nullptr;
            }
        }
        staged_upload_cnt = 0u;
        const SrvHeapBindingIdentity live_heap_id = ProbeLiveHeapIdentity(raw_dev, raw_heap);
        for (std::size_t i = 0u; i < staged_tex_cnt; ++i) {
            NativeGpuTextureSlot& ns = native_slots_[staged_slots[i]];
            const SrvHeapBindingIdentity& slot_id =
                ns.heap_identity.Valid() ? ns.heap_identity : cur_batch_heap_id;
            for (std::uint32_t m = 0u; m < kMaxMipSrvLevels; ++m) {
                if (ns.srv_cpu_ptr[m] != 0u && ns.srv_gpu_ptr[m] != 0u) {
                    if (slot_id.MatchesLiveHeap(live_heap_id) &&
                        slot_id.IsDescriptorInValidRange(ns.srv_cpu_ptr[m], ns.srv_gpu_ptr[m])) {
                        (void)InvokeHostFreeSrv(free_fn, srv_cb_ctx, ns.srv_cpu_ptr[m], ns.srv_gpu_ptr[m]);
                    }
                    if (allocated_srv_count_ > 0u) {
                        --allocated_srv_count_;
                    }
                }
            }
            if (ns.d3d12_resource) {
                static_cast<ID3D12Resource*>(ns.d3d12_resource)->Release();
            }
            ns = NativeGpuTextureSlot{};
        }
        staged_tex_cnt = 0u;
    };

    const auto is_slot_staged_in_batch = [&](std::size_t s) noexcept -> bool {
        for (std::size_t i = 0u; i < staged_tex_cnt; ++i) {
            if (staged_slots[i] == s) {
                return true;
            }
        }
        return false;
    };
    const auto slot_ready_native = [&](HudSpriteId id) noexcept -> bool {
        const auto s = static_cast<std::size_t>(id);
        return native_slots_[s].d3d12_resource != nullptr &&
               (gpu_textures_[s] != ImTextureID{0} || is_slot_staged_in_batch(s));
    };
    const auto can_alloc_next_srv = [&]() noexcept -> bool {
        return !slot0_guard_hit &&
               !srv_range_guard_hit &&
               staged_upload_cnt < InFlightUploadBatch::kMaxBatchItems &&
               CanAllocateHostSrvSlot();
    };

    auto stage_prepared_slot = [&](HudSpriteId id, std::size_t prep_idx) noexcept -> bool {
        const auto s = static_cast<std::size_t>(id);
        if (native_slots_[s].d3d12_resource != nullptr &&
            (gpu_textures_[s] != ImTextureID{0} || is_slot_staged_in_batch(s))) {
            return true;
        }
        if (prep_idx >= AsyncAtlasPrepContext::kAtlasCount) {
            return false;
        }
        const PreparedCpuAtlasItem& prep = async_prep_.items[prep_idx];
        if (!prep.ready || prep.arena_mem == nullptr || prep.mip_count == 0u) {
            return false;
        }
        if (!can_alloc_next_srv()) {
            if (!slot0_guard_hit && !srv_range_guard_hit && !CanAllocateHostSrvSlot()) {
                srv_alloc_exhausted = true;
            }
            return false;
        }
        D3D12_CPU_DESCRIPTOR_HANDLE cpu_h{0u};
        D3D12_GPU_DESCRIPTOR_HANDLE gpu_h{0u};
        if (!InvokeHostAllocSrv(alloc_fn, srv_cb_ctx, &cpu_h, &gpu_h) ||
            cpu_h.ptr == 0u || gpu_h.ptr == 0u) {
            srv_alloc_exhausted = true;
            return false;
        }
        // 0 号字体槽位硬件守卫：绝不允许覆写宿主 HeapStart 字体描述符，亦绝不向 FreeSrv 误放 0 号槽！
        if (IsProtectedFontSlot0(static_cast<std::uint64_t>(cpu_h.ptr), gpu_h.ptr)) {
            slot0_guard_hit         = true;
            last_upload_fail_stage_ = "slot0_guard";
            LogD3D12DiagnosticWarn(
                "[Icefeather][D3D12TexManager][WARN] 0号字体槽位守卫拦截到宿主 AllocSrv 返回 HeapStart 句柄，已拒绝写入 SRV 并禁止误放！\n");
            return false;
        }
        // 写入前严格核验句柄界内、步长对齐及 CPU/GPU 槽位号一致，杜绝野描述符越界写！
        if (!cur_batch_heap_id.IsDescriptorInValidRange(static_cast<std::uint64_t>(cpu_h.ptr), gpu_h.ptr)) {
            srv_range_guard_hit     = true;
            last_upload_fail_stage_ = "srv_range_guard";
            LogD3D12DiagnosticWarn(
                "[Icefeather][D3D12TexManager][WARN] 宿主 AllocSrv 返回越界/未对齐/CPU-GPU槽位不匹配 SRV 句柄，已拒绝写入并禁止误放！\n");
            return false;
        }
        ID3D12Resource* created_tex = nullptr;
        ID3D12Resource* up_buf      = nullptr;
        std::uint32_t   mip_count   = 0u;
        const std::uint8_t* mip_ptrs_const[PreparedCpuAtlasItem::kMaxPrecomputedMips]{};
        for (std::uint32_t m = 0u; m < prep.mip_count && m < PreparedCpuAtlasItem::kMaxPrecomputedMips; ++m) {
            mip_ptrs_const[m] = prep.mip_ptrs[m];
        }
        if (!StagePreparedMipChainOnCommandList(
                device,
                cmd_list.Get(),
                mip_ptrs_const,
                prep.mip_w,
                prep.mip_h,
                prep.row_bytes,
                prep.mip_count,
                cpu_h,
                created_tex,
                up_buf,
                mip_count) ||
            !created_tex || !up_buf) {
            if (up_buf) up_buf->Release();
            if (created_tex) created_tex->Release();
            if (cur_batch_heap_id.IsDescriptorInValidRange(cpu_h.ptr, gpu_h.ptr)) {
                (void)InvokeHostFreeSrv(free_fn, srv_cb_ctx, cpu_h.ptr, gpu_h.ptr);
            }
            return false;
        }
        native_slots_[s].d3d12_resource         = created_tex;
        native_slots_[s].mip_count              = mip_count;
        native_slots_[s].srv_cpu_ptr[0]         = cpu_h.ptr;
        native_slots_[s].srv_gpu_ptr[0]         = gpu_h.ptr;
        native_slots_[s].heap_identity          = cur_batch_heap_id;
        ++allocated_srv_count_;
        staged_upload_bufs[staged_upload_cnt++] = up_buf;
        staged_slots[staged_tex_cnt]            = s;
        staged_gpu_ptrs[staged_tex_cnt][0]      = gpu_h.ptr;
        staged_gpu_ptrs[staged_tex_cnt][1]      = 0u;
        staged_gpu_ptrs[staged_tex_cnt][2]      = 0u;
        ++staged_tex_cnt;
        return true;
    };

    // 在同一 ID3D12Resource 上按需追加 MostDetailedMip = 1 / 2 的轻量 SRV（零显存复制，严格走空闲槽检查与 0 号字体守卫）
    auto try_alloc_extra_mip_srv = [&](HudSpriteId id, std::uint32_t mip_level) noexcept -> bool {
        if (slot0_guard_hit || srv_range_guard_hit || mip_level < 1u || mip_level >= kMaxMipSrvLevels) {
            return false;
        }
        const auto s = static_cast<std::size_t>(id);
        NativeGpuTextureSlot& ns = native_slots_[s];
        if (ns.d3d12_resource == nullptr || mip_level >= ns.mip_count) {
            return false;
        }
        if (ns.srv_cpu_ptr[mip_level] != 0u && ns.srv_gpu_ptr[mip_level] != 0u) {
            if (!is_slot_staged_in_batch(s) &&
                gpu_textures_[s] != ImTextureID{0} &&
                gpu_mip_textures_[s][mip_level] == ImTextureID{0}) {
                gpu_mip_textures_[s][mip_level] = GpuPtrToImTexId(ns.srv_gpu_ptr[mip_level]);
                extra_published_immediate       = true;
            }
            return true;
        }
        if (!CanAllocateHostSrvSlot()) {
            return false;
        }
        D3D12_CPU_DESCRIPTOR_HANDLE cpu_h{0u};
        D3D12_GPU_DESCRIPTOR_HANDLE gpu_h{0u};
        if (!InvokeHostAllocSrv(alloc_fn, srv_cb_ctx, &cpu_h, &gpu_h) ||
            cpu_h.ptr == 0u || gpu_h.ptr == 0u) {
            return false;
        }
        if (IsProtectedFontSlot0(static_cast<std::uint64_t>(cpu_h.ptr), gpu_h.ptr)) {
            slot0_guard_hit = true;
            LogD3D12DiagnosticWarn(
                "[Icefeather][D3D12TexManager][WARN] 额外 Mip SRV 分配触发 0 号字体槽位守卫，已中止额外 Mip 分配且保护宿主字体槽！\n");
            return false;
        }
        if (!cur_batch_heap_id.IsDescriptorInValidRange(static_cast<std::uint64_t>(cpu_h.ptr), gpu_h.ptr)) {
            srv_range_guard_hit = true;
            LogD3D12DiagnosticWarn(
                "[Icefeather][D3D12TexManager][WARN] 额外 Mip SRV 分配拦截越界/未对齐/槽位不匹配句柄，已中止额外 Mip 分配且绝不写入！\n");
            return false;
        }
        CreateShaderResourceViewForMip(
            device,
            static_cast<ID3D12Resource*>(ns.d3d12_resource),
            ns.mip_count,
            mip_level,
            cpu_h);
        ns.srv_cpu_ptr[mip_level] = cpu_h.ptr;
        ns.srv_gpu_ptr[mip_level] = gpu_h.ptr;
        if (!ns.heap_identity.Valid()) {
            ns.heap_identity = cur_batch_heap_id;
        }
        ++allocated_srv_count_;

        bool attached_to_batch = false;
        for (std::size_t i = 0u; i < staged_tex_cnt; ++i) {
            if (staged_slots[i] == s) {
                staged_gpu_ptrs[i][mip_level] = gpu_h.ptr;
                attached_to_batch = true;
                break;
            }
        }
        if (!attached_to_batch && gpu_textures_[s] != ImTextureID{0}) {
            gpu_mip_textures_[s][mip_level] = GpuPtrToImTexId(gpu_h.ptr);
            extra_published_immediate       = true;
        }
        return true;
    };

    // 优先级 1: 1024x1024 原生 HUD 图标与 Zone B 40 槽主图集 (Mip 0..3 单份显存资源)
    bool ok_native = slot_ready_native(HudSpriteId::NativeIconsAtlas1024);
    if (!ok_native && can_alloc_next_srv()) {
        ok_native = stage_prepared_slot(HudSpriteId::NativeIconsAtlas1024, AsyncAtlasPrepContext::kIdxNativeIcons);
        if (ok_native) {
            native_icons_from_rc_ = async_prep_.native_icons_from_rc;
        }
    }

    // 优先级 2: 1024x1024 194 款无损武器/背包/手雷图标图集 (Mip 0..3 单份显存资源)
    bool ok_equip = slot_ready_native(HudSpriteId::EquipmentAtlas1024);
    if (!ok_equip && can_alloc_next_srv()) {
        ok_equip = stage_prepared_slot(HudSpriteId::EquipmentAtlas1024, AsyncAtlasPrepContext::kIdxEquip);
    }

    // 若核心双图集阶段触发 0 号字体槽位或描述符范围守卫，立即中止并安全回滚本批已占用的合法槽位，绝不提交半残批次
    if ((slot0_guard_hit || srv_range_guard_hit) && !(ok_native && ok_equip)) {
        rollback_staged_batch();
        FreeAllPreparedCpuAtlases();
        async_prep_.state.store(static_cast<std::uint8_t>(AsyncAtlasPrepState::Idle), std::memory_order_release);
        RecordUploadFailure(slot0_guard_hit ? "slot0_guard" : "srv_range_guard");
        return;
    }

    // 优先级 3: 突破宿主 MaxLOD=0 静态采样器限制 —— 为双核心主图集分配独立 MostDetailedMip SRV (共 3 个槽位)：
    //   - NativeIconsAtlas1024: Mip1 + Mip2 (2 槽)
    //   - EquipmentAtlas1024:   Mip1        (1 槽)
    if (ok_native) (void)try_alloc_extra_mip_srv(HudSpriteId::NativeIconsAtlas1024, 1u);
    if (ok_equip)  (void)try_alloc_extra_mip_srv(HudSpriteId::EquipmentAtlas1024, 1u);
    if (ok_native) (void)try_alloc_extra_mip_srv(HudSpriteId::NativeIconsAtlas1024, 2u);

    if ((slot0_guard_hit || srv_range_guard_hit) && ok_native && ok_equip) {
        optional_backfill_blocked_by_slot0_ = true;
    }

    if (staged_tex_cnt == 0u) {
        if (extra_published_immediate) {
            ++tex_epoch_;
        }
        if (ok_native && ok_equip) {
            if (!embedded_atlases_uploaded_) {
                heap_inplace_probe_frames_ = 0u;
            }
            embedded_atlases_uploaded_ = true;
            optional_mips_uploaded_    = AreOptionalMipsUploaded();
            upload_fail_count_         = 0u;
            ResetUploadRetryBackoff();
            last_upload_fail_stage_    = "ok";
            ReleaseUploadedPreparedCpuBuffers();
        } else {
            const char* fail_stage = "ctx_fail";
            if (slot0_guard_hit) {
                fail_stage = "slot0_guard";
            } else if (srv_range_guard_hit) {
                fail_stage = "srv_range_guard";
            } else if (srv_alloc_exhausted || !CanAllocateHostSrvSlot()) {
                fail_stage = "srv_slots_full";
            }
            FreeAllPreparedCpuAtlases();
            async_prep_.state.store(static_cast<std::uint8_t>(AsyncAtlasPrepState::Idle), std::memory_order_release);
            RecordUploadFailure(fail_stage);
        }
        return;
    }

    if (FAILED(cmd_list->Close())) {
        rollback_staged_batch();
        if (!embedded_atlases_uploaded_) {
            RecordUploadFailure("ctx_fail");
        }
        return;
    }

    bound_srv_user_ctx_ = srv_cb_ctx;
    bound_alloc_srv_fn_ = alloc_fn;
    bound_free_srv_fn_  = free_fn;
    bound_device_ptr_   = reinterpret_cast<std::uintptr_t>(raw_dev);
    bound_queue_ptr_    = reinterpret_cast<std::uintptr_t>(raw_q);
    bound_srv_heap_ptr_ = reinterpret_cast<std::uintptr_t>(raw_heap);

    ID3D12CommandList* submit_lists[1] = {cmd_list.Get()};
    queue->ExecuteCommandLists(1u, submit_lists);

    constexpr UINT64 kTargetFence = 1u;
    const bool signaled = SUCCEEDED(queue->Signal(fence.Get(), kTargetFence));
    // 严格 0ms 非阻塞查询：绝不在 Present 线程等待 35ms，未完成立即交由 in_flight_ 托管！
    const FenceWaitStatus fence_st = signaled
        ? QueryOrWaitForFenceStatus(fence.Get(), kTargetFence, 0u, device)
        : (IsDeviceRemoved(device) ? FenceWaitStatus::DeviceRemoved : FenceWaitStatus::Pending);

    if (fence_st == FenceWaitStatus::DeviceRemoved) {
        // [Aud-B #5] GetCompletedValue() == UINT64_MAX 或设备已移除 (TDR)：
        // 严禁当成 >= target 上传成功！立即释放本批上传缓冲与失效纹理并清零全部公共 SRV 句柄！
        for (std::size_t i = 0u; i < staged_upload_cnt; ++i) {
            if (staged_upload_bufs[i]) {
                staged_upload_bufs[i]->Release();
                staged_upload_bufs[i] = nullptr;
            }
        }
        for (std::size_t i = 0u; i < staged_tex_cnt; ++i) {
            NativeGpuTextureSlot& ns = native_slots_[staged_slots[i]];
            for (std::uint32_t m = 0u; m < kMaxMipSrvLevels; ++m) {
                if (ns.srv_cpu_ptr[m] != 0u && ns.srv_gpu_ptr[m] != 0u && allocated_srv_count_ > 0u) {
                    --allocated_srv_count_;
                }
                ns.srv_cpu_ptr[m] = 0u;
                ns.srv_gpu_ptr[m] = 0u;
            }
            if (ns.d3d12_resource) {
                static_cast<ID3D12Resource*>(ns.d3d12_resource)->Release();
            }
            ns = NativeGpuTextureSlot{};
        }
        InvalidatePublicSrvHandles();
        FreeAllPreparedCpuAtlases();
        async_prep_.state.store(static_cast<std::uint8_t>(AsyncAtlasPrepState::Idle), std::memory_order_release);
        RecordUploadFailure("device_removed");
        return;
    }

    const bool done_now = (fence_st == FenceWaitStatus::Completed);
    if (done_now) {
        for (std::size_t i = 0u; i < staged_upload_cnt; ++i) {
            if (staged_upload_bufs[i]) staged_upload_bufs[i]->Release();
        }
        const auto s_native = static_cast<std::size_t>(HudSpriteId::NativeIconsAtlas1024);
        bool native_base_published = false;
        for (std::size_t i = 0u; i < staged_tex_cnt; ++i) {
            const std::size_t s = staged_slots[i];
            if (s == s_native) {
                native_base_published = true;
            }
            if (staged_gpu_ptrs[i][0] != 0u) {
                gpu_textures_[s] = GpuPtrToImTexId(staged_gpu_ptrs[i][0]);
            }
            for (std::uint32_t m = 0u; m < kMaxMipSrvLevels; ++m) {
                if (staged_gpu_ptrs[i][m] != 0u) {
                    gpu_mip_textures_[s][m] = GpuPtrToImTexId(staged_gpu_ptrs[i][m]);
                }
            }
        }
        if (native_base_published) {
            if (gpu_textures_[s_native] != ImTextureID{0}) {
                RecordNativeIconsZoneAUsability(gpu_textures_[s_native], native_icons_from_rc_);
            }
            MarkPublishedDynamicIconsForReupload();
        }
        g_active_gpu_owner.store(this, std::memory_order_release);
        if (ok_native && ok_equip) {
            if (!embedded_atlases_uploaded_) {
                heap_inplace_probe_frames_ = 0u;
            }
            embedded_atlases_uploaded_ = true;
            optional_mips_uploaded_    = AreOptionalMipsUploaded();
            upload_fail_count_         = 0u;
            ResetUploadRetryBackoff();
            last_upload_fail_stage_    = "ok";
        } else {
            RecordUploadFailure(slot0_guard_hit ? "slot0_guard" : (srv_range_guard_hit ? "srv_range_guard" : "srv_slots_full"));
        }
        ++tex_epoch_;
        ReleaseUploadedPreparedCpuBuffers();
    } else {
        if (extra_published_immediate) {
            ++tex_epoch_;
        }
        in_flight_.device_ptr   = reinterpret_cast<std::uintptr_t>(raw_dev);
        in_flight_.queue_ptr    = reinterpret_cast<std::uintptr_t>(raw_q);
        in_flight_.srv_heap_ptr = reinterpret_cast<std::uintptr_t>(raw_heap);
        for (std::size_t i = 0u; i < staged_upload_cnt; ++i) {
            in_flight_.upload_buffers[i] = staged_upload_bufs[i];
        }
        in_flight_.upload_buffer_count = staged_upload_cnt;
        in_flight_.cmd_allocator       = cmd_alloc.Detach();
        in_flight_.cmd_list            = cmd_list.Detach();
        in_flight_.fence               = signaled ? fence.Detach() : nullptr;
        in_flight_.fence_target_value  = kTargetFence;
        in_flight_.fallback_frames_waited = 0u;
        for (std::size_t i = 0u; i < staged_tex_cnt; ++i) {
            in_flight_.staged_slots[i] = staged_slots[i];
            for (std::uint32_t m = 0u; m < kMaxMipSrvLevels; ++m) {
                in_flight_.staged_gpu_ptrs[i][m] = staged_gpu_ptrs[i][m];
            }
        }
        in_flight_.staged_count                = staged_tex_cnt;
        in_flight_.staged_fallback_glyph_count = 0u;
        in_flight_.staged_fallback_row_mask    = 0u;
        in_flight_.staged_dynamic_slot_mask    = 0u;
        in_flight_.has_staged_fallback         = false;
        MarkInFlightActive();
        if (!embedded_atlases_uploaded_) {
            last_upload_fail_stage_ = "in_flight";
        }
    }
#endif
}

bool D3D12TexManager::Initialize() noexcept {
    dynamic_cache_owned_ = true;
    // 宿主已注入抽象 D3D12 上下文提供器时，在 OnPluginLoad 阶段即刻启动后台 CPU 解压线程，
    // 并行完成 RCDATA 201 (native_icons1024) 与 194 装备图集解压及 Lanczos Mip 计算，首帧 Present 0ms 等待！
    if (!using_external_uploader_.load(std::memory_order_acquire) && HasHostD3D12ContextProvider()) {
        (void)StartAsyncAtlasPrep(last_self_module_, 0x03u);
    }
    TryLoadEmbeddedAssets(last_self_module_, nullptr);
    initialized_ = true;
    return true;
}

void D3D12TexManager::SetHostD3D12ContextProvider(const HostD3D12ContextProvider& provider) noexcept {
    CancelAndJoinAsyncAtlasPrep();
    ReleaseAllGpuTextures();
    if (gpu_hang_detected_ || in_flight_.active) {
        (void)ParkUnretiredIntoPendingLedger(false);
    }

    d3d12_provider_                     = provider;
    native_d3d12_ready_.store(false, std::memory_order_release);
    embedded_atlases_uploaded_          = false;
    optional_mips_uploaded_             = false;
    optional_backfill_blocked_by_slot0_ = false;
    upload_fail_count_                  = 0u;
    ResetUploadRetryBackoff();
    last_upload_fail_stage_             = "not_ready";
    ++tex_epoch_;
    last_applied_epoch_                 = 0u;
}

bool D3D12TexManager::EnsureUploaded(void* self_module, ImDrawList* draw_list) noexcept {
    dynamic_cache_owned_ = true;
    if (self_module != nullptr) {
        last_self_module_ = self_module;
    }
    if (!initialized_) {
        initialized_ = true;
    }

    (void)TryRetirePendingLedger(false);

    // 1. 优先核查宿主是否因全屏切换/Resize 重建了 SRV Heap、Device 或绑定上下文：
    //    必须在 PollInFlightUpload 之前执行，确保第一时间清零全部对外公共 SRV 句柄并递增 tex_epoch_，
    //    绝不允许旧堆在途上传在换堆帧发布“旧堆非零脏句柄 + 新 tex_epoch_”！
    bool transient_unready = false;
    if (DetectDeviceOrHeapSwitch(draw_list, &transient_unready)) {
        const SrvHeapBindingIdentity old_heap_id = CaptureCurrentHeapIdentity(
            reinterpret_cast<void*>(bound_device_ptr_),
            reinterpret_cast<void*>(bound_srv_heap_ptr_));
        InvalidatePublicSrvHandles();
        ReleaseAllGpuTextures();
        if (gpu_hang_detected_ || in_flight_.active) {
            void* cur_dev  = nullptr;
            void* cur_heap = nullptr;
            if (d3d12_provider_.query_context_fn != nullptr) {
                HostD3D12ContextSnapshot snap{};
                bool ok = false;
                if (safe_mem::SafeInvokeVoid([&]() noexcept {
                        ok = d3d12_provider_.query_context_fn(&snap, d3d12_provider_.user_ctx);
                    }, "texmgr_ensure_park_query_ctx") && ok) {
                    cur_dev  = snap.device;
                    cur_heap = snap.srv_heap;
                }
            }
            const SrvHeapBindingIdentity cur_live_id = ProbeLiveHeapIdentity(cur_dev, cur_heap);
            (void)ParkUnretiredIntoPendingLedger(old_heap_id.MatchesLiveHeap(cur_live_id));
        }
        embedded_atlases_uploaded_          = false;
        optional_mips_uploaded_             = false;
        optional_backfill_blocked_by_slot0_ = false;
        upload_fail_count_                  = 0u;
        ResetUploadRetryBackoff();
        last_upload_fail_stage_             = gpu_hang_detected_ ? "gpu_hang" : "not_ready";
    } else if (transient_unready) {
        // [Aud-B #4] 瞬态探针未就绪（未换设备/堆）：立即清零对外公共 SRV 句柄并递增 tex_epoch_ 切回安全模式，
        // 保留已校验 native_slots_ 待探针恢复后核对堆代数与 Fence 完成后立即重新导出！
        native_d3d12_ready_.store(false, std::memory_order_release);
        InvalidatePublicSrvHandles();
        last_upload_fail_stage_ = "not_ready";
    }

    (void)PollInFlightUpload(false);

    if (gpu_hang_detected_) {
        last_upload_fail_stage_ = "gpu_hang";
    } else if (embedded_atlases_uploaded_) {
        last_upload_fail_stage_ = "ok";
        optional_mips_uploaded_ = AreOptionalMipsUploaded();
        // 当双核心 1024 主图集已就绪，但可选多级 Mip (Mip1/Mip2) 尚未补齐时：
        // 一旦检测到宿主 SRV 描述符槽位可用，主动补传之前因槽位不足跳过的额外 Mip！
        if (!optional_mips_uploaded_ &&
            !optional_backfill_blocked_by_slot0_ &&
            !in_flight_.active) {
            const bool can_backfill =
                using_external_uploader_ ? AdvanceAndCheckRetryCooldown()
                                         : (CanAllocateHostSrvSlot() && AdvanceAndCheckRetryCooldown());
            if (can_backfill) {
                TryLoadEmbeddedAssets(self_module, draw_list);
            }
        }
    } else if (!in_flight_.active) {
        if (AdvanceAndCheckRetryCooldown()) {
            TryLoadEmbeddedAssets(self_module, draw_list);
        }
    }

    if (!gpu_hang_detected_ &&
        embedded_atlases_uploaded_ &&
        !in_flight_.active &&
        HasPendingDynamicIconWork()) {
        (void)FlushDynamicNativeIconsIfNeeded(draw_list);
    }
    return initialized_;
}

namespace detail {
void BridgeReleaseFallbackGlyphGdiContext() noexcept;
} // namespace detail

void D3D12TexManager::Shutdown() noexcept {
    // 先置位原子取消标志并确定性 join 后台图集准备线程、释放所有 CPU 侧 staging 缓冲，杜绝卸载竞态与工作集残留
    CancelAndJoinAsyncAtlasPrep();
    ReleaseAllGpuTextures();
    const bool is_singleton =
        (this == g_singleton_instance_ptr.load(std::memory_order_acquire));
    if (dynamic_cache_owned_ || is_singleton) {
        ShutdownDynamicIconWorkerAndCache();
        dynamic_cache_owned_ = false;
    }
    native_icons_from_rc_ = false;
    detail::BridgeReleaseFallbackGlyphGdiContext();

    for (std::size_t i = 0; i < kSpriteSlotCount; ++i) {
        dynamic_meshes_[i].has_custom = false;
        dynamic_meshes_[i].grid_w     = 0u;
        dynamic_meshes_[i].grid_h     = 0u;
        dynamic_meshes_[i].rect_count = 0u;
    }

    embedded_atlases_uploaded_          = false;
    optional_mips_uploaded_             = false;
    optional_backfill_blocked_by_slot0_ = false;
    native_d3d12_ready_                 = false;
    initialized_                        = false;
    upload_fail_count_                  = 0u;
    ResetUploadRetryBackoff();
    if (!gpu_hang_detected_) {
        bound_srv_user_ctx_      = nullptr;
        bound_alloc_srv_fn_      = nullptr;
        bound_free_srv_fn_       = nullptr;
        bound_heap_start_cpu_    = 0u;
        bound_heap_start_gpu_    = 0u;
        bound_descriptor_inc_    = 0u;
        bound_heap_capacity_     = 64u;
        bound_heap_generation_   = 0u;
        bound_provider_heap_gen_ = 0u;
        last_upload_fail_stage_  = "not_ready";
    } else {
        last_upload_fail_stage_ = "gpu_hang";
    }
    if (!using_external_uploader_) {
        create_tex_fn_  = nullptr;
        destroy_tex_fn_ = nullptr;
    }
    ++tex_epoch_;
    last_applied_epoch_ = 0u;
}

void D3D12TexManager::SetExternalTextureUploader(
    HostCreateTextureRgbaFn create_fn,
    HostDestroyTextureFn destroy_fn,
    void* user_ctx) noexcept {
    CancelAndJoinAsyncAtlasPrep();
    ReleaseAllGpuTextures();

    using_external_uploader_.store(create_fn != nullptr, std::memory_order_release);
    create_tex_fn_                      = create_fn;
    destroy_tex_fn_                     = destroy_fn;
    uploader_user_ctx_                  = user_ctx;
    embedded_atlases_uploaded_          = false;
    optional_mips_uploaded_             = false;
    optional_backfill_blocked_by_slot0_ = false;
    upload_fail_count_                  = 0u;
    ResetUploadRetryBackoff();
    ++tex_epoch_;
    last_applied_epoch_ = 0u;
}

bool D3D12TexManager::RegisterRgbaSprite(
    HudSpriteId id,
    const std::uint8_t* rgba_pixels,
    std::uint32_t width,
    std::uint32_t height) noexcept {
    const auto slot = static_cast<std::size_t>(id);
    if (slot >= kSpriteSlotCount || !rgba_pixels || width == 0u || height == 0u) {
        return false;
    }

    if (using_external_uploader_ && create_tex_fn_ != nullptr) {
        if (id == HudSpriteId::NativeIconsAtlas1024) {
            ClearDegradedNativeIconsIfMatches(gpu_textures_[slot]);
        }
        if (destroy_tex_fn_ != nullptr) {
            const ImTextureID main_tex = gpu_textures_[slot];
            bool main_destroyed = false;
            for (std::uint32_t m = 0u; m < kMaxMipSrvLevels; ++m) {
                const ImTextureID mt = gpu_mip_textures_[slot][m];
                if (mt != ImTextureID{0}) {
                    if (mt == main_tex) {
                        if (!main_destroyed) {
                            destroy_tex_fn_(mt, uploader_user_ctx_);
                            main_destroyed = true;
                            if (allocated_srv_count_ > 0u) --allocated_srv_count_;
                        }
                    } else {
                        destroy_tex_fn_(mt, uploader_user_ctx_);
                        if (allocated_srv_count_ > 0u) --allocated_srv_count_;
                    }
                    gpu_mip_textures_[slot][m] = ImTextureID{0};
                }
            }
            if (main_tex != ImTextureID{0} && !main_destroyed) {
                destroy_tex_fn_(main_tex, uploader_user_ctx_);
                if (allocated_srv_count_ > 0u) --allocated_srv_count_;
            }
        } else {
            for (std::uint32_t m = 0u; m < kMaxMipSrvLevels; ++m) {
                gpu_mip_textures_[slot][m] = ImTextureID{0};
            }
        }
        const ImTextureID created   = create_tex_fn_(rgba_pixels, width, height, uploader_user_ctx_);
        gpu_textures_[slot]         = created;
        gpu_mip_textures_[slot][0]  = created;
        if (id == HudSpriteId::FallbackGlyphAtlas1024) {
            fallback_atlas_tex_atomic_.store(static_cast<std::uint64_t>(created), std::memory_order_release);
            fallback_srv_allocated_.store(created != ImTextureID{0}, std::memory_order_release);
        } else if (id == HudSpriteId::NativeIconsAtlas1024 && created != ImTextureID{0}) {
            RecordNativeIconsZoneAUsability(created, true);
        }
        if (created != ImTextureID{0}) {
            ++allocated_srv_count_;
            g_active_gpu_owner.store(this, std::memory_order_release);
        }
    } else {
        (void)UploadNativeTextureSlot(slot, rgba_pixels, width, height);
    }

    DynamicMicroMeshSlot& mesh = dynamic_meshes_[slot];
    mesh.rect_count = BakeRgbaToMicroMesh(rgba_pixels, width, height, mesh.grid_w, mesh.grid_h, mesh.rects);
    mesh.has_custom = (mesh.rect_count > 0u);

    ++tex_epoch_;
    return (gpu_textures_[slot] != ImTextureID{0}) || mesh.has_custom;
}

ImTextureID D3D12TexManager::GetGpuTexture(HudSpriteId id) const noexcept {
    const auto slot = static_cast<std::size_t>(id);
    if (slot >= kSpriteSlotCount) {
        return ImTextureID{0};
    }
    if (gpu_textures_[slot] != ImTextureID{0}) {
        return gpu_textures_[slot];
    }
    // 仅当本对象是未独立绑定上下文的全局代理单例 Instance() 时，才从当前活跃 owner 共享有效句柄，
    // 彻底杜绝设备/堆切换后已清零句柄的实例误回退读到旧实例非零脏句柄！
    if (this == &Instance() &&
        !using_external_uploader_ &&
        bound_device_ptr_ == 0u &&
        bound_srv_heap_ptr_ == 0u) {
        const D3D12TexManager* owner = g_active_gpu_owner.load(std::memory_order_acquire);
        if (owner != nullptr && owner != this && owner->HasNativeD3D12Textures()) {
            return owner->gpu_textures_[slot];
        }
    }
    return ImTextureID{0};
}

ImTextureID D3D12TexManager::GetGpuTextureForMip(HudSpriteId id, std::uint32_t mip_level) const noexcept {
    const auto slot = static_cast<std::size_t>(id);
    if (slot >= kSpriteSlotCount || mip_level >= kMaxMipSrvLevels) {
        return ImTextureID{0};
    }
    if (mip_level == 0u) {
        return GetGpuTexture(id);
    }
    if (gpu_mip_textures_[slot][mip_level] != ImTextureID{0}) {
        return gpu_mip_textures_[slot][mip_level];
    }
    if (this == &Instance() &&
        !using_external_uploader_ &&
        bound_device_ptr_ == 0u &&
        bound_srv_heap_ptr_ == 0u) {
        const D3D12TexManager* owner = g_active_gpu_owner.load(std::memory_order_acquire);
        if (owner != nullptr && owner != this && owner->HasNativeD3D12Textures()) {
            return owner->gpu_mip_textures_[slot][mip_level];
        }
    }
    return ImTextureID{0};
}

std::size_t D3D12TexManager::QueryHostFreeSrvSlots() const noexcept {
    auto query_from = [](const HostD3D12ContextProvider& prov) noexcept -> std::size_t {
        if (prov.query_context_fn == nullptr) {
            return 0u;
        }
        HostD3D12ContextSnapshot ctx{};
        bool queried = false;
        if (!safe_mem::SafeInvokeVoid([&]() noexcept {
                queried = prov.query_context_fn(&ctx, prov.user_ctx);
            }, "texmgr_query_free_srv_slots") || !queried) {
            return 0u;
        }
        return ctx.free_srv_slots_known ? static_cast<std::size_t>(ctx.free_srv_slots) : 0u;
    };
    if (d3d12_provider_.query_context_fn != nullptr) {
        return query_from(d3d12_provider_);
    }
    const D3D12TexManager* owner = g_active_gpu_owner.load(std::memory_order_acquire);
    if (owner != nullptr && owner != this && owner->d3d12_provider_.query_context_fn != nullptr) {
        return query_from(owner->d3d12_provider_);
    }
    return 0u;
}

const char* D3D12TexManager::GetLastUploadFailStage() const noexcept {
    return last_upload_fail_stage_ ? last_upload_fail_stage_ : "not_ready";
}

bool D3D12TexManager::HasSpriteVisual(HudSpriteId id) const noexcept {
    const auto slot = static_cast<std::size_t>(id);
    if (slot >= kSpriteSlotCount) {
        return false;
    }
    return (GetGpuTexture(id) != ImTextureID{0}) || dynamic_meshes_[slot].has_custom;
}

void D3D12TexManager::ExportSquadHudTextures(ui::SquadHudTextures& out_textures) const noexcept {
    out_textures.native_icons_atlas_1024 = GetGpuTexture(HudSpriteId::NativeIconsAtlas1024);
    out_textures.native_icons_atlas_mip1 = GetGpuTextureForMip(HudSpriteId::NativeIconsAtlas1024, 1u);
    out_textures.native_icons_atlas_mip2 = GetGpuTextureForMip(HudSpriteId::NativeIconsAtlas1024, 2u);
    out_textures.equipment_atlas_1024    = GetGpuTexture(HudSpriteId::EquipmentAtlas1024);
    out_textures.equipment_atlas_mip1    = GetGpuTextureForMip(HudSpriteId::EquipmentAtlas1024, 1u);
}

void D3D12TexManager::ExportKillHudTextures(KillAndMarkersHudTextures& out_textures) const noexcept {
    out_textures.equipment_atlas_1024    = GetGpuTexture(HudSpriteId::EquipmentAtlas1024);
    out_textures.equipment_atlas_mip1    = GetGpuTextureForMip(HudSpriteId::EquipmentAtlas1024, 1u);
    out_textures.native_icons_atlas_1024 = GetGpuTexture(HudSpriteId::NativeIconsAtlas1024);
    out_textures.native_icons_atlas_mip1 = GetGpuTextureForMip(HudSpriteId::NativeIconsAtlas1024, 1u);
    out_textures.native_icons_atlas_mip2 = GetGpuTextureForMip(HudSpriteId::NativeIconsAtlas1024, 2u);
}

ui::SquadHudTextures D3D12TexManager::BuildSquadHudTextures() const noexcept {
    ui::SquadHudTextures out{};
    ExportSquadHudTextures(out);
    return out;
}

KillAndMarkersHudTextures D3D12TexManager::BuildKillHudTextures() const noexcept {
    KillAndMarkersHudTextures out{};
    ExportKillHudTextures(out);
    return out;
}

ui::SquadHudTextures D3D12TexManager::GetSquadTextures() const noexcept {
    return BuildSquadHudTextures();
}

KillAndMarkersHudTextures D3D12TexManager::GetKillTextures() const noexcept {
    return BuildKillHudTextures();
}

void D3D12TexManager::ApplyToRenderers(
    ui::SquadHudRenderer& squad_hud,
    KillAndMarkersHudRenderer& kill_hud) const noexcept {
    if (last_applied_epoch_ == tex_epoch_ &&
        last_applied_squad_ == &squad_hud &&
        last_applied_kill_ == &kill_hud) {
        return;
    }

    squad_hud.SetTextures(BuildSquadHudTextures());
    kill_hud.SetTextures(BuildKillHudTextures());

    last_applied_epoch_ = tex_epoch_;
    last_applied_squad_ = &squad_hud;
    last_applied_kill_  = &kill_hud;
}

// ============================================================================
// 双保险 1024 原生补给图标与 194 款无损装备图标渲染实现
// ============================================================================

bool D3D12TexManager::DrawSprite(
    ImDrawList* dl,
    HudSpriteId id,
    const ImVec2& min_pos,
    const ImVec2& max_pos,
    float alpha_mul,
    ImU32 tint_col) const noexcept {
    if (!dl) return false;
    const auto slot = static_cast<std::size_t>(id);
    if (slot >= kSpriteSlotCount) return false;

    const ImVec2 raw_p0 = SafePos(min_pos);
    const ImVec2 raw_p1 = SafePos(max_pos);
    if (raw_p1.x - raw_p0.x <= 0.5f || raw_p1.y - raw_p0.y <= 0.5f || alpha_mul <= 0.002f) {
        return false;
    }

    float sx0 = raw_p0.x, sy0 = raw_p0.y, sx1 = raw_p1.x, sy1 = raw_p1.y;
    SnapPixelRect(sx0, sy0, sx1, sy1);
    const ImVec2 p0(sx0, sy0);
    const ImVec2 p1(sx1, sy1);

    const ImU32 mod_tint = ScaleAlpha(tint_col, Clamp01(alpha_mul));
    if (((mod_tint >> IM_COL32_A_SHIFT) & 0xFFu) == 0u) {
        return false;
    }

    // 1. 优先通道 A：该槽位拥有独立上传的 GPU 纹理句柄
    const ImTextureID direct_tex = GetGpuTexture(id);
    if (direct_tex != ImTextureID{0}) {
        if (!CanSafelyAppendVertices(dl, 4)) return false;
        dl->AddImage(direct_tex, p0, p1, ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), mod_tint);
        return true;
    }

    // 2. 回退通道 B：动态注册的自定义微网格
    if (dynamic_meshes_[slot].has_custom) {
        const DynamicMicroMeshSlot& m = dynamic_meshes_[slot];
        return EmitBakedMicroRectsBatch(
            dl, m.rects, m.rect_count, m.grid_w, m.grid_h, p0, p1, alpha_mul, tint_col);
    }

    return false;
}

bool D3D12TexManager::DrawNativeSupplyColorIcon(
    ImDrawList* dl,
    textures::HudColorIconId icon_id,
    const ImVec2& min_pos,
    const ImVec2& max_pos,
    float alpha_mul,
    ImU32 tint_col) const noexcept {
#if IF_TEXMGR_HAS_EMBEDDED_TEXTURES
    if (!dl) return false;
    const ImVec2 raw_p0 = SafePos(min_pos);
    const ImVec2 raw_p1 = SafePos(max_pos);
    if (raw_p1.x - raw_p0.x <= 0.5f || raw_p1.y - raw_p0.y <= 0.5f || alpha_mul <= 0.002f) {
        return false;
    }
    float sx0 = raw_p0.x, sy0 = raw_p0.y, sx1 = raw_p1.x, sy1 = raw_p1.y;
    SnapPixelRect(sx0, sy0, sx1, sy1);
    const ImVec2 p0(sx0, sy0);
    const ImVec2 p1(sx1, sy1);
    const float  dst_w = p1.x - p0.x;
    const float  dst_h = p1.y - p0.y;
    const ImU32 mod_tint = ScaleAlpha(tint_col, Clamp01(alpha_mul));
    if (((mod_tint >> IM_COL32_A_SHIFT) & 0xFFu) == 0u) {
        return false;
    }

    // 1) 优先从 1024x1024 原生图标主图集顶排补给紧裁剪区采样（单一数据源 textures::kNativeIconBoxes + 动态锐利 Mip1/Mip2）
    const ImTextureID native_m0 = GetNativeIconsAtlas1024();
    if (native_m0 != ImTextureID{0} && CanSafelyAppendVertices(dl, 4)) {
        const auto idx = static_cast<std::size_t>(icon_id) % 4u;
#if IF_TEXMGR_HAS_NATIVE_ATLAS_TABLE || IF_TEXMGR_HAS_LOSSLESS_RC
        const textures::AtlasPixelBox box = textures::kNativeIconBoxes[idx];
#else
        constexpr textures::AtlasPixelBox kFallbackBoxes1024[4] = {
            {5u,   5u,  94u, 94u}, // Ammo
            {112u, 36u, 96u, 32u}, // Stim (0 deg horizontal)
            {242u, 9u,  52u, 86u}, // Grenade (G-12 HE)
            {337u, 6u,  54u, 68u}, // Backpack
        };
        const textures::AtlasPixelBox box = kFallbackBoxes1024[idx];
#endif
        ImVec2 ip0 = p0;
        ImVec2 ip1 = p1;
        float fit_w = dst_w;
        float fit_h = dst_h;
        if (icon_id != textures::HudColorIconId::Ammo && box.w > 0u && box.h > 0u) {
            const float k  = std::min(dst_w / static_cast<float>(box.w), dst_h / static_cast<float>(box.h));
            const float cw = static_cast<float>(box.w) * k;
            const float ch = static_cast<float>(box.h) * k;
            float fx0 = p0.x + (dst_w - cw) * 0.5f;
            float fy0 = p0.y + (dst_h - ch) * 0.5f;
            float fx1 = fx0 + cw;
            float fy1 = fy0 + ch;
            SnapPixelRect(fx0, fy0, fx1, fy1);
            if (fx1 <= fx0) fx1 = fx0 + 1.0f;
            if (fy1 <= fy0) fy1 = fy0 + 1.0f;
            ip0   = ImVec2(fx0, fy0);
            ip1   = ImVec2(fx1, fy1);
            fit_w = fx1 - fx0;
            fit_h = fy1 - fy0;
        }
        const ImTextureID native_m1 = GetGpuTextureForMip(HudSpriteId::NativeIconsAtlas1024, 1u);
        const ImTextureID native_m2 = GetGpuTextureForMip(HudSpriteId::NativeIconsAtlas1024, 2u);
        const ImTextureID sharp_tex = SelectSharpMipTexture(
            native_m0,
            native_m1,
            native_m2,
            static_cast<float>(box.w),
            static_cast<float>(box.h),
            fit_w,
            fit_h);
        const float eff_dim = (native_m2 != ImTextureID{0} && sharp_tex == native_m2)
            ? 256.0f
            : ((native_m1 != ImTextureID{0} && sharp_tex == native_m1) ? 512.0f : 1024.0f);
        ImVec2 uv0{}, uv1{};
        AtlasPixelBoxToUv1024(box, uv0, uv1, eff_dim);
        dl->AddImage(sharp_tex, ip0, ip1, uv0, uv1, mod_tint);
        return true;
    }

    // 2) 次选从 1024x1024 无损装备图集采样（严格等比居中 + 半纹素内缩保护，防止 3:1 水平针剂或窄手雷拉伸失真）
    const textures::ColorSpriteDesc& sp = textures::GetHudColorIconSprite(icon_id);
    ImVec2 fit_p0 = p0;
    ImVec2 fit_p1 = p1;
    float  fit_w  = dst_w;
    float  fit_h  = dst_h;
    if (icon_id != textures::HudColorIconId::Ammo && sp.width > 0u && sp.height > 0u) {
        const float k  = std::min(dst_w / static_cast<float>(sp.width), dst_h / static_cast<float>(sp.height));
        const float cw = static_cast<float>(sp.width) * k;
        const float ch = static_cast<float>(sp.height) * k;
        float fx0 = p0.x + (dst_w - cw) * 0.5f;
        float fy0 = p0.y + (dst_h - ch) * 0.5f;
        float fx1 = fx0 + cw;
        float fy1 = fy0 + ch;
        SnapPixelRect(fx0, fy0, fx1, fy1);
        if (fx1 <= fx0) fx1 = fx0 + 1.0f;
        if (fy1 <= fy0) fy1 = fy0 + 1.0f;
        fit_p0 = ImVec2(fx0, fy0);
        fit_p1 = ImVec2(fx1, fy1);
        fit_w  = fx1 - fx0;
        fit_h  = fy1 - fy0;
    }

    const ImTextureID equip_m0 = GetEquipmentAtlas1024();
    if (equip_m0 != ImTextureID{0} && CanSafelyAppendVertices(dl, 4)) {
        const ImTextureID equip_m1  = GetGpuTextureForMip(HudSpriteId::EquipmentAtlas1024, 1u);
        const ImTextureID sharp_tex = SelectSharpMipTexture(
            equip_m0,
            equip_m1,
            ImTextureID{0},
            static_cast<float>(sp.width),
            static_cast<float>(sp.height),
            fit_w,
            fit_h);
        const float eff_dim = (equip_m1 != ImTextureID{0} && sharp_tex == equip_m1) ? 512.0f : 1024.0f;
        float u0 = sp.u0;
        float v0 = sp.v0;
        float u1 = sp.u1;
        float v1 = sp.v1;
        ApplyHalfTexelInsetUv(u0, v0, u1, v1, eff_dim, eff_dim);
        dl->AddImage(sharp_tex, fit_p0, fit_p1, ImVec2(u0, v0), ImVec2(u1, v1), mod_tint);
        return true;
    }

    // 3) 离线回退：DrawColorSpriteImmediate / 微网格（同样严格等比居中适配）
    const std::span<const textures::ColorRectRun> runs = textures::GetColorRuns(sp);
    if (!runs.empty()) {
        const auto* micro_ptr = reinterpret_cast<const BakedMicroRect*>(runs.data());
        return EmitBakedMicroRectsBatch(
            dl, micro_ptr, runs.size(), sp.width, sp.height, fit_p0, fit_p1, alpha_mul, tint_col);
    }
#else
    (void)dl; (void)icon_id; (void)min_pos; (void)max_pos; (void)alpha_mul; (void)tint_col;
#endif
    return false;
}

// ============================================================================
// 原版 194 款无损装备图标绘制（GPU 1024x1024 图集 1-Quad 优先 -> 离线 Alpha 微网格回退）
// ============================================================================

bool D3D12TexManager::DrawEquipmentIconDesc(
    ImDrawList* dl,
    const textures::EquipmentIconDesc* icon,
    const ImVec2& min_pos,
    const ImVec2& max_pos,
    ImU32 col,
    ImTextureID explicit_equip_atlas) noexcept {
#if IF_TEXMGR_HAS_EMBEDDED_TEXTURES
    if (!dl || !icon || icon->width == 0u || icon->height == 0u) return false;
    const std::uint32_t base_a = (col >> IM_COL32_A_SHIFT) & 0xFFu;
    if (base_a == 0u) return false;

    const ImVec2 p0 = SafePos(min_pos);
    const ImVec2 p1 = SafePos(max_pos);
    const float  bw = p1.x - p0.x;
    const float  bh = p1.y - p0.y;
    if (bw <= 2.0f || bh <= 2.0f) return false;

    const float scale  = std::min(bw / static_cast<float>(icon->width), bh / static_cast<float>(icon->height));
    const float draw_w = static_cast<float>(icon->width) * scale;
    const float draw_h = static_cast<float>(icon->height) * scale;
    const float ox     = p0.x + (bw - draw_w) * 0.5f;
    const float oy     = p0.y + (bh - draw_h) * 0.5f;

    // 1) 优先通道 A：采样已上传的 1024x1024 原版无损装备 GPU 图集（自动切换锐利 Mip1 + 半纹素内缩 + 整数像素吸附，仅 1 个 Quad！）
    const auto& mgr = Instance();
    const ImTextureID equip_m1 = mgr.GetGpuTextureForMip(HudSpriteId::EquipmentAtlas1024, 1u);
    const ImTextureID equip_tex = (explicit_equip_atlas != ImTextureID{0})
                                      ? explicit_equip_atlas
                                      : SelectSharpMipTexture(
                                            mgr.GetEquipmentAtlas1024(),
                                            equip_m1,
                                            ImTextureID{0},
                                            static_cast<float>(icon->width),
                                            static_cast<float>(icon->height),
                                            draw_w,
                                            draw_h);
    if (equip_tex != ImTextureID{0}) {
        if (!CanSafelyAppendVertices(dl, 4)) return false;
        float qx0 = ox, qy0 = oy, qx1 = ox + draw_w, qy1 = oy + draw_h;
        SnapPixelRect(qx0, qy0, qx1, qy1);
        const float eff_dim =
            (explicit_equip_atlas == ImTextureID{0} && equip_m1 != ImTextureID{0} && equip_tex == equip_m1)
                ? 512.0f
                : static_cast<float>(textures::kEquipmentAtlasWidth);
        float u0 = icon->u0;
        float v0 = icon->v0;
        float u1 = icon->u1;
        float v1 = icon->v1;
        ApplyHalfTexelInsetUv(u0, v0, u1, v1, eff_dim, eff_dim);
        dl->AddImage(
            equip_tex,
            SafePos(qx0, qy0),
            SafePos(qx1, qy1),
            ImVec2(u0, v0),
            ImVec2(u1, v1),
            col);
        return true;
    }

    // 2) 离线回退通道 B：使用内嵌无损 AlphaRectRun 微网格极速批处理
    const std::span<const textures::AlphaRectRun> runs = textures::GetAlphaRuns(*icon);
    if (runs.empty()) return false;

    int valid_cnt = 0;
    for (const auto& r : runs) {
        if (r.w > 0u && r.h > 0u && ((base_a * r.a + 127u) / 255u) > 0u) {
            ++valid_cnt;
        }
    }
    if (valid_cnt <= 0 || !CanSafelyAppendVertices(dl, valid_cnt * 4)) {
        return false;
    }

    ScopedWhitePixelTextureGuard tex_guard(dl);
    const ImVec2 uv  = GetWhitePixelUv(dl);
    const ImU32  rgb = col & ~IM_COL32_A_MASK;

    dl->PrimReserve(valid_cnt * 6, valid_cnt * 4);
    ImDrawVert*  vtx_ptr = dl->_VtxWritePtr;
    ImDrawIdx*   idx_ptr = dl->_IdxWritePtr;
    unsigned int vtx_idx = dl->_VtxCurrentIdx;

    for (const auto& r : runs) {
        if (r.w == 0u || r.h == 0u) continue;
        const std::uint32_t a = (base_a * static_cast<std::uint32_t>(r.a) + 127u) / 255u;
        if (a == 0u) continue;

        const ImU32 c  = rgb | ((a > 255u ? 255u : a) << IM_COL32_A_SHIFT);
        const float x0 = SafeCoord(ox + static_cast<float>(r.x) * scale);
        const float y0 = SafeCoord(oy + static_cast<float>(r.y) * scale);
        const float x1 = SafeCoord(ox + static_cast<float>(static_cast<std::uint32_t>(r.x) + r.w) * scale);
        const float y1 = SafeCoord(oy + static_cast<float>(static_cast<std::uint32_t>(r.y) + r.h) * scale);

        vtx_ptr[0].pos.x = x0; vtx_ptr[0].pos.y = y0; vtx_ptr[0].uv = uv; vtx_ptr[0].col = c;
        vtx_ptr[1].pos.x = x1; vtx_ptr[1].pos.y = y0; vtx_ptr[1].uv = uv; vtx_ptr[1].col = c;
        vtx_ptr[2].pos.x = x1; vtx_ptr[2].pos.y = y1; vtx_ptr[2].uv = uv; vtx_ptr[2].col = c;
        vtx_ptr[3].pos.x = x0; vtx_ptr[3].pos.y = y1; vtx_ptr[3].uv = uv; vtx_ptr[3].col = c;
        vtx_ptr += 4;

        idx_ptr[0] = static_cast<ImDrawIdx>(vtx_idx);
        idx_ptr[1] = static_cast<ImDrawIdx>(vtx_idx + 1u);
        idx_ptr[2] = static_cast<ImDrawIdx>(vtx_idx + 2u);
        idx_ptr[3] = static_cast<ImDrawIdx>(vtx_idx);
        idx_ptr[4] = static_cast<ImDrawIdx>(vtx_idx + 2u);
        idx_ptr[5] = static_cast<ImDrawIdx>(vtx_idx + 3u);
        idx_ptr += 6;
        vtx_idx += 4u;
    }

    dl->_VtxWritePtr   = vtx_ptr;
    dl->_IdxWritePtr   = idx_ptr;
    dl->_VtxCurrentIdx = vtx_idx;
    return true;
#else
    (void)dl; (void)icon; (void)min_pos; (void)max_pos; (void)col; (void)explicit_equip_atlas;
    return false;
#endif
}

bool D3D12TexManager::DrawEquipmentByHash(
    ImDrawList* dl,
    std::uint64_t item_hash,
    const ImVec2& min_pos,
    const ImVec2& max_pos,
    ImU32 col) noexcept {
#if IF_TEXMGR_HAS_EMBEDDED_TEXTURES
    if (!dl || item_hash == 0u) return false;
    const textures::EquipmentIconDesc* icon = textures::FindEquipmentIconByHash(item_hash);
    if (!icon) return false;
    return DrawEquipmentIconDesc(dl, icon, min_pos, max_pos, col);
#else
    (void)dl; (void)item_hash; (void)min_pos; (void)max_pos; (void)col;
    return false;
#endif
}

// ============================================================================
// 保留兼容的未知哈希装备兜底图标与战术矢量徽记库
// ============================================================================

void D3D12TexManager::DrawWeaponIcon(
    ImDrawList* dl,
    std::uint32_t weapon_icon_kind,
    const ImVec2& min_pos,
    const ImVec2& max_pos,
    ImU32 col) noexcept {
#if IF_TEXMGR_HAS_EMBEDDED_TEXTURES
    // 优先通过 embedded_hud_textures 的分类回退表匹配原版高清装备图标
    if (const textures::EquipmentIconDesc* fallback =
            textures::GetFallbackWeaponIcon(static_cast<WeaponIconKind>(weapon_icon_kind))) {
        if (DrawEquipmentIconDesc(dl, fallback, min_pos, max_pos, col)) {
            return;
        }
    }
#endif
    if (!dl || ((col >> IM_COL32_A_SHIFT) & 0xFFu) == 0u) return;
    if (!CanSafelyAppendVertices(dl, 32)) return;

    IconBox b{};
    if (!MakeAspectIconBox(min_pos, max_pos, 2.0f, b)) return;
    ScopedWhitePixelTextureGuard tex_guard(dl);
    const float th  = b.Stroke(1.5f);
    const ImU32 dim = ScaleAlpha(col, 0.72f);
    dl->AddRectFilled(b.Pt(0.06f, 0.40f), b.Pt(0.26f, 0.60f), dim);
    dl->AddRectFilled(b.Pt(0.26f, 0.34f), b.Pt(0.72f, 0.56f), col);
    dl->AddLine(b.Pt(0.72f, 0.44f), b.Pt(0.95f, 0.44f), col, th * 1.25f);
}

void D3D12TexManager::DrawBackpackIcon(
    ImDrawList* dl,
    BackpackKind kind,
    const ImVec2& min_pos,
    const ImVec2& max_pos,
    ImU32 col,
    bool is_active) noexcept {
    const ImU32 fg = is_active ? col : ScaleAlpha(col, 0.62f);
#if IF_TEXMGR_HAS_EMBEDDED_TEXTURES
    if (const textures::EquipmentIconDesc* fallback = textures::GetFallbackBackpackIcon(kind)) {
        if (DrawEquipmentIconDesc(dl, fallback, min_pos, max_pos, fg)) {
            return;
        }
    }
#endif
    if (!dl || ((fg >> IM_COL32_A_SHIFT) & 0xFFu) == 0u) return;
    if (!CanSafelyAppendVertices(dl, 32)) return;

    IconBox b{};
    if (!MakeSquareIconBox(min_pos, max_pos, b)) return;
    ScopedWhitePixelTextureGuard tex_guard(dl);
    dl->AddRectFilled(b.Pt(0.18f, 0.18f), b.Pt(0.82f, 0.84f), fg, b.Stroke(1.2f));
}

void D3D12TexManager::DrawTacticalIcon(
    ImDrawList* dl,
    TacticalIconId icon,
    const ImVec2& min_pos,
    const ImVec2& max_pos,
    ImU32 col) noexcept {
    if (!dl || ((col >> IM_COL32_A_SHIFT) & 0xFFu) == 0u) return;

#if IF_TEXMGR_HAS_EMBEDDED_TEXTURES
    if (icon == TacticalIconId::Stim) {
        if (Instance().DrawNativeSupplyColorIcon(dl, textures::HudColorIconId::Stim, min_pos, max_pos, 1.0f, col)) {
            return;
        }
    } else if (icon == TacticalIconId::Grenade) {
        if (Instance().DrawNativeSupplyColorIcon(dl, textures::HudColorIconId::Grenade, min_pos, max_pos, 1.0f, col)) {
            return;
        }
    }
#endif

    if (!CanSafelyAppendVertices(dl, 96)) return;
    IconBox b{};
    if (!MakeSquareIconBox(min_pos, max_pos, b)) return;
    ScopedWhitePixelTextureGuard tex_guard(dl);

    const float th  = b.Stroke(1.5f);
    const ImU32 dim = ScaleAlpha(col, 0.65f);

    switch (icon) {
        case TacticalIconId::Eagle: {
            const ImVec2 fuselage[3] = {b.Pt(0.50f, 0.08f), b.Pt(0.60f, 0.84f), b.Pt(0.40f, 0.84f)};
            const ImVec2 wing_l[3]   = {b.Pt(0.48f, 0.26f), b.Pt(0.42f, 0.72f), b.Pt(0.08f, 0.68f)};
            const ImVec2 wing_r[3]   = {b.Pt(0.52f, 0.26f), b.Pt(0.92f, 0.68f), b.Pt(0.58f, 0.72f)};
            dl->AddConvexPolyFilled(wing_l, 3, dim);
            dl->AddConvexPolyFilled(wing_r, 3, dim);
            dl->AddConvexPolyFilled(fuselage, 3, col);
            break;
        }
        case TacticalIconId::Resupply: {
            dl->AddRectFilled(b.Pt(0.18f, 0.20f), b.Pt(0.47f, 0.50f), col);
            dl->AddRectFilled(b.Pt(0.53f, 0.20f), b.Pt(0.82f, 0.50f), col);
            dl->AddRectFilled(b.Pt(0.18f, 0.56f), b.Pt(0.47f, 0.86f), col);
            dl->AddRectFilled(b.Pt(0.53f, 0.56f), b.Pt(0.82f, 0.86f), col);
            break;
        }
        case TacticalIconId::EmptyWeapon: {
            const ImVec2 dm[4] = {b.Pt(0.50f, 0.08f), b.Pt(0.92f, 0.50f), b.Pt(0.50f, 0.92f), b.Pt(0.08f, 0.50f)};
            dl->AddPolyline(dm, 4, col, ImDrawFlags_Closed, th * 1.35f);
            dl->AddLine(b.Pt(0.24f, 0.76f), b.Pt(0.76f, 0.24f), col, th * 1.6f);
            break;
        }
        default: {
            const ImVec2 v_diamond[4] = {b.Pt(0.50f, 0.10f), b.Pt(0.64f, 0.50f), b.Pt(0.50f, 0.90f), b.Pt(0.36f, 0.50f)};
            const ImVec2 h_diamond[4] = {b.Pt(0.10f, 0.50f), b.Pt(0.50f, 0.36f), b.Pt(0.90f, 0.50f), b.Pt(0.50f, 0.64f)};
            dl->AddConvexPolyFilled(v_diamond, 4, col);
            dl->AddConvexPolyFilled(h_diamond, 4, col);
            break;
        }
    }
}

bool D3D12TexManager::DownsampleRgba2xLinearLanczos(
    const std::uint8_t* src_rgba,
    std::uint32_t src_w,
    std::uint32_t src_h,
    std::uint8_t* dst_rgba,
    std::uint32_t dst_row_pitch,
    bool use_lanczos3) noexcept {
    if (src_rgba == nullptr || dst_rgba == nullptr || src_w < 2u || src_h < 2u) {
        return false;
    }
    const std::uint32_t dst_w     = std::max(1u, src_w >> 1u);
    const std::uint32_t dst_h     = std::max(1u, src_h >> 1u);
    const std::uint32_t min_pitch = dst_w * 4u;
    const std::uint32_t eff_pitch = (dst_row_pitch >= min_pitch) ? dst_row_pitch : min_pitch;

    if (dst_w <= 256u) {
        PremulRgbaFloat stack_ring[12u * 256u]{};
        if (use_lanczos3) {
            DownsampleRgba2xLanczosPremul<12>(
                src_rgba, src_w, src_h, dst_rgba, eff_pitch, dst_w, dst_h, kLanczos3Weights2x, stack_ring);
        } else {
            DownsampleRgba2xLanczosPremul<8>(
                src_rgba, src_w, src_h, dst_rgba, eff_pitch, dst_w, dst_h, kLanczos2Weights2x, stack_ring);
        }
        return true;
    }

    const std::size_t ring_bytes = static_cast<std::size_t>(12u) * static_cast<std::size_t>(dst_w) * sizeof(PremulRgbaFloat);
    auto* vm_ring = static_cast<PremulRgbaFloat*>(
        ::VirtualAlloc(nullptr, ring_bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (vm_ring == nullptr) {
        DownsampleRgbaPow2FromMip0Fallback(src_rgba, src_w, src_h, 2u, dst_rgba, eff_pitch, dst_w, dst_h);
        return true;
    }
    if (use_lanczos3) {
        DownsampleRgba2xLanczosPremul<12>(
            src_rgba, src_w, src_h, dst_rgba, eff_pitch, dst_w, dst_h, kLanczos3Weights2x, vm_ring);
    } else {
        DownsampleRgba2xLanczosPremul<8>(
            src_rgba, src_w, src_h, dst_rgba, eff_pitch, dst_w, dst_h, kLanczos2Weights2x, vm_ring);
    }
    ::VirtualFree(vm_ring, 0u, MEM_RELEASE);
    return true;
}

// ============================================================================
// 8. D3D12 动态缺字图集 (FallbackGlyphAtlas, 1024x1024 RGBA8, 32x32=1024 格)
//    - 纯动态加载 gdi32.dll (LoadLibraryW + GetProcAddress, 0 新增静态 PE 导入)
//    - ExtTextOutW 原生支持 BMP 与 4 字节 UTF-16 代理对 (如 U+7EEB 绫 / U+7EB1 纱 / U+2B689 𫚉)
//    - 仅多占 1 个宿主 SRV 槽 (5 -> 6 / 63)，增量 CopyTextureRegion 刷新脏格行
// ============================================================================
namespace {

struct ScopedSrwShared {
    SRWLOCK* lock;
    explicit ScopedSrwShared(SRWLOCK& l) noexcept : lock(&l) { ::AcquireSRWLockShared(lock); }
    ~ScopedSrwShared() noexcept { ::ReleaseSRWLockShared(lock); }
    ScopedSrwShared(const ScopedSrwShared&) = delete;
    ScopedSrwShared& operator=(const ScopedSrwShared&) = delete;
};

struct ScopedSrwExclusive {
    SRWLOCK* lock;
    explicit ScopedSrwExclusive(SRWLOCK& l) noexcept : lock(&l) { ::AcquireSRWLockExclusive(lock); }
    ~ScopedSrwExclusive() noexcept { ::ReleaseSRWLockExclusive(lock); }
    ScopedSrwExclusive(const ScopedSrwExclusive&) = delete;
    ScopedSrwExclusive& operator=(const ScopedSrwExclusive&) = delete;
};

struct DynamicGdi32Api {
    using CreateCompatibleDCFn    = HDC(WINAPI*)(HDC);
    using DeleteDCFn              = BOOL(WINAPI*)(HDC);
    using CreateDIBSectionFn      = HBITMAP(WINAPI*)(HDC, const BITMAPINFO*, UINT, void**, HANDLE, DWORD);
    using CreateFontWFn           = HFONT(WINAPI*)(int, int, int, int, int, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, LPCWSTR);
    using SelectObjectFn          = HGDIOBJ(WINAPI*)(HDC, HGDIOBJ);
    using DeleteObjectFn          = BOOL(WINAPI*)(HGDIOBJ);
    using SetBkModeFn             = int(WINAPI*)(HDC, int);
    using SetBkColorFn            = COLORREF(WINAPI*)(HDC, COLORREF);
    using SetTextColorFn          = COLORREF(WINAPI*)(HDC, COLORREF);
    using ExtTextOutWFn           = BOOL(WINAPI*)(HDC, int, int, UINT, const RECT*, LPCWSTR, UINT, const INT*);
    using GetTextExtentPoint32WFn = BOOL(WINAPI*)(HDC, LPCWSTR, int, LPSIZE);
    using GetTextMetricsWFn       = BOOL(WINAPI*)(HDC, LPTEXTMETRICW);
    using GetGlyphIndicesWFn      = DWORD(WINAPI*)(HDC, LPCWSTR, int, LPWORD, DWORD);
    using GdiFlushFn              = BOOL(WINAPI*)();

    HMODULE                 hmod{nullptr};
    CreateCompatibleDCFn    pCreateCompatibleDC{nullptr};
    DeleteDCFn              pDeleteDC{nullptr};
    CreateDIBSectionFn      pCreateDIBSection{nullptr};
    CreateFontWFn           pCreateFontW{nullptr};
    SelectObjectFn          pSelectObject{nullptr};
    DeleteObjectFn          pDeleteObject{nullptr};
    SetBkModeFn             pSetBkMode{nullptr};
    SetBkColorFn            pSetBkColor{nullptr};
    SetTextColorFn          pSetTextColor{nullptr};
    ExtTextOutWFn           pExtTextOutW{nullptr};
    GetTextExtentPoint32WFn pGetTextExtentPoint32W{nullptr};
    GetTextMetricsWFn       pGetTextMetricsW{nullptr};
    GetGlyphIndicesWFn      pGetGlyphIndicesW{nullptr};
    GdiFlushFn              pGdiFlush{nullptr};
    bool                    resolved{false};

    bool EnsureLoaded() noexcept {
        if (resolved) {
            return pExtTextOutW != nullptr;
        }
        resolved = true;
        hmod = ::GetModuleHandleW(L"gdi32.dll");
        if (!hmod) {
            hmod = ::LoadLibraryW(L"gdi32.dll");
        }
        if (!hmod) {
            return false;
        }
        pCreateCompatibleDC    = reinterpret_cast<CreateCompatibleDCFn>(reinterpret_cast<void*>(::GetProcAddress(hmod, "CreateCompatibleDC")));
        pDeleteDC              = reinterpret_cast<DeleteDCFn>(reinterpret_cast<void*>(::GetProcAddress(hmod, "DeleteDC")));
        pCreateDIBSection      = reinterpret_cast<CreateDIBSectionFn>(reinterpret_cast<void*>(::GetProcAddress(hmod, "CreateDIBSection")));
        pCreateFontW           = reinterpret_cast<CreateFontWFn>(reinterpret_cast<void*>(::GetProcAddress(hmod, "CreateFontW")));
        pSelectObject          = reinterpret_cast<SelectObjectFn>(reinterpret_cast<void*>(::GetProcAddress(hmod, "SelectObject")));
        pDeleteObject          = reinterpret_cast<DeleteObjectFn>(reinterpret_cast<void*>(::GetProcAddress(hmod, "DeleteObject")));
        pSetBkMode             = reinterpret_cast<SetBkModeFn>(reinterpret_cast<void*>(::GetProcAddress(hmod, "SetBkMode")));
        pSetBkColor            = reinterpret_cast<SetBkColorFn>(reinterpret_cast<void*>(::GetProcAddress(hmod, "SetBkColor")));
        pSetTextColor          = reinterpret_cast<SetTextColorFn>(reinterpret_cast<void*>(::GetProcAddress(hmod, "SetTextColor")));
        pExtTextOutW           = reinterpret_cast<ExtTextOutWFn>(reinterpret_cast<void*>(::GetProcAddress(hmod, "ExtTextOutW")));
        pGetTextExtentPoint32W = reinterpret_cast<GetTextExtentPoint32WFn>(reinterpret_cast<void*>(::GetProcAddress(hmod, "GetTextExtentPoint32W")));
        pGetTextMetricsW       = reinterpret_cast<GetTextMetricsWFn>(reinterpret_cast<void*>(::GetProcAddress(hmod, "GetTextMetricsW")));
        pGetGlyphIndicesW      = reinterpret_cast<GetGlyphIndicesWFn>(reinterpret_cast<void*>(::GetProcAddress(hmod, "GetGlyphIndicesW")));
        pGdiFlush              = reinterpret_cast<GdiFlushFn>(reinterpret_cast<void*>(::GetProcAddress(hmod, "GdiFlush")));
        return pCreateCompatibleDC && pDeleteDC && pCreateDIBSection && pCreateFontW &&
               pSelectObject && pDeleteObject && pSetBkMode && pSetBkColor &&
               pSetTextColor && pExtTextOutW && pGetTextExtentPoint32W;
    }
};

class FallbackGlyphCpuCache {
public:
    static constexpr std::uint32_t kAtlasW          = D3D12TexManager::kFallbackAtlasWidth;
    static constexpr std::uint32_t kAtlasH          = D3D12TexManager::kFallbackAtlasHeight;
    static constexpr std::uint32_t kCellSize        = D3D12TexManager::kFallbackCellSize;
    static constexpr std::uint32_t kGridCols        = D3D12TexManager::kFallbackGridCols;
    static constexpr std::uint32_t kMaxGlyphs       = D3D12TexManager::kFallbackMaxGlyphs;
    static constexpr std::uint32_t kCellPad         = D3D12TexManager::kFallbackCellPad;
    static constexpr std::size_t   kHashTableSize   = 2048u;
    static constexpr std::size_t   kMaxRunsPerGlyph = 80u;

    static FallbackGlyphCpuCache& Instance() noexcept {
        static FallbackGlyphCpuCache s_cache{};
        return s_cache;
    }

    ~FallbackGlyphCpuCache() noexcept {
        ReleaseGdiContextUnlocked();
        FallbackGlyphMicroRun* runs = micro_runs_heap_.exchange(nullptr, std::memory_order_acq_rel);
        if (runs != nullptr) {
            ::VirtualFree(runs, 0u, MEM_RELEASE);
        }
        std::uint8_t* buf = cpu_rgba_.exchange(nullptr, std::memory_order_acq_rel);
        if (buf != nullptr) {
            ::VirtualFree(buf, 0u, MEM_RELEASE);
        }
    }

    void ReleaseGdiContext() noexcept {
        ScopedSrwExclusive guard(lock_);
        ReleaseGdiContextUnlocked();
    }

    [[nodiscard]] const FallbackGlyphEntry* FindExisting(std::uint32_t cp) const noexcept {
        return FindExistingLockFree(cp);
    }

    [[nodiscard]] const FallbackGlyphEntry* EnsureGlyph(std::uint32_t cp) noexcept {
        if (cp < 0x20u || cp == 0xFFFDu || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            return nullptr;
        }
        // 完全无锁 acquire 哈希探测快路径：命中时 0 SRWLOCK 开销直出！
        if (const FallbackGlyphEntry* hit = FindExistingLockFree(cp)) {
            return hit;
        }

        ScopedSrwExclusive guard(lock_);
        if (const FallbackGlyphEntry* hit = FindExistingLockFree(cp)) {
            return hit;
        }
        const std::uint32_t cur_count = cached_count_.load(std::memory_order_relaxed);
        if (cur_count >= kMaxGlyphs) {
            return nullptr;
        }
        if (!EnsureCpuAtlasBufferUnlocked()) {
            return nullptr;
        }

        const auto          cell_idx = static_cast<std::uint16_t>(cur_count);
        const std::uint32_t cell_col = static_cast<std::uint32_t>(cell_idx) % kGridCols;
        const std::uint32_t cell_row = static_cast<std::uint32_t>(cell_idx) / kGridCols;

        FallbackGlyphEntry& entry = entries_[cell_idx];
        entry = FallbackGlyphEntry{};
        entry.cell_index = cell_idx;
        entry.codepoint  = cp;

        RasterizeCellWithGdiUnlocked(cp, cell_idx, cell_col, cell_row, entry);

        // 严格发布顺序（无锁 acquire/release 配对）：
        //   1. entries_[cell_idx]、cpu_rgba_ 像素与包围盒元数据已完全写入；
        //   2. 先写 hash_vals_[slot]、active_row_mask_ 与 cached_count_；
        //   3. 最后 release 存储 hash_keys_[slot] = cp；
        //   保证任何无锁读线程 acquire 命中 hash_keys_[slot] == cp 时，全部载荷与计数均严格可见！
        std::size_t slot = HashCp(cp);
        bool inserted = false;
        for (std::size_t probe = 0u; probe < kHashTableSize; ++probe) {
            if (hash_keys_[slot].load(std::memory_order_relaxed) == 0u) {
                hash_vals_[slot] = cell_idx;
                inserted = true;
                break;
            }
            slot = (slot + 1u) & (kHashTableSize - 1u);
        }

        active_row_mask_.fetch_or(1u << (cell_row & 31u), std::memory_order_release);
        cached_count_.store(cur_count + 1u, std::memory_order_release);
        if (inserted) {
            hash_keys_[slot].store(cp, std::memory_order_release);
        }
        return &entry;
    }

    std::size_t PrewarmStaticTable() noexcept {
        const std::uint32_t existing = prewarmed_count_.load(std::memory_order_acquire);
        if (existing > 0u) {
            return existing;
        }
        // 静态 HUD 全量缺失汉字与符号预热表（含 "冰羽绫纱"、"刺𫚉"、"全场最佳"、"重型威胁逼近" 等全部实机缺字）
        static constexpr std::uint32_t kStaticPrewarmCps[] = {
            0x7EEBu, // 绫
            0x7EB1u, // 纱
            0x4F73u, // 佳
            0x903Cu, // 逼
            0x72B8u, // 犸
            0x9547u, // 镇
            0x6E0Eu, // 渎 (U+6E0E)
            0x57CBu, // 埋
            0x846Cu, // 葬
            0x9704u, // 霄
            0x5531u, // 唱
            0x67D4u, // 柔
            0x6817u, // 栗
            0x7FE9u, // 翩
            0x8C46u, // 豆
            0x9999u, // 香
            0x5FBDu, // 徽
            0x62DBu, // 招
            0x6670u, // 晰
            0x6D01u, // 洁
            0x8BC4u, // 评
            0x8D3Au, // 贺
            0x5937u, // 夷
            0x87D1u, // 蟑
            0x8782u, // 螂
            0x2B689u,// 𫚉 (4 字节 CJK Ext-B)
            0x9B5Fu, // 魟 (U+9B5F)
            0x2605u, // ★
            0x25C6u, // ◆
            0x25B2u, // ▲
            0x25BCu, // ▼
            0x00B7u, // ·
            0x2014u, // —
            0x00D7u, // ×
            0x51B0u, // 冰
            0x7FBDu, // 羽
            0x523Au, // 刺
            0x5C16u, // 尖
            0x5CF0u, // 峰
            0x77DBu, // 矛
            0x711Au, // 焚
            0x8361u, // 荡
            0x9730u, // 霰
            0x69B4u, // 榴
        };
        std::size_t added = 0u;
        for (std::uint32_t cp : kStaticPrewarmCps) {
            if (EnsureGlyph(cp) != nullptr) {
                ++added;
            }
        }
        prewarmed_count_.store(static_cast<std::uint32_t>(added), std::memory_order_release);
        return added;
    }

    [[nodiscard]] const std::uint8_t* GetCpuRgba() noexcept {
        if (const std::uint8_t* p = cpu_rgba_.load(std::memory_order_acquire)) {
            return p;
        }
        ScopedSrwExclusive guard(lock_);
        (void)EnsureCpuAtlasBufferUnlocked();
        return cpu_rgba_.load(std::memory_order_acquire);
    }

    [[nodiscard]] const std::uint8_t* GetCpuRgbaConst() const noexcept {
        return cpu_rgba_.load(std::memory_order_acquire);
    }

    [[nodiscard]] std::uint32_t GetCachedCount() const noexcept {
        return cached_count_.load(std::memory_order_acquire);
    }
    [[nodiscard]] std::uint32_t GetPrewarmedCount() const noexcept {
        return prewarmed_count_.load(std::memory_order_acquire);
    }
    [[nodiscard]] std::uint32_t GetActiveRowMask() const noexcept {
        return active_row_mask_.load(std::memory_order_acquire);
    }

    [[nodiscard]] const FallbackGlyphMicroRun* GetMicroRuns(
        std::uint16_t cell_idx,
        std::uint16_t& out_cnt,
        std::uint8_t& out_bw,
        std::uint8_t& out_bh) const noexcept {
        if (static_cast<std::uint32_t>(cell_idx) >= cached_count_.load(std::memory_order_acquire)) {
            out_cnt = 0u;
            out_bw  = 0u;
            out_bh  = 0u;
            return nullptr;
        }
        // 已按需烘焙完成：纯无锁直出，0 SRWLOCK 开销！
        if (run_built_[cell_idx].load(std::memory_order_acquire) != 0u) {
            const FallbackGlyphMicroRun* pool = micro_runs_heap_.load(std::memory_order_acquire);
            if (pool != nullptr) {
                out_cnt = run_counts_[cell_idx];
                out_bw  = run_box_w_[cell_idx];
                out_bh  = run_box_h_[cell_idx];
                return pool + static_cast<std::size_t>(cell_idx) * kMaxRunsPerGlyph;
            }
        }

        // 首次回退绘制该缺字时按需堆懒分配微矩形池并现算缓存（原生 DX12 就绪时永不触发，省 ~478KB 常驻内存！）
        ScopedSrwExclusive guard(lock_);
        if (static_cast<std::uint32_t>(cell_idx) >= cached_count_.load(std::memory_order_acquire)) {
            out_cnt = 0u;
            out_bw  = 0u;
            out_bh  = 0u;
            return nullptr;
        }
        FallbackGlyphMicroRun* pool = micro_runs_heap_.load(std::memory_order_acquire);
        if (pool == nullptr) {
            constexpr std::size_t kPoolBytes =
                static_cast<std::size_t>(kMaxGlyphs) * kMaxRunsPerGlyph * sizeof(FallbackGlyphMicroRun);
            pool = static_cast<FallbackGlyphMicroRun*>(
                ::VirtualAlloc(nullptr, kPoolBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
            if (pool == nullptr) {
                out_cnt = 0u;
                out_bw  = 0u;
                out_bh  = 0u;
                return nullptr;
            }
            micro_runs_heap_.store(pool, std::memory_order_release);
        }
        FallbackGlyphMicroRun* dst_runs = pool + static_cast<std::size_t>(cell_idx) * kMaxRunsPerGlyph;
        if (run_built_[cell_idx].load(std::memory_order_relaxed) == 0u) {
            BakeMicroRunsForCellUnlocked(cell_idx, dst_runs);
            run_built_[cell_idx].store(1u, std::memory_order_release);
        }
        out_cnt = run_counts_[cell_idx];
        out_bw  = run_box_w_[cell_idx];
        out_bh  = run_box_h_[cell_idx];
        return dst_runs;
    }

private:
    static constexpr std::size_t HashCp(std::uint32_t cp) noexcept {
        std::uint32_t x = cp * 0x9E3779B1u;
        x ^= (x >> 15u);
        return static_cast<std::size_t>(x) & (kHashTableSize - 1u);
    }

    void ReleaseGdiContextUnlocked() noexcept {
        if (hdc_ != nullptr && gdi_.pSelectObject != nullptr) {
            if (old_font_ != nullptr) {
                gdi_.pSelectObject(hdc_, old_font_);
                old_font_ = nullptr;
            }
            if (old_bmp_ != nullptr) {
                gdi_.pSelectObject(hdc_, old_bmp_);
                old_bmp_ = nullptr;
            }
        }
        if (hfont_main_ != nullptr && gdi_.pDeleteObject != nullptr) {
            gdi_.pDeleteObject(hfont_main_);
            hfont_main_ = nullptr;
        }
        if (hfont_simhei_ != nullptr && gdi_.pDeleteObject != nullptr) {
            gdi_.pDeleteObject(hfont_simhei_);
            hfont_simhei_ = nullptr;
        }
        if (hfont_extb_ != nullptr && gdi_.pDeleteObject != nullptr) {
            gdi_.pDeleteObject(hfont_extb_);
            hfont_extb_ = nullptr;
        }
        if (hdib_ != nullptr && gdi_.pDeleteObject != nullptr) {
            gdi_.pDeleteObject(hdib_);
            hdib_ = nullptr;
        }
        if (hdc_ != nullptr && gdi_.pDeleteDC != nullptr) {
            gdi_.pDeleteDC(hdc_);
            hdc_ = nullptr;
        }
        dib_bits_      = nullptr;
        has_tofu_bmp_  = false;
        has_tofu_smp_  = false;
        has_tofu_extb_ = false;
    }

    [[nodiscard]] const FallbackGlyphEntry* FindExistingLockFree(std::uint32_t cp) const noexcept {
        if (cp == 0u || cp == 0xFFFDu) {
            return nullptr;
        }
        std::size_t slot = HashCp(cp);
        for (std::size_t probe = 0u; probe < kHashTableSize; ++probe) {
            const std::uint32_t key = hash_keys_[slot].load(std::memory_order_acquire);
            if (key == 0u) {
                return nullptr;
            }
            if (key == cp) {
                const std::uint16_t idx = hash_vals_[slot];
                return (idx < kMaxGlyphs) ? &entries_[idx] : nullptr;
            }
            slot = (slot + 1u) & (kHashTableSize - 1u);
        }
        return nullptr;
    }

    void BakeMicroRunsForCellUnlocked(
        std::uint16_t cell_idx,
        FallbackGlyphMicroRun* dst_runs) const noexcept {
        run_counts_[cell_idx] = 0u;
        const std::uint8_t* const cpu_rgba = cpu_rgba_.load(std::memory_order_acquire);
        if (!cpu_rgba || !dst_runs) {
            return;
        }
        const std::uint32_t cell_col = static_cast<std::uint32_t>(cell_idx) % kGridCols;
        const std::uint32_t cell_row = static_cast<std::uint32_t>(cell_idx) / kGridCols;
        const std::uint32_t base_x   = cell_col * kCellSize;
        const std::uint32_t base_y   = cell_row * kCellSize;
        const std::uint8_t  bx0      = cell_bx0_[cell_idx];
        const std::uint8_t  by0      = cell_by0_[cell_idx];
        const std::uint8_t  bw       = run_box_w_[cell_idx];
        const std::uint8_t  bh       = run_box_h_[cell_idx];

        auto quant_a = [](std::uint8_t a) noexcept -> std::uint8_t {
            if (a < 28u)  return 0u;
            if (a < 96u)  return 76u;
            if (a < 164u) return 148u;
            if (a < 220u) return 210u;
            return 255u;
        };
        auto read_cell_alpha = [&](std::uint32_t cy, std::uint32_t cx) noexcept -> std::uint8_t {
            return cpu_rgba[(static_cast<std::size_t>(base_y + cy) * kAtlasW + (base_x + cx)) * 4u + 3u];
        };

        std::uint16_t r_cnt = 0u;
        for (std::uint8_t ry = 0u; ry < bh; ++ry) {
            std::uint8_t rx = 0u;
            while (rx < bw) {
                const std::uint8_t qa = quant_a(read_cell_alpha(static_cast<std::uint32_t>(by0) + ry,
                                                                  static_cast<std::uint32_t>(bx0) + rx));
                if (qa == 0u) {
                    ++rx;
                    continue;
                }
                std::uint8_t rw = 1u;
                while (rx + rw < bw &&
                       quant_a(read_cell_alpha(static_cast<std::uint32_t>(by0) + ry,
                                               static_cast<std::uint32_t>(bx0) + rx + rw)) == qa) {
                    ++rw;
                }
                bool merged = false;
                for (std::uint16_t pi = r_cnt; pi > 0u; --pi) {
                    FallbackGlyphMicroRun& prev = dst_runs[pi - 1u];
                    if (prev.y + prev.h < ry) {
                        break;
                    }
                    if (prev.y + prev.h == ry && prev.x == rx && prev.w == rw && prev.a == qa) {
                        ++prev.h;
                        merged = true;
                        break;
                    }
                }
                if (!merged && r_cnt < kMaxRunsPerGlyph) {
                    dst_runs[r_cnt++] = FallbackGlyphMicroRun{rx, ry, rw, 1u, qa};
                }
                rx = static_cast<std::uint8_t>(rx + rw);
            }
        }
        run_counts_[cell_idx] = r_cnt;
    }

    bool EnsureCpuAtlasBufferUnlocked() noexcept {
        if (cpu_rgba_.load(std::memory_order_acquire) != nullptr) {
            return true;
        }
        constexpr std::size_t kBytes = static_cast<std::size_t>(kAtlasW) * static_cast<std::size_t>(kAtlasH) * 4u;
        auto* buf = static_cast<std::uint8_t*>(
            ::VirtualAlloc(nullptr, kBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (buf == nullptr) {
            return false;
        }
        // 整张 1024x1024 图集预置为全透明纯白 (255, 255, 255, 0)，彻底根除 Straight-Alpha 双线性采样边缘发黑
        constexpr std::size_t kPixels = static_cast<std::size_t>(kAtlasW) * static_cast<std::size_t>(kAtlasH);
        for (std::size_t i = 0u; i < kPixels; ++i) {
            std::uint8_t* p = buf + i * 4u;
            p[0] = 255u;
            p[1] = 255u;
            p[2] = 255u;
            p[3] = 0u;
        }
        cpu_rgba_.store(buf, std::memory_order_release);
        return true;
    }

    std::size_t RenderAlphaFromCurrentDcUnlocked(
        const wchar_t* wbuf,
        UINT wlen,
        std::uint8_t (&out_alpha)[kCellSize][kCellSize],
        int& out_ext_cx,
        int& out_tm_h) noexcept {
        std::memset(dib_bits_, 0, kCellSize * kCellSize * 4u);
        std::memset(out_alpha, 0, sizeof(out_alpha));
        out_ext_cx = 21;
        out_tm_h   = 28;
        if (gdi_.pGetTextMetricsW != nullptr) {
            TEXTMETRICW tm{};
            if (gdi_.pGetTextMetricsW(hdc_, &tm) && tm.tmHeight >= 14 && tm.tmHeight <= 32) {
                out_tm_h = static_cast<int>(tm.tmHeight);
            }
        }
        SIZE sz{};
        if (gdi_.pGetTextExtentPoint32W(hdc_, wbuf, static_cast<int>(wlen), &sz) && sz.cx > 0) {
            out_ext_cx = static_cast<int>(sz.cx);
        }
        RECT rc{0, 0, static_cast<LONG>(kCellSize), static_cast<LONG>(kCellSize)};
        (void)gdi_.pExtTextOutW(hdc_, 2, 2, ETO_OPAQUE | ETO_CLIPPED, &rc, wbuf, wlen, nullptr);
        if (gdi_.pGdiFlush) {
            (void)gdi_.pGdiFlush();
        }
        std::size_t count = 0u;
        for (std::uint32_t y = kCellPad; y < kCellSize - kCellPad; ++y) {
            for (std::uint32_t x = kCellPad; x < kCellSize - kCellPad; ++x) {
                const std::uint8_t* px  = dib_bits_ + (y * kCellSize + x) * 4u;
                const std::uint8_t  raw = std::max({px[0], px[1], px[2]});
                if (raw > 0u) {
                    const float norm   = static_cast<float>(raw) / 255.0f;
                    // 自然平滑 Regular 字重曲线（消除 pow(0.72)*1.08 过度发胖加粗，与宿主 msyh.ttc 融为一体）
                    const float smooth = std::pow(norm, 0.94f);
                    const auto  a_u8   = static_cast<std::uint8_t>(std::clamp(smooth * 255.0f + 0.5f, 1.0f, 255.0f));
                    out_alpha[y][x]    = a_u8;
                    ++count;
                }
            }
        }
        return count;
    }

    bool EnsureGdiContextUnlocked() noexcept {
        if (hdc_ != nullptr && hdib_ != nullptr && hfont_main_ != nullptr && dib_bits_ != nullptr) {
            return true;
        }
        if (!gdi_.EnsureLoaded()) {
            return false;
        }
        hdc_ = gdi_.pCreateCompatibleDC(nullptr);
        if (!hdc_) {
            return false;
        }
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth       = static_cast<LONG>(kCellSize);
        bmi.bmiHeader.biHeight      = -static_cast<LONG>(kCellSize); // Top-down DIB
        bmi.bmiHeader.biPlanes      = 1;
        bmi.bmiHeader.biBitCount    = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        hdib_ = gdi_.pCreateDIBSection(hdc_, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0u);
        if (!hdib_ || !bits) {
            ReleaseGdiContextUnlocked();
            return false;
        }
        dib_bits_ = static_cast<std::uint8_t*>(bits);
        old_bmp_  = gdi_.pSelectObject(hdc_, hdib_);

        // 首选 Microsoft YaHei FW_NORMAL 正向单元格高度 +28 (tmHeight=28, 2px留白无裁切, 字重/字高与宿主 msyh.ttc 误差 <1%)
        static constexpr const wchar_t* kFontFaces[] = {
            L"Microsoft YaHei",
            L"Microsoft YaHei UI",
            L"SimHei",
            L"SimSun",
        };
        for (const wchar_t* face : kFontFaces) {
            hfont_main_ = gdi_.pCreateFontW(
                28, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
            if (hfont_main_ != nullptr) {
                break;
            }
        }
        hfont_simhei_ = gdi_.pCreateFontW(
            28, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"SimHei");
        hfont_extb_ = gdi_.pCreateFontW(
            22, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"SimSun-ExtB");

        if (!hfont_main_) {
            ReleaseGdiContextUnlocked();
            return false;
        }
        old_font_ = gdi_.pSelectObject(hdc_, hfont_main_);
        gdi_.pSetBkMode(hdc_, OPAQUE);
        gdi_.pSetBkColor(hdc_, RGB(0, 0, 0));
        gdi_.pSetTextColor(hdc_, RGB(255, 255, 255));

        // 采样 .notdef 豆腐块参考位图（用于识别并剔除 GDI 缺字方块，特别是 SMP 代理对字形）
        int dummy_cx = 0;
        int dummy_tm = 28;
        const wchar_t kNonCharBmp[2] = {static_cast<wchar_t>(0xFFFFu), 0};
        const wchar_t kNonCharSmp[3] = {static_cast<wchar_t>(0xDBFFu), static_cast<wchar_t>(0xDFFEu), 0};
        gdi_.pSelectObject(hdc_, hfont_main_);
        has_tofu_bmp_ = (RenderAlphaFromCurrentDcUnlocked(kNonCharBmp, 1u, tofu_bmp_alpha_, dummy_cx, dummy_tm) > 0u);
        has_tofu_smp_ = (RenderAlphaFromCurrentDcUnlocked(kNonCharSmp, 2u, tofu_smp_alpha_, dummy_cx, dummy_tm) > 0u);
        if (hfont_extb_ != nullptr) {
            gdi_.pSelectObject(hdc_, hfont_extb_);
            has_tofu_extb_ = (RenderAlphaFromCurrentDcUnlocked(kNonCharSmp, 2u, tofu_extb_alpha_, dummy_cx, dummy_tm) > 0u);
            gdi_.pSelectObject(hdc_, hfont_main_);
        }
        return true;
    }

    [[nodiscard]] bool MatchesTofuBitmapUnlocked(const std::uint8_t (&a)[kCellSize][kCellSize]) const noexcept {
        if (has_tofu_bmp_ && std::memcmp(a, tofu_bmp_alpha_, sizeof(a)) == 0) {
            return true;
        }
        if (has_tofu_smp_ && std::memcmp(a, tofu_smp_alpha_, sizeof(a)) == 0) {
            return true;
        }
        if (has_tofu_extb_ && std::memcmp(a, tofu_extb_alpha_, sizeof(a)) == 0) {
            return true;
        }
        return false;
    }

    void RasterizeCellWithGdiUnlocked(
        std::uint32_t cp,
        std::uint16_t cell_idx,
        std::uint32_t cell_col,
        std::uint32_t cell_row,
        FallbackGlyphEntry& out_entry) noexcept {
        std::uint8_t local_alpha[kCellSize][kCellSize]{};
        int          ext_cx       = 21;
        int          tm_h         = 28;
        std::size_t  nz_px        = 0u;
        bool         used_ext_box = false;

        if (EnsureGdiContextUnlocked()) {
            wchar_t wbuf[3]{};
            UINT    wlen = 0u;
            if (cp <= 0xFFFFu) {
                wbuf[0] = static_cast<wchar_t>(cp);
                wlen    = 1u;
            } else {
                const std::uint32_t u = cp - 0x10000u;
                wbuf[0] = static_cast<wchar_t>(0xD800u | ((u >> 10u) & 0x3FFu));
                wbuf[1] = static_cast<wchar_t>(0xDC00u | (u & 0x3FFu));
                wlen    = 2u;
            }

            auto try_draw_with_font = [&](HFONT hf, bool check_glyph_idx, bool reject_tofu) noexcept -> std::size_t {
                if (!hf) return 0u;
                gdi_.pSelectObject(hdc_, hf);
                if (check_glyph_idx && wlen == 1u && gdi_.pGetGlyphIndicesW != nullptr) {
                    WORD gi = 0xFFFFu;
                    constexpr DWORD kGgiMarkNonExistingGlyphs = 1u;
                    const DWORD r = gdi_.pGetGlyphIndicesW(hdc_, wbuf, 1, &gi, kGgiMarkNonExistingGlyphs);
                    if (r == GDI_ERROR || gi == 0xFFFFu) {
                        return 0u;
                    }
                }
                int cand_cx = 21;
                int cand_tm = 28;
                const std::size_t count = RenderAlphaFromCurrentDcUnlocked(wbuf, wlen, local_alpha, cand_cx, cand_tm);
                if (count == 0u) {
                    return 0u;
                }
                if (reject_tofu && MatchesTofuBitmapUnlocked(local_alpha)) {
                    std::memset(local_alpha, 0, sizeof(local_alpha));
                    return 0u;
                }
                ext_cx = cand_cx;
                tm_h   = cand_tm;
                return count;
            };

            if (cp <= 0xFFFFu) {
                nz_px = try_draw_with_font(hfont_main_, true, true);
                if (nz_px == 0u && hfont_simhei_ != nullptr) {
                    nz_px = try_draw_with_font(hfont_simhei_, true, true);
                }
                if (nz_px == 0u && hfont_extb_ != nullptr) {
                    nz_px = try_draw_with_font(hfont_extb_, true, true);
                    if (nz_px > 0u) {
                        used_ext_box = true;
                    }
                }
                // 最后尝试 GDI Font Linking（放行系统链接字形但仍严格拦截 .notdef 豆腐块）
                if (nz_px == 0u) {
                    nz_px = try_draw_with_font(hfont_main_, false, true);
                }
            } else {
                // SMP 4 字节汉字 (如 U+2B689 𫚉)：优先 Microsoft YaHei GDI Font Linking 平滑抗锯齿渲染，次选 SimSun-ExtB
                nz_px = try_draw_with_font(hfont_main_, false, true);
                if (nz_px == 0u && hfont_extb_ != nullptr) {
                    nz_px = try_draw_with_font(hfont_extb_, false, true);
                }
                used_ext_box = true;
            }
            gdi_.pSelectObject(hdc_, hfont_main_);
        }

        // 极端无中文字库或真正不存在该 Unicode 码点时的保底矢量菱形（显式标记 is_synthetic=true，绝不画 '?' 或豆腐块）
        if (nz_px == 0u) {
            out_entry.is_synthetic = true;
            for (std::uint32_t y = 7u; y <= 24u; ++y) {
                for (std::uint32_t x = 7u; x <= 24u; ++x) {
                    const int dx = std::abs(static_cast<int>(x) - 15);
                    const int dy = std::abs(static_cast<int>(y) - 15);
                    if (dx + dy <= 8 && dx + dy >= 6) {
                        local_alpha[y][x] = 228u;
                    }
                }
            }
        } else {
            out_entry.is_synthetic = false;
        }

        // 写入 1024x1024 CPU 镜像（严守 2px 抗渗边留白，有效区 [2..29] x [2..29]）
        std::uint32_t bx0 = kCellSize - kCellPad - 1u;
        std::uint32_t by0 = kCellSize - kCellPad - 1u;
        std::uint32_t bx1 = kCellPad;
        std::uint32_t by1 = kCellPad;
        bool          any = false;

        std::uint8_t* const cpu_rgba = cpu_rgba_.load(std::memory_order_acquire);
        const std::uint32_t base_x   = cell_col * kCellSize;
        const std::uint32_t base_y   = cell_row * kCellSize;
        for (std::uint32_t y = 0u; y < kCellSize; ++y) {
            std::uint8_t* dst_row = cpu_rgba + (static_cast<std::size_t>(base_y + y) * kAtlasW + base_x) * 4u;
            for (std::uint32_t x = 0u; x < kCellSize; ++x) {
                const std::uint8_t a = local_alpha[y][x];
                dst_row[x * 4u + 0u] = 255u;
                dst_row[x * 4u + 1u] = 255u;
                dst_row[x * 4u + 2u] = 255u;
                dst_row[x * 4u + 3u] = a;
                if (a > 0u) {
                    bx0 = std::min(bx0, x);
                    by0 = std::min(by0, y);
                    bx1 = std::max(bx1, x);
                    by1 = std::max(by1, y);
                    any = true;
                }
            }
        }

        if (!any) {
            bx0 = 4u; by0 = 4u; bx1 = 27u; by1 = 27u;
        }

        const float inv_w = 1.0f / static_cast<float>(kAtlasW);
        const float inv_h = 1.0f / static_cast<float>(kAtlasH);
        out_entry.valid   = true;
        out_entry.u0      = static_cast<float>(base_x + bx0) * inv_w;
        out_entry.v0      = static_cast<float>(base_y + by0) * inv_h;
        out_entry.u1      = static_cast<float>(base_x + bx1 + 1u) * inv_w;
        out_entry.v1      = static_cast<float>(base_y + by1 + 1u) * inv_h;

        const float box_w_px   = static_cast<float>(bx1 - bx0 + 1u);
        const float box_h_px   = static_cast<float>(by1 - by0 + 1u);
        const float inv_cell_h = 1.0f / static_cast<float>(std::clamp(tm_h, 16, 32));
        if (used_ext_box || cp > 0xFFFFu || out_entry.is_synthetic || ext_cx > 23 || box_h_px > 22.0f) {
            // 4 字节汉字 (如 U+2B689 𫚉) 或外部回退字形：等比归一化至与宿主微软雅黑 Regular 汉字完全一致的视觉盒
            // (宿主 msyh.ttc Regular: CJK advance = 2048/2703 = 0.7577, 视觉框约 0.714x0.714, 顶偏约 0.185)
            const float max_dim   = std::max(box_w_px, box_h_px);
            const float box_scale = (max_dim > 1.0f) ? (0.714f / max_dim) : 0.030f;
            out_entry.width       = std::clamp(box_w_px * box_scale, 0.18f, 0.72f);
            out_entry.height      = std::clamp(box_h_px * box_scale, 0.18f, 0.72f);
            out_entry.advance_x   = 0.758f;
            out_entry.offset_x    = std::max(0.0f, (out_entry.advance_x - out_entry.width) * 0.5f);
            out_entry.offset_y    = 0.185f + (0.714f - out_entry.height) * 0.5f;
        } else {
            // Microsoft YaHei Regular (+28, tmHeight=28)：按真实 tmHeight 归一化，与宿主 stb_truetype 误差 <1%
            out_entry.offset_x  = std::clamp((static_cast<float>(bx0) - 2.0f) * inv_cell_h, 0.0f, 0.45f);
            out_entry.offset_y  = std::clamp((static_cast<float>(by0) - 2.0f) * inv_cell_h, 0.0f, 0.55f);
            out_entry.width     = std::clamp(box_w_px * inv_cell_h, 0.10f, 0.96f);
            out_entry.height    = std::clamp(box_h_px * inv_cell_h, 0.10f, 0.96f);
            out_entry.advance_x = std::clamp(static_cast<float>(ext_cx) * inv_cell_h, 0.25f, 1.00f);
        }

        // 仅记录紧凑包围盒元数据；二维微矩形游程延迟至首次调用 GetMicroRuns 时按需堆分配并从 cpu_rgba_ 现算，
        // 实机原生 DX12 下免去预计算与 ~478KB 静态常驻工作集占用！
        const auto bw = static_cast<std::uint8_t>(bx1 - bx0 + 1u);
        const auto bh = static_cast<std::uint8_t>(by1 - by0 + 1u);
        cell_bx0_[cell_idx]   = static_cast<std::uint8_t>(bx0);
        cell_by0_[cell_idx]   = static_cast<std::uint8_t>(by0);
        run_box_w_[cell_idx]  = bw;
        run_box_h_[cell_idx]  = bh;
        run_counts_[cell_idx] = 0u;
        run_built_[cell_idx].store(0u, std::memory_order_relaxed);
    }

    mutable SRWLOCK                       lock_ = SRWLOCK_INIT;
    DynamicGdi32Api                       gdi_{};
    HDC                                   hdc_{nullptr};
    HBITMAP                               hdib_{nullptr};
    HGDIOBJ                               old_bmp_{nullptr};
    HFONT                                 hfont_main_{nullptr};
    HFONT                                 hfont_simhei_{nullptr};
    HFONT                                 hfont_extb_{nullptr};
    HGDIOBJ                               old_font_{nullptr};
    std::uint8_t*                         dib_bits_{nullptr};
    std::atomic<std::uint8_t*>            cpu_rgba_{nullptr};
    bool                                  has_tofu_bmp_{false};
    bool                                  has_tofu_smp_{false};
    bool                                  has_tofu_extb_{false};
    std::uint8_t                          tofu_bmp_alpha_[kCellSize][kCellSize]{};
    std::uint8_t                          tofu_smp_alpha_[kCellSize][kCellSize]{};
    std::uint8_t                          tofu_extb_alpha_[kCellSize][kCellSize]{};

    std::atomic<std::uint32_t>            cached_count_{0u};
    std::atomic<std::uint32_t>            prewarmed_count_{0u};
    std::atomic<std::uint32_t>            active_row_mask_{0u};
    std::atomic<std::uint32_t>            hash_keys_[kHashTableSize]{};
    std::uint16_t                         hash_vals_[kHashTableSize]{};
    FallbackGlyphEntry                    entries_[kMaxGlyphs]{};
    std::uint8_t                          cell_bx0_[kMaxGlyphs]{};
    std::uint8_t                          cell_by0_[kMaxGlyphs]{};
    std::uint8_t                          run_box_w_[kMaxGlyphs]{};
    std::uint8_t                          run_box_h_[kMaxGlyphs]{};
    mutable std::uint16_t                 run_counts_[kMaxGlyphs]{};
    mutable std::atomic<std::uint8_t>     run_built_[kMaxGlyphs]{};
    mutable std::atomic<FallbackGlyphMicroRun*> micro_runs_heap_{nullptr};
};

} // namespace

namespace detail {

void BridgeReleaseFallbackGlyphGdiContext() noexcept {
    FallbackGlyphCpuCache::Instance().ReleaseGdiContext();
}

const FallbackGlyphEntry* BridgeEnsureFallbackGlyph(std::uint32_t codepoint) noexcept {
    return FallbackGlyphCpuCache::Instance().EnsureGlyph(codepoint);
}

ImTextureID BridgeGetFallbackGlyphAtlasTexture(std::uint16_t cell_index) noexcept {
    const D3D12TexManager* owner = g_active_gpu_owner.load(std::memory_order_acquire);
    if (!owner) {
        owner = &D3D12TexManager::Instance();
    }
    const ImTextureID tex = owner->GetFallbackGlyphAtlasTextureAtomic();
    if (tex == ImTextureID{0}) {
        return ImTextureID{0};
    }
    const std::uint32_t uploaded_count = owner->GetFallbackUploadedGlyphCountAtomic();
    // 严格仅放行已上传到 GPU 的格索引：新光栅化尚未 Flush 的格自动回退 CPU 微矩形游程，绝不采样空白 GPU 纹素！
    if (uploaded_count == 0u || static_cast<std::uint32_t>(cell_index) >= uploaded_count) {
        return ImTextureID{0};
    }
    return tex;
}

const FallbackGlyphMicroRun* BridgeGetFallbackGlyphMicroRuns(
    std::uint16_t cell_index,
    std::uint16_t& out_count,
    std::uint8_t& out_box_w,
    std::uint8_t& out_box_h) noexcept {
    return FallbackGlyphCpuCache::Instance().GetMicroRuns(cell_index, out_count, out_box_w, out_box_h);
}

} // namespace detail

const FallbackGlyphEntry* D3D12TexManager::EnsureFallbackGlyph(std::uint32_t codepoint) noexcept {
    return FallbackGlyphCpuCache::Instance().EnsureGlyph(codepoint);
}

std::size_t D3D12TexManager::PrewarmStaticFallbackGlyphs() noexcept {
    return FallbackGlyphCpuCache::Instance().PrewarmStaticTable();
}

std::size_t D3D12TexManager::PrewarmFallbackGlyphsUtf8(
    const char* text_begin,
    const char* text_end,
    const ImFont* host_font) noexcept {
    if (!text_begin || *text_begin == '\0' || (text_end && text_begin >= text_end)) {
        return 0u;
    }
    if (!text_end) {
        text_end = text_begin + std::strlen(text_begin);
    }
    std::size_t count = 0u;
    const char* p     = text_begin;
    while (p < text_end && *p != '\0') {
        const std::uint32_t cp = DecodeNextUtf8Cp(p, text_end);
        if (cp == 0u) {
            break;
        }
        if (cp <= 0x20u || cp == 0xFFFDu) {
            continue;
        }
        if (host_font != nullptr && host_font->IsLoaded() && HasHostGlyph(host_font, cp)) {
            continue;
        }
        if (EnsureFallbackGlyph(cp) != nullptr) {
            ++count;
        }
    }
    return count;
}

bool D3D12TexManager::QueryFallbackGlyphCpuEntry(
    std::uint32_t codepoint,
    FallbackGlyphEntry& out_entry) noexcept {
    const FallbackGlyphEntry* e = EnsureFallbackGlyph(codepoint);
    if (!e || !e->valid) {
        out_entry = FallbackGlyphEntry{};
        return false;
    }
    out_entry = *e;
    const std::uint32_t uploaded_cnt  = fallback_uploaded_glyph_count_.load(std::memory_order_acquire);
    const std::uint32_t uploaded_mask = fallback_uploaded_row_mask_.load(std::memory_order_acquire);
    const std::uint32_t row = (static_cast<std::uint32_t>(e->cell_index) / kFallbackGridCols) & 31u;
    out_entry.gpu_uploaded  = (GetFallbackGlyphAtlasTextureAtomic() != ImTextureID{0}) &&
                              (static_cast<std::uint32_t>(e->cell_index) < uploaded_cnt) &&
                              ((uploaded_mask & (1u << row)) != 0u);
    return true;
}

bool D3D12TexManager::QueryFallbackGlyphCpuEntry(
    std::uint32_t codepoint,
    FallbackGlyphEntry& out_entry) const noexcept {
    const FallbackGlyphEntry* e = FallbackGlyphCpuCache::Instance().FindExisting(codepoint);
    if (!e || !e->valid) {
        out_entry = FallbackGlyphEntry{};
        return false;
    }
    out_entry = *e;
    const std::uint32_t uploaded_cnt  = fallback_uploaded_glyph_count_.load(std::memory_order_acquire);
    const std::uint32_t uploaded_mask = fallback_uploaded_row_mask_.load(std::memory_order_acquire);
    const std::uint32_t row = (static_cast<std::uint32_t>(e->cell_index) / kFallbackGridCols) & 31u;
    out_entry.gpu_uploaded  = (GetFallbackGlyphAtlasTextureAtomic() != ImTextureID{0}) &&
                              (static_cast<std::uint32_t>(e->cell_index) < uploaded_cnt) &&
                              ((uploaded_mask & (1u << row)) != 0u);
    return true;
}

const std::uint8_t* D3D12TexManager::GetFallbackGlyphAtlasCpuRgba() const noexcept {
    return FallbackGlyphCpuCache::Instance().GetCpuRgba();
}

bool D3D12TexManager::SampleFallbackGlyphAtlasCpuRgba(
    std::uint32_t x,
    std::uint32_t y,
    std::uint8_t (&out_rgba)[4]) const noexcept {
    out_rgba[0] = out_rgba[1] = out_rgba[2] = out_rgba[3] = 0u;
    if (x >= kFallbackAtlasWidth || y >= kFallbackAtlasHeight) {
        return false;
    }
    const std::uint8_t* base = FallbackGlyphCpuCache::Instance().GetCpuRgbaConst();
    if (!base) {
        return false;
    }
    const std::uint8_t* px = base + (static_cast<std::size_t>(y) * kFallbackAtlasWidth + x) * 4u;
    out_rgba[0] = px[0];
    out_rgba[1] = px[1];
    out_rgba[2] = px[2];
    out_rgba[3] = px[3];
    return true;
}

std::uint8_t D3D12TexManager::SampleFallbackGlyphCpuAlpha(
    std::uint32_t codepoint,
    float norm_u,
    float norm_v) noexcept {
    const FallbackGlyphEntry* e = EnsureFallbackGlyph(codepoint);
    if (!e || !e->valid) {
        return 0u;
    }
    const float u  = e->u0 + Clamp01(norm_u) * (e->u1 - e->u0);
    const float v  = e->v0 + Clamp01(norm_v) * (e->v1 - e->v0);
    const auto  px = static_cast<std::uint32_t>(std::clamp(u * static_cast<float>(kFallbackAtlasWidth), 0.0f, static_cast<float>(kFallbackAtlasWidth - 1u)));
    const auto  py = static_cast<std::uint32_t>(std::clamp(v * static_cast<float>(kFallbackAtlasHeight), 0.0f, static_cast<float>(kFallbackAtlasHeight - 1u)));
    std::uint8_t rgba[4]{};
    return SampleFallbackGlyphAtlasCpuRgba(px, py, rgba) ? rgba[3] : 0u;
}

FallbackGlyphDiagnostics D3D12TexManager::GetFallbackGlyphDiagnostics() const noexcept {
    FallbackGlyphDiagnostics diag{};
    const auto& cache     = FallbackGlyphCpuCache::Instance();
    diag.cached_glyphs    = cache.GetCachedCount();
    diag.prewarmed_glyphs = cache.GetPrewarmedCount();
    const std::uint64_t tex_val   = fallback_atlas_tex_atomic_.load(std::memory_order_acquire);
    const std::uint32_t up_glyphs = fallback_uploaded_glyph_count_.load(std::memory_order_acquire);
    diag.srv_allocated            = fallback_srv_allocated_.load(std::memory_order_acquire);
    diag.atlas_ready              = (tex_val != 0u) && (up_glyphs > 0u);
    diag.last_upload_ok           = fallback_last_upload_ok_.load(std::memory_order_acquire);
    return diag;
}

bool D3D12TexManager::NeedsFallbackGlyphFlush() const noexcept {
    const auto& cache = FallbackGlyphCpuCache::Instance();
    if (cache.GetPrewarmedCount() == 0u) {
        return true;
    }
    if (!using_external_uploader_.load(std::memory_order_acquire) &&
        !native_d3d12_ready_.load(std::memory_order_acquire)) {
        return false;
    }
    if (gpu_hang_detected_.load(std::memory_order_acquire) ||
        in_flight_active_atomic_.load(std::memory_order_acquire)) {
        return false;
    }
    const std::uint32_t total_glyphs    = cache.GetCachedCount();
    const std::uint32_t active_row_mask = cache.GetActiveRowMask();
    if (total_glyphs == 0u) {
        return false;
    }
    const std::uint64_t tex_val = fallback_atlas_tex_atomic_.load(std::memory_order_acquire);
    if (tex_val == 0u) {
        return true;
    }
    const std::uint32_t uploaded_cnt  = fallback_uploaded_glyph_count_.load(std::memory_order_acquire);
    const std::uint32_t uploaded_mask = fallback_uploaded_row_mask_.load(std::memory_order_acquire);
    return (uploaded_cnt != total_glyphs) || ((uploaded_mask & active_row_mask) != active_row_mask);
}

bool D3D12TexManager::FlushFallbackGlyphAtlas(ImDrawList* draw_list) noexcept {
    auto& cache = FallbackGlyphCpuCache::Instance();
    if (cache.GetPrewarmedCount() == 0u) {
        (void)cache.PrewarmStaticTable();
    }
    const std::uint8_t* cpu_rgba = cache.GetCpuRgba();
    if (cpu_rgba == nullptr) {
        fallback_last_upload_ok_.store(false, std::memory_order_release);
        return false;
    }

    const auto s_fb = static_cast<std::size_t>(HudSpriteId::FallbackGlyphAtlas1024);

    // 原生 D3D12 路径：先非阻塞推进既有退役与在途批次，避免上一帧已完成的异步缺字上传被误判为脏行重复上传！
    if (!using_external_uploader_.load(std::memory_order_acquire)) {
        (void)TryRetirePendingLedger(false);
        (void)PollInFlightUpload(false);
    }

    const std::uint32_t total_glyphs    = cache.GetCachedCount();
    const std::uint32_t active_row_mask = cache.GetActiveRowMask();
    const std::uint32_t prev_up_cnt     = fallback_uploaded_glyph_count_.load(std::memory_order_acquire);
    const std::uint32_t prev_up_mask    = fallback_uploaded_row_mask_.load(std::memory_order_acquire);

    if (gpu_textures_[s_fb] != ImTextureID{0} &&
        prev_up_cnt == total_glyphs &&
        (prev_up_mask & active_row_mask) == active_row_mask) {
        fallback_last_upload_ok_.store(true, std::memory_order_release);
        return true;
    }

    // 路径 A: 外部注入纹理上传器（离线单元测试或自定义渲染器）
    if (using_external_uploader_.load(std::memory_order_acquire) && create_tex_fn_ != nullptr) {
        if (gpu_textures_[s_fb] != ImTextureID{0}) {
            if (destroy_tex_fn_ != nullptr) {
                destroy_tex_fn_(gpu_textures_[s_fb], uploader_user_ctx_);
            }
            gpu_textures_[s_fb]        = ImTextureID{0};
            gpu_mip_textures_[s_fb][0] = ImTextureID{0};
            fallback_atlas_tex_atomic_.store(0u, std::memory_order_release);
            fallback_srv_allocated_.store(false, std::memory_order_release);
            if (allocated_srv_count_ > 0u) {
                --allocated_srv_count_;
            }
        }
        const ImTextureID tex = create_tex_fn_(cpu_rgba, kFallbackAtlasWidth, kFallbackAtlasHeight, uploader_user_ctx_);
        if (tex == ImTextureID{0}) {
            fallback_last_upload_ok_.store(false, std::memory_order_release);
            return false;
        }
        gpu_textures_[s_fb]        = tex;
        gpu_mip_textures_[s_fb][0] = tex;
        ++allocated_srv_count_;
        fallback_uploaded_row_mask_.store(active_row_mask, std::memory_order_release);
        fallback_uploaded_glyph_count_.store(total_glyphs, std::memory_order_release);
        fallback_srv_allocated_.store(true, std::memory_order_release);
        fallback_atlas_tex_atomic_.store(static_cast<std::uint64_t>(tex), std::memory_order_release);
        fallback_last_upload_ok_.store(true, std::memory_order_release);
        g_active_gpu_owner.store(this, std::memory_order_release);
        ++tex_epoch_;
        return true;
    }

    // 路径 B: 原生 D3D12 (首次分配 1 个 SRV 槽位创建 1024x1024 纹理，后续脏格行走 CopyTextureRegion 非阻塞增量刷新)
    (void)draw_list;
    if (gpu_hang_detected_.load(std::memory_order_acquire) || in_flight_.active) {
        fallback_last_upload_ok_.store(false, std::memory_order_release);
        return false;
    }

    HostD3D12ContextSnapshot ctx{};
    HostAllocSrvDescriptorFn alloc_fn = nullptr;
    HostFreeSrvDescriptorFn  free_fn  = nullptr;
    if (!RefreshNativeD3D12Context(ctx, alloc_fn, free_fn)) {
        fallback_last_upload_ok_.store(false, std::memory_order_release);
        return false;
    }
    if (bound_heap_start_cpu_ == 0u || bound_heap_start_gpu_ == 0u) {
        fallback_last_upload_ok_.store(false, std::memory_order_release);
        return false;
    }

    void* const raw_dev    = ctx.device;
    void* const raw_q      = ctx.command_queue;
    void* const raw_heap   = ctx.srv_heap;
    void* const srv_cb_ctx = ctx.srv_user_ctx;
    auto* device = static_cast<ID3D12Device*>(raw_dev);
    auto* queue  = static_cast<ID3D12CommandQueue*>(raw_q);
    if (!device || !queue || IsDeviceRemoved(device)) {
        fallback_last_upload_ok_.store(false, std::memory_order_release);
        return false;
    }

    const SrvHeapBindingIdentity cur_heap_id = CaptureCurrentHeapIdentity(raw_dev, raw_heap);

    NativeGpuTextureSlot& ns = native_slots_[s_fb];
    const bool has_existing_res =
        (ns.d3d12_resource != nullptr) || (ns.srv_cpu_ptr[0] != 0u) || (ns.srv_gpu_ptr[0] != 0u);
    const bool existing_srv_valid =
        ns.heap_identity.MatchesLiveHeap(cur_heap_id) &&
        ((ns.srv_cpu_ptr[0] == 0u && ns.srv_gpu_ptr[0] == 0u) ||
         ns.heap_identity.IsDescriptorInValidRange(ns.srv_cpu_ptr[0], ns.srv_gpu_ptr[0]));
    if (has_existing_res && !existing_srv_valid) {
        // 检测到旧堆未退役的缺字图集资源：走统一排空/8槽停泊流安全退役，绝不泄漏或覆写旧 COM 指针！
        InvalidatePublicSrvHandles();
        ReleaseAllGpuTextures();
        if (gpu_hang_detected_ || in_flight_.active ||
            ns.d3d12_resource != nullptr || ns.srv_cpu_ptr[0] != 0u) {
            (void)ParkUnretiredIntoPendingLedger(false);
        }
        fallback_last_upload_ok_.store(false, std::memory_order_release);
        return false;
    }
    const bool need_create_tex =
        (ns.d3d12_resource == nullptr) ||
        (ns.srv_cpu_ptr[0] == 0u) ||
        (ns.srv_gpu_ptr[0] == 0u);

    // 计算需上传的脏格行范围 [min_row .. max_row]
    std::uint32_t min_row = 0u;
    std::uint32_t max_row = 0u;
    if (need_create_tex) {
        min_row = 0u;
        max_row = kFallbackGridRows - 1u;
    } else {
        const std::uint32_t dirty_mask = active_row_mask & ~prev_up_mask;
        const std::uint32_t first_row  = (prev_up_cnt < total_glyphs)
                                             ? (prev_up_cnt / kFallbackGridCols)
                                             : ((total_glyphs > 0u) ? ((total_glyphs - 1u) / kFallbackGridCols) : 0u);
        const std::uint32_t last_row   = (total_glyphs > 0u) ? ((total_glyphs - 1u) / kFallbackGridCols) : 0u;
        min_row = std::min(first_row, last_row);
        max_row = std::max(first_row, last_row);
        for (std::uint32_t r = 0u; r < kFallbackGridRows; ++r) {
            if ((dirty_mask & (1u << r)) != 0u) {
                min_row = std::min(min_row, r);
                max_row = std::max(max_row, r);
            }
        }
    }

    const std::uint32_t copy_y0     = min_row * kFallbackCellSize;
    const std::uint32_t copy_h      = (max_row - min_row + 1u) * kFallbackCellSize;
    const std::uint32_t row_pitch   = kFallbackAtlasWidth * 4u; // 4096B (天然满足 256B 对齐)
    const UINT64        upload_size = static_cast<UINT64>(row_pitch) * static_cast<UINT64>(copy_h);

    D3D12_CPU_DESCRIPTOR_HANDLE cpu_h{0u};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_h{0u};
    ScopedComPtr<ID3D12Resource> new_tex_res{};

    if (need_create_tex) {
        if (!CanAllocateHostSrvSlot()) {
            fallback_last_upload_ok_.store(false, std::memory_order_release);
            return false;
        }
        if (!InvokeHostAllocSrv(alloc_fn, srv_cb_ctx, &cpu_h, &gpu_h) ||
            cpu_h.ptr == 0u || gpu_h.ptr == 0u) {
            fallback_last_upload_stage_or_fail:
            fallback_last_upload_ok_.store(false, std::memory_order_release);
            return false;
        }
        // 0 号字体槽位硬件守卫：绝不覆写宿主 0 号字体槽，亦绝不向 FreeSrv 误放 0 号槽
        if (IsProtectedFontSlot0(static_cast<std::uint64_t>(cpu_h.ptr), gpu_h.ptr)) {
            last_upload_fail_stage_ = "slot0_guard";
            fallback_last_upload_ok_.store(false, std::memory_order_release);
            LogD3D12DiagnosticWarn(
                "[Icefeather][D3D12TexManager][WARN] FlushFallbackGlyphAtlas 触发 0 号字体槽位守卫，已拒绝写入 SRV 且保护宿主字体槽！\n");
            return false;
        }
        // 写入前严格核验 SRV 描述符界内、步长对齐与 CPU/GPU 槽位号一致，杜绝越界写或野句柄误放
        if (!cur_heap_id.IsDescriptorInValidRange(static_cast<std::uint64_t>(cpu_h.ptr), gpu_h.ptr)) {
            last_upload_fail_stage_ = "srv_range_guard";
            fallback_last_upload_ok_.store(false, std::memory_order_release);
            LogD3D12DiagnosticWarn(
                "[Icefeather][D3D12TexManager][WARN] FlushFallbackGlyphAtlas 拦截越界/未对齐/槽位不匹配 SRV 句柄，已拒绝写入且禁止误放！\n");
            return false;
        }

        D3D12_HEAP_PROPERTIES default_heap{};
        default_heap.Type             = D3D12_HEAP_TYPE_DEFAULT;
        default_heap.CreationNodeMask = 1u;
        default_heap.VisibleNodeMask  = 1u;

        D3D12_RESOURCE_DESC tex_desc{};
        tex_desc.Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        tex_desc.Width              = kFallbackAtlasWidth;
        tex_desc.Height             = kFallbackAtlasHeight;
        tex_desc.DepthOrArraySize   = 1u;
        tex_desc.MipLevels          = 1u;
        tex_desc.Format             = DXGI_FORMAT_R8G8B8A8_UNORM;
        tex_desc.SampleDesc.Count   = 1u;
        tex_desc.Layout             = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        tex_desc.Flags              = D3D12_RESOURCE_FLAG_NONE;

        if (FAILED(device->CreateCommittedResource(
                &default_heap,
                D3D12_HEAP_FLAG_NONE,
                &tex_desc,
                D3D12_RESOURCE_STATE_COPY_DEST,
                nullptr,
                kIidD3D12Resource,
                new_tex_res.PutVoid())) ||
            !new_tex_res) {
            if (cur_heap_id.IsDescriptorInValidRange(cpu_h.ptr, gpu_h.ptr)) {
                (void)InvokeHostFreeSrv(free_fn, srv_cb_ctx, cpu_h.ptr, gpu_h.ptr);
            }
            goto fallback_last_upload_stage_or_fail;
        }
    }

    D3D12_HEAP_PROPERTIES upload_heap{};
    upload_heap.Type             = D3D12_HEAP_TYPE_UPLOAD;
    upload_heap.CreationNodeMask = 1u;
    upload_heap.VisibleNodeMask  = 1u;

    D3D12_RESOURCE_DESC buf_desc{};
    buf_desc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    buf_desc.Width            = upload_size;
    buf_desc.Height           = 1u;
    buf_desc.DepthOrArraySize = 1u;
    buf_desc.MipLevels        = 1u;
    buf_desc.Format           = DXGI_FORMAT_UNKNOWN;
    buf_desc.SampleDesc.Count = 1u;
    buf_desc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    ScopedComPtr<ID3D12Resource> upload_buf{};
    ScopedComPtr<ID3D12CommandAllocator> cmd_alloc{};
    ScopedComPtr<ID3D12GraphicsCommandList> cmd_list{};
    ScopedComPtr<ID3D12Fence> fence{};

    if (FAILED(device->CreateCommittedResource(
            &upload_heap,
            D3D12_HEAP_FLAG_NONE,
            &buf_desc,
            D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr,
            kIidD3D12Resource,
            upload_buf.PutVoid())) ||
        !upload_buf ||
        FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, kIidD3D12CommandAllocator, cmd_alloc.PutVoid())) ||
        !cmd_alloc ||
        FAILED(device->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, cmd_alloc.Get(), nullptr, kIidD3D12GraphicsCommandList, cmd_list.PutVoid())) ||
        !cmd_list ||
        FAILED(device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, kIidD3D12Fence, fence.PutVoid())) ||
        !fence) {
        if (need_create_tex && cur_heap_id.IsDescriptorInValidRange(cpu_h.ptr, gpu_h.ptr)) {
            (void)InvokeHostFreeSrv(free_fn, srv_cb_ctx, cpu_h.ptr, gpu_h.ptr);
        }
        fallback_last_upload_ok_.store(false, std::memory_order_release);
        return false;
    }

    void* mapped = nullptr;
    const D3D12_RANGE empty_read{0u, 0u};
    if (FAILED(upload_buf->Map(0u, &empty_read, &mapped)) || !mapped) {
        if (need_create_tex && cur_heap_id.IsDescriptorInValidRange(cpu_h.ptr, gpu_h.ptr)) {
            (void)InvokeHostFreeSrv(free_fn, srv_cb_ctx, cpu_h.ptr, gpu_h.ptr);
        }
        fallback_last_upload_ok_.store(false, std::memory_order_release);
        return false;
    }
    std::memcpy(
        mapped,
        cpu_rgba + static_cast<std::size_t>(copy_y0) * row_pitch,
        static_cast<std::size_t>(upload_size));
    const D3D12_RANGE written_range{0u, static_cast<SIZE_T>(upload_size)};
    upload_buf->Unmap(0u, &written_range);

    ID3D12Resource* target_tex = need_create_tex ? new_tex_res.Get() : static_cast<ID3D12Resource*>(ns.d3d12_resource);
    if (!need_create_tex) {
        D3D12_RESOURCE_BARRIER to_copy{};
        to_copy.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        to_copy.Transition.pResource   = target_tex;
        to_copy.Transition.Subresource = 0u;
        to_copy.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        to_copy.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
        cmd_list->ResourceBarrier(1u, &to_copy);
    }

    D3D12_TEXTURE_COPY_LOCATION src_loc{};
    src_loc.pResource                          = upload_buf.Get();
    src_loc.Type                               = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src_loc.PlacedFootprint.Offset             = 0u;
    src_loc.PlacedFootprint.Footprint.Format   = DXGI_FORMAT_R8G8B8A8_UNORM;
    src_loc.PlacedFootprint.Footprint.Width    = kFallbackAtlasWidth;
    src_loc.PlacedFootprint.Footprint.Height   = copy_h;
    src_loc.PlacedFootprint.Footprint.Depth    = 1u;
    src_loc.PlacedFootprint.Footprint.RowPitch = row_pitch;

    D3D12_TEXTURE_COPY_LOCATION dst_loc{};
    dst_loc.pResource        = target_tex;
    dst_loc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst_loc.SubresourceIndex = 0u;

    const D3D12_BOX src_box{0u, 0u, 0u, kFallbackAtlasWidth, copy_h, 1u};
    cmd_list->CopyTextureRegion(&dst_loc, 0u, copy_y0, 0u, &src_loc, &src_box);

    D3D12_RESOURCE_BARRIER to_srv{};
    to_srv.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    to_srv.Transition.pResource   = target_tex;
    to_srv.Transition.Subresource = 0u;
    to_srv.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    to_srv.Transition.StateAfter  = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    cmd_list->ResourceBarrier(1u, &to_srv);

    if (FAILED(cmd_list->Close())) {
        if (need_create_tex && cur_heap_id.IsDescriptorInValidRange(cpu_h.ptr, gpu_h.ptr)) {
            (void)InvokeHostFreeSrv(free_fn, srv_cb_ctx, cpu_h.ptr, gpu_h.ptr);
        }
        fallback_last_upload_ok_.store(false, std::memory_order_release);
        return false;
    }

    if (need_create_tex) {
        CreateShaderResourceViewForMip(device, target_tex, 1u, 0u, cpu_h);
    }

    ID3D12CommandList* submit_lists[1] = {cmd_list.Get()};
    queue->ExecuteCommandLists(1u, submit_lists);

    constexpr UINT64 kTargetFence = 1u;
    const bool signaled = SUCCEEDED(queue->Signal(fence.Get(), kTargetFence));
    // 严格 0ms 非阻塞查询：仅查询 fence->GetCompletedValue() >= kTargetFence；
    // 彻底消灭 2x 1200ms Present 线程同步阻塞（绝不调 WaitForSingleObject / WaitForCommandQueueIdle）！
    // 若 GPU/Mock 当即返回 Completed 则当帧发布；否则直接托管进 in_flight_，由下帧 PollInFlightUpload(false) 无阻塞发布！
    const FenceWaitStatus fst = signaled
        ? QueryOrWaitForFenceStatus(fence.Get(), kTargetFence, 0u, device)
        : (IsDeviceRemoved(device) ? FenceWaitStatus::DeviceRemoved : FenceWaitStatus::Pending);

    if (fst == FenceWaitStatus::DeviceRemoved) {
        InvalidatePublicSrvHandles();
        fallback_last_upload_ok_.store(false, std::memory_order_release);
        return false;
    }

    if (fst != FenceWaitStatus::Completed) {
        // 0ms 非阻塞移交 in_flight_ 托管保活并显式绑定本批真实提交的 device/queue/srv_heap 身份，
        // 严禁在 GPU 仍在读时提前 Release upload_buf / cmd_alloc，亦绝不跨队列错认退休！
        in_flight_.device_ptr                  = reinterpret_cast<std::uintptr_t>(raw_dev);
        in_flight_.queue_ptr                   = reinterpret_cast<std::uintptr_t>(raw_q);
        in_flight_.srv_heap_ptr                = reinterpret_cast<std::uintptr_t>(raw_heap);
        in_flight_.upload_buffers[0]           = upload_buf.Detach();
        in_flight_.upload_buffer_count         = 1u;
        in_flight_.cmd_allocator               = cmd_alloc.Detach();
        in_flight_.cmd_list                    = cmd_list.Detach();
        in_flight_.fence                       = signaled ? fence.Detach() : nullptr;
        in_flight_.fence_target_value          = kTargetFence;
        in_flight_.fallback_frames_waited      = 0u;
        in_flight_.staged_fallback_glyph_count = total_glyphs;
        in_flight_.staged_fallback_row_mask    = active_row_mask;
        in_flight_.staged_dynamic_slot_mask    = 0u;
        in_flight_.has_staged_fallback         = true;
        if (need_create_tex) {
            ns.d3d12_resource                = new_tex_res.Detach();
            ns.mip_count                     = 1u;
            ns.srv_cpu_ptr[0]                = cpu_h.ptr;
            ns.srv_gpu_ptr[0]                = gpu_h.ptr;
            ns.heap_identity                 = cur_heap_id;
            ++allocated_srv_count_;
            fallback_srv_allocated_.store(true, std::memory_order_release);
            if (bound_device_ptr_ == 0u) {
                bound_srv_user_ctx_ = srv_cb_ctx;
                bound_alloc_srv_fn_ = alloc_fn;
                bound_free_srv_fn_  = free_fn;
                bound_device_ptr_   = reinterpret_cast<std::uintptr_t>(raw_dev);
                bound_queue_ptr_    = reinterpret_cast<std::uintptr_t>(raw_q);
                bound_srv_heap_ptr_ = reinterpret_cast<std::uintptr_t>(raw_heap);
            }
            in_flight_.staged_slots[0]       = s_fb;
            in_flight_.staged_gpu_ptrs[0][0] = gpu_h.ptr;
            in_flight_.staged_gpu_ptrs[0][1] = 0u;
            in_flight_.staged_gpu_ptrs[0][2] = 0u;
            in_flight_.staged_count          = 1u;
        } else if (gpu_textures_[s_fb] == ImTextureID{0} && ns.srv_gpu_ptr[0] != 0u) {
            // 瞬态失联 (transient_unready -> InvalidatePublicSrvHandles) 恢复后，复用已校验同堆 native_slots_[s_fb] 必须重新入队发布
            in_flight_.staged_slots[0]       = s_fb;
            in_flight_.staged_gpu_ptrs[0][0] = ns.srv_gpu_ptr[0];
            in_flight_.staged_gpu_ptrs[0][1] = 0u;
            in_flight_.staged_gpu_ptrs[0][2] = 0u;
            in_flight_.staged_count          = 1u;
        } else {
            in_flight_.staged_count          = 0u;
        }
        MarkInFlightActive();
        fallback_last_upload_ok_.store(false, std::memory_order_release);
        return false;
    }

    if (need_create_tex) {
        ns.d3d12_resource          = new_tex_res.Detach();
        ns.mip_count               = 1u;
        ns.srv_cpu_ptr[0]          = cpu_h.ptr;
        ns.srv_gpu_ptr[0]          = gpu_h.ptr;
        ns.heap_identity           = cur_heap_id;
        ++allocated_srv_count_;
        gpu_textures_[s_fb]        = GpuPtrToImTexId(gpu_h.ptr);
        gpu_mip_textures_[s_fb][0] = gpu_textures_[s_fb];
        bound_srv_user_ctx_        = srv_cb_ctx;
        bound_alloc_srv_fn_        = alloc_fn;
        bound_free_srv_fn_         = free_fn;
        bound_device_ptr_          = reinterpret_cast<std::uintptr_t>(raw_dev);
        bound_queue_ptr_           = reinterpret_cast<std::uintptr_t>(raw_q);
        bound_srv_heap_ptr_        = reinterpret_cast<std::uintptr_t>(raw_heap);
    } else if (gpu_textures_[s_fb] == ImTextureID{0} && ns.srv_gpu_ptr[0] != 0u) {
        gpu_textures_[s_fb]        = GpuPtrToImTexId(ns.srv_gpu_ptr[0]);
        gpu_mip_textures_[s_fb][0] = gpu_textures_[s_fb];
    }

    fallback_uploaded_row_mask_.store(active_row_mask, std::memory_order_release);
    fallback_uploaded_glyph_count_.store(total_glyphs, std::memory_order_release);
    fallback_srv_allocated_.store(true, std::memory_order_release);
    fallback_atlas_tex_atomic_.store(
        static_cast<std::uint64_t>(gpu_textures_[s_fb]), std::memory_order_release);
    fallback_last_upload_ok_.store(true, std::memory_order_release);
    g_active_gpu_owner.store(this, std::memory_order_release);
    ++tex_epoch_;
    return true;
}

// ============================================================================
// 9. Zone B 40 槽 (1024x1024, y ∈ [624, 1024), 8px 对齐，0 新增 SRV) 动态原生图标热载缓存 + D3D12 增量上传
//    - 单源真相表严格对齐 native_icon_atlas_table.hpp::GetNativeIconZoneBCellBox(0..39):
//      * Zone B1 (槽 0..15):  宽槽 16 个 (160x80, 内框 144x64 + 8px 纯白护边), y ∈ [624, 864)
//      * Zone B2 (槽 16..39): 方槽 24 个 ( 80x80, 内框  64x64 + 8px 纯白护边), y ∈ [784, 1024)
//    - 零 <thread>/<mutex> (纯 Win32 CreateThread + CRITICAL_SECTION)，零新增 SRV (严格保 5/6)
// ============================================================================
namespace {

inline constexpr std::uint64_t kGenericBackpackPlaceholderHash = 0x16B157CC1F15AF35ULL;
inline constexpr std::uint64_t kC4ThrowableEntityHash          = 0x9B75217D8312DD67ULL;

#if IF_TEXMGR_HAS_NATIVE_ATLAS_TABLE || IF_TEXMGR_HAS_LOSSLESS_RC
inline constexpr std::uint32_t kZoneBWideCount   = textures::kNativeIconZoneBWideCount;
inline constexpr std::uint32_t kZoneBSquareCount = textures::kNativeIconZoneBSquareCount;
inline constexpr std::uint32_t kZoneBTotalSlots  = textures::kNativeIconZoneBTotalSlots;
#else
inline constexpr std::uint32_t kZoneBWideCount   = 16u;
inline constexpr std::uint32_t kZoneBSquareCount = 24u;
inline constexpr std::uint32_t kZoneBTotalSlots  = 40u;
#endif
inline constexpr std::uint32_t kZoneBHashCap     = 128u;
inline constexpr std::uint32_t kZoneBHashMask    = kZoneBHashCap - 1u;
inline constexpr std::uint32_t kZoneBGuardPad    = 8u;
inline constexpr std::uint32_t kZoneBMaxMips     = 4u;

inline constexpr std::uint64_t AlignUpU64(std::uint64_t value, std::uint64_t alignment) noexcept {
    return (value + (alignment - 1u)) & ~(alignment - 1u);
}

inline constexpr textures::AtlasPixelBox GetZoneBCellBox(std::uint32_t slot_idx) noexcept {
#if IF_TEXMGR_HAS_NATIVE_ATLAS_TABLE || IF_TEXMGR_HAS_LOSSLESS_RC
    return textures::GetNativeIconZoneBCellBox(slot_idx);
#else
    if (slot_idx < 6u) {
        return textures::AtlasPixelBox{static_cast<std::uint16_t>(slot_idx * 160u), 624u, 160u, 80u};
    }
    if (slot_idx < 12u) {
        return textures::AtlasPixelBox{static_cast<std::uint16_t>((slot_idx - 6u) * 160u), 704u, 160u, 80u};
    }
    if (slot_idx < 16u) {
        return textures::AtlasPixelBox{static_cast<std::uint16_t>((slot_idx - 12u) * 160u), 784u, 160u, 80u};
    }
    if (slot_idx < 20u) {
        return textures::AtlasPixelBox{static_cast<std::uint16_t>(640u + (slot_idx - 16u) * 80u), 784u, 80u, 80u};
    }
    if (slot_idx < 32u) {
        return textures::AtlasPixelBox{static_cast<std::uint16_t>((slot_idx - 20u) * 80u), 864u, 80u, 80u};
    }
    if (slot_idx < 40u) {
        return textures::AtlasPixelBox{static_cast<std::uint16_t>((slot_idx - 32u) * 80u), 944u, 80u, 80u};
    }
    return textures::AtlasPixelBox{0u, 0u, 0u, 0u};
#endif
}

consteval bool ValidateZoneBLayoutGeometry() noexcept {
#if IF_TEXMGR_HAS_NATIVE_ATLAS_TABLE || IF_TEXMGR_HAS_LOSSLESS_RC
    constexpr std::uint32_t kAtlasDim = textures::kNativeIconAtlasDim;
    constexpr std::uint32_t kZbX0     = textures::kNativeIconZoneB.x;
    constexpr std::uint32_t kZbY0     = textures::kNativeIconZoneB.y;
    constexpr std::uint32_t kZbX1     = kZbX0 + textures::kNativeIconZoneB.w;
    constexpr std::uint32_t kZbY1     = kZbY0 + textures::kNativeIconZoneB.h;
#else
    constexpr std::uint32_t kAtlasDim = 1024u;
    constexpr std::uint32_t kZbX0     = 0u;
    constexpr std::uint32_t kZbY0     = 624u;
    constexpr std::uint32_t kZbX1     = 960u;
    constexpr std::uint32_t kZbY1     = 1024u;
#endif
    if (kAtlasDim != 1024u || kZoneBTotalSlots != 40u) {
        return false;
    }
    for (std::uint32_t i = 0u; i < kZoneBTotalSlots; ++i) {
        const textures::AtlasPixelBox a = GetZoneBCellBox(i);
        if (a.w == 0u || a.h == 0u) {
            return false;
        }
        // 严格 8px 对齐，保证 Mip0..3 (除以 1/2/4/8) 全部整除无余数
        if ((a.x & 7u) != 0u || (a.y & 7u) != 0u || (a.w & 7u) != 0u || (a.h & 7u) != 0u) {
            return false;
        }
        if (a.x < kZbX0 || a.y < kZbY0 ||
            (static_cast<std::uint32_t>(a.x) + a.w) > kZbX1 ||
            (static_cast<std::uint32_t>(a.y) + a.h) > kZbY1 ||
            (static_cast<std::uint32_t>(a.x) + a.w) > kAtlasDim ||
            (static_cast<std::uint32_t>(a.y) + a.h) > kAtlasDim) {
            return false;
        }
        for (std::uint32_t m = 0u; m < kZoneBMaxMips; ++m) {
            const std::uint32_t mip_dim = kAtlasDim >> m;
            if (((static_cast<std::uint32_t>(a.x) >> m) + (static_cast<std::uint32_t>(a.w) >> m)) > mip_dim ||
                ((static_cast<std::uint32_t>(a.y) >> m) + (static_cast<std::uint32_t>(a.h) >> m)) > mip_dim) {
                return false;
            }
        }
        for (std::uint32_t j = i + 1u; j < kZoneBTotalSlots; ++j) {
            const textures::AtlasPixelBox b = GetZoneBCellBox(j);
            const bool overlap =
                (a.x < (b.x + b.w)) && (b.x < (a.x + a.w)) &&
                (a.y < (b.y + b.h)) && (b.y < (a.y + a.h));
            if (overlap) {
                return false;
            }
        }
    }
    return true;
}
static_assert(ValidateZoneBLayoutGeometry(), "Zone B 40 slots in 1024x1024 must be 8px-aligned, in-bounds across Mip0..3 and non-overlapping");

enum class DynSlotState : std::uint8_t {
    Empty     = 0u,
    Queued    = 1u,
    CpuReady  = 2u,
    Uploading = 3u,
    Published = 4u,
    Failed    = 5u,
};

struct DynSlotMipBuildResult {
    void*                   arena{nullptr};
    std::size_t             arena_bytes{0u};
    std::uint8_t*           mip_ptrs[kZoneBMaxMips]{};
    std::uint32_t           mip_w[kZoneBMaxMips]{};
    std::uint32_t           mip_h[kZoneBMaxMips]{};
    textures::AtlasPixelBox content_box1024{};
};

void FreeDynSlotArena(void*& arena, std::size_t& arena_bytes, std::uint8_t* (&mip_ptrs)[kZoneBMaxMips]) noexcept {
    if (arena != nullptr) {
        ::VirtualFree(arena, 0u, MEM_RELEASE);
        arena = nullptr;
    }
    arena_bytes = 0u;
    for (std::uint32_t m = 0u; m < kZoneBMaxMips; ++m) {
        mip_ptrs[m] = nullptr;
    }
}

// 将输入 RGBA8 图标等比居中填入 Zone B 槽位内框（四边 8px 纯白透明护边），
// 并使用线性光 Lanczos 生成 Mip0..3，全程强制 RGB = (255, 255, 255) 杜绝 Mip 暗边。
[[nodiscard]] bool BuildZoneBMipChain(
    const std::uint8_t* src_rgba,
    std::uint32_t src_w,
    std::uint32_t src_h,
    const textures::AtlasPixelBox& cell_box,
    DynSlotMipBuildResult& out) noexcept {
    out = DynSlotMipBuildResult{};
    if (src_rgba == nullptr || src_w == 0u || src_h == 0u || src_w > 4096u || src_h > 4096u) {
        return false;
    }
    if (cell_box.w <= 2u * kZoneBGuardPad || cell_box.h <= 2u * kZoneBGuardPad) {
        return false;
    }

    const std::uint32_t inner_w = static_cast<std::uint32_t>(cell_box.w) - 2u * kZoneBGuardPad;
    const std::uint32_t inner_h = static_cast<std::uint32_t>(cell_box.h) - 2u * kZoneBGuardPad;

    const float scale = std::min(
        static_cast<float>(inner_w) / static_cast<float>(src_w),
        static_cast<float>(inner_h) / static_cast<float>(src_h));
    std::uint32_t draw_w = static_cast<std::uint32_t>(std::lround(static_cast<float>(src_w) * scale));
    std::uint32_t draw_h = static_cast<std::uint32_t>(std::lround(static_cast<float>(src_h) * scale));
    draw_w = std::clamp(draw_w, 1u, inner_w);
    draw_h = std::clamp(draw_h, 1u, inner_h);

    const std::uint32_t off_x = kZoneBGuardPad + (inner_w - draw_w) / 2u;
    const std::uint32_t off_y = kZoneBGuardPad + (inner_h - draw_h) / 2u;

    std::size_t mip_offsets[kZoneBMaxMips]{};
    std::size_t total_bytes = 0u;
    for (std::uint32_t m = 0u; m < kZoneBMaxMips; ++m) {
        out.mip_w[m]   = std::max(1u, static_cast<std::uint32_t>(cell_box.w) >> m);
        out.mip_h[m]   = std::max(1u, static_cast<std::uint32_t>(cell_box.h) >> m);
        mip_offsets[m] = total_bytes;
        total_bytes += static_cast<std::size_t>(out.mip_w[m]) * static_cast<std::size_t>(out.mip_h[m]) * 4u;
    }

    void* arena = ::VirtualAlloc(nullptr, total_bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (arena == nullptr) {
        return false;
    }

    auto* base_u8 = static_cast<std::uint8_t*>(arena);
    for (std::uint32_t m = 0u; m < kZoneBMaxMips; ++m) {
        out.mip_ptrs[m] = base_u8 + mip_offsets[m];
    }

    // Mip0 全量底色预填纯白透明 (255, 255, 255, 0) 防双线性与 Mip 采样发灰黑边
    std::uint8_t* const mip0 = out.mip_ptrs[0];
    const std::uint32_t m0_w = out.mip_w[0];
    const std::uint32_t m0_h = out.mip_h[0];
    const std::size_t   m0_pixels = static_cast<std::size_t>(m0_w) * static_cast<std::size_t>(m0_h);
    for (std::size_t i = 0u; i < m0_pixels; ++i) {
        mip0[i * 4u + 0u] = 255u;
        mip0[i * 4u + 1u] = 255u;
        mip0[i * 4u + 2u] = 255u;
        mip0[i * 4u + 3u] = 0u;
    }

    // 高质量面积平均（缩小/1:1）或双线性（放大）采样 Alpha 并仅写入 (255, 255, 255, A)
    const bool use_area_box = (src_w >= draw_w && src_h >= draw_h);
    for (std::uint32_t dy = 0u; dy < draw_h; ++dy) {
        std::uint8_t* dst_row = mip0 + (static_cast<std::size_t>(off_y + dy) * m0_w + off_x) * 4u;
        if (src_w == draw_w && src_h == draw_h) {
            const std::uint8_t* src_row = src_rgba + static_cast<std::size_t>(dy) * src_w * 4u;
            for (std::uint32_t dx = 0u; dx < draw_w; ++dx) {
                dst_row[dx * 4u + 0u] = 255u;
                dst_row[dx * 4u + 1u] = 255u;
                dst_row[dx * 4u + 2u] = 255u;
                dst_row[dx * 4u + 3u] = src_row[dx * 4u + 3u];
            }
            continue;
        }

        if (use_area_box) {
            const float sy0 = (static_cast<float>(dy) * static_cast<float>(src_h)) / static_cast<float>(draw_h);
            const float sy1 = (static_cast<float>(dy + 1u) * static_cast<float>(src_h)) / static_cast<float>(draw_h);
            const std::uint32_t iy0 = static_cast<std::uint32_t>(std::floor(sy0));
            const std::uint32_t iy1 = std::min(src_h, static_cast<std::uint32_t>(std::ceil(sy1)));

            for (std::uint32_t dx = 0u; dx < draw_w; ++dx) {
                const float sx0 = (static_cast<float>(dx) * static_cast<float>(src_w)) / static_cast<float>(draw_w);
                const float sx1 = (static_cast<float>(dx + 1u) * static_cast<float>(src_w)) / static_cast<float>(draw_w);
                const std::uint32_t ix0 = static_cast<std::uint32_t>(std::floor(sx0));
                const std::uint32_t ix1 = std::min(src_w, static_cast<std::uint32_t>(std::ceil(sx1)));

                float sum_a = 0.0f;
                float sum_w = 0.0f;
                for (std::uint32_t sy = iy0; sy < iy1; ++sy) {
                    const float wy = std::min(sy1, static_cast<float>(sy + 1u)) - std::max(sy0, static_cast<float>(sy));
                    if (wy <= 0.0f) continue;
                    const std::uint8_t* src_row = src_rgba + static_cast<std::size_t>(sy) * src_w * 4u;
                    for (std::uint32_t sx = ix0; sx < ix1; ++sx) {
                        const float wx = std::min(sx1, static_cast<float>(sx + 1u)) - std::max(sx0, static_cast<float>(sx));
                        if (wx <= 0.0f) continue;
                        const float w = wx * wy;
                        sum_a += static_cast<float>(src_row[sx * 4u + 3u]) * w;
                        sum_w += w;
                    }
                }
                const float avg_a = (sum_w > 1e-6f) ? (sum_a / sum_w) : 0.0f;
                const auto  a_u8  = static_cast<std::uint8_t>(std::clamp(std::lround(avg_a), 0l, 255l));
                dst_row[dx * 4u + 0u] = 255u;
                dst_row[dx * 4u + 1u] = 255u;
                dst_row[dx * 4u + 2u] = 255u;
                dst_row[dx * 4u + 3u] = a_u8;
            }
        } else {
            const float fy  = ((static_cast<float>(dy) + 0.5f) * static_cast<float>(src_h)) / static_cast<float>(draw_h) - 0.5f;
            const float cfy = std::clamp(fy, 0.0f, static_cast<float>(src_h - 1u));
            const auto  y0  = static_cast<std::uint32_t>(std::floor(cfy));
            const auto  y1  = std::min(src_h - 1u, y0 + 1u);
            const float ty  = cfy - static_cast<float>(y0);

            for (std::uint32_t dx = 0u; dx < draw_w; ++dx) {
                const float fx  = ((static_cast<float>(dx) + 0.5f) * static_cast<float>(src_w)) / static_cast<float>(draw_w) - 0.5f;
                const float cfx = std::clamp(fx, 0.0f, static_cast<float>(src_w - 1u));
                const auto  x0  = static_cast<std::uint32_t>(std::floor(cfx));
                const auto  x1  = std::min(src_w - 1u, x0 + 1u);
                const float tx  = cfx - static_cast<float>(x0);

                const float a00 = static_cast<float>(src_rgba[(static_cast<std::size_t>(y0) * src_w + x0) * 4u + 3u]);
                const float a10 = static_cast<float>(src_rgba[(static_cast<std::size_t>(y0) * src_w + x1) * 4u + 3u]);
                const float a01 = static_cast<float>(src_rgba[(static_cast<std::size_t>(y1) * src_w + x0) * 4u + 3u]);
                const float a11 = static_cast<float>(src_rgba[(static_cast<std::size_t>(y1) * src_w + x1) * 4u + 3u]);
                const float a0  = a00 + (a10 - a00) * tx;
                const float a1  = a01 + (a11 - a01) * tx;
                const float a   = a0 + (a1 - a0) * ty;
                const auto a_u8 = static_cast<std::uint8_t>(std::clamp(std::lround(a), 0l, 255l));
                dst_row[dx * 4u + 0u] = 255u;
                dst_row[dx * 4u + 1u] = 255u;
                dst_row[dx * 4u + 2u] = 255u;
                dst_row[dx * 4u + 3u] = a_u8;
            }
        }
    }

    // 复用 D3D12TexManager 线性光 Lanczos 2x 降采样器生成 Mip1..Mip3，并强制每像素纯白 RGB=255
    for (std::uint32_t m = 1u; m < kZoneBMaxMips; ++m) {
        if (!D3D12TexManager::DownsampleRgba2xLinearLanczos(
                out.mip_ptrs[m - 1u],
                out.mip_w[m - 1u],
                out.mip_h[m - 1u],
                out.mip_ptrs[m],
                out.mip_w[m] * 4u,
                true)) {
            FreeDynSlotArena(arena, total_bytes, out.mip_ptrs);
            return false;
        }
        const std::size_t n_px = static_cast<std::size_t>(out.mip_w[m]) * static_cast<std::size_t>(out.mip_h[m]);
        std::uint8_t* const mp = out.mip_ptrs[m];
        for (std::size_t i = 0u; i < n_px; ++i) {
            mp[i * 4u + 0u] = 255u;
            mp[i * 4u + 1u] = 255u;
            mp[i * 4u + 2u] = 255u;
        }
    }

    out.arena       = arena;
    out.arena_bytes = total_bytes;
    out.content_box1024 = textures::AtlasPixelBox{
        static_cast<std::uint16_t>(cell_box.x + off_x),
        static_cast<std::uint16_t>(cell_box.y + off_y),
        static_cast<std::uint16_t>(draw_w),
        static_cast<std::uint16_t>(draw_h),
    };
    return true;
}

// 进程/DLL 卸载期逆序析构守卫：~DynamicNativeIconCache() 第一时间置 true，
// 所有外部入口与方法先检查此原子标志，杜绝在 DLL_PROCESS_DETACH 期间触碰已析构函数静态单例引发 UB 或死等。
std::atomic<bool> g_dynamic_cache_destroyed{false};

class DynamicNativeIconCache {
public:
    static DynamicNativeIconCache& Instance() noexcept {
        static DynamicNativeIconCache s_inst{};
        return s_inst;
    }

    struct SlotSnapshotForUpload {
        std::uint32_t           slot_idx{0u};
        textures::AtlasPixelBox cell_box{};
        const std::uint8_t*     mip_ptrs[kZoneBMaxMips]{};
        std::uint32_t           mip_w[kZoneBMaxMips]{};
        std::uint32_t           mip_h[kZoneBMaxMips]{};
    };

    DynamicNativeIconCache() noexcept {
        for (std::uint32_t i = 0u; i < kZoneBTotalSlots; ++i) {
            slots_[i].cell_box = GetZoneBCellBox(i);
            slots_[i].is_wide  = (i < kZoneBWideCount) ? 1u : 0u;
        }
        ClearHashTableUnlocked();
    }

    ~DynamicNativeIconCache() noexcept {
        g_dynamic_cache_destroyed.store(true, std::memory_order_release);
        const bool all_joined = ShutdownInternal();
        if (all_joined && cs_initialized_.load(std::memory_order_acquire)) {
            ::DeleteCriticalSection(&cs_);
            cs_initialized_.store(false, std::memory_order_release);
        }
    }

    DynamicNativeIconCache(const DynamicNativeIconCache&) = delete;
    DynamicNativeIconCache& operator=(const DynamicNativeIconCache&) = delete;

    [[nodiscard]] std::uint64_t GetCpuReadyMask() const noexcept {
        if (g_dynamic_cache_destroyed.load(std::memory_order_acquire)) {
            return 0u;
        }
        return dirty_cpu_ready_mask_.load(std::memory_order_acquire);
    }

    // 查询 Published 槽位；若未命中且 enqueue_dynamic 为 true，则占位并唤醒短生命周期 Win32 工作线程异步解包
    [[nodiscard]] bool LookupOrEnqueue(
        std::uint64_t icon_hash,
        bool is_wide,
        bool is_backpack_hint,
        bool enqueue_dynamic,
        textures::AtlasPixelBox& out_box1024,
        std::uint32_t& out_generation) noexcept {
        out_box1024    = textures::AtlasPixelBox{};
        out_generation = 0u;
        if (g_dynamic_cache_destroyed.load(std::memory_order_acquire) || icon_hash == 0ULL) {
            return false;
        }
        if (!enqueue_dynamic && active_count_.load(std::memory_order_acquire) == 0u) {
            return false;
        }
        if (!EnsureCsInitialized()) {
            return false;
        }

        ::EnterCriticalSection(&cs_);
        const int existing = FindSlotByHashUnlocked(icon_hash);
        if (existing >= 0) {
            const Slot& s = slots_[static_cast<std::size_t>(existing)];
            const auto st = static_cast<DynSlotState>(s.state.load(std::memory_order_acquire));
            if (st == DynSlotState::Published) {
                out_box1024    = s.content_box1024;
                out_generation = s.generation;
                ::LeaveCriticalSection(&cs_);
                return true;
            }
            ::LeaveCriticalSection(&cs_);
            return false;
        }

        if (!enqueue_dynamic ||
            g_dynamic_cache_destroyed.load(std::memory_order_acquire) ||
            cancel_requested_.load(std::memory_order_acquire)) {
            ::LeaveCriticalSection(&cs_);
            return false;
        }

        const int slot_idx = AllocateSlotUnlocked(is_wide);
        if (slot_idx < 0) {
            ::LeaveCriticalSection(&cs_);
            return false;
        }

        Slot& s = slots_[static_cast<std::size_t>(slot_idx)];
        FreeDynSlotArena(s.mip_arena, s.mip_arena_bytes, s.mip_ptrs);
        s.icon_hash        = icon_hash;
        s.is_backpack_hint = is_backpack_hint ? 1u : 0u;
        s.content_box1024  = textures::AtlasPixelBox{};
        s.generation       = ++global_generation_;
        s.state.store(static_cast<std::uint8_t>(DynSlotState::Queued), std::memory_order_release);
        ClearDirtyBitUnlocked(static_cast<std::uint32_t>(slot_idx));
        RebuildHashTableUnlocked();
        active_count_.fetch_add(1u, std::memory_order_release);

        if (queue_count_ < kZoneBTotalSlots) {
            queue_slots_[queue_tail_] = static_cast<std::uint8_t>(slot_idx);
            queue_tail_               = (queue_tail_ + 1u) % kZoneBTotalSlots;
            ++queue_count_;
            EnsureWorkerRunningUnlocked();
        } else {
            s.state.store(static_cast<std::uint8_t>(DynSlotState::Failed), std::memory_order_release);
        }

        ::LeaveCriticalSection(&cs_);
        return false;
    }

    // 注入测试/预解码 RGBA8 图标至指定宽/方槽位，生成 Mip0..3 并标为 CpuReady 等待 GPU 增量上传
    [[nodiscard]] bool InjectRgbaForTest(
        std::uint64_t icon_hash,
        bool is_wide,
        const std::uint8_t* rgba,
        std::uint32_t w,
        std::uint32_t h) noexcept {
        if (g_dynamic_cache_destroyed.load(std::memory_order_acquire) ||
            icon_hash == 0ULL || rgba == nullptr || w == 0u || h == 0u || w > 4096u || h > 4096u) {
            return false;
        }
        if (!EnsureCsInitialized()) {
            return false;
        }

        const textures::AtlasPixelBox proto_box = GetZoneBCellBox(is_wide ? 0u : kZoneBWideCount);
        DynSlotMipBuildResult built{};
        if (!BuildZoneBMipChain(rgba, w, h, proto_box, built)) {
            return false;
        }

        ::EnterCriticalSection(&cs_);
        if (g_dynamic_cache_destroyed.load(std::memory_order_acquire) ||
            cancel_requested_.load(std::memory_order_acquire)) {
            ::LeaveCriticalSection(&cs_);
            FreeDynSlotArena(built.arena, built.arena_bytes, built.mip_ptrs);
            return false;
        }
        int slot_idx = FindSlotByHashUnlocked(icon_hash);
        if (slot_idx >= 0) {
            Slot& existing = slots_[static_cast<std::size_t>(slot_idx)];
            const auto st  = static_cast<DynSlotState>(existing.state.load(std::memory_order_acquire));
            if (existing.is_wide != (is_wide ? 1u : 0u) ||
                st == DynSlotState::Queued ||
                st == DynSlotState::Uploading) {
                ::LeaveCriticalSection(&cs_);
                FreeDynSlotArena(built.arena, built.arena_bytes, built.mip_ptrs);
                return false;
            }
        } else {
            slot_idx = AllocateSlotUnlocked(is_wide);
            if (slot_idx < 0) {
                ::LeaveCriticalSection(&cs_);
                FreeDynSlotArena(built.arena, built.arena_bytes, built.mip_ptrs);
                return false;
            }
            active_count_.fetch_add(1u, std::memory_order_release);
        }

        Slot& s = slots_[static_cast<std::size_t>(slot_idx)];
        FreeDynSlotArena(s.mip_arena, s.mip_arena_bytes, s.mip_ptrs);

        // 将原型内框偏移重定位到实际分配的 cell_box 起点
        const std::uint16_t rel_x = static_cast<std::uint16_t>(built.content_box1024.x - proto_box.x);
        const std::uint16_t rel_y = static_cast<std::uint16_t>(built.content_box1024.y - proto_box.y);

        s.icon_hash        = icon_hash;
        s.is_backpack_hint = is_wide ? 0u : 1u;
        s.mip_arena        = built.arena;
        s.mip_arena_bytes  = built.arena_bytes;
        for (std::uint32_t m = 0u; m < kZoneBMaxMips; ++m) {
            s.mip_ptrs[m] = built.mip_ptrs[m];
            s.mip_w[m]    = built.mip_w[m];
            s.mip_h[m]    = built.mip_h[m];
        }
        s.content_box1024 = textures::AtlasPixelBox{
            static_cast<std::uint16_t>(s.cell_box.x + rel_x),
            static_cast<std::uint16_t>(s.cell_box.y + rel_y),
            built.content_box1024.w,
            built.content_box1024.h,
        };
        s.generation = ++global_generation_;
        s.state.store(static_cast<std::uint8_t>(DynSlotState::CpuReady), std::memory_order_release);
        SetDirtyBitUnlocked(static_cast<std::uint32_t>(slot_idx));
        RebuildHashTableUnlocked();

        ::LeaveCriticalSection(&cs_);
        return true;
    }

    // 原子将全部当前 CpuReady 槽位转为 Uploading 并导出只读快照供 D3D12 打包上传
    [[nodiscard]] std::uint64_t AcquireCpuReadyBatchForUpload(
        SlotSnapshotForUpload (&out_items)[kZoneBTotalSlots],
        std::size_t& out_count) noexcept {
        out_count = 0u;
        if (g_dynamic_cache_destroyed.load(std::memory_order_acquire) ||
            dirty_cpu_ready_mask_.load(std::memory_order_acquire) == 0u) {
            return 0u;
        }
        if (!EnsureCsInitialized()) {
            return 0u;
        }

        std::uint64_t mask = 0u;
        ::EnterCriticalSection(&cs_);
        for (std::uint32_t i = 0u; i < kZoneBTotalSlots; ++i) {
            Slot& s = slots_[i];
            if (static_cast<DynSlotState>(s.state.load(std::memory_order_acquire)) == DynSlotState::CpuReady &&
                s.mip_arena != nullptr &&
                s.mip_ptrs[0] != nullptr) {
                s.state.store(static_cast<std::uint8_t>(DynSlotState::Uploading), std::memory_order_release);
                ClearDirtyBitUnlocked(i);
                mask |= (1ULL << i);

                SlotSnapshotForUpload& dst = out_items[out_count++];
                dst.slot_idx = i;
                dst.cell_box = s.cell_box;
                for (std::uint32_t m = 0u; m < kZoneBMaxMips; ++m) {
                    dst.mip_ptrs[m] = s.mip_ptrs[m];
                    dst.mip_w[m]    = s.mip_w[m];
                    dst.mip_h[m]    = s.mip_h[m];
                }
            }
        }
        ::LeaveCriticalSection(&cs_);
        return mask;
    }

    // 提交前失败时将本批 Uploading 槽位回滚为 CpuReady，待下一帧重试
    void RevertUploadingBatchToCpuReady(std::uint64_t slot_mask) noexcept {
        if (g_dynamic_cache_destroyed.load(std::memory_order_acquire) ||
            slot_mask == 0u || !EnsureCsInitialized()) {
            return;
        }
        ::EnterCriticalSection(&cs_);
        for (std::uint32_t i = 0u; i < kZoneBTotalSlots; ++i) {
            if ((slot_mask & (1ULL << i)) == 0u) {
                continue;
            }
            Slot& s = slots_[i];
            if (static_cast<DynSlotState>(s.state.load(std::memory_order_acquire)) == DynSlotState::Uploading &&
                s.mip_arena != nullptr) {
                s.state.store(static_cast<std::uint8_t>(DynSlotState::CpuReady), std::memory_order_release);
                SetDirtyBitUnlocked(i);
            }
        }
        ::LeaveCriticalSection(&cs_);
    }

    // Fence 确认完成后，原子将 Uploading 槽位发布为 Published
    void PublishUploadingBatch(std::uint64_t slot_mask) noexcept {
        if (g_dynamic_cache_destroyed.load(std::memory_order_acquire) ||
            slot_mask == 0u || !EnsureCsInitialized()) {
            return;
        }
        ::EnterCriticalSection(&cs_);
        for (std::uint32_t i = 0u; i < kZoneBTotalSlots; ++i) {
            if ((slot_mask & (1ULL << i)) == 0u) {
                continue;
            }
            Slot& s = slots_[i];
            if (static_cast<DynSlotState>(s.state.load(std::memory_order_acquire)) == DynSlotState::Uploading &&
                s.mip_arena != nullptr) {
                s.state.store(static_cast<std::uint8_t>(DynSlotState::Published), std::memory_order_release);
            }
        }
        ::LeaveCriticalSection(&cs_);
    }

    // 设备/SRV 堆重建或 NativeIconsAtlas1024 主图集重传时：将 Published / Uploading 槽位标回 CpuReady，
    // 直接复用常驻 VirtualAlloc Mip0..3 缓冲回放，零重新读盘！
    void MarkPublishedForReupload() noexcept {
        if (g_dynamic_cache_destroyed.load(std::memory_order_acquire) ||
            active_count_.load(std::memory_order_acquire) == 0u) {
            return;
        }
        if (!EnsureCsInitialized()) {
            return;
        }
        ::EnterCriticalSection(&cs_);
        for (std::uint32_t i = 0u; i < kZoneBTotalSlots; ++i) {
            Slot& s = slots_[i];
            const auto st = static_cast<DynSlotState>(s.state.load(std::memory_order_acquire));
            if ((st == DynSlotState::Published || st == DynSlotState::Uploading) &&
                s.mip_arena != nullptr) {
                s.state.store(static_cast<std::uint8_t>(DynSlotState::CpuReady), std::memory_order_release);
                SetDirtyBitUnlocked(i);
            }
        }
        ::LeaveCriticalSection(&cs_);
    }

    // 卸载路径确定性收口：置位 cancel -> 等待并关闭已确认退出的后台线程句柄 -> 仅全部退出时重置 loader_ 与全槽
    void Shutdown() noexcept {
        if (g_dynamic_cache_destroyed.load(std::memory_order_acquire)) {
            return;
        }
        (void)ShutdownInternal();
    }

private:
    static constexpr std::size_t kMaxRetiredThreads = 8u;

    bool ShutdownInternal() noexcept {
        if (!cs_initialized_.load(std::memory_order_acquire)) {
            return true;
        }

        HANDLE handles_to_join[kMaxRetiredThreads + 1u]{};
        std::size_t handle_count = 0u;

        ::EnterCriticalSection(&cs_);
        cancel_requested_.store(true, std::memory_order_release);
        queue_head_  = 0u;
        queue_tail_  = 0u;
        queue_count_ = 0u;
        if (worker_thread_ != nullptr) {
            handles_to_join[handle_count++] = worker_thread_;
            worker_thread_ = nullptr;
        }
        for (std::size_t i = 0u; i < kMaxRetiredThreads; ++i) {
            if (retired_threads_[i] != nullptr) {
                handles_to_join[handle_count++] = retired_threads_[i];
                retired_threads_[i] = nullptr;
            }
        }
        ::LeaveCriticalSection(&cs_);

        // 绝不在持锁状态下等待线程退出，避免死锁；仅对确认 WAIT_OBJECT_0 的线程 CloseHandle，
        // 若仍有线程超时未退则安全停泊回 retired_threads_[]，绝不关闭仍在运行线程的句柄或销毁其依赖的 loader_/Queued 槽！
        HANDLE still_running[kMaxRetiredThreads + 1u]{};
        std::size_t still_running_count = 0u;
        bool all_joined = true;
        for (std::size_t i = 0u; i < handle_count; ++i) {
            const DWORD wr = ::WaitForSingleObject(handles_to_join[i], 5000u);
            if (wr == WAIT_OBJECT_0) {
                ::CloseHandle(handles_to_join[i]);
            } else {
                all_joined = false;
                still_running[still_running_count++] = handles_to_join[i];
            }
        }

        ::EnterCriticalSection(&cs_);
        if (!all_joined) {
            for (std::size_t i = 0u; i < still_running_count; ++i) {
                bool parked = false;
                for (std::size_t r = 0u; r < kMaxRetiredThreads; ++r) {
                    if (retired_threads_[r] == nullptr) {
                        retired_threads_[r] = still_running[i];
                        parked = true;
                        break;
                    }
                }
                if (!parked && worker_thread_ == nullptr) {
                    worker_thread_ = still_running[i];
                    parked = true;
                }
                (void)parked;
            }
            queue_head_  = 0u;
            queue_tail_  = 0u;
            queue_count_ = 0u;
            std::uint32_t remaining_active = 0u;
            for (std::uint32_t i = 0u; i < kZoneBTotalSlots; ++i) {
                Slot& s = slots_[i];
                const auto st = static_cast<DynSlotState>(s.state.load(std::memory_order_acquire));
                if (st == DynSlotState::Queued) {
                    ++remaining_active;
                    continue;
                }
                FreeDynSlotArena(s.mip_arena, s.mip_arena_bytes, s.mip_ptrs);
                s.icon_hash        = 0ULL;
                s.generation       = 0u;
                s.content_box1024  = textures::AtlasPixelBox{};
                s.is_backpack_hint = 0u;
                s.state.store(static_cast<std::uint8_t>(DynSlotState::Empty), std::memory_order_release);
            }
            RebuildHashTableUnlocked();
            dirty_cpu_ready_mask_.store(0u, std::memory_order_release);
            active_count_.store(remaining_active, std::memory_order_release);
            // 保留 cancel_requested_ == true 绝不复位，防止滞留线程仍在访问 loader_ 时重入启动新线程引发 UAF
            ::LeaveCriticalSection(&cs_);
            return false;
        }

#if IF_TEXMGR_HAS_STINGRAY_ICON_LOADER
        loader_.CloseAllHandles();
        loader_.Reset();
        loader_init_attempted_ = false;
#endif
        for (std::uint32_t i = 0u; i < kZoneBTotalSlots; ++i) {
            Slot& s = slots_[i];
            FreeDynSlotArena(s.mip_arena, s.mip_arena_bytes, s.mip_ptrs);
            s.icon_hash        = 0ULL;
            s.generation       = 0u;
            s.content_box1024  = textures::AtlasPixelBox{};
            s.is_backpack_hint = 0u;
            s.state.store(static_cast<std::uint8_t>(DynSlotState::Empty), std::memory_order_release);
        }
        ClearHashTableUnlocked();
        dirty_cpu_ready_mask_.store(0u, std::memory_order_release);
        active_count_.store(0u, std::memory_order_release);
        worker_running_.store(false, std::memory_order_release);
        cancel_requested_.store(false, std::memory_order_release);
        wide_evict_cursor_   = 0u;
        square_evict_cursor_ = 0u;
        ::LeaveCriticalSection(&cs_);
        return true;
    }

    struct HashBucket {
        std::uint64_t icon_hash{0ULL};
        std::int16_t  slot_idx{-1};
    };

    struct Slot {
        std::atomic<std::uint8_t> state{static_cast<std::uint8_t>(DynSlotState::Empty)};
        std::uint64_t             icon_hash{0ULL};
        std::uint32_t             generation{0u};
        textures::AtlasPixelBox   cell_box{};
        textures::AtlasPixelBox   content_box1024{};
        std::uint8_t              is_wide{0u};
        std::uint8_t              is_backpack_hint{0u};
        void*                     mip_arena{nullptr};
        std::size_t               mip_arena_bytes{0u};
        std::uint8_t*             mip_ptrs[kZoneBMaxMips]{};
        std::uint32_t             mip_w[kZoneBMaxMips]{};
        std::uint32_t             mip_h[kZoneBMaxMips]{};
    };

    static BOOL CALLBACK InitCsOnceCb(PINIT_ONCE, PVOID param, PVOID*) noexcept {
        auto* self = static_cast<DynamicNativeIconCache*>(param);
        ::InitializeCriticalSectionAndSpinCount(&self->cs_, 256u);
        self->cs_initialized_.store(true, std::memory_order_release);
        return TRUE;
    }

    bool EnsureCsInitialized() noexcept {
        if (cs_initialized_.load(std::memory_order_acquire)) {
            return true;
        }
        return ::InitOnceExecuteOnce(&init_once_, &InitCsOnceCb, this, nullptr) != FALSE;
    }

    static std::size_t HashSlotIndex(std::uint64_t h) noexcept {
        h ^= (h >> 33u);
        h *= 0xFF51AFD7ED558CCDULL;
        h ^= (h >> 33u);
        return static_cast<std::size_t>(h) & kZoneBHashMask;
    }

    void ClearHashTableUnlocked() noexcept {
        for (std::size_t i = 0u; i < kZoneBHashCap; ++i) {
            hash_table_[i].icon_hash = 0ULL;
            hash_table_[i].slot_idx  = -1;
        }
    }

    void RebuildHashTableUnlocked() noexcept {
        ClearHashTableUnlocked();
        for (std::uint32_t i = 0u; i < kZoneBTotalSlots; ++i) {
            const Slot& s = slots_[i];
            if (s.icon_hash == 0ULL ||
                static_cast<DynSlotState>(s.state.load(std::memory_order_relaxed)) == DynSlotState::Empty) {
                continue;
            }
            const std::size_t start = HashSlotIndex(s.icon_hash);
            for (std::size_t step = 0u; step < kZoneBHashCap; ++step) {
                HashBucket& b = hash_table_[(start + step) & kZoneBHashMask];
                if (b.slot_idx < 0) {
                    b.icon_hash = s.icon_hash;
                    b.slot_idx  = static_cast<std::int16_t>(i);
                    break;
                }
            }
        }
    }

    [[nodiscard]] int FindSlotByHashUnlocked(std::uint64_t icon_hash) const noexcept {
        const std::size_t start = HashSlotIndex(icon_hash);
        for (std::size_t step = 0u; step < kZoneBHashCap; ++step) {
            const HashBucket& b = hash_table_[(start + step) & kZoneBHashMask];
            if (b.slot_idx < 0) {
                return -1;
            }
            if (b.icon_hash == icon_hash) {
                return static_cast<int>(b.slot_idx);
            }
        }
        return -1;
    }

    [[nodiscard]] int AllocateSlotUnlocked(bool is_wide) noexcept {
        const std::uint32_t begin = is_wide ? 0u : kZoneBWideCount;
        const std::uint32_t count = is_wide ? kZoneBWideCount : kZoneBSquareCount;

        // 1. 优先分配空闲槽
        for (std::uint32_t k = 0u; k < count; ++k) {
            const std::uint32_t idx = begin + k;
            if (static_cast<DynSlotState>(slots_[idx].state.load(std::memory_order_relaxed)) == DynSlotState::Empty) {
                return static_cast<int>(idx);
            }
        }
        // 2. 次选淘汰曾失败槽位
        for (std::uint32_t k = 0u; k < count; ++k) {
            const std::uint32_t idx = begin + k;
            if (static_cast<DynSlotState>(slots_[idx].state.load(std::memory_order_relaxed)) == DynSlotState::Failed) {
                return static_cast<int>(idx);
            }
        }
        // 3. 轮转淘汰非 Queued / 非 Uploading 的旧槽
        std::uint32_t& cursor = is_wide ? wide_evict_cursor_ : square_evict_cursor_;
        for (std::uint32_t k = 0u; k < count; ++k) {
            const std::uint32_t idx = begin + ((cursor + k) % count);
            const auto st = static_cast<DynSlotState>(slots_[idx].state.load(std::memory_order_relaxed));
            if (st != DynSlotState::Queued && st != DynSlotState::Uploading) {
                cursor = (cursor + k + 1u) % count;
                return static_cast<int>(idx);
            }
        }
        return -1;
    }

    void SetDirtyBitUnlocked(std::uint32_t slot_idx) noexcept {
        const std::uint64_t prev = dirty_cpu_ready_mask_.load(std::memory_order_relaxed);
        dirty_cpu_ready_mask_.store(prev | (1ULL << slot_idx), std::memory_order_release);
    }

    void ClearDirtyBitUnlocked(std::uint32_t slot_idx) noexcept {
        const std::uint64_t prev = dirty_cpu_ready_mask_.load(std::memory_order_relaxed);
        dirty_cpu_ready_mask_.store(prev & ~(1ULL << slot_idx), std::memory_order_release);
    }

    void ReapRetiredThreadsNonBlockingUnlocked() noexcept {
        for (std::size_t i = 0u; i < kMaxRetiredThreads; ++i) {
            if (retired_threads_[i] != nullptr &&
                ::WaitForSingleObject(retired_threads_[i], 0u) == WAIT_OBJECT_0) {
                ::CloseHandle(retired_threads_[i]);
                retired_threads_[i] = nullptr;
            }
        }
    }

    void ParkOldWorkerHandleUnlocked(HANDLE h) noexcept {
        if (h == nullptr) return;
        if (::WaitForSingleObject(h, 0u) == WAIT_OBJECT_0) {
            ::CloseHandle(h);
            return;
        }
        ReapRetiredThreadsNonBlockingUnlocked();
        for (std::size_t i = 0u; i < kMaxRetiredThreads; ++i) {
            if (retired_threads_[i] == nullptr) {
                retired_threads_[i] = h;
                return;
            }
        }
        // 极端退化：已无停泊空位时关闭句柄，避免句柄泄漏
        ::CloseHandle(h);
    }

    void EnsureWorkerRunningUnlocked() noexcept {
        if (worker_running_.load(std::memory_order_acquire) ||
            g_dynamic_cache_destroyed.load(std::memory_order_acquire) ||
            cancel_requested_.load(std::memory_order_acquire)) {
            return;
        }
        if (worker_thread_ != nullptr) {
            ParkOldWorkerHandleUnlocked(worker_thread_);
            worker_thread_ = nullptr;
        }
        worker_running_.store(true, std::memory_order_release);
        HANDLE th = ::CreateThread(nullptr, 0u, &WorkerThreadProc, this, 0u, nullptr);
        if (th == nullptr) {
            worker_running_.store(false, std::memory_order_release);
            // 无法启动后台线程时标记队列中等待槽位为 Failed，防止死等
            while (queue_count_ > 0u) {
                const std::uint8_t idx = queue_slots_[queue_head_];
                queue_head_ = (queue_head_ + 1u) % kZoneBTotalSlots;
                --queue_count_;
                if (idx < kZoneBTotalSlots) {
                    slots_[idx].state.store(static_cast<std::uint8_t>(DynSlotState::Failed), std::memory_order_release);
                }
            }
            return;
        }
        worker_thread_ = th;
    }

    static unsigned long __stdcall WorkerThreadProc(void* param) noexcept {
        auto* self = static_cast<DynamicNativeIconCache*>(param);
        if (self != nullptr) {
            self->RunWorkerLoop();
        }
        return 0u;
    }

    void RunWorkerLoop() noexcept {
        for (;;) {
            std::uint32_t           slot_idx         = kZoneBTotalSlots;
            std::uint64_t           icon_hash        = 0ULL;
            std::uint32_t           expected_gen     = 0u;
            bool                    is_backpack_hint = false;
            textures::AtlasPixelBox cell_box{};

            ::EnterCriticalSection(&cs_);
            if (g_dynamic_cache_destroyed.load(std::memory_order_acquire) ||
                cancel_requested_.load(std::memory_order_acquire) ||
                queue_count_ == 0u) {
                // 在持锁状态下原子清零 worker_running_，彻底杜绝生产者“漏唤醒”竞态！
                worker_running_.store(false, std::memory_order_release);
                ::LeaveCriticalSection(&cs_);
                break;
            }
            slot_idx    = queue_slots_[queue_head_];
            queue_head_ = (queue_head_ + 1u) % kZoneBTotalSlots;
            --queue_count_;
            if (slot_idx < kZoneBTotalSlots) {
                const Slot& s    = slots_[slot_idx];
                icon_hash        = s.icon_hash;
                expected_gen     = s.generation;
                is_backpack_hint = (s.is_backpack_hint != 0u);
                cell_box         = s.cell_box;
            }
            ::LeaveCriticalSection(&cs_);

            if (slot_idx >= kZoneBTotalSlots || icon_hash == 0ULL) {
                continue;
            }

            DynSlotMipBuildResult built{};
            bool extracted_ok = false;

#if IF_TEXMGR_HAS_STINGRAY_ICON_LOADER
            if (!g_dynamic_cache_destroyed.load(std::memory_order_acquire) &&
                !cancel_requested_.load(std::memory_order_acquire)) {
                if (!loader_init_attempted_) {
                    loader_init_attempted_ = true;
                    (void)loader_.InitializeFromProcessPath();
                }
                if (loader_.IsInitialized()) {
                    DecodedNativeIconRgba decoded{};
                    if (loader_.ExtractIconByHash(icon_hash, is_backpack_hint, decoded, true) &&
                        !g_dynamic_cache_destroyed.load(std::memory_order_acquire) &&
                        !cancel_requested_.load(std::memory_order_acquire) &&
                        decoded.width > 0u && decoded.height > 0u &&
                        decoded.rgba.size() >= static_cast<std::size_t>(decoded.width) * decoded.height * 4u) {
                        extracted_ok = BuildZoneBMipChain(
                            decoded.rgba.data(), decoded.width, decoded.height, cell_box, built);
                    }
                }
            }
#else
            (void)is_backpack_hint;
            (void)cell_box;
#endif

            ::EnterCriticalSection(&cs_);
            if (g_dynamic_cache_destroyed.load(std::memory_order_acquire) ||
                cancel_requested_.load(std::memory_order_acquire)) {
                worker_running_.store(false, std::memory_order_release);
                ::LeaveCriticalSection(&cs_);
                FreeDynSlotArena(built.arena, built.arena_bytes, built.mip_ptrs);
                break;
            }

            Slot& s = slots_[slot_idx];
            if (s.icon_hash == icon_hash &&
                s.generation == expected_gen &&
                static_cast<DynSlotState>(s.state.load(std::memory_order_acquire)) == DynSlotState::Queued) {
                if (extracted_ok && built.arena != nullptr) {
                    FreeDynSlotArena(s.mip_arena, s.mip_arena_bytes, s.mip_ptrs);
                    s.mip_arena       = built.arena;
                    s.mip_arena_bytes = built.arena_bytes;
                    for (std::uint32_t m = 0u; m < kZoneBMaxMips; ++m) {
                        s.mip_ptrs[m] = built.mip_ptrs[m];
                        s.mip_w[m]    = built.mip_w[m];
                        s.mip_h[m]    = built.mip_h[m];
                    }
                    s.content_box1024 = built.content_box1024;
                    s.state.store(static_cast<std::uint8_t>(DynSlotState::CpuReady), std::memory_order_release);
                    SetDirtyBitUnlocked(slot_idx);
                    built.arena = nullptr;
                } else {
                    s.state.store(static_cast<std::uint8_t>(DynSlotState::Failed), std::memory_order_release);
                }
            }
            ::LeaveCriticalSection(&cs_);

            if (built.arena != nullptr) {
                FreeDynSlotArena(built.arena, built.arena_bytes, built.mip_ptrs);
            }
        }

#if IF_TEXMGR_HAS_STINGRAY_ICON_LOADER
        // 队列排空准备退出时立刻释放只读 .nxa 文件句柄，闲置态保持 0 打开句柄！
        loader_.CloseAllHandles();
#endif
    }

    INIT_ONCE                 init_once_ = INIT_ONCE_STATIC_INIT;
    CRITICAL_SECTION          cs_{};
    std::atomic<bool>         cs_initialized_{false};
    std::atomic<bool>         cancel_requested_{false};
    std::atomic<bool>         worker_running_{false};
    std::atomic<std::uint64_t> dirty_cpu_ready_mask_{0u};
    std::atomic<std::uint32_t> active_count_{0u};

    HANDLE                    worker_thread_{nullptr};
    HANDLE                    retired_threads_[kMaxRetiredThreads]{};
    std::uint32_t             global_generation_{0u};
    std::uint32_t             wide_evict_cursor_{0u};
    std::uint32_t             square_evict_cursor_{0u};

    std::uint8_t              queue_slots_[kZoneBTotalSlots]{};
    std::uint32_t             queue_head_{0u};
    std::uint32_t             queue_tail_{0u};
    std::uint32_t             queue_count_{0u};

    HashBucket                hash_table_[kZoneBHashCap]{};
    Slot                      slots_[kZoneBTotalSlots]{};

#if IF_TEXMGR_HAS_STINGRAY_ICON_LOADER
    StingrayIconLoader        loader_{};
    bool                      loader_init_attempted_{false};
#endif
};

#if IF_TEXMGR_HAS_EMBEDDED_TEXTURES
[[nodiscard]] const textures::EquipmentIconDesc* ResolveFallbackEquipmentDesc(
    HudIconLookupCategory cat,
    std::uint32_t fallback_kind) noexcept {
    if (cat == HudIconLookupCategory::Weapon) {
        if (fallback_kind > 0u && fallback_kind < 21u) {
            return textures::GetFallbackWeaponIcon(static_cast<WeaponIconKind>(fallback_kind));
        }
    } else if (cat == HudIconLookupCategory::Backpack) {
        if (fallback_kind > 0u && fallback_kind < 10u) {
            return textures::GetFallbackBackpackIcon(static_cast<BackpackKind>(fallback_kind));
        }
    }
    return nullptr;
}
#endif

} // namespace

void D3D12TexManager::MarkPublishedDynamicIconsForReupload() noexcept {
    if (g_dynamic_cache_destroyed.load(std::memory_order_acquire)) {
        return;
    }
    DynamicNativeIconCache::Instance().MarkPublishedForReupload();
}

void D3D12TexManager::PublishCompletedDynamicIcons(std::uint64_t slot_mask) noexcept {
    if (g_dynamic_cache_destroyed.load(std::memory_order_acquire)) {
        return;
    }
    DynamicNativeIconCache::Instance().PublishUploadingBatch(slot_mask);
}

void D3D12TexManager::ShutdownDynamicIconWorkerAndCache() noexcept {
    if (g_dynamic_cache_destroyed.load(std::memory_order_acquire)) {
        return;
    }
    DynamicNativeIconCache::Instance().Shutdown();
}

ResolvedHudIconRef D3D12TexManager::ResolveUnifiedHudIcon(
    HudIconLookupCategory cat,
    std::uint64_t item_hash,
    std::uint64_t icon_hash,
    std::uint32_t fallback_kind,
    bool enqueue_dynamic) noexcept {
    ResolvedHudIconRef out{};
#if IF_TEXMGR_HAS_EMBEDDED_TEXTURES
    const std::uint64_t clean_icon_hash =
        (cat == HudIconLookupCategory::Backpack && icon_hash == kGenericBackpackPlaceholderHash)
            ? 0ULL
            : icon_hash;

    if (cat == HudIconLookupCategory::Throwable) {
        // 1. 投掷物优先查 Zone A 原生 1024 映射表
#if IF_TEXMGR_HAS_NATIVE_ATLAS_TABLE || IF_TEXMGR_HAS_LOSSLESS_RC
        if (const textures::AtlasPixelBox* tb = textures::LookupNativeIconThrowableBox(item_hash, clean_icon_hash)) {
            const textures::EquipmentIconDesc* offline_desc = nullptr;
            if (clean_icon_hash != 0ULL) {
                offline_desc = textures::FindEquipmentIconByHash(clean_icon_hash);
            }
            if (offline_desc == nullptr && item_hash != 0ULL && item_hash != kC4ThrowableEntityHash) {
                offline_desc = textures::FindEquipmentIconByHash(item_hash);
            }
            out.source     = HudIconAtlasSource::NativeIcons1024Static;
            out.equip_desc = offline_desc;
            out.box1024    = *tb;
            out.generation = 0u;
            return out;
        }
#endif
        // 2. 次选查静态 1024 装备表（过滤 C4 投掷物实体哈希避免误指背包）
        const textures::EquipmentIconDesc* static_desc = nullptr;
        if (clean_icon_hash != 0ULL) {
            static_desc = textures::FindEquipmentIconByHash(clean_icon_hash);
        }
        if (static_desc == nullptr && item_hash != 0ULL && item_hash != kC4ThrowableEntityHash) {
            static_desc = textures::FindEquipmentIconByHash(item_hash);
        }
        if (static_desc != nullptr) {
            out.source     = HudIconAtlasSource::Equipment1024;
            out.equip_desc = static_desc;
            return out;
        }
        // 3. 动态 Zone B2 方槽热载（未发布时返回 None 让调用方画原生通用 G-12 手雷）
        if (clean_icon_hash != 0ULL && !g_dynamic_cache_destroyed.load(std::memory_order_acquire)) {
            textures::AtlasPixelBox dyn_box{};
            std::uint32_t           dyn_gen = 0u;
            if (DynamicNativeIconCache::Instance().LookupOrEnqueue(
                    clean_icon_hash, false, false, enqueue_dynamic, dyn_box, dyn_gen)) {
                out.source     = HudIconAtlasSource::NativeIcons1024Dynamic;
                out.equip_desc = nullptr;
                out.box1024    = dyn_box;
                out.generation = dyn_gen;
                return out;
            }
        }
        return out;
    }

    // Weapon / Backpack 统一 5 级解析链：
    // L1/L2: 优先查 Zone A 高清原生 1024 图（AMW-20 尖峰/弹药包、SH-20 医疗包、全部 25 背包与 17 武器）
#if IF_TEXMGR_HAS_NATIVE_ATLAS_TABLE || IF_TEXMGR_HAS_LOSSLESS_RC
    if (const textures::AtlasPixelBox* gb = textures::LookupNativeIconGearBox(item_hash, clean_icon_hash)) {
        const textures::EquipmentIconDesc* offline_desc = textures::FindEquipmentIconByHash(item_hash);
        if (offline_desc == nullptr && clean_icon_hash != 0ULL) {
            offline_desc = textures::FindEquipmentIconByHash(clean_icon_hash);
        }
        if (offline_desc == nullptr) {
            offline_desc = ResolveFallbackEquipmentDesc(cat, fallback_kind);
        }
        out.source     = HudIconAtlasSource::NativeIcons1024Static;
        out.equip_desc = offline_desc;
        out.box1024    = *gb;
        out.generation = 0u;
        return out;
    }
#endif

    // 次选静态 1024 装备图集
    if (const textures::EquipmentIconDesc* desc = textures::FindEquipmentIconByHash(item_hash)) {
        out.source     = HudIconAtlasSource::Equipment1024;
        out.equip_desc = desc;
        return out;
    }
    if (clean_icon_hash != 0ULL) {
        if (const textures::EquipmentIconDesc* desc = textures::FindEquipmentIconByHash(clean_icon_hash)) {
            out.source     = HudIconAtlasSource::Equipment1024;
            out.equip_desc = desc;
            return out;
        }
    }

    // L3: Zone B 40 槽动态热载（武器走宽槽 B1，背包走方槽 B2，已排除背包通用占位哈希）
    if (clean_icon_hash != 0ULL && !g_dynamic_cache_destroyed.load(std::memory_order_acquire)) {
        const bool is_wide = (cat == HudIconLookupCategory::Weapon);
        const bool is_bp   = (cat == HudIconLookupCategory::Backpack);
        textures::AtlasPixelBox dyn_box{};
        std::uint32_t           dyn_gen = 0u;
        if (DynamicNativeIconCache::Instance().LookupOrEnqueue(
                clean_icon_hash, is_wide, is_bp, enqueue_dynamic, dyn_box, dyn_gen)) {
            out.source     = HudIconAtlasSource::NativeIcons1024Dynamic;
            out.equip_desc = nullptr;
            out.box1024    = dyn_box;
            out.generation = dyn_gen;
            return out;
        }
    }

    // L4: 动态热载尚未 Published 时的同类高清原生轮廓兜底
    if (const textures::EquipmentIconDesc* fb = ResolveFallbackEquipmentDesc(cat, fallback_kind)) {
        out.source     = HudIconAtlasSource::Equipment1024;
        out.equip_desc = fb;
        return out;
    }
#else
    (void)cat;
    (void)item_hash;
    (void)icon_hash;
    (void)fallback_kind;
    (void)enqueue_dynamic;
#endif
    return out;
}

bool D3D12TexManager::HasPendingDynamicIconWork() const noexcept {
    if (g_dynamic_cache_destroyed.load(std::memory_order_acquire) ||
        using_external_uploader_.load(std::memory_order_acquire) ||
        gpu_hang_detected_.load(std::memory_order_acquire)) {
        return false;
    }
    if (!embedded_atlases_uploaded_ || !HasNativeD3D12Textures()) {
        return false;
    }
    return (DynamicNativeIconCache::Instance().GetCpuReadyMask() != 0u) ||
           (in_flight_.staged_dynamic_slot_mask != 0u);
}

bool D3D12TexManager::InjectDynamicIconRgbaForTest(
    std::uint64_t icon_hash,
    bool is_wide,
    const std::uint8_t* rgba,
    std::uint32_t w,
    std::uint32_t h) noexcept {
    dynamic_cache_owned_ = true;
    if (g_dynamic_cache_destroyed.load(std::memory_order_acquire)) {
        return false;
    }
    return DynamicNativeIconCache::Instance().InjectRgbaForTest(icon_hash, is_wide, rgba, w, h);
}

bool D3D12TexManager::FlushDynamicNativeIconsIfNeeded(ImDrawList* draw_list) noexcept {
    (void)draw_list;
    dynamic_cache_owned_ = true;
    if (g_dynamic_cache_destroyed.load(std::memory_order_acquire) ||
        using_external_uploader_.load(std::memory_order_acquire)) {
        return false;
    }

    // 先非阻塞推进既有退役账本与在途上传批次，确保上帧动态上传完成后即时 Published
    (void)TryRetirePendingLedger(false);
    (void)PollInFlightUpload(false);

    if (gpu_hang_detected_.load(std::memory_order_acquire) ||
        in_flight_.active ||
        !embedded_atlases_uploaded_ ||
        !HasNativeD3D12Textures()) {
        return false;
    }

    auto& cache = DynamicNativeIconCache::Instance();
    if (cache.GetCpuReadyMask() == 0u) {
        return true;
    }

    const auto s_native = static_cast<std::size_t>(HudSpriteId::NativeIconsAtlas1024);
    NativeGpuTextureSlot& ns = native_slots_[s_native];
    if (ns.d3d12_resource == nullptr || ns.mip_count == 0u) {
        return false;
    }

    HostD3D12ContextSnapshot ctx{};
    HostAllocSrvDescriptorFn alloc_fn = nullptr;
    HostFreeSrvDescriptorFn  free_fn  = nullptr;
    if (!RefreshNativeD3D12Context(ctx, alloc_fn, free_fn)) {
        return false;
    }

    void* const raw_dev  = ctx.device;
    void* const raw_q    = ctx.command_queue;
    void* const raw_heap = ctx.srv_heap;
    auto* device = static_cast<ID3D12Device*>(raw_dev);
    auto* queue  = static_cast<ID3D12CommandQueue*>(raw_q);
    if (!device || !queue || IsDeviceRemoved(device)) {
        return false;
    }

    const SrvHeapBindingIdentity cur_heap_id = CaptureCurrentHeapIdentity(raw_dev, raw_heap);
    if (!ns.heap_identity.MatchesLiveHeap(cur_heap_id)) {
        return false;
    }

    // [HIGH #2] 宿主仅换 CommandQueue（同 Device/同 Heap）时的双保险防并发采样竞态：
    // 必须证实旧队列有效并已排空后方可在新队列原位写入 COPY_DEST；
    // 若无法验证旧队列有效（返回 false），严格 fail-closed：失效公共句柄并将旧槽位停泊至退役账本，
    // 等待新队列安全重建主图集后再回放 Zone B，彻底杜绝未完成旧队列采样与 COPY_DEST 并发竞态！
    const auto raw_q_uptr = reinterpret_cast<std::uintptr_t>(raw_q);
    if (bound_queue_ptr_ != 0u && raw_q_uptr != bound_queue_ptr_) {
        const auto raw_dev_uptr  = reinterpret_cast<std::uintptr_t>(raw_dev);
        const auto raw_heap_uptr = reinterpret_cast<std::uintptr_t>(raw_heap);
        if (!VerifyDirectCommandQueue(bound_queue_ptr_, 0u, raw_dev_uptr, raw_heap_uptr)) {
            InvalidatePublicSrvHandles();
            if (!ParkUnretiredIntoPendingLedger(true)) {
                bound_queue_ptr_ = 0u;
            }
            last_upload_fail_stage_ = gpu_hang_detected_ ? "gpu_hang" : "queue_switch";
            return false;
        }
        if (!WaitForCommandQueueIdle(
                device,
                reinterpret_cast<ID3D12CommandQueue*>(bound_queue_ptr_),
                static_cast<DWORD>(blocking_wait_timeout_ms_))) {
            return false;
        }
        if (IsDeviceRemoved(device)) {
            return false;
        }
        bound_queue_ptr_ = raw_q_uptr;
    }

    const std::uint32_t target_mips = std::min<std::uint32_t>(ns.mip_count, kZoneBMaxMips);
    DynamicNativeIconCache::SlotSnapshotForUpload batch_items[kZoneBTotalSlots]{};
    std::size_t batch_count = 0u;
    const std::uint64_t batch_mask = cache.AcquireCpuReadyBatchForUpload(batch_items, batch_count);
    if (batch_mask == 0u || batch_count == 0u) {
        return true;
    }

    // 计算合并后的单份 UPLOAD 缓冲严格对齐布局（256B RowPitch, 512B Placement Offset）
    struct CopyPlanEntry {
        std::size_t   item_idx{0u};
        std::uint32_t mip{0u};
        UINT64        offset{0u};
        UINT          row_pitch{0u};
        UINT          row_bytes{0u};
        UINT          width{0u};
        UINT          height{0u};
        UINT          dst_x{0u};
        UINT          dst_y{0u};
    };
    CopyPlanEntry plan[kZoneBTotalSlots * kZoneBMaxMips]{};
    std::size_t   plan_count = 0u;
    UINT64        total_upload_bytes = 0u;

    for (std::size_t bi = 0u; bi < batch_count; ++bi) {
        const auto& item = batch_items[bi];
        for (std::uint32_t m = 0u; m < target_mips; ++m) {
            const UINT w         = item.mip_w[m];
            const UINT h         = item.mip_h[m];
            const UINT row_bytes = w * 4u;
            const UINT row_pitch = static_cast<UINT>(
                AlignUpU64(row_bytes, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT));
            const UINT64 off = AlignUpU64(total_upload_bytes, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
            total_upload_bytes = off + static_cast<UINT64>(row_pitch) * static_cast<UINT64>(h);

            CopyPlanEntry& pe = plan[plan_count++];
            pe.item_idx  = bi;
            pe.mip       = m;
            pe.offset    = off;
            pe.row_pitch = row_pitch;
            pe.row_bytes = row_bytes;
            pe.width     = w;
            pe.height    = h;
            pe.dst_x     = static_cast<UINT>(item.cell_box.x) >> m;
            pe.dst_y     = static_cast<UINT>(item.cell_box.y) >> m;
        }
    }

    if (plan_count == 0u || total_upload_bytes == 0u) {
        cache.RevertUploadingBatchToCpuReady(batch_mask);
        return false;
    }

    D3D12_HEAP_PROPERTIES upload_heap{};
    upload_heap.Type             = D3D12_HEAP_TYPE_UPLOAD;
    upload_heap.CreationNodeMask = 1u;
    upload_heap.VisibleNodeMask  = 1u;

    D3D12_RESOURCE_DESC buf_desc{};
    buf_desc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    buf_desc.Width            = total_upload_bytes;
    buf_desc.Height           = 1u;
    buf_desc.DepthOrArraySize = 1u;
    buf_desc.MipLevels        = 1u;
    buf_desc.Format           = DXGI_FORMAT_UNKNOWN;
    buf_desc.SampleDesc.Count = 1u;
    buf_desc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    ScopedComPtr<ID3D12Resource>            upload_buf{};
    ScopedComPtr<ID3D12CommandAllocator>    cmd_alloc{};
    ScopedComPtr<ID3D12GraphicsCommandList> cmd_list{};
    ScopedComPtr<ID3D12Fence>               fence{};

    if (FAILED(device->CreateCommittedResource(
            &upload_heap,
            D3D12_HEAP_FLAG_NONE,
            &buf_desc,
            D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr,
            kIidD3D12Resource,
            upload_buf.PutVoid())) ||
        !upload_buf ||
        FAILED(device->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, kIidD3D12CommandAllocator, cmd_alloc.PutVoid())) ||
        !cmd_alloc ||
        FAILED(device->CreateCommandList(
            0u, D3D12_COMMAND_LIST_TYPE_DIRECT, cmd_alloc.Get(), nullptr,
            kIidD3D12GraphicsCommandList, cmd_list.PutVoid())) ||
        !cmd_list ||
        FAILED(device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, kIidD3D12Fence, fence.PutVoid())) ||
        !fence) {
        cache.RevertUploadingBatchToCpuReady(batch_mask);
        return false;
    }

    void* mapped = nullptr;
    const D3D12_RANGE empty_read{0u, 0u};
    if (FAILED(upload_buf->Map(0u, &empty_read, &mapped)) || !mapped) {
        cache.RevertUploadingBatchToCpuReady(batch_mask);
        return false;
    }

    auto* dst_base = static_cast<std::uint8_t*>(mapped);
    for (std::size_t pi = 0u; pi < plan_count; ++pi) {
        const CopyPlanEntry& pe       = plan[pi];
        const std::uint8_t*  src_mip  = batch_items[pe.item_idx].mip_ptrs[pe.mip];
        std::uint8_t*        dst_mip  = dst_base + pe.offset;
        const UINT           pad_tail = pe.row_pitch - pe.row_bytes;
        for (UINT row = 0u; row < pe.height; ++row) {
            std::uint8_t* dst_row = dst_mip + static_cast<std::size_t>(row) * pe.row_pitch;
            std::memcpy(dst_row, src_mip + static_cast<std::size_t>(row) * pe.row_bytes, pe.row_bytes);
            if (pad_tail > 0u) {
                std::memset(dst_row + pe.row_bytes, 0, pad_tail);
            }
        }
    }
    const D3D12_RANGE written_range{0u, static_cast<SIZE_T>(total_upload_bytes)};
    upload_buf->Unmap(0u, &written_range);

    auto* target_tex = static_cast<ID3D12Resource*>(ns.d3d12_resource);

    D3D12_RESOURCE_BARRIER to_copy[kZoneBMaxMips]{};
    for (std::uint32_t m = 0u; m < target_mips; ++m) {
        to_copy[m].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        to_copy[m].Transition.pResource   = target_tex;
        to_copy[m].Transition.Subresource = m;
        to_copy[m].Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        to_copy[m].Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
    }
    cmd_list->ResourceBarrier(target_mips, to_copy);

    for (std::size_t pi = 0u; pi < plan_count; ++pi) {
        const CopyPlanEntry& pe = plan[pi];
        D3D12_TEXTURE_COPY_LOCATION src_loc{};
        src_loc.pResource                          = upload_buf.Get();
        src_loc.Type                               = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src_loc.PlacedFootprint.Offset             = pe.offset;
        src_loc.PlacedFootprint.Footprint.Format   = DXGI_FORMAT_R8G8B8A8_UNORM;
        src_loc.PlacedFootprint.Footprint.Width    = pe.width;
        src_loc.PlacedFootprint.Footprint.Height   = pe.height;
        src_loc.PlacedFootprint.Footprint.Depth    = 1u;
        src_loc.PlacedFootprint.Footprint.RowPitch = pe.row_pitch;

        D3D12_TEXTURE_COPY_LOCATION dst_loc{};
        dst_loc.pResource        = target_tex;
        dst_loc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst_loc.SubresourceIndex = pe.mip;

        const D3D12_BOX src_box{0u, 0u, 0u, pe.width, pe.height, 1u};
        cmd_list->CopyTextureRegion(&dst_loc, pe.dst_x, pe.dst_y, 0u, &src_loc, &src_box);
    }

    D3D12_RESOURCE_BARRIER to_srv[kZoneBMaxMips]{};
    for (std::uint32_t m = 0u; m < target_mips; ++m) {
        to_srv[m].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        to_srv[m].Transition.pResource   = target_tex;
        to_srv[m].Transition.Subresource = m;
        to_srv[m].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        to_srv[m].Transition.StateAfter  = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    }
    cmd_list->ResourceBarrier(target_mips, to_srv);

    if (FAILED(cmd_list->Close())) {
        cache.RevertUploadingBatchToCpuReady(batch_mask);
        return false;
    }

    ID3D12CommandList* submit_lists[1] = {cmd_list.Get()};
    queue->ExecuteCommandLists(1u, submit_lists);

    constexpr UINT64 kTargetFence = 1u;
    const bool signaled = SUCCEEDED(queue->Signal(fence.Get(), kTargetFence));
    const FenceWaitStatus fst = signaled
        ? QueryOrWaitForFenceStatus(fence.Get(), kTargetFence, 0u, device)
        : (IsDeviceRemoved(device) ? FenceWaitStatus::DeviceRemoved : FenceWaitStatus::Pending);

    if (fst == FenceWaitStatus::DeviceRemoved) {
        InvalidatePublicSrvHandles();
        return false;
    }

    if (fst != FenceWaitStatus::Completed) {
        in_flight_.device_ptr                  = reinterpret_cast<std::uintptr_t>(raw_dev);
        in_flight_.queue_ptr                   = reinterpret_cast<std::uintptr_t>(raw_q);
        in_flight_.srv_heap_ptr                = reinterpret_cast<std::uintptr_t>(raw_heap);
        in_flight_.upload_buffers[0]           = upload_buf.Detach();
        in_flight_.upload_buffer_count         = 1u;
        in_flight_.cmd_allocator               = cmd_alloc.Detach();
        in_flight_.cmd_list                    = cmd_list.Detach();
        in_flight_.fence                       = signaled ? fence.Detach() : nullptr;
        in_flight_.fence_target_value          = kTargetFence;
        in_flight_.fallback_frames_waited      = 0u;
        in_flight_.staged_count                = 0u;
        in_flight_.staged_fallback_glyph_count = 0u;
        in_flight_.staged_fallback_row_mask    = 0u;
        in_flight_.staged_dynamic_slot_mask    = batch_mask;
        in_flight_.has_staged_fallback         = false;
        MarkInFlightActive();
        return false;
    }

    PublishCompletedDynamicIcons(batch_mask);
    ++tex_epoch_;
    return true;
}

} // namespace icefeather::render
