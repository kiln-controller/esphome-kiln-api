import esphome.config_validation as cv
import esphome.codegen as cg
import esphome.final_validate as fv
from esphome.const import CONF_ID, CONF_MAX_TEMPERATURE, CONF_VISUAL
from esphome.core import CORE
from esphome.components.web_server_base import CONF_WEB_SERVER_BASE_ID
from esphome.components import web_server
from esphome.components import web_server_base
from esphome.components.pid import climate

AUTO_LOAD = ["json", "web_server_base", "pid"]

kiln_api_ns = cg.esphome_ns.namespace("kiln_api")
KilnApiHandler = kiln_api_ns.class_("KilnApi", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(KilnApiHandler),
        cv.GenerateID(CONF_WEB_SERVER_BASE_ID): cv.use_id(
            web_server_base.WebServerBase
        ),
        cv.GenerateID("kiln"): cv.use_id(
            climate.PIDClimate
        ),
    },
).extend(cv.COMPONENT_SCHEMA)


def _require_web_server(config):
    # It starts the server and serves the UI, but does not exist on the host platform of the tests
    if "web_server" not in fv.full_config.get() and not CORE.is_host:
        raise cv.Invalid(
            "kiln_api needs web_server for its API and the UI, add web_server: to your config"
        )
    return config


def _require_max_temperature(config):
    # ESPHome defaults to 30 degrees, which would reject every schedule
    full_config = fv.full_config.get()
    path = full_config.get_path_for_id(config["kiln"])[:-1]
    visual = full_config.get_config_for_path(path).get(CONF_VISUAL, {})
    if CONF_MAX_TEMPERATURE not in visual:
        raise cv.Invalid(
            "kiln_api rejects schedules above this temperature, set max_temperature "
            "to what your kiln can handle",
            path=[cv.ROOT_CONFIG_PATH, *path, CONF_VISUAL],
        )
    return config


FINAL_VALIDATE_SCHEMA = cv.All(_require_web_server, _require_max_temperature)


async def to_code(config):
    web_base = await cg.get_variable(config[CONF_WEB_SERVER_BASE_ID])
    climate = await cg.get_variable(config["kiln"])

    var = cg.new_Pvariable(config[CONF_ID], web_base, climate)
    await cg.register_component(var, config)
