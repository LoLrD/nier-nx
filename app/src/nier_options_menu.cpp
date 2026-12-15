#include "nier_options_menu.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/input/input.h>
#include <rex/input/input_system.h>
#include <rex/logging.h>
#include <rex/ppc.h>
#include <rex/system/flags.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>

void BlurSetFrameCapLive(int fps);

namespace renut::gpu {
bool ConsoleDocked();
}

REXCVAR_DEFINE_STRING(frame_cap_handheld, "30", "NieR",
                      "Frame rate cap in handheld mode: \"30\" or \"Off\" (up to the screen's refresh rate)")
    .allowed({"30", "Off"});
REXCVAR_DEFINE_STRING(frame_cap_docked, "30", "NieR",
                      "Frame rate cap when docked: \"30\" or \"Off\" (up to the screen's refresh rate)")
    .allowed({"30", "Off"});

namespace blur {
std::atomic<bool> g_renut_game_menu_open{false};
}

REX_EXTERN(__imp__sub_82419518);
REX_EXTERN(__imp__sub_823CB8C8);
REX_EXTERN(__imp__sub_8241A188);
REX_EXTERN(__imp__sub_82416C20);
REX_EXTERN(__imp__sub_825EEEA8);
REX_EXTERN(__imp__sub_8241B908);
REX_EXTERN(__imp__sub_824197A8);

namespace {

constexpr uint32_t kOffMenuType = 3552, kOffState = 3556;
constexpr uint32_t kOffScroll = 3564, kOffSelected = 3568, kOffItems = 3580, kOffCount = 5260;
constexpr uint32_t kOffBScroll = 3572, kOffBSelected = 3576, kOffBItems = 3916, kOffBCount = 5264;
constexpr uint32_t kItemSize = 56, kItemKind = 0, kItemId = 40, kItemLabel = 44, kItemHelp = 48;
constexpr uint8_t kKindBlank = 0x08, kKindEntry = 0x09, kKindChoice = 0x02, kKindAction = 0x0A;
constexpr uint32_t kOptionsMenuType = 1, kPauseMenuType = 7;
constexpr uint32_t kSettingsState = 4, kPauseState = 7;
constexpr uint32_t kMaxItems = 6, kMaxBItems = 24;
constexpr uint32_t kGraphicsId = 0x25, kLanguageId = 0x7D;
constexpr uint32_t kReturnId = 0x16, kQuitGameId = 0x18, kLoadId = 0x19;
constexpr uint32_t kGraphicsLabel = 0x7E000001, kGraphicsHelp = 0x7E000002;
constexpr uint32_t kLanguageLabel = 0x7E000005, kLanguageHelp = 0x7E000006;
constexpr uint32_t kRowLabelBase = 0x7E100000, kRowHelpBase = 0x7E200000, kRowIdBase = 0x7000;
constexpr uint32_t kListOpen = 0x82757AB1, kScreen = 0x82757AC5;
constexpr uint16_t kPadUp = 0x0001, kPadDown = 0x0002, kPadLeft = 0x0004, kPadRight = 0x0008;
constexpr uint16_t kPadStart = 0x0010, kPadA = 0x1000, kPadB = 0x2000;
constexpr uint32_t kEventA = 1, kEventB = 2, kEventLeft = 4, kEventRight = 8;
constexpr int kPageGraphics = 1, kPageLanguage = 2;
constexpr uint32_t kOptionsListState = 1, kOptionsReturnState = 3;
constexpr uint32_t kXLanguageGerman = 3, kXLanguageFrench = 4;

struct Choice {
  const char* value;
  const char* ru;
  const char* en;
  const char* fr = nullptr;
  const char* de = nullptr;
};

const std::vector<Choice> kFrameCaps = {{"30", "30", "30", "30", "30"},
                                        {"Off", "Выкл", "Off", "Sans limite", "Unbegrenzt"}};
const std::vector<Choice> kMsaaLevels = {{"1", "Выкл", "Off", "Désactivé", "Aus"}, {"2", "2x", "2x", "2x", "2x"},
                                         {"4", "4x", "4x", "4x", "4x"}};
const std::vector<Choice> kLanguages = {{"System", "Системный", "System", "Système", "System"},
                                        {"Russian", "Русский", "Russian", "Russe", "Russisch"},
                                        {"English", "Английский", "English", "Anglais", "Englisch"},
                                        {"French", "Французский", "French", "Français", "Französisch"},
                                        {"German", "Немецкий", "German", "Allemand", "Deutsch"}};

struct Row {
  bool back = false;
  std::function<std::string()> text;
  std::function<std::string()> value;
  std::string help;
  std::function<void(int)> act;
};

struct Menu {
  std::mutex mutex;
  std::vector<Row> rows;
  std::atomic<uint8_t*> base{nullptr};
  std::atomic<uint8_t*> options{nullptr};
  std::atomic<bool> pause_on_screen{false};
  std::atomic<int> pause_dialog{0};
  std::atomic<int> open_request{0};
  std::atomic<int> page{0};
  std::atomic<bool> page_pause{false};
  std::atomic<int> title_return{0};
  std::atomic<int> return_row{-1};
  std::atomic<uint32_t> events{0};
  std::atomic<int> frame_cap[2] = {0, 0};
  std::atomic<int> msaa[2] = {0, 0};
  std::atomic<int> language{0};
  int pending = 0;
  uint32_t state = kSettingsState;
  bool entered = false;
  int waiting = 0;
  uint8_t screen = 0;
  uint32_t return_scroll = 0, return_selected = 0;
  uint32_t saved_obj = 0, saved_count = 0, saved_scroll = 0, saved_selected = 0;
  std::vector<uint8_t> saved_items;
  uint8_t t_choice[kItemSize] = {}, t_action[kItemSize] = {}, t_back[kItemSize] = {};
  uint16_t last = 0;
  bool muted = false;
  bool start_as_b = false;
  std::filesystem::path config_path;
  std::map<std::string, std::string> edits;
};

Menu g;

uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

void SetBe32(uint8_t* p, uint32_t v) {
  p[0] = uint8_t(v >> 24);
  p[1] = uint8_t(v >> 16);
  p[2] = uint8_t(v >> 8);
  p[3] = uint8_t(v);
}

bool Russian() {
  static const bool ru = !rex::cvar::GetFlagByName("nier_language_dir").empty();
  return ru;
}

std::string T(const char* ru, const char* en, const char* fr, const char* de) {
  if (Russian()) return ru;
  const uint32_t language = rex::system::EffectiveLanguage();
  if (language == kXLanguageGerman) return de;
  if (language == kXLanguageFrench) return fr;
  return en;
}

std::string Name(const Choice& c) {
  if (Russian()) return c.ru;
  const uint32_t language = rex::system::EffectiveLanguage();
  if (language == kXLanguageGerman && c.de) return c.de;
  if (language == kXLanguageFrench && c.fr) return c.fr;
  return c.en;
}

int IndexOf(const std::vector<Choice>& choices, const std::string& value) {
  for (size_t i = 0; i < choices.size(); ++i) {
    if (value == choices[i].value) return int(i);
  }
  return 0;
}

int Step(int index, int dir, size_t count) {
  const int n = int(count);
  return dir == 0 ? (index + 1) % n : (index + dir + n) % n;
}

std::string Quoted(const char* value) { return std::string("\"") + value + "\""; }

constexpr const char* kFrameCapKeys[2] = {"frame_cap_handheld", "frame_cap_docked"};
constexpr const char* kMsaaKeys[2] = {"msaa_level_handheld", "msaa_level_docked"};

int Mode() { return renut::gpu::ConsoleDocked() ? 1 : 0; }

std::string ModeName() {
  return Mode() ? T(" (в доке)", " (Docked)", " (mode TV)", " (TV-Modus)")
                : T(" (портатив)", " (Handheld)", " (mode portable)", " (Handheld-Modus)");
}

void ApplyModeFrameCap() {
  static int last = -1;
  const int mode = Mode();
  if (mode == last) return;
  last = mode;
  BlurSetFrameCapLive(g.frame_cap[mode].load() == 0 ? 30 : 0);
}

uint32_t GuestString(const std::string& text) {
  static std::mutex mutex;
  static std::map<std::string, uint32_t> copies;
  std::lock_guard lock(mutex);
  uint32_t& addr = copies[text];
  if (!addr) {
    const uint32_t size = uint32_t(text.size()) + 1;
    addr = REX_KERNEL_MEMORY()->SystemHeapAlloc(size);
    std::memcpy(REX_KERNEL_MEMORY()->TranslateVirtual<uint8_t*>(addr), text.c_str(), size);
  }
  return addr;
}

bool IsKeyLine(const std::string& line, const std::string& key) {
  if (line.rfind(key, 0) != 0) return false;
  const size_t at = line.find_first_not_of(" \t", key.size());
  return at != std::string::npos && line[at] == '=';
}

void SaveEdits() {
  if (g.edits.empty() || g.config_path.empty()) return;
  std::vector<std::string> lines;
  {
    std::ifstream in(g.config_path, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      lines.push_back(line);
    }
  }
  size_t top_end = lines.size();
  for (size_t i = 0; i < lines.size(); ++i) {
    if (!lines[i].empty() && lines[i][0] == '[') {
      top_end = i;
      break;
    }
  }
  for (const auto& [key, value] : g.edits) {
    bool found = false;
    for (size_t i = 0; i < top_end && !found; ++i) {
      if (IsKeyLine(lines[i], key)) {
        lines[i] = key + " = " + value;
        found = true;
      }
    }
    if (!found) {
      size_t at = top_end;
      while (at > 0 && lines[at - 1].empty()) --at;
      lines.insert(lines.begin() + long(at), key + " = " + value);
      ++top_end;
    }
  }
  std::filesystem::path temporary = g.config_path;
  temporary += ".tmp";
  {
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    for (const std::string& line : lines) out << line << '\n';
  }
  std::error_code ec;
  std::filesystem::remove(g.config_path, ec);
  std::filesystem::rename(temporary, g.config_path, ec);
  REXLOG_INFO("[nier] options: {} setting(s) written to {}{}", g.edits.size(), g.config_path.string(),
              ec ? ": FAILED" : "");
  g.edits.clear();
}

std::vector<Row> BuildPage(int page, uint32_t* selected) {
  std::vector<Row> rows;
  if (page == kPageGraphics) {
    Row frame;
    frame.text = [] { return T("Частота кадров", "Frame Rate", "Fréquence d'images", "Bildrate") + ModeName(); };
    frame.value = [] { return Name(kFrameCaps[size_t(g.frame_cap[Mode()].load())]); };
    frame.help = T("30 к/с или без ограничения, до частоты экрана. Для портатива и дока отдельно.",
                   "30 fps, or no limit up to the screen's refresh rate. Set apart for handheld and docked.",
                   "30 i/s, ou sans limite jusqu'à la fréquence de l'écran. Réglée à part en mode portable et en "
                   "mode TV.",
                   "30 fps oder ohne Begrenzung bis zur Bildwiederholrate des Bildschirms. Getrennt für Handheld- "
                   "und TV-Modus.");
    frame.act = [](int dir) {
      const int mode = Mode();
      const int i = Step(g.frame_cap[mode], dir, kFrameCaps.size());
      g.frame_cap[mode] = i;
      BlurSetFrameCapLive(i == 0 ? 30 : 0);
      rex::cvar::SetFlagByName(kFrameCapKeys[mode], kFrameCaps[size_t(i)].value);
      g.edits[kFrameCapKeys[mode]] = Quoted(kFrameCaps[size_t(i)].value);
    };
    rows.push_back(std::move(frame));
    Row msaa;
    msaa.text = [] { return T("Сглаживание", "Anti-Aliasing", "Anticrénelage", "Kantenglättung") + ModeName(); };
    msaa.value = [] { return Name(kMsaaLevels[size_t(g.msaa[Mode()].load())]); };
    msaa.help = T("Сглаживает края. 2x и 4x нагружают видеочип. Для портатива и дока отдельно.",
                  "Smooths edges. 2x and 4x load the GPU. Set apart for handheld and docked.",
                  "Adoucit les contours. 2x et 4x sollicitent le processeur graphique. Réglé à part en mode "
                  "portable et en mode TV.",
                  "Glättet Kanten. 2x und 4x belasten die GPU. Getrennt für Handheld- und TV-Modus.");
    msaa.act = [](int dir) {
      const int mode = Mode();
      const int i = Step(g.msaa[mode], dir, kMsaaLevels.size());
      g.msaa[mode] = i;
      rex::cvar::SetFlagByName(kMsaaKeys[mode], kMsaaLevels[size_t(i)].value);
      g.edits[kMsaaKeys[mode]] = kMsaaLevels[size_t(i)].value;
    };
    rows.push_back(std::move(msaa));
  } else {
    for (size_t i = 0; i < kLanguages.size(); ++i) {
      if (int(i) == g.language) *selected = uint32_t(i);
      Row row;
      row.text = [i] {
        const std::string mark = T("  (выбран)", "  (selected)", "  (sélectionnée)", "  (ausgewählt)");
        return Name(kLanguages[i]) + (int(i) == g.language ? mark : std::string());
      };
      row.help = T("Применится после перезапуска игры.", "Takes effect after restarting the game.",
                   "Prend effet après le redémarrage du jeu.", "Wird nach einem Neustart des Spiels wirksam.");
      row.act = [i](int dir) {
        if (dir != 0) return;
        g.language = int(i);
        g.edits["language"] = Quoted(kLanguages[i].value);
      };
      rows.push_back(std::move(row));
    }
  }
  return rows;
}

int FindRow(const uint8_t* items, uint32_t count, uint32_t id) {
  for (uint32_t i = 0; i < count && i < 8; ++i) {
    if (Be32(items + i * kItemSize + kItemId) == id) return int(i);
  }
  return -1;
}

void PrepareOptionsList(uint8_t* obj) {
  const uint32_t count = Be32(obj + kOffCount);
  uint8_t* items = obj + kOffItems;
  const int graphics = FindRow(items, count, kGraphicsId);
  if (graphics < 0) return;
  uint8_t* item = items + uint32_t(graphics) * kItemSize;
  if (item[kItemKind] == kKindBlank) {
    item[kItemKind] = kKindEntry;
    SetBe32(item + kItemLabel, kGraphicsLabel);
    SetBe32(item + kItemHelp, kGraphicsHelp);
  }
  if (FindRow(items, count, kLanguageId) < 0 && count < kMaxItems) {
    const uint32_t after = uint32_t(graphics);
    std::memmove(items + (after + 2) * kItemSize, items + (after + 1) * kItemSize, (count - after - 1) * kItemSize);
    uint8_t* language = items + (after + 1) * kItemSize;
    std::memcpy(language, item, kItemSize);
    SetBe32(language + kItemId, kLanguageId);
    SetBe32(language + kItemLabel, kLanguageLabel);
    SetBe32(language + kItemHelp, kLanguageHelp);
    SetBe32(obj + kOffCount, count + 1);
  }
  if (const int page = g.title_return.exchange(0); page && Be32(obj + kOffState) == kOptionsReturnState) {
    g.return_row = graphics + (page == kPageLanguage ? 1 : 0);
  }
  g.options = obj;
}

void RewritePauseList(uint8_t* obj) {
  const uint32_t count = Be32(obj + kOffBCount);
  if (count < 2 || count > kMaxBItems) return;
  uint8_t* items = obj + kOffBItems;
  const uint8_t* action = nullptr;
  for (uint32_t i = 0; i < count; ++i) {
    const uint8_t* item = items + i * kItemSize;
    if (Be32(item + kItemId) == kGraphicsId && Be32(item + kItemLabel) == kGraphicsLabel) return;
    if (!action && item[kItemKind] == kKindAction && Be32(item + kItemId) == kQuitGameId) action = item;
  }
  uint8_t* row = items + kItemSize;
  if (!action || Be32(items + kItemId) != kReturnId || row[kItemKind] != kKindBlank) {
    REXLOG_WARN("[nier] options: unexpected pause list, no Graphics row");
    return;
  }
  std::memcpy(row, action, kItemSize);
  SetBe32(row + kItemId, kGraphicsId);
  SetBe32(row + kItemLabel, kGraphicsLabel);
  SetBe32(row + kItemHelp, kGraphicsHelp);
}

void Redraw(PPCContext& ctx, uint8_t* base, uint32_t obj_addr, uint32_t state) {
  PPCContext saved = ctx;
  ctx.r3.u64 = obj_addr;
  ctx.r4.u64 = state;
  __imp__sub_824197A8(ctx, base);
  ctx = saved;
}

size_t WritePage(uint8_t* obj, int page) {
  uint32_t selected = 0;
  std::vector<Row> rows = BuildPage(page, &selected);
  const size_t n = rows.size();
  uint8_t* items = obj + kOffBItems;
  std::memset(items, 0, kMaxBItems * kItemSize);
  for (size_t i = 0; i < n; ++i) {
    uint8_t* item = items + i * kItemSize;
    std::memcpy(item, rows[i].value ? g.t_choice : g.t_action, kItemSize);
    SetBe32(item + kItemId, kRowIdBase + uint32_t(i));
    SetBe32(item + kItemLabel, kRowLabelBase + uint32_t(i));
    SetBe32(item + kItemHelp, kRowHelpBase + uint32_t(i));
  }
  std::memcpy(items + n * kItemSize, g.t_back, kItemSize);
  Row back;
  back.back = true;
  rows.push_back(std::move(back));
  SetBe32(obj + kOffBCount, uint32_t(n + 1));
  SetBe32(obj + kOffBScroll, 0);
  SetBe32(obj + kOffBSelected, selected);
  std::lock_guard lock(g.mutex);
  g.rows = std::move(rows);
  return n;
}

void FillSettingsList(PPCContext& ctx, uint8_t* base, uint32_t obj_addr) {
  uint8_t* obj = base + obj_addr;
  const int page = g.pending;
  g.pending = 0;
  const uint32_t count = Be32(obj + kOffBCount);
  uint8_t* items = obj + kOffBItems;
  const uint8_t* choice = nullptr;
  const uint8_t* action = nullptr;
  uint32_t back_at = count - 1;
  for (uint32_t i = 0; i < count && i < kMaxBItems; ++i) {
    const uint8_t* item = items + i * kItemSize;
    const uint32_t id = Be32(item + kItemId);
    if (!choice && item[kItemKind] == kKindChoice) choice = item;
    if (!action && item[kItemKind] == kKindAction && id != kReturnId) action = item;
    if (id == kReturnId) back_at = i;
  }
  if (count < 2 || count > kMaxBItems || !choice || !action || items[back_at * kItemSize + kItemKind] != kKindAction) {
    REXLOG_WARN("[nier] options: unexpected settings list ({} rows), page {} not opened", count, page);
    return;
  }
  std::memcpy(g.t_choice, choice, kItemSize);
  std::memcpy(g.t_action, action, kItemSize);
  std::memcpy(g.t_back, items + back_at * kItemSize, kItemSize);
  g.saved_obj = obj_addr;
  g.saved_count = count;
  g.saved_scroll = Be32(obj + kOffBScroll);
  g.saved_selected = Be32(obj + kOffBSelected);
  g.saved_items.assign(items, items + kMaxBItems * kItemSize);
  const size_t n = WritePage(obj, page);
  g.page = page;
  g.page_pause = g.state == kPauseState;
  g.entered = false;
  g.waiting = 0;
  g.screen = base[kScreen];
  REXLOG_INFO("[nier] options: page {} opened ({} rows)", page, n + 1);
  Redraw(ctx, base, obj_addr, g.state);
}

void ClosePage() {
  SaveEdits();
  if (!g.page_pause) g.title_return = g.page.load();
  {
    std::lock_guard lock(g.mutex);
    g.rows.clear();
  }
  g.page = 0;
  g.page_pause = false;
  g.events = 0;
}

void RestoreGameList(uint8_t* base, uint8_t* obj) {
  const uint32_t at = g.saved_obj;
  g.saved_obj = 0;
  if (!at || obj != base + at) return;
  std::memcpy(obj + kOffBItems, g.saved_items.data(), g.saved_items.size());
  SetBe32(obj + kOffBCount, g.saved_count);
  SetBe32(obj + kOffBScroll, g.saved_scroll);
  SetBe32(obj + kOffBSelected, g.saved_selected);
}

void BackToPauseList(PPCContext& ctx, uint8_t* base, uint32_t obj_addr) {
  uint8_t* obj = base + obj_addr;
  ClosePage();
  if (g.saved_obj == obj_addr) {
    std::memcpy(obj + kOffBItems, g.saved_items.data(), g.saved_items.size());
    SetBe32(obj + kOffBCount, g.saved_count);
  } else {
    PPCContext saved = ctx;
    ctx.r3.u64 = obj_addr;
    ctx.r4.u64 = kPauseState;
    __imp__sub_8241A188(ctx, base);
    ctx = saved;
  }
  g.saved_obj = 0;
  RewritePauseList(obj);
  const uint32_t count = Be32(obj + kOffBCount);
  const bool fits = g.return_scroll + g.return_selected < count;
  SetBe32(obj + kOffBScroll, fits ? g.return_scroll : 0);
  SetBe32(obj + kOffBSelected, fits ? g.return_selected : 0);
  Redraw(ctx, base, obj_addr, kPauseState);
  g.pause_on_screen = true;
  g.pause_dialog = 0;
}

bool TitleListShowing() {
  const uint8_t* obj = g.options;
  const uint8_t* base = g.base;
  if (!obj || !base || base[kListOpen] == 0 || Be32(obj + kOffMenuType) != kOptionsMenuType) return false;
  const uint32_t state = Be32(obj + kOffState);
  return state == kOptionsListState || state == kOptionsReturnState;
}

bool PauseListShowing() {
  const uint8_t* obj = g.options;
  const uint8_t* base = g.base;
  if (!obj || !base || !g.pause_on_screen || base[kListOpen] == 0) return false;
  return Be32(obj + kOffMenuType) == kPauseMenuType && Be32(obj + kOffState) == kPauseState;
}

uint32_t PauseSelectedId() {
  const uint8_t* obj = g.options;
  const uint32_t row = Be32(obj + kOffBScroll) + Be32(obj + kOffBSelected);
  return row < kMaxBItems ? Be32(obj + kOffBItems + row * kItemSize + kItemId) : 0;
}

int OurRowSelected() {
  const uint8_t* obj = g.options;
  if (!obj) return 0;
  if (TitleListShowing()) {
    const uint32_t row = Be32(obj + kOffScroll) + Be32(obj + kOffSelected);
    const uint32_t id = row < 8 ? Be32(obj + kOffItems + row * kItemSize + kItemId) : 0;
    return id == kGraphicsId ? kPageGraphics : id == kLanguageId ? kPageLanguage : 0;
  }
  if (PauseListShowing() && !g.pause_dialog && PauseSelectedId() == kGraphicsId) return kPageGraphics;
  return 0;
}

bool BackSelected() {
  const uint8_t* obj = g.options;
  if (!obj) return false;
  const uint32_t row = Be32(obj + kOffBScroll) + Be32(obj + kOffBSelected);
  std::lock_guard lock(g.mutex);
  return row < g.rows.size() && g.rows[row].back;
}

void NotePausePress(uint16_t pressed) {
  if (!PauseListShowing()) return;
  if (g.pause_dialog) {
    if (pressed & kPadLeft) g.pause_dialog = 2;
    if (pressed & kPadRight) g.pause_dialog = 1;
    if (pressed & kPadB) {
      g.pause_dialog = 0;
    } else if (pressed & kPadA) {
      if (g.pause_dialog == 2) g.pause_on_screen = false;
      g.pause_dialog = 0;
    }
    return;
  }
  if (pressed & kPadB) g.pause_on_screen = false;
  if (pressed & kPadA) {
    const uint32_t id = PauseSelectedId();
    if (id == kReturnId) g.pause_on_screen = false;
    if (id == kQuitGameId || id == kLoadId) g.pause_dialog = 1;
  }
}

uint16_t Buttons(const rex::input::X_INPUT_GAMEPAD& pad) {
  uint16_t buttons = pad.buttons;
  constexpr int kDead = 16000;
  const int sticks[2][2] = {{int16_t(pad.thumb_lx), int16_t(pad.thumb_ly)}, {int16_t(pad.thumb_rx), int16_t(pad.thumb_ry)}};
  for (const auto& stick : sticks) {
    if (stick[1] > kDead) buttons |= kPadUp;
    if (stick[1] < -kDead) buttons |= kPadDown;
    if (stick[0] < -kDead) buttons |= kPadLeft;
    if (stick[0] > kDead) buttons |= kPadRight;
  }
  return buttons;
}

void Filter(uint32_t user_index, rex::input::X_INPUT_STATE* state) {
  if (user_index != 0 || !g.base) return;
  const uint16_t now = Buttons(state->gamepad);
  const uint16_t pressed = now & ~g.last;
  g.last = now;
  if (g.page) {
    const bool pause = g.page_pause;
    if (pressed & kPadB) {
      g.events |= kEventB;
      if (pause) g.muted = true;
    } else if (!pause && (pressed & kPadStart)) {
      g.events |= kEventB;
      g.start_as_b = true;
    } else if ((pressed & (kPadA | kPadLeft | kPadRight)) && !(!pause && (pressed & kPadA) && BackSelected())) {
      uint32_t events = 0;
      if (pressed & kPadA) events |= kEventA;
      if (pressed & kPadLeft) events |= kEventLeft;
      if (pressed & kPadRight) events |= kEventRight;
      g.events |= events;
      g.muted = true;
    }
  } else {
    NotePausePress(pressed);
    if (pressed & kPadA) {
      if (const int which = OurRowSelected()) {
        g.open_request = which;
        g.muted = true;
      }
    }
  }
  if (g.muted && now == 0) g.muted = false;
  if (g.muted) {
    const uint32_t packet = state->packet_number;
    std::memset(state, 0, sizeof(*state));
    state->packet_number = packet;
  }
  if (g.start_as_b) {
    if (now & kPadStart) {
      state->gamepad.buttons = uint16_t((uint16_t(state->gamepad.buttons) & ~kPadStart) | kPadB);
    } else {
      g.start_as_b = false;
    }
  }
}

void OpenRequested(PPCContext& ctx, uint8_t* base, uint8_t* obj) {
  const int request = g.open_request.exchange(0);
  if (!request || !obj) return;
  const bool pause = PauseListShowing();
  if (!pause && !TitleListShowing()) return;
  const uint32_t obj_addr = uint32_t(obj - base);
  g.state = pause ? kPauseState : kSettingsState;
  g.return_scroll = Be32(obj + kOffBScroll);
  g.return_selected = Be32(obj + kOffBSelected);
  g.pending = request;
  if (pause) {
    FillSettingsList(ctx, base, obj_addr);
  } else {
    PPCContext saved = ctx;
    ctx.r3.u64 = obj_addr;
    ctx.r4.u64 = kSettingsState;
    ctx.r5.u64 = 0;
    ctx.r6.u64 = 0;
    __imp__sub_8241B908(ctx, base);
    ctx = saved;
  }
  if (g.pending) {
    REXLOG_WARN("[nier] options: the game built no settings list, page {} not opened", g.pending);
    g.pending = 0;
  }
}

void Tick(PPCContext& ctx, uint8_t* base) {
  uint8_t* obj = g.options;
  if (const int row = g.return_row.exchange(-1); row >= 0 && obj) {
    SetBe32(obj + kOffScroll, 0);
    SetBe32(obj + kOffSelected, uint32_t(row));
  }
  if (!g.page) {
    OpenRequested(ctx, base, obj);
    return;
  }
  const bool in_state = Be32(obj + kOffState) == g.state;
  if (in_state) g.entered = true;
  const bool pause_closed = g.state == kPauseState && (base[kListOpen] == 0 || base[kScreen] != g.screen);
  if (pause_closed) {
    g.saved_obj = 0;
    g.pause_on_screen = false;
  }
  if (pause_closed || (g.entered && !in_state) || (!g.entered && ++g.waiting > 600)) {
    ClosePage();
    RestoreGameList(base, obj);
    return;
  }
  const uint32_t events = g.events.exchange(0);
  if (!events) return;
  const uint32_t obj_addr = uint32_t(obj - base);
  if (events & kEventB) {
    if (g.state == kPauseState) {
      BackToPauseList(ctx, base, obj_addr);
    } else {
      ClosePage();
      RestoreGameList(base, obj);
    }
    return;
  }
  const uint32_t row = Be32(obj + kOffBScroll) + Be32(obj + kOffBSelected);
  Row picked;
  bool back = false;
  {
    std::lock_guard lock(g.mutex);
    if (row >= g.rows.size()) return;
    back = g.rows[row].back;
    if (!back) picked = g.rows[row];
  }
  if (back) {
    if (g.state == kPauseState && (events & kEventA)) BackToPauseList(ctx, base, obj_addr);
    return;
  }
  if (!picked.act) return;
  if (events & kEventA) picked.act(0);
  if (events & kEventLeft) picked.act(-1);
  if (events & kEventRight) picked.act(+1);
  Redraw(ctx, base, obj_addr, g.state);
}

}  // namespace

namespace nier {

void ReplaceVulkanSettings(const std::filesystem::path& path, std::string_view player_defaults) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return;
  bool vulkan = false;
  std::string language;
  for (std::string line; std::getline(in, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (IsKeyLine(line, "nier_renderer") || IsKeyLine(line, "nier_pipeline_cache_file")) vulkan = true;
    if (IsKeyLine(line, "language")) language = line;
  }
  in.close();
  if (!vulkan) return;
  std::string text(player_defaults);
  const std::string default_language = "language = \"System\"";
  if (const size_t at = text.find(default_language); !language.empty() && at != std::string::npos) {
    text.replace(at, default_language.size(), language);
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << text;
}

std::set<std::string> KeysInFile(const std::filesystem::path& path) {
  std::set<std::string> keys;
  std::ifstream in(path, std::ios::binary);
  for (std::string line; std::getline(in, line);) {
    for (const char* key : {kFrameCapKeys[0], kFrameCapKeys[1], kMsaaKeys[0], kMsaaKeys[1]}) {
      if (IsKeyLine(line, key)) keys.insert(key);
    }
  }
  return keys;
}

void InstallOptionsMenu(std::filesystem::path config_path) {
  g.config_path = std::move(config_path);
  const std::set<std::string> own = KeysInFile(g.config_path);
  const std::string frame_cap = rex::cvar::GetFlagByName("frame_cap") == "30" ? "30" : "Off";
  const std::string msaa_level = rex::cvar::GetFlagByName("msaa_level");
  for (int mode = 0; mode < 2; ++mode) {
    if (!own.count(kFrameCapKeys[mode])) rex::cvar::SetFlagByName(kFrameCapKeys[mode], frame_cap);
    if (!own.count(kMsaaKeys[mode])) rex::cvar::SetFlagByName(kMsaaKeys[mode], msaa_level);
    g.frame_cap[mode] = rex::cvar::GetFlagByName(kFrameCapKeys[mode]) == "30" ? 0 : 1;
    g.msaa[mode] = IndexOf(kMsaaLevels, rex::cvar::GetFlagByName(kMsaaKeys[mode]));
  }
  g.language = IndexOf(kLanguages, rex::cvar::GetFlagByName("language"));
  rex::input::SetStateFilter(Filter);
}

}  // namespace nier

REX_HOOK_RAW(sub_82419518) {
  g.base = base;
  uint8_t* obj = base + ctx.r3.u32;
  if (Be32(obj + kOffMenuType) == kOptionsMenuType) PrepareOptionsList(obj);
  __imp__sub_82419518(ctx, base);
}

REX_HOOK_RAW(sub_823CB8C8) {
  const uint32_t id = ctx.r4.u32;
  std::string text;
  bool ours = true;
  if ((id >> 20) == (kRowLabelBase >> 20) || (id >> 20) == (kRowHelpBase >> 20)) {
    std::lock_guard lock(g.mutex);
    const size_t i = id & 0xFFFFF;
    if (i < g.rows.size() && !g.rows[i].back) {
      text = (id >> 20) == (kRowLabelBase >> 20) ? g.rows[i].text() : g.rows[i].help;
    } else {
      ours = false;
    }
  } else if (id == kGraphicsLabel) {
    text = T("Графика", "Graphics", "Graphismes", "Grafik");
  } else if (id == kGraphicsHelp) {
    text = T("Частота кадров и сглаживание.", "Frame rate and anti-aliasing.", "Fréquence d'images et anticrénelage.",
             "Bildrate und Kantenglättung.");
  } else if (id == kLanguageLabel) {
    text = T("Язык", "Language", "Langue", "Sprache");
  } else if (id == kLanguageHelp) {
    text = T("Язык текста игры.", "The language of the game's text.", "La langue des textes du jeu.",
             "Die Sprache der Spieltexte.");
  } else {
    ours = false;
  }
  if (ours) {
    ctx.r3.u64 = GuestString(text);
    return;
  }
  __imp__sub_823CB8C8(ctx, base);
}

REX_HOOK_RAW(sub_8241A188) {
  const uint32_t obj_addr = ctx.r3.u32, state = ctx.r4.u32;
  __imp__sub_8241A188(ctx, base);
  uint8_t* obj = base + obj_addr;
  if (g.pending && state == g.state) {
    FillSettingsList(ctx, base, obj_addr);
  } else if (state == kPauseState && Be32(obj + kOffMenuType) == kPauseMenuType) {
    RewritePauseList(obj);
    Redraw(ctx, base, obj_addr, kPauseState);
    g.options = obj;
    g.pause_on_screen = true;
    g.pause_dialog = 0;
  }
}

REX_HOOK_RAW(sub_82416C20) {
  const uint32_t id = Be32(base + ctx.r3.u32 + kItemId);
  if (id >= kRowIdBase && id < kRowIdBase + 0x100) {
    std::string text;
    bool found = false;
    {
      std::lock_guard lock(g.mutex);
      const size_t i = id - kRowIdBase;
      if (i < g.rows.size() && g.rows[i].value) {
        text = g.rows[i].value();
        found = true;
      }
    }
    if (found) {
      ctx.r3.u64 = GuestString(text);
      return;
    }
  }
  __imp__sub_82416C20(ctx, base);
}

REX_HOOK_RAW(sub_825EEEA8) {
  g.base = base;
  ApplyModeFrameCap();
  Tick(ctx, base);
  __imp__sub_825EEEA8(ctx, base);
}
