#include <chrono>
#include <thread>
#include <gtest/gtest.h>
#include <rclcpp/executors/single_threaded_executor.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <shared_telemetry_interfaces/msg/arm_control_status.hpp>
#include <rover_arm_mock_driver/srv/set_fault.hpp>
#include "rover_arm_mock_driver/rover_arm_mock_driver.hpp"

TEST(ArmMockDriver, ClampsCommandsAndReportsJointState)
{
  if (!rclcpp::ok()) rclcpp::init(0, nullptr);
  auto driver = std::make_shared<rover_arm_mock_driver::ArmMockDriver>();
  auto client = std::make_shared<rclcpp::Node>("rover_arm_mock_driver_test_client");
  sensor_msgs::msg::JointState latest;
  auto sub = client->create_subscription<sensor_msgs::msg::JointState>("/arm/telemetry/joint_states", 10,
    [&](sensor_msgs::msg::JointState::ConstSharedPtr msg) { latest = *msg; });
  auto pub = client->create_publisher<sensor_msgs::msg::JointState>("/arm/driver/joint_commands", 10);
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(driver); executor.add_node(client);
  sensor_msgs::msg::JointState command;
  command.name = {"base_joint"}; command.position = {9.0};
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (pub->get_subscription_count() == 0 && std::chrono::steady_clock::now() < deadline) { executor.spin_some(); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
  pub->publish(command);
  while ((latest.name.empty() || latest.position[0] != 3.228859116) && std::chrono::steady_clock::now() < deadline) { executor.spin_some(); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
  ASSERT_FALSE(latest.name.empty());
  EXPECT_DOUBLE_EQ(latest.position[0], 3.228859116);
  EXPECT_EQ(latest.name.size(), 6u);
  ASSERT_EQ(latest.velocity.size(), 6u);
  EXPECT_GT(latest.velocity[0], 0.0);
  for (std::size_t i = 1; i < latest.velocity.size(); ++i) EXPECT_DOUBLE_EQ(latest.velocity[i], 0.0);
  executor.remove_node(client); executor.remove_node(driver);
}

TEST(ArmMockDriver, FaultRejectsCommandsAndPublishesInhibitedStatus)
{
  if (!rclcpp::ok()) rclcpp::init(0, nullptr);
  auto driver = std::make_shared<rover_arm_mock_driver::ArmMockDriver>();
  auto client = std::make_shared<rclcpp::Node>("rover_arm_mock_driver_fault_test_client");
  sensor_msgs::msg::JointState latest;
  shared_telemetry_interfaces::msg::ArmControlStatus status;
  auto state_sub = client->create_subscription<sensor_msgs::msg::JointState>(
    "/arm/telemetry/joint_states", 10,
    [&](sensor_msgs::msg::JointState::ConstSharedPtr msg) { latest = *msg; });
  auto status_sub = client->create_subscription<shared_telemetry_interfaces::msg::ArmControlStatus>(
    "/arm/control/status", rclcpp::QoS(10).reliable(),
    [&](const shared_telemetry_interfaces::msg::ArmControlStatus & msg) { status = msg; });
  auto command_pub = client->create_publisher<sensor_msgs::msg::JointState>("/arm/driver/joint_commands", 10);
  auto fault_client = client->create_client<rover_arm_mock_driver::srv::SetFault>("/mock/arm/set_fault");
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

  sensor_msgs::msg::JointState command;
  command.name = {"base_joint"};
  command.position = {0.5};
  command_pub->publish(command);
  ASSERT_TRUE(spin_until([&] { return latest.position.size() == 6 && latest.position[0] == 0.5; }, std::chrono::seconds(2)));

  auto request = std::make_shared<rover_arm_mock_driver::srv::SetFault::Request>();
  request->motor_id = 1;
  request->fault_bits = 1;
  auto fault_future = fault_client->async_send_request(request);
  ASSERT_TRUE(spin_until([&] { return fault_future.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }, std::chrono::seconds(2)));
  EXPECT_TRUE(fault_future.get()->success);
  ASSERT_TRUE(spin_until([&] { return status.motion_inhibited; }, std::chrono::seconds(1)));

  command.position = {1.0};
  command_pub->publish(command);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  executor.spin_some();
  ASSERT_EQ(latest.position.size(), 6u);
  EXPECT_DOUBLE_EQ(latest.position[0], 0.5);

  request = std::make_shared<rover_arm_mock_driver::srv::SetFault::Request>();
  request->motor_id = 1;
  request->fault_bits = 0;
  auto clear_future = fault_client->async_send_request(request);
  ASSERT_TRUE(spin_until([&] { return clear_future.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }, std::chrono::seconds(2)));
  EXPECT_TRUE(clear_future.get()->success);
  ASSERT_TRUE(spin_until([&] { return !status.motion_inhibited && status.motor_status_safe; }, std::chrono::seconds(1)));

  executor.remove_node(client);
  executor.remove_node(driver);
}
