#include "chasmata_arm_mock_driver/chasmata_arm_mock_driver.hpp"
int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<chasmata_arm_mock_driver::ArmMockDriver>());
  rclcpp::shutdown();
  return 0;
}
