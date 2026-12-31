#pragma once
#include <map>
#include <string>
#include <vector>
#include <chrono>
#include <cstdint>
#include <memory>
#include <rclcpp/rclcpp.hpp>
#include <rover_arm_interfaces/msg/arm_telemetry.hpp>
#include <rover_arm_interfaces/msg/motor_stat1.hpp>
#include <rover_arm_interfaces/msg/motor_stat2.hpp>
#include <chasmata_arm_mock_driver/srv/set_fault.hpp>
#include <shared_arm_interfaces/msg/arm_joint_command.hpp>
#include <shared_ecam_alerts/reporter.hpp>
#include <shared_telemetry_interfaces/msg/arm_control_status.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <sensor_msgs/msg/joy.hpp>
#include <std_msgs/msg/bool.hpp>
#include <std_srvs/srv/trigger.hpp>
namespace chasmata_arm_mock_driver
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
  struct JointLimit
  {
    double lower;
    double upper;
    double max_velocity;
    uint32_t can_id;
  };
  std::vector<std::string> joint_names_;
  std::map<std::string, JointLimit> limits_;
  std::map<std::string, double> positions_;
  std::map<std::string, double> position_targets_;
  std::map<std::string, double> velocity_commands_;
  std::vector<std::uint8_t> faults_;
  std::vector<double> velocities_, accelerations_;
  sensor_msgs::msg::JointState joint_commands_;
  sensor_msgs::msg::JointState joint_state_;
  std::chrono::steady_clock::time_point last_state_{}, last_rover_publish_{};
  std::chrono::steady_clock::time_point last_command_{};
  std::chrono::steady_clock::time_point last_position_command_{};
  std::chrono::steady_clock::time_point last_velocity_command_{};
  std::chrono::milliseconds state_period_{100};
  std::chrono::milliseconds rover_telemetry_period_{1000};
  std::chrono::milliseconds velocity_command_timeout_{500};
  std::chrono::milliseconds feedback_freshness_timeout_{500};
  std::vector<double> initial_positions_;
  double motor_temperature_base_c_{30.0};
  double motor_temperature_step_c_{1.0};
  double bus_voltage_{24.0};
  double torque_bias_{0.15};
  double torque_position_gain_{0.35};
  double torque_acceleration_gain_{0.4};
  double torque_velocity_gain_{0.6};
  double current_scale_{2.0};
  double bus_current_factor_{0.8};
  rclcpp::Publisher<sensor_msgs::msg::JointState>::SharedPtr state_pub_;
  rclcpp::Publisher<rover_arm_interfaces::msg::ArmTelemetry>::SharedPtr rover_pub_, gui_pub_;
  rclcpp::Publisher<shared_telemetry_interfaces::msg::ArmControlStatus>::SharedPtr status_pub_;
  rclcpp::Subscription<shared_arm_interfaces::msg::ArmJointCommand>::SharedPtr command_sub_;
  rclcpp::Subscription<std_msgs::msg::Bool>::SharedPtr high_rate_sub_;
  rclcpp::Service<srv::SetFault>::SharedPtr fault_service_;
  rclcpp::Service<std_srvs::srv::Trigger>::SharedPtr rearm_service_;
  std::unique_ptr<shared_ecam_alerts::Reporter> alerts_;
  bool high_rate_enabled_{false};
  rclcpp::TimerBase::SharedPtr state_timer_;
};
}
