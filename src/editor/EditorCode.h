#pragma once

// Code panel backing store: a text buffer with cursor and selection, undo/redo
// history, file save/load, language detection and a per-character syntax
// classifier for coloring. It is headless (ApexEditorCheck exercises it) and
// used by the Code panel of the editor.

#include <string>
#include <vector>

#include "core/types.h"

namespace apex::editor {

class CodeBuffer {
public:
    static constexpr usize kMaxText = 256u * 1024u;
    static constexpr u32 kMaxHistory = 64;

    enum class Language : u8 {
        Plain = 0,
        Cpp,
        ApexScene,
        ApexScript,
    };

    [[nodiscard]] static Language languageForPath(const char *path) noexcept;
    [[nodiscard]] static const char *languageName(Language language) noexcept;
    // Fills `kinds` with one class per byte: 0 plain, 1 keyword, 2 string,
    // 3 comment, 4 number, 5 preprocessor.
    static void classifyLine(Language language, const std::string &line,
                             std::vector<u8> &kinds);

    void clear() noexcept;
    [[nodiscard]] bool loadFile(const char *path);
    [[nodiscard]] bool saveFile();
    [[nodiscard]] bool saveFileAs(const char *path);
    void setDocument(const char *path, const std::string &text);

    [[nodiscard]] const std::string &path() const noexcept { return path_; }
    [[nodiscard]] const std::string &text() const noexcept { return text_; }
    [[nodiscard]] bool dirty() const noexcept { return dirty_; }
    [[nodiscard]] Language language() const noexcept { return language_; }
    [[nodiscard]] usize cursor() const noexcept { return cursor_; }
    [[nodiscard]] usize anchor() const noexcept { return anchor_; }
    [[nodiscard]] bool hasSelection() const noexcept { return anchor_ != cursor_; }
    [[nodiscard]] usize selectionStart() const noexcept;
    [[nodiscard]] usize selectionEnd() const noexcept;

    void setCursor(usize pos, bool extend = false) noexcept;
    void selectAll() noexcept;
    void clearSelection() noexcept;

    bool insert(char c);
    bool insertText(const char *text);
    bool backspace();
    bool deleteForward();
    bool deleteSelection();
    bool moveHorizontal(i32 direction, bool extend);
    bool moveVertical(i32 direction, bool extend);
    bool moveLineHome(bool extend);
    bool moveLineEnd(bool extend);

    [[nodiscard]] bool canUndo() const noexcept { return !undo_.empty(); }
    [[nodiscard]] bool canRedo() const noexcept { return !redo_.empty(); }
    bool undo();
    bool redo();

    [[nodiscard]] u32 lineCount() const noexcept;
    void lineCol(usize pos, u32 &line, u32 &col) const noexcept;
    [[nodiscard]] usize lineStart(u32 line) const noexcept;
    [[nodiscard]] usize lineLength(u32 line) const noexcept;
    [[nodiscard]] usize positionAt(u32 line, u32 col) const noexcept;

private:
    struct Snapshot {
        std::string text;
        usize cursor = 0;
        usize anchor = 0;
    };

    void pushHistory();
    void replaceSelection(const std::string &with);

    std::string path_;
    std::string text_;
    Language language_ = Language::Plain;
    usize cursor_ = 0;
    usize anchor_ = 0;
    bool dirty_ = false;
    std::vector<Snapshot> undo_;
    std::vector<Snapshot> redo_;
};

struct CodeBuildResult {
    bool ok = false;
    int exitCode = -1;
    std::string output;
};

// Runs a shell command and captures its output (F5 build in the Code panel).
[[nodiscard]] CodeBuildResult runShellCommand(const char *command);

} // namespace apex::editor
