#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The sender owns the scratch storage exclusively until playback returns.
bool speaker_play(const char *websocket_uri, const char *interaction_id, uint8_t *storage, size_t size,
                  unsigned *stalls);
