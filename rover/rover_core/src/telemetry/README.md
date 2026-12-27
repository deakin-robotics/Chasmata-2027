# Rover telemetry

Telemetry backends are selected alongside the corresponding control backend.
ARM and DRIVE publish the same topics in mock and real modes. Disabled control
backends do not publish simulated subsystem telemetry.

| Topic | Type | Source |
| --- | --- | --- |
| `/telemetry/arm/joint_states` | `sensor_msgs/msg/JointState` | Forwarded from mock or real `/arm/telemetry/joint_states` |
| `/telemetry/arm/status` | `shared_telemetry_interfaces/msg/ArmControlStatus` | Simulated status or real `/arm/control/status` |
| `/telemetry/arm/motor_status` | `rover_arm_interfaces/msg/MotorStat1` | Simulated data or real `/motor_stat_1` |
| `/telemetry/arm/motor_detail` | `rover_arm_interfaces/msg/MotorStat2` | Motor state and structured fault bits from the selected backend |
| `/telemetry/arm/commands` | `rover_arm_real_driver/msg/DirectDrive` | Simulated Manual commands or real direct-drive commands |
| `/telemetry/arm/trajectory_commands` | `sensor_msgs/msg/JointState` | Desired positions from mock or real trajectory feedback |
| `/drivetrain/telemetry/rover` | `rover_drivetrain_interfaces/msg/DrivetrainTelemetry` | Driver assembled; 1 Hz monitoring and immediate fault/safety updates |
| `/drivetrain/telemetry/gui` | `rover_drivetrain_interfaces/msg/DrivetrainTelemetry` | Driver assembled; live aggregate while DRIVE is displayed, up to 10 Hz |
| `/telemetry/recovery_snapshot` | `shared_telemetry_interfaces/msg/RecoverySnapshot` | Fresh current data and explicit unavailable fields, once per second |

Rover Control interprets Manual and Velocity inputs using the same mapping for
real and mock drivetrains. The mock drivetrain receives wheel commands and uses
an illustrative motor model with inertia and drag. Mock DRIVE current
is derived from simulated motor torque; mock ARM current uses joint movement
and a gravity load. Model parameters are illustrative, not calibrated. Real
wheel values come from the active drivetrain's successful speed polls. POWER,
LINK, CAMERA and SYSTEM backends are scaffolding and are not started.

The recovery snapshot includes FMA and ECAM state, available ARM and DRIVE
values, per-field validity, and explicit unavailable categories. Stale samples
are omitted or marked invalid. The GUI uses it on reconnection without
overwriting newer live data. ECAM continues to use its own authority and
failover path.

The active bench driver schedules temperature and current reads on its background bus
worker while driving or stationary, when enough cycle time remains for a response timeout
and a margin. Control and stop requests take priority between transactions. The values are raw register counts; the GUI does not assume a
temperature or current conversion. No additional serial connection is opened.

ARM and DRIVE fault monitors map driver reports to the existing ECAM catalogue.
They report to Rover, which combines subsystem alerts into a single `rover`
alert source. Faults stay active until a fresh
report clears the relevant condition. Failed position requests, E-stop assertions, and
telemetry loss also use the catalogue. The System Display shows telemetry;
faults are annunciated in ECAM.

For mock-only fault testing, publish `[wheel index, fault code]` to
`/drivetrain/mock/fault` (wheel order FL, RL, FR, RR; indices 0–3), or `[joint CAN
ID, fault bits]` to `/mock/arm/fault` (IDs 1–6). Both use
`std_msgs/msg/Int32MultiArray`. Set the second value to zero to clear that
simulated fault. These inputs exist only in the mock telemetry backends.

DRIVE viewers publish `/drivetrain/telemetry/high_rate_request` with a unique client ID and
refresh it every second. Rover expires missing clients after three seconds and
publishes `/drivetrain/driver/high_rate_enabled` while any viewer remains. The
active driver uses this state for optional polling in its existing bus scheduler.
The selected mock or real driver assembles and publishes both aggregate streams.
Rover only aggregates viewer leases and publishes `/drivetrain/driver/high_rate_enabled`;
GUI subscribes directly to the GUI stream. Unsupported fields stay invalid, and
neither telemetry stream accepts commands.
Optional current and temperature polling uses a slower baseline without a viewer.
The 10 Hz ceiling is not a guarantee; control, stop and fault traffic retain
priority and the existing speed/fault polling remains independent of the page.
