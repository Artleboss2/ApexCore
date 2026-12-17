// apex build and apex run: compile a template project and launch it.

#include "tools/commands.h"
#include "tools/cli.h"
#include "tools/project.h"

#include <chrono>
#include <cstdlib>
#include <string>

#include "assets/cooker.h"

namespace apex::tools {

void printBuildUsage()
{
    std::printf(
        "usage: apex build [project] [--release|--debug] [--target windows|linux|macos]\n"
        "                  [--clean] [--jobs N] [--json]\n"
        "\n"
        "  project      project directory (default: current directory)\n"
        "  --release    optimised build (default)\n"
        "  --debug      debug build\n"
        "  --target     target platform, must match the host\n"
        "  --clean      remove the build directory before configuring\n"
        "  --jobs N     parallel compile jobs\n"
        "  --json       print a machine-readable report\n");
}

void printRunUsage()
{
    std::printf(
        "usage: apex run [project] [--release|--debug] [--target windows|linux|macos]\n"
        "                [--json] [-- <game arguments>]\n"
        "\n"
        "  project      project directory (default: current directory)\n"
        "  --release    use the release build (default)\n"
        "  --debug      use the debug build\n"
        "  --target     target platform, must match the host\n"
        "  --json       print a machine-readable report\n"
        "  --            everything after is passed to the game\n");
}

namespace {

bool resolveTarget(const ParsedArgs &parsed, std::string &target, std::string &error)
{
    target = parsed.value("--target", hostPlatform());
    if (target != "windows" && target != "linux" && target != "macos") {
        error = "cible inconnue: " + target + " (windows, linux ou macos)";
        return false;
    }
    if (target != hostPlatform()) {
        error = "cible " + target + " non supportee sur l'hote " + hostPlatform() +
                " (la compilation croisee n'est pas configuree)";
        return false;
    }
    return true;
}

std::string configurationOf(const ParsedArgs &parsed)
{
    return parsed.has("--debug") ? std::string("Debug") : std::string("Release");
}

bool findBuiltExecutable(const ProjectInfo &info, const std::string &buildDir,
                         const std::string &configuration, std::string &out)
{
    const std::string baseName = info.name;
    const std::vector<std::string> candidates = {
        projectExecutable(info, buildDir),
        projectExecutable(info, joinPath(buildDir, configuration)),
#if defined(_WIN32)
        joinPath(buildDir, "Debug/" + baseName + ".exe"),
        joinPath(buildDir, "Release/" + baseName + ".exe"),
#endif
    };
    for (const std::string &candidate : candidates) {
        if (fileExists(candidate)) {
            out = candidate;
            return true;
        }
    }
    return false;
}

std::string cmakeConfigureCommand(const ProjectInfo &info, const std::string &buildDir,
                                  const std::string &configuration)
{
    std::string command = "cmake -S " + shellQuote(info.root) + " -B " + shellQuote(buildDir);
    const char *generatorEnv = std::getenv("APEX_CMAKE_GENERATOR");
    if (generatorEnv != nullptr && generatorEnv[0] != '\0') {
        command += " -G " + shellQuote(generatorEnv);
    } else if (commandExists("ninja")) {
        command += " -G Ninja";
    }
    command += " -DCMAKE_BUILD_TYPE=" + configuration;
    command += " -DAPEX_ROOT=" + shellQuote(engineRoot());
    const char *cxx = std::getenv("APEX_CXX");
    if (cxx != nullptr && cxx[0] != '\0') {
        command += " -DCMAKE_CXX_COMPILER=" + shellQuote(cxx);
    }
    return command;
}

} // namespace

int runBuild(const std::vector<std::string> &args)
{
    const std::vector<OptionSpec> specs = {
        {"--release", 0, false}, {"--debug", 0, false}, {"--target", 0, true},
        {"--clean", 0, false},   {"--jobs", 'j', true},
    };
    ParsedArgs parsed;
    std::string parseError;
    if (!parseArgs(args, specs, parsed, parseError)) {
        return failCommand("build", parsed.json, kExitUsage, parseError);
    }
    if (parsed.help) {
        printBuildUsage();
        return kExitOk;
    }
    if (parsed.positionals.size() > 1u) {
        return failCommand("build", parsed.json, kExitUsage, "un seul dossier de projet attendu");
    }
    if (parsed.has("--release") && parsed.has("--debug")) {
        return failCommand("build", parsed.json, kExitUsage,
                           "choisir --release ou --debug, pas les deux");
    }
    std::string target;
    std::string error;
    if (!resolveTarget(parsed, target, error)) {
        return failCommand("build", parsed.json, kExitUsage, error);
    }
    const std::string root =
        parsed.positionals.empty() ? currentDir() : absolutePath(parsed.positionals[0]);
    if (!directoryExists(root)) {
        return failCommand("build", parsed.json, kExitFailure, "dossier introuvable: " + root);
    }
    ProjectInfo info;
    if (!readProjectInfo(root, info, error)) {
        return failCommand("build", parsed.json, kExitFailure, error);
    }
    const std::string engine = engineRoot();
    if (engine.empty()) {
        return failCommand("build", parsed.json, kExitFailure,
                           "moteur Renderbud introuvable (definissez APEX_ROOT)");
    }
    const std::string configuration = configurationOf(parsed);
    const std::string buildDir = projectBuildDir(info);
    if (parsed.has("--clean")) {
        removePath(buildDir);
    }
    if (!makeDirectories(buildDir)) {
        return failCommand("build", parsed.json, kExitFailure,
                           "impossible de creer le dossier de build: " + buildDir);
    }

    const auto started = std::chrono::steady_clock::now();

    // Cook assets when the project has an assets folder.
    unsigned cooked = 0;
    unsigned failedAssets = 0;
    const std::string assetsDir = joinPath(info.root, "assets");
    if (directoryExists(assetsDir)) {
        apex::assets::CookOptions cookOptions;
        cookOptions.cacheDir = joinPath(info.root, ".apex-cache");
        apex::assets::Cooker cooker;
        if (!cooker.init(assetsDir.c_str(), cookOptions)) {
            return failCommand("build", parsed.json, kExitFailure,
                               "cuisson des assets impossible: " + assetsDir);
        }
        const apex::assets::CookReport report = cooker.cookDirectory(assetsDir.c_str());
        cooked = report.cooked + report.skipped;
        failedAssets = report.failed;
        if (!parsed.json) {
            std::printf("apex build: assets %u cuits, %u deja a jour, %u en erreur\n",
                        report.cooked, report.skipped, report.failed);
        }
        if (failedAssets > 0u) {
            return failCommand("build", parsed.json, kExitFailure,
                               std::to_string(failedAssets) + " asset(s) en erreur pendant la cuisson");
        }
    }

    const std::string configureLog = joinPath(buildDir, "apex-configure.log");
    const std::string buildLog = joinPath(buildDir, "apex-build.log");
    const std::string configureCmd = cmakeConfigureCommand(info, buildDir, configuration);
    const int configureCode =
        runCommand(configureCmd, info.root, parsed.json ? configureLog : std::string());
    if (configureCode != 0) {
        return failCommand("build", parsed.json, kExitFailure,
                           "configuration CMake echouee (code " + std::to_string(configureCode) +
                               ", journal: " + configureLog + ")");
    }
    std::string buildCmd =
        "cmake --build " + shellQuote(buildDir) + " --target " + shellQuote(info.name) +
        " --parallel";
    if (parsed.has("--jobs")) {
        buildCmd += " " + shellQuote(parsed.value("--jobs"));
    }
    const int buildCode =
        runCommand(buildCmd, info.root, parsed.json ? buildLog : std::string());
    if (buildCode != 0) {
        return failCommand("build", parsed.json, kExitFailure,
                           "compilation echouee (code " + std::to_string(buildCode) +
                               ", journal: " + buildLog + ")");
    }
    std::string executable;
    if (!findBuiltExecutable(info, buildDir, configuration, executable)) {
        return failCommand("build", parsed.json, kExitFailure,
                           "binaire introuvable apres compilation dans " + buildDir);
    }
    const auto finished = std::chrono::steady_clock::now();
    const double durationMs =
        std::chrono::duration<double, std::milli>(finished - started).count();
    if (parsed.json) {
        std::printf("{\"ok\":true,\"command\":\"build\",\"project\":%s,\"template\":%s,"
                    "\"configuration\":%s,\"target\":%s,\"buildDir\":%s,\"executable\":%s,"
                    "\"cookedAssets\":%u,\"durationMs\":%.2f}\n",
                    jsonQuote(info.name).c_str(), jsonQuote(info.templateName).c_str(),
                    jsonQuote(configuration).c_str(), jsonQuote(target).c_str(),
                    jsonQuote(buildDir).c_str(), jsonQuote(executable).c_str(), cooked,
                    durationMs);
        std::fflush(stdout);
    } else {
        std::printf("apex build: %s (%s) -> %s [%s]\n", info.name.c_str(), configuration.c_str(),
                    executable.c_str(), formatMillis(durationMs).c_str());
    }
    return kExitOk;
}

int runRun(const std::vector<std::string> &args)
{
    const std::vector<OptionSpec> specs = {
        {"--release", 0, false},
        {"--debug", 0, false},
        {"--target", 0, true},
    };
    ParsedArgs parsed;
    std::string parseError;
    if (!parseArgs(args, specs, parsed, parseError)) {
        return failCommand("run", parsed.json, kExitUsage, parseError);
    }
    if (parsed.help) {
        printRunUsage();
        return kExitOk;
    }
    if (parsed.positionals.size() > 1u) {
        return failCommand("run", parsed.json, kExitUsage,
                           "un seul dossier de projet attendu (arguments du jeu apres --)");
    }
    if (parsed.has("--release") && parsed.has("--debug")) {
        return failCommand("run", parsed.json, kExitUsage,
                           "choisir --release ou --debug, pas les deux");
    }
    std::string target;
    std::string error;
    if (!resolveTarget(parsed, target, error)) {
        return failCommand("run", parsed.json, kExitUsage, error);
    }
    const std::string root =
        parsed.positionals.empty() ? currentDir() : absolutePath(parsed.positionals[0]);
    if (!directoryExists(root)) {
        return failCommand("run", parsed.json, kExitFailure, "dossier introuvable: " + root);
    }
    ProjectInfo info;
    if (!readProjectInfo(root, info, error)) {
        return failCommand("run", parsed.json, kExitFailure, error);
    }
    const std::string buildDir = projectBuildDir(info);
    const std::string configuration = configurationOf(parsed);
    std::string executable;
    if (!findBuiltExecutable(info, buildDir, configuration, executable)) {
        return failCommand("run", parsed.json, kExitFailure,
                           "executable introuvable: lancez apex build " + info.root);
    }
    std::string command = shellQuote(executable);
    for (const std::string &argument : parsed.passthrough) {
        command += " " + shellQuote(argument);
    }
    if (!parsed.json) {
        std::printf("apex run: %s\n", executable.c_str());
        std::fflush(stdout);
    }
    const std::string logPath = joinPath(buildDir, "apex-run.log");
    const auto started = std::chrono::steady_clock::now();
    const int code =
        runCommand(command, info.root, parsed.json ? logPath : std::string());
    const auto finished = std::chrono::steady_clock::now();
    const double durationMs =
        std::chrono::duration<double, std::milli>(finished - started).count();
    if (code != 0) {
        return failCommand("run", parsed.json, kExitFailure,
                           "le programme a quitte avec le code " + std::to_string(code) +
                               (parsed.json ? " (journal: " + logPath + ")" : ""));
    }
    if (parsed.json) {
        std::printf("{\"ok\":true,\"command\":\"run\",\"project\":%s,\"executable\":%s,"
                    "\"exitCode\":%d,\"durationMs\":%.2f}\n",
                    jsonQuote(info.name).c_str(), jsonQuote(executable).c_str(), code,
                    durationMs);
        std::fflush(stdout);
    }
    return kExitOk;
}

} // namespace apex::tools
