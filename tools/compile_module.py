"""Compile the game module's sources in parallel and link tenchu_game.dll / tenchu_game.so.

Used by the player's first start: tools/make_module.ps1 on Windows (bundled Zig, or
clang-cl and lld-link in source checkouts), tools/make_module.sh on Linux ($CXX:
the bundled Zig's "zig c++" or clang++). The flags match the tenchu_game target in
CMakeLists.txt. Prints "[n/N] file" per finished unit and, on the first failure, that
unit's compiler output.

  compile_module.py --gen <generated dir> --out <module> --obj <dir> --include <dir>...
  compile_module.py unpack <archive.tar.xz> <dir>   (Linux: the bundled compiler, updates)

Android (docs/ANDROID_PORT.md): --android arm64-v8a|x86_64 --android-kit <dir> --zig <zig> builds
tenchu_game.so for the APK with the bundled Zig and the NDK pieces in the kit (make_android_kit.py),
on Windows or Linux.
"""
from __future__ import annotations

import argparse
import ctypes
import hashlib
import os
from pathlib import Path
import shlex
import subprocess
import sys
import threading
from concurrent.futures import ThreadPoolExecutor

FLAGS = ["/nologo", "/O2", "/Ob2", "/DNDEBUG", "-MD", "-std:c++20", "/EHsc", "/fp:strict",
         "/clang:-mssse3", "/clang:-msse4.1", "-Wno-everything",
         "/DNOMINMAX", "/DWIN32_LEAN_AND_MEAN", "/D_CRT_SECURE_NO_WARNINGS"]
LINUX_FLAGS = ["-std=c++20", "-O2", "-fPIC", "-DNDEBUG", "-ffp-model=strict", "-mssse3", "-msse4.1",
               "-fvisibility=hidden", "-w"]
WINDOWS = sys.platform == "win32"
ANDROID_TRIPLES = {"arm64-v8a": "aarch64-linux-android", "x86_64": "x86_64-linux-android"}
ANDROID_API = 30


def android_setup(abi: str, kit: Path, zig: Path) -> tuple[list[str], list[str], list[str]]:
    """Compiler, compile flags and link command (without inputs/output) for an Android module."""
    triple = ANDROID_TRIPLES[abi]
    include = kit / "include"
    lib = kit / "lib" / triple
    compiler = [str(zig), "c++", "-target", triple]
    # libc++'s headers must come before the compiler's own (an -I directory precedes -isystem).
    flags = ["-std=c++20", "-O2", "-fPIC", "-DNDEBUG", "-ffp-model=strict", "-fvisibility=hidden", "-w",
             "-U__ANDROID_API__", f"-D__ANDROID_API__={ANDROID_API}", "-nostdinc++", "-nostdlibinc",
             f"-I{include / 'c++' / 'v1'}", "-isystem", str(include / triple), "-isystem", str(include)]
    if abi == "x86_64":
        flags += ["-mssse3", "-msse4.1"]
    link = [str(zig), "ld.lld", "-m", "aarch64linux" if abi == "arm64-v8a" else "elf_x86_64", "-shared",
            "-soname", "tenchu_game.so", "--eh-frame-hdr", "--hash-style=gnu", "--build-id=sha1", "-z", "now",
            "-z", "relro", "-z", "max-page-size=16384", "-Bsymbolic", "--no-undefined", "-s"]
    tail = [str(lib / name) for name in ("libc++_static.a", "libc++abi.a", "libunwind.a")]
    tail += [str(next(lib.glob("libclang_rt.builtins-*-android.a")))]
    tail += [str(lib / name) for name in ("libc.so", "libm.so", "libdl.so", "crtend_so.o")]
    return compiler, flags, link + ["@head", str(lib / "crtbegin_so.o"), "@tail"] + tail


def physical_memory_gb() -> float:
    if not WINDOWS:
        try:
            return os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_PHYS_PAGES") / (1 << 30)
        except (ValueError, OSError):
            return 8.0
    class Status(ctypes.Structure):
        _fields_ = [("length", ctypes.c_ulong), ("load", ctypes.c_ulong), ("total", ctypes.c_ulonglong),
                    ("available", ctypes.c_ulonglong), ("page_total", ctypes.c_ulonglong),
                    ("page_available", ctypes.c_ulonglong), ("virtual_total", ctypes.c_ulonglong),
                    ("virtual_available", ctypes.c_ulonglong), ("extended", ctypes.c_ulonglong)]
    status = Status()
    status.length = ctypes.sizeof(Status)
    if not ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)):
        return 8.0
    return status.total / (1 << 30)


def content_hash(sources: list[Path], include_dirs: list[Path], compiler: list[str], flags=None) -> str:
    """What the module is compiled from: every source, every header the includes can reach and
    the compiler command. An update that changes only the scripts around the build leaves it
    the same, and the module built before is kept."""
    digest = hashlib.sha256()
    digest.update(repr((compiler, flags if flags is not None else FLAGS if WINDOWS else LINUX_FLAGS)).encode())
    files = sorted(set(sources) | {header for directory in include_dirs for header in directory.rglob("*.h")})
    for path in files:
        digest.update(path.name.encode() + b"\0")
        digest.update(path.read_bytes())
    return digest.hexdigest()


def unpack(archive: Path, directory: Path) -> int:
    """Unpacks a .tar.xz with Python's tarfile (systems whose tar has no xz)."""
    import tarfile
    directory.mkdir(parents=True, exist_ok=True)
    with tarfile.open(archive, "r:*") as tar:
        if hasattr(tarfile, "data_filter"):
            tar.extractall(directory, filter="tar")
        else:
            tar.extractall(directory)
    return 0


def main() -> int:
    if len(sys.argv) == 4 and sys.argv[1] == "unpack":
        return unpack(Path(sys.argv[2]), Path(sys.argv[3]))
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--gen", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--obj", type=Path, required=True)
    parser.add_argument("--include", type=Path, action="append", default=[])
    parser.add_argument("--extra", type=Path, action="append", default=[], help="additional source")
    parser.add_argument("--zig", type=Path, help="portable Windows compiler (no Visual Studio or SDK required)")
    parser.add_argument("--android", choices=sorted(ANDROID_TRIPLES), help="build for Android (needs --zig)")
    parser.add_argument("--android-kit", type=Path, help="the unpacked tools/android_kit.tar.xz")
    args = parser.parse_args()
    if args.android and (not args.zig or not args.android_kit):
        parser.error("--android needs --zig and --android-kit")

    sources = [args.gen / line.strip()
               for line in (args.gen / "sources.txt").read_text(encoding="utf-8").splitlines() if line.strip()]
    sources += args.extra
    compiler = ["clang-cl"] if WINDOWS else shlex.split(os.environ.get("CXX", "clang++"))
    portable_windows = WINDOWS and args.zig is not None
    flags = FLAGS if WINDOWS else LINUX_FLAGS
    if portable_windows:
        compiler = [str(args.zig.resolve()), "c++", "-target", "x86_64-windows-gnu"]
        flags = ["-std=c++20", "-O2", "-DNDEBUG", "-ffp-model=strict", "-mssse3", "-msse4.1",
                 "-DNOMINMAX", "-DWIN32_LEAN_AND_MEAN", "-w"]
    link_flags = ["-static-libstdc++", "-static-libgcc"] if portable_windows else ["-Wl,-Bsymbolic"]
    android_link: list[str] = []
    if args.android:
        compiler, flags, android_link = android_setup(args.android, args.android_kit.resolve(), args.zig.resolve())
        portable_windows = False
        version = (args.android_kit / "VERSION").read_text(encoding="utf-8").strip()
        link_flags = [version] + android_link
    content = content_hash(sources, [args.gen] + args.include, compiler,
                           flags + (link_flags if portable_windows or args.android else []))
    stamp = args.out.with_name(args.out.name + ".content")
    if args.out.exists() and stamp.exists() and stamp.read_text().strip() == content:
        print(f"# The game code is unchanged: keeping {args.out.name}", flush=True)
        return 0
    stamp.unlink(missing_ok=True)
    # Largest first: the long units start early and the tail stays short.
    sources.sort(key=lambda path: path.stat().st_size, reverse=True)
    args.obj.mkdir(parents=True, exist_ok=True)
    includes = [f"-I{directory}" for directory in [args.gen] + args.include]
    # A big unit can take over a gigabyte to compile.
    jobs = max(1, min(os.cpu_count() or 4, int(physical_memory_gb() // 1.5)))
    print(f"# Compiling {len(sources)} files ({jobs} at a time)", flush=True)

    failed = threading.Event()
    lock = threading.Lock()
    done = [0]

    suffix = ".obj" if WINDOWS and not args.android else ".o"

    def compile_one(source: Path) -> None:
        if failed.is_set():
            return
        target = args.obj / (source.stem + suffix)
        command = (["clang-cl", *FLAGS, *includes, "-c", str(source), f"/Fo{target}"]
                   if WINDOWS and not portable_windows and not args.android else
                   [*compiler, *flags, *includes, "-c", str(source), "-o", str(target)])
        result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        with lock:
            if result.returncode:
                if not failed.is_set():
                    sys.stdout.write(result.stdout.decode(errors="replace"))
                    print(f"compiling {source.name} failed (exit {result.returncode})", flush=True)
                failed.set()
            else:
                done[0] += 1
                print(f"[{done[0]}/{len(sources)}] {source.name}", flush=True)

    with ThreadPoolExecutor(jobs) as pool:
        list(pool.map(compile_one, sources))
    if failed.is_set():
        return 1

    print("# Linking", flush=True)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    if args.android:
        temporary = args.out.with_name(args.out.name + ".tmp")
        response = args.obj / "link.rsp"
        response.write_text("\n".join('"' + str(args.obj / (source.stem + suffix)).replace("\\", "/") + '"'
                                      for source in sources), encoding="utf-8")
        head = android_link.index("@head")
        command = (android_link[:head] + ["-o", str(temporary), android_link[head + 1], f"@{response}"] +
                   android_link[android_link.index("@tail") + 1:])
        result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if result.returncode:
            sys.stdout.write(result.stdout.decode(errors="replace"))
            print(f"linking {args.out.name} failed", flush=True)
            return 1
        with temporary.open("rb") as library:
            if library.read(4) != b"\x7fELF":
                print("The compiler did not produce an Android library.", flush=True)
                return 1
        os.replace(temporary, args.out)
        stamp.write_text(content)
        return 0
    if not WINDOWS or portable_windows:
        temporary = args.out.with_suffix(".tmp.dll") if portable_windows else args.out.with_name(args.out.name + ".tmp")
        response = args.obj / "link.rsp"
        quote = (lambda s: '"' + s.replace('\\', '/') + '"') if portable_windows else shlex.quote
        response.write_text("\n".join(quote(str(args.obj / (source.stem + suffix))) for source in sources),
                            encoding="utf-8")
        # Its own symbols bind inside it (the runtime defines some of the same names).
        # Zig's Windows link also writes an import library (named after an object) beside the DLL:
        # nothing loads it, so it goes.
        libraries_before = set(args.out.parent.glob("*.lib")) if portable_windows else set()
        result = subprocess.run([*compiler, "-shared", "-s", *link_flags, "-o", str(temporary), f"@{response}"],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if portable_windows:
            for leftover in set(args.out.parent.glob("*.lib")) - libraries_before:
                leftover.unlink(missing_ok=True)
        if result.returncode:
            sys.stdout.write(result.stdout.decode(errors="replace"))
            print(f"linking {args.out.name} failed", flush=True)
            return 1
        if portable_windows:
            with temporary.open("rb") as dll:
                if dll.read(2) != b"MZ":
                    print("The compiler did not produce a Windows DLL.", flush=True)
                    return 1
        os.replace(temporary, args.out)
        stamp.write_text(content)
        return 0
    temporary = args.out.with_suffix(".tmp.dll")
    response = args.obj / "link.rsp"
    # lld-link reads response files as UTF-8 (the user folder may have any characters).
    response.write_text("\n".join(f'"{args.obj / (source.stem + ".obj")}"' for source in sources), encoding="utf-8")
    result = subprocess.run(["lld-link", "/nologo", "/DLL", "/OPT:REF", "/OPT:NOICF", f"/OUT:{temporary}",
                             f"@{response}"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if result.returncode:
        sys.stdout.write(result.stdout.decode(errors="replace"))
        print("linking tenchu_game.dll failed", flush=True)
        return 1
    for leftover in (temporary.with_suffix(".lib"), temporary.with_suffix(".exp")):
        leftover.unlink(missing_ok=True)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    os.replace(temporary, args.out)
    stamp.write_text(content)
    return 0


if __name__ == "__main__":
    sys.exit(main())
