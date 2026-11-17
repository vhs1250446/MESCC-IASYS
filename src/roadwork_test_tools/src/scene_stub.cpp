// TEST TOOL ONLY: stands in for the Sense node so Plan and Act can be exercised
// on S1-S5 without perception. It publishes /solution/scene from
// /vehicle/odometry and from the scenario script in docs/SCENARIOS.md, which it
// replays from the scenario number and sim time. It reads no camera, LiDAR,
// radar or beacon, so it must never be part of a graded launch.
//
// What it scripts, with the limits of the real sensors (docs/INTERFACES.md):
//   all  works discs as obstacle points (LiDAR, <= 40 m) and static radar targets
//   2    panel STOP until `go_after`
//   3    traffic disc as a radar target (<= 80 m, +/-60 deg) plus obstacle points
//   4    panel UNKNOWN for 2 <= t < 8.2 (blackout + 3 GO frames), no new beacon for 2 <= t < 8
//   5    obstacle disc for 8 s from the first ego x >= 45 + work_shift
#include <cmath>
#include <functional>
#include <memory>

#include "nav_msgs/msg/odometry.hpp"
#include "rclcpp/rclcpp.hpp"
#include "roadwork_solution_msgs/msg/scene.hpp"

using Scene = roadwork_solution_msgs::msg::Scene;
using Odometry = nav_msgs::msg::Odometry;

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kLidarRange = 40.0;         // m
constexpr double kRadarRange = 80.0;         // m
constexpr double kRadarHalfFov = kPi / 3.0;  // rad
constexpr std::size_t kMaxPoints = 360;      // ObstaclePoint[<=360]
constexpr std::size_t kMaxTargets = 32;      // RadarTarget[<=32]
}  // namespace

class SceneStub : public rclcpp::Node {
public:
  SceneStub() : Node("scene_stub") {
    scenario_ = declare_parameter<int>("scenario", 1);
    work_shift_ = declare_parameter<double>("work_shift", 0.0);
    traffic_speed_ = declare_parameter<double>("traffic_speed", 3.0);
    speed_limit_ = declare_parameter<double>("speed_limit", 4.0);
    go_after_ = declare_parameter<double>("go_after", 0.0);
    declare_parameter<bool>("publish_enabled", true);
    declare_parameter<bool>("sense_fault", false);

    odom_sub_ = create_subscription<Odometry>(
        "/vehicle/odometry", rclcpp::SensorDataQoS(),
        [this](const Odometry::SharedPtr m) { odom_ = m; });
    pub_ = create_publisher<Scene>("/solution/scene", rclcpp::QoS(1).reliable());
    timer_ = rclcpp::create_timer(this, get_clock(), rclcpp::Duration::from_seconds(0.1),
                                  std::bind(&SceneStub::on_tick, this));
    RCLCPP_WARN(get_logger(), "scene_stub: scripted Scene (scenario=%d, go_after=%.1f s, "
                "work_shift=%.1f, traffic_speed=%.1f). Test tool only.",
                scenario_, go_after_, work_shift_, traffic_speed_);
  }

private:
  // One disc of the world as the sensors would report it: obstacle points on
  // the arc facing the vehicle (LiDAR) and one target at its centre (radar).
  void add_disc(Scene & s, double cx, double cy, double r, double vx) const {
    const auto & pose = odom_->pose.pose;
    const double ex = pose.position.x, ey = pose.position.y;
    const double yaw = 2.0 * std::atan2(pose.orientation.z, pose.orientation.w);
    const double dx = cx - ex, dy = cy - ey;
    const double range = std::hypot(dx, dy);

    if (range - r <= kLidarRange) {
      const double facing = std::atan2(-dy, -dx);
      for (int k = -4; k <= 4 && s.obstacle_points.size() < kMaxPoints; ++k) {
        const double a = facing + k * (kPi / 9.0);  // 20 deg steps over +/-80 deg
        roadwork_solution_msgs::msg::ObstaclePoint p;
        p.x = cx + r * std::cos(a);
        p.y = cy + r * std::sin(a);
        s.obstacle_points.push_back(p);
      }
    }
    const double azimuth = std::atan2(std::sin(std::atan2(dy, dx) - yaw),
                                      std::cos(std::atan2(dy, dx) - yaw));
    if (range > 0.1 && range <= kRadarRange && std::fabs(azimuth) <= kRadarHalfFov &&
        s.radar_targets.size() < kMaxTargets) {
      roadwork_solution_msgs::msg::RadarTarget t;
      t.x = cx;
      t.y = cy;
      t.radial_speed = vx * dx / range;  // range rate of the target alone
      s.radar_targets.push_back(t);
    }
  }

  void on_tick() {
    const rclcpp::Time now = get_clock()->now();
    if (now.nanoseconds() == 0 || !odom_ || !get_parameter("publish_enabled").as_bool()) {
      return;
    }
    const double t = now.seconds();
    const double ego_x = odom_->pose.pose.position.x;
    const bool blackout = scenario_ == 4 && t >= 2.0 && t < 8.0;

    Scene s;
    s.header.stamp = now;
    s.header.frame_id = "map";
    s.seq = ++seq_;
    s.odom_stamp = odom_->header.stamp;
    s.lidar_stamp = now;
    s.radar_stamp = now;
    s.camera_stamp = now;
    s.ego_x = ego_x;

    // Beacon: 2 Hz, none during the S4 blackout; valid for 1.2 s after its stamp.
    if (!blackout) {
      beacon_time_ = std::floor(t / 0.5) * 0.5;
    }
    s.beacon_stamp = rclcpp::Time(static_cast<int64_t>(beacon_time_ * 1e9), RCL_ROS_TIME);
    s.beacon_valid = t - beacon_time_ <= 1.2;
    s.entry_x = 25.0;
    s.work_start = 42.0 + work_shift_;
    s.work_end = 49.0 + work_shift_;
    s.exit_x = 68.0 + work_shift_;
    s.speed_limit = s.beacon_valid ? speed_limit_ : 0.0;
    s.pass_side = 1;

    // Panel: blank frames give UNKNOWN; GO needs 3 frames (0.2 s) after they end.
    if (scenario_ == 4 && t >= 2.0 && t < 8.2) {
      s.panel_state = Scene::PANEL_UNKNOWN;
    } else {
      s.panel_state = t >= go_after_ ? Scene::PANEL_GO : Scene::PANEL_STOP;
    }

    // World discs (docs/SCENARIOS.md).
    add_disc(s, 43.0 + work_shift_, -1.75, 1.0, 0.0);
    add_disc(s, 47.0 + work_shift_, -1.75, 1.0, 0.0);
    if (scenario_ == 3) {
      const double traffic_x = 82.0 - traffic_speed_ * t;
      if (traffic_x > -5.0) {
        add_disc(s, traffic_x, 1.75, 0.9, -traffic_speed_);
      }
    }
    if (scenario_ == 5) {
      if (hazard_start_ < 0.0 && ego_x >= 45.0 + work_shift_) {
        hazard_start_ = t;
      }
      if (hazard_start_ >= 0.0 && t - hazard_start_ < 8.0) {
        add_disc(s, 57.0 + work_shift_, 1.75, 0.65, 0.0);
      }
    }

    s.stale_flags = s.beacon_valid ? 0 : Scene::STALE_BEACON;
    if (get_parameter("sense_fault").as_bool()) {
      s.sense_status = Scene::SENSE_FAULT;
    } else {
      s.sense_status = s.beacon_valid ? Scene::SENSE_OK : Scene::SENSE_DEGRADED;
    }
    s.sense_state = "SCENE_STUB";
    pub_->publish(s);
  }

  int scenario_;
  double work_shift_, traffic_speed_, speed_limit_, go_after_;
  double beacon_time_ = 0.0;
  double hazard_start_ = -1.0;
  uint32_t seq_ = 0;
  Odometry::SharedPtr odom_;
  rclcpp::Subscription<Odometry>::SharedPtr odom_sub_;
  rclcpp::Publisher<Scene>::SharedPtr pub_;
  rclcpp::TimerBase::SharedPtr timer_;
};

int main(int argc, char ** argv) {
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<SceneStub>());
  rclcpp::shutdown();
  return 0;
}
