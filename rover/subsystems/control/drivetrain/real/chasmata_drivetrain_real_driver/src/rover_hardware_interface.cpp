#include "chasmata_drivetrain_real_driver/rover_hardware_interface.hpp"

#include <hardware_interface/types/hardware_interface_type_values.hpp>

#include <pluginlib/class_list_macros.hpp>
#include <rclcpp/rclcpp.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>

namespace chasmata_drivetrain_real_driver
{

namespace
{

rclcpp::Logger logger()
{
  return rclcpp::get_logger(
    "chasmata_drivetrain_real_driver.RoverHardwareInterface");
}

bool parseInteger(
  const std::string & text,
  long long & value)
{
  try {
    std::size_t parsed_characters = 0;

    const long long parsed_value =
      std::stoll(text, &parsed_characters, 10);

    if (parsed_characters != text.size()) {
      return false;
    }

    value = parsed_value;
    return true;
  } catch (const std::exception &) {
    return false;
  }
}

bool parsePositiveDouble(const std::string & text, double & value)
{
  try {
    std::size_t parsed = 0;
    double candidate = std::stod(text, &parsed);
    if (parsed != text.size() || !std::isfinite(candidate) || candidate <= 0.0) {
      return false;
    }
    value = candidate;
    return true;
  } catch (const std::exception &) {
    return false;
  }
}

}  // namespace

hardware_interface::CallbackReturn
RoverHardwareInterface::on_init(
  const hardware_interface::HardwareComponentInterfaceParams & params)
{
  const auto base_result =
    hardware_interface::SystemInterface::on_init(params);

  if (base_result != hardware_interface::CallbackReturn::SUCCESS) {
    RCLCPP_ERROR(
      logger(),
      "Base SystemInterface::on_init() failed.");

    return hardware_interface::CallbackReturn::ERROR;
  }

  hardware_info_ = params.hardware_info;

  configuration_valid_ = false;
  previous_read_tick_ns_ = 0;
  late_trigger_detected_ = false;
  transport_open_ = false;
  active_ = false;
  bench_configured_ = false;
  bench_stop_latched_ = false;

  resetInterfaceStorage();

  if (!parseConfiguration()) {
    RCLCPP_ERROR(
      logger(),
      "Drivetrain hardware configuration is invalid.");

    return hardware_interface::CallbackReturn::ERROR;
  }

  driver_ = std::make_unique<Bld305sDriver>(bus_config_);
  if (auto node = get_node()) {
    live_demand_subscriber_ = node->create_subscription<std_msgs::msg::Bool>("/drivetrain/driver/high_rate_enabled", 10,
      [this](const std_msgs::msg::Bool & msg) { live_demand_ns_.store(msg.data ? steadyNowNs() : 0); });
    odometry_subscriber_ = node->create_subscription<nav_msgs::msg::Odometry>(
      "/drivetrain/driver/diff_drive_controller/odom", 10,
      [this](const nav_msgs::msg::Odometry & msg) {
        std::lock_guard<std::mutex> lock(telemetry_input_mutex_);
        telemetry_odometry_ = msg;
        telemetry_odometry_ns_ = steadyNowNs();
      });
    linear_command_subscriber_ = node->create_subscription<geometry_msgs::msg::TwistStamped>(
      "/drivetrain/driver/diff_drive_controller/cmd_vel", 10,
      [this](const geometry_msgs::msg::TwistStamped & msg) {
        std::lock_guard<std::mutex> lock(telemetry_input_mutex_);
        telemetry_linear_command_ = msg;
        telemetry_linear_command_ns_ = steadyNowNs();
      });
    rover_telemetry_publisher_ = node->create_publisher<rover_drivetrain_interfaces::msg::DrivetrainTelemetry>(
      "/drivetrain/telemetry/rover", rclcpp::QoS(4).reliable().transient_local());
    gui_telemetry_publisher_ = node->create_publisher<rover_drivetrain_interfaces::msg::DrivetrainTelemetry>(
      "/drivetrain/telemetry/gui", 10);
  }
  driver_->setMandatoryExchangesPerCycle(1);  // speed and fault reads alternate
  if (bench_motion_enabled_) {
    RCLCPP_WARN(logger(), "Bench motion profile requested.");
  }

  configuration_valid_ = true;

  RCLCPP_INFO(
    logger(),
    "Rover drivetrain configuration parsed successfully. "
    "This confirms configuration syntax only, not motion readiness.");

  return hardware_interface::CallbackReturn::SUCCESS;
}

void RoverHardwareInterface::publishTelemetry(bool immediate)
{
  using M = rover_drivetrain_interfaces::msg::DrivetrainTelemetry;
  using W = rover_drivetrain_interfaces::msg::WheelTelemetry;
  if (!rover_telemetry_publisher_) return;
  const auto node = get_node();
  if (!node) return;
  const auto now_ns = steadyNowNs();
  const auto last_command_ns = last_command_ns_.load(std::memory_order_relaxed);
  const auto age_ms = [now_ns](std::int64_t stamp) -> std::uint32_t {
    if (stamp <= 0) return std::numeric_limits<std::uint32_t>::max();
    return static_cast<std::uint32_t>(std::min<std::int64_t>((now_ns - stamp) / 1'000'000LL,
      std::numeric_limits<std::uint32_t>::max()));
  };
  constexpr std::int64_t rover_period_ns = 1'000'000'000LL;
  constexpr std::int64_t gui_period_ns = 100'000'000LL;
  const bool rover_due = immediate || last_rover_telemetry_ns_ == 0 || now_ns - last_rover_telemetry_ns_ >= rover_period_ns;
  const auto demand_ns = live_demand_ns_.load();
  const bool live = demand_ns > 0 && now_ns - demand_ns < 3'000'000'000LL;
  const bool gui_due = live && (last_gui_telemetry_ns_ == 0 || now_ns - last_gui_telemetry_ns_ >= gui_period_ns);
  if (!rover_due && !gui_due) return;

  M message;
  message.stamp = node->now();
  message.hardware_active = active_;
  message.safety_fault_valid = telemetry_safety_valid_;
  message.safety_fault = telemetry_safety_fault_;
  message.safety_fault_age_ms = telemetry_safety_valid_ ? 0U : std::numeric_limits<std::uint32_t>::max();
  message.communication_fault_valid = telemetry_communication_valid_;
  message.communication_fault = telemetry_communication_fault_;
  message.communication_fault_age_ms = telemetry_communication_valid_ ? 0U : std::numeric_limits<std::uint32_t>::max();
  {
    std::lock_guard<std::mutex> lock(telemetry_input_mutex_);
    message.odometry_age_ms = age_ms(telemetry_odometry_ns_);
    message.odometry_valid = telemetry_odometry_ns_ > 0 && now_ns - telemetry_odometry_ns_ < 1'500'000'000LL;
    if (message.odometry_valid) message.odometry = telemetry_odometry_;
    message.linear_command_age_ms = age_ms(telemetry_linear_command_ns_);
    message.linear_command_valid = telemetry_linear_command_ns_ > 0 && now_ns - telemetry_linear_command_ns_ < 1'500'000'000LL;
    if (message.linear_command_valid) message.linear_command = telemetry_linear_command_;
  }
  bool all_speeds_valid = true;
  std::uint32_t oldest_speed_age_ms = 0;
  message.wheel_states.header.stamp = message.stamp;
  message.commands.header.stamp = message.stamp;
  for (std::size_t i = 0; i < WHEEL_COUNT; ++i) {
    const bool speed_valid = raw_speed_state_valid_[i] && now_ns - raw_speed_state_ns_[i] < 1'500'000'000LL;
    all_speeds_valid = all_speeds_valid && speed_valid;
    message.wheel_states.name.push_back(wheels_[i].joint_name);
    message.wheel_states.velocity.push_back(worker_velocities_[i]);
    W wheel;
    wheel.joint_name = wheels_[i].joint_name;
    wheel.bus = "drivetrain";
    wheel.address = wheels_[i].slave_id;
    wheel.measured_speed_valid = speed_valid;
    wheel.measured_speed_age_ms = age_ms(raw_speed_state_ns_[i]);
    if (speed_valid) oldest_speed_age_ms = std::max(oldest_speed_age_ms, wheel.measured_speed_age_ms);
    wheel.measured_speed_rad_s = speed_valid ? worker_velocities_[i] :
      std::numeric_limits<double>::quiet_NaN();
    wheel.measured_raw_speed_valid = speed_valid;
    wheel.measured_raw_speed_age_ms = wheel.measured_speed_age_ms;
    wheel.measured_raw_speed = raw_speed_state_[i];
    wheel.raw_fault_valid = raw_fault_valid_[i] && now_ns - raw_fault_state_ns_[i] < 1'500'000'000LL;
    wheel.raw_fault_age_ms = age_ms(raw_fault_state_ns_[i]);
    wheel.raw_fault = raw_fault_state_[i];
    wheel.raw_temperature_valid = raw_temperature_valid_[i] && now_ns - raw_temperature_state_ns_[i] < 10'000'000'000LL;
    wheel.raw_temperature_age_ms = age_ms(raw_temperature_state_ns_[i]);
    wheel.raw_temperature = raw_temperature_state_[i];
    wheel.raw_current_valid = raw_current_valid_[i] && now_ns - raw_current_state_ns_[i] < 10'000'000'000LL;
    wheel.raw_current_age_ms = age_ms(raw_current_state_ns_[i]);
    wheel.raw_current = raw_current_state_[i];
    wheel.measured_position_age_ms = std::numeric_limits<std::uint32_t>::max();
    wheel.commanded_raw_age_ms = std::numeric_limits<std::uint32_t>::max();
    wheel.raw_voltage_age_ms = std::numeric_limits<std::uint32_t>::max();
    wheel.comm_state = telemetry_communication_valid_ ?
      (telemetry_communication_fault_ ? W::COMM_LOST : W::COMM_HEALTHY) : W::COMM_UNKNOWN;
    if (telemetry_commands_valid_[i]) {
      wheel.commanded_valid = true;
      wheel.commanded_age_ms = age_ms(last_command_ns);
      wheel.commanded_speed_rad_s = telemetry_commands_[i];
      message.commands.name.push_back(wheels_[i].joint_name);
      message.commands.velocity.push_back(telemetry_commands_[i]);
    }
    message.wheels.push_back(std::move(wheel));
  }
  message.wheel_states_valid = all_speeds_valid;
  message.wheel_states_age_ms = all_speeds_valid ? oldest_speed_age_ms : std::numeric_limits<std::uint32_t>::max();
  if (!all_speeds_valid) message.wheel_states = sensor_msgs::msg::JointState{};
  message.commands_valid = std::all_of(telemetry_commands_valid_.begin(), telemetry_commands_valid_.end(), [](bool v) { return v; });
  message.commands_age_ms = message.commands_valid ? age_ms(last_command_ns) : std::numeric_limits<std::uint32_t>::max();
  if (!message.commands_valid) message.commands = sensor_msgs::msg::JointState{};
  if (rover_due) {
    rover_telemetry_publisher_->publish(message);
    last_rover_telemetry_ns_ = now_ns;
  }
  if (gui_due && gui_telemetry_publisher_) {
    gui_telemetry_publisher_->publish(message);
    last_gui_telemetry_ns_ = now_ns;
  }
}

hardware_interface::CallbackReturn
RoverHardwareInterface::on_configure(
  const rclcpp_lifecycle::State & previous_state)
{
  (void)previous_state;

  active_ = false;

  if (!configuration_valid_) {
    RCLCPP_ERROR(
      logger(),
      "Cannot configure drivetrain: on_init() did not establish "
      "a valid hardware configuration.");

    return hardware_interface::CallbackReturn::ERROR;
  }

  closeDriver();
  resetInterfaceStorage();

  if (!driver_) {
    RCLCPP_ERROR(logger(), "Cannot configure drivetrain: shared RS485 driver is missing.");
    return hardware_interface::CallbackReturn::ERROR;
  }

  const Bld305sDriver::Result result = driver_->open();
  if (!result) {
    RCLCPP_ERROR(
      logger(),
      "Failed to open shared RS485 bus. Driver error=%u libmodbus_rc=%d errno=%d",
      static_cast<unsigned int>(result.code),
      result.libmodbus_return_code,
      result.system_errno);
    closeDriver();
    return hardware_interface::CallbackReturn::ERROR;
  }

  transport_open_ = true;

  return benchConfigure();
}

hardware_interface::CallbackReturn
RoverHardwareInterface::on_activate(
  const rclcpp_lifecycle::State & previous_state)
{
  (void)previous_state;

  active_ = false;

  if (!configuration_valid_) {
    RCLCPP_ERROR(
      logger(),
      "Refusing drivetrain activation: configuration is invalid.");

    return hardware_interface::CallbackReturn::ERROR;
  }

  if (!transport_open_) {
    RCLCPP_ERROR(
      logger(),
      "Refusing drivetrain activation: shared Modbus transport is not open.");

    return hardware_interface::CallbackReturn::ERROR;
  }

  const auto result = benchActivate();
  if (result == hardware_interface::CallbackReturn::SUCCESS) startBusWorker();
  return result;
}

hardware_interface::CallbackReturn
RoverHardwareInterface::on_deactivate(
  const rclcpp_lifecycle::State & previous_state)
{
  (void)previous_state;

  stopBusWorker();
  return benchDeactivate();
}

hardware_interface::CallbackReturn
RoverHardwareInterface::on_cleanup(
  const rclcpp_lifecycle::State & previous_state)
{
  (void)previous_state;

  stopBusWorker();
  active_ = false;
  bench_configured_ = false;

  closeDriver();
  resetInterfaceStorage();

  return hardware_interface::CallbackReturn::SUCCESS;
}

hardware_interface::CallbackReturn
RoverHardwareInterface::on_shutdown(
  const rclcpp_lifecycle::State & previous_state)
{
  (void)previous_state;
  stopBusWorker();
  return benchShutdown(false);
}

hardware_interface::CallbackReturn
RoverHardwareInterface::on_error(
  const rclcpp_lifecycle::State & previous_state)
{
  (void)previous_state;
  stopBusWorker();
  return benchShutdown(true);
}

std::vector<hardware_interface::StateInterface>
RoverHardwareInterface::export_state_interfaces()
{
  std::vector<hardware_interface::StateInterface> interfaces;
  if (!configuration_valid_) {
    RCLCPP_ERROR(logger(), "Refusing to export state interfaces: on_init() has not succeeded.");
    return interfaces;
  }
  interfaces.reserve(WHEEL_COUNT);

  for (std::size_t wheel = 0; wheel < WHEEL_COUNT; ++wheel) {
    interfaces.emplace_back(
      wheels_[wheel].joint_name,
      hardware_interface::HW_IF_VELOCITY,
      &state_velocity_rad_s_[wheel]);
  }

  return interfaces;
}

std::vector<hardware_interface::CommandInterface>
RoverHardwareInterface::export_command_interfaces()
{
  std::vector<hardware_interface::CommandInterface> interfaces;
  if (!configuration_valid_) {
    RCLCPP_ERROR(logger(), "Refusing to export command interfaces: on_init() has not succeeded.");
    return interfaces;
  }
  interfaces.reserve(WHEEL_COUNT);

  for (std::size_t wheel = 0; wheel < WHEEL_COUNT; ++wheel) {
    interfaces.emplace_back(
      wheels_[wheel].joint_name,
      hardware_interface::HW_IF_VELOCITY,
      &command_velocity_rad_s_[wheel]);
  }

  return interfaces;
}

hardware_interface::return_type
RoverHardwareInterface::read(
  const rclcpp::Time & time,
  const rclcpp::Duration & period)
{
  (void)time;
  (void)period;

  const auto now = steadyNowNs();
  if (core::lateTrigger(previous_read_tick_ns_, now, timing_.late_trigger_ms)) {
    late_trigger_detected_ = true;
  }
  previous_read_tick_ns_ = now;
  updateIoHeartbeat();

  {
#ifdef DRIVETRAIN_DIRECT_CYCLE_TEST
    return benchRead();
#else
    std::lock_guard<std::mutex> lock(worker_snapshot_mutex_);
    if (late_trigger_detected_) worker_late_.store(true);
    state_velocity_rad_s_ = cached_velocities_;
    return worker_failed_ ? hardware_interface::return_type::ERROR : hardware_interface::return_type::OK;
#endif
  }
}

hardware_interface::return_type
RoverHardwareInterface::write(
  const rclcpp::Time & time,
  const rclcpp::Duration & period)
{
  (void)time;
  (void)period;

  updateIoHeartbeat();

  {
#ifdef DRIVETRAIN_DIRECT_CYCLE_TEST
    return benchWrite();
#else
    std::lock_guard<std::mutex> lock(worker_snapshot_mutex_);
    if (!worker_running_ || worker_failed_) return hardware_interface::return_type::ERROR;
    const bool was_moving = std::any_of(pending_commands_.begin(), pending_commands_.end(),
      [](double command) { return std::isfinite(command) && std::abs(command) > 1e-6; });
    const bool stopping = std::all_of(command_velocity_rad_s_.begin(), command_velocity_rad_s_.end(),
      [](double command) { return std::isfinite(command) && std::abs(command) <= 1e-6; });
    pending_commands_ = command_velocity_rad_s_;
    if (was_moving && stopping) { urgent_stop_.store(true); worker_wake_.notify_one(); }
    last_command_ns_.store(steadyNowNs(), std::memory_order_relaxed);
    return hardware_interface::return_type::OK;
#endif
  }
}

std::int64_t
RoverHardwareInterface::lastIoHeartbeatNs() const noexcept
{
  return last_io_heartbeat_ns_.load(
    std::memory_order_acquire);
}

bool RoverHardwareInterface::parseConfiguration()
{
  if (hardware_info_.joints.size() != WHEEL_COUNT) {
    RCLCPP_ERROR(
      logger(),
      "Expected exactly %zu drivetrain joints, but received %zu.",
      WHEEL_COUNT,
      hardware_info_.joints.size());

    return false;
  }

  // Fault and raw telemetry indices use this same fixed wheel order.
  constexpr std::array<const char *, WHEEL_COUNT> expected_joints{
    "front_left_wheel_joint", "rear_left_wheel_joint",
    "front_right_wheel_joint", "rear_right_wheel_joint"};
  for (std::size_t i = 0; i < WHEEL_COUNT; ++i) {
    if (hardware_info_.joints[i].name != expected_joints[i]) {
      RCLCPP_ERROR(logger(), "Drivetrain joint %zu must be '%s', got '%s'.",
        i, expected_joints[i], hardware_info_.joints[i].name.c_str());
      return false;
    }
  }

  const auto & parameters =
    hardware_info_.hardware_parameters;

  // Off unless exactly "true". Anything other than "true"/"false" is refused,
  // so a typo can never switch the mode silently.
  bench_motion_enabled_ = false;
  const auto bench_it = parameters.find("bench_motion_enabled");
  if (bench_it != parameters.end()) {
    if (bench_it->second == "true") {
      bench_motion_enabled_ = true;
    } else if (bench_it->second != "false") {
      RCLCPP_ERROR(logger(), "bench_motion_enabled must be exactly 'true' or 'false', "
        "got '%s'.", bench_it->second.c_str());
      return false;
    }
  }

  auto parse_bus_configuration =
    [this, &parameters](
      Bld305sDriver::RtuConfig & config) -> bool
    {
      const std::string device_key = "serial_device";
      const std::string baud_key = "baud_rate";
      const std::string parity_key = "parity";
      const std::string data_bits_key = "data_bits";
      const std::string stop_bits_key = "stop_bits";
      const std::string timeout_key = "response_timeout_ms";

      const auto device_it = parameters.find(device_key);
      const auto baud_it = parameters.find(baud_key);
      const auto parity_it = parameters.find(parity_key);
      const auto data_bits_it = parameters.find(data_bits_key);
      const auto stop_bits_it = parameters.find(stop_bits_key);

      if (
        device_it == parameters.end() ||
        baud_it == parameters.end() ||
        parity_it == parameters.end() ||
        data_bits_it == parameters.end() ||
        stop_bits_it == parameters.end())
      {
        RCLCPP_ERROR(
          logger(),
          "Missing required serial configuration for the shared RS485 bus.");

        return false;
      }

      if (device_it->second.empty()) {
        RCLCPP_ERROR(
          logger(),
          "%s cannot be empty.",
          device_key.c_str());

        return false;
      }

      if (
        parity_it->second.size() != 1 ||
        (
          parity_it->second[0] != 'N' &&
          parity_it->second[0] != 'E' &&
          parity_it->second[0] != 'O'))
      {
        RCLCPP_ERROR(
          logger(),
          "%s must be exactly one of N, E or O.",
          parity_key.c_str());

        return false;
      }

      long long baud = 0;
      if (bench_motion_enabled_) {
        // Bench only: the drives are still at last year's 9600 today.
        if (!parseInteger(baud_it->second, baud) || (baud != 9600 && baud != 38400)) {
          RCLCPP_ERROR(logger(), "%s must be 9600 or 38400 in bench mode.", baud_key.c_str());
          return false;
        }
      } else if (!parseInteger(baud_it->second, baud) || baud != 38400) {
        RCLCPP_ERROR(logger(), "%s must be 38400 for the current operating point. "
          "Provision ALL controllers with the vendor tool first.", baud_key.c_str());
        return false;
      }

      long long data_bits = 0;
      long long stop_bits = 0;

      if (
        !parseInteger(data_bits_it->second, data_bits) ||
        data_bits < 5 ||
        data_bits > 8)
      {
        RCLCPP_ERROR(
          logger(),
          "%s must be an integer from 5 through 8.",
          data_bits_key.c_str());

        return false;
      }

      if (
        !parseInteger(stop_bits_it->second, stop_bits) ||
        (stop_bits != 1 && stop_bits != 2))
      {
        RCLCPP_ERROR(
          logger(),
          "%s must be either 1 or 2.",
          stop_bits_key.c_str());

        return false;
      }

      long long timeout_ms = 30;

      const auto timeout_it = parameters.find(timeout_key);

      if (timeout_it != parameters.end()) {
        if (
          !parseInteger(timeout_it->second, timeout_ms) ||
          timeout_ms <= 0)
        {
          RCLCPP_ERROR(
            logger(),
            "%s must be a positive integer.",
            timeout_key.c_str());

          return false;
        }
      }

      if (
        timeout_ms >
        std::chrono::milliseconds::max().count())
      {
        RCLCPP_ERROR(
          logger(),
          "%s is outside the supported duration range.",
          timeout_key.c_str());

        return false;
      }

      config.device = device_it->second;
      config.baud_rate = static_cast<int>(baud);
      config.parity = parity_it->second[0];
      config.data_bits = static_cast<int>(data_bits);
      config.stop_bits = static_cast<int>(stop_bits);
      config.response_timeout =
        std::chrono::milliseconds(timeout_ms);

      return true;
    };

  if (!parse_bus_configuration(bus_config_)) {
    return false;
  }

  // There are NO silent defaults for safety-relevant timing.
  auto required_timing = [&parameters](const char * key, double & dst) -> bool {
    auto it = parameters.find(key);
    if (it == parameters.end() || !parsePositiveDouble(it->second, dst)) {
      RCLCPP_ERROR(logger(), "Missing or invalid positive timing parameter: %s", key);
      return false;
    }
    return true;
  };
  if (!required_timing("update_hz", timing_.update_hz) ||
      !required_timing("upstream_timeout_ms", timing_.upstream_timeout_ms) ||
      !required_timing("stop_deadline_ms", timing_.stop_deadline_ms) ||
      !required_timing("measured_stop_wire_budget_ms", timing_.stop_wire_budget_ms) ||
      !required_timing("measured_worst_bus_cycle_ms", timing_.worst_bus_cycle_ms) ||
      !required_timing("late_trigger_ms", timing_.late_trigger_ms)) {
    return false;
  }
  if (timing_.stop_deadline_ms > 300.0) {
    RCLCPP_ERROR(logger(), "Stop deadline must not exceed the 300 ms team target.");
    return false;
  }
  if (!bench_motion_enabled_ && std::abs(timing_.update_hz - 15.0) > 0.01) {
    RCLCPP_ERROR(logger(), "The drivetrain component rate must be 15 Hz.");
    return false;
  }
  // Bench mode checks the same timing rules against its own stop deadline.
  core::TimingConfig checked_timing = timing_;
  if (!parseBenchConfiguration()) {
    return false;
  }
  if (bench_motion_enabled_) checked_timing.stop_deadline_ms = bench_stop_deadline_ms_;
  const auto timing_check = core::validateTiming(checked_timing);
  if (!timing_check.ok) {
    RCLCPP_ERROR(logger(), "Timing refusal: %s", timing_check.reason.c_str());
    return false;
  }
  RCLCPP_INFO(logger(), "Configured timing values pass arithmetic checks.");

  for (std::size_t wheel = 0; wheel < WHEEL_COUNT; ++wheel) {
    const auto & joint = hardware_info_.joints[wheel];

    if (
      joint.command_interfaces.size() != 1 ||
      joint.command_interfaces[0].name !=
      hardware_interface::HW_IF_VELOCITY)
    {
      RCLCPP_ERROR(
        logger(),
        "Joint '%s' must expose exactly one velocity command interface.",
        joint.name.c_str());

      return false;
    }

    if (
      joint.state_interfaces.size() != 1 ||
      joint.state_interfaces[0].name !=
      hardware_interface::HW_IF_VELOCITY)
    {
      RCLCPP_ERROR(
        logger(),
        "Joint '%s' must expose exactly one velocity state interface.",
        joint.name.c_str());

      return false;
    }

    if (!parseWheelConfiguration(wheel)) {
      return false;
    }
  }

  return validateWheelMapping();
}

bool RoverHardwareInterface::parseWheelConfiguration(
  std::size_t wheel_index)
{
  if (wheel_index >= WHEEL_COUNT) {
    return false;
  }

  const auto & joint =
    hardware_info_.joints[wheel_index];

  const auto slave_it =
    joint.parameters.find("slave_id");

  if (slave_it == joint.parameters.end())
  {
    RCLCPP_ERROR(
      logger(),
      "Joint '%s' requires a 'slave_id' parameter on the shared RS485 bus.",
      joint.name.c_str());

    return false;
  }

  long long slave_id = 0;

  if (
    !parseInteger(slave_it->second, slave_id) ||
    slave_id < 1 ||
    slave_id > 4)
  {
    RCLCPP_ERROR(
      logger(),
      "Joint '%s' has slave_id '%s'. "
      "This rover is confirmed to use IDs 1 through 4.",
      joint.name.c_str(),
      slave_it->second.c_str());

    return false;
  }

  const auto gear_it = joint.parameters.find("gear_ratio");
  const auto mirror_it = joint.parameters.find("mirrored");
  const auto rpm_it = joint.parameters.find("motor_rpm_limit");
  double gear = 0.0, rpm = 0.0;
  if (gear_it == joint.parameters.end() ||
      rpm_it == joint.parameters.end() ||
      mirror_it == joint.parameters.end() ||
      !parsePositiveDouble(gear_it->second, gear) ||
      !parsePositiveDouble(rpm_it->second, rpm) ||
      (mirror_it->second != "true" && mirror_it->second != "false")) {
    RCLCPP_ERROR(logger(), "Joint '%s' requires valid gear_ratio, motor_rpm_limit and mirrored flag.",
      joint.name.c_str());
    return false;
  }
  // Mirroring describes the wheel mounting, independently of the shared bus.
  wheels_[wheel_index].gear_ratio = gear;
  wheels_[wheel_index].motor_rpm_limit = rpm;
  wheels_[wheel_index].mirrored = mirror_it->second == "true";

  wheels_[wheel_index].joint_name = joint.name;
  wheels_[wheel_index].slave_id =
    static_cast<std::uint8_t>(slave_id);

  return true;
}

bool RoverHardwareInterface::validateWheelMapping() const
{
  std::array<bool, 5> seen_slave_ids{
    false, false, false, false, false
  };

  for (std::size_t wheel = 0; wheel < WHEEL_COUNT; ++wheel) {
    const std::uint8_t slave_id =
      wheels_[wheel].slave_id;

    if (slave_id < 1 || slave_id > 4) {
      RCLCPP_ERROR(
        logger(),
        "Wheel '%s' has invalid slave ID %u.",
        wheels_[wheel].joint_name.c_str(),
        static_cast<unsigned int>(slave_id));

      return false;
    }

    if (seen_slave_ids[slave_id]) {
      RCLCPP_ERROR(
        logger(),
        "Modbus slave ID %u is assigned to more than one wheel.",
        static_cast<unsigned int>(slave_id));

      return false;
    }

    seen_slave_ids[slave_id] = true;
  }

  for (std::uint8_t id = 1; id <= 4; ++id) {
    if (!seen_slave_ids[id]) {
      RCLCPP_ERROR(
        logger(),
        "Confirmed Modbus slave ID %u is missing from the wheel mapping.",
        static_cast<unsigned int>(id));

      return false;
    }
  }

  for (std::size_t i = 0; i < WHEEL_COUNT; ++i) {
    for (std::size_t j = i + 1; j < WHEEL_COUNT; ++j) {
      if (wheels_[i].joint_name == wheels_[j].joint_name) {
        RCLCPP_ERROR(
          logger(),
          "Duplicate wheel joint name '%s'.",
          wheels_[i].joint_name.c_str());

        return false;
      }
    }
  }

  return true;
}

Bld305sDriver *
RoverHardwareInterface::driverForWheel(
  std::size_t wheel_index) noexcept
{
  if (wheel_index >= WHEEL_COUNT) {
    return nullptr;
  }

  return driver_.get();
}

const Bld305sDriver *
RoverHardwareInterface::driverForWheel(
  std::size_t wheel_index) const noexcept
{
  if (wheel_index >= WHEEL_COUNT) {
    return nullptr;
  }

  return driver_.get();
}

void RoverHardwareInterface::updateIoHeartbeat() noexcept
{
  last_io_heartbeat_ns_.store(
    steadyNowNs(),
    std::memory_order_release);
}

std::int64_t
RoverHardwareInterface::steadyNowNs() noexcept
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
    std::chrono::steady_clock::now().time_since_epoch()).count();
}

void RoverHardwareInterface::resetInterfaceStorage() noexcept
{
  const double unknown =
    std::numeric_limits<double>::quiet_NaN();

  for (std::size_t wheel = 0; wheel < WHEEL_COUNT; ++wheel) {
    command_velocity_rad_s_[wheel] = unknown;
    state_velocity_rad_s_[wheel] = unknown;

    raw_speed_state_[wheel] = 0;
    raw_speed_state_valid_[wheel] = false;

    communication_state_[wheel] =
      Bld305sDriver::CommunicationState::UNKNOWN;

    controller_state_[wheel] =
      Bld305sDriver::ControllerState::UNKNOWN;
  }

  telemetry_commands_.fill(0.0);
  telemetry_commands_valid_.fill(false);
  raw_fault_state_.fill(0);
  raw_temperature_state_.fill(0);
  raw_current_state_.fill(0);
  raw_fault_valid_.fill(false);
  raw_temperature_valid_.fill(false);
  raw_current_valid_.fill(false);
  raw_speed_state_ns_.fill(0);
  raw_fault_state_ns_.fill(0);
  raw_temperature_state_ns_.fill(0);
  raw_current_state_ns_.fill(0);
  telemetry_safety_fault_ = false;
  telemetry_safety_valid_ = false;
  telemetry_communication_fault_ = false;
  telemetry_communication_valid_ = false;
  last_rover_telemetry_ns_ = 0;
  last_gui_telemetry_ns_ = 0;
  {
    std::lock_guard<std::mutex> lock(telemetry_input_mutex_);
    telemetry_odometry_ns_ = 0;
    telemetry_linear_command_ns_ = 0;
    telemetry_odometry_ = nav_msgs::msg::Odometry{};
    telemetry_linear_command_ = geometry_msgs::msg::TwistStamped{};
  }

  last_io_heartbeat_ns_.store(
    0,
    std::memory_order_release);

  read_blocked_logged_.store(
    false,
    std::memory_order_release);

  write_blocked_logged_.store(
    false,
    std::memory_order_release);
}

void RoverHardwareInterface::closeDriver() noexcept
{
  if (driver_) {
    driver_->close();
  }

  transport_open_ = false;
}

}  // namespace chasmata_drivetrain_real_driver

PLUGINLIB_EXPORT_CLASS(
  chasmata_drivetrain_real_driver::RoverHardwareInterface,
  hardware_interface::SystemInterface)
