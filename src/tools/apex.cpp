// apex command line entry point.
//
//   apex new/build/run/cook/check/bench/shot/package [options]
//
// Every command supports --help and --json. Exit code: 0 success, 1 command
// failure, 2 usage error.

#include "tools/commands.h"
#include "tools/cli.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#ifndef APEX_VERSION
#define APEX_VERSION "1.2.0"
#endif

namespace {

using namespace apex::tools;

void printGlobalUsage()
{
    std::printf(
        "usage: apex <command> [options]\n"
        "\n"
        "Project workflow:\n"
        "  new <name>       create a project from a template (2d, 3d, empty)\n"
        "  build [project]  cook assets and compile the project\n"
        "  run [project]    launch the built game (arguments after --)\n"
        "  cook [dir]       cook assets incrementally\n"
        "  check [project]  validate scenes, assets and scripts\n"
        "  bench [project]  measure frame time offscreen and compare a baseline\n"
        "  shot ...         capture a BMP or PNG frame\n"
        "  package          build the distribution packages for this OS\n"
        "\n"
        "Global options:\n"
        "  -h, --help       show this help (or apex <command> --help)\n"
        "  --version        print the version\n"
        "  --json           machine-readable output for every command\n"
        "\n"
        "Exit codes: 0 success, 1 failure, 2 usage error.\n"
        "Documentation: README.md / README.fr.md, section \"CLI, templates et packaging\".\n");
}

void printCommandHelp(const std::string &command)
{
    if (command == "new") {
        printNewUsage();
    } else if (command == "build") {
        printBuildUsage();
    } else if (command == "run") {
        printRunUsage();
    } else if (command == "cook") {
        printCookUsage();
    } else if (command == "check") {
        printCheckUsage();
    } else if (command == "bench") {
        printBenchUsage();
    } else if (command == "shot") {
        printShotUsage();
    } else if (command == "package") {
        printPackageUsage();
    }
}

} // namespace

int main(int argc, char **argv)
{
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }
    bool json = false;
    for (const std::string &arg : args) {
        if (arg == "--json") {
            json = true;
        }
    }
    std::size_t index = 0;
    while (index < args.size()) {
        const std::string &arg = args[index];
        if (arg == "--version") {
            std::printf("apex %s\n", APEX_VERSION);
            return kExitOk;
        }
        if (arg == "--help" || arg == "-h" || arg == "help") {
            if (arg == "help" && index + 1u < args.size()) {
                const std::string command = args[index + 1u];
                if (command != "new" && command != "build" && command != "run" &&
                    command != "cook" && command != "check" && command != "bench" &&
                    command != "shot" && command != "package") {
                    if (json) {
                        printJsonError("help", kExitUsage, "commande inconnue: " + command);
                    } else {
                        std::fprintf(stderr, "apex: commande inconnue: %s\n", command.c_str());
                    }
                    return kExitUsage;
                }
                printCommandHelp(command);
                return kExitOk;
            }
            printGlobalUsage();
            return kExitOk;
        }
        if (arg == "--json") {
            ++index;
            continue;
        }
        break;
    }
    if (index >= args.size()) {
        printGlobalUsage();
        return kExitUsage;
    }
    const std::string command = args[index];
    std::vector<std::string> commandArgs(args.begin() + static_cast<std::ptrdiff_t>(index + 1u),
                                         args.end());
    if (json && std::find(commandArgs.begin(), commandArgs.end(), "--json") ==
                    commandArgs.end()) {
        commandArgs.push_back("--json");
    }

    if (command == "new") {
        return runNew(commandArgs);
    }
    if (command == "build") {
        return runBuild(commandArgs);
    }
    if (command == "run") {
        return runRun(commandArgs);
    }
    if (command == "cook") {
        return runCook(commandArgs);
    }
    if (command == "check") {
        return runCheck(commandArgs);
    }
    if (command == "bench") {
        return runBench(commandArgs);
    }
    if (command == "shot") {
        return runShot(commandArgs);
    }
    if (command == "package") {
        return runPackage(commandArgs);
    }
    if (json) {
        printJsonError(command, kExitUsage, "commande inconnue (apex --help)");
    } else {
        std::fprintf(stderr, "apex: commande inconnue: %s (essayez: apex --help)\n",
                     command.c_str());
    }
    return kExitUsage;
}
