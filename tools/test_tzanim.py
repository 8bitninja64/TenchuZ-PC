"""tools/tzanim.py on synthetic data only (no game files): a valid pack, one failing case per rule,
zip packs, the tzclip converter and the pack command. Run: python tools/test_tzanim.py

Each manifest case runs twice: with the JSON schema check (if jsonschema is installed) and with the
hand-written checks alone, which must catch everything by themselves (the game has no schema library)."""
import copy
import json
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import tz_motion  # noqa: E402
import tzanim  # noqa: E402

failures = 0
checks = 0
TMP = Path(tempfile.mkdtemp(prefix="tzanim_test_"))


def expect(ok, what):
    global failures, checks
    checks += 1
    if not ok:
        print("FAIL:", what)
        failures += 1


# ---- synthetic clip data -------------------------------------------------------------------------

def motion(frames, bones=28, empty_bones=(), rot=None, pos=None):
    """A motion with keys at 0 and at the end for every bone (bones in empty_bones get no keys)."""
    length = frames * 160.0
    tracks = []
    for b in range(bones):
        if b in empty_bones:
            tracks.append({"rot": [], "pos": []})
            continue
        tracks.append({"rot": rot if rot is not None else [(0.0, 0.0, 0.0, 0.0, 1.0), (length, 0.0, 0.6, 0.0, 0.8)],
                       "pos": pos if pos is not None else [(0.0, 0.0, 95.0, 0.0), (length, 1.0, 95.0, 2.0)]})
    return {"length": length, "frames": frames, "tracks": tracks}


def m_bytes(motions):
    return tz_motion.write(tz_motion.MotionFile(motions, len(motions[0]["tracks"])))


def squ_bytes(n_entries, with_block=()):
    """A .squ: n table entries (+ terminator); entries in with_block point to a tiny block."""
    table = bytearray((n_entries + 1) * 4)
    blocks = bytearray()
    import struct
    for i in range(n_entries):
        if i in with_block:
            struct.pack_into(">I", table, i * 4, len(table) + len(blocks))
            blocks += b"\xff" * 32 + b"\x00\x05\x00\x01" + b"\xff\xff\xff\xff"
    struct.pack_into(">I", table, n_entries * 4, 0xFFFFFFFF)
    return bytes(table + blocks)


BASE = {
    "format": "tzanim", "formatVersion": 1, "id": "test.pack", "name": "Test pack", "version": "1.0.0",
    "authors": [{"name": "Tester"}], "license": "CC0-1.0",
    "game": {"titleId": "465307D7", "motionSet": "player", "baseMotions": 441},
    "skeleton": {"id": "tenchuz.human28", "bones": 28}, "frameRate": 30,
    "clips": [
        {"id": "atk", "file": "clips/kill.m", "motion": 0, "frames": 120, "role": "attacker", "rootMotion": "none",
         "nativeEvents": {"copyFrom": 145}},
        {"id": "vic", "file": "clips/kill.m", "motion": 1, "frames": 130, "role": "victim", "rootMotion": "in-place"},
    ],
    "variants": [{"id": "v1", "context": "crouch-rear", "attacker": "atk", "victim": "vic", "weight": 2}],
}
GOOD_MOTIONS = [motion(120), motion(130, empty_bones=(26, 27))]


def make_pack(name, doc=None, motions=None, files=None, raw_manifest=None):
    """Writes a pack folder. files: extra {relpath: bytes}."""
    d = TMP / name
    if d.exists():
        shutil.rmtree(d)
    (d / "clips").mkdir(parents=True)
    text = raw_manifest if raw_manifest is not None else json.dumps(doc if doc is not None else BASE, indent=1)
    (d / "tzanim.json").write_text(text, encoding="utf-8", newline="\n")
    (d / "clips" / "kill.m").write_bytes(m_bytes(motions if motions is not None else GOOD_MOTIONS))
    for rel, data in (files or {}).items():
        p = d / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
    return d


def run_both(path, **kw):
    """validate with and without the schema check; returns the two reports."""
    rep_schema, _, _ = tzanim.validate(path, **kw)
    saved = tzanim.check_schema
    tzanim.check_schema = lambda rep, doc: None
    try:
        rep_hand, _, _ = tzanim.validate(path, **kw)
    finally:
        tzanim.check_schema = saved
    return rep_schema, rep_hand


def expect_valid(path, what, **kw):
    for label, rep in zip(("schema", "hand"), run_both(path, **kw)):
        expect(rep.ok, f"{what} [{label}] valid; errors: {rep.errors}")


def expect_error(name, mutate, path_prefix, what, motions=None, files=None, raw=None):
    doc = copy.deepcopy(BASE)
    if mutate:
        mutate(doc)
    d = make_pack(name, doc, motions, files, raw)
    for label, rep in zip(("schema", "hand"), run_both(d)):
        hit = [e for e in rep.errors if e[0].startswith(path_prefix)]
        expect(hit, f"{what} [{label}]: expected an error at '{path_prefix}', got {rep.errors}")


def has_warning(rep, prefix, text):
    return any(p.startswith(prefix) and text in m for p, m in rep.warnings)


# ---- valid pack ------------------------------------------------------------------------------------

good = make_pack("good")
expect_valid(good, "base pack")
rep, _ = run_both(good)
expect(not rep.warnings, f"base pack has no warnings: {rep.warnings}")

# x- keys allowed at top level, in clips and in variants; x- event types allowed.
def add_x(d):
    d["x-studio"] = {"project": "abc"}
    d["clips"][0]["x-note"] = 1
    d["variants"][0]["x-pose"] = [1, 2]
    d["clips"][1]["events"] = [{"frame": 3, "type": "x-studio-marker", "anything": True},
                               {"frame": 10, "type": "blood", "bone": 3, "amount": 0.5, "direction": [0, 1, 0],
                                "style": "spray", "target": "victim", "id": "b1"},
                               {"frame": 11, "type": "sound", "cue": "game:12", "volume": 1},
                               {"frame": 12, "type": "impact", "bone": 1, "strength": 0.2},
                               {"frame": 13, "type": "camera", "shot": "close", "duration": 30, "blend": 0},
                               {"frame": 129, "type": "dismember", "part": "head", "bone": 5}]
doc = copy.deepcopy(BASE)
add_x(doc)
xp = make_pack("xkeys", doc)
expect_valid(xp, "x- keys and all event types")
rep, _ = run_both(xp)
expect(has_warning(rep, "clips[1].events", "6 events are validated but not played"), f"events warning: {rep.warnings}")

# A "original" side is fine; unused clip warning.
doc = copy.deepcopy(BASE)
doc["variants"] = [{"id": "v1", "context": "crouch-rear", "attacker": "atk", "victim": "original"}]
op = make_pack("original_side", doc)
expect_valid(op, "variant with an original side")
rep, _ = run_both(op)
expect(has_warning(rep, "clips[1]", "not used by any variant"), f"unused clip warning: {rep.warnings}")

# ---- one failing case per rule --------------------------------------------------------------------

expect_error("bad_format", lambda d: d.update(format="tzanims"), "format", "bad format const")
expect_error("bad_title", lambda d: d["game"].update(titleId="4D5307E6"), "game.titleId", "bad titleId")
expect_error("bad_base", lambda d: d["game"].update(baseMotions=440), "game.baseMotions", "bad baseMotions")
expect_error("bad_set", lambda d: d["game"].update(motionSet="common"), "game.motionSet", "bad motionSet")
expect_error("bad_skel", lambda d: d["skeleton"].update(bones=22), "skeleton.bones", "bad skeleton bones")
expect_error("bad_rate", lambda d: d.update(frameRate=60), "frameRate", "bad frame rate")
expect_error("bad_id", lambda d: d.update(id="Bad Id"), "id", "bad pack id")
expect_error("bad_version", lambda d: d.update(version="1.0"), "version", "bad version")
expect_error("no_authors", lambda d: d.update(authors=[]), "authors", "empty authors")
expect_error("missing_license", lambda d: d.pop("license"), "license", "missing license")
expect_error("unknown_top", lambda d: d.update(colour="red"), "colour", "unknown top-level key")
expect_error("unknown_clip", lambda d: d["clips"][0].update(speed=2), "clips[0].speed", "unknown clip key")
expect_error("x_in_game", lambda d: d["game"].update({"x-foo": 1}), "game.x-foo", "x- key where not allowed")
expect_error("bad_weight", lambda d: d["variants"][0].update(weight=0), "variants[0].weight", "weight 0")
expect_error("bool_int", lambda d: d["clips"][0].update(motion=True), "clips[0].motion", "boolean as integer")
expect_error("bad_context", lambda d: d["variants"][0].update(context="crouch-back"), "variants[0].context",
             "unknown context")
expect_error("v2", lambda d: d.update(formatVersion=2), "formatVersion", "formatVersion 2")
d2 = make_pack("v2_msg", dict(BASE, formatVersion=2))
r, _, _ = tzanim.validate(d2)
expect(any("needs a newer Tenchu Z PC" in m for _, m in r.errors), f"formatVersion 2 message: {r.errors}")
expect_error("dup_key", None, "tzanim.json", "duplicate JSON key",
             raw=json.dumps(BASE).replace('"name": "Test pack"', '"name": "Test pack", "name": "Again"'))
expect_error("nan", None, "tzanim.json", "NaN in JSON", raw=json.dumps(BASE).replace('"frameRate": 30', '"frameRate": NaN'))
expect_error("dup_clip", lambda d: d["clips"][1].update(id="atk"), "clips[1].id", "duplicate clip id")
expect_error("dup_variant", lambda d: d["variants"].append(dict(d["variants"][0])), "variants[1].id",
             "duplicate variant id")
expect_error("missing_clip", lambda d: d["variants"][0].update(victim="nope"), "variants[0].victim", "missing clip")
expect_error("role_mismatch", lambda d: d["variants"][0].update(attacker="vic"), "variants[0].attacker",
             "role mismatch")
expect_error("both_original", lambda d: d["variants"][0].update(attacker="original", victim="original"),
             "variants[0]", "both original")
expect_error("escape", lambda d: d["clips"][0].update(file="../kill.m"), "clips[0].file", "path with ..")
expect_error("escape2", lambda d: d["clips"][0].update(file="clips/../../kill.m"), "clips[0].file", "path with inner ..")
expect_error("abs", lambda d: d["clips"][0].update(file="/clips/kill.m"), "clips[0].file", "absolute path")
expect_error("drive", lambda d: d["clips"][0].update(file="C:/kill.m"), "clips[0].file", "drive letter")
expect_error("backslash", lambda d: d["clips"][0].update(file="clips\\kill.m"), "clips[0].file", "backslash")
expect_error("gamename", lambda d: d["clips"][0].update(file="clips/Player.M"), "clips[0].file", "game file name",
             files={"clips/Player.M": m_bytes(GOOD_MOTIONS)})
expect_error("gamename2", lambda d: d["clips"][0].update(file="rk.m"), "clips[0].file", "game file name rk.m",
             files={"rk.m": m_bytes(GOOD_MOTIONS)})
expect_error("notfound", lambda d: d["clips"][0].update(file="clips/other.m"), "clips[0].file", "missing .m file")
expect_error("not_m", lambda d: d["clips"][0].update(file="clips/kill.anim"), "clips[0].file", "not a .m",
             files={"clips/kill.anim": m_bytes(GOOD_MOTIONS)})
expect_error("garbage", None, "clips[0].file", "unreadable .m", files={"clips/kill.m": b"mOT\0garbage"})
expect_error("bones", None, "clips[0].file", "wrong bone count",
             motions=[motion(120, bones=22), motion(130, bones=22)])
expect_error("motion_idx", lambda d: d["clips"][1].update(motion=2), "clips[1].motion", "motion index past the file")
expect_error("frames", lambda d: d["clips"][1].update(frames=131), "clips[1].frames", "frames mismatch")
bad_len = motion(130)
bad_len["length"] = 130 * 160.0 + 5
expect_error("length", None, "clips[1].frames", "length mismatch", motions=[motion(120), bad_len])
expect_error("first_key", None, "clips[0].data", "first key not 0",
             motions=[motion(120, rot=[(16.0, 0, 0, 0, 1.0)]), motion(130)])
expect_error("unordered", None, "clips[0].data", "unordered keys",
             motions=[motion(120, pos=[(0.0, 0, 0, 0), (800.0, 0, 0, 0), (400.0, 0, 0, 0)]), motion(130)])
expect_error("past_end", None, "clips[0].data", "key past the end",
             motions=[motion(120, pos=[(0.0, 0, 0, 0), (120 * 160.0 + 1, 0, 0, 0)]), motion(130)])
expect_error("quat", None, "clips[0].data", "non-unit quaternion",
             motions=[motion(120, rot=[(0.0, 0, 0, 0, 0.5)]), motion(130)])
expect_error("posrange", None, "clips[0].data", "position beyond 10000",
             motions=[motion(120, pos=[(0.0, 0, 20000.0, 0)]), motion(130)])
expect_error("ev_frame", lambda d: d["clips"][1].update(events=[{"frame": 130, "type": "blood"}]),
             "clips[1].events[0].frame", "event frame out of range")
expect_error("ev_type", lambda d: d["clips"][1].update(events=[{"frame": 1, "type": "explode"}]),
             "clips[1].events[0].type", "unknown event type")
expect_error("ev_xbad", lambda d: d["clips"][1].update(events=[{"frame": 1, "type": "x-Studio"}]),
             "clips[1].events[0].type", "malformed x- event type")
expect_error("ev_field", lambda d: d["clips"][1].update(events=[{"frame": 1, "type": "blood", "cue": "game:1"}]),
             "clips[1].events[0].cue", "field of another event type")
expect_error("ev_cue", lambda d: d["clips"][1].update(events=[{"frame": 1, "type": "sound", "cue": "sounds/a.wav"}]),
             "clips[1].events[0].cue", "pack sound file (reserved)")
expect_error("ev_nocue", lambda d: d["clips"][1].update(events=[{"frame": 1, "type": "sound"}]),
             "clips[1].events[0].cue", "sound without cue")
expect_error("ev_amount", lambda d: d["clips"][1].update(events=[{"frame": 1, "type": "blood", "amount": 2}]),
             "clips[1].events[0].amount", "amount out of range")
expect_error("ev_part", lambda d: d["clips"][1].update(events=[{"frame": 1, "type": "dismember", "part": "tail"}]),
             "clips[1].events[0].part", "bad dismember part")
expect_error("ev_dupid", lambda d: d["clips"][1].update(events=[{"frame": 1, "type": "impact", "id": "a"},
                                                               {"frame": 2, "type": "impact", "id": "a"}]),
             "clips[1].events[1].id", "duplicate event id")
expect_error("copyfrom", lambda d: d["clips"][0].update(nativeEvents={"copyFrom": 441}), "clips[0].nativeEvents",
             "copyFrom out of range")
expect_error("squ_count", None, "clips[0].file", "clip .squ entry count", files={"clips/kill.squ": squ_bytes(3)})
expect_valid(make_pack("squ_ok", files={"clips/kill.squ": squ_bytes(2, (0,))}), "clip .squ with 2 entries")

# ---- warnings --------------------------------------------------------------------------------------

doc = copy.deepcopy(BASE)
doc["clips"][0]["nativeEvents"] = {"copyFrom": 149}
doc["clips"][1]["frames"] = 300
w = make_pack("warn", doc, motions=[motion(120), motion(300)])
rep, _, _ = tzanim.validate(w)
expect(rep.ok, f"warning pack is valid: {rep.errors}")
expect(has_warning(rep, "clips[0].nativeEvents.copyFrom", "not the original attacker clip"), f"copyFrom warning: {rep.warnings}")
expect(has_warning(rep, "variants[0]", "differ by more than 50%"), f"length warning: {rep.warnings}")
doc = copy.deepcopy(BASE)
doc["clips"][0].pop("nativeEvents")
doc["variants"][0]["context"] = "chain-2"
rep, _, _ = tzanim.validate(make_pack("chain", doc))
expect(rep.ok and has_warning(rep, "clips[0].nativeEvents", "chain window"), f"chain warning: {rep.warnings}")

# --player-m / --player-squ with a synthetic 441-motion set.
player = TMP / "PLAYER.m"
player.write_bytes(m_bytes([motion(2) for _ in range(441)]))
psqu = TMP / "PLAYER.squ"
psqu.write_bytes(squ_bytes(441, with_block={441 - 1 - 0}))  # only runtime id 440 has a block
rep, _, _ = tzanim.validate(good, str(player), str(psqu))
expect(rep.ok, f"--player-m valid: {rep.errors}")
expect(has_warning(rep, "clips[0].nativeEvents.copyFrom", "no event block"), f"zero squ entry warning: {rep.warnings}")
small = TMP / "SMALL.m"
small.write_bytes(m_bytes([motion(2) for _ in range(400)]))
rep, _, _ = tzanim.validate(good, str(small))
expect(any(p == "game.baseMotions" for p, _ in rep.errors), f"--player-m motion count: {rep.errors}")
norest = TMP / "NOREST.m"
ms = [motion(2) for _ in range(441)]
ms[441 - 1 - 409] = motion(2, empty_bones=(4,))
norest.write_bytes(m_bytes(ms))
rep, _, _ = tzanim.validate(good, str(norest))
expect(any("rest pose" in m for _, m in rep.errors), f"rest pose without keys: {rep.errors}")

# ---- zips ------------------------------------------------------------------------------------------

def zip_folder(folder, out, top=None):
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as zf:
        for p in sorted(folder.rglob("*")):
            if p.is_file():
                rel = p.relative_to(folder).as_posix()
                zf.write(p, f"{top}/{rel}" if top else rel)
    return out


expect_valid(zip_folder(good, TMP / "flat.zip"), "zip, pack at the top")
expect_valid(zip_folder(good, TMP / "nested.zip", "My Pack"), "zip, pack in a top folder")
expect_valid(zip_folder(good, TMP / "deep.zip", "a/b"), "zip, pack two folders down")
with zipfile.ZipFile(TMP / "two.zip", "w") as zf:  # shallowest manifest wins
    zf.writestr("Pack/tzanim.json", json.dumps(BASE))
    zf.writestr("Pack/clips/kill.m", m_bytes(GOOD_MOTIONS))
    zf.writestr("Pack/extra/deeper/tzanim.json", "not json")
expect_valid(TMP / "two.zip", "zip, shallowest tzanim.json wins")
bad = make_pack("zipbad", dict(BASE, frameRate=25))
for z in (zip_folder(bad, TMP / "bad_flat.zip"), zip_folder(bad, TMP / "bad_nested.zip", "Top")):
    rs, rh = run_both(z)
    rf, _ = run_both(bad)
    expect([p for p, _ in rh.errors] == [p for p, _ in rf.errors], f"zip errors equal folder errors: {rh.errors}")
with zipfile.ZipFile(TMP / "case.zip", "w") as zf:
    zf.writestr("P/tzanim.json", json.dumps(BASE))
    zf.writestr("P/Clips/Kill.m", m_bytes(GOOD_MOTIONS))
rep, _, _ = tzanim.validate(TMP / "case.zip")
expect(any("letter case" in m for _, m in rep.warnings), f"zip case warning: {rep.warnings}")
with zipfile.ZipFile(TMP / "none.zip", "w") as zf:
    zf.writestr("readme.txt", "hi")
rep, _, _ = tzanim.validate(TMP / "none.zip")
expect(any(p == "tzanim.json" for p, _ in rep.errors), "zip without a manifest is an error")

# ---- tzclip ----------------------------------------------------------------------------------------

clip = {"format": "tzclip", "formatVersion": 1, "frames": 45, "bones": 28, "x-editor": {"a": 1},
        "tracks": [{"bone": 1, "rot": [[0, 0, 0, 0, 1], [22.5, 0, 0.6, 0, 0.8], [45, 0, 0, 0, 1.005]],
                    "pos": [[0, 0, 95, 0], [45, 0, 90, 10]]},
                   {"bone": 5, "rot": [[0, 0, 0, 0, 1]]},
                   {"bone": 7, "pos": [[0, 1, 2, 3]], "rot": []}]}
cin = TMP / "test.tzclip.json"
cin.write_text(json.dumps(clip), encoding="utf-8", newline="\n")
cout = TMP / "conv" / "test.m"
rc = tzanim.main(["clip", str(cin), str(cout)])
expect(rc == 0, "tzclip conversion succeeds")
mf = tz_motion.parse(cout.read_bytes())
m0 = mf.motions[0]
expect(len(mf.motions) == 1 and mf.bones == 28, "one motion, 28 bones")
expect(m0["frames"] == 45 and m0["length"] == 45 * 160.0, "frames and length (ticks)")
expect([k[0] for k in m0["tracks"][1]["rot"]] == [0.0, 3600.0, 7200.0], "frames -> ticks (x160, fractional)")
expect(abs(m0["tracks"][1]["rot"][2][4] - 1.0) < 1e-6, "quaternion normalised")
expect(len(m0["tracks"][1]["pos"]) == 2 and m0["tracks"][1]["pos"][1][1:] == (0.0, 90.0, 10.0), "position keys")
expect(m0["tracks"][5]["pos"] == [] and len(m0["tracks"][5]["rot"]) == 1, "missing pos list -> 0 keys")
expect(m0["tracks"][7]["rot"] == [] and len(m0["tracks"][7]["pos"]) == 1, "empty rot list -> 0 keys")
expect(m0["tracks"][0] == {"rot": [], "pos": []}, "bone absent from tracks -> empty")
expect(tz_motion.write(mf) == cout.read_bytes(), "converted file round-trips byte-exact")
# A pack made from the converted clip is valid (empty tracks allowed).
doc = copy.deepcopy(BASE)
doc["clips"] = [dict(BASE["clips"][0], file="clips/test.m", frames=45)]
doc["variants"] = [{"id": "v", "context": "crouch-rear", "attacker": "atk", "victim": "original"}]
cp = make_pack("from_clip", doc, files={"clips/test.m": cout.read_bytes()})
expect_valid(cp, "pack with a converted tzclip")


def clip_fails(mut, what):
    c = copy.deepcopy(clip)
    mut(c)
    try:
        tzanim.tzclip_to_motion(c)
        expect(False, f"tzclip rejects {what}")
    except ValueError:
        expect(True, what)


clip_fails(lambda c: c.update(frames=0), "frames 0")
clip_fails(lambda c: c.update(frames=3601), "frames 3601")
clip_fails(lambda c: c.update(bones=22), "bones 22")
clip_fails(lambda c: c.update(formatVersion=2), "formatVersion 2")
clip_fails(lambda c: c.update(speed=1), "unknown key")
clip_fails(lambda c: c["tracks"].append({"bone": 1}), "duplicate bone")
clip_fails(lambda c: c["tracks"].append({"bone": 28}), "bone 28")
clip_fails(lambda c: c["tracks"][0].update(rot=[[1, 0, 0, 0, 1]]), "first key not at 0")
clip_fails(lambda c: c["tracks"][0].update(pos=[[0, 0, 0, 0], [5, 0, 0, 0], [5, 0, 0, 0]]), "keys not ascending")
clip_fails(lambda c: c["tracks"][0].update(pos=[[0, 0, 0, 0], [46, 0, 0, 0]]), "key past frames")
clip_fails(lambda c: c["tracks"][0].update(rot=[[0, 0, 0, 0, 0.9]]), "non-unit quaternion")
clip_fails(lambda c: c["tracks"][0].update(rot=[[0, 0, 0, 1]]), "short key")

# ---- init and pack ---------------------------------------------------------------------------------

init_dir = TMP / "new_pack"
expect(tzanim.main(["init", str(init_dir), "--id", "me.new-pack", "--name", "New", "--author", "Me"]) == 0, "init")
idoc = json.loads((init_dir / "tzanim.json").read_text(encoding="utf-8"))
expect(idoc["format"] == "tzanim" and idoc["id"] == "me.new-pack" and (init_dir / "README.txt").is_file(), "init files")
rep, _, _ = tzanim.validate(init_dir)
expect([p for p, _ in rep.errors] == ["clips[0].file"], f"template fails only on missing clips: {rep.errors}")
(init_dir / "clips" / "my_kill.m").write_bytes(m_bytes(GOOD_MOTIONS[:1] + [motion(120)]))
rep, _, _ = tzanim.validate(init_dir)
expect(rep.ok, f"template valid once its clip exists: {rep.errors}")
expect(tzanim.main(["init", str(init_dir), "--id", "me.new-pack", "--name", "New", "--author", "Me"]) == 1,
       "init does not overwrite")

(good / "__pycache__").mkdir(exist_ok=True)
(good / "__pycache__" / "x.pyc").write_bytes(b"x")
z1, z2 = TMP / "out1.zip", TMP / "out2.zip"
expect(tzanim.main(["pack", str(good), str(z1)]) == 0, "pack command")
expect(tzanim.main(["pack", str(good), str(z2)]) == 0, "pack command again")
expect(z1.read_bytes() == z2.read_bytes(), "pack output is deterministic")
names = zipfile.ZipFile(z1).namelist()
expect(names == ["good/clips/kill.m", "good/tzanim.json"], f"zip contents: {names}")
expect_valid(z1, "pack output re-validates")
expect(tzanim.main(["pack", str(bad), str(TMP / "bad.zip")]) == 1 and not (TMP / "bad.zip").exists(),
       "pack refuses an invalid pack")

# CLI exit codes and --json.
cli = [sys.executable, str(Path(__file__).resolve().parent / "tzanim.py")]
r = subprocess.run(cli + ["validate", str(good), "--json"], capture_output=True, text=True)
expect(r.returncode == 0 and json.loads(r.stdout)["valid"] is True, f"CLI valid exit 0: {r.returncode} {r.stderr}")
r = subprocess.run(cli + ["validate", str(bad)], capture_output=True, text=True)
expect(r.returncode == 1 and "error: frameRate" in r.stdout, f"CLI invalid exit 1: {r.returncode}")
r = subprocess.run(cli + ["validate"], capture_output=True, text=True)
expect(r.returncode == 2, "CLI usage exit 2")
r = subprocess.run(cli + ["info", str(xp)], capture_output=True, text=True)
expect(r.returncode == 0 and "blood 1" in r.stdout and "crouch-rear: 1" in r.stdout, f"info output: {r.stdout}")

# The example manifests in examples/animpacks: only the (never shipped) clip files are missing.
ex_root = Path(__file__).resolve().parent.parent / "examples" / "animpacks"
for ex in ("minimal", "full"):
    for label, rep in zip(("schema", "hand"), run_both(ex_root / ex)):
        expect(rep.errors and all("not found in the pack" in m for _, m in rep.errors),
               f"example {ex} [{label}]: only missing clip files: {rep.errors}")

# Shadow Cuts: the one shipped pack (original work, tools/blender/examples/author_shadow_cuts.py). It must
# validate, and its clips must carry no measurements of the game: positions only for the root and hips.
for label, rep in zip(("schema", "hand"), run_both(ex_root / "shadow-cuts")):
    expect(not rep.errors and not rep.warnings, f"shadow-cuts [{label}] valid: {rep.errors} {rep.warnings}")
for clip in sorted((ex_root / "shadow-cuts" / "clips").glob("*.m")):
    mf = tz_motion.parse(clip.read_bytes())
    for m in mf.motions:
        moved = [b for b, tr in enumerate(m["tracks"]) if tr["pos"]]
        expect(moved == [0, 1], f"{clip.name}: position tracks only on root and hips, got {moved}")
        weapon = [b for b in (10, 17, 26, 27) if m["tracks"][b]["rot"]]
        expect(not weapon, f"{clip.name}: weapon/spare nodes left to the disc, got {weapon}")

# Contexts table sanity: every schema context is in CONTEXTS and the other way round.
schema = json.loads(tzanim.SCHEMA_PATH.read_text(encoding="utf-8"))
expect(set(schema["definitions"]["context"]["enum"]) == set(tzanim.CONTEXTS), "CONTEXTS matches the schema enum")
expect(set(tzanim.ORIGINAL_CLIPS) <= set(tzanim.CONTEXTS), "ORIGINAL_CLIPS names are contexts")

shutil.rmtree(TMP, ignore_errors=True)
if failures:
    print(f"tzanim: {failures} of {checks} checks FAILED")
    sys.exit(1)
print(f"tzanim: all {checks} checks passed")
