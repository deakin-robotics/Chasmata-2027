#include "rover/rover_node.hpp"
#include "../drive/mock_drive_backend.hpp"
#include "../drive/real_drive_backend.hpp"
#include "../arm/arm_control_backend.hpp"
#include <cmath>
#include <stdexcept>

namespace rover
{
namespace
{
class DisabledDriveBackend final : public DriveBackend
{
public:
  void request_mode(const std::string &) override { result_ = false; }
  void cancel_mode_request() override { result_.reset(); }
  std::optional<bool> take_mode_result() override { auto result = result_; result_.reset(); return result; }
  bool confirmed_mode_valid() const override { return false; }
  void on_joy(const sensor_msgs::msg::Joy &) override {}
private:
  std::optional<bool> result_;
};
class DisabledArmBackend final : public ArmBackend
{
public:
  void request_mode(const std::string &) override { result_ = false; }
  void cancel_mode_request() override { result_.reset(); }
  std::optional<bool> take_mode_result() override { auto result = result_; result_.reset(); return result; }
  void tick() override {}
  bool confirmed_mode_valid() const override { return false; }
private:
  std::optional<bool> result_;
};
}
RoverBackendFactories production_backend_factories()
{
  return {
    [](rclcpp::Node & node, const DriveBackendConfig & config) -> CreatedBackend<DriveBackend> {
      if (config.selection == "mock") {
        const auto speed = std::isfinite(config.max_wheel_speed) && config.max_wheel_speed > 0.0 ? config.max_wheel_speed : 1.0;
        return {std::make_unique<MockDriveBackend>(node, config.ack_delay_seconds, speed), {true, false}};
      }
      if (config.selection == "real") return {std::make_unique<RealDriveBackend>(node, config.max_wheel_speed,
        config.wheel_radius, config.wheel_separation), {true, true}};
      if (config.selection == "disabled") return {std::make_unique<DisabledDriveBackend>(), {false, false}};
      throw std::invalid_argument("drive_backend must be mock, real or disabled");
    },
    [](rclcpp::Node & node, const ArmBackendConfig & config) -> CreatedBackend<ArmBackend> {
      if (config.selection == "mock" || config.selection == "real")
        return {std::make_unique<ArmControlBackend>(node, config.ack_delay_seconds), {true, config.selection == "real"}};
      if (config.selection == "disabled") return {std::make_unique<DisabledArmBackend>(), {false, false}};
      throw std::invalid_argument("arm_backend must be mock, real or disabled");
    }};
}
}  // namespace rover
