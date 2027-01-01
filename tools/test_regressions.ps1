# Regression checks that need no disc or copyrighted game data.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root
. "$PSScriptRoot/vsenv.ps1"
. "$PSScriptRoot/python.ps1"
$scratch = Join-Path $root ('build/regressions-' + [guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($scratch) | Out-Null
function Check-Exit([string]$step) {
  if ($LASTEXITCODE -ne 0) { throw "$step failed (exit $LASTEXITCODE)." }
}
foreach ($test in 'frame_delta', 'animation_timing', 'portable_paths', 'language', 'release_layout', 'resolve_watch', 'network',
                  'shader_control', 'identity', 'combo_gate', 'texture_replace', 'zip_mods', 'xmesh', 'achievements', 'native_text', 'stick_shape',
                  'effect_shaders', 'launcher_art', 'cheat_settings', 'console_gamma', 'ray_outline') {
  $sources = @("tools/test_$test.cpp")
  $includes = @('/Iruntime')
  if ($test -in @('language', 'animation_timing')) { $sources += 'runtime/host/settings.cpp' }
  if ($test -eq 'texture_replace') { $sources += 'runtime/gpu/d3d11/texture_replace.cpp', 'runtime/host/settings.cpp' }
  if ($test -eq 'ray_outline') { $sources += 'runtime/gpu/ray_tree.cpp', 'runtime/gpu/d3d11/round_outline.cpp' }
  if ($test -eq 'zip_mods') { $sources += 'runtime/kernel/zip_mods.cpp'; $includes += '/Itools' }
  if ($test -eq 'xmesh') { $sources += 'runtime/kernel/xmesh.cpp' }
  if ($test -eq 'achievements') { $sources += 'runtime/host/achievements.cpp' }
  if ($test -eq 'native_text') { $sources += 'runtime/host/native_text.cpp'; $includes += '/Ibuild/deps/imgui' }
  if ($test -eq 'effect_shaders') { $sources += 'runtime/gpu/effect_shaders.cpp' }
  if ($test -eq 'launcher_art') { $sources += 'runtime/host/launcher_art.cpp', 'runtime/host/native_text.cpp'; $includes += '/Ibuild/deps/imgui', '/D_CRT_SECURE_NO_WARNINGS' }
  if ($test -eq 'console_gamma') { $sources += 'runtime/host/settings.cpp' }
  if ($test -eq 'cheat_settings') { $sources += 'runtime/host/settings.cpp' }
  if ($test -eq 'shader_control') { $sources += 'runtime/gpu/xenos/translator.cpp', 'runtime/gpu/xenos/ucode.cpp' }
  if ($test -in @('resolve_watch', 'network')) {
    $sources += 'runtime/kernel/memory.cpp', 'runtime/kernel/fault.cpp'
    $includes += "/I$root/../_Tools/XenonRecomp-tenchu/thirdparty/simde"
  }
  $netSources = @('runtime/net/config.cpp', 'runtime/net/identity.cpp', 'runtime/net/presence.cpp', 'runtime/net/steam.cpp',
                  '/Tpruntime/third_party/monocypher/monocypher.c', 'ws2_32.lib', 'iphlpapi.lib', 'bcrypt.lib', 'advapi32.lib')
  if ($test -eq 'network') {
    $sources += 'runtime/kernel/imports_net.cpp', 'runtime/kernel/host_registry.cpp'
    $sources += $netSources
    $includes += '/DWIN32_LEAN_AND_MEAN', '/D_CRT_SECURE_NO_WARNINGS'
  }
  if ($test -eq 'identity') {
    $sources += $netSources
    $includes += '/DWIN32_LEAN_AND_MEAN', '/D_CRT_SECURE_NO_WARNINGS'
  }
  & clang-cl /nologo /EHsc /std:c++20 /DNOMINMAX @includes @sources "/Fe$scratch/test_$test.exe" "/Fo$scratch/"
  Check-Exit "Compile $test"
}
& "$scratch/test_frame_delta.exe"
Check-Exit 'Frame timing'
& "$scratch/test_animation_timing.exe"
Check-Exit 'Animation timing'
& "$scratch/test_combo_gate.exe"
Check-Exit 'Back + Start combo gate'
& "$scratch/test_stick_shape.exe"
Check-Exit 'Stick dead zone and sensitivity'
& "$scratch/test_ray_outline.exe"
Check-Exit 'Ray tree and smoother outlines'
& "$scratch/test_texture_replace.exe"
Check-Exit 'Texture pack files'
& "$scratch/test_zip_mods.exe" "$scratch/zip-mods"
Check-Exit 'Zip mods'
& "$scratch/test_xmesh.exe"
Check-Exit 'Play as meshes (.X split)'
& "$scratch/test_achievements.exe"
Check-Exit 'Achievement unlock file'
& "$scratch/test_native_text.exe"
Check-Exit 'Options menu words (text atlas)'
Invoke-Python tools/check_options_menu.py
Check-Exit 'Every setting in Options > Recomp Settings (or F1-only with a reason)'
& "$scratch/test_effect_shaders.exe"
Check-Exit 'Shaders of the effect files'
& "$scratch/test_launcher_art.exe"
Check-Exit 'Launcher pictures and font'
foreach ($case in 'new', 'v060', 'chosen') {
  & "$scratch/test_console_gamma.exe" $case
  Check-Exit "Console gamma default ($case)"
}
& "$scratch/test_cheat_settings.exe"
Check-Exit 'Cheats kept in TenchuZ.ini'
& "$scratch/test_shader_control.exe"
Check-Exit 'Shader control flow'
& "$scratch/test_resolve_watch.exe"
Check-Exit 'Resolve write watching'
& "$scratch/test_network.exe"
Check-Exit 'Guest networking (requires localhost UDP/TCP)'
& "$scratch/test_network.exe" offline
Check-Exit 'Default offline behavior'
& "$scratch/test_identity.exe" "$scratch/identity"
Check-Exit 'Player identity and presence packets'
& "$scratch/test_portable_paths.exe" "$scratch/paths"
Check-Exit 'Portable paths'
& "$scratch/test_release_layout.exe" "$scratch/release-layout"
Check-Exit 'Release layout'
Invoke-Python tools/test_build_version.py
Check-Exit 'Cached build version'
foreach ($case in @(@('en', 1), @('FR', 4), @('French', 4), @('de', 3), @('es', 5), @('it', 6), @('invalid', 1))) {
  & "$scratch/test_language.exe" @case
  Check-Exit "Language $($case[0])"
}
Invoke-Python -m unittest discover -s tools -p test_portable.py
Check-Exit 'Portable migration'
Invoke-Python tools/test_setup_windows.py
Check-Exit 'Setup decisions'
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot/test_python.ps1"
Check-Exit 'Python detection'
# Kept only when a check fails (for inspection).
Remove-Item -LiteralPath $scratch -Recurse -Force
Write-Host 'All regression checks passed.'
