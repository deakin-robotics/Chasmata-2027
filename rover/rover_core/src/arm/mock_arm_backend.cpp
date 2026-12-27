#include "mock_arm_backend.hpp"

namespace rover
{
MockArmBackend::MockArmBackend(rclcpp::Node & node, double delay_seconds)
 : node_(node), delay_(std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(delay_seconds)))
{
  for (const auto * name : kJointNames) positions_[name] = 0.0;
  rearm_service_ = node_.create_service<std_srvs::srv::Trigger>("/arm/rearm",
    [this](const std_srvs::srv::Trigger::Request::SharedPtr, std_srvs::srv::Trigger::Response::SharedPtr response) {
      const bool trajectory_active = std::any_of(trajectory_workers_.begin(), trajectory_workers_.end(),
        [](const TrajectoryWorker & worker) { return !worker.finished->load(); });
      response->success = !trajectory_active;
      response->message = trajectory_active ? "Cancel the active trajectory before recovery." : "Simulated arm ready.";
    });
  orientation_publisher_ = node_.create_publisher<std_msgs::msg::UInt8>("/arm/ik/position_mode", rclcpp::QoS(1).reliable().transient_local());
  joint_command_publisher_ = node_.create_publisher<sensor_msgs::msg::JointState>("/arm/driver/joint_commands", 10);
  joint_state_subscription_ = node_.create_subscription<sensor_msgs::msg::JointState>("/arm/telemetry/mission_control/joint_states", 10,
    [this](sensor_msgs::msg::JointState::ConstSharedPtr message) { on_joint_state(*message); });
  subscriptions_.push_back(node_.create_subscription<std_msgs::msg::Bool>("/arm/ik/orientation_lock", 10,
    [this](std_msgs::msg::Bool::SharedPtr message) { orientation_locked_ = message->data; }));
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
  if (message.name.size() != message.position.size()) return;
  std::lock_guard<std::mutex> lock(joints_mutex_);
  for (size_t i = 0; i < message.name.size(); ++i)
    if (positions_.count(message.name[i]) && std::isfinite(message.position[i])) positions_[message.name[i]] = message.position[i];
}
void MockArmBackend::publish_joint_command(const std::map<std::string, double> & positions)
{
  sensor_msgs::msg::JointState message;
  message.header.stamp = node_.get_clock()->now();
  for (const auto & [name, position] : positions) { message.name.push_back(name); message.position.push_back(position); }
  joint_command_publisher_->publish(message);
}
}  // namespace rover
