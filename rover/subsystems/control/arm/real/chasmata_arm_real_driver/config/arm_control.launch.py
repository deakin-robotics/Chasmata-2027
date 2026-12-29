import os

from ament_index_python.packages import get_package_share_directory
from launch import LaunchDescription
from launch.actions import DeclareLaunchArgument, ExecuteProcess, OpaqueFunction
from launch.conditions import IfCondition
from launch.substitutions import LaunchConfiguration
from launch_ros.actions import Node


def launch_stack(context):
    pkg_share = get_package_share_directory('chasmata_arm_real_driver')

    urdf_file = LaunchConfiguration('urdf').perform(context)
    controller_config = LaunchConfiguration('controllers').perform(context)
    driver_config = LaunchConfiguration('driver_config').perform(context)
    if not os.path.isfile(driver_config):
        raise FileNotFoundError(f'Arm driver configuration not found: {driver_config}')

    # controller_manager expects the URDF *contents* (string) on the
    # robot_description parameter - not a file path. Passing a path makes it
    # fall back to waiting on the 'robot_description' topic.
    with open(urdf_file, 'r') as f:
        robot_description = f.read()

    return [
        # Publishes the robot_description topic so controller_manager and
        # other tools (rviz, moveit) can consume the URDF.
        Node(
            package='robot_state_publisher',
            executable='robot_state_publisher',
            parameters=[{'robot_description': robot_description}],
            remappings=[
                ('joint_states', '/arm/telemetry/joint_states'),
                ('/joint_states', '/arm/telemetry/joint_states'),
            ],
            output='screen',
        ),
        # ros2_control node (main control manager)
        Node(
            package='controller_manager',
            executable='ros2_control_node',
            remappings=[
                ('joint_states', '/arm/telemetry/joint_states'),
                ('/joint_states', '/arm/telemetry/joint_states'),
            ],
            parameters=[
                {'robot_description': robot_description},
                controller_config,
                driver_config,
            ],
            output='screen',
        ),
        # Spawn joint state broadcaster
        Node(
            package='controller_manager',
            executable='spawner',
            arguments=['joint_state_broadcaster'],
        ),
    ]


def generate_launch_description():
    share = get_package_share_directory('chasmata_arm_real_driver')
    return LaunchDescription([
        DeclareLaunchArgument('urdf', default_value=os.path.join(share, 'urdf', 'robot_arm.urdf')),
        DeclareLaunchArgument('controllers', default_value=os.path.join(share, 'config', 'arm_controllers.yaml')),
        DeclareLaunchArgument('driver_config', default_value=os.path.join(share, 'config', 'arm_driver.yaml')),
        DeclareLaunchArgument(
            'bench_test', default_value='false', choices=['true', 'false'],
            description='Publish simulated E-stop clear and heartbeat for an isolated bench test.',
        ),
        ExecuteProcess(
            cmd=['ros2', 'topic', 'pub', '--rate', '10',
                 '/estop', 'std_msgs/msg/Bool', '{data: false}'],
            condition=IfCondition(LaunchConfiguration('bench_test')),
            output='screen',
        ),
        ExecuteProcess(
            cmd=['ros2', 'topic', 'pub', '--rate', '10',
                 '/basestation/heartbeat', 'std_msgs/msg/Empty', '{}'],
            condition=IfCondition(LaunchConfiguration('bench_test')),
            output='screen',
        ),
        OpaqueFunction(function=launch_stack),
    ])
