#pragma once

#include <optional>
#include <string>
#include <sensor_msgs/msg/joy.hpp>

namespace rover
{
class ArmBackend
{
public:
  virtual ~ArmBackend() = default;
  virtual void request_mode(const std::string & mode) = 0;
  virtual void cancel_mode_request() = 0;
  virtual std::optional<bool> take_mode_result() = 0;
  virtual void tick() = 0;
  virtual void on_joy(const sensor_msgs::msg::Joy &) {}
  virtual bool confirmed_mode_valid() const { return true; }
  virtual std::optional<std::string> take_mode_update() { return std::nullopt; }
};
}  // namespace rover
