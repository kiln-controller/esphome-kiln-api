"""Test replacement for ESPHome's web_server_base, which has no host version.

Only registers handlers, so tests can call them directly without a network.
"""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID

CONF_WEB_SERVER_BASE_ID = "web_server_base_id"
# Imported by web_server, which kiln_api imports
MAX_ORIGIN_LENGTH = 127

web_server_base_ns = cg.esphome_ns.namespace("web_server_base")
WebServerBase = web_server_base_ns.class_("WebServerBase")

CONFIG_SCHEMA = cv.Schema({cv.GenerateID(): cv.declare_id(WebServerBase)})


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    cg.add(cg.RawExpression(f"{web_server_base_ns}::global_web_server_base = {var}"))
