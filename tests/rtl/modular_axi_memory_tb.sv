`timescale 1ns/1ps
`default_nettype none

// Independent channel drivers, falling-edge stimulus, rising-edge scoreboard.
// All waits are bounded by the top-level watchdog (no DUT timeout is implied).
module modular_axi_memory_checker #(
    parameter integer CASE_ID = 0,
    parameter [63:0] BASE = 64'h1000,
    parameter [63:0] LIMIT = 64'h10fe
) (output reg done = 0);
    reg aclk = 0;
    always #5 aclk = ~aclk;
    reg aresetn = 0;
    reg memory_valid = 0, response_ready = 0;
    reg [159:0] memory_request = 0;
    wire memory_ready, response_valid, protocol_fault;
    wire [127:0] response;
    wire [0:0] m_axi_awid, m_axi_arid;
    wire [31:0] m_axi_awaddr, m_axi_araddr, m_axi_wdata;
    wire [7:0] m_axi_awlen, m_axi_arlen;
    wire [2:0] m_axi_awsize, m_axi_arsize, m_axi_awprot, m_axi_arprot;
    wire [1:0] m_axi_awburst, m_axi_arburst;
    wire m_axi_awlock, m_axi_arlock;
    wire [3:0] m_axi_awcache, m_axi_arcache, m_axi_awqos, m_axi_arqos;
    wire [3:0] m_axi_wstrb;
    wire m_axi_wlast, m_axi_awvalid, m_axi_wvalid, m_axi_arvalid;
    wire m_axi_bready, m_axi_rready;
    reg m_axi_awready = 0, m_axi_wready = 0, m_axi_arready = 0;
    reg [0:0] m_axi_bid = 0, m_axi_rid = 0;
    reg [1:0] m_axi_bresp = 0, m_axi_rresp = 0;
    reg m_axi_bvalid = 0, m_axi_rvalid = 0, m_axi_rlast = 0;
    reg [31:0] m_axi_rdata = 0;
    modular_axi_memory #(.BASE_ADDR(BASE), .LIMIT_ADDR(LIMIT)) dut (.*);

    integer requests = 0, responses = 0, reads = 0, aws = 0, writes = 0;
    integer bs = 0, rbeats = 0, terminals = 0, tests = 0, rejected = 0;
    integer aw_first = 0, w_first = 0, simultaneous = 0;
    integer aw_stalls = 0, w_stalls = 0, ar_stalls = 0, rsp_stalls = 0;
    reg pending = 0, write_q = 0, ar_seen = 0, aw_seen = 0, w_seen = 0;
    reg external_done = 0, fault_expected = 0;
    reg [63:0] tags_q;
    reg [31:0] address_q, data_q;
    reg aw_stalled = 0, w_stalled = 0, ar_stalled = 0, rsp_stalled = 0;
    wire [57:0] aw_payload = {m_axi_awid, m_axi_awaddr, m_axi_awlen,
        m_axi_awsize, m_axi_awburst, m_axi_awlock, m_axi_awcache,
        m_axi_awprot, m_axi_awqos};
    wire [57:0] ar_payload = {m_axi_arid, m_axi_araddr, m_axi_arlen,
        m_axi_arsize, m_axi_arburst, m_axi_arlock, m_axi_arcache,
        m_axi_arprot, m_axi_arqos};
    wire [36:0] w_payload = {m_axi_wdata, m_axi_wstrb, m_axi_wlast};
    reg [57:0] aw_previous, ar_previous;
    reg [36:0] w_previous;
    reg [127:0] rsp_previous;

    task automatic check(input bit condition, input string message);
        if (!condition) $fatal(1, "CASE %0d: %s", CASE_ID, message);
    endtask

    // Scoreboard uses only public ports. Never samples DUT state.
    always @(posedge aclk) begin
        if (!aresetn) begin
            pending = 0; fault_expected = 0;
            aw_stalled = 0; w_stalled = 0; ar_stalled = 0; rsp_stalled = 0;
            check(!memory_ready && !response_valid && !m_axi_awvalid &&
                  !m_axi_wvalid && !m_axi_arvalid && !m_axi_bready && !m_axi_rready,
                  "reset must suppress all handshakes");
        end else begin
            check(protocol_fault === fault_expected, "sticky protocol_fault mismatch");
            if (aw_stalled) check(m_axi_awvalid && aw_payload === aw_previous,
                                  "AW VALID/payload changed under stall");
            if (w_stalled) check(m_axi_wvalid && w_payload === w_previous,
                                 "W VALID/payload changed under stall");
            if (ar_stalled) check(m_axi_arvalid && ar_payload === ar_previous,
                                  "AR VALID/payload changed under stall");
            if (rsp_stalled) check(response_valid && response === rsp_previous,
                                   "response VALID/payload changed under stall");
            aw_stalled = m_axi_awvalid && !m_axi_awready;
            w_stalled = m_axi_wvalid && !m_axi_wready;
            ar_stalled = m_axi_arvalid && !m_axi_arready;
            rsp_stalled = response_valid && !response_ready;
            aw_previous = aw_payload; w_previous = w_payload;
            ar_previous = ar_payload; rsp_previous = response;
            if (aw_stalled) aw_stalls++;
            if (w_stalled) w_stalls++;
            if (ar_stalled) ar_stalls++;
            if (rsp_stalled) rsp_stalls++;
            if (pending) check(!memory_ready, "second outstanding request admitted");
            if (memory_valid && memory_ready) begin
                check(!pending, "request overwritten");
                pending = 1; requests++;
                tags_q = memory_request[127:64]; write_q = memory_request[128];
                address_q = memory_request[31:0]; data_q = memory_request[63:32];
                ar_seen = 0; aw_seen = 0; w_seen = 0; external_done = 0;
            end
            if (m_axi_arvalid) begin
                check(pending && !write_q && !ar_seen, "unexpected AR");
                check(ar_payload === {1'b0,address_q,8'd0,3'd2,2'b01,1'b0,4'd0,3'd0,4'd0},
                      "AR attributes/address mismatch");
            end
            if (m_axi_awvalid) begin
                check(pending && write_q && !aw_seen, "unexpected AW");
                check(aw_payload === {1'b0,address_q,8'd0,3'd2,2'b01,1'b0,4'd0,3'd0,4'd0},
                      "AW attributes/address mismatch");
            end
            if (m_axi_wvalid) begin
                check(pending && write_q && !w_seen, "unexpected W");
                check(w_payload === {data_q,4'hf,1'b1}, "W data/strb/last mismatch");
            end
            // READY must not anticipate acceptance on the same clock edge.
            if (m_axi_rready) check(ar_seen && !external_done, "RREADY before AR/after LAST");
            if (m_axi_bready) check(aw_seen && w_seen && !external_done,
                                   "BREADY before AW and W/after B");
            if (m_axi_awvalid && m_axi_awready && m_axi_wvalid && m_axi_wready)
                simultaneous++;
            else if (m_axi_awvalid && m_axi_awready && !w_seen) aw_first++;
            else if (m_axi_wvalid && m_axi_wready && !aw_seen) w_first++;
            if (m_axi_arvalid && m_axi_arready) begin ar_seen = 1; reads++; end
            if (m_axi_awvalid && m_axi_awready) begin aw_seen = 1; aws++; end
            if (m_axi_wvalid && m_axi_wready) begin w_seen = 1; writes++; end
            if (m_axi_bvalid && m_axi_bready) begin
                bs++; external_done = 1;
                if (m_axi_bid != 0) fault_expected = 1;
            end
            if (m_axi_rvalid && m_axi_rready) begin
                rbeats++;
                if (m_axi_rid != 0 || !m_axi_rlast) fault_expected = 1;
                if (m_axi_rlast) begin terminals++; external_done = 1; end
            end
            if (response_valid) begin
                check(pending, "response without request");
                check(response[127:100] === 28'd0 && response[95:32] === tags_q,
                      "reserved bits or exact transaction/epoch/CU/warp/lane tags wrong");
                if (ar_seen || aw_seen || w_seen)
                    check(external_done, "response before external terminal handshake");
            end
            if (response_valid && response_ready) begin
                responses++; pending = 0;
            end
            check(requests - responses == (pending ? 1 : 0), "request/response conservation");
            check(aws >= bs && writes >= bs && reads >= terminals,
                  "AXI channel conservation");
        end
    end

    function automatic [159:0] packet(input bit wr, input reg [31:0] addr,
                                     input reg [31:0] data);
        reg [159:0] p;
        begin
            p = 0; p[31:0] = addr; p[63:32] = data;
            // Nonzero, non-symmetric tags; every request changes every tag.
            p[79:64] = 16'h8123 ^ tests;
            p[95:80] = 16'hfedc ^ (tests * 3);
            p[103:96] = 8'hc7 ^ tests;
            p[119:104] = 16'ha539 ^ (tests * 7);
            p[127:120] = 8'he2 ^ (tests * 5);
            p[128] = wr; p[132:129] = 15; p[134:133] = 2;
            packet = p;
        end
    endfunction

    task automatic tick(input integer cycles);
        repeat (cycles) @(negedge aclk);
    endtask

    task automatic issue(input reg [159:0] p);
        begin
            @(negedge aclk);
            memory_request = p; memory_valid = 1;
            do @(posedge aclk); while (!memory_ready);
            @(negedge aclk);
            memory_valid = 0;
            memory_request = ~p; // Must no longer influence any retained payload.
        end
    endtask

    task automatic finish_response(input reg [3:0] fault, input reg [31:0] data);
        reg [127:0] expected;
        begin
            expected = {28'd0, fault, tags_q, data};
            while (!response_valid) @(negedge aclk);
            check(response === expected, $sformatf("response %032h expected %032h", response, expected));
            tick(7);
            check(response_valid && response === expected, "retained response mismatch");
            response_ready = 1;
            @(posedge aclk);
            @(negedge aclk); response_ready = 0;
            check(!response_valid && memory_ready, "response not consumed exactly once");
            tests++;
        end
    endtask

    task automatic accept_ar;
        begin
            while (!m_axi_arvalid) @(negedge aclk);
            tick(5); // RREADY must stay low until AR has actually handshaken.
            m_axi_arready = 1;
            @(posedge aclk);
            @(negedge aclk); m_axi_arready = 0;
        end
    endtask

    task automatic send_r(input reg [1:0] code, input bit id, input bit last,
                           input reg [31:0] data);
        begin
            m_axi_rresp = code; m_axi_rid = id; m_axi_rlast = last;
            m_axi_rdata = data; m_axi_rvalid = 1;
            do @(posedge aclk); while (!m_axi_rready);
            @(negedge aclk); m_axi_rvalid = 0;
        end
    endtask

    task automatic read_test(input reg [31:0] addr, input reg [1:0] code, input bit id);
        reg [31:0] data;
        begin
            data = 32'hd31ae579 ^ tests;
            issue(packet(0, addr, 0));
            // A legal slave may present R immediately after AR, not before.
            accept_ar();
            tick(9); // No internal timeout, no speculative internal response.
            check(!response_valid && !memory_ready, "read completed without R");
            send_r(code, id, 1, data);
            finish_response(id ? 2 : code != 0 ? 1 : 0, (id || code != 0) ? 0 : data);
        end
    endtask

    task automatic store_test(input integer order, input reg [1:0] code, input bit id,
                              input reg [31:0] addr = 32'h1000);
        begin
            issue(packet(1, addr, 32'hbadef00d ^ tests));
            while (!m_axi_awvalid || !m_axi_wvalid) @(negedge aclk);
            tick(4);
            if (order == 0) begin m_axi_awready = 1; m_axi_wready = 1; end
            else if (order == 1) m_axi_awready = 1;
            else m_axi_wready = 1;
            @(posedge aclk);
            @(negedge aclk);
            m_axi_awready = 0; m_axi_wready = 0;
            if (order != 0) begin
                tick(6);
                check(!m_axi_bready && !response_valid, "store completed after only one channel");
                if (order == 1) m_axi_wready = 1;
                else m_axi_awready = 1;
                @(posedge aclk);
                @(negedge aclk); m_axi_awready = 0; m_axi_wready = 0;
            end
            tick(11);
            check(m_axi_bready && !response_valid && !memory_ready,
                  "store acknowledged without B");
            m_axi_bresp = code; m_axi_bid = id; m_axi_bvalid = 1;
            do @(posedge aclk); while (!m_axi_bready);
            @(negedge aclk); m_axi_bvalid = 0;
            finish_response(id ? 2 : code != 0 ? 1 : 0, 0);
        end
    endtask

    task automatic reject_test(input reg [159:0] p, input reg [3:0] fault);
        integer old_activity;
        begin
            old_activity = reads + aws + writes + bs + rbeats;
            // Slave READY high: even a one-cycle accidental VALID is observable.
            m_axi_arready = 1; m_axi_awready = 1; m_axi_wready = 1;
            issue(p);
            finish_response(fault, 0);
            check(reads + aws + writes + bs + rbeats == old_activity,
                  "invalid request caused an AXI side effect");
            m_axi_arready = 0; m_axi_awready = 0; m_axi_wready = 0;
            rejected++;
        end
    endtask

    task automatic malformed_test(input integer variant);
        begin
            issue(packet(0, 32'h1004, 0));
            accept_ar();
            send_r(variant == 1 ? 2 : 0, variant == 2, 0, 32'hbad00001);
            tick(27);
            check(!memory_ready && !response_valid && m_axi_rready && protocol_fault,
                  "missing LAST was not drained/blocked");
            send_r(3, 1, 0, 32'hbad00002);
            tick(3);
            check(!response_valid && !memory_ready, "response/new request during drain");
            send_r(variant == 0 ? 0 : 3, variant == 1, 1, 32'hbad00003);
            finish_response(2, 0);
            read_test(32'h1008, 0, 0); // Recovery without clearing sticky diagnostic.
        end
    endtask

    // Offer the next request throughout a retained response, and leave VALID
    // asserted until READY. There must be no lost/duplicate request or bypass.
    task automatic queued_request_test;
        reg [159:0] next_request;
        integer before_count;
        begin
            issue(packet(0, 32'h1000, 0));
            accept_ar();
            send_r(0, 0, 1, 32'hcafefeed);
            next_request = packet(0, 32'h100c, 0);
            next_request[127:64] = ~next_request[127:64];
            memory_request = next_request; memory_valid = 1;
            before_count = requests;
            tick(13);
            check(!memory_ready && requests == before_count, "busy request accepted early");
            finish_response(0, 32'hcafefeed);
            do @(posedge aclk); while (!memory_ready);
            @(negedge aclk); memory_valid = 0; memory_request = ~next_request;
            check(requests == before_count + 1, "queued request not accepted exactly once");
            accept_ar();
            send_r(0, 0, 1, 32'h12345678);
            finish_response(0, 32'h12345678);
        end
    endtask

    integer i, j, wr;
    reg [159:0] p;
    initial begin
        tick(4); aresetn = 1; tick(2);
        if (CASE_ID == 0) begin
            for (i = 0; i < 4; i++) read_test(32'h1000 + i*4, i, 0);
            for (i = 0; i < 3; i++) store_test(i, 0, 0);
            for (i = 1; i < 4; i++) store_test(i % 3, i, 0);
            // Protocol error takes priority over bus error for nonzero IDs.
            for (i = 0; i < 4; i++) begin
                read_test(32'h1000, i, 1);
                store_test(i % 3, i, 1);
            end
            for (i = 0; i < 3; i++) malformed_test(i);
            queued_request_test();
            for (wr = 0; wr < 2; wr++) begin
                for (i = 1; i < 4; i++) reject_test(packet(wr, 32'h1000+i, 0), 3);
                for (i = 0; i < 4; i++) if (i != 2) begin
                    p = packet(wr, 32'h1000, 0); p[134:133] = i;
                    reject_test(p, 4);
                end
                for (i = 0; i < 15; i++) begin
                    p = packet(wr, 32'h1000, 0); p[132:129] = i;
                    reject_test(p, 4);
                end
                for (j = 135; j < 160; j++) begin
                    p = packet(wr, 32'h1000, 0); p[j] = 1;
                    reject_test(p, 4);
                end
                reject_test(packet(wr, 0, 0), 1);
                reject_test(packet(wr, 32'hffc, 0), 1);
                reject_test(packet(wr, 32'h1100, 0), 1);
                reject_test(packet(wr, 32'hfffffffc, 0), 1);
                // Address inside window but final byte outside inclusive limit.
                reject_test(packet(wr, 32'h10fc, 0), 1);
            end
            p = packet(0, 32'h1001, 0); p[135] = 1;
            reject_test(p, 4); // Unsupported precedes alignment.
            reject_test(packet(0, 32'hffff_ffff, 0), 3); // Alignment precedes window.
            read_test(32'h10f8, 0, 0); // Last complete word inside partial window.
            check(aw_first > 0 && w_first > 0 && simultaneous > 0, "write ordering coverage");
            check(aw_stalls > 0 && w_stalls > 0 && ar_stalls > 0 && rsp_stalls > 0,
                  "stall coverage missing");
        end else if (CASE_ID == 1) begin
            read_test(0, 0, 0);
            read_test(32'hfffffffc, 0, 0); // Full 32-bit address, no signed/truncated compare.
            store_test(1, 0, 0, 32'hfffffffc);
            store_test(2, 0, 0, 0);
            reject_test(packet(0, 32'hffffffff, 0), 3);
        end else if (CASE_ID == 5) begin
            reject_test(packet(0, 32'hfffffffc, 0), 1);
            reject_test(packet(1, 0, 0), 1);
        end else if (CASE_ID == 6) begin
            reject_test(packet(0, 32'h1000, 0), 1);
            reject_test(packet(1, 32'h1000, 0), 1);
            read_test(32'h1004, 0, 0);
            store_test(0, 0, 0, 32'h1004);
            reject_test(packet(0, 32'h1008, 0), 1);
        end else begin
            reject_test(packet(0, 32'h1000, 0), 1);
            reject_test(packet(1, 32'h1000, 0), 1);
            reject_test(packet(0, 0, 0), 1);
        end
        tick(4);
        check(requests == responses && requests == tests, "final request/response conservation");
        check(reads == terminals && aws == writes && writes == bs,
              "final AXI conservation");
        check(requests == rejected + reads + bs, "accepted/rejected/AXI conservation");
        // Reset is exercised only at startup and after every endpoint is drained.
        aresetn = 0; tick(3);
        check(!protocol_fault, "drained reset did not clear sticky fault");
        aresetn = 1; tick(3);
        check(memory_ready && !response_valid, "drained reset did not restore idle");
        $display("MODULAR_AXI_MEMORY_CASE_PASS case=%0d tests=%0d requests=%0d responses=%0d rejected=%0d AR=%0d AW=%0d W=%0d B=%0d R=%0d LAST=%0d order=%0d/%0d/%0d stalls=%0d/%0d/%0d/%0d",
                 CASE_ID, tests, requests, responses, rejected, reads, aws, writes,
                 bs, rbeats, terminals, aw_first, w_first, simultaneous,
                 aw_stalls, w_stalls, ar_stalls, rsp_stalls);
        done = 1;
    end
endmodule

module modular_axi_memory_tb;
    wire [6:0] done;
    reg test_pass = 0;
    integer fd;
    modular_axi_memory_checker #(.CASE_ID(0)) main_case (.done(done[0]));
    modular_axi_memory_checker #(.CASE_ID(1), .BASE(0), .LIMIT(64'hffffffff)) full_window (.done(done[1]));
    modular_axi_memory_checker #(.CASE_ID(2), .BASE(64'h2000), .LIMIT(64'h1000)) reversed (.done(done[2]));
    modular_axi_memory_checker #(.CASE_ID(3), .BASE(64'h100001000), .LIMIT(64'h100001fff)) wide_base (.done(done[3]));
    modular_axi_memory_checker #(.CASE_ID(4), .BASE(64'h1000), .LIMIT(64'h100001fff)) wide_limit (.done(done[4]));
    modular_axi_memory_checker #(.CASE_ID(5), .BASE(64'hffffffff), .LIMIT(64'hffffffff)) narrow_top (.done(done[5]));
    modular_axi_memory_checker #(.CASE_ID(6), .BASE(64'h1001), .LIMIT(64'h1007)) unaligned_base (.done(done[6]));
    initial begin
        #500000;
        $fatal(1, "MODULAR_AXI_MEMORY watchdog expired");
    end
    initial begin
        wait (&done);
        fd = $fopen("modular_axi_memory.PASS", "w");
        if (!fd) $fatal(1, "cannot create fresh PASS marker");
        $fdisplay(fd, "MODULAR_AXI_MEMORY_PASS");
        $fclose(fd);
        test_pass = 1;
        $display("MODULAR_AXI_MEMORY_PASS: all seven parameter cases passed");
        $finish;
    end
endmodule
`default_nettype wire
