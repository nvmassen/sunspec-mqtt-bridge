#include "guard_rails.hpp"

#include <algorithm>
#include <ratio>
#include <stdexcept>

namespace bridge {

Reachability::Reachability(Config config) : config_(config) {
  if (config.failures_to_offline < 1 || config.backoff_base <= std::chrono::milliseconds::zero() ||
      config.backoff_base > config.backoff_max) {
    throw std::invalid_argument(
        "Reachability: needs failures_to_offline >= 1 and 0 < backoff_base <= backoff_max");
  }
}

void Reachability::on_success(Clock::time_point /*now*/) {
  failures_ = 0;
  succeeded_ = true;
}

void Reachability::on_failure(Clock::time_point now) {
  if (failures_ < config_.failures_to_offline) {
    ++failures_;
    if (failures_ < config_.failures_to_offline) {
      return;
    }
    backoff_ = config_.backoff_base;
  } else {
    backoff_ = std::min(backoff_ * 2, config_.backoff_max);
  }
  retry_at_ = now + backoff_;
}

Link Reachability::state() const {
  if (!succeeded_ || failures_ >= config_.failures_to_offline) {
    return Link::Offline;
  }
  return failures_ > 0 ? Link::Suspect : Link::Online;
}

bool Reachability::should_attempt(Clock::time_point now) const {
  return failures_ < config_.failures_to_offline || now >= retry_at_;
}

ReadingGuard::ReadingGuard(Config config) : config_(config) {
  // `!(x > 0)` also rejects NaN.
  if (config.max_gap <= std::chrono::milliseconds::zero() ||
      config.max_gap >= config.frozen_after ||
      config.frozen_after >= config.frozen_after_any_state || !(config.max_power_w > 0) ||
      !(config.grid.min_hz < config.grid.max_hz) || !(config.grid.min_v < config.grid.max_v)) {
    throw std::invalid_argument(
        "ReadingGuard: needs 0 < max_gap < frozen_after < frozen_after_any_state, "
        "max_power_w > 0 and min < max in grid");
  }
}

Verdict ReadingGuard::check(const std::vector<std::uint16_t>& raw,
                            const sunspec::InverterReading& reading, Clock::time_point now) {
  // Every read extends or ends the run, whatever the verdict, so a run never
  // spans a read that differed.
  const bool repeated =
      !last_raw_.empty() && raw == last_raw_ && now - last_seen_ <= config_.max_gap;
  last_seen_ = now;
  if (!repeated) {
    last_raw_ = raw;
    same_since_ = now;
  }

  // A sleeping or faulted inverter legitimately holds every register still,
  // but not for a whole day.
  const bool producing = reading.state == sunspec::OperatingState::Mppt ||
                         reading.state == sunspec::OperatingState::Throttled;
  const auto run = now - same_since_;
  if ((producing && run > config_.frozen_after) || run > config_.frozen_after_any_state) {
    return Verdict::Frozen;
  }

  // The inverter must disconnect without delay outside the grid limits, so
  // "producing" next to such a value means the registers disagree. A poll that
  // lands on a dip the inverter rides through costs one refused reading.
  const auto outside = [](const std::optional<double>& v, double lo, double hi) {
    return v && (*v < lo || *v > hi);
  };
  const GridLimits& grid = config_.grid;
  if (producing && (outside(reading.ac_voltage_an_v, grid.min_v, grid.max_v) ||
                    outside(reading.ac_frequency_hz, grid.min_hz, grid.max_hz))) {
    return Verdict::Impossible;
  }

  if (reading.ac_energy_wh) {
    if (accepted_energy_wh_) {
      // The counter moves in steps and isn't sampled the instant we read it,
      // so allow one extra minute at full power.
      constexpr auto kSlack = std::chrono::minutes(1);
      const auto hours =
          std::chrono::duration<double, std::ratio<3600>>(now - accepted_at_ + kSlack);
      const double rise = *reading.ac_energy_wh - *accepted_energy_wh_;
      if (rise < 0 || rise > config_.max_power_w * hours.count()) {
        return Verdict::Impossible;
      }
    }
    accepted_energy_wh_ = reading.ac_energy_wh;
    accepted_at_ = now;
  }
  return Verdict::Accept;
}

void drop_implausible(sunspec::InverterReading& reading, const GridLimits& limits) {
  const auto& hz = reading.ac_frequency_hz;
  if (hz && (*hz < limits.min_hz || *hz > limits.max_hz)) {
    reading.ac_frequency_hz.reset();
  }
}

}  // namespace bridge
