// Renderbud Setup: a custom installer, written from scratch.
//
// One Win32 program, no framework, no DLL beyond the system ones:
//   * the programs travel inside this executable, compressed (see lz.h) in an
//     "APXB" resource, so the setup is a single file;
//   * the window is drawn by hand with GDI in a memory bitmap: gradient, moving
//     waves, spinning bars, a progress bar with a travelling highlight;
//   * the extraction runs on a worker thread, so the animation never stops;
//   * it writes the files, the shortcuts (.lnk through IShellLink) and the
//     "Applications" entry in the user registry, the same way the big
//     installers do;
//   * the same exe copied into the install folder answers --uninstall and
//     removes everything, then deletes the folder through cmd.
//
// Command line:
//   Renderbud-Setup.exe                 window, install for the current user
//   Renderbud-Setup.exe --silent        no window, for scripts and tests
//   Renderbud-Setup.exe --dir=<path>    install somewhere else
//   Renderbud-Setup.exe --wait-pid=N    wait for process N to exit first
//   Renderbud-Setup.exe --launch=<exe>  start this exe after a silent install
//   --no-shortcuts, --no-registry       skip those parts (local update tests)
//   Uninstall.exe --uninstall          remove files, shortcuts and registry
//
// Everything installs under %LOCALAPPDATA%\Renderbud, so no administrator prompt
// is needed and no system folder is touched.

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <thread>
#include <vector>

#include "lz.h"

namespace {

constexpr int kWindowWidth = 660;
constexpr int kWindowHeight = 380;
constexpr UINT kTimerId = 1;
constexpr int kPayloadResource = 101;
constexpr const wchar_t *kAppName = L"Renderbud";
constexpr const wchar_t *kVersion = L"1.3.0";
constexpr const wchar_t *kRegKey =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Renderbud";

// ---- shared state between the worker thread and the window -----------------

std::atomic<int> gProgress{0};
std::atomic<int> gState{0}; // 0 working, 1 done, 2 failed
std::atomic<bool> gQuit{false};
char gMessage[160]{};
std::wstring gInstallDir;
bool gSilent = false;
bool gUninstall = false;
bool gSlow = false;
bool gNoShortcuts = false;
bool gNoRegistry = false;
DWORD gWaitPid = 0;
std::wstring gLaunchExe;
ULONGLONG gDoneTick = 0;
HWND gWindow = nullptr;
HBITMAP gBackBuffer = nullptr;
int gBufferWidth = 0;
int gBufferHeight = 0;
bool gComInitialised = false;

// --------------------------------------------------------------------- paths

std::wstring exePath() noexcept
{
    wchar_t path[MAX_PATH * 2]{};
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH * 2);
    std::wstring result(path, length);
    const std::size_t slash = result.find_last_of(L"\\/");
    return slash == std::wstring::npos ? result : result.substr(0, slash);
}

std::wstring knownFolder(REFKNOWNFOLDERID id) noexcept
{
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &path))) {
        return std::wstring();
    }
    std::wstring result(path);
    CoTaskMemFree(path);
    return result;
}

void setMessage(const char *text) noexcept
{
    std::snprintf(gMessage, sizeof(gMessage), "%s", text);
}

// ------------------------------------------------------------------- payload

struct PayloadFile {
    std::string name;
    const lz::u8 *packed = nullptr;
    lz::u32 packedSize = 0;
    lz::u32 rawSize = 0;
};

bool readPayload(std::vector<PayloadFile> &files) noexcept
{
    const HRSRC info = FindResourceW(nullptr, MAKEINTRESOURCEW(kPayloadResource), RT_RCDATA);
    if (info == nullptr) {
        setMessage("payload resource missing");
        return false;
    }
    const HGLOBAL handle = LoadResource(nullptr, info);
    const lz::u8 *data = static_cast<const lz::u8 *>(LockResource(handle));
    const lz::u32 size = static_cast<lz::u32>(SizeofResource(nullptr, info));
    if (data == nullptr || size < 16 || std::memcmp(data, "APXB", 4) != 0) {
        setMessage("payload is corrupted");
        return false;
    }

    const lz::u32 count = lz::read32(data + 8);
    std::size_t at = 12;
    for (lz::u32 i = 0; i < count; ++i) {
        if (at + 2 > size) {
            setMessage("payload is truncated");
            return false;
        }
        const lz::u32 nameLength = static_cast<lz::u32>(data[at]) | (static_cast<lz::u32>(data[at + 1]) << 8u);
        at += 2;
        if (at + nameLength + 8 > size) {
            setMessage("payload is truncated");
            return false;
        }
        PayloadFile file;
        file.name.assign(reinterpret_cast<const char *>(data + at), nameLength);
        at += nameLength;
        file.rawSize = lz::read32(data + at);
        file.packedSize = lz::read32(data + at + 4);
        at += 8;
        if (at + file.packedSize > size) {
            setMessage("payload is truncated");
            return false;
        }
        file.packed = data + at;
        at += file.packedSize;
        files.push_back(static_cast<PayloadFile &&>(file));
    }
    return true;
}

std::wstring widen(const std::string &text) noexcept
{
    wchar_t buffer[512]{};
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, buffer, 512);
    return std::wstring(buffer, length > 0 ? static_cast<std::size_t>(length - 1) : 0u);
}

bool writeFile(const std::wstring &path, const lz::u8 *data, lz::u32 size) noexcept
{
    // An update can run while another Renderbud app is still closing its exe:
    // retry for a few seconds before giving up.
    for (int attempt = 0; attempt < 30; ++attempt) {
        const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            const bool ok = WriteFile(file, data, size, &written, nullptr) != 0 &&
                            written == size;
            CloseHandle(file);
            if (ok) {
                return true;
            }
        }
        Sleep(100);
    }
    return false;
}

// --------------------------------------------------------------- shortcuts

bool createShortcut(const std::wstring &link, const std::wstring &target,
                    const std::wstring &workingDir, const wchar_t *description) noexcept
{
    IShellLinkW *shellLink = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                               IID_IShellLinkW, reinterpret_cast<void **>(&shellLink)))) {
        return false;
    }
    shellLink->SetPath(target.c_str());
    shellLink->SetWorkingDirectory(workingDir.c_str());
    shellLink->SetDescription(description);
    shellLink->SetIconLocation(target.c_str(), 0);

    IPersistFile *persist = nullptr;
    bool ok = false;
    if (SUCCEEDED(shellLink->QueryInterface(IID_IPersistFile, reinterpret_cast<void **>(&persist)))) {
        ok = SUCCEEDED(persist->Save(link.c_str(), TRUE));
        persist->Release();
    }
    shellLink->Release();
    return ok;
}

void removeShortcuts() noexcept
{
    const std::wstring programs = knownFolder(FOLDERID_Programs);
    const std::wstring desktop = knownFolder(FOLDERID_Desktop);
    const wchar_t *names[] = {L"Renderbud", L"Renderbud Editor", L"Renderbud Show",
                              L"Renderbud Drive", L"Renderbud Platformer",
                              L"Renderbud Aim Trainer", L"Renderbud Aim Trainer Test",
                              L"ApexDrive", L"ApexPlatformer", L"ApexAimTrainer"};

    for (const wchar_t *name : names) {
        if (!programs.empty()) {
            const std::wstring dir = programs + L"\\Renderbud";
            DeleteFileW((dir + L"\\" + name + L".lnk").c_str());
            RemoveDirectoryW(dir.c_str());
        }
        if (!desktop.empty()) {
            DeleteFileW((desktop + L"\\" + name + L".lnk").c_str());
        }
    }
}

bool createShortcuts() noexcept
{
    const std::wstring programs = knownFolder(FOLDERID_Programs);
    const std::wstring desktop = knownFolder(FOLDERID_Desktop);
    if (programs.empty() || desktop.empty()) {
        return false;
    }
    const std::wstring menuDir = programs + L"\\Renderbud";
    CreateDirectoryW(menuDir.c_str(), nullptr);

    struct Item {
        const wchar_t *name;
        const wchar_t *exe;
        const wchar_t *description;
    };
    const Item items[] = {
        {L"Renderbud", L"Renderbud.exe", L"Demo scene: live 3D view"},
        {L"Renderbud Editor", L"RenderbudEditor.exe", L"Editor: scene and C++ code, live 3D view"},
        {L"Renderbud Show", L"RenderbudShow.exe", L"Playable showcase: streamed world, hero, physics, audio, net"},
        {L"Renderbud Drive", L"RenderbudDrive.exe", L"3D driving simulator"},
        {L"Renderbud Platformer", L"RenderbudPlatformer.exe", L"2D platformer"},
        {L"Renderbud Aim Trainer", L"RenderbudAimTrainer.exe", L"First-person aim trainer"},
        // Only present on a machine that keeps the personal aimbot test build.
        {L"Renderbud Aim Trainer Test", L"RenderbudAimTrainerTest.exe",
         L"Personal aim trainer test build with aimbot (Ctrl+Maj+A)"},
    };

    for (const Item &item : items) {
        const std::wstring target = gInstallDir + L"\\" + item.exe;
        if (GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES) {
            continue;
        }
        createShortcut(menuDir + L"\\" + item.name + L".lnk", target, gInstallDir, item.description);
        createShortcut(desktop + L"\\" + item.name + L".lnk", target, gInstallDir, item.description);
    }
    return true;
}

// ---------------------------------------------------------------- registry

void writeRegistry() noexcept
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegKey, 0, nullptr, 0, KEY_WRITE, nullptr, &key,
                        nullptr) != ERROR_SUCCESS) {
        return;
    }

    const std::wstring icon = gInstallDir + L"\\RenderbudEditor.exe";
    const std::wstring uninstall = gInstallDir + L"\\Uninstall.exe";

    const auto setString = [key](const wchar_t *name, const std::wstring &value) noexcept {
        RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE *>(value.c_str()),
                       static_cast<DWORD>((value.size() + 1u) * sizeof(wchar_t)));
    };
    const auto setNumber = [key](const wchar_t *name, DWORD value) noexcept {
        RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE *>(&value), sizeof(value));
    };

    setString(L"DisplayName", L"Renderbud");
    setString(L"DisplayVersion", kVersion);
    setString(L"Publisher", L"Renderbud");
    setString(L"InstallLocation", gInstallDir);
    setString(L"DisplayIcon", icon);
    setString(L"UninstallString", L"\"" + uninstall + L"\" --uninstall");
    setNumber(L"NoModify", 1);
    setNumber(L"NoRepair", 1);
    setNumber(L"EstimatedSize", 90000);
    RegCloseKey(key);
}

void removeRegistry() noexcept
{
    RegDeleteTreeW(HKEY_CURRENT_USER, kRegKey);
}

// ------------------------------------------------------------------- install

bool extractPayload() noexcept
{
    std::vector<PayloadFile> files;
    if (!readPayload(files) || files.empty()) {
        return false;
    }
    CreateDirectoryW(gInstallDir.c_str(), nullptr);

    std::vector<lz::u8> buffer;
    const std::size_t total = files.size();
    for (std::size_t i = 0; i < total; ++i) {
        const PayloadFile &file = files[i];
        buffer.resize(file.rawSize > 0 ? file.rawSize : 1u);
        if (!lz::decompress(file.packed, file.packedSize, buffer.data(), buffer.size())) {
            setMessage("corrupted payload");
            return false;
        }
        const std::wstring path = gInstallDir + L"\\" + widen(file.name);
        const std::size_t slash = path.find_last_of(L"\\/");
        if (slash != std::wstring::npos && slash > gInstallDir.size()) {
            CreateDirectoryW(path.substr(0, slash).c_str(), nullptr);
        }
        if (!writeFile(path, buffer.data(), file.rawSize)) {
            setMessage("cannot write the files");
            return false;
        }
        gProgress.store(5 + static_cast<int>(85.0 * static_cast<double>(i + 1) / total));
        if (gSlow) {
            Sleep(350);
        }
    }
    return true;
}

void installWorker() noexcept
{
    // COM belongs to the thread that uses it. This worker creates the .lnk files
    // through IShellLink, so it needs its own apartment: without this call
    // CoCreateInstance fails, every shortcut is skipped, and the install looks
    // finished while the Start menu stays empty.
    const bool comReady = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));

    // Auto-update: the app that started us must exit before its exe is replaced.
    if (gWaitPid != 0) {
        const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, gWaitPid);
        if (process != nullptr) {
            (void)WaitForSingleObject(process, 60000);
            CloseHandle(process);
        }
    }

    gProgress.store(2);
    if (!extractPayload()) {
        if (comReady) {
            CoUninitialize();
        }
        gState.store(2);
        return;
    }

    // The uninstaller is this program, copied beside the games.
    wchar_t self[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH * 2);
    std::vector<lz::u8> selfBytes;
    {
        const HANDLE file = CreateFileW(self, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER size{};
            if (GetFileSizeEx(file, &size)) {
                selfBytes.resize(static_cast<std::size_t>(size.QuadPart));
                DWORD read = 0;
                if (!ReadFile(file, selfBytes.data(), static_cast<DWORD>(selfBytes.size()), &read,
                              nullptr)) {
                    selfBytes.clear();
                } else {
                    selfBytes.resize(read);
                }
            }
            CloseHandle(file);
        }
    }
    if (!selfBytes.empty()) {
        writeFile(gInstallDir + L"\\Uninstall.exe", selfBytes.data(),
                  static_cast<lz::u32>(selfBytes.size()));
    }
    // Drop the exe names of the previous install so one shortcut never keeps
    // pointing at a stale program.
    const wchar_t *legacyExes[] = {L"ApexEditor.exe", L"ApexDrive.exe", L"ApexPlatformer.exe",
                                   L"ApexAimTrainer.exe", L"ApexShowcase.exe"};
    for (const wchar_t *legacy : legacyExes) {
        DeleteFileW((gInstallDir + L"\\" + legacy).c_str());
    }
    gProgress.store(92);

    bool shortcuts = true;
    if (!gNoShortcuts) {
        shortcuts = createShortcuts();
    }
    gProgress.store(96);
    if (!gNoRegistry) {
        writeRegistry();
    }
    gProgress.store(100);
    if (comReady) {
        CoUninitialize();
    }
    if (!shortcuts) {
        setMessage("fichiers installes, raccourcis non crees");
    }
    gState.store(1);
}

// ----------------------------------------------------------------- uninstall

bool removeFiles() noexcept
{
    // Collect first, delete after: deleting the entry the find handle points at
    // makes FindNextFileW skip the one after it, which left a file behind.
    std::vector<std::wstring> files;
    std::vector<std::wstring> folders;
    WIN32_FIND_DATAW data{};
    const std::wstring pattern = gInstallDir + L"\\*";
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) {
        return true;
    }
    do {
        if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0) {
            continue;
        }
        // This uninstaller is still running from that folder: cmd removes it
        // and the folder once this process is gone.
        if (_wcsicmp(data.cFileName, L"Uninstall.exe") == 0) {
            continue;
        }
        const std::wstring path = gInstallDir + L"\\" + data.cFileName;
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            folders.push_back(path);
        } else {
            files.push_back(path);
        }
    } while (FindNextFileW(find, &data) != 0);
    FindClose(find);

    bool blocked = false;
    for (const std::wstring &path : files) {
        // A running program cannot be deleted: report it instead of lying.
        if (!DeleteFileW(path.c_str())) {
            blocked = true;
        }
    }
    for (const std::wstring &folder : folders) {
        WIN32_FIND_DATAW child{};
        HANDLE childFind = FindFirstFileW((folder + L"\\*").c_str(), &child);
        if (childFind != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(child.cFileName, L".") != 0 && wcscmp(child.cFileName, L"..") != 0 &&
                    (child.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                    if (!DeleteFileW((folder + L"\\" + child.cFileName).c_str())) {
                        blocked = true;
                    }
                }
            } while (FindNextFileW(childFind, &child) != 0);
            FindClose(childFind);
        }
        RemoveDirectoryW(folder.c_str());
    }
    return !blocked;
}

void uninstallWorker() noexcept
{
    gProgress.store(5);
    removeShortcuts();
    gProgress.store(35);
    removeRegistry();
    gProgress.store(55);
    if (!removeFiles()) {
        setMessage("close the Renderbud programs, then run the uninstaller again");
        gState.store(2);
        return;
    }
    gProgress.store(90);
    // The running Uninstall.exe still sits in the folder, so the folder cannot
    // go yet: cmd removes it once this process has exited.
    RemoveDirectoryW(gInstallDir.c_str());
    gState.store(1);
}

// Self deletion: cmd waits for this process to exit, then removes the folder.
void scheduleSelfDelete() noexcept
{
    wchar_t command[1024]{};
    // %ls, not %s: in a wide printf %s is a narrow string.
    std::swprintf(command, 1024,
                  L"cmd.exe /c ping -n 3 127.0.0.1 >nul & rmdir /s /q \"%ls\"",
                  gInstallDir.c_str());
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (CreateProcessW(nullptr, command, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                       nullptr, &startup, &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
}

// -------------------------------------------------------------------- window

LRESULT CALLBACK windowProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);

void ensureBackBuffer(HDC dc, int width, int height) noexcept
{
    if (gBackBuffer != nullptr && gBufferWidth == width && gBufferHeight == height) {
        return;
    }
    if (gBackBuffer != nullptr) {
        DeleteObject(gBackBuffer);
    }
    gBackBuffer = CreateCompatibleBitmap(dc, width, height);
    gBufferWidth = width;
    gBufferHeight = height;
}

void drawGradient(HDC dc, int width, int height) noexcept
{
    // Twelve bands instead of one brush per row: the same look, a twelfth of
    // the GDI calls, so the animation keeps its 60 frames per second.
    const int top[3] = {16, 20, 30};
    const int bottom[3] = {30, 44, 70};
    constexpr int kBands = 12;
    for (int band = 0; band < kBands; ++band) {
        const double t = static_cast<double>(band) / static_cast<double>(kBands);
        const int r = static_cast<int>(top[0] + (bottom[0] - top[0]) * t);
        const int g = static_cast<int>(top[1] + (bottom[1] - top[1]) * t);
        const int b = static_cast<int>(top[2] + (bottom[2] - top[2]) * t);
        const HBRUSH brush = CreateSolidBrush(RGB(r, g, b));
        RECT rows{0, band * height / kBands, width, (band + 1) * height / kBands + 1};
        FillRect(dc, &rows, brush);
        DeleteObject(brush);
    }
}

void drawWaves(HDC dc, int width, int anim) noexcept
{
    // Three sine waves scrolling at different speeds: the "engine" animation.
    for (int wave = 0; wave < 3; ++wave) {
        const int baseY = 92 + wave * 10;
        const double phase = static_cast<double>(anim) * (0.045 + 0.02 * wave);
        const double amplitude = 7.0 + 3.0 * wave;
        const COLORREF color = wave == 0   ? RGB(79, 163, 255)
                               : wave == 1 ? RGB(72, 190, 210)
                                           : RGB(120, 235, 160);
        const HPEN pen = CreatePen(PS_SOLID, 2, color);
        const HGDIOBJ oldPen = SelectObject(dc, pen);
        std::vector<POINT> points;
        points.reserve(static_cast<std::size_t>(width / 4 + 2));
        for (int x = 0; x <= width; x += 4) {
            const double y =
                baseY + std::sin(static_cast<double>(x) * 0.011 + phase + wave * 0.8) * amplitude;
            POINT point{x, static_cast<LONG>(y)};
            points.push_back(point);
        }
        Polyline(dc, points.data(), static_cast<int>(points.size()));
        SelectObject(dc, oldPen);
        DeleteObject(pen);
    }
}

void drawBars(HDC dc, int x, int y, int anim) noexcept
{
    // Five small bars bouncing on the spot, the installer's own spinner.
    for (int i = 0; i < 5; ++i) {
        const double phase = static_cast<double>(anim) * 0.16 - i * 0.6;
        const int height = 8 + static_cast<int>((std::sin(phase) * 0.5 + 0.5) * 18.0);
        const HBRUSH brush = CreateSolidBrush(i % 2 == 0 ? RGB(79, 163, 255) : RGB(140, 200, 255));
        RECT bar{x + i * 12, y + (26 - height), x + i * 12 + 8, y + 26};
        FillRect(dc, &bar, brush);
        DeleteObject(brush);
    }
}

void drawProgress(HDC dc, int x, int y, int width, int height, int percent, int anim) noexcept
{
    const HBRUSH track = CreateSolidBrush(RGB(38, 44, 60));
    RECT trackRect{x, y, x + width, y + height};
    FillRect(dc, &trackRect, track);
    DeleteObject(track);

    const int filled = width * (percent < 0 ? 0 : (percent > 100 ? 100 : percent)) / 100;
    if (filled > 0) {
        const HBRUSH fill = CreateSolidBrush(RGB(96, 176, 255));
        RECT fillRect{x, y, x + filled, y + height};
        FillRect(dc, &fillRect, fill);
        DeleteObject(fill);

        // Travelling highlight: a bright band that sweeps across the bar.
        const int shimmer = (anim * 7) % (width + 120) - 60;
        for (int column = 0; column < filled; ++column) {
            const int distance = std::abs(column - shimmer);
            if (distance > 26) {
                continue;
            }
            const int lift = 26 - distance;
            const HBRUSH brush = CreateSolidBrush(RGB(96 + lift * 4, 176 + lift * 3, 255));
            RECT columnRect{x + column, y, x + column + 1, y + height};
            FillRect(dc, &columnRect, brush);
            DeleteObject(brush);
        }
    }
}

const wchar_t *statusText() noexcept
{
    const int state = gState.load();
    if (state == 2) {
        return gUninstall ? L"Echec de la suppression" : L"Echec de l'installation";
    }
    if (state == 1) {
        return gUninstall ? L"Renderbud est desinstalle" : L"Renderbud est installe";
    }
    return gUninstall ? L"Suppression de Renderbud..." : L"Installation de Renderbud...";
}

void paint(HDC target, int width, int height) noexcept
{
    const HDC dc = CreateCompatibleDC(target);
    ensureBackBuffer(target, width, height);
    const HGDIOBJ oldBitmap = SelectObject(dc, gBackBuffer);

    drawGradient(dc, width, height);
    const int anim = static_cast<int>(GetTickCount64() / 16u);
    drawWaves(dc, width, anim);

    SetBkMode(dc, TRANSPARENT);

    // Title.
    HFONT titleFont = CreateFontW(-38, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                                  DEFAULT_PITCH, L"Segoe UI");
    HGDIOBJ oldFont = SelectObject(dc, titleFont);
    SetTextColor(dc, RGB(240, 244, 252));
    RECT titleRect{32, 118, width - 32, 168};
    DrawTextW(dc, L"RENDERBUD", -1, &titleRect, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
    SelectObject(dc, oldFont);
    DeleteObject(titleFont);

    HFONT smallFont = CreateFontW(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                                  DEFAULT_PITCH, L"Segoe UI");
    oldFont = SelectObject(dc, smallFont);
    SetTextColor(dc, RGB(150, 170, 200));
    RECT subRect{34, 162, width - 32, 190};
    std::wstring version = std::wstring(L"Installateur ") + kVersion + L"  |  rendu logiciel, aucune dependance";
    DrawTextW(dc, version.c_str(), -1, &subRect, DT_LEFT | DT_SINGLELINE | DT_VCENTER);

    SetTextColor(dc, gState.load() == 2 ? RGB(255, 140, 140) : RGB(210, 226, 250));
    RECT statusRect{112, 214, width - 32, 240};
    DrawTextW(dc, statusText(), -1, &statusRect, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
    if (gState.load() == 2 && gMessage[0] != '\0') {
        const std::wstring detail = widen(gMessage);
        RECT detailRect{34, 262, width - 32, 286};
        SetTextColor(dc, RGB(255, 170, 170));
        DrawTextW(dc, detail.c_str(), -1, &detailRect, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
    } else {
        std::wstring where = gUninstall ? std::wstring() : (L"Vers " + gInstallDir);
        RECT whereRect{34, 262, width - 32, 286};
        SetTextColor(dc, RGB(130, 150, 180));
        DrawTextW(dc, where.c_str(), -1, &whereRect, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
    }

    drawBars(dc, 36, 206, anim);

    const int percent = gProgress.load();
    drawProgress(dc, 34, 300, width - 130, 16, percent, anim);

    wchar_t label[16]{};
    std::swprintf(label, 16, L"%d%%", percent);
    RECT labelRect{width - 88, 296, width - 34, 322};
    SetTextColor(dc, RGB(230, 238, 250));
    HFONT percentFont = CreateFontW(-20, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                    OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                                    DEFAULT_PITCH, L"Segoe UI");
    HGDIOBJ oldPercent = SelectObject(dc, percentFont);
    DrawTextW(dc, label, -1, &labelRect, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
    SelectObject(dc, oldPercent);
    DeleteObject(percentFont);

    RECT footerRect{34, 336, width - 34, 360};
    SetTextColor(dc, RGB(110, 128, 155));
    DrawTextW(dc, L"Fichiers compresses dans cet executable  |  raccourcis et entree Applications crees",
              -1, &footerRect, DT_LEFT | DT_SINGLELINE | DT_VCENTER);

    SelectObject(dc, oldFont);
    DeleteObject(smallFont);

    BitBlt(target, 0, 0, width, height, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBitmap);
    DeleteDC(dc);
}

void finishAndClose(HWND window) noexcept
{
    const int state = gState.load();
    if (gSlow || state == 2) {
        return; // slow mode waits for a click, so a capture can see it
    }
    if (gDoneTick == 0) {
        gDoneTick = GetTickCount64();
        return;
    }
    if (GetTickCount64() - gDoneTick > 3000) {
        DestroyWindow(window);
    }
}

LRESULT CALLBACK windowProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message) {
    case WM_PAINT: {
        PAINTSTRUCT paintStruct{};
        const HDC dc = BeginPaint(window, &paintStruct);
        RECT client{};
        GetClientRect(window, &client);
        paint(dc, client.right - client.left, client.bottom - client.top);
        EndPaint(window, &paintStruct);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_TIMER:
        InvalidateRect(window, nullptr, FALSE);
        finishAndClose(window);
        return 0;
    case WM_LBUTTONDOWN:
        if (gState.load() != 0 && (gSlow || gState.load() == 2)) {
            DestroyWindow(window);
        }
        return 0;
    case WM_KEYDOWN:
        if (wparam == VK_ESCAPE) {
            DestroyWindow(window);
        }
        return 0;
    case WM_CLOSE:
        // Do not leave a half install behind: the worker owns the files.
        if (gState.load() == 0) {
            return 0;
        }
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        KillTimer(window, kTimerId);
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

int runWindow(HINSTANCE instance) noexcept
{
    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.style = CS_HREDRAW | CS_VREDRAW;
    windowClass.lpfnWndProc = windowProcedure;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hbrBackground = nullptr;
    windowClass.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(2));
    windowClass.hIconSm = LoadIconW(instance, MAKEINTRESOURCEW(2));
    windowClass.lpszClassName = L"RenderbudSetup";
    if (RegisterClassExW(&windowClass) == 0) {
        return 1;
    }

    const wchar_t *title = gUninstall ? L"Renderbud - Desinstallation" : L"Renderbud - Installation";
    RECT rect{0, 0, kWindowWidth, kWindowHeight};
    AdjustWindowRectEx(&rect, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, FALSE, 0);
    gWindow = CreateWindowExW(0, windowClass.lpszClassName, title,
                              WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, CW_USEDEFAULT,
                              CW_USEDEFAULT, rect.right - rect.left, rect.bottom - rect.top,
                              nullptr, nullptr, instance, nullptr);
    if (gWindow == nullptr) {
        return 1;
    }
    SetForegroundWindow(gWindow);
    SetTimer(gWindow, kTimerId, 16, nullptr);

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (gBackBuffer != nullptr) {
        DeleteObject(gBackBuffer);
        gBackBuffer = nullptr;
    }
    return 0;
}

// ---------------------------------------------------------------------- main

bool installSilently() noexcept
{
    installWorker();
    return gState.load() == 1;
}

void launchInstalledApp() noexcept
{
    if (gLaunchExe.empty()) {
        return;
    }
    std::wstring command = L"\"" + gLaunchExe + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                       gInstallDir.c_str(), &startup, &process) != 0) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
}

bool uninstallSilently() noexcept
{
    uninstallWorker();
    if (gState.load() != 1) {
        return false;
    }
    scheduleSelfDelete();
    return true;
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    SetProcessDPIAware();

    int argumentCount = 0;
    LPWSTR *arguments = CommandLineToArgvW(GetCommandLineW(), &argumentCount);
    for (int i = 1; arguments != nullptr && i < argumentCount; ++i) {
        const std::wstring argument = arguments[i];
        if (argument == L"--silent") {
            gSilent = true;
        } else if (argument == L"--uninstall") {
            gUninstall = true;
        } else if (argument.rfind(L"--dir=", 0) == 0) {
            gInstallDir = argument.substr(6);
        } else if (argument.rfind(L"--wait-pid=", 0) == 0) {
            gWaitPid = static_cast<DWORD>(wcstoul(argument.c_str() + 11, nullptr, 10));
        } else if (argument.rfind(L"--launch=", 0) == 0) {
            gLaunchExe = argument.substr(9);
        } else if (argument == L"--no-shortcuts") {
            gNoShortcuts = true;
        } else if (argument == L"--no-registry") {
            gNoRegistry = true;
        }
    }
    if (arguments != nullptr) {
        LocalFree(arguments);
    }
    gSlow = std::getenv("APEX_INSTALL_SLOW") != nullptr;

    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
        CoUninitialize();
    } else {
        gComInitialised = true;
    }

    // Mixed separators (from a script that passes a POSIX path) break the
    // commands the uninstaller runs later: keep one form.
    for (wchar_t &character : gInstallDir) {
        if (character == L'/') {
            character = L'\\';
        }
    }

    if (gInstallDir.empty()) {
        if (gUninstall) {
            gInstallDir = exePath();
        } else {
            const std::wstring local = knownFolder(FOLDERID_LocalAppData);
            gInstallDir = local + L"\\Renderbud";
        }
    }

    int result = 0;
    if (gSilent) {
        const bool ok = gUninstall ? uninstallSilently() : installSilently();
        if (ok && !gUninstall) {
            launchInstalledApp();
        }
        result = ok ? 0 : 1;
    } else {
        std::thread worker([] {
            if (gUninstall) {
                uninstallWorker();
                if (gState.load() == 1) {
                    scheduleSelfDelete();
                }
            } else {
                installWorker();
            }
        });
        result = runWindow(instance);
        worker.join();
    }

    if (gComInitialised) {
        CoUninitialize();
    }
    return result;
}
