#pragma once
#include <algorithm>
#include <array>
#include <vector>
#include <shared_ecam_alerts/reporter.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rover_drivetrain_interfaces/msg/drivetrain_telemetry.hpp>

namespace rover::subsystems::drive {
class FaultMonitor {
public:
  FaultMonitor(rclcpp::Node & node, bool enabled, bool drive_is_real)
  : alerts_(node, "drive-faults"), drive_enabled_(enabled) {
    subscriptions_.push_back(node.create_subscription<rover_drivetrain_interfaces::msg::DrivetrainTelemetry>("/drivetrain/telemetry/rover",
      10, [this, drive_is_real](const rover_drivetrain_interfaces::msg::DrivetrainTelemetry & message) {
        if (!drive_enabled_) return;
        static constexpr std::array<const char *, 4> motor{"DRIVE_FL_MOTOR_FAULT", "DRIVE_RL_MOTOR_FAULT", "DRIVE_FR_MOTOR_FAULT", "DRIVE_RR_MOTOR_FAULT"};
        static constexpr std::array<const char *, 4> current{"DRIVE_FL_OVERCURRENT", "DRIVE_RL_OVERCURRENT", "DRIVE_FR_OVERCURRENT", "DRIVE_RR_OVERCURRENT"};
        static constexpr std::array<const char *, 4> temperature{"DRIVE_FL_OVERTEMPERATURE", "DRIVE_RL_OVERTEMPERATURE", "DRIVE_FR_OVERTEMPERATURE", "DRIVE_RR_OVERTEMPERATURE"};
        for (std::size_t wheel = 0; wheel < std::min(message.wheels.size(), drive_faults_.size()); ++wheel) {
          if (!message.wheels[wheel].raw_fault_valid) continue;
          const auto fault = message.wheels[wheel].raw_fault;
          drive_faults_[wheel] = fault;
          set(motor[wheel], fault != 0);
          set(current[wheel], fault == 1);
          set(temperature[wheel], fault == 2);
        }
        if (drive_is_real && message.communication_fault_valid) set("DRIVE_RS485_FAULT", message.communication_fault);
        if (message.safety_fault_valid) drive_safety_fault_ = message.safety_fault;
        update_drive_fault();
      }));
  }
private:
  void set(const char * code, bool active) { if (active) alerts_.raise(code); else alerts_.clear(code); }
  void update_drive_fault() {
    set("DRIVE_DRIVETRAIN_FAULT", drive_safety_fault_ ||
      std::any_of(drive_faults_.begin(), drive_faults_.end(), [](int value) { return value > 0; }));
  }
  shared_ecam_alerts::Reporter alerts_;
  bool drive_enabled_;
  bool drive_safety_fault_{false};
  std::array<int, 4> drive_faults_{{-1, -1, -1, -1}};
  std::vector<rclcpp::SubscriptionBase::SharedPtr> subscriptions_;
};
}
