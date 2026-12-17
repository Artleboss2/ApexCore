// apex new: create a project from one of the bundled templates.

#include "tools/commands.h"
#include "tools/cli.h"
#include "tools/project.h"

#include <algorithm>
#include <filesystem>
#include <system_error>

namespace apex::tools {

namespace fs = std::filesystem;

void printNewUsage()
{
    std::printf(
        "usage: apex new <name> [--template 2d|3d|empty] [--dir <parent>] [--verify] [--json]\n"
        "\n"
        "  name         project name (letters, digits, '_' or '-', starts with a letter)\n"
        "  --template   template to copy (default: 2d)\n"
        "  --dir        parent directory (default: current directory)\n"
        "  --verify     compile the new project with apex build after copying\n"
        "  --json       print a machine-readable report\n");
}

namespace {

bool replaceInBytes(std::vector<unsigned char> &bytes, const std::string &needle,
                    const std::string &replacement)
{
    std::string text(bytes.begin(), bytes.end());
    std::size_t position = 0;
    bool changed = false;
    while ((position = text.find(needle, position)) != std::string::npos) {
        text.replace(position, needle.size(), replacement);
        position += replacement.size();
        changed = true;
    }
    if (changed) {
        bytes.assign(text.begin(), text.end());
    }
    return changed;
}

} // namespace

int runNew(const std::vector<std::string> &args)
{
    const std::vector<OptionSpec> specs = {
        {"--template", 0, true},
        {"--dir", 0, true},
        {"--verify", 0, false},
    };
    ParsedArgs parsed;
    std::string parseError;
    if (!parseArgs(args, specs, parsed, parseError)) {
        return failCommand("new", parsed.json, kExitUsage, parseError);
    }
    if (parsed.help) {
        printNewUsage();
        return kExitOk;
    }
    if (parsed.positionals.size() != 1u) {
        return failCommand("new", parsed.json, kExitUsage,
                           "nom de projet attendu (un seul argument)");
    }
    const std::string name = parsed.positionals[0];
    if (!isValidProjectName(name)) {
        return failCommand("new", parsed.json, kExitUsage,
                           "nom invalide: lettres, chiffres, '_' ou '-', commence par une lettre");
    }
    const std::string templateName = parsed.value("--template", "2d");
    if (templateName != "2d" && templateName != "3d" && templateName != "empty") {
        return failCommand("new", parsed.json, kExitUsage,
                           "template inconnu: " + templateName + " (2d, 3d ou empty)");
    }
    const std::string templates = templateRoot();
    if (templates.empty()) {
        return failCommand("new", parsed.json, kExitFailure,
                           "templates introuvables (definissez APEX_TEMPLATE_DIR)");
    }
    const std::string sourceTemplate = joinPath(templates, templateName);
    if (!directoryExists(sourceTemplate)) {
        return failCommand("new", parsed.json, kExitFailure,
                           "template introuvable: " + sourceTemplate);
    }
    const std::string parent = absolutePath(parsed.value("--dir", currentDir()));
    if (!directoryExists(parent) && !makeDirectories(parent)) {
        return failCommand("new", parsed.json, kExitFailure,
                           "impossible de creer le dossier parent: " + parent);
    }
    const std::string target = joinPath(parent, name);
    if (fileExists(target) || directoryExists(target)) {
        return failCommand("new", parsed.json, kExitFailure, "le dossier existe deja: " + target);
    }
    if (!makeDirectories(target)) {
        return failCommand("new", parsed.json, kExitFailure,
                           "impossible de creer le dossier: " + target);
    }

    std::vector<std::string> relativeFiles;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(sourceTemplate, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (it->is_regular_file(ec)) {
            const fs::path relative = fs::relative(it->path(), sourceTemplate, ec);
            if (!ec) {
                relativeFiles.push_back(relative.generic_string());
            }
        }
    }
    if (ec) {
        removePath(target);
        return failCommand("new", parsed.json, kExitFailure,
                           "lecture du template impossible: " + sourceTemplate);
    }
    std::sort(relativeFiles.begin(), relativeFiles.end());
    for (const std::string &relative : relativeFiles) {
        const std::string source = joinPath(sourceTemplate, relative);
        const std::string destination = joinPath(target, relative);
        std::vector<unsigned char> bytes;
        if (!readFileBytes(source, bytes)) {
            removePath(target);
            return failCommand("new", parsed.json, kExitFailure, "lecture impossible: " + source);
        }
        (void)replaceInBytes(bytes, "{{PROJECT_NAME}}", name);
        if (!writeFileBytes(destination, bytes.data(), bytes.size())) {
            removePath(target);
            return failCommand("new", parsed.json, kExitFailure,
                               "ecriture impossible: " + destination);
        }
    }

    bool verified = false;
    if (parsed.has("--verify")) {
        const std::string logPath = joinPath(target, ".apex-verify.log");
        const std::string command =
            shellQuote(executablePath()) + " build " + shellQuote(target);
        const int code = runCommand(command, currentDir(), logPath);
        if (code != 0) {
            return failCommand("new", parsed.json, kExitFailure,
                               "verification de compilation echouee (code " +
                                   std::to_string(code) + ", journal: " + logPath + ")");
        }
        verified = true;
        removePath(logPath);
    }

    if (parsed.json) {
        std::printf("{\"ok\":true,\"command\":\"new\",\"name\":%s,\"template\":%s,"
                    "\"path\":%s,\"files\":%zu,\"verified\":%s}\n",
                    jsonQuote(name).c_str(), jsonQuote(templateName).c_str(),
                    jsonQuote(target).c_str(), relativeFiles.size(),
                    verified ? "true" : "false");
        std::fflush(stdout);
        return kExitOk;
    }
    std::printf("apex new: projet %s cree dans %s (template %s, %zu fichiers)\n", name.c_str(),
                target.c_str(), templateName.c_str(), relativeFiles.size());
    if (verified) {
        std::printf("  compilation verifiee: ok\n");
    }
    std::printf("  etapes suivantes:\n    apex build %s\n    apex run %s\n", target.c_str(),
                target.c_str());
    return kExitOk;
}

} // namespace apex::tools
