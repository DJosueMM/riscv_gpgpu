#!/usr/bin/env python3
"""Independent freestanding Clang CUDA -> PTX checkpoint (no execution)."""

import argparse
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "tests/compiler/modular_cuda/vector_add.cu"
HEADER = SOURCE.with_name("minimal_cuda.h")
DEFAULT_COMPILER = "/usr/bin/clang-21"


class ValidationError(ValueError):
    pass


def sanitized_environment():
    # Allowlist rather than inheriting Vivado/CUDA include and library injection.
    return {"PATH": "/usr/bin:/bin", "LC_ALL": "C", "LANG": "C"}


def run(command):
    result = subprocess.run(command, env=sanitized_environment(), text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            check=False, timeout=120)
    if result.returncode:
        raise ValidationError(f"command failed ({result.returncode}): "
                              f"{shlex.join(command)}\n{result.stderr}")
    return result


def compiler_info(compiler):
    compiler = Path(compiler).absolute()
    if not compiler.is_file() or not os.access(compiler, os.X_OK):
        raise ValidationError(f"compiler is not executable: {compiler}")
    version = run([str(compiler), "--version"]).stdout.strip()
    targets = run([str(compiler), "--print-targets"]).stdout
    if "clang version" not in version or not re.search(r"^\s*nvptx64\s+-", targets, re.M):
        raise ValidationError("requires Clang with the nvptx64 backend")
    return str(compiler), version, targets


def compiler_command(compiler, source, output, pointer_bits=64):
    if pointer_bits not in (32, 64):
        raise ValidationError("pointer bits must be 32 or 64")
    return [str(compiler), "--cuda-device-only", "-x", "cuda", "-nocudainc",
            "-nocudalib", "--cuda-gpu-arch=sm_70", f"-m{pointer_bits}",
            "-std=c++17", "-fdeclspec", "-O2", "-S", str(source), "-o", str(output)]


def inspect_ptx(ptx, pointer_bits=64):
    """Structural checkpoint, not a PTX semantic verifier or core allowlist."""
    text = re.sub(r"/\*.*?\*/", "", ptx, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    if not re.search(r"^\s*\.version\s+\d+\.\d+\s*$", text, re.M):
        raise ValidationError("missing PTX version")
    if not re.search(r"^\s*\.target\s+sm_70\s*$", text, re.M):
        raise ValidationError("expected target sm_70")
    if not re.search(rf"^\s*\.address_size\s+{pointer_bits}\s*$", text, re.M):
        raise ValidationError("PTX address size does not match requested ABI")
    entries = re.findall(r"\.entry\s+(\w+)\s*\((.*?)\)\s*\{(.*?)\}", text, re.S)
    if len(entries) != 1 or entries[0][0] != "vector_add":
        raise ValidationError("expected exactly one vector_add .entry body")
    _, parameters, body = entries[0]
    widths = re.findall(r"\.param\s+\.u(32|64)\b", parameters)
    if widths != [str(pointer_bits)] * 3 + ["32"]:
        raise ValidationError("expected three pointer parameters and unsigned32 n")
    declarations = [p.strip() for p in parameters.split(",")]
    if len(declarations) != 4:
        raise ValidationError("expected exactly four parameter declarations")
    for index, declaration in enumerate(declarations):
        pointer = r"\s+\.ptr\s+\.align\s+1" if index < 3 else ""
        if not re.fullmatch(rf"\.param\s+\.u{widths[index]}{pointer}\s+\w+", declaration):
            raise ValidationError("unexpected checkpoint parameter declaration")
    inventory = Counter()
    for line in body.splitlines():
        match = re.match(r"\s*(?:@!?%\w+\s+)?([a-z][\w.]*)(?:\s+[^;]*)?;\s*$", line)
        if match:
            inventory[match[1]] += 1
    for register in ("%tid.x", "%ctaid.x", "%ntid.x"):
        if not re.search(rf"\bmov\.u32\s+%\w+,\s*{re.escape(register)}\s*;", body):
            raise ValidationError(f"missing actual special-register read: {register}")
    for opcode in ("ld.param.b32", "ld.global.b32", "st.global.b32", "add.s32", "ret"):
        if not inventory[opcode]:
            raise ValidationError(f"missing checkpoint opcode: {opcode}")
    if inventory["ld.global.b32"] != 2 or inventory["st.global.b32"] != 1:
        raise ValidationError("expected two global loads and one global store")
    if not any(op.startswith("setp.") for op in inventory) or not inventory["bra"]:
        raise ValidationError("missing n guard predicate/branch")
    return {"entry": "vector_add", "address_size": pointer_bits,
            "parameter_widths": [int(w) for w in widths],
            "special_registers": ["%tid.x", "%ctaid.x", "%ntid.x"],
            "opcode_inventory": dict(sorted(inventory.items())),
            "instruction_count": sum(inventory.values())}


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def build(output_dir, compiler=DEFAULT_COMPILER, pointer_bits=64):
    compiler, version, targets = compiler_info(compiler)
    output_dir = Path(output_dir).absolute()
    output_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="modular_cuda_") as temporary:
        temporary_ptx = Path(temporary) / "vector_add.ptx"
        command = compiler_command(compiler, SOURCE, temporary_ptx, pointer_bits)
        result = run(command)
        ptx_bytes = temporary_ptx.read_bytes()
        inspection = inspect_ptx(ptx_bytes.decode("utf-8"), pointer_bits)
    destination = output_dir / "vector_add.ptx"
    metadata = {
        "schema_version": 1, "stage": "cuda_frontend_to_ptx_only",
        "compiler": compiler, "compiler_version": version,
        "compiler_sha256": sha256(Path(compiler).read_bytes()),
        "compiler_targets": targets, "command": command,
        "environment": sanitized_environment(), "compiler_stderr": result.stderr,
        "inputs": {str(p.relative_to(ROOT)): sha256(p.read_bytes())
                   for p in (SOURCE, HEADER)},
        "ptx_sha256": sha256(ptx_bytes), "inspection": inspection,
        "first_bridge_launch_contract": {"grid": [1, 1, 1], "block": [4, 1, 1], "n": 4},
        "executed_on_gpu_or_fpga": False,
    }
    destination.write_bytes(ptx_bytes)
    (output_dir / "vector_add.meta.json").write_text(
        json.dumps(metadata, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return metadata


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", default=DEFAULT_COMPILER)
    parser.add_argument("--output-dir", type=Path, default=ROOT / "build/modular_cuda")
    parser.add_argument("--pointer-bits", type=int, choices=(32, 64), default=64,
                        help="32 is an explicit compiler experiment, never silent fallback")
    args = parser.parse_args(argv)
    try:
        metadata = build(args.output_dir, args.compiler, args.pointer_bits)
    except (ValidationError, OSError, UnicodeError, subprocess.TimeoutExpired) as error:
        print(f"CUDA_FRONTEND_FAILED: {error}", file=sys.stderr)
        return 1
    print("command: " + shlex.join(metadata["command"]))
    print("CUDA_FRONTEND_PTX_PASS (compile/inspect only; no kernel execution)")
    print(json.dumps(metadata["inspection"], indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())