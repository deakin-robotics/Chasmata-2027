#pragma once

#include <functional>
#include <memory>
#include <string>
#include <rclcpp/node.hpp>
#include <rclcpp/node_options.hpp>
#include "rover/drive_backend.hpp"
#include "rover/arm_backend.hpp"

namespace rover
{
struct BackendTelemetryConfig { bool enabled; bool real_hardware; };
template<typename Backend> struct CreatedBackend
{
  std::unique_ptr<Backend> instance;
  BackendTelemetryConfig telemetry;
};
struct DriveBackendConfig
{
  std::string selection;
  double ack_delay_seconds, max_wheel_speed, wheel_radius, wheel_separation;
};
struct ArmBackendConfig { std::string selection; double ack_delay_seconds; };
struct RoverBackendFactories
{
  std::function<CreatedBackend<DriveBackend>(rclcpp::Node &, const DriveBackendConfig &)> drive;
  std::function<CreatedBackend<ArmBackend>(rclcpp::Node &, const ArmBackendConfig &)> arm;
};
RoverBackendFactories production_backend_factories();
std::shared_ptr<rclcpp::Node> make_rover_node();
std::shared_ptr<rclcpp::Node> make_rover_node(const rclcpp::NodeOptions & options);
std::shared_ptr<rclcpp::Node> make_rover_node(const rclcpp::NodeOptions & options, RoverBackendFactories factories);
}  // namespace rover
