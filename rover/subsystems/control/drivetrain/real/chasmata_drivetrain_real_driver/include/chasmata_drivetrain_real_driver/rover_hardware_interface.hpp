#ifndef ROVER_DRIVETRAIN_CONTROL__ROVER_HARDWARE_INTERFACE_HPP_
#define ROVER_DRIVETRAIN_CONTROL__ROVER_HARDWARE_INTERFACE_HPP_

#include "chasmata_drivetrain_real_driver/bld305s_driver.hpp"
#include "chasmata_drivetrain_real_driver/drivetrain_core.hpp"

#include <hardware_interface/hardware_info.hpp>
#include <hardware_interface/system_interface.hpp>
#include <hardware_interface/types/hardware_component_interface_params.hpp>
#include <hardware_interface/types/hardware_interface_return_values.hpp>

#include <rclcpp/duration.hpp>
#include <rclcpp/time.hpp>
#include <rclcpp_lifecycle/state.hpp>
#include <rclcpp/publisher.hpp>
#include <std_msgs/msg/int32_multi_array.hpp>
#include <std_msgs/msg/bool.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <geometry_msgs/msg/twist_stamped.hpp>
#include <nav_msgs/msg/odometry.hpp>
#include <rover_drivetrain_interfaces/msg/drivetrain_telemetry.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <condition_variable>
#include <thread>
#include <mutex>
#include <string>
#include <vector>

namespace chasmata_drivetrain_real_driver
{

class RoverHardwareInterface : public hardware_interface::SystemInterface
{
public:
  static constexpr std::size_t WHEEL_COUNT = 4;

  struct WheelConfig
  {
    std::string joint_name;
    std::uint8_t slave_id{0};
    double gear_ratio{0.0};    // must be configured; currently expected to be 50:1
    double motor_rpm_limit{0.0};
    bool mirrored{false};
  };

  RoverHardwareInterface() = default;
  // In bench mode, an active interface stops every drive before it goes away.
  ~RoverHardwareInterface() override;

  RoverHardwareInterface(const RoverHardwareInterface &) = delete;
  RoverHardwareInterface & operator=(const RoverHardwareInterface &) = delete;
  RoverHardwareInterface(RoverHardwareInterface &&) = delete;
  RoverHardwareInterface & operator=(RoverHardwareInterface &&) = delete;

  hardware_interface::CallbackReturn on_init(
    const hardware_interface::HardwareComponentInterfaceParams & params) override;

  hardware_interface::CallbackReturn on_configure(
    const rclcpp_lifecycle::State & previous_state) override;

  hardware_interface::CallbackReturn on_activate(
    const rclcpp_lifecycle::State & previous_state) override;

  hardware_interface::CallbackReturn on_deactivate(
    const rclcpp_lifecycle::State & previous_state) override;

  hardware_interface::CallbackReturn on_cleanup(
    const rclcpp_lifecycle::State & previous_state) override;

  hardware_interface::CallbackReturn on_shutdown(
    const rclcpp_lifecycle::State & previous_state) override;

  hardware_interface::CallbackReturn on_error(
    const rclcpp_lifecycle::State & previous_state) override;

  std::vector<hardware_interface::StateInterface>
  export_state_interfaces() override;

  std::vector<hardware_interface::CommandInterface>
  export_command_interfaces() override;

  hardware_interface::return_type read(
    const rclcpp::Time & time,
    const rclcpp::Duration & period) override;

  hardware_interface::return_type write(
    const rclcpp::Time & time,
    const rclcpp::Duration & period) override;

  [[nodiscard]] std::int64_t lastIoHeartbeatNs() const noexcept;

private:
  [[nodiscard]] bool parseConfiguration();
  [[nodiscard]] bool parseWheelConfiguration(std::size_t wheel_index);
  [[nodiscard]] bool validateWheelMapping() const;

  [[nodiscard]] Bld305sDriver * driverForWheel(
    std::size_t wheel_index) noexcept;

  [[nodiscard]] const Bld305sDriver * driverForWheel(
    std::size_t wheel_index) const noexcept;

  // Bench motion (bench_motion_enabled=true only); rover_hardware_interface_bench.cpp.
  [[nodiscard]] bool parseBenchConfiguration();
  [[nodiscard]] hardware_interface::CallbackReturn benchConfigure();
  [[nodiscard]] hardware_interface::CallbackReturn benchActivate();
  [[nodiscard]] hardware_interface::CallbackReturn benchDeactivate();
  [[nodiscard]] hardware_interface::CallbackReturn benchShutdown(bool from_error);
  void startBusWorker();
  void stopBusWorker();
  void busWorkerLoop();
  [[nodiscard]] hardware_interface::return_type benchRead();
  [[nodiscard]] hardware_interface::return_type benchWrite();
  // Latches the stop, then stops all four drives. Always returns ERROR for read()/write().
  [[nodiscard]] hardware_interface::return_type benchSafetyStop(const std::string & reason);
  // Broadcast stop, then every drive's status must read 0 ("stop accepted",
  // not proof the motor has run down); retries until bench_stop_deadline_ms.
  // Sets or clears bench_stop_unconfirmed_. Caller holds bench_mutex_.
  [[nodiscard]] bool stopAllAndConfirm(const std::string & reason);
  // After a stop was not accepted: keep broadcasting at the update rate for
  // BENCH_UNCONFIRMED_STOP_WINDOW_MS. True as soon as all four accept it.
  [[nodiscard]] bool keepBroadcastingStop(const std::string & reason);
  // Drives whose running status is not 0 (or did not answer); empty if none.
  [[nodiscard]] std::string drivesNotStopped();
  // One 0x005F read per drive, for the "stop accepted" log only: raw values,
  // "n/a" for a failed read. Changes no state and never the stop result.
  [[nodiscard]] std::string actualSpeedsForLog();
  void markStopAccepted(std::size_t wheel) noexcept;
  void endOpenCycle() noexcept;

  void updateIoHeartbeat() noexcept;
  [[nodiscard]] static std::int64_t steadyNowNs() noexcept;
  void resetInterfaceStorage() noexcept;
  void closeDriver() noexcept;
  void publishTelemetry(bool immediate = false);

  hardware_interface::HardwareInfo hardware_info_{};

  std::array<WheelConfig, WHEEL_COUNT> wheels_{};
  // All four slave IDs share one USB-to-RS485 adapter and transaction mutex.
  std::unique_ptr<Bld305sDriver> driver_;
  Bld305sDriver::RtuConfig bus_config_{};

  std::array<double, WHEEL_COUNT> command_velocity_rad_s_{};
  std::array<double, WHEEL_COUNT> state_velocity_rad_s_{};
  std::array<double, WHEEL_COUNT> worker_commands_{};
  std::array<double, WHEEL_COUNT> worker_velocities_{};
  std::array<double, WHEEL_COUNT> pending_commands_{};
  std::array<double, WHEEL_COUNT> cached_velocities_{};
  std::mutex worker_snapshot_mutex_;
  std::condition_variable worker_wake_;
  std::thread bus_worker_;
  std::atomic<bool> worker_stopping_{false};
  bool worker_running_{false};
  bool worker_failed_{false};
  std::atomic<bool> worker_late_{false};
  std::atomic<bool> urgent_stop_{false};
  std::int64_t worker_cycle_started_ns_{0};
  std::atomic<std::int64_t> last_command_ns_{0};

  std::array<std::uint16_t, WHEEL_COUNT> raw_speed_state_{};
  std::array<bool, WHEEL_COUNT> raw_speed_state_valid_{};
  std::array<std::int64_t, WHEEL_COUNT> raw_speed_state_ns_{}, raw_fault_state_ns_{};
  std::array<std::int64_t, WHEEL_COUNT> raw_temperature_state_ns_{}, raw_current_state_ns_{};
  rclcpp::Publisher<rover_drivetrain_interfaces::msg::DrivetrainTelemetry>::SharedPtr rover_telemetry_publisher_;
  rclcpp::Publisher<rover_drivetrain_interfaces::msg::DrivetrainTelemetry>::SharedPtr gui_telemetry_publisher_;
  std::array<double, WHEEL_COUNT> telemetry_commands_{};
  std::array<bool, WHEEL_COUNT> telemetry_commands_valid_{};
  std::array<std::uint16_t, WHEEL_COUNT> raw_fault_state_{}, raw_temperature_state_{}, raw_current_state_{};
  std::array<bool, WHEEL_COUNT> raw_fault_valid_{}, raw_temperature_valid_{}, raw_current_valid_{};
  bool telemetry_safety_fault_{false}, telemetry_safety_valid_{false};
  bool telemetry_communication_fault_{false}, telemetry_communication_valid_{false};
  std::int64_t last_rover_telemetry_ns_{0}, last_gui_telemetry_ns_{0};
  std::size_t temperature_wheel_{0};
  bool poll_current_{false};
  std::int64_t next_temperature_poll_ns_{0};
  std::atomic<std::int64_t> live_demand_ns_{0};
  rclcpp::Subscription<std_msgs::msg::Bool>::SharedPtr live_demand_subscriber_;
  rclcpp::Subscription<nav_msgs::msg::Odometry>::SharedPtr odometry_subscriber_;
  rclcpp::Subscription<geometry_msgs::msg::TwistStamped>::SharedPtr linear_command_subscriber_;
  std::mutex telemetry_input_mutex_;
  nav_msgs::msg::Odometry telemetry_odometry_{};
  geometry_msgs::msg::TwistStamped telemetry_linear_command_{};
  std::int64_t telemetry_odometry_ns_{0}, telemetry_linear_command_ns_{0};

  std::array<Bld305sDriver::CommunicationState, WHEEL_COUNT>
    communication_state_{};

  std::array<Bld305sDriver::ControllerState, WHEEL_COUNT>
    controller_state_{};

  std::atomic<std::int64_t> last_io_heartbeat_ns_{0};

  std::atomic<bool> read_blocked_logged_{false};
  std::atomic<bool> write_blocked_logged_{false};

  bool configuration_valid_{false};
  bool transport_open_{false};
  bool active_{false};

  // Required safety settings: defaults would silently settle open decisions.
  core::TimingConfig timing_{};
  std::int64_t previous_read_tick_ns_{0};
  bool late_trigger_detected_{false};

  // Bench motion. Off unless bench_motion_enabled is exactly "true".
  bool bench_motion_enabled_{false};
  long long bench_pole_pairs_{0};
  double bench_rpm_cap_{0.0};
  double bench_stop_deadline_ms_{0.0};
  std::int64_t bench_resend_after_ns_{0};
  bool bench_configured_{false};
  bool bench_stop_latched_{false};  // no motion until the next successful activation
  // Sticky: a stop was broadcast but not every drive reported status 0. Cleared
  // only when a later stop is accepted. While set, on_error keeps the bus open.
  bool bench_stop_unconfirmed_{false};
  bool bench_cycle_open_{false};
  std::uint64_t bench_cycle_index_{0};
  std::array<core::BenchOutputState, WHEEL_COUNT> bench_output_{};
  // Last nonzero direction acknowledged; 0 = none since activation. Updated
  // only when a new direction write is acknowledged.
  std::array<std::uint8_t, WHEEL_COUNT> bench_last_motion_direction_{};
  // Reversal hold, per drive: the cycle of the last accepted stop, and what
  // 0x005F reads since then have shown.
  std::array<std::uint64_t, WHEEL_COUNT> bench_stop_cycle_{};
  std::array<bool, WHEEL_COUNT> bench_speed_read_since_stop_{};
  std::array<bool, WHEEL_COUNT> bench_near_zero_since_stop_{};
  // Per drive, separate from cycle health; reset on every activation.
  std::array<core::PollFreshness, WHEEL_COUNT> bench_fault_freshness_{};  // 0x0076
  std::array<core::PollFreshness, WHEEL_COUNT> bench_speed_freshness_{};  // 0x005F
  std::int64_t bench_poll_stale_after_ns_{0};
  // Lifecycle callbacks and the async read/write thread share the bus state.
  std::mutex bench_mutex_;
};

}  // namespace chasmata_drivetrain_real_driver

#endif  // ROVER_DRIVETRAIN_CONTROL__ROVER_HARDWARE_INTERFACE_HPP_
