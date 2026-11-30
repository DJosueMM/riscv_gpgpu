#!/usr/bin/env python3
"""Snapshot/check modular system RTL for reuse (stdlib only).

Run --write ONLY after a fresh successful synthesis; default/--check is read-only.
This is byte-level provenance, not proof that a tool ran, succeeded, or produced
these artifacts from these sources. An intentionally rewritten manifest can bless
stale RTL. No signatures, tool attestation, or concurrent-writer protection are
provided. Stop synthesis/source writers while taking or checking a snapshot.

Public APIs: build_manifest(root=ROOT), write_manifest(root=ROOT,
manifest=DEFAULT_MANIFEST), check_manifest(root=ROOT, manifest=DEFAULT_MANIFEST).
All return a dict; validation failures raise ValidationError. Paths in manifests
are canonical repository-relative POSIX paths, never filesystem instructions.
The parser deliberately accepts only the generated non-ANSI port declaration
subset, not arbitrary Verilog. Python 3 only; no third-party dependencies.
"""

import argparse
from decimal import Decimal, InvalidOperation
import hashlib
import json
import math
import os
from pathlib import Path, PurePosixPath
import re
import stat
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
SCHEMA_VERSION = 1
GENERATOR = "scripts/modular_rtl_manifest.py"
RTL_DIR = "build/modular_smoke/system/solution1/syn/verilog"
DEFAULT_MANIFEST = "build/modular_smoke/system/rtl_manifest.json"
HEADER_DIR = "hls/src/modular"
REQUIRED_HEADERS = (
    "csr_bank.h", "csr_offsets.h", "lsu.h", "memory_protocol.h",
    "ready_valid.h", "response_router.h", "rv_core.h", "single_core_system.h",
)
FIXED_SOURCES = (
    "tests/hls/modular/system_smoke_top.cpp",
    "tests/hls/modular/system_smoke_top.h",
    "tests/hls/modular/run_smoke.tcl",
    "hls/config/modular_csr.json",
)
TOP = "modular_system_tick"
TARGET = {"part": "xck26-sfvc784-2LV-c", "clock_period_ns": 10, "top": TOP}
PROVENANCE_LIMIT = (
    "Byte snapshot only; does not prove synthesis/tool execution, success, or "
    "that artifacts were generated from these sources. Write only after fresh "
    "successful synthesis; stop concurrent writers. Not a signed attestation."
)

# Scalars and bool [0:0] both have width 1. Include every ap_vld explicitly.
EXPECTED_PORTS = {
    name: {"direction": direction, "width": width}
    for direction, entries in (
        ("INPUT", {
            "ap_clk": 1, "ap_rst": 1, "ap_start": 1,
            "hard_reset": 1, "csr_valid": 1, "csr_write": 1,
            "csr_address": 32, "csr_data": 32, "csr_strobes": 4,
            "instruction_valid": 1, "instruction": 32, "instruction_fault": 1,
            "memory_ready": 1, "response_valid": 1, "response": 128,
        }),
        ("OUTPUT", {
            "ap_done": 1, "ap_idle": 1, "ap_ready": 1,
            "csr_response": 35, "csr_response_ap_vld": 1,
            "fetch_valid": 1, "fetch_valid_ap_vld": 1,
            "fetch_address": 32, "fetch_address_ap_vld": 1,
            "memory_valid": 1, "memory_valid_ap_vld": 1,
            "memory_request": 160, "memory_request_ap_vld": 1,
            "response_ready": 1, "response_ready_ap_vld": 1,
            "irq": 1, "irq_ap_vld": 1,
            "irq_pending": 4, "irq_pending_ap_vld": 1,
            "status": 128, "status_ap_vld": 1,
        }),
    )
    for name, width in entries.items()
}


class ValidationError(ValueError):
    """Missing, unsafe, malformed, or stale provenance input."""


def _relative(value):
    if not isinstance(value, str) or not value or "\\" in value:
        raise ValidationError("invalid repository-relative path")
    path = PurePosixPath(value)
    if path.is_absolute() or ".." in path.parts or path.as_posix() != value:
        raise ValidationError("noncanonical/traversing path: " + value)
    if value == ".":
        raise ValidationError("file path cannot be '.'")
    return path


def _safe_path(root, relative, missing_leaf=False):
    """Check every component using lstat, including root's ancestors."""
    relative = _relative(relative)
    root = Path(os.path.abspath(root))  # Do NOT resolve away symlinks.
    path = root.joinpath(*relative.parts)
    for component in (*reversed(path.parents), path):
        try:
            mode = component.lstat().st_mode
        except FileNotFoundError as exc:
            if missing_leaf and component == path:
                return path
            raise ValidationError("missing path: " + str(component)) from exc
        if stat.S_ISLNK(mode):
            raise ValidationError("symlink forbidden: " + str(component))
        if component != path and not stat.S_ISDIR(mode):
            raise ValidationError("not a directory: " + str(component))
    return path


def _read(root, relative):
    path = _safe_path(root, relative)
    if not stat.S_ISREG(path.lstat().st_mode):
        raise ValidationError("not a regular file: " + relative)
    return path.read_bytes()


def _inventory(root, directory, suffixes, recursive=False):
    path = _safe_path(root, directory)
    if not path.is_dir():
        raise ValidationError("not a directory: " + directory)
    result = []
    for entry in sorted(path.iterdir()):
        relative = directory + "/" + entry.name
        _safe_path(root, relative)  # Reject even dangling/non-asset symlinks.
        if entry.is_dir():
            if entry.suffix in suffixes:
                raise ValidationError("asset/header is a directory: " + relative)
            if recursive:
                result.extend(_inventory(root, relative, suffixes, True))
        elif entry.suffix in suffixes:
            result.append(relative)
    return result


def _sha(data):
    return hashlib.sha256(data).hexdigest()


def parse_top(data):
    """Validate target metadata and exact non-ANSI top ports; return port dict."""
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise ValidationError("top RTL is not UTF-8") from exc
    text = re.sub(r"/\*.*?\*/|//[^\n]*", " ", text, flags=re.S)
    metadata = re.findall(r'\bCORE_GENERATION_INFO\s*=\s*"([^"\n]*)"', text)
    if len(metadata) != 1:
        raise ValidationError("missing/duplicate generated target metadata")
    for field, expected in (("HLS_INPUT_PART", TARGET["part"]),
                            ("HLS_INPUT_CLOCK", "10")):
        values = re.findall(r"(?:[,{])" + field + r"=([^,}]+)", metadata[0])
        if len(values) != 1:
            raise ValidationError("missing/duplicate target field: " + field)
        try:
            matches = (Decimal(values[0]) == Decimal(expected) if field.endswith("CLOCK")
                       else values[0] == expected)
        except InvalidOperation:
            matches = False
        if not matches:
            raise ValidationError("wrong generated target field: " + field)
    modules = re.findall(r"\bmodule\b", text)
    match = re.search(r"\bmodule\s+" + TOP + r"\s*\(([^()]*)\)\s*;(.*?)\bendmodule\b",
                      text, re.S)
    if len(modules) != 1 or len(re.findall(r"\bendmodule\b", text)) != 1 or not match:
        raise ValidationError("expected one non-ANSI module " + TOP)
    header, body = match.groups()
    names = [name.strip() for name in header.split(",")]
    if (any(not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_$]*", name) for name in names)
            or len(set(names)) != len(names)):
        raise ValidationError("malformed/duplicate top port list")
    # Conditional declarations and expression/parameter widths are unsupported.
    if "`" in body:
        raise ValidationError("preprocessor directives inside top are unsupported")
    ports = {}
    declarations = list(re.finditer(r"\b(input|output|inout)\b([^;]*);", body))
    if len(declarations) != len(re.findall(r"\b(?:input|output|inout)\b", body)):
        raise ValidationError("unterminated top port declaration")
    for declaration in declarations:
        direction, tail = declaration.groups()
        parsed = re.fullmatch(
            r"\s*(?:(?:wire|reg)\s+)?(?:\[\s*([0-9]+)\s*:\s*0\s*\]\s*)?"
            r"([A-Za-z_][A-Za-z0-9_$]*)\s*", tail)
        if not parsed:
            raise ValidationError("unsupported/malformed top port declaration")
        msb, name = parsed.groups()
        if name in ports:
            raise ValidationError("duplicate top port declaration: " + name)
        ports[name] = {"direction": direction.upper(),
                       "width": int(msb) + 1 if msb is not None else 1}
    if set(names) != set(ports) or ports != EXPECTED_PORTS:
        raise ValidationError("top port contract mismatch (including ap_vld ports)")
    return ports


def build_manifest(root=ROOT):
    """Take a deterministic byte snapshot; this never invokes synthesis."""
    headers = _inventory(root, HEADER_DIR, {".h"})
    required = {HEADER_DIR + "/" + name for name in REQUIRED_HEADERS}
    if not required.issubset(headers):
        raise ValidationError("missing required modular headers: " +
                              ", ".join(sorted(required - set(headers))))
    sources = {name: _sha(_read(root, name))
               for name in sorted(set(headers) | set(FIXED_SOURCES))}
    artifacts = {name: _read(root, name)
                 for name in _inventory(root, RTL_DIR, {".v", ".dat"}, True)}
    top_path = RTL_DIR + "/" + TOP + ".v"
    if top_path not in artifacts:
        raise ValidationError("missing generated top: " + top_path)
    ports = parse_top(artifacts[top_path])
    return {
        "schema_version": SCHEMA_VERSION,
        "provenance_limit": PROVENANCE_LIMIT,
        "target": dict(TARGET),
        "ports": ports,
        "generator": {"path": GENERATOR, "sha256": _sha(_read(root, GENERATOR))},
        "sources": sources,
        "artifacts": {name: _sha(data) for name, data in artifacts.items()},
    }


def _json(value):
    return json.dumps(value, sort_keys=True, indent=2, allow_nan=False) + "\n"


def _object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValidationError("duplicate manifest key: " + key)
        result[key] = value
    return result


def _bad_constant(value):
    raise ValidationError("non-JSON numeric constant: " + value)


def _float(value):
    number = float(value)
    if not math.isfinite(number):
        raise ValidationError("manifest numeric overflow")
    return number


def check_manifest(root=ROOT, manifest=DEFAULT_MANIFEST):
    """Read-only strict check; unknown keys, unsafe paths, drift all fail closed."""
    try:
        recorded = json.loads(_read(root, manifest), object_pairs_hook=_object,
                              parse_constant=_bad_constant, parse_float=_float)
    except (ValueError, RecursionError) as exc:
        raise ValidationError("malformed manifest JSON") from exc
    if not isinstance(recorded, dict):
        raise ValidationError("manifest must be an object")
    # Inventory paths are data only: never open a path supplied by the manifest.
    for section in ("sources", "artifacts"):
        if not isinstance(recorded.get(section), dict):
            raise ValidationError("manifest inventory must be an object: " + section)
        for name in recorded[section]:
            _relative(name)
    current = build_manifest(root)
    if _json(recorded) != _json(current):
        changed = sorted(key for key in set(recorded) | set(current)
                         if _json(recorded.get(key)) != _json(current.get(key)))
        raise ValidationError("manifest mismatch: " + ", ".join(changed))
    return current


def write_manifest(root=ROOT, manifest=DEFAULT_MANIFEST):
    """Atomically replace a snapshot, without attesting synthesis success."""
    if manifest == GENERATOR or manifest in FIXED_SOURCES:
        raise ValidationError("manifest must not overwrite provenance inputs")
    current = build_manifest(root)
    if manifest in current["sources"] or manifest in current["artifacts"]:
        raise ValidationError("manifest must not overwrite provenance inputs")
    if PurePosixPath(manifest).suffix != ".json":
        raise ValidationError("manifest must have .json suffix")
    path = _safe_path(root, manifest, missing_leaf=True)
    if path.exists() and not path.is_file():
        raise ValidationError("manifest is not a regular file")
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", newline="\n",
                                         dir=path.parent, delete=False) as stream:
            temporary = stream.name
            stream.write(_json(current))
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
    finally:
        if temporary is not None and os.path.exists(temporary):
            os.unlink(temporary)
    return current


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--write", action="store_true", help="snapshot after fresh successful synthesis")
    mode.add_argument("--check", action="store_true", help="read-only check (default)")
    parser.add_argument("--root", type=Path, default=ROOT, help="repository root (default: script location)")
    parser.add_argument("--manifest", default=DEFAULT_MANIFEST, help="canonical root-relative JSON path")
    args = parser.parse_args(argv)
    try:
        result = (write_manifest if args.write else check_manifest)(args.root, args.manifest)
    except (ValidationError, OSError, ValueError, RecursionError) as exc:
        print("FAIL: modular RTL manifest: " + str(exc), file=sys.stderr)
        return 1
    action = "snapshot written (NOT proof of synthesis)" if args.write else "check PASS"
    print(f"modular RTL manifest: {action}; {len(result['sources'])} sources, "
          f"{len(result['artifacts'])} artifacts, {len(result['ports'])} ports")
    return 0


if __name__ == "__main__":
    sys.exit(main())