#pragma once
#include <map>
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <rclcpp/rclcpp.hpp>
#include <rover_arm_interfaces/msg/arm_telemetry.hpp>
#include <rover_arm_interfaces/msg/motor_stat1.hpp>
#include <rover_arm_interfaces/msg/motor_stat2.hpp>
#include <rover_arm_mock_driver/srv/set_fault.hpp>
#include <shared_arm_interfaces/msg/arm_joint_command.hpp>
#include <shared_ecam_alerts/reporter.hpp>
#include <shared_telemetry_interfaces/msg/arm_control_status.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <sensor_msgs/msg/joy.hpp>
#include <std_msgs/msg/bool.hpp>
namespace rover_arm_mock_driver
{
class ArmMockDriver final : public rclcpp::Node
{
public:
  explicit ArmMockDriver(const rclcpp::NodeOptions & options = rclcpp::NodeOptions());
private:
  void on_command(const shared_arm_interfaces::msg::ArmJointCommand & command);
  void publish_state();
  void publish_telemetry(bool rover_update = false);
  void on_fault(const std::shared_ptr<srv::SetFault::Request> request,
    std::shared_ptr<srv::SetFault::Response> response);
  std::map<std::string, double> positions_;
  std::map<std::string, double> velocity_commands_;
  std::array<std::uint8_t, 6> faults_{};
  std::array<double, 6> velocities_{}, accelerations_{};
  sensor_msgs::msg::JointState joint_commands_;
  sensor_msgs::msg::JointState joint_state_;
  std::chrono::steady_clock::time_point last_state_{}, last_rover_publish_{};
  std::chrono::steady_clock::time_point last_command_{};
  std::chrono::steady_clock::time_point last_position_command_{};
  std::chrono::steady_clock::time_point last_velocity_command_{};
  rclcpp::Publisher<sensor_msgs::msg::JointState>::SharedPtr state_pub_;
  rclcpp::Publisher<rover_arm_interfaces::msg::ArmTelemetry>::SharedPtr rover_pub_, gui_pub_;
  rclcpp::Publisher<shared_telemetry_interfaces::msg::ArmControlStatus>::SharedPtr status_pub_;
  rclcpp::Subscription<shared_arm_interfaces::msg::ArmJointCommand>::SharedPtr command_sub_;
  rclcpp::Subscription<std_msgs::msg::Bool>::SharedPtr high_rate_sub_;
  rclcpp::Service<srv::SetFault>::SharedPtr fault_service_;
  std::unique_ptr<shared_ecam_alerts::Reporter> alerts_;
  bool high_rate_enabled_{false};
  rclcpp::TimerBase::SharedPtr state_timer_;
};
}
