#include "tools/cli.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <system_error>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

#ifndef APEX_ENGINE_SOURCE_DIR
#define APEX_ENGINE_SOURCE_DIR ""
#endif

namespace apex::tools {

namespace fs = std::filesystem;

namespace {

const std::vector<std::string> kEmptyValues;

std::string trim(const std::string &text)
{
    std::size_t begin = 0;
    while (begin < text.size() &&
           (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r' ||
            text[begin] == '\n')) {
        ++begin;
    }
    std::size_t end = text.size();
    while (end > begin &&
           (text[end - 1u] == ' ' || text[end - 1u] == '\t' || text[end - 1u] == '\r' ||
            text[end - 1u] == '\n')) {
        --end;
    }
    return text.substr(begin, end - begin);
}

bool parseValue(const std::vector<std::string> &tokens, std::size_t &index, std::string &out,
                const std::string &option, std::string &error)
{
    if (index + 1u >= tokens.size()) {
        error = "option " + option + ": valeur manquante";
        return false;
    }
    ++index;
    out = tokens[index];
    return true;
}

std::string normalizedPath(const fs::path &path)
{
    return path.generic_string();
}

} // namespace

bool ParsedArgs::has(const std::string &name) const
{
    const auto it = values.find(name);
    return it != values.end() && !it->second.empty();
}

std::string ParsedArgs::value(const std::string &name, const std::string &fallback) const
{
    const auto it = values.find(name);
    if (it == values.end() || it->second.empty()) {
        return fallback;
    }
    return it->second.front();
}

const std::vector<std::string> &ParsedArgs::all(const std::string &name) const
{
    const auto it = values.find(name);
    return it == values.end() ? kEmptyValues : it->second;
}

bool parseArgs(const std::vector<std::string> &tokens, const std::vector<OptionSpec> &specs,
               ParsedArgs &out, std::string &error)
{
    out = ParsedArgs{};
    error.clear();

    // Pre-scan so --json still shapes parse errors even when placed last.
    for (const std::string &token : tokens) {
        if (token == "--") {
            break;
        }
        if (token == "--json") {
            out.json = true;
        } else if (token == "--help" || token == "-h") {
            out.help = true;
        }
    }

    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const std::string &token = tokens[i];
        if (token == "--") {
            for (std::size_t j = i + 1u; j < tokens.size(); ++j) {
                out.passthrough.push_back(tokens[j]);
            }
            break;
        }
        if (token == "--json") {
            continue;
        }
        if (token == "--help" || token == "-h") {
            out.help = true;
            continue;
        }
        if (token.size() > 2u && token[0] == '-' && token[1] == '-') {
            std::string name = token;
            std::string inlineValue;
            bool hasInlineValue = false;
            const std::size_t equals = token.find('=');
            if (equals != std::string::npos) {
                name = token.substr(0, equals);
                inlineValue = token.substr(equals + 1u);
                hasInlineValue = true;
            }
            const OptionSpec *spec = nullptr;
            for (const OptionSpec &candidate : specs) {
                if (candidate.name == name) {
                    spec = &candidate;
                    break;
                }
            }
            if (spec == nullptr) {
                error = "option inconnue: " + name;
                return false;
            }
            if (spec->takesValue) {
                std::string value;
                if (hasInlineValue) {
                    value = inlineValue;
                } else if (!parseValue(tokens, i, value, spec->name, error)) {
                    return false;
                }
                out.values[spec->name].push_back(value);
            } else {
                if (hasInlineValue) {
                    error = "option sans valeur: " + spec->name;
                    return false;
                }
                out.values[spec->name].push_back("1");
            }
            continue;
        }
        if (token.size() >= 2u && token[0] == '-' && token[1] != '-') {
            const char shortName = token[1];
            const OptionSpec *spec = nullptr;
            for (const OptionSpec &candidate : specs) {
                if (candidate.shortName == shortName) {
                    spec = &candidate;
                    break;
                }
            }
            if (spec == nullptr) {
                error = "option inconnue: " + token;
                return false;
            }
            if (!spec->takesValue) {
                if (token.size() != 2u) {
                    error = "option sans valeur: " + token;
                    return false;
                }
                out.values[spec->name].push_back("1");
                continue;
            }
            std::string value;
            if (token.size() > 2u) {
                value = token.substr(2u);
            } else if (!parseValue(tokens, i, value, spec->name, error)) {
                return false;
            }
            out.values[spec->name].push_back(value);
            continue;
        }
        out.positionals.push_back(token);
    }
    return true;
}

std::string jsonEscape(const std::string &text)
{
    std::string out;
    out.reserve(text.size() + 8u);
    for (char c : text) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20u) {
                char buffer[8];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                              static_cast<unsigned>(static_cast<unsigned char>(c)));
                out += buffer;
            } else {
                out.push_back(c);
            }
            break;
        }
    }
    return out;
}

std::string jsonQuote(const std::string &text)
{
    return std::string("\"") + jsonEscape(text) + "\"";
}

void printJsonError(const std::string &command, int code, const std::string &message)
{
    std::printf("{\"ok\":false,\"command\":%s,\"exitCode\":%d,\"error\":%s}\n",
                jsonQuote(command).c_str(), code, jsonQuote(message).c_str());
    std::fflush(stdout);
}

int failCommand(const std::string &command, bool json, int code, const std::string &message)
{
    if (json) {
        printJsonError(command, code, message);
    } else {
        std::fprintf(stderr, "apex %s: %s\n", command.c_str(), message.c_str());
    }
    return code;
}

std::string hostPlatform()
{
#if defined(_WIN32)
    return "windows";
#elif defined(__APPLE__)
    return "macos";
#else
    return "linux";
#endif
}

std::string executablePath()
{
#if defined(_WIN32)
    char buffer[4096]{};
    const DWORD length = GetModuleFileNameA(nullptr, buffer, static_cast<DWORD>(sizeof(buffer)));
    if (length > 0 && length < sizeof(buffer)) {
        return normalizedPath(fs::absolute(fs::path(std::string(buffer, length))));
    }
#elif defined(__APPLE__)
    char buffer[4096]{};
    uint32_t size = static_cast<uint32_t>(sizeof(buffer));
    if (_NSGetExecutablePath(buffer, &size) == 0) {
        return normalizedPath(fs::absolute(fs::path(std::string(buffer))));
    }
#else
    char buffer[4096]{};
    const ssize_t length = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1u);
    if (length > 0) {
        buffer[length] = '\0';
        return normalizedPath(fs::absolute(fs::path(std::string(buffer))));
    }
#endif
    return normalizedPath(fs::absolute(fs::path("apex")));
}

std::string executableDir()
{
    return parentDir(executablePath());
}

std::string currentDir()
{
    std::error_code ec;
    const fs::path path = fs::current_path(ec);
    return ec ? std::string(".") : normalizedPath(path);
}

std::string absolutePath(const std::string &path)
{
    std::error_code ec;
    const fs::path base(path.empty() ? std::string(".") : path);
    const fs::path absolute = fs::absolute(base, ec);
    return normalizedPath((ec ? base : absolute).lexically_normal());
}

std::string joinPath(const std::string &left, const std::string &right)
{
    if (left.empty()) {
        return right;
    }
    if (right.empty()) {
        return left;
    }
    const fs::path joined = fs::path(left) / fs::path(right);
    return normalizedPath(joined.lexically_normal());
}

std::string parentDir(const std::string &path)
{
    const fs::path p(path);
    const fs::path parent = p.parent_path();
    return parent.empty() ? std::string(".") : normalizedPath(parent);
}

bool fileExists(const std::string &path)
{
    std::error_code ec;
    return fs::is_regular_file(path, ec);
}

bool directoryExists(const std::string &path)
{
    std::error_code ec;
    return fs::is_directory(path, ec);
}

bool readFileBytes(const std::string &path, std::vector<unsigned char> &out)
{
    out.clear();
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    if (std::fseek(file, 0, SEEK_END) != 0) {
        std::fclose(file);
        return false;
    }
    const long size = std::ftell(file);
    if (size < 0) {
        std::fclose(file);
        return false;
    }
    std::fseek(file, 0, SEEK_SET);
    out.resize(static_cast<std::size_t>(size));
    const std::size_t read =
        out.empty() ? 0u : std::fread(out.data(), 1, out.size(), file);
    std::fclose(file);
    return read == out.size();
}

bool readTextFile(const std::string &path, std::string &out)
{
    std::vector<unsigned char> bytes;
    if (!readFileBytes(path, bytes)) {
        return false;
    }
    out.assign(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    return true;
}

bool writeFileBytes(const std::string &path, const unsigned char *data, std::size_t size)
{
    const std::string parent = parentDir(path);
    if (!parent.empty() && parent != ".") {
        (void)makeDirectories(parent);
    }
    std::FILE *file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) {
        return false;
    }
    const std::size_t written = size == 0u ? 0u : std::fwrite(data, 1, size, file);
    const bool closed = std::fclose(file) == 0;
    return written == size && closed;
}

bool writeTextFile(const std::string &path, const std::string &text)
{
    return writeFileBytes(path, reinterpret_cast<const unsigned char *>(text.data()), text.size());
}

bool makeDirectories(const std::string &path)
{
    std::error_code ec;
    fs::create_directories(path, ec);
    return !ec || fs::is_directory(path, ec);
}

void removePath(const std::string &path)
{
    std::error_code ec;
    fs::remove_all(path, ec);
}

std::string engineRoot()
{
    const char *env = std::getenv("APEX_ROOT");
    if (env == nullptr || env[0] == '\0') {
        env = std::getenv("APEX_ENGINE_DIR");
    }
    auto validRoot = [](const std::string &root) -> bool {
        return root.size() > 0u && fileExists(joinPath(root, "CMakeLists.txt")) &&
               directoryExists(joinPath(root, "templates"));
    };
    if (env != nullptr && env[0] != '\0') {
        const std::string candidate = absolutePath(env);
        if (validRoot(candidate)) {
            return candidate;
        }
    }
    const std::string compiled = absolutePath(APEX_ENGINE_SOURCE_DIR);
    if (validRoot(compiled)) {
        return compiled;
    }
    std::string probe = executableDir();
    for (int depth = 0; depth < 5; ++depth) {
        if (validRoot(probe)) {
            return probe;
        }
        const std::string parent = parentDir(probe);
        if (parent == probe) {
            break;
        }
        probe = parent;
    }
    return std::string();
}

std::string templateRoot()
{
    const char *env = std::getenv("APEX_TEMPLATE_DIR");
    if (env != nullptr && env[0] != '\0') {
        const std::string candidate = absolutePath(env);
        if (directoryExists(candidate)) {
            return candidate;
        }
    }
    const std::string root = engineRoot();
    if (!root.empty()) {
        const std::string candidate = joinPath(root, "templates");
        if (directoryExists(candidate)) {
            return candidate;
        }
    }
    const std::string exeDir = executableDir();
    const std::vector<std::string> candidates = {
        joinPath(exeDir, "templates"),
        joinPath(parentDir(exeDir), "share/Renderbud/templates"),
        joinPath(exeDir, "../share/Renderbud/templates"),
    };
    for (const std::string &candidate : candidates) {
        if (directoryExists(candidate)) {
            return absolutePath(candidate);
        }
    }
    return std::string();
}

std::string shellQuote(const std::string &text)
{
#if defined(_WIN32)
    std::string out = "\"";
    for (char c : text) {
        if (c == '"') {
            out += "\\\"";
        } else {
            out.push_back(c);
        }
    }
    out += "\"";
    return out;
#else
    std::string out = "'";
    for (char c : text) {
        if (c == '\'') {
            out += "'\\''";
        } else {
            out.push_back(c);
        }
    }
    out += "'";
    return out;
#endif
}

int systemExitCode(int rawStatus)
{
    if (rawStatus == -1) {
        return 1;
    }
#if defined(_WIN32)
    return rawStatus;
#else
    if (WIFEXITED(rawStatus)) {
        return WEXITSTATUS(rawStatus);
    }
    if (WIFSIGNALED(rawStatus)) {
        return 128 + WTERMSIG(rawStatus);
    }
    return 1;
#endif
}

int runCommand(const std::string &command, const std::string &cwd, const std::string &logPath)
{
    std::string full = command;
    if (!logPath.empty()) {
        full += " > " + shellQuote(logPath) + " 2>&1";
    }
    std::error_code ec;
    std::string previous;
    bool moved = false;
    if (!cwd.empty() && absolutePath(cwd) != currentDir()) {
        previous = currentDir();
        fs::current_path(cwd, ec);
        moved = !ec;
        if (!moved) {
            return 1;
        }
    }
    std::fflush(stdout);
    std::fflush(stderr);
#ifdef _WIN32
    // cmd.exe strips the first quote of a command that starts with a quoted
    // path containing spaces; an outer pair of quotes keeps it intact.
    const std::string commandLine = "\"" + full + "\"";
    const int raw = std::system(commandLine.c_str());
#else
    const int raw = std::system(full.c_str());
#endif
    if (moved) {
        fs::current_path(previous, ec);
    }
    return systemExitCode(raw);
}

bool commandExists(const char *name)
{
    if (name == nullptr || name[0] == '\0') {
        return false;
    }
    std::string command;
#if defined(_WIN32)
    command = std::string("where ") + shellQuote(name) + " >nul 2>&1";
#else
    command = std::string("command -v ") + shellQuote(name) + " >/dev/null 2>&1";
#endif
    return std::system(command.c_str()) == 0;
}

bool setEnvValue(const char *name, const char *value)
{
    if (name == nullptr || value == nullptr) {
        return false;
    }
#if defined(_WIN32)
    return _putenv_s(name, value) == 0;
#else
    return setenv(name, value, 1) == 0;
#endif
}

void unsetEnvValue(const char *name)
{
    if (name == nullptr) {
        return;
    }
#if defined(_WIN32)
    (void)_putenv_s(name, "");
#else
    (void)unsetenv(name);
#endif
}

std::string formatMillis(double ms)
{
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.2f ms", ms);
    return buffer;
}

std::string trimText(const std::string &text)
{
    return trim(text);
}

std::vector<std::string> splitLines(const std::string &text)
{
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t newline = text.find('\n', start);
        std::string line = newline == std::string::npos ? text.substr(start)
                                                        : text.substr(start, newline - start);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(line);
        if (newline == std::string::npos) {
            break;
        }
        start = newline + 1u;
    }
    return lines;
}

} // namespace apex::tools
