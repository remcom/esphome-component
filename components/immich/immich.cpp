#include "immich.h"

#include <cstring>

#include "esphome/core/application.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

namespace esphome::immich {

ESPHOME_LOG_TAG(TAG, "immich");

// One asset object from the search API, without people and EXIF data, is well
// under this size; the response is only read to extract the asset id.
static constexpr size_t MAX_RESPONSE_SIZE = 4096;
static constexpr const char *SLIDE_TIMER = "slide";
static constexpr size_t ASSET_ID_LENGTH = 36;  // UUID
static constexpr const char *ASSET_PATH = "/api/assets/";
static constexpr const char *THUMBNAIL_QUERY = "/thumbnail?size=preview";

void Immich::setup() {
  RAMAllocator<uint8_t> allocator;
  this->response_buf_ = allocator.allocate(MAX_RESPONSE_SIZE);
  if (this->response_buf_ == nullptr) {
    this->mark_failed(LOG_STR("Failed to allocate response buffer"));
    return;
  }

  this->headers_.reserve(2);
  this->headers_.push_back({"x-api-key", this->api_key_});
  this->headers_.push_back({"Content-Type", "application/json"});

  this->asset_url_.reserve(strlen(this->base_url_) + strlen(ASSET_PATH) + ASSET_ID_LENGTH + strlen(THUMBNAIL_QUERY));
  this->asset_url_.append(this->base_url_).append(ASSET_PATH);
  this->asset_url_prefix_len_ = this->asset_url_.size();

  // Keep only the id of each asset in the parsed document
  this->filter_[0]["id"] = true;

  this->image_->add_request_header("x-api-key", this->api_key_);
  // Idle until the immich.start action is called; loop() only runs while a search request is in flight.
  this->stop_poller();
  this->disable_loop();
}

void Immich::update() { this->show_next_(false); }

void Immich::start() {
  if (this->running_)
    return;
  this->running_ = true;
  // Not start_poller(): its first tick comes at a random moment within 5 s, cutting the first image short
  this->schedule_next_();
  this->show_next_(true);
}

void Immich::schedule_next_() {
  this->set_timeout(SLIDE_TIMER, this->get_update_interval(), [this]() {
    this->schedule_next_();
    this->show_next_(true);
  });
}

void Immich::stop() {
  if (!this->running_)
    return;
  this->running_ = false;
  this->cancel_timeout(SLIDE_TIMER);
  // Keep the image on screen: drop a search the slideshow still has in flight
  if (this->container_ != nullptr && this->slideshow_search_) {
    this->container_->end();
    this->container_ = nullptr;
    this->disable_loop();
  }
}

// The search request runs from loop() without blocking it on ESP-IDF 5.5.3 or later (ESP32 Arduino too:
// it uses the IDF client), apart from the name lookup, TCP connect and TLS handshake to the server. On
// older ESP-IDF http_request blocks until the server answers, at most `timeout`. The image itself is
// downloaded by online_image.
void Immich::show_next_(bool slideshow) {
  if (this->is_failed())
    return;
  if (this->container_ != nullptr) {
    ESP_LOGD(TAG, "Previous search still running, skipping");
    // An image asked for with next_image() is shown even when the slideshow stops meanwhile
    this->slideshow_search_ = this->slideshow_search_ && slideshow;
    return;
  }
  if (this->image_->is_decoding()) {
    ESP_LOGD(TAG, "Previous image still loading, skipping");
    return;
  }

  ESP_LOGD(TAG, "POST %s body %s", this->search_url_, this->search_body_);
  this->container_ = this->parent_->begin(this->search_url_, "POST", std::string(this->search_body_), this->headers_,
                                          {}, this->parent_->get_timeout());
  if (this->container_ == nullptr) {
    ESP_LOGW(TAG, "Request to Immich server failed");
    this->status_set_warning(LOG_STR("Image search failed"));
    return;
  }
  this->reading_ = false;
  this->slideshow_search_ = slideshow;
  this->enable_loop();
}

void Immich::loop() {
  if (this->container_ == nullptr) {
    this->disable_loop();
    return;
  }
  const uint32_t now = App.get_loop_component_start_time();
  if (!this->reading_) {
    const auto progress = this->container_->poll();
    if (progress == http_request::HttpRequestProgress::HTTP_REQUEST_PROGRESS_PENDING)
      return;
    if (progress == http_request::HttpRequestProgress::HTTP_REQUEST_PROGRESS_FAILED) {
      ESP_LOGW(TAG, "Request to Immich server failed");
      this->finish_request_(false);
      return;
    }
    if (this->container_->status_code < 0) {
      // http_request's own code: no response within `timeout`
      ESP_LOGW(TAG, "No response from Immich server");
      this->finish_request_(false);
      return;
    }
    if (!http_request::is_success(this->container_->status_code)) {
      ESP_LOGW(TAG, "Immich server returned HTTP status %d", this->container_->status_code);
      this->finish_request_(false);
      return;
    }
    size_t capacity = this->container_->content_length;
    if (capacity == 0 || capacity > MAX_RESPONSE_SIZE)
      capacity = MAX_RESPONSE_SIZE;
    this->response_capacity_ = capacity;
    this->response_len_ = 0;
    this->last_data_ms_ = now;
    this->reading_ = true;
  }

  if (this->container_->is_read_complete()) {
    this->finish_request_(true);
    return;
  }
  if (this->response_len_ >= this->response_capacity_) {
    if (this->response_len_ >= MAX_RESPONSE_SIZE) {
      ESP_LOGW(TAG, "Search response is larger than %zu bytes", MAX_RESPONSE_SIZE);
    } else {
      ESP_LOGW(TAG, "Search response longer than its Content-Length");
    }
    this->finish_request_(false);
    return;
  }
  const int len = this->container_->read_available(this->response_buf_ + this->response_len_,
                                                   this->response_capacity_ - this->response_len_);
  if (len > 0) {
    this->response_len_ += len;
    this->last_data_ms_ = now;
  } else if (len < 0 || now - this->last_data_ms_ >= this->parent_->get_timeout()) {
    ESP_LOGW(TAG, "Search response incomplete (%zu bytes read)", this->response_len_);
    this->finish_request_(false);
  }
}

void Immich::finish_request_(bool ok) {
  this->container_->end();
  this->container_ = nullptr;
  this->disable_loop();
  if (!ok) {
    this->status_set_warning(LOG_STR("Image search failed"));
    return;
  }
  this->show_asset_();
}

void Immich::show_asset_() {
  JsonDocument doc(json::heap_json_allocator());
  DeserializationError err =
      deserializeJson(doc, this->response_buf_, this->response_len_, DeserializationOption::Filter(this->filter_));
  if (err) {
    ESP_LOGW(TAG, "Failed to parse search response: %s", err.c_str());
    this->status_set_warning(LOG_STR("Invalid search response"));
    return;
  }
  JsonArray assets = doc.as<JsonArray>();
  const char *asset_id = assets.isNull() || assets.size() == 0 ? nullptr : assets[0]["id"].as<const char *>();
  if (asset_id == nullptr) {
    ESP_LOGW(TAG, "No image asset found in album; check the album id and API key permissions");
    this->status_set_warning(LOG_STR("No image in album"));
    return;
  }
  if (strlen(asset_id) != ASSET_ID_LENGTH) {
    ESP_LOGW(TAG, "Unexpected asset id '%s'", asset_id);
    this->status_set_warning(LOG_STR("Invalid search response"));
    return;
  }
  this->status_clear_warning();

  this->asset_url_.resize(this->asset_url_prefix_len_);
  this->asset_url_.append(asset_id).append(THUMBNAIL_QUERY);
  ESP_LOGD(TAG, "Showing asset %s from %s", asset_id, this->asset_url_.c_str());
  this->image_->set_url(this->asset_url_);
  this->image_->update();
}

void Immich::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Immich:\n"
                "  Server: %s\n"
                "  Album: %s\n"
                "  Slide interval: %" PRIu32 " ms",
                this->base_url_, this->album_id_, this->get_update_interval());
}

}  // namespace esphome::immich
