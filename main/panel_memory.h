#pragma once

// Start once after boot confirmation. Keep the same minimum across reports.
void panel_memory_start(void);
void panel_memory_log(void);

// Poll on the supervisor task. Full stack scans can stall RGB interrupts.
void panel_memory_request_stacks(void);
void panel_memory_poll_stacks(void);
