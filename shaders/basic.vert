#version 450 core

// Single vertex stage for every scene: instanced boxes and the ground quad.
// The instance transform is one vec4 (position + rotation), one vec3 (scale)
// and one packed colour instead of a full mat4: 32 bytes instead of 64.

layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec4 aPositionRotation; // xyz = centre, w = rotation around Y
layout(location = 3) in vec3 aScale;            // full extent on each axis
layout(location = 4) in vec4 aColor;            // normalised RGBA from the packed word

uniform mat4 uViewProjection;

out vec3 vWorldPosition;
out vec3 vNormal;
out vec3 vLocalPosition;
out vec3 vColor;

void main()
{
    const float c = cos(aPositionRotation.w);
    const float s = sin(aPositionRotation.w);

    const vec3 scaled = aPosition * aScale;
    const vec3 rotated = vec3(c * scaled.x + s * scaled.z,
                              scaled.y,
                              -s * scaled.x + c * scaled.z);
    const vec3 world = rotated + aPositionRotation.xyz;

    // Boxes only: a non-uniform axis-aligned scale keeps the normals
    // axis-aligned, so rotating the unit normal is enough (no inverse transpose).
    vNormal = vec3(c * aNormal.x + s * aNormal.z,
                   aNormal.y,
                   -s * aNormal.x + c * aNormal.z);
    vWorldPosition = world;
    vLocalPosition = aPosition;
    vColor = aColor.rgb;

    gl_Position = uViewProjection * vec4(world, 1.0);
}
