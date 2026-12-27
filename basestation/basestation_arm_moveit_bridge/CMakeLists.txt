cmake_minimum_required(VERSION 3.22)
project(basestation_arm_moveit_bridge)

find_package(ament_cmake REQUIRED)
find_package(control_msgs REQUIRED)
find_package(geometry_msgs REQUIRED)
find_package(moveit_core REQUIRED)
find_package(moveit_msgs REQUIRED)
find_package(moveit_ros_planning_interface REQUIRED)
find_package(rclcpp REQUIRED)
find_package(rclcpp_action REQUIRED)
find_package(shape_msgs REQUIRED)
find_package(std_msgs REQUIRED)
find_package(shared_telemetry_interfaces REQUIRED)

add_executable(basestation_arm_moveit_bridge src/arm_moveit_bridge.cpp)
ament_target_dependencies(basestation_arm_moveit_bridge
  control_msgs
  geometry_msgs
  moveit_core
  moveit_msgs
  moveit_ros_planning_interface
  rclcpp
  rclcpp_action
  shape_msgs
  std_msgs
  shared_telemetry_interfaces
)

install(TARGETS basestation_arm_moveit_bridge
  DESTINATION lib/${PROJECT_NAME}
)

ament_package()
