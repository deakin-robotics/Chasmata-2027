#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>

#include <geometry_msgs/msg/twist_stamped.hpp>
#include <nav_msgs/msg/odometry.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rover_drivetrain_interfaces/msg/drivetrain_telemetry.hpp>
#include <rover_drivetrain_interfaces/msg/wheel_telemetry.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <std_msgs/msg/bool.hpp>
#include <std_msgs/msg/float64_multi_array.hpp>
#include <std_msgs/msg/int32_multi_array.hpp>

namespace chasmata_drivetrain_mock_driver {
class MockDrivetrain final
{
  using Telemetry = rover_drivetrain_interfaces::msg::DrivetrainTelemetry;
  using Wheel = rover_drivetrain_interfaces::msg::WheelTelemetry;
  using Clock = std::chrono::steady_clock;

public:
  explicit MockDrivetrain(rclcpp::Node & node) : node_(node)
  {
    rover_ = node.create_publisher<Telemetry>("/drivetrain/telemetry/rover", 10);
    gui_ = node.create_publisher<Telemetry>("/drivetrain/telemetry/gui", 10);
    fault_injection_ = node.create_subscription<std_msgs::msg::Int32MultiArray>("/drivetrain/mock/fault", 10,
      [this](const std_msgs::msg::Int32MultiArray & message) {
        if (message.data.size() != 2 || message.data[0] < 0 || message.data[0] >= 4 ||
            message.data[1] < 0 || message.data[1] > 65535) return;
        const auto wheel = static_cast<std::size_t>(message.data[0]);
        simulated_faults_[wheel] = static_cast<std::uint16_t>(message.data[1]);
        publish_rover();
      });
    subscriber_ = node.create_subscription<std_msgs::msg::Float64MultiArray>("/drivetrain/driver/wheel_commands", 10,
      [this](const std_msgs::msg::Float64MultiArray & message) {
        if (message.data.size() != 4 ||
            !std::all_of(message.data.begin(), message.data.end(), [](double v) { return std::isfinite(v); })) return;
        std::copy(message.data.begin(), message.data.end(), targets_.begin());
        last_input_ = Clock::now();
      });
    live_subscriber_ = node.create_subscription<std_msgs::msg::Bool>("/drivetrain/driver/high_rate_enabled", 10,
      [this](const std_msgs::msg::Bool & message) { live_ = message.data; });
    timer_ = node.create_wall_timer(std::chrono::milliseconds(100), [this] { tick(); });
  }

private:
  static constexpr std::array<const char *, 4> NAMES{
    "front_left_wheel_joint", "rear_left_wheel_joint", "front_right_wheel_joint", "rear_right_wheel_joint"};
  static constexpr std::uint32_t UNKNOWN_AGE = std::numeric_limits<std::uint32_t>::max();

  void tick()
  {
    const auto now = Clock::now();
    const bool command_active = last_input_ != Clock::time_point{} && now - last_input_ <= std::chrono::milliseconds(300);
    if (!command_active) targets_.fill(0.0);
    const double dt = last_sample_ == Clock::time_point{} ? 0.1 :
      std::clamp(std::chrono::duration<double>(now - last_sample_).count(), 0.001, 0.25);
    last_sample_ = now;
    for (std::size_t wheel = 0; wheel < targets_.size(); ++wheel) {
      constexpr double inertia = 0.35, drag = 0.25, response_time = 0.45;
      const double acceleration = (targets_[wheel] - wheel_speed_[wheel]) / response_time;
      wheel_speed_[wheel] += acceleration * dt;
      if (targets_[wheel] == 0.0 && std::abs(wheel_speed_[wheel]) < 0.01) wheel_speed_[wheel] = 0.0;
      const double torque = inertia * acceleration + drag * wheel_speed_[wheel];
      mock_current_[wheel] = command_active ? std::abs(torque) * 80.0 : 0.0;
    }

    const double linear_speed = (wheel_speed_[0] + wheel_speed_[2]) * 0.05;
    position_ += linear_speed * dt;
    last_state_update_ = now;
    if (last_rover_ == Clock::time_point{} || now - last_rover_ >= std::chrono::seconds(1)) publish_rover();
    if (live_ && (last_gui_ == Clock::time_point{} || now - last_gui_ >= std::chrono::milliseconds(100))) publish_gui();
  }

  Telemetry snapshot()
  {
    Telemetry out;
    out.stamp = node_.now();
    out.wheel_states_valid = true;
    out.wheel_states_age_ms = 0;
    out.commands_valid = true;
    out.commands_age_ms = 0;
    out.odometry_valid = true;
    out.odometry_age_ms = 0;
    out.linear_command_valid = true;
    out.linear_command_age_ms = 0;
    out.wheel_states.header.stamp = out.stamp;
    out.commands.header.stamp = out.stamp;
    out.odometry.header.stamp = out.stamp;
    out.linear_command.header.stamp = out.stamp;
    out.odometry.pose.pose.position.x = position_;
    out.odometry.pose.pose.orientation.w = 1.0;
    out.odometry.twist.twist.linear.x = (wheel_speed_[0] + wheel_speed_[2]) * 0.05;
    out.linear_command.twist.linear.x = (targets_[0] + targets_[1] + targets_[2] + targets_[3]) * 0.025;
    out.safety_fault_valid = true;
    out.safety_fault_age_ms = 0;
    out.safety_fault = std::any_of(simulated_faults_.begin(), simulated_faults_.end(), [](auto f) { return f != 0; });
    for (std::size_t i = 0; i < 4; ++i) {
      out.wheel_states.name.emplace_back(NAMES[i]);
      out.wheel_states.velocity.push_back(wheel_speed_[i]);
      out.commands.name.emplace_back(NAMES[i]);
      out.commands.velocity.push_back(targets_[i]);
      Wheel wheel;
      wheel.joint_name = NAMES[i];
      wheel.bus = "mock";
      wheel.address = static_cast<std::uint8_t>(i + 1);
      wheel.commanded_valid = true;
      wheel.commanded_age_ms = 0;
      wheel.commanded_speed_rad_s = targets_[i];
      wheel.measured_speed_valid = true;
      wheel.measured_speed_age_ms = 0;
      wheel.measured_speed_rad_s = wheel_speed_[i];
      wheel.raw_fault_valid = true;
      wheel.raw_fault_age_ms = 0;
      wheel.raw_fault = simulated_faults_[i];
      wheel.raw_temperature_valid = true;
      wheel.raw_temperature_age_ms = 0;
      wheel.raw_temperature = 30 + static_cast<std::uint16_t>(i);
      wheel.raw_current_valid = true;
      wheel.raw_current_age_ms = 0;
      wheel.raw_current = static_cast<std::uint16_t>(std::lround(mock_current_[i]));
      wheel.measured_position_age_ms = UNKNOWN_AGE;
      wheel.commanded_raw_age_ms = UNKNOWN_AGE;
      wheel.measured_raw_speed_age_ms = UNKNOWN_AGE;
      wheel.raw_voltage_age_ms = UNKNOWN_AGE;
      out.wheels.push_back(std::move(wheel));
    }
    return out;
  }

  void publish_rover()
  {
    rover_->publish(snapshot());
    last_rover_ = Clock::now();
  }
  void publish_gui()
  {
    gui_->publish(snapshot());
    last_gui_ = Clock::now();
  }

  rclcpp::Node & node_;
  std::array<double, 4> targets_{}, mock_current_{}, wheel_speed_{};
  std::array<std::uint16_t, 4> simulated_faults_{};
  double position_{0.0};
  Clock::time_point last_input_{}, last_sample_{}, last_state_update_{}, last_rover_{}, last_gui_{};
  rclcpp::Publisher<Telemetry>::SharedPtr rover_, gui_;
  rclcpp::Subscription<std_msgs::msg::Float64MultiArray>::SharedPtr subscriber_;
  rclcpp::Subscription<std_msgs::msg::Int32MultiArray>::SharedPtr fault_injection_;
  rclcpp::Subscription<std_msgs::msg::Bool>::SharedPtr live_subscriber_;
  rclcpp::TimerBase::SharedPtr timer_;
  bool live_{false};
};
}
