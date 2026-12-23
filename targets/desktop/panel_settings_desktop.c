#define _POSIX_C_SOURCE 200809L
#include "panel_settings_platform.h"
#include "panel_schedule.h"
#include "panel_time.h"
#include <curl/curl.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <dns_sd.h>
#include <poll.h>
#include <arpa/inet.h>
#include <strings.h>

typedef struct { bool found; char address[INET_ADDRSTRLEN]; } mdns_answer_t;
static void mdns_address(DNSServiceRef service, DNSServiceFlags flags, uint32_t interface,
                         DNSServiceErrorType error, const char *name,
                         const struct sockaddr *address, uint32_t ttl, void *argument)
{
    (void)service; (void)interface; (void)name; (void)ttl;
    mdns_answer_t *answer = argument;
    if (error || !(flags & kDNSServiceFlagsAdd) || !address || address->sa_family != AF_INET) return;
    answer->found = inet_ntop(AF_INET, &((const struct sockaddr_in *)address)->sin_addr,
                             answer->address, sizeof(answer->address)) != NULL;
}

/* System curl/getaddrinfo can time out on .local even while Bonjour resolves
 * it. Use the native API and curl's address override, keeping the Host header. */
static struct curl_slist *resolve_mdns(const char *authority)
{
    char host[128];
    snprintf(host, sizeof(host), "%s", authority);
    char *port = strchr(host, ':');
    if (port) *port++ = 0;
    size_t length = strlen(host);
    if (length < 7 || strcasecmp(host + length - 6, ".local")) return NULL;
    DNSServiceRef service;
    mdns_answer_t answer = {0};
    if (DNSServiceGetAddrInfo(&service, 0, 0, kDNSServiceProtocol_IPv4,
                              host, mdns_address, &answer) != kDNSServiceErr_NoError) return NULL;
    uint64_t deadline = panel_now_ms() + 2000;
    struct pollfd descriptor = {.fd = DNSServiceRefSockFD(service), .events = POLLIN};
    while (!answer.found && !panel_settings_cancelled() && panel_now_ms() < deadline) {
        int ready = poll(&descriptor, 1, 50);
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0) break;
        if (ready && DNSServiceProcessResult(service) != kDNSServiceErr_NoError) break;
    }
    DNSServiceRefDeallocate(service);
    if (!answer.found) return NULL;
    char entry[180];
    snprintf(entry, sizeof(entry), "%s:%s:%s", host, port ? port : "80", answer.address);
    return curl_slist_append(NULL, entry);
}
#endif

static bool settings_path(char *path, size_t capacity)
{
    const char *override = getenv("HEISHA_SETTINGS_FILE");
    int count;
    if (override && *override) count = snprintf(path, capacity, "%s", override);
    else {
        const char *home = getenv("HOME");
#ifdef __APPLE__
        if (!home || !*home) return false;
        count = snprintf(path, capacity, "%s/Library/Application Support/Heisha Panel/settings.conf", home);
#else
        const char *xdg = getenv("XDG_CONFIG_HOME");
        if (xdg && *xdg == '/') count = snprintf(path, capacity, "%s/heisha-panel/settings.conf", xdg);
        else {
            if (!home || !*home) return false;
            count = snprintf(path, capacity, "%s/.config/heisha-panel/settings.conf", home);
        }
#endif
    }
    return count > 0 && (size_t)count < capacity;
}

static bool storage_load(char *host, size_t capacity, const char *key, const char *suffix)
{
    host[0] = 0;
    char path[4096];
    if (!settings_path(path, sizeof(path) - strlen(suffix))) return false;
    strcat(path, suffix);
    FILE *file = fopen(path, "r");
    if (!file) return errno == ENOENT;
    char buffer[1536 + 64]; /* Includes the largest private relay profile and header. */
    size_t length = fread(buffer, 1, sizeof(buffer) - 1, file);
    char header[64];
    snprintf(header, sizeof(header), "heisha-settings-v1\n%s=", key);
    size_t header_length = strlen(header);
    bool ok = !ferror(file) && length < sizeof(buffer) - 1 && length >= header_length &&
              !memchr(buffer, 0, length) && !memcmp(buffer, header, header_length);
    fclose(file);
    if (ok) {
        buffer[length] = 0;
        if (length && buffer[length - 1] == '\n') buffer[--length] = 0;
        if (length && buffer[length - 1] == '\r') buffer[--length] = 0;
        const char *saved = buffer + header_length;
        size_t host_length = length - (header_length);
        ok = host_length < capacity && !strchr(saved, '\r') && !strchr(saved, '\n');
        if (ok) memcpy(host, saved, host_length + 1);
    }
    return ok;
}

static bool storage_save(const char *host, const char *key, const char *suffix)
{
    char path[4096], temporary[4120], directory[4096];
    if (!settings_path(path, sizeof(path) - strlen(suffix))) return false;
    strcat(path, suffix);
    strcpy(directory, path);
    char *slash = strrchr(directory, '/');
    if (slash && slash != directory) {
        *slash = 0;
        for (char *p = directory + 1; ; ++p) {
            if (*p != '/' && *p) continue;
            char saved = *p; *p = 0;
            if (mkdir(directory, 0700) != 0 && errno != EEXIST) return false;
            *p = saved;
            if (!saved) break;
        }
    }
    snprintf(temporary, sizeof(temporary), "%s.XXXXXX", path);
    int descriptor = mkstemp(temporary);
    if (descriptor < 0) return false;
    FILE *file = fdopen(descriptor, "w");
    if (!file) { close(descriptor); unlink(temporary); return false; }
    bool ok = fprintf(file, "heisha-settings-v1\n%s=%s\n", key, host) > 0;
    if (fflush(file) != 0 || fsync(descriptor) != 0) ok = false;
    if (fclose(file) != 0) ok = false;
    if (ok && rename(temporary, path) != 0) ok = false;
    if (!ok) unlink(temporary);
    return ok;
}

bool panel_settings_storage_load(char *host, size_t capacity) { return storage_load(host, capacity, "heishamon", ""); }
bool panel_settings_storage_save(const char *host) { return storage_save(host, "heishamon", ""); }
bool panel_settings_ble_load(char *value, size_t capacity) { return storage_load(value, capacity, "ble_share", ".ble"); }
bool panel_settings_ble_save(const char *value) { return storage_save(value, "ble_share", ".ble"); }
bool panel_settings_room_load(char *topic, size_t capacity) { return storage_load(topic, capacity, "room_sensor", ".room"); }
bool panel_settings_room_save(const char *topic) { return storage_save(topic, "room_sensor", ".room"); }

bool panel_settings_target_load(char *value, size_t capacity) { return storage_load(value, capacity, "room_target", ".target"); }
bool panel_settings_target_save(const char *value) { return storage_save(value, "room_target", ".target"); }

bool panel_settings_listen_load(char *topic, size_t capacity) { return storage_load(topic, capacity, "target_topic", ".listen"); }
bool panel_settings_listen_save(const char *topic) { return storage_save(topic, "target_topic", ".listen"); }
bool panel_settings_mqtt_load(char *value, size_t capacity) { return storage_load(value, capacity, "mqtt", ".mqtt"); }
bool panel_settings_mqtt_save(const char *value) { return storage_save(value, "mqtt", ".mqtt"); }

bool panel_settings_dhw_load(char *value, size_t capacity) { return storage_load(value, capacity, "dhw_delay", ".dhw"); }
bool panel_settings_dhw_save(const char *value) { return storage_save(value, "dhw_delay", ".dhw"); }

bool panel_settings_tank_load(char *value, size_t capacity) { return storage_load(value, capacity, "tank_target", ".tank"); }
bool panel_settings_tank_save(const char *value) { return storage_save(value, "tank_target", ".tank"); }

bool panel_settings_powerful_load(char *value, size_t capacity) { return storage_load(value, capacity, "powerful_delta", ".boost"); }
bool panel_settings_powerful_save(const char *value) { return storage_save(value, "powerful_delta", ".boost"); }

bool panel_settings_powerful_stop_load(char *value, size_t capacity) { return storage_load(value, capacity, "powerful_stop", ".stop"); }
bool panel_settings_powerful_stop_save(const char *value) { return storage_save(value, "powerful_stop", ".stop"); }
bool panel_settings_cv_step_load(bool up, char *value, size_t capacity)
{
    return storage_load(value, capacity, up ? "cv_up_minutes" : "cv_down_minutes", up ? ".cvupminutes" : ".cvdownminutes");
}
bool panel_settings_cv_step_save(bool up, const char *value)
{
    return storage_save(value, up ? "cv_up_minutes" : "cv_down_minutes", up ? ".cvupminutes" : ".cvdownminutes");
}

bool panel_settings_powerful_start_on_load(char *value, size_t capacity) { return storage_load(value, capacity, "pwr_start_on", ".pstart"); }
bool panel_settings_powerful_start_on_save(const char *value) { return storage_save(value, "pwr_start_on", ".pstart"); }

bool panel_settings_powerful_stop_on_load(char *value, size_t capacity) { return storage_load(value, capacity, "pwr_stop_on", ".pstop"); }
bool panel_settings_powerful_stop_on_save(const char *value) { return storage_save(value, "pwr_stop_on", ".pstop"); }

bool panel_settings_schedule_load(char *value, size_t capacity) { return storage_load(value, capacity, "schedule", ".schedule"); }
bool panel_settings_schedule_save(const char *value) { return storage_save(value, "schedule", ".schedule"); }
bool panel_settings_schedule_slot_load(char *value, size_t capacity) { return storage_load(value, capacity, "schedule_slot", ".schedule-slot"); }
bool panel_settings_schedule_slot_save(const char *value) { return storage_save(value, "schedule_slot", ".schedule-slot"); }
bool panel_settings_tank_schedule_load(char *value, size_t capacity) { return storage_load(value, capacity, "tank_schedule", ".tank-schedule"); }
bool panel_settings_tank_schedule_save(const char *value) { return storage_save(value, "tank_schedule", ".tank-schedule"); }
bool panel_settings_tank_slot_load(char *value, size_t capacity) { return storage_load(value, capacity, "tank_slot", ".tank-slot"); }
bool panel_settings_tank_slot_save(const char *value) { return storage_save(value, "tank_slot", ".tank-slot"); }
bool panel_settings_curve_auto_load(char *value, size_t capacity) { return storage_load(value, capacity, "curve_auto", ".curve"); }
bool panel_settings_curve_auto_save(const char *value) { return storage_save(value, "curve_auto", ".curve"); }



bool panel_settings_network_ready(void) { return true; }

typedef struct { char *body; size_t length, capacity; } response_t;
static size_t receive_body(char *data, size_t size, size_t count, void *argument)
{
    response_t *response = argument;
    if (size && count > (response->capacity - response->length - 1) / size) return 0;
    size_t bytes = size * count;
    if (memchr(data, 0, bytes)) return 0;
    memcpy(response->body + response->length, data, bytes);
    response->length += bytes;
    response->body[response->length] = 0;
    return bytes;
}
static int progress(void *argument, curl_off_t total, curl_off_t now, curl_off_t upload, curl_off_t sent)
{
    (void)argument; (void)total; (void)now; (void)upload; (void)sent;
    return panel_settings_cancelled();
}
static pthread_once_t curl_once = PTHREAD_ONCE_INIT;
static CURLcode curl_status;
static void initialize_curl(void) { curl_status = curl_global_init(CURL_GLOBAL_DEFAULT); }

int panel_settings_http_get(const char *host, const char *path, char *body, size_t capacity)
{
    pthread_once(&curl_once, initialize_curl);
    if (curl_status != CURLE_OK || !capacity) return 0;
    CURL *client = curl_easy_init();
    if (!client) return 0;
    char url[256];
    snprintf(url, sizeof(url), "http://%s%s", host, path);
    body[0] = 0;
    response_t response = {.body = body, .capacity = capacity};
#ifdef __APPLE__
    struct curl_slist *resolution = resolve_mdns(host);
    if (resolution) curl_easy_setopt(client, CURLOPT_RESOLVE, resolution);
#endif
    curl_easy_setopt(client, CURLOPT_URL, url);
    curl_easy_setopt(client, CURLOPT_NOPROXY, "*");
    curl_easy_setopt(client, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(client, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(client, CURLOPT_CONNECTTIMEOUT_MS, 3000L);
    curl_easy_setopt(client, CURLOPT_TIMEOUT_MS, 4000L);
    curl_easy_setopt(client, CURLOPT_WRITEFUNCTION, receive_body);
    curl_easy_setopt(client, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(client, CURLOPT_XFERINFOFUNCTION, progress);
    curl_easy_setopt(client, CURLOPT_NOPROGRESS, 0L);
    CURLcode result = panel_settings_cancelled() ? CURLE_ABORTED_BY_CALLBACK : curl_easy_perform(client);
    long status = 0;
    if (result == CURLE_OK) curl_easy_getinfo(client, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(client);
#ifdef __APPLE__
    curl_slist_free_all(resolution);
#endif
    return (int)status;
}

/* Private remote access identities are local-only and never MQTT preferences. */
bool panel_settings_relay_load(char *value, size_t capacity) { return storage_load(value, capacity, "relay", ".remote"); }
bool panel_settings_relay_save(const char *value) { return storage_save(value, "relay", ".remote"); }
