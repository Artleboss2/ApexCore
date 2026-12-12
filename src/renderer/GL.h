#pragma once

// Single point where the OpenGL loader enters the engine. GLAD is generated for
// GL 4.5 core: every entry point used by the renderer exists as a function
// pointer, and Direct State Access calls (glNamed*) avoid binding objects just
// to change their state.
#include <glad/gl.h>
