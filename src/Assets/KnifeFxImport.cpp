#include "KnifeFxImport.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace KnifeFxImport {
namespace fs = std::filesystem;

const char* LibraryFile(Library lib) {
    switch (lib) {
    case Library::DecalLarge: return "decals_large.kfx";
    case Library::DecalSmall: return "decals_small.kfx";
    case Library::Sprite: return "sprites.kfx";
    default: return "";
    }
}

int LibraryLayerSize(Library lib) { return lib == Library::DecalLarge ? 2048 : 1024; }

std::size_t LayerBytes(int size, int mips) {
    std::size_t bytes = 0;
    for (int m = 0; m < mips; ++m) {
        const int s = std::max(4, size >> m);
        bytes += (std::size_t)(s / 4) * (s / 4) * 16;
    }
    return bytes;
}

bool ReadLibrary(const std::string& path, LibraryData& lib, std::string* error) {
    auto fail = [&](const std::string& m) { if (error) *error = m; return false; };
    std::ifstream f(fs::u8path(path), std::ios::binary);
    if (!f) return fail("cannot open");
    f.read(reinterpret_cast<char*>(&lib.Header), sizeof(FileHeader));
    const FileHeader& h = lib.Header;
    if (!f || h.Magic != kMagic) return fail("not a .kfx file");
    if (h.Version != kVersion) return fail("version " + std::to_string(h.Version) + " (expected " + std::to_string(kVersion) + ")");
    if (h.Size < 4 || h.Size > 4096 || h.Mips < 1 || h.Mips > 13 || h.EntryCount > 4096 || h.ColorLayers > 256 || h.NormalLayers > 256)
        return fail("corrupt header");
    lib.Entries.resize(h.EntryCount);
    f.read(reinterpret_cast<char*>(lib.Entries.data()), (std::streamsize)(lib.Entries.size() * sizeof(FileEntry)));
    const std::size_t layer = LayerBytes((int)h.Size, (int)h.Mips);
    lib.Color.resize(layer * h.ColorLayers);
    lib.Normal.resize(layer * h.NormalLayers);
    f.read(reinterpret_cast<char*>(lib.Color.data()), (std::streamsize)lib.Color.size());
    f.read(reinterpret_cast<char*>(lib.Normal.data()), (std::streamsize)lib.Normal.size());
    if (!f) return fail("truncated");
    for (FileEntry& e : lib.Entries) {
        e.Name[sizeof(e.Name) - 1] = 0;
        if (e.ColorLayer < 0 || e.ColorLayer >= (int)h.ColorLayers || e.NormalLayer >= (int)h.NormalLayers || e.Cols < 1 || e.Rows < 1 ||
            e.Frames < 1 || e.Frames > e.Cols * e.Rows)
            return fail(std::string("bad entry '") + e.Name + "'");
    }
    return true;
}

} // namespace KnifeFxImport
