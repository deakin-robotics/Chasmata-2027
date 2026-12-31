#include "arm_control_backend.hpp"
#include <cmath>

namespace rover
{
void ArmControlBackend::join_stow_worker()
{
  if (stow_worker_.joinable()) {
    stow_worker_.join();
  }
}

void ArmControlBackend::start_stow(uint64_t generation)
{
  join_stow_worker();
  stow_worker_ = std::thread([this, generation]() { execute_stow(generation); });
}

void ArmControlBackend::execute_stow(uint64_t generation)
{
  constexpr double kStowToleranceRad = 0.03;
  constexpr auto kInitialDeadline = std::chrono::seconds(1);
  constexpr auto kPerJointTimeout = std::chrono::seconds(20);
  constexpr auto kPollInterval = std::chrono::milliseconds(10);
  constexpr auto kCommandInterval = std::chrono::milliseconds(50);
  constexpr auto kFreshnessTimeout = std::chrono::milliseconds(500);

  const auto interrupted = [&]() {
    if (stopping_.load() || !rclcpp::ok(node_.get_node_base_interface()->get_context())) {
      return true;
    }
    std::lock_guard<std::mutex> lock(command_mutex_);
    return generation != control_generation_;
  };

  const auto check_driver = [&](bool allow_idle_stop) {
    const auto now = std::chrono::steady_clock::now();
    {
      std::lock_guard<std::mutex> lock(status_mutex_);
      if (status_time_ == std::chrono::steady_clock::time_point{}) return false;
      if (now - status_time_ > kFreshnessTimeout) return false;
      if (!control_status_.hardware_active ||
          !control_status_.estop_clear ||
          !control_status_.motor_status_safe ||
          !control_status_.feedback_fresh ||
          (control_status_.motion_inhibited && !(allow_idle_stop && control_status_.controller_ready)))
      {
        return false;
      }
    }
    std::lock_guard<std::mutex> lock(joints_mutex_);
    if (joint_state_time_ == std::chrono::steady_clock::time_point{}) return false;
    return now - joint_state_time_ <= kFreshnessTimeout;
  };

  const auto finish_failed = [&]() {
    std::lock_guard<std::mutex> lock(command_mutex_);
    if (generation == control_generation_) {
      stop_trajectory_commands_locked();
      stow_result_ = false;
      stow_active_ = false;
    }
  };

  const auto finish_canceled = [&]() {
    std::lock_guard<std::mutex> lock(command_mutex_);
    if (generation == control_generation_) {
      stop_trajectory_commands_locked();
      stow_active_ = false;
    }
  };

  const auto initial_deadline = std::chrono::steady_clock::now() + kInitialDeadline;
  while (!check_driver(true)) {
    if (interrupted()) {
      finish_canceled();
      return;
    }
    if (std::chrono::steady_clock::now() >= initial_deadline) {
      finish_failed();
      return;
    }
    std::this_thread::sleep_for(kPollInterval);
  }

  std::map<std::string, double> targets;
  {
    std::lock_guard<std::mutex> lock(joints_mutex_);
    targets = positions_;
  }

  for (const auto & joint : stow_joint_order_) {
    targets[joint] = stow_positions_.at(joint);
    const auto joint_deadline = std::chrono::steady_clock::now() + kPerJointTimeout;

    while (true) {
      if (interrupted()) {
        finish_canceled();
        return;
      }
      if (!check_driver(true)) {
        finish_failed();
        return;
      }

      double current_pos = 0.0;
      {
        std::lock_guard<std::mutex> lock(joints_mutex_);
        current_pos = positions_.at(joint);
      }
      if (std::abs(current_pos - targets[joint]) <= kStowToleranceRad) {
        break;
      }
      if (std::chrono::steady_clock::now() >= joint_deadline) {
        finish_failed();
        return;
      }

      {
        std::lock_guard<std::mutex> lock(command_mutex_);
        if (generation != control_generation_) {
          return;
        }
        publish_joint_command_locked(targets, {});
      }
      std::this_thread::sleep_for(kCommandInterval);
    }
  }

  std::lock_guard<std::mutex> lock(command_mutex_);
  if (generation == control_generation_) {
    stop_trajectory_commands_locked();
    arm_mode_ = "STOWED";
    position_mode_ = false;
    stow_result_ = true;
    stow_active_ = false;
  }
}
}  // namespace rover
