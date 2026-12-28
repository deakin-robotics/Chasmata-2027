# Rover telemetry

Selected arm and DRIVE drivers assemble their own telemetry. Rover monitors the
1 Hz streams, aggregates GUI demand leases, and publishes the recovery snapshot.

| Topic | Type | Source and purpose |
| --- | --- | --- |
| `/arm/telemetry/joint_states` | `sensor_msgs/msg/JointState` | Sole continuous 10 Hz arm joint feedback feed for Rover, GUI, and MoveIt |
| `/arm/telemetry/rover` | `rover_arm_interfaces/msg/ArmTelemetry` | Driver aggregate at 1 Hz and immediately on fault/safety changes; Rover monitoring and recovery |
| `/arm/telemetry/gui` | `rover_arm_interfaces/msg/ArmTelemetry` | Driver aggregate up to 10 Hz while the ARM detail page is displayed |
| `/arm/control/status` | `shared_telemetry_interfaces/msg/ArmControlStatus` | Driver readiness and control contract |
| `/drivetrain/telemetry/rover` | `rover_drivetrain_interfaces/msg/DrivetrainTelemetry` | Driver aggregate at 1 Hz and immediately on fault/safety changes |
| `/drivetrain/telemetry/gui` | `rover_drivetrain_interfaces/msg/DrivetrainTelemetry` | Driver aggregate up to 10 Hz while DRIVE is displayed |
| `/telemetry/recovery_snapshot` | `shared_telemetry_interfaces/msg/RecoverySnapshot` | Latest available arm and drivetrain values plus validity, once per second |

Both GUI pages renew a `shared_telemetry_interfaces/msg/TelemetryDemand` lease
on their subsystem's `/telemetry/high_rate_request` topic. Rover expires leases
after three seconds and publishes the corresponding
`/arm/driver/high_rate_enabled` or `/drivetrain/driver/high_rate_enabled` Bool.
The GUI subscribes directly to each driver's GUI aggregate.

Arm drivers also report their fault codes through the existing ECAM reporter
singleton. The mock arm driver's `/mock/arm/set_fault` service injects or clears
fault bits for hardware-free ECAM testing. It is not a normal control interface.

DRIVE mock current is derived from simulated motor torque; mock arm current uses
joint movement and gravity load. Model parameters are illustrative, not
calibrated. POWER, LINK, CAMERA and SYSTEM backends remain scaffolding.

The recovery snapshot includes FMA and ECAM state, available arm and DRIVE
values, per-field validity, and explicit unavailable categories. Stale samples
are omitted or marked invalid. The GUI uses it on reconnection without
overwriting newer live data. ECAM remains a separate alert feed.
