#pragma once

// Runtime values of the scripting language: nil, bool, number, string and
// table. Strings and tables are referenced by index into pools owned by the VM.

#include "core/types.h"

namespace apex::script {

enum class ValueType : u8 {
    Nil = 0,
    Bool,
    Number,
    String,
    Table,
};

struct Value {
    ValueType type = ValueType::Nil;
    bool boolean = false;
    f64 number = 0.0;
    u32 index = 0;

    [[nodiscard]] static constexpr Value nil() noexcept { return Value{}; }
    [[nodiscard]] static constexpr Value makeBool(bool b) noexcept
    {
        Value v;
        v.type = ValueType::Bool;
        v.boolean = b;
        return v;
    }
    [[nodiscard]] static constexpr Value makeNumber(f64 n) noexcept
    {
        Value v;
        v.type = ValueType::Number;
        v.number = n;
        return v;
    }
    [[nodiscard]] static constexpr Value makeString(u32 id) noexcept
    {
        Value v;
        v.type = ValueType::String;
        v.index = id;
        return v;
    }
    [[nodiscard]] static constexpr Value makeTable(u32 id) noexcept
    {
        Value v;
        v.type = ValueType::Table;
        v.index = id;
        return v;
    }
};

[[nodiscard]] inline const char *valueTypeName(ValueType type) noexcept
{
    switch (type) {
    case ValueType::Nil: return "nil";
    case ValueType::Bool: return "bool";
    case ValueType::Number: return "number";
    case ValueType::String: return "string";
    case ValueType::Table: return "table";
    }
    return "unknown";
}

[[nodiscard]] inline bool isNil(const Value &value) noexcept
{
    return value.type == ValueType::Nil;
}

[[nodiscard]] inline bool isBool(const Value &value) noexcept
{
    return value.type == ValueType::Bool;
}

[[nodiscard]] inline bool isNumber(const Value &value) noexcept
{
    return value.type == ValueType::Number;
}

[[nodiscard]] inline bool isString(const Value &value) noexcept
{
    return value.type == ValueType::String;
}

[[nodiscard]] inline bool isTable(const Value &value) noexcept
{
    return value.type == ValueType::Table;
}

} // namespace apex::script
