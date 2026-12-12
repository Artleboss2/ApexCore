// ApexCore Editor: the scene is text, the viewport is live.
//
// The window is split into an entity list, a 3D viewport rendered by the
// engine, and a code panel where you type the scene. F5 re-reads the text and
// rebuilds the world, so you edit and see the result in the same window, the
// way a Godot scene tab works.
//
// Scene language, one entity per line:
//   <mesh> <x> <y> <z> <sizeX> <sizeY> <sizeZ> <texture> [r g b]
//   mesh    : box | sphere | cylinder | quad
//   texture : white | checker | brick | grass | asphalt | metal | target | wood
//   colour  : three 0..1 values, optional (white by default)
//
// The interface is drawn with the platform overlay (GDI text on the window
// buffer): the runtime games do not use it, the editor does.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "apex/ApexCore.h"

namespace {

constexpr apex::u32 kBufferBytes = 4096;
constexpr apex::i32 kLineHeight = 19;
constexpr apex::i32 kTextSize = 14;
constexpr apex::u32 kMaxTokens = 12;

// Layout, in back-buffer pixels.
constexpr apex::i32 kTopBarHeight = 30;
constexpr apex::i32 kStatusHeight = 30;
constexpr apex::i32 kLeftWidth = 230;
constexpr apex::i32 kCodeX = 900;
constexpr apex::i32 kCodeWidth = 380;
constexpr apex::i32 kCodeTop = 64;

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
constexpr apex::u32 kCaretColor = 0xf0f0f4;
constexpr apex::u32 kLineColor = 0x2a2a38;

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

apex::Vec3 toColor(apex::u32 rgb) noexcept
{
    return apex::Vec3(static_cast<apex::f32>((rgb >> 16) & 0xFFu) / 255.0f,
                      static_cast<apex::f32>((rgb >> 8) & 0xFFu) / 255.0f,
                      static_cast<apex::f32>(rgb & 0xFFu) / 255.0f);
}

const char *meshName(apex::Mesh mesh) noexcept
{
    switch (mesh) {
    case apex::Mesh::Box:
        return "box";
    case apex::Mesh::Sphere:
        return "sphere";
    case apex::Mesh::Cylinder:
        return "cylinder";
    case apex::Mesh::Quad:
        return "quad";
    default:
        return "?";
    }
}

class Editor final : public apex::Game {
public:
    void onStart(apex::Engine &engine) noexcept override;
    void onFixedUpdate(apex::Engine &engine, apex::f32 fixedDelta) noexcept override;
    void onOverlay(apex::Engine &engine) noexcept override;

private:
    void insert(char c) noexcept;
    void loadScene(apex::Engine &engine) noexcept;
    void handleInput(apex::Engine &engine) noexcept;

    void caretLineColumn(apex::u32 &line, apex::u32 &column) const noexcept;
    void drawPanels(apex::Engine &engine) noexcept;
    void drawCode(apex::Engine &engine) noexcept;
    void drawCharRun(apex::Engine &engine, const char *text, apex::u32 length, apex::i32 x,
                     apex::i32 y, apex::u32 color) noexcept;

    char buffer_[kBufferBytes]{};
    apex::u32 length_ = 0;
    apex::u32 caret_ = 0;
    apex::u32 entityCount_ = 0;
    // Advance of one character: the font is monospace, so a run of N characters
    // is N times this. Measuring each run would cost one GDI call per run.
    apex::i32 advance_ = 8;
    bool reloadLatch_ = false;
    bool dirty_ = false;
    char status_[96]{};
};

void Editor::onStart(apex::Engine &engine) noexcept
{
    engine.setClearColor(apex::Vec3(0.11f, 0.12f, 0.16f));
    engine.camera().setPerspective(45.0f);
    engine.camera().lookFrom(apex::Vec3(0.0f, 11.0f, 24.0f), apex::Vec3(0.0f, 2.0f, -6.0f));

    length_ = static_cast<apex::u32>(std::strlen(kDefaultScene));
    if (length_ >= kBufferBytes) {
        length_ = kBufferBytes - 1u;
    }
    std::memcpy(buffer_, kDefaultScene, length_);
    caret_ = length_;

    const apex::i32 tenChars = engine.textWidth("MMMMMMMMMM", kTextSize);
    advance_ = tenChars > 10 ? tenChars / 10 : 8;

    loadScene(engine);
}

void Editor::insert(char c) noexcept
{
    if (length_ + 1u >= kBufferBytes) {
        return;
    }
    if (caret_ > length_) {
        caret_ = length_;
    }
    for (apex::u32 i = length_; i > caret_; --i) {
        buffer_[i] = buffer_[i - 1u];
    }
    buffer_[caret_] = c;
    ++caret_;
    ++length_;
    dirty_ = true;
}

void Editor::handleInput(apex::Engine &engine) noexcept
{
    char c = engine.nextChar();
    while (c != 0) {
        if (c == '\r') {
            insert('\n');
        } else if (c == '\b') {
            if (caret_ > 0) {
                for (apex::u32 i = caret_ - 1u; i < length_; ++i) {
                    buffer_[i] = buffer_[i + 1u];
                }
                --caret_;
                --length_;
                dirty_ = true;
            }
        } else if (c == '\t') {
            insert(' ');
            insert(' ');
        } else if (c >= 32 && c <= 126) {
            insert(c);
        }
        c = engine.nextChar();
    }

    if (engine.isKeyDown(apex::Key::Left) && caret_ > 0) {
        --caret_;
    }
    if (engine.isKeyDown(apex::Key::Right) && caret_ < length_) {
        ++caret_;
    }

    const bool reload = engine.isKeyDown(apex::Key::F5);
    if (reload && !reloadLatch_) {
        loadScene(engine);
    }
    reloadLatch_ = reload;
}

void Editor::caretLineColumn(apex::u32 &line, apex::u32 &column) const noexcept
{
    line = 1;
    column = 1;
    for (apex::u32 i = 0; i < caret_ && i < length_; ++i) {
        if (buffer_[i] == '\n') {
            ++line;
            column = 1;
        } else {
            ++column;
        }
    }
}

void Editor::loadScene(apex::Engine &engine) noexcept
{
    apex::World &world = engine.world();
    world.clear();
    entityCount_ = 0;

    char line[256];
    apex::u32 lineLength = 0;
    apex::u32 cursor = 0;

    while (cursor <= length_) {
        const char c = cursor < length_ ? buffer_[cursor] : '\n';
        if (c == '\n') {
            line[lineLength] = '\0';

            // Strip the comment, then split on spaces.
            for (apex::u32 i = 0; i < lineLength; ++i) {
                if (line[i] == '#') {
                    line[i] = '\0';
                    lineLength = i;
                    break;
                }
            }

            char *tokens[kMaxTokens]{};
            apex::u32 tokenCount = 0;
            apex::u32 i = 0;
            while (i < lineLength && tokenCount < kMaxTokens) {
                while (i < lineLength && line[i] == ' ') {
                    ++i;
                }
                if (i >= lineLength) {
                    break;
                }
                tokens[tokenCount++] = &line[i];
                while (i < lineLength && line[i] != ' ') {
                    ++i;
                }
                if (i < lineLength) {
                    line[i] = '\0';
                    ++i;
                }
            }

            if (tokenCount >= 8) {
                apex::Mesh mesh = apex::Mesh::Box;
                bool knownMesh = true;
                if (std::strcmp(tokens[0], "box") == 0) {
                    mesh = apex::Mesh::Box;
                } else if (std::strcmp(tokens[0], "sphere") == 0) {
                    mesh = apex::Mesh::Sphere;
                } else if (std::strcmp(tokens[0], "cylinder") == 0) {
                    mesh = apex::Mesh::Cylinder;
                } else if (std::strcmp(tokens[0], "quad") == 0) {
                    mesh = apex::Mesh::Quad;
                } else {
                    knownMesh = false;
                }

                if (knownMesh) {
                    const apex::Vec3 position(std::strtof(tokens[1], nullptr),
                                              std::strtof(tokens[2], nullptr),
                                              std::strtof(tokens[3], nullptr));
                    const apex::Vec3 size(std::strtof(tokens[4], nullptr),
                                          std::strtof(tokens[5], nullptr),
                                          std::strtof(tokens[6], nullptr));

                    apex::Texture texture = apex::Texture::White;
                    if (std::strcmp(tokens[7], "checker") == 0) {
                        texture = apex::Texture::Checker;
                    } else if (std::strcmp(tokens[7], "brick") == 0) {
                        texture = apex::Texture::Brick;
                    } else if (std::strcmp(tokens[7], "grass") == 0) {
                        texture = apex::Texture::Grass;
                    } else if (std::strcmp(tokens[7], "asphalt") == 0) {
                        texture = apex::Texture::Asphalt;
                    } else if (std::strcmp(tokens[7], "metal") == 0) {
                        texture = apex::Texture::Metal;
                    } else if (std::strcmp(tokens[7], "target") == 0) {
                        texture = apex::Texture::Target;
                    } else if (std::strcmp(tokens[7], "wood") == 0) {
                        texture = apex::Texture::Wood;
                    }

                    apex::Vec3 color(1.0f, 1.0f, 1.0f);
                    if (tokenCount >= 11) {
                        color = apex::Vec3(std::strtof(tokens[8], nullptr),
                                           std::strtof(tokens[9], nullptr),
                                           std::strtof(tokens[10], nullptr));
                    }

                    const apex::u32 entity = world.spawn(mesh, position, size);
                    if (entity != apex::World::kInvalidEntity) {
                        world.setTexture(entity, texture);
                        world.setColor(entity, color);
                        ++entityCount_;
                    }
                }
            }

            lineLength = 0;
        } else if (lineLength + 1u < sizeof(line)) {
            line[lineLength++] = c;
        }
        ++cursor;
    }

    // The world interpolates between two steps: copy the new state so nothing
    // starts at the origin for one frame.
    world.beginStep();

    std::snprintf(status_, sizeof(status_),
                  "%u entites  |  %s  |  F5 relance la scene",
                  static_cast<unsigned>(entityCount_), dirty_ ? "scene modifiee" : "scene.apex");
    engine.setStatus(status_);
    dirty_ = false;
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

void Editor::drawCode(apex::Engine &engine) noexcept
{
    const apex::i32 height = static_cast<apex::i32>(engine.config().renderHeight);
    const apex::i32 panelTop = kTopBarHeight;
    const apex::i32 panelBottom = height - kStatusHeight;

    engine.fillRect(kCodeX, panelTop, kCodeWidth, panelBottom - panelTop, toColor(kCodeColor));
    engine.fillRect(kCodeX, panelTop, kCodeWidth, 34, toColor(kBarColor));

    // Tab header.
    engine.fillRect(kCodeX, panelTop + 6, 96, 22, toColor(0x2f2f3d));
    engine.drawText(kCodeX + 10, panelTop + 9, toColor(kTextColor), "scene.apex", 13, false);
    engine.drawText(kCodeX + 300, panelTop + 9, toColor(kAccent), "F5", 13, true);

    // Gutter.
    constexpr apex::i32 gutterWidth = 34;
    engine.fillRect(kCodeX, panelTop + 34, gutterWidth, panelBottom - panelTop - 34,
                    toColor(kGutterColor));

    apex::i32 y = kCodeTop;
    apex::u32 lineIndex = 0;
    apex::u32 index = 0;
    apex::i32 codeX = kCodeX + gutterWidth + 8;
    apex::i32 verticalOffset = 0;

    // Caret line, for the highlight and the caret itself.
    apex::u32 caretLine = 0;
    apex::u32 caretColumn = 0;
    caretLineColumn(caretLine, caretColumn);

    // Keep the caret visible: shift the text when it goes below the panel.
    const apex::i32 visibleLines = (panelBottom - kCodeTop) / static_cast<apex::i32>(kLineHeight);
    if (static_cast<apex::i32>(caretLine) > visibleLines) {
        verticalOffset = -static_cast<apex::i32>(caretLine - visibleLines) *
                         static_cast<apex::i32>(kLineHeight);
    }

    char lineNumber[8];

    while (index <= length_) {
        const apex::u32 start = index;
        while (index < length_ && buffer_[index] != '\n') {
            ++index;
        }
        const apex::u32 lineEnd = index;
        const apex::u32 lineLength = lineEnd - start;

        const apex::i32 lineY = y + verticalOffset;
        const bool lineVisible = lineY >= kCodeTop - kLineHeight && lineY < panelBottom;
        if (lineVisible) {
            if (lineIndex + 1u == caretLine) {
                engine.fillRect(kCodeX, lineY - 3, kCodeWidth, kLineHeight,
                                toColor(kLineColor));
            }

            std::snprintf(lineNumber, sizeof(lineNumber), "%u",
                          static_cast<unsigned>(lineIndex + 1u));
            engine.drawText(kCodeX + 12, lineY, toColor(kDimColor), lineNumber, 12, false);

            // Colour runs: comments, numbers, keywords, then the rest.
            apex::u32 runStart = start;
            apex::u32 kind = 0; // 0 default, 1 comment, 2 number, 3 keyword
            auto classify = [&](apex::u32 at) -> apex::u32 {
                const char ch = buffer_[at];
                if (ch == '#') {
                    return 1;
                }
                if ((ch >= '0' && ch <= '9') || ch == '.') {
                    return 2;
                }
                const bool alpha = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
                return alpha ? 3u : 0u;
            };
            if (lineLength > 0) {
                kind = classify(start);
                for (apex::u32 i = start + 1u; i <= lineEnd; ++i) {
                    const apex::u32 next = i < lineEnd ? classify(i) : 99u;
                    const apex::u32 currentKind = kind;
                    if (next != currentKind || i == lineEnd) {
                        apex::u32 color = kTextColor;
                        if (currentKind == 1) {
                            color = kCommentColor;
                        } else if (currentKind == 2) {
                            color = kNumberColor;
                        } else if (currentKind == 3) {
                            color = kKeywordColor;
                        }
                        drawCharRun(engine, buffer_ + runStart, i - runStart, codeX, lineY,
                                    color);
                        codeX += advance_ * static_cast<apex::i32>(i - runStart);
                        runStart = i;
                        kind = next;
                    }
                }
                codeX = kCodeX + gutterWidth + 8;
            }

            // Caret: one character advance per column, monospace font.
            if (lineIndex + 1u == caretLine) {
                const apex::u32 column = caretColumn > 0 ? caretColumn - 1u : 0u;
                const apex::i32 caretX = codeX + advance_ * static_cast<apex::i32>(column);
                engine.fillRect(caretX, lineY - 2, 2, kLineHeight - 2, toColor(kCaretColor));
            }
        }

        ++lineIndex;
        y += static_cast<apex::i32>(kLineHeight);
        if (index >= length_) {
            break;
        }
        ++index;
        if (lineY > panelBottom + static_cast<apex::i32>(kLineHeight)) {
            break;
        }
        if (y + verticalOffset > panelBottom + static_cast<apex::i32>(kLineHeight)) {
            break;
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
    engine.drawText(34, 7, toColor(kTextColor), "ApexCore Editor", 15, true);
    engine.drawText(190, 9, toColor(kDimColor), "|  scene  |  rendu CPU", 13, false);

    const apex::u32 fps = engine.fps();
    char badge[32];
    std::snprintf(badge, sizeof(badge), "%u FPS", static_cast<unsigned>(fps));
    engine.fillRect(width - 96, 7, 82, 18, toColor(0x2b2b38));
    engine.drawText(width - 88, 9, toColor(0x8ee08e), badge, 12, false);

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
        std::snprintf(line, sizeof(line), "%s  %.1f %.1f %.1f", meshName(world.meshAt(i)),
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
    caretLineColumn(caretLine, caretColumn);

    char statusLine[160];
    std::snprintf(statusLine, sizeof(statusLine),
                  "Ligne %u, Col %u     |     %u entites     |     %s",
                  static_cast<unsigned>(caretLine), static_cast<unsigned>(caretColumn),
                  static_cast<unsigned>(count), dirty_ ? "modifie" : "scene.apex");
    engine.drawText(14, panelBottom + 8, toColor(kTextColor), statusLine, 12, false);
    engine.drawText(width - 320, panelBottom + 8, toColor(kDimColor),
                    "clic : placer le curseur   F5 : relancer", 12, false);
}

void Editor::onFixedUpdate(apex::Engine &engine, apex::f32 fixedDelta) noexcept
{
    (void)fixedDelta;
    handleInput(engine);
}

void Editor::onOverlay(apex::Engine &engine) noexcept
{
    drawPanels(engine);
}

} // namespace

int main()
{
    apex::Config config;
    config.title = "ApexCore Editor";
    config.width = 1280;
    config.height = 720;
    // The overlay is GDI text on the back buffer: draw 1:1 with the window so
    // the text stays sharp, no scaling.
    config.renderWidth = 1280;
    config.renderHeight = 720;
    config.entityCapacity = 512;
    config.arenaBytes = 24u * 1024u * 1024u;

    apex::Engine engine;
    if (!engine.init(config)) {
        return 1;
    }

    Editor editor;
    const bool ran = engine.run(editor);
    engine.shutdown();
    return ran ? 0 : 1;
}
