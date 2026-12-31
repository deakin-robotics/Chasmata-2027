#include "arm_control_backend.hpp"
#include <algorithm>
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
  constexpr auto kTransientGrace = std::chrono::seconds(1);
  constexpr auto kPerJointTimeout = std::chrono::seconds(20);
  constexpr auto kPollInterval = std::chrono::milliseconds(10);
  constexpr auto kCommandInterval = std::chrono::milliseconds(50);
  constexpr auto kFreshnessTimeout = std::chrono::milliseconds(500);

  enum class DriverHealth { Ready, TransientPause, HardFail };

  const auto interrupted = [&]() {
    if (stopping_.load() || !rclcpp::ok(node_.get_node_base_interface()->get_context())) {
      return true;
    }
    std::lock_guard<std::mutex> lock(command_mutex_);
    return generation != control_generation_;
  };

  const auto check_driver = [&](std::string & reason) -> DriverHealth {
    const auto now = std::chrono::steady_clock::now();
    {
      std::lock_guard<std::mutex> lock(status_mutex_);
      if (status_time_ == std::chrono::steady_clock::time_point{} ||
          now - status_time_ > kFreshnessTimeout)
      {
        reason = "arm driver status stale";
        return DriverHealth::TransientPause;
      }
      if (!control_status_.hardware_active ||
          !control_status_.estop_clear ||
          !control_status_.motor_status_safe ||
          control_status_.control_fault_latched ||
          control_status_.can_fault_latched ||
          control_status_.encoder_fault_latched)
      {
        reason = control_status_.reason.empty()
          ? "hard safety interlock triggered"
          : control_status_.reason;
        return DriverHealth::HardFail;
      }
      if (!control_status_.feedback_fresh ||
          (control_status_.motion_inhibited && !control_status_.direct_ready))
      {
        reason = control_status_.reason.empty()
          ? "feedback temporarily stale"
          : control_status_.reason;
        return DriverHealth::TransientPause;
      }
    }
    std::lock_guard<std::mutex> lock(joints_mutex_);
    if (joint_state_time_ == std::chrono::steady_clock::time_point{} ||
        now - joint_state_time_ > kFreshnessTimeout)
    {
      reason = "joint feedback stale";
      return DriverHealth::TransientPause;
    }
    return DriverHealth::Ready;
  };

  const auto finish_failed = [&](const std::string & reason) {
    RCLCPP_WARN(node_.get_logger(), "Arm stow aborted: %s", reason.c_str());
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
  std::string reason;
  while (true) {
    if (interrupted()) {
      finish_canceled();
      return;
    }
    const auto health = check_driver(reason);
    if (health == DriverHealth::Ready) {
      break;
    }
    if (health == DriverHealth::HardFail) {
      finish_failed(reason);
      return;
    }
    if (std::chrono::steady_clock::now() >= initial_deadline) {
      finish_failed(reason.empty() ? "timed out waiting for fresh driver status" : reason);
      return;
    }
    std::this_thread::sleep_for(kPollInterval);
  }

  std::map<std::string, double> targets;
  {
    std::lock_guard<std::mutex> lock(joints_mutex_);
    for (const auto & [name, pos] : positions_) {
      const auto limit = kJointLimits.at(name);
      targets[name] = std::clamp(pos, limit.first, limit.second);
    }
  }

  std::vector<std::pair<std::string, double>> stow_steps;
  stow_steps.reserve(stow_joint_order_.size() + 2);
  bool shoulder_restored_after_base = false;
  bool raised_for_base = false;
  for (const auto & joint : stow_joint_order_) {
    if (joint == "base_joint") {
      // Raise shoulder (J2) to clearance angle (default 90 deg) before slewing base (J1).
      stow_steps.emplace_back("shoulder_joint", stow_shoulder_clearance_rad_);
      raised_for_base = true;
      shoulder_restored_after_base = false;
    } else if (joint == "shoulder_joint" && raised_for_base) {
      shoulder_restored_after_base = true;
    }
    stow_steps.emplace_back(joint, stow_positions_.at(joint));
  }
  if (raised_for_base && !shoulder_restored_after_base) {
    stow_steps.emplace_back("shoulder_joint", stow_positions_.at("shoulder_joint"));
  }

  for (const auto & [joint, target_pos] : stow_steps) {
    targets[joint] = target_pos;
    const auto joint_deadline = std::chrono::steady_clock::now() + kPerJointTimeout;
    std::chrono::steady_clock::time_point pause_since{};

    while (true) {
      if (interrupted()) {
        finish_canceled();
        return;
      }

      const auto now = std::chrono::steady_clock::now();
      const auto health = check_driver(reason);
      if (health == DriverHealth::HardFail) {
        finish_failed(reason);
        return;
      }
      if (health == DriverHealth::TransientPause) {
        if (pause_since == std::chrono::steady_clock::time_point{}) {
          pause_since = now;
          RCLCPP_WARN(node_.get_logger(), "Arm stow paused on transient condition: %s", reason.c_str());
          std::lock_guard<std::mutex> lock(command_mutex_);
          if (generation == control_generation_) {
            stop_trajectory_commands_locked();
          }
        } else if (now - pause_since >= kTransientGrace) {
          finish_failed("transient condition persisted: " + reason);
          return;
        }
        std::this_thread::sleep_for(kPollInterval);
        continue;
      }
      pause_since = {};

      double current_pos = 0.0;
      {
        std::lock_guard<std::mutex> lock(joints_mutex_);
        current_pos = positions_.at(joint);
      }
      if (std::abs(current_pos - targets[joint]) <= kStowToleranceRad) {
        break;
      }
      if (now >= joint_deadline) {
        finish_failed("timed out waiting for " + joint + " to reach stow target");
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

  RCLCPP_INFO(node_.get_logger(), "Arm stow completed (all joints at target)");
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
