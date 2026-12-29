FROM ros:jazzy-ros-base

SHELL ["/bin/bash", "-c"]

RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        build-essential \
        python3-colcon-common-extensions \
        ros-jazzy-hardware-interface ros-jazzy-pluginlib ros-jazzy-can-msgs ros-jazzy-urdf ros-jazzy-ament-cmake-gtest \
        ros-jazzy-control-msgs \
        ros-jazzy-controller-manager \
        ros-jazzy-controller-manager-msgs \
        ros-jazzy-launch-xml \
        ros-jazzy-rosbridge-server \
        ros-jazzy-rosidl-default-generators \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /workspace
COPY interfaces/shared_telemetry_interfaces /workspace/src/shared_telemetry_interfaces
COPY interfaces/shared_arm_interfaces /workspace/src/shared_arm_interfaces
COPY rover/subsystems/control/drivetrain/interfaces /workspace/src/rover_drivetrain_interfaces
COPY rover/shared/shared_ecam_alerts /workspace/src/shared_ecam_alerts
COPY rover/subsystems/control/arm/real/rover_arm_interfaces /workspace/src/rover_arm_interfaces
COPY rover/subsystems/control/arm/real/chasmata_arm_real_driver /workspace/src/chasmata_arm_real_driver
COPY rover/subsystems/control/arm/mock/chasmata_arm_mock_driver /workspace/src/chasmata_arm_mock_driver
COPY rover/subsystems/control/drivetrain/mock/chasmata_drivetrain_mock_driver /workspace/src/chasmata_drivetrain_mock_driver
COPY rover/subsystems/control/drivetrain/real/chasmata_drivetrain_real_driver/include/chasmata_drivetrain_real_driver/ecam_fault_monitor.hpp /workspace/src/chasmata_drivetrain_real_driver/include/chasmata_drivetrain_real_driver/ecam_fault_monitor.hpp
COPY rover/rover_core /workspace/src/rover_core

RUN source /opt/ros/jazzy/setup.bash \
    && colcon build --symlink-install

ENTRYPOINT ["/bin/bash", "-lc"]
CMD ["source /opt/ros/jazzy/setup.bash && source /workspace/install/setup.bash && ros2 launch rover_core rover.launch.xml"]
