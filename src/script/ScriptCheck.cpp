// Headless scripting check: lexer, parser/compiler, bytecode VM, simple types
// and tables, deterministic execution, sandbox limits, localized errors, host
// bindings (world/entities, input, audio, UI), hot reload with state retention
// and the full gameplay example script.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

#include "assets/io.h"
#include "core/arena.h"
#include "core/world.h"
#include "script/script.h"
#include "ui/ui.h"

namespace {

using namespace apex;
using namespace apex::script;

u32 gFailures = 0;
u32 gChecks = 0;

void check(bool condition, const char *name) noexcept
{
    ++gChecks;
    if (!condition) {
        ++gFailures;
        std::printf("FAIL: %s\n", name);
    }
}

bool near(f64 a, f64 b, f64 epsilon = 1e-6) noexcept
{
    return std::fabs(a - b) <= epsilon;
}

bool nearF(f32 a, f32 b, f32 epsilon = 1e-4f) noexcept
{
    return std::fabs(a - b) <= epsilon;
}

bool contains(const std::string &text, const char *part) noexcept
{
    return text.find(part) != std::string::npos;
}

bool readTextFile(const std::string &path, std::string &out)
{
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    out.clear();
    char buffer[4096];
    usize read = 0;
    while ((read = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        out.append(buffer, read);
    }
    const bool ok = std::ferror(file) == 0;
    std::fclose(file);
    return ok;
}

bool writeTextFile(const std::string &path, const std::string &text)
{
    std::FILE *file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) {
        return false;
    }
    const bool ok = std::fwrite(text.data(), 1, text.size(), file) == text.size();
    std::fclose(file);
    return ok;
}

Entity findEntityByName(World &world, const char *name)
{
    for (u32 slot = 0; slot < world.count(); ++slot) {
        if (world.isAlive(slot) && std::strcmp(world.nameAt(slot), name) == 0) {
            return world.entityAt(slot);
        }
    }
    return Entity::invalid();
}

void enableNullAudioEnvironment()
{
#ifdef _WIN32
    (void)_putenv_s("APEX_AUDIO", "0");
#else
    (void)setenv("APEX_AUDIO", "0", 1);
#endif
}

void testLexer()
{
    ScriptError error;
    std::vector<Token> tokens;
    const char *source = "// line comment\n"
                         "let x = 1.5e2;\n"
                         "/* block\ncomment */ let s = \"hi\\n\";\n"
                         "x += 2; // tail\n";
    check(tokenize(source, "lexer.apex", tokens, error), "lexer: tokenize sample");
    check(!tokens.empty() && tokens[0].type == TokenType::Let && tokens[0].line == 2 &&
              tokens[0].column == 1,
          "lexer: token line and column");
    check(tokens.size() > 4u && tokens[1].type == TokenType::Identifier && tokens[1].text == "x" &&
              tokens[1].line == 2 && tokens[1].column == 5,
          "lexer: identifier position");
    check(tokens.size() > 4u && tokens[3].type == TokenType::Number &&
              near(tokens[3].number, 150.0),
          "lexer: number with exponent");
    bool foundString = false;
    bool foundLet = false;
    bool foundPlusAssign = false;
    i32 letLine = 0;
    i32 plusLine = 0;
    for (const Token &token : tokens) {
        if (token.type == TokenType::String && token.text == "hi\n") {
            foundString = true;
        }
        if (token.type == TokenType::Let && token.line == 4) {
            foundLet = true;
            letLine = token.line;
        }
        if (token.type == TokenType::PlusAssign) {
            foundPlusAssign = true;
            plusLine = token.line;
        }
    }
    check(foundString, "lexer: string escape and value");
    check(foundLet && letLine == 4, "lexer: block comment skips lines");
    check(foundPlusAssign && plusLine == 5, "lexer: compound operator");
    check(!tokens.empty() && tokens.back().type == TokenType::End, "lexer: end token");

    error.clear();
    check(!tokenize("let x = @;", "bad.apex", tokens, error) && error.set &&
              error.file == "bad.apex" && error.line == 1 && error.column == 9 &&
              contains(error.message, "unexpected character"),
          "lexer: unknown character is localized");
    error.clear();
    check(!tokenize("let s = \"open;", "str.apex", tokens, error) && error.set &&
              error.line == 1 && contains(error.message, "unterminated string"),
          "lexer: unterminated string is localized");
    error.clear();
    check(!tokenize("/* open", "comment.apex", tokens, error) && error.set && error.line == 1 &&
              contains(error.message, "unterminated block comment"),
          "lexer: unterminated block comment is localized");
    error.clear();
    check(!tokenize("let s = \"bad\\q\";", "esc.apex", tokens, error) && error.set &&
              error.column > 0 && contains(error.message, "invalid escape"),
          "lexer: invalid escape is localized");
}

void testCompilerErrors()
{
    Program program;
    ScriptError error;
    check(!compileScript("fn f() {\n  let x = 1\n}\n", "syntax.apex", program, error) &&
              error.set && error.file == "syntax.apex" && error.line == 3 && error.column == 1 &&
              contains(error.message, "expected ';'"),
          "compiler: missing semicolon line and column");
    check(!compileScript("let a = missing;", "undef.apex", program, error) && error.set &&
              error.line == 1 && error.column == 9 && contains(error.message, "undefined variable"),
          "compiler: undefined variable line and column");
    check(!compileScript("fn f() {\n  nope();\n}", "call.apex", program, error) && error.set &&
              error.line == 2 && error.column == 3 && contains(error.message, "unknown function"),
          "compiler: unknown function line and column");
    check(!compileScript("fn f() { len(); }", "arity.apex", program, error) && error.set &&
              error.line == 1 && error.column == 10 && contains(error.message, "expects"),
          "compiler: builtin argument count");
    check(!compileScript("fn g(a) { return a; } fn f() { g(); }", "arity2.apex", program, error) &&
              error.set && error.line == 1 && contains(error.message, "expects 1 arguments"),
          "compiler: function argument count");
    check(!compileScript("let world = 1;", "reserved.apex", program, error) && error.set &&
              contains(error.message, "reserved name"),
          "compiler: namespace name is reserved");
    check(!compileScript("let a = 1; let a = 2;", "dup.apex", program, error) && error.set &&
              contains(error.message, "duplicate global"),
          "compiler: duplicate global");
    check(!compileScript("let a = 1; a = 2;", "top.apex", program, error) && error.set &&
              contains(error.message, "top-level only allows"),
          "compiler: top-level statements rejected");
    check(!compileScript("fn f() { break; }", "break.apex", program, error) && error.set &&
              contains(error.message, "'break' outside a loop"),
          "compiler: break outside loop");
    check(!compileScript("fn f() { world.nope(); }", "builtin.apex", program, error) &&
              error.set && contains(error.message, "unknown builtin"),
          "compiler: unknown builtin");
    check(!compileScript("fn f() { return 1; }\nfn f() { return 2; }", "dupfn.apex", program,
                         error) &&
              error.set && contains(error.message, "duplicate function"),
          "compiler: duplicate function");
    check(!compileScript("const c = 1; fn f() { c = 2; }", "const.apex", program, error) &&
              error.set && contains(error.message, "cannot assign to constant"),
          "compiler: constant global cannot be reassigned");

    check(compileScript("let g = 3;\nfn add(a, b) { let c = a + b; return c + g; }\n",
                        "ok.apex", program, error) &&
              !error.set && program.file == "ok.apex" && program.globalNames.size() == 1u &&
              program.functions.size() == 1u && program.functions[0].arity == 2u &&
              program.functions[0].localCount == 3u && !program.init.code.empty() &&
              std::strcmp(opName(Op::Return), "return") == 0,
          "compiler: bytecode program layout");
}

void testVmCore()
{
    const char *source = R"APEX(
let answer = 0;
let side_count = 0;
let flag = false;
let arr = [1, 2, 3];
let cfg = { name: "hero", nested: { value: 10 }, "quoted": true };

fn factorial(n) {
    if (n <= 1) {
        return 1;
    }
    return n * factorial(n - 1);
}

fn fib(n) {
    if (n < 2) {
        return n;
    }
    return fib(n - 1) + fib(n - 2);
}

fn side() {
    side_count += 1;
    return true;
}

fn test_logic() {
    let x = 2 + 3 * 4;
    x = x - 4 / 2;
    x += 1;
    let s = 0;
    for (let i = 0; i < 10; i += 1) {
        if (i == 2) {
            continue;
        }
        if (i == 5) {
            break;
        }
        s += i;
    }
    let w = 0;
    while (w < 3) {
        w += 1;
    }
    let logic = false && side();
    let logic2 = true || side();
    let t = "a" + "b";
    let eq = (t == "ab") && (t != "cd");
    arr[2] = 20;
    arr[len(arr) + 1] = 4;
    cfg.nested.value += 5;
    cfg["new_key"] = 7;
    if (cfg.name == "hero" && type(cfg) == "table" && has(cfg, "quoted")) {
        flag = true;
    }
    answer = x + s + w + factorial(5) + fib(10) + len(arr) + cfg.nested.value + cfg["new_key"];
    print("answer", answer, logic, logic2, eq, t);
    return answer;
}

fn get_array() {
    return arr;
}

fn get_cfg() {
    return cfg;
}

fn test_more() {
    let m = abs(-3) + min(2, 5) + max(2, 5) + floor(2.9) + ceil(2.1) + sqrt(9) + clamp(10, 0, 4) + sin(0) + cos(0);
    let nil_ok = (nil == nil) && (nil != 0);
    let conv = (str(42) == "42") && (num("2.5") == 2.5) && (bool(0) == false) && (type(nil) == "nil");
    let mod = 7 % 4;
    if (m == 23 && nil_ok && conv && mod == 3 && (5 > 4) && !(5 <= 4)) {
        return 1;
    }
    return 0;
}
)APEX";
    VM vm;
    ScriptError error;
    check(vm.load(source, "core.apex", &error), "vm: load core script");
    check(vm.hasFunction("test_logic") && !vm.hasFunction("missing"), "vm: function lookup");

    Value result;
    check(vm.call("test_logic", result, &error) && result.type == ValueType::Number &&
              near(result.number, 225.0),
          "vm: arithmetic, loops, tables, recursion result");
    f64 answer = 0.0;
    f64 sideCount = -1.0;
    bool flag = false;
    check(vm.getNumber("answer", answer) && near(answer, 225.0), "vm: global number updated");
    check(vm.getNumber("side_count", sideCount) && near(sideCount, 0.0),
          "vm: logical short-circuit skips side effect");
    check(vm.getBool("flag", flag) && flag, "vm: bool global and nested table access");
    check(vm.log() == "answer 225 false true true ab\n", "vm: print log formatting");
    check(vm.call("test_more", result, &error) && near(result.number, 1.0),
          "vm: math builtins and conversions");

    Value array;
    check(vm.getGlobal("arr", array) && array.type == ValueType::Table, "vm: table global");
    const ScriptTable *arrayTable = vm.tableAt(array.index);
    check(arrayTable != nullptr && arrayTable->array.size() == 4u, "vm: array append and length");
    Value element;
    check(vm.tableGet(array, vm.makeNumber(2.0), element) && element.type == ValueType::Number &&
              near(element.number, 20.0),
          "vm: array index assignment");
    Value cfg;
    Value nested;
    Value nestedValue;
    Value newKey;
    check(vm.getGlobal("cfg", cfg) && vm.tableGet(cfg, "nested", nested) &&
              vm.tableGet(nested, "value", nestedValue) && near(nestedValue.number, 15.0) &&
              vm.tableGet(cfg, "new_key", newKey) && near(newKey.number, 7.0),
          "vm: table field assignment and computed key");
    check(vm.getGlobal("missing", result) == false, "vm: missing global returns false");

    // Determinism: two independent VMs produce the same sequence.
    const char *randomScript = "fn roll() { return random() + random(); }\n";
    VM first;
    VM second;
    check(first.load(randomScript, "rng.apex", &error) &&
              second.load(randomScript, "rng.apex", &error),
          "vm: deterministic random load");
    Value a;
    Value b;
    check(first.call("roll", a, &error) && second.call("roll", b, &error) &&
              near(a.number, b.number, 0.0) && a.number >= 0.0 && a.number < 2.0,
          "vm: deterministic random sequence");
    Value c;
    Value d;
    check(first.call("roll", c, &error) && second.call("roll", d, &error) &&
              near(c.number, d.number, 0.0) && !near(a.number, c.number, 0.0),
          "vm: deterministic random advances");
}

void testVmErrorsAndSandbox()
{
    const char *source = R"APEX(
let zero = 0;

fn bad_div() {
    return 1 / zero;
}

fn bad_field(x) {
    return x.foo;
}

fn bad_len() {
    return len(5);
}

fn spin() {
    while (true) {
    }
}

fn dive(n) {
    return dive(n + 1);
}

fn grow() {
    let t = {};
    let i = 0;
    while (i < 10) {
        t[len(t) + 1] = i;
        i += 1;
    }
    return t;
}

fn grow_str() {
    let s = "x";
    for (let i = 0; i < 12; i += 1) {
        s = s + s;
    }
    return s;
}

fn many_tables() {
    let t = 0;
    for (let i = 0; i < 10; i += 1) {
        t = {};
    }
    return t;
}

fn ok() {
    return 7;
}
)APEX";
    VM vm;
    ScriptLimits limits;
    limits.maxSteps = 1000;
    limits.maxFrames = 8;
    limits.maxTables = 6;
    limits.maxTableEntries = 4;
    limits.maxStringBytes = 128;
    vm.setLimits(limits);
    ScriptError error;
    check(vm.load(source, "runtime.apex", &error), "sandbox: load runtime script");

    Value result;
    check(!vm.call("bad_div", result, &error) && error.set && error.file == "runtime.apex" &&
              error.function == "bad_div" && error.line == 5 && error.column > 0 &&
              contains(error.message, "division by zero"),
          "sandbox: division by zero localized");
    std::vector<Value> args{Value::makeNumber(5.0)};
    check(!vm.call("bad_field", args, result, &error) && error.set &&
              error.function == "bad_field" && error.line == 0 + 9 && error.column > 0 &&
              contains(error.message, "field access on a non-table value"),
          "sandbox: type error localized");
    check(!vm.call("bad_len", result, &error) && error.set &&
              error.function == "bad_len" && error.line == 13 && error.column > 0 &&
              contains(error.message, "'len' expects a table or a string"),
          "sandbox: builtin error localized");
    check(!vm.call("spin", result, &error) && error.set && error.function == "spin" &&
              error.line == 17 && error.column > 0 &&
              contains(error.message, "step limit exceeded"),
          "sandbox: step limit stops infinite loop");
    check(vm.call("ok", result, &error) && near(result.number, 7.0),
          "sandbox: VM recovers after runtime error");
    check(!vm.call("dive", args, result, &error) && error.set &&
              contains(error.message, "call depth limit exceeded"),
          "sandbox: call depth limit");
    check(vm.call("ok", result, &error) && near(result.number, 7.0),
          "sandbox: VM recovers after depth error");
    check(!vm.call("grow", result, &error) && error.set &&
              contains(error.message, "table entry limit exceeded"),
          "sandbox: table entry limit");
    check(vm.call("ok", result, &error), "sandbox: VM recovers after entry error");
    check(!vm.call("grow_str", result, &error) && error.set &&
              contains(error.message, "string limit exceeded"),
          "sandbox: string limit");
    check(vm.call("ok", result, &error), "sandbox: VM recovers after string error");
    check(!vm.call("many_tables", result, &error) && error.set &&
              contains(error.message, "table limit exceeded"),
          "sandbox: table count limit");
    check(vm.call("ok", result, &error) && near(result.number, 7.0),
          "sandbox: VM recovers after table limit");
    check(!vm.call("missing", result, &error) && error.set &&
              contains(error.message, "function 'missing' not found"),
          "sandbox: missing function error");
    check(!vm.call("ok", args, result, &error) && error.set &&
              contains(error.message, "expects 0 arguments, got 1"),
          "sandbox: wrong function arity error");
    check(error.file == "runtime.apex" && error.line > 0,
          "sandbox: wrong arity points at function declaration");
}

void testWorldBindings()
{
    memory::ArenaAllocator arena(4u * 1024u * 1024u);
    World world;
    check(world.init(arena, 64), "world binding: init world");
    ScriptBindings bindings;
    bindings.world = &world;
    VM vm;
    vm.setBindings(&bindings);
    ScriptError error;
    const char *source = R"APEX(
let player = 0;
let sphere = 0;

fn setup() {
    player = world.spawn("box", 0.0, 1.0, 2.0, 0.5, 0.5, 0.5);
    world.set_name(player, "hero");
    world.set_color(player, 1.0, 0.5, 0.25);
    sphere = world.spawn("sphere", 3.0, 0.0, 0.0);
    world.set_scale(sphere, 2.0, 2.0, 2.0);
    world.set_rot(sphere, 0.1, 0.2, 0.3);
    print(world.count());
}

fn find_hero() {
    return world.find("hero");
}

fn move_hero() {
    let p = world.get_pos(player);
    world.set_pos(player, p.x + 1.0, p.y, p.z);
}

fn break_player() {
    world.destroy(player);
}

fn touch_invalid() {
    world.set_pos(0, 0.0, 0.0, 0.0);
}
)APEX";
    check(vm.load(source, "world.apex", &error), "world binding: load script");
    Value result;
    check(vm.call("setup", result, &error) && world.aliveCount() == 2u,
          "world binding: spawn entities");
    check(vm.log() == "2\n", "world binding: count");
    const Entity hero = findEntityByName(world, "hero");
    check(hero.valid() && std::strcmp(world.nameOf(hero), "hero") == 0,
          "world binding: name and find");
    check(nearF(world.localPosition(hero).x, 0.0f) && nearF(world.localPosition(hero).y, 1.0f) &&
              nearF(world.localPosition(hero).z, 2.0f),
          "world binding: spawn position");
    check(world.colorAt(hero.index) == packColor(Vec3(1.0f, 0.5f, 0.25f)),
          "world binding: entity color");
    bool foundSphere = false;
    for (u32 slot = 0; slot < world.count(); ++slot) {
        if (world.isAlive(slot) && world.meshAt(slot) == renderer::MeshId::Sphere) {
            foundSphere = nearF(world.scaleAt(slot).x, 2.0f, 1e-4f) &&
                          nearF(world.rotationAt(slot).y, 0.2f, 1e-4f);
        }
    }
    check(foundSphere, "world binding: scale and rotation");
    Value heroHandle;
    Value foundHandle;
    check(vm.call("find_hero", foundHandle, &error) && vm.getGlobal("player", heroHandle) &&
              near(foundHandle.number, heroHandle.number, 0.0),
          "world binding: find returns entity handle");
    check(vm.call("move_hero", result, &error) && nearF(world.localPosition(hero).x, 1.0f),
          "world binding: get_pos and set_pos");
    check(vm.call("break_player", result, &error) && !world.isValid(hero) &&
              world.aliveCount() == 1u,
          "world binding: destroy entity");
    check(!vm.call("touch_invalid", result, &error) && error.set &&
              error.function == "touch_invalid" && error.line > 0 &&
              contains(error.message, "invalid entity handle"),
          "world binding: invalid entity is localized");
    Value exists;
    const char *existsScript = "fn gone(e) { return world.exists(e); }\n";
    VM existsVm;
    existsVm.setBindings(&bindings);
    check(existsVm.load(existsScript, "exists.apex", &error), "world binding: exists script");
    std::vector<Value> existsArgs{heroHandle};
    check(existsVm.call("gone", existsArgs, exists, &error) && exists.type == ValueType::Bool &&
              !exists.boolean,
          "world binding: destroyed handle is not alive");
}

void testInputBindings()
{
    ScriptBindings bindings;
    VM vm;
    vm.setBindings(&bindings);
    ScriptError error;
    const char *source = R"APEX(
let x = 0.0;
let clicks = 0;
let mx = 0.0;
let my = 0.0;

fn update(dt) {
    if (input.key("D")) {
        x += 2.0 * dt;
    }
    if (input.key("Left")) {
        x -= 1.0 * dt;
    }
    if (input.key(87)) {
        clicks += 1;
    }
    if (input.mouse_clicked(0)) {
        clicks += 1;
    }
    if (input.mouse_down(1)) {
        clicks += 10;
    }
    mx = input.mouse_x() + input.mouse_dx();
    my = input.mouse_y() + input.mouse_dy();
}
)APEX";
    check(vm.load(source, "input.apex", &error), "input binding: load script");
    bindings.ownedInput.keys['D'] = true;
    bindings.ownedInput.keys[87] = true; // W
    bindings.ownedInput.mouseClicked[0] = true;
    bindings.ownedInput.mouseDown[1] = true;
    bindings.ownedInput.mouse = Vec2(10.0f, 20.0f);
    bindings.ownedInput.mouseDelta = Vec2(1.0f, 2.0f);
    Value result;
    std::vector<Value> args{Value::makeNumber(0.5)};
    check(vm.call("update", args, result, &error), "input binding: update call");
    f64 x = 0.0;
    f64 clicks = 0.0;
    f64 mx = 0.0;
    f64 my = 0.0;
    check(vm.getNumber("x", x) && near(x, 1.0), "input binding: key movement");
    check(vm.getNumber("clicks", clicks) && near(clicks, 12.0),
          "input binding: virtual key, mouse click and down");
    check(vm.getNumber("mx", mx) && near(mx, 11.0) && vm.getNumber("my", my) && near(my, 22.0),
          "input binding: mouse position and delta");

    bindings.ownedInput.keys['D'] = false;
    bindings.ownedInput.keys[87] = false;
    bindings.ownedInput.keys[0x25] = true; // Left
    bindings.ownedInput.mouseClicked[0] = false;
    bindings.ownedInput.mouseDown[1] = false;
    args[0] = Value::makeNumber(1.0);
    check(vm.call("update", args, result, &error) && vm.getNumber("x", x) && near(x, 0.0),
          "input binding: second frame movement");

    const char *badKeySource = "fn bad() { return input.key(\"Nope\"); }\n";
    VM badVm;
    badVm.setBindings(&bindings);
    check(badVm.load(badKeySource, "badkey.apex", &error) &&
              !badVm.call("bad", result, &error) && error.set &&
              contains(error.message, "unknown input key"),
          "input binding: unknown key error localized");
}

void testAudioBindings()
{
    enableNullAudioEnvironment();
    audio::Audio audio;
    check(audio.init(), "audio binding: init null backend");
    ScriptBindings bindings;
    bindings.audio = &audio;
    VM vm;
    vm.setBindings(&bindings);
    ScriptError error;
    const char *source = R"APEX(
let voice = 0;
fn play() {
    voice = audio.tone(440.0, 0.05, 0.1);
    audio.set_listener(0.0, 1.0, 0.0);
}
fn stop() {
    audio.stop(voice);
    audio.stop_all();
}
fn bad() {
    return audio.tone(-1.0, 0.1);
}
)APEX";
    check(vm.load(source, "audio.apex", &error), "audio binding: load script");
    Value result;
    check(vm.call("play", result, &error) && bindings.sounds.size() == 1u,
          "audio binding: procedural tone played");
    f64 voice = 0.0;
    check(vm.getNumber("voice", voice) && voice > 0.0, "audio binding: voice id returned");
    check(vm.call("stop", result, &error), "audio binding: stop calls");
    check(!vm.call("bad", result, &error) && error.set && error.function == "bad" &&
              error.line == 12 && contains(error.message, "positive frequency"),
          "audio binding: invalid tone error localized");
    bindings.audio = nullptr;
    check(vm.call("play", result, &error), "audio binding: null audio is a safe no-op");
    f64 silentVoice = -1.0;
    check(vm.getNumber("voice", silentVoice) && near(silentVoice, 0.0),
          "audio binding: null audio returns zero voice");
    audio.shutdown();
}

void testUiBindings()
{
    ui::Context context;
    check(context.init(), "ui binding: init context");
    std::vector<u32> pixels(320u * 180u, 0u);
    ScriptBindings bindings;
    bindings.ui = &context;
    VM vm;
    vm.setBindings(&bindings);
    ScriptError error;
    const char *source = R"APEX(
let buttons = 0;
let overlays = 0;
let width = 0.0;
fn overlay() {
    overlays += 1;
    ui.label("Hello");
    if (ui.button("Play")) {
        buttons += 1;
    }
    let muted = ui.checkbox("Mute", true);
    if (!muted) {
        buttons += 100;
    }
    width = ui.text_width("A");
}
)APEX";
    check(vm.load(source, "ui.apex", &error), "ui binding: load script");
    ui::Input input;
    Value result;
    bindings.beginUiFrame();
    context.beginFrame(pixels.data(), 320u, 180u, input);
    check(vm.call("overlay", result, &error), "ui binding: overlay call");
    context.endFrame();
    const ui::Rect *buttonRect = context.widgetRect(ui::hashId("Play"));
    f64 buttons = -1.0;
    f64 width = 0.0;
    check(vm.getNumber("buttons", buttons) && near(buttons, 0.0), "ui binding: initial button count");
    check(buttonRect != nullptr && buttonRect->w > 0.0f && buttonRect->h > 0.0f,
          "ui binding: button layout rect exists");
    check(vm.getNumber("width", width) && width > 0.0, "ui binding: text width");
    bool painted = false;
    for (u32 pixel : pixels) {
        if (pixel != 0u) {
            painted = true;
            break;
        }
    }
    check(painted, "ui binding: widgets rendered pixels");

    if (buttonRect != nullptr) {
        ui::Input press;
        press.mouse = Vec2(buttonRect->x + buttonRect->w * 0.5f,
                           buttonRect->y + buttonRect->h * 0.5f);
        press.mouseClick = press.mouse;
        press.mousePressed = true;
        press.mouseDown = true;
        bindings.beginUiFrame();
        context.beginFrame(pixels.data(), 320u, 180u, press);
        check(vm.call("overlay", result, &error), "ui binding: press frame");
        context.endFrame();
        ui::Input release;
        release.mouse = press.mouse;
        release.mouseClick = press.mouse;
        release.mousePressed = false;
        release.mouseDown = false;
        bindings.beginUiFrame();
        context.beginFrame(pixels.data(), 320u, 180u, release);
        check(vm.call("overlay", result, &error), "ui binding: release frame");
        context.endFrame();
        check(vm.getNumber("buttons", buttons) && near(buttons, 1.0),
              "ui binding: button click reaches script");
    }
    f64 overlays = 0.0;
    check(vm.getNumber("overlays", overlays) && overlays >= 2.0, "ui binding: overlay frame count");
}

void testHotReload()
{
    const char *dir = "apex_script_check";
    (void)assets::makeDirectories(dir);
    const std::string path = std::string(dir) + "/hot.apexscript";
    const char *v1 = R"APEX(
let state = { ticks: 0, score: 0 };
let version = 1;
fn on_start() {
    state.started = true;
}
fn on_update(dt) {
    state.ticks += 1;
    state.score += 2;
    return state.score;
}
)APEX";
    const char *v2 = R"APEX(
let state = { ticks: 0, score: 0 };
let version = 1;
let extra = 7;
let added = 2;
fn on_start() {
    state.started = true;
}
fn on_update(dt) {
    state.ticks += 1;
    state.score += 5;
    return state.score;
}
)APEX";
    const char *broken = "fn on_update(dt) {\n  let x = ;\n}\n";
    const char *v4 = R"APEX(
let state = { ticks: 0, score: 0 };
let version = 1;
let extra = 7;
let fixed = 99;
fn on_start() {
    state.started = true;
}
fn on_update(dt) {
    state.ticks += 1;
    state.score += 10;
    return state.score;
}
)APEX";
    check(writeTextFile(path, v1), "hot reload: write v1");
    VM vm;
    ScriptError error;
    ScriptHotReload reload;
    check(reload.init(vm, path.c_str(), &error) && reload.isWatching(),
          "hot reload: init watches file");
    Value result;
    check(vm.call("on_start", result, &error), "hot reload: on_start v1");
    const std::vector<Value> step{Value::makeNumber(1.0 / 60.0)};
    for (int i = 0; i < 3; ++i) {
        check(vm.call("on_update", step, result, &error), "hot reload: update v1");
    }
    Value state;
    Value ticksValue;
    Value scoreValue;
    Value startedValue;
    check(vm.getGlobal("state", state) && vm.tableGet(state, "score", scoreValue) &&
              near(scoreValue.number, 6.0) && vm.tableGet(state, "ticks", ticksValue) &&
              near(ticksValue.number, 3.0) && vm.tableGet(state, "started", startedValue) &&
              startedValue.boolean,
          "hot reload: state table after v1");

    check(writeTextFile(path, v2), "hot reload: write v2");
    error.clear();
    check(reload.poll(&error) == ScriptHotReload::PollResult::Reloaded && !error.set &&
              reload.reloadCount() == 1u && vm.reloadCount() == 1u,
          "hot reload: v2 reloaded");
    check(reload.poll(&error) == ScriptHotReload::PollResult::Unchanged,
          "hot reload: unchanged poll");
    check(vm.call("on_update", step, result, &error) && near(result.number, 11.0),
          "hot reload: new update logic applied");
    check(vm.getGlobal("state", state) && vm.tableGet(state, "ticks", ticksValue) &&
              near(ticksValue.number, 4.0) && vm.tableGet(state, "started", startedValue) &&
              startedValue.boolean,
          "hot reload: table state preserved across reload");
    Value added;
    Value extra;
    check(vm.getGlobal("added", added) && near(added.number, 2.0) && vm.getGlobal("extra", extra) &&
              near(extra.number, 7.0),
          "hot reload: new globals initialized");
    check(vm.hasFunction("on_start") && vm.hasFunction("on_update"),
          "hot reload: functions replaced");

    check(writeTextFile(path, broken), "hot reload: write broken");
    error.clear();
    check(reload.poll(&error) == ScriptHotReload::PollResult::Failed && error.set &&
              error.file == path && error.line == 2 && error.column > 0 &&
              contains(error.message, "unexpected"),
          "hot reload: broken edit reports localized error");
    check(reload.poll(&error) == ScriptHotReload::PollResult::Unchanged,
          "hot reload: same broken edit not retried");
    check(vm.call("on_update", step, result, &error) && near(result.number, 16.0) &&
              vm.call("on_update", step, result, &error) && near(result.number, 21.0),
          "hot reload: old program still runs after broken edit");
    check(vm.getGlobal("state", state) && vm.tableGet(state, "ticks", ticksValue) &&
              near(ticksValue.number, 6.0),
          "hot reload: state preserved after broken edit");

    check(writeTextFile(path, v4), "hot reload: write v4");
    error.clear();
    check(reload.poll(&error) == ScriptHotReload::PollResult::Reloaded &&
              reload.reloadCount() == 2u && vm.reloadCount() == 2u,
          "hot reload: v4 reloaded after fix");
    check(vm.call("on_update", step, result, &error) && near(result.number, 31.0),
          "hot reload: v4 logic applied with old score state");
    Value fixed;
    check(vm.getGlobal("state", state) && vm.tableGet(state, "ticks", ticksValue) &&
              near(ticksValue.number, 7.0) && vm.getGlobal("fixed", fixed) &&
              near(fixed.number, 99.0),
          "hot reload: state and new globals after fix");

    // A compile error in reload() directly keeps the previous program and state.
    const char *badReload = "let state = { ticks: 0 };\nfn on_update(dt) { return nope(); }\n";
    check(!vm.reload(badReload, path.c_str(), &error) && error.set && error.line == 2 &&
              contains(error.message, "unknown function"),
          "hot reload: direct reload compile error");
    check(vm.call("on_update", step, result, &error) && near(result.number, 41.0),
          "hot reload: direct reload failure keeps state and code");

    std::remove(path.c_str());
#ifdef _WIN32
    (void)_rmdir(dir);
#else
    (void)rmdir(dir);
#endif
}

void testGameplayExample()
{
    const std::string path = "src/script/examples/gameplay.apexscript";
    std::string source;
    check(readTextFile(path, source), "example: load gameplay script file");
    if (source.empty()) {
        return;
    }
    memory::ArenaAllocator arena(4u * 1024u * 1024u);
    World world;
    check(world.init(arena, 64), "example: init world");
    enableNullAudioEnvironment();
    audio::Audio audio;
    check(audio.init(), "example: init audio");
    ui::Context context;
    check(context.init(), "example: init ui");

    ScriptBindings bindings;
    bindings.world = &world;
    bindings.audio = &audio;
    bindings.ui = &context;
    VM vm;
    vm.setBindings(&bindings);
    ScriptError error;
    check(vm.load(source.c_str(), path.c_str(), &error), "example: load gameplay script");
    check(vm.hasFunction("on_start") && vm.hasFunction("on_update") && vm.hasFunction("on_ui"),
          "example: gameplay callbacks present");
    Value result;
    check(vm.call("on_start", result, &error), "example: on_start");
    check(world.aliveCount() == 5u, "example: player and four pickups spawned");
    const Entity player = findEntityByName(world, "player");
    check(player.valid(), "example: player entity exists");
    check(contains(vm.log(), "gameplay started"), "example: print output captured");

    bindings.ownedInput.keys['D'] = true;
    const std::vector<Value> step{Value::makeNumber(1.0 / 60.0)};
    for (int i = 0; i < 60; ++i) {
        check(vm.call("on_update", step, result, &error), "example: update tick");
    }
    Value state;
    Value score;
    Value clicks;
    Value time;
    Value playerValue;
    check(vm.getGlobal("state", state) && vm.tableGet(state, "score", score) &&
              near(score.number, 2.0),
          "example: pickups collected while moving right");
    check(vm.tableGet(state, "time", time) && near(time.number, 1.0, 1e-6),
          "example: time accumulates dt");
    check(player.valid() && nearF(world.localPosition(player).x, 3.0f, 1e-4f),
          "example: player moved by input");
    check(world.aliveCount() == 3u, "example: collected entities destroyed");
    check(vm.tableGet(state, "player", playerValue) && playerValue.type == ValueType::Number &&
              playerValue.number > 0.0,
          "example: player handle kept in state table");

    bindings.ownedInput.keys['D'] = false;
    bindings.ownedInput.mouseClicked[0] = true;
    check(vm.call("on_update", step, result, &error), "example: click tick");
    check(vm.getGlobal("state", state) && vm.tableGet(state, "clicks", clicks) &&
              near(clicks.number, 1.0),
          "example: mouse click counted");
    bindings.ownedInput.mouseClicked[0] = false;
    bindings.ownedInput.keys['R'] = true;
    check(vm.call("on_update", step, result, &error) && vm.tableGet(state, "score", score) &&
              near(score.number, 0.0),
          "example: R resets score");
    bindings.ownedInput.keys['R'] = false;

    std::vector<u32> pixels(320u * 180u, 0u);
    ui::Input uiInput;
    bindings.beginUiFrame();
    context.beginFrame(pixels.data(), 320u, 180u, uiInput);
    check(vm.call("on_ui", result, &error), "example: on_ui");
    context.endFrame();
    const ui::Rect *buttonRect = context.widgetRect(ui::hashId("Score +1"));
    check(buttonRect != nullptr && buttonRect->w > 0.0f, "example: ui button created");
    check(bindings.sounds.size() >= 1u, "example: audio tone bound");
    audio.shutdown();
}

} // namespace

int main()
{
    testLexer();
    testCompilerErrors();
    testVmCore();
    testVmErrorsAndSandbox();
    testWorldBindings();
    testInputBindings();
    testAudioBindings();
    testUiBindings();
    testHotReload();
    testGameplayExample();
    if (gFailures == 0) {
        std::printf("script check ok (%u checks)\n", static_cast<unsigned>(gChecks));
        return 0;
    }
    std::printf("script check failed: %u/%u\n", static_cast<unsigned>(gFailures),
                static_cast<unsigned>(gChecks));
    return 1;
}
