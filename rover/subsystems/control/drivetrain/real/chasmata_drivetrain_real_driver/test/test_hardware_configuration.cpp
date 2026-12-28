#include "chasmata_drivetrain_real_driver/rover_hardware_interface.hpp"

#include <rclcpp/rclcpp.hpp>
#include <iostream>
#include <stdexcept>
#include <string>

#define CHECK(e) do { if (!(e)) throw std::runtime_error(#e); } while(false)

using Hardware = chasmata_drivetrain_real_driver::RoverHardwareInterface;
using Params = hardware_interface::HardwareComponentInterfaceParams;
using CallbackReturn = hardware_interface::CallbackReturn;

Params singleBusConfiguration()
{
  Params params;
  auto & info = params.hardware_info;
  info.name = "DCRDrivetrainTest";
  info.type = "system";
  info.hardware_parameters = {
    {"serial_device", "/dev/drivetrain-test-do-not-open"},
    {"baud_rate", "9600"}, {"parity", "N"}, {"data_bits", "8"}, {"stop_bits", "1"},
    {"update_hz", "2"}, {"upstream_timeout_ms", "110"}, {"stop_deadline_ms", "300"},
    {"response_timeout_ms", "50"}, {"pole_pairs", "4"},
    {"bench_motion_enabled", "true"}, {"bench_rpm_cap", "300"}, {"bench_stop_deadline_ms", "1500"},
    {"measured_stop_wire_budget_ms", "200"}, {"measured_worst_bus_cycle_ms", "245"},
    {"late_trigger_ms", "750"}
  };
  const std::array<std::string, 4> names{
    "front_left_wheel_joint", "rear_left_wheel_joint",
    "front_right_wheel_joint", "rear_right_wheel_joint"};
  for (std::size_t i = 0; i < names.size(); ++i) {
    hardware_interface::ComponentInfo joint;
    joint.name = names[i];
    joint.type = "joint";
    hardware_interface::InterfaceInfo velocity{};
    velocity.name = "velocity";
    joint.command_interfaces.push_back(velocity);
    joint.state_interfaces.push_back(velocity);
    joint.parameters = {
      {"slave_id", std::to_string(i + 1)}, {"gear_ratio", "50"},
      {"motor_rpm_limit", "2000"}, {"mirrored", i >= 2 ? "true" : "false"}
    };
    info.joints.push_back(joint);
  }
  return params;
}

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  {
    Hardware hardware;
    // Initialization validates configuration only; this never opens a serial port.
    CHECK(hardware.on_init(singleBusConfiguration()) == CallbackReturn::SUCCESS);
    CHECK(hardware.export_command_interfaces().size() == 4);
    CHECK(hardware.export_state_interfaces().size() == 4);
  }
  {
    auto params = singleBusConfiguration();
    std::swap(params.hardware_info.joints[0], params.hardware_info.joints[1]);
    Hardware hardware;
    CHECK(hardware.on_init(params) == CallbackReturn::ERROR);
  }
  {
    auto params = singleBusConfiguration();
    params.hardware_info.joints[3].parameters["slave_id"] = "1";
    Hardware hardware;
    CHECK(hardware.on_init(params) == CallbackReturn::ERROR);
    CHECK(hardware.export_command_interfaces().empty());
  }
  for (const auto & key : {"serial_device", "baud_rate", "parity", "data_bits", "stop_bits", "pole_pairs"}) {
    auto params = singleBusConfiguration();
    params.hardware_info.hardware_parameters.erase(key);
    Hardware hardware;
    CHECK(hardware.on_init(params) == CallbackReturn::ERROR);
  }
  {
    auto params = singleBusConfiguration();
    params.hardware_info.hardware_parameters["serial_device"] = "";
    Hardware hardware;
    CHECK(hardware.on_init(params) == CallbackReturn::ERROR);
  }
  {
    auto params = singleBusConfiguration();
    params.hardware_info.hardware_parameters["measured_worst_bus_cycle_ms"] = "250";
    Hardware hardware;
    CHECK(hardware.on_init(params) == CallbackReturn::SUCCESS);
  }
  {
    auto params = singleBusConfiguration();
    // Reject a cycle just over half of the 500 ms period.
    params.hardware_info.hardware_parameters["measured_worst_bus_cycle_ms"] = "251";
    Hardware hardware;
    CHECK(hardware.on_init(params) == CallbackReturn::ERROR);
  }
  rclcpp::shutdown();
  std::cout << "single-bus hardware configuration tests passed\n";
}
