// The library view's file operations (RackEngine::RenameRigFile / EditRigFileInfo / CopyRigFile / TrashRigFile /
// NewRigFolder / favourites). Synthetic rig files in a temp folder, no firmware: nothing here starts a DSP.
#include "panel/Kipr.h"
#include "panel/RackEngine.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace kernamp;
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static void ev(Bytes& t, const Bytes& p) { t.push_back(0); t.push_back(0xF0); t.push_back((uint8_t)p.size()); t.insert(t.end(), p.begin(), p.end()); }
static Bytes str(int id, const std::string& s) {
  Bytes p = {0x00, 0x20, 0x33, 0x02, 0x7F, 0x03, 0, (uint8_t)(id >> 7), (uint8_t)(id & 0x7F)};
  p.insert(p.end(), s.begin(), s.end()); p.push_back(0); p.push_back(0xF7);
  return p;
}
static Bytes params(int id, int v) {
  return {0x00, 0x20, 0x33, 0x02, 0x7F, 0x02, (uint8_t)(id >> 14), (uint8_t)((id >> 7) & 0x7F), (uint8_t)(id & 0x7F), (uint8_t)(v >> 7), (uint8_t)(v & 0x7F), 0xF7};
}
static Bytes makeRig(const std::string& name, const std::string& author, bool withComment) {
  Bytes t;
  ev(t, str(1, name)); ev(t, str(2, author));
  if (withComment) ev(t, str(4, "a comment"));
  ev(t, params(1280, 5));
  Bytes f = {'K', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, 0, 1, 0, 96, 'K', 'T', 'r', 'k'};
  const uint32_t L = (uint32_t)t.size();
  f.push_back((uint8_t)(L >> 24)); f.push_back((uint8_t)(L >> 16)); f.push_back((uint8_t)(L >> 8)); f.push_back((uint8_t)L);
  f.insert(f.end(), t.begin(), t.end());
  return f;
}
static void put(const fs::path& p, const Bytes& b) { std::ofstream o(p, std::ios::binary); o.write((const char*)b.data(), (std::streamsize)b.size()); }
static Bytes get(const fs::path& p) { std::ifstream f(p, std::ios::binary); return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()); }
static std::string tag(const fs::path& p, int id) {
  KiprRig r; std::string e;
  return ParseKipr(get(p), r, e) && r.strings.count(id) ? r.strings[id] : std::string("<none>");
}

int main() {
  const fs::path root = fs::temp_directory_path() / ("rig_files_test_" + std::to_string(std::rand()));
  fs::remove_all(root);
  fs::create_directories(root / "A");
  fs::create_directories(root / "B");
  RackEngine eng;
  std::string favSaved;
  eng.SetFavourites("", [&](const std::string& s) { favSaved = s; });

  const std::string a = (root / "A" / "Crunch.kipr").string();
  put(a, makeRig("Crunch", "Me", true));

  // favourites: toggle, saved list, survives a reload of the list
  CHECK(!eng.IsFavourite(a));
  eng.ToggleFavourite(a);
  CHECK(eng.IsFavourite(a) && favSaved == a);
  eng.SetFavourites(favSaved, [&](const std::string& s) { favSaved = s; });
  CHECK(eng.IsFavourite(a));
  eng.ToggleFavourite(a);
  CHECK(!eng.IsFavourite(a));
  eng.ToggleFavourite(a);

  // edit tags: name / author / comment, the file name stays, the old file is in Trash
  auto r = eng.EditRigFileInfo(a, "Crunch 2", "Dave", "new comment");
  CHECK(r.ok && r.path == a);
  CHECK(tag(a, 1) == "Crunch 2" && tag(a, 2) == "Dave" && tag(a, 4) == "new comment");
  CHECK(fs::exists(root / "A" / "Trash") && std::distance(fs::directory_iterator(root / "A" / "Trash"), fs::directory_iterator()) == 1);
  r = eng.EditRigFileInfo(a, "Crunch 2", "Dave", "new comment");   // nothing changed: no new backup
  CHECK(r.ok && std::distance(fs::directory_iterator(root / "A" / "Trash"), fs::directory_iterator()) == 1);
  const std::string nc = (root / "A" / "NoComment.kipr").string();
  put(nc, makeRig("NoComment", "X", false));
  r = eng.EditRigFileInfo(nc, "NoComment", "X", "added");   // a tag the file lacks cannot be added
  CHECK(!r.ok && !r.error.empty() && tag(nc, 4) == "<none>");

  // rename: tag and file name, favourite follows, a taken name gets a number
  r = eng.RenameRigFile(a, "Brown Sound");
  CHECK(r.ok && r.path == (root / "A" / "Brown Sound.kipr").string());
  CHECK(!fs::exists(a) && fs::exists(r.path) && tag(r.path, 1) == "Brown Sound");
  CHECK(eng.IsFavourite(r.path) && !eng.IsFavourite(a) && favSaved == r.path);
  const std::string b = (root / "A" / "Other.kipr").string();
  put(b, makeRig("Other", "Y", true));
  auto r2 = eng.RenameRigFile(b, "Brown Sound");
  CHECK(r2.ok && r2.path == (root / "A" / "Brown Sound 2.kipr").string() && fs::exists(r.path));
  CHECK(!eng.RenameRigFile(b, "").ok);

  // copy and move to another folder
  const std::string bs = r.path;
  auto c = eng.CopyRigFile(bs, (root / "B").string(), false);
  CHECK(c.ok && fs::exists(bs) && fs::exists(c.path) && get(c.path) == get(bs));
  auto c2 = eng.CopyRigFile(bs, (root / "B").string(), false);   // same name again: numbered
  CHECK(c2.ok && c2.path != c.path && fs::exists(c2.path));
  auto m = eng.CopyRigFile(r2.path, (root / "B").string(), true);
  CHECK(m.ok && !fs::exists(r2.path) && fs::exists(m.path));
  CHECK(eng.CopyRigFile(bs, (root / "A").string(), true).path == bs);   // moving into its own folder: unchanged
  put((root / "B" / "notes.txt").string(), Bytes{'h', 'i'});
  CHECK(!eng.CopyRigFile((root / "B" / "notes.txt").string(), (root / "A").string(), false).ok);   // not a rig

  // trash: gone from the folder, present in its Trash, favourite dropped
  auto t = eng.TrashRigFile(bs);
  CHECK(t.ok && !fs::exists(bs) && fs::exists(t.path) && t.path.find("/Trash/") != std::string::npos);
  CHECK(!eng.IsFavourite(bs) && favSaved.empty());
  CHECK(!eng.TrashRigFile(bs).ok);

  // new folder
  auto n = eng.NewRigFolder(root.string(), "My: Rigs?");
  CHECK(n.ok && fs::is_directory(n.path) && n.path.find(':') == std::string::npos && n.path.find('?') == std::string::npos);
  CHECK(!eng.NewRigFolder(root.string(), "My: Rigs?").ok);   // exists

  fs::remove_all(root);
  if (g_fail) { std::printf("rig_files_test: %d FAILED\n", g_fail); return 1; }
  std::printf("rig_files_test: all passed\n");
  return 0;
}
