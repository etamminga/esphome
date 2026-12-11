#include "modbus_tcp_gateway.h"

#include <algorithm>
#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <lwip/sockets.h>

#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

namespace esphome {
namespace modbus_tcp_gateway {

static const char *const TAG = "modbus_tcp_gateway";

static const uint32_t CLIENT_IDLE_TIMEOUT_MS = 5 * 60 * 1000;
static const size_t MAX_RX_BUFFER = 1024;
static const size_t MAX_QUEUE = 16;
static const size_t MAX_RTU_FRAME = 256;

// Modbus exception codes
static const uint8_t EXC_ILLEGAL_FUNCTION = 0x01;
static const uint8_t EXC_SERVER_BUSY = 0x06;
static const uint8_t EXC_GATEWAY_TARGET_FAILED = 0x0B;

// Hex dump for log messages (main loop only, so a static buffer is fine)
static const char *hex(const std::vector<uint8_t> &data) {
  static char buf[format_hex_pretty_size(MAX_RTU_FRAME)];
  return format_hex_pretty_to(buf, data);
}

void ModbusTcpGateway::setup() {
  if (this->flow_control_pin_ != nullptr) {
    this->flow_control_pin_->setup();
    this->flow_control_pin_->digital_write(false);
  }

  // Modbus RTU inter-frame gap: 3.5 character times (11 bits each), fixed 1.75 ms above 19200 baud.
  uint32_t baud = this->parent_->get_baud_rate();
  uint32_t gap_us = baud > 19200 ? 1750 : (3500UL * 11UL * 1000UL) / baud;
  this->char_gap_ms_ = std::max<uint32_t>(3, (gap_us + 999) / 1000 + 2);

  this->listen_fd_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
  if (this->listen_fd_ < 0) {
    ESP_LOGE(TAG, "socket() failed: errno %d", errno);
    this->mark_failed();
    return;
  }
  int enable = 1;
  ::setsockopt(this->listen_fd_, SOL_SOCKET, SO_REUSEADDR, &enable, sizeof(enable));

  struct sockaddr_in addr {};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(this->port_);
  if (::bind(this->listen_fd_, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0 ||
      ::listen(this->listen_fd_, this->max_clients_) != 0) {
    ESP_LOGE(TAG, "Could not listen on port %u: errno %d", this->port_, errno);
    ::close(this->listen_fd_);
    this->listen_fd_ = -1;
    this->mark_failed();
    return;
  }
  ::fcntl(this->listen_fd_, F_SETFL, ::fcntl(this->listen_fd_, F_GETFL, 0) | O_NONBLOCK);
}

void ModbusTcpGateway::dump_config() {
  ESP_LOGCONFIG(TAG, "Modbus TCP -> RTU gateway:");
  ESP_LOGCONFIG(TAG, "  TCP port: %u, max clients: %u", this->port_, this->max_clients_);
  ESP_LOGCONFIG(TAG, "  RTU baud: %u, inter-frame gap: %u ms", (unsigned) this->parent_->get_baud_rate(),
                (unsigned) this->char_gap_ms_);
  ESP_LOGCONFIG(TAG, "  Response timeout: %u ms, turnaround: %u ms", (unsigned) this->response_timeout_ms_,
                (unsigned) this->turnaround_ms_);
  if (this->rtu_address_ != 0) {
    ESP_LOGCONFIG(TAG, "  RTU address override: %u", this->rtu_address_);
  } else {
    ESP_LOGCONFIG(TAG, "  RTU address: TCP unit ID");
  }
  LOG_PIN("  Flow control pin: ", this->flow_control_pin_);
  if (this->is_failed())
    ESP_LOGE(TAG, "  TCP server could not be started!");
}

void ModbusTcpGateway::loop() {
  if (this->listen_fd_ < 0)
    return;

  this->accept_clients_();

  const uint32_t now = millis();
  for (auto it = this->clients_.begin(); it != this->clients_.end();) {
    if (!this->read_client_(*it) || now - it->last_activity > CLIENT_IDLE_TIMEOUT_MS) {
      ESP_LOGD(TAG, "Client %u disconnected", (unsigned) it->id);
      ::close(it->fd);
      it = this->clients_.erase(it);
    } else {
      ++it;
    }
  }

  if (this->state_ == State::WAITING) {
    this->poll_response_();
  } else if (!this->queue_.empty() && millis() - this->idle_since_ms_ >= this->turnaround_ms_) {
    this->start_transaction_();
  } else if (this->queue_.empty()) {
    this->high_freq_.stop();
  }
}

// ---------------------------------------------------------------------------
// TCP side
// ---------------------------------------------------------------------------

void ModbusTcpGateway::accept_clients_() {
  while (true) {
    struct sockaddr_in peer {};
    socklen_t peer_len = sizeof(peer);
    int fd = ::accept(this->listen_fd_, reinterpret_cast<struct sockaddr *>(&peer), &peer_len);
    if (fd < 0)
      return;

    if (this->clients_.size() >= this->max_clients_) {
      auto oldest = this->clients_.begin();
      for (auto it = this->clients_.begin(); it != this->clients_.end(); ++it) {
        if (it->last_activity < oldest->last_activity)
          oldest = it;
      }
      ESP_LOGW(TAG, "Too many clients, dropping client %u", (unsigned) oldest->id);
      ::close(oldest->fd);
      this->clients_.erase(oldest);
    }

    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    char ip[16];
    inet_ntoa_r(peer.sin_addr, ip, sizeof(ip));
    uint32_t id = this->next_client_id_++;
    ESP_LOGI(TAG, "Client %u connected from %s", (unsigned) id, ip);
    this->clients_.push_back(Client{fd, id, millis(), {}});
  }
}

bool ModbusTcpGateway::read_client_(Client &client) {
  uint8_t tmp[260];
  while (true) {
    ssize_t n = ::recv(client.fd, tmp, sizeof(tmp), 0);
    if (n == 0)
      return false;
    if (n < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK)
        break;
      return false;
    }
    client.last_activity = millis();
    client.buf.insert(client.buf.end(), tmp, tmp + n);
    if (client.buf.size() > MAX_RX_BUFFER)
      return false;
  }

  while (client.buf.size() >= 8) {
    uint16_t length = (client.buf[4] << 8) | client.buf[5];
    if (length < 2 || length > 254)
      return false;  // not a Modbus TCP stream
    size_t frame_len = 6 + length;
    if (client.buf.size() < frame_len)
      break;
    this->enqueue_frame_(client, client.buf.data(), frame_len);
    client.buf.erase(client.buf.begin(), client.buf.begin() + frame_len);
  }
  return true;
}

void ModbusTcpGateway::enqueue_frame_(Client &client, const uint8_t *f, size_t len) {
  Request req;
  req.client_id = client.id;
  req.tid = (f[0] << 8) | f[1];
  uint16_t pid = (f[2] << 8) | f[3];
  req.unit = f[6];
  req.address = this->rtu_address_ != 0 ? this->rtu_address_ : req.unit;
  req.pdu.assign(f + 7, f + len);

  if (pid != 0)
    return;  // not Modbus

  if (req.address > 247) {
    // Unit 248..255 can't exist on RTU (e.g. 0xFF used by some TCP clients): no target.
    this->reply_exception_(req, EXC_GATEWAY_TARGET_FAILED);
    return;
  }
  if (req.pdu.empty()) {
    this->reply_exception_(req, EXC_ILLEGAL_FUNCTION);
    return;
  }
  if (this->queue_.size() >= MAX_QUEUE) {
    ESP_LOGW(TAG, "Request queue full, rejecting");
    this->reply_exception_(req, EXC_SERVER_BUSY);
    return;
  }
  this->queue_.push_back(std::move(req));
  this->high_freq_.start();
}

ModbusTcpGateway::Client *ModbusTcpGateway::find_client_(uint32_t id) {
  for (auto &c : this->clients_) {
    if (c.id == id)
      return &c;
  }
  return nullptr;
}

void ModbusTcpGateway::reply_pdu_(const Request &req, const uint8_t *pdu, size_t pdu_len) {
  Client *client = this->find_client_(req.client_id);
  if (client == nullptr)
    return;  // client went away while we were waiting
  std::vector<uint8_t> out(7 + pdu_len);
  uint16_t length = 1 + pdu_len;
  out[0] = req.tid >> 8;
  out[1] = req.tid & 0xFF;
  out[2] = 0;
  out[3] = 0;
  out[4] = length >> 8;
  out[5] = length & 0xFF;
  out[6] = req.unit;
  std::memcpy(out.data() + 7, pdu, pdu_len);
  if (!this->send_all_(*client, out.data(), out.size())) {
    ESP_LOGD(TAG, "Send to client %u failed", (unsigned) client->id);
    ::shutdown(client->fd, SHUT_RDWR);  // read_client_ will see EOF and clean up
  }
}

void ModbusTcpGateway::reply_exception_(const Request &req, uint8_t code) {
  uint8_t fc = req.pdu.empty() ? 0 : req.pdu[0];
  uint8_t pdu[2] = {uint8_t(fc | 0x80), code};
  this->reply_pdu_(req, pdu, sizeof(pdu));
}

bool ModbusTcpGateway::send_all_(Client &client, const uint8_t *data, size_t len) {
  size_t sent = 0;
  uint32_t start = millis();
  while (sent < len) {
    ssize_t n = ::send(client.fd, data + sent, len - sent, 0);
    if (n > 0) {
      sent += n;
      continue;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && millis() - start < 100) {
      delay(1);
      continue;
    }
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// RTU side
// ---------------------------------------------------------------------------

void ModbusTcpGateway::start_transaction_() {
  this->current_ = std::move(this->queue_.front());
  this->queue_.pop_front();

  // Skip requests whose client has already disconnected
  if (this->find_client_(this->current_.client_id) == nullptr)
    return;

  // Drop any stale bytes on the bus
  uint8_t junk;
  while (this->available() > 0)
    this->read_byte(&junk);

  std::vector<uint8_t> frame;
  frame.reserve(this->current_.pdu.size() + 3);
  frame.push_back(this->current_.address);
  frame.insert(frame.end(), this->current_.pdu.begin(), this->current_.pdu.end());
  uint16_t crc = crc16(frame.data(), frame.size());
  frame.push_back(crc & 0xFF);
  frame.push_back(crc >> 8);

  ESP_LOGV(TAG, "RTU TX: %s", hex(frame));

  if (this->flow_control_pin_ != nullptr)
    this->flow_control_pin_->digital_write(true);
  this->write_array(frame);
  this->flush();
  if (this->flow_control_pin_ != nullptr)
    this->flow_control_pin_->digital_write(false);

  this->tx_done_ms_ = millis();
  this->rx_.clear();

  if (this->current_.address == 0) {
    // Broadcast: no response on RTU, none on TCP either
    this->finish_transaction_();
    return;
  }
  this->state_ = State::WAITING;
}

int ModbusTcpGateway::expected_response_length_() const {
  if (this->rx_.size() < 2)
    return -1;
  uint8_t fc = this->rx_[1];
  if (fc & 0x80)
    return 5;  // addr, fc, code, crc
  switch (fc) {
    case 0x01:
    case 0x02:
    case 0x03:
    case 0x04:
    case 0x17:
      if (this->rx_.size() < 3)
        return -1;
      return 5 + this->rx_[2];  // addr, fc, byte count, data, crc
    case 0x05:
    case 0x06:
    case 0x0F:
    case 0x10:
      return 8;
    default:
      return -1;  // unknown: rely on inter-frame silence
  }
}

bool ModbusTcpGateway::finish_if_valid_() {
  if (this->rx_.size() < 4)
    return false;
  size_t n = this->rx_.size();
  uint16_t crc = crc16(this->rx_.data(), n - 2);
  if (this->rx_[n - 2] != (crc & 0xFF) || this->rx_[n - 1] != (crc >> 8)) {
    ESP_LOGW(TAG, "RTU CRC error from address %u: %s", this->current_.address,
             hex(this->rx_));
    return false;
  }
  if (this->rx_[0] != this->current_.address || (this->rx_[1] & 0x7F) != this->current_.pdu[0]) {
    ESP_LOGW(TAG, "RTU response does not match request (addr %u fc 0x%02X)", this->rx_[0], this->rx_[1]);
    return false;
  }
  ESP_LOGV(TAG, "RTU RX: %s", hex(this->rx_));
  this->reply_pdu_(this->current_, this->rx_.data() + 1, n - 3);
  this->finish_transaction_();
  return true;
}

void ModbusTcpGateway::poll_response_() {
  const uint32_t now = millis();
  while (this->available() > 0 && this->rx_.size() < MAX_RTU_FRAME) {
    uint8_t b;
    this->read_byte(&b);
    this->rx_.push_back(b);
    this->last_rx_ms_ = now;
  }

  int expected = this->expected_response_length_();
  bool complete = (expected > 0 && this->rx_.size() >= static_cast<size_t>(expected)) ||
                  (expected < 0 && !this->rx_.empty() && now - this->last_rx_ms_ >= this->char_gap_ms_);
  if (complete) {
    if (expected > 0)
      this->rx_.resize(expected);
    if (!this->finish_if_valid_()) {
      // Corrupt or mismatched frame: tell the client now, it will retry
      this->reply_exception_(this->current_, EXC_GATEWAY_TARGET_FAILED);
      this->finish_transaction_();
    }
    return;
  }

  if (now - this->tx_done_ms_ >= this->response_timeout_ms_) {
    if (this->rx_.empty()) {
      ESP_LOGW(TAG, "No response from RTU address %u (fc 0x%02X)", this->current_.address,
               this->current_.pdu[0]);
    }
    this->reply_exception_(this->current_, EXC_GATEWAY_TARGET_FAILED);
    this->finish_transaction_();
  }
}

void ModbusTcpGateway::finish_transaction_() {
  this->state_ = State::IDLE;
  this->idle_since_ms_ = millis();
  this->rx_.clear();
}

}  // namespace modbus_tcp_gateway
}  // namespace esphome
