#include <atomic>
#include <chrono>
#include <thread>

#include <gtest/gtest.h>
#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <std_msgs/msg/float64_multi_array.hpp>

#include "rover_drivetrain_mock_driver/mock_drivetrain.hpp"

using namespace std::chrono_literals;

TEST(MockDrivetrain, AppliesWheelSetpointsAndPublishesFeedback)
{
  int argc = 0;
  rclcpp::init(argc, nullptr);
  auto node = std::make_shared<rclcpp::Node>("mock_drivetrain_test");
  rover_drivetrain_mock_driver::MockDrivetrain drivetrain(*node);
  auto input = node->create_publisher<std_msgs::msg::Float64MultiArray>("/drivetrain/driver/wheel_commands", 10);
  std::atomic<double> measured_speed{0.0};
  std::atomic<double> commanded_speed{0.0};
  auto feedback = node->create_subscription<sensor_msgs::msg::JointState>("/drivetrain/telemetry/joint_states", 10,
    [&](const sensor_msgs::msg::JointState & message) {
      if (!message.velocity.empty()) measured_speed = message.velocity.front();
    });
  auto commands = node->create_subscription<sensor_msgs::msg::JointState>("/drivetrain/telemetry/commands", 10,
    [&](const sensor_msgs::msg::JointState & message) {
      if (!message.velocity.empty()) commanded_speed = message.velocity.front();
    });
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(node);
  std::thread spin([&executor] { executor.spin(); });

  const auto deadline = std::chrono::steady_clock::now() + 2s;
  while ((input->get_subscription_count() == 0 || feedback->get_publisher_count() == 0) &&
      std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(10ms);
  std_msgs::msg::Float64MultiArray setpoint;
  setpoint.data = {0.8, 0.8, 0.8, 0.8};
  for (int i = 0; i < 10; ++i) {
    input->publish(setpoint);
    std::this_thread::sleep_for(50ms);
  }
  EXPECT_NEAR(commanded_speed.load(), 0.8, 1e-5);
  EXPECT_GT(measured_speed.load(), 0.0);
  EXPECT_LT(measured_speed.load(), 0.8);

  executor.cancel();
  spin.join();
  rclcpp::shutdown();
}
