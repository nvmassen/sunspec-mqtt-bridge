#include "sunspec.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ss = bridge::sunspec;

namespace {

// A plausible single-phase inverter block, starting at kInverterAddress.
// Offset = register address - 40069.
std::vector<std::uint16_t> inverter_block() {
  std::vector<std::uint16_t> r(ss::kInverterReadCount, 0);
  r[0] = 101;
  r[1] = ss::kInverterLength;
  r[2] = 1234;                                  // A: 12.34 A
  r[6] = static_cast<std::uint16_t>(-2);        // A_SF
  r[10] = 2301;                                 // PhVphA: 230.1 V
  r[13] = static_cast<std::uint16_t>(-1);       // V_SF
  r[14] = 2840;                                 // W: 2840 W
  r[15] = 0;                                    // W_SF
  r[16] = 5001;                                 // Hz: 50.01 Hz
  r[17] = static_cast<std::uint16_t>(-2);       // Hz_SF
  r[24] = 0x0001;                               // WH high word
  r[25] = 0x0002;                               // WH low word: 65538 Wh
  r[26] = 0;                                    // WH_SF
  r[29] = 3805;                                 // DCV: 380.5 V
  r[30] = static_cast<std::uint16_t>(-1);       // DCV_SF
  r[31] = 2950;                                 // DCW
  r[32] = 0;                                    // DCW_SF
  r[34] = 452;                                  // TmpSnk: 45.2 C
  r[37] = static_cast<std::uint16_t>(-1);       // Tmp_SF
  r[38] = 4;                                    // St: MPPT
  return r;
}

// Packs ASCII into registers, two characters per register, high byte first.
void put_string(std::vector<std::uint16_t>& regs, std::size_t offset, const std::string& s) {
  for (std::size_t i = 0; i < s.size(); i += 2) {
    const unsigned hi = static_cast<unsigned char>(s[i]);
    const unsigned lo = i + 1 < s.size() ? static_cast<unsigned char>(s[i + 1]) : 0U;
    regs[offset + i / 2] = static_cast<std::uint16_t>((hi << 8U) | lo);
  }
}

}  // namespace

TEST(SunSpecMarker, MatchesSunS) {
  EXPECT_TRUE(ss::is_marker(0x5375, 0x6E53));
  EXPECT_FALSE(ss::is_marker(0x6E53, 0x5375));
  EXPECT_FALSE(ss::is_marker(0, 0));
}

TEST(SunSpecScale, AppliesPositiveAndNegativeExponents) {
  EXPECT_EQ(ss::scale_uint16(2301, static_cast<std::uint16_t>(-1)), 230.1);
  EXPECT_EQ(ss::scale_uint16(12, 2), 1200.0);
  EXPECT_EQ(ss::scale_uint16(7, 0), 7.0);
}

TEST(SunSpecScale, Int16IsSigned) {
  EXPECT_EQ(ss::scale_int16(static_cast<std::uint16_t>(-200), 0), -200.0);
}

TEST(SunSpecScale, NotImplementedValuesAreAbsent) {
  EXPECT_FALSE(ss::scale_uint16(0xFFFF, 0).has_value());
  EXPECT_FALSE(ss::scale_int16(0x8000, 0).has_value());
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

TEST(SunSpecScale, Acc32IsHighWordFirst) {
  EXPECT_EQ(ss::scale_acc32(0x0001, 0x0000, 0), 65536.0);
  EXPECT_EQ(ss::scale_acc32(0x0000, 0x0001, 3), 1000.0);
}

TEST(SunSpecInverter, DecodesAPlausibleBlock) {
  const auto r = ss::decode_inverter(inverter_block());
  EXPECT_EQ(r.model_id, 101);
  EXPECT_EQ(r.ac_current_a, 12.34);
  EXPECT_EQ(r.ac_voltage_an_v, 230.1);
  EXPECT_EQ(r.ac_power_w, 2840.0);
  EXPECT_EQ(r.ac_frequency_hz, 50.01);
  EXPECT_EQ(r.ac_energy_wh, 65538.0);
  EXPECT_EQ(r.dc_voltage_v, 380.5);
  EXPECT_EQ(r.dc_power_w, 2950.0);
  EXPECT_EQ(r.heat_sink_temp_c, 45.2);
  EXPECT_EQ(r.state, ss::OperatingState::Mppt);
}

TEST(SunSpecInverter, UnimplementedPointStaysAbsent) {
  auto regs = inverter_block();
  regs[34] = 0x8000;  // TmpSnk not implemented
  const auto r = ss::decode_inverter(regs);
  EXPECT_FALSE(r.heat_sink_temp_c.has_value());
  EXPECT_TRUE(r.ac_power_w.has_value());
}

TEST(SunSpecInverter, UnknownStateIsAbsent) {
  auto regs = inverter_block();
  regs[38] = 0xFFFF;
  EXPECT_FALSE(ss::decode_inverter(regs).state.has_value());
  regs[38] = 9;
  EXPECT_FALSE(ss::decode_inverter(regs).state.has_value());
}

TEST(SunSpecInverter, RejectsWrongModel) {
  auto regs = inverter_block();
  regs[0] = 160;
  EXPECT_THROW(ss::decode_inverter(regs), ss::DecodeError);
}

TEST(SunSpecInverter, RejectsWrongLength) {
  auto regs = inverter_block();
  regs[1] = 49;
  EXPECT_THROW(ss::decode_inverter(regs), ss::DecodeError);
}

TEST(SunSpecInverter, RejectsShortRead) {
  auto regs = inverter_block();
  regs.pop_back();
  EXPECT_THROW(ss::decode_inverter(regs), ss::DecodeError);
}

TEST(SunSpecCommon, DecodesStringsAndTrimsPadding) {
  std::vector<std::uint16_t> regs(ss::kCommonReadCount, 0);
  regs[0] = 1;
  regs[1] = ss::kCommonLength;
  put_string(regs, 2, "SolarEdge ");
  put_string(regs, 18, "SE5000H");
  put_string(regs, 42, "4.20.36");
  put_string(regs, 50, "7E1234AB");

  const auto c = ss::decode_common(regs);
  EXPECT_EQ(c.manufacturer, "SolarEdge");
  EXPECT_EQ(c.model, "SE5000H");
  EXPECT_EQ(c.version, "4.20.36");
  EXPECT_EQ(c.serial_number, "7E1234AB");
}

TEST(SunSpecCommon, RejectsWrongModel) {
  std::vector<std::uint16_t> regs(ss::kCommonReadCount, 0);
  regs[0] = 2;
  regs[1] = ss::kCommonLength;
  EXPECT_THROW(ss::decode_common(regs), ss::DecodeError);
}
