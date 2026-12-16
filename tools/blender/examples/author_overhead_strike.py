"""Example: author an original attacker clip in Blender and build a pack from it (ASSASSINATION_STUDIO.md).

  blender --background --factory-startup --python tools/blender/examples/author_overhead_strike.py -- \
      <player.m> <out pack folder>

Keys a two-handed overhead strike (127 frames, the length of the crouch-rear attacker clip) on the
tenchuz.human28 rig, exports it with tz_blender.export_action, converts it with tzanim.py and writes a
pack whose variant plays it in the crouch-rear kill against the game's own victim clip.

The motion is authored here (rotations about the character's own axes, relative to the rest pose), but
the exported keys are composed with the rest pose read from YOUR disc's player.m: keep the built pack
for local testing. This script is the shareable part.
"""
import json
import math
import os
import sys

import bpy
from mathutils import Quaternion, Vector

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))       # tools/blender
sys.path.insert(0, os.path.dirname(os.path.dirname(HERE)))  # tools
import tz_blender  # noqa: E402
import tzanim  # noqa: E402

FRAMES = 127
# Game space: +Y up, the _L bones on +X, the idle's hands towards +Z (measured from the idle pose).
X = Vector((1, 0, 0))
Y = Vector((0, 1, 0))
Z = Vector((0, 0, 1))


def rotation_about(obj, bone, axis, degrees):
    """Pose rotation turning `bone` by `degrees` about an armature-space (game) axis, at rest."""
    rest = obj.data.bones[bone].matrix_local.to_quaternion()
    return rest.inverted() @ Quaternion(axis, math.radians(degrees)) @ rest


def key(obj, frame, poses, hips_drop=0.0):
    for pb in obj.pose.bones:
        pb.rotation_quaternion = Quaternion()
        pb.location = Vector()
    for bone, turns in poses.items():
        q = Quaternion()
        for axis, degrees in turns:
            q = rotation_about(obj, bone, axis, degrees) @ q
        obj.pose.bones[bone].rotation_quaternion = q
    hips = obj.data.bones["MD_KOSHI"].matrix_local.to_quaternion()
    obj.pose.bones["MD_KOSHI"].location = hips.inverted() @ Vector((0, -hips_drop, 0))
    for bone in ("MD_KOSHI", "MD_MUNE", "MD_KUBI", "MD_UDE_U_L", "MD_UDE_U_R", "MD_UDE_D_L", "MD_UDE_D_R",
                 "MD_ASHI_U_L", "MD_ASHI_U_R", "MD_ASHI_D_L", "MD_ASHI_D_R"):
        pb = obj.pose.bones[bone]
        pb.keyframe_insert("rotation_quaternion", frame=frame)
    obj.pose.bones["MD_KOSHI"].keyframe_insert("location", frame=frame)


REST = {}
WIND_UP = {  # both arms up and back over the head, chest leaning back, knees bent
    "MD_MUNE": [(X, -12)], "MD_KUBI": [(X, -10)],
    "MD_UDE_U_L": [(X, -150), (Z, -15)], "MD_UDE_U_R": [(X, -150), (Z, 15)],
    "MD_UDE_D_L": [(X, -30)], "MD_UDE_D_R": [(X, -30)],
    "MD_ASHI_U_L": [(X, -20)], "MD_ASHI_U_R": [(X, -20)], "MD_ASHI_D_L": [(X, 35)], "MD_ASHI_D_R": [(X, 35)],
}
STRIKE = {  # arms swung down in front, chest folded forward, deep knees
    "MD_KOSHI": [(X, 10)], "MD_MUNE": [(X, 28)], "MD_KUBI": [(X, 10)],
    "MD_UDE_U_L": [(X, -55), (Z, -8)], "MD_UDE_U_R": [(X, -55), (Z, 8)],
    "MD_UDE_D_L": [(X, -10)], "MD_UDE_D_R": [(X, -10)],
    "MD_ASHI_U_L": [(X, -45)], "MD_ASHI_U_R": [(X, -45)], "MD_ASHI_D_L": [(X, 70)], "MD_ASHI_D_R": [(X, 70)],
}
FOLLOW = {  # the blade drawn through: twist to the right
    "MD_KOSHI": [(X, 12), (Y, -15)], "MD_MUNE": [(X, 32), (Y, -20)], "MD_KUBI": [(X, 12)],
    "MD_UDE_U_L": [(X, -35), (Z, -20)], "MD_UDE_U_R": [(X, -30), (Z, 25)],
    "MD_UDE_D_L": [(X, -15)], "MD_UDE_D_R": [(X, -5)],
    "MD_ASHI_U_L": [(X, -45)], "MD_ASHI_U_R": [(X, -45)], "MD_ASHI_D_L": [(X, 70)], "MD_ASHI_D_R": [(X, 70)],
}


def main(argv):
    player_m, out = argv[0], argv[1]
    obj = tz_blender.build_rig(tz_blender.load_set(player_m))
    action = bpy.data.actions.new("overhead_strike")
    obj.animation_data_create()
    obj.animation_data.action = action
    action["tz_frames"] = FRAMES
    key(obj, 0, REST)
    key(obj, 30, WIND_UP, hips_drop=8)
    key(obj, 44, WIND_UP, hips_drop=10)   # hold at the top
    key(obj, 52, STRIKE, hips_drop=22)    # fast cut down
    key(obj, 70, FOLLOW, hips_drop=24)
    key(obj, 95, FOLLOW, hips_drop=24)    # hold while the victim falls
    key(obj, FRAMES, REST)
    os.makedirs(os.path.join(out, "clips"), exist_ok=True)
    clip_json = os.path.join(out, "overhead_strike.tzclip.json")
    tz_blender.export_action(obj, clip_json)
    if tzanim.main(["clip", clip_json, os.path.join(out, "clips", "overhead_strike.m")]):
        return 1
    os.remove(clip_json)
    manifest = {
        "$schema": "../../docs/schemas/tzanim-1.schema.json",
        "format": "tzanim", "formatVersion": 1,
        "id": "local.blender-overhead-strike", "name": "Overhead strike (Blender example)",
        "version": "1.0.0", "authors": [{"name": "author_overhead_strike.py", "role": "animation"}],
        "license": "local test only",
        "description": "A crouch-rear kill animated in Blender. Built from your own disc's rest pose: do not share.",
        "game": {"titleId": "465307D7", "motionSet": "player", "baseMotions": 441},
        "skeleton": {"id": "tenchuz.human28", "bones": 28}, "frameRate": 30,
        "createdWith": {"tool": "Blender " + bpy.app.version_string + " + tz_blender.py"},
        "clips": [{"id": "strike", "file": "clips/overhead_strike.m", "motion": 0, "frames": FRAMES,
                   "role": "attacker", "rootMotion": "none", "nativeEvents": {"copyFrom": 145},
                   "events": [{"frame": 52, "type": "blood", "target": "victim", "bone": 4, "amount": 0.8,
                               "style": "spray"},
                              {"frame": 52, "type": "camera", "shot": "close", "duration": 30}]}],
        "variants": [{"id": "overhead", "context": "crouch-rear", "attacker": "strike", "victim": "original",
                      "label": "Overhead strike (Blender)"}],
    }
    with open(os.path.join(out, "tzanim.json"), "w", newline="\n") as f:
        json.dump(manifest, f, indent=2)
    return tzanim.main(["validate", out, "--player-m", player_m])


if __name__ == "__main__":
    code = main(sys.argv[sys.argv.index("--") + 1:])
    if bpy.app.background:
        sys.exit(code or 0)
