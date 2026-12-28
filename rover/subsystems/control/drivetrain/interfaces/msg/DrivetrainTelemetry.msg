# Aggregate read-only drivetrain telemetry.  The Rover stream is published at
# 1 Hz and on fault/safety changes; the GUI stream is published on live demand.
builtin_interfaces/Time stamp
bool hardware_active           # true only while the ros2_control hardware is ACTIVE
sensor_msgs/JointState wheel_states
bool wheel_states_valid
uint32 wheel_states_age_ms
sensor_msgs/JointState commands
bool commands_valid
uint32 commands_age_ms
nav_msgs/Odometry odometry
bool odometry_valid
uint32 odometry_age_ms
geometry_msgs/TwistStamped linear_command
bool linear_command_valid
uint32 linear_command_age_ms
bool safety_fault_valid
uint32 safety_fault_age_ms
bool safety_fault
bool communication_fault_valid
uint32 communication_fault_age_ms
bool communication_fault
WheelTelemetry[] wheels
