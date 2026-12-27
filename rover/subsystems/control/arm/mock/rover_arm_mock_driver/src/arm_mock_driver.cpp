#include "rover_arm_mock_driver/rover_arm_mock_driver.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace rover_arm_mock_driver
{
namespace
{
constexpr std::array<const char *, 6> names{"base_joint", "shoulder_joint", "elbow_joint", "yaw_joint", "pitch_joint", "roll_joint"};
const std::map<std::string, std::pair<double, double>> limits{
  {"base_joint", {-3.228859116, 3.228859116}}, {"shoulder_joint", {-0.087266463, 3.228859116}},
  {"elbow_joint", {-0.087266463, 4.799655442}}, {"yaw_joint", {-1.658062789, 3.228859116}},
  {"pitch_joint", {-0.087266463, 3.752457891}}, {"roll_joint", {-3.228859116, 3.228859116}}};
}

ArmMockDriver::ArmMockDriver(const rclcpp::NodeOptions & options) : Node("rover_arm_mock_driver", options)
{
  for (const auto * name : names) positions_[name] = 0.0;
  state_pub_ = create_publisher<sensor_msgs::msg::JointState>("/arm/telemetry/joint_states", 10);
  rover_pub_ = create_publisher<rover_arm_interfaces::msg::ArmTelemetry>("/arm/telemetry/rover", 10);
  gui_pub_ = create_publisher<rover_arm_interfaces::msg::ArmTelemetry>("/arm/telemetry/gui", 10);
  status_pub_ = create_publisher<shared_telemetry_interfaces::msg::ArmControlStatus>(
    "/arm/control/status", rclcpp::QoS(1).reliable().transient_local());
  alerts_ = std::make_unique<shared_ecam_alerts::Reporter>(*this, "arm-faults");
  command_sub_ = create_subscription<sensor_msgs::msg::JointState>("/arm/driver/joint_commands", 10,
    [this](const sensor_msgs::msg::JointState & msg) { on_command(msg); });
  high_rate_sub_ = create_subscription<std_msgs::msg::Bool>("/arm/driver/high_rate_enabled", 10,
    [this](const std_msgs::msg::Bool & msg) { high_rate_enabled_ = msg.data; });
  fault_service_ = create_service<srv::SetFault>("/mock/arm/set_fault",
    [this](const std::shared_ptr<srv::SetFault::Request> request,
      std::shared_ptr<srv::SetFault::Response> response) { on_fault(request, response); });
  state_timer_ = create_wall_timer(std::chrono::milliseconds(100), [this] {
    publish_state();
    publish_telemetry(false);
  });
  publish_state();
}

void ArmMockDriver::on_command(const sensor_msgs::msg::JointState & command)
{
  if (command.position.empty() ||
    std::any_of(faults_.begin(), faults_.end(), [](std::uint8_t value) { return value != 0; })) return;
  std::map<std::string, double> requested;
  if (command.name.empty()) {
    if (command.position.size() != names.size()) return;
    for (size_t i = 0; i < names.size(); ++i) requested[names[i]] = command.position[i];
  } else {
    if (command.name.size() != command.position.size()) return;
    for (size_t i = 0; i < command.name.size(); ++i) {
      if (!limits.count(command.name[i]) || !std::isfinite(command.position[i]) || requested.count(command.name[i])) return;
      requested[command.name[i]] = command.position[i];
    }
  }
  if (std::any_of(requested.begin(), requested.end(), [](const auto & entry) {
    return !std::isfinite(entry.second);
  })) return;
  for (const auto & [name, value] : requested) {
    const auto [low, high] = limits.at(name);
    positions_[name] = std::clamp(value, low, high);
  }
  joint_commands_ = command;
  joint_commands_.header.stamp = now();
  last_command_ = std::chrono::steady_clock::now();
}

void ArmMockDriver::on_fault(const std::shared_ptr<srv::SetFault::Request> request,
  std::shared_ptr<srv::SetFault::Response> response)
{
  if (request->motor_id < 1 || request->motor_id > names.size()) {
    response->success = false;
    response->message = "motor_id must be between 1 and 6";
    return;
  }
  faults_[request->motor_id - 1] = request->fault_bits;
  response->success = true;
  response->message = request->fault_bits == 0 ? "Simulated fault cleared" : "Simulated fault applied";
  publish_telemetry(true);
}

void ArmMockDriver::publish_state()
{
  const auto now_steady = std::chrono::steady_clock::now();
  const auto previous_positions = joint_state_.position;
  const auto previous_velocities = velocities_;
  const double elapsed = last_state_ == std::chrono::steady_clock::time_point{} ? 0.0 :
    std::chrono::duration<double>(now_steady - last_state_).count();
  joint_state_ = sensor_msgs::msg::JointState{};
  joint_state_.header.stamp = now();
  for (size_t i = 0; i < names.size(); ++i) {
    const auto position = positions_.at(names[i]);
    joint_state_.name.emplace_back(names[i]);
    joint_state_.position.push_back(position);
    velocities_[i] = elapsed > 0.0 && previous_positions.size() == names.size() ?
      (position - previous_positions[i]) / elapsed : 0.0;
    accelerations_[i] = elapsed > 0.0 && previous_positions.size() == names.size() ?
      (velocities_[i] - previous_velocities[i]) / elapsed : 0.0;
    joint_state_.velocity.push_back(velocities_[i]);
  }
  last_state_ = now_steady;
  state_pub_->publish(joint_state_);
}

void ArmMockDriver::publish_telemetry(bool rover_update)
{
  using namespace std::chrono_literals;
  const auto steady_now = std::chrono::steady_clock::now();
  const bool rover_due = rover_update || last_rover_publish_ == std::chrono::steady_clock::time_point{} ||
    steady_now - last_rover_publish_ >= 1s;
  const bool feedback_fresh = last_state_ != std::chrono::steady_clock::time_point{} && steady_now - last_state_ < 500ms;
  const bool motor_safe = std::all_of(faults_.begin(), faults_.end(), [](std::uint8_t value) { return value == 0; });

  shared_telemetry_interfaces::msg::ArmControlStatus status;
  status.hardware_active = true;
  status.feedback_fresh = feedback_fresh;
  status.motor_status_safe = motor_safe;
  status.estop_clear = true;
  status.motion_inhibited = !motor_safe;
  status.control_fault_latched = !motor_safe;
  status.reason = motor_safe ? "Simulated arm ready" : "Simulated motor fault";
  status.joint_names.assign(names.begin(), names.end());
  status.joint_can_ids = {1, 2, 3, 4, 5, 6};
  status_pub_->publish(status);

  rover_arm_interfaces::msg::ArmTelemetry message;
  message.stamp = now();
  message.control_status = status;
  message.control_status_valid = true;
  message.control_status_age_ms = 0;
  message.joint_commands = joint_commands_;
  message.joint_commands_valid = !joint_commands_.name.empty() && !joint_commands_.position.empty();
  message.joint_commands_age_ms = message.joint_commands_valid ? static_cast<uint32_t>(std::min<int64_t>(UINT32_MAX,
    std::chrono::duration_cast<std::chrono::milliseconds>(steady_now - last_command_).count())) : UINT32_MAX;
  message.motor_telemetry_valid = true;
  message.motor_telemetry_age_ms = 0;
  for (size_t i = 0; i < names.size(); ++i) {
    rover_arm_interfaces::msg::MotorStat1 motor;
    motor.id = static_cast<int64_t>(i + 1);
    motor.temp = 30 + static_cast<int64_t>(i + 1);
    const double torque = 0.15 + 0.35 * std::cos(joint_state_.position[i]) +
      0.4 * accelerations_[i] + 0.6 * velocities_[i];
    motor.current = motor_safe && feedback_fresh ? std::abs(torque) * 2.0 : 0.0;
    motor.speed = velocities_[i] * 60.0 / (2.0 * 3.14159265358979323846);
    motor.angle = joint_state_.position[i] * 180.0 / 3.14159265358979323846;
    message.motor_status.push_back(motor);
    rover_arm_interfaces::msg::MotorStat2 detail;
    detail.id = static_cast<int64_t>(i + 1);
    detail.busc = motor.current * 0.8;
    detail.busv = 24.0;
    detail.mode = "SIMULATED";
    detail.fault_bits = faults_[i];
    message.motor_detail.push_back(detail);
    rover_arm_interfaces::msg::ArmCommand command;
    command.id = static_cast<uint32_t>(i + 1);
    command.mode = rover_arm_interfaces::msg::ArmCommand::POSITION;
    command.value = positions_.at(names[i]) * 180.0 / 3.14159265358979323846;
    message.direct_commands.push_back(command);
  }
  message.direct_commands_valid = message.joint_commands_valid;
  message.direct_commands_age_ms = message.joint_commands_age_ms;

  const bool motor_fault = !motor_safe;
  if (motor_fault) alerts_->raise("ARM_JOINT_FAULT"); else alerts_->clear("ARM_JOINT_FAULT");
  const bool overtemperature = std::any_of(faults_.begin(), faults_.end(), [](std::uint8_t value) { return (value & 0x04U) != 0; });
  if (overtemperature) alerts_->raise("ARM_OVERTEMPERATURE"); else alerts_->clear("ARM_OVERTEMPERATURE");
  if (motor_fault) alerts_->raise("ARM_CONTROL_FAULT"); else alerts_->clear("ARM_CONTROL_FAULT");

  if (rover_due) {
    rover_pub_->publish(message);
    last_rover_publish_ = steady_now;
  }
  if (high_rate_enabled_) gui_pub_->publish(message);
}
}  // namespace rover_arm_mock_driver
