#pragma once
#include <chrono>
#include <map>
#include <mutex>
#include <string>
#include <rclcpp/rclcpp.hpp>
#include <std_msgs/msg/bool.hpp>
#include <shared_telemetry_interfaces/msg/telemetry_demand.hpp>

namespace rover::telemetry {
class LiveDemand {
  using Clock = std::chrono::steady_clock;
public:
  LiveDemand(rclcpp::Node & node, const std::string & request_topic, const std::string & enabled_topic) {
    state_ = node.create_publisher<std_msgs::msg::Bool>(enabled_topic, 10);
    demand_ = node.create_subscription<shared_telemetry_interfaces::msg::TelemetryDemand>(request_topic, 100,
      [this](const shared_telemetry_interfaces::msg::TelemetryDemand & msg) {
        if (msg.client_id.empty() || msg.client_id.size() > 128) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if (msg.active) { if (clients_.size() < 128 || clients_.count(msg.client_id)) clients_[msg.client_id] = Clock::now(); }
        else clients_.erase(msg.client_id);
        publishState();
      });
    timer_ = node.create_wall_timer(std::chrono::milliseconds(250), [this] {
      std::lock_guard<std::mutex> lock(mutex_); publishState();
    });
  }
private:
  bool active() {
    const auto now = Clock::now();
    for (auto it = clients_.begin(); it != clients_.end();) {
      if (now - it->second >= std::chrono::seconds(3)) it = clients_.erase(it); else ++it;
    }
    return !clients_.empty();
  }
  void publishState() { std_msgs::msg::Bool msg; msg.data = active(); state_->publish(msg); }
  std::mutex mutex_; std::map<std::string, Clock::time_point> clients_;
  rclcpp::Publisher<std_msgs::msg::Bool>::SharedPtr state_;
  rclcpp::Subscription<shared_telemetry_interfaces::msg::TelemetryDemand>::SharedPtr demand_;
  rclcpp::TimerBase::SharedPtr timer_;
};
}
