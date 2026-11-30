`timescale 1ns/1ps
`default_nettype none

// Experimental single-clock backend router. All peers share a drained reset.
// AXI response codes are already translated by the system adapter/store.
// One host transaction owns the router until its response is consumed.
module modular_host_backend (
    input wire aclk,
    input wire aresetn,
    input wire backend_req_valid,
    output wire backend_req_ready,
    input wire backend_req_write,
    input wire [31:0] backend_req_address,
    input wire [31:0] backend_req_data,
    input wire [3:0] backend_req_strb,
    output wire backend_rsp_valid,
    input wire backend_rsp_ready,
    output reg [31:0] backend_rsp_data,
    output reg [1:0] backend_rsp_error,

    output wire system_req_valid,
    input wire system_req_ready,
    output wire system_req_write,
    output wire [31:0] system_req_address,
    output wire [31:0] system_req_data,
    output wire [3:0] system_req_strb,
    input wire system_rsp_valid,
    output wire system_rsp_ready,
    input wire [31:0] system_rsp_data,
    input wire [1:0] system_rsp_error,

    output wire load_valid,
    input wire load_ready,
    output reg [1:0] load_opcode,
    output reg [31:0] load_address,
    output reg [31:0] load_data,
    output reg [31:0] load_words,
    input wire load_rsp_valid,
    output wire load_rsp_ready,
    input wire [1:0] load_rsp_error,

    input wire image_valid,
    input wire [31:0] entry_pc,
    input wire [31:0] image_words,
    input wire engine_busy
);
    localparam [2:0] IDLE=0, DECODE=1, SYSTEM_SEND=2, SYSTEM_WAIT=3,
                     LOAD_SEND=4, LOAD_WAIT=5, RESPONSE=6;
    localparam [1:0] OKAY=0, SLVERR=2, DECERR=3;
    reg [2:0] state;
    reg write_q;
    reg [31:0] address_q, data_q;
    reg [3:0] strb_q;
    reg [31:0] stage_address, stage_data, stage_count;

    function [31:0] merge_bytes;
        input [31:0] old_value, new_value;
        input [3:0] strobes;
        integer i;
        begin
            for (i=0; i<4; i=i+1)
                merge_bytes[i*8 +: 8] = strobes[i] ?
                    new_value[i*8 +: 8] : old_value[i*8 +: 8];
        end
    endfunction

    assign backend_req_ready = aresetn && state == IDLE;
    assign backend_rsp_valid = aresetn && state == RESPONSE;
    assign system_req_valid = aresetn && state == SYSTEM_SEND;
    assign system_req_write = write_q;
    assign system_req_address = address_q;
    assign system_req_data = data_q;
    assign system_req_strb = strb_q;
    assign system_rsp_ready = aresetn && state == SYSTEM_WAIT;
    assign load_valid = aresetn && state == LOAD_SEND;
    assign load_rsp_ready = aresetn && state == LOAD_WAIT;

    always @(posedge aclk or negedge aresetn) begin
        if (!aresetn) begin
            state <= IDLE;
            write_q <= 0; address_q <= 0; data_q <= 0; strb_q <= 0;
            stage_address <= 0; stage_data <= 0; stage_count <= 0;
            load_opcode <= 0; load_address <= 0; load_data <= 0; load_words <= 0;
            backend_rsp_data <= 0; backend_rsp_error <= OKAY;
        end else begin
            case (state)
                IDLE: if (backend_req_valid && backend_req_ready) begin
                    write_q <= backend_req_write;
                    address_q <= backend_req_address;
                    data_q <= backend_req_data;
                    strb_q <= backend_req_strb;
                    state <= DECODE;
                end
                DECODE: begin
                    // Local errors/writes return zero. Forwarded payloads are
                    // opaque, including error responses with nonzero data.
                    backend_rsp_data <= 0;
                    backend_rsp_error <= OKAY;
                    state <= RESPONSE;
                    if (address_q[1:0] != 0) backend_rsp_error <= DECERR;
                    else if (address_q < 32'h00000100) state <= SYSTEM_SEND;
                    else begin
                        // Full 32-bit equality: no high-address aliases.
                        case (address_q)
                            32'h100, 32'h104, 32'h108, 32'h10c: begin
                                if (write_q) backend_rsp_error <= SLVERR;
                                else case (address_q)
                                    32'h100: backend_rsp_data <= 32'h4c445231;
                                    32'h104: backend_rsp_data <= {30'd0, engine_busy, image_valid};
                                    32'h108: backend_rsp_data <= entry_pc;
                                    32'h10c: backend_rsp_data <= image_words;
                                    default: ;
                                endcase
                            end
                            32'h110, 32'h114, 32'h118: begin
                                if (write_q) begin
                                    // Zero-strobe writes are harmless even
                                    // while busy; nonzero writes fail atomically.
                                    if (engine_busy && strb_q != 0)
                                        backend_rsp_error <= SLVERR;
                                    else case (address_q)
                                        32'h110: stage_address <= merge_bytes(stage_address, data_q, strb_q);
                                        32'h114: stage_data <= merge_bytes(stage_data, data_q, strb_q);
                                        32'h118: stage_count <= merge_bytes(stage_count, data_q, strb_q);
                                        default: ;
                                    endcase
                                end else case (address_q)
                                    32'h110: backend_rsp_data <= stage_address;
                                    32'h114: backend_rsp_data <= stage_data;
                                    32'h118: backend_rsp_data <= stage_count;
                                    default: ;
                                endcase
                            end
                            32'h11c: begin
                                if (!write_q || strb_q != 4'hf ||
                                    data_q[31:2] != 0 || data_q[1:0] == 3)
                                    backend_rsp_error <= SLVERR;
                                else begin
                                    // Do not pre-ACK or gate on busy here: the
                                    // store checks live busy/fetch ownership on
                                    // its eventual request handshake.
                                    load_opcode <= data_q[1:0];
                                    load_address <= stage_address;
                                    load_data <= stage_data;
                                    load_words <= stage_count;
                                    state <= LOAD_SEND;
                                end
                            end
                            default: backend_rsp_error <= DECERR;
                        endcase
                    end
                end
                SYSTEM_SEND: if (system_req_ready) state <= SYSTEM_WAIT;
                SYSTEM_WAIT: if (system_rsp_valid) begin
                    backend_rsp_data <= system_rsp_data;
                    backend_rsp_error <= system_rsp_error;
                    state <= RESPONSE;
                end
                LOAD_SEND: if (load_ready) state <= LOAD_WAIT;
                LOAD_WAIT: if (load_rsp_valid) begin
                    backend_rsp_data <= 0;
                    backend_rsp_error <= load_rsp_error;
                    state <= RESPONSE;
                end
                RESPONSE: if (backend_rsp_ready) state <= IDLE;
                default: state <= IDLE;
            endcase
        end
    end
endmodule
`default_nettype wire