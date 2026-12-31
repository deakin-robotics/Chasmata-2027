# 🚙 Deakin Rover 2027

Software and operator-interface development for the Deakin Competitive Robotics Club's 2027 rover.

The project is under active development. The current focus is a browser-based Mission Control interface alongside rover-side software and documentation.

## Operations deployment

The BaseStation PC is the operations appliance. It runs the GUI, ROSbridge,
MoveIt, ECAM services, and camera gateway. Driver, Arm, and ECAM PCs open a
browser only.

```powershell
cd basestation
copy .env.example .env
# Configure ROVER_HOST.
docker compose -f docker-compose.yml up --build
```

Open `http://<base-station-lan-ip>/driver`, `/arm`, or `/ecam`. The
`basestation.local` address is optional and requires separate name resolution.

On the Rover PC, configure the drivetrain and arm before starting production.
Copy the drivetrain driver's `config/drivetrain_hardware.example.yaml` to
`config/drivetrain_hardware.yaml` and fill in the hardware settings. In
`rover/subsystems/control/arm/real/config`, copy `arm_config.example.yaml` to
`arm_config.yaml`, configure it for the commissioned arm, and place the arm
team's `robot_arm.urdf` in the same directory. Bring up the configured CAN
interface and connect the E-stop authority before starting.

See the [Rover Control production instructions](rover/rover_core/README.md)
for commissioning details and options for disabling a subsystem. Then run:

```bash
cd rover/rover_core
docker compose up --build prod
```

To continuously publish a simulated clear E-stop state, run this from a
sourced ROS terminal:

```bash
ros2 topic pub --rate 10 /estop std_msgs/msg/Bool '{data: false}'
```

Stop the publisher with `Ctrl+C`. This simulates the E-stop state; it does not
read a physical E-stop.

## Local development

On Docker Desktop, enable host networking (version 4.34 or newer). Create the
shared camera network once:

```powershell
docker network create chasmata-local-media
```

Then run each stack in its own PowerShell terminal:

**Mock rover**

```powershell
cd rover/rover_core
docker compose up --build
```

**Base station**

```powershell
cd basestation
docker compose -f docker-compose.local.yml up --build
```

**GUI**

Install dependencies on the first setup, then start the development server.

```powershell
cd gui
npm install
npm start
```

Open `http://localhost:4200`.

## 🗂️ Repository layout

```text
gui/    Browser-based operator Mission Control interface
rover/  Rover-side software
  rover_core/     Rover-wide control and orchestration
  subsystems/  Onboard subsystem software
    control/     Low-level hardware control and safety
    autonomous/  Navigation, perception, and task autonomy
    camera/      Camera stream publishing
  shared/      Shared rover-side interfaces and utilities
docs/   Project-wide documentation and competition references
```

## 🖥️ Operator GUI

The GUI is the browser-based Mission Control interface for rover operators. It provides a shared shell with dedicated Driver, Arm, and ECAM views, and is being developed alongside the rover-side control and autonomy software.

For GUI installation, development commands, architecture, and ROS integration details, see the [GUI README](gui/README.md).

## 🎛️ Control

## 🤖 Autonomy

## 📚 Project documentation

- [GUI documentation](gui/README.md)
- [Control documentation](rover/subsystems/control/README.md)
- [Autonomy documentation](rover/subsystems/autonomous/2D-Lidar/readme.md)
- [Networking](docs/networking.md)
- [Operator SOP (v0.1)](docs/operations/sop.md)
- [Operator QRH (v0.1)](docs/operations/qrh.md)

## 🚧 Status

The project is under active development. GUI, Control, and Autonomy interfaces are being developed in parallel, with rover integration and physical validation still required.
