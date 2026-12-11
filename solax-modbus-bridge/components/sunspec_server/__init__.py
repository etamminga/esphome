"""SunSpec Modbus TCP server for ESPHome.

Publishes values from existing ESPHome sensors as a SunSpec PV inverter
(common model 1, single-phase inverter model 101, nameplate model 120) on a
Modbus TCP port, so that SunSpec clients such as a Victron GX device can read
them.
"""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import sensor
from esphome.const import CONF_ID, CONF_PORT, PLATFORM_ESP32

CODEOWNERS = []
DEPENDENCIES = ["network"]
MULTI_CONF = False

CONF_UNIT_ID = "unit_id"
CONF_MANUFACTURER = "manufacturer"
CONF_MODEL = "model"
CONF_SERIAL_NUMBER = "serial_number"
CONF_FIRMWARE_VERSION = "firmware_version"
CONF_RATED_POWER = "rated_power"
CONF_STALE_TIMEOUT = "stale_timeout"

# Order must match enum SensorSlot in sunspec_server.h
SENSOR_SLOTS = [
    "ac_power",
    "ac_voltage",
    "ac_current",
    "ac_frequency",
    "energy_total",
    "dc1_voltage",
    "dc1_current",
    "dc2_voltage",
    "dc2_current",
    "temperature",
    "mode",
]
REQUIRED_SLOTS = {"ac_power"}

sunspec_ns = cg.esphome_ns.namespace("sunspec_server")
SunSpecServer = sunspec_ns.class_("SunSpecServer", cg.Component)

_sensor_schema = {
    (cv.Required(key) if key in REQUIRED_SLOTS else cv.Optional(key)): cv.use_id(
        sensor.Sensor
    )
    for key in SENSOR_SLOTS
}

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(SunSpecServer),
            cv.Optional(CONF_PORT, default=502): cv.port,
            cv.Optional(CONF_UNIT_ID, default=126): cv.int_range(min=1, max=247),
            cv.Optional(CONF_MANUFACTURER, default="SolaX"): cv.All(
                cv.string_strict, cv.Length(max=32)
            ),
            cv.Optional(CONF_MODEL, default="X1-Mini"): cv.All(
                cv.string_strict, cv.Length(max=32)
            ),
            cv.Optional(CONF_SERIAL_NUMBER, default="ESPHOME0001"): cv.All(
                cv.string_strict, cv.Length(max=32)
            ),
            cv.Optional(CONF_FIRMWARE_VERSION, default="1.0"): cv.All(
                cv.string_strict, cv.Length(max=16)
            ),
            cv.Required(CONF_RATED_POWER): cv.int_range(min=1, max=32767),
            cv.Optional(
                CONF_STALE_TIMEOUT, default="60s"
            ): cv.positive_time_period_milliseconds,
            **_sensor_schema,
        }
    ).extend(cv.COMPONENT_SCHEMA),
    cv.only_on([PLATFORM_ESP32]),
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)

    cg.add(var.set_port(config[CONF_PORT]))
    cg.add(var.set_unit_id(config[CONF_UNIT_ID]))
    cg.add(var.set_manufacturer(config[CONF_MANUFACTURER]))
    cg.add(var.set_model(config[CONF_MODEL]))
    cg.add(var.set_serial_number(config[CONF_SERIAL_NUMBER]))
    cg.add(var.set_firmware_version(config[CONF_FIRMWARE_VERSION]))
    cg.add(var.set_rated_power(config[CONF_RATED_POWER]))
    cg.add(var.set_stale_timeout(config[CONF_STALE_TIMEOUT].total_milliseconds))

    for slot, key in enumerate(SENSOR_SLOTS):
        if key in config:
            sens = await cg.get_variable(config[key])
            cg.add(var.set_sensor(slot, sens))
