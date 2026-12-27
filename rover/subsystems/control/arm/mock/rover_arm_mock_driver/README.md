# Mock arm driver

`rover_arm_mock_driver` is the simulated actuator side of Rover's arm contract. It accepts joint setpoints on `/arm/driver/joint_commands`, applies the arm's configured position limits, and publishes continuous feedback on `/arm/telemetry/joint_states` at 10 Hz. Its `/arm/telemetry/rover` and `/arm/telemetry/gui` aggregates do not include joint states.

Rover Control owns mode handling, joystick mapping, FMA, trajectory actions, and operator-facing arm behavior. The mock driver does not interpret joystick input or mode state. `rover.launch.xml` starts it when `arm_backend` is `mock`.

Commands use `sensor_msgs/msg/JointState`. Named commands may include one or more of the six arm joints. The driver rejects malformed, non-finite, unknown, or duplicate joint entries; positions outside limits are clamped. Accepted position commands take effect immediately. The mock does not simulate movement between positions, so joint-state velocity and the internal acceleration value remain zero.

The `/mock/arm/set_fault` service sets or clears a motor's simulated fault bits for hardware-free ECAM testing. Set `fault_bits` to zero to clear that motor's injected fault. The mock driver reports resulting ECAM codes through the existing ECAM reporter singleton.
