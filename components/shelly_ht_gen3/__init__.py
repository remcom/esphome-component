from collections.abc import Callable

from esphome import automation, pins
import esphome.codegen as cg
from esphome.components import (
    binary_sensor,
    i2c,
    ota,
    output,
    sensor,
    time as time_,
    voltage_sampler,
)
import esphome.config_validation as cv
from esphome.const import (
    CONF_BUSY_PIN,
    CONF_ENABLE_PIN,
    CONF_FONT,
    CONF_FULL_UPDATE_EVERY,
    CONF_HUMIDITY_SENSOR,
    CONF_ON_UPDATE,
    CONF_RESET_PIN,
    CONF_TIME_ID,
    CONF_UPDATE_INTERVAL,
)
import esphome.final_validate as fv
from esphome.types import ConfigType

CODEOWNERS = ["@remcom"]
DEPENDENCIES = ["i2c"]
DOMAIN = "shelly_ht_gen3"

CONF_ADC_SENSOR = "adc_sensor"
CONF_AM_PM_INDICATOR = "am_pm_indicator"
CONF_BATTERY = "battery"
CONF_DIVIDER = "divider"
CONF_EMPTY_VOLTAGE = "empty_voltage"
CONF_FULL_VOLTAGE = "full_voltage"
CONF_GHOST_CLEAR_INTERVAL = "ghost_clear_interval"
CONF_HUMIDITY_MIN_CHANGE = "humidity_min_change"
CONF_ICONS = "icons"
CONF_LOW_LEVEL = "low_level"
CONF_ON_READY = "on_ready"
CONF_POWER_ENABLE = "power_enable"
CONF_PRESENCE_SENSOR = "presence_sensor"
CONF_READING_TIMEOUT = "reading_timeout"
CONF_SHELLY_HT_GEN3_ID = "shelly_ht_gen3_id"
CONF_TEMPERATURE_MIN_CHANGE = "temperature_min_change"
CONF_TEMPERATURE_SENSOR = "temperature_sensor"
CONF_TEMPERATURE_UNIT = "temperature_unit"
CONF_TIME_FORMAT = "time_format"
CONF_WIFI_SIGNAL_SENSOR = "wifi_signal_sensor"
CONF_WIFI_UPDATE_EVERY = "wifi_update_every"

I2C_ADDRESS = 0x50

shelly_ht_gen3_ns = cg.esphome_ns.namespace("shelly_ht_gen3")
ShellyHTGen3 = shelly_ht_gen3_ns.class_(
    "ShellyHTGen3", cg.PollingComponent, i2c.I2CDevice
)

SegmentFont = shelly_ht_gen3_ns.enum("SegmentFont")
FONTS = {
    "seg7alpha": SegmentFont.SEGMENT_FONT_SEG7ALPHA,
    "classic": SegmentFont.SEGMENT_FONT_CLASSIC,
}
TemperatureUnit = shelly_ht_gen3_ns.enum("TemperatureUnit")
TEMPERATURE_UNITS = {
    "C": TemperatureUnit.TEMPERATURE_UNIT_CELSIUS,
    "F": TemperatureUnit.TEMPERATURE_UNIT_FAHRENHEIT,
}
TimeFormat = shelly_ht_gen3_ns.enum("TimeFormat")
TIME_FORMATS = {
    "24h": TimeFormat.TIME_FORMAT_24H,
    "12h": TimeFormat.TIME_FORMAT_12H,
}
AmPmIndicator = shelly_ht_gen3_ns.enum("AmPmIndicator")
AM_PM_INDICATORS = {
    "none": AmPmIndicator.AM_PM_INDICATOR_NONE,
    "leading_zero": AmPmIndicator.AM_PM_INDICATOR_LEADING_ZERO,
    "arrow": AmPmIndicator.AM_PM_INDICATOR_ARROW,
}
Icon = shelly_ht_gen3_ns.enum("Icon")
# Config key under `icons:` -> Icon enum value
ICONS = {
    "frost": Icon.ICON_FROST,
    "heating": Icon.ICON_HEATING,
    "ventilator": Icon.ICON_VENTILATOR,
    "bluetooth": Icon.ICON_BLUETOOTH,
    "globe": Icon.ICON_GLOBE,
    "calendar": Icon.ICON_CALENDAR,
    "arrow": Icon.ICON_ARROW,
}

AUTOMATIONS = (
    automation.CallbackAutomation(CONF_ON_UPDATE, "add_on_update_callback"),
    automation.CallbackAutomation(CONF_ON_READY, "add_on_ready_callback"),
)


def _validate_battery(config: ConfigType) -> ConfigType:
    if config[CONF_EMPTY_VOLTAGE] >= config[CONF_FULL_VOLTAGE]:
        raise cv.Invalid(
            f"{CONF_EMPTY_VOLTAGE} must be below {CONF_FULL_VOLTAGE}",
            path=[CONF_EMPTY_VOLTAGE],
        )
    return config


BATTERY_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.Required(CONF_ADC_SENSOR): cv.use_id(voltage_sampler.VoltageSampler),
            cv.Required(CONF_PRESENCE_SENSOR): cv.use_id(binary_sensor.BinarySensor),
            cv.Required(CONF_POWER_ENABLE): cv.use_id(output.BinaryOutput),
            cv.Optional(CONF_DIVIDER, default=2.263): cv.positive_float,
            cv.Optional(CONF_EMPTY_VOLTAGE, default=4.0): cv.voltage,
            cv.Optional(CONF_FULL_VOLTAGE, default=6.0): cv.voltage,
            # "Lo" instead of the clock at or below this level (0 = never)
            cv.Optional(CONF_LOW_LEVEL, default="10%"): cv.percentage,
            cv.Optional(
                CONF_UPDATE_INTERVAL, default="15s"
            ): cv.positive_time_period_milliseconds,
        }
    ),
    _validate_battery,
)

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(ShellyHTGen3),
            cv.Required(CONF_RESET_PIN): pins.gpio_output_pin_schema,
            cv.Required(CONF_BUSY_PIN): pins.gpio_input_pin_schema,
            cv.Optional(CONF_ENABLE_PIN): pins.gpio_output_pin_schema,
            cv.Required(CONF_TEMPERATURE_SENSOR): cv.use_id(sensor.Sensor),
            cv.Required(CONF_HUMIDITY_SENSOR): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_WIFI_SIGNAL_SENSOR): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_TIME_ID): cv.use_id(time_.RealTimeClock),
            cv.Optional(CONF_FONT, default="seg7alpha"): cv.enum(FONTS, lower=True),
            cv.Optional(CONF_TEMPERATURE_UNIT, default="C"): cv.enum(
                TEMPERATURE_UNITS, upper=True
            ),
            cv.Optional(CONF_TIME_FORMAT, default="24h"): cv.enum(
                TIME_FORMATS, lower=True
            ),
            cv.Optional(CONF_AM_PM_INDICATOR, default="arrow"): cv.enum(
                AM_PM_INDICATORS, lower=True
            ),
            # Deep sleep: connect Wi-Fi only every Nth wake (0 = every wake)
            cv.Optional(CONF_WIFI_UPDATE_EVERY, default=5): cv.uint32_t,
            # How long such a wake waits for the sensors before it draws the last reading
            cv.Optional(
                CONF_READING_TIMEOUT, default="2s"
            ): cv.positive_time_period_milliseconds,
            # Smaller changes do not redraw the display (they show with the next redraw)
            cv.Optional(CONF_TEMPERATURE_MIN_CHANGE, default="0.1°C"): cv.All(
                cv.temperature_delta, cv.Range(min=0.1, max=10)
            ),
            cv.Optional(CONF_HUMIDITY_MIN_CHANGE, default="1%"): cv.All(
                cv.percentage_int, cv.Range(min=1, max=50)
            ),
            # Full (ghost-clearing) refresh every N redraws (0 = never) ...
            cv.Optional(CONF_FULL_UPDATE_EVERY, default=10): cv.uint32_t,
            # ... and after this time awake (0 = never; does not count across deep sleep)
            cv.Optional(
                CONF_GHOST_CLEAR_INTERVAL, default="30min"
            ): cv.positive_time_period_milliseconds,
            cv.Optional(CONF_ICONS, default={}): cv.Schema(
                {
                    cv.Optional(key): cv.use_id(binary_sensor.BinarySensor)
                    for key in ICONS
                }
            ),
            cv.Optional(CONF_BATTERY): BATTERY_SCHEMA,
            cv.Optional(CONF_ON_UPDATE): automation.validate_automation({}),
            cv.Optional(CONF_ON_READY): automation.validate_automation({}),
        }
    )
    .extend(cv.polling_component_schema("1s"))
    .extend(i2c.i2c_device_schema(I2C_ADDRESS)),
    cv.require_esphome_version(2026, 12, 0),
)


def require_battery(*keys: str) -> Callable[[ConfigType], None]:
    """Platform final validator: `keys` need the hub's `battery:` block."""

    def validator(config: ConfigType) -> None:
        if not any(key in config for key in keys):
            return
        if CONF_BATTERY not in fv.get_declaring_config(config[CONF_SHELLY_HT_GEN3_ID]):
            key = next(key for key in keys if key in config)
            raise cv.Invalid(
                f"{key} needs a {CONF_BATTERY} block in {DOMAIN}", path=[key]
            )

    return validator


async def to_code(config: ConfigType) -> None:
    reset_pin = await cg.gpio_pin_expression(config[CONF_RESET_PIN])
    busy_pin = await cg.gpio_pin_expression(config[CONF_BUSY_PIN])
    temperature = await cg.get_variable(config[CONF_TEMPERATURE_SENSOR])
    humidity = await cg.get_variable(config[CONF_HUMIDITY_SENSOR])
    var = await i2c.new_i2c_component(
        config, reset_pin, busy_pin, temperature, humidity
    )

    if (pin_config := config.get(CONF_ENABLE_PIN)) is not None:
        cg.add(var.set_enable_pin(await cg.gpio_pin_expression(pin_config)))
    cg.add(var.set_full_update_every(config[CONF_FULL_UPDATE_EVERY]))
    cg.add(var.set_ghost_clear_interval(config[CONF_GHOST_CLEAR_INTERVAL]))
    cg.add(var.set_font(config[CONF_FONT]))
    cg.add(var.set_temperature_unit(config[CONF_TEMPERATURE_UNIT]))
    cg.add(var.set_time_format(config[CONF_TIME_FORMAT]))
    cg.add(var.set_am_pm_indicator(config[CONF_AM_PM_INDICATOR]))
    cg.add(var.set_wifi_update_every(config[CONF_WIFI_UPDATE_EVERY]))
    cg.add(var.set_reading_timeout(config[CONF_READING_TIMEOUT].total_milliseconds))
    cg.add(
        var.set_min_change(
            round(config[CONF_TEMPERATURE_MIN_CHANGE] * 10),
            config[CONF_HUMIDITY_MIN_CHANGE],
        )
    )

    if (wifi_signal := config.get(CONF_WIFI_SIGNAL_SENSOR)) is not None:
        cg.add(var.set_wifi_signal_sensor(await cg.get_variable(wifi_signal)))
    if (time_id := config.get(CONF_TIME_ID)) is not None:
        cg.add(var.set_time(await cg.get_variable(time_id)))
    for key, icon in ICONS.items():
        if (icon_id := config[CONF_ICONS].get(key)) is not None:
            cg.add(var.set_icon_sensor(icon, await cg.get_variable(icon_id)))

    if (battery := config.get(CONF_BATTERY)) is not None:
        cg.add_define("USE_SHELLY_HT_GEN3_BATTERY")
        cg.add(
            var.set_battery(
                await cg.get_variable(battery[CONF_ADC_SENSOR]),
                await cg.get_variable(battery[CONF_PRESENCE_SENSOR]),
                await cg.get_variable(battery[CONF_POWER_ENABLE]),
            )
        )
        cg.add(var.set_battery_divider(battery[CONF_DIVIDER]))
        cg.add(
            var.set_battery_voltage_range(
                battery[CONF_EMPTY_VOLTAGE], battery[CONF_FULL_VOLTAGE]
            )
        )
        cg.add(var.set_battery_low_level(battery[CONF_LOW_LEVEL] * 100))
        cg.add(var.set_battery_update_interval(battery[CONF_UPDATE_INTERVAL]))

    # OTA progress screens (only compiled in when the config has OTA)
    ota.request_ota_state_listeners()

    await automation.build_callback_automations(var, config, AUTOMATIONS)
