#pragma once

#include "esphome/components/http_request/http_request.h"
#include "esphome/components/json/json_util.h"
#include "esphome/components/online_image/online_image.h"
#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/helpers.h"

#ifdef USE_IMMICH_ON_THIS_DAY
#include "esphome/components/time/real_time_clock.h"
#endif
#ifdef USE_TEXT_SENSOR
#include "esphome/components/text_sensor/text_sensor.h"
#endif

#include <initializer_list>
#include <memory>
#include <string>

namespace esphome::immich {

/**
 * @brief Slideshow of photos from an Immich server.
 *
 * Every update interval, one random image asset is picked from the configured
 * albums, people or favorites via the Immich search API, and the linked
 * online_image is pointed at that asset's preview and updated. The slideshow is idle until started with
 * the immich.start action, so it can be used as a screensaver.
 */
class Immich : public PollingComponent, public Parented<http_request::HttpRequestComponent> {
#ifdef USE_TEXT_SENSOR
  SUB_TEXT_SENSOR(photo_date)
  SUB_TEXT_SENSOR(photo_location)
#endif

 public:
  Immich(online_image::OnlineImage *image, const char *base_url, const char *search_url, const char *api_key)
      : image_(image), base_url_(base_url), search_url_(search_url), api_key_(api_key) {}

  void setup() override;
  void loop() override;
  void update() override;
  void dump_config() override;

  /// Each photo comes from one of these albums, picked at random
  void set_album_ids(std::initializer_list<const char *> album_ids) { this->album_ids_ = album_ids; }
  /// Each photo shows one of these people, picked at random
  void set_person_ids(std::initializer_list<const char *> person_ids) { this->person_ids_ = person_ids; }
  void set_favorites(bool favorites) { this->favorites_ = favorites; }
  /// Only photos from this range, both ends included; empty = open. ISO 8601 times in UTC
  void set_taken_range(const char *after, const char *before) {
    this->taken_after_ = after;
    this->taken_before_ = before;
  }
#ifdef USE_IMMICH_ON_THIS_DAY
  /// Only photos taken on this day of the year, or up to `days` days from it, in the last `years` years.
  /// With `fallback`, any photo when there are none.
  void set_on_this_day(time::RealTimeClock *clock, uint8_t years, uint8_t days, bool fallback) {
    this->clock_ = clock;
    this->years_ = years;
    this->days_ = days;
    this->any_day_fallback_ = fallback;
  }
#endif
#ifdef USE_TEXT_SENSOR
  void set_date_format(const char *format) { this->date_format_ = format; }
#endif

  /// Start the slideshow: show an image now and keep rotating every update interval.
  void start();
  /// Stop the slideshow. The last image stays on the linked online_image.
  void stop();
  /// Show the next image once, without changing the running state. While an image is still loading,
  /// the next one follows it.
  void next_image();
  /// Take photos from this album instead of the configured ones; empty goes back to those. The
  /// photo on screen stays until the next one.
  void set_album(const std::string &album_id);

  bool is_running() const { return this->running_; }

 protected:
  /// Show the next image one update interval from now, and so on until stop().
  void schedule_next_();
  void show_next_(bool slideshow);
  /// End the search request; on success pick an asset from the response and load it.
  void finish_request_(bool ok);
  void show_asset_();
  std::string build_search_body_() const;
  /// A photo was found, or the search for one given up
  void reset_attempts_();
  /// Whether another search may find a photo after one without a result
  bool can_search_again_();
#ifdef USE_IMMICH_ON_THIS_DAY
  /// Picks the year of the next search. False when there is none left, and no fallback either.
  bool pick_year_();
  uint64_t years_left_() const;
#endif
  /// The photo that was loading is on the image, or failed to load
  void on_image_done_(bool ok);
  bool wants_exif_() const;
#ifdef USE_TEXT_SENSOR
  /// Keep date and place of the asset found, to publish them once its photo is loaded
  void read_caption_(JsonObject asset);
#endif

  online_image::OnlineImage *image_;
  const char *base_url_;
  const char *search_url_;
  const char *api_key_;
  FixedVector<const char *> album_ids_;
  FixedVector<const char *> person_ids_;
  bool favorites_{false};
  const char *taken_after_{""};
  const char *taken_before_{""};
#ifdef USE_IMMICH_ON_THIS_DAY
  time::RealTimeClock *clock_{nullptr};
  uint8_t years_{0};
  uint8_t days_{0};
  bool any_day_fallback_{true};
  uint8_t years_ago_{0};  // of the search in flight; 0 = any day
  // Bit n-1: n years ago
  uint64_t tried_years_{0};  // for this photo
  uint64_t empty_years_{0};  // no photos on day_
  uint32_t day_{0};
  // Range of the search, as taken_after_ and taken_before_ take them
  char range_start_[25]{};
  char range_end_[25]{};
#endif
  // Set with set_album(); replaces album_ids_ unless empty
  std::string album_override_;
#ifdef USE_TEXT_SENSOR
  const char *date_format_{"%Y-%m-%d"};
  std::string caption_date_;
  std::string caption_location_;
#endif
  std::vector<http_request::Header> headers_;
  // Reserved in setup() for the full thumbnail URL, so building it does not reallocate
  std::string asset_url_;
  size_t asset_url_prefix_len_{0};
  uint8_t *response_buf_{nullptr};
  // The search request in flight, advanced from loop(); nullptr when idle
  std::shared_ptr<http_request::HttpContainer> container_;
  size_t response_size_{0};  // of response_buf_
  size_t response_len_{0};
  size_t response_capacity_{0};
  uint32_t last_data_ms_{0};
  JsonDocument filter_;
  bool running_{false};
  // The search in flight was started by the slideshow, so stop() cancels it
  bool slideshow_search_{false};
  // Response headers received; the body is being read
  bool reading_{false};
  // next_image() was called while an image was loading
  bool next_pending_{false};
  // Searches without a result since the last photo, when another album or person may have one
  uint8_t empty_searches_{0};
};

}  // namespace esphome::immich
