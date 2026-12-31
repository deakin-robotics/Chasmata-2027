# Rover arm control

ROS 2 Jazzy control stack for the rover's six degree of freedom arm. The arm uses `ros2_control` and CAN. The end effector has a separate driver.

The driver starts inhibited. Its default hardware profile disables motion. Mock tests do not establish that a gravity loaded physical arm will remain supported after CAN, motor power or torque loss.

To assign the six motors, run `ros2 run chasmata_arm_real_driver configure_arm_motors ~/arm-setup --interface can0` with one motor connected at a time. After assembly, the generated profile lets the operator register the physically folded arm in joint coordinates.

## Architecture

```mermaid
flowchart LR
    moveit["MoveIt 2 or trajectory client"]
    control["Rover Core<br/>shared mode, lock, joystick, trajectory behavior"]
    estop[/"/estop<br/>live safety heartbeat"/]

    subgraph rover["Rover"]
      cm["controller_manager<br/>ros2_control_node"]
      hw["ArmHardwareInterface<br/>50 Hz read/write"]
      bridge["nobleo_socketcan_bridge<br/>upstream package"]
      motors["Six arm motors<br/>CAN IDs 0x01 to 0x06"]
      broadcaster["joint_state_broadcaster"]
      telemetry["/motor_stat_1<br/>/motor_stat_2"]
      states["/arm/telemetry/joint_states"]
      aggregate["/arm/telemetry/rover<br/>/arm/telemetry/gui"]
      status["/arm/control/status"]
      cm --> broadcaster
      control -->|/arm/driver/joint_commands| hw
      estop --> hw
      hw -->|/socketcan_bridge/tx| bridge
      bridge -->|CAN| motors
      motors -->|CAN status| bridge
      bridge -->|/socketcan_bridge/rx| hw
      hw --> telemetry
      hw -->|joint state interfaces| broadcaster
      broadcaster --> states
      hw --> aggregate
      hw --> status
    end
    moveit --> control
    control -->|trajectory action result| moveit
    states --> moveit
```

The arm hardware plugin publishes CAN frames on `/socketcan_bridge/tx` and receives them from `/socketcan_bridge/rx`. The bridge selects and opens the physical CAN interface; the plugin's `can_interface` URDF value is descriptive and does not configure SocketCAN. The upstream `nobleo_socketcan_bridge` package has not been modified by this project.

A separate USB mock bridge can emulate the motor CAN protocol through the Arduino on `/dev/ttyUSB0`. Run either the mock transport or the physical SocketCAN bridge on the arm topics, never both at once.

## Six joint reference

Ranges and speeds below are read from the commissioned `real/config/robot_arm.urdf`. The range entries are model limits, not measured safe physical limits. All six configured joints currently have a URDF velocity limit of 1 rad/s. That limit constrains software commands; it does not set or verify a motor controller's speed or current limit.

| Joint | CAN ID | Position range (rad) | Position range (degrees) | URDF velocity |
| --- | ---: | ---: | ---: | ---: |
| `base_joint` | `0x01` | -3.2288 to 3.2288 | -185 to 185 | 1.0 rad/s |
| `shoulder_joint` | `0x02` | -0.0873 to 3.2288 | -5 to 185 | 1.0 rad/s |
| `elbow_joint` | `0x03` | -0.0873 to 4.7997 | -5 to 275 | 1.0 rad/s |
| `yaw_joint` | `0x04` | -1.6581 to 3.2288 | -95 to 185 | 1.0 rad/s |
| `pitch_joint` | `0x05` | -0.0873 to 3.7525 | -5 to 215 | 1.0 rad/s |
| `roll_joint` | `0x06` | -3.2288 to 3.2288 | -185 to 185 | 1.0 rad/s |

The operator confirmed a 1:1 mechanical motor-to-joint ratio with no gearbox. Encoder zero, direction, firmware units and physical limits still need hardware confirmation. CAN ID assignments are the historical software mapping; verify the devices on the actual bus. CAN ID `0x07` is used by the separate end-effector controller.

## CAN commands and status

Standard arm commands use the selected motor's CAN ID, except fault clear (`0x00`) and the broadcast status requests (`0xFF`). `DLC` is the number of valid data bytes. Multi-byte values use little-endian byte order.

### Commands

| Command byte (`data[0]`) | CAN ID | DLC | Remaining payload | Meaning |
| --- | --- | ---: | --- | --- |
| `0xC1` | Motor ID | 5 | `data[1..4]`: signed `int32`, RPM × 100 | Speed command; current driver sends zero-speed frames for stop/inhibit |
| `0xC2` | Motor ID | 5 | `data[1..4]`: signed `int32`, degrees × 16384 / 360 | Absolute position command |
| `0xB1` | Motor ID | 1 | None | Set motor home; current driver does not call this automatically |
| `0xAF` | `0x00` | 1 | None | Clear motor faults; requires a verified hardware recovery procedure and is not sent automatically |
| `0xA4` | `0xFF` | 1 | None | Request status 1 from motors |
| `0xAE` | `0xFF` | 1 | None | Request status 2 from motors |

### Status responses

Both status replies are 8-byte frames from the responding motor's CAN ID. These fields reflect the current `Motor` parser; confirm compatibility with the exact controller firmware.

| Reply | Byte(s) | Encoding / scale | Parsed field |
| --- | --- | --- | --- |
| `0xA4` | `data[1]` | Unsigned byte | Temperature |
| `0xA4` | `data[2..3]` | Little-endian signed `int16` × 0.001 | Motor current |
| `0xA4` | `data[4..5]` | Little-endian signed `int16` × 0.01 | Motor speed (RPM) |
| `0xA4` | `data[6..7]` | Little-endian unsigned `uint16` × 360 / 16384 | Wrapped encoder angle (degrees) |
| `0xAE` | `data[1..2]` | Little-endian unsigned `uint16` × 0.01 | Bus voltage |
| `0xAE` | `data[3..4]` | Little-endian unsigned `uint16` × 0.01 | Bus current |
| `0xAE` | `data[6]` | `0` disabled; `1` voltage; `2` current; `3` speed; `4` position | Controller mode |
| `0xAE` | `data[7]` | Bit flags: 0 voltage, 1 current, 2 temperature, 3 encoder, 6 hardware, 7 software | Faults |

The A4/Ae response layout and units are implemented in [`motor.cpp`](real/chasmata_arm_real_driver/src/motor.cpp). Bytes not listed above are unused by this parser.

## Interfaces and safety behavior

| Interface | Type | Purpose |
| --- | --- | --- |
| `/arm/driver/joint_commands` | `shared_arm_interfaces/msg/ArmJointCommand` | Joint position setpoints in radians and velocity setpoints in radians per second |
| `/arm/ik/orientation_lock/state` | `std_msgs/msg/Bool` | Rover Core's effective lock state for BaseStation MoveIt coordination |
| `/estop` | `std_msgs/msg/Bool` | Live stop state; clear heartbeat expires after 500 ms |
| `/arm/rearm` | `std_srvs/srv/Trigger` | Rover Core's backend-neutral recovery service; forwards to the selected driver's `/arm/driver/rearm` |
| `/arm_controller/follow_joint_trajectory` | `control_msgs/action/FollowJointTrajectory` | Rover Core trajectory action; generated setpoints use the shared command topic |
| `/arm/telemetry/joint_states` | `sensor_msgs/msg/JointState` | Continuous 10 Hz joint position and velocity feedback for Rover, GUI, and MoveIt |
| `/arm/telemetry/rover` | `rover_arm_interfaces/msg/ArmTelemetry` | Driver aggregate at 1 Hz and immediate fault/safety changes |
| `/arm/telemetry/gui` | `rover_arm_interfaces/msg/ArmTelemetry` | Detailed aggregate up to 10 Hz while the ARM detail page is open |
| `/arm/telemetry/high_rate_request` | `shared_telemetry_interfaces/msg/TelemetryDemand` | GUI-to-Rover lease for detailed ARM telemetry |
| `/arm/driver/high_rate_enabled` | `std_msgs/msg/Bool` | Rover-to-driver aggregate live telemetry demand |
| `/motor_stat_1`, `/motor_stat_2` | `rover_arm_interfaces` messages | Motor encoder and controller telemetry |
| `/arm/control/status` | `shared_telemetry_interfaces/msg/ArmControlStatus` | Driver readiness, feedback freshness and inhibit reason |
| `/mock/arm/set_fault` | `chasmata_arm_mock_driver/srv/SetFault` | Mock-only, hardware-free fault injection for ECAM testing |
| `/socketcan_bridge/tx`, `/socketcan_bridge/rx` | `can_msgs/msg/Frame` | CAN transport to and from the bridge |

The driver latches inhibition on E-stop assertion or heartbeat loss after the first clear heartbeat, and on lifecycle shutdown or error. Feedback loss, reported motor faults, overspeed and CAN errors stop motion and allow a fresh command once the respective condition clears. Rover Core owns mode and trajectory policy; the driver validates and executes setpoints. A stop request cannot cross a disconnected CAN bus or guarantee torque after power loss.

Rover Core validates trajectory bounds. The driver independently applies configured joint limits and slew limits to every received position setpoint.

An unresolved encoder position allows direct speed with fresh feedback and blocks position control for the affected joint. After encoder feedback is lost, the driver retains its prior turn reference and resumes tracking at the closest equivalent angle when feedback returns. For profiles with `*_motor_turns_per_joint_turn`, multi-turn count `0` (`0xA3`) maps directly to `0.0 rad` (zero motors via `can-utils`).

## Trajectory speed and catch-up

Set `rover.ros__parameters.arm_trajectory_speed_scale` in the active
`arm_config.yaml` and restart Rover Core. Production uses
[arm_config.example.yaml](real/config/arm_config.example.yaml) as its template.
The development launch uses [arm_manual.example.yaml](../../../rover_core/config/arm_manual.example.yaml).
Use a decimal greater than zero and at most `1.0`. The default `1.0` follows
MoveIt timing. At `0.6`, a six-second trajectory takes about ten seconds
before any catch-up or settling time.

Rover Core uses fresh joint feedback to slow the whole trajectory when a
commanded joint exceeds 40% of its position path tolerance. Playback pauses
at 70% and can resume below 60%, ramping back to the configured speed.
In unlocked mode only joints in the trajectory affect playback. While paused,
Rover Core keeps sending the current target so the motors can catch up.

Two seconds of cumulative delay from tracking corrections aborts the action
with `PATH_TOLERANCE_VIOLATED`. The configured speed reduction does not count
toward this budget. Path tolerances and driver watchdogs apply throughout.
The goal settling allowance starts when Rover Core sends the final target.

## Package layout

```text
rover/subsystems/control/arm/
|-- docs/                       # Shared interface docs
|-- mock/chasmata_arm_mock_driver/
`-- real/
    |-- config/                 # Real hardware and operator configuration
    |-- chasmata_arm_real_driver/
    |-- nobleo_socketcan_bridge/ # Upstream SocketCAN bridge package
    |-- rover_arm_interfaces/
    `-- rover_end_effector_driver/
```

The single-joint profile is an example with motion disabled and provisional limits. Calibrate it for the secured motor before enabling a local bench copy.
