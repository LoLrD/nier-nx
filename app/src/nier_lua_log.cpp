#include <cstdint>
#include <cstring>
#include <string>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc.h>

namespace {

constexpr uint32_t kStateTop = 8;
constexpr uint32_t kValueSize = 16;
constexpr uint32_t kValueType = 0;
constexpr uint32_t kValuePointer = 8;
constexpr uint32_t kTypeString = 4;
constexpr uint32_t kStringLength = 12;
constexpr uint32_t kStringText = 16;
constexpr uint32_t kMessageLimit = 400;

uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t value;
  std::memcpy(&value, base + address, sizeof(value));
  return __builtin_bswap32(value);
}

std::string ScriptError(const uint8_t* base, uint32_t state) {
  const uint32_t value = Load32(base, state + kStateTop) - kValueSize;
  if (Load32(base, value + kValueType) != kTypeString) {
    return "(no message)";
  }
  const uint32_t text = Load32(base, value + kValuePointer);
  const uint32_t length = Load32(base, text + kStringLength);
  return std::string(reinterpret_cast<const char*>(base + text + kStringText),
                     length < kMessageLimit ? length : kMessageLimit);
}

}  // namespace

REX_EXTERN(__imp__sub_82129C00);
REX_HOOK_RAW(sub_82129C00) {
  REXLOG_WARN("[lua] script error {}: {}", ctx.r4.s32, ScriptError(base, ctx.r3.u32));
  __imp__sub_82129C00(ctx, base);
}
