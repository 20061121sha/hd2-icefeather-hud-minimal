#pragma once
#ifndef ICEFEATHER_HOST_PLUGIN_API_HPP_
#define ICEFEATHER_HOST_PLUGIN_API_HPP_

// ============================================================================
// Icefeather HUD Minimal — Generic Open-Source Host Plugin Interface (C++20 / C ABI)
// File: include/host_plugin_api.hpp
//
// Pure abstract plugin host contract with zero coupling to any specific loader
// implementation. Any compatible C++20/Win64 host runtime can provide these
// callbacks to drive lifecycle, settings registration, HUD rendering, and
// optional D3D12 SRV descriptor allocation.
//
// Binary ABI & Dear ImGui Layout Alignment Contract (Win64 x86_64):
//   1. Calling convention & architecture: x86_64 Windows (`HOST_CALL` = `__cdecl`),
//      8-byte pointers, 64-bit `ImTextureID`, 16-bit `ImDrawIdx`.
//   2. Dear ImGui version & struct layout: The host passing `ImDrawList*` into
//      `HostHudDrawFn` MUST be compiled against an ABI-compatible Dear ImGui
//      v1.91.8 layout with `IMGUI_USE_WCHAR32` enabled (`sizeof(ImWchar) == 4`,
//      `sizeof(ImDrawVert) == 20`, `sizeof(ImDrawCmd) == 64`,
//      `sizeof(ImDrawList) == 216`, `alignof(ImDrawList) == 8`).
//   3. Cross-DLL allocator contract: Because `ImDrawList` buffers (`VtxBuffer`,
//      `IdxBuffer`, `CmdBuffer`, stacks) may reallocate across the host/plugin
//      DLL boundary, both host and plugin MUST configure Dear ImGui's allocator
//      (`ImGui::SetAllocatorFunctions`) onto the shared Win32 process heap
//      (`GetProcessHeap()` / `HeapAlloc` / `HeapFree`).
// ============================================================================

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct ImDrawList;

#if defined(_WIN32)
#define HOST_CALL __cdecl
#if defined(__cplusplus)
#define HOST_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define HOST_PLUGIN_EXPORT __declspec(dllexport)
#endif
#else
#define HOST_CALL
#if defined(__cplusplus)
#define HOST_PLUGIN_EXPORT extern "C"
#else
#define HOST_PLUGIN_EXPORT
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum {
    HOST_PLUGIN_ABI_VERSION_V1 = 0x00010000u,
    HOST_HUD_API_VERSION_V1    = 0x00010000u,
    HOST_PLUGIN_MAX_ID_LEN     = 64,
    HOST_PLUGIN_MAX_KEY_LEN    = 96,
    HOST_PLUGIN_MAX_LABEL_LEN  = 128
};

#define HOST_PLUGIN_QUERY_SYMBOL "HostPluginQueryV1"

typedef enum HostLogLevel {
    HOST_LOG_TRACE = 0,
    HOST_LOG_DEBUG = 1,
    HOST_LOG_INFO  = 2,
    HOST_LOG_WARN  = 3,
    HOST_LOG_ERROR = 4
} HostLogLevel;

typedef enum HostSettingType {
    HOST_SETTING_BOOL   = 0,
    HOST_SETTING_FLOAT  = 1,
    HOST_SETTING_INT    = 2,
    HOST_SETTING_BUTTON = 3
} HostSettingType;

typedef void (HOST_CALL *HostButtonCallbackFn)(const char* key, void* user_data);

/* Fixed-layout POD snapshot of a registered setting entry */
typedef struct HostSettingViewV1 {
    char     mod_id[HOST_PLUGIN_MAX_ID_LEN];
    char     key[HOST_PLUGIN_MAX_KEY_LEN];
    char     label[HOST_PLUGIN_MAX_LABEL_LEN];
    int32_t  type;          /* HostSettingType */
    uint8_t  bool_val;
    uint8_t  bool_default;
    uint16_t reserved0;
    float    float_val;
    float    float_default;
    float    float_min;
    float    float_max;
    int32_t  int_val;
    int32_t  int_default;
    int32_t  int_min;
    int32_t  int_max;
    uint64_t trigger_count;
    uint64_t revision;
} HostSettingViewV1;

/* ============================================================================
 * Generic HUD Overlay Draw Callback Contract
 * ============================================================================ */

/* Lightweight pre-frame probe: return false when nothing is visible so the host
 * can skip ImGui frame construction and command submission (0.000 ms idle cost). */
typedef bool (HOST_CALL *HostHudHasWorkFn)(void* user_data);

/* Render-thread HUD draw callback receiving a fullscreen ImDrawList*. */
typedef void (HOST_CALL *HostHudDrawFn)(
    struct ImDrawList* draw_list,
    float viewport_width,
    float viewport_height,
    float dt_sec,
    void* user_data);

typedef struct HostHudCallbackDescV1 {
    uint32_t         abi_version; /* HOST_HUD_API_VERSION_V1 */
    const char*      plugin_id;   /* Unique ASCII identifier */
    HostHudHasWorkFn has_work_fn; /* Optional; if NULL, assumed true */
    HostHudDrawFn    draw_fn;     /* Required */
    void*            user_data;
    int32_t          z_order;     /* Lower draws first */
} HostHudCallbackDescV1;

typedef uint64_t (HOST_CALL *HostRegisterHudCallbackFn)(const HostHudCallbackDescV1* desc);
typedef bool     (HOST_CALL *HostUnregisterHudCallbackFn)(uint64_t handle);
typedef bool     (HOST_CALL *HostIsOverlayMenuVisibleFn)(void);

/* ============================================================================
 * Generic D3D12 Context & SRV Allocator Provider Contract
 * ============================================================================ */

typedef struct HostD3D12ContextSnapshot {
    void*    device;               /* ID3D12Device* */
    void*    command_queue;        /* ID3D12CommandQueue* (DIRECT) */
    void*    srv_heap;             /* ID3D12DescriptorHeap* (CBV_SRV_UAV, SHADER_VISIBLE) */
    void*    srv_user_ctx;         /* Opaque context forwarded to alloc_srv_fn / free_srv_fn */
    uint64_t heap_generation;      /* Optional monotonic counter incremented on heap rebuild */
    size_t   free_srv_slots;       /* Remaining allocatable SRV descriptors (if known) */
    bool     free_srv_slots_known; /* True when free_srv_slots is authoritative */
    bool     dx12_ready;           /* True when host D3D12 pipeline is ready for uploads */
} HostD3D12ContextSnapshot;

typedef bool (HOST_CALL *HostQueryD3D12ContextFn)(
    HostD3D12ContextSnapshot* out_ctx,
    void* user_ctx);

typedef bool (HOST_CALL *HostAllocSrvDescriptorFn)(
    void* srv_user_ctx,
    uint64_t* out_cpu_ptr,
    uint64_t* out_gpu_ptr);

typedef void (HOST_CALL *HostFreeSrvDescriptorFn)(
    void* srv_user_ctx,
    uint64_t cpu_ptr,
    uint64_t gpu_ptr);

typedef struct HostD3D12ContextProvider {
    HostQueryD3D12ContextFn  query_context_fn;
    HostAllocSrvDescriptorFn alloc_srv_fn;
    HostFreeSrvDescriptorFn  free_srv_fn;
    void*                    user_ctx;
} HostD3D12ContextProvider;

/* ============================================================================
 * Generic Host API Table & Plugin Exports Descriptor
 * ============================================================================ */

typedef struct HostPluginApiV1 {
    uint32_t abi_version;
    uint32_t struct_size;

    /* Module lookup */
    uintptr_t (HOST_CALL *GetModuleBase)(const char* module_name);
    size_t    (HOST_CALL *GetModuleSize)(const char* module_name);

    /* Host-owned buffer allocator for cross-CRT hot-reload state handoff */
    void* (HOST_CALL *AllocStateBuffer)(size_t size);
    void  (HOST_CALL *FreeStateBuffer)(void* ptr);

    /* Structured logging */
    void (HOST_CALL *Log)(HostLogLevel level, const char* source, const char* message);
    void (HOST_CALL *LogFmt)(HostLogLevel level, const char* source, const char* fmt, ...);

    /* Native settings UI registration */
    bool (HOST_CALL *RegisterBoolSetting)(
        const char* mod_id,
        const char* key,
        const char* label,
        bool default_val,
        bool* bound_ptr);

    bool (HOST_CALL *RegisterFloatSetting)(
        const char* mod_id,
        const char* key,
        const char* label,
        float default_val,
        float min_val,
        float max_val,
        float* bound_ptr);

    bool (HOST_CALL *RegisterIntSetting)(
        const char* mod_id,
        const char* key,
        const char* label,
        int32_t default_val,
        int32_t min_val,
        int32_t max_val,
        int32_t* bound_ptr);

    bool (HOST_CALL *RegisterButtonAction)(
        const char* mod_id,
        const char* key,
        const char* label,
        HostButtonCallbackFn callback,
        void* user_data);

    /* Shared settings query & mutation */
    bool   (HOST_CALL *GetBoolSetting)(const char* key, bool* out_val);
    bool   (HOST_CALL *SetBoolSetting)(const char* key, bool val);
    bool   (HOST_CALL *GetFloatSetting)(const char* key, float* out_val);
    bool   (HOST_CALL *SetFloatSetting)(const char* key, float val);
    bool   (HOST_CALL *GetIntSetting)(const char* key, int32_t* out_val);
    bool   (HOST_CALL *SetIntSetting)(const char* key, int32_t val);
    bool   (HOST_CALL *TriggerButtonAction)(const char* key);
    size_t (HOST_CALL *GetSettingCount)(void);
    bool   (HOST_CALL *GetSettingByIndex)(size_t index, HostSettingViewV1* out_view);

    /* Optional abstract HUD overlay & D3D12 context bridge (NULL when headless) */
    HostRegisterHudCallbackFn   RegisterHudCallback;
    HostUnregisterHudCallbackFn UnregisterHudCallback;
    HostIsOverlayMenuVisibleFn  IsOverlayMenuVisible;
    HostD3D12ContextProvider    d3d12_provider;
} HostPluginApiV1;

typedef struct HostPluginExportsV1 {
    uint32_t    abi_version;
    uint32_t    struct_size;
    const char* plugin_id;
    const char* plugin_name;
    const char* plugin_version;
    const char* plugin_author;

    /* Lifecycle & hot-reload callbacks */
    bool (HOST_CALL *OnPluginLoad)(const HostPluginApiV1* host);
    void (HOST_CALL *OnPluginUnload)(void);
    void (HOST_CALL *OnFrameTick)(double dt);
    bool (HOST_CALL *OnHotReloadSave)(void** state, size_t* len);
    bool (HOST_CALL *OnHotReloadRestore)(const void* state, size_t len);
    void (HOST_CALL *OnHotReloadFree)(void* state);
} HostPluginExportsV1;

typedef const HostPluginExportsV1* (HOST_CALL *HostPluginQueryV1Fn)(const HostPluginApiV1* host);

#ifdef __cplusplus
} /* extern "C" */

namespace host_api {

class HostView {
public:
    explicit constexpr HostView(const HostPluginApiV1* api = nullptr) noexcept : api_(api) {}

    [[nodiscard]] constexpr bool valid() const noexcept {
        return api_ != nullptr && api_->abi_version == HOST_PLUGIN_ABI_VERSION_V1;
    }

    [[nodiscard]] constexpr const HostPluginApiV1* raw() const noexcept { return api_; }

    void info(const char* src, const char* msg) const noexcept {
        if (api_ && api_->Log) api_->Log(HOST_LOG_INFO, src, msg);
    }

    void warn(const char* src, const char* msg) const noexcept {
        if (api_ && api_->Log) api_->Log(HOST_LOG_WARN, src, msg);
    }

    void error(const char* src, const char* msg) const noexcept {
        if (api_ && api_->Log) api_->Log(HOST_LOG_ERROR, src, msg);
    }

    [[nodiscard]] uintptr_t module_base(const char* name = nullptr) const noexcept {
        return (api_ && api_->GetModuleBase) ? api_->GetModuleBase(name) : 0;
    }

private:
    const HostPluginApiV1* api_;
};

} // namespace host_api
#endif /* __cplusplus */

#endif /* ICEFEATHER_HOST_PLUGIN_API_HPP_ */
