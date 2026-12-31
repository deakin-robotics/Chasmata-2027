#pragma once

#include "../rover/rover_node_impl.hpp"
#include "rover/arm_backend.hpp"
#include <std_msgs/msg/bool.hpp>
#include <shared_arm_interfaces/msg/arm_joint_command.hpp>
#include <shared_telemetry_interfaces/msg/arm_control_status.hpp>

namespace rover
{
using FollowJointTrajectory = control_msgs::action::FollowJointTrajectory;
using GoalHandleTrajectory = rclcpp_action::ServerGoalHandle<FollowJointTrajectory>;
inline constexpr std::array<const char *, 6> kJointNames{
  "base_joint", "shoulder_joint", "elbow_joint", "yaw_joint", "pitch_joint", "roll_joint"};
inline const std::set<std::string> kProximal{"base_joint", "shoulder_joint", "elbow_joint"};
inline const std::set<std::string> kAllJoints(kJointNames.begin(), kJointNames.end());
inline const std::map<std::string, std::pair<double, double>> kJointLimits{
  {"base_joint", {-3.228859116, 3.228859116}}, {"shoulder_joint", {-0.087266463, 3.228859116}},
  {"elbow_joint", {-0.087266463, 4.799655442}}, {"yaw_joint", {-1.658062789, 3.228859116}},
  {"pitch_joint", {-0.087266463, 3.752457891}}, {"roll_joint", {-3.228859116, 3.228859116}}};

class ArmControlBackend : public ArmBackend
{
public:
  explicit ArmControlBackend(rclcpp::Node & node, double delay_seconds = 0.0);
  ~ArmControlBackend() override;
  void request_mode(const std::string & mode) override;
  void cancel_mode_request() override;
  std::optional<bool> take_mode_result() override;
  void tick() override { publish_orientation_lock_state(); }
  void on_joy(const sensor_msgs::msg::Joy & message) override;
private:
  void on_joint_state(const sensor_msgs::msg::JointState & message);
  void on_control_status(const shared_telemetry_interfaces::msg::ArmControlStatus & status);
  rclcpp_action::GoalResponse handle_goal(const rclcpp_action::GoalUUID &, std::shared_ptr<const FollowJointTrajectory::Goal> goal);
  rclcpp_action::CancelResponse handle_cancel(const std::shared_ptr<GoalHandleTrajectory>);
  void handle_accepted(const std::shared_ptr<GoalHandleTrajectory> goal_handle);
  void abort(const std::shared_ptr<GoalHandleTrajectory> & goal_handle, int32_t code, const std::string & message);
  void execute_trajectory(const std::shared_ptr<GoalHandleTrajectory> & goal_handle);
  void publish_joint_command(const std::map<std::string, double> & positions,
    const std::map<std::string, double> & velocities = {});
  void publish_joint_command_locked(const std::map<std::string, double> & positions,
    const std::map<std::string, double> & velocities, bool trajectory = false);
  bool publish_trajectory_command(const std::map<std::string, double> & positions, uint64_t generation);
  void stop_trajectory_commands_locked();
  void start_stow(uint64_t generation);
  void execute_stow(uint64_t generation);
  void join_stow_worker();
  void publish_orientation_lock_state();
  std::mutex joints_mutex_;
  std::map<std::string, double> positions_;
  std::map<std::string, double> velocities_;
  std::map<std::string, double> accelerations_;
  bool acceleration_available_{false};
  bool previous_velocity_available_{false};
  uint64_t joint_state_revision_{0};
  std::chrono::steady_clock::time_point joint_state_time_{};
  std::mutex status_mutex_;
  shared_telemetry_interfaces::msg::ArmControlStatus control_status_;
  std::chrono::steady_clock::time_point status_time_{};
  std::mutex command_mutex_;
  std::map<std::string, double> position_commands_, velocity_commands_;
  std::set<std::string> trajectory_joints_;
  std::optional<uint64_t> final_hold_generation_;
  rclcpp::TimerBase::SharedPtr final_hold_timer_;
  bool position_mode_{false};
  bool trajectory_reserved_{false};
  bool trajectory_cancel_requested_{false};
  uint64_t control_generation_{0};
  uint64_t trajectory_generation_{0};
  std::chrono::steady_clock::time_point last_joy_time_{};
  std::mutex trajectory_mutex_;
  struct TrajectoryWorker { std::thread thread; std::shared_ptr<std::atomic<bool>> finished; };
  std::vector<TrajectoryWorker> trajectory_workers_;
  std::thread stow_worker_;
  std::optional<bool> stow_result_;
  bool stow_active_{false};
  std::atomic<bool> stopping_{false};
  rclcpp::Node & node_;
  double trajectory_speed_scale_;
  std::array<double, 6> manual_speeds_{};
  std::map<std::string, double> stow_positions_;
  std::vector<std::string> stow_joint_order_;
  double stow_shoulder_clearance_rad_{1.5707963267948966};
  std::chrono::steady_clock::duration delay_;
  std::optional<std::chrono::steady_clock::time_point> due_;
  std::string requested_mode_, arm_mode_;
  std::atomic<bool> orientation_locked_{false};
  rclcpp::Publisher<shared_arm_interfaces::msg::ArmJointCommand>::SharedPtr joint_command_publisher_;
  rclcpp::Subscription<sensor_msgs::msg::JointState>::SharedPtr joint_state_subscription_;
  rclcpp::Subscription<shared_telemetry_interfaces::msg::ArmControlStatus>::SharedPtr status_subscription_;
  rclcpp::Publisher<std_msgs::msg::Bool>::SharedPtr orientation_lock_state_publisher_;
  std::vector<rclcpp::SubscriptionBase::SharedPtr> subscriptions_;
  rclcpp_action::Server<FollowJointTrajectory>::SharedPtr trajectory_server_;
};

// Backend selection changes the actuator driver, not Rover's arm behavior.
using MockArmBackend = ArmControlBackend;
using RealArmBackend = ArmControlBackend;
}  // namespace rover
