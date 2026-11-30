#pragma once
#include <stdbool.h>
#include <stddef.h>

typedef struct {
  size_t capacity, used, peak, failures, last_failure;
  // Requested system bytes for bounded small wrappers; excludes heap metadata.
  size_t small_used, small_live, small_peak;
} xz_codec_memory_stats_t;

// The firmware provides a 16-byte-aligned 24 KiB workspace. The current owner
// uses it for codec state and at most eight small heap-backed codec wrappers.
bool xz_codec_memory_begin(void);
// Between turns of the same online worker, retain only the clean contiguous
// reservation. The next begin reuses it; full worker exit calls end.
bool xz_codec_memory_park(void);
// Call after codec handles and network work are closed, before restoring BLE.
// A false result reports leaked allocations; the owning session is reclaimed.
bool xz_codec_memory_end(void);
void xz_codec_memory_snapshot(xz_codec_memory_stats_t *out);
// Theme decoding borrows the same cleared workspace while voice and TLS are idle.
void *xz_image_scratch_alloc(size_t size);
void xz_image_scratch_free(void *memory);

// A synchronous HTTPS request can borrow the workspace from its voice session
// or claim it when it has no owner. Other tasks use their normal TLS allocator.
// End after HTTP cleanup to return the standalone workspace or resume voice.
bool xz_codec_memory_loan_begin(void);
// Only an empty or parked voice workspace can serve the boot notification.
bool xz_codec_memory_idle_loan_begin(void);
bool xz_codec_memory_loan_end(void);
// After voice codecs close, let the radio share storage with the transport.
// Its 8 KiB work buffer can occupy the tail if a separate allocation fails.
bool xz_codec_memory_network_only(void);
bool xz_codec_memory_radio_enter(void);
void xz_codec_memory_radio_leave(void);

// Strong definitions of the pinned esp_audio_codec 2.5 weak allocation ABI.
void *media_lib_module_malloc(const char *module, size_t size);
void *media_lib_module_calloc(const char *module, size_t count, size_t size);
void *media_lib_module_realloc(const char *module, void *pointer, size_t size);
void media_lib_free(void *pointer);
