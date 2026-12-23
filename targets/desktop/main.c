#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <SDL.h>
#include "lvgl.h"
#include "panel_control.h"
#include "panel_gui.h"
#include "panel_heishamon.h"
#include "panel_mqtt_desktop.h"
#include "panel_master.h"
#include "panel_settings.h"
#include "relay/panel_relay.h"
#include "panel_remote.h"

static volatile sig_atomic_t stop_requested;

static void request_stop(int signal_number)
{
    (void)signal_number;
    stop_requested = 1;
}

int main(int argc, char **argv)
{
    int size = 720;
    const char *prefix = PANEL_HEISHAMON_DEFAULT_PREFIX;
    uint64_t stale_ms = PANEL_HEISHAMON_DEFAULT_STALE_MS;
    unsigned long duration_ms = 0;
    const char *step_up = NULL, *step_down = NULL;
    bool offset_pending = false;
    int offset = 0;
    const char *screenshot = NULL;
    for(int i = 1; i < argc; ++i) {
        if(strcmp(argv[i], "--p4") == 0) size = 720;
        else if(strcmp(argv[i], "--s3") == 0) size = 480;
        else if (!strcmp(argv[i], "--no-master")) panel_master_require_solo();
        else if (!strcmp(argv[i], "--offset-up-minutes") || !strcmp(argv[i], "--offset-down-minutes")) {
            const char *option = argv[i];
            const char **step = !strcmp(option, "--offset-up-minutes") ? &step_up : &step_down;
            if (*step || i + 1 >= argc || !panel_settings_cv_step_valid(argv[i + 1])) {
                fprintf(stderr, "Specify %s once with a whole number of minutes from 1 to %d\n",
                        option, PANEL_CV_STEP_MAX_MINUTES);
                return EXIT_FAILURE;
            }
            *step = argv[++i];
        }
        else if(strcmp(argv[i], "--offset") == 0) {
            const char *arg = i + 1 < argc ? argv[++i] : "";
            const char *digit = arg + (*arg == '-' || *arg == '+');
            if (offset_pending || *digit < '0' || *digit > '5' || digit[1]) {
                fprintf(stderr, "Specify --offset once with an integer from -5 to +5 K\n");
                return EXIT_FAILURE;
            }
            offset = (*digit - '0') * (*arg == '-' ? -1 : 1);
            offset_pending = true;
        }
        else if(strcmp(argv[i], "--prefix") == 0 && i + 1 < argc) prefix = argv[++i];
        else if(strcmp(argv[i], "--stale-seconds") == 0 && i + 1 < argc) {
            char *end;
            unsigned long seconds = strtoul(argv[++i], &end, 10);
            if (*end || seconds < 1 || seconds > 86400) {
                fprintf(stderr, "Expiry must be between 1 and 86400 seconds\n");
                return EXIT_FAILURE;
            }
            stale_ms = (uint64_t)seconds * 1000;
        }
        else if(strcmp(argv[i], "--smoke-test") == 0) duration_ms = 3000;
        else if(strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            screenshot = argv[++i];
            duration_ms = 100;
        }
        else {
            fprintf(stderr, "Usage: %s [--p4|--s3] [--no-master] [--offset K] [--offset-up-minutes N] [--offset-down-minutes N] [--smoke-test] [--screenshot output.bmp] [--prefix topic] [--stale-seconds seconds]\n", argv[0]);
            return EXIT_FAILURE;
        }
    }
    if (!panel_heishamon_configure(prefix, stale_ms)) {
        fprintf(stderr, "Invalid HeishaMon prefix (1-96 bytes; no wildcards or leading/trailing slash)\n");
        return EXIT_FAILURE;
    }
    /* Check video availability before LVGL's SDL driver creates its window. */
    if(SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "Cannot initialize SDL video: %s\n", SDL_GetError());
        return EXIT_FAILURE;
    }
    lv_init();
    lv_display_t *display = lv_sdl_window_create(size, size);
    if(display == NULL || lv_sdl_window_get_renderer(display) == NULL) {
        fprintf(stderr, "Cannot create desktop display: %s\n", SDL_GetError());
        lv_deinit();
        SDL_Quit();
        return EXIT_FAILURE;
    }
    lv_sdl_window_set_title(display, "Heisha Panel - Desktop");
    lv_sdl_window_set_resizeable(display, false);
    lv_sdl_mouse_create();
    lv_group_t *input_group = lv_group_create();
    lv_group_set_default(input_group);
    lv_indev_set_group(lv_sdl_keyboard_create(), input_group);
    panel_settings_init();
    panel_remote_init();
    if ((step_up && !panel_settings_save_cv_step(true, step_up)) ||
        (step_down && !panel_settings_save_cv_step(false, step_down))) {
        fprintf(stderr, "Cannot save automatic offset intervals\n");
        lv_deinit();
        SDL_Quit();
        return EXIT_FAILURE;
    }
    panel_gui_start();
    if (atexit(panel_settings_stop) != 0 || !panel_settings_start()) {
        fprintf(stderr, "Cannot start HeishaMon settings worker\n");
        lv_deinit();
        SDL_Quit();
        return EXIT_FAILURE;
    }
    if (atexit(panel_mqtt_desktop_stop) != 0) {
        fprintf(stderr, "Cannot register MQTT shutdown handler\n");
        lv_deinit();
        SDL_Quit();
        return EXIT_FAILURE;
    }
    if (!panel_remote_start_if_needed()) fprintf(stderr, "Remote worker could not start\n");
    signal(SIGINT, request_stop);
    signal(SIGTERM, request_stop);
    (void)panel_mqtt_desktop_start();
    uint32_t started = SDL_GetTicks();
    uint32_t next_offset_check = 0;
    while(!stop_requested && (duration_ms == 0 || (uint32_t)(SDL_GetTicks() - started) < duration_ms)) {
        if (offset_pending) {
            uint32_t elapsed = SDL_GetTicks() - started;
            if (elapsed >= 30000) {
                fprintf(stderr, "Startup offset %+d K skipped after 30 seconds waiting for MQTT and curve control\n", offset);
                offset_pending = false;
            } else if (elapsed >= next_offset_check) {
                offset_pending = !panel_control_startup_offset(offset);
                next_offset_check = elapsed + 100;
            }
        }
        uint32_t delay = lv_timer_handler();
        SDL_Delay(delay > 10 ? 10 : (delay == 0 ? 1 : delay));
    }
    if(screenshot != NULL) {
        SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat(0, size, size, 32, SDL_PIXELFORMAT_ARGB8888);
        SDL_Renderer *renderer = lv_sdl_window_get_renderer(display);
        if(surface == NULL || SDL_RenderReadPixels(renderer, NULL, SDL_PIXELFORMAT_ARGB8888,
                                                   surface->pixels, surface->pitch) != 0 ||
           SDL_SaveBMP(surface, screenshot) != 0) {
            fprintf(stderr, "Cannot save screenshot: %s\n", SDL_GetError());
            SDL_FreeSurface(surface);
            lv_deinit();
            SDL_Quit();
            return EXIT_FAILURE;
        }
        SDL_FreeSurface(surface);
    }
    lv_deinit();
    SDL_Quit();
    panel_relay_stop();
    panel_settings_stop();
    panel_mqtt_desktop_stop();
    puts("Desktop session completed.");
    return EXIT_SUCCESS;
}
