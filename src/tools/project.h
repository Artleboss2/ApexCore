#pragma once

// Project description read from apex.project, written by apex new.

#include <string>

namespace apex::tools {

struct ProjectInfo {
    std::string root;
    std::string name;
    std::string templateName;
    std::string scene = "scene.apex";
};

[[nodiscard]] bool isValidProjectName(const std::string &name);
[[nodiscard]] bool readProjectInfo(const std::string &root, ProjectInfo &info,
                                   std::string &error);
[[nodiscard]] std::string projectBuildDir(const ProjectInfo &info);
[[nodiscard]] std::string projectExecutable(const ProjectInfo &info, const std::string &buildDir);

} // namespace apex::tools
