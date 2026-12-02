#include "sunspec.hpp"

#include <cmath>

namespace bridge::sunspec {

namespace {

constexpr std::uint16_t kUnimplInt16 = 0x8000;
constexpr std::uint16_t kUnimplUint16 = 0xFFFF;

// Scale factors outside this range do not occur on real devices; treating
// them as invalid stops a corrupt register from producing values like 1e30.
constexpr int kMaxScaleExponent = 10;

// Register offsets from the start of each block (the ID register).
// The tests place values at the offsets from the official SunSpec model files.
namespace co {
constexpr std::size_t kMn = 2;
constexpr std::size_t kMd = 18;
constexpr std::size_t kVr = 42;
constexpr std::size_t kSn = 50;
}  // namespace co

namespace inv {
constexpr std::size_t kA = 2;
constexpr std::size_t kASf = 6;
constexpr std::size_t kPhVphA = 10;
constexpr std::size_t kVSf = 13;
constexpr std::size_t kW = 14;
constexpr std::size_t kWSf = 15;
constexpr std::size_t kHz = 16;
constexpr std::size_t kHzSf = 17;
constexpr std::size_t kWh = 24;  // two registers, high word first
constexpr std::size_t kWhSf = 26;
constexpr std::size_t kDcv = 29;
constexpr std::size_t kDcvSf = 30;
constexpr std::size_t kDcw = 31;
constexpr std::size_t kDcwSf = 32;
constexpr std::size_t kTmpSnk = 34;
constexpr std::size_t kTmpSf = 37;
constexpr std::size_t kSt = 38;
}  // namespace inv

// Registers arrive as uint16; int16 points reuse the same bits.
// static_cast between same-size integers is well defined since C++20 and
// implementation-defined (two's complement on every target we build) before.
std::int16_t as_int16(std::uint16_t raw) { return static_cast<std::int16_t>(raw); }

std::optional<int> exponent(std::uint16_t sf) {
  if (sf == kUnimplInt16) {
    return std::nullopt;
  }
  const int e = as_int16(sf);
  if (e < -kMaxScaleExponent || e > kMaxScaleExponent) {
    return std::nullopt;
  }
  return e;
}

// Dividing for negative exponents keeps 2301 * 10^-1 exactly 230.1;
// multiplying by 0.1 would give 230.10000000000002.
double apply(double value, int e) {
  const double factor = std::pow(10.0, std::abs(e));
  return e < 0 ? value / factor : value * factor;
}

}  // namespace

bool is_marker(std::uint16_t hi, std::uint16_t lo) { return hi == kMarkerHi && lo == kMarkerLo; }

std::optional<double> scale_uint16(std::uint16_t raw, std::uint16_t sf) {
  const auto e = exponent(sf);
  if (!e || raw == kUnimplUint16) {
    return std::nullopt;
  }
  return apply(raw, *e);
}

std::optional<double> scale_int16(std::uint16_t raw, std::uint16_t sf) {
  const auto e = exponent(sf);
  if (!e || raw == kUnimplInt16) {
    return std::nullopt;
  }
  return apply(as_int16(raw), *e);
}

std::optional<double> scale_acc32(std::uint16_t hi, std::uint16_t lo, std::uint16_t sf) {
  const auto e = exponent(sf);
  const std::uint32_t raw = (std::uint32_t{hi} << 16U) | lo;
  // SunSpec uses 0 as "not implemented" for accumulators. A real inverter that
  // has never produced energy is indistinguishable; for a lifetime counter
  // that is acceptable.
  if (!e || raw == 0) {
    return std::nullopt;
  }
  return apply(raw, *e);
}

std::string decode_string(const std::vector<std::uint16_t>& regs, std::size_t offset,
                          std::size_t count) {
  if (offset + count > regs.size()) {
    throw DecodeError("string runs past the end of the block");
  }
  std::string out;
  out.reserve(count * 2);
  for (std::size_t i = offset; i < offset + count; ++i) {
    out.push_back(static_cast<char>(regs[i] >> 8U));
    out.push_back(static_cast<char>(regs[i] & 0xFFU));
  }
  // Strings are NUL-padded; some devices pad with spaces instead.
  const auto end = out.find_last_not_of(std::string("\0 ", 2));
  out.erase(end == std::string::npos ? 0 : end + 1);
  return out;
}

CommonBlock decode_common(const std::vector<std::uint16_t>& regs) {
  if (regs.size() < kCommonReadCount) {
    throw DecodeError("common block too short");
  }
  if (regs[0] != 1 || (regs[1] != kCommonLength && regs[1] != kCommonLength + 1)) {
    throw DecodeError("not a SunSpec common block (model 1, length 65 or 66)");
  }
  return CommonBlock{
      decode_string(regs, co::kMn, 16),
      decode_string(regs, co::kMd, 16),
      decode_string(regs, co::kVr, 8),
      decode_string(regs, co::kSn, 16),
  };
}

InverterReading decode_inverter(const std::vector<std::uint16_t>& regs) {
  if (regs.size() < kInverterReadCount) {
    throw DecodeError("inverter block too short");
  }
  const std::uint16_t id = regs[0];
  if (id != 101 && id != 102 && id != 103) {
    throw DecodeError("not a SunSpec inverter block (model 101/102/103)");
  }
  if (regs[1] != kInverterLength) {
    throw DecodeError("unexpected inverter block length");
  }

  InverterReading r;
  r.model_id = id;
  r.ac_current_a = scale_uint16(regs[inv::kA], regs[inv::kASf]);
  r.ac_voltage_an_v = scale_uint16(regs[inv::kPhVphA], regs[inv::kVSf]);
  r.ac_power_w = scale_int16(regs[inv::kW], regs[inv::kWSf]);
  r.ac_frequency_hz = scale_uint16(regs[inv::kHz], regs[inv::kHzSf]);
  r.ac_energy_wh = scale_acc32(regs[inv::kWh], regs[inv::kWh + 1], regs[inv::kWhSf]);
  r.dc_voltage_v = scale_uint16(regs[inv::kDcv], regs[inv::kDcvSf]);
  r.dc_power_w = scale_int16(regs[inv::kDcw], regs[inv::kDcwSf]);
  r.heat_sink_temp_c = scale_int16(regs[inv::kTmpSnk], regs[inv::kTmpSf]);

  const std::uint16_t st = regs[inv::kSt];
  if (st >= 1 && st <= 8) {
    r.state = static_cast<OperatingState>(st);
  }
  return r;
}

}  // namespace bridge::sunspec
