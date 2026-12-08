"""Small causal temporal CNN. All outputs refer to the end of the current analysis frame."""
import numpy as np
import torch
from torch import nn
from torch.nn import functional as F

from collections import Counter
from numba import njit

DILATIONS = (1, 2, 4, 8, 12)
CHANNELS = 24


class Detector(nn.Module):
    def __init__(self):
        super().__init__()
        self.layers = nn.ModuleList()
        self.norms = nn.ModuleList()
        for i, d in enumerate(DILATIONS):
            self.layers.append(nn.Conv1d(32 if i == 0 else CHANNELS, CHANNELS, 3, dilation=d))
            self.norms.append(nn.BatchNorm1d(CHANNELS))
        self.output = nn.Conv1d(CHANNELS, 1, 1)

    def forward(self, bands):
        x = ((bands - bands.mean(dim=1, keepdim=True)) * .25).clamp(-4, 4)
        for conv, norm, d in zip(self.layers, self.norms, DILATIONS):
            x = F.relu(norm(conv(F.pad(x, (2*d, 0)))))
        return self.output(x).squeeze(1)


@torch.inference_mode()
def predict(net, group):
    # Right padding never affects earlier outputs in a causal network.
    net.eval()
    result = {}
    keys = sorted(group, key=lambda k: len(group[k][0]))
    for start in range(0, len(keys), 32):
        batch = keys[start:start+32]
        frames = [group[k][0] for k in batch]
        padded = np.zeros((len(frames), max(map(len, frames)), 32), np.float32)
        for i, x in enumerate(frames):
            padded[i, :len(x)] = x
        logits = net(torch.from_numpy(padded).transpose(1, 2)).numpy()
        for k, x, row in zip(batch, frames, logits):
            result[k] = row[:len(x)].copy()
    return result


def event_scores(logits):
    # The CNN emits a logit every 20 ms. Score endpoints on the 10-ms detector grid.
    a = np.full((2*len(logits)-1, 1), np.inf, np.float32)
    a[::2, 0] = -logits
    return a


def measurements(pos, rows, neg, durations, cutoff=None):
    n = [(event_scores(x), durations[k]) for k, x in neg.items()]
    if cutoff is None:
        # Keep the one-hour alarm budget. Round the logit cutoff upwards on a
        # 0.001 grid to leave room for differences in float accumulations.
        budget = int(sum(durations.values())/3600)
        lo = int(np.floor(min(x.min() for x in neg.values())*1000)) - 1
        hi = int(np.ceil(max(x.max() for x in neg.values())*1000)) + 1
        while hi-lo > 1:
            mid = (lo+hi)//2
            if false_alarms(n, 0, np.float32(-mid/1000)) <= budget:
                hi = mid
            else:
                lo = mid
        cutoff = hi/1000
    p = [(event_scores(pos[r["candidate"]]), r) for r in rows]
    return cutoff, measure(p, n, 0, np.float32(-cutoff))


@njit
def events(score, threshold):
    found = []
    next_frame = 0
    for i, value in enumerate(score):
        if i >= next_frame and value <= threshold:
            found.append(i)
            next_frame = i + 100
    return found


def false_alarms(negatives, rule, threshold):
    return sum(len(events(score[:,rule], threshold)) for score, _ in negatives)


def measure(positives, negatives, rule, threshold):
    hits = Counter()
    counts = Counter()
    for score, row in positives:
        source = row["source"]
        counts[source] += 1
        end = int(row["end_ms"])-int(row["context_start_ms"])
        # Endpoints lie on a 10 ms grid; a window ends 25 ms after its start.
        if any(end-200 <= 25+10*i <= end+250 for i in events(score[:,rule], threshold)):
            hits[source] += 1
    hours = sum(seconds for _,seconds in negatives)/3600
    alarms = false_alarms(negatives, rule, threshold)
    return dict(hits=sum(hits.values()), total=sum(counts.values()), hits_by_source=dict(hits),
                totals_by_source=dict(counts), false_alarms=alarms, hours=hours, alarms_per_hour=alarms/hours)
