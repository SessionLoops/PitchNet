"""Train ShareNet (Source/Audio/Polyphonic/ShareNet.h) on make_shares.py's data.

    python train_sharenet.py TRAIN VALID OUT --minutes 40        # TRAIN / VALID: make_shares.py's OUT names
    python train_sharenet.py - - OUT --export sharenet.onnx

The network corrects the sound model's own split, so before training it equals it; the loss is each note's separation
error in dB, so quiet notes count as much as loud ones.
"""
import argparse, json, math, os, time
import numpy as np
import torch, torch.nn as nn, torch.nn.functional as F

CH, W, HMAX, CROP = 58, 13, 40, 96


class Block(nn.Module):
    def __init__(self, c, dt, dh):
        super().__init__()
        self.a, self.n, self.b = nn.Conv2d(c, c, 3, padding=(dt, dh), dilation=(dt, dh)), nn.BatchNorm2d(c), nn.Conv2d(c, c, 3, padding=1)
        self.g = nn.Conv2d(c, c, 1)

    def forward(self, x):
        y = self.a(x) + self.g(x.mean(3, keepdim=True))          # what all its partials do in this frame
        return x + self.b(F.relu(self.n(y)))


class ShareNet(nn.Module):
    def __init__(self, c=72):
        super().__init__()
        self.i = nn.Conv2d(CH, c, 3, padding=1)
        self.body = nn.Sequential(Block(c, 1, 1), Block(c, 2, 1), Block(c, 4, 2), Block(c, 8, 1), Block(c, 1, 4), Block(c, 2, 1))
        self.o = nn.Conv2d(c, W, 1)
        nn.init.zeros_(self.o.weight); nn.init.zeros_(self.o.bias)

    def forward(self, x):                                         # [B, CH, T, H] -> [B, W, T, H]
        own, oth, noi = [torch.exp(8 * x[:, k * W:(k + 1) * W]) for k in range(3)]     # power re the bin's
        rest = torch.maximum(oth + .01 * noi, .01 - own)
        base = torch.log(own + 1e-9) - torch.log(torch.clamp(rest, min=1e-9))
        return torch.sigmoid(torch.clamp(base, -9, 9) + self.o(self.body(self.i(x))))


def err_db(w, mix, want):
    e = (mix ** 2 * (w - want) ** 2).sum((1, 2, 3)); s = (mix ** 2 * want ** 2).sum((1, 2, 3))
    return 10 * torch.log10((e + 1e-3 * s + 1e-6) / (s + 1e-6))


class Data:
    def __init__(self, path):
        self.i = json.load(open(path + '.json')); self.x = np.memmap(path + '.f16', np.float16, 'r')
        self.p = np.array([min(F, 3 * CROP) for _, F, _, _ in self.i], float); self.p /= self.p.sum()

    def batch(self, rng, n):
        out = np.zeros((n, CH + 2 * W, CROP, HMAX), np.float32); out[:, :4 * W] = -2
        for b, k in enumerate(rng.choice(len(self.i), n, p=self.p)):
            pos, T, H, _ = self.i[k]
            t = int(rng.integers(0, max(1, T - CROP + 1))); m = min(CROP, T - t)
            c = CH + 2 * W
            z = self.x[pos + t * c * H:pos + (t + m) * c * H].reshape(m, c, H)
            out[b, :, :m, :min(H, HMAX)] = z.transpose(1, 0, 2)[:, :, :HMAX]
        return torch.from_numpy(out)


def main():
    ap = argparse.ArgumentParser(); ap.add_argument('train'); ap.add_argument('valid'); ap.add_argument('out')
    ap.add_argument('--minutes', type=float, default=40); ap.add_argument('--batch', type=int, default=48); ap.add_argument('--lr', type=float, default=2e-3)
    ap.add_argument('--export')
    a = ap.parse_args()
    net = ShareNet(); print('weights', sum(p.numel() for p in net.parameters()))
    if a.export:
        net.load_state_dict(torch.load(a.out, map_location='cpu')); net.eval()
        x = torch.randn(1, CH, 50, 17)
        torch.onnx.export(net, x, a.export, input_names=['patch'], output_names=['share'], opset_version=17,
                          dynamic_axes=dict(patch={0: 'n', 2: 't', 3: 'h'}, share={0: 'n', 2: 't', 3: 'h'}), dynamo=False)
        import onnxruntime as ort
        y = ort.InferenceSession(a.export).run(None, {'patch': x.numpy()})[0]
        print('exported', os.path.getsize(a.export) // 1024, 'kB, differs by', float(np.abs(y - net(x).detach().numpy()).max())); return
    dev = 'mps' if torch.backends.mps.is_available() else 'cpu'
    net.to(dev); tr, va = Data(a.train), Data(a.valid)
    rv = np.random.default_rng(5); held = [va.batch(rv, 64) for _ in range(20)]
    ema = {k: v.detach().clone() for k, v in net.state_dict().items()}
    def score(state=None):
        keep = {k: v.detach().clone() for k, v in net.state_dict().items()}
        if state: net.load_state_dict(state)
        net.eval()
        with torch.no_grad(): r = torch.cat([err_db(net((h := b.to(dev))[:, :CH]), h[:, CH:CH + W], h[:, CH + W:]).cpu() for b in held])
        net.load_state_dict(keep); net.train(); return float(-r.mean())
    print('the model itself: %.2f dB' % score(), flush=True)
    from concurrent.futures import ThreadPoolExecutor
    pool = ThreadPoolExecutor(4); seeds = iter(range(1, 1 << 30)); fetch = lambda: pool.submit(lambda s: tr.batch(np.random.default_rng(s), a.batch), next(seeds))
    q = [fetch() for _ in range(8)]
    opt = torch.optim.AdamW(net.parameters(), lr=a.lr, weight_decay=.02); t0 = time.time(); step = 0
    while (f := (time.time() - t0) / 60 / a.minutes) < 1:
        b = q.pop(0).result().to(dev); q.append(fetch())
        for g in opt.param_groups: g['lr'] = a.lr * min(1, (step + 1) / 300) * (.02 + .49 * (1 + math.cos(math.pi * f)))
        loss = err_db(net(b[:, :CH].contiguous()), b[:, CH:CH + W], b[:, CH + W:]).clamp(min=-28).mean()
        opt.zero_grad(); loss.backward(); torch.nn.utils.clip_grad_norm_(net.parameters(), 5.); opt.step(); step += 1
        with torch.no_grad():
            for k, v in net.state_dict().items():
                if v.dtype.is_floating_point: ema[k].mul_(.998).add_(v, alpha=.002)
                else: ema[k].copy_(v)
        if step % 500 == 0:
            print(f'step {step} {(time.time() - t0) / 60:.0f} min  held out {score(ema):.2f} dB', flush=True); torch.save({k: v.cpu() for k, v in ema.items()}, a.out)
    torch.save({k: v.cpu() for k, v in ema.items()}, a.out); print('done', step, 'held out %.2f dB' % score(ema))


if __name__ == '__main__':
    main()
