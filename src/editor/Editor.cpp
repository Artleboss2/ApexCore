// Renderbud Editor: scenes are text, and so is the game code.
//
// The window is split into an entity list, a 3D viewport rendered by the
// engine, and a code panel. The panel holds several files at once: a scene
// (.apex, parsed into the viewport) and real C++ sources from the project.
//
//   F5    scene tab: re-read the text.  C++ tab: build the project.
//   F4    jump to the line of the first compiler error.
//   Ctrl+S save the active file.  Ctrl+O open any file.
//   Ctrl+Z undo, Ctrl+Y redo: a history of snapshots per tab.
//   F6/F7 next and previous tab.
//   Home/End, Ctrl+Word, Ctrl+Home/End, PageUp/PageDown: caret movement.
//   Brackets and quotes close themselves; Enter keeps the indentation.
//
// C++ files get a real highlighter (comments, strings, preprocessor, keywords,
// types, numbers) and horizontal scrolling, so long lines stay editable. The
// build runs on a worker thread, so the window keeps drawing while it compiles.
//
// The scene grammar and the parser live in SceneParser.cpp, shared with the
// headless checker (ApexSceneCheck), so the language is tested without typing.

#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "apex/Renderbud.h"
#include "editor/SceneParser.h"

namespace {

constexpr apex::u32 kBufferBytes = 4096;
constexpr apex::u32 kMaxSceneLines = 256;
constexpr apex::i32 kLineHeight = 19;
constexpr apex::i32 kTextSize = 14;

// Layout, in back-buffer pixels.
constexpr apex::i32 kTopBarHeight = 30;
constexpr apex::i32 kStatusHeight = 30;
constexpr apex::i32 kLeftWidth = 230;
constexpr apex::i32 kCodeX = 900;
constexpr apex::i32 kCodeWidth = 380;
constexpr apex::i32 kCodeTop = 64;
constexpr apex::i32 kGutterWidth = 34;
constexpr apex::i32 kCodeTextX = kCodeX + kGutterWidth + 8;

// Documents. Six tabs of 40 KiB: a source file from this project fits whole,
// and the storage is static, so no allocation happens while you type.
constexpr apex::u32 kMaxDocs = 6;
constexpr apex::u32 kDocBytes = 40000;
constexpr apex::u32 kMaxCodeLines = 2048;
constexpr apex::i32 kTabHeaderY = 6;

// Colours, 0x00RRGGBB.
constexpr apex::u32 kBarColor = 0x1b1b24;
constexpr apex::u32 kPanelColor = 0x22222c;
constexpr apex::u32 kCodeColor = 0x1e1e27;
constexpr apex::u32 kGutterColor = 0x181820;
constexpr apex::u32 kAccent = 0x4fa3ff;
constexpr apex::u32 kTextColor = 0xd2d2dc;
constexpr apex::u32 kDimColor = 0x7a7a88;
constexpr apex::u32 kNumberColor = 0xb5cea8;
constexpr apex::u32 kCommentColor = 0x6a9955;
constexpr apex::u32 kKeywordColor = 0x569cd6;
constexpr apex::u32 kTypeColor = 0x4ec9b0;
constexpr apex::u32 kStringColor = 0xce9178;
constexpr apex::u32 kPreprocColor = 0xc586c0;
constexpr apex::u32 kCareColor = 0xf0f0f4;
constexpr apex::u32 kLineColor = 0x2a2a38;
constexpr apex::u32 kErrorColor = 0x5a1f22;
constexpr apex::u32 kOkColor = 0x8ee08e;
constexpr apex::u32 kFailColor = 0xff8a8a;

const char kDefaultScene[] =
    "# scene.apex\n"
    "# F5 relance la scene\n"
    "\n"
    "quad 0 0 0 300 1 300 grass\n"
    "box 0 .5 0 9 1 9 brick .92 .58 .48\n"
    "box 0 1.5 -6 9 1 9 brick .88 .55 .45\n"
    "box 0 3 -12 9 4 9 metal .55 .58 .62\n"
    "sphere 5.5 1.5 3 3 3 3 metal .85 .86 .95\n"
    "cylinder -5.5 1.5 3 1.5 3 1.5 wood .65 .42 .26\n"
    "box 0 2.6 0 2 1.2 2 checker .8 .8 .85\n";

// Highlight kinds.
enum Kind : apex::u32 {
    kPlain = 0,
    kComment = 1,
    kNumber = 2,
    kKeyword = 3,
    kType = 4,
    kString = 5,
    kPreproc = 6,
};

// One point of the undo history: the whole text plus the caret, so undo and
// redo are a plain copy. The snapshots live on the heap and each tab keeps its
// own list, capped in count: 48 states of a 40 KiB file at most.
struct UndoState {
    char *text = nullptr;
    apex::u32 length = 0;
    apex::u32 caret = 0;
};

constexpr apex::u32 kUndoDepth = 48;

struct Doc {
    char text[kDocBytes]{};
    char path[260]{};
    apex::u32 length = 0;
    apex::u32 caret = 0;
    apex::u32 scroll = 0;
    apex::u32 hScroll = 0;
    bool dirty = false;
    bool scene = false;
    UndoState history[kUndoDepth]{};
    apex::u32 historyCount = 0;
    apex::u32 historyIndex = 0;
    apex::u32 runKind = 0; // typing run that one undo step covers
};

Doc gDocs[kMaxDocs];
apex::u32 gDocCount = 0;
apex::u32 gActive = 0;
apex::u32 gSceneDoc = 0;

// Build worker: the flag is the only thing the UI thread polls. When it turns
// non-zero the thread is joined, and the join publishes the buffers below.
std::thread gBuildThread;
std::atomic<int> gBuildResult{0}; // 0 idle or running, 1 ok, 2 failed
char gBuildMessage[200]{};
char gErrorFile[260]{};
apex::u32 gErrorLine = 0;

apex::Vec3 toColor(apex::u32 rgb) noexcept
{
    return apex::Vec3(static_cast<apex::f32>((rgb >> 16) & 0xFFu) / 255.0f,
                      static_cast<apex::f32>((rgb >> 8) & 0xFFu) / 255.0f,
                      static_cast<apex::f32>(rgb & 0xFFu) / 255.0f);
}

const char *baseName(const char *path) noexcept
{
    const char *slash = std::strrchr(path, '/');
    if (slash == nullptr) {
        slash = std::strrchr(path, '\\');
    }
    return slash != nullptr ? slash + 1 : path;
}

bool endsWith(const char *text, const char *suffix) noexcept
{
    const size_t textLength = std::strlen(text);
    const size_t suffixLength = std::strlen(suffix);
    if (suffixLength > textLength) {
        return false;
    }
    return std::strcmp(text + textLength - suffixLength, suffix) == 0;
}

// ---------------------------------------------------------------- text model

apex::u32 lineCount(const Doc &doc) noexcept
{
    apex::u32 lines = 1;
    for (apex::u32 i = 0; i < doc.length; ++i) {
        if (doc.text[i] == '\n') {
            ++lines;
        }
    }
    return lines;
}

apex::u32 lineStart(const Doc &doc, apex::u32 line) noexcept
{
    if (line <= 1) {
        return 0;
    }
    apex::u32 current = 1;
    for (apex::u32 i = 0; i < doc.length; ++i) {
        if (doc.text[i] == '\n' && ++current == line) {
            return i + 1u;
        }
    }
    return doc.length;
}

apex::u32 lineEnd(const Doc &doc, apex::u32 start) noexcept
{
    apex::u32 end = start;
    while (end < doc.length && doc.text[end] != '\n') {
        ++end;
    }
    return end;
}

void caretLineColumn(const Doc &doc, apex::u32 &line, apex::u32 &column) noexcept
{
    line = 1;
    column = 1;
    for (apex::u32 i = 0; i < doc.caret && i < doc.length; ++i) {
        if (doc.text[i] == '\n') {
            ++line;
            column = 1;
        } else {
            ++column;
        }
    }
}

void gotoLineColumn(Doc &doc, apex::u32 line, apex::u32 column) noexcept
{
    const apex::u32 total = lineCount(doc);
    if (line > total) {
        line = total;
    }
    const apex::u32 start = lineStart(doc, line);
    const apex::u32 end = lineEnd(doc, start);
    const apex::u32 lineLength = end - start;
    if (column < 1) {
        column = 1;
    }
    if (column - 1u > lineLength) {
        column = lineLength + 1u;
    }
    doc.caret = start + column - 1u;
}

void insertChar(Doc &doc, char c) noexcept
{
    if (doc.length + 1u >= kDocBytes) {
        return;
    }
    if (doc.caret > doc.length) {
        doc.caret = doc.length;
    }
    for (apex::u32 i = doc.length; i > doc.caret; --i) {
        doc.text[i] = doc.text[i - 1u];
    }
    doc.text[doc.caret] = c;
    ++doc.caret;
    ++doc.length;
    doc.text[doc.length] = '\0';
    doc.dirty = true;
}

void eraseBack(Doc &doc) noexcept
{
    if (doc.caret == 0 || doc.length == 0) {
        return;
    }
    for (apex::u32 i = doc.caret - 1u; i < doc.length; ++i) {
        doc.text[i] = doc.text[i + 1u];
    }
    --doc.caret;
    --doc.length;
    doc.dirty = true;
}

void eraseForward(Doc &doc) noexcept
{
    if (doc.caret >= doc.length) {
        return;
    }
    for (apex::u32 i = doc.caret; i < doc.length; ++i) {
        doc.text[i] = doc.text[i + 1u];
    }
    --doc.length;
    doc.dirty = true;
}

// --------------------------------------------------------------- undo / redo

void freeHistory(Doc &doc) noexcept
{
    for (apex::u32 i = 0; i < doc.historyCount; ++i) {
        std::free(doc.history[i].text);
        doc.history[i].text = nullptr;
    }
    doc.historyCount = 0;
    doc.historyIndex = 0;
    doc.runKind = 0;
}

void applyState(Doc &doc, const UndoState &state) noexcept
{
    const apex::u32 length = std::min(state.length, kDocBytes - 1u);
    if (state.text != nullptr) {
        std::memcpy(doc.text, state.text, length);
    }
    doc.length = length;
    doc.text[doc.length] = '\0';
    doc.caret = std::min(state.caret, doc.length);
    doc.dirty = true;
}

// Stores the current text at the top of the history. Coalesced calls replace
// the top state, so a run of typed letters is one undo step.
bool pushState(Doc &doc, bool coalesce) noexcept
{
    // A new edit after an undo drops the redo tail.
    while (doc.historyCount > doc.historyIndex + 1u) {
        --doc.historyCount;
        std::free(doc.history[doc.historyCount].text);
        doc.history[doc.historyCount].text = nullptr;
    }

    const bool replaceTop = coalesce && doc.runKind != 0 &&
                            doc.historyCount == doc.historyIndex + 1u && doc.historyCount > 1u;
    if (replaceTop) {
        std::free(doc.history[doc.historyCount - 1u].text);
        doc.history[doc.historyCount - 1u].text = nullptr;
        --doc.historyCount;
    } else if (doc.historyCount >= kUndoDepth) {
        std::free(doc.history[0].text);
        for (apex::u32 i = 1; i < doc.historyCount; ++i) {
            doc.history[i - 1u] = doc.history[i];
        }
        --doc.historyCount;
        if (doc.historyIndex > 0) {
            --doc.historyIndex;
        }
    }

    char *copy = static_cast<char *>(std::malloc(doc.length + 1u));
    if (copy == nullptr) {
        return false;
    }
    std::memcpy(copy, doc.text, doc.length);
    copy[doc.length] = '\0';

    UndoState &state = doc.history[doc.historyCount];
    state.text = copy;
    state.length = doc.length;
    state.caret = doc.caret;
    ++doc.historyCount;
    doc.historyIndex = doc.historyCount - 1u;
    return true;
}

// Starts a fresh history: called when a file is opened.
void resetHistory(Doc &doc) noexcept
{
    freeHistory(doc);
    (void)pushState(doc, false);
}

void commitEdit(Doc &doc, apex::u32 kind) noexcept
{
    const bool coalesce = kind != 0 && kind == doc.runKind;
    (void)pushState(doc, coalesce);
    doc.runKind = kind;
    doc.dirty = true;
}

bool undoEdit(Doc &doc) noexcept
{
    if (doc.historyCount == 0 || doc.historyIndex == 0) {
        return false;
    }
    --doc.historyIndex;
    applyState(doc, doc.history[doc.historyIndex]);
    doc.runKind = 0;
    return true;
}

bool redoEdit(Doc &doc) noexcept
{
    if (doc.historyCount == 0 || doc.historyIndex + 1u >= doc.historyCount) {
        return false;
    }
    ++doc.historyIndex;
    applyState(doc, doc.history[doc.historyIndex]);
    doc.runKind = 0;
    return true;
}

// ------------------------------------------------- brackets, indentation

bool pairClose(char c, char &close) noexcept
{
    switch (c) {
    case '(':
        close = ')';
        return true;
    case '[':
        close = ']';
        return true;
    case '{':
        close = '}';
        return true;
    case '"':
        close = '"';
        return true;
    case '\'':
        close = '\'';
        return true;
    default:
        return false;
    }
}

// Typed text with the VS Code behaviour for the pairs: an opening bracket adds
// its closing partner and the caret lands between them, and typing the closing
// one right before it only moves the caret forward.
void typeChar(Doc &doc, char c) noexcept
{
    if (doc.caret < doc.length && doc.text[doc.caret] == c &&
        (c == ')' || c == ']' || c == '}' || c == '"' || c == '\'')) {
        ++doc.caret;
        return;
    }
    char close = 0;
    if (pairClose(c, close)) {
        insertChar(doc, c);
        insertChar(doc, close);
        --doc.caret;
        commitEdit(doc, 0);
        return;
    }
    insertChar(doc, c);
    commitEdit(doc, 1);
}

// Backspace removes both halves when the caret sits between an empty pair.
void erasePairBack(Doc &doc) noexcept
{
    char close = 0;
    if (doc.caret > 0 && doc.caret < doc.length && pairClose(doc.text[doc.caret - 1u], close) &&
        doc.text[doc.caret] == close) {
        eraseForward(doc);
        eraseBack(doc);
        commitEdit(doc, 2);
        return;
    }
    eraseBack(doc);
    commitEdit(doc, 2);
}

void outdentAtCaret(Doc &doc) noexcept
{
    apex::u32 removed = 0;
    while (removed < 2u && doc.caret > 0 && doc.text[doc.caret - 1u] == ' ') {
        eraseBack(doc);
        ++removed;
    }
    if (removed > 0) {
        commitEdit(doc, 0);
    }
}

void insertNewlineIndented(Doc &doc) noexcept
{
    apex::u32 start = doc.caret;
    while (start > 0 && doc.text[start - 1u] != '\n') {
        --start;
    }
    apex::u32 indent = 0;
    while (start + indent < doc.length && doc.text[start + indent] == ' ') {
        ++indent;
    }
    apex::u32 before = doc.caret;
    while (before > start && doc.text[before - 1u] == ' ') {
        --before;
    }
    const bool opensBlock = before > start && doc.text[before - 1u] == '{';

    insertChar(doc, '\n');
    for (apex::u32 i = 0; i < indent; ++i) {
        insertChar(doc, ' ');
    }
    if (opensBlock) {
        insertChar(doc, ' ');
        insertChar(doc, ' ');
    }
    commitEdit(doc, 0);
}

// ------------------------------------------------------- caret movement

bool isWordChar(char c) noexcept
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_';
}

void moveCaretWord(Doc &doc, apex::i32 direction) noexcept
{
    apex::u32 at = doc.caret > doc.length ? doc.length : doc.caret;
    if (direction < 0) {
        while (at > 0 && !isWordChar(doc.text[at - 1u])) {
            --at;
        }
        while (at > 0 && isWordChar(doc.text[at - 1u])) {
            --at;
        }
    } else {
        while (at < doc.length && isWordChar(doc.text[at])) {
            ++at;
        }
        while (at < doc.length && !isWordChar(doc.text[at])) {
            ++at;
        }
    }
    doc.caret = at;
}

// Smart Home: first to the first character of the line, then to column 1.
void moveCaretHome(Doc &doc) noexcept
{
    apex::u32 start = doc.caret;
    while (start > 0 && doc.text[start - 1u] != '\n') {
        --start;
    }
    apex::u32 first = start;
    while (first < doc.length && doc.text[first] == ' ') {
        ++first;
    }
    doc.caret = doc.caret == first ? start : first;
}

void moveCaretEnd(Doc &doc) noexcept
{
    apex::u32 end = doc.caret;
    while (end < doc.length && doc.text[end] != '\n') {
        ++end;
    }
    doc.caret = end;
}

bool saveDoc(Doc &doc) noexcept
{
    if (doc.path[0] == '\0') {
        return false;
    }
    std::FILE *file = std::fopen(doc.path, "wb");
    if (file == nullptr) {
        return false;
    }
    const size_t written = std::fwrite(doc.text, 1, doc.length, file);
    std::fclose(file);
    if (written != doc.length) {
        return false;
    }
    doc.dirty = false;
    return true;
}

int openDoc(const char *path) noexcept
{
    if (path == nullptr || path[0] == '\0') {
        return -1;
    }
    for (apex::u32 i = 0; i < gDocCount; ++i) {
        if (std::strcmp(gDocs[i].path, path) == 0) {
            gActive = i;
            return static_cast<int>(i);
        }
    }
    if (gDocCount >= kMaxDocs) {
        return -1;
    }

    std::FILE *file = std::fopen(path, "rb");
    if (file == nullptr) {
        return -2;
    }
    Doc &doc = gDocs[gDocCount];
    doc.length = static_cast<apex::u32>(std::fread(doc.text, 1, kDocBytes - 1u, file));
    std::fclose(file);
    doc.text[doc.length] = '\0';

    std::snprintf(doc.path, sizeof(doc.path), "%.259s", path);
    doc.scene = endsWith(path, ".apex");
    doc.caret = 0;
    doc.scroll = 0;
    doc.hScroll = 0;
    doc.dirty = false;
    resetHistory(doc);
    gActive = gDocCount;
    ++gDocCount;
    return static_cast<int>(gActive);
}

int addSceneDoc(const char *path) noexcept
{
    if (gDocCount >= kMaxDocs) {
        return -1;
    }
    Doc &doc = gDocs[gDocCount];
    std::snprintf(doc.path, sizeof(doc.path), "%.259s",
                  path != nullptr ? path : "scene.apex");
    const size_t length = std::min<size_t>(std::strlen(kDefaultScene), kDocBytes - 1u);
    std::memcpy(doc.text, kDefaultScene, length);
    doc.length = static_cast<apex::u32>(length);
    doc.text[doc.length] = '\0';
    doc.scene = true;
    doc.caret = 0;
    doc.scroll = 0;
    doc.hScroll = 0;
    resetHistory(doc);
    gActive = gDocCount;
    ++gDocCount;
    return static_cast<int>(gActive);
}

// ------------------------------------------------------------- highlighting

const char *const kKeywords[] = {
    "if",     "else",     "for",      "while",   "do",      "return",    "break",
    "continue", "switch", "case",     "default", "const",   "constexpr", "static",
    "inline", "noexcept", "struct",   "class",   "enum",    "namespace", "using",
    "template", "typename", "auto",   "true",    "false",   "nullptr",   "new",
    "delete", "public",   "private",  "protected", "virtual", "override",
    "void",   "sizeof",   "operator", "this",
};
constexpr apex::u32 kKeywordCount = sizeof(kKeywords) / sizeof(kKeywords[0]);

const char *const kTypes[] = {
    "bool",  "char",   "int",     "float",   "double", "unsigned", "signed", "long",
    "short", "size_t", "u8",      "u16",     "u32",    "u64",      "i32",    "f32",
    "usize", "Vec2",   "Vec3",    "Vec4",    "Mat4",   "Engine",   "World",  "Camera",
    "Mesh",  "Texture", "Config", "Game",    "SceneStats",
};
constexpr apex::u32 kTypeCount = sizeof(kTypes) / sizeof(kTypes[0]);

bool inList(const char *start, apex::u32 length, const char *const *list,
            apex::u32 count) noexcept
{
    for (apex::u32 i = 0; i < count; ++i) {
        const char *item = list[i];
        if (std::strlen(item) == length && std::strncmp(item, start, length) == 0) {
            return true;
        }
    }
    return false;
}

bool isAlpha(char c) noexcept
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool isDigit(char c) noexcept
{
    return c >= '0' && c <= '9';
}

// Kind of the token that starts at `at`, and its length. Handles the parts of
// C++ that change colour: line comments, block comments, strings, characters,
// preprocessor lines, identifiers and numbers.
apex::u32 tokenAt(const char *text, apex::u32 at, apex::u32 end, bool &inComment,
                  apex::u32 &length) noexcept
{
    const char ch = text[at];
    // Block comment: carry the state across lines, close on "*/" when it is
    // there, or colour the rest of the line.
    if (inComment || (ch == '/' && at + 1u < end && text[at + 1u] == '*')) {
        apex::u32 i = at;
        if (!inComment) {
            i = at + 2u;
        }
        while (i + 1u < end) {
            if (text[i] == '*' && text[i + 1u] == '/') {
                length = i + 2u - at;
                inComment = false;
                return kComment;
            }
            ++i;
        }
        length = end - at;
        inComment = true;
        return kComment;
    }
    if (ch == '/' && at + 1u < end && text[at + 1u] == '/') {
        length = end - at;
        return kComment;
    }
    if (ch == '"' || ch == '\'') {
        apex::u32 i = at + 1u;
        while (i < end) {
            if (text[i] == '\\' && i + 1u < end) {
                i += 2u;
                continue;
            }
            if (text[i] == ch) {
                ++i;
                break;
            }
            ++i;
        }
        length = i - at;
        return kString;
    }
    if (ch == '#' && at == 0) {
        length = end - at;
        return kPreproc;
    }
    if (isAlpha(ch)) {
        apex::u32 i = at;
        while (i < end && (isAlpha(text[i]) || isDigit(text[i]))) {
            ++i;
        }
        length = i - at;
        if (inList(text + at, length, kKeywords, kKeywordCount)) {
            return kKeyword;
        }
        if (inList(text + at, length, kTypes, kTypeCount)) {
            return kType;
        }
        return kPlain;
    }
    if (isDigit(ch)) {
        apex::u32 i = at;
        while (i < end && (isDigit(text[i]) || text[i] == '.' || text[i] == 'x' ||
                           (text[i] >= 'a' && text[i] <= 'f'))) {
            ++i;
        }
        length = i - at;
        return kNumber;
    }
    length = 1;
    return kPlain;
}

apex::u32 kindColor(apex::u32 kind) noexcept
{
    switch (kind) {
    case kComment:
        return kCommentColor;
    case kNumber:
        return kNumberColor;
    case kKeyword:
        return kKeywordColor;
    case kType:
        return kTypeColor;
    case kString:
        return kStringColor;
    case kPreproc:
        return kPreprocColor;
    default:
        return kTextColor;
    }
}

// ------------------------------------------------------------------- build

// Reads build.log and keeps the first error, so F4 can jump to it.
void readBuildLog(int exitCode) noexcept
{
    gErrorFile[0] = '\0';
    gErrorLine = 0;
    std::FILE *log = std::fopen("build.log", "rb");
    if (log == nullptr) {
        std::snprintf(gBuildMessage, sizeof(gBuildMessage), "build %d (pas de build.log)",
                      exitCode);
        return;
    }
    static char text[16384];
    const size_t read = std::fread(text, 1, sizeof(text) - 1u, log);
    std::fclose(log);
    text[read] = '\0';

    apex::u32 errors = 0;
    char *line = text;
    while (line != nullptr && *line != '\0') {
        char *next = std::strchr(line, '\n');
        if (next != nullptr) {
            *next = '\0';
        }
        const char *mark = std::strstr(line, ": error:");
        if (mark != nullptr && errors == 0) {
            // path:line:column: error: message
            const char *second = nullptr;
            const char *first = nullptr;
            for (const char *p = mark; p > line; --p) {
                if (*p == ':') {
                    if (second == nullptr) {
                        second = p;
                    } else {
                        first = p;
                        break;
                    }
                }
            }
            if (first != nullptr && second != nullptr) {
                const size_t fileLength =
                    static_cast<size_t>(first - line) < sizeof(gErrorFile) - 1u
                        ? static_cast<size_t>(first - line)
                        : sizeof(gErrorFile) - 1u;
                std::memcpy(gErrorFile, line, fileLength);
                gErrorFile[fileLength] = '\0';
                gErrorLine = static_cast<apex::u32>(std::atoi(first + 1));
                std::snprintf(gBuildMessage, sizeof(gBuildMessage), "%s:%u  %s",
                              baseName(gErrorFile), static_cast<unsigned>(gErrorLine),
                              second + 9);
            }
        }
        if (mark != nullptr) {
            ++errors;
        }
        line = next != nullptr ? next + 1 : nullptr;
    }

    if (exitCode == 0) {
        std::snprintf(gBuildMessage, sizeof(gBuildMessage), "build ok");
        gBuildResult.store(1, std::memory_order_release);
    } else {
        if (errors == 0) {
            std::snprintf(gBuildMessage, sizeof(gBuildMessage), "build echoue (%d)", exitCode);
        }
        gBuildResult.store(2, std::memory_order_release);
    }
}

#ifdef _WIN32
// The editor is a window program: on Windows a plain std::system() would open a
// console for every build. CreateProcess with CREATE_NO_WINDOW keeps cmd off
// the screen, and the child writes straight into build.log.
int runBuildCommand() noexcept
{
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.bInheritHandle = TRUE;
    const HANDLE log = CreateFileA("build.log", GENERIC_WRITE, FILE_SHARE_READ, &attributes,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) {
        return std::system("cmake --build build > build.log 2>&1");
    }

    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = log;
    startup.hStdError = log;
    startup.hStdInput = nullptr;

    PROCESS_INFORMATION process{};
    char command[] = "cmd.exe /c cmake --build build";
    if (CreateProcessA(nullptr, command, nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                       nullptr, &startup, &process) == 0) {
        CloseHandle(log);
        return std::system("cmake --build build > build.log 2>&1");
    }

    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CloseHandle(log);
    return static_cast<int>(exitCode);
}
#else
int runBuildCommand() noexcept
{
    return std::system("cmake --build build > build.log 2>&1");
}
#endif

void startBuild() noexcept
{
    if (gBuildThread.joinable()) {
        if (gBuildResult.load(std::memory_order_acquire) == 0) {
            return; // already running
        }
        gBuildThread.join();
    }
    gBuildResult.store(0, std::memory_order_release);
    gBuildMessage[0] = '\0';
    gBuildThread = std::thread([] { readBuildLog(runBuildCommand()); });
}

#ifdef _WIN32
int askFile(char *out, apex::u32 capacity) noexcept
{
    OPENFILENAMEA dialog{};
    out[0] = '\0';
    dialog.lStructSize = sizeof(dialog);
    dialog.lpstrFilter =
        "Scene et code\0*.apex;*.cpp;*.h;*.hpp\0Tous les fichiers\0*.*\0\0";
    dialog.lpstrFile = out;
    dialog.nMaxFile = capacity;
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameA(&dialog) ? 1 : 0;
}
#else
int askFile(char *, apex::u32) noexcept
{
    return 0;
}
#endif

// -------------------------------------------------------------------- editor

class Editor final : public apex::Game {
public:
    void onStart(apex::Engine &engine) noexcept override;
    void onFixedUpdate(apex::Engine &engine, apex::f32 fixedDelta) noexcept override;
    void onOverlay(apex::Engine &engine) noexcept override;
    void onShutdown(apex::Engine &engine) noexcept override;

    // Files to open at start-up (command line, APEX_SCENE, APEX_CODE).
    void openAtStart(const char *path) noexcept;

private:
    void handleInput(apex::Engine &engine) noexcept;
    void loadScene(apex::Engine &engine) noexcept;
    void jumpToError() noexcept;

    void moveCaretLines(Doc &doc, apex::i32 delta) noexcept;
    void placeCaretAt(Doc &doc, apex::i32 x, apex::i32 y) noexcept;

    void drawPanels(apex::Engine &engine) noexcept;
    void drawTabs(apex::Engine &engine) noexcept;
    void drawCode(apex::Engine &engine) noexcept;
    void drawCharRun(apex::Engine &engine, const char *text, apex::u32 length, apex::i32 x,
                     apex::i32 y, apex::u32 color) noexcept;

    apex::i32 advance_ = 8;
    apex::i32 visibleColumns_ = 40;
    apex::u32 entityCount_ = 0;
    apex::u32 malformed_ = 0;
    char status_[160]{};
};

void Editor::openAtStart(const char *path) noexcept
{
    const int opened = openDoc(path);
    if (opened == -2) {
        std::snprintf(status_, sizeof(status_), "fichier introuvable : %.110s", path);
    }
}

void Editor::onStart(apex::Engine &engine) noexcept
{
    engine.setClearColor(apex::Vec3(0.11f, 0.12f, 0.16f));
    // Only the middle rectangle is 3D: the panels cover the rest, so those
    // pixels are not shaded at all.
    engine.setViewport(kLeftWidth, kTopBarHeight, kCodeX - kLeftWidth,
                       static_cast<apex::i32>(engine.config().renderHeight) - kStatusHeight -
                           kTopBarHeight);
    engine.camera().setPerspective(45.0f);
    engine.camera().lookFrom(apex::Vec3(0.0f, 11.0f, 24.0f), apex::Vec3(0.0f, 2.0f, -6.0f));

    const apex::i32 tenChars = engine.textWidth("MMMMMMMMMM", kTextSize);
    advance_ = tenChars > 10 ? tenChars / 10 : 8;
    visibleColumns_ = (kCodeWidth - kGutterWidth - 16) / (advance_ > 0 ? advance_ : 8);

    // Keep the tab the user asked for: opened code files stay active.
    const apex::u32 wasActive = gActive;

    // The first .apex tab is the live scene. No scene file at all (only C++
    // code was given): add the built-in sample so the viewport shows something.
    gSceneDoc = 0xffffffffu;
    for (apex::u32 i = 0; i < gDocCount; ++i) {
        if (gDocs[i].scene) {
            gSceneDoc = i;
            break;
        }
    }
    if (gSceneDoc == 0xffffffffu) {
        const int added = addSceneDoc("scene.apex");
        gSceneDoc = added >= 0 ? static_cast<apex::u32>(added) : 0;
    }
    gActive = wasActive < gDocCount ? wasActive : gSceneDoc;

    loadScene(engine);
}

void Editor::loadScene(apex::Engine &engine) noexcept
{
    if (gDocCount == 0) {
        return;
    }
    const Doc &doc = gDocs[gSceneDoc];
    const apex::editor::SceneStats stats =
        apex::editor::parseScene(doc.text, doc.length, engine.world());
    entityCount_ = stats.entities;
    malformed_ = stats.malformed;

    // The world interpolates between two steps: copy the new state so nothing
    // starts at the origin for one frame.
    engine.world().beginStep();

    std::snprintf(status_, sizeof(status_), "%u entites  |  %.100s",
                  static_cast<unsigned>(entityCount_), baseName(doc.path));
    engine.setStatus(status_);
    gDocs[gSceneDoc].dirty = false;
}

void Editor::moveCaretLines(Doc &doc, apex::i32 delta) noexcept
{
    apex::u32 line = 0;
    apex::u32 column = 0;
    caretLineColumn(doc, line, column);
    const apex::u32 target = delta < 0 ? (line > 1 ? line - 1u : 1u) : line + 1u;
    gotoLineColumn(doc, target, column);
}

void Editor::placeCaretAt(Doc &doc, apex::i32 x, apex::i32 y) noexcept
{
    if (x < kCodeTextX || x >= kCodeX + kCodeWidth || y < kCodeTop) {
        return;
    }
    const apex::i32 row = (y - kCodeTop) / kLineHeight;
    const apex::i32 column =
        (x - kCodeTextX) / (advance_ > 0 ? advance_ : 8) + static_cast<apex::i32>(doc.hScroll);
    const apex::u32 line = doc.scroll + (row > 0 ? static_cast<apex::u32>(row) : 0u) + 1u;
    gotoLineColumn(doc, line, column > 0 ? static_cast<apex::u32>(column) + 1u : 1u);
}

void Editor::jumpToError() noexcept
{
    if (gErrorFile[0] == '\0' || gErrorLine == 0) {
        return;
    }
    int slot = -1;
    for (apex::u32 i = 0; i < gDocCount; ++i) {
        if (std::strcmp(gDocs[i].path, gErrorFile) == 0) {
            slot = static_cast<int>(i);
            break;
        }
    }
    if (slot < 0) {
        slot = openDoc(gErrorFile);
    }
    if (slot < 0) {
        std::snprintf(status_, sizeof(status_), "erreur dans %.100s (fichier ferme)",
                      baseName(gErrorFile));
        return;
    }
    gActive = static_cast<apex::u32>(slot);
    gotoLineColumn(gDocs[slot], gErrorLine, 1);
    // Scroll so the error is in the middle of the panel.
    gDocs[slot].scroll = gErrorLine > 6 ? gErrorLine - 6 : 0;
}

void Editor::handleInput(apex::Engine &engine) noexcept
{
    static bool keys[256]{};
    auto pressed = [&](apex::Key key) -> bool {
        const int index = static_cast<int>(key) & 0xFF;
        const bool down = engine.isKeyDown(key);
        const bool edge = down && !keys[index];
        keys[index] = down;
        return edge;
    };

    if (gDocCount == 0) {
        return;
    }
    Doc &doc = gDocs[gActive];
    const bool control = engine.isKeyDown(apex::Key::Control);

    const bool shift = engine.isKeyDown(apex::Key::Shift);

    // Typed text. Tab is a key, not a character: the window sends both, and
    // acting on the character as well would insert four spaces.
    char c = engine.nextChar();
    while (c != 0) {
        if (!control) {
            if (c == '\r') {
                insertNewlineIndented(doc);
            } else if (c == '\b') {
                erasePairBack(doc);
            } else if (c >= 32 && c <= 126) {
                typeChar(doc, c);
            }
        }
        c = engine.nextChar();
    }

    // Edges, not states: one move per press, not one per fixed step.
    if (pressed(apex::Key::Left)) {
        if (control) {
            moveCaretWord(doc, -1);
        } else if (doc.caret > 0) {
            --doc.caret;
        }
    }
    if (pressed(apex::Key::Right)) {
        if (control) {
            moveCaretWord(doc, 1);
        } else if (doc.caret < doc.length) {
            ++doc.caret;
        }
    }
    if (pressed(apex::Key::Up)) {
        moveCaretLines(doc, -1);
    }
    if (pressed(apex::Key::Down)) {
        moveCaretLines(doc, 1);
    }
    if (pressed(apex::Key::Home)) {
        if (control) {
            doc.caret = 0;
        } else {
            moveCaretHome(doc);
        }
    }
    if (pressed(apex::Key::End)) {
        if (control) {
            doc.caret = doc.length;
        } else {
            moveCaretEnd(doc);
        }
    }
    const apex::i32 pageLines =
        (static_cast<apex::i32>(engine.config().renderHeight) - kStatusHeight - kCodeTop) /
        kLineHeight;
    if (pressed(apex::Key::PageUp)) {
        moveCaretLines(doc, -pageLines);
    }
    if (pressed(apex::Key::PageDown)) {
        moveCaretLines(doc, pageLines);
    }
    if (pressed(apex::Key::Delete)) {
        eraseForward(doc);
        commitEdit(doc, 2);
    }
    if (pressed(apex::Key::Tab)) {
        if (shift) {
            outdentAtCaret(doc);
        } else {
            insertChar(doc, ' ');
            insertChar(doc, ' ');
            commitEdit(doc, 3);
        }
    }

    // Undo and redo, per tab. The message stays in the status bar, so a press
    // that does nothing says so instead of looking broken.
    if (control && pressed(apex::Key::Z)) {
        std::snprintf(status_, sizeof(status_), "%s",
                      undoEdit(doc) ? "annule" : "rien a annuler");
    }
    if (control && pressed(apex::Key::Y)) {
        std::snprintf(status_, sizeof(status_), "%s",
                      redoEdit(doc) ? "retabli" : "rien a retablir");
    }

    if (pressed(apex::Key::F5)) {
        if (doc.scene) {
            gSceneDoc = gActive;
            loadScene(engine);
        } else {
            startBuild();
        }
    }
    if (pressed(apex::Key::F4)) {
        jumpToError();
    }

    if (control && pressed(apex::Key::S)) {
        if (saveDoc(doc)) {
            std::snprintf(status_, sizeof(status_), "sauve : %.110s", doc.path);
        } else {
            std::snprintf(status_, sizeof(status_), "ecriture impossible : %.110s", doc.path);
        }
    }
    if (control && pressed(apex::Key::O)) {
        static char chosen[260];
        if (askFile(chosen, sizeof(chosen)) == 1) {
            const int slot = openDoc(chosen);
            if (slot < 0) {
                std::snprintf(status_, sizeof(status_), "ouverture impossible : %.110s", chosen);
            } else if (gDocs[slot].scene) {
                gSceneDoc = static_cast<apex::u32>(slot);
                loadScene(engine);
            }
        }
    }

    // Tabs last: everything above writes into the tab it started in.
    if (pressed(apex::Key::F6) && gDocCount > 1) {
        gActive = (gActive + 1u) % gDocCount;
    }
    if (pressed(apex::Key::F7) && gDocCount > 1) {
        gActive = (gActive + gDocCount - 1u) % gDocCount;
    }

    // Build result, collected once the worker thread has finished.
    if (gBuildThread.joinable() &&
        gBuildResult.load(std::memory_order_acquire) != 0) {
        gBuildThread.join();
    }

    // Click: a tab switches file, the text area moves the caret.
    if (engine.mouseClicked(apex::MouseButton::Left)) {
        const apex::Vec2 click = engine.mouseClickPosition();
        const apex::i32 x = static_cast<apex::i32>(click.x);
        const apex::i32 y = static_cast<apex::i32>(click.y);
        if (y >= kTopBarHeight + kTabHeaderY && y < kTopBarHeight + 28 &&
            x >= kCodeX && x < kCodeX + kCodeWidth) {
            const apex::u32 shown = std::min<apex::u32>(gDocCount, 4u);
            const apex::u32 width = static_cast<apex::u32>(kCodeWidth) / shown;
            const apex::u32 index = static_cast<apex::u32>((x - kCodeX) / static_cast<apex::i32>(width));
            if (index < shown) {
                gActive = index;
            }
        } else {
            placeCaretAt(gDocs[gActive], x, y);
        }
    }
}

void Editor::drawCharRun(apex::Engine &engine, const char *text, apex::u32 length, apex::i32 x,
                         apex::i32 y, apex::u32 color) noexcept
{
    if (length == 0 || length >= 240) {
        return;
    }
    char run[240];
    for (apex::u32 i = 0; i < length; ++i) {
        run[i] = text[i];
    }
    run[length] = '\0';
    engine.drawText(x, y, toColor(color), run, kTextSize, false);
}

void Editor::drawTabs(apex::Engine &engine) noexcept
{
    const apex::i32 panelTop = kTopBarHeight;
    const apex::u32 shown = std::min<apex::u32>(gDocCount, 4u);
    const apex::i32 width = kCodeWidth / static_cast<apex::i32>(shown > 0 ? shown : 1u);

    for (apex::u32 i = 0; i < shown; ++i) {
        const apex::i32 tabX = kCodeX + static_cast<apex::i32>(i) * width;
        const bool active = i == gActive;
        engine.fillRect(tabX + 2, panelTop + kTabHeaderY, width - 4, 24,
                        toColor(active ? 0x2f2f3d : 0x24242f));
        if (active) {
            engine.fillRect(tabX + 2, panelTop + kTabHeaderY + 22, width - 4, 2,
                            toColor(kAccent));
        }
        char name[24];
        std::snprintf(name, sizeof(name), "%.20s%s", baseName(gDocs[i].path),
                      gDocs[i].dirty ? "*" : "");
        // Keep the tab label inside its width.
        apex::u32 keep = 0;
        while (name[keep] != '\0' && keep < 12u) {
            ++keep;
        }
        name[keep] = '\0';
        engine.drawText(tabX + 8, panelTop + kTabHeaderY + 4,
                        toColor(active ? kTextColor : kDimColor), name, 12, active);
    }
}

void Editor::drawCode(apex::Engine &engine) noexcept
{
    const apex::i32 height = static_cast<apex::i32>(engine.config().renderHeight);
    const apex::i32 panelTop = kTopBarHeight;
    const apex::i32 panelBottom = height - kStatusHeight;

    engine.fillRect(kCodeX, panelTop, kCodeWidth, panelBottom - panelTop, toColor(kCodeColor));

    drawTabs(engine);

    // Gutter.
    engine.fillRect(kCodeX, panelTop + 34, kGutterWidth, panelBottom - panelTop - 34,
                    toColor(kGutterColor));

    if (gDocCount == 0) {
        return;
    }
    Doc &doc = gDocs[gActive];

    apex::u32 caretLine = 0;
    apex::u32 caretColumn = 0;
    caretLineColumn(doc, caretLine, caretColumn);

    const apex::i32 visibleLines = (panelBottom - kCodeTop) / kLineHeight;

    // Keep the caret visible, vertically and horizontally.
    if (caretLine <= doc.scroll + 1u) {
        doc.scroll = caretLine > 1u ? caretLine - 1u : 0u;
    } else if (static_cast<apex::i32>(caretLine) >
               static_cast<apex::i32>(doc.scroll) + visibleLines) {
        doc.scroll = caretLine - static_cast<apex::u32>(visibleLines);
    }
    if (caretColumn <= doc.hScroll + 1u) {
        doc.hScroll = caretColumn > 1u ? caretColumn - 1u : 0u;
    } else if (static_cast<apex::i32>(caretColumn) >
               static_cast<apex::i32>(doc.hScroll) + visibleColumns_ - 2) {
        doc.hScroll = caretColumn - static_cast<apex::u32>(visibleColumns_) + 2u;
    }

    // Line start offsets, so hit testing and drawing agree.
    apex::u32 starts[kMaxCodeLines]{};
    apex::u32 totalLines = 1;
    starts[0] = 0;
    for (apex::u32 i = 0; i < doc.length && totalLines < kMaxCodeLines; ++i) {
        if (doc.text[i] == '\n') {
            starts[totalLines++] = i + 1u;
        }
    }
    if (doc.scroll > totalLines - 1u) {
        doc.scroll = totalLines - 1u;
    }

    const apex::u32 firstLine = doc.scroll;
    const apex::u32 lastLine = static_cast<apex::u32>(
        std::min<int>(static_cast<int>(totalLines),
                      static_cast<int>(doc.scroll) + visibleLines + 1));

    // Error line marker, when the build failed in this file.
    apex::u32 errorLine = 0;
    if (gErrorFile[0] != '\0' && std::strcmp(gErrorFile, doc.path) == 0) {
        errorLine = gErrorLine;
    }

    char lineNumber[16];
    for (apex::u32 lineIndex = firstLine; lineIndex < lastLine; ++lineIndex) {
        const apex::u32 start = starts[lineIndex];
        const apex::u32 end = lineIndex + 1u < totalLines ? starts[lineIndex + 1u] - 1u : doc.length;
        const apex::i32 lineY = kCodeTop + (static_cast<apex::i32>(lineIndex) -
                                            static_cast<apex::i32>(firstLine)) *
                                               kLineHeight;

        if (lineIndex + 1u == caretLine) {
            engine.fillRect(kCodeX, lineY - 3, kCodeWidth, kLineHeight, toColor(kLineColor));
        }
        if (lineIndex + 1u == errorLine) {
            engine.fillRect(kCodeX, lineY - 3, kCodeWidth, kLineHeight, toColor(kErrorColor));
        }

        std::snprintf(lineNumber, sizeof(lineNumber), "%u",
                      static_cast<unsigned>(lineIndex + 1u));
        engine.drawText(kCodeX + 12, lineY, toColor(kDimColor), lineNumber, 12, false);

        // Horizontal scroll: start at the first visible character.
        apex::u32 at = start + std::min(doc.hScroll, end - start);
        apex::i32 codeX = kCodeTextX;
        const apex::i32 limitX = kCodeX + kCodeWidth - 6;
        bool inComment = false;

        while (at < end && codeX < limitX) {
            apex::u32 length = 1;
            const apex::u32 kind = tokenAt(doc.text, at, end, inComment, length);
            if (length == 0) {
                length = 1;
            }
            const apex::u32 room = static_cast<apex::u32>(limitX - codeX) /
                                   static_cast<apex::u32>(advance_ > 0 ? advance_ : 8);
            const apex::u32 draw = std::min(length, room > 0 ? room : 1u);
            drawCharRun(engine, doc.text + at, draw, codeX, lineY, kindColor(kind));
            codeX += advance_ * static_cast<apex::i32>(draw);
            at += length;
        }

        // Caret: one character advance per column, monospace font.
        if (lineIndex + 1u == caretLine) {
            const apex::u32 column = caretColumn > 0 ? caretColumn - 1u : 0u;
            if (column >= doc.hScroll) {
                const apex::i32 caretX =
                    kCodeTextX + advance_ * static_cast<apex::i32>(column - doc.hScroll);
                engine.fillRect(caretX, lineY - 2, 2, kLineHeight - 2, toColor(kCareColor));
            }
        }
    }
}

void Editor::drawPanels(apex::Engine &engine) noexcept
{
    const apex::i32 width = static_cast<apex::i32>(engine.config().renderWidth);
    const apex::i32 height = static_cast<apex::i32>(engine.config().renderHeight);

    // Top bar.
    engine.fillRect(0, 0, width, kTopBarHeight, toColor(kBarColor));
    engine.fillRect(0, kTopBarHeight - 2, width, 2, toColor(0x2f2f3d));
    engine.fillRect(14, 9, 12, 12, toColor(kAccent));
    engine.drawText(34, 7, toColor(kTextColor), "Renderbud Editor", 15, true);
    engine.drawText(190, 9, toColor(kDimColor), "|  scene + code C++  |  rendu CPU", 13,
                    false);

    const apex::u32 fps = engine.fps();
    char badge[32];
    std::snprintf(badge, sizeof(badge), "%u FPS", static_cast<unsigned>(fps));
    engine.fillRect(width - 96, 7, 82, 18, toColor(0x2b2b38));
    engine.drawText(width - 88, 9, toColor(kOkColor), badge, 12, false);

    // Left panel: live entity list.
    const apex::i32 panelBottom = height - kStatusHeight;
    engine.fillRect(0, kTopBarHeight, kLeftWidth, panelBottom - kTopBarHeight,
                    toColor(kPanelColor));
    engine.drawText(14, kTopBarHeight + 10, toColor(kDimColor), "SCENE", 12, true);

    apex::World &world = engine.world();
    const apex::u32 count = world.count();
    apex::i32 y = kTopBarHeight + 34;
    char line[64];
    for (apex::u32 i = 0; i < count && y < panelBottom - 20; ++i) {
        const apex::Vec3 position = world.positionAt(i);
        std::snprintf(line, sizeof(line), "%s  %.1f %.1f %.1f",
                      apex::editor::meshName(world.meshAt(i)),
                      static_cast<double>(position.x), static_cast<double>(position.y),
                      static_cast<double>(position.z));
        if (y < kTopBarHeight + 34 + 20) {
            engine.fillRect(6, y - 3, kLeftWidth - 12, 18, toColor(0x2c2c3a));
        }
        engine.drawText(14, y, toColor(i < 20 ? kTextColor : kDimColor), line, 12, false);
        y += 17;
    }

    if (count > 20) {
        std::snprintf(line, sizeof(line), "+%u autres", static_cast<unsigned>(count - 20u));
        engine.drawText(14, y, toColor(kDimColor), line, 12, false);
    }

    // Right: the code panel.
    drawCode(engine);

    // Bottom status bar.
    engine.fillRect(0, panelBottom, width, kStatusHeight, toColor(kBarColor));
    engine.fillRect(0, panelBottom, width, 2, toColor(0x2f2f3d));

    apex::u32 caretLine = 0;
    apex::u32 caretColumn = 0;
    if (gDocCount > 0) {
        caretLineColumn(gDocs[gActive], caretLine, caretColumn);
    }

    // Three zones, left to right: caret and file, then the message, then the
    // key hints. Each zone has its own x so the texts never overlap.
    char leftLine[120];
    std::snprintf(leftLine, sizeof(leftLine), "Ligne %u, Col %u  |  %.40s%s  |  %u ent.",
                  static_cast<unsigned>(caretLine), static_cast<unsigned>(caretColumn),
                  gDocCount > 0 ? baseName(gDocs[gActive].path) : "aucun fichier",
                  gDocCount > 0 && gDocs[gActive].dirty ? " *" : "",
                  static_cast<unsigned>(count));
    engine.drawText(14, panelBottom + 8, toColor(kTextColor), leftLine, 12, false);

    const char *message = "F5 : scene / build";
    if (malformed_ > 0) {
        message = "scene : lignes invalides";
    } else if (gBuildMessage[0] != '\0') {
        message = gBuildMessage;
    } else if (status_[0] != '\0') {
        message = status_;
    }
    engine.drawText(450, panelBottom + 8, toColor(kDimColor), message, 12, false);

    engine.drawText(width - 330, panelBottom + 8, toColor(kDimColor),
                    "Ctrl+S  Ctrl+O  Ctrl+Z/Y  F6  F4", 12, false);
}

void Editor::onFixedUpdate(apex::Engine &engine, apex::f32 fixedDelta) noexcept
{
    (void)engine;
    (void)fixedDelta;
}

void Editor::onOverlay(apex::Engine &engine) noexcept
{
    // Input runs here, once per frame: a click lasts one frame, a fixed step
    // does not always run, and the caret must follow the mouse at once.
    handleInput(engine);
    drawPanels(engine);
}

void Editor::onShutdown(apex::Engine &engine) noexcept
{
    (void)engine;
    if (gBuildThread.joinable()) {
        gBuildThread.join();
    }
    for (apex::u32 i = 0; i < gDocCount; ++i) {
        freeHistory(gDocs[i]);
    }
}

} // namespace

int main(int argc, char **argv)
{
    apex::Config config;
    config.title = "Renderbud Editor";
    config.width = 1280;
    config.height = 720;
    // The overlay is GDI text on the back buffer: draw 1:1 with the window so
    // the text stays sharp, no scaling.
    config.renderWidth = 1280;
    config.renderHeight = 720;
    config.entityCapacity = 512;
    // 1280x720: about 8 MiB of geometry, colour/normal atlases, commands and
    // world, then colour 11 MiB + f32 depth 3.7 MiB + tiny FXAA row scratch
    // (~22 MiB total), or 4 colour + 4 depth samples (~36 MiB) in MSAA 4x.
    // 48 MiB leaves a safe margin for both.
    config.arenaBytes = 48u * 1024u * 1024u;

    apex::Engine engine;
    if (!engine.init(config)) {
        return 1;
    }

    Editor editor;
    for (int i = 1; i < argc; ++i) {
        editor.openAtStart(argv[i]);
    }
    if (argc == 1) {
        if (const char *scene = std::getenv("APEX_SCENE")) {
            editor.openAtStart(scene);
        }
    }
    if (const char *code = std::getenv("APEX_CODE")) {
        editor.openAtStart(code);
    }

    const bool ran = engine.run(editor);
    engine.shutdown();
    return ran ? 0 : 1;
}
