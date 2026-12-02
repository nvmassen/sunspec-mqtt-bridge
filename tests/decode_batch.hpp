#pragma once

// What a consumer does with a message: zstd, then protobuf.

#include <zstd.h>

#include <stdexcept>
#include <string>

#include "proto/reading.pb.h"

namespace test {

inline sunspec_bridge::Batch decode_batch(const std::string& payload) {
  const auto size = ZSTD_getFrameContentSize(payload.data(), payload.size());
  if (size == ZSTD_CONTENTSIZE_ERROR || size == ZSTD_CONTENTSIZE_UNKNOWN) {
    throw std::runtime_error("decode_batch: not a zstd frame with a known size");
  }
  std::string plain(size, '\0');
  sunspec_bridge::Batch batch;
  if (ZSTD_isError(ZSTD_decompress(plain.data(), plain.size(), payload.data(), payload.size())) !=
          0U ||
      !batch.ParseFromString(plain)) {
    throw std::runtime_error("decode_batch: corrupt batch");
  }
  return batch;
}

}  // namespace test
