import { Service, inject } from '@angular/core';

import { ArmControlMode, ArmControlModeService } from './arm/arm-control-mode';
import { ControlCommandPublisher } from './control-command-publisher';
import { DriverControlMode, DriverControlModeService } from './drive/drive-control-mode';
import { ArmMode, DriveMode, FmaColumn, FmaStateService } from '../fma/fma-state.service';
import { RosHeartbeatMonitor } from '../ros/ros-heartbeat-monitor';

/** Coordinates local mode selection, connection state, and FMA mode requests. */
@Service()
export class ControlModeCoordinator {
  private readonly driverControlMode = inject(DriverControlModeService);
  private readonly armControlMode = inject(ArmControlModeService);
  private readonly fmaState = inject(FmaStateService);
  private readonly heartbeatMonitor = inject(RosHeartbeatMonitor);
  private readonly commandPublisher = inject(ControlCommandPublisher);

  /** Prepares the Driver request topic before this dashboard receives rover readiness. */
  prepareDriveModeRequest(): void {
    this.commandPublisher.prepareDriveModeRequest();
  }

  /** Prepares the Arm request topic before this dashboard receives rover readiness. */
  prepareArmModeRequest(): void {
    this.commandPublisher.prepareArmModeRequest();
  }

  /** Syncs the Driver selector from the first rover FMA state, or initializes it. */
  synchronizeDriveModeFromRover(): void {
    if (!this.heartbeatMonitor.roverAvailable()) return;

    const roverMode = this.currentDriveModeFromRover();
    if (roverMode) {
      if (roverMode === DriveMode.Manual || roverMode === DriveMode.Velocity) {
        this.driverControlMode.setMode(roverMode);
      }
      return;
    }

    const mode = this.driverControlMode.mode();
    this.fmaState.requestDriveMode(mode);
    this.commandPublisher.publishDriveMode(mode);
  }

  /** Selects the Driver mode and requests it from the rover when connected. */
  selectDriveMode(mode: DriverControlMode): void {
    if (mode === this.driverControlMode.mode()) return;

    this.driverControlMode.setMode(mode);

    if (!this.heartbeatMonitor.roverAvailable()) return;

    this.fmaState.requestDriveMode(mode);
    this.commandPublisher.publishDriveMode(mode);
  }

  /** Selects the Arm mode and requests it from the rover when connected. */
  selectArmMode(mode: ArmControlMode): void {
    if (mode === this.armControlMode.mode()) return;

    this.requestArmMode(mode);
  }

  /** Requests an Arm mode from the Rover even when it already matches locally. */
  requestArmMode(mode: ArmControlMode): void {
    this.armControlMode.setMode(mode);

    if (!this.heartbeatMonitor.roverAvailable()) return;

    this.fmaState.requestArmMode(mode);
    this.commandPublisher.publishArmMode(mode);
  }

  /** Disables Master Drive and requests sequential stowing via FMA STOWED mode. */
  requestArmStow(): void {
    if (this.armControlMode.enabled()) {
      this.armControlMode.disable();
    }

    if (!this.heartbeatMonitor.roverAvailable()) return;

    this.fmaState.requestArmMode(ArmMode.Stowed);
    this.commandPublisher.publishArmMode(ArmMode.Stowed);
  }

  /** Interrupts stowing and returns control authority to the selected Arm mode. */
  cancelArmStow(): void {
    this.requestArmMode(this.armControlMode.mode());
  }

  /** Returns true while FMA ARM is actively stowing or confirmed STOWED. */
  isArmStowActiveOrConfirmed(): boolean {
    const column = this.fmaState
      .columns()
      .find(
        (candidate): candidate is Extract<FmaColumn, { label: 'ARM' }> =>
          candidate.label === 'ARM',
      );
    return column?.commanded === ArmMode.Stowed || column?.confirmed === ArmMode.Stowed;
  }

  private currentDriveModeFromRover(): DriveMode | null {
    const column = this.fmaState
      .columns()
      .find(
        (candidate): candidate is Extract<FmaColumn, { label: 'DRIVE' }> =>
          candidate.label === 'DRIVE',
      );
    return column ? (column.confirmed ?? column.commanded) : null;
  }

}
