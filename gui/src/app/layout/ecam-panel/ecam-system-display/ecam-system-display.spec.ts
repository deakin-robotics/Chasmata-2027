import { ComponentFixture, TestBed } from '@angular/core/testing';

import { EcamSystemDisplay } from './ecam-system-display';
import { DriveTelemetryService } from '../../../core/drive/drive-telemetry.service';
import { ArmTelemetryService } from '../../../core/arm/telemetry/arm-telemetry.service';

describe('EcamSystemDisplay', () => {
  let component: EcamSystemDisplay;
  let fixture: ComponentFixture<EcamSystemDisplay>;

  beforeEach(async () => {
    await TestBed.configureTestingModule({
      imports: [EcamSystemDisplay],
    }).compileComponents();

    fixture = TestBed.createComponent(EcamSystemDisplay);
    component = fixture.componentInstance;
    fixture.detectChanges();
  });

  it('renders the DRIVE schematic by default', () => {
    expect(component.selectedPage()).toBe('DRIVE');
    const wheelValues = fixture.nativeElement.querySelectorAll('svg text.value') as NodeListOf<SVGTextElement>;
    expect(Array.from(wheelValues).slice(0, 4).map((value) => value.textContent?.trim()))
      .toEqual(['--', '--', '--', '--']);
    expect(fixture.nativeElement.querySelectorAll('svg text.label').length).toBe(4);
  });

  it('switches to the selected symbolic system page', () => {
    const armButton = fixture.nativeElement.querySelector(
      'button[aria-label="System page: ARM"]',
    ) as HTMLButtonElement;

    armButton.click();
    fixture.detectChanges();

    expect(component.selectedPage()).toBe('ARM');
    expect(fixture.nativeElement.textContent).toContain('MAX MOTOR TEMP');
    expect(fixture.nativeElement.textContent).not.toContain('FAULT');
  });

  it('renders drive measurements and arm planner state from telemetry', () => {
    const drive = TestBed.inject(DriveTelemetryService);
    drive.setCurrent([0, 52]);
    drive.setTemperature([0, 35]);
    drive.setJointState(['front_left_wheel_joint'], [1.25]);
    drive.setCommands(['front_left_wheel_joint'], [1.5]);
    drive.setOdometry({ pose: { pose: { position: { x: 2.5 } } }, twist: { twist: { linear: { x: 0.3 } } } });
    fixture.detectChanges();
    expect(fixture.nativeElement.textContent).toContain('35°C');
    expect(fixture.nativeElement.textContent).toContain('52 A');
    expect(fixture.nativeElement.textContent).toContain('1.25');
    expect(fixture.nativeElement.textContent).toContain('CMD 1.50 rad/s');
    expect(fixture.nativeElement.textContent).toContain('2.50 m');
    const arm = TestBed.inject(ArmTelemetryService);
    arm.setPlanner('PLANNING');
    component.selectPage({ name: 'ARM' });
    fixture.detectChanges();
    expect(fixture.nativeElement.textContent).toContain('PLANNING');
  });
});
