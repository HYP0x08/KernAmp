// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Andre Zaiats (Zamphenom)
// Copyright (C) 2026 KernAmp contributors (modifications)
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
// (BYOF/BYOR): where to find the DSP segments, the unpacked firmware resources and which rig to
// load. NOT a general JSON library -- reads/writes exactly the known string keys this file uses. If you need
// more fields later, extend this parser deliberately rather than reaching for a JSON dependency
// for what is still a two-field config.
#pragma once
#include <string>

namespace kernamp {

struct Config {
    std::string segDir;      // directory of seg##_<space>_<addr>_<count>w.p24 files
    std::string rigStream;   // rig: a .kipr/.krig file (converted on load, needs fwDir) or a .stream
    std::string model = "MK2";   // Profiler generation the ARM side behaves like: "MK1" / "MK2"
    std::string fwDir;       // the folder kaos_unpack.py wrote from YOUR update file (holds X/):
                             // panel pages, parameter numbering, effect types and LED colours
    std::string uiScale = "auto";   // window size: "auto" (1.3x, shrunk to fit the screen) or a factor ("0.8")
    // SYSTEM > pedal links (a device setting, all instances): 4 digits, WahPedal>Volume, WahPedal>Pitch, MorphPedal>Wah,
    // MorphPedal>Pitch (1 = on); empty = the firmware's defaults (0011). RackEngine::SetPedalLinks
    std::string pedalLinks;
    std::string favouriteRigs;  // rig files the user starred in the Rig Manager view, joined by '|' (RackEngine::SetFavourites)
    std::string irLocations;    // impulse-response folders added to the library view, joined by '|' (2026-12-11)
    std::string libraryColumns; // the library view's visible columns (sort keys joined by ','); empty = the default five
    std::string irSelected;     // the impulse response used as the cabinet by new instances ("" = the Kemper cabinet)
    std::string rigLocations;   // folders the user added to the Rig Manager library, joined by '|' (panel/RigLibrary.h)
};

// Where the config file lives, per platform:
//   Windows: %APPDATA%\KernAmp\config.json
//   macOS:   ~/Library/Application Support/KernAmp/config.json
//   Linux:   $XDG_CONFIG_HOME/kernamp/config.json (or ~/.config/kernamp/config.json)
std::string GetConfigPath();

// The same file under the project's former names, read by LoadConfig when GetConfigPath() has none yet:
// KernAmp (2026-12-07 to 2026-12-09), then Zamphenom (before 2026-12-07).
std::string GetKernAmpConfigPath();
std::string GetLegacyConfigPath();

// Reads whatever keys are present into cfg (leaving fields not found in the file untouched), from GetConfigPath()
// or, if that does not exist, GetKernAmpConfigPath(), then GetLegacyConfigPath().
// Returns false if none of the files exists or can be opened -- not an error for a first run.
bool LoadConfig(Config& cfg);

// Writes cfg as a small JSON object, creating parent directories as needed.
// Returns false on any I/O failure.
bool SaveConfig(const Config& cfg);

} // namespace kernamp
