#pragma once
#include <map>
#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
namespace rover_arm_mock_driver
{
class ArmMockDriver final : public rclcpp::Node
{
public:
  explicit ArmMockDriver(const rclcpp::NodeOptions & options = rclcpp::NodeOptions());
private:
  void on_command(const sensor_msgs::msg::JointState & command);
  void publish_state();
  std::map<std::string, double> positions_;
  rclcpp::Publisher<sensor_msgs::msg::JointState>::SharedPtr state_pub_;
  rclcpp::Subscription<sensor_msgs::msg::JointState>::SharedPtr command_sub_;
  rclcpp::TimerBase::SharedPtr state_timer_;
};
}
