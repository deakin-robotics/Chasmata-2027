import { Component, computed, inject } from '@angular/core';

import { ControlModeCoordinator } from '../../../../../core/control/control-mode-coordinator';
import { ArmMode, FmaColumn, FmaStateService } from '../../../../../core/fma/fma-state.service';
import { RosHeartbeatMonitor } from '../../../../../core/ros/ros-heartbeat-monitor';
import {
  StatusIndicator,
  StatusIndicatorTone,
} from '../../../../../shared/status-indicator/status-indicator';
import { TwoStepActionButton } from '../../../../../shared/two-step-action-button/two-step-action-button';

type StowDisplayStatus = {
  readonly label: string;
  readonly tone: StatusIndicatorTone;
  readonly spinner: boolean;
};

/** Provides arm preset actions such as sequential J6 → J1 stowing. */
@Component({
  selector: 'app-arm-presets-page',
  imports: [StatusIndicator, TwoStepActionButton],
  templateUrl: './presets-page.html',
  styleUrl: './presets-page.scss',
})
export class ArmPresetsPage {
  private readonly controlModeCoordinator = inject(ControlModeCoordinator);
  private readonly fmaState = inject(FmaStateService);
  private readonly heartbeatMonitor = inject(RosHeartbeatMonitor);

  readonly roverOnline = this.heartbeatMonitor.roverAvailable;
  readonly armColumn = computed(() =>
    this.fmaState
      .columns()
      .find(
        (candidate): candidate is Extract<FmaColumn, { label: 'ARM' }> =>
          candidate.label === 'ARM',
      ),
  );
  readonly isStowing = computed(() => this.armColumn()?.commanded === ArmMode.Stowed);
  readonly isStowed = computed(
    () => this.armColumn()?.confirmed === ArmMode.Stowed && !this.isStowing(),
  );
  readonly stowStatus = computed<StowDisplayStatus>(() => {
    if (!this.roverOnline()) {
      return { label: 'Offline', tone: 'neutral', spinner: false };
    }
    if (this.isStowing()) {
      return { label: 'Stowing (J6 → J1)', tone: 'info', spinner: true };
    }
    if (this.isStowed()) {
      return { label: 'Stowed', tone: 'normal', spinner: false };
    }
    return { label: 'Ready', tone: 'neutral', spinner: false };
  });

  startStow(): void {
    this.controlModeCoordinator.requestArmStow();
  }

  cancelStow(): void {
    this.controlModeCoordinator.cancelArmStow();
  }
}
