import { ComponentFixture, TestBed } from '@angular/core/testing';

import { ArmControlPanel } from './arm-control-panel';

describe('ArmControlPanel', () => {
  let fixture: ComponentFixture<ArmControlPanel>;

  beforeEach(async () => {
    await TestBed.configureTestingModule({
      imports: [ArmControlPanel],
    }).compileComponents();

    fixture = TestBed.createComponent(ArmControlPanel);
    fixture.detectChanges();
  });

  it('should render the Master page by default', () => {
    expect(fixture.nativeElement.textContent).toContain('Master Drive');
    expect(fixture.nativeElement.querySelector('app-arm-master-page')).toBeTruthy();
  });

  it('should render the Master and Presets tabs', () => {
    const tabElements = fixture.nativeElement.querySelectorAll(
      '.tab-button',
    ) as NodeListOf<HTMLElement>;
    const tabs = Array.from(tabElements).map((tab) => tab.textContent.trim());

    expect(tabs).toEqual(['Master', 'Presets']);
  });

  it('should switch to the Presets page when the Presets tab is clicked', () => {
    const tabElements = fixture.nativeElement.querySelectorAll(
      '.tab-button',
    ) as NodeListOf<HTMLElement>;
    tabElements[1].click();
    fixture.detectChanges();

    expect(fixture.nativeElement.querySelector('app-arm-presets-page')).toBeTruthy();
    expect(fixture.nativeElement.querySelector('app-arm-master-page')).toBeFalsy();
  });
});
