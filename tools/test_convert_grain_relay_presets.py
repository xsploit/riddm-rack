"""Verify a generated factory bank against named source patches and SDK metadata."""

import argparse
from pathlib import Path

from convert_grain_relay_presets import (
    RACK, RACK_MAGIC, RELAY, Converter, RackSchema,
    component_chunk, float32, state_values,
)


def verify(source_bank: Path, output_bank: Path, schema: RackSchema):
    converter = Converter(schema, RELAY, RACK)
    paths = sorted(path.relative_to(source_bank) for path in source_bank.rglob("*.vstpreset"))
    assert len(paths) == 77
    assert set(paths) == {path.relative_to(output_bank) for path in output_bank.rglob("*.vstpreset")}

    states = {}
    source_states = {}
    for path in paths:
        output = (output_bank / path).read_bytes()
        source = (source_bank / path).read_bytes()
        state = state_values(component_chunk(output, schema.class_id), RACK_MAGIC, {schema.version})
        original = converter.read_source(source)
        states[path.stem] = state
        source_states[path.stem] = original
        assert state[converter.no_order] == 1.0  # Rack mix is not the fixed OTT order sentinel.
        assert all(state[param] == original[param] for param in converter.effects)
        shared_orders = [module.order for module in converter.modules if module.order != converter.no_order]
        assert sorted(shared_orders, key=lambda i: (original[i], i)) == sorted(shared_orders, key=lambda i: state[i])

    param = converter.ids
    mm01 = states["SW - MM 01"]
    assert mm01[param["mixedReturnSource"]] == float32(2 / 7)
    assert mm01[param["sweeperFreqCvSource"]] == float32(1 / 3)
    assert mm01[param["echoFilterCvSource"]] == float32(2 / 3)
    assert mm01[param["bvVocoder"]] == 1.0
    assert mm01[param["sweeperWet"]] == 0.0
    assert mm01[param["shapeA"]] == 0.0 and mm01[param["rateA"]] == float32(64 / 127)
    assert mm01[param["shapeB"]] == float32(20 / 31) and mm01[param["rateB"]] == float32(110 / 127)
    assert mm01[param["syncA"]] == 0.0 and mm01[param["syncB"]] == 1.0
    assert mm01[param["modOnA"]] == 1.0 and mm01[param["modOnB"]] == 1.0
    marked = {name for name, state in states.items() if state[param["soundSource"]]}
    assert marked == {"SW - MM 01", "SW - MM 01 (Stereo approximation)"}
    for name in marked:
        assert any(((round(states[name][row] * (1 << 17)) & 8191) == ((1 << 10) + param["rateB"] + 1))
                   for row in converter.route_parameters)

    mm02 = states["SW - MM 02"]
    assert mm02[param["bvEnabled"]] == 0.0
    assert mm02[param["roomMix"]] == float32(24 / 127)
    assert mm02[param["roomDecay"]] == float32(17 / 127)
    assert mm02[schema.macros[2]] == float32(42 / 127)
    assert mm02[schema.macros[4]] == 0.0
    routes = {}
    for row in converter.route_parameters:
        selector = round(mm02[row] * (1 << 17))
        if not selector:
            break
        target_id = (selector & 1023) - 1
        routes[converter.relay_names[target_id]] = ((selector >> 10) & 7, (selector >> 13) & 7,
                                                    round(mm02[row + 1] * (1 << 23)) - 128,
                                                    round(mm02[row + 2] * (1 << 23)) - 128)
    assert routes == {"bvEnabled": (4, 4, 2, 1), "roomMix": (2, 0, 0, 74), "roomDecay": (2, 0, 0, 54)}
    assert all(mm02[row] == 0.0 for row in converter.route_parameters[3:])

    mm07 = states["SW - MM 07"]
    assert mm07[param["screamEnabled"]] == source_states["SW - MM 07"][param["screamEnabled"]]
    assert mm07[param["bvEnabled"]] == .5
    assert mm07[schema.macros[4]] == 1.0
    print("PASS all 77 names, shared settings, insert rankings, and representative exact macro/CV fields")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("defaults", type=Path)
    parser.add_argument("metadata", type=Path)
    args = parser.parse_args()
    verify(args.source, args.output, RackSchema.load(args.metadata, args.defaults))
