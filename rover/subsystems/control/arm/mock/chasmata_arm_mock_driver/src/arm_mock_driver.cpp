#include "chasmata_arm_mock_driver/chasmata_arm_mock_driver.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>
#include <stdexcept>
#include <string>
#include <urdf/model.h>
#include <ament_index_cpp/get_package_share_directory.hpp>

namespace chasmata_arm_mock_driver
{
namespace
{
struct JointDescription
{
  std::string name;
  double lower;
  double upper;
  double max_velocity;
  uint32_t can_id{0};
};

std::vector<JointDescription> load_joint_descriptions(const std::string & path)
{
  urdf::Model model;
  if (!model.initFile(path)) {
    throw std::runtime_error("Unable to parse mock arm URDF: " + path);
  }

  std::vector<JointDescription> joints;
  for (const auto & [name, joint] : model.joints_) {
    if (joint->type == urdf::Joint::FIXED) continue;
    if (!joint->limits || !std::isfinite(joint->limits->lower) ||
      !std::isfinite(joint->limits->upper) || joint->limits->lower >= joint->limits->upper ||
      !std::isfinite(joint->limits->velocity) || joint->limits->velocity <= 0.0)
    {
      throw std::runtime_error("Mock arm URDF has invalid position or velocity limits for joint " + name);
    }
    joints.push_back({name, joint->limits->lower, joint->limits->upper, joint->limits->velocity});
  }
  if (joints.empty()) throw std::runtime_error("Mock arm URDF contains no limited movable joints: " + path);

  // CAN IDs are ros2_control hardware parameters rather than standard URDF joint fields.
  // Read the same joint-name-to-ID entries the real driver reads from its hardware parameters.
  std::ifstream file(path);
  if (!file.is_open()) throw std::runtime_error("Unable to read mock arm URDF: " + path);
  const std::string xml((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  const std::regex can_param(R"(<param\s+name="([A-Za-z0-9_]+)_can_id"\s*>\s*(0[xX][0-9A-Fa-f]+|[0-9]+)\s*</param>)");
  std::map<std::string, uint32_t> can_ids;
  for (std::sregex_iterator it(xml.begin(), xml.end(), can_param), end; it != end; ++it) {
    const auto joint_name = (*it)[1].str();
    const auto value = std::stoul((*it)[2].str(), nullptr, 0);
    if (value == 0 || value > UINT32_MAX || !can_ids.emplace(joint_name, static_cast<uint32_t>(value)).second) {
      throw std::runtime_error("Mock arm URDF has an invalid or duplicate CAN ID for joint " + joint_name);
    }
  }
  if (!can_ids.empty()) {
    if (can_ids.size() != joints.size()) {
      throw std::runtime_error("Mock arm URDF must define CAN IDs for every movable joint or none");
    }
    std::set<uint32_t> unique_ids;
    for (auto & joint : joints) {
      const auto found = can_ids.find(joint.name);
      if (found == can_ids.end() || !unique_ids.insert(found->second).second) {
        throw std::runtime_error("Mock arm URDF has missing or duplicate CAN IDs for movable joints");
      }
      joint.can_id = found->second;
    }
    std::sort(joints.begin(), joints.end(), [](const auto & lhs, const auto & rhs) {
      return lhs.can_id < rhs.can_id;
    });
  } else {
    for (size_t i = 0; i < joints.size(); ++i) joints[i].can_id = static_cast<uint32_t>(i + 1);
  }
  return joints;
}
}

ArmMockDriver::ArmMockDriver(const rclcpp::NodeOptions & options) : Node("rover_arm_mock_driver", options)
{
  const auto default_urdf = ament_index_cpp::get_package_share_directory("chasmata_arm_mock_driver") +
    "/urdf/robot_arm.urdf";
  const auto urdf_file = declare_parameter<std::string>("urdf_file", default_urdf);
  state_period_ = std::chrono::milliseconds(declare_parameter<int>("state_period_ms", 100));
  rover_telemetry_period_ = std::chrono::milliseconds(declare_parameter<int>("rover_telemetry_period_ms", 1000));
  velocity_command_timeout_ = std::chrono::milliseconds(declare_parameter<int>("velocity_command_timeout_ms", 500));
  feedback_freshness_timeout_ = std::chrono::milliseconds(declare_parameter<int>("feedback_freshness_timeout_ms", 500));
  motor_temperature_base_c_ = declare_parameter<double>("motor_temperature_base_c", 30.0);
  motor_temperature_step_c_ = declare_parameter<double>("motor_temperature_step_c", 1.0);
  bus_voltage_ = declare_parameter<double>("bus_voltage", 24.0);
  torque_bias_ = declare_parameter<double>("torque_bias", 0.15);
  torque_position_gain_ = declare_parameter<double>("torque_position_gain", 0.35);
  torque_acceleration_gain_ = declare_parameter<double>("torque_acceleration_gain", 0.4);
  torque_velocity_gain_ = declare_parameter<double>("torque_velocity_gain", 0.6);
  current_scale_ = declare_parameter<double>("current_scale", 2.0);
  bus_current_factor_ = declare_parameter<double>("bus_current_factor", 0.8);
  if (state_period_.count() <= 0 || rover_telemetry_period_.count() <= 0 ||
    velocity_command_timeout_.count() <= 0 || feedback_freshness_timeout_.count() <= 0)
  {
    throw std::runtime_error("Mock arm timing parameters must be positive");
  }
  const std::array model_values{motor_temperature_base_c_, motor_temperature_step_c_, bus_voltage_,
    torque_bias_, torque_position_gain_, torque_acceleration_gain_, torque_velocity_gain_, current_scale_,
    bus_current_factor_};
  if (!std::all_of(model_values.begin(), model_values.end(), [](double value) { return std::isfinite(value); }) ||
    bus_voltage_ <= 0.0 || current_scale_ < 0.0 || bus_current_factor_ < 0.0)
  {
    throw std::runtime_error("Mock arm telemetry parameters must be finite; voltage must be positive and current scales non-negative");
  }

  const auto joints = load_joint_descriptions(urdf_file);
  initial_positions_ = declare_parameter<std::vector<double>>(
    "initial_positions", std::vector<double>(joints.size(), 0.0));
  if (initial_positions_.size() != joints.size()) {
    throw std::runtime_error("initial_positions must contain one value per movable URDF joint, ordered by CAN ID");
  }
  for (size_t i = 0; i < joints.size(); ++i) {
    const auto & joint = joints[i];
    const double initial = initial_positions_[i];
    if (!std::isfinite(initial) || initial < joint.lower || initial > joint.upper) {
      throw std::runtime_error("Initial position is outside URDF limits for joint " + joint.name);
    }
    joint_names_.push_back(joint.name);
    limits_.emplace(joint.name, JointLimit{joint.lower, joint.upper, joint.max_velocity, joint.can_id});
    positions_[joint.name] = initial;
  }
  faults_.resize(joint_names_.size(), 0);
  velocities_.resize(joint_names_.size(), 0.0);
  accelerations_.resize(joint_names_.size(), 0.0);
  state_pub_ = create_publisher<sensor_msgs::msg::JointState>("/arm/telemetry/joint_states", 10);
  rover_pub_ = create_publisher<rover_arm_interfaces::msg::ArmTelemetry>("/arm/telemetry/rover", 10);
  gui_pub_ = create_publisher<rover_arm_interfaces::msg::ArmTelemetry>("/arm/telemetry/gui", 10);
  status_pub_ = create_publisher<shared_telemetry_interfaces::msg::ArmControlStatus>(
    "/arm/control/status", rclcpp::QoS(1).reliable().transient_local());
  alerts_ = std::make_unique<shared_ecam_alerts::Reporter>(*this, "arm-faults");
  command_sub_ = create_subscription<shared_arm_interfaces::msg::ArmJointCommand>("/arm/driver/joint_commands", 1,
    [this](const shared_arm_interfaces::msg::ArmJointCommand & msg) { on_command(msg); });
  high_rate_sub_ = create_subscription<std_msgs::msg::Bool>("/arm/driver/high_rate_enabled", 10,
    [this](const std_msgs::msg::Bool & msg) { high_rate_enabled_ = msg.data; });
  fault_service_ = create_service<srv::SetFault>("/mock/arm/set_fault",
    [this](const std::shared_ptr<srv::SetFault::Request> request,
      std::shared_ptr<srv::SetFault::Response> response) { on_fault(request, response); });
  rearm_service_ = create_service<std_srvs::srv::Trigger>("/arm/driver/rearm",
    [this](const std_srvs::srv::Trigger::Request::SharedPtr,
      std_srvs::srv::Trigger::Response::SharedPtr response) {
      const bool faulted = std::any_of(faults_.begin(), faults_.end(), [](std::uint8_t value) { return value != 0; });
      const bool moving = std::any_of(velocities_.begin(), velocities_.end(), [](double value) { return std::abs(value) > 0.05; });
      response->success = !faulted && !moving;
      response->message = faulted ? "Clear simulated motor faults before rearming." :
        (moving ? "Stop arm motion before rearming." : "Simulated arm ready.");
    });
  state_timer_ = create_wall_timer(state_period_, [this] {
    publish_state();
    publish_telemetry(false);
  });
  publish_state();
}

void ArmMockDriver::on_command(const shared_arm_interfaces::msg::ArmJointCommand & command)
{
  if (command.position_joint_names.size() != command.positions.size() ||
    command.velocity_joint_names.size() != command.velocities.size() ||
    (command.position_joint_names.empty() && command.velocity_joint_names.empty()) ||
    std::any_of(faults_.begin(), faults_.end(), [](std::uint8_t value) { return value != 0; })) return;

  std::set<std::string> received_names;
  for (size_t i = 0; i < command.position_joint_names.size(); ++i) {
    const auto & name = command.position_joint_names[i];
    if (!limits_.count(name) || !std::isfinite(command.positions[i]) || !received_names.insert(name).second) return;
  }
  for (size_t i = 0; i < command.velocity_joint_names.size(); ++i) {
    const auto & name = command.velocity_joint_names[i];
    if (!limits_.count(name) || !std::isfinite(command.velocities[i]) || !received_names.insert(name).second) return;
  }

  for (size_t i = 0; i < command.position_joint_names.size(); ++i) {
    const auto & name = command.position_joint_names[i];
    const auto & joint_limit = limits_.at(name);
    position_targets_[name] = std::clamp(command.positions[i], joint_limit.lower, joint_limit.upper);
    velocity_commands_.erase(name);
  }
  for (size_t i = 0; i < command.velocity_joint_names.size(); ++i) {
    const auto & name = command.velocity_joint_names[i];
    const auto max_velocity = limits_.at(name).max_velocity;
    velocity_commands_[name] = std::clamp(command.velocities[i], -max_velocity, max_velocity);
    position_targets_.erase(name);
  }
  if (!command.position_joint_names.empty()) {
    joint_commands_ = sensor_msgs::msg::JointState{};
    joint_commands_.header.stamp = now();
    joint_commands_.name = command.position_joint_names;
    for (const auto & name : command.position_joint_names) joint_commands_.position.push_back(position_targets_.at(name));
  }
  last_command_ = std::chrono::steady_clock::now();
  if (!command.position_joint_names.empty()) last_position_command_ = last_command_;
  if (!command.velocity_joint_names.empty()) last_velocity_command_ = last_command_;
}

void ArmMockDriver::on_fault(const std::shared_ptr<srv::SetFault::Request> request,
  std::shared_ptr<srv::SetFault::Response> response)
{
  const auto joint = std::find_if(joint_names_.begin(), joint_names_.end(), [this, &request](const auto & name) {
    return limits_.at(name).can_id == request->motor_id;
  });
  if (joint == joint_names_.end()) {
    response->success = false;
    response->message = "motor_id must identify a configured mock joint";
    return;
  }
  faults_[static_cast<size_t>(std::distance(joint_names_.begin(), joint))] = request->fault_bits;
  response->success = true;
  response->message = request->fault_bits == 0 ? "Simulated fault cleared" : "Simulated fault applied";
  publish_telemetry(true);
}

void ArmMockDriver::publish_state()
{
  const auto now_steady = std::chrono::steady_clock::now();
  const bool faulted = std::any_of(faults_.begin(), faults_.end(), [](std::uint8_t value) { return value != 0; });
  if (faulted ||
    (last_velocity_command_ != std::chrono::steady_clock::time_point{} &&
    now_steady - last_velocity_command_ > velocity_command_timeout_))
  {
    velocity_commands_.clear();
    last_velocity_command_ = {};
  }
  if (faulted) {
    position_targets_.clear();
  }
  const auto previous_positions = joint_state_.position;
  const auto previous_velocities = velocities_;
  const double elapsed = last_state_ == std::chrono::steady_clock::time_point{} ? 0.0 :
    std::chrono::duration<double>(now_steady - last_state_).count();
  joint_state_ = sensor_msgs::msg::JointState{};
  joint_state_.header.stamp = now();
  for (size_t i = 0; i < joint_names_.size(); ++i) {
    const auto & name = joint_names_[i];
    double position = positions_.at(name);
    const auto & joint_limit = limits_.at(name);
    const auto velocity_command = velocity_commands_.find(name);
    const auto position_target = position_targets_.find(name);
    if (elapsed > 0.0 && velocity_command != velocity_commands_.end()) {
      const auto requested = position + velocity_command->second * elapsed;
      position = std::clamp(requested, joint_limit.lower, joint_limit.upper);
      if (position != requested) velocity_commands_[name] = 0.0;
      positions_[name] = position;
    } else if (elapsed > 0.0 && position_target != position_targets_.end()) {
      const double max_step = joint_limit.max_velocity * elapsed;
      position = std::clamp(position_target->second, position - max_step, position + max_step);
      positions_[name] = position;
      if (position == position_target->second) position_targets_.erase(position_target);
    }
    joint_state_.name.emplace_back(name);
    joint_state_.position.push_back(position);
    velocities_[i] = elapsed > 0.0 && previous_positions.size() == joint_names_.size() ?
      (position - previous_positions[i]) / elapsed : 0.0;
    accelerations_[i] = elapsed > 0.0 && previous_positions.size() == joint_names_.size() ?
      (velocities_[i] - previous_velocities[i]) / elapsed : 0.0;
    joint_state_.velocity.push_back(velocities_[i]);
  }
  last_state_ = now_steady;
  state_pub_->publish(joint_state_);
}

void ArmMockDriver::publish_telemetry(bool rover_update)
{
  const auto steady_now = std::chrono::steady_clock::now();
  const bool rover_due = rover_update || last_rover_publish_ == std::chrono::steady_clock::time_point{} ||
    steady_now - last_rover_publish_ >= rover_telemetry_period_;
  const bool feedback_fresh = last_state_ != std::chrono::steady_clock::time_point{} &&
    steady_now - last_state_ < feedback_freshness_timeout_;
  const bool motor_safe = std::all_of(faults_.begin(), faults_.end(), [](std::uint8_t value) { return value == 0; });

  shared_telemetry_interfaces::msg::ArmControlStatus status;
  status.hardware_active = true;
  status.feedback_fresh = feedback_fresh;
  status.motor_status_safe = motor_safe;
  status.estop_clear = true;
  status.motion_inhibited = !motor_safe;
  status.control_fault_latched = !motor_safe;
  status.reason = motor_safe ? "Simulated arm ready" : "Simulated motor fault";
  status.joint_names = joint_names_;
  for (const auto & name : joint_names_) {
    status.joint_can_ids.push_back(limits_.at(name).can_id);
    status.joint_max_velocity_rpm.push_back(limits_.at(name).max_velocity / 0.10471975511965977);
  }
  status_pub_->publish(status);

  rover_arm_interfaces::msg::ArmTelemetry message;
  message.stamp = now();
  message.control_status = status;
  message.control_status_valid = true;
  message.control_status_age_ms = 0;
  message.joint_commands = joint_commands_;
  message.joint_commands_valid = !joint_commands_.name.empty() && !joint_commands_.position.empty();
  message.joint_commands_age_ms = message.joint_commands_valid ? static_cast<uint32_t>(std::min<int64_t>(UINT32_MAX,
    std::chrono::duration_cast<std::chrono::milliseconds>(steady_now - last_position_command_).count())) : UINT32_MAX;
  message.motor_telemetry_valid = true;
  message.motor_telemetry_age_ms = 0;
  for (size_t i = 0; i < joint_names_.size(); ++i) {
    rover_arm_interfaces::msg::MotorStat1 motor;
    const auto can_id = limits_.at(joint_names_[i]).can_id;
    motor.id = static_cast<int64_t>(can_id);
    motor.temp = static_cast<int64_t>(std::lround(motor_temperature_base_c_ + motor_temperature_step_c_ * (i + 1)));
    const double torque = torque_bias_ + torque_position_gain_ * std::cos(joint_state_.position[i]) +
      torque_acceleration_gain_ * accelerations_[i] + torque_velocity_gain_ * velocities_[i];
    motor.current = motor_safe && feedback_fresh ? std::abs(torque) * current_scale_ : 0.0;
    motor.speed = velocities_[i] * 60.0 / (2.0 * 3.14159265358979323846);
    motor.angle = joint_state_.position[i] * 180.0 / 3.14159265358979323846;
    message.motor_status.push_back(motor);
    rover_arm_interfaces::msg::MotorStat2 detail;
    detail.id = static_cast<int64_t>(can_id);
    detail.busc = motor.current * bus_current_factor_;
    detail.busv = bus_voltage_;
    detail.mode = "SIMULATED";
    detail.fault_bits = faults_[i];
    message.motor_detail.push_back(detail);
    rover_arm_interfaces::msg::ArmCommand command;
    command.id = can_id;
    const auto velocity_command = velocity_commands_.find(joint_names_[i]);
    if (velocity_command != velocity_commands_.end()) {
      command.mode = rover_arm_interfaces::msg::ArmCommand::SPEED;
      command.value = velocity_command->second * 60.0 / (2.0 * std::acos(-1.0));
    } else {
      command.mode = rover_arm_interfaces::msg::ArmCommand::POSITION;
      const auto position_target = position_targets_.find(joint_names_[i]);
      const double target_position = position_target != position_targets_.end() ?
        position_target->second : positions_.at(joint_names_[i]);
      command.value = target_position * 180.0 / std::acos(-1.0);
    }
    message.direct_commands.push_back(command);
  }
  message.direct_commands_valid = last_command_ != std::chrono::steady_clock::time_point{};
  message.direct_commands_age_ms = message.direct_commands_valid ? static_cast<uint32_t>(std::min<int64_t>(UINT32_MAX,
    std::chrono::duration_cast<std::chrono::milliseconds>(steady_now - last_command_).count())) : UINT32_MAX;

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
}  // namespace chasmata_arm_mock_driver
