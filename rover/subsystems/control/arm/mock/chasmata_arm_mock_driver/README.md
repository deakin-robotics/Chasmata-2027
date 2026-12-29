# Mock arm driver

`chasmata_arm_mock_driver` is the simulated actuator side of Rover's arm contract. It accepts `shared_arm_interfaces/msg/ArmJointCommand` on `/arm/driver/joint_commands` and publishes joint feedback on `/arm/telemetry/joint_states`. Its `/arm/telemetry/rover` and `/arm/telemetry/gui` aggregates do not include joint states.

Rover Control owns mode handling, joystick mapping, FMA, trajectory actions, and operator-facing arm behavior. The mock driver does not interpret joystick input or mode state. `rover.launch.xml` starts it when `arm_backend` is `mock`.

Rover Core exposes `/arm/rearm` and forwards requests to this driver's internal `/arm/driver/rearm` service. The mock driver accepts rearm only when no simulated joint fault is active and the arm is stationary.

The mock owns `urdf/robot_arm.urdf` and loads its movable joints, position limits, velocity limits, and CAN IDs from that description. Its tuning values live in `config/arm_config.yaml`; the file sets the state update to 10 Hz, Rover telemetry to 1 Hz, command and feedback timeouts, startup positions, and simulated motor telemetry values. The mock URDF is copied from the current real arm description and can diverge for a different mock mechanism without changing the real driver.

Commands use two independent named joint groups: position targets in radians and velocity setpoints in radians per second. Either group can be empty, and a command can contain both groups. The driver rejects malformed, non-finite, unknown, or duplicate joint entries; position targets are clamped to their URDF limits and velocity setpoints to each joint's URDF velocity limit. Position targets take effect immediately. Velocity setpoints are integrated at the configured state update rate and stop after the configured timeout.

The `/mock/arm/set_fault` service sets or clears a motor's simulated fault bits for hardware-free ECAM testing. Set `fault_bits` to zero to clear that motor's injected fault. The mock driver reports resulting ECAM codes through the existing ECAM reporter singleton.
