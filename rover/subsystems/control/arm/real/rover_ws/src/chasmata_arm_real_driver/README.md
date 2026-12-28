# chasmata_arm_real_driver

ROS 2 Jazzy arm hardware plugin for six joints via `/socketcan_bridge/tx` and `/socketcan_bridge/rx`. The SocketCAN transport is the upstream `nobleo_socketcan_bridge` package; it has not been modified. The USB mock bridge is a separate simulator transport.

**Start with [hardware commissioning](../../../../docs/hardware-commissioning.md).** The default URDF disables motion. Motor/controller firmware, CAN units, folded references, physical support/brakes and motor-side loss-of-communication behavior must be verified before enabling a bench profile. A software stop cannot prevent collapse after loss of torque or CAN communication.

## Hardware reference and items on hold

The legacy rover controller addresses joints in this order, which matches the current URDF: base `0x01`, shoulder `0x02`, elbow `0x03`, yaw `0x04`, pitch `0x05`, roll `0x06`. Its end-effector commands use `0x07`. These are historical software assignments, not a measurement of the devices currently connected. The legacy launch selected `can1`, and its startup script set that interface to 1 Mbit/s. The current URDF names `can0`; verify the actual adapter name and bitrate before connecting to the physical bus. The arm plugin's `can_interface` parameter does not configure the SocketCAN bridge.

The shipped URDF uses the historical 1:1 conversion. To discover addresses, review gear ratios, and map the assembled folded arm into ROS coordinates, run `ros2 run chasmata_arm_real_driver configure_arm_motors ~/arm-setup --interface can0` after building and sourcing the package. [Motor setup and folded calibration](../../../../docs/hardware-commissioning.md#configure-the-six-arm-motors)

The identified motor/driver combinations are GIM8108-48 + GDZ468, GIM4310-36 + GDZ34, and GIM4305-10 + GDZ34. **Physical motion testing remains on hold** until the per-joint model and CAN ID assignment, firmware and command units, encoder direction and folded readings, motor-side communication watchdog, brake or mechanical support, current limits, and independent stop are confirmed. The legacy code does not establish those facts. Record the measurements in a reviewed bench profile and follow the [commissioning procedure](../../../../docs/hardware-commissioning.md) before enabling motion.

## Operating contract

- Startup uses measured joint positions. It never commands an assumed zero or automatically homes the folded arm.
- `/estop` must be continuously published by the safety authority, including `false` when clear. A clear state expires after 500 ms.
- Initial startup requires 500 ms of healthy encoder and motor feedback, a live clear E-stop and stationary joints. A stop asserted before the first clear heartbeat blocks startup without requiring rearm.
- `/arm/rearm` requires an enabled commissioning profile, a clear live E-stop, 500 ms of healthy feedback, stationary joints and no active trajectory.
- Stream direct commands at least 10 Hz. Speed expires after 250 ms and position after 500 ms; expiry clears the direct commands and stops motion. Rover Control also refreshes a tokened ownership lease. Losing it for 500 ms latches an inhibit unless commands were already cleared by a recoverable stop, in which case ownership is revoked without a latch.
- Rover Control requests a measured-position ownership handoff for normal mode changes. In unlocked Position, direct wrist commands may run alongside proximal trajectories; locked Position reserves all joints for trajectories.
- Missing feedback, reported motor faults, CAN errors and overspeed stop commands. Fresh healthy feedback permits a new command. Wrapped-encoder turn tracking retains the previous reference and assumes the closest equivalent turn after a gap; physically verify it because the arm may have moved during that gap.
- With a generated setup profile, `/arm/confirm_folded_pose` captures measured multi-turn counts for all joints at the supported folded pose with E-stop asserted. With a legacy profile it resolves ambiguous wrapped encoder turns.
- `/arm/set_home` is removed. It previously reset local state without verifying a motor acknowledgement. Folded confirmation does not redefine the encoder origin.
- Position setpoints are slew-limited by the URDF velocity. This is not a replacement for hardware speed/current limits or collision avoidance.

## Interfaces

| Interface | Type | Purpose |
| --- | --- | --- |
| `/arm/direct_drive` | `chasmata_arm_real_driver/msg/DirectDrive` | Refreshed per-joint position in degrees or speed in RPM |
| `/estop` | `std_msgs/msg/Bool` | Live stop-state heartbeat |
| `/arm/rearm` | `std_srvs/srv/Trigger` | Deliberate recovery acknowledgement |
| `/arm/confirm_folded_pose` | `std_srvs/srv/Trigger` | Confirm calibrated turn reference without motion |
| `/arm_real_controller/follow_joint_trajectory` | `control_msgs/action/FollowJointTrajectory` | Internal trajectory controller; Rover Control gates the public `/arm_controller/follow_joint_trajectory` action |
| `/arm/control/handoff` | `chasmata_arm_real_driver/srv/ArmHandoff` | Verified, tokened joint ownership handoff |
| `/arm/control/trajectory_gate` | `chasmata_arm_real_driver/srv/ArmTrajectoryGate` | Enable a newly accepted trajectory by goal UUID or inhibit it |
| `/arm/control/lease` | `std_msgs/msg/UInt64` | Refresh the current ownership token |
| `/arm/telemetry/joint_states` | `sensor_msgs/msg/JointState` | Continuous 10 Hz joint position and velocity feedback for Rover, GUI, and MoveIt |
| `/arm/telemetry/rover` | `rover_arm_interfaces/msg/ArmTelemetry` | Driver aggregate at 1 Hz and immediate fault/safety changes |
| `/arm/telemetry/gui` | `rover_arm_interfaces/msg/ArmTelemetry` | Detailed driver aggregate up to 10 Hz while the arm detail page is open |
| `/arm/driver/high_rate_enabled` | `std_msgs/msg/Bool` | Rover demand state for the detailed GUI aggregate |
| `/arm/control/status` | `shared_telemetry_interfaces/msg/ArmControlStatus` | Readiness, configured joint IDs and speed limits, and accepted direct-command request IDs |
| `/motor_stat_1`, `/motor_stat_2` | `rover_arm_interfaces` telemetry | Per-motor encoder and controller status |

`direct_ready` reports readiness for direct control separately from the trajectory-related `motion_inhibited` flag. The status arrays share joint order; direct request IDs are nonzero only while the corresponding accepted speed command is fresh.

Direct modes: `CONTROLLER=0` releases direct control; `POSITION=1` commands the nearest equivalent angle in degrees modulo 360; `SPEED=2` commands speed in RPM. All configured joints must be healthy; a secured single-motor test requires a matching one-joint URDF and controller profile, rather than synthetic feedback for disconnected joints.

## Container and build

On the Linux host, open this repository in VS Code and select **Dev Containers: Rebuild and Reopen in Container**. The container uses ROS 2 Jazzy, host networking and privileged device access. It includes CAN tools, serial support and the arm build dependencies. Connect the CAN adapter or Arduino before starting the container. If a serial port is inaccessible, check its host ownership/group and container access; the container user belongs to `dialout`.

Alternatively, from the repository root on the host:

```bash
docker build -t chasmata-arm-test .devcontainer
docker run --rm -it --privileged --network host \
  --mount type=bind,source="$PWD",target=/source \
  --workdir /source chasmata-arm-test bash
```

Run these commands **inside the container, from the repository root**. Use the explicit source paths to avoid discovering duplicate packages in `old_code`:

```bash
source /opt/ros/jazzy/setup.bash
colcon build --base-paths \
  interfaces/shared_telemetry_interfaces \
  rover/subsystems/control/arm/rover_ws/src/rover_arm_interfaces \
  rover/subsystems/control/arm/rover_ws/src/chasmata_arm_real_driver \
  rover/subsystems/control/arm/rover_ws/src/nobleo_socketcan_bridge \
  --packages-up-to chasmata_arm_real_driver nobleo_socketcan_bridge \
  --symlink-install
source install/setup.bash
```

In every additional container terminal, return to the repository root and source both `/opt/ros/jazzy/setup.bash` and `install/setup.bash`. All participating processes need the same `ROS_DOMAIN_ID`; use a dedicated domain for bench tests to avoid unrelated publishers. Verify it is unused before choosing a value.

## Direct single-motor bench (host interlocks bypassed)

For the standalone motor at **CAN address `0x05`**, use this launch instead of
`arm_control.launch.py`. It starts a dedicated bridge on `can0` and accepts
motor angle goals in **degrees**, with no URDF or controller manager needed.
Build and source the workspace as above, then run:

```bash
ros2 launch chasmata_arm_real_driver single_motor_bench.launch.py interface:=can0 motor_id:=5
```

From another sourced terminal in the same ROS domain, send an angle:

```bash
ros2 topic pub --once /arm/bench/angle_deg std_msgs/msg/Float64 '{data: 90.0}'
```

By default, each goal reads the motor's multi-turn position (`0xA3`) and sends
one `0xC2` target at the nearest equivalent angle. For example, a motor at 1170°
(three turns plus 90°) commanded to 60° moves back 30° to 1140°, rather than
unwinding three turns. Goals are orientations modulo 360°, not relative moves.
An unanswered position request expires after one second; resend the goal after
restoring communication. The stop service also cancels any pending goal.

For explicit multi-turn absolute targets, launch with `shortest_path:=false`.
That mode sends the raw target without waiting for feedback. Both modes reject
nonfinite or unrepresentable values. No angle is sent at startup.

Position is polled at 5 Hz and published as multi-turn degrees:

```bash
ros2 topic echo /arm/bench/position_deg
```

Units follow the manufacturer's CAN protocol: 16,384 counts per motor revolution.
No gearbox conversion is applied. Confirm encoder placement and output-shaft
scaling before interpreting these as joint degrees. The connected device at
`0x05` reported a ratio of 36 via `0xB0`, while the operator identified a
GIM4305-10-D; that hardware-configuration discrepancy has not been resolved.

**This mode ignores `/estop` and bypasses host motion-enable, rearm, feedback/fault
checks, joint limits, rate limits and motion-command expiry.** Nearest-angle
selection requires a position reply to calculate its target, not a safety rearm.
The motor's own firmware
protections still apply. Use only a standalone secured motor and stop other
controllers/bridges using the same physical bus. Bench traffic uses
`/arm/bench/tx` and `/arm/bench/rx`. The normal arm driver retains its interlocks.
The older single-joint URDF procedure below remains available for testing those
interlocks.

To send a zero-speed request:

```bash
ros2 service call /arm/bench/stop std_srvs/srv/Trigger '{}'
```

This is a CAN request, not a verified physical stop or torque disable. Exiting
the bench node does not cancel a motor goal; use the stop service before exit.

## Prepare the single-joint bench

The supplied [bench URDF](urdf/single_joint_bench.urdf) and [bench controller configuration](config/single_joint_bench_controllers.yaml) configure only `base_joint`, CAN ID `0x01`. They install with the package. Motion defaults to disabled. The example position window is ±0.10 rad (±5.73 degrees) and velocity limit is 0.05 rad/s (0.477 RPM). These are provisional bench settings, not measured mechanical limits. The URDF effort value does not program the motor's current limit.

Copy the profile to a local commissioning directory:

```bash
mkdir -p /tmp/arm-bench
cp "$(ros2 pkg prefix --share chasmata_arm_real_driver)/urdf/single_joint_bench.urdf" /tmp/arm-bench/bench.urdf
cp "$(ros2 pkg prefix --share chasmata_arm_real_driver)/config/single_joint_bench_controllers.yaml" /tmp/arm-bench/controllers.yaml
```

Secure the motor/mechanism and provide an independent stop. Confirm its firmware, current limit and loss-of-CAN response. Inspect the measured encoder position before choosing a small permitted movement window around that position. Update **both** the joint `<limit lower/upper>` and command-interface `min/max` in the URDF. Do not home the motor to force it into the example window. Keep the test window narrower than one revolution to avoid an ambiguous turn reference.

The driver launch now starts `arm_real_controller`; update both the controller-manager
entry and the controller parameter section in any existing copied commissioning
YAML that still uses `arm_controller`.

For another joint, change its CAN ID. If renaming the joint, change every occurrence in both files, including the `<joint_name>_can_id` hardware parameter and the YAML constraint key. Configure exactly the connected joint; the driver requires fresh feedback from every configured joint. No disconnected joints need synthetic feedback.

Keep `motion_enabled` false during initial inspection. It suppresses movement commands but still sends zero-speed requests; it is not electrical isolation. After calibration and stop checks, change it to `true` **only in the local bench copy** and restart the arm launch. Preserve the calibrated profile and motor settings with the test record; `/tmp` is temporary.

### Full six-joint configuration

After motor identification, launch with the generated profile and the shipped six-joint controller configuration:

```bash
ros2 launch chasmata_arm_real_driver arm_control.launch.py urdf:="$HOME/arm-setup/arm.urdf"
```

Physically fold and support the arm, assert E-stop, then call `/arm/confirm_folded_pose`. All six joints must provide healthy feedback. The profile starts with motion disabled. For later motion tests, review the physical path and supply bounded trajectories from the measured pose. [Commissioning procedure](../../../../docs/hardware-commissioning.md#configure-the-six-arm-motors)

## Start one transport

### Physical CAN motor

Identify the adapter on the Linux host:

```bash
ip -details link show type can
```

The following uses the historical `can1`/1 Mbit/s settings. Substitute the verified interface and bitrate. Bringing an interface down interrupts all devices using it, so use a dedicated bench bus:

```bash
sudo ip link set can1 down
sudo ip link set can1 type can bitrate 1000000
sudo ip link set can1 up
ip -details -statistics link show can1
```

In a sourced container terminal start the unchanged upstream bridge:

```bash
ros2 run nobleo_socketcan_bridge socketcan_bridge --ros-args -p interface:=can1
```

The plugin's `can_interface` parameter is descriptive; the bridge command selects the real interface. Start only one bridge publishing on `/socketcan_bridge/rx`. To inspect raw traffic on the host or privileged container, use `candump can1`. Confirm the expected joint responds before enabling motion.

### Arduino mock hardware

With the mock sketch already flashed and the Arduino on `/dev/ttyUSB0`, run from the repository root inside the container:

```bash
python3 microcontroller/mock_hardware/usb_mock_bridge.py --ros-args \
  -p port:=/dev/ttyUSB0 -p baud:=500000
```

Close Arduino Serial Monitor first. Run this simulator transport on its own, with the physical SocketCAN bridge stopped. The bench profile can exercise one simulated joint. For the six-joint mock use a temporary copy of `robot_arm.urdf` and the normal controller YAML. Enable motion only in that simulator copy. Mock watchdog and stop behavior do not establish the real motor's behavior.

## Launch and inspect

In another sourced terminal:

```bash
ros2 launch chasmata_arm_real_driver arm_control.launch.py \
  urdf:=/tmp/arm-bench/bench.urdf \
  controllers:=/tmp/arm-bench/controllers.yaml
```

This starts the robot-state publisher, controller manager, joint-state broadcaster and trajectory controller. Transport and the E-stop authority run separately. Inspect:

```bash
ros2 control list_controllers
ros2 topic echo /arm/control/status
# Use separate terminals for continuous telemetry:
ros2 topic echo /arm/telemetry/joint_states
ros2 topic echo /arm/telemetry/rover
ros2 topic echo /motor_stat_1
ros2 topic echo /motor_stat_2
```

Confirm the CAN ID, measured position, stationary velocity and absence of motor faults. A position outside the controller window blocks trajectories; direct control can move beyond the window, so verify the physical path and calibration. Status explains why motion is inhibited.

## E-stop authority and rearm

For physical testing, connect a live authority that publishes the **actual** stop state continuously on `/estop`, at least 10 Hz. Use exactly one publisher. A command-line publisher of `false` cannot sense an external stop button and must not substitute for that authority.

For an isolated mock test only, the arm launch accepts `bench_test:=true` to publish a simulated clear E-stop and basestation heartbeat. Alternatively simulate the E-stop authority in its own terminal:

```bash
ros2 topic pub --rate 10 /estop std_msgs/msg/Bool '{data: false}'
```

After a latched E-stop, ownership lease loss, or lifecycle shutdown, restore the clear heartbeat and healthy feedback for at least 500 ms, make the joints stationary and cancel any trajectory, then call:

```bash
ros2 service call /arm/rearm std_srvs/srv/Trigger '{}'
```

Require `success: true`. Rearm captures the measured pose and waits for a new command; it does not move the joint by itself. Successful rearm revokes previous ownership and its token; select a mode again before motion. On an initial healthy startup, rearm is not required.

## Command motion

Choose either trajectories or direct control. The examples below are for the single-joint profile and require a calibrated, unobstructed movement path. Absolute targets are in the encoder's established coordinate frame, not relative offsets.

### Small trajectory

Start Rover Control with the real arm backend and a compatible Manual speed configuration. Once startup checks pass and any latched fault is rearmed, request Position and wait for confirmed Position. For the default example window, **only if the measured start is near 0 rad and the path to 0.02 rad is clear**, this requests a 0.02 rad target over two seconds:

```bash
ros2 action send_goal /arm_controller/follow_joint_trajectory \
  control_msgs/action/FollowJointTrajectory \
  '{trajectory: {joint_names: [base_joint], points: [{positions: [0.02], time_from_start: {sec: 2, nanosec: 0}}]}}' \
  --feedback
```

Replace the target with a reviewed value near the measured position when using a different window. Trajectory positions use radians. For the full arm, supply all configured joint names and corresponding positions. Observe both the action result and `/arm/control/status`; successful submission alone does not prove physical completion.

### Streamed direct control

Direct control bypasses the trajectory action and selects a motor by CAN ID. Use it for a secured, closely observed bench check. Confirm motion is enabled in the matching profile, feedback and the live clear E-stop are healthy, and any latched fault has been rearmed. Stream commands at least 10 Hz. Rover can use direct wrist control during an unlocked trajectory.

For a standalone secured driver test without Rover Control, start a lease publisher
with a fresh nonzero token in a separate terminal, then acquire Manual ownership.
Do not run a competing Rover Control publisher:

```bash
ros2 topic pub --rate 10 /arm/control/lease std_msgs/msg/UInt64 '{data: 42}'
# In another terminal:
ros2 service call /arm/control/handoff chasmata_arm_real_driver/srv/ArmHandoff '{mode: 1, request_id: 42}'
```

Keep the lease publisher running throughout the test. If it expires after a
recoverable stop, ownership is revoked and must be acquired again. Otherwise
lease expiry latches the arm unless accepted direct commands refresh it.

`mode: 2` commands speed in RPM. This example streams `0.1 RPM` to CAN ID `1` (`base_joint` in the supplied bench profile):

```bash
ros2 topic pub --rate 10 /arm/direct_drive chasmata_arm_real_driver/msg/DirectDrive \
  '{id: 1, mode: 2, value: 0.1, request_id: 42}'
```

Here `0.1 RPM` is approximately `0.01047 rad/s`. A speed command continues moving until stopped, timed out or limited by the configured joint velocity. Monitor the bench window and stop promptly.

`mode: 1` commands an **absolute position in degrees**. It does not mean “move this many degrees from the current position.” This streams a target of one degree for CAN ID 1:

```bash
ros2 topic pub --rate 10 /arm/direct_drive chasmata_arm_real_driver/msg/DirectDrive \
  '{id: 1, mode: 1, value: 1.0, request_id: 42}'
```

Direct position takes the shortest turn to the equivalent target and can move beyond the URDF position window. Direct speed can also cross that window. Trajectories remain restricted to their configured controller range. Direct position and speed need continued streaming; `mode: 0` clears direct control without latching a fault.

After a direct publisher stops, the driver clears direct commands after 250 ms for speed or 500 ms for position. A fresh command can resume direct control while ownership remains valid. After a recoverable stop, an expired ownership lease revokes the token; acquire ownership again before sending a fresh command. For an operator stop use the live E-stop authority and independent stop as appropriate.

### Inspect raw CAN traffic

On the host or in the privileged testing container, monitor the verified CAN interface with `candump`. The historical setup used `can1` at 1 Mbit/s; replace `can1` below if the active adapter has another name:

```bash
candump -tz can1
```

Arm requests use each motor's CAN ID (`0x01`–`0x06`) and status request bytes `A4` and `AE`. Replies should arrive from the corresponding motor IDs. Inspect raw traffic while observing `/arm/control/status` and `/motor_stat_1`, `/motor_stat_2`; use decoded driver telemetry to interpret values. Raw traffic inspection is read-only. Do not inject CAN frames with `cansend` while the driver or another controller is active, since that bypasses its limits, command lease and fault handling.

### Encoder startup ambiguity

Generated profiles use `A3` multi-turn counts for joint position and `A4` for speed. The following wrapped-angle procedure applies to legacy profiles. Their `A4` feedback reports a wrapped encoder angle. If more than one revolution value fits the limits, a wrapped angle alone cannot identify the physical turn. The legacy driver path can establish an initial turn reference when the configured range and sample identify one unique position.

After feedback is lost for more than 250 ms, the driver stops commands. The legacy wrapped-encoder path retains its previous turn and chooses the nearest equivalent angle when feedback returns. Movement exceeding half a turn while disconnected can invalidate that estimate. Generated profiles retain their captured multi-turn origin and require fresh A3 and A4 feedback. Physically verify position before commanding motion. Use `/arm/confirm_folded_pose` with asserted E-stop and fresh stationary feedback when a turn reference needs physical confirmation.

### Fault and stop behavior

A stop asserted after the first clear E-stop heartbeat, an expired clear heartbeat, an ordinary ownership lease expiry, and lifecycle deactivation or error latch an inhibit. Lease expiry after a recoverable stop revokes ownership without latching. An E-stop already asserted before the first clear heartbeat blocks startup. Rearm is required after a latched fault.

Feedback or motor-status loss, a reported motor fault, a CAN error, and overspeed clear motion commands without latching. Fresh healthy feedback permits a new command. Invalid encoder frames are discarded; feedback then times out if valid frames do not return. Invalid trajectory targets hold the last valid position until the goal ends. Faults and status are reported through `/arm/control/status`, ECAM and driver telemetry. Brief transient ECAM alerts remain visible briefly after recovery so the reporter can publish them. A stop request cannot reach a motor over a failed CAN link or guarantee support after power loss; provide independent support and stopping arrangements.

## Stop, faults and recovery

Assert the stop through the single authority. For the mock CLI example, terminate its `false` publisher before starting an asserted heartbeat:

```bash
ros2 topic pub --rate 10 /estop std_msgs/msg/Bool '{data: true}'
```

Never leave competing clear/asserted publishers running. After the first clear heartbeat, missing authority for 500 ms latches inhibition. A host stop request cannot cross a disconnected CAN bus or maintain torque through power loss; support a gravity-loaded mechanism throughout commissioning.

On a fault, stop command publishers, cancel outstanding trajectories through their action client, support the mechanism and inspect the reported reason. Fix the actual fault and verify position against a physical reference. Restore fresh feedback and the actual clear heartbeat, wait for a stationary joint and healthy dwell, then rearm if the fault is latched and issue a new command. Reconnection never resumes old motion. Motor fault clearing must follow the verified controller procedure; the driver does not clear faults automatically.

After feedback loss the driver retains turn references; physically check the actual turn before relying on it. For an ambiguous folded pose, configure measured `<joint_name>_folded_reference_rad` values as described in the commissioning guide. With the arm physically confirmed at that supported pose, E-stop asserted, fresh stationary feedback and no active trajectory:

```bash
ros2 service call /arm/confirm_folded_pose std_srvs/srv/Trigger '{}'
```

This only resolves the encoder turn; it does not home, enable or move the motor. The narrow single-joint bench window ordinarily gives a unique reference without this service. For shutdown, assert stop, verify physical stability, stop the arm launch, then stop the bridge and isolate motor power according to the bench procedure.

## Verification and troubleshooting

Run regression checks in the sourced container after building:

```bash
colcon test --base-paths rover/subsystems/control/arm/rover_ws/src/chasmata_arm_real_driver \
  --packages-select chasmata_arm_real_driver
colcon test-result --verbose
(cd microcontroller/mock_hardware && python3 -m unittest test_usb_mock_bridge -v)
```

| Symptom | Check |
| --- | --- |
| Duplicate package names during build | Use the explicit `--base-paths` above; avoid scanning `old_code`. |
| No feedback | Adapter name, bitrate, termination, CAN ID, bridge process/topics and serial-port ownership. |
| Rearm says motion disabled | Enable only the commissioned local URDF copy and restart the launch using that path. |
| Rearm needs healthy feedback/E-stop | All configured joints must respond; confirm a single live authority and no motor faults. |
| Position ambiguous/out of limits | Measured encoder coordinate, configured limits and physical turn reference; do not redefine zero automatically. |
| Direct command ignored | Check ID, mode, units, ownership token, fresh feedback and any latched fault. |
| Motion stops after 250 or 500 ms | Stream direct speed or position commands, respectively, at 10 Hz or faster. |
| Interface errors/bus-off | Inspect `ip -details -statistics link show`; repair the bus, verify position and send a fresh command; rearm if a fault is latched. |

For the first physical test, record the software commit, calibrated profile, motor/driver model and firmware, CAN ID, raw feedback, commanded/observed displacement, and actual stop behavior. Start with a secured single motor before progressing to a supported arm. Mock regression success does not close physical acceptance items.

See the [requirements matrix](../../../../docs/ARM_RTM.md), [original mock verification](../../../../docs/mock-hardware-verification-handover.md), and [hardware commissioning procedure](../../../../docs/hardware-commissioning.md) for evidence and remaining physical acceptance tests. The end effector has its own driver and is outside this plugin's fault handling.
