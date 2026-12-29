#include "arm_control_backend.hpp"

namespace rover
{
void ArmControlBackend::on_joy(const sensor_msgs::msg::Joy & message)
{
  if (message.axes.size() <= 9) return;
  for (const auto axis : {message.axes[8], message.axes[9]}) {
    if (!std::isfinite(axis) || axis < 0.0 || axis > 1.0) return;
  }
  if (std::any_of(message.buttons.begin(), message.buttons.end(), [](int32_t value) { return value != 0 && value != 1; })) return;
  {
    std::lock_guard<std::mutex> lock(command_mutex_);
    last_joy_time_ = std::chrono::steady_clock::now();
  }
  if (arm_mode_ == "MANUAL") {
    const bool gimbal_held = message.buttons.size() > 4 && message.buttons[4] > 0;
    apply_velocities({{"base_joint", message.axes[0] * manual_speeds_[0]},
      {"shoulder_joint", message.axes[1] * manual_speeds_[1]},
      {"elbow_joint", gimbal_held ? 0.0 : message.axes[4] * manual_speeds_[2]},
      {"yaw_joint", message.axes[6] * manual_speeds_[3]},
      {"pitch_joint", message.axes[7] * manual_speeds_[4]},
      {"roll_joint", (message.axes[9] - message.axes[8]) * manual_speeds_[5]}});
  } else if (arm_mode_ == "POSITION" && !orientation_locked_) {
    apply_velocities({{"yaw_joint", message.axes[6] * manual_speeds_[3]},
      {"pitch_joint", message.axes[7] * manual_speeds_[4]},
      {"roll_joint", (message.axes[9] - message.axes[8]) * manual_speeds_[5]}});
  } else if (arm_mode_ == "POSITION" && orientation_locked_) {
    return;
  } else {
    apply_velocities({{"yaw_joint", 0.0}, {"pitch_joint", 0.0}, {"roll_joint", 0.0}});
  }
}

void ArmControlBackend::apply_velocities(const std::map<std::string, double> & velocities)
{
  publish_joint_command({}, velocities);
}
}  // namespace rover
