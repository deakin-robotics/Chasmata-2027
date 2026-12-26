#include "mock_arm_backend.hpp"

namespace rover
{
void MockArmBackend::on_joy(const sensor_msgs::msg::Joy & message)
{
  if (message.axes.size() <= 9) return;
  for (const auto axis : {message.axes[8], message.axes[9]}) {
    if (!std::isfinite(axis) || axis < 0.0 || axis > 1.0) return;
  }
  if (std::any_of(message.buttons.begin(), message.buttons.end(), [](int32_t value) { return value != 0 && value != 1; })) return;
  if (arm_mode_ == "MANUAL") {
    const bool gimbal_held = message.buttons.size() > 4 && message.buttons[4] > 0;
    apply_deltas({{"base_joint", message.axes[0]}, {"shoulder_joint", message.axes[1]},
      {"elbow_joint", gimbal_held ? 0.0 : message.axes[4]}, {"yaw_joint", message.axes[6]},
      {"pitch_joint", message.axes[7]}, {"roll_joint", message.axes[9] - message.axes[8]}}, 0.5);
  } else if (arm_mode_ == "POSITION" && !orientation_locked_) {
    apply_deltas({{"yaw_joint", message.axes[6]}, {"pitch_joint", message.axes[7]},
      {"roll_joint", message.axes[9] - message.axes[8]}}, 0.5);
  }
}

void MockArmBackend::apply_deltas(const std::map<std::string, double> & deltas, double speed)
{
  std::map<std::string, double> targets;
  {
    std::lock_guard<std::mutex> lock(joints_mutex_);
    for (const auto & [name, value] : deltas) if (value != 0.0) targets[name] = positions_.at(name) + value * speed * 0.02;
    if (targets.empty()) return;
  }
  publish_joint_command(targets);
}
}  // namespace rover
