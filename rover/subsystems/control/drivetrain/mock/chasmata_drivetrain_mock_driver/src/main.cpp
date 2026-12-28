#include <memory>

#include <rclcpp/rclcpp.hpp>

#include "chasmata_drivetrain_mock_driver/mock_drivetrain.hpp"

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  auto node = std::make_shared<rclcpp::Node>("rover_drivetrain_mock_driver");
  chasmata_drivetrain_mock_driver::MockDrivetrain drivetrain(*node);
  rclcpp::spin(node);
  rclcpp::shutdown();
  return 0;
}
