#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum { PANEL_PLAN_CV, PANEL_PLAN_TANK, PANEL_PLAN_COUNT } panel_schedule_kind_t;

#define PANEL_SCHEDULE_LIMIT 8
// One enable flag followed by seven |HHMMtttgPQH... days, Monday first. Use - for independent slots.
#define PANEL_SCHEDULE_SIZE (2 + 7 * (1 + PANEL_SCHEDULE_LIMIT * 11))
#define PANEL_SCHEDULE_EMPTY "0|||||||"

// One decimal digit stored in four bits per option. Zero leaves the current setting alone.
// CV: Powerful, Quiet, heating control. TANK uses the last digit for Force DHW.
typedef enum { PLAN_BOOST = 8, PLAN_QUIET = 4, PLAN_HEATING = 0, PLAN_FORCE = 0 } panel_option_t;
enum { PLAN_KEEP, PLAN_OFF, PLAN_ON };
static inline int panel_option(uint16_t options, panel_option_t field)
{
    return (options >> field) & 15;
}
static inline uint16_t panel_with_option(uint16_t options, panel_option_t field, unsigned value)
{
    return (options & ~(15u << field)) | (value << field);
}
static inline bool panel_options_valid(panel_schedule_kind_t kind, uint16_t options)
{
    if (kind == PANEL_PLAN_TANK) return options == PLAN_KEEP || options == PLAN_ON;
    int boost = panel_option(options, PLAN_BOOST), quiet = panel_option(options, PLAN_QUIET);
    return kind == PANEL_PLAN_CV && boost <= 4 && quiet <= 4 && !(boost > PLAN_OFF && quiet > PLAN_OFF) &&
           panel_option(options, PLAN_HEATING) <= 2 && options < 0x1000;
}

typedef struct {
    uint16_t minute, tenths; // Zero tenths leaves the target unchanged.
    uint16_t group, options; // Group zero marks an independent entry.
} panel_schedule_slot_t;

typedef struct {
    unsigned count;
    panel_schedule_slot_t slots[PANEL_SCHEDULE_LIMIT];
} panel_schedule_day_t;

typedef struct {
    bool enabled;
    panel_schedule_day_t days[7];
} panel_schedule_t;

typedef struct {
    int day, index, delta;  // Signed minutes relative to the supplied local time.
    panel_schedule_slot_t slot;
} panel_schedule_event_t;

void panel_schedule_copy_day(panel_schedule_t *week, int source, unsigned destinations);
unsigned panel_schedule_group_days(const panel_schedule_t *week, unsigned group);
// Return the conflicting day, -1 on success or -2 for an invalid index.
// A NULL replacement deletes one existing slot.
int panel_schedule_edit(panel_schedule_t *week, int day, int index,
                        const panel_schedule_slot_t *replacement, bool all);
bool panel_schedule_target_valid(panel_schedule_kind_t kind, int tenths);
bool panel_schedule_decode(panel_schedule_kind_t kind, const char *text, panel_schedule_t *week);
bool panel_schedule_encode(panel_schedule_kind_t kind, const panel_schedule_t *week, char text[PANEL_SCHEDULE_SIZE]);
bool panel_schedule_equal(const panel_schedule_t *a, const panel_schedule_t *b);
// Local civil minutes from Monday 1970-01-05. Zero means no synchronized clock.
int panel_schedule_now(void);
bool panel_schedule_find(const panel_schedule_t *week, int now, bool next, panel_schedule_event_t *event);
void panel_settings_schedule(panel_schedule_kind_t kind, panel_schedule_t *week);
bool panel_settings_save_schedule(panel_schedule_kind_t kind, const panel_schedule_t *week);
