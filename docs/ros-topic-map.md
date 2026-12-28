# Rover, driver, and GUI topic map

This page summarizes the ROS interfaces that connect the GUI, Rover Control,
and the selected mock or real subsystem driver. The full message and behavior
contracts are in [ros-interface-contract.md](ros-interface-contract.md); GUI
rates and display requirements are in [telemetry-requirements.md](telemetry-requirements.md).

```mermaid
flowchart LR
  GUI -->|input, mode, telemetry demand| Rover
  Rover -->|commands, high-rate state| Driver[Selected mock or real driver]
  Driver -->|health, status, joint feedback| Rover
  Driver -->|GUI telemetry, joint feedback| GUI
```

## Arm

### GUI and Rover Control

| Direction | Topic | Type | Purpose |
| --- | --- | --- | --- |
| GUI → Rover | `/arm/control/joy` | `sensor_msgs/msg/Joy` | Manual arm input. |
| GUI → Rover | `/fma/arm/request` | `std_msgs/msg/String` | Requests an arm mode such as `MANUAL` or `POSITION`. |
| GUI → Rover | `/arm/override/request` | `std_msgs/msg/String` | Enables or disables the arm override. |
| GUI → Rover | `/arm/telemetry/high_rate_request` | `shared_telemetry_interfaces/msg/TelemetryDemand` | Renews or releases this GUI instance's request for detail-page telemetry. |
| Driver → GUI | `/arm/telemetry/gui` | `rover_arm_interfaces/msg/ArmTelemetry` | Detailed arm driver snapshot, up to 10 Hz while high-rate telemetry is enabled. |
| Driver → GUI | `/arm/telemetry/joint_states` | `sensor_msgs/msg/JointState` | Joint positions and velocities, published at 10 Hz. GUI mission control reads this feed directly. |

### Rover Control and selected arm driver

| Direction | Topic | Type | Purpose |
| --- | --- | --- | --- |
| Rover → mock driver | `/arm/driver/joint_commands` | `shared_arm_interfaces/msg/ArmJointCommand` | Combined per-joint position targets and velocity setpoints. |
| Rover → real driver | `/arm/direct_drive` | `chasmata_arm_real_driver/msg/DirectDrive` | Real driver's per-motor manual command. |
| Rover → real driver | `/arm/control/lease` | `std_msgs/msg/UInt64` | Keeps Rover's real-driver control session active. |
| Rover → selected driver | `/arm/driver/high_rate_enabled` | `std_msgs/msg/Bool` | Enables or stops the driver's high-rate aggregate GUI telemetry. Rover sets this from active GUI demand leases. |
| Driver → Rover | `/arm/control/status` | `shared_telemetry_interfaces/msg/ArmControlStatus` | Readiness, health, ownership, feedback freshness, and command acknowledgement status. |
| Driver → Rover | `/arm/telemetry/rover` | `rover_arm_interfaces/msg/ArmTelemetry` | Driver-assembled health snapshot used by Rover for monitoring and recovery. |
| Driver → Rover and GUI mission control | `/arm/telemetry/joint_states` | `sensor_msgs/msg/JointState` | Direct joint feedback used by Rover trajectory checks, MoveIt feedback, and GUI mission control. |
| Driver → GUI ARM detail page | `/arm/telemetry/gui` | `rover_arm_interfaces/msg/ArmTelemetry` | Driver-assembled detailed snapshot, enabled on demand. |

The mock driver's command topic and the real driver's direct-drive topics are
different. Rover uses the selected backend to send commands to the active
driver. Both drivers publish the same telemetry interfaces. The aggregate
messages do not duplicate joint positions or velocities; those come from
`/arm/telemetry/joint_states`.

### Arm positioning path

| Direction | Interface | Purpose |
| --- | --- | --- |
| GUI → BaseStation | `/arm/ik/target_pose` topic | Requests a MoveIt target pose. |
| GUI → Rover and BaseStation | `/arm/ik/orientation_lock` topic | Chooses locked or unlocked positioning behavior. |
| BaseStation → Rover | `/arm_controller/follow_joint_trajectory` action | Sends the planned trajectory to Rover Control. |
| Rover → real driver | `/arm_real_controller/follow_joint_trajectory` action | Real backend forwards an accepted trajectory to the real controller. |
| Rover → mock driver | `/arm/driver/joint_commands` topic | Mock backend sends trajectory position targets and manual or unlocked-wrist velocity setpoints. |
| BaseStation → GUI | `/arm/ik/status` topic | Reports planning and execution progress. |

The mock trajectory backend executes the action within Rover Control and sends
setpoints to the mock driver. Both mock and real trajectory handling use the
driver's joint feedback and control status to report execution success or
failure.

## Drivetrain

### GUI and Rover Control

| Direction | Topic | Type | Purpose |
| --- | --- | --- | --- |
| GUI → Rover | `/drivetrain/control/joy` | `sensor_msgs/msg/Joy` | Manual or velocity gamepad input. |
| GUI → Rover | `/fma/drive/request` | `std_msgs/msg/String` | Requests a drive mode such as `MANUAL` or `VELOCITY`. |
| GUI → Rover | `/drivetrain/telemetry/high_rate_request` | `shared_telemetry_interfaces/msg/TelemetryDemand` | Renews or releases this GUI instance's request for DRIVE-page telemetry. |
| Driver → GUI DRIVE page | `/drivetrain/telemetry/gui` | `rover_drivetrain_interfaces/msg/DrivetrainTelemetry` | Detailed drivetrain snapshot, up to 10 Hz while high-rate telemetry is enabled. |

### Rover Control and selected drivetrain driver

| Direction | Topic | Type | Purpose |
| --- | --- | --- | --- |
| Rover → mock driver | `/drivetrain/driver/wheel_commands` | `std_msgs/msg/Float64MultiArray` | Mock driver's wheel-speed setpoints. |
| Rover → real driver, direct mode | `/drivetrain/driver/direct/wheel_speeds` | `std_msgs/msg/Float64MultiArray` | Real driver's direct wheel-speed setpoints. |
| Rover → real driver, velocity mode | `/drivetrain/driver/diff_drive_controller/cmd_vel` | `geometry_msgs/msg/TwistStamped` | Real driver's chassis velocity command. |
| Rover → selected driver | `/drivetrain/driver/high_rate_enabled` | `std_msgs/msg/Bool` | Enables or stops the driver's high-rate aggregate GUI telemetry. Rover sets this from active GUI demand leases. |
| Driver → Rover | `/drivetrain/telemetry/rover` | `rover_drivetrain_interfaces/msg/DrivetrainTelemetry` | Driver-assembled snapshot for monitoring, ECAM inputs, and recovery. |
| Driver → GUI DRIVE page | `/drivetrain/telemetry/gui` | `rover_drivetrain_interfaces/msg/DrivetrainTelemetry` | Driver-assembled live snapshot while high-rate telemetry is enabled. |

The selected driver assembles each `DrivetrainTelemetry` snapshot from the
feedback available to it. Unavailable fields are marked invalid. Rover sends
GUI demand to the driver as one enabled/disabled state; the GUI does not talk
to the driver directly.

## Telemetry demand flow

Arm and drivetrain use the same three-step demand flow:

1. Each GUI page publishes a `TelemetryDemand` lease to Rover while the page is
   open and releases it when closed.
2. Rover aggregates active, unexpired leases and publishes a `Bool` to the
   selected driver.
3. The driver publishes its GUI telemetry feed at up to 10 Hz while enabled.

The separate Rover telemetry feed remains at 1 Hz, with prompt fault or safety
updates. The demand topic is GUI-to-Rover; the enabled topic is Rover-to-driver.
