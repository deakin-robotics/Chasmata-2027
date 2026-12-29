#include <chrono>
#include <thread>
#include <gtest/gtest.h>
#include <rclcpp/rclcpp.hpp>
#include <rclcpp_action/rclcpp_action.hpp>
#include <control_msgs/action/follow_joint_trajectory.hpp>
#include <std_msgs/msg/string.hpp>
#include <std_msgs/msg/bool.hpp>
#include <sensor_msgs/msg/joy.hpp>
#include <shared_arm_interfaces/msg/arm_joint_command.hpp>
#include <shared_telemetry_interfaces/msg/arm_control_status.hpp>
#include <map>
#include <algorithm>
#include <shared_telemetry_interfaces/msg/fma_state.hpp>
#include "rover/rover_node.hpp"
#include <chasmata_arm_mock_driver/chasmata_arm_mock_driver.hpp>

using namespace std::chrono_literals;

class ArmBackendSelection : public ::testing::Test
{
protected:
  static void SetUpTestSuite() { int argc = 0; rclcpp::init(argc, nullptr); }
  static void TearDownTestSuite() { rclcpp::shutdown(); }
};

TEST_F(ArmBackendSelection, MockSelectionCreatesSimulatorEndpoints)
{
  rclcpp::NodeOptions options;
  options.parameter_overrides({rclcpp::Parameter("arm_backend", "mock")});
  auto node = rover::make_rover_node(options);
  auto driver = std::make_shared<chasmata_arm_mock_driver::ArmMockDriver>();
  EXPECT_EQ(driver->count_subscribers("/arm/driver/joint_commands"), 1u);
  auto client = std::make_shared<rclcpp::Node>("mock_backend_test_client");
  auto action = rclcpp_action::create_client<control_msgs::action::FollowJointTrajectory>(client,
    "/arm_controller/follow_joint_trajectory");
  EXPECT_TRUE(action->wait_for_action_server(2s));
  EXPECT_EQ(client->count_publishers("/arm/telemetry/joint_states"), 1u);
}
TEST_F(ArmBackendSelection, MockTrajectoryRunsIndependentlyOfFeedbackAndReportsDriverFailures)
{
  using Trajectory = control_msgs::action::FollowJointTrajectory;
  using Status = shared_telemetry_interfaces::msg::ArmControlStatus;
  rclcpp::NodeOptions options;
  options.parameter_overrides({rclcpp::Parameter("arm_backend", "mock")});
  auto rover_node = rover::make_rover_node(options);
  auto driver = std::make_shared<rclcpp::Node>("mock_trajectory_driver");
  auto client = std::make_shared<rclcpp::Node>("mock_trajectory_client");
  auto mode_pub = client->create_publisher<std_msgs::msg::String>("/fma/arm/request", 10);
  auto joy_pub = client->create_publisher<sensor_msgs::msg::Joy>("/arm/control/joy", 10);
  shared_telemetry_interfaces::msg::FmaState fma;
  auto fma_sub = client->create_subscription<shared_telemetry_interfaces::msg::FmaState>("/fma/state",
    rclcpp::QoS(1).reliable().transient_local(),
    [&](const shared_telemetry_interfaces::msg::FmaState & message) { fma = message; });
  auto state_pub = driver->create_publisher<sensor_msgs::msg::JointState>(
    "/arm/telemetry/joint_states", 10);
  size_t observed_joint_state_count = 0;
  double observed_base_position = 0.0;
  auto state_observer = client->create_subscription<sensor_msgs::msg::JointState>(
    "/arm/telemetry/joint_states", 10, [&](const sensor_msgs::msg::JointState & message) {
      const auto found = std::find(message.name.begin(), message.name.end(), "base_joint");
      if (found == message.name.end()) return;
      observed_base_position = message.position[static_cast<size_t>(found - message.name.begin())];
      ++observed_joint_state_count;
    });
  auto status_pub = driver->create_publisher<Status>("/arm/control/status", rclcpp::QoS(1).reliable().transient_local());
  uint64_t received_status_count = 0;
  bool received_inhibited = false;
  auto status_sub = client->create_subscription<Status>("/arm/control/status", rclcpp::QoS(10).reliable(),
    [&](const Status & message) { ++received_status_count; received_inhibited = message.motion_inhibited; });
  sensor_msgs::msg::JointState actual_state;
  actual_state.name = {"base_joint", "shoulder_joint", "elbow_joint", "yaw_joint", "pitch_joint", "roll_joint"};
  actual_state.position.assign(6, 0.0);
  actual_state.velocity.assign(6, 0.0);
  std::vector<double> published_base_positions;
  size_t trajectory_command_count = 0;
  size_t trajectory_feedback_count = 0;
  bool count_trajectory_commands = false;
  bool force_path_violation = false;
  bool accepting_commands = true;
  bool saw_combined_command = false;
  shared_arm_interfaces::msg::ArmJointCommand latest_command;
  auto commands = driver->create_subscription<shared_arm_interfaces::msg::ArmJointCommand>("/arm/driver/joint_commands", 1,
    [&actual_state, &trajectory_command_count, &count_trajectory_commands, &accepting_commands, &saw_combined_command, &latest_command](const shared_arm_interfaces::msg::ArmJointCommand & command) {
      if (!accepting_commands) return;
      latest_command = command;
      if (count_trajectory_commands && !command.position_joint_names.empty()) ++trajectory_command_count;
      saw_combined_command = saw_combined_command ||
        (!command.position_joint_names.empty() && !command.velocity_joint_names.empty());
      for (size_t i = 0; i < command.position_joint_names.size(); ++i) {
        const auto found = std::find(actual_state.name.begin(), actual_state.name.end(), command.position_joint_names[i]);
        if (found != actual_state.name.end()) actual_state.position[static_cast<size_t>(found - actual_state.name.begin())] = command.positions[i] + 0.005;
      }
    });
  Status status;
  status.hardware_active = status.estop_clear = status.feedback_fresh = status.motor_status_safe = true;
  auto status_timer = driver->create_wall_timer(50ms, [&] { status_pub->publish(status); });
  auto state_timer = driver->create_wall_timer(50ms, [&] {
    auto feedback_state = actual_state;
    if (force_path_violation) feedback_state.position[0] = 1.0;
    published_base_positions.push_back(feedback_state.position[0]);
    if (count_trajectory_commands) ++trajectory_feedback_count;
    state_pub->publish(feedback_state);
  });

  auto action = rclcpp_action::create_client<Trajectory>(client, "/arm_controller/follow_joint_trajectory");
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(rover_node);
  executor.add_node(driver);
  executor.add_node(client);
  const auto spin_until = [&](const auto & predicate, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
      executor.spin_some();
      if (predicate()) return true;
      std::this_thread::sleep_for(5ms);
    }
    return false;
  };
  ASSERT_TRUE(action->wait_for_action_server(2s));
  ASSERT_TRUE(spin_until([&] { return status_pub->get_subscription_count() > 0 && commands->get_publisher_count() > 0; }, 2s));

  std_msgs::msg::String position_mode;
  position_mode.data = "POSITION";
  mode_pub->publish(position_mode);
  ASSERT_TRUE(spin_until([&] { return fma.arm.confirmed == "POSITION"; }, 2s));
  sensor_msgs::msg::Joy joy;
  joy.axes.assign(10, 0.0F);
  joy.axes[6] = 1.0F;
  joy.buttons.assign(5, 0);
  joy_pub->publish(joy);
  ASSERT_TRUE(spin_until([&] {
    const auto found = std::find(latest_command.velocity_joint_names.begin(), latest_command.velocity_joint_names.end(), "yaw_joint");
    return found != latest_command.velocity_joint_names.end() &&
      latest_command.velocities[static_cast<size_t>(found - latest_command.velocity_joint_names.begin())] == 0.5;
  }, 2s));

  Trajectory::Goal goal;
  goal.trajectory.joint_names = {"base_joint", "shoulder_joint", "elbow_joint"};
  trajectory_msgs::msg::JointTrajectoryPoint point;
  point.positions = {0.1, 0.1, 0.1};
  point.time_from_start.sec = 0;
  point.time_from_start.nanosec = 200000000;
  goal.trajectory.points.push_back(point);
  bool feedback_received = false;
  double final_actual_base = 0.0;
  rclcpp_action::Client<Trajectory>::SendGoalOptions goal_options;
  goal_options.feedback_callback = [&](auto, const std::shared_ptr<const Trajectory::Feedback> feedback) {
    if (feedback->joint_names.empty()) return;
    const auto found = std::find(feedback->joint_names.begin(), feedback->joint_names.end(), "base_joint");
    if (found == feedback->joint_names.end()) return;
    const auto index = static_cast<size_t>(found - feedback->joint_names.begin());
    final_actual_base = feedback->actual.positions[index];
    feedback_received = true;
  };
  count_trajectory_commands = true;
  trajectory_command_count = 0;
  trajectory_feedback_count = 0;
  auto accepted = action->async_send_goal(goal, goal_options);
  ASSERT_TRUE(spin_until([&] { return accepted.wait_for(0s) == std::future_status::ready; }, 2s));
  auto handle = accepted.get();
  ASSERT_NE(handle, nullptr);
  auto result = action->async_get_result(handle);
  ASSERT_TRUE(spin_until([&] { return result.wait_for(0s) == std::future_status::ready; }, 2s));
  EXPECT_EQ(result.get().code, rclcpp_action::ResultCode::SUCCEEDED);
  ASSERT_TRUE(feedback_received);
  EXPECT_TRUE(saw_combined_command);
  EXPECT_GE(trajectory_command_count, 8u);
  EXPECT_GT(trajectory_command_count, trajectory_feedback_count);
  EXPECT_TRUE(std::any_of(published_base_positions.begin(), published_base_positions.end(),
    [final_actual_base](double position) { return std::abs(position - final_actual_base) < 1e-9; }));

  control_msgs::msg::JointTolerance acceleration_tolerance;
  acceleration_tolerance.name = "base_joint";
  acceleration_tolerance.acceleration = 0.1;
  goal.path_tolerance.push_back(acceleration_tolerance);
  goal.goal_tolerance.push_back(acceleration_tolerance);
  auto matching_acceleration = action->async_send_goal(goal);
  ASSERT_TRUE(spin_until([&] { return matching_acceleration.wait_for(0s) == std::future_status::ready; }, 2s));
  auto matching_handle = matching_acceleration.get();
  ASSERT_NE(matching_handle, nullptr);
  auto matching_result = action->async_get_result(matching_handle);
  ASSERT_TRUE(spin_until([&] { return matching_result.wait_for(0s) == std::future_status::ready; }, 2s));
  EXPECT_EQ(matching_result.get().code, rclcpp_action::ResultCode::SUCCEEDED);

  goal.trajectory.points[0].accelerations = {1.0, 0.0, 0.0};
  auto acceleration_fault = action->async_send_goal(goal);
  ASSERT_TRUE(spin_until([&] { return acceleration_fault.wait_for(0s) == std::future_status::ready; }, 2s));
  auto acceleration_handle = acceleration_fault.get();
  ASSERT_NE(acceleration_handle, nullptr);
  auto acceleration_result = action->async_get_result(acceleration_handle);
  ASSERT_TRUE(spin_until([&] { return acceleration_result.wait_for(0s) == std::future_status::ready; }, 2s));
  const auto acceleration_failure = acceleration_result.get();
  EXPECT_EQ(acceleration_failure.code, rclcpp_action::ResultCode::ABORTED);
  EXPECT_EQ(acceleration_failure.result->error_code, Trajectory::Result::PATH_TOLERANCE_VIOLATED);
  goal.path_tolerance.clear();
  goal.goal_time_tolerance.nanosec = 100000000;
  auto final_acceleration_fault = action->async_send_goal(goal);
  ASSERT_TRUE(spin_until([&] { return final_acceleration_fault.wait_for(0s) == std::future_status::ready; }, 2s));
  auto final_acceleration_handle = final_acceleration_fault.get();
  ASSERT_NE(final_acceleration_handle, nullptr);
  auto final_acceleration_result = action->async_get_result(final_acceleration_handle);
  ASSERT_TRUE(spin_until([&] { return final_acceleration_result.wait_for(0s) == std::future_status::ready; }, 2s));
  const auto final_acceleration_failure = final_acceleration_result.get();
  EXPECT_EQ(final_acceleration_failure.code, rclcpp_action::ResultCode::ABORTED);
  EXPECT_EQ(final_acceleration_failure.result->error_code, Trajectory::Result::GOAL_TOLERANCE_VIOLATED);
  goal.goal_tolerance.clear();
  goal.trajectory.points[0].accelerations.clear();

  force_path_violation = true;
  auto path_faulted = action->async_send_goal(goal);
  ASSERT_TRUE(spin_until([&] { return path_faulted.wait_for(0s) == std::future_status::ready; }, 2s));
  auto path_faulted_handle = path_faulted.get();
  ASSERT_NE(path_faulted_handle, nullptr);
  auto path_faulted_result = action->async_get_result(path_faulted_handle);
  ASSERT_TRUE(spin_until([&] { return path_faulted_result.wait_for(0s) == std::future_status::ready; }, 2s));
  const auto path_result = path_faulted_result.get();
  EXPECT_EQ(path_result.code, rclcpp_action::ResultCode::ABORTED);
  ASSERT_NE(path_result.result, nullptr);
  EXPECT_EQ(path_result.result->error_code, Trajectory::Result::PATH_TOLERANCE_VIOLATED);
  force_path_violation = false;
  const auto state_count_before_recovery = observed_joint_state_count;
  ASSERT_TRUE(spin_until([&] {
    return observed_joint_state_count > state_count_before_recovery && observed_base_position < 0.2;
  }, 1s));

  status.motion_inhibited = true;
  auto faulted = action->async_send_goal(goal);
  ASSERT_TRUE(spin_until([&] { return faulted.wait_for(0s) == std::future_status::ready; }, 2s));
  auto faulted_handle = faulted.get();
  ASSERT_NE(faulted_handle, nullptr);
  auto faulted_result = action->async_get_result(faulted_handle);
  ASSERT_TRUE(spin_until([&] { return faulted_result.wait_for(0s) == std::future_status::ready; }, 2s));
  const auto fault_result = faulted_result.get();
  EXPECT_EQ(fault_result.code, rclcpp_action::ResultCode::ABORTED);
  ASSERT_NE(fault_result.result, nullptr);
  EXPECT_EQ(fault_result.result->error_code, Trajectory::Result::PATH_TOLERANCE_VIOLATED);

  status.motion_inhibited = false;
  const auto status_count_before_clear = received_status_count;
  ASSERT_TRUE(spin_until([&] {
    return received_status_count > status_count_before_clear && !received_inhibited;
  }, 1s));
  accepting_commands = false;
  actual_state.position.assign(6, 0.0);
  const auto state_count_before_reset = observed_joint_state_count;
  state_pub->publish(actual_state);
  ASSERT_TRUE(spin_until([&] {
    return observed_joint_state_count > state_count_before_reset && std::abs(observed_base_position) < 1e-9;
  }, 1s));
  goal.goal_time_tolerance.nanosec = 100000000;
  auto not_reached = action->async_send_goal(goal);
  ASSERT_TRUE(spin_until([&] { return not_reached.wait_for(0s) == std::future_status::ready; }, 2s));
  auto not_reached_handle = not_reached.get();
  ASSERT_NE(not_reached_handle, nullptr);
  auto not_reached_result = action->async_get_result(not_reached_handle);
  ASSERT_TRUE(spin_until([&] { return not_reached_result.wait_for(0s) == std::future_status::ready; }, 2s));
  const auto goal_result = not_reached_result.get();
  EXPECT_EQ(goal_result.code, rclcpp_action::ResultCode::ABORTED);
  ASSERT_NE(goal_result.result, nullptr);
  EXPECT_EQ(goal_result.result->error_code, Trajectory::Result::GOAL_TOLERANCE_VIOLATED);

  executor.remove_node(client);
  executor.remove_node(driver);
  executor.remove_node(rover_node);
}

TEST_F(ArmBackendSelection, MockManualPublishesVelocitySetpointsAndStopsOnNeutralInput)
{
  using Command = shared_arm_interfaces::msg::ArmJointCommand;
  rclcpp::NodeOptions options;
  options.parameter_overrides({rclcpp::Parameter("arm_backend", "mock")});
  auto node = rover::make_rover_node(options);
  auto client = std::make_shared<rclcpp::Node>("mock_arm_velocity_contract_test");
  auto mode = client->create_publisher<std_msgs::msg::String>("/fma/arm/request", 10);
  auto joy = client->create_publisher<sensor_msgs::msg::Joy>("/arm/control/joy", 10);
  Command latest;
  auto commands = client->create_subscription<Command>("/arm/driver/joint_commands", 1,
    [&](const Command & message) { latest = message; });
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(node);
  executor.add_node(client);
  const auto spin_until = [&](const auto & predicate, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
      executor.spin_some();
      if (predicate()) return true;
      std::this_thread::sleep_for(5ms);
    }
    return predicate();
  };
  ASSERT_TRUE(spin_until([&] { return joy->get_subscription_count() > 0 && commands->get_publisher_count() > 0; }, 2s));
  std_msgs::msg::String request;
  request.data = "MANUAL";
  mode->publish(request);
  ASSERT_TRUE(spin_until([&] { return !latest.velocity_joint_names.empty(); }, 2s));

  sensor_msgs::msg::Joy input;
  input.axes.assign(10, 0.0F);
  input.axes[0] = 1.0F;
  input.buttons.assign(5, 0);
  joy->publish(input);
  ASSERT_TRUE(spin_until([&] {
    const auto found = std::find(latest.velocity_joint_names.begin(), latest.velocity_joint_names.end(), "base_joint");
    return found != latest.velocity_joint_names.end() &&
      latest.velocities[static_cast<size_t>(found - latest.velocity_joint_names.begin())] == 0.5;
  }, 1s));

  input.axes[0] = 0.0F;
  joy->publish(input);
  ASSERT_TRUE(spin_until([&] {
    const auto found = std::find(latest.velocity_joint_names.begin(), latest.velocity_joint_names.end(), "base_joint");
    return found != latest.velocity_joint_names.end() &&
      latest.velocities[static_cast<size_t>(found - latest.velocity_joint_names.begin())] == 0.0;
  }, 1s));
  executor.remove_node(client);
  executor.remove_node(node);
}

TEST_F(ArmBackendSelection, MockLockedPositionIgnoresJoyAfterStoppingWrist)
{
  using Command = shared_arm_interfaces::msg::ArmJointCommand;
  rclcpp::NodeOptions options;
  options.parameter_overrides({rclcpp::Parameter("arm_backend", "mock")});
  auto node = rover::make_rover_node(options);
  auto client = std::make_shared<rclcpp::Node>("mock_locked_arm_joy_test");
  auto mode = client->create_publisher<std_msgs::msg::String>("/fma/arm/request", 10);
  auto joy = client->create_publisher<sensor_msgs::msg::Joy>("/arm/control/joy", 10);
  auto orientation_lock = client->create_publisher<std_msgs::msg::Bool>("/arm/ik/orientation_lock", 10);
  bool latest_orientation_lock_state = true;
  auto orientation_lock_state = client->create_subscription<std_msgs::msg::Bool>(
    "/arm/ik/orientation_lock/state", rclcpp::QoS(1).reliable().transient_local(),
    [&](const std_msgs::msg::Bool & message) { latest_orientation_lock_state = message.data; });
  shared_telemetry_interfaces::msg::FmaState fma;
  auto fma_sub = client->create_subscription<shared_telemetry_interfaces::msg::FmaState>("/fma/state",
    rclcpp::QoS(1).reliable().transient_local(),
    [&](const shared_telemetry_interfaces::msg::FmaState & message) { fma = message; });
  Command latest;
  size_t command_count = 0;
  auto commands = client->create_subscription<Command>("/arm/driver/joint_commands", 10,
    [&](const Command & message) { latest = message; ++command_count; });
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(node);
  executor.add_node(client);
  const auto spin_until = [&](const auto & predicate, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
      executor.spin_some();
      if (predicate()) return true;
      std::this_thread::sleep_for(5ms);
    }
    return predicate();
  };
  ASSERT_TRUE(spin_until([&] {
    return joy->get_subscription_count() > 0 && orientation_lock->get_subscription_count() > 0 &&
      commands->get_publisher_count() > 0 && orientation_lock_state->get_publisher_count() > 0;
  }, 2s));
  ASSERT_TRUE(spin_until([&] { return !latest_orientation_lock_state; }, 1s));

  std_msgs::msg::String request;
  request.data = "POSITION";
  mode->publish(request);
  ASSERT_TRUE(spin_until([&] { return fma.arm.confirmed == "POSITION"; }, 2s));
  sensor_msgs::msg::Joy input;
  input.axes.assign(10, 0.0F);
  input.axes[6] = 1.0F;
  input.buttons.assign(5, 0);
  joy->publish(input);
  ASSERT_TRUE(spin_until([&] {
    const auto found = std::find(latest.velocity_joint_names.begin(), latest.velocity_joint_names.end(), "yaw_joint");
    return found != latest.velocity_joint_names.end() &&
      latest.velocities[static_cast<size_t>(found - latest.velocity_joint_names.begin())] == 0.5;
  }, 1s));

  std_msgs::msg::Bool locked;
  locked.data = true;
  orientation_lock->publish(locked);
  ASSERT_TRUE(spin_until([&] {
    const auto found = std::find(latest.velocity_joint_names.begin(), latest.velocity_joint_names.end(), "yaw_joint");
    return latest_orientation_lock_state && found != latest.velocity_joint_names.end() &&
      latest.velocities[static_cast<size_t>(found - latest.velocity_joint_names.begin())] == 0.0;
  }, 1s));
  const auto commands_after_lock_stop = command_count;
  for (int i = 0; i < 5; ++i) joy->publish(input);
  const auto settle_deadline = std::chrono::steady_clock::now() + 100ms;
  while (std::chrono::steady_clock::now() < settle_deadline) {
    executor.spin_some();
    std::this_thread::sleep_for(5ms);
  }
  EXPECT_EQ(command_count, commands_after_lock_stop);
  locked.data = false;
  orientation_lock->publish(locked);
  ASSERT_TRUE(spin_until([&] { return !latest_orientation_lock_state; }, 1s));
  executor.remove_node(client);
  executor.remove_node(node);
}

TEST_F(ArmBackendSelection, MockDriverGatesModesAndStopsCanceledTrajectories)
{
  using Trajectory = control_msgs::action::FollowJointTrajectory;
  using Command = shared_arm_interfaces::msg::ArmJointCommand;
  rclcpp::NodeOptions options;
  options.parameter_overrides({rclcpp::Parameter("arm_backend", "mock"), rclcpp::Parameter("mode_ack_delay_ms", 0.0)});
  auto node = rover::make_rover_node(options);
  auto driver = std::make_shared<chasmata_arm_mock_driver::ArmMockDriver>();
  auto client = std::make_shared<rclcpp::Node>("mock_trajectory_lifecycle_test");
  auto mode = client->create_publisher<std_msgs::msg::String>("/fma/arm/request", 10);
  auto joy = client->create_publisher<sensor_msgs::msg::Joy>("/arm/control/joy", 10);
  auto lock_pub = client->create_publisher<std_msgs::msg::Bool>("/arm/ik/orientation_lock", 10);
  shared_telemetry_interfaces::msg::FmaState fma;
  auto fma_sub = client->create_subscription<shared_telemetry_interfaces::msg::FmaState>(
    "/fma/state", rclcpp::QoS(1).reliable().transient_local(),
    [&](const shared_telemetry_interfaces::msg::FmaState & message) { fma = message; });
  Command latest;
  auto command_sub = client->create_subscription<Command>("/arm/driver/joint_commands", 10,
    [&](const Command & message) { latest = message; });
  auto action = rclcpp_action::create_client<Trajectory>(client, "/arm_controller/follow_joint_trajectory");
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(node); executor.add_node(driver); executor.add_node(client);
  const auto wait = [&](const auto & predicate, std::chrono::milliseconds timeout = 3s) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
      executor.spin_some();
      if (predicate()) return true;
      std::this_thread::sleep_for(5ms);
    }
    return false;
  };
  ASSERT_TRUE(action->wait_for_action_server(2s));
  ASSERT_TRUE(wait([&] { return mode->get_subscription_count() && command_sub->get_publisher_count(); }));
  Trajectory::Goal goal;
  goal.trajectory.joint_names = {"base_joint", "shoulder_joint", "elbow_joint"};
  trajectory_msgs::msg::JointTrajectoryPoint point;
  point.positions = {0.2, 0.2, 0.2}; point.time_from_start.sec = 3;
  goal.trajectory.points.push_back(point);
  auto rejected = action->async_send_goal(goal);
  ASSERT_TRUE(wait([&] { return rejected.wait_for(0s) == std::future_status::ready; }));
  EXPECT_EQ(rejected.get(), nullptr);
  std_msgs::msg::String request; request.data = "POSITION"; mode->publish(request);
  ASSERT_TRUE(wait([&] { return fma.arm.confirmed == "POSITION"; }));
  auto pending = action->async_send_goal(goal);
  ASSERT_TRUE(wait([&] { return pending.wait_for(0s) == std::future_status::ready; }));
  auto handle = pending.get(); ASSERT_NE(handle, nullptr);
  ASSERT_TRUE(wait([&] { return !latest.position_joint_names.empty(); }));
  auto cancel = action->async_cancel_goal(handle);
  auto result = action->async_get_result(handle);
  ASSERT_TRUE(wait([&] { return cancel.wait_for(0s) == std::future_status::ready && result.wait_for(0s) == std::future_status::ready; }));
  EXPECT_EQ(result.get().code, rclcpp_action::ResultCode::CANCELED);
  sensor_msgs::msg::Joy input; input.axes.assign(10, 0.0F); input.buttons.assign(5, 0); input.axes[6] = 0.5F;
  for (int i = 0; i < 10; ++i) { joy->publish(input); executor.spin_some(); std::this_thread::sleep_for(15ms); }
  EXPECT_TRUE(latest.position_joint_names.empty());
  auto running = action->async_send_goal(goal);
  ASSERT_TRUE(wait([&] { return running.wait_for(0s) == std::future_status::ready; }));
  auto running_handle = running.get(); ASSERT_NE(running_handle, nullptr);
  ASSERT_TRUE(wait([&] { return !latest.position_joint_names.empty(); }));
  auto interrupted = action->async_get_result(running_handle);
  request.data = "MANUAL"; mode->publish(request);
  ASSERT_TRUE(wait([&] { return fma.arm.confirmed == "MANUAL" && interrupted.wait_for(0s) == std::future_status::ready; }));
  EXPECT_EQ(interrupted.get().code, rclcpp_action::ResultCode::ABORTED);
  EXPECT_TRUE(latest.position_joint_names.empty());
  auto manual_goal = action->async_send_goal(goal);
  ASSERT_TRUE(wait([&] { return manual_goal.wait_for(0s) == std::future_status::ready; }));
  EXPECT_EQ(manual_goal.get(), nullptr);
  input.axes[6] = 0.0F; joy->publish(input);
  request.data = "POSITION"; mode->publish(request);
  ASSERT_TRUE(wait([&] { return fma.arm.confirmed == "POSITION"; }));
  std_msgs::msg::Bool locked; locked.data = true; lock_pub->publish(locked);
  const auto settle = std::chrono::steady_clock::now() + 250ms;
  while (std::chrono::steady_clock::now() < settle) { executor.spin_some(); std::this_thread::sleep_for(5ms); }
  goal.trajectory.joint_names = {"base_joint", "shoulder_joint", "elbow_joint", "yaw_joint", "pitch_joint", "roll_joint"};
  goal.trajectory.points[0].positions.assign(6, 0.0);
  goal.trajectory.points[0].time_from_start.sec = 1;
  for (int i = 0; i < 2; ++i) {
    auto sent = action->async_send_goal(goal);
    ASSERT_TRUE(wait([&] { return sent.wait_for(0s) == std::future_status::ready; }));
    auto locked_handle = sent.get(); ASSERT_NE(locked_handle, nullptr);
    auto locked_result = action->async_get_result(locked_handle);
    ASSERT_TRUE(wait([&] { return locked_result.wait_for(0s) == std::future_status::ready; }, 6s));
    EXPECT_EQ(locked_result.get().code, rclcpp_action::ResultCode::SUCCEEDED);
    const auto idle = std::chrono::steady_clock::now() + 700ms;
    while (std::chrono::steady_clock::now() < idle) { executor.spin_some(); std::this_thread::sleep_for(5ms); }
  }
  executor.remove_node(client); executor.remove_node(driver); executor.remove_node(node);
}

TEST_F(ArmBackendSelection, InvalidSelectionFails)
{
  rclcpp::NodeOptions options;
  options.parameter_overrides({rclcpp::Parameter("arm_backend", "invalid")});
  EXPECT_THROW(rover::make_rover_node(options), std::invalid_argument);
}

TEST_F(ArmBackendSelection, DisabledRejectsModesWithoutArmEndpoints)
{
  rclcpp::NodeOptions options;
  options.parameter_overrides({rclcpp::Parameter("arm_backend", "disabled")});
  auto node = rover::make_rover_node(options);
  auto client = std::make_shared<rclcpp::Node>("disabled_arm_test_client");
  auto request = client->create_publisher<std_msgs::msg::String>("/fma/arm/request", 10);
  shared_telemetry_interfaces::msg::FmaState latest;
  auto sub = client->create_subscription<shared_telemetry_interfaces::msg::FmaState>("/fma/state",
    rclcpp::QoS(1).reliable().transient_local(), [&](const shared_telemetry_interfaces::msg::FmaState & msg) { latest = msg; });
  auto action = rclcpp_action::create_client<control_msgs::action::FollowJointTrajectory>(client,
    "/arm_controller/follow_joint_trajectory");
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(node); executor.add_node(client);
  const auto wait = [&](const auto & condition) {
    const auto end = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < end) {
      executor.spin_some(); if (condition()) return true; std::this_thread::sleep_for(10ms);
    }
    return false;
  };
  ASSERT_TRUE(wait([&] { return request->get_subscription_count() > 0; }));
  for (const auto * mode : {"MANUAL", "POSITION"}) {
    std_msgs::msg::String message; message.data = mode; request->publish(message);
    ASSERT_TRUE(wait([&] { return latest.arm.rejected == mode; }));
    EXPECT_TRUE(latest.arm.confirmed.empty());
  }
  EXPECT_EQ(client->count_publishers("/arm/telemetry/joint_states"), 0u);
  EXPECT_EQ(client->count_publishers("/arm/driver/joint_commands"), 0u);
  EXPECT_FALSE(action->action_server_is_ready());
  executor.remove_node(client); executor.remove_node(node);
}

TEST_F(ArmBackendSelection, DisabledDriveRejectsModesAndDoesNotPublishWheelCommands)
{
  rclcpp::NodeOptions options;
  options.parameter_overrides({rclcpp::Parameter("drive_backend", "disabled"),
    rclcpp::Parameter("arm_backend", "disabled")});
  auto node = rover::make_rover_node(options);
  auto client = std::make_shared<rclcpp::Node>("disabled_drive_test_client");
  auto request = client->create_publisher<std_msgs::msg::String>("/fma/drive/request", 10);
  auto joy = client->create_publisher<sensor_msgs::msg::Joy>("/drivetrain/control/joy", 10);
  shared_telemetry_interfaces::msg::FmaState latest;
  auto sub = client->create_subscription<shared_telemetry_interfaces::msg::FmaState>("/fma/state",
    rclcpp::QoS(1).reliable().transient_local(), [&](const shared_telemetry_interfaces::msg::FmaState & msg) { latest = msg; });
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(node); executor.add_node(client);
  const auto wait = [&](const auto & condition) {
    const auto end = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < end) {
      executor.spin_some(); if (condition()) return true; std::this_thread::sleep_for(10ms);
    }
    return false;
  };
  ASSERT_TRUE(wait([&] { return request->get_subscription_count() > 0 && joy->get_subscription_count() > 0; }));
  for (const auto * mode : {"MANUAL", "VELOCITY", "MANAGED"}) {
    std_msgs::msg::String message; message.data = mode; request->publish(message);
    ASSERT_TRUE(wait([&] { return latest.drive.rejected == mode; }));
    EXPECT_TRUE(latest.drive.confirmed.empty());
  }
  sensor_msgs::msg::Joy input; input.axes = std::vector<float>(6, 1.0); input.buttons = std::vector<int32_t>(4, 0);
  joy->publish(input);
  std::this_thread::sleep_for(100ms); executor.spin_some();
  EXPECT_EQ(client->count_publishers("/drivetrain/driver/direct/wheel_speeds"), 0u);
  EXPECT_EQ(client->count_publishers("/drivetrain/driver/diff_drive_controller/cmd_vel"), 0u);
  executor.remove_node(client); executor.remove_node(node);
}

TEST_F(ArmBackendSelection, InvalidDriveSelectionFails)
{
  rclcpp::NodeOptions options;
  options.parameter_overrides({rclcpp::Parameter("drive_backend", "invalid")});
  EXPECT_THROW(rover::make_rover_node(options), std::invalid_argument);
}
