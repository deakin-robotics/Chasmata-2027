#include <chrono>
#include <cmath>
#include <thread>
#include <gtest/gtest.h>
#include <rclcpp/executors/single_threaded_executor.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <shared_arm_interfaces/msg/arm_joint_command.hpp>
#include <shared_telemetry_interfaces/msg/arm_control_status.hpp>
#include <rover_arm_interfaces/msg/arm_command.hpp>
#include <rover_arm_interfaces/msg/arm_telemetry.hpp>
#include <chasmata_arm_mock_driver/srv/set_fault.hpp>
#include <std_msgs/msg/bool.hpp>
#include "chasmata_arm_mock_driver/chasmata_arm_mock_driver.hpp"

TEST(ArmMockDriver, AppliesCombinedPositionAndVelocityCommandsWithLimits)
{
  if (!rclcpp::ok()) rclcpp::init(0, nullptr);
  auto driver = std::make_shared<chasmata_arm_mock_driver::ArmMockDriver>();
  auto client = std::make_shared<rclcpp::Node>("chasmata_arm_mock_driver_test_client");
  sensor_msgs::msg::JointState latest;
  auto sub = client->create_subscription<sensor_msgs::msg::JointState>("/arm/telemetry/joint_states", 10,
    [&](sensor_msgs::msg::JointState::ConstSharedPtr msg) { latest = *msg; });
  auto pub = client->create_publisher<shared_arm_interfaces::msg::ArmJointCommand>("/arm/driver/joint_commands", 1);
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(driver); executor.add_node(client);
  shared_arm_interfaces::msg::ArmJointCommand command;
  command.position_joint_names = {"base_joint"}; command.positions = {9.0};
  command.velocity_joint_names = {"yaw_joint"}; command.velocities = {2.0};
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (pub->get_subscription_count() == 0 && std::chrono::steady_clock::now() < deadline) { executor.spin_some(); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
  pub->publish(command);
  while ((latest.name.empty() || latest.position[0] <= 0.0 || latest.position[3] <= 0.0) &&
    std::chrono::steady_clock::now() < deadline) { executor.spin_some(); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
  ASSERT_FALSE(latest.name.empty());
  EXPECT_GT(latest.position[0], 0.0);
  EXPECT_LT(latest.position[0], 3.2288);
  EXPECT_GT(latest.position[3], 0.0);
  EXPECT_LE(latest.position[3], 1.0);
  EXPECT_EQ(latest.name.size(), 6u);
  ASSERT_EQ(latest.velocity.size(), 6u);
  EXPECT_NEAR(latest.velocity[0], 1.0, 0.1);
  EXPECT_NEAR(latest.velocity[3], 1.0, 0.1);
  for (std::size_t i = 1; i < latest.velocity.size(); ++i) {
    if (i != 3) EXPECT_DOUBLE_EQ(latest.velocity[i], 0.0);
  }
  const auto arrive_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (latest.position[0] != 3.2288 && std::chrono::steady_clock::now() < arrive_deadline) {
    executor.spin_some(); std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_DOUBLE_EQ(latest.position[0], 3.2288);
  executor.remove_node(client); executor.remove_node(driver);
}

TEST(ArmMockDriver, VelocitySetpointsHoldSpeedStopOnZeroAndExpireWhenStale)
{
  if (!rclcpp::ok()) rclcpp::init(0, nullptr);
  auto driver = std::make_shared<chasmata_arm_mock_driver::ArmMockDriver>();
  auto client = std::make_shared<rclcpp::Node>("chasmata_arm_mock_driver_velocity_test_client");
  sensor_msgs::msg::JointState latest;
  auto sub = client->create_subscription<sensor_msgs::msg::JointState>("/arm/telemetry/joint_states", 10,
    [&](sensor_msgs::msg::JointState::ConstSharedPtr msg) { latest = *msg; });
  rover_arm_interfaces::msg::ArmTelemetry latest_telemetry;
  auto telemetry_sub = client->create_subscription<rover_arm_interfaces::msg::ArmTelemetry>("/arm/telemetry/gui", 10,
    [&](const rover_arm_interfaces::msg::ArmTelemetry & msg) { latest_telemetry = msg; });
  auto high_rate_pub = client->create_publisher<std_msgs::msg::Bool>("/arm/driver/high_rate_enabled", 10);
  auto pub = client->create_publisher<shared_arm_interfaces::msg::ArmJointCommand>("/arm/driver/joint_commands", 1);
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(driver);
  executor.add_node(client);
  const auto spin_for = [&](std::chrono::milliseconds duration) {
    const auto deadline = std::chrono::steady_clock::now() + duration;
    while (std::chrono::steady_clock::now() < deadline) {
      executor.spin_some();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  };
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (pub->get_subscription_count() == 0 && std::chrono::steady_clock::now() < deadline) {
    executor.spin_some(); std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_GT(pub->get_subscription_count(), 0u);
  std_msgs::msg::Bool enabled;
  enabled.data = true;
  high_rate_pub->publish(enabled);

  shared_arm_interfaces::msg::ArmJointCommand command;
  command.velocity_joint_names = {"base_joint"};
  command.velocities = {0.5};
  const auto start = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(250)) {
    pub->publish(command);
    spin_for(std::chrono::milliseconds(20));
  }
  ASSERT_EQ(latest.position.size(), 6u);
  EXPECT_GT(latest.position[0], 0.08);
  EXPECT_LT(latest.position[0], 0.25);
  ASSERT_EQ(latest_telemetry.direct_commands.size(), 6u);
  EXPECT_TRUE(latest_telemetry.direct_commands_valid);
  EXPECT_EQ(latest_telemetry.direct_commands[0].mode, rover_arm_interfaces::msg::ArmCommand::SPEED);
  EXPECT_NEAR(latest_telemetry.direct_commands[0].value, 0.5 * 60.0 / (2.0 * std::acos(-1.0)), 1e-6);

  command.velocities = {0.0};
  pub->publish(command);
  spin_for(std::chrono::milliseconds(250));
  const double stopped_position = latest.position[0];
  spin_for(std::chrono::milliseconds(250));
  EXPECT_NEAR(latest.position[0], stopped_position, 1e-9);

  command.velocities = {0.5};
  pub->publish(command);
  spin_for(std::chrono::milliseconds(800));
  const double expired_position = latest.position[0];
  EXPECT_GT(expired_position, stopped_position);
  spin_for(std::chrono::milliseconds(300));
  EXPECT_NEAR(latest.position[0], expired_position, 1e-9);
  executor.remove_node(client);
  executor.remove_node(driver);
}

TEST(ArmMockDriver, RejectsMalformedAndCrossModeDuplicateJointEntries)
{
  if (!rclcpp::ok()) rclcpp::init(0, nullptr);
  auto driver = std::make_shared<chasmata_arm_mock_driver::ArmMockDriver>();
  auto client = std::make_shared<rclcpp::Node>("chasmata_arm_mock_driver_validation_test_client");
  sensor_msgs::msg::JointState latest;
  auto sub = client->create_subscription<sensor_msgs::msg::JointState>("/arm/telemetry/joint_states", 10,
    [&](sensor_msgs::msg::JointState::ConstSharedPtr msg) { latest = *msg; });
  auto pub = client->create_publisher<shared_arm_interfaces::msg::ArmJointCommand>("/arm/driver/joint_commands", 1);
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(driver);
  executor.add_node(client);
  const auto spin_until = [&](const auto & predicate, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
      executor.spin_some();
      if (predicate()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return predicate();
  };
  ASSERT_TRUE(spin_until([&] { return pub->get_subscription_count() > 0 && latest.position.size() == 6; }, std::chrono::seconds(2)));
  shared_arm_interfaces::msg::ArmJointCommand malformed;
  malformed.position_joint_names = {"base_joint"};
  malformed.positions = {0.5, 0.6};
  pub->publish(malformed);
  malformed = shared_arm_interfaces::msg::ArmJointCommand{};
  malformed.position_joint_names = {"base_joint"};
  malformed.positions = {0.5};
  malformed.velocity_joint_names = {"base_joint"};
  malformed.velocities = {0.25};
  pub->publish(malformed);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  executor.spin_some();
  EXPECT_DOUBLE_EQ(latest.position[0], 0.0);
  executor.remove_node(client);
  executor.remove_node(driver);
}

TEST(ArmMockDriver, FaultRejectsCommandsAndPublishesInhibitedStatus)
{
  if (!rclcpp::ok()) rclcpp::init(0, nullptr);
  auto driver = std::make_shared<chasmata_arm_mock_driver::ArmMockDriver>();
  auto client = std::make_shared<rclcpp::Node>("chasmata_arm_mock_driver_fault_test_client");
  sensor_msgs::msg::JointState latest;
  shared_telemetry_interfaces::msg::ArmControlStatus status;
  auto state_sub = client->create_subscription<sensor_msgs::msg::JointState>(
    "/arm/telemetry/joint_states", 10,
    [&](sensor_msgs::msg::JointState::ConstSharedPtr msg) { latest = *msg; });
  auto status_sub = client->create_subscription<shared_telemetry_interfaces::msg::ArmControlStatus>(
    "/arm/control/status", rclcpp::QoS(10).reliable(),
    [&](const shared_telemetry_interfaces::msg::ArmControlStatus & msg) { status = msg; });
  auto command_pub = client->create_publisher<shared_arm_interfaces::msg::ArmJointCommand>("/arm/driver/joint_commands", 1);
  auto fault_client = client->create_client<chasmata_arm_mock_driver::srv::SetFault>("/mock/arm/set_fault");
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(driver);
  executor.add_node(client);
  const auto spin_until = [&](const auto & predicate, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
      executor.spin_some();
      if (predicate()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  };
  ASSERT_TRUE(spin_until([&] {
    return command_pub->get_subscription_count() > 0 && fault_client->service_is_ready();
  }, std::chrono::seconds(2)));

  shared_arm_interfaces::msg::ArmJointCommand command;
  command.position_joint_names = {"base_joint"};
  command.positions = {0.5};
  command_pub->publish(command);
  ASSERT_TRUE(spin_until([&] { return latest.position.size() == 6 && latest.position[0] == 0.5; }, std::chrono::seconds(2)));

  auto request = std::make_shared<chasmata_arm_mock_driver::srv::SetFault::Request>();
  request->motor_id = 1;
  request->fault_bits = 1;
  auto fault_future = fault_client->async_send_request(request);
  ASSERT_TRUE(spin_until([&] { return fault_future.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }, std::chrono::seconds(2)));
  EXPECT_TRUE(fault_future.get()->success);
  ASSERT_TRUE(spin_until([&] { return status.motion_inhibited; }, std::chrono::seconds(1)));

  command.positions = {1.0};
  command_pub->publish(command);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  executor.spin_some();
  ASSERT_EQ(latest.position.size(), 6u);
  EXPECT_DOUBLE_EQ(latest.position[0], 0.5);

  request = std::make_shared<chasmata_arm_mock_driver::srv::SetFault::Request>();
  request->motor_id = 1;
  request->fault_bits = 0;
  auto clear_future = fault_client->async_send_request(request);
  ASSERT_TRUE(spin_until([&] { return clear_future.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }, std::chrono::seconds(2)));
  EXPECT_TRUE(clear_future.get()->success);
  ASSERT_TRUE(spin_until([&] { return !status.motion_inhibited && status.motor_status_safe; }, std::chrono::seconds(1)));

  executor.remove_node(client);
  executor.remove_node(driver);
}
