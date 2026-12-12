#version 450 core

// Single vertex stage for the whole demo: instanced cubes and the ground quad.
// The instance transform is one vec4 (position + scale) and one float (rotation
// around Y) instead of a full mat4: 32 bytes instead of 64 per instance.

layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec4 aInstance;         // xyz = translation, w = scale
layout(location = 3) in float aInstanceRotation;

uniform mat4 uViewProjection;

out vec3 vWorldPosition;
out vec3 vNormal;
out vec3 vLocalPosition;

void main()
{
    const float c = cos(aInstanceRotation);
    const float s = sin(aInstanceRotation);

    // Rotation around Y, built on the GPU from a single angle.
    const vec3 local = aPosition;
    const vec3 rotated = vec3(c * local.x + s * local.z,
                              local.y,
                              -s * local.x + c * local.z);
    const vec3 world = rotated * aInstance.w + aInstance.xyz;

    vNormal = vec3(c * aNormal.x + s * aNormal.z,
                   aNormal.y,
                   -s * aNormal.x + c * aNormal.z);
    vWorldPosition = world;
    vLocalPosition = local;

    gl_Position = uViewProjection * vec4(world, 1.0);
}
