#include "guard_rails.hpp"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <ostream>
#include <stdexcept>
#include <vector>

// GoogleTest uses these to print the values in a failure message. It finds them
// by argument-dependent lookup, which only searches namespace bridge itself,
// not an anonymous namespace inside it.
namespace bridge {
// NOLINTNEXTLINE(misc-use-anonymous-namespace)
static void PrintTo(Link link, std::ostream* os) {
  constexpr std::array<const char*, 3> kNames{"Online", "Suspect", "Offline"};
  *os << kNames.at(static_cast<std::size_t>(link));
}
// NOLINTNEXTLINE(misc-use-anonymous-namespace)
static void PrintTo(Verdict verdict, std::ostream* os) {
  constexpr std::array<const char*, 3> kNames{"Accept", "Frozen", "Impossible"};
  *os << kNames.at(static_cast<std::size_t>(verdict));
}
}  // namespace bridge

using namespace std::chrono_literals;
using bridge::Link;
using bridge::Reachability;
using bridge::ReadingGuard;
using bridge::Verdict;
namespace ss = bridge::sunspec;

namespace {

// Any fixed point works: only differences between time points matter.
constexpr bridge::Clock::time_point t0{};

Reachability::Config reachability_config() {
  Reachability::Config c;
  c.failures_to_offline = 3;
  c.backoff_base = 1s;
  c.backoff_max = 4s;
  return c;
}

Reachability reachability() { return Reachability(reachability_config()); }

// A reading in the given state with the given lifetime energy, and a register
// block that changes whenever `marker` changes.
struct Sample {
  std::vector<std::uint16_t> raw;
  ss::InverterReading reading;
};

Sample sample(ss::OperatingState state, double energy_wh, std::uint16_t marker = 0) {
  Sample s{std::vector<std::uint16_t>(ss::kInverterReadCount, 0), {}};
  s.raw[2] = marker;
  s.reading.state = state;
  s.reading.ac_energy_wh = energy_wh;
  return s;
}

}  // namespace

TEST(Reachability, StartsOfflineUntilTheFirstSuccess) {
  auto r = reachability();
  EXPECT_EQ(r.state(), Link::Offline);
  r.on_success(t0);
  EXPECT_EQ(r.state(), Link::Online);
}

TEST(Reachability, OneFailureMakesTheLinkSuspect) {
  auto r = reachability();
  r.on_success(t0);
  r.on_failure(t0 + 1s);
  EXPECT_EQ(r.state(), Link::Suspect);
}

TEST(Reachability, ThreeFailuresInARowMakeItOffline) {
  auto r = reachability();
  r.on_success(t0);
  r.on_failure(t0 + 1s);
  r.on_failure(t0 + 2s);
  EXPECT_EQ(r.state(), Link::Suspect);
  r.on_failure(t0 + 3s);
  EXPECT_EQ(r.state(), Link::Offline);
}

TEST(Reachability, NoBackoffBeforeOffline) {
  auto r = reachability();
  r.on_success(t0);
  r.on_failure(t0);
  EXPECT_TRUE(r.should_attempt(t0));
}

TEST(Reachability, BackoffDoublesWhileOfflineUpToTheCap) {
  auto r = reachability();
  r.on_failure(t0);
  r.on_failure(t0);
  r.on_failure(t0);  // offline: wait 1s
  EXPECT_FALSE(r.should_attempt(t0 + 999ms));
  EXPECT_TRUE(r.should_attempt(t0 + 1s));

  const auto t1 = t0 + 1s;
  r.on_failure(t1);  // wait 2s
  EXPECT_FALSE(r.should_attempt(t1 + 1999ms));
  EXPECT_TRUE(r.should_attempt(t1 + 2s));

  const auto t2 = t1 + 2s;
  r.on_failure(t2);  // wait 4s, the cap
  EXPECT_TRUE(r.should_attempt(t2 + 4s));

  const auto t3 = t2 + 4s;
  r.on_failure(t3);  // still 4s
  EXPECT_FALSE(r.should_attempt(t3 + 3999ms));
  EXPECT_TRUE(r.should_attempt(t3 + 4s));
}

TEST(Reachability, SuccessEndsTheBackoff) {
  auto r = reachability();
  r.on_failure(t0);
  r.on_failure(t0);
  r.on_failure(t0);
  r.on_success(t0 + 1s);
  EXPECT_EQ(r.state(), Link::Online);
  r.on_failure(t0 + 2s);
  EXPECT_TRUE(r.should_attempt(t0 + 2s));
}

namespace {

// Short times, so a test can step through a whole run.
ReadingGuard::Config guard_config() {
  ReadingGuard::Config c;
  c.frozen_after = 60s;
  c.frozen_after_any_state = 20min;
  c.max_gap = 10s;
  c.max_power_w = 3600.0;  // the energy counter rises at most 1 Wh per second
  return c;
}

ReadingGuard guard() { return ReadingGuard(guard_config()); }

// Checks `s` every 10 s from `from` through `to` and returns the last verdict.
Verdict repeat(ReadingGuard& g, const Sample& s, bridge::Clock::time_point from,
               bridge::Clock::time_point to) {
  Verdict v = Verdict::Accept;
  for (auto t = from; t <= to; t += 10s) {
    v = g.check(s.raw, s.reading, t);
  }
  return v;
}

}  // namespace

TEST(ReadingGuard, AcceptsChangingReadings) {
  auto g = guard();
  for (std::uint16_t i = 0; i < 20; ++i) {
    const auto s = sample(ss::OperatingState::Mppt, 1000.0 + i, i);
    EXPECT_EQ(g.check(s.raw, s.reading, t0 + i * 10s), Verdict::Accept);
  }
}

TEST(ReadingGuard, IdenticalBlocksWhileProducingBecomeFrozen) {
  auto g = guard();
  const auto s = sample(ss::OperatingState::Mppt, 1000.0);
  EXPECT_EQ(repeat(g, s, t0, t0 + 60s), Verdict::Accept);
  EXPECT_EQ(g.check(s.raw, s.reading, t0 + 70s), Verdict::Frozen);
}

TEST(ReadingGuard, IdenticalBlocksWhileSleepingAreNormal) {
  auto g = guard();
  const auto s = sample(ss::OperatingState::Sleeping, 1000.0);
  EXPECT_EQ(repeat(g, s, t0, t0 + 10min), Verdict::Accept);
}

// A Modbus stack that hangs while the inverter sleeps would otherwise serve
// "0 W, sleeping" forever.
TEST(ReadingGuard, IdenticalBlocksInAnyStateBecomeFrozenEventually) {
  auto g = guard();
  const auto s = sample(ss::OperatingState::Sleeping, 1000.0);
  EXPECT_EQ(repeat(g, s, t0, t0 + 20min), Verdict::Accept);
  EXPECT_EQ(g.check(s.raw, s.reading, t0 + 20min + 10s), Verdict::Frozen);
}

TEST(ReadingGuard, FrozenEndsWhenTheRegistersChange) {
  auto g = guard();
  const auto stuck = sample(ss::OperatingState::Mppt, 1000.0);
  ASSERT_EQ(repeat(g, stuck, t0, t0 + 70s), Verdict::Frozen);
  const auto moving = sample(ss::OperatingState::Mppt, 1001.0, 1);
  EXPECT_EQ(g.check(moving.raw, moving.reading, t0 + 80s), Verdict::Accept);
}

// Reads fail during an outage; coming back with the same block is not
// evidence of a freeze, so the run starts again.
TEST(ReadingGuard, AGapBetweenReadsStartsANewRun) {
  auto g = guard();
  const auto s = sample(ss::OperatingState::Mppt, 1000.0);
  EXPECT_EQ(g.check(s.raw, s.reading, t0), Verdict::Accept);
  EXPECT_EQ(g.check(s.raw, s.reading, t0 + 2min), Verdict::Accept);
}

TEST(ReadingGuard, EnergyGoingDownIsImpossible) {
  auto g = guard();
  const auto before = sample(ss::OperatingState::Mppt, 1000.0, 1);
  const auto after = sample(ss::OperatingState::Mppt, 999.0, 2);
  EXPECT_EQ(g.check(before.raw, before.reading, t0), Verdict::Accept);
  EXPECT_EQ(g.check(after.raw, after.reading, t0 + 10s), Verdict::Impossible);
}

// An impossible reading must not become the new reference, or one corrupt
// read would make every correct one after it look impossible.
TEST(ReadingGuard, ImpossibleReadingIsNotTheNewReference) {
  auto g = guard();
  const auto good = sample(ss::OperatingState::Mppt, 1000.0, 1);
  const auto corrupt = sample(ss::OperatingState::Mppt, 5.0, 2);
  const auto next = sample(ss::OperatingState::Mppt, 900.0, 3);
  EXPECT_EQ(g.check(good.raw, good.reading, t0), Verdict::Accept);
  EXPECT_EQ(g.check(corrupt.raw, corrupt.reading, t0 + 10s), Verdict::Impossible);
  // Still below the last accepted 1000 Wh, so still impossible.
  EXPECT_EQ(g.check(next.raw, next.reading, t0 + 20s), Verdict::Impossible);
}

// A corrupt read far above the truth must not become the reference, or every
// correct read after it would look like the counter went down.
TEST(ReadingGuard, EnergyRisingFasterThanMaxPowerIsImpossible) {
  auto g = guard();
  const auto good = sample(ss::OperatingState::Mppt, 1000.0, 1);
  // 10 s plus the one-minute slack at 1 Wh/s allows 70 Wh.
  const auto spike = sample(ss::OperatingState::Mppt, 1071.0, 2);
  // 40 Wh in 20 s: more than 1 Wh/s, but within the slack.
  const auto next = sample(ss::OperatingState::Mppt, 1040.0, 3);
  EXPECT_EQ(g.check(good.raw, good.reading, t0), Verdict::Accept);
  EXPECT_EQ(g.check(spike.raw, spike.reading, t0 + 10s), Verdict::Impossible);
  EXPECT_EQ(g.check(next.raw, next.reading, t0 + 20s), Verdict::Accept);
}

// Registers that contradict each other: the inverter would have disconnected.
TEST(ReadingGuard, ProducingOutsideTheFrequencyLimitsIsImpossible) {
  auto g = guard();
  auto s = sample(ss::OperatingState::Mppt, 1000.0, 1);
  s.reading.ac_frequency_hz = 50.0;
  EXPECT_EQ(g.check(s.raw, s.reading, t0), Verdict::Accept);
  for (const double hz : {47.4, 51.6}) {
    auto bad = s;
    bad.reading.ac_frequency_hz = hz;
    EXPECT_EQ(g.check(bad.raw, bad.reading, t0 + 10s), Verdict::Impossible) << hz << " Hz";
  }
  // Not connected, so not bound by the limits: 0 Hz at night is normal.
  auto sleeping = sample(ss::OperatingState::Sleeping, 1000.0, 2);
  sleeping.reading.ac_frequency_hz = 0.0;
  EXPECT_EQ(g.check(sleeping.raw, sleeping.reading, t0 + 20s), Verdict::Accept);
}

// Without configured limits, 133 V (phase to neutral on a 3x230 V network)
// must not refuse every reading.
TEST(ReadingGuard, VoltageIsOnlyCheckedWhenConfigured) {
  auto s = sample(ss::OperatingState::Mppt, 1000.0, 1);
  s.reading.ac_voltage_an_v = 133.0;
  EXPECT_EQ(guard().check(s.raw, s.reading, t0), Verdict::Accept);

  auto config = guard_config();
  config.voltage = bridge::VoltageLimits{184.0, 264.5};
  ReadingGuard g(config);
  EXPECT_EQ(g.check(s.raw, s.reading, t0), Verdict::Impossible);
  s.reading.ac_voltage_an_v = 264.6;
  EXPECT_EQ(g.check(s.raw, s.reading, t0 + 10s), Verdict::Impossible);
  s.reading.ac_voltage_an_v = 230.0;
  EXPECT_EQ(g.check(s.raw, s.reading, t0 + 20s), Verdict::Accept);
}

namespace {

// Builds a Guard from `config` after `change` broke one field.
template <typename Guard, typename Change>
bool rejects(typename Guard::Config config, Change change) {
  change(config);
  try {
    [[maybe_unused]] const Guard guard(config);
  } catch (const std::invalid_argument&) {
    return true;
  }
  return false;
}

}  // namespace

TEST(GuardConfig, RejectsSettingsThatCannotWork) {
  const auto r = reachability_config();
  EXPECT_FALSE(rejects<Reachability>(r, [](auto&) {}));
  EXPECT_TRUE(rejects<Reachability>(r, [](auto& c) { c.failures_to_offline = 0; }));
  EXPECT_TRUE(rejects<Reachability>(r, [](auto& c) { c.backoff_base = 0s; }));
  EXPECT_TRUE(rejects<Reachability>(r, [](auto& c) { c.backoff_base = c.backoff_max + 1s; }));

  const auto g = guard_config();
  EXPECT_FALSE(rejects<ReadingGuard>(g, [](auto&) {}));
  EXPECT_TRUE(rejects<ReadingGuard>(g, [](auto& c) { c.max_gap = 0s; }));
  EXPECT_TRUE(rejects<ReadingGuard>(g, [](auto& c) { c.max_gap = c.frozen_after; }));
  EXPECT_TRUE(rejects<ReadingGuard>(g, [](auto& c) { c.frozen_after = c.frozen_after_any_state; }));
  EXPECT_TRUE(rejects<ReadingGuard>(g, [](auto& c) { c.max_power_w = 0.0; }));
  EXPECT_TRUE(rejects<ReadingGuard>(g, [](auto& c) { c.frequency = {51.5, 47.5}; }));
  EXPECT_TRUE(
      rejects<ReadingGuard>(g, [](auto& c) { c.voltage = bridge::VoltageLimits{264.5, 184.0}; }));
}
