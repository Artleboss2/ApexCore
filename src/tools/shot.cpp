// apex shot: capture a BMP or PNG frame from a project's built game or from a
// scene file rendered by the built-in scene player.

#include "tools/commands.h"
#include "tools/cli.h"
#include "tools/project.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include "apex/Renderbud.h"

namespace apex::tools {

void printShotUsage()
{
    std::printf(
        "usage: apex shot [project] <output.bmp|output.png> [--frames N] [--width W]\n"
        "                  [--height H] [--json]\n"
        "       apex shot --scene <scene.apex> <output.bmp|output.png> [options]\n"
        "       apex shot <scene.apex> <output.bmp|output.png> [options]\n"
        "\n"
        "  project          project directory (default: current directory)\n"
        "  --scene file     render a scene with the built-in scene player\n"
        "  --frames N       frames to render before the capture (default: 30)\n"
        "  --width W        internal render width (1..1920)\n"
        "  --height H       internal render height (1..1080)\n"
        "  --json           print a machine-readable report\n");
}

namespace {

struct EnvRestore {
    std::string name;
    bool had = false;
    std::string value;
    explicit EnvRestore(const char *envName) : name(envName)
    {
        const char *current = std::getenv(envName);
        if (current != nullptr) {
            had = true;
            value = current;
        }
    }
    ~EnvRestore()
    {
        if (had) {
            (void)setEnvValue(name.c_str(), value.c_str());
        } else {
            unsetEnvValue(name.c_str());
        }
    }
    EnvRestore(const EnvRestore &) = delete;
    EnvRestore &operator=(const EnvRestore &) = delete;
};

std::string lowerExtension(const std::string &path)
{
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string::npos) {
        return std::string();
    }
    std::string extension = path.substr(dot);
    for (char &c : extension) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return extension;
}

unsigned readLe16(const std::vector<unsigned char> &bytes, std::size_t offset)
{
    return static_cast<unsigned>(bytes[offset]) |
           (static_cast<unsigned>(bytes[offset + 1u]) << 8u);
}

unsigned long readLe32(const std::vector<unsigned char> &bytes, std::size_t offset)
{
    return static_cast<unsigned long>(bytes[offset]) |
           (static_cast<unsigned long>(bytes[offset + 1u]) << 8u) |
           (static_cast<unsigned long>(bytes[offset + 2u]) << 16u) |
           (static_cast<unsigned long>(bytes[offset + 3u]) << 24u);
}

bool readBmp24(const std::string &path, int &width, int &height, std::vector<unsigned char> &rgb,
               std::string &error)
{
    std::vector<unsigned char> bytes;
    if (!readFileBytes(path, bytes)) {
        error = "image BMP illisible: " + path;
        return false;
    }
    if (bytes.size() < 54u || bytes[0] != 'B' || bytes[1] != 'M') {
        error = "en-tete BMP invalide: " + path;
        return false;
    }
    const unsigned long offset = readLe32(bytes, 10u);
    const long rawWidth = static_cast<long>(static_cast<std::int32_t>(readLe32(bytes, 18u)));
    const long rawHeight = static_cast<long>(static_cast<std::int32_t>(readLe32(bytes, 22u)));
    const unsigned bitCount = readLe16(bytes, 28u);
    const unsigned long compression = readLe32(bytes, 30u);
    if (rawWidth <= 0 || rawHeight == 0 || bitCount != 24u || compression != 0u ||
        offset >= bytes.size()) {
        error = "BMP non supporte (24 bits non compresse attendu): " + path;
        return false;
    }
    const int w = static_cast<int>(rawWidth);
    const bool topDown = rawHeight < 0;
    const int h = static_cast<int>(topDown ? -rawHeight : rawHeight);
    if (w > 8192 || h > 8192) {
        error = "BMP trop grand: " + path;
        return false;
    }
    const std::size_t stride = ((static_cast<std::size_t>(w) * 3u + 3u) / 4u) * 4u;
    if (offset + stride * static_cast<std::size_t>(h) > bytes.size()) {
        error = "BMP tronque: " + path;
        return false;
    }
    rgb.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 3u);
    for (int y = 0; y < h; ++y) {
        const int sourceY = topDown ? y : (h - 1 - y);
        const unsigned char *row = bytes.data() + offset + stride * static_cast<std::size_t>(sourceY);
        unsigned char *out = rgb.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w) * 3u;
        for (int x = 0; x < w; ++x) {
            out[x * 3 + 0] = row[x * 3 + 2];
            out[x * 3 + 1] = row[x * 3 + 1];
            out[x * 3 + 2] = row[x * 3 + 0];
        }
    }
    width = w;
    height = h;
    return true;
}

unsigned crc32Update(unsigned crc, const unsigned char *data, std::size_t size)
{
    crc = ~crc;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1u) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

unsigned adler32(const unsigned char *data, std::size_t size)
{
    unsigned a = 1u;
    unsigned b = 0u;
    for (std::size_t i = 0; i < size; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16u) | a;
}

void appendBe32(std::vector<unsigned char> &out, unsigned value)
{
    out.push_back(static_cast<unsigned char>((value >> 24u) & 0xFFu));
    out.push_back(static_cast<unsigned char>((value >> 16u) & 0xFFu));
    out.push_back(static_cast<unsigned char>((value >> 8u) & 0xFFu));
    out.push_back(static_cast<unsigned char>(value & 0xFFu));
}

void appendChunk(std::vector<unsigned char> &out, const char type[4],
                 const std::vector<unsigned char> &data)
{
    appendBe32(out, static_cast<unsigned>(data.size()));
    const std::size_t typeStart = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    const unsigned crc = crc32Update(0u, out.data() + typeStart, 4u + data.size());
    appendBe32(out, crc);
}

bool writePngFromBmp(const std::string &bmpPath, const std::string &pngPath, int &width,
                     int &height, std::string &error)
{
    std::vector<unsigned char> rgb;
    if (!readBmp24(bmpPath, width, height, rgb, error)) {
        return false;
    }
    std::vector<unsigned char> raw;
    raw.reserve(static_cast<std::size_t>(height) * (1u + static_cast<std::size_t>(width) * 3u));
    for (int y = 0; y < height; ++y) {
        raw.push_back(0u); // filter type 0: None
        const unsigned char *row =
            rgb.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width) * 3u;
        raw.insert(raw.end(), row, row + static_cast<std::size_t>(width) * 3u);
    }
    std::vector<unsigned char> zlib;
    zlib.reserve(raw.size() + raw.size() / 65535u * 5u + 16u);
    zlib.push_back(0x78u);
    zlib.push_back(0x01u);
    std::size_t position = 0;
    do {
        const std::size_t chunk = std::min<std::size_t>(65535u, raw.size() - position);
        const bool finalBlock = position + chunk >= raw.size();
        zlib.push_back(finalBlock ? 1u : 0u); // BFINAL | BTYPE=00 (stored)
        const unsigned length = static_cast<unsigned>(chunk);
        zlib.push_back(static_cast<unsigned char>(length & 0xFFu));
        zlib.push_back(static_cast<unsigned char>((length >> 8u) & 0xFFu));
        const unsigned inverse = ~length & 0xFFFFu;
        zlib.push_back(static_cast<unsigned char>(inverse & 0xFFu));
        zlib.push_back(static_cast<unsigned char>((inverse >> 8u) & 0xFFu));
        zlib.insert(zlib.end(), raw.begin() + static_cast<std::ptrdiff_t>(position),
                    raw.begin() + static_cast<std::ptrdiff_t>(position + chunk));
        position += chunk;
    } while (position < raw.size());
    appendBe32(zlib, adler32(raw.data(), raw.size()));

    std::vector<unsigned char> png;
    const unsigned char signature[8] = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    png.insert(png.end(), signature, signature + 8);
    std::vector<unsigned char> ihdr;
    appendBe32(ihdr, static_cast<unsigned>(width));
    appendBe32(ihdr, static_cast<unsigned>(height));
    ihdr.push_back(8u); // bit depth
    ihdr.push_back(2u); // colour type RGB
    ihdr.push_back(0u); // compression
    ihdr.push_back(0u); // filter
    ihdr.push_back(0u); // interlace
    appendChunk(png, "IHDR", ihdr);
    appendChunk(png, "IDAT", zlib);
    appendChunk(png, "IEND", std::vector<unsigned char>());
    if (!writeFileBytes(pngPath, png.data(), png.size())) {
        error = "ecriture PNG impossible: " + pngPath;
        return false;
    }
    return true;
}

class StdoutToStderr {
public:
    StdoutToStderr()
    {
        std::fflush(stdout);
#if defined(_WIN32)
        saved_ = _dup(_fileno(stdout));
        if (saved_ >= 0) {
            (void)_dup2(_fileno(stderr), _fileno(stdout));
        }
#else
        saved_ = dup(fileno(stdout));
        if (saved_ >= 0) {
            (void)dup2(fileno(stderr), fileno(stdout));
        }
#endif
    }
    ~StdoutToStderr()
    {
        std::fflush(stdout);
#if defined(_WIN32)
        if (saved_ >= 0) {
            (void)_dup2(saved_, _fileno(stdout));
            _close(saved_);
        }
#else
        if (saved_ >= 0) {
            (void)dup2(saved_, fileno(stdout));
            close(saved_);
        }
#endif
    }
    StdoutToStderr(const StdoutToStderr &) = delete;
    StdoutToStderr &operator=(const StdoutToStderr &) = delete;

private:
    int saved_ = -1;
};

class ScenePlayer final : public apex::Game {
public:
    explicit ScenePlayer(std::string scenePath) : scenePath_(std::move(scenePath)) {}

    void onStart(apex::Engine &engine) noexcept override
    {
        engine.setClearColor(apex::Vec3(0.11f, 0.12f, 0.16f));
        engine.camera().setPerspective(45.0f);
        engine.camera().lookFrom(apex::Vec3(0.0f, 9.0f, 18.0f), apex::Vec3(0.0f, 1.5f, -2.0f));
        apex::scene::SceneInfo info;
        apex::scene::SceneError error;
        if (!apex::scene::loadScene(engine.world(), scenePath_.c_str(), &info, &error)) {
            failed = true;
            message = "scene invalide";
            if (error.line > 0u) {
                message += " ligne " + std::to_string(error.line);
            }
            if (error.message[0] != '\0') {
                message += ": ";
                message += error.message;
            }
            engine.quit();
        }
    }
    void onFixedUpdate(apex::Engine &, apex::f32) noexcept override {}

    bool failed = false;
    std::string message;

private:
    std::string scenePath_;
};

bool convertIfNeeded(const std::string &bmpPath, const std::string &outputPath,
                     const std::string &format, int &width, int &height, std::string &error)
{
    if (format == "png") {
        if (!writePngFromBmp(bmpPath, outputPath, width, height, error)) {
            return false;
        }
        removePath(bmpPath);
        return true;
    }
    if (bmpPath != outputPath) {
        std::vector<unsigned char> bmpBytes;
        if (!readFileBytes(bmpPath, bmpBytes) ||
            !writeFileBytes(outputPath, bmpBytes.data(), bmpBytes.size())) {
            error = "copie BMP impossible: " + outputPath;
            return false;
        }
        removePath(bmpPath);
    }
    std::vector<unsigned char> dummy;
    return readBmp24(outputPath, width, height, dummy, error);
}

bool findProjectExecutable(const ProjectInfo &info, const std::string &buildDir, std::string &out)
{
    const std::vector<std::string> candidates = {
        projectExecutable(info, buildDir),
        projectExecutable(info, joinPath(buildDir, "Release")),
        projectExecutable(info, joinPath(buildDir, "Debug")),
    };
    for (const std::string &candidate : candidates) {
        if (fileExists(candidate)) {
            out = candidate;
            return true;
        }
    }
    return false;
}

} // namespace

int runShot(const std::vector<std::string> &args)
{
    const std::vector<OptionSpec> specs = {
        {"--scene", 0, true}, {"--frames", 0, true}, {"--width", 0, true},
        {"--height", 0, true},
    };
    ParsedArgs parsed;
    std::string parseError;
    if (!parseArgs(args, specs, parsed, parseError)) {
        return failCommand("shot", parsed.json, kExitUsage, parseError);
    }
    if (parsed.help) {
        printShotUsage();
        return kExitOk;
    }
    double framesValue = 30.0;
    if (parsed.has("--frames")) {
        const std::string framesText = parsed.value("--frames");
        const char *start = framesText.c_str();
        char *end = nullptr;
        framesValue = std::strtod(start, &end);
        if (end == start || framesValue < 1.0 || framesValue > 100000.0) {
            return failCommand("shot", parsed.json, kExitUsage,
                               "--frames attend un entier entre 1 et 100000");
        }
    }
    const int frames = static_cast<int>(framesValue);
    int width = 0;
    int height = 0;
    if (parsed.has("--width")) {
        const std::string widthText = parsed.value("--width");
        const char *start = widthText.c_str();
        char *end = nullptr;
        const long value = std::strtol(start, &end, 10);
        if (end == start || value < 1 || value > 1920) {
            return failCommand("shot", parsed.json, kExitUsage,
                               "--width attend un entier entre 1 et 1920");
        }
        width = static_cast<int>(value);
    }
    if (parsed.has("--height")) {
        const std::string heightText = parsed.value("--height");
        const char *start = heightText.c_str();
        char *end = nullptr;
        const long value = std::strtol(start, &end, 10);
        if (end == start || value < 1 || value > 1080) {
            return failCommand("shot", parsed.json, kExitUsage,
                               "--height attend un entier entre 1 et 1080");
        }
        height = static_cast<int>(value);
    }

    std::string sceneFile;
    std::string projectArg;
    std::string outputPath;
    if (parsed.has("--scene")) {
        if (parsed.positionals.size() != 1u) {
            return failCommand("shot", parsed.json, kExitUsage,
                               "--scene attend exactement un fichier de sortie");
        }
        sceneFile = absolutePath(parsed.value("--scene"));
        outputPath = absolutePath(parsed.positionals[0]);
    } else if (parsed.positionals.size() == 2u) {
        if (lowerExtension(parsed.positionals[0]) == ".apex") {
            sceneFile = absolutePath(parsed.positionals[0]);
            outputPath = absolutePath(parsed.positionals[1]);
        } else {
            projectArg = absolutePath(parsed.positionals[0]);
            outputPath = absolutePath(parsed.positionals[1]);
        }
    } else if (parsed.positionals.size() == 1u) {
        if (lowerExtension(parsed.positionals[0]) == ".apex") {
            return failCommand("shot", parsed.json, kExitUsage,
                               "fichier de sortie attendu apres la scene");
        }
        projectArg = currentDir();
        outputPath = absolutePath(parsed.positionals[0]);
    } else {
        return failCommand("shot", parsed.json, kExitUsage,
                           "sortie attendue (ou --scene <scene.apex> <sortie>)");
    }
    const std::string format = lowerExtension(outputPath) == ".png"
                                   ? "png"
                                   : (lowerExtension(outputPath) == ".bmp" ? "bmp"
                                                                           : std::string());
    if (format.empty()) {
        return failCommand("shot", parsed.json, kExitUsage,
                           "extension de sortie non supportee (utilisez .bmp ou .png)");
    }
    if (!makeDirectories(parentDir(outputPath))) {
        return failCommand("shot", parsed.json, kExitFailure,
                           "impossible de creer le dossier de sortie: " + parentDir(outputPath));
    }
    const std::string bmpPath = format == "bmp" ? outputPath : outputPath + ".tmp.bmp";
    if (!sceneFile.empty() && !fileExists(sceneFile)) {
        return failCommand("shot", parsed.json, kExitFailure, "scene introuvable: " + sceneFile);
    }

    std::string error;
    std::string mode;
    std::string logPath;
    if (!sceneFile.empty()) {
        mode = "scene";
        int renderWidth = width > 0 ? width : 640;
        int renderHeight = height > 0 ? height : 360;
        bool failed = false;
        std::string failureMessage;
        {
            EnvRestore offscreen("APEX_OFFSCREEN");
            EnvRestore shot("APEX_SHOT");
            EnvRestore shotFrames("APEX_SHOT_FRAMES");
            EnvRestore renderer("APEX_RENDERER");
            EnvRestore renderWidthEnv("APEX_RENDER_WIDTH");
            EnvRestore renderHeightEnv("APEX_RENDER_HEIGHT");
            (void)setEnvValue("APEX_OFFSCREEN", "1");
            (void)setEnvValue("APEX_SHOT", bmpPath.c_str());
            (void)setEnvValue("APEX_SHOT_FRAMES", std::to_string(frames).c_str());
            if (std::getenv("APEX_RENDERER") == nullptr) {
                (void)setEnvValue("APEX_RENDERER", "cpu");
            }
            if (width > 0) {
                (void)setEnvValue("APEX_RENDER_WIDTH", std::to_string(width).c_str());
            }
            if (height > 0) {
                (void)setEnvValue("APEX_RENDER_HEIGHT", std::to_string(height).c_str());
            }
            StdoutToStderr quiet;
            apex::Config config;
            config.title = "apex shot";
            config.width = static_cast<apex::u32>(renderWidth);
            config.height = static_cast<apex::u32>(renderHeight);
            config.renderWidth = static_cast<apex::u32>(renderWidth);
            config.renderHeight = static_cast<apex::u32>(renderHeight);
            config.entityCapacity = 2048;
            config.arenaBytes = 32u * 1024u * 1024u;
            apex::Engine engine;
            if (!engine.init(config)) {
                failed = true;
                failureMessage = "initialisation du moteur impossible";
            } else {
                ScenePlayer game(sceneFile);
                (void)engine.run(game);
                engine.shutdown();
                if (game.failed) {
                    failed = true;
                    failureMessage = game.message;
                }
            }
        }
        if (failed) {
            removePath(bmpPath);
            return failCommand("shot", parsed.json, kExitFailure, failureMessage);
        }
    } else {
        mode = "project";
        const std::string root = projectArg.empty() ? currentDir() : absolutePath(projectArg);
        if (!directoryExists(root)) {
            return failCommand("shot", parsed.json, kExitFailure, "dossier introuvable: " + root);
        }
        ProjectInfo info;
        if (!readProjectInfo(root, info, error)) {
            return failCommand("shot", parsed.json, kExitFailure, error);
        }
        const std::string buildDir = projectBuildDir(info);
        std::string executable;
        if (!findProjectExecutable(info, buildDir, executable)) {
            return failCommand("shot", parsed.json, kExitFailure,
                               "executable introuvable: lancez apex build " + info.root);
        }
        logPath = joinPath(buildDir, "apex-shot.log");
        int code = 0;
        {
            EnvRestore offscreen("APEX_OFFSCREEN");
            EnvRestore shot("APEX_SHOT");
            EnvRestore shotFrames("APEX_SHOT_FRAMES");
            EnvRestore renderer("APEX_RENDERER");
            EnvRestore renderWidthEnv("APEX_RENDER_WIDTH");
            EnvRestore renderHeightEnv("APEX_RENDER_HEIGHT");
            (void)setEnvValue("APEX_OFFSCREEN", "1");
            (void)setEnvValue("APEX_SHOT", bmpPath.c_str());
            (void)setEnvValue("APEX_SHOT_FRAMES", std::to_string(frames).c_str());
            if (std::getenv("APEX_RENDERER") == nullptr) {
                (void)setEnvValue("APEX_RENDERER", "cpu");
            }
            if (width > 0) {
                (void)setEnvValue("APEX_RENDER_WIDTH", std::to_string(width).c_str());
            }
            if (height > 0) {
                (void)setEnvValue("APEX_RENDER_HEIGHT", std::to_string(height).c_str());
            }
            code = runCommand(shellQuote(executable), root, logPath);
        }
        if (code != 0 || !fileExists(bmpPath)) {
            removePath(bmpPath);
            return failCommand("shot", parsed.json, kExitFailure,
                               "capture echouee (code " + std::to_string(code) +
                                   ", journal: " + logPath + ")");
        }
    }

    int captureWidth = 0;
    int captureHeight = 0;
    if (!convertIfNeeded(bmpPath, outputPath, format, captureWidth, captureHeight, error)) {
        removePath(bmpPath);
        return failCommand("shot", parsed.json, kExitFailure, error);
    }
    std::vector<unsigned char> resultBytes;
    const std::size_t bytes = readFileBytes(outputPath, resultBytes) ? resultBytes.size() : 0u;
    if (parsed.json) {
        std::printf("{\"ok\":true,\"command\":\"shot\",\"mode\":%s,\"output\":%s,"
                    "\"format\":%s,\"width\":%d,\"height\":%d,\"frames\":%d,\"bytes\":%zu",
                    jsonQuote(mode).c_str(), jsonQuote(outputPath).c_str(),
                    jsonQuote(format).c_str(), captureWidth, captureHeight, frames, bytes);
        if (!logPath.empty()) {
            std::printf(",\"log\":%s", jsonQuote(logPath).c_str());
        }
        std::printf("}\n");
        std::fflush(stdout);
    } else {
        std::printf("apex shot: %s (%dx%d, %d frames, %zu octets)\n", outputPath.c_str(),
                    captureWidth, captureHeight, frames, bytes);
    }
    return kExitOk;
}

} // namespace apex::tools
