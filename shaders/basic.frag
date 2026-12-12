#version 450 core

// One fragment stage, two modes:
//   uMode == 0 : instanced boxes with a single directional light
//   uMode == 1 : procedural ground grid (no texture, no extra geometry)

in vec3 vWorldPosition;
in vec3 vNormal;
in vec3 vLocalPosition;
in vec3 vColor;

uniform int uMode;
uniform vec3 uLightDirection;   // direction the light travels towards
uniform vec3 uCameraPosition;

out vec4 oColor;

vec3 shadeLit(vec3 albedo)
{
    const vec3 n = normalize(vNormal);
    const vec3 l = normalize(-uLightDirection);
    const float ndl = max(dot(n, l), 0.0);

    const vec3 view = normalize(uCameraPosition - vWorldPosition);
    const float rim = pow(1.0 - max(dot(n, view), 0.0), 3.0);

    return albedo * (0.16 + 0.84 * ndl) + vec3(0.10, 0.14, 0.18) * rim;
}

void main()
{
    if (uMode == 0) {
        // The entity colour gives the material; local Y adds a soft shade so
        // the boxes keep their volume without any texture.
        const vec3 base = vColor * (0.72 + 0.42 * clamp(vLocalPosition.y + 0.5, 0.0, 1.0));
        oColor = vec4(shadeLit(base), 1.0);
        return;
    }

    // ---- Ground grid, evaluated per pixel.
    const vec2 coord = vWorldPosition.xz;
    const vec2 derivative = fwidth(coord);
    const vec2 gridDist = abs(fract(coord - 0.5) - 0.5) / max(derivative, vec2(1e-5));
    const float line = 1.0 - min(min(gridDist.x, gridDist.y), 1.0);

    const float axisX = 1.0 - min(abs(coord.y) / max(fwidth(coord.y), 1e-5), 1.0);
    const float axisZ = 1.0 - min(abs(coord.x) / max(fwidth(coord.x), 1e-5), 1.0);

    vec3 color = mix(vec3(0.045, 0.055, 0.075), vec3(0.16, 0.22, 0.30), line);
    color = mix(color, vec3(0.70, 0.24, 0.22), axisX * 0.85);
    color = mix(color, vec3(0.24, 0.55, 0.30), axisZ * 0.85);

    // Distance fade hides the quad border without any fog pass.
    const float fade = exp(-length(vWorldPosition.xz) * 0.035);
    oColor = vec4(mix(vec3(0.020, 0.026, 0.035), color, fade), 1.0);
}
