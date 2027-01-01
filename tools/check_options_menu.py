"""Every TenchuZ.ini setting must be in the game's Options > Recomp Settings page or on the
F1-only list below (with its reason). Fails when a new setting is in neither, so new features
are not forgotten in the native menu.

Reads runtime/host/settings.cpp (the default file's keys, and which Settings member each key
fills) and runtime/host/recomp_options.cpp (the members its rows use)."""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# section/key (or section/*) -> why the native page leaves it to F1/Esc.
LAUNCHER_ROWS = 64  # Recomp Hub's MAX_OPTION_ROWS
F1_ONLY = {
    "game/disc": "picked at start (file chooser or the launcher)",
    "game/settings_revision": "internal: default changes of older files",
    "graphics/shadow_quality_revision": "internal: shadow quality raised to high once after v1.0.0",
    "display/console_gamma_revision": "internal: console gamma turned off once after v0.6.0",
    "display/window_width": "the window's size: dragged, not chosen",
    "display/window_height": "the window's size: dragged, not chosen",
    "color/haze_color": "a color picker",
    "multiplayer/address": "a list of this PC's network adapters",
    "multiplayer/name": "typed text",
    "controller/*": "button remapping (press-to-bind)",
    "keyboard/*": "key remapping (press-to-bind)",
}


# Sections whose keys become rows in a loop instead of one by one.
CHEATS = "cheats"


def cheat_toggles(cheats_cpp: str) -> list[str]:
    """The ids of the toggles (not the one-time actions) in runtime/kernel/cheats.cpp."""
    return re.findall(r'^    \{"(\w+)", .*, false\},$', cheats_cpp, re.MULTILINE)


def default_keys(settings_cpp: str) -> list[tuple[str, str]]:
    text = settings_cpp[settings_cpp.index('kDefaultFile = R"('):]
    text = text[: text.index(')";')]
    keys, section = [], None
    for line in text.splitlines():
        line = line.strip()
        if m := re.fullmatch(r"\[(\w+)\]", line):
            section = m.group(1)
        elif section and (m := re.match(r"([a-z_0-9]+)\s*=", line)):
            keys.append((section, m.group(1)))
    return keys


def key_members(settings_cpp: str) -> dict[tuple[str, str], str]:
    """(section, key) -> the Settings member apply() writes for it."""
    body = settings_cpp[settings_cpp.index("void apply(Settings& settings"):]
    members, section, pending = {}, None, None
    for line in body.splitlines():
        if m := re.search(r'section == "(\w+)"', line):
            section = m.group(1)
        if m := re.search(r'key == "(\w+)"', line):
            pending = (section, m.group(1))
        if pending and (m := re.search(r"settings\.(\w+)", line)):
            members.setdefault(pending, m.group(1))
            pending = None
        if line.startswith("}"):
            break
    return members


def main() -> int:
    settings_cpp = (ROOT / "runtime/host/settings.cpp").read_text(encoding="utf-8")
    options_cpp = (ROOT / "runtime/host/recomp_options.cpp").read_text(encoding="utf-8")
    used = set(re.findall(r"&Settings::(\w+)", options_cpp))
    used |= set(re.findall(r"\bst\.(\w+)", options_cpp))
    used |= set(re.findall(r"settings\(\)\.(\w+)", options_cpp))
    members = key_members(settings_cpp)
    missing, unknown = [], []
    keys = default_keys(settings_cpp)
    cheats = [key for section, key in keys if section == CHEATS]
    toggles = cheat_toggles((ROOT / "runtime/kernel/cheats.cpp").read_text(encoding="utf-8"))
    for section, key in keys:
        if section == CHEATS:
            continue
        if f"{section}/{key}" in F1_ONLY or f"{section}/*" in F1_ONLY:
            continue
        member = members.get((section, key))
        if member is None:
            unknown.append(f"{section}/{key}")
        elif member not in used:
            missing.append(f"[{section}] {key} (Settings::{member})")
    stale = [k for k in F1_ONLY if not k.endswith("/*") and tuple(k.split("/")) not in keys]
    ok = True
    if not toggles or sorted(cheats) != sorted(toggles):
        ok = False
        print(f"[cheats] of the default TenchuZ.ini has {cheats}, kernel/cheats.cpp has {toggles}")
    if missing:
        ok = False
        print("Settings missing from Options > Recomp Settings (runtime/host/recomp_options.cpp):")
        for item in missing:
            print("  " + item)
        print("Add a row for each, or list it in F1_ONLY in tools/check_options_menu.py with the reason.")
    if unknown:
        ok = False
        print("No Settings member found in settings.cpp apply() for: " + ", ".join(unknown))
    if stale:
        ok = False
        print("F1_ONLY lists keys the default TenchuZ.ini no longer has: " + ", ".join(stale))
    rows = len(re.findall(r"(?m)^\[\[options\.categories\.rows\]\]", (ROOT / "recomp-hub.toml").read_text(encoding="utf-8")))
    if rows > LAUNCHER_ROWS:
        ok = False
        print(f"recomp-hub.toml has {rows} options rows; the launcher takes {LAUNCHER_ROWS} and refuses the game with more.")
    if ok:
        print(f"Options menu covers every setting: {len(keys)} keys checked.")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
