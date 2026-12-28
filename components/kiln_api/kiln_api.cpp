#include "kiln_api.h"
#include "esphome/components/json/json_util.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace esphome {
namespace kiln_api {

static const char *TAG = "kiln_api_0.1.0";

// largest request body in bytes, room for about 200 steps
static const size_t MAX_BODY_SIZE = 4096;
// degrees outside the PID deadband that still count as on target, the kiln can settle right at its edge
static const float TARGET_MARGIN = 1.0f;

void KilnApi::setup() {
  // the climate restores its last target after a reboot, but the schedule is gone
  this->turn_off();

  base_->add_handler(this);
  base_->add_handler(&this->kiln_state_);

  // push state every 10s
  this->set_interval(10000, [this]() { this->send_state(); });
  // and to a new client, which is added after this callback so it has to be deferred
  this->kiln_state_.onConnect([this](AsyncEventSourceClient *client) { this->defer([this]() { this->send_state(); }); });
}

void KilnApi::dump_config() {
  ESP_LOGCONFIG(TAG, "Listening on path '/kiln'");
}

bool KilnApi::canHandle(AsyncWebServerRequest *request) const {
  if (request->url().startsWith("/kiln/schedule")) {
    return true;
  }
  return false;
}

void KilnApi::handle_schedule_request(AsyncWebServerRequest *request) {
  if (request->method() == HTTP_OPTIONS) {
    // basic CORS response
    AsyncWebServerResponse *response = request->beginResponse(204);
    response->addHeader("Access-Control-Allow-Methods", "OPTIONS, DELETE, POST");
    response->addHeader("Access-Control-Allow-Headers", "*");
    response->addHeader("Access-Control-Max-Age", "86400");
    request->send(response);

  } else if (request->method() == HTTP_DELETE) {
    // cancel current run and shutdown kiln
    // requests are not handled in the main loop, changes to the schedule and climate have to be
    this->defer([this]() {
      if (this->finished_ago >= 0) {
        ESP_LOGI(TAG, "Wiped the report of schedule %s", this->schedule_name.c_str());
      } else {
        ESP_LOGI(TAG, "Cancelled schedule %s, shutdown kiln", this->schedule_name.c_str());
      }
      this->turn_off();
      this->reset_progress();
      this->send_state();
    });
    request->send(200, "application/json", "{\"status\": \"ok\"}");

  } else if (request->method() == HTTP_POST) {
    if (request->contentLength() > MAX_BODY_SIZE) {
      request->send(413, "application/json", "{\"status\": \"error\", \"reason\": \"schedule too large\"}");
      return;
    }

    // check everything before the running schedule is replaced
    std::string name;
    std::vector<std::array<int, 3>> steps;
    const float max_temperature = kiln_->get_traits().get_visual_max_temperature();
    bool too_hot = false;
    const char *body = (const char *) request->_tempObject;
    bool valid = body != NULL && json::parse_json((const uint8_t *) body, strlen(body), [&](JsonObject x) -> bool {
      if (!x["name"].is<const char *>()) {
        return false;
      }
      name = x["name"].as<std::string>();
      for (JsonVariantConst step : x["schedule"].as<JsonArrayConst>()) {
        if (step.size() != 3 || !step[0].is<float>() || !step[1].is<float>() || !step[2].is<float>()) {
          return false;
        }
        // without a ramp the target is never reached and the kiln stays at its current temperature
        if (step[0].as<int>() <= 0) {
          return false;
        }
        // compared as float, a huge number does not fit in an int
        if (step[1].as<float>() > max_temperature) {
          too_hot = true;
          return false;
        }
        steps.push_back({step[0].as<int>(), step[1].as<int>(), step[2].as<int>()});
      }
      return !steps.empty();
    });
    if (too_hot) {
      ESP_LOGW(TAG, "Rejected schedule, target above the max_temperature of %.0f°C", max_temperature);
      request->send(400, "application/json",
                    "{\"status\": \"error\", \"reason\": \"target above the max_temperature of the climate\"}");
      return;
    }
    if (!valid) {
      ESP_LOGW(TAG, "Rejected invalid schedule");
      request->send(400, "application/json",
                    "{\"status\": \"error\", \"reason\": \"expected a name and a schedule with [ramp, target, hold] steps, ramp at least 1\"}");
      return;
    }

    this->defer([this, name, steps]() { this->start_schedule(name, steps); });
    request->send(200, "application/json", "{\"status\": \"ok\"}");
  } else {  // unsupported method
    request->send(405);
  }
}

void KilnApi::handleRequest(AsyncWebServerRequest *request) {
  String path = request->url().substring(5);  // strip /kiln
  if (path == "/schedule") {
    this->handle_schedule_request(request);
    return;
  }
}

void KilnApi::handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) {
  // https://github.com/ESP32Async/ESPAsyncWebServer/blob/v3.12.1/src/AsyncJson.cpp#L196
  if (index == 0 && total > 0 && total <= MAX_BODY_SIZE && request->_tempObject == NULL) {
    request->_tempObject = calloc(total + 1, 1);  // one extra to keep the string terminated
  }
  if (request->_tempObject == NULL) {
    return;
  }
  // the total of a chunked request comes from a header, the client can send more than that
  if (index > total || len > total - index) {
    free(request->_tempObject);
    request->_tempObject = NULL;
    return;
  }
  memcpy((uint8_t*)(request->_tempObject) + index, data, len);
}

bool KilnApi::isRequestHandlerTrivial() const { return false; }

void KilnApi::reset_progress() {
  this->schedule.clear();
  this->schedule_name = "";
  this->current_step = 0;
  this->remaining_hold = -1;
  this->finished_ago = -1;
  this->runtime = 0;
  this->step_runtimes.clear();
}

void KilnApi::start_schedule(const std::string &name, const std::vector<std::array<int, 3>> &steps) {
  ESP_LOGI(TAG, "Starting schedule %s, heating kiln", name.c_str());
  this->reset_progress();
  this->schedule_name = name;
  this->schedule = steps;
  this->schedule_start_temperature = kiln_->current_temperature;
  // start from the current temperature, the climate is off after a previous schedule
  kiln_->make_call()
      .set_mode(climate::CLIMATE_MODE_HEAT)
      .set_target_temperature(kiln_->current_temperature)
      .perform();
  this->send_state();
}

void KilnApi::turn_off() {
  // only a mode change turns the output off directly, a new target waits for the next sensor reading
  kiln_->make_call().set_mode(climate::CLIMATE_MODE_OFF).set_target_temperature(0).perform();
}

void KilnApi::send_state() {
  this->kiln_state_.send(this->get_state().c_str(), "state", millis(), 30000);
}

std::string KilnApi::get_state() {
  return json::build_json([this](JsonObject root) {
    root["step"] = this->current_step;
    root["runtime"] = this->runtime;
    root["step_runtimes"] = this->step_runtimes;
    root["remaining_hold"] = this->remaining_hold;
    root["finished_ago"] = this->finished_ago;
    root["start_temperature"] = this->schedule_start_temperature;
    root["temperature"] = this->kiln_->current_temperature;
    root["schedule"]["name"] = this->schedule_name;
    root["schedule"]["steps"] = this->schedule;
  });
}

// controlloop, called every second
void KilnApi::update() {
  if (this->schedule.empty()) {
    return;
  }

  // shutdown kiln when last step done, the schedule is kept as a report until it is wiped
  if(this->current_step >= this->schedule.size()) {
    this->finished_ago++;
    // only once, the climate can be used for something else after this
    if (this->finished_ago == 0) {
      ESP_LOGI(TAG, "Shutdown kiln");
      this->turn_off();
      this->send_state();
    }
    return;
  }

  // the heater is off without a valid temperature, wait instead of running ahead of the kiln
  if (std::isnan(kiln_->current_temperature)) {
    ESP_LOGD(TAG, "No valid temperature, schedule paused");
    return;
  }

  // update runtime seconds
  this->runtime++;
  this->step_runtimes.resize(this->current_step + 1);
  this->step_runtimes[this->current_step]++;

  // extract data
  int ramp = this->schedule[current_step][0];
  int target = this->schedule[current_step][1];
  int hold = this->schedule[current_step][2];
  // divide 3600 to make ramp per second 1s
  float ramp_calculated = (float)ramp / (float)3600;
  // assume the first step is always heating since it is an kiln after all
  bool heating_step = true;

  // if target is lower then previous it is a cooling cycle, negate ramp_calculated
  if(current_step != 0 && target < this->schedule[current_step-1][1]) {
    ESP_LOGD(TAG, "Cooling step, negating ramp");
    ramp_calculated = -ramp_calculated;
    heating_step = false;
  }

  // calculate new target temperature
  float new_target = kiln_->target_temperature + ramp_calculated;
  // when overshoot, just set target
  if((heating_step && new_target >= target) || (!heating_step && new_target <= target)) {
    new_target = target;
  }

  // the PID lets the kiln settle anywhere in its deadband, so it might never reach the exact target
  const float reached_low = target + std::min(kiln_->get_threshold_low(), 0.0f) - TARGET_MARGIN;
  const float reached_high = target + std::max(kiln_->get_threshold_high(), 0.0f) + TARGET_MARGIN;

  // check if target from step reached
  if (
    this->remaining_hold < 0
    && (
      // heating step, target must equal new_target to make sure the time is long enough
      // otherwise might exit early when target target temperature is reached prematurely
      (heating_step && kiln_->current_temperature >= reached_low && target == new_target)
      ||
      // cooling step
      (!heating_step && kiln_->current_temperature <= reached_high && target == new_target)
    )
  ) {
    ESP_LOGI(TAG, "Target reached");
    if (hold > 0) {
      // the hold returns before the target is set below, a kiln that started hotter still has its old target
      kiln_->target_temperature = new_target;
      // set seconds to hold
      this->remaining_hold = hold * 60;
      ESP_LOGI(TAG, "Hold started, duration: %ih %im %is", this->remaining_hold/3600, (this->remaining_hold % 3600) /60, this->remaining_hold % 60);
    } else {
      // move to next step, no hold
      current_step++;
      ESP_LOGI(TAG, "Moving to step %i in schedule", this->current_step);
      return;
    }
  }
  // prepare when hold is at last iteration, next iteration will use new schedule
  if (this->remaining_hold == 1) {
    ESP_LOGI(TAG, "Hold done");
    // reset hold
    this->remaining_hold = -1;
    // move to next step
    this->current_step++;
    return;
  // just keep the hold going
  } else if (this->remaining_hold > 1) {
    this->remaining_hold--;
    ESP_LOGD(TAG, "Hold time remaining: %ih %im %is", this->remaining_hold/3600, (this->remaining_hold % 3600) /60, this->remaining_hold % 60);
    return;
  }

  if (new_target != kiln_->target_temperature) {
    ESP_LOGD(TAG, "Set target to %.1f", new_target);
    kiln_->target_temperature = new_target;
  }
}

}  // namespace kiln_api
}  // namespace esphome

// https://arduinojson.org/v6/how-to/create-converters-for-stl-containers/
namespace ArduinoJson {
template <typename T>
struct Converter<std::vector<T> > {
  static void toJson(const std::vector<T>& src, JsonVariant dst) {
    JsonArray array = dst.to<JsonArray>();
    for (T item : src)
      array.add(item);
  }

  static std::vector<T> fromJson(JsonVariantConst src) {
    std::vector<T> dst;
    for (T item : src.as<JsonArrayConst>())
      dst.push_back(item);
    return dst;
  }

  static bool checkJson(JsonVariantConst src) {
    JsonArrayConst array = src;
    bool result = array;
    for (JsonVariantConst item : array)
      result &= item.is<T>();
    return result;
  }
};
}  // namespace ArduinoJson

namespace ArduinoJson {
template <typename T, size_t N>
struct Converter<std::array<T, N> > {
  static void toJson(const std::array<T, N>& src, JsonVariant dst) {
    JsonArray array = dst.to<JsonArray>();
    for (T item : src)
      array.add(item);
  }

  static std::array<T, N> fromJson(JsonVariantConst src) {
    std::array<T, N> dst;
    size_t idx = 0;
    for (T item : src.as<JsonArrayConst>())
      dst[idx++] = item;
    return dst;
  }

  static bool checkJson(JsonVariantConst src) {
    JsonArrayConst array = src;
    bool result = array;
    size_t size = 0;
    for (JsonVariantConst item : array) {
      result &= item.is<T>();
      size++;
    }
    return result && size == N;
  }
};
}  // namespace ArduinoJson
