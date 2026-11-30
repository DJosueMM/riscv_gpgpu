`timescale 1ns/1ps
`default_nettype none

// Clocked physical adapter for the 4-Compute-Unit modular_multi_core_tick HLS IP.
// Wraps the bounded ap_ctrl_hs multi-core tick with:
//   - Host CSR bank (0x00..0xFC) compatible with modular_host_backend
//   - Per-CU instruction fetch multiplexer sharing a single modular_program_store
//   - Arbitrated 160-bit memory request / 128-bit response channel
//   - Per-CU register configuration (manual 0x40..0x4C and 4-tick 16-thread autoseed 0x50)
module modular_multi_core_adapter (
    input  wire         aclk,
    input  wire         aresetn,
    input  wire         csr_req_valid,
    output wire         csr_req_ready,
    input  wire         csr_req_write,
    input  wire [31:0]  csr_req_address,
    input  wire [31:0]  csr_req_data,
    input  wire [3:0]   csr_req_strb,
    output reg          csr_rsp_valid,
    input  wire         csr_rsp_ready,
    output reg  [31:0]  csr_rsp_data,
    output reg  [1:0]   csr_rsp_error,

    output reg          fetch_req_valid,
    input  wire         fetch_req_ready,
    output reg  [31:0]  fetch_req_address,
    input  wire         instruction_valid,
    output wire         instruction_ready,
    input  wire [31:0]  instruction,
    input  wire         instruction_fault,

    output reg          memory_valid,
    input  wire         memory_ready,
    output reg  [159:0] memory_request,
    input  wire         response_valid,
    output wire         response_ready,
    input  wire [127:0] response,

    output reg          irq,
    output reg  [3:0]   irq_pending,
    output reg  [511:0] status,
    output reg  [3:0]   done,
    output reg  [3:0]   fault,
    output reg          protocol_fault,
    output reg  [63:0]  ticks
);
    localparam [1:0] IDLE = 2'd0, START = 2'd1, RUN = 2'd2, COMMIT = 2'd3;
    localparam [1:0] AXI_OKAY = 2'b00, AXI_SLVERR = 2'b10, AXI_DECERR = 2'b11;

    reg [1:0] phase;
    reg initialized;

    // Host CSR request latch and pending HLS-synchronized command tracking
    reg csr_full, csr_Wait_tick;
    reg [1:0] csr_err_q;
    reg [31:0] csr_rdata_q;

    // CSR architectural state
    reg enabled;
    reg [31:0] pc_lo, pc_hi, work;
    reg [15:0] ack_seq;
    reg [1:0]  ack_err;
    reg [3:0]  irq_mask;
    reg [63:0] snap_val;
    reg [15:0] snap_seq;
    reg [3:0]  active_cu_mask;
    reg        needs_reset;

    // Register configuration CSR staging
    reg [1:0]  cfg_cu;
    reg [7:0]  cfg_lane;
    reg [4:0]  cfg_reg;
    reg [31:0] cfg_data_last;
    reg [3:0]  pending_cfg_valid;
    reg [31:0] pending_cfg_lane;
    reg [19:0] pending_cfg_reg;
    reg [127:0] pending_cfg_data;

    // Autoseed state machine (seeds x3 = base + cu*4 + lane for all 16 threads in 4 ticks)
    reg        autoseed_active;
    reg [1:0]  autoseed_lane;
    reg [31:0] autoseed_base;

    // Pending launch / soft_reset pulses for the next HLS tick
    reg [3:0]  pending_launch;
    reg [127:0] pending_launch_pcs;
    reg [15:0] pending_launch_masks;
    reg [3:0]  pending_soft_reset;

    // Per-CU fetch buffer and shared program_store multiplexer
    reg        fetch_owned;
    reg [1:0]  fetch_cu;
    reg [3:0]  cu_fetch_owned;
    reg [3:0]  ins_full;
    reg [127:0] ins_q;
    reg [3:0]  ifault_q;

    // Memory response latch
    reg        response_full;
    reg [127:0] response_q;

    // Frozen HLS invocation inputs
    reg         t_reset;
    reg [3:0]   t_soft_reset;
    reg [3:0]   t_launch_valid;
    reg [127:0] t_launch_pcs;
    reg [15:0]  t_launch_masks;
    reg [3:0]   t_config_valid;
    reg [31:0]  t_config_lane;
    reg [19:0]  t_config_register;
    reg [127:0] t_config_data;
    reg [3:0]   t_instruction_valid;
    reg [127:0] t_instruction;
    reg [3:0]   t_instruction_fault;
    reg         t_memready;
    reg         t_response_valid;
    reg [127:0] t_response;
    reg [3:0]   t_barrier_valid;
    reg [127:0] t_barrier_id;

    // HLS outputs and ap_vld capture
    wire        ap_done, ap_idle, ap_ready;
    wire [3:0]  o_done, o_fault, o_fetch_valid, o_barrier_arrivals;
    wire        o_mem_valid, o_rsp_ready;
    wire [159:0] o_mem_request;
    wire [127:0] o_fetch_address;
    wire [511:0] o_status;
    wire [31:0] o_barrier_gen;
    wire [2:0]  o_rr_ptr;
    wire [10:0] vld;

    reg [10:0]  seen;
    reg [3:0]   s_done, s_fault, s_fetch, s_barrier_arrivals;
    reg         s_mem, s_rspready;
    reg [159:0] s_request;
    reg [127:0] s_pc;
    reg [511:0] s_status;
    reg [31:0]  s_barrier_gen;
    reg [2:0]   s_rr_ptr;

    wire [3:0] cu_running = {
        s_status[384],
        s_status[256],
        s_status[128],
        s_status[0]
    };
    wire any_busy = (|cu_running) || (|pending_launch);
    wire all_halted = (active_cu_mask != 4'd0) &&
                      ((s_done & active_cu_mask) == active_cu_mask) &&
                      !any_busy;

    wire [3:0] eff_cu_mask = (work[19:16] == 4'd0) ? 4'hF : work[19:16];
    wire [15:0] eff_lane_masks = (work[19:16] == 4'd0) ? {4{work[3:0]}} : work[15:0];
    wire lane_masks_ok =
        (!eff_cu_mask[0] || (eff_lane_masks[3:0]   != 4'd0)) &&
        (!eff_cu_mask[1] || (eff_lane_masks[7:4]   != 4'd0)) &&
        (!eff_cu_mask[2] || (eff_lane_masks[11:8]  != 4'd0)) &&
        (!eff_cu_mask[3] || (eff_lane_masks[15:12] != 4'd0)) &&
        ((work[19:16] != 4'd0) ? (work[31:20] == 12'd0) : (work[31:4] == 28'd0));

    wire [63:0] total_retired =
        s_status[0*128 + 64 +: 64] +
        s_status[1*128 + 64 +: 64] +
        s_status[2*128 + 64 +: 64] +
        s_status[3*128 + 64 +: 64];

    function [31:0] merge_bytes;
        input [31:0] old_val, new_val;
        input [3:0] strb;
        integer b;
        begin
            for (b = 0; b < 4; b = b + 1)
                merge_bytes[b*8 +: 8] = strb[b] ? new_val[b*8 +: 8] : old_val[b*8 +: 8];
        end
    endfunction

    assign csr_req_ready = aresetn && initialized && !csr_full && !csr_rsp_valid && !autoseed_active;
    assign instruction_ready = aresetn && initialized && fetch_owned && !fetch_req_valid;
    assign response_ready = aresetn && initialized && !response_full;

    modular_multi_core_tick core (
        .ap_clk(aclk),
        .ap_rst(!aresetn),
        .ap_start(phase == START),
        .ap_done(ap_done),
        .ap_idle(ap_idle),
        .ap_ready(ap_ready),
        .hard_reset(t_reset),
        .soft_reset(t_soft_reset),
        .launch_valid(t_launch_valid),
        .launch_pcs(t_launch_pcs),
        .launch_masks(t_launch_masks),
        .config_valid(t_config_valid),
        .config_lane(t_config_lane),
        .config_register(t_config_register),
        .config_data(t_config_data),
        .instruction_valid(t_instruction_valid),
        .instruction(t_instruction),
        .instruction_fault(t_instruction_fault),
        .memory_ready(t_memready),
        .response_valid(t_response_valid),
        .response(t_response),
        .barrier_valid(t_barrier_valid),
        .barrier_id(t_barrier_id),
        .done(o_done), .done_ap_vld(vld[0]),
        .fault(o_fault), .fault_ap_vld(vld[1]),
        .memory_valid(o_mem_valid), .memory_valid_ap_vld(vld[2]),
        .memory_request(o_mem_request), .memory_request_ap_vld(vld[3]),
        .response_ready(o_rsp_ready), .response_ready_ap_vld(vld[4]),
        .fetch_valid(o_fetch_valid), .fetch_valid_ap_vld(vld[5]),
        .fetch_address(o_fetch_address), .fetch_address_ap_vld(vld[6]),
        .status(o_status), .status_ap_vld(vld[7]),
        .barrier_generation(o_barrier_gen), .barrier_generation_ap_vld(vld[8]),
        .barrier_arrivals(o_barrier_arrivals), .barrier_arrivals_ap_vld(vld[9]),
        .rr_ptr(o_rr_ptr), .rr_ptr_ap_vld(vld[10])
    );

    integer c;
    always @(posedge aclk or negedge aresetn) begin
        if (!aresetn) begin
            phase <= IDLE;
            initialized <= 0;
            csr_full <= 0;
            csr_Wait_tick <= 0;
            csr_err_q <= AXI_OKAY;
            csr_rdata_q <= 0;
            csr_rsp_valid <= 0;
            csr_rsp_data <= 0;
            csr_rsp_error <= AXI_OKAY;

            enabled <= 0;
            pc_lo <= 0;
            pc_hi <= 0;
            work <= 0;
            ack_seq <= 0;
            ack_err <= 0;
            irq_mask <= 0;
            irq_pending <= 0;
            irq <= 0;
            snap_val <= 0;
            snap_seq <= 0;
            active_cu_mask <= 0;
            needs_reset <= 0;

            cfg_cu <= 0;
            cfg_lane <= 0;
            cfg_reg <= 0;
            cfg_data_last <= 0;
            pending_cfg_valid <= 0;
            pending_cfg_lane <= 0;
            pending_cfg_reg <= 0;
            pending_cfg_data <= 0;

            autoseed_active <= 0;
            autoseed_lane <= 0;
            autoseed_base <= 0;

            pending_launch <= 0;
            pending_launch_pcs <= 0;
            pending_launch_masks <= 0;
            pending_soft_reset <= 0;

            fetch_owned <= 0;
            fetch_cu <= 0;
            cu_fetch_owned <= 0;
            fetch_req_valid <= 0;
            fetch_req_address <= 0;
            ins_full <= 0;
            ins_q <= 0;
            ifault_q <= 0;

            response_full <= 0;
            response_q <= 0;
            memory_valid <= 0;
            memory_request <= 0;

            status <= 0;
            done <= 0;
            fault <= 0;
            protocol_fault <= 0;
            ticks <= 0;
            seen <= 0;

            t_reset <= 1;
            t_soft_reset <= 0;
            t_launch_valid <= 0;
            t_launch_pcs <= 0;
            t_launch_masks <= 0;
            t_config_valid <= 0;
            t_config_lane <= 0;
            t_config_register <= 0;
            t_config_data <= 0;
            t_instruction_valid <= 0;
            t_instruction <= 0;
            t_instruction_fault <= 0;
            t_memready <= 0;
            t_response_valid <= 0;
            t_response <= 0;
            t_barrier_valid <= 0;
            t_barrier_id <= 0;

            s_done <= 0;
            s_fault <= 0;
            s_mem <= 0;
            s_request <= 0;
            s_rspready <= 0;
            s_fetch <= 0;
            s_pc <= 0;
            s_status <= 0;
            s_barrier_gen <= 0;
            s_barrier_arrivals <= 0;
            s_rr_ptr <= 0;
        end else begin
            if (csr_rsp_valid && csr_rsp_ready) csr_rsp_valid <= 0;
            if (memory_valid && memory_ready) memory_valid <= 0;
            if (fetch_req_valid && fetch_req_ready) fetch_req_valid <= 0;

            // Receive instruction from shared modular_program_store for fetch_cu
            if (instruction_valid && instruction_ready) begin
                ins_full[fetch_cu] <= 1'b1;
                ins_q[fetch_cu*32 +: 32] <= instruction;
                ifault_q[fetch_cu] <= instruction_fault;
                fetch_owned <= 1'b0;
            end

            // Receive response from modular_axi_memory
            if (response_valid && response_ready) begin
                response_full <= 1'b1;
                response_q <= response;
            end

            // Process incoming host CSR request
            if (csr_req_valid && csr_req_ready) begin
                csr_rdata_q <= 32'd0;
                csr_err_q <= AXI_OKAY;
                csr_Wait_tick <= 1'b0;

                if (csr_req_address[1:0] != 2'b00) begin
                    csr_err_q <= AXI_DECERR;
                    csr_full <= 1'b1;
                end else if (!csr_req_write) begin
                    // CSR Read
                    case (csr_req_address)
                        32'h00: csr_rdata_q <= 32'h4D435301;
                        32'h04: csr_rdata_q <= 32'h00010004;
                        32'h08: csr_rdata_q <= 32'h0004000F;
                        32'h0C: csr_rdata_q <= {16'd0, s_fault, s_done, 5'd0, enabled, all_halted, any_busy};
                        32'h10: csr_rdata_q <= {31'd0, enabled};
                        32'h14: csr_err_q   <= AXI_SLVERR; // COMMAND is write-only
                        32'h18: csr_rdata_q <= {ack_seq, 14'd0, ack_err};
                        32'h1C: csr_rdata_q <= {28'd0, irq_mask};
                        32'h20: csr_rdata_q <= {28'd0, irq_pending};
                        32'h24: csr_rdata_q <= pc_lo;
                        32'h28: csr_rdata_q <= pc_hi;
                        32'h2C: csr_rdata_q <= work;
                        32'h30: csr_rdata_q <= snap_val[31:0];
                        32'h34: csr_rdata_q <= snap_val[63:32];
                        32'h38: csr_rdata_q <= {16'd0, snap_seq};
                        32'h40: csr_rdata_q <= {30'd0, cfg_cu};
                        32'h44: csr_rdata_q <= {24'd0, cfg_lane};
                        32'h48: csr_rdata_q <= {27'd0, cfg_reg};
                        32'h4C: csr_rdata_q <= cfg_data_last;
                        32'h50: csr_rdata_q <= {31'd0, autoseed_active};
                        32'h60: csr_rdata_q <= s_status[0*128 +: 32];
                        32'h64: csr_rdata_q <= s_status[1*128 +: 32];
                        32'h68: csr_rdata_q <= s_status[2*128 +: 32];
                        32'h6C: csr_rdata_q <= s_status[3*128 +: 32];
                        32'h70: csr_rdata_q <= s_status[0*128 + 64 +: 32];
                        32'h74: csr_rdata_q <= s_status[1*128 + 64 +: 32];
                        32'h78: csr_rdata_q <= s_status[2*128 + 64 +: 32];
                        32'h7C: csr_rdata_q <= s_status[3*128 + 64 +: 32];
                        32'h80: csr_rdata_q <= s_barrier_gen;
                        32'h84: csr_rdata_q <= {25'd0, s_barrier_arrivals, s_rr_ptr};
                        default: csr_err_q  <= AXI_DECERR;
                    endcase
                    csr_full <= 1'b1;
                end else begin
                    // CSR Write
                    case (csr_req_address)
                        32'h00, 32'h04, 32'h08, 32'h0C, 32'h18,
                        32'h30, 32'h34, 32'h38,
                        32'h60, 32'h64, 32'h68, 32'h6C,
                        32'h70, 32'h74, 32'h78, 32'h7C,
                        32'h80, 32'h84: begin
                            csr_err_q <= AXI_SLVERR;
                            csr_full <= 1'b1;
                        end
                        32'h10: begin
                            if (csr_req_strb != 4'd0) begin
                                if (any_busy) begin
                                    csr_err_q <= AXI_SLVERR;
                                    irq_pending[2] <= 1'b1;
                                end else if (csr_req_strb[0]) begin
                                    enabled <= csr_req_data[0];
                                end
                            end
                            csr_full <= 1'b1;
                        end
                        32'h14: begin
                            if (csr_req_strb != 4'hF) begin
                                csr_err_q <= AXI_SLVERR;
                                csr_full <= 1'b1;
                            end else if (csr_req_data[31:16] == 16'd0 ||
                                         csr_req_data[31:16] == ack_seq) begin
                                csr_err_q <= AXI_SLVERR;
                                irq_pending[2] <= 1'b1;
                                csr_full <= 1'b1;
                            end else if (csr_req_data[15:8] != 8'd0) begin
                                ack_seq <= csr_req_data[31:16];
                                ack_err <= 2'd3;
                                csr_err_q <= AXI_SLVERR;
                                irq_pending[2] <= 1'b1;
                                csr_full <= 1'b1;
                            end else begin
                                case (csr_req_data[7:0])
                                    8'd1: begin // START
                                        if (enabled && !any_busy && !all_halted && !needs_reset &&
                                            pc_hi == 32'd0 && pc_lo[1:0] == 2'b00 &&
                                            work != 32'd0 && eff_cu_mask != 4'd0 && lane_masks_ok) begin
                                            ack_seq <= csr_req_data[31:16];
                                            ack_err <= 2'd0;
                                            active_cu_mask <= eff_cu_mask;
                                            pending_launch <= eff_cu_mask;
                                            pending_launch_pcs <= {4{pc_lo}};
                                            pending_launch_masks <= eff_lane_masks;
                                            csr_Wait_tick <= 1'b1;
                                            csr_full <= 1'b1;
                                        end else begin
                                            ack_seq <= csr_req_data[31:16];
                                            ack_err <= 2'd3;
                                            csr_err_q <= AXI_SLVERR;
                                            irq_pending[2] <= 1'b1;
                                            csr_full <= 1'b1;
                                        end
                                    end
                                    8'd5: begin // SOFTRESET
                                        if (!any_busy) begin
                                            enabled <= 1'b0;
                                            pc_lo <= 32'd0;
                                            pc_hi <= 32'd0;
                                            work <= 32'd0;
                                            irq_mask <= 4'd0;
                                            irq_pending <= 4'd0;
                                            snap_val <= 64'd0;
                                            snap_seq <= 16'd0;
                                            active_cu_mask <= 4'd0;
                                            needs_reset <= 1'b0;
                                            ack_seq <= csr_req_data[31:16];
                                            ack_err <= 2'd0;
                                            pending_soft_reset <= 4'hF;
                                            csr_Wait_tick <= 1'b1;
                                            csr_full <= 1'b1;
                                        end else begin
                                            ack_seq <= csr_req_data[31:16];
                                            ack_err <= 2'd3;
                                            csr_err_q <= AXI_SLVERR;
                                            irq_pending[2] <= 1'b1;
                                            csr_full <= 1'b1;
                                        end
                                    end
                                    8'd6: begin // SNAPSHOT
                                        ack_seq <= csr_req_data[31:16];
                                        ack_err <= 2'd0;
                                        snap_val <= total_retired;
                                        snap_seq <= csr_req_data[31:16];
                                        irq_pending[3] <= 1'b1;
                                        csr_full <= 1'b1;
                                    end
                                    default: begin
                                        ack_seq <= csr_req_data[31:16];
                                        ack_err <= 2'd3;
                                        csr_err_q <= AXI_SLVERR;
                                        irq_pending[2] <= 1'b1;
                                        csr_full <= 1'b1;
                                    end
                                endcase
                            end
                        end
                        32'h1C: begin
                            if (csr_req_strb[0]) irq_mask <= csr_req_data[3:0];
                            csr_full <= 1'b1;
                        end
                        32'h20: begin
                            if (csr_req_strb[0]) irq_pending <= irq_pending & ~csr_req_data[3:0];
                            csr_full <= 1'b1;
                        end
                        32'h24: begin
                            if (csr_req_strb != 4'd0) begin
                                if (any_busy) begin
                                    csr_err_q <= AXI_SLVERR;
                                    irq_pending[2] <= 1'b1;
                                end else pc_lo <= merge_bytes(pc_lo, csr_req_data, csr_req_strb);
                            end
                            csr_full <= 1'b1;
                        end
                        32'h28: begin
                            if (csr_req_strb != 4'd0) begin
                                if (any_busy) begin
                                    csr_err_q <= AXI_SLVERR;
                                    irq_pending[2] <= 1'b1;
                                end else pc_hi <= merge_bytes(pc_hi, csr_req_data, csr_req_strb);
                            end
                            csr_full <= 1'b1;
                        end
                        32'h2C: begin
                            if (csr_req_strb != 4'd0) begin
                                if (any_busy) begin
                                    csr_err_q <= AXI_SLVERR;
                                    irq_pending[2] <= 1'b1;
                                end else work <= merge_bytes(work, csr_req_data, csr_req_strb);
                            end
                            csr_full <= 1'b1;
                        end
                        32'h40: begin
                            if (any_busy) csr_err_q <= AXI_SLVERR;
                            else if (csr_req_strb[0]) cfg_cu <= csr_req_data[1:0];
                            csr_full <= 1'b1;
                        end
                        32'h44: begin
                            if (any_busy) csr_err_q <= AXI_SLVERR;
                            else if (csr_req_strb[0]) cfg_lane <= csr_req_data[7:0];
                            csr_full <= 1'b1;
                        end
                        32'h48: begin
                            if (any_busy) csr_err_q <= AXI_SLVERR;
                            else if (csr_req_strb[0]) cfg_reg <= csr_req_data[4:0];
                            csr_full <= 1'b1;
                        end
                        32'h4C: begin
                            if (any_busy || csr_req_strb != 4'hF || cfg_lane >= 8'd4) begin
                                csr_err_q <= AXI_SLVERR;
                                csr_full <= 1'b1;
                            end else begin
                                cfg_data_last <= csr_req_data;
                                pending_cfg_valid[cfg_cu] <= 1'b1;
                                pending_cfg_lane[cfg_cu*8 +: 8] <= cfg_lane;
                                pending_cfg_reg[cfg_cu*5 +: 5] <= cfg_reg;
                                pending_cfg_data[cfg_cu*32 +: 32] <= csr_req_data;
                                csr_Wait_tick <= 1'b1;
                                csr_full <= 1'b1;
                            end
                        end
                        32'h50: begin
                            if (any_busy || csr_req_strb != 4'hF) begin
                                csr_err_q <= AXI_SLVERR;
                                csr_full <= 1'b1;
                            end else begin
                                autoseed_active <= 1'b1;
                                autoseed_lane <= 2'd0;
                                autoseed_base <= {csr_req_data[31:4], 4'd0};
                                pending_cfg_valid <= 4'hF;
                                pending_cfg_lane <= {8'd0, 8'd0, 8'd0, 8'd0};
                                pending_cfg_reg <= {5'd3, 5'd3, 5'd3, 5'd3};
                                pending_cfg_data <= {
                                    {csr_req_data[31:4], 4'd0} + 32'd12,
                                    {csr_req_data[31:4], 4'd0} + 32'd8,
                                    {csr_req_data[31:4], 4'd0} + 32'd4,
                                    {csr_req_data[31:4], 4'd0} + 32'd0
                                };
                                csr_Wait_tick <= 1'b1;
                                csr_full <= 1'b1;
                            end
                        end
                        default: begin
                            csr_err_q <= AXI_DECERR;
                            csr_full <= 1'b1;
                        end
                    endcase
                end
            end

            // Complete immediate CSR requests that do not require an HLS tick
            if (csr_full && !csr_Wait_tick && !csr_rsp_valid) begin
                csr_full <= 1'b0;
                csr_rsp_valid <= 1'b1;
                csr_rsp_data <= csr_rdata_q;
                csr_rsp_error <= csr_err_q;
            end

            // Issue next per-CU fetch request to shared modular_program_store when free
            if (initialized && !fetch_owned && !fetch_req_valid) begin
                if (cu_fetch_owned[0] && !ins_full[0]) begin
                    fetch_owned <= 1'b1;
                    fetch_cu <= 2'd0;
                    fetch_req_valid <= 1'b1;
                    fetch_req_address <= s_pc[0*32 +: 32];
                end else if (cu_fetch_owned[1] && !ins_full[1]) begin
                    fetch_owned <= 1'b1;
                    fetch_cu <= 2'd1;
                    fetch_req_valid <= 1'b1;
                    fetch_req_address <= s_pc[1*32 +: 32];
                end else if (cu_fetch_owned[2] && !ins_full[2]) begin
                    fetch_owned <= 1'b1;
                    fetch_cu <= 2'd2;
                    fetch_req_valid <= 1'b1;
                    fetch_req_address <= s_pc[2*32 +: 32];
                end else if (cu_fetch_owned[3] && !ins_full[3]) begin
                    fetch_owned <= 1'b1;
                    fetch_cu <= 2'd3;
                    fetch_req_valid <= 1'b1;
                    fetch_req_address <= s_pc[3*32 +: 32];
                end
            end

            // Capture HLS ap_vld outputs during START and RUN
            if (phase == START || phase == RUN) begin
                seen <= seen | vld;
                if (vld[0])  s_done <= o_done;
                if (vld[1])  s_fault <= o_fault;
                if (vld[2])  s_mem <= o_mem_valid;
                if (vld[3])  s_request <= o_mem_request;
                if (vld[4])  s_rspready <= o_rsp_ready;
                if (vld[5])  s_fetch <= o_fetch_valid;
                if (vld[6])  s_pc <= o_fetch_address;
                if (vld[7])  s_status <= o_status;
                if (vld[8])  s_barrier_gen <= o_barrier_gen;
                if (vld[9])  s_barrier_arrivals <= o_barrier_arrivals;
                if (vld[10]) s_rr_ptr <= o_rr_ptr;
            end

            case (phase)
                IDLE: if (ap_idle && !protocol_fault) begin
                    t_reset <= !initialized;
                    t_soft_reset <= initialized ? pending_soft_reset : 4'd0;
                    t_launch_valid <= initialized ? pending_launch : 4'd0;
                    t_launch_pcs <= pending_launch_pcs;
                    t_launch_masks <= pending_launch_masks;
                    t_config_valid <= initialized ? pending_cfg_valid : 4'd0;
                    t_config_lane <= pending_cfg_lane;
                    t_config_register <= pending_cfg_reg;
                    t_config_data <= pending_cfg_data;
                    t_instruction_valid <= initialized ? ins_full : 4'd0;
                    t_instruction <= ins_q;
                    t_instruction_fault <= ifault_q;
                    t_memready <= initialized && !memory_valid;
                    t_response_valid <= initialized && response_full;
                    t_response <= response_q;
                    t_barrier_valid <= 4'd0;
                    t_barrier_id <= 128'd0;

                    if (initialized) begin
                        pending_soft_reset <= 4'd0;
                        pending_launch <= 4'd0;
                        pending_cfg_valid <= 4'd0;
                    end
                    seen <= 11'd0;
                    phase <= START;
                end
                START: if (ap_done) phase <= COMMIT;
                       else if (ap_ready) phase <= RUN;
                RUN: if (ap_done) phase <= COMMIT;
                COMMIT: begin
                    if (seen != 11'h7ff) begin
                        protocol_fault <= 1'b1;
                    end else begin
                        initialized <= 1'b1;
                        ticks <= ticks + 64'd1;
                        status <= s_status;
                        done <= s_done;
                        fault <= s_fault;

                        // Detect terminal transitions across active CUs
                        if (({status[384], status[256], status[128], status[0]} != 4'd0) &&
                            ({s_status[384], s_status[256], s_status[128], s_status[0]} == 4'd0)) begin
                            if ((s_done & active_cu_mask) == active_cu_mask && active_cu_mask != 4'd0)
                                irq_pending[0] <= 1'b1;
                            if ((s_fault & active_cu_mask) != 4'd0)
                                irq_pending[1] <= 1'b1;
                            needs_reset <= 1'b1;
                        end else if ((s_fault & ~fault) != 4'd0) begin
                            irq_pending[1] <= 1'b1;
                            needs_reset <= 1'b1;
                        end

                        if (t_soft_reset != 4'd0) begin
                            ins_full <= 4'd0;
                            cu_fetch_owned <= 4'd0;
                            fetch_owned <= 1'b0;
                            fetch_req_valid <= 1'b0;
                        end else begin
                            for (c = 0; c < 4; c = c + 1) begin
                                if (t_instruction_valid[c] && s_fetch[c]) begin
                                    ins_full[c] <= 1'b0;
                                    cu_fetch_owned[c] <= 1'b0;
                                end else if (s_fetch[c] && !cu_fetch_owned[c]) begin
                                    cu_fetch_owned[c] <= 1'b1;
                                end
                            end
                        end

                        if (t_memready && s_mem) begin
                            memory_valid <= 1'b1;
                            memory_request <= s_request;
                        end
                        if (t_response_valid && s_rspready) begin
                            response_full <= 1'b0;
                        end

                        // Advance 4-tick autoseed if active, else complete waiting CSR write
                        if (autoseed_active && (t_config_valid != 4'd0)) begin
                            if (autoseed_lane == 2'd3) begin
                                autoseed_active <= 1'b0;
                                csr_Wait_tick <= 1'b0;
                                csr_full <= 1'b0;
                                csr_rsp_valid <= 1'b1;
                                csr_rsp_data <= 32'd0;
                                csr_rsp_error <= AXI_OKAY;
                            end else begin
                                autoseed_lane <= autoseed_lane + 2'd1;
                                pending_cfg_valid <= 4'hF;
                                pending_cfg_lane <= {4{6'd0, autoseed_lane + 2'd1}};
                                pending_cfg_reg <= {5'd3, 5'd3, 5'd3, 5'd3};
                                pending_cfg_data <= {
                                    autoseed_base + 32'd12 + {30'd0, autoseed_lane + 2'd1},
                                    autoseed_base + 32'd8  + {30'd0, autoseed_lane + 2'd1},
                                    autoseed_base + 32'd4  + {30'd0, autoseed_lane + 2'd1},
                                    autoseed_base + 32'd0  + {30'd0, autoseed_lane + 2'd1}
                                };
                            end
                        end else if (csr_full && csr_Wait_tick &&
                                     ((t_launch_valid != 4'd0) || (t_soft_reset != 4'd0) || (t_config_valid != 4'd0))) begin
                            csr_Wait_tick <= 1'b0;
                            csr_full <= 1'b0;
                            csr_rsp_valid <= 1'b1;
                            csr_rsp_data <= csr_rdata_q;
                            csr_rsp_error <= csr_err_q;
                        end
                    end
                    phase <= IDLE;
                end
            endcase

            irq <= |(irq_pending & irq_mask);
        end
    end
endmodule
`default_nettype wire
