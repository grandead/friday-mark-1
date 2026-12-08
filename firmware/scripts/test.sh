#!/usr/bin/env bash
set -euo pipefail
firmware_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
test_dir="$(mktemp -d "${TMPDIR:-/tmp}/friday-tests.XXXXXX")"
trap 'rm -rf "$test_dir"' EXIT
for oversampling in 0 1; do
  "${CC:-cc}" -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -DFRIDAY_ADC_OVERSAMPLING="$oversampling" \
    -DFRIDAY_FIR_PAIR_TEST=1 -I "$firmware_dir/main" "$firmware_dir/main/audio_level.c" \
    "$firmware_dir/main/audio_pcm.c" \
    "$firmware_dir/main/level_scene.c" "$firmware_dir/tests/test_audio_level.c" \
    -lm -o "$test_dir/test_audio_level"
  "$test_dir/test_audio_level"
done
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -DFRIDAY_INMP441=1 -I "$firmware_dir/main" "$firmware_dir/main/audio_level.c" \
    "$firmware_dir/main/audio_pcm.c" "$firmware_dir/tests/test_inmp441.c" -lm -o "$test_dir/test_inmp441"
"$test_dir/test_inmp441"
fvad="$firmware_dir/vendor/libfvad"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -fsanitize=address \
    -DFRIDAY_INMP441=1 -I "$firmware_dir/main" -I "$fvad/include" \
    "$firmware_dir/main/speech_endpoint.c" "$firmware_dir/tests/test_speech_endpoint.c" \
    "$fvad/src/fvad.c" "$fvad"/src/vad/*.c "$fvad"/src/signal_processing/*.c \
    -lm -o "$test_dir/test_speech_endpoint"
"$test_dir/test_speech_endpoint"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I "$firmware_dir/main" "$firmware_dir/main/touch_gate.c" \
    "$firmware_dir/tests/test_touch_gate.c" -lm -o "$test_dir/test_touch_gate"
"$test_dir/test_touch_gate"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I "$firmware_dir/main" "$firmware_dir/main/reply_wav.c" \
    "$firmware_dir/tests/test_reply_wav.c" -o "$test_dir/test_reply_wav"
"$test_dir/test_reply_wav"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I "$firmware_dir/main" "$firmware_dir/main/echo_filter.c" \
  "$firmware_dir/tests/test_echo_filter.c" -lm -o "$test_dir/test_echo_filter"
"$test_dir/test_echo_filter"
