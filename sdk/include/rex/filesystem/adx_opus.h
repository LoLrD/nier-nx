#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string_view>

#include <rex/filesystem.h>

namespace rex::filesystem {

inline constexpr std::string_view kAdxOpusSuffix = ".adxo";
inline constexpr std::string_view kPackedAdxOpusSuffix = ".adxo.lz4b";
inline constexpr uint32_t kAdxBlockBytes = 18;
inline constexpr uint32_t kAdxBlockSamples = 32;
inline constexpr size_t kAdxOpusHeaderBytes = 96;

bool HasAdxOpusSuffix(std::string_view name);
bool AdxOpusSizeFromHeader(const uint8_t* header, size_t length, uint64_t* out_size);
bool ReadAdxOpusSize(const std::filesystem::path& path, uint64_t* out_size);
std::unique_ptr<FileHandle> OpenAdxOpus(std::unique_ptr<FileHandle> packed);
std::unique_ptr<FileHandle> OpenAdxOpusFrom(std::unique_ptr<FileHandle> packed, std::unique_ptr<FileHandle> opus,
                                            uint64_t size);

bool AdxOpusBlocks(uint32_t id, uint64_t voice, uint32_t first_block, uint32_t blocks, uint32_t channel,
                   float* out);

struct AdxOpusCounts {
  uint64_t streams = 0, packets = 0, seeks = 0, blocks = 0, unknown = 0, evicted = 0, voices = 0;
  uint64_t ahead_reads = 0, late_reads = 0, cache_bytes = 0, ahead_packets = 0, waits = 0;
  uint64_t resampled_ready = 0, resampled_here = 0;
};
AdxOpusCounts GetAdxOpusCounts();

bool ParseAdxOpusTag(const uint8_t* p, uint32_t* id, uint32_t* block, uint32_t* channel);
void MakeAdxOpusTag(uint32_t id, uint32_t block, uint32_t channel, uint8_t* out);

}  // namespace rex::filesystem
