#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { SPEAKER_WAKE, SPEAKER_FINISHED } speaker_cue_t;
void speaker_init(void);
// Called only by the sender, which also owns reply playback.
bool speaker_cue(speaker_cue_t cue);

// The sender owns the scratch storage exclusively until playback returns.
bool speaker_play(const char *websocket_uri, const char *interaction_id, uint8_t *storage, size_t size,
                  unsigned *stalls);
