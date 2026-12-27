#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <chrono>
#include <map>
#include <mutex>
#include <vector>
#include <rover_arm_interfaces/msg/motor_stat1.hpp>
#include <rover_arm_interfaces/msg/motor_stat2.hpp>
#include <rover_arm_real_driver/msg/direct_drive.hpp>
#include <geometry_msgs/msg/twist_stamped.hpp>
#include <nav_msgs/msg/odometry.hpp>
#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <std_msgs/msg/int32_multi_array.hpp>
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
    subscribe<sensor_msgs::msg::JointState>("/telemetry/arm/joint_states", 10, arm_joints_);
    subscribe<shared_telemetry_interfaces::msg::ArmControlStatus>("/telemetry/arm/status", 10, arm_status_);
    subscribe<shared_telemetry_interfaces::msg::ArmMoveItStatus>("/arm/ik/status", 10, arm_planner_);
    subscribe<std_msgs::msg::Bool>("/estop", 10, estop_);
    subscribe<sensor_msgs::msg::JointState>("/telemetry/arm/trajectory_commands", 10, arm_trajectory_);
    subscribe<rover_drivetrain_interfaces::msg::DrivetrainTelemetry>("/drivetrain/telemetry/rover", 10, drive_);
    subscriptions_.push_back(node.create_subscription<rover_arm_interfaces::msg::MotorStat1>("/telemetry/arm/motor_status", 100,
      [this](const rover_arm_interfaces::msg::MotorStat1 & value) {
        std::lock_guard<std::mutex> lock(mutex_); motors_[value.id] = {value, Clock::now()};
      }));
    subscriptions_.push_back(node.create_subscription<rover_arm_interfaces::msg::MotorStat2>("/telemetry/arm/motor_detail", 100,
      [this](const rover_arm_interfaces::msg::MotorStat2 & value) {
        std::lock_guard<std::mutex> lock(mutex_); motor_details_[value.id] = {value, Clock::now()};
      }));
    subscriptions_.push_back(node.create_subscription<rover_arm_real_driver::msg::DirectDrive>("/telemetry/arm/commands", 100,
      [this](const rover_arm_real_driver::msg::DirectDrive & value) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (value.mode == rover_arm_real_driver::msg::DirectDrive::CONTROLLER) commands_.erase(value.id);
        else commands_[value.id] = {value, Clock::now()};
      }));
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
    output.arm_joint_valid = fresh(arm_joints_, 1000ms); if (output.arm_joint_valid) output.arm_joints = arm_joints_.value;
    output.arm_status_valid = fresh(arm_status_, 2000ms); if (output.arm_status_valid) output.arm_status = arm_status_.value;
    output.arm_planner_valid = fresh(arm_planner_, 20000ms); if (output.arm_planner_valid) output.arm_planner = arm_planner_.value;
    output.global_estop_valid = fresh(estop_, 600ms); if (output.global_estop_valid) output.global_estop_asserted = estop_.value.data;
    output.arm_trajectory_valid = fresh(arm_trajectory_, 1500ms); if (output.arm_trajectory_valid) output.arm_trajectory = arm_trajectory_.value;
    const auto age_ms = [](const auto & sample) -> std::uint32_t {
      if (sample.received == Clock::time_point{}) return UINT32_MAX;
      return static_cast<std::uint32_t>(std::min<std::int64_t>(UINT32_MAX, std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - sample.received).count()));
    };
    const auto drive_fresh = fresh(drive_, 1500ms);
    if (drive_fresh) {
      const auto & drive = drive_.value;
      output.drive_joint_age_ms = drive.wheel_states_age_ms;
      output.drive_command_age_ms = drive.commands_age_ms;
      output.drive_odometry_age_ms = drive.odometry_age_ms;
      output.drive_linear_command_age_ms = drive.linear_command_age_ms;
      output.drive_joint_valid = drive.wheel_states_valid; if (output.drive_joint_valid) output.drive_joints = drive.wheel_states;
      output.drive_command_valid = drive.commands_valid; if (output.drive_command_valid) output.drive_commands = drive.commands;
      output.drive_odometry_valid = drive.odometry_valid; if (output.drive_odometry_valid) output.drive_odometry = drive.odometry;
      output.drive_linear_command_valid = drive.linear_command_valid; if (output.drive_linear_command_valid) output.drive_linear_command = drive.linear_command;
      for (std::size_t i = 0; i < std::min<std::size_t>(4, drive.wheels.size()); ++i) {
        const auto & wheel = drive.wheels[i];
        output.drive_temperature_age_ms[i] = wheel.raw_temperature_age_ms;
        output.drive_temperature_valid[i] = wheel.raw_temperature_valid;
        if (wheel.raw_temperature_valid) output.drive_temperature_raw[i] = wheel.raw_temperature;
        output.drive_current_age_ms[i] = wheel.raw_current_age_ms;
        output.drive_current_valid[i] = wheel.raw_current_valid;
        if (wheel.raw_current_valid) output.drive_current_raw[i] = wheel.raw_current;
      }
    } else {
      output.drive_joint_age_ms = age_ms(drive_);
      output.drive_command_age_ms = age_ms(drive_);
      output.drive_odometry_age_ms = age_ms(drive_);
      output.drive_linear_command_age_ms = age_ms(drive_);
      output.drive_temperature_age_ms.fill(UINT32_MAX);
      output.drive_current_age_ms.fill(UINT32_MAX);
    }
    for (const auto & [id, sample] : motors_) if (fresh(sample, 2500ms)) {
      shared_telemetry_interfaces::msg::RecoveryMotorStatus motor;
      motor.id = id; motor.temperature = sample.value.temp; motor.current = sample.value.current;
      motor.speed = sample.value.speed; motor.angle = sample.value.angle;
      output.arm_motors.push_back(motor);
    }
    for (const auto & [id, sample] : motor_details_) if (fresh(sample, 2500ms)) {
      shared_telemetry_interfaces::msg::RecoveryMotorDetail detail;
      detail.id = id; detail.bus_voltage = sample.value.busv; detail.bus_current = sample.value.busc; detail.mode = sample.value.mode;
      output.arm_motor_details.push_back(detail);
    }
    for (const auto & [id, sample] : commands_) if (fresh(sample, 1500ms)) {
      shared_telemetry_interfaces::msg::RecoveryArmCommand command;
      command.id = id; command.mode = sample.value.mode; command.value = sample.value.value;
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
  Sample<sensor_msgs::msg::JointState> arm_joints_, arm_trajectory_;
  Sample<rover_drivetrain_interfaces::msg::DrivetrainTelemetry> drive_;
  Sample<shared_telemetry_interfaces::msg::ArmControlStatus> arm_status_;
  Sample<shared_telemetry_interfaces::msg::ArmMoveItStatus> arm_planner_;
  Sample<std_msgs::msg::Bool> estop_;
  std::map<std::int64_t, Sample<rover_arm_interfaces::msg::MotorStat1>> motors_;
  std::map<std::int64_t, Sample<rover_arm_interfaces::msg::MotorStat2>> motor_details_;
  std::map<std::uint32_t, Sample<rover_arm_real_driver::msg::DirectDrive>> commands_;
  rclcpp::Publisher<shared_telemetry_interfaces::msg::RecoverySnapshot>::SharedPtr publisher_;
  std::vector<rclcpp::SubscriptionBase::SharedPtr> subscriptions_;
  rclcpp::TimerBase::SharedPtr timer_;
};
}
