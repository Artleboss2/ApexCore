#include "tools/project.h"

#include "tools/cli.h"

#include <cctype>

namespace apex::tools {

bool isValidProjectName(const std::string &name)
{
    if (name.empty() || name.size() > 48u) {
        return false;
    }
    const unsigned char first = static_cast<unsigned char>(name[0]);
    if (!std::isalpha(first)) {
        return false;
    }
    for (char c : name) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (!std::isalnum(u) && c != '_' && c != '-') {
            return false;
        }
    }
    return true;
}

bool readProjectInfo(const std::string &root, ProjectInfo &info, std::string &error)
{
    info = ProjectInfo{};
    info.root = absolutePath(root);
    const std::string configPath = joinPath(info.root, "apex.project");
    std::string text;
    if (!readTextFile(configPath, text)) {
        error = "fichier apex.project introuvable dans " + info.root +
                " (lancez apex new pour creer un projet)";
        return false;
    }
    bool headerSeen = false;
    const std::vector<std::string> lines = splitLines(text);
    for (const std::string &raw : lines) {
        const std::string line = trimText(raw);
        if (line.empty() || line[0] == '#') {
            continue;
        }
        if (!headerSeen) {
            if (line != "apexproject 1") {
                error = "apex.project: en-tete attendu: apexproject 1";
                return false;
            }
            headerSeen = true;
            continue;
        }
        const std::size_t equals = line.find('=');
        if (equals == std::string::npos) {
            error = "apex.project: ligne invalide: " + line;
            return false;
        }
        const std::string key = trimText(line.substr(0, equals));
        const std::string value = trimText(line.substr(equals + 1u));
        if (key == "name") {
            info.name = value;
        } else if (key == "template") {
            info.templateName = value;
        } else if (key == "scene") {
            info.scene = value;
        }
    }
    if (!headerSeen) {
        error = "apex.project: en-tete apexproject 1 manquant";
        return false;
    }
    if (!isValidProjectName(info.name)) {
        error = "apex.project: nom de projet invalide";
        return false;
    }
    if (info.scene.empty()) {
        info.scene = "scene.apex";
    }
    return true;
}

std::string projectBuildDir(const ProjectInfo &info)
{
    return joinPath(info.root, "build");
}

std::string projectExecutable(const ProjectInfo &info, const std::string &buildDir)
{
    std::string name = info.name;
#if defined(_WIN32)
    name += ".exe";
#endif
    return joinPath(buildDir, name);
}

} // namespace apex::tools
