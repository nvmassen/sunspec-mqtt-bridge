#include "payload.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <vector>

#include "decode_batch.hpp"

using bridge::encode_batch;
using bridge::encode_reading;
using bridge::Record;
using test::decode_batch;
namespace ss = bridge::sunspec;

namespace {

std::chrono::system_clock::time_point at_ms(std::int64_t ms) {
  return std::chrono::system_clock::time_point{std::chrono::milliseconds(ms)};
}

}  // namespace

TEST(PayloadTest, BatchCarriesWhatConsumersNeed) {
  ss::InverterReading reading;
  reading.model_id = 101;
  reading.ac_power_w = 0.0;  // present, and must stay distinct from absent
  reading.state = ss::OperatingState::Mppt;

  const std::vector<Record> records{
      {2, encode_reading("7E1234", reading, at_ms(1764689050123))},
      {1, encode_reading("7E1234", {}, at_ms(1764689045123))},
  };
  const auto batch = decode_batch(encode_batch(records, at_ms(1764689060000)));
  EXPECT_EQ(batch.sent_ms(), 1764689060000);
  ASSERT_EQ(batch.readings_size(), 2);
  const auto& r = batch.readings(0);
  EXPECT_EQ(r.serial(), "7E1234");
  EXPECT_EQ(r.time_ms(), 1764689050123);  // in the order given: newest first
  EXPECT_TRUE(r.has_ac_power_w());
  EXPECT_EQ(r.ac_power_w(), 0.0);
  EXPECT_EQ(r.state(), 4U);
  EXPECT_FALSE(r.has_ac_voltage_an_v());
  EXPECT_FALSE(batch.readings(1).has_state());
}

// The point of batching on a metered link: a minute of similar readings
// compresses to far less than the readings themselves.
TEST(PayloadTest, BatchOfAMinuteCompresses) {
  std::vector<Record> records;
  std::size_t plain = 0;
  for (std::int64_t i = 0; i < 12; ++i) {
    ss::InverterReading reading;
    reading.model_id = 101;
    reading.ac_power_w = 3000.0 + static_cast<double>(i);
    reading.ac_voltage_an_v = 231.4;
    reading.ac_frequency_hz = 50.01;
    reading.ac_energy_wh = 12345678.0 + static_cast<double>(i);
    reading.state = ss::OperatingState::Mppt;
    records.push_back({i, encode_reading("7E1234", reading, at_ms(1764689050000 + (i * 5000)))});
    plain += records.back().payload.size();
  }
  EXPECT_LT(encode_batch(records, at_ms(1764689110000)).size(), plain / 2);
}

// A damaged row must not fail every batch it is in: the bridge would stop
// at each start, with the row still at the head of the buffer.
TEST(PayloadTest, LeavesOutARecordThatIsNotAReading) {
  const auto batch = decode_batch(encode_batch(
      {{2, "\xff not a Reading"}, {1, encode_reading("7E1234", {}, at_ms(5))}}, at_ms(0)));
  ASSERT_EQ(batch.readings_size(), 1);
  EXPECT_EQ(batch.readings(0).time_ms(), 5);
}
