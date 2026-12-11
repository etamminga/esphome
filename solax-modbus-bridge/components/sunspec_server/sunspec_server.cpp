#include "sunspec_server.h"

#include <cerrno>
#include <cmath>
#include <cstring>

#include <fcntl.h>
#include <lwip/sockets.h>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome {
namespace sunspec_server {

static const char *const TAG = "sunspec_server";

static const size_t MAX_CLIENTS = 4;
static const uint32_t CLIENT_IDLE_TIMEOUT_MS = 5 * 60 * 1000;
static const size_t MAX_RX_BUFFER = 512;

// SunSpec "not implemented" values
static const uint16_t NI_U16 = 0xFFFF;
static const uint16_t NI_S16 = 0x8000;
static const uint16_t NI_SF = 0x8000;

// SunSpec model 101 operating states (St)
static const uint16_t ST_OFF = 1;
static const uint16_t ST_SLEEPING = 2;
static const uint16_t ST_STARTING = 3;
static const uint16_t ST_MPPT = 4;
static const uint16_t ST_FAULT = 7;
static const uint16_t ST_STANDBY = 8;

// Model block offsets (relative to SUNSPEC_BASE)
static const size_t M1_HDR = 2;     // ID=1, L=66
static const size_t M101_HDR = 70;  // ID=101, L=50
static const size_t M120_HDR = 122; // ID=120, L=26
static const size_t END_HDR = 150;  // ID=0xFFFF, L=0

static uint16_t enc_u16(float v, int sf) {
  if (std::isnan(v))
    return NI_U16;
  float scaled = std::round(v * std::pow(10.0f, -sf));
  if (scaled < 0)
    scaled = 0;
  if (scaled > 65534)
    scaled = 65534;
  return static_cast<uint16_t>(scaled);
}

static uint16_t enc_s16(float v, int sf) {
  if (std::isnan(v))
    return NI_S16;
  float scaled = std::round(v * std::pow(10.0f, -sf));
  if (scaled < -32767)
    scaled = -32767;
  if (scaled > 32767)
    scaled = 32767;
  return static_cast<uint16_t>(static_cast<int16_t>(scaled));
}

static uint16_t sf(int v) { return static_cast<uint16_t>(static_cast<int16_t>(v)); }

static void put_string(std::array<uint16_t, SUNSPEC_REG_COUNT> &r, size_t start, size_t regs,
                       const std::string &s) {
  for (size_t i = 0; i < regs; i++) {
    uint8_t hi = (2 * i < s.size()) ? s[2 * i] : 0;
    uint8_t lo = (2 * i + 1 < s.size()) ? s[2 * i + 1] : 0;
    r[start + i] = (hi << 8) | lo;
  }
}

void SunSpecServer::set_sensor(uint8_t slot, sensor::Sensor *sens) {
  if (slot >= SLOT_COUNT)
    return;
  this->sensors_[slot] = sens;
  // Any fresh, valid reading from the inverter marks the data as alive.
  sens->add_on_state_callback([this](float state) {
    if (!std::isnan(state)) {
      this->last_update_ms_ = millis();
      this->have_data_ = true;
    }
  });
}

void SunSpecServer::setup() {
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

  if (::bind(this->listen_fd_, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0) {
    ESP_LOGE(TAG, "bind() to port %u failed: errno %d", this->port_, errno);
    ::close(this->listen_fd_);
    this->listen_fd_ = -1;
    this->mark_failed();
    return;
  }
  if (::listen(this->listen_fd_, MAX_CLIENTS) != 0) {
    ESP_LOGE(TAG, "listen() failed: errno %d", errno);
    ::close(this->listen_fd_);
    this->listen_fd_ = -1;
    this->mark_failed();
    return;
  }
  ::fcntl(this->listen_fd_, F_SETFL, ::fcntl(this->listen_fd_, F_GETFL, 0) | O_NONBLOCK);
}

void SunSpecServer::dump_config() {
  ESP_LOGCONFIG(TAG, "SunSpec Modbus TCP server:");
  ESP_LOGCONFIG(TAG, "  Port: %u, Unit ID: %u", this->port_, this->unit_id_);
  ESP_LOGCONFIG(TAG, "  Manufacturer: %s, Model: %s", this->manufacturer_.c_str(), this->model_.c_str());
  ESP_LOGCONFIG(TAG, "  Serial: %s, Version: %s", this->serial_number_.c_str(),
                this->firmware_version_.c_str());
  ESP_LOGCONFIG(TAG, "  Rated power: %u W, Stale timeout: %u ms", this->rated_power_,
                (unsigned) this->stale_timeout_ms_);
  if (this->is_failed())
    ESP_LOGE(TAG, "  Server could not be started!");
}

void SunSpecServer::loop() {
  if (this->listen_fd_ < 0)
    return;

  this->accept_clients_();

  const uint32_t now = millis();
  for (auto it = this->clients_.begin(); it != this->clients_.end();) {
    bool keep = this->service_client_(*it) && (now - it->last_activity < CLIENT_IDLE_TIMEOUT_MS);
    if (!keep) {
      ESP_LOGD(TAG, "Closing client fd %d", it->fd);
      ::close(it->fd);
      it = this->clients_.erase(it);
    } else {
      ++it;
    }
  }
}

void SunSpecServer::accept_clients_() {
  while (true) {
    struct sockaddr_in peer {};
    socklen_t peer_len = sizeof(peer);
    int fd = ::accept(this->listen_fd_, reinterpret_cast<struct sockaddr *>(&peer), &peer_len);
    if (fd < 0)
      return;  // EAGAIN: nothing pending

    if (this->clients_.size() >= MAX_CLIENTS) {
      // Drop the least recently active client to make room (GX devices reconnect freely).
      auto oldest = this->clients_.begin();
      for (auto it = this->clients_.begin(); it != this->clients_.end(); ++it) {
        if (it->last_activity < oldest->last_activity)
          oldest = it;
      }
      ESP_LOGW(TAG, "Too many clients, dropping fd %d", oldest->fd);
      ::close(oldest->fd);
      this->clients_.erase(oldest);
    }

    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    char ip[16];
    inet_ntoa_r(peer.sin_addr, ip, sizeof(ip));
    ESP_LOGI(TAG, "Client connected from %s (fd %d)", ip, fd);
    this->clients_.push_back(Client{fd, millis(), {}});
  }
}

bool SunSpecServer::service_client_(Client &client) {
  uint8_t tmp[260];
  while (true) {
    ssize_t n = ::recv(client.fd, tmp, sizeof(tmp), 0);
    if (n == 0)
      return false;  // peer closed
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

  // Process all complete MBAP frames in the buffer
  while (client.buf.size() >= 7) {
    uint16_t length = (client.buf[4] << 8) | client.buf[5];
    if (length < 2 || length > 254)
      return false;  // not Modbus TCP
    size_t frame_len = 6 + length;
    if (client.buf.size() < frame_len)
      break;
    if (!this->handle_frame_(client, client.buf.data(), frame_len))
      return false;
    client.buf.erase(client.buf.begin(), client.buf.begin() + frame_len);
  }
  return true;
}

bool SunSpecServer::handle_frame_(Client &client, const uint8_t *f, size_t len) {
  uint16_t tid = (f[0] << 8) | f[1];
  uint16_t pid = (f[2] << 8) | f[3];
  uint8_t unit = f[6];
  uint8_t fc = f[7];

  if (pid != 0)
    return true;  // not Modbus, ignore

  if (unit != this->unit_id_)
    return this->send_exception_(client, tid, unit, fc, 0x0B);  // gateway target failed to respond

  if (fc != 0x03 && fc != 0x04)
    return this->send_exception_(client, tid, unit, fc, 0x01);  // illegal function

  if (len < 12)
    return this->send_exception_(client, tid, unit, fc, 0x03);  // illegal data value

  uint16_t start = (f[8] << 8) | f[9];
  uint16_t count = (f[10] << 8) | f[11];
  if (count == 0 || count > 125)
    return this->send_exception_(client, tid, unit, fc, 0x03);
  if (start < SUNSPEC_BASE || uint32_t(start) + count > uint32_t(SUNSPEC_BASE) + SUNSPEC_REG_COUNT)
    return this->send_exception_(client, tid, unit, fc, 0x02);  // illegal data address

  std::array<uint16_t, SUNSPEC_REG_COUNT> regs;
  this->build_registers_(regs);

  uint8_t resp[9 + 250];
  uint16_t pdu_len = 3 + 2 * count;  // unit + fc + byte count + data
  resp[0] = tid >> 8;
  resp[1] = tid & 0xFF;
  resp[2] = 0;
  resp[3] = 0;
  resp[4] = pdu_len >> 8;
  resp[5] = pdu_len & 0xFF;
  resp[6] = unit;
  resp[7] = fc;
  resp[8] = 2 * count;
  for (uint16_t i = 0; i < count; i++) {
    uint16_t v = regs[start - SUNSPEC_BASE + i];
    resp[9 + 2 * i] = v >> 8;
    resp[10 + 2 * i] = v & 0xFF;
  }
  return this->send_all_(client, resp, 6 + pdu_len);
}

bool SunSpecServer::send_exception_(Client &client, uint16_t tid, uint8_t unit, uint8_t fc, uint8_t code) {
  uint8_t resp[9] = {uint8_t(tid >> 8), uint8_t(tid & 0xFF), 0, 0, 0, 3, unit, uint8_t(fc | 0x80), code};
  return this->send_all_(client, resp, sizeof(resp));
}

bool SunSpecServer::send_all_(Client &client, const uint8_t *data, size_t len) {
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

float SunSpecServer::value_(SensorSlot slot) const {
  sensor::Sensor *s = this->sensors_[slot];
  if (s == nullptr || !s->has_state())
    return NAN;
  return s->get_state();
}

bool SunSpecServer::data_is_fresh_() const {
  return this->have_data_ && (millis() - this->last_update_ms_ < this->stale_timeout_ms_);
}

void SunSpecServer::build_registers_(std::array<uint16_t, SUNSPEC_REG_COUNT> &r) {
  r.fill(0);
  const bool fresh = this->data_is_fresh_();

  float w = this->value_(SLOT_AC_POWER);
  float v_ac = this->value_(SLOT_AC_VOLTAGE);
  float a_ac = this->value_(SLOT_AC_CURRENT);
  float hz = this->value_(SLOT_AC_FREQUENCY);
  float kwh = this->value_(SLOT_ENERGY_TOTAL);
  float dc1v = this->value_(SLOT_DC1_VOLTAGE);
  float dc1a = this->value_(SLOT_DC1_CURRENT);
  float dc2v = this->value_(SLOT_DC2_VOLTAGE);
  float dc2a = this->value_(SLOT_DC2_CURRENT);
  float temp = this->value_(SLOT_TEMPERATURE);
  float mode = this->value_(SLOT_MODE);

  if (std::isnan(a_ac) && !std::isnan(w) && !std::isnan(v_ac) && v_ac > 1.0f)
    a_ac = w / v_ac;

  float dca = NAN, dcw = NAN;
  if (!std::isnan(dc1a))
    dca = dc1a + (std::isnan(dc2a) ? 0.0f : dc2a);
  if (!std::isnan(dc1v) && !std::isnan(dc1a))
    dcw = dc1v * dc1a + ((std::isnan(dc2v) || std::isnan(dc2a)) ? 0.0f : dc2v * dc2a);

  uint16_t st;
  if (!fresh) {
    // Inverter not answering: the X1-Mini powers down its RS485 side at night.
    st = ST_SLEEPING;
    w = 0;
    a_ac = 0;
    dca = 0;
    dcw = 0;
    hz = NAN;
    v_ac = NAN;
    dc1v = NAN;
    temp = NAN;
  } else if (!std::isnan(mode)) {
    switch (static_cast<int>(mode)) {
      case 0: st = ST_STANDBY; break;    // Wait
      case 1: st = ST_STARTING; break;   // Check
      case 2: st = ST_MPPT; break;       // Normal
      case 3:                            // Fault
      case 4: st = ST_FAULT; break;      // Permanent fault
      default: st = ST_STANDBY; break;   // Update / other
    }
  } else {
    st = (!std::isnan(w) && w > 0) ? ST_MPPT : ST_STANDBY;
  }
  if (std::isnan(w))
    w = 0;

  // --- 'SunS' marker ---
  r[0] = 0x5375;
  r[1] = 0x6E53;

  // --- Model 1: Common ---
  r[M1_HDR] = 1;
  r[M1_HDR + 1] = 66;
  size_t b = M1_HDR + 2;
  put_string(r, b + 0, 16, this->manufacturer_);
  put_string(r, b + 16, 16, this->model_);
  put_string(r, b + 32, 8, "");
  put_string(r, b + 40, 8, this->firmware_version_);
  put_string(r, b + 48, 16, this->serial_number_);
  r[b + 64] = this->unit_id_;  // DA
  r[b + 65] = NI_S16;          // Pad

  // --- Model 101: Single-phase inverter (integer + scale factors) ---
  r[M101_HDR] = 101;
  r[M101_HDR + 1] = 50;
  b = M101_HDR + 2;
  r[b + 0] = enc_u16(a_ac, -2);  // A
  r[b + 1] = enc_u16(a_ac, -2);  // AphA
  r[b + 2] = NI_U16;             // AphB
  r[b + 3] = NI_U16;             // AphC
  r[b + 4] = sf(-2);             // A_SF
  r[b + 5] = NI_U16;             // PPVphAB
  r[b + 6] = NI_U16;             // PPVphBC
  r[b + 7] = NI_U16;             // PPVphCA
  r[b + 8] = enc_u16(v_ac, -1);  // PhVphA
  r[b + 9] = NI_U16;             // PhVphB
  r[b + 10] = NI_U16;            // PhVphC
  r[b + 11] = sf(-1);            // V_SF
  r[b + 12] = enc_s16(w, 0);     // W
  r[b + 13] = sf(0);             // W_SF
  r[b + 14] = enc_u16(hz, -2);   // Hz
  r[b + 15] = sf(-2);            // Hz_SF
  r[b + 16] = enc_s16(w, 0);     // VA (unity power factor)
  r[b + 17] = sf(0);             // VA_SF
  r[b + 18] = NI_S16;            // VAr
  r[b + 19] = NI_SF;             // VAr_SF
  r[b + 20] = NI_S16;            // PF
  r[b + 21] = NI_SF;             // PF_SF
  uint32_t wh = 0;               // WH (acc32, Wh)
  if (!std::isnan(kwh) && kwh > 0)
    wh = static_cast<uint32_t>(std::lround(kwh * 1000.0f));
  r[b + 22] = wh >> 16;
  r[b + 23] = wh & 0xFFFF;
  r[b + 24] = sf(0);              // WH_SF
  r[b + 25] = enc_u16(dca, -2);   // DCA
  r[b + 26] = sf(-2);             // DCA_SF
  r[b + 27] = enc_u16(dc1v, -1);  // DCV
  r[b + 28] = sf(-1);             // DCV_SF
  r[b + 29] = enc_s16(dcw, 0);    // DCW
  r[b + 30] = sf(0);              // DCW_SF
  r[b + 31] = enc_s16(temp, 0);   // TmpCab
  r[b + 32] = NI_S16;             // TmpSnk
  r[b + 33] = NI_S16;             // TmpTrns
  r[b + 34] = NI_S16;             // TmpOt
  r[b + 35] = sf(0);              // Tmp_SF
  r[b + 36] = st;                 // St
  r[b + 37] = (fresh && !std::isnan(mode)) ? static_cast<uint16_t>(mode) : NI_U16;  // StVnd
  // b+38 .. b+49: event bitfields, left 0

  // --- Model 120: Nameplate ratings ---
  r[M120_HDR] = 120;
  r[M120_HDR + 1] = 26;
  b = M120_HDR + 2;
  r[b + 0] = 4;                   // DERTyp = PV
  r[b + 1] = this->rated_power_;  // WRtg
  r[b + 2] = sf(0);               // WRtg_SF
  r[b + 3] = this->rated_power_;  // VARtg
  r[b + 4] = sf(0);               // VARtg_SF
  for (size_t i = 5; i <= 8; i++)
    r[b + i] = NI_S16;            // VArRtgQ1..Q4
  r[b + 9] = NI_SF;               // VArRtg_SF
  r[b + 10] = enc_u16(this->rated_power_ / 230.0f, -2);  // ARtg
  r[b + 11] = sf(-2);             // ARtg_SF
  for (size_t i = 12; i <= 15; i++)
    r[b + i] = NI_S16;            // PFRtgQ1..Q4
  r[b + 16] = NI_SF;              // PFRtg_SF
  r[b + 17] = NI_U16;             // WHRtg
  r[b + 18] = NI_SF;
  r[b + 19] = NI_U16;             // AhrRtg
  r[b + 20] = NI_SF;
  r[b + 21] = NI_U16;             // MaxChaRte
  r[b + 22] = NI_SF;
  r[b + 23] = NI_U16;             // MaxDisChaRte
  r[b + 24] = NI_SF;
  r[b + 25] = NI_S16;             // Pad

  // --- End marker ---
  r[END_HDR] = 0xFFFF;
  r[END_HDR + 1] = 0;
}

}  // namespace sunspec_server
}  // namespace esphome
