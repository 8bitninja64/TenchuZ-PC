"""Tenchu Z <-> Blender bridge for stealth-kill clips (docs/ASSASSINATION_STUDIO.md, section 6).

Runs inside Blender (tested with 5.3.1), headless or from the Text editor:

  blender --background --factory-startup --python tools/blender/tz_blender.py -- <command> ...

Commands:
  rig <player.m> <out.blend>                      armature only (rest pose = standing idle, id 409)
  import <player.m> <runtime id> <out.blend>      armature + one clip of the set as an action
  import-m <player.m> <clip.m> <motion> <out.blend>   armature + motion <motion> (file order) of another .m
  export <in.blend> <out.tzclip.json>             the armature's action as tzclip.json (tzanim.py clip)
  roundtrip <player.m> <runtime id> <work dir>    import, export, convert, compare key by key

Everything is read from the player's own disc at run time; nothing of the game is stored here.

Skeleton tenchuz.human28 (verified 2026-12-16 against FC_M_00_00_00.X): motion bone i is the i-th MD_*
frame of the player's .X in file order. Bind frames carry translations only; a motion key gives each
bone's full local transform: translation p and rotation q (x, y, z, w) in Direct3D's row-vector order,
so in column-vector terms (Blender) the local rotation is conj(q). Forward kinematics with that rule puts
the idle's feet on the ground and its hands at its sides.

Blender scene layout: bone data stays in game space and units (Y up); only the armature OBJECT carries a
display transform (game Y -> Blender Z, a reflection that also turns Direct3D's left-handed space into
Blender's right-handed one). Bone rest matrices = the idle pose's first frame. Frame f of the action =
game time f * 160 ticks; the scene runs at 30 fps.
"""
import json
import math
import os
import sys

import bpy
from mathutils import Matrix, Quaternion, Vector

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import tz_motion  # noqa: E402  (tools/tz_motion.py)

BONES = [
    "MD_ROOT", "MD_KOSHI", "MD_HARA", "MD_MUNE", "MD_KUBI", "MD_ATAMA",
    "MD_KATA_L", "MD_UDE_U_L", "MD_UDE_D_L", "MD_TE_L", "MD_N_BUKI_L", "MD_SODE_D_L", "MD_SODE_U_L",
    "MD_KATA_R", "MD_UDE_U_R", "MD_UDE_D_R", "MD_TE_R", "MD_N_BUKI_R", "MD_SODE_D_R", "MD_SODE_U_R",
    "MD_ASHI_U_L", "MD_ASHI_D_L", "MD_KAKATO_L", "MD_ASHI_U_R", "MD_ASHI_D_R", "MD_KAKATO_R",
    "MD_N_SUB_1", "MD_N_SUB_2",
]
PARENTS = [-1, 0, 1, 2, 3, 4, 3, 6, 7, 8, 9, 8, 7, 3, 13, 14, 15, 16, 15, 14, 1, 20, 21, 1, 23, 24, 0, 0]
REST_ID = 409
TICKS = 160.0
# Game space (x, y up, z) -> Blender (x, z, y). Determinant -1: also fixes handedness. Display only.
DISPLAY = Matrix(((1, 0, 0, 0), (0, 0, 1, 0), (0, 1, 0, 0), (0, 0, 0, 1)))


def game_quat(key):
    """Blender (column-vector) rotation of a game rotation key (t, x, y, z, w)."""
    _, x, y, z, w = key
    return Quaternion((w, -x, -y, -z)).normalized()


def key_of(q):
    """Game rotation (x, y, z, w) of a Blender rotation."""
    q = q.normalized()
    return [-q.x, -q.y, -q.z, q.w]


def local_matrix(rot_key, pos_key):
    m = game_quat(rot_key).to_matrix().to_4x4()
    m.translation = Vector(pos_key[1:4])
    return m


def load_set(path):
    with open(path, "rb") as f:
        mf = tz_motion.parse(f.read())
    if mf.bones != 28:
        raise SystemExit(f"{path}: {mf.bones} bones; tenchuz.human28 needs 28")
    return mf


def clear_scene():
    for obj in list(bpy.data.objects):
        bpy.data.objects.remove(obj, do_unlink=True)
    for arm in list(bpy.data.armatures):
        bpy.data.armatures.remove(arm)
    for action in list(bpy.data.actions):
        bpy.data.actions.remove(action)


def build_rig(player):
    """Armature whose rest pose is the first frame of the standing idle."""
    rest = player.by_id(REST_ID)
    world = []
    for b in range(28):
        tr = rest["tracks"][b]
        if not tr["rot"] or not tr["pos"]:
            raise SystemExit("the rest pose (motion 409) has an empty track: is this the game's player.m?")
        local = local_matrix(tr["rot"][0], tr["pos"][0])
        world.append(local if PARENTS[b] < 0 else world[PARENTS[b]] @ local)
    clear_scene()
    scene = bpy.context.scene
    scene.render.fps = 30
    arm = bpy.data.armatures.new("tenchuz.human28")
    obj = bpy.data.objects.new("TenchuZ", arm)
    scene.collection.objects.link(obj)
    obj.matrix_world = DISPLAY
    bpy.context.view_layer.objects.active = obj
    bpy.ops.object.mode_set(mode="EDIT")
    edit = []
    for b, name in enumerate(BONES):
        eb = arm.edit_bones.new(name)
        eb.head = (0, 0, 0)
        eb.tail = (0, 4, 0)
        eb.matrix = world[b]
        if PARENTS[b] >= 0:
            eb.parent = edit[PARENTS[b]]
        eb.use_connect = False
        eb.use_deform = False
        edit.append(eb)
    bpy.ops.object.mode_set(mode="OBJECT")
    obj["tz_skeleton"] = "tenchuz.human28"
    for pb in obj.pose.bones:
        pb.rotation_mode = "QUATERNION"
    return obj


def rest_local(obj, b):
    """The bone's rest transform relative to its parent, as Blender stored it."""
    bone = obj.data.bones[BONES[b]]
    if bone.parent is None:
        return bone.matrix_local.copy()
    return bone.parent.matrix_local.inverted() @ bone.matrix_local


def apply_motion(obj, motion, name):
    """One motion as an action: rotation keys and location keys at their own times (LINEAR)."""
    action = bpy.data.actions.new(name)
    obj.animation_data_create()
    obj.animation_data.action = action
    frames = int(motion["frames"])
    action["tz_frames"] = frames
    for b in range(28):
        pb = obj.pose.bones[BONES[b]]
        r0 = rest_local(obj, b)
        r0_rot = r0.to_quaternion()
        r0_inv_rot = r0_rot.inverted()
        p0 = r0.translation
        prev = None
        for key in motion["tracks"][b]["rot"]:
            q = r0_inv_rot @ game_quat(key)
            if prev is not None and prev.dot(q) < 0:  # keep signs continuous for Blender's interpolation
                q.negate()
            prev = q
            pb.rotation_quaternion = q
            pb.keyframe_insert("rotation_quaternion", frame=key[0] / TICKS)
        for key in motion["tracks"][b]["pos"]:
            pb.location = r0_inv_rot @ (Vector(key[1:4]) - p0)
            pb.keyframe_insert("location", frame=key[0] / TICKS)
    for fc in _fcurves(action):
        for kp in fc.keyframe_points:
            kp.interpolation = "LINEAR"
    bpy.context.scene.frame_start = 0
    bpy.context.scene.frame_end = frames
    return action


def _fcurves(action):
    """F-curves of an action (Blender 4.4+ layered actions keep them in channel bags)."""
    if hasattr(action, "fcurves") and len(getattr(action, "fcurves", [])):
        return list(action.fcurves)
    out = []
    for layer in getattr(action, "layers", []):
        for strip in layer.strips:
            for bag in getattr(strip, "channelbags", []):
                out.extend(bag.fcurves)
    return out


def export_action(obj, path):
    action = obj.animation_data.action if obj.animation_data else None
    if action is None:
        raise SystemExit("the armature has no action to export")
    curves = {}
    for fc in _fcurves(action):
        if not fc.data_path.startswith('pose.bones["'):
            continue
        bone = fc.data_path.split('"')[1]
        prop = fc.data_path.rsplit(".", 1)[1]
        curves.setdefault((bone, prop), {})[fc.array_index] = fc
    frames = int(action.get("tz_frames", 0)) or int(round(bpy.context.scene.frame_end))
    tracks = []
    for b, name in enumerate(BONES):
        r0 = rest_local(obj, b)
        r0_rot = r0.to_quaternion()
        p0 = r0.translation
        track = {"bone": b}
        rot = curves.get((name, "rotation_quaternion"))
        if rot:
            times = sorted({kp.co[0] for fc in rot.values() for kp in fc.keyframe_points})
            keys = []
            for t in times:
                q = Quaternion([rot[i].evaluate(t) if i in rot else (1.0 if i == 0 else 0.0) for i in range(4)])
                keys.append([_frame(t)] + key_of(r0_rot @ q.normalized()))
            track["rot"] = keys
        loc = curves.get((name, "location"))
        if loc:
            times = sorted({kp.co[0] for fc in loc.values() for kp in fc.keyframe_points})
            keys = []
            for t in times:
                v = Vector([loc[i].evaluate(t) if i in loc else 0.0 for i in range(3)])
                p = p0 + r0_rot @ v
                keys.append([_frame(t), p.x, p.y, p.z])
            track["pos"] = keys
        if len(track) > 1:
            tracks.append(track)
    clip = {"format": "tzclip", "formatVersion": 1, "frames": frames, "bones": 28, "tracks": tracks,
            "x-blender": {"version": bpy.app.version_string, "action": action.name}}
    with open(path, "w", newline="\n") as f:
        json.dump(clip, f, indent=1)
    return clip


# ---- Shareable authoring: a bind-pose (T-pose) rig and a sampled export -------------------------------
#
# The game's bind frames carry no rotation (T-pose), so a rotation measured from the bind pose is the
# author's own number: build_bind_rig() takes only the bone OFFSETS from the disc (to place the joints),
# bones point along the limbs so Blender's IK works, and export_sampled() writes, per frame, each bone's
# local rotation relative to the bind pose. Bone offsets are never written (the game fills empty
# position tracks from the player's disc); only the root and the hips get position keys, the hips as
# HIP_BASE (an authored round value) plus how far the rig moved them. Such a clip contains no game data.

HIP_BASE = (3.0, 99.0, 9.0)
# Bones whose rotation a sampled export keys; the rest (weapon and spare nodes) keep the disc's.
SAMPLED_BONES = [b for b in range(28) if BONES[b] not in ("MD_N_BUKI_L", "MD_N_BUKI_R", "MD_N_SUB_1", "MD_N_SUB_2")]
# Where a bone's tail points in the bind rig: its limb child, else straight up.
_TAIL_CHILD = {"MD_UDE_U_L": "MD_UDE_D_L", "MD_UDE_D_L": "MD_TE_L", "MD_TE_L": "MD_N_BUKI_L",
               "MD_UDE_U_R": "MD_UDE_D_R", "MD_UDE_D_R": "MD_TE_R", "MD_TE_R": "MD_N_BUKI_R",
               "MD_ASHI_U_L": "MD_ASHI_D_L", "MD_ASHI_D_L": "MD_KAKATO_L",
               "MD_ASHI_U_R": "MD_ASHI_D_R", "MD_ASHI_D_R": "MD_KAKATO_R",
               "MD_KATA_L": "MD_UDE_U_L", "MD_KATA_R": "MD_UDE_U_R"}


def bind_joints(player):
    """Joint positions of the bind pose (game space): the rest pose's offsets with no rotation."""
    rest = player.by_id(REST_ID)
    joints = []
    for b in range(28):
        pos = rest["tracks"][b]["pos"]
        if not pos:
            raise SystemExit("the rest pose (motion 409) has an empty track: is this the game's player.m?")
        p = Vector(pos[0][1:4])
        joints.append(p if PARENTS[b] < 0 else joints[PARENTS[b]] + p)
    return joints


def build_bind_rig(player, name="TenchuZ"):
    """Armature in the bind pose, bones along the limbs, object at identity (Blender space = game space).

    Keep the object at identity while constraints are evaluated and exported: display_transform() turns
    it upright for viewing afterwards (a reflection, which constraints do not handle)."""
    joints = bind_joints(player)
    clear_scene()
    scene = bpy.context.scene
    scene.render.fps = 30
    arm = bpy.data.armatures.new("tenchuz.human28.bind")
    obj = bpy.data.objects.new(name, arm)
    scene.collection.objects.link(obj)
    bpy.context.view_layer.objects.active = obj
    bpy.ops.object.mode_set(mode="EDIT")
    edit = []
    for b, bone in enumerate(BONES):
        eb = arm.edit_bones.new(bone)
        eb.head = joints[b]
        child = _TAIL_CHILD.get(bone)
        tail = joints[BONES.index(child)] if child else joints[b] + Vector((0, 6, 0))
        if bone.startswith("MD_KAKATO"):
            tail = joints[b] + Vector((0, 0, -12))   # the foot points forward (-Z)
        if (tail - joints[b]).length < 1e-3:
            tail = joints[b] + Vector((0, 6, 0))
        eb.tail = tail
        eb.roll = 0
        if PARENTS[b] >= 0:
            eb.parent = edit[PARENTS[b]]
        eb.use_connect = False
        eb.use_deform = False
        edit.append(eb)
    bpy.ops.object.mode_set(mode="OBJECT")
    obj["tz_skeleton"] = "tenchuz.human28"
    obj["tz_rest"] = "bind"
    for pb in obj.pose.bones:
        pb.rotation_mode = "QUATERNION"
    return obj


def display_transform(obj):
    """Stand the armature upright in Blender's Z-up view (after exporting)."""
    obj.matrix_world = DISPLAY


def export_sampled(obj, path, frames, positions=("MD_ROOT", "MD_KOSHI")):
    """Sample a bind rig (constraints and all) at every frame 0..frames into a shareable tzclip.json.

    Rotation keys: every SAMPLED_BONES bone, relative to the bind pose. Position keys: MD_ROOT (where the
    root stands) and MD_KOSHI as HIP_BASE + its offset from the bind pose; nothing else."""
    if obj.get("tz_rest") != "bind":
        raise SystemExit("export_sampled needs a rig made by build_bind_rig")
    scene = bpy.context.scene
    rest3 = {pb.name: pb.bone.matrix_local.to_3x3() for pb in obj.pose.bones}
    rest_head = {pb.name: pb.bone.head_local.copy() for pb in obj.pose.bones}
    rot_keys = {b: [] for b in SAMPLED_BONES}
    pos_keys = {name: [] for name in positions}
    prev = {}
    for f in range(frames + 1):
        scene.frame_set(f)
        world = []
        for b, name in enumerate(BONES):
            pb = obj.pose.bones[name]
            world.append(pb.matrix.to_3x3() @ rest3[name].inverted())   # the game bone's rotation in game space
        for b in SAMPLED_BONES:
            local = world[b] if PARENTS[b] < 0 else world[PARENTS[b]].transposed() @ world[b]
            q = local.to_quaternion().normalized()
            if b in prev and prev[b].dot(q) < 0:
                q.negate()
            prev[b] = q
            rot_keys[b].append([f] + key_of(q))
        for name in positions:
            b = BONES.index(name)
            head = obj.pose.bones[name].matrix.translation
            if PARENTS[b] < 0:
                p = head
            else:
                parent = BONES[PARENTS[b]]
                offset = world[PARENTS[b]].transposed() @ (head - obj.pose.bones[parent].matrix.translation)
                p = Vector(HIP_BASE) + offset - (rest_head[name] - rest_head[parent]) if name == "MD_KOSHI" else offset
            pos_keys[name].append([f, p.x, p.y, p.z])
    tracks = []
    for b in range(28):
        track = {"bone": b}
        if b in rot_keys:
            track["rot"] = rot_keys[b]
        if BONES[b] in pos_keys:
            track["pos"] = pos_keys[BONES[b]]
        if len(track) > 1:
            tracks.append(track)
    clip = {"format": "tzclip", "formatVersion": 1, "frames": frames, "bones": 28, "tracks": tracks,
            "x-blender": {"version": bpy.app.version_string, "rig": "bind", "sampled": True}}
    with open(path, "w", newline="\n") as f:
        json.dump(clip, f, indent=1)
    return clip


def _frame(t):
    r = round(t)
    return int(r) if abs(t - r) < 1e-6 else t


def compare(original, rebuilt, rot_tol=1e-4, pos_tol=1e-3):
    """Differences between two motions (key times, rotations up to sign, positions)."""
    problems = []
    if original["frames"] != rebuilt["frames"]:
        problems.append(f"frames {original['frames']} vs {rebuilt['frames']}")
    worst_r = worst_p = 0.0
    for b in range(28):
        a, c = original["tracks"][b], rebuilt["tracks"][b]
        for kind in ("rot", "pos"):
            if len(a[kind]) != len(c[kind]):
                problems.append(f"bone {b} {kind}: {len(a[kind])} keys vs {len(c[kind])}")
                continue
            for ka, kc in zip(a[kind], c[kind]):
                if abs(ka[0] - kc[0]) > 1e-3:
                    problems.append(f"bone {b} {kind} time {ka[0]} vs {kc[0]}")
                    break
                if kind == "rot":
                    d = 1 - abs(sum(x * y for x, y in zip(ka[1:], kc[1:])))
                    worst_r = max(worst_r, d)
                else:
                    worst_p = max(worst_p, max(abs(x - y) for x, y in zip(ka[1:], kc[1:])))
    if worst_r > rot_tol:
        problems.append(f"rotation differs by 1-|dot| = {worst_r:.2e}")
    if worst_p > pos_tol:
        problems.append(f"position differs by {worst_p:.2e} units")
    return problems, worst_r, worst_p


def main(argv):
    if not argv:
        print(__doc__)
        return 2
    cmd = argv[0]
    if cmd == "rig":
        build_rig(load_set(argv[1]))
        bpy.ops.wm.save_as_mainfile(filepath=os.path.abspath(argv[2]))
    elif cmd == "import":
        player = load_set(argv[1])
        mid = int(argv[2])
        obj = build_rig(player)
        apply_motion(obj, player.by_id(mid), f"player_{mid}")
        bpy.ops.wm.save_as_mainfile(filepath=os.path.abspath(argv[3]))
    elif cmd == "import-m":
        player = load_set(argv[1])
        clip = load_set(argv[2])
        obj = build_rig(player)
        apply_motion(obj, clip.motions[int(argv[3])], os.path.splitext(os.path.basename(argv[2]))[0])
        bpy.ops.wm.save_as_mainfile(filepath=os.path.abspath(argv[4]))
    elif cmd == "export":
        bpy.ops.wm.open_mainfile(filepath=os.path.abspath(argv[1]))
        obj = next(o for o in bpy.data.objects if o.type == "ARMATURE")
        export_action(obj, argv[2])
        print(f"wrote {argv[2]}")
    elif cmd == "roundtrip":
        player = load_set(argv[1])
        mid = int(argv[2])
        work = argv[3]
        os.makedirs(work, exist_ok=True)
        obj = build_rig(player)
        apply_motion(obj, player.by_id(mid), f"player_{mid}")
        clip_path = os.path.join(work, f"rt_{mid}.tzclip.json")
        export_action(obj, clip_path)
        import tzanim  # tools/tzanim.py: the same conversion modders use
        out_m = os.path.join(work, f"rt_{mid}.m")
        rc = tzanim.main(["clip", clip_path, out_m])
        if rc:
            print(f"ROUNDTRIP {mid}: tzanim clip failed ({rc})")
            return 1
        rebuilt = load_set(out_m).motions[0]
        problems, wr, wp = compare(player.by_id(mid), rebuilt)
        print(f"ROUNDTRIP {mid}: {'OK' if not problems else 'DIFFERS'} (worst rotation 1-|dot| {wr:.1e}, "
              f"worst position {wp:.1e} units)")
        for p in problems[:20]:
            print("  " + p)
        return 1 if problems else 0
    else:
        print(f"unknown command {cmd}")
        return 2
    return 0


if __name__ == "__main__":
    args = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    code = main(args)
    if bpy.app.background:
        sys.exit(code or 0)
