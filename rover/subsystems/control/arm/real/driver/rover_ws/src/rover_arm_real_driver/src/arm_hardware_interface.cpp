#include "rover_arm_real_driver/arm_hardware_interface.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

#include <pluginlib/class_list_macros.hpp>
#include <rclcpp/rclcpp.hpp>
#include <urdf/model.h>

namespace rover_arm_real_driver {
namespace {

constexpr double TWO_PI = 6.28318530717958647692;
constexpr double PI = 3.14159265358979323846;
constexpr double DEGREES_TO_RADIANS = PI / 180.0;
constexpr double RPM_TO_RADIANS_PER_SECOND = TWO_PI / 60.0;
constexpr auto COMMAND_TIMEOUT = std::chrono::milliseconds(250);
constexpr auto CONTROL_LEASE_TIMEOUT = std::chrono::milliseconds(500);
constexpr auto ESTOP_TIMEOUT = std::chrono::milliseconds(500);
constexpr auto RECOVERY_DWELL = std::chrono::milliseconds(500);
constexpr auto FEEDBACK_TIMEOUT = std::chrono::milliseconds(250);
constexpr double DIRECT_SPEED_LIMIT_MARGIN_RADIANS = 0.02;
constexpr double COUNTS_PER_RADIAN = 16384.0 / TWO_PI;

double motor_counts(const JointInfo &joint, double position, int32_t origin) {
  return origin + (position - joint.folded_reference) *
                      joint.turns_per_joint_turn * COUNTS_PER_RADIAN;
}

bool fits_count(double value) {
  return value >= std::numeric_limits<int32_t>::min() &&
         value <= std::numeric_limits<int32_t>::max();
}

std::optional<double> normalize_encoder_angle(double angle_degrees,
                                              double lower_limit,
                                              double upper_limit,
                                              double reference_position,
                                              bool reference_known) {
  double wrapped_angle = std::fmod(angle_degrees * DEGREES_TO_RADIANS, TWO_PI);
  if (wrapped_angle < 0.0) {
    wrapped_angle += TWO_PI;
  }

  const auto first_turn =
      static_cast<long>(std::ceil((lower_limit - wrapped_angle) / TWO_PI));
  const auto last_turn =
      static_cast<long>(std::floor((upper_limit - wrapped_angle) / TWO_PI));
  if (first_turn > last_turn) {
    return std::nullopt;
  }
  if (!reference_known && first_turn != last_turn) {
    // A wrapped encoder value cannot identify which turn the joint occupies
    // when more than one value fits the limits. Never guess from zero at
    // startup; wait for an unambiguous reading or an established reference.
    return std::nullopt;
  }

  double closest_position = 0.0;
  double closest_distance = std::numeric_limits<double>::max();
  for (long turn = first_turn; turn <= last_turn; ++turn) {
    const double candidate = wrapped_angle + turn * TWO_PI;
    const double distance = std::abs(candidate - reference_position);
    if (distance < closest_distance) {
      closest_position = candidate;
      closest_distance = distance;
    }
  }
  return closest_position;
}

} // namespace

// NEW SIGNATURE - use HardwareComponentInterfaceParams [1]
hardware_interface::CallbackReturn ArmHardwareInterface::on_init(
    const hardware_interface::HardwareComponentInterfaceParams &params) {
  RCLCPP_INFO(rclcpp::get_logger("ArmHardwareInterface"), "Initializing...");

  // Call parent on_init with new Jazzy signature [6]
  if (hardware_interface::SystemInterface::on_init(params) !=
      hardware_interface::CallbackReturn::SUCCESS) {
    return hardware_interface::CallbackReturn::ERROR;
  }

  // Extract HardwareInfo from params
  const hardware_interface::HardwareInfo &info = params.hardware_info;
  urdf::Model robot_model;
  if (!robot_model.initString(info.original_xml)) {
    RCLCPP_ERROR(rclcpp::get_logger("ArmHardwareInterface"),
                 "Unable to parse robot_description for joint limits");
    return hardware_interface::CallbackReturn::ERROR;
  }

  // Read CAN interface name from URDF <param>
  if (info.hardware_parameters.count("can_interface") == 0) {
    RCLCPP_ERROR(rclcpp::get_logger("ArmHardwareInterface"),
                 "Missing 'can_interface' parameter");
    return hardware_interface::CallbackReturn::ERROR;
  }
  can_interface_ = info.hardware_parameters.at("can_interface");
  RCLCPP_INFO(rclcpp::get_logger("ArmHardwareInterface"), "CAN interface: %s",
              can_interface_.c_str());

  const auto enabled = info.hardware_parameters.find("motion_enabled");
  if (enabled != info.hardware_parameters.end() && enabled->second != "true" &&
      enabled->second != "false") {
    RCLCPP_ERROR(rclcpp::get_logger("ArmHardwareInterface"),
                 "motion_enabled must be true or false");
    return hardware_interface::CallbackReturn::ERROR;
  }
  motion_enabled_ =
      enabled != info.hardware_parameters.end() && enabled->second == "true";
  if (info.joints.empty())
    return hardware_interface::CallbackReturn::ERROR;

  // Initialize joints from URDF
  joints_.clear();
  for (const auto &joint : info_.joints) {
    JointInfo joint_info;
    joint_info.name = joint.name;

    bool has_position_limits = false;
    for (const auto &command_interface : joint.command_interfaces) {
      if (command_interface.name != hardware_interface::HW_IF_POSITION) {
        continue;
      }
      try {
        joint_info.position_min = std::stod(command_interface.min);
        joint_info.position_max = std::stod(command_interface.max);
      } catch (const std::exception &e) {
        RCLCPP_ERROR(rclcpp::get_logger("ArmHardwareInterface"),
                     "Missing or invalid position limits for joint %s: %s",
                     joint.name.c_str(), e.what());
        return hardware_interface::CallbackReturn::ERROR;
      }
      has_position_limits = joint_info.position_min <= joint_info.position_max;
    }
    if (!has_position_limits) {
      const auto model_joint = robot_model.getJoint(joint.name);
      if (!model_joint || !model_joint->limits)
        return hardware_interface::CallbackReturn::ERROR;
      joint_info.position_min = model_joint->limits->lower;
      joint_info.position_max = model_joint->limits->upper;
    }

    const auto urdf_joint = robot_model.getJoint(joint.name);
    if (!urdf_joint || !urdf_joint->limits) {
      RCLCPP_ERROR(rclcpp::get_logger("ArmHardwareInterface"),
                   "Missing URDF velocity limit for joint %s",
                   joint.name.c_str());
      return hardware_interface::CallbackReturn::ERROR;
    }
    joint_info.max_velocity = urdf_joint->limits->velocity;
    if (!std::isfinite(joint_info.max_velocity) ||
        joint_info.max_velocity <= 0.0) {
      RCLCPP_ERROR(rclcpp::get_logger("ArmHardwareInterface"),
                   "max_velocity for joint %s must be finite and positive",
                   joint.name.c_str());
      return hardware_interface::CallbackReturn::ERROR;
    }

    // Read CAN ID for this joint from URDF
    std::string can_id_param = joint.name + "_can_id";
    if (info.hardware_parameters.count(can_id_param) == 0) {
      RCLCPP_ERROR(rclcpp::get_logger("ArmHardwareInterface"),
                   "Missing CAN ID parameter for joint: %s",
                   joint.name.c_str());
      return hardware_interface::CallbackReturn::ERROR;
    }

    try {
      joint_info.can_id =
          std::stoul(info.hardware_parameters.at(can_id_param), nullptr, 0);
    } catch (const std::exception &e) {
      RCLCPP_ERROR(rclcpp::get_logger("ArmHardwareInterface"),
                   "Invalid CAN ID for joint %s: %s", joint.name.c_str(),
                   e.what());
      return hardware_interface::CallbackReturn::ERROR;
    }

    if (!std::isfinite(joint_info.position_min) ||
        !std::isfinite(joint_info.position_max) ||
        joint_info.position_min >= joint_info.position_max ||
        joint_info.can_id < 1 || joint_info.can_id > 0x7FE ||
        joint_info.can_id == 0xFF ||
        std::any_of(joints_.begin(), joints_.end(),
                    [&](const JointInfo &other) {
                      return other.can_id == joint_info.can_id ||
                             other.name == joint_info.name;
                    })) {
      RCLCPP_ERROR(rclcpp::get_logger("ArmHardwareInterface"),
                   "Invalid limits or duplicate/reserved CAN ID");
      return hardware_interface::CallbackReturn::ERROR;
    }
    const auto folded =
        info.hardware_parameters.find(joint.name + "_folded_reference_rad");
    if (folded != info.hardware_parameters.end()) {
      try {
        joint_info.folded_reference = std::stod(folded->second);
      } catch (const std::exception &) {
        return hardware_interface::CallbackReturn::ERROR;
      }
      if (!std::isfinite(joint_info.folded_reference) ||
          joint_info.folded_reference < joint_info.position_min ||
          joint_info.folded_reference > joint_info.position_max)
        return hardware_interface::CallbackReturn::ERROR;
      joint_info.folded_reference_configured = true;
    }
    const auto scale = info.hardware_parameters.find(
        joint.name + "_motor_turns_per_joint_turn");
    if (scale != info.hardware_parameters.end()) {
      try {
        size_t end;
        joint_info.turns_per_joint_turn = std::stod(scale->second, &end);
        if (end != scale->second.size())
          return hardware_interface::CallbackReturn::ERROR;
      } catch (const std::exception &) {
        return hardware_interface::CallbackReturn::ERROR;
      }
      const double max_motor_rpm = joint_info.max_velocity *
          std::abs(joint_info.turns_per_joint_turn) / RPM_TO_RADIANS_PER_SECOND;
      if (!joint_info.folded_reference_configured ||
          !std::isfinite(joint_info.turns_per_joint_turn) ||
          joint_info.turns_per_joint_turn == 0 ||
          !fits_count(static_cast<float>(max_motor_rpm) * 100.0f)) {
        RCLCPP_ERROR(rclcpp::get_logger("ArmHardwareInterface"),
                     "Invalid folded reference or motor scaling for %s", joint.name.c_str());
        return hardware_interface::CallbackReturn::ERROR;
      }
      joint_info.capture_folded_origin = true;
    }
    if (!joints_.empty() &&
        joint_info.capture_folded_origin != joints_.front().capture_folded_origin) {
      RCLCPP_ERROR(rclcpp::get_logger("ArmHardwareInterface"),
                   "Folded motor calibration requires scaling for every configured joint");
      return hardware_interface::CallbackReturn::ERROR;
    }
    joints_.push_back(joint_info);
    RCLCPP_INFO(rclcpp::get_logger("ArmHardwareInterface"),
                "Initialized joint '%s' with CAN ID 0x%02X", joint.name.c_str(),
                joint_info.can_id);
  }

  // Create Motor driver instance
  motor_driver_ = std::make_unique<Motor>();

  RCLCPP_INFO(rclcpp::get_logger("ArmHardwareInterface"),
              "ArmHardwareInterface initialized with %lu joints",
              joints_.size());

  return hardware_interface::CallbackReturn::SUCCESS;
}

// Rest of the implementation remains the same...

hardware_interface::CallbackReturn ArmHardwareInterface::on_configure(
    const rclcpp_lifecycle::State & /*previous_state*/) {
  RCLCPP_INFO(rclcpp::get_logger("ArmHardwareInterface"), "Configuring...");
  node_ = this->get_node();
  ensure_estop_subscription(node_);
  return hardware_interface::CallbackReturn::SUCCESS;
}

hardware_interface::CallbackReturn ArmHardwareInterface::on_activate(
    const rclcpp_lifecycle::State & /*previous_state*/) {
  RCLCPP_INFO(rclcpp::get_logger("ArmHardwareInterface"), "Activating...");

  std::lock_guard<std::mutex> lock(lifecycle_mutex_);
  active_ = false;

  // IMPORTANT: do NOT create a private node here. A node created inside a
  // ros2_control plugin is never added to any executor, so its subscription
  // callbacks (from /socketcan_bridge/rx and /arm/direct_drive) would never
  // fire. Instead, use the node that controller_manager already owns and spins.
  auto node = this->get_node();
  node_ = node;
  ensure_estop_subscription(node);

  // Talk to nobleo_socketcan_bridge. Its node is named "socketcan_bridge"
  // and it publishes received frames on "~/rx" (-> /socketcan_bridge/rx) and
  // sends frames arriving on "~/tx" (-> /socketcan_bridge/tx).
  can_pub_ = node->create_publisher<can_msgs::msg::Frame>(
      "/socketcan_bridge/tx", rclcpp::QoS(100));

  can_sub_ = node->create_subscription<can_msgs::msg::Frame>(
      "/socketcan_bridge/rx", rclcpp::QoS(100),
      [this](const can_msgs::msg::Frame &msg) {
        this->can_frame_callback(msg);
      });

  // Telemetry exposed from rover_arm_interfaces (topic names match old motor_node)
  stat1_pub_ = node->create_publisher<rover_arm_interfaces::msg::MotorStat1>(
      "/motor_stat_1", rclcpp::QoS(100));
  stat2_pub_ = node->create_publisher<rover_arm_interfaces::msg::MotorStat2>(
      "/motor_stat_2", rclcpp::QoS(100));
  status_pub_ =
      node->create_publisher<shared_telemetry_interfaces::msg::ArmControlStatus>(
          "/arm/control/status",
          rclcpp::QoS(rclcpp::KeepLast(1)).reliable().transient_local());
  rover_telemetry_pub_ = node->create_publisher<rover_arm_interfaces::msg::ArmTelemetry>("/arm/telemetry/rover", 10);
  gui_telemetry_pub_ = node->create_publisher<rover_arm_interfaces::msg::ArmTelemetry>("/arm/telemetry/gui", 10);
  high_rate_enabled_ = false;
  high_rate_sub_ = node->create_subscription<std_msgs::msg::Bool>("/arm/driver/high_rate_enabled", 10,
      [this](const std_msgs::msg::Bool & message) { high_rate_enabled_ = message.data; });
  ecam_reporter_ = std::make_unique<shared_ecam_alerts::Reporter>(*node, "arm-faults");

  // Direct commands are latched per joint and sent by write(), so controller
  // positions cannot overwrite them on the next control iteration.
  direct_drive_sub_ =
      node->create_subscription<rover_arm_real_driver::msg::DirectDrive>(
          "/arm/direct_drive", rclcpp::QoS(32),
          [this](const rover_arm_real_driver::msg::DirectDrive &msg) {
            this->direct_drive_callback(msg);
          });

  control_lease_sub_ = node->create_subscription<std_msgs::msg::UInt64>(
      "/arm/control/lease", rclcpp::QoS(10), [this](const std_msgs::msg::UInt64 &msg) {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        if (active_ && !fault_latched_ && control_owner_ != 0 && msg.data == control_request_id_)
          last_control_lease_ = std::chrono::steady_clock::now();
      });

  for (auto &joint : joints_) {
    joint.direct_mode = rover_arm_real_driver::msg::DirectDrive::CONTROLLER;
    joint.direct_value = 0.0;
    joint.has_position_feedback = false;
    joint.has_pending_status1 = false;
    joint.has_motor_status2 = false;
    joint.motor_faulted = false;
  }
  motion_inhibited_ = true;
  fault_latched_ = true;
  control_fault_latched_ = false;
  can_fault_latched_ = false;
  encoder_fault_latched_ = false;
  fault_reason_ = "startup: explicit rearm required";
  ever_ready_ = false;
  healthy_since_ = {};
  estop_state_received_ = false;
  for (auto &joint : joints_) {
    joint.has_encoder_turn_reference = false;
    joint.folded_confirmed = false;
    joint.pending_feedback_time = {};
    joint.folded_motor_count.reset();
    joint.multi_turn_time = {};
  }
  trajectory_rearm_ready_ = false;
  trajectory_goal_active_ = false;
  control_owner_ = 0;
  trajectory_approved_ = false;
  active_trajectory_ids_.clear();
  publish_status();

  // Motors retain their last speed command if this process exits abruptly.
  // Stop them before the control loop starts; do not clear a motor fault here.
  for (const auto &joint : joints_) {
    send_frame(motor_driver_->speed_control(joint.can_id, 0.0f));
  }

  rearm_service_ = node->create_service<std_srvs::srv::Trigger>(
      "/arm/rearm",
      [this](const std_srvs::srv::Trigger::Request::SharedPtr,
             std_srvs::srv::Trigger::Response::SharedPtr response) {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        const auto now = std::chrono::steady_clock::now();
        response->success = false;
        if (!active_ || !motion_enabled_) {
          response->message = "Motion disabled: commission hardware before "
                              "enabling motion_enabled";
        } else if (!estop_clear(now) || !all_feedback_fresh(now) ||
                   !all_motor_status_safe(now) ||
                   healthy_since_ == std::chrono::steady_clock::time_point{} ||
                   now - healthy_since_ < RECOVERY_DWELL) {
          response->message =
              "Need clear E-stop heartbeat and 500 ms of healthy feedback";
        } else if (trajectory_goal_active_ ||
                   std::any_of(joints_.begin(), joints_.end(),
                               [](const JointInfo &joint) {
                                 return std::abs(joint.velocity) > 0.05;
                               })) {
          response->message = "Cancel trajectories and mechanically stabilize "
                              "the arm before rearming";
        } else {
          fault_latched_ = false;
          control_fault_latched_ = false;
          can_fault_latched_ = false;
          encoder_fault_latched_ = false;
          fault_reason_.clear();
          control_owner_ = 0;
          control_request_id_ = 0;
          trajectory_approved_ = false;
          motion_inhibited_ = true;
          trajectory_rearm_ready_ = true;
          for (auto &joint : joints_) {
            joint.estop_hold_position = joint.position;
            joint.last_position_command = joint.position;
            joint.direct_mode = rover_arm_real_driver::msg::DirectDrive::CONTROLLER;
            joint.direct_value = 0;
          }
          response->success = true;
          response->message = "Rearmed at measured pose; send a new command";
        }
        publish_status();
      });

  handoff_service_ = node->create_service<rover_arm_real_driver::srv::ArmHandoff>(
      "/arm/control/handoff",
      [this](const rover_arm_real_driver::srv::ArmHandoff::Request::SharedPtr request,
             rover_arm_real_driver::srv::ArmHandoff::Response::SharedPtr response) {
        using Handoff = rover_arm_real_driver::srv::ArmHandoff::Request;
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        const auto now = std::chrono::steady_clock::now();
        response->success = false;
        if (request->mode != Handoff::MANUAL && request->mode != Handoff::POSITION_LOCKED &&
            request->mode != Handoff::POSITION_UNLOCKED) {
          response->message = "Invalid arm ownership request";
        } else if (request->request_id == 0) {
          response->message = "Ownership request token is required";
        } else if (!active_ || !motion_enabled_ || fault_latched_ || !estop_clear(now) ||
                   !all_feedback_fresh(now) || !all_motor_status_safe(now)) {
          response->message = "Arm not ready for ownership handoff";
        } else if (trajectory_goal_active_ || std::any_of(joints_.begin(), joints_.end(),
              [](const JointInfo &joint) { return std::abs(joint.velocity) > 0.05 ||
                (joint.direct_mode != rover_arm_real_driver::msg::DirectDrive::CONTROLLER &&
                 std::abs(joint.direct_value) > 1e-9); })) {
          response->message = "Stop direct motion and cancel active trajectories before handoff";
        } else {
          control_owner_ = request->mode;
          control_request_id_ = request->request_id;
          last_control_lease_ = now;
          trajectory_approved_ = false;
          motion_inhibited_ = true;
          trajectory_rearm_ready_ = true;
          for (auto &joint : joints_) {
            joint.estop_hold_position = joint.position;
            joint.last_position_command = joint.position;
            joint.position_command = joint.position;
            joint.direct_value = 0.0;
            joint.direct_mode = rover_arm_real_driver::msg::DirectDrive::CONTROLLER;
            joint.direct_request_id = 0;
          }
          response->success = true;
          response->message = "Arm ownership transferred at measured position";
        }
        publish_status();
      });

  trajectory_gate_service_ = node->create_service<rover_arm_real_driver::srv::ArmTrajectoryGate>(
      "/arm/control/trajectory_gate",
      [this](const rover_arm_real_driver::srv::ArmTrajectoryGate::Request::SharedPtr request,
             rover_arm_real_driver::srv::ArmTrajectoryGate::Response::SharedPtr response) {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        const auto now = std::chrono::steady_clock::now();
        response->success = false;
        if (request->request_id == 0 || request->request_id != control_request_id_) {
          response->message = "Trajectory request belongs to a previous ownership";
        } else if (!request->enable) {
          motion_inhibited_ = true;
          trajectory_approved_ = false;
          for (auto &joint : joints_) joint.estop_hold_position = joint.position;
          response->success = true;
          response->message = "Trajectory output inhibited";
        } else if ((control_owner_ != 2 && control_owner_ != 3) || !active_ || !motion_enabled_ ||
            fault_latched_ || !estop_clear(now) || !all_feedback_fresh(now) || !all_motor_status_safe(now)) {
          response->message = "Position ownership or driver readiness unavailable";
        } else if (trajectory_canceling_ || active_trajectory_ids_.size() != 1 || active_trajectory_ids_.front() != request->goal_id) {
          response->message = "Requested trajectory is not the only active goal";
        } else {
          approved_trajectory_id_ = request->goal_id;
          trajectory_approved_ = true;
          motion_inhibited_ = false;
          response->success = true;
          response->message = "Accepted trajectory enabled";
        }
        publish_status();
      });

  folded_service_ = node->create_service<std_srvs::srv::Trigger>(
      "/arm/confirm_folded_pose",
      [this](const std_srvs::srv::Trigger::Request::SharedPtr,
             std_srvs::srv::Trigger::Response::SharedPtr response) {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        const auto now = std::chrono::steady_clock::now();
        response->success = false;
        response->message = "Support arm at calibrated folded pose, assert "
                            "E-stop, configure all references, cancel goals";
        if (!active_ || !fault_latched_ || !estop_state_received_ ||
            !estop_asserted_.load() || now - last_estop_ > ESTOP_TIMEOUT ||
            trajectory_goal_active_)
          return;
        for (const auto &joint : joints_) {
          if (!joint.has_motor_status2 || joint.motor_faulted ||
              now - joint.last_motor_status2_time > FEEDBACK_TIMEOUT) {
            response->message = "Need fresh fault-free motor status for " + joint.name;
            return;
          }
          if (!joint.folded_reference_configured ||
              joint.pending_feedback_time ==
                  std::chrono::steady_clock::time_point{} ||
              now - joint.pending_feedback_time > FEEDBACK_TIMEOUT ||
              std::abs(joint.pending_speed_rpm * RPM_TO_RADIANS_PER_SECOND /
                       joint.turns_per_joint_turn) > 0.05) {
            response->message = "Need a folded angle and fresh stationary feedback for " + joint.name;
            return;
          }
          if (joint.capture_folded_origin) {
            if (joint.multi_turn_time == std::chrono::steady_clock::time_point{} ||
                now - joint.multi_turn_time > FEEDBACK_TIMEOUT ||
                !fits_count(motor_counts(joint, joint.position_min, joint.multi_turn_count)) ||
                !fits_count(motor_counts(joint, joint.position_max, joint.multi_turn_count))) {
              response->message = "Missing multi-turn feedback or unrepresentable travel: " + joint.name;
              return;
            }
          } else {
            const auto position = normalize_encoder_angle(
                joint.pending_angle_degrees, joint.position_min,
                joint.position_max, joint.folded_reference, true);
            if (!position || std::abs(*position - joint.folded_reference) > 0.05)
              return;
          }
        }
        for (auto &joint : joints_) {
          if (joint.capture_folded_origin) {
            joint.folded_motor_count = joint.multi_turn_count;
            joint.has_position_feedback = false;  // read() reseeds the command interface.
            joint.has_pending_status1 = true;
          } else {
            joint.folded_confirmed = true;
          }
        }
        response->success = true;
        response->message = "Folded pose confirmed for all joints; motion inhibited";
      });

  trajectory_status_sub_ =
      node->create_subscription<action_msgs::msg::GoalStatusArray>(
          "/arm_real_controller/follow_joint_trajectory/_action/status",
          rclcpp::QoS(1).transient_local(),
          [this](const action_msgs::msg::GoalStatusArray &msg) {
            this->trajectory_status_callback(msg);
          });

  active_ = true;
  RCLCPP_INFO(rclcpp::get_logger("ArmHardwareInterface"), "Arm activated");
  return hardware_interface::CallbackReturn::SUCCESS;
}

hardware_interface::CallbackReturn ArmHardwareInterface::on_deactivate(
    const rclcpp_lifecycle::State & /*previous_state*/) {
  RCLCPP_INFO(rclcpp::get_logger("ArmHardwareInterface"), "Deactivating...");
  deactivate_endpoints();
  return hardware_interface::CallbackReturn::SUCCESS;
}

hardware_interface::CallbackReturn ArmHardwareInterface::on_cleanup(
    const rclcpp_lifecycle::State & /*previous_state*/) {
  RCLCPP_INFO(rclcpp::get_logger("ArmHardwareInterface"), "Cleaning up...");
  deactivate_endpoints();
  return hardware_interface::CallbackReturn::SUCCESS;
}

hardware_interface::CallbackReturn ArmHardwareInterface::on_shutdown(
    const rclcpp_lifecycle::State & /*previous_state*/) {
  RCLCPP_INFO(rclcpp::get_logger("ArmHardwareInterface"), "Shutting down...");
  deactivate_endpoints();
  return hardware_interface::CallbackReturn::SUCCESS;
}

hardware_interface::CallbackReturn ArmHardwareInterface::on_error(
    const rclcpp_lifecycle::State & /*previous_state*/) {
  RCLCPP_ERROR(rclcpp::get_logger("ArmHardwareInterface"), "Error state");
  deactivate_endpoints();
  return hardware_interface::CallbackReturn::SUCCESS;
}

void ArmHardwareInterface::deactivate_endpoints() {
  std::lock_guard<std::mutex> lock(lifecycle_mutex_);
  active_ = false;
  latch_fault("hardware inactive", true);
  publish_status();
  motion_inhibited_ = true;
  trajectory_rearm_ready_ = false;
  // Stop every motor before dropping the publisher. Direct speed commands are
  // latched by the motor, so stopping callbacks alone would leave it moving.
  if (can_pub_ && motor_driver_) {
    for (const auto &joint : joints_) {
      send_frame(motor_driver_->speed_control(joint.can_id, 0.0f));
    }
  }
  direct_drive_sub_.reset();
  control_lease_sub_.reset();
  can_sub_.reset();
  rearm_service_.reset();
  handoff_service_.reset();
  trajectory_gate_service_.reset();
  folded_service_.reset();
  trajectory_status_sub_.reset();
  stat1_pub_.reset();
  stat2_pub_.reset();
  rover_telemetry_pub_.reset();
  gui_telemetry_pub_.reset();
  high_rate_sub_.reset();
  ecam_reporter_.reset();
  can_pub_.reset();
}

void ArmHardwareInterface::ensure_estop_subscription(
    const rclcpp::Node::SharedPtr &node) {
  if (estop_sub_) {
    return;
  }

  // Keep this subscription alive across deactivation and cleanup so stop
  // changes are not missed while motion endpoints are torn down.
  estop_sub_ = node->create_subscription<std_msgs::msg::Bool>(
      "/estop", rclcpp::QoS(1),
      [this](const std_msgs::msg::Bool &msg) { this->estop_callback(msg); });
}

void ArmHardwareInterface::estop_callback(const std_msgs::msg::Bool &msg) {
  std::lock_guard<std::mutex> lock(lifecycle_mutex_);
  const bool previously_received = estop_state_received_;
  const bool previously_asserted =
      estop_asserted_.load(std::memory_order_relaxed);
  last_estop_ = std::chrono::steady_clock::now();
  estop_state_received_ = true;
  estop_asserted_.store(msg.data, std::memory_order_relaxed);
  if (!msg.data) {
    if (!previously_received || previously_asserted) {
      // Require a status update showing no active goal after the clear event;
      // this prevents a goal submitted during E-stop from being resumed if
      // its status callback was delayed.
      trajectory_rearm_ready_ = false;
    }
    return;
  }

  latch_fault("E-stop asserted");
  motion_inhibited_ = true;
  trajectory_rearm_ready_ = false;
  for (auto &joint : joints_) {
    joint.estop_hold_position = joint.position;
    joint.direct_mode = rover_arm_real_driver::msg::DirectDrive::CONTROLLER;
    joint.direct_value = 0.0;
  }
  if (!previously_asserted)
    RCLCPP_WARN(
        rclcpp::get_logger("ArmHardwareInterface"),
        "E-stop asserted; arm motion inhibited until a new command is issued");
}

std::vector<hardware_interface::StateInterface>
ArmHardwareInterface::export_state_interfaces() {
  std::vector<hardware_interface::StateInterface> state_interfaces;

  for (size_t i = 0; i < joints_.size(); ++i) {
    state_interfaces.emplace_back(hardware_interface::StateInterface(
        joints_[i].name, "position", &joints_[i].position));
    state_interfaces.emplace_back(hardware_interface::StateInterface(
        joints_[i].name, "velocity", &joints_[i].velocity));
  }

  RCLCPP_INFO(rclcpp::get_logger("ArmHardwareInterface"),
              "Exported %lu state interfaces", state_interfaces.size());

  return state_interfaces;
}

std::vector<hardware_interface::CommandInterface>
ArmHardwareInterface::export_command_interfaces() {
  std::vector<hardware_interface::CommandInterface> command_interfaces;

  for (size_t i = 0; i < joints_.size(); ++i) {
    command_interfaces.emplace_back(hardware_interface::CommandInterface(
        joints_[i].name, "position", &joints_[i].position_command));
  }

  RCLCPP_INFO(rclcpp::get_logger("ArmHardwareInterface"),
              "Exported %lu command interfaces", command_interfaces.size());

  return command_interfaces;
}

hardware_interface::return_type
ArmHardwareInterface::read(const rclcpp::Time & /*time*/,
                           const rclcpp::Duration & /*period*/) {
  std::lock_guard<std::mutex> lock(lifecycle_mutex_);

  for (auto &joint : joints_) {
    const auto now = std::chrono::steady_clock::now();
    if (joint.folded_motor_count &&
        (now - joint.multi_turn_time > FEEDBACK_TIMEOUT ||
         now - joint.pending_feedback_time > FEEDBACK_TIMEOUT)) {
      latch_fault("folded encoder reference lost: " + joint.name, true, FaultCategory::Encoder);
    }
    if (joint.has_position_feedback &&
        now - joint.last_feedback_time > FEEDBACK_TIMEOUT) {
      latch_fault("encoder feedback timeout: " + joint.name, true, FaultCategory::Encoder);
    }
    if (joint.has_pending_status1 &&
        (!joint.capture_folded_origin || joint.folded_motor_count)) {
      std::optional<double> position;
      if (joint.capture_folded_origin) {
        const double delta = double(joint.multi_turn_count) - *joint.folded_motor_count;
        const double measured = joint.folded_reference +
            delta / COUNTS_PER_RADIAN / joint.turns_per_joint_turn;
        if (measured >= joint.position_min && measured <= joint.position_max)
          position = measured;
      } else {
        position = normalize_encoder_angle(
            joint.pending_angle_degrees, joint.position_min, joint.position_max,
            joint.folded_confirmed ? joint.folded_reference : joint.position,
            joint.folded_confirmed || joint.has_encoder_turn_reference);
      }
      if (position && now - joint.pending_feedback_time <= FEEDBACK_TIMEOUT) {
        joint.folded_confirmed = false;
        joint.position = *position;
        joint.has_encoder_turn_reference = true;
        joint.last_feedback_time = joint.capture_folded_origin
            ? std::min(joint.pending_feedback_time, joint.multi_turn_time)
            : joint.pending_feedback_time;
        if (!joint.has_position_feedback) {
          joint.position_command = *position;
          joint.has_position_feedback = true;
        }
        if (motion_inhibited_ &&
            joint.direct_mode == rover_arm_real_driver::msg::DirectDrive::CONTROLLER &&
            !estop_asserted_.load(std::memory_order_relaxed)) {
          joint.estop_hold_position = *position;
        }
      } else {
        latch_fault("invalid or ambiguous encoder: " + joint.name, false, FaultCategory::Encoder);
        joint.has_position_feedback = false;
        motion_inhibited_ = true;
        trajectory_rearm_ready_ = false;
        for (auto &affected_joint : joints_) {
          affected_joint.estop_hold_position = affected_joint.position;
          affected_joint.direct_mode =
              rover_arm_real_driver::msg::DirectDrive::CONTROLLER;
          affected_joint.direct_value = 0.0;
        }
        RCLCPP_WARN_THROTTLE(
            rclcpp::get_logger("ArmHardwareInterface"), *node_->get_clock(),
            5000,
            "Encoder angle %.2f degrees for joint '%s' is outside its URDF "
            "limits or ambiguous without a turn reference",
            joint.pending_angle_degrees, joint.name.c_str());
      }
      joint.velocity = joint.pending_speed_rpm * RPM_TO_RADIANS_PER_SECOND /
                       joint.turns_per_joint_turn;
      if (std::abs(joint.velocity) > joint.max_velocity * 1.5 + 0.1) {
        latch_fault("measured overspeed: " + joint.name);
      }
      joint.has_pending_status1 = false;
    }
    if (!can_pub_) {
      continue;
    }
    if (joint.capture_folded_origin)
      send_frame(motor_driver_->request_multi_turn(joint.can_id));
    auto status1_req = motor_driver_->send_status_1();
    status1_req.id = joint.can_id;
    send_frame(status1_req);

    auto status2_req = motor_driver_->send_status_2();
    status2_req.id = joint.can_id;
    send_frame(status2_req);
  }

  return hardware_interface::return_type::OK;
}

hardware_interface::return_type
ArmHardwareInterface::write(const rclcpp::Time & /*time*/,
                            const rclcpp::Duration &period) {
  std::lock_guard<std::mutex> lock(lifecycle_mutex_);
  if (!active_ || !can_pub_) {
    publish_status();
    return hardware_interface::return_type::OK;
  }
  const bool estop_asserted = estop_asserted_.load(std::memory_order_relaxed);
  const auto now = std::chrono::steady_clock::now();
  const bool feedback_ok = all_feedback_fresh(now);
  const bool motors_ok = all_motor_status_safe(now);
  if (feedback_ok && motors_ok) {
    ever_ready_ = true;
    if (healthy_since_ == std::chrono::steady_clock::time_point{})
      healthy_since_ = now;
  } else {
    healthy_since_ = {};
    if (ever_ready_) {
      latch_fault(feedback_ok ? "motor status stale or faulted"
                              : "encoder feedback timeout",
                  !feedback_ok);
      ever_ready_ = false;
    }
  }
  if (!estop_clear(now))
    latch_fault("E-stop asserted, unknown or heartbeat expired");
  if (control_owner_ != 0 && now - last_control_lease_ > CONTROL_LEASE_TIMEOUT)
    latch_fault("arm control ownership lease expired");
  for (const auto &joint : joints_) {
    if (joint.direct_mode != rover_arm_real_driver::msg::DirectDrive::CONTROLLER &&
        now - joint.last_direct_command > COMMAND_TIMEOUT)
      latch_fault("direct command lease expired: " + joint.name);
    if (!fault_latched_ && !motion_inhibited_ &&
        (!std::isfinite(joint.position_command) ||
         joint.position_command < joint.position_min ||
         joint.position_command > joint.position_max))
      latch_fault("invalid controller target: " + joint.name);
  }
  for (auto &joint : joints_) {
    if (can_pub_) {
      const bool feedback_stale =
          !joint.has_position_feedback ||
          now - joint.last_feedback_time > FEEDBACK_TIMEOUT;
      const bool joint_motor_status_unsafe =
          !joint.has_motor_status2 || joint.motor_faulted ||
          now - joint.last_motor_status2_time > FEEDBACK_TIMEOUT;
      // Repeated zero-speed commands clear any motor motion command already in
      // flight during E-stop or feedback loss. Do not send trajectory
      // positions.
      can_msgs::msg::Frame cmd_msg;
      if (!motion_enabled_ || fault_latched_ || !feedback_ok || !motors_ok ||
          estop_asserted || !estop_clear(now) || feedback_stale ||
          joint_motor_status_unsafe) {
        cmd_msg = motor_driver_->speed_control(joint.can_id, 0.0f);
      } else if (joint.direct_mode == rover_arm_real_driver::msg::DirectDrive::SPEED) {
        double speed_command = joint.direct_value;
        if ((speed_command > 0.0 &&
             joint.position >=
                 joint.position_max - DIRECT_SPEED_LIMIT_MARGIN_RADIANS) ||
            (speed_command < 0.0 &&
             joint.position <=
                 joint.position_min + DIRECT_SPEED_LIMIT_MARGIN_RADIANS)) {
          speed_command = 0.0;
        }
        cmd_msg = motor_driver_->speed_control(
            joint.can_id, static_cast<float>(speed_command * joint.turns_per_joint_turn));
      } else {
        double target = joint.position_command;
        if (joint.direct_mode == rover_arm_real_driver::msg::DirectDrive::POSITION)
          target = joint.direct_value * DEGREES_TO_RADIANS;
        else if (motion_inhibited_)
          target = joint.estop_hold_position;
        target = std::clamp(target, joint.position_min, joint.position_max);
        const double step =
            joint.max_velocity * std::clamp(period.seconds(), 0.0, 0.04);
        const double bounded =
            std::clamp(target, joint.last_position_command - step,
                       joint.last_position_command + step);
        if (joint.folded_motor_count) {
          const auto count = std::llround(motor_counts(joint, bounded, *joint.folded_motor_count));
          cmd_msg = motor_driver_->position_counts(joint.can_id, static_cast<int32_t>(count));
        } else {
          cmd_msg = motor_driver_->position_control(joint.can_id, bounded / DEGREES_TO_RADIANS);
        }
        joint.last_position_command = bounded;
      }
      send_frame(cmd_msg);
    }
  }

  publish_status();

  return hardware_interface::return_type::OK;
}

void ArmHardwareInterface::publish_status() {
  if (!status_pub_)
    return;
  const auto now = std::chrono::steady_clock::now();
  shared_telemetry_interfaces::msg::ArmControlStatus status;
  status.hardware_active = active_ && static_cast<bool>(can_pub_);
  status.control_owner = control_owner_;
  status.control_fault_latched = control_fault_latched_;
  status.can_fault_latched = can_fault_latched_;
  status.encoder_fault_latched = encoder_fault_latched_;
  status.estop_clear = estop_clear(now);
  status.feedback_fresh = all_feedback_fresh(now);
  status.motor_status_safe = all_motor_status_safe(now);
  status.motion_inhibited =
      motion_inhibited_ || fault_latched_ || !motion_enabled_;
  status.controller_ready =
      trajectory_rearm_ready_ && !fault_latched_ && motion_enabled_;
  status.direct_ready = status.hardware_active && motion_enabled_ && !fault_latched_ &&
      (control_owner_ == 1 || control_owner_ == 3) && (!trajectory_goal_active_ || control_owner_ == 3) && status.estop_clear && status.feedback_fresh && status.motor_status_safe;
  for (const auto &joint : joints_) {
    status.joint_names.push_back(joint.name);
    status.joint_can_ids.push_back(joint.can_id);
    status.joint_max_velocity_rpm.push_back(joint.max_velocity / RPM_TO_RADIANS_PER_SECOND);
    status.direct_request_ids.push_back(status.direct_ready &&
        joint.direct_mode == rover_arm_real_driver::msg::DirectDrive::SPEED &&
        now - joint.last_direct_command <= COMMAND_TIMEOUT ? joint.direct_request_id : 0);
  }
  if (!status.hardware_active)
    status.reason = "arm hardware inactive";
  else if (!joints_.empty() && joints_.front().capture_folded_origin &&
           !joints_.front().folded_motor_count)
    status.reason = "awaiting physical folded pose confirmation";
  else if (!motion_enabled_)
    status.reason = "commissioning: motion disabled";
  else if (fault_latched_)
    status.reason = "latched: " + fault_reason_;
  else if (!status.estop_clear)
    status.reason = "e-stop active or unknown";
  else if (!status.feedback_fresh)
    status.reason = "joint feedback stale";
  else if (!status.motor_status_safe)
    status.reason = "motor status unsafe";
  else if (status.motion_inhibited)
    status.reason = "motion inhibited";
  else
    status.reason = "ready";
  status_pub_->publish(status);
  report_ecam(status);
  publish_telemetry(status, now);
}

void ArmHardwareInterface::report_ecam(
    const shared_telemetry_interfaces::msg::ArmControlStatus &status) {
  if (!ecam_reporter_) return;
  const bool motor_fault = std::any_of(joints_.begin(), joints_.end(),
      [](const JointInfo &joint) { return joint.fault_bits != 0; });
  const bool overtemperature = std::any_of(joints_.begin(), joints_.end(),
      [](const JointInfo &joint) { return (joint.fault_bits & 0x04U) != 0; });
  if (motor_fault) ecam_reporter_->raise("ARM_JOINT_FAULT"); else ecam_reporter_->clear("ARM_JOINT_FAULT");
  if (overtemperature) ecam_reporter_->raise("ARM_OVERTEMPERATURE"); else ecam_reporter_->clear("ARM_OVERTEMPERATURE");
  if (status.control_fault_latched) ecam_reporter_->raise("ARM_CONTROL_FAULT"); else ecam_reporter_->clear("ARM_CONTROL_FAULT");
  if (status.can_fault_latched) ecam_reporter_->raise("ARM_CAN_FAULT"); else ecam_reporter_->clear("ARM_CAN_FAULT");
  if (status.encoder_fault_latched) ecam_reporter_->raise("ARM_POSITION_SENSOR_INVALID"); else ecam_reporter_->clear("ARM_POSITION_SENSOR_INVALID");
}

void ArmHardwareInterface::publish_telemetry(
    const shared_telemetry_interfaces::msg::ArmControlStatus &status,
    std::chrono::steady_clock::time_point steady_now) {
  if (!rover_telemetry_pub_ || !gui_telemetry_pub_ || !node_) return;
  using namespace std::chrono_literals;
  const auto age_ms = [steady_now](std::chrono::steady_clock::time_point sample) -> uint32_t {
    if (sample == std::chrono::steady_clock::time_point{}) return UINT32_MAX;
    const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(steady_now - sample).count();
    return static_cast<uint32_t>(std::clamp<int64_t>(age, 0, UINT32_MAX));
  };
  rover_arm_interfaces::msg::ArmTelemetry message;
  message.stamp = node_->now();
  message.control_status = status;
  message.control_status_valid = true;
  message.control_status_age_ms = 0;
  message.joint_states.header.stamp = message.stamp;
  message.joint_commands.header.stamp = message.stamp;
  uint32_t joint_age = 0;
  uint32_t motor_age = 0;
  bool joints_valid = !joints_.empty();
  bool motors_valid = !joints_.empty();
  bool changed_faults = false;
  bool status_changed = !telemetry_status_initialized_;
  for (std::size_t i = 0; i < joints_.size(); ++i) {
    const auto & joint = joints_[i];
    message.joint_states.name.push_back(joint.name);
    message.joint_states.position.push_back(joint.position);
    message.joint_states.velocity.push_back(joint.velocity);
    if (trajectory_goal_active_) {
      message.joint_commands.name.push_back(joint.name);
      message.joint_commands.position.push_back(joint.position_command);
    }
    joints_valid = joints_valid && joint.has_position_feedback && steady_now - joint.last_feedback_time <= FEEDBACK_TIMEOUT;
    motors_valid = motors_valid && joint.has_position_feedback && joint.has_motor_status2 &&
        steady_now - joint.last_feedback_time <= FEEDBACK_TIMEOUT && steady_now - joint.last_motor_status2_time <= FEEDBACK_TIMEOUT;
    joint_age = std::max(joint_age, age_ms(joint.last_feedback_time));
    motor_age = std::max(motor_age, std::max(age_ms(joint.last_feedback_time), age_ms(joint.last_motor_status2_time)));
    rover_arm_interfaces::msg::MotorStat1 motor;
    motor.id = joint.can_id; motor.temp = static_cast<int64_t>(joint.temperature);
    motor.current = joint.current; motor.speed = joint.speed_rpm; motor.angle = joint.angle_degrees;
    message.motor_status.push_back(motor);
    rover_arm_interfaces::msg::MotorStat2 detail;
    detail.id = joint.can_id; detail.busv = joint.bus_voltage; detail.busc = joint.bus_current;
    detail.mode = joint.mode; detail.fault = joint.fault; detail.fault_bits = joint.fault_bits;
    message.motor_detail.push_back(detail);
    rover_arm_interfaces::msg::ArmCommand command;
    command.id = joint.can_id; command.mode = joint.direct_mode; command.value = joint.direct_value;
    command.request_id = joint.direct_request_id;
    message.direct_commands.push_back(command);
    if (i < last_telemetry_fault_bits_.size() && last_telemetry_fault_bits_[i] != joint.fault_bits) changed_faults = true;
    if (i < last_telemetry_fault_bits_.size()) last_telemetry_fault_bits_[i] = joint.fault_bits;
  }
  message.joint_states_valid = joints_valid;
  message.joint_states_age_ms = joint_age;
  message.joint_commands_valid = !message.joint_commands.name.empty() && trajectory_goal_active_;
  message.joint_commands_age_ms = message.joint_commands_valid ? 0 : UINT32_MAX;
  message.motor_telemetry_valid = motors_valid;
  message.motor_telemetry_age_ms = motor_age;
  message.direct_commands_valid = !joints_.empty();
  message.direct_commands_age_ms = 0;
  const bool rover_due = last_rover_telemetry_ == std::chrono::steady_clock::time_point{} ||
      steady_now - last_rover_telemetry_ >= 1s || changed_faults ||
      status_changed || status.hardware_active != last_telemetry_status_.hardware_active ||
      status.estop_clear != last_telemetry_status_.estop_clear ||
      status.feedback_fresh != last_telemetry_status_.feedback_fresh ||
      status.motor_status_safe != last_telemetry_status_.motor_status_safe ||
      status.motion_inhibited != last_telemetry_status_.motion_inhibited ||
      status.control_fault_latched != last_telemetry_status_.control_fault_latched ||
      status.can_fault_latched != last_telemetry_status_.can_fault_latched ||
      status.encoder_fault_latched != last_telemetry_status_.encoder_fault_latched ||
      status.direct_ready != last_telemetry_status_.direct_ready ||
      status.controller_ready != last_telemetry_status_.controller_ready ||
      status.control_owner != last_telemetry_status_.control_owner ||
      status.reason != last_telemetry_status_.reason;
  if (rover_due) {
    rover_telemetry_pub_->publish(message);
    last_rover_telemetry_ = steady_now;
  }
  if (high_rate_enabled_.load(std::memory_order_relaxed) && (last_gui_telemetry_ == std::chrono::steady_clock::time_point{} ||
      steady_now - last_gui_telemetry_ >= 100ms)) {
    gui_telemetry_pub_->publish(message);
    last_gui_telemetry_ = steady_now;
  }
  last_telemetry_status_ = status;
  telemetry_status_initialized_ = true;
}

JointInfo *ArmHardwareInterface::find_joint(uint32_t can_id) {
  for (auto &joint : joints_) {
    if (joint.can_id == can_id) {
      return &joint;
    }
  }
  return nullptr;
}

void ArmHardwareInterface::can_frame_callback(const can_msgs::msg::Frame &msg) {
  std::lock_guard<std::mutex> lock(lifecycle_mutex_);
  if (!active_)
    return;
  if (msg.header.stamp.sec || msg.header.stamp.nanosec) {
    const double age =
        (node_->now() - rclcpp::Time(msg.header.stamp)).seconds();
    if (age < 0 || age > 0.25)
      return; // Do not renew health from queued replies.
  }
  if (msg.is_error) {
    latch_fault("CAN error frame", true, FaultCategory::Can);
    publish_status();
    return;
  }
  if (msg.is_extended || msg.is_rtr) {
    return;
  }

  JointInfo *joint = find_joint(msg.id);
  if (joint == nullptr) {
    return;
  }

  if (joint->capture_folded_origin && msg.dlc == 7 && msg.data[0] == 0xA3) {
    if ((uint16_t(msg.data[1]) | (uint16_t(msg.data[2]) << 8)) >= 16384) {
      latch_fault("invalid multi-turn encoder payload: " + joint->name, true, FaultCategory::Encoder);
      return;
    }
    joint->multi_turn_count = motor_driver_->read_multi_turn(msg);
    joint->multi_turn_time = std::chrono::steady_clock::now();
    return;
  }
  if (msg.dlc != 8)
    return;
  if (msg.data[0] == 0xA4) {
    // Status 1: temperature, current, speed, angle
    if ((uint16_t(msg.data[6]) | (uint16_t(msg.data[7]) << 8)) >= 16384) {
      latch_fault("invalid encoder payload: " + joint->name, joint->capture_folded_origin, FaultCategory::Encoder);
      return;
    }
    auto stat = motor_driver_->read_status_1(msg);
    joint->pending_feedback_time = std::chrono::steady_clock::now();
    // Stage feedback here. read() applies it to exported interfaces on the
    // controller-manager thread, avoiding concurrent writes to state handles.
    joint->pending_angle_degrees = stat.angle;
    joint->pending_speed_rpm = stat.speed;
    joint->has_pending_status1 = true;
    joint->temperature = stat.temp;
    joint->current = stat.current;
    joint->speed_rpm = stat.speed;
    joint->angle_degrees = stat.angle;
    if (stat1_pub_) {
      stat1_pub_->publish(stat);
    }
  } else if (msg.data[0] == 0xAE) {
    // Status 2: bus voltage, bus current, mode, faults
    const auto now = std::chrono::steady_clock::now();
    const bool was_motor_status_safe = all_motor_status_safe(now);
    auto stat = motor_driver_->read_status_2(msg);
    joint->bus_voltage = stat.busv;
    joint->bus_current = stat.busc;
    joint->mode = stat.mode;
    joint->fault = stat.fault;
    joint->fault_bits = msg.data[7];
    joint->has_motor_status2 = true;
    joint->motor_faulted = msg.data[7] != 0;
    joint->last_motor_status2_time = now;
    if (!all_motor_status_safe(now) || !was_motor_status_safe) {
      motion_inhibited_ = true;
      trajectory_rearm_ready_ = false;
      for (auto &affected_joint : joints_) {
        affected_joint.estop_hold_position = affected_joint.position;
        affected_joint.direct_mode =
            rover_arm_real_driver::msg::DirectDrive::CONTROLLER;
        affected_joint.direct_value = 0.0;
      }
    }
    if (joint->motor_faulted)
      latch_fault("motor fault: " + joint->name);
    if (joint->motor_faulted && can_pub_) {
      send_frame(motor_driver_->speed_control(joint->can_id, 0.0f));
    }
    if (stat2_pub_) {
      stat2_pub_->publish(stat);
    }
  }
}

void ArmHardwareInterface::trajectory_status_callback(
    const action_msgs::msg::GoalStatusArray &msg) {
  std::lock_guard<std::mutex> lock(lifecycle_mutex_);
  const auto now = std::chrono::steady_clock::now();
  const bool feedback_fresh = all_feedback_fresh(now);
  const bool motor_status_safe = all_motor_status_safe(now);
  active_trajectory_ids_.clear();
  trajectory_canceling_ = false;
  bool active_goal = false;
  for (const auto &entry : msg.status_list) {
    if (entry.status == action_msgs::msg::GoalStatus::STATUS_ACCEPTED ||
        entry.status == action_msgs::msg::GoalStatus::STATUS_EXECUTING) {
      active_goal = true;
      active_trajectory_ids_.push_back(entry.goal_info.goal_id.uuid);
    } else if (entry.status == action_msgs::msg::GoalStatus::STATUS_CANCELING) {
      active_goal = true;
      trajectory_canceling_ = true;
    }
  }
  const bool approved_active = trajectory_approved_ && !trajectory_canceling_ && active_trajectory_ids_.size() == 1 &&
      active_trajectory_ids_.front() == approved_trajectory_id_;
  if (active_goal && control_owner_ != 2 && control_owner_ != 3) {
    latch_fault("trajectory requested without Position ownership");
  } else if (fault_latched_ || !motion_enabled_ || !estop_clear(now) ||
             !estop_state_received_ || estop_asserted_.load(std::memory_order_relaxed) ||
             !feedback_fresh || !motor_status_safe) {
    trajectory_rearm_ready_ = false;
    motion_inhibited_ = true;
  } else if (!active_goal || !approved_active) {
    if (!motion_inhibited_) {
      for (auto &joint : joints_) joint.estop_hold_position = joint.position;
    }
    motion_inhibited_ = true;
    trajectory_rearm_ready_ = true;
    if (!active_goal) trajectory_approved_ = false;
  }
  trajectory_goal_active_ = active_goal;
}

void ArmHardwareInterface::direct_drive_callback(
    const rover_arm_real_driver::msg::DirectDrive &msg) {
  std::lock_guard<std::mutex> lock(lifecycle_mutex_);
  if (!active_ || !motion_enabled_ || fault_latched_ ||
      (trajectory_goal_active_ && control_owner_ != 3) ||
      !estop_clear(std::chrono::steady_clock::now()) ||
      !estop_state_received_ ||
      estop_asserted_.load(std::memory_order_relaxed)) {
    return;
  }

  JointInfo *joint = find_joint(msg.id);
  if (joint == nullptr) {
    return;
  }

  const bool wrist = joint->name == "yaw_joint" || joint->name == "pitch_joint" || joint->name == "roll_joint";
  if (control_owner_ == 0 || msg.request_id != control_request_id_ ||
      control_owner_ == 2 || (control_owner_ == 3 && !wrist)) return;

  const auto now = std::chrono::steady_clock::now();
  if (msg.mode != rover_arm_real_driver::msg::DirectDrive::CONTROLLER &&
      !all_motor_status_safe(now)) {
    return;
  }
  if (msg.mode != rover_arm_real_driver::msg::DirectDrive::CONTROLLER &&
      (!all_feedback_fresh(now) || !joint->has_position_feedback ||
       now - joint->last_feedback_time > FEEDBACK_TIMEOUT)) {
    RCLCPP_WARN(
        rclcpp::get_logger("ArmHardwareInterface"),
        "Ignoring direct-drive command for joint '%s' without fresh feedback",
        joint->name.c_str());
    return;
  }

  using DirectDrive = rover_arm_real_driver::msg::DirectDrive;
  if (msg.mode != DirectDrive::CONTROLLER &&
      msg.mode != DirectDrive::POSITION && msg.mode != DirectDrive::SPEED) {
    RCLCPP_WARN(rclcpp::get_logger("ArmHardwareInterface"),
                "Ignoring invalid direct-drive mode: %u", msg.mode);
    return;
  }
  if (msg.mode != DirectDrive::CONTROLLER) {
    // Motor encoders convert the scaled float value to int32_t.
    const float value = static_cast<float>(msg.value);
    const float scaled = msg.mode == DirectDrive::POSITION
                             ? value / 360.0f * 16384.0f
                             : value * 100.0f;
    if (!std::isfinite(scaled) ||
        static_cast<double>(scaled) < std::numeric_limits<int32_t>::min() ||
        static_cast<double>(scaled) > std::numeric_limits<int32_t>::max()) {
      RCLCPP_WARN(rclcpp::get_logger("ArmHardwareInterface"),
                  "Ignoring invalid direct-drive value");
      return;
    }
    if (msg.mode == DirectDrive::POSITION) {
      const double position = msg.value * DEGREES_TO_RADIANS;
      if (position < joint->position_min || position > joint->position_max) {
        RCLCPP_WARN(rclcpp::get_logger("ArmHardwareInterface"),
                    "Ignoring direct position %.2f degrees outside joint '%s' "
                    "limits [%.2f, %.2f] degrees",
                    msg.value, joint->name.c_str(),
                    joint->position_min / DEGREES_TO_RADIANS,
                    joint->position_max / DEGREES_TO_RADIANS);
        return;
      }
    } else if (msg.mode == DirectDrive::SPEED &&
               std::abs(static_cast<double>(msg.value)) *
                       RPM_TO_RADIANS_PER_SECOND >
                   joint->max_velocity) {
      RCLCPP_WARN(rclcpp::get_logger("ArmHardwareInterface"),
                  "Ignoring direct speed %.2f RPM above joint '%s' velocity "
                  "limit %.3f rad/s",
                  msg.value, joint->name.c_str(), joint->max_velocity);
      return;
    }
  }

  if (joint->direct_mode == DirectDrive::SPEED &&
      msg.mode == DirectDrive::POSITION) {
    // Speed control can move away from the last position target. Start the
    // position ramp at the fresh measured pose validated above, only on handover.
    joint->last_position_command = joint->position;
  }
  last_control_lease_ = now;
  joint->last_direct_command = now;
  joint->direct_mode = msg.mode;
  joint->direct_value = msg.value;
  joint->direct_request_id = msg.request_id;
  if (msg.mode == DirectDrive::CONTROLLER) {
    latch_fault("direct control released: rearm before new trajectory");
    joint->estop_hold_position = joint->position;
  }
}

void ArmHardwareInterface::send_frame(can_msgs::msg::Frame frame) {
  frame.header.stamp = node_->now();
  can_pub_->publish(frame);
}

bool ArmHardwareInterface::estop_clear(
    std::chrono::steady_clock::time_point now) const {
  return estop_state_received_ &&
         !estop_asserted_.load(std::memory_order_relaxed) &&
         now - last_estop_ <= ESTOP_TIMEOUT;
}

void ArmHardwareInterface::latch_fault(const std::string &reason,
                                       bool lost_reference, FaultCategory category) {
  healthy_since_ = {};
  control_fault_latched_ = true;
  if (category == FaultCategory::Can) can_fault_latched_ = true;
  if (category == FaultCategory::Encoder) encoder_fault_latched_ = true;
  if (!fault_latched_ || fault_reason_.find("startup") == 0)
    fault_reason_ = reason;
  fault_latched_ = true;
  motion_inhibited_ = true;
  trajectory_rearm_ready_ = false;
  control_owner_ = 0;
  control_request_id_ = 0;
  trajectory_approved_ = false;
  for (auto &joint : joints_) {
    joint.direct_mode = rover_arm_real_driver::msg::DirectDrive::CONTROLLER;
    joint.direct_value = 0;
    joint.estop_hold_position = joint.position;
    if (lost_reference) {
      joint.folded_motor_count.reset();
      joint.multi_turn_time = {};
      joint.pending_feedback_time = {};
      joint.has_pending_status1 = false;
      joint.folded_confirmed = false;
      joint.has_encoder_turn_reference = false;
      joint.has_position_feedback = false;
    }
  }
}

bool ArmHardwareInterface::all_feedback_fresh(
    std::chrono::steady_clock::time_point now) const {
  return std::all_of(
      joints_.begin(), joints_.end(), [now](const JointInfo &joint) {
        return joint.has_position_feedback &&
               now - joint.last_feedback_time <= FEEDBACK_TIMEOUT;
      });
}

bool ArmHardwareInterface::all_motor_status_safe(
    std::chrono::steady_clock::time_point now) const {
  return std::all_of(
      joints_.begin(), joints_.end(), [now](const JointInfo &joint) {
        return joint.has_motor_status2 && !joint.motor_faulted &&
               now - joint.last_motor_status2_time <= FEEDBACK_TIMEOUT;
      });
}

} // namespace rover_arm_real_driver

PLUGINLIB_EXPORT_CLASS(rover_arm_real_driver::ArmHardwareInterface,
                       hardware_interface::SystemInterface)
