#include "renderer/TextureLoader.h"

#include <cstdio>

#include "renderer/GL.h"
#include "stb_image.h"

namespace apex::renderer {

u32 uploadTexture2D(const char *path) noexcept
{
    if (path == nullptr) {
        return 0;
    }

    int width = 0;
    int height = 0;
    int channels = 0;

    // Forced to RGBA: one well-defined format, no per-image branching.
    stbi_set_flip_vertically_on_load(1);
    stbi_uc *pixels = stbi_load(path, &width, &height, &channels, 4);
    if (pixels == nullptr) {
        std::fprintf(stderr, "[ApexCore] cannot load image '%s'\n", path);
        return 0;
    }

    GLuint texture = 0;
    glCreateTextures(GL_TEXTURE_2D, 1, &texture);
    // Immutable storage: mip levels are allocated once and never re-specified.
    glTextureStorage2D(texture, 1, GL_RGBA8, width, height);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTextureSubImage2D(texture, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE,
                        pixels);

    // Mipmaps are generated on the GPU from the uploaded level.
    glGenerateTextureMipmap(texture);
    glTextureParameteri(texture, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTextureParameteri(texture, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(texture, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTextureParameteri(texture, GL_TEXTURE_WRAP_T, GL_REPEAT);

    // CPU pixels are dropped at once: from here on the only copy is in VRAM.
    stbi_image_free(pixels);

    return static_cast<u32>(texture);
}

} // namespace apex::renderer
