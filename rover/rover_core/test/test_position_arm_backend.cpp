#include <chrono>
#include <cmath>
#include <thread>
#include <gtest/gtest.h>
#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/joy.hpp>
#include <std_msgs/msg/string.hpp>
#include <shared_arm_interfaces/msg/arm_joint_command.hpp>
#include "rover/rover_node.hpp"

using namespace std::chrono_literals;

TEST(ArmBackendSelection, RealSelectionUsesSharedRoverCommandBehavior) {
  if (!rclcpp::ok()) rclcpp::init(0, nullptr);
  rclcpp::NodeOptions options;
  options.parameter_overrides({rclcpp::Parameter("arm_backend", "real"),
    rclcpp::Parameter("mode_ack_delay_ms", 0.0)});
  auto rover = rover::make_rover_node(options);
  auto client = std::make_shared<rclcpp::Node>("real_arm_backend_contract_test");
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(rover); executor.add_node(client);
  std::vector<shared_arm_interfaces::msg::ArmJointCommand> received;
  auto commands = client->create_subscription<shared_arm_interfaces::msg::ArmJointCommand>(
    "/arm/driver/joint_commands", 10,
    [&](const shared_arm_interfaces::msg::ArmJointCommand &message) { received.push_back(message); });
  auto mode = client->create_publisher<std_msgs::msg::String>("/fma/arm/request", 10);
  auto joy = client->create_publisher<sensor_msgs::msg::Joy>("/arm/control/joy", 10);

  auto spin_until = [&](const auto &predicate) {
    const auto end = std::chrono::steady_clock::now() + 1s;
    while (!predicate() && std::chrono::steady_clock::now() < end) {
      executor.spin_some(); std::this_thread::sleep_for(5ms);
    }
    return predicate();
  };
  ASSERT_TRUE(spin_until([&] { return mode->get_subscription_count() > 0 && commands->get_publisher_count() > 0; }));
  std_msgs::msg::String request; request.data = "MANUAL"; mode->publish(request);
  ASSERT_TRUE(spin_until([&] { return !received.empty(); }));
  sensor_msgs::msg::Joy input; input.axes.resize(10); input.buttons.resize(5);
  input.axes[0] = 0.4f; joy->publish(input);
  ASSERT_TRUE(spin_until([&] {
    return !received.empty() && received.back().velocity_joint_names.size() == 6 &&
      std::abs(received.back().velocities.front() - 0.2) < 1e-6;
  }));
  EXPECT_EQ(rover->count_publishers("/arm/direct_drive"), 0u);
  EXPECT_EQ(rover->count_clients("/arm/control/handoff"), 0u);
  EXPECT_EQ(rover->count_clients("/arm/control/trajectory_gate"), 0u);
  EXPECT_EQ(received.back().velocity_joint_names.front(), "base_joint");
  EXPECT_NEAR(received.back().velocities.front(), 0.2, 1e-6);

  executor.remove_node(client); executor.remove_node(rover);
  client.reset(); rover.reset();
  rclcpp::shutdown();
}
