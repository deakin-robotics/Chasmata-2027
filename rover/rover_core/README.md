# Rover Control

`rover` is the rover-side control and orchestration package. It handles operator
requests, FMA state, arm and drive control, and the rover heartbeat. The stack
also launches Rover ECAM aggregation and ROSbridge. Mock backends provide
simulation for GUI development; real backends connect to the subsystem drivers.

Drive mode requests and validated joystick input use a drive backend. The default
backend confirms valid mode requests after the configured mock delay. C++ callers
can inject another `DriveBackend` through `make_rover_node`; its mode result
determines whether Rover Control confirms or rejects the pending request.

Arm control uses one shared Rover Core behavior for both the mock and real
drivers. Rover Core owns modes, orientation lock, joystick routing and
trajectory handling. It sends joint position targets in radians and velocity
setpoints in radians per second through `/arm/driver/joint_commands`. The
selected driver executes those commands and reports joint feedback and health.
Copy `config/arm_manual.example.yaml` to configure six positive Manual speed
limits in radians per second, within the commissioned joint limits; pass its
path as `arm_manual_config:=<path>`. The real driver launch starts the
joint-state broadcaster; Rover Core hosts `/arm_controller/follow_joint_trajectory`.
Use Rover Core's `/arm/rearm` service (also called by the GUI's Clear Faults
button) to rearm the selected driver; mode selection remains a separate action.
Development uses the mock driver by default; production uses the real one.

For an isolated ROS-domain integration check with a simulated CAN bus and the
real arm driver backend, source the workspace and run:

```bash
ROS_DOMAIN_ID=196 python3 rover/rover_core/test/position_stack_sim.py
ROS_DOMAIN_ID=196 python3 rover/rover_core/test/position_stack_sim.py --full
```

The default test uses one simulated joint; `--full` exercises all six,
including independent wrist control during an unlocked trajectory. Both enable
motion only in a temporary simulator profile and do not connect to hardware.

Run the development stack with:

```bash
docker compose up --build
```

For the production stack, configure the drivetrain as described in its README.
In `rover/subsystems/control/arm/real/config`, create these local, untracked files:

- `arm_hardware.yaml`: copy `arm_hardware.example.yaml` and set the actual,
  already configured SocketCAN interface.
- `arm_manual.yaml`: copy `rover/rover_core/config/arm_manual.example.yaml` and
  set the six commissioned Manual speeds in radians per second.
- `arm_driver.yaml`: copy the arm driver's `config/arm_driver.yaml` and set the
  commissioned outward-speed margin in radians.
- `robot_arm.urdf` and `arm_controllers.yaml`: copy the arm driver's URDF and
  joint-state broadcaster YAML, then use the arm team's commissioned values.
  Motion is disabled in the supplied URDF. The real driver does not start a
  trajectory controller; Rover Core streams trajectory setpoints to the shared
  driver command topic.

For a first setup, run from the repository root, then edit the copied files:

```bash
cp rover/subsystems/control/arm/real/config/arm_hardware.example.yaml rover/subsystems/control/arm/real/config/arm_hardware.yaml
cp rover/rover_core/config/arm_manual.example.yaml rover/subsystems/control/arm/real/config/arm_manual.yaml
cp rover/subsystems/control/arm/real/chasmata_arm_real_driver/config/arm_driver.yaml rover/subsystems/control/arm/real/config/arm_driver.yaml
cp rover/subsystems/control/arm/real/chasmata_arm_real_driver/urdf/robot_arm.urdf rover/subsystems/control/arm/real/config/robot_arm.urdf
cp rover/subsystems/control/arm/real/chasmata_arm_real_driver/config/arm_controllers.yaml rover/subsystems/control/arm/real/config/arm_controllers.yaml
```

Connect the real E-stop authority that continuously publishes `/estop`, and
bring up the CAN interface using the verified bitrate before starting the
stack. See the arm driver README for commissioning and stop arrangements.
From `rover/rover_core`, run:

```bash
docker compose up --build prod
```

Production starts the real drivetrain and arm backends, the arm driver and
the SocketCAN bridge. It does not configure the CAN interface or provide the
E-stop authority. Use `/arm/rearm` through Rover Core (or the GUI Clear Faults
button) to rearm the driver when required, then select the desired arm mode. Synthetic camera feeds run in
development; the production stack does not yet start cameras.

For an isolated hardware test, set `DRIVE_BACKEND` or `ARM_BACKEND` to
`disabled` before starting production. Both default to `real`. A disabled
subsystem rejects its mode requests and publishes no simulated hardware data;
its driver and configuration checks are skipped. For example, in PowerShell:

```powershell
# Arm only
$env:DRIVE_BACKEND = 'disabled'
docker compose up --build prod

# Drivetrain only (use a new terminal, or clear DRIVE_BACKEND first)
$env:ARM_BACKEND = 'disabled'
docker compose up --build prod
```

Set both variables to `disabled` to run Rover Control with neither subsystem.
Remove the environment variables or set them to `real` for the whole rover;
PowerShell environment variables persist in the current terminal. The real arm
still needs its configured CAN interface and live E-stop authority. Cameras
require their separate production startup.
Full trigger input uses the configured bench RPM cap, converted using the YAML gear ratio.
Velocity mode uses the wheel radius and separation from the same YAML. Enable and
configure bench motion as described in the drivetrain driver README before testing.
The serial device in the YAML must be a USB serial device (`ttyUSB` or `ttyACM`).
