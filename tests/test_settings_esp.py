#!/usr/bin/env python3
"""Exercise the firmware NVS reader with malformed stored bytes using host stubs."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HEADERS = {
    "esp_err.h": "#pragma once\ntypedef int esp_err_t;\n#define ESP_OK 0\n#define ESP_ERR_NVS_NOT_FOUND 1\n",
    "nvs.h": r"""
#pragma once
#include <stddef.h>
#include "esp_err.h"
typedef int nvs_handle_t;
#define NVS_READONLY 0
#define NVS_READWRITE 1
int nvs_open(const char *, int, nvs_handle_t *);
int nvs_get_str(nvs_handle_t, const char *, char *, size_t *);
void nvs_close(nvs_handle_t);
int nvs_set_str(nvs_handle_t, const char *, const char *);
int nvs_commit(nvs_handle_t);
int nvs_find_key(nvs_handle_t, const char *, int *);
int nvs_erase_key(nvs_handle_t, const char *);
""",
    "nvs_flash.h": "#include \"esp_err.h\"\nint nvs_flash_init(void);\n",
    "esp_http_client.h": r"""
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
typedef void *esp_http_client_handle_t;
typedef struct {
    const char *url;
    int timeout_ms;
    bool disable_auto_redirect;
    int max_redirection_count;
} esp_http_client_config_t;
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *);
int esp_http_client_open(esp_http_client_handle_t, int);
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t);
int esp_http_client_read(esp_http_client_handle_t, char *, int);
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t);
int esp_http_client_get_status_code(esp_http_client_handle_t);
int esp_http_client_close(esp_http_client_handle_t);
int esp_http_client_cleanup(esp_http_client_handle_t);
""",
}
HARNESS = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "panel_settings_platform.h"
#include "nvs.h"
static const char *stored;
static size_t stored_length;
static int missing, closed, missing_namespace;
int nvs_flash_init(void) { return ESP_OK; }
int nvs_open(const char *name, int mode, nvs_handle_t *handle)
{
    assert(!strcmp(name, "panel_settings"));
    *handle = mode;
    return missing_namespace ? ESP_ERR_NVS_NOT_FOUND : ESP_OK;
}
void nvs_close(nvs_handle_t handle) { (void)handle; ++closed; }
int nvs_get_str(nvs_handle_t handle, const char *key, char *out, size_t *length)
{
    (void)handle; (void)key;
    if (missing) return ESP_ERR_NVS_NOT_FOUND;
    if (*length < stored_length) { *length = stored_length; return 2; }
    memcpy(out, stored, stored_length);
    *length = stored_length;
    return ESP_OK;
}
static unsigned present, commits, fail_commit, fail_erase;
static unsigned bit(const char *key)
{
    const char *allowed[] = {"curve_offsets", "cv_margin", "flow_min", "cv_offsets",
                             "cv_max", "cv_step_up", "cv_step_down"};
    for (unsigned i = 0; i < 7; ++i)
        if (!strcmp(key, allowed[i])) return 1u << i;
    assert(0 && "Unexpected NVS key");
    return 0;
}
int nvs_find_key(nvs_handle_t h, const char *key, int *type)
{
    assert(h == NVS_READONLY && !type);
    return present & bit(key) ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}
int nvs_erase_key(nvs_handle_t h, const char *key)
{
    assert(h == NVS_READWRITE);
    if (fail_erase) return 2;
    if (!(present & bit(key))) return ESP_ERR_NVS_NOT_FOUND;
    present &= ~bit(key);
    return ESP_OK;
}
int nvs_commit(nvs_handle_t h)
{
    assert(h == NVS_READWRITE);
    ++commits;
    return fail_commit ? 2 : ESP_OK;
}
static void check(const char *bytes, size_t length, bool valid)
{
    char host[128]; memset(host, 'x', sizeof(host));
    stored = bytes; stored_length = length;
    int before = closed;
    assert(panel_settings_storage_load(host, sizeof(host)) == valid);
    assert(closed == before + 1);
    if (!valid || missing) assert(host[0] == 0);
    else assert(!strcmp(host, bytes));
}
int main(void)
{
    check("heishamon.local", sizeof("heishamon.local"), true);
    check("", 1, true);
    check("host\0extra", sizeof("host\0extra"), false);
    check("host\nextra", sizeof("host\nextra"), false);
    check("host\n", sizeof("host\n"), false);
    check("host\r", sizeof("host\r"), false);
    check("host", 4, false); /* Missing terminator. */
    check("", 0, false);
    char oversized[256]; memset(oversized, 'x', sizeof(oversized));
    check(oversized, sizeof(oversized), false);
    missing = 1; check("", 0, true);
    missing_namespace = 1;
    assert(panel_settings_cleanup_nvs() == 0 && !commits);
    missing_namespace = 0;
    present = 127;
    assert(panel_settings_cleanup_nvs() == 7 && !present && commits == 1);
    assert(panel_settings_cleanup_nvs() == 0 && commits == 1);
    present = 65;
    assert(panel_settings_cleanup_nvs() == 2 && !present && commits == 2);
    present = fail_erase = 1;
    assert(panel_settings_cleanup_nvs() == -1 && commits == 2);
    fail_erase = 0;
    fail_commit = 1;
    assert(panel_settings_cleanup_nvs() == -1 && commits == 3);
    puts("Selective NVS cleanup passed.");
    puts("Firmware NVS validation passed: valid, missing, NUL, newline, truncated and oversized values.");
}
"""
with tempfile.TemporaryDirectory(prefix="heisha-nvs-test-") as temporary:
    directory = Path(temporary)
    for name, content in HEADERS.items():
        (directory / name).write_text(content)
    source = directory / "test.c"
    source.write_text(HARNESS)
    binary = directory / "test_nvs"
    # Unused HTTP functions are discarded; this compiles the actual NVS adapter.
    discard = "-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections"
    subprocess.run([
        *shlex.split(os.environ.get("HOST_CC", "cc")),
        "-D_POSIX_C_SOURCE=200809L", "-std=c11", "-Wall", "-Wextra", "-Werror",
        "-ffunction-sections", "-fdata-sections", discard,
        "-I", str(directory), "-I", str(ROOT / "main"),
        str(ROOT / "main/panel_settings_esp.c"), str(source), "-o", str(binary),
    ], check=True)
    subprocess.run([str(binary)], check=True, timeout=5)
