`timescale 1ns/1ps
`default_nettype none

// Experimental uncached, one-request/one-response adapter. Reset is legal only
// when the entire system is drained; it cannot cancel an accepted AXI transfer.
// Bounds are deliberately wider than AXI addresses: invalid configurations must
// fail closed, not silently truncate. Addresses are absolute, never rebased.
module modular_axi_memory #(
    parameter [63:0] BASE_ADDR = 64'h0000000000000000,
    parameter [63:0] LIMIT_ADDR = 64'h00000000ffffffff
) (
    input wire aclk, input wire aresetn,
    input wire memory_valid, output wire memory_ready,
    input wire [159:0] memory_request,
    output wire response_valid, input wire response_ready,
    output reg [127:0] response,
    output reg protocol_fault,

    output wire [0:0] m_axi_awid,
    output wire [31:0] m_axi_awaddr,
    output wire [7:0] m_axi_awlen,
    output wire [2:0] m_axi_awsize,
    output wire [1:0] m_axi_awburst,
    output wire m_axi_awlock,
    output wire [3:0] m_axi_awcache,
    output wire [2:0] m_axi_awprot,
    output wire [3:0] m_axi_awqos,
    output wire m_axi_awvalid, input wire m_axi_awready,
    output wire [31:0] m_axi_wdata,
    output wire [3:0] m_axi_wstrb,
    output wire m_axi_wlast,
    output wire m_axi_wvalid, input wire m_axi_wready,
    input wire [0:0] m_axi_bid,
    input wire [1:0] m_axi_bresp,
    input wire m_axi_bvalid, output wire m_axi_bready,
    output wire [0:0] m_axi_arid,
    output wire [31:0] m_axi_araddr,
    output wire [7:0] m_axi_arlen,
    output wire [2:0] m_axi_arsize,
    output wire [1:0] m_axi_arburst,
    output wire m_axi_arlock,
    output wire [3:0] m_axi_arcache,
    output wire [2:0] m_axi_arprot,
    output wire [3:0] m_axi_arqos,
    output wire m_axi_arvalid, input wire m_axi_arready,
    input wire [0:0] m_axi_rid,
    input wire [31:0] m_axi_rdata,
    input wire [1:0] m_axi_rresp,
    input wire m_axi_rlast,
    input wire m_axi_rvalid, output wire m_axi_rready
);
    localparam IDLE=3'd0, READ_ADDR=3'd1, READ_DATA=3'd2,
               READ_DRAIN=3'd3, WRITE=3'd4, RESPONSE=3'd5;
    reg [2:0] state;
    reg [31:0] address_q, data_q;
    reg aw_done, w_done;
    wire [63:0] address_ext = {32'b0, memory_request[31:0]};
    wire [63:0] last_byte = address_ext + 64'd3;
    wire window_ok = (BASE_ADDR <= LIMIT_ADDR) &&
                     (BASE_ADDR <= 64'hffffffff) &&
                     (LIMIT_ADDR <= 64'hffffffff) &&
                     (address_ext >= BASE_ADDR) &&
                     (last_byte <= LIMIT_ADDR) &&
                     (last_byte <= 64'hffffffff);
    // Deterministic precedence: unsupported, alignment, aperture/bus.
    wire [3:0] request_fault =
        (memory_request[159:135] != 0 || memory_request[134:133] != 2 ||
         memory_request[132:129] != 15) ? 4'd4 :
        (memory_request[1:0] != 0) ? 4'd3 : !window_ok ? 4'd1 : 4'd0;

    assign memory_ready = aresetn && state == IDLE;
    assign response_valid = aresetn && state == RESPONSE;
    assign m_axi_awid = 0;
    assign m_axi_awaddr = address_q;
    assign m_axi_awlen = 0;
    assign m_axi_awsize = 3'd2;
    assign m_axi_awburst = 2'b01;
    assign m_axi_awlock = 0;
    assign m_axi_awcache = 0;
    assign m_axi_awprot = 0;
    assign m_axi_awqos = 0;
    assign m_axi_awvalid = aresetn && state == WRITE && !aw_done;
    assign m_axi_wdata = data_q;
    assign m_axi_wstrb = 4'hf;
    assign m_axi_wlast = 1;
    assign m_axi_wvalid = aresetn && state == WRITE && !w_done;
    assign m_axi_bready = aresetn && state == WRITE && aw_done && w_done;
    assign m_axi_arid = 0;
    assign m_axi_araddr = address_q;
    assign m_axi_arlen = 0;
    assign m_axi_arsize = 3'd2;
    assign m_axi_arburst = 2'b01;
    assign m_axi_arlock = 0;
    assign m_axi_arcache = 0;
    assign m_axi_arprot = 0;
    assign m_axi_arqos = 0;
    assign m_axi_arvalid = aresetn && state == READ_ADDR;
    assign m_axi_rready = aresetn && (state == READ_DATA || state == READ_DRAIN);

    always @(posedge aclk or negedge aresetn) begin
        if (!aresetn) begin
            state <= IDLE;
            address_q <= 0; data_q <= 0;
            aw_done <= 0; w_done <= 0;
            response <= 0; protocol_fault <= 0;
        end else begin
            case (state)
                IDLE: if (memory_valid && memory_ready) begin
                    // Exact memory_protocol.h tags, and zero all reserved/data.
                    response <= {28'b0, request_fault, memory_request[127:64], 32'b0};
                    address_q <= memory_request[31:0];
                    data_q <= memory_request[63:32];
                    aw_done <= 0; w_done <= 0;
                    if (request_fault != 0) state <= RESPONSE;
                    else if (memory_request[128]) state <= WRITE;
                    else state <= READ_ADDR;
                end
                READ_ADDR: if (m_axi_arvalid && m_axi_arready) state <= READ_DATA;
                READ_DATA: if (m_axi_rvalid && m_axi_rready) begin
                    if (m_axi_rid != 0 || !m_axi_rlast) begin
                        response[99:96] <= 4'd2;
                        protocol_fault <= 1;
                    end else if (m_axi_rresp != 0) response[99:96] <= 4'd1;
                    else response[31:0] <= m_axi_rdata;
                    if (m_axi_rlast) state <= RESPONSE;
                    else state <= READ_DRAIN;
                end
                READ_DRAIN: if (m_axi_rvalid && m_axi_rready) begin
                    // The first missing LAST already made this a protocol error.
                    // Consume all remaining beats, regardless of ID or RRESP.
                    if (m_axi_rlast) state <= RESPONSE;
                end
                WRITE: begin
                    if (m_axi_awvalid && m_axi_awready) aw_done <= 1;
                    if (m_axi_wvalid && m_axi_wready) w_done <= 1;
                    if (m_axi_bvalid && m_axi_bready) begin
                        if (m_axi_bid != 0) begin
                            response[99:96] <= 4'd2;
                            protocol_fault <= 1;
                        end else if (m_axi_bresp != 0) response[99:96] <= 4'd1;
                        state <= RESPONSE;
                    end
                end
                RESPONSE: if (response_valid && response_ready) state <= IDLE;
                default: state <= IDLE;
            endcase
        end
    end
endmodule
`default_nettype wire
