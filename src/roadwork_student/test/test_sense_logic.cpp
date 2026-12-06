// Tests for sense_logic (team_docs/SENSE_NODE.md). The last group checks the
// projection, ego-motion removal and panel classifier against the simulator's
// own sensor model (roadwork_core/simulator.hpp), used here as ground truth only.
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include "roadwork_core/simulator.hpp"
#include "roadwork_solution_msgs/msg/scene.hpp"
#include "roadwork_student/sense_logic.hpp"

using namespace roadwork_student;
using LaserScan = sensor_msgs::msg::LaserScan;
using RadarDetections = roadwork_interfaces::msg::RadarDetections;
using RadarDetection = roadwork_interfaces::msg::RadarDetection;
using Image = sensor_msgs::msg::Image;
using Scene = roadwork_solution_msgs::msg::Scene;

namespace {

constexpr double kPi = 3.14159265358979323846;

builtin_interfaces::msg::Time stamp(double t) {
  builtin_interfaces::msg::Time s;
  const auto ns = static_cast<int64_t>(std::llround(t * 1e9));
  s.sec = static_cast<int32_t>(ns / 1000000000);
  s.nanosec = static_cast<uint32_t>(ns % 1000000000);
  return s;
}

OdomSample pose(double x, double y, double yaw, double v = 0.0, double t = 1.0) {
  OdomSample p;
  p.stamp = stamp(t);
  p.t = t;
  p.x = x;
  p.y = y;
  p.yaw = yaw;
  p.v = v;
  return p;
}

// Scan in the simulator's layout with no returns.
LaserScan empty_scan(double t = 1.0) {
  LaserScan s;
  s.header.stamp = stamp(t);
  s.header.frame_id = "base_link";
  s.angle_min = static_cast<float>(-kPi);
  s.angle_increment = static_cast<float>(2.0 * kPi / 360.0);
  s.angle_max = s.angle_min + 359.0F * s.angle_increment;
  s.range_min = 0.1F;
  s.range_max = 40.0F;
  s.ranges.assign(360, std::numeric_limits<float>::infinity());
  return s;
}

RadarDetection detection(double range, double azimuth, double radial_velocity) {
  RadarDetection d;
  d.range = range;
  d.azimuth = azimuth;
  d.radial_velocity = radial_velocity;
  return d;
}

// 96x64 rgb8 panel: background grey, optional disk of radius 18 in one colour.
Image panel(int disk_channel, int disk_level = 200, int off_level = 25, int background = 35) {
  Image im;
  im.header.frame_id = "panel_crop";
  im.width = 96;
  im.height = 64;
  im.encoding = "rgb8";
  im.step = 96 * 3;
  im.data.resize(96 * 64 * 3);
  for (int y = 0; y < 64; ++y) {
    for (int x = 0; x < 96; ++x) {
      const bool disk = disk_channel >= 0 && (x - 48) * (x - 48) + (y - 32) * (y - 32) < 18 * 18;
      for (int k = 0; k < 3; ++k) {
        im.data[(y * 96 + x) * 3 + k] =
            static_cast<uint8_t>(disk ? (k == disk_channel ? disk_level : off_level) : background);
      }
    }
  }
  return im;
}

}  // namespace

// ── Time ─────────────────────────────────────────────────────────────────────

TEST(Fresh, AgeUpToTtlInclusiveAndNoFuture) {
  EXPECT_TRUE(fresh(10.15, 10.0, 0.15));  // exactly one TTL, despite rounding
  EXPECT_FALSE(fresh(10.1501, 10.0, 0.15));
  EXPECT_TRUE(fresh(10.0, 10.0 + 0.5e-6, 0.15));
  EXPECT_FALSE(fresh(10.0, 10.0 + 2e-6, 0.15));  // future stamp
  EXPECT_FALSE(fresh(10.0, -1.0, 0.15));
  EXPECT_FALSE(fresh(10.0, std::nan(""), 0.15));
}

// ── Odometry and association ─────────────────────────────────────────────────

TEST(Odometry, YawFromQuaternionAndSpeed) {
  nav_msgs::msg::Odometry m;
  m.header.stamp = stamp(2.5);
  m.header.frame_id = "map";
  m.child_frame_id = "base_link";
  m.pose.pose.position.x = 30.0;
  m.pose.pose.position.y = -1.0;
  m.pose.pose.orientation.z = std::sin(0.3 / 2.0);
  m.pose.pose.orientation.w = std::cos(0.3 / 2.0);
  m.twist.twist.linear.x = 3.8;
  const auto s = odom_sample(m);
  ASSERT_TRUE(s.has_value());
  EXPECT_NEAR(s->t, 2.5, 1e-9);
  EXPECT_NEAR(s->yaw, 0.3, 1e-12);
  EXPECT_DOUBLE_EQ(s->v, 3.8);

  auto bad = m;
  bad.child_frame_id = "odom";
  EXPECT_FALSE(odom_sample(bad).has_value());
  bad = m;
  bad.twist.twist.linear.x = std::nan("");
  EXPECT_FALSE(odom_sample(bad).has_value());
  bad = m;
  bad.pose.pose.orientation.z = bad.pose.pose.orientation.w = 0.0;
  EXPECT_FALSE(odom_sample(bad).has_value());
}

TEST(Association, OnlyTheSampleWithTheSameStamp) {
  std::deque<OdomSample> h = {pose(10.0, -1.75, 0.0, 3.0, 4.90), pose(10.15, -1.75, 0.0, 3.0, 4.95),
                              pose(10.3, -1.75, 0.0, 3.0, 5.00)};
  const OdomSample * s = odom_at(h, 4.95);
  ASSERT_NE(s, nullptr);
  EXPECT_DOUBLE_EQ(s->x, 10.15);
  EXPECT_EQ(odom_at(h, 5.05), nullptr);  // newer than every sample: wait, never extrapolate
  EXPECT_EQ(odom_at(h, 4.925), nullptr);
}

// ── LiDAR ────────────────────────────────────────────────────────────────────

TEST(Lidar, ProjectsRayIntoMap) {
  // Ray i has angle -pi + i deg in base_link (docs/INTERFACES.md).
  LaserScan s = empty_scan();
  s.ranges[180] = 10.0F;  // 0 deg: straight ahead
  s.ranges[270] = 2.0F;   // +90 deg: to the left
  std::vector<ObstaclePoint> out;
  ASSERT_TRUE(project_scan(s, pose(20.0, -1.0, 0.0), out));
  ASSERT_EQ(out.size(), 2u);
  EXPECT_NEAR(out[0].x, 30.0, 1e-5);
  EXPECT_NEAR(out[0].y, -1.0, 1e-5);
  EXPECT_NEAR(out[1].x, 20.0, 1e-5);
  EXPECT_NEAR(out[1].y, 1.0, 1e-5);

  // Heading +90 deg in map: base_link -90 deg (ray 90) points along map +x,
  // base_link -180 deg (ray 0) along map -y.
  s = empty_scan();
  s.ranges[90] = 5.0F;
  s.ranges[0] = 0.5F;
  ASSERT_TRUE(project_scan(s, pose(20.0, -1.0, kPi / 2.0), out));
  ASSERT_EQ(out.size(), 2u);
  EXPECT_NEAR(out[0].x, 20.0, 1e-5);
  EXPECT_NEAR(out[0].y, -1.5, 1e-5);
  EXPECT_NEAR(out[1].x, 25.0, 1e-5);
  EXPECT_NEAR(out[1].y, -1.0, 1e-5);
}

TEST(Lidar, DropsNoReturnOutOfRangeAndRoadEdge) {
  LaserScan s = empty_scan();
  s.ranges[180] = 0.05F;  // below range_min
  s.ranges[181] = 40.5F;  // above range_max
  s.ranges[270] = 4.8F;   // y = -1.75 + 4.8 = 3.05: road edge
  s.ranges[90] = 1.0F;    // y = -2.75: kept
  std::vector<ObstaclePoint> out;
  ASSERT_TRUE(project_scan(s, pose(10.0, -1.75, 0.0), out));  // the edge return counts as a return
  ASSERT_EQ(out.size(), 1u);
  EXPECT_NEAR(out[0].y, -2.75, 1e-5);
}

TEST(Lidar, UnusableScans) {
  std::vector<ObstaclePoint> out;
  LaserScan s = empty_scan();
  EXPECT_FALSE(project_scan(s, pose(10, -1.75, 0), out));  // no return at all
  s.ranges[100] = 5.0F;
  s.ranges[200] = std::nanf("");
  EXPECT_FALSE(project_scan(s, pose(10, -1.75, 0), out));
  EXPECT_TRUE(out.empty());
  s = empty_scan();
  s.ranges[100] = 5.0F;
  s.header.frame_id = "map";
  EXPECT_FALSE(project_scan(s, pose(10, -1.75, 0), out));
  s = empty_scan();
  s.ranges.resize(359, 5.0F);
  EXPECT_FALSE(project_scan(s, pose(10, -1.75, 0), out));
}

// ── Radar ────────────────────────────────────────────────────────────────────

TEST(Radar, RemovesEgoMotion) {
  // Ego at 3 m/s; a static object 30 deg to the left reads -3*cos(30 deg).
  RadarDetections m;
  m.header.frame_id = "base_link";
  m.detections.push_back(detection(20.0, kPi / 6.0, -3.0 * std::cos(kPi / 6.0)));
  // Oncoming at 2 m/s, straight ahead: -2 - 3.
  m.detections.push_back(detection(50.0, 0.0, -5.0));
  std::vector<RadarTarget> out;
  ASSERT_TRUE(project_radar(m, pose(10.0, -1.75, 0.0, 3.0), out));
  ASSERT_EQ(out.size(), 2u);
  EXPECT_NEAR(out[0].x, 10.0 + 20.0 * std::cos(kPi / 6.0), 1e-9);
  EXPECT_NEAR(out[0].y, -1.75 + 10.0, 1e-9);
  EXPECT_NEAR(out[0].radial_speed, 0.0, 1e-12);
  EXPECT_NEAR(out[1].radial_speed, -2.0, 1e-12);
}

TEST(Radar, NearestFirstAtMost32) {
  RadarDetections m;
  m.header.frame_id = "base_link";
  for (int i = 40; i > 0; --i) {
    m.detections.push_back(detection(static_cast<double>(i), 0.0, 0.0));
  }
  std::vector<RadarTarget> out;
  ASSERT_TRUE(project_radar(m, pose(0.0, 0.0, 0.0), out));
  ASSERT_EQ(out.size(), 32u);
  EXPECT_DOUBLE_EQ(out.front().x, 1.0);
  EXPECT_DOUBLE_EQ(out.back().x, 32.0);
}

TEST(Radar, EmptyIsUsableMalformedIsNot) {
  RadarDetections m;
  m.header.frame_id = "base_link";
  std::vector<RadarTarget> out;
  EXPECT_TRUE(project_radar(m, pose(0, 0, 0), out));  // nothing in the field of view
  m.detections.push_back(detection(10.0, 0.1, std::nan("")));
  EXPECT_FALSE(project_radar(m, pose(0, 0, 0), out));
  m.detections.back().radial_velocity = 0.0;
  m.detections.back().range = -1.0;
  EXPECT_FALSE(project_radar(m, pose(0, 0, 0), out));
  m.detections.back().range = 10.0;
  m.header.frame_id = "map";
  EXPECT_FALSE(project_radar(m, pose(0, 0, 0), out));
  EXPECT_TRUE(out.empty());
}

// ── Panel ────────────────────────────────────────────────────────────────────

TEST(Panel, ClassifiesSyntheticPanels) {
  EXPECT_EQ(classify_panel(panel(0)), Panel::STOP);
  EXPECT_EQ(classify_panel(panel(1)), Panel::GO);
  EXPECT_EQ(classify_panel(panel(-1)), Panel::UNKNOWN);  // blank
  EXPECT_EQ(classify_panel(panel(2)), Panel::UNKNOWN);   // blue is neither
  EXPECT_EQ(classify_panel(panel(0, 70, 35)), Panel::UNKNOWN);  // too faint: margin 35 < 50
}

TEST(Panel, FormatCheck) {
  Image im = panel(1);
  EXPECT_TRUE(panel_format_ok(im));
  im.encoding = "bgr8";
  EXPECT_FALSE(panel_format_ok(im));
  im = panel(1);
  im.data.resize(100);
  EXPECT_FALSE(panel_format_ok(im));
  im = panel(1);
  im.header.frame_id = "camera";
  EXPECT_FALSE(panel_format_ok(im));
}

TEST(PanelFilter, NeedsThreeConsecutiveFrames) {
  PanelFilter f;
  EXPECT_EQ(f.update(Panel::GO, 1.0), Panel::UNKNOWN);
  EXPECT_EQ(f.update(Panel::GO, 1.1), Panel::UNKNOWN);
  EXPECT_EQ(f.update(Panel::GO, 1.2), Panel::GO);
  EXPECT_EQ(f.update(Panel::GO, 1.3), Panel::GO);
}

TEST(PanelFilter, ContraryOrUnknownFrameWithdrawsAtOnce) {
  PanelFilter f;
  for (double t : {1.0, 1.1, 1.2}) {
    f.update(Panel::GO, t);
  }
  EXPECT_EQ(f.update(Panel::STOP, 1.3), Panel::UNKNOWN);
  EXPECT_EQ(f.update(Panel::GO, 1.4), Panel::UNKNOWN);  // count restarts
  for (double t : {1.5, 1.6}) {
    f.update(Panel::GO, t);
  }
  EXPECT_EQ(f.state(), Panel::GO);
  EXPECT_EQ(f.update(Panel::UNKNOWN, 1.7), Panel::UNKNOWN);  // blank frame (S4)
}

TEST(PanelFilter, LostFrameBreaksTheSequence) {
  PanelFilter f;
  f.update(Panel::GO, 1.0);
  f.update(Panel::GO, 1.1);
  EXPECT_EQ(f.update(Panel::GO, 1.3), Panel::UNKNOWN);  // 1.2 lost: not consecutive
  f.update(Panel::GO, 1.4);
  EXPECT_EQ(f.update(Panel::GO, 1.5), Panel::GO);
}

TEST(Panel, EnumMatchesScene) {
  EXPECT_EQ(static_cast<uint8_t>(Panel::UNKNOWN), Scene::PANEL_UNKNOWN);
  EXPECT_EQ(static_cast<uint8_t>(Panel::STOP), Scene::PANEL_STOP);
  EXPECT_EQ(static_cast<uint8_t>(Panel::GO), Scene::PANEL_GO);
}

// ── Against the simulator's sensor model ─────────────────────────────────────

namespace {

struct SimFrame {
  LaserScan scan;
  RadarDetections radar;
  Image image;
  OdomSample pose;
  std::vector<rw::Circle> objects;
};

// Places the ego at (x, y, yaw, v) and runs one simulator step that ends on a
// LiDAR/radar/camera tick at sim time (tick + 1) * dt, converting the
// observation exactly as simulator_node does.
SimFrame sim_frame(const rw::Config & cfg, int tick, double x, double y, double yaw, double v,
                   bool hazard) {
  rw::Simulator sim(cfg);
  sim.tick = tick;
  sim.time = tick * rw::dt;
  if (hazard) {
    sim.hazard_start = sim.time;
  }
  sim.ego = rw::Pose{x, y, yaw, v, 0.0};
  sim.step(rw::Command{sim.time, v, 0.0});
  const auto & o = sim.obs;
  EXPECT_EQ(sim.tick % 2, 0);
  EXPECT_DOUBLE_EQ(o.lidar_stamp, o.time);

  SimFrame f;
  f.scan = empty_scan(o.lidar_stamp);
  f.scan.angle_min = static_cast<float>(-rw::pi);
  f.scan.angle_increment = static_cast<float>(2 * rw::pi / 360);
  f.scan.ranges = o.ranges;
  f.radar.header.stamp = stamp(o.radar_stamp);
  f.radar.header.frame_id = "base_link";
  for (const auto & r : o.radar) {
    f.radar.detections.push_back(detection(r.range, r.azimuth, r.radial_velocity));
  }
  f.image = panel(-1);
  f.image.data = o.image.rgb;
  f.pose = pose(o.ego.x, o.ego.y, o.ego.yaw, o.ego.v, o.time);
  f.objects = sim.objects();
  return f;
}

// Distance from p to the nearest disc surface.
double surface_distance(const ObstaclePoint & p, const std::vector<rw::Circle> & objects) {
  double best = std::numeric_limits<double>::infinity();
  for (const auto & c : objects) {
    best = std::min(best, std::abs(std::hypot(p.x - c.x, p.y - c.y) - c.r));
  }
  return best;
}

struct Pose2 {
  double x, y, yaw;
};

// Poses along a bypass: own lane, ramps (with yaw), opposing lane, return.
const std::vector<Pose2> kPoses = {{6.0, -1.75, 0.0},  {15.0, -1.75, 0.0}, {23.8, -1.75, 0.0},
                                   {30.0, -0.8, 0.22}, {35.0, 1.0, 0.15},  {44.0, 1.75, 0.0},
                                   {48.0, 1.75, 0.0},  {56.0, 1.2, -0.2},  {62.0, -0.5, -0.2},
                                   {72.0, -1.75, 0.0}};

}  // namespace

// Every published point lies on a world disc (works, traffic, obstacle) within
// the range noise: no road edge and no misprojected ray reaches Plan.
TEST(AgainstSimulator, LidarPointsLieOnDiscs) {
  for (int scenario : {3, 5}) {
    for (double shift : {-2.0, 0.0, 2.0}) {
      for (unsigned seed : {1U, 2U, 3U}) {
        rw::Config cfg;
        cfg.scenario = scenario;
        cfg.seed = seed;
        cfg.work_shift = shift;
        cfg.traffic_speed = 3.0;
        cfg.noise = 0.05;
        for (const auto & p : kPoses) {
          // S3: put the traffic about 15 m ahead of the ego.
          const double t_traffic = std::max(0.1, (82.0 - (p.x + 15.0)) / cfg.traffic_speed);
          const int tick = scenario == 3 ? 2 * static_cast<int>(t_traffic / 0.1) + 1 : 41;
          const SimFrame f = sim_frame(cfg, tick, p.x, p.y, p.yaw, 3.8, scenario == 5);
          std::vector<ObstaclePoint> out;
          ASSERT_TRUE(project_scan(f.scan, f.pose, out));
          for (const auto & q : out) {
            EXPECT_LE(surface_distance(q, f.objects), cfg.noise + 1e-3)
                << "S" << scenario << " shift " << shift << " point (" << q.x << ", " << q.y
                << ") from ego (" << f.pose.x << ", " << f.pose.y << ")";
            EXPECT_LT(std::abs(q.y), sense_const::kRoadEdgeY);
          }
        }
      }
    }
  }
}

// The S5 obstacle and the S3 traffic are seen with several points once in range.
TEST(AgainstSimulator, LidarSeesObstacleAndTraffic) {
  rw::Config cfg;
  cfg.scenario = 5;
  cfg.noise = 0.05;
  for (double shift : {-2.0, 0.0, 2.0}) {
    cfg.work_shift = shift;
    // The trigger pose: rear axle at 45 + shift in the opposing lane.
    const SimFrame f = sim_frame(cfg, 41, 45.0 + shift, 1.75, 0.0, 3.8, true);
    std::vector<ObstaclePoint> out;
    ASSERT_TRUE(project_scan(f.scan, f.pose, out));
    int on_obstacle = 0;
    for (const auto & q : out) {
      on_obstacle += std::abs(std::hypot(q.x - (57.0 + shift), q.y - 1.75) - 0.65) <= 0.051;
    }
    EXPECT_GE(on_obstacle, 3) << "shift " << shift;
  }

  cfg.scenario = 3;
  cfg.work_shift = 0.0;
  for (double speed : {2.0, 4.0}) {
    cfg.traffic_speed = speed;
    // Ego waiting at the entry stop point, traffic 30 m ahead in the opposing lane.
    const int tick = 2 * static_cast<int>((82.0 - 53.8) / speed / 0.1) + 1;
    const SimFrame f = sim_frame(cfg, tick, 23.8, -1.75, 0.0, 0.0, false);
    std::vector<ObstaclePoint> out;
    ASSERT_TRUE(project_scan(f.scan, f.pose, out));
    int on_traffic = 0;
    for (const auto & q : out) {
      on_traffic += q.y > 0.0;
    }
    EXPECT_GE(on_traffic, 3) << "traffic " << speed;
  }
}

// Radar: every object in the field of view becomes one target at its centre,
// and after ego-motion removal a static object reads ~0 and traffic its own
// range rate.
TEST(AgainstSimulator, RadarTargetsAndEgoMotion) {
  for (int scenario : {3, 5}) {
    for (double speed : {2.0, 4.0}) {
      rw::Config cfg;
      cfg.scenario = scenario;
      cfg.traffic_speed = speed;
      cfg.noise = 0.05;
      for (const auto & p : kPoses) {
        const double t_traffic = std::max(0.1, (82.0 - (p.x + 25.0)) / speed);
        const int tick = scenario == 3 ? 2 * static_cast<int>(t_traffic / 0.1) + 1 : 41;
        const SimFrame f = sim_frame(cfg, tick, p.x, p.y, p.yaw, 3.8, scenario == 5);
        std::vector<RadarTarget> out;
        ASSERT_TRUE(project_radar(f.radar, f.pose, out));
        ASSERT_EQ(out.size(), f.radar.detections.size());
        for (const auto & t : out) {
          const rw::Circle * best = nullptr;
          double best_d = std::numeric_limits<double>::infinity();
          for (const auto & c : f.objects) {
            const double d = std::hypot(t.x - c.x, t.y - c.y);
            if (d < best_d) {
              best_d = d;
              best = &c;
            }
          }
          ASSERT_NE(best, nullptr);
          const double range = std::hypot(best->x - f.pose.x, best->y - f.pose.y);
          EXPECT_LE(best_d, 3 * cfg.noise + 0.0021 * range + 1e-6);
          const double own_rate = best->vx * (best->x - f.pose.x) / range;
          EXPECT_NEAR(t.radial_speed, own_rate, cfg.noise + 0.0021 * 3.8 + 1e-6)
              << "object kind " << best->kind;
          if (best->kind != 1) {
            EXPECT_GT(t.radial_speed, -0.5);  // never oncoming (PLAN_NODE.md yield rule)
          }
        }
      }
    }
  }
}

// Single-frame classification of simulator panels: S2 before 10 s is STOP,
// S1 is GO, the S4 blackout is UNKNOWN. Several seeds (the noise differs).
TEST(AgainstSimulator, PanelConfusionMatrixIsDiagonal) {
  struct Case {
    int scenario;
    int tick;
    Panel expected;
  };
  const std::vector<Case> cases = {{2, 41, Panel::STOP}, {2, 151, Panel::STOP},
                                   {2, 201, Panel::GO},  {1, 41, Panel::GO},
                                   {4, 41, Panel::UNKNOWN}, {4, 141, Panel::UNKNOWN},
                                   {4, 161, Panel::GO}};
  for (unsigned seed = 1; seed <= 10; ++seed) {
    for (const auto & c : cases) {
      rw::Config cfg;
      cfg.scenario = c.scenario;
      cfg.seed = seed;
      const SimFrame f = sim_frame(cfg, c.tick, 10.0, -1.75, 0.0, 0.0, false);
      ASSERT_TRUE(panel_format_ok(f.image));
      EXPECT_EQ(classify_panel(f.image), c.expected)
          << "S" << c.scenario << " tick " << c.tick << " seed " << seed;
    }
  }
}
