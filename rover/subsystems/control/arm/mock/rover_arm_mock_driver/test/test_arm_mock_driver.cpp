#include <chrono>
#include <thread>
#include <gtest/gtest.h>
#include <rclcpp/executors/single_threaded_executor.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include "rover_arm_mock_driver/rover_arm_mock_driver.hpp"

TEST(ArmMockDriver, ClampsCommandsAndReportsJointState)
{
  if (!rclcpp::ok()) rclcpp::init(0, nullptr);
  auto driver = std::make_shared<rover_arm_mock_driver::ArmMockDriver>();
  auto client = std::make_shared<rclcpp::Node>("rover_arm_mock_driver_test_client");
  sensor_msgs::msg::JointState latest;
  auto sub = client->create_subscription<sensor_msgs::msg::JointState>("/arm/telemetry/mission_control/joint_states", 10,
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
  executor.remove_node(client); executor.remove_node(driver);
}
