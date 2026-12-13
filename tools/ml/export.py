# SPDX-License-Identifier: Apache-2.0
"""Export a standard-tuning model for the offline Choralim decoder."""
import sys
from pathlib import Path

import numpy as np
import onnx
import onnxruntime as ort
import torch

from train import NoteNet


class Export(torch.nn.Module):
    def __init__(self, short, wide):
        super().__init__()
        self.short, self.wide = NoteNet(False), NoteNet(True)
        for model, path in ((self.short, short), (self.wide, wide)):
            model.load_state_dict(torch.load(path, weights_only=True, map_location='cpu'))

    def forward(self, vqt):
        local, _ = self.short(vqt)
        context, strings = self.wide(vqt)
        scores = .65 * local + .35 * context
        return torch.cat((scores, strings), -1)


if __name__ == '__main__':
    torch.set_num_threads(2)
    model = Export(sys.argv[1], sys.argv[2]).eval()
    output = Path(sys.argv[3])
    sample = torch.rand(1, 160, 288, generator=torch.Generator().manual_seed(123)) * .01
    with torch.no_grad():
        torch.onnx.export(model, sample, output, input_names=['vqt16'], output_names=['notes6'],
                          opset_version=17, dynamo=False)
        onnx.checker.check_model(str(output))
        session = ort.InferenceSession(str(output), providers=['CPUExecutionProvider'])
        actual = session.run(None, {'vqt16': sample.numpy()})[0]
        np.testing.assert_allclose(actual, model(sample).numpy(), atol=2e-4, rtol=1e-4)
        print(output, output.stat().st_size, 'bytes')
