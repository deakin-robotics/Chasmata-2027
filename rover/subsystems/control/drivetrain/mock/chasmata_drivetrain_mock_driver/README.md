# Rover Drivetrain Mock Driver

`chasmata_drivetrain_mock_driver` simulates the drivetrain hardware for the Rover
development stack. Rover Control owns drive modes and input mapping; this node
accepts wheel setpoints and assembles simulated wheel feedback, odometry, and
raw temperature, current, and fault fields into the shared telemetry message.

The driver listens on `/drivetrain/driver/wheel_commands` and publishes
`rover_drivetrain_interfaces/msg/DrivetrainTelemetry` on
`/drivetrain/telemetry/rover` at 1 Hz and on fault changes, plus
`/drivetrain/telemetry/gui` at up to 10 Hz while Rover reports GUI demand.

The development launch starts this node only when `drive_backend` is `mock`.
The production launch uses the real `chasmata_drivetrain_real_driver` driver instead.
