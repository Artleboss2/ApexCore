// apex bench: run a project's built game offscreen with APEX_BENCH and compare
// the frame time with an optional baseline file.

#include "tools/commands.h"
#include "tools/cli.h"
#include "tools/project.h"

#include <chrono>
#include <cstdlib>
#include <string>

namespace apex::tools {

void printBenchUsage()
{
    std::printf(
        "usage: apex bench [project] [--frames N] [--baseline file] [--tolerance percent]\n"
        "                  [--json]\n"
        "\n"
        "  project          project directory (default: current directory)\n"
        "  --frames N       frames to render, 1..4000 (default: 200)\n"
        "  --baseline file  compare total frame time with a baseline\n"
        "                   (plain number in ms, [bench] line, or JSON totalMs)\n"
        "  --tolerance pct  allowed slowdown before a regression (default: 20)\n"
        "  --json           print a machine-readable report\n");
}

namespace {

bool findExecutable(const ProjectInfo &info, const std::string &buildDir, std::string &out)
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

struct EnvBackup {
    std::string name;
    bool hadValue = false;
    std::string value;

    explicit EnvBackup(const char *envName) : name(envName)
    {
        const char *current = std::getenv(envName);
        if (current != nullptr) {
            hadValue = true;
            value = current;
        }
    }
    ~EnvBackup()
    {
        if (hadValue) {
            (void)setEnvValue(name.c_str(), value.c_str());
        } else {
            unsetEnvValue(name.c_str());
        }
    }
    EnvBackup(const EnvBackup &) = delete;
    EnvBackup &operator=(const EnvBackup &) = delete;
};

bool parseNumber(const std::string &text, double &out)
{
    const char *start = text.c_str();
    char *end = nullptr;
    const double value = std::strtod(start, &end);
    if (end == start) {
        return false;
    }
    out = value;
    return true;
}

bool numberAfter(const std::string &line, const std::string &prefix, double &out)
{
    const std::size_t position = line.find(prefix);
    if (position == std::string::npos) {
        return false;
    }
    const std::size_t start = position + prefix.size();
    char *end = nullptr;
    const double value = std::strtod(line.c_str() + start, &end);
    if (end == line.c_str() + start) {
        return false;
    }
    out = value;
    return true;
}

bool parseBaseline(const std::string &path, double &outMs)
{
    std::string text;
    if (!readTextFile(path, text)) {
        return false;
    }
    const std::vector<std::string> lines = splitLines(text);
    for (const std::string &raw : lines) {
        const std::string line = trimText(raw);
        if (line.empty()) {
            continue;
        }
        const std::size_t key = line.find("\"totalMs\"");
        if (key != std::string::npos) {
            const std::size_t colon = line.find(':', key);
            if (colon != std::string::npos) {
                const std::size_t start = line.find_first_not_of(" \t", colon + 1u);
                if (start != std::string::npos) {
                    char *end = nullptr;
                    const double value = std::strtod(line.c_str() + start, &end);
                    if (end != line.c_str() + start) {
                        outMs = value;
                        return true;
                    }
                }
            }
        }
        if (line.find("total ") != std::string::npos && numberAfter(line, "total ", outMs)) {
            return true;
        }
    }
    const std::string first = trimText(lines.empty() ? std::string() : lines[0]);
    double value = 0.0;
    if (parseNumber(first, value)) {
        outMs = value;
        return true;
    }
    if (numberAfter(text, "total ", value)) {
        outMs = value;
        return true;
    }
    return false;
}

} // namespace

int runBench(const std::vector<std::string> &args)
{
    const std::vector<OptionSpec> specs = {
        {"--frames", 0, true}, {"--baseline", 0, true}, {"--tolerance", 0, true},
    };
    ParsedArgs parsed;
    std::string parseError;
    if (!parseArgs(args, specs, parsed, parseError)) {
        return failCommand("bench", parsed.json, kExitUsage, parseError);
    }
    if (parsed.help) {
        printBenchUsage();
        return kExitOk;
    }
    if (parsed.positionals.size() > 1u) {
        return failCommand("bench", parsed.json, kExitUsage, "un seul dossier de projet attendu");
    }
    double framesValue = 200.0;
    if (parsed.has("--frames")) {
        if (!parseNumber(parsed.value("--frames"), framesValue) || framesValue < 1.0 ||
            framesValue > 4000.0) {
            return failCommand("bench", parsed.json, kExitUsage,
                               "--frames attend un entier entre 1 et 4000");
        }
    }
    const int frames = static_cast<int>(framesValue);
    double tolerance = 20.0;
    if (parsed.has("--tolerance")) {
        if (!parseNumber(parsed.value("--tolerance"), tolerance) || tolerance < 0.0) {
            return failCommand("bench", parsed.json, kExitUsage,
                               "--tolerance attend un pourcentage positif");
        }
    }
    const std::string root =
        parsed.positionals.empty() ? currentDir() : absolutePath(parsed.positionals[0]);
    if (!directoryExists(root)) {
        return failCommand("bench", parsed.json, kExitFailure, "dossier introuvable: " + root);
    }
    std::string error;
    ProjectInfo info;
    if (!readProjectInfo(root, info, error)) {
        return failCommand("bench", parsed.json, kExitFailure, error);
    }
    const std::string buildDir = projectBuildDir(info);
    std::string executable;
    if (!findExecutable(info, buildDir, executable)) {
        return failCommand("bench", parsed.json, kExitFailure,
                           "executable introuvable: lancez apex build " + info.root);
    }

    const std::string logPath = joinPath(buildDir, "apex-bench.log");
    const std::string framesText = std::to_string(frames);
    // Offscreen X11 limits a non-capturing run to 3 frames. APEX_SHOT raises
    // that limit to 4000; the bench path closes the window before writing it.
    const std::string dummyShot = joinPath(buildDir, "apex-bench.tmp.bmp");
    removePath(dummyShot);
    int childCode = 0;
    {
        EnvBackup offscreen("APEX_OFFSCREEN");
        EnvBackup bench("APEX_BENCH");
        EnvBackup renderer("APEX_RENDERER");
        EnvBackup shot("APEX_SHOT");
        (void)setEnvValue("APEX_OFFSCREEN", "1");
        (void)setEnvValue("APEX_BENCH", framesText.c_str());
        (void)setEnvValue("APEX_SHOT", dummyShot.c_str());
        if (std::getenv("APEX_RENDERER") == nullptr) {
            (void)setEnvValue("APEX_RENDERER", "cpu");
        }
        childCode = runCommand(shellQuote(executable), info.root, logPath);
    }
    removePath(dummyShot);
    if (childCode != 0) {
        return failCommand("bench", parsed.json, kExitFailure,
                           "le programme a quitte avec le code " + std::to_string(childCode) +
                               " (journal: " + logPath + ")");
    }
    std::string logText;
    if (!readTextFile(logPath, logText)) {
        return failCommand("bench", parsed.json, kExitFailure,
                           "journal de bench illisible: " + logPath);
    }
    std::string benchLine;
    for (const std::string &line : splitLines(logText)) {
        if (line.find("[bench]") != std::string::npos) {
            benchLine = line;
        }
    }
    double totalMs = 0.0;
    double fps = 0.0;
    if (benchLine.empty() || !numberAfter(benchLine, "total ", totalMs)) {
        return failCommand("bench", parsed.json, kExitFailure,
                           "ligne [bench] introuvable dans " + logPath);
    }
    // fps is printed as "<number> fps render": read the number before the suffix.
    const std::size_t fpsPos = benchLine.find(" fps render");
    if (fpsPos == std::string::npos) {
        return failCommand("bench", parsed.json, kExitFailure,
                           "ligne [bench] incomplete dans " + logPath);
    }
    std::size_t begin = fpsPos;
    while (begin > 0u && (benchLine[begin - 1u] == '.' || benchLine[begin - 1u] == ' ' ||
                          (benchLine[begin - 1u] >= '0' && benchLine[begin - 1u] <= '9'))) {
        --begin;
    }
    if (!parseNumber(benchLine.substr(begin, fpsPos - begin), fps)) {
        return failCommand("bench", parsed.json, kExitFailure,
                           "fps illisible dans " + logPath);
    }

    bool hasBaseline = parsed.has("--baseline");
    double baselineMs = 0.0;
    double ratio = 0.0;
    bool regressed = false;
    if (hasBaseline) {
        const std::string baselinePath = absolutePath(parsed.value("--baseline"));
        if (!parseBaseline(baselinePath, baselineMs) || baselineMs <= 0.0) {
            return failCommand("bench", parsed.json, kExitFailure,
                               "baseline illisible: " + baselinePath);
        }
        ratio = totalMs / baselineMs;
        regressed = totalMs > baselineMs * (1.0 + tolerance / 100.0);
    }

    const bool ok = !regressed;
    if (parsed.json) {
        std::printf("{\"ok\":%s,\"command\":\"bench\",\"project\":%s,\"frames\":%d,"
                    "\"totalMs\":%.2f,\"fps\":%.0f,\"baselineMs\":%.2f,"
                    "\"hasBaseline\":%s,\"ratio\":%.3f,\"regressed\":%s,"
                    "\"log\":%s}\n",
                    ok ? "true" : "false", jsonQuote(info.name).c_str(), frames, totalMs, fps,
                    baselineMs, hasBaseline ? "true" : "false", ratio,
                    regressed ? "true" : "false", jsonQuote(logPath).c_str());
        std::fflush(stdout);
    } else {
        std::printf("apex bench: %d frames | total %.2f ms | %.0f fps render\n", frames, totalMs,
                    fps);
        if (hasBaseline) {
            std::printf("  baseline %.2f ms (ratio %.2f, tolerance %.1f%%): %s\n", baselineMs,
                        ratio, tolerance, regressed ? "REGRESSION" : "ok");
        }
        if (!ok) {
            std::fprintf(stderr, "apex bench: regression detectee (journal: %s)\n",
                         logPath.c_str());
        }
    }
    return ok ? kExitOk : kExitFailure;
}

} // namespace apex::tools
