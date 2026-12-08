bool hardware_active
bool estop_clear
bool feedback_fresh
bool motor_status_safe
bool motion_inhibited
bool controller_ready
string reason
# Latched fault categories remain independent of the first human-readable reason.
bool control_fault_latched
bool can_fault_latched
bool encoder_fault_latched
# Direct-control readiness and joint configuration, in matching array order.
bool direct_ready
string[] joint_names
uint32[] joint_can_ids
float64[] joint_max_velocity_rpm
uint64[] direct_request_ids
# Driver-acknowledged arm ownership: 0 unknown, 1 manual, 2 locked, 3 unlocked.
uint8 control_owner
