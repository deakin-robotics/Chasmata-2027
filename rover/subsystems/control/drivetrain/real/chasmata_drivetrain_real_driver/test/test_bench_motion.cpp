// Bench motion against four simulated BLD-305S drives. The real hardware
// interface and driver run; every libmodbus call is mocked, so no serial port
// is opened and nothing can move.
#include "chasmata_drivetrain_real_driver/rover_hardware_interface.hpp"

#include <modbus/modbus.h>
#include <rclcpp/rclcpp.hpp>
#include <rcutils/logging.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cmath>
#include <chrono>
#include <thread>
#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#define CHECK(e) do { if (!(e)) throw std::runtime_error(#e); } while(false)

struct _modbus {
  int slave{-1};
  bool connected{false};
};

namespace
{

struct Drive
{
  std::map<int, std::uint16_t> regs;
  bool present{true};              // answers at all
  bool garbled{false};             // CRC error, e.g. two drives answering at one address
  bool short_reply{false};         // wrong register count in the reply
  bool ignores_pole_pairs{false};  // keeps its stored pole pairs
  bool stuck_running{false};       // acknowledges stop but keeps running
  bool control_write_times_out{false};  // 0x0066 writes get no reply (broadcast unaffected)
  bool speed_write_times_out{false};    // 0x0056 writes get no reply
  std::map<int, int> read_errno;        // per-register read failure, e.g. ETIMEDOUT or an exception
  std::map<int, int> write_errno;       // per-register write failure (no echo)
};

struct WriteRecord
{
  int slave;
  int address;
  std::uint16_t value;
};

_modbus * context{nullptr};
std::array<Drive, 5> drives;  // index = slave ID 1..4
std::vector<WriteRecord> writes;      // since the last resetDrives()
std::vector<WriteRecord> all_writes;  // whole run, for the forbidden-register check
unsigned broadcasts{0};
std::atomic<unsigned> broadcast_events{0};
std::atomic<int> injected_fault_code{0};
std::atomic<int> mandatory_read_delay_ms{0};
std::atomic<bool> delay_optional_read{false};
std::atomic<bool> optional_read_started{false};
unsigned bus_calls{0};  // every slave select, read and write
std::map<int, unsigned> reads_by_address;  // since the last resetDrives()

void resetDrives()
{
  for (auto & d : drives) {
    d = Drive{};
    d.regs[0x0116] = 5;  // manual default pole pairs
    d.regs[0x0136] = 1;  // internal mode
    d.regs[0x0056] = 0x05DC;  // manual default speed setting: 1500 RPM
  }
  for (int id = 1; id <= 4; ++id) drives[id].regs[0x00A6] = static_cast<std::uint16_t>(id);
  writes.clear();
  reads_by_address.clear();
  broadcasts = 0;
}

bool allStopped()
{
  for (int id = 1; id <= 4; ++id) {
    if (drives[id].regs[0x0066] != 0) return false;
  }
  return true;
}

}  // namespace

extern "C" {
modbus_t * modbus_new_rtu(const char *, int, char, int, int)
{
  CHECK(context == nullptr);
  context = new _modbus;
  return context;
}
int modbus_set_response_timeout(modbus_t *, std::uint32_t, std::uint32_t) {return 0;}
int modbus_connect(modbus_t * m) {m->connected = true; return 0;}
void modbus_close(modbus_t * m) {m->connected = false;}
void modbus_free(modbus_t * m) {CHECK(m == context); delete m; context = nullptr;}
int modbus_set_slave(modbus_t * m, int slave)
{
  CHECK(m == context && m->connected);
  CHECK(slave >= 0 && slave <= 4);
  ++bus_calls;
  m->slave = slave;
  return 0;
}
int modbus_read_registers(modbus_t * m, int addr, int n, std::uint16_t * out)
{
  CHECK(m == context && m->connected && n == 1);
  ++bus_calls;
  CHECK(m->slave >= 1);  // never a read from the broadcast address
  Drive & d = drives[m->slave];
  if (!d.present) {errno = ETIMEDOUT; return -1;}
  if (d.garbled) {errno = EMBBADCRC; return -1;}
  ++reads_by_address[addr];
  if ((addr == 0x005F || addr == 0x0076) && mandatory_read_delay_ms.load() > 0)
    std::this_thread::sleep_for(std::chrono::milliseconds(mandatory_read_delay_ms.load()));
  if (addr == 0x0096 && delay_optional_read.exchange(false)) {
    optional_read_started.store(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    errno = ETIMEDOUT;
    return -1;
  }
  if (const auto it = d.read_errno.find(addr); it != d.read_errno.end()) {
    errno = it->second;  // libmodbus: exception N is MODBUS_ENOBASE + N
    return -1;
  }
  *out = addr == 0x0076 && injected_fault_code.load() != 0 ?
    static_cast<std::uint16_t>(injected_fault_code.load()) : d.regs[addr];
  return d.short_reply ? 2 : 1;
}
int modbus_write_register(modbus_t * m, int addr, const std::uint16_t value)
{
  CHECK(m == context && m->connected);
  ++bus_calls;
  writes.push_back({m->slave, addr, value});
  all_writes.push_back({m->slave, addr, value});
  if (m->slave == 0) {
    ++broadcasts;
    ++broadcast_events;
    for (int id = 1; id <= 4; ++id) {
      Drive & d = drives[id];
      if (d.present && !(d.stuck_running && value == 0)) d.regs[addr] = value;
    }
    // libmodbus 3.1.10 waits response_timeout for a reply that never comes.
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    errno = ETIMEDOUT;
    return -1;
  }
  Drive & d = drives[m->slave];
  if (!d.present) {errno = ETIMEDOUT; return -1;}
  if (d.garbled) {errno = EMBBADCRC; return -1;}
  if (const auto it = d.write_errno.find(addr); it != d.write_errno.end()) {
    errno = it->second;
    return -1;
  }
  if (addr == 0x0066 && d.control_write_times_out) {errno = ETIMEDOUT; return -1;}
  if (addr == 0x0056 && d.speed_write_times_out) {errno = ETIMEDOUT; return -1;}
  if (addr == 0x0066 && value == 0 && d.stuck_running) return 1;
  if (addr == 0x0116 && d.ignores_pole_pairs) return 1;
  d.regs[addr] = value;
  return 1;
}
}

namespace
{

using Hardware = chasmata_drivetrain_real_driver::RoverHardwareInterface;
using Params = hardware_interface::HardwareComponentInterfaceParams;
using CallbackReturn = hardware_interface::CallbackReturn;
using ReturnType = hardware_interface::return_type;

const rclcpp_lifecycle::State lifecycle_state;
const rclcpp::Time t0;
const rclcpp::Duration dt(0, 0);

Params params(bool bench)
{
  Params p;
  auto & info = p.hardware_info;
  info.name = "DCRDrivetrainBenchTest";
  info.type = "system";
  if (bench) {
    // Values from the bench timing working in the README.
    info.hardware_parameters = {
      {"serial_device", "/dev/bench-mock"}, {"baud_rate", "9600"}, {"parity", "N"},
      {"data_bits", "8"}, {"stop_bits", "1"}, {"response_timeout_ms", "50"},
      {"update_hz", "2"}, {"upstream_timeout_ms", "110"}, {"stop_deadline_ms", "300"},
      {"measured_stop_wire_budget_ms", "200"}, {"measured_worst_bus_cycle_ms", "245"},
      {"late_trigger_ms", "750"},
      {"bench_motion_enabled", "true"}, {"pole_pairs", "4"}, {"bench_rpm_cap", "300"},
      {"bench_stop_deadline_ms", "1500"}};
  } else {
    info.hardware_parameters = {
      {"serial_device", "/dev/bench-mock"}, {"baud_rate", "38400"}, {"parity", "N"},
      {"data_bits", "8"}, {"stop_bits", "1"},
      {"update_hz", "15"}, {"upstream_timeout_ms", "110"}, {"stop_deadline_ms", "300"},
      {"response_timeout_ms", "10"}, {"pole_pairs", "4"},
      {"measured_stop_wire_budget_ms", "48"}, {"measured_worst_bus_cycle_ms", "61"},
      {"late_trigger_ms", "100"}};
  }
  const std::array<std::string, 4> names{
    "front_left_wheel_joint", "rear_left_wheel_joint",
    "front_right_wheel_joint", "rear_right_wheel_joint"};
  for (std::size_t i = 0; i < names.size(); ++i) {
    hardware_interface::ComponentInfo joint;
    joint.name = names[i];
    joint.type = "joint";
    hardware_interface::InterfaceInfo velocity{};
    velocity.name = "velocity";
    joint.command_interfaces.push_back(velocity);
    joint.state_interfaces.push_back(velocity);
    joint.parameters = {
      {"slave_id", std::to_string(i + 1)}, {"gear_ratio", "50"},
      {"motor_rpm_limit", "2000"}, {"mirrored", i >= 2 ? "true" : "false"}};
    info.joints.push_back(joint);
  }
  return p;
}

ReturnType cycle(Hardware & hw)
{
  const auto r = hw.read(t0, dt);
  if (r != ReturnType::OK) return r;
  return hw.write(t0, dt);
}

struct ActiveBench
{
  std::unique_ptr<Hardware> hw = std::make_unique<Hardware>();
  std::vector<hardware_interface::CommandInterface> commands;
  std::vector<hardware_interface::StateInterface> states;

  ActiveBench()
  {
    CHECK(hw->on_init(params(true)) == CallbackReturn::SUCCESS);
    commands = hw->export_command_interfaces();
    states = hw->export_state_interfaces();
    CHECK(commands.size() == 4 && states.size() == 4);
    CHECK(hw->on_configure(lifecycle_state) == CallbackReturn::SUCCESS);
    CHECK(hw->on_activate(lifecycle_state) == CallbackReturn::SUCCESS);
    writes.clear();
    broadcasts = 0;
  }

  void command(std::size_t wheel, double rad_s) {(void)commands[wheel].set_value(rad_s);}

  // Exported wheel velocity, as the controllers see it. NaN means "no current reading".
  double velocity(std::size_t wheel) const
  {
    const auto value = states[wheel].get_optional<double>();
    CHECK(value.has_value());
    return *value;
  }
};

void testTemperatureAndCurrentUseExistingBusWhileMoving()
{
  resetDrives();
  auto executor = std::make_shared<rclcpp::executors::SingleThreadedExecutor>();
  hardware_interface::HardwareComponentParams p;
  p.hardware_info = params(true).hardware_info;
  p.executor = executor;
  p.clock = std::make_shared<rclcpp::Clock>();
  Hardware hw;
  CHECK(hw.init(p) == CallbackReturn::SUCCESS);
  CHECK(hw.get_node() != nullptr);
  auto commands = hw.export_command_interfaces();
  (void)hw.export_state_interfaces();
  CHECK(hw.on_configure(lifecycle_state) == CallbackReturn::SUCCESS);
  CHECK(hw.on_activate(lifecycle_state) == CallbackReturn::SUCCESS);
  for (auto & command : commands) (void)command.set_value(0.0);
  const auto before = reads_by_address[0x0096];
  const auto before_current = reads_by_address[0x00B6];
  CHECK(cycle(hw) == ReturnType::OK);
  CHECK(reads_by_address[0x0096] == before + 1);
  for (int i = 0; i < 12; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(cycle(hw) == ReturnType::OK);
  }
  CHECK(reads_by_address[0x00B6] > before_current);
  const auto moving_temp_before = reads_by_address[0x0096];
  const auto moving_current_before = reads_by_address[0x00B6];
  (void)commands[0].set_value(0.5);
  for (int i = 0; i < 12; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(cycle(hw) == ReturnType::OK);
  }
  CHECK(reads_by_address[0x0096] > moving_temp_before ||
    reads_by_address[0x00B6] > moving_current_before);
  auto observer = std::make_shared<rclcpp::Node>("bench_demand_observer");
  rover_drivetrain_interfaces::msg::DrivetrainTelemetry latest_live;
  bool got_live = false;
  auto telemetry_sub = observer->create_subscription<rover_drivetrain_interfaces::msg::DrivetrainTelemetry>(
    "/drivetrain/telemetry/gui", 10,
    [&](const rover_drivetrain_interfaces::msg::DrivetrainTelemetry & message) {
      latest_live = message;
      got_live = true;
    });
  executor->add_node(observer);
  auto live = observer->create_publisher<std_msgs::msg::Bool>("/drivetrain/driver/high_rate_enabled", 10);
  std_msgs::msg::Bool demand; demand.data = true;
  const auto before_live = reads_by_address[0x0096] + reads_by_address[0x00B6];
  for (int i = 0; i < 16; ++i) {
    live->publish(demand); executor->spin_some();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(cycle(hw) == ReturnType::OK);
    executor->spin_some();
  }
  CHECK(reads_by_address[0x0096] + reads_by_address[0x00B6] >= before_live + 3);
  const auto oldest_speed_age = [&latest_live] {
    std::uint32_t age = 0;
    for (const auto & wheel : latest_live.wheels) age = std::max(age, wheel.measured_speed_age_ms);
    return age;
  };
  const auto age_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  while ((!got_live || !latest_live.wheel_states_valid || oldest_speed_age() == 0) &&
    std::chrono::steady_clock::now() < age_deadline)
  {
    live->publish(demand); executor->spin_some();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(cycle(hw) == ReturnType::OK);
    executor->spin_some();
  }
  CHECK(got_live && latest_live.wheel_states_valid);
  const auto oldest_speed_age_ms = oldest_speed_age();
  CHECK(oldest_speed_age_ms > 0);
  CHECK(latest_live.wheel_states_age_ms == oldest_speed_age_ms);
  executor->remove_node(observer);
  CHECK(hw.on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

void testConfigurePublishesReportedFault()
{
  resetDrives();
  drives[1].regs[0x0076] = 2;
  auto executor = std::make_shared<rclcpp::executors::SingleThreadedExecutor>();
  hardware_interface::HardwareComponentParams p;
  p.hardware_info = params(true).hardware_info;
  p.executor = executor;
  p.clock = std::make_shared<rclcpp::Clock>();
  Hardware hw;
  CHECK(hw.init(p) == CallbackReturn::SUCCESS);
  auto observer = std::make_shared<rclcpp::Node>("bench_fault_observer");
  std::vector<std::int32_t> received;
  auto sub = observer->create_subscription<rover_drivetrain_interfaces::msg::DrivetrainTelemetry>("/drivetrain/telemetry/rover",
    rclcpp::QoS(4).reliable().transient_local(), [&](const rover_drivetrain_interfaces::msg::DrivetrainTelemetry & message) {
      if (message.wheels.size() > 0 && message.wheels[0].raw_fault_valid)
        received = {0, static_cast<std::int32_t>(message.wheels[0].raw_fault)};
    });
  executor->add_node(observer);
  CHECK(hw.on_configure(lifecycle_state) == CallbackReturn::ERROR);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (received.empty() && std::chrono::steady_clock::now() < deadline) {
    executor->spin_some(); std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  CHECK(received.size() == 2 && received[0] == 0 && received[1] == 2);
  executor->remove_node(observer);
}

void testProductionTimingRefusal()
{
  for (bool explicit_false : {true, false}) {
    resetDrives();
    auto p = params(false);
    if (explicit_false) p.hardware_info.hardware_parameters["bench_motion_enabled"] = "false";
    Hardware hw;
    // The 38400 baud wire-time floor exceeds 50% of a 15 Hz cycle.
    CHECK(hw.on_init(p) == CallbackReturn::ERROR);
  }
  // Without bench mode, 9600 baud and a lower rate are still refused.
  for (const auto & [key, value] : std::vector<std::pair<std::string, std::string>>{
      {"baud_rate", "9600"}, {"update_hz", "2"}}) {
    auto p = params(false);
    p.hardware_info.hardware_parameters[key] = value;
    Hardware hw;
    CHECK(hw.on_init(p) == CallbackReturn::ERROR);
  }
}

void testBenchParameterRefusals()
{
  for (const auto & key : {"pole_pairs", "bench_rpm_cap", "bench_stop_deadline_ms"}) {
    auto p = params(true);
    p.hardware_info.hardware_parameters.erase(key);
    Hardware hw;
    CHECK(hw.on_init(p) == CallbackReturn::ERROR);
  }
  for (const auto & [key, value] : std::vector<std::pair<std::string, std::string>>{
      {"bench_rpm_cap", "501"}, {"bench_rpm_cap", "0"}, {"pole_pairs", "0"},
      {"pole_pairs", "256"}, {"bench_motion_enabled", "True"}, {"update_hz", "2.5"},
      {"baud_rate", "19200"},
      {"measured_worst_bus_cycle_ms", "100"},     // below the 187.5 ms wire floor
      {"measured_stop_wire_budget_ms", "100"},    // below the 153.6 ms stop floor
      {"bench_stop_deadline_ms", "1000"},        // < 110 + 2 x 500 + 200
      {"bench_stop_deadline_ms", "5001"},
      {"stop_deadline_ms", "300.1"}}) {
    auto p = params(true);
    p.hardware_info.hardware_parameters[key] = value;
    Hardware hw;
    CHECK(hw.on_init(p) == CallbackReturn::ERROR);
  }
  {
    auto p = params(true);
    p.hardware_info.hardware_parameters["bench_stop_deadline_ms"] = "5000";
    Hardware hw;
    CHECK(hw.on_init(p) == CallbackReturn::SUCCESS);
  }
}

void testConfigureRefusals()
{
  auto expect_configure_refused = [](auto && break_drives) {
      resetDrives();
      break_drives();
      Hardware hw;
      CHECK(hw.on_init(params(true)) == CallbackReturn::SUCCESS);
      CHECK(hw.on_configure(lifecycle_state) == CallbackReturn::ERROR);
      CHECK(hw.on_activate(lifecycle_state) == CallbackReturn::ERROR);
      CHECK(writes.empty());
    };
  expect_configure_refused([] {drives[3].regs[0x00A6] = 1;});   // wrong ID
  expect_configure_refused([] {drives[2].regs[0x0076] = 8;});   // fault present (stalled)
  expect_configure_refused([] {drives[1].garbled = true;});     // two drives answering at ID 1
  expect_configure_refused([] {drives[2].short_reply = true;}); // malformed reply
  expect_configure_refused([] {drives[4].present = false;});    // shared address: ID 4 silent
}

void testActivationSequence()
{
  resetDrives();
  Hardware hw;
  CHECK(hw.on_init(params(true)) == CallbackReturn::SUCCESS);
  CHECK(hw.on_configure(lifecycle_state) == CallbackReturn::SUCCESS);
  CHECK(writes.empty());  // configure only reads
  CHECK(hw.on_activate(lifecycle_state) == CallbackReturn::SUCCESS);
  CHECK(writes.size() == 17);
  // First of all: a broadcast stop (address 0, 0x0066 = 0), before any per-drive write.
  CHECK(writes[0].slave == 0 && writes[0].address == 0x0066 && writes[0].value == 0);
  CHECK(broadcasts == 1);
  for (int id = 1; id <= 4; ++id) {
    const auto base = 1 + static_cast<std::size_t>(id - 1) * 4;
    CHECK(writes[base].slave == id && writes[base].address == 0x0136 && writes[base].value == 1);
    CHECK(writes[base + 1].address == 0x0116 && writes[base + 1].value == 4);
    CHECK(writes[base + 2].address == 0x0056 && writes[base + 2].value == 0);  // before stop
    CHECK(writes[base + 3].address == 0x0066 && writes[base + 3].value == 0);
    CHECK(drives[id].regs[0x0116] == 4);
    CHECK(drives[id].regs[0x0056] == 0);  // stored 1500 RPM setpoint zeroed
  }
  CHECK(hw.on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

void testActivationBroadcastsStopFirst()
{
  // A drive left running that will not accept the stop: activation refuses
  // after the initial broadcast, with no per-drive write at all.
  resetDrives();
  drives[2].regs[0x0066] = 1;
  drives[2].stuck_running = true;
  {
    Hardware hw;
    CHECK(hw.on_init(params(true)) == CallbackReturn::SUCCESS);
    CHECK(hw.on_configure(lifecycle_state) == CallbackReturn::SUCCESS);
    CHECK(hw.on_activate(lifecycle_state) == CallbackReturn::ERROR);
    CHECK(broadcasts >= 1);
    for (const auto & w : writes) CHECK(w.slave == 0);  // broadcasts only
    drives[2].stuck_running = false;  // let the destructor's stop be accepted
  }
  CHECK(allStopped());
}

void testPolePairsMismatchRefusesAndStopsAll()
{
  resetDrives();
  drives[2].ignores_pole_pairs = true;
  for (int id = 1; id <= 4; ++id) drives[id].regs[0x0066] = 1;  // pretend running
  Hardware hw;
  CHECK(hw.on_init(params(true)) == CallbackReturn::SUCCESS);
  CHECK(hw.on_configure(lifecycle_state) == CallbackReturn::SUCCESS);
  CHECK(hw.on_activate(lifecycle_state) == CallbackReturn::ERROR);
  CHECK(broadcasts >= 1);
  CHECK(allStopped());
  CHECK(hw.write(t0, dt) == ReturnType::ERROR);
}

// Activation for one drive set-up; true if it succeeded. Failures must stop all four.
bool activateWith(const std::function<void()> & set_up_drives)
{
  resetDrives();
  for (int id = 1; id <= 4; ++id) drives[id].regs[0x0066] = 1;  // pretend running
  set_up_drives();
  Hardware hw;
  CHECK(hw.on_init(params(true)) == CallbackReturn::SUCCESS);
  CHECK(hw.on_configure(lifecycle_state) == CallbackReturn::SUCCESS);
  const bool ok = hw.on_activate(lifecycle_state) == CallbackReturn::SUCCESS;
  if (!ok) {
    CHECK(broadcasts >= 1);
    CHECK(allStopped());
    CHECK(hw.write(t0, dt) == ReturnType::ERROR);
  } else {
    CHECK(hw.on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
  }
  return ok;
}

void testControlModeConfirmedByWriteEchoOnly()
{
  // Bench 2026-11-12: every drive times out on a 0x0136 read (errno 110). The
  // FC06 write echo is the confirmation, so activation succeeds and never reads it.
  CHECK(activateWith([] {
      for (int id = 1; id <= 4; ++id) drives[id].read_errno[0x0136] = ETIMEDOUT;
    }));
  std::size_t mode_writes = 0;
  for (const auto & w : writes) mode_writes += w.address == 0x0136 && w.value == 1;
  CHECK(mode_writes == 4);
  CHECK(reads_by_address[0x0136] == 0);

  // A failed 0x0136 write (no echo) still refuses, and stops all four.
  CHECK(!activateWith([] {drives[2].write_errno[0x0136] = ETIMEDOUT;}));
  CHECK(!activateWith([] {drives[2].write_errno[0x0136] = EMBXILADD;}));  // exception reply

  // The 0x0116 read-back stays strict: no exception or timeout is accepted.
  CHECK(!activateWith([] {drives[2].read_errno[0x0116] = ETIMEDOUT;}));
  CHECK(!activateWith([] {drives[2].read_errno[0x0116] = EMBXILADD;}));
}

void testSpeedZeroWriteFailureRefuses()
{
  // 0x0056 has no documented read-back: a missing write echo refuses.
  CHECK(!activateWith([] {drives[3].speed_write_times_out = true;}));
  bool stop_after_failed_speed = false;
  for (const auto & w : writes) {
    stop_after_failed_speed |= w.slave == 3 && w.address == 0x0066;
  }
  CHECK(!stop_after_failed_speed);  // refused before its per-drive stop; the broadcast stopped it
}

void testMotionConversionAndChangeOnlyWrites()
{
  resetDrives();
  ActiveBench bench;
  bench.command(0, 1.0);     // 477.5 motor RPM -> clamped to 300, forward
  bench.command(1, 0.0001);  // 0.05 motor RPM -> deadband: stop
  bench.command(2, 1.0);     // mirrored: reverse, clamped to 300
  bench.command(3, -0.1);    // -47.7 RPM, mirrored -> forward 48

  // Cycle 1: from stop, speed first.
  CHECK(cycle(*bench.hw) == ReturnType::OK);
  CHECK(drives[1].regs[0x0056] == 300 && drives[1].regs[0x0066] == 0);
  CHECK(drives[3].regs[0x0056] == 300 && drives[3].regs[0x0066] == 0);
  CHECK(drives[4].regs[0x0056] == 48 && drives[4].regs[0x0066] == 0);
  CHECK(writes.size() == 3);  // wheel 2 is stopped and unchanged: nothing sent

  // Cycle 2: then direction.
  CHECK(cycle(*bench.hw) == ReturnType::OK);
  CHECK(drives[1].regs[0x0066] == 1);
  CHECK(drives[3].regs[0x0066] == 2);
  CHECK(drives[4].regs[0x0066] == 1);
  CHECK(drives[2].regs[0x0066] == 0);
  CHECK(writes.size() == 6);

  // Cycle 3: nothing changed and nothing is due yet.
  CHECK(cycle(*bench.hw) == ReturnType::OK);
  CHECK(writes.size() == 6);

  // Reversal goes through stop. The mock drive reports 0 RPM, so the first
  // 0x005F read after the stop clears the hold; the direction goes at the
  // acknowledged 300 RPM (within the cap), and the new 239 RPM follows.
  bench.command(0, -0.5);  // 238.7 RPM reverse
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // cycle 3: stop
  CHECK(drives[1].regs[0x0066] == 0);
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // cycle 4: 0x005F reads 0, so direction
  CHECK(drives[1].regs[0x0066] == 2 && drives[1].regs[0x0056] == 300);
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // cycle 5: new speed
  CHECK(drives[1].regs[0x0056] == 239);
  CHECK(broadcasts == 0);
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

void startMoving(ActiveBench & bench)
{
  for (std::size_t w = 0; w < 4; ++w) bench.command(w, 0.2);
  CHECK(cycle(*bench.hw) == ReturnType::OK);
  CHECK(cycle(*bench.hw) == ReturnType::OK);
  CHECK(!allStopped());
  writes.clear();
}

void testFaultBroadcastsStop()
{
  resetDrives();
  ActiveBench bench;
  startMoving(bench);  // two cycles; the next one reads 0x005F, the one after 0x0076
  drives[4].regs[0x0076] = 1;  // overcurrent
  CHECK(cycle(*bench.hw) == ReturnType::OK);
  CHECK(broadcasts == 0);
  CHECK(bench.hw->read(t0, dt) == ReturnType::ERROR);
  CHECK(broadcasts >= 1);
  CHECK(allStopped());
  // Latched: no motion command is ever sent again until re-activation.
  const auto sent = writes.size();
  CHECK(bench.hw->write(t0, dt) == ReturnType::ERROR);
  CHECK(cycle(*bench.hw) == ReturnType::ERROR);
  CHECK(writes.size() == sent);
  drives[4].regs[0x0076] = 0;
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

void testLossBroadcastsStop()
{
  resetDrives();
  ActiveBench bench;
  startMoving(bench);
  drives[3].present = false;
  CHECK(cycle(*bench.hw) == ReturnType::OK);   // missed 1
  CHECK(cycle(*bench.hw) == ReturnType::OK);   // missed 2: data invalid
  CHECK(broadcasts == 0);
  // Missed 3. A silent drive has also failed two speed polls by now, so speed
  // freshness stops all four in read(), on the same cycle as the loss.
  CHECK(cycle(*bench.hw) == ReturnType::ERROR);
  CHECK(broadcasts >= 1);
  for (int id : {1, 2, 4}) CHECK(drives[id].regs[0x0066] == 0);  // never one side only
  drives[3].present = true;
  drives[3].regs[0x0066] = 0;
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

void testLossByFailedWritesBroadcastsStop()
{
  // Reads keep succeeding, so neither freshness check fires; only the cycle
  // health (lost after 3 missed cycles) catches a drive whose writes fail.
  resetDrives();
  ActiveBench bench;
  startMoving(bench);
  drives[3].speed_write_times_out = true;
  bench.command(2, 0.3);  // force a speed write to drive 3 every cycle
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // speed write fails: missed 1
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // re-sent, fails: missed 2
  CHECK(broadcasts == 0);
  CHECK(bench.hw->read(t0, dt) == ReturnType::OK);      // reads still fine
  CHECK(bench.hw->write(t0, dt) == ReturnType::ERROR);  // missed 3: lost -> stop all
  CHECK(broadcasts >= 1);
  CHECK(allStopped());
  drives[3].speed_write_times_out = false;
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

// After startMoving() the cycle index is 2: even cycles read 0x005F, odd ones 0x0076.

void testFailedFaultPollsStopAll()
{
  resetDrives();
  ActiveBench bench;
  startMoving(bench);
  // Fault reads fail on one drive while its speed reads keep succeeding. Each
  // good speed read resets the cycle-health miss counter, so the drive is
  // never "lost"; fault freshness must catch it instead.
  drives[3].read_errno[0x0076] = ETIMEDOUT;
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // speed read OK
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // fault poll 1 fails: not yet a stop
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // speed read OK again
  CHECK(broadcasts == 0);
  CHECK(bench.hw->read(t0, dt) == ReturnType::ERROR);  // fault poll 2 fails: stop all
  // 2 failed polls = 2 poll intervals = 2 s at 2 Hz, inside the 2.5 s limit.
  CHECK(broadcasts >= 1);
  CHECK(allStopped());
  CHECK(cycle(*bench.hw) == ReturnType::ERROR);  // latched like a fault
  drives[3].read_errno.clear();
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

void testOneFailedFaultPollRecovers()
{
  resetDrives();
  ActiveBench bench;
  startMoving(bench);
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // speed
  drives[3].read_errno[0x0076] = ETIMEDOUT;
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // fault poll fails once
  drives[3].read_errno.clear();
  for (int i = 0; i < 8; ++i) {  // four more good fault polls
    CHECK(cycle(*bench.hw) == ReturnType::OK);
  }
  CHECK(broadcasts == 0);
  CHECK(!allStopped());
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

void testFaultFreshnessResetsOnActivation()
{
  resetDrives();
  ActiveBench bench;
  startMoving(bench);
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // speed
  drives[3].read_errno[0x0076] = ETIMEDOUT;
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // fault poll 1 fails
  drives[3].read_errno.clear();
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
  CHECK(bench.hw->on_activate(lifecycle_state) == CallbackReturn::SUCCESS);
  broadcasts = 0;
  // Without the reset this failed poll would be the second in a row and stop.
  drives[3].read_errno[0x0076] = ETIMEDOUT;
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // cycle 0: speed
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // cycle 1: first failed poll since activation
  CHECK(broadcasts == 0);
  drives[3].read_errno.clear();
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

// Speed reads fail on one drive (wheel index 2, ID 3) while its fault reads
// keep succeeding. Each good fault read resets the cycle-health miss counter,
// so the drive is never "lost" and telemetryValid() stays true; speed
// freshness must catch it. Exported velocity is never NaN: diff_drive_controller
// returns ERROR on NaN feedback before writing wheel commands, which would
// also skip its cmd_vel-timeout zero.

// What diff_drive_controller 4.42.1 checks before writing wheel commands
// (closed loop): any NaN left or right feedback means return ERROR, no write.
// Left wheels are indices 0 and 1, right wheels 2 and 3.
bool diffDriveWouldRefuse(const ActiveBench & bench)
{
  for (std::size_t index = 0; index < 2; ++index) {
    if (std::isnan(bench.velocity(index)) || std::isnan(bench.velocity(index + 2))) return true;
  }
  return false;
}

void testFailedSpeedPollsStopAll()
{
  resetDrives();
  ActiveBench bench;
  drives[3].regs[0x005F] = 300;  // 300 motor RPM -> 0.628 rad/s at the wheel
  startMoving(bench);  // cycle 0 read 0x005F, cycle 1 read 0x0076
  const double last_good = bench.velocity(2);
  CHECK(std::isfinite(last_good) && last_good != 0.0);
  drives[3].read_errno[0x005F] = ETIMEDOUT;
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // speed poll 1 fails: not yet a stop
  CHECK(bench.velocity(2) == last_good);      // last good value kept, never NaN
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // fault read OK
  CHECK(bench.velocity(2) == last_good);
  CHECK(broadcasts == 0);
  CHECK(bench.hw->read(t0, dt) == ReturnType::ERROR);  // speed poll 2 fails: stop all
  // 2 failed polls = 2 poll intervals = 2 s at 2 Hz, inside the 2.5 s limit.
  CHECK(broadcasts >= 1);
  CHECK(allStopped());
  CHECK(!diffDriveWouldRefuse(bench));
  CHECK(cycle(*bench.hw) == ReturnType::ERROR);  // latched
  drives[3].read_errno.clear();
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

void testOneFailedSpeedPollRecovers()
{
  resetDrives();
  ActiveBench bench;
  drives[3].regs[0x005F] = 300;
  startMoving(bench);
  const double last_good = bench.velocity(2);
  drives[3].read_errno[0x005F] = ETIMEDOUT;
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // speed poll fails once
  CHECK(bench.velocity(2) == last_good);
  drives[3].read_errno.clear();
  drives[3].regs[0x005F] = 450;  // the next good read must replace the kept value
  for (int i = 0; i < 8; ++i) {  // four more good speed polls
    CHECK(cycle(*bench.hw) == ReturnType::OK);
  }
  CHECK(std::isfinite(bench.velocity(2)) && bench.velocity(2) != last_good);  // fresh reading
  // Magnitudes: the sign follows the last direction written, which changed
  // after last_good was read (this wheel is mirrored, so it now runs reverse).
  CHECK(std::abs(std::abs(bench.velocity(2)) / std::abs(last_good) - 1.5) < 1e-9);  // 450 / 300
  CHECK(broadcasts == 0);
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

void testSpeedFreshnessResetsOnActivation()
{
  resetDrives();
  ActiveBench bench;
  drives[3].regs[0x005F] = 300;
  for (std::size_t w = 0; w < 4; ++w) CHECK(bench.velocity(w) == 0.0);  // first activation
  startMoving(bench);
  CHECK(bench.velocity(2) != 0.0);
  drives[3].read_errno[0x005F] = ETIMEDOUT;
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // speed poll 1 fails
  drives[3].read_errno.clear();
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // fault read
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
  drives[3].regs[0x005F] = 0;  // run down, so reactivation's standstill check passes
  CHECK(bench.hw->on_activate(lifecycle_state) == CallbackReturn::SUCCESS);
  broadcasts = 0;
  // Activation just confirmed all four stopped: export 0, not a pre-activation value.
  for (std::size_t w = 0; w < 4; ++w) CHECK(bench.velocity(w) == 0.0);
  // Without the reset this failed poll would be the second in a row and stop.
  drives[3].read_errno[0x005F] = ETIMEDOUT;
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // cycle 0: first failed speed poll since activation
  CHECK(bench.velocity(2) == 0.0);            // kept: the activation value
  CHECK(broadcasts == 0);
  drives[3].read_errno.clear();
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

void testDiffDriveNeverSeesNaN()
{
  resetDrives();
  ActiveBench bench;
  for (int id = 1; id <= 4; ++id) drives[id].regs[0x005F] = static_cast<std::uint16_t>(100 * id);
  CHECK(!diffDriveWouldRefuse(bench));  // straight after activation, before any read
  startMoving(bench);
  CHECK(!diffDriveWouldRefuse(bench));
  // A single failed speed read.
  drives[3].read_errno[0x005F] = ETIMEDOUT;
  CHECK(cycle(*bench.hw) == ReturnType::OK);
  CHECK(!diffDriveWouldRefuse(bench));
  drives[3].read_errno.clear();
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // fault read
  // A drive goes silent: after 2 missed cycles telemetryValid() is false.
  drives[2].present = false;
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // missed 1 (speed poll fails)
  CHECK(!diffDriveWouldRefuse(bench));
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // missed 2 (fault poll fails): data invalid
  CHECK(!diffDriveWouldRefuse(bench));
  // Second failed speed poll: stop all four. Still no NaN for the controller.
  CHECK(cycle(*bench.hw) == ReturnType::ERROR);
  CHECK(!diffDriveWouldRefuse(bench));
  drives[2].present = true;
  drives[2].regs[0x0066] = 0;
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
  CHECK(!diffDriveWouldRefuse(bench));
}

void testFailedDirectionWriteStopsAll()
{
  resetDrives();
  ActiveBench bench;
  startMoving(bench);
  drives[2].control_write_times_out = true;
  bench.command(1, -0.2);  // wheel 2 must reverse: its stop write fails
  CHECK(cycle(*bench.hw) == ReturnType::ERROR);
  CHECK(broadcasts >= 1);
  CHECK(allStopped());  // all four, not just the wheel that failed
  CHECK(cycle(*bench.hw) == ReturnType::ERROR);  // latched
  drives[2].control_write_times_out = false;
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

void testDeactivateBroadcastsAndConfirms()
{
  resetDrives();
  {
    ActiveBench bench;
    startMoving(bench);
    CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
    CHECK(broadcasts >= 1);
    CHECK(allStopped());
    CHECK(bench.hw->write(t0, dt) == ReturnType::ERROR);
  }
  resetDrives();
  {
    ActiveBench bench;
    startMoving(bench);
    drives[2].stuck_running = true;
    CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::FAILURE);  // stays active
    CHECK(broadcasts >= 2);  // retried until the deadline
    CHECK(bench.hw->write(t0, dt) == ReturnType::ERROR);  // stop latched
    drives[2].stuck_running = false;
    CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
    CHECK(allStopped());
  }
}

void testShutdownAndErrorStop()
{
  for (bool error : {false, true}) {
    resetDrives();
    ActiveBench bench;
    startMoving(bench);
    const auto r = error ? bench.hw->on_error(lifecycle_state) :
      bench.hw->on_shutdown(lifecycle_state);
    CHECK(r == CallbackReturn::SUCCESS);
    CHECK(broadcasts >= 1);
    CHECK(allStopped());
  }
}

// Wheel rad/s for a motor RPM at the 50:1 test gearbox (unmirrored wheel).
double radSFor(double motor_rpm) {return motor_rpm / (60.0 / (2.0 * 3.14159265358979323846)) / 50.0;}

void testSkippedStopWriteBroadcasts()
{
  resetDrives();
  ActiveBench bench;
  startMoving(bench);  // next cycle (2) reads 0x005F
  bench.command(2, 0.0);  // wheel 2 (ID 3) must stop...
  drives[3].read_errno[0x005F] = ETIMEDOUT;  // ...but its read fails first, so its stop is skipped
  CHECK(bench.hw->read(t0, dt) == ReturnType::OK);
  CHECK(broadcasts == 0);
  CHECK(bench.hw->write(t0, dt) == ReturnType::ERROR);  // broadcast instead of a one-side stop
  CHECK(broadcasts >= 1);
  CHECK(allStopped());
  drives[3].read_errno.clear();
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

void testFailedStopWriteBroadcasts()
{
  resetDrives();
  ActiveBench bench;
  startMoving(bench);
  bench.command(2, 0.0);
  drives[3].control_write_times_out = true;  // the stop is sent but never acknowledged
  CHECK(bench.hw->read(t0, dt) == ReturnType::OK);
  CHECK(bench.hw->write(t0, dt) == ReturnType::ERROR);
  CHECK(broadcasts >= 1);
  CHECK(allStopped());
  drives[3].control_write_times_out = false;
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

void testRampingCommandStartsFromStop()
{
  // The target alternates between 100 and 101 RPM every cycle: once 100 RPM
  // is acknowledged, the direction is written next even though 101 is wanted.
  resetDrives();
  ActiveBench bench;
  bench.command(0, radSFor(100.0));
  CHECK(cycle(*bench.hw) == ReturnType::OK);
  CHECK(drives[1].regs[0x0056] == 100 && drives[1].regs[0x0066] == 0);
  bench.command(0, radSFor(101.0));
  CHECK(cycle(*bench.hw) == ReturnType::OK);
  CHECK(drives[1].regs[0x0066] == 1);  // started at the acknowledged 100
  bench.command(0, radSFor(100.0));
  CHECK(cycle(*bench.hw) == ReturnType::OK);
  bench.command(0, radSFor(101.0));
  CHECK(cycle(*bench.hw) == ReturnType::OK);
  CHECK(drives[1].regs[0x0066] == 1 && drives[1].regs[0x0056] == 101);  // speed follows
  CHECK(broadcasts == 0);
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

void testReversalWaitsForNearZeroSpeed()
{
  resetDrives();
  ActiveBench bench;
  bench.command(0, radSFor(240.0));
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // cycle 0: speed
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // cycle 1: forward
  CHECK(drives[1].regs[0x0066] == 1);
  drives[1].regs[0x005F] = 240;  // the motor is turning
  bench.command(0, -radSFor(240.0));
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // cycle 2: stop
  CHECK(drives[1].regs[0x0066] == 0);
  // 0x005F keeps reading 240 (still running down): no reverse, however long.
  for (int i = 0; i < 8; ++i) {
    CHECK(cycle(*bench.hw) == ReturnType::OK);
    CHECK(drives[1].regs[0x0066] == 0);
  }
  drives[1].regs[0x005F] = 6;  // just above near zero (5): still waits
  CHECK(cycle(*bench.hw) == ReturnType::OK);
  CHECK(cycle(*bench.hw) == ReturnType::OK);
  CHECK(drives[1].regs[0x0066] == 0);
  drives[1].regs[0x005F] = 3;  // near zero: the next speed read clears the hold
  CHECK(cycle(*bench.hw) == ReturnType::OK);
  CHECK(cycle(*bench.hw) == ReturnType::OK);
  CHECK(drives[1].regs[0x0066] == 2);
  CHECK(broadcasts == 0);
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

void testReversalFallbackWhenSpeedUnavailable()
{
  resetDrives();
  ActiveBench bench;
  bench.command(0, radSFor(240.0));
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // cycle 0: speed
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // cycle 1: forward
  drives[1].regs[0x005F] = 240;
  bench.command(0, -radSFor(240.0));
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // cycle 2: 0x005F reads 240, then stop
  drives[1].read_errno[0x005F] = ETIMEDOUT;   // no speed reading after the stop
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // cycle 3: 1 cycle since the stop
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // cycle 4: speed poll fails; 2 cycles
  CHECK(drives[1].regs[0x0066] == 0);
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // cycle 5: 3 cycles, no speed since: fallback
  CHECK(drives[1].regs[0x0066] == 2);
  drives[1].read_errno.clear();  // otherwise the next failed poll stops all four
  CHECK(broadcasts == 0);
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

void testRepeatedOnErrorReturnsFailure()
{
  resetDrives();
  ActiveBench bench;
  startMoving(bench);
  drives[2].stuck_running = true;
  // First on_error: stop not accepted within the deadline, then 10 s more of
  // broadcasts. FAILURE, and the bus stays open.
  CHECK(bench.hw->on_error(lifecycle_state) == CallbackReturn::FAILURE);
  CHECK(context != nullptr && context->connected);
  const auto after_first = broadcasts;
  CHECK(after_first >= 2);
  // A repeated on_error broadcasts again and returns FAILURE again.
  CHECK(bench.hw->on_error(lifecycle_state) == CallbackReturn::FAILURE);
  CHECK(broadcasts > after_first);
  CHECK(context != nullptr && context->connected);
  // Once the drive accepts the stop, on_error succeeds and closes the bus.
  drives[2].stuck_running = false;
  CHECK(bench.hw->on_error(lifecycle_state) == CallbackReturn::SUCCESS);
  CHECK(allStopped());
  CHECK(context == nullptr);
}

void testReadWhileInactiveIsOkAndSilent()
{
  resetDrives();
  Hardware hw;
  CHECK(hw.on_init(params(true)) == CallbackReturn::SUCCESS);
  CHECK(hw.on_configure(lifecycle_state) == CallbackReturn::SUCCESS);
  auto calls = bus_calls;
  CHECK(hw.read(t0, dt) == ReturnType::OK);  // configured, not yet active
  CHECK(bus_calls == calls);
  CHECK(hw.on_activate(lifecycle_state) == CallbackReturn::SUCCESS);
  CHECK(hw.on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
  calls = bus_calls;
  CHECK(hw.read(t0, dt) == ReturnType::OK);  // after deactivation
  CHECK(bus_calls == calls);
}

// Captures formatted log lines, then passes them on to the normal handler.
std::vector<std::string> captured_logs;
rcutils_logging_output_handler_t previous_log_handler = nullptr;

void captureLog(
  const rcutils_log_location_t * location, int severity, const char * name,
  rcutils_time_point_value_t timestamp, const char * format, va_list * args)
{
  va_list copy;
  va_copy(copy, *args);
  char buffer[2048];
  std::vsnprintf(buffer, sizeof(buffer), format, copy);
  va_end(copy);
  captured_logs.emplace_back(buffer);
  if (previous_log_handler) previous_log_handler(location, severity, name, timestamp, format, args);
}

void testStopAcceptedLogsActualSpeed()
{
  resetDrives();
  ActiveBench bench;
  startMoving(bench);
  drives[1].regs[0x005F] = 0;
  drives[2].regs[0x005F] = 37;               // status 0, but still turning
  drives[3].read_errno[0x005F] = ETIMEDOUT;  // read fails: logged as n/a
  drives[4].regs[0x005F] = 2;
  previous_log_handler = rcutils_logging_get_output_handler();
  captured_logs.clear();
  rcutils_logging_set_output_handler(captureLog);
  const auto result = bench.hw->on_deactivate(lifecycle_state);
  rcutils_logging_set_output_handler(previous_log_handler);
  // The failed speed read does not change the result.
  CHECK(result == CallbackReturn::SUCCESS);
  CHECK(allStopped());
  const std::string expected = "0x005F raw motor RPM just after: front_left_wheel_joint(ID 1) 0 "
    "rear_left_wheel_joint(ID 2) 37 front_right_wheel_joint(ID 3) n/a "
    "rear_right_wheel_joint(ID 4) 2";
  bool found = false;
  for (const auto & line : captured_logs) {
    found |= line.find("stop accepted (status 0)") != std::string::npos &&
      line.find(expected) != std::string::npos;
  }
  CHECK(found);
  drives[3].read_errno.clear();
}

void testReactivationWaitsForStandstill()
{
  // Deactivate while a motor coasts, then reactivate. Activation forgets the
  // last direction, so the reversal hold cannot help; activation itself must
  // refuse until every drive's 0x005F reads near zero.
  resetDrives();
  ActiveBench bench;
  bench.command(0, radSFor(240.0));
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // speed
  CHECK(cycle(*bench.hw) == ReturnType::OK);  // forward
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);  // status 0 accepted
  drives[1].regs[0x005F] = 240;  // ...but still coasting
  writes.clear();
  CHECK(bench.hw->on_activate(lifecycle_state) == CallbackReturn::ERROR);
  for (const auto & w : writes) CHECK(w.slave == 0);  // only the initial broadcast stop
  CHECK(bench.hw->write(t0, dt) == ReturnType::ERROR);  // nothing can move
  // A failed 0x005F read is not standstill either.
  drives[1].regs[0x005F] = 0;
  drives[1].read_errno[0x005F] = ETIMEDOUT;
  CHECK(bench.hw->on_activate(lifecycle_state) == CallbackReturn::ERROR);
  drives[1].read_errno.clear();
  // Just above near zero still refuses; at or below 5 RPM it activates.
  drives[1].regs[0x005F] = 6;
  CHECK(bench.hw->on_activate(lifecycle_state) == CallbackReturn::ERROR);
  drives[1].regs[0x005F] = 0;
  CHECK(bench.hw->on_activate(lifecycle_state) == CallbackReturn::SUCCESS);
  // Motion works again from here.
  bench.command(0, -radSFor(240.0));
  CHECK(cycle(*bench.hw) == ReturnType::OK);
  CHECK(cycle(*bench.hw) == ReturnType::OK);
  CHECK(drives[1].regs[0x0066] == 2);
  CHECK(bench.hw->on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
}

}  // namespace

#ifdef DRIVETRAIN_ASYNC_WORKER_TEST
int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  resetDrives();
  auto executor = std::make_shared<rclcpp::executors::SingleThreadedExecutor>();
  hardware_interface::HardwareComponentParams p;
#ifdef DRIVETRAIN_PRODUCTION_WORKER_TEST
  p.hardware_info = params(false).hardware_info;
#else
  p.hardware_info = params(true).hardware_info;
#endif
  p.executor = executor;
  p.clock = std::make_shared<rclcpp::Clock>();
  Hardware hw;
#ifdef DRIVETRAIN_PRODUCTION_WORKER_TEST
  // The documented normal configuration cannot satisfy the restored 50% limit.
  CHECK(hw.init(p) == CallbackReturn::ERROR);
  rclcpp::shutdown();
  return 0;
#else
  CHECK(hw.init(p) == CallbackReturn::SUCCESS);
  auto commands = hw.export_command_interfaces();
  (void)hw.export_state_interfaces();
  CHECK(hw.on_configure(lifecycle_state) == CallbackReturn::SUCCESS);
  delay_optional_read.store(true);
  optional_read_started.store(false);
  CHECK(hw.on_activate(lifecycle_state) == CallbackReturn::SUCCESS);
  for (auto & command : commands) (void)command.set_value(0.5);
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(4);
  while (!optional_read_started.load() && std::chrono::steady_clock::now() < until) {
    CHECK(hw.read(t0, dt) == ReturnType::OK);
    CHECK(hw.write(t0, dt) == ReturnType::OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  CHECK(optional_read_started.load());
  const auto started = std::chrono::steady_clock::now();
  CHECK(hw.read(t0, dt) == ReturnType::OK);
  CHECK(hw.write(t0, dt) == ReturnType::OK);
  CHECK(std::chrono::steady_clock::now() - started < std::chrono::milliseconds(30));
  const auto broadcasts_before_stop = broadcast_events.load();
  for (auto & command : commands) (void)command.set_value(0.0);
  CHECK(hw.write(t0, dt) == ReturnType::OK);
  const auto stop_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (broadcast_events.load() == broadcasts_before_stop && std::chrono::steady_clock::now() < stop_deadline) {
    CHECK(hw.read(t0, dt) == ReturnType::OK);
    CHECK(hw.write(t0, dt) == ReturnType::OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  CHECK(broadcast_events.load() > broadcasts_before_stop);
  for (auto & command : commands) (void)command.set_value(0.5);
  const auto moving_until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (std::chrono::steady_clock::now() < moving_until) {
    CHECK(hw.read(t0, dt) == ReturnType::OK);
    CHECK(hw.write(t0, dt) == ReturnType::OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  const auto before_stale_stop = broadcast_events.load();
  const auto stale_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (broadcast_events.load() == before_stale_stop && std::chrono::steady_clock::now() < stale_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  CHECK(broadcast_events.load() > before_stale_stop);
  const auto failure_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (hw.write(t0, dt) == ReturnType::OK && std::chrono::steady_clock::now() < failure_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  CHECK(hw.write(t0, dt) == ReturnType::ERROR);
  CHECK(hw.on_deactivate(lifecycle_state) == CallbackReturn::SUCCESS);
  CHECK(reads_by_address[0x0096] > 0);
  CHECK(reads_by_address[0x00B6] > 0);
  mandatory_read_delay_ms.store(0);
  CHECK(allStopped());
  CHECK(hw.on_cleanup(lifecycle_state) == CallbackReturn::SUCCESS);
  CHECK(hw.on_configure(lifecycle_state) == CallbackReturn::SUCCESS);
  CHECK(hw.on_activate(lifecycle_state) == CallbackReturn::SUCCESS);
  injected_fault_code.store(2);
  const auto fault_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (hw.read(t0, dt) == ReturnType::OK && std::chrono::steady_clock::now() < fault_deadline) {
    (void)hw.write(t0, dt);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  CHECK(hw.read(t0, dt) == ReturnType::ERROR);
  injected_fault_code.store(0);
  CHECK(hw.on_error(lifecycle_state) == CallbackReturn::SUCCESS);
  CHECK(allStopped());
  CHECK(hw.on_cleanup(lifecycle_state) == CallbackReturn::SUCCESS);
  CHECK(hw.on_configure(lifecycle_state) == CallbackReturn::SUCCESS);
  CHECK(hw.on_activate(lifecycle_state) == CallbackReturn::SUCCESS);
  CHECK(hw.on_shutdown(lifecycle_state) == CallbackReturn::SUCCESS);
  CHECK(allStopped());
  rclcpp::shutdown();
#endif
}
#else
int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  testProductionTimingRefusal();
  testBenchParameterRefusals();
  testConfigureRefusals();
  testActivationSequence();
  testTemperatureAndCurrentUseExistingBusWhileMoving();
  testConfigurePublishesReportedFault();
  testPolePairsMismatchRefusesAndStopsAll();
  testMotionConversionAndChangeOnlyWrites();
  testFaultBroadcastsStop();
  testLossBroadcastsStop();
  testLossByFailedWritesBroadcastsStop();
  testFailedDirectionWriteStopsAll();
  testFailedSpeedPollsStopAll();
  testOneFailedSpeedPollRecovers();
  testSpeedFreshnessResetsOnActivation();
  testDiffDriveNeverSeesNaN();
  testFailedFaultPollsStopAll();
  testOneFailedFaultPollRecovers();
  testFaultFreshnessResetsOnActivation();
  testControlModeConfirmedByWriteEchoOnly();
  testSpeedZeroWriteFailureRefuses();
  testDeactivateBroadcastsAndConfirms();
  testShutdownAndErrorStop();
  testActivationBroadcastsStopFirst();
  testSkippedStopWriteBroadcasts();
  testFailedStopWriteBroadcasts();
  testRampingCommandStartsFromStop();
  testReversalWaitsForNearZeroSpeed();
  testReversalFallbackWhenSpeedUnavailable();
  testRepeatedOnErrorReturnsFailure();
  testReadWhileInactiveIsOkAndSilent();
  testStopAcceptedLogsActualSpeed();
  testReactivationWaitsForStandstill();

  // Nothing, in any test, ever wrote the baud, address or save register.
  for (const auto & w : all_writes) {
    CHECK(w.address != 0x00F6 && w.address != 0x00A6 && w.address != 0x80FF);
  }
  CHECK(!all_writes.empty());
  rclcpp::shutdown();
  std::cout << "bench motion mock tests passed (" << all_writes.size() << " writes checked)\n";
}

#endif
