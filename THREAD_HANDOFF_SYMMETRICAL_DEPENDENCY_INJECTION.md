# Thread handoff: symmetrical dependency injection

Temporary handoff for the next chat. Read this and inspect the current checkout before making a plan. The user wants to discuss the next PR, not start coding immediately. The user may delete this handoff after the new chat has loaded it.

## Current status

- PR [#50](https://github.com/deakin-robotics/Chasmata-2027/pull/50), integrating Forrest's PR #47 arm driver with Rover, was merged into `main` on 2026-12-29. GitHub reports merge commit `3678ddfdd61afc93d94ffee1aca9e9427b70c72f` and PR head `79b257c`.
- At handoff the local checkout is still `integrate/pr47-arm-driver`, clean and at `79b257c`. The local `origin/main` was not refreshed after the merge. In the new chat, check status and fetch/pull current `main` before creating the next branch; do not assume local refs are current.
- GitHub showed no unresolved PR #50 review threads at handoff. Check current CI and any later feedback rather than assuming everything passed.
- The user explicitly requested that dependency injection be deferred to a **separate PR after #50**.

## Next PR: true, symmetrical dependency injection

The agreed direction is a real dependency injection design, closer in spirit to .NET-style composition: a composition root selects and builds dependencies, then supplies them to Rover Core through matching, explicit arm and drivetrain seams. The precise C++ API and lifecycle are not yet agreed. Inspect the code, explain options and make a plan with the user before implementation.

The motivation is to remove the asymmetry in how Rover selects and constructs its collaborators, improve substitution and make the construction boundary explicit. Preserve the established behavior and topic contracts; this is not an invitation to move mode or trajectory logic back to hardware drivers. The old handoff described the same goal; the user specifically distinguished that version from merely refactoring internal selection.

### Starting point observed in PR #50

- `rover/rover_core/include/rover/drive_backend.hpp` and `arm_backend.hpp` define separate interfaces. `rover/rover_core/src/rover/rover_node_impl.hpp` stores both as `unique_ptr`.
- `rover/rover_core/include/rover/rover_node.hpp` exposes a `make_rover_node(std::unique_ptr<DriveBackend>)` overload, plus default and `NodeOptions` overloads. There is no equivalent public arm injection overload. `RoverNode` accepts a drive pointer, but constructs its arm collaborator internally.
- `rover/rover_core/src/rover/rover_node.cpp` declares and reads `drive_backend` and `arm_backend` parameters. If no drive is supplied, it constructs mock, real or disabled drive internally. For arm, both `mock` and `real` construct the same `ArmControlBackend`; `disabled` constructs the disabled arm backend. It also uses backend selections for telemetry configuration; do not overlook those dependencies when moving composition.
- Concrete collaborators currently take `rclcpp::Node &` and, in some cases, configuration values; the Rover node itself declares/reads parameters. Node lifetime, ROS parameter overrides, construction order, and callback ownership therefore need a deliberate solution. Avoid claiming the exact final composition pattern is settled.
- `rover/rover_core/src/rover/rover_main.cpp` currently calls `make_rover_node()` and spins it. Inspect launch files, production startup, existing dependency-injection tests and both backend interfaces before choosing the new composition root and interface.
- The user wants Core, real and mock arm decoupled: Core supplies the same commands without needing to know which arm driver receives them. Distinguish the Core-side `ArmBackend` abstraction from the external mock and real arm driver nodes; mock/real being aliases of the same Core behavior is intentional after #50, not proof that separate arm policies should be reintroduced.

### Suggested planning and implementation sequence

1. Check merged `main`, working tree, current CI, repository guidance and any new changes. Create a fresh branch only when ready.
2. Map construction and ownership for arm, drivetrain, telemetry, node parameters and launch/production selection. Identify where ROS nodes, publishers and callbacks are created and destroyed.
3. Present a concrete plan for symmetrical arm and drivetrain injection, including how normal startup composes real, mock and disabled options, how test doubles are supplied, and how `NodeOptions` and parameter overrides are retained. Resolve any meaningful design choice with the user in chat; their choice dialog has been broken.
4. Implement only the agreed injection refactor, retaining external topics, configurations, existing behavior and safety logic. Avoid incidental driver or URDF changes.
5. Verify both injected collaborators are actually used, selection still works for real/mock/disabled, and arm/drivetrain combinations remain independent. Run focused meaningful tests and relevant CI/build checks, including lifecycle/ownership issues. Clearly distinguish simulated tests from hardware verification. Update docs if the public construction or launch contract changes.
6. Do not commit, push, create a PR, or merge without an explicit instruction. The user has a standing preference not to commit or push unless asked.

## Arm behavior established by PR #50

- Rover Core owns arm mode, lock/unlock, joystick routing and trajectory execution for both backends. Drivers execute commands and perform hardware or simulation safety checks; drivers should not own or know Core's mode or orientation-lock policy.
- Core sends positions and velocities to the selected driver via `/arm/driver/joint_commands`; joint state and health flow back through the existing telemetry and control status topics. Core routes `/arm/rearm` to the driver's internal rearm service. Preserve the mock/real contract and independence.
- In POSITION with orientation **locked**, MoveIt plans all six joints and Core suppresses wrist jogging. With orientation **unlocked**, MoveIt plans proximal J1-J3 while joystick input controls the wrist. Core permits nonempty subsets of proximal joints while unlocked, and requires the full six-joint set while locked. A full six-joint goal while unlocked is accepted at the ROS action admission stage but then aborted with `INVALID_JOINTS` during execution validation; no wrist part is silently discarded. Lock transitions invalidate and stop active trajectory commands before switching wrist authority.
- `/arm/ik/orientation_lock` and `/arm/ik/orientation_lock/state` coordinate lock requests and effective state between GUI/BaseStation and Rover Core. MoveIt bridge also cancels/replans on a change. The `/arm_controller/follow_joint_trajectory` action is hosted in Core.
- Manual per-joint speed settings live in Core (`arm_manual_speed_rad_s`), not independently in each driver. Goal-time tolerance defaults to three seconds. The real driver's `speed_limit_margin_rad` is a configurable driver safety setting.
- Driver stops, fresh feedback and motor safety checks remain important. Later review fixes covered Position admission, cancellation, idle timeout recovery, direction-sensitive joint-limit protection, settling setpoint refresh and direct-speed recovery. Preserve these unless the user explicitly changes requirements.

## Configuration, layout and CI

- The real deployment config template is `rover/subsystems/control/arm/real/config/arm_config.example.yaml`; the local ignored `arm_config.yaml` combines CAN interface, Core manual speeds, driver margin and broadcaster settings. The real driver's package also has its own default `config/arm_config.yaml`; mock driver config is likewise named `arm_config.yaml`. A separate single-joint bench config remains.
- Local real deployment files are untracked and ignored. The previous local `arm_manual_speed_rpm` was not read by current Core. The consolidated local config has `can0` and the active default `0.5 rad/s` per joint; treat these as local values, not verified physical commissioning.
- The user prefers `config` over `launch` for subsystem launch folders. Root devcontainer was removed; rover devcontainer is under `rover/.devcontainer`.
- Separate PR workflows exist for Rover Core, arm, drivetrain, camera, BaseStation and GUI. PR path filters evaluate the whole PR diff, not just the latest commit. BaseStation also triggers for GUI, interfaces and selected shared paths; GUI triggers for `gui/**`. Check actual workflow files before asserting exact rules.
- Team convention: **arm is a name, not an acronym**. Avoid spelling it ARM except where quoting established labels or paths.

## Verification and constraints

- PR #50 describes prior driver suites, builds and a six-joint simulated CAN run. Those results were obtained at particular earlier commits, not necessarily the final merged head. The final trajectory lock and validation commits were pushed after those runs without new tests. Verify the merged state when relevant.
- Simulation passed after installing the joint-state broadcaster and clearing a ROS discovery server setting; earlier startup failure was a runtime/environment and missing-package issue, not proof that physical hardware was required. Physical arm commissioning and testing remain pending.
- Another team owns and will supply the arm URDF. The user explicitly instructed us not to modify any URDF files. PR #50 moved existing real URDF files without content changes; verify before making claims about later changes.
- Preserve dated historical review evidence. For standalone direct `ros2 topic pub` command examples, retain the clearly marked secured bench-only context.
- Speak directly and concisely, answer the actual question first, and avoid repeatedly asking permissions already granted. User prefers questions in chat with options and a recommendation, not the broken choice UI. Do not generate a new plan while they are still discussing the design.
