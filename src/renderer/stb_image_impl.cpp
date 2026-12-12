// Single translation unit for the stb_image implementation. Kept separate so the
// vendored code can be compiled with warnings disabled and never recompiled
// because of a header change elsewhere.
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_HDR
#define STBI_NO_PIC
#define STBI_NO_PNM
#include "stb_image.h"
