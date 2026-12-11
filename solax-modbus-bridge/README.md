# SolaX X1-Mini G2 Modbus TCP ↔ RTU gateway (ESPHome)

An ESP32-C3 Super Mini acts as a **transparent 1:1 Modbus TCP → Modbus RTU
gateway**. Modbus TCP clients (such as a Victron GX device) connect to the ESP
on port 502. The ESP forwards each request to the inverter's RS485 port as an
RTU frame, as the bus's only RTU master, and returns the answer over TCP.
The bridge itself is the `modbus_bridge` component from
[rosenrot00/esphome_modbus_bridge](https://github.com/rosenrot00/esphome_modbus_bridge),
pulled in as an ESPHome external component.

```mermaid
flowchart LR
    GX["Victron GX<br/>(Modbus TCP client)"]
    ESP["ESP32-C3 Super Mini<br/>ESPHome<br/>modbus_bridge"]
    RS["MAX485<br/>TTL ↔ RS485 module"]
    INV["SolaX X1-Mini G2<br/>RS485 (RJ45 COM port)"]

    GX -- "Wi-Fi · Modbus TCP :502<br/>MBAP + PDU" --> ESP
    ESP -- "UART · RTU frame<br/>addr + PDU + CRC16" --> RS
    RS -- "A+/B− · 9600 8N1" --> INV
```

## How the gateway works

- **1:1 forwarding.** The bridge strips the MBAP header (transaction ID,
  protocol ID, length) and sends `unit ID + PDU + CRC16` on the bus. The
  response PDU, Modbus exceptions included, goes back to the client unchanged,
  under the client's own transaction ID and unit ID.
- **One master, one transaction at a time.** Requests from up to
  `tcp_allowed_clients` TCP clients (2 here, max 8) are queued and run one
  after another on the bus, with the RTU inter-frame gap enforced in between.
- **Response checks.** The RTU response CRC is checked, and the response must
  match the request's unit ID, function code and (for known function codes)
  length. Echo and noise bytes around a valid frame are stripped.
- **No answer.** If the inverter doesn't answer within
  `rtu_response_timeout`, or only sends garbage, the request is dropped and
  the TCP client runs into its own timeout. The bridge doesn't send a `0x0B`
  gateway exception.
- **Unit ID = RTU address.** The TCP unit ID is used as the RTU address as-is,
  so set your client's unit ID to the inverter's RTU address.
- **Access control (optional).** `trusted_networks` / `trusted_hosts` can
  limit untrusted clients to reads only, or reject them. See the
  [component README](https://github.com/rosenrot00/esphome_modbus_bridge#readme).

## ⚠ Read this before you build it

**1. Check that your X1-Mini G2 answers Modbus RTU at all.**
According to the [syssi/esphome-solax-x1-mini](https://github.com/syssi/esphome-solax-x1-mini)
project, the X1-Mini G2's RS485 port speaks SolaX's own protocol. Its frames
start with `AA 55`, and the inverter gets its bus address by serial number. That
protocol is **not Modbus**, so a Modbus gateway gets no answer (every request
ends in an RTU timeout). Some SolaX firmware versions add Modbus RTU support;
I couldn't confirm which versions do for the G2. The first test after wiring up:

```bash
# Read 12 input registers from address 0x0400 (PV voltage 1 … ) at RTU address 1
mbpoll -m tcp -a 1 -t 3 -r 1025 -c 12 -1 <esp-ip>
```

Look for `Modbus timeout: no response received` in the ESPHome log. If you see it,
first try the other addresses and swap A and B (see the wiring tips).
If the inverter still won't answer, it is probably speaking the `AA 55`
protocol, which this gateway can't translate. In that case read it with
[syssi/esphome-solax-x1-mini](https://github.com/syssi/esphome-solax-x1-mini)
instead.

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
  before dropping it (`de_pin` in the YAML).

### Perfboard layout: divider only (6 × 5)

A small piece of perfboard (6 × 5 holes, 2.54 mm pitch) holds the
1 kΩ / 2 kΩ divider, the shared ground point and the DE/RE bridge. The modules
are wired to it with loose wires. To mount everything on one board, see the
[complete board](#perfboard-layout-complete-board-17--12) below.

```
 Top view (component side)

        1     2     3     4     5     6
  A   ●═════●────[    1 kΩ     ]────●      A1 ← MAX485 RO
                                    ║
  B   ·     ·     ·     ·     ·     ●      B6 → ESP GPIO20 (RX)
                                    ║
  C   ·     ●────[    2 kΩ     ]────●
            ║
  D   ·     ●═════●═════●═════●     ·      D3 ← MAX485 GND
                                           D4 ← ESP GND
                                           D5 ← inverter RJ45 pin 7 (white/brown)

  E   ●═════●═════●     ·     ·     ·      E1 ← MAX485 DE
                                           E2 ← MAX485 RE
                                           E3 → ESP GPIO3

  ●  used hole      ·  empty hole
  ── resistor lead (resistor lying flat, 4 holes apart)
  ═ ║ solder bridge or bent-over lead on the copper side
```

- **Row A:** RO comes in at A1 and goes through the 1 kΩ to the divider point
  in column 6.
- **Column 6:** A6, B6 and C6 are bridged into one point, the ~3.3 V signal.
  GPIO20 takes it off at B6.
- **Row C:** the 2 kΩ runs from that point to C2, which is bridged down to the
  ground row.
- **Row D:** the ground bus where the MAX485, the ESP and the inverter's pin 7
  meet.
- **Row E:** DE, RE and GPIO3 are bridged together.

These wires skip the board and go point-to-point: ESP 5V → MAX485 VCC, ESP
GPIO21 → MAX485 DI, inverter RJ45 pins 4 and 5 → MAX485 A and B.

Build tips:

- **The layout flips when you turn the board over.** On the copper side,
  column 1 is on the right. Mark the A1 corner with a pen before you solder.
- **Use the resistor legs as bridges.** Bend the trimmed legs over the copper
  and run them to the next pad (C2 → D2, A6 → C6). That's quicker and stronger
  than solder blobs.
- **Test before connecting.** With a multimeter, A1–B6 should read about 1 kΩ,
  B6–D4 about 2 kΩ, A1–D4 about 3 kΩ, and E1–E3 0 Ω. Then power it up with RO
  connected and the ESP *not* connected: B6 should read about 3.3 V against D4.
- **Optional, 6 × 4 board:** on most blue MAX485 modules, DE and RE are next to
  each other on the header. A small solder bridge right on the module joins
  them, so you can drop row E and run a single wire from DE/RE to GPIO3.

### Perfboard layout: complete board (17 × 12)

A 17 × 12 hole perfboard holds the MAX485 module, the ESP32-C3 Super Mini, the
divider and the inverter cable. Positions are written as *column.row*.

![Both modules on the 17 × 12 perfboard](board%20image.jpeg)

- **MAX485:** across rows 1–4, pins in column 1 (1.1 GND, 1.2 A, 1.3 B,
  1.4 VCC) and column 17 (17.1 DI, 17.2 DE, 17.3 RE, 17.4 RO). A and B are
  also on the module's green screw terminal, at the left end.
- **ESP32-C3:** columns 10–17, rows 6–12, USB-C at the right board edge.
  - Row 6, columns 17 → 10: GPIO 5, 6, 7, 8, 9, 10, 20, 21.
  - Row 12, columns 17 → 10: 5V, GND, 3V3, GPIO 4, 3, 2, 1, 0.

Top view, with the copper-side wiring drawn as if you could see through the
board:

```
       1   2   3   4   5   6   7   8   9  10  11  12  13  14  15  16  17
   1  GND─ ● ─ ● ─ ●   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·  DI
                   │
   2   A   ·   ·   ●   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·  DE
                   │                                                   │
   3   B   ·   ·   ●   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·  RE
                   │
   4  VCC  ·   ·   ●   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·  RO
                   │                                                   │
   5   ·   ·   ·   ●   ·   ● ─ ● ─ ● ─ ● ─ ● ─ ● ─ ● ─ ● ─ ● ─ ● ─ ● ─ ●
                   │       │
   6  iG ─ ● ─ ● ─ ●   ·  1k  1k   ·   ·  21  20  10   9   8   7   6   5
                   │           │               │
   7   ·   ·   ·   ● ─2k  2k ─ ● ─ ● ─ ● ─ ● ─ ●   ·   ·   ·   ·   ·   ·
                   │
   8   ·   ·   ·   ●   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·
                   │
   9   ·   ·   ·   ●   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·
                   │
  10   ·   ·   ·   ● ─ ● ─ ● ─ ● ─ ● ─ ● ─ ● ─ ● ─ ● ─ ● ─ ● ─ ● ─ ●   ·
                                                                   │
  11   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ·   ●   ·
                                                                   │
  12   ·   ·   ·   ·   ·   ·   ·   ·   ·   0   1   2   3   4  3V3 GND 5V

  Module pins: GND/A/B/VCC and DI/DE/RE/RO = MAX485, numbers in rows 6/12 = ESP GPIOs
  1k 1k / 2k 2k = the two leads of each resistor, standing upright
  iG            = inverter cable GND (RJ45 pin 7). A (pin 4) and B (pin 5)
                  go into the MAX485's screw terminal
  ─ │           = bare wire on the copper side     ● = hole with wire     · = unused
```

The holes under both modules can't take parts, but you can still run bare
wire across their pads on the copper side. The layout uses them for the GND
track under the MAX485, and the GPIO20 and GND tracks under the ESP.

Bare wire on the copper side:

| Net | Route |
|---|---|
| RO → 1 kΩ | RO (17.4) down to row 5, left along row 5 to 6.5, down to the 1 kΩ at 6.6 |
| Divider point → GPIO20 | The other 1 kΩ lead (7.6) down to 7.7, right along row 7 under the ESP to 11.7, up to GPIO20 (11.6) |
| 2 kΩ | 6.7 joins the divider point at 7.7; 5.7 joins the GND track at 4.7 |
| GND | MAX GND (1.1) → row 1 → down column 4 → row 10 under the ESP to 16.10 → down to ESP GND (16.12). The inverter GND pad (1.6) joins column 4 along row 6 |
| A, B | No tracks: the inverter's A and B wires go straight into the MAX485's screw terminal |
| DE + RE | Solder bridge between 17.2 and 17.3 |

Three wires have to cross other tracks. Use thin insulated wire (wire-wrap
or ribbon-cable wire) on the copper side:

1. **DI (17.1) → GPIO21 (10.6)**
2. **RE (17.3) → GPIO3 (13.12)**
3. **VCC (1.4) → 5V (17.12)**

The pins stay GPIO21 (TX), GPIO20 (RX) and GPIO3 (DE/RE), so the YAML doesn't
change.

Check before you solder:

- **Module outlines:** columns 1–9 left of the ESP are free for the
  resistors. Row 5 sits right at the MAX485's lower edge, so the layout only
  runs wire there on the copper side.
- **The copper side is mirrored:** when you flip the board, column 1 is on the
  right. Mark the 1.1 corner first.
- **Antenna:** the ESP's antenna is at the GPIO0/GPIO21 end, so the bare
  tracks in rows 7 and 10 pass under it. Keep them flat against the board. If
  Wi-Fi turns out weak, that's the first place to look.
- **Strain relief:** zip-tie or hot-glue the inverter cable to the board near
  the left edge, so the iG solder joint and the screw terminal don't carry the
  pull.
- **Multimeter test before plugging in the modules:**
  - RO → GPIO20 about 1 kΩ, GPIO20 → GND about 2 kΩ
  - DE ↔ RE ↔ GPIO3 0 Ω
  - 5V and GND **not** connected to each other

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
| `solax-modbus-bridge.yaml`             | **Main config**: transparent Modbus TCP → RTU gateway (uses [rosenrot00/esphome_modbus_bridge](https://github.com/rosenrot00/esphome_modbus_bridge)) |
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
external_components:
  - source:
      type: git
      url: https://github.com/rosenrot00/esphome_modbus_bridge
      ref: 2026.10.2           # pinned release; bump to update
    components: [modbus_bridge]

modbus_bridge:
  id: mb_bridge
  uart_id: uart_rs485
  tcp_port: 502                # TCP port
  rtu_response_timeout: 1000   # ms to wait for the RTU answer, then drop the request
  tcp_allowed_clients: 2       # simultaneous TCP connections (1-8)
  # tcp_client_timeout: 60000  # ms of inactivity before a client is disconnected
  de_pin: GPIO3                # MAX485 DE+RE (high while transmitting)
```

Serial settings (baud rate, parity, stop bits) are set under `substitutions:`.
The default is 9600 8N1. All other options (trusted networks, automations,
counters) are described in the
[component README](https://github.com/rosenrot00/esphome_modbus_bridge#readme).

### Debugging

Turn on the **Modbus bridge debug** switch (in Home Assistant or the web UI on
port 80). The log then shows every TCP and RTU frame in hex. Timeouts and CRC
errors are always logged at `WARN` level. The diagnostic sensors
*Modbus TCP clients*, *Modbus RTU timeouts* and *Modbus RTU CRC drops* give a
quick health check.

## Credits

- SolaX X1-Mini protocol and wiring: [syssi/esphome-solax-x1-mini](https://github.com/syssi/esphome-solax-x1-mini)
- Modbus TCP → RTU bridge component: [rosenrot00/esphome_modbus_bridge](https://github.com/rosenrot00/esphome_modbus_bridge)
- Modbus TCP/RTU: [Modbus Organization](https://modbus.org/specs.php)
