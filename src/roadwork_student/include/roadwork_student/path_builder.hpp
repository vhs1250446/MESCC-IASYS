// Path and speed-profile generation for the Plan node.
// Contract: team_docs/PLAN_ACT_CONTRACT.md "The path", team_docs/PLAN_NODE.md "Path and speed".
// Pure functions: no ROS clock, no node.
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "roadwork_solution_msgs/msg/plan_point.hpp"

namespace roadwork_student {

using PlanPoint = roadwork_solution_msgs::msg::PlanPoint;

namespace path_const {
// Project contract (docs/INTERFACES.md, docs/SCENARIOS.md).
constexpr double kStartX = 5.0;            // m, start pose x
constexpr double kGoalX = 80.2;            // m, nominal aiming point
constexpr double kGoalY = -1.75;           // m
constexpr double kOwnLaneY = -1.75;        // m, own lane centre
constexpr double kOpposingLaneY = 1.75;    // m, opposing lane centre
constexpr double kFrontOffset = 0.9;       // m, collision disc radius / front of vehicle
constexpr double kWheelbase = 2.4;         // m
constexpr double kMaxSteer = 0.45;         // rad
constexpr double kMaxSteerRate = 0.6;      // rad/s
constexpr double kDefaultSpeedLimit = 4.0; // m/s, when no beacon is cached
// Solution contract (team_docs/PLAN_ACT_CONTRACT.md).
constexpr std::size_t kMaxPoints = 250;    // PlanPoint[<=250]
constexpr double kMaxSpacing = 0.5;        // m, between consecutive points (arc length)
constexpr double kMaxPlanDecel = 2.0;      // m/s^2
// Design choices (team_docs/PLAN_NODE.md).
constexpr double kGridSpacing = 0.4;       // m in x; arc spacing stays <= 0.5 on the ramps
constexpr double kDenseSpacing = 0.2;      // m in x, in the stopping zones
constexpr double kDenseZone = 4.0;         // m before the stop point and the goal
constexpr double kRampLength = 16.0;       // m, both lane-change ramps
constexpr double kMaxRampLead = 3.0;       // m, the outbound ramp may start this far before entry_x
constexpr double kPostWorkOffset = 2.0;    // m after work_end where the return ramp starts
}  // namespace path_const

// Work-zone geometry, from a validated beacon.
struct Geometry {
  double entry_x;
  double work_start;
  double work_end;
  double exit_x;
  double speed_limit;
};

// Plan's tuning parameters. The defaults are the graded configuration: the
// graded launch passes no parameter file, so plan_node declares its ROS
// parameters with these values, and a unit test checks that
// config/plan.yaml holds the same values.
struct PlanParams {
  double scene_timeout = 0.5;    // s, max scene age
  double v_cruise = 3.8;         // m/s, speed cap below the speed limit
  double a_dec = 1.8;            // m/s^2, braking used by the speed profile
  double stop_margin = 0.3;      // m, front stops this far before a stop line
  double obstacle_margin = 0.5;  // m, added to the 0.9 m disc radius when inflating obstacle points
};

// "No stop" value for a stop index.
constexpr std::size_t kNoStop = std::numeric_limits<std::size_t>::max();

// Result of check_path(). OK = 0; anything else is an invariant violation.
enum class PathCheck : uint8_t {
  OK = 0,
  EMPTY,
  TOO_MANY_POINTS,
  NONFINITE,
  NEGATIVE_SPEED,
  NOT_FORWARD,
  SPACING,
  BAD_GOAL,
  OVERSPEED,
  LANE_OCCUPANCY,
  DECEL,
  HOLD_NOT_ZERO,
};

const char * path_check_to_string(PathCheck c);

// Rear-axle x at which the vehicle must be stopped for a stop line at entry_x.
double stop_point_x(const Geometry & geo, const PlanParams & p);

// True if this geometry can be served by the path builder (the two fixed
// ramps fit between entry, works and exit). Used by beacon validation.
bool geometry_supported(const Geometry & geo);

// Lateral position y(x) of the bypass path.
double lateral_y(const Geometry & geo, double x);

// Builds the path geometry from kStartX to the goal into `out` (cleared first;
// capacity is reused; speeds are 0). Returns the index of the entry stop point.
std::size_t build_path(const Geometry & geo, const PlanParams & p, std::vector<PlanPoint> & out);

// Speed profile: v_max everywhere, 0 from `stop_index` on (kNoStop = no stop)
// and at the goal, then one backward braking pass at a_dec. There is no
// acceleration pass, so PlanPoint.speed is the MAXIMUM speed at the point; the
// vehicle's own 1.5 m/s^2 limit shapes every acceleration.
void set_speeds(std::vector<PlanPoint> & path, double v_max, std::size_t stop_index, double a_dec);

// Index of the first path point with x >= ego_x that lies within `radius` of
// any obstacle point (points need .x and .y, map frame); kNoStop if none.
template <class Points>
std::size_t first_blocked_index(const std::vector<PlanPoint> & path, double ego_x,
                                const Points & points, double radius) {
  for (std::size_t i = 0; i < path.size(); ++i) {
    if (path[i].x < ego_x) {
      continue;
    }
    for (const auto & o : points) {
      const double dx = o.x - path[i].x;
      const double dy = o.y - path[i].y;
      if (dx * dx + dy * dy < radius * radius) {
        return i;
      }
    }
  }
  return kNoStop;
}

// Checks the Plan->Act wire rules (team_docs/PLAN_ACT_CONTRACT.md) and the
// lane rule (docs/INTERFACES.md) before a path is published.
PathCheck check_path(const std::vector<PlanPoint> & path, const Geometry & geo, double v_max,
                     std::size_t stop_index);

}  // namespace roadwork_student
