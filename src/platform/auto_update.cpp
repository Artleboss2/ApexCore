#include "platform/auto_update.h"

#ifdef _WIN32

#include <windows.h>
#include <winhttp.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace apex::update {

namespace {

constexpr const wchar_t *kDefaultBase =
    L"https://github.com/Artleboss2/Renderbud/releases/latest/download";

std::wstring widenAscii(const std::string &text) noexcept
{
    std::wstring out;
    out.reserve(text.size());
    for (char c : text) {
        out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
    }
    return out;
}

std::wstring modulePath() noexcept
{
    wchar_t path[MAX_PATH * 2]{};
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH * 2);
    return std::wstring(path, length);
}

std::wstring directoryOf(const std::wstring &path) noexcept
{
    const std::size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

bool readVersion(const std::wstring &path, std::string &out) noexcept
{
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    char buffer[128]{};
    DWORD read = 0;
    const bool ok = ReadFile(file, buffer, sizeof(buffer) - 1, &read, nullptr) != 0;
    CloseHandle(file);
    if (!ok) {
        return false;
    }
    out.assign(buffer, read);
    while (!out.empty() &&
           (out.back() == '\n' || out.back() == '\r' || out.back() == ' ' || out.back() == '\t')) {
        out.pop_back();
    }
    return !out.empty();
}

bool download(const std::wstring &url, std::vector<unsigned char> &out,
              std::size_t maxBytes) noexcept
{
    const bool secure = url.rfind(L"https://", 0) == 0;
    URL_COMPONENTSW parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &parts)) {
        return false;
    }
    std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.lpszExtraInfo != nullptr && parts.dwExtraInfoLength > 0) {
        path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    }
    HINTERNET session = WinHttpOpen(L"Renderbud/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == nullptr) {
        return false;
    }
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    (void)WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));
    int timeout = 2000;
    (void)WinHttpSetOption(session, WINHTTP_OPTION_CONNECT_TIMEOUT, &timeout, sizeof(timeout));
    (void)WinHttpSetOption(session, WINHTTP_OPTION_SEND_TIMEOUT, &timeout, sizeof(timeout));
    (void)WinHttpSetOption(session, WINHTTP_OPTION_RECEIVE_TIMEOUT, &timeout, sizeof(timeout));

    bool ok = false;
    HINTERNET connect = WinHttpConnect(session, host.c_str(), parts.nPort, 0);
    if (connect != nullptr) {
        HINTERNET request = WinHttpOpenRequest(connect, L"GET", path.c_str(), nullptr,
                                               WINHTTP_NO_REFERER,
                                               WINHTTP_DEFAULT_ACCEPT_TYPES,
                                               secure ? WINHTTP_FLAG_SECURE : 0);
        if (request != nullptr &&
            WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                               WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(request, nullptr)) {
            DWORD status = 0;
            DWORD statusSize = sizeof(status);
            if (WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                                    WINHTTP_NO_HEADER_INDEX) &&
                status == 200) {
                out.clear();
                ok = true;
                for (;;) {
                    DWORD read = 0;
                    unsigned char chunk[8192];
                    if (!WinHttpReadData(request, chunk, sizeof(chunk), &read)) {
                        ok = false;
                        break;
                    }
                    if (read == 0) {
                        break;
                    }
                    if (out.size() + static_cast<std::size_t>(read) > maxBytes) {
                        ok = false;
                        break;
                    }
                    out.insert(out.end(), chunk, chunk + read);
                }
            }
        }
        if (request != nullptr) {
            WinHttpCloseHandle(request);
        }
        WinHttpCloseHandle(connect);
    }
    WinHttpCloseHandle(session);
    return ok && !out.empty();
}

bool saveFile(const std::wstring &path, const std::vector<unsigned char> &data) noexcept
{
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const bool ok = WriteFile(file, data.data(), static_cast<DWORD>(data.size()), &written,
                              nullptr) != 0 &&
                    written == data.size();
    CloseHandle(file);
    return ok;
}

std::wstring safeName(const std::string &version) noexcept
{
    std::wstring out;
    for (char c : version) {
        if (out.size() >= 12u) {
            break;
        }
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
        out.push_back(ok ? static_cast<wchar_t>(c) : L'_');
    }
    return out.empty() ? std::wstring(L"latest") : out;
}

} // namespace

bool checkAndRelaunch() noexcept
{
    if (const char *disabled = std::getenv("APEX_NO_UPDATE");
        disabled != nullptr && disabled[0] != '\0' && disabled[0] != '0') {
        return false;
    }
    const std::wstring exe = modulePath();
    const std::wstring dir = directoryOf(exe);
    if (dir.empty()) {
        return false;
    }
    std::string localVersion;
    if (!readVersion(dir + L"\\version.txt", localVersion)) {
        return false; // development build
    }

    std::wstring base = kDefaultBase;
    if (const char *overrideBase = std::getenv("APEX_UPDATE_BASE");
        overrideBase != nullptr && overrideBase[0] != '\0') {
        base = widenAscii(overrideBase);
    }
    while (!base.empty() && base.back() == L'/') {
        base.pop_back();
    }

    std::vector<unsigned char> remoteData;
    if (!download(base + L"/version.txt", remoteData, 256u)) {
        return false;
    }
    const std::string remoteVersion(reinterpret_cast<const char *>(remoteData.data()),
                                    remoteData.size());
    std::string trimmed = remoteVersion;
    while (!trimmed.empty() &&
           (trimmed.back() == '\n' || trimmed.back() == '\r' || trimmed.back() == ' ')) {
        trimmed.pop_back();
    }
    if (trimmed.empty() || trimmed == localVersion) {
        return false;
    }

    std::vector<unsigned char> setup;
    if (!download(base + L"/Renderbud-Setup.exe", setup, 96u * 1024u * 1024u)) {
        return false;
    }
    wchar_t tempDir[MAX_PATH + 1]{};
    const DWORD tempLength = GetTempPathW(MAX_PATH, tempDir);
    if (tempLength == 0 || tempLength > MAX_PATH) {
        return false;
    }
    const std::wstring setupPath = std::wstring(tempDir) + L"Renderbud-Setup-" +
                                   safeName(trimmed) + L"-" +
                                   std::to_wstring(GetCurrentProcessId()) + L".exe";
    if (!saveFile(setupPath, setup)) {
        return false;
    }

    const std::wstring command = L"\"" + setupPath + L"\" --silent --wait-pid=" +
                                 std::to_wstring(GetCurrentProcessId()) + L" --dir=\"" +
                                 dir + L"\" --launch=\"" + exe + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (CreateProcessW(setupPath.c_str(), const_cast<wchar_t *>(command.c_str()), nullptr,
                       nullptr, FALSE, 0, nullptr, dir.c_str(), &startup, &process) == 0) {
        DeleteFileW(setupPath.c_str());
        return false;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    std::printf("[update] version %s -> %s : mise a jour lancee\n", localVersion.c_str(),
                trimmed.c_str());
    return true;
}

} // namespace apex::update

#else

namespace apex::update {

bool checkAndRelaunch() noexcept
{
    return false;
}

} // namespace apex::update

#endif
