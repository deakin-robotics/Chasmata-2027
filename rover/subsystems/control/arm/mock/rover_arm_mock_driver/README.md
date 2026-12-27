# Mock arm driver

`rover_arm_mock_driver` is the simulated actuator side of Rover's arm contract. It accepts `shared_arm_interfaces/msg/ArmJointCommand` on `/arm/driver/joint_commands` and publishes joint feedback on `/arm/telemetry/joint_states` at 10 Hz. Its `/arm/telemetry/rover` and `/arm/telemetry/gui` aggregates do not include joint states.

Rover Control owns mode handling, joystick mapping, FMA, trajectory actions, and operator-facing arm behavior. The mock driver does not interpret joystick input or mode state. `rover.launch.xml` starts it when `arm_backend` is `mock`.

Commands use two independent named joint groups: position targets in radians and velocity setpoints in radians per second. Either group can be empty, and a command can contain both groups. The driver rejects malformed, non-finite, unknown, or duplicate joint entries; position targets are clamped to joint limits and velocity setpoints to 0.5 rad/s. Position targets take effect immediately. Velocity setpoints are integrated at the 10 Hz state update, and stale velocity commands stop after 500 ms.

The `/mock/arm/set_fault` service sets or clears a motor's simulated fault bits for hardware-free ECAM testing. Set `fault_bits` to zero to clear that motor's injected fault. The mock driver reports resulting ECAM codes through the existing ECAM reporter singleton.
