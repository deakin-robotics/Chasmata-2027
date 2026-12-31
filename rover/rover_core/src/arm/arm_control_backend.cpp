#include "arm_control_backend.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace rover
{
ArmControlBackend::ArmControlBackend(rclcpp::Node & node, double delay_seconds)
 : node_(node), delay_(std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(delay_seconds)))
{
  trajectory_speed_scale_ = node_.declare_parameter<double>("arm_trajectory_speed_scale", 1.0);
  if (!(trajectory_speed_scale_ > 0.0 && trajectory_speed_scale_ <= 1.0))
    throw std::invalid_argument("arm_trajectory_speed_scale must be in (0, 1]");
  const auto speeds = node_.declare_parameter<std::vector<double>>(
    "arm_manual_speed_rad_s", std::vector<double>(6, 0.5));
  if (speeds.size() != manual_speeds_.size() ||
      std::any_of(speeds.begin(), speeds.end(), [](double speed) { return !std::isfinite(speed) || speed <= 0.0; }))
    throw std::invalid_argument("arm_manual_speed_rad_s must contain six positive finite values");
  std::copy(speeds.begin(), speeds.end(), manual_speeds_.begin());
  const auto stow_targets = node_.declare_parameter<std::vector<double>>(
    "arm_stow_positions_rad", std::vector<double>(6, 0.0));
  if (stow_targets.size() != kJointNames.size())
    throw std::invalid_argument("arm_stow_positions_rad must contain six values");
  for (size_t i = 0; i < kJointNames.size(); ++i) {
    const auto limit = kJointLimits.at(kJointNames[i]);
    if (!std::isfinite(stow_targets[i]) || stow_targets[i] < limit.first || stow_targets[i] > limit.second)
      throw std::invalid_argument("arm_stow_positions_rad value is non-finite or outside joint limits");
    stow_positions_[kJointNames[i]] = stow_targets[i];
  }
  const auto stow_order = node_.declare_parameter<std::vector<std::string>>(
    "arm_stow_joint_order",
    std::vector<std::string>{"roll_joint", "pitch_joint", "yaw_joint", "elbow_joint", "base_joint", "shoulder_joint"});
  const std::set<std::string> stow_order_set(stow_order.begin(), stow_order.end());
  if (stow_order.size() != kJointNames.size() || stow_order_set != kAllJoints)
    throw std::invalid_argument("arm_stow_joint_order must be a permutation of all six arm joints");
  stow_joint_order_ = stow_order;
  stow_shoulder_clearance_rad_ = node_.declare_parameter<double>(
    "arm_stow_shoulder_clearance_rad", 1.5707963267948966);
  const auto shoulder_limit = kJointLimits.at("shoulder_joint");
  if (!std::isfinite(stow_shoulder_clearance_rad_) ||
      stow_shoulder_clearance_rad_ < shoulder_limit.first ||
      stow_shoulder_clearance_rad_ > shoulder_limit.second)
    throw std::invalid_argument("arm_stow_shoulder_clearance_rad is non-finite or outside shoulder_joint limits");
  for (const auto * name : kJointNames) { positions_[name] = 0.0; velocities_[name] = 0.0; }
  orientation_lock_state_publisher_ = node_.create_publisher<std_msgs::msg::Bool>(
    "/arm/ik/orientation_lock/state", rclcpp::QoS(1).reliable().transient_local());
  joint_command_publisher_ = node_.create_publisher<shared_arm_interfaces::msg::ArmJointCommand>(
    "/arm/driver/joint_commands", rclcpp::QoS(rclcpp::KeepLast(1)).reliable());
  joint_state_subscription_ = node_.create_subscription<sensor_msgs::msg::JointState>("/arm/telemetry/joint_states", 10,
    [this](sensor_msgs::msg::JointState::ConstSharedPtr message) { on_joint_state(*message); });
  status_subscription_ = node_.create_subscription<shared_telemetry_interfaces::msg::ArmControlStatus>(
    "/arm/control/status", rclcpp::QoS(10).reliable(),
    [this](const shared_telemetry_interfaces::msg::ArmControlStatus & status) { on_control_status(status); });
  subscriptions_.push_back(node_.create_subscription<std_msgs::msg::Bool>("/arm/ik/orientation_lock", 10,
    [this](std_msgs::msg::Bool::SharedPtr message) {
      {
        std::lock_guard<std::mutex> lock(command_mutex_);
        const bool lock_changed = orientation_locked_.exchange(message->data) != message->data;
        if (lock_changed) {
          ++control_generation_;
          if (trajectory_reserved_ || final_hold_generation_) stop_trajectory_commands_locked();
        }
        if (message->data || lock_changed) {
          publish_joint_command_locked({}, {{"yaw_joint", 0.0}, {"pitch_joint", 0.0}, {"roll_joint", 0.0}});
        }
      }
      publish_orientation_lock_state();
    }));
  trajectory_server_ = rclcpp_action::create_server<FollowJointTrajectory>(&node_, "/arm_controller/follow_joint_trajectory",
      std::bind(&ArmControlBackend::handle_goal, this, std::placeholders::_1, std::placeholders::_2),
      std::bind(&ArmControlBackend::handle_cancel, this, std::placeholders::_1),
      std::bind(&ArmControlBackend::handle_accepted, this, std::placeholders::_1));
  final_hold_timer_ = node_.create_wall_timer(std::chrono::milliseconds(20), [this] {
    std::lock_guard<std::mutex> lock(command_mutex_);
    if (final_hold_generation_) publish_joint_command_locked({}, {});
  });
  publish_orientation_lock_state();
}
void ArmControlBackend::request_mode(const std::string & mode)
{
  std::optional<uint64_t> stow_gen;
  {
    std::lock_guard<std::mutex> lock(command_mutex_);
    if (mode == "STOWED") {
      if (final_hold_generation_) stop_trajectory_commands_locked();
      requested_mode_ = mode;
      due_.reset();
      position_mode_ = false;
      ++control_generation_;
      stow_gen = control_generation_;
      stow_result_.reset();
      stow_active_ = true;
    } else {
      if (stow_active_ || requested_mode_ == "STOWED") {
        ++control_generation_;
        stow_result_.reset();
        stow_active_ = false;
      }
      requested_mode_ = mode;
      due_ = std::chrono::steady_clock::now() + delay_;
    }
  }
  if (stow_gen) {
    start_stow(*stow_gen);
  }
}
void ArmControlBackend::cancel_mode_request()
{
  std::lock_guard<std::mutex> lock(command_mutex_);
  due_.reset();
  if (stow_active_) {
    ++control_generation_;
    stow_result_.reset();
    stow_active_ = false;
    stop_trajectory_commands_locked();
  }
}
std::optional<bool> ArmControlBackend::take_mode_result()
{
  std::string mode;
  {
    std::lock_guard<std::mutex> lock(command_mutex_);
    if (requested_mode_ == "STOWED") {
      if (!stow_result_) return std::nullopt;
      const bool ok = *stow_result_;
      stow_result_.reset();
      return ok;
    }
    if (!due_ || std::chrono::steady_clock::now() < *due_) return std::nullopt;
    due_.reset();
    mode = requested_mode_;
    if (arm_mode_ == mode) return true;
    arm_mode_ = mode;
    position_mode_ = arm_mode_ == "POSITION";
    ++control_generation_;
    publish_joint_command_locked({}, {{"base_joint", 0.0}, {"shoulder_joint", 0.0}, {"elbow_joint", 0.0},
      {"yaw_joint", 0.0}, {"pitch_joint", 0.0}, {"roll_joint", 0.0}});
  }
  return true;
}
void ArmControlBackend::publish_orientation_lock_state()
{
  std_msgs::msg::Bool message;
  message.data = orientation_locked_;
  orientation_lock_state_publisher_->publish(message);
}
void ArmControlBackend::on_joint_state(const sensor_msgs::msg::JointState & message)
{
  if (message.name.size() != kJointNames.size() || message.name.size() != message.position.size() ||
    (!message.velocity.empty() && message.velocity.size() != message.name.size())) return;
  std::set<std::string> received_names;
  for (size_t i = 0; i < message.name.size(); ++i) {
    if (!kAllJoints.count(message.name[i]) || !received_names.insert(message.name[i]).second ||
      !std::isfinite(message.position[i]) || (!message.velocity.empty() && !std::isfinite(message.velocity[i]))) return;
  }
  std::lock_guard<std::mutex> lock(joints_mutex_);
  const auto received_at = std::chrono::steady_clock::now();
  const double dt = std::chrono::duration<double>(received_at - joint_state_time_).count();
  acceleration_available_ = previous_velocity_available_ && !message.velocity.empty() && dt > 0.0;
  for (size_t i = 0; i < message.name.size(); ++i) {
    positions_[message.name[i]] = message.position[i];
    if (acceleration_available_) {
      accelerations_[message.name[i]] = (message.velocity[i] - velocities_[message.name[i]]) / dt;
    }
    velocities_[message.name[i]] = message.velocity.empty() ? 0.0 : message.velocity[i];
  }
  previous_velocity_available_ = !message.velocity.empty();
  ++joint_state_revision_;
  joint_state_time_ = received_at;
}
void ArmControlBackend::on_control_status(const shared_telemetry_interfaces::msg::ArmControlStatus & status)
{
  std::lock_guard<std::mutex> lock(status_mutex_);
  control_status_ = status;
  status_time_ = std::chrono::steady_clock::now();
}
void ArmControlBackend::publish_joint_command(const std::map<std::string, double> & positions,
  const std::map<std::string, double> & velocities)
{
  std::lock_guard<std::mutex> lock(command_mutex_);
  publish_joint_command_locked(positions, velocities);
}
void ArmControlBackend::publish_joint_command_locked(const std::map<std::string, double> & positions,
  const std::map<std::string, double> & velocities, bool trajectory)
{
  if (final_hold_generation_) {
    const auto now = std::chrono::steady_clock::now();
    std::scoped_lock feedback_lock(status_mutex_, joints_mutex_);
    if (!position_mode_ || *final_hold_generation_ != control_generation_ ||
      now - status_time_ > std::chrono::milliseconds(500) ||
      now - joint_state_time_ > std::chrono::milliseconds(500) ||
      !control_status_.hardware_active || !control_status_.estop_clear ||
      !control_status_.motor_status_safe || !control_status_.feedback_fresh ||
      control_status_.motion_inhibited)
    {
      for (const auto & name : trajectory_joints_) {
        position_commands_.erase(name);
        velocity_commands_[name] = 0.0;
      }
      trajectory_joints_.clear();
      final_hold_generation_.reset();
    }
  }
  for (const auto & [name, position] : positions) {
    position_commands_[name] = position;
    velocity_commands_.erase(name);
    if (trajectory) trajectory_joints_.insert(name);
    else trajectory_joints_.erase(name);
  }
  for (const auto & [name, velocity] : velocities) {
    velocity_commands_[name] = velocity;
    position_commands_.erase(name);
    trajectory_joints_.erase(name);
  }
  if (last_joy_time_ != std::chrono::steady_clock::time_point{} &&
    std::chrono::steady_clock::now() - last_joy_time_ >
    std::chrono::milliseconds(final_hold_generation_ ? 250 : 500))
  {
    for (auto & [name, velocity] : velocity_commands_) velocity = 0.0;
  }

  shared_arm_interfaces::msg::ArmJointCommand message;
  message.trajectory_joint_names.assign(trajectory_joints_.begin(), trajectory_joints_.end());
  for (const auto & [name, position] : position_commands_) {
    message.position_joint_names.push_back(name);
    message.positions.push_back(position);
  }
  for (const auto & [name, velocity] : velocity_commands_) {
    message.velocity_joint_names.push_back(name);
    message.velocities.push_back(velocity);
  }
  joint_command_publisher_->publish(message);
}
bool ArmControlBackend::publish_trajectory_command(const std::map<std::string, double> & positions, uint64_t generation)
{
  std::lock_guard<std::mutex> lock(command_mutex_);
  if (!position_mode_ || generation != control_generation_ || trajectory_cancel_requested_) return false;
  publish_joint_command_locked(positions, {}, true);
  return true;
}
void ArmControlBackend::stop_trajectory_commands_locked()
{
  final_hold_generation_.reset();
  std::map<std::string, double> stopped;
  for (const auto & [name, position] : position_commands_) stopped[name] = 0.0;
  if (!stopped.empty()) publish_joint_command_locked({}, stopped);
}
}  // namespace rover
