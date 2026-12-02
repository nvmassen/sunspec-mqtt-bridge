#pragma once

// What goes over a metered link: readings as protobuf (proto/reading.proto),
// sent in zstd-compressed batches. Batching is what makes zstd pay off: one
// reading is too short to compress, a minute of them is mostly repetition.

#include <chrono>
#include <string>
#include <vector>

#include "buffer.hpp"
#include "proto/reading.pb.h"
#include "sunspec.hpp"

namespace bridge {

// One serialized sunspec_bridge::Reading, as the Buffer stores it.
std::string encode_reading(const std::string& serial, const sunspec::InverterReading& reading,
                           std::chrono::system_clock::time_point read_at);

// The MQTT payload for buffered readings, in the order given, sent at
// `sent_at`. A record that isn't a Reading is logged and left out, so it
// leaves the buffer with the batch. Throws std::runtime_error if zstd fails.
std::string encode_batch(const std::vector<Record>& records,
                         std::chrono::system_clock::time_point sent_at);

// The inverse of encode_batch, for consumers and tests. Throws
// std::runtime_error for anything else.
sunspec_bridge::Batch decode_batch(const std::string& payload);

}  // namespace bridge
