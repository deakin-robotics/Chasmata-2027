#ifndef DCR_ARM_DRIVER_ARM_HARDWARE_INTERFACE_HPP_
#define DCR_ARM_DRIVER_ARM_HARDWARE_INTERFACE_HPP_

#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <hardware_interface/handle.hpp>
#include <hardware_interface/hardware_info.hpp>
#include <hardware_interface/system_interface.hpp>
// #include <hardware_component_interface_params.hpp>
#include <action_msgs/msg/goal_status_array.hpp>
#include <rover_arm_interfaces/msg/motor_stat1.hpp>
#include <rover_arm_interfaces/msg/motor_stat2.hpp>
#include <rover_arm_interfaces/msg/arm_telemetry.hpp>
#include <can_msgs/msg/frame.hpp>
#include <chasmata_arm_real_driver/msg/direct_drive.hpp>
#include <chasmata_arm_real_driver/srv/arm_handoff.hpp>
#include <chasmata_arm_real_driver/srv/arm_trajectory_gate.hpp>
#include <hardware_interface/types/hardware_interface_return_values.hpp>
#include <rclcpp/rclcpp.hpp>
#include <std_msgs/msg/bool.hpp>
#include <std_msgs/msg/u_int64.hpp>
#include <std_srvs/srv/trigger.hpp>
#include <shared_telemetry_interfaces/msg/arm_control_status.hpp>
#include <shared_ecam_alerts/reporter.hpp>

#include "chasmata_arm_real_driver/motor.hpp"

namespace chasmata_arm_real_driver {

struct JointInfo {
  std::string name;
  uint32_t can_id;
  double folded_reference = 0.0;
  bool folded_reference_configured = false;
  bool folded_confirmed = false;
  // Commissioned joints use signed CAN turns per positive joint turn.
  bool capture_folded_origin = false;
  double turns_per_joint_turn = 1.0;
  std::optional<int32_t> folded_motor_count;
  int32_t multi_turn_count = 0;
  std::chrono::steady_clock::time_point multi_turn_time{};
  double position = 0.0;
  double velocity = 0.0;
  double position_min = 0.0;
  double position_max = 0.0;
  double controller_min = 0.0;
  double controller_max = 0.0;
  double max_velocity = 0.0;
  bool has_position_feedback = false;
  bool has_encoder_turn_reference = false;
  bool needs_folded_reference = false;
  std::chrono::steady_clock::time_point last_encoder_frame{};
  std::chrono::steady_clock::time_point last_feedback_time{};
  bool has_motor_status2 = false;
  bool motor_faulted = false;
  std::chrono::steady_clock::time_point last_motor_status2_time{};
  bool has_pending_status1 = false;
  double pending_angle_degrees = 0.0;
  double pending_speed_rpm = 0.0;
  std::chrono::steady_clock::time_point pending_feedback_time{};
  std::chrono::steady_clock::time_point last_direct_command{};
  double temperature = 0.0;     // NEW (from MotorStat1.temp)
  double current = 0.0;
  double speed_rpm = 0.0;
  double angle_degrees = 0.0;
  double bus_voltage = 0.0;     // NEW (from MotorStat2.busv)
  double bus_current = 0.0;     // NEW (from MotorStat2.busc)
  std::string mode = "No Mode"; // NEW (from MotorStat2.mode)
  std::string fault = "";       // NEW (from MotorStat2.fault)
  uint8_t fault_bits = 0;
  double position_command = 0.0;
  double last_position_command = 0.0;
  double estop_hold_position = 0.0;
  // Protected by lifecycle_mutex_; controller-owned position_command is
  // untouched.
  uint8_t direct_mode = chasmata_arm_real_driver::msg::DirectDrive::CONTROLLER;
  double direct_value = 0.0;
  uint64_t direct_request_id = 0;
};

class ArmHardwareInterface : public hardware_interface::SystemInterface {
public:
  ArmHardwareInterface() = default;
  ~ArmHardwareInterface() = default;

  hardware_interface::CallbackReturn
  on_init(const hardware_interface::HardwareComponentInterfaceParams &params)
      override;

  hardware_interface::CallbackReturn
  on_configure(const rclcpp_lifecycle::State &previous_state) override;

  hardware_interface::CallbackReturn
  on_activate(const rclcpp_lifecycle::State &previous_state) override;

  hardware_interface::CallbackReturn
  on_deactivate(const rclcpp_lifecycle::State &previous_state) override;

  hardware_interface::CallbackReturn
  on_cleanup(const rclcpp_lifecycle::State &previous_state) override;

  hardware_interface::CallbackReturn
  on_shutdown(const rclcpp_lifecycle::State &previous_state) override;

  hardware_interface::CallbackReturn
  on_error(const rclcpp_lifecycle::State &previous_state) override;

  std::vector<hardware_interface::StateInterface>
  export_state_interfaces() override;

  std::vector<hardware_interface::CommandInterface>
  export_command_interfaces() override;

  hardware_interface::return_type read(const rclcpp::Time &time,
                                       const rclcpp::Duration &period) override;

  hardware_interface::return_type
  write(const rclcpp::Time &time, const rclcpp::Duration &period) override;

private:
  std::unique_ptr<Motor> motor_driver_;
  std::string can_interface_;

  // Non-owning handle to the node owned by controller_manager (returned by
  // get_node()). We create all publishers/subscriptions on this node so their
  // callbacks are actually executed - a privately created node would never be
  // added to an executor and would never be spun.
  rclcpp::Node::SharedPtr node_;
  std::mutex lifecycle_mutex_;
  bool active_{false};
  bool motion_enabled_{false};
  rclcpp::Service<std_srvs::srv::Trigger>::SharedPtr folded_service_;
  void send_frame(can_msgs::msg::Frame frame);
  bool fault_latched_{false};
  bool control_fault_latched_{false};
  bool can_fault_latched_{false};
  bool encoder_fault_latched_{false};
  bool startup_ready_{false};
  bool estop_clear_received_{false};
  bool overspeed_stop_{false};
  bool hold_trajectory_{false};
  bool can_error_active_{false};
  std::chrono::steady_clock::time_point last_can_error_{};
  std::chrono::steady_clock::time_point last_transient_control_fault_{};
  std::chrono::steady_clock::time_point last_transient_can_fault_{};
  std::chrono::steady_clock::time_point last_transient_encoder_fault_{};
  std::string fault_reason_;
  std::chrono::steady_clock::time_point healthy_since_{};
  std::chrono::steady_clock::time_point last_estop_{};
  rclcpp::Service<std_srvs::srv::Trigger>::SharedPtr rearm_service_;
  rclcpp::Service<chasmata_arm_real_driver::srv::ArmHandoff>::SharedPtr handoff_service_;
  uint8_t control_owner_{0};
  uint64_t control_request_id_{0};
  bool recoverable_stop_{false};
  std::chrono::steady_clock::time_point last_control_lease_{};
  rclcpp::Subscription<std_msgs::msg::UInt64>::SharedPtr control_lease_sub_;
  rclcpp::Service<chasmata_arm_real_driver::srv::ArmTrajectoryGate>::SharedPtr trajectory_gate_service_;
  std::vector<std::array<uint8_t, 16>> active_trajectory_ids_;
  std::array<uint8_t, 16> approved_trajectory_id_{};
  bool trajectory_approved_{false};
  bool trajectory_canceling_{false};
  bool trajectory_blocked_{false};
  enum class FaultCategory { Control, Can, Encoder };
  void latch_fault(const std::string &reason, bool lost_reference = false,
                   FaultCategory category = FaultCategory::Control);
  void stop_commands();
  bool inside_controller_limits() const;
  bool joints_stationary() const;
  bool estop_clear(std::chrono::steady_clock::time_point now) const;

  // CAN bridge topics: publish outgoing frames on .../tx, receive on .../rx
  rclcpp::Publisher<can_msgs::msg::Frame>::SharedPtr can_pub_;
  rclcpp::Subscription<can_msgs::msg::Frame>::SharedPtr can_sub_;

  // Telemetry exposed from rover_arm_interfaces (everything except the end effector)
  rclcpp::Publisher<rover_arm_interfaces::msg::MotorStat1>::SharedPtr stat1_pub_;
  rclcpp::Publisher<rover_arm_interfaces::msg::MotorStat2>::SharedPtr stat2_pub_;
  rclcpp::Publisher<shared_telemetry_interfaces::msg::ArmControlStatus>::SharedPtr
      status_pub_;
  rclcpp::Publisher<rover_arm_interfaces::msg::ArmTelemetry>::SharedPtr rover_telemetry_pub_, gui_telemetry_pub_;
  rclcpp::Subscription<std_msgs::msg::Bool>::SharedPtr high_rate_sub_;
  std::unique_ptr<shared_ecam_alerts::Reporter> ecam_reporter_;
  std::atomic<bool> high_rate_enabled_{false};
  bool telemetry_status_initialized_{false};
  shared_telemetry_interfaces::msg::ArmControlStatus last_telemetry_status_;
  std::array<uint8_t, 6> last_telemetry_fault_bits_{};
  std::chrono::steady_clock::time_point last_rover_telemetry_{}, last_gui_telemetry_{};

  rclcpp::Subscription<action_msgs::msg::GoalStatusArray>::SharedPtr
      trajectory_status_sub_;

  // Direct drive is separate from the rover_arm_interfaces telemetry topics.
  rclcpp::Subscription<chasmata_arm_real_driver::msg::DirectDrive>::SharedPtr
      direct_drive_sub_;
  rclcpp::Subscription<std_msgs::msg::Bool>::SharedPtr estop_sub_;
  std::atomic<bool> estop_asserted_{false};
  bool estop_state_received_{false};
  bool motion_inhibited_{true};
  bool trajectory_rearm_ready_{false};
  bool trajectory_goal_active_{false};

  std::vector<JointInfo> joints_;

  JointInfo *find_joint(uint32_t can_id);
  void ensure_estop_subscription(const rclcpp::Node::SharedPtr &node);
  void estop_callback(const std_msgs::msg::Bool &msg);
  void deactivate_endpoints();
  void can_frame_callback(const can_msgs::msg::Frame &msg);
  void trajectory_status_callback(const action_msgs::msg::GoalStatusArray &msg);
  void direct_drive_callback(const chasmata_arm_real_driver::msg::DirectDrive &msg);
  bool all_feedback_fresh(std::chrono::steady_clock::time_point now) const;
  bool all_encoder_frames_fresh(std::chrono::steady_clock::time_point now) const;
  bool all_motor_status_safe(std::chrono::steady_clock::time_point now) const;
  void publish_status();
  void publish_telemetry(const shared_telemetry_interfaces::msg::ArmControlStatus &status,
                         std::chrono::steady_clock::time_point now);
  void report_ecam(const shared_telemetry_interfaces::msg::ArmControlStatus &status);
};

} // namespace chasmata_arm_real_driver

#endif // DCR_ARM_DRIVER_ARM_HARDWARE_INTERFACE_HPP_
