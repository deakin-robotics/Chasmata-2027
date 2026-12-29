# Arm fault handling and hardware commissioning

## Readiness boundary

The driver now defaults to **motion disabled**. This is a software preparation for supported bench tests, not certification that the arm is safe to operate. A gravity-loaded arm can fall if a motor loses power, CAN, torque or its controller. A host-side zero-speed request cannot cross a broken CAN link and is not a verified brake or torque-disable command. Support the arm mechanically and verify motor-side watchdog/brake behavior before enabling motion. Do not intentionally disconnect an unsupported loaded arm.

The shipped URDF uses the historical 1:1 mapping. Each commissioned joint has its own CAN address, signed motor-to-joint scale and folded angle. Verify the encoder convention, physical limits, braking behavior and current limits on the installed hardware.

## Configure the six arm motors

1. Build and source `chasmata_arm_real_driver` on Linux. Bring up the SocketCAN adapter at the verified motor bitrate. Stop the arm driver, bench controller and other senders on this bus. Connect only the motor named at each prompt. Two devices sharing one address can appear as a single responder.

   ```bash
   ros2 run chasmata_arm_real_driver configure_arm_motors ~/arm-setup --interface can0
   ```

2. Review the responding CAN ID, reported gearbox ratio, pole pairs, torque constant, version codes, encoder counts, speed, currents, voltage, temperature, operating mode and fault byte. The tool reads GDZ commands B0, A0, A3, A4 and AE. Identify the physical joint from its installation or label. Enter the verified number of **CAN motor revolutions per positive joint revolution**, including the sign. For example, enter `-36` if positive joint motion corresponds to 36 negative CAN turns, or `1` for positive joint-side feedback. Verify whether the controller already accounts for the gearbox. Enter the joint's angle **in radians** at the folded fixture or measured pose. The tool checks that angle against the model limits. Physical folded angles must be supplied for this arm. [SteadyWin GDZ driver documents](https://steadywin-motor.com/products/document-download)

3. Type `yes` to save each reviewed joint. The setup directory holds one JSON record per confirmed joint. Rerun the same command to resume an interrupted session. To redo an assignment, move that joint's record aside before resuming. A complete set produces `arm.urdf` with motion disabled. To revise an existing profile, move the generated URDF aside as well.

4. Connect all six assigned motors. Mechanically support the arm and place it in the measured folded pose. Run the bridge and arm stack in separate sourced terminals, using your actual interface and the generated file.

   ```bash
   ros2 run nobleo_socketcan_bridge socketcan_bridge --ros-args -p interface:=can0
   ```

   ```bash
   ros2 launch chasmata_arm_real_driver arm_control.launch.py urdf:="$HOME/arm-setup/arm.urdf"
   ```

5. With E-stop actively asserted and trajectories canceled, confirm the physical pose and check the returned `success` field. Read the joint names and positions together to verify all six folded angles.

   ```bash
   ros2 service call /arm/confirm_folded_pose std_srvs/srv/Trigger '{}'
   ros2 topic echo /arm/telemetry/joint_states --once
   ```

   Capture requires fresh multi-turn position, stationary speed (within 0.05 joint rad/s), and fault-free status for every joint. It assigns each current motor count to its configured folded angle in one operation. Motor firmware settings stay intact and motion stays inhibited. The driver uses the same signed conversion for joint feedback, position targets and speed commands. Joint angles, travel limits and velocity limits remain in joint coordinates.

The joint assignments and folded angles persist in the profile. The captured multi-turn origins last for the current activation because a motor can lose its turn count on restart. Repeat the physical fold and confirmation after activation. After feedback loss, physically verify the retained reference before relying on it. Until confirmation succeeds, treat joint state positions as uncalibrated. Check the `feedback_fresh` field on `/arm/control/status` after capture. Follow the separate rearm procedure below if a fault is latched.

## New operating contract

| Condition | Driver response | Recovery |
| --- | --- | --- |
| Initial startup | Zero-speed requests until the startup checks pass and a fresh command arrives | At least 500 ms of healthy feedback, a live clear E-stop heartbeat and stationary joints |
| Missing encoder or motor status for 250 ms | Stop commands and retain encoder turn references | Wait for fresh feedback, then send a new command |
| Nonzero motor fault byte | Stop commands while the motor reports a fault | Wait for fresh, healthy motor status, then send a new command |
| CAN error frame | Stop commands and discard cached feedback | Wait for fresh encoder and healthy motor status, then send a new command |
| Invalid 14-bit encoder payload | Discard the frame | Stop commands if valid feedback times out |
| Unresolved encoder position | Stop current commands when a position becomes invalid | Direct speed remains available with fresh feedback. Position control requires a resolved angle |
| Measured speed > 1.5 × URDF velocity + 0.1 rad/s | Stop commands | Wait for fresh feedback showing all joints within their URDF velocity limits, then send a new command |
| Speed command points outward within the configured margin of a joint limit | Send zero speed for that joint when its position is resolved | Command motion away from the limit |
| E-stop asserted before the first clear heartbeat | Block motion | Clear via live authority and send a fresh command once the startup checks pass |
| E-stop asserted after the first clear heartbeat, or clear heartbeat expires after 500 ms | Latch inhibit | Clear via live authority, then explicit rearm |
| Direct position refresh exceeds 500 ms or speed refresh exceeds 250 ms | Clear direct commands and request zero speed | Start a fresh command stream |
| Nonfinite or out-of-limit position setpoint during enabled position control | Hold the last valid commanded position | End the active goal and send a replacement |
| Direct-control release | Clear direct commands and request zero speed | Submit a fresh direct command or trajectory |
| Lifecycle deactivation/error/shutdown | Stop requests and publish inactive readiness | Restore the driver and rearm if reactivating the same hardware interface |
| Host/process failure or complete CAN/power loss | Host cannot guarantee delivery or stopping | Independent motor watchdog, brakes/support and hardware stop required |

These categories are explicit coverage, not a claim to account for every possible physical fault. Unreported overtemperature/current/voltage faults, silent encoder zero resets, mechanical failures, joint collisions and multiple competing publishers cannot be fully detected from these two CAN status payloads. The URDF has no validated collision geometry. Software command limiting does not establish the motor's actual speed/current limits.

Set `speed_limit_margin_rad` in the real driver's `arm_driver.yaml`. It applies to every joint and defaults to `0.02` rad. The value must be finite and non-negative. Select and validate it during commissioning against the arm's speed, stopping behavior and physical limits. Pass a commissioned file to `arm_control.launch.py` with `driver_config:=/path/to/arm_driver.yaml`; restart the driver after changing it.

### Heartbeats and command authority

A single rover-side safety authority must publish `/estop` continuously, including its asserted state. Use at least 10 Hz; a last received `false` is valid for only 500 ms. This ROS topic is not a safety-rated emergency-stop circuit. Avoid multiple publishers; access control/source ownership is not implemented here.

DirectDrive position and speed commands must be streamed at least 10 Hz while held. The existing message has no source timestamp or sequence field: the lease measures receipt time. Loss detection cannot distinguish a delayed upstream command arriving as new; keep upstream queues bounded and implement a stamped authority contract before remote deployment.

Rover Core validates and executes trajectory actions, then streams joint setpoints to the selected driver. In unlocked Position, joystick input can control the wrist alongside a proximal trajectory; in locked Position, wrist joystick input is ignored and the trajectory controls all six joints. The driver independently validates each setpoint and retains hardware safety checks. The full-arm profile uses path tolerance 0.15 rad, goal tolerance 0.02 rad and goal-time tolerance 3 s. These are provisional commissioning values; validate them against the real mechanism. Clients can supply their own tolerances, so require approved action clients during testing.

### Folded startup with a legacy wrapped-encoder profile

Startup uses measured encoder positions, never a fictitious all-zero pose. Do not call a home command to make a folded arm read zero. The previous `/arm/set_home` service was removed because it reset state without a verified motor acknowledgement and could silently change the coordinate frame.

For a unique wrapped encoder position inside joint limits, the driver can establish its initial turn reference from feedback. For ranges wider than a revolution, a wrapped sample can be ambiguous. After communication loss the driver retains the prior reference and assumes the closest equivalent angle. Movement of more than half a turn during the gap can invalidate that estimate.

To resolve an ambiguous folded pose, supply **calibrated** values for every joint in the URDF hardware parameters:

```xml
<!-- Example key only: replace VALUE with a measured joint angle in radians. -->
<param name="base_joint_folded_reference_rad">VALUE</param>
```

Use equivalent keys for shoulder, elbow, yaw, pitch and roll. Values must be finite and inside the calibrated joint limits. With the arm physically supported in that folded configuration, E-stop actively asserted and no active trajectory, call:

```bash
ros2 service call /arm/confirm_folded_pose std_srvs/srv/Trigger '{}'
```

All encoder and fault-status feedback must be recent, each joint must be stationary within 0.05 rad/s, and its wrapped position must match the configured reference within 0.05 rad. Confirmation only resolves the encoder turn; it does not send a home opcode, move the arm, clear a motor fault, or enable motion. A single-turn encoder cannot independently prove which physical turn it occupies: this service requires a human physical check. Never confirm it remotely after an unobserved collapse.

## Preparing a bench profile

Copy the supplied URDF and controller YAML into a reviewed bench profile. The launch now accepts:

```bash
ros2 launch chasmata_arm_real_driver arm_control.launch.py \
  urdf:=/absolute/path/bench.urdf controllers:=/absolute/path/bench_controllers.yaml
```

For a secured single-motor test, configure only that joint in the URDF's `ros2_control` block and the controller YAML. Use the verified CAN ID, encoder range and conservative velocity. Do not spoof the other five joints or relax the all-configured-joints health checks.

After documenting physical support, independent stop, watchdog and motor-side limits, explicitly set `<param name="motion_enabled">true</param>` in that bench profile. The repository default remains false. Software still sends zero-speed requests when disabled; this setting is not electrical isolation or torque disable.

Bring up the real SocketCAN adapter separately at its verified bitrate. The hardware plugin uses `/socketcan_bridge/tx` and `/rx`; its `can_interface` parameter does not configure the bridge. Do not run the USB simulator bridge and physical SocketCAN bridge on the same topics.

## Startup and recovery procedure

1. Secure/support the arm; check adapter, bus termination, independent stop and motor configuration. Keep personnel outside the possible fall envelope.
2. Start bridge and arm stack. Inspect `/arm/telemetry/joint_states`, `/arm/telemetry/rover`, raw motor diagnostics and `/arm/control/status`. Confirm actual folded angles and signs before commanding motion.
3. Resolve an ambiguous folded turn only through the supported physical check above. Correct controller faults using the confirmed motor procedure.
4. Publish the current E-stop state from the live safety authority. To clear, maintain `false` continuously. Cancel active or canceling trajectory goals.
5. At startup or after a latched fault, wait for at least 500 ms of healthy feedback and a stationary arm. For a latched fault, call `/arm/rearm` (`std_srvs/srv/Trigger`) and require a successful response.
6. Issue a new small bounded trajectory or a continuously refreshed direct command. All position outputs are slew-limited against the last sent target using the URDF velocity and at most 40 ms per update. This limits setpoint change, not guaranteed motor speed.
7. On a fault, support and inspect the arm before recovery. After healthy feedback returns, send a fresh command. Rearm if the driver reports a latched fault.

## Transport changes and remaining limits

The USB simulator bridge paces shared arm/Modbus traffic, expires locally queued packets after 100 ms, replaces superseded per-joint motion commands, and prioritizes zero-speed arm commands within its arm queue. Driver TX frames are stamped; our USB mock bridge rejects stamped commands older than 100 ms or from the future. The upstream nobleo SocketCAN package is unchanged and does not enforce this timestamp policy. Driver RX ignores stamped replies older than 250 ms. Unstamped legacy traffic remains accepted by the bridges, so use a controlled graph.

Queue expiry does not cancel a command already accepted by a motor. The mock firmware has a watchdog; its behavior is not proof that the real motors have one. The physical bridge still requires measured bus-off/reconnect and physical stop validation. Use clocks consistently on the same host; clock discontinuities can inhibit communication and require recovery.

## Regression and physical acceptance

Build `chasmata_arm_real_driver` and `nobleo_socketcan_bridge` in Jazzy. Run the arm test target with `colcon test --packages-select chasmata_arm_real_driver`, then `colcon test-result --verbose`. The fixture filters motion commands from status requests and exercises startup, fault latching, command/heartbeat loss, ambiguous recovery, stale replies, overspeed, bad targets and lifecycle status.

Run USB queue tests with the ROS environment sourced:

```bash
cd microcontroller/mock_hardware
python3 -m unittest test_usb_mock_bridge -v
```

Before full-arm operation, record actual response and physical stop behavior for each supported motor fault, one-joint feedback loss, ROS authority loss, driver kill, adapter unplug, CAN bus-off, motor reboot, power loss, brake failure, stuck encoder and repeated reconnects. Verify recovered positions against an independent physical reference. Do not close a requirement based only on a requested zero CAN frame. Record software commit, motor firmware, calibration, watchdog limits, fault injected, timing and operator approval in the hardware test log.

## Identified hardware and protocol reference

The operator identified these combinations on 11 November 2026:

| Motor | Driver |
| --- | --- |
| GIM8108-48 | GDZ468 |
| GIM4310-36 | GDZ34 |
| GIM4305-10 | GDZ34 |

The operator reported this CAN ID assignment by model (18 December 2026). The joint column follows the URDF's `<joint>_can_id` mapping and is **not yet physically verified**: confirm each motor's ID by moving its joint by hand and watching that ID's feedback before relying on it.

| Motor | CAN ID | Joint (per URDF mapping) |
| --- | --- | --- |
| GIM4310-36 | `0x01` | `base_joint` |
| GIM8108-48 | `0x02` | `shoulder_joint` |
| GIM8108-48 | `0x03` | `elbow_joint` |
| GIM4305-10 | `0x04` | `yaw_joint` |
| GIM4310-36 | `0x05` | `pitch_joint` |
| GIM4305-10 | `0x06` | `roll_joint` |

Firmware versions have not yet been supplied. Do not infer gear ratios solely from the model strings.

The GDZXXX driver documents `3.02_20250714.zip` contain custom CAN protocol `V3.07b0`. C2 uses 16,384 counts per CAN motor revolution. Confirm how that revolution relates to the installed joint before entering its signed scale. GDZ34 firmware added A4 in V3028. Brake installation, polarity and motor watchdog behavior require separate verification. [SteadyWin support downloads](https://steadywin.cn/en/col.jsp?id=124) and [GDZ34 release notes](https://steadywin.cn/pd.jsp?fromColId=0&id=179)

## Software validation on 11 November 2026

The updated packages built inside the provided Jazzy development image. The upstream `nobleo_socketcan_bridge` source was restored unchanged and rebuilt; it is not part of this product's modifications.

The historical driver regression suite included fault-state cases, joint-limit retreat and the manufacturer's C1/C2 command vectors. Its results describe the earlier driver, not the current PR47 integration. USB queue tests cover supersession/stop priority, expiry and the shared pacing budget. The live Arduino run on `/dev/ttyUSB0` passed all ten integration assertions: startup inhibit, six-joint trajectory, streamed speed, operator timeout, E-stop, rejection of commands while latched, safety-heartbeat timeout, feedback loss, reconnect remaining latched, and an inhibited trajectory aborting with error `-4`. Maximum measured trajectory error was 0.00029125 rad.

A historical suspension test interrupted the bridge inside a serial write and produced a write timeout; the bridge exited and the driver remained latched. The successful recovery test explicitly stopped and restarted the bridge, reopening/resetting the simulator. Automatic recovery from arbitrary suspension is not claimed. The final integration script enables motion only in a temporary simulator URDF copy; the checked-in production profile stays disabled.

Preserved evidence: [integration results](evidence/arm-hardening-2026-11-11/integration-results.json), [integration script](evidence/arm-hardening-2026-11-11/verify_arm_stack.py), and [driver test results](evidence/arm-hardening-2026-11-11/driver-tests.log). The script assumes `/source` is the repository inside the Docker image, a sourced `/tmp/verify_ws/install/setup.bash`, and a flashed Arduino at `/dev/ttyUSB0`; set `VERIFY_OUT` to a fresh output directory. It exits nonzero when an assertion fails. The mock firmware is unchanged. No physical motor/CAN commissioning was performed.
