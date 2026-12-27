#pragma once
#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <vector>
#include <rover_arm_interfaces/msg/motor_stat2.hpp>
#include <can_msgs/msg/frame.hpp>
#include <diagnostic_msgs/msg/diagnostic_array.hpp>
#include <shared_ecam_alerts/reporter.hpp>
#include <rclcpp/rclcpp.hpp>
#include <shared_telemetry_interfaces/msg/arm_control_status.hpp>

namespace rover::subsystems::arm {
class FaultMonitor {
public:
  FaultMonitor(rclcpp::Node & node, bool enabled, bool arm_is_real)
  : alerts_(node, "arm-faults"), arm_enabled_(enabled) {
    subscriptions_.push_back(node.create_subscription<rover_arm_interfaces::msg::MotorStat2>("/telemetry/arm/motor_detail", 100,
      [this](const rover_arm_interfaces::msg::MotorStat2 & message) {
        if (!arm_enabled_) return;
        if (message.id <= 0) return;
        arm_faults_[message.id] = message.fault_bits;
        set("ARM_JOINT_FAULT", std::any_of(arm_faults_.begin(), arm_faults_.end(),
          [](const auto & entry) { return entry.second != 0; }));
        set("ARM_OVERTEMPERATURE", std::any_of(arm_faults_.begin(), arm_faults_.end(),
          [](const auto & entry) { return (entry.second & 0x04U) != 0; }));
      }));
    subscriptions_.push_back(node.create_subscription<shared_telemetry_interfaces::msg::ArmControlStatus>("/telemetry/arm/status", 10,
      [this](const shared_telemetry_interfaces::msg::ArmControlStatus & status) {
        if (!arm_enabled_) return;
        const bool can_fault = status.can_fault_latched;
        const bool sensor_fault = status.encoder_fault_latched;
        const bool control_fault = status.hardware_active && status.control_fault_latched;
        if (control_fault) alerts_.raise("ARM_CONTROL_FAULT");
        if (can_fault) can_fault_active_ = true;
        if (can_fault_active_ && status.motion_inhibited) can_inhibit_seen_ = true;
        if (sensor_fault) alerts_.raise("ARM_POSITION_SENSOR_INVALID");
        if (status.hardware_active && status.feedback_fresh && !status.motion_inhibited) {
          if (!control_fault) alerts_.clear("ARM_CONTROL_FAULT");
          if (!can_fault && can_inhibit_seen_) {
            can_fault_active_ = false;
            can_inhibit_seen_ = false;
          }
          if (!sensor_fault) alerts_.clear("ARM_POSITION_SENSOR_INVALID");
        }
        set("ARM_CAN_FAULT", can_fault_active_ || can_diagnostic_fault_);
      }));
    if (arm_is_real) {
      subscriptions_.push_back(node.create_subscription<can_msgs::msg::Frame>("/socketcan_bridge/rx", 100,
        [this](const can_msgs::msg::Frame & frame) {
          if (frame.is_error) { can_fault_active_ = true; can_inhibit_seen_ = false; alerts_.raise("ARM_CAN_FAULT"); }
        }));
      subscriptions_.push_back(node.create_subscription<diagnostic_msgs::msg::DiagnosticArray>("/diagnostics", 10,
        [this](const diagnostic_msgs::msg::DiagnosticArray & message) {
          for (const auto & status : message.status) {
            if (status.hardware_id != "SocketCan" || status.name.find("socketcan_bridge") == std::string::npos) continue;
            can_diagnostic_fault_ = status.level >= diagnostic_msgs::msg::DiagnosticStatus::ERROR;
            set("ARM_CAN_FAULT", can_fault_active_ || can_diagnostic_fault_);
          }
        }));
    }
  }
private:
  void set(const char * code, bool active) { if (active) alerts_.raise(code); else alerts_.clear(code); }
  shared_ecam_alerts::Reporter alerts_;
  bool arm_enabled_;
  bool can_fault_active_{false}, can_inhibit_seen_{false};
  bool can_diagnostic_fault_{false};
  std::map<std::int64_t, std::uint8_t> arm_faults_;
  std::vector<rclcpp::SubscriptionBase::SharedPtr> subscriptions_;
};
}
