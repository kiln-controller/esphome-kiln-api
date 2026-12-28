#pragma once
// Test replacement for web_server_base and the ESPAsyncWebServer 3.12.1 types kiln_api uses.
// Members starting with test_ do not exist in the real classes.

#include <functional>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>
#include <vector>

class String {
 public:
  String(std::string s) : s_(std::move(s)) {}
  bool startsWith(const char *prefix) const { return this->s_.rfind(prefix, 0) == 0; }
  String substring(size_t from) const { return from < this->s_.size() ? this->s_.substr(from) : std::string(); }
  bool operator==(const char *other) const { return this->s_ == other; }

 private:
  std::string s_;
};

enum WebRequestMethod { HTTP_GET, HTTP_POST, HTTP_DELETE, HTTP_PUT, HTTP_OPTIONS };

struct AsyncWebServerResponse {
  int code{0};
  std::string body;
  std::map<std::string, std::string> headers;
  void addHeader(const char *name, const char *value) { this->headers[name] = value; }
};

class AsyncResponseStream {};

class AsyncWebServerRequest {
 public:
  AsyncWebServerRequest(WebRequestMethod method, std::string url) : method_(method), url_(std::move(url)) {}
  // The library frees _tempObject with the request as well
  ~AsyncWebServerRequest() {
    free(this->_tempObject);
    delete this->test_response;
  }
  AsyncWebServerRequest(const AsyncWebServerRequest &) = delete;
  AsyncWebServerRequest &operator=(const AsyncWebServerRequest &) = delete;

  WebRequestMethod method() const { return this->method_; }
  String url() const { return {this->url_}; }
  size_t contentLength() const { return this->test_content_length; }

  AsyncWebServerResponse *beginResponse(int code) {
    auto *response = new AsyncWebServerResponse();
    response->code = code;
    return response;
  }
  // The response goes out after the handler returns, so a later send() replaces an earlier one
  void send(AsyncWebServerResponse *response) {
    delete this->test_response;
    this->test_response = response;
  }
  void send(int code, const char * /*content_type*/ = "", const char *body = "") {
    auto *response = this->beginResponse(code);
    response->body = body;
    this->send(response);
  }

  void *_tempObject{nullptr};
  size_t test_content_length{0};
  AsyncWebServerResponse *test_response{nullptr};

 private:
  WebRequestMethod method_;
  std::string url_;
};

class AsyncEventSource;

class AsyncWebHandler {
 public:
  virtual ~AsyncWebHandler() = default;
  virtual bool canHandle(AsyncWebServerRequest *) const { return false; }
  virtual void handleRequest(AsyncWebServerRequest *) {}
  virtual void handleBody(AsyncWebServerRequest *, uint8_t *, size_t, size_t, size_t) {}
  virtual bool isRequestHandlerTrivial() const { return true; }

  virtual AsyncEventSource *test_event_source() { return nullptr; }  // ESPHome builds without RTTI
};

class AsyncEventSourceClient {};

class AsyncEventSource : public AsyncWebHandler {
 public:
  explicit AsyncEventSource(const char *url) : test_url(url) {}
  void send(const char *message, const char *event = nullptr, uint32_t = 0, uint32_t = 0) {
    this->test_events.emplace_back(event != nullptr ? event : "", message);
  }

  void onConnect(std::function<void(AsyncEventSourceClient *)> callback) { this->test_on_connect = callback; }

  AsyncEventSource *test_event_source() override { return this; }
  std::function<void(AsyncEventSourceClient *)> test_on_connect;
  std::string test_url;
  std::vector<std::pair<std::string, std::string>> test_events;
};

namespace esphome::web_server_base {

class WebServerBase {
 public:
  void add_handler(AsyncWebHandler *handler) { this->test_handlers.push_back(handler); }

  std::vector<AsyncWebHandler *> test_handlers;
};

inline WebServerBase *global_web_server_base = nullptr;

}  // namespace esphome::web_server_base
