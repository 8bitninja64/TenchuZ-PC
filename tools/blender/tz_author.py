"""Control rig for authoring shareable stealth-kill clips in Blender (docs/ASSASSINATION_STUDIO.md, section 6).

On top of tz_blender.build_bind_rig(): one empty per control, all in game space (+Y up, the character
faces -Z, its left side is +X, units about 1 cm), driving the bones through constraints:

  root   location + rotation of MD_ROOT (where the character stands, which way it faces)
  hips   location + rotation of MD_KOSHI (the hip joint; height ~99 standing)
  chest  rotation of MD_MUNE (MD_HARA takes half way between hips and chest)
  head   rotation of MD_ATAMA (MD_KUBI half way between chest and head)
  hand.L / hand.R   wrist position (two-bone IK) + hand orientation
  elbow.L / elbow.R where the elbows point (IK pole)
  foot.L / foot.R   heel position (two-bone IK) + foot orientation
  knee.L / knee.R   where the knees point

Orientations are game-space rotation matrices: ori(yaw, pitch, roll) for the body, blade_hand() for the
right hand (the weapon lies along the hand's +Z axis, a reverse grip: verified in game 2026-12-18),
palm_hand() for the left. Keys use Blender's default (Bezier) interpolation; the export samples every
frame, so what Blender shows is what the game plays.
"""
import math

import bpy
from mathutils import Matrix, Vector

import tz_blender as tzb

X = Vector((1, 0, 0))
Y = Vector((0, 1, 0))
Z = Vector((0, 0, 1))


def ori(yaw=0.0, pitch=0.0, roll=0.0):
    """Body orientation in degrees: yaw > 0 turns right, pitch > 0 leans forward, roll > 0 tilts right."""
    return (Matrix.Rotation(math.radians(yaw), 3, "Y") @ Matrix.Rotation(math.radians(-pitch), 3, "X")
            @ Matrix.Rotation(math.radians(roll), 3, "Z"))


def _frame_from(x_axis, z_axis):
    z = Vector(z_axis).normalized()
    x = Vector(x_axis)
    x = (x - z * x.dot(z)).normalized()
    y = z.cross(x)
    return Matrix((x, y, z)).transposed()


def blade_hand(blade, fingers):
    """Right-hand orientation: the blade points along `blade`, the fingers (wrist -> knuckles) roughly
    along `fingers`. In the bind pose the right fingers point -X and the blade +Z."""
    return _frame_from(-Vector(fingers), blade)


def palm_hand(fingers, palm):
    """Left-hand orientation: fingers along `fingers`, the palm facing `palm` (bind: +X, -Y)."""
    x = Vector(fingers).normalized()
    y = -Vector(palm)
    y = (y - x * y.dot(x)).normalized()
    return Matrix((x, y, x.cross(y))).transposed()


def foot_flat(yaw=0.0, pitch=0.0):
    """Foot orientation: flat on the ground turned by yaw (> 0 right); pitch > 0 points the toes down."""
    return Matrix.Rotation(math.radians(yaw), 3, "Y") @ Matrix.Rotation(math.radians(pitch), 3, "X")


class Rig:
    """The bind rig plus control empties. key(frame, ...) sets and keys controls."""

    def __init__(self, player, name="TenchuZ"):
        self.obj = tzb.build_bind_rig(player, name)
        self.bind = tzb.bind_joints(player)
        self.ctrl = {}
        self._last = {}
        self.rest3 = {pb.name: pb.bone.matrix_local.to_3x3() for pb in self.obj.pose.bones}
        for c in ("root", "hips", "chest", "head", "hand.L", "hand.R", "elbow.L", "elbow.R",
                  "foot.L", "foot.R", "knee.L", "knee.R"):
            e = bpy.data.objects.new("ctl_" + c, None)
            e.empty_display_size = 4
            e.rotation_mode = "QUATERNION"
            bpy.context.scene.collection.objects.link(e)
            self.ctrl[c] = e
        pose = self.obj.pose.bones
        self._iks = []
        self._copy(pose["MD_ROOT"], "root", loc=True)
        self._copy(pose["MD_KOSHI"], "hips", loc=True)
        self._copy(pose["MD_HARA"], "hips")
        self._copy(pose["MD_HARA"], "chest", influence=0.5)
        self._copy(pose["MD_MUNE"], "chest")
        self._copy(pose["MD_KUBI"], "chest")
        self._copy(pose["MD_KUBI"], "head", influence=0.5)
        self._copy(pose["MD_ATAMA"], "head")
        for side in "LR":
            self._ik(pose[f"MD_UDE_D_{side}"], f"hand.{side}", f"elbow.{side}")
            self._copy(pose[f"MD_TE_{side}"], f"hand.{side}")
            self._ik(pose[f"MD_ASHI_D_{side}"], f"foot.{side}", f"knee.{side}")
            self._copy(pose[f"MD_KAKATO_{side}"], f"foot.{side}")
        # Rotation controls carry the game rotation times the bone's rest orientation.
        self.bone_of = {"root": "MD_ROOT", "hips": "MD_KOSHI", "chest": "MD_MUNE", "head": "MD_ATAMA",
                        "hand.L": "MD_TE_L", "hand.R": "MD_TE_R", "foot.L": "MD_KAKATO_L", "foot.R": "MD_KAKATO_R"}
        self._calibrate_poles()
        self._last = {}

    def _copy(self, pb, control, loc=False, influence=1.0):
        if loc:
            c = pb.constraints.new("COPY_LOCATION")
            c.target = self.ctrl[control]
        c = pb.constraints.new("COPY_ROTATION")
        c.target = self.ctrl[control]
        c.influence = influence

    def _ik(self, pb, target, pole):
        c = pb.constraints.new("IK")
        c.target = self.ctrl[target]
        c.pole_target = self.ctrl[pole]
        c.chain_count = 2
        c.use_tail = True
        c.use_stretch = False
        self._iks.append((pb, c))

    def joint(self, b):
        """Posed position of bone b's joint (game space)."""
        return self.obj.pose.bones[tzb.BONES[b]].matrix.translation.copy()

    def _calibrate_poles(self):
        """Pick each IK's pole angle (it depends on the bone roll) by trying the four quarter turns."""
        self.set(root=(Vector(), ori()), hips=(self.bind[1], ori()), chest=ori(), head=ori())
        arms = {"L": (self.bind[7] + Vector((5, -35, -20)), self.bind[7] + Vector((10, -25, 30)), 8),
                "R": (self.bind[14] + Vector((-5, -35, -20)), self.bind[14] + Vector((-10, -25, 30)), 15)}
        legs = {"L": (self.bind[20] + Vector((0, -70, -15)), self.bind[20] + Vector((0, -40, -60)), 21),
                "R": (self.bind[23] + Vector((0, -70, -15)), self.bind[23] + Vector((0, -40, -60)), 24)}
        self.pole_angles = {}
        for pb, c in self._iks:
            side = pb.name[-1]
            leg = "ASHI" in pb.name
            target, pole, mid = (legs if leg else arms)[side]
            self.ctrl[("foot." if leg else "hand.") + side].location = target
            self.ctrl[("knee." if leg else "elbow.") + side].location = pole
            best = None
            for angle in (0, 90, -90, 180):
                c.pole_angle = math.radians(angle)
                bpy.context.view_layer.update()
                d = (self.joint(mid) - pole).length
                if best is None or d < best[0]:
                    best = (d, angle)
            c.pole_angle = math.radians(best[1])
            self.pole_angles[pb.name] = best[1]

    def set(self, **controls):
        """Place controls: name=Vector (position), name=Matrix (orientation) or name=(Vector, Matrix).
        Names use '_' for '.', e.g. hand_R."""
        for name, value in controls.items():
            name = name.replace("_", ".")
            e = self.ctrl[name]
            if isinstance(value, tuple):
                pos, rot = value
            elif isinstance(value, Matrix):
                pos, rot = None, value
            else:
                pos, rot = value, None
            if pos is not None:
                e.location = Vector(pos)
            if rot is not None:
                q = (rot @ self.rest3[self.bone_of[name]]).to_quaternion()
                last = self._last.get(name)
                if last is not None and last.dot(q) < 0:   # one hemisphere: keys blend componentwise
                    q.negate()
                self._last[name] = q.copy()
                e.rotation_quaternion = q
        return controls

    def key(self, frame, **controls):
        """set() and keyframe the given controls at `frame` (call in increasing frame order per control)."""
        self.set(**controls)
        for name, value in controls.items():
            e = self.ctrl[name.replace("_", ".")]
            if not isinstance(value, Matrix):
                e.keyframe_insert("location", frame=frame)
            if isinstance(value, (tuple, Matrix)):
                e.keyframe_insert("rotation_quaternion", frame=frame)
