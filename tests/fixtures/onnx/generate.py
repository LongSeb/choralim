# SPDX-License-Identifier: Apache-2.0
"""Regenerate the contract-test graphs with Python and onnx==1.21.0."""

from pathlib import Path

import onnx
from onnx import TensorProto, helper


def make_model(path, time, *, bad_layout=False, bad_length=False):
    nodes = []
    constants = []

    def constant(value, kind, dims=()):
        name = f"constant{len(constants)}"
        constants.append(helper.make_tensor(name, kind, dims, value))
        return name

    def integer(value, dims=()):
        return constant(value, TensorProto.INT64, dims)

    def node(op, *inputs, name=None, **kwargs):
        output = name or f"value{len(nodes)}"
        nodes.append(helper.make_node(op, inputs, [output], **kwargs))
        return output

    def signal(channel, bin):
        plane = node("Gather", "features", integer([channel]), axis=1)
        series = node("Gather", plane, integer([bin]), axis=1)
        return node("Unsqueeze", series, integer([2], [1]))

    def project(series, width, coefficients):
        weights = [coefficients.get(i, 0.0) for i in range(width)]
        return node("MatMul", series, constant(weights, TensorProto.FLOAT, [1, width]))

    def logits(name, width, projections):
        biases = constant([-8.0] * width, TensorProto.FLOAT, [width])
        output = biases
        for series, coefficients in projections:
            output = node("Add", output, project(series, width, coefficients))
        if width == 175:
            node("Reshape", output, integer([1, -1, 7, 25], [4]), name=name)
        else:
            node("Identity", output, name=name)

    # The graph selects marker bins from the input. Its outputs exercise tensor
    # layout, FiLM data, and note decoding without any trained weights.
    e4 = signal(0, 0)
    a2 = signal(3, 2)  # Harmonic h=2 at bin 2 comes from harmonic VQT bin 38.
    string7 = signal(0, 4)
    e4_on = signal(2, 1)
    e4_off = signal(2, 2)
    pick = signal(2, 3)
    legato = signal(2, 4)
    pickup = node("Gather", "conditioning", integer([3], [1]), axis=1)
    velocity = node("Add", e4, node("Unsqueeze", pickup, integer([2], [1])))
    if bad_length:
        velocity = node("Slice", velocity, integer([0], [1]), integer([2**63 - 1], [1]),
                        integer([1], [1]), integer([2], [1]))
    node("Sigmoid", velocity, name="velocity")
    logits("contour", 216, [(e4, {108: 16.0}), (a2, {52: 16.0})])
    logits("onset", 175, [(e4_on, {0: 16.0, 30: 10.0})])
    logits("frame", 175, [(e4, {0: 16.0, 30: 9.0}), (string7, {150: 16.0})])
    logits("offset", 175, [(e4_off, {0: 16.0})])
    articulations = 7 if bad_layout else 6
    logits("articulation", articulations, [(pick, {0: 16.0}), (legato, {1: 16.0})])

    def tensor(name, dims):
        return helper.make_tensor_value_info(name, TensorProto.FLOAT, dims)

    inputs = [tensor("conditioning", [1, 64]), tensor("features", [1, 8, 288, time])]
    outputs = [tensor("velocity", [1, time, 1]), tensor("contour", [1, time, 216])]
    outputs += [tensor(name, [1, time, 7, 25]) for name in ("frame", "offset", "onset")]
    outputs.append(tensor("articulation", [1, time, articulations]))
    graph = helper.make_graph(nodes, "choralim-contract-test", inputs, outputs, constants)
    model = helper.make_model(graph, ir_version=8, opset_imports=[helper.make_opsetid("", 17)])
    onnx.checker.check_model(model)
    onnx.save(model, path)


if __name__ == "__main__":
    directory = Path(__file__).parent
    make_model(directory / "static.onnx", 16)
    make_model(directory / "dynamic.onnx", "time")
    make_model(directory / "invalid-layout.onnx", 16, bad_layout=True)
    make_model(directory / "invalid-length.onnx", "time", bad_length=True)
