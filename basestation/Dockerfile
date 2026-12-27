FROM ros:jazzy-ros-base

SHELL ["/bin/bash", "-c"]

RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        python3-colcon-common-extensions \
        ros-jazzy-control-msgs \
        ros-jazzy-moveit \
        ros-jazzy-moveit-configs-utils \
        ros-jazzy-moveit-ros-planning-interface \
        ros-jazzy-rosidl-default-generators \
        ros-jazzy-robot-state-publisher \
        ros-jazzy-rosbridge-server \
        ros-jazzy-tf2-ros \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /workspace
COPY interfaces/shared_telemetry_interfaces /workspace/src/shared_telemetry_interfaces
COPY interfaces/shared_arm_interfaces /workspace/src/shared_arm_interfaces
COPY rover/shared/shared_ecam_alerts /workspace/src/shared_ecam_alerts
COPY basestation/basestation_arm_moveit_config /workspace/src/basestation_arm_moveit_config
COPY basestation/basestation_arm_moveit_demo /workspace/src/basestation_arm_moveit_demo
COPY basestation/basestation_arm_moveit_bridge /workspace/src/basestation_arm_moveit_bridge

RUN source /opt/ros/jazzy/setup.bash \
    && colcon build --symlink-install

ENTRYPOINT ["/bin/bash", "-lc"]
CMD ["source /opt/ros/jazzy/setup.bash && source /workspace/install/setup.bash && ros2 launch basestation_arm_moveit_config moveit.launch.py"]
