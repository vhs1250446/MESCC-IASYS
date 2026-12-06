// Sense logic: odometry association, LiDAR and radar projection into map,
// radar ego-motion removal, panel classification and its temporal filter.
// Contracts: team_docs/SENSE_NODE.md (decisions), team_docs/SENSE_PLAN_CONTRACT.md
// (wire format). Pure functions and plain structs: no ROS clock, no node.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

#include "builtin_interfaces/msg/time.hpp"
#include "nav_msgs/msg/odometry.hpp"
#include "roadwork_interfaces/msg/radar_detections.hpp"
#include "roadwork_solution_msgs/msg/obstacle_point.hpp"
#include "roadwork_solution_msgs/msg/radar_target.hpp"
#include "sensor_msgs/msg/image.hpp"
#include "sensor_msgs/msg/laser_scan.hpp"

namespace roadwork_student {

using ObstaclePoint = roadwork_solution_msgs::msg::ObstaclePoint;
using RadarTarget = roadwork_solution_msgs::msg::RadarTarget;

namespace sense_const {
// Project contract (docs/INTERFACES.md).
constexpr double kStampTolerance = 1e-6;   // s, as the simulator tolerates
constexpr std::size_t kLidarRays = 360;
constexpr uint32_t kPanelWidth = 96;
constexpr uint32_t kPanelHeight = 64;
// Solution contract (team_docs/SENSE_PLAN_CONTRACT.md).
constexpr double kSensorTtl = 0.15;        // s, 1.5 LiDAR / radar / camera periods
constexpr double kBeaconValidFor = 1.2;    // s, the beacon's fixed validity
constexpr double kRoadEdgeY = 3.0;         // m, |y| >= this is a road-edge return
constexpr std::size_t kMaxObstaclePoints = 360;  // ObstaclePoint[<=360]
constexpr std::size_t kMaxRadarTargets = 32;     // RadarTarget[<=32]
constexpr std::size_t kPanelConfirmFrames = 3;   // consecutive frames before a state is reported
constexpr std::size_t kOdomHistory = 8;    // samples kept (0.4 s at 20 Hz) for association
// Design choices (team_docs/SENSE_NODE.md "Panel classifier").
constexpr int kColourMargin = 50;          // a pixel is red/green if that channel leads both others by this
constexpr std::size_t kMinDiskPixels = 100;  // of the ~1018 disk pixels
constexpr std::size_t kDominance = 4;      // winning colour needs 4x the other colour's pixels
}  // namespace sense_const

// Panel classes; same values as Scene::PANEL_*.
enum class Panel : uint8_t { UNKNOWN = 0, STOP = 1, GO = 2 };

// One validated odometry message: rear-axle pose in map and forward speed.
struct OdomSample {
  builtin_interfaces::msg::Time stamp;
  double t = 0.0;    // s, stamp in seconds
  double x = 0.0;    // m, map
  double y = 0.0;    // m, map
  double yaw = 0.0;  // rad, map
  double v = 0.0;    // m/s, base_link x (twist.linear.x)
};

double to_sec(const builtin_interfaces::msg::Time & t);

// True if `stamp` is no more than 1e-6 s in the future and at most `ttl` old.
bool fresh(double now, double stamp, double ttl);

// The sample, if the message is well formed: valid stamp, frames map/base_link,
// finite position, speed and non-zero quaternion.
std::optional<OdomSample> odom_sample(const nav_msgs::msg::Odometry & msg);

// Association rule: the odometry sample whose stamp equals `t` (within 1e-6 s),
// or nullptr. No interpolation or extrapolation: a measurement whose odometry
// has not arrived is not used (team_docs/SENSE_NODE.md "Association").
const OdomSample * odom_at(const std::deque<OdomSample> & history, double t);

// LiDAR -> obstacle points in map. Returns false if the scan is unusable: wrong
// frame or ray layout, a NaN range, or no valid return at all (the road edges
// are always in range, so an empty scan is a sensor fault, not a clear road).
// Rays with no return (+inf) or outside [range_min, range_max] are dropped, as
// are road-edge returns (|y| >= 3.0 m). On false, `out` is empty.
bool project_scan(const sensor_msgs::msg::LaserScan & scan, const OdomSample & pose,
                  std::vector<ObstaclePoint> & out);

// Radar -> targets in map with ego motion removed:
//   radial_speed = radial_velocity + v * cos(azimuth)
// Nearest first, at most 32. Returns false if the message is unusable (wrong
// frame or any non-finite detection); a dropped detection could hide traffic.
// On false, `out` is empty.
bool project_radar(const roadwork_interfaces::msg::RadarDetections & msg,
                   const OdomSample & pose, std::vector<RadarTarget> & out);

// True if the image has the panel format: 96x64 rgb8, frame panel_crop.
bool panel_format_ok(const sensor_msgs::msg::Image & image);

// Single-frame classification of a well-formed panel image.
Panel classify_panel(const sensor_msgs::msg::Image & image);

// Temporal confirmation: a class is reported only after kPanelConfirmFrames
// consecutive frames agree. An UNKNOWN frame, or a gap of more than one
// sensor TTL between frames, restarts the count.
class PanelFilter {
public:
  // Feeds one frame (its class and stamp in s); returns the confirmed class.
  Panel update(Panel observed, double t);
  void reset();
  Panel state() const { return state_; }
  std::size_t count() const { return count_; }

private:
  Panel candidate_ = Panel::UNKNOWN;
  Panel state_ = Panel::UNKNOWN;
  std::size_t count_ = 0;
  std::optional<double> last_t_;
};

const char * panel_to_string(Panel p);

}  // namespace roadwork_student
