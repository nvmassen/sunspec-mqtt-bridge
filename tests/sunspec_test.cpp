#include "sunspec.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <fstream>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace ss = bridge::sunspec;

namespace {

// Offset of every point in an official SunSpec model file, by point name.
// Test blocks are built from these, so a wrong offset in the decoder fails
// against the specification rather than against a copy of the same mistake.
std::map<std::string, std::size_t> spec_offsets(const std::string& file) {
  std::ifstream in(std::string(SUNSPEC_MODEL_DIR) + "/" + file);
  const auto model = nlohmann::json::parse(in);
  std::map<std::string, std::size_t> offsets;
  std::size_t offset = 0;
  for (const auto& point : model.at("group").at("points")) {
    offsets[point.at("name").get<std::string>()] = offset;
    offset += point.at("size").get<std::size_t>();
  }
  return offsets;
}

class Block {
 public:
  Block(const std::string& file, std::size_t size) : at_(spec_offsets(file)), regs_(size, 0) {}

  void set(const std::string& point, int value) {
    regs_.at(at_.at(point)) = static_cast<std::uint16_t>(value);
  }

  // Two characters per register, high byte first.
  void set_string(const std::string& point, const std::string& s) {
    for (std::size_t i = 0; i < s.size(); ++i) {
      const unsigned byte = static_cast<unsigned char>(s[i]);
      auto& reg = regs_.at(at_.at(point) + (i / 2));
      reg = static_cast<std::uint16_t>(i % 2 == 0 ? (byte << 8U) : (reg | byte));
    }
  }

  std::vector<std::uint16_t>& regs() { return regs_; }

 private:
  std::map<std::string, std::size_t> at_;
  std::vector<std::uint16_t> regs_;
};

// Every value differs, so a decoder reading the wrong offset gets a wrong number.
Block inverter_block() {
  Block b("model_101.json", ss::kInverterReadCount);
  b.set("ID", 101);
  b.set("L", ss::kInverterLength);
  b.set("A", 1234);
  b.set("A_SF", -2);
  b.set("PhVphA", 2301);
  b.set("V_SF", -1);
  b.set("W", 2840);
  b.set("Hz", 5001);
  b.set("Hz_SF", -2);
  b.set("WH", 0x0001);
  b.set("WH_SF", 1);
  b.set("DCV", 3805);
  b.set("DCV_SF", -1);
  b.set("DCW", 2950);
  b.set("TmpSnk", 452);
  b.set("Tmp_SF", -1);
  b.set("St", 4);
  return b;
}

}  // namespace

TEST(SunSpecScale, AppliesPositiveAndNegativeExponents) {
  EXPECT_EQ(ss::scale_uint16(2301, static_cast<std::uint16_t>(-1)), 230.1);
  EXPECT_EQ(ss::scale_uint16(12, 2), 1200.0);
  EXPECT_EQ(ss::scale_int16(static_cast<std::uint16_t>(-1234), static_cast<std::uint16_t>(-1)),
            -123.4);
}

TEST(SunSpecScale, Int16IsSigned) {
  EXPECT_EQ(ss::scale_int16(static_cast<std::uint16_t>(-200), 0), -200.0);
}

// The value next to each sentinel is real data, which catches an off-by-one
// in the sentinel check.
TEST(SunSpecScale, NotImplementedValuesAreAbsent) {
  EXPECT_FALSE(ss::scale_uint16(0xFFFF, 0).has_value());
  EXPECT_EQ(ss::scale_uint16(0xFFFE, 0), 65534.0);
  EXPECT_FALSE(ss::scale_int16(0x8000, 0).has_value());
  EXPECT_EQ(ss::scale_int16(0x8001, 0), -32767.0);
  EXPECT_FALSE(ss::scale_acc32(0, 0, 0).has_value());
}

TEST(SunSpecScale, NotImplementedScaleFactorMakesValueAbsent) {
  EXPECT_FALSE(ss::scale_uint16(100, 0x8000).has_value());
  EXPECT_FALSE(ss::scale_int16(100, 0x8000).has_value());
}

TEST(SunSpecScale, OutOfRangeScaleFactorIsRejected) {
  EXPECT_FALSE(ss::scale_uint16(1, 11).has_value());
  EXPECT_FALSE(ss::scale_uint16(1, static_cast<std::uint16_t>(-11)).has_value());
  EXPECT_TRUE(ss::scale_uint16(1, 10).has_value());
}

TEST(SunSpecScale, Acc32IsHighWordFirst) { EXPECT_EQ(ss::scale_acc32(0x0001, 0x0000, 0), 65536.0); }

TEST(SunSpecInverter, DecodesEveryPointAtItsSpecOffset) {
  auto b = inverter_block();
  const auto r = ss::decode_inverter(b.regs());
  EXPECT_EQ(r.model_id, 101);
  EXPECT_EQ(r.ac_current_a, 12.34);
  EXPECT_EQ(r.ac_voltage_an_v, 230.1);
  EXPECT_EQ(r.ac_power_w, 2840.0);
  EXPECT_EQ(r.ac_frequency_hz, 50.01);
  EXPECT_EQ(r.ac_energy_wh, 655360.0);
  EXPECT_EQ(r.dc_voltage_v, 380.5);
  EXPECT_EQ(r.dc_power_w, 2950.0);
  EXPECT_EQ(r.heat_sink_temp_c, 45.2);
  EXPECT_EQ(r.state, ss::OperatingState::Mppt);
}

TEST(SunSpecInverter, UnimplementedPointStaysAbsent) {
  auto b = inverter_block();
  b.set("TmpSnk", 0x8000);
  const auto r = ss::decode_inverter(b.regs());
  EXPECT_FALSE(r.heat_sink_temp_c.has_value());
  EXPECT_TRUE(r.ac_power_w.has_value());
}

TEST(SunSpecInverter, UnknownStateIsAbsent) {
  auto b = inverter_block();
  b.set("St", 9);
  EXPECT_FALSE(ss::decode_inverter(b.regs()).state.has_value());
}

TEST(SunSpecInverter, RejectsWrongModel) {
  auto b = inverter_block();
  b.set("ID", 160);
  EXPECT_THROW(ss::decode_inverter(b.regs()), ss::DecodeError);
}

TEST(SunSpecInverter, RejectsWrongLength) {
  auto b = inverter_block();
  b.set("L", 49);
  EXPECT_THROW(ss::decode_inverter(b.regs()), ss::DecodeError);
}

TEST(SunSpecInverter, RejectsShortRead) {
  auto b = inverter_block();
  b.regs().pop_back();
  EXPECT_THROW(ss::decode_inverter(b.regs()), ss::DecodeError);
}

// SolarEdge reports length 65; the SunSpec model file defines 66 (with a pad).
TEST(SunSpecCommon, DecodesStringsForBothLengths) {
  for (const int length : {65, 66}) {
    Block b("model_1.json", ss::kCommonReadCount);
    b.set("ID", 1);
    b.set("L", length);
    b.set_string("Mn", "SolarEdge ");
    b.set_string("Md", "SE5000H");
    b.set_string("Vr", "4.20.36");
    b.set_string("SN", "7E1234AB");

    const auto c = ss::decode_common(b.regs());
    EXPECT_EQ(c.manufacturer, "SolarEdge");
    EXPECT_EQ(c.model, "SE5000H");
    EXPECT_EQ(c.version, "4.20.36");
    EXPECT_EQ(c.serial_number, "7E1234AB");
  }
}

TEST(SunSpecCommon, RejectsWrongModel) {
  Block b("model_1.json", ss::kCommonReadCount);
  b.set("ID", 2);
  b.set("L", 65);
  EXPECT_THROW(ss::decode_common(b.regs()), ss::DecodeError);
}

TEST(SunSpecString, AllPaddingIsEmpty) {
  EXPECT_EQ(ss::decode_string(std::vector<std::uint16_t>(4, 0), 0, 4), "");
}
