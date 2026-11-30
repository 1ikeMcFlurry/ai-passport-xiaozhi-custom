#pragma once

/* Controls access from the running play. Recovery has its own power-on gesture. */
#ifndef XZ_INSTALLER_ENTRY_ENABLED
#define XZ_INSTALLER_ENTRY_ENABLED 0
#endif

typedef enum {
    XZ_INSTALLER_CHECKING, XZ_INSTALLER_READY, XZ_INSTALLER_LEGACY,
    XZ_INSTALLER_EMPTY, XZ_INSTALLER_INVALID, XZ_INSTALLER_RETRY
} xz_installer_status_t;
