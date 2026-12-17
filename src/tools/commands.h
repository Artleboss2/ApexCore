#pragma once

// Command entry points for the apex CLI. Each command parses its own options,
// prints human or JSON output and returns an exit code (0 ok, 1 failure,
// 2 usage error).

#include <string>
#include <vector>

namespace apex::tools {

void printNewUsage();
void printBuildUsage();
void printRunUsage();
void printCookUsage();
void printCheckUsage();
void printBenchUsage();
void printShotUsage();
void printPackageUsage();

int runNew(const std::vector<std::string> &args);
int runBuild(const std::vector<std::string> &args);
int runRun(const std::vector<std::string> &args);
int runCook(const std::vector<std::string> &args);
int runCheck(const std::vector<std::string> &args);
int runBench(const std::vector<std::string> &args);
int runShot(const std::vector<std::string> &args);
int runPackage(const std::vector<std::string> &args);

} // namespace apex::tools
