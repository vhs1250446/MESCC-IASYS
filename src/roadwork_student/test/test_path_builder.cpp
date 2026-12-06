// Invariant tests for path_builder (team_docs/PLAN_NODE.md "Path and speed").
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include "roadwork_student/path_builder.hpp"

using namespace roadwork_student;
using namespace roadwork_student::path_const;

namespace {

const PlanParams kParams{};  // the graded defaults

Geometry nominal(double shift = 0.0) {
  return Geometry{25.0, 42.0 + shift, 49.0 + shift, 68.0 + shift, 4.0};
}

struct Built {
  std::vector<PlanPoint> path;
  std::size_t entry_stop;
};

// Path with speeds; `stop` = true puts the stop at the entry stop point.
Built build(const Geometry & g, bool stop, double v_max = 3.8) {
  Built b;
  b.entry_stop = build_path(g, kParams, b.path);
  set_speeds(b.path, v_max, stop ? b.entry_stop : kNoStop, kParams.a_dec);
  return b;
}

// Signed curvature at every point (Menger, three-point circle); 0 at the ends.
std::vector<double> curvatures(const std::vector<PlanPoint> & path) {
  std::vector<double> k(path.size(), 0.0);
  for (std::size_t i = 1; i + 1 < path.size(); ++i) {
    const double ax = path[i].x - path[i - 1].x, ay = path[i].y - path[i - 1].y;
    const double bx = path[i + 1].x - path[i].x, by = path[i + 1].y - path[i].y;
    const double cx = path[i + 1].x - path[i - 1].x, cy = path[i + 1].y - path[i - 1].y;
    const double denom = std::hypot(ax, ay) * std::hypot(bx, by) * std::hypot(cx, cy);
    k[i] = denom > 1e-9 ? 2.0 * (ax * by - ay * bx) / denom : 0.0;
  }
  return k;
}

}  // namespace

class ShiftTest : public ::testing::TestWithParam<double> {};

TEST_P(ShiftTest, EveryStopIndexPassesTheRuntimeCheck) {
  // A failed check latches MODE_FAULT, so it must never fire on a path the
  // builder can produce: any stop index (obstacle stops can fall anywhere).
  const Geometry g = nominal(GetParam());
  ASSERT_TRUE(geometry_supported(g));
  std::vector<PlanPoint> path;
  const std::size_t entry_stop = build_path(g, kParams, path);
  EXPECT_LE(path.size(), kMaxPoints);
  EXPECT_NEAR(path[entry_stop].x, 23.8, 1e-9);
  for (std::size_t stop = 0; stop <= path.size(); ++stop) {
    const std::size_t s = stop == path.size() ? kNoStop : stop;
    set_speeds(path, 3.8, s, kParams.a_dec);
    const PathCheck c = check_path(path, g, 3.8, s);
    ASSERT_EQ(c, PathCheck::OK) << "shift=" << GetParam() << " stop=" << stop << " -> "
                                << path_check_to_string(c);
  }
}

TEST_P(ShiftTest, SpeedNeverRisesAlongThePath) {
  // PLAN_ACT_CONTRACT path rule 8. Act reads the speed only at its projection,
  // so a zero under the vehicle with faster points ahead would hold it forever.
  // Every stop index at each shift, at cruise and at a lower speed limit.
  const Geometry g = nominal(GetParam());
  std::vector<PlanPoint> path;
  build_path(g, kParams, path);
  for (double v_max : {3.8, 3.0}) {
    for (std::size_t stop = 0; stop <= path.size(); ++stop) {
      const std::size_t s = stop == path.size() ? kNoStop : stop;
      set_speeds(path, v_max, s, kParams.a_dec);
      for (std::size_t i = 0; i + 1 < path.size(); ++i) {
        ASSERT_LE(path[i + 1].speed, path[i].speed) << "shift=" << GetParam() << " v_max="
                                                    << v_max << " stop=" << stop << " i=" << i;
      }
    }
  }
}

TEST_P(ShiftTest, SteeringLimitsHoldAtTheSpeedLimit) {
  // The ramp shape is fixed up to translation, so these two limits are tested
  // here and not at runtime. Speed 4.0 m/s is the speed limit, above v_cruise.
  const auto path = build(nominal(GetParam()), false).path;
  const std::vector<double> k = curvatures(path);
  double max_steer = 0.0, max_rate = 0.0;
  for (std::size_t i = 0; i + 1 < path.size(); ++i) {
    const double ds = std::hypot(path[i + 1].x - path[i].x, path[i + 1].y - path[i].y);
    max_steer = std::max(max_steer, std::atan(kWheelbase * std::fabs(k[i])));
    // Steering rate ~ wheelbase * dkappa/ds * v.
    max_rate = std::max(max_rate, 4.0 * kWheelbase * std::fabs(k[i + 1] - k[i]) / ds);
  }
  EXPECT_LT(max_steer, kMaxSteer);
  EXPECT_LT(max_rate, kMaxSteerRate);
  EXPECT_GT(max_rate, 0.3);  // the test does see the ramps
}

TEST_P(ShiftTest, PathKeepsClearOfTheWorks) {
  // Works: two discs of radius 1.0 at (43 + shift, -1.75) and (47 + shift, -1.75).
  const double shift = GetParam();
  const auto path = build(nominal(shift), false).path;
  double clearance = 1e9;
  for (const auto & pt : path) {
    for (double cx : {43.0 + shift, 47.0 + shift}) {
      clearance = std::min(clearance, std::hypot(pt.x - cx, pt.y + 1.75) - 1.0 - kFrontOffset);
    }
  }
  EXPECT_GT(clearance, 1.5);
}

INSTANTIATE_TEST_SUITE_P(WorkShift, ShiftTest, ::testing::Values(-2.0, -1.0, 0.0, 1.0, 2.0));

TEST(PathBuilder, ExactBoundaryPoints) {
  const Built b = build(nominal(), true);
  const auto & path = b.path;
  EXPECT_DOUBLE_EQ(path[b.entry_stop].x, 23.8);
  EXPECT_DOUBLE_EQ(path[b.entry_stop].y, kOwnLaneY);
  EXPECT_DOUBLE_EQ(path[b.entry_stop].speed, 0.0);
  EXPECT_DOUBLE_EQ(path.front().x, kStartX);
  EXPECT_DOUBLE_EQ(path.back().x, kGoalX);
  EXPECT_DOUBLE_EQ(path.back().y, kGoalY);
  EXPECT_DOUBLE_EQ(path.back().speed, 0.0);
}

TEST(PathBuilder, HoldStopsFrontBeforeEntryLine) {
  for (const auto & pt : build(nominal(), true).path) {
    if (pt.speed > 0.0) {
      EXPECT_LT(pt.x + kFrontOffset, 25.0);
    }
  }
}

TEST(PathBuilder, StopPointStaysInOwnLaneAtEveryShift) {
  // At shift -2 the outbound ramp starts at x = 24, before the entry line.
  for (double shift : {-2.0, 0.0, 2.0}) {
    const Built b = build(nominal(shift), true);
    EXPECT_DOUBLE_EQ(b.path[b.entry_stop].y, kOwnLaneY) << "shift=" << shift;
  }
  EXPECT_LT(lateral_y(nominal(-2.0), 25.0) - kOwnLaneY, 0.01);
}

TEST(PathBuilder, SpeedIsAMaximumNotARamp) {
  // No acceleration pass: cruise from the first point, also where a stop was
  // just released, so every release is free of bookkeeping.
  const Built b = build(nominal(), false);
  EXPECT_DOUBLE_EQ(b.path.front().speed, 3.8);
  EXPECT_DOUBLE_EQ(b.path[b.entry_stop].speed, 3.8);
}

TEST(PathBuilder, BrakingUsesAtMostADec) {
  for (bool stop : {false, true}) {
    const auto path = build(nominal(), stop).path;
    for (std::size_t i = 0; i + 1 < path.size(); ++i) {
      const double ds = std::hypot(path[i + 1].x - path[i].x, path[i + 1].y - path[i].y);
      const double dec = (path[i].speed * path[i].speed - path[i + 1].speed * path[i + 1].speed) /
                         (2.0 * ds);
      EXPECT_LE(dec, kParams.a_dec + 1e-9) << "i=" << i;
    }
  }
}

TEST(PathBuilder, StopAtAnyIndexZeroesTheRest) {
  std::vector<PlanPoint> path;
  build_path(nominal(), kParams, path);
  set_speeds(path, 3.8, 120, kParams.a_dec);
  EXPECT_GT(path[100].speed, 0.0);
  for (std::size_t i = 120; i < path.size(); ++i) {
    EXPECT_DOUBLE_EQ(path[i].speed, 0.0);
  }
  set_speeds(path, 3.8, 0, kParams.a_dec);
  for (const auto & pt : path) {
    EXPECT_DOUBLE_EQ(pt.speed, 0.0);
  }
}

TEST(PathBuilder, FirstBlockedIndex) {
  struct Pt { double x, y; };
  const auto path = build(nominal(), false).path;
  const std::vector<Pt> none;
  EXPECT_EQ(first_blocked_index(path, 5.0, none, 1.4), kNoStop);
  // One point on the own-lane centre line at x = 15: blocks from the first
  // path point closer than 1.4 m.
  const std::vector<Pt> one{{15.0, -1.75}};
  const std::size_t i = first_blocked_index(path, 5.0, one, 1.4);
  ASSERT_NE(i, kNoStop);
  EXPECT_GT(path[i].x, 13.6);
  EXPECT_LT(path[i - 1].x, 13.6 + 1e-9);
  // Points behind the rear axle are not looked at; a point beside the path is free.
  EXPECT_EQ(first_blocked_index(path, 17.0, one, 1.4), kNoStop);
  const std::vector<Pt> beside{{15.0, 0.0}};
  EXPECT_EQ(first_blocked_index(path, 5.0, beside, 1.4), kNoStop);
  // Blocked at the very first point.
  const std::vector<Pt> at_start{{5.5, -1.75}};
  EXPECT_EQ(first_blocked_index(path, 5.0, at_start, 1.4), 0u);
}

TEST(PathBuilder, BypassIsInOpposingLaneAlongTheWorks) {
  const Geometry g = nominal();
  for (double x = g.work_start; x <= g.work_end; x += 0.25) {
    EXPECT_DOUBLE_EQ(lateral_y(g, x), kOpposingLaneY) << "x=" << x;
  }
  // Own lane up to the ramp start and from the end of the return ramp.
  EXPECT_DOUBLE_EQ(lateral_y(g, g.work_start - kRampLength), kOwnLaneY);
  EXPECT_DOUBLE_EQ(lateral_y(g, g.work_end + kPostWorkOffset + kRampLength), kOwnLaneY);
}

TEST(PathBuilder, ShiftZeroPathEqualsD1) {
  // Every 8th point of the D1 path (tag D1, test_data 01_nominal_full_course).
  struct Golden { std::size_t i; double x, y; };
  const Golden golden[] = {
    {0, 5.0000, -1.7500},
    {8, 8.2000, -1.7500},
    {16, 11.4000, -1.7500},
    {24, 14.6000, -1.7500},
    {32, 17.8000, -1.7500},
    {40, 20.4000, -1.7500},
    {48, 22.0000, -1.7500},
    {56, 23.6000, -1.7500},
    {64, 26.6000, -1.7483},
    {72, 29.8000, -1.4323},
    {80, 33.0000, -0.4059},
    {88, 36.2000, 0.8579},
    {96, 39.4000, 1.6340},
    {104, 42.6000, 1.7500},
    {112, 45.8000, 1.7500},
    {120, 49.0000, 1.7500},
    {128, 52.2000, 1.7368},
    {136, 55.4000, 1.2893},
    {144, 58.6000, 0.1638},
    {152, 61.8000, -1.0581},
    {160, 65.0000, -1.6938},
    {168, 68.2000, -1.7500},
    {176, 71.4000, -1.7500},
    {184, 74.6000, -1.7500},
    {192, 77.0000, -1.7500},
    {200, 78.6000, -1.7500},
    {208, 80.2000, -1.7500},
    {208, 80.2000, -1.7500}
  };
  const auto path = build(nominal(), false).path;
  ASSERT_EQ(path.size(), 209u);
  for (const auto & g : golden) {
    EXPECT_NEAR(path[g.i].x, g.x, 5e-5) << "i=" << g.i;
    EXPECT_NEAR(path[g.i].y, g.y, 5e-5) << "i=" << g.i;
  }
}

TEST(PathBuilder, ReducedSpeedLimitIsRespected) {
  Geometry g = nominal();
  g.speed_limit = 3.0;
  const Built b = build(g, false, 3.0);
  EXPECT_EQ(check_path(b.path, g, 3.0, kNoStop), PathCheck::OK);
  for (const auto & pt : b.path) {
    EXPECT_LE(pt.speed, 3.0);
  }
}

TEST(PathBuilder, GeometrySupport) {
  // The whole assessed range, including both ends.
  for (double shift : {-2.0, -1.0, 0.0, 1.0, 2.0}) {
    EXPECT_TRUE(geometry_supported(nominal(shift))) << "shift=" << shift;
  }
  Geometry early = nominal();
  early.work_start = 37.0;  // outbound ramp would start 4 m before the entry line
  EXPECT_FALSE(geometry_supported(early));
  Geometry late_exit = nominal();
  late_exit.exit_x = 60.0;  // return ramp would end beyond the exit
  EXPECT_FALSE(geometry_supported(late_exit));
}

TEST(PathCheck, DetectsCorruptedPaths) {
  const Geometry g = nominal();
  const Built b = build(g, true);
  const auto & good = b.path;
  const std::size_t stop = b.entry_stop;
  ASSERT_EQ(check_path(good, g, 3.8, stop), PathCheck::OK);

  auto p = good;
  p[10].x = std::nan("");
  EXPECT_EQ(check_path(p, g, 3.8, stop), PathCheck::NONFINITE);

  p = good;
  p[10].speed = -0.1;
  EXPECT_EQ(check_path(p, g, 3.8, stop), PathCheck::NEGATIVE_SPEED);

  p = good;
  p.back().speed = 0.5;
  EXPECT_NE(check_path(p, g, 3.8, stop), PathCheck::OK);
  EXPECT_EQ(check_path(p, g, 3.8, kNoStop), PathCheck::BAD_GOAL);

  p = good;
  p[20].speed = 5.0;
  EXPECT_EQ(check_path(p, g, 3.8, stop), PathCheck::OVERSPEED);

  p = good;
  p[stop + 3].speed = 1.0;
  EXPECT_EQ(check_path(p, g, 3.8, stop), PathCheck::HOLD_NOT_ZERO);

  p = good;
  p[30].speed = 0.0;  // braking far beyond 2.0 m/s^2 into this point
  EXPECT_EQ(check_path(p, g, 3.8, stop), PathCheck::DECEL);

  p = good;
  p[11].x = p[10].x;
  EXPECT_EQ(check_path(p, g, 3.8, stop), PathCheck::NOT_FORWARD);

  p = good;
  p.erase(p.begin() + 5, p.begin() + 7);
  EXPECT_EQ(check_path(p, g, 3.8, kNoStop), PathCheck::SPACING);

  p = good;
  for (auto & pt : p) {
    if (pt.x < 20.0) {
      pt.y = 0.0;  // opposing-lane occupancy before the entry region
    }
  }
  EXPECT_EQ(check_path(p, g, 3.8, stop), PathCheck::LANE_OCCUPANCY);

  p = good;
  p.resize(kMaxPoints + 1, good.back());
  EXPECT_EQ(check_path(p, g, 3.8, stop), PathCheck::TOO_MANY_POINTS);

  EXPECT_EQ(check_path({}, g, 3.8, kNoStop), PathCheck::EMPTY);
}
