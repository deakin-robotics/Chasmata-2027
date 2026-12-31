#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <control_msgs/action/follow_joint_trajectory.hpp>
#include <gtest/gtest.h>
#include <rclcpp/executors/single_threaded_executor.hpp>
#include <rclcpp_action/rclcpp_action.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <sensor_msgs/msg/joy.hpp>
#include <std_msgs/msg/bool.hpp>
#include <std_msgs/msg/empty.hpp>
#include <std_msgs/msg/float64_multi_array.hpp>
#include <std_msgs/msg/int32_multi_array.hpp>
#include <rover_drivetrain_interfaces/msg/drivetrain_telemetry.hpp>
#include <std_msgs/msg/string.hpp>
#include <std_srvs/srv/trigger.hpp>
#include <shared_telemetry_interfaces/msg/fma_state.hpp>
#include <shared_telemetry_interfaces/msg/ecam_alert_source_snapshot.hpp>
#include <shared_arm_interfaces/msg/arm_joint_command.hpp>
#include <trajectory_msgs/msg/joint_trajectory_point.hpp>
#include <chasmata_arm_mock_driver/chasmata_arm_mock_driver.hpp>

#include "rover/rover_node.hpp"
#include "rover/drive_backend.hpp"

namespace
{
using namespace std::chrono_literals;
using Trajectory = control_msgs::action::FollowJointTrajectory;

class RoverIntegrationTest : public ::testing::Test
{
protected:
  static void SetUpTestSuite()
  {
    int argc = 0;
    rclcpp::init(argc, nullptr);
  }

  static void TearDownTestSuite() { rclcpp::shutdown(); }

  void SetUp() override
  {
    rover_ = make_rover();
    arm_driver_ = std::make_shared<chasmata_arm_mock_driver::ArmMockDriver>();
    client_ = std::make_shared<rclcpp::Node>("rover_integration_client");
    command_publisher_ = client_->create_publisher<shared_arm_interfaces::msg::ArmJointCommand>(
      "/arm/driver/joint_commands", 1);
    joy_publisher_ = client_->create_publisher<sensor_msgs::msg::Joy>("/arm/control/joy", 10);
    lock_publisher_ = client_->create_publisher<std_msgs::msg::Bool>("/arm/ik/orientation_lock", 10);
    arm_mode_publisher_ = client_->create_publisher<std_msgs::msg::String>("/fma/arm/request", 10);
    drive_mode_publisher_ = client_->create_publisher<std_msgs::msg::String>("/fma/drive/request", 10);
    drive_joy_publisher_ = client_->create_publisher<sensor_msgs::msg::Joy>("/drivetrain/control/joy", 10);
    fma_subscription_ = client_->create_subscription<shared_telemetry_interfaces::msg::FmaState>("/fma/state",
      rclcpp::QoS(1).reliable().transient_local(), [this](shared_telemetry_interfaces::msg::FmaState::SharedPtr message) {
        fma_.push_back(*message);
      });
    joint_subscription_ = client_->create_subscription<sensor_msgs::msg::JointState>("/arm/telemetry/joint_states", 10,
      [this](sensor_msgs::msg::JointState::SharedPtr message) { joints_.push_back(*message); });
    heartbeat_subscription_ = client_->create_subscription<std_msgs::msg::Empty>("/rover/heartbeat", 10,
      [this](std_msgs::msg::Empty::SharedPtr) { ++heartbeats_; });
    trajectory_client_ = rclcpp_action::create_client<Trajectory>(client_, "/arm_controller/follow_joint_trajectory");
    executor_.add_node(rover_);
    executor_.add_node(arm_driver_);
    executor_.add_node(client_);
    ASSERT_TRUE(wait_for([this] { return !fma_.empty() && !joints_.empty() && heartbeats_ > 0; }, 2s));
    ASSERT_TRUE(trajectory_client_->wait_for_action_server(2s));
  }

  virtual std::shared_ptr<rclcpp::Node> make_rover() { return rover::make_rover_node(); }

  void TearDown() override
  {
    executor_.remove_node(client_);
    if (rover_) executor_.remove_node(rover_);
    if (arm_driver_) executor_.remove_node(arm_driver_);
    client_.reset();
    rover_.reset();
  }

  bool wait_for(const std::function<bool()> & predicate, std::chrono::milliseconds timeout)
  {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
      executor_.spin_some();
      if (predicate()) return true;
      std::this_thread::sleep_for(10ms);
    }
    executor_.spin_some();
    return predicate();
  }

  const shared_telemetry_interfaces::msg::FmaState & latest_fma() const { return fma_.back(); }
  const sensor_msgs::msg::JointState & latest_joints() const { return joints_.back(); }
  double joint(const sensor_msgs::msg::JointState & state, const std::string & name) const
  {
    const auto found = std::find(state.name.begin(), state.name.end(), name);
    return state.position.at(static_cast<size_t>(std::distance(state.name.begin(), found)));
  }

  void request_arm_mode(const std::string & mode)
  {
    std_msgs::msg::String message;
    message.data = mode;
    arm_mode_publisher_->publish(message);
  }

  rclcpp::executors::SingleThreadedExecutor executor_;
  std::shared_ptr<rclcpp::Node> rover_, client_;
  std::shared_ptr<chasmata_arm_mock_driver::ArmMockDriver> arm_driver_;
  rclcpp::Publisher<shared_arm_interfaces::msg::ArmJointCommand>::SharedPtr command_publisher_;
  rclcpp::Publisher<sensor_msgs::msg::Joy>::SharedPtr joy_publisher_;
  rclcpp::Publisher<std_msgs::msg::Bool>::SharedPtr lock_publisher_;
  rclcpp::Publisher<std_msgs::msg::String>::SharedPtr arm_mode_publisher_;
  rclcpp::Publisher<std_msgs::msg::String>::SharedPtr drive_mode_publisher_;
  rclcpp::Publisher<sensor_msgs::msg::Joy>::SharedPtr drive_joy_publisher_;
  rclcpp::Subscription<shared_telemetry_interfaces::msg::FmaState>::SharedPtr fma_subscription_;
  rclcpp::Subscription<sensor_msgs::msg::JointState>::SharedPtr joint_subscription_;
  rclcpp::Subscription<std_msgs::msg::Empty>::SharedPtr heartbeat_subscription_;
  rclcpp_action::Client<Trajectory>::SharedPtr trajectory_client_;
  std::vector<shared_telemetry_interfaces::msg::FmaState> fma_;
  std::vector<sensor_msgs::msg::JointState> joints_;
  size_t heartbeats_{0};
};

// The default drive backend retains pending, delayed confirmation, and rejection behavior.
TEST_F(RoverIntegrationTest, MockSubsystemFaultsRaiseAndClearEcam)
{
  auto drive = client_->create_publisher<rover_drivetrain_interfaces::msg::DrivetrainTelemetry>("/drivetrain/telemetry/rover", 10);
  auto arm = client_->create_client<chasmata_arm_mock_driver::srv::SetFault>("/mock/arm/set_fault");
  std::vector<std::string> codes;
  auto alerts = client_->create_subscription<shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot>(
    "/ecam/alerts/source", rclcpp::QoS(1).reliable().transient_local(),
    [&](const shared_telemetry_interfaces::msg::EcamAlertSourceSnapshot & message) { if (message.source == "rover") codes = message.active_codes; });
  auto has = [&](const std::string & code) { return std::find(codes.begin(), codes.end(), code) != codes.end(); };
  rover_drivetrain_interfaces::msg::DrivetrainTelemetry drive_fault; drive_fault.wheels.resize(4);
  drive_fault.wheels[0].raw_fault_valid = true; drive_fault.wheels[0].raw_fault = 2;
  ASSERT_TRUE(wait_for([&] { return arm->service_is_ready(); }, 2s));
  auto set_fault = [&](std::uint8_t bits) {
    auto request = std::make_shared<chasmata_arm_mock_driver::srv::SetFault::Request>();
    request->motor_id = 1; request->fault_bits = bits;
    arm->async_send_request(request);
  };
  auto publish_until = [&](auto predicate) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < deadline) {
      drive->publish(drive_fault);
      if (wait_for(predicate, 20ms)) return true;
    }
    return predicate();
  };
  set_fault(4);
  ASSERT_TRUE(publish_until([&] { return has("DRIVE_FL_OVERTEMPERATURE") && has("ARM_OVERTEMPERATURE"); }));
  drive_fault.wheels[0].raw_fault = 0; set_fault(0);
  EXPECT_TRUE(publish_until([&] { return !has("DRIVE_FL_OVERTEMPERATURE") && !has("ARM_OVERTEMPERATURE"); }));
}

TEST_F(RoverIntegrationTest, MockArmTelemetryPublishesJointFeedback)
{
  std::vector<sensor_msgs::msg::JointState> arm_samples;
  auto arm_sub = client_->create_subscription<sensor_msgs::msg::JointState>("/arm/telemetry/joint_states", 10,
    [&](sensor_msgs::msg::JointState::SharedPtr message) { arm_samples.push_back(*message); });
  ASSERT_TRUE(wait_for([&] { return !arm_samples.empty(); }, 2s));
  EXPECT_EQ(arm_samples.back().name.size(), 6u);
}

TEST_F(RoverIntegrationTest, MockDriveUsesConfirmedModeAndRoverCommands)
{
  std_msgs::msg::Float64MultiArray command;
  auto sub = client_->create_subscription<std_msgs::msg::Float64MultiArray>("/drivetrain/driver/wheel_commands", 10,
    [&](const std_msgs::msg::Float64MultiArray & message) { command = message; });
  std_msgs::msg::String mode; mode.data = "MANUAL"; drive_mode_publisher_->publish(mode);
  ASSERT_TRUE(wait_for([this] { return latest_fma().drive.confirmed == "MANUAL"; }, 2s));
  sensor_msgs::msg::Joy joy; joy.axes = {0.9f, -0.9f, 0, 0, 0.25f, 0.75f}; joy.buttons.assign(4, 0);
  drive_joy_publisher_->publish(joy);
  ASSERT_TRUE(wait_for([&] { return command.data.size() == 4 && std::abs(command.data[0] - 0.25) < 1e-5; }, 2s));
  EXPECT_NEAR(command.data[2], 0.75, 1e-5);
  joy.buttons[3] = 1; drive_joy_publisher_->publish(joy);
  ASSERT_TRUE(wait_for([&] { return command.data.size() == 4 && command.data[0] == 0 && command.data[2] == 0; }, 1s));
  joy.buttons[3] = 0; drive_joy_publisher_->publish(joy);
  wait_for([] { return false; }, 100ms);
  EXPECT_EQ(command.data[0], 0);
  joy.axes[4] = 0; joy.axes[5] = 0; drive_joy_publisher_->publish(joy);
  wait_for([] { return false; }, 100ms);
  joy.axes[4] = 0.4f; joy.axes[5] = 0.6f; drive_joy_publisher_->publish(joy);
  ASSERT_TRUE(wait_for([&] { return command.data.size() == 4 && command.data[0] < -0.39; }, 2s));
  EXPECT_NEAR(command.data[2], -0.6, 1e-5);
  mode.data = "VELOCITY"; drive_mode_publisher_->publish(mode);
  ASSERT_TRUE(wait_for([this] { return latest_fma().drive.confirmed == "VELOCITY"; }, 2s));
  joy.axes = {0.0f, -0.5f, 0, 0, 0.9f, 0.1f}; drive_joy_publisher_->publish(joy);
  ASSERT_TRUE(wait_for([&] { return command.data.size() == 4 && std::abs(command.data[0] - 0.5) < 1e-5; }, 2s));
  EXPECT_NEAR(command.data[2], 0.5, 1e-5);
}

TEST_F(RoverIntegrationTest, DriveModesPreserveMockAcknowledgementAndRejection)
{
  std_msgs::msg::String request;
  request.data = " manual ";
  const auto start = std::chrono::steady_clock::now();
  drive_mode_publisher_->publish(request);
  ASSERT_TRUE(wait_for([this] { return latest_fma().drive.pending == "MANUAL"; }, 1s));
  EXPECT_TRUE(latest_fma().drive.confirmed.empty());
  ASSERT_TRUE(wait_for([this] { return latest_fma().drive.confirmed == "MANUAL"; }, 1s));
  EXPECT_GE(std::chrono::steady_clock::now() - start, 150ms);
  EXPECT_TRUE(latest_fma().drive.pending.empty());

  request.data = "INVALID";
  drive_mode_publisher_->publish(request);
  ASSERT_TRUE(wait_for([this] { return latest_fma().drive.rejected == "INVALID"; }, 1s));
  EXPECT_EQ(latest_fma().drive.confirmed, "MANUAL");
  ASSERT_TRUE(wait_for([this] { return latest_fma().drive.rejected.empty(); }, 1s));

  request.data = "VELOCITY";
  drive_mode_publisher_->publish(request);
  ASSERT_TRUE(wait_for([this] { return latest_fma().drive.pending == "VELOCITY"; }, 1s));
  request.data = "INVALID";
  drive_mode_publisher_->publish(request);
  ASSERT_TRUE(wait_for([this] { return latest_fma().drive.rejected == "INVALID"; }, 1s));
  wait_for([] { return false; }, 300ms);
  EXPECT_EQ(latest_fma().drive.confirmed, "MANUAL");
  EXPECT_TRUE(latest_fma().drive.pending.empty());
}

class TestDriveBackend : public rover::DriveBackend
{
public:
  void request_mode(const std::string & mode) override { requested = mode; result.reset(); }
  void cancel_mode_request() override { requested.clear(); result.reset(); }
  std::optional<bool> take_mode_result() override { auto value = result; result.reset(); return value; }
  void on_joy(const sensor_msgs::msg::Joy & joy) override { last_joy = joy; ++joy_count; }
  std::string requested;
  std::optional<bool> result;
  sensor_msgs::msg::Joy last_joy;
  size_t joy_count{0};
};

class TestArmBackend : public rover::ArmBackend
{
public:
  void request_mode(const std::string & mode) override { requested = mode; }
  void cancel_mode_request() override {}
  std::optional<bool> take_mode_result() override { return requested.empty() ? std::nullopt : std::optional<bool>(true); }
  void tick() override {}
  void on_joy(const sensor_msgs::msg::Joy &) override { ++joy_count; }
  std::string requested;
  size_t joy_count{0};
};

TEST_F(RoverIntegrationTest, InjectedFactoriesReceiveOverridesAndRejectMissingDependencies)
{
  auto factories = rover::production_backend_factories();
  rclcpp::NodeOptions options;
  options.parameter_overrides({rclcpp::Parameter("drive_backend", "custom-drive"),
    rclcpp::Parameter("arm_backend", "custom-arm"), rclcpp::Parameter("mode_ack_delay_ms", 250.0)});
  bool drive_called = false, arm_called = false;
  factories.drive = [&](rclcpp::Node &, const rover::DriveBackendConfig & config) -> rover::CreatedBackend<rover::DriveBackend> {
    drive_called = true;
    EXPECT_EQ(config.selection, "custom-drive");
    EXPECT_DOUBLE_EQ(config.ack_delay_seconds, 0.25);
    return {std::make_unique<TestDriveBackend>(), {false, false}};
  };
  factories.arm = [&](rclcpp::Node &, const rover::ArmBackendConfig & config) -> rover::CreatedBackend<rover::ArmBackend> {
    arm_called = true;
    EXPECT_EQ(config.selection, "custom-arm");
    EXPECT_DOUBLE_EQ(config.ack_delay_seconds, 0.25);
    return {std::make_unique<TestArmBackend>(), {false, false}};
  };
  auto node = rover::make_rover_node(options, factories);
  EXPECT_TRUE(drive_called);
  EXPECT_TRUE(arm_called);
  node.reset();
  auto missing = factories;
  missing.arm = {};
  EXPECT_THROW(rover::make_rover_node(options, missing), std::invalid_argument);
  missing = factories;
  missing.drive = [](rclcpp::Node &, const rover::DriveBackendConfig &) -> rover::CreatedBackend<rover::DriveBackend> {
    return {nullptr, {false, false}};
  };
  EXPECT_THROW(rover::make_rover_node(options, missing), std::invalid_argument);
  missing = factories;
  missing.arm = [](rclcpp::Node &, const rover::ArmBackendConfig &) -> rover::CreatedBackend<rover::ArmBackend> {
    return {nullptr, {false, false}};
  };
  EXPECT_THROW(rover::make_rover_node(options, missing), std::invalid_argument);
}

TEST_F(RoverIntegrationTest, InjectedArmAndDriveReceiveRequestsAndJoy)
{
  executor_.remove_node(rover_);
  rover_.reset();
  auto factories = rover::production_backend_factories();
  TestDriveBackend * drive = nullptr;
  TestArmBackend * arm = nullptr;
  factories.drive = [&](rclcpp::Node &, const rover::DriveBackendConfig &) -> rover::CreatedBackend<rover::DriveBackend> {
    auto backend = std::make_unique<TestDriveBackend>(); drive = backend.get();
    return {std::move(backend), {false, false}};
  };
  factories.arm = [&](rclcpp::Node &, const rover::ArmBackendConfig &) -> rover::CreatedBackend<rover::ArmBackend> {
    auto backend = std::make_unique<TestArmBackend>(); arm = backend.get();
    return {std::move(backend), {false, false}};
  };
  rover_ = rover::make_rover_node(rclcpp::NodeOptions{}, std::move(factories));
  executor_.add_node(rover_);
  ASSERT_TRUE(wait_for([&] { return arm_mode_publisher_->get_subscription_count() > 0 &&
    drive_mode_publisher_->get_subscription_count() > 0; }, 2s));
  std_msgs::msg::String request; request.data = "MANUAL";
  arm_mode_publisher_->publish(request); drive_mode_publisher_->publish(request);
  sensor_msgs::msg::Joy arm_joy; arm_joy.axes.assign(10, 0.0F);
  sensor_msgs::msg::Joy drive_joy; drive_joy.axes.assign(6, 0.0F);
  joy_publisher_->publish(arm_joy); drive_joy_publisher_->publish(drive_joy);
  EXPECT_TRUE(wait_for([&] { return arm->requested == "MANUAL" && drive->requested == "MANUAL" &&
    arm->joy_count > 0 && drive->joy_count > 0; }, 2s));
}

class InjectedDriveIntegrationTest : public RoverIntegrationTest
{
protected:
  std::shared_ptr<rclcpp::Node> make_rover() override
  {
    auto factories = rover::production_backend_factories();
    factories.drive = [this](rclcpp::Node &, const rover::DriveBackendConfig &) -> rover::CreatedBackend<rover::DriveBackend> {
      auto backend = std::make_unique<TestDriveBackend>();
      drive_ = backend.get();
      return {std::move(backend), {true, false}};
    };
    return rover::make_rover_node(rclcpp::NodeOptions{}, std::move(factories));
  }
  TestDriveBackend * drive_{};
};

// Rover Control routes validated input and waits for the injected backend's result.
TEST_F(InjectedDriveIntegrationTest, RoutesRequestsAndJoyAndHandlesBackendResults)
{
  std_msgs::msg::String request;
  request.data = "MANUAL";
  drive_mode_publisher_->publish(request);
  ASSERT_TRUE(wait_for([this] { return latest_fma().drive.pending == "MANUAL"; }, 1s));
  EXPECT_EQ(drive_->requested, "MANUAL");
  wait_for([] { return false; }, 250ms);
  EXPECT_TRUE(latest_fma().drive.confirmed.empty());
  drive_->result = true;
  ASSERT_TRUE(wait_for([this] { return latest_fma().drive.confirmed == "MANUAL"; }, 1s));

  sensor_msgs::msg::Joy joy;
  joy.axes = {0.5F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F};
  joy.buttons = {0, 1};
  drive_joy_publisher_->publish(joy);
  ASSERT_TRUE(wait_for([this] { return drive_->joy_count == 1; }, 1s));
  EXPECT_EQ(drive_->last_joy.axes, joy.axes);
  joy.axes[4] = -1.0F;
  drive_joy_publisher_->publish(joy);
  wait_for([] { return false; }, 200ms);
  EXPECT_EQ(drive_->joy_count, 1U);

  request.data = "VELOCITY";
  drive_mode_publisher_->publish(request);
  ASSERT_TRUE(wait_for([this] { return latest_fma().drive.pending == "VELOCITY"; }, 1s));
  drive_->result = false;
  ASSERT_TRUE(wait_for([this] { return latest_fma().drive.rejected == "VELOCITY"; }, 1s));
  EXPECT_EQ(latest_fma().drive.confirmed, "MANUAL");
  EXPECT_TRUE(latest_fma().drive.pending.empty());
}

// The node publishes heartbeat and joint states, applies limits, and acknowledges or rejects FMA requests.
TEST_F(RoverIntegrationTest, PublishesHeartbeatJointStateAndFmaAcknowledgement)
{
  EXPECT_EQ(latest_joints().name, std::vector<std::string>({"base_joint", "shoulder_joint", "elbow_joint", "yaw_joint", "pitch_joint", "roll_joint"}));
  shared_arm_interfaces::msg::ArmJointCommand command;
  command.position_joint_names = {"base_joint", "shoulder_joint"};
  command.positions = {0.4, 9.0};
  command_publisher_->publish(command);
  ASSERT_TRUE(wait_for([this] { return joint(latest_joints(), "base_joint") == 0.4; }, 1s));
  ASSERT_TRUE(wait_for([this] { return std::abs(joint(latest_joints(), "shoulder_joint") - 3.2288) < 1e-9; }, 5s));
  EXPECT_NEAR(joint(latest_joints(), "shoulder_joint"), 3.2288, 1e-9);

  request_arm_mode("position");
  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.pending == "POSITION"; }, 1s));
  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.confirmed == "POSITION"; }, 1s));
  request_arm_mode("invalid");
  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.rejected == "INVALID"; }, 1s));
}

TEST_F(RoverIntegrationTest, MockRecoveryRespondsWithoutSelectingAMode)
{
  auto recovery = client_->create_client<std_srvs::srv::Trigger>("/arm/rearm");
  ASSERT_TRUE(recovery->wait_for_service(2s));
  const auto before = latest_fma().arm.confirmed;
  auto future = recovery->async_send_request(std::make_shared<std_srvs::srv::Trigger::Request>());
  ASSERT_TRUE(wait_for([&] { return future.wait_for(0s) == std::future_status::ready; }, 2s));
  EXPECT_TRUE(future.get()->success);
  EXPECT_EQ(latest_fma().arm.confirmed, before);
}

// Manual joystick input moves the arm; Position wrist input works only when orientation is unlocked.
TEST_F(RoverIntegrationTest, AppliesManualAndUnlockedPositionJoystickMappings)
{
  request_arm_mode("MANUAL");
  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.confirmed == "MANUAL"; }, 1s));
  const auto initial_base = joint(latest_joints(), "base_joint");
  sensor_msgs::msg::Joy joy;
  joy.axes.assign(10, 0.0F);
  joy.axes[0] = 1.0F;
  joy.buttons.assign(5, 0);
  joy_publisher_->publish(joy);
  ASSERT_TRUE(wait_for([this, initial_base] { return joint(latest_joints(), "base_joint") > initial_base; }, 1s));

  request_arm_mode("POSITION");
  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.confirmed == "POSITION"; }, 1s));
  const auto before_yaw = joint(latest_joints(), "yaw_joint");
  joy.axes[0] = 0.0F;
  joy.axes[6] = 1.0F;
  joy_publisher_->publish(joy);
  ASSERT_TRUE(wait_for([this, before_yaw] { return joint(latest_joints(), "yaw_joint") > before_yaw; }, 1s));
  std_msgs::msg::Bool locked;
  locked.data = true;
  lock_publisher_->publish(locked);
  wait_for([] { return false; }, 100ms);
  const auto locked_yaw = joint(latest_joints(), "yaw_joint");
  joy_publisher_->publish(joy);
  wait_for([] { return false; }, 150ms);
  EXPECT_DOUBLE_EQ(joint(latest_joints(), "yaw_joint"), locked_yaw);
}

// Trajectories provide feedback, complete or cancel, and reject partial goals when orientation is locked.
TEST_F(RoverIntegrationTest, ValidatesExecutesAndCancelsTrajectories)
{
  request_arm_mode("POSITION");
  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.confirmed == "POSITION"; }, 2s));
  auto make_goal = [](double seconds, double target) {
    Trajectory::Goal goal;
    goal.trajectory.joint_names = {"base_joint", "shoulder_joint", "elbow_joint"};
    trajectory_msgs::msg::JointTrajectoryPoint point;
    point.positions = {target, 0.2, 0.3};
    point.time_from_start.sec = static_cast<int32_t>(seconds);
    point.time_from_start.nanosec = static_cast<uint32_t>((seconds - static_cast<int>(seconds)) * 1e9);
    goal.trajectory.points.push_back(point);
    return goal;
  };
  size_t feedback_count = 0;
  rclcpp_action::Client<Trajectory>::SendGoalOptions options;
  options.feedback_callback = [&feedback_count](auto, const std::shared_ptr<const Trajectory::Feedback>) { ++feedback_count; };
  auto goal_future = trajectory_client_->async_send_goal(make_goal(0.2, 0.3), options);
  ASSERT_TRUE(wait_for([&goal_future] { return goal_future.wait_for(0s) == std::future_status::ready; }, 1s));
  auto goal_handle = goal_future.get();
  ASSERT_NE(goal_handle, nullptr);
  auto result_future = trajectory_client_->async_get_result(goal_handle);
  ASSERT_TRUE(wait_for([&result_future] { return result_future.wait_for(0s) == std::future_status::ready; }, 2s));
  EXPECT_EQ(result_future.get().code, rclcpp_action::ResultCode::SUCCEEDED);
  EXPECT_GT(feedback_count, 0U);
  ASSERT_TRUE(wait_for([this] {
    const auto & state = latest_joints();
    return joint(state, "base_joint") == 0.3 &&
      state.velocity.size() == state.name.size() &&
      state.velocity[0] == 0.0 && state.velocity[1] == 0.0 && state.velocity[2] == 0.0;
  }, 1s));

  auto long_goal = trajectory_client_->async_send_goal(make_goal(4.0, 0.6));
  ASSERT_TRUE(wait_for([&long_goal] { return long_goal.wait_for(0s) == std::future_status::ready; }, 1s));
  auto long_handle = long_goal.get();
  ASSERT_NE(long_handle, nullptr);
  const auto heartbeat_count = heartbeats_;
  ASSERT_TRUE(wait_for([this, heartbeat_count] { return heartbeats_ > heartbeat_count; }, 2s));
  auto recovery = client_->create_client<std_srvs::srv::Trigger>("/arm/rearm");
  ASSERT_TRUE(recovery->wait_for_service(1s));
  auto recovery_result = recovery->async_send_request(std::make_shared<std_srvs::srv::Trigger::Request>());
  ASSERT_TRUE(wait_for([&] { return recovery_result.wait_for(0s) == std::future_status::ready; }, 1s));
  EXPECT_FALSE(recovery_result.get()->success);
  auto cancel_future = trajectory_client_->async_cancel_goal(long_handle);
  ASSERT_TRUE(wait_for([&cancel_future] { return cancel_future.wait_for(0s) == std::future_status::ready; }, 1s));
  auto cancelled_result = trajectory_client_->async_get_result(long_handle);
  ASSERT_TRUE(wait_for([&cancelled_result] { return cancelled_result.wait_for(0s) == std::future_status::ready; }, 2s));
  EXPECT_EQ(cancelled_result.get().code, rclcpp_action::ResultCode::CANCELED);
  ASSERT_TRUE(wait_for([this] {
    const auto & state = latest_joints();
    return state.velocity.size() == state.name.size() &&
      state.velocity[0] == 0.0 && state.velocity[1] == 0.0 && state.velocity[2] == 0.0;
  }, 1s));

  std_msgs::msg::Bool locked;
  locked.data = true;
  lock_publisher_->publish(locked);
  auto invalid_goal = trajectory_client_->async_send_goal(make_goal(0.2, 0.1));
  ASSERT_TRUE(wait_for([&invalid_goal] { return invalid_goal.wait_for(0s) == std::future_status::ready; }, 1s));
  auto invalid_handle = invalid_goal.get();
  ASSERT_NE(invalid_handle, nullptr);
  auto invalid_result = trajectory_client_->async_get_result(invalid_handle);
  ASSERT_TRUE(wait_for([&invalid_result] { return invalid_result.wait_for(0s) == std::future_status::ready; }, 1s));
  EXPECT_EQ(invalid_result.get().code, rclcpp_action::ResultCode::ABORTED);
}

// Destroying the node stops its active trajectory worker promptly.
TEST_F(RoverIntegrationTest, StopsTrajectoryWorkersWhenNodeIsDestroyed)
{
  request_arm_mode("POSITION");
  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.confirmed == "POSITION"; }, 2s));
  Trajectory::Goal goal;
  goal.trajectory.joint_names = {"base_joint"};
  trajectory_msgs::msg::JointTrajectoryPoint point;
  point.positions = {0.6};
  point.time_from_start.sec = 30;
  goal.trajectory.points.push_back(point);
  auto first = trajectory_client_->async_send_goal(goal);
  ASSERT_TRUE(wait_for([&first] { return first.wait_for(0s) == std::future_status::ready; }, 2s));
  ASSERT_NE(first.get(), nullptr);
  auto second = trajectory_client_->async_send_goal(goal);
  ASSERT_TRUE(wait_for([&second] { return second.wait_for(0s) == std::future_status::ready; }, 2s));
  EXPECT_EQ(second.get(), nullptr);
  ASSERT_TRUE(wait_for([this] { return joint(latest_joints(), "base_joint") > 0.0; }, 2s));
  executor_.remove_node(rover_);
  const auto start = std::chrono::steady_clock::now();
  rover_.reset();
  EXPECT_LT(std::chrono::steady_clock::now() - start, 2s);
}

TEST_F(RoverIntegrationTest, StowsSequentiallyFromJ6ToJ1AndConfirmsStowed)
{
  // Move base_joint, shoulder_joint, and roll_joint away from 0.0 rad first.
  shared_arm_interfaces::msg::ArmJointCommand setup_cmd;
  setup_cmd.position_joint_names = {"base_joint", "shoulder_joint", "roll_joint"};
  setup_cmd.positions = {0.5, 0.5, 0.5};
  ASSERT_TRUE(wait_for([&] {
    command_publisher_->publish(setup_cmd);
    const auto & s = latest_joints();
    return std::abs(joint(s, "base_joint") - 0.5) < 0.03 &&
           std::abs(joint(s, "shoulder_joint") - 0.5) < 0.03 &&
           std::abs(joint(s, "roll_joint") - 0.5) < 0.03;
  }, 3s));

  bool saw_roll_zero_while_base_held = false;
  bool saw_shoulder_zero_before_clearance = false;
  bool saw_shoulder_clearance_before_base_zero = false;
  bool saw_base_zero_while_shoulder_at_clearance = false;
  bool saw_shoulder_zero_after_base_zero = false;
  constexpr double kHalfPi = 1.5707963267948966;
  auto cmd_sub = client_->create_subscription<shared_arm_interfaces::msg::ArmJointCommand>(
    "/arm/driver/joint_commands", 10,
    [&](const shared_arm_interfaces::msg::ArmJointCommand & msg) {
      double roll_cmd = 999.0;
      double shoulder_cmd = 999.0;
      double base_cmd = 999.0;
      for (size_t i = 0; i < msg.position_joint_names.size(); ++i) {
        if (msg.position_joint_names[i] == "roll_joint") roll_cmd = msg.positions[i];
        if (msg.position_joint_names[i] == "shoulder_joint") shoulder_cmd = msg.positions[i];
        if (msg.position_joint_names[i] == "base_joint") base_cmd = msg.positions[i];
      }
      if (roll_cmd == 0.0 && std::abs(base_cmd - 0.5) < 0.05) {
        saw_roll_zero_while_base_held = true;
      }
      if (!saw_shoulder_clearance_before_base_zero && shoulder_cmd == 0.0) {
        saw_shoulder_zero_before_clearance = true;
      }
      if (std::abs(shoulder_cmd - kHalfPi) < 0.05 && std::abs(base_cmd - 0.5) < 0.05) {
        saw_shoulder_clearance_before_base_zero = true;
      }
      if (base_cmd == 0.0 && std::abs(shoulder_cmd - kHalfPi) < 0.05) {
        saw_base_zero_while_shoulder_at_clearance = true;
      }
      if (saw_base_zero_while_shoulder_at_clearance && base_cmd == 0.0 && shoulder_cmd == 0.0) {
        saw_shoulder_zero_after_base_zero = true;
      }
    });

  request_arm_mode("STOWED");
  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.confirmed == "STOWED"; }, 12s));
  EXPECT_TRUE(saw_roll_zero_while_base_held);
  EXPECT_FALSE(saw_shoulder_zero_before_clearance);
  EXPECT_TRUE(saw_shoulder_clearance_before_base_zero);
  EXPECT_TRUE(saw_base_zero_while_shoulder_at_clearance);
  EXPECT_TRUE(saw_shoulder_zero_after_base_zero);
  const auto & s = latest_joints();
  EXPECT_NEAR(joint(s, "roll_joint"), 0.0, 0.04);
  EXPECT_NEAR(joint(s, "shoulder_joint"), 0.0, 0.04);
  EXPECT_NEAR(joint(s, "base_joint"), 0.0, 0.04);
}

TEST_F(RoverIntegrationTest, CancelsStowMidSequenceWhenManualRequested)
{
  shared_arm_interfaces::msg::ArmJointCommand setup_cmd;
  setup_cmd.position_joint_names = {"base_joint", "roll_joint"};
  setup_cmd.positions = {0.8, 0.8};
  ASSERT_TRUE(wait_for([&] {
    command_publisher_->publish(setup_cmd);
    const auto & s = latest_joints();
    return std::abs(joint(s, "base_joint") - 0.8) < 0.03 &&
           std::abs(joint(s, "roll_joint") - 0.8) < 0.03;
  }, 3s));

  request_arm_mode("STOWED");
  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.pending == "STOWED"; }, 2s));
  request_arm_mode("MANUAL");
  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.confirmed == "MANUAL"; }, 2s));
  EXPECT_GT(std::abs(joint(latest_joints(), "base_joint")), 0.2);
}

TEST_F(RoverIntegrationTest, RejectsStowWhenArmDriverReportsFault)
{
  auto fault_client = client_->create_client<chasmata_arm_mock_driver::srv::SetFault>("/mock/arm/set_fault");
  ASSERT_TRUE(fault_client->wait_for_service(2s));
  auto req = std::make_shared<chasmata_arm_mock_driver::srv::SetFault::Request>();
  req->motor_id = 1;
  req->fault_bits = 4;
  auto fut = fault_client->async_send_request(req);
  ASSERT_TRUE(wait_for([&] { return fut.wait_for(0s) == std::future_status::ready; }, 2s));
  std::this_thread::sleep_for(100ms);

  request_arm_mode("STOWED");
  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.rejected == "STOWED"; }, 3s));
}

TEST_F(RoverIntegrationTest, IgnoresJoystickWhileStowIsActive)
{
  request_arm_mode("MANUAL");
  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.confirmed == "MANUAL"; }, 2s));

  shared_arm_interfaces::msg::ArmJointCommand setup_cmd;
  setup_cmd.position_joint_names = {"roll_joint"};
  setup_cmd.positions = {0.4};
  ASSERT_TRUE(wait_for([&] {
    command_publisher_->publish(setup_cmd);
    return std::abs(joint(latest_joints(), "roll_joint") - 0.4) < 0.03;
  }, 3s));

  request_arm_mode("STOWED");
  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.pending == "STOWED"; }, 2s));

  bool saw_nonzero_velocity_during_stow = false;
  auto cmd_sub = client_->create_subscription<shared_arm_interfaces::msg::ArmJointCommand>(
    "/arm/driver/joint_commands", 10,
    [&](const shared_arm_interfaces::msg::ArmJointCommand & msg) {
      for (double v : msg.velocities) {
        if (std::abs(v) > 1e-6) saw_nonzero_velocity_during_stow = true;
      }
    });

  sensor_msgs::msg::Joy joy;
  joy.axes = {0.8f, 0.8f, 0.0f, 0.0f, 0.8f, 0.0f, 0.8f, 0.8f, 0.0f, 0.5f};
  joy.buttons = {0, 0, 0, 0, 0};
  ASSERT_TRUE(wait_for([&] {
    joy_publisher_->publish(joy);
    return latest_fma().arm.confirmed == "STOWED";
  }, 12s));
  EXPECT_FALSE(saw_nonzero_velocity_during_stow);
  EXPECT_NEAR(joint(latest_joints(), "roll_joint"), 0.0, 0.04);
}

TEST_F(RoverIntegrationTest, RestoresPositionAuthorityAfterCanceledStowFromPosition)
{
  request_arm_mode("POSITION");
  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.confirmed == "POSITION"; }, 2s));

  shared_arm_interfaces::msg::ArmJointCommand setup_cmd;
  setup_cmd.position_joint_names = {"base_joint", "roll_joint"};
  setup_cmd.positions = {0.6, 0.6};
  ASSERT_TRUE(wait_for([&] {
    command_publisher_->publish(setup_cmd);
    const auto & s = latest_joints();
    return std::abs(joint(s, "base_joint") - 0.6) < 0.03 &&
           std::abs(joint(s, "roll_joint") - 0.6) < 0.03;
  }, 3s));

  request_arm_mode("STOWED");
  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.pending == "STOWED"; }, 2s));
  request_arm_mode("POSITION");
  ASSERT_TRUE(wait_for([this] {
    return latest_fma().arm.confirmed == "POSITION" && latest_fma().arm.pending.empty();
  }, 2s));

  ASSERT_TRUE(trajectory_client_->wait_for_action_server(2s));
  control_msgs::action::FollowJointTrajectory::Goal goal;
  goal.trajectory.joint_names = {"base_joint"};
  trajectory_msgs::msg::JointTrajectoryPoint pt;
  pt.positions = {joint(latest_joints(), "base_joint")};
  pt.time_from_start = rclcpp::Duration::from_seconds(0.1);
  goal.trajectory.points.push_back(pt);
  auto future = trajectory_client_->async_send_goal(goal);
  ASSERT_TRUE(wait_for([&future] { return future.wait_for(0s) == std::future_status::ready; }, 2s));
  EXPECT_NE(future.get(), nullptr);
}

TEST_F(RoverIntegrationTest, StopsStowCommandsWhenCancelingBackIntoManual)
{
  request_arm_mode("MANUAL");
  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.confirmed == "MANUAL"; }, 2s));

  shared_arm_interfaces::msg::ArmJointCommand setup_cmd;
  setup_cmd.position_joint_names = {"roll_joint"};
  setup_cmd.positions = {1.0};
  ASSERT_TRUE(wait_for([&] {
    command_publisher_->publish(setup_cmd);
    return std::abs(joint(latest_joints(), "roll_joint") - 1.0) < 0.03;
  }, 3s));

  request_arm_mode("STOWED");
  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.pending == "STOWED"; }, 2s));
  // Cancel back into MANUAL (same mode as before stow started).
  request_arm_mode("MANUAL");
  ASSERT_TRUE(wait_for([this] {
    return latest_fma().arm.confirmed == "MANUAL" && latest_fma().arm.pending.empty();
  }, 2s));

  // Verify the roll_joint stops moving rather than continuing all the way to 0.0.
  const double pos_after_cancel = joint(latest_joints(), "roll_joint");
  std::this_thread::sleep_for(400ms);
  EXPECT_NEAR(joint(latest_joints(), "roll_joint"), pos_after_cancel, 0.05);
  EXPECT_GT(joint(latest_joints(), "roll_joint"), 0.2);
}

TEST_F(RoverIntegrationTest, OrientationLockToggleDoesNotOrphanActiveStow)
{
  shared_arm_interfaces::msg::ArmJointCommand setup_cmd;
  setup_cmd.position_joint_names = {"roll_joint"};
  setup_cmd.positions = {0.4};
  ASSERT_TRUE(wait_for([&] {
    command_publisher_->publish(setup_cmd);
    return std::abs(joint(latest_joints(), "roll_joint") - 0.4) < 0.03;
  }, 3s));

  auto lock_pub = client_->create_publisher<std_msgs::msg::Bool>("/arm/ik/orientation_lock", 10);
  request_arm_mode("STOWED");
  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.pending == "STOWED"; }, 2s));

  std_msgs::msg::Bool lock_msg;
  lock_msg.data = true;
  lock_pub->publish(lock_msg);

  ASSERT_TRUE(wait_for([this] { return latest_fma().arm.confirmed == "STOWED"; }, 12s));
  EXPECT_NEAR(joint(latest_joints(), "roll_joint"), 0.0, 0.04);
}
}  // namespace
