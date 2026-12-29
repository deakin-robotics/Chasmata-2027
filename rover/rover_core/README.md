# Rover Control

`rover` is the rover-side control and orchestration package. It handles operator
requests, FMA state, arm and drive control, and the rover heartbeat. The stack
also launches Rover ECAM aggregation and ROSbridge. Mock backends provide
simulation for GUI development; real backends connect to the subsystem drivers.

Drive mode requests and validated joystick input use a drive backend. The default
backend confirms valid mode requests after the configured mock delay. C++ callers can supply arm and drive factories through `make_rover_node`. Each
factory receives the Rover node and subsystem configuration, then returns an
owned backend and its telemetry settings. `production_backend_factories()`
provides the normal selections and can be customized for individual subsystems.

Arm control uses one shared Rover Core behavior for both the mock and real
drivers. Rover Core owns modes, orientation lock, joystick routing and
trajectory handling. It sends joint position targets in radians and velocity
setpoints in radians per second through `/arm/driver/joint_commands`. The
selected driver executes those commands and reports joint feedback and health.
Copy `config/arm_manual.example.yaml` to configure six positive Manual speed
limits in radians per second, within the commissioned joint limits; pass its
path as `arm_config:=<path>`. The real driver launch starts the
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
In `rover/subsystems/control/arm/real/config`, create one local, untracked
`arm_config.yaml` from `arm_config.example.yaml`. Set the commissioned CAN
interface, Manual speeds in radians per second, outward-speed margin, and
joint-state broadcaster settings there. Also place the arm team's supplied
`robot_arm.urdf` in that directory. The real driver does not start a trajectory
controller; Rover Core streams trajectory setpoints to the shared driver
command topic.

For a first setup, run from the repository root, then edit the copied file:

```bash
cp rover/subsystems/control/arm/real/config/arm_config.example.yaml rover/subsystems/control/arm/real/config/arm_config.yaml
```

If upgrading an existing setup, transfer the commissioned CAN interface,
controller settings, and outward-speed margin into `arm_config.yaml`. Set
`arm_manual_speed_rad_s` using the current parameter name and radians-per-second
units; the old local `arm_manual_speed_rpm` setting was not consumed by Rover
Core. `arm_real_controller` settings are not used because Rover Core hosts the
trajectory action server and the real driver launch only starts the joint-state
broadcaster.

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
