`timescale 1ns/1ps
`default_nettype none

module modular_tick_adapter_tb;
    // Non-word-multiple widths exercise generic packing, including high bits.
    localparam integer QW = 173, RW = 137;
    reg aclk = 0;
    always #5 aclk = ~aclk;
    reg aresetn = 0;
    reg request_valid = 0, result_ready = 0;
    reg [QW-1:0] request_payload = 0;
    wire request_ready, result_valid, core_ap_start;
    wire [RW-1:0] result_payload;
    wire [QW-1:0] core_request;
    wire core_ap_done, core_ap_ready, core_ap_idle;
    wire [RW-1:0] core_result;

    modular_tick_adapter #(.WIDTH(QW), .RWIDTH(RW)) dut (
        .aclk(aclk), .aresetn(aresetn),
        .request_valid(request_valid), .request_ready(request_ready),
        .request_payload(request_payload), .result_valid(result_valid),
        .result_ready(result_ready), .result_payload(result_payload),
        .core_ap_start(core_ap_start), .core_ap_done(core_ap_done),
        .core_ap_ready(core_ap_ready), .core_ap_idle(core_ap_idle),
        .core_request(core_request), .core_result(core_result)
    );

    reg [31:0] rng = 32'h61a9b407;
    always @(negedge aclk)
        rng <= {rng[30:0], rng[31] ^ rng[21] ^ rng[1] ^ rng[0]};

    reg block_idle = 0, block_accept = 0, freeze_done = 0;
    reg early_ready = 1;
    integer latency = 4;
    reg busy = 0;
    integer remaining = 0;
    reg [QW-1:0] captured = 0;
    // Acceptance is the fake core's actual invocation event. For late-ready
    // mode, start is acknowledged only at completion, as in sequential HLS.
    wire accept = aresetn && core_ap_start && core_ap_idle && !block_accept;
    assign core_ap_idle = aresetn && !busy && !block_idle;
    assign core_ap_done = aresetn && busy && remaining == 0 && !freeze_done;
    assign core_ap_ready = early_ready ? accept : core_ap_done;

    function automatic [RW-1:0] fake_compute(input reg [QW-1:0] value);
        integer k;
        begin
            for (k = 0; k < RW; k = k + 1)
                fake_compute[k] = value[(k*7)%QW] ^ value[(k*11+37)%QW] ^ (k%3 == 0);
        end
    endfunction
    // Deliberately corrupt the live result immediately after done. A stalled
    // consumer must see the adapter's snapshot, never these changing wires.
    assign core_result = core_ap_done ? fake_compute(captured) : {RW{rng[5]}};
    always @(posedge aclk or negedge aresetn) begin
        if (!aresetn) begin
            busy <= 0;
            remaining <= 0;
            captured <= 0;
        end else begin
            if (accept) begin
                busy <= 1;
                captured <= core_request;
                remaining <= latency;
            end else if (core_ap_done) busy <= 0;
            else if (busy && remaining != 0) remaining <= remaining - 1;
        end
    end

    // Independent FIFO scoreboard populated ONLY at external request edges.
    // No DUT state/hierarchy is used to infer expected transactions or data.
    reg [QW-1:0] commands [0:16383];
    integer enqueued = 0, launched = 0, completed = 0, retired = 0;
    integer total_requests = 0, total_starts = 0, total_done = 0, total_results = 0;
    integer canceled = 0, epochs = 0, start_stalls = 0, result_stalls = 0;
    integer early_seen = 0, late_seen = 0, min_seen = 0;
    reg previous_start_stall = 0, previous_result_stall = 0;
    reg previous_request_stall = 0, core_owned = 0;
    reg [QW-1:0] previous_core, previous_request, owned_command;
    reg [RW-1:0] previous_result;
    integer bitno;

    always @(posedge aclk) begin
        if (!aresetn) begin
            enqueued = 0; launched = 0; completed = 0; retired = 0;
            previous_start_stall = 0; previous_result_stall = 0;
            previous_request_stall = 0; core_owned = 0;
            if (request_ready || result_valid || core_ap_start)
                $fatal(1, "interface active during reset");
        end else begin
            if (previous_start_stall && (!core_ap_start || core_request !== previous_core))
                $fatal(1, "start/request not held until ready or done");
            if (previous_result_stall && (!result_valid || result_payload !== previous_result))
                $fatal(1, "result changed under backpressure");
            if (previous_request_stall && (!request_valid || request_payload !== previous_request))
                $fatal(1, "test producer violated ready/valid");
            if (core_owned && core_request !== owned_command)
                $fatal(1, "scalar command changed during invocation");
            if (request_valid && request_ready) begin
                if (enqueued != retired) $fatal(1, "adapter exceeded one-command capacity");
                if (enqueued == 16384) $fatal(1, "scoreboard capacity");
                commands[enqueued] = request_payload;
                enqueued = enqueued + 1;
                total_requests = total_requests + 1;
            end
            if (accept) begin
                if (launched >= enqueued || launched != completed)
                    $fatal(1, "duplicate/unsolicited/overlapped invocation");
                if (core_request !== commands[launched]) $fatal(1, "command mismatch");
                owned_command = core_request; core_owned = 1;
                launched = launched + 1; total_starts = total_starts + 1;
                if (early_ready) early_seen = early_seen + 1;
                else late_seen = late_seen + 1;
                if (latency == 0) min_seen = min_seen + 1;
            end
            if (core_ap_done) begin
                if (completed >= launched) $fatal(1, "unsolicited completion");
                completed = completed + 1; total_done = total_done + 1;
                core_owned = 0;
            end
            if (result_valid) begin
                if (retired >= completed) $fatal(1, "duplicate/premature result");
                // Separate bitwise oracle reads the original external command,
                // not fake_compute(), captured, or the DUT's core_request.
                for (bitno = 0; bitno < RW; bitno = bitno + 1)
                    if (result_payload[bitno] !==
                        (commands[retired][(7*bitno)%QW] ^
                         commands[retired][(37+11*bitno)%QW] ^ (bitno%3 == 0)))
                        $fatal(1, "result mismatch transaction %0d bit %0d", retired, bitno);
                if (core_ap_start || request_ready) $fatal(1, "restart/refill with pending result");
                if (result_ready) begin
                    retired = retired + 1; total_results = total_results + 1;
                end
            end
            previous_start_stall = core_ap_start && !core_ap_ready && !core_ap_done;
            previous_core = core_request;
            previous_result_stall = result_valid && !result_ready;
            previous_result = result_payload;
            previous_request_stall = request_valid && !request_ready;
            previous_request = request_payload;
            if (previous_start_stall) start_stalls = start_stalls + 1;
            if (previous_result_stall) result_stalls = result_stalls + 1;
        end
    end

    task automatic step(input integer count);
        repeat (count) @(negedge aclk);
    endtask

    task automatic send_command;
        integer k;
        begin
            @(negedge aclk);
            for (k = 0; k < QW; k = k + 1)
                request_payload[k] = rng[k%32] ^ ((total_requests+k)%5 == 0);
            request_valid = 1;
            do @(posedge aclk); while (!request_ready);
            @(negedge aclk);
            request_valid = 0;
            request_payload = ~request_payload;
        end
    endtask

    task automatic drain;
        begin
            result_ready = 1;
            wait (enqueued == retired);
            step(3);
            if (enqueued != launched || launched != completed || completed != retired)
                $fatal(1, "drain accounting mismatch");
            result_ready = 0;
        end
    endtask

    task automatic reset_all;
        begin
            @(negedge aclk);
            canceled = canceled + enqueued - retired;
            aresetn = 0;
            request_valid = 0; result_ready = 0;
            step(3);
            block_idle = 0; block_accept = 0; freeze_done = 0;
            aresetn = 1; epochs = epochs + 1;
            step(2);
        end
    endtask

    reg test_pass = 0;
    integer n, fd;
    initial begin
        // Global simulation watchdog, independent of all blocking task waits.
        repeat (300000) @(posedge aclk);
        $fatal(1, "watchdog");
    end
    initial begin
        reset_all();
        // Captured command must not start before idle. Cancellation while queued.
        block_idle = 1;
        send_command(); step(25);
        if (core_ap_start || launched != 0) $fatal(1, "started before idle");
        reset_all();

        // Held start with delayed acceptance; cancel before the core accepts.
        block_accept = 1;
        send_command(); wait (core_ap_start); step(30);
        if (launched != 0) $fatal(1, "accepted despite core stall");
        reset_all();

        // Early acknowledgement, then a long running interval; cancel in RUN.
        early_ready = 1; freeze_done = 1; latency = 2;
        send_command(); wait (busy); step(25);
        if (core_ap_start) $fatal(1, "start did not drop after ready");
        reset_all();

        // Late ready coincident with done. Reset while start remains asserted.
        early_ready = 0; freeze_done = 1;
        send_command(); wait (busy); step(25);
        if (!core_ap_start) $fatal(1, "start dropped before late ready");
        reset_all();

        // Result snapshot must survive a long stall and a waiting next command.
        early_ready = 0; latency = 0;
        send_command(); wait (result_valid); step(80);
        fork
            send_command();
            begin step(70); result_ready = 1; end
        join
        drain();

        // Coordinated cancellation of a completed but unconsumed result.
        early_ready = 1;
        send_command(); wait (result_valid); step(20);
        reset_all();
        latency = 0;
        send_command(); drain();

        // Thousands of transactions, independent idle/accept/done/result stalls.
        for (n = 0; n < 4000; n = n + 1) begin
            early_ready = rng[0];
            latency = {28'b0, rng[7:4]};
            block_idle = 1; block_accept = 1;
            send_command();
            step(1 + (rng[11:8] % 5)); block_idle = 0;
            step(1 + (rng[15:12] % 7)); block_accept = 0;
            wait (result_valid);
            step(rng[20:16] % 12);
            drain();
            step(rng[23:21] % 3);
        end
        step(30);
        if (early_seen < 1000 || late_seen < 1000 || min_seen < 100 ||
            start_stalls < 1000 || result_stalls < 1000 || canceled != 5 ||
            total_requests != total_results + canceled || total_results < 4000)
            $fatal(1, "coverage/accounting failure");
        $display("COUNTERS requests=%0d starts=%0d done=%0d results=%0d canceled=%0d epochs=%0d early=%0d late=%0d minimum=%0d start_stalls=%0d result_stalls=%0d",
                 total_requests, total_starts, total_done, total_results, canceled,
                 epochs, early_seen, late_seen, min_seen, start_stalls, result_stalls);
        fd = $fopen("modular_tick_adapter.PASS", "w");
        if (fd == 0) $fatal(1, "cannot write PASS marker");
        $fdisplay(fd, "MODULAR_TICK_ADAPTER_PASS");
        $fclose(fd);
        test_pass = 1;
        $display("MODULAR_TICK_ADAPTER_PASS");
        $finish;
    end
endmodule

`default_nettype wire