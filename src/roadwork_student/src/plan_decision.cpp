#include "roadwork_student/plan_decision.hpp"

#include <algorithm>
#include <cmath>

#include "roadwork_solution_msgs/msg/plan.hpp"
#include "roadwork_solution_msgs/msg/plan_status.hpp"
#include "roadwork_student/time_utils.hpp"

namespace roadwork_student {

using Plan = roadwork_solution_msgs::msg::Plan;
using PlanStatus = roadwork_solution_msgs::msg::PlanStatus;

namespace {

Decision make(uint8_t mode, uint8_t state, uint8_t reason, const char * label) {
  Decision d;
  d.mode = mode;
  d.state = state;
  d.reason = reason;
  d.label = label;
  return d;
}

}  // namespace

uint8_t validate_scene(const Scene * scene, double now, const PlanParams & p) {
  if (scene == nullptr) {
    return PlanStatus::REASON_NO_SCENE;
  }
  const double stamp = to_seconds(scene->header.stamp);
  if (is_future(stamp, now, decision_const::kFutureTolerance)) {
    return PlanStatus::REASON_SCENE_FUTURE;
  }
  if (now - stamp > p.scene_timeout) {
    return PlanStatus::REASON_SCENE_STALE;
  }
  if (scene->sense_status == Scene::SENSE_FAULT) {
    return PlanStatus::REASON_SENSE_FAULT;
  }
  // Sense promises finite fields. A NaN point or target would fail every
  // comparison below and read as "clear", so it is rejected here.
  bool finite = std::isfinite(scene->ego_x);
  for (const auto & o : scene->obstacle_points) {
    finite = finite && std::isfinite(o.x) && std::isfinite(o.y);
  }
  for (const auto & t : scene->radar_targets) {
    finite = finite && std::isfinite(t.x) && std::isfinite(t.y) && std::isfinite(t.radial_speed);
  }
  if (!finite) {
    return PlanStatus::REASON_SENSE_FAULT;
  }
  // No current obstacle evidence: an empty point list must not read as a clear road.
  if (scene->stale_flags & Scene::STALE_LIDAR) {
    return PlanStatus::REASON_LIDAR_STALE;
  }
  return PlanStatus::REASON_NONE;
}

bool fresh_geometry(const Scene & s, double now, Geometry & out) {
  if (!s.beacon_valid) {
    return false;
  }
  const double beacon_stamp = to_seconds(s.beacon_stamp);
  if (is_future(beacon_stamp, now, decision_const::kFutureTolerance) ||
      now > beacon_stamp + decision_const::kBeaconValidFor) {
    return false;
  }
  const Geometry g{s.entry_x, s.work_start, s.work_end, s.exit_x, s.speed_limit};
  const bool finite = std::isfinite(g.entry_x) && std::isfinite(g.work_start) &&
                      std::isfinite(g.work_end) && std::isfinite(g.exit_x) &&
                      std::isfinite(g.speed_limit);
  if (!finite) {
    return false;
  }
  const bool ordered = g.entry_x < g.work_start && g.work_start < g.work_end &&
                       g.work_end < g.exit_x;
  const bool limit_ok = g.speed_limit > 0.0 && g.speed_limit <= path_const::kDefaultSpeedLimit;
  if (!ordered || !limit_ok || s.pass_side != 1 || !geometry_supported(g)) {
    return false;
  }
  out = g;
  return true;
}

uint8_t entry_denials(const Scene & s, bool beacon_fresh) {
  uint8_t flags = 0;
  if (s.panel_state != Scene::PANEL_GO) {
    flags |= PlanStatus::DENY_PANEL;
  }
  if (!beacon_fresh) {
    flags |= PlanStatus::DENY_BEACON;
  }
  if (s.stale_flags & Scene::STALE_CAMERA) {
    flags |= PlanStatus::DENY_CAMERA_STALE;
  }
  if (s.stale_flags & Scene::STALE_RADAR) {
    flags |= PlanStatus::DENY_RADAR_STALE;
  }
  // Yield rule: any target in the opposing lane (y > 0) that is approaching.
  for (const auto & t : s.radar_targets) {
    if (t.y > 0.0 && t.radial_speed < decision_const::kOncomingSpeed) {
      flags |= PlanStatus::DENY_ONCOMING;
    }
  }
  return flags;
}

Decision decide(const Scene * scene, double now, const PlanParams & p, PlanMemory & mem,
                std::vector<PlanPoint> & path) {
  // Row 1: latched fault.
  if (mem.fault_latched) {
    return make(Plan::MODE_FAULT, PlanStatus::STATE_FAULT, PlanStatus::REASON_FAULT, "FAULT");
  }
  // Scene rows: scene problems -> MODE_STOP (recoverable).
  const uint8_t scene_reason = validate_scene(scene, now, p);
  if (scene_reason == PlanStatus::REASON_NO_SCENE) {
    return make(Plan::MODE_STOP, PlanStatus::STATE_INIT, scene_reason, "NO_SCENE");
  }
  if (scene_reason != PlanStatus::REASON_NONE) {
    return make(Plan::MODE_STOP, PlanStatus::STATE_SAFE_STOP, scene_reason,
                plan_reason_to_string(scene_reason));
  }

  // Geometry cache: refreshed from every valid beacon, frozen once committed.
  // The beacon is checked once per tick, and only before commitment: the
  // cache and the entry conditions are its only users.
  Geometry g{};
  const bool beacon_fresh = !mem.committed && fresh_geometry(*scene, now, g);
  if (beacon_fresh) {
    mem.geo = g;
    mem.has_geometry = true;
  }
  if (!mem.has_geometry) {
    return make(Plan::MODE_STOP, PlanStatus::STATE_INIT, PlanStatus::REASON_NO_GEOMETRY,
                "NO_GEOMETRY");
  }

  // Path geometry, and the first point of it that an obstacle blocks.
  const std::size_t entry_stop = build_path(mem.geo, p, path);
  const std::size_t blocked = first_blocked_index(
      path, scene->ego_x, scene->obstacle_points, path_const::kFrontOffset + p.obstacle_margin);

  // Commitment: decided by position alone, so a restarted Plan (or a crossing
  // on a denied tick) never places the entry stop behind the vehicle front.
  uint8_t deny = mem.committed ? 0 : entry_denials(*scene, beacon_fresh);
  if (blocked != kNoStop) {
    deny |= PlanStatus::DENY_PATH_BLOCKED;
  }
  bool entry_violation = false;
  if (!mem.committed && scene->ego_x + path_const::kFrontOffset > mem.geo.entry_x) {
    mem.committed = true;
    entry_violation = deny != 0;
  }

  // Stop point: the nearer of two candidates. The entry stop applies while
  // entry is denied; the obstacle stop is the last free point before an
  // obstacle (which may be behind the vehicle). A tie is an entry stop, so
  // its stop line is exactly entry_x.
  const std::size_t entry_candidate = (!mem.committed && deny != 0) ? entry_stop : kNoStop;
  const std::size_t obstacle_candidate =
      blocked == kNoStop ? kNoStop : (blocked > 0 ? blocked - 1 : 0);
  const std::size_t stop = std::min(entry_candidate, obstacle_candidate);
  const bool obstacle_stop = obstacle_candidate < entry_candidate;
  const double v_max = std::min(mem.geo.speed_limit, p.v_cruise);
  set_speeds(path, v_max, stop, p.a_dec);
  const PathCheck check = check_path(path, mem.geo, v_max, stop);
  if (check != PathCheck::OK) {
    mem.fault_latched = true;
    Decision d = make(Plan::MODE_FAULT, PlanStatus::STATE_FAULT, PlanStatus::REASON_FAULT, "FAULT");
    d.path_check = check;
    return d;
  }

  Decision d = make(Plan::MODE_TRACK, PlanStatus::STATE_TRACKING, PlanStatus::REASON_NONE,
                    mem.committed ? "COMMITTED" : "ENTRY_GO");
  d.deny_flags = deny;  // on the commitment tick: what was denied while crossing
  d.entry_violation = entry_violation;
  if (stop != kNoStop) {
    d.state = PlanStatus::STATE_HOLD;
    d.reason = obstacle_stop ? PlanStatus::REASON_PATH_BLOCKED : PlanStatus::REASON_ENTRY_DENIED;
    d.label = obstacle_stop ? "HOLD_FOR_OBSTACLE" : "HOLD_AT_ENTRY";
    d.has_stop = true;
    d.stop_line_x = path[stop].x + path_const::kFrontOffset + p.stop_margin;
  }
  return d;
}

const char * plan_reason_to_string(uint8_t reason) {
  switch (reason) {
    case PlanStatus::REASON_NONE:         return "NONE";
    case PlanStatus::REASON_NO_SCENE:     return "NO_SCENE";
    case PlanStatus::REASON_SCENE_FUTURE: return "SCENE_FUTURE";
    case PlanStatus::REASON_SCENE_STALE:  return "SCENE_STALE";
    case PlanStatus::REASON_SENSE_FAULT:  return "SENSE_FAULT";
    case PlanStatus::REASON_NO_GEOMETRY:  return "NO_GEOMETRY";
    case PlanStatus::REASON_ENTRY_DENIED: return "ENTRY_DENIED";
    case PlanStatus::REASON_LIDAR_STALE:  return "LIDAR_STALE";
    case PlanStatus::REASON_PATH_BLOCKED: return "PATH_BLOCKED";
    case PlanStatus::REASON_FAULT:        return "FAULT";
    default:                              return "UNKNOWN";
  }
}

}  // namespace roadwork_student
