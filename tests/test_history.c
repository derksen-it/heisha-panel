#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "panel_heishamon.h"
#include "panel_time.h"

typedef int esp_err_t;
typedef struct { size_t size; } esp_partition_t;
typedef struct { char query[80]; unsigned count; } httpd_req_t;
enum { ESP_OK, ESP_FAIL, ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS,
       HTTPD_400_BAD_REQUEST = 400 };
#define ESP_LOGE(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) ((void)(tag))
#define httpd_resp_set_type(...) ((void)0)
#define httpd_resp_set_hdr(req,key,value) ((void)(value))
#define httpd_resp_set_status(...) ((void)0)
#define httpd_resp_sendstr(...) 503
#define httpd_resp_send_err(req, code, msg) (code)
#define httpd_req_get_url_query_str(req, dst, size) (strcpy(dst, (req)->query), ESP_OK)
static uint8_t flash[0xfe0000];
static esp_partition_t partition = {sizeof(flash)};
static unsigned erases, writes, utc;
static bool online = true;
static bool valid_cop;
static int heating_mode = -1;
static int sensor;
static panel_hm_reading_t controller, request = {true, -5, 0};
#define panel_utc_now_ms() ((uint64_t)utc * 60000)
#define esp_partition_find_first(...) (&partition)
static int esp_partition_read(const esp_partition_t *p, size_t addr, void *data, size_t len)
{
    assert(addr + len <= p->size);
    memcpy(data, flash + addr, len);
    return ESP_OK;
}
static int esp_partition_write(const esp_partition_t *p, size_t addr, const void *data, size_t len)
{
    assert(addr + len <= p->size);
    for (size_t i = 0; i < len; ++i) assert(flash[addr + i] == 255);
    memcpy(flash + addr, data, len);
    ++writes;
    return ESP_OK;
}
static int esp_partition_erase_range(const esp_partition_t *p, size_t addr, size_t len)
{
    assert(addr + len <= p->size && !(addr % 4096) && len == 4096);
    memset(flash + addr, 255, len);
    ++erases;
    return ESP_OK;
}
static uint32_t esp_rom_crc32_le(uint32_t sum, const uint8_t *p, size_t n)
{
    while (n--) sum = 31 * sum + *p++;
    return sum;
}
static panel_room_history_t room;
void panel_room_history_snapshot(uint64_t ms, panel_room_history_t *out) { (void)ms; *out = room; }
static panel_tank_goal_t target = {.known = true, .value = 55};
void panel_tank_goal_snapshot(panel_tank_goal_t *goal) { *goal = target; }
void panel_heishamon_snapshot(uint64_t ms, panel_hm_snapshot_t *s)
{
    *s = (panel_hm_snapshot_t){.status = online ? PANEL_HM_LIVE : PANEL_HM_OFFLINE};
    s->fields[PANEL_HM_FLOW_TEMP] = (panel_hm_reading_t){true, 32.25, ms};
    s->fields[PANEL_HM_ZONE_REQUEST] = request;
    s->fields[PANEL_HM_CONTROLLER_TEMP] = controller;
    s->fields[PANEL_HM_ZONE_SENSOR] = (panel_hm_reading_t){true, sensor, ms};
    s->fields[PANEL_HM_PUMP_SPEED] = (panel_hm_reading_t){true, 1950, ms};
    s->fields[PANEL_HM_TANK_TARGET] = (panel_hm_reading_t){true, 40, ms};
    s->cop_known = valid_cop;
    s->cop = 3.456f;
    s->fields[PANEL_HM_HEATING_MODE] = (panel_hm_reading_t){heating_mode >= 0, heating_mode, ms};
    s->electrical_power = (panel_hm_reading_t){true, 60000, ms};
}
static int httpd_resp_send_chunk(httpd_req_t *, const char *, size_t);
static int httpd_resp_send(httpd_req_t *req, const char *data, size_t size)
{
    assert(size == 0 || size == 40);
    if (size) assert(!memcmp(data, (uint8_t[4]){0}, 4));
    req->count = size;
    return ESP_OK;
}
#include "panel_history.c"

static int httpd_resp_send_chunk(httpd_req_t *req, const char *data, size_t len)
{
    assert(len % sizeof(record_t) == 0);
    const record_t *records = (const record_t *)data;
    for (size_t i = 0; i < len / sizeof(record_t); ++i) {
        const uint16_t *v = records[i].values;
        assert(v[0] == 13225 && v[1] == UINT16_MAX && v[5] == 9500 && v[8] == 1950 && v[10] == 60000);
        ++req->count;
    }
    return ESP_OK;
}
static unsigned read_range(unsigned a, unsigned b)
{
    httpd_req_t req = {0};
    snprintf(req.query, sizeof(req.query), "start=%u&end=%u", a, b);
    assert(panel_history_get(&req) == ESP_OK);
    return req.count;
}
static void check_size(size_t size)
{
    partition.size = size;
    writes = erases = utc = 0;
    memset(flash, 255, sizeof(flash));
    panel_history_init();
    httpd_req_t bad = {.query="start=20&end=19"};
    assert(panel_history_get(&bad) == 503);
    panel_history_tick(1000);
    assert(!writes);
    unsigned first = 30000000;
    utc = first;
    assert(panel_history_get(&bad) == 400);
    assert(sectors * SECTOR == size);
    online = false;
    panel_history_tick(2000);
    assert(!writes);
    online = true;
    for (unsigned i = 0; i < sectors * ROWS; ++i) {
        utc = first+i;
        panel_history_tick(3000 + i * 60000ULL);
        panel_history_tick(4000 + i * 60000ULL);
    }
    assert(!erases && writes == sectors * (ROWS + 1));
    unsigned last = utc;
    utc = 0;
    panel_history_init();
    panel_history_tick(0);
    assert(writes == sectors * (ROWS + 1));
    assert(read_range(first+85, first+185) == 100);
    utc = last;
    assert(read_range(first, first+31*1440) == 31*1440);
    unsigned before = writes;
    panel_history_init(); // Reboot during the same minute.
    panel_history_tick(0);
    assert(writes == before);
    ++utc;
    panel_history_tick(60000);
    assert(erases == 1 && read_range(first, first+ROWS+1) == 1);
    assert(read_range(utc-1, utc+1) == 2);
    flash[sizeof(header_t) + 5] ^= 1;
    assert(read_range(utc-1, utc+1) == 1);
    utc += 2000000; // Offline time does not consume any slots.
    panel_history_tick(120000);
    assert(erases == 1 && read_range(utc, utc+1) == 1);
    panel_history_init();
    assert(read_range(first+ROWS, first+2*ROWS) == ROWS);
    assert(read_range(utc, utc+1) == 1);
}
// A power cut after recycling a sector can leave a blank hole in a full ring.
static void interrupted_wrap(void)
{
    partition.size = 5 * SECTOR;
    memset(flash, 255, partition.size);
    panel_history_init();
    const unsigned start = 30000000;
    for (unsigned i = 0; i < 7 * ROWS; ++i) {
        utc = start + i;
        panel_history_tick(1000);
    }
    assert(read_range(start, utc + 1) == 5 * ROWS);
    assert(esp_partition_erase_range(&partition, 2 * SECTOR, SECTOR) == ESP_OK);
    panel_history_init();
    assert(read_range(start, utc + 1) == 4 * ROWS);
    ++utc;
    panel_history_tick(1000);
    assert(read_range(start, utc + 1) == 4 * ROWS + 1);
}

int main(void)
{
    httpd_req_t live = {0};
    assert(!utc && panel_live_get(&live) == ESP_OK && live.count == 40);
    online = false;
    assert(panel_live_get(&live) == ESP_OK && !live.count && !writes && !erases);
    online = true;
    record_t row = {.minute = 30000000};
    controller = (panel_hm_reading_t){true, 21.3f, 0};
    assert(sample(&row, 1000) && row.values[5] == 9500);
    sensor = 2;
    request.value = 23;
    assert(sample(&row, 1000) && row.values[5] == (0x8000 | (23 << 10) | 413));
    request.known = false;
    assert(sample(&row, 1000) && row.values[5] == (0x8000 | (31 << 10) | 413));
    controller.known = false;
    assert(sample(&row, 1000) && row.values[5] == UINT16_MAX);
    request = (panel_hm_reading_t){true, 15, 0};
    assert(sample(&row, 1000) && row.values[5] == 11500);
    sensor = 0;
    request.value = -5;
    target.value = 52;
    assert(sample(&row, 1000) && row.values[3] == 0xffcc);
    target.value = 48;
    assert(sample(&row, 2000) && row.values[3] == 0xffc8);
    target.known = false;
    assert(sample(&row, 3000) && (row.values[3] & 63) + 40 == PANEL_TANK_TARGET_DEFAULT);
    assert(row.values[9] == 0xffff && row.values[12] == 0xf3ff);
    assert(row.values[13] == 0xffff && row.values[14] == 0xffff);
    room = (panel_room_history_t){
        .temperature = {true, 19.25f, 0}, .target = {true, 20.5f, 0},
        .local_meter = true, .meter = {192, 46, 88, -63}, .curve_auto = true,
    };
    assert(sample(&row, 4000));
    assert(row.values[3] == (0x8000 | (205 << 6) | 15));
    assert(row.values[9] == (65 << 8 | 255) && row.values[12] == 0xf7ff);
    assert(row.values[13] == (3 << 14 | 6925) && row.values[14] == (3 << 14 | 88 << 7 | 46));
    room.meter.battery = PANEL_BATTERY_UNKNOWN;
    assert(sample(&row, 5000) && row.values[14] == (3 << 14 | 127 << 7 | 46));
    for (heating_mode = -1; heating_mode <= 1; ++heating_mode) {
        valid_cop = false;
        assert(sample(&row, 1000));
        assert(row.values[15] == (heating_mode < 0 ? UINT16_MAX : heating_mode));
        valid_cop = true;
        assert(sample(&row, 1000));
        assert(row.values[15] == (0x8000 | ((heating_mode < 0 ? 2 : heating_mode) << 12) | 346));
    }
    heating_mode = -1;
    valid_cop = false;
    check_size(0x5e0000);
    check_size(0xfe0000);
    interrupted_wrap();
    memset(flash, 255, sizeof(flash));
    // A blank header does not guarantee that the rest belongs to us.
    flash[SECTOR - 1] = flash[2 * SECTOR] = 0x55;
    partition.size = 4 * SECTOR;
    panel_history_init();
    assert(sectors == 2);
    unsigned first = utc;
    for (unsigned i = 0; i <= 2 * ROWS; ++i) {
        utc = first + i;
        panel_history_tick(1000);
    }
    panel_history_init();
    assert(read_range(first, utc + 1) == ROWS + 1);
    assert(flash[SECTOR - 1] == 0x55 && flash[2 * SECTOR] == 0x55);
    puts("History sampling, restart, wrap, gaps, flash wear and corruption checks passed.");
}
