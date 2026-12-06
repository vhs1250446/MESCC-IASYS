// Sense node: odometry, LiDAR, radar, camera and beacon -> /solution/scene.
// Contracts: team_docs/SENSE_PLAN_CONTRACT.md (wire format),
// team_docs/SENSE_NODE.md (this node's decisions). Wiring only: projection,
// ego-motion removal and panel classification are in sense_logic.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "builtin_interfaces/msg/time.hpp"
#include "nav_msgs/msg/odometry.hpp"
#include "rclcpp/rclcpp.hpp"
#include "roadwork_interfaces/msg/radar_detections.hpp"
#include "roadwork_interfaces/msg/roadwork_beacon.hpp"
#include "roadwork_solution_msgs/msg/scene.hpp"
#include "roadwork_student/sense_logic.hpp"
#include "sensor_msgs/msg/image.hpp"
#include "sensor_msgs/msg/laser_scan.hpp"

using Odometry = nav_msgs::msg::Odometry;
using RadarDetections = roadwork_interfaces::msg::RadarDetections;
using RoadworkBeacon = roadwork_interfaces::msg::RoadworkBeacon;
using Scene = roadwork_solution_msgs::msg::Scene;
using Image = sensor_msgs::msg::Image;
using LaserScan = sensor_msgs::msg::LaserScan;
using Time = builtin_interfaces::msg::Time;

namespace rs = roadwork_student;
namespace sc = roadwork_student::sense_const;

namespace {
constexpr double kPeriod = 0.1;  // s, 10 Hz (SENSE_PLAN_CONTRACT)

bool valid_stamp(const Time & stamp) {
  return stamp.sec >= 0 && stamp.nanosec < 1000000000U;
}

// The newest message of one stream, and the evidence derived from the newest
// message that could be associated with odometry (SENSE_NODE.md "Association").
template <class Msg, class Item>
struct Stream {
  typename Msg::SharedPtr latest;  // newest message received
  bool latest_done = false;        // latest has been associated and processed
  bool has_evidence = false;       // some message has been processed
  bool usable = false;             // that message passed its checks
  Time stamp;                      // its stamp
  double t = 0.0;                  // its stamp, s
  rs::OdomSample pose;             // the odometry it was projected with
  std::vector<Item> items;         // obstacle points or radar targets

  bool accept(const typename Msg::SharedPtr & msg) {
    if (!valid_stamp(msg->header.stamp)) {
      return false;
    }
    const double t_msg = rs::to_sec(msg->header.stamp);
    if (latest && t_msg <= rs::to_sec(latest->header.stamp)) {
      return false;  // repeated or out-of-order message
    }
    latest = msg;
    latest_done = false;
    return true;
  }

  // Processes `latest` once its odometry has arrived; until then the previous
  // evidence stays in place (and ages out).
  template <class Project>
  void associate(const std::deque<rs::OdomSample> & history, Project project) {
    if (!latest || latest_done) {
      return;
    }
    const rs::OdomSample * odom = rs::odom_at(history, rs::to_sec(latest->header.stamp));
    if (odom == nullptr) {
      return;
    }
    latest_done = true;
    has_evidence = true;
    stamp = latest->header.stamp;
    t = rs::to_sec(stamp);
    pose = *odom;
    usable = project(*latest, *odom, items);
  }

  bool fresh(double now) const { return has_evidence && usable && rs::fresh(now, t, sc::kSensorTtl); }

  void reset() { *this = Stream(); }
};
}  // namespace

class SenseNode : public rclcpp::Node {
public:
  SenseNode() : Node("sense") {
    lidar_.items.reserve(sc::kMaxObstaclePoints);
    radar_.items.reserve(sc::kMaxRadarTargets);
    scene_pub_ = create_publisher<Scene>("/solution/scene", rclcpp::QoS(1).reliable());
    odom_sub_ = create_subscription<Odometry>(
        "/vehicle/odometry", rclcpp::SensorDataQoS(),
        std::bind(&SenseNode::on_odometry, this, std::placeholders::_1));
    lidar_sub_ = create_subscription<LaserScan>(
        "/lidar/scan", rclcpp::SensorDataQoS(),
        std::bind(&SenseNode::on_lidar, this, std::placeholders::_1));
    radar_sub_ = create_subscription<RadarDetections>(
        "/radar/detections", rclcpp::SensorDataQoS(),
        std::bind(&SenseNode::on_radar, this, std::placeholders::_1));
    camera_sub_ = create_subscription<Image>(
        "/camera/image_raw", rclcpp::SensorDataQoS(),
        std::bind(&SenseNode::on_camera, this, std::placeholders::_1));
    beacon_sub_ = create_subscription<RoadworkBeacon>(
        "/infra/roadwork/beacon", rclcpp::QoS(10).reliable(),
        std::bind(&SenseNode::on_beacon, this, std::placeholders::_1));
    timer_ = rclcpp::create_timer(this, get_clock(), rclcpp::Duration::from_seconds(kPeriod),
                                  std::bind(&SenseNode::on_tick, this));
    if (!get_parameter("use_sim_time").as_bool()) {
      RCLCPP_WARN(get_logger(), "use_sim_time is false: stamps will not match /clock");
    }
  }

private:
  void on_odometry(const Odometry::SharedPtr msg) {
    const std::optional<rs::OdomSample> s = rs::odom_sample(*msg);
    if (!s || (!odom_history_.empty() && s->t <= odom_history_.back().t)) {
      return;
    }
    odom_history_.push_back(*s);
    if (odom_history_.size() > sc::kOdomHistory) {
      odom_history_.pop_front();
    }
    has_input_ = true;
  }

  void on_lidar(const LaserScan::SharedPtr msg) {
    has_input_ = lidar_.accept(msg) || has_input_;
  }

  void on_radar(const RadarDetections::SharedPtr msg) {
    has_input_ = radar_.accept(msg) || has_input_;
  }

  void on_camera(const Image::SharedPtr msg) {
    if (!valid_stamp(msg->header.stamp)) {
      return;
    }
    const double t = rs::to_sec(msg->header.stamp);
    if (camera_received_ && t <= camera_time_) {
      return;  // a repeated frame must not add GO evidence
    }
    camera_received_ = true;
    camera_time_ = t;
    camera_stamp_ = msg->header.stamp;
    camera_valid_ = rs::panel_format_ok(*msg);
    has_input_ = true;
    if (!camera_valid_) {
      panel_.reset();
      return;
    }
    raw_panel_ = rs::classify_panel(*msg);
    panel_.update(raw_panel_, t);
  }

  void on_beacon(const RoadworkBeacon::SharedPtr msg) {
    if (!valid_stamp(msg->header.stamp)) {
      return;
    }
    const double t = rs::to_sec(msg->header.stamp);
    if (beacon_received_ && t <= beacon_time_) {
      return;
    }
    const bool ok = msg->header.frame_id == "map" && std::isfinite(msg->valid_for) &&
                    msg->valid_for > 0.0 && std::isfinite(msg->entry_x) &&
                    std::isfinite(msg->work_start) && std::isfinite(msg->work_end) &&
                    std::isfinite(msg->exit_x) && std::isfinite(msg->speed_limit) &&
                    msg->speed_limit > 0.0 && msg->pass_side == 1;
    has_input_ = true;
    if (!ok) {
      return;  // a malformed beacon refreshes nothing
    }
    beacon_received_ = true;
    beacon_time_ = t;
    beacon_stamp_ = msg->header.stamp;
    beacon_valid_for_ = std::min(msg->valid_for, sc::kBeaconValidFor);
    entry_x_ = msg->entry_x;
    work_start_ = msg->work_start;
    work_end_ = msg->work_end;
    exit_x_ = msg->exit_x;
    speed_limit_ = msg->speed_limit;
    pass_side_ = msg->pass_side;
  }

  void on_tick() {
    const rclcpp::Time now = get_clock()->now();
    if (now.nanoseconds() == 0) {
      return;  // sim clock not started
    }
    if (last_tick_ && now < *last_tick_) {
      RCLCPP_WARN(get_logger(), "Simulation time moved backwards: resetting Sense state");
      reset();
    }
    last_tick_ = now;
    if (!has_input_) {
      return;
    }
    const double t = now.seconds();

    lidar_.associate(odom_history_, rs::project_scan);
    radar_.associate(odom_history_, rs::project_radar);
    const bool lidar_ok = lidar_.fresh(t);
    const bool radar_ok = radar_.fresh(t);
    const bool camera_ok = camera_received_ && camera_valid_ &&
                           rs::fresh(t, camera_time_, sc::kSensorTtl);
    const bool beacon_ok = beacon_received_ && rs::fresh(t, beacon_time_, beacon_valid_for_);

    // Ego pose: the one the LiDAR points were projected with, else the newest.
    std::optional<rs::OdomSample> pose;
    if (lidar_ok) {
      pose = lidar_.pose;
    } else if (!odom_history_.empty()) {
      pose = odom_history_.back();
    }

    Scene & s = scene_;
    s.header.stamp = now;
    s.header.frame_id = "map";
    s.seq = ++seq_;
    s.odom_stamp = pose ? pose->stamp : Time();
    s.lidar_stamp = lidar_.stamp;
    s.radar_stamp = radar_.stamp;
    s.camera_stamp = camera_stamp_;
    s.beacon_stamp = beacon_stamp_;
    s.ego_x = pose ? pose->x : 0.0;

    s.beacon_valid = beacon_ok;
    s.entry_x = entry_x_;
    s.work_start = work_start_;
    s.work_end = work_end_;
    s.exit_x = exit_x_;
    s.speed_limit = beacon_ok ? speed_limit_ : 0.0;
    s.pass_side = pass_side_;

    s.panel_state = camera_ok ? static_cast<uint8_t>(panel_.state()) : Scene::PANEL_UNKNOWN;

    s.obstacle_points.clear();
    if (lidar_ok) {
      s.obstacle_points.assign(lidar_.items.begin(), lidar_.items.end());
    }
    s.radar_targets.clear();
    if (radar_ok) {
      s.radar_targets.assign(radar_.items.begin(), radar_.items.end());
    }

    uint8_t stale = 0;
    stale |= lidar_ok ? 0 : Scene::STALE_LIDAR;
    stale |= radar_ok ? 0 : Scene::STALE_RADAR;
    stale |= camera_ok ? 0 : Scene::STALE_CAMERA;
    stale |= beacon_ok ? 0 : Scene::STALE_BEACON;
    s.stale_flags = stale;

    if (!lidar_ok || !camera_ok || !pose) {
      s.sense_status = Scene::SENSE_FAULT;
      s.sense_state = "FAULT";
    } else if (!radar_ok || !beacon_ok) {
      s.sense_status = Scene::SENSE_DEGRADED;
      s.sense_state = "DEGRADED";
    } else {
      s.sense_status = Scene::SENSE_OK;
      s.sense_state = "RUNNING";
    }
    scene_pub_->publish(s);
    log_transition(s);
  }

  // One line whenever the health, the stale bits or the panel state change.
  void log_transition(const Scene & s) {
    if (s.sense_status == logged_status_ && s.stale_flags == logged_stale_ &&
        s.panel_state == logged_panel_) {
      return;
    }
    RCLCPP_INFO(get_logger(),
                "Sense %s (stale 0x%02x, panel %s, raw %s, points %zu, targets %zu, "
                "lidar %s, radar %s)",
                s.sense_state.c_str(), s.stale_flags,
                rs::panel_to_string(static_cast<rs::Panel>(s.panel_state)),
                rs::panel_to_string(raw_panel_), s.obstacle_points.size(),
                s.radar_targets.size(), lidar_.usable ? "ok" : "unusable",
                radar_.usable ? "ok" : "unusable");
    logged_status_ = s.sense_status;
    logged_stale_ = s.stale_flags;
    logged_panel_ = s.panel_state;
  }

  void reset() {
    odom_history_.clear();
    lidar_.reset();
    radar_.reset();
    camera_received_ = false;
    camera_valid_ = false;
    camera_time_ = 0.0;
    camera_stamp_ = Time();
    panel_.reset();
    raw_panel_ = rs::Panel::UNKNOWN;
    beacon_received_ = false;
    beacon_time_ = 0.0;
    beacon_stamp_ = Time();
    beacon_valid_for_ = sc::kBeaconValidFor;
    entry_x_ = work_start_ = work_end_ = exit_x_ = speed_limit_ = 0.0;
    pass_side_ = 1;
    has_input_ = false;
    seq_ = 0;
    logged_status_ = logged_stale_ = logged_panel_ = 0xFE;
  }

  // Inputs
  std::deque<rs::OdomSample> odom_history_;
  Stream<LaserScan, rs::ObstaclePoint> lidar_;
  Stream<RadarDetections, rs::RadarTarget> radar_;
  bool camera_received_ = false;
  bool camera_valid_ = false;
  double camera_time_ = 0.0;
  Time camera_stamp_;
  rs::PanelFilter panel_;
  rs::Panel raw_panel_ = rs::Panel::UNKNOWN;
  bool beacon_received_ = false;
  double beacon_time_ = 0.0;
  Time beacon_stamp_;
  double beacon_valid_for_ = sc::kBeaconValidFor;
  double entry_x_ = 0.0;
  double work_start_ = 0.0;
  double work_end_ = 0.0;
  double exit_x_ = 0.0;
  double speed_limit_ = 0.0;
  int8_t pass_side_ = 1;
  bool has_input_ = false;

  // Output
  Scene scene_;  // reused: the point and target lists never regrow past their bounds
  uint32_t seq_ = 0;
  std::optional<rclcpp::Time> last_tick_;
  uint8_t logged_status_ = 0xFE;  // none yet
  uint8_t logged_stale_ = 0xFE;
  uint8_t logged_panel_ = 0xFE;

  rclcpp::Publisher<Scene>::SharedPtr scene_pub_;
  rclcpp::Subscription<Odometry>::SharedPtr odom_sub_;
  rclcpp::Subscription<LaserScan>::SharedPtr lidar_sub_;
  rclcpp::Subscription<RadarDetections>::SharedPtr radar_sub_;
  rclcpp::Subscription<Image>::SharedPtr camera_sub_;
  rclcpp::Subscription<RoadworkBeacon>::SharedPtr beacon_sub_;
  rclcpp::TimerBase::SharedPtr timer_;
};

int main(int argc, char ** argv) {
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<SenseNode>());
  rclcpp::shutdown();
  return 0;
}
