"""Extract the 32 exact control curves from the verified local Grain Relay bank."""

from argparse import ArgumentParser
from math import isfinite
from pathlib import Path
from struct import Struct, unpack_from


GRAIN_HEADER = Struct("<64siiifffi")
BAND_BYTES = Struct("<iiiifff256h").size * 17


def extract(data: bytes) -> bytes:
    magic, wave_count = unpack_from("<4sI", data)
    if magic != b"GRB1" or wave_count != 82:
        raise ValueError("Expected a Grain Relay GRB1 reference bank")
    offset = 8
    for _ in range(wave_count):
        name, _, _, _, _, _, _, samples = GRAIN_HEADER.unpack_from(data, offset)
        if not name[0] or name[-1] or not 1 <= samples <= 4_000_000:
            raise ValueError("Invalid grain header")
        offset += GRAIN_HEADER.size + BAND_BYTES + 2 * samples
    start = offset
    curve_count, = unpack_from("<I", data, offset)
    offset += 4
    if curve_count != 32:
        raise ValueError("Expected all 32 reference curves")
    for _ in range(curve_count):
        linear, bipolar, points = unpack_from("<III", data, offset)
        offset += 12
        if linear > 1 or bipolar > 1 or not 2 <= points <= 2048:
            raise ValueError("Invalid modulation curve header")
        previous = 0.0
        for _ in range(points):
            phase, value = unpack_from("<ff", data, offset)
            offset += 8
            if not isfinite(phase) or not isfinite(value) or not previous <= phase <= 64.0 or abs(value) > 2.0:
                raise ValueError("Invalid modulation curve knot")
            previous = phase
        if previous <= 0.0:
            raise ValueError("Invalid modulation curve period")
    if offset != len(data):
        raise ValueError("Unexpected bytes after reference curves")
    return b"RCV1" + data[start:]


def main() -> None:
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("bank", type=Path, help="Local verified Grain Relay Reference.grb")
    parser.add_argument("output", type=Path, help="Rack ImportedCv.grc asset")
    args = parser.parse_args()
    result = extract(args.bank.read_bytes())
    args.output.write_bytes(result)
    print(f"Saved 32 exact modulation curves ({len(result)} bytes) to {args.output}")


if __name__ == "__main__":
    main()
