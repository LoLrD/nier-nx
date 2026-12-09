#include "nier_language.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_set>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/system/flags.h>

#include "nier_packaged.h"

REXCVAR_DEFINE_STRING(nier_language_dir, "", "NieR",
                      "Folder with translated game files laid out like the archive and listed in files.txt; the "
                      "texts replace the English ones. Empty: lang/ru next to the executable when the game's "
                      "language is Russian (the menu's or the console's), else the original files");

namespace nier {

namespace {

constexpr uint32_t kXLanguageRussian = 12;

}  // namespace

void SelectLanguagePack() {
  if (packaged::Active()) REXCVAR_SET(nier_language_dir, std::string());
  if (!REXCVAR_GET(nier_language_dir).empty() || rex::system::EffectiveLanguage() != kXLanguageRussian) {
    return;
  }
  const std::filesystem::path dir = packaged::Active() ? std::filesystem::path("romfs:/lang/ru")
                                                        : rex::filesystem::GetExecutableFolder() / "lang" / "ru";
  std::error_code ec;
  if (std::filesystem::exists(dir / "files.txt", ec)) {
    REXCVAR_SET(nier_language_dir, dir.string());
  }
}

std::vector<TranslatedFile> LoadTranslatedFiles(std::span<const CpkFile> toc) {
  const std::string dir = REXCVAR_GET(nier_language_dir);
  std::vector<TranslatedFile> files;
  if (dir.empty()) {
    return files;
  }
  std::ifstream manifest(dir + "/files.txt");
  std::unordered_set<std::string> listed;
  for (std::string line; std::getline(manifest, line);) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    listed.insert(line);
  }
  for (const CpkFile& file : toc) {
    if (!listed.contains(file.path)) {
      continue;
    }
    std::ifstream in(dir + "/" + file.path, std::ios::binary);
    if (!in) {
      continue;
    }
    files.push_back({file.path, {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()}});
  }
  return files;
}

}  // namespace nier
