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

Reachability reachability() { return Reachability({3, 1s, 4s}); }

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

// --- Reachability ----------------------------------------------------------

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

// --- ReadingGuard ----------------------------------------------------------

namespace {

// Frozen after 60 s of identical blocks while producing, 20 min in any state;
// reads at most 10 s apart are one run.
// 3600 W: the energy counter rises at most 1 Wh per second.
ReadingGuard guard() { return ReadingGuard({60s, 20min, 10s, 3600.0, {}}); }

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
// At night 0 V is normal.
TEST(ReadingGuard, ProducingOutsideTheGridLimitsIsImpossible) {
  auto g = guard();
  auto s = sample(ss::OperatingState::Mppt, 1000.0, 1);
  s.reading.ac_voltage_an_v = 230.0;
  s.reading.ac_frequency_hz = 50.0;
  EXPECT_EQ(g.check(s.raw, s.reading, t0), Verdict::Accept);

  auto low_v = s;
  low_v.reading.ac_voltage_an_v = 183.9;
  auto high_v = s;
  high_v.reading.ac_voltage_an_v = 264.6;
  auto low_hz = s;
  low_hz.reading.ac_frequency_hz = 47.4;
  auto high_hz = s;
  high_hz.reading.ac_frequency_hz = 51.6;
  for (const auto& bad : {low_v, high_v, low_hz, high_hz}) {
    EXPECT_EQ(g.check(bad.raw, bad.reading, t0 + 10s), Verdict::Impossible);
  }

  auto sleeping = sample(ss::OperatingState::Sleeping, 1000.0, 2);
  sleeping.reading.ac_voltage_an_v = 0.0;
  EXPECT_EQ(g.check(sleeping.raw, sleeping.reading, t0 + 20s), Verdict::Accept);
}

TEST(GuardConfig, RejectsSettingsThatCannotWork) {
  EXPECT_THROW(Reachability({0, 1s, 4s}), std::invalid_argument);
  EXPECT_THROW(Reachability({3, 0s, 4s}), std::invalid_argument);
  EXPECT_THROW(Reachability({3, 5s, 4s}), std::invalid_argument);
  EXPECT_THROW(ReadingGuard({60s, 20min, 0s, 3600.0, {}}), std::invalid_argument);
  EXPECT_THROW(ReadingGuard({60s, 20min, 60s, 3600.0, {}}), std::invalid_argument);
  EXPECT_THROW(ReadingGuard({60s, 60s, 10s, 3600.0, {}}), std::invalid_argument);
  EXPECT_THROW(ReadingGuard({60s, 20min, 10s, 0.0, {}}), std::invalid_argument);
  EXPECT_THROW(ReadingGuard({60s, 20min, 10s, 3600.0, {51.5, 47.5, 184.0, 264.5}}),
               std::invalid_argument);
}

TEST(DropImplausible, ClearsFrequencyOutsideGridLimits) {
  const bridge::GridLimits limits;
  ss::InverterReading r;
  r.ac_frequency_hz = 51.6;
  r.ac_power_w = 2840.0;
  bridge::drop_implausible(r, limits);
  EXPECT_FALSE(r.ac_frequency_hz.has_value());
  EXPECT_EQ(r.ac_power_w, 2840.0);

  r.ac_frequency_hz = 47.4;
  bridge::drop_implausible(r, limits);
  EXPECT_FALSE(r.ac_frequency_hz.has_value());

  r.ac_frequency_hz = 51.5;
  bridge::drop_implausible(r, limits);
  EXPECT_EQ(r.ac_frequency_hz, 51.5);
}
