#pragma once

// Localized script errors and small formatting helpers shared by the lexer,
// compiler, VM and hot reloader.

#include <cstdarg>
#include <cstdio>
#include <string>

#include "core/types.h"

namespace apex::script {

inline std::string formatText(const char *fmt, ...)
{
    char buffer[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    return std::string(buffer);
}

struct ScriptError {
    bool set = false;
    std::string message;
    std::string file;
    std::string function;
    i32 line = 0;
    i32 column = 0;

    void clear() noexcept
    {
        set = false;
        message.clear();
        file.clear();
        function.clear();
        line = 0;
        column = 0;
    }

    [[nodiscard]] std::string format() const
    {
        if (!set) {
            return std::string();
        }
        std::string out = file.empty() ? std::string("<script>") : file;
        if (line > 0) {
            out += ":" + std::to_string(line) + ":" + std::to_string(column);
        }
        out += ": " + message;
        if (!function.empty()) {
            out += " (in " + function + ")";
        }
        return out;
    }
};

inline void setError(ScriptError &error, const char *file, const char *function, i32 line,
                     i32 column, const std::string &message)
{
    error.set = true;
    error.message = message;
    error.file = file != nullptr ? file : "";
    error.function = function != nullptr ? function : "";
    error.line = line;
    error.column = column;
}

inline void setErrorMessage(ScriptError &error, const std::string &message)
{
    error.set = true;
    error.message = message;
}

} // namespace apex::script
