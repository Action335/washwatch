// Keeps each washer's cycle state in flash (NVS) so a reboot mid-cycle doesn't lose it.
#pragma once
#include <stdint.h>

// Loads the saved cycles into g_washers. Call once in setup(), after the clock had a chance to
// sync (for the downtime) and before espnow_rx_start(). Saving stays off until this has run, so
// tasks started earlier can't overwrite the saved cycle with a fresh Idle one.
void persist_restore();
// Saves when a washer's state changed, else every SAVE_PERIOD_MS. Call from one task only.
void persist_tick(uint32_t now_ms);
