#!/usr/bin/env python3
"""Local, unsigned routed-checkpoint packaging; never accesses a board.

Stop all source/build writers. Hashes establish consistency, not authenticity or
historical synthesis provenance. All manifest paths are data, never commands.
"""
import argparse
import hashlib
import importlib.util
import json
import math
import os
from pathlib import Path, PurePosixPath
import re
import stat
import sys
import xml.etree.ElementTree as ET

# Dynamic HLS-validator imports must not make --check write __pycache__ files.
sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parents[1]
BUILD = "build/modular_kv260"
OUT = "build/modular_package"
PROJECT = BUILD + "/project"
RUN = PROJECT + "/modular_kv260.runs/impl_1"
CHECKPOINT = RUN + "/modular_system_wrapper_routed.dcp"
PART = "xck26-sfvc784-2LV-c"
TOP = "modular_system_wrapper"
BIT = OUT + "/modular_kv260.bit"
BIN = BIT + ".bin"
PREPARED = OUT + "/input_snapshot.json"
MANIFEST = OUT + "/package_manifest.json"
SUMMARY = OUT + "/package_summary.txt"
GATES = OUT + "/gates.txt"
REPORTS = ("timing", "check_timing", "route_status", "drc", "utilization", "clocks")
LIMIT = ("Unsigned present-day byte binding only. Builder recorded no routed DCP hash; "
         "historical route-to-source provenance is NOT attested. No board, boot PS, "
         "DDR reservation, loaded image identity or runtime safety validation.")
OWNED = ("fpga/scripts/package_modular_kv260.tcl", "scripts/package_modular_kv260.py",
         "tests/test_package_modular_kv260.py", "docs/reproducibility/modular_package.md")


class PackageError(ValueError):
    """Missing, stale, unsafe or malformed package input."""


def require(condition, message):
    if not condition:
        raise PackageError(message)


def relative(value):
    require(type(value) is str and bool(value) and "\\" not in value, "invalid path")
    p = PurePosixPath(value)
    require(not p.is_absolute() and ".." not in p.parts and p.as_posix() == value
            and value != ".", "noncanonical/traversing path: " + value)
    return p


def path(root, name, missing=False):
    p = Path(os.path.abspath(root)).joinpath(*relative(name).parts)
    for component in (*reversed(p.parents), p):
        if missing and component == p and not component.exists():
            require(not component.is_symlink(), "symlink: " + str(component))
            break
        mode = component.lstat().st_mode
        require(not stat.S_ISLNK(mode), "symlink: " + str(component))
        if component != p:
            require(stat.S_ISDIR(mode), "not directory: " + str(component))
    return p


def read(root, name):
    p = path(root, name)
    require(stat.S_ISREG(p.lstat().st_mode), "not regular file: " + name)
    with p.open("rb") as stream:
        return stream.read()


def digest(data):
    return hashlib.sha256(data).hexdigest()


def record(root, name):
    data = read(root, name)
    return {"sha256": digest(data), "size": len(data)}


def object_pairs(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, "duplicate JSON key: " + key)
        result[key] = value
    return result


def load(root, name):
    def bad(value):
        raise PackageError("invalid JSON constant: " + value)
    return json.loads(read(root, name), object_pairs_hook=object_pairs, parse_constant=bad)


def encode(obj):
    return json.dumps(obj, indent=2, sort_keys=True, allow_nan=False) + "\n"


def write_new(root, name, text):
    # No overwrite: a prepared snapshot is immutable. Use a fresh output directory
    # for a new run; --check never creates directories or writes anything.
    with path(root, name, missing=True).open("x", encoding="utf-8") as stream:
        stream.write(text)


def inventory(root, directory):
    result = []
    for p in sorted(path(root, directory).iterdir()):
        name = p.relative_to(root).as_posix()
        path(root, name)
        if p.is_dir():
            result.extend(inventory(root, name))
        else:
            require(p.is_file(), "nonregular inventory entry: " + name)
            result.append(name)
    return result


def key_values(data):
    result = {}
    for line in data.decode("utf-8").splitlines():
        if not line.strip():
            continue
        key, sep, value = line.partition("=")
        require(sep and key and key not in result, "malformed/duplicate summary field")
        result[key] = value
    return result


def staged_inputs(root):
    recorded = {}
    for line in read(root, BUILD + "/inputs.sha256").decode("utf-8").splitlines():
        match = re.fullmatch(r"([0-9a-f]{64})[ \t]+([^\s]+)", line)
        require(match is not None, "malformed inputs.sha256 line")
        sha, name = match.groups()
        require(name not in recorded, "duplicate input: " + name)
        recorded[name] = sha
    names = {p[len(BUILD) + 1:] for p in inventory(root, BUILD + "/inputs")}
    names.add("repo:fpga/scripts/build_modular_kv260.tcl")
    require(set(recorded) == names, "recorded/staged inventory differs")
    sources = set()
    for name, sha in recorded.items():
        if name.startswith("repo:"):
            source = name[5:]
            staged = source
        else:
            relative(name)
            staged = BUILD + "/" + name
            if name.startswith("inputs/generated/") and name.count("/") == 2:
                source = "build/modular_smoke/system/solution1/syn/verilog/" + name.rsplit("/", 1)[1]
            elif name.startswith("inputs/physical/") and name.count("/") == 2:
                source = "fpga/rtl/" + name.rsplit("/", 1)[1]
            else:
                require(name == "inputs/rtl_manifest.json", "unexpected staged input: " + name)
                source = "build/modular_smoke/system/rtl_manifest.json"
        require(record(root, source)["sha256"] == sha == record(root, staged)["sha256"],
                "current/staged/recorded mismatch: " + name)
        sources.update((source, staged))
    require("inputs/physical/modular_kv260_wrapper.v" in recorded, "missing wrapper")
    return sources


def hls_check(root):
    # Explicit module path; works with Python -I without adding cwd to sys.path.
    filename = path(root, "scripts/modular_rtl_manifest.py")
    spec = importlib.util.spec_from_file_location("package_hls_manifest", filename)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.check_manifest(root=root)


def snapshot(root):
    sources = staged_inputs(root)
    hls = hls_check(root)
    sources.update(hls["sources"])
    sources.update(hls["artifacts"])
    sources.add(hls["generator"]["path"])
    sources.update(OWNED)
    summary = key_values(read(root, BUILD + "/summary.txt"))
    for key, expected in {"result": "PASS_IMPLEMENTED", "implementation": "PASS_ROUTED",
                          "part": PART, "board_access": "NONE", "control_base": "0xA0000000",
                          "memory_base": "0x60000000", "memory_limit": "0x63ffffff",
                          "routed_timing_coverage": "PASS", "drc_errors": "0"}.items():
        require(summary.get(key) == expected, "build summary requires " + key + "=" + expected)
    for key in ("WNS", "WHS"):
        value = float(summary[key])
        require(math.isfinite(value) and value >= 0, "build timing failed: " + key)
    require(read(root, BUILD + "/IMPLEMENT.PASS").strip() == b"PASS_IMPLEMENTED", "missing implementation PASS")
    project = ET.fromstring(read(root, PROJECT + "/modular_kv260.xpr"))
    runs = [e for e in project.iter("Run") if e.get("Id") == "impl_1"]
    require(len(runs) == 1 and runs[0].get("Part") == PART and
            runs[0].get("SynthRun") == "synth_1", "incorrect implementation run")
    project_files = inventory(root, PROJECT)
    require([p for p in project_files if p.endswith("_routed.dcp") and p.startswith(RUN + "/")]
            == [CHECKPOINT], "expected exactly one impl_1 routed checkpoint")
    for marker in (".route_design.end.rst", ".vivado.end.rst"):
        read(root, RUN + "/" + marker)
    require(not any(p.endswith(".error.rst") for p in project_files), "failed run marker")
    # Retain the actual project/source stage and run scripts, not an invented
    # build-time hash. Timestamp ordering is corroboration, not attestation.
    dcp_time = path(root, CHECKPOINT).stat().st_mtime_ns
    require(path(root, BUILD + "/inputs.sha256").stat().st_mtime_ns <= dcp_time <=
            path(root, BUILD + "/summary.txt").stat().st_mtime_ns, "impl/input/summary time order differs")
    xpr = read(root, PROJECT + "/modular_kv260.xpr").decode()
    for staged in sorted(sources):
        if staged.startswith(BUILD + "/inputs/") and staged.endswith((".v", ".dat")):
            require(staged[len(BUILD):] in xpr, "project does not reference staged source: " + staged)
    sentinel = load(root, "build/modular_sentinel_ddr/metadata.json")
    require(type(sentinel) is dict and sentinel.get("schema_version") == 1 and
            sentinel.get("data_base") == 0x60000000, "incorrect sentinel DDR metadata")
    for key, name in {"elf": "build/modular_sentinel_ddr/modular_sentinel.elf",
                      "hex": "build/modular_sentinel_ddr/modular_sentinel.hex",
                      "source": "tests/fpga/kernels/modular_sentinel.c",
                      "linker": "tests/fpga/kernels/modular_sentinel.ld"}.items():
        require(record(root, name)["sha256"] == sentinel["sha256"][key], "sentinel hash mismatch: " + key)
        sources.add(name)
    sources.update(project_files)
    sources.update(p for p in inventory(root, BUILD) if not p.startswith(PROJECT + "/")
                   and (p.endswith(".rpt") or p.endswith(".PASS") or p.endswith(".sha256")
                        or p in (BUILD + "/summary.txt", BUILD + "/modular_system.tcl")))
    sources.add("build/modular_sentinel_ddr/metadata.json")
    return {"schema_version": 1, "part": PART, "top": TOP,
            "control_base": "0xA0000000", "control_range": 65536,
            "memory_base": "0x60000000", "memory_limit": "0x63ffffff",
            "route_binding": {"path": CHECKPOINT, **record(root, CHECKPOINT),
                              "scope": "captured_at_prepare_not_at_build"},
            "historical_route_source_attested": False, "provenance_limit": LIMIT,
            "board_operation_approved": False, "runtime_approval": False,
            "files": {p: record(root, p) for p in sorted(sources)}}


def prepared(root):
    saved = load(root, PREPARED)
    require(type(saved) is dict and "route_binding" in saved, "missing route artifact binding")
    require(encode(saved) == encode(snapshot(root)), "prepared inputs changed or malformed snapshot")
    require(read(root, OUT + "/modular_kv260.bif").decode() == bif_text(root), "BIF changed")
    return saved


def bit_payload(data):
    """Parse the Xilinx tagged .bit header; reject truncation/trailing bytes."""
    offset = 0

    def take(n):
        nonlocal offset
        require(offset + n <= len(data), "truncated .bit")
        value = data[offset:offset + n]
        offset += n
        return value

    def integer(n):
        return int.from_bytes(take(n), "big")

    require(take(integer(2)) == bytes.fromhex("0ff00ff00ff00ff000"), "incorrect .bit magic")
    require(integer(2) == 1, "incorrect .bit tag marker")
    fields = {}
    for tag in b"abcd":
        require(take(1) == bytes([tag]), "incorrect .bit field order")
        value = take(integer(2))
        require(value.endswith(b"\0") and len(value) > 1, "invalid .bit header field")
        fields[chr(tag)] = value[:-1].decode("ascii")
    require(take(1) == b"e", "missing .bit payload")
    payload = take(integer(4))
    require(offset == len(data) and len(payload) >= 1024 and len(payload) % 4 == 0,
            "invalid .bit payload size/trailing bytes")
    require(payload.startswith(b"\xff" * 4) and b"\xaa\x99\x55\x66" in payload[:1024],
            "missing configuration sync")
    require(fields["b"].lower() in (PART.lower(), "xck26"), "incorrect .bit device")
    require(fields["a"].split(";", 1)[0] == TOP, "incorrect .bit design")
    return payload


def gates(root):
    values = key_values(read(root, GATES))
    expected = {"part", "top", "WNS", "WHS", "routable_nets", "fully_routed_nets",
                "routing_errors", "drc_errors", "drc_findings", "blackboxes", "coverage"}
    require(set(values) == expected, "incorrect/missing gate metadata")
    require(values["part"] == PART and values["top"] == TOP and values["coverage"] == "PASS",
            "part/top/coverage gate failed")
    for key in ("WNS", "WHS"):
        value = float(values[key])
        require(math.isfinite(value) and value >= 0, "timing gate failed")
    for key in ("routing_errors", "drc_errors", "blackboxes"):
        require(values[key] == "0", key + " gate failed")
    require(int(values["routable_nets"]) > 0 and
            values["routable_nets"] == values["fully_routed_nets"], "route gate failed")
    require(int(values["drc_findings"]) >= 0, "invalid DRC count")
    return values


def summary_text(bin_sha):
    # Existing offline checker requires result=PASS_IMPLEMENTED, not PASS_PACKAGED.
    return ("result=PASS_IMPLEMENTED\npackage_result=PASS_PACKAGED\nimplementation=PASS_ROUTED\n"
            "bitstream=GENERATED\npart=" + PART + "\ncontrol_base=0xA0000000\n"
            "memory_base=0x60000000\nmemory_limit=0x63ffffff\nbitstream_sha256=" + bin_sha +
            "\nboard_access=NONE\nruntime_approval=false\nboard_operation_approved=false\n"
            "historical_route_source_attested=false\n")


def package(root):
    saved = prepared(root)
    payload = bit_payload(read(root, BIT))
    binary = read(root, BIN)
    # Bootgen -process_bitstream bin reverses each 32-bit word for FPGA manager.
    swapped = b"".join(payload[i:i + 4][::-1] for i in range(0, len(payload), 4))
    require(binary == swapped, "BIN is not the word-swapped .bit configuration payload")
    report_paths = [OUT + "/" + name + ".rpt" for name in REPORTS]
    for name in report_paths:
        require(len(read(root, name)) > 0, "empty report: " + name)
    gate = gates(root)
    require(read(root, SUMMARY).decode() == summary_text(digest(binary)), "package summary differs")
    artifacts = [PREPARED, BIT, BIN, GATES, SUMMARY, OUT + "/modular_kv260.bif"] + report_paths
    return {"schema_version": 1, "result": "PASS_PACKAGED", "inputs": saved,
            "route_binding": saved["route_binding"], "gates": gate,
            "bitstream_sha256": digest(binary), "bin_format": "32bit_word_swapped_bit_payload",
            "runtime_approval": False, "board_operation_approved": False,
            "files": {p: record(root, p) for p in artifacts}}


def prepare(root):
    current = snapshot(root)
    directory = Path(root) / OUT
    if not directory.exists():
        directory.mkdir(parents=True)
    path(root, OUT)
    write_new(root, PREPARED, encode(current))
    write_new(root, OUT + "/modular_kv260.bif", bif_text(root))
    return current


def bif_text(root):
    # BIF filenames are not shell commands; reject syntax-bearing root names.
    filename = str(Path(root) / BIT)
    require(re.fullmatch(r"/[A-Za-z0-9_./-]+", filename) is not None, "unsafe BIF filename")
    return "all:\n{\n  [destination_device=pl] " + filename + "\n}\n"


def finalize(root):
    prepared(root)
    # Validate binary and gate evidence before publishing a PASS summary.
    gates(root)
    payload = bit_payload(read(root, BIT))
    binary = read(root, BIN)
    require(binary == b"".join(payload[i:i + 4][::-1] for i in range(0, len(payload), 4)),
            "BIN payload mismatch")
    for name in REPORTS:
        require(read(root, OUT + "/" + name + ".rpt"), "missing/empty report")
    write_new(root, SUMMARY, summary_text(digest(binary)))
    result = package(root)
    write_new(root, MANIFEST, encode(result))
    return result


def check(root):
    recorded = load(root, MANIFEST)
    require(type(recorded) is dict and "route_binding" in recorded, "missing route artifact binding")
    require(encode(recorded) == encode(package(root)), "package manifest mismatch/tamper")
    return recorded


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    for name in ("prepare", "finalize", "check"):
        mode.add_argument("--" + name, action="store_true")
    parser.add_argument("--root", type=Path, default=ROOT, help="repository root (fixture support)")
    args = parser.parse_args(argv)
    try:
        action = prepare if args.prepare else finalize if args.finalize else check
        result = action(Path(os.path.abspath(args.root)))
        print(encode({"result": "PASS_PREPARED" if args.prepare else "PASS_PACKAGED",
                      "route_binding": result["route_binding"], "runtime_approval": False}).strip())
        return 0
    except (OSError, ValueError, KeyError, TypeError, RecursionError, ET.ParseError) as error:
        print("MODULAR_PACKAGE_FAIL: " + str(error), file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())