#!/usr/bin/env python3
"""Tenchu Z animation packs (format "tzanim", version 1): validator, pack builder and clip converter.

Specification: docs/ANIMATION_PACKS.md (authoritative). Schema: docs/schemas/tzanim-1.schema.json.
Standard library only. If the 'jsonschema' package is importable the manifest is ALSO checked against
the schema; every rule is implemented by hand below, so results do not depend on it.

The checks here must match the game's loader (runtime/kernel/anim_packs.cpp) one for one;
tools/test_tzanim.py and tools/test_anim_packs.cpp keep the two in step.

Usage:
    tzanim.py validate <pack folder | pack.zip> [--player-m PLAYER.m] [--player-squ PLAYER.squ] [--json]
                    every check of spec section 8. Exit 0 = valid, 1 = errors, 2 = usage.
                    --player-m:   also checks baseMotions and rest-pose filling (runtime id 409, 28 bones).
                    --player-squ: also checks that nativeEvents.copyFrom ids have an event block.
    tzanim.py init <folder> --id <id> --name <name> --author <name>
                    a template tzanim.json (no clip data) and a README.txt with the next steps.
    tzanim.py clip <in.tzclip.json> <out.m>
                    converts a tzclip keyframe file (below) into a one-motion .m.
    tzanim.py info <pack>
                    summary: clips, frames, variants per context, events by type.
    tzanim.py pack <folder> <out.zip>
                    validates, then zips the folder (folder name as the top directory, deterministic).
    tzanim.py example <out folder> --player-m PLAYER.m --player-squ PLAYER.squ
                    a LOCAL TEST pack built from clips of your own disc (time-stretched originals).
                    The result is game data: never share it.

tzclip.json, version 1 (a keyframe exchange format that external editors may export instead of .m;
also documented in docs/ANIMATION_PACKS.md, Appendix A):

    {
      "format": "tzclip",
      "formatVersion": 1,
      "frames": 90,                         1..3600, clip length in frames (30 per second)
      "bones": 28,                          must be 28 (tenchuz.human28)
      "tracks": [
        { "bone": 1,                        0..27, each bone at most once
          "rot": [[0, x, y, z, w], ...],    [frame, quaternion]; frame may be fractional
          "pos": [[0, x, y, z], ...] }      [frame, translation in game units]
      ]
    }

    - Key times are in FRAMES and become ticks (x 160) in the .m; the motion's length is frames x 160.
    - Keys strictly ascending, first key at frame 0, last key <= frames.
    - Quaternions of length 0.99..1.01 are normalised; anything else is an error.
    - A bone missing from "tracks", or a missing / empty "rot" or "pos" list, gets 0 keys of that kind:
      the game fills it from the rest pose at load (spec section 3).
    - Keys starting with "x-" are ignored (top level and track objects); any other unknown key is an error.
"""
import argparse
import json
import math
import os
import re
import struct
import sys
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import tz_motion  # noqa: E402  (the .m/.squ parser and writer; never duplicated here)

FORMAT = "tzanim"
FORMAT_VERSION = 1
TITLE_ID = "465307D7"
MOTION_SET = "player"
BASE_MOTIONS = 441
SKELETON_ID = "tenchuz.human28"
BONES = 28
FRAME_RATE = 30
TICKS = 160.0                 # ticks per frame
REST_POSE_ID = 409            # player.m runtime id whose first keys fill empty tracks
EPS = 0.001
MAX_ERRORS_PER_CLIP = 20      # key errors listed per clip before "... N more"
SCHEMA_PATH = Path(__file__).resolve().parent.parent / "docs" / "schemas" / "tzanim-1.schema.json"

# Kill contexts, spec section 4: name -> (attacker logical id, victim logical id, seen in game).
# "standing-a" is "partly" seen in the spec; counted as seen.
CONTEXTS = {
    "crouch-front": (324, 325, True),
    "crouch-rear": (326, 327, True),
    "crouch-side-right": (328, 329, True),
    "crouch-side-left": (330, 331, True),
    "height": (332, 333, True),
    "drop": (334, 335, True),
    "crouch-rb": (336, 337, True),
    "door": (340, 339, True),
    "wall-a": (342, 343, True),
    "wall-b": (344, 345, True),
    "ledge-hang": (346, 347, True),
    "chain-1": (348, 349, True),
    "chain-2": (350, 351, True),
    "chain-3": (352, 353, True),
    "chain-4": (354, 355, False),
    "ceiling-hang": (388, 389, True),
    "standing-grab": (360, 361, True),
    "standing-grab-front": (358, 359, True),
    "standing-hold": (356, 357, True),
    "standing-hold-moving": (362, 363, True),
    "standing-finisher": (384, 385, True),
    "standing-release": (364, 365, True),
    "standing-b": (386, 387, True),
    "standing-a": (374, 375, True),
    "standing-rb": (376, 377, True),
    "standing-rb-hold": (378, 379, True),
    "standing-rb-finisher": (380, 381, True),
    "standing-366": (366, 367, False),
    "standing-368": (368, 369, False),
    "standing-370": (370, 371, False),
    "standing-372": (372, 373, False),
    "standing-382": (382, 383, False),
}

# The original clips (player.m runtime ids, attacker / victim) each context plays. Used only for the
# nativeEvents.copyFrom warning. wall-a, wall-b, ledge-hang, chain-*: unknown.
ORIGINAL_CLIPS = {
    "crouch-front": (149, 150), "crouch-rear": (145, 146), "crouch-side-right": (153, 154),
    "crouch-side-left": (155, 156), "height": (147, 148), "drop": (151, 152), "crouch-rb": (157, 158),
    "door": (159, 161), "standing-grab": (328, 329), "standing-grab-front": (330, 331),
    "standing-hold": (403, 404), "standing-hold-moving": (379, 380), "standing-finisher": (362, 363),
    "standing-release": (304, 305), "standing-366": (306, 307), "standing-368": (405, 406),
    "standing-370": (283, 284), "standing-372": (364, 365), "standing-a": (302, 303),
    "standing-rb": (300, 301), "standing-rb-hold": (401, 402), "standing-rb-finisher": (360, 361),
    "standing-382": (279, 280), "standing-b": (281, 282), "ceiling-hang": (162, 164), "wall-a": (133, 134), "wall-b": (135, 136), "ledge-hang": (131, 132),
}

CHAIN_CONTEXTS = ("chain-1", "chain-2", "chain-3", "chain-4")

# Motion set names of the game: a clip file with one of these names would be taken for a file mod.
GAME_SET_NAMES = {"PLAYER", "COMMON", "RK", "NK", "KN", "AC", "AD", "AH", "AN", "AB", "GC"}
GAME_NAME_RE = re.compile(r"[A-Za-z]{1,8}\.(m|squ)", re.IGNORECASE)

ID_RE = re.compile(r"[a-z0-9][a-z0-9._-]{2,63}")
LOCAL_ID_RE = re.compile(r"[A-Za-z0-9_.-]{1,64}")
SEMVER_RE = re.compile(r"[0-9]+\.[0-9]+\.[0-9]+")
GAME_CUE_RE = re.compile(r"game:[0-9]{1,5}")
X_EVENT_RE = re.compile(r"x-[a-z0-9]+-[a-z0-9-]+")

TOP_FIELDS = {"$schema", "format", "formatVersion", "id", "name", "version", "authors", "license",
              "description", "homepage", "game", "skeleton", "frameRate", "clips", "variants",
              "createdWith", "minRuntime"}
TOP_REQUIRED = ("format", "formatVersion", "id", "name", "version", "authors", "license", "game",
                "skeleton", "frameRate", "clips", "variants")
CLIP_FIELDS = {"id", "file", "motion", "frames", "role", "rootMotion", "nativeEvents", "events"}
CLIP_REQUIRED = ("id", "file", "motion", "frames", "role", "rootMotion")
VARIANT_FIELDS = {"id", "context", "attacker", "victim", "weight", "label"}
VARIANT_REQUIRED = ("id", "context", "attacker", "victim")
EVENT_COMMON = {"frame", "type", "target", "id"}
# Per event type: allowed extra fields and the required ones.
EVENT_TYPES = {
    "sound": ({"cue", "volume"}, ("cue",)),
    "blood": ({"bone", "amount", "direction", "style"}, ()),
    "impact": ({"bone", "strength"}, ()),
    "camera": ({"shot", "duration", "blend"}, ()),
    "dismember": ({"part", "bone"}, ("part",)),
}


# --------------------------------------------------------------------------------------------------
# Small helpers
# --------------------------------------------------------------------------------------------------

class Report:
    """Errors and warnings, each (field path, message)."""

    def __init__(self):
        self.errors = []
        self.warnings = []

    def error(self, path, msg):
        self.errors.append((path, msg))

    def warn(self, path, msg):
        self.warnings.append((path, msg))

    @property
    def ok(self):
        return not self.errors


def is_int(v):
    return isinstance(v, int) and not isinstance(v, bool)


def is_num(v):
    return (isinstance(v, (int, float)) and not isinstance(v, bool)) and math.isfinite(v)


def is_str(v):
    return isinstance(v, str)


def type_name(v):
    if v is None:
        return "null"
    if isinstance(v, bool):
        return "boolean"
    if isinstance(v, int):
        return "integer"
    if isinstance(v, float):
        return "number"
    if isinstance(v, str):
        return "string"
    if isinstance(v, list):
        return "array"
    if isinstance(v, dict):
        return "object"
    return type(v).__name__


def load_json_strict(text, what):
    """json.loads that rejects duplicate object keys and NaN/Infinity. Returns (doc, [errors])."""
    errors = []

    def pairs(items):
        d = {}
        for k, v in items:
            if k in d:
                errors.append(f"duplicate key '{k}' in one object")
            d[k] = v
        return d

    def bad_constant(name):
        raise ValueError(f"{name} is not valid JSON")

    try:
        doc = json.loads(text, object_pairs_hook=pairs, parse_constant=bad_constant)
    except (ValueError, RecursionError) as e:
        raise ValueError(f"{what}: not valid JSON: {e}") from None
    return doc, errors


def check_str(rep, path, v, min_len=0, max_len=None, regex=None, what="string"):
    if not is_str(v):
        rep.error(path, f"must be a string, not {type_name(v)}")
        return False
    if len(v) < min_len:
        rep.error(path, f"must not be empty" if min_len == 1 else f"must be at least {min_len} characters")
        return False
    if max_len is not None and len(v) > max_len:
        rep.error(path, f"must be at most {max_len} characters (has {len(v)})")
        return False
    if regex is not None and not regex.fullmatch(v):
        rep.error(path, f"'{v}' is not a valid {what}")
        return False
    return True


def check_int(rep, path, v, lo=None, hi=None):
    if not is_int(v):
        rep.error(path, f"must be an integer, not {type_name(v)}" + (f" ({v})" if is_num(v) else ""))
        return False
    if (lo is not None and v < lo) or (hi is not None and v > hi):
        rng = f"{lo}..{hi}" if hi is not None else f">= {lo}"
        rep.error(path, f"{v} is out of range ({rng})")
        return False
    return True


def check_num(rep, path, v, lo, hi):
    if not is_num(v):
        rep.error(path, f"must be a finite number, not {type_name(v)}")
        return False
    if v < lo or v > hi:
        rep.error(path, f"{v} is out of range ({lo}..{hi})")
        return False
    return True


def check_const(rep, path, v, want):
    if type(v) is not type(want) or v != want:
        rep.error(path, f"must be {json.dumps(want)}, not {json.dumps(v)}")
        return False
    return True


def check_enum(rep, path, v, allowed):
    if not is_str(v) or v not in allowed:
        rep.error(path, f"{json.dumps(v)} is not one of: {', '.join(allowed)}")
        return False
    return True


def check_keys(rep, path, obj, allowed, required, allow_x):
    for k in obj:
        if k in allowed or (allow_x and k.startswith("x-")):
            continue
        rep.error(f"{path}.{k}" if path else k, "unknown field" + ("" if allow_x else " (no x- fields here)"))
    for k in required:
        if k not in obj:
            rep.error(f"{path}.{k}" if path else k, "required field missing")


def parse_squ_table(data):
    """The u32 offset table of a .squ (0 = no block), up to the 0xFFFFFFFF terminator."""
    table = []
    for i in range(len(data) // 4):
        (o,) = struct.unpack_from(">I", data, i * 4)
        if o == 0xFFFFFFFF:
            return table
        if o >= len(data):
            raise ValueError(f"entry {i}: offset {o:#x} past the end of the file")
        table.append(o)
    raise ValueError("offset table has no 0xFFFFFFFF terminator")


# --------------------------------------------------------------------------------------------------
# Pack sources: a folder or a zip, read by path relative to the manifest's folder
# --------------------------------------------------------------------------------------------------

class FolderSource:
    def __init__(self, root):
        self.root = Path(root)
        self.label = str(root)

    def manifest_bytes(self):
        p = self.root / "tzanim.json"
        return p.read_bytes() if p.is_file() else None

    def exists_exact(self, rel):
        """(exists, case_ok): case_ok is False if the file exists only with other letter case
        (fine on Windows, missing on Linux and Android)."""
        cur = self.root
        case_ok = True
        for part in rel.split("/"):
            try:
                names = os.listdir(cur)
            except OSError:
                return False, True
            if part in names:
                cur = cur / part
                continue
            low = [n for n in names if n.lower() == part.lower()]
            if not low:
                return False, True
            case_ok = False
            cur = cur / low[0]
        return cur.is_file(), case_ok

    def read(self, rel):
        exists, _ = self.exists_exact(rel)
        if not exists:
            return None
        return (self.root / rel).read_bytes()

    def files(self):
        out = []
        for dp, dns, fns in os.walk(self.root):
            dns[:] = [d for d in dns if d not in ("__pycache__", ".git")]
            for f in fns:
                out.append(Path(dp, f).relative_to(self.root).as_posix())
        return sorted(out)


class ZipSource:
    """A pack inside a zip: the shallowest tzanim.json's folder is the pack (spec section 1)."""

    def __init__(self, path, rep):
        self.label = str(path)
        self.zf = zipfile.ZipFile(path)
        self.members = {}
        for info in self.zf.infolist():
            if info.is_dir():
                continue
            self.members[info.filename] = info
        cands = [n for n in self.members if n.split("/")[-1] == "tzanim.json"]
        self.prefix = None
        if cands:
            depth = min(n.count("/") for n in cands)
            top = sorted(n for n in cands if n.count("/") == depth)
            if len(top) > 1:
                rep.error("(zip)", "several tzanim.json at the same depth: " + ", ".join(top))
            self.prefix = top[0][: -len("tzanim.json")]
            # Only the pack folder is extracted: check its member names and how they are stored.
            for n, info in self.members.items():
                if not n.startswith(self.prefix):
                    continue
                rel = n[len(self.prefix):]
                if "\\" in n or n.startswith("/") or ":" in rel or ".." in rel.split("/"):
                    rep.error("(zip)", f"unsafe entry name '{n}'")
                if info.flag_bits & 0x1:
                    rep.error("(zip)", f"'{n}' is encrypted (the game reads only plain zips)")
                if info.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
                    rep.error("(zip)", f"'{n}' uses compression method {info.compress_type} "
                                       "(the game reads stored or deflate only)")
                if info.file_size >= 0xFFFFFFFF or info.compress_size >= 0xFFFFFFFF:
                    rep.error("(zip)", f"'{n}' needs ZIP64 (not supported by the game)")

    def manifest_bytes(self):
        if self.prefix is None:
            return None
        return self.zf.read(self.prefix + "tzanim.json")

    def exists_exact(self, rel):
        name = self.prefix + rel
        if name in self.members:
            return True, True
        low = name.lower()
        if any(n.lower() == low for n in self.members):
            return True, False
        return False, True

    def read(self, rel):
        name = self.prefix + rel
        if name in self.members:
            return self.zf.read(name)
        for n in self.members:
            if n.lower() == name.lower():
                return self.zf.read(n)
        return None

    def files(self):
        return sorted(n[len(self.prefix):] for n in self.members if n.startswith(self.prefix))


def open_source(path, rep):
    p = Path(path)
    if p.is_dir():
        return FolderSource(p)
    if p.is_file():
        if p.name.lower() == "tzanim.json":
            return FolderSource(p.parent)
        try:
            return ZipSource(p, rep)
        except zipfile.BadZipFile as e:
            rep.error("(pack)", f"not a folder or a readable zip: {e}")
            return None
    return None


# --------------------------------------------------------------------------------------------------
# Manifest checks (structure: the same rules as the schema, by hand)
# --------------------------------------------------------------------------------------------------

def check_path(rep, path, v):
    """Clip file path rules (spec section 1). Returns the path if usable."""
    if not check_str(rep, path, v, 1, 200):
        return None
    if "\\" in v:
        rep.error(path, f"'{v}': use '/' as separator, not '\\'")
        return None
    if v.startswith("/"):
        rep.error(path, f"'{v}': must be relative to the manifest's folder")
        return None
    if ":" in v:
        rep.error(path, f"'{v}': no ':' (drive letters, streams) allowed")
        return None
    parts = v.split("/")
    if ".." in parts:
        rep.error(path, f"'{v}': '..' would leave the pack")
        return None
    if any(p in ("", ".") for p in parts):
        rep.error(path, f"'{v}': empty or '.' path component")
        return None
    name = parts[-1]
    if GAME_NAME_RE.fullmatch(name) and name.rsplit(".", 1)[0].upper() in GAME_SET_NAMES:
        rep.error(path, f"'{v}': '{name}' is the name of a game motion file; the mod manager would take "
                        "it for a file mod. Use another name (e.g. clips/my_kill.m)")
        return None
    if not name.lower().endswith(".m"):
        rep.error(path, f"'{v}': clip data must be a .m file")
        return None
    return v


def check_event(rep, path, ev, frames, seen_ids):
    """One event of a clip's track (spec section 6). frames = the clip's frame count or None."""
    if not isinstance(ev, dict):
        rep.error(path, f"must be an object, not {type_name(ev)}")
        return None
    etype = ev.get("type")
    if "type" not in ev:
        rep.error(path + ".type", "required field missing")
    elif not is_str(etype):
        rep.error(path + ".type", f"must be a string, not {type_name(etype)}")
        etype = None
    elif etype not in EVENT_TYPES and not X_EVENT_RE.fullmatch(etype):
        rep.error(path + ".type", f"unknown event type '{etype}' (known: {', '.join(EVENT_TYPES)}; "
                                  "tool-specific types must look like x-<vendor>-<name>)")
        etype = None
    if "frame" not in ev:
        rep.error(path + ".frame", "required field missing")
    elif check_int(rep, path + ".frame", ev["frame"], 0):
        if frames is not None and ev["frame"] > frames - 1:
            rep.error(path + ".frame", f"{ev['frame']} is outside the clip (frames 0..{frames - 1})")
    if "target" in ev:
        check_enum(rep, path + ".target", ev["target"], ("attacker", "victim"))
    if "id" in ev and check_str(rep, path + ".id", ev["id"], regex=LOCAL_ID_RE, what="id"):
        if ev["id"] in seen_ids:
            rep.error(path + ".id", f"'{ev['id']}' is used by another event of this clip")
        seen_ids.add(ev["id"])
    if etype is None or etype not in EVENT_TYPES:
        return etype  # x- types: anything goes beyond the common fields
    extra, required = EVENT_TYPES[etype]
    check_keys(rep, path, ev, EVENT_COMMON | extra, required, allow_x=False)
    if "bone" in ev:
        check_int(rep, path + ".bone", ev["bone"], 0, BONES - 1)
    if etype == "sound" and "cue" in ev:
        cue = ev["cue"]
        if check_str(rep, path + ".cue", cue):
            if cue.startswith("sounds/"):
                rep.error(path + ".cue", f"'{cue}': pack sound files are reserved (not in version 1); "
                                         "use a game sound \"game:<number>\"")
            elif not GAME_CUE_RE.fullmatch(cue):
                rep.error(path + ".cue", f"'{cue}' is not a game sound id \"game:<number>\"")
    if "volume" in ev:
        check_num(rep, path + ".volume", ev["volume"], 0, 1)
    if "amount" in ev:
        check_num(rep, path + ".amount", ev["amount"], 0, 1)
    if "strength" in ev:
        check_num(rep, path + ".strength", ev["strength"], 0, 1)
    if "direction" in ev:
        d = ev["direction"]
        if not isinstance(d, list) or len(d) != 3 or not all(is_num(x) for x in d):
            rep.error(path + ".direction", "must be [x, y, z] (three finite numbers)")
    if "style" in ev:
        check_enum(rep, path + ".style", ev["style"], ("spray", "drip", "pool"))
    if "shot" in ev:
        check_enum(rep, path + ".shot", ev["shot"], ("default", "close", "orbit", "attacker-eyes", "victim-eyes"))
    if "duration" in ev:
        check_int(rep, path + ".duration", ev["duration"], 1, 600)
    if "blend" in ev:
        check_int(rep, path + ".blend", ev["blend"], 0, 600)
    if "part" in ev:
        check_enum(rep, path + ".part", ev["part"], ("head", "arm-left", "arm-right", "leg-left", "leg-right"))
    return etype


def check_manifest(rep, doc):
    """Structure and cross references of tzanim.json. Returns False if it is too broken to go on."""
    if not isinstance(doc, dict):
        rep.error("(manifest)", f"must be a JSON object, not {type_name(doc)}")
        return False
    # The format version first: a newer pack is refused as a whole, nothing else is checked.
    if "format" in doc:
        check_const(rep, "format", doc["format"], FORMAT)
    fv = doc.get("formatVersion")
    if "formatVersion" in doc and is_int(fv) and fv > FORMAT_VERSION:
        rep.error("formatVersion", f"pack format version {fv} needs a newer Tenchu Z PC "
                                   f"(this version reads format version {FORMAT_VERSION})")
        return False
    check_keys(rep, "", doc, TOP_FIELDS, TOP_REQUIRED, allow_x=True)
    if "formatVersion" in doc:
        check_const(rep, "formatVersion", fv, FORMAT_VERSION)
    if "$schema" in doc:
        check_str(rep, "$schema", doc["$schema"])
    if "id" in doc:
        check_str(rep, "id", doc["id"], regex=ID_RE, what="pack id (3-64 chars a-z 0-9 . _ -, first a letter or digit)")
    if "name" in doc:
        check_str(rep, "name", doc["name"], 1, 80)
    if "version" in doc:
        check_str(rep, "version", doc["version"], regex=SEMVER_RE, what="version (MAJOR.MINOR.PATCH)")
    if "authors" in doc:
        a = doc["authors"]
        if not isinstance(a, list) or not a:
            rep.error("authors", "must be a non-empty array of {\"name\": ...}")
        else:
            for i, au in enumerate(a):
                p = f"authors[{i}]"
                if not isinstance(au, dict):
                    rep.error(p, f"must be an object, not {type_name(au)}")
                    continue
                check_keys(rep, p, au, {"name", "role", "url"}, ("name",), allow_x=False)
                if "name" in au:
                    check_str(rep, p + ".name", au["name"], 1, 80)
                if "role" in au:
                    check_str(rep, p + ".role", au["role"], 0, 80)
                if "url" in au:
                    check_str(rep, p + ".url", au["url"], 0, 300)
    if "license" in doc:
        check_str(rep, "license", doc["license"], 1, 200)
    if "description" in doc:
        check_str(rep, "description", doc["description"], 0, 1000)
    if "homepage" in doc:
        check_str(rep, "homepage", doc["homepage"], 0, 300)
    if "minRuntime" in doc:
        check_str(rep, "minRuntime", doc["minRuntime"], regex=SEMVER_RE, what="version (MAJOR.MINOR.PATCH)")
    if "createdWith" in doc:
        cw = doc["createdWith"]
        if not isinstance(cw, dict):
            rep.error("createdWith", f"must be an object, not {type_name(cw)}")
        else:
            check_keys(rep, "createdWith", cw, {"tool", "version"}, ("tool",), allow_x=False)
            if "tool" in cw:
                check_str(rep, "createdWith.tool", cw["tool"], 0, 80)
            if "version" in cw:
                check_str(rep, "createdWith.version", cw["version"], 0, 40)
    if "game" in doc:
        g = doc["game"]
        if not isinstance(g, dict):
            rep.error("game", f"must be an object, not {type_name(g)}")
        else:
            check_keys(rep, "game", g, {"titleId", "motionSet", "baseMotions"},
                       ("titleId", "motionSet", "baseMotions"), allow_x=False)
            if "titleId" in g:
                check_const(rep, "game.titleId", g["titleId"], TITLE_ID)
            if "motionSet" in g:
                check_const(rep, "game.motionSet", g["motionSet"], MOTION_SET)
            if "baseMotions" in g:
                check_const(rep, "game.baseMotions", g["baseMotions"], BASE_MOTIONS)
    if "skeleton" in doc:
        s = doc["skeleton"]
        if not isinstance(s, dict):
            rep.error("skeleton", f"must be an object, not {type_name(s)}")
        else:
            check_keys(rep, "skeleton", s, {"id", "bones"}, ("id", "bones"), allow_x=False)
            if "id" in s:
                check_const(rep, "skeleton.id", s["id"], SKELETON_ID)
            if "bones" in s:
                check_const(rep, "skeleton.bones", s["bones"], BONES)
    if "frameRate" in doc:
        check_const(rep, "frameRate", doc["frameRate"], FRAME_RATE)

    # ---- clips ----
    clips = doc.get("clips")
    clip_by_id = {}
    if "clips" in doc:
        if not isinstance(clips, list):
            rep.error("clips", f"must be an array, not {type_name(clips)}")
            clips = []
        elif not 1 <= len(clips) <= 256:
            rep.error("clips", f"must have 1..256 clips (has {len(clips)})")
    else:
        clips = []
    for i, c in enumerate(clips):
        p = f"clips[{i}]"
        if not isinstance(c, dict):
            rep.error(p, f"must be an object, not {type_name(c)}")
            continue
        check_keys(rep, p, c, CLIP_FIELDS, CLIP_REQUIRED, allow_x=True)
        if "id" in c and check_str(rep, p + ".id", c["id"], regex=LOCAL_ID_RE, what="clip id"):
            if c["id"] == "original":
                rep.error(p + ".id", "'original' is reserved (variants use it for the game's own clip)")
            elif c["id"] in clip_by_id:
                rep.error(p + ".id", f"'{c['id']}' is used by another clip")
            else:
                clip_by_id[c["id"]] = i
        if "file" in c:
            check_path(rep, p + ".file", c["file"])
        if "motion" in c:
            check_int(rep, p + ".motion", c["motion"], 0, 65535)
        frames_ok = "frames" in c and check_int(rep, p + ".frames", c["frames"], 1, 3600)
        if "role" in c:
            check_enum(rep, p + ".role", c["role"], ("attacker", "victim"))
        if "rootMotion" in c:
            check_enum(rep, p + ".rootMotion", c["rootMotion"], ("none", "in-place", "translates"))
        if "nativeEvents" in c:
            ne = c["nativeEvents"]
            if not isinstance(ne, dict):
                rep.error(p + ".nativeEvents", f"must be an object, not {type_name(ne)}")
            else:
                check_keys(rep, p + ".nativeEvents", ne, {"copyFrom"}, ("copyFrom",), allow_x=False)
                if "copyFrom" in ne:
                    check_int(rep, p + ".nativeEvents.copyFrom", ne["copyFrom"], 0, BASE_MOTIONS - 1)
        if "events" in c:
            evs = c["events"]
            if not isinstance(evs, list):
                rep.error(p + ".events", f"must be an array, not {type_name(evs)}")
            elif len(evs) > 1024:
                rep.error(p + ".events", f"at most 1024 events (has {len(evs)})")
            else:
                ids = set()
                for j, ev in enumerate(evs):
                    check_event(rep, f"{p}.events[{j}]", ev, c["frames"] if frames_ok else None, ids)

    # ---- variants ----
    variants = doc.get("variants")
    if "variants" in doc:
        if not isinstance(variants, list):
            rep.error("variants", f"must be an array, not {type_name(variants)}")
            variants = []
        elif not 1 <= len(variants) <= 256:
            rep.error("variants", f"must have 1..256 variants (has {len(variants)})")
    else:
        variants = []
    seen = set()
    for i, v in enumerate(variants):
        p = f"variants[{i}]"
        if not isinstance(v, dict):
            rep.error(p, f"must be an object, not {type_name(v)}")
            continue
        check_keys(rep, p, v, VARIANT_FIELDS, VARIANT_REQUIRED, allow_x=True)
        if "id" in v and check_str(rep, p + ".id", v["id"], regex=LOCAL_ID_RE, what="variant id"):
            if v["id"] in seen:
                rep.error(p + ".id", f"'{v['id']}' is used by another variant")
            seen.add(v["id"])
        if "context" in v:
            ctx = v["context"]
            if not is_str(ctx) or ctx not in CONTEXTS:
                rep.error(p + ".context", f"unknown kill context {json.dumps(ctx)} (see spec section 4)")
        if "weight" in v:
            check_int(rep, p + ".weight", v["weight"], 1, 100)
        if "label" in v:
            check_str(rep, p + ".label", v["label"], 0, 80)
        for side in ("attacker", "victim"):
            if side not in v:
                continue
            ref = v[side]
            if not check_str(rep, f"{p}.{side}", ref, regex=LOCAL_ID_RE, what="clip id"):
                continue
            if ref == "original":
                continue
            if ref not in clip_by_id:
                rep.error(f"{p}.{side}", f"no clip with id '{ref}'")
                continue
            role = clips[clip_by_id[ref]].get("role")
            if role != side:
                rep.error(f"{p}.{side}", f"clip '{ref}' has role {json.dumps(role)}, not \"{side}\"")
        if v.get("attacker") == "original" and v.get("victim") == "original":
            rep.error(p, "attacker and victim are both \"original\": the variant changes nothing")
    return True


def check_schema(rep, doc):
    """Optional second opinion from the JSON schema (if jsonschema is installed). Errors whose path the
    hand-written checks already reported are not repeated."""
    try:
        import jsonschema  # noqa: F401
    except ImportError:
        return
    if not SCHEMA_PATH.is_file():
        return
    try:
        schema = json.loads(SCHEMA_PATH.read_text(encoding="utf-8"))
        validator = jsonschema.Draft7Validator(schema)
    except Exception:  # a broken schema file must not break validation
        return
    known = [p for p, _ in rep.errors]
    for err in validator.iter_errors(doc):
        path = ""
        for part in err.absolute_path:
            path += f"[{part}]" if isinstance(part, int) else (f".{part}" if path else str(part))
        m = re.match(r"'([^']+)' is a required property", err.message) if err.validator == "required" else None
        if m:  # reported by hand at the missing field's own path
            path = f"{path}.{m.group(1)}" if path else m.group(1)
        if (not path and known) or any(k == path or k.startswith(path + ".") or k.startswith(path + "[")
               or path.startswith(k + ".") or path.startswith(k + "[") for k in known):
            continue
        rep.error(path or "(manifest)", f"(schema) {err.message}")


# --------------------------------------------------------------------------------------------------
# Clip data checks (.m)
# --------------------------------------------------------------------------------------------------

def check_motion_keys(m, frames):
    """Key rules of spec section 3 for one motion. Returns a list of messages."""
    msgs = []
    length = m["length"]
    for b, tr in enumerate(m["tracks"]):
        for kind in ("rot", "pos"):
            keys = tr[kind]
            if not keys:
                continue  # empty track: filled from the rest pose at load
            if keys[0][0] != 0.0:
                msgs.append(f"bone {b} {kind}: first key at t={keys[0][0]:g}, must be 0")
            for k, key in enumerate(keys):
                where = f"bone {b} {kind} key {k}"
                if not all(math.isfinite(x) for x in key):
                    msgs.append(f"{where}: not a finite number")
                    continue
                if k and key[0] <= keys[k - 1][0]:
                    msgs.append(f"{where}: t={key[0]:g} not after the previous key (t={keys[k - 1][0]:g})")
                if kind == "rot":
                    n = math.sqrt(sum(x * x for x in key[1:]))
                    if not 0.99 <= n <= 1.01:
                        msgs.append(f"{where}: quaternion length {n:.4f} (must be 0.99..1.01)")
                elif any(abs(x) > 10000 for x in key[1:]):
                    msgs.append(f"{where}: position {tuple(round(x, 2) for x in key[1:])} beyond 10000 units")
            if math.isfinite(keys[-1][0]) and keys[-1][0] > length + EPS:
                msgs.append(f"bone {b} {kind}: last key t={keys[-1][0]:g} after the end (length {length:g})")
    return msgs


def check_clip_data(rep, src, doc, files_cache):
    """Every clip's .m data, and an optional .squ beside it. files_cache: path -> MotionFile or None."""
    clips = doc.get("clips") if isinstance(doc.get("clips"), list) else []
    loaded = {}  # clip index -> motion dict
    for i, c in enumerate(clips):
        if not isinstance(c, dict):
            continue
        p = f"clips[{i}]"
        f = c.get("file")
        if not is_str(f) or any(e[0] == p + ".file" for e in rep.errors):
            continue
        if f not in files_cache:
            exists, case_ok = src.exists_exact(f)
            if not exists:
                rep.error(p + ".file", f"'{f}' not found in the pack")
                files_cache[f] = None
                continue
            if not case_ok:
                rep.warn(p + ".file", f"'{f}' exists only with other letter case: found on Windows, "
                                      "missing on Linux, SteamOS and Android")
            try:
                mf = tz_motion.parse(src.read(f))
            except (ValueError, struct.error) as e:
                rep.error(p + ".file", f"'{f}': unreadable motion file: {e}")
                files_cache[f] = None
                continue
            files_cache[f] = mf
            if mf.bones != BONES:
                rep.error(p + ".file", f"'{f}' has {mf.bones} bones; skeleton {SKELETON_ID} has {BONES}")
            check_clip_squ(rep, src, p + ".file", f, mf)
        mf = files_cache[f]
        if mf is None or mf.bones != BONES:
            continue
        mi = c.get("motion")
        if not is_int(mi) or mi < 0:
            continue
        if mi >= len(mf.motions):
            rep.error(p + ".motion", f"'{f}' has {len(mf.motions)} motion(s): no motion {mi} (counted from 0 "
                                     "in file order)")
            continue
        m = mf.motions[mi]
        loaded[i] = m
        fr = c.get("frames")
        if is_int(fr) and fr != m["frames"]:
            rep.error(p + ".frames", f"{fr} does not match the motion's frame count {m['frames']}")
        if not math.isfinite(m["length"]) or abs(m["length"] - m["frames"] * TICKS) > EPS:
            rep.error(p + ".frames", f"motion length {m['length']:g} ticks must be frames x 160 = "
                                     f"{m['frames'] * TICKS:g}")
        msgs = check_motion_keys(m, m["frames"])
        for msg in msgs[:MAX_ERRORS_PER_CLIP]:
            rep.error(p + ".data", f"{f} motion {mi}: {msg}")
        if len(msgs) > MAX_ERRORS_PER_CLIP:
            rep.error(p + ".data", f"... {len(msgs) - MAX_ERRORS_PER_CLIP} more key errors")
    return loaded


def check_clip_squ(rep, src, path, f, mf):
    """clips/<name>.squ beside a .m: one table entry per motion in file order (spec section 3)."""
    squ = f[:-2] + ".squ"
    exists, case_ok = src.exists_exact(squ)
    if not exists:
        return
    if not case_ok:
        rep.warn(path, f"'{squ}' exists only with other letter case (missing on Linux, SteamOS and Android)")
    try:
        table = parse_squ_table(src.read(squ))
    except ValueError as e:
        rep.error(path, f"'{squ}': unreadable event file: {e}")
        return
    if len(table) != len(mf.motions):
        rep.error(path, f"'{squ}' has {len(table)} table entries; '{f}' has {len(mf.motions)} motions "
                        "(one entry per motion, file order)")


# --------------------------------------------------------------------------------------------------
# Game data checks and warnings
# --------------------------------------------------------------------------------------------------

def load_player_m(rep, path):
    try:
        mf = tz_motion.parse(Path(path).read_bytes())
    except (OSError, ValueError, struct.error) as e:
        rep.error("--player-m", f"cannot read {path}: {e}")
        return None
    if len(mf.motions) != BASE_MOTIONS:
        rep.error("game.baseMotions", f"{path} has {len(mf.motions)} motions, the pack needs {BASE_MOTIONS}: "
                                      "the game would refuse the pack")
    if mf.bones != BONES:
        rep.error("skeleton.bones", f"{path} has {mf.bones} bones, the pack needs {BONES}")
        return None
    if REST_POSE_ID >= len(mf.motions):
        rep.error("--player-m", f"{path} has no runtime id {REST_POSE_ID} (the rest pose for empty tracks)")
        return None
    rest = mf.by_id(REST_POSE_ID)
    for b, tr in enumerate(rest["tracks"]):
        if not tr["rot"] or not tr["pos"]:
            rep.error("--player-m", f"rest pose (id {REST_POSE_ID}) bone {b} has no key to fill empty tracks with")
    return mf


def load_player_squ(rep, path):
    try:
        return parse_squ_table(Path(path).read_bytes())
    except (OSError, ValueError) as e:
        rep.error("--player-squ", f"cannot read {path}: {e}")
        return None


def warnings_for(rep, doc, loaded, player, squ_table):
    clips = doc.get("clips") if isinstance(doc.get("clips"), list) else []
    variants = doc.get("variants") if isinstance(doc.get("variants"), list) else []
    by_id = {c["id"]: (i, c) for i, c in enumerate(clips) if isinstance(c, dict) and is_str(c.get("id"))}
    used = set()

    def frames_of(ref):
        if is_str(ref) and ref in by_id:
            fr = by_id[ref][1].get("frames")
            return fr if is_int(fr) and fr > 0 else None
        return None

    for vi, v in enumerate(variants):
        if not isinstance(v, dict):
            continue
        ctx = v.get("context")
        for side in ("attacker", "victim"):
            ref = v.get(side)
            if not is_str(ref) or ref not in by_id:
                continue
            ci, c = by_id[ref]
            used.add(ref)
            if c.get("role") != side:
                continue
            ne = c.get("nativeEvents")
            if side == "attacker" and ctx in CHAIN_CONTEXTS and ne is None:
                rep.warn(f"clips[{ci}].nativeEvents", f"attacker clip '{ref}' is used in {ctx} without "
                                                      "nativeEvents: the chain window will not open")
            if isinstance(ne, dict) and is_int(ne.get("copyFrom")) and ctx in ORIGINAL_CLIPS:
                want = ORIGINAL_CLIPS[ctx][side == "victim"]
                if ne["copyFrom"] != want:
                    rep.warn(f"clips[{ci}].nativeEvents.copyFrom",
                             f"{ne['copyFrom']} is not the original {side} clip of {ctx} ({want}) used by "
                             f"variants[{vi}]")
        # Both sides custom (as the game's loader): the longer clip more than 1.5x the shorter.
        a = frames_of(v.get("attacker"))
        b = frames_of(v.get("victim"))
        if a and b and max(a, b) > 1.5 * min(a, b):
            rep.warn(f"variants[{vi}]", f"attacker {a} frames and victim {b} frames differ by more than 50%")
    for i, c in enumerate(clips):
        if not isinstance(c, dict):
            continue
        if is_str(c.get("id")) and c["id"] not in used:
            rep.warn(f"clips[{i}]", f"clip '{c['id']}' is not used by any variant")
        evs = c.get("events")
        if isinstance(evs, list) and evs:
            # The runtime plays blood and sound (game:<n>) events on the clip's own character, as the game's
            # own event records (docs/ANIMATION_PACKS.md section 6); the rest are kept for later versions.
            role = "victim" if c.get("role") == "victim" else "attacker"
            def playable(e):
                return (isinstance(e, dict) and e.get("target", role) == role and
                        (e.get("type") == "blood" or
                         (e.get("type") == "sound" and is_str(e.get("cue")) and e["cue"].startswith("game:"))))
            unplayed = sum(1 for e in evs if not playable(e))
            if unplayed:
                rep.warn(f"clips[{i}].events", f"{unplayed} events are validated but not played by this version "
                                                f"(it plays blood and sound events on the clip's own character)")
        ne = c.get("nativeEvents")
        if squ_table is not None and isinstance(ne, dict) and is_int(ne.get("copyFrom")):
            cf = ne["copyFrom"]
            if cf >= len(squ_table) or squ_table[cf] == 0:
                rep.warn(f"clips[{i}].nativeEvents.copyFrom", f"PLAYER.squ has no event block for id {cf}: "
                                                              "the clip will have no events")


# --------------------------------------------------------------------------------------------------
# validate
# --------------------------------------------------------------------------------------------------

def validate(pack_path, player_m=None, player_squ=None):
    """Validates a pack (folder or zip). Returns (Report, manifest dict or None, source or None)."""
    rep = Report()
    src = open_source(pack_path, rep)
    if src is None:
        if not rep.errors:
            rep.error("(pack)", f"{pack_path}: no such folder or zip")
        return rep, None, None
    raw = src.manifest_bytes()
    if raw is None:
        rep.error("tzanim.json", "no tzanim.json at the top of the pack: not an animation pack")
        return rep, None, src
    if raw.startswith(b"\xef\xbb\xbf"):
        rep.warn("tzanim.json", "starts with a UTF-8 byte order mark (accepted; better saved without)")
        raw = raw[3:]
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as e:
        rep.error("tzanim.json", f"not UTF-8: {e}")
        return rep, None, src
    try:
        doc, dups = load_json_strict(text, "tzanim.json")
    except ValueError as e:
        rep.error("tzanim.json", str(e))
        return rep, None, src
    for d in dups:
        rep.error("tzanim.json", d)
    if not check_manifest(rep, doc):
        return rep, doc if isinstance(doc, dict) else None, src
    check_schema(rep, doc)
    loaded = check_clip_data(rep, src, doc, {})
    player = load_player_m(rep, player_m) if player_m else None
    squ_table = load_player_squ(rep, player_squ) if player_squ else None
    warnings_for(rep, doc, loaded, player, squ_table)
    return rep, doc, src


def cmd_validate(args):
    if not Path(args.pack).exists():
        print(f"tzanim: {args.pack}: no such folder or zip", file=sys.stderr)
        return 2
    rep, doc, _ = validate(args.pack, args.player_m, args.player_squ)
    if args.json:
        print(json.dumps({"pack": str(args.pack), "valid": rep.ok,
                          "id": doc.get("id") if isinstance(doc, dict) else None,
                          "errors": [{"path": p, "message": m} for p, m in rep.errors],
                          "warnings": [{"path": p, "message": m} for p, m in rep.warnings]}, indent=1))
    else:
        for p, m in rep.errors:
            print(f"error: {p}: {m}")
        for p, m in rep.warnings:
            print(f"warning: {p}: {m}")
        pid = doc.get("id") if isinstance(doc, dict) else "?"
        print(f"{args.pack}: {'valid' if rep.ok else 'INVALID'} (pack id {pid}; "
              f"{len(rep.errors)} errors, {len(rep.warnings)} warnings)")
    return 0 if rep.ok else 1


# --------------------------------------------------------------------------------------------------
# info
# --------------------------------------------------------------------------------------------------

def cmd_info(args):
    if not Path(args.pack).exists():
        print(f"tzanim: {args.pack}: no such folder or zip", file=sys.stderr)
        return 2
    rep, doc, _ = validate(args.pack)
    if not isinstance(doc, dict):
        for p, m in rep.errors:
            print(f"error: {p}: {m}")
        return 1
    print(f"{doc.get('name')} ({doc.get('id')} {doc.get('version')}), format {doc.get('formatVersion')}")
    authors = doc.get("authors") if isinstance(doc.get("authors"), list) else []
    print("  authors: " + ", ".join(str(a.get("name")) for a in authors if isinstance(a, dict)))
    print(f"  license: {doc.get('license')}")
    clips = [c for c in doc.get("clips", []) if isinstance(c, dict)] if isinstance(doc.get("clips"), list) else []
    print(f"  clips: {len(clips)}")
    counts = {}
    for c in clips:
        evs = c.get("events") if isinstance(c.get("events"), list) else []
        for ev in evs:
            if isinstance(ev, dict):
                counts[str(ev.get("type"))] = counts.get(str(ev.get("type")), 0) + 1
        ne = c.get("nativeEvents")
        ne_s = f", events of id {ne.get('copyFrom')}" if isinstance(ne, dict) else ""
        print(f"    {c.get('id')}: {c.get('role')}, {c.get('frames')} frames "
              f"({c.get('frames', 0) / FRAME_RATE if is_int(c.get('frames')) else 0:.2f} s), "
              f"{c.get('file')} motion {c.get('motion')}, root {c.get('rootMotion')}{ne_s}, {len(evs)} event(s)")
    variants = [v for v in doc.get("variants", []) if isinstance(v, dict)] if isinstance(doc.get("variants"), list) else []
    per = {}
    for v in variants:
        per.setdefault(str(v.get("context")), []).append(v)
    print(f"  variants: {len(variants)} in {len(per)} context(s)")
    for ctx in sorted(per):
        print(f"    {ctx}: {len(per[ctx])}: " + ", ".join(
            f"{v.get('id')} ({v.get('attacker')} / {v.get('victim')}, weight {v.get('weight', 1)})" for v in per[ctx]))
    print("  events: " + (", ".join(f"{k} {n}" for k, n in sorted(counts.items())) or "none"))
    print(f"  validation: {'valid' if rep.ok else 'INVALID'} ({len(rep.errors)} errors, {len(rep.warnings)} warnings)")
    return 0 if rep.ok else 1


# --------------------------------------------------------------------------------------------------
# init
# --------------------------------------------------------------------------------------------------

INIT_README = """{name}
{underline}

An animation pack for Tenchu Z PC (format tzanim, version 1).
Specification: docs/ANIMATION_PACKS.md in the Tenchu Z PC repository.

Next steps
1. Put your clip data in clips/ as .m files (the game's motion format). An editor can export
   a tzclip.json instead; convert it with:
       python tools/tzanim.py clip my_clip.tzclip.json clips/my_clip.m
   Do not name a clip after a game file (player.m, common.m, ...).
2. Edit tzanim.json: one entry in "clips" per animation (file, motion index, frame count, role),
   and one entry in "variants" per kill (context, attacker clip, victim clip). The template has
   one placeholder clip and variant; replace them.
3. Check it:   python tools/tzanim.py validate "{folder}"
   With your disc's files it also checks rest-pose filling and event blocks:
       python tools/tzanim.py validate "{folder}" --player-m PLAYER.m --player-squ PLAYER.squ
4. Make a zip: python tools/tzanim.py pack "{folder}" "{folder}.zip"
   and put it (or the folder) in mods/files/ of Tenchu Z PC.

Only share work you may share. Clips derived from the game's own motions are game data:
never distribute them.
"""


def cmd_init(args):
    folder = Path(args.folder)
    rep = Report()
    check_str(rep, "--id", args.id, regex=ID_RE, what="pack id (3-64 chars a-z 0-9 . _ -, first a letter or digit)")
    check_str(rep, "--name", args.name, 1, 80)
    check_str(rep, "--author", args.author, 1, 80)
    if rep.errors:
        for p, m in rep.errors:
            print(f"tzanim: {p}: {m}", file=sys.stderr)
        return 2
    if (folder / "tzanim.json").exists():
        print(f"tzanim: {folder / 'tzanim.json'} exists; not overwritten", file=sys.stderr)
        return 1
    (folder / "clips").mkdir(parents=True, exist_ok=True)
    doc = {
        "format": FORMAT, "formatVersion": FORMAT_VERSION,
        "id": args.id, "name": args.name, "version": "0.1.0",
        "authors": [{"name": args.author, "role": "animation"}],
        "license": "All rights reserved",
        "description": "",
        "game": {"titleId": TITLE_ID, "motionSet": MOTION_SET, "baseMotions": BASE_MOTIONS},
        "skeleton": {"id": SKELETON_ID, "bones": BONES},
        "frameRate": FRAME_RATE,
        "clips": [
            {"id": "my_attacker", "file": "clips/my_kill.m", "motion": 0, "frames": 120, "role": "attacker",
             "rootMotion": "none", "nativeEvents": {"copyFrom": 145}},
            {"id": "my_victim", "file": "clips/my_kill.m", "motion": 1, "frames": 120, "role": "victim",
             "rootMotion": "none"},
        ],
        "variants": [
            {"id": "my_rear_kill", "context": "crouch-rear", "attacker": "my_attacker", "victim": "my_victim",
             "weight": 1, "label": args.name[:80]},
        ],
        "createdWith": {"tool": "tzanim.py init", "version": str(FORMAT_VERSION)},
    }
    with open(folder / "tzanim.json", "w", encoding="utf-8", newline="\n") as f:
        f.write(json.dumps(doc, indent=2, ensure_ascii=False) + "\n")
    readme = folder / "README.txt"
    if not readme.exists():
        with open(readme, "w", encoding="utf-8", newline="\n") as f:
            f.write(INIT_README.format(name=args.name, underline="=" * len(args.name), folder=folder.as_posix()))
    print(f"{folder}: tzanim.json and README.txt written; add clips/my_kill.m (2 motions) or edit the clips")
    return 0


# --------------------------------------------------------------------------------------------------
# clip: tzclip.json -> .m
# --------------------------------------------------------------------------------------------------

def tzclip_to_motion(doc):
    """Converts a parsed tzclip document into a MotionFile with one motion. Raises ValueError listing
    every problem found."""
    errs = []
    if not isinstance(doc, dict):
        raise ValueError("tzclip: must be a JSON object")
    allowed = {"format", "formatVersion", "frames", "bones", "tracks"}
    for k in doc:
        if k not in allowed and not k.startswith("x-"):
            errs.append(f"{k}: unknown field")
    for k in ("format", "formatVersion", "frames", "bones", "tracks"):
        if k not in doc:
            errs.append(f"{k}: required field missing")
    if errs:
        raise ValueError("; ".join(errs))
    if doc["format"] != "tzclip":
        errs.append(f"format: must be \"tzclip\", not {json.dumps(doc['format'])}")
    fv = doc["formatVersion"]
    if not is_int(fv) or fv < 1:
        errs.append("formatVersion: must be 1")
    elif fv > 1:
        raise ValueError(f"formatVersion: tzclip version {fv} needs a newer tzanim.py (this one reads 1)")
    frames = doc["frames"]
    if not is_int(frames) or not 1 <= frames <= 3600:
        errs.append(f"frames: must be an integer 1..3600, not {json.dumps(frames)}")
        frames = None
    if not is_int(doc["bones"]) or doc["bones"] != BONES:
        errs.append(f"bones: must be {BONES}")
    tracks_in = doc["tracks"]
    if not isinstance(tracks_in, list):
        errs.append("tracks: must be an array")
        tracks_in = []
    if errs:
        raise ValueError("; ".join(errs))
    length = frames * TICKS
    tracks = [{"rot": [], "pos": []} for _ in range(BONES)]
    seen = set()
    for i, tr in enumerate(tracks_in):
        p = f"tracks[{i}]"
        if not isinstance(tr, dict):
            errs.append(f"{p}: must be an object")
            continue
        for k in tr:
            if k not in ("bone", "rot", "pos") and not k.startswith("x-"):
                errs.append(f"{p}.{k}: unknown field")
        b = tr.get("bone")
        if not is_int(b) or not 0 <= b < BONES:
            errs.append(f"{p}.bone: must be an integer 0..{BONES - 1}")
            continue
        if b in seen:
            errs.append(f"{p}.bone: bone {b} appears twice")
            continue
        seen.add(b)
        for kind, width in (("rot", 5), ("pos", 4)):
            keys = tr.get(kind)
            if keys is None:
                continue
            if not isinstance(keys, list):
                errs.append(f"{p}.{kind}: must be an array of keys")
                continue
            prev = None
            out = []
            for k, key in enumerate(keys):
                kp = f"{p}.{kind}[{k}]"
                if not isinstance(key, list) or len(key) != width or not all(is_num(x) for x in key):
                    errs.append(f"{kp}: must be [frame, {'x, y, z, w' if kind == 'rot' else 'x, y, z'}] "
                                "(finite numbers)")
                    prev = None
                    continue
                fr = float(key[0])
                if k == 0 and fr != 0:
                    errs.append(f"{kp}: the first key must be at frame 0 (is {fr:g})")
                if prev is not None and fr <= prev:
                    errs.append(f"{kp}: frame {fr:g} not after the previous key ({prev:g})")
                if fr < 0 or fr > frames:
                    errs.append(f"{kp}: frame {fr:g} outside 0..{frames}")
                prev = fr
                vals = [float(x) for x in key[1:]]
                if kind == "rot":
                    n = math.sqrt(sum(x * x for x in vals))
                    if not 0.99 <= n <= 1.01:
                        errs.append(f"{kp}: quaternion length {n:.4f} (must be 0.99..1.01)")
                        continue
                    vals = [x / n for x in vals]
                elif any(abs(x) > 10000 for x in vals):
                    errs.append(f"{kp}: position beyond 10000 units")
                    continue
                out.append(tuple([min(fr * TICKS, length)] + vals))
            tracks[b][kind] = out
    if errs:
        shown = errs[:40]
        more = f"; ... {len(errs) - 40} more" if len(errs) > 40 else ""
        raise ValueError("; ".join(shown) + more)
    return tz_motion.MotionFile([{"length": length, "frames": frames, "tracks": tracks}], BONES)


def cmd_clip(args):
    try:
        text = Path(args.input).read_text(encoding="utf-8-sig")
    except (OSError, UnicodeDecodeError) as e:
        print(f"tzanim: {args.input}: {e}", file=sys.stderr)
        return 2
    try:
        doc, dups = load_json_strict(text, args.input)
        if dups:
            raise ValueError("; ".join(dups))
        mf = tzclip_to_motion(doc)
    except ValueError as e:
        print(f"error: {args.input}: {e}")
        return 1
    data = tz_motion.write(mf)
    Path(args.output).parent.mkdir(parents=True, exist_ok=True)
    Path(args.output).write_bytes(data)
    m = mf.motions[0]
    keys = sum(len(t["rot"]) + len(t["pos"]) for t in m["tracks"])
    empty = sum(1 for t in m["tracks"] if not t["rot"] or not t["pos"])
    print(f"{args.output}: 1 motion, {m['frames']} frames ({m['length']:g} ticks), {keys} keys, "
          f"{empty} bone(s) with an empty track (rest pose at load)")
    return 0


# --------------------------------------------------------------------------------------------------
# pack: folder -> deterministic zip
# --------------------------------------------------------------------------------------------------

def cmd_pack(args):
    folder = Path(args.folder)
    if not (folder / "tzanim.json").is_file():
        print(f"tzanim: {folder}: no tzanim.json", file=sys.stderr)
        return 2
    rep, _, src = validate(folder, args.player_m, args.player_squ)
    for p, m in rep.errors:
        print(f"error: {p}: {m}")
    for p, m in rep.warnings:
        print(f"warning: {p}: {m}")
    if not rep.ok:
        print(f"{folder}: INVALID, no zip written")
        return 1
    out = Path(args.output).resolve()
    top = folder.resolve().name
    files = [f for f in src.files() if (folder / f).resolve() != out]
    out.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as zf:
        for rel in files:
            info = zipfile.ZipInfo(f"{top}/{rel}", date_time=(1980, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            info.create_system = 3  # same bytes on every host OS
            zf.writestr(info, (folder / rel).read_bytes())
    print(f"{out}: {len(files)} files in {top}/")
    return 0


# --------------------------------------------------------------------------------------------------
# example: a local test pack from the player's own disc
# --------------------------------------------------------------------------------------------------

EXAMPLE_WARNING = ("This pack is built from motions of YOUR OWN game disc: it is game data. "
                   "Use it only locally for testing; never share or upload it.")

# (clip id, role, original runtime id, time scale, copyFrom or None)
EXAMPLE_CLIPS = [
    ("rear_slow_atk", "attacker", 145, 1.25, 145),
    ("rear_slow_vic", "victim", 146, 1.25, 146),
    ("finisher_slow_atk", "attacker", 362, 1.5, 362),
    ("finisher_slow_vic", "victim", 363, 1.5, 363),
    ("door_slow_atk", "attacker", 159, 1.2, 159),
    ("door_slow_vic", "victim", 161, 1.2, 161),
    ("chain4_slow_atk", "attacker", 143, 1.25, 143),
    ("chain4_slow_vic", "victim", 144, 1.25, 144),
]
EXAMPLE_VARIANTS = [
    ("rear_slow", "crouch-rear", "rear_slow_atk", "rear_slow_vic", "Rear kill, 1.25x slower"),
    ("finisher_slow", "standing-finisher", "finisher_slow_atk", "finisher_slow_vic", "Standing finisher, 1.5x slower"),
    ("door_slow", "door", "door_slow_atk", "door_slow_vic", "Door kill, 1.2x slower"),
    ("chain4_slow", "chain-4", "chain4_slow_atk", "chain4_slow_vic", "Fourth chain kill, 1.25x slower"),
]


def stretch(m, scale):
    """A copy of motion m played 'scale' times slower: key times scaled, frames rounded, length =
    frames x 160; keys past the new end are dropped and the first of them clamped to the end."""
    frames = int(round(m["frames"] * scale))
    length = frames * TICKS
    tracks = []
    for tr in m["tracks"]:
        nt = {}
        for kind in ("rot", "pos"):
            out = []
            for k in tr[kind]:
                t = k[0] * scale
                if t >= length:
                    if not out or out[-1][0] < length:
                        out.append((length,) + tuple(k[1:]))
                    break
                out.append((t,) + tuple(k[1:]))
            nt[kind] = out
        tracks.append(nt)
    return {"length": length, "frames": frames, "tracks": tracks}


def cmd_example(args):
    print("WARNING: " + EXAMPLE_WARNING, file=sys.stderr)
    try:
        src = tz_motion.parse(Path(args.player_m).read_bytes())
    except (OSError, ValueError) as e:
        print(f"tzanim: {args.player_m}: {e}", file=sys.stderr)
        return 2
    if len(src.motions) != BASE_MOTIONS or src.bones != BONES:
        print(f"tzanim: {args.player_m}: {len(src.motions)} motions x {src.bones} bones, expected "
              f"{BASE_MOTIONS} x {BONES}", file=sys.stderr)
        return 1
    out = Path(args.folder)
    (out / "clips").mkdir(parents=True, exist_ok=True)
    motions, clips = [], []
    for idx, (cid, role, rid, scale, copy) in enumerate(EXAMPLE_CLIPS):
        m = stretch(src.by_id(rid), scale)
        motions.append(m)  # file order: motion index = position in clips/variants.m
        c = {"id": cid, "file": "clips/variants.m", "motion": idx, "frames": m["frames"], "role": role,
             "rootMotion": "none"}
        if copy is not None:
            c["nativeEvents"] = {"copyFrom": copy}
        c["x-source"] = {"runtimeId": rid, "timeScale": scale}
        clips.append(c)
    (out / "clips" / "variants.m").write_bytes(tz_motion.write(tz_motion.MotionFile(motions, BONES)))
    doc = {
        "format": FORMAT, "formatVersion": FORMAT_VERSION,
        "id": "local.test-variants", "name": "Local test variants (not for sharing)", "version": "1.0.0",
        "authors": [{"name": "tzanim.py example", "role": "generated"}],
        "license": "Game data from your own disc: do not distribute",
        "description": "Time-stretched copies of original kill clips, for testing pack loading, pairing "
                       "and fallback. " + EXAMPLE_WARNING,
        "game": {"titleId": TITLE_ID, "motionSet": MOTION_SET, "baseMotions": BASE_MOTIONS},
        "skeleton": {"id": SKELETON_ID, "bones": BONES},
        "frameRate": FRAME_RATE,
        "clips": clips,
        "variants": [{"id": vid, "context": ctx, "attacker": a, "victim": v, "weight": 1, "label": lab}
                     for vid, ctx, a, v, lab in EXAMPLE_VARIANTS],
        "createdWith": {"tool": "tzanim.py example", "version": str(FORMAT_VERSION)},
        "x-local-test": True,
    }
    with open(out / "tzanim.json", "w", encoding="utf-8", newline="\n") as f:
        f.write(json.dumps(doc, indent=2) + "\n")
    with open(out / "README.txt", "w", encoding="utf-8", newline="\n") as f:
        f.write("Local test pack: local.test-variants\n\n" + EXAMPLE_WARNING + "\n\n"
                "Built by tools/tzanim.py example from DATA/MOTION/player.m of your disc.\n"
                f"clips/variants.m holds {len(EXAMPLE_CLIPS)} motions (file order = motion index):\n")
        for idx, (cid, role, rid, scale, copy) in enumerate(EXAMPLE_CLIPS):
            f.write(f"  {idx}: {cid}: original id {rid} x {scale}, {motions[idx]['frames']} frames"
                    + (f", events of id {copy}" if copy is not None else "") + "\n")
        f.write("Variants: " + ", ".join(f"{vid} ({ctx})" for vid, ctx, *_ in EXAMPLE_VARIANTS) + "\n")
    rep, _, _ = validate(out, args.player_m, args.player_squ)
    for p, m in rep.errors:
        print(f"error: {p}: {m}")
    for p, m in rep.warnings:
        print(f"warning: {p}: {m}")
    print(f"{out}: {len(clips)} clips, {len(EXAMPLE_VARIANTS)} variants; "
          f"{'valid' if rep.ok else 'INVALID'} ({len(rep.errors)} errors, {len(rep.warnings)} warnings)")
    return 0 if rep.ok else 1


# --------------------------------------------------------------------------------------------------

def main(argv=None):
    ap = argparse.ArgumentParser(prog="tzanim.py", description="Tenchu Z animation packs (tzanim 1)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("validate", help="check a pack folder or zip")
    p.add_argument("pack")
    p.add_argument("--player-m")
    p.add_argument("--player-squ")
    p.add_argument("--json", action="store_true")
    p.set_defaults(func=cmd_validate)
    p = sub.add_parser("init", help="write a template pack")
    p.add_argument("folder")
    p.add_argument("--id", required=True)
    p.add_argument("--name", required=True)
    p.add_argument("--author", required=True)
    p.set_defaults(func=cmd_init)
    p = sub.add_parser("clip", help="convert a tzclip.json to a one-motion .m")
    p.add_argument("input")
    p.add_argument("output")
    p.set_defaults(func=cmd_clip)
    p = sub.add_parser("info", help="summary of a pack")
    p.add_argument("pack")
    p.set_defaults(func=cmd_info)
    p = sub.add_parser("pack", help="validate and zip a pack folder")
    p.add_argument("folder")
    p.add_argument("output")
    p.add_argument("--player-m")
    p.add_argument("--player-squ")
    p.set_defaults(func=cmd_pack)
    p = sub.add_parser("example", help="build a LOCAL test pack from your own disc (never share it)")
    p.add_argument("folder")
    p.add_argument("--player-m", required=True)
    p.add_argument("--player-squ", required=True)
    p.set_defaults(func=cmd_example)
    args = ap.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
