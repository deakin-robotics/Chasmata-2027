#include "rover_node_impl.hpp"

namespace rover
{
RoverNode::RoverNode(const rclcpp::NodeOptions & options, RoverBackendFactories factories)
: Node("rover", options)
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
  if (!factories.drive || !factories.arm) throw std::invalid_argument("both backend factories are required");
  DriveBackendConfig drive_config{get_parameter("drive_backend").as_string(), ack_delay_,
    get_parameter("drive_max_wheel_speed").as_double(), get_parameter("drive_wheel_radius").as_double(),
    get_parameter("drive_wheel_separation").as_double()};
  ArmBackendConfig arm_config{get_parameter("arm_backend").as_string(), ack_delay_};
  auto drive = factories.drive(*this, drive_config);
  if (!drive.instance) throw std::invalid_argument("drive factory returned a null backend");
  drive_backend_ = std::move(drive.instance);
  auto arm = factories.arm(*this, arm_config);
  if (!arm.instance) throw std::invalid_argument("arm factory returned a null backend");
  arm_backend_ = std::move(arm.instance);
  fault_monitor_ = std::make_unique<telemetry::FaultMonitor>(*this,
    arm.telemetry.enabled, drive.telemetry.enabled, arm.telemetry.real_hardware,
    drive.telemetry.real_hardware);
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
  return make_rover_node(rclcpp::NodeOptions{});
}

std::shared_ptr<rclcpp::Node> rover::make_rover_node(const rclcpp::NodeOptions & options)
{
  return make_rover_node(options, production_backend_factories());
}

std::shared_ptr<rclcpp::Node> rover::make_rover_node(const rclcpp::NodeOptions & options, RoverBackendFactories factories)
{
  return std::make_shared<RoverNode>(options, std::move(factories));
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
