# Rover dependency injection

Rover receives arm and drive factories through `make_rover_node(options, factories)`.
Each factory receives the constructed ROS node and its subsystem configuration. It
returns an owned backend and telemetry settings. Rover owns both backends until
shutdown and uses their interfaces for mode requests and joystick input.

`production_backend_factories()` selects mock, real or disabled independently
from the existing ROS parameters. Callers can replace either factory for a test
or another integration. Factories must be present and return a backend. The
returned telemetry settings control whether subsystem health is monitored and
whether real hardware checks are required.

For the arm, mock and real selections use the same Core arm behavior. The
separate driver node executes the commands. Launch configuration selects the
mock driver for development, while production starts the real driver separately.
