#pragma once

// Small JSON DOM parser for glTF. Reports line and column on every error.

#include <string>
#include <utility>
#include <vector>

#include "assets/asset_error.h"
#include "core/types.h"

namespace apex::assets {

struct JsonValue {
    enum class Type : u32 {
        Null = 0,
        Bool,
        Number,
        String,
        Array,
        Object,
    };

    Type type = Type::Null;
    bool boolean = false;
    f64 number = 0.0;
    std::string string;
    std::vector<JsonValue> array;
    std::vector<std::pair<std::string, JsonValue>> object;

    [[nodiscard]] bool isNull() const noexcept { return type == Type::Null; }
    [[nodiscard]] bool isBool() const noexcept { return type == Type::Bool; }
    [[nodiscard]] bool isNumber() const noexcept { return type == Type::Number; }
    [[nodiscard]] bool isString() const noexcept { return type == Type::String; }
    [[nodiscard]] bool isArray() const noexcept { return type == Type::Array; }
    [[nodiscard]] bool isObject() const noexcept { return type == Type::Object; }

    [[nodiscard]] const JsonValue *find(const char *key) const noexcept;
    [[nodiscard]] const JsonValue *at(usize index) const noexcept;
    [[nodiscard]] f64 numberOr(f64 fallback) const noexcept;
    [[nodiscard]] bool boolOr(bool fallback) const noexcept;
};

[[nodiscard]] bool parseJson(const char *text, usize length, JsonValue &out,
                             AssetError *error = nullptr, const char *file = nullptr) noexcept;

} // namespace apex::assets
