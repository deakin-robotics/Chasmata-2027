#!/usr/bin/env python3
"""Exercise Rover Control, ros2_control and a single-joint simulated CAN bus.

Run in a sourced ROS workspace with rover and chasmata_arm_real_driver installed. This
uses a temporary motion-enabled simulator URDF and never opens a CAN device.
"""
import math
import os
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import rclpy
from rclpy.action import ActionClient
from rclpy.node import Node
from can_msgs.msg import Frame
from control_msgs.action import FollowJointTrajectory
from sensor_msgs.msg import Joy
from std_msgs.msg import Bool, String
from std_srvs.srv import Trigger
from shared_telemetry_interfaces.msg import ArmControlStatus, FmaState
from shared_arm_interfaces.msg import ArmJointCommand
from trajectory_msgs.msg import JointTrajectoryPoint
from ament_index_python.packages import get_package_share_directory


class SimulatedArm(Node):
    def __init__(self, full):
        super().__init__('stage3_simulated_can')
        self.full = full
        self.joint_ids = range(1, 7 if full else 2)
        self.counts = {joint: 0 for joint in self.joint_ids}
        self.speeds = {joint: 0 for joint in self.joint_ids}
        self.joy_axis = 0.0
        self.joy_wrist = 0.0
        self.estop_asserted = False
        self.freeze_base_until = 0.0
        self.observed_motion = False
        self.observed_wrist_during_trajectory = False
        self.unexpected_locked_wrist_motion = False
        self.fma = None
        self.status = None
        self.orientation_locked = None
        self.latest_command = None
        self.rx = self.create_publisher(Frame, '/socketcan_bridge/rx', 100)
        self.estop = self.create_publisher(Bool, '/estop', 10)
        self.joy = self.create_publisher(Joy, '/arm/control/joy', 10)
        self.mode = self.create_publisher(String, '/fma/arm/request', 10)
        self.lock = self.create_publisher(Bool, '/arm/ik/orientation_lock', 10)
        self.create_subscription(Frame, '/socketcan_bridge/tx', self.on_tx, 100)
        self.create_subscription(FmaState, '/fma/state', self.on_fma, 10)
        self.create_subscription(ArmControlStatus, '/arm/control/status', self.on_status, 10)
        self.create_subscription(Bool, '/arm/ik/orientation_lock/state', self.on_orientation_lock_state, 10)
        self.create_subscription(ArmJointCommand, '/arm/driver/joint_commands', self.on_command, 10)
        self.rearm = self.create_client(Trigger, '/arm/rearm')
        self.action = ActionClient(self, FollowJointTrajectory, '/arm_controller/follow_joint_trajectory')
        self.create_timer(0.02, self.publish_feedback)
        self.create_timer(0.05, self.publish_input)

    def on_fma(self, msg):
        self.fma = msg

    def on_status(self, msg):
        self.status = msg

    def on_orientation_lock_state(self, msg):
        self.orientation_locked = msg.data

    def on_command(self, msg):
        self.latest_command = msg

    @property
    def count(self):
        return self.counts[1]

    @property
    def speed(self):
        return self.speeds[1]

    def on_tx(self, frame):
        if frame.id not in self.counts or frame.dlc < 5:
            return
        joint = frame.id
        if frame.data[0] == 0xC2:
            if joint != 1 or time.monotonic() >= self.freeze_base_until:
                self.counts[joint] = max(0, min(260, int.from_bytes(bytes(frame.data[1:5]), 'little', signed=True)))
            self.speeds[joint] = 0
        elif frame.data[0] == 0xC1:
            self.speeds[joint] = int.from_bytes(bytes(frame.data[1:5]), 'little', signed=True)
            if joint == 1 and self.speeds[joint]:
                self.observed_motion = True
            if joint == 4 and self.speeds[joint] and self.status:
                if self.orientation_locked is False and not self.status.motion_inhibited:
                    self.observed_wrist_during_trajectory = True
                if self.orientation_locked is True:
                    self.unexpected_locked_wrist_motion = True

    def publish_feedback(self):
        stop = Bool(); stop.data = self.estop_asserted; self.estop.publish(stop)
        for joint in self.joint_ids:
            if self.speeds[joint] > 0:
                self.counts[joint] = min(260, self.counts[joint] + 1)
            elif self.speeds[joint] < 0:
                self.counts[joint] = max(0, self.counts[joint] - 1)
            count = self.counts[joint]
            frame = Frame(); frame.id = joint; frame.dlc = 8; frame.header.stamp = self.get_clock().now().to_msg()
            frame.data = [0xA4, 0, 0, 0, 0, 0, count & 255, (count >> 8) & 255]
            self.rx.publish(frame)
            frame.data = [0xAE, 0x60, 0x09, 0, 0, 0, 0, 0]; self.rx.publish(frame)

    def publish_input(self):
        msg = Joy(); msg.axes = [0.0] * 10; msg.buttons = [0] * 12
        msg.axes[0] = self.joy_axis; msg.axes[6] = self.joy_wrist; self.joy.publish(msg)

    def wait(self, condition, timeout, description):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            rclpy.spin_once(self, timeout_sec=0.02)
            if condition():
                return
        reason = self.status.reason if self.status else 'no driver status'
        fma = self.fma.arm.confirmed if self.fma else 'no FMA'
        raise AssertionError(f'{description}: {reason}; FMA={fma}')


def main():
    full = '--full' in sys.argv
    rclpy.init(args=[])
    node = SimulatedArm(full)
    children = []
    with tempfile.TemporaryDirectory(prefix='arm-position-sim-') as directory:
        root = Path(directory)
        share = Path(get_package_share_directory('chasmata_arm_real_driver'))
        urdf = (share / ('urdf/robot_arm.urdf' if full else 'urdf/single_joint_bench.urdf')).read_text()
        config = share / ('config/arm_config.yaml' if full else 'config/single_joint_bench_controllers.yaml')
        profile = root / 'sim.urdf'
        profile.write_text(urdf)
        driver_config = root / 'arm_config.yaml'
        original_config = config.read_text()
        assert 'speed_limit_margin_rad: 0.02' in original_config, 'default margin missing from arm configuration'
        driver_config.write_text(original_config.replace('speed_limit_margin_rad: 0.02', 'speed_limit_margin_rad: 0.08'))
        log_path = root / 'process.log'
        log = log_path.open('w+')
        try:
            children.append(subprocess.Popen([
                'ros2', 'launch', 'chasmata_arm_real_driver', 'arm_control.launch.py',
                f'urdf:={profile}', f'config:={driver_config}',
            ], stdout=log, stderr=subprocess.STDOUT, start_new_session=True))
            children.append(subprocess.Popen([
                'ros2', 'run', 'rover_core', 'rover', '--ros-args', '-p', 'arm_backend:=real',
                '-p', 'arm_manual_speed_rad_s:=[0.1,0.1,0.1,0.1,0.1,0.1]',
            ], stdout=log, stderr=subprocess.STDOUT, start_new_session=True))
            node.wait(lambda: node.status is not None and node.status.hardware_active and
                      node.status.feedback_fresh and node.status.motor_status_safe and node.status.estop_clear and
                      node.rearm.service_is_ready(), 40, 'driver startup')
            node.wait(lambda: 'Outward speed limit margin: 0.080000 rad' in log_path.read_text(),
                      5, 'configured driver speed-limit margin')
            # The driver requires a 500 ms healthy dwell.
            end = time.monotonic() + 0.7
            while time.monotonic() < end:
                rclpy.spin_once(node, timeout_sec=0.02)
            future = node.rearm.call_async(Trigger.Request())
            node.wait(future.done, 5, 'rearm response')
            assert future.result().success, future.result().message
            node.wait(lambda: node.mode.get_subscription_count() > 0, 5, 'mode request subscription')
            message = String(); message.data = 'MANUAL'; node.mode.publish(message)
            node.wait(lambda: node.fma is not None and node.fma.arm.confirmed == 'MANUAL', 8, 'Manual confirmation')
            node.wait(node.action.server_is_ready, 5, 'trajectory action')
            probe = FollowJointTrajectory.Goal()
            probe.trajectory.joint_names = ['base_joint']
            point = JointTrajectoryPoint(); point.positions = [0.01]; point.time_from_start.sec = 2
            probe.trajectory.points = [point]
            rejected = node.action.send_goal_async(probe)
            node.wait(rejected.done, 5, 'Manual trajectory response')
            assert not rejected.result().accepted, 'trajectory accepted in Manual'
            node.joy_axis = 0.5
            node.wait(lambda: node.observed_motion, 5, 'simulated Manual motion')
            node.joy_axis = 0.0
            node.wait(lambda: node.speed == 0, 3, 'Manual neutral')
            message.data = 'POSITION'; node.mode.publish(message)
            node.wait(lambda: node.fma is not None and node.fma.arm.confirmed == 'POSITION', 8, 'Position confirmation')
            node.wait(node.action.server_is_ready, 5, 'trajectory gateway')
            node.wait(lambda: node.orientation_locked is False, 3, 'unlocked orientation state')
            pending_cancel = node.action.send_goal_async(probe)
            node.wait(pending_cancel.done, 5, 'cancel test trajectory response')
            cancel_handle = pending_cancel.result(); assert cancel_handle.accepted
            node.wait(lambda: node.latest_command is not None and 'base_joint' in node.latest_command.position_joint_names,
                      5, 'cancel test position command')
            canceled = cancel_handle.cancel_goal_async()
            cancel_result = cancel_handle.get_result_async()
            node.wait(lambda: canceled.done() and cancel_result.done(), 5, 'trajectory cancellation')
            assert cancel_result.result().status == 5, 'trajectory was not canceled'
            node.joy_wrist = 0.4
            node.wait(lambda: node.latest_command is not None and not node.latest_command.position_joint_names,
                      3, 'canceled targets cleared')
            end = time.monotonic() + 0.7
            while time.monotonic() < end:
                rclpy.spin_once(node, timeout_sec=0.02)
                assert 'base_joint' not in node.latest_command.position_joint_names, 'canceled target republished'
            node.joy_wrist = 0.0
            pending_mode = node.action.send_goal_async(probe)
            node.wait(pending_mode.done, 5, 'mode transition trajectory response')
            mode_handle = pending_mode.result(); assert mode_handle.accepted
            node.wait(lambda: node.latest_command is not None and 'base_joint' in node.latest_command.position_joint_names,
                      5, 'mode transition position command')
            mode_result = mode_handle.get_result_async()
            message.data = 'POSITION'; node.mode.publish(message)
            end = time.monotonic() + 0.35
            while time.monotonic() < end:
                rclpy.spin_once(node, timeout_sec=0.02)
            assert not mode_result.done(), 'repeated Position request interrupted an active trajectory'
            message.data = 'MANUAL'; node.mode.publish(message)
            node.wait(lambda: node.fma is not None and node.fma.arm.confirmed == 'MANUAL' and mode_result.done(),
                      5, 'mode transition cancels trajectory')
            assert mode_result.result().status == 6, 'trajectory did not abort on mode change'
            node.wait(lambda: node.latest_command is not None and not node.latest_command.position_joint_names,
                      3, 'mode transition cleared trajectory commands')
            end = time.monotonic() + 0.4
            while time.monotonic() < end:
                rclpy.spin_once(node, timeout_sec=0.02)
                assert not node.latest_command.position_joint_names, 'old trajectory resumed after mode change'
            message.data = 'POSITION'; node.mode.publish(message)
            node.wait(lambda: node.fma is not None and node.fma.arm.confirmed == 'POSITION', 8, 'Position re-entry')
            for number in range(2):
                if number == 1:
                    if full:
                        node.joy_wrist = 0.0
                        node.wait(lambda: node.speeds[4] == 0, 3, 'wrist neutral')
                    locked = Bool(); locked.data = True; node.lock.publish(locked)
                    node.wait(lambda: node.orientation_locked is True, 5, 'locked orientation state')
                    if full: node.joy_wrist = 0.5
                elif full:
                    node.joy_wrist = 0.5
                names = ['base_joint', 'shoulder_joint', 'elbow_joint', 'yaw_joint', 'pitch_joint', 'roll_joint']
                goal = FollowJointTrajectory.Goal()
                goal.trajectory.joint_names = names[:(6 if number else 3)] if full else names[:1]
                starts = [node.counts[i + 1] * (2 * math.pi / 16384.0) for i in range(len(goal.trajectory.joint_names))]
                first = JointTrajectoryPoint(); first.positions = starts
                last = JointTrajectoryPoint(); last.positions = [min(start + 0.015, 0.08) for start in starts]; last.time_from_start.sec = 3
                goal.trajectory.points = [first, last]
                goal_future = node.action.send_goal_async(goal)
                node.wait(goal_future.done, 5, 'trajectory goal response')
                handle = goal_future.result(); assert handle.accepted, 'trajectory rejected'
                result_future = handle.get_result_async()
                node.wait(result_future.done, 12, 'trajectory result')
                result = result_future.result()
                assert result.status == 4 and result.result.error_code == 0, f'trajectory failed: {result}'
                if full and number == 0:
                    assert node.observed_wrist_during_trajectory, 'no direct wrist motion during proximal trajectory'
                if full and number == 1:
                    assert not node.unexpected_locked_wrist_motion, 'direct wrist motion in locked Position'
                    node.joy_wrist = 0.0
                    # Delay the simulated joint's response until after the final point has
                    # been commanded for longer than the real driver's 500 ms watchdog.
                    settle_goal = FollowJointTrajectory.Goal()
                    settle_goal.trajectory.joint_names = names
                    starts = [node.counts[i + 1] * (2 * math.pi / 16384.0) for i in range(6)]
                    end_point = JointTrajectoryPoint(); end_point.positions = starts.copy()
                    end_point.positions[0] = min(starts[0] + 0.03, 0.09)
                    end_point.time_from_start.nanosec = 200000000
                    settle_goal.trajectory.points = [end_point]
                    node.freeze_base_until = time.monotonic() + 3.8
                    settle_start = time.monotonic()
                    settle_pending = node.action.send_goal_async(settle_goal)
                    node.wait(settle_pending.done, 5, 'slow settling goal response')
                    settle_handle = settle_pending.result(); assert settle_handle.accepted
                    settle_result = settle_handle.get_result_async()
                    node.wait(settle_result.done, 8, 'slow settling trajectory result')
                    assert time.monotonic() - settle_start > 3.5, 'simulated settling did not exceed old goal deadline'
                    assert settle_result.result().status == 4, f'slow settling failed: {settle_result.result()}'
                    hold_until = time.monotonic() + 0.65
                    while time.monotonic() < hold_until:
                        rclpy.spin_once(node, timeout_sec=0.02)
                    assert not node.status.motion_inhibited, 'endpoint hold expired after action success'
                    assert 'base_joint' in node.latest_command.trajectory_joint_names, 'endpoint hold lost trajectory ownership'
                    starts = [node.counts[i + 1] * (2 * math.pi / 16384.0) for i in range(6)]
                    end_point.positions = starts.copy()
                    end_point.positions[0] = min(starts[0] + 0.03, 0.095)
                    node.freeze_base_until = time.monotonic() + 2.0
                    pending_settle_cancel = node.action.send_goal_async(settle_goal)
                    node.wait(pending_settle_cancel.done, 5, 'settling cancellation goal response')
                    settle_cancel_handle = pending_settle_cancel.result(); assert settle_cancel_handle.accepted
                    end = time.monotonic() + 0.5
                    while time.monotonic() < end:
                        rclpy.spin_once(node, timeout_sec=0.02)
                    settle_cancel = settle_cancel_handle.cancel_goal_async()
                    settle_cancel_result = settle_cancel_handle.get_result_async()
                    node.wait(lambda: settle_cancel.done() and settle_cancel_result.done(), 5, 'settling cancellation')
                    assert settle_cancel_result.result().status == 5, 'settling trajectory did not cancel'
                    node.wait(lambda: node.latest_command is not None and not node.latest_command.position_joint_names,
                              3, 'settling cancellation cleared commands')
                    end = time.monotonic() + 0.7
                    while time.monotonic() < end:
                        rclpy.spin_once(node, timeout_sec=0.02)
                        assert not node.latest_command.position_joint_names, 'final target republished after cancellation'
                    node.wait(lambda: node.status is not None and node.status.motion_inhibited and node.status.controller_ready,
                              4, 'locked idle watchdog stop')
                    next_goal = node.action.send_goal_async(goal)
                    node.wait(next_goal.done, 5, 'post-idle goal response')
                    next_handle = next_goal.result(); assert next_handle.accepted, 'post-idle trajectory rejected'
                    next_result = next_handle.get_result_async()
                    node.wait(next_result.done, 12, 'post-idle trajectory result')
                    assert next_result.result().status == 4, f'post-idle trajectory failed: {next_result.result()}'
                    node.estop_asserted = True
                    node.wait(lambda: node.status is not None and node.status.control_fault_latched,
                              4, 'E-stop fault latch')
                    node.estop_asserted = False
                    node.wait(lambda: node.status is not None and node.status.estop_clear and
                              node.status.control_fault_latched and not node.status.controller_ready,
                              4, 'latched fault remains inhibited')
                    fault_goal = node.action.send_goal_async(goal)
                    node.wait(fault_goal.done, 5, 'faulted trajectory response')
                    fault_handle = fault_goal.result(); assert fault_handle.accepted
                    fault_result = fault_handle.get_result_async()
                    node.wait(fault_result.done, 5, 'faulted trajectory result')
                    assert fault_result.result().status == 6, 'trajectory bypassed latched E-stop'
                    end = time.monotonic() + 0.7
                    while time.monotonic() < end:
                        rclpy.spin_once(node, timeout_sec=0.02)
                    recovery = node.rearm.call_async(Trigger.Request())
                    node.wait(recovery.done, 5, 'E-stop rearm response')
                    assert recovery.result().success, recovery.result().message
            node.joy_wrist = 0.0
            message.data = 'MANUAL'; node.mode.publish(message)
            node.wait(lambda: node.fma is not None and node.fma.arm.confirmed == 'MANUAL', 8, 'return to Manual')
            message.data = 'POSITION'; node.mode.publish(message)
            node.wait(lambda: node.fma is not None and node.fma.arm.confirmed == 'POSITION', 8, 'second Position confirmation')
            node.wait(lambda: node.orientation_locked is True, 3, 'locked watchdog orientation state')
            goal = FollowJointTrajectory.Goal()
            names = ['base_joint', 'shoulder_joint', 'elbow_joint', 'yaw_joint', 'pitch_joint', 'roll_joint']
            goal.trajectory.joint_names = names if full else names[:1]
            starts = [node.counts[i + 1] * (2 * math.pi / 16384.0) for i in range(len(goal.trajectory.joint_names))]
            first = JointTrajectoryPoint(); first.positions = starts
            last = JointTrajectoryPoint(); last.positions = [min(start + 0.01, 0.08) for start in starts]; last.time_from_start.sec = 6
            goal.trajectory.points = [first, last]
            pending = node.action.send_goal_async(goal)
            node.wait(pending.done, 5, 'watchdog trajectory response')
            assert pending.result().accepted, 'watchdog trajectory rejected'
            node.wait(lambda: node.status is not None and not node.status.motion_inhibited, 5, 'watchdog trajectory gate')
            os.killpg(children[1].pid, signal.SIGTERM)
            node.wait(lambda: node.status is not None and node.status.motion_inhibited, 5,
                      'lost Rover command stream inhibition')
            node.wait(lambda: node.speed == 0, 2, 'stop after lost Rover Control')
            print(f'PASS: {len(node.counts)}-joint real driver, simulated CAN, locked/unlocked transitions, trajectories and command-stream loss')
        except BaseException:
            log.flush(); print((root / 'process.log').read_text()); raise
        finally:
            for child in children:
                if child.poll() is None:
                    os.killpg(child.pid, signal.SIGTERM)
            for child in children:
                try:
                    child.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    os.killpg(child.pid, signal.SIGKILL); child.wait()
            log.close(); node.destroy_node(); rclpy.shutdown()


if __name__ == '__main__':
    main()
