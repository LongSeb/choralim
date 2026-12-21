# SPDX-License-Identifier: Apache-2.0
"""Export only the guitar outputs of the six-source HTDemucs checkpoint."""
import argparse
import fractions
import hashlib
from pathlib import Path

import numpy as np
import onnx
from onnx import helper, numpy_helper, TensorProto
import torch
from demucs.htdemucs import HTDemucs
from demucs.states import load_model

CHECKSUM = "34c22ccb381c6f9fdbf324f04e1e2fe21aaaf293f5ded163a162697ff9a02ddd"


class Guitar(torch.nn.Module):
    """Leave the complex FFT pair to the native DSP implementation."""
    def __init__(self, net):
        super().__init__()
        self.net = net
        self.index = net.sources.index("guitar")
        assert net.cac and net.nfft == 4096 and net.samplerate == 44100
        net._spec = lambda _: self.spectrum
        net._magnitude = lambda x: x
        net._mask = lambda _, m: m
        net._ispec = self.capture

    def capture(self, value, length):
        self.estimate = value[:, self.index]
        return value.new_zeros(1, 1, 1, 1)

    def forward(self, mix, spectrum):
        self.spectrum = spectrum
        time = self.net(mix)
        return time[:, self.index], self.estimate


def compact(graph):
    # Checkpoint parameters are half precision. Cast once during graph
    # optimization to keep compute in float32 on CPU-only builds.
    casts = []
    for tensor in graph.initializer:
        data = numpy_helper.to_array(tensor)
        if data.dtype != np.float32 or data.size < 128:
            continue
        half = data.astype(np.float16)
        if not np.array_equal(half.astype(np.float32), data):
            continue
        name = tensor.name
        tensor.CopyFrom(numpy_helper.from_array(half, name + ".fp16"))
        casts.append(helper.make_node("Cast", [tensor.name], [name], to=TensorProto.FLOAT))
    for node in reversed(casts):
        graph.node.insert(0, node)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("checkpoint", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    if hashlib.sha256(args.checkpoint.read_bytes()).hexdigest() != CHECKSUM:
        raise ValueError("Expected the published 5c90dfd2-34c22ccb checkpoint")
    torch.manual_seed(0)
    torch.set_num_threads(3)
    with torch.serialization.safe_globals([HTDemucs, fractions.Fraction]):
        model = load_model(torch.load(args.checkpoint, weights_only=True, map_location="cpu")).eval()
    n = int(model.segment * model.samplerate)
    print(model.sources, n, model.cac, flush=True)
    mix = torch.randn(1, 2, n)
    with torch.inference_mode():
        spectrum = model._magnitude(model._spec(mix))
        wrapper = Guitar(model).eval()
        torch.backends.mha.set_fastpath_enabled(False)
        torch.onnx.export(wrapper, (mix, spectrum), str(args.output), opset_version=18,
                          dynamo=False, input_names=["mix", "spectrum"],
                          output_names=["wave", "bins"])
        exported = onnx.load(args.output)
        compact(exported.graph)
        onnx.checker.check_model(exported)
        onnx.save(exported, args.output)
        import onnxruntime as ort
        session = ort.InferenceSession(str(args.output), providers=["CPUExecutionProvider"])
        actual = session.run(None, {"mix": mix.numpy(), "spectrum": spectrum.numpy()})
        for a, b in zip(actual, wrapper(mix, spectrum)):
            print(a.shape, np.max(abs(a-b.numpy())))
            np.testing.assert_allclose(a, b.numpy(), atol=0.0005, rtol=0.001)


if __name__ == "__main__":
    main()
