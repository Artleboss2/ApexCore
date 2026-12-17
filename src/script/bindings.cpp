#include "script/bindings.h"

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "apex/Renderbud.h"
#include "core/world.h"
#include "script/vm.h"
#include "ui/ui.h"

namespace apex::script {

namespace {

enum class BuiltinId : u32 {
    Len = 0,
    Print,
    Str,
    Num,
    Bool,
    Type,
    Has,
    Abs,
    Min,
    Max,
    Sqrt,
    Floor,
    Ceil,
    Sin,
    Cos,
    Clamp,
    Random,
    WorldSpawn,
    WorldDestroy,
    WorldExists,
    WorldSetPos,
    WorldGetPos,
    WorldSetScale,
    WorldSetRot,
    WorldSetColor,
    WorldSetName,
    WorldFind,
    WorldCount,
    InputKey,
    InputMouseX,
    InputMouseY,
    InputMouseDx,
    InputMouseDy,
    InputMouseDown,
    InputMouseClicked,
    AudioTone,
    AudioStop,
    AudioStopAll,
    AudioSetListener,
    UiLabel,
    UiButton,
    UiCheckbox,
    UiTextWidth,
};

const BuiltinInfo kBuiltins[] = {
    {"len", 1, 1},
    {"print", 0, 8},
    {"str", 1, 1},
    {"num", 1, 1},
    {"bool", 1, 1},
    {"type", 1, 1},
    {"has", 2, 2},
    {"abs", 1, 1},
    {"min", 2, 2},
    {"max", 2, 2},
    {"sqrt", 1, 1},
    {"floor", 1, 1},
    {"ceil", 1, 1},
    {"sin", 1, 1},
    {"cos", 1, 1},
    {"clamp", 3, 3},
    {"random", 0, 0},
    {"world.spawn", 1, 7},
    {"world.destroy", 1, 1},
    {"world.exists", 1, 1},
    {"world.set_pos", 4, 4},
    {"world.get_pos", 1, 1},
    {"world.set_scale", 4, 4},
    {"world.set_rot", 4, 4},
    {"world.set_color", 4, 4},
    {"world.set_name", 2, 2},
    {"world.find", 1, 1},
    {"world.count", 0, 0},
    {"input.key", 1, 1},
    {"input.mouse_x", 0, 0},
    {"input.mouse_y", 0, 0},
    {"input.mouse_dx", 0, 0},
    {"input.mouse_dy", 0, 0},
    {"input.mouse_down", 1, 1},
    {"input.mouse_clicked", 1, 1},
    {"audio.tone", 2, 3},
    {"audio.stop", 1, 1},
    {"audio.stop_all", 0, 0},
    {"audio.set_listener", 3, 3},
    {"ui.label", 1, 1},
    {"ui.button", 1, 1},
    {"ui.checkbox", 2, 2},
    {"ui.text_width", 1, 1},
};

constexpr u32 kBuiltinCount = static_cast<u32>(sizeof(kBuiltins) / sizeof(kBuiltins[0]));
const char *const kNamespaces[] = {"world", "input", "audio", "ui"};

bool hasDot(const char *name, u32 length) noexcept
{
    for (u32 i = 0; i < length; ++i) {
        if (name[i] == '.') {
            return true;
        }
    }
    return false;
}

bool expectNumber(VM &vm, const Value *args, u32 argc, u32 index, f64 &out,
                  const char *builtin, ScriptError &error)
{
    (void)vm;
    if (index >= argc || args[index].type != ValueType::Number) {
        setErrorMessage(error, formatText("'%s' argument %u expects a number", builtin,
                                          static_cast<unsigned>(index + 1u)));
        return false;
    }
    out = args[index].number;
    return true;
}

bool expectString(VM &vm, const Value *args, u32 argc, u32 index, std::string &out,
                  const char *builtin, ScriptError &error)
{
    if (index >= argc || args[index].type != ValueType::String) {
        setErrorMessage(error, formatText("'%s' argument %u expects a string", builtin,
                                          static_cast<unsigned>(index + 1u)));
        return false;
    }
    out = vm.stringValue(args[index].index);
    return true;
}

World *requireWorld(ScriptBindings &bindings, ScriptError &error, const char *builtin)
{
    if (bindings.world == nullptr) {
        setErrorMessage(error, formatText("'%s' needs a world binding", builtin));
        return nullptr;
    }
    return bindings.world;
}

Value packEntity(const Entity &entity)
{
    if (!entity.valid()) {
        return Value::makeNumber(0.0);
    }
    return Value::makeNumber(static_cast<f64>(entity.index + 1u) +
                             static_cast<f64>(entity.generation) * 65536.0);
}

bool decodeEntity(const Value &value, Entity &out) noexcept
{
    if (value.type != ValueType::Number || !(value.number >= 1.0) ||
        value.number > 9007199254740991.0) {
        return false;
    }
    const u64 raw = static_cast<u64>(value.number);
    const u64 low = raw % 65536ULL;
    if (low == 0ULL) {
        return false;
    }
    const u64 generation = raw / 65536ULL;
    if (generation > 0xFFFFFFFFULL) {
        return false;
    }
    out.index = static_cast<u32>(low - 1ULL);
    out.generation = static_cast<u32>(generation);
    return out.valid();
}

bool requireEntity(VM &vm, ScriptBindings &bindings, const Value &value, Entity &out,
                   const char *builtin, ScriptError &error)
{
    World *world = requireWorld(bindings, error, builtin);
    if (world == nullptr) {
        return false;
    }
    if (!decodeEntity(value, out)) {
        setErrorMessage(error, formatText("'%s' received an invalid entity handle", builtin));
        return false;
    }
    if (!world->isValid(out)) {
        setErrorMessage(error,
                        formatText("'%s' received a stale or destroyed entity", builtin));
        return false;
    }
    (void)vm;
    return true;
}

bool parseMesh(const std::string &name, renderer::MeshId &mesh) noexcept
{
    std::string lower;
    lower.reserve(name.size());
    for (char c : name) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    if (lower == "box") {
        mesh = renderer::MeshId::Box;
    } else if (lower == "sphere") {
        mesh = renderer::MeshId::Sphere;
    } else if (lower == "cylinder") {
        mesh = renderer::MeshId::Cylinder;
    } else if (lower == "quad") {
        mesh = renderer::MeshId::Quad;
    } else {
        return false;
    }
    return true;
}

i32 keyCodeFromValue(VM &vm, const Value &value, bool &ok, ScriptError &error)
{
    ok = true;
    if (value.type == ValueType::Number) {
        const f64 n = value.number;
        if (n < 0.0 || n > 255.0) {
            ok = false;
            setErrorMessage(error, "'input' key code is out of range (0..255)");
            return 0;
        }
        return static_cast<i32>(n);
    }
    if (value.type != ValueType::String) {
        ok = false;
        setErrorMessage(error, "'input' key expects a key name or a virtual key code");
        return 0;
    }
    const std::string name = vm.stringValue(value.index);
    if (name.size() == 1u) {
        return static_cast<i32>(std::toupper(static_cast<unsigned char>(name[0])));
    }
    std::string lower;
    lower.reserve(name.size());
    for (char c : name) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    if (lower == "space") return 0x20;
    if (lower == "left") return 0x25;
    if (lower == "up") return 0x26;
    if (lower == "right") return 0x27;
    if (lower == "down") return 0x28;
    if (lower == "escape" || lower == "esc") return 0x1B;
    if (lower == "enter" || lower == "return") return 0x0D;
    if (lower == "shift") return 0x10;
    if (lower == "control" || lower == "ctrl") return 0x11;
    if (lower == "tab") return 0x09;
    if (lower == "delete") return 0x2E;
    ok = false;
    setErrorMessage(error, formatText("unknown input key '%s'", name.c_str()));
    return 0;
}

const ScriptInput &inputState(const ScriptBindings &bindings) noexcept
{
    return bindings.input != nullptr ? *bindings.input : bindings.ownedInput;
}

bool inputKeyDown(const ScriptBindings &bindings, i32 code) noexcept
{
    if (bindings.engine != nullptr) {
        return bindings.engine->isKeyDown(static_cast<Key>(code));
    }
    return code >= 0 && code < 256 && inputState(bindings).keys[code];
}

Vec2 inputMousePosition(const ScriptBindings &bindings) noexcept
{
    if (bindings.engine != nullptr) {
        return bindings.engine->mousePosition();
    }
    return inputState(bindings).mouse;
}

Vec2 inputMouseDelta(const ScriptBindings &bindings) noexcept
{
    if (bindings.engine != nullptr) {
        return bindings.engine->mouseDelta();
    }
    return inputState(bindings).mouseDelta;
}

bool inputMouseDown(const ScriptBindings &bindings, i32 button) noexcept
{
    if (button < 0 || button > 2) {
        return false;
    }
    if (bindings.engine != nullptr) {
        return bindings.engine->isMouseDown(static_cast<MouseButton>(button));
    }
    return inputState(bindings).mouseDown[button];
}

bool inputMouseClicked(const ScriptBindings &bindings, i32 button) noexcept
{
    if (button < 0 || button > 2) {
        return false;
    }
    if (bindings.engine != nullptr) {
        return bindings.engine->mouseClicked(static_cast<MouseButton>(button));
    }
    return inputState(bindings).mouseClicked[button];
}

bool setTableField(VM &vm, const Value &table, const char *key, const Value &value)
{
    return vm.tableSet(table, vm.makeString(key), value);
}

bool callWorld(VM &vm, BuiltinId id, const Value *args, u32 argc, Value &result,
               ScriptError &error)
{
    ScriptBindings *bindings = vm.bindings();
    if (bindings == nullptr) {
        setErrorMessage(error, "'world' binding is not configured");
        return false;
    }
    switch (id) {
    case BuiltinId::WorldSpawn: {
        World *world = requireWorld(*bindings, error, "world.spawn");
        if (world == nullptr) {
            return false;
        }
        std::string meshName;
        if (!expectString(vm, args, argc, 0, meshName, "world.spawn", error)) {
            return false;
        }
        renderer::MeshId mesh = renderer::MeshId::Box;
        if (!parseMesh(meshName, mesh)) {
            setErrorMessage(error, formatText("unknown mesh '%s' (box, sphere, cylinder, quad)",
                                              meshName.c_str()));
            return false;
        }
        f64 values[6] = {0.0, 0.0, 0.0, 1.0, 1.0, 1.0};
        for (u32 i = 0; i < 6u && i + 1u < argc; ++i) {
            if (!expectNumber(vm, args, argc, i + 1u, values[i], "world.spawn", error)) {
                return false;
            }
        }
        const Entity entity = world->spawnEntity(
            mesh, Vec3(static_cast<f32>(values[0]), static_cast<f32>(values[1]),
                       static_cast<f32>(values[2])),
            Vec3(static_cast<f32>(values[3]), static_cast<f32>(values[4]),
                 static_cast<f32>(values[5])));
        result = packEntity(entity);
        return true;
    }
    case BuiltinId::WorldDestroy: {
        Entity entity;
        if (!requireEntity(vm, *bindings, argc > 0 ? args[0] : Value::nil(), entity,
                           "world.destroy", error)) {
            return false;
        }
        bindings->world->destroyEntity(entity);
        result = Value::nil();
        return true;
    }
    case BuiltinId::WorldExists: {
        if (bindings->world == nullptr) {
            result = Value::makeBool(false);
            return true;
        }
        Entity entity;
        const bool valid = argc > 0 && decodeEntity(args[0], entity) &&
                           bindings->world->isValid(entity);
        result = Value::makeBool(valid);
        return true;
    }
    case BuiltinId::WorldSetPos:
    case BuiltinId::WorldSetScale:
    case BuiltinId::WorldSetRot:
    case BuiltinId::WorldSetColor: {
        const char *name = "world.set_pos";
        if (id == BuiltinId::WorldSetScale) {
            name = "world.set_scale";
        } else if (id == BuiltinId::WorldSetRot) {
            name = "world.set_rot";
        } else if (id == BuiltinId::WorldSetColor) {
            name = "world.set_color";
        }
        Entity entity;
        if (!requireEntity(vm, *bindings, argc > 0 ? args[0] : Value::nil(), entity, name,
                           error)) {
            return false;
        }
        f64 x = 0.0;
        f64 y = 0.0;
        f64 z = 0.0;
        if (!expectNumber(vm, args, argc, 1, x, name, error) ||
            !expectNumber(vm, args, argc, 2, y, name, error) ||
            !expectNumber(vm, args, argc, 3, z, name, error)) {
            return false;
        }
        World *world = bindings->world;
        if (id == BuiltinId::WorldSetPos) {
            world->setPosition(entity,
                               Vec3(static_cast<f32>(x), static_cast<f32>(y), static_cast<f32>(z)));
        } else if (id == BuiltinId::WorldSetScale) {
            world->setScale(entity,
                            Vec3(static_cast<f32>(x), static_cast<f32>(y), static_cast<f32>(z)));
        } else if (id == BuiltinId::WorldSetRot) {
            world->setRotationX(entity, static_cast<f32>(x));
            world->setRotationY(entity, static_cast<f32>(y));
            world->setRotationZ(entity, static_cast<f32>(z));
        } else {
            world->setColor(entity,
                            Vec3(static_cast<f32>(x), static_cast<f32>(y), static_cast<f32>(z)));
        }
        result = Value::nil();
        return true;
    }
    case BuiltinId::WorldGetPos: {
        Entity entity;
        if (!requireEntity(vm, *bindings, argc > 0 ? args[0] : Value::nil(), entity,
                           "world.get_pos", error)) {
            return false;
        }
        const Vec3 position = bindings->world->worldPosition(entity);
        bool ok = false;
        const Value table = vm.makeTable(&ok);
        if (!ok) {
            setErrorMessage(error, "table limit exceeded");
            return false;
        }
        if (!setTableField(vm, table, "x", vm.makeNumber(position.x)) ||
            !setTableField(vm, table, "y", vm.makeNumber(position.y)) ||
            !setTableField(vm, table, "z", vm.makeNumber(position.z))) {
            setErrorMessage(error, "table entry limit exceeded");
            return false;
        }
        result = table;
        return true;
    }
    case BuiltinId::WorldSetName: {
        Entity entity;
        if (!requireEntity(vm, *bindings, argc > 0 ? args[0] : Value::nil(), entity,
                           "world.set_name", error)) {
            return false;
        }
        std::string name;
        if (!expectString(vm, args, argc, 1, name, "world.set_name", error)) {
            return false;
        }
        bindings->world->setName(entity, name.c_str());
        result = Value::nil();
        return true;
    }
    case BuiltinId::WorldFind: {
        World *world = requireWorld(*bindings, error, "world.find");
        if (world == nullptr) {
            return false;
        }
        std::string name;
        if (!expectString(vm, args, argc, 0, name, "world.find", error)) {
            return false;
        }
        Entity found = Entity::invalid();
        const u32 slots = world->count();
        for (u32 slot = 0; slot < slots; ++slot) {
            if (!world->isAlive(slot)) {
                continue;
            }
            if (std::strcmp(world->nameAt(slot), name.c_str()) == 0) {
                found = world->entityAt(slot);
                break;
            }
        }
        result = packEntity(found);
        return true;
    }
    case BuiltinId::WorldCount: {
        World *world = requireWorld(*bindings, error, "world.count");
        if (world == nullptr) {
            return false;
        }
        result = Value::makeNumber(static_cast<f64>(world->aliveCount()));
        return true;
    }
    default:
        break;
    }
    return false;
}

bool callAudio(VM &vm, BuiltinId id, const Value *args, u32 argc, Value &result,
               ScriptError &error)
{
    ScriptBindings *bindings = vm.bindings();
    audio::Audio *audio = bindings != nullptr ? bindings->audio : nullptr;
    if (id == BuiltinId::AudioTone) {
        f64 frequency = 0.0;
        f64 duration = 0.0;
        f64 gain = 0.25;
        if (!expectNumber(vm, args, argc, 0, frequency, "audio.tone", error) ||
            !expectNumber(vm, args, argc, 1, duration, "audio.tone", error)) {
            return false;
        }
        if (argc >= 3u && !expectNumber(vm, args, argc, 2, gain, "audio.tone", error)) {
            return false;
        }
        if (!(frequency > 0.0) || !(duration > 0.0) || !std::isfinite(frequency) ||
            !std::isfinite(duration)) {
            setErrorMessage(error, "'audio.tone' expects a positive frequency and duration");
            return false;
        }
        if (audio == nullptr || !audio->isInitialized()) {
            result = Value::makeNumber(0.0);
            return true;
        }
        if (bindings->sounds.size() >= 64u) {
            setErrorMessage(error, "audio tone limit exceeded (64 live tones)");
            return false;
        }
        auto sound = std::make_unique<audio::Sound>();
        sound->createTone(static_cast<f32>(frequency), static_cast<f32>(duration),
                          static_cast<f32>(std::fmax(0.0, std::fmin(gain, 1.0))));
        audio::Sound *pointer = sound.get();
        bindings->sounds.push_back(std::move(sound));
        const audio::VoiceId voice = audio->play2D(*pointer, 1.0f, 1.0f, audio::Bus::Sfx, false);
        result = Value::makeNumber(static_cast<f64>(voice));
        return true;
    }
    if (id == BuiltinId::AudioStop) {
        f64 voice = 0.0;
        if (!expectNumber(vm, args, argc, 0, voice, "audio.stop", error)) {
            return false;
        }
        if (audio != nullptr && voice > 0.0) {
            audio->stopVoice(static_cast<audio::VoiceId>(voice));
        }
        result = Value::nil();
        return true;
    }
    if (id == BuiltinId::AudioStopAll) {
        if (audio != nullptr) {
            audio->stopAll();
        }
        result = Value::nil();
        return true;
    }
    if (id == BuiltinId::AudioSetListener) {
        f64 x = 0.0;
        f64 y = 0.0;
        f64 z = 0.0;
        if (!expectNumber(vm, args, argc, 0, x, "audio.set_listener", error) ||
            !expectNumber(vm, args, argc, 1, y, "audio.set_listener", error) ||
            !expectNumber(vm, args, argc, 2, z, "audio.set_listener", error)) {
            return false;
        }
        if (audio != nullptr) {
            audio->setListener(Vec3(static_cast<f32>(x), static_cast<f32>(y), static_cast<f32>(z)),
                               Vec3(0.0f, 0.0f, -1.0f), Vec3(0.0f, 1.0f, 0.0f));
        }
        result = Value::nil();
        return true;
    }
    return false;
}

constexpr u32 kUiTextSlots = 512;

bool callUi(VM &vm, BuiltinId id, const Value *args, u32 argc, Value &result,
            ScriptError &error)
{
    ScriptBindings *bindings = vm.bindings();
    ui::Context *ui = bindings != nullptr ? bindings->ui : nullptr;
    if (id == BuiltinId::UiLabel) {
        std::string text;
        if (!expectString(vm, args, argc, 0, text, "ui.label", error)) {
            return false;
        }
        if (ui != nullptr) {
            if (bindings == nullptr) {
                result = Value::nil();
                return true;
            }
            const char *stable = bindings->storeUiText(text, error, "ui.label");
            if (stable == nullptr) {
                return false;
            }
            ui->label(stable);
        }
        result = Value::nil();
        return true;
    }
    if (id == BuiltinId::UiButton) {
        std::string text;
        if (!expectString(vm, args, argc, 0, text, "ui.button", error)) {
            return false;
        }
        if (ui != nullptr) {
            if (bindings == nullptr) {
                result = Value::makeBool(false);
                return true;
            }
            const char *stable = bindings->storeUiText(text, error, "ui.button");
            if (stable == nullptr) {
                return false;
            }
            result = Value::makeBool(ui->button(stable));
        } else {
            result = Value::makeBool(false);
        }
        return true;
    }
    if (id == BuiltinId::UiCheckbox) {
        std::string label;
        if (!expectString(vm, args, argc, 0, label, "ui.checkbox", error)) {
            return false;
        }
        const bool initial = argc > 1u && vm.truthy(args[1]);
        if (bindings == nullptr || ui == nullptr) {
            result = Value::makeBool(initial);
            return true;
        }
        const char *stable = bindings->storeUiText(label, error, "ui.checkbox");
        if (stable == nullptr) {
            return false;
        }
        bool *stored = nullptr;
        for (auto &entry : bindings->checkboxStates) {
            if (entry.first == label) {
                stored = &entry.second;
                break;
            }
        }
        if (stored == nullptr) {
            bindings->checkboxStates.emplace_back(label, initial);
            stored = &bindings->checkboxStates.back().second;
        }
        (void)ui->checkbox(stable, *stored);
        result = Value::makeBool(*stored);
        return true;
    }
    if (id == BuiltinId::UiTextWidth) {
        std::string text;
        if (!expectString(vm, args, argc, 0, text, "ui.text_width", error)) {
            return false;
        }
        const f64 width = ui != nullptr ? static_cast<f64>(ui->textWidth(text.c_str(), 14)) : 0.0;
        result = Value::makeNumber(width);
        return true;
    }
    return false;
}

bool callPureBuiltin(VM &vm, BuiltinId id, const Value *args, u32 argc, Value &result,
                     ScriptError &error)
{
    switch (id) {
    case BuiltinId::Len: {
        if (argc < 1u) {
            setErrorMessage(error, "'len' expects 1 argument");
            return false;
        }
        if (args[0].type == ValueType::String) {
            result = Value::makeNumber(static_cast<f64>(vm.stringValue(args[0].index).size()));
            return true;
        }
        if (args[0].type == ValueType::Table) {
            const ScriptTable *table = vm.tableAt(args[0].index);
            if (table == nullptr) {
                setErrorMessage(error, "'len' received an invalid table");
                return false;
            }
            result = Value::makeNumber(static_cast<f64>(table->array.size()));
            return true;
        }
        setErrorMessage(error, "'len' expects a table or a string");
        return false;
    }
    case BuiltinId::Print: {
        std::string line;
        for (u32 i = 0; i < argc; ++i) {
            std::string part;
            if (!vm.toString(args[i], part)) {
                setErrorMessage(error, "'print' cannot convert an argument");
                return false;
            }
            if (i > 0u) {
                line.push_back(' ');
            }
            line += part;
        }
        line.push_back('\n');
        vm.appendLog(line);
        result = Value::nil();
        return true;
    }
    case BuiltinId::Str: {
        std::string text;
        if (!vm.toString(args[0], text)) {
            setErrorMessage(error, "'str' cannot convert an argument");
            return false;
        }
        result = vm.makeString(text);
        if (result.type != ValueType::String) {
            setErrorMessage(error, "string limit exceeded");
            return false;
        }
        return true;
    }
    case BuiltinId::Num: {
        if (args[0].type == ValueType::Number) {
            result = args[0];
            return true;
        }
        if (args[0].type == ValueType::Bool) {
            result = Value::makeNumber(args[0].boolean ? 1.0 : 0.0);
            return true;
        }
        if (args[0].type == ValueType::String) {
            std::string text;
            if (!expectString(vm, args, argc, 0, text, "num", error)) {
                return false;
            }
            char *end = nullptr;
            const f64 value = std::strtod(text.c_str(), &end);
            if (end == text.c_str()) {
                setErrorMessage(error, formatText("'num' cannot convert '%s'", text.c_str()));
                return false;
            }
            while (*end == ' ' || *end == '\t' || *end == '\n' || *end == '\r') {
                ++end;
            }
            if (*end != '\0' || !std::isfinite(value)) {
                setErrorMessage(error, formatText("'num' cannot convert '%s'", text.c_str()));
                return false;
            }
            result = Value::makeNumber(value);
            return true;
        }
        setErrorMessage(error, "'num' expects a number, a bool or a string");
        return false;
    }
    case BuiltinId::Bool:
        result = Value::makeBool(vm.truthy(args[0]));
        return true;
    case BuiltinId::Type:
        result = vm.makeString(valueTypeName(args[0].type));
        if (result.type != ValueType::String) {
            setErrorMessage(error, "string limit exceeded");
            return false;
        }
        return true;
    case BuiltinId::Has: {
        if (args[0].type != ValueType::Table) {
            setErrorMessage(error, "'has' argument 1 expects a table");
            return false;
        }
        Value ignored;
        result = Value::makeBool(vm.tableGet(args[0], args[1], ignored));
        return true;
    }
    case BuiltinId::Abs: {
        f64 x = 0.0;
        if (!expectNumber(vm, args, argc, 0, x, "abs", error)) return false;
        result = Value::makeNumber(std::fabs(x));
        return true;
    }
    case BuiltinId::Min: {
        f64 a = 0.0, b = 0.0;
        if (!expectNumber(vm, args, argc, 0, a, "min", error) ||
            !expectNumber(vm, args, argc, 1, b, "min", error)) return false;
        result = Value::makeNumber(a < b ? a : b);
        return true;
    }
    case BuiltinId::Max: {
        f64 a = 0.0, b = 0.0;
        if (!expectNumber(vm, args, argc, 0, a, "max", error) ||
            !expectNumber(vm, args, argc, 1, b, "max", error)) return false;
        result = Value::makeNumber(a > b ? a : b);
        return true;
    }
    case BuiltinId::Sqrt: {
        f64 x = 0.0;
        if (!expectNumber(vm, args, argc, 0, x, "sqrt", error)) return false;
        if (x < 0.0) {
            setErrorMessage(error, "'sqrt' of a negative number");
            return false;
        }
        result = Value::makeNumber(std::sqrt(x));
        return true;
    }
    case BuiltinId::Floor:
    case BuiltinId::Ceil:
    case BuiltinId::Sin:
    case BuiltinId::Cos: {
        static const char *names[] = {"floor", "ceil", "sin", "cos"};
        const char *name = names[static_cast<u32>(id) - static_cast<u32>(BuiltinId::Floor)];
        f64 x = 0.0;
        if (!expectNumber(vm, args, argc, 0, x, name, error)) return false;
        if (id == BuiltinId::Floor) result = Value::makeNumber(std::floor(x));
        else if (id == BuiltinId::Ceil) result = Value::makeNumber(std::ceil(x));
        else if (id == BuiltinId::Sin) result = Value::makeNumber(std::sin(x));
        else result = Value::makeNumber(std::cos(x));
        return true;
    }
    case BuiltinId::Clamp: {
        f64 x = 0.0, lo = 0.0, hi = 0.0;
        if (!expectNumber(vm, args, argc, 0, x, "clamp", error) ||
            !expectNumber(vm, args, argc, 1, lo, "clamp", error) ||
            !expectNumber(vm, args, argc, 2, hi, "clamp", error)) return false;
        if (lo > hi) {
            setErrorMessage(error, "'clamp' expects min <= max");
            return false;
        }
        result = Value::makeNumber(x < lo ? lo : (x > hi ? hi : x));
        return true;
    }
    case BuiltinId::Random:
        result = vm.nextRandom();
        return true;
    default:
        break;
    }
    return false;
}

} // namespace

void ScriptBindings::attachEngine(Engine &engineToUse) noexcept
{
    engine = &engineToUse;
    world = &engineToUse.world();
    audio = &engineToUse.audio();
    ui = &engineToUse.ui();
}

const char *ScriptBindings::storeUiText(const std::string &text, ScriptError &error,
                                        const char *builtin)
{
    if (uiTexts.size() < kUiTextSlots) {
        uiTexts.resize(kUiTextSlots);
    }
    if (uiTextCursor >= uiTexts.size()) {
        setErrorMessage(error, formatText("'%s' exceeded %u UI labels in one frame", builtin,
                                          static_cast<unsigned>(kUiTextSlots)));
        return nullptr;
    }
    std::string &slot = uiTexts[uiTextCursor++];
    slot = text;
    return slot.c_str();
}

u32 builtinCount() noexcept
{
    return kBuiltinCount;
}

const BuiltinInfo *builtinAt(u32 id) noexcept
{
    return id < kBuiltinCount ? &kBuiltins[id] : nullptr;
}

const BuiltinInfo *findBuiltin(const char *name, u32 length) noexcept
{
    if (name == nullptr) {
        return nullptr;
    }
    for (u32 i = 0; i < kBuiltinCount; ++i) {
        const char *candidate = kBuiltins[i].name;
        if (std::strlen(candidate) == length && std::strncmp(candidate, name, length) == 0) {
            return &kBuiltins[i];
        }
    }
    return nullptr;
}

bool isReservedName(const char *name, u32 length) noexcept
{
    if (name == nullptr) {
        return false;
    }
    for (const char *ns : kNamespaces) {
        if (std::strlen(ns) == length && std::strncmp(ns, name, length) == 0) {
            return true;
        }
    }
    for (u32 i = 0; i < kBuiltinCount; ++i) {
        const BuiltinInfo &info = kBuiltins[i];
        if (hasDot(info.name, static_cast<u32>(std::strlen(info.name)))) {
            continue;
        }
        if (std::strlen(info.name) == length && std::strncmp(info.name, name, length) == 0) {
            return true;
        }
    }
    return false;
}

bool callBuiltin(VM &vm, u32 id, const Value *args, u32 argc, Value &result,
                 ScriptError &error)
{
    const BuiltinInfo *info = builtinAt(id);
    if (info == nullptr) {
        setErrorMessage(error, "invalid builtin id");
        return false;
    }
    if (argc < info->minArgs || (info->maxArgs != 255u && argc > info->maxArgs)) {
        setErrorMessage(error, formatText("'%s' expects %u..%u arguments, got %u", info->name,
                                          static_cast<unsigned>(info->minArgs),
                                          static_cast<unsigned>(info->maxArgs),
                                          static_cast<unsigned>(argc)));
        return false;
    }
    const BuiltinId builtin = static_cast<BuiltinId>(id);
    if (id <= static_cast<u32>(BuiltinId::Random)) {
        return callPureBuiltin(vm, builtin, args, argc, result, error);
    }
    if (id <= static_cast<u32>(BuiltinId::WorldCount)) {
        return callWorld(vm, builtin, args, argc, result, error);
    }
    if (id <= static_cast<u32>(BuiltinId::InputMouseClicked)) {
        if (vm.bindings() == nullptr) {
            setErrorMessage(error, "input binding is not configured");
            return false;
        }
        const ScriptBindings &bindings = *vm.bindings();
        switch (builtin) {
        case BuiltinId::InputKey: {
            bool ok = true;
            const i32 code = keyCodeFromValue(vm, args[0], ok, error);
            if (!ok) return false;
            result = Value::makeBool(inputKeyDown(bindings, code));
            return true;
        }
        case BuiltinId::InputMouseX:
            result = Value::makeNumber(inputMousePosition(bindings).x);
            return true;
        case BuiltinId::InputMouseY:
            result = Value::makeNumber(inputMousePosition(bindings).y);
            return true;
        case BuiltinId::InputMouseDx:
            result = Value::makeNumber(inputMouseDelta(bindings).x);
            return true;
        case BuiltinId::InputMouseDy:
            result = Value::makeNumber(inputMouseDelta(bindings).y);
            return true;
        case BuiltinId::InputMouseDown:
        case BuiltinId::InputMouseClicked: {
            f64 button = 0.0;
            if (!expectNumber(vm, args, argc, 0, button,
                              builtin == BuiltinId::InputMouseDown ? "input.mouse_down"
                                                                   : "input.mouse_clicked",
                              error)) {
                return false;
            }
            if (button < 0.0 || button > 2.0) {
                setErrorMessage(error, "mouse button must be 0 (left), 1 (right) or 2 (middle)");
                return false;
            }
            const i32 index = static_cast<i32>(button);
            result = Value::makeBool(builtin == BuiltinId::InputMouseDown
                                         ? inputMouseDown(bindings, index)
                                         : inputMouseClicked(bindings, index));
            return true;
        }
        default:
            break;
        }
        return false;
    }
    if (id <= static_cast<u32>(BuiltinId::AudioSetListener)) {
        return callAudio(vm, builtin, args, argc, result, error);
    }
    if (id <= static_cast<u32>(BuiltinId::UiTextWidth)) {
        return callUi(vm, builtin, args, argc, result, error);
    }
    setErrorMessage(error, "unknown builtin");
    return false;
}

} // namespace apex::script
