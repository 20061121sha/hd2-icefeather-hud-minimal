#pragma once
#ifndef ICEFEATHER_CORE_SAFE_MEM_HPP_
#define ICEFEATHER_CORE_SAFE_MEM_HPP_

// ============================================================================
// 冰羽绫纱整合包 (C++20 原生极速版 - Build b26568081)
// 文件: src/core/safe_mem.hpp
// 职责:
//   1. 零外部 .lib 链接依赖的内存安全访问底座（兼容 Clang/Zig 与 MSVC x64）。
//   2. 支持可选外部内存保护后端注入（双槽无锁 RCU 热切换）；默认内置纯 Win32 保护：
//        - Canonical x64 用户态虚拟地址区间与整数溢出校验；
//        - Windows 内核态安全拷贝 ReadProcessMemory / MSVC SEH 保护封装；
//        - VirtualQuery 可执行页验证 + 作用域引用计数 VEH 上下文恢复（SafeCallVoid），
//      确保传入任意非法野指针（0x0, 0xDEAD, 0xFFFFFFFFFFFFFFFF 等）100% 返回 false
//      并自动清零输出缓冲区，绝不引发进程崩溃，且支持热重载 FreeLibrary 零句柄残留。
//   3. 提供目标引擎模块基址与 PE TimeDateStamp 版本锁 VerifyGameDllBuild()，
//      精确校验 Build b26568081 时间戳 (0x6AF322C1)，版本不匹配时锁死禁止解引用 RVA。
// ============================================================================

#if !defined(_WIN64) && !defined(__x86_64__) && !defined(_M_X64)
#error "safe_mem.hpp 仅支持 64 位 Windows (x86_64) 编译目标。"
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#if defined(_MSC_VER)
#include <intrin.h>
#endif

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <initializer_list>
#include <type_traits>

#if defined(_MSC_VER)
#define IF_SAFE_FORCEINLINE __forceinline
#define IF_SAFE_NOINLINE    __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#define IF_SAFE_FORCEINLINE inline __attribute__((always_inline))
#define IF_SAFE_NOINLINE    __attribute__((noinline))
#else
#define IF_SAFE_FORCEINLINE inline
#define IF_SAFE_NOINLINE
#endif

namespace icefeather::safe_mem {

// ============================================================================
// 1. 核心常量与可选外部内存保护器函数指针签名
// ============================================================================

// 目标游戏构建 Build b26568081 PE TimeDateStamp 版本锁常量
inline constexpr std::uint32_t kExpectedGameDllTimestamp = 0x6AF322C1u;
inline constexpr std::uint32_t kExpectedGameBuildNumber  = 26568081u;

// Windows x64 标准用户态有效虚拟地址上下界（剔除低 64KB 空指针保护区与内核高地址空间）
inline constexpr std::uintptr_t kMinCanonicalUserAddr = 0x0000000000010000ULL;
inline constexpr std::uintptr_t kMaxCanonicalUserAddr = 0x00007FFFFFFFEFFFULL;

using SafeVoidCallbackFn = void(__cdecl*)(void* user_ctx);
using SafeU64CallbackFn  = std::uint64_t(__cdecl*)(void* user_ctx);

using PfnMemoryGuardIsActive       = bool(__cdecl*)(void);
using PfnMemoryGuardSafeReadMemory = bool(__cdecl*)(const void* src, void* dst, std::size_t size);
using PfnMemoryGuardSafeReadPtr    = bool(__cdecl*)(const void* addr, std::uintptr_t* out_ptr);
using PfnMemoryGuardSafeWriteMem   = bool(__cdecl*)(void* dst, const void* src, std::size_t size, bool unprotect_readonly);
using PfnMemoryGuardSafeCallVoid   = bool(__cdecl*)(SafeVoidCallbackFn fn, void* user_ctx, const char* caller_tag);
using PfnMemoryGuardSafeCallU64    = std::uint64_t(__cdecl*)(SafeU64CallbackFn fn, void* user_ctx, std::uint64_t fallback_val, const char* caller_tag);

struct ExternalMemoryGuardV1 {
    PfnMemoryGuardIsActive       is_active{nullptr};
    PfnMemoryGuardSafeReadMemory safe_read_memory{nullptr};
    PfnMemoryGuardSafeReadPtr    safe_read_ptr{nullptr};
    PfnMemoryGuardSafeWriteMem   safe_write_memory{nullptr};
    PfnMemoryGuardSafeCallVoid   safe_call_void{nullptr};
    PfnMemoryGuardSafeCallU64    safe_call_u64{nullptr};
};

namespace detail {

struct MemoryGuardSlot {
    mutable std::atomic<std::uint32_t> in_flight{0u};
    HMODULE                            module_handle{nullptr};
    PfnMemoryGuardIsActive             is_active{nullptr};
    PfnMemoryGuardSafeReadMemory       safe_read_memory{nullptr};
    PfnMemoryGuardSafeReadPtr          safe_read_ptr{nullptr};
    PfnMemoryGuardSafeWriteMem         safe_write_memory{nullptr};
    PfnMemoryGuardSafeCallVoid         safe_call_void{nullptr};
    PfnMemoryGuardSafeCallU64          safe_call_u64{nullptr};
};

// 双槽无锁 RCU 风格外部内存保护注册表：
//   - 读路径经 ScopedMemoryGuardPin (seq_cst 双向复核 + in_flight 计数) 零锁受保护调用；
//   - 写路径 (显式注入 / ShutdownMemoryGuard) 经 writer_lock 串行化切换活跃槽位，
//     待旧槽 in_flight 归零后再清理旧槽引用，彻底杜绝并发卸载竞态！
struct MemoryGuardRegistry {
    MemoryGuardSlot  slots[2]{};
    std::atomic<int> active_slot{-1}; // -1=未绑定/使用内置Win32保护, 0/1=当前活跃槽索引
    std::atomic<int> init_state{2};   // 默认直接走内置 Win32 保护，按需通过 BindExternalMemoryGuard 显式注入
    std::atomic_flag writer_lock = ATOMIC_FLAG_INIT;
};

inline MemoryGuardRegistry& GetMemoryGuardRegistry() noexcept {
    static MemoryGuardRegistry s_reg{};
    return s_reg;
}

class ScopedMemoryGuardWriterLock {
public:
    explicit ScopedMemoryGuardWriterLock(MemoryGuardRegistry& reg) noexcept : reg_(reg) {
        while (reg_.writer_lock.test_and_set(std::memory_order_acquire)) {
            ::Sleep(0);
        }
    }
    ~ScopedMemoryGuardWriterLock() noexcept {
        reg_.writer_lock.clear(std::memory_order_release);
    }
    ScopedMemoryGuardWriterLock(const ScopedMemoryGuardWriterLock&) = delete;
    ScopedMemoryGuardWriterLock& operator=(const ScopedMemoryGuardWriterLock&) = delete;

private:
    MemoryGuardRegistry& reg_;
};

// 线程局部批处理固定状态（零动态初始化，驻留原生 .tls 段，不引入 libwinpthread）
struct MemoryGuardBatchTls {
    const MemoryGuardSlot* tl_batch_slot{nullptr};
    std::uint32_t          tl_batch_depth{0u};
};

inline MemoryGuardBatchTls& GetMemoryGuardBatchTls() noexcept {
    static thread_local MemoryGuardBatchTls s_tls{};
    return s_tls;
}

// 执行一次真实 Dekker seq_cst 握手并 +1 in_flight；未绑定时返回 nullptr
[[nodiscard]] inline const MemoryGuardSlot* AcquireDekkerPinRaw() noexcept {
    auto& reg = GetMemoryGuardRegistry();
    for (int attempt = 0; attempt < 8; ++attempt) {
        const int idx = reg.active_slot.load(std::memory_order_seq_cst);
        if (idx < 0 || idx > 1) {
            return nullptr;
        }
        MemoryGuardSlot& cand = reg.slots[idx];
        cand.in_flight.fetch_add(1u, std::memory_order_seq_cst);
        if (reg.active_slot.load(std::memory_order_seq_cst) == idx) {
            return &cand;
        }
        cand.in_flight.fetch_sub(1u, std::memory_order_seq_cst);
    }
    return nullptr;
}

inline void ReleaseDekkerPinRaw(const MemoryGuardSlot* slot) noexcept {
    if (slot != nullptr) {
        slot->in_flight.fetch_sub(1u, std::memory_order_seq_cst);
    }
}

// 防止 SafeCallVoid/SafeCallU64 内回调构造嵌套 ScopedMemoryGuardBatchPin 后因 SEH/VEH 硬件异常回卷跳过析构而泄漏 depth/in_flight
class ScopedBatchDepthCheckpoint {
public:
    ScopedBatchDepthCheckpoint() noexcept
        : saved_depth_(GetMemoryGuardBatchTls().tl_batch_depth) {}
    ~ScopedBatchDepthCheckpoint() noexcept {
        auto& tls = GetMemoryGuardBatchTls();
        if (tls.tl_batch_depth > saved_depth_) {
            tls.tl_batch_depth = saved_depth_;
            if (saved_depth_ == 0u && tls.tl_batch_slot != nullptr) {
                const MemoryGuardSlot* leaked = tls.tl_batch_slot;
                tls.tl_batch_slot = nullptr;
                ReleaseDekkerPinRaw(leaked);
            }
        }
    }
    ScopedBatchDepthCheckpoint(const ScopedBatchDepthCheckpoint&) = delete;
    ScopedBatchDepthCheckpoint& operator=(const ScopedBatchDepthCheckpoint&) = delete;

private:
    std::uint32_t saved_depth_{0u};
};

// 读路径 RAII 槽位固定守卫（处于 ScopedMemoryGuardBatchPin 批处理内零原子复用 tl_batch_slot；
// 否则执行 Dekker seq_cst 握手：调用期间保证对应回调槽绝不被并发清理）
class ScopedMemoryGuardPin {
public:
    ScopedMemoryGuardPin() noexcept {
        const auto& tls = GetMemoryGuardBatchTls();
        if (tls.tl_batch_depth > 0u) {
            slot_     = tls.tl_batch_slot;
            owns_pin_ = false;
            return;
        }
        slot_     = AcquireDekkerPinRaw();
        owns_pin_ = (slot_ != nullptr);
    }
    ~ScopedMemoryGuardPin() noexcept {
        if (owns_pin_ && slot_ != nullptr) {
            ReleaseDekkerPinRaw(slot_);
        }
        slot_     = nullptr;
        owns_pin_ = false;
    }
    ScopedMemoryGuardPin(const ScopedMemoryGuardPin&) = delete;
    ScopedMemoryGuardPin& operator=(const ScopedMemoryGuardPin&) = delete;

    [[nodiscard]] const MemoryGuardSlot* get() const noexcept { return slot_; }
    [[nodiscard]] bool owns_pin() const noexcept { return owns_pin_; }

private:
    const MemoryGuardSlot* slot_{nullptr};
    bool                   owns_pin_{false};
};

inline void DrainSlotInFlight(MemoryGuardSlot& slot) noexcept {
    while (slot.in_flight.load(std::memory_order_seq_cst) != 0u) {
        ::Sleep(0);
    }
}

inline void ClearAndReleaseSlot(MemoryGuardSlot& slot) noexcept {
    HMODULE old_mod        = slot.module_handle;
    slot.module_handle     = nullptr;
    slot.is_active         = nullptr;
    slot.safe_read_memory  = nullptr;
    slot.safe_read_ptr     = nullptr;
    slot.safe_write_memory = nullptr;
    slot.safe_call_void    = nullptr;
    slot.safe_call_u64     = nullptr;
    if (old_mod != nullptr) {
        (void)::FreeLibrary(old_mod);
    }
}

inline void BindExternalMemoryGuardImpl(const ExternalMemoryGuardV1* ext) noexcept {
    auto& tls = GetMemoryGuardBatchTls();
    if (tls.tl_batch_depth > 0u && tls.tl_batch_slot != nullptr) {
        const MemoryGuardSlot* held = tls.tl_batch_slot;
        tls.tl_batch_slot = nullptr;
        ReleaseDekkerPinRaw(held);
    }

    {
        auto& reg = GetMemoryGuardRegistry();
        ScopedMemoryGuardWriterLock lock(reg);

        const int old_idx  = reg.active_slot.load(std::memory_order_seq_cst);
        const int next_idx = (old_idx == 0) ? 1 : 0;

        if (ext != nullptr && ext->safe_read_memory != nullptr) {
            MemoryGuardSlot& dst = reg.slots[next_idx];
            DrainSlotInFlight(dst);
            ClearAndReleaseSlot(dst);
            dst.module_handle     = nullptr;
            dst.is_active         = ext->is_active;
            dst.safe_read_memory  = ext->safe_read_memory;
            dst.safe_read_ptr     = ext->safe_read_ptr;
            dst.safe_write_memory = ext->safe_write_memory;
            dst.safe_call_void    = ext->safe_call_void;
            dst.safe_call_u64     = ext->safe_call_u64;
            reg.active_slot.store(next_idx, std::memory_order_seq_cst);
        } else {
            reg.active_slot.store(-1, std::memory_order_seq_cst);
        }

        if (old_idx == 0 || old_idx == 1) {
            DrainSlotInFlight(reg.slots[old_idx]);
            ClearAndReleaseSlot(reg.slots[old_idx]);
        }

        reg.init_state.store(2, std::memory_order_release);
    }

    if (tls.tl_batch_depth > 0u) {
        tls.tl_batch_slot = AcquireDekkerPinRaw();
    }
}

inline void ShutdownMemoryGuardImpl() noexcept {
    auto& tls = GetMemoryGuardBatchTls();
    if (tls.tl_batch_depth > 0u && tls.tl_batch_slot != nullptr) {
        const MemoryGuardSlot* held = tls.tl_batch_slot;
        tls.tl_batch_slot = nullptr;
        ReleaseDekkerPinRaw(held);
    }

    auto& reg = GetMemoryGuardRegistry();
    ScopedMemoryGuardWriterLock lock(reg);

    const int old_idx = reg.active_slot.load(std::memory_order_seq_cst);
    reg.active_slot.store(-1, std::memory_order_seq_cst);

    if (old_idx == 0 || old_idx == 1) {
        DrainSlotInFlight(reg.slots[old_idx]);
        ClearAndReleaseSlot(reg.slots[old_idx]);
    }
    const int other_idx = (old_idx == 0) ? 1 : 0;
    DrainSlotInFlight(reg.slots[other_idx]);
    ClearAndReleaseSlot(reg.slots[other_idx]);

    reg.init_state.store(2, std::memory_order_release);
}

// ============================================================================
// 2. Clang/Zig 非 MSVC 环境下的作用域 VEH 安全调用保护器（零 FreeLibrary 残留）
// ============================================================================
#if !defined(_MSC_VER)

struct SafeCallFrame {
    volatile bool      active{false};
    volatile bool      faulted{false};
    SafeVoidCallbackFn pending_void_fn{nullptr};
    SafeU64CallbackFn  pending_u64_fn{nullptr};
    void*              pending_user_ctx{nullptr};
    SafeCallFrame*     prev{nullptr};
    CONTEXT            saved_ctx{};
};

inline SafeCallFrame*& GetSafeCallTop() noexcept {
    static thread_local SafeCallFrame* s_top{nullptr};
    return s_top;
}

class ScopedSafeCallFrameGuard {
public:
    explicit ScopedSafeCallFrameGuard(SafeCallFrame& frame) noexcept
        : prev_(GetSafeCallTop()) {
        frame.prev       = prev_;
        GetSafeCallTop() = &frame;
    }
    ~ScopedSafeCallFrameGuard() noexcept {
        GetSafeCallTop() = prev_;
    }
    ScopedSafeCallFrameGuard(const ScopedSafeCallFrameGuard&) = delete;
    ScopedSafeCallFrameGuard& operator=(const ScopedSafeCallFrameGuard&) = delete;

private:
    SafeCallFrame* prev_{nullptr};
};

inline bool IsRecoverableHardwareException(DWORD code) noexcept {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION:
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
        case EXCEPTION_DATATYPE_MISALIGNMENT:
        case EXCEPTION_FLT_DENORMAL_OPERAND:
        case EXCEPTION_FLT_DIVIDE_BY_ZERO:
        case EXCEPTION_FLT_INEXACT_RESULT:
        case EXCEPTION_FLT_INVALID_OPERATION:
        case EXCEPTION_FLT_OVERFLOW:
        case EXCEPTION_FLT_STACK_CHECK:
        case EXCEPTION_FLT_UNDERFLOW:
        case EXCEPTION_ILLEGAL_INSTRUCTION:
        case EXCEPTION_IN_PAGE_ERROR:
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
        case EXCEPTION_INT_OVERFLOW:
        case EXCEPTION_PRIV_INSTRUCTION:
            return true;
        default:
            return false;
    }
}

inline LONG CALLBACK SafeCallScopedVehHandler(PEXCEPTION_POINTERS info) noexcept {
    if (info == nullptr || info->ExceptionRecord == nullptr || info->ContextRecord == nullptr) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    SafeCallFrame* top = GetSafeCallTop();
    if (top == nullptr || !top->active) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    if (!IsRecoverableHardwareException(code)) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    top->active  = false;
    top->faulted = true;
    *info->ContextRecord = top->saved_ctx;
    return EXCEPTION_CONTINUE_EXECUTION;
}

// 作用域内按需注册 VEH，退出作用域立即注销，彻底杜绝卸载 DLL 后残留悬空回调（嵌套调用复用最外层注册）
class ScopedVehRegistration {
public:
    explicit ScopedVehRegistration(bool register_now = true) noexcept : enabled_(register_now) {
        if (enabled_) {
            handle_ = ::AddVectoredExceptionHandler(1u, &SafeCallScopedVehHandler);
        }
    }
    ~ScopedVehRegistration() noexcept {
        if (handle_ != nullptr) {
            ::RemoveVectoredExceptionHandler(handle_);
            handle_ = nullptr;
        }
    }
    ScopedVehRegistration(const ScopedVehRegistration&) = delete;
    ScopedVehRegistration& operator=(const ScopedVehRegistration&) = delete;
    [[nodiscard]] bool valid() const noexcept { return !enabled_ || handle_ != nullptr; }

private:
    PVOID handle_{nullptr};
    bool  enabled_{true};
};

IF_SAFE_NOINLINE inline bool VehGuardedCallVoid(SafeVoidCallbackFn fn, void* user_ctx) noexcept {
    const bool need_veh = (GetSafeCallTop() == nullptr);
    ScopedVehRegistration veh_guard{need_veh};
    if (!veh_guard.valid()) {
        return false;
    }

    SafeCallFrame frame{};
    frame.faulted          = false;
    frame.pending_void_fn  = fn;
    frame.pending_user_ctx = user_ctx;
    ScopedSafeCallFrameGuard frame_guard(frame);

    ::RtlCaptureContext(&frame.saved_ctx);
    #if defined(__GNUC__) || defined(__clang__)
    asm volatile("" ::: "memory");
    #endif

    if (frame.faulted) {
        frame.active = false;
        return false;
    }

    frame.active = true;
    frame.pending_void_fn(frame.pending_user_ctx);
    frame.active = false;
    return !frame.faulted;
}

IF_SAFE_NOINLINE inline std::uint64_t VehGuardedCallU64(
    SafeU64CallbackFn fn,
    void* user_ctx,
    std::uint64_t fallback_val) noexcept {
    const bool need_veh = (GetSafeCallTop() == nullptr);
    ScopedVehRegistration veh_guard{need_veh};
    if (!veh_guard.valid()) {
        return fallback_val;
    }

    SafeCallFrame frame{};
    frame.faulted          = false;
    frame.pending_u64_fn   = fn;
    frame.pending_user_ctx = user_ctx;
    ScopedSafeCallFrameGuard frame_guard(frame);

    ::RtlCaptureContext(&frame.saved_ctx);
    #if defined(__GNUC__) || defined(__clang__)
    asm volatile("" ::: "memory");
    #endif

    if (frame.faulted) {
        frame.active = false;
        return fallback_val;
    }

    frame.active = true;
    const std::uint64_t res = frame.pending_u64_fn(frame.pending_user_ctx);
    frame.active = false;
    return frame.faulted ? fallback_val : res;
}

#else // defined(_MSC_VER)

IF_SAFE_NOINLINE inline bool MsvcSehCallVoid(SafeVoidCallbackFn fn, void* user_ctx) noexcept {
    __try {
        fn(user_ctx);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

IF_SAFE_NOINLINE inline std::uint64_t MsvcSehCallU64(
    SafeU64CallbackFn fn,
    void* user_ctx,
    std::uint64_t fallback_val) noexcept {
    __try {
        return fn(user_ctx);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return fallback_val;
    }
}

IF_SAFE_NOINLINE inline bool MsvcSehCopyMemory(const void* src, void* dst, std::size_t size) noexcept {
    __try {
        std::memcpy(dst, src, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        std::memset(dst, 0, size);
        return false;
    }
}

IF_SAFE_NOINLINE inline bool MsvcSehWriteMemory(void* dst, const void* src, std::size_t size) noexcept {
    __try {
        std::memcpy(dst, src, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

#endif // _MSC_VER

// 仅在一次性缓存初始化期间核验 [start, end) 全部已提交页具备可执行权限且非保护页
inline bool VerifyRangeExecutableByVirtualQuery(std::uintptr_t start, std::uintptr_t end) noexcept {
    if (start < kMinCanonicalUserAddr || end <= start || (end - 1u) > kMaxCanonicalUserAddr) {
        return false;
    }
    constexpr DWORD kExecMask =
        PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;

    std::uintptr_t cursor = start;
    for (std::size_t step = 0u; step < 32u && cursor < end; ++step) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (::VirtualQuery(reinterpret_cast<LPCVOID>(cursor), &mbi, sizeof(mbi)) != sizeof(mbi)) {
            return false;
        }
        if (mbi.State != MEM_COMMIT) {
            return false;
        }
        if ((mbi.Protect & kExecMask) == 0u || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0u) {
            return false;
        }
        const auto region_base = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        const auto region_end  = region_base + mbi.RegionSize;
        if (cursor < region_base || region_end <= cursor) {
            return false;
        }
        cursor = region_end;
    }
    return cursor >= end;
}

struct SelfExecRange {
    std::uintptr_t start{0u};
    std::uintptr_t end{0u}; // 半开区间 [start, end)
};

// 本模块不可变只读可执行代码段（如 .text）一次性无锁缓存（驻留本模块 .bss，热重载重新加载时自动归零重建）
struct SelfExecCache {
    static constexpr std::size_t kMaxRanges = 4u;
    SelfExecRange    ranges[kMaxRanges]{};
    std::size_t      count{0u};
    std::uintptr_t   module_base{0u};
    std::uintptr_t   module_end{0u};
    std::atomic<int> state{0}; // 0=未初始化, 1=初始化中, 2=已发布
};

inline SelfExecCache& GetSelfExecCache() noexcept {
    static SelfExecCache s_cache{};
    return s_cache;
}

inline void PopulateSelfExecCache(SelfExecCache& cache) noexcept {
    static const std::uint8_t kSelfModuleAnchor = 0u;
    HMODULE self_mod = nullptr;
    if (::GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&kSelfModuleAnchor),
            &self_mod) == FALSE || self_mod == nullptr) {
        return;
    }

    const auto base = reinterpret_cast<std::uintptr_t>(self_mod);
    if (base < kMinCanonicalUserAddr || base > kMaxCanonicalUserAddr) {
        return;
    }

    // 单次核验本模块 PE 头虚拟页可读，防止异常映射场景读越界
    MEMORY_BASIC_INFORMATION hdr_mbi{};
    if (::VirtualQuery(reinterpret_cast<LPCVOID>(base), &hdr_mbi, sizeof(hdr_mbi)) != sizeof(hdr_mbi) ||
        hdr_mbi.State != MEM_COMMIT ||
        (hdr_mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0u) {
        return;
    }
    constexpr DWORD kHdrReadMask =
        PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
        PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if ((hdr_mbi.Protect & kHdrReadMask) == 0u) {
        return;
    }
    const auto hdr_region_base = reinterpret_cast<std::uintptr_t>(hdr_mbi.BaseAddress);
    const auto hdr_region_end  = hdr_region_base + hdr_mbi.RegionSize;
    if (base < hdr_region_base || hdr_region_end <= base ||
        (hdr_region_end - base) < sizeof(IMAGE_DOS_HEADER)) {
        return;
    }

    IMAGE_DOS_HEADER dos{};
    std::memcpy(&dos, reinterpret_cast<const void*>(base), sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 || dos.e_lfanew > 0x100000) {
        return;
    }

    const auto lfanew = static_cast<std::size_t>(dos.e_lfanew);
    if (lfanew > (hdr_region_end - base) ||
        (hdr_region_end - (base + lfanew)) < sizeof(IMAGE_NT_HEADERS64)) {
        return;
    }

    IMAGE_NT_HEADERS64 nt{};
    std::memcpy(&nt, reinterpret_cast<const void*>(base + lfanew), sizeof(nt));
    if (nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return;
    }

    const std::size_t size_of_image   = nt.OptionalHeader.SizeOfImage;
    const std::size_t size_of_headers = nt.OptionalHeader.SizeOfHeaders;
    if (size_of_image == 0u || size_of_image <= size_of_headers ||
        size_of_image > (kMaxCanonicalUserAddr - base)) {
        return;
    }

    const std::uintptr_t image_end = base + size_of_image;
    cache.module_base = base;
    cache.module_end  = image_end;

    auto try_add_range = [&](std::uintptr_t start, std::uintptr_t end) noexcept {
        if (cache.count >= SelfExecCache::kMaxRanges || end <= start) {
            return;
        }
        if (start < base || end > image_end) {
            return;
        }
        if (!VerifyRangeExecutableByVirtualQuery(start, end)) {
            return;
        }
        cache.ranges[cache.count++] = SelfExecRange{start, end};
    };

    // 优先收集最多 4 个不可变只读可执行节（如 .text；排除可写及可丢弃节，保证数据页绝不误判）
    const std::size_t sec_table_off =
        lfanew + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader;
    const std::size_t num_sections = nt.FileHeader.NumberOfSections;
    if (num_sections > 0u &&
        num_sections <= 128u &&
        sec_table_off <= (hdr_region_end - base) &&
        num_sections <= (hdr_region_end - (base + sec_table_off)) / sizeof(IMAGE_SECTION_HEADER)) {
        const std::uintptr_t sec_base = base + sec_table_off;
        for (std::size_t i = 0u; i < num_sections && cache.count < SelfExecCache::kMaxRanges; ++i) {
            IMAGE_SECTION_HEADER sec{};
            std::memcpy(
                &sec,
                reinterpret_cast<const void*>(sec_base + i * sizeof(IMAGE_SECTION_HEADER)),
                sizeof(sec));
            constexpr DWORD kSkipChars = IMAGE_SCN_MEM_WRITE | IMAGE_SCN_MEM_DISCARDABLE;
            if ((sec.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0u ||
                (sec.Characteristics & kSkipChars) != 0u) {
                continue;
            }
            const std::size_t va = sec.VirtualAddress;
            const std::size_t raw_sz = (sec.Misc.VirtualSize != 0u)
                ? static_cast<std::size_t>(sec.Misc.VirtualSize)
                : static_cast<std::size_t>(sec.SizeOfRawData);
            if (va == 0u || raw_sz == 0u || va >= size_of_image) {
                continue;
            }
            const std::size_t clamped_sz = (raw_sz <= (size_of_image - va)) ? raw_sz : (size_of_image - va);
            try_add_range(base + va, base + va + clamped_sz);
        }
    }

    // 兜底：若未匹配到只读可执行节，回退尝试 OptionalHeader.BaseOfCode..BaseOfCode+SizeOfCode
    if (cache.count == 0u) {
        const std::size_t code_va = nt.OptionalHeader.BaseOfCode;
        const std::size_t code_sz = nt.OptionalHeader.SizeOfCode;
        if (code_va != 0u && code_sz != 0u && code_va < size_of_image) {
            const std::size_t clamped_sz =
                (code_sz <= (size_of_image - code_va)) ? code_sz : (size_of_image - code_va);
            try_add_range(base + code_va, base + code_va + clamped_sz);
        }
    }
}

// 零系统调用快速判定 addr 是否命中本模块自身缓存的不可变可执行代码段（如 .text）
[[nodiscard]] inline bool IsSelfModuleExecutableAddress(std::uintptr_t addr) noexcept {
    if (addr < kMinCanonicalUserAddr || addr > kMaxCanonicalUserAddr) {
        return false;
    }
    auto& cache = GetSelfExecCache();
    int st = cache.state.load(std::memory_order_acquire);
    if (st == 0) {
        int expected = 0;
        if (cache.state.compare_exchange_strong(
                expected, 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
            PopulateSelfExecCache(cache);
            cache.state.store(2, std::memory_order_release);
            st = 2;
        } else {
            st = expected;
        }
    }
    if (st != 2) {
        return false;
    }
    const std::size_t count = cache.count;
    for (std::size_t i = 0u; i < count; ++i) {
        if (addr >= cache.ranges[i].start && addr < cache.ranges[i].end) {
            return true;
        }
    }
    return false;
}

// 检查目标函数地址是否位于已提交且具备可执行权限的内存页（本模块 .text 零系统调用直出，模块外地址回退 VirtualQuery）
inline bool IsExecutableCodeAddress(std::uintptr_t addr) noexcept {
    if (addr < kMinCanonicalUserAddr || addr > kMaxCanonicalUserAddr) {
        return false;
    }
    if (IsSelfModuleExecutableAddress(addr)) {
        return true;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (::VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == 0) {
        return false;
    }
    if (mbi.State != MEM_COMMIT) {
        return false;
    }
    constexpr DWORD kExecMask =
        PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if ((mbi.Protect & kExecMask) == 0) {
        return false;
    }
    if ((mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
        return false;
    }
    return true;
}

struct GameBuildLockState {
    std::atomic<std::uintptr_t> verified_game_base{0};
    std::atomic<std::uint32_t>  detected_timestamp{0};
    std::atomic<bool>           build_verified{false};
    std::atomic<bool>           has_checked{false};
};

inline GameBuildLockState& GetBuildLockState() noexcept {
    static GameBuildLockState s_state{};
    return s_state;
}

} // namespace detail

// ============================================================================
// 3. 对外公开安全内存校验与读写接口
// ============================================================================

// 判断单个 64 位地址是否落在标准 Windows x64 用户态 Canonical 区间内
[[nodiscard]] IF_SAFE_FORCEINLINE constexpr bool IsCanonicalUserAddress(std::uintptr_t addr) noexcept {
    return (addr >= kMinCanonicalUserAddr) && (addr <= kMaxCanonicalUserAddr);
}

// 判断 [addr, addr + size - 1] 整段区间是否无溢出且完全落在用户态 Canonical 区间内
[[nodiscard]] IF_SAFE_FORCEINLINE constexpr bool IsCanonicalUserRange(
    std::uintptr_t addr,
    std::size_t size) noexcept {
    if (size == 0 || !IsCanonicalUserAddress(addr)) {
        return false;
    }
    const std::uintptr_t last = addr + (size - 1u);
    if (last < addr) {
        return false; // 无符号加法回绕溢出拦截（如 0xFFFFFFFFFFFFFFFF + N）
    }
    return IsCanonicalUserAddress(last);
}

// 核验 [addr, addr + size) 位于已提交且具备可读权限的内存页（不限私有堆，兼容引擎自有分配页与镜像数据页）
[[nodiscard]] inline bool IsReadableRange(std::uintptr_t addr, std::size_t size) noexcept {
    if (!IsCanonicalUserRange(addr, size)) {
        return false;
    }
    constexpr DWORD kReadableMask =
        PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
        PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;

    std::uintptr_t       cursor = addr;
    const std::uintptr_t finish = addr + size;
    for (std::size_t step = 0u; step < 4u && cursor < finish; ++step) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (::VirtualQuery(reinterpret_cast<LPCVOID>(cursor), &mbi, sizeof(mbi)) != sizeof(mbi)) {
            return false;
        }
        if (mbi.State != MEM_COMMIT) {
            return false;
        }
        if ((mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0u) {
            return false;
        }
        if ((mbi.Protect & kReadableMask) == 0u) {
            return false;
        }
        const auto region_base = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        const auto region_end  = region_base + mbi.RegionSize;
        if (cursor < region_base || region_end <= cursor) {
            return false;
        }
        cursor = region_end;
    }
    return cursor >= finish;
}

// 核验 [addr, addr + size) 位于已提交且具备可写权限的内存页（兼容私有堆、共享映射与可写数据段，拒绝只读/保护页）
[[nodiscard]] inline bool IsWritableRange(std::uintptr_t addr, std::size_t size) noexcept {
    if (!IsCanonicalUserRange(addr, size)) {
        return false;
    }
    constexpr DWORD kWritableMask =
        PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;

    std::uintptr_t       cursor = addr;
    const std::uintptr_t finish = addr + size;
    for (std::size_t step = 0u; step < 4u && cursor < finish; ++step) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (::VirtualQuery(reinterpret_cast<LPCVOID>(cursor), &mbi, sizeof(mbi)) != sizeof(mbi)) {
            return false;
        }
        if (mbi.State != MEM_COMMIT) {
            return false;
        }
        if ((mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0u) {
            return false;
        }
        if ((mbi.Protect & kWritableMask) == 0u) {
            return false;
        }
        const auto region_base = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        const auto region_end  = region_base + mbi.RegionSize;
        if (cursor < region_base || region_end <= cursor) {
            return false;
        }
        cursor = region_end;
    }
    return cursor >= finish;
}

// 导出可执行代码页核验（自身 .text 零系统调用快速命中，模块外地址自动回退 VirtualQuery）
using detail::IsExecutableCodeAddress;

// 线程局部内存保护器批处理固定守卫（帧级 RAII）：
//   - 最外层构造（tl_batch_depth == 0）时执行一次真实 Dekker seq_cst 握手，
//     +1 in_flight 并写入本线程 tl_batch_slot；
//   - 嵌套构造仅递增 tl_batch_depth（零原子操作）；
//   - 作用域内全部 SafeRead*/SafeWrite*/SafeCall*/IsMemoryGuardBound 零原子复用 tl_batch_slot；
//   - 最外层析构归零时统一归还这 1 次 in_flight（与跨/同线程 BindExternalMemoryGuard / ShutdownMemoryGuard 完全并发安全）。
class ScopedMemoryGuardBatchPin {
public:
    ScopedMemoryGuardBatchPin() noexcept {
        auto& tls = detail::GetMemoryGuardBatchTls();
        if (tls.tl_batch_depth == 0u) {
            tls.tl_batch_slot  = detail::AcquireDekkerPinRaw();
            tls.tl_batch_depth = 1u;
        } else {
            ++tls.tl_batch_depth;
        }
    }

    ~ScopedMemoryGuardBatchPin() noexcept {
        auto& tls = detail::GetMemoryGuardBatchTls();
        if (tls.tl_batch_depth == 0u) {
            return;
        }
        --tls.tl_batch_depth;
        if (tls.tl_batch_depth == 0u) {
            const detail::MemoryGuardSlot* held = tls.tl_batch_slot;
            tls.tl_batch_slot = nullptr;
            detail::ReleaseDekkerPinRaw(held);
        }
    }

    ScopedMemoryGuardBatchPin(const ScopedMemoryGuardBatchPin&) = delete;
    ScopedMemoryGuardBatchPin& operator=(const ScopedMemoryGuardBatchPin&) = delete;
    ScopedMemoryGuardBatchPin(ScopedMemoryGuardBatchPin&&) = delete;
    ScopedMemoryGuardBatchPin& operator=(ScopedMemoryGuardBatchPin&&) = delete;

    [[nodiscard]] bool is_bound() const noexcept {
        return detail::GetMemoryGuardBatchTls().tl_batch_slot != nullptr;
    }

    [[nodiscard]] static std::uint32_t current_depth() noexcept {
        return detail::GetMemoryGuardBatchTls().tl_batch_depth;
    }
};

// 显式注入或解绑外部内存保护后端（传 nullptr 回退至内置 Win32 保护）
inline bool BindExternalMemoryGuard(const ExternalMemoryGuardV1* ext) noexcept {
    detail::BindExternalMemoryGuardImpl(ext);
    detail::ScopedMemoryGuardPin pin{};
    const auto* slot = pin.get();
    return slot != nullptr && slot->safe_read_memory != nullptr;
}

// 卸载/清理时安全摘除外部内存保护绑定：切换至内置保护并等待全部在途调用排空
inline void ShutdownMemoryGuard() noexcept {
    detail::ShutdownMemoryGuardImpl();
}

// 查询当前进程是否已显式绑定外部内存保护后端
[[nodiscard]] inline bool IsMemoryGuardBound() noexcept {
    detail::ScopedMemoryGuardPin pin{};
    const auto* slot = pin.get();
    if (slot == nullptr || slot->safe_read_memory == nullptr) {
        return false;
    }
    return slot->is_active ? slot->is_active() : true;
}

// 核心安全内存读取：任何非法地址、未映射页、权限保护页均 100% 返回 false 且将 dst 全清零
inline bool SafeReadMemory(const void* src, void* dst, std::size_t size) noexcept {
    if (dst == nullptr || size == 0) {
        return false;
    }

    const auto src_addr = reinterpret_cast<std::uintptr_t>(src);
    if (!IsCanonicalUserRange(src_addr, size)) {
        std::memset(dst, 0, size);
        return false;
    }

    {
        detail::ScopedMemoryGuardPin pin{};
        if (const auto* slot = pin.get(); slot != nullptr && slot->safe_read_memory != nullptr) {
            if (!slot->safe_read_memory(src, dst, size)) {
                std::memset(dst, 0, size);
                return false;
            }
            return true;
        }
    }

#if defined(_MSC_VER)
    return detail::MsvcSehCopyMemory(src, dst, size);
#else
    SIZE_T bytes_read = 0;
    const BOOL ok = ::ReadProcessMemory(
        ::GetCurrentProcess(),
        src,
        dst,
        size,
        &bytes_read);
    if (!ok || bytes_read != size) {
        std::memset(dst, 0, size);
        return false;
    }
    return true;
#endif
}

inline bool SafeReadMemory(std::uintptr_t src_addr, void* dst, std::size_t size) noexcept {
    return SafeReadMemory(reinterpret_cast<const void*>(src_addr), dst, size);
}

// 安全读取一个 64 位指针，并校验读出的目标指针自身也是非空 Canonical 用户态地址
// 注意：若读取的字段允许为 nullptr (0)，请使用 SafeRead<uintptr_t>(addr, val)
inline bool SafeReadPtr(const void* addr, std::uintptr_t* out_ptr) noexcept {
    if (out_ptr == nullptr) {
        return false;
    }
    *out_ptr = 0;

    const auto raw_addr = reinterpret_cast<std::uintptr_t>(addr);
    if (!IsCanonicalUserRange(raw_addr, sizeof(std::uintptr_t))) {
        return false;
    }

    {
        detail::ScopedMemoryGuardPin pin{};
        if (const auto* slot = pin.get(); slot != nullptr && slot->safe_read_ptr != nullptr) {
            std::uintptr_t val = 0;
            if (!slot->safe_read_ptr(addr, &val)) {
                *out_ptr = 0;
                return false;
            }
            if (!IsCanonicalUserAddress(val)) {
                *out_ptr = 0;
                return false;
            }
            *out_ptr = val;
            return true;
        }
    }

    std::uintptr_t val = 0;
    if (!SafeReadMemory(addr, &val, sizeof(val))) {
        *out_ptr = 0;
        return false;
    }
    if (!IsCanonicalUserAddress(val)) {
        *out_ptr = 0;
        return false;
    }
    *out_ptr = val;
    return true;
}

inline bool SafeReadPtr(std::uintptr_t addr, std::uintptr_t* out_ptr) noexcept {
    return SafeReadPtr(reinterpret_cast<const void*>(addr), out_ptr);
}

inline bool SafeReadPtr(std::uintptr_t addr, std::uintptr_t& out_ptr) noexcept {
    return SafeReadPtr(reinterpret_cast<const void*>(addr), &out_ptr);
}

// 泛型安全结构体/标量读取（要求 T 为 trivially copyable POD 类型；失败自动清零 out_val）
template <typename T>
inline bool SafeRead(std::uintptr_t addr, T& out_val) noexcept {
    static_assert(std::is_trivially_copyable_v<T>, "SafeRead<T> 要求目标类型为平凡可拷贝 POD 类型");
    return SafeReadMemory(reinterpret_cast<const void*>(addr), &out_val, sizeof(T));
}

template <typename T>
inline bool SafeRead(const void* addr, T& out_val) noexcept {
    static_assert(std::is_trivially_copyable_v<T>, "SafeRead<T> 要求目标类型为平凡可拷贝 POD 类型");
    return SafeReadMemory(addr, &out_val, sizeof(T));
}

template <typename T>
[[nodiscard]] inline T SafeReadValue(std::uintptr_t addr, T fallback = T{}) noexcept {
    static_assert(std::is_trivially_copyable_v<T>, "SafeReadValue<T> 要求目标类型为平凡可拷贝 POD 类型");
    T tmp{};
    if (!SafeReadMemory(reinterpret_cast<const void*>(addr), &tmp, sizeof(T))) {
        return fallback;
    }
    return tmp;
}

// 安全多级指针链解引用：base_addr -> *(base_addr + off0) -> *(p1 + off1) ...
// 注意：每个偏移代表先加偏移再解引用一层指针；若仅需解引用到最后一层对象基址，传入各层指针偏移即可
inline bool SafeReadPtrChain(
    std::uintptr_t base_ptr,
    std::initializer_list<std::ptrdiff_t> deref_offsets,
    std::uintptr_t& out_ptr) noexcept {
    out_ptr = 0;
    if (!IsCanonicalUserAddress(base_ptr)) {
        return false;
    }
    std::uintptr_t cur = base_ptr;
    for (std::ptrdiff_t off : deref_offsets) {
        const std::uintptr_t target = static_cast<std::uintptr_t>(static_cast<std::intptr_t>(cur) + off);
        if (!SafeReadPtr(target, &cur)) {
            return false;
        }
    }
    out_ptr = cur;
    return IsCanonicalUserAddress(out_ptr);
}

// 安全读取以 NUL 结尾的 UTF-8 / ASCII 字符串（按 4KB 页边界分段读取，防止页尾短字符串跨未映射页失败）
inline bool SafeReadCString(std::uintptr_t addr, char* out_buf, std::size_t buf_cap) noexcept {
    if (out_buf == nullptr || buf_cap == 0) {
        return false;
    }
    out_buf[0] = '\0';
    if (!IsCanonicalUserAddress(addr)) {
        return false;
    }
    if (buf_cap == 1) {
        return true;
    }

    const std::size_t max_chars = buf_cap - 1u;
    std::size_t       copied    = 0;

    while (copied < max_chars) {
        const std::uintptr_t cur_addr = addr + copied;
        if (!IsCanonicalUserAddress(cur_addr)) {
            break;
        }
        // 计算距离当前 4KB 虚拟页末尾剩余字节数，绝不跨未验证页边界一次性硬读
        const std::size_t page_rem = 0x1000u - static_cast<std::size_t>(cur_addr & 0xFFFu);
        const std::size_t chunk    = (max_chars - copied < page_rem) ? (max_chars - copied) : page_rem;

        if (!SafeReadMemory(cur_addr, out_buf + copied, chunk)) {
            if (copied == 0) {
                out_buf[0] = '\0';
                return false;
            }
            break;
        }

        for (std::size_t i = 0; i < chunk; ++i) {
            if (out_buf[copied + i] == '\0') {
                return true;
            }
        }
        copied += chunk;
    }

    out_buf[copied] = '\0';
    return copied > 0 || SafeReadValue<char>(addr, '\1') == '\0';
}

// 安全写入内存（支持可选外部内存保护器，默认采用可写页校验 + SEH/内核安全写，写非法地址 100% 返回 false 绝不崩溃）
inline bool SafeWriteMemory(
    void* dst,
    const void* src,
    std::size_t size,
    bool unprotect_readonly = false) noexcept {
    if (dst == nullptr || src == nullptr || size == 0) {
        return false;
    }
    const auto dst_addr = reinterpret_cast<std::uintptr_t>(dst);
    const auto src_addr = reinterpret_cast<std::uintptr_t>(src);
    if (!IsCanonicalUserRange(dst_addr, size) || !IsCanonicalUserRange(src_addr, size)) {
        return false;
    }
    if (!unprotect_readonly && !IsWritableRange(dst_addr, size)) {
        return false;
    }

    {
        detail::ScopedMemoryGuardPin pin{};
        if (const auto* slot = pin.get(); slot != nullptr && slot->safe_write_memory != nullptr) {
            return slot->safe_write_memory(dst, src, size, unprotect_readonly);
        }
    }

    DWORD old_prot = 0;
    bool  reprot   = false;
    if (unprotect_readonly) {
        if (!::VirtualProtect(dst, size, PAGE_EXECUTE_READWRITE, &old_prot)) {
            return false;
        }
        reprot = true;
    }

#if defined(_MSC_VER)
    const bool ok = detail::MsvcSehWriteMemory(dst, src, size);
    if (reprot) {
        ::VirtualProtect(dst, size, old_prot, &old_prot);
        ::FlushInstructionCache(::GetCurrentProcess(), dst, size);
    }
    return ok;
#else
    SIZE_T written = 0;
    const BOOL ok = ::WriteProcessMemory(::GetCurrentProcess(), dst, src, size, &written);
    if (reprot) {
        ::VirtualProtect(dst, size, old_prot, &old_prot);
        ::FlushInstructionCache(::GetCurrentProcess(), dst, size);
    }
    return ok != FALSE && written == size;
#endif
}

inline bool SafeWriteMemory(
    std::uintptr_t dst_addr,
    const void* src,
    std::size_t size,
    bool unprotect_readonly = false) noexcept {
    return SafeWriteMemory(reinterpret_cast<void*>(dst_addr), src, size, unprotect_readonly);
}

// 泛型安全 POD 写入接口
template <typename T>
inline bool SafeWrite(
    std::uintptr_t addr,
    const T& val,
    bool unprotect_readonly = false) noexcept {
    static_assert(std::is_trivially_copyable_v<T>, "SafeWrite<T> 要求目标类型为平凡可拷贝 POD 类型");
    return SafeWriteMemory(addr, &val, sizeof(T), unprotect_readonly);
}

// 安全写入 32 位无符号整型（受 SEH/可写页保护）
inline bool SafeWriteU32(
    std::uintptr_t addr,
    std::uint32_t val,
    bool unprotect_readonly = false) noexcept {
    return SafeWriteMemory(addr, &val, sizeof(val), unprotect_readonly);
}

template <typename NullT, std::enable_if_t<std::is_same_v<NullT, std::nullptr_t>, int> = 0>
inline bool SafeWriteU32(NullT, std::uint32_t, bool = false) noexcept {
    return false;
}

template <
    typename PtrT,
    std::enable_if_t<std::is_pointer_v<PtrT> && !std::is_const_v<std::remove_pointer_t<PtrT>>, int> = 0>
inline bool SafeWriteU32(
    PtrT addr,
    std::uint32_t val,
    bool unprotect_readonly = false) noexcept {
    return SafeWriteU32(reinterpret_cast<std::uintptr_t>(addr), val, unprotect_readonly);
}

// 安全写入 32 位 IEEE754 单精度浮点数（受 SEH/可写页保护）
inline bool SafeWriteF32(
    std::uintptr_t addr,
    float val,
    bool unprotect_readonly = false) noexcept {
    std::uint32_t bits = 0u;
    std::memcpy(&bits, &val, sizeof(bits));
    return SafeWriteU32(addr, bits, unprotect_readonly);
}

template <typename NullT, std::enable_if_t<std::is_same_v<NullT, std::nullptr_t>, int> = 0>
inline bool SafeWriteF32(NullT, float, bool = false) noexcept {
    return false;
}

template <
    typename PtrT,
    std::enable_if_t<std::is_pointer_v<PtrT> && !std::is_const_v<std::remove_pointer_t<PtrT>>, int> = 0>
inline bool SafeWriteF32(
    PtrT addr,
    float val,
    bool unprotect_readonly = false) noexcept {
    return SafeWriteF32(reinterpret_cast<std::uintptr_t>(addr), val, unprotect_readonly);
}

// 安全调用无返回值引擎函数指针（支持双参数或带 caller_tag 三参数）
inline bool SafeCallVoid(
    SafeVoidCallbackFn fn,
    void* user_ctx,
    const char* caller_tag = "icefeather") noexcept {
    const auto fn_addr = reinterpret_cast<std::uintptr_t>(fn);
    if (!detail::IsExecutableCodeAddress(fn_addr)) {
        return false;
    }

    detail::ScopedBatchDepthCheckpoint batch_chk{};
    {
        detail::ScopedMemoryGuardPin pin{};
        if (const auto* slot = pin.get(); slot != nullptr && slot->safe_call_void != nullptr) {
            return slot->safe_call_void(fn, user_ctx, caller_tag ? caller_tag : "icefeather");
        }
    }

#if defined(_MSC_VER)
    return detail::MsvcSehCallVoid(fn, user_ctx);
#else
    return detail::VehGuardedCallVoid(fn, user_ctx);
#endif
}

// 安全调用返回 uint64_t 的函数指针
inline std::uint64_t SafeCallU64(
    SafeU64CallbackFn fn,
    void* user_ctx,
    std::uint64_t fallback_val = 0ULL,
    const char* caller_tag = "icefeather") noexcept {
    const auto fn_addr = reinterpret_cast<std::uintptr_t>(fn);
    if (!detail::IsExecutableCodeAddress(fn_addr)) {
        return fallback_val;
    }

    detail::ScopedBatchDepthCheckpoint batch_chk{};
    {
        detail::ScopedMemoryGuardPin pin{};
        if (const auto* slot = pin.get(); slot != nullptr && slot->safe_call_u64 != nullptr) {
            return slot->safe_call_u64(fn, user_ctx, fallback_val, caller_tag ? caller_tag : "icefeather");
        }
    }

#if defined(_MSC_VER)
    return detail::MsvcSehCallU64(fn, user_ctx, fallback_val);
#else
    return detail::VehGuardedCallU64(fn, user_ctx, fallback_val);
#endif
}

// 泛型 Lambda / 可调用对象安全执行器：方便战术模块直接包裹多参数引擎函数调用
template <typename Callable>
inline bool SafeInvokeVoid(Callable&& callable, const char* caller_tag = "icefeather") noexcept {
    using Decayed = std::remove_reference_t<Callable>;
    auto* ptr = &callable;
    auto thunk = [](void* ctx) noexcept {
        (*static_cast<Decayed*>(ctx))();
    };
    return SafeCallVoid(thunk, const_cast<void*>(static_cast<const void*>(ptr)), caller_tag);
}

// 安全硬件原子按位或 (32-bit, 4 字节对齐)：经 Canonical + 可写页校验 + SEH/VEH 双重保护
inline bool SafeAtomicOrU32(
    std::uintptr_t addr,
    std::uint32_t mask,
    std::uint32_t* out_prev = nullptr) noexcept {
    if (out_prev != nullptr) {
        *out_prev = 0u;
    }
    if ((addr & 3u) != 0u || !IsWritableRange(addr, sizeof(std::uint32_t))) {
        return false;
    }
    std::uint32_t prev = 0u;
    const bool ok = SafeInvokeVoid(
        [&]() noexcept {
#if defined(_MSC_VER)
            prev = static_cast<std::uint32_t>(
                _InterlockedOr(reinterpret_cast<volatile long*>(addr), static_cast<long>(mask)));
#else
            prev = __atomic_fetch_or(
                reinterpret_cast<volatile std::uint32_t*>(addr),
                mask,
                __ATOMIC_SEQ_CST);
#endif
        },
        "safe_mem::SafeAtomicOrU32");
    if (ok && out_prev != nullptr) {
        *out_prev = prev;
    }
    return ok;
}

inline bool SafeAtomicOrU32(
    std::uintptr_t addr,
    std::uint32_t mask,
    std::uint32_t& out_prev) noexcept {
    return SafeAtomicOrU32(addr, mask, &out_prev);
}

template <typename NullT, std::enable_if_t<std::is_same_v<NullT, std::nullptr_t>, int> = 0>
inline bool SafeAtomicOrU32(NullT, std::uint32_t, std::uint32_t* out_prev = nullptr) noexcept {
    if (out_prev != nullptr) {
        *out_prev = 0u;
    }
    return false;
}

template <typename NullT, std::enable_if_t<std::is_same_v<NullT, std::nullptr_t>, int> = 0>
inline bool SafeAtomicOrU32(NullT, std::uint32_t, std::uint32_t& out_prev) noexcept {
    out_prev = 0u;
    return false;
}

template <
    typename PtrT,
    std::enable_if_t<std::is_pointer_v<PtrT> && !std::is_const_v<std::remove_pointer_t<PtrT>>, int> = 0>
inline bool SafeAtomicOrU32(
    PtrT addr,
    std::uint32_t mask,
    std::uint32_t* out_prev = nullptr) noexcept {
    return SafeAtomicOrU32(reinterpret_cast<std::uintptr_t>(addr), mask, out_prev);
}

template <
    typename PtrT,
    std::enable_if_t<std::is_pointer_v<PtrT> && !std::is_const_v<std::remove_pointer_t<PtrT>>, int> = 0>
inline bool SafeAtomicOrU32(
    PtrT addr,
    std::uint32_t mask,
    std::uint32_t& out_prev) noexcept {
    return SafeAtomicOrU32(reinterpret_cast<std::uintptr_t>(addr), mask, &out_prev);
}

// 安全硬件原子交换 (32-bit, 4 字节对齐)：经 Canonical + 可写页校验 + SEH/VEH 双重保护
inline bool SafeAtomicExchangeU32(
    std::uintptr_t addr,
    std::uint32_t desired,
    std::uint32_t* out_prev = nullptr) noexcept {
    if (out_prev != nullptr) {
        *out_prev = 0u;
    }
    if ((addr & 3u) != 0u || !IsWritableRange(addr, sizeof(std::uint32_t))) {
        return false;
    }
    std::uint32_t prev = 0u;
    const bool ok = SafeInvokeVoid(
        [&]() noexcept {
#if defined(_MSC_VER)
            prev = static_cast<std::uint32_t>(
                _InterlockedExchange(reinterpret_cast<volatile long*>(addr), static_cast<long>(desired)));
#else
            prev = __atomic_exchange_n(
                reinterpret_cast<volatile std::uint32_t*>(addr),
                desired,
                __ATOMIC_SEQ_CST);
#endif
        },
        "safe_mem::SafeAtomicExchangeU32");
    if (ok && out_prev != nullptr) {
        *out_prev = prev;
    }
    return ok;
}

inline bool SafeAtomicExchangeU32(
    std::uintptr_t addr,
    std::uint32_t desired,
    std::uint32_t& out_prev) noexcept {
    return SafeAtomicExchangeU32(addr, desired, &out_prev);
}

template <typename NullT, std::enable_if_t<std::is_same_v<NullT, std::nullptr_t>, int> = 0>
inline bool SafeAtomicExchangeU32(NullT, std::uint32_t, std::uint32_t* out_prev = nullptr) noexcept {
    if (out_prev != nullptr) {
        *out_prev = 0u;
    }
    return false;
}

template <typename NullT, std::enable_if_t<std::is_same_v<NullT, std::nullptr_t>, int> = 0>
inline bool SafeAtomicExchangeU32(NullT, std::uint32_t, std::uint32_t& out_prev) noexcept {
    out_prev = 0u;
    return false;
}

template <
    typename PtrT,
    std::enable_if_t<std::is_pointer_v<PtrT> && !std::is_const_v<std::remove_pointer_t<PtrT>>, int> = 0>
inline bool SafeAtomicExchangeU32(
    PtrT addr,
    std::uint32_t desired,
    std::uint32_t* out_prev = nullptr) noexcept {
    return SafeAtomicExchangeU32(reinterpret_cast<std::uintptr_t>(addr), desired, out_prev);
}

template <
    typename PtrT,
    std::enable_if_t<std::is_pointer_v<PtrT> && !std::is_const_v<std::remove_pointer_t<PtrT>>, int> = 0>
inline bool SafeAtomicExchangeU32(
    PtrT addr,
    std::uint32_t desired,
    std::uint32_t& out_prev) noexcept {
    return SafeAtomicExchangeU32(reinterpret_cast<std::uintptr_t>(addr), desired, &out_prev);
}

// 安全硬件原子比较交换 (32-bit, 4 字节对齐)
inline bool SafeAtomicCompareExchangeU32(
    std::uintptr_t addr,
    std::uint32_t desired,
    std::uint32_t expected,
    std::uint32_t* out_prev = nullptr) noexcept {
    if (out_prev != nullptr) {
        *out_prev = 0u;
    }
    if ((addr & 3u) != 0u || !IsWritableRange(addr, sizeof(std::uint32_t))) {
        return false;
    }
    std::uint32_t prev = expected;
    const bool ok = SafeInvokeVoid(
        [&]() noexcept {
#if defined(_MSC_VER)
            prev = static_cast<std::uint32_t>(_InterlockedCompareExchange(
                reinterpret_cast<volatile long*>(addr),
                static_cast<long>(desired),
                static_cast<long>(expected)));
#else
            (void)__atomic_compare_exchange_n(
                reinterpret_cast<volatile std::uint32_t*>(addr),
                &prev,
                desired,
                false,
                __ATOMIC_SEQ_CST,
                __ATOMIC_SEQ_CST);
#endif
        },
        "safe_mem::SafeAtomicCompareExchangeU32");
    if (ok && out_prev != nullptr) {
        *out_prev = prev;
    }
    return ok;
}

inline bool SafeAtomicCompareExchangeU32(
    std::uintptr_t addr,
    std::uint32_t desired,
    std::uint32_t expected,
    std::uint32_t& out_prev) noexcept {
    return SafeAtomicCompareExchangeU32(addr, desired, expected, &out_prev);
}

// 安全硬件原子按位与 (32-bit, 4 字节对齐)
inline bool SafeAtomicAndU32(
    std::uintptr_t addr,
    std::uint32_t mask,
    std::uint32_t* out_prev = nullptr) noexcept {
    if (out_prev != nullptr) {
        *out_prev = 0u;
    }
    if ((addr & 3u) != 0u || !IsWritableRange(addr, sizeof(std::uint32_t))) {
        return false;
    }
    std::uint32_t prev = 0u;
    const bool ok = SafeInvokeVoid(
        [&]() noexcept {
#if defined(_MSC_VER)
            prev = static_cast<std::uint32_t>(
                _InterlockedAnd(reinterpret_cast<volatile long*>(addr), static_cast<long>(mask)));
#else
            prev = __atomic_fetch_and(
                reinterpret_cast<volatile std::uint32_t*>(addr),
                mask,
                __ATOMIC_SEQ_CST);
#endif
        },
        "safe_mem::SafeAtomicAndU32");
    if (ok && out_prev != nullptr) {
        *out_prev = prev;
    }
    return ok;
}

inline bool SafeAtomicAndU32(
    std::uintptr_t addr,
    std::uint32_t mask,
    std::uint32_t& out_prev) noexcept {
    return SafeAtomicAndU32(addr, mask, &out_prev);
}

// ============================================================================
// 4. game.dll 模块基址解析与 PE TimeDateStamp 版本锁 (Build b26568081 = 0x6AF322C1)
// ============================================================================

// 安全读取任意已加载模块基址处的 PE64 IMAGE_NT_HEADERS::FileHeader.TimeDateStamp
inline bool ReadPeTimeDateStamp(std::uintptr_t module_base, std::uint32_t& out_timestamp) noexcept {
    out_timestamp = 0;
    if (!IsCanonicalUserAddress(module_base)) {
        return false;
    }

    IMAGE_DOS_HEADER dos_hdr{};
    if (!SafeRead(module_base, dos_hdr)) {
        return false;
    }
    if (dos_hdr.e_magic != IMAGE_DOS_SIGNATURE || dos_hdr.e_lfanew <= 0 || dos_hdr.e_lfanew > 0x100000) {
        return false;
    }

    const std::uintptr_t nt_addr = module_base + static_cast<std::uintptr_t>(dos_hdr.e_lfanew);
    struct PeSignatureAndFileHeader {
        DWORD             signature;
        IMAGE_FILE_HEADER file_header;
    } nt_head{};

    if (!SafeRead(nt_addr, nt_head)) {
        return false;
    }
    if (nt_head.signature != IMAGE_NT_SIGNATURE ||
        nt_head.file_header.Machine != IMAGE_FILE_MACHINE_AMD64) {
        return false;
    }

    out_timestamp = static_cast<std::uint32_t>(nt_head.file_header.TimeDateStamp);
    return true;
}

// 查询当前 game.dll 是否已通过 Build b26568081 版本签名校验
[[nodiscard]] inline bool IsGameDllBuildVerified() noexcept {
    return detail::GetBuildLockState().build_verified.load(std::memory_order_acquire);
}

// 获取最近一次检测到的 game.dll PE TimeDateStamp（未检测到时为 0）
[[nodiscard]] inline std::uint32_t GetDetectedGameDllTimestamp() noexcept {
    return detail::GetBuildLockState().detected_timestamp.load(std::memory_order_acquire);
}

// 获取已通过版本锁验证的 game.dll 模块基址；若版本不匹配或未加载，严格返回 0 以阻止 RVA 解引用！
[[nodiscard]] inline std::uintptr_t GetGameDllBase() noexcept {
    const auto& st = detail::GetBuildLockState();
    if (!st.build_verified.load(std::memory_order_acquire)) {
        return 0;
    }
    return st.verified_game_base.load(std::memory_order_acquire);
}

// 安全计算 game.dll 内部 RVA 对应的进程虚拟地址；若版本不匹配或 rva==0 严格返回 0
[[nodiscard]] inline std::uintptr_t ResolveGameRva(std::uint32_t rva) noexcept {
    if (rva == 0) {
        return 0;
    }
    const std::uintptr_t base = GetGameDllBase();
    return (base != 0) ? (base + static_cast<std::uintptr_t>(rva)) : 0;
}

// 安全读取 game.dll 某全局指针 RVA 处的目标指针（内置版本锁检查 + SafeReadPtr）
inline bool SafeReadGameGlobalPtr(std::uint32_t rva, std::uintptr_t& out_ptr) noexcept {
    out_ptr = 0;
    const std::uintptr_t addr = ResolveGameRva(rva);
    if (addr == 0) {
        return false;
    }
    return SafeReadPtr(addr, &out_ptr);
}

// 对给定 game.dll 基址执行 PE TimeDateStamp 校验，并输出可选简体中文日志
using SafeMemLogCallbackFn = void(*)(int level, const char* msg_utf8, void* user_data);

inline bool VerifyGameDllBuildAtBase(
    std::uintptr_t candidate_base,
    SafeMemLogCallbackFn log_cb = nullptr,
    void* log_user = nullptr) noexcept {
    auto& st = detail::GetBuildLockState();

    if (!IsCanonicalUserAddress(candidate_base)) {
        st.verified_game_base.store(0, std::memory_order_release);
        st.detected_timestamp.store(0, std::memory_order_release);
        st.build_verified.store(false, std::memory_order_release);
        st.has_checked.store(true, std::memory_order_release);
        if (log_cb) {
            log_cb(3, "[安全底座] 未检测到已加载的 game.dll 模块，已启用 RVA 版本锁保护（禁止解引用引擎偏移）。", log_user);
        }
        return false;
    }

    std::uint32_t ts = 0;
    if (!ReadPeTimeDateStamp(candidate_base, ts)) {
        st.verified_game_base.store(0, std::memory_order_release);
        st.detected_timestamp.store(0, std::memory_order_release);
        st.build_verified.store(false, std::memory_order_release);
        st.has_checked.store(true, std::memory_order_release);
        if (log_cb) {
            log_cb(4, "[安全底座] 读取 game.dll PE64 头失败，已锁定禁止解引用任何引擎 RVA！", log_user);
        }
        return false;
    }

    st.detected_timestamp.store(ts, std::memory_order_release);
    if (ts != kExpectedGameDllTimestamp) {
        st.verified_game_base.store(0, std::memory_order_release);
        st.build_verified.store(false, std::memory_order_release);
        st.has_checked.store(true, std::memory_order_release);
        if (log_cb) {
            char msg[192]{};
            std::snprintf(
                msg, sizeof(msg),
                "[安全底座] 警告：game.dll 版本不匹配！期望 TimeDateStamp=0x%08X (Build b%u)，实际=0x%08X。已锁定禁止解引用引擎 RVA！",
                kExpectedGameDllTimestamp, kExpectedGameBuildNumber, ts);
            log_cb(4, msg, log_user);
        } else {
            char msg[192]{};
            std::snprintf(
                msg, sizeof(msg),
                "[Icefeather][安全底座] game.dll 版本不匹配: 期望 0x%08X, 实际 0x%08X，已禁用引擎 RVA 解引用。\n",
                kExpectedGameDllTimestamp, ts);
            ::OutputDebugStringA(msg);
        }
        return false;
    }

    st.verified_game_base.store(candidate_base, std::memory_order_release);
    st.build_verified.store(true, std::memory_order_release);
    st.has_checked.store(true, std::memory_order_release);
    if (log_cb) {
        char msg[192]{};
        std::snprintf(
            msg, sizeof(msg),
            "[安全底座] game.dll 版本签名校验通过 (Build b%u, TimeDateStamp=0x%08X, Base=0x%llX)。",
            kExpectedGameBuildNumber, ts, static_cast<unsigned long long>(candidate_base));
        log_cb(2, msg, log_user);
    }
    return true;
}

// 无参版本锁校验：自动从当前进程查找 game.dll 并验证 0x6AF322C1 签名
inline bool VerifyGameDllBuild() noexcept {
    HMODULE hGame = ::GetModuleHandleW(L"game.dll");
    return VerifyGameDllBuildAtBase(reinterpret_cast<std::uintptr_t>(hGame), nullptr, nullptr);
}

namespace detail_host_log {

template <typename HostApiT>
struct HostLogInvoker {
    static void Invoke(int level, const char* msg_utf8, void* user_data) noexcept {
        const auto* h = static_cast<const HostApiT*>(user_data);
        if (h != nullptr && h->Log != nullptr) {
            InvokeLogImpl(h->Log, level, "icefeather.safe_mem", msg_utf8);
        }
    }
    template <typename R, typename A0, typename... Rest>
    static void InvokeLogImpl(R(*fn)(A0, Rest...), int level, const char* src, const char* msg) noexcept {
        fn(static_cast<A0>(level), src, msg);
    }
};

} // namespace detail_host_log

// 传入 HostPluginApiV1* 指针的版本锁校验重载（使用模板避免强绑定头文件包含顺序，自动写入宿主中文日志）
template <typename HostApiT>
inline bool VerifyGameDllBuild(const HostApiT* host) noexcept {
    std::uintptr_t base = 0;
    if (host != nullptr && host->GetModuleBase != nullptr) {
        base = host->GetModuleBase("game.dll");
    }
    if (base == 0) {
        HMODULE hGame = ::GetModuleHandleW(L"game.dll");
        base = reinterpret_cast<std::uintptr_t>(hGame);
    }

    return VerifyGameDllBuildAtBase(
        base,
        &detail_host_log::HostLogInvoker<HostApiT>::Invoke,
        const_cast<HostApiT*>(host));
}

// 仅供离线单元测试 (tests/test_readers.cpp 等) 注入模拟的内存基址与版本锁状态
inline void SetMockGameDllBaseForTesting(std::uintptr_t mock_base, bool verified = true) noexcept {
    auto& st = detail::GetBuildLockState();
    st.verified_game_base.store(verified ? mock_base : 0, std::memory_order_release);
    st.detected_timestamp.store(verified ? kExpectedGameDllTimestamp : 0u, std::memory_order_release);
    st.build_verified.store(verified && mock_base != 0, std::memory_order_release);
    st.has_checked.store(true, std::memory_order_release);
}

} // namespace icefeather::safe_mem

// 顶层与工程命名空间便捷导出，确保各模块使用 icefeather:: / safe_mem:: / icefeather::core:: 均可无缝调用
namespace icefeather {
using safe_mem::BindExternalMemoryGuard;
using safe_mem::ExternalMemoryGuardV1;
using safe_mem::GetDetectedGameDllTimestamp;
using safe_mem::GetGameDllBase;
using safe_mem::IsCanonicalUserAddress;
using safe_mem::IsCanonicalUserRange;
using safe_mem::IsExecutableCodeAddress;
using safe_mem::IsGameDllBuildVerified;
using safe_mem::IsMemoryGuardBound;
using safe_mem::IsReadableRange;
using safe_mem::IsWritableRange;
using safe_mem::ReadPeTimeDateStamp;
using safe_mem::ResolveGameRva;
using safe_mem::SafeAtomicAndU32;
using safe_mem::SafeAtomicCompareExchangeU32;
using safe_mem::SafeAtomicExchangeU32;
using safe_mem::SafeAtomicOrU32;
using safe_mem::SafeCallU64;
using safe_mem::SafeCallVoid;
using safe_mem::SafeInvokeVoid;
using safe_mem::SafeRead;
using safe_mem::SafeReadCString;
using safe_mem::SafeReadGameGlobalPtr;
using safe_mem::SafeReadMemory;
using safe_mem::SafeReadPtr;
using safe_mem::SafeReadPtrChain;
using safe_mem::SafeReadValue;
using safe_mem::SafeVoidCallbackFn;
using safe_mem::SafeWrite;
using safe_mem::SafeWriteF32;
using safe_mem::SafeWriteMemory;
using safe_mem::SafeWriteU32;
using safe_mem::ScopedMemoryGuardBatchPin;
using safe_mem::SetMockGameDllBaseForTesting;
using safe_mem::ShutdownMemoryGuard;
using safe_mem::VerifyGameDllBuild;
using safe_mem::VerifyGameDllBuildAtBase;

namespace core {
using safe_mem::BindExternalMemoryGuard;
using safe_mem::ExternalMemoryGuardV1;
using safe_mem::GetDetectedGameDllTimestamp;
using safe_mem::GetGameDllBase;
using safe_mem::IsCanonicalUserAddress;
using safe_mem::IsCanonicalUserRange;
using safe_mem::IsExecutableCodeAddress;
using safe_mem::IsGameDllBuildVerified;
using safe_mem::IsMemoryGuardBound;
using safe_mem::IsReadableRange;
using safe_mem::IsWritableRange;
using safe_mem::ReadPeTimeDateStamp;
using safe_mem::ResolveGameRva;
using safe_mem::SafeAtomicAndU32;
using safe_mem::SafeAtomicCompareExchangeU32;
using safe_mem::SafeAtomicExchangeU32;
using safe_mem::SafeAtomicOrU32;
using safe_mem::SafeCallU64;
using safe_mem::SafeCallVoid;
using safe_mem::SafeInvokeVoid;
using safe_mem::SafeRead;
using safe_mem::SafeReadCString;
using safe_mem::SafeReadGameGlobalPtr;
using safe_mem::SafeReadMemory;
using safe_mem::SafeReadPtr;
using safe_mem::SafeReadPtrChain;
using safe_mem::SafeReadValue;
using safe_mem::SafeVoidCallbackFn;
using safe_mem::SafeWrite;
using safe_mem::SafeWriteF32;
using safe_mem::SafeWriteMemory;
using safe_mem::SafeWriteU32;
using safe_mem::ScopedMemoryGuardBatchPin;
using safe_mem::SetMockGameDllBaseForTesting;
using safe_mem::ShutdownMemoryGuard;
using safe_mem::VerifyGameDllBuild;
using safe_mem::VerifyGameDllBuildAtBase;
} // namespace core
} // namespace icefeather

namespace safe_mem = icefeather::safe_mem;

using icefeather::safe_mem::SafeCallVoid;
using icefeather::safe_mem::SafeReadMemory;
using icefeather::safe_mem::SafeReadPtr;
using icefeather::safe_mem::SafeWriteMemory;
using icefeather::safe_mem::VerifyGameDllBuild;

#ifndef IF_SAFE_READ_STRUCT
#define IF_SAFE_READ_STRUCT(src_ptr, out_struct_ptr) \
    ::icefeather::safe_mem::SafeReadMemory((src_ptr), (out_struct_ptr), sizeof(*(out_struct_ptr)))
#endif

#endif // ICEFEATHER_CORE_SAFE_MEM_HPP_
