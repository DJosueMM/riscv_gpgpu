`timescale 1ns/1ps
`default_nettype none

module modular_axil_bridge_tb;
    reg aclk = 0;
    always #5 aclk = ~aclk;
    reg aresetn = 0;
    reg [31:0] awaddr = 0, wdata = 0, araddr = 0;
    reg [3:0] wstrb = 0;
    reg awvalid = 0, wvalid = 0, arvalid = 0;
    wire awready, wready, arready;
    wire [1:0] bresp, rresp;
    wire [31:0] rdata;
    wire bvalid, rvalid;
    reg bready = 0, rready = 0;
    wire req_valid, req_write, rsp_ready;
    wire [31:0] req_address, req_data;
    wire [3:0] req_strb;
    wire req_ready;
    reg rsp_valid = 0;
    reg [31:0] rsp_data = 0;
    reg [1:0] rsp_error = 0;

    modular_axil_bridge dut (
        .aclk(aclk), .aresetn(aresetn),
        .s_axi_awaddr(awaddr), .s_axi_awprot(3'b000),
        .s_axi_awvalid(awvalid), .s_axi_awready(awready),
        .s_axi_wdata(wdata), .s_axi_wstrb(wstrb),
        .s_axi_wvalid(wvalid), .s_axi_wready(wready),
        .s_axi_bresp(bresp), .s_axi_bvalid(bvalid), .s_axi_bready(bready),
        .s_axi_araddr(araddr), .s_axi_arprot(3'b000),
        .s_axi_arvalid(arvalid), .s_axi_arready(arready),
        .s_axi_rdata(rdata), .s_axi_rresp(rresp),
        .s_axi_rvalid(rvalid), .s_axi_rready(rready),
        .backend_req_valid(req_valid), .backend_req_write(req_write),
        .backend_req_address(req_address), .backend_req_data(req_data),
        .backend_req_strb(req_strb), .backend_req_ready(req_ready),
        .backend_rsp_valid(rsp_valid), .backend_rsp_ready(rsp_ready),
        .backend_rsp_data(rsp_data), .backend_rsp_error(rsp_error)
    );

    // Sparse, FULL-address decode: 32 contiguous words and one-hot addresses
    // for every remaining aligned address bit. Misaligned/unknown != aliases.
    function automatic integer decode(input reg [31:0] address);
        integer bitno;
        begin
            decode = -1;
            if (address < 32'h80 && address[1:0] == 0)
                decode = address >> 2;
            for (bitno = 7; bitno < 32; bitno = bitno + 1)
                if (address == (32'h1 << bitno)) decode = 32 + bitno - 7;
        end
    endfunction

    function automatic [1:0] raw_error(input reg [31:0] address);
        begin
            if (decode(address) >= 0) raw_error = 2'b00;
            else if (address == 32'h84) raw_error = 2'b01;
            else if (address == 32'h88) raw_error = 2'b10;
            else raw_error = 2'b11;
        end
    endfunction

    function automatic [1:0] axi_error(input reg [31:0] address);
        reg [1:0] e;
        begin
            e = raw_error(address);
            axi_error = e == 2'b01 ? 2'b10 : e;
        end
    endfunction

    reg [31:0] memory [0:63];
    reg [31:0] reference_memory [0:63];
    reg [31:0] rng = 32'h97c42a31;
    reg auto_ready = 1;
    reg block_backend = 0, hold_response = 0;
    reg backend_busy = 0;
    integer delay_left = 0;
    integer forced_delay = -1;
    integer mi, lane;
    assign req_ready = aresetn && !backend_busy && !rsp_valid &&
                       !block_backend && rng[0];

    // Fixed-seed pseudo-random stalls; independent streams of bits for each
    // channel. All stimulus changes at falling edges, all sampling at rising.
    always @(negedge aclk) begin
        rng <= {rng[30:0], rng[31] ^ rng[21] ^ rng[1] ^ rng[0]};
        if (auto_ready) begin
            bready <= aresetn && rng[3];
            rready <= aresetn && rng[7];
        end
    end

    // One-entry delayed backend. Data/error remain stable until consumed.
    always @(posedge aclk) begin
        if (!aresetn) begin
            backend_busy <= 0;
            rsp_valid <= 0;
            rsp_data <= 0;
            rsp_error <= 0;
            delay_left <= 0;
            for (mi = 0; mi < 64; mi = mi + 1)
                memory[mi] <= 32'ha5000000 ^ mi;
        end else begin
            if (rsp_valid && rsp_ready) begin
                rsp_valid <= 0;
                backend_busy <= 0;
            end
            if (backend_busy && !rsp_valid && !hold_response) begin
                if (delay_left == 0) rsp_valid <= 1;
                else delay_left <= delay_left - 1;
            end
            if (req_valid && req_ready) begin
                backend_busy <= 1;
                delay_left <= forced_delay >= 0 ? forced_delay : {28'b0, rng[11:8]};
                rsp_error <= raw_error(req_address);
                rsp_data <= 0;
                if (decode(req_address) >= 0) begin
                    if (req_write) begin
                        for (lane = 0; lane < 4; lane = lane + 1)
                            if (req_strb[lane])
                                memory[decode(req_address)][lane*8 +: 8]
                                    <= req_data[lane*8 +: 8];
                    end else rsp_data <= memory[decode(req_address)];
                end
            end
        end
    end

    // Scoreboard is driven by AXI handshakes, NOT by DUT internal registers.
    // Backend comparisons therefore detect lost/address-aliased/mispaired ops.
    reg saw_aw = 0, saw_w = 0, saw_ar = 0;
    reg issued_w = 0, issued_r = 0;
    reg expected_b = 0, expected_r = 0;
    reg [31:0] saved_aw, saved_w, saved_ar, expected_data;
    reg [3:0] saved_strb;
    reg [1:0] expected_bresp, expected_rresp;
    reg active_backend = 0;
    reg previous_req_stall = 0, previous_b_stall = 0, previous_r_stall = 0;
    reg previous_rsp_stall = 0;
    reg previous_aw_stall = 0, previous_w_stall = 0, previous_ar_stall = 0;
    reg [31:0] previous_aw, previous_ar;
    reg [35:0] previous_w;
    reg [68:0] previous_req;
    reg [1:0] previous_b;
    reg [33:0] previous_r, previous_rsp;
    integer writes = 0, reads = 0, requests = 0;
    integer epoch_writes = 0, epoch_reads = 0, epoch_requests = 0;
    integer req_stalls = 0, b_stalls = 0, r_stalls = 0;
    integer concurrent_seen = 0, both_responses = 0;
    integer resets = 0;
    integer si;
    reg [31:0] byte_mask;

    always @(posedge aclk) begin
        if (!aresetn) begin
            saw_aw = 0; saw_w = 0; saw_ar = 0;
            issued_w = 0; issued_r = 0;
            expected_b = 0; expected_r = 0;
            active_backend = 0;
            previous_req_stall = 0; previous_b_stall = 0;
            previous_r_stall = 0; previous_rsp_stall = 0;
            previous_aw_stall = 0; previous_w_stall = 0; previous_ar_stall = 0;
            epoch_writes = 0; epoch_reads = 0; epoch_requests = 0;
            for (si = 0; si < 64; si = si + 1)
                reference_memory[si] = 32'ha5000000 ^ si;
        end else begin
            // Also qualify the driver: never withdraw an unaccepted VALID.
            if (previous_aw_stall && (!awvalid || awaddr !== previous_aw))
                $fatal(1, "test master changed stalled AW");
            if (previous_w_stall && (!wvalid || {wdata, wstrb} !== previous_w))
                $fatal(1, "test master changed stalled W");
            if (previous_ar_stall && (!arvalid || araddr !== previous_ar))
                $fatal(1, "test master changed stalled AR");
            previous_aw_stall = awvalid && !awready;
            previous_w_stall = wvalid && !wready;
            previous_ar_stall = arvalid && !arready;
            previous_aw = awaddr; previous_w = {wdata, wstrb}; previous_ar = araddr;
            if (previous_req_stall &&
                (!req_valid || {req_write, req_address, req_data, req_strb} !== previous_req))
                $fatal(1, "backend request changed while stalled");
            if (previous_b_stall && (!bvalid || bresp !== previous_b))
                $fatal(1, "B changed while stalled");
            if (previous_r_stall && (!rvalid || {rresp, rdata} !== previous_r))
                $fatal(1, "R changed while stalled");
            if (previous_rsp_stall && (!rsp_valid || {rsp_error, rsp_data} !== previous_rsp))
                $fatal(1, "test backend response changed while stalled");
            previous_req_stall = req_valid && !req_ready;
            previous_b_stall = bvalid && !bready;
            previous_r_stall = rvalid && !rready;
            previous_rsp_stall = rsp_valid && !rsp_ready;
            previous_req = {req_write, req_address, req_data, req_strb};
            previous_b = bresp;
            previous_r = {rresp, rdata};
            previous_rsp = {rsp_error, rsp_data};
            if (previous_req_stall) req_stalls = req_stalls + 1;
            if (previous_b_stall) b_stalls = b_stalls + 1;
            if (previous_r_stall) r_stalls = r_stalls + 1;

            if (awvalid && awready) begin
                if (saw_aw) $fatal(1, "AW slot overflow");
                saw_aw = 1; saved_aw = awaddr;
            end
            if (wvalid && wready) begin
                if (saw_w) $fatal(1, "W slot overflow");
                saw_w = 1; saved_w = wdata; saved_strb = wstrb;
            end
            if (arvalid && arready) begin
                if (saw_ar) $fatal(1, "AR slot overflow");
                saw_ar = 1; saved_ar = araddr;
            end
            if (saw_aw && saw_w && saw_ar) concurrent_seen = concurrent_seen + 1;
            if (rsp_valid && rsp_ready) begin
                if (!active_backend) $fatal(1, "backend response without request");
                active_backend = 0;
            end
            if (req_valid && req_ready) begin
                if (active_backend) $fatal(1, "more than one backend outstanding");
                active_backend = 1;
                requests = requests + 1; epoch_requests = epoch_requests + 1;
                if (req_write) begin
                    if (!saw_aw || !saw_w || issued_w ||
                        req_address !== saved_aw || req_data !== saved_w || req_strb !== saved_strb)
                        $fatal(1, "wrong/duplicate write request addr=%h expected=%h", req_address, saved_aw);
                    issued_w = 1; expected_b = 1;
                    expected_bresp = axi_error(saved_aw);
                    if (decode(saved_aw) >= 0) begin
                        byte_mask = {{8{saved_strb[3]}}, {8{saved_strb[2]}},
                                     {8{saved_strb[1]}}, {8{saved_strb[0]}}};
                        reference_memory[decode(saved_aw)] =
                            (reference_memory[decode(saved_aw)] & ~byte_mask) | (saved_w & byte_mask);
                    end
                end else begin
                    if (!saw_ar || issued_r || req_address !== saved_ar ||
                        req_data !== 0 || req_strb !== 0)
                        $fatal(1, "wrong/duplicate read request addr=%h expected=%h", req_address, saved_ar);
                    issued_r = 1; expected_r = 1;
                    expected_rresp = axi_error(saved_ar);
                    expected_data = decode(saved_ar) >= 0 ? reference_memory[decode(saved_ar)] : 0;
                end
            end
            if (bvalid) begin
                if (!expected_b || bresp !== expected_bresp)
                    $fatal(1, "unexpected/wrong B response %b expected %b", bresp, expected_bresp);
                if (bready) begin
                    expected_b = 0; saw_aw = 0; saw_w = 0; issued_w = 0;
                    writes = writes + 1; epoch_writes = epoch_writes + 1;
                end
            end
            if (rvalid) begin
                if (!expected_r || rresp !== expected_rresp || rdata !== expected_data)
                    $fatal(1, "unexpected/wrong R response data=%h expected=%h resp=%b expected=%b",
                           rdata, expected_data, rresp, expected_rresp);
                if (rready) begin
                    expected_r = 0; saw_ar = 0; issued_r = 0;
                    reads = reads + 1; epoch_reads = epoch_reads + 1;
                end
            end
            if (bvalid && rvalid) both_responses = both_responses + 1;
        end
    end

    task automatic clocks(input integer n);
        repeat (n) @(negedge aclk);
    endtask

    task automatic send_aw(input reg [31:0] address, input integer gap);
        clocks(gap + 1);
        awaddr = address; awvalid = 1;
        do @(posedge aclk); while (!awready);
        @(negedge aclk); awvalid = 0; awaddr = ~address;
    endtask

    task automatic send_w(input reg [31:0] data, input reg [3:0] strb, input integer gap);
        clocks(gap + 1);
        wdata = data; wstrb = strb; wvalid = 1;
        do @(posedge aclk); while (!wready);
        @(negedge aclk); wvalid = 0; wdata = ~data; wstrb = ~strb;
    endtask

    task automatic send_read(input reg [31:0] address, input integer gap);
        clocks(gap + 1);
        araddr = address; arvalid = 1;
        do @(posedge aclk); while (!arready);
        @(negedge aclk); arvalid = 0; araddr = ~address;
    endtask

    task automatic send_write(input reg [31:0] address, input reg [31:0] data,
                              input reg [3:0] strb, input integer aw_gap, input integer w_gap);
        fork
            send_aw(address, aw_gap);
            send_w(data, strb, w_gap);
        join
    endtask

    task automatic drain;
        begin
            // Called after stimulus handshakes; sample after scoreboard edges.
            @(negedge aclk);
            while (saw_aw || saw_w || saw_ar || active_backend || bvalid || rvalid)
                @(negedge aclk);
            if (epoch_requests != epoch_writes + epoch_reads)
                $fatal(1, "request/response accounting mismatch");
        end
    endtask

    task automatic reset_bus;
        begin
            @(negedge aclk);
            aresetn = 0;
            awvalid = 0; wvalid = 0; arvalid = 0;
            bready = 0; rready = 0;
            clocks(3);
            if ({awready, wready, arready, req_valid, rsp_ready, bvalid, rvalid} !== 7'b0)
                $fatal(1, "reset did not quiesce channels");
            aresetn = 1;
            resets = resets + 1;
            clocks(2);
        end
    endtask

    // Bounded simulation even if a task or protocol handshake deadlocks.
    initial begin
        #1500000;
        $fatal(1, "WATCHDOG: test exceeded 150000 clocks");
    end

    integer i, j;
    integer before_w, before_r, before_req;
    reg [31:0] address;
    reg test_pass = 0; // Tcl must see this AND the fresh PASS marker file.
    integer pass_fd;
    initial begin
        reset_bus();
        $display("PHASE independent AW/W and all 16 byte strobes");
        for (i = 0; i < 16; i = i + 1) begin
            // Offsets 04/08/0c are real words, NOT mod-16 padding.
            address = (i % 4) * 4;
            send_write(address, 32'h01234567 ^ (32'h1020304 * i), i[3:0],
                       i % 3 == 1 ? 7 : 0, i % 3 == 0 ? 7 : 0);
            drain();
            send_read(address, 0); drain();
        end

        $display("PHASE full address bits, strict decode and error responses");
        for (i = 2; i < 32; i = i + 1) begin
            address = 32'h1 << i;
            send_write(address, 32'hbeef0000 ^ address, 4'hf, 0, 0); drain();
            send_read(address, 0); drain();
        end
        for (i = 0; i < 6; i = i + 1) begin
            case (i)
                0: address = 32'h1;
                1: address = 32'h2;
                2: address = 32'h84;
                3: address = 32'h88;
                4: address = 32'h10000004;
                5: address = 32'hfffffffc;
            endcase
            send_write(address, 32'hffffffff, 4'hf, 0, 0); drain();
            send_read(address, 0); drain();
        end
        // Read every mapped location after invalid writes to catch alias damage.
        for (i = 0; i < 32; i = i + 1) begin
            send_read(i * 4, 0); drain();
        end
        for (i = 7; i < 32; i = i + 1) begin
            send_read(32'h1 << i, 0); drain();
        end

        $display("PHASE simultaneous read/write and randomized stalls");
        for (i = 0; i < 120; i = i + 1) begin
            fork
                send_write((i % 32) * 4, 32'hc0010000 ^ i, i[3:0], i % 5, (i * 3) % 5);
                send_read((i % 32) * 4, i % 4);
            join
            drain();
        end

        $display("PHASE request arbitration lock under backend stall");
        block_backend = 1;
        send_read(32'h4, 0);
        wait (req_valid);
        send_write(32'h8, 32'habcd1234, 4'hf, 0, 0);
        clocks(20); // Newly arriving write must not change stalled read owner.
        block_backend = 0; drain();
        block_backend = 1;
        send_write(32'hc, 32'h56789abc, 4'hf, 0, 0);
        wait (req_valid);
        send_read(32'h10, 0);
        clocks(20); // And a new read must not change the stalled write owner.
        block_backend = 0; drain();

        $display("PHASE incomplete AW/W must not block reads");
        before_r = reads;
        send_aw(32'h4, 0);
        send_read(32'h8, 0);
        wait (reads == before_r + 1);
        send_w(32'hface0123, 4'hf, 0); drain();
        before_r = reads;
        send_w(32'h9876abcd, 4'hf, 0);
        send_read(32'hc, 0);
        wait (reads == before_r + 1);
        send_aw(32'h10, 0); drain();

        $display("PHASE B/R stalls, queue capacity, independent progress");
        @(negedge aclk); auto_ready = 0; bready = 0; rready = 0;
        fork
            send_write(32'hc, 32'h77777777, 4'hf, 0, 0);
            send_read(32'h10, 0);
        join
        wait (bvalid && rvalid);
        before_w = writes; before_r = reads; before_req = requests;
        // Legal queued probes hold VALID/payload throughout backpressure and
        // eventually handshake. No unaccepted AXI VALID is withdrawn.
        fork
            send_write(32'h14, 32'h22222222, 4'hf, 0, 0);
            send_read(32'h18, 0);
            begin
                clocks(2);
                for (j = 0; j < 25; j = j + 1) begin
                    @(negedge aclk);
                    if (!awvalid || !wvalid || !arvalid || awready || wready || arready ||
                        requests != before_req)
                        $fatal(1, "queue capacity/probe gate under response stalls");
                end
                rready = 1;
                wait (reads == before_r + 2);
                @(negedge aclk);
                if (writes != before_w || !bvalid || !awvalid || !wvalid)
                    $fatal(1, "B stall blocked read progress or accepted extra write");
                bready = 1;
            end
        join
        drain();
        rready = 0;
        send_read(32'h20, 0); wait (rvalid);
        before_r = reads; before_w = writes;
        send_write(32'h24, 32'h12345678, 4'hf, 0, 0);
        clocks(40);
        if (writes != before_w + 1 || reads != before_r || !rvalid)
            $fatal(1, "R stall blocked independent write progress");
        rready = 1; drain(); auto_ready = 1;

        $display("PHASE coordinated resets: fragments, SEND, WAIT, B/R");
        send_aw(32'h4, 0); reset_bus(); // incomplete AW
        send_w(32'hdeadbeef, 4'hf, 0); reset_bus(); // incomplete W
        block_backend = 1;
        send_write(32'h8, 32'h11111111, 4'hf, 0, 0);
        send_read(32'hc, 0); wait (req_valid);
        reset_bus(); block_backend = 0; // stalled backend SEND + pending AR
        hold_response = 1;
        send_write(32'h10, 32'h22222222, 4'hf, 0, 0);
        wait (backend_busy); reset_bus(); hold_response = 0; // WAIT write
        hold_response = 1;
        send_read(32'h14, 0); wait (backend_busy);
        reset_bus(); hold_response = 0; // WAIT read
        @(negedge aclk); auto_ready = 0; bready = 0; rready = 0;
        fork
            send_write(32'h18, 32'h33333333, 4'hf, 0, 0);
            send_read(32'h1c, 0);
        join
        wait (bvalid && rvalid); reset_bus(); auto_ready = 1;
        clocks(30);
        if (bvalid || rvalid || req_valid || backend_busy)
            $fatal(1, "stale transaction survived coordinated reset");

        $display("PHASE recovery and minimum backend delay");
        forced_delay = 0;
        for (i = 0; i < 16; i = i + 1) begin
            fork
                send_write(i * 4, 32'hfeed0000 | i, 4'hf, 0, 0);
                send_read((15 - i) * 4, 0);
            join
            drain();
        end
        clocks(5);
        if (req_stalls == 0 || b_stalls < 25 || r_stalls < 25 ||
            concurrent_seen == 0 || both_responses == 0 || resets != 7)
            $fatal(1, "coverage gate failed");
        $display("COUNTS writes=%0d reads=%0d requests=%0d resets=%0d req_stalls=%0d B_stalls=%0d R_stalls=%0d",
                 writes, reads, requests, resets, req_stalls, b_stalls, r_stalls);
        test_pass = 1;
        pass_fd = $fopen("modular_axil.PASS", "w");
        if (pass_fd == 0) $fatal(1, "cannot create PASS marker");
        $fdisplay(pass_fd, "MODULAR_AXIL_PASS");
        $fclose(pass_fd);
        $display("MODULAR_AXIL_PASS");
        $finish;
    end
endmodule
`default_nettype wire