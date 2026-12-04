// Plan decision logic: scene validation, beacon geometry cache, entry
// permission, commitment and the stop point. Contract: team_docs/PLAN_NODE.md.
// No ROS clock, no node. decide() updates its `mem` and `path` arguments; the
// other functions are pure.
#pragma once

#include <cstdint>
#include <vector>

#include "roadwork_solution_msgs/msg/scene.hpp"
#include "roadwork_student/path_builder.hpp"

namespace roadwork_student {

using Scene = roadwork_solution_msgs::msg::Scene;

namespace decision_const {
constexpr double kBeaconValidFor = 1.2;    // s, project contract (docs/INTERFACES.md)
constexpr double kFutureTolerance = 1e-6;  // s, as the simulator tolerates (docs/INTERFACES.md)
// Design choice (team_docs/PLAN_NODE.md "Yield rule"): a radar target in the
// opposing lane is oncoming when its ego-compensated radial speed is below this.
constexpr double kOncomingSpeed = -0.5;    // m/s
}  // namespace decision_const

// Plan's memory across ticks. Cleared only by a reset (sim time going backwards).
struct PlanMemory {
  bool has_geometry = false;
  Geometry geo{};
  bool committed = false;
  bool fault_latched = false;
};

// Defaults describe a plain stop; decide() sets the fields it needs by name.
struct Decision {
  uint8_t mode = 0;                  // Plan::MODE_* (0 = MODE_STOP)
  uint8_t state = 0;                 // PlanStatus::STATE_*
  uint8_t reason = 0;                // PlanStatus::REASON_*
  uint8_t deny_flags = 0;            // PlanStatus::DENY_*
  bool has_stop = false;             // the path has a stop point (speed 0 from there on)
  double stop_line_x = 0.0;          // m, Plan.stop_line_x when has_stop
  bool entry_violation = false;      // committed on this tick while entry was denied
  PathCheck path_check = PathCheck::OK;  // not OK on the tick that latches the fault
  const char * label = "";           // decision_state, <= 32 characters
};

// Scene rows of the decision table: REASON_NONE if the scene is usable.
uint8_t validate_scene(const Scene * scene, double now, const PlanParams & p);

// Geometry from the scene's beacon fields, if the beacon is fresh (Plan's own
// stamp + 1.2 s check) and the geometry passes validation. False otherwise.
bool fresh_geometry(const Scene & scene, double now, Geometry & out);

// Bitmask of PlanStatus::DENY_* for the entry conditions read from the scene.
// `beacon_fresh` is the result of fresh_geometry() on the same scene.
// DENY_PATH_BLOCKED is added by decide(), which owns the path.
uint8_t entry_denials(const Scene & scene, bool beacon_fresh);

// One tick of the whole decision table (team_docs/PLAN_NODE.md "Decisions").
// Updates `mem` (geometry cache unless committed; commitment and fault
// latches). On MODE_TRACK, `path` holds the checked path to publish.
Decision decide(const Scene * scene, double now, const PlanParams & p, PlanMemory & mem,
                std::vector<PlanPoint> & path);

const char * plan_reason_to_string(uint8_t reason);

}  // namespace roadwork_student
