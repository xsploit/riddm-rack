"""Build a Riddm Rack factory bank from Grain Relay VST3 component states."""

import argparse
from collections import Counter
from dataclasses import dataclass
import json
import math
from pathlib import Path
import struct
import sys


RACK = Path(__file__).resolve().parents[1]
RELAY = RACK.with_name("GrainRelay")
sys.path.insert(0, str(RELAY / "tools"))
from import_patch import preset_bytes, read_preset_configuration, read_specs, write_atomic


FILE_HEADER = struct.Struct("<4sI32sQ")
STATE_HEADER = struct.Struct("<III")
CHUNK = struct.Struct("<4sQQ")
RACK_MAGIC = 0x4B525852
RACK_VERSION = 4
RACK_STATE_VERSIONS = {4, 5}
ROUTE_COUNT = 11
SELECTOR_SCALE = 1 << 17
TARGET_MASK = (1 << 10) - 1
RANGE_SCALE = 1 << 23
RANGE_BIAS = 128
MACRO_SOURCES = ("rackRotary1", "rackRotary2", "rackRotary3", "rackRotary4",
                 "rackSwitch1", "rackSwitch2", "modWheel")
CV_SOURCES = ("Unplugged", "Mod A", "Mod B", "Filter envelope")
CV_DESTINATIONS = ("sweeperFreqCvSource", "echoFilterCvSource", "echoTriggerCvSource",
                   "echoRollCvSource", "echoDelayCvSource")
CV_LANE_PARAMETERS = tuple(tuple(f"{stem}{side}" for stem in ("shape", "rate", "sync", "oneShot", "modOn"))
                           for side in "AB")
CV_RATE_MACRO_PARAMETERS = ("riffMacroEnabled", "riffMacroMin", "riffMacroMax", "riffMacro")
RETURN_STAGES = ("None", "RV7000 Room", "Sweeper", "MClass EQ 1", "MClass EQ 2",
                 "MClass EQ 3", "MClass EQ 4", "MClass EQ 5")


@dataclass(frozen=True)
class Module:
    power: int
    order: int
    controls: tuple[int, ...]


@dataclass(frozen=True)
class RackSchema:
    class_id: str
    defaults: tuple[float, ...]
    steps: dict[int, int]
    modules: tuple[Module, ...]
    macros: tuple[int, ...]
    version: int

    @classmethod
    def load(cls, metadata: Path, state: Path):
        data = state.read_bytes()
        defaults = state_values(data, RACK_MAGIC, RACK_STATE_VERSIONS)
        _, version, _ = STATE_HEADER.unpack_from(data)
        class_id = ""
        steps = {}
        modules = []
        macros = []
        for line in metadata.read_text(encoding="utf-8-sig").splitlines():
            kind, *data = line.split("\t")
            if kind == "class":
                class_id, = data
                if len(class_id) != 32 or any(c not in "0123456789ABCDEF" for c in class_id):
                    raise ValueError("invalid Rack processor class ID")
            elif kind == "param":
                param_id, count = map(int, data)
                steps[param_id] = count
            elif kind == "module":
                power, order, *ranges = map(int, data)
                if len(ranges) % 2:
                    raise ValueError("incomplete Rack parameter range")
                controls = {power}
                for first, last in zip(ranges[::2], ranges[1::2]):
                    controls.update(range(first, last + 1))
                modules.append(Module(power, order, tuple(sorted(controls))))
            elif kind == "macro":
                macro, = map(int, data)
                macros.append(macro)
            else:
                raise ValueError(f"unknown Rack metadata line {line!r}")
        if not class_id or not modules or len(macros) != 8 or not steps:
            raise ValueError("incomplete Rack metadata")
        if any(not 0 <= param_id < len(defaults) or count < 0 for param_id, count in steps.items()):
            raise ValueError("invalid Rack parameter ID or detent count")
        if any(macro not in steps for macro in macros):
            raise ValueError("missing Rack macro registration")
        return cls(class_id, defaults, steps, tuple(modules), tuple(macros), version)


def state_values(data: bytes, magic: int, versions: set[int]) -> tuple[float, ...]:
    if len(data) < STATE_HEADER.size:
        raise ValueError("truncated component state")
    actual, version, count = STATE_HEADER.unpack_from(data)
    if actual != magic or version not in versions or count == 0:
        raise ValueError("unexpected component state schema")
    if len(data) != STATE_HEADER.size + count * 4:
        raise ValueError("component state count differs from its byte length")
    values = struct.unpack_from(f"<{count}f", data, STATE_HEADER.size)
    if any(not math.isfinite(value) for value in values):
        raise ValueError("non-finite component parameter")
    return values


def component_chunk(data: bytes, class_id: str) -> bytes:
    if len(data) < FILE_HEADER.size:
        raise ValueError("truncated VST3 preset")
    signature, version, uid, directory = FILE_HEADER.unpack_from(data)
    if signature != b"VST3" or version != 1 or uid != class_id.encode("ascii"):
        raise ValueError("unexpected VST3 preset format or processor class")
    if not FILE_HEADER.size <= directory <= len(data) - 8:
        raise ValueError("invalid VST3 chunk list offset")
    label, count = struct.unpack_from("<4sI", data, directory)
    if label != b"List" or count > (len(data) - directory - 8) // CHUNK.size:
        raise ValueError("invalid VST3 chunk list")
    matches = []
    for i in range(count):
        tag, start, length = CHUNK.unpack_from(data, directory + 8 + i * CHUNK.size)
        if tag == b"Comp":
            if not FILE_HEADER.size <= start <= directory or not 0 < length <= directory - start:
                raise ValueError("invalid VST3 component chunk bounds")
            matches.append(data[start:start + length])
    if len(matches) != 1:
        raise ValueError("expected exactly one VST3 component chunk")
    return matches[0]


def float32(value: float) -> float:
    return struct.unpack("<f", struct.pack("<f", value))[0]


def normalize(value: float, steps: int) -> float:
    value = float32(min(1.0, max(0.0, value)))
    if steps:
        return float32(math.floor(float32(value * steps) + 0.5) / steps)
    return value


class Converter:
    def __init__(self, schema: RackSchema, relay: Path, rack: Path):
        self.schema = schema
        self.relay_class, self.relay_magic, self.relay_version = read_preset_configuration(relay)
        self.relay_specs = read_specs(relay / "src/parameters.h")
        self.relay_names = tuple(self.relay_specs)
        rack_names = tuple(read_specs(rack / "shared/parameters.h"))
        if rack_names[:len(self.relay_names)] != self.relay_names:
            raise ValueError("Rack shared IDs drifted from the source bank's parameter IDs")
        self.no_order = len(rack_names)
        self.ids = {name: param_id for param_id, name in enumerate(self.relay_names)}
        self.modules = tuple(module for module in schema.modules if module.power < len(self.ids))
        self.effects = {param_id for module in self.modules for param_id in module.controls
                        if param_id in schema.steps and param_id < len(self.ids)}
        self.route_parameters = tuple(self.ids[f"rackRoute{index}"] for index in range(1, ROUTE_COUNT + 1))
        for index, field in enumerate(self.route_parameters, start=1):
            if (self.ids[f"rackMin{index}"], self.ids[f"rackMax{index}"]) != (field + 1, field + 2):
                raise ValueError("shared macro route fields are no longer consecutive")
        if any(module.power not in self.effects for module in self.modules):
            raise ValueError("one or more shared module power controls are absent in the Rack")

    def read_source(self, data: bytes) -> list[float]:
        chunk = component_chunk(data, self.relay_class)
        saved = state_values(chunk, self.relay_magic, {1, self.relay_version})
        if len(saved) > len(self.ids):
            raise ValueError("source preset contains unknown parameter IDs")
        _, version, _ = STATE_HEADER.unpack_from(chunk)
        raw = list(saved)
        if version == 1:
            delay = self.ids["delayEnabled"]
            reverb = self.ids["rv7Algorithm"]
            if delay < len(raw) and raw[delay] >= .5:
                raw[delay] = .5
            if reverb < len(raw) and raw[reverb] >= .5:
                raw[reverb] = 1 / 9
        values = [normalize(value, self.relay_specs[name].steps)
                  for name, value in zip(self.relay_names, raw)]
        values.extend(float32(self.relay_specs[name].initial) for name in self.relay_names[len(values):])
        return values

    def transfer_modules(self, source: list[float], result: list[float]) -> tuple[list[str], list[dict]]:
        for param_id in self.effects:
            result[param_id] = normalize(source[param_id], self.schema.steps[param_id])

        # Grain Relay's rank values can tie. Preserve the resulting engine order,
        # then place Rack-only modules after the shared inserts and leave them bypassed.
        ordered = [module for module in self.modules if module.order != self.no_order]
        extra = [module for module in self.schema.modules
                 if module.power >= len(source) and module.order != self.no_order]
        ordered.sort(key=lambda module: (source[module.order], module.order))
        for index, module in enumerate(ordered + extra):
            steps = self.schema.steps[module.order]
            if not index <= steps:
                raise ValueError("not enough Rack order positions for its insert list")
            result[module.order] = float32(index / steps)

        ordered.extend(module for module in self.modules if module.order == self.no_order)
        active = []
        powers = []
        for module in ordered:
            name = self.relay_names[module.power]
            steps = self.relay_specs[name].steps
            level = source[module.power]
            mode = "Bypass" if level == 0 else "Off" if steps == 2 and level == 1 else "On"
            if mode == "On":
                active.append(name)
            if mode != "Bypass":
                powers.append({"power": name, "mode": mode})
        return active, powers

    def transfer_routes(self, source: list[float], result: list[float], cv_targets: set[int]) -> tuple[list[dict], list[dict]]:
        for name, param_id in zip(MACRO_SOURCES[:-1], self.schema.macros):
            result[param_id] = normalize(source[self.ids[name]], self.schema.steps[param_id])
        transferred = []
        omitted = []
        for slot in self.route_parameters:
            selector = round(source[slot] * SELECTOR_SCALE)
            if not selector:
                break
            source_id = (selector >> 10) & 7
            target = (selector & TARGET_MASK) - 1
            kind = (selector >> 13) & 7
            if source_id >= len(MACRO_SOURCES) or not 0 <= target < len(source) or kind > 5:
                raise ValueError("invalid Grain Relay macro route selector")
            route = {"source": MACRO_SOURCES[source_id], "target": self.relay_names[target], "kind": kind,
                     "min": round(source[slot + 1] * RANGE_SCALE) - RANGE_BIAS,
                     "max": round(source[slot + 2] * RANGE_SCALE) - RANGE_BIAS,
                     "rounding_flag": bool(selector >> 16)}
            if target in self.effects or target in cv_targets:
                new_slot = self.route_parameters[len(transferred)]
                result[new_slot:new_slot + 3] = source[slot:slot + 3]
                transferred.append(route)
            else:
                omitted.append(route)
        return transferred, omitted

    def transfer_cv(self, source: list[float], result: list[float]) -> tuple[list[dict], set[int]]:
        connections = []
        lanes = set()
        for destination in CV_DESTINATIONS:
            selector = round(source[self.ids[destination]] * 3)
            if selector:
                connections.append({"destination": destination, "source": CV_SOURCES[selector]})
                if selector in (1, 2):
                    lanes.add(selector - 1)

        if not lanes:
            return connections, set()
        # These two source shapes are available in the Rack reference CV generator.
        for lane in lanes:
            shape = self.ids[CV_LANE_PARAMETERS[lane][0]]
            if round(source[shape] * 31) not in (0, 20):
                raise ValueError("unavailable shape for an imported Malström CV lane")

        result[self.ids["soundSource"]] = 1.0
        for key in (*CV_LANE_PARAMETERS[0], *CV_LANE_PARAMETERS[1], *CV_RATE_MACRO_PARAMETERS):
            param_id = self.ids[key]
            result[param_id] = source[param_id]
        targets = {self.ids[key] for lane in lanes for key in CV_LANE_PARAMETERS[lane]}
        if 1 in lanes:
            targets.update(self.ids[key] for key in CV_RATE_MACRO_PARAMETERS)
        return connections, targets

    def convert(self, data: bytes) -> tuple[bytes, dict]:
        source = self.read_source(data)
        result = list(self.schema.defaults)
        active, powers = self.transfer_modules(source, result)
        cv, cv_targets = self.transfer_cv(source, result)
        routes, omitted = self.transfer_routes(source, result, cv_targets)
        get = lambda name: source[self.ids[name]]
        mixed = round(get("mixedReturnSource") * (len(RETURN_STAGES) - 1))
        result[self.ids["mixedReturnSource"]] = get("mixedReturnSource")
        limits = []
        if cv_targets:
            limits.append("Imported Malström Mod A/B CV preserves saved shape and clock settings. Send the source MIDI notes to the Rack input to reproduce note-triggered phase resets.")
        if any(connection["source"] == "Filter envelope" for connection in cv):
            limits.append("The original Malström filter-envelope CV is unavailable in the standalone Rack.")
        if get("rvPlateGateExternal") > 0:
            limits.append("RV7000 Plate's external gate needs host routing and is unavailable as an imported Rack control.")
        if get("bvEnabled") == .5 and get("bvVocoder") > 0:
            limits.append("BV512 vocoder processing uses the Rack modulator input or the main stereo split. The synth's audio channels must be supplied by the host.")
        if any(route["source"] == "modWheel" for route in routes):
            limits.append("Live mod wheel routes carry over. The Rack initializes its MIDI wheel at the native default until it receives a MIDI value.")
        if omitted:
            limits.append("Macro routes to synth-only or unavailable controls were omitted.")
        report = {"active_effects_in_order": active, "non_bypassed_power_settings_in_order": powers,
                  "mixed_return_stage": RETURN_STAGES[mixed], "macro_routes": routes,
                  "omitted_macro_routes": omitted, "synth_cv_sources": cv, "imported_modulator_cv": bool(cv_targets), "limits": limits,
                  "audibly_dry_at_load": not powers, "contains_effect_settings": bool(powers or routes or cv)}
        # Grains, voice routing, performance state, output gain and the clean sub
        # have no role in a standalone audio effect. The Rack starts from real defaults.
        state = dict(enumerate(result))
        return preset_bytes(state, self.schema.class_id, RACK_MAGIC, self.schema.version), report


def convert_tree(converter: Converter, source: Path, bank: Path) -> dict:
    source = source.resolve(strict=True)
    bank = bank.resolve()
    if not source.is_dir() or source == bank or source in bank.parents or bank in source.parents:
        raise ValueError("source and destination must be distinct preset directories")
    files = sorted(path for path in source.rglob("*.vstpreset") if path.is_file())
    if not files:
        raise ValueError("no Grain Relay presets found")
    converted = []
    output = []
    for path in files:
        relative = path.relative_to(source)
        try:
            data, item = converter.convert(path.read_bytes())
        except ValueError as error:
            raise ValueError(f"{relative}: {error}") from error
        converted.append((bank / relative, data))
        output.append({"file": relative.as_posix(), **item})
    for path, data in converted:
        write_atomic(path, data)
    returns = Counter(item["mixed_return_stage"] for item in output if item["mixed_return_stage"] != "None")
    return {"presets": len(output), "active_effect_presets": sum(bool(item["active_effects_in_order"]) for item in output),
            "settings_or_routes_presets": sum(item["contains_effect_settings"] for item in output),
            "empty_or_dry_presets": sum(not item["contains_effect_settings"] for item in output),
            "presets_with_synth_cv": sum(bool(item["synth_cv_sources"]) for item in output),
            "presets_with_imported_modulator_cv": sum(item["imported_modulator_cv"] for item in output),
            "mixed_returns": dict(returns),
            "live_macro_routes": sum(len(item["macro_routes"]) for item in output),
            "omitted_macro_routes": sum(len(item["omitted_macro_routes"]) for item in output),
            "patches": output}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, help="verified Grain Relay Contents/Resources/Presets")
    parser.add_argument("output", type=Path, help="destination Riddm Rack factory bank")
    parser.add_argument("--defaults", type=Path, required=True, help="initial Rack state captured by RackPresetHost dump")
    parser.add_argument("--metadata", type=Path, required=True, help="UTF-8 metadata printed by RackPresetHost dump")
    parser.add_argument("--report", type=Path, required=True, help="JSON coverage and compatibility report")
    args = parser.parse_args()
    try:
        converter = Converter(RackSchema.load(args.metadata, args.defaults), RELAY, RACK)
        report = convert_tree(converter, args.input, args.output)
        write_atomic(args.report, (json.dumps(report, indent=2, ensure_ascii=False) + "\n").encode("utf-8"))
    except (OSError, ValueError, struct.error) as error:
        parser.exit(1, f"{error}\n")
    print(json.dumps({key: value for key, value in report.items() if key != "patches"}, indent=2))


if __name__ == "__main__":
    main()
