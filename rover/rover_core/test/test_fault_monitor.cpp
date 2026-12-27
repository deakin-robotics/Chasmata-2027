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
  rover::telemetry::FaultMonitor monitor(*node, true, true, false, true, true);
  auto drive = node->create_publisher<rover_drivetrain_interfaces::msg::DrivetrainTelemetry>("/drivetrain/telemetry/rover", 10);
  auto arm = node->create_publisher<rover_arm_interfaces::msg::MotorStat2>("/telemetry/arm/motor_detail", 10);
  auto planner = node->create_publisher<shared_telemetry_interfaces::msg::ArmMoveItStatus>("/arm/ik/status", 10);
  auto estop = node->create_publisher<std_msgs::msg::Bool>("/estop", 10);
  auto arm_status = node->create_publisher<shared_telemetry_interfaces::msg::ArmControlStatus>("/telemetry/arm/status", 10);
  auto arm_joints = node->create_publisher<sensor_msgs::msg::JointState>("/telemetry/arm/joint_states", 10);
  auto can = node->create_publisher<can_msgs::msg::Frame>("/socketcan_bridge/rx", 100);
  auto diagnostics = node->create_publisher<diagnostic_msgs::msg::DiagnosticArray>("/diagnostics", 10);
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
  rover_arm_interfaces::msg::MotorStat2 motor; motor.id = 1; motor.fault_bits = 4;
  ASSERT_TRUE(wait([&] { arm->publish(motor); }, [&] { return has("ARM_JOINT_FAULT") && has("ARM_OVERTEMPERATURE"); }));
  motor.id = 2; motor.fault_bits = 1;
  for (int i = 0; i < 10; ++i) { arm->publish(motor); rclcpp::spin_some(node); std::this_thread::sleep_for(20ms); }
  motor.id = 1; motor.fault_bits = 0;
  ASSERT_TRUE(wait([&] { arm->publish(motor); }, [&] { return !has("ARM_OVERTEMPERATURE") && has("ARM_JOINT_FAULT"); }));
  motor.id = 2;
  ASSERT_TRUE(wait([&] { arm->publish(motor); }, [&] { return !has("ARM_JOINT_FAULT"); }));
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
  shared_telemetry_interfaces::msg::ArmControlStatus status;
  status.reason = "latched: CAN error frame"; status.motion_inhibited = true;
  status.hardware_active = true; status.control_fault_latched = true; status.can_fault_latched = true;
  ASSERT_TRUE(wait([&] { arm_status->publish(status); }, [&] { return has("ARM_CAN_FAULT") && has("ARM_CONTROL_FAULT"); }));
  status.encoder_fault_latched = true;
  ASSERT_TRUE(wait([&] { arm_status->publish(status); }, [&] { return has("ARM_POSITION_SENSOR_INVALID"); }));
  status.control_fault_latched = false; status.can_fault_latched = false; status.encoder_fault_latched = false;
  status.reason = "ready"; status.hardware_active = true; status.feedback_fresh = true; status.motion_inhibited = false;
  ASSERT_TRUE(wait([&] { arm_status->publish(status); }, [&] { return !has("ARM_CAN_FAULT") && !has("ARM_CONTROL_FAULT") && !has("ARM_POSITION_SENSOR_INVALID"); }));
  diagnostic_msgs::msg::DiagnosticArray diagnostic;
  diagnostic_msgs::msg::DiagnosticStatus bridge;
  bridge.name = "socketcan_bridge: SocketCan"; bridge.hardware_id = "SocketCan";
  bridge.level = diagnostic_msgs::msg::DiagnosticStatus::ERROR;
  diagnostic.status.push_back(bridge);
  ASSERT_TRUE(wait([&] { diagnostics->publish(diagnostic); }, [&] { return has("ARM_CAN_FAULT"); }));
  diagnostic.status[0].level = diagnostic_msgs::msg::DiagnosticStatus::OK;
  ASSERT_TRUE(wait([&] { diagnostics->publish(diagnostic); }, [&] { return !has("ARM_CAN_FAULT"); }));
  can_msgs::msg::Frame can_error; can_error.is_error = true;
  ASSERT_TRUE(wait([&] { can->publish(can_error); }, [&] { return has("ARM_CAN_FAULT"); }));
  status.motion_inhibited = true;
  for (int i = 0; i < 5; ++i) { arm_status->publish(status); rclcpp::spin_some(node); std::this_thread::sleep_for(20ms); }
  status.motion_inhibited = false;
  ASSERT_TRUE(wait([&] { arm_status->publish(status); }, [&] { return !has("ARM_CAN_FAULT"); }));
  sensor_msgs::msg::JointState joints; joints.name = {"base_joint"}; joints.position = {0.0};
  for (int i = 0; i < 10; ++i) { arm_status->publish(status); arm_joints->publish(joints); rclcpp::spin_some(node); std::this_thread::sleep_for(20ms); }
  ASSERT_TRUE(wait([&] { arm_status->publish(status); arm_joints->publish(joints); }, [&] { return !has("ARM_TELEMETRY_UNAVAILABLE"); }));
  status.feedback_fresh = false;
  ASSERT_TRUE(wait([&] { arm_status->publish(status); arm_joints->publish(joints); }, [&] { return has("ARM_TELEMETRY_UNAVAILABLE"); }));
  status.feedback_fresh = true;
  ASSERT_TRUE(wait([&] { arm_status->publish(status); arm_joints->publish(joints); }, [&] { return !has("ARM_TELEMETRY_UNAVAILABLE"); }));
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
