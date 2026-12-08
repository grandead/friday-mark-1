"""Decode the corpus and run the same log-mel frontend used on the ESP32."""
import csv
import ctypes
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import subprocess
import sys
import wave

import numpy as np

ROOT = Path(__file__).resolve().parent
LOCAL = ROOT / ".local"
sys.path.insert(0, str(ROOT.parent / "v0"))
from model_tables import append_dsp_tables


def splits(manifest):
    result = {}
    with (ROOT / manifest).open() as stream:
        for row in csv.DictReader(stream, delimiter="\t"):
            result.setdefault(row["split"], []).append(row)
    return result


def pcm(path):
    if path.suffix == ".wav":
        with wave.open(str(path)) as w:
            if (w.getframerate(), w.getnchannels(), w.getsampwidth()) == (20000, 1, 2):
                return np.frombuffer(w.readframes(w.getnframes()), "<i2")
    raw = subprocess.check_output(["ffmpeg","-v","error","-nostdin","-i",str(path),
                                   "-ac","1","-ar","20000","-f","s16le","-"])
    return np.frombuffer(raw, "<i2")


def pcm_extractor():
    LOCAL.mkdir(exist_ok=True)
    lines = []
    append_dsp_tables(lines)
    (LOCAL / "dsp.inc").write_text("\n".join(lines) + "\n")
    lib = LOCAL / "frontend.so"
    subprocess.run(["cc", "-O2", "-shared", "-fPIC", "-I", str(LOCAL), str(ROOT / "frontend.c"),
                    "-o", str(lib)], check=True)
    extract = ctypes.CDLL(str(lib)).extract
    ptr = np.ctypeslib.ndpointer
    extract.argtypes = [ptr(np.int16, 1, flags="C_CONTIGUOUS"), ctypes.c_size_t,
                        ptr(np.float32, 2, flags="C_CONTIGUOUS")]

    def feature(audio):
        out = np.empty((1 + (len(audio) - 500)//400, 32), np.float32)
        if not len(out) or extract(audio, len(audio), out) != len(out):
            raise ValueError("Invalid frame count for PCM")
        return out
    return feature


def extractor():
    extract = pcm_extractor()

    def feature(path):
        audio = pcm(path)
        return extract(audio), len(audio)
    return feature


def feature_group(extract, rows, key, field):
    paths = [ROOT / row[field] for row in rows]
    unique = list(dict.fromkeys(paths))
    with ThreadPoolExecutor(5) as pool:
        features = dict(zip(unique, pool.map(extract, unique), strict=True))
    return {row[key]: features[path] for row, path in zip(rows, paths, strict=True)}
