#pragma once
#include "xz_update_probe.h"
#include <stdbool.h>

typedef void (*xz_recovery_progress_fn)(unsigned percent, void *user);
// True when the card has the self-update layout but not the installer bundled
// with this build. Never true while an update transaction is pending.
bool xz_recovery_needed(void);
// Download the bundled installer from the official site into its slot. The
// first sector is written last, so an interrupted copy is never trusted.
// The caller owns the TLS memory loan around this call.
xz_check_result_t xz_recovery_install(const atomic_bool *cancel, bool background,
                                      xz_recovery_progress_fn progress, void *user);
