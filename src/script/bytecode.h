#pragma once

// Bytecode and program layout executed by the deterministic VM.

#include <string>
#include <vector>

#include "core/types.h"
#include "script/value.h"

namespace apex::script {

struct Constant {
    ValueType type = ValueType::Nil;
    bool boolean = false;
    f64 number = 0.0;
    std::string string;
};

enum class Op : u8 {
    LoadConst = 0,
    LoadNil,
    LoadTrue,
    LoadFalse,
    LoadLocal,
    StoreLocal,
    LoadGlobal,
    StoreGlobal,
    Pop,
    Dup,
    Dup2,
    GetField,
    SetField,
    GetIndex,
    SetIndex,
    NewTable,
    ArrayAppend,
    TableFieldSet,
    TableIndexSet,
    Add,
    Sub,
    Mul,
    Div,
    Mod,
    Neg,
    Not,
    Equal,
    NotEqual,
    Less,
    LessEqual,
    Greater,
    GreaterEqual,
    Jump,
    JumpIfFalse,
    JumpIfFalseKeep,
    JumpIfTrueKeep,
    Call,
    CallBuiltin,
    Return,
    ReturnNil,
};

struct Instruction {
    Op op = Op::LoadNil;
    u32 a = 0;
    u32 b = 0;
    i32 line = 0;
    i32 column = 0;
};

struct Function {
    std::string name;
    u32 arity = 0;
    u32 localCount = 0;
    i32 line = 0;
    i32 column = 0;
    std::vector<Instruction> code;
};

struct Program {
    std::string file;
    std::vector<Constant> constants;
    std::vector<Function> functions;
    Function init;
    std::vector<std::string> globalNames;
    std::vector<u8> globalConst;
};

[[nodiscard]] const char *opName(Op op) noexcept;

} // namespace apex::script
