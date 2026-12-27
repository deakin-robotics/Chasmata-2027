#pragma once

#include <algorithm>
#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

#include <shared_ecam_alerts/source.hpp>

namespace shared_ecam_alerts
{
// Each reporter publishes its own set to its local alert owner.
inline constexpr char kReporterTopic[] = "/ecam/rover/reporters";
inline constexpr char kBaseStationReporterTopic[] = "/ecam/basestation/reporters";
inline constexpr char kRoverReporterStale[] = "ROVER_ECAM_REPORTER_STALE";
inline constexpr char kBaseStationReporterStale[] = "BASE_STATION_ECAM_REPORTER_STALE";

inline const char * reporter_topic(const std::string & role)
{
  if (role == "rover") return kReporterTopic;
  if (role == "basestation") return kBaseStationReporterTopic;
  throw std::invalid_argument("ECAM reporter role must be rover or basestation");
}

class Reporter
{
public:
  Reporter(rclcpp::Node & node, std::string reporter, const std::string & role = "rover")
  : node_(node), reporter_(std::move(reporter))
  {
    if (reporter_.empty()) throw std::invalid_argument("ECAM reporter must have a name");
    publisher_ = node.create_publisher<shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot>(
      reporter_topic(role), snapshot_qos());
    timer_ = node.create_wall_timer(std::chrono::milliseconds(50), [this] { publish(); });
    publish();
  }

  void raise(const std::string & code)
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!code.empty() && codes_.insert(code).second) dirty_ = true;
  }
  void clear(const std::string & code)
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (codes_.erase(code)) dirty_ = true;
  }

private:
  void publish()
  {
    shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot message;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto now = std::chrono::steady_clock::now();
      if (!dirty_ && now - last_published_ < std::chrono::seconds(1)) return;
      message.active_codes.assign(codes_.begin(), codes_.end());
      dirty_ = false;
      last_published_ = now;
    }
    message.source = reporter_;
    message.timestamp = node_.get_clock()->now();
    publisher_->publish(message);
  }
  rclcpp::Node & node_;
  std::string reporter_;
  std::set<std::string> codes_;
  std::mutex mutex_;
  bool dirty_{true};
  std::chrono::steady_clock::time_point last_published_{};
  rclcpp::Publisher<shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot>::SharedPtr publisher_;
  rclcpp::TimerBase::SharedPtr timer_;
};

class AlertOwner
{
public:
  using UpdateCallback = std::function<void(const shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot &)>;

  AlertOwner(rclcpp::Node & node, const std::string & role, UpdateCallback on_update = {})
  : source_(node, role), stale_code_(role == "rover" ? kRoverReporterStale : kBaseStationReporterStale),
    on_update_(std::move(on_update))
  {
    subscription_ = node.create_subscription<shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot>(
      reporter_topic(role), rclcpp::QoS(100).reliable().transient_local(),
      [this](const shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot & message) {
        if (message.source.empty()) return;
        auto & reporter = reporters_[message.source];
        reporter.codes = std::set<std::string>(message.active_codes.begin(), message.active_codes.end());
        reporter.last_seen = Clock::now();
        update_source();
        if (on_update_) on_update_(message);
      });
    timer_ = node.create_wall_timer(std::chrono::milliseconds(500), [this] {
      const auto previous = source_.active_codes();
      update_source();
      if (on_update_ && previous != source_.active_codes()) {
        on_update_(shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot{});
      }
    });
  }

  const EcamAlertSource & source() const { return source_; }
  // Register expected reporters so a process that never starts is also detected.
  void expect_reporter(const std::string & name)
  {
    if (name.empty()) throw std::invalid_argument("ECAM reporter must have a name");
    reporters_.try_emplace(name);
  }

private:
  using Clock = std::chrono::steady_clock;
  struct ReporterState {
    std::set<std::string> codes;
    Clock::time_point last_seen{Clock::now()};
  };
  void update_source()
  {
    std::set<std::string> combined;
    const auto now = Clock::now();
    bool stale = false;
    for (const auto & entry : reporters_) {
      combined.insert(entry.second.codes.begin(), entry.second.codes.end());
      if (now - entry.second.last_seen > std::chrono::seconds(3)) stale = true;
    }
    if (stale) combined.insert(stale_code_);
    source_.set_active_codes({combined.begin(), combined.end()});
  }
  EcamAlertSource source_;
  std::string stale_code_;
  UpdateCallback on_update_;
  std::map<std::string, ReporterState> reporters_;
  rclcpp::Subscription<shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot>::SharedPtr subscription_;
  rclcpp::TimerBase::SharedPtr timer_;
};

class RoverAlertOwner : public AlertOwner
{
public:
  explicit RoverAlertOwner(rclcpp::Node & node) : AlertOwner(node, "rover") {}
};
}  // namespace shared_ecam_alerts
