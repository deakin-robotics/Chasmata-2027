FROM ros:jazzy-ros-base

SHELL ["/bin/bash", "-c"]
RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        build-essential libmodbus-dev libfmt-dev pkg-config python3-colcon-common-extensions python3-yaml \
        ros-jazzy-ament-cmake-gtest ros-jazzy-ament-cmake-pytest \
        ros-jazzy-hardware-interface ros-jazzy-pluginlib ros-jazzy-can-msgs ros-jazzy-urdf \
        ros-jazzy-control-msgs ros-jazzy-controller-manager-msgs ros-jazzy-ros2-control \
        ros-jazzy-diff-drive-controller ros-jazzy-forward-command-controller \
        ros-jazzy-joint-state-broadcaster ros-jazzy-joint-trajectory-controller \
        ros-jazzy-robot-state-publisher ros-jazzy-xacro ros-jazzy-launch-xml \
        ros-jazzy-rosidl-default-generators ros-jazzy-diagnostic-updater \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /workspace
COPY interfaces/shared_telemetry_interfaces /workspace/src/shared_telemetry_interfaces
COPY interfaces/shared_arm_interfaces /workspace/src/shared_arm_interfaces
COPY rover/shared/shared_ecam_alerts /workspace/src/shared_ecam_alerts
COPY rover/subsystems/control/arm/real/rover_arm_interfaces /workspace/src/rover_arm_interfaces
COPY rover/subsystems/control/arm/real/nobleo_socketcan_bridge /workspace/src/nobleo_socketcan_bridge
COPY rover/subsystems/control/arm/real/chasmata_arm_real_driver /workspace/src/chasmata_arm_real_driver
COPY rover/subsystems/control/arm/mock/chasmata_arm_mock_driver /workspace/src/chasmata_arm_mock_driver
COPY rover/subsystems/control/drivetrain/interfaces /workspace/src/rover_drivetrain_interfaces
COPY rover/subsystems/control/drivetrain/real/chasmata_drivetrain_real_driver /workspace/src/chasmata_drivetrain_real_driver
COPY rover/subsystems/control/drivetrain/mock/chasmata_drivetrain_mock_driver /workspace/src/chasmata_drivetrain_mock_driver
RUN source /opt/ros/jazzy/setup.bash && colcon build --symlink-install
