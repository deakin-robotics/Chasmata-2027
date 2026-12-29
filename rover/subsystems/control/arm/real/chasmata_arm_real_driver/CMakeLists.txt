cmake_minimum_required(VERSION 3.8)
project(chasmata_arm_real_driver)

# Compiler flags
if(CMAKE_COMPILER_IS_GNUCXX OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

# Find dependencies
find_package(ament_cmake REQUIRED)
find_package(rclcpp REQUIRED)
find_package(rcl_interfaces REQUIRED)
find_package(rclcpp_lifecycle REQUIRED)
find_package(hardware_interface REQUIRED)
find_package(pluginlib REQUIRED)
find_package(can_msgs REQUIRED)
find_package(diagnostic_msgs REQUIRED)
find_package(rover_arm_interfaces REQUIRED)
find_package(std_msgs REQUIRED)
find_package(std_srvs REQUIRED)
find_package(urdf REQUIRED)
find_package(shared_telemetry_interfaces REQUIRED)
find_package(shared_arm_interfaces REQUIRED)
find_package(shared_ecam_alerts REQUIRED)
find_package(rosidl_default_generators REQUIRED)

rosidl_generate_interfaces(${PROJECT_NAME}
  "msg/DirectDrive.msg"
)
rosidl_get_typesupport_target(direct_drive_typesupport ${PROJECT_NAME}
  "rosidl_typesupport_cpp")

# Build motor driver library
add_library(chasmata_arm_real_driver_lib src/motor.cpp)
target_include_directories(chasmata_arm_real_driver_lib PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_compile_features(chasmata_arm_real_driver_lib PUBLIC cxx_std_17)
ament_target_dependencies(
  chasmata_arm_real_driver_lib
  rclcpp
  can_msgs
  diagnostic_msgs
  rover_arm_interfaces
  std_msgs
)

# Build hardware interface plugin.
# Must be a SHARED library - pluginlib loads plugins via dlopen at runtime.
add_library(arm_hardware_interface SHARED src/arm_hardware_interface.cpp)
target_include_directories(arm_hardware_interface PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_compile_features(arm_hardware_interface PUBLIC cxx_std_17)
ament_target_dependencies(
  arm_hardware_interface
  hardware_interface
  pluginlib
  rclcpp
  rcl_interfaces
  rclcpp_lifecycle
  can_msgs
  rover_arm_interfaces
  std_msgs
  std_srvs
  urdf
  shared_telemetry_interfaces
  shared_arm_interfaces
  shared_ecam_alerts
)
target_link_libraries(arm_hardware_interface chasmata_arm_real_driver_lib "${direct_drive_typesupport}")

add_executable(single_motor_bench src/single_motor_bench.cpp)
target_link_libraries(single_motor_bench chasmata_arm_real_driver_lib)
ament_target_dependencies(single_motor_bench rclcpp std_msgs std_srvs can_msgs)
install(TARGETS single_motor_bench DESTINATION lib/${PROJECT_NAME})
install(PROGRAMS scripts/configure_arm_motors.py DESTINATION lib/${PROJECT_NAME}
  RENAME configure_arm_motors)

# Install headers
install(
  DIRECTORY include/
  DESTINATION include)

# Install libraries
install(
  TARGETS chasmata_arm_real_driver_lib arm_hardware_interface
  EXPORT export_${PROJECT_NAME}
  LIBRARY DESTINATION lib
  ARCHIVE DESTINATION lib
  RUNTIME DESTINATION bin)

# Install config and urdf files
install(
  DIRECTORY config urdf
  DESTINATION share/${PROJECT_NAME})

# Install plugin XML file
install(
  FILES plugins.xml
  DESTINATION share/${PROJECT_NAME})

# Register the plugin description with pluginlib so controller_manager can
# discover "chasmata_arm_real_driver/ArmHardwareInterface". Without this the class is
# not exported and hardware loading fails with a LibraryLoadException.
pluginlib_export_plugin_description_file(
  hardware_interface plugins.xml)

# Export targets and dependencies
ament_export_targets(export_${PROJECT_NAME} HAS_LIBRARY_TARGET)
ament_export_dependencies(
  hardware_interface
  pluginlib
  rclcpp
  rclcpp_lifecycle
  can_msgs
  diagnostic_msgs
  rover_arm_interfaces
  std_msgs
  std_srvs
  urdf
  shared_ecam_alerts
  shared_telemetry_interfaces
  shared_arm_interfaces
)

ament_export_dependencies(rosidl_default_runtime)

if(BUILD_TESTING)
  find_package(ament_cmake_pytest REQUIRED)
  ament_add_pytest_test(test_configure_arm_motors test/test_configure_arm_motors.py)
  find_package(ament_cmake_gtest REQUIRED)
  ament_add_gtest(test_arm_joint_command test/test_arm_joint_command.cpp TIMEOUT 120)
  ament_add_gtest(test_single_motor_bench test/test_single_motor_bench.cpp)
  target_link_libraries(test_single_motor_bench chasmata_arm_real_driver_lib)
  ament_target_dependencies(test_single_motor_bench rclcpp std_msgs std_srvs can_msgs)
  target_link_libraries(test_arm_joint_command arm_hardware_interface)
  ament_target_dependencies(test_arm_joint_command hardware_interface rclcpp rclcpp_lifecycle
    can_msgs rover_arm_interfaces std_msgs std_srvs shared_telemetry_interfaces shared_arm_interfaces)
endif()

# Finalize package
ament_package()
