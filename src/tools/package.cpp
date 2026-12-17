// apex package: build the distribution packages of Renderbud for the host OS.
//
//   Windows  ZIP + Renderbud-Setup.exe (packaging/installer)
//   Linux    DEB + TGZ (CPack)
//   macOS    ZIP + DMG (CPack + hdiutil)

#include "tools/commands.h"
#include "tools/cli.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#ifndef APEX_VERSION
#define APEX_VERSION "1.2.0"
#endif

namespace apex::tools {

void printPackageUsage()
{
    std::printf(
        "usage: apex package [--build-dir dir] [--out dir] [--target windows|linux|macos]\n"
        "                    [--zip] [--installer] [--deb] [--tgz] [--dmg]\n"
        "                    [--no-build] [--json]\n"
        "\n"
        "  Windows  ZIP + Renderbud-Setup.exe (default: both)\n"
        "  Linux    DEB + TGZ (default: both)\n"
        "  macOS    ZIP + DMG (default: both)\n"
        "  --build-dir  CMake build directory (default: <engine>/build)\n"
        "  --out        package output directory (default: build directory)\n"
        "  --no-build   use the existing build directory without compiling\n"
        "  --json       print a machine-readable report\n");
}

namespace {

namespace fs = std::filesystem;

struct Artifact {
    std::string kind;
    std::string path;
};

struct EnvGuard {
    std::string name;
    bool had = false;
    std::string value;
    explicit EnvGuard(const char *envName) : name(envName)
    {
        const char *current = std::getenv(envName);
        if (current != nullptr) {
            had = true;
            value = current;
        }
    }
    ~EnvGuard()
    {
        if (had) {
            (void)setEnvValue(name.c_str(), value.c_str());
        } else {
            unsetEnvValue(name.c_str());
        }
    }
    EnvGuard(const EnvGuard &) = delete;
    EnvGuard &operator=(const EnvGuard &) = delete;
};

void printLogTail(const std::string &logPath)
{
    std::string text;
    if (!readTextFile(logPath, text)) {
        return;
    }
    const std::vector<std::string> lines = splitLines(text);
    const std::size_t first = lines.size() > 25u ? lines.size() - 25u : 0u;
    for (std::size_t i = first; i < lines.size(); ++i) {
        std::fprintf(stderr, "  %s\n", lines[i].c_str());
    }
}

std::string cpackPackageName(const std::string &buildDir)
{
    std::string text;
    if (!readTextFile(joinPath(buildDir, "CPackConfig.cmake"), text)) {
        return std::string();
    }
    const std::string marker = "set(CPACK_PACKAGE_FILE_NAME \"";
    const std::size_t start = text.find(marker);
    if (start == std::string::npos) {
        return std::string();
    }
    const std::size_t valueStart = start + marker.size();
    const std::size_t end = text.find('"', valueStart);
    if (end == std::string::npos) {
        return std::string();
    }
    return text.substr(valueStart, end - valueStart);
}

bool endsWith(const std::string &text, const std::string &suffix)
{
    return text.size() >= suffix.size() &&
           text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string findExistingArtifact(const std::string &outDir, const std::string &baseName,
                                 const std::string &extension)
{
    if (!baseName.empty()) {
        const std::string expected = joinPath(outDir, baseName + extension);
        if (fileExists(expected)) {
            return expected;
        }
    }
    std::error_code ec;
    std::vector<std::string> found;
    for (fs::directory_iterator it(outDir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) {
            continue;
        }
        const std::string name = it->path().filename().generic_string();
        if (endsWith(name, extension)) {
            found.push_back(joinPath(outDir, name));
        }
    }
    std::sort(found.begin(), found.end());
    return found.empty() ? std::string() : found.back();
}

int packageStep(const std::string &label, const std::string &command, const std::string &cwd,
                const std::string &logPath, bool json)
{
    if (!json) {
        std::printf("apex package: %s\n", label.c_str());
        std::fflush(stdout);
    }
    const int code = runCommand(command, cwd, logPath);
    if (code != 0) {
        std::fprintf(stderr, "apex package: %s a echoue (code %d, journal: %s)\n",
                     label.c_str(), code, logPath.c_str());
        printLogTail(logPath);
    }
    return code;
}

} // namespace

int runPackage(const std::vector<std::string> &args)
{
    const std::vector<OptionSpec> specs = {
        {"--build-dir", 0, true}, {"--out", 0, true},     {"--target", 0, true},
        {"--zip", 0, false},      {"--installer", 0, false}, {"--deb", 0, false},
        {"--tgz", 0, false},      {"--dmg", 0, false},    {"--no-build", 0, false},
    };
    ParsedArgs parsed;
    std::string parseError;
    if (!parseArgs(args, specs, parsed, parseError)) {
        return failCommand("package", parsed.json, kExitUsage, parseError);
    }
    if (parsed.help) {
        printPackageUsage();
        return kExitOk;
    }
    if (!parsed.positionals.empty()) {
        return failCommand("package", parsed.json, kExitUsage,
                           "aucun argument positionnel attendu");
    }
    const std::string platform = hostPlatform();
    const std::string requestedTarget = parsed.value("--target", platform);
    if (requestedTarget != "windows" && requestedTarget != "linux" &&
        requestedTarget != "macos") {
        return failCommand("package", parsed.json, kExitUsage,
                           "cible inconnue: " + requestedTarget + " (windows, linux ou macos)");
    }
    if (requestedTarget != platform) {
        return failCommand("package", parsed.json, kExitUsage,
                           "les paquets " + requestedTarget + " se construisent sur " +
                               requestedTarget + ", pas sur " + platform);
    }

    const std::string root = engineRoot();
    if (root.empty()) {
        return failCommand("package", parsed.json, kExitFailure,
                           "depot Renderbud introuvable (definissez APEX_ROOT)");
    }
    const std::string buildDir = parsed.has("--build-dir")
                                     ? absolutePath(parsed.value("--build-dir"))
                                     : joinPath(root, "build");
    const std::string outDir =
        parsed.has("--out") ? absolutePath(parsed.value("--out")) : buildDir;

    // Select generators: explicit flags or the host platform defaults.
    bool zip = parsed.has("--zip");
    bool installer = parsed.has("--installer");
    bool deb = parsed.has("--deb");
    bool tgz = parsed.has("--tgz");
    bool dmg = parsed.has("--dmg");
    const bool anyExplicit = zip || installer || deb || tgz || dmg;
    if (!anyExplicit) {
        if (platform == "windows") {
            zip = true;
            installer = true;
        } else if (platform == "macos") {
            zip = true;
            dmg = true;
        } else {
            deb = true;
            tgz = true;
        }
    }
    if (platform != "windows" && installer) {
        return failCommand("package", parsed.json, kExitUsage,
                           "--installer construit l'installateur Windows, pas sur " + platform);
    }
    if (platform != "linux" && (deb || tgz)) {
        return failCommand("package", parsed.json, kExitUsage,
                           "--deb et --tgz se construisent sur linux, pas sur " + platform);
    }
    if (platform != "macos" && dmg) {
        return failCommand("package", parsed.json, kExitUsage,
                           "--dmg se construit sur macOS, pas sur " + platform);
    }

    const std::string version = APEX_VERSION;
    const std::string configureLog = joinPath(buildDir, "apex-package-configure.log");
    const std::string buildLog = joinPath(buildDir, "apex-package-build.log");
    if (!parsed.has("--no-build")) {
        if (!makeDirectories(buildDir)) {
            return failCommand("package", parsed.json, kExitFailure,
                               "impossible de creer le dossier de build: " + buildDir);
        }
        if (!fileExists(joinPath(buildDir, "CMakeCache.txt"))) {
            std::string configure = "cmake -S " + shellQuote(root) + " -B " +
                                    shellQuote(buildDir);
            const char *generatorEnv = std::getenv("APEX_CMAKE_GENERATOR");
            if (generatorEnv != nullptr && generatorEnv[0] != '\0') {
                configure += " -G " + shellQuote(generatorEnv);
            } else if (commandExists("ninja")) {
                configure += " -G Ninja";
            }
            configure += " -DCMAKE_BUILD_TYPE=Release";
            const int code =
                packageStep("configuration", configure, root, configureLog, parsed.json);
            if (code != 0) {
                return failCommand("package", parsed.json, kExitFailure,
                                   "configuration CMake echouee (journal: " + configureLog + ")");
            }
        }
        const std::string build =
            "cmake --build " + shellQuote(buildDir) + " --parallel";
        const int code = packageStep("compilation", build, root, buildLog, parsed.json);
        if (code != 0) {
            return failCommand("package", parsed.json, kExitFailure,
                               "compilation echouee (journal: " + buildLog + ")");
        }
    }
    if (!fileExists(joinPath(buildDir, "CPackConfig.cmake"))) {
        return failCommand("package", parsed.json, kExitFailure,
                           "build non configure: " + buildDir +
                               " (relancez sans --no-build ou configurez avec cmake)");
    }
    if (!makeDirectories(outDir)) {
        return failCommand("package", parsed.json, kExitFailure,
                           "impossible de creer le dossier de sortie: " + outDir);
    }

    std::vector<Artifact> artifacts;
    const std::string packageName = cpackPackageName(buildDir);
    auto addArtifact = [&](const std::string &kind, const std::string &path) -> bool {
        if (path.empty() || !fileExists(path)) {
            return false;
        }
        artifacts.push_back(Artifact{kind, path});
        return true;
    };
    auto runCpack = [&](const std::string &kind, const std::string &generator,
                        const std::string &extension, const std::string &logName) -> int {
        const std::string logPath = joinPath(buildDir, logName);
        const std::string command =
            "cpack -G " + shellQuote(generator) + " -B " + shellQuote(outDir);
        const int code = packageStep("cpack " + generator, command, buildDir, logPath,
                                     parsed.json);
        if (code != 0) {
            return failCommand("package", parsed.json, kExitFailure,
                               "cpack " + generator + " echoue (journal: " + logPath + ")");
        }
        const std::string artifact = findExistingArtifact(outDir, packageName, extension);
        if (!addArtifact(kind, artifact)) {
            return failCommand("package", parsed.json, kExitFailure,
                               "paquet " + kind + " introuvable dans " + outDir);
        }
        return kExitOk;
    };

    if (zip) {
        const int code = runCpack("zip", "ZIP", ".zip", "apex-package-zip.log");
        if (code != kExitOk) {
            return code;
        }
    }
    if (deb) {
        const int code = runCpack("deb", "DEB", ".deb", "apex-package-deb.log");
        if (code != kExitOk) {
            return code;
        }
    }
    if (tgz) {
        const int code = runCpack("tgz", "TGZ", ".tar.gz", "apex-package-tgz.log");
        if (code != kExitOk) {
            return code;
        }
    }
    if (installer) {
        if (!commandExists("bash")) {
            return failCommand("package", parsed.json, kExitFailure,
                               "bash introuvable: l'installateur Windows se construit avec "
                               "Git Bash ou MSYS2");
        }
        const std::string logPath = joinPath(buildDir, "apex-package-installer.log");
        EnvGuard buildDirEnv("APEX_BUILD_DIR");
        (void)setEnvValue("APEX_BUILD_DIR", buildDir.c_str());
        const std::string script = joinPath(root, "packaging/installer/build_installer.sh");
        const int code = packageStep("installateur Windows",
                                     "bash " + shellQuote(script), root, logPath, parsed.json);
        if (code != 0) {
            return failCommand("package", parsed.json, kExitFailure,
                               "construction de l'installateur echouee (journal: " + logPath + ")");
        }
        const std::string built = joinPath(buildDir, "Renderbud-Setup.exe");
        if (!fileExists(built)) {
            return failCommand("package", parsed.json, kExitFailure,
                               "installateur introuvable: " + built);
        }
        const std::string destination = joinPath(outDir, "Renderbud-Setup.exe");
        if (absolutePath(built) != absolutePath(destination)) {
            std::error_code copyError;
            fs::copy_file(built, destination, fs::copy_options::overwrite_existing, copyError);
            if (copyError) {
                return failCommand("package", parsed.json, kExitFailure,
                                   "copie de l'installateur impossible: " + destination);
            }
        }
        if (!addArtifact("installer", destination)) {
            return failCommand("package", parsed.json, kExitFailure,
                               "installateur introuvable: " + destination);
        }
    }
    if (dmg) {
        const std::string stageDir = joinPath(buildDir, "apex-dmg-stage");
        removePath(stageDir);
        if (!makeDirectories(stageDir)) {
            return failCommand("package", parsed.json, kExitFailure,
                               "impossible de creer le dossier DMG: " + stageDir);
        }
        const std::string installLog = joinPath(buildDir, "apex-package-install.log");
        const std::string installCommand = "cmake --install " + shellQuote(buildDir) +
                                           " --prefix " + shellQuote(stageDir);
        int code = packageStep("arbre d'installation", installCommand, root, installLog,
                               parsed.json);
        if (code != 0) {
            return failCommand("package", parsed.json, kExitFailure,
                               "cmake --install echoue (journal: " + installLog + ")");
        }
        const std::string binDir = joinPath(stageDir, "bin");
        if (directoryExists(binDir)) {
            std::error_code ec;
            for (fs::directory_iterator it(binDir, ec), end; !ec && it != end; it.increment(ec)) {
                if (!it->is_regular_file(ec)) {
                    continue;
                }
                const fs::path destination = fs::path(stageDir) / it->path().filename();
                fs::rename(it->path(), destination, ec);
                if (ec) {
                    ec.clear();
                    fs::copy_file(it->path(), destination,
                                  fs::copy_options::overwrite_existing, ec);
                }
            }
            removePath(binDir);
        }
        const std::string dmgName = "renderbud-" + version + "-macOS.dmg";
        const std::string dmgPath = joinPath(outDir, dmgName);
        removePath(dmgPath);
        const std::string dmgCommand =
            "hdiutil create -volname Renderbud -srcfolder " + shellQuote(stageDir) +
            " -ov -format UDZO " + shellQuote(dmgPath);
        const std::string dmgLog = joinPath(buildDir, "apex-package-dmg.log");
        code = packageStep("DMG", dmgCommand, root, dmgLog, parsed.json);
        if (code != 0) {
            return failCommand("package", parsed.json, kExitFailure,
                               "hdiutil create echoue (journal: " + dmgLog + ")");
        }
        if (!addArtifact("dmg", dmgPath)) {
            return failCommand("package", parsed.json, kExitFailure,
                               "DMG introuvable: " + dmgPath);
        }
        removePath(stageDir);
    }
    // CPack stages the package tree under <out>/_CPack_Packages; remove the
    // staging folder so the output directory only holds the packages.
    removePath(joinPath(outDir, "_CPack_Packages"));

    if (parsed.json) {
        std::printf("{\"ok\":true,\"command\":\"package\",\"platform\":%s,"
                    "\"buildDir\":%s,\"outDir\":%s,\"artifacts\":[",
                    jsonQuote(platform).c_str(), jsonQuote(buildDir).c_str(),
                    jsonQuote(outDir).c_str());
        for (std::size_t i = 0; i < artifacts.size(); ++i) {
            if (i > 0) {
                std::printf(",");
            }
            std::printf("{\"kind\":%s,\"path\":%s}", jsonQuote(artifacts[i].kind).c_str(),
                        jsonQuote(artifacts[i].path).c_str());
        }
        std::printf("]}\n");
        std::fflush(stdout);
    } else {
        for (const Artifact &artifact : artifacts) {
            std::printf("apex package: %s -> %s\n", artifact.kind.c_str(), artifact.path.c_str());
        }
        std::printf("apex package: %zu paquet(s) dans %s\n", artifacts.size(), outDir.c_str());
    }
    return kExitOk;
}

} // namespace apex::tools
