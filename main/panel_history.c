// Append only actual measurements. The storage partition is reserved for
// this ring and never mounted as a filesystem. Only the supervisor writes.
#include "panel_history.h"
#include "panel_control.h"
#include "panel_room.h"
#include "panel_time.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "esp_log.h"
#include <math.h>
#include <stdio.h>
#include <stddef.h>
#include <stdatomic.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif
#include <stdlib.h>

enum { SECTOR = 4096, ROWS = 102, MAX_RANGE = 32 * 1440 };
typedef struct {
    uint32_t minute;
    uint16_t values[16];
    uint32_t crc;
} record_t;
typedef struct { uint32_t magic, first, inverse, reserved; } header_t;
_Static_assert(sizeof(record_t) == 40 && sizeof(header_t) + ROWS * sizeof(record_t) == SECTOR,
               "History format must match graphs.html");
static const uint32_t magic = 0x32475048; // HPG2
static const esp_partition_t *storage;
// Map the usable sectors in physical order. A previous flash layout may
// have left unrelated data anywhere in the partition. Never erase it.
static uint16_t *physical;
static unsigned sectors;
static size_t base_of(unsigned index)
{
    return (size_t)physical[index] * SECTOR;
}

// Only the supervisor changes the ring boundaries. A reader must not infer
// the oldest sector from a blank header after an interrupted erase.
static atomic_uint oldest, newest;
static unsigned cursor;
static uint32_t last_minute;
static const char *TAG = "history";

static bool read_header(unsigned index, header_t *h)
{
    return esp_partition_read(storage, base_of(index), h, sizeof(*h)) == ESP_OK;
}

static bool valid_header(header_t h)
{
    return h.magic == magic && h.first && h.inverse == ~h.first;
}

static bool erased(const void *data, size_t size)
{
    const uint8_t *bytes = data;
    for (size_t i = 0; i < size; ++i) if (bytes[i] != 0xff) return false;
    return true;
}

static uint16_t encode(panel_hm_reading_t reading, int scale, int bias)
{
    if (!reading.known) return UINT16_MAX;
    long n = lroundf(reading.value * scale) + bias;
    return n >= 0 && n < UINT16_MAX ? (uint16_t)n : UINT16_MAX;
}

static uint32_t checksum(const record_t *row)
{
    return esp_rom_crc32_le(0, (const uint8_t *)row, offsetof(record_t, crc));
}

// Bit 15 of the tank word marks the extended layout. Old tank values
// (whole degrees or biased TOP9) never set it. Keep the 40-byte ring intact.
// Each unavailable unsigned field uses all ones within its own bit width.
static void pack_panel_values(uint16_t *v, const panel_hm_snapshot_t *view, uint64_t now)
{
    panel_tank_goal_t goal;
    panel_tank_goal_snapshot(&goal);
    panel_room_history_t room;
    panel_room_history_snapshot(now, &room);
    unsigned tank = goal.known ? goal.value : PANEL_TANK_TARGET_DEFAULT;
    unsigned target = encode(room.target, 10, 0) & 0x1ff;
    v[3] = 0x8000 | (target << 6) | (tank - PANEL_TANK_TARGET_MIN);

    // Compressor 0..200 Hz. RSSI is present only with a humidity reading.
    unsigned signal = room.local_meter ? room.meter.rssi + 128 : 255;
    v[9] = (signal << 8) | (v[9] & 0xff);
    // Pressure 0..1000 centibar, automatic curve, CV warm-up and TOP4.
    unsigned mode = encode(view->fields[PANEL_HM_MODE], 1, 0) & 15;
    v[12] = (mode << 12) | (view->cv_warming_up << 11) |
            (room.curve_auto << 10) | (v[12] & 0x3ff);
    // Room temperature -50..60 °C in hundredths and two tri-state flags.
    v[13] = ((v[13] & 3) << 14) | (encode(room.temperature, 100, 5000) & 0x3fff);
    unsigned humidity = room.local_meter ? room.meter.humidity : 127;
    unsigned battery = room.local_meter ? room.meter.battery & 127 : 127;
    v[14] = ((v[14] & 3) << 14) | (battery << 7) | humidity;
}

static bool sample(record_t *row, uint64_t now)
{
    panel_hm_snapshot_t view;
    panel_heishamon_snapshot(now, &view);
    if (view.status != PANEL_HM_LIVE) return false;
    const panel_hm_reading_t *f = view.fields;
    uint16_t *v = row->values;
    v[0] = encode(f[PANEL_HM_FLOW_TEMP], 100, 10000);
    v[1] = encode(f[PANEL_HM_RETURN_TEMP], 100, 10000);
    v[2] = encode(f[PANEL_HM_TANK_TEMP], 100, 10000);
    v[3] = UINT16_MAX; // Include the panel target only alongside live measurements.
    v[4] = encode(f[PANEL_HM_OUTDOOR_TEMP], 100, 10000);
    v[5] = encode(f[PANEL_HM_ZONE_REQUEST], 100, 10000);
    // Legacy TOP27 uses 9500..18000 or 0xffff. In internal thermostat
    // mode pack its whole-degree request and TOP33 into the same word.
    if (panel_internal_thermostat(&view) && f[PANEL_HM_CONTROLLER_TEMP].known) {
        unsigned request = encode(f[PANEL_HM_ZONE_REQUEST], 1, 0);
        if (!panel_room_setpoint_valid(request)) request = 31;
        unsigned measured = encode(f[PANEL_HM_CONTROLLER_TEMP], 10, 200);
        if (measured <= 700) v[5] = 0x8000 | (request << 10) | measured;
    }
    v[6] = encode(f[PANEL_HM_ZONE_TARGET], 100, 10000);
    v[7] = encode(f[PANEL_HM_FLOW_RATE], 100, 0);
    v[8] = encode(f[PANEL_HM_PUMP_SPEED], 1, 0);
    v[9] = encode(f[PANEL_HM_COMPRESSOR], 1, 0);
    v[10] = encode(view.electrical_power, 1, 0);
    v[11] = encode(view.thermal_power, 1, 0);
    v[12] = encode(f[PANEL_HM_WATER_PRESSURE], 100, 0);
    v[13] = encode(f[PANEL_HM_DEFROST], 1, 0);
    v[14] = encode(f[PANEL_HM_VALVE], 1, 0);
    v[15] = encode(f[PANEL_HM_HEATING_MODE], 1, 0);
    // Keep existing records and the 40-byte layout. With bit 15 set,
    // bits 12-13 hold the mode (2 = unknown), bits 0-11 hold COP × 100.
    // Plain mode values and UINT16_MAX carry no validated COP.
    if (view.cop_known) {
        unsigned mode = v[15] == UINT16_MAX ? 2 : v[15];
        v[15] = 0x8000u | (mode << 12) | (unsigned)lroundf(view.cop * 100);
    }
    for (unsigned i = 0; i < 16; ++i) {
        if (v[i] == UINT16_MAX) continue;
        pack_panel_values(v, &view, now);
        row->crc = checksum(row);
        return true;
    }
    return false;
}

// Reuse the history format without touching flash or waiting for UTC.
esp_err_t panel_live_get(httpd_req_t *req)
{
    record_t row = {0};
    bool available = sample(&row, panel_now_ms());
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)&row, available ? sizeof(row) : 0);
}

void panel_history_init(void)
{
    storage = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "storage");
    unsigned count = storage ? storage->size / SECTOR : 0;
    sectors = 0;
    cursor = ROWS;
    last_minute = 0;
    if (count < 2 || count > UINT16_MAX) goto unavailable;
    free(physical);
#ifdef ESP_PLATFORM
    physical = heap_caps_malloc(count * sizeof(*physical), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    physical = malloc(count * sizeof(*physical));
#endif
    if (!physical) goto unavailable;
    uint32_t first_minute = UINT32_MAX;
    for (unsigned i = 0; i < count; ++i) {
#ifdef ESP_PLATFORM
        // Let the idle task run even during a full scan of empty flash.
        if (i && i % 128 == 0) vTaskDelay(1);
#endif
        header_t h;
        if (esp_partition_read(storage, i * SECTOR, &h, sizeof(h)) != ESP_OK) goto unavailable;
        if (valid_header(h)) {
            if (h.first < first_minute) {
                oldest = sectors;
                first_minute = h.first;
            }
            if (h.first > last_minute) {
                newest = sectors;
                last_minute = h.first;
            }
        } else {
            // A previous partition may have data beyond an erased header.
            if (!erased(&h, sizeof(h))) continue;
            uint8_t block[1024];
            size_t offset = sizeof(h);
            while (offset < SECTOR) {
                size_t length = SECTOR - offset;
                if (length > sizeof(block)) length = sizeof(block);
                if (esp_partition_read(storage, i * SECTOR + offset, block, length) != ESP_OK)
                    goto unavailable;
                if (!erased(block, length)) break;
                offset += length;
            }
            if (offset != SECTOR) continue;
        }
        physical[sectors++] = i;
    }
    if (sectors < 2) goto unavailable;
    if (sectors < count) ESP_LOGW(TAG, "Skipped %u occupied sectors", count - sectors);
    if (!last_minute) {
        newest = sectors;
        oldest = 0;
        return;
    }
    // Recover the write position without a frequently rewritten index.
    size_t base = base_of(newest) + sizeof(header_t);
    cursor = 0;
    for (unsigned i = 0; i < ROWS; ++i) {
        record_t row;
        if (esp_partition_read(storage, base + i * sizeof(row), &row, sizeof(row)) != ESP_OK) goto unavailable;
        if (erased(&row, sizeof(row))) continue;
        cursor = i + 1; // Never reuse a partially written slot.
        if (row.crc == checksum(&row) && row.minute > last_minute) last_minute = row.minute;
    }
    return;
unavailable:
    free(physical);
    physical = NULL;
    sectors = 0;
    ESP_LOGE(TAG, "History storage unavailable");
}

static bool append(const record_t *row)
{
    unsigned index = newest;
    if (cursor == ROWS) {
        index = index == sectors ? 0 : (index + 1) % sectors;
        header_t h;
        if (!read_header(index, &h)) return false;
        if (!erased(&h, sizeof(h))) {
            // Only recycle sectors belonging to this ring.
            if (index != oldest || !valid_header(h) ||
                esp_partition_erase_range(storage, base_of(index), SECTOR) != ESP_OK) return false;
            oldest = (index + 1) % sectors;
        }
        h = (header_t){magic, row->minute, ~row->minute, UINT32_MAX};
        if (esp_partition_write(storage, base_of(index), &h, sizeof(h)) != ESP_OK) return false;
        newest = index;
        cursor = 0;
    }
    size_t addr = base_of(index) + sizeof(header_t) + cursor++ * sizeof(*row);
    return esp_partition_write(storage, addr, row, sizeof(*row)) == ESP_OK;
}

void panel_history_tick(uint64_t now)
{
    if (sectors < 2) return;
    uint32_t minute = panel_utc_now_ms() / 60000;
    // Use UTC buckets so scheduler jitter cannot accumulate into missing minutes.
    if (!minute || minute <= last_minute) return;
    record_t row = {.minute = minute};
    if (!sample(&row, now)) return;
    last_minute = minute;
    if (!append(&row)) ESP_LOGW(TAG, "Could not store minute %lu", (unsigned long)minute);
}

esp_err_t panel_history_get(httpd_req_t *req)
{
    char query[80], extra;
    unsigned start, end;
    uint32_t now = panel_utc_now_ms() / 60000;
    if (sectors < 2 || (!now && newest == sectors)) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "Waiting for clock or storage");
    }
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
        sscanf(query, "start=%9u&end=%9u%c", &start, &end, &extra) != 2 ||
        !start || start >= end || end - start > MAX_RANGE)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid minute range");
    // Stored UTC minutes are safe to read before the first NTP reply.
    if (now && end > now + 1) end = now + 1;
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    char capacity[16];
    snprintf(capacity, sizeof(capacity), "%u", sectors * ROWS);
    httpd_resp_set_hdr(req, "X-History-Capacity", capacity);
    const unsigned tail = newest;
    if (tail == sectors) {
        httpd_resp_set_hdr(req, "X-History-Start", "0");
        return httpd_resp_send_chunk(req, NULL, 0);
    }
    const unsigned first = oldest;
    header_t h;
    if (!read_header(first, &h) || !valid_header(h)) return ESP_FAIL;
    char first_time[16];
    snprintf(first_time, sizeof(first_time), "%lu", (unsigned long)h.first);
    httpd_resp_set_hdr(req, "X-History-Start", first_time);

    // Search sector start times in chronological order across the wrap.
    unsigned low = 0, high = (tail + sectors - first) % sectors;
    while (low < high) {
        unsigned mid = (low + high + 1) / 2;
        if (!read_header((first + mid) % sectors, &h)) return ESP_FAIL;
        if (valid_header(h) && h.first <= start) low = mid;
        else high = mid - 1;
    }
    record_t rows[ROWS];
    for (unsigned i = (first + low) % sectors; ; i = (i + 1) % sectors) {
        if (!read_header(i, &h)) return ESP_FAIL;
        if (valid_header(h)) {
            if (h.first >= end) break;
            if (esp_partition_read(storage, base_of(i) + sizeof(h), rows, sizeof(rows)) != ESP_OK)
                return ESP_FAIL;
            unsigned used = 0;
            for (unsigned j = 0; j < ROWS; ++j)
                if (rows[j].minute >= start && rows[j].minute < end && rows[j].crc == checksum(&rows[j]))
                    rows[used++] = rows[j];
            if (used && httpd_resp_send_chunk(req, (const char *)rows, used * sizeof(*rows)) != ESP_OK)
                return ESP_FAIL;
        }
        if (i == tail) break;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}
