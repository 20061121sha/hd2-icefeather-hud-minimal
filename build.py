#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Icefeather HUD Minimal (Transparent Edition - C++20)
File: build.py

Standalone open-source C++20 build & verification script for Windows x64.
Discovers `zig` (`ZIG_EXE` / `PATH`) or `clang++` (`CXX` / `PATH`) with zero
hardcoded local paths or external loader/SDK dependencies.

Commands:
  python build.py check [--strict | --no-strict] [--clean]
      Compile-check all `src/` translation units plus the Dear ImGui Win64 ABI
      static-assert guard.
  python build.py plugin [--output build/icefeather_hud_suite.dll] [--debug] [--clean] [--embed-blobs]
      Compile and link the standalone x64 plugin DLL exporting `HostPluginQueryV1`.
      Without `--embed-blobs`, compiles `src/mod_assets.rc` VERSIONINFO cleanly
      (embedding optional RCDATA 201/204/205 only if all 3 `.deflate` blobs exist).
      With `--embed-blobs`, fails loudly if any `.deflate` blob or RC tool is missing.
  python build.py test <test_cpp> [--no-run] [--debug] [-- <args...>]
      Build static libs (`third_party/imgui/` + `src/`) and compile/run a unit test.
  python build.py test-all [--debug]
      Build and run the pure C++20 unit test suite (`test_vanilla_hud_hider.cpp`,
      `test_readers.cpp`, `test_ui_headless.cpp`) and compile-check
      `render_offscreen_preview.cpp`.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
from dataclasses import dataclass
from pathlib import Path
from typing import List, Optional, Sequence, Tuple

if sys.platform == "win32":
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
        sys.stderr.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass

PROJECT_ROOT = Path(__file__).resolve().parent
INCLUDE_DIR = PROJECT_ROOT / "include"
SRC_DIR = PROJECT_ROOT / "src"
THIRD_PARTY_DIR = PROJECT_ROOT / "third_party"
IMGUI_DIR = THIRD_PARTY_DIR / "imgui"
TESTS_DIR = PROJECT_ROOT / "tests"
BUILD_DIR = PROJECT_ROOT / "build"
OBJ_DIR = BUILD_DIR / "obj"

DEFAULT_DLL_NAME = "icefeather_hud_suite.dll"
DEFAULT_TARGET_TRIPLE = "x86_64-windows-gnu"

IMGUI_SOURCE_NAMES: Tuple[str, ...] = (
    "imgui.cpp",
    "imgui_draw.cpp",
    "imgui_tables.cpp",
    "imgui_widgets.cpp",
)

CORE_MODULE_SOURCES: Tuple[str, ...] = (
    "src/config/settings.cpp",
    "src/readers/squad_reader.cpp",
    "src/readers/equipment_reader.cpp",
    "src/readers/world_enemies_reader.cpp",
    "src/modules/tactical_actions.cpp",
    "src/modules/vanilla_hud_hider.cpp",
    "src/render/d3d12_tex_manager.cpp",
    "src/render/stingray_icon_loader.cpp",
    "src/ui/squad_hud.cpp",
    "src/ui/kill_and_markers_hud.cpp",
)

OPTIONAL_RCDATA_BLOBS: Tuple[Path, ...] = (
    SRC_DIR / "render" / "res_blobs" / "native_icons1024_rgba.deflate",
    SRC_DIR / "audio" / "res_blobs" / "proximity_normal_wav.deflate",
    SRC_DIR / "audio" / "res_blobs" / "proximity_boss_wav.deflate",
)

DEFAULT_RUNNABLE_TESTS: Tuple[str, ...] = (
    "tests/test_vanilla_hud_hider.cpp",
    "tests/test_readers.cpp",
    "tests/test_ui_headless.cpp",
)

DEFAULT_COMPILE_ONLY_TESTS: Tuple[str, ...] = (
    "tests/render_offscreen_preview.cpp",
)

ABI_GUARD_CPP_SOURCE = r"""// Auto-generated compile-time Win64 ABI guard for HostPluginApiV1 + Dear ImGui 1.91
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "host_plugin_api.hpp"
#include "host_setting_meta.hpp"
#include "third_party/imgui/imgui.h"
#include "core/safe_mem.hpp"
#include "core/shared_types.hpp"

static_assert(sizeof(void*) == 8, "Target must be 64-bit Windows (x86_64)");
static_assert(sizeof(ImTextureID) == 8, "ImTextureID must be 64-bit");
static_assert(sizeof(ImDrawIdx) == 2, "ImDrawIdx must be 16-bit");
static_assert(sizeof(ImWchar) == 4, "IMGUI_USE_WCHAR32 must enable 32-bit ImWchar");

static_assert(sizeof(ImVec2) == 8 && alignof(ImVec2) == 4);
static_assert(sizeof(ImVec4) == 16 && alignof(ImVec4) == 4);
static_assert(sizeof(ImDrawVert) == 20 && alignof(ImDrawVert) == 4);
static_assert(sizeof(ImDrawCmd) == 64 && alignof(ImDrawCmd) == 8);
static_assert(sizeof(ImDrawList) == 216 && alignof(ImDrawList) == 8);
static_assert(sizeof(HostHudCallbackDescV1) == 48);
static_assert(sizeof(HostPluginExportsV1) == 88);
static_assert(std::is_trivially_copyable_v<icefeather::WorldHudFrameSnapshot>);
"""


@dataclass(frozen=True)
class Toolchain:
    kind: str               # "zig" or "clang"
    cxx_cmd: Tuple[str, ...]
    ar_cmd: Tuple[str, ...]
    rc_cmd: Optional[Tuple[str, ...]]
    target_triple: str


def log_info(msg: str) -> None:
    print(f"[build] {msg}", flush=True)


def log_warn(msg: str) -> None:
    print(f"[warn]  {msg}", flush=True)


def log_err(msg: str) -> None:
    print(f"[error] {msg}", file=sys.stderr, flush=True)


def detect_toolchain(
    preferred: Optional[str] = None,
    target_triple: str = DEFAULT_TARGET_TRIPLE,
) -> Toolchain:
    """Resolve `zig` (ZIG_EXE / PATH) or `clang++` (CXX / PATH) with zero hardcoded local paths."""
    if preferred:
        p = Path(preferred)
        if p.is_file() and "zig" in p.name.lower():
            exe = str(p.resolve())
            return Toolchain("zig", (exe, "c++"), (exe, "ar"), (exe, "rc"), target_triple)
        if preferred.lower() == "zig":
            zig = os.environ.get("ZIG_EXE") or shutil.which("zig")
            if not zig:
                raise FileNotFoundError("Requested zig toolchain not found in ZIG_EXE or PATH.")
            exe = str(Path(zig).resolve())
            return Toolchain("zig", (exe, "c++"), (exe, "ar"), (exe, "rc"), target_triple)
        exe = str(p.resolve()) if p.is_file() else (shutil.which(preferred) or preferred)
        ar = shutil.which("llvm-ar") or shutil.which("ar") or "llvm-ar"
        rc = shutil.which("llvm-rc") or shutil.which("windres") or shutil.which("rc")
        return Toolchain("clang", (exe,), (ar,), (rc,) if rc else None, target_triple)

    env_zig = os.environ.get("ZIG_EXE")
    if env_zig and Path(env_zig).is_file():
        exe = str(Path(env_zig).resolve())
        return Toolchain("zig", (exe, "c++"), (exe, "ar"), (exe, "rc"), target_triple)

    which_zig = shutil.which("zig")
    if which_zig:
        exe = str(Path(which_zig).resolve())
        return Toolchain("zig", (exe, "c++"), (exe, "ar"), (exe, "rc"), target_triple)

    env_cxx = os.environ.get("CXX")
    if env_cxx:
        p = Path(env_cxx)
        cxx_path = str(p.resolve()) if p.is_file() else (shutil.which(env_cxx) or env_cxx)
        if "zig" in Path(cxx_path).name.lower():
            return Toolchain("zig", (cxx_path, "c++"), (cxx_path, "ar"), (cxx_path, "rc"), target_triple)
        ar = shutil.which("llvm-ar") or shutil.which("ar") or "llvm-ar"
        rc = shutil.which("llvm-rc") or shutil.which("windres") or shutil.which("rc")
        return Toolchain("clang", (cxx_path,), (ar,), (rc,) if rc else None, target_triple)

    which_clang = shutil.which("clang++")
    if which_clang:
        ar = shutil.which("llvm-ar") or shutil.which("ar") or "llvm-ar"
        rc = shutil.which("llvm-rc") or shutil.which("windres") or shutil.which("rc")
        return Toolchain("clang", (str(Path(which_clang).resolve()),), (ar,), (rc,) if rc else None, target_triple)

    raise FileNotFoundError(
        "No supported C++20 compiler found. Install Zig 0.14+ (`zig` on PATH or set ZIG_EXE) "
        "or Clang/LLVM (`clang++` on PATH or set CXX)."
    )


def get_include_dirs() -> List[Path]:
    dirs = [INCLUDE_DIR, SRC_DIR, PROJECT_ROOT, IMGUI_DIR]
    return [d for d in dirs if d.is_dir()]


def get_target_flags(tc: Toolchain) -> List[str]:
    if tc.target_triple:
        return ["-target", tc.target_triple]
    return []


def get_common_cxx_flags(tc: Toolchain, debug: bool, strict: bool = False) -> List[str]:
    flags: List[str] = [*get_target_flags(tc)]
    flags.extend([
        "-std=c++20",
        "-Wall",
        "-Wextra",
        "-ffunction-sections",
        "-fdata-sections",
        "-DUNICODE",
        "-D_UNICODE",
        "-DWIN32_LEAN_AND_MEAN",
        "-DNOMINMAX",
    ])
    if strict:
        flags.append("-Werror")
    else:
        flags.extend(["-Wno-unused-parameter", "-Wno-missing-field-initializers"])
    if debug:
        flags.extend(["-O0", "-g"])
    else:
        flags.extend(["-O2", "-DNDEBUG"])
    return flags


def get_system_link_libs() -> List[str]:
    # gdi32 / winmm / d3d12 / dxgi are loaded dynamically via LoadLibraryW + GetProcAddress
    return [
        "-lkernel32",
        "-luser32",
        "-ladvapi32",
        "-lshell32",
        "-lole32",
        "-limm32",
        "-ldwmapi",
    ]


def compute_headers_digest() -> str:
    """Hash stat metadata of all headers across include/, src/, and third_party/imgui/."""
    h = hashlib.sha256()
    for root in (INCLUDE_DIR, SRC_DIR, IMGUI_DIR):
        if not root.is_dir():
            continue
        hdrs = sorted(
            p for p in root.rglob("*")
            if p.is_file() and p.suffix.lower() in {".h", ".hpp", ".inc", ".inl"}
        )
        for hp in hdrs:
            st = hp.stat()
            rel = hp.relative_to(PROJECT_ROOT).as_posix()
            h.update(f"{rel}:{st.st_mtime_ns}:{st.st_size}\n".encode("utf-8"))
    return h.hexdigest()[:24]


def compute_fingerprint(
    tc: Toolchain,
    src_file: Path,
    flags: Sequence[str],
    include_dirs: Sequence[Path],
    headers_digest: str,
) -> str:
    h = hashlib.sha256()
    h.update(f"tc:{tc.kind}:{' '.join(tc.cxx_cmd)}:target={tc.target_triple}\n".encode("utf-8"))
    compiler_bin = Path(tc.cxx_cmd[0])
    if compiler_bin.is_file():
        cst = compiler_bin.stat()
        h.update(f"bin:{cst.st_mtime_ns}:{cst.st_size}\n".encode("ascii"))
    st = src_file.stat()
    h.update(f"src:{src_file.resolve()}:{st.st_mtime_ns}:{st.st_size}\n".encode("utf-8"))
    h.update(("flags:" + " ".join(flags) + "\n").encode("utf-8"))
    for inc in include_dirs:
        h.update(f"inc:{inc.resolve()}\n".encode("utf-8"))
    h.update(f"hdrs:{headers_digest}\n".encode("ascii"))
    return h.hexdigest()[:24]


def compile_cpp_to_obj(
    tc: Toolchain,
    src_file: Path,
    obj_dir: Path,
    flags: Sequence[str],
    include_dirs: Sequence[Path],
    headers_digest: str,
    allow_cache: bool = True,
) -> Tuple[bool, Path, str]:
    obj_dir.mkdir(parents=True, exist_ok=True)
    rel_tag = hashlib.sha1(str(src_file.resolve()).encode("utf-8")).hexdigest()[:10]
    obj_path = obj_dir / f"{src_file.stem}_{rel_tag}.o"
    meta_path = obj_dir / f"{src_file.stem}_{rel_tag}.meta.json"

    fp = compute_fingerprint(tc, src_file, flags, include_dirs, headers_digest)
    if allow_cache and obj_path.is_file() and meta_path.is_file():
        try:
            meta = json.loads(meta_path.read_text(encoding="utf-8"))
            if meta.get("fingerprint") == fp:
                return True, obj_path, ""
        except Exception:
            pass

    cmd: List[str] = [*tc.cxx_cmd, *flags]
    for inc in include_dirs:
        cmd.append(f"-I{inc}")
    cmd.extend(["-c", str(src_file), "-o", str(obj_path)])

    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if proc.returncode != 0:
        return False, obj_path, ((proc.stdout or "") + (proc.stderr or "")).strip()

    meta_path.write_text(json.dumps({"source": str(src_file), "fingerprint": fp}), encoding="utf-8")
    return True, obj_path, (proc.stderr or "").strip()


def create_static_archive(tc: Toolchain, archive_path: Path, obj_files: Sequence[Path]) -> None:
    archive_path.parent.mkdir(parents=True, exist_ok=True)
    if archive_path.exists():
        archive_path.unlink()
    if not obj_files:
        return
    cmd = [*tc.ar_cmd, "rcs", str(archive_path), *(str(o) for o in obj_files)]
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if proc.returncode != 0:
        raise RuntimeError(f"Failed to archive {archive_path.name}:\n{proc.stdout}\n{proc.stderr}")


def ensure_abi_guard_obj(
    tc: Toolchain,
    flags: Sequence[str],
    include_dirs: Sequence[Path],
    headers_digest: str,
) -> Path:
    guard_dir = OBJ_DIR / "abi_guard"
    guard_dir.mkdir(parents=True, exist_ok=True)
    guard_cpp = guard_dir / "host_abi_guard_autogen.cpp"
    if not guard_cpp.is_file() or guard_cpp.read_text(encoding="utf-8") != ABI_GUARD_CPP_SOURCE:
        guard_cpp.write_text(ABI_GUARD_CPP_SOURCE, encoding="utf-8")

    ok, obj_path, diag = compile_cpp_to_obj(tc, guard_cpp, guard_dir, flags, include_dirs, headers_digest)
    if not ok:
        raise RuntimeError(f"Win64 ABI static_assert guard failed:\n{diag}")
    return obj_path


def build_imgui_objects(
    tc: Toolchain,
    flags: Sequence[str],
    include_dirs: Sequence[Path],
    headers_digest: str,
) -> List[Path]:
    out_dir = OBJ_DIR / "imgui"
    imgui_flags = [*flags, "-w"]
    objs: List[Path] = []
    for name in IMGUI_SOURCE_NAMES:
        cpp = IMGUI_DIR / name
        if not cpp.is_file():
            raise FileNotFoundError(f"Missing Dear ImGui source file: {cpp}")
        ok, obj, diag = compile_cpp_to_obj(tc, cpp, out_dir, imgui_flags, include_dirs, headers_digest)
        if not ok:
            raise RuntimeError(f"Failed to compile {name}:\n{diag}")
        objs.append(obj)
    return objs


def has_all_optional_rcdata_blobs() -> bool:
    return all(p.is_file() and p.stat().st_size > 0 for p in OPTIONAL_RCDATA_BLOBS)


def compile_rc_if_available(tc: Toolchain, force_embed_blobs: bool = False) -> Optional[Path]:
    rc_path = SRC_DIR / "mod_assets.rc"
    if force_embed_blobs:
        if not rc_path.is_file():
            raise FileNotFoundError(f"--embed-blobs requested but missing resource script: {rc_path}")
        if tc.rc_cmd is None:
            raise RuntimeError(
                "--embed-blobs requested, but no Win32 resource compiler (zig rc / llvm-rc / windres / rc) was found."
            )
        if not has_all_optional_rcdata_blobs():
            missing = [
                p.relative_to(PROJECT_ROOT).as_posix()
                for p in OPTIONAL_RCDATA_BLOBS
                if not (p.is_file() and p.stat().st_size > 0)
            ]
            raise FileNotFoundError(f"--embed-blobs requested but missing blobs: {', '.join(missing)}")
    elif not rc_path.is_file() or tc.rc_cmd is None:
        return None

    embed_blobs = force_embed_blobs or has_all_optional_rcdata_blobs()
    res_dir = OBJ_DIR / "rc"
    res_dir.mkdir(parents=True, exist_ok=True)
    res_out = res_dir / "mod_assets.res"

    rc_bin_name = Path(tc.rc_cmd[-1]).name.lower()
    if tc.kind == "zig" or "llvm-rc" in rc_bin_name or rc_bin_name in {"rc", "rc.exe"}:
        cmd: List[str] = [*tc.rc_cmd]
        if embed_blobs:
            cmd.append("/DICEFEATHER_EMBED_RCDATA_BLOBS=1")
        cmd.extend(["/FO", str(res_out), str(rc_path)])
    else:
        cmd = [*tc.rc_cmd]
        if embed_blobs:
            cmd.append("-DICEFEATHER_EMBED_RCDATA_BLOBS=1")
        cmd.extend(["-i", str(rc_path), "-O", "coff", "-o", str(res_out)])

    proc = subprocess.run(cmd, cwd=str(rc_path.parent), capture_output=True, text=True, encoding="utf-8", errors="replace")
    if proc.returncode != 0:
        err_msg = ((proc.stdout or "") + (proc.stderr or "")).strip()
        if force_embed_blobs:
            raise RuntimeError(f"Resource compilation failed with --embed-blobs:\n{err_msg}")
        log_warn(f"Resource compilation skipped ({rc_path.name}): {err_msg}")
        return None

    log_info(
        f"Compiled Win32 resource {res_out.name} "
        f"(RCDATA blobs={'embedded' if embed_blobs else 'omitted/fallback mode'})"
    )
    return res_out


def collect_src_cpp_files() -> List[Path]:
    files = [PROJECT_ROOT / rel for rel in CORE_MODULE_SOURCES if (PROJECT_ROOT / rel).is_file()]
    main_cpp = SRC_DIR / "main.cpp"
    if main_cpp.is_file():
        files.append(main_cpp)
    return files


def cmd_check(tc: Toolchain, args: argparse.Namespace) -> int:
    if args.clean and BUILD_DIR.exists():
        shutil.rmtree(BUILD_DIR)

    t0 = time.perf_counter()
    include_dirs = get_include_dirs()
    headers_digest = compute_headers_digest()
    flags = get_common_cxx_flags(tc, debug=False, strict=args.strict)

    ensure_abi_guard_obj(tc, flags, include_dirs, headers_digest)
    sources = collect_src_cpp_files()
    out_dir = OBJ_DIR / ("check_strict" if args.strict else "check")

    for src in sources:
        rel = src.relative_to(PROJECT_ROOT)
        log_info(f"Checking {rel} ...")
        ok, _, diag = compile_cpp_to_obj(
            tc, src, out_dir, flags, include_dirs, headers_digest, allow_cache=not args.clean
        )
        if not ok:
            log_err(f"Compile failed: {rel}\n{diag}")
            return 1
        if diag:
            print(diag)

    log_info(f"All {len(sources)} source files + ABI guard passed in {time.perf_counter() - t0:.2f}s.")
    return 0


def cmd_plugin(tc: Toolchain, args: argparse.Namespace) -> int:
    if args.clean and BUILD_DIR.exists():
        shutil.rmtree(BUILD_DIR)

    t0 = time.perf_counter()
    include_dirs = get_include_dirs()
    headers_digest = compute_headers_digest()
    flags = get_common_cxx_flags(tc, debug=args.debug, strict=False)

    # Validate --embed-blobs preconditions upfront before compiling
    res_obj = compile_rc_if_available(tc, force_embed_blobs=args.embed_blobs)
    abi_obj = ensure_abi_guard_obj(tc, flags, include_dirs, headers_digest)
    imgui_objs = build_imgui_objects(tc, flags, include_dirs, headers_digest)

    src_objs: List[Path] = []
    out_dir = OBJ_DIR / ("plugin_debug" if args.debug else "plugin_release")
    for src in collect_src_cpp_files():
        rel = src.relative_to(PROJECT_ROOT)
        log_info(f"Compiling {rel} ...")
        ok, obj, diag = compile_cpp_to_obj(
            tc, src, out_dir, flags, include_dirs, headers_digest, allow_cache=not args.clean
        )
        if not ok:
            log_err(f"Compile failed: {rel}\n{diag}")
            return 1
        src_objs.append(obj)

    out_dll = Path(args.output)
    if not out_dll.is_absolute():
        out_dll = (PROJECT_ROOT / out_dll).resolve()
    out_dll.parent.mkdir(parents=True, exist_ok=True)

    link_cmd: List[str] = [
        *tc.cxx_cmd,
        *get_target_flags(tc),
        "-shared",
        "-static-libgcc",
        "-static-libstdc++",
        "-Wl,--gc-sections",
        "-o",
        str(out_dll),
        str(abi_obj),
        *(str(o) for o in src_objs),
        *(str(o) for o in imgui_objs),
    ]
    if res_obj is not None:
        link_cmd.append(str(res_obj))
    link_cmd.extend(get_system_link_libs())

    log_info(f"Linking {out_dll.name} ...")
    proc = subprocess.run(link_cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if proc.returncode != 0:
        log_err(f"Link failed:\n{proc.stdout}\n{proc.stderr}")
        return 1

    log_info(f"Built {out_dll} ({out_dll.stat().st_size / 1024.0:.1f} KB) in {time.perf_counter() - t0:.2f}s.")
    return 0


def build_and_run_single_test(
    tc: Toolchain,
    test_cpp: Path,
    debug: bool,
    no_run: bool,
    test_args: Sequence[str],
) -> int:
    if not test_cpp.is_file():
        log_err(f"Test source not found: {test_cpp}")
        return 1

    t0 = time.perf_counter()
    include_dirs = get_include_dirs()
    headers_digest = compute_headers_digest()
    flags = get_common_cxx_flags(tc, debug=debug, strict=False)

    abi_obj = ensure_abi_guard_obj(tc, flags, include_dirs, headers_digest)
    imgui_objs = build_imgui_objects(tc, flags, include_dirs, headers_digest)
    imgui_lib = OBJ_DIR / ("imgui_dbg.a" if debug else "imgui_rel.a")
    create_static_archive(tc, imgui_lib, imgui_objs)

    mod_out = OBJ_DIR / ("mods_dbg" if debug else "mods_rel")
    mod_objs: List[Path] = []
    for rel in CORE_MODULE_SOURCES:
        src = PROJECT_ROOT / rel
        if not src.is_file():
            continue
        ok, obj, diag = compile_cpp_to_obj(tc, src, mod_out, flags, include_dirs, headers_digest)
        if not ok:
            log_err(f"Failed to compile module {rel}:\n{diag}")
            return 1
        mod_objs.append(obj)
    mods_lib = OBJ_DIR / ("mods_dbg.a" if debug else "mods_rel.a")
    create_static_archive(tc, mods_lib, mod_objs)

    test_out_dir = OBJ_DIR / ("tests_dbg" if debug else "tests_rel")
    ok, test_obj, diag = compile_cpp_to_obj(tc, test_cpp, test_out_dir, flags, include_dirs, headers_digest)
    if not ok:
        log_err(f"Failed to compile test {test_cpp.name}:\n{diag}")
        return 1

    exe_path = BUILD_DIR / "tests" / f"{test_cpp.stem}.exe"
    exe_path.parent.mkdir(parents=True, exist_ok=True)
    link_cmd: List[str] = [
        *tc.cxx_cmd,
        *get_target_flags(tc),
        "-static-libgcc",
        "-static-libstdc++",
        "-Wl,--gc-sections",
        "-o",
        str(exe_path),
        str(test_obj),
        str(abi_obj),
        str(mods_lib),
        str(imgui_lib),
        *get_system_link_libs(),
    ]
    proc = subprocess.run(link_cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if proc.returncode != 0:
        log_err(f"Failed to link {exe_path.name}:\n{proc.stdout}\n{proc.stderr}")
        return 1

    log_info(f"Built {exe_path.name} in {time.perf_counter() - t0:.2f}s.")
    if no_run:
        return 0

    log_info(f"Running {exe_path.name} ...")
    run_proc = subprocess.run([str(exe_path), *test_args], cwd=str(PROJECT_ROOT))
    if run_proc.returncode != 0:
        log_err(f"Test {exe_path.name} failed with exit code {run_proc.returncode}.")
        return run_proc.returncode
    log_info(f"Test {exe_path.name} PASSED.")
    return 0


def cmd_test(tc: Toolchain, args: argparse.Namespace, passthrough_args: Sequence[str]) -> int:
    test_path = Path(args.test_cpp)
    if not test_path.is_absolute():
        test_path = (PROJECT_ROOT / test_path).resolve()
    return build_and_run_single_test(tc, test_path, args.debug, args.no_run, passthrough_args)


def cmd_test_all(tc: Toolchain, args: argparse.Namespace) -> int:
    for rel in DEFAULT_RUNNABLE_TESTS:
        rc = build_and_run_single_test(tc, PROJECT_ROOT / rel, args.debug, no_run=False, test_args=[])
        if rc != 0:
            return rc
    for rel in DEFAULT_COMPILE_ONLY_TESTS:
        rc = build_and_run_single_test(tc, PROJECT_ROOT / rel, args.debug, no_run=True, test_args=[])
        if rc != 0:
            return rc
    log_info("All C++20 unit tests and compile checks PASSED.")
    return 0


def main(argv: Optional[List[str]] = None) -> int:
    raw_argv = list(sys.argv[1:] if argv is None else argv)
    passthrough_args: List[str] = []
    if "--" in raw_argv:
        sep_idx = raw_argv.index("--")
        passthrough_args = raw_argv[sep_idx + 1 :]
        raw_argv = raw_argv[:sep_idx]

    parser = argparse.ArgumentParser(
        description="Icefeather HUD Minimal (C++20) open-source build & test script."
    )
    parser.add_argument(
        "--compiler",
        default=None,
        help="Optional compiler path/name (`zig`, `clang++`, or full path). Auto-detects from ZIG_EXE / CXX / PATH.",
    )
    parser.add_argument(
        "--target",
        default=DEFAULT_TARGET_TRIPLE,
        help=f"Target triple passed to zig/clang++ (default: {DEFAULT_TARGET_TRIPLE}; pass '' for compiler default).",
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_check = sub.add_parser("check", help="Compile-check all src/ C++20 files and ABI guard.")
    p_check.add_argument("--strict", action="store_true", default=True, help="Enable -Werror (default: on).")
    p_check.add_argument("--no-strict", dest="strict", action="store_false", help="Disable -Werror.")
    p_check.add_argument("--clean", action="store_true", help="Clean build/ before compiling.")

    p_plugin = sub.add_parser("plugin", help="Build standalone x64 plugin DLL.")
    p_plugin.add_argument("--output", default=str(Path("build") / DEFAULT_DLL_NAME), help="Output DLL path.")
    p_plugin.add_argument("--debug", action="store_true", help="Build with -O0 -g.")
    p_plugin.add_argument("--clean", action="store_true", help="Clean build/ before compiling.")
    p_plugin.add_argument("--embed-blobs", action="store_true", help="Require optional RCDATA .deflate blobs and RC tool.")

    p_test = sub.add_parser("test", help="Build and run a single C++20 unit test (use `-- <args>` to pass test args).")
    p_test.add_argument("test_cpp", help="Path to test .cpp file.")
    p_test.add_argument("--debug", action="store_true", help="Build with -O0 -g.")
    p_test.add_argument("--no-run", action="store_true", help="Compile & link only.")

    p_all = sub.add_parser("test-all", help="Build and run all unit tests.")
    p_all.add_argument("--debug", action="store_true", help="Build with -O0 -g.")

    args = parser.parse_args(raw_argv)
    try:
        tc = detect_toolchain(args.compiler, target_triple=args.target)
        log_info(f"Using toolchain: {tc.kind} ({' '.join(tc.cxx_cmd)}, target={tc.target_triple or 'default'})")

        if args.command == "check":
            return cmd_check(tc, args)
        if args.command == "plugin":
            return cmd_plugin(tc, args)
        if args.command == "test":
            return cmd_test(tc, args, passthrough_args)
        if args.command == "test-all":
            return cmd_test_all(tc, args)
        return 1
    except Exception as exc:
        log_err(str(exc))
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
