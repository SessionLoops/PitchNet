"""Exports AstraF0 (https://github.com/KdaiP/AstraF0, MIT) to one ONNX file.

    pip install astraf0==0.1.0 onnx onnxruntime
    python export_onnx.py ../../Resources/models/astra_f0.onnx

The graph runs the whole detector - log-mel front end, network and pitch
decoder - so AstraF0PitchDetector.cpp only resamples, windows and gates:

    audio       float32 [1, samples]   mono, 16 kHz, at least 513 samples
    pitch       float32 [1, frames]    Hz for every frame, voiced or not
    confidence  float32 [1, frames]    voiced when > 0.06 (upstream default)

frames = samples / 160 + 1; frame i is centred on sample 160 * i. The export
is checked against the PyTorch package before it is written.
"""
import sys

import numpy as np
import onnx
import onnxruntime as ort
import torch
from torch import nn
from torch.nn import functional as F
from astraf0 import AstraF0


class RMSNorm(nn.Module):
    """nn.RMSNorm in plain ops (no ONNX symbol for it at opset 17)."""

    def __init__(self, norm):
        super().__init__()
        self.weight = norm.weight
        self.eps = norm.eps if norm.eps is not None else torch.finfo(torch.float32).eps

    def forward(self, x):
        return x / torch.sqrt((x * x).mean(-1, keepdim=True) + self.eps) * self.weight


class Detector(nn.Module):
    """AstraF0 after the STFT: spectrum [1, frames, 513, 2] -> pitch, confidence."""

    def __init__(self, model):
        super().__init__()
        self.net = model.network
        for block in list(self.net.encoder) + list(self.net.full)[:3]:
            block.norm = RMSNorm(block.norm)
        self.register_buffer("filters", model.mel.filters.clone())
        self.register_buffer("cents", model.cents.clone())
        self.register_buffer("offsets", model.offsets.clone())

    def forward(self, spec):
        magnitude = (spec[..., 0] ** 2 + spec[..., 1] ** 2 + 1e-6).sqrt()
        mel = (magnitude @ self.filters).transpose(1, 2).clamp_min(1e-5).log()

        net = self.net
        x = net.stem(mel)
        # Replicate-pads to a multiple of 4: the pool drops what is not needed.
        last = x[..., -1:]
        low = net.encoder(F.avg_pool1d(torch.cat((x, last, last, last), -1), 4).transpose(1, 2))
        x = x + net.up(low.transpose(1, 2))[..., : x.size(-1)]
        prob = net.output(net.full(x.transpose(1, 2))).sigmoid()

        confidence, peak = prob.max(dim=-1)
        indices = peak[..., None] + self.offsets
        bins = indices.clamp(0, 359)
        weights = prob.gather(-1, bins) * (indices == bins).float()
        cents = (weights * self.cents[bins]).sum(-1) / weights.sum(-1).clamp_min(1e-8)
        return 10.0 * torch.pow(torch.tensor(2.0), cents / 1200.0), confidence


def add_stft(model):
    """Puts reflect padding and an STFT in front of the exported graph."""
    g, h = model.graph, onnx.helper
    init = [
        onnx.numpy_helper.from_array(np.array([0, 512, 0, 512], np.int64), "stft_pads"),
        onnx.numpy_helper.from_array(np.array([2], np.int64), "stft_axis"),
        onnx.numpy_helper.from_array(np.array(160, np.int64), "stft_hop"),
        onnx.numpy_helper.from_array(np.array(1024, np.int64), "stft_size"),
        onnx.numpy_helper.from_array(torch.hann_window(1024).numpy(), "stft_window"),
    ]
    nodes = [
        h.make_node("Pad", ["audio", "stft_pads"], ["audio_padded"], mode="reflect"),
        h.make_node("Unsqueeze", ["audio_padded", "stft_axis"], ["audio_3d"]),
        h.make_node("STFT", ["audio_3d", "stft_hop", "stft_window", "stft_size"], ["spec"], onesided=1),
    ]
    g.initializer.extend(init)
    old = list(g.node)
    del g.node[:]
    g.node.extend(nodes + old)
    del g.input[:]
    g.input.append(h.make_tensor_value_info("audio", onnx.TensorProto.FLOAT, [1, "samples"]))
    return model


def main(path):
    reference = AstraF0()
    detector = Detector(AstraF0()).eval()
    torch.onnx.export(
        detector, (torch.randn(1, 403, 513, 2),), path, dynamo=False, opset_version=17,
        input_names=["spec"], output_names=["pitch", "confidence"],
        dynamic_axes={"spec": {1: "frames"}, "pitch": {1: "frames"}, "confidence": {1: "frames"}},
    )
    model = add_stft(onnx.load(path))
    onnx.checker.check_model(model)
    onnx.save(model, path)

    session = ort.InferenceSession(path, providers=["CPUExecutionProvider"])
    rng = np.random.default_rng(0)
    for samples in (513, 4000, 16000, 16161, 100003):
        t = np.arange(samples) / 16000
        f = 180 * 2 ** (0.4 * np.sin(5 * t))
        x = sum(np.sin(k * 2 * np.pi * np.cumsum(f) / 16000) / k for k in range(1, 15))
        x = (0.1 * x + 0.003 * rng.normal(size=samples)).astype(np.float32)
        pitch, confidence = session.run(None, {"audio": x[None]})
        want_pitch, want_confidence = reference(torch.from_numpy(x), threshold=0.0)
        cents = np.abs(1200 * np.log2(pitch[0] / want_pitch.numpy())).max()
        diff = np.abs(confidence[0] - want_confidence.numpy()).max()
        print(f"{samples} samples: {pitch.shape[1]} frames, max {cents:.4f} cents, {diff:.1e} confidence")
        assert cents < 0.1 and diff < 1e-3


if __name__ == "__main__":
    main(sys.argv[1])
