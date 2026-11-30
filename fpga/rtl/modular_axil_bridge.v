`timescale 1ns/1ps
`default_nettype none

// Single-clock, bounded AXI4-Lite to CSR request/response bridge.
// Reset cancels ALL transactions; the master and backend must share that reset.
// No CSR decoding, address truncation, HLS interface, timeout, or CDC is here.
module modular_axil_bridge (
    input  wire        aclk,
    input  wire        aresetn,
    input  wire [31:0] s_axi_awaddr,
    input  wire [2:0]  s_axi_awprot, // Accepted, not interpreted.
    input  wire        s_axi_awvalid,
    output wire        s_axi_awready,
    input  wire [31:0] s_axi_wdata,
    input  wire [3:0]  s_axi_wstrb,
    input  wire        s_axi_wvalid,
    output wire        s_axi_wready,
    output reg  [1:0]  s_axi_bresp,
    output reg         s_axi_bvalid,
    input  wire        s_axi_bready,
    input  wire [31:0] s_axi_araddr,
    input  wire [2:0]  s_axi_arprot, // Accepted, not interpreted.
    input  wire        s_axi_arvalid,
    output wire        s_axi_arready,
    output reg  [31:0] s_axi_rdata,
    output reg  [1:0]  s_axi_rresp,
    output reg         s_axi_rvalid,
    input  wire        s_axi_rready,

    output wire        backend_req_valid,
    output reg         backend_req_write,
    output reg  [31:0] backend_req_address,
    output reg  [31:0] backend_req_data,
    output reg  [3:0]  backend_req_strb,
    input  wire        backend_req_ready,
    input  wire        backend_rsp_valid,
    output wire        backend_rsp_ready,
    input  wire [31:0] backend_rsp_data,
    // AXI response encoding: 00 OKAY, 10 SLVERR, 11 DECERR.
    // Reserved 01 is defensively converted to SLVERR (Lite has no EXOKAY).
    input  wire [1:0]  backend_rsp_error
);
    localparam [1:0] IDLE = 2'd0, SEND = 2'd1, WAIT_RSP = 2'd2;
    reg [1:0] state;
    reg aw_full, w_full, ar_full;
    reg [31:0] aw_address, w_data, ar_address;
    reg [3:0] w_strb;
    reg write_issued, read_issued;
    reg prefer_write;
    wire write_pending = aw_full && w_full && !write_issued;
    wire read_pending = ar_full && !read_issued;
    wire [1:0] response = (backend_rsp_error == 2'b01)
                         ? 2'b10 : backend_rsp_error;

    // Slots remain occupied through B/R consumption, not merely dispatch.
    // Conservative bubbles avoid accepting a replacement on the retirement edge.
    assign s_axi_awready = aresetn && !aw_full;
    assign s_axi_wready  = aresetn && !w_full;
    assign s_axi_arready = aresetn && !ar_full;
    assign backend_req_valid = aresetn && (state == SEND);
    assign backend_rsp_ready = aresetn && (state == WAIT_RSP);

    always @(posedge aclk or negedge aresetn) begin
        if (!aresetn) begin
            state <= IDLE;
            aw_full <= 1'b0;
            w_full <= 1'b0;
            ar_full <= 1'b0;
            aw_address <= 32'b0;
            w_data <= 32'b0;
            w_strb <= 4'b0;
            ar_address <= 32'b0;
            write_issued <= 1'b0;
            read_issued <= 1'b0;
            prefer_write <= 1'b1;
            backend_req_write <= 1'b0;
            backend_req_address <= 32'b0;
            backend_req_data <= 32'b0;
            backend_req_strb <= 4'b0;
            s_axi_bvalid <= 1'b0;
            s_axi_bresp <= 2'b00;
            s_axi_rvalid <= 1'b0;
            s_axi_rresp <= 2'b00;
            s_axi_rdata <= 32'b0;
        end else begin
            if (s_axi_awvalid && s_axi_awready) begin
                aw_full <= 1'b1;
                aw_address <= s_axi_awaddr;
            end
            if (s_axi_wvalid && s_axi_wready) begin
                w_full <= 1'b1;
                w_data <= s_axi_wdata;
                w_strb <= s_axi_wstrb;
            end
            if (s_axi_arvalid && s_axi_arready) begin
                ar_full <= 1'b1;
                ar_address <= s_axi_araddr;
            end
            if (s_axi_bvalid && s_axi_bready) begin
                s_axi_bvalid <= 1'b0;
                aw_full <= 1'b0;
                w_full <= 1'b0;
                write_issued <= 1'b0;
            end
            if (s_axi_rvalid && s_axi_rready) begin
                s_axi_rvalid <= 1'b0;
                ar_full <= 1'b0;
                read_issued <= 1'b0;
            end

            case (state)
                IDLE: begin
                    if (write_pending && (!read_pending || prefer_write)) begin
                        backend_req_write <= 1'b1;
                        backend_req_address <= aw_address;
                        backend_req_data <= w_data;
                        backend_req_strb <= w_strb;
                        write_issued <= 1'b1;
                        prefer_write <= 1'b0;
                        state <= SEND;
                    end else if (read_pending) begin
                        backend_req_write <= 1'b0;
                        backend_req_address <= ar_address;
                        backend_req_data <= 32'b0;
                        backend_req_strb <= 4'b0;
                        read_issued <= 1'b1;
                        prefer_write <= 1'b1;
                        state <= SEND;
                    end
                end
                SEND: if (backend_req_ready) state <= WAIT_RSP;
                WAIT_RSP: begin
                    if (backend_rsp_valid) begin
                        // Ownership is the latched SEND payload, never a live
                        // arbitration decision. The destination slot is reserved.
                        if (backend_req_write) begin
                            s_axi_bvalid <= 1'b1;
                            s_axi_bresp <= response;
                        end else begin
                            s_axi_rvalid <= 1'b1;
                            s_axi_rdata <= backend_rsp_data;
                            s_axi_rresp <= response;
                        end
                        state <= IDLE;
                    end
                end
                default: state <= IDLE;
            endcase
        end
    end
endmodule
`default_nettype wire