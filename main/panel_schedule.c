#define _POSIX_C_SOURCE 200809L
#include "panel_schedule.h"
#include "panel_settings.h"
#include "panel_control.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#ifdef ESP_PLATFORM
#include "panel_wifi.h"
#endif

// At most 28 disjoint groups of two or more slots fit in a week.
static const char groups[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZab";
_Static_assert(sizeof(groups) - 1 >= 7 * PANEL_SCHEDULE_LIMIT / 2, "Insufficient copy groups");

static int group_index(const panel_schedule_day_t *day, unsigned group)
{
    for (unsigned i = 0; i < day->count; ++i)
        if (day->slots[i].group == group) return (int)i;
    return -1;
}

unsigned panel_schedule_group_days(const panel_schedule_t *week, unsigned group)
{
    unsigned days = 0;
    if (group) for (int d = 0; d < 7; ++d)
        if (group_index(&week->days[d], group) >= 0) days |= 1u << d;
    return days;
}

// Removing or replacing a day can leave one last member. It is independent again.
static void unlink_singletons(panel_schedule_t *week)
{
    unsigned counts[sizeof(groups)] = {0};
    for (int d = 0; d < 7; ++d)
        for (unsigned i = 0; i < week->days[d].count; ++i)
            ++counts[week->days[d].slots[i].group];
    for (int d = 0; d < 7; ++d) {
        panel_schedule_day_t *day = &week->days[d];
        for (unsigned i = 0; i < day->count; ++i)
            if (counts[day->slots[i].group] == 1) day->slots[i].group = 0;
    }
}

void panel_schedule_copy_day(panel_schedule_t *week, int source, unsigned destinations)
{
    if ((unsigned)source >= 7) return;
    destinations &= 127u & ~(1u << source);
    if (!destinations) return;
    for (int d = 0; d < 7; ++d)
        if (destinations & (1u << d)) week->days[d] = (panel_schedule_day_t){0};
    // Only the source and the new destinations share the copied entries.
    panel_schedule_day_t *day = &week->days[source];
    for (unsigned i = 0; i < day->count; ++i) day->slots[i].group = 0;
    unlink_singletons(week);
    unsigned group = 1;
    for (unsigned i = 0; i < day->count; ++i) {
        while (panel_schedule_group_days(week, group)) ++group;
        day->slots[i].group = group++;
    }
    for (int d = 0; d < 7; ++d)
        if (destinations & (1u << d)) week->days[d] = *day;
}

int panel_schedule_edit(panel_schedule_t *week, int day, int index,
                        const panel_schedule_slot_t *replacement, bool all)
{
    if ((unsigned)day >= 7 || index < -1 || index >= (int)week->days[day].count ||
        (index == -1 && !replacement)) return -2;
    unsigned group = all && replacement && index >= 0 ? week->days[day].slots[index].group : 0;
    unsigned days = group ? panel_schedule_group_days(week, group) : 1u << day;
    // Check every destination before moving any slots.
    if (replacement) for (int d = 0; d < 7; ++d) {
        if (!(days & (1u << d))) continue;
        const panel_schedule_day_t *row = &week->days[d];
        int old = group ? group_index(row, group) : index;
        if (old < 0 && row->count == PANEL_SCHEDULE_LIMIT) return d;
        for (unsigned i = 0; i < row->count; ++i)
            if ((int)i != old && row->slots[i].minute == replacement->minute) return d;
    }
    for (int d = 0; d < 7; ++d) {
        if (!(days & (1u << d))) continue;
        panel_schedule_day_t *row = &week->days[d];
        int old = group ? group_index(row, group) : index;
        if (old >= 0) {
            --row->count;
            memmove(&row->slots[old], &row->slots[old + 1], (row->count - old) * sizeof(row->slots[0]));
            row->slots[row->count] = (panel_schedule_slot_t){0};
        }
        if (replacement) {
            unsigned pos = 0;
            while (pos < row->count && row->slots[pos].minute < replacement->minute) ++pos;
            memmove(&row->slots[pos + 1], &row->slots[pos], (row->count - pos) * sizeof(row->slots[0]));
            row->slots[pos] = *replacement;
            row->slots[pos].group = group;
            ++row->count;
        }
    }
    unlink_singletons(week);
    return -1;
}

static bool valid_groups(const panel_schedule_t *week)
{
    const panel_schedule_slot_t *first[sizeof(groups)] = {0};
    uint32_t single = 0;
    for (int d = 0; d < 7; ++d) {
        const panel_schedule_day_t *day = &week->days[d];
        if (day->count > PANEL_SCHEDULE_LIMIT) return false;
        for (unsigned i = 0; i < day->count; ++i) {
            const panel_schedule_slot_t *slot = &day->slots[i];
            unsigned group = slot->group;
            if (!group) continue;
            if (group >= sizeof(groups)) return false;
            if (!first[group]) {
                first[group] = slot;
                single |= 1u << group;
            } else {
                if (first[group]->minute != slot->minute || first[group]->tenths != slot->tenths ||
                    first[group]->options != slot->options) return false;
                single &= ~(1u << group);
            }
        }
    }
    return single == 0;
}

bool panel_schedule_target_valid(panel_schedule_kind_t kind, int tenths)
{
    if (kind == PANEL_PLAN_TANK)
        return tenths % 10 == 0 && tenths >= PANEL_TANK_TARGET_MIN * 10 && tenths <= PANEL_TANK_TARGET_MAX * 10;
    return kind == PANEL_PLAN_CV && tenths >= PANEL_ROOM_TARGET_MIN && tenths <= PANEL_ROOM_TARGET_MAX;
}

static bool valid_slot(panel_schedule_kind_t kind, panel_schedule_slot_t slot, int previous)
{
    return slot.minute > previous && slot.minute < 1440 && slot.minute % 5 == 0 &&
           panel_options_valid(kind, slot.options) &&
           (slot.tenths ? panel_schedule_target_valid(kind, slot.tenths) : slot.options != 0);
}

bool panel_schedule_decode(panel_schedule_kind_t kind, const char *text, panel_schedule_t *week)
{
    if ((unsigned)kind >= PANEL_PLAN_COUNT || !text || (*text != '0' && *text != '1')) return false;
    panel_schedule_t result = {.enabled = *text++ == '1'};
    for (int d = 0; d < 7; ++d) {
        if (*text++ != '|') return false;
        panel_schedule_day_t *day = &result.days[d];
        int previous = -1;
        while (*text && *text != '|') {
            if (day->count == PANEL_SCHEDULE_LIMIT) return false;
            int value = 0;
            for (int j = 0; j < 7; ++j) {
                if (*text < '0' || *text > '9') return false;
                value = value * 10 + *text++ - '0';
            }
            int hhmm = value / 1000;
            if (hhmm % 100 >= 60) return false;
            panel_schedule_slot_t slot = {hhmm / 100 * 60 + hhmm % 100, value % 1000, 0, 0};
            if (*text != '-') {
                const char *tag = *text ? strchr(groups, *text) : NULL;
                if (!tag) return false;
                slot.group = (uint16_t)(tag - groups + 1);
            }
            ++text;
            for (int j = 0; j < 3; ++j) {
                char c = *text++;
                if (c >= '0' && c <= '9') slot.options = slot.options * 16 + c - '0';
                else return false;
            }
            if (!valid_slot(kind, slot, previous)) return false;
            day->slots[day->count++] = slot;
            previous = slot.minute;
        }
    }
    if (*text || !valid_groups(&result)) return false;
    if (week) *week = result;
    return true;
}

bool panel_schedule_encode(panel_schedule_kind_t kind, const panel_schedule_t *week, char text[PANEL_SCHEDULE_SIZE])
{
    if ((unsigned)kind >= PANEL_PLAN_COUNT || !valid_groups(week)) return false;
    *text++ = week->enabled ? '1' : '0';
    for (int d = 0; d < 7; ++d) {
        *text++ = '|';
        const panel_schedule_day_t *day = &week->days[d];
        int previous = -1;
        for (unsigned i = 0; i < day->count; ++i) {
            panel_schedule_slot_t slot = day->slots[i];
            if (!valid_slot(kind, slot, previous)) return false;
            int hhmm = slot.minute / 60 * 100 + slot.minute % 60;
            if (snprintf(text, 8, "%07d", hhmm * 1000 + slot.tenths) != 7) return false;
            text += 7;
            *text++ = slot.group ? groups[slot.group - 1] : '-';
            for (int shift = 8; shift >= 0; shift -= 4)
                *text++ = "0123456789"[(slot.options >> shift) & 15];
            previous = slot.minute;
        }
    }
    *text = 0;
    return true;
}

bool panel_schedule_equal(const panel_schedule_t *a, const panel_schedule_t *b)
{
    // Padding and unused slots are not part of a saved schedule.
    if (a->enabled != b->enabled) return false;
    for (int d = 0; d < 7; ++d) {
        const panel_schedule_day_t *x = &a->days[d], *y = &b->days[d];
        if (x->count != y->count || memcmp(x->slots, y->slots, x->count * sizeof(x->slots[0]))) return false;
    }
    return true;
}

int panel_schedule_now(void)
{
#ifdef ESP_PLATFORM
    if (!panel_time_synchronized()) return 0;
#endif
    time_t now = time(NULL);
    struct tm local;
    if (now < 1704067200 || !localtime_r(&now, &local)) return 0;
    // Count calendar days so an autumn clock change cannot repeat a slot.
    int y = local.tm_year + 1899;
    int days = (y - 1969) * 365 + y / 4 - y / 100 + y / 400 - 477 + local.tm_yday - 4;
    return days * 1440 + local.tm_hour * 60 + local.tm_min;
}

bool panel_schedule_find(const panel_schedule_t *week, int now, bool next, panel_schedule_event_t *event)
{
    if (now <= 0) return false;
    for (int n = 0; n <= 7; ++n) {
        int distance = next ? n : -n;
        int d = (now / 1440 + distance + 7) % 7;
        const panel_schedule_day_t *day = &week->days[d];
        for (int i = 0; i < (int)day->count; ++i) {
            int index = next ? i : (int)day->count - 1 - i;
            panel_schedule_slot_t slot = day->slots[index];
            int delta = distance * 1440 + slot.minute - now % 1440;
            if (next ? delta > 0 : delta <= 0) {
                *event = (panel_schedule_event_t){d, index, delta, slot};
                return true;
            }
        }
    }
    return false;
}
