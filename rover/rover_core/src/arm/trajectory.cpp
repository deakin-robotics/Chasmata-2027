#include "arm_control_backend.hpp"

namespace rover
{
namespace
{
double seconds(const builtin_interfaces::msg::Duration & duration)
{
  return static_cast<double>(duration.sec) + static_cast<double>(duration.nanosec) / 1e9;
}

double effective_tolerance(
  const std::vector<control_msgs::msg::JointTolerance> & tolerances,
  const std::string & joint, double control_msgs::msg::JointTolerance::* field, double fallback)
{
  const auto found = std::find_if(tolerances.begin(), tolerances.end(),
    [&joint](const auto & tolerance) { return tolerance.name == joint; });
  if (found == tolerances.end() || (*found).*field == 0.0) return fallback;
  const double requested = (*found).*field;
  if (!std::isfinite(requested) || (requested < 0.0 && requested != -1.0)) {
    throw std::invalid_argument("Joint tolerance must be finite and at least -1.");
  }
  return requested;
}

template<typename T>
bool has_duplicate_names(const T & entries)
{
  std::set<std::string> names;
  return std::any_of(entries.begin(), entries.end(),
    [&names](const auto & entry) { return !names.insert(entry.name).second; });
}

struct TrackingProgress
{
  double best_error;
  double furthest_position;
  int direction;
  std::chrono::steady_clock::time_point last_improvement;
};

bool tracking_stalled(std::map<std::string, TrackingProgress> & progress,
  const std::string & joint, double error, std::chrono::steady_clock::time_point now,
  double actual_position = 0.0, int direction = 0)
{
  const double directed_position = direction * actual_position;
  auto [it, inserted] = progress.try_emplace(
    joint, TrackingProgress{error, directed_position, direction, now});
  auto & state = it->second;
  if (!inserted && state.direction != direction) {
    state = {error, directed_position, direction, now};
  } else if (state.best_error - error >= 0.001 ||
    directed_position - state.furthest_position >= 0.001)
  {
    state.best_error = std::min(state.best_error, error);
    state.furthest_position = std::max(state.furthest_position, directed_position);
    state.last_improvement = now;
  }
  return now - it->second.last_improvement >= std::chrono::seconds(5);
}
}  // namespace

rclcpp_action::GoalResponse ArmControlBackend::handle_goal(
  const rclcpp_action::GoalUUID &, std::shared_ptr<const FollowJointTrajectory::Goal> goal)
{
  std::lock_guard<std::mutex> lock(command_mutex_);
  if (!position_mode_ || trajectory_reserved_ || goal->trajectory.joint_names.empty() || goal->trajectory.points.empty())
    return rclcpp_action::GoalResponse::REJECT;
  if (final_hold_generation_) stop_trajectory_commands_locked();
  trajectory_reserved_ = true;
  trajectory_cancel_requested_ = false;
  trajectory_generation_ = control_generation_;
  return rclcpp_action::GoalResponse::ACCEPT_AND_EXECUTE;
}

rclcpp_action::CancelResponse ArmControlBackend::handle_cancel(const std::shared_ptr<GoalHandleTrajectory>)
{
  std::lock_guard<std::mutex> lock(command_mutex_);
  trajectory_cancel_requested_ = true;
  stop_trajectory_commands_locked();
  return rclcpp_action::CancelResponse::ACCEPT;
}

void ArmControlBackend::handle_accepted(const std::shared_ptr<GoalHandleTrajectory> goal_handle)
{
  for (auto it = trajectory_workers_.begin(); it != trajectory_workers_.end();) {
    if (it->finished->load()) {
      it->thread.join();
      it = trajectory_workers_.erase(it);
    } else {
      ++it;
    }
  }
  auto finished = std::make_shared<std::atomic<bool>>(false);
  trajectory_workers_.push_back({std::thread([this, goal_handle, finished]() {
    try {
      execute_trajectory(goal_handle);
    } catch (const std::exception & error) {
      if (rclcpp::ok(node_.get_node_base_interface()->get_context()) && !stopping_) {
        RCLCPP_ERROR(node_.get_logger(), "Trajectory execution failed: %s", error.what());
        abort(goal_handle, FollowJointTrajectory::Result::INVALID_GOAL, error.what());
      }
    }
    {
      std::lock_guard<std::mutex> lock(command_mutex_);
      if (trajectory_generation_ == control_generation_ && !final_hold_generation_) {
        stop_trajectory_commands_locked();
      }
      trajectory_reserved_ = false;
    }
    finished->store(true);
  }), finished});
}

ArmControlBackend::~ArmControlBackend()
{
  stopping_ = true;
  join_stow_worker();
  for (auto & worker : trajectory_workers_) {
    if (worker.thread.joinable()) worker.thread.join();
  }
}

void ArmControlBackend::abort(
  const std::shared_ptr<GoalHandleTrajectory> & goal_handle, int32_t code, const std::string & message)
{
  if (!goal_handle->is_active()) return;
  RCLCPP_WARN(node_.get_logger(), "Arm trajectory aborted (code %d): %s", code, message.c_str());
  auto result = std::make_shared<FollowJointTrajectory::Result>();
  result->error_code = code;
  result->error_string = message;
  goal_handle->abort(result);
}

void ArmControlBackend::execute_trajectory(const std::shared_ptr<GoalHandleTrajectory> & goal_handle)
{
  std::lock_guard<std::mutex> execution_lock(trajectory_mutex_);
  if (stopping_ || !rclcpp::ok(node_.get_node_base_interface()->get_context())) return;
  const auto generation = trajectory_generation_;
  const auto interrupted = [&]() {
    bool canceled, invalid_mode;
    {
      std::lock_guard<std::mutex> lock(command_mutex_);
      canceled = trajectory_cancel_requested_;
      invalid_mode = !position_mode_ || generation != control_generation_;
    }
    if (canceled) {
      while (!goal_handle->is_canceling() && rclcpp::ok(node_.get_node_base_interface()->get_context()) && !stopping_)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      if (goal_handle->is_canceling()) goal_handle->canceled(std::make_shared<FollowJointTrajectory::Result>());
      return true;
    }
    if (invalid_mode) {
      abort(goal_handle, FollowJointTrajectory::Result::INVALID_GOAL, "Arm control authority changed.");
      return true;
    }
    return false;
  };
  if (interrupted()) return;
  const auto goal = goal_handle->get_goal();
  const auto & trajectory = goal->trajectory;
  const auto & names = trajectory.joint_names;
  const std::set<std::string> name_set(names.begin(), names.end());
  const bool partial = std::all_of(name_set.begin(), name_set.end(),
    [](const std::string & name) { return kProximal.count(name) > 0; });
  const bool full = name_set == kAllJoints;
  const bool allowed_for_lock_state = orientation_locked_ ? full : partial;
  if (name_set.size() != names.size() || !allowed_for_lock_state) {
    abort(goal_handle, FollowJointTrajectory::Result::INVALID_JOINTS,
      "The trajectory must contain J1-J3 when orientation is unlocked or all six joints when orientation is locked.");
    return;
  }
  if (has_duplicate_names(goal->path_tolerance) || has_duplicate_names(goal->goal_tolerance)) {
    abort(goal_handle, FollowJointTrajectory::Result::INVALID_GOAL, "Trajectory tolerances contain duplicate joint names.");
    return;
  }

  double previous_time = 0.0;
  for (const auto & point : trajectory.points) {
    const auto point_time = seconds(point.time_from_start);
    if (!std::isfinite(point_time) || point_time < previous_time || point.positions.size() != names.size()) {
      abort(goal_handle, FollowJointTrajectory::Result::INVALID_GOAL,
        "The trajectory points have invalid timing or positions.");
      return;
    }
    if ((!point.velocities.empty() && point.velocities.size() != names.size()) ||
      (!point.accelerations.empty() && point.accelerations.size() != names.size()))
    {
      abort(goal_handle, FollowJointTrajectory::Result::INVALID_GOAL,
        "Optional trajectory velocity and acceleration arrays must match joint_names.");
      return;
    }
    if (std::any_of(point.velocities.begin(), point.velocities.end(), [](double value) { return !std::isfinite(value); }) ||
      std::any_of(point.accelerations.begin(), point.accelerations.end(), [](double value) { return !std::isfinite(value); }))
    {
      abort(goal_handle, FollowJointTrajectory::Result::INVALID_GOAL,
        "Optional trajectory velocity and acceleration values must be finite.");
      return;
    }
    for (size_t index = 0; index < names.size(); ++index) {
      const auto limit = kJointLimits.at(names[index]);
      if (!std::isfinite(point.positions[index]) || point.positions[index] < limit.first || point.positions[index] > limit.second) {
        abort(goal_handle, FollowJointTrajectory::Result::INVALID_GOAL, "Trajectory exceeds a joint limit.");
        return;
      }
    }
    previous_time = point_time;
  }
  if (previous_time <= 0.0) {
    abort(goal_handle, FollowJointTrajectory::Result::INVALID_GOAL, "The trajectory must have a positive duration.");
    return;
  }
  double goal_time = seconds(goal->goal_time_tolerance);
  if (!std::isfinite(goal_time) || goal_time < 0.0) {
    abort(goal_handle, FollowJointTrajectory::Result::INVALID_GOAL, "goal_time_tolerance must be non-negative.");
    return;
  }

  const auto initial_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  auto check_driver = [this](std::string & reason, bool allow_idle_stop = false) {
    const auto now = std::chrono::steady_clock::now();
    {
      std::lock_guard<std::mutex> lock(status_mutex_);
      if (status_time_ == std::chrono::steady_clock::time_point{}) return false;
      if (now - status_time_ > std::chrono::milliseconds(500)) {
        reason = "Arm driver status became stale.";
        return false;
      }
      if ((control_status_.motion_inhibited && !(allow_idle_stop && control_status_.controller_ready)) || !control_status_.hardware_active ||
        !control_status_.estop_clear || !control_status_.motor_status_safe || !control_status_.feedback_fresh)
      {
        reason = control_status_.reason.empty() ? "Arm driver reports motion inhibited or unsafe feedback." : control_status_.reason;
        return false;
      }
    }
    std::lock_guard<std::mutex> lock(joints_mutex_);
    if (joint_state_time_ == std::chrono::steady_clock::time_point{}) return false;
    if (now - joint_state_time_ > std::chrono::milliseconds(500)) {
      reason = "Arm joint feedback became stale.";
      return false;
    }
    return true;
  };
  auto driver_status_failed = [this]() {
    std::lock_guard<std::mutex> lock(status_mutex_);
    return status_time_ != std::chrono::steady_clock::time_point{} &&
      (std::chrono::steady_clock::now() - status_time_ > std::chrono::milliseconds(500) ||
      (control_status_.motion_inhibited && !control_status_.controller_ready) || !control_status_.hardware_active ||
      !control_status_.estop_clear || !control_status_.motor_status_safe || !control_status_.feedback_fresh);
  };

  std::string driver_error;
  while (!check_driver(driver_error, true)) {
    if (interrupted()) return;
    if (driver_status_failed() || std::chrono::steady_clock::now() >= initial_deadline) {
      abort(goal_handle, FollowJointTrajectory::Result::PATH_TOLERANCE_VIOLATED,
        driver_error.empty() ? "No fresh arm driver status and joint feedback arrived." : driver_error);
      return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  std::map<std::string, double> previous_positions;
  uint64_t checked_revision;
  {
    std::lock_guard<std::mutex> lock(joints_mutex_);
    previous_positions = positions_;
    checked_revision = joint_state_revision_;
  }
  bool idle_stopped;
  {
    std::lock_guard<std::mutex> lock(status_mutex_);
    idle_stopped = control_status_.motion_inhibited;
  }
  if (idle_stopped) {
    std::map<std::string, double> hold;
    for (const auto & name : names) hold[name] = previous_positions.at(name);
    if (!publish_trajectory_command(hold, generation)) { interrupted(); return; }
    const auto recovery_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (!check_driver(driver_error)) {
      if (interrupted()) return;
      if (std::chrono::steady_clock::now() >= recovery_deadline || driver_status_failed()) {
        abort(goal_handle, FollowJointTrajectory::Result::PATH_TOLERANCE_VIOLATED,
          "Arm driver did not recover from idle stop.");
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  const auto started = std::chrono::steady_clock::now();
  std::map<std::string, double> speed_limits;
  {
    std::lock_guard<std::mutex> lock(status_mutex_);
    for (size_t index = 0; index < control_status_.joint_names.size() &&
      index < control_status_.joint_max_velocity_rpm.size(); ++index)
    {
      const double speed = control_status_.joint_max_velocity_rpm[index] * 0.10471975511965977;
      if (std::isfinite(speed) && speed > 0.0) speed_limits[control_status_.joint_names[index]] = speed;
    }
  }
  std::vector<double> previous;
  for (const auto & name : names) previous.push_back(previous_positions.at(name));
  double previous_point = 0.0;
  auto next_command_time = started;
  const auto command_period = std::chrono::milliseconds(20);
  auto final_command_time = started;
  // Keep the command heartbeat and driver watchdogs on wall time. Only the
  // trajectory clock slows down when a commanded joint falls behind.
  auto last_update = started;
  auto last_feedback = started;
  double playback_time = 0.0;
  double tracking_factor = 1.0;
  double previous_planned_time = 0.0;
  std::map<std::string, TrackingProgress> progress;
  bool paused = false;
  for (const auto & point : trajectory.points) {
    const double planned_time = seconds(point.time_from_start);
    double segment = planned_time - previous_planned_time;
    for (size_t i = 0; i < names.size(); ++i) {
      const auto limit = speed_limits.find(names[i]);
      const double max_speed = limit == speed_limits.end() ? 1.0 : limit->second;
      segment = std::max(segment, std::abs(point.positions[i] - previous[i]) / max_speed);
    }
    const double target_time = previous_point + segment;
    while (true) {
      if (stopping_ || !rclcpp::ok(node_.get_node_base_interface()->get_context())) return;
      if (interrupted()) return;
      std::string reason;
      if (!check_driver(reason)) {
        abort(goal_handle, FollowJointTrajectory::Result::PATH_TOLERANCE_VIOLATED,
          reason.empty() ? "Arm driver status or feedback is unavailable." : reason);
        return;
      }
      const auto now = std::chrono::steady_clock::now();
      const double dt = std::min(std::chrono::duration<double>(now - last_update).count(), 0.020);
      last_update = now;
      const double rate = trajectory_speed_scale_ * tracking_factor;
      playback_time += dt * rate;
      bool endpoint_sent = false;
      if (now >= next_command_time) {
        const double sample_time = std::min(playback_time, target_time);
        const double fraction = segment <= 0.0 ? 1.0 : (sample_time - previous_point) / segment;
        std::map<std::string, double> desired_positions;
        for (size_t index = 0; index < names.size(); ++index) {
          desired_positions[names[index]] = previous[index] + (point.positions[index] - previous[index]) * fraction;
        }
        if (!publish_trajectory_command(desired_positions, generation)) { interrupted(); return; }
        endpoint_sent = sample_time >= target_time;
        if (&point == &trajectory.points.back() && sample_time >= target_time) {
          final_command_time = std::chrono::steady_clock::now();
        }
        next_command_time = now + command_period;
      }

      std::map<std::string, double> actual_positions, actual_velocities, actual_accelerations;
      bool acceleration_available = false;
      std::chrono::steady_clock::time_point feedback_time;
      uint64_t feedback_revision = checked_revision;
      {
        std::lock_guard<std::mutex> lock(joints_mutex_);
        if (joint_state_revision_ > checked_revision) {
          actual_positions = positions_;
          actual_velocities = velocities_;
          actual_accelerations = accelerations_;
          acceleration_available = acceleration_available_;
          feedback_time = joint_state_time_;
          feedback_revision = joint_state_revision_;
        }
      }
      if (feedback_revision > checked_revision) {
        checked_revision = feedback_revision;
        const double feedback_dt = std::chrono::duration<double>(feedback_time - last_feedback).count();
        last_feedback = feedback_time;
        const double feedback_elapsed = playback_time +
          rate * std::chrono::duration<double>(feedback_time - now).count();
        const double feedback_sample_time = std::clamp(feedback_elapsed, previous_point, target_time);
        const double feedback_fraction = segment <= 0.0 ? 1.0 : (feedback_sample_time - previous_point) / segment;
        std::map<std::string, double> desired_positions, desired_velocities;
        for (size_t index = 0; index < names.size(); ++index) {
          desired_positions[names[index]] = previous[index] + (point.positions[index] - previous[index]) * feedback_fraction;
          desired_velocities[names[index]] = segment <= 0.0 ? 0.0 : rate * (point.positions[index] - previous[index]) / segment;
        }

        auto feedback = std::make_shared<FollowJointTrajectory::Feedback>();
        feedback->joint_names = names;
        double worst_error = 0.0;
        std::string path_violation;
        for (const auto & name : names) {
          const double position_limit = effective_tolerance(
            goal->path_tolerance, name, &control_msgs::msg::JointTolerance::position, 0.15);
          const double velocity_limit = effective_tolerance(
            goal->path_tolerance, name, &control_msgs::msg::JointTolerance::velocity, -1.0);
          const double acceleration_limit = effective_tolerance(
            goal->path_tolerance, name, &control_msgs::msg::JointTolerance::acceleration, -1.0);
          const double actual = actual_positions.at(name);
          const double actual_velocity = actual_velocities.at(name);
          if (position_limit > 0.0) {
            const double signed_error = desired_positions.at(name) - actual;
            const double error = std::abs(signed_error);
            worst_error = std::max(worst_error, error / position_limit);
            if (error >= 0.25 * position_limit) {
              if (tracking_stalled(progress, name, error, now, actual, signed_error > 0.0 ? 1 : -1)) {
                abort(goal_handle, FollowJointTrajectory::Result::PATH_TOLERANCE_VIOLATED,
                  "Arm tracking stalled at " + name + " with " + std::to_string(error) + " rad of error.");
                return;
              }
            } else {
              progress.erase(name);
            }
          }
          const auto index = static_cast<size_t>(std::find(names.begin(), names.end(), name) - names.begin());
          const double desired_acceleration = point.accelerations.empty() ? 0.0 : rate * rate * point.accelerations[index];
          feedback->desired.positions.push_back(desired_positions.at(name));
          feedback->desired.velocities.push_back(desired_velocities.at(name));
          feedback->actual.positions.push_back(actual);
          feedback->actual.velocities.push_back(actual_velocity);
          if (path_violation.empty()) {
            const double position_error = std::abs(actual - desired_positions.at(name));
            const double velocity_error = std::abs(actual_velocity - desired_velocities.at(name));
            if (position_limit >= 0.0 && position_error > position_limit) {
              path_violation = name + " position error " + std::to_string(position_error) +
                " rad exceeded " + std::to_string(position_limit) + " rad (desired " +
                std::to_string(desired_positions.at(name)) + ", measured " + std::to_string(actual) + ").";
            } else if (velocity_limit >= 0.0 && velocity_error > velocity_limit) {
              path_violation = name + " velocity error " + std::to_string(velocity_error) +
                " rad/s exceeded " + std::to_string(velocity_limit) + " rad/s.";
            } else if (acceleration_limit >= 0.0 && acceleration_available) {
              const double error = std::abs(actual_accelerations.at(name) - desired_acceleration);
              if (error > acceleration_limit) {
                path_violation = name + " acceleration error " + std::to_string(error) +
                  " rad/s² exceeded " + std::to_string(acceleration_limit) + " rad/s².";
              }
            }
          }
        }
        if (!path_violation.empty()) {
          abort(goal_handle, FollowJointTrajectory::Result::PATH_TOLERANCE_VIOLATED, path_violation);
          return;
        }
        // Hysteresis prevents repeated pause/resume near the threshold.
        paused = worst_error >= 0.50 || (paused && worst_error >= 0.35);
        const double target = paused ? 0.0 : std::clamp((0.50 - worst_error) / 0.25, 0.0, 1.0);
        tracking_factor = std::min(target, tracking_factor + 5.0 * std::max(0.0, feedback_dt));
        goal_handle->publish_feedback(feedback);
      }

      if (endpoint_sent) break;
      playback_time = std::min(playback_time, target_time);
      std::this_thread::sleep_until(next_command_time);
    }
    previous_point = target_time;
    previous_planned_time = planned_time;
    playback_time = target_time;
    previous.assign(point.positions.begin(), point.positions.end());
  }

  const auto goal_deadline = final_command_time + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
    std::chrono::duration<double>(goal_time));
  progress.clear();
  while (goal_time == 0.0 || std::chrono::steady_clock::now() <= goal_deadline) {
    if (stopping_ || !rclcpp::ok(node_.get_node_base_interface()->get_context())) return;
    if (interrupted()) return;
    std::string reason;
    if (!check_driver(reason)) {
      abort(goal_handle, FollowJointTrajectory::Result::GOAL_TOLERANCE_VIOLATED,
        reason.empty() ? "Arm driver status or feedback is unavailable at trajectory completion." : reason);
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now >= next_command_time) {
      std::map<std::string, double> final_positions;
      for (size_t index = 0; index < names.size(); ++index)
        final_positions[names[index]] = trajectory.points.back().positions[index];
      if (!publish_trajectory_command(final_positions, generation)) { interrupted(); return; }
      next_command_time = now + command_period;
    }
    bool goal_reached = true;
    std::string stalled_joint;
    double stalled_position_error = 0.0;
    {
      std::lock_guard<std::mutex> lock(joints_mutex_);
      if (joint_state_time_ < final_command_time) goal_reached = false;
      const auto & final_point = trajectory.points.back();
      for (size_t index = 0; index < names.size(); ++index) {
        const double position_limit = effective_tolerance(
          goal->goal_tolerance, names[index], &control_msgs::msg::JointTolerance::position, 0.02);
        const double velocity_limit = effective_tolerance(
          goal->goal_tolerance, names[index], &control_msgs::msg::JointTolerance::velocity, 0.05);
        const double acceleration_limit = effective_tolerance(
          goal->goal_tolerance, names[index], &control_msgs::msg::JointTolerance::acceleration, -1.0);
        const double desired_velocity = final_point.velocities.empty() ? 0.0 : trajectory_speed_scale_ * final_point.velocities[index];
        const double desired_acceleration = final_point.accelerations.empty() ? 0.0 : trajectory_speed_scale_ * trajectory_speed_scale_ * final_point.accelerations[index];
        const double position_error = std::abs(positions_.at(names[index]) - final_point.positions[index]);
        const double velocity_error = std::abs(velocities_.at(names[index]) - desired_velocity);
        const double acceleration_error = acceleration_available_ ?
          std::abs(accelerations_.at(names[index]) - desired_acceleration) : 0.0;
        const bool position_pending = position_limit >= 0.0 && position_error > position_limit;
        const bool velocity_pending = velocity_limit >= 0.0 && velocity_error > velocity_limit;
        const bool acceleration_pending = acceleration_limit >= 0.0 &&
          (!acceleration_available_ || acceleration_error > acceleration_limit);
        if (position_pending || velocity_pending || acceleration_pending) {
          goal_reached = false;
          const double error = position_pending ? position_error :
            (velocity_pending ? velocity_error : acceleration_error);
          if (goal_time == 0.0 && tracking_stalled(progress, names[index], error, now) &&
            stalled_joint.empty())
          {
            stalled_joint = names[index];
            stalled_position_error = position_error;
          }
        } else {
          progress.erase(names[index]);
        }
      }
    }
    if (!stalled_joint.empty()) {
      abort(goal_handle, FollowJointTrajectory::Result::GOAL_TOLERANCE_VIOLATED,
        "Arm did not settle at " + stalled_joint + " (position error " +
        std::to_string(stalled_position_error) + " rad).");
      return;
    }
    if (goal_reached) {
      {
        std::lock_guard<std::mutex> lock(command_mutex_);
        if (position_mode_ && control_generation_ == generation && !trajectory_cancel_requested_) {
          auto result = std::make_shared<FollowJointTrajectory::Result>();
          result->error_code = FollowJointTrajectory::Result::SUCCESSFUL;
          goal_handle->succeed(result);
          final_hold_generation_ = generation;
          return;
        }
      }
      if (interrupted()) return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  abort(goal_handle, FollowJointTrajectory::Result::GOAL_TOLERANCE_VIOLATED,
    "Driver-reported joint positions did not reach the goal tolerance before the goal-time limit.");
}
}  // namespace rover
