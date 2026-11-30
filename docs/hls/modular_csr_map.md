# Experimental modular CSR map (v1.0)

Generated from hls/config/modular_csr.json; do not edit generated artifacts.

| Register | Byte offset | Access | Meaning |
|---|---:|---|---|
| ID | 0x000 | RO | Experimental identity; not a legacy GPU ID. |
| VERSION | 0x004 | RO | Major 1, minor 0 (major in upper 16 bits). |
| CAPS | 0x008 | RO | Bits 0..4: sequence ACK, snapshot64, WSTRB, IRQ W1C, debug pulses. |
| STATUS | 0x00C | RO | Busy bit 0, halted bit 1, enabled bit 2. |
| ENABLE | 0x010 | RW | Bit 0; changes rejected while busy, including disable. |
| COMMAND | 0x014 | WO | Sequence [31:16], reserved [15:8]=0, opcode [7:0]; full WSTRB required. |
| ACK | 0x018 | RO | Last fresh sequence [31:16], result [1:0]; reset sequence 0. |
| IRQ_MASK | 0x01C | RW | Four interrupt enables; writable while busy. |
| IRQ_PENDING | 0x020 | W1C | Four sticky events; incoming events dominate simultaneous clear. |
| PC_LO | 0x024 | RW | Configuration PC low; writes rejected while busy. |
| PC_HI | 0x028 | RW | Configuration PC high; writes rejected while busy. |
| WORK | 0x02C | RW | Opaque work configuration; writes rejected while busy. |
| SNAP_LO | 0x030 | RO | Explicitly latched counter low, never read-to-latch. |
| SNAP_HI | 0x034 | RO | Same stable snapshot high. |
| SNAP_SEQ | 0x038 | RO | Sequence of most recent successful snapshot. |

## Transaction contract

This is experimental schema v1, deliberately separate from the legacy driver/ABI. It is a bounded transaction model, NOT an AXI/AXI-Lite endpoint or a deployed register map.

Each completed modular_csr_tick invocation consumes at most one request. Inputs must remain stable for the ap_ctrl_hs invocation. req_valid=0 returns response=0; otherwise response bit 34 is valid, bits 33:32 are result, bits 31:0 are read data (zero on writes/errors). No ready queue, outstanding transactions, or independent AXI channels exist.

req_write selects write versus read; req_address is the full 32-bit byte offset, never truncated. All offsets must be word aligned. Unaligned/unmapped reads AND writes return ERR_ADDRESS. RO writes and WO reads return ERR_ACCESS. These failures have no register side effects; external events are still sampled.

WSTRB bit n selects data byte n (little endian). Ordinary RW/W1C writes with WSTRB=0 are successful no-ops, even while busy. Reserved ENABLE/IRQ bits are ignored. COMMAND requires all four strobes; otherwise ERR_ACCESS, no ACK update. Reads ignore WSTRB.

A syntactically complete COMMAND carries a nonzero sequence different from the last acknowledged sequence. Duplicate/zero sequences return ERR_REJECTED without ACK changes or pulses. Fresh sequences always update ACK, even if opcode/state validation rejects the command. Equality deduplication is not global replay protection; sequence wrap is permitted, skipping zero.

Commands: START=1 requires enabled and !busy and !halted; HALT=2 requires enabled and busy and !halted; RESUME=3 and STEP=4 require enabled and !busy and halted. SOFTRESET=5 requires !busy. SNAPSHOT=6 is accepted independently of busy, halted, and enabled. Reserved command bits/unknown opcodes reject atomically. Rejections set IRQ_REJECTED, including sequence/state/config rejections, but not address/access errors.

commands output bits 0..4 are START/HALT/RESUME/STEP/SOFTRESET pulses for this invocation only. RTL scalar ports use ap_none: qualify outputs with ap_done, not as unqualified clock-level pulses. The configuration port is named config_r in generated RTL. No execution engine is integrated and no internal busy is invented. core_status bits 0/1 supply authoritative busy/halted. The integrator must update status before the next transaction to prevent a second fresh START; pulse ACK means emitted, not engine completion.

A successful SNAPSHOT latches counter_live[63:0] and SNAP_SEQ, and sets IRQ_SNAPSHOT. Both halves remain stable until another successful snapshot or reset, including across START and incoming events. Reads have no latch or clear side effects.

Softreset while busy rejects without clearing enable/config/shadows/mask/pending or emitting a pulse. Idle softreset clears enable/config/shadows/snapshot sequence/mask/pending, emits bit 4, and preserves its successful sequence ACK. External IRQ events on that same tick survive reset. It does not reset an engine or clear external busy/halted.

irq_events bits 0..3 are DONE/FAULT/REJECTED/SNAPSHOT and are sampled every invocation, even without a request. pending_next=(pending & ~WSTRB_qualified_W1C)|events|local_events; events are set-dominant. irq=(pending & mask)!=0 after the transaction. No read-to-clear behavior.

hard_reset dominates the request, suppresses its response and all pulses, clears all bank state including ACK, and drops coincident events. Outputs expose post-transaction enable/config/IRQ. All register resets are zero except immutable ID/VERSION/CAPS. Configuration output [31:0]=PC_LO, [63:32]=PC_HI, [95:64]=WORK.

Generation: python3 scripts/generate_modular_csr.py regenerates the two C-compatible macro headers and this document; --check compares exact UTF-8 bytes without creating or changing any files. Schema order is authoritative; output has no timestamps or machine paths. Header macros are standard integral constants, never constexpr ap_uint.

Validation: native g++ C++14 with vendor ap_uint and isolated Vitis HLS 2026.1 C simulation each pass 1,391,726 deterministic checks. Isolated RTL synthesis passes for xck26-sfvc784-2LV-c at a 10 ns target: estimated 6.359 ns, interval 1, 204 FF, 1288 LUT, zero BRAM/DSP. These are HLS estimates, not implemented timing or utilization. Warnings include variable-index pulse selection and ap_none output-valid qualification. Static state has power-on initialization; issue an explicit hard_reset transaction rather than assuming ap_rst clears the bank.

Validation scope: no AXI wrapper, core wiring, CDC, implemented timing, RTL co-simulation, board deployment, or legacy compatibility equivalence is implied. Shared build systems and legacy sources remain unchanged.
