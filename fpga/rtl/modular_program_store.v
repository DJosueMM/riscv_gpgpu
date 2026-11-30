`timescale 1ns/1ps
`default_nettype none

// Experimental host-neutral store, not an AXI-Lite peripheral. Reset is legal
// only when both endpoints and the engine are drained. RAM is never reset.
module modular_program_store #(
    parameter integer WORDS = 256,
    parameter [31:0] BASE_PC = 32'h00000000
) (
    input wire aclk,
    input wire aresetn,
    input wire engine_busy,
    input wire load_valid,
    output wire load_ready,
    input wire [1:0] load_opcode,
    input wire [31:0] load_address,
    input wire [31:0] load_data,
    input wire [31:0] load_words,
    output wire load_rsp_valid,
    input wire load_rsp_ready,
    output reg [1:0] load_rsp_error,
    input wire fetch_req_valid,
    output wire fetch_req_ready,
    input wire [31:0] fetch_req_address,
    output wire instruction_valid,
    input wire instruction_ready,
    output reg [31:0] instruction,
    output reg instruction_fault,
    output wire image_valid,
    output wire [31:0] entry_pc,
    output wire [31:0] image_words
);
    // A nonpositive capacity still elaborates but cannot publish an image.
    localparam integer STORAGE_WORDS = (WORDS > 0) ? WORDS : 1;
    localparam [63:0] CAPACITY_WORDS = (WORDS > 0) ? WORDS : 0;
    localparam [63:0] BASE_EXT = {32'd0, BASE_PC};
    localparam [63:0] LIMIT_EXT = BASE_EXT + CAPACITY_WORDS * 64'd4;
    localparam CONFIG_OK = (WORDS > 0) && (BASE_PC[1:0] == 0) &&
                          (LIMIT_EXT <= 64'h0000000100000000);
    localparam [1:0] OKAY = 2'd0, SLVERR = 2'd2, DECERR = 2'd3;

    reg [31:0] ram [0:STORAGE_WORDS-1];
    reg [STORAGE_WORDS-1:0] word_valid;
    reg image_open, committed;
    reg [31:0] entry_q, words_q;
    reg load_pending, fetch_pending;

    wire [63:0] load_ext = {32'd0, load_address};
    wire [63:0] fetch_ext = {32'd0, fetch_req_address};
    wire [63:0] commit_limit = BASE_EXT + {32'd0, load_words} * 64'd4;
    wire [63:0] image_limit = BASE_EXT + {32'd0, words_q} * 64'd4;
    wire [31:0] load_index = (load_address - BASE_PC) >> 2;
    wire [31:0] fetch_index = (fetch_req_address - BASE_PC) >> 2;
    wire load_address_ok = CONFIG_OK && (load_address[1:0] == 0) &&
                           (load_ext >= BASE_EXT) && (load_ext < LIMIT_EXT);
    wire entry_ok = CONFIG_OK && (load_address[1:0] == 0) &&
                    (load_ext >= BASE_EXT) && (load_ext < commit_limit);
    wire fetch_address_ok = CONFIG_OK && (fetch_req_address[1:0] == 0) &&
                           (fetch_ext >= BASE_EXT) && (fetch_ext < image_limit);

    // Strict load-input priority, even while its previous response is stalled.
    // Neither READY depends on the other endpoint's READY; no combinational loop.
    assign load_ready = aresetn && !load_pending;
    assign fetch_req_ready = aresetn && !fetch_pending && !load_valid;
    assign load_rsp_valid = aresetn && load_pending;
    assign instruction_valid = aresetn && fetch_pending;
    assign image_valid = aresetn && committed;
    assign entry_pc = aresetn ? entry_q : 32'd0;
    assign image_words = aresetn ? words_q : 32'd0;

    // Static bound, independent of the host's count. Extra written words are
    // permitted but never executable beyond the committed prefix.
    integer i;
    reg prefix_valid;
    reg [1:0] command_error;
    always @* begin
        prefix_valid = 1'b1;
        for (i = 0; i < STORAGE_WORDS; i = i + 1)
            if ((i < load_words) && !word_valid[i]) prefix_valid = 1'b0;

        command_error = OKAY;
        // Even an about-to-be-consumed fetch owns its slot at this edge.
        // Busy is an error response, never a reason to deassert load_ready.
        if (engine_busy || fetch_pending) command_error = SLVERR;
        else if (load_opcode == 2'd3) command_error = SLVERR;
        else if (!CONFIG_OK) command_error = DECERR;
        else if (load_opcode != 2'd0 && !image_open) command_error = SLVERR;
        else if (load_opcode == 2'd1 && !load_address_ok) command_error = DECERR;
        else if (load_opcode == 2'd2) begin
            if (load_words == 0 || {32'd0, load_words} > CAPACITY_WORDS)
                command_error = SLVERR;
            else if (!entry_ok) command_error = DECERR;
            else if (!prefix_valid) command_error = SLVERR;
        end
    end

    // Separate synchronous RAM port: no async reset or clearing of contents.
    always @(posedge aclk) begin
        if (aresetn && load_valid && load_ready &&
            command_error == OKAY && load_opcode == 2'd1)
            ram[load_index] <= load_data;
    end

    always @(posedge aclk or negedge aresetn) begin
        if (!aresetn) begin
            word_valid <= 0;
            image_open <= 0;
            committed <= 0;
            entry_q <= 0;
            words_q <= 0;
            load_pending <= 0;
            fetch_pending <= 0;
            load_rsp_error <= OKAY;
            instruction <= 0;
            instruction_fault <= 0;
        end else begin
            if (load_pending && load_rsp_ready) load_pending <= 0;
            if (fetch_pending && instruction_ready) fetch_pending <= 0;

            if (load_valid && load_ready) begin
                load_pending <= 1;
                load_rsp_error <= command_error;
                if (command_error == OKAY) begin
                    case (load_opcode)
                        2'd0: begin
                            word_valid <= 0;
                            image_open <= 1;
                            committed <= 0;
                            entry_q <= 0;
                            words_q <= 0;
                        end
                        2'd1: word_valid[load_index] <= 1;
                        2'd2: begin
                            image_open <= 0;
                            committed <= 1;
                            entry_q <= load_address;
                            words_q <= load_words;
                        end
                        default: ;
                    endcase
                end
            end

            // Request accepted at this edge -> registered response in the next
            // cycle. One slot includes the read result and its entire stall.
            if (fetch_req_valid && fetch_req_ready) begin
                fetch_pending <= 1;
                instruction <= 0;
                instruction_fault <= 1;
                if (committed && fetch_address_ok) begin
                    if (word_valid[fetch_index]) begin
                        instruction <= ram[fetch_index];
                        instruction_fault <= 0;
                    end
                end
            end
        end
    end
endmodule
`default_nettype wire
