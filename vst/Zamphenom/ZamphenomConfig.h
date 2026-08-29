// Zamphenom -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Andre Zaiats
//
// This program is free software: you can redistribute it and/or modify it under
// the terms of the GNU General Public License as published by the Free Software
// Foundation, either version 3 of the License, or (at your option) any later
// version.
//
// This program is distributed in the hope that it will be useful, but WITHOUT
// ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
// FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along with
// this program. If not, see <https://www.gnu.org/licenses/>.

// Minimal, dependency-free persistence for the two paths this plugin needs from the user
// (BYOF/BYOR): where to find the DSP segments and which rig stream to load. NOT a general
// JSON library -- reads/writes exactly the two known string keys this file uses. If you need
// more fields later, extend this parser deliberately rather than reaching for a JSON dependency
// for what is still a two-field config.
#pragma once
#include <string>

namespace zamphenom {

struct Config {
    std::string segDir;      // directory of seg##_<space>_<addr>_<count>w.p24 files
    std::string rigStream;   // path to a .stream file (see tools/kipr2stream.py)
};

// Where the config file lives, per platform:
//   Windows: %APPDATA%\Zamphenom\config.json
//   macOS:   ~/Library/Application Support/Zamphenom/config.json
//   Linux:   $XDG_CONFIG_HOME/zamphenom/config.json (or ~/.config/zamphenom/config.json)
std::string GetConfigPath();

// Reads whatever keys are present into cfg (leaving fields not found in the file untouched).
// Returns false if the file doesn't exist or can't be opened -- not an error for a first run.
bool LoadConfig(Config& cfg);

// Writes cfg as a small JSON object, creating parent directories as needed.
// Returns false on any I/O failure.
bool SaveConfig(const Config& cfg);

} // namespace zamphenom
