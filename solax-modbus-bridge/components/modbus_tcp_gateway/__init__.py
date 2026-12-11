"""Transparent Modbus TCP -> Modbus RTU gateway for ESPHome.

Listens for Modbus TCP clients and forwards every request 1:1 to the RS485 bus,
acting as the only RTU master. Responses (including Modbus exceptions) are passed
back unchanged. If a slave does not answer, the client gets exception 0x0B
(gateway target device failed to respond).
"""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome import pins
from esphome.components import uart
from esphome.const import CONF_FLOW_CONTROL_PIN, CONF_ID, CONF_PORT, PLATFORM_ESP32

DEPENDENCIES = ["network", "uart"]

CONF_RESPONSE_TIMEOUT = "response_timeout"
CONF_TURNAROUND_TIME = "turnaround_time"
CONF_RTU_ADDRESS = "rtu_address"
CONF_MAX_CLIENTS = "max_clients"

modbus_tcp_gateway_ns = cg.esphome_ns.namespace("modbus_tcp_gateway")
ModbusTcpGateway = modbus_tcp_gateway_ns.class_(
    "ModbusTcpGateway", cg.Component, uart.UARTDevice
)

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(ModbusTcpGateway),
            cv.Optional(CONF_PORT, default=502): cv.port,
            cv.Optional(CONF_FLOW_CONTROL_PIN): pins.gpio_output_pin_schema,
            cv.Optional(
                CONF_RESPONSE_TIMEOUT, default="1000ms"
            ): cv.positive_time_period_milliseconds,
            cv.Optional(
                CONF_TURNAROUND_TIME, default="50ms"
            ): cv.positive_time_period_milliseconds,
            # Forward every request to this RTU address, whatever unit ID the
            # TCP client used. The response keeps the client's unit ID.
            cv.Optional(CONF_RTU_ADDRESS): cv.int_range(min=1, max=247),
            cv.Optional(CONF_MAX_CLIENTS, default=4): cv.int_range(min=1, max=8),
        }
    )
    .extend(cv.COMPONENT_SCHEMA)
    .extend(uart.UART_DEVICE_SCHEMA),
    cv.only_on([PLATFORM_ESP32]),
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await uart.register_uart_device(var, config)

    cg.add(var.set_port(config[CONF_PORT]))
    cg.add(var.set_response_timeout(config[CONF_RESPONSE_TIMEOUT].total_milliseconds))
    cg.add(var.set_turnaround_time(config[CONF_TURNAROUND_TIME].total_milliseconds))
    cg.add(var.set_max_clients(config[CONF_MAX_CLIENTS]))
    if CONF_RTU_ADDRESS in config:
        cg.add(var.set_rtu_address(config[CONF_RTU_ADDRESS]))
    if CONF_FLOW_CONTROL_PIN in config:
        pin = await cg.gpio_pin_expression(config[CONF_FLOW_CONTROL_PIN])
        cg.add(var.set_flow_control_pin(pin))
