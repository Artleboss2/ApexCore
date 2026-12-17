#include "editor/EditorCode.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace apex::editor {

namespace {

bool isIdentStart(char c) noexcept
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool isIdentChar(char c) noexcept
{
    return isIdentStart(c) || (c >= '0' && c <= '9');
}

bool isDigit(char c) noexcept
{
    return c >= '0' && c <= '9';
}

bool inList(const char *word, const char *const *list, usize count) noexcept
{
    for (usize i = 0; i < count; ++i) {
        if (std::strcmp(word, list[i]) == 0) {
            return true;
        }
    }
    return false;
}

const char *const kCppKeywords[] = {
    "int",      "float",    "double",  "void",      "bool",     "char",    "const",
    "static",   "struct",   "class",   "enum",      "namespace", "return", "if",
    "else",     "for",      "while",   "switch",    "case",     "break",   "continue",
    "true",     "false",    "nullptr", "auto",      "unsigned", "signed",  "size_t",
    "uint32_t", "uint64_t", "int32_t", "int64_t",   "u8",       "u32",     "u64",
    "i32",      "f32",      "f64",     "using",     "template", "typename", "noexcept",
    "override", "constexpr", "inline", "virtual", "public", "private", "protected",
    "new", "delete", "this", "operator", "throw", "try", "catch", "std", "string",
    "vector",
};

const char *const kSceneKeywords[] = {
    "scene",     "version",    "entity",   "parent",    "transform", "position",
    "rotation",  "scale",      "mesh",     "material",  "color",     "roughness",
    "metallic",  "emissive",   "collider", "box",       "sphere",    "capsule",
    "light",     "directional", "point",   "spot",      "script",    "animation",
    "clip",      "duration",   "loop",     "key",       "trigger",   "quad",
    "cylinder",  "white",      "checker",  "brick",     "grass",     "asphalt",
    "metal",     "target",     "wood",
};

const char *const kScriptKeywords[] = {
    "let",  "fn",   "if",   "else", "while", "for",  "return", "true",
    "false", "nil", "and",  "or",   "not",   "do",   "break",  "continue",
};

// Normalizes CRLF input to LF so cursors and line math are simple.
std::string normalizeText(const std::string &in)
{
    std::string out;
    out.reserve(in.size());
    for (usize i = 0; i < in.size(); ++i) {
        if (in[i] == '\r') {
            if (i + 1u < in.size() && in[i + 1u] == '\n') {
                continue;
            }
            out.push_back('\n');
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

} // namespace

CodeBuffer::Language CodeBuffer::languageForPath(const char *path) noexcept
{
    if (path == nullptr) {
        return Language::Plain;
    }
    const usize length = std::strlen(path);
    auto endsWith = [&](const char *suffix) {
        const usize suffixLength = std::strlen(suffix);
        if (suffixLength > length) {
            return false;
        }
        return std::strcmp(path + length - suffixLength, suffix) == 0;
    };
    if (endsWith(".cpp") || endsWith(".h") || endsWith(".hpp") || endsWith(".c")) {
        return Language::Cpp;
    }
    if (endsWith(".apex")) {
        return Language::ApexScene;
    }
    if (endsWith(".apexscript")) {
        return Language::ApexScript;
    }
    return Language::Plain;
}

const char *CodeBuffer::languageName(Language language) noexcept
{
    switch (language) {
    case Language::Cpp:
        return "C++";
    case Language::ApexScene:
        return "Scene Apex";
    case Language::ApexScript:
        return "ApexScript";
    default:
        return "Texte";
    }
}

void CodeBuffer::classifyLine(Language language, const std::string &line,
                              std::vector<u8> &kinds)
{
    kinds.assign(line.size(), 0);
    if (language == Language::Plain || line.empty()) {
        return;
    }
    const usize length = line.size();
    bool sawCode = false;
    usize i = 0;
    while (i < length) {
        const char c = line[i];
        if (c == '#' && !sawCode) {
            const u8 kind = language == Language::Cpp ? 5u : 3u;
            for (usize k = i; k < length; ++k) {
                kinds[k] = kind;
            }
            return;
        }
        if (c == '/' && i + 1u < length && line[i + 1u] == '/') {
            for (usize k = i; k < length; ++k) {
                kinds[k] = 3u;
            }
            return;
        }
        if (c == '"' || c == '\'') {
            const char quote = c;
            usize j = i + 1u;
            while (j < length && line[j] != quote) {
                if (line[j] == '\\' && j + 1u < length) {
                    ++j;
                }
                ++j;
            }
            if (j < length) {
                ++j;
            }
            for (usize k = i; k < j; ++k) {
                kinds[k] = 2u;
            }
            sawCode = true;
            i = j;
            continue;
        }
        if (isDigit(c) || (c == '.' && i + 1u < length && isDigit(line[i + 1u]))) {
            usize j = i + 1u;
            while (j < length && (isIdentChar(line[j]) || line[j] == '.')) {
                ++j;
            }
            for (usize k = i; k < j; ++k) {
                kinds[k] = 4u;
            }
            sawCode = true;
            i = j;
            continue;
        }
        if (isIdentStart(c)) {
            usize j = i + 1u;
            while (j < length && isIdentChar(line[j])) {
                ++j;
            }
            const std::string word = line.substr(i, j - i);
            bool keyword = false;
            if (language == Language::Cpp) {
                keyword = inList(word.c_str(), kCppKeywords,
                                 sizeof(kCppKeywords) / sizeof(kCppKeywords[0]));
            } else if (language == Language::ApexScene) {
                keyword = inList(word.c_str(), kSceneKeywords,
                                 sizeof(kSceneKeywords) / sizeof(kSceneKeywords[0]));
            } else if (language == Language::ApexScript) {
                keyword = inList(word.c_str(), kScriptKeywords,
                                 sizeof(kScriptKeywords) / sizeof(kScriptKeywords[0]));
            }
            if (keyword) {
                for (usize k = i; k < j; ++k) {
                    kinds[k] = 1u;
                }
            }
            sawCode = true;
            i = j;
            continue;
        }
        if (c != ' ' && c != '\t') {
            sawCode = true;
        }
        ++i;
    }
}

void CodeBuffer::clear() noexcept
{
    path_.clear();
    text_.clear();
    language_ = Language::Plain;
    cursor_ = 0;
    anchor_ = 0;
    dirty_ = false;
    undo_.clear();
    redo_.clear();
}

bool CodeBuffer::loadFile(const char *path)
{
    if (path == nullptr || path[0] == '\0') {
        return false;
    }
    std::FILE *file = std::fopen(path, "rb");
    if (file == nullptr) {
        return false;
    }
    std::string raw;
    char buffer[4096];
    usize read = 0;
    while ((read = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        raw.append(buffer, read);
    }
    const bool readOk = std::ferror(file) == 0;
    std::fclose(file);
    if (!readOk) {
        return false;
    }
    if (raw.size() > kMaxText) {
        raw.resize(kMaxText);
    }
    path_ = path;
    text_ = normalizeText(raw);
    language_ = languageForPath(path);
    cursor_ = 0;
    anchor_ = 0;
    dirty_ = false;
    undo_.clear();
    redo_.clear();
    return true;
}

bool CodeBuffer::saveFile()
{
    if (path_.empty()) {
        return false;
    }
    std::FILE *file = std::fopen(path_.c_str(), "wb");
    if (file == nullptr) {
        return false;
    }
    const bool ok = std::fwrite(text_.data(), 1, text_.size(), file) == text_.size();
    if (std::fclose(file) != 0 || !ok) {
        return false;
    }
    dirty_ = false;
    return true;
}

bool CodeBuffer::saveFileAs(const char *path)
{
    if (path == nullptr || path[0] == '\0') {
        return false;
    }
    path_ = path;
    language_ = languageForPath(path);
    return saveFile();
}

void CodeBuffer::setDocument(const char *path, const std::string &text)
{
    path_ = path != nullptr ? path : "";
    text_ = normalizeText(text);
    if (text_.size() > kMaxText) {
        text_.resize(kMaxText);
    }
    language_ = languageForPath(path_.c_str());
    cursor_ = 0;
    anchor_ = 0;
    dirty_ = false;
    undo_.clear();
    redo_.clear();
}

usize CodeBuffer::selectionStart() const noexcept
{
    return cursor_ < anchor_ ? cursor_ : anchor_;
}

usize CodeBuffer::selectionEnd() const noexcept
{
    return cursor_ < anchor_ ? anchor_ : cursor_;
}

void CodeBuffer::setCursor(usize pos, bool extend) noexcept
{
    const usize clamped = pos > text_.size() ? text_.size() : pos;
    cursor_ = clamped;
    if (!extend) {
        anchor_ = clamped;
    }
}

void CodeBuffer::selectAll() noexcept
{
    anchor_ = 0;
    cursor_ = text_.size();
}

void CodeBuffer::clearSelection() noexcept
{
    anchor_ = cursor_;
}

void CodeBuffer::pushHistory()
{
    undo_.push_back(Snapshot{text_, cursor_, anchor_});
    if (undo_.size() > kMaxHistory) {
        undo_.erase(undo_.begin());
    }
    redo_.clear();
}

void CodeBuffer::replaceSelection(const std::string &with)
{
    const usize start = selectionStart();
    const usize end = selectionEnd();
    text_.replace(start, end - start, with);
    cursor_ = start + with.size();
    anchor_ = cursor_;
}

bool CodeBuffer::insert(char c)
{
    if (c == '\0') {
        return false;
    }
    if (c == '\r') {
        c = '\n';
    }
    const bool printable = (c >= 0x20 && c != 0x7F) || c == '\n' || c == '\t';
    if (!printable) {
        return false;
    }
    const usize base = text_.size() - (selectionEnd() - selectionStart());
    if (base + 1u > kMaxText) {
        return false;
    }
    pushHistory();
    const std::string one(1, c);
    replaceSelection(one);
    dirty_ = true;
    return true;
}

bool CodeBuffer::insertText(const char *text)
{
    if (text == nullptr || text[0] == '\0') {
        return false;
    }
    std::string clean;
    const std::string raw(text);
    clean = normalizeText(raw);
    const usize base = text_.size() - (selectionEnd() - selectionStart());
    if (base + clean.size() > kMaxText) {
        clean.resize(kMaxText > base ? kMaxText - base : 0u);
    }
    if (clean.empty()) {
        return false;
    }
    pushHistory();
    replaceSelection(clean);
    dirty_ = true;
    return true;
}

bool CodeBuffer::backspace()
{
    if (hasSelection()) {
        return deleteSelection();
    }
    if (cursor_ == 0u) {
        return false;
    }
    pushHistory();
    text_.erase(cursor_ - 1u, 1u);
    --cursor_;
    anchor_ = cursor_;
    dirty_ = true;
    return true;
}

bool CodeBuffer::deleteForward()
{
    if (hasSelection()) {
        return deleteSelection();
    }
    if (cursor_ >= text_.size()) {
        return false;
    }
    pushHistory();
    text_.erase(cursor_, 1u);
    dirty_ = true;
    return true;
}

bool CodeBuffer::deleteSelection()
{
    if (!hasSelection()) {
        return false;
    }
    pushHistory();
    replaceSelection(std::string());
    dirty_ = true;
    return true;
}

bool CodeBuffer::moveHorizontal(i32 direction, bool extend)
{
    if (direction == 0) {
        return false;
    }
    usize next = cursor_;
    if (!extend && hasSelection()) {
        next = direction < 0 ? selectionStart() : selectionEnd();
    } else if (direction < 0) {
        if (cursor_ > 0u) {
            next = cursor_ - 1u;
        }
    } else if (cursor_ < text_.size()) {
        next = cursor_ + 1u;
    }
    const bool moved = next != cursor_ || (!extend && hasSelection());
    cursor_ = next;
    if (!extend) {
        anchor_ = next;
    }
    return moved;
}

bool CodeBuffer::moveVertical(i32 direction, bool extend)
{
    if (direction == 0) {
        return false;
    }
    u32 line = 0;
    u32 col = 0;
    lineCol(cursor_, line, col);
    const u32 total = lineCount();
    i32 target = static_cast<i32>(line) + direction;
    if (target < 0) {
        target = 0;
    }
    if (target >= static_cast<i32>(total)) {
        target = static_cast<i32>(total) - 1;
    }
    const usize pos = positionAt(static_cast<u32>(target), col);
    if (pos == cursor_) {
        return false;
    }
    cursor_ = pos;
    if (!extend) {
        anchor_ = cursor_;
    }
    return true;
}

bool CodeBuffer::moveLineHome(bool extend)
{
    u32 line = 0;
    u32 col = 0;
    lineCol(cursor_, line, col);
    const usize pos = lineStart(line);
    const bool moved = pos != cursor_;
    cursor_ = pos;
    if (!extend) {
        anchor_ = cursor_;
    }
    return moved;
}

bool CodeBuffer::moveLineEnd(bool extend)
{
    u32 line = 0;
    u32 col = 0;
    lineCol(cursor_, line, col);
    const usize pos = lineStart(line) + lineLength(line);
    const bool moved = pos != cursor_;
    cursor_ = pos;
    if (!extend) {
        anchor_ = cursor_;
    }
    return moved;
}

bool CodeBuffer::undo()
{
    if (undo_.empty()) {
        return false;
    }
    redo_.push_back(Snapshot{text_, cursor_, anchor_});
    Snapshot snapshot = undo_.back();
    undo_.pop_back();
    text_ = std::move(snapshot.text);
    cursor_ = snapshot.cursor;
    anchor_ = snapshot.anchor;
    if (cursor_ > text_.size()) {
        cursor_ = text_.size();
    }
    if (anchor_ > text_.size()) {
        anchor_ = text_.size();
    }
    dirty_ = true;
    return true;
}

bool CodeBuffer::redo()
{
    if (redo_.empty()) {
        return false;
    }
    undo_.push_back(Snapshot{text_, cursor_, anchor_});
    Snapshot snapshot = redo_.back();
    redo_.pop_back();
    text_ = std::move(snapshot.text);
    cursor_ = snapshot.cursor;
    anchor_ = snapshot.anchor;
    if (cursor_ > text_.size()) {
        cursor_ = text_.size();
    }
    if (anchor_ > text_.size()) {
        anchor_ = text_.size();
    }
    dirty_ = true;
    return true;
}

u32 CodeBuffer::lineCount() const noexcept
{
    u32 lines = 1;
    for (char c : text_) {
        if (c == '\n') {
            ++lines;
        }
    }
    return lines;
}

void CodeBuffer::lineCol(usize pos, u32 &line, u32 &col) const noexcept
{
    if (pos > text_.size()) {
        pos = text_.size();
    }
    line = 0;
    usize lastStart = 0;
    for (usize i = 0; i < pos; ++i) {
        if (text_[i] == '\n') {
            ++line;
            lastStart = i + 1u;
        }
    }
    col = static_cast<u32>(pos - lastStart);
}

usize CodeBuffer::lineStart(u32 line) const noexcept
{
    if (line == 0u) {
        return 0u;
    }
    u32 current = 0;
    for (usize i = 0; i < text_.size(); ++i) {
        if (text_[i] == '\n') {
            ++current;
            if (current == line) {
                return i + 1u;
            }
        }
    }
    return text_.size();
}

usize CodeBuffer::lineLength(u32 line) const noexcept
{
    const usize start = lineStart(line);
    usize end = start;
    while (end < text_.size() && text_[end] != '\n') {
        ++end;
    }
    return end - start;
}

usize CodeBuffer::positionAt(u32 line, u32 col) const noexcept
{
    const usize start = lineStart(line);
    const usize length = lineLength(line);
    const usize wanted = static_cast<usize>(col);
    return start + (wanted > length ? length : wanted);
}

CodeBuildResult runShellCommand(const char *command)
{
    CodeBuildResult result;
    if (command == nullptr || command[0] == '\0') {
        return result;
    }
#ifdef _WIN32
    std::FILE *pipe = _popen(command, "r");
#else
    std::FILE *pipe = popen(command, "r");
#endif
    if (pipe == nullptr) {
        result.output = "cannot start build command";
        return result;
    }
    char buffer[512];
    while (std::fgets(buffer, sizeof(buffer), pipe) != nullptr) {
        result.output += buffer;
    }
#ifdef _WIN32
    const int status = _pclose(pipe);
#else
    const int status = pclose(pipe);
#endif
    result.exitCode = status;
    result.ok = status == 0;
    return result;
}

} // namespace apex::editor
