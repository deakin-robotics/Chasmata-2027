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
#include <chasmata_arm_real_driver/msg/direct_drive.hpp>
#include <chasmata_arm_real_driver/srv/arm_handoff.hpp>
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
      commands->get_publisher_count() > 0;
  }, 2s));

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
    return found != latest.velocity_joint_names.end() &&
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
  executor.remove_node(client);
  executor.remove_node(node);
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
  EXPECT_EQ(client->count_publishers("/arm/direct_drive"), 0u);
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

TEST_F(ArmBackendSelection, RealBackendRejectsRequestsWithoutSimulatorEndpoints)
{
  rclcpp::NodeOptions options;
  options.parameter_overrides({rclcpp::Parameter("arm_backend", "real"),
    rclcpp::Parameter("arm_manual_speed_rpm", std::vector<double>(6, 1.0))});
  auto node = rover::make_rover_node(options);
  auto client = std::make_shared<rclcpp::Node>("arm_backend_test_client");
  auto request = client->create_publisher<std_msgs::msg::String>("/fma/arm/request", 10);
  shared_telemetry_interfaces::msg::FmaState latest;
  bool rejected = false;
  auto sub = client->create_subscription<shared_telemetry_interfaces::msg::FmaState>("/fma/state",
    rclcpp::QoS(1).reliable().transient_local(), [&](const shared_telemetry_interfaces::msg::FmaState & msg) {
      latest = msg;
      if (msg.arm.rejected == "MANUAL") rejected = true;
    });
  auto action = rclcpp_action::create_client<control_msgs::action::FollowJointTrajectory>(client,
    "/arm_controller/follow_joint_trajectory");
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(node); executor.add_node(client);
  auto deadline = std::chrono::steady_clock::now() + 5s;
  std_msgs::msg::String mode; mode.data = "MANUAL";
  while (request->get_subscription_count() == 0 && std::chrono::steady_clock::now() < deadline) {
    executor.spin_some(); std::this_thread::sleep_for(20ms);
  }
  request->publish(mode);
  while (!rejected && std::chrono::steady_clock::now() < deadline) {
    executor.spin_some(); std::this_thread::sleep_for(20ms);
  }
  EXPECT_TRUE(rejected);
  EXPECT_TRUE(latest.arm.confirmed.empty());
  EXPECT_EQ(client->count_publishers("/arm/telemetry/joint_states"), 0u);
  EXPECT_TRUE(action->action_server_is_ready());
  EXPECT_EQ(client->count_publishers("/arm/direct_drive"), 1u);
  executor.remove_node(client); executor.remove_node(node);
}

TEST_F(ArmBackendSelection, ManualRequiresAcknowledgementsAndStopsStaleInput)
{
  using Command = chasmata_arm_real_driver::msg::DirectDrive;
  using Status = shared_telemetry_interfaces::msg::ArmControlStatus;
  rclcpp::NodeOptions options;
  options.parameter_overrides({rclcpp::Parameter("arm_backend", "real"),
    rclcpp::Parameter("arm_manual_speed_rpm", std::vector<double>{1., 2., 3., 4., 5., 6.})});
  auto node = rover::make_rover_node(options);
  auto driver = std::make_shared<rclcpp::Node>("fake_arm_driver");
  auto request = driver->create_publisher<std_msgs::msg::String>("/fma/arm/request", 10);
  auto joy = driver->create_publisher<sensor_msgs::msg::Joy>("/arm/control/joy", 10);
  auto status_pub = driver->create_publisher<Status>("/arm/control/status", 10);
  Status status;
  status.direct_ready = true;
  status.hardware_active = status.estop_clear = status.feedback_fresh = status.motor_status_safe = status.controller_ready = true;
  status.joint_names = {"base_joint", "shoulder_joint", "elbow_joint", "yaw_joint", "pitch_joint", "roll_joint"};
  status.joint_can_ids = {9, 8, 7, 6, 5, 4};
  status.joint_max_velocity_rpm = {10, 10, 10, 10, 10, 10};
  status.direct_request_ids = {0, 0, 0, 0, 0, 0};
  auto handoff = driver->create_service<chasmata_arm_real_driver::srv::ArmHandoff>("/arm/control/handoff",
    [&](const chasmata_arm_real_driver::srv::ArmHandoff::Request::SharedPtr req,
        chasmata_arm_real_driver::srv::ArmHandoff::Response::SharedPtr response) {
      status.control_owner = req->mode;
      std::fill(status.direct_request_ids.begin(), status.direct_request_ids.end(), 0);
      response->success = true;
    });
  std::map<uint32_t, Command> commands;
  auto command_sub = driver->create_subscription<Command>("/arm/direct_drive", 32,
    [&](const Command & cmd) { commands[cmd.id] = cmd; });
  shared_telemetry_interfaces::msg::FmaState latest;
  auto fma_sub = driver->create_subscription<shared_telemetry_interfaces::msg::FmaState>("/fma/state",
    rclcpp::QoS(1).reliable().transient_local(), [&](const shared_telemetry_interfaces::msg::FmaState & state) { latest = state; });
  auto timer = driver->create_wall_timer(20ms, [&] { status_pub->publish(status); });
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(node); executor.add_node(driver);
  const auto spin = [&](std::chrono::milliseconds time) {
    const auto end = std::chrono::steady_clock::now() + time;
    while (std::chrono::steady_clock::now() < end) { executor.spin_some(); std::this_thread::sleep_for(5ms); }
  };
  spin(200ms);
  std_msgs::msg::String mode; mode.data = "MANUAL"; request->publish(mode); spin(300ms);
  EXPECT_EQ(latest.arm.pending, "MANUAL");
  EXPECT_TRUE(latest.arm.confirmed.empty());
  ASSERT_EQ(commands.size(), 6u);
  const auto token = commands.begin()->second.request_id;
  ASSERT_NE(token, 0u);
  for (const auto & entry : commands) EXPECT_DOUBLE_EQ(entry.second.value, 0.0);
  for (size_t i = 0; i < 5; ++i) status.direct_request_ids[i] = token;
  spin(200ms); EXPECT_TRUE(latest.arm.confirmed.empty());
  status.direct_request_ids[5] = token;
  spin(200ms); EXPECT_EQ(latest.arm.confirmed, "MANUAL");
  sensor_msgs::msg::Joy input;
  input.axes = {1, -1, 0, 0, 0.5, 0, 1, -1, 0.25, 0.75};
  input.buttons = std::vector<int32_t>(12, 0);
  joy->publish(input); spin(100ms);
  EXPECT_DOUBLE_EQ(commands[9].value, 1.0);
  EXPECT_DOUBLE_EQ(commands[8].value, -2.0);
  EXPECT_DOUBLE_EQ(commands[7].value, 1.5);
  EXPECT_DOUBLE_EQ(commands[6].value, 4.0);
  EXPECT_DOUBLE_EQ(commands[5].value, -5.0);
  EXPECT_DOUBLE_EQ(commands[4].value, 3.0);
  input.buttons[4] = 1; joy->publish(input); spin(100ms);
  EXPECT_DOUBLE_EQ(commands[7].value, 0.0);
  spin(350ms);
  for (const auto & entry : commands) EXPECT_DOUBLE_EQ(entry.second.value, 0.0);
  mode.data = "POSITION"; request->publish(mode); spin(200ms);
  EXPECT_EQ(latest.arm.pending, "POSITION");
  spin(3100ms);
  EXPECT_EQ(latest.arm.rejected, "POSITION");
  EXPECT_EQ(latest.arm.confirmed, "MANUAL");
  timer.reset(); spin(500ms); EXPECT_TRUE(latest.arm.confirmed.empty());
  executor.remove_node(driver); executor.remove_node(node);
}

TEST_F(ArmBackendSelection, InvalidManualSpeedFails)
{
  rclcpp::NodeOptions options;
  options.parameter_overrides({rclcpp::Parameter("arm_backend", "real"),
    rclcpp::Parameter("arm_manual_speed_rpm", std::vector<double>{1., 1., 0., 1., 1., 1.})});
  EXPECT_THROW(rover::make_rover_node(options), std::invalid_argument);
}
