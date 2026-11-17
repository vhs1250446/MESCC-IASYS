#include "roadwork_student/path_builder.hpp"

#include <algorithm>
#include <cmath>

namespace roadwork_student {

using namespace path_const;

namespace {

constexpr double kEps = 1e-9;

// Lateral offset on one quintic ramp s(tau) = 10 tau^3 - 15 tau^4 + 6 tau^5:
// zero slope and zero curvature at both ends, so the path is C2 at the joins.
double ramp(double x, double x0, double x1, double y0, double y1) {
  if (x <= x0) {
    return y0;
  }
  if (x >= x1) {
    return y1;
  }
  const double t = (x - x0) / (x1 - x0);
  return y0 + (y1 - y0) * t * t * t * (10.0 + t * (-15.0 + 6.0 * t));
}

// The outbound ramp ends where the works start; the return ramp starts
// kPostWorkOffset after they end. Both are kRampLength long.
double out_ramp_start(const Geometry & g) { return g.work_start - kRampLength; }
double back_ramp_start(const Geometry & g) { return g.work_end + kPostWorkOffset; }
double back_ramp_end(const Geometry & g) { return back_ramp_start(g) + kRampLength; }

// Appends points from a (inclusive) to b (exclusive) with equal steps <= h.
void fill(std::vector<PlanPoint> & out, double a, double b, double h) {
  if (b - a <= kEps) {
    return;
  }
  const auto n = static_cast<std::size_t>(std::max(1.0, std::ceil((b - a) / h - kEps)));
  for (std::size_t i = 0; i < n; ++i) {
    PlanPoint p;
    p.x = a + static_cast<double>(i) * (b - a) / static_cast<double>(n);
    out.push_back(p);
  }
}

}  // namespace

const char * path_check_to_string(PathCheck c) {
  switch (c) {
    case PathCheck::OK:                 return "OK";
    case PathCheck::EMPTY:              return "EMPTY";
    case PathCheck::TOO_MANY_POINTS:    return "TOO_MANY_POINTS";
    case PathCheck::NONFINITE:          return "NONFINITE";
    case PathCheck::NEGATIVE_SPEED:     return "NEGATIVE_SPEED";
    case PathCheck::NOT_FORWARD:        return "NOT_FORWARD";
    case PathCheck::SPACING:            return "SPACING";
    case PathCheck::BAD_GOAL:           return "BAD_GOAL";
    case PathCheck::OVERSPEED:          return "OVERSPEED";
    case PathCheck::LANE_OCCUPANCY:     return "LANE_OCCUPANCY";
    case PathCheck::DECEL:              return "DECEL";
    case PathCheck::HOLD_NOT_ZERO:      return "HOLD_NOT_ZERO";
  }
  return "UNKNOWN";
}

double stop_point_x(const Geometry & geo, const PlanParams & p) {
  return geo.entry_x - kFrontOffset - p.stop_margin;
}

bool geometry_supported(const Geometry & g) {
  // Room for the dense stopping zone after the start (stop_margin <= 1 m).
  const bool approach_ok = g.entry_x - kFrontOffset - 1.0 - kDenseZone > kStartX;
  const bool out_ok = out_ramp_start(g) >= g.entry_x - kMaxRampLead;
  // Back in the own lane before the exit, and straight through the goal zone.
  const bool back_ok = back_ramp_end(g) <= g.exit_x &&
                       back_ramp_end(g) <= kGoalX - kDenseZone;
  return approach_ok && out_ok && back_ok;
}

double lateral_y(const Geometry & g, double x) {
  if (x < back_ramp_start(g)) {
    return ramp(x, out_ramp_start(g), g.work_start, kOwnLaneY, kOpposingLaneY);
  }
  return ramp(x, back_ramp_start(g), back_ramp_end(g), kOpposingLaneY, kOwnLaneY);
}

std::size_t build_path(const Geometry & geo, const PlanParams & p, std::vector<PlanPoint> & out) {
  out.clear();
  const double stop_x = stop_point_x(geo, p);

  // x grid: the exact entry stop point and the exact goal are always present.
  fill(out, kStartX, stop_x - kDenseZone, kGridSpacing);
  fill(out, std::max(kStartX, stop_x - kDenseZone), stop_x, kDenseSpacing);
  const std::size_t entry_stop = out.size();
  fill(out, stop_x, kGoalX - kDenseZone, kGridSpacing);
  fill(out, kGoalX - kDenseZone, kGoalX, kDenseSpacing);
  PlanPoint goal;
  goal.x = kGoalX;
  out.push_back(goal);

  for (auto & pt : out) {
    pt.y = lateral_y(geo, pt.x);
    pt.speed = 0.0;
  }
  out.back().y = kGoalY;
  return entry_stop;
}

void set_speeds(std::vector<PlanPoint> & path, double v_max, std::size_t stop_index, double a_dec) {
  const std::size_t n = path.size();
  if (n == 0) {
    return;
  }
  for (std::size_t i = 0; i < n; ++i) {
    path[i].speed = i >= stop_index ? 0.0 : v_max;
  }
  path[n - 1].speed = 0.0;
  for (std::size_t i = n - 1; i-- > 0;) {
    const double ds = std::hypot(path[i + 1].x - path[i].x, path[i + 1].y - path[i].y);
    const double v_next = path[i + 1].speed;
    path[i].speed = std::min(path[i].speed, std::sqrt(v_next * v_next + 2.0 * a_dec * ds));
  }
}

PathCheck check_path(const std::vector<PlanPoint> & path, const Geometry & geo, double v_max,
                     std::size_t stop_index) {
  constexpr double tol = 1e-6;
  if (path.empty()) {
    return PathCheck::EMPTY;
  }
  if (path.size() > kMaxPoints) {
    return PathCheck::TOO_MANY_POINTS;
  }
  for (const auto & pt : path) {
    if (!std::isfinite(pt.x) || !std::isfinite(pt.y) || !std::isfinite(pt.speed)) {
      return PathCheck::NONFINITE;
    }
    if (pt.speed < 0.0) {
      return PathCheck::NEGATIVE_SPEED;
    }
  }
  // First point at or behind the start pose; strictly forward afterwards.
  if (path.front().x > kStartX + tol) {
    return PathCheck::NOT_FORWARD;
  }
  const double v_allowed = std::min(v_max, geo.speed_limit);
  for (std::size_t i = 0; i < path.size(); ++i) {
    const PlanPoint & pt = path[i];
    if (pt.speed > v_allowed + tol) {
      return PathCheck::OVERSPEED;
    }
    if (i >= stop_index && pt.speed != 0.0) {
      return PathCheck::HOLD_NOT_ZERO;
    }
    // Opposing-lane occupancy only inside the entry..exit region (docs/INTERFACES.md).
    if (pt.y + kFrontOffset > 0.0 &&
        (pt.x + kFrontOffset < geo.entry_x || pt.x - kFrontOffset > geo.exit_x)) {
      return PathCheck::LANE_OCCUPANCY;
    }
    if (i + 1 == path.size()) {
      break;
    }
    const PlanPoint & next = path[i + 1];
    if (next.x <= pt.x) {
      return PathCheck::NOT_FORWARD;
    }
    const double ds = std::hypot(next.x - pt.x, next.y - pt.y);
    if (ds > kMaxSpacing + tol) {
      return PathCheck::SPACING;
    }
    if ((pt.speed * pt.speed - next.speed * next.speed) / (2.0 * ds) > kMaxPlanDecel + tol) {
      return PathCheck::DECEL;
    }
  }
  const auto & last = path.back();
  if (std::fabs(last.x - kGoalX) > tol || std::fabs(last.y - kGoalY) > tol || last.speed != 0.0) {
    return PathCheck::BAD_GOAL;
  }
  return PathCheck::OK;
}

}  // namespace roadwork_student
