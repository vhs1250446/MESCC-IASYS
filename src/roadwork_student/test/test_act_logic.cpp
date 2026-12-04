// Unit tests for the Act logic library (team_docs/ACT_NODE.md):
// validator, state machine, pure pursuit and command limiter.
#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <string>
#include <vector>

#include "nav_msgs/msg/odometry.hpp"
#include "roadwork_solution_msgs/msg/act_status.hpp"
#include "roadwork_solution_msgs/msg/plan.hpp"
#include "roadwork_student/act_fsm.hpp"
#include "roadwork_student/act_validator.hpp"
#include "roadwork_student/command_limiter.hpp"
#include "roadwork_student/pure_pursuit.hpp"

using namespace roadwork_student;
using ActStatus = roadwork_solution_msgs::msg::ActStatus;
using Plan = roadwork_solution_msgs::msg::Plan;
using PlanPoint = roadwork_solution_msgs::msg::PlanPoint;
using Odometry = nav_msgs::msg::Odometry;

namespace {

constexpr double kNow = 20.0;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

// The values of config/act.yaml.
const ValidatorParams kV{0.3, 0.5, 0.15, 1e-6};
const PurePursuitParams kPP{2.4, 1.0, 2.5, 6.0};
const LimiterParams kL{3.9, 0.45, 0.6, 0.9, 2.0, 0.2, 0.1};

builtin_interfaces::msg::Time stamp(double t) {
  builtin_interfaces::msg::Time s;
  s.sec = static_cast<int32_t>(std::floor(t));
  s.nanosec = static_cast<uint32_t>(std::llround((t - std::floor(t)) * 1e9));
  return s;
}

PlanPoint pt(double x, double y, double speed) {
  PlanPoint p;
  p.x = x;
  p.y = y;
  p.speed = speed;
  return p;
}

// Straight path along y = y0 from x0 to x1 with spacing ds and constant speed;
// the last point has speed 0 (the goal).
Path straight(double x0, double x1, double ds, double speed, double y0 = 0.0) {
  Path path;
  const int n = static_cast<int>(std::round((x1 - x0) / ds));
  for (int i = 0; i <= n; ++i) {
    path.push_back(pt(x0 + i * ds, y0, i == n ? 0.0 : speed));
  }
  return path;
}

// Fresh, valid MODE_TRACK plan stamped `stamp_s`.
Plan good_plan(double stamp_s = kNow - 0.05) {
  Plan p;
  p.header.stamp = stamp(stamp_s);
  p.header.frame_id = "map";
  p.scene_stamp = stamp(stamp_s - 0.1);
  p.valid_until = stamp(stamp_s + 0.3);
  p.seq = 42;
  p.mode = Plan::MODE_TRACK;
  p.path = straight(5.0, 80.2, 0.4, 3.8, -1.75);
  p.speed_limit = 4.0;
  p.has_stop_line = false;
  p.stop_line_x = 0.0;
  p.decision_state = "ENTRY_GO";
  return p;
}

Odometry good_odom(double stamp_s = kNow - 0.02) {
  Odometry o;
  o.header.stamp = stamp(stamp_s);
  o.header.frame_id = "map";
  o.pose.pose.position.x = 10.0;
  o.pose.pose.position.y = -1.75;
  o.pose.pose.orientation.w = 1.0;
  o.twist.twist.linear.x = 2.0;
  return o;
}

LimiterInput free_input() {
  LimiterInput in;
  in.speed_raw = 3.0;
  in.steering_raw = 0.0;
  in.previous_steering = 0.0;
  in.dt = 0.05;
  in.rear_x = 10.0;
  in.current_speed = 3.0;
  in.speed_limit = 4.0;
  in.has_stop_line = false;
  in.stop_line_x = 0.0;
  return in;
}

}  // namespace

// ───────────────────────────── Validator ─────────────────────────────

TEST(Validator, ValidPlanIsAccepted) {
  const Plan p = good_plan();
  EXPECT_EQ(validate_plan(&p, kNow, kV), ActStatus::REASON_NONE);
}

TEST(Validator, NoPlan) {
  EXPECT_EQ(validate_plan(nullptr, kNow, kV), ActStatus::REASON_NO_PLAN);
}

TEST(Validator, ModeFaultIsHonouredEvenWhenExpired) {
  Plan p = good_plan(kNow - 5.0);
  p.mode = Plan::MODE_FAULT;
  p.path.clear();
  EXPECT_EQ(validate_plan(&p, kNow, kV), ActStatus::REASON_FAULT);
}

TEST(Validator, FutureStamp) {
  Plan p = good_plan(kNow + 0.01);
  EXPECT_EQ(validate_plan(&p, kNow, kV), ActStatus::REASON_PLAN_FUTURE);
}

TEST(Validator, StampWithinFutureToleranceIsAccepted) {
  Plan p = good_plan(kNow);
  p.header.stamp = stamp(kNow + 5e-7);
  EXPECT_EQ(validate_plan(&p, kNow, kV), ActStatus::REASON_NONE);
}

TEST(Validator, ExpiredByValidUntil) {
  Plan p = good_plan(kNow - 0.1);
  p.valid_until = stamp(kNow - 0.01);
  EXPECT_EQ(validate_plan(&p, kNow, kV), ActStatus::REASON_PLAN_EXPIRED);
}

TEST(Validator, ExpiredByAgeEvenWithLateValidUntil) {
  Plan p = good_plan(kNow - 0.35);
  p.valid_until = stamp(kNow + 1.0);
  EXPECT_EQ(validate_plan(&p, kNow, kV), ActStatus::REASON_PLAN_EXPIRED);
}

// Contract open item (PLAN_ACT_CONTRACT, 2026-12-04): before Plan's first
// scene, MODE_STOP carries scene_stamp = 0 and must read PLAN_MODE_STOP.
TEST(Validator, ModeStopBeforeFirstSceneIsModeStopNotSceneStale) {
  Plan p = good_plan();
  p.mode = Plan::MODE_STOP;
  p.path.clear();
  p.scene_stamp = builtin_interfaces::msg::Time();
  EXPECT_EQ(validate_plan(&p, kNow, kV), ActStatus::REASON_PLAN_MODE_STOP);
}

TEST(Validator, ExpiredModeStopIsExpired) {
  Plan p = good_plan(kNow - 1.0);
  p.mode = Plan::MODE_STOP;
  EXPECT_EQ(validate_plan(&p, kNow, kV), ActStatus::REASON_PLAN_EXPIRED);
}

TEST(Validator, StaleScene) {
  Plan p = good_plan();
  p.scene_stamp = stamp(kNow - 0.6);
  EXPECT_EQ(validate_plan(&p, kNow, kV), ActStatus::REASON_SCENE_STALE);
}

TEST(Validator, StaleSceneIsReportedBeforeMalformedPath) {
  Plan p = good_plan();
  p.scene_stamp = stamp(kNow - 0.6);
  p.path.clear();
  EXPECT_EQ(validate_plan(&p, kNow, kV), ActStatus::REASON_SCENE_STALE);
}

TEST(Validator, MalformedPlans) {
  std::vector<std::pair<std::string, Plan>> cases;
  Plan p;
  p = good_plan(); p.path.clear();                 cases.emplace_back("empty path", p);
  p = good_plan(); p.path[3].x = kNaN;             cases.emplace_back("NaN x", p);
  p = good_plan(); p.path[3].y = INFINITY;         cases.emplace_back("inf y", p);
  p = good_plan(); p.path[3].speed = kNaN;         cases.emplace_back("NaN speed", p);
  p = good_plan(); p.path[3].speed = -0.1;         cases.emplace_back("negative speed", p);
  p = good_plan(); p.header.frame_id = "odom";     cases.emplace_back("frame", p);
  p = good_plan(); p.speed_limit = 0.0;            cases.emplace_back("speed_limit 0", p);
  p = good_plan(); p.speed_limit = kNaN;           cases.emplace_back("speed_limit NaN", p);
  p = good_plan(); p.has_stop_line = true; p.stop_line_x = kNaN;
  cases.emplace_back("NaN stop line", p);
  p = good_plan(); p.mode = 7;                     cases.emplace_back("unknown mode", p);
  for (const auto & c : cases) {
    EXPECT_EQ(validate_plan(&c.second, kNow, kV), ActStatus::REASON_PLAN_MALFORMED) << c.first;
  }
}

TEST(Validator, NaNStopLineIsIgnoredWhileInactive) {
  Plan p = good_plan();
  p.has_stop_line = false;
  p.stop_line_x = kNaN;
  EXPECT_EQ(validate_plan(&p, kNow, kV), ActStatus::REASON_NONE);
}

TEST(Validator, Odometry) {
  EXPECT_EQ(validate_odometry(nullptr, kNow, kV), ActStatus::REASON_ODOM_STALE);
  Odometry o = good_odom();
  EXPECT_EQ(validate_odometry(&o, kNow, kV), ActStatus::REASON_NONE);
  o = good_odom(kNow - 0.2);
  EXPECT_EQ(validate_odometry(&o, kNow, kV), ActStatus::REASON_ODOM_STALE);
  o = good_odom();
  o.pose.pose.position.x = kNaN;
  EXPECT_EQ(validate_odometry(&o, kNow, kV), ActStatus::REASON_ODOM_MALFORMED);
  o = good_odom();
  o.pose.pose.orientation.z = INFINITY;
  EXPECT_EQ(validate_odometry(&o, kNow, kV), ActStatus::REASON_ODOM_MALFORMED);
  o = good_odom();
  o.twist.twist.linear.x = kNaN;
  EXPECT_EQ(validate_odometry(&o, kNow, kV), ActStatus::REASON_ODOM_MALFORMED);
}

TEST(Validator, InputsCheckPlanBeforeOdometry) {
  const Plan bad = good_plan(kNow - 1.0);
  const Plan ok = good_plan();
  const Odometry stale = good_odom(kNow - 1.0);
  const Odometry fresh = good_odom();
  EXPECT_EQ(validate_inputs(&bad, &stale, kNow, kV), ActStatus::REASON_PLAN_EXPIRED);
  EXPECT_EQ(validate_inputs(&ok, &stale, kNow, kV), ActStatus::REASON_ODOM_STALE);
  EXPECT_EQ(validate_inputs(&ok, &fresh, kNow, kV), ActStatus::REASON_NONE);
  EXPECT_EQ(validate_inputs(&ok, nullptr, kNow, kV), ActStatus::REASON_ODOM_STALE);
}

TEST(Validator, NewerPlanIsStrictlyNewer) {
  const Plan p = good_plan(10.0);
  EXPECT_TRUE(is_newer_plan(p, 9.9));
  EXPECT_FALSE(is_newer_plan(p, 10.0));
  EXPECT_FALSE(is_newer_plan(p, std::numeric_limits<double>::infinity()));
}

TEST(Validator, ReasonStringsMatchTheContract) {
  EXPECT_STREQ(reason_to_string(ActStatus::REASON_NONE), "NONE");
  EXPECT_STREQ(reason_to_string(ActStatus::REASON_NO_PLAN), "NO_PLAN");
  EXPECT_STREQ(reason_to_string(ActStatus::REASON_PLAN_EXPIRED), "PLAN_EXPIRED");
  EXPECT_STREQ(reason_to_string(ActStatus::REASON_PLAN_FUTURE), "PLAN_FUTURE");
  EXPECT_STREQ(reason_to_string(ActStatus::REASON_PLAN_MALFORMED), "PLAN_MALFORMED");
  EXPECT_STREQ(reason_to_string(ActStatus::REASON_SCENE_STALE), "SCENE_STALE");
  EXPECT_STREQ(reason_to_string(ActStatus::REASON_ODOM_STALE), "ODOM_STALE");
  EXPECT_STREQ(reason_to_string(ActStatus::REASON_ODOM_MALFORMED), "ODOM_MALFORMED");
  EXPECT_STREQ(reason_to_string(ActStatus::REASON_PLAN_MODE_STOP), "PLAN_MODE_STOP");
  EXPECT_STREQ(reason_to_string(ActStatus::REASON_WAITING_NEW_SEQ), "WAITING_NEW_SEQ");
  EXPECT_STREQ(reason_to_string(ActStatus::REASON_FAULT), "FAULT");
  EXPECT_STREQ(reason_to_string(100), "UNKNOWN_REASON");
}

// ─────────────────────────── State machine ───────────────────────────

TEST(Fsm, StartsInInitAndWaitsForAValidPlan) {
  ActFsm f;
  EXPECT_EQ(f.state, ActStatus::STATE_INIT);
  EXPECT_EQ(step_fsm(f, ActStatus::REASON_NO_PLAN, nullptr), ActStatus::REASON_NO_PLAN);
  EXPECT_EQ(f.state, ActStatus::STATE_INIT);
  const Plan p = good_plan();
  EXPECT_EQ(step_fsm(f, ActStatus::REASON_PLAN_MODE_STOP, &p), ActStatus::REASON_PLAN_MODE_STOP);
  EXPECT_EQ(f.state, ActStatus::STATE_INIT);
  EXPECT_EQ(step_fsm(f, ActStatus::REASON_NONE, &p), ActStatus::REASON_NONE);
  EXPECT_EQ(f.state, ActStatus::STATE_TRACKING);
}

TEST(Fsm, EveryProblemStopsTracking) {
  const uint8_t reasons[] = {
    ActStatus::REASON_PLAN_EXPIRED, ActStatus::REASON_PLAN_FUTURE,
    ActStatus::REASON_PLAN_MALFORMED, ActStatus::REASON_SCENE_STALE,
    ActStatus::REASON_ODOM_STALE, ActStatus::REASON_ODOM_MALFORMED,
    ActStatus::REASON_PLAN_MODE_STOP};
  const Plan p = good_plan(12.5);
  for (const uint8_t r : reasons) {
    ActFsm f;
    step_fsm(f, ActStatus::REASON_NONE, &p);
    EXPECT_EQ(step_fsm(f, r, &p), r);
    EXPECT_EQ(f.state, ActStatus::STATE_SAFE_STOP) << int(r);
    EXPECT_DOUBLE_EQ(f.stopped_plan_stamp, 12.5);
  }
}

TEST(Fsm, SafeStopWaitsForANewerStampEvenIfSeqRestarts) {
  ActFsm f;
  const Plan held = good_plan(12.0);
  step_fsm(f, ActStatus::REASON_NONE, &held);
  step_fsm(f, ActStatus::REASON_PLAN_EXPIRED, &held);
  ASSERT_EQ(f.state, ActStatus::STATE_SAFE_STOP);

  // The same plan becomes valid again (e.g. odometry recovered): not enough.
  EXPECT_EQ(step_fsm(f, ActStatus::REASON_NONE, &held), ActStatus::REASON_WAITING_NEW_SEQ);
  EXPECT_EQ(f.state, ActStatus::STATE_SAFE_STOP);

  // Still invalid: the real reason is reported.
  EXPECT_EQ(step_fsm(f, ActStatus::REASON_SCENE_STALE, &held), ActStatus::REASON_SCENE_STALE);
  EXPECT_EQ(f.state, ActStatus::STATE_SAFE_STOP);

  // Restarted Plan: seq back to 1, but a newer stamp.
  Plan restarted = good_plan(13.0);
  restarted.seq = 1;
  EXPECT_EQ(step_fsm(f, ActStatus::REASON_NONE, &restarted), ActStatus::REASON_NONE);
  EXPECT_EQ(f.state, ActStatus::STATE_TRACKING);
}

TEST(Fsm, FaultIsLatched) {
  ActFsm f;
  const Plan p = good_plan();
  step_fsm(f, ActStatus::REASON_NONE, &p);
  EXPECT_EQ(step_fsm(f, ActStatus::REASON_FAULT, &p), ActStatus::REASON_FAULT);
  EXPECT_EQ(f.state, ActStatus::STATE_FAULT);
  Plan newer = good_plan(kNow);
  EXPECT_EQ(step_fsm(f, ActStatus::REASON_NONE, &newer), ActStatus::REASON_FAULT);
  EXPECT_EQ(f.state, ActStatus::STATE_FAULT);
}

TEST(Fsm, FaultFromInitAndFromSafeStop) {
  ActFsm a;
  step_fsm(a, ActStatus::REASON_FAULT, nullptr);
  EXPECT_EQ(a.state, ActStatus::STATE_FAULT);

  ActFsm b;
  const Plan p = good_plan();
  step_fsm(b, ActStatus::REASON_NONE, &p);
  step_fsm(b, ActStatus::REASON_PLAN_EXPIRED, &p);
  step_fsm(b, ActStatus::REASON_FAULT, &p);
  EXPECT_EQ(b.state, ActStatus::STATE_FAULT);
}

TEST(Fsm, ResetReturnsToInit) {
  ActFsm f;
  step_fsm(f, ActStatus::REASON_FAULT, nullptr);
  reset_fsm(f);
  EXPECT_EQ(f.state, ActStatus::STATE_INIT);
  EXPECT_TRUE(std::isinf(f.stopped_plan_stamp));
  const Plan p = good_plan();
  step_fsm(f, ActStatus::REASON_NONE, &p);
  EXPECT_EQ(f.state, ActStatus::STATE_TRACKING);
}

// ─────────────────────────── Pure pursuit ────────────────────────────

TEST(PurePursuit, YawAndWrap) {
  geometry_msgs::msg::Quaternion q;
  q.z = std::sin(0.15);
  q.w = std::cos(0.15);
  EXPECT_NEAR(yaw_from_quaternion(q), 0.3, 1e-12);
  EXPECT_NEAR(wrap_angle(1.5 * M_PI), -0.5 * M_PI, 1e-12);
  EXPECT_NEAR(wrap_angle(-1.5 * M_PI), 0.5 * M_PI, 1e-12);
}

TEST(PurePursuit, CrossTrackErrorIsPositiveToTheLeft) {
  const Path path = straight(0.0, 20.0, 0.5, 3.0);
  const PathProjection left = project_onto_path(path, 10.1, 0.5);
  EXPECT_NEAR(left.cross_track_error, 0.5, 1e-12);
  EXPECT_NEAR(left.px, 10.1, 1e-12);
  EXPECT_NEAR(left.path_heading, 0.0, 1e-12);
  EXPECT_NEAR(project_onto_path(path, 10.1, -0.5).cross_track_error, -0.5, 1e-12);
}

TEST(PurePursuit, SteersBackTowardsThePath) {
  const Path path = straight(0.0, 40.0, 0.5, 3.0);
  const auto left = track_path(path, {10.0, 0.5, 0.0}, 2.0, kPP);
  const auto right = track_path(path, {10.0, -0.5, 0.0}, 2.0, kPP);
  const auto turned = track_path(path, {10.0, 0.0, 0.2}, 2.0, kPP);
  EXPECT_LT(left.steering, 0.0);
  EXPECT_GT(right.steering, 0.0);
  EXPECT_NEAR(left.steering, -right.steering, 1e-12);
  EXPECT_LT(turned.steering, 0.0);
  EXPECT_NEAR(turned.heading_error, 0.2, 1e-12);
}

TEST(PurePursuit, SteeringLaw) {
  // Target (4, 1) in the vehicle frame: kappa = 2 * 1 / 17.
  EXPECT_NEAR(pure_pursuit_steering({0.0, 0.0, 0.0}, 4.0, 1.0, 2.4),
              std::atan(2.4 * 2.0 / 17.0), 1e-12);
  // The same target with the vehicle rotated by +90 deg.
  EXPECT_NEAR(pure_pursuit_steering({0.0, 0.0, M_PI / 2}, -1.0, 4.0, 2.4),
              std::atan(2.4 * 2.0 / 17.0), 1e-12);
  EXPECT_EQ(pure_pursuit_steering({1.0, 1.0, 0.0}, 1.0, 1.0, 2.4), 0.0);
}

TEST(PurePursuit, LookaheadIsInterpolatedNotSnapped) {
  const Path path = straight(0.0, 20.0, 1.0, 3.0);
  const PathProjection proj = project_onto_path(path, 10.0, 0.0);
  double x = 0.0;
  double y = 1.0;
  point_at_distance(path, proj, 2.3, x, y);
  EXPECT_NEAR(x, 12.3, 1e-9);
  EXPECT_NEAR(y, 0.0, 1e-12);
}

TEST(PurePursuit, LookaheadIsExtendedPastTheGoal) {
  const Path path = straight(0.0, 20.0, 1.0, 3.0);
  const PathProjection proj = project_onto_path(path, 19.5, 0.0);
  double x = 0.0;
  double y = 1.0;
  point_at_distance(path, proj, 2.5, x, y);
  EXPECT_NEAR(x, 22.0, 1e-9);
  EXPECT_NEAR(y, 0.0, 1e-12);
}

TEST(PurePursuit, LookaheadDistanceIsClamped) {
  const Path path = straight(0.0, 40.0, 0.5, 3.0);
  EXPECT_NEAR(track_path(path, {10.0, 0.0, 0.0}, 0.0, kPP).lookahead_x, 12.5, 1e-9);
  EXPECT_NEAR(track_path(path, {10.0, 0.0, 0.0}, 4.0, kPP).lookahead_x, 14.0, 1e-9);
  EXPECT_NEAR(track_path(path, {10.0, 0.0, 0.0}, 10.0, kPP).lookahead_x, 16.0, 1e-9);
}

TEST(PurePursuit, SpeedIsTheProfileMaximumAtTheProjection) {
  Path path;
  path.push_back(pt(10.0, 0.0, 2.0));
  path.push_back(pt(11.0, 0.0, 1.0));
  path.push_back(pt(12.0, 0.0, 0.0));
  EXPECT_NEAR(track_path(path, {10.25, 0.0, 0.0}, 1.0, kPP).speed, 1.75, 1e-12);
}

// A hold: speed 0 from the stop point to the end of the path. With no speed
// preview, a vehicle at or after the stop point gets 0, and one just before it
// gets less than the point behind it.
TEST(PurePursuit, SpeedIsZeroFromTheStopPointOn) {
  Path path = straight(5.0, 80.2, 0.4, 3.8);
  for (auto & p : path) {
    if (p.x >= 23.8 - 1e-9) {
      p.speed = 0.0;
    }
  }
  EXPECT_EQ(track_path(path, {23.8, 0.0, 0.0}, 0.0, kPP).speed, 0.0);
  EXPECT_EQ(track_path(path, {30.0, 0.0, 0.0}, 0.0, kPP).speed, 0.0);
  const double before = track_path(path, {23.7, 0.0, 0.0}, 0.0, kPP).speed;
  EXPECT_GT(before, 0.0);
  EXPECT_LT(before, 3.8);
}

TEST(PurePursuit, ReleasedHoldRestartsFromTheStopPoint) {
  // Plan's released path has v_max at the former stop point (max-speed profile).
  const Path path = straight(5.0, 80.2, 0.4, 3.8);
  EXPECT_NEAR(track_path(path, {23.8, 0.0, 0.0}, 0.0, kPP).speed, 3.8, 1e-12);
}

TEST(PurePursuit, NoMotionAtOrPastTheGoal) {
  const Path path = straight(5.0, 80.2, 0.4, 3.8);
  EXPECT_EQ(track_path(path, {80.2, 0.0, 0.0}, 0.0, kPP).speed, 0.0);
  EXPECT_EQ(track_path(path, {81.0, 0.0, 0.0}, 0.0, kPP).speed, 0.0);
}

TEST(PurePursuit, NearestIndex) {
  const Path path = straight(0.0, 20.0, 1.0, 3.0);
  EXPECT_EQ(track_path(path, {10.3, 0.0, 0.0}, 1.0, kPP).nearest_index, 10u);
  EXPECT_EQ(track_path(path, {10.7, 0.0, 0.0}, 1.0, kPP).nearest_index, 11u);
}

TEST(PurePursuit, EmptyPathGivesNoMotion) {
  const auto out = track_path(Path(), {10.0, 0.0, 0.0}, 2.0, kPP);
  EXPECT_EQ(out.speed, 0.0);
  EXPECT_EQ(out.steering, 0.0);
}

// ────────────────────────── Command limiter ──────────────────────────

TEST(Limiter, NothingToLimit) {
  const auto out = limit_command(free_input(), kL);
  EXPECT_EQ(out.speed, 3.0);
  EXPECT_EQ(out.steering, 0.0);
  EXPECT_EQ(out.flags, 0);
}

TEST(Limiter, SpeedCapAndPlanLimit) {
  LimiterInput in = free_input();
  in.speed_raw = 5.0;
  auto out = limit_command(in, kL);
  EXPECT_EQ(out.speed, 3.9);
  EXPECT_EQ(out.flags, ActStatus::LIMIT_SPEED);

  in.speed_limit = 3.0;
  out = limit_command(in, kL);
  EXPECT_EQ(out.speed, 3.0);
  EXPECT_EQ(out.flags, ActStatus::LIMIT_SPEED);
}

TEST(Limiter, StopLineCurve) {
  // Front at 20.9, line 25, margin 0.2: d = 3.9 m.
  EXPECT_NEAR(stop_line_speed(20.0, 0.0, 25.0, kL), std::sqrt(2.0 * 2.0 * 3.9), 1e-12);
  // Moving at 2 m/s: 0.2 m is covered during the 0.1 s control delay.
  EXPECT_NEAR(stop_line_speed(20.0, 2.0, 25.0, kL), std::sqrt(2.0 * 2.0 * 3.7), 1e-12);
  // Front at the margin: zero (up to rounding of 25 - 0.2 - 24.8); past it: exactly zero.
  EXPECT_NEAR(stop_line_speed(23.9, 0.0, 25.0, kL), 0.0, 1e-6);
  EXPECT_EQ(stop_line_speed(23.95, 0.0, 25.0, kL), 0.0);
}

TEST(Limiter, StopLineLimitsSpeed) {
  LimiterInput in = free_input();
  in.rear_x = 23.0;
  in.current_speed = 2.0;
  in.has_stop_line = true;
  in.stop_line_x = 25.0;
  const auto out = limit_command(in, kL);
  EXPECT_NEAR(out.speed, stop_line_speed(23.0, 2.0, 25.0, kL), 1e-12);
  EXPECT_LT(out.speed, 3.0);
  EXPECT_EQ(out.flags, ActStatus::LIMIT_STOP_LINE);
}

// S5: Plan's obstacle stop line can lie behind the vehicle front.
TEST(Limiter, StopLineBehindTheFrontCommandsZero) {
  LimiterInput in = free_input();
  in.rear_x = 55.0;
  in.current_speed = 3.8;
  in.speed_raw = 3.8;
  in.has_stop_line = true;
  in.stop_line_x = 55.5;
  const auto out = limit_command(in, kL);
  EXPECT_EQ(out.speed, 0.0);
  EXPECT_EQ(out.flags, ActStatus::LIMIT_STOP_LINE);
}

TEST(Limiter, InactiveStopLineIsIgnored) {
  LimiterInput in = free_input();
  in.rear_x = 55.0;
  in.stop_line_x = 25.0;
  EXPECT_EQ(limit_command(in, kL).speed, 3.0);
}

TEST(Limiter, SteeringClamp) {
  LimiterInput in = free_input();
  in.steering_raw = 0.6;
  in.previous_steering = 0.45;
  auto out = limit_command(in, kL);
  EXPECT_EQ(out.steering, 0.45);
  EXPECT_EQ(out.flags, ActStatus::LIMIT_STEER_CLAMP);

  in.steering_raw = -0.6;
  in.previous_steering = -0.45;
  out = limit_command(in, kL);
  EXPECT_EQ(out.steering, -0.45);
}

TEST(Limiter, SteeringSlew) {
  LimiterInput in = free_input();
  in.steering_raw = 0.2;
  auto out = limit_command(in, kL);
  EXPECT_NEAR(out.steering, 0.03, 1e-12);  // 0.6 rad/s * 0.05 s
  EXPECT_EQ(out.flags, ActStatus::LIMIT_STEER_SLEW);

  in.steering_raw = -0.2;
  in.previous_steering = 0.1;
  out = limit_command(in, kL);
  EXPECT_NEAR(out.steering, 0.07, 1e-12);

  in.dt = 0.0;  // no time elapsed: the wheel does not move
  out = limit_command(in, kL);
  EXPECT_EQ(out.steering, 0.1);
}

TEST(Limiter, ClampThenSlew) {
  LimiterInput in = free_input();
  in.steering_raw = 1.0;
  const auto out = limit_command(in, kL);
  EXPECT_NEAR(out.steering, 0.03, 1e-12);
  EXPECT_EQ(out.flags, ActStatus::LIMIT_STEER_CLAMP | ActStatus::LIMIT_STEER_SLEW);
}

TEST(Limiter, NeverReverses) {
  LimiterInput in = free_input();
  in.speed_raw = -1.0;
  const auto out = limit_command(in, kL);
  EXPECT_EQ(out.speed, 0.0);
  EXPECT_EQ(out.flags, 0);
}

TEST(Limiter, NonFiniteInputGivesStopAndHeldSteering) {
  LimiterInput in = free_input();
  in.previous_steering = 0.1;
  in.speed_raw = kNaN;
  auto out = limit_command(in, kL);
  EXPECT_EQ(out.speed, 0.0);
  EXPECT_TRUE(std::isfinite(out.steering));

  in = free_input();
  in.previous_steering = 0.1;
  in.steering_raw = kNaN;
  out = limit_command(in, kL);
  EXPECT_EQ(out.speed, 0.0);
  EXPECT_EQ(out.steering, 0.1);
}
