#pragma once

// Shared helpers for the apex command line tool: argument parsing, JSON
// output, file and process helpers. No third-party dependency.

#include <map>
#include <string>
#include <vector>

namespace apex::tools {

inline constexpr int kExitOk = 0;
inline constexpr int kExitFailure = 1;
inline constexpr int kExitUsage = 2;

struct OptionSpec {
    std::string name;      // canonical long name, e.g. "--template"
    char shortName = 0;    // optional short name, e.g. 'j'
    bool takesValue = false;
};

struct ParsedArgs {
    bool json = false;
    bool help = false;
    std::vector<std::string> positionals;
    std::vector<std::string> passthrough; // tokens after "--"
    std::map<std::string, std::vector<std::string>> values;

    [[nodiscard]] bool has(const std::string &name) const;
    [[nodiscard]] std::string value(const std::string &name,
                                    const std::string &fallback = std::string()) const;
    [[nodiscard]] const std::vector<std::string> &all(const std::string &name) const;
};

// Parses command options. Recognises --json, --help and -h on every command,
// supports --name=value and "--" (the rest goes to passthrough).
[[nodiscard]] bool parseArgs(const std::vector<std::string> &tokens,
                             const std::vector<OptionSpec> &specs, ParsedArgs &out,
                             std::string &error);

[[nodiscard]] std::string jsonEscape(const std::string &text);
[[nodiscard]] std::string jsonQuote(const std::string &text);
void printJsonError(const std::string &command, int code, const std::string &message);
int failCommand(const std::string &command, bool json, int code, const std::string &message);

[[nodiscard]] std::string hostPlatform();
[[nodiscard]] std::string executablePath();
[[nodiscard]] std::string executableDir();
[[nodiscard]] std::string currentDir();
[[nodiscard]] std::string absolutePath(const std::string &path);
[[nodiscard]] std::string joinPath(const std::string &left, const std::string &right);
[[nodiscard]] std::string parentDir(const std::string &path);
[[nodiscard]] bool fileExists(const std::string &path);
[[nodiscard]] bool directoryExists(const std::string &path);
[[nodiscard]] bool readFileBytes(const std::string &path, std::vector<unsigned char> &out);
[[nodiscard]] bool readTextFile(const std::string &path, std::string &out);
[[nodiscard]] bool writeFileBytes(const std::string &path, const unsigned char *data,
                                  std::size_t size);
[[nodiscard]] bool writeTextFile(const std::string &path, const std::string &text);
[[nodiscard]] bool makeDirectories(const std::string &path);
void removePath(const std::string &path);

// Engine source root (directory with CMakeLists.txt and templates/) or "".
[[nodiscard]] std::string engineRoot();
// Directory containing the 2d/3d/empty templates, or "".
[[nodiscard]] std::string templateRoot();

[[nodiscard]] std::string shellQuote(const std::string &text);
[[nodiscard]] int systemExitCode(int rawStatus);
[[nodiscard]] int runCommand(const std::string &command, const std::string &cwd = std::string(),
                             const std::string &logPath = std::string());
[[nodiscard]] bool commandExists(const char *name);
[[nodiscard]] bool setEnvValue(const char *name, const char *value);
void unsetEnvValue(const char *name);

[[nodiscard]] std::string formatMillis(double ms);
[[nodiscard]] std::string trimText(const std::string &text);
[[nodiscard]] std::vector<std::string> splitLines(const std::string &text);

} // namespace apex::tools
