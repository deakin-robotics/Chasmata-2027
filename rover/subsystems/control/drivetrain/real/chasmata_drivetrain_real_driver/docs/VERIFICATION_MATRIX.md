# Verification matrix

This is a tracked artifact, **not** an acceptance certificate.

| Requirement / reviewer item | Implemented evidence | Status / required next proof |
|---|---|---|
| Forrest: colcon build | Two ament packages, CMake + interface generation | Passed in the existing Jazzy development container for the single-adapter change; not hardware validation |
| Forrest: launch | `launch/diagnostics.launch.py` starts diagnostics-only node and accepts one serial configuration | Default-disabled launch and opt-in four-address probe passed with one simulated serial adapter |
| Forrest: README | `README.md` covers build, launch and limits | Delivered |
| Forrest: GUI message (address, speed, direction, result) | Read-only `WheelTelemetry` / `DrivetrainTelemetry`, separating commanded, measured and communication result; no motor-command interface | Logging-only intent confirmed by Forrest; topic name, rate and publisher **not signed off** by operator interface team |
| Wheel speed translated to motor speed and direction | `core::translateWheelSpeed` handles wheel rad/s, 50:1 configurable ratio, mirror direction | Unit tested; raw Modbus speed scaling/control words **UNVERIFIED** |
| 15 Hz drivetrain rate at 38,400 baud | Normal profile uses the asynchronous worker | Current normal configuration is refused: the wire-time floor exceeds the 50% limit at 15 Hz |
| Per-wheel telemetry (speed, faults) | Worker publishes validated wheel speeds and fault codes for Rover telemetry and ECAM | Mock-tested |
| Stop deadline | Both profiles broadcast stop and check each drive reports status 0; each profile uses its configured deadline | Mock-tested; status 0 indicates stop accepted |
| No automatic re-arming after a fault | Fault, lost feedback and failed-command stops latch until successful reactivation | Mock-tested |
| Bus cycle budget | A configured cycle over 50% of its period is rejected | At 38400 baud the four-drive wire-time floor exceeds 50% of a 15 Hz period |
| Communication health counted per cycle | The worker uses per-slave cycle counters and stops on loss | Mock-tested |
| A drive that misses an exchange is skipped for the rest of that cycle | The worker uses the driver cycle accounting to skip further exchanges for that drive | Mock-tested |
| Liveness heartbeat from a monotonic clock | Monotonic raw heartbeat updated before `read` and `write` | No external heartbeat sink; no hardware watchdog |
| No blocking Modbus I/O in controller callbacks | A single bus worker performs transactions while callbacks exchange snapshots | Mock-tested with delayed and timed-out telemetry |
| No silent defaults for safety settings | Required safety params, one serial configuration, unique ID mapping and timing validation | Actual configuration/adapter bench validation pending |
| Drive faults detected and acted on | Configure checks fault codes; the worker stops on reported faults or stale fault/speed feedback and publishes faults to Rover ECAM | Mock-tested |
| Never change the drives' stored baud rate | No writes to baud register 0x00F6, address 0x00A6 or save register 0x80FF; the driver refuses all three, and a mock test checks no write ever reaches them | Code inspection and mock pass; vendor provisioning required |
| Stop requests | The worker broadcasts stop and confirms each drive reports status 0; a failed or skipped stop is escalated to all wheels | Mock-tested |
| One owner per serial bus | Standalone diagnostic node owns serial port only when explicitly enabled; no mode arbitration | Must not run alongside production hardware instance |
| Testable without the rover | Provides hardware plugin shape and xacro template | Simulation stand-in not created; same controller config demonstration missing |
| Bench motion mode (opt-in, `bench_motion_enabled`) | Configure checks IDs and faults; activate sets internal mode and pole pairs (not saved) with read-back; the worker stops on faults and loss | Mock tests cover the current worker; earlier driver bench observations are recorded below |
| Core logic independent of ROS and hardware | Pure core C++17 tests without ROS/hardware | Tested with g++ here |
| Actual speed read from a measurement register, never the setpoint | The worker reads actual-speed register 0x005F and converts the reported speed to wheel velocity | Mock-tested |
| One USB-to-RS485 adapter for all four drives | One driver/context in hardware and diagnostics; YAML/xacro use one serial device and baud rate; unique IDs 1–4 | Mock verifies four-address traffic through one context; physical adapter test pending |
| Copilot: failed deactivation | On failure, leaves `active_` unchanged | Static inspection; controller_manager reaction unknown |
| Pluginlib discovery | plugin XML + CMake export | `check_drivetrain_plugin` discovered and loaded the plugin in the Jazzy development container |

## Single-adapter verification (7 November 2026)

- `colcon build --packages-up-to chasmata_drivetrain_real_driver` passed with ROS 2 Jazzy, hardware_interface 4.48.0 and libmodbus 3.1.10.
- All four CTest tests passed: core logic, four-drive Modbus mock, single-bus hardware configuration and telemetry defaults.
- Xacro expansion from the example YAML produced one serial configuration and four unique slave IDs, with right-side mirroring preserved.
- A local integration check launched diagnostics with probing disabled, then enabled probing against one pseudo terminal emulating IDs 1–4. All four reads and their telemetry passed; invalid bus names, addresses and selectors produced no wire exchange. Only simulated hardware was used.
- Real shared-bus cycle time, all-four stop ACK time and motion readiness remain unverified. The existing lifecycle refusal remains in place.

## Bench observations (12 November 2026)

- Configure, activation, per-wheel drive, `diff_drive_controller` and GUI driving were exercised on four controllers at 9600 baud.
- Actual speed feedback was checked; holding a wheel produced stall fault 8 and stopped all four drives. Status 0 indicated stop acceptance while a motor was still turning, and faults remained latched until power cycling.
- The baud-code readback was checked. These observations do not establish timing for the current asynchronous worker at 38400 baud.

## Runtime verification list (do not assume)

- [ ] Exact `SystemInterface::on_init()` API for installed Jazzy and exported state/command interface constructor behavior
- [ ] Export-after-failed-on_init behavior of installed controller_manager
- [ ] Controller manager reaction to hardware `read()` or `write()` returning `ERROR`
- [ ] Framework lifecycle state retained when `on_deactivate()` returns `ERROR`
- [ ] `pluginlib` resource discovery by `chasmata_drivetrain_real_driver/RoverHardwareInterface`
- [ ] Jazzy `is_async` and `rw_rate` scheduler behavior, actual update/worker timing
- [ ] Confirm `pkg-config` and libmodbus ROS dependency keys via `rosdep`
- [ ] Wire-protocol: bench observation for every register (manual pages now cited in [`BLD305S_REGISTERS.md`](BLD305S_REGISTERS.md))
- [ ] Shared-bus transaction latency, 100,000-exchange loaded test, full four-drive cycle at 15 Hz / <=50% bus utilization; re-measure budgets after the single-adapter correction
- [ ] Fault mapping and message contract signed by Forrest and GUI team
- [ ] Independent physical enable-line watchdog agreed and tested
- [ ] Actual wheel/gearbox geometry, wheel-to-slave mapping, forward sign check
- [ ] 300 ms end-to-end last-valid-command -> four **acknowledged** stops including skipped cycle
- [ ] Before powered tests: verify E-stop, wheel off ground, current limit, power-cut watcher

**Stop criterion:** A successful `colcon build` and a plugin that loads do **not** establish motor readiness or the physical stop requirement.
