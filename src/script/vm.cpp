#include "script/vm.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>

#include "script/bindings.h"
#include "script/compiler.h"

namespace apex::script {

namespace {

bool isArrayIndex(const Value &key, usize &out) noexcept
{
    if (key.type != ValueType::Number) {
        return false;
    }
    const f64 n = key.number;
    if (!(n >= 1.0) || n > 1000000000.0) {
        return false;
    }
    const f64 rounded = std::floor(n);
    if (rounded != n) {
        return false;
    }
    out = static_cast<usize>(rounded - 1.0);
    return true;
}

} // namespace

u32 VM::internString(const std::string &text) noexcept
{
    for (usize i = 0; i < strings_.size(); ++i) {
        if (strings_[i] == text) {
            return static_cast<u32>(i);
        }
    }
    if (stringBytes_ + text.size() > limits_.maxStringBytes) {
        return std::numeric_limits<u32>::max();
    }
    strings_.push_back(text);
    stringBytes_ += text.size();
    return static_cast<u32>(strings_.size() - 1u);
}

Value VM::makeString(const std::string &text)
{
    const u32 id = internString(text);
    if (id == std::numeric_limits<u32>::max()) {
        return Value::nil();
    }
    return Value::makeString(id);
}

Value VM::makeTable(bool *ok)
{
    if (tables_.size() >= limits_.maxTables) {
        if (ok != nullptr) {
            *ok = false;
        }
        return Value::nil();
    }
    tables_.push_back(ScriptTable{});
    if (ok != nullptr) {
        *ok = true;
    }
    return Value::makeTable(static_cast<u32>(tables_.size() - 1u));
}

const std::string &VM::stringValue(u32 id) const noexcept
{
    static const std::string empty;
    return id < strings_.size() ? strings_[id] : empty;
}

const ScriptTable *VM::tableAt(u32 id) const noexcept
{
    return id < tables_.size() ? &tables_[id] : nullptr;
}

bool VM::truthy(const Value &value) const noexcept
{
    switch (value.type) {
    case ValueType::Nil: return false;
    case ValueType::Bool: return value.boolean;
    case ValueType::Number: return value.number != 0.0;
    case ValueType::String: return value.index < strings_.size() && !strings_[value.index].empty();
    case ValueType::Table: return true;
    }
    return false;
}

bool VM::valueEquals(const Value &a, const Value &b) const noexcept
{
    if (a.type != b.type) {
        return false;
    }
    switch (a.type) {
    case ValueType::Nil: return true;
    case ValueType::Bool: return a.boolean == b.boolean;
    case ValueType::Number: return a.number == b.number;
    case ValueType::String: return a.index == b.index;
    case ValueType::Table: return a.index == b.index;
    }
    return false;
}

bool VM::toString(const Value &value, std::string &out) const
{
    switch (value.type) {
    case ValueType::Nil: out = "nil"; return true;
    case ValueType::Bool: out = value.boolean ? "true" : "false"; return true;
    case ValueType::Number: {
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "%.15g", value.number);
        out = buffer;
        return true;
    }
    case ValueType::String: out = stringValue(value.index); return true;
    case ValueType::Table: out = "[table]"; return true;
    }
    out.clear();
    return false;
}

bool VM::tableLookup(const ScriptTable &table, const Value &key, Value &out) const noexcept
{
    usize index = 0;
    if (isArrayIndex(key, index)) {
        if (index < table.array.size()) {
            out = table.array[index];
            return true;
        }
    }
    if (key.type == ValueType::Nil) {
        return false;
    }
    for (const ScriptTableEntry &entry : table.entries) {
        if (valueEquals(entry.key, key)) {
            out = entry.value;
            return true;
        }
    }
    return false;
}

bool VM::keyExists(const ScriptTable &table, const Value &key) const noexcept
{
    Value ignored;
    return tableLookup(table, key, ignored);
}

bool VM::tableSetInternal(ScriptTable &table, const Value &key, const Value &value) noexcept
{
    if (key.type == ValueType::Nil) {
        return false;
    }
    usize index = 0;
    if (isArrayIndex(key, index)) {
        if (index < table.array.size()) {
            table.array[index] = value;
            return true;
        }
        if (index == table.array.size()) {
            // Replacing a sparse entry with the contiguous slot keeps the count.
            for (usize i = 0; i < table.entries.size(); ++i) {
                if (valueEquals(table.entries[i].key, key)) {
                    table.entries.erase(table.entries.begin() + static_cast<std::ptrdiff_t>(i));
                    --tableEntries_;
                    break;
                }
            }
            if (tableEntries_ >= limits_.maxTableEntries) {
                return false;
            }
            table.array.push_back(value);
            ++tableEntries_;
            return true;
        }
    }
    for (ScriptTableEntry &entry : table.entries) {
        if (valueEquals(entry.key, key)) {
            entry.value = value;
            return true;
        }
    }
    if (tableEntries_ >= limits_.maxTableEntries) {
        return false;
    }
    table.entries.push_back(ScriptTableEntry{key, value});
    ++tableEntries_;
    return true;
}

bool VM::tableAppendInternal(ScriptTable &table, const Value &value) noexcept
{
    if (tableEntries_ >= limits_.maxTableEntries) {
        return false;
    }
    const Value key = Value::makeNumber(static_cast<f64>(table.array.size() + 1u));
    for (usize i = 0; i < table.entries.size(); ++i) {
        if (valueEquals(table.entries[i].key, key)) {
            table.entries.erase(table.entries.begin() + static_cast<std::ptrdiff_t>(i));
            --tableEntries_;
            break;
        }
    }
    table.array.push_back(value);
    ++tableEntries_;
    return true;
}

bool VM::tableGet(const Value &tableValue, const Value &key, Value &out) const noexcept
{
    if (tableValue.type != ValueType::Table || tableValue.index >= tables_.size()) {
        return false;
    }
    return tableLookup(tables_[tableValue.index], key, out);
}

bool VM::tableGet(const Value &tableValue, const char *key, Value &out)
{
    if (key == nullptr) {
        return false;
    }
    const u32 id = internString(key);
    if (id == std::numeric_limits<u32>::max()) {
        return false;
    }
    return tableGet(tableValue, Value::makeString(id), out);
}

bool VM::tableSet(const Value &tableValue, const Value &key, const Value &value)
{
    if (tableValue.type != ValueType::Table || tableValue.index >= tables_.size()) {
        return false;
    }
    return tableSetInternal(tables_[tableValue.index], key, value);
}

bool VM::getGlobal(const char *name, Value &out) const noexcept
{
    if (name == nullptr) {
        return false;
    }
    for (usize i = 0; i < program_.globalNames.size(); ++i) {
        if (program_.globalNames[i] == name && i < globals_.size()) {
            out = globals_[i];
            return true;
        }
    }
    out = Value::nil();
    return false;
}

bool VM::setGlobal(const char *name, const Value &value) noexcept
{
    if (name == nullptr) {
        return false;
    }
    for (usize i = 0; i < program_.globalNames.size(); ++i) {
        if (program_.globalNames[i] == name && i < globals_.size()) {
            globals_[i] = value;
            return true;
        }
    }
    return false;
}

bool VM::getNumber(const char *name, f64 &out) const noexcept
{
    Value value;
    if (!getGlobal(name, value) || value.type != ValueType::Number) {
        return false;
    }
    out = value.number;
    return true;
}

bool VM::getBool(const char *name, bool &out) const noexcept
{
    Value value;
    if (!getGlobal(name, value) || value.type != ValueType::Bool) {
        return false;
    }
    out = value.boolean;
    return true;
}

bool VM::getString(const char *name, std::string &out) const
{
    Value value;
    if (!getGlobal(name, value) || value.type != ValueType::String) {
        return false;
    }
    out = stringValue(value.index);
    return true;
}

bool VM::hasFunction(const char *name) const noexcept
{
    if (name == nullptr) {
        return false;
    }
    for (const Function &function : program_.functions) {
        if (function.name == name) {
            return true;
        }
    }
    return false;
}

Value VM::nextRandom() noexcept
{
    u64 x = rngState_;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    rngState_ = x;
    const u64 r = x * 2685821657736338717ULL;
    const f64 value = static_cast<f64>(r >> 11) * (1.0 / 9007199254740992.0);
    return Value::makeNumber(value);
}

void VM::appendLog(const std::string &text)
{
    log_ += text;
}

bool VM::load(const char *source, const char *file, ScriptError *error)
{
    ScriptError localError;
    Program newProgram;
    if (!compileScript(source, file, newProgram, localError)) {
        lastError_ = localError;
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }
    tables_.clear();
    strings_.clear();
    stringBytes_ = 0;
    tableEntries_ = 0;
    rngState_ = 0x9E3779B97F4A7C15ULL;
    log_.clear();
    program_ = std::move(newProgram);
    globals_.assign(program_.globalNames.size(), Value::nil());
    reloadCount_ = 0;
    loaded_ = true;
    lastError_.clear();
    prepareScratch();
    Value ignored;
    if (!execute(program_.init, nullptr, 0u, ignored, localError)) {
        loaded_ = false;
        lastError_ = localError;
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

bool VM::reload(const char *source, const char *file, ScriptError *error)
{
    if (!loaded_) {
        return load(source, file, error);
    }
    ScriptError localError;
    Program newProgram;
    if (!compileScript(source, file, newProgram, localError)) {
        lastError_ = localError;
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }

    const Program oldProgram = program_;
    const std::vector<Value> oldGlobals = globals_;
    const usize oldTableCount = tables_.size();
    const usize oldStringCount = strings_.size();
    const usize oldStringBytes = stringBytes_;
    const usize oldTableEntries = tableEntries_;
    const u64 oldRng = rngState_;

    program_ = std::move(newProgram);
    globals_.assign(program_.globalNames.size(), Value::nil());
    prepareScratch();
    Value ignored;
    const bool initOk = execute(program_.init, nullptr, 0u, ignored, localError);
    if (!initOk) {
        program_ = oldProgram;
        globals_ = oldGlobals;
        tables_.resize(oldTableCount);
        strings_.resize(oldStringCount);
        stringBytes_ = oldStringBytes;
        tableEntries_ = oldTableEntries;
        rngState_ = oldRng;
        lastError_ = localError;
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }

    // Preserve every existing global whose name is still declared. New globals
    // keep the value computed by the new top-level initializers.
    for (usize i = 0; i < oldProgram.globalNames.size() && i < oldGlobals.size(); ++i) {
        for (usize j = 0; j < program_.globalNames.size(); ++j) {
            if (program_.globalNames[j] == oldProgram.globalNames[i]) {
                globals_[j] = oldGlobals[i];
                break;
            }
        }
    }
    ++reloadCount_;
    lastError_.clear();
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

void VM::prepareScratch() noexcept
{
    const u32 maxFrames = limits_.maxFrames > 0u ? limits_.maxFrames : 1u;
    usize maxLocals = program_.init.localCount;
    for (const Function &fn : program_.functions) {
        if (fn.localCount > maxLocals) {
            maxLocals = fn.localCount;
        }
    }
    frameScratch_.resize(maxFrames);
    for (Frame &frame : frameScratch_) {
        frame.locals.reserve(maxLocals);
    }
    stackScratch_.reserve(256u);
    frameCount_ = 0u;
}

bool VM::call(const char *function, const std::vector<Value> &args, Value &result,
              ScriptError *error)
{
    return call(function, args.empty() ? nullptr : args.data(), args.size(), result, error);
}

bool VM::call(const char *function, const Value *args, usize argc, Value &result,
              ScriptError *error)
{
    ScriptError localError;
    if (!loaded_) {
        setError(localError, program_.file.c_str(), nullptr, 0, 0, "no script loaded");
        lastError_ = localError;
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }
    if (function == nullptr) {
        setError(localError, program_.file.c_str(), nullptr, 0, 0, "null function name");
        lastError_ = localError;
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }
    const Function *found = nullptr;
    for (const Function &candidate : program_.functions) {
        if (candidate.name == function) {
            found = &candidate;
            break;
        }
    }
    if (found == nullptr) {
        setError(localError, program_.file.c_str(), nullptr, 0, 0,
                 formatText("function '%s' not found", function));
        lastError_ = localError;
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }
    if (argc != found->arity) {
        setError(localError, program_.file.c_str(), found->name.c_str(), found->line,
                 found->column,
                 formatText("function '%s' expects %u arguments, got %u", function,
                            static_cast<unsigned>(found->arity),
                            static_cast<unsigned>(argc)));
        lastError_ = localError;
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }
    if (!execute(*found, args, argc, result, localError)) {
        lastError_ = localError;
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }
    lastError_.clear();
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

bool VM::call(const char *function, Value &result, ScriptError *error)
{
    return call(function, nullptr, 0u, result, error);
}

bool VM::call(const char *function, ScriptError *error)
{
    Value ignored;
    return call(function, nullptr, 0u, ignored, error);
}

bool VM::execute(const Function &function, const Value *args, usize argc, Value &result,
                 ScriptError &error)
{
    result = Value::nil();
    steps_ = 0;
    lastStepCount_ = 0;
    const u32 maxFrames = limits_.maxFrames > 0u ? limits_.maxFrames : 1u;
    if (frameScratch_.size() < maxFrames) {
        prepareScratch();
    }
    if (stackScratch_.capacity() < 256u) {
        stackScratch_.reserve(256u);
    }
    std::vector<Value> &stack = stackScratch_;
    stack.clear();
    frameCount_ = 1u;
    Frame &first = frameScratch_[0];
    first.function = &function;
    first.ip = 0;
    first.stackBase = 0;
    first.locals.assign(function.localCount, Value::nil());
    for (usize i = 0; i < argc && i < first.locals.size(); ++i) {
        if (args != nullptr) {
            first.locals[i] = args[i];
        }
    }

    bool ok = true;
    while (ok) {
        if (frameCount_ == 0u) {
            setError(error, program_.file.c_str(), nullptr, 0, 0, "internal: empty call stack");
            ok = false;
            break;
        }
        Frame &frame = frameScratch_[frameCount_ - 1u];
        if (frame.ip >= frame.function->code.size()) {
            setError(error, program_.file.c_str(), frame.function->name.c_str(),
                     frame.function->line, frame.function->column,
                     "function ended without a return");
            ok = false;
            break;
        }
        const Instruction instr = frame.function->code[frame.ip++];
        auto fail = [&](const std::string &message) {
            setError(error, program_.file.c_str(), frame.function->name.c_str(), instr.line,
                     instr.column, message);
            ok = false;
        };
        if (++steps_ > limits_.maxSteps) {
            fail(formatText("step limit exceeded (%llu steps)",
                            static_cast<unsigned long long>(limits_.maxSteps)));
            break;
        }
        switch (instr.op) {
        case Op::LoadConst: {
            if (instr.a >= program_.constants.size()) {
                fail("invalid constant index");
                break;
            }
            const Constant &constant = program_.constants[instr.a];
            if (constant.type == ValueType::Number) {
                stack.push_back(Value::makeNumber(constant.number));
            } else if (constant.type == ValueType::String) {
                const u32 id = internString(constant.string);
                if (id == std::numeric_limits<u32>::max()) {
                    fail("string limit exceeded");
                    break;
                }
                stack.push_back(Value::makeString(id));
            } else {
                stack.push_back(Value::nil());
            }
            break;
        }
        case Op::LoadNil: stack.push_back(Value::nil()); break;
        case Op::LoadTrue: stack.push_back(Value::makeBool(true)); break;
        case Op::LoadFalse: stack.push_back(Value::makeBool(false)); break;
        case Op::LoadLocal:
            if (instr.a >= frame.locals.size()) {
                fail("invalid local slot");
                break;
            }
            stack.push_back(frame.locals[instr.a]);
            break;
        case Op::StoreLocal:
            if (instr.a >= frame.locals.size() || stack.empty()) {
                fail("invalid local store");
                break;
            }
            frame.locals[instr.a] = stack.back();
            stack.pop_back();
            break;
        case Op::LoadGlobal:
            if (instr.a >= globals_.size()) {
                fail("invalid global index");
                break;
            }
            stack.push_back(globals_[instr.a]);
            break;
        case Op::StoreGlobal:
            if (instr.a >= globals_.size() || stack.empty()) {
                fail("invalid global store");
                break;
            }
            globals_[instr.a] = stack.back();
            stack.pop_back();
            break;
        case Op::Pop:
            if (stack.empty()) {
                fail("stack underflow");
                break;
            }
            stack.pop_back();
            break;
        case Op::Dup:
            if (stack.empty()) {
                fail("stack underflow");
                break;
            }
            stack.push_back(stack.back());
            break;
        case Op::Dup2:
            if (stack.size() < 2u) {
                fail("stack underflow");
                break;
            }
            stack.push_back(stack[stack.size() - 2u]);
            stack.push_back(stack[stack.size() - 2u]);
            break;
        case Op::GetField: {
            if (stack.empty() || instr.a >= program_.constants.size()) {
                fail("invalid field access");
                break;
            }
            const Value object = stack.back();
            stack.pop_back();
            if (object.type != ValueType::Table || object.index >= tables_.size()) {
                fail("field access on a non-table value");
                break;
            }
            const u32 keyId = internString(program_.constants[instr.a].string);
            if (keyId == std::numeric_limits<u32>::max()) {
                fail("string limit exceeded");
                break;
            }
            Value found;
            if (tableLookup(tables_[object.index], Value::makeString(keyId), found)) {
                stack.push_back(found);
            } else {
                stack.push_back(Value::nil());
            }
            break;
        }
        case Op::SetField: {
            if (stack.size() < 2u || instr.a >= program_.constants.size()) {
                fail("invalid field assignment");
                break;
            }
            const Value value = stack.back();
            stack.pop_back();
            const Value object = stack.back();
            stack.pop_back();
            if (object.type != ValueType::Table || object.index >= tables_.size()) {
                fail("field assignment on a non-table value");
                break;
            }
            const u32 keyId = internString(program_.constants[instr.a].string);
            if (keyId == std::numeric_limits<u32>::max()) {
                fail("string limit exceeded");
                break;
            }
            if (!tableSetInternal(tables_[object.index], Value::makeString(keyId), value)) {
                fail("table entry limit exceeded");
            }
            break;
        }
        case Op::GetIndex: {
            if (stack.size() < 2u) {
                fail("stack underflow");
                break;
            }
            const Value key = stack.back();
            stack.pop_back();
            const Value object = stack.back();
            stack.pop_back();
            if (object.type != ValueType::Table || object.index >= tables_.size()) {
                fail("index access on a non-table value");
                break;
            }
            Value found;
            if (tableLookup(tables_[object.index], key, found)) {
                stack.push_back(found);
            } else {
                stack.push_back(Value::nil());
            }
            break;
        }
        case Op::SetIndex: {
            if (stack.size() < 3u) {
                fail("stack underflow");
                break;
            }
            const Value value = stack.back();
            stack.pop_back();
            const Value key = stack.back();
            stack.pop_back();
            const Value object = stack.back();
            stack.pop_back();
            if (object.type != ValueType::Table || object.index >= tables_.size()) {
                fail("index assignment on a non-table value");
                break;
            }
            if (key.type == ValueType::Nil) {
                fail("table key cannot be nil");
                break;
            }
            if (!tableSetInternal(tables_[object.index], key, value)) {
                fail("table entry limit exceeded");
            }
            break;
        }
        case Op::NewTable: {
            bool created = false;
            const Value table = makeTable(&created);
            if (!created) {
                fail("table limit exceeded");
                break;
            }
            stack.push_back(table);
            break;
        }
        case Op::ArrayAppend: {
            if (stack.size() < 2u) {
                fail("stack underflow");
                break;
            }
            const Value value = stack.back();
            stack.pop_back();
            const Value table = stack.back();
            if (table.type != ValueType::Table || table.index >= tables_.size()) {
                fail("array append on a non-table value");
                break;
            }
            if (!tableAppendInternal(tables_[table.index], value)) {
                fail("table entry limit exceeded");
            }
            break;
        }
        case Op::TableFieldSet: {
            if (stack.size() < 2u || instr.a >= program_.constants.size()) {
                fail("invalid table field");
                break;
            }
            const Value value = stack.back();
            stack.pop_back();
            const Value table = stack.back();
            if (table.type != ValueType::Table || table.index >= tables_.size()) {
                fail("table literal field on a non-table value");
                break;
            }
            const u32 keyId = internString(program_.constants[instr.a].string);
            if (keyId == std::numeric_limits<u32>::max()) {
                fail("string limit exceeded");
                break;
            }
            if (!tableSetInternal(tables_[table.index], Value::makeString(keyId), value)) {
                fail("table entry limit exceeded");
            }
            break;
        }
        case Op::TableIndexSet: {
            if (stack.size() < 3u) {
                fail("stack underflow");
                break;
            }
            const Value value = stack.back();
            stack.pop_back();
            const Value key = stack.back();
            stack.pop_back();
            const Value table = stack.back();
            if (table.type != ValueType::Table || table.index >= tables_.size()) {
                fail("table literal key on a non-table value");
                break;
            }
            if (key.type == ValueType::Nil) {
                fail("table key cannot be nil");
                break;
            }
            if (!tableSetInternal(tables_[table.index], key, value)) {
                fail("table entry limit exceeded");
            }
            break;
        }
        case Op::Add:
        case Op::Sub:
        case Op::Mul:
        case Op::Div:
        case Op::Mod:
        case Op::Less:
        case Op::LessEqual:
        case Op::Greater:
        case Op::GreaterEqual:
        case Op::Equal:
        case Op::NotEqual: {
            if (stack.size() < 2u) {
                fail("stack underflow");
                break;
            }
            const Value right = stack.back();
            stack.pop_back();
            const Value left = stack.back();
            stack.pop_back();
            if (instr.op == Op::Equal || instr.op == Op::NotEqual) {
                const bool equal = valueEquals(left, right);
                stack.push_back(Value::makeBool(instr.op == Op::Equal ? equal : !equal));
                break;
            }
            if (instr.op == Op::Add && left.type == ValueType::String &&
                right.type == ValueType::String) {
                const u32 id = internString(stringValue(left.index) + stringValue(right.index));
                if (id == std::numeric_limits<u32>::max()) {
                    fail("string limit exceeded");
                    break;
                }
                stack.push_back(Value::makeString(id));
                break;
            }
            if (left.type == ValueType::Number && right.type == ValueType::Number) {
                const f64 a = left.number;
                const f64 b = right.number;
                switch (instr.op) {
                case Op::Add: stack.push_back(Value::makeNumber(a + b)); break;
                case Op::Sub: stack.push_back(Value::makeNumber(a - b)); break;
                case Op::Mul: stack.push_back(Value::makeNumber(a * b)); break;
                case Op::Div:
                    if (b == 0.0) {
                        fail("division by zero");
                        break;
                    }
                    stack.push_back(Value::makeNumber(a / b));
                    break;
                case Op::Mod:
                    if (b == 0.0) {
                        fail("modulo by zero");
                        break;
                    }
                    stack.push_back(Value::makeNumber(std::fmod(a, b)));
                    break;
                case Op::Less: stack.push_back(Value::makeBool(a < b)); break;
                case Op::LessEqual: stack.push_back(Value::makeBool(a <= b)); break;
                case Op::Greater: stack.push_back(Value::makeBool(a > b)); break;
                case Op::GreaterEqual: stack.push_back(Value::makeBool(a >= b)); break;
                default: break;
                }
                break;
            }
            if (left.type == ValueType::String && right.type == ValueType::String) {
                const std::string &a = stringValue(left.index);
                const std::string &b = stringValue(right.index);
                switch (instr.op) {
                case Op::Less: stack.push_back(Value::makeBool(a < b)); break;
                case Op::LessEqual: stack.push_back(Value::makeBool(a <= b)); break;
                case Op::Greater: stack.push_back(Value::makeBool(a > b)); break;
                case Op::GreaterEqual: stack.push_back(Value::makeBool(a >= b)); break;
                default: break;
                }
                break;
            }
            switch (instr.op) {
            case Op::Add: fail("operator '+' expects two numbers or two strings"); break;
            case Op::Sub: fail("operator '-' expects two numbers"); break;
            case Op::Mul: fail("operator '*' expects two numbers"); break;
            case Op::Div: fail("operator '/' expects two numbers"); break;
            case Op::Mod: fail("operator '%' expects two numbers"); break;
            default: fail("comparison expects two numbers or two strings"); break;
            }
            break;
        }
        case Op::Neg: {
            if (stack.empty()) {
                fail("stack underflow");
                break;
            }
            const Value value = stack.back();
            stack.pop_back();
            if (value.type != ValueType::Number) {
                fail("unary '-' expects a number");
                break;
            }
            stack.push_back(Value::makeNumber(-value.number));
            break;
        }
        case Op::Not: {
            if (stack.empty()) {
                fail("stack underflow");
                break;
            }
            const Value value = stack.back();
            stack.pop_back();
            stack.push_back(Value::makeBool(!truthy(value)));
            break;
        }
        case Op::Jump:
            if (instr.a >= frame.function->code.size()) {
                fail("invalid jump target");
                break;
            }
            frame.ip = instr.a;
            break;
        case Op::JumpIfFalse: {
            if (stack.empty()) {
                fail("stack underflow");
                break;
            }
            const Value value = stack.back();
            stack.pop_back();
            if (!truthy(value)) {
                if (instr.a >= frame.function->code.size()) {
                    fail("invalid jump target");
                    break;
                }
                frame.ip = instr.a;
            }
            break;
        }
        case Op::JumpIfFalseKeep: {
            if (stack.empty()) {
                fail("stack underflow");
                break;
            }
            if (!truthy(stack.back())) {
                if (instr.a >= frame.function->code.size()) {
                    fail("invalid jump target");
                    break;
                }
                frame.ip = instr.a;
            } else {
                stack.pop_back();
            }
            break;
        }
        case Op::JumpIfTrueKeep: {
            if (stack.empty()) {
                fail("stack underflow");
                break;
            }
            if (truthy(stack.back())) {
                if (instr.a >= frame.function->code.size()) {
                    fail("invalid jump target");
                    break;
                }
                frame.ip = instr.a;
            } else {
                stack.pop_back();
            }
            break;
        }
        case Op::Call: {
            if (instr.a >= program_.functions.size()) {
                fail("invalid function index");
                break;
            }
            const Function &target = program_.functions[instr.a];
            const u32 argc = instr.b;
            if (argc != target.arity) {
                fail(formatText("function '%s' expects %u arguments, got %u",
                                target.name.c_str(), static_cast<unsigned>(target.arity),
                                static_cast<unsigned>(argc)));
                break;
            }
            if (frameCount_ >= limits_.maxFrames || frameCount_ >= frameScratch_.size()) {
                fail(formatText("call depth limit exceeded (%u frames)", limits_.maxFrames));
                break;
            }
            if (stack.size() < argc) {
                fail("stack underflow");
                break;
            }
            Frame &next = frameScratch_[frameCount_];
            next.function = &target;
            next.ip = 0;
            next.stackBase = stack.size() - argc;
            next.locals.assign(target.localCount, Value::nil());
            for (u32 i = 0; i < argc; ++i) {
                next.locals[i] = stack[next.stackBase + i];
            }
            stack.resize(next.stackBase);
            ++frameCount_;
            break;
        }
        case Op::CallBuiltin: {
            const BuiltinInfo *info = builtinAt(instr.a);
            if (info == nullptr) {
                fail("invalid builtin index");
                break;
            }
            const u32 argc = instr.b;
            if (stack.size() < argc) {
                fail("stack underflow");
                break;
            }
            ScriptError builtinError;
            builtinError.file = program_.file;
            builtinError.function = frame.function->name;
            builtinError.line = instr.line;
            builtinError.column = instr.column;
            Value builtinResult = Value::nil();
            const Value *argsPtr = argc > 0 ? &stack[stack.size() - argc] : nullptr;
            if (!callBuiltin(*this, instr.a, argsPtr, argc, builtinResult, builtinError)) {
                if (!builtinError.set) {
                    builtinError.set = true;
                    builtinError.message = "builtin failed";
                }
                if (builtinError.line == 0) {
                    builtinError.file = program_.file;
                    builtinError.function = frame.function->name;
                    builtinError.line = instr.line;
                    builtinError.column = instr.column;
                }
                error = builtinError;
                ok = false;
                break;
            }
            stack.resize(stack.size() - argc);
            stack.push_back(builtinResult);
            break;
        }
        case Op::Return: {
            if (stack.empty()) {
                fail("stack underflow");
                break;
            }
            const Value value = stack.back();
            stack.pop_back();
            if (frameCount_ == 1u) {
                result = value;
                stack.clear();
                frameCount_ = 0u;
                lastStepCount_ = steps_;
                return true;
            }
            const usize base = frameScratch_[frameCount_ - 1u].stackBase;
            --frameCount_;
            stack.resize(base);
            stack.push_back(value);
            break;
        }
        case Op::ReturnNil: {
            if (frameCount_ == 1u) {
                result = Value::nil();
                stack.clear();
                frameCount_ = 0u;
                lastStepCount_ = steps_;
                return true;
            }
            const usize base = frameScratch_[frameCount_ - 1u].stackBase;
            --frameCount_;
            stack.resize(base);
            stack.push_back(Value::nil());
            break;
        }
        }
    }
    stack.clear();
    frameCount_ = 0u;
    lastStepCount_ = steps_;
    return false;
}

} // namespace apex::script
