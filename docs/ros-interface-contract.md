# ROS interface contract

These ROS names, message types, field mappings, and state values are the shared
interface for GUI, base station, Rover Control, and the selected subsystem
drivers. Indices below are zero based. Arm joint positions and velocities use
radians and radians per second unless a field says otherwise.

The contract field describes only the message or action payload sent over ROS.
The behavior field describes how participants produce, interpret, and validate
that payload. The purpose field explains why an interface exists.

## Sample topic entry

This is an illustrative entry, not a topic implemented by the rover. Each
root field has a description in the comment immediately above it. The comments
are documentation only and keep the example in the same format as the real
entries below.

```yaml
# The exact ROS topic name used by publishers and subscribers.
topic: /example/status

# The ROS message type carried by this topic.
type: std_msgs/msg/String

# The component that sends the message.
publisher: Example node

# The component that receives the message.
subscriber: Example client

# The fields and values actually sent in the ROS message.
contract:
  data: {type: string, enum: [READY, BUSY]}

# How the sender and receiver use the payload.
behavior:
  publish_on_state_change: true

# Why this interface exists, in plain language.
purpose: Tells a client whether the example node is ready or busy.
```

## Topics

### Rover heartbeat

```yaml
topic: /rover/heartbeat
type: std_msgs/msg/Empty
publisher: Rover Control
subscriber: GUI
contract: {}
behavior:
  publish_after_interfaces_ready: true
  publish_rate_hz: 1
  qos: {reliability: reliable, durability: volatile, depth: 1}
  gui_ready_on_first_message: true
  gui_timeout_seconds: 3
purpose: Provides a periodic signal that subscribers use to detect whether Rover Control is reachable.
```

Example message:

```yaml
{}
```

The rover publishes this heartbeat so subscribers can detect whether Rover
Control remains reachable through ROS. If the messages stop, subscribers can
treat Rover Control as unavailable independently of base-station connectivity.

### Base-station heartbeat

```yaml
topic: /basestation/heartbeat
type: std_msgs/msg/Empty
publisher: Base-station arm MoveIt bridge
contract: {}
behavior:
  publish_on_bridge_startup: true
  publish_rate_hz: 1
  qos: {reliability: reliable, durability: volatile, depth: 1}
purpose: Provides a periodic signal that subscribers use to detect whether the base-station arm bridge is reachable.
```

Example message:

```yaml
{}
```

The base station publishes this heartbeat so subscribers can detect whether
the arm MoveIt bridge remains reachable through ROS. If the messages stop,
subscribers can treat the bridge as unavailable independently of rover
connectivity.

### Driver input

```yaml
topic: /drivetrain/control/joy
type: sensor_msgs/msg/Joy
publisher: GUI
subscriber: Rover Control
contract:
  header:
    stamp: {sec: 0, nanosec: 0}
    frame_id: ""
  axes:
    type: float32[]
  buttons:
    type: int32[]
behavior:
  axes:
    min_length: 6
    indices:
      "0..3": gamepad.axes[0..3]
      "4": left_trigger
      "5": right_trigger
    trigger_range: [0.0, 1.0]
    trigger_sources:
      left: gamepad.buttons[6]
      right: gamepad.buttons[7]
  buttons:
    values: [0, 1]
    trigger_indices_zeroed: [6, 7]
  publish_rate_hz: 50
  active_control: driver
  valid_input:
    axes_finite: true
    buttons_digital: true
purpose: Driver gamepad input. LT/RT are analogue axes[4]/axes[5] values in the range 0..1.
```

Example message:

```yaml
header:
  stamp: {sec: 0, nanosec: 0}
  frame_id: ""
axes: [0.0, 0.0, 0.0, 0.0, 0.0, 0.0]
buttons: [0, 0, 0, 0, 0, 0, 0, 0]
```

The GUI currently appends triggers after every browser gamepad axis. The
indices above match its output when the gamepad exposes four raw axes.

### Drivetrain telemetry for Rover

```yaml
topic: /drivetrain/telemetry/rover
type: rover_drivetrain_interfaces/msg/DrivetrainTelemetry
publisher: Selected mock or real drivetrain driver
subscriber: Rover Control
contract:
  stamp: {type: builtin_interfaces/msg/Time}
  hardware_active: {type: bool}
  wheel_states: {type: sensor_msgs/msg/JointState}
  wheel_states_valid: {type: bool}
  wheel_states_age_ms: {type: uint32}
  commands: {type: sensor_msgs/msg/JointState}
  commands_valid: {type: bool}
  commands_age_ms: {type: uint32}
  odometry: {type: nav_msgs/msg/Odometry}
  odometry_valid: {type: bool}
  odometry_age_ms: {type: uint32}
  linear_command: {type: geometry_msgs/msg/TwistStamped}
  linear_command_valid: {type: bool}
  linear_command_age_ms: {type: uint32}
  safety_fault_valid: {type: bool}
  safety_fault_age_ms: {type: uint32}
  safety_fault: {type: bool}
  communication_fault_valid: {type: bool}
  communication_fault_age_ms: {type: uint32}
  communication_fault: {type: bool}
  wheels: {type: rover_drivetrain_interfaces/msg/WheelTelemetry[]}
behavior:
  publish_rate_hz: 1
  publish_on_fault_or_safety_change: true
  unavailable_fields: {valid: false, values: not_used_as_measurements}
  purpose_for_rover: [monitoring, ECAM, recovery_snapshot]
purpose: Provides the selected drivetrain driver's complete aggregate for Rover monitoring.
```

### Drivetrain telemetry for GUI

```yaml
topic: /drivetrain/telemetry/gui
type: rover_drivetrain_interfaces/msg/DrivetrainTelemetry
publisher: Selected mock or real drivetrain driver
subscriber: GUI DRIVE page
contract: Same DrivetrainTelemetry payload as /drivetrain/telemetry/rover.
behavior:
  publish_while_high_rate_enabled: true
  maximum_publish_rate_hz: 10
  unavailable_fields: {valid: false, values: not_used_as_measurements}
purpose: Provides live drivetrain data while a GUI displays the DRIVE page.
```

### Drivetrain high-rate telemetry request

```yaml
topic: /drivetrain/telemetry/high_rate_request
type: shared_telemetry_interfaces/msg/TelemetryDemand
publisher: Each GUI DRIVE page instance
subscriber: Rover Control
contract:
  client_id: {type: string, unique_per_gui_instance: true}
  active: {type: bool}
behavior:
  refresh_rate_hz: 1
  active: DRIVE_page_is_open
  inactive: DRIVE_page_is_closed
  client_expiry_seconds: 3
  rover_aggregation: enabled_if_any_unexpired_client_is_active
purpose: Lets Rover Control determine whether any GUI requires live drivetrain telemetry.
```

### Drivetrain high-rate telemetry state

```yaml
topic: /drivetrain/driver/high_rate_enabled
type: std_msgs/msg/Bool
publisher: Rover Control
subscriber: Selected mock or real drivetrain driver
contract:
  data: {type: bool}
behavior:
  true: publish_live_GUI_telemetry
  false: stop_live_GUI_telemetry
purpose: Tells the drivetrain driver whether live GUI telemetry is requested.
```

### Arm gamepad input

```yaml
topic: /arm/control/joy
type: sensor_msgs/msg/Joy
publisher: GUI
subscriber: Rover Control
contract:
  header:
    stamp: {sec: 0, nanosec: 0}
    frame_id: ""
  axes:
    type: float32[]
  buttons:
    type: int32[]
behavior:
  axes:
    length: 10
    indices:
      "0": manual_base
      "1": manual_shoulder
      "3": gimbal_horizontal
      "4": manual_elbow_or_gimbal_vertical
      "6": wrist_yaw
      "7": wrist_pitch
      "8": right_trigger
      "9": left_trigger
    trigger_range: [0.0, 1.0]
    trigger_sources:
      "8": gamepad.buttons[7]
      "9": gamepad.buttons[6]
  buttons:
    length: 12
    values: [0, 1]
    source_indices: [0, 1, 3, 2, 4, 5, null, null, 8, 9, 16, 11]
    index_10_fallback_source: gamepad.buttons[10]
    fixed_zero_indices: [6, 7]
    left_bumper_index: 4
    clear_faults_index: 10
  joint_jog:
    manual:
      base_joint: axes[0]
      shoulder_joint: axes[1]
      elbow_joint: axes[4]
      yaw_joint: axes[6]
      pitch_joint: axes[7]
      roll_joint: axes[9] - axes[8]
      elbow_disabled_when: buttons[4] == 1
    position_unlocked:
      yaw_joint: axes[6]
      pitch_joint: axes[7]
      roll_joint: axes[9] - axes[8]
    position_locked: no_joint_jog
  publish_rate_hz: 50
  active_control: arm
  valid_input:
    axes_finite: true
    buttons_digital: true
purpose: Manual Arm gamepad input. LT/RT are analogue axes[8]/axes[9] values in the range 0..1.
```

Example message:

```yaml
header:
  stamp: {sec: 0, nanosec: 0}
  frame_id: ""
axes: [0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]
buttons: [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]
```

Rover maps each nonzero Arm axis to a velocity setpoint using the configured
`arm_manual_speed_rad_s` value for that joint.

### Arm driver joint commands

```yaml
topic: /arm/driver/joint_commands
type: shared_arm_interfaces/msg/ArmJointCommand
publisher: Rover Control
subscriber: Selected mock or real arm driver
contract:
  position_joint_names: {type: string[], meaning: names corresponding to positions}
  positions: {type: float64[], unit: rad, meaning: joint position targets}
  velocity_joint_names: {type: string[], meaning: names corresponding to velocities}
  velocities: {type: float64[], unit: rad/s, meaning: joint velocity setpoints}
behavior:
  position_names_and_values: equal_length
  velocity_names_and_values: equal_length
  empty_groups: allowed_if_other_group_nonempty
  names: configured_joint_names_unique_across_both_groups
  invalid_or_nonfinite_values: reject_entire_message
  positions: radians; constrained_by_configured_joint_limits
  velocities: radians_per_second; constrained_by_configured_joint_velocity_limits
  omitted_joints: retain_previous_command
  velocity_setpoints: refreshed_while_motion_is_requested; driver_watchdog_stops_stale_commands
  producers: Rover_Core_manual_control_and_trajectory_execution
purpose: Backend-neutral joint setpoints from Rover Control to the selected arm driver.
```

Example message:

```yaml
position_joint_names: [base_joint, shoulder_joint]
positions: [0.1, 0.5]
velocity_joint_names: [yaw_joint, pitch_joint]
velocities: [0.2, 0.0]
```

The same command topic is used with the mock and real driver. Rover Core owns
mode selection, joystick mapping, trajectory validation, and trajectory
setpoint generation. The driver executes setpoints and publishes measured
joint feedback separately on `/arm/telemetry/joint_states`.

### Arm rearm

```yaml
service: /arm/rearm
type: std_srvs/srv/Trigger
server: Rover Control
client: GUI or operator tooling
behavior:
  forwards_to: /arm/driver/rearm
  response: selected_driver_result
  unavailable_driver: {success: false, message: Selected_arm_driver_rearm_service_is_unavailable}
purpose: Stable backend-neutral recovery endpoint; the selected driver enforces its safety checks.
```

```yaml
service: /arm/driver/rearm
type: std_srvs/srv/Trigger
server: Selected mock or real arm driver
client: Rover Control
behavior:
  public_access: through_/arm/rearm
  decision: selected_driver_safety_and_readiness_checks
purpose: Internal driver rearm request forwarded by Rover Control.
```

### Arm driver control status

```yaml
topic: /arm/control/status
type: shared_telemetry_interfaces/msg/ArmControlStatus
publisher: Selected mock or real arm driver
subscriber: Rover Control
contract:
  hardware_active: {type: bool}
  estop_clear: {type: bool}
  feedback_fresh: {type: bool}
  motor_status_safe: {type: bool}
  motion_inhibited: {type: bool}
  controller_ready: {type: bool}
  reason: {type: string}
  control_fault_latched: {type: bool}
  can_fault_latched: {type: bool}
  encoder_fault_latched: {type: bool}
  direct_ready: {type: bool}
  joint_names: {type: string[]}
  joint_can_ids: {type: uint32[]}
  joint_max_velocity_rpm: {type: float64[]}
  direct_request_ids: {type: uint64[], reserved: true}
  control_owner: {type: uint8, reserved: true}
behavior:
  publish_on_state_change: true
  used_for: [hardware_readiness, feedback_freshness, safety_inhibition]
  direct_ready: hardware_and_feedback_allow_joint_commands
  controller_ready: direct_ready_and_position_feedback_within_controller_limits
  ownership_handshake: none
  command_acknowledgement: none
purpose: Reports driver readiness, feedback health, and motion inhibition to Rover Control.
```

### Arm orientation lock

```yaml
topic: /arm/ik/orientation_lock
type: std_msgs/msg/Bool
publisher: GUI
subscriber: Rover Control and base-station MoveIt bridge
contract:
  data: {type: bool}
behavior:
  data:
    values: {false: UNLOCKED, true: LOCKED}
  unlocked_trajectory_joints: nonempty_subset_of_J1_to_J3_or_all_J1_to_J6
  locked_trajectory_joints: all_J1_to_J6
purpose: Selects Position-mode UNLOCKED (false) or LOCKED (true) execution.
```

Example message:

```yaml
data: true
```

### Arm IK effective orientation lock state

```yaml
topic: /arm/ik/orientation_lock/state
type: std_msgs/msg/Bool
publisher: Rover Core arm backend
subscriber: Base-station MoveIt bridge
contract:
  data: {type: bool}
behavior:
  publish_on_startup: true
  publish_while_running: true
  publish_on_lock_request: true
  qos: {reliability: reliable, durability: transient_local, depth: 1}
purpose: Confirms Rover Core received the requested lock state before MoveIt plans or executes a trajectory.
```

### MoveIt target pose

```yaml
topic: /arm/ik/target_pose
type: geometry_msgs/msg/PoseStamped
publisher: GUI Arm MoveIt provider
subscriber: Base-station MoveIt bridge
contract:
  header:
    frame_id: base_link
    stamp:
      sec: {type: int32}
      nanosec: {type: uint32}
  pose:
    position: {fields: [x, y, z], type: float64, unit: m}
    orientation: {fields: [x, y, z, w], type: float64, format: quaternion}
behavior:
  stamp_encoding:
    sec: floor(request_id / 1000000000)
    nanosec: request_id % 1000000000
  finite_pose_values: true
  request_id_from_stamp: sec * 1000000000 + nanosec
  zero_stamp_fallback: bridge_sequence_counter
  orientation_mode_source: /arm/ik/orientation_lock
  new_target_effect: supersede_previous_planning_and_trajectory
purpose: Requests arm positioning through base-station MoveIt.
```

Example message:

```yaml
header:
  stamp: {sec: 0, nanosec: 1}
  frame_id: base_link
pose:
  position: {x: 0.30, y: 0.0, z: 0.40}
  orientation: {x: 0.0, y: 0.0, z: 0.0, w: 1.0}
```

### MoveIt execution status

```yaml
topic: /arm/ik/status
type: shared_telemetry_interfaces/msg/ArmMoveItStatus
publisher: Base-station MoveIt bridge
subscriber: GUI Arm MoveIt provider
contract:
  request_id: {type: uint64}
  state:
    type: string
    enum: [PLANNING, EXECUTING, SUCCEEDED, CANCELED, FAILED]
  message: {type: string}
behavior:
  request_id_source: /arm/ik/target_pose.header.stamp
  gui_correlation: request_id_must_match_active_request
  message_default: ""
purpose: Reports the progress and result of a MoveIt arm request.
```

Example message:

```yaml
request_id: 1
state: PLANNING
message: ""
```

### Arm mission-control telemetry

```yaml
topic: /arm/telemetry/joint_states
type: sensor_msgs/msg/JointState
publisher: Selected mock or real arm driver
subscriber: Rover Control, GUI mission control, and base-station MoveIt bridge
contract:
  header:
    stamp: {sec: int32, nanosec: uint32}
  name:
    type: string[]
  position: {type: float64[], unit: rad}
  velocity: {type: float64[], unit: rad/s}
  effort: {type: float64[]}
behavior:
  stamp: current_ros_time
  joint_order: [base_joint, shoulder_joint, elbow_joint, yaw_joint, pitch_joint, roll_joint]
  position_and_velocity_length: 6
  position_and_velocity_order: name
  publish_rate_hz: 10
  publish_on_state_change: true
  qos: {depth: 10}
purpose: Continuous joint positions and velocities needed by mission control.
```

### Arm Rover telemetry

```yaml
topic: /arm/telemetry/rover
type: rover_arm_interfaces/msg/ArmTelemetry
publisher: Selected mock or real arm driver
subscriber: Rover Control
contract:
  stamp: {type: builtin_interfaces/Time, meaning: snapshot_time}
  control_status: {type: shared_telemetry_interfaces/msg/ArmControlStatus}
  control_status_valid: bool
  control_status_age_ms: uint32
  joint_commands: {type: sensor_msgs/msg/JointState, meaning: commanded_joint_positions}
  joint_commands_valid: bool
  joint_commands_age_ms: uint32
  motor_status: {type: rover_arm_interfaces/msg/MotorStat1[]}
  motor_detail: {type: rover_arm_interfaces/msg/MotorStat2[]}
  motor_telemetry_valid: bool
  motor_telemetry_age_ms: uint32
  direct_commands: {type: rover_arm_interfaces/msg/ArmCommand[]}
  direct_commands_valid: bool
  direct_commands_age_ms: uint32
behavior:
  stamp: current_ros_time
  publish_rate_hz: 1
  publish_immediately_on_fault_or_safety_change: true
  invalid_group: {valid: false, age_ms: 4294967295, values: not_used_as_measurements}
  joint_positions_and_velocities: published_on_/arm/telemetry/joint_states
purpose: Complete arm health telemetry for monitoring, ECAM inputs, and recovery.
```

### Arm GUI telemetry

```yaml
topic: /arm/telemetry/gui
type: rover_arm_interfaces/msg/ArmTelemetry
publisher: Selected mock or real arm driver
subscriber: GUI ARM detail page
contract:
  payload: same_as_/arm/telemetry/rover
  snapshot_stamp: current_ros_time
  each_group_has_validity_and_age: true
behavior:
  publish_while_high_rate_enabled: true
  maximum_publish_rate_hz: 10
  invalid_group: {valid: false, age_ms: 4294967295, values: not_used_as_measurements}
purpose: Provides detailed arm motor, command, and control telemetry on page demand.
```

### Arm high-rate telemetry demand

```yaml
topic: /arm/telemetry/high_rate_request
type: shared_telemetry_interfaces/msg/TelemetryDemand
publisher: Each GUI ARM detail page instance
subscriber: Rover Control
contract:
  client_id: {type: string, unique_per_gui_instance: true}
  active: {type: bool}
behavior:
  refresh_rate_hz: 1
  active: ARM_detail_page_is_open
  inactive: ARM_detail_page_is_closed
  client_expiry_seconds: 3
  rover_aggregation: enabled_if_any_unexpired_client_is_active
purpose: Lets Rover enable detailed arm telemetry while an ARM detail page is displayed.
```

```yaml
topic: /arm/driver/high_rate_enabled
type: std_msgs/msg/Bool
publisher: Rover Control
subscriber: Selected mock or real arm driver
contract: true while any ARM detail page lease is active.
```

The `ArmTelemetry` aggregate contains `control_status`, joint commands,
per-motor telemetry, and direct commands. Every group includes validity and
sample age. Joint position and velocity are published only on
`/arm/telemetry/joint_states`. The driver publishes the same message type on
both aggregate topics. `/arm/control/status` remains a separate control contract;
`/arm/ik/status` remains BaseStation-owned planner status.

Mock fault injection is a mock-only service:

```yaml
service: /mock/arm/set_fault
type: chasmata_arm_mock_driver/srv/SetFault
request: {motor_id: 1..6, fault_bits: 0..255}
response: {success: bool, message: string}
behavior: fault_bits_zero_clears_the_motor_fault
```

### Drive mode request

```yaml
topic: /fma/drive/request
type: std_msgs/msg/String
publisher: GUI
subscriber: Rover Control
contract:
  data:
    type: string
    enum: [MANUAL, VELOCITY, MANAGED]
behavior:
  gui_values: [MANUAL, VELOCITY]
  normalization: [trim, uppercase]
  acknowledgement:
    pending_in: /fma/state.drive.pending
    confirmed_in: /fma/state.drive.confirmed
  invalid_value:
    reported_in: /fma/state.drive.rejected
purpose: Driver mode value, such as VELOCITY.
```

Example message:

```yaml
data: VELOCITY
```

### Arm mode request

```yaml
topic: /fma/arm/request
type: std_msgs/msg/String
publisher: GUI
subscriber: Rover Control
contract:
  data:
    type: string
    enum: [MANUAL, POSITION, MANAGED, STOWED]
behavior:
  gui_values: [MANUAL, POSITION]
  normalization: [trim, uppercase]
  acknowledgement:
    pending_in: /fma/state.arm.pending
    confirmed_in: /fma/state.arm.confirmed
  invalid_value:
    reported_in: /fma/state.arm.rejected
purpose: Arm mode value, such as POSITION.
```

Example message:

```yaml
data: POSITION
```

### Arm Override request

```yaml
topic: /arm/override/request
type: std_msgs/msg/String
publisher: GUI
subscriber: Rover Control
contract:
  data:
    type: string
    enum: [ENABLE, DISABLE]
behavior:
  normalization: [trim, uppercase]
  acknowledgement:
    pending_in: /fma/state.arm_override.pending
    state_in: /fma/state.arm_override.state
  effects:
    ENABLE: {arm_override: ACTIVE}
    DISABLE: {arm_override: INACTIVE}
  invalid_value: ignore
purpose: Arm Override command: ENABLE or DISABLE.
```

Example message:

```yaml
data: ENABLE
```

### Gimbal priority request

```yaml
topic: /fma/gimbal/request
type: std_msgs/msg/String
publisher: GUI
subscriber: Rover Control
contract:
  data:
    type: string
    enum: [DRIVER, "ARM OPS"]
behavior:
  normalization: [trim, uppercase]
  acknowledgement:
    pending_in: /fma/state.gimbal_priority.pending
    confirmed_in: /fma/state.gimbal_priority.confirmed
  pending_request_policy: latest_wins
  invalid_value: ignore
purpose: Temporary Gimbal priority request: DRIVER or ARM OPS.
```

Example message:

```yaml
data: "ARM OPS"
```

The mock uses mode_ack_delay_ms with a 150 ms default for these four requests.
It clears invalid Drive and Arm mode rejections after 0.5 seconds. A real rover
publishes pending and confirmed states as its Control package processes them.

### FMA state

```yaml
topic: /fma/state
type: shared_telemetry_interfaces/msg/FmaState
publisher: Rover Control
subscriber: >-
  Each GUI through its direct Rover ROSbridge connection
contract:
  schema: {type: string, const: dcr/fma-state/v1}
  sequence: {type: uint64}
  drive:
    type: shared_telemetry_interfaces/msg/FmaModeState
    confirmed: {type: string, enum: [MANUAL, VELOCITY, MANAGED], absent: ""}
    pending: {type: string, enum: [MANUAL, VELOCITY, MANAGED], absent: ""}
    rejected: {type: string, absent: ""}
  arm:
    type: shared_telemetry_interfaces/msg/FmaModeState
    confirmed: {type: string, enum: [MANUAL, POSITION, MANAGED, STOWED], absent: ""}
    pending: {type: string, enum: [MANUAL, POSITION, MANAGED, STOWED], absent: ""}
    rejected: {type: string, absent: ""}
  law: {type: string, enum: [NORMAL, ALTERNATE, DIRECT]}
  arm_override:
    type: shared_telemetry_interfaces/msg/ArmOverrideState
    state: {type: string, enum: [INACTIVE, ACTIVE]}
    pending: {type: string, enum: [ENABLE, DISABLE], absent: ""}
  system: {type: string, enum: [GOOD, DEGRADED, FAULT, "E-STOP"]}
  gimbal_priority:
    type: shared_telemetry_interfaces/msg/FmaModeState
    confirmed: {type: string, enum: [DRIVER, "ARM OPS"], absent: ""}
    pending: {type: string, enum: [DRIVER, "ARM OPS"], absent: ""}
    rejected: {type: string, absent: ""}
behavior:
  sequence: {min: 1, monotonic: true}
  publish: {at_startup: true, on_state_change: true, refresh_rate_hz: 1}
  qos: {reliability: reliable, durability: transient_local, depth: 1}
purpose: FMA telemetry broadcast.
```

The BaseStation ROSbridge exposes the Rover-published topic from the shared ROS
graph. It does not republish or change the FMA state.

Example initial message from the mock:

```yaml
schema: dcr/fma-state/v1
sequence: 1
drive: {confirmed: "", pending: "", rejected: ""}
arm: {confirmed: "", pending: "", rejected: ""}
law: NORMAL
arm_override: {state: INACTIVE, pending: ""}
system: GOOD
gimbal_priority: {confirmed: "", pending: "", rejected: ""}
```

The mock reports `system: GOOD` and an empty string for
`gimbal_priority.rejected` when no rejection is active.

### ECAM source snapshots

```yaml
topic: /ecam/alerts/source
type: shared_telemetry_interfaces/msg/EcamAlertSourceSnapshot
publisher: GUI source service or a Rover/BaseStation participant
subscriber: Rover and BaseStation ECAM aggregators
contract:
  source: {type: string, enum: [driver, ecam, arm, basestation, rover]}
  timestamp: {type: builtin_interfaces/msg/Time}
  active_codes:
    type: string[]
    semantics: complete_snapshot_for_source
    unique: true
behavior:
  publish: {on_active_set_change: true, on_connection_recovery: true}
  gui_transport: Rover while its heartbeat is available, otherwise BaseStation when connected
  qos: {reliability: reliable, durability: transient_local, depth: 1}
purpose: Reports the current active ECAM codes from one participant.
```

Example:

```yaml
source: driver
timestamp: {sec: 123, nanosec: 456000000}
active_codes: [DRIVE_CONTROLLER_OFFLINE]
```

The GUI reports as `driver`, `arm`, or `ecam` according to its active route.
Rover and BaseStation participants use the corresponding source name. Each
message replaces that source's previous code set.

### Combined ECAM alerts

```yaml
topic: /ecam/alerts
type: shared_telemetry_interfaces/msg/EcamAlerts
publisher: Rover primary aggregator or BaseStation failover aggregator
subscriber: GUI alert services and BaseStation aggregator
contract:
  timestamp: {type: builtin_interfaces/msg/Time}
  authority: {type: string, enum: [rover, basestation]}
  sources: {type: shared_telemetry_interfaces/msg/EcamAlertSourceSnapshot[]}
behavior:
  sources: latest_complete_snapshot_per_source
  active_codes: union_of_all_source_snapshots
  base_station_takeover_after_rover_heartbeat_timeout_seconds: 3
  handback: resend_non_rover_snapshots_then_wait_for_rover_reflection
  qos: {reliability: reliable, durability: transient_local, depth: 1}
purpose: Shares the latest combined ECAM alert state with operator displays.
```

Example:

```yaml
timestamp: {sec: 123, nanosec: 457000000}
authority: rover
sources:
  - source: driver
    timestamp: {sec: 123, nanosec: 456000000}
    active_codes: [DRIVE_CONTROLLER_OFFLINE]
  - source: arm
    timestamp: {sec: 123, nanosec: 455000000}
    active_codes: []
```

Rover normally combines source snapshots. BaseStation caches source and Rover
combined snapshots and publishes a combined state after `/rover/heartbeat` has
been absent for three seconds. When Rover returns, BaseStation resends its
latest non-Rover source snapshots and waits for a Rover-authority combined
snapshot containing those versions before returning to relay-only operation.
The `authority` field lets consumers and the standby aggregator identify which
participant produced the combined snapshot.

## Actions

### MoveIt planning action

```yaml
action: /move_action
type: moveit_msgs/action/MoveGroup
action_client: Base-station MoveIt bridge
action_server: MoveIt move_group
contract:
  goal:
    planning_options: {type: moveit_msgs/msg/PlanningOptions}
    request: {type: moveit_msgs/msg/MotionPlanRequest}
  result:
    error_code: {type: moveit_msgs/msg/MoveItErrorCodes}
    planned_trajectory: {type: moveit_msgs/msg/RobotTrajectory}
behavior:
  planning_options: {plan_only: true, replan: false}
  request:
    pipeline_id: ompl
    num_planning_attempts: 5
    allowed_planning_time_seconds: 5
    max_velocity_scaling_factor: 0.5
    max_acceleration_scaling_factor: 0.5
  success_error_code_val: MoveItErrorCodes.SUCCESS
purpose: Requests joint-space motion plans from MoveIt.
```

Example unlocked goal fields. The bridge fills the current start state and
leaves other message fields at their ROS defaults.

```yaml
planning_options:
  plan_only: true
  replan: false
request:
  group_name: position_arm
  pipeline_id: ompl
  num_planning_attempts: 5
  allowed_planning_time: 5.0
  max_velocity_scaling_factor: 0.5
  max_acceleration_scaling_factor: 0.5
  goal_constraints:
    - position_constraints:
        - header:
            stamp: {sec: 0, nanosec: 0}
            frame_id: base_link
          link_name: j4_pivot_link
          constraint_region:
            primitives:
              - type: 1
                dimensions: [0.01, 0.01, 0.01]
            primitive_poses:
              - position: {x: 0.30, y: 0.0, z: 0.40}
                orientation: {x: 0.0, y: 0.0, z: 0.0, w: 1.0}
          weight: 1.0
```

This action is internal to the base station's MoveIt stack.

### Arm trajectory

```yaml
action: /arm_controller/follow_joint_trajectory
type: control_msgs/action/FollowJointTrajectory
action_client: Base-station MoveIt bridge
action_server: Rover Control
contract:
  goal:
    trajectory:
      joint_names: {type: string[]}
      points:
        type: trajectory_msgs/msg/JointTrajectoryPoint[]
        fields:
          positions: {type: float64[], unit: rad}
          time_from_start: {type: duration}
    goal_time_tolerance: {type: duration}
  feedback:
    joint_names: {type: string[]}
    actual:
      positions: {type: float64[], unit: rad}
      velocities: {type: float64[], unit: rad/s}
  result:
    error_code: {type: int32, definition: FollowJointTrajectory.Result}
    error_string: {type: string}
behavior:
  goal:
    admission: confirmed_position_mode_and_no_active_trajectory
    joint_names:
      unique: true
      unlocked: nonempty_subset_of_J1_to_J3_or_all_J1_to_J6
      locked: all_J1_to_J6
    points:
      min_length: 1
      positions: {length: joint_names.length, finite: true}
      time_from_start: {order: nondecreasing}
      final_time_from_start: {exclusive_min: 0}
    joint_limits_deg:
      base_joint: [-185, 185]
      shoulder_joint: [-5, 185]
      elbow_joint: [-5, 275]
      yaw_joint: [-95, 185]
      pitch_joint: [-5, 215]
      roll_joint: [-185, 185]
  feedback:
    joint_names: goal.trajectory.joint_names
    actual_order: joint_names
    actual_positions_and_velocities: /arm/telemetry/joint_states
  result:
    success: driver_reported_positions_within_goal_tolerance_before_goal_time_expires
    driver_inhibited_or_unhealthy: abort_active_trajectory
    mode_change: stop_trajectory_commands_and_abort
    recoverable_idle_stop: send_measured_position_hold_when_driver_controller_ready
    settling: refresh_final_position_until_goal_reached_or_goal_time_expires
  default_tolerances:
    path_position_rad: 0.15
    goal_position_rad: 0.02
    stopped_velocity_rad_s: 0.05
    goal_time_s: 3.0
  cancel_response: stop_trajectory_commands_then_accept
purpose: Timed J1-J3 partial trajectory in UNLOCKED mode or complete J1-J6 trajectory in LOCKED mode.
```

Example goal for an UNLOCKED J1-J3 trajectory:

```yaml
trajectory:
  header:
    stamp: {sec: 123, nanosec: 456}
    frame_id: ""
  joint_names: [base_joint, shoulder_joint, elbow_joint]
  points:
    - positions: [0.0, 0.2, 0.4]
      velocities: []
      accelerations: []
      effort: []
      time_from_start: {sec: 0, nanosec: 0}
    - positions: [0.1, 0.25, 0.35]
      velocities: []
      accelerations: []
      effort: []
      time_from_start: {sec: 1, nanosec: 0}
```

The Control scaffold currently rejects every trajectory goal. The mock rover
accepts goals with the joint sets and timing specified above, emits feedback
about every 0.02 seconds, and uses SUCCESSFUL, INVALID_JOINTS, or INVALID_GOAL
in its result.

## Team additions

Autonomy interfaces will be added here once their topic names and interface
details are available. Keep this catalog as the shared reference and link to it
from implementation-specific documentation.
