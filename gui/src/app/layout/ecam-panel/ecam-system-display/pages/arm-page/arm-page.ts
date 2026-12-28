import { Component, effect, inject } from '@angular/core';
import { Topic } from 'roslib';
import { ArmTelemetryService } from '../../../../../core/arm/telemetry/arm-telemetry.service';
import { RosConnection } from '../../../../../core/ros/ros-connection';
import { RosHeartbeatMonitor } from '../../../../../core/ros/ros-heartbeat-monitor';

@Component({
  selector: 'app-arm-page',
  templateUrl: './arm-page.html',
  styleUrl: './arm-page.scss',
})
export class ArmPage {
  private readonly telemetry = inject(ArmTelemetryService);
  private readonly connection = inject(RosConnection);
  private readonly heartbeat = inject(RosHeartbeatMonitor);
  private readonly clientId = globalThis.crypto?.randomUUID?.() ?? `${Date.now()}-${Math.random()}`;
  private readonly demandEffect = effect((onCleanup) => {
    const client = this.connection.client();
    if (!client || !this.heartbeat.roverAvailable()) return;
    const topic = new Topic({ ros: client, name: '/arm/telemetry/high_rate_request', messageType: 'shared_telemetry_interfaces/msg/TelemetryDemand' });
    const send = (active: boolean) => topic.publish({ client_id: this.clientId, active });
    send(true);
    const timer = setInterval(() => send(true), 1000);
    onCleanup(() => { clearInterval(timer); try { send(false); } catch { /* lease expires on disconnect */ } topic.unadvertise(); });
  });
  readonly feedbackStatus = this.telemetry.feedbackStatus;
  readonly planner = this.telemetry.planner;
  command(name: string): string {
    const command = this.telemetry.commandFor(name);
    return command ? `${command.value.toFixed(1)} ${command.mode === 1 ? 'deg' : 'RPM'}` : '--';
  }
  motorReadout(name: string): string {
    const id = this.telemetry.motorId(name);
    if (id === undefined) return 'I -- A  T -- deg C  BUS -- V / -- A';
    const motor = this.telemetry.motors()[id];
    const detail = this.telemetry.motorDetails()[id];
    return `MOTOR ANGLE ${motor?.angle?.toFixed(1) ?? '--'} deg  SPEED ${motor?.speed?.toFixed(1) ?? '--'}  MODE ${detail?.mode || '--'}  I ${motor?.current.toFixed(1) ?? '--'} A  T ${motor?.temperature.toFixed(1) ?? '--'} deg C  BUS ${detail?.busVoltage.toFixed(1) ?? '--'} V / ${detail?.busCurrent.toFixed(1) ?? '--'} A`;
  }
  motorValue(field: 'temperature' | 'current'): string {
    const motors = Object.values(this.telemetry.motors());
    if (motors.length === 0) return '--';
    return Math.max(...motors.map((motor) => field === 'current' ? Math.abs(motor.current) : motor.temperature)).toFixed(1);
  }
  value(name: string, velocity = false): string {
    if (this.telemetry.feedbackStatus() !== true) return '--';
    const value = (velocity ? this.telemetry.actualJointVelocities() : this.telemetry.actualJointAngles())?.[name];
    return value === undefined ? '--' : (value * 180 / Math.PI).toFixed(1);
  }
}
