# Joint position targets in radians.
string[] position_joint_names
float64[] positions

# Joint velocity setpoints in radians per second.
string[] velocity_joint_names
float64[] velocities

# Subset of position_joint_names paced by the trajectory executor.
string[] trajectory_joint_names
