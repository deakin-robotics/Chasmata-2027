#include <algorithm>
#include <chrono>
#include <memory>
#include <thread>
#include <gtest/gtest.h>
#include <rclcpp/rclcpp.hpp>
#include "../src/telemetry/fault_monitor.hpp"

using namespace std::chrono_literals;

TEST(FaultMonitor, PublishesAndClearsOnlyTheAffectedFaults)
{
  int argc = 0;
  rclcpp::init(argc, nullptr);
  auto node = std::make_shared<rclcpp::Node>("fault_monitor_test");
  rover::telemetry::FaultMonitor monitor(*node, true, true, false, true);
  shared_ecam_alerts::Reporter arm_faults(*node, "arm-faults");
  auto drive = node->create_publisher<rover_drivetrain_interfaces::msg::DrivetrainTelemetry>("/drivetrain/telemetry/rover", 10);
  auto planner = node->create_publisher<shared_telemetry_interfaces::msg::ArmMoveItStatus>("/arm/ik/status", 10);
  auto estop = node->create_publisher<std_msgs::msg::Bool>("/estop", 10);
  shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot snapshot;
  auto alerts = node->create_subscription<shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot>(
    "/ecam/alerts/source", shared_ecam_alerts::snapshot_qos(),
    [&](const shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot & message) { if (message.source == "rover") snapshot = message; });
  auto has = [&](const std::string & code) { return std::find(snapshot.active_codes.begin(), snapshot.active_codes.end(), code) != snapshot.active_codes.end(); };
  auto wait = [&](const auto & publish, const auto & predicate) {
    const auto end = std::chrono::steady_clock::now() + 3s;
    while (!predicate() && std::chrono::steady_clock::now() < end) {
      publish(); rclcpp::spin_some(node); std::this_thread::sleep_for(20ms);
    }
    return predicate();
  };
  rover_drivetrain_interfaces::msg::DrivetrainTelemetry drive_state;
  drive_state.wheels.resize(4);
  drive_state.wheels[0].raw_fault_valid = true; drive_state.wheels[0].raw_fault = 1;
  ASSERT_TRUE(wait([&] { drive->publish(drive_state); }, [&] { return has("DRIVE_FL_MOTOR_FAULT") && has("DRIVE_FL_OVERCURRENT") && has("DRIVE_DRIVETRAIN_FAULT"); }));
  drive_state.wheels[1].raw_fault_valid = true; drive_state.wheels[1].raw_fault = 2;
  ASSERT_TRUE(wait([&] { drive->publish(drive_state); }, [&] { return has("DRIVE_RL_MOTOR_FAULT") && has("DRIVE_RL_OVERTEMPERATURE"); }));
  drive_state.wheels[1].raw_fault_valid = false;
  for (int i = 0; i < 5; ++i) { drive->publish(drive_state); rclcpp::spin_some(node); std::this_thread::sleep_for(20ms); }
  EXPECT_TRUE(has("DRIVE_RL_MOTOR_FAULT"));
  drive_state.wheels[0].raw_fault = 0;
  ASSERT_TRUE(wait([&] { drive->publish(drive_state); }, [&] { return !has("DRIVE_FL_MOTOR_FAULT") && has("DRIVE_DRIVETRAIN_FAULT"); }));
  drive_state.wheels[1].raw_fault_valid = true; drive_state.wheels[1].raw_fault = 0;
  ASSERT_TRUE(wait([&] { drive->publish(drive_state); }, [&] { return !has("DRIVE_DRIVETRAIN_FAULT"); }));
  shared_telemetry_interfaces::msg::ArmMoveItStatus state; state.state = "FAILED";
  ASSERT_TRUE(wait([&] { planner->publish(state); }, [&] { return has("ARM_POSITION_REQUEST_FAILED"); }));
  state.state = "SUCCEEDED";
  ASSERT_TRUE(wait([&] { planner->publish(state); }, [&] { return !has("ARM_POSITION_REQUEST_FAILED"); }));
  drive_state.safety_fault_valid = true; drive_state.safety_fault = true;
  ASSERT_TRUE(wait([&] { drive->publish(drive_state); }, [&] { return has("DRIVE_DRIVETRAIN_FAULT"); }));
  drive_state.communication_fault_valid = true; drive_state.communication_fault = true;
  ASSERT_TRUE(wait([&] { drive->publish(drive_state); }, [&] { return has("DRIVE_RS485_FAULT"); }));
  std_msgs::msg::Bool flag; flag.data = true;
  ASSERT_TRUE(wait([&] { estop->publish(flag); }, [&] { return has("SYSTEM_ESTOP_ACTIVE"); }));
  flag.data = false;
  drive_state.safety_fault = false;
  ASSERT_TRUE(wait([&] { drive->publish(drive_state); }, [&] { return !has("DRIVE_DRIVETRAIN_FAULT"); }));
  drive_state.communication_fault = false;
  ASSERT_TRUE(wait([&] { drive->publish(drive_state); }, [&] { return !has("DRIVE_RS485_FAULT"); }));
  ASSERT_TRUE(wait([&] { estop->publish(flag); }, [&] { return !has("SYSTEM_ESTOP_ACTIVE"); }));
  rclcpp::shutdown();
}

TEST(FaultMonitor, MissingEstopHeartbeatIsUnavailableAndFreshStatusRecovers)
{
  int argc = 0;
  rclcpp::init(argc, nullptr);
  auto node = std::make_shared<rclcpp::Node>("estop_fault_monitor_test");
  rover::telemetry::FaultMonitor monitor(*node, false, false, true);
  auto estop = node->create_publisher<std_msgs::msg::Bool>("/estop", 10);
  shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot snapshot;
  auto alerts = node->create_subscription<shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot>(
    "/ecam/alerts/source", shared_ecam_alerts::snapshot_qos(),
    [&](const shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot & message) { snapshot = message; });
  auto has = [&] { return std::find(snapshot.active_codes.begin(), snapshot.active_codes.end(), "SYSTEM_ESTOP_UNAVAILABLE") != snapshot.active_codes.end(); };
  const auto wait_until = [&](const auto & predicate, std::chrono::milliseconds timeout) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (!predicate() && std::chrono::steady_clock::now() < end) { rclcpp::spin_some(node); std::this_thread::sleep_for(10ms); }
    return predicate();
  };
  ASSERT_TRUE(wait_until(has, 2s));
  std_msgs::msg::Bool clear; clear.data = false;
  const auto end = std::chrono::steady_clock::now() + 2s;
  while (has() && std::chrono::steady_clock::now() < end) {
    estop->publish(clear); rclcpp::spin_some(node); std::this_thread::sleep_for(10ms);
  }
  ASSERT_FALSE(has());
  EXPECT_TRUE(wait_until(has, 2s));
  rclcpp::shutdown();
}
