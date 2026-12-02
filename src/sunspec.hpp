#pragma once

// Decoding of SunSpec register blocks into engineering values.
// Pure functions: no I/O, so everything here is unit-testable without a device.
// Register sources: README.md.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace bridge::sunspec {

inline constexpr std::uint16_t kMarkerAddress = 40000;
inline constexpr std::uint16_t kCommonAddress = 40002;
// SolarEdge reports 65; the SunSpec model adds a pad register (66).
inline constexpr std::uint16_t kCommonLength = 65;
inline constexpr std::size_t kCommonReadCount = 2 + kCommonLength;

inline constexpr std::uint16_t kInverterAddress = 40069;
inline constexpr std::uint16_t kInverterLength = 50;
// Header (ID, L) plus every point up to and including StVnd.
// The event bitfields after StVnd are not read.
inline constexpr std::size_t kInverterReadCount = 40;

// The "SunS" marker as two big-endian registers.
inline constexpr std::uint16_t kMarkerHi = 0x5375;
inline constexpr std::uint16_t kMarkerLo = 0x6E53;

enum class OperatingState : std::uint16_t {
  Off = 1,
  Sleeping = 2,
  Starting = 3,
  Mppt = 4,
  Throttled = 5,
  ShuttingDown = 6,
  Fault = 7,
  Standby = 8,
};

struct CommonBlock {
  std::string manufacturer;
  std::string model;
  std::string version;
  std::string serial_number;
};

// Every value is optional: a device may leave any point unimplemented, and an
// absent value must reach MQTT as absent, not as 0 or -32768.
struct InverterReading {
  std::uint16_t model_id = 0;
  std::optional<double> ac_current_a;
  std::optional<double> ac_voltage_an_v;
  std::optional<double> ac_power_w;
  std::optional<double> ac_frequency_hz;
  std::optional<double> ac_energy_wh;
  std::optional<double> dc_voltage_v;
  std::optional<double> dc_power_w;
  std::optional<double> heat_sink_temp_c;
  std::optional<OperatingState> state;
};

// Thrown when a block is not what the address promised: wrong model id,
// wrong length, or too few registers. The caller must not publish anything
// from such a read.
class DecodeError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

bool is_marker(std::uint16_t hi, std::uint16_t lo);

// `regs` starts at kCommonAddress.
CommonBlock decode_common(const std::vector<std::uint16_t>& regs);

// `regs` starts at kInverterAddress.
InverterReading decode_inverter(const std::vector<std::uint16_t>& regs);

// Building blocks, public so the tests can pin down the edge cases.
// Each returns nullopt when the value or its scale factor is not implemented.
std::optional<double> scale_uint16(std::uint16_t raw, std::uint16_t sf);
std::optional<double> scale_int16(std::uint16_t raw, std::uint16_t sf);
std::optional<double> scale_acc32(std::uint16_t hi, std::uint16_t lo, std::uint16_t sf);
std::string decode_string(const std::vector<std::uint16_t>& regs, std::size_t offset,
                          std::size_t count);

}  // namespace bridge::sunspec
