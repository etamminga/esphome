#pragma once

#include <cstdint>
#include <deque>
#include <vector>

#include "esphome/components/uart/uart.h"
#include "esphome/core/component.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"

namespace esphome {
namespace modbus_tcp_gateway {

class ModbusTcpGateway : public Component, public uart::UARTDevice {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

  void set_port(uint16_t port) { this->port_ = port; }
  void set_response_timeout(uint32_t ms) { this->response_timeout_ms_ = ms; }
  void set_turnaround_time(uint32_t ms) { this->turnaround_ms_ = ms; }
  void set_rtu_address(uint8_t addr) { this->rtu_address_ = addr; }
  void set_max_clients(uint8_t n) { this->max_clients_ = n; }
  void set_flow_control_pin(GPIOPin *pin) { this->flow_control_pin_ = pin; }

 protected:
  struct Client {
    int fd;
    uint32_t id;
    uint32_t last_activity;
    std::vector<uint8_t> buf;
  };

  struct Request {
    uint32_t client_id;
    uint16_t tid;
    uint8_t unit;              // unit ID as sent by the TCP client
    uint8_t address;           // RTU address actually used
    std::vector<uint8_t> pdu;  // function code + data
  };

  enum class State { IDLE, WAITING };

  // TCP side
  void accept_clients_();
  bool read_client_(Client &client);
  void enqueue_frame_(Client &client, const uint8_t *frame, size_t len);
  Client *find_client_(uint32_t id);
  void reply_pdu_(const Request &req, const uint8_t *pdu, size_t pdu_len);
  void reply_exception_(const Request &req, uint8_t code);
  bool send_all_(Client &client, const uint8_t *data, size_t len);

  // RTU side
  void start_transaction_();
  void poll_response_();
  int expected_response_length_() const;
  bool finish_if_valid_();
  void finish_transaction_();

  uint16_t port_{502};
  uint32_t response_timeout_ms_{1000};
  uint32_t turnaround_ms_{50};
  uint8_t rtu_address_{0};  // 0 = use TCP unit ID
  uint8_t max_clients_{4};
  GPIOPin *flow_control_pin_{nullptr};

  int listen_fd_{-1};
  uint32_t next_client_id_{1};
  std::vector<Client> clients_;

  std::deque<Request> queue_;
  State state_{State::IDLE};
  Request current_{};
  std::vector<uint8_t> rx_;
  uint32_t tx_done_ms_{0};
  uint32_t last_rx_ms_{0};
  uint32_t idle_since_ms_{0};
  uint32_t char_gap_ms_{5};
  HighFrequencyLoopRequester high_freq_;
};

}  // namespace modbus_tcp_gateway
}  // namespace esphome
