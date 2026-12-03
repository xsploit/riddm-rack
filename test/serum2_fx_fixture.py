"""Build a native Serum 2 FX comparison fixture or measure isolated Bode sidebands.

Use the probe's dump operation to obtain an empty component state from the
installed product. Factory module presets can be inspected using the same
read_state() function. Generated fixture states stay local to the test host.
"""

import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import tempfile

import cbor2
import numpy as np
import zstandard


def read_state(path):
    data = Path(path).read_bytes()
    if data[:9] != b"XferJson\0":
        raise ValueError("Expected a Serum 2 state or module preset")
    header_end = 17 + struct.unpack_from("<Q", data, 9)[0]
    header = json.loads(data[17:header_end])
    size, codec = struct.unpack_from("<II", data, header_end)
    compressed = data[header_end + 8:]
    if codec != 2 or hashlib.md5(compressed).hexdigest() != header["hash"]:
        raise ValueError("Unrecognized or damaged state payload")
    raw = zstandard.decompress(compressed, max_output_size=size)
    if len(raw) != size:
        raise ValueError("Unexpected state size")
    return header, cbor2.loads(raw)


def write_fixture(initial, output, effects, rack=0):
    header, body = read_state(initial)
    if body.get("product") != "Serum2FX" or not isinstance(effects, list):
        raise ValueError("Expected an FX processor state and a list of modules")
    body[f"FXRack{rack}"]["FX"] = effects
    raw = cbor2.dumps(body)
    compressed = zstandard.compress(raw)
    header["hash"] = hashlib.md5(compressed).hexdigest()
    metadata = json.dumps(header, separators=(",", ":")).encode("utf-8")
    Path(output).write_bytes(b"XferJson\0" + struct.pack("<Q", len(metadata)) + metadata
                             + struct.pack("<II", len(raw), 2) + compressed)


def measure_bode(probe, dll, rate):
    with tempfile.TemporaryDirectory(prefix="bode-native-") as name:
        root = Path(name)
        initial, fixture = root / "initial.bin", root / "bode.bin"
        source, result = root / "stereo.f32", root / "render.f32"
        subprocess.run([probe, "dump", dll, initial], check=True)
        amplitude = 10. ** (-12. / 20.)
        tone = amplitude * np.sin(np.arange(2 * rate) * (2. * np.pi * 1000. / rate))
        np.column_stack((tone, tone)).astype("<f4").tofile(source)
        cases = [
            (-100., 100., (1., 0., 1., 0.)),
            (100., 100., (0., 1., 0., 1.)),
            (0., 100., (1., 0., 0., 1.)),
            (0., 50., (.75, .25, .25, .75)),
            (50., 100., (.5, .5, 0., 1.)),
            (0., 0., (.5, .5, .5, .5)),
        ]
        for direction, width, expected in cases:
            params = dict(kParamWet=100., kParamShift=100., kParamRange=100.,
                          kParamFeedback=0., kParamBlur=0., kParamOutputMix=direction,
                          kParamOutputWidth=width)
            write_fixture(initial, fixture, [{"type": 10, "FXBode": {"plainParams": params}}])
            subprocess.run([probe, "render", dll, fixture, source, result, str(rate), "120"], check=True)
            samples = np.fromfile(result, dtype="<f4").reshape(-1, 2)
            spectrum = abs(np.fft.rfft(samples[-rate:], axis=0)) * 2. / rate
            measured = spectrum[[900, 1100], :].T.ravel() / amplitude
            if not np.allclose(measured, expected, atol=.012, rtol=0.):
                raise RuntimeError(f"Unexpected sidebands at {direction=}, {width=}: {measured}")
            print(f"{rate} Hz  dir {direction:+5.0f}%  width {width:3.0f}%  "
                  f"L down/up {measured[0]:.5f}/{measured[1]:.5f}  "
                  f"R down/up {measured[2]:.5f}/{measured[3]:.5f}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    pack = commands.add_parser("pack", help="Replace one rack's module list using a JSON array")
    pack.add_argument("initial", type=Path)
    pack.add_argument("modules_json", type=Path)
    pack.add_argument("output", type=Path)
    pack.add_argument("--rack", type=int, choices=(0, 1, 2), default=0)
    bode = commands.add_parser("bode", help="Measure native sideband amplitudes")
    bode.add_argument("probe", type=Path)
    bode.add_argument("dll", type=Path)
    bode.add_argument("--rate", type=int, default=48000)
    args = parser.parse_args()
    if args.command == "pack":
        write_fixture(args.initial, args.output, json.loads(args.modules_json.read_text()), args.rack)
    else:
        measure_bode(args.probe.resolve(), args.dll, args.rate)
