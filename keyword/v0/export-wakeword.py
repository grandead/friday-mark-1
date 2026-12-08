"""Export local wake-word templates and 20 kHz analysis tables to flash."""
import argparse
from pathlib import Path
import sys

from model_tables import model_text

import wakeword

version_dir = Path(__file__).resolve().parent

parser = argparse.ArgumentParser(description=__doc__, fromfile_prefix_chars='@')
parser.add_argument('--reference', dest='inputs', action='append',
                    type=lambda path: (Path(path), False), help='isolated word WAV')
parser.add_argument('--trimmed-reference', dest='inputs', action='append',
                    type=lambda path: (Path(path), True), help='already-trimmed WAV')
local = version_dir / '.local'
arguments = sys.argv[1:]
base = Path.cwd()
if not arguments:
    manifest = local / 'wakeword-references.txt'
    if manifest.exists():
        base = manifest.parent
    else:
        legacy = version_dir.parents[1] / 'firmware/.local/wakeword-references.txt'
        if legacy.exists():
            manifest = legacy
    arguments = ['@' + str(manifest)]
args = parser.parse_args(arguments)
if len(args.inputs or []) < 2:
    parser.error('supply two or more reference WAVs')
templates = [wakeword.features(base / path)[0] if trimmed else wakeword.template(base / path)
             for path, trimmed in args.inputs]

local.mkdir(mode=0o700, exist_ok=True)
(local / 'wakeword_model.inc').write_text(model_text(templates, 'keyword/v0/export-wakeword.py'))
