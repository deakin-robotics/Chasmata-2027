#include "rover_node_impl.hpp"
#include "../drive/mock_drive_backend.hpp"
#include "../drive/real_drive_backend.hpp"
#include "../arm/mock_arm_backend.hpp"
#include "../arm/real_arm_backend.hpp"

namespace rover
{
class DisabledDriveBackend final : public DriveBackend
{
public:
  void request_mode(const std::string &) override { result_ = false; }
  void cancel_mode_request() override { result_.reset(); }
  std::optional<bool> take_mode_result() override { auto result = result_; result_.reset(); return result; }
  bool confirmed_mode_valid() const override { return false; }
  void on_joy(const sensor_msgs::msg::Joy &) override {}
private:
  std::optional<bool> result_;
};

// A disabled arm exposes no arm endpoints or simulated state.
class DisabledArmBackend final : public ArmBackend
{
public:
  void request_mode(const std::string &) override { result_ = false; }
  void cancel_mode_request() override { result_.reset(); }
  std::optional<bool> take_mode_result() override { auto result = result_; result_.reset(); return result; }
  void tick() override {}
  bool confirmed_mode_valid() const override { return false; }
private:
  std::optional<bool> result_;
};

RoverNode::RoverNode(std::unique_ptr<DriveBackend> drive_backend, const rclcpp::NodeOptions & options)
: Node("rover", options), drive_backend_(std::move(drive_backend))
{
  declare_parameter<double>("publish_rate_hz", 10.0);
  declare_parameter<double>("mode_ack_delay_ms", 150.0);
  declare_parameter<std::string>("drive_backend", "mock");
  declare_parameter<std::string>("arm_backend", "mock");
  declare_parameter<double>("drive_max_wheel_speed", 0.0);
  declare_parameter<double>("drive_wheel_radius", 0.0);
  declare_parameter<double>("drive_wheel_separation", 0.0);
  const auto rate = std::max(get_parameter("publish_rate_hz").as_double(), 1.0);
  ack_delay_ = std::max(get_parameter("mode_ack_delay_ms").as_double() / 1000.0, 0.0);
  if (!drive_backend_) {
    const auto backend = get_parameter("drive_backend").as_string();
    if (backend == "mock") {
      const auto configured_speed = get_parameter("drive_max_wheel_speed").as_double();
      drive_backend_ = std::make_unique<MockDriveBackend>(*this, ack_delay_, std::isfinite(configured_speed) && configured_speed > 0.0 ? configured_speed : 1.0);
    }
    else if (backend == "real") drive_backend_ = std::make_unique<RealDriveBackend>(*this, get_parameter("drive_max_wheel_speed").as_double(),
      get_parameter("drive_wheel_radius").as_double(), get_parameter("drive_wheel_separation").as_double());
    else if (backend == "disabled") drive_backend_ = std::make_unique<DisabledDriveBackend>();
    else throw std::invalid_argument("drive_backend must be mock, real or disabled");
  }

  const auto arm_backend = get_parameter("arm_backend").as_string();
  if (arm_backend == "mock" || arm_backend == "real")
    arm_backend_ = std::make_unique<ArmControlBackend>(*this, ack_delay_);
  else if (arm_backend == "disabled") arm_backend_ = std::make_unique<DisabledArmBackend>();
  else throw std::invalid_argument("arm_backend must be mock, real or disabled");

  const auto drive_telemetry_backend = get_parameter("drive_backend").as_string();

  fault_monitor_ = std::make_unique<telemetry::FaultMonitor>(*this,
    arm_backend != "disabled", drive_telemetry_backend != "disabled", arm_backend == "real",
    drive_telemetry_backend == "real");
  recovery_snapshot_ = std::make_unique<telemetry::RecoverySnapshot>(*this);
  drive_live_demand_ = std::make_unique<telemetry::LiveDemand>(*this,
    "/drivetrain/telemetry/high_rate_request", "/drivetrain/driver/high_rate_enabled");
  arm_live_demand_ = std::make_unique<telemetry::LiveDemand>(*this,
    "/arm/telemetry/high_rate_request", "/arm/driver/high_rate_enabled");

  arm_rearm_client_group_ = create_callback_group(rclcpp::CallbackGroupType::Reentrant);
  arm_rearm_client_ = create_client<std_srvs::srv::Trigger>(
    "/arm/driver/rearm", rclcpp::ServicesQoS(), arm_rearm_client_group_);
  arm_rearm_service_group_ = create_callback_group(
    rclcpp::CallbackGroupType::MutuallyExclusive, false);
  arm_rearm_service_ = create_service<std_srvs::srv::Trigger>("/arm/rearm",
    [this](const std_srvs::srv::Trigger::Request::SharedPtr,
      std_srvs::srv::Trigger::Response::SharedPtr response) {
      using namespace std::chrono_literals;
      response->success = false;
      if (!arm_rearm_client_->wait_for_service(500ms)) {
        response->message = "Selected arm driver rearm service is unavailable";
        return;
      }
      auto future = arm_rearm_client_->async_send_request(
        std::make_shared<std_srvs::srv::Trigger::Request>());
      if (future.wait_for(2s) != std::future_status::ready) {
        response->message = "Selected arm driver did not respond to rearm";
        return;
      }
      const auto driver_response = future.get();
      response->success = driver_response->success;
      response->message = driver_response->message;
    }, rclcpp::ServicesQoS(), arm_rearm_service_group_);
  arm_rearm_executor_ = std::make_unique<rclcpp::executors::SingleThreadedExecutor>();
  arm_rearm_executor_->add_callback_group(arm_rearm_service_group_, get_node_base_interface());
  arm_rearm_thread_ = std::thread([this]() { arm_rearm_executor_->spin(); });

  const auto retained = rclcpp::QoS(rclcpp::KeepLast(1)).reliable().transient_local();
  fma_publisher_ = create_publisher<shared_telemetry_interfaces::msg::FmaState>("/fma/state", retained);
  heartbeat_publisher_ = create_publisher<std_msgs::msg::Empty>("/rover/heartbeat",
    rclcpp::QoS(rclcpp::KeepLast(1)).reliable());

  subscriptions_.push_back(create_subscription<sensor_msgs::msg::Joy>("/drivetrain/control/joy", 10,
    [this](sensor_msgs::msg::Joy::SharedPtr message) { on_drive_joy(*message); }));
  subscriptions_.push_back(create_subscription<sensor_msgs::msg::Joy>("/arm/control/joy", 10,
    [this](sensor_msgs::msg::Joy::SharedPtr message) { on_arm_joy(*message); }));
  subscriptions_.push_back(create_subscription<std_msgs::msg::String>("/fma/drive/request", 10,
    [this](std_msgs::msg::String::SharedPtr message) { request_mode("drive", message->data); }));
  subscriptions_.push_back(create_subscription<std_msgs::msg::String>("/fma/arm/request", 10,
    [this](std_msgs::msg::String::SharedPtr message) { request_mode("arm", message->data); }));
  subscriptions_.push_back(create_subscription<std_msgs::msg::String>("/arm/override/request", 10,
    [this](std_msgs::msg::String::SharedPtr message) { request_override(message->data); }));
  subscriptions_.push_back(create_subscription<std_msgs::msg::String>("/fma/gimbal/request", 10,
    [this](std_msgs::msg::String::SharedPtr message) { request_gimbal(message->data); }));

  tick_timer_ = create_wall_timer(std::chrono::duration<double>(1.0 / rate),
    std::bind(&RoverNode::tick, this));
  heartbeat_timer_ = create_wall_timer(std::chrono::seconds(1), [this]() { publish_heartbeat(); });
  publish_fma();
  publish_heartbeat();
}

RoverNode::~RoverNode()
{
  if (arm_rearm_executor_) arm_rearm_executor_->cancel();
  if (arm_rearm_thread_.joinable()) arm_rearm_thread_.join();
}

void RoverNode::publish_heartbeat() { heartbeat_publisher_->publish(std_msgs::msg::Empty{}); }
}  // namespace rover

std::shared_ptr<rclcpp::Node> rover::make_rover_node()
{
  return std::make_shared<RoverNode>(nullptr);
}

std::shared_ptr<rclcpp::Node> rover::make_rover_node(const rclcpp::NodeOptions & options)
{
  return std::make_shared<RoverNode>(nullptr, options);
}

std::shared_ptr<rclcpp::Node> rover::make_rover_node(std::unique_ptr<DriveBackend> drive_backend)
{
  return std::make_shared<RoverNode>(std::move(drive_backend));
}

void rover::RoverNode::on_drive_joy(const sensor_msgs::msg::Joy & message)
{
  if (message.axes.size() <= 5) return;
  for (const auto axis : {message.axes[4], message.axes[5]}) {
    if (!std::isfinite(axis) || axis < 0.0 || axis > 1.0) return;
  }
  if (std::any_of(message.buttons.begin(), message.buttons.end(), [](int32_t value) { return value != 0 && value != 1; })) return;
  drive_backend_->on_joy(message);
}

void rover::RoverNode::on_arm_joy(const sensor_msgs::msg::Joy & message)
{
  if (message.axes.size() <= 9) return;
  for (const auto axis : message.axes) if (!std::isfinite(axis) || axis < -1.0 || axis > 1.0) return;
  if (message.axes[8] < 0.0 || message.axes[9] < 0.0) return;
  if (std::any_of(message.buttons.begin(), message.buttons.end(), [](int32_t value) { return value != 0 && value != 1; })) return;
  arm_backend_->on_joy(message);
}
