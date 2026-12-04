// Implements the checks listed in team_docs/PLAN_ACT_CONTRACT.md

// Each function returns one ActStatus::REASON_* code. REASON_NONE means the
// input is usable. When several problems exist, the FIRST failing check in the
// documented order is reported, so a reason code always means the same thing.
#pragma once

#include <cstdint>

#include "builtin_interfaces/msg/time.hpp"
#include "nav_msgs/msg/odometry.hpp"
#include "roadwork_solution_msgs/msg/plan.hpp"
#include "roadwork_student/time_utils.hpp"

namespace roadwork_student {

struct ValidatorParams {
  double plan_timeout;      // s, max plan age
  double scene_timeout;     // s, max age of the scene behind the plan
  double odom_timeout;      // s, max odometry age
  double future_tolerance;  // s, a stamp further ahead than this is "future"
};

// Order (first failure wins):
//   NO_PLAN -> FAULT (MODE_FAULT, honoured even if late) -> PLAN_FUTURE ->
//   PLAN_EXPIRED -> PLAN_MODE_STOP -> SCENE_STALE -> PLAN_MALFORMED
uint8_t validate_plan(
  const roadwork_solution_msgs::msg::Plan * plan, double now, const ValidatorParams & p);

// Order: ODOM_STALE (missing) -> ODOM_MALFORMED -> ODOM_STALE (age).
uint8_t validate_odometry(
  const nav_msgs::msg::Odometry * odom, double now, const ValidatorParams & p);

// Plan first, then odometry.
uint8_t validate_inputs(
  const roadwork_solution_msgs::msg::Plan * plan,
  const nav_msgs::msg::Odometry * odom,
  double now, const ValidatorParams & p);

// SAFE_STOP recovery rule: the plan stamp is strictly newer than the stamp of
// the plan held when Act stopped (robust to a Plan restart resetting seq).
bool is_newer_plan(
  const roadwork_solution_msgs::msg::Plan & plan, double stopped_plan_stamp);

const char * reason_to_string(uint8_t reason_code);

}  // namespace roadwork_student
