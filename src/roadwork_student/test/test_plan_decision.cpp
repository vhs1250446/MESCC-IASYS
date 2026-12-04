// Decision-table tests for plan_decision (team_docs/PLAN_NODE.md "Decisions").
#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "roadwork_solution_msgs/msg/plan.hpp"
#include "roadwork_solution_msgs/msg/plan_status.hpp"
#include "roadwork_student/plan_decision.hpp"

using namespace roadwork_student;
using Plan = roadwork_solution_msgs::msg::Plan;
using PlanStatus = roadwork_solution_msgs::msg::PlanStatus;

namespace {

const PlanParams kP{};  // the graded defaults
constexpr double kNow = 20.0;

std::vector<PlanPoint> path;  // scratch output of decide()

builtin_interfaces::msg::Time stamp(double t) {
  builtin_interfaces::msg::Time s;
  s.sec = static_cast<int32_t>(t);
  s.nanosec = static_cast<uint32_t>((t - s.sec) * 1e9);
  return s;
}

// Fresh, fully permitted scene with the vehicle at rest before the entry line.
Scene good_scene(double ego_x = 10.0) {
  Scene s;
  s.header.stamp = stamp(kNow - 0.05);
  s.header.frame_id = "map";
  s.seq = 7;
  s.beacon_stamp = stamp(kNow - 0.3);
  s.beacon_valid = true;
  s.entry_x = 25.0;
  s.work_start = 42.0;
  s.work_end = 49.0;
  s.exit_x = 68.0;
  s.speed_limit = 4.0;
  s.pass_side = 1;
  s.panel_state = Scene::PANEL_GO;
  s.sense_status = Scene::SENSE_OK;
  s.stale_flags = 0;
  s.ego_x = ego_x;
  return s;
}

// Obstacle points all round a disc (more than a LiDAR would see).
void add_disc(Scene & s, double cx, double cy, double r) {
  for (int k = 0; k < 36; ++k) {
    roadwork_solution_msgs::msg::ObstaclePoint p;
    p.x = cx + r * std::cos(k * M_PI / 18.0);
    p.y = cy + r * std::sin(k * M_PI / 18.0);
    s.obstacle_points.push_back(p);
  }
}

void add_target(Scene & s, double x, double y, double radial_speed) {
  roadwork_solution_msgs::msg::RadarTarget t;
  t.x = x;
  t.y = y;
  t.radial_speed = radial_speed;
  s.radar_targets.push_back(t);
}

}  // namespace

// ── Rows 1-7 ────────────────────────────────────────────────────────────────

TEST(Decide, NoScene) {
  PlanMemory m;
  const Decision d = decide(nullptr, kNow, kP, m, path);
  EXPECT_EQ(d.mode, Plan::MODE_STOP);
  EXPECT_EQ(d.state, PlanStatus::STATE_INIT);
  EXPECT_EQ(d.reason, PlanStatus::REASON_NO_SCENE);
}

TEST(Decide, FutureScene) {
  PlanMemory m;
  Scene s = good_scene();
  s.header.stamp = stamp(kNow + 0.01);
  const Decision d = decide(&s, kNow, kP, m, path);
  EXPECT_EQ(d.mode, Plan::MODE_STOP);
  EXPECT_EQ(d.reason, PlanStatus::REASON_SCENE_FUTURE);
}

TEST(Decide, StaleScene) {
  PlanMemory m;
  Scene s = good_scene();
  s.header.stamp = stamp(kNow - 0.6);
  const Decision d = decide(&s, kNow, kP, m, path);
  EXPECT_EQ(d.mode, Plan::MODE_STOP);
  EXPECT_EQ(d.state, PlanStatus::STATE_SAFE_STOP);
  EXPECT_EQ(d.reason, PlanStatus::REASON_SCENE_STALE);
  EXPECT_STREQ(d.label, "SCENE_STALE");
}

TEST(Decide, SenseFault) {
  PlanMemory m;
  Scene s = good_scene();
  s.sense_status = Scene::SENSE_FAULT;
  EXPECT_EQ(decide(&s, kNow, kP, m, path).reason, PlanStatus::REASON_SENSE_FAULT);
}

TEST(Decide, NonFiniteEvidenceIsASenseFault) {
  // A NaN would fail every comparison and read as "no obstacle" / "no traffic".
  PlanMemory m;
  Scene s = good_scene();
  add_disc(s, 57.0, 1.75, 0.65);
  s.obstacle_points[3].y = std::nan("");
  EXPECT_EQ(decide(&s, kNow, kP, m, path).reason, PlanStatus::REASON_SENSE_FAULT);
  s = good_scene();
  add_target(s, 60.0, 1.75, std::nan(""));
  const Decision d = decide(&s, kNow, kP, m, path);
  EXPECT_EQ(d.mode, Plan::MODE_STOP);
  EXPECT_EQ(d.reason, PlanStatus::REASON_SENSE_FAULT);
}

TEST(Decide, StaleLidarStopsBeforeAndAfterCommitment) {
  for (double ego_x : {10.0, 40.0}) {
    PlanMemory m;
    Scene s = good_scene(ego_x);
    decide(&s, kNow, kP, m, path);
    s.stale_flags = Scene::STALE_LIDAR;
    const Decision d = decide(&s, kNow, kP, m, path);
    EXPECT_EQ(d.mode, Plan::MODE_STOP);
    EXPECT_EQ(d.state, PlanStatus::STATE_SAFE_STOP);
    EXPECT_EQ(d.reason, PlanStatus::REASON_LIDAR_STALE);
    EXPECT_STREQ(d.label, "LIDAR_STALE");
  }
}

TEST(Decide, NoGeometryWithoutValidBeacon) {
  PlanMemory m;
  Scene s = good_scene();
  s.beacon_valid = false;
  const Decision d = decide(&s, kNow, kP, m, path);
  EXPECT_EQ(d.mode, Plan::MODE_STOP);
  EXPECT_EQ(d.reason, PlanStatus::REASON_NO_GEOMETRY);
  EXPECT_FALSE(m.has_geometry);
}

TEST(Decide, LatchedFaultWins) {
  PlanMemory m;
  m.fault_latched = true;
  Scene s = good_scene();
  const Decision d = decide(&s, kNow, kP, m, path);
  EXPECT_EQ(d.mode, Plan::MODE_FAULT);
  EXPECT_EQ(d.state, PlanStatus::STATE_FAULT);
  EXPECT_EQ(d.reason, PlanStatus::REASON_FAULT);
}

// ── Beacon validation ───────────────────────────────────────────────────────

TEST(Beacon, InvalidGeometryIsRejected) {
  const auto rejected = [](Scene s) {
    Geometry g{};
    return !fresh_geometry(s, kNow, g);
  };
  Scene s = good_scene();
  s.pass_side = -1;
  EXPECT_TRUE(rejected(s));
  s = good_scene();
  s.work_start = 50.0;  // not ordered
  EXPECT_TRUE(rejected(s));
  s = good_scene();
  s.exit_x = std::nan("");
  EXPECT_TRUE(rejected(s));
  s = good_scene();
  s.speed_limit = 5.0;
  EXPECT_TRUE(rejected(s));
  s = good_scene();
  s.speed_limit = 0.0;
  EXPECT_TRUE(rejected(s));
  s = good_scene();
  s.beacon_stamp = stamp(kNow - 1.3);  // older than valid_for even if Sense says valid
  EXPECT_TRUE(rejected(s));
  EXPECT_FALSE(rejected(good_scene()));
}

TEST(Beacon, RejectedBeaconKeepsPreviousCache) {
  PlanMemory m;
  Scene s = good_scene();
  decide(&s, kNow, kP, m, path);
  ASSERT_TRUE(m.has_geometry);
  s.work_start = 50.0;
  decide(&s, kNow, kP, m, path);
  EXPECT_DOUBLE_EQ(m.geo.work_start, 42.0);
}

// ── Rows 8-10: permission and commitment ───────────────────────────────────

TEST(Entry, PermittedWhenEverythingIsGood) {
  PlanMemory m;
  Scene s = good_scene();
  const Decision d = decide(&s, kNow, kP, m, path);
  EXPECT_EQ(d.mode, Plan::MODE_TRACK);
  EXPECT_EQ(d.state, PlanStatus::STATE_TRACKING);
  EXPECT_FALSE(d.has_stop);
  EXPECT_STREQ(d.label, "ENTRY_GO");
}

TEST(Entry, EachConditionDeniesWithItsFlag) {
  struct Case { void (*mutate)(Scene &); uint8_t flag; };
  const Case cases[] = {
    {[](Scene & s) { s.panel_state = Scene::PANEL_STOP; }, PlanStatus::DENY_PANEL},
    {[](Scene & s) { s.panel_state = Scene::PANEL_UNKNOWN; }, PlanStatus::DENY_PANEL},
    {[](Scene & s) { s.beacon_stamp = stamp(kNow - 1.3); }, PlanStatus::DENY_BEACON},
    {[](Scene & s) { s.stale_flags = Scene::STALE_CAMERA; }, PlanStatus::DENY_CAMERA_STALE},
    {[](Scene & s) { s.stale_flags = Scene::STALE_RADAR; }, PlanStatus::DENY_RADAR_STALE},
    {[](Scene & s) { add_target(s, 70.0, 1.75, -3.0); }, PlanStatus::DENY_ONCOMING},
    {[](Scene & s) { add_target(s, 27.0, 1.75, -1.0); }, PlanStatus::DENY_ONCOMING},
    {[](Scene & s) { add_disc(s, 45.0, 1.75, 0.9); }, PlanStatus::DENY_PATH_BLOCKED},
  };
  for (const auto & c : cases) {
    PlanMemory m;
    Scene ok = good_scene();
    decide(&ok, kNow, kP, m, path);  // cache geometry first
    Scene s = good_scene();
    c.mutate(s);
    const Decision d = decide(&s, kNow, kP, m, path);
    EXPECT_EQ(d.mode, Plan::MODE_TRACK);
    EXPECT_EQ(d.state, PlanStatus::STATE_HOLD);
    EXPECT_EQ(d.reason, PlanStatus::REASON_ENTRY_DENIED);
    EXPECT_TRUE(d.has_stop);
    EXPECT_DOUBLE_EQ(d.stop_line_x, 25.0);  // the entry line, exactly
    EXPECT_STREQ(d.label, "HOLD_AT_ENTRY");
    EXPECT_EQ(d.deny_flags, c.flag);
  }
}

TEST(Entry, OnlyApproachingOpposingLaneTargetsDeny) {
  PlanMemory m;
  Scene s = good_scene();
  add_target(s, 43.0, -1.75, 0.0);   // works: own lane, static
  add_target(s, 43.0, -1.75, -3.0);  // own lane, even if approaching
  add_target(s, 57.0, 1.75, 0.0);    // opposing lane, static
  add_target(s, 57.0, 1.75, -0.2);   // static target seen with noise and odometry lag
  add_target(s, 10.0, 1.75, 3.0);    // opposing lane, moving away
  const Decision d = decide(&s, kNow, kP, m, path);
  EXPECT_FALSE(d.has_stop);
  EXPECT_EQ(d.deny_flags, 0);
}

TEST(Entry, SlowestTrafficAtTheRadarEdgeStillDenies) {
  // 2 m/s traffic at 60 deg azimuth shows 2 * cos(60 deg) = 1.0 m/s.
  PlanMemory m;
  Scene s = good_scene(23.8);
  add_target(s, 25.9, 1.75, -1.0);
  EXPECT_EQ(decide(&s, kNow, kP, m, path).deny_flags, PlanStatus::DENY_ONCOMING);
}

TEST(Entry, PermissionLostBeforeLineRestoresStopLine) {
  PlanMemory m;
  Scene s = good_scene(20.0);
  EXPECT_FALSE(decide(&s, kNow, kP, m, path).has_stop);
  s.panel_state = Scene::PANEL_STOP;
  const Decision d = decide(&s, kNow, kP, m, path);
  EXPECT_TRUE(d.has_stop);
  EXPECT_FALSE(m.committed);
}

TEST(Commit, LatchesWhenFrontCrossesEntry) {
  PlanMemory m;
  Scene s = good_scene(24.2);  // front 25.1
  const Decision d = decide(&s, kNow, kP, m, path);
  EXPECT_TRUE(m.committed);
  EXPECT_FALSE(d.entry_violation);
  EXPECT_STREQ(d.label, "COMMITTED");
}

TEST(Commit, FrontAtLineIsNotCommitted) {
  PlanMemory m;
  Scene s = good_scene(24.1);  // front exactly 25.0: not past it
  decide(&s, kNow, kP, m, path);
  EXPECT_FALSE(m.committed);
}

TEST(Commit, PermissionLostAfterCommitKeepsTracking) {
  PlanMemory m;
  Scene s = good_scene(30.0);
  decide(&s, kNow, kP, m, path);
  s.panel_state = Scene::PANEL_UNKNOWN;
  s.beacon_valid = false;
  s.ego_x = 35.0;
  const Decision d = decide(&s, kNow, kP, m, path);
  EXPECT_EQ(d.mode, Plan::MODE_TRACK);
  EXPECT_FALSE(d.has_stop);
  EXPECT_EQ(d.deny_flags, 0);
}

TEST(Commit, RadarEvidenceIsIgnoredAfterCommit) {
  PlanMemory m;
  Scene s = good_scene(30.0);
  decide(&s, kNow, kP, m, path);
  s.stale_flags = Scene::STALE_RADAR | Scene::STALE_BEACON | Scene::STALE_CAMERA;
  s.sense_status = Scene::SENSE_DEGRADED;
  add_target(s, 70.0, 1.75, -3.0);
  const Decision d = decide(&s, kNow, kP, m, path);
  EXPECT_EQ(d.mode, Plan::MODE_TRACK);
  EXPECT_FALSE(d.has_stop);
  EXPECT_EQ(d.deny_flags, 0);
  EXPECT_STREQ(d.label, "COMMITTED");
}

TEST(Commit, CrossingWhileDeniedCommitsAndFlagsViolation) {
  PlanMemory m;
  Scene ok = good_scene(20.0);
  decide(&ok, kNow, kP, m, path);
  Scene s = good_scene(24.5);
  s.panel_state = Scene::PANEL_STOP;
  const Decision d = decide(&s, kNow, kP, m, path);
  EXPECT_TRUE(m.committed);
  EXPECT_TRUE(d.entry_violation);
  EXPECT_EQ(d.deny_flags, PlanStatus::DENY_PANEL);  // what was denied while crossing
  EXPECT_FALSE(d.has_stop);  // never an entry stop behind the front
}

TEST(Commit, RestartMidCrossingCommitsImmediately) {
  PlanMemory fresh;
  Scene s = good_scene(40.0);
  s.panel_state = Scene::PANEL_UNKNOWN;  // whatever the panel shows now
  const Decision d = decide(&s, kNow, kP, fresh, path);
  EXPECT_TRUE(fresh.committed);
  EXPECT_FALSE(d.has_stop);
  EXPECT_EQ(d.mode, Plan::MODE_TRACK);
}

TEST(Commit, GeometryFrozenAfterCommit) {
  PlanMemory m;
  Scene s = good_scene(30.0);
  decide(&s, kNow, kP, m, path);
  s.work_start = 43.0;
  s.work_end = 50.0;
  s.exit_x = 69.0;
  decide(&s, kNow, kP, m, path);
  EXPECT_DOUBLE_EQ(m.geo.work_start, 42.0);
}

TEST(Commit, StaleSceneStillStopsAfterCommit) {
  PlanMemory m;
  Scene s = good_scene(30.0);
  decide(&s, kNow, kP, m, path);
  s.header.stamp = stamp(kNow - 0.7);
  EXPECT_EQ(decide(&s, kNow, kP, m, path).mode, Plan::MODE_STOP);
  EXPECT_TRUE(m.committed);
}

// ── Obstacles on the path ───────────────────────────────────────────────────

TEST(Obstacle, CommittedVehicleStopsAtTheLastFreePoint) {
  // S5: radius 0.65 at (57, 1.75), appearing with the vehicle at x = 45.
  PlanMemory m;
  Scene s = good_scene(45.0);
  decide(&s, kNow, kP, m, path);
  ASSERT_TRUE(m.committed);
  add_disc(s, 57.0, 1.75, 0.65);
  const Decision d = decide(&s, kNow, kP, m, path);
  EXPECT_EQ(d.mode, Plan::MODE_TRACK);
  EXPECT_EQ(d.state, PlanStatus::STATE_HOLD);
  EXPECT_EQ(d.reason, PlanStatus::REASON_PATH_BLOCKED);
  EXPECT_EQ(d.deny_flags, PlanStatus::DENY_PATH_BLOCKED);
  EXPECT_STREQ(d.label, "HOLD_FOR_OBSTACLE");
  ASSERT_TRUE(d.has_stop);

  // The stop point is the first point with speed 0; it is free, the next is not.
  std::size_t stop = 0;
  while (path[stop].speed > 0.0) {
    ++stop;
  }
  EXPECT_NEAR(path[stop].x, 54.6, 1e-9);
  EXPECT_DOUBLE_EQ(d.stop_line_x, path[stop].x + 0.9 + 0.3);
  const auto gap = [&](std::size_t i) {  // disc-to-disc clearance at path point i
    return std::hypot(57.0 - path[i].x, 1.75 - path[i].y) - 0.65 - 0.9;
  };
  EXPECT_GT(gap(stop), 0.5);
  EXPECT_LT(gap(stop + 1), 0.5);
  for (std::size_t i = stop; i < path.size(); ++i) {
    EXPECT_DOUBLE_EQ(path[i].speed, 0.0);
  }
  // Braking distance from where the obstacle appears: within a_dec.
  EXPECT_GT(path[stop].x - 45.0, 0.4 * 3.8 + 3.8 * 3.8 / (2.0 * 1.8));

  // Obstacle gone: the stop goes with it.
  s.obstacle_points.clear();
  const Decision clear = decide(&s, kNow, kP, m, path);
  EXPECT_FALSE(clear.has_stop);
  EXPECT_EQ(clear.state, PlanStatus::STATE_TRACKING);
  EXPECT_STREQ(clear.label, "COMMITTED");
  EXPECT_GT(path[stop].speed, 3.0);
}

TEST(Obstacle, RangeNoiseMovesTheStopByAtMostOneGridPoint) {
  // The nominal first blocked point is inside the 1.4 m radius by only 0.02 m,
  // so returns read 0.05 m too far (a disc of radius 0.60) free it. The stop
  // moves one 0.4 m grid point on; the true disc clearance there is 0.48 m.
  PlanMemory m;
  Scene s = good_scene(45.0);
  add_disc(s, 57.0, 1.75, 0.60);
  const Decision d = decide(&s, kNow, kP, m, path);
  ASSERT_TRUE(d.has_stop);
  const double stop_x = d.stop_line_x - 0.9 - 0.3;
  EXPECT_NEAR(stop_x, 55.0, 1e-9);
  double y = 0.0;
  for (const auto & pt : path) {
    if (std::fabs(pt.x - stop_x) < 1e-9) {
      y = pt.y;
    }
  }
  EXPECT_GT(std::hypot(57.0 - stop_x, 1.75 - y) - 0.65 - 0.9, 0.45);
}

TEST(Obstacle, StopBehindTheVehicleStillStopsIt) {
  // Vehicle already closer than the last free point: every point ahead is 0.
  PlanMemory m;
  Scene s = good_scene(55.5);
  add_disc(s, 57.0, 1.75, 0.65);
  const Decision d = decide(&s, kNow, kP, m, path);
  ASSERT_TRUE(d.has_stop);
  // The stop line is no further than stop_margin past the front, so Act's
  // limiter (margin 0.2 m) commands zero as well.
  EXPECT_LT(d.stop_line_x - 0.3, 55.5 + 0.9);
  for (const auto & pt : path) {
    if (pt.x >= 55.5) {
      EXPECT_DOUBLE_EQ(pt.speed, 0.0);
    }
  }
}

TEST(Obstacle, PassedObstacleIsIgnored) {
  PlanMemory m;
  Scene s = good_scene(60.0);
  add_disc(s, 57.0, 1.75, 0.65);
  const Decision d = decide(&s, kNow, kP, m, path);
  EXPECT_FALSE(d.has_stop);
  EXPECT_EQ(d.deny_flags, 0);
}

TEST(Obstacle, WorksNeverBlockAtAnyShift) {
  for (double shift : {-2.0, -1.0, 0.0, 1.0, 2.0}) {
    for (double ego_x : {10.0, 30.0, 45.0 + shift}) {
      PlanMemory m;
      Scene s = good_scene(ego_x);
      s.work_start += shift;
      s.work_end += shift;
      s.exit_x += shift;
      add_disc(s, 43.0 + shift, -1.75, 1.05);  // 0.05 m range noise outwards
      add_disc(s, 47.0 + shift, -1.75, 1.05);
      const Decision d = decide(&s, kNow, kP, m, path);
      EXPECT_FALSE(d.has_stop) << "shift=" << shift << " ego_x=" << ego_x;
      EXPECT_EQ(d.deny_flags, 0);
    }
  }
}

TEST(Obstacle, BeforeTheEntryLineItWinsOverTheEntryStop) {
  // The nearer stop is the obstacle stop, so it is reported as one, whatever
  // the entry conditions say (they stay visible in deny_flags).
  for (const uint8_t panel : {Scene::PANEL_STOP, Scene::PANEL_GO}) {
    PlanMemory m;
    Scene s = good_scene(10.0);
    s.panel_state = panel;
    add_disc(s, 20.0, -1.75, 0.65);
    const Decision d = decide(&s, kNow, kP, m, path);
    EXPECT_EQ(d.state, PlanStatus::STATE_HOLD);
    EXPECT_EQ(d.reason, PlanStatus::REASON_PATH_BLOCKED);
    EXPECT_STREQ(d.label, "HOLD_FOR_OBSTACLE");
    const uint8_t panel_bit = panel == Scene::PANEL_GO ? 0 : PlanStatus::DENY_PANEL;
    EXPECT_EQ(d.deny_flags, panel_bit | PlanStatus::DENY_PATH_BLOCKED);
    ASSERT_TRUE(d.has_stop);
    EXPECT_LT(d.stop_line_x - 0.3, 20.0 - 0.65 - 0.5 + 1e-9);  // front stops >= 0.5 m short of it
    EXPECT_GT(d.stop_line_x, 17.0);
  }
}

TEST(Obstacle, OnTheBypassItDeniesEntryAtTheEntryLine) {
  // Not committed: do not drive into the opposing lane to wait there.
  PlanMemory m;
  Scene s = good_scene(15.0);
  add_disc(s, 45.0, 1.75, 0.9);
  const Decision d = decide(&s, kNow, kP, m, path);
  EXPECT_STREQ(d.label, "HOLD_AT_ENTRY");
  EXPECT_DOUBLE_EQ(d.stop_line_x, 25.0);
}

// ── Strings ─────────────────────────────────────────────────────────────────

TEST(Strings, AllLabelsFitStringBound) {
  for (uint8_t r : {PlanStatus::REASON_NONE, PlanStatus::REASON_NO_SCENE,
                    PlanStatus::REASON_SCENE_FUTURE, PlanStatus::REASON_SCENE_STALE,
                    PlanStatus::REASON_SENSE_FAULT, PlanStatus::REASON_NO_GEOMETRY,
                    PlanStatus::REASON_ENTRY_DENIED, PlanStatus::REASON_LIDAR_STALE,
                    PlanStatus::REASON_PATH_BLOCKED, PlanStatus::REASON_FAULT}) {
    EXPECT_STRNE(plan_reason_to_string(r), "UNKNOWN");
    EXPECT_LE(std::strlen(plan_reason_to_string(r)), 32u);
  }
  for (const char * l : {"HOLD_AT_ENTRY", "HOLD_FOR_OBSTACLE", "ENTRY_GO", "COMMITTED", "NO_SCENE",
                         "NO_GEOMETRY", "FAULT"}) {
    EXPECT_LE(std::strlen(l), 32u);
  }
}

// ── Parameters ──────────────────────────────────────────────────────────────

// The graded launch loads no parameter file, so the code defaults are what is
// graded. config/plan.yaml documents them and must not drift from them.
TEST(Params, ConfigFileMatchesCodeDefaults) {
  std::ifstream file(PLAN_YAML);
  ASSERT_TRUE(file.is_open()) << PLAN_YAML;
  std::map<std::string, double> values;
  std::string line;
  while (std::getline(file, line)) {
    const auto first = line.find_first_not_of(' ');
    const auto colon = line.find(':');
    if (first == std::string::npos || line[first] == '#' || colon == std::string::npos) {
      continue;
    }
    std::istringstream rest(line.substr(colon + 1));
    double value = 0.0;
    if (rest >> value) {  // skips "plan:", "ros__parameters:" and "use_sim_time: true"
      values[line.substr(first, colon - first)] = value;
    }
  }
  const PlanParams d{};
  const std::map<std::string, double> expected = {
    {"scene_timeout", d.scene_timeout}, {"v_cruise", d.v_cruise}, {"a_dec", d.a_dec},
    {"stop_margin", d.stop_margin}, {"obstacle_margin", d.obstacle_margin}};
  EXPECT_EQ(values, expected);
}
