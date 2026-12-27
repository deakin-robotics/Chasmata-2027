# Drivetrain

The drivetrain contains the real wheel hardware driver, a separate simulated
driver for development, and the shared ROS interfaces. Rover Control keeps
operator input, drive modes, and orchestration.

```text
drivetrain/
├── mock/driver/rover_drivetrain_mock_driver/
├── real/driver/rover_drivetrain_real_driver/
└── interfaces/rover_drivetrain_interfaces/
```

The mock driver simulates wheel response, odometry, and raw motor telemetry. It
accepts `/drivetrain/driver/wheel_commands` and assembles
`rover_drivetrain_interfaces/msg/DrivetrainTelemetry` directly on
`/drivetrain/telemetry/rover` and `/drivetrain/telemetry/gui`. Rover Control
aggregates the GUI demand lease and tells the selected driver when GUI-rate
telemetry is wanted. Fields the driver cannot provide remain invalid.

The real driver remains the `rover_drivetrain_real_driver` ROS package. Its package
name, launch interfaces, and hardware behavior are unchanged by this folder
organization.
