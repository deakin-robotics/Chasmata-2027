import { Service, computed, inject } from '@angular/core';
import { Ros, Topic } from 'roslib';

import { RosConnection } from '../../ros/ros-connection';
import { RosHeartbeatMonitor } from '../../ros/ros-heartbeat-monitor';
import { ControlModeService } from '../control-mode';

export interface JoyCommand {
  axes: readonly number[];
  buttons: readonly number[];
}

const JOY_TOPIC = '/drivetrain/control/joy';
const JOY_MESSAGE_TYPE = 'sensor_msgs/Joy';
const MINIMUM_DRIVE_AXES = 4;
const LEFT_TRIGGER_BUTTON_INDEX = 6;
const RIGHT_TRIGGER_BUTTON_INDEX = 7;
const STOP_COMMAND: JoyCommand = {
  axes: [0, 0, 0, 0],
  buttons: [],
};

/** Publishes safe drivetrain Joy commands while Driver control is authorised. */
@Service()
export class DriveCommandPublisher {
  private readonly rosConnection = inject(RosConnection);
  private readonly heartbeatMonitor = inject(RosHeartbeatMonitor);
  private readonly controlMode = inject(ControlModeService);

  private joyTopic: Topic | null = null;
  private topicClient: Ros | null = null;

  readonly canPublish = computed(
    () => this.heartbeatMonitor.roverAvailable() && this.controlMode.isDriverActive(),
  );

  /** Publishes one Joy command when ROS is connected and Driver control is active. */
  publish(command: JoyCommand): boolean {
    if (!this.canPublish() || !this.isValidCommand(command)) return false;

    const topic = this.getJoyTopic();
    if (!topic) return false;

    topic.publish(this.toJoyMessage(command));
    return true;
  }

  /** Sends a valid zeroed Joy command whenever the drivetrain must stop. */
  publishStop(): boolean {
    const topic = this.getJoyTopic();
    if (!topic) return false;

    topic.publish(this.toJoyMessage(STOP_COMMAND));
    return true;
  }

  /** Stops the drivetrain before releasing Driver control authority. */
  releaseDriverControl(): void {
    if (!this.controlMode.isDriverActive()) return;

    this.publishStop();
    this.controlMode.release();
  }

  private getJoyTopic(): Topic | null {
    const client = this.rosConnection.client();
    if (!client || !this.heartbeatMonitor.roverAvailable()) return null;

    if (this.joyTopic && this.topicClient === client) return this.joyTopic;

    this.topicClient = client;
    this.joyTopic = new Topic({
      ros: client,
      name: JOY_TOPIC,
      messageType: JOY_MESSAGE_TYPE,
    });

    return this.joyTopic;
  }

  private isValidCommand(command: JoyCommand): boolean {
    return (
      command.axes.length >= MINIMUM_DRIVE_AXES &&
      command.axes.every(Number.isFinite) &&
      command.buttons.every(Number.isFinite)
    );
  }

  private toJoyMessage(command: JoyCommand): Record<string, unknown> {
    return {
      header: {
        stamp: { sec: 0, nanosec: 0 },
        frame_id: '',
      },
      axes: [
        ...command.axes,
        command.buttons[LEFT_TRIGGER_BUTTON_INDEX] ?? 0,
        command.buttons[RIGHT_TRIGGER_BUTTON_INDEX] ?? 0,
      ],
      buttons: command.buttons.map((value, index) =>
        index === LEFT_TRIGGER_BUTTON_INDEX || index === RIGHT_TRIGGER_BUTTON_INDEX ? 0 : value,
      ),
    };
  }
}
