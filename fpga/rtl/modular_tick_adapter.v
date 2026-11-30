`timescale 1ns/1ps
`default_nettype none

// One opaque logical command -> one non-overlapped ap_ctrl_hs invocation.
// This is NOT a per-signal CSR/fetch/memory logical-tick handshake bridge.
module modular_tick_adapter #(
    parameter integer WIDTH = 160,
    parameter integer RWIDTH = 128
) (
    input  wire                 aclk,
    input  wire                 aresetn,
    input  wire                 request_valid,
    output wire                 request_ready,
    input  wire [WIDTH-1:0]     request_payload,
    output wire                 result_valid,
    input  wire                 result_ready,
    output reg  [RWIDTH-1:0]    result_payload,
    output wire                 core_ap_start,
    input  wire                 core_ap_done,
    input  wire                 core_ap_idle,
    input  wire                 core_ap_ready,
    output reg  [WIDTH-1:0]     core_request,
    input  wire [RWIDTH-1:0]    core_result
);
    localparam [2:0] EMPTY = 3'd0, WAIT_IDLE = 3'd1,
                     START = 3'd2, RUN = 3'd3, RESULT = 3'd4;
    reg [2:0] state;

    assign request_ready = aresetn && state == EMPTY;
    assign result_valid = aresetn && state == RESULT;
    assign core_ap_start = aresetn && state == START;

    // Asynchronous assertion; integration must synchronize reset release and
    // reset/flush the core and both endpoints together. No autonomous retries.
    always @(posedge aclk or negedge aresetn) begin
        if (!aresetn) begin
            state <= EMPTY;
            core_request <= {WIDTH{1'b0}};
            result_payload <= {RWIDTH{1'b0}};
        end else begin
            case (state)
                EMPTY: if (request_valid) begin
                    core_request <= request_payload;
                    state <= WAIT_IDLE;
                end
                WAIT_IDLE: if (core_ap_idle) state <= START;
                START: begin
                    // Done wins when ready and done coincide. Deassert start
                    // on the acknowledging edge, never wait for idle again
                    // with start high (which could auto-restart the core).
                    if (core_ap_done) begin
                        result_payload <= core_result;
                        state <= RESULT;
                    end else if (core_ap_ready) state <= RUN;
                end
                RUN: if (core_ap_done) begin
                    result_payload <= core_result;
                    state <= RESULT;
                end
                RESULT: if (result_ready) state <= EMPTY;
                default: state <= EMPTY;
            endcase
        end
    end
endmodule

`default_nettype wire