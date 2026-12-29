# Real arm driver packages

The real arm packages live directly under this directory. The main `chasmata_arm_real_driver` package provides the ros2_control and CAN arm driver. `rover_arm_interfaces` defines arm telemetry messages, `rover_end_effector_driver` controls the end effector, and `nobleo_socketcan_bridge` provides the upstream SocketCAN bridge. Start with [the driver guide](chasmata_arm_real_driver/README.md) for operation and commissioning.
