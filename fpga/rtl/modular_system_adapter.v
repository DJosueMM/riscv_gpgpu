`timescale 1ns/1ps
`default_nettype none

// Experimental single-clock shell for the bounded modular_system_tick HLS IP.
// One invocation at a time, immutable inputs until completion. Every HLS
// ap_vld output is captured separately (they need not coincide with ap_done).
// Reset is a drained-system reset ONLY: all endpoints and IP share it.
module modular_system_adapter (
    input wire aclk, input wire aresetn,
    input wire csr_req_valid, output wire csr_req_ready,
    input wire csr_req_write, input wire [31:0] csr_req_address,
    input wire [31:0] csr_req_data, input wire [3:0] csr_req_strb,
    output reg csr_rsp_valid, input wire csr_rsp_ready,
    output reg [31:0] csr_rsp_data, output reg [1:0] csr_rsp_error,
    output reg fetch_req_valid, input wire fetch_req_ready,
    output reg [31:0] fetch_req_address,
    input wire instruction_valid, output wire instruction_ready,
    input wire [31:0] instruction, input wire instruction_fault,
    output reg memory_valid, input wire memory_ready,
    output reg [159:0] memory_request,
    input wire response_valid, output wire response_ready,
    input wire [127:0] response,
    output reg irq, output reg [3:0] irq_pending,
    output reg [127:0] status,
    output reg protocol_fault,
    output reg [63:0] ticks
);
    localparam IDLE=0, START=1, RUN=2, COMMIT=3;
    reg [1:0] phase;
    reg initialized;
    reg csr_full, csr_write_q;
    reg [31:0] csr_address_q, csr_data_q;
    reg [3:0] csr_strb_q;
    reg fetch_owned, instruction_full, instruction_fault_q;
    reg [31:0] instruction_q;
    reg response_full;
    reg [127:0] response_q;

    // Frozen invocation inputs. Capacity in output slots is reserved at launch;
    // only this invocation writes them. Drains during RUN are harmless.
    reg t_reset, t_csr, t_write, t_instruction, t_ifault, t_memready, t_response;
    reg [31:0] t_address, t_data, t_ins;
    reg [3:0] t_strb;
    reg [127:0] t_rsp;
    wire done, idle, ready;
    wire [34:0] o_csr;
    wire o_fetch, o_mem, o_rspready, o_irq;
    wire [31:0] o_pc;
    wire [159:0] o_request;
    wire [3:0] o_pending;
    wire [127:0] o_status;
    wire [8:0] vld;
    reg [8:0] seen;
    reg [34:0] s_csr;
    reg s_fetch, s_mem, s_rspready, s_irq;
    reg [31:0] s_pc;
    reg [159:0] s_request;
    reg [3:0] s_pending;
    reg [127:0] s_status;

    assign csr_req_ready = aresetn && initialized && !csr_full;
    assign instruction_ready = aresetn && initialized && fetch_owned &&
                               !fetch_req_valid && !instruction_full;
    assign response_ready = aresetn && initialized && !response_full;

    modular_system_tick core (
        .ap_clk(aclk), .ap_rst(!aresetn), .ap_start(phase == START),
        .ap_done(done), .ap_idle(idle), .ap_ready(ready),
        .hard_reset(t_reset), .csr_valid(t_csr), .csr_write(t_write),
        .csr_address(t_address), .csr_data(t_data), .csr_strobes(t_strb),
        .instruction_valid(t_instruction), .instruction(t_ins),
        .instruction_fault(t_ifault), .memory_ready(t_memready),
        .response_valid(t_response), .response(t_rsp),
        .csr_response(o_csr), .csr_response_ap_vld(vld[0]),
        .fetch_valid(o_fetch), .fetch_valid_ap_vld(vld[1]),
        .fetch_address(o_pc), .fetch_address_ap_vld(vld[2]),
        .memory_valid(o_mem), .memory_valid_ap_vld(vld[3]),
        .memory_request(o_request), .memory_request_ap_vld(vld[4]),
        .response_ready(o_rspready), .response_ready_ap_vld(vld[5]),
        .irq(o_irq), .irq_ap_vld(vld[6]),
        .irq_pending(o_pending), .irq_pending_ap_vld(vld[7]),
        .status(o_status), .status_ap_vld(vld[8])
    );

    always @(posedge aclk or negedge aresetn) begin
        if (!aresetn) begin
            phase <= IDLE; initialized <= 0;
            csr_full <= 0; csr_write_q <= 0; csr_address_q <= 0;
            csr_data_q <= 0; csr_strb_q <= 0;
            fetch_owned <= 0; fetch_req_valid <= 0; fetch_req_address <= 0;
            instruction_full <= 0; instruction_q <= 0; instruction_fault_q <= 0;
            response_full <= 0; response_q <= 0;
            csr_rsp_valid <= 0; csr_rsp_data <= 0; csr_rsp_error <= 0;
            memory_valid <= 0; memory_request <= 0;
            irq <= 0; irq_pending <= 0; status <= 0; ticks <= 0;
            protocol_fault <= 0; seen <= 0;
            t_reset <= 1; t_csr <= 0; t_write <= 0; t_instruction <= 0;
            t_ifault <= 0; t_memready <= 0; t_response <= 0;
            t_address <= 0; t_data <= 0; t_strb <= 0; t_ins <= 0; t_rsp <= 0;
            s_csr <= 0; s_fetch <= 0; s_pc <= 0; s_mem <= 0;
            s_request <= 0; s_rspready <= 0; s_irq <= 0; s_pending <= 0; s_status <= 0;
        end else begin
            if (csr_req_valid && csr_req_ready) begin
                csr_full <= 1; csr_write_q <= csr_req_write;
                csr_address_q <= csr_req_address; csr_data_q <= csr_req_data;
                csr_strb_q <= csr_req_strb;
            end
            if (instruction_valid && instruction_ready) begin
                instruction_full <= 1; instruction_q <= instruction;
                instruction_fault_q <= instruction_fault;
            end
            if (response_valid && response_ready) begin
                response_full <= 1; response_q <= response;
            end
            if (csr_rsp_valid && csr_rsp_ready) csr_rsp_valid <= 0;
            if (memory_valid && memory_ready) memory_valid <= 0;
            if (fetch_req_valid && fetch_req_ready) fetch_req_valid <= 0;

            if (phase == START || phase == RUN) begin
                seen <= seen | vld;
                if (vld[0]) s_csr <= o_csr;
                if (vld[1]) s_fetch <= o_fetch;
                if (vld[2]) s_pc <= o_pc;
                if (vld[3]) s_mem <= o_mem;
                if (vld[4]) s_request <= o_request;
                if (vld[5]) s_rspready <= o_rspready;
                if (vld[6]) s_irq <= o_irq;
                if (vld[7]) s_pending <= o_pending;
                if (vld[8]) s_status <= o_status;
            end
            case (phase)
                IDLE: if (idle && !protocol_fault) begin
                    t_reset <= !initialized;
                    t_csr <= initialized && csr_full && !csr_rsp_valid;
                    t_write <= csr_write_q; t_address <= csr_address_q;
                    t_data <= csr_data_q; t_strb <= csr_strb_q;
                    t_instruction <= initialized && instruction_full;
                    t_ins <= instruction_q; t_ifault <= instruction_fault_q;
                    t_memready <= initialized && !memory_valid;
                    t_response <= initialized && response_full; t_rsp <= response_q;
                    seen <= 0; phase <= START;
                end
                START: if (done) phase <= COMMIT;
                       else if (ready) phase <= RUN;
                RUN: if (done) phase <= COMMIT;
                COMMIT: begin
                    // Outputs are now captured, even if their vld was on done.
                    // Fail closed on an incompatible generated interface.
                    if (seen != 9'h1ff || (t_csr && !s_csr[34]))
                        protocol_fault <= 1;
                    else begin
                        initialized <= 1; ticks <= ticks + 1;
                        irq <= s_irq; irq_pending <= s_pending; status <= s_status;
                        if (t_csr) begin
                            csr_full <= 0; csr_rsp_valid <= 1;
                            csr_rsp_data <= s_csr[31:0];
                            // Logical CSR: OK=0, address=1, access=2,
                            // rejected=3. AXI: OKAY=0, SLVERR=2, DECERR=3.
                            case (s_csr[33:32])
                                0: csr_rsp_error <= 2'b00;
                                1: csr_rsp_error <= 2'b11;
                                default: csr_rsp_error <= 2'b10;
                            endcase
                        end
                        if (t_memready && s_mem) begin
                            memory_valid <= 1; memory_request <= s_request;
                        end
                        if (t_response && s_rspready) response_full <= 0;
                        // Fetch request ownership lasts until HLS consumes its
                        // response, not until the external request is accepted.
                        if (t_instruction && s_fetch) begin
                            instruction_full <= 0; fetch_owned <= 0;
                        end else if (s_fetch && !fetch_owned) begin
                            fetch_owned <= 1; fetch_req_valid <= 1;
                            fetch_req_address <= s_pc;
                        end
                    end
                    phase <= IDLE;
                end
            endcase
        end
    end
endmodule
`default_nettype wire