#include "payload.hpp"

#include <zstd.h>

#include <iostream>
#include <optional>
#include <stdexcept>
#include <utility>

namespace bridge {
namespace {

// The frame header comes from the sender, so the size it claims is capped
// before anything is allocated. A batch of 100 readings is a few kB.
constexpr unsigned long long kMaxBatchBytes = 16ULL << 20;

// zstd's default: most of the gain at a fraction of the CPU of higher levels,
// which matters on a small embedded device.
constexpr int kZstdLevel = 3;

std::int64_t unix_ms(std::chrono::system_clock::time_point t) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(t.time_since_epoch()).count();
}

template <typename Setter>
void put(const std::optional<double>& value, Setter set) {
  if (value) {
    set(*value);
  }
}

}  // namespace

std::string encode_reading(const std::string& serial, const sunspec::InverterReading& reading,
                           std::chrono::system_clock::time_point read_at) {
  sunspec_bridge::Reading r;
  r.set_serial(serial);
  r.set_time_ms(unix_ms(read_at));
  r.set_sunspec_model(reading.model_id);
  put(reading.ac_current_a, [&](double v) { r.set_ac_current_a(v); });
  put(reading.ac_voltage_an_v, [&](double v) { r.set_ac_voltage_an_v(v); });
  put(reading.ac_power_w, [&](double v) { r.set_ac_power_w(v); });
  put(reading.ac_frequency_hz, [&](double v) { r.set_ac_frequency_hz(v); });
  put(reading.ac_energy_wh, [&](double v) { r.set_ac_energy_wh(v); });
  put(reading.dc_voltage_v, [&](double v) { r.set_dc_voltage_v(v); });
  put(reading.dc_power_w, [&](double v) { r.set_dc_power_w(v); });
  put(reading.heat_sink_temp_c, [&](double v) { r.set_heat_sink_temp_c(v); });
  if (reading.state) {
    r.set_state(static_cast<std::uint32_t>(*reading.state));
  }
  return r.SerializeAsString();
}

std::string encode_batch(const std::vector<Record>& records,
                         std::chrono::system_clock::time_point sent_at) {
  sunspec_bridge::Batch batch;
  batch.set_sent_ms(unix_ms(sent_at));
  for (const auto& record : records) {
    sunspec_bridge::Reading reading;
    if (reading.ParseFromString(record.payload)) {
      *batch.add_readings() = std::move(reading);
    } else {
      // Retrying can't fix it (an older format, or a damaged file), and
      // throwing would fail every batch it is in, so it is left out.
      std::clog << "Buffer: record " << record.seq << " is not a Reading; dropped\n";
    }
  }
  const std::string plain = batch.SerializeAsString();
  std::string compressed(ZSTD_compressBound(plain.size()), '\0');
  const std::size_t size =
      ZSTD_compress(compressed.data(), compressed.size(), plain.data(), plain.size(), kZstdLevel);
  if (ZSTD_isError(size) != 0U) {
    throw std::runtime_error(std::string("encode_batch: ") + ZSTD_getErrorName(size));
  }
  compressed.resize(size);
  return compressed;
}

sunspec_bridge::Batch decode_batch(const std::string& payload) {
  const unsigned long long size = ZSTD_getFrameContentSize(payload.data(), payload.size());
  if (size == ZSTD_CONTENTSIZE_ERROR || size == ZSTD_CONTENTSIZE_UNKNOWN) {
    throw std::runtime_error("decode_batch: not a zstd frame with a known size");
  }
  if (size > kMaxBatchBytes) {
    throw std::runtime_error("decode_batch: claims " + std::to_string(size) + " bytes");
  }
  std::string plain(size, '\0');
  const std::size_t got =
      ZSTD_decompress(plain.data(), plain.size(), payload.data(), payload.size());
  sunspec_bridge::Batch batch;
  if (ZSTD_isError(got) != 0U || !batch.ParseFromString(plain)) {
    throw std::runtime_error("decode_batch: corrupt batch");
  }
  return batch;
}

}  // namespace bridge
