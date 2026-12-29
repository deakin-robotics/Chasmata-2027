#include "chasmata_arm_real_driver/arm_hardware_interface.hpp"
#include <chrono>
#include <cmath>
#include <gtest/gtest.h>
#include <limits>
#include <thread>
#include <shared_arm_interfaces/msg/arm_joint_command.hpp>

using namespace std::chrono_literals;

class TestHardware : public chasmata_arm_real_driver::ArmHardwareInterface {
public:
  rclcpp::Node::SharedPtr node;
  rclcpp::Node::SharedPtr get_node() const override { return node; }
};

class ArmCommandTest : public ::testing::Test {
protected:
  TestHardware hardware;
  rclcpp::executors::SingleThreadedExecutor executor;
  rclcpp::Publisher<can_msgs::msg::Frame>::SharedPtr feedback;
  rclcpp::Publisher<shared_arm_interfaces::msg::ArmJointCommand>::SharedPtr commands;
  rclcpp::Publisher<std_msgs::msg::Bool>::SharedPtr estop;
  rclcpp::Subscription<can_msgs::msg::Frame>::SharedPtr tx;
  rclcpp::Subscription<shared_telemetry_interfaces::msg::ArmControlStatus>::SharedPtr status_sub;
  rclcpp::TimerBase::SharedPtr timer;
  shared_telemetry_interfaces::msg::ArmControlStatus status;
  std::vector<can_msgs::msg::Frame> frames;
  hardware_interface::HardwareComponentInterfaceParams params;
  bool stop{false};
  uint16_t encoder_count{0x0518};
  std::string margin_override;

  void SetUp() override {
    rclcpp::NodeOptions options;
    if (!margin_override.empty()) options.parameter_overrides({rclcpp::Parameter("speed_limit_margin_rad", std::stod(margin_override))});
    hardware.node = std::make_shared<rclcpp::Node>("arm_command_test", options);
    executor.add_node(hardware.node);
    params.hardware_info.name = "test_arm";
    params.hardware_info.type = "system";
    params.hardware_info.hardware_parameters = {{"can_interface", "can0"}, {"motion_enabled", "true"}};
    params.hardware_info.original_xml =
      R"(<robot name="arm"><link name="a"/><link name="b"/><link name="c"/>
      <joint name="joint_1" type="revolute"><parent link="a"/><child link="b"/><limit lower="-1.0" upper="1.0" effort="1" velocity="1"/></joint>
      <joint name="joint_2" type="revolute"><parent link="b"/><child link="c"/><limit lower="-1.0" upper="1.0" effort="1" velocity="1"/></joint></robot>)";
    for (unsigned id = 1; id <= 2; ++id) {
      hardware_interface::ComponentInfo joint;
      joint.name = "joint_" + std::to_string(id);
      params.hardware_info.joints.push_back(joint);
      params.hardware_info.hardware_parameters[joint.name + "_can_id"] = std::to_string(id);
      params.hardware_info.hardware_parameters[joint.name + "_folded_reference_rad"] = "0.0";
    }
    ASSERT_EQ(hardware.on_init(params), hardware_interface::CallbackReturn::SUCCESS);
    ASSERT_EQ(hardware.on_configure(rclcpp_lifecycle::State()), hardware_interface::CallbackReturn::SUCCESS);
    feedback = hardware.node->create_publisher<can_msgs::msg::Frame>("/socketcan_bridge/rx", 100);
    commands = hardware.node->create_publisher<shared_arm_interfaces::msg::ArmJointCommand>(
      "/arm/driver/joint_commands", 10);
    estop = hardware.node->create_publisher<std_msgs::msg::Bool>("/estop", 10);
    tx = hardware.node->create_subscription<can_msgs::msg::Frame>("/socketcan_bridge/tx", 100,
      [this](const can_msgs::msg::Frame &frame) {
        if (frame.dlc == 5 && (frame.data[0] == 0xC1 || frame.data[0] == 0xC2)) frames.push_back(frame);
      });
    status_sub = hardware.node->create_subscription<shared_telemetry_interfaces::msg::ArmControlStatus>(
      "/arm/control/status", 10, [this](const shared_telemetry_interfaces::msg::ArmControlStatus &message) { status = message; });
    ASSERT_EQ(hardware.on_activate(rclcpp_lifecycle::State()), hardware_interface::CallbackReturn::SUCCESS);
    timer = hardware.node->create_wall_timer(20ms, [this] {
      std_msgs::msg::Bool heartbeat; heartbeat.data = stop; estop->publish(heartbeat);
      for (unsigned id = 1; id <= 2; ++id) {
        can_msgs::msg::Frame frame;
        frame.id = id; frame.dlc = 8;
        const uint16_t count = id == 1 ? encoder_count : 0x0518;
        frame.data = {0xA4, 0, 0, 0, 0, 0, static_cast<uint8_t>(count & 0xff), static_cast<uint8_t>(count >> 8)};
        feedback->publish(frame);
        frame.data = {0xAE, 0x60, 0x09, 0, 0, 0, 0, 0};
        feedback->publish(frame);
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
    const auto end = std::chrono::steady_clock::now() + duration;
    do { cycle(); std::this_thread::sleep_for(5ms); }
    while (std::chrono::steady_clock::now() < end);
  }
  can_msgs::msg::Frame latest(uint32_t id, uint8_t command) const {
    for (auto frame = frames.rbegin(); frame != frames.rend(); ++frame)
      if (frame->id == id && frame->data[0] == command) return *frame;
    return can_msgs::msg::Frame{};
  }
  static int32_t speed_value(const can_msgs::msg::Frame &frame) {
    const uint32_t bits = uint32_t(frame.data[1]) | (uint32_t(frame.data[2]) << 8) |
      (uint32_t(frame.data[3]) << 16) | (uint32_t(frame.data[4]) << 24);
    return static_cast<int32_t>(bits);
  }
  void publish_velocity(const std::string &joint, double velocity) {
    shared_arm_interfaces::msg::ArmJointCommand command;
    command.velocity_joint_names = {joint}; command.velocities = {velocity};
    commands->publish(command);
  }
};

class RosEnvironment : public ::testing::Environment {
  void SetUp() override { if (!rclcpp::ok()) rclcpp::init(0, nullptr); }
  void TearDown() override { rclcpp::shutdown(); }
};
auto *const ros_environment = ::testing::AddGlobalTestEnvironment(new RosEnvironment);

TEST_F(ArmCommandTest, ExecutesPositionAndVelocityFromTheSharedCommandTopic) {
  publish_velocity("joint_1", 0.2);
  run(40ms);
  const auto speed = latest(1, 0xC1);
  EXPECT_EQ(speed.data[0], 0xC1);
  EXPECT_NE(speed_value(speed), 0);
  shared_arm_interfaces::msg::ArmJointCommand position;
  position.position_joint_names = {"joint_2"}; position.positions = {1.0};
  commands->publish(position);
  run(100ms);
  EXPECT_EQ(latest(2, 0xC2).data[0], 0xC2);
}

TEST_F(ArmCommandTest, VelocityCommandExpiresToZero) {
  publish_velocity("joint_1", 0.2);
  run(40ms);
  ASSERT_NE(speed_value(latest(1, 0xC1)), 0);
  run(300ms);
  EXPECT_EQ(speed_value(latest(1, 0xC1)), 0);
}

TEST_F(ArmCommandTest, BlocksOutwardSpeedNearBothLimitsButAllowsInwardSpeed) {
  encoder_count = static_cast<uint16_t>(0.95 * 16384.0 / (2.0 * M_PI));
  run(80ms);
  publish_velocity("joint_1", 0.2); run(60ms);
  EXPECT_GT(speed_value(latest(1, 0xC1)), 0);
  encoder_count = static_cast<uint16_t>(0.99 * 16384.0 / (2.0 * M_PI));
  run(80ms);
  publish_velocity("joint_1", 0.2); run(60ms);
  EXPECT_EQ(speed_value(latest(1, 0xC1)), 0);
  publish_velocity("joint_1", -0.2); run(60ms);
  EXPECT_LT(speed_value(latest(1, 0xC1)), 0);

  encoder_count = static_cast<uint16_t>((2.0 * M_PI - 0.99) * 16384.0 / (2.0 * M_PI));
  run(80ms);
  publish_velocity("joint_1", -0.2); run(60ms);
  EXPECT_EQ(speed_value(latest(1, 0xC1)), 0);
  publish_velocity("joint_1", 0.2); run(60ms);
  EXPECT_GT(speed_value(latest(1, 0xC1)), 0);
}

class ConfiguredMarginTest : public ArmCommandTest {
public:
  ConfiguredMarginTest() { margin_override = "0.08"; }
};

TEST_F(ConfiguredMarginTest, AppliesConfiguredMarginInsteadOfDefault) {
  EXPECT_FALSE(hardware.node->set_parameter(rclcpp::Parameter("speed_limit_margin_rad", 0.01)).successful);
  encoder_count = static_cast<uint16_t>(0.95 * 16384.0 / (2.0 * M_PI));
  run(80ms);
  publish_velocity("joint_1", 0.2); run(60ms);
  EXPECT_EQ(speed_value(latest(1, 0xC1)), 0);
  publish_velocity("joint_1", -0.2); run(60ms);
  EXPECT_LT(speed_value(latest(1, 0xC1)), 0);
}

TEST_F(ArmCommandTest, RejectsInvalidConfiguredMargins) {
  for (const auto & invalid : {rclcpp::Parameter("speed_limit_margin_rad", -0.01),
      rclcpp::Parameter("speed_limit_margin_rad", std::numeric_limits<double>::quiet_NaN()),
      rclcpp::Parameter("speed_limit_margin_rad", std::numeric_limits<double>::infinity()),
      rclcpp::Parameter("speed_limit_margin_rad", "invalid")}) {
    TestHardware other;
    rclcpp::NodeOptions options; options.parameter_overrides({invalid});
    other.node = std::make_shared<rclcpp::Node>("invalid_margin_test", options);
    ASSERT_EQ(other.on_init(params), hardware_interface::CallbackReturn::SUCCESS);
    EXPECT_EQ(other.on_configure(rclcpp_lifecycle::State()), hardware_interface::CallbackReturn::ERROR);
  }
}

TEST_F(ArmCommandTest, AcceptsIntegerZeroMargin) {
  TestHardware other;
  rclcpp::NodeOptions options;
  options.parameter_overrides({rclcpp::Parameter("speed_limit_margin_rad", 0)});
  other.node = std::make_shared<rclcpp::Node>("zero_margin_test", options);
  ASSERT_EQ(other.on_init(params), hardware_interface::CallbackReturn::SUCCESS);
  EXPECT_EQ(other.on_configure(rclcpp_lifecycle::State()), hardware_interface::CallbackReturn::SUCCESS);
}

TEST_F(ArmCommandTest, RejectsMalformedCommandWithoutApplyingItsValidSubset) {
  shared_arm_interfaces::msg::ArmJointCommand command;
  command.position_joint_names = {"joint_2"}; command.positions = {0.5};
  command.velocity_joint_names = {"joint_1"}; command.velocities = {2.0};
  commands->publish(command);
  run(80ms);
  EXPECT_EQ(latest(2, 0xC2).data[0], 0u);
}

TEST_F(ArmCommandTest, EStopStillInhibitsSharedTopicCommands) {
  publish_velocity("joint_1", 0.2);
  run(40ms);
  ASSERT_EQ(latest(1, 0xC1).data[0], 0xC1);
  stop = true;
  run(80ms);
  EXPECT_TRUE(status.motion_inhibited);
}

TEST_F(ArmCommandTest, NoLongerExposesHandoffOrTrajectoryGateServices) {
  const auto services = hardware.node->get_service_names_and_types();
  EXPECT_EQ(services.count("/arm/control/handoff"), 0u);
  EXPECT_EQ(services.count("/arm/control/trajectory_gate"), 0u);
}

