import { Service, signal, OnDestroy } from '@angular/core';

import { ArmJointState } from '../ik/arm-ik-types';

/** Stores authoritative arm feedback received from the rover. */
@Service()
export class ArmTelemetryService implements OnDestroy {
  private readonly commandLifetimeMs = 1500;
  private expiry: ReturnType<typeof setTimeout> | undefined;
  private statusExpiry: ReturnType<typeof setTimeout> | undefined;
  private readonly feedbackStatusState = signal<boolean | null>(null);
  readonly feedbackStatus = this.feedbackStatusState.asReadonly();
  private readonly plannerState = signal<string | null>(null);
  readonly planner = this.plannerState.asReadonly();
  private plannerExpiry: ReturnType<typeof setTimeout> | undefined;
  private readonly motorState = signal<Readonly<Record<number, { temperature: number; current: number; speed?: number; angle?: number }>>>({});
  readonly motors = this.motorState.asReadonly();
  private readonly motorDetailState = signal<Readonly<Record<number, { busVoltage: number; busCurrent: number; mode: string }>>>({});
  readonly motorDetails = this.motorDetailState.asReadonly();
  private readonly motorDetailExpiry = new Map<number, ReturnType<typeof setTimeout>>();
  private readonly motorExpiry = new Map<number, ReturnType<typeof setTimeout>>();
  private jointIds: Readonly<Record<string, number>> = {};
  private readonly commandState = signal<Readonly<Record<number, { mode: number; value: number }>>>({});
  readonly commands = this.commandState.asReadonly();
  private readonly commandExpiry = new Map<number, ReturnType<typeof setTimeout>>();
  private readonly trajectoryState = signal<Readonly<Record<string, number>>>({});
  private trajectoryExpiry: ReturnType<typeof setTimeout> | undefined;
  private readonly actualJointAnglesState = signal<Readonly<Record<string, number>> | null>(null);
  private readonly actualJointVelocitiesState = signal<Readonly<Record<string, number>> | null>(
    null,
  );

  readonly actualJointAngles = this.actualJointAnglesState.asReadonly();
  readonly actualJointVelocities = this.actualJointVelocitiesState.asReadonly();

  setPlanner(value: unknown): void {
    if (typeof value !== 'string' || !['PLANNING', 'EXECUTING', 'SUCCEEDED', 'CANCELED', 'FAILED'].includes(value)) return;
    this.plannerState.set(value === 'FAILED' ? null : value);
    if (this.plannerExpiry) clearTimeout(this.plannerExpiry);
    this.plannerExpiry = setTimeout(() => this.clearPlanner(), 20000);
  }

  clearPlanner(): void {
    if (this.plannerExpiry) clearTimeout(this.plannerExpiry);
    this.plannerExpiry = undefined;
    this.plannerState.set(null);
  }

  setFeedbackStatus(active: unknown, fresh: unknown): void {
    if (typeof active !== 'boolean' || typeof fresh !== 'boolean') return;
    this.feedbackStatusState.set(active && fresh);
    if (this.statusExpiry) clearTimeout(this.statusExpiry);
    this.statusExpiry = setTimeout(() => { this.feedbackStatusState.set(null); }, 2000);
  }

  setJointMapping(names: unknown, ids: unknown): void {
    if (!Array.isArray(names) || !Array.isArray(ids) || names.length !== ids.length) return;
    const mapping: Record<string, number> = {};
    names.forEach((name, index) => {
      if (typeof name === 'string' && typeof ids[index] === 'number') mapping[name] = ids[index];
    });
    this.jointIds = mapping;
  }

  commandFor(name: string): { mode: number; value: number } | undefined {
    const trajectory = this.trajectoryState()[name];
    if (trajectory !== undefined) return { mode: 1, value: trajectory * 180 / Math.PI };
    return this.commandState()[this.jointIds[name]];
  }

  setTrajectory(names: unknown, positions: unknown, ageMs: unknown = 0): void {
    if (!Array.isArray(names) || !Array.isArray(positions) || names.length !== positions.length) return;
    if (names.length === 0) {
      this.clearTrajectory();
      return;
    }
    const remainingMs = this.remainingCommandLifetime(ageMs);
    if (remainingMs === null) return;
    if (remainingMs === 0) { this.clearTrajectory(); return; }
    const values: Record<string, number> = {};
    names.forEach((name, index) => {
      const value = positions[index];
      if (typeof name === 'string' && typeof value === 'number' && Number.isFinite(value)) values[name] = value;
    });
    if (!Object.keys(values).length) return;
    this.trajectoryState.set(values);
    if (this.trajectoryExpiry) clearTimeout(this.trajectoryExpiry);
    this.trajectoryExpiry = setTimeout(() => this.clearTrajectory(), remainingMs);
  }

  setCommand(id: unknown, mode: unknown, value: unknown, ageMs: unknown = 0): void {
    if (typeof id !== 'number' || !Number.isInteger(id) || id <= 0 ||
        typeof mode !== 'number' || ![0, 1, 2].includes(mode) ||
        typeof value !== 'number' || !Number.isFinite(value)) return;
    if (mode === 0) {
      this.clearCommand(id);
      return;
    }
    const remainingMs = this.remainingCommandLifetime(ageMs);
    if (remainingMs === null) return;
    if (remainingMs === 0) { this.clearCommand(id); return; }
    const previous = this.commandExpiry.get(id);
    if (previous) clearTimeout(previous);
    this.commandState.update((values) => ({ ...values, [id]: { mode, value } }));
    this.commandExpiry.set(id, setTimeout(() => {
      this.clearCommand(id);
    }, remainingMs));
  }

  private remainingCommandLifetime(ageMs: unknown): number | null {
    if (typeof ageMs !== 'number' || !Number.isFinite(ageMs) || ageMs < 0) return null;
    return Math.max(0, this.commandLifetimeMs - ageMs);
  }

  private clearTrajectory(): void {
    if (this.trajectoryExpiry) clearTimeout(this.trajectoryExpiry);
    this.trajectoryExpiry = undefined;
    this.trajectoryState.set({});
  }

  private clearCommand(id: number): void {
    const previous = this.commandExpiry.get(id);
    if (previous) clearTimeout(previous);
    this.commandState.update((values) => { const next = { ...values }; delete next[id]; return next; });
    this.commandExpiry.delete(id);
  }

  setMotorStatus(id: unknown, temperature: unknown, current: unknown, speed?: unknown, angle?: unknown): void {
    if (typeof id !== 'number' || !Number.isInteger(id) || id <= 0 ||
        typeof temperature !== 'number' || !Number.isFinite(temperature) ||
        typeof current !== 'number' || !Number.isFinite(current)) return;
    const sample: { temperature: number; current: number; speed?: number; angle?: number } = { temperature, current };
    if (typeof speed === 'number' && Number.isFinite(speed)) sample.speed = speed;
    if (typeof angle === 'number' && Number.isFinite(angle)) sample.angle = angle;
    this.motorState.update((values) => ({ ...values, [id]: sample }));
    const previous = this.motorExpiry.get(id);
    if (previous) clearTimeout(previous);
    this.motorExpiry.set(id, setTimeout(() => {
      this.motorState.update((values) => {
        const next = { ...values };
        delete next[id];
        return next;
      });
      this.motorExpiry.delete(id);
    }, 2500));
  }

  setMotorDetail(id: unknown, voltage: unknown, current: unknown, mode: unknown): void {
    if (typeof id !== 'number' || !Number.isInteger(id) || id <= 0 ||
        typeof voltage !== 'number' || !Number.isFinite(voltage) ||
        typeof current !== 'number' || !Number.isFinite(current) || typeof mode !== 'string') return;
    this.motorDetailState.update(values => ({ ...values, [id]: { busVoltage: voltage, busCurrent: current, mode } }));
    const previous = this.motorDetailExpiry.get(id);
    if (previous) clearTimeout(previous);
    this.motorDetailExpiry.set(id, setTimeout(() => {
      this.motorDetailState.update(values => { const next = { ...values }; delete next[id]; return next; });
      this.motorDetailExpiry.delete(id);
    }, 2500));
  }

  motorId(name: string): number | undefined { return this.jointIds[name]; }

  /** Applies one valid JointState sample from the rover. */
  setJointState(state: ArmJointState): void {
    if (state.names.length !== state.positions.length || state.names.length === 0) return;

    const positions = Object.fromEntries(
      state.names
        .map((name, index) => [name, state.positions[index]] as const)
        .filter(([name, position]) => name && Number.isFinite(position)),
    );

    if (Object.keys(positions).length === 0) return;

    if (this.expiry) clearTimeout(this.expiry);
    this.expiry = setTimeout(() => {
      this.actualJointAnglesState.set(null);
      this.actualJointVelocitiesState.set(null);
      this.expiry = undefined;
    }, 1000);

    this.actualJointAnglesState.set(positions);

    if (state.velocities && state.velocities.length === state.names.length) {
      const velocities: Record<string, number> = {};
      state.names.forEach((name, index) => {
        const velocity = state.velocities?.[index];
        if (name && velocity !== undefined && Number.isFinite(velocity)) {
          velocities[name] = velocity;
        }
      });

      this.actualJointVelocitiesState.set(velocities);
    } else {
      this.actualJointVelocitiesState.set(null);
    }
  }

  /** Clears feedback when the ROS connection is lost. */
  clear(): void {
    if (this.expiry) clearTimeout(this.expiry);
    this.expiry = undefined;
    if (this.statusExpiry) clearTimeout(this.statusExpiry);
    this.statusExpiry = undefined;
    this.feedbackStatusState.set(null);
    for (const timer of this.motorDetailExpiry.values()) clearTimeout(timer);
    this.motorDetailExpiry.clear();
    this.motorDetailState.set({});
    for (const timer of this.motorExpiry.values()) clearTimeout(timer);
    this.motorExpiry.clear();
    this.motorState.set({});
    for (const timer of this.commandExpiry.values()) clearTimeout(timer);
    this.commandExpiry.clear();
    this.commandState.set({});
    if (this.trajectoryExpiry) clearTimeout(this.trajectoryExpiry);
    this.trajectoryExpiry = undefined;
    this.trajectoryState.set({});
    this.jointIds = {};
    this.actualJointAnglesState.set(null);
    this.actualJointVelocitiesState.set(null);
  }

  ngOnDestroy(): void { this.clear(); this.clearPlanner(); }
}
