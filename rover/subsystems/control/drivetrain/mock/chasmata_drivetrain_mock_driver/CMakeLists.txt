cmake_minimum_required(VERSION 3.8)
project(chasmata_drivetrain_mock_driver)

if(NOT CMAKE_CXX_STANDARD)
  set(CMAKE_CXX_STANDARD 17)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(ament_cmake REQUIRED)
find_package(geometry_msgs REQUIRED)
find_package(nav_msgs REQUIRED)
find_package(rclcpp REQUIRED)
find_package(rover_drivetrain_interfaces REQUIRED)
find_package(sensor_msgs REQUIRED)
find_package(std_msgs REQUIRED)

add_executable(chasmata_drivetrain_mock_driver src/main.cpp)
set_target_properties(chasmata_drivetrain_mock_driver PROPERTIES OUTPUT_NAME rover_drivetrain_mock_driver)
target_include_directories(chasmata_drivetrain_mock_driver PRIVATE include)
ament_target_dependencies(chasmata_drivetrain_mock_driver geometry_msgs nav_msgs rclcpp rover_drivetrain_interfaces sensor_msgs std_msgs)

install(TARGETS chasmata_drivetrain_mock_driver DESTINATION lib/${PROJECT_NAME})
install(DIRECTORY include/ DESTINATION include)

if(BUILD_TESTING)
  find_package(ament_cmake_gtest REQUIRED)
  ament_add_gtest(test_mock_drivetrain test/test_mock_drivetrain.cpp)
  target_include_directories(test_mock_drivetrain PRIVATE include)
  ament_target_dependencies(test_mock_drivetrain geometry_msgs nav_msgs rclcpp rover_drivetrain_interfaces sensor_msgs std_msgs)
endif()

ament_package()
