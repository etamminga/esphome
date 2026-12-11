#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "esphome/components/sensor/sensor.h"
#include "esphome/core/component.h"

namespace esphome {
namespace sunspec_server {

// Order must match SENSOR_SLOTS in __init__.py
enum SensorSlot : uint8_t {
  SLOT_AC_POWER = 0,
  SLOT_AC_VOLTAGE,
  SLOT_AC_CURRENT,
  SLOT_AC_FREQUENCY,
  SLOT_ENERGY_TOTAL,
  SLOT_DC1_VOLTAGE,
  SLOT_DC1_CURRENT,
  SLOT_DC2_VOLTAGE,
  SLOT_DC2_CURRENT,
  SLOT_TEMPERATURE,
  SLOT_MODE,
  SLOT_COUNT,
};

// SunSpec map: 'SunS' + model 1 (66) + model 101 (50) + model 120 (26) + end marker
static const uint16_t SUNSPEC_BASE = 40000;
static const uint16_t SUNSPEC_REG_COUNT = 152;

class SunSpecServer : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

  void set_port(uint16_t port) { this->port_ = port; }
  void set_unit_id(uint8_t unit_id) { this->unit_id_ = unit_id; }
  void set_manufacturer(const std::string &s) { this->manufacturer_ = s; }
  void set_model(const std::string &s) { this->model_ = s; }
  void set_serial_number(const std::string &s) { this->serial_number_ = s; }
  void set_firmware_version(const std::string &s) { this->firmware_version_ = s; }
  void set_rated_power(uint16_t w) { this->rated_power_ = w; }
  void set_stale_timeout(uint32_t ms) { this->stale_timeout_ms_ = ms; }
  void set_sensor(uint8_t slot, sensor::Sensor *sens);

 protected:
  struct Client {
    int fd;
    uint32_t last_activity;
    std::vector<uint8_t> buf;
  };

  void accept_clients_();
  bool service_client_(Client &client);
  bool handle_frame_(Client &client, const uint8_t *frame, size_t len);
  bool send_exception_(Client &client, uint16_t tid, uint8_t unit, uint8_t fc, uint8_t code);
  bool send_all_(Client &client, const uint8_t *data, size_t len);

  void build_registers_(std::array<uint16_t, SUNSPEC_REG_COUNT> &r);
  float value_(SensorSlot slot) const;
  bool data_is_fresh_() const;

  uint16_t port_{502};
  uint8_t unit_id_{126};
  std::string manufacturer_;
  std::string model_;
  std::string serial_number_;
  std::string firmware_version_;
  uint16_t rated_power_{0};
  uint32_t stale_timeout_ms_{60000};

  std::array<sensor::Sensor *, SLOT_COUNT> sensors_{};
  uint32_t last_update_ms_{0};
  bool have_data_{false};

  int listen_fd_{-1};
  std::vector<Client> clients_;
};

}  // namespace sunspec_server
}  // namespace esphome
