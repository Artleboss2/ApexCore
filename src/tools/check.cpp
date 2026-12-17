// apex check: validate scenes, assets and scripts of a project without
// opening a window.

#include "tools/commands.h"
#include "tools/cli.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <string>
#include <system_error>
#include <vector>

#include "assets/cooker.h"
#include "core/arena.h"
#include "core/world.h"
#include "scene/scene_format.h"
#include "script/compiler.h"

namespace apex::tools {

void printCheckUsage()
{
    std::printf(
        "usage: apex check [project] [--scenes] [--assets] [--scripts] [--json]\n"
        "\n"
        "  project    project directory (default: current directory)\n"
        "  --scenes   check *.apex scene files (all by default)\n"
        "  --assets   cook-check the assets/ folder\n"
        "  --scripts  compile *.apexscript files\n"
        "  --json     print a machine-readable report\n");
}

namespace {

namespace fs = std::filesystem;

struct SectionReport {
    bool enabled = false;
    unsigned checked = 0;
    unsigned failed = 0;
    std::vector<std::string> errors;
};

bool isSkippedDir(const std::string &name)
{
    return name == "build" || name == ".git" || name == ".apex-cache" || name == "out" ||
           name == "dist" || name == "apex_engine" || name == "node_modules" ||
           name == ".vs" || name == ".freebuff";
}

void collectFiles(const std::string &root, const std::string &extension,
                  std::vector<std::string> &out)
{
    std::function<void(const fs::path &)> walk = [&](const fs::path &dir) {
        std::error_code ec;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            const fs::path &path = it->path();
            std::error_code typeError;
            if (it->is_directory(typeError)) {
                const std::string name = path.filename().generic_string();
                if (!isSkippedDir(name)) {
                    walk(path);
                }
                continue;
            }
            if (!it->is_regular_file(typeError)) {
                continue;
            }
            const std::string name = path.filename().generic_string();
            if (name.size() > extension.size() &&
                name.compare(name.size() - extension.size(), extension.size(), extension) == 0) {
                std::error_code relativeError;
                const fs::path relative = fs::relative(path, root, relativeError);
                out.push_back(relativeError ? path.generic_string() : relative.generic_string());
            }
        }
    };
    walk(root);
    std::sort(out.begin(), out.end());
}

SectionReport checkScenes(const std::string &root)
{
    SectionReport report;
    report.enabled = true;
    std::vector<std::string> files;
    collectFiles(root, ".apex", files);
    for (const std::string &relative : files) {
        ++report.checked;
        const std::string path = joinPath(root, relative);
        std::string text;
        if (!readTextFile(path, text)) {
            ++report.failed;
            report.errors.push_back(relative + ": lecture impossible");
            continue;
        }
        apex::memory::ArenaAllocator arena(8u * 1024u * 1024u);
        apex::World world;
        if (!world.init(arena, 4096u)) {
            ++report.failed;
            report.errors.push_back(relative + ": allocation du monde impossible");
            continue;
        }
        apex::scene::SceneInfo info;
        apex::scene::SceneError error;
        if (!apex::scene::parseSceneText(world, text.c_str(), static_cast<apex::u32>(text.size()),
                                         &info, &error)) {
            ++report.failed;
            std::string message = relative;
            if (error.line > 0u) {
                message += ":" + std::to_string(error.line);
                if (error.column > 0u) {
                    message += ":" + std::to_string(error.column);
                }
            }
            message += ": ";
            message += error.message[0] != '\0' ? error.message : "scene invalide";
            report.errors.push_back(message);
        }
    }
    return report;
}

SectionReport checkScripts(const std::string &root)
{
    SectionReport report;
    report.enabled = true;
    std::vector<std::string> files;
    collectFiles(root, ".apexscript", files);
    for (const std::string &relative : files) {
        ++report.checked;
        const std::string path = joinPath(root, relative);
        std::string text;
        if (!readTextFile(path, text)) {
            ++report.failed;
            report.errors.push_back(relative + ": lecture impossible");
            continue;
        }
        apex::script::Program program;
        apex::script::ScriptError error;
        if (!apex::script::compileScript(text.c_str(), relative.c_str(), program, error)) {
            ++report.failed;
            report.errors.push_back(error.set ? error.format()
                                              : relative + ": erreur de compilation");
        }
    }
    return report;
}

SectionReport checkAssets(const std::string &root)
{
    SectionReport report;
    report.enabled = true;
    const std::string assetsDir = joinPath(root, "assets");
    if (!directoryExists(assetsDir)) {
        return report;
    }
    apex::assets::CookOptions options;
    options.strict = true;
    options.cacheDir = joinPath(root, ".apex-cache");
    apex::assets::Cooker cooker;
    if (!cooker.init(assetsDir.c_str(), options)) {
        ++report.failed;
        report.errors.push_back("assets: initialisation du cuiseur impossible");
        return report;
    }
    const apex::assets::CookReport cooked = cooker.cookDirectory(assetsDir.c_str());
    report.checked = cooked.total;
    report.failed = cooked.failed;
    for (const apex::assets::CookFileResult &file : cooked.files) {
        if (file.ok) {
            continue;
        }
        std::string message = "assets/" + file.source + ": " + file.error.message;
        report.errors.push_back(message);
    }
    return report;
}

void printSectionJson(const SectionReport &section, bool last)
{
    std::printf("{\"enabled\":%s,\"checked\":%u,\"failed\":%u,\"errors\":[",
                section.enabled ? "true" : "false", section.checked, section.failed);
    for (std::size_t i = 0; i < section.errors.size(); ++i) {
        if (i > 0) {
            std::printf(",");
        }
        std::printf("%s", jsonQuote(section.errors[i]).c_str());
    }
    std::printf("]}%s", last ? "" : ",");
}

void printSectionText(const char *name, const SectionReport &section)
{
    if (!section.enabled) {
        return;
    }
    std::printf("apex check: %s: %u verifies, %u en erreur\n", name, section.checked,
                section.failed);
    for (const std::string &error : section.errors) {
        std::printf("  erreur  %s\n", error.c_str());
    }
}

} // namespace

int runCheck(const std::vector<std::string> &args)
{
    const std::vector<OptionSpec> specs = {
        {"--scenes", 0, false}, {"--assets", 0, false}, {"--scripts", 0, false},
    };
    ParsedArgs parsed;
    std::string parseError;
    if (!parseArgs(args, specs, parsed, parseError)) {
        return failCommand("check", parsed.json, kExitUsage, parseError);
    }
    if (parsed.help) {
        printCheckUsage();
        return kExitOk;
    }
    if (parsed.positionals.size() > 1u) {
        return failCommand("check", parsed.json, kExitUsage, "un seul dossier attendu");
    }
    const std::string root =
        parsed.positionals.empty() ? currentDir() : absolutePath(parsed.positionals[0]);
    if (!directoryExists(root)) {
        return failCommand("check", parsed.json, kExitFailure, "dossier introuvable: " + root);
    }
    const bool anyFlag = parsed.has("--scenes") || parsed.has("--assets") || parsed.has("--scripts");
    const bool doScenes = !anyFlag || parsed.has("--scenes");
    const bool doAssets = !anyFlag || parsed.has("--assets");
    const bool doScripts = !anyFlag || parsed.has("--scripts");

    SectionReport scenes;
    SectionReport assets;
    SectionReport scripts;
    if (doScenes) {
        scenes = checkScenes(root);
    }
    if (doAssets) {
        assets = checkAssets(root);
    }
    if (doScripts) {
        scripts = checkScripts(root);
    }
    const unsigned failures = scenes.failed + assets.failed + scripts.failed;
    const bool ok = failures == 0u;
    if (parsed.json) {
        std::printf("{\"ok\":%s,\"command\":\"check\",\"project\":%s,\"scenes\":",
                    ok ? "true" : "false", jsonQuote(root).c_str());
        printSectionJson(scenes, false);
        std::printf("\"assets\":");
        printSectionJson(assets, false);
        std::printf("\"scripts\":");
        printSectionJson(scripts, true);
        std::printf("}\n");
        std::fflush(stdout);
        return ok ? kExitOk : kExitFailure;
    }
    printSectionText("scenes", scenes);
    printSectionText("assets", assets);
    printSectionText("scripts", scripts);
    if (!ok) {
        std::fprintf(stderr, "apex check: %u erreur(s)\n", failures);
        return kExitFailure;
    }
    return kExitOk;
}

} // namespace apex::tools
