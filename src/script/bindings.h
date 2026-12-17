#pragma once

// Host bindings exposed to scripts: world/entities, input, audio and UI.
// The binding object is plain data so headless tests can inject their own
// world, input state and UI context.

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "audio/audio.h"
#include "script/error.h"
#include "script/value.h"

namespace apex {
class World;
class Engine;
namespace ui {
class Context;
}
} // namespace apex

namespace apex::script {

class VM;

struct ScriptInput {
    bool keys[256]{};
    Vec2 mouse{0.0f, 0.0f};
    Vec2 mouseDelta{0.0f, 0.0f};
    bool mouseDown[3]{};
    bool mouseClicked[3]{};
};

struct ScriptBindings {
    World *world = nullptr;
    audio::Audio *audio = nullptr;
    ui::Context *ui = nullptr;
    const ScriptInput *input = nullptr;
    ScriptInput ownedInput{};
    Engine *engine = nullptr;

    // Procedural tones stay alive while the audio mixer can still read them.
    std::vector<std::unique_ptr<audio::Sound>> sounds;
    std::vector<std::pair<std::string, bool>> checkboxStates;
    // UI widgets keep the text pointer until endFrame(); call beginUiFrame()
    // before the script overlay callback so this ring can be reused each frame.
    std::vector<std::string> uiTexts;
    u32 uiTextCursor = 0;

    void attachEngine(Engine &engineToUse) noexcept;
    void beginUiFrame() noexcept { uiTextCursor = 0; }
    [[nodiscard]] const char *storeUiText(const std::string &text, ScriptError &error,
                                          const char *builtin);
};

struct BuiltinInfo {
    const char *name;
    u8 minArgs;
    u8 maxArgs;
};

[[nodiscard]] u32 builtinCount() noexcept;
[[nodiscard]] const BuiltinInfo *builtinAt(u32 id) noexcept;
[[nodiscard]] const BuiltinInfo *findBuiltin(const char *name, u32 length) noexcept;
[[nodiscard]] bool isReservedName(const char *name, u32 length) noexcept;
bool callBuiltin(VM &vm, u32 id, const Value *args, u32 argc, Value &result,
                 ScriptError &error);

} // namespace apex::script
