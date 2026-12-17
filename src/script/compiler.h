#pragma once

// Lexer + recursive descent parser + bytecode compiler for ApexScript.
// compileScript is the single entry point used by the VM and by tests.

#include <string>

#include "script/bytecode.h"
#include "script/error.h"

namespace apex::script {

[[nodiscard]] bool compileScript(const char *source, const char *file, Program &program,
                                 ScriptError &error);

} // namespace apex::script
