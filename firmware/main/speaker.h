#pragma once

// Stream the server's canonical PCM16 mono reply WAV to the MAX98357A.
void speaker_play(const char *websocket_uri, const char *interaction_id);
