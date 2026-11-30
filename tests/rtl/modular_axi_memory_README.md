# Experimental single-outstanding AXI4 memory adapter

Standalone, uncached baseline only. This is **not full HLS-016 completion**:
there is no cache-dependent completion, cache hierarchy, coalescing, shared
memory routing, or board design integration. It is included in the shared
smoke runner and the [connected HLS/AXI smoke](modular_system_axi_README.md).

## Tested interface

Module: `modular_axi_memory`. All channels use `aclk`, with asynchronous
active-low `aresetn`. All signals below are scalar unless a width is given;
directions are relative to the adapter. AXI and internal streams have the
same clock/reset domain. There are no CDC or buffering wrappers.

| Internal port | Direction | Meaning |
| --- | --- | --- |
| `aclk`, `aresetn` | input | Common clock and drained-only reset |
| `memory_valid`, `memory_request[159:0]` | input | Request valid and packet |
| `memory_ready` | output | Accept request on valid/ready rising edge |
| `response_valid`, `response[127:0]` | output | Retained response valid and packet |
| `response_ready` | input | Consume response on valid/ready rising edge |
| `protocol_fault` | output | Sticky accepted malformed R/B diagnostic; reset clears |

One request slot includes its AXI transaction, malformed-read drain if needed,
and retained internal response. No further request is accepted until that
response is consumed. There is no combinational ready/valid bypass. Requests
are latched on acceptance; later changes to `memory_request` cannot affect
AXI or response payloads. Responses remain bit-for-bit stable under stalls.

### Exact packet layout

Matches [memory_protocol.h](../../hls/src/modular/memory_protocol.h), experimental
internal message version 1, not a legacy ABI or AXI-Stream IP interface.

| Request bits | Meaning |
| --- | --- |
| 31:0 | Absolute byte address |
| 63:32 | Store data (ignored for load) |
| 79:64 | Transaction tag |
| 95:80 | Epoch tag |
| 103:96 | CU tag |
| 119:104 | Warp tag |
| 127:120 | Lane tag |
| 128 | Write flag: 0=LW, 1=SW |
| 132:129 | Byte enable, must equal 15 |
| 134:133 | Size log2, must equal 2 |
| 159:135 | Reserved, must equal zero |

| Response bits | Meaning |
| --- | --- |
| 31:0 | Successful load data; zero for stores and every fault |
| 47:32 | Exact original transaction tag |
| 63:48 | Exact original epoch tag |
| 71:64 | Exact original CU tag |
| 87:72 | Exact original warp tag |
| 95:88 | Exact original lane tag |
| 99:96 | Fault code |
| 127:100 | Always zero |

### Complete AXI4 master port list

There are no optional USER/REGION signals or AXI3 WID. IDs are one-bit vectors.

| Channel | Outputs | Inputs |
| --- | --- | --- |
| AW | `m_axi_awid[0:0]`, `m_axi_awaddr[31:0]`, `m_axi_awlen[7:0]`, `m_axi_awsize[2:0]`, `m_axi_awburst[1:0]`, `m_axi_awlock`, `m_axi_awcache[3:0]`, `m_axi_awprot[2:0]`, `m_axi_awqos[3:0]`, `m_axi_awvalid` | `m_axi_awready` |
| W | `m_axi_wdata[31:0]`, `m_axi_wstrb[3:0]`, `m_axi_wlast`, `m_axi_wvalid` | `m_axi_wready` |
| B | `m_axi_bready` | `m_axi_bid[0:0]`, `m_axi_bresp[1:0]`, `m_axi_bvalid` |
| AR | `m_axi_arid[0:0]`, `m_axi_araddr[31:0]`, `m_axi_arlen[7:0]`, `m_axi_arsize[2:0]`, `m_axi_arburst[1:0]`, `m_axi_arlock`, `m_axi_arcache[3:0]`, `m_axi_arprot[2:0]`, `m_axi_arqos[3:0]`, `m_axi_arvalid` | `m_axi_arready` |
| R | `m_axi_rready` | `m_axi_rid[0:0]`, `m_axi_rdata[31:0]`, `m_axi_rresp[1:0]`, `m_axi_rlast`, `m_axi_rvalid` |

AW/AR fixed attributes: ID=0, LEN=0, SIZE=2, BURST=INCR (1), LOCK=0,
CACHE=0, PROT=0, QOS=0. WSTRB=15 and WLAST=1. Data/address width is 32.
AW and W start independently; neither waits for the other's READY. Each
VALID and its complete payload remain stable until their own handshake.
BREADY is asserted only in a subsequent cycle after **both** AW and W have
handshaken. Store ACK occurs only after the B handshake, never after AW/W.
AR likewise holds stable; RREADY is asserted only after AR acceptance.

## Window and fault contract

`BASE_ADDR` and `LIMIT_ADDR` are **64-bit unsigned parameters**, defaults
0 and 0x00000000ffffffff, respectively. They are host-neutral absolute
inclusive byte bounds, not offsets and not a board-specific DDR aperture.
The full four-byte access must lie inside the window. Address plus three
is evaluated in 64 bits, without 32-bit wrap or address truncation.
Unaligned parameter bounds are allowed, but do not authorize partial words.
A reversed window or either parameter greater than 0xffffffff fails closed:
every otherwise supported/aligned request receives bus fault 1 with no AXI.
Parameter values themselves must fit the declared 64-bit parameter type.

Local validation precedence is deterministic:

1. Nonzero reserved bits, size other than 2, or BE other than 15: unsupported 4.
2. Otherwise address low two bits nonzero: alignment 3.
3. Otherwise invalid window/access: bus 1.
4. Otherwise issue exactly one single-beat AXI read or write.

Local faults cause **no AW/W/AR VALID or B/R READY**, even with slave READY
already high. Every accepted request still produces one tagged response.

For accepted external responses, any RRESP/BRESP other than OKAY (00)
maps to bus fault 1, including EXOKAY (01): exclusive accesses are not issued
or supported. Nonzero RID/BID maps to protocol fault 2 and overrides a bus
error. Unexpected RLAST=0 on the first read beat also maps to protocol 2.
The adapter then drains R beats until an accepted terminal RLAST=1,
discards all data, and only then presents the protocol-error response.
Later drain-beat errors cannot overwrite that fault. No new request can
issue during the drain or while its response is retained. `protocol_fault`
is sticky after accepted nonzero RID/BID or missing RLAST, but does not
block subsequent valid requests after draining. Unsolicited R/B traffic
outside an active transaction is not accepted and is not diagnosed.

There is **no timeout, cancellation, or recovery-by-reset of accepted AXI**.
A slave that never accepts AW/W/AR, never returns B/R, or never terminates
a malformed read can block forever. Reset is legal only at startup or after
the adapter **and every connected endpoint** are fully drained, including
internal responses. Reset during external traffic can abandon ownership and
is outside the contract; the adapter does not make such reset safe.

## Directed qualification and results

Validated 2026-10-17 using Vivado 2026.1 behavioral xsim. The testbench checks
only public ports, not DUT internal registers. Independent AW/W/AR and R/B
drivers use falling-edge stimulus and rising-edge monitoring. Each request
has distinct nontrivial transaction/epoch/CU/warp/lane tags. A 500 us global
watchdog bounds every wait; there is no hardware watchdog.

Final run: **152/152 request-response tests passed in seven parameter cases**.

| Case | Inclusive window | Tests | Local rejects | AR | AW/W/B each | R beats | R LAST |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 0 | 0x1000..0x10fe | 131 | 104 | 17 | 10 | 23 | 17 |
| 1 | 0..0xffffffff | 5 | 1 | 2 | 2 | 2 | 2 |
| 2 | reversed 0x2000..0x1000 | 3 | 3 | 0 | 0 | 0 | 0 |
| 3 | 0x100001000..0x100001fff | 3 | 3 | 0 | 0 | 0 | 0 |
| 4 | 0x1000..0x100001fff | 3 | 3 | 0 | 0 | 0 | 0 |
| 5 | 0xffffffff..0xffffffff | 2 | 2 | 0 | 0 | 0 | 0 |
| 6 | 0x1001..0x1007 | 5 | 3 | 1 | 1 | 1 | 1 |
| **Total** | | **152** | **119** | **20** | **13** | **26** | **20** |

Coverage includes:

- Successful reads and stores; exact address/data and all AXI attributes.
- AW-before-W (4), W-before-AW (4), simultaneous AW/W (5).
- All four RRESP and BRESP encodings, each with both correct and wrong ID.
- Three missing-LAST sequences with a second nonterminal beat, idle gaps,
  terminal LAST, error/ID combinations, and successful subsequent reads.
- Held-valid next request under internal response backpressure; request
  payload mutation only after handshake to prove latching.
- Delayed external R/B; no early store ACK and no premature RREADY/BREADY.
- Every invalid BE (0..14), every invalid size (0,1,3), each of 25 reserved
  request bits, and misalignment offsets 1/2/3, for both reads and writes.
- Error precedence, below/above-window addresses, incomplete final word,
  last complete word, addresses 0 and 0xfffffffc for loads and stores,
  top-of-address-space rejection, reversed/overwide/narrow windows, and
  unaligned lower bound without rounding/truncation.
- All 119 rejects observed with slave READY high and zero AXI handshakes.
- VALID and full-payload stability: 80 AW-stall cycles, 80 W-stall cycles,
  100 AR-stall cycles, and 1077 retained-response stall cycles.
- Continuous single-outstanding and request/response conservation;
  final counts 152 accepted = 152 consumed = 119 local + 20 read + 13 store.
  AXI conservation: 20 AR = 20 terminal R; 13 AW = 13 W = 13 B.
- Startup and drained-only reset, sticky diagnostic assertion and clearing.

The slave is a directed channel-level responder, not a DDR/memory model.
Store payload and read data are checked independently; memory persistence,
cache/coherency behavior, AXI interconnect integration, and arbitrary randomized
traffic are not claimed. No synthesis/P&R/timing, HLS cosimulation, or board
validation is claimed by this standalone behavioral test.

## Reproduce and inspect evidence

From the repository root, source the existing environment and invoke the
owned standalone Tcl. Disable pipefail around the source in the **same shell**:

```bash
mkdir -p build/modular_axi_memory
set +o pipefail
source scripts/setup-env.sh > build/modular_axi_memory/environment.log 2>&1
set -o pipefail
vivado -mode batch -nojournal -nolog \
  -source tests/rtl/run_modular_axi_memory.tcl \
  > build/modular_axi_memory/vivado.log 2>&1
```

The Tcl removes any old PASS marker before launching simulation, logs the
testbench and all DUT waves recursively, runs to completion, and requires
**both** `test_pass == 1` and the freshly written exact marker contents
`MODULAR_AXI_MEMORY_PASS`. Fatal/watchdog/early finish therefore cannot pass
merely because the simulator command returned success or an old marker exists.
Tcl exceptions exit nonzero. The final run also exercised removal of a prior
successful run's marker.

Artifacts (generated only under the ignored build tree):

- Vivado transcript: `build/modular_axi_memory/vivado.log`.
- Environment log: `build/modular_axi_memory/environment.log`.
- Simulation directory:
  `build/modular_axi_memory/project/modular_axi_memory.sim/sim_1/behav/xsim/`.
- In that directory: `simulate.log`, compile/elaboration logs,
  `modular_axi_memory_tb_behav.wdb`, and `modular_axi_memory.PASS`.

Expected terminal markers: seven `MODULAR_AXI_MEMORY_CASE_PASS` summaries,
`MODULAR_AXI_MEMORY_PASS`, and `MODULAR_AXI_MEMORY_TCL_PASS`.
The observed XSIM 43-3431 C-compiler environment warning is informational;
there were no RTL compile/elaboration errors or test failures.
