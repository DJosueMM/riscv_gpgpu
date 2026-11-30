`timescale 1ns/1ps
`default_nettype none

// Experimental single-domain physical composition. Reset only at startup or
// with ALL host, fetch, engine and external AXI transactions drained.
// The real generated modular_system_tick is instantiated by system_adapter.
module modular_single_core_top #(
    parameter integer PROGRAM_WORDS = 256,
    parameter [31:0] BASE_PC = 32'h00000000,
    parameter [63:0] MEMORY_BASE_ADDR = 64'h0000000000000000,
    parameter [63:0] MEMORY_LIMIT_ADDR = 64'h00000000ffffffff
) (
    input  wire        aclk,
    input  wire        aresetn,

    input  wire [31:0] s_axi_awaddr,
    input  wire [2:0]  s_axi_awprot,
    input  wire        s_axi_awvalid,
    output wire        s_axi_awready,
    input  wire [31:0] s_axi_wdata,
    input  wire [3:0]  s_axi_wstrb,
    input  wire        s_axi_wvalid,
    output wire        s_axi_wready,
    output wire [1:0]  s_axi_bresp,
    output wire        s_axi_bvalid,
    input  wire        s_axi_bready,
    input  wire [31:0] s_axi_araddr,
    input  wire [2:0]  s_axi_arprot,
    input  wire        s_axi_arvalid,
    output wire        s_axi_arready,
    output wire [31:0] s_axi_rdata,
    output wire [1:0]  s_axi_rresp,
    output wire        s_axi_rvalid,
    input  wire        s_axi_rready,

    output wire [0:0]  m_axi_awid,
    output wire [31:0] m_axi_awaddr,
    output wire [7:0]  m_axi_awlen,
    output wire [2:0]  m_axi_awsize,
    output wire [1:0]  m_axi_awburst,
    output wire        m_axi_awlock,
    output wire [3:0]  m_axi_awcache,
    output wire [2:0]  m_axi_awprot,
    output wire [3:0]  m_axi_awqos,
    output wire        m_axi_awvalid,
    input  wire        m_axi_awready,
    output wire [31:0] m_axi_wdata,
    output wire [3:0]  m_axi_wstrb,
    output wire        m_axi_wlast,
    output wire        m_axi_wvalid,
    input  wire        m_axi_wready,
    input  wire [0:0]  m_axi_bid,
    input  wire [1:0]  m_axi_bresp,
    input  wire        m_axi_bvalid,
    output wire        m_axi_bready,
    output wire [0:0]  m_axi_arid,
    output wire [31:0] m_axi_araddr,
    output wire [7:0]  m_axi_arlen,
    output wire [2:0]  m_axi_arsize,
    output wire [1:0]  m_axi_arburst,
    output wire        m_axi_arlock,
    output wire [3:0]  m_axi_arcache,
    output wire [2:0]  m_axi_arprot,
    output wire [3:0]  m_axi_arqos,
    output wire        m_axi_arvalid,
    input  wire        m_axi_arready,
    input  wire [0:0]  m_axi_rid,
    input  wire [31:0] m_axi_rdata,
    input  wire [1:0]  m_axi_rresp,
    input  wire        m_axi_rlast,
    input  wire        m_axi_rvalid,
    output wire        m_axi_rready,

    output wire        irq,
    output wire [3:0]  irq_pending,
    output wire [127:0] status,
    output wire        protocol_fault,
    output wire [63:0] ticks
);
    // Asynchronous assertion, two-edge synchronized release. All children see
    // this SAME reset; no clock gating, generated clock or separate reset tree.
    (* ASYNC_REG = "TRUE" *) reg [1:0] reset_release;
    wire resetn = reset_release[1];
    always @(posedge aclk or negedge aresetn) begin
        if (!aresetn) reset_release <= 2'b00;
        else reset_release <= {reset_release[0], 1'b1};
    end

    wire host_req_valid, host_req_ready, host_req_write;
    wire [31:0] host_req_address, host_req_data;
    wire [3:0] host_req_strb;
    wire host_rsp_valid, host_rsp_ready;
    wire [31:0] host_rsp_data;
    wire [1:0] host_rsp_error;
    wire system_req_valid, system_req_ready, system_req_write;
    wire [31:0] system_req_address, system_req_data;
    wire [3:0] system_req_strb;
    wire system_rsp_valid, system_rsp_ready;
    wire [31:0] system_rsp_data;
    wire [1:0] system_rsp_error;
    wire load_valid, load_ready, load_rsp_valid, load_rsp_ready;
    wire [1:0] load_opcode, load_rsp_error;
    wire [31:0] load_address, load_data, load_words;
    wire image_valid;
    wire [31:0] entry_pc, image_words;
    wire fetch_req_valid, fetch_req_ready;
    wire [31:0] fetch_req_address;
    wire instruction_valid, instruction_ready, instruction_fault;
    wire [31:0] instruction;
    wire memory_valid, memory_ready, response_valid, response_ready;
    wire [159:0] memory_request;
    wire [127:0] response;
    wire adapter_protocol_fault, memory_protocol_fault;

    // START's post-transition status commits with its CSR response, before the
    // serialized host router can dispatch any later loader command. The store
    // itself tracks accepted fetch -> instruction handshake and rejects loading
    // with that response pending (including its consumption edge). No private
    // adapter fetch_owned reference or speculative START decoder is needed.
    wire engine_busy = status[0];
    assign protocol_fault = adapter_protocol_fault | memory_protocol_fault;

    modular_axil_bridge bus_bridge (
        .aclk(aclk), .aresetn(resetn),
        .s_axi_awaddr(s_axi_awaddr), .s_axi_awprot(s_axi_awprot),
        .s_axi_awvalid(s_axi_awvalid), .s_axi_awready(s_axi_awready),
        .s_axi_wdata(s_axi_wdata), .s_axi_wstrb(s_axi_wstrb),
        .s_axi_wvalid(s_axi_wvalid), .s_axi_wready(s_axi_wready),
        .s_axi_bresp(s_axi_bresp), .s_axi_bvalid(s_axi_bvalid), .s_axi_bready(s_axi_bready),
        .s_axi_araddr(s_axi_araddr), .s_axi_arprot(s_axi_arprot),
        .s_axi_arvalid(s_axi_arvalid), .s_axi_arready(s_axi_arready),
        .s_axi_rdata(s_axi_rdata), .s_axi_rresp(s_axi_rresp),
        .s_axi_rvalid(s_axi_rvalid), .s_axi_rready(s_axi_rready),
        .backend_req_valid(host_req_valid), .backend_req_ready(host_req_ready),
        .backend_req_write(host_req_write), .backend_req_address(host_req_address),
        .backend_req_data(host_req_data), .backend_req_strb(host_req_strb),
        .backend_rsp_valid(host_rsp_valid), .backend_rsp_ready(host_rsp_ready),
        .backend_rsp_data(host_rsp_data), .backend_rsp_error(host_rsp_error)
    );

    modular_host_backend host_backend (
        .aclk(aclk), .aresetn(resetn),
        .backend_req_valid(host_req_valid), .backend_req_ready(host_req_ready),
        .backend_req_write(host_req_write), .backend_req_address(host_req_address),
        .backend_req_data(host_req_data), .backend_req_strb(host_req_strb),
        .backend_rsp_valid(host_rsp_valid), .backend_rsp_ready(host_rsp_ready),
        .backend_rsp_data(host_rsp_data), .backend_rsp_error(host_rsp_error),
        .system_req_valid(system_req_valid), .system_req_ready(system_req_ready),
        .system_req_write(system_req_write), .system_req_address(system_req_address),
        .system_req_data(system_req_data), .system_req_strb(system_req_strb),
        .system_rsp_valid(system_rsp_valid), .system_rsp_ready(system_rsp_ready),
        .system_rsp_data(system_rsp_data), .system_rsp_error(system_rsp_error),
        .load_valid(load_valid), .load_ready(load_ready), .load_opcode(load_opcode),
        .load_address(load_address), .load_data(load_data), .load_words(load_words),
        .load_rsp_valid(load_rsp_valid), .load_rsp_ready(load_rsp_ready),
        .load_rsp_error(load_rsp_error), .image_valid(image_valid),
        .entry_pc(entry_pc), .image_words(image_words), .engine_busy(engine_busy)
    );

    modular_system_adapter system_adapter (
        .aclk(aclk), .aresetn(resetn),
        .csr_req_valid(system_req_valid), .csr_req_ready(system_req_ready),
        .csr_req_write(system_req_write), .csr_req_address(system_req_address),
        .csr_req_data(system_req_data), .csr_req_strb(system_req_strb),
        .csr_rsp_valid(system_rsp_valid), .csr_rsp_ready(system_rsp_ready),
        .csr_rsp_data(system_rsp_data), .csr_rsp_error(system_rsp_error),
        .fetch_req_valid(fetch_req_valid), .fetch_req_ready(fetch_req_ready),
        .fetch_req_address(fetch_req_address), .instruction_valid(instruction_valid),
        .instruction_ready(instruction_ready), .instruction(instruction),
        .instruction_fault(instruction_fault), .memory_valid(memory_valid),
        .memory_ready(memory_ready), .memory_request(memory_request),
        .response_valid(response_valid), .response_ready(response_ready), .response(response),
        .irq(irq), .irq_pending(irq_pending), .status(status),
        .protocol_fault(adapter_protocol_fault), .ticks(ticks)
    );

    modular_program_store #(.WORDS(PROGRAM_WORDS), .BASE_PC(BASE_PC)) program_store (
        .aclk(aclk), .aresetn(resetn), .engine_busy(engine_busy),
        .load_valid(load_valid), .load_ready(load_ready), .load_opcode(load_opcode),
        .load_address(load_address), .load_data(load_data), .load_words(load_words),
        .load_rsp_valid(load_rsp_valid), .load_rsp_ready(load_rsp_ready),
        .load_rsp_error(load_rsp_error),
        .fetch_req_valid(fetch_req_valid), .fetch_req_ready(fetch_req_ready),
        .fetch_req_address(fetch_req_address), .instruction_valid(instruction_valid),
        .instruction_ready(instruction_ready), .instruction(instruction),
        .instruction_fault(instruction_fault), .image_valid(image_valid),
        .entry_pc(entry_pc), .image_words(image_words)
    );

    modular_axi_memory #(
        .BASE_ADDR(MEMORY_BASE_ADDR), .LIMIT_ADDR(MEMORY_LIMIT_ADDR)
    ) memory_adapter (
        .aclk(aclk), .aresetn(resetn),
        .memory_valid(memory_valid), .memory_ready(memory_ready), .memory_request(memory_request),
        .response_valid(response_valid), .response_ready(response_ready), .response(response),
        .protocol_fault(memory_protocol_fault),
        .m_axi_awid(m_axi_awid), .m_axi_awaddr(m_axi_awaddr), .m_axi_awlen(m_axi_awlen),
        .m_axi_awsize(m_axi_awsize), .m_axi_awburst(m_axi_awburst), .m_axi_awlock(m_axi_awlock),
        .m_axi_awcache(m_axi_awcache), .m_axi_awprot(m_axi_awprot), .m_axi_awqos(m_axi_awqos),
        .m_axi_awvalid(m_axi_awvalid), .m_axi_awready(m_axi_awready),
        .m_axi_wdata(m_axi_wdata), .m_axi_wstrb(m_axi_wstrb), .m_axi_wlast(m_axi_wlast),
        .m_axi_wvalid(m_axi_wvalid), .m_axi_wready(m_axi_wready),
        .m_axi_bid(m_axi_bid), .m_axi_bresp(m_axi_bresp),
        .m_axi_bvalid(m_axi_bvalid), .m_axi_bready(m_axi_bready),
        .m_axi_arid(m_axi_arid), .m_axi_araddr(m_axi_araddr), .m_axi_arlen(m_axi_arlen),
        .m_axi_arsize(m_axi_arsize), .m_axi_arburst(m_axi_arburst), .m_axi_arlock(m_axi_arlock),
        .m_axi_arcache(m_axi_arcache), .m_axi_arprot(m_axi_arprot), .m_axi_arqos(m_axi_arqos),
        .m_axi_arvalid(m_axi_arvalid), .m_axi_arready(m_axi_arready),
        .m_axi_rid(m_axi_rid), .m_axi_rdata(m_axi_rdata), .m_axi_rresp(m_axi_rresp),
        .m_axi_rlast(m_axi_rlast), .m_axi_rvalid(m_axi_rvalid), .m_axi_rready(m_axi_rready)
    );
endmodule
`default_nettype wire