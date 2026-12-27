# Rover Dependency Injection

Rover selects a control backend and a matching telemetry backend for ARM and
DRIVE at startup. Each subsystem can be configured independently.

```mermaid
flowchart LR
    Config["Configuration<br/>arm_backend / drive_backend"] --> Rover["Rover node<br/>selects backends"]

    subgraph Arm["ARM"]
        ArmControl["ArmBackend<br/>control interface"]
        ArmMock["Mock arm control"]
        ArmReal["Real arm control"]
        ArmMockTelemetry["Mock arm telemetry"]
        ArmRealTelemetry["Real arm telemetry"]
        ArmDriver["Arm driver"]
        ArmControl -->|mock| ArmMock
        ArmControl -->|real| ArmReal
        ArmReal --> ArmDriver
        ArmDriver -->|feedback| ArmRealTelemetry
    end

    subgraph Drive["DRIVE"]
        DriveControl["DriveBackend<br/>control interface"]
        DriveMock["Mock drive control<br/>and motor simulation"]
        DriveReal["Real drive control"]
        DriveMockTelemetry["Mock drive telemetry"]
        DriveRealTelemetry["Real drive telemetry"]
        DriveDriver["Drivetrain driver"]
        DriveControl -->|mock| DriveMock
        DriveControl -->|real| DriveReal
        DriveMock -->|simulated feedback| DriveMockTelemetry
        DriveReal --> DriveDriver
        DriveDriver -->|feedback| DriveRealTelemetry
    end

    Rover --> ArmControl
    Rover --> DriveControl
    Rover -.->|selects matching backend| ArmMockTelemetry
    Rover -.->|selects matching backend| ArmRealTelemetry
    Rover -.->|selects matching backend| DriveMockTelemetry
    Rover -.->|selects matching backend| DriveRealTelemetry

    ArmMockTelemetry --> Topics["Common telemetry topics"]
    ArmRealTelemetry --> Topics
    DriveMockTelemetry --> Topics
    DriveRealTelemetry --> Topics
    Topics --> GUI["GUI System Display"]
```

For each subsystem, Rover selects either the mock or real path, not both. The
development launch defaults to mock; the production stack defaults to real.
Selecting `disabled` disables that subsystem and its telemetry.

## High-level overview

```mermaid
flowchart LR
    Config["Configuration"] --> Rover["Rover"]
    Rover -->|mock| Mock["Mock subsystems"]
    Rover -->|real| Real["Real subsystem drivers"]
    Mock --> Telemetry["Telemetry"]
    Real --> Telemetry
    Telemetry --> GUI["GUI"]
```
