#pragma once

#include "../telemetry_backend.hpp"
#include <chrono>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iterator>
#include <string>
#include <utility>
#include <rover_arm_interfaces/msg/motor_stat1.hpp>
#include <rover_arm_interfaces/msg/motor_stat2.hpp>
#include <action_msgs/msg/goal_status_array.hpp>
#include <rover_arm_real_driver/msg/direct_drive.hpp>
#include <control_msgs/action/follow_joint_trajectory.hpp>
#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <sensor_msgs/msg/joy.hpp>
#include <std_msgs/msg/int32_multi_array.hpp>
#include <shared_telemetry_interfaces/msg/arm_control_status.hpp>

namespace rover::telemetry::arm
{
// Both control backends expose the same joint-state contract.
class JointStateBackend : public Backend
{
public:
  explicit JointStateBackend(rclcpp::Node & node)
  {
    publisher_ = node.create_publisher<sensor_msgs::msg::JointState>("/telemetry/arm/joint_states", 10);
    subscriber_ = node.create_subscription<sensor_msgs::msg::JointState>("/arm/telemetry/joint_states", 10,
      [this](const sensor_msgs::msg::JointState & message) { publisher_->publish(message); });
    trajectory_publisher_ = node.create_publisher<sensor_msgs::msg::JointState>("/telemetry/arm/trajectory_commands", 10);
    trajectory_subscriber_ = node.create_subscription<control_msgs::action::FollowJointTrajectory::Impl::FeedbackMessage>(
      "/arm_controller/follow_joint_trajectory/_action/feedback", 10,
      [this](const control_msgs::action::FollowJointTrajectory::Impl::FeedbackMessage & message) {
        const auto & feedback = message.feedback;
        if (feedback.joint_names.empty() || feedback.desired.positions.size() != feedback.joint_names.size() ||
            !std::all_of(feedback.desired.positions.begin(), feedback.desired.positions.end(),
              [](double value) { return std::isfinite(value); })) return;
        sensor_msgs::msg::JointState command;
        command.header = feedback.header;
        command.name = feedback.joint_names;
        command.position = feedback.desired.positions;
        if (feedback.desired.velocities.size() == feedback.joint_names.size()) command.velocity = feedback.desired.velocities;
        trajectory_publisher_->publish(command);
      });
    trajectory_status_subscriber_ = node.create_subscription<action_msgs::msg::GoalStatusArray>(
      "/arm_controller/follow_joint_trajectory/_action/status", rclcpp::QoS(10).reliable().transient_local(),
      [this](const action_msgs::msg::GoalStatusArray & status) {
        const bool active = std::any_of(status.status_list.begin(), status.status_list.end(), [](const auto & goal) {
          return goal.status == action_msgs::msg::GoalStatus::STATUS_ACCEPTED ||
            goal.status == action_msgs::msg::GoalStatus::STATUS_EXECUTING;
        });
        if (!active) trajectory_publisher_->publish(sensor_msgs::msg::JointState{});
      });
  }
private:
  rclcpp::Publisher<sensor_msgs::msg::JointState>::SharedPtr publisher_;
  rclcpp::Subscription<sensor_msgs::msg::JointState>::SharedPtr subscriber_;
  rclcpp::Publisher<sensor_msgs::msg::JointState>::SharedPtr trajectory_publisher_;
  rclcpp::Subscription<control_msgs::action::FollowJointTrajectory::Impl::FeedbackMessage>::SharedPtr trajectory_subscriber_;
  rclcpp::Subscription<action_msgs::msg::GoalStatusArray>::SharedPtr trajectory_status_subscriber_;
};
class MockBackend final : public JointStateBackend
{
public:
  MockBackend(rclcpp::Node & node, std::function<std::string()> mode) : JointStateBackend(node), mode_(std::move(mode))
  {
    status_publisher_ = node.create_publisher<shared_telemetry_interfaces::msg::ArmControlStatus>("/telemetry/arm/status", 10);
    motor_publisher_ = node.create_publisher<rover_arm_interfaces::msg::MotorStat1>("/telemetry/arm/motor_status", 10);
    motor_detail_publisher_ = node.create_publisher<rover_arm_interfaces::msg::MotorStat2>("/telemetry/arm/motor_detail", 10);
    command_publisher_ = node.create_publisher<rover_arm_real_driver::msg::DirectDrive>("/telemetry/arm/commands", 10);
    fault_injection_ = node.create_subscription<std_msgs::msg::Int32MultiArray>("/mock/arm/fault", 10,
      [this](const std_msgs::msg::Int32MultiArray & message) {
        if (message.data.size() != 2 || message.data[0] < 1 || message.data[0] > 6 || message.data[1] < 0 || message.data[1] > 255) return;
        simulated_faults_[static_cast<std::size_t>(message.data[0] - 1)] = static_cast<std::uint8_t>(message.data[1]);
      });
    joint_subscriber_ = node.create_subscription<sensor_msgs::msg::JointState>("/arm/telemetry/joint_states", 10,
      [this](const sensor_msgs::msg::JointState & state) {
        static const std::array<std::string, 6> names{"base_joint", "shoulder_joint", "elbow_joint", "yaw_joint", "pitch_joint", "roll_joint"};
        const auto now = std::chrono::steady_clock::now();
        const double dt = last_joint_state_ == std::chrono::steady_clock::time_point{} ? 0.0 :
          std::chrono::duration<double>(now - last_joint_state_).count();
        for (std::size_t i = 0; i < state.name.size(); ++i) {
          const auto found = std::find(names.begin(), names.end(), state.name[i]);
          if (found == names.end()) continue;
          const auto joint = static_cast<std::size_t>(std::distance(names.begin(), found));
          if (i < state.position.size() && std::isfinite(state.position[i])) positions_[joint] = state.position[i];
          const double previous = velocities_[joint];
          velocities_[joint] = i < state.velocity.size() && std::isfinite(state.velocity[i]) ? state.velocity[i] : 0.0;
          accelerations_[joint] = dt >= 0.005 && dt <= 2.0 ? std::clamp((velocities_[joint] - previous) / dt, -5.0, 5.0) : 0.0;
        }
        last_joint_state_ = now;
      });
    joy_subscriber_ = node.create_subscription<sensor_msgs::msg::Joy>("/arm/control/joy", 10,
      [this](const sensor_msgs::msg::Joy & joy) {
        if (mode_() != "MANUAL" || joy.axes.size() <= 9 || joy.buttons.size() <= 4) return;
        if (!std::isfinite(joy.axes[8]) || !std::isfinite(joy.axes[9]) ||
            joy.axes[8] < 0 || joy.axes[8] > 1 || joy.axes[9] < 0 || joy.axes[9] > 1 ||
            std::any_of(joy.buttons.begin(), joy.buttons.end(), [](int value) { return value != 0 && value != 1; })) return;
        const std::array<double, 6> axes{joy.axes[0], joy.axes[1], joy.buttons[4] ? 0.0 : joy.axes[4],
          joy.axes[6], joy.axes[7], joy.axes[9] - joy.axes[8]};
        for (std::size_t i = 0; i < axes.size(); ++i) {
          if (!std::isfinite(axes[i])) continue;
          rover_arm_real_driver::msg::DirectDrive command;
          command.id = static_cast<std::uint32_t>(i + 1);
          command.mode = rover_arm_real_driver::msg::DirectDrive::SPEED;
          command.value = axes[i] * 0.5 * 60.0 / (2.0 * 3.14159265358979323846);
          command_publisher_->publish(command);
        }
      });
    timer_ = node.create_wall_timer(std::chrono::seconds(1), [this] {
      shared_telemetry_interfaces::msg::ArmControlStatus status;
      status.hardware_active = true;
      status.feedback_fresh = true;
      status.reason = "Simulated arm telemetry";
      status.joint_names = {"base_joint", "shoulder_joint", "elbow_joint", "yaw_joint", "pitch_joint", "roll_joint"};
      status.joint_can_ids = {1, 2, 3, 4, 5, 6};
      status_publisher_->publish(status);
      for (int id = 1; id <= 6; ++id) {
        rover_arm_interfaces::msg::MotorStat1 motor;
        motor.id = id;
        motor.temp = 30 + id;
        const auto joint = static_cast<std::size_t>(id - 1);
        const bool feedback_fresh = last_joint_state_ != std::chrono::steady_clock::time_point{} &&
          std::chrono::steady_clock::now() - last_joint_state_ < std::chrono::seconds(2);
        // Synthetic torque from gravity, inertia and viscous resistance, converted to current.
        const double torque = 0.15 + 0.35 * std::cos(positions_[joint]) +
          0.4 * accelerations_[joint] + 0.6 * velocities_[joint];
        motor.current = mode_().empty() || !feedback_fresh ? 0.0 : std::abs(torque) * 2.0;
        motor_publisher_->publish(motor);
        rover_arm_interfaces::msg::MotorStat2 detail;
        detail.id = id;
        detail.busc = motor.current * 0.8;
        detail.fault_bits = simulated_faults_[static_cast<std::size_t>(id - 1)];
        motor_detail_publisher_->publish(detail);
      }
    });
  }
private:
  std::function<std::string()> mode_;
  std::array<std::uint8_t, 6> simulated_faults_{};
  std::array<double, 6> positions_{}, velocities_{}, accelerations_{};
  std::chrono::steady_clock::time_point last_joint_state_{};
  rclcpp::Subscription<sensor_msgs::msg::JointState>::SharedPtr joint_subscriber_;
  rclcpp::Publisher<shared_telemetry_interfaces::msg::ArmControlStatus>::SharedPtr status_publisher_;
  rclcpp::Publisher<rover_arm_interfaces::msg::MotorStat1>::SharedPtr motor_publisher_;
  rclcpp::Publisher<rover_arm_interfaces::msg::MotorStat2>::SharedPtr motor_detail_publisher_;
  rclcpp::Publisher<rover_arm_real_driver::msg::DirectDrive>::SharedPtr command_publisher_;
  rclcpp::Subscription<sensor_msgs::msg::Joy>::SharedPtr joy_subscriber_;
  rclcpp::Subscription<std_msgs::msg::Int32MultiArray>::SharedPtr fault_injection_;
  rclcpp::TimerBase::SharedPtr timer_;
};
class RealBackend final : public JointStateBackend
{
public:
  explicit RealBackend(rclcpp::Node & node) : JointStateBackend(node)
  {
    status_publisher_ = node.create_publisher<shared_telemetry_interfaces::msg::ArmControlStatus>("/telemetry/arm/status", 10);
    motor_publisher_ = node.create_publisher<rover_arm_interfaces::msg::MotorStat1>("/telemetry/arm/motor_status", 100);
    motor_detail_publisher_ = node.create_publisher<rover_arm_interfaces::msg::MotorStat2>("/telemetry/arm/motor_detail", 100);
    command_publisher_ = node.create_publisher<rover_arm_real_driver::msg::DirectDrive>("/telemetry/arm/commands", 100);
    status_subscriber_ = node.create_subscription<shared_telemetry_interfaces::msg::ArmControlStatus>("/arm/control/status", 10,
      [this](const shared_telemetry_interfaces::msg::ArmControlStatus & message) { status_publisher_->publish(message); });
    motor_subscriber_ = node.create_subscription<rover_arm_interfaces::msg::MotorStat1>("/motor_stat_1", 100,
      [this](const rover_arm_interfaces::msg::MotorStat1 & message) { motor_publisher_->publish(message); });
    motor_detail_subscriber_ = node.create_subscription<rover_arm_interfaces::msg::MotorStat2>("/motor_stat_2", 100,
      [this](const rover_arm_interfaces::msg::MotorStat2 & message) { motor_detail_publisher_->publish(message); });
    command_subscriber_ = node.create_subscription<rover_arm_real_driver::msg::DirectDrive>("/arm/direct_drive", 100,
      [this](const rover_arm_real_driver::msg::DirectDrive & message) { command_publisher_->publish(message); });
  }
private:
  rclcpp::Publisher<shared_telemetry_interfaces::msg::ArmControlStatus>::SharedPtr status_publisher_;
  rclcpp::Subscription<shared_telemetry_interfaces::msg::ArmControlStatus>::SharedPtr status_subscriber_;
  rclcpp::Publisher<rover_arm_interfaces::msg::MotorStat1>::SharedPtr motor_publisher_;
  rclcpp::Subscription<rover_arm_interfaces::msg::MotorStat1>::SharedPtr motor_subscriber_;
  rclcpp::Publisher<rover_arm_interfaces::msg::MotorStat2>::SharedPtr motor_detail_publisher_;
  rclcpp::Subscription<rover_arm_interfaces::msg::MotorStat2>::SharedPtr motor_detail_subscriber_;
  rclcpp::Publisher<rover_arm_real_driver::msg::DirectDrive>::SharedPtr command_publisher_;
  rclcpp::Subscription<rover_arm_real_driver::msg::DirectDrive>::SharedPtr command_subscriber_;
};
}
