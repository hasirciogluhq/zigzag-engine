#pragma once

#include "engine/host/host.hpp"

#include <filesystem>
#include <vector>

namespace zigzag {

// What a game ships with, mounted into files.dll in one fixed order. Each step shadows the ones before it:
//   1. the *.pack files of each folder in packFolders, folder by folder: dir itself, patches/, mods/. In a folder by
//      name, but engine.pack always first
//   2. loose folders: looseFolders, then the lines of the file `assets.mounts` in dir (a debug build has one, written
//      by the xmake rule; a shipped game has none)
// Everything lands above the assets/ folders CHost::start() found from the working directory upward.
struct GameFilesDesc_t {
    std::filesystem::path dir;  // empty: executableDir()
    std::vector<std::filesystem::path> packFolders{"", "patches", "mods"};  // relative to dir, or absolute; may be missing
    std::vector<std::filesystem::path> looseFolders;                         // relative to dir, or absolute
    int priority = 100;  // of the first mount; each later one gets the next number
};

struct GameFiles_t {
    std::vector<std::filesystem::path> mounted;  // lowest priority first
    std::vector<std::filesystem::path> refused;  // damaged or missing (logged): the game decides whether it can go on
};

// Call once after CHost::start(), before anything reads a file. Loads the compression module when there is a pack.
[[nodiscard]] GameFiles_t mountGameFiles(CHost& host, const GameFilesDesc_t& desc = {});

// The folder of the running executable, wherever it was started from. Empty: the system would not say.
[[nodiscard]] std::filesystem::path executableDir();

}  // namespace zigzag
