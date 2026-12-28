# rover_drivetrain_interfaces

Read-only telemetry and diagnostic interfaces for the drivetrain. Forrest confirmed
(12 Oct 2026) that the address, speed, direction and result fields are for **logging on
the GUI**, not for commanding motors.

**All motor commands go through `ros2_control` only.** This package deliberately has
no motor-command message or service, and nothing should be added that lets a GUI or
tool write to a drive outside `ros2_control`.

## Messages

- `WheelTelemetry.msg`: one wheel's log record, in three separate groups:
  - **Commanded**: what the `ros2_control` controller asked for (`commanded_*`).
    Only logged here. `commanded_valid=false` means no command is known.
  - **Measured**: what was read back from the drive (`measured_*`, `raw_*`). Each
    value has its own `*_valid` flag. Converted speed stays NaN with
    `measured_speed_valid=false` until the register and scaling are verified.
  - **Communication**: what actually happened on the wire (`last_write_result`,
    `last_read_result`, `last_error_code`, `comm_state`). `RESULT_ACKNOWLEDGED`
    means a valid Modbus reply, **not** that the wheel moved.

  Every zero default means "unknown" or "not attempted". An unfilled field can never
  read as success.
- `DrivetrainTelemetry.msg`: a shared aggregate snapshot containing wheel
  feedback, commands, odometry, safety state, and field validity and ages.
  `/drivetrain/telemetry/rover` provides 1 Hz monitoring and immediate fault or
  safety updates. `/drivetrain/telemetry/gui` provides live data while DRIVE is
  displayed, up to 10 Hz subject to bus load. Neither topic accepts commands.
  The selected mock or real driver assembles and publishes both messages;
  Rover only aggregates GUI demand leases and publishes the driver's live-rate
  request. Unsupported fields stay invalid.

## Service

- `ReadMotorDiagnostic.srv`: opt-in, read-only raw register probe for workshop
  bring-up (temperature, current, voltage, drive address, baud code, fault code,
  running status, actual speed, motor pole pairs, control mode). Every selector
  is a function code 03 read and returns the raw value only. It never writes
  speed, direction or control words. Set `bus` to `drivetrain` and `address` to
  the target slave ID (1–4). All drives share one USB-to-RS485 adapter; `WheelTelemetry.bus` uses
  the same `drivetrain` value. The old `left`/`right` bus names are no longer valid.

The production aggregate topics are separate from the opt-in diagnostics node's
private `~/telemetry` probe output, which serves workshop register reads only.
Wheel position remains invalid until a verified source is available; no value
is inferred from speed.
