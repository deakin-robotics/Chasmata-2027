#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cctype>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <control_msgs/action/follow_joint_trajectory.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rclcpp/executors/single_threaded_executor.hpp>
#include <rclcpp_action/rclcpp_action.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <sensor_msgs/msg/joy.hpp>
#include <std_msgs/msg/bool.hpp>
#include <std_msgs/msg/empty.hpp>
#include <std_msgs/msg/string.hpp>
#include <std_srvs/srv/trigger.hpp>
#include <shared_telemetry_interfaces/msg/arm_override_state.hpp>
#include <shared_telemetry_interfaces/msg/fma_mode_state.hpp>
#include <shared_telemetry_interfaces/msg/fma_state.hpp>

#include "rover/drive_backend.hpp"
#include "rover/arm_backend.hpp"
#include "rover/rover_node.hpp"
#include "../telemetry/telemetry_backend.hpp"
#include "../telemetry/live_demand.hpp"
#include "../telemetry/recovery_snapshot.hpp"
#include "../telemetry/fault_monitor.hpp"

namespace rover
{
class RoverNode : public rclcpp::Node
{
public:
  explicit RoverNode(std::unique_ptr<DriveBackend> drive_backend, const rclcpp::NodeOptions & options = rclcpp::NodeOptions());
  ~RoverNode() override;

private:
  struct Pending { std::string value; std::chrono::steady_clock::time_point due; };

  void request_mode(const std::string & subsystem, const std::string & raw_mode);
  void request_override(const std::string & raw);
  void request_gimbal(const std::string & raw);
  std::chrono::steady_clock::time_point due_time() const;
  void on_drive_joy(const sensor_msgs::msg::Joy & message);
  void on_arm_joy(const sensor_msgs::msg::Joy & message);
  void tick();
  void publish_fma();
  shared_telemetry_interfaces::msg::FmaModeState mode_state(const std::string & subsystem, const std::string & confirmed) const;
  void publish_heartbeat();

  std::unique_ptr<DriveBackend> drive_backend_;
  std::unique_ptr<ArmBackend> arm_backend_;
  std::unique_ptr<telemetry::RecoverySnapshot> recovery_snapshot_;
  std::unique_ptr<telemetry::LiveDemand> drive_live_demand_;
  std::unique_ptr<telemetry::LiveDemand> arm_live_demand_;
  std::unique_ptr<telemetry::FaultMonitor> fault_monitor_;
  double ack_delay_{0.15};
  std::string drive_mode_, arm_mode_, law_{"NORMAL"}, override_state_{"INACTIVE"}, gimbal_priority_;
  bool rover_protection_{true}; uint64_t sequence_{0}; std::chrono::steady_clock::time_point last_fma_{std::chrono::steady_clock::now()};
  std::map<std::string, Pending> pending_modes_; std::map<std::string, std::string> rejected_modes_;
  std::map<std::string, std::chrono::steady_clock::time_point> rejection_clear_;
  std::optional<Pending> pending_override_, pending_gimbal_;
  const std::set<std::string> drive_modes_{"MANUAL", "VELOCITY", "MANAGED"};
  const std::set<std::string> arm_modes_{"MANUAL", "POSITION", "MANAGED", "STOWED"};
  rclcpp::Publisher<shared_telemetry_interfaces::msg::FmaState>::SharedPtr fma_publisher_;
  rclcpp::Publisher<std_msgs::msg::Empty>::SharedPtr heartbeat_publisher_;
  rclcpp::Client<std_srvs::srv::Trigger>::SharedPtr arm_rearm_client_;
  rclcpp::CallbackGroup::SharedPtr arm_rearm_client_group_;
  rclcpp::CallbackGroup::SharedPtr arm_rearm_service_group_;
  rclcpp::Service<std_srvs::srv::Trigger>::SharedPtr arm_rearm_service_;
  std::unique_ptr<rclcpp::executors::SingleThreadedExecutor> arm_rearm_executor_;
  std::thread arm_rearm_thread_;
  std::vector<rclcpp::SubscriptionBase::SharedPtr> subscriptions_;
  rclcpp::TimerBase::SharedPtr tick_timer_, heartbeat_timer_;
};
}  // namespace rover
