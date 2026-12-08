#pragma once

/* Node liveness watchdog: 200 ms scan, offline after WL_NODE_OFFLINE_MS. */
void liveness_init(void);
