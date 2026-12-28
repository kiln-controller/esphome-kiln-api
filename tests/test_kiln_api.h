#pragma once
// Tests for the kiln_api component, included in the program test_kiln_api.yaml builds.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

using esphome::kiln_api::KilnApi;

// --- minimal test runner ---

struct TestCase {
  const char *name;
  void (*run)();
};
static std::vector<TestCase> &tests() {
  static std::vector<TestCase> list;
  return list;
}
static int failures = 0;

// AddressSanitizer reports memory errors here. It reports each code location only once per run, so
// this is checked for the whole run instead of per test.
static int memory_errors = 0;
extern "C" const char *__asan_default_options() { return "halt_on_error=0"; }
extern "C" void __asan_set_error_report_callback(void (*callback)(const char *));

#define TEST(name) \
  static void name(); \
  static const bool name##_registered = (tests().push_back({#name, name}), true); \
  static void name()

#define CHECK(condition) \
  do { \
    if (!(condition)) { \
      printf("  %s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #condition); \
      failures++; \
    } \
  } while (0)

#define CHECK_NEAR(actual, expected, tolerance) \
  do { \
    const double a = (actual), e = (expected); \
    if (!(std::fabs(a - e) <= (tolerance))) { \
      printf("  %s:%d: %s is %g, expected %g\n", __FILE__, __LINE__, #actual, a, e); \
      failures++; \
    } \
  } while (0)

// --- fixture: the generated components with a simulated kiln ---

// Set by the template output in test_kiln_api.yaml
static float heater_level = 0;

struct Kiln {
  KilnApi &api = id(kiln_api_id);
  esphome::pid::PIDClimate &climate = id(kiln);

  // All tests share the components ESPHome generated, so start each one cold and idle
  Kiln() {
    this->request(HTTP_DELETE);
    this->climate.set_deadband_thresholds(0, 0);
    this->set_temperature(20);
    this->climate.make_call().set_mode(esphome::climate::CLIMATE_MODE_HEAT).set_target_temperature(0).perform();
  }

  // Publishes a sensor reading, which also makes the PID controller update the heater
  void set_temperature(float temperature) { id(kiln_temperature).publish_state(temperature); }

  // Sends a request like the web server does, with the body in chunks of at most chunk_size
  std::unique_ptr<AsyncWebServerRequest> request(WebRequestMethod method, std::string body = "",
                                                 size_t chunk_size = 1460) {
    auto request = std::make_unique<AsyncWebServerRequest>(method, "/kiln/schedule");
    request->test_content_length = body.size();
    for (size_t index = 0; index < body.size(); index += chunk_size) {
      const size_t len = std::min(chunk_size, body.size() - index);
      this->api.handleBody(request.get(), reinterpret_cast<uint8_t *>(&body[index]), len, index, body.size());
    }
    this->api.handleRequest(request.get());
    esphome::App.scheduler.call(esphome::millis());  // run what the handler deferred to the main loop
    return request;
  }
  int post(const std::string &body, size_t chunk_size = 1460) {
    auto request = this->request(HTTP_POST, body, chunk_size);
    return request->test_response != nullptr ? request->test_response->code : 0;
  }

  // Runs the control loop once per simulated second. The kiln follows its target exactly.
  void run(int seconds) {
    for (int i = 0; i < seconds; i++) {
      this->api.update();
      this->set_temperature(this->climate.target_temperature);
    }
  }
  // Runs the control loop while the kiln stays at its current temperature
  void run_stalled(int seconds) {
    for (int i = 0; i < seconds; i++) {
      this->api.update();
      this->set_temperature(this->climate.current_temperature);
    }
  }

  JsonDocument state() { return esphome::json::parse_json(this->api.get_state()); }
  // A finished schedule is kept until it is wiped
  bool finished() { return this->state()["finished_ago"].as<int>() >= 0 && this->state()["finished_ago"].is<int>(); }
  bool running() { return this->state()["schedule"]["steps"].size() > 0 && !this->finished(); }
};

// --- control loop ---

TEST(heating_follows_the_ramp) {
  Kiln kiln;
  CHECK(kiln.post(R"({"name":"bisque","schedule":[[100,1000,0]]})") == 200);
  kiln.run(1800);
  CHECK_NEAR(kiln.climate.target_temperature, 70, 0.1);
  kiln.run(1800);
  CHECK_NEAR(kiln.climate.target_temperature, 120, 0.1);
}

TEST(hold_keeps_the_target_for_its_duration) {
  Kiln kiln;
  kiln.post(R"({"name":"hold","schedule":[[3600,120,10],[3600,20,0]]})");
  kiln.run(105);  // 100 s to heat up at 1 degree per second
  CHECK_NEAR(kiln.climate.target_temperature, 120, 0.01);
  kiln.run(590);  // just before the 600 s hold ends
  CHECK_NEAR(kiln.climate.target_temperature, 120, 0.01);
  CHECK(kiln.state()["step"] == 0);
  kiln.run(15);
  CHECK(kiln.climate.target_temperature < 120);
  CHECK(kiln.state()["step"] == 1);
}

// For example when a schedule is started again after a reset
TEST(hold_uses_the_step_target_when_the_kiln_starts_hotter) {
  Kiln kiln;
  kiln.set_temperature(600);
  kiln.post(R"({"name":"hot","schedule":[[100,500,60],[100,700,0]]})");
  kiln.run_stalled(60);
  CHECK(kiln.climate.target_temperature == 500);
  CHECK(heater_level == 0);
  // The heater keeps the target of the step once the kiln cooled down to it
  kiln.set_temperature(499);
  CHECK(heater_level == 1);
  kiln.run(3500);
  CHECK(kiln.state()["step"] == 0);
  CHECK(kiln.climate.target_temperature == 500);
}

TEST(cooling_follows_the_ramp) {
  Kiln kiln;
  kiln.set_temperature(499);
  kiln.post(R"({"name":"cool","schedule":[[3600,500,0],[100,400,0]]})");
  kiln.run(3);
  CHECK(kiln.state()["step"] == 1);
  const float start = kiln.climate.target_temperature;
  kiln.run(1800);
  CHECK_NEAR(kiln.climate.target_temperature, start - 50, 0.1);
}

TEST(step_waits_until_the_kiln_reaches_the_target) {
  Kiln kiln;
  kiln.post(R"({"name":"slow","schedule":[[3600,120,0],[3600,200,0]]})");
  kiln.run_stalled(3600);
  CHECK(kiln.state()["step"] == 0);
  CHECK_NEAR(kiln.climate.target_temperature, 120, 0.01);
  CHECK(heater_level == 1);
  kiln.set_temperature(120);
  kiln.run(1);
  CHECK(kiln.state()["step"] == 1);
}

// The PID lets the kiln settle anywhere in its deadband, these use the one from the example config
TEST(hold_starts_when_the_kiln_settles_just_below_the_target) {
  Kiln kiln;
  kiln.climate.set_deadband_thresholds(-1.0, 0.5);
  kiln.post(R"({"name":"below","schedule":[[3600,120,10],[3600,20,0]]})");
  kiln.run(99);
  kiln.set_temperature(118.5);
  kiln.run_stalled(590);
  CHECK(kiln.state()["step"] == 0);  // still holding
  kiln.run_stalled(20);
  CHECK(kiln.state()["step"] == 1);
}

TEST(hold_starts_when_the_kiln_settles_just_above_a_cooling_target) {
  Kiln kiln;
  kiln.climate.set_deadband_thresholds(-1.0, 0.5);
  kiln.post(R"({"name":"above","schedule":[[3600,120,0],[3600,60,10],[3600,20,0]]})");
  kiln.run(150);
  CHECK(kiln.state()["step"] == 1);
  kiln.set_temperature(61.75);
  kiln.run_stalled(700);
  CHECK(kiln.state()["step"] == 1);  // too far above
  kiln.set_temperature(61.25);
  kiln.run_stalled(610);
  CHECK(kiln.state()["step"] == 2);
}

TEST(hold_does_not_start_too_far_below_the_target) {
  Kiln kiln;
  kiln.climate.set_deadband_thresholds(-1.0, 0.5);
  kiln.post(R"({"name":"far","schedule":[[3600,120,10],[3600,20,0]]})");
  kiln.run(97);
  kiln.set_temperature(117.75);
  kiln.run_stalled(700);
  CHECK(kiln.state()["step"] == 0);
  // An automation can change the deadband during a firing
  kiln.climate.set_deadband_thresholds(-3.0, 3.0);
  kiln.run_stalled(610);
  CHECK(kiln.state()["step"] == 1);
}

TEST(hold_start_without_a_deadband) {
  Kiln kiln;
  kiln.post(R"({"name":"none","schedule":[[3600,120,10],[3600,20,0]]})");
  kiln.run(97);
  kiln.set_temperature(118.75);
  kiln.run_stalled(700);
  CHECK(kiln.state()["step"] == 0);
  kiln.set_temperature(119.25);
  kiln.run_stalled(610);
  CHECK(kiln.state()["step"] == 1);
}

TEST(schedule_runs_to_the_end) {
  Kiln kiln;
  kiln.post(R"({"name":"full","schedule":[[100,120,10],[100,60,0]]})");
  int seconds = 0;
  while (kiln.running() && seconds < 10000) {
    kiln.run(1);
    seconds++;
  }
  // 1 h heating, 10 min hold, 36 min cooling
  CHECK_NEAR(seconds, 3600 + 600 + 2160, 10);
  CHECK(kiln.climate.target_temperature == 0);
}

TEST(finished_schedule_is_kept_until_it_is_wiped) {
  Kiln kiln;
  CHECK(kiln.state()["finished_ago"] == -1);
  kiln.post(R"({"name":"report","schedule":[[3600,120,1],[3600,100,0]]})");
  kiln.run(60);
  CHECK(kiln.state()["finished_ago"] == -1);
  for (int i = 0; i < 1000 && !kiln.finished(); i++)
    kiln.run(1);
  auto state = kiln.state();
  CHECK(state["finished_ago"] == 0);
  CHECK(state["step"] == 2);
  const int runtime = state["runtime"];
  CHECK_NEAR(runtime, 100 + 60 + 20, 5);

  kiln.run(3600);
  state = kiln.state();
  CHECK(state["finished_ago"] == 3600);
  CHECK(state["runtime"] == runtime);
  CHECK(state["step_runtimes"].size() == 2);
  CHECK(state["schedule"]["name"] == "report");
  CHECK(state["schedule"]["steps"].size() == 2);

  auto request = kiln.request(HTTP_DELETE);
  CHECK(request->test_response != nullptr && request->test_response->code == 200);
  state = kiln.state();
  CHECK(state["finished_ago"] == -1);
  CHECK(state["runtime"] == 0);
  CHECK(state["schedule"]["name"] == "");
  CHECK(state["schedule"]["steps"].size() == 0);
}

TEST(finished_schedule_leaves_the_climate_alone) {
  Kiln kiln;
  kiln.post(R"({"name":"done","schedule":[[3600,25,0]]})");
  kiln.run(20);
  CHECK(kiln.finished());
  CHECK(kiln.climate.mode == esphome::climate::CLIMATE_MODE_OFF);
  // For example to tune the PID
  kiln.climate.make_call().set_mode(esphome::climate::CLIMATE_MODE_HEAT).set_target_temperature(42).perform();
  kiln.run(60);
  CHECK(kiln.climate.mode == esphome::climate::CLIMATE_MODE_HEAT);
  CHECK(kiln.climate.target_temperature == 42);
}

TEST(new_schedule_replaces_a_finished_one) {
  Kiln kiln;
  kiln.post(R"({"name":"done","schedule":[[3600,25,0]]})");
  kiln.run(20);
  CHECK(kiln.finished());
  CHECK(kiln.post(R"({"name":"next","schedule":[[3600,600,0]]})") == 200);
  kiln.run(5);
  auto state = kiln.state();
  CHECK(state["finished_ago"] == -1);
  CHECK(state["runtime"] == 5);
  CHECK(state["schedule"]["name"] == "next");
  CHECK(kiln.climate.mode == esphome::climate::CLIMATE_MODE_HEAT);
}

TEST(idle_does_not_change_the_target) {
  Kiln kiln;
  kiln.climate.make_call().set_target_temperature(42).perform();
  kiln.run(60);
  CHECK(kiln.climate.target_temperature == 42);
}

// --- HTTP API ---

TEST(post_starts_from_the_current_temperature) {
  Kiln kiln;
  kiln.set_temperature(80);
  CHECK(kiln.post(R"({"name":"warm","schedule":[[100,1000,0]]})") == 200);
  CHECK(kiln.climate.target_temperature == 80);
  CHECK(kiln.state()["start_temperature"] == 80);
}

TEST(post_accepts_a_body_in_chunks) {
  Kiln kiln;
  CHECK(kiln.post(R"({"name":"chunked","schedule":[[100,600,5],[150,1000,10]]})", 7) == 200);
  auto state = kiln.state();
  CHECK(state["schedule"]["name"] == "chunked");
  CHECK(state["schedule"]["steps"].size() == 2);
  CHECK(state["schedule"]["steps"][1][1] == 1000);
}

TEST(post_replaces_the_running_schedule) {
  Kiln kiln;
  kiln.post(R"({"name":"first","schedule":[[100,600,5],[100,700,5]]})");
  kiln.run(600);
  CHECK(kiln.post(R"({"name":"second","schedule":[[50,300,1]]})") == 200);
  auto state = kiln.state();
  CHECK(state["schedule"]["name"] == "second");
  CHECK(state["schedule"]["steps"].size() == 1);
  CHECK(state["step"] == 0);
  CHECK(state["runtime"] == 0);
}

TEST(delete_stops_the_schedule) {
  Kiln kiln;
  kiln.post(R"({"name":"stop","schedule":[[100,1000,0]]})");
  kiln.run(600);
  auto request = kiln.request(HTTP_DELETE);
  CHECK(request->test_response != nullptr && request->test_response->code == 200);
  CHECK(!kiln.running());
  CHECK(kiln.climate.target_temperature == 0);
  kiln.run(60);
  CHECK(kiln.climate.target_temperature == 0);
}

TEST(options_returns_the_cors_headers) {
  Kiln kiln;
  auto request = kiln.request(HTTP_OPTIONS);
  auto *response = request->test_response;
  CHECK(response != nullptr && response->code == 204);
  CHECK(response != nullptr && response->headers["Access-Control-Allow-Methods"] == "OPTIONS, DELETE, POST");
}

TEST(other_methods_are_not_allowed) {
  Kiln kiln;
  auto request = kiln.request(HTTP_PUT);
  CHECK(request->test_response != nullptr && request->test_response->code == 405);
}

TEST(only_the_schedule_url_is_handled) {
  Kiln kiln;
  AsyncWebServerRequest schedule(HTTP_POST, "/kiln/schedule");
  AsyncWebServerRequest other(HTTP_GET, "/climate/kiln");
  CHECK(kiln.api.canHandle(&schedule));
  CHECK(!kiln.api.canHandle(&other));
  CHECK(!kiln.api.isRequestHandlerTrivial());  // or the server skips the body
}

// --- heater shutdown ---
// The PID controller only updates the heater when the sensor publishes, so these check the heater
// without a new reading, like with a broken thermocouple.

TEST(stop_turns_the_heater_off_without_a_sensor_reading) {
  Kiln kiln;
  kiln.post(R"({"name":"stop","schedule":[[3600,1000,0]]})");
  kiln.run_stalled(60);
  CHECK(heater_level == 1);
  kiln.request(HTTP_DELETE);
  CHECK(heater_level == 0);
  CHECK(kiln.climate.mode == esphome::climate::CLIMATE_MODE_OFF);
}

TEST(end_of_schedule_turns_the_heater_off_without_a_sensor_reading) {
  Kiln kiln;
  kiln.post(R"({"name":"end","schedule":[[3600,30,0]]})");
  kiln.run_stalled(60);
  kiln.set_temperature(30);
  kiln.api.update();  // target reached
  kiln.set_temperature(25);
  CHECK(heater_level == 1);
  kiln.api.update();  // schedule done
  CHECK(!kiln.running());
  CHECK(heater_level == 0);
  CHECK(kiln.climate.mode == esphome::climate::CLIMATE_MODE_OFF);
}

TEST(post_turns_the_climate_on) {
  Kiln kiln;
  kiln.climate.make_call().set_mode(esphome::climate::CLIMATE_MODE_OFF).perform();
  CHECK(kiln.post(R"({"name":"start","schedule":[[3600,1000,0]]})") == 200);
  CHECK(kiln.climate.mode == esphome::climate::CLIMATE_MODE_HEAT);
  kiln.run_stalled(60);
  CHECK(heater_level == 1);
}

TEST(ramp_pauses_without_a_valid_temperature) {
  Kiln kiln;
  kiln.post(R"({"name":"nan","schedule":[[3600,1000,0]]})");
  kiln.run(60);
  const float target = kiln.climate.target_temperature;
  kiln.set_temperature(NAN);
  CHECK(heater_level == 0);
  kiln.run_stalled(300);
  CHECK_NEAR(kiln.climate.target_temperature, target, 0.01);
  // Continues where it was once the sensor is back
  kiln.set_temperature(target);
  kiln.run(60);
  CHECK_NEAR(kiln.climate.target_temperature, target + 60, 0.1);
}

// --- rejected schedules ---

// Posts a body that must be refused, with and without a schedule running
static void check_rejected(const std::string &body, int code) {
  Kiln kiln;
  kiln.climate.make_call().set_target_temperature(0).perform();
  kiln.set_temperature(900);
  auto request = kiln.request(HTTP_POST, body);
  auto *response = request->test_response;
  CHECK(response != nullptr && response->code == code);
  if (response != nullptr)
    CHECK(esphome::json::parse_json(response->body)["status"] == "error");
  CHECK(!kiln.running());
  CHECK(kiln.climate.target_temperature == 0);

  kiln.set_temperature(20);
  kiln.post(R"({"name":"running","schedule":[[3600,1000,0]]})");
  kiln.run(60);
  const float target = kiln.climate.target_temperature;
  CHECK(kiln.post(body) == code);
  auto state = kiln.state();
  CHECK(state["schedule"]["name"] == "running");
  CHECK(state["schedule"]["steps"].size() == 1);
  CHECK(state["runtime"] == 60);
  CHECK(kiln.climate.target_temperature == target);
}

TEST(malformed_json_is_rejected) { check_rejected(R"({"name":"bad","schedule":[[100,)", 400); }
TEST(empty_body_is_rejected) { check_rejected("", 400); }
TEST(missing_schedule_is_rejected) { check_rejected(R"({"name":"bad"})", 400); }
TEST(missing_name_is_rejected) { check_rejected(R"({"schedule":[[100,600,5]]})", 400); }
TEST(empty_schedule_is_rejected) { check_rejected(R"({"name":"bad","schedule":[]})", 400); }
TEST(incomplete_step_is_rejected) { check_rejected(R"({"name":"bad","schedule":[[100,600,5],[100]]})", 400); }
// The UI can send null for an input that is left empty
TEST(step_with_null_is_rejected) { check_rejected(R"({"name":"bad","schedule":[[100,null,5]]})", 400); }

// A step without a ramp never reaches its target. The UI adds new steps as [0,0,0].
TEST(zero_ramp_is_rejected) { check_rejected(R"({"name":"bad","schedule":[[100,1000,1],[0,0,0]]})", 400); }
TEST(negative_ramp_is_rejected) { check_rejected(R"({"name":"bad","schedule":[[-100,1000,1]]})", 400); }
// Steps are stored as whole numbers, so this would become 0
TEST(ramp_below_one_is_rejected) { check_rejected(R"({"name":"bad","schedule":[[0.5,1000,1]]})", 400); }

// The climate in test_kiln_api.yaml has a max_temperature of 1500
TEST(target_above_the_maximum_is_rejected) {
  check_rejected(R"({"name":"bad","schedule":[[100,600,5],[100,1501,5]]})", 400);
}
// Does not fit in an int, which turns it into 0
TEST(huge_target_is_rejected) { check_rejected(R"({"name":"bad","schedule":[[100,99999999999,5]]})", 400); }
TEST(target_at_the_maximum_is_accepted) {
  Kiln kiln;
  CHECK(kiln.post(R"({"name":"max","schedule":[[100,1500,5]]})") == 200);
  CHECK(kiln.running());
}

// The size comes from the client and the ESP8266 only has a few dozen kB of free memory
TEST(oversized_body_is_rejected) {
  check_rejected(R"({"name":")" + std::string(16384, 'x') + R"(","schedule":[[100,600,5]]})", 413);
}

// With chunked encoding the total size is a header from the client, so more data can follow
TEST(body_larger_than_announced_is_rejected) {
  Kiln kiln;
  std::string body = R"({"name":"bad","schedule":[[100,600,5]]})";
  const size_t announced = body.size();
  body += std::string(100, ' ');
  auto *data = reinterpret_cast<uint8_t *>(&body[0]);
  AsyncWebServerRequest request(HTTP_POST, "/kiln/schedule");
  request.test_content_length = announced;
  const int errors_before = memory_errors;
  kiln.api.handleBody(&request, data, announced, 0, announced);
  kiln.api.handleBody(&request, data + announced, 100, announced, announced);
  CHECK(memory_errors == errors_before);
  kiln.api.handleRequest(&request);
  CHECK(!kiln.running());
}

// --- state events ---

TEST(state_has_the_fields_the_ui_reads) {
  Kiln kiln;
  kiln.post(R"({"name":"events","schedule":[[100,600,5]]})");
  kiln.run(5);
  auto state = kiln.state();
  CHECK(state["step"] == 0);
  CHECK(state["runtime"] == 5);
  CHECK(state["start_temperature"] == 20);
  CHECK_NEAR(state["temperature"].as<float>(), 20.14, 0.01);
  CHECK(state["schedule"]["name"] == "events");
  CHECK(state["schedule"]["steps"][0][0] == 100);
  CHECK(state["schedule"]["steps"][0][1] == 600);
  CHECK(state["schedule"]["steps"][0][2] == 5);
}

TEST(state_has_the_remaining_hold) {
  Kiln kiln;
  CHECK(kiln.state()["remaining_hold"] == -1);
  kiln.post(R"({"name":"hold","schedule":[[3600,120,10],[3600,20,0]]})");
  kiln.run(60);
  CHECK(kiln.state()["remaining_hold"] == -1);  // still heating
  kiln.run(340);  // reaches the target after 100 s
  CHECK_NEAR(kiln.state()["remaining_hold"].as<int>(), 300, 2);
  kiln.run(310);
  CHECK(kiln.state()["step"] == 1);
  CHECK(kiln.state()["remaining_hold"] == -1);
}

TEST(stop_clears_the_remaining_hold) {
  Kiln kiln;
  kiln.post(R"({"name":"hold","schedule":[[3600,120,10]]})");
  kiln.run(200);
  CHECK(kiln.state()["remaining_hold"].as<int>() > 0);
  kiln.request(HTTP_DELETE);
  CHECK(kiln.state()["remaining_hold"] == -1);
}

TEST(state_has_the_runtime_of_each_step) {
  Kiln kiln;
  CHECK(kiln.state()["step_runtimes"].is<JsonArray>());
  CHECK(kiln.state()["step_runtimes"].size() == 0);
  kiln.post(R"({"name":"steps","schedule":[[3600,120,0],[3600,220,10],[3600,20,0]]})");
  kiln.run(60);
  auto state = kiln.state();
  CHECK(state["step_runtimes"].size() == 1);
  CHECK(state["step_runtimes"][0] == 60);
  // 100 s for the first step, 100 s and a hold of 600 s for the second
  kiln.run(790);
  state = kiln.state();
  CHECK(state["step"] == 2);
  CHECK(state["step_runtimes"].size() == 3);
  CHECK_NEAR(state["step_runtimes"][0].as<int>(), 100, 3);
  CHECK_NEAR(state["step_runtimes"][1].as<int>(), 700, 3);
  int total = 0;
  for (int runtime : state["step_runtimes"].as<JsonArray>())
    total += runtime;
  CHECK(total == state["runtime"].as<int>());
}

// With a very high ramp to heat as fast as possible, the kiln takes longer than planned
TEST(step_runtimes_has_the_real_time_of_a_slow_step) {
  Kiln kiln;
  kiln.post(R"({"name":"slow","schedule":[[999999,120,0],[3600,200,0]]})");
  kiln.run_stalled(1000);
  kiln.set_temperature(120);
  kiln.run(10);
  auto state = kiln.state();
  CHECK(state["step"] == 1);
  CHECK_NEAR(state["step_runtimes"][0].as<int>(), 1000, 2);
}

TEST(step_runtimes_start_over_with_a_new_schedule) {
  Kiln kiln;
  kiln.post(R"({"name":"first","schedule":[[3600,120,0],[3600,200,0]]})");
  kiln.run(150);
  CHECK(kiln.state()["step_runtimes"].size() == 2);
  kiln.post(R"({"name":"second","schedule":[[100,600,0]]})");
  CHECK(kiln.state()["step_runtimes"].size() == 0);
  kiln.run(5);
  CHECK(kiln.state()["step_runtimes"][0] == 5);
  kiln.request(HTTP_DELETE);
  CHECK(kiln.state()["step_runtimes"].size() == 0);
}

static AsyncEventSource *find_event_source() {
  for (auto *handler : esphome::web_server_base::global_web_server_base->test_handlers) {
    if (auto *source = handler->test_event_source())
      return source;
  }
  return nullptr;
}

TEST(state_is_sent_when_a_page_connects) {
  Kiln kiln;
  kiln.post(R"({"name":"connect","schedule":[[100,600,5]]})");
  auto *events = find_event_source();
  CHECK(events != nullptr && events->test_on_connect);
  if (events == nullptr || !events->test_on_connect)
    return;
  const size_t before = events->test_events.size();
  AsyncEventSourceClient client;
  events->test_on_connect(&client);
  // The web server adds the client after the callback, so an event sent right away would miss it
  CHECK(events->test_events.size() == before);
  esphome::App.scheduler.call(esphome::millis());
  CHECK(events->test_events.size() == before + 1);
  if (events->test_events.size() != before + 1)
    return;
  CHECK(events->test_events.back().first == "state");
  CHECK(esphome::json::parse_json(events->test_events.back().second)["schedule"]["name"] == "connect");
}

TEST(state_is_sent_when_the_schedule_changes) {
  Kiln kiln;
  auto *events = find_event_source();
  CHECK(events != nullptr);
  if (events == nullptr)
    return;
  auto last_schedule = [&]() -> std::string {
    return esphome::json::parse_json(events->test_events.back().second)["schedule"]["name"];
  };
  size_t count = events->test_events.size();
  kiln.post(R"({"name":"change","schedule":[[3600,25,0]]})");
  CHECK(events->test_events.size() == count + 1);
  CHECK(last_schedule() == "change");

  count = events->test_events.size();
  kiln.post(R"({"name":"rejected","schedule":[]})");
  CHECK(events->test_events.size() == count);

  kiln.request(HTTP_DELETE);
  CHECK(events->test_events.size() == count + 1);
  CHECK(last_schedule() == "");

  kiln.post(R"({"name":"finish","schedule":[[3600,25,0]]})");
  count = events->test_events.size();
  kiln.run(10);
  CHECK(kiln.finished());
  CHECK(events->test_events.size() == count + 1);
  CHECK(last_schedule() == "finish");
  CHECK(esphome::json::parse_json(events->test_events.back().second)["finished_ago"] == 0);
}

// Runs before the other tests send events, once the real scheduler ran the state interval
static void check_state_event() {
  AsyncEventSource *events = find_event_source();
  CHECK(events != nullptr);
  if (events == nullptr)
    return;
  CHECK(events->test_url == "/kiln/state");
  CHECK(events->test_events.size() == 1);
  if (events->test_events.empty())
    return;
  CHECK(events->test_events[0].first == "state");
  CHECK(esphome::json::parse_json(events->test_events[0].second)["schedule"].is<JsonObject>());
}

// --- reboot during a schedule ---

// First run of the program: leaves the state of a firing behind and stops like a crash
[[noreturn]] static void crash_while_firing() {
  id(kiln).make_call().set_mode(esphome::climate::CLIMATE_MODE_HEAT).set_target_temperature(1000).perform();
  _Exit(esphome::global_preferences->sync() ? 0 : 1);
}

// Second run, before other tests: the climate restores its target but the schedule is gone
static void check_heater_off_after_reboot() {
  CHECK(id(kiln).mode == esphome::climate::CLIMATE_MODE_OFF);
  id(kiln_temperature).publish_state(900);
  CHECK(heater_level == 0);
}

// --- entry points, called from test_kiln_api.yaml ---

static int total_tests = 0;
static int failed_tests = 0;

static void run_test(const TestCase &test) {
  const int before = failures;
  test.run();
  const bool passed = failures == before;
  printf("%s %s\n", passed ? "PASS" : "FAIL", test.name);
  total_tests++;
  failed_tests += passed ? 0 : 1;
}

static void start_tests() {
  __asan_set_error_report_callback([](const char *) { memory_errors++; });
  if (getenv("KILN_TEST_CRASH") != nullptr)
    crash_while_firing();
  run_test({"heater_is_off_after_a_reboot", check_heater_off_after_reboot});
}

[[noreturn]] static void run_tests() {
  run_test({"state_is_pushed_every_10_seconds", check_state_event});
  for (const auto &test : tests())
    run_test(test);
  run_test({"no_memory_errors", [] { CHECK(memory_errors == 0); }});
  printf("%d tests, %d failed\n", total_tests, failed_tests);
  fflush(stdout);
  _Exit(failed_tests == 0 ? 0 : 1);
}
