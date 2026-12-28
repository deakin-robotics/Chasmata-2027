#include "mock_arm_backend.hpp"

namespace rover
{
MockArmBackend::MockArmBackend(rclcpp::Node & node, double delay_seconds)
 : node_(node), delay_(std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(delay_seconds)))
{
  for (const auto * name : kJointNames) { positions_[name] = 0.0; velocities_[name] = 0.0; }
  rearm_service_ = node_.create_service<std_srvs::srv::Trigger>("/arm/rearm",
    [this](const std_srvs::srv::Trigger::Request::SharedPtr, std_srvs::srv::Trigger::Response::SharedPtr response) {
      const bool trajectory_active = std::any_of(trajectory_workers_.begin(), trajectory_workers_.end(),
        [](const TrajectoryWorker & worker) { return !worker.finished->load(); });
      response->success = !trajectory_active;
      response->message = trajectory_active ? "Cancel the active trajectory before recovery." : "Simulated arm ready.";
    });
  orientation_publisher_ = node_.create_publisher<std_msgs::msg::UInt8>("/arm/ik/position_mode", rclcpp::QoS(1).reliable().transient_local());
  joint_command_publisher_ = node_.create_publisher<shared_arm_interfaces::msg::ArmJointCommand>(
    "/arm/driver/joint_commands", rclcpp::QoS(rclcpp::KeepLast(1)).reliable());
  joint_state_subscription_ = node_.create_subscription<sensor_msgs::msg::JointState>("/arm/telemetry/joint_states", 10,
    [this](sensor_msgs::msg::JointState::ConstSharedPtr message) { on_joint_state(*message); });
  status_subscription_ = node_.create_subscription<shared_telemetry_interfaces::msg::ArmControlStatus>(
    "/arm/control/status", rclcpp::QoS(10).reliable(),
    [this](const shared_telemetry_interfaces::msg::ArmControlStatus & status) { on_control_status(status); });
  subscriptions_.push_back(node_.create_subscription<std_msgs::msg::Bool>("/arm/ik/orientation_lock", 10,
    [this](std_msgs::msg::Bool::SharedPtr message) {
      orientation_locked_ = message->data;
      if (orientation_locked_) {
        publish_joint_command({}, {{"yaw_joint", 0.0}, {"pitch_joint", 0.0}, {"roll_joint", 0.0}});
      }
    }));
  trajectory_server_ = rclcpp_action::create_server<FollowJointTrajectory>(&node_, "/arm_controller/follow_joint_trajectory",
    std::bind(&MockArmBackend::handle_goal, this, std::placeholders::_1, std::placeholders::_2),
    std::bind(&MockArmBackend::handle_cancel, this, std::placeholders::_1),
    std::bind(&MockArmBackend::handle_accepted, this, std::placeholders::_1));
  publish_orientation();
}
void MockArmBackend::request_mode(const std::string & mode)
{
  requested_mode_ = mode;
  due_ = std::chrono::steady_clock::now() + delay_;
}
void MockArmBackend::cancel_mode_request() { due_.reset(); }
std::optional<bool> MockArmBackend::take_mode_result()
{
  if (!due_ || std::chrono::steady_clock::now() < *due_) return std::nullopt;
  due_.reset();
  arm_mode_ = requested_mode_;
  publish_joint_command({}, {{"base_joint", 0.0}, {"shoulder_joint", 0.0}, {"elbow_joint", 0.0},
    {"yaw_joint", 0.0}, {"pitch_joint", 0.0}, {"roll_joint", 0.0}});
  return true;
}
void MockArmBackend::publish_orientation()
{
  std_msgs::msg::UInt8 message;
  message.data = orientation_locked_ ? 2 : 1;
  orientation_publisher_->publish(message);
}
void MockArmBackend::on_joint_state(const sensor_msgs::msg::JointState & message)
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
void MockArmBackend::on_control_status(const shared_telemetry_interfaces::msg::ArmControlStatus & status)
{
  std::lock_guard<std::mutex> lock(status_mutex_);
  control_status_ = status;
  status_time_ = std::chrono::steady_clock::now();
}
void MockArmBackend::publish_joint_command(const std::map<std::string, double> & positions,
  const std::map<std::string, double> & velocities)
{
  std::lock_guard<std::mutex> lock(command_mutex_);
  for (const auto & [name, position] : positions) {
    position_commands_[name] = position;
    velocity_commands_.erase(name);
  }
  for (const auto & [name, velocity] : velocities) {
    velocity_commands_[name] = velocity;
    position_commands_.erase(name);
  }
  if (last_joy_time_ != std::chrono::steady_clock::time_point{} &&
    std::chrono::steady_clock::now() - last_joy_time_ > std::chrono::milliseconds(500))
  {
    for (auto & [name, velocity] : velocity_commands_) velocity = 0.0;
  }

  shared_arm_interfaces::msg::ArmJointCommand message;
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
}  // namespace rover
