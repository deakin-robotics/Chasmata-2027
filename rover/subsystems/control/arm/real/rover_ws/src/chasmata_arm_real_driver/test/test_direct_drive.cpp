#include "chasmata_arm_real_driver/arm_hardware_interface.hpp"
#include <chrono>
#include <cmath>
#include <gtest/gtest.h>
#include <limits>
#include <thread>
using namespace std::chrono_literals;
using DirectDrive = chasmata_arm_real_driver::msg::DirectDrive;
class TestHardware : public chasmata_arm_real_driver::ArmHardwareInterface {
public:
  rclcpp::Node::SharedPtr node;
  rclcpp::Node::SharedPtr get_node() const override { return node; }
};
class DirectDriveTest : public ::testing::Test {
protected:
  TestHardware hardware;
  rclcpp::executors::SingleThreadedExecutor executor;
  rclcpp::Publisher<can_msgs::msg::Frame>::SharedPtr feedback;
  rclcpp::Publisher<DirectDrive>::SharedPtr commands;
  rclcpp::Publisher<std_msgs::msg::Bool>::SharedPtr estop;
  rclcpp::Publisher<std_msgs::msg::UInt64>::SharedPtr lease;
  uint64_t lease_token = 42;
  bool send_lease = true;
  rclcpp::Publisher<action_msgs::msg::GoalStatusArray>::SharedPtr goals;
  rclcpp::Subscription<can_msgs::msg::Frame>::SharedPtr tx;
  rclcpp::Subscription<shared_telemetry_interfaces::msg::ArmControlStatus>::SharedPtr
      status_sub;
  rclcpp::Client<std_srvs::srv::Trigger>::SharedPtr rearm, folded;
  rclcpp::TimerBase::SharedPtr timer;
  shared_telemetry_interfaces::msg::ArmControlStatus status;
  std::vector<can_msgs::msg::Frame> frames;
  hardware_interface::HardwareComponentInterfaceParams params;
  bool send_feedback = true, send_heartbeat = true, stop = false,
       old_stamp = false;
  uint16_t angle =
      1304; // Nonzero folded startup pose (~0.5 rad), never assumed zero.
  int16_t rpm100 = 0;
  uint8_t fault = 0;
  bool publish_multi_turn = false;
  int32_t multi_turn_count = -49000;
  void SetUp() override {
    hardware.node = std::make_shared<rclcpp::Node>("arm_fault_test");
    executor.add_node(hardware.node);
    params.hardware_info.name = "test_arm";
    params.hardware_info.type = "system";
    params.hardware_info.hardware_parameters = {{"can_interface", "can0"},
                                                {"motion_enabled", "true"}};
    params.hardware_info.original_xml =
        R"(<robot name="arm"><link name="a"/><link name="b"/><link name="c"/>
      <joint name="joint_1" type="revolute"><parent link="a"/><child link="b"/><limit lower="-3.23" upper="3.23" effort="1" velocity="1"/></joint>
      <joint name="joint_2" type="revolute"><parent link="b"/><child link="c"/><limit lower="-3.23" upper="3.23" effort="1" velocity="1"/></joint></robot>)";
    for (unsigned id = 1; id <= 2; ++id) {
      hardware_interface::ComponentInfo j;
      j.name = "joint_" + std::to_string(id);
      params.hardware_info.joints.push_back(j);
      params.hardware_info.hardware_parameters[j.name + "_can_id"] =
          std::to_string(id);
      params.hardware_info
          .hardware_parameters[j.name + "_folded_reference_rad"] =
          "3.141592653589793";
    }
    ASSERT_EQ(hardware.on_init(params),
              hardware_interface::CallbackReturn::SUCCESS);
    feedback = hardware.node->create_publisher<can_msgs::msg::Frame>(
        "/socketcan_bridge/rx", 100);
    commands =
        hardware.node->create_publisher<DirectDrive>("/arm/direct_drive", 10);
    estop = hardware.node->create_publisher<std_msgs::msg::Bool>("/estop", 10);
    lease = hardware.node->create_publisher<std_msgs::msg::UInt64>("/arm/control/lease", 10);
    goals = hardware.node->create_publisher<action_msgs::msg::GoalStatusArray>(
        "/arm_real_controller/follow_joint_trajectory/_action/status",
        rclcpp::QoS(1).transient_local());
    tx = hardware.node->create_subscription<can_msgs::msg::Frame>(
        "/socketcan_bridge/tx", 100, [this](const can_msgs::msg::Frame &f) {
          if (f.dlc == 5 && (f.data[0] == 0xC1 || f.data[0] == 0xC2))
            frames.push_back(f);
        });
    status_sub =
        hardware.node
            ->create_subscription<shared_telemetry_interfaces::msg::ArmControlStatus>(
                "/arm/control/status", 10,
                [this](const shared_telemetry_interfaces::msg::ArmControlStatus &s) {
                  status = s;
                });
    rearm = hardware.node->create_client<std_srvs::srv::Trigger>("/arm/rearm");
    folded = hardware.node->create_client<std_srvs::srv::Trigger>(
        "/arm/confirm_folded_pose");
    ASSERT_EQ(hardware.on_activate(rclcpp_lifecycle::State()),
              hardware_interface::CallbackReturn::SUCCESS);
    timer = hardware.node->create_wall_timer(20ms, [this] {
      if (send_lease) { std_msgs::msg::UInt64 value; value.data = lease_token; lease->publish(value); }
      if (send_heartbeat) {
        std_msgs::msg::Bool s;
        s.data = stop;
        estop->publish(s);
      }
      if (!send_feedback)
        return;
      for (unsigned id = 1; id <= 2; ++id) {
        can_msgs::msg::Frame f;
        f.id = id;
        f.dlc = 8;
        f.header.stamp = hardware.node->now() -
                         rclcpp::Duration::from_seconds(old_stamp ? 1 : 0);
        f.data[0] = 0xA4;
        f.data[4] = rpm100 & 255;
        f.data[5] = (uint16_t(rpm100) >> 8);
        f.data[6] = angle & 255;
        f.data[7] = angle >> 8;
        feedback->publish(f);
        f.data = {0xAE, 0x60, 0x09, 0, 0, 0, 0, fault};
        feedback->publish(f);
        if (publish_multi_turn) {
          f.dlc = 7;
          f.data = {0xA3};
          for (unsigned i = 0; i < 4; ++i)
            f.data[3 + i] = uint32_t(multi_turn_count) >> (8 * i);
          feedback->publish(f);
        }
      }
    });
    run(650ms);
  }
  void TearDown() override {
    timer.reset();
    hardware.on_deactivate(rclcpp_lifecycle::State());
    executor.spin_some();
    executor.remove_node(hardware.node);
  }
  void cycle() {
    executor.spin_all(5ms);
    hardware.read(rclcpp::Time(0), rclcpp::Duration::from_seconds(.02));
    hardware.write(rclcpp::Time(0), rclcpp::Duration::from_seconds(.02));
    executor.spin_all(5ms);
  }
  void run(std::chrono::milliseconds duration) {
    auto end = std::chrono::steady_clock::now() + duration;
    do {
      cycle();
      std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < end);
  }
  bool call(rclcpp::Client<std_srvs::srv::Trigger>::SharedPtr client) {
    if (!client->wait_for_service(1s))
      return false;
    auto f = client->async_send_request(
        std::make_shared<std_srvs::srv::Trigger::Request>());
    auto end = std::chrono::steady_clock::now() + 1s;
    while (f.wait_for(0s) != std::future_status::ready &&
           std::chrono::steady_clock::now() < end)
      run(5ms);
    const bool success = f.wait_for(0s) == std::future_status::ready && f.get()->success;
    if (success && client == rearm)
      return handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::MANUAL);
    return success;
  }
  bool handoff_mode(uint8_t mode, uint64_t token = 42) {
    using Handoff = chasmata_arm_real_driver::srv::ArmHandoff;
    auto client = hardware.node->create_client<Handoff>("/arm/control/handoff");
    if (!client->wait_for_service(1s)) return false;
    auto request = std::make_shared<Handoff::Request>(); request->mode = mode; request->request_id = token;
    auto future = client->async_send_request(request);
    const auto end = std::chrono::steady_clock::now() + 1s;
    while (future.wait_for(0s) != std::future_status::ready && std::chrono::steady_clock::now() < end) run(5ms);
    const bool success = future.wait_for(0s) == std::future_status::ready && future.get()->success;
    if (success) lease_token = token;
    return success;
  }
  bool gate_goal(uint8_t uuid_first_byte, uint64_t token = 42) {
    using Gate = chasmata_arm_real_driver::srv::ArmTrajectoryGate;
    auto client = hardware.node->create_client<Gate>("/arm/control/trajectory_gate");
    if (!client->wait_for_service(1s)) return false;
    auto request = std::make_shared<Gate::Request>(); request->enable = true; request->request_id = token; request->goal_id[0] = uuid_first_byte;
    auto future = client->async_send_request(request);
    const auto end = std::chrono::steady_clock::now() + 1s;
    while (future.wait_for(0s) != std::future_status::ready && std::chrono::steady_clock::now() < end) run(5ms);
    return future.wait_for(0s) == std::future_status::ready && future.get()->success;
  }
  void command(uint8_t mode, double value = 0) {
    DirectDrive m;
    m.id = 1;
    m.mode = mode;
    m.value = value;
    m.request_id = 42;
    commands->publish(m);
    run(120ms);
  }
  can_msgs::msg::Frame latest(unsigned id = 1) {
    for (auto it = frames.rbegin(); it != frames.rend(); ++it)
      if (it->id == id)
        return *it;
    return can_msgs::msg::Frame{};
  }
  void stopped() {
    run(120ms);
    for (unsigned id = 1; id <= 2; ++id) {
      auto f = latest(id);
      EXPECT_EQ(f.data[0], 0xC1);
      for (int b = 1; b < 5; ++b)
        EXPECT_EQ(f.data[b], 0);
    }
  }
  void speed() {
    auto f = latest();
    EXPECT_EQ(f.data[0], 0xC1);
    EXPECT_EQ(f.data[1], 0xF4) << status.reason;
    EXPECT_EQ(f.data[2], 1);
  }
};
TEST_F(DirectDriveTest, ReportsAcceptedDirectControlForEachConfiguredJoint) {
  EXPECT_TRUE(status.direct_ready);
  ASSERT_TRUE(call(rearm));
  run(40ms);
  ASSERT_TRUE(status.direct_ready);
  ASSERT_EQ(status.joint_names.size(), 2u);
  EXPECT_EQ(status.joint_can_ids, (std::vector<uint32_t>{1, 2}));
  DirectDrive cmd;
  cmd.mode = DirectDrive::SPEED;
  cmd.request_id = 42;
  cmd.id = 1; commands->publish(cmd);
  cmd.id = 2; commands->publish(cmd);
  run(80ms);
  ASSERT_EQ(status.direct_request_ids.size(), 2u);
  EXPECT_EQ(status.direct_request_ids[0], 42u);
  EXPECT_EQ(status.direct_request_ids[1], 42u);
  run(300ms);
  EXPECT_TRUE(status.direct_ready);
  EXPECT_EQ(status.direct_request_ids[0], 0u);
  EXPECT_EQ(status.direct_request_ids[1], 0u);
}
TEST_F(DirectDriveTest, HandoffRequiresHealthyRearmedAndStationaryArm) {
  using Handoff = chasmata_arm_real_driver::srv::ArmHandoff;
  auto handoff = hardware.node->create_client<Handoff>("/arm/control/handoff");
  ASSERT_TRUE(handoff->wait_for_service(1s));
  auto transfer = [&](uint8_t mode) {
    auto request = std::make_shared<Handoff::Request>();
    request->mode = mode; request->request_id = 42;
    auto future = handoff->async_send_request(request);
    auto end = std::chrono::steady_clock::now() + 1s;
    while (future.wait_for(0s) != std::future_status::ready && std::chrono::steady_clock::now() < end) run(5ms);
    return future.wait_for(0s) == std::future_status::ready && future.get()->success;
  };
  ASSERT_TRUE(transfer(Handoff::Request::POSITION_LOCKED));
  ASSERT_TRUE(call(rearm));
  ASSERT_TRUE(transfer(Handoff::Request::POSITION_LOCKED));
  run(40ms);
  EXPECT_EQ(status.control_owner, Handoff::Request::POSITION_LOCKED);
  command(DirectDrive::SPEED, 5);
  EXPECT_EQ(status.control_owner, Handoff::Request::POSITION_LOCKED);
  ASSERT_TRUE(transfer(Handoff::Request::MANUAL));
  run(40ms);
  EXPECT_EQ(status.control_owner, Handoff::Request::MANUAL);
  stop = true; run(80ms);
  EXPECT_FALSE(transfer(Handoff::Request::POSITION_LOCKED));
  EXPECT_EQ(status.control_owner, 0u);
}
TEST_F(DirectDriveTest, OnlyTheApprovedActiveTrajectoryCanReleaseTheHold) {
  ASSERT_TRUE(call(rearm));
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::POSITION_LOCKED));
  auto interfaces = hardware.export_command_interfaces();
  ASSERT_TRUE(interfaces[0].set_value(1.2));
  action_msgs::msg::GoalStatusArray statuses;
  action_msgs::msg::GoalStatus goal; goal.status = 2; goal.goal_info.goal_id.uuid[0] = 42;
  statuses.status_list.push_back(goal); goals->publish(statuses);
  run(80ms);
  EXPECT_TRUE(status.motion_inhibited);
  EXPECT_FALSE(gate_goal(43));
  EXPECT_TRUE(status.motion_inhibited);
  auto second = goal; second.goal_info.goal_id.uuid[0] = 43;
  statuses.status_list.push_back(second); goals->publish(statuses); run(40ms);
  EXPECT_FALSE(gate_goal(42));
  EXPECT_TRUE(status.motion_inhibited);
  statuses.status_list.pop_back(); goals->publish(statuses); run(40ms);
  ASSERT_TRUE(gate_goal(42));
  run(80ms);
  EXPECT_FALSE(status.motion_inhibited);
  statuses.status_list.clear(); goals->publish(statuses); run(60ms);
  EXPECT_TRUE(status.motion_inhibited);
  EXPECT_FALSE(gate_goal(42));
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::POSITION_LOCKED, 43));
  statuses.status_list.push_back(goal); goals->publish(statuses); run(60ms);
  EXPECT_FALSE(gate_goal(42, 42));
  EXPECT_TRUE(status.motion_inhibited);
}
TEST_F(DirectDriveTest, FeedbackLossRequiresANewTrajectoryGoal) {
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::POSITION_LOCKED));
  action_msgs::msg::GoalStatusArray statuses;
  action_msgs::msg::GoalStatus goal;
  goal.status = action_msgs::msg::GoalStatus::STATUS_EXECUTING;
  goal.goal_info.goal_id.uuid[0] = 42;
  statuses.status_list.push_back(goal);
  goals->publish(statuses); run(60ms);
  ASSERT_TRUE(gate_goal(42));
  send_feedback = false;
  run(350ms);
  stopped();
  send_feedback = true;
  run(100ms);
  EXPECT_TRUE(status.feedback_fresh);
  EXPECT_FALSE(gate_goal(42));
  EXPECT_TRUE(status.motion_inhibited);
  statuses.status_list.clear(); goals->publish(statuses); run(60ms);
  goal.goal_info.goal_id.uuid[0] = 43;
  statuses.status_list.push_back(goal); goals->publish(statuses); run(60ms);
  ASSERT_TRUE(gate_goal(43));
  EXPECT_FALSE(status.motion_inhibited);
}

TEST_F(DirectDriveTest, TransientCanErrorIsReportedAndClearsAfterRecovery) {
  std::vector<std::string> codes;
  auto alerts = hardware.node->create_subscription<shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot>(
      "/ecam/rover/reporters", rclcpp::QoS(10).reliable().transient_local(),
      [&](const shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot &msg) {
        if (msg.source == "arm-faults") codes = msg.active_codes;
      });
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::MANUAL));
  can_msgs::msg::Frame error;
  error.is_error = true;
  feedback->publish(error);
  run(120ms);
  EXPECT_NE(std::find(codes.begin(), codes.end(), "ARM_CAN_FAULT"), codes.end());
  run(650ms);
  EXPECT_EQ(std::find(codes.begin(), codes.end(), "ARM_CAN_FAULT"), codes.end());
  EXPECT_TRUE(status.feedback_fresh);
  EXPECT_FALSE(status.can_fault_latched);
}
TEST_F(DirectDriveTest, OverspeedAndLostFeedbackReachEcamAndClear) {
  std::vector<std::string> codes;
  auto alerts = hardware.node->create_subscription<shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot>(
      "/ecam/rover/reporters", rclcpp::QoS(10).reliable().transient_local(),
      [&](const shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot &msg) {
        if (msg.source == "arm-faults") codes = msg.active_codes;
      });
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::MANUAL));
  rpm100 = 2000;
  run(150ms);
  EXPECT_NE(std::find(codes.begin(), codes.end(), "ARM_CONTROL_FAULT"), codes.end());
  rpm100 = 0;
  run(350ms);
  EXPECT_EQ(std::find(codes.begin(), codes.end(), "ARM_CONTROL_FAULT"), codes.end());
  send_feedback = false;
  run(400ms);
  EXPECT_NE(std::find(codes.begin(), codes.end(), "ARM_CAN_FAULT"), codes.end());
  EXPECT_NE(std::find(codes.begin(), codes.end(), "ARM_POSITION_SENSOR_INVALID"), codes.end());
  send_feedback = true;
  run(80ms);
  EXPECT_NE(std::find(codes.begin(), codes.end(), "ARM_POSITION_SENSOR_INVALID"), codes.end());
  run(270ms);
  EXPECT_EQ(std::find(codes.begin(), codes.end(), "ARM_CAN_FAULT"), codes.end());
  EXPECT_EQ(std::find(codes.begin(), codes.end(), "ARM_POSITION_SENSOR_INVALID"), codes.end());
}
TEST_F(DirectDriveTest, OwnershipChangesHoldMeasuredPoseInsteadOfOldControllerTarget) {
  using Handoff = chasmata_arm_real_driver::srv::ArmHandoff;
  ASSERT_TRUE(call(rearm));
  auto interfaces = hardware.export_command_interfaces();
  ASSERT_TRUE(interfaces[0].set_value(1.2));
  for (const auto mode : {Handoff::Request::POSITION_UNLOCKED, Handoff::Request::POSITION_LOCKED,
                          Handoff::Request::MANUAL}) {
    angle += 100;
    run(80ms);
    ASSERT_TRUE(handoff_mode(mode));
    run(80ms);
    const auto frame = latest();
    ASSERT_EQ(frame.data[0], 0xC1);
    EXPECT_EQ(frame.data[1], 0);
    EXPECT_EQ(frame.data[2], 0);
    ASSERT_TRUE(interfaces[0].set_value(1.2));
  }
}
TEST_F(DirectDriveTest, UnlockedPositionAllowsOnlyWristDirectDuringTrajectory) {
  hardware.on_deactivate(rclcpp_lifecycle::State());
  params.hardware_info.joints[0].name = "base_joint";
  params.hardware_info.joints[1].name = "yaw_joint";
  auto & config = params.hardware_info.hardware_parameters;
  config.erase("joint_1_can_id"); config.erase("joint_2_can_id");
  config.erase("joint_1_folded_reference_rad"); config.erase("joint_2_folded_reference_rad");
  config["base_joint_can_id"] = "1"; config["yaw_joint_can_id"] = "2";
  config["base_joint_folded_reference_rad"] = "3.141592653589793";
  config["yaw_joint_folded_reference_rad"] = "3.141592653589793";
  auto & xml = params.hardware_info.original_xml;
  xml.replace(xml.find("joint_1"), 7, "base_joint");
  xml.replace(xml.find("joint_2"), 7, "yaw_joint");
  ASSERT_EQ(hardware.on_init(params), hardware_interface::CallbackReturn::SUCCESS);
  ASSERT_EQ(hardware.on_activate(rclcpp_lifecycle::State()), hardware_interface::CallbackReturn::SUCCESS);
  run(650ms); ASSERT_TRUE(call(rearm));
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::POSITION_UNLOCKED));
  action_msgs::msg::GoalStatusArray statuses;
  action_msgs::msg::GoalStatus goal; goal.status = 2; goal.goal_info.goal_id.uuid[0] = 42;
  statuses.status_list.push_back(goal); goals->publish(statuses); run(40ms);
  ASSERT_TRUE(gate_goal(42));
  DirectDrive wrist; wrist.id = 2; wrist.mode = DirectDrive::SPEED; wrist.value = 5; wrist.request_id = 42;
  commands->publish(wrist); run(80ms);
  EXPECT_EQ(latest(2).data[0], 0xC1);
  EXPECT_EQ(latest(2).data[1], 0xF4);
  DirectDrive proximal = wrist; proximal.id = 1; commands->publish(proximal); run(50ms);
  EXPECT_EQ(latest(1).data[0], 0xC2);
  EXPECT_EQ(status.control_owner, chasmata_arm_real_driver::srv::ArmHandoff::Request::POSITION_UNLOCKED);
}
TEST_F(DirectDriveTest, RearmRevokesThePreviousDirectControlToken) {
  ASSERT_TRUE(call(rearm));
  auto future = rearm->async_send_request(std::make_shared<std_srvs::srv::Trigger::Request>());
  auto end = std::chrono::steady_clock::now() + 1s;
  while (future.wait_for(0s) != std::future_status::ready && std::chrono::steady_clock::now() < end) run(5ms);
  ASSERT_EQ(future.wait_for(0s), std::future_status::ready);
  ASSERT_TRUE(future.get()->success);
  command(DirectDrive::SPEED, 5);
  EXPECT_EQ(status.control_owner, 0u);
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::MANUAL, 43));
  command(DirectDrive::SPEED, 5);  // Old token 42 is still rejected.
  EXPECT_EQ(status.direct_request_ids[0], 0u);
  DirectDrive command_with_new_token; command_with_new_token.id = 1;
  command_with_new_token.mode = DirectDrive::SPEED; command_with_new_token.value = 5;
  command_with_new_token.request_id = 43;
  commands->publish(command_with_new_token); run(80ms);
  EXPECT_EQ(status.direct_request_ids[0], 43u);
  speed();
}
TEST_F(DirectDriveTest, OwnershipLeaseExpiryInhibitsEvenWithoutDirectCommands) {
  ASSERT_TRUE(call(rearm));
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::POSITION_LOCKED));
  send_lease = false;
  run(650ms);
  EXPECT_TRUE(status.motion_inhibited);
  EXPECT_EQ(status.control_owner, 0u);
  EXPECT_NE(status.reason.find("ownership lease"), std::string::npos);
}
TEST_F(DirectDriveTest, FeedbackLossThenLeaseExpiryRevokesOwnershipWithoutRearm) {
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::MANUAL));
  command(DirectDrive::SPEED, 5);
  speed();
  send_feedback = false;
  run(320ms);
  send_lease = false;
  run(600ms);
  send_feedback = true;
  run(120ms);
  EXPECT_FALSE(status.control_fault_latched);
  EXPECT_EQ(status.control_owner, 0u);
  stopped();
  send_lease = true;
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::MANUAL, 43));
  DirectDrive fresh;
  fresh.id = 1; fresh.mode = DirectDrive::SPEED; fresh.value = 5; fresh.request_id = 43;
  commands->publish(fresh);
  run(80ms);
  speed();
}
TEST_F(DirectDriveTest, HealthyStartupEnablesDirectDriveAtMeasuredFoldedPose) {
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::MANUAL));
  stopped();
  EXPECT_TRUE(status.motion_inhibited);
  auto states = hardware.export_state_interfaces();
  ASSERT_FALSE(states.empty());
  const auto position = states.front().get_optional<double>();
  ASSERT_TRUE(position.has_value());
  EXPECT_NEAR(*position, .5, .001);
  command(DirectDrive::SPEED, 5);
  speed();
}
TEST_F(DirectDriveTest, DirectCommandLeaseExpiresWithHealthyFeedback) {
  ASSERT_TRUE(call(rearm));
  command(DirectDrive::SPEED, 5);
  speed();
  run(300ms);
  stopped();
  EXPECT_TRUE(status.feedback_fresh);
  command(DirectDrive::SPEED, 5);
  speed();
}
TEST_F(DirectDriveTest, HeartbeatExpiryStopsAllJoints) {
  ASSERT_TRUE(call(rearm));
  send_heartbeat = false;
  run(550ms);
  stopped();
  EXPECT_FALSE(status.estop_clear);
  EXPECT_FALSE(call(rearm));
}
TEST_F(DirectDriveTest, FaultClearCannotResumeOldCommand) {
  ASSERT_TRUE(call(rearm));
  command(DirectDrive::SPEED, 5);
  fault = 1;
  run(30ms);
  stopped();
  EXPECT_FALSE(call(rearm));
  fault = 0;
  stopped();
  command(DirectDrive::SPEED, 5);
  speed();
}
TEST_F(DirectDriveTest, EveryReportedFaultBitStopsMotion) {
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::MANUAL));
  for (unsigned bit = 0; bit < 8; ++bit) {
    command(DirectDrive::SPEED, 5);
    speed();
    fault = 1u << bit;
    run(30ms);
    stopped();
    fault = 0;
    stopped();
  }
}
TEST_F(DirectDriveTest, EstopClearNeedsExplicitRearm) {
  ASSERT_TRUE(call(rearm));
  command(DirectDrive::SPEED, 5);
  stop = true;
  run(30ms);
  stopped();
  stop = false;
  run(600ms);
  command(DirectDrive::SPEED, 5);
  stopped();
  run(600ms);
  ASSERT_TRUE(call(rearm));
  command(DirectDrive::SPEED, 5);
  speed();
}
TEST_F(DirectDriveTest, EncoderTimeoutRecoversWithFreshFeedback) {
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::MANUAL));
  command(DirectDrive::SPEED, 5);
  speed();
  send_feedback = false;
  run(300ms);
  stopped();
  send_feedback = true;
  angle = 8192;
  stopped();
  EXPECT_TRUE(status.feedback_fresh);
  command(DirectDrive::SPEED, 5);
  speed();
}
TEST_F(DirectDriveTest, FoldedConfirmationRequiresActualMatchingPose) {
  stop = true;
  run(120ms);
  EXPECT_FALSE(call(folded));
}

TEST_F(DirectDriveTest, CapturedFoldMapsMotorTurnsToJointCoordinatesAndBack) {
  hardware.on_deactivate(rclcpp_lifecycle::State());
  for (const auto &joint : params.hardware_info.joints) {
    auto &p = params.hardware_info.hardware_parameters;
    p[joint.name + "_folded_reference_rad"] = joint.name == "joint_1" ? "1.0" : "0.5";
    p[joint.name + "_motor_turns_per_joint_turn"] = "-36";
  }
  ASSERT_EQ(hardware.on_init(params), hardware_interface::CallbackReturn::SUCCESS);
  ASSERT_EQ(hardware.on_activate(rclcpp_lifecycle::State()), hardware_interface::CallbackReturn::SUCCESS);
  stop = true;
  run(100ms);
  EXPECT_FALSE(call(folded)); // Missing A3, despite healthy wrapped feedback.
  publish_multi_turn = true;
  rpm100 = 3000;
  run(80ms);
  EXPECT_FALSE(call(folded)); // Joint is moving.
  rpm100 = 0;
  run(80ms);
  ASSERT_TRUE(call(folded));
  run(80ms);
  auto states = hardware.export_state_interfaces();
  EXPECT_DOUBLE_EQ(states[0].get_value(), 1.0);
  EXPECT_DOUBLE_EQ(states[2].get_value(), 0.5);
  stopped();
  stop = false;
  run(650ms);
  ASSERT_TRUE(call(rearm));
  run(40ms);
  chasmata_arm_real_driver::Motor motor;
  EXPECT_EQ(latest().data, motor.speed_control(1, 0).data);
  command(DirectDrive::SPEED, 1);
  EXPECT_EQ(latest().data, motor.speed_control(1, -36).data);
  // A complete motor revolution leaves the wrapped position unchanged.
  multi_turn_count += 16384;
  rpm100 = 600;
  run(40ms);
  EXPECT_NEAR(states[0].get_value(), 1.0 - 2 * M_PI / 36, 1e-9);
  EXPECT_NEAR(states[1].get_value(), -6 * 2 * M_PI / (60 * 36), 1e-9);
  command(DirectDrive::POSITION, states[0].get_value() * 180 / M_PI);
  EXPECT_EQ(latest().data, motor.position_counts(1, multi_turn_count).data);
  publish_multi_turn = false;
  run(300ms);
  stopped();
  publish_multi_turn = true;
  rpm100 = 0;
  run(650ms);
  EXPECT_TRUE(status.feedback_fresh);
  ASSERT_TRUE(call(rearm));
}
TEST_F(DirectDriveTest, OldStampedFeedbackDoesNotRenewFreshness) {
  ASSERT_TRUE(call(rearm));
  old_stamp = true;
  run(300ms);
  stopped();
  EXPECT_FALSE(status.feedback_fresh);
}
TEST_F(DirectDriveTest, InvalidEncoderPayloadOnlyStopsOnFeedbackTimeout) {
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::MANUAL));
  command(DirectDrive::POSITION, 35);
  angle = 20000;
  run(40ms);
  EXPECT_EQ(latest().data[0], 0xC2);
  run(250ms);
  stopped();
  EXPECT_FALSE(status.feedback_fresh);
}
TEST_F(DirectDriveTest, OverspeedRecoveryRequiresAllJointsWithinSpeedLimits) {
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::MANUAL));
  command(DirectDrive::SPEED, 5);
  rpm100 = 2000;
  run(40ms);
  stopped();
  rpm100 = 1000;
  run(60ms);
  command(DirectDrive::SPEED, 5);
  stopped();
  rpm100 = 800;
  run(60ms);
  command(DirectDrive::SPEED, 5);
  speed();
}
TEST_F(DirectDriveTest, CanErrorRequiresFreshFeedbackAndNewCommand) {
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::MANUAL));
  command(DirectDrive::SPEED, 5);
  can_msgs::msg::Frame f;
  f.is_error = true;
  feedback->publish(f);
  run(40ms);
  stopped();
  EXPECT_TRUE(status.feedback_fresh);
  command(DirectDrive::SPEED, 5);
  speed();
}
TEST_F(DirectDriveTest, TransientCanErrorsDoNotClearAnEstopLatch) {
  ASSERT_TRUE(call(rearm));
  stop = true;
  run(40ms);
  ASSERT_TRUE(status.control_fault_latched);
  can_msgs::msg::Frame frame;
  frame.is_error = true;
  feedback->publish(frame);
  run(40ms);
  EXPECT_FALSE(status.can_fault_latched);
  EXPECT_TRUE(status.control_fault_latched);
  EXPECT_FALSE(status.encoder_fault_latched);
  EXPECT_NE(status.reason.find("E-stop"), std::string::npos);
}
TEST_F(DirectDriveTest, InvalidCommandsDoNotReplaceValidCommand) {
  ASSERT_TRUE(call(rearm));
  command(DirectDrive::SPEED, 5);
  command(255, 1);
  speed();
  command(DirectDrive::SPEED, 5);
  command(DirectDrive::POSITION, std::numeric_limits<double>::quiet_NaN());
  speed();
  command(DirectDrive::SPEED, 5);
  command(DirectDrive::SPEED, 500);
  speed();
}
TEST_F(DirectDriveTest, PositionCommandIsRateLimited) {
  ASSERT_TRUE(call(rearm));
  frames.clear();
  command(DirectDrive::POSITION, 90);
  double previous = .5;
  unsigned samples = 0;
  for (const auto &f : frames) {
    if (f.id != 1 || f.data[0] != 0xC2)
      continue;
    const uint32_t raw = f.data[1] | (f.data[2] << 8);
    const double position = raw * 6.283185307 / 16384.0;
    EXPECT_LE(std::abs(position - previous), .0205);
    previous = position;
    ++samples;
  }
  EXPECT_GT(samples, 1u);
  EXPECT_LT(previous, 1.57);
}
TEST_F(DirectDriveTest, SpeedToPositionHoldStartsAtMeasuredPose) {
  ASSERT_TRUE(call(rearm));
  command(DirectDrive::SPEED, 5);
  speed();
  angle = 1540; // Jog from ~0.50 to ~0.59 rad under speed control.
  run(40ms);
  const double measured = angle * 6.283185307 / 16384.0;
  frames.clear();
  command(DirectDrive::POSITION, measured * 180.0 / 3.141592653589793);

  unsigned samples = 0;
  for (const auto &f : frames) {
    if (f.id != 1 || f.data[0] != 0xC2)
      continue;
    const uint32_t raw = uint32_t(f.data[1]) | (uint32_t(f.data[2]) << 8) |
                         (uint32_t(f.data[3]) << 16) |
                         (uint32_t(f.data[4]) << 24);
    const double position = raw * 6.283185307 / 16384.0;
    // Allow two encoder counts for the two position-frame conversions.
    EXPECT_NEAR(position, measured, 2 * 6.283185307 / 16384.0);
    ++samples;
  }
  EXPECT_GT(samples, 1u);
}
TEST_F(DirectDriveTest, SpeedToPositionReseedsOnceAndKeepsRateLimit) {
  ASSERT_TRUE(call(rearm));
  command(DirectDrive::SPEED, -5);
  ASSERT_EQ(latest().data[0], 0xC1);
  angle = 1069; // Jog from ~0.50 to ~0.41 rad under speed control.
  run(40ms);
  double previous = angle * 6.283185307 / 16384.0;
  frames.clear();
  command(DirectDrive::POSITION, -90);
  // Refresh the position command while feedback remains at the jogged pose.
  // This must continue the ramp, not reseed it on every position message.
  command(DirectDrive::POSITION, -90);

  unsigned samples = 0;
  for (const auto &f : frames) {
    if (f.id != 1 || f.data[0] != 0xC2)
      continue;
    const uint32_t bits = uint32_t(f.data[1]) | (uint32_t(f.data[2]) << 8) |
                          (uint32_t(f.data[3]) << 16) |
                          (uint32_t(f.data[4]) << 24);
    const int32_t raw = bits & 0x80000000U ? -1 - int32_t(~bits) : int32_t(bits);
    const double position = raw * 6.283185307 / 16384.0;
    EXPECT_LE(std::abs(position - previous), .0208);
    EXPECT_LE(position, previous);
    previous = position;
    ++samples;
  }
  EXPECT_GT(samples, 1u);
}
TEST_F(DirectDriveTest, ReleaseDoesNotResumeControllerTarget) {
  ASSERT_TRUE(call(rearm));
  command(DirectDrive::SPEED, 5);
  command(DirectDrive::CONTROLLER);
  stopped();
  command(DirectDrive::SPEED, 5);
  speed();
}
TEST_F(DirectDriveTest, ActiveTrajectoryRejectsDirectAndRearm) {
  ASSERT_TRUE(call(rearm));
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::POSITION_LOCKED));
  action_msgs::msg::GoalStatusArray a;
  action_msgs::msg::GoalStatus g;
  g.status = 2;
  g.goal_info.goal_id.uuid[0] = 42;
  a.status_list.push_back(g);
  goals->publish(a);
  run(30ms);
  ASSERT_TRUE(gate_goal(42));
  command(DirectDrive::SPEED, 5);
  EXPECT_EQ(latest().data[0], 0xC2);
  EXPECT_FALSE(call(rearm));
}

class StartupWithEstopTest : public DirectDriveTest {
protected:
  void SetUp() override {
    stop = true;
    DirectDriveTest::SetUp();
  }
};

TEST_F(StartupWithEstopTest, StartupWaitsForClearAndStationaryWithoutRearm) {
  stopped();
  EXPECT_FALSE(status.direct_ready);
  rpm100 = 1000;
  stop = false;
  run(160ms);
  EXPECT_FALSE(status.direct_ready);
  rpm100 = 0;
  run(100ms);
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::MANUAL));
  command(DirectDrive::SPEED, 5);
  speed();
}

class AmbiguousStartupTest : public StartupWithEstopTest {
protected:
  void SetUp() override {
    angle = 8192;
    StartupWithEstopTest::SetUp();
  }
};

TEST_F(AmbiguousStartupTest, FoldedConfirmationAllowsStartupWithoutRearm) {
  EXPECT_FALSE(status.feedback_fresh);
  ASSERT_TRUE(call(folded));
  stop = false;
  run(650ms);
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::MANUAL));
  command(DirectDrive::SPEED, 5);
  speed();
}

TEST_F(AmbiguousStartupTest, UnresolvedPositionAllowsOnlyDirectSpeed) {
  stop = false;
  run(650ms);
  EXPECT_FALSE(status.feedback_fresh);
  EXPECT_TRUE(status.direct_ready);
  EXPECT_FALSE(status.controller_ready);
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::MANUAL));
  command(DirectDrive::POSITION, 175);
  stopped();
  command(DirectDrive::SPEED, 5);
  speed();
}
TEST_F(DirectDriveTest, NonfiniteControllerTargetHoldsUntilNewGoal) {
  ASSERT_TRUE(call(rearm));
  ASSERT_TRUE(handoff_mode(chasmata_arm_real_driver::srv::ArmHandoff::Request::POSITION_LOCKED));
  action_msgs::msg::GoalStatusArray a;
  action_msgs::msg::GoalStatus g;
  g.status = 2;
  g.goal_info.goal_id.uuid[0] = 42;
  a.status_list.push_back(g);
  goals->publish(a);
  run(20ms);
  ASSERT_TRUE(gate_goal(42));
  run(40ms);
  const auto last_valid = latest();
  ASSERT_EQ(last_valid.data[0], 0xC2);
  auto interfaces = hardware.export_command_interfaces();
  ASSERT_TRUE(
      interfaces[0].set_value(std::numeric_limits<double>::quiet_NaN()));
  run(60ms);
  EXPECT_EQ(latest().data, last_valid.data);
  EXPECT_FALSE(status.control_fault_latched);
  ASSERT_TRUE(interfaces[0].set_value(0.7));
  run(40ms);
  EXPECT_EQ(latest().data, last_valid.data);
  EXPECT_FALSE(gate_goal(42));
  EXPECT_EQ(latest().data, last_valid.data);
  a.status_list.clear(); goals->publish(a); run(40ms);
  a.status_list.push_back(g); goals->publish(a); run(40ms);
  ASSERT_TRUE(gate_goal(42));
  run(100ms);
  EXPECT_NE(latest().data, last_valid.data);
}
TEST_F(DirectDriveTest, InvalidConfigurationRejected) {
  TestHardware h;
  auto invalid = params;
  invalid.hardware_info.hardware_parameters["joint_2_can_id"] = "1";
  EXPECT_EQ(h.on_init(invalid), hardware_interface::CallbackReturn::ERROR);
}
TEST_F(DirectDriveTest, DefaultConfigurationDisablesMotion) {
  hardware.on_deactivate(rclcpp_lifecycle::State());
  params.hardware_info.hardware_parameters.erase("motion_enabled");
  ASSERT_EQ(hardware.on_init(params),
            hardware_interface::CallbackReturn::SUCCESS);
  ASSERT_EQ(hardware.on_activate(rclcpp_lifecycle::State()),
            hardware_interface::CallbackReturn::SUCCESS);
  run(650ms);
  EXPECT_FALSE(call(rearm));
  command(DirectDrive::SPEED, 5);
  stopped();
}
TEST_F(DirectDriveTest, TeardownPublishesInactiveState) {
  hardware.on_deactivate(rclcpp_lifecycle::State());
  executor.spin_some();
  EXPECT_FALSE(status.hardware_active);
}
// Initialize ROS before the fixture's executor is constructed.
class RosEnvironment : public ::testing::Environment {
  void SetUp() override {
    if (!rclcpp::ok())
      rclcpp::init(0, nullptr);
  }
  void TearDown() override { rclcpp::shutdown(); }
};
static auto *const ros_environment =
    ::testing::AddGlobalTestEnvironment(new RosEnvironment);

TEST_F(DirectDriveTest, DirectSpeedCrossesUrdfLimitWithFreshFeedback) {
  ASSERT_TRUE(call(rearm));
  angle = 8400; // Just inside the URDF upper limit.
  run(60ms);
  command(DirectDrive::SPEED, 5);
  speed();
  angle = 8500; // Outside the URDF upper limit.
  command(DirectDrive::SPEED, 5);
  speed();
  EXPECT_TRUE(status.feedback_fresh);
  EXPECT_FALSE(status.controller_ready);
}

TEST(MotorProtocol, GdzV307CommandVectors) {
  chasmata_arm_real_driver::Motor motor;
  const auto speed = motor.speed_control(1, 100);
  EXPECT_EQ(speed.dlc, 5);
  EXPECT_EQ(speed.data, (std::array<uint8_t, 8>{0xc1,0x10,0x27,0,0,0,0,0}));
  const auto position = motor.position_control(1, 360);
  EXPECT_EQ(position.data, (std::array<uint8_t, 8>{0xc2,0,0x40,0,0,0,0,0}));
}

TEST(MotorProtocol, PreservesRawFaultBitsInStatus) {
  chasmata_arm_real_driver::Motor motor;
  can_msgs::msg::Frame frame;
  frame.id = 3;
  frame.data[7] = 0x84;
  const auto status = motor.read_status_2(frame);
  EXPECT_EQ(status.id, 3);
  EXPECT_EQ(status.fault_bits, 0x84);
}

TEST_F(DirectDriveTest, DirectDriveCanRecoverOutsideControllerWindow) {
  hardware.on_deactivate(rclcpp_lifecycle::State());
  hardware_interface::InterfaceInfo position;
  position.name = "position";
  position.min = "-0.4";
  position.max = "0.4";
  params.hardware_info.joints.front().command_interfaces.push_back(position);
  ASSERT_EQ(hardware.on_init(params), hardware_interface::CallbackReturn::SUCCESS);
  ASSERT_EQ(hardware.on_activate(rclcpp_lifecycle::State()),
            hardware_interface::CallbackReturn::SUCCESS);
  run(650ms); // Measured position is 0.5 rad.
  ASSERT_TRUE(call(rearm));
  EXPECT_FALSE(status.controller_ready);
  command(DirectDrive::SPEED, 5);
  speed();
  command(DirectDrive::POSITION, 35);
  run(200ms); // Past the speed lease, still within the position lease.
  auto frame = latest();
  ASSERT_EQ(frame.data[0], 0xC2);
  EXPECT_NEAR(frame.data[1] | (frame.data[2] << 8), 35 * 16384.0 / 360, 2);
  run(250ms);
  stopped();
  EXPECT_TRUE(status.feedback_fresh);
  run(600ms);
  ASSERT_TRUE(call(rearm));
  action_msgs::msg::GoalStatusArray goals_msg;
  action_msgs::msg::GoalStatus goal;
  goal.status = action_msgs::msg::GoalStatus::STATUS_EXECUTING;
  goals_msg.status_list.push_back(goal);
  goals->publish(goals_msg);
  stopped();
}

TEST_F(DirectDriveTest, DirectPositionTakesShortestTurnAcrossUrdfLimit) {
  ASSERT_TRUE(call(rearm));
  angle = 8100; // Just under +180 degrees.
  run(60ms);

  command(DirectDrive::POSITION, -170);
  auto frame = latest();
  ASSERT_EQ(frame.data[0], 0xC2);
  EXPECT_GT(frame.data[1] | (frame.data[2] << 8), 8100);
  EXPECT_EQ(frame.data[3], 0);
  EXPECT_EQ(frame.data[4], 0);

  angle = 8750; // Above +190 degrees, beyond the URDF limit.
  command(DirectDrive::POSITION, 190); // Equivalent to -170.
  frame = latest();
  ASSERT_EQ(frame.data[0], 0xC2);
  EXPECT_NEAR(frame.data[1] | (frame.data[2] << 8), 190 * 16384.0 / 360, 2);
  EXPECT_TRUE(status.feedback_fresh);
  EXPECT_FALSE(status.controller_ready);
}

TEST_F(DirectDriveTest, DirectPositionTakesNegativeTurnThroughEncoderZero) {
  ASSERT_TRUE(call(rearm));
  command(DirectDrive::POSITION, 350);
  auto frame = latest();
  ASSERT_EQ(frame.data[0], 0xC2);
  EXPECT_LT(frame.data[1] | (frame.data[2] << 8), 1304);

  angle = 16200; // Wrapped encoder sample just below zero.
  command(DirectDrive::POSITION, 350);
  run(220ms);
  frame = latest();
  ASSERT_EQ(frame.data[0], 0xC2);
  EXPECT_EQ(frame.data[3], 0xff);
  EXPECT_EQ(frame.data[4], 0xff);
  const int count = (frame.data[1] | (frame.data[2] << 8)) - 65536;
  EXPECT_NEAR(count, -10 * 16384.0 / 360, 2);
}
