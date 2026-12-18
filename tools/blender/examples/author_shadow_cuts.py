"""Shadow Cuts: an original stealth-kill pack animated in Blender (shareable; docs/ASSASSINATION_STUDIO.md).

  blender --background --factory-startup --python tools/blender/examples/author_shadow_cuts.py -- \
      <player.m> <out pack folder> [<out .blend>]

Every motion here is keyed by hand on the bind-pose control rig (tz_author.py): the root, hips, chest
and head, and hand/foot positions solved by Blender's IK. tz_blender.export_sampled() writes rotations
relative to the bind pose and the root/hip placement only, so the clips carry no data of the game; the
player's disc is read for the joint positions while animating. The guard plays the game's own reaction
clip: the beats below follow it (where his head is at each moment), measured in game space with the
character facing -Z and its left on +X.

Clip "throat_cut" (crouch-rear, 127 frames like the original attacker clip):
   0-14  two quick steps in from behind, rising out of the crouch
  12-32  left hand clamps the guard's mouth and pulls him back; the reverse-grip blade comes around his
         right side and is drawn across his throat (22-30)
  36-84  he sags: the left hand rides his shoulder down, the ninja drops to one knee, blade held low
  88-110 rises, backs off two steps, flicks the blood off the blade (104)
 110-127 settles into a standing guard close to where the kill started

Clip "ground_finish" (crouch-front, 156 frames):
   0-8   lunge with the blade raised in a hammer grip, stabbed down at the guard's collarbone (8)
  16-32  drives him to the ground and drops beside him, left hand pinning his chest
  40-76  finishing stab straight down (46), a twist, the blade pulled out
 112-156 rises, flicks the blade (136) and backs away to where the original clip ends
"""
import json
import os
import sys

import bpy
from mathutils import Vector

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))                    # tools/blender
sys.path.insert(0, os.path.dirname(os.path.dirname(HERE)))   # tools
import tz_author as ta  # noqa: E402
import tz_blender as tzb  # noqa: E402
import tzanim  # noqa: E402
from tz_author import blade_hand, foot_flat, ori, palm_hand  # noqa: E402

PACK_ID = "tenchuz-pc.shadow-cuts"
V = Vector


def throat_cut(rig):
    """Crouch-rear: mouth clamp and throat cut from behind, the guard lowered to his knees."""
    frames = 127
    hip = rig.bind[1]   # hip joint over the root in the bind pose
    roots = {0: (-14, 60), 8: (4, 40), 14: (18, 28), 30: (20, 26), 44: (22, 24), 80: (22, 24),
             90: (14, 32), 100: (-4, 46), 116: (-11, 52), 127: (-11, 52)}
    hips = {0: (82, ori(-10, 18)), 8: (92, ori(-5, 12)), 14: (102, ori(-15, 4)), 30: (101, ori(-20, 6)),
            40: (92, ori(-10, 15)), 52: (72, ori(0, 10)), 80: (72, ori(0, 15)), 90: (90, ori(0, 8)),
            100: (100, ori(10, 4)), 108: (96, ori(20, 8)), 116: (100, ori(0, 2)), 127: (99, ori(0, 0))}
    chest = {0: ori(-5, 25), 8: ori(0, 20), 14: ori(-20, 10), 22: ori(-35, 12), 30: ori(-30, 14),
             36: ori(10, 18), 44: ori(0, 30), 80: ori(0, 32), 90: ori(0, 15), 100: ori(20, 5),
             104: ori(35, 15), 110: ori(20, 8), 127: ori(0, 0)}
    head = {0: ori(0, -10), 8: ori(0, 0), 14: ori(5, 5), 30: ori(0, 15), 44: ori(0, 35), 80: ori(0, 35),
            90: ori(0, 20), 100: ori(-10, 10), 116: ori(-20, 5), 127: ori(0, 0)}

    def root_at(f):
        keys = sorted(roots)
        for a, b in zip(keys, keys[1:]):
            if a <= f <= b:
                u = (f - a) / (b - a)
                return V((roots[a][0] + (roots[b][0] - roots[a][0]) * u, 0, roots[a][1] + (roots[b][1] - roots[a][1]) * u))
        return V((roots[keys[-1]][0], 0, roots[keys[-1]][1]))

    for f, (x, z) in roots.items():
        rig.key(f, root=(V((x, 0, z)), ori()))
    for f, (y, o) in hips.items():
        r = root_at(f)
        rig.key(f, hips=(V((r.x + hip.x, y, r.z + hip.z)), o))
    for f, o in chest.items():
        rig.key(f, chest=o)
    for f, o in head.items():
        rig.key(f, head=o)

    # Left hand: low guard, then the guard's mouth (following his head), then his left shoulder.
    down, fwd = V((0, -1, 0)), V((0, -0.3, -1))
    mouth = palm_hand((-1, -0.1, -0.3), (0, 0, 1))          # fingers across his face, palm on his mouth
    shoulder = palm_hand((0, -0.5, -1), (0, -1, 0))          # palm down on his shoulder
    lhand = {0: (root_at(0) + V((16, 92, -24)), palm_hand(fwd, down)),
             8: (root_at(8) + V((18, 118, -18)), palm_hand((0, 0.2, -1), (0, -0.3, 0.2))),
             12: (V((10, 138, -20)), mouth), 16: (V((31, 128, -15)), mouth), 24: (V((31, 124, -7)), mouth),
             32: (V((34, 122, -7)), mouth), 40: (V((50, 95, 4)), shoulder), 48: (V((52, 100, 12)), shoulder),
             56: (V((50, 93, -8)), shoulder), 64: (V((50, 100, -12)), shoulder), 72: (V((44, 106, -20)), shoulder),
             80: (V((41, 104, -32)), shoulder), 84: (V((40, 92, -36)), shoulder),
             92: (root_at(92) + V((18, 100, -8)), palm_hand(fwd, down)),
             110: (root_at(110) + V((18, 94, 0)), palm_hand((0, -1, -0.2), (-1, 0, 0))),
             127: (root_at(127) + V((22, 84, -2)), palm_hand((0, -1, 0), (-1, 0, 0)))}
    for f, v in lhand.items():
        rig.key(f, hand_L=v)

    # Right hand (reverse grip: the blade leaves the little-finger side of the fist).
    along_arm = blade_hand((0, 0.4, 0.9), (0, -1, -0.3))     # blade laid back along the forearm
    rhand = {0: (root_at(0) + V((-24, 86, -4)), along_arm),
             8: (root_at(8) + V((-26, 96, 4)), along_arm),
             14: (V((0, 112, 14)), blade_hand((0, 0.3, 0.95), (-0.2, -1, 0))),
             20: (V((8, 120, -20)), blade_hand((0.85, 0, 0.5), (0, -1, 0))),       # blade across his throat
             24: (V((4, 120, -6)), blade_hand((0.9, 0, -0.4), (0, -1, 0))),        # drawn back through it
             28: (V((-6, 118, 10)), blade_hand((0.7, -0.2, -0.7), (0, -1, 0))),
             34: (V((-26, 110, 30)), blade_hand((0.1, -0.5, -0.85), (-0.3, -1, 0))),
             44: (V((-8, 92, 40)), blade_hand((0, -0.6, 0.8), (0, -1, -0.3))),     # held low behind
             80: (V((-6, 88, 42)), blade_hand((0, -0.6, 0.8), (0, -1, -0.3))),
             92: (V((-10, 110, 40)), blade_hand((0, 0.2, 0.98), (0, -1, -0.2))),
             100: (V((-22, 132, 46)), blade_hand((0.2, 0.6, 0.77), (0, 0, -1))),   # raised to the side
             104: (V((-48, 96, 52)), blade_hand((-0.5, -0.85, 0.1), (-0.7, -0.3, -0.6))),  # flick
             110: (V((-46, 92, 54)), blade_hand((-0.4, -0.9, 0.1), (-0.7, -0.4, -0.6))),
             120: (root_at(120) + V((-22, 88, 0)), along_arm),
             127: (root_at(127) + V((-22, 86, 2)), along_arm)}
    for f, v in rhand.items():
        rig.key(f, hand_R=v)

    elbows_l = {0: (50, 80, 40), 12: (50, 110, 30), 36: (60, 100, 0), 84: (60, 100, 0), 92: (50, 80, 40),
                127: (50, 80, 40)}
    elbows_r = {0: (-50, 80, 40), 14: (-60, 120, 20), 20: (-50, 150, -20), 28: (-60, 130, 10),
                40: (-40, 90, 70), 92: (-40, 110, 70), 100: (-40, 160, 40), 104: (-70, 110, 40),
                120: (-50, 80, 40), 127: (-50, 80, 40)}
    for f, v in elbows_l.items():
        rig.key(f, elbow_L=root_at(f) + V(v))
    for f, v in elbows_r.items():
        rig.key(f, elbow_R=root_at(f) + V(v))

    # Feet: heel positions on the ground (y 0), lifted mid-step.
    flat = foot_flat()
    feet_l = {0: (V((-2, 0, 48)), flat), 2: (V((-2, 0, 48)), flat), 5: (V((10, 12, 32)), flat),
              8: (V((28, 0, 10)), flat), 88: (V((28, 0, 10)), flat), 93: (V((18, 10, 26)), flat),
              98: (V((8, 0, 40)), flat), 112: (V((8, 0, 40)), flat), 115: (V((5, 6, 44)), flat),
              118: (V((2, 0, 48)), flat), 127: (V((2, 0, 48)), flat)}
    feet_r = {0: (V((-26, 0, 70)), flat), 8: (V((-26, 0, 70)), flat), 11: (V((-10, 12, 58)), flat),
              14: (V((6, 0, 44)), flat), 44: (V((6, 0, 44)), flat), 52: (V((8, 8, 58)), foot_flat(0, 60)),
              80: (V((8, 8, 58)), foot_flat(0, 60)), 88: (V((6, 0, 46)), flat), 100: (V((6, 0, 46)), flat),
              103: (V((-8, 10, 54)), flat), 106: (V((-20, 0, 62)), flat), 127: (V((-20, 0, 62)), flat)}
    for f, v in feet_l.items():
        rig.key(f, foot_L=v)
    for f, v in feet_r.items():
        rig.key(f, foot_R=v)
    knees = {0: (-60, 0), 44: (-60, 0), 52: (-40, -70), 80: (-40, -70), 88: (-60, 0), 127: (-60, 0)}
    for f, (zf, yd) in knees.items():
        r = root_at(f)
        rig.key(f, knee_L=r + V((15, 50, -60)), knee_R=r + V((-15, 50 + yd, zf)))
    return frames


def path(keys):
    """Linear interpolation over {frame: value} (values: tuples or Vectors)."""
    order = sorted(keys)

    def at(f):
        for a, b in zip(order, order[1:]):
            if a <= f <= b:
                u = (f - a) / (b - a)
                return tuple(x + (y - x) * u for x, y in zip(keys[a], keys[b]))
        return tuple(keys[order[-1]] if f > order[-1] else keys[order[0]])
    return at


def turned(yaw, v):
    """Offset v turned with the body (yaw > 0 right)."""
    return ori(yaw) @ V(v)


def ground_finish(rig):
    """Crouch-front: a hammer-grip stab at the collarbone drives the guard down; finished kneeling."""
    frames = 156
    hip = rig.bind[1]
    roots = {0: (-5, 70, 0), 4: (-8, 60, 0), 8: (-12, 50, -10), 16: (-8, 46, 0), 24: (4, 40, 20),
             32: (30, 22, 40), 112: (30, 22, 40), 120: (24, 40, 20), 128: (12, 60, 10), 144: (4, 84, 5),
             156: (0, 100, 0)}
    root_at = path(roots)
    for f, (x, z, yaw) in roots.items():
        rig.key(f, root=(V((x, 0, z)), ori(yaw)))
    hips = {0: (80, 0, 25), 4: (84, -10, 20), 8: (78, -20, 30), 16: (70, -10, 35), 24: (60, 20, 30),
            32: (54, 40, 25), 40: (56, 40, 20), 46: (50, 40, 30), 76: (52, 40, 25), 112: (52, 40, 20),
            120: (80, 20, 15), 128: (98, 10, 4), 134: (94, 15, 8), 144: (99, 5, 0), 156: (99, 0, 0)}
    for f, (y, yaw, pitch) in hips.items():
        x, z, _ = root_at(f)
        rig.key(f, hips=(V((x, 0, z)) + turned(yaw, (hip.x, 0, hip.z)) + V((0, y, 0)), ori(yaw, pitch)))
    chest = {0: (-5, 30), 4: (-20, 15), 8: (-30, 40), 16: (-10, 45), 24: (20, 45), 32: (40, 40),
             40: (45, 20), 46: (40, 55), 70: (40, 55), 76: (40, 35), 112: (40, 30), 120: (20, 20),
             128: (10, 5), 132: (25, 15), 138: (30, 15), 144: (5, 0), 156: (0, 0)}
    for f, (yaw, pitch) in chest.items():
        rig.key(f, chest=ori(yaw, pitch))
    head = {0: (0, -5), 8: (-10, 20), 24: (20, 40), 32: (40, 45), 46: (40, 50), 76: (40, 40), 112: (40, 35),
            128: (20, 20), 144: (5, 5), 156: (0, 0)}
    for f, (yaw, pitch) in head.items():
        rig.key(f, head=ori(yaw, pitch))

    down = V((0, -1, 0))
    lhand = {0: (turned(0, (16, 88, -20)), palm_hand((0, -0.3, -1), down)),
             4: (V((12, 112, 28)), palm_hand((-0.3, 0, -1), (0, -0.5, -0.5))),
             8: (V((-18, 100, 16)), palm_hand((-0.5, -0.3, -1), (0, -0.4, -0.6))),     # his shoulder
             16: (V((-4, 88, 24)), palm_hand((-0.5, -0.3, -1), (0, -0.5, -0.5))),
             24: (V((-4, 56, 14)), palm_hand((-0.5, -0.5, -1), (0, -1, 0))),
             32: (V((-4, 32, -10)), palm_hand((-1, 0, -0.5), down)),                    # pinning him
             112: (V((-2, 32, -8)), palm_hand((-1, 0, -0.5), down)),
             120: (None, palm_hand((0, -1, -0.3), (-1, 0, 0))),
             156: (None, palm_hand((0, -1, 0), (-1, 0, 0)))}
    for f, (pos, rot) in lhand.items():
        if pos is None:
            x, z, yaw = root_at(f)
            pos = V((x, 0, z)) + turned(yaw, (22, 84 if f > 130 else 78, -4))
        rig.key(f, hand_L=(pos, rot))
    along_arm = blade_hand((0, 0.4, 0.9), (0, -1, -0.3))
    rhand = {0: (None, along_arm),
             4: (V((-14, 140, 50)), blade_hand((0, -0.8, -0.6), (0, 0.3, -1))),          # raised, blade down
             8: (V((-28, 96, 24)), blade_hand((0, -0.7, -0.7), (0, -0.3, -1))),          # hammer stab
             16: (V((-10, 80, 26)), blade_hand((0.1, -0.7, -0.7), (0, -0.3, -1))),
             24: (V((-6, 92, 40)), blade_hand((0, -1, 0.1), (0, 0, -1))),                # pulled out
             32: (V((14, 100, 30)), blade_hand((0, -1, 0.1), (0, 0, -1))),
             40: (V((24, 108, 14)), blade_hand((0, -1, 0.1), (-0.5, 0, -1))),            # raised over him
             46: (V((8, 48, -12)), blade_hand((0, -1, -0.1), (-0.5, 0, -1))),            # finishing stab
             58: (V((8, 46, -12)), blade_hand((0.25, -1, 0), (-0.5, 0, -1))),
             70: (V((8, 46, -12)), blade_hand((0.25, -1, 0), (-0.5, 0, -1))),
             76: (V((16, 88, 6)), blade_hand((0, -0.9, 0.4), (-0.5, 0, -1))),
             112: (None, blade_hand((0, -0.6, 0.8), (0, -1, -0.3))),
             128: (None, along_arm),
             132: (V((-16, 122, 66)), blade_hand((0.2, 0.6, 0.77), (0, 0, -1))),         # raised to the side
             136: (V((-40, 94, 70)), blade_hand((-0.5, -0.85, 0.1), (-0.7, -0.3, -0.6))),  # flick
             142: (V((-38, 92, 74)), blade_hand((-0.4, -0.9, 0.1), (-0.7, -0.4, -0.6))),
             156: (None, along_arm)}
    for f, (pos, rot) in rhand.items():
        if pos is None:
            x, z, yaw = root_at(f)
            low = 60 if 80 <= f <= 112 else 86
            pos = V((x, 0, z)) + turned(yaw, (-26, low, -2 if f < 100 else 6))
        rig.key(f, hand_R=(pos, rot))
    elbows_l = {0: (50, 80, 40), 32: (40, 80, -20), 112: (40, 80, -20), 120: (50, 80, 40), 156: (50, 80, 40)}
    elbows_r = {0: (-50, 80, 40), 4: (-50, 170, 40), 8: (-60, 130, 20), 24: (-50, 120, 40),
                40: (-40, 150, 40), 46: (-50, 100, 40), 76: (-50, 110, 40), 112: (-50, 70, 40),
                128: (-50, 80, 40), 132: (-40, 160, 40), 136: (-70, 110, 40), 156: (-50, 80, 40)}
    for f, v in elbows_l.items():
        x, z, yaw = root_at(f)
        rig.key(f, elbow_L=V((x, 0, z)) + turned(yaw, v))
    for f, v in elbows_r.items():
        x, z, yaw = root_at(f)
        rig.key(f, elbow_R=V((x, 0, z)) + turned(yaw, v))

    def foot(x, y, z, yaw=0, pitch=0):
        return V((x, y, z)), foot_flat(yaw, pitch)
    feet_l = {0: foot(8, 0, 60), 2: foot(8, 0, 60), 4: foot(4, 10, 48), 6: foot(2, 0, 40), 26: foot(2, 0, 40),
              29: foot(24, 10, 22, 30), 32: foot(44, 0, 4, 40), 118: foot(44, 0, 4, 40), 121: foot(30, 10, 32, 20),
              124: foot(16, 0, 58, 10), 136: foot(16, 0, 58, 10), 139: foot(13, 8, 74), 142: foot(10, 0, 88),
              156: foot(10, 0, 88)}
    feet_r = {0: foot(-18, 0, 80), 10: foot(-18, 0, 80), 12: foot(-12, 10, 70), 14: foot(-6, 0, 60),
              30: foot(-6, 0, 60), 33: foot(10, 10, 50, 20), 36: foot(24, 8, 40, 40, 60),
              112: foot(24, 8, 40, 40, 60), 118: foot(20, 0, 44, 30), 130: foot(20, 0, 44, 30),
              133: foot(6, 10, 66, 10), 136: foot(-8, 0, 90, 5), 146: foot(-8, 0, 90, 5),
              149: foot(-9, 8, 100), 152: foot(-10, 0, 108), 156: foot(-10, 0, 108)}
    for f, v in feet_l.items():
        rig.key(f, foot_L=v)
    for f, v in feet_r.items():
        rig.key(f, foot_R=v)
    knees = {0: 0, 32: -70, 36: -70, 112: -70, 118: 0, 156: 0}
    for f, drop in knees.items():
        x, z, yaw = root_at(f)
        r = V((x, 0, z))
        rig.key(f, knee_L=r + turned(yaw, (15, 50, -60)), knee_R=r + turned(yaw, (-15, 50 + drop, -40 if drop else -60)))
    return frames


CLIPS = [
    # id, author function, context, original attacker clip (game events copied from it), label
    ("throat_cut", throat_cut, "crouch-rear", 145, "Throat cut from behind"),
    ("ground_finish", ground_finish, "crouch-front", 149, "Collarbone stab, finished on the ground"),
]


def main(argv):
    player_m, out = argv[0], argv[1]
    blend = argv[2] if len(argv) > 2 else None
    player = tzb.load_set(player_m)
    os.makedirs(os.path.join(out, "clips"), exist_ok=True)
    clips, variants = [], []
    for clip_id, author, context, original, label in CLIPS:
        rig = ta.Rig(player)
        action_name = clip_id
        frames = author(rig)
        bpy.context.scene.frame_start, bpy.context.scene.frame_end = 0, frames
        json_path = os.path.join(out, clip_id + ".tzclip.json")
        tzb.export_sampled(rig.obj, json_path, frames)
        rc = tzanim.main(["clip", json_path, os.path.join(out, "clips", clip_id + ".m")])
        os.remove(json_path)
        if rc:
            return rc
        clips.append({"id": clip_id, "file": f"clips/{clip_id}.m", "motion": 0, "frames": frames,
                      "role": "attacker", "rootMotion": "translates", "nativeEvents": {"copyFrom": original}})
        variants.append({"id": clip_id, "context": context, "attacker": clip_id, "victim": "original",
                         "label": label})
        if blend:
            tzb.display_transform(rig.obj)
            bpy.ops.wm.save_as_mainfile(filepath=os.path.abspath(blend.replace(".blend", f"_{action_name}.blend")))
    manifest = {
        "$schema": "https://raw.githubusercontent.com/8bitninja64/TenchuZ-PC/main/docs/schemas/tzanim-1.schema.json",
        "format": "tzanim", "formatVersion": 1,
        "id": PACK_ID, "name": "Shadow Cuts",
        "version": "1.0.0",
        "authors": [{"name": "Tenchu Z Recomp contributors", "role": "animation"}],
        "license": "CC-BY-4.0",
        "description": "Original stealth kills animated in Blender for the Tenchu Z recomp. Contains no game data.",
        "homepage": "https://github.com/8bitninja64/TenchuZ-PC",
        "game": {"titleId": "465307D7", "motionSet": "player", "baseMotions": 441},
        "skeleton": {"id": "tenchuz.human28", "bones": 28}, "frameRate": 30,
        "createdWith": {"tool": "Blender " + bpy.app.version_string + " + tools/blender/examples/author_shadow_cuts.py"},
        "clips": clips, "variants": variants,
    }
    with open(os.path.join(out, "tzanim.json"), "w", newline="\n") as f:
        json.dump(manifest, f, indent=2)
        f.write("\n")
    return tzanim.main(["validate", out, "--player-m", player_m])


if __name__ == "__main__":
    code = main(sys.argv[sys.argv.index("--") + 1:])
    if bpy.app.background:
        sys.exit(code or 0)
