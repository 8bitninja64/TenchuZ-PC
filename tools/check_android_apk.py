"""Check a built Android APK before it is published (CI, docs/ANDROID_PORT.md): the runtime and
its libraries for one ABI are there, every native library is for that ABI and needs only libraries
in the APK or Android's public NDK system libraries, the runtime carries the expected version, every
bundled component's license is in assets/licenses/, and
nothing game-derived (the game module, disc files) is inside.

  check_android_apk.py <apk> [expected version]
"""
from __future__ import annotations

import argparse
import struct
import sys
import zipfile
from pathlib import Path

REQUIRED = ["libmain.so", "libSDL3.so", "libdxvk_d3d11.so", "libdxvk_dxgi.so", "libvkd3d-shader.so",
            "libavcodec-tenchu.so", "libavformat-tenchu.so", "libavutil-tenchu.so"]
# Android's stable NDK system libraries the APK's libraries may link against.
SYSTEM = {"libc.so", "libm.so", "libdl.so", "liblog.so", "libandroid.so", "libz.so", "libOpenSLES.so",
          "libaaudio.so", "libGLESv1_CM.so", "libGLESv2.so", "libGLESv3.so", "libEGL.so", "libvulkan.so",
          "libnativewindow.so", "libsync.so", "libjnigraphics.so", "libmediandk.so", "libcamera2ndk.so", "libamidi.so"}
# arm64: Turnip (Mesa's Adreno Vulkan driver) and libadrenotools' hooks (app/android_vulkan.cpp).
REQUIRED_ARM64 = ["libvulkan_freedreno.so", "libhook_impl.so", "libmain_hook.so", "libfile_redirect_hook.so",
                  "libgsl_alloc_hook.so"]
# Turnip runs inside adrenotools' linker namespace, which reaches these platform libraries too (as
# Qualcomm's own driver does); only the driver may need them.
DRIVER_SYSTEM = {"libhardware.so", "libsync.so"}
MACHINES = {"arm64-v8a": 183, "x86_64": 62}  # ELF e_machine: EM_AARCH64, EM_X86_64
FORBIDDEN = ("tenchu_game.so", ".xex", "ppc_recomp", ".iso", "default.xex")


def needed_libraries(data: bytes) -> list[str]:
    """DT_NEEDED entries of a 64-bit little-endian ELF shared library."""
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        raise ValueError("not a 64-bit little-endian ELF file")
    shoff, = struct.unpack_from("<Q", data, 0x28)
    shentsize, shnum = struct.unpack_from("<HH", data, 0x3A)
    sections = [struct.unpack_from("<IIQQQQIIQQ", data, shoff + i * shentsize) for i in range(shnum)]
    for _name, kind, _flags, _addr, offset, size, link, _info, _align, entsize in sections:
        if kind != 6:  # SHT_DYNAMIC
            continue
        strings = sections[link]
        names = []
        for entry in range(size // (entsize or 16)):
            tag, value = struct.unpack_from("<qQ", data, offset + entry * (entsize or 16))
            if tag == 0:
                break
            if tag == 1:  # DT_NEEDED
                start = strings[4] + value
                names.append(data[start:data.index(b"\0", start)].decode())
        return names
    return []


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("apk", type=Path)
    parser.add_argument("expected_version", nargs="?")
    args = parser.parse_args()
    problems: list[str] = []
    with zipfile.ZipFile(args.apk) as apk:
        names = apk.namelist()
        for name in names:
            if any(part in name.lower() for part in FORBIDDEN):
                problems.append(f"game-derived file in the APK: {name}")
        abis = sorted({name.split("/")[1] for name in names if name.startswith("lib/") and name.count("/") == 2})
        if len(abis) != 1 or abis[0] not in MACHINES:
            problems.append(f"expected native libraries for exactly one supported ABI, found {abis}")
            abi = None
        else:
            abi = abis[0]
        if "AndroidManifest.xml" not in names or not any(name.startswith("classes") for name in names):
            problems.append("no manifest or no compiled Java code (SDL's activity)")
        if abi:
            libraries = {name.split("/")[2]: name for name in names if name.startswith(f"lib/{abi}/")}
            components = ["tenchuz-recomp", "SDL3", "dxvk", "vkd3d", "ffmpeg", "imgui", "monocypher"]
            if abi == "arm64-v8a":
                components += ["turnip", "adrenotools"]
            for component in components:
                if not any(name.startswith(f"assets/licenses/{component}/") for name in names):
                    problems.append(f"no license files for {component} (assets/licenses/{component}/)")
            for required in REQUIRED + (REQUIRED_ARM64 if abi == "arm64-v8a" else []):
                if required not in libraries:
                    problems.append(f"missing lib/{abi}/{required}")
            for library, path in sorted(libraries.items()):
                data = apk.read(path)
                try:
                    machine, = struct.unpack_from("<H", data, 0x12)
                    if machine != MACHINES[abi]:
                        problems.append(f"{library} is for ELF machine {machine}, not {abi}")
                    for dependency in needed_libraries(data):
                        allowed = SYSTEM | DRIVER_SYSTEM if library == "libvulkan_freedreno.so" else SYSTEM
                        if dependency not in libraries and dependency not in allowed:
                            problems.append(f"{library} needs {dependency}, which is neither in the APK nor a system library")
                except (ValueError, struct.error) as error:
                    problems.append(f"{library}: {error}")
            if args.expected_version and "libmain.so" in libraries:
                # update_check.cpp embeds TENCHU_VERSION as a string literal.
                marker = args.expected_version.encode() + b"\0"
                if marker not in apk.read(libraries["libmain.so"]):
                    problems.append(f"libmain.so does not contain the version {args.expected_version!r}")
    for problem in problems:
        print(f"APK check: {problem}", file=sys.stderr)
    if problems:
        return 1
    print(f"APK check passed: {args.apk.name} ({abi}, {len(names)} entries)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
