#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <chrono>
#include <map>
#include <mutex>
#include <vector>
#include <rover_arm_interfaces/msg/arm_telemetry.hpp>
#include <geometry_msgs/msg/twist_stamped.hpp>
#include <nav_msgs/msg/odometry.hpp>
#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <std_msgs/msg/bool.hpp>
#include <shared_telemetry_interfaces/msg/recovery_snapshot.hpp>
#include <rover_drivetrain_interfaces/msg/drivetrain_telemetry.hpp>

namespace rover::telemetry
{
// The snapshot is read-only; it never republishes commands to control topics.
class RecoverySnapshot
{
  using Clock = std::chrono::steady_clock;
  template<typename T> struct Sample { T value{}; Clock::time_point received{}; };
  template<typename T> static bool fresh(const Sample<T> & value, std::chrono::milliseconds age)
  {
    return value.received != Clock::time_point{} && Clock::now() - value.received < age;
  }
public:
  explicit RecoverySnapshot(rclcpp::Node & node) : node_(node)
  {
    auto qos = rclcpp::QoS(rclcpp::KeepLast(1)).reliable().transient_local();
    publisher_ = node.create_publisher<shared_telemetry_interfaces::msg::RecoverySnapshot>("/telemetry/recovery_snapshot", qos);
    subscribe<shared_telemetry_interfaces::msg::FmaState>("/fma/state", qos, fma_);
    subscribe<shared_telemetry_interfaces::msg::EcamAlerts>("/ecam/alerts", qos, ecam_);
    subscribe<rover_arm_interfaces::msg::ArmTelemetry>("/arm/telemetry/rover", 10, arm_);
    subscribe<sensor_msgs::msg::JointState>("/arm/telemetry/joint_states", 10, arm_joint_states_);
    subscribe<shared_telemetry_interfaces::msg::ArmMoveItStatus>("/arm/ik/status", 10, arm_planner_);
    subscribe<std_msgs::msg::Bool>("/estop", 10, estop_);
    subscribe<rover_drivetrain_interfaces::msg::DrivetrainTelemetry>("/drivetrain/telemetry/rover", 10, drive_);
    timer_ = node.create_wall_timer(std::chrono::seconds(1), [this] { publish(); });
  }
private:
  template<typename T, typename Q> void subscribe(const std::string & topic, const Q & qos, Sample<T> & target)
  {
    subscriptions_.push_back(node_.create_subscription<T>(topic, qos, [this, &target](const T & value) {
      std::lock_guard<std::mutex> lock(mutex_); target = {value, Clock::now()};
    }));
  }
  void publish()
  {
    using namespace std::chrono_literals;
    shared_telemetry_interfaces::msg::RecoverySnapshot output;
    output.timestamp = node_.now();
    std::lock_guard<std::mutex> lock(mutex_);
    output.fma_valid = fresh(fma_, 2500ms); if (output.fma_valid) output.fma = fma_.value;
    output.ecam_valid = fresh(ecam_, 3500ms); if (output.ecam_valid) output.ecam = ecam_.value;
    const bool arm_fresh = fresh(arm_, 2500ms);
    const auto & joint_states = arm_joint_states_.value;
    output.arm_joint_valid = fresh(arm_joint_states_, 2500ms) && !joint_states.name.empty() &&
      joint_states.name.size() == joint_states.position.size() &&
      (joint_states.velocity.empty() || joint_states.velocity.size() == joint_states.name.size()) &&
      std::all_of(joint_states.position.begin(), joint_states.position.end(), [](double value) { return std::isfinite(value); });
    if (output.arm_joint_valid) output.arm_joints = joint_states;
    output.arm_status_valid = arm_fresh && arm_.value.control_status_valid; if (output.arm_status_valid) output.arm_status = arm_.value.control_status;
    output.arm_planner_valid = fresh(arm_planner_, 20000ms); if (output.arm_planner_valid) output.arm_planner = arm_planner_.value;
    output.global_estop_valid = fresh(estop_, 600ms); if (output.global_estop_valid) output.global_estop_asserted = estop_.value.data;
    const auto arm_received_age = arm_fresh ?
      std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - arm_.received).count() : 1500;
    const auto arm_command_fresh = [arm_fresh, arm_received_age](std::uint32_t source_age) {
      return arm_fresh && static_cast<std::uint64_t>(source_age) + static_cast<std::uint64_t>(arm_received_age) < 1500;
    };
    output.arm_trajectory_valid = arm_.value.joint_commands_valid && arm_command_fresh(arm_.value.joint_commands_age_ms);
    if (output.arm_trajectory_valid) output.arm_trajectory = arm_.value.joint_commands;
    const auto age_ms = [](const auto & sample) -> std::uint32_t {
      if (sample.received == Clock::time_point{}) return UINT32_MAX;
      return static_cast<std::uint32_t>(std::min<std::int64_t>(UINT32_MAX, std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - sample.received).count()));
    };
    const auto drive_fresh = fresh(drive_, 1500ms);
    const auto drive_age = age_ms(drive_);
    const auto adjusted_age = [drive_age](std::uint32_t source_age) {
      return static_cast<std::uint32_t>(std::min<std::uint64_t>(
        UINT32_MAX, static_cast<std::uint64_t>(source_age) + drive_age));
    };
    if (drive_fresh) {
      const auto & drive = drive_.value;
      output.drive_joint_age_ms = adjusted_age(drive.wheel_states_age_ms);
      output.drive_command_age_ms = adjusted_age(drive.commands_age_ms);
      output.drive_odometry_age_ms = adjusted_age(drive.odometry_age_ms);
      output.drive_linear_command_age_ms = adjusted_age(drive.linear_command_age_ms);
      output.drive_joint_valid = drive.wheel_states_valid && output.drive_joint_age_ms < 1500; if (output.drive_joint_valid) output.drive_joints = drive.wheel_states;
      output.drive_command_valid = drive.commands_valid && output.drive_command_age_ms < 1500; if (output.drive_command_valid) output.drive_commands = drive.commands;
      output.drive_odometry_valid = drive.odometry_valid && output.drive_odometry_age_ms < 1500; if (output.drive_odometry_valid) output.drive_odometry = drive.odometry;
      output.drive_linear_command_valid = drive.linear_command_valid && output.drive_linear_command_age_ms < 1500; if (output.drive_linear_command_valid) output.drive_linear_command = drive.linear_command;
      for (std::size_t i = 0; i < std::min<std::size_t>(4, drive.wheels.size()); ++i) {
        const auto & wheel = drive.wheels[i];
        output.drive_temperature_age_ms[i] = adjusted_age(wheel.raw_temperature_age_ms);
        output.drive_temperature_valid[i] = wheel.raw_temperature_valid && output.drive_temperature_age_ms[i] < 10000;
        if (output.drive_temperature_valid[i]) output.drive_temperature_raw[i] = wheel.raw_temperature;
        output.drive_current_age_ms[i] = adjusted_age(wheel.raw_current_age_ms);
        output.drive_current_valid[i] = wheel.raw_current_valid && output.drive_current_age_ms[i] < 10000;
        if (output.drive_current_valid[i]) output.drive_current_raw[i] = wheel.raw_current;
      }
    } else {
      output.drive_joint_age_ms = adjusted_age(drive_.value.wheel_states_age_ms);
      output.drive_command_age_ms = adjusted_age(drive_.value.commands_age_ms);
      output.drive_odometry_age_ms = adjusted_age(drive_.value.odometry_age_ms);
      output.drive_linear_command_age_ms = adjusted_age(drive_.value.linear_command_age_ms);
      output.drive_temperature_age_ms.fill(UINT32_MAX);
      output.drive_current_age_ms.fill(UINT32_MAX);
    }
    if (arm_fresh && arm_.value.motor_telemetry_valid) for (const auto & sample : arm_.value.motor_status) {
      shared_telemetry_interfaces::msg::RecoveryMotorStatus motor;
      motor.id = sample.id; motor.temperature = sample.temp; motor.current = sample.current;
      motor.speed = sample.speed; motor.angle = sample.angle;
      output.arm_motors.push_back(motor);
    }
    if (arm_fresh && arm_.value.motor_telemetry_valid) for (const auto & sample : arm_.value.motor_detail) {
      shared_telemetry_interfaces::msg::RecoveryMotorDetail detail;
      detail.id = sample.id; detail.bus_voltage = sample.busv; detail.bus_current = sample.busc; detail.mode = sample.mode;
      output.arm_motor_details.push_back(detail);
    }
    if (arm_.value.direct_commands_valid && arm_command_fresh(arm_.value.direct_commands_age_ms)) for (const auto & sample : arm_.value.direct_commands) {
      shared_telemetry_interfaces::msg::RecoveryArmCommand command;
      command.id = sample.id; command.mode = sample.mode; command.value = sample.value;
      output.arm_commands.push_back(command);
    }
    output.unavailable_fields = {"power", "link", "camera", "system_diagnostics", "takeoff_config",
      "watchdog", "ecam_source_liveness", "arm_can_health", "arm_joint_limits"};
    publisher_->publish(output);
  }
  rclcpp::Node & node_;
  std::mutex mutex_;
  Sample<shared_telemetry_interfaces::msg::FmaState> fma_;
  Sample<shared_telemetry_interfaces::msg::EcamAlerts> ecam_;
  Sample<rover_arm_interfaces::msg::ArmTelemetry> arm_;
  Sample<sensor_msgs::msg::JointState> arm_joint_states_;
  Sample<rover_drivetrain_interfaces::msg::DrivetrainTelemetry> drive_;
  Sample<shared_telemetry_interfaces::msg::ArmMoveItStatus> arm_planner_;
  Sample<std_msgs::msg::Bool> estop_;
  rclcpp::Publisher<shared_telemetry_interfaces::msg::RecoverySnapshot>::SharedPtr publisher_;
  std::vector<rclcpp::SubscriptionBase::SharedPtr> subscriptions_;
  rclcpp::TimerBase::SharedPtr timer_;
};
}
