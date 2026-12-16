#!/usr/bin/env python3
"""Independent reference renderer for the ApexPbr scene.

This is a small analytic ray tracer (spheres only) that evaluates the same
Cook-Torrance BRDF equations as the CPU rasterizer: D_GGX, G_Smith, F_Schlick,
the metallic/roughness workflow, the three punctual lights, the hemispherical
sky/ground ambient term and the same ACES + sRGB output curve.  It is used to
check the rendered spheres against an independent implementation (the
equations follow the Filament/Blender GGX model).

Usage:
    python packaging/pbr_reference.py build/pbr_tmp/ref_640.bmp [out.png]

The BMP must come from:
    APEX_OFFSCREEN=1 APEX_AA=off APEX_RENDER_WIDTH=640 APEX_RENDER_HEIGHT=360 \
      APEX_SHOT=build/pbr_tmp/ref_640.bmp ./ApexPbr.exe
"""

import math
import sys

import numpy as np
from PIL import Image

# Scene constants, kept in sync with src/pbr/PbrReference.cpp.
CAMERA = np.array([0.0, 6.0, 12.5])
TARGET = np.array([0.0, 0.8, 1.6])
FOV_Y = math.radians(50.0)
ROUGHNESS = [0.05, 0.10, 0.20, 0.30, 0.40, 0.50, 0.60, 0.70, 0.80, 0.90, 1.00]
SPHERE_RADIUS = 0.55

LIGHTS = [
    # type, direction (travel), color, intensity, range, inner_cos, outer_cos, position
    ("dir", np.array([-0.45, -0.85, -0.55]), np.array([1.0, 0.96, 0.90]), 2.8,
     0.0, 0.0, 0.0, None),
    ("point", None, np.array([1.0, 0.62, 0.32]), 14.0, 11.0, 0.0, 0.0,
     np.array([4.8, 3.2, 5.5])),
    ("spot", None, np.array([0.45, 0.68, 1.0]), 26.0, 15.0,
     math.cos(math.radians(14.0)), math.cos(math.radians(24.0)),
     np.array([-5.5, 5.5, 0.5])),
]
SPOT_DIR = np.array([5.5, -4.7, 0.7])
SPOT_DIR /= np.linalg.norm(SPOT_DIR)


def normalize(v):
    return v / np.linalg.norm(v, axis=-1, keepdims=True)


def srgb_to_linear(c):
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def linear_to_srgb(c):
    return np.where(c <= 0.0031308, 12.92 * c, 1.055 * np.maximum(c, 0.0) ** (1.0 / 2.4) - 0.055)


def aces(x):
    x = np.maximum(x, 0.0)
    return np.clip((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0)


def tint_linear(v):
    byte = int(min(max(v, 0.0), 1.0) * 255.0 + 0.5)
    return float(srgb_to_linear(np.array(byte / 255.0)))


def add_light(p, n, v, albedo, rough, metallic, ltype, ldir, lcolor, intensity,
              rng, inner_cos, outer_cos, lpos):
    if ltype == "dir":
        L = normalize(-ldir)
        radiance = lcolor * intensity
    else:
        to_light = lpos - p
        d2 = float(np.dot(to_light, to_light))
        dist = math.sqrt(d2)
        if dist >= rng:
            return np.zeros(3)
        ratio = dist / rng
        r2 = ratio * ratio
        win = max(1.0 - r2 * r2, 0.0)
        att = (win * win) / max(d2, 0.01)
        L = to_light / dist
        radiance = lcolor * intensity * att
        if ltype == "spot":
            cos_a = -float(np.dot(SPOT_DIR, L))
            denom = inner_cos - outer_cos
            if denom > 1e-5:
                t = min(max((cos_a - outer_cos) / denom, 0.0), 1.0)
            else:
                t = 1.0 if cos_a >= inner_cos else 0.0
            cone = t * t * (3.0 - 2.0 * t)
            if cone <= 0.0:
                return np.zeros(3)
            radiance = radiance * cone
    n_dot_l = float(np.dot(n, L))
    if n_dot_l <= 0.0:
        return np.zeros(3)
    H = v + L
    h_len = float(np.linalg.norm(H))
    if h_len < 1e-5:
        return np.zeros(3)
    H /= h_len
    n_dot_h = min(max(float(np.dot(n, H)), 0.0), 1.0)
    v_dot_h = min(max(float(np.dot(v, H)), 0.0), 1.0)
    alpha = rough * rough
    alpha2 = alpha * alpha
    d = n_dot_h * n_dot_h * (alpha2 - 1.0) + 1.0
    D = alpha2 / (math.pi * d * d + 1e-7)
    gv = 2.0 * max(float(np.dot(n, v)), 1e-4) / (
        max(float(np.dot(n, v)), 1e-4) + math.sqrt(alpha2 + (1.0 - alpha2) * max(float(np.dot(n, v)), 1e-4) ** 2) + 1e-7)
    gl = 2.0 * n_dot_l / (n_dot_l + math.sqrt(alpha2 + (1.0 - alpha2) * n_dot_l * n_dot_l) + 1e-7)
    G = gv * gl
    k = D * G / (4.0 * max(float(np.dot(n, v)), 1e-4) * n_dot_l + 1e-6)
    c = 1.0 - v_dot_h
    c5 = c * c * c * c * c
    f0 = 0.04 + (albedo - 0.04) * metallic
    diffuse = albedo * (1.0 - metallic)
    F = f0 + (1.0 - f0) * c5
    return (diffuse / math.pi + F * k) * radiance * n_dot_l


def shade(p, n, v, albedo, rough, metallic):
    n = normalize(n)
    v = normalize(v)
    n_dot_v = max(float(np.dot(n, v)), 1e-4)
    lo = np.zeros(3)
    for ltype, ldir, lcolor, intensity, rng, inner, outer, lpos in LIGHTS:
        lo += add_light(p, n, v, albedo, rough, metallic, ltype, ldir, lcolor,
                        intensity, rng, inner, outer, lpos)
    sky = np.array([0.30, 0.33, 0.38])
    ground = np.array([0.09, 0.08, 0.07])
    up = min(max(0.5 + 0.5 * n[1], 0.0), 1.0)
    hemi = ground + (sky - ground) * up
    ao = 0.55 + 0.45 * up
    amb_spec = (1.0 - 0.55 * rough) * ao
    f0 = 0.04 + (albedo - 0.04) * metallic
    diffuse = albedo * (1.0 - metallic)
    return lo + diffuse * hemi * ao + f0 * hemi * amb_spec


def render(w, h):
    f = TARGET - CAMERA
    f /= np.linalg.norm(f)
    s = np.cross(f, np.array([0.0, 1.0, 0.0]))
    s /= np.linalg.norm(s)
    u = np.cross(s, f)
    tan_half = math.tan(FOV_Y * 0.5)
    aspect = w / h

    yy, xx = np.mgrid[0:h, 0:w].astype(np.float64)
    ndc_x = 2.0 * (xx + 0.5) / w - 1.0
    ndc_y = 1.0 - 2.0 * (yy + 0.5) / h
    dirs = (f[None, None, :] + s[None, None, :] * (ndc_x * aspect * tan_half)[..., None]
            + u[None, None, :] * (ndc_y * tan_half)[..., None])
    dirs = dirs / np.linalg.norm(dirs, axis=-1, keepdims=True)

    spheres = []
    for row, z, metallic in ((0, 0.0, 1.0), (1, 3.6, 0.0)):
        for i, rough in enumerate(ROUGHNESS):
            x = -6.5 + i * 1.3
            if metallic > 0.5:
                albedo = np.array([tint_linear(0.85), tint_linear(0.85), tint_linear(0.88)])
            else:
                albedo = np.array([tint_linear(0.75)] * 3)
            spheres.append((np.array([x, 0.75, z]), rough, metallic, albedo))

    best_t = np.full((h, w), np.inf)
    best_idx = np.full((h, w), -1, dtype=np.int32)
    best_disc = np.zeros((h, w))
    for idx, (centre, _, _, _) in enumerate(spheres):
        oc = CAMERA - centre
        b = np.sum(dirs * oc[None, None, :], axis=-1)
        c = float(np.dot(oc, oc)) - SPHERE_RADIUS * SPHERE_RADIUS
        disc = b * b - c
        hit = disc > 0.0
        t = -b - np.sqrt(np.maximum(disc, 0.0))
        hit &= t > 0.0
        closer = hit & (t < best_t)
        best_t = np.where(closer, t, best_t)
        best_idx = np.where(closer, idx, best_idx)
        best_disc = np.where(closer, disc, best_disc)

    rgb = np.zeros((h, w, 3))
    lin = np.zeros((h, w, 3))
    mask = np.zeros((h, w), dtype=bool)
    # Interior mask: exclude the silhouette and the tessellated mesh edge;
    # keep rays passing within 80% of the sphere radius.
    interior_disc = (SPHERE_RADIUS ** 2) * (1.0 - 0.80 ** 2)
    valid = (best_idx >= 0) & (best_disc > interior_disc)
    ys, xs = np.nonzero(valid)
    for y, x in zip(ys, xs):
        centre, rough, metallic, albedo = spheres[best_idx[y, x]]
        p = CAMERA + dirs[y, x] * best_t[y, x]
        n = (p - centre) / SPHERE_RADIUS
        v = CAMERA - p
        value = shade(p, n, v, albedo, rough, metallic)
        lin[y, x] = value
        mapped = linear_to_srgb(aces(value))
        rgb[y, x] = mapped
        mask[y, x] = True
    return rgb, lin, mask, best_idx


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    img = np.asarray(Image.open(sys.argv[1]).convert("RGB"), dtype=np.float64) / 255.0
    h, w = img.shape[:2]
    ref_srgb, ref_lin, mask, best_idx = render(w, h)
    if len(sys.argv) > 2:
        Image.fromarray(np.clip(ref_srgb * 255.0 + 0.5, 0, 255).astype(np.uint8)).save(sys.argv[2])

    def luminance_srgb(a):
        return 0.2126 * a[..., 0] + 0.7152 * a[..., 1] + 0.0722 * a[..., 2]

    def luminance_linear(a):
        lin = srgb_to_linear(np.clip(a, 0.0, 1.0))
        return 0.2126 * lin[..., 0] + 0.7152 * lin[..., 1] + 0.0722 * lin[..., 2]

    main_lum = luminance_linear(img)[mask]
    ref_lum = luminance_linear(ref_srgb)[mask]
    rel = np.abs(main_lum - ref_lum) / np.maximum(ref_lum, 1e-4)
    mean_rel = float(np.mean(rel))
    mean_lum_error = abs(float(main_lum.mean()) - float(ref_lum.mean())) / float(ref_lum.mean()) * 100.0
    print(f"pixels compared: {mask.sum()}")
    print(f"mean linear luminance: engine {main_lum.mean():.4f}, reference {ref_lum.mean():.4f}")
    print(f"global mean luminance error: {mean_lum_error:.2f}%")
    print(f"mean absolute per-pixel relative error: {mean_rel * 100.0:.2f}%")
    print(f"p95 per-pixel relative error: {float(np.percentile(rel, 95)) * 100.0:.2f}%")
    for row, name in ((0, "metal"), (1, "dielectric")):
        worst_sphere = 0.0
        worst_pixel = 0.0
        print(f"{name} per roughness:")
        for i, rough in enumerate(ROUGHNESS):
            idx = row * len(ROUGHNESS) + i
            sel = mask & (best_idx == idx)
            if not sel.any():
                continue
            e = abs(float(luminance_linear(img)[sel].mean()) -
                    float(luminance_linear(ref_srgb)[sel].mean())) / float(luminance_linear(ref_srgb)[sel].mean()) * 100.0
            worst_sphere = max(worst_sphere, e)
            p = float(np.mean(np.abs(luminance_linear(img)[sel] -
                                     luminance_linear(ref_srgb)[sel]) /
                              np.maximum(luminance_linear(ref_srgb)[sel], 1e-4)) * 100.0)
            worst_pixel = max(worst_pixel, p)
            print(f"  roughness {rough:.2f}: mean error {e:.2f}%, mean per-pixel error {p:.2f}%")
        print(f"{name}: worst sphere mean error {worst_sphere:.2f}%, worst mean per-pixel error {worst_pixel:.2f}%")
    return 0


if __name__ == "__main__":
    sys.exit(main())
