"""Replay both held-out splits through the deployed streaming C detector."""
from concurrent.futures import ThreadPoolExecutor
import ctypes
import json
import subprocess

import numpy as np

from features import LOCAL, ROOT, pcm, splits


def detector():
    LOCAL.mkdir(exist_ok=True)
    lib = LOCAL / "replay.so"
    subprocess.run(["cc", "-shared", "-fPIC", "-O2", "-I", str(ROOT / "model"),
                    str(ROOT / "wakeword_cnn.c"), str(ROOT / "replay.c"), "-o", str(lib)], check=True)
    replay = ctypes.CDLL(str(lib)).replay
    ptr = np.ctypeslib.ndpointer
    replay.argtypes = [ptr(np.int16, 1, flags="C_CONTIGUOUS"), ctypes.c_size_t,
                       ptr(np.float32, 1, flags="C_CONTIGUOUS"), ptr(np.bool_, 1, flags="C_CONTIGUOUS")]

    def events(audio):
        count = 1 + (len(audio) - 500) // 200
        scores = np.empty(count, np.float32)
        hits = np.empty(count, np.bool_)
        if replay(audio, len(audio), scores, hits) != count:
            raise ValueError("Unexpected frame count")
        return 25 + np.flatnonzero(hits) * 10

    return events


def main():
    events = detector()
    pause = np.zeros(24000, dtype=np.int16)
    positives = splits("positives.tsv")
    negatives = splits("negatives.tsv")

    def positive(row):
        audio = pcm(ROOT / row["context"])
        end = int(row["end_ms"]) - int(row["context_start_ms"])
        hits = events(audio)
        padded = events(np.concatenate((pause, audio))) - 1200
        return (bool(np.any((hits >= end-200) & (hits <= end+250))),
                bool(np.any((padded >= end-200) & (padded <= end+250))))

    def negative(row):
        audio = pcm(ROOT / row["audio"])
        return len(audio), len(events(audio))

    report = {}
    with ThreadPoolExecutor(5) as pool:
        for fold in ("test", "fresh"):
            pos = list(pool.map(positive, positives[fold]))
            neg = list(pool.map(negative, negatives[fold]))
            report[fold] = {
                "positives": len(pos), "negatives": len(neg),
                "hours": sum(n for n, _ in neg) / 20000 / 3600,
                "hits": sum(hit for hit, _ in pos),
                "hits_with_1.2s_digital_silence": sum(hit for _, hit in pos),
                "false_events": sum(hits for _, hits in neg),
            }
            print(fold, report[fold], flush=True)
    (LOCAL / "results.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
