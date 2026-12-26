# immich — photo slideshow from an Immich album

Show photos from an [Immich](https://immich.app) album on an ESPHome display. Every update interval
the component asks the Immich server for one random image from the chosen albums, people or
favourites, points an
[`online_image`](https://esphome.io/components/image/online_image/) at that photo's preview and
downloads it. The slideshow is idle until it is started with `immich.start`, so it works well as a
screensaver.

## Installation

```yaml
external_components:
  - source:
      type: git
      url: https://github.com/remcom/esphome-component
      ref: 2026.12.1
    components:
      - immich
```

Requires ESPHome 2026.12.0 or newer.

## Configuration

A complete device configuration: [`examples/immich/immich-photo-frame.yaml`](../examples/immich/immich-photo-frame.yaml).

The component needs an `http_request` component and an `online_image` to load the photos into. The
`url` of the `online_image` is a placeholder: the component replaces it with the address of each
photo it shows.

```yaml
http_request:
  timeout: 10s

image:
  - platform: online_image
    id: slideshow_image
    url: http://immich.local:2283/  # replaced by the component
    format: JPEG
    type: RGB565
    resize: 320x240

immich:
  id: my_immich
  url: http://immich.local:2283
  api_key: !secret immich_api_key
  album_id: 9c5e2bd7-3b0f-4bb1-90b4-4a2e0e6a7b3d
  image_id: slideshow_image
  update_interval: 30s

display:
  - platform: mipi_spi
    model: ILI9342
    # ...
    lambda: |-
      it.image(0, 0, id(slideshow_image));
```

The album id is the UUID at the end of the album's web address
(`https://immich.example.com/albums/<album_id>`). Create the API key under *Account Settings →
API Keys* as a user who can see the albums; a key with restricted permissions must be allowed to
search assets and to view them.

### Options

| Key | Default | Description |
|-----|---------|-------------|
| `url` | — | Base address of the Immich server, e.g. `http://immich.local:2283` |
| `api_key` | — | Immich API key, sent as `x-api-key` with every request (search and photo download) |
| `album_id` | — | UUID of the album to show, or a list of up to 32. With several albums, each photo comes from one picked at random |
| `person_id` | — | UUID of a person (from the address of their page in Immich), or a list. With several people, each photo shows one picked at random |
| `favorites` | `false` | Only photos marked as favourite |
| `taken_after`, `taken_before` | — | Only photos taken from the first date on and before the second one (`YYYY-MM-DD`, days in UTC). Either can be left out |
| `on_this_day` | — | Only photos of this day in earlier years, see [On this day](#on-this-day) |
| `image_id` | — | The `online_image` the photos are loaded into |
| `http_request_id` | — | The `http_request` component to use, when there is more than one |
| `update_interval` | `30s` | Time each photo is shown while the slideshow runs |

At least one of `album_id`, `person_id`, `favorites: true`, a date and `on_this_day` is required. Combined, a photo must meet
all of them: favourites of that person in that album. Albums and people are picked with equal chance,
however many photos they hold.

Multiple `immich` instances can be configured, for example one per album or per display.

### On this day

```yaml
time:
  - platform: homeassistant
    id: ha_time

immich:
  # ...
  on_this_day:
    time_id: ha_time
    years: 20        # how far back, 1 to 64, default 20
    days: 0          # also photos up to this many days before and after, 0 to 30, default 0
    fallback: true   # show any photo when there is none of this day, default true
```

Each photo comes from a random year. When a year has no photos of this day the next one is tried right away,
and with a single album and person the component remembers that until the next day. A day runs from midnight to
midnight in the time zone of the `time` component; on February 29 other years use the 28th. `album_id`,
`person_id` and `favorites` keep applying, also to the photos shown as fallback. It cannot be combined with
`taken_after` and `taken_before`.

Until the time is known, any photo is shown, or with `fallback: false` none.

### Actions and conditions

```yaml
on_...:
  - immich.start: my_immich       # show a photo now and rotate every update_interval
  - immich.stop: my_immich        # stop rotating; the last photo stays on the image (a search still running is dropped)
  - immich.next_image: my_immich  # show the next photo once, without starting or stopping
  - immich.set_album:             # show another album from the next photo on
      id: my_immich
      album_id: 1d2c3b4a-5f6e-4a7b-8c9d-0e1f2a3b4c5d  # templatable; "" = the configured albums again
  - if:
      condition:
        immich.is_running: my_immich
      then:
        # ...
```

`next_image` while a photo is still loading shows the next one right after it. `set_album` replaces
`album_id`, while `person_id` and `favorites` keep applying; it is not stored, so a restart goes back
to the configuration.

Example: choose the album from Home Assistant.

```yaml
select:
  - platform: template
    name: Album
    optimistic: true
    options: [All, Holiday]
    initial_option: All
    on_value:
      - immich.set_album:
          id: my_immich
          album_id: !lambda |-
            return x == "Holiday" ? "1d2c3b4a-5f6e-4a7b-8c9d-0e1f2a3b4c5d" : "";
      - immich.next_image: my_immich
```

### Caption

The date and place of the photo on the display are available as text sensors, for Home Assistant or
to draw next to the photo:

```yaml
text_sensor:
  - platform: immich
    photo_date:
      id: photo_date
      name: Photo date
      format: "%d-%m-%Y"  # strftime, default %Y-%m-%d; only the date is known
    photo_location:
      id: photo_location
      name: Photo location  # "Lisbon, Portugal"; empty without GPS data
```

They change when the photo has loaded, so they always belong to the photo shown. Names of months and
days (`%B`, `%A`) are in English.

Example: start the slideshow after a minute without touches, stop it on the next touch.

```yaml
touchscreen:
  - platform: ...
    on_release:
      - immich.stop: my_immich
      - script.execute: screensaver_timer

script:
  - id: screensaver_timer
    mode: restart
    then:
      - delay: 60s
      - immich.start: my_immich
```

## How it works

1. The component sends `POST /api/search/random` with an album id and person id, `type: IMAGE`
   (videos are skipped) and `size: 1`, leaving out people data so the response stays small. EXIF data
   is only requested for the caption. Immich looks for photos that are in *all* albums of a request,
   so the component picks one album and one person per photo; when that finds nothing it tries up to
   four other picks.
2. It sets the `online_image` URL to `/api/assets/<id>/thumbnail?size=preview` and starts the
   download. The `online_image` decodes and resizes the photo in its own loop and triggers its
   `on_download_finished` / `on_error` automations as usual.
3. If the previous photo is still loading when the next one is due, that turn is skipped.

A failed request, no response within the `http_request` timeout, an HTTP error, an unexpected
response or no matching photo sets a warning status on the component (with a log message and a short
reason: "Image search failed", "Invalid search response" or "No image found"); the next
successful photo clears it.

## Scope / Limitations

- The search request runs without blocking the main loop on ESP-IDF 5.5.3 or later, apart from the
  DNS lookup and connection to a new host and the TLS handshake. This includes the Arduino framework:
  on ESP32 `http_request` uses the ESP-IDF HTTP client there too, and Arduino 4.0 (the default since
  ESPHome 2026.12) is built on ESP-IDF 6.1. Only on ESP-IDF older than 5.5.3 does `http_request` block
  until the server answers, at most for its timeout. The photo download itself does not block.
- The search response may be at most 4 KiB, or 12 KiB with a caption; that is several times what one
  asset takes.
- Immich preview images are large (1440 px on the long side by default). Decoding them needs a lot
  of RAM; use an ESP32 with PSRAM and set `resize` on the `online_image` to the display size.
- The dates use the search options `takenAfter` and `takenBefore`. Immich marks these as deprecated since
  version 3.2 but still has them; a later version may need an update of this component.
- Only images are shown; videos in the album are skipped. Photos are picked at random, so one can
  come up again before all photos of the album have been shown.
- The component is compile-tested on ESP32 (ESP-IDF and Arduino) and host.

## Running tests

```bash
pytest tests/immich/test_schema.py -v                       # schema tests, no hardware

# Slideshow timing against a fake Immich server; starts the program itself
esphome compile tests/components/immich/test-fake-server.host.yaml
esphome compile tests/components/immich/test-on-this-day.host.yaml
pytest tests/immich/test_host_build.py --host-builds -v

esphome compile tests/components/immich/test.esp32-idf.yaml
```
