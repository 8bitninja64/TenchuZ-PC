"""Make tools/android_kit.tar.xz: the pieces of the Android NDK that the bundled Zig needs to build
the Android game module on a player's PC (docs/ANDROID_PORT.md, option A). No game code.

  make_android_kit.py <ndk root> <out.tar.xz> [--abi arm64-v8a --abi x86_64]

Layout (android-kit/): include/c++/v1 (libc++ headers), include/ (bionic headers, only the
architectures packed), lib/<triple>/ (libc++_static.a, libc++abi.a, libunwind.a, compiler-rt
builtins, the API 30 crtbegin_so.o/crtend_so.o and libc/libm/libdl link stubs), NOTICE files and
VERSION (the NDK revision). The NDK's licenses (Apache-2.0 with LLVM exception, BSD) allow this.
"""
from __future__ import annotations

import argparse
import io
import tarfile
from pathlib import Path

API = 30
TRIPLES = {"arm64-v8a": "aarch64-linux-android", "x86_64": "x86_64-linux-android"}
OTHER_ARCH_DIRS = {"aarch64-linux-android", "arm-linux-androideabi", "i686-linux-android",
                   "riscv64-linux-android", "x86_64-linux-android"}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ndk", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--abi", action="append", choices=sorted(TRIPLES))
    args = parser.parse_args()
    abis = args.abi or ["arm64-v8a", "x86_64"]
    prebuilt = args.ndk / "toolchains" / "llvm" / "prebuilt" / "linux-x86_64"
    sysroot = prebuilt / "sysroot"
    include = sysroot / "usr" / "include"
    revision = next((line.split("=", 1)[1].strip() for line in
                     (args.ndk / "source.properties").read_text().splitlines() if line.startswith("Pkg.Revision")), "")
    if not include.is_dir() or not revision:
        raise SystemExit(f"not an NDK: {args.ndk}")
    clang_lib = next((prebuilt / "lib" / "clang").iterdir()) / "lib" / "linux"

    files: list[tuple[Path, str]] = []
    for path in sorted(include.rglob("*")):
        if not path.is_file():
            continue
        relative = path.relative_to(include)
        top = relative.parts[0]
        if top in OTHER_ARCH_DIRS and top not in {TRIPLES[abi] for abi in abis}:
            continue
        files.append((path, f"include/{relative.as_posix()}"))
    for abi in abis:
        triple = TRIPLES[abi]
        arch = triple.split("-")[0]
        lib = sysroot / "usr" / "lib" / triple
        pieces = [lib / "libc++_static.a", lib / "libc++abi.a", clang_lib / arch / "libunwind.a",
                  clang_lib / f"libclang_rt.builtins-{arch}-android.a"]
        pieces += [lib / str(API) / name for name in ("crtbegin_so.o", "crtend_so.o", "libc.so", "libm.so", "libdl.so")]
        for piece in pieces:
            if not piece.is_file():
                raise SystemExit(f"missing in the NDK: {piece}")
            files.append((piece, f"lib/{triple}/{piece.name}"))
    for notice in ("NOTICE", "NOTICE.toolchain"):
        if (args.ndk / notice).is_file():
            files.append((args.ndk / notice, notice))

    args.out.parent.mkdir(parents=True, exist_ok=True)
    temporary = args.out.with_name(args.out.name + ".tmp")
    # Reproducible: fixed order, times and owners.
    with tarfile.open(temporary, "w:xz", preset=9) as tar:
        def add(name: str, data: bytes) -> None:
            info = tarfile.TarInfo(f"android-kit/{name}")
            info.size, info.mtime, info.mode = len(data), 0, 0o644
            tar.addfile(info, io.BytesIO(data))
        for path, name in files:
            add(name, path.read_bytes())
        add("VERSION", f"NDK {revision}, API {API}, {' '.join(abis)}\n".encode())
    temporary.replace(args.out)
    print(f"{args.out}: {len(files)} files, NDK {revision}, {args.out.stat().st_size / 1e6:.1f} MB")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
