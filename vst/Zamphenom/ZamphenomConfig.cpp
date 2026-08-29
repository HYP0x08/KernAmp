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

#include "ZamphenomConfig.h"

#include <cstdlib>
#include <fstream>
#include <sstream>

#if defined(_WIN32)
  #include <direct.h>
  #define ZAM_MKDIR(p) _mkdir(p)
  #define ZAM_SEP '\\'
#else
  #include <sys/stat.h>
  #include <sys/types.h>
  #define ZAM_MKDIR(p) mkdir(p, 0755)
  #define ZAM_SEP '/'
#endif

namespace zamphenom {

namespace {

// Create every path component of `dir` that doesn't exist yet. Best-effort: ignores
// "already exists" failures, doesn't treat them as errors.
void MakeDirsRecursive(const std::string& dir)
{
    std::string cur;
    for (size_t i = 0; i < dir.size(); ++i)
    {
        cur += dir[i];
        if (dir[i] == ZAM_SEP || i == dir.size() - 1)
        {
            if (cur.size() > 1)   // skip the bare root ("/" or "C:\")
                ZAM_MKDIR(cur.c_str());
        }
    }
}

std::string JsonEscape(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s)
    {
        switch (c)
        {
            case '\\': out += "\\\\"; break;
            case '"':  out += "\\\""; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:   out += c;      break;
        }
    }
    return out;
}

// Finds "key": "value" and returns the unescaped value, or empty + found=false if the key
// isn't present. Deliberately tolerant of whitespace variations; not a general JSON parser.
std::string FindStringField(const std::string& json, const std::string& key, bool& found)
{
    found = false;
    const std::string needle = "\"" + key + "\"";
    size_t p = json.find(needle);
    if (p == std::string::npos) return {};
    p = json.find(':', p + needle.size());
    if (p == std::string::npos) return {};
    p = json.find('"', p);
    if (p == std::string::npos) return {};
    ++p;

    std::string out;
    while (p < json.size() && json[p] != '"')
    {
        if (json[p] == '\\' && p + 1 < json.size())
        {
            const char esc = json[p + 1];
            switch (esc)
            {
                case '\\': out += '\\'; break;
                case '"':  out += '"';  break;
                case 'n':  out += '\n'; break;
                case 'r':  out += '\r'; break;
                case 't':  out += '\t'; break;
                default:   out += esc;  break;
            }
            p += 2;
        }
        else
        {
            out += json[p];
            ++p;
        }
    }
    found = true;
    return out;
}

} // namespace

std::string GetConfigPath()
{
#if defined(_WIN32)
    const char* appData = std::getenv("APPDATA");
    std::string base = appData ? appData : ".";
    return base + "\\Zamphenom\\config.json";
#elif defined(__APPLE__)
    const char* home = std::getenv("HOME");
    std::string base = home ? home : ".";
    return base + "/Library/Application Support/Zamphenom/config.json";
#else
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"))
        return std::string(xdg) + "/zamphenom/config.json";
    const char* home = std::getenv("HOME");
    std::string base = home ? home : ".";
    return base + "/.config/zamphenom/config.json";
#endif
}

bool LoadConfig(Config& cfg)
{
    std::ifstream f(GetConfigPath(), std::ios::binary);
    if (!f) return false;

    std::ostringstream ss;
    ss << f.rdbuf();
    const std::string json = ss.str();

    bool found = false;
    std::string v = FindStringField(json, "segDir", found);
    if (found) cfg.segDir = v;
    v = FindStringField(json, "rigStream", found);
    if (found) cfg.rigStream = v;
    return true;
}

bool SaveConfig(const Config& cfg)
{
    const std::string path = GetConfigPath();
    const size_t sep = path.find_last_of("\\/");
    if (sep != std::string::npos)
        MakeDirsRecursive(path.substr(0, sep));

    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;

    f << "{\n"
      << "  \"segDir\": \"" << JsonEscape(cfg.segDir) << "\",\n"
      << "  \"rigStream\": \"" << JsonEscape(cfg.rigStream) << "\"\n"
      << "}\n";
    return f.good();
}

} // namespace zamphenom
