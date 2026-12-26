#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include <geometry_msgs/msg/twist_stamped.hpp>
#include <nav_msgs/msg/odometry.hpp>
#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <std_msgs/msg/bool.hpp>
#include <std_msgs/msg/float64_multi_array.hpp>
#include <std_msgs/msg/int32_multi_array.hpp>
#include <rover_drivetrain_interfaces/msg/drivetrain_telemetry.hpp>
#include <rover_drivetrain_interfaces/msg/wheel_telemetry.hpp>
#include <telemetry_interfaces/msg/drive_telemetry_demand.hpp>

namespace rover::telemetry::drive {
class AggregateStreams {
  using Clock = std::chrono::steady_clock;
  template<class T> struct Sample { T value{}; Clock::time_point received{}; };
public:
  explicit AggregateStreams(rclcpp::Node & node, bool real_hardware = false,
    double wheel_radius = 0.0, double wheel_separation = 0.0,
    std::function<std::string()> mode = [] { return std::string{}; })
  : node_(node), real_hardware_(real_hardware), wheel_radius_(wheel_radius),
    wheel_separation_(wheel_separation), mode_(std::move(mode)) {
    rover_pub_ = node.create_publisher<rover_drivetrain_interfaces::msg::DrivetrainTelemetry>("/drivetrain/telemetry/rover", 10);
    gui_pub_ = node.create_publisher<rover_drivetrain_interfaces::msg::DrivetrainTelemetry>("/drivetrain/telemetry/gui", 10);
    live_ = node.create_subscription<std_msgs::msg::Bool>("/drivetrain/driver/telemetry_live", 10,
      [this](const std_msgs::msg::Bool & value) { std::lock_guard<std::mutex> lock(mutex_); gui_live_ = value.data; });

    const std::vector<std::string> wheel_names{"front_left_wheel_joint", "rear_left_wheel_joint", "front_right_wheel_joint", "rear_right_wheel_joint"};
    if (real_hardware_) {
      subscribe<sensor_msgs::msg::JointState>("/drivetrain/telemetry/validated_joint_states", joints_);
      subscribe<nav_msgs::msg::Odometry>("/drivetrain/driver/diff_drive_controller/odom", odometry_);
      subscriptions_.push_back(node.create_subscription<std_msgs::msg::Float64MultiArray>("/drivetrain/driver/wheel_velocity_controller/commands", 10,
        [this, wheel_names](const std_msgs::msg::Float64MultiArray & value) {
          if (mode_() != "MANUAL" || value.data.size() != 4 ||
              !std::all_of(value.data.begin(), value.data.end(), [](double v) { return std::isfinite(v); })) return;
          sensor_msgs::msg::JointState command; command.header.stamp = node_.now(); command.name = wheel_names; command.velocity = value.data;
          geometry_msgs::msg::TwistStamped linear; linear.header.stamp = command.header.stamp;
          linear.twist.linear.x = (value.data[0] + value.data[1] + value.data[2] + value.data[3]) * wheel_radius_ / 4.0;
          std::lock_guard<std::mutex> lock(mutex_); commands_ = {command, Clock::now()}; linear_command_ = {linear, Clock::now()};
        }));
      subscriptions_.push_back(node.create_subscription<geometry_msgs::msg::TwistStamped>("/drivetrain/driver/diff_drive_controller/cmd_vel", 10,
        [this, wheel_names](const geometry_msgs::msg::TwistStamped & value) {
          if (mode_() != "VELOCITY" || wheel_radius_ <= 0 || wheel_separation_ <= 0 ||
              !std::isfinite(value.twist.linear.x) || !std::isfinite(value.twist.angular.z)) return;
          const double left = (value.twist.linear.x - value.twist.angular.z * wheel_separation_ / 2) / wheel_radius_;
          const double right = (value.twist.linear.x + value.twist.angular.z * wheel_separation_ / 2) / wheel_radius_;
          sensor_msgs::msg::JointState command; command.header.stamp = value.header.stamp; command.name = wheel_names;
          command.velocity = {left, left, right, right};
          geometry_msgs::msg::TwistStamped linear; linear.header.stamp = value.header.stamp; linear.twist.linear.x = value.twist.linear.x;
          std::lock_guard<std::mutex> lock(mutex_); commands_ = {command, Clock::now()}; linear_command_ = {linear, Clock::now()};
        }));
    } else {
      subscribe<sensor_msgs::msg::JointState>("/drivetrain/telemetry/joint_states", joints_);
      subscribe<sensor_msgs::msg::JointState>("/drivetrain/telemetry/commands", commands_);
      subscribe<nav_msgs::msg::Odometry>("/drivetrain/telemetry/odometry", odometry_);
      subscribe<geometry_msgs::msg::TwistStamped>("/drivetrain/telemetry/linear_command", linear_command_);
    }
    subscriptions_.push_back(node.create_subscription<std_msgs::msg::Int32MultiArray>("/drivetrain/telemetry/temperature_raw", 10,
      [this](const std_msgs::msg::Int32MultiArray & value) { update_wheel(value, temperatures_); }));
    subscriptions_.push_back(node.create_subscription<std_msgs::msg::Int32MultiArray>("/drivetrain/telemetry/current_raw", 10,
      [this](const std_msgs::msg::Int32MultiArray & value) { update_wheel(value, currents_); }));
    subscriptions_.push_back(node.create_subscription<std_msgs::msg::Int32MultiArray>("/drivetrain/telemetry/fault_raw", rclcpp::QoS(4).reliable().transient_local(),
      [this](const std_msgs::msg::Int32MultiArray & value) {
        if (value.data.size() != 2 || value.data[0] < 0 || value.data[0] >= 4) return;
        std::lock_guard<std::mutex> lock(mutex_);
        faults_[static_cast<std::size_t>(value.data[0])] = {value.data[1], value.data[1] < 0 ? Clock::time_point{} : Clock::now()};
        publish_rover();
      }));
    subscriptions_.push_back(node.create_subscription<std_msgs::msg::Bool>("/drivetrain/telemetry/safety_fault", rclcpp::QoS(1).reliable().transient_local(),
      [this](const std_msgs::msg::Bool & value) {
        std::lock_guard<std::mutex> lock(mutex_); safety_fault_ = {value, Clock::now()}; publish_rover();
      }));
    subscriptions_.push_back(node.create_subscription<std_msgs::msg::Bool>("/drivetrain/telemetry/communication_fault", rclcpp::QoS(1).reliable().transient_local(),
      [this](const std_msgs::msg::Bool & value) {
        std::lock_guard<std::mutex> lock(mutex_); communication_fault_ = {value, Clock::now()}; publish_rover();
      }));
    rover_timer_ = node.create_wall_timer(std::chrono::seconds(1), [this] { std::lock_guard<std::mutex> lock(mutex_); publish_rover(); });
    gui_timer_ = node.create_wall_timer(std::chrono::milliseconds(100), [this] {
      std::lock_guard<std::mutex> lock(mutex_); if (gui_live_) publish_gui();
    });
  }
private:
  template<class T> void subscribe(const std::string & topic, Sample<T> & target) {
    subscriptions_.push_back(node_.create_subscription<T>(topic, 10, [this, &target](const T & value) {
      std::lock_guard<std::mutex> lock(mutex_); target = {value, Clock::now()};
    }));
  }
  void update_wheel(const std_msgs::msg::Int32MultiArray & value, std::array<Sample<std::int32_t>, 4> & target) {
    if (value.data.size() != 2 || value.data[0] < 0 || value.data[0] >= 4) return;
    std::lock_guard<std::mutex> lock(mutex_);
    target[static_cast<std::size_t>(value.data[0])] = {value.data[1], value.data[1] < 0 ? Clock::time_point{} : Clock::now()};
  }
  template<class T> static std::uint32_t age_ms(const Sample<T> & sample) {
    if (sample.received == Clock::time_point{}) return std::numeric_limits<std::uint32_t>::max();
    const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - sample.received).count();
    return static_cast<std::uint32_t>(std::min<std::int64_t>(age, std::numeric_limits<std::uint32_t>::max()));
  }
  template<class T> static bool valid(const Sample<T> & sample, std::chrono::milliseconds limit) {
    return sample.received != Clock::time_point{} && Clock::now() - sample.received < limit;
  }
  rover_drivetrain_interfaces::msg::DrivetrainTelemetry snapshot() {
    using M = rover_drivetrain_interfaces::msg::DrivetrainTelemetry;
    using W = rover_drivetrain_interfaces::msg::WheelTelemetry;
    M out; out.stamp = node_.now();
    out.wheel_states_age_ms = age_ms(joints_); out.wheel_states_valid = valid(joints_, std::chrono::milliseconds(1500));
    if (out.wheel_states_valid) out.wheel_states = joints_.value;
    out.commands_age_ms = age_ms(commands_); out.commands_valid = valid(commands_, std::chrono::milliseconds(1500));
    if (out.commands_valid) out.commands = commands_.value;
    out.odometry_age_ms = age_ms(odometry_); out.odometry_valid = valid(odometry_, std::chrono::milliseconds(1500));
    if (out.odometry_valid) out.odometry = odometry_.value;
    out.linear_command_age_ms = age_ms(linear_command_); out.linear_command_valid = valid(linear_command_, std::chrono::milliseconds(1500));
    if (out.linear_command_valid) out.linear_command = linear_command_.value;
    out.safety_fault_age_ms = age_ms(safety_fault_);
    out.safety_fault_valid = safety_fault_.received != Clock::time_point{}; out.safety_fault = safety_fault_.value.data;
    out.communication_fault_age_ms = age_ms(communication_fault_);
    out.communication_fault_valid = communication_fault_.received != Clock::time_point{};
    out.communication_fault = communication_fault_.value.data;
    out.hardware_active = real_hardware_ && !mode_().empty() && out.wheel_states_valid;
    const std::array<const char *, 4> names{"front_left_wheel_joint", "rear_left_wheel_joint", "front_right_wheel_joint", "rear_right_wheel_joint"};
    for (std::size_t i = 0; i < names.size(); ++i) {
      W wheel; wheel.joint_name = names[i]; wheel.address = static_cast<std::uint8_t>(i + 1); wheel.bus = "drivetrain";
      wheel.measured_position_age_ms = std::numeric_limits<std::uint32_t>::max();
      wheel.commanded_raw_age_ms = std::numeric_limits<std::uint32_t>::max();
      wheel.measured_raw_speed_age_ms = std::numeric_limits<std::uint32_t>::max();
      wheel.raw_voltage_age_ms = std::numeric_limits<std::uint32_t>::max();
      wheel.commanded_age_ms = age_ms(commands_); wheel.commanded_valid = out.commands_valid && i < commands_.value.velocity.size();
      if (wheel.commanded_valid) wheel.commanded_speed_rad_s = commands_.value.velocity[i];
      wheel.measured_speed_age_ms = age_ms(joints_); wheel.measured_speed_valid = out.wheel_states_valid && i < joints_.value.velocity.size();
      if (wheel.measured_speed_valid) wheel.measured_speed_rad_s = joints_.value.velocity[i];
      wheel.raw_fault_age_ms = age_ms(faults_[i]); wheel.raw_fault_valid = valid(faults_[i], std::chrono::seconds(10));
      if (wheel.raw_fault_valid) wheel.raw_fault = static_cast<std::uint16_t>(std::max<std::int32_t>(0, faults_[i].value));
      wheel.raw_temperature_age_ms = age_ms(temperatures_[i]); wheel.raw_temperature_valid = valid(temperatures_[i], std::chrono::seconds(10));
      if (wheel.raw_temperature_valid) wheel.raw_temperature = static_cast<std::uint16_t>(std::max<std::int32_t>(0, temperatures_[i].value));
      wheel.raw_current_age_ms = age_ms(currents_[i]); wheel.raw_current_valid = valid(currents_[i], std::chrono::seconds(10));
      if (wheel.raw_current_valid) wheel.raw_current = static_cast<std::uint16_t>(std::max<std::int32_t>(0, currents_[i].value));
      if (out.communication_fault_valid) wheel.comm_state = out.communication_fault ? W::COMM_LOST : W::COMM_HEALTHY;
      out.wheels.push_back(std::move(wheel));
    }
    return out;
  }
  void publish_rover() { rover_pub_->publish(snapshot()); }
  void publish_gui() { gui_pub_->publish(snapshot()); }

  rclcpp::Node & node_; std::mutex mutex_; bool gui_live_{false}, real_hardware_{false};
  double wheel_radius_{0.0}, wheel_separation_{0.0}; std::function<std::string()> mode_;
  Sample<sensor_msgs::msg::JointState> joints_, commands_;
  Sample<nav_msgs::msg::Odometry> odometry_; Sample<geometry_msgs::msg::TwistStamped> linear_command_;
  Sample<std_msgs::msg::Bool> safety_fault_, communication_fault_;
  std::array<Sample<std::int32_t>, 4> faults_{}, temperatures_{}, currents_{};
  rclcpp::Publisher<rover_drivetrain_interfaces::msg::DrivetrainTelemetry>::SharedPtr rover_pub_, gui_pub_;
  rclcpp::Subscription<std_msgs::msg::Bool>::SharedPtr live_;
  std::vector<rclcpp::SubscriptionBase::SharedPtr> subscriptions_;
  rclcpp::TimerBase::SharedPtr rover_timer_, gui_timer_;
};
}
