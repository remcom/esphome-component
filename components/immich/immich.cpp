#include "immich.h"

#include <algorithm>
#include <cctype>
#include <cinttypes>
#include <cstdio>
#include <cstring>

#include "esphome/core/application.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"
#include "esphome/core/time.h"

namespace esphome::immich {

ESPHOME_LOG_TAG(TAG, "immich");

// One asset object from the search API, without people and EXIF data, is well
// under this size; the response is only read to extract the asset id.
static constexpr size_t MAX_RESPONSE_SIZE = 4096;
// With EXIF data, which includes a free-text description
static constexpr size_t MAX_EXIF_RESPONSE_SIZE = 12288;
// Searches in a row for an album and person without photos, before giving up until the next turn
static constexpr uint8_t MAX_EMPTY_SEARCHES = 5;
static constexpr const char *SLIDE_TIMER = "slide";
static constexpr size_t ASSET_ID_LENGTH = 36;  // UUID
static constexpr const char *ASSET_PATH = "/api/assets/";
static constexpr const char *THUMBNAIL_QUERY = "/thumbnail?size=preview";

static bool is_uuid(const std::string &value) {
  if (value.size() != ASSET_ID_LENGTH)
    return false;
  for (size_t i = 0; i < value.size(); i++) {
    const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
    if (dash ? value[i] != '-' : std::isxdigit(static_cast<unsigned char>(value[i])) == 0)
      return false;
  }
  return true;
}

#ifdef USE_IMMICH_ON_THIS_DAY
static constexpr time_t DAY_S = 86400;

// Midnight (local time) of the day that is `days` days after the one of `noon`.
static time_t local_midnight(time_t noon, int days) {
  ESPTime time = ESPTime::from_epoch_local(noon + days * DAY_S);
  time.hour = 0;
  time.minute = 0;
  time.second = 0;
  time.recalc_timestamp_local();
  return time.timestamp;
}

// ISO 8601 with milliseconds, as Immich wants it: 2024-07-13T22:00:00.000Z
static void write_utc_time(char *buffer, size_t size, time_t timestamp, unsigned milliseconds) {
  const ESPTime time = ESPTime::from_epoch_utc(timestamp);
  snprintf(buffer, size, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", static_cast<unsigned>(time.year), time.month,
           time.day_of_month, time.hour, time.minute, time.second, milliseconds);
}
#endif

static const char *pick_random(const FixedVector<const char *> &ids) { return ids[random_uint32() % ids.size()]; }

void Immich::setup() {
  RAMAllocator<uint8_t> allocator;
  this->response_size_ = this->wants_exif_() ? MAX_EXIF_RESPONSE_SIZE : MAX_RESPONSE_SIZE;
  this->response_buf_ = allocator.allocate(this->response_size_);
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

  // Keep only what is used of each asset in the parsed document
  this->filter_[0]["id"] = true;
  if (this->wants_exif_()) {
    this->filter_[0]["localDateTime"] = true;
    this->filter_[0]["exifInfo"]["city"] = true;
    this->filter_[0]["exifInfo"]["country"] = true;
  }

  this->image_->add_request_header("x-api-key", this->api_key_);
  this->image_->add_on_finished_callback([this](bool) { this->on_image_done_(true); });
  this->image_->add_on_error_callback([this]() { this->on_image_done_(false); });
  // Idle until the immich.start action is called; loop() only runs while a search request is in flight.
  this->stop_poller();
  this->disable_loop();
}

void Immich::update() { this->show_next_(false); }

bool Immich::wants_exif_() const {
#ifdef USE_TEXT_SENSOR
  return this->photo_date_text_sensor_ != nullptr || this->photo_location_text_sensor_ != nullptr;
#else
  return false;
#endif
}

void Immich::next_image() {
  // A search still running already brings a new photo; show_next_() keeps it from being cancelled
  if (this->container_ == nullptr && this->image_->is_decoding()) {
    ESP_LOGD(TAG, "Image still loading, showing the next one after it");
    this->next_pending_ = true;
    return;
  }
  this->show_next_(false);
}

void Immich::set_album(const std::string &album_id) {
  if (!album_id.empty() && !is_uuid(album_id)) {
    ESP_LOGW(TAG, "Ignoring album id '%s': not a UUID", album_id.c_str());
    return;
  }
  if (album_id == this->album_override_)
    return;
  this->album_override_ = album_id;
  this->reset_attempts_();
#ifdef USE_IMMICH_ON_THIS_DAY
  this->empty_years_ = 0;
#endif
  ESP_LOGD(TAG, "Album: %s", album_id.empty() ? "as configured" : album_id.c_str());
  if (this->container_ != nullptr) {
    // Still searching the previous album: start over
    this->container_->end();
    this->container_ = nullptr;
    this->show_next_(this->slideshow_search_);
  }
}

void Immich::on_image_done_(bool ok) {
#ifdef USE_TEXT_SENSOR
  // With the photo, not when it was found: until now the previous one was on the display
  if (ok && this->wants_exif_()) {
    PUBLISH_STATE(this->photo_date_text_sensor_, this->caption_date_);
    PUBLISH_STATE(this->photo_location_text_sensor_, this->caption_location_);
  }
#endif
  if (this->next_pending_) {
    // Not from this callback: online_image closes the connection after it
    this->defer([this]() {
      if (this->next_pending_)
        this->show_next_(false);
    });
  }
}

std::string Immich::build_search_body_() const {
  // Immich looks for photos that are in all albums and show all people of the request, so an album
  // and a person are picked here
  std::string body = "{";
  if (!this->album_override_.empty() || !this->album_ids_.empty()) {
    body.append(R"("albumIds":[")")
        .append(this->album_override_.empty() ? pick_random(this->album_ids_) : this->album_override_.c_str())
        .append(R"("],)");
  }
  if (!this->person_ids_.empty())
    body.append(R"("personIds":[")").append(pick_random(this->person_ids_)).append(R"("],)");
  if (this->favorites_)
    body.append(R"("isFavorite":true,)");
  const char *after = this->taken_after_;
  const char *before = this->taken_before_;
#ifdef USE_IMMICH_ON_THIS_DAY
  if (this->years_ago_ != 0) {
    after = this->range_start_;
    before = this->range_end_;
  }
#endif
  if (after[0] != '\0')
    body.append(R"("takenAfter":")").append(after).append(R"(",)");
  if (before[0] != '\0')
    body.append(R"("takenBefore":")").append(before).append(R"(",)");
  // Videos are excluded; people are left out to keep the response small
  body.append(R"("size":1,"type":"IMAGE","withPeople":false,"withExif":)");
  body.append(this->wants_exif_() ? "true}" : "false}");
  return body;
}

void Immich::reset_attempts_() {
  this->empty_searches_ = 0;
#ifdef USE_IMMICH_ON_THIS_DAY
  this->tried_years_ = 0;
#endif
}

#ifdef USE_IMMICH_ON_THIS_DAY
uint64_t Immich::years_left_() const {
  const uint64_t all = this->years_ >= 64 ? UINT64_MAX : (uint64_t{1} << this->years_) - 1;
  return all & ~(this->tried_years_ | this->empty_years_);
}

bool Immich::pick_year_() {
  this->years_ago_ = 0;
  if (this->clock_ == nullptr)
    return true;
  const ESPTime now = this->clock_->now();
  if (!now.is_valid()) {
    if (this->any_day_fallback_)
      return true;
    ESP_LOGW(TAG, "No photo of this day: the time is not known yet");
    this->status_set_warning(LOG_STR("Time not known"));
    return false;
  }
  const uint32_t day = now.year * 10000 + now.month * 100 + now.day_of_month;
  if (day != this->day_) {
    this->day_ = day;
    this->empty_years_ = 0;
  }

  uint64_t left = this->years_left_();
  if (left == 0) {
    if (this->any_day_fallback_)
      return true;
    ESP_LOGW(TAG, "No photos of this day in the last %u years", this->years_);
    this->status_set_warning(LOG_STR("No image found"));
    this->reset_attempts_();
    return false;
  }
  for (uint32_t skip = random_uint32() % __builtin_popcountll(left); skip > 0; skip--)
    left &= left - 1;  // clears the lowest year
  this->years_ago_ = __builtin_ctzll(left) + 1;

  ESPTime date{};
  date.year = now.year - this->years_ago_;
  date.month = now.month;
  // February 29 has no counterpart in most years
  date.day_of_month = std::min<uint8_t>(now.day_of_month, days_in_month(date.month, date.year));
  date.hour = 12;
  date.recalc_timestamp_local();
  write_utc_time(this->range_start_, sizeof(this->range_start_), local_midnight(date.timestamp, -this->days_), 0);
  write_utc_time(this->range_end_, sizeof(this->range_end_), local_midnight(date.timestamp, this->days_ + 1) - 1, 999);
  return true;
}
#endif

bool Immich::can_search_again_() {
  const size_t albums = this->album_override_.empty() ? this->album_ids_.size() : 1;
  const bool several = albums > 1 || this->person_ids_.size() > 1;
#ifdef USE_IMMICH_ON_THIS_DAY
  if (this->years_ago_ != 0) {
    const uint64_t year = uint64_t{1} << (this->years_ago_ - 1);
    this->tried_years_ |= year;
    // For one album and person the answer stays the same until tomorrow
    if (!several)
      this->empty_years_ |= year;
    ESP_LOGD(TAG, "No photo of this day %u years ago", this->years_ago_);
    return this->years_left_() != 0 || this->any_day_fallback_;
  }
#endif
  if (several && ++this->empty_searches_ < MAX_EMPTY_SEARCHES) {
    ESP_LOGD(TAG, "No image asset found, trying another album or person");
    return true;
  }
  return false;
}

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
  this->reset_attempts_();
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

  this->next_pending_ = false;
#ifdef USE_IMMICH_ON_THIS_DAY
  if (!this->pick_year_())
    return;
#endif
  std::string body = this->build_search_body_();
  ESP_LOGD(TAG, "POST %s body %s", this->search_url_, body.c_str());
  this->container_ = this->parent_->begin(this->search_url_, "POST", std::move(body), this->headers_, {},
                                          this->parent_->get_timeout());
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
    if (capacity == 0 || capacity > this->response_size_)
      capacity = this->response_size_;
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
    if (this->response_len_ >= this->response_size_) {
      ESP_LOGW(TAG, "Search response is larger than %zu bytes", this->response_size_);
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
    // Another year, album or person of the configuration may have photos
    if (this->can_search_again_()) {
      this->show_next_(this->slideshow_search_);
      return;
    }
    this->reset_attempts_();
    ESP_LOGW(TAG, "No image asset found; check the album and person ids and API key permissions");
    this->status_set_warning(LOG_STR("No image found"));
    return;
  }
  this->reset_attempts_();
  if (strlen(asset_id) != ASSET_ID_LENGTH) {
    ESP_LOGW(TAG, "Unexpected asset id '%s'", asset_id);
    this->status_set_warning(LOG_STR("Invalid search response"));
    return;
  }
  this->status_clear_warning();
#ifdef USE_TEXT_SENSOR
  if (this->wants_exif_())
    this->read_caption_(assets[0]);
#endif

  this->asset_url_.resize(this->asset_url_prefix_len_);
  this->asset_url_.append(asset_id).append(THUMBNAIL_QUERY);
  ESP_LOGD(TAG, "Showing asset %s from %s", asset_id, this->asset_url_.c_str());
  this->image_->set_url(this->asset_url_);
  this->image_->update();
}

#ifdef USE_TEXT_SENSOR
void Immich::read_caption_(JsonObject asset) {
  // "2023-07-14T15:32:10.000Z": the local time where the photo was taken, despite the Z
  this->caption_date_.clear();
  const char *taken = asset["localDateTime"].as<const char *>();
  ESPTime time{};
  if (taken != nullptr && strlen(taken) >= 10 && ESPTime::strptime(taken, 10, time)) {
    // Fills in the day of the week, for formats that use it
    time.recalc_timestamp_utc(false);
    time = ESPTime::from_epoch_utc(time.timestamp);
    char buffer[ESPTime::STRFTIME_BUFFER_SIZE];
    this->caption_date_.assign(buffer, time.strftime_to(buffer, this->date_format_));
  }

  this->caption_location_.clear();
  for (const char *key : {"city", "country"}) {
    const char *part = asset["exifInfo"][key].as<const char *>();
    if (part == nullptr || part[0] == '\0')
      continue;
    if (!this->caption_location_.empty())
      this->caption_location_.append(", ");
    this->caption_location_.append(part);
  }
}
#endif

void Immich::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Immich:\n"
                "  Server: %s\n"
                "  Favorites only: %s\n"
                "  Slide interval: %" PRIu32 " ms",
                this->base_url_, YESNO(this->favorites_), this->get_update_interval());
  if (this->taken_after_[0] != '\0')
    ESP_LOGCONFIG(TAG, "  Taken after: %s", this->taken_after_);
  if (this->taken_before_[0] != '\0')
    ESP_LOGCONFIG(TAG, "  Taken before: %s", this->taken_before_);
#ifdef USE_IMMICH_ON_THIS_DAY
  if (this->clock_ != nullptr) {
    ESP_LOGCONFIG(TAG, "  On this day: last %u years, %u days around it, otherwise %s", this->years_, this->days_,
                  this->any_day_fallback_ ? "any photo" : "none");
  }
#endif
  for (const char *id : this->album_ids_)
    ESP_LOGCONFIG(TAG, "  Album: %s", id);
  for (const char *id : this->person_ids_)
    ESP_LOGCONFIG(TAG, "  Person: %s", id);
#ifdef USE_TEXT_SENSOR
  LOG_TEXT_SENSOR("  ", "Photo Date", this->photo_date_text_sensor_);
  LOG_TEXT_SENSOR("  ", "Photo Location", this->photo_location_text_sensor_);
#endif
}

}  // namespace esphome::immich
