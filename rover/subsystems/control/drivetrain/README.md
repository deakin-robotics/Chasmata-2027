# Drivetrain

The drivetrain contains the real wheel hardware driver, a separate simulated
driver for development, and the shared ROS interfaces. Rover Control keeps
operator input, drive modes, and orchestration.

```text
drivetrain/
├── mock/driver/rover_drivetrain_mock_driver/
├── real/driver/rover_drivetrain_control/
└── interfaces/rover_drivetrain_interfaces/
```

The mock driver simulates wheel response, odometry, and raw motor telemetry. It
accepts `/drivetrain/driver/wheel_commands` and publishes the existing
`/drivetrain/telemetry/*` hardware-style topics. Rover Control relays these to
`/telemetry/drivetrain/*`.

The real driver remains the `rover_drivetrain_control` ROS package. Its package
name, launch interfaces, and hardware behavior are unchanged by this folder
organization.
