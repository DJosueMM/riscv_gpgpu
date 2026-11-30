`timescale 1ns/1ps
`default_nettype none

// Public-port reference model; stimulus changes only on falling edges.
module modular_program_store_checker #(
    parameter integer CASE_ID = 0,
    parameter integer WORDS = 8,
    parameter [31:0] BASE_PC = 32'h1000
) (output reg done = 0);
    localparam integer N = WORDS > 0 ? WORDS : 1;
    localparam [63:0] BASE = {32'd0, BASE_PC};
    localparam [63:0] LIMIT = BASE + (WORDS > 0 ? WORDS : 0) * 64'd4;
    localparam bit CONFIG_OK = WORDS > 0 && BASE_PC[1:0] == 0 && LIMIT <= 64'h100000000;
    reg aclk = 0;
    always #5 aclk = ~aclk;
    reg aresetn = 0, engine_busy = 0;
    reg load_valid = 0, load_rsp_ready = 0;
    reg [1:0] load_opcode = 0;
    reg [31:0] load_address = 0, load_data = 0, load_words = 0;
    wire load_ready, load_rsp_valid;
    wire [1:0] load_rsp_error;
    reg fetch_req_valid = 0, instruction_ready = 0;
    reg [31:0] fetch_req_address = 0;
    wire fetch_req_ready, instruction_valid, instruction_fault, image_valid;
    wire [31:0] instruction, entry_pc, image_words;
    modular_program_store #(.WORDS(WORDS), .BASE_PC(BASE_PC)) dut (.*);

    reg [31:0] model_ram [0:N-1];
    reg [N-1:0] model_written = 0;
    reg model_open = 0, model_valid = 0;
    reg [31:0] model_entry = 0, model_words = 0;
    reg l_owned = 0, f_owned = 0;
    reg [1:0] expected_error = 0;
    reg [31:0] expected_data = 0;
    reg expected_fault = 0;
    integer commands = 0, command_responses = 0, fetches = 0, instructions = 0;
    integer busy_rejects = 0, fetch_rejects = 0, arbitrations = 0;
    integer load_stalls = 0, fetch_stalls = 0;
    integer k, index;
    reg accept_load, accept_fetch, was_fetch_owned;
    reg [1:0] err;

    task automatic check(input bit condition, input string message);
        if (!condition) $fatal(1, "CASE %0d WORDS=%0d BASE=%08h: %s",
                               CASE_ID, WORDS, BASE_PC, message);
    endtask

    // This model deliberately uses address/4 subtraction rather than the DUT's
    // byte-difference indexing. All expected ownership is derived from pins.
    always @(posedge aclk) begin
        if (!aresetn) begin
            check(!load_ready && !fetch_req_ready && !load_rsp_valid &&
                  !instruction_valid && !image_valid && entry_pc == 0 && image_words == 0,
                  "reset did not gate external ownership/metadata");
            model_written = 0; model_open = 0; model_valid = 0;
            model_entry = 0; model_words = 0;
            l_owned = 0; f_owned = 0;
            commands = 0; command_responses = 0; fetches = 0; instructions = 0;
        end else begin
            check(load_ready === !l_owned, "load READY must not wait on busy/fetch");
            check(fetch_req_ready === (!f_owned && !load_valid), "fetch arbitration/ownership");
            check(load_rsp_valid === l_owned && instruction_valid === f_owned,
                  "response latency or ownership mismatch");
            if (l_owned) check(load_rsp_error === expected_error, "load payload changed under stall");
            if (f_owned) check({instruction_fault,instruction} === {expected_fault,expected_data},
                               "instruction payload changed under stall");
            if (load_rsp_valid && !load_rsp_ready) load_stalls++;
            if (instruction_valid && !instruction_ready) fetch_stalls++;
            was_fetch_owned = f_owned;
            accept_load = load_valid && load_ready;
            accept_fetch = fetch_req_valid && fetch_req_ready;
            check(!(accept_load && accept_fetch), "conflicting load/fetch accepts");
            if (load_valid && fetch_req_valid) arbitrations++;
            if (load_rsp_valid && load_rsp_ready) begin l_owned = 0; command_responses++; end
            if (instruction_valid && instruction_ready) begin f_owned = 0; instructions++; end

            if (accept_load) begin
                commands++; l_owned = 1; err = 0;
                if (engine_busy || was_fetch_owned) begin
                    err = 2;
                    if (engine_busy) busy_rejects++;
                    if (was_fetch_owned) fetch_rejects++;
                end else if (load_opcode == 3) err = 2;
                else if (!CONFIG_OK) err = 3;
                else if (load_opcode != 0 && !model_open) err = 2;
                else if (load_opcode == 1) begin
                    if (load_address % 4 != 0 || {32'd0,load_address} < BASE ||
                        {32'd0,load_address} >= LIMIT) err = 3;
                end else if (load_opcode == 2) begin
                    if (load_words < 1 || load_words > WORDS) err = 2;
                    else if (load_address % 4 != 0 || {32'd0,load_address} < BASE ||
                             {32'd0,load_address} >= BASE + 64'd4 * load_words) err = 3;
                    else for (k = 0; k < N; k++)
                        if (k < load_words && !model_written[k]) err = 2;
                end
                expected_error = err;
                if (err == 0) case (load_opcode)
                    0: begin
                        model_written = 0; model_open = 1; model_valid = 0;
                        model_entry = 0; model_words = 0;
                    end
                    1: begin
                        index = load_address / 4 - BASE_PC / 4;
                        model_ram[index] = load_data; model_written[index] = 1;
                    end
                    2: begin
                        model_open = 0; model_valid = 1;
                        model_entry = load_address; model_words = load_words;
                    end
                endcase
            end
            if (accept_fetch) begin
                fetches++; f_owned = 1; expected_fault = 1; expected_data = 0;
                if (CONFIG_OK && model_valid && fetch_req_address % 4 == 0 &&
                    {32'd0,fetch_req_address} >= BASE &&
                    {32'd0,fetch_req_address} < BASE + 64'd4 * model_words) begin
                    index = fetch_req_address / 4 - BASE_PC / 4;
                    if (model_written[index]) begin
                        expected_fault = 0; expected_data = model_ram[index];
                    end
                end
            end
            check(commands - command_responses == (l_owned ? 1 : 0), "load conservation");
            check(fetches - instructions == (f_owned ? 1 : 0), "fetch conservation");
            #1; // NBA results must appear in precisely the following cycle.
            check(load_rsp_valid === l_owned && instruction_valid === f_owned,
                  "registered response not present exactly one cycle after acceptance");
            if (l_owned) check(load_rsp_error === expected_error, "command result mismatch");
            if (f_owned) check({instruction_fault,instruction} === {expected_fault,expected_data},
                               "fetch result mismatch");
            check({image_valid,entry_pc,image_words} === {model_valid,model_entry,model_words},
                  "image metadata changed unexpectedly");
        end
    end

    task automatic tick(input integer cycles = 1);
        repeat (cycles) @(negedge aclk);
    endtask

    task automatic issue_load(input reg [1:0] op, input reg [31:0] addr = 0,
                              input reg [31:0] data = 0, input reg [31:0] count = 0);
        begin
            @(negedge aclk);
            load_opcode = op; load_address = addr; load_data = data;
            load_words = count; load_valid = 1;
            do @(posedge aclk); while (!load_ready);
            @(negedge aclk);
            load_valid = 0; load_opcode = ~op; load_address = ~addr;
            load_data = ~data; load_words = ~count;
            check(load_rsp_valid, "missing registered load response");
        end
    endtask

    task automatic finish_load(input reg [1:0] expected);
        begin
            check(load_rsp_valid && load_rsp_error === expected, "explicit load result mismatch");
            tick(3);
            check(!load_ready, "second command admitted while response stalled");
            load_rsp_ready = 1;
            @(posedge aclk);
            @(negedge aclk); load_rsp_ready = 0;
            check(!load_rsp_valid, "load response duplicated");
        end
    endtask

    task automatic command(input reg [1:0] op, input reg [31:0] addr,
                           input reg [31:0] data, input reg [31:0] count,
                           input reg [1:0] expected);
        issue_load(op, addr, data, count);
        finish_load(expected);
    endtask

    task automatic issue_fetch(input reg [31:0] addr);
        begin
            @(negedge aclk); fetch_req_valid = 1; fetch_req_address = addr;
            do @(posedge aclk); while (!fetch_req_ready);
            @(negedge aclk); fetch_req_valid = 0; fetch_req_address = ~addr;
            check(instruction_valid, "fetch lacks one-cycle response");
        end
    endtask

    task automatic finish_fetch(input bit fault, input reg [31:0] data);
        begin
            check(instruction_valid && {instruction_fault,instruction} === {fault,data},
                  "explicit fetch mismatch");
            tick(4);
            check(!fetch_req_ready, "second fetch admitted with owned slot");
            instruction_ready = 1;
            @(posedge aclk);
            @(negedge aclk); instruction_ready = 0;
            check(!instruction_valid, "instruction response duplicated");
        end
    endtask

    task automatic fetch(input reg [31:0] addr, input bit fault, input reg [31:0] data);
        issue_fetch(addr);
        finish_fetch(fault, data);
    endtask

    function automatic [31:0] pattern(input integer n);
        pattern = 32'h91a50000 ^ (n * 32'h01020405) ^ CASE_ID;
    endfunction

    integer j, round;
    initial begin
        // Inputs high during reset must not transfer anything.
        load_valid = 1; fetch_req_valid = 1; load_rsp_ready = 1; instruction_ready = 1;
        tick(4);
        load_valid = 0; fetch_req_valid = 0; load_rsp_ready = 0; instruction_ready = 0;
        aresetn = 1;
        tick(2);
        fetch(BASE_PC, 1, 0);
        command(3, BASE_PC, 0, 0, 2);
        if (!CONFIG_OK) begin
            command(0, 0, 0, 0, 3);
            command(1, BASE_PC, 32'h12345678, 0, 3);
            command(2, BASE_PC, 0, 1, 3);
            engine_busy = 1;
            command(0, 0, 0, 0, 2);
            fetch(0, 1, 0);
            engine_busy = 0;
            fetch(32'hfffffffc, 1, 0);
        end else begin
            command(1, BASE_PC, 0, 0, 2); // Reset is closed, not an implicit BEGIN.
            command(2, BASE_PC, 0, 1, 2);
            command(0, 0, 0, 0, 0);
            command(2, BASE_PC, 0, 1, 2); // No valid words.
            if (WORDS > 1) begin
                command(1, BASE_PC + 4, pattern(1), 0, 0);
                command(2, BASE_PC + 4, 0, 2, 2); // Hole at first word.
            end
            // Reverse writes exercise absolute indexing and non-power-of-two RAM.
            for (j = WORDS-1; j >= 0; j--)
                command(1, BASE_PC + 4*j, pattern(j), 0, 0);
            command(1, BASE_PC + 1, 32'hbad, 0, 3);
            command(1, BASE_PC - 4, 32'hbad, 0, 3);
            command(1, BASE_PC + 4*WORDS, 32'hbad, 0, 3);
            command(1, 32'hffffffff, 32'hbad, 0, 3);
            command(2, BASE_PC, 0, 0, 2);
            command(2, BASE_PC, 0, WORDS+1, 2);
            command(2, BASE_PC, 0, 32'hffffffff, 2);
            command(2, BASE_PC + 1, 0, WORDS, 3);
            command(2, BASE_PC - 4, 0, WORDS, 3);
            command(2, BASE_PC + 4*WORDS, 0, WORDS, 3);
            fetch(BASE_PC, 1, 0); // Written but still uncommitted.

            // Busy rejection on an open image must not clear its valid bits,
            // overwrite its RAM, or accidentally seal it.
            engine_busy = 1;
            command(0, 0, 0, 0, 2);
            command(1, BASE_PC, 32'hdeadbeef, 0, 2);
            command(2, BASE_PC, 0, WORDS, 2);
            engine_busy = 0;
            command(2, BASE_PC + 4*(WORDS-1), 0, WORDS, 0);
            check(image_valid && entry_pc == BASE_PC + 4*(WORDS-1) && image_words == WORDS,
                  "entry/count publication");
            for (j = 0; j < WORDS; j++) fetch(BASE_PC + 4*j, 0, pattern(j));
            fetch(BASE_PC-4, 1, 0);
            fetch(BASE_PC+1, 1, 0);
            fetch(BASE_PC+4*WORDS, 1, 0);
            fetch(32'hffffffff, 1, 0);
            command(1, BASE_PC, 32'hdeadbeef, 0, 2);
            command(2, BASE_PC, 0, 1, 2); // Sealed until BEGIN.
            command(3, 0, 0, 0, 2);

            // Busy must accept and reject all configuration operations, while
            // still allowing fetch (also while a load error response is stalled).
            engine_busy = 1;
            command(0, 0, 0, 0, 2);
            command(1, BASE_PC, 32'hbad, 0, 2);
            issue_load(2, BASE_PC, 0, 1);
            fetch(BASE_PC, 0, pattern(0));
            finish_load(2);
            fetch(BASE_PC+4*(WORDS-1), 0, pattern(WORDS-1));
            engine_busy = 0;

            // Any unconsumed instruction owns its slot, even if READY will
            // consume it on the same edge as a new BEGIN command.
            issue_fetch(BASE_PC);
            command(0, 0, 0, 0, 2);
            command(1, BASE_PC, 32'hbad, 0, 2);
            command(2, BASE_PC, 0, 1, 2);
            @(negedge aclk); instruction_ready = 1;
            load_valid = 1; load_opcode = 0;
            @(posedge aclk);
            @(negedge aclk); instruction_ready = 0; load_valid = 0;
            finish_load(2);
            fetch(BASE_PC, 0, pattern(0));

            // A *new* simultaneous fetch loses to BEGIN. Keep VALID asserted:
            // it must be served on the next edge, and fault on the open image.
            @(negedge aclk);
            load_valid = 1; load_opcode = 0;
            fetch_req_valid = 1; fetch_req_address = BASE_PC;
            #1; check(load_ready && !fetch_req_ready, "load priority missing");
            @(posedge aclk);
            @(negedge aclk); load_valid = 0;
            check(load_rsp_valid && !instruction_valid && !image_valid, "arbitration effects");
            @(posedge aclk);
            @(negedge aclk); fetch_req_valid = 0; fetch_req_address = ~BASE_PC;
            finish_fetch(1, 0);
            finish_load(0);

            // Truncated reload: old RAM is intact but its validity was erased.
            if (WORDS > 1) begin
                command(1, BASE_PC, 32'h00000000, 0, 0); // No compressed-ISA filtering.
                command(2, BASE_PC, 0, 2, 2); // Old word 1 must not satisfy commit.
                command(2, BASE_PC+4, 0, 1, 3); // Entry outside smaller prefix.
            end else command(1, BASE_PC, 0, 0, 0);
            command(2, BASE_PC, 0, 1, 0);
            fetch(BASE_PC, 0, 0);
            if (WORDS > 1) fetch(BASE_PC+4, 1, 0);

            // Repeat image replacement, overwrite-before-seal, and commit a
            // strict prefix even when more words were explicitly written.
            for (round = 0; round < 3; round++) begin
                command(0, 32'hffffffff, 32'hffffffff, 32'hffffffff, 0);
                command(1, BASE_PC, 32'h11110000 + round, 0, 0);
                command(1, BASE_PC, 32'habcd0000 + round, 0, 0);
                if (WORDS > 1) command(1, BASE_PC+4, 32'hfeed, 0, 0);
                command(2, BASE_PC, 0, 1, 0);
                fetch(BASE_PC, 0, 32'habcd0000 + round);
                if (WORDS > 1) fetch(BASE_PC+4, 1, 0);
            end

            // Both inputs continuously valid while a load response is stalled:
            // neither response nor command may be overwritten, fetch waits.
            issue_load(3);
            fetch_req_valid = 1; fetch_req_address = BASE_PC;
            load_valid = 1; load_opcode = 1; load_address = BASE_PC; load_data = 32'hbad;
            tick(4);
            check(!load_ready && !fetch_req_ready && !instruction_valid, "stalled arbitration");
            load_valid = 0; fetch_req_valid = 0;
            finish_load(2);
            fetch(BASE_PC, 0, 32'habcd0002);

            // Busy error wins same-edge arbitration but does not stop a fetch
            // whose VALID remains asserted after the rejected command.
            engine_busy = 1;
            @(negedge aclk);
            load_valid = 1; load_opcode = 0;
            fetch_req_valid = 1; fetch_req_address = BASE_PC;
            @(posedge aclk);
            @(negedge aclk); load_valid = 0;
            check(!instruction_valid && load_rsp_error == 2, "busy arbitration");
            @(posedge aclk);
            @(negedge aclk); fetch_req_valid = 0;
            finish_fetch(0, 32'habcd0002);
            finish_load(2);
            engine_busy = 0;
            check(busy_rejects >= 7 && fetch_rejects >= 4 && arbitrations >= 6,
                $sformatf("missing concurrency coverage: busy=%0d fetch=%0d arbitration=%0d",
                        busy_rejects, fetch_rejects, arbitrations));
        end
        check(commands == command_responses && fetches == instructions,
              "endpoints not drained");
        check(load_stalls > 0 && fetch_stalls > 0, "missing retained-response coverage");
        // Drained reset must hide stale RAM/metadata; no mid-flight cancellation
        // is assumed or advertised by this test.
        @(negedge aclk); aresetn = 0;
        #1; check(!load_ready && !fetch_req_ready && !load_rsp_valid && !instruction_valid &&
                  !image_valid && entry_pc == 0 && image_words == 0, "async reset gating");
        tick(3);
        aresetn = 1;
        tick(2);
        fetch(BASE_PC, 1, 0);
        if (CONFIG_OK) begin
            command(0, 0, 0, 0, 0);
            command(2, BASE_PC, 0, 1, 2); // Reset invalidates, not just unseals.
            command(1, BASE_PC, 32'hf00dcafe, 0, 0);
            command(2, BASE_PC, 0, 1, 0);
            fetch(BASE_PC, 0, 32'hf00dcafe);
        end
        tick(3);
        $display("PASS modular_program_store case=%0d WORDS=%0d BASE=%08h busy=%0d fetch-block=%0d arbitration=%0d",
                 CASE_ID, WORDS, BASE_PC, busy_rejects, fetch_rejects, arbitrations);
        done = 1;
    end
endmodule

module modular_program_store_tb;
    wire [8:0] done;
    reg test_pass = 0;
    integer fd;
    modular_program_store_checker #(.CASE_ID(0)) c0(done[0]);
    modular_program_store_checker #(.CASE_ID(1), .WORDS(3), .BASE_PC(32'h104)) c1(done[1]);
    modular_program_store_checker #(.CASE_ID(2), .WORDS(1), .BASE_PC(32'hfffffffc)) c2(done[2]);
    modular_program_store_checker #(.CASE_ID(3), .WORDS(2), .BASE_PC(32'hfffffffc)) c3(done[3]);
    modular_program_store_checker #(.CASE_ID(4), .WORDS(3), .BASE_PC(32'h1002)) c4(done[4]);
    modular_program_store_checker #(.CASE_ID(5), .WORDS(0)) c5(done[5]);
    modular_program_store_checker #(.CASE_ID(6), .WORDS(-1)) c6(done[6]);
    modular_program_store_checker #(.CASE_ID(7), .WORDS(256), .BASE_PC(0)) c7(done[7]);
    modular_program_store_checker #(.CASE_ID(8), .WORDS(8), .BASE_PC(32'hffffffe0)) c8(done[8]);
    initial begin
        wait (&done);
        test_pass = 1;
        fd = $fopen("modular_program_store.PASS", "w");
        if (!fd) $fatal(1, "cannot write PASS marker");
        $fdisplay(fd, "MODULAR_PROGRAM_STORE_PASS");
        $fclose(fd);
        $display("MODULAR_PROGRAM_STORE_PASS: nine cases; public-port scoreboard; behavioral only");
        $finish;
    end
    initial begin
        #2000000;
        $fatal(1, "modular_program_store watchdog expired");
    end
endmodule
`default_nettype wire
