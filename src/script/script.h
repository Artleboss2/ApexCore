#pragma once

// Public entry point of the scripting module: lexer/compiler, deterministic VM,
// host bindings and file hot reload.

#include "script/bindings.h"
#include "script/bytecode.h"
#include "script/compiler.h"
#include "script/error.h"
#include "script/hot_reload.h"
#include "script/lexer.h"
#include "script/value.h"
#include "script/vm.h"
