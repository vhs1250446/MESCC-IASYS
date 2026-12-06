#include "roadwork_student/sense_logic.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace roadwork_student {

using sense_const::kStampTolerance;

double to_sec(const builtin_interfaces::msg::Time & t) {
  return static_cast<double>(t.sec) + 1e-9 * static_cast<double>(t.nanosec);
}

bool fresh(double now, double stamp, double ttl) {
  // The tolerance also absorbs rounding: an age of exactly one TTL still counts.
  return std::isfinite(now) && std::isfinite(stamp) && stamp >= 0.0 &&
         now >= stamp - kStampTolerance && now - stamp <= ttl + kStampTolerance;
}

std::optional<OdomSample> odom_sample(const nav_msgs::msg::Odometry & msg) {
  const auto & st = msg.header.stamp;
  if (st.sec < 0 || st.nanosec >= 1000000000U || msg.header.frame_id != "map" ||
      msg.child_frame_id != "base_link") {
    return std::nullopt;
  }
  const auto & p = msg.pose.pose.position;
  const auto & q = msg.pose.pose.orientation;
  const double v = msg.twist.twist.linear.x;
  const double n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
  if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(v) || !std::isfinite(n) ||
      n < 1e-9) {
    return std::nullopt;
  }
  const double qx = q.x / n, qy = q.y / n, qz = q.z / n, qw = q.w / n;
  OdomSample s;
  s.stamp = st;
  s.t = to_sec(st);
  s.x = p.x;
  s.y = p.y;
  s.yaw = std::atan2(2.0 * (qw * qz + qx * qy), 1.0 - 2.0 * (qy * qy + qz * qz));
  s.v = v;
  return s;
}

const OdomSample * odom_at(const std::deque<OdomSample> & history, double t) {
  for (const auto & s : history) {
    if (std::abs(s.t - t) <= kStampTolerance) {
      return &s;
    }
  }
  return nullptr;
}

bool project_scan(const sensor_msgs::msg::LaserScan & scan, const OdomSample & pose,
                  std::vector<ObstaclePoint> & out) {
  out.clear();
  const bool format_ok =
      scan.header.frame_id == "base_link" && scan.ranges.size() == sense_const::kLidarRays &&
      std::isfinite(scan.angle_min) && std::isfinite(scan.angle_increment) &&
      scan.angle_increment > 0.0F && std::isfinite(scan.range_min) &&
      std::isfinite(scan.range_max) && scan.range_min >= 0.0F && scan.range_max > scan.range_min;
  if (!format_ok) {
    return false;
  }
  std::size_t returns = 0;
  for (std::size_t i = 0; i < scan.ranges.size(); ++i) {
    const float r = scan.ranges[i];
    if (std::isnan(r)) {  // an erroneous ray could hide an obstacle (REP-117)
      out.clear();
      return false;
    }
    if (std::isinf(r) || r < scan.range_min || r > scan.range_max) {
      continue;  // no return
    }
    ++returns;
    const double a = pose.yaw + static_cast<double>(scan.angle_min) +
                     static_cast<double>(i) * static_cast<double>(scan.angle_increment);
    ObstaclePoint p;
    p.x = pose.x + static_cast<double>(r) * std::cos(a);
    p.y = pose.y + static_cast<double>(r) * std::sin(a);
    if (std::abs(p.y) >= sense_const::kRoadEdgeY) {
      continue;  // road edge
    }
    out.push_back(p);
  }
  if (returns == 0) {
    out.clear();
    return false;
  }
  return true;
}

bool project_radar(const roadwork_interfaces::msg::RadarDetections & msg,
                   const OdomSample & pose, std::vector<RadarTarget> & out) {
  out.clear();
  if (msg.header.frame_id != "base_link") {
    return false;
  }
  std::vector<std::pair<double, RadarTarget>> all;
  all.reserve(msg.detections.size());
  for (const auto & d : msg.detections) {
    if (!std::isfinite(d.range) || !std::isfinite(d.azimuth) ||
        !std::isfinite(d.radial_velocity) || d.range < 0.0) {
      return false;
    }
    const double a = pose.yaw + d.azimuth;
    RadarTarget t;
    t.x = pose.x + d.range * std::cos(a);
    t.y = pose.y + d.range * std::sin(a);
    // Ego motion: the ego's own speed contributes -v*cos(azimuth) to the range rate.
    t.radial_speed = d.radial_velocity + pose.v * std::cos(d.azimuth);
    all.emplace_back(d.range, t);
  }
  std::stable_sort(all.begin(), all.end(),
                   [](const auto & a, const auto & b) { return a.first < b.first; });
  const std::size_t n = std::min(all.size(), sense_const::kMaxRadarTargets);
  for (std::size_t i = 0; i < n; ++i) {
    out.push_back(all[i].second);
  }
  return true;
}

bool panel_format_ok(const sensor_msgs::msg::Image & image) {
  return image.header.frame_id == "panel_crop" && image.width == sense_const::kPanelWidth &&
         image.height == sense_const::kPanelHeight && image.encoding == "rgb8" &&
         image.step >= image.width * 3U &&
         image.data.size() >= static_cast<std::size_t>(image.step) * image.height;
}

Panel classify_panel(const sensor_msgs::msg::Image & image) {
  using namespace sense_const;
  std::size_t red = 0;
  std::size_t green = 0;
  for (std::size_t y = 0; y < image.height; ++y) {
    for (std::size_t x = 0; x < image.width; ++x) {
      const std::size_t o = y * image.step + x * 3U;
      const int r = image.data[o];
      const int g = image.data[o + 1U];
      const int b = image.data[o + 2U];
      if (r >= g + kColourMargin && r >= b + kColourMargin) {
        ++red;
      } else if (g >= r + kColourMargin && g >= b + kColourMargin) {
        ++green;
      }
    }
  }
  if (red >= kMinDiskPixels && red >= kDominance * green) {
    return Panel::STOP;
  }
  if (green >= kMinDiskPixels && green >= kDominance * red) {
    return Panel::GO;
  }
  return Panel::UNKNOWN;
}

Panel PanelFilter::update(Panel observed, double t) {
  if (last_t_ && t - *last_t_ > sense_const::kSensorTtl + kStampTolerance) {
    candidate_ = Panel::UNKNOWN;  // a lost frame breaks "consecutive"
    count_ = 0;
  }
  last_t_ = t;
  if (observed == Panel::UNKNOWN) {
    candidate_ = Panel::UNKNOWN;
    count_ = 0;
  } else if (observed == candidate_) {
    ++count_;
  } else {
    candidate_ = observed;
    count_ = 1;
  }
  state_ = count_ >= sense_const::kPanelConfirmFrames ? candidate_ : Panel::UNKNOWN;
  return state_;
}

void PanelFilter::reset() { *this = PanelFilter{}; }

const char * panel_to_string(Panel p) {
  switch (p) {
    case Panel::STOP: return "STOP";
    case Panel::GO:   return "GO";
    default:          return "UNKNOWN";
  }
}

}  // namespace roadwork_student
