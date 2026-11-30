#!/usr/bin/env python3
"""Read-only, offline package consistency checks; never authorizes board use."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import stat


BASE = 0x60000000
LIMIT = 0x63FFFFFF
CONTROL = 0xA0000000
MAX_ADDRESS = 0xFFFFFFFF
EXPECTED_IDS = {"id": 1296257793, "version": 65536, "caps": 31}
ASSERTIONS = (
    "exclusive_owner_confirmed", "boot_ps_configuration_verified",
    "fpga_image_identity_verified", "mapping_policy_verified",
    "transport_calls_bounded",
)


class ContractError(ValueError):
    """Unusable captured evidence or inconsistent contract."""


def read_capture(filename, binary=False):
    """Only explicit regular files, never pseudo-files, devices or symlinks."""
    path = Path(os.path.abspath(filename))
    if path.parts[1:2] in [("proc",), ("sys",), ("dev",)]:
        raise ContractError("input must be a captured regular file outside /proc, /sys, /dev; no symlinks")
    for component in (*reversed(path.parents), path):
        if stat.S_ISLNK(component.lstat().st_mode):
            raise ContractError("input paths must not contain symlinks")
    if not stat.S_ISREG(path.lstat().st_mode):
        raise ContractError("input must be a regular file")
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, "rb") as stream:
        if not stat.S_ISREG(os.fstat(stream.fileno()).st_mode):
            raise ContractError("input changed or is not a regular file")
        if binary:
            digest = hashlib.sha256()
            size = 0
            for block in iter(lambda: stream.read(1024 * 1024), b""):
                size += len(block)
                digest.update(block)
            if not size:
                raise ContractError("bitstream file is empty")
            return digest.hexdigest()
        data = stream.read(1024 * 1024 + 1)
        if len(data) > 1024 * 1024:
            raise ContractError("capture exceeds 1 MiB")
        return data.decode("utf-8")


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ContractError(f"duplicate JSON key: {key}")
        result[key] = value
    return result


def load_json(filename):
    return json.loads(read_capture(filename), object_pairs_hook=unique_object,
                      parse_constant=lambda value: invalid(f"invalid JSON constant: {value}"))


def invalid(message):
    raise ContractError(message)


def keys(obj, expected, label):
    if type(obj) is not dict or set(obj) != set(expected):
        raise ContractError(f"{label}: exact keys required: {', '.join(sorted(expected))}")


def address(value):
    if type(value) is int:
        result = value
    elif type(value) is str and re.fullmatch(r"0[xX][0-9a-fA-F]+", value):
        result = int(value, 16)
    else:
        raise ContractError("address must be an integer or 0x-prefixed hex string (not boolean)")
    if not 0 <= result <= MAX_ADDRESS:
        raise ContractError("address outside unsigned 32-bit range")
    return result


def schema_one(obj):
    if type(obj.get("schema_version")) is not int or obj["schema_version"] != 1:
        raise ContractError("schema_version must be integer 1")


def overlaps(start, end):
    return start <= LIMIT and end >= BASE


def check_reserved(obj):
    keys(obj, {"schema_version", "ranges"}, "reserved-memory")
    schema_one(obj)
    if type(obj["ranges"]) is not list:
        raise ContractError("reserved-memory ranges must be a list")
    matching = []
    for item in obj["ranges"]:
        keys(item, {"base", "size", "no_map", "owner"}, "reserved range")
        start, size = address(item["base"]), address(item["size"])
        if not size or start + size - 1 > MAX_ADDRESS:
            raise ContractError("reserved range is zero sized or overflows")
        if type(item["no_map"]) is not bool or type(item["owner"]) is not str:
            raise ContractError("no_map must be boolean and owner must be string")
        if overlaps(start, start + size - 1):
            matching.append(item)
    if len(matching) != 1:
        raise ContractError("require one exact full-window reservation; overlaps, aliases and split coverage rejected")
    item = matching[0]
    if (address(item["base"]) != BASE or address(item["size"]) != LIMIT - BASE + 1
            or item["no_map"] is not True or item["owner"] != "modular_gpgpu"):
        raise ContractError("reservation must exactly cover 0x60000000..0x63ffffff, no_map=true, owner=modular_gpgpu")


def check_iomem(text):
    nodes = []
    stack = []
    siblings = {}
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip():
            continue
        match = re.fullmatch(r"( *)([0-9a-fA-F]+)-([0-9a-fA-F]+)\s*:\s*(\S.*?)\s*", line)
        if not match:
            raise ContractError(f"iomem line {number}: malformed range or indentation")
        indent = len(match[1])
        start, end = int(match[2], 16), int(match[3], 16)
        # Captured maps may contain unrelated physical ranges above 4 GiB.
        if start > end or end > 0xFFFFFFFFFFFFFFFF or (start == end == 0):
            raise ContractError(f"iomem line {number}: reversed, overflowing or redacted zero addresses")
        while stack and nodes[stack[-1]][0] >= indent:
            stack.pop()
        parent = stack[-1] if stack else None
        if parent is None and indent:
            raise ContractError(f"iomem line {number}: indented root")
        if parent is not None and not (nodes[parent][1] <= start <= end <= nodes[parent][2]):
            raise ContractError(f"iomem line {number}: child outside parent")
        index = len(nodes)
        nodes.append((indent, start, end, match[4].casefold(), parent))
        siblings.setdefault(parent, []).append((start, end))
        stack.append(index)
    for ranges in siblings.values():
        ordered = sorted(ranges)
        if any(right[0] <= left[1] for left, right in zip(ordered, ordered[1:])):
            raise ContractError("iomem overlapping sibling ranges/aliases")
    candidates = [i for i, (_, start, end, label, _) in enumerate(nodes)
                  if label == "reserved" and start <= BASE and end >= LIMIT]
    if len(candidates) != 1:
        raise ContractError("iomem requires one explicit enclosing Reserved node; System RAM alone or split coverage is insufficient")
    selected = candidates[0]
    allowed = {selected}
    parent = nodes[selected][4]
    while parent is not None:
        if nodes[parent][3] not in {"system ram", "reserved"}:
            raise ContractError("iomem reservation has a conflicting ancestor consumer")
        allowed.add(parent)
        parent = nodes[parent][4]
    for index, (_, start, end, _, _) in enumerate(nodes):
        if overlaps(start, end) and index not in allowed:
            raise ContractError("iomem conflicting nested consumer or overlapping range in target window")


def check_runtime(obj):
    expected = {"schema_version", "platform", "experimental_abi", "expected_ids",
                "control_base", "data_base", "data_limit", "cpu_mapping", "reset_policy",
                "bitstream_sha256", *ASSERTIONS}
    keys(obj, expected, "runtime contract")
    schema_one(obj)
    if obj["platform"] != "kv260_modular" or obj["experimental_abi"] is not True:
        raise ContractError("platform must be kv260_modular and experimental_abi must be true")
    keys(obj["expected_ids"], EXPECTED_IDS, "expected_ids")
    for name, value in EXPECTED_IDS.items():
        if address(obj["expected_ids"][name]) != value:
            raise ContractError(f"incorrect expected_ids.{name}")
    for name, value in (("control_base", CONTROL), ("data_base", BASE), ("data_limit", LIMIT)):
        if address(obj[name]) != value:
            raise ContractError(f"incorrect {name}")
    for name in ASSERTIONS:
        if obj[name] is not True:
            raise ContractError(f"{name} must be boolean true (self-reported, not observed)")
    if obj["cpu_mapping"] != "uncached":
        raise ContractError("cpu_mapping must be uncached; devmem or kernel_sync does not establish this")
    if obj["reset_policy"] != "startup_or_drained_only":
        raise ContractError("reset_policy must be startup_or_drained_only")
    return sha256_value(obj["bitstream_sha256"])


def sha256_value(value):
    if type(value) is not str or not re.fullmatch(r"[0-9a-fA-F]{64}", value):
        raise ContractError("bitstream_sha256 must be a 64-digit SHA-256 hex string")
    return value.lower()


def check_summary(text):
    summary = {}
    for line in text.splitlines():
        if not line.strip():
            continue
        name, sep, value = line.partition("=")
        name, value = name.strip(), value.strip()
        if not sep or not name or name in summary:
            raise ContractError("platform summary malformed or duplicate key")
        summary[name] = value
    # Report this primary current-build blocker even before other required fields.
    if summary.get("bitstream") == "NOT_REQUESTED":
        raise ContractError("No bitstream generated; platform build not deployable")
    for name, value in (("result", "PASS_IMPLEMENTED"), ("implementation", "PASS_ROUTED"),
                        ("bitstream", "GENERATED"), ("part", "xck26-sfvc784-2LV-c")):
        if summary.get(name) != value:
            raise ContractError(f"platform summary requires {name}={value}")
    for name, value in (("control_base", CONTROL), ("memory_base", BASE), ("memory_limit", LIMIT)):
        if address(summary.get(name)) != value:
            raise ContractError(f"platform summary incorrect {name}")
    return sha256_value(summary.get("bitstream_sha256"))


def main(argv=None):
    parser = argparse.ArgumentParser(description=(
        "Read-only OFFLINE captured package contract check. Never accesses a board; "
        "exit 0 is NOT deployment approval or proof of safety."))
    for option in ("iomem", "reserved-memory-json", "platform-summary", "runtime-contract-json"):
        parser.add_argument("--" + option, required=True, metavar="FILE", help="explicit captured regular file")
    parser.add_argument("--bitstream", metavar="FILE", help="explicit nonempty artifact, hashed only; missing blocks")
    args = parser.parse_args(argv)
    blockers = []
    results = {}
    checks = (
        ("iomem", lambda: check_iomem(read_capture(args.iomem))),
        ("reserved_memory", lambda: check_reserved(load_json(args.reserved_memory_json))),
        ("platform_summary", lambda: check_summary(read_capture(args.platform_summary))),
        ("runtime_contract", lambda: check_runtime(load_json(args.runtime_contract_json))),
        ("bitstream", lambda: read_capture(args.bitstream, binary=True) if args.bitstream
         else invalid("Missing --bitstream; no deployment artifact supplied")),
    )
    for name, check in checks:
        try:
            results[name] = check()
        except (OSError, ValueError, RecursionError) as error:
            blockers.append(f"{name}: {error}")
    if all(name in results for name in ("platform_summary", "runtime_contract", "bitstream")):
        if len({results[name] for name in ("platform_summary", "runtime_contract", "bitstream")}) != 1:
            blockers.append("bitstream SHA-256 mismatch between supplied artifact, summary and runtime contract")
    print(json.dumps({
        "status": "BLOCKED" if blockers else "OFFLINE_CONTRACT_CONSISTENT",
        "blockers": blockers,
        "hardware_validation_required": True,
        "board_operation_approved": False,
        "runtime_assertions": "self-reported, not observed or independently verified; never proof",
        "scope": "captured package consistency only; hashes do not authenticate provenance, parse .bit format, or identify the loaded FPGA image",
    }, indent=2))
    return 1 if blockers else 0


if __name__ == "__main__":
    raise SystemExit(main())