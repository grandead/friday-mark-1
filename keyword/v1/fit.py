"""Train only on the established fit split. Choose the checkpoint and cutoff on calibration."""
import json
import numpy as np
import torch
from torch.nn import functional as F

from features import ROOT, extractor, feature_group, splits
from export import export_checkpoint
from network import Detector, measurements, predict


def crop(x, positions):
    # Linear time warping. Missing context is digital silence (all log bands zero).
    idx = np.clip(positions, 0, len(x)-1)
    left = idx.astype(int)
    mix = (idx-left).astype(np.float32)[:, None]
    out = x[left]*(1-mix) + x[np.minimum(left+1, len(x)-1)]*mix
    out[(positions < 0) | (positions > len(x)-1)] = 0
    return out


def batch(rng, words, background, hard):
    size, steps = 64, 86
    x = np.empty((size, steps, 32), np.float32)
    target = np.zeros((size, steps), bool)
    weight = np.ones_like(target)
    time = np.arange(steps)
    for i in range(size):
        speed = rng.uniform(.78, 1.24)
        anchor = rng.integers(53, 74)
        if i < size//2:
            features, end = words[rng.integers(len(words))]
            target[i] = (time >= anchor-2) & (time <= anchor+6)
            weight[i] = (time < anchor-10) | (time > anchor+13) | target[i]
        else:
            if hard and rng.random() < .5:
                j, end = hard[rng.integers(len(hard))]
                features = background[j]
            else:
                features = background[rng.integers(len(background))]
                end = rng.integers(len(features))
        positions = end + (time-anchor)*speed
        sample = crop(features, positions)
        weight[i] &= (positions >= 0) & (positions < len(features))
        # Smooth changes in spectral response, plus a small random frequency shift.
        shift = rng.integers(-2, 3)
        sample = sample[:, np.clip(np.arange(32)+shift, 0, 31)]
        sample += np.interp(np.arange(32), [0, 8, 16, 24, 31], rng.normal(0, 1.4, 5))
        if rng.random() < .35:
            start = rng.integers(29)
            sample[:, start:start+rng.integers(1, 5)] = sample.mean(axis=1, keepdims=True)
        x[i] = sample
    return torch.from_numpy(x).transpose(1, 2), torch.from_numpy(target), torch.from_numpy(weight)


def train_step(net, optimizer, samples):
    x, target, weight = samples
    logits = net(x)
    positive = F.softplus(-logits[target & weight]).mean()
    negative = F.softplus(logits).masked_fill(target | ~weight, 0)
    loss = positive + negative.mean() + negative.amax(dim=1).mean()
    optimizer.zero_grad()
    loss.backward()
    torch.nn.utils.clip_grad_norm_(net.parameters(), 5.)
    optimizer.step()


def main():
    torch.set_num_threads(3)
    torch.manual_seed(51203)
    rng = np.random.default_rng(51203)
    labels = splits("positives.tsv")
    train_ids = [r["candidate"] for r in labels["train"]]
    held_out = {r["candidate"] for fold in ("cal", "test", "fresh") for r in labels[fold]}
    if len(set(train_ids)) != len(train_ids) or held_out.intersection(train_ids):
        raise ValueError("Duplicate training item or overlap with held-out splits")
    negatives = splits("negatives.tsv")
    extract = extractor()
    positive = feature_group(extract, labels["train"], "candidate", "context")
    words = [(positive[r["candidate"]][0], (int(r["end_ms"]) - int(r["context_start_ms"]) - 25) / 20)
             for r in labels["train"]]
    fit = feature_group(extract, negatives["fit"], "audio_id", "audio")
    pos_cal = feature_group(extract, labels["cal"], "candidate", "context")
    neg_cal = feature_group(extract, negatives["cal"], "audio_id", "audio")
    durations = {k: samples / 20000 for k, (_, samples) in neg_cal.items()}
    background = [v[0] for v in fit.values()]
    # Keep a new run separate from the deployed checkpoint and firmware weights.
    dest = ROOT / ".local" / "training"
    dest.mkdir(parents=True, exist_ok=True)
    net = Detector()
    optimizer = torch.optim.AdamW(net.parameters(), lr=.002, weight_decay=.003)
    best = (-1, 0)
    hard = []
    history = []
    for epoch in range(1, 33):
        if epoch in (17, 25):
            for group in optimizer.param_groups:
                group["lr"] *= .5
        net.train()
        for _ in range(40):
            train_step(net, optimizer, batch(rng, words, background, hard))
        if epoch % 8 == 0:
            cutoff, metrics = measurements(predict(net, pos_cal), labels["cal"],
                                           predict(net, neg_cal), durations)
            entry = dict(epoch=epoch, cutoff=cutoff, **metrics)
            history.append(entry)
            print(entry, flush=True)
            rank = (metrics["hits"], -metrics["false_alarms"])
            if rank > best:
                best = rank
                torch.save(net.state_dict(), dest / "checkpoint.pt")
                (dest / "selected.json").write_text(json.dumps(entry))
            if epoch < 32:
                scores = predict(net, fit)
                top = sorted(enumerate(fit), key=lambda item: scores[item[1]].max(), reverse=True)[:512]
                hard = [(i, int(scores[k].argmax())) for i, k in top]
    (dest / "calibration.json").write_text(json.dumps(history, indent=2) + "\n")
    export_checkpoint(dest, dest)


if __name__ == "__main__":
    main()
