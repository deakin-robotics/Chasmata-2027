import { signal, WritableSignal } from '@angular/core';
import { ComponentFixture, TestBed } from '@angular/core/testing';

import { ControlModeCoordinator } from '../../../../../core/control/control-mode-coordinator';
import { ArmMode, FmaStateService } from '../../../../../core/fma/fma-state.service';
import { RosHeartbeatMonitor } from '../../../../../core/ros/ros-heartbeat-monitor';
import { ArmPresetsPage } from './presets-page';

describe('ArmPresetsPage', () => {
  let fixture: ComponentFixture<ArmPresetsPage>;
  let roverAvailable: WritableSignal<boolean>;
  let fmaState: FmaStateService;
  let requestArmStow: ReturnType<typeof vi.fn>;
  let cancelArmStow: ReturnType<typeof vi.fn>;

  beforeEach(async () => {
    roverAvailable = signal(true);
    requestArmStow = vi.fn();
    cancelArmStow = vi.fn();

    await TestBed.configureTestingModule({
      imports: [ArmPresetsPage],
      providers: [
        FmaStateService,
        {
          provide: RosHeartbeatMonitor,
          useValue: {
            roverAvailable: roverAvailable.asReadonly(),
          },
        },
        {
          provide: ControlModeCoordinator,
          useValue: {
            requestArmStow,
            cancelArmStow,
          },
        },
      ],
    }).compileComponents();

    fmaState = TestBed.inject(FmaStateService);
    fixture = TestBed.createComponent(ArmPresetsPage);
    fixture.detectChanges();
  });

  it('requires two clicks on Stow Arm to trigger requestArmStow', () => {
    const button = fixture.nativeElement.querySelector('app-two-step-action-button button') as HTMLButtonElement;
    expect(button).toBeTruthy();

    button.click();
    fixture.detectChanges();
    expect(requestArmStow).not.toHaveBeenCalled();

    button.click();
    fixture.detectChanges();
    expect(requestArmStow).toHaveBeenCalledTimes(1);
  });

  it('shows Stowing status while STOWED is pending and cancels on a third click', () => {
    const button = fixture.nativeElement.querySelector('app-two-step-action-button button') as HTMLButtonElement;
    fmaState.requestArmMode(ArmMode.Stowed);
    fixture.detectChanges();

    expect(fixture.nativeElement.textContent).toContain('Stowing (J6 → J1)');
    expect(fixture.nativeElement.querySelector('.cancel-stow-button')).toBeFalsy();

    button.click();
    fixture.detectChanges();
    expect(cancelArmStow).toHaveBeenCalledTimes(1);
  });

  it('shows Stowed status when STOWED is confirmed', () => {
    fmaState.confirmArmMode(ArmMode.Stowed);
    fixture.detectChanges();

    expect(fixture.nativeElement.textContent).toContain('Stowed');
    expect(fixture.nativeElement.querySelector('.cancel-stow-button')).toBeFalsy();
  });

  it('disables Stow Arm when Rover is offline', () => {
    roverAvailable.set(false);
    fixture.detectChanges();

    const button = fixture.nativeElement.querySelector('app-two-step-action-button button') as HTMLButtonElement;
    expect(button.disabled).toBe(true);
    expect(fixture.nativeElement.textContent).toContain('Offline');
  });
});
