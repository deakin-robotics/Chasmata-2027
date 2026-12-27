#include "rover_arm_mock_driver/rover_arm_mock_driver.hpp"
int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<rover_arm_mock_driver::ArmMockDriver>());
  rclcpp::shutdown();
  return 0;
}
