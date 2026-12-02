#pragma once

// Decides whether the inverter can be trusted: is it reachable, and is what it
// reports current and possible. No I/O and no clock reads: time is passed in,
// so tests can step through minutes without sleeping.

#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>

#include "sunspec.hpp"

namespace bridge {

using Clock = std::chrono::steady_clock;

enum class Link : std::uint8_t {
  Online,   // last read succeeded
  Suspect,  // some reads failed, fewer than the offline threshold
  Offline,  // no successful read yet, or too many failures in a row
};

// Tracks consecutive read failures and spaces out reconnect attempts.
// A Modbus exception reply counts as a success: the device answered.
class Reachability {
 public:
  struct Config {
    int failures_to_offline = 3;
    std::chrono::milliseconds backoff_base{1000};
    std::chrono::milliseconds backoff_max{60000};
  };

  // Throws std::invalid_argument for a config that cannot work, e.g.
  // failures_to_offline 0, which would retry in a tight loop.
  explicit Reachability(Config config);

  void on_success(Clock::time_point now);
  void on_failure(Clock::time_point now);

  [[nodiscard]] Link state() const;
  // False while backing off. Before the link is Offline there is no backoff:
  // the next regular poll may try again.
  [[nodiscard]] bool should_attempt(Clock::time_point now) const;

 private:
  Config config_;
  int failures_ = 0;  // in a row; stops counting at failures_to_offline
  bool succeeded_ = false;
  std::chrono::milliseconds backoff_{0};
  Clock::time_point retry_at_;
};

// Where an inverter must disconnect without delay. Defaults: Belgium, units
// <= 30 kVA, Synergrid C10/11 ed. 2.3 Annex C.1 Table 8.
struct FrequencyLimits {
  double min_hz = 47.5;
  double max_hz = 51.5;
};

// Phase-to-neutral. No default, because the right values depend on the network:
// on 3N400 V, C10/11 Table 8 gives 184..264.5 V (Un - 20 % / + 15 %; its
// 10-minute mean of 253 V doesn't apply to one reading). On 3x230 V, common in
// Belgium, a three-phase inverter reports about 133 V there.
struct VoltageLimits {
  double min_v{};
  double max_v{};
};

enum class Verdict : std::uint8_t {
  Accept,
  Frozen,      // same registers for too long (see Config)
  Impossible,  // energy went down or rose too fast, or producing outside the limits
};

// Judges each successful read against the ones before it.
class ReadingGuard {
 public:
  struct Config {
    // Measured in time, not in reads, so it doesn't change with the poll
    // interval. Generous on purpose: while producing, power and current move
    // every few seconds, so a block that stays bit-identical this long is stale.
    std::chrono::milliseconds frozen_after{std::chrono::minutes(15)};
    // In any state: a real inverter wakes at sunrise, even when overcast, so a
    // block identical for a whole day is a hung Modbus stack, not a long night.
    std::chrono::milliseconds frozen_after_any_state{std::chrono::hours(24)};
    // A longer break between two reads starts a new run: reads fail during an
    // outage, and a device that comes back with the block it had before is no
    // evidence that it froze. Must be longer than the poll interval.
    std::chrono::milliseconds max_gap{std::chrono::minutes(1)};
    // The inverter's nameplate AC power; no default, it depends on the device.
    // Bounds how fast the energy counter can rise, so one corrupt read far
    // above the truth cannot become the reference.
    double max_power_w = 0;
    FrequencyLimits frequency;
    std::optional<VoltageLimits> voltage;  // not checked when absent
  };

  // Throws std::invalid_argument unless
  // 0 < max_gap < frozen_after < frozen_after_any_state,
  // max_power_w > 0 and both limit ranges are non-empty.
  explicit ReadingGuard(Config config);

  // `raw` is the register block `reading` was decoded from, read at `now`.
  Verdict check(const std::vector<std::uint16_t>& raw, const sunspec::InverterReading& reading,
                Clock::time_point now);

 private:
  Config config_;
  std::vector<std::uint16_t> last_raw_;
  Clock::time_point same_since_;
  Clock::time_point last_seen_;
  std::optional<double> accepted_energy_wh_;  // from the last accepted reading
  Clock::time_point accepted_at_;
};

}  // namespace bridge
