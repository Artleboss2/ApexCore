// Packer: turns the built programs into the payload the installer carries.
//
//   packer payload.apxb ApexEditor.exe=build/ApexEditor.exe ...
//
// Archive layout (little endian):
//   "APXB", u32 version, u32 fileCount
//   per file: u16 nameLength, name, u32 rawSize, u32 packedSize, packed bytes
//
// One pass, no compression library: see lz.h.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "lz.h"

namespace {

struct Entry {
    std::string name;
    std::vector<lz::u8> raw;
    std::vector<lz::u8> packed;
};

bool readFile(const char *path, std::vector<lz::u8> &out) noexcept
{
    std::FILE *file = std::fopen(path, "rb");
    if (file == nullptr) {
        std::fprintf(stderr, "cannot open %s\n", path);
        return false;
    }
    std::fseek(file, 0, SEEK_END);
    const long size = std::ftell(file);
    std::fseek(file, 0, SEEK_SET);
    if (size < 0) {
        std::fclose(file);
        return false;
    }
    out.resize(static_cast<std::size_t>(size));
    const std::size_t read = out.empty() ? 0 : std::fread(out.data(), 1, out.size(), file);
    std::fclose(file);
    if (read != out.size()) {
        std::fprintf(stderr, "short read on %s\n", path);
        return false;
    }
    return true;
}

void put16(std::vector<lz::u8> &out, lz::u32 v) noexcept
{
    out.push_back(static_cast<lz::u8>(v & 0xFFu));
    out.push_back(static_cast<lz::u8>((v >> 8u) & 0xFFu));
}

void put32(std::vector<lz::u8> &out, lz::u32 v) noexcept
{
    lz::u8 bytes[4];
    lz::write32(bytes, v);
    out.insert(out.end(), bytes, bytes + 4);
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 3) {
        std::fprintf(stderr, "usage: packer out.apxb name=path [name=path ...]\n");
        return 1;
    }

    std::vector<Entry> entries;
    for (int i = 2; i < argc; ++i) {
        const char *item = argv[i];
        const char *equals = std::strchr(item, '=');
        if (equals == nullptr) {
            std::fprintf(stderr, "bad item %s, expected name=path\n", item);
            return 1;
        }
        Entry entry;
        entry.name.assign(item, static_cast<std::size_t>(equals - item));
        if (!readFile(equals + 1, entry.raw)) {
            return 1;
        }
        entry.packed.resize(lz::worstCase(entry.raw.size()));
        const std::size_t packedSize =
            lz::compress(entry.raw.data(), entry.raw.size(), entry.packed.data(), entry.packed.size());
        if (packedSize == 0) {
            std::fprintf(stderr, "compression failed on %s\n", equals + 1);
            return 1;
        }
        entry.packed.resize(packedSize);
        std::printf("%-20s %8zu -> %8zu bytes\n", entry.name.c_str(), entry.raw.size(),
                    entry.packed.size());
        entries.push_back(static_cast<Entry &&>(entry));
    }

    std::vector<lz::u8> archive;
    const lz::u8 magic[4] = {'A', 'P', 'X', 'B'};
    archive.insert(archive.end(), magic, magic + 4);
    put32(archive, 1);
    put32(archive, static_cast<lz::u32>(entries.size()));
    for (const Entry &entry : entries) {
        put16(archive, static_cast<lz::u32>(entry.name.size()));
        archive.insert(archive.end(), entry.name.begin(), entry.name.end());
        put32(archive, static_cast<lz::u32>(entry.raw.size()));
        put32(archive, static_cast<lz::u32>(entry.packed.size()));
        archive.insert(archive.end(), entry.packed.begin(), entry.packed.end());
    }

    std::FILE *file = std::fopen(argv[1], "wb");
    if (file == nullptr) {
        std::fprintf(stderr, "cannot write %s\n", argv[1]);
        return 1;
    }
    const std::size_t written = std::fwrite(archive.data(), 1, archive.size(), file);
    std::fclose(file);
    if (written != archive.size()) {
        std::fprintf(stderr, "short write on %s\n", argv[1]);
        return 1;
    }
    std::printf("payload %s: %zu bytes\n", argv[1], archive.size());
    return 0;
}
