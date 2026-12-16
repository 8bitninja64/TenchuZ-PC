#!/usr/bin/env python3
"""Tenchu Z motion files (DATA/MOTION/*.m and *.squ): parser, writer and inspection tool.

No game data lives here: run it on files from your own disc.

.m (big endian, no index, walk it):
    char[4] 'mOT\\0'; u16 motionCount; u16 boneCount
    per motion: f32 length (ticks, 160 per frame); u32 frames
        per bone: u16 rotKeys; u16 posKeys
                  rotKeys x (f32 t; f32 x, y, z, w)     quaternion
                  posKeys x (f32 t; f32 x, y, z)
The game's parser (sub_823AB8F0) fills its motion array in REVERSE file order, and every motion
number the game uses (character +0xE24/+0xE2C, kill tables) is that runtime index:
    runtime id = motionCount - 1 - file position.
This tool prints both; "id" always means the runtime id.

.squ: u32 offset table, one entry per motion (0 = none) ending in 0xFFFFFFFF, each pointing to an event block
(header of 32 bytes, then records, terminated by 0xFFFFFFFF). The table is indexed by RUNTIME id: the game's
lookup sub_82367AE8(out, set, index) reads squ[set][index] with the playing clip's index (+0xE24).
Records are not decoded yet (variable length by type).

Usage:
    tz_motion.py info  <file.m>                    summary
    tz_motion.py list  <file.m>                    every motion: id, file pos, frames, length, keys
    tz_motion.py show  <file.m> <id>               one motion's tracks (first keys)
    tz_motion.py diff  <a.m> <b.m>                 motions whose data differ
    tz_motion.py json  <file.m> <id> [out.json]    one motion as JSON (our own exchange format)
    tz_motion.py roundtrip <file.m>                parse + write, check byte-exact
    tz_motion.py squ   <file.squ> [id ...]         event table summary / blocks (runtime ids)
    tz_motion.py derive <set.m> <set.squ> <out.m> <id>[*<time scale>] ...
                                                   an extension file (anim_sets.h) from clips of your own
                                                   disc: out.m + out.squ, clip j = new runtime id count + j.
                                                   Events are copied unchanged (not rescaled). Local use only:
                                                   the result is game data and must not be shared.
"""
import hashlib
import json
import struct
import sys

MAGIC = b"mOT\0"
TICKS_PER_FRAME = 160.0


class MotionFile:
    def __init__(self, motions, bones):
        self.motions = motions  # in FILE order; each {length, frames, tracks:[{rot:[(t,x,y,z,w)], pos:[(t,x,y,z)]}]}
        self.bones = bones

    # ---- ids ----
    def id_of_pos(self, pos):
        return len(self.motions) - 1 - pos

    def pos_of_id(self, mid):
        return len(self.motions) - 1 - mid

    def by_id(self, mid):
        return self.motions[self.pos_of_id(mid)]


def parse(data):
    if data[:4] != MAGIC:
        raise ValueError("not a Tenchu Z motion file (magic %r)" % data[:4])
    count, bones = struct.unpack_from(">HH", data, 4)
    if bones == 0 or bones > 256:
        raise ValueError("implausible bone count %d" % bones)
    off = 8
    motions = []
    for m in range(count):
        if off + 8 > len(data):
            raise ValueError("truncated at motion %d" % m)
        length, frames = struct.unpack_from(">fI", data, off)
        off += 8
        tracks = []
        for b in range(bones):
            if off + 4 > len(data):
                raise ValueError("truncated at motion %d bone %d" % (m, b))
            nr, np_ = struct.unpack_from(">HH", data, off)
            off += 4
            need = nr * 20 + np_ * 16
            if off + need > len(data):
                raise ValueError("truncated keys at motion %d bone %d" % (m, b))
            rot = [struct.unpack_from(">5f", data, off + i * 20) for i in range(nr)]
            off += nr * 20
            pos = [struct.unpack_from(">4f", data, off + i * 16) for i in range(np_)]
            off += np_ * 16
            tracks.append({"rot": rot, "pos": pos})
        motions.append({"length": length, "frames": frames, "tracks": tracks})
    if off != len(data):
        raise ValueError("%d trailing bytes" % (len(data) - off))
    return MotionFile(motions, bones)


def write(mf):
    out = bytearray(MAGIC + struct.pack(">HH", len(mf.motions), mf.bones))
    for m in mf.motions:
        if len(m["tracks"]) != mf.bones:
            raise ValueError("motion has %d tracks, file has %d bones" % (len(m["tracks"]), mf.bones))
        out += struct.pack(">fI", m["length"], m["frames"])
        for t in m["tracks"]:
            out += struct.pack(">HH", len(t["rot"]), len(t["pos"]))
            for k in t["rot"]:
                out += struct.pack(">5f", *k)
            for k in t["pos"]:
                out += struct.pack(">4f", *k)
    return bytes(out)


def motion_bytes(m):
    return write(MotionFile([m], len(m["tracks"])))[8:]


def squ_block(data, off):
    """Header (32 bytes) and raw records up to the 0xFFFFFFFF terminator."""
    header = data[off:off + 32]
    p = off + 32
    end = data.find(b"\xff\xff\xff\xff", p)
    return header, data[p:end if end >= 0 else len(data)]


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    cmd = argv[1]
    if cmd in ("info", "list", "show", "json", "roundtrip"):
        data = open(argv[2], "rb").read()
        mf = parse(data)
        if cmd == "info":
            keys = sum(len(t["rot"]) + len(t["pos"]) for m in mf.motions for t in m["tracks"])
            print(f"{argv[2]}: {len(mf.motions)} motions, {mf.bones} bones, {keys} keys, "
                  f"sha256 {hashlib.sha256(data).hexdigest()[:16]}")
        elif cmd == "list":
            print("  id  pos frames  length  rotkeys poskeys")
            for pos, m in enumerate(mf.motions):
                r = sum(len(t["rot"]) for t in m["tracks"])
                p = sum(len(t["pos"]) for t in m["tracks"])
                print(f"{mf.id_of_pos(pos):4d} {pos:4d} {m['frames']:6d} {m['length']:7.0f} {r:8d} {p:7d}")
        elif cmd == "show":
            mid = int(argv[3])
            m = mf.by_id(mid)
            print(f"id {mid} (file pos {mf.pos_of_id(mid)}): {m['frames']} frames, length {m['length']} "
                  f"({m['length'] / TICKS_PER_FRAME:.2f} frames of 160 ticks)")
            for b, t in enumerate(m["tracks"]):
                r0 = t["rot"][0] if t["rot"] else None
                p0 = t["pos"][0] if t["pos"] else None
                print(f"  bone {b:2d}: {len(t['rot']):3d} rot {len(t['pos']):3d} pos  "
                      f"rot0 {tuple(round(v, 4) for v in r0) if r0 else '-'}  pos0 {tuple(round(v, 3) for v in p0) if p0 else '-'}")
        elif cmd == "json":
            mid = int(argv[3])
            m = mf.by_id(mid)
            doc = {"format": "tenchuz-motion-1", "id": mid, "length_ticks": m["length"], "frames": m["frames"],
                   "bones": [{"index": b, "rot": [list(k) for k in t["rot"]], "pos": [list(k) for k in t["pos"]]}
                             for b, t in enumerate(m["tracks"])]}
            text = json.dumps(doc, indent=1)
            if len(argv) > 4:
                open(argv[4], "w", newline="\n").write(text)
            else:
                print(text)
        elif cmd == "roundtrip":
            out = write(mf)
            ok = out == data
            print("byte-exact" if ok else "DIFFERS", len(data), len(out))
            return 0 if ok else 1
        return 0
    if cmd == "diff":
        a, b = parse(open(argv[2], "rb").read()), parse(open(argv[3], "rb").read())
        if len(a.motions) != len(b.motions) or a.bones != b.bones:
            print(f"layout differs: {len(a.motions)}x{a.bones} vs {len(b.motions)}x{b.bones}")
        same_layout = 0
        for pos in range(min(len(a.motions), len(b.motions))):
            ma, mb = a.motions[pos], b.motions[pos]
            if motion_bytes(ma) == motion_bytes(mb):
                continue
            layout = all(len(x["rot"]) == len(y["rot"]) and len(x["pos"]) == len(y["pos"])
                         for x, y in zip(ma["tracks"], mb["tracks"])) and ma["frames"] == mb["frames"]
            bones = [i for i, (x, y) in enumerate(zip(ma["tracks"], mb["tracks"])) if x != y]
            same_layout += layout
            print(f"id {a.id_of_pos(pos):4d} pos {pos:4d}: {'same key layout' if layout else 'layout differs'}, "
                  f"{len(bones)} bones changed, frames {ma['frames']}->{mb['frames']}")
        return 0
    if cmd == "derive":
        src = parse(open(argv[2], "rb").read())
        squ = open(argv[3], "rb").read()
        table = []
        for i in range(len(squ) // 4):
            (o,) = struct.unpack_from(">I", squ, i * 4)
            if o == 0xFFFFFFFF:
                break
            table.append(o)
        out_motions, blocks = [], []
        for spec in argv[5:]:
            mid, _, scale = spec.partition("*")
            mid, scale = int(mid), float(scale or 1)
            m = src.by_id(mid)
            tracks = [{"rot": [(k[0] * scale,) + tuple(k[1:]) for k in t["rot"]],
                       "pos": [(k[0] * scale,) + tuple(k[1:]) for k in t["pos"]]} for t in m["tracks"]]
            length = m["length"] * scale
            out_motions.append({"length": length, "frames": int(round(length / TICKS_PER_FRAME)), "tracks": tracks})
            o = table[mid] if mid < len(table) else 0
            if o:
                # The block runs to the next block (any entry's offset above it) or the end of the file.
                end = min([x for x in table if x > o] + [len(squ)])
                blocks.append(squ[o:end])
            else:
                blocks.append(None)
        # Extension files are in plain order: motion j = new id count + j (the merge reverses them).
        ext = MotionFile(out_motions, src.bones)
        data = write(ext)
        open(argv[4], "wb").write(data)
        n = len(blocks)
        table_bytes = (n + 1) * 4
        out = bytearray(table_bytes)
        for j, b in enumerate(blocks):
            if b:
                struct.pack_into(">I", out, j * 4, len(out))
                out += b
        struct.pack_into(">I", out, n * 4, 0xFFFFFFFF)
        squ_path = argv[4][:-2] + ".squ" if argv[4].endswith(".m") else argv[4] + ".squ"
        open(squ_path, "wb").write(bytes(out))
        print(f"{argv[4]}: {n} clips ({', '.join(argv[5:])}); events in {squ_path}")
        return 0
    if cmd == "squ":
        data = open(argv[2], "rb").read()
        table = []
        for i in range(len(data) // 4):
            (o,) = struct.unpack_from(">I", data, i * 4)
            if o == 0xFFFFFFFF:
                break  # end of the table (one entry per motion)
            if o >= len(data):
                raise SystemExit(f"entry {i}: offset {o:#x} past the end: not a .squ table")
            table.append(o)
        n = len(table)
        used = sum(1 for o in table if o)
        print(f"{argv[2]}: {n} entries, {used} with events")
        for arg in argv[3:]:
            i = int(arg)
            o = table[i]
            if not o:
                print(f"  [{i}] none")
                continue
            header, records = squ_block(data, o)
            print(f"  [{i}] @{o:#x} header {header.hex()}")
            print(f"       records {records.hex()}")
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
