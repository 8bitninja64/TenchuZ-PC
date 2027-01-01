cmake_minimum_required(VERSION 3.24)
project(TenchuZRecomp LANGUAGES CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT (WIN32 OR CMAKE_SYSTEM_NAME MATCHES "^(Linux|Android)$"))
    message(FATAL_ERROR "Tenchu Z Recomp requires 64-bit Windows, Linux or Android")
endif()
# Android (docs/ANDROID_PORT.md): the NDK's toolchain file, ANDROID_ABI x86_64 or arm64-v8a,
# dependencies from tools/setup_android_deps.sh; the app is libmain.so inside android/'s APK.
if(ANDROID)
    set(TENCHU_ANDROID_DEPS "${CMAKE_SOURCE_DIR}/build/deps-android-${ANDROID_ABI}")
endif()
if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "Use Clang (Windows: the ClangCL toolset, -T ClangCL); generated code relies on Clang extensions")
endif()
# Linux: Direct3D 11 through DXVK-native, HLSL through vkd3d-shader, window/audio/input
# through SDL3 (tools/setup_linux_deps.sh builds them into build/deps-linux).
if(WIN32)
    set(TENCHU_DEPS "${CMAKE_SOURCE_DIR}/build/deps")
else()
    if(ANDROID)
        set(TENCHU_DEPS "${TENCHU_ANDROID_DEPS}" CACHE PATH "Android dependencies (tools/setup_android_deps.sh)")
    else()
        set(TENCHU_DEPS "${CMAKE_SOURCE_DIR}/build/deps-linux" CACHE PATH "Linux dependencies (tools/setup_linux_deps.sh)")
    endif()
    set(TENCHU_DXVK "${TENCHU_DEPS}/dxvk")
    set(TENCHU_VKD3D "${TENCHU_DEPS}/vkd3d")
    # Windows types and the small Win32 calls the host code uses (runtime/platform/win32_compat.h).
    set(TENCHU_COMPAT_OPTIONS -include "${CMAKE_SOURCE_DIR}/runtime/platform/win32_compat.h")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(CMAKE_GENERATOR MATCHES "Visual Studio")
    add_compile_options(/MP)
endif()

set(TENCHU_GENERATED_DIR "${CMAKE_SOURCE_DIR}/build/generated" CACHE PATH "XenonRecomp output (tools/recompile.py)")
set(TENCHU_SIMDE_DIR "${CMAKE_SOURCE_DIR}/../_Tools/XenonRecomp-tenchu/thirdparty/simde" CACHE PATH "simde headers")
if(NOT EXISTS "${TENCHU_SIMDE_DIR}/x86/avx.h")
    message(FATAL_ERROR "simde is missing at ${TENCHU_SIMDE_DIR}: run tools/build.ps1 (or python tools/setup_generator.py)")
endif()
if(WIN32)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    add_compile_options(/EHsc)
else()
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    # x86-64 needs the SSE flags for the vector code; ARM64 (Android investigation) gets NEON
    # through SIMDe without any.
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
        add_compile_options(-msse4.1)
        set(TENCHU_X86_FLAGS -mssse3 -msse4.1)
    endif()
    add_compile_options(-g -fno-strict-aliasing)
endif()

# Translated game code: the game module (tenchu_game.dll, runtime/guest/module_abi.h),
# built when tools/recompile.py has generated its sources. Players build it on first start
# with tools/make_module.ps1, which must use the same flags.
if(EXISTS "${TENCHU_GENERATED_DIR}/sources.cmake")
    include("${TENCHU_GENERATED_DIR}/sources.cmake")
    add_library(tenchu_game SHARED ${TENCHU_PPC_SOURCES} runtime/guest/module_rt.cpp)
    target_include_directories(tenchu_game PRIVATE "${TENCHU_GENERATED_DIR}" "${CMAKE_SOURCE_DIR}/runtime/guest"
                               "${TENCHU_SIMDE_DIR}")
    # Debugging: per-function entry counts (control commands countstart/countstop). Costs a
    # test in every guest call, so it is off by default.
    option(TENCHU_ENTRY_COUNTS "Count guest function entries (debugging)" OFF)
    if(TENCHU_ENTRY_COUNTS)
        target_compile_definitions(tenchu_game PRIVATE TENCHU_ENTRY_COUNTS)
    endif()
    # Exact floating point; SSSE3 byte shuffles are exact and fast.
    if(WIN32)
        target_compile_options(tenchu_game PRIVATE /fp:strict /clang:-mssse3 /clang:-msse4.1 -Wno-everything /Z7)
        target_link_options(tenchu_game PRIVATE /DEBUG /OPT:REF /OPT:NOICF)
    else()
        target_compile_options(tenchu_game PRIVATE -ffp-model=strict ${TENCHU_X86_FLAGS} -Wno-everything -fvisibility=hidden)
        set_target_properties(tenchu_game PROPERTIES PREFIX "")  # tenchu_game.so
        # Its own symbols bind inside it (the runtime defines some of the same names).
        target_link_options(tenchu_game PRIVATE -Wl,-Bsymbolic -Wl,--no-undefined)
    endif()
endif()

# The Esc menu's "Buy me a coffee" mug (assets/ko-fi/README.md), built into the program.
set(TENCHU_MUG "${CMAKE_SOURCE_DIR}/assets/ko-fi/rainbow-mug.png")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${TENCHU_MUG}")
file(READ "${TENCHU_MUG}" TENCHU_MUG_BYTES HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," TENCHU_MUG_BYTES "${TENCHU_MUG_BYTES}")
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/coffee_mug.cpp" @ONLY CONTENT [[#include <cstddef>
extern const unsigned char kCoffeeMugPng[] = {@TENCHU_MUG_BYTES@};
extern const size_t kCoffeeMugPngSize = sizeof(kCoffeeMugPng);
]])

# Kernel, devices and host integration. An object library: the host functions register
# themselves by name (runtime/guest/host.h), so no object may be dropped.
add_library(TenchuRuntime OBJECT
    runtime/kernel/memory.cpp
    runtime/kernel/fault.cpp
    runtime/platform/crypto.cpp
    runtime/kernel/xex.cpp
    runtime/kernel/kernel.cpp
    runtime/kernel/control.cpp
    runtime/kernel/host_profiler.cpp
    runtime/host/settings.cpp
    runtime/host/achievements.cpp
    runtime/host/aspect.cpp
    runtime/host/input.cpp
    runtime/host/gamepad.cpp
    runtime/host/touch_pad.cpp
    runtime/host/overlay.cpp
    runtime/host/native_text.cpp
    runtime/host/launcher_art.cpp
    runtime/host/launcher_link.cpp
    runtime/host/menu_look.cpp
    "${CMAKE_BINARY_DIR}/coffee_mug.cpp"
    runtime/host/recomp_options.cpp
    runtime/host/update_check.cpp
    runtime/kernel/kernel_data.cpp
    runtime/kernel/format.cpp
    runtime/kernel/imports_ke.cpp
    runtime/kernel/imports_rtl.cpp
    runtime/kernel/imports_io.cpp
    runtime/kernel/zip_mods.cpp
    runtime/kernel/mod_manager.cpp
    runtime/kernel/play_as.cpp
    runtime/kernel/xmesh.cpp
    runtime/kernel/imports_xam.cpp
    runtime/kernel/imports_net.cpp
    runtime/net/config.cpp
    runtime/net/identity.cpp
    runtime/net/presence.cpp
    runtime/net/session.cpp
    runtime/net/steam.cpp
    runtime/third_party/monocypher/monocypher.c
    runtime/kernel/diagnostics.cpp
    runtime/kernel/native_overrides.cpp
    runtime/kernel/blood.cpp
    runtime/kernel/blood_splatter.cpp
    runtime/kernel/blood_sword.cpp
    runtime/kernel/stage_scene.cpp
    runtime/kernel/light_scene.cpp
    runtime/kernel/cheats.cpp
    runtime/kernel/native_options.cpp
    runtime/kernel/mmio_fault.cpp
    runtime/kernel/host_registry.cpp
    runtime/kernel/module_loader.cpp
    runtime/kernel/xdvdfs.cpp
    runtime/gpu/null_gpu.cpp
    runtime/gpu/ray_tree.cpp
    runtime/gpu/d3d11/ray_light.cpp
    runtime/gpu/d3d11/round_outline.cpp
    runtime/gpu/gpu_progress.cpp
    runtime/gpu/d3d11/renderer.cpp
    runtime/gpu/d3d11/xenos_backend.cpp
    runtime/gpu/d3d11/shader_cache.cpp
    runtime/gpu/effect_shaders.cpp
    runtime/gpu/d3d11/texture_cache.cpp
    runtime/gpu/d3d11/texture_replace.cpp
    runtime/gpu/d3d11/blood_decals.cpp
    runtime/gpu/d3d11/surface_maps.cpp
    runtime/gpu/d3d11/night_sky.cpp
    runtime/gpu/d3d11/weather_effects.cpp
    runtime/gpu/d3d11/post_effects.cpp
    runtime/gpu/d3d11/lava_floor_log.cpp
    runtime/gpu/d3d11/perf_log.cpp
    runtime/gpu/d3d11/button_prompts.cpp
    runtime/audio/audio_driver.cpp
    runtime/audio/weather_sound.cpp
    runtime/audio/xma.cpp
    runtime/movie/movie_player.cpp)
target_include_directories(TenchuRuntime PUBLIC "${CMAKE_SOURCE_DIR}/runtime" "${TENCHU_SIMDE_DIR}")
include(cmake/SmaaShader.cmake)
target_include_directories(TenchuRuntime PRIVATE "${TENCHU_SMAA_DIR}")
# Monocypher (Ed25519 for the player identity, BSD-2/CC0) compiles as C++ like the rest.
set_source_files_properties(runtime/third_party/monocypher/monocypher.c PROPERTIES LANGUAGE CXX)
if(WIN32)
    target_compile_options(TenchuRuntime PRIVATE /clang:-msse4.1 -Wno-unused-parameter /Z7)
else()
    target_sources(TenchuRuntime PRIVATE runtime/platform/d3dcompile_vkd3d.cpp runtime/platform/window_sdl.cpp)
    target_compile_options(TenchuRuntime PRIVATE -Wno-unused-parameter ${TENCHU_COMPAT_OPTIONS})
endif()
# The version the F1 menu's updater compares with the latest release: the tag for releases.
include(cmake/BuildVersion.cmake)
set_source_files_properties(runtime/host/update_check.cpp PROPERTIES COMPILE_DEFINITIONS "TENCHU_VERSION=\"${TENCHU_VERSION}\"")
if(WIN32)
    target_link_libraries(TenchuRuntime PUBLIC TenchuXenos ws2_32 iphlpapi winhttp bcrypt synchronization xinput winmm shell32 ole32 d3d11 dxgi d3dcompiler xaudio2 dbghelp)
else()
    # DXVK-native (d3d11, dxgi and their Windows-compatible headers) and vkd3d-shader.
    if(NOT EXISTS "${TENCHU_DXVK}/include/dxvk/d3d11.h" OR NOT EXISTS "${TENCHU_VKD3D}/include/vkd3d/vkd3d_shader.h")
        message(FATAL_ERROR "DXVK-native or vkd3d is missing in ${TENCHU_DEPS}: run tools/setup_linux_deps.sh")
    endif()
    target_include_directories(TenchuRuntime PUBLIC "${TENCHU_DXVK}/include/dxvk" "${TENCHU_VKD3D}/include/vkd3d")
    target_link_libraries(TenchuRuntime PUBLIC TenchuXenos "${TENCHU_DXVK}/lib/libdxvk_d3d11.so"
        "${TENCHU_DXVK}/lib/libdxvk_dxgi.so" "${TENCHU_VKD3D}/lib/libvkd3d-shader.so" dl)
    if(ANDROID)
        target_link_libraries(TenchuRuntime PUBLIC android log)
    else()
        target_link_libraries(TenchuRuntime PUBLIC pthread)
    endif()
endif()

# FFmpeg (XMA and WMV decoding), built by tools/build_xma_codec.py.
set(TENCHU_FFMPEG "${TENCHU_DEPS}/ffmpeg")
if(NOT EXISTS "${TENCHU_FFMPEG}/include/libavcodec/avcodec.h")
    message(FATAL_ERROR "FFmpeg is missing: run python tools/build_xma_codec.py")
endif()
target_include_directories(TenchuRuntime PUBLIC "${TENCHU_FFMPEG}/include")
if(WIN32)
    target_link_libraries(TenchuRuntime PUBLIC
        "${TENCHU_FFMPEG}/lib/avcodec-tenchu.lib" "${TENCHU_FFMPEG}/lib/avutil-tenchu.lib"
        "${TENCHU_FFMPEG}/lib/avformat-tenchu.lib")
    file(GLOB TENCHU_FFMPEG_DLLS "${TENCHU_FFMPEG}/bin/*.dll")
else()
    target_link_libraries(TenchuRuntime PUBLIC
        "${TENCHU_FFMPEG}/lib/libavcodec-tenchu.so" "${TENCHU_FFMPEG}/lib/libavutil-tenchu.so"
        "${TENCHU_FFMPEG}/lib/libavformat-tenchu.so")
    file(GLOB TENCHU_FFMPEG_DLLS "${TENCHU_FFMPEG}/lib/lib*-tenchu.so.*" "${TENCHU_DXVK}/lib/libdxvk_d3d11.so.0"
        "${TENCHU_DXVK}/lib/libdxvk_dxgi.so.0" "${TENCHU_VKD3D}/lib/libvkd3d-shader.so.1")
endif()

# Dear ImGui (F1 menu), fetched by tools/fetch_imgui.py.
set(TENCHU_IMGUI "${CMAKE_SOURCE_DIR}/build/deps/imgui")
if(NOT EXISTS "${TENCHU_IMGUI}/imgui.h")
    message(FATAL_ERROR "Dear ImGui is missing: run python tools/fetch_imgui.py")
endif()
add_library(TenchuImGui STATIC
    ${TENCHU_IMGUI}/imgui.cpp ${TENCHU_IMGUI}/imgui_draw.cpp ${TENCHU_IMGUI}/imgui_tables.cpp
    ${TENCHU_IMGUI}/imgui_widgets.cpp ${TENCHU_IMGUI}/backends/imgui_impl_dx11.cpp)
if(WIN32)
    target_sources(TenchuImGui PRIVATE ${TENCHU_IMGUI}/backends/imgui_impl_win32.cpp)
else()
    target_sources(TenchuImGui PRIVATE ${TENCHU_IMGUI}/backends/imgui_impl_sdl3.cpp)
    target_include_directories(TenchuImGui PRIVATE "${TENCHU_DXVK}/include/dxvk" "${TENCHU_DEPS}/SDL3/include")
endif()
target_include_directories(TenchuImGui PUBLIC "${TENCHU_IMGUI}")
# The menu reads controllers itself (SDL); the Win32 backend's XInput polling stays out.
target_compile_definitions(TenchuImGui PUBLIC IMGUI_IMPL_WIN32_DISABLE_GAMEPAD)
target_compile_options(TenchuImGui PRIVATE -Wno-everything)
target_link_libraries(TenchuRuntime PUBLIC TenchuImGui)

# SDL3 (game controllers), fetched by tools/fetch_sdl.py.
set(TENCHU_SDL "${TENCHU_DEPS}/SDL3")
if(NOT EXISTS "${TENCHU_SDL}/include/SDL3/SDL.h")
    message(FATAL_ERROR "SDL3 is missing: run python tools/fetch_sdl.py (Linux: tools/setup_linux_deps.sh)")
endif()
target_include_directories(TenchuRuntime PUBLIC "${TENCHU_SDL}/include")
if(WIN32)
    target_link_libraries(TenchuRuntime PUBLIC "${TENCHU_SDL}/lib/x64/SDL3.lib")
    list(APPEND TENCHU_FFMPEG_DLLS "${TENCHU_SDL}/lib/x64/SDL3.dll")
else()
    target_link_libraries(TenchuRuntime PUBLIC "${TENCHU_SDL}/lib/libSDL3.so")
    if(ANDROID)
        set(TENCHU_FFMPEG_DLLS "")  # tools/build_android.sh collects the APK's libraries
    else()
        list(APPEND TENCHU_FFMPEG_DLLS "${TENCHU_SDL}/lib/libSDL3.so.0")
    endif()
endif()
list(APPEND TENCHU_FFMPEG_DLLS "${CMAKE_SOURCE_DIR}/assets/gamecontrollerdb.txt")

if(ANDROID)
    # SDL's activity loads libmain.so and calls its SDL_main.
    add_library(TenchuZ SHARED app/main.cpp app/boot.cpp app/android_vulkan.cpp app/android_soft_present.cpp app/android_touch.cpp)
    set_target_properties(TenchuZ PROPERTIES OUTPUT_NAME main)
    # libadrenotools (arm64): loads the APK's Turnip driver on Adreno (app/android_vulkan.cpp).
    set(TENCHU_ADRENOTOOLS "${TENCHU_DEPS}/adrenotools")
    if(EXISTS "${TENCHU_ADRENOTOOLS}/lib/libadrenotools.a")
        target_include_directories(TenchuZ PRIVATE "${TENCHU_ADRENOTOOLS}/include")
        target_link_libraries(TenchuZ PRIVATE "${TENCHU_ADRENOTOOLS}/lib/libadrenotools.a"
            "${TENCHU_ADRENOTOOLS}/lib/liblinkernsbypass.a")
        target_compile_definitions(TenchuZ PRIVATE TENCHU_ADRENOTOOLS=1)
    elseif(ANDROID_ABI STREQUAL "arm64-v8a")
        message(FATAL_ERROR "libadrenotools is missing in ${TENCHU_DEPS}: run tools/setup_android_deps.sh")
    endif()
else()
    add_executable(TenchuZ app/main.cpp app/boot.cpp)
endif()
if(WIN32)
    target_link_libraries(TenchuZ PRIVATE TenchuRuntime comdlg32)
else()
    target_link_libraries(TenchuZ PRIVATE TenchuRuntime)
    target_sources(TenchuZ PRIVATE app/first_start_linux.cpp)
    target_compile_options(TenchuZ PRIVATE ${TENCHU_COMPAT_OPTIONS})
    # The libraries sit next to the executable.
    if(NOT ANDROID)
        set_target_properties(TenchuZ PROPERTIES BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
    endif()
endif()
if(TARGET tenchu_game)
    add_dependencies(TenchuZ tenchu_game)
endif()
add_custom_command(TARGET TenchuZ POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${TENCHU_FFMPEG_DLLS} "$<TARGET_FILE_DIR:TenchuZ>")
# Translated code recurses deeply on the host stack (Linux: guest threads get their own size).
if(WIN32)
    target_link_options(TenchuZ PRIVATE /STACK:16777216 /DEBUG /OPT:REF /OPT:NOICF)
endif()

# Shader microcode tools.
add_library(TenchuXenos STATIC runtime/gpu/xenos/ucode.cpp runtime/gpu/xenos/translator.cpp)
target_include_directories(TenchuXenos PUBLIC "${CMAKE_SOURCE_DIR}/runtime")
if(NOT WIN32)
    target_include_directories(TenchuXenos PUBLIC "${TENCHU_DXVK}/include/dxvk")
    target_compile_options(TenchuXenos PRIVATE ${TENCHU_COMPAT_OPTIONS})
endif()
if(WIN32)
    add_executable(XenosDisasm tools/xenos_disasm/main.cpp)
    target_link_libraries(XenosDisasm PRIVATE TenchuXenos d3dcompiler)
endif()
