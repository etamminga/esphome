# SolaX X1-Mini G2 Modbus TCP ↔ RTU gateway (ESPHome)

An ESP32-C3 Super Mini acts as a **transparent 1:1 Modbus TCP → Modbus RTU
gateway**. Modbus TCP clients (such as a Victron GX device) connect to the ESP
on port 502. The ESP forwards each request to the inverter's RS485 port as an
RTU frame, as the bus's only RTU master, and returns the answer over TCP.

```mermaid
flowchart LR
    GX["Victron GX<br/>(Modbus TCP client)"]
    ESP["ESP32-C3 Super Mini<br/>ESPHome<br/>modbus_tcp_gateway"]
    RS["MAX485<br/>TTL ↔ RS485 module"]
    INV["SolaX X1-Mini G2<br/>RS485 (RJ45 COM port)"]

    GX -- "Wi-Fi · Modbus TCP :502<br/>MBAP + PDU" --> ESP
    ESP -- "UART · RTU frame<br/>addr + PDU + CRC16" --> RS
    RS -- "A+/B− · 9600 8N1" --> INV
```

## How the gateway works

- **1:1 forwarding.** The ESP strips the MBAP header (transaction ID, protocol
  ID, length) and sends `unit ID + PDU + CRC16` on the bus. The response PDU,
  Modbus exceptions included, goes back to the client unchanged, under the
  client's own transaction ID and unit ID. Any function code is forwarded.
- **One master, one transaction at a time.** Requests from up to 4 TCP clients
  are queued (max 16) and run one after another on the bus. A
  `turnaround_time` (default 50 ms) of bus silence separates two transactions.
- **Gateway exceptions.** These are the only responses the ESP makes up itself:
  - `0x0B` *gateway target device failed to respond*: no valid answer within
    `response_timeout`, a CRC error, or an answer from the wrong address or
    function. Also sent for unit IDs 248–255, which can't exist on RTU.
  - `0x06` *server busy*: the request queue is full.
- **Unit ID 0** is sent as an RTU broadcast and gets no reply, as Modbus
  requires.
- **`rtu_address`** (optional) sends every request to one fixed RTU address,
  whatever unit ID the TCP client uses. That helps with clients that insist on
  unit ID 1, 126 or 255.
- **End of frame.** For function codes 1–6, 15, 16 and 23 the ESP knows the
  response length from the frame. For any other code it waits for 3.5
  characters of bus silence.

## ⚠ Read this before you build it

**1. Check that your X1-Mini G2 answers Modbus RTU at all.**
According to the [syssi/esphome-solax-x1-mini](https://github.com/syssi/esphome-solax-x1-mini)
project, the X1-Mini G2's RS485 port speaks SolaX's own protocol. Its frames
start with `AA 55`, and the inverter gets its bus address by serial number. That
protocol is **not Modbus**, so a Modbus gateway gets no answer (every request
ends in exception `0x0B`). Some SolaX firmware versions add Modbus RTU support;
I couldn't confirm which versions do for the G2. The first test after wiring up:

```bash
# Read 12 input registers from address 0x0400 (PV voltage 1 … ) at RTU address 1
mbpoll -m tcp -a 1 -t 3 -r 1025 -c 12 -1 <esp-ip>
```

Look for `No response from RTU address 1` in the ESPHome log. If you see it,
first try the other addresses and swap A and B (see the wiring tips).
If the inverter still won't answer, it is probably speaking the `AA 55`
protocol. In that case use the [SunSpec alternative](#alternative-sunspec-emulation)
below.

**2. The Victron GX doesn't understand SolaX registers by itself.**
Venus OS auto-detects PV inverters on Modbus TCP only when they speak
**SunSpec** (it looks for `SunS` at register 40000). A 1:1 gateway passes the
SolaX register map through unchanged, so you also need something on the GX
that reads those SolaX registers and publishes a PV inverter on D-Bus. Examples
are a community Venus OS driver, a custom
[dbus-modbus-client](https://github.com/victronenergy/dbus-modbus-client)
device definition, or Node-RED on Venus OS Large. The gateway itself works for
any Modbus TCP client: Home Assistant, Node-RED, mbpoll, and others.

## Hardware

| Part | Notes |
|------|-------|
| [ESP32-C3 Super Mini](https://lastminuteengineers.com/esp32-c3-super-mini-pinout-reference/) | USB-C, 3.3 V logic (**not 5 V tolerant**). UART0 TX = GPIO21, RX = GPIO20. Blue LED on GPIO8 (active low), BOOT on GPIO9 |
| [TTL ↔ RS485 module, MAX485](https://forum.beagleboard.org/t/arduino-practical-guide-converting-ttl-to-rs-485-module/40671) | Pins `VCC GND DI DE RE RO` and terminals `A B`. **5 V supply.** Manual direction control through DE/RE |
| 2 resistors: 1 kΩ and 2 kΩ (2.2 kΩ also fine) | Voltage divider that brings the module's 5 V `RO` output down to ~3.3 V |
| Network cable | Cut one end off. Only pins 4, 5 and 7 are used |
| USB-C power supply (5 V) | Powers the ESP, and the MAX485 through the ESP's **5V** pin |

## Wiring

```
 SolaX X1-Mini G2              MAX485 module                     ESP32-C3 Super Mini
 COM port (RJ45, T-568B)       ┌───────────────┐                 ┌──────────────────┐
 ┌──────────────────────┐      │           VCC ├─────────────────┤ 5V               │
 │ pin 4 blue        A+ ├──────┤ A         GND ├─────────────────┤ GND ◀─ inverter  │
 │ pin 5 white/blue  B− ├──────┤ B             │                 │        RJ45 pin 7│
 │ pin 7 white/brown GND├─▶GND │               │                 │                  │
 │ pins 1,2,3,6,8: n.c. │      │           DI  ├◀────────────────┤ GPIO21 (TX)      │
 └──────────────────────┘      │           RO  ├──[1k]──┬──────▶─┤ GPIO20 (RX)      │
                               │               │      [2k]       │                  │
                               │               │        ⏚        │                  │
                               │           DE ─┤┐                │                  │
                               │           RE ─┤┴◀───────────────┤ GPIO3            │
                               └───────────────┘                 │                  │
                                                                 │ USB-C ◀─ 5 V PSU │
   ⏚ = GND                                                       └──────────────────┘
```

| From | To |
|------|----|
| Inverter RJ45 pin 4 (A+) | MAX485 **A** |
| Inverter RJ45 pin 5 (B−) | MAX485 **B** |
| Inverter RJ45 pin 7 (GND) | **GND** (MAX485 GND pin / ESP GND) |
| MAX485 **VCC** | ESP32-C3 **5V** |
| MAX485 **GND** | ESP32-C3 **GND** |
| MAX485 **DI** | ESP32-C3 **GPIO21** (TX) |
| MAX485 **DE** + **RE** (bridge them) | ESP32-C3 **GPIO3** |
| MAX485 **RO** | 1 kΩ → ESP32-C3 **GPIO20** (RX), and GPIO20 → 2 kΩ → GND |

RJ45 pin numbering: hold the plug with the clip facing away from you and the
contacts on top. Pin 1 is on the left. The pinout (4 = A+, 5 = B−, 7 = GND)
comes from the syssi project. Check it against your inverter's manual.

Why it is wired this way:

- **The MAX485 is a 5 V part** (Vcc 4.25–5.75 V), so it gets the 5 V pin. Its
  `DI`, `DE` and `RE` inputs see anything above ~2 V as high, so the ESP's
  3.3 V outputs drive them directly.
- **`RO` outputs 5 V, and the ESP32-C3 isn't 5 V tolerant.** The 1 kΩ / 2 kΩ
  divider turns 5 V into 3.33 V on GPIO20. Don't skip it. Many people run these
  modules at 3.3 V instead to avoid the divider, but that is outside the
  MAX485's rating and unreliable.
- **No crossover.** The ESP's TX goes to `DI` (driver in) and RX comes from `RO`
  (receiver out).
- **DE and RE bridged on one pin.** High = transmit, low = receive. The gateway
  raises the pin only while it sends a frame and waits for the UART to finish
  before dropping it (`flow_control_pin` in the YAML).

### What the resistors on the MAX485 board do

The common blue MAX485 module has 8 resistors, 2 capacitors and a power LED.
On that layout, the resistors are:

| On the board | Purpose |
|--------------|---------|
| 4 × 10 kΩ | Pull-ups from RO, RE, DE and DI to VCC (5 V) |
| 2 × ~20 kΩ | Bus bias: keeps A/B in a defined state when idle |
| 1 × 120 Ω | Bus termination across A/B |
| 1 × ~1 kΩ | Series resistor for the power LED |

None of them lowers RO's voltage for the ESP. The RO pull-up actually holds the
line at 5 V whenever the bus is idle. **So the 1 kΩ / 2 kΩ divider is still
needed.** To check your board, power it at 5 V with nothing on the TTL pins and
measure RO against GND.

You can skip the divider in two cases:
- the chip is marked **MAX3485 / SP3485** (a 3.3 V part): power it from 3V3;
- you power the MAX485 from 3V3 anyway. That is outside its rating, but at
  9600 baud it often works.

Because of the DE/RE pull-ups, the module transmits for a moment while the ESP
boots, so the C3's boot ROM messages briefly reach the bus. They go out at
115200 baud, so to the inverter at 9600 baud they are noise it ignores. A
pull-down resistor can't fix this: the on-board pull-ups would overpower it.

Tips:

- **No response at all?** Swap A and B first (manufacturers don't agree on
  which is which), then check the DE/RE wiring.
- **Termination:** the board's 120 Ω resistor is fine for one inverter on a
  short cable.
- Use a twisted pair for A/B; pins 4/5 already form one in a network cable.
- **Pins to avoid on the C3 Super Mini:** GPIO2, GPIO8 and GPIO9 are strapping
  pins, and GPIO4–7 are JTAG at boot. GPIO20/21 are free for RS485 because the
  logs go over the native USB port (`hardware_uart: USB_SERIAL_JTAG`). You can
  change the pins under `substitutions:` in the YAML.

## Files

| File                                   | Purpose                                                        |
|----------------------------------------|----------------------------------------------------------------|
| `solax-modbus-bridge.yaml`             | **Main config**: transparent Modbus TCP → RTU gateway          |
| `components/modbus_tcp_gateway/`       | The gateway component                                          |
| `solax-sunspec-bridge.yaml`            | Alternative: SolaX `AA 55` protocol → SunSpec (see below)      |
| `components/sunspec_server/`           | SunSpec Modbus TCP server used by the alternative              |
| `secrets.yaml.example`                 | Template for `secrets.yaml` (git-ignored)                      |

## Build and flash

Requires ESPHome **2026.1.0 or newer**.

```bash
cp secrets.yaml.example secrets.yaml   # fill in Wi-Fi, API key, OTA password
esphome run solax-modbus-bridge.yaml   # first time: USB-C cable, later: OTA
```

If the board isn't recognised over USB, hold **BOOT**, tap **RST**, then
release **BOOT**.

### Gateway options

```yaml
modbus_tcp_gateway:
  uart_id: uart_rs485
  port: 502                  # TCP port
  response_timeout: 1000ms   # wait this long for the RTU answer, then reply 0x0B
  turnaround_time: 50ms      # bus silence between two transactions
  max_clients: 4             # simultaneous TCP connections (oldest idle one is dropped)
  # rtu_address: 1           # forward everything to this RTU address
  flow_control_pin: GPIO3    # MAX485 DE+RE (high while transmitting)
```

Serial settings (baud rate, parity, stop bits) are set under `substitutions:`.
The default is 9600 8N1.

### Debugging

Set the logger to `VERBOSE` for `modbus_tcp_gateway` (commented out in the
YAML). The log then shows every RTU frame in hex (`RTU TX: …` / `RTU RX: …`).
Timeouts and CRC errors are logged at `WARN` level.

## Alternative: SunSpec emulation

If the inverter turns out to speak only the SolaX `AA 55` protocol, or you want
the GX to pick up the inverter with no driver on the GX, flash
`solax-sunspec-bridge.yaml` instead. Same hardware, same wiring. That config:

- reads the inverter with
  [syssi/esphome-solax-x1-mini](https://github.com/syssi/esphome-solax-x1-mini);
- serves the values on port 502, unit ID 126, as a **SunSpec** inverter
  (models 1, 101 and 120). The Victron GX detects it under
  **Settings → PV inverters** (newer GUI: **Settings → Integrations → PV
  inverters**);
- reports 0 W and state *sleeping* at night, when the inverter stops answering,
  and keeps the lifetime energy counter.

Before flashing, set `inverter_rated_power` and `inverter_serial` in its
`substitutions:`.

## Credits

- SolaX X1-Mini protocol and wiring: [syssi/esphome-solax-x1-mini](https://github.com/syssi/esphome-solax-x1-mini)
- Modbus TCP/RTU: [Modbus Organization](https://modbus.org/specs.php)
