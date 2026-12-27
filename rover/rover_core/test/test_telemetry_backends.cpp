#include <chrono>
#include <memory>
#include <thread>
#include <gtest/gtest.h>
#include <rclcpp/rclcpp.hpp>
#include "../src/telemetry/drive/live_demand.hpp"
#include "../src/telemetry/arm/backend.hpp"
#include "../src/telemetry/recovery_snapshot.hpp"

using namespace std::chrono_literals;

TEST(TelemetryBackends, SnapshotRecoversFreshDataAndExpiresStoppedSources)
{
  int argc = 0;
  rclcpp::init(argc, nullptr);
  auto node = std::make_shared<rclcpp::Node>("recovery_snapshot_test");
  rover::telemetry::RecoverySnapshot snapshot(*node);
  auto input = node->create_publisher<rover_drivetrain_interfaces::msg::DrivetrainTelemetry>("/drivetrain/telemetry/rover", 10);
  auto arm_input = node->create_publisher<sensor_msgs::msg::JointState>("/telemetry/arm/joint_states", 10);
  auto trajectory_input = node->create_publisher<sensor_msgs::msg::JointState>("/telemetry/arm/trajectory_commands", 10);
  auto motor_input = node->create_publisher<rover_arm_interfaces::msg::MotorStat1>("/telemetry/arm/motor_status", 10);
  auto detail_input = node->create_publisher<rover_arm_interfaces::msg::MotorStat2>("/telemetry/arm/motor_detail", 10);
  auto fma_input = node->create_publisher<shared_telemetry_interfaces::msg::FmaState>("/fma/state", rclcpp::QoS(1).reliable().transient_local());
  auto ecam_input = node->create_publisher<shared_telemetry_interfaces::msg::EcamAlerts>("/ecam/alerts", rclcpp::QoS(1).reliable().transient_local());
  std::vector<shared_telemetry_interfaces::msg::RecoverySnapshot> received;
  auto output = node->create_subscription<shared_telemetry_interfaces::msg::RecoverySnapshot>(
    "/telemetry/recovery_snapshot", rclcpp::QoS(1).reliable().transient_local(),
    [&](const shared_telemetry_interfaces::msg::RecoverySnapshot & message) { received.push_back(message); });
  rover_drivetrain_interfaces::msg::DrivetrainTelemetry sample;
  sample.wheel_states_valid = true; sample.wheel_states.name = {"front_left_wheel_joint"}; sample.wheel_states.velocity = {1.25};
  sample.wheel_states_age_ms = 10; sample.odometry_valid = true; sample.odometry.pose.pose.position.x = 2.5;
  sample.wheels.resize(1); sample.wheels[0].raw_temperature_valid = true; sample.wheels[0].raw_temperature = 42;
  sample.wheels[0].raw_temperature_age_ms = 10; sample.wheels[0].raw_current_valid = true; sample.wheels[0].raw_current = 12;
  sample.wheels[0].raw_current_age_ms = 10;
  sensor_msgs::msg::JointState arm; arm.name = {"base_joint"}; arm.position = {0.4};
  rover_arm_interfaces::msg::MotorStat1 motor; motor.id = 1; motor.temp = 45; motor.current = 1.2; motor.speed = 3.5; motor.angle = 42;
  rover_arm_interfaces::msg::MotorStat2 detail; detail.id = 1; detail.busv = 24; detail.busc = 2; detail.mode = "Speed Control";
  shared_telemetry_interfaces::msg::FmaState fma; fma.drive.confirmed = "MANUAL";
  shared_telemetry_interfaces::msg::EcamAlerts ecam; ecam.authority = "rover";
  const auto until = std::chrono::steady_clock::now() + 3s;
  while (received.empty() && std::chrono::steady_clock::now() < until) {
    input->publish(sample); arm_input->publish(arm); trajectory_input->publish(arm);
    motor_input->publish(motor); detail_input->publish(detail); fma_input->publish(fma); ecam_input->publish(ecam);
    rclcpp::spin_some(node); std::this_thread::sleep_for(20ms);
  }
  ASSERT_FALSE(received.empty());
  EXPECT_TRUE(received.back().drive_joint_valid);
  EXPECT_LT(received.back().drive_joint_age_ms, 1000u);
  EXPECT_DOUBLE_EQ(received.back().drive_joints.velocity[0], 1.25);
  EXPECT_TRUE(received.back().arm_joint_valid);
  EXPECT_TRUE(received.back().arm_trajectory_valid);
  EXPECT_TRUE(received.back().fma_valid);
  EXPECT_EQ(received.back().fma.drive.confirmed, "MANUAL");
  EXPECT_TRUE(received.back().ecam_valid);
  ASSERT_EQ(received.back().arm_motors.size(), 1u);
  EXPECT_EQ(received.back().arm_motors[0].temperature, 45);
  EXPECT_DOUBLE_EQ(received.back().arm_motors[0].speed, 3.5);
  ASSERT_EQ(received.back().arm_motor_details.size(), 1u);
  EXPECT_DOUBLE_EQ(received.back().arm_motor_details[0].bus_voltage, 24);
  EXPECT_TRUE(received.back().drive_temperature_valid[0]);
  EXPECT_LT(received.back().drive_temperature_age_ms[0], 10000u);
  EXPECT_EQ(received.back().drive_temperature_raw[0], 42);
  EXPECT_TRUE(received.back().drive_current_valid[0]);
  EXPECT_EQ(received.back().drive_current_raw[0], 12);
  EXPECT_TRUE(received.back().drive_odometry_valid);
  EXPECT_DOUBLE_EQ(received.back().drive_odometry.pose.pose.position.x, 2.5);
  EXPECT_FALSE(received.back().unavailable_fields.empty());
  const auto previous = received.size();
  const auto stale_until = std::chrono::steady_clock::now() + 4s;
  while ((received.size() == previous || received.back().drive_joint_valid) && std::chrono::steady_clock::now() < stale_until) {
    rclcpp::spin_some(node); std::this_thread::sleep_for(20ms);
  }
  EXPECT_FALSE(received.back().drive_joint_valid);
  rclcpp::shutdown();
}
TEST(TelemetryBackends, ArmTrajectoryFeedbackProducesDesiredJointCommands)
{
  int argc = 0;
  rclcpp::init(argc, nullptr);
  auto node = std::make_shared<rclcpp::Node>("arm_trajectory_telemetry_test");
  rover::telemetry::arm::JointStateBackend backend(*node);
  using Feedback = control_msgs::action::FollowJointTrajectory::Impl::FeedbackMessage;
  auto input = node->create_publisher<Feedback>("/arm_controller/follow_joint_trajectory/_action/feedback", 10);
  auto status_input = node->create_publisher<action_msgs::msg::GoalStatusArray>(
    "/arm_controller/follow_joint_trajectory/_action/status", rclcpp::QoS(10).reliable().transient_local());
  sensor_msgs::msg::JointState received;
  bool cleared = false;
  auto output = node->create_subscription<sensor_msgs::msg::JointState>("/telemetry/arm/trajectory_commands", 10,
    [&](const sensor_msgs::msg::JointState & message) { received = message; if (message.name.empty()) cleared = true; });
  Feedback sample;
  sample.feedback.joint_names = {"base_joint"}; sample.feedback.desired.positions = {0.75};
  const auto until = std::chrono::steady_clock::now() + 3s;
  while (received.position.empty() && std::chrono::steady_clock::now() < until) {
    input->publish(sample); rclcpp::spin_some(node); std::this_thread::sleep_for(20ms);
  }
  ASSERT_EQ(received.position.size(), 1u);
  EXPECT_DOUBLE_EQ(received.position[0], 0.75);
  action_msgs::msg::GoalStatusArray finished;
  finished.status_list.emplace_back();
  finished.status_list.back().status = action_msgs::msg::GoalStatus::STATUS_CANCELED;
  const auto clear_until = std::chrono::steady_clock::now() + 3s;
  while (!cleared && std::chrono::steady_clock::now() < clear_until) {
    status_input->publish(finished); rclcpp::spin_some(node); std::this_thread::sleep_for(20ms);
  }
  EXPECT_TRUE(cleared);
  rclcpp::shutdown();
}

TEST(TelemetryBackends, DriveDemandCombinesViewersAndExpiresLeases)
{
  int argc = 0; rclcpp::init(argc, nullptr);
  auto node = std::make_shared<rclcpp::Node>("drive_demand_test");
  rover::telemetry::drive::LiveDemand demand(*node);
  auto requests = node->create_publisher<shared_telemetry_interfaces::msg::DriveTelemetryDemand>("/drivetrain/telemetry/high_rate_request", 10);
  auto source = node->create_publisher<rover_drivetrain_interfaces::msg::DrivetrainTelemetry>("/drivetrain/telemetry/gui", 10);
  int live_count = 0; bool active = false;
  auto live = node->create_subscription<rover_drivetrain_interfaces::msg::DrivetrainTelemetry>("/drivetrain/telemetry/gui", 10,
    [&](const rover_drivetrain_interfaces::msg::DrivetrainTelemetry &) { ++live_count; });
  auto state = node->create_subscription<std_msgs::msg::Bool>("/drivetrain/driver/high_rate_enabled", 10,
    [&](const std_msgs::msg::Bool & msg) { active = msg.data; });
  auto last_gui_publish = std::chrono::steady_clock::time_point{};
  auto pump = [&](std::chrono::milliseconds duration) {
    const auto until = std::chrono::steady_clock::now() + duration;
    while (std::chrono::steady_clock::now() < until) {
      const auto now = std::chrono::steady_clock::now();
      if (active && (last_gui_publish == std::chrono::steady_clock::time_point{} || now - last_gui_publish >= 100ms)) {
        source->publish(rover_drivetrain_interfaces::msg::DrivetrainTelemetry{});
        last_gui_publish = now;
      }
      rclcpp::spin_some(node); std::this_thread::sleep_for(10ms);
    }
  };
  pump(200ms); EXPECT_FALSE(active); EXPECT_EQ(live_count, 0);
  shared_telemetry_interfaces::msg::DriveTelemetryDemand first; first.client_id = "first"; first.active = true;
  auto second = first; second.client_id = "second";
  requests->publish(first); requests->publish(second); pump(450ms);
  EXPECT_TRUE(active); EXPECT_GT(live_count, 0); EXPECT_LE(live_count, 6);
  first.active = false; requests->publish(first); pump(300ms); EXPECT_TRUE(active);
  const int before = live_count; pump(3100ms);
  EXPECT_FALSE(active); EXPECT_GT(live_count, before);
  const int after = live_count; pump(200ms); EXPECT_EQ(live_count, after);
  rclcpp::shutdown();
}
