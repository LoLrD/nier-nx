#include "nier_packaged.h"

#include <rex/platform.h>

#if REX_PLATFORM_SWITCH

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <sys/stat.h>

#include <rex/cvar.h>
#include <rex/logging.h>

REXCVAR_DECLARE(bool, vfs_index);
REXCVAR_DECLARE(std::string, renut_glsl_package);
REXCVAR_DECLARE(std::string, renut_dlc_folder);

extern "C" {
uint32_t romfsMountFromCurrentProcess(const char* name);
uint32_t romfsUnmount(const char* name);
}

namespace {

constexpr char kMarker[] = "romfs:/nier-nx-package.txt";
constexpr char kDataDir[] = "sdmc:/switch/nier-nx";
const char* const kSeeds[] = {"deko3d_shaders.bin", "pipeline_list.bin"};

bool g_active = false;
constexpr char g_anchor[] = "sdmc:/switch/nier-nx/nier-nx-nsp.txt";

std::string ReadAll(const char* path) {
  std::string text;
  if (std::FILE* f = std::fopen(path, "rb")) {
    char buffer[4096];
    for (size_t n; (n = std::fread(buffer, 1, sizeof(buffer), f)) > 0;) text.append(buffer, n);
    std::fclose(f);
  }
  return text;
}

bool WriteAll(const char* path, const std::string& text) {
  std::FILE* f = std::fopen(path, "wb");
  if (!f) return false;
  const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
  return std::fclose(f) == 0 && ok;
}

bool Copy(const std::string& from, const std::string& to) {
  std::FILE* in = std::fopen(from.c_str(), "rb");
  if (!in) return false;
  const std::string temporary = to + ".tmp";
  std::FILE* out = std::fopen(temporary.c_str(), "wb");
  if (!out) {
    std::fclose(in);
    return false;
  }
  std::vector<char> buffer(1 << 20);
  bool ok = true;
  for (size_t n; ok && (n = std::fread(buffer.data(), 1, buffer.size(), in)) > 0;) {
    ok = std::fwrite(buffer.data(), 1, n, out) == n;
  }
  std::fclose(in);
  ok = std::fclose(out) == 0 && ok;
  if (ok) {
    std::remove(to.c_str());
    ok = std::rename(temporary.c_str(), to.c_str()) == 0;
  } else {
    std::remove(temporary.c_str());
  }
  return ok;
}

}  // namespace

extern "C" void userAppInit(void) {
  if (romfsMountFromCurrentProcess("romfs") != 0) return;
  struct stat st;
  if (stat(kMarker, &st) != 0) {
    romfsUnmount("romfs");
    return;
  }
  mkdir("sdmc:/switch", 0777);
  mkdir(kDataDir, 0777);
  if (stat(g_anchor, &st) != 0) WriteAll(g_anchor, "");
  g_active = true;
}

namespace nier::packaged {

bool Active() { return g_active; }

void ConfigurePaths(rex::PathConfig& paths) {
  if (!g_active) return;
  paths.game_data_root = "romfs:/game_root";
  REXCVAR_SET(vfs_index, false);
  struct stat st;
  const std::string dev_package = std::string(kDataDir) + "/deko3d_glsl_dev.bin";
  REXCVAR_SET(renut_glsl_package,
              stat(dev_package.c_str(), &st) == 0 ? dev_package : std::string("romfs:/deko3d_glsl.bin"));
  if (stat("romfs:/dlc", &st) == 0) REXCVAR_SET(renut_dlc_folder, std::string("romfs:/dlc"));
  const std::string package = ReadAll(kMarker);
  const bool reseed = ReadAll(g_anchor) != package;
  int copied = 0;
  for (const char* name : kSeeds) {
    const std::string to = std::string(kDataDir) + "/" + name;
    if ((reseed || stat(to.c_str(), &st) != 0) && Copy(std::string("romfs:/") + name, to)) ++copied;
  }
  if (reseed) {
    std::remove((std::string(kDataDir) + "/deko3d_shaders.bin.idx").c_str());
    WriteAll(g_anchor, package);
  }
  REXLOG_INFO("[package] installed NSP: game data from romfs:/, writable folder {}; {} shader file(s) copied to it{}",
              kDataDir, copied, reseed ? " (a new package)" : "");
}

}  // namespace nier::packaged

#else

namespace nier::packaged {

bool Active() { return false; }
void ConfigurePaths(rex::PathConfig&) {}

}  // namespace nier::packaged

#endif
