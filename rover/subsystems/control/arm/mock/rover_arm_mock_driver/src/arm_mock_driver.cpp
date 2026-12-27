#include "rover_arm_mock_driver/rover_arm_mock_driver.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
namespace rover_arm_mock_driver
{
namespace
{
constexpr std::array<const char *, 6> names{"base_joint", "shoulder_joint", "elbow_joint", "yaw_joint", "pitch_joint", "roll_joint"};
const std::map<std::string, std::pair<double, double>> limits{
  {"base_joint", {-3.228859116, 3.228859116}}, {"shoulder_joint", {-0.087266463, 3.228859116}},
  {"elbow_joint", {-0.087266463, 4.799655442}}, {"yaw_joint", {-1.658062789, 3.228859116}},
  {"pitch_joint", {-0.087266463, 3.752457891}}, {"roll_joint", {-3.228859116, 3.228859116}}};
}
ArmMockDriver::ArmMockDriver(const rclcpp::NodeOptions & options) : Node("rover_arm_mock_driver", options)
{
  for (const auto * name : names) positions_[name] = 0.0;
  state_pub_ = create_publisher<sensor_msgs::msg::JointState>("/arm/telemetry/joint_states", 10);
  command_sub_ = create_subscription<sensor_msgs::msg::JointState>("/arm/driver/joint_commands", 10,
    [this](sensor_msgs::msg::JointState::ConstSharedPtr msg) { on_command(*msg); });
  state_timer_ = create_wall_timer(std::chrono::milliseconds(100), [this] { publish_state(); });
}
void ArmMockDriver::on_command(const sensor_msgs::msg::JointState & command)
{
  if (command.position.empty()) return;
  std::map<std::string, double> requested;
  if (command.name.empty()) {
    if (command.position.size() != names.size()) return;
    for (size_t i = 0; i < names.size(); ++i) requested[names[i]] = command.position[i];
  } else {
    if (command.name.size() != command.position.size()) return;
    for (size_t i = 0; i < command.name.size(); ++i) {
      if (!limits.count(command.name[i]) || !std::isfinite(command.position[i]) || requested.count(command.name[i])) return;
      requested[command.name[i]] = command.position[i];
    }
  }
  for (const auto & [name, value] : requested) {
    if (!std::isfinite(value)) return;
    const auto [low, high] = limits.at(name);
    positions_[name] = std::clamp(value, low, high);
  }
  publish_state();
}
void ArmMockDriver::publish_state()
{
  sensor_msgs::msg::JointState state;
  state.header.stamp = now();
  for (const auto * name : names) {
    state.name.emplace_back(name);
    state.position.push_back(positions_.at(name));
    state.velocity.push_back(0.0);
  }
  state_pub_->publish(state);
}
}
