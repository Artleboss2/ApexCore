// Headless asset pipeline check: decoders (PNG/TGA/QOI/WAV), animated glTF
// import, cooked products, incremental cache, manifest, hot reload and clear
// errors on corrupt files.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

#include "assets/cooked.h"
#include "assets/cooker.h"
#include "assets/gltf.h"
#include "assets/hot_reload.h"
#include "assets/image.h"
#include "assets/inflate.h"
#include "assets/io.h"
#include "assets/json.h"
#include "assets/wav.h"

using namespace apex;
using namespace apex::assets;

namespace {

int failures = 0;

void check(bool condition, const char *what)
{
    if (condition) {
        std::printf("ok    %s\n", what);
    } else {
        std::printf("FAIL  %s\n", what);
        ++failures;
    }
}

bool near(f32 a, f32 b, f32 epsilon = 1e-4f)
{
    return std::fabs(a - b) <= epsilon;
}

void appendU32LE(std::vector<u8> &out, u32 value)
{
    out.push_back(static_cast<u8>(value & 0xFFu));
    out.push_back(static_cast<u8>((value >> 8) & 0xFFu));
    out.push_back(static_cast<u8>((value >> 16) & 0xFFu));
    out.push_back(static_cast<u8>((value >> 24) & 0xFFu));
}

void appendU16LE(std::vector<u8> &out, u16 value)
{
    out.push_back(static_cast<u8>(value & 0xFFu));
    out.push_back(static_cast<u8>((value >> 8) & 0xFFu));
}

void appendU32BE(std::vector<u8> &out, u32 value)
{
    out.push_back(static_cast<u8>((value >> 24) & 0xFFu));
    out.push_back(static_cast<u8>((value >> 16) & 0xFFu));
    out.push_back(static_cast<u8>((value >> 8) & 0xFFu));
    out.push_back(static_cast<u8>(value & 0xFFu));
}

void appendF32LE(std::vector<u8> &out, f32 value)
{
    u32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    appendU32LE(out, bits);
}

void appendChunk(std::vector<u8> &png, const char type[4], const std::vector<u8> &data)
{
    appendU32BE(png, static_cast<u32>(data.size()));
    const std::size_t crcStart = png.size();
    png.insert(png.end(), type, type + 4);
    png.insert(png.end(), data.begin(), data.end());
    appendU32BE(png, crc32(png.data() + crcStart, 4u + data.size()));
}

std::vector<u8> makeStoredPng(u32 width, u32 height, u8 r, u8 g, u8 b, u8 a)
{
    std::vector<u8> raw;
    raw.reserve(static_cast<std::size_t>(height) * (1u + width * 4u));
    for (u32 y = 0; y < height; ++y) {
        raw.push_back(0);
        for (u32 x = 0; x < width; ++x) {
            raw.push_back(static_cast<u8>(r + x));
            raw.push_back(static_cast<u8>(g + y));
            raw.push_back(b);
            raw.push_back(a);
        }
    }
    std::vector<u8> z;
    z.push_back(0x78);
    z.push_back(0x01);
    std::size_t at = 0;
    do {
        const std::size_t chunk = std::min<std::size_t>(65535u, raw.size() - at);
        const bool finalBlock = at + chunk == raw.size();
        z.push_back(finalBlock ? 0x01 : 0x00);
        z.push_back(static_cast<u8>(chunk & 0xFFu));
        z.push_back(static_cast<u8>((chunk >> 8) & 0xFFu));
        const u16 nlen = static_cast<u16>(~chunk);
        z.push_back(static_cast<u8>(nlen & 0xFFu));
        z.push_back(static_cast<u8>((nlen >> 8) & 0xFFu));
        z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(at),
                 raw.begin() + static_cast<std::ptrdiff_t>(at + chunk));
        at += chunk;
    } while (at < raw.size());
    appendU32BE(z, adler32(raw.data(), raw.size()));

    std::vector<u8> png = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<u8> ihdr;
    appendU32BE(ihdr, width);
    appendU32BE(ihdr, height);
    ihdr.push_back(8);
    ihdr.push_back(6);
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);
    appendChunk(png, "IHDR", ihdr);
    appendChunk(png, "IDAT", z);
    appendChunk(png, "IEND", {});
    return png;
}

std::vector<u8> makeTga(u32 width, u32 height, const std::vector<u8> &rgba)
{
    std::vector<u8> out(18, 0);
    out[2] = 2; // uncompressed truecolor
    out[12] = static_cast<u8>(width & 0xFFu);
    out[13] = static_cast<u8>((width >> 8) & 0xFFu);
    out[14] = static_cast<u8>(height & 0xFFu);
    out[15] = static_cast<u8>((height >> 8) & 0xFFu);
    out[16] = 32;
    out[17] = 0x28; // top-left origin, 8 alpha bits
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const std::size_t at = (static_cast<std::size_t>(y) * width + x) * 4u;
            out.push_back(rgba[at + 2]);
            out.push_back(rgba[at + 1]);
            out.push_back(rgba[at]);
            out.push_back(rgba[at + 3]);
        }
    }
    return out;
}

std::vector<u8> makeTgaRle(u32 width, u32 height, const std::vector<u8> &rgba)
{
    std::vector<u8> out(18, 0);
    out[2] = 10; // RLE truecolor
    out[12] = static_cast<u8>(width & 0xFFu);
    out[13] = static_cast<u8>((width >> 8) & 0xFFu);
    out[14] = static_cast<u8>(height & 0xFFu);
    out[15] = static_cast<u8>((height >> 8) & 0xFFu);
    out[16] = 32;
    out[17] = 0x28;
    // First two pixels raw, last two pixels repeated.
    out.push_back(0x01);
    for (u32 i = 0; i < 2; ++i) {
        const std::size_t at = static_cast<std::size_t>(i) * 4u;
        out.push_back(rgba[at + 2]);
        out.push_back(rgba[at + 1]);
        out.push_back(rgba[at]);
        out.push_back(rgba[at + 3]);
    }
    out.push_back(0x81);
    const std::size_t last = (static_cast<std::size_t>(width) * height - 1u) * 4u;
    out.push_back(rgba[last + 2]);
    out.push_back(rgba[last + 1]);
    out.push_back(rgba[last]);
    out.push_back(rgba[last + 3]);
    return out;
}

std::vector<u8> makeQoiOps()
{
    // 4x1: RGB, DIFF, LUMA, INDEX(9) which points at the first pixel.
    std::vector<u8> out;
    out.insert(out.end(), {'q', 'o', 'i', 'f'});
    appendU32BE(out, 4);
    appendU32BE(out, 1);
    out.push_back(4);
    out.push_back(0);
    out.push_back(0xFE);
    out.push_back(10);
    out.push_back(20);
    out.push_back(30);
    out.push_back(0x76); // DIFF +1, -1, 0
    out.push_back(0xA2); // LUMA vg=2
    out.push_back(0x97); // dr_dg=+1, db_dg=-1
    out.push_back(0x09); // INDEX 9
    out.insert(out.end(), {0, 0, 0, 0, 0, 0, 0, 1});
    return out;
}

std::vector<u8> makeQoi(u32 width, u32 height, const std::vector<u8> &rgba)
{
    std::vector<u8> out;
    out.insert(out.end(), {'q', 'o', 'i', 'f'});
    appendU32BE(out, width);
    appendU32BE(out, height);
    out.push_back(4);
    out.push_back(0);
    for (std::size_t i = 0; i < rgba.size(); i += 4u) {
        out.push_back(0xFF);
        out.push_back(rgba[i]);
        out.push_back(rgba[i + 1u]);
        out.push_back(rgba[i + 2u]);
        out.push_back(rgba[i + 3u]);
    }
    out.insert(out.end(), {0, 0, 0, 0, 0, 0, 0, 1});
    return out;
}

std::vector<u8> makeWav()
{
    const u32 sampleRate = 48000;
    const u16 channels = 2;
    const u16 bits = 16;
    const u32 frames = 4;
    const std::int16_t samples[8] = {0, 16384, -16384, 32767, 8192, -8192, 0, -32768};
    const u32 dataSize = frames * channels * 2u;
    std::vector<u8> out;
    out.insert(out.end(), {'R', 'I', 'F', 'F'});
    appendU32LE(out, 36u + dataSize);
    out.insert(out.end(), {'W', 'A', 'V', 'E'});
    out.insert(out.end(), {'f', 'm', 't', ' '});
    appendU32LE(out, 16);
    appendU16LE(out, 1);
    appendU16LE(out, channels);
    appendU32LE(out, sampleRate);
    appendU32LE(out, sampleRate * channels * (bits / 8u));
    appendU16LE(out, static_cast<u16>(channels * (bits / 8u)));
    appendU16LE(out, bits);
    out.insert(out.end(), {'d', 'a', 't', 'a'});
    appendU32LE(out, dataSize);
    for (std::int16_t sample : samples) {
        appendU16LE(out, static_cast<u16>(sample));
    }
    return out;
}

const u8 kCompressedPng[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x08, 0x06, 0x00, 0x00, 0x00, 0xa9, 0xf1, 0x9e,
    0x7e, 0x00, 0x00, 0x00, 0x39, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x15, 0xc8, 0xa1, 0x01, 0x00,
    0x20, 0x0c, 0x04, 0x31, 0x34, 0xba, 0x33, 0xa1, 0x3b, 0xc4, 0x4f, 0x82, 0xee, 0x4c, 0xe8, 0x07,
    0x96, 0xe2, 0x88, 0x4c, 0xeb, 0x21, 0x8f, 0xd0, 0x9e, 0xa1, 0xb3, 0x42, 0xb7, 0xf5, 0x24, 0x92,
    0x48, 0x22, 0x7f, 0x14, 0x51, 0x44, 0x11, 0xf5, 0xc3, 0x84, 0x09, 0x13, 0xd6, 0x7d, 0xd3, 0x6d,
    0x1f, 0xf9, 0x7f, 0xb9, 0x2f, 0xf4, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42,
    0x60, 0x82};

std::vector<u8> makeModelBuffer()
{
    std::vector<u8> buffer;
    const f32 positions[9] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    const f32 uvs[6] = {0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f};
    const u16 indices[3] = {0, 1, 2};
    const f32 times[2] = {0.0f, 1.0f};
    const f32 rotations[8] = {0.0f, 0.0f, 0.0f, 1.0f,
                              0.0f, 0.38268343f, 0.0f, 0.92387953f};
    for (f32 value : positions) appendF32LE(buffer, value);
    for (f32 value : uvs) appendF32LE(buffer, value);
    for (u16 value : indices) appendU16LE(buffer, value);
    buffer.push_back(0);
    buffer.push_back(0);
    for (f32 value : times) appendF32LE(buffer, value);
    for (f32 value : rotations) appendF32LE(buffer, value);
    return buffer;
}

const char *kModelGltf = R"JSON({
  "asset": {"version": "2.0"},
  "buffers": [{"uri": "model.bin", "byteLength": 108}],
  "bufferViews": [
    {"buffer": 0, "byteOffset": 0, "byteLength": 36},
    {"buffer": 0, "byteOffset": 36, "byteLength": 24},
    {"buffer": 0, "byteOffset": 60, "byteLength": 6},
    {"buffer": 0, "byteOffset": 68, "byteLength": 8},
    {"buffer": 0, "byteOffset": 76, "byteLength": 32}
  ],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3"},
    {"bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC2"},
    {"bufferView": 2, "componentType": 5123, "count": 3, "type": "SCALAR"},
    {"bufferView": 3, "componentType": 5126, "count": 2, "type": "SCALAR"},
    {"bufferView": 4, "componentType": 5126, "count": 2, "type": "VEC4"}
  ],
  "images": [{"uri": "tex.png"}],
  "textures": [{"source": 0}],
  "materials": [{
    "name": "Mat",
    "pbrMetallicRoughness": {
      "baseColorFactor": [0.8, 0.4, 0.2, 1.0],
      "metallicFactor": 0.25,
      "roughnessFactor": 0.75,
      "baseColorTexture": {"index": 0}
    }
  }],
  "meshes": [{
    "name": "Tri",
    "primitives": [{
      "attributes": {"POSITION": 0, "TEXCOORD_0": 1},
      "indices": 2,
      "material": 0
    }]
  }],
  "nodes": [
    {"name": "Root", "children": [1]},
    {"name": "Arm", "mesh": 0, "translation": [1.0, 2.0, 3.0]}
  ],
  "scenes": [{"nodes": [0]}],
  "animations": [{
    "name": "Spin",
    "channels": [{"sampler": 0, "target": {"node": 1, "path": "rotation"}}],
    "samplers": [{"input": 3, "output": 4, "interpolation": "LINEAR"}]
  }]
})JSON";

void writeBytes(const std::string &path, const std::vector<u8> &bytes)
{
    AssetError error;
    if (!writeFile(path.c_str(), bytes.data(), bytes.size(), &error)) {
        std::printf("FAIL  write %s: %s\n", path.c_str(), error.message);
        ++failures;
    }
}

void writeText(const std::string &path, const char *text)
{
    const std::string value = text;
    writeBytes(path, std::vector<u8>(value.begin(), value.end()));
}

void removeDir(const char *dir) noexcept
{
#ifdef _WIN32
    (void)_rmdir(dir);
#else
    (void)rmdir(dir);
#endif
}

void cleanRoot(const char *root) noexcept
{
    std::vector<std::string> files;
    if (listFilesRecursive(root, files)) {
        for (const std::string &path : files) {
            std::remove(path.c_str());
        }
    }
    removeDir((std::string(root) + "/assets").c_str());
    removeDir((std::string(root) + "/cache").c_str());
    removeDir((std::string(root) + "/bad_assets").c_str());
    removeDir((std::string(root) + "/strict_cache").c_str());
    removeDir((std::string(root) + "/lenient_cache").c_str());
    removeDir(root);
}

struct ReloadCapture {
    u32 count = 0;
    std::string lastSource;
    std::string lastProduct;
};

void onReload(void *user, const char *source, const char *product)
{
    ReloadCapture *capture = static_cast<ReloadCapture *>(user);
    ++capture->count;
    capture->lastSource = source;
    capture->lastProduct = product;
}

void testDecoders()
{
    // PNG compressed stream (zlib, fixed/dynamic Huffman)
    Image png;
    AssetError error;
    check(decodePng(kCompressedPng, sizeof(kCompressedPng), png, &error, "compressed.png"),
          "png: compressed image decodes");
    check(png.valid() && png.width == 4 && png.height == 4, "png: correct dimensions");
    check(png.valid() && png.pixels[0] == 10 && png.pixels[1] == 20 && png.pixels[2] == 100 &&
              png.pixels[3] == 200,
          "png: first pixel is RGBA8 top-left");
    check(png.valid() && png.pixels[(2 * 4 + 3) * 4 + 0] == 190 &&
              png.pixels[(2 * 4 + 3) * 4 + 1] == 140 &&
              png.pixels[(2 * 4 + 3) * 4 + 3] == 203,
          "png: bottom-right pixel has expected channels");

    Image stored;
    const std::vector<u8> storedPng = makeStoredPng(3, 2, 40, 80, 120, 220);
    check(decodePng(storedPng.data(), storedPng.size(), stored, &error, "stored.png"),
          "png: stored-block image decodes");
    check(stored.valid() && stored.width == 3 && stored.height == 2 &&
              stored.pixels[0] == 40 && stored.pixels[1] == 80 &&
              stored.pixels[2] == 120 && stored.pixels[3] == 220,
          "png: stored pixel decodes");

    // TGA 32-bit top-left
    const std::vector<u8> pixels = {255, 0, 0, 255, 0, 255, 0, 128,
                                    0, 0, 255, 255, 255, 255, 255, 0};
    const std::vector<u8> tga = makeTga(2, 2, pixels);
    Image tgaImage;
    check(decodeTga(tga.data(), tga.size(), tgaImage, &error, "test.tga"),
          "tga: uncompressed truecolor decodes");
    check(tgaImage.valid() && tgaImage.width == 2 && tgaImage.height == 2 &&
              tgaImage.pixels[0] == 255 && tgaImage.pixels[1] == 0 &&
              tgaImage.pixels[2] == 0 && tgaImage.pixels[3] == 255 &&
              tgaImage.pixels[4] == 0 && tgaImage.pixels[5] == 255 &&
              tgaImage.pixels[6] == 0 && tgaImage.pixels[7] == 128,
          "tga: pixels keep top-left order and alpha");
    const std::vector<u8> tgaRle = makeTgaRle(2, 2, pixels);
    Image tgaRleImage;
    check(decodeTga(tgaRle.data(), tgaRle.size(), tgaRleImage, &error, "rle.tga") &&
              tgaRleImage.valid() && tgaRleImage.pixels[0] == 255 &&
              tgaRleImage.pixels[1] == 0 && tgaRleImage.pixels[4] == 0 &&
              tgaRleImage.pixels[5] == 255 && tgaRleImage.pixels[8] == 255 &&
              tgaRleImage.pixels[10] == 255 && tgaRleImage.pixels[11] == 0 &&
              tgaRleImage.pixels[12] == 255 && tgaRleImage.pixels[15] == 0,
          "tga: RLE raw and repeated packets decode");

    // QOI
    const std::vector<u8> qoi = makeQoi(2, 2, pixels);
    Image qoiImage;
    check(decodeQoi(qoi.data(), qoi.size(), qoiImage, &error, "test.qoi"),
          "qoi: image decodes");
    check(qoiImage.valid() && qoiImage.width == 2 && qoiImage.height == 2 &&
              qoiImage.pixels[8] == 0 && qoiImage.pixels[9] == 0 &&
              qoiImage.pixels[10] == 255 && qoiImage.pixels[11] == 255 &&
              qoiImage.pixels[12] == 255 && qoiImage.pixels[15] == 0,
          "qoi: RGBA pixels decode");
    const std::vector<u8> qoiOps = makeQoiOps();
    Image qoiOpsImage;
    check(decodeQoi(qoiOps.data(), qoiOps.size(), qoiOpsImage, &error, "ops.qoi") &&
              qoiOpsImage.valid() && qoiOpsImage.width == 4 && qoiOpsImage.height == 1 &&
              qoiOpsImage.pixels[0] == 10 && qoiOpsImage.pixels[1] == 20 &&
              qoiOpsImage.pixels[2] == 30 && qoiOpsImage.pixels[3] == 255 &&
              qoiOpsImage.pixels[4] == 11 && qoiOpsImage.pixels[5] == 19 &&
              qoiOpsImage.pixels[8] == 14 && qoiOpsImage.pixels[9] == 21 &&
              qoiOpsImage.pixels[10] == 31 && qoiOpsImage.pixels[12] == 10 &&
              qoiOpsImage.pixels[13] == 20 && qoiOpsImage.pixels[14] == 30,
          "qoi: RGB, DIFF, LUMA and INDEX ops decode");

    // WAV
    const std::vector<u8> wav = makeWav();
    AudioData audio;
    check(decodeWav(wav.data(), wav.size(), audio, &error, "test.wav"),
          "wav: PCM16 stereo decodes");
    check(audio.valid() && audio.sampleRate == 48000 && audio.channels == 2 &&
              audio.frames == 4 && audio.samples.size() == 8,
          "wav: format and frame count");
    check(audio.valid() && near(audio.samples[0], 0.0f) &&
              near(audio.samples[1], 0.5f, 1e-3f) &&
              near(audio.samples[2], -0.5f, 1e-3f) &&
              near(audio.samples[3], 0.99997f, 1e-3f),
          "wav: samples convert to floats");

    // Corrupt inputs give clear errors, never a crash.
    Image bad;
    check(!decodePng(reinterpret_cast<const u8 *>("not a png"), 9, bad, &error, "bad.png") &&
              error.code != AssetErrorCode::None && error.message[0] != '\0',
          "png: corrupt file gives a clear error");
    const std::vector<u8> truncated(kCompressedPng, kCompressedPng + 40);
    check(!decodeImage(truncated.data(), truncated.size(), bad, &error, "trunc.png") &&
              error.code != AssetErrorCode::None && error.message[0] != '\0',
          "image: truncated file gives a clear error");
    check(!decodeWav(reinterpret_cast<const u8 *>("RIFF\x04\0\0\0WAVE"), 12, audio, &error,
                     "bad.wav") &&
              error.code != AssetErrorCode::None && error.message[0] != '\0',
          "wav: corrupt file gives a clear error");

    JsonValue json;
    const char *badJson = "{\n  \"asset\": {\"version\": \"2.0\"},\n  \"meshes\": [\n}";
    check(!parseJson(badJson, std::strlen(badJson), json, &error, "bad.gltf") &&
              error.line > 0 && error.column > 0 && error.message[0] != '\0',
          "json: syntax error reports line and column");
}

void testPipeline()
{
    const char *root = "apex_asset_check";
    cleanRoot(root);
    const std::string assetsDir = std::string(root) + "/assets";
    const std::string cacheDir = std::string(root) + "/cache";
    const std::string badDir = std::string(root) + "/bad_assets";
    const std::string strictCache = std::string(root) + "/strict_cache";
    (void)makeDirectories(assetsDir.c_str());
    (void)makeDirectories(badDir.c_str());

    // Valid sources
    writeBytes(assetsDir + "/tex.png",
               std::vector<u8>(kCompressedPng, kCompressedPng + sizeof(kCompressedPng)));
    writeBytes(assetsDir + "/model.bin", makeModelBuffer());
    writeText(assetsDir + "/model.gltf", kModelGltf);
    writeBytes(assetsDir + "/sound.wav", makeWav());
    writeBytes(assetsDir + "/icon_tga.tga", makeTga(2, 2, {255, 0, 0, 255, 0, 255, 0, 255,
                                                            0, 0, 255, 255, 255, 255, 255, 255}));
    writeBytes(assetsDir + "/icon_qoi.qoi", makeQoi(2, 2, {255, 0, 0, 255, 0, 255, 0, 255,
                                                            0, 0, 255, 255, 255, 255, 255, 255}));

    CookOptions options;
    options.cacheDir = cacheDir;
    Cooker cooker;
    check(cooker.init(assetsDir.c_str(), options), "cooker: init");

    CookReport first = cooker.cookDirectory(assetsDir.c_str());
    check(first.total == 5 && first.cooked == 5 && first.failed == 0 && first.skipped == 0,
          "cook: all five valid assets cooked");
    check(fileExists((cacheDir + "/tex.apxt").c_str()) &&
              fileExists((cacheDir + "/model.apxb").c_str()) &&
              fileExists((cacheDir + "/sound.apxa").c_str()) &&
              fileExists((cacheDir + "/icon_tga.apxt").c_str()) &&
              fileExists((cacheDir + "/icon_qoi.apxt").c_str()),
          "cook: products written with versioned extensions");
    check(fileExists(cooker.manifestPath().c_str()) && cooker.manifestEntries() == 5,
          "cook: manifest lists all five assets");

    CookReport second = cooker.cookDirectory(assetsDir.c_str());
    check(second.cooked == 0 && second.skipped == 5 && second.failed == 0,
          "cache: unchanged sources are skipped");

    // Cooked texture
    TextureData texture;
    AssetError error;
    check(loadCookedTexture((cacheDir + "/tex.apxt").c_str(), texture, &error),
          "texture: cooked product loads");
    check(texture.valid() && texture.width() == 4 && texture.height() == 4 &&
              texture.mips.size() == 3 && texture.mips[0].width == 4 &&
              texture.mips[1].width == 2 && texture.mips[2].width == 1 &&
              texture.mips[2].height == 1,
          "texture: mip chain goes from 4x4 to 1x1");
    check(texture.mips[0].pixels[0] == 10 && texture.mips[0].pixels[1] == 20 &&
              texture.mips[0].pixels[2] == 100 && texture.mips[0].pixels[3] == 200,
          "texture: base pixels survive the round-trip");

    // Cooked audio
    AudioData cookedAudio;
    check(loadCookedAudio((cacheDir + "/sound.apxa").c_str(), cookedAudio, &error),
          "audio: cooked product loads");
    check(cookedAudio.valid() && cookedAudio.sampleRate == 48000 &&
              cookedAudio.channels == 2 && cookedAudio.frames == 4 &&
              near(cookedAudio.samples[1], 0.5f, 1e-3f),
          "audio: samples and format survive the round-trip");

    // Cooked model
    ModelData model;
    check(loadCookedModel((cacheDir + "/model.apxb").c_str(), model, &error),
          "gltf: cooked animated model loads");
    check(model.meshes.size() == 1 && model.meshes[0].primitives.size() == 1,
          "gltf: mesh and primitive imported");
    const MeshPrimitive &primitive = model.meshes[0].primitives[0];
    check(primitive.vertices.size() == 3 && primitive.indices.size() == 3 &&
              primitive.material == 0,
          "gltf: vertices, indices and material assigned");
    check(primitive.vertices.size() == 3 &&
              near(length(primitive.vertices[0].normal), 1.0f, 1e-3f) &&
              near(length(primitive.vertices[0].tangent), 1.0f, 1e-3f) &&
              near(primitive.vertices[0].normal.z, 1.0f, 1e-3f) &&
              near(primitive.vertices[0].tangent.x, 1.0f, 1e-3f) &&
              near(primitive.vertices[0].tangentSign, 1.0f, 1e-3f),
          "gltf: normals and tangents generated");
    check(model.materials.size() == 1 && near(model.materials[0].baseColor.x, 0.8f) &&
              near(model.materials[0].metallic, 0.25f) &&
              near(model.materials[0].roughness, 0.75f) &&
              model.materials[0].baseColorTexture == 0,
          "gltf: PBR material and texture reference imported");
    check(model.textures.size() == 1 && model.textures[0].mips.size() == 3,
          "gltf: embedded texture cooked with mipmaps");
    check(model.nodes.size() == 2 && model.nodes[1].parent == 0 &&
              model.nodes[0].children.size() == 1 && model.nodes[1].mesh == 0 &&
              near(model.nodes[1].local.position.x, 1.0f) &&
              near(model.nodes[1].local.position.y, 2.0f) &&
              near(model.nodes[1].local.position.z, 3.0f),
          "gltf: node hierarchy and local transform imported");
    check(model.animations.size() == 1 && model.animations[0].channels.size() == 1 &&
              model.animations[0].channels[0].times.size() == 2 &&
              model.animations[0].channels[0].values.size() == 8 &&
              model.animations[0].channels[0].node == 1 &&
              model.animations[0].channels[0].path == AnimationChannel::Path::Rotation &&
              near(model.animations[0].channels[0].times[1], 1.0f) &&
              near(model.animations[0].channels[0].values[5], 0.38268343f, 1e-4f),
          "gltf: animation clip with rotation keys imported");
    check(model.sceneRoots.size() == 1 && model.sceneRoots[0] == 0,
          "gltf: scene root imported");

    // Cooked model v4: vertex-clustering LODs are generated and round-trip
    // through the binary product with the same triangle counts.
    {
        ModelData lodModel;
        Mesh lodMesh;
        std::snprintf(lodMesh.name, sizeof(lodMesh.name), "LodGrid");
        MeshPrimitive grid;
        constexpr u32 kSide = 12u;
        for (u32 z = 0u; z <= kSide; ++z) {
            for (u32 x = 0u; x <= kSide; ++x) {
                MeshVertex v;
                const f32 fx = static_cast<f32>(x) / static_cast<f32>(kSide) - 0.5f;
                const f32 fz = static_cast<f32>(z) / static_cast<f32>(kSide) - 0.5f;
                v.position = Vec3(fx, std::sin(fx * 6.0f) * 0.16f, fz);
                v.uv = Vec2(static_cast<f32>(x) / static_cast<f32>(kSide),
                            static_cast<f32>(z) / static_cast<f32>(kSide));
                grid.vertices.push_back(v);
            }
        }
        for (u32 z = 0u; z < kSide; ++z) {
            for (u32 x = 0u; x < kSide; ++x) {
                const u32 a = z * (kSide + 1u) + x;
                const u32 b = a + kSide + 1u;
                grid.indices.insert(grid.indices.end(), {a, b, a + 1u, a + 1u, b, b + 1u});
            }
        }
        computeNormalsAndTangents(grid);
        const u32 baseTriangles = static_cast<u32>(grid.indices.size() / 3u);
        lodMesh.primitives.push_back(std::move(grid));
        lodModel.meshes.push_back(std::move(lodMesh));
        generateModelLods(lodModel);
        const MeshPrimitive &lodPrimitive = lodModel.meshes[0].primitives[0];
        check(!lodPrimitive.lods.empty() &&
                  lodPrimitive.lods[0].indices.size() / 3u < baseTriangles &&
                  lodPrimitive.lods[0].indices.size() >= 24u,
              "cook: vertex clustering builds a smaller LOD 1");
        const u32 lodTriangles = static_cast<u32>(lodPrimitive.lods[0].indices.size() / 3u);
        const std::string lodPath = cacheDir + "/lod.apxb";
        check(saveCookedModel(lodModel, lodPath.c_str(), &error),
              "cook: v4 model with LODs writes");
        ModelData lodLoaded;
        check(loadCookedModel(lodPath.c_str(), lodLoaded, &error) &&
                  lodLoaded.meshes.size() == 1u &&
                  lodLoaded.meshes[0].primitives.size() == 1u &&
                  lodLoaded.meshes[0].primitives[0].lods.size() ==
                      lodPrimitive.lods.size() &&
                  lodLoaded.meshes[0].primitives[0].lods[0].indices.size() / 3u ==
                      lodTriangles,
              "cook: v4 LOD chain survives the binary round-trip");
    }

    // Incremental: changing the shared texture recooks the texture and the
    // model that depends on it, while the other assets stay cached.
    const std::string modelPath = cacheDir + "/model.apxb";
    const std::string texturePath = cacheDir + "/tex.apxt";
    const u64 oldModelHash = hashFile(modelPath.c_str());
    const u64 oldTextureHash = hashFile(texturePath.c_str());
    writeBytes(assetsDir + "/tex.png", makeStoredPng(4, 4, 200, 30, 10, 255));
    CookReport third = cooker.cookDirectory(assetsDir.c_str());
    check(third.cooked == 2 && third.skipped == 3 && third.failed == 0,
          "cache: shared texture change recooks texture and dependent model");
    check(hashFile(texturePath.c_str()) != oldTextureHash &&
              hashFile(modelPath.c_str()) != oldModelHash,
          "cache: products change after a dependency edit");
    TextureData changedTexture;
    check(loadCookedTexture(texturePath.c_str(), changedTexture, &error) &&
              changedTexture.mips[0].pixels[0] == 200 &&
              changedTexture.mips[0].pixels[1] == 30,
          "texture: recooked product has the new pixels");

    // Hot reload: edit the source, poll, callback fires and product refreshes.
    HotReloader reloader;
    CookOptions reloadOptions = options;
    check(reloader.init(assetsDir.c_str(), reloadOptions), "reload: watcher init");
    reloader.setInterval(0.0f);
    ReloadCapture capture;
    reloader.setCallback(onReload, &capture);
    writeBytes(assetsDir + "/tex.png", makeStoredPng(4, 4, 10, 240, 90, 255));
    const u32 reloaded = reloader.poll();
    check(reloaded >= 2 && capture.count == reloaded && reloader.reloadCount() == reloaded,
          "reload: changed texture and dependent model trigger callbacks");
    TextureData hotTexture;
    check(loadCookedTexture(texturePath.c_str(), hotTexture, &error) &&
              hotTexture.mips[0].pixels[0] == 10 && hotTexture.mips[0].pixels[1] == 240 &&
              hotTexture.mips[0].pixels[2] == 90,
          "reload: runtime product contains the edited texture");
    check(reloader.poll() == 0, "reload: no change gives no callback");

    // Corrupt files: clear errors, strict fails, non-strict writes placeholder.
    writeBytes(badDir + "/corrupt.png", std::vector<u8>{'n', 'o', 't', 'p', 'n', 'g'});
    writeText(badDir + "/bad.gltf", "{\n \"asset\": {\"version\": \"2.0\"},\n \"meshes\": [\n}");
    CookOptions strictOptions;
    strictOptions.cacheDir = strictCache;
    strictOptions.strict = true;
    Cooker strictCooker;
    check(strictCooker.init(badDir.c_str(), strictOptions), "error: strict cooker init");
    CookFileResult badResult;
    check(!strictCooker.cookFile((badDir + "/corrupt.png").c_str(), badResult) &&
              badResult.error.code != AssetErrorCode::None &&
              badResult.error.message[0] != '\0' && !badResult.placeholder &&
              !fileExists(badResult.product.c_str()),
          "error: strict mode rejects a corrupt PNG without a placeholder");
    check(!strictCooker.cookFile((badDir + "/bad.gltf").c_str(), badResult) &&
              badResult.error.line > 0 && badResult.error.column > 0 &&
              badResult.error.message[0] != '\0',
          "error: corrupt glTF reports line and column");

    CookOptions lenientOptions;
    lenientOptions.cacheDir = std::string(root) + "/lenient_cache";
    Cooker lenientCooker;
    check(lenientCooker.init(badDir.c_str(), lenientOptions), "error: lenient cooker init");
    CookFileResult placeholderResult;
    check(!lenientCooker.cookFile((badDir + "/corrupt.png").c_str(), placeholderResult) &&
              placeholderResult.placeholder && fileExists(placeholderResult.product.c_str()),
          "error: non-strict mode writes a placeholder for a corrupt PNG");
    TextureData placeholder;
    check(loadCookedTexture(placeholderResult.product.c_str(), placeholder, &error) &&
              placeholder.valid() && placeholder.mips[0].pixels[0] == 255 &&
              placeholder.mips[0].pixels[1] == 0 && placeholder.mips[0].pixels[2] == 255,
          "error: placeholder is a valid 1x1 magenta texture");

    cleanRoot(root);
    removeDir((std::string(root) + "/lenient_cache").c_str());
}

} // namespace

int main()
{
    testDecoders();
    testPipeline();
    if (failures > 0) {
        std::printf("ApexAssetCheck: %d rule(s) failed\n", failures);
        return 1;
    }
    std::printf("ApexAssetCheck: decoders, gltf, cooker, cache, hot reload, errors: all rules ok\n");
    return 0;
}
