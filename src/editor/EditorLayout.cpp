#include "editor/EditorLayout.h"

#include "core/math.h"

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace apex::editor {

namespace {

constexpr u32 kMaxLayoutName = 31;

bool validLayoutName(const char *name) noexcept
{
    if (name == nullptr || name[0] == '\0') {
        return false;
    }
    u32 length = 0;
    for (const char *p = name; *p != '\0'; ++p) {
        const char c = *p;
        const bool allowed = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                             (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!allowed) {
            return false;
        }
        if (++length > kMaxLayoutName) {
            return false;
        }
    }
    return true;
}

std::string tabsToString(const DockZoneState &state)
{
    if (state.tabs.empty()) {
        return "-";
    }
    std::string out;
    for (usize i = 0; i < state.tabs.size(); ++i) {
        if (i > 0u) {
            out.push_back(',');
        }
        char number[16];
        std::snprintf(number, sizeof(number), "%u",
                      static_cast<unsigned>(state.tabs[i]));
        out += number;
    }
    return out;
}

bool parseTabs(const std::string &token, std::vector<PanelId> &out)
{
    out.clear();
    if (token == "-") {
        return true;
    }
    if (token.empty()) {
        return false;
    }
    usize start = 0;
    while (start <= token.size()) {
        const usize comma = token.find(',', start);
        const std::string part = token.substr(start, comma == std::string::npos
                                                         ? std::string::npos
                                                         : comma - start);
        if (part.empty() || part.size() > 3u) {
            return false;
        }
        char *end = nullptr;
        const long value = std::strtol(part.c_str(), &end, 10);
        if (end == nullptr || *end != '\0' || value < 0 ||
            !isPanelId(static_cast<u32>(value))) {
            return false;
        }
        const PanelId panel = static_cast<PanelId>(value);
        for (PanelId existing : out) {
            if (existing == panel) {
                return false;
            }
        }
        out.push_back(panel);
        if (comma == std::string::npos) {
            break;
        }
        start = comma + 1u;
    }
    return true;
}

bool parseFloatToken(const char *text, f32 &out) noexcept
{
    if (text == nullptr) {
        return false;
    }
    char *end = nullptr;
    const double value = std::strtod(text, &end);
    if (end == text || end == nullptr || *end != '\0' || !std::isfinite(value)) {
        return false;
    }
    out = static_cast<f32>(value);
    return true;
}

} // namespace

const char *panelName(PanelId panel) noexcept
{
    switch (panel) {
    case PanelId::Hierarchy:
        return "Hierarchy";
    case PanelId::Inspector:
        return "Inspector";
    case PanelId::Console:
        return "Console";
    case PanelId::Code:
        return "Code";
    case PanelId::Animation:
        return "Animation";
    case PanelId::Asset:
        return "Asset";
    default:
        return "?";
    }
}

const char *zoneName(DockZone zone) noexcept
{
    switch (zone) {
    case DockZone::Left:
        return "left";
    case DockZone::Right:
        return "right";
    case DockZone::Bottom:
        return "bottom";
    default:
        return "?";
    }
}

bool isPanelId(u32 value) noexcept
{
    return value < kPanelCount;
}

bool isDockZone(u32 value) noexcept
{
    return value < kDockZoneCount;
}

EditorLayout EditorLayout::defaultLayout()
{
    EditorLayout layout;
    layout.resetDefault();
    return layout;
}

void EditorLayout::resetDefault()
{
    for (u32 z = 0; z < kDockZoneCount; ++z) {
        zones[z].tabs.clear();
        zones[z].active = 0;
    }
    zones[static_cast<u32>(DockZone::Left)].tabs.push_back(PanelId::Hierarchy);
    zones[static_cast<u32>(DockZone::Right)].tabs.push_back(PanelId::Inspector);
    zones[static_cast<u32>(DockZone::Bottom)].tabs.push_back(PanelId::Console);
    zones[static_cast<u32>(DockZone::Bottom)].tabs.push_back(PanelId::Code);
    zones[static_cast<u32>(DockZone::Bottom)].tabs.push_back(PanelId::Animation);
    zones[static_cast<u32>(DockZone::Bottom)].tabs.push_back(PanelId::Asset);
    zones[static_cast<u32>(DockZone::Bottom)].active = 0;
    leftWidth = 220.0f;
    rightWidth = 260.0f;
    bottomHeight = 170.0f;
}

bool EditorLayout::dock(PanelId panel, DockZone zone, u32 tabIndex)
{
    if (!isPanelId(static_cast<u32>(panel)) || !isDockZone(static_cast<u32>(zone))) {
        return false;
    }
    // Remove the panel from its old zone first.
    for (u32 z = 0; z < kDockZoneCount; ++z) {
        DockZoneState &state = zones[z];
        for (usize i = 0; i < state.tabs.size(); ++i) {
            if (state.tabs[i] == panel) {
                state.tabs.erase(state.tabs.begin() + static_cast<std::ptrdiff_t>(i));
                if (state.active >= state.tabs.size()) {
                    state.active = state.tabs.empty() ? 0u
                                                      : static_cast<u32>(state.tabs.size() - 1u);
                } else if (i < state.active) {
                    --state.active;
                }
                break;
            }
        }
    }
    DockZoneState &target = zones[static_cast<u32>(zone)];
    u32 insertAt = tabIndex;
    if (insertAt > target.tabs.size()) {
        insertAt = static_cast<u32>(target.tabs.size());
    }
    target.tabs.insert(target.tabs.begin() + static_cast<std::ptrdiff_t>(insertAt), panel);
    target.active = insertAt;
    return true;
}

bool EditorLayout::activate(PanelId panel)
{
    for (u32 z = 0; z < kDockZoneCount; ++z) {
        DockZoneState &state = zones[z];
        for (usize i = 0; i < state.tabs.size(); ++i) {
            if (state.tabs[i] == panel) {
                state.active = static_cast<u32>(i);
                return true;
            }
        }
    }
    return false;
}

bool EditorLayout::setZoneActive(DockZone zone, u32 index)
{
    if (!isDockZone(static_cast<u32>(zone))) {
        return false;
    }
    DockZoneState &state = zones[static_cast<u32>(zone)];
    if (index >= state.tabs.size()) {
        return false;
    }
    state.active = index;
    return true;
}

bool EditorLayout::moveTab(DockZone from, u32 index, DockZone to, u32 toIndex)
{
    if (!isDockZone(static_cast<u32>(from)) || !isDockZone(static_cast<u32>(to))) {
        return false;
    }
    DockZoneState &source = zones[static_cast<u32>(from)];
    if (index >= source.tabs.size()) {
        return false;
    }
    const PanelId panel = source.tabs[index];
    if (from == to) {
        source.tabs.erase(source.tabs.begin() + static_cast<std::ptrdiff_t>(index));
        u32 insertAt = toIndex;
        if (insertAt > source.tabs.size()) {
            insertAt = static_cast<u32>(source.tabs.size());
        }
        source.tabs.insert(source.tabs.begin() + static_cast<std::ptrdiff_t>(insertAt), panel);
        source.active = insertAt;
        return true;
    }
    return dock(panel, to, toIndex);
}

bool EditorLayout::contains(PanelId panel) const noexcept
{
    return zoneOf(panel) >= 0;
}

int EditorLayout::zoneOf(PanelId panel) const noexcept
{
    if (!isPanelId(static_cast<u32>(panel))) {
        return -1;
    }
    for (u32 z = 0; z < kDockZoneCount; ++z) {
        for (PanelId tab : zones[z].tabs) {
            if (tab == panel) {
                return static_cast<int>(z);
            }
        }
    }
    return -1;
}

bool EditorLayout::activePanel(DockZone zone, PanelId &out) const noexcept
{
    if (!isDockZone(static_cast<u32>(zone))) {
        return false;
    }
    const DockZoneState &state = zones[static_cast<u32>(zone)];
    if (state.tabs.empty() || state.active >= state.tabs.size()) {
        return false;
    }
    out = state.tabs[state.active];
    return true;
}

const DockZoneState &EditorLayout::zone(DockZone z) const noexcept
{
    return zones[static_cast<u32>(z) < kDockZoneCount ? static_cast<u32>(z) : 0u];
}

DockZoneState &EditorLayout::zone(DockZone z) noexcept
{
    return zones[static_cast<u32>(z) < kDockZoneCount ? static_cast<u32>(z) : 0u];
}

u32 EditorLayout::activeTabCount() const noexcept
{
    u32 count = 0;
    for (u32 z = 0; z < kDockZoneCount; ++z) {
        if (!zones[z].tabs.empty() && zones[z].active < zones[z].tabs.size()) {
            ++count;
        }
    }
    return count;
}

void EditorLayout::setLeftWidth(f32 width) noexcept
{
    leftWidth = clampf(width, kMinLeft, kMaxLeft);
}

void EditorLayout::setRightWidth(f32 width) noexcept
{
    rightWidth = clampf(width, kMinRight, kMaxRight);
}

void EditorLayout::setBottomHeight(f32 height) noexcept
{
    bottomHeight = clampf(height, kMinBottom, kMaxBottom);
}

void EditorLayout::clampToScreen(f32 screenWidth, f32 screenHeight) noexcept
{
    setLeftWidth(leftWidth);
    setRightWidth(rightWidth);
    setBottomHeight(bottomHeight);
    const f32 minViewportW = 260.0f;
    const f32 minViewportH = 150.0f;
    const bool hasLeft = !zones[static_cast<u32>(DockZone::Left)].tabs.empty();
    const bool hasRight = !zones[static_cast<u32>(DockZone::Right)].tabs.empty();
    const bool hasBottom = !zones[static_cast<u32>(DockZone::Bottom)].tabs.empty();
    f32 left = hasLeft ? leftWidth : 0.0f;
    f32 right = hasRight ? rightWidth : 0.0f;
    if (left + right > screenWidth - minViewportW) {
        const f32 excess = left + right - (screenWidth - minViewportW);
        const f32 cutRight = std::fmin(right - kMinRight, excess);
        right -= cutRight > 0.0f ? cutRight : 0.0f;
        const f32 rest = left + right - (screenWidth - minViewportW);
        if (rest > 0.0f) {
            left -= std::fmin(left - kMinLeft, rest);
        }
    }
    if (hasLeft) {
        leftWidth = clampf(left, kMinLeft, kMaxLeft);
    }
    if (hasRight) {
        rightWidth = clampf(right, kMinRight, kMaxRight);
    }
    if (hasBottom && bottomHeight > screenHeight - minViewportH) {
        bottomHeight = clampf(screenHeight - minViewportH < kMinBottom
                                 ? kMinBottom
                                 : screenHeight - minViewportH,
                              kMinBottom, kMaxBottom);
    }
}

std::string EditorLayout::serialize() const
{
    char line[768];
    std::snprintf(line, sizeof(line), "sizes %.3f %.3f %.3f\n",
                  static_cast<double>(leftWidth), static_cast<double>(rightWidth),
                  static_cast<double>(bottomHeight));
    std::string out = line;
    for (u32 z = 0; z < kDockZoneCount; ++z) {
        const DockZoneState &state = zones[z];
        std::snprintf(line, sizeof(line), "%s %s %u\n", zoneName(static_cast<DockZone>(z)),
                      tabsToString(state).c_str(), static_cast<unsigned>(state.active));
        out += line;
    }
    return out;
}

bool EditorLayout::deserialize(const char *text)
{
    if (text == nullptr) {
        return false;
    }
    EditorLayout parsed;
    parsed.resetDefault();
    bool sizesSeen = false;
    bool zoneSeen[kDockZoneCount]{};
    std::vector<PanelId> used;
    const char *cursor = text;
    u32 lines = 0;
    while (*cursor != '\0' && lines < 8u) {
        const char *end = std::strchr(cursor, '\n');
        const usize length = end != nullptr ? static_cast<usize>(end - cursor)
                                            : std::strlen(cursor);
        std::string line(cursor, length);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (!line.empty()) {
            ++lines;
            if (line.compare(0, 6, "sizes ") == 0) {
                char key[16]{};
                char a[32]{};
                char b[32]{};
                char c[32]{};
                if (std::sscanf(line.c_str(), "%15s %31s %31s %31s", key, a, b, c) != 4 ||
                    !parseFloatToken(a, parsed.leftWidth) ||
                    !parseFloatToken(b, parsed.rightWidth) ||
                    !parseFloatToken(c, parsed.bottomHeight)) {
                    return false;
                }
                if (parsed.leftWidth < kMinLeft || parsed.leftWidth > kMaxLeft ||
                    parsed.rightWidth < kMinRight || parsed.rightWidth > kMaxRight ||
                    parsed.bottomHeight < kMinBottom || parsed.bottomHeight > kMaxBottom) {
                    return false;
                }
                sizesSeen = true;
            } else {
                char zoneToken[16]{};
                char tabsToken[128]{};
                unsigned active = 0;
                if (std::sscanf(line.c_str(), "%15s %127s %u", zoneToken, tabsToken,
                                &active) != 3) {
                    return false;
                }
                u32 zoneIndex = kDockZoneCount;
                for (u32 z = 0; z < kDockZoneCount; ++z) {
                    if (std::strcmp(zoneToken, zoneName(static_cast<DockZone>(z))) == 0) {
                        zoneIndex = z;
                        break;
                    }
                }
                if (zoneIndex >= kDockZoneCount || zoneSeen[zoneIndex]) {
                    return false;
                }
                std::vector<PanelId> tabs;
                if (!parseTabs(tabsToken, tabs)) {
                    return false;
                }
                if (!tabs.empty() && active >= tabs.size()) {
                    return false;
                }
                for (PanelId panel : tabs) {
                    for (PanelId old : used) {
                        if (old == panel) {
                            return false;
                        }
                    }
                    used.push_back(panel);
                }
                parsed.zones[zoneIndex].tabs = tabs;
                parsed.zones[zoneIndex].active = tabs.empty() ? 0u : active;
                zoneSeen[zoneIndex] = true;
            }
        }
        cursor = end != nullptr ? end + 1 : cursor + length;
    }
    if (!sizesSeen || !zoneSeen[0] || !zoneSeen[1] || !zoneSeen[2]) {
        return false;
    }
    *this = parsed;
    return true;
}

bool operator==(const EditorLayout &a, const EditorLayout &b) noexcept
{
    if (std::fabs(a.leftWidth - b.leftWidth) > 1e-3f ||
        std::fabs(a.rightWidth - b.rightWidth) > 1e-3f ||
        std::fabs(a.bottomHeight - b.bottomHeight) > 1e-3f) {
        return false;
    }
    for (u32 z = 0; z < kDockZoneCount; ++z) {
        if (a.zones[z].active != b.zones[z].active ||
            a.zones[z].tabs.size() != b.zones[z].tabs.size()) {
            return false;
        }
        for (usize i = 0; i < a.zones[z].tabs.size(); ++i) {
            if (a.zones[z].tabs[i] != b.zones[z].tabs[i]) {
                return false;
            }
        }
    }
    return true;
}

LayoutStore::LayoutStore()
{
    resetDefaults();
}

void LayoutStore::resetDefaults()
{
    layouts_.clear();
    layouts_.push_back(NamedLayout{"Default", EditorLayout::defaultLayout()});
    EditorLayout modeling = EditorLayout::defaultLayout();
    (void)modeling.dock(PanelId::Inspector, DockZone::Left);
    (void)modeling.setZoneActive(DockZone::Left, 0u);
    modeling.setLeftWidth(290.0f);
    modeling.setRightWidth(260.0f);
    modeling.setBottomHeight(130.0f);
    layouts_.push_back(NamedLayout{"Modeling", modeling});
    EditorLayout compact = EditorLayout::defaultLayout();
    compact.setLeftWidth(190.0f);
    compact.setRightWidth(230.0f);
    compact.setBottomHeight(90.0f);
    layouts_.push_back(NamedLayout{"Compact", compact});
}

bool LayoutStore::set(const char *name, const EditorLayout &layout)
{
    if (!validLayoutName(name)) {
        return false;
    }
    for (NamedLayout &entry : layouts_) {
        if (entry.name == name) {
            entry.layout = layout;
            return true;
        }
    }
    layouts_.push_back(NamedLayout{name, layout});
    return true;
}

bool LayoutStore::remove(const char *name)
{
    if (name == nullptr) {
        return false;
    }
    for (usize i = 0; i < layouts_.size(); ++i) {
        if (layouts_[i].name == name) {
            layouts_.erase(layouts_.begin() + static_cast<std::ptrdiff_t>(i));
            return true;
        }
    }
    return false;
}

const EditorLayout *LayoutStore::find(const char *name) const
{
    if (name == nullptr) {
        return nullptr;
    }
    for (const NamedLayout &entry : layouts_) {
        if (entry.name == name) {
            return &entry.layout;
        }
    }
    return nullptr;
}

std::string LayoutStore::serialize() const
{
    std::string out = "apexlayouts 1\n";
    for (const NamedLayout &entry : layouts_) {
        out += "layout ";
        out += entry.name;
        out.push_back('\n');
        out += entry.layout.serialize();
        out += "endlayout\n";
    }
    return out;
}

bool LayoutStore::deserialize(const char *text)
{
    if (text == nullptr) {
        return false;
    }
    std::vector<NamedLayout> parsed;
    const char *cursor = text;
    bool headerSeen = false;
    while (*cursor != '\0') {
        const char *end = std::strchr(cursor, '\n');
        const usize length = end != nullptr ? static_cast<usize>(end - cursor)
                                            : std::strlen(cursor);
        std::string line(cursor, length);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        cursor = end != nullptr ? end + 1 : cursor + length;
        if (line.empty()) {
            continue;
        }
        if (!headerSeen) {
            if (line != "apexlayouts 1") {
                return false;
            }
            headerSeen = true;
            continue;
        }
        if (line.compare(0, 7, "layout ") != 0) {
            return false;
        }
        const std::string name = line.substr(7);
        if (!validLayoutName(name.c_str())) {
            return false;
        }
        std::string block;
        bool closed = false;
        while (*cursor != '\0') {
            const char *lineEnd = std::strchr(cursor, '\n');
            const usize lineLength = lineEnd != nullptr ? static_cast<usize>(lineEnd - cursor)
                                                        : std::strlen(cursor);
            std::string part(cursor, lineLength);
            if (!part.empty() && part.back() == '\r') {
                part.pop_back();
            }
            cursor = lineEnd != nullptr ? lineEnd + 1 : cursor + lineLength;
            if (part == "endlayout") {
                closed = true;
                break;
            }
            block += part;
            block.push_back('\n');
        }
        if (!closed) {
            return false;
        }
        EditorLayout layout;
        if (!layout.deserialize(block.c_str())) {
            return false;
        }
        bool duplicate = false;
        for (const NamedLayout &entry : parsed) {
            if (entry.name == name) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) {
            return false;
        }
        parsed.push_back(NamedLayout{name, layout});
    }
    if (!headerSeen || parsed.empty()) {
        return false;
    }
    layouts_ = parsed;
    return true;
}

bool LayoutStore::saveFile(const char *path) const
{
    if (path == nullptr) {
        return false;
    }
    std::FILE *file = std::fopen(path, "wb");
    if (file == nullptr) {
        return false;
    }
    const std::string text = serialize();
    const bool ok = std::fwrite(text.data(), 1, text.size(), file) == text.size();
    if (std::fclose(file) != 0 || !ok) {
        return false;
    }
    return true;
}

bool LayoutStore::loadFile(const char *path)
{
    if (path == nullptr) {
        return false;
    }
    std::FILE *file = std::fopen(path, "rb");
    if (file == nullptr) {
        return false;
    }
    std::string text;
    char buffer[1024];
    usize read = 0;
    while ((read = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        text.append(buffer, read);
    }
    const bool readOk = std::ferror(file) == 0;
    std::fclose(file);
    if (!readOk) {
        return false;
    }
    text.push_back('\0');
    return deserialize(text.c_str());
}

bool LayoutStore::savePreset(const char *path, const char *name,
                             const EditorLayout &layout)
{
    if (path == nullptr || !validLayoutName(name)) {
        return false;
    }
    LayoutStore store;
    (void)store.loadFile(path); // missing file: keep the defaults
    if (!store.set(name, layout)) {
        return false;
    }
    return store.saveFile(path);
}

bool LayoutStore::loadPreset(const char *path, const char *name, EditorLayout &out)
{
    LayoutStore store;
    if (!store.loadFile(path)) {
        return false;
    }
    const EditorLayout *found = store.find(name);
    if (found == nullptr) {
        return false;
    }
    out = *found;
    return true;
}

} // namespace apex::editor
