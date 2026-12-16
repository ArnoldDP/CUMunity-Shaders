"""Reference model of Blender's AgX view transform, written from the published description.

Derives the constants in features/Post Processing/Shaders/PostProcessing/ColorGrading/Include/AgX.hlsli and the
formation src/Features/PostProcessing/AgXFormation.h builds from its tunable parameters (Formation), and, run
inside Blender's Python (which bundles PyOpenColorIO), compares the model with Blender's own OCIO
config, so a Blender release that changes AgX shows up as a mismatch:

    python tools/agx_reference.py                     # print the shader constants
    blender --background --factory-startup --python tools/agx_reference.py -- --compare

Sources (maths and published constants only, no code reused):
- Blender's colour management config.ocio (AgX Log colourspace, AgX looks).
- Eary Chow's AgX LUT generator description: lower guard rail, inset/outset from rotated and inset
  primaries, log2 over -10..+6.5 stops, tunable sigmoid, 40 % hue restore, sRGB guard rail.
- Troy Sobotka's AgX (SB2383) working-space construction and Jed Smith's tunable sigmoid.
- OpenColorIO GradingPrimary (LOG style) for contrast and saturation about the AgX Log pivot.
"""

import math
import sys

import numpy as np

# ---------------------------------------------------------------------------------------------
# Colourimetry
# ---------------------------------------------------------------------------------------------

D65 = np.array([0.3127, 0.3290])
BT2020_PRIMARIES = np.array([[0.708, 0.292], [0.170, 0.797], [0.131, 0.046]])
BT709_PRIMARIES = np.array([[0.640, 0.330], [0.300, 0.600], [0.150, 0.060]])

# Luminance weights used by the guard rails (CIE 2015 CMFs, D65, BT.2020 primaries).
GUARD_LUMA = np.array([0.2589235355689848, 0.6104985346066525, 0.13057792982436284])
# OCIO GradingPrimary saturation weights.
REC709_LUMA = np.array([0.2126, 0.7152, 0.0722])

# Blender's published inset matrix (AgX Log colourspace), row-major, out = M @ in.
BLENDER_INSET = np.array(
    [
        [0.856627153315983, 0.0951212405381588, 0.0482516061458583],
        [0.137318972929847, 0.761241990602591, 0.101439036467562],
        [0.11189821299995, 0.0767994186031903, 0.811302368396859],
    ]
)

INSET_ROTATE = [2.13976149, -1.22827335, -3.05174246]
INSET_SCALE = [0.32965205, 0.28051336, 0.12475368]
OUTSET_ROTATE = [0.0, 0.0, 0.0]
OUTSET_SCALE = [0.32317438, 0.28325605, 0.0374326]

MID_GREY = 0.18
FORMATION_MIN_EV = -10.0
FORMATION_MAX_EV = 6.5
SLOPE = 2.4
TOE_POWER = 1.5
SHOULDER_POWER = 1.5
# Hue mix after the sigmoid: the result moves this fraction of the way from the pre-formation hue
# to the formed hue, so Blender keeps 60 % of the original hue.
HUE_MIX = 0.4

# AgX Log (look process space): absolute log2 range.
AGXLOG_MIN = -12.47393
AGXLOG_MAX = 12.5260688117
LOOK_PIVOT = 0.4  # OCIO GradingPrimary LOG pivot: 0.5 + (-0.2) * 0.5


def xy_to_xyz(xy):
    return np.array([xy[0] / xy[1], 1.0, (1.0 - xy[0] - xy[1]) / xy[1]])


def rgb_to_xyz_matrix(primaries, white):
    """Normalised primary matrix: columns are the primaries' XYZ scaled so RGB (1,1,1) maps to white."""
    p = np.stack([xy_to_xyz(c) for c in primaries], axis=1)
    s = np.linalg.solve(p, xy_to_xyz(white))
    return p * s


def ray_triangle_exit(origin, direction, triangle):
    """Distance along a ray from a point inside a triangle to the triangle's boundary."""
    best = math.inf
    for i in range(3):
        a = triangle[i]
        b = triangle[(i + 1) % 3]
        e = b - a
        m = np.array([[direction[0], -e[0]], [direction[1], -e[1]]])
        if abs(np.linalg.det(m)) < 1e-15:
            continue
        t, u = np.linalg.solve(m, a - origin)
        if t > 1e-12 and -1e-12 <= u <= 1 + 1e-12:
            best = min(best, t)
    return best


def working_space_primaries(rotate_deg, scale, gamut=BT2020_PRIMARIES, white=D65):
    """Troy Sobotka's AgX working space: each primary is pushed out from white, rotated about white
    (degrees, counter-clockwise), clipped to the source gamut along that ray, then moved toward
    white by the given fraction. The push-out only makes the ray reach the gamut edge."""
    out = []
    for primary, angle, s in zip(gamut, rotate_deg, scale):
        far = white + 4.0 * (primary - white)
        a = math.radians(angle)
        rot = np.array([[math.cos(a), -math.sin(a)], [math.sin(a), math.cos(a)]])
        direction = rot @ (far - white)
        direction /= np.linalg.norm(direction)
        hull = white + direction * ray_triangle_exit(white, direction, gamut)
        out.append(white + (1.0 - s) * (hull - white))
    return np.array(out)


def derive_matrices(highlight_desaturation=1.0):
    """Inset and outset; highlight_desaturation scales both attenuations (src/Features/PostProcessing/AgXFormation.h)."""
    bt2020_to_xyz = rgb_to_xyz_matrix(BT2020_PRIMARIES, D65)
    xyz_to_bt2020 = np.linalg.inv(bt2020_to_xyz)
    inset_scale = np.array(INSET_SCALE) * highlight_desaturation
    outset_scale = np.array(OUTSET_SCALE) * highlight_desaturation
    inset = xyz_to_bt2020 @ rgb_to_xyz_matrix(working_space_primaries(INSET_ROTATE, inset_scale), D65)
    outset = np.linalg.inv(
        xyz_to_bt2020 @ rgb_to_xyz_matrix(working_space_primaries(OUTSET_ROTATE, outset_scale), D65)
    )
    return inset, outset


BT2020_TO_BT709 = np.linalg.inv(rgb_to_xyz_matrix(BT709_PRIMARIES, D65)) @ rgb_to_xyz_matrix(BT2020_PRIMARIES, D65)
INSET, OUTSET = derive_matrices()
INSET_INV = np.linalg.inv(INSET)

# ---------------------------------------------------------------------------------------------
# Tunable sigmoid (Jed Smith), zero-length linear section, limits (0,0) and (1,1)
# ---------------------------------------------------------------------------------------------

PIVOT_Y = MID_GREY ** (1.0 / 2.4)


def sigmoid_scale(dx, dy, power, slope):
    """Scale for which the exponential segment leaving the pivot with `slope` reaches (dx, dy)."""
    return ((slope * dx) ** -power * ((slope * dx / dy) ** power - 1.0)) ** (-1.0 / power)


class Formation:
    """Formation constants for a set of tunable parameters; the defaults are Blender's."""

    def __init__(self, highlight_desaturation=1.0, white_point=FORMATION_MAX_EV, toe_power=TOE_POWER,
                 shoulder_power=SHOULDER_POWER, hue_mix=HUE_MIX):
        self.inset, self.outset = derive_matrices(highlight_desaturation)
        self.min_ev = FORMATION_MIN_EV
        self.max_ev = white_point
        self.pivot_x = -self.min_ev / (self.max_ev - self.min_ev)
        self.toe_power = toe_power
        self.shoulder_power = shoulder_power
        self.toe_scale = -sigmoid_scale(self.pivot_x, PIVOT_Y, toe_power, SLOPE)
        self.shoulder_scale = sigmoid_scale(1.0 - self.pivot_x, 1.0 - PIVOT_Y, shoulder_power, SLOPE)
        self.hue_mix = hue_mix

    def sigmoid(self, x):
        x = np.asarray(x, dtype=np.float64)
        toe = x < self.pivot_x
        scale = np.where(toe, self.toe_scale, self.shoulder_scale)
        power = np.where(toe, self.toe_power, self.shoulder_power)
        u = np.abs(SLOPE * (x - self.pivot_x) / scale)
        return scale * u / (1.0 + u**power) ** (1.0 / power) + PIVOT_Y


BLENDER = Formation()
PIVOT_X = BLENDER.pivot_x
TOE_SCALE = BLENDER.toe_scale
SHOULDER_SCALE = BLENDER.shoulder_scale


def sigmoid(x):
    return BLENDER.sigmoid(x)


# ---------------------------------------------------------------------------------------------
# HSV hexcone (hue in [0, 1))
# ---------------------------------------------------------------------------------------------


def rgb_to_hsv(c):
    mx = c.max(axis=-1)
    mn = c.min(axis=-1)
    d = mx - mn
    safe = np.where(d > 0, d, 1.0)
    r, g, b = c[..., 0], c[..., 1], c[..., 2]
    h = np.where(mx == r, (g - b) / safe, np.where(mx == g, 2.0 + (b - r) / safe, 4.0 + (r - g) / safe))
    h = np.where(d > 0, (h / 6.0) % 1.0, 0.0)
    s = np.where(mx > 0, d / np.where(mx > 0, mx, 1.0), 0.0)
    return np.stack([h, s, mx], axis=-1)


def hsv_to_rgb(hsv):
    h, s, v = hsv[..., 0], hsv[..., 1], hsv[..., 2]
    k = np.stack([5.0, 3.0, 1.0])
    k = (k[(...,) + (None,) * h.ndim] + h * 6.0) % 6.0
    rgb = v - v * s * np.clip(np.minimum(k, 4.0 - k), 0.0, 1.0)
    return np.moveaxis(rgb, 0, -1)


def lerp_hue(h1, h2, t):
    d = h2 - h1
    d = np.where(d > 0.5, d - 1.0, np.where(d < -0.5, d + 1.0, d))
    return (h1 + t * d) % 1.0


# ---------------------------------------------------------------------------------------------
# Guard rails
# ---------------------------------------------------------------------------------------------


def guard_rail_bt2020(x):
    """Offset negatives to zero, then scale down so luminance is compensated."""
    m = x.min(axis=-1, keepdims=True)
    y = x @ GUARD_LUMA
    off = np.maximum(-m, 0.0)
    target = 2.0 * y - m[..., 0]
    shifted = x + off
    y_shifted = 2.0 * (shifted @ GUARD_LUMA) - shifted.min(axis=-1)
    ratio = np.where(y_shifted > target, target / np.where(y_shifted > 0, y_shifted, 1.0), 1.0)
    ratio = np.maximum(ratio, 0.0)
    return shifted * ratio[..., None]


def guard_rail_bt709(x, bt709_to_bt2020):
    """Rec.709 guard rail: luminance measured in Rec.2020, blended toward plain luminance as it rises."""

    def target(c):
        y = (c @ bt709_to_bt2020.T) @ GUARD_LUMA
        comp = 2.0 * y - c.min(axis=-1)
        w = np.clip(np.maximum(y, 0.0) ** 0.08, 0.0, 1.0)
        return comp + w * (y - comp)

    m = x.min(axis=-1, keepdims=True)
    shifted = x + np.maximum(-m, 0.0)
    t0 = target(x)
    t1 = target(shifted)
    ratio = np.where(t1 > t0, t0 / np.maximum(t1, 1e-30), 1.0)
    ratio = np.maximum(ratio, 0.0)
    return shifted * ratio[..., None]


# ---------------------------------------------------------------------------------------------
# AgX
# ---------------------------------------------------------------------------------------------


def custom_look(rgb2020, contrast, saturation):
    """OCIO-style look in AgX Log: encode, contrast and saturation about the pivot, decode."""
    x = np.maximum(guard_rail_bt2020(rgb2020) @ INSET.T, 2.0**AGXLOG_MIN)
    v = (np.log2(x) - AGXLOG_MIN) / (AGXLOG_MAX - AGXLOG_MIN)
    v = (v - LOOK_PIVOT) * contrast + LOOK_PIVOT
    luma = (v @ REC709_LUMA)[..., None]
    v = luma + saturation * (v - luma)
    x = 2.0 ** (v * (AGXLOG_MAX - AGXLOG_MIN) + AGXLOG_MIN)
    return x @ INSET_INV.T


def agx_base(rgb2020, f=BLENDER):
    """Linear BT.2020 scene light to linear BT.2020 display light (before display conversion)."""
    x = guard_rail_bt2020(rgb2020) @ f.inset.T
    pre_hue = rgb_to_hsv(x)[..., 0]
    log = (np.log2(np.maximum(x, 1e-30) / MID_GREY) - f.min_ev) / (f.max_ev - f.min_ev)
    log = np.maximum(log, 0.0)
    y = np.maximum(f.sigmoid(log), 0.0) ** 2.4
    hsv = rgb_to_hsv(y)
    hsv[..., 0] = lerp_hue(pre_hue, hsv[..., 0], f.hue_mix)
    return hsv_to_rgb(hsv) @ f.outset.T


def agx_rec709(rgb2020, contrast=1.0, saturation=1.0, f=BLENDER):
    """AgX Base Rec.1886 view: linear Rec.709 display light in [0, 1]."""
    rgb2020 = np.asarray(rgb2020, dtype=np.float64)
    if contrast != 1.0 or saturation != 1.0:
        rgb2020 = custom_look(rgb2020, contrast, saturation)
    lin = agx_base(rgb2020, f) @ BT2020_TO_BT709.T
    lin = guard_rail_bt709(lin, np.linalg.inv(BT2020_TO_BT709))
    return np.clip(lin, 0.0, 1.0)


# ---------------------------------------------------------------------------------------------
# Output
# ---------------------------------------------------------------------------------------------


def hlsl_matrix(matrix):
    return ",\n\t\t".join(", ".join(f"{v:.9g}" for v in row) for row in matrix)


def print_constants():
    print(f"Inset derived vs Blender's published matrix, max abs difference: {np.abs(INSET - BLENDER_INSET).max():.3g}")
    for name, matrix in (
        ("InsetInverse (of the published inset)", np.linalg.inv(BLENDER_INSET)),
        ("Outset", OUTSET),
        ("BT2020ToBT709", BT2020_TO_BT709),
        ("BT709ToBT2020", np.linalg.inv(BT2020_TO_BT709)),
    ):
        print(f"{name}:\n\t\t{hlsl_matrix(matrix)}")
    print(f"PivotX {PIVOT_X:.9g}  PivotY {PIVOT_Y:.9g}  ToeScale {TOE_SCALE:.9g}  ShoulderScale {SHOULDER_SCALE:.9g}")
    print("sigmoid at 0, pivot, 1:", sigmoid([0.0, PIVOT_X, 1.0]))


def test_inputs(rng):
    """Grey ramp, primaries and secondaries over 18 stops, and random colours in Rec.709 and BT.2020."""
    grey = MID_GREY * 2.0 ** np.arange(-12.0, 16.01, 0.25)
    rows = [np.stack([grey] * 3, axis=-1)]
    to2020 = np.linalg.inv(BT2020_TO_BT709)
    hues = np.array(
        [[1, 0, 0], [0, 1, 0], [0, 0, 1], [1, 1, 0], [0, 1, 1], [1, 0, 1], [1, 0.5, 0.1], [0.2, 0.5, 1.0]],
        dtype=np.float64,
    )
    ev = 2.0 ** np.arange(-8.0, 10.01, 1.0)
    for h in hues:
        rows.append(MID_GREY * ev[:, None] * (h @ to2020.T)[None, :])
        rows.append(MID_GREY * ev[:, None] * h[None, :])
    rows.append(MID_GREY * 2.0 ** rng.uniform(-9, 8, size=(4000, 3)) @ to2020.T)
    rows.append(MID_GREY * 2.0 ** rng.uniform(-9, 8, size=(2000, 3)))
    return np.concatenate(rows, axis=0)


def srgb_encode(light):
    return np.where(light <= 0.0031308, 12.92 * light, 1.055 * np.power(light, 1.0 / 2.4) - 0.055)


def compare_with_blender(config_path):
    """Error of the model against Blender's AgX view, in sRGB display code values, for Rec.709 inputs.

    Blender's own view without a look and with "AgX - Base Contrast" should be identical; their
    difference (LUT interpolation inside Blender) is printed first as the noise floor."""
    import PyOpenColorIO as OCIO

    cfg = OCIO.Config.CreateFromFile(config_path)
    inputs = test_inputs(np.random.default_rng(1))
    in709 = (inputs @ BT2020_TO_BT709.T).min(axis=-1) >= 0.0

    def blender_light(look):
        group = OCIO.GroupTransform()
        if look:
            group.appendTransform(OCIO.LookTransform(src="Linear Rec.2020", dst="Linear Rec.2020", looks=look))
        group.appendTransform(OCIO.DisplayViewTransform(src="Linear Rec.2020", display="Rec.1886", view="AgX"))
        out = inputs.astype(np.float32).copy()
        cfg.getProcessor(group).getDefaultCPUProcessor().applyRGB(out)
        return np.clip(out.astype(np.float64), 0.0, 1.0) ** 2.4

    def report(label, a, b):
        e = np.abs(srgb_encode(a) - srgb_encode(b)).max(axis=-1)[in709]
        print(f"{label:34s} mean {e.mean():.5f}  p99 {np.percentile(e, 99):.5f}  max {e.max():.5f}")

    report("Blender no look vs Base Contrast", blender_light(None), blender_light("AgX - Base Contrast"))
    for name, look, contrast, saturation in (
        ("AgX, no look", None, 1.0, 1.0),
        ("High Contrast (1.4, 0.95)", "AgX - High Contrast", 1.4, 0.95),
        ("Very High Contrast (1.57, 0.9)", "AgX - Very High Contrast", 1.57, 0.9),
        ("Low Contrast (0.8, 1.1)", "AgX - Low Contrast", 0.8, 1.1),
        ("Very Low Contrast (0.7, 1.15)", "AgX - Very Low Contrast", 0.7, 1.15),
    ):
        report(name, agx_rec709(inputs, contrast, saturation), blender_light(look))

    grey = np.stack([MID_GREY * 2.0 ** np.arange(-10.0, 7.01, 1.0)] * 3, axis=-1)
    group = OCIO.DisplayViewTransform(src="Linear Rec.2020", display="Rec.1886", view="AgX")
    blender = grey.astype(np.float32).copy()
    cfg.getProcessor(group).getDefaultCPUProcessor().applyRGB(blender)
    ours = agx_rec709(grey) ** (1.0 / 2.4)
    print("grey ramp, Rec.1886 code values (EV from 0.18: model, Blender):")
    for ev, model_value, blender_value in zip(range(-10, 8), ours[:, 1], blender[:, 1]):
        print(f"  {ev:+3d}  {model_value:.5f}  {blender_value:.5f}")


if __name__ == "__main__":
    print_constants()
    if "--compare" in sys.argv:
        import os

        import bpy  # only available inside Blender

        config = os.path.join(bpy.utils.system_resource("DATAFILES"), "colormanagement", "config.ocio")
        print("comparing with", config)
        compare_with_blender(config)
