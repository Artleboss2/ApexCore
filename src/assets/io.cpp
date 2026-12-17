#include "assets/io.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#endif

namespace apex::assets {

namespace {

std::string normalizeSlashes(const char *path) noexcept
{
    std::string out = path != nullptr ? path : "";
    for (char &c : out) {
        if (c == '\\') {
            c = '/';
        }
    }
    return out;
}

bool isAbsolutePath(const std::string &path) noexcept
{
    if (path.empty()) {
        return false;
    }
    if (path[0] == '/' || path[0] == '\\') {
        return true;
    }
    return path.size() >= 2u && path[1] == ':';
}

} // namespace

bool readFile(const char *path, std::vector<u8> &out, AssetError *error) noexcept
{
    clearAssetError(error);
    if (path == nullptr) {
        setAssetError(error, AssetErrorCode::InvalidArgument, "", "no file path");
        return false;
    }
    std::FILE *file = std::fopen(path, "rb");
    if (file == nullptr) {
        setAssetError(error, AssetErrorCode::Io, path, "cannot open file");
        return false;
    }
    if (std::fseek(file, 0, SEEK_END) != 0) {
        std::fclose(file);
        setAssetError(error, AssetErrorCode::Io, path, "cannot seek file");
        return false;
    }
    const long length = std::ftell(file);
    if (length < 0) {
        std::fclose(file);
        setAssetError(error, AssetErrorCode::Io, path, "cannot read file size");
        return false;
    }
    std::rewind(file);
    out.resize(static_cast<usize>(length));
    if (length > 0) {
        const usize read = std::fread(out.data(), 1, out.size(), file);
        if (read != out.size()) {
            std::fclose(file);
            setAssetError(error, AssetErrorCode::Io, path, "short read");
            return false;
        }
    }
    std::fclose(file);
    return true;
}

bool writeFile(const char *path, const u8 *data, usize size, AssetError *error) noexcept
{
    clearAssetError(error);
    if (path == nullptr) {
        setAssetError(error, AssetErrorCode::InvalidArgument, "", "no file path");
        return false;
    }
    std::FILE *file = std::fopen(path, "wb");
    if (file == nullptr) {
        setAssetError(error, AssetErrorCode::Io, path, "cannot open file for writing");
        return false;
    }
    bool ok = true;
    if (size > 0) {
        ok = data != nullptr && std::fwrite(data, 1, size, file) == size;
    }
    if (std::fclose(file) != 0) {
        ok = false;
    }
    if (!ok) {
        setAssetError(error, AssetErrorCode::Io, path, "write failed");
    }
    return ok;
}

bool fileExists(const char *path) noexcept
{
    if (path == nullptr) {
        return false;
    }
    std::FILE *file = std::fopen(path, "rb");
    if (file == nullptr) {
        return false;
    }
    std::fclose(file);
    return true;
}

bool directoryExists(const char *path) noexcept
{
    if (path == nullptr) {
        return false;
    }
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat info {};
    return stat(path, &info) == 0 && S_ISDIR(info.st_mode);
#endif
}

u64 hashBytes(const u8 *data, usize size) noexcept
{
    u64 hash = 1469598103934665603ull;
    if (data != nullptr) {
        for (usize i = 0; i < size; ++i) {
            hash ^= static_cast<u64>(data[i]);
            hash *= 1099511628211ull;
        }
    }
    return hash;
}

u64 hashFile(const char *path) noexcept
{
    std::vector<u8> data;
    if (!readFile(path, data, nullptr)) {
        return 0;
    }
    return hashBytes(data.data(), data.size());
}

std::string directoryOf(const char *path)
{
    const std::string p = normalizeSlashes(path);
    const std::size_t slash = p.find_last_of('/');
    if (slash == std::string::npos) {
        return ".";
    }
    if (slash == 0) {
        return "/";
    }
    return p.substr(0, slash);
}

std::string joinPath(const char *dir, const char *relative)
{
    const std::string rel = normalizeSlashes(relative);
    if (rel.empty()) {
        return normalizeSlashes(dir);
    }
    if (isAbsolutePath(rel)) {
        return rel;
    }
    const std::string base = normalizeSlashes(dir);
    if (base.empty() || base == ".") {
        return rel;
    }
    if (base.back() == '/') {
        return base + rel;
    }
    return base + "/" + rel;
}

std::string replaceExtension(const char *path, const char *newExtension)
{
    const std::string p = normalizeSlashes(path);
    const std::size_t slash = p.find_last_of('/');
    const std::size_t dot = p.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) {
        return p + (newExtension != nullptr ? newExtension : "");
    }
    return p.substr(0, dot) + (newExtension != nullptr ? newExtension : "");
}

std::string relativePath(const char *base, const char *path)
{
    const std::string b = normalizeSlashes(base);
    const std::string p = normalizeSlashes(path);
    if (b.empty() || b == ".") {
        return p;
    }
    std::string prefix = b;
    if (prefix.back() != '/') {
        prefix.push_back('/');
    }
    if (p.size() > prefix.size() && p.compare(0, prefix.size(), prefix) == 0) {
        return p.substr(prefix.size());
    }
    return p;
}

std::string lowerExtension(const char *path)
{
    const std::string p = normalizeSlashes(path);
    const std::size_t slash = p.find_last_of('/');
    const std::size_t dot = p.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) {
        return "";
    }
    std::string ext = p.substr(dot);
    for (char &c : ext) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return ext;
}

bool makeDirectories(const char *path) noexcept
{
    if (path == nullptr || path[0] == '\0') {
        return true;
    }
    std::string p = normalizeSlashes(path);
    if (p == "." || p == "/") {
        return true;
    }
    for (std::size_t i = 1; i <= p.size(); ++i) {
        if (i != p.size() && p[i] != '/') {
            continue;
        }
        std::string part = p.substr(0, i);
        if (part.empty() || part == "." || part == "/") {
            continue;
        }
        if (part.size() == 2u && part[1] == ':') {
            continue;
        }
#ifdef _WIN32
        (void)_mkdir(part.c_str());
#else
        (void)mkdir(part.c_str(), 0777);
#endif
    }
    return true;
}

bool listFilesRecursive(const char *dir, std::vector<std::string> &out) noexcept
{
    if (dir == nullptr) {
        return false;
    }
    const std::string base = normalizeSlashes(dir);
#ifdef _WIN32
    WIN32_FIND_DATAA data{};
    const std::string pattern = base + "/*";
    HANDLE handle = FindFirstFileA(pattern.c_str(), &data);
    if (handle == INVALID_HANDLE_VALUE) {
        return false;
    }
    do {
        const char *name = data.cFileName;
        if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) {
            continue;
        }
        const std::string full = base + "/" + name;
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            (void)listFilesRecursive(full.c_str(), out);
        } else {
            out.push_back(full);
        }
    } while (FindNextFileA(handle, &data) != 0);
    FindClose(handle);
#else
    DIR *handle = opendir(base.c_str());
    if (handle == nullptr) {
        return false;
    }
    while (dirent *entry = readdir(handle)) {
        const char *name = entry->d_name;
        if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) {
            continue;
        }
        const std::string full = base + "/" + name;
        struct stat info {};
        if (stat(full.c_str(), &info) != 0) {
            continue;
        }
        if (S_ISDIR(info.st_mode)) {
            (void)listFilesRecursive(full.c_str(), out);
        } else {
            out.push_back(full);
        }
    }
    closedir(handle);
#endif
    std::sort(out.begin(), out.end());
    return true;
}

bool isKnownSourceExtension(const char *path) noexcept
{
    const std::string ext = lowerExtension(path);
    return ext == ".png" || ext == ".tga" || ext == ".qoi" || ext == ".wav" ||
           ext == ".gltf" || ext == ".glb";
}

} // namespace apex::assets
