"""tools/tz_motion.py on synthetic data (no game files): byte-exact round trip, runtime-id mapping,
truncation and garbage rejection."""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import tz_motion  # noqa: E402

failures = 0


def expect(ok, what):
    global failures
    if not ok:
        print("FAIL:", what)
        failures += 1


def track(seed, nrot, npos):
    rot = [(float(i * 160), 0.1 * seed, 0.2, 0.3, 0.9) for i in range(nrot)]
    pos = [(float(i * 160), float(seed), 2.0, -3.5) for i in range(npos)]
    return {"rot": rot, "pos": pos}


motions = [{"length": 160.0 * (m + 2), "frames": m + 2,
            "tracks": [track(m * 10 + b, 1 + (m + b) % 3, (m * b) % 2) for b in range(4)]} for m in range(5)]
mf = tz_motion.MotionFile(motions, 4)
data = tz_motion.write(mf)
expect(data[:4] == b"mOT\0" and struct.unpack_from(">HH", data, 4) == (5, 4), "header")
back = tz_motion.parse(data)
expect(tz_motion.write(back) == data, "byte-exact round trip")
expect(back.id_of_pos(0) == 4 and back.pos_of_id(4) == 0, "runtime id = count - 1 - position")
expect(back.by_id(0)["frames"] == 6, "by_id reads the last motion in the file")
for cut in (3, 9, len(data) - 1):
    try:
        tz_motion.parse(data[:cut])
        expect(False, f"truncated at {cut} rejected")
    except ValueError:
        pass
try:
    tz_motion.parse(data + b"\0")
    expect(False, "trailing bytes rejected")
except ValueError:
    pass
try:
    tz_motion.parse(b"XXXX" + data[4:])
    expect(False, "bad magic rejected")
except ValueError:
    pass
if failures:
    sys.exit(1)
print("tz_motion: all tests passed")
