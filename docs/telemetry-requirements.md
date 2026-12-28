# GUI Telemetry Requirements

This document defines the telemetry required by the GUI/base station for the
Functional Mode Annunciator (FMA), Electronic Centralized Advisory Monitor
(ECAM), and System Display (SD) pages. It defines what the GUI needs to
receive. The selected arm and drivetrain drivers assemble their aggregates;
Rover monitors the 1 Hz streams, manages GUI telemetry demand, and publishes the
recovery snapshot.

## Delivery rules

Telemetry is divided into immediate state-change updates, dynamic telemetry,
operational telemetry, and a complete 1 Hz recovery snapshot. The drivetrain
driver publishes a 1 Hz monitoring stream and a separate live GUI stream. The
GUI stream is enabled while at least one GUI displays the DRIVE page and is
capped at 10 Hz; actual updates depend on bus capacity.

Every telemetry value must include validity or staleness information. When ROS
is connected, the GUI must show unavailable or unknown state when data is stale
or missing rather than continue to present old data as current. Without an FMA
telemetry feed, the FMA and dependent displays use their overall unavailable
state instead of rendering individual telemetry values.

### DRIVE telemetry topics

The selected mock or real drivetrain driver publishes
`rover_drivetrain_interfaces/msg/DrivetrainTelemetry` on two topics:

- `/drivetrain/telemetry/rover` at 1 Hz, with immediate updates when reported
  fault or safety state changes. Rover consumes this stream for drivetrain
  monitoring, ECAM, and recovery data.
- `/drivetrain/telemetry/gui` at up to 10 Hz while high-rate telemetry is
  enabled. The GUI consumes this stream for the DRIVE page.

While the DRIVE page is open, each GUI instance publishes a
`shared_telemetry_interfaces/msg/TelemetryDemand` lease on
`/drivetrain/telemetry/high_rate_request`, with a unique `client_id` and
`active=true`, refreshing it every second. When the page closes, it publishes
`active=false`. Rover combines leases and expires a client after three seconds
without a refresh. Rover publishes `std_msgs/msg/Bool` on
`/drivetrain/driver/high_rate_enabled`; the driver uses it to enable or stop
high-rate telemetry.

The `DrivetrainTelemetry` message carries field validity and sample ages. The
GUI must render fields as unavailable or unknown when their validity is false
or their sample is stale. Fields the selected driver cannot provide remain
invalid; the driver must not substitute zero values for missing measurements.

### Arm telemetry topics

The selected arm driver publishes `/arm/telemetry/joint_states` continuously
at 10 Hz as `sensor_msgs/msg/JointState`. It is the sole joint position and
velocity feed for Rover, the GUI arm model, and MoveIt.

The driver publishes the same `rover_arm_interfaces/msg/ArmTelemetry` aggregate
on two topics. The aggregate contains control status, joint commands, motor
telemetry, and direct commands; joint states are only on the dedicated topic.

- `/arm/telemetry/rover` at 1 Hz, with immediate fault and safety updates for
  Rover monitoring and recovery.
- `/arm/telemetry/gui` at up to 10 Hz while the ARM detail page is open.

Each GUI ARM detail page renews a
`shared_telemetry_interfaces/msg/TelemetryDemand` lease on
`/arm/telemetry/high_rate_request` every second and releases it when closed.
Rover expires a client after three seconds without renewal and publishes
`std_msgs/msg/Bool` on `/arm/driver/high_rate_enabled`. Aggregate fields carry
validity and sample ages; unavailable values remain invalid.

### Immediate state-change updates

The authoritative subsystem or Rover source must publish the following
immediately whenever they change:

- E-stop and watchdog state.
- DRIVE, ARM, LAW, and SYSTEM FMA state; Gimbal owner/priority and LINK state.
- Pending, confirmed, and rejected DRIVE/ARM mode request state.
- Pending and confirmed LAW override state.
- Motor, drivetrain, and arm fault state.
- Safety-inhibit, arm-protection, and joint-limit state.
- Controller connection state.
- ROS/network connection, degradation, and loss state.
- T/O CONFIG result and individual failed or unknown conditions.
- Gimbal owner/priority state, including confirmed owner, pending takeover,
  unknown, or stale state.
- Camera availability changes.
- ECAM active alert state.

For subsystem faults and safety state, the selected driver immediately
publishes its updated Rover aggregate. Arm drivers report ECAM codes through
the existing ECAM reporter singleton; Rover uses subsystem aggregates for
monitoring and recovery.

### 10 Hz dynamic telemetry

The following dynamic telemetry has a 10 Hz target where available. DRIVE and
ARM detail pages receive their aggregate live streams only while displayed,
capped at 10 Hz and subject to bus capacity:

- Commanded and actual wheel velocity.
- Wheel position and odometry.
- Arm joint position and velocity.
- Arm motor current.
- Gimbal position and movement/control state.
- Network latency and link-quality measurements where available.

### 1 Hz operational and diagnostic telemetry

The rover must publish the following at 1 Hz:

- Battery voltage, current, and total power.
- Power-rail or subsystem health where available.
- Motor and arm temperature.
- Motor-driver state.
- CAN and RS485 communication health.
- Camera and stream health.
- ROS node and service health.
- CPU, memory, storage, and system temperature where available.
- LED state.

### Complete 1 Hz recovery snapshot

Rover must also publish `/telemetry/recovery_snapshot` at least once per second.
It includes the latest values from every telemetry category, active
faults and alerts, FMA states, safety states, link state, T/O CONFIG status,
and Gimbal ownership. This allows a GUI instance to recover after reconnecting
or missing an update. The snapshot includes both confirmed FMA values and any
pending DRIVE, ARM, LAW, or Gimbal priority request state.

## FMA and ECAM requirements

The FMA requires confirmed DRIVE, ARM, LAW, GIMBAL owner/priority, and SYSTEM
state. Link health remains available as general telemetry and for the System
Display. For DRIVE and ARM mode changes, the rover must also publish the
current pending request or rejection result. LAW reports only its authoritative
`NORMAL`, `ALTERNATE`, or `DIRECT` state. Arm Override is reported
independently in the same `/fma/state` bundle with its confirmed state and any
pending `ENABLE` or `DISABLE` command.

A pending Override enable is displayed in blue by every GUI instance; it is not
displayed as active until the rover reports `arm_override.state = ACTIVE`. A
pending disable leaves the confirmed red `OVERRIDE` visible until the rover
reports `INACTIVE`. `DIRECT` with an inactive Override is valid when both
protection layers are unavailable for another reason. The GUI sends `ENABLE` or
`DISABLE` on `/arm/override/request`; LAW does not interpret those commands.

ECAM uses complete active alert-code snapshots. The rover sends the full current
set of stable active ECAM codes immediately whenever that set changes and in the
1 Hz recovery snapshot. A code absent from a newer complete snapshot is cleared
by the GUI. The GUI message catalogue maps each code to its text, severity,
source, and optional procedure.

See the [ECAM Code Dictionary](ecam-code-dictionary.md) for the available code
identifiers, meanings, severities, and display text.

If ECAM alert telemetry is stale or unavailable, the GUI must show that alert
state is unavailable rather than assuming that all alerts are cleared.

## T/O CONFIG contract

`T/O CONFIG` is an operator-requested check. The GUI sends the request first;
the rover then evaluates the current configuration and returns the authoritative
result.

The rover response contains:

```text
result: NORMAL | FAILED | UNKNOWN
ecam_codes: [ ... ]
```

The `result` is the overall result of the check. The `ecam_codes` array contains
the stable ECAM codes for the individual failed conditions that the rover found.
The GUI resolves those codes through its message catalogue and displays their
text, severity, and any associated procedure.

`NORMAL` means that the rover confirmed all applicable checks at the time of the
request. `FAILED` means that one or more checks failed and the returned codes
identify the causes. `UNKNOWN` means that the rover could not determine a valid
result; the GUI must not present this as normal.

The rover publishes the response immediately and includes the latest result and
code array in the complete 1 Hz recovery snapshot. A code absent from a newer
complete array is cleared from the GUI's active T/O CONFIG conditions.

The GUI owns request timeout handling. If no response arrives within the GUI's
request window, the GUI marks the result as unavailable or timed out locally and
shows an amber T/O CONFIG state with an appropriate local ECAM message. This is
not a rover result and is not included in the rover's `result` enumeration.

## System Display requirements

The current arm and drivetrain implementations provide a subset of the requirements
below. See `rover/rover_core/src/telemetry/README.md` for the connected topics. A
1 Hz recovery snapshot reports the available values and identifies categories
that do not yet have telemetry sources.

| SD page | Required telemetry |
|---|---|
| `DRIVE` | Commanded/actual wheel velocity, planar odometry (position, heading and speed), and raw motor current/temperature from `/drivetrain/telemetry/gui`; use `/telemetry/recovery_snapshot` after reconnect. |
| `ARM` | Continuous mission-control joint position/velocity; detail-page joint commands and per-motor angle, speed, current, temperature, bus voltage/current and motor mode; planner state. Control mode, joint limits, and LAW/protection annunciation remain in the FMA. |
| `POWER` | Battery voltage/current, total power, and power-rail/subsystem health where available. |
| `LINK` | Network latency, packet loss/link quality where available, ROS node/service health, controller connection, and watchdog state. |
| `CAMERA` | Front, Arm, and Gimbal camera availability; stream health; reconnect state; latency where available; and Gimbal position/control state. Authoritative Gimbal ownership remains in the FMA. |
| `SYSTEM` | ROS node/service health, CPU/memory/storage/system temperature where available, LED state, and overall diagnostics. E-stop state remains in FMA/ECAM. |

Arm and drivetrain faults and communication failures are presented through ECAM;
the System Display presents telemetry rather than fault annunciations.

## Gimbal telemetry

Both Driver and Arm Operator stations can view and request control of the shared
Gimbal camera. The rover owns the authoritative owner state and validates
station-identified movement commands.

Gimbal priority must publish immediately when a request becomes pending, when
the confirmed owner changes, and in the 1 Hz recovery snapshot. The telemetry
must include both `confirmed` and `pending` owner values. If ROS is connected
but owner telemetry is null, explicitly unknown, or stale, the FMA must display
`PRIORITY UNK` rather than the last known owner. If ROS is
disconnected entirely, the FMA hides the priority value and shows its overall
unavailable indicator instead.

## Interface ownership

Control and GUI jointly define the semantic GUI-to-ROS contract, including the
telemetry models, units, validity/staleness rules, and update behaviour. The
selected arm and drivetrain drivers own subsystem telemetry assembly and
publication. Rover owns lease aggregation, FMA monitoring, and the recovery snapshot.
Control owns hardware-specific CAN, RS485, camera-server, and safety
implementation.
