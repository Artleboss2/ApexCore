// Headless CLI check: parser, help, exit codes, --json output, templates and
// the apex new/check workflow. The heavy compile/run path of the templates is
// exercised separately by the platform test scripts.

#include "tools/cli.h"
#include "tools/project.h"

#include <cstdio>
#include <string>
#include <vector>

#ifndef APEX_TOOLS_BIN
#define APEX_TOOLS_BIN "apex"
#endif

namespace {

using namespace apex::tools;

int gFailures = 0;
int gPassed = 0;

void check(bool condition, const char *label)
{
    if (condition) {
        ++gPassed;
    } else {
        ++gFailures;
        std::printf("FAIL  %s\n", label);
    }
}

bool contains(const std::string &text, const std::string &needle)
{
    return text.find(needle) != std::string::npos;
}

int runCli(const std::string &arguments, const std::string &logPath, std::string &output)
{
    removePath(logPath);
    const int code = runCommand(shellQuote(APEX_TOOLS_BIN) + " " + arguments, currentDir(),
                                logPath);
    output.clear();
    (void)readTextFile(logPath, output);
    return code;
}

void createProject(const std::string &name, const std::string &templateName,
                   const std::string &parent, const std::string &logPath)
{
    std::string output;
    const int code = runCli("new " + name + " --template " + templateName + " --dir " +
                                shellQuote(parent) + " --json",
                            logPath, output);
    check(code == 0, "apex new succeeds");
    check(contains(output, "\"ok\":true") && contains(output, "\"template\":\"" + templateName + "\""),
          "apex new json report");
    const std::string root = joinPath(parent, name);
    check(fileExists(joinPath(root, "CMakeLists.txt")), "template CMakeLists.txt");
    check(fileExists(joinPath(root, "main.cpp")), "template main.cpp");
    check(fileExists(joinPath(root, "scene.apex")), "template scene.apex");
    check(fileExists(joinPath(root, "apex.project")), "template apex.project");
    check(fileExists(joinPath(root, "README.md")), "template README.md");
    std::string mainText;
    (void)readTextFile(joinPath(root, "main.cpp"), mainText);
    check(contains(mainText, name) && !contains(mainText, "{{PROJECT_NAME}}"),
          "project placeholder replaced in main.cpp");
    std::string configText;
    (void)readTextFile(joinPath(root, "apex.project"), configText);
    check(contains(configText, "name=" + name), "project name written in apex.project");
    ProjectInfo info;
    std::string error;
    check(readProjectInfo(root, info, error) && info.name == name &&
              info.templateName == templateName && info.scene == "scene.apex",
          "apex.project parses back");
}

} // namespace

int main()
{
    const std::string temp = joinPath(executableDir(), "apex_tools_check_tmp");
    removePath(temp);
    check(makeDirectories(temp), "create check temp directory");
    const std::string logPath = joinPath(temp, "cli.log");

    std::string output;
    check(runCli("--version", logPath, output) == 0 && contains(output, "apex "),
          "apex --version");
    check(runCli("--help", logPath, output) == 0 && contains(output, "new") &&
              contains(output, "package") && contains(output, "Exit codes"),
          "apex --help lists commands and exit codes");
    check(runCli("help build", logPath, output) == 0 && contains(output, "--release"),
          "apex help build");
    check(runCli("build --help", logPath, output) == 0 && contains(output, "--target"),
          "apex build --help");
    check(runCli("cook --help", logPath, output) == 0 && contains(output, "--cache"),
          "apex cook --help");
    check(runCli("new --help", logPath, output) == 0 && contains(output, "--template"),
          "apex new --help");
    check(runCli("--help --json", logPath, output) == 0, "apex --help --json");
    check(runCli("nope", logPath, output) == 2, "unknown command exits 2");
    check(runCli("--json nope", logPath, output) == 2 && contains(output, "\"ok\":false") &&
              contains(output, "\"exitCode\":2") && contains(output, "\"error\""),
          "unknown command --json exits 2 with JSON error");
    check(runCli("build --nope", logPath, output) == 2, "unknown option exits 2");
    check(runCli("build --target macos-does-not-exist", logPath, output) == 2,
          "invalid target exits 2");
    check(runCli("new", logPath, output) == 2, "new without name exits 2");
    check(runCli("new 1bad", logPath, output) == 2, "new invalid name exits 2");
    check(runCli("new badtpl --template nope", logPath, output) == 2,
          "new invalid template exits 2");
    check(runCli("cook --nope", logPath, output) == 2, "cook unknown option exits 2");
    check(runCli("check --nope", logPath, output) == 2, "check unknown option exits 2");
    check(runCli("bench --nope", logPath, output) == 2, "bench unknown option exits 2");
    check(runCli("shot --nope", logPath, output) == 2, "shot unknown option exits 2");
    check(runCli("package --nope", logPath, output) == 2, "package unknown option exits 2");

    createProject("sample2d", "2d", temp, logPath);
    createProject("sample3d", "3d", temp, logPath);
    createProject("sampleempty", "empty", temp, logPath);

    output.clear();
    check(runCli("new sample2d --template 2d --dir " + shellQuote(temp), logPath, output) == 1,
          "existing project exits 1");
    check(runCli("new bad-name! --template 2d --dir " + shellQuote(temp), logPath, output) == 2,
          "invalid project name exits 2");

    const std::string sample2d = joinPath(temp, "sample2d");
    check(runCli("check " + shellQuote(sample2d) + " --json", logPath, output) == 0 &&
              contains(output, "\"ok\":true") && contains(output, "\"scenes\""),
          "apex check passes on the 2D template");
    check(runCli("check " + shellQuote(joinPath(temp, "sample3d")), logPath, output) == 0,
          "apex check passes on the 3D template");
    check(runCli("check " + shellQuote(joinPath(temp, "sampleempty")), logPath, output) == 0,
          "apex check passes on the empty template");

    const std::string badScene = joinPath(sample2d, "broken.apex");
    check(writeTextFile(badScene, "scene \"broken\" version 2\nentity 1 \"x\" parent 0\n"
                                  "  mesh nope material white\n"),
          "write broken scene");
    check(runCli("check " + shellQuote(sample2d) + " --scenes --json", logPath, output) == 1 &&
              contains(output, "\"ok\":false") && contains(output, "\"failed\":1"),
          "apex check reports broken scene and exits 1");
    removePath(badScene);

    check(runCli("build " + shellQuote(sample2d) + " --target " +
                     (hostPlatform() == "linux" ? "macos" : "linux"),
                 logPath, output) == 2,
          "cross target build rejected with exit 2");
    const std::string foreignPackage =
        hostPlatform() == "windows" ? "--deb" : (hostPlatform() == "linux" ? "--installer" : "--deb");
    check(runCli("package " + foreignPackage, logPath, output) == 2,
          "package rejects foreign generators with exit 2");
    const std::string layout = joinPath(sample2d, "build");
    check(!fileExists(layout), "no build produced by CLI contract checks");

    removePath(temp);
    if (gFailures == 0) {
        std::printf("[tools check] parser, help, exit codes, json, templates, new/check: "
                    "%d rules ok\n",
                    gPassed);
        return 0;
    }
    std::printf("[tools check] %d rule(s) failed (%d passed)\n", gFailures, gPassed);
    return 1;
}
