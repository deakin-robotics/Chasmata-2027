# Rover Drivetrain Mock Driver

`rover_drivetrain_mock_driver` simulates the drivetrain hardware for the Rover
development stack. Rover Control owns drive modes and input mapping; this node
accepts wheel setpoints and publishes simulated wheel feedback, odometry, and
raw temperature, current, and fault telemetry.

The driver listens on `/drivetrain/driver/wheel_commands` and publishes the
existing `/drivetrain/telemetry/*` topics. Rover Control's telemetry backend
forwards those samples to `/telemetry/drivetrain/*`.

The development launch starts this node only when `drive_backend` is `mock`.
The production launch uses the real `rover_drivetrain_control` driver instead.
