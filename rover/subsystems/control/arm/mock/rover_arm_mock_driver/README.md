# Mock arm driver

`rover_arm_mock_driver` is the simulated actuator side of Rover's arm contract. It accepts joint setpoints on `/arm/driver/joint_commands`, applies the arm's configured position limits, and reports the simulated actuator position on `/arm/telemetry/joint_states`.

Rover Control owns mode handling, joystick mapping, FMA, trajectory actions, and operator-facing arm behavior. The mock driver does not interpret joystick input or mode state. `rover.launch.xml` starts it when `arm_backend` is `mock`.

Commands use `sensor_msgs/msg/JointState`. Named commands may include one or more of the six arm joints. The driver rejects malformed, non-finite, unknown, or duplicate joint entries; positions outside limits are clamped. Feedback reports all six joints in radians with zero velocity.
