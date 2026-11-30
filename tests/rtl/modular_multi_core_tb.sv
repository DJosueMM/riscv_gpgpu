`timescale 1ns/1ps
`default_nettype none

// Clock-level XSim qualification testbench for the 4-Compute-Unit (4-CU)
// connected KV260 wrapper + shell + generated modular_multi_core_tick HLS IP.
// Exercises:
//   1. 16-Thread (4 CUs x 4 lanes) Parallel Sentinel Store kernel via AXI-Lite
//      program loader + manual per-CU/lane x3 seeding + AXI4 DDR stores + SNAPSHOT.
//   2. 16-Thread (4 CUs x 4 lanes) Real Compiled CUDA vector_add kernel via
//      SOFTRESET + program reload + CFG_AUTOSEED + AXI4 DDR parameter/array loads
//      and stores + per-CU retirement & final DDR verification.
module modular_multi_core_tb;
    localparam integer CUDA_WORDS = 24;
    localparam [31:0] CONTROL_BASE = 32'ha0000000;
    localparam [31:0] DDR_BASE     = 32'h60000000;

    reg [31:0] cuda_rom [0:CUDA_WORDS-1];
    integer i;
    initial begin
        $readmemh("vector_add.hex", cuda_rom);
        for (i = 0; i < CUDA_WORDS; i = i + 1) begin
            if ((^cuda_rom[i]) === 1'bx)
                $fatal(1, "missing/unknown compiled CUDA ROM word %0d", i);
        end
    end

    reg clk = 0;
    always #5 clk = ~clk;
    reg rstn = 0;

    // Host AXI4-Lite master signals
    reg [31:0] awaddr = 0, wdata = 0, araddr = 0;
    reg [3:0]  wstrb = 4'hf;
    reg        awvalid = 0, wvalid = 0, bready = 0, arvalid = 0, rready = 0;
    wire       awready, wready, bvalid, arready, rvalid;
    wire [1:0] bresp, rresp;
    wire [31:0] rdata;
    wire       irq;

    // External DDR AXI4 slave signals
    wire [0:0]  ax_awid, ax_arid;
    wire [31:0] ax_awaddr, ax_wdata, ax_araddr;
    wire [7:0]  ax_awlen, ax_arlen;
    wire [2:0]  ax_awsize, ax_awprot, ax_arsize, ax_arprot;
    wire [1:0]  ax_awburst, ax_arburst;
    wire        ax_awlock, ax_arlock;
    wire [3:0]  ax_awcache, ax_awqos, ax_wstrb, ax_arcache, ax_arqos;
    wire        ax_awvalid, ax_awready, ax_wlast, ax_wvalid, ax_wready, ax_bready;
    wire        ax_arvalid, ax_arready, ax_rready;
    reg         ax_bvalid = 0, ax_rvalid = 0;
    reg  [31:0] ax_rdata = 0;

    modular_multi_kv260_wrapper top (
        .aclk(clk), .aresetn(rstn),
        .s_axi_awaddr(awaddr), .s_axi_awprot(3'b0), .s_axi_awvalid(awvalid), .s_axi_awready(awready),
        .s_axi_wdata(wdata), .s_axi_wstrb(wstrb), .s_axi_wvalid(wvalid), .s_axi_wready(wready),
        .s_axi_bresp(bresp), .s_axi_bvalid(bvalid), .s_axi_bready(bready),
        .s_axi_araddr(araddr), .s_axi_arprot(3'b0), .s_axi_arvalid(arvalid), .s_axi_arready(arready),
        .s_axi_rdata(rdata), .s_axi_rresp(rresp), .s_axi_rvalid(rvalid), .s_axi_rready(rready),
        .m_axi_awid(ax_awid), .m_axi_awaddr(ax_awaddr), .m_axi_awlen(ax_awlen),
        .m_axi_awsize(ax_awsize), .m_axi_awburst(ax_awburst), .m_axi_awlock(ax_awlock),
        .m_axi_awcache(ax_awcache), .m_axi_awprot(ax_awprot), .m_axi_awqos(ax_awqos),
        .m_axi_awvalid(ax_awvalid), .m_axi_awready(ax_awready),
        .m_axi_wdata(ax_wdata), .m_axi_wstrb(ax_wstrb), .m_axi_wlast(ax_wlast),
        .m_axi_wvalid(ax_wvalid), .m_axi_wready(ax_wready),
        .m_axi_bid(1'b0), .m_axi_bresp(2'b00), .m_axi_bvalid(ax_bvalid), .m_axi_bready(ax_bready),
        .m_axi_arid(ax_arid), .m_axi_araddr(ax_araddr), .m_axi_arlen(ax_arlen),
        .m_axi_arsize(ax_arsize), .m_axi_arburst(ax_arburst), .m_axi_arlock(ax_arlock),
        .m_axi_arcache(ax_arcache), .m_axi_arprot(ax_arprot), .m_axi_arqos(ax_arqos),
        .m_axi_arvalid(ax_arvalid), .m_axi_arready(ax_arready),
        .m_axi_rid(1'b0), .m_axi_rdata(ax_rdata), .m_axi_rresp(2'b00),
        .m_axi_rlast(1'b1), .m_axi_rvalid(ax_rvalid), .m_axi_rready(ax_rready),
        .irq(irq)
    );

    // Read-only hierarchical observation of shell interconnect
    wire [511:0] status = top.shell.status;
    wire [3:0]   cu_done = top.shell.done;
    wire [3:0]   cu_fault = top.shell.fault;
    wire [3:0]   pending = top.shell.irq_pending;
    wire [63:0]  ticks = top.shell.ticks;
    wire         protocol_fault = top.shell.protocol_fault;
    wire         mqvalid = top.shell.memory_valid, mqready = top.shell.memory_ready;
    wire [159:0] mq = top.shell.memory_request;
    wire         mrvalid = top.shell.response_valid, mrready = top.shell.response_ready;
    wire [127:0] mr = top.shell.response;
    wire         fqvalid = top.shell.fetch_req_valid, fqready = top.shell.fetch_req_ready;
    wire [31:0]  fqaddr = top.shell.fetch_req_address;
    wire         ivalid = top.shell.instruction_valid, iready = top.shell.instruction_ready;

    // Backing DDR memory model: 1024 words covering 0x60000000 .. 0x60000FFC
    reg [31:0] ddr_mem [0:1023];
    integer ddr_idx;
    initial begin
        for (ddr_idx = 0; ddr_idx < 1024; ddr_idx = ddr_idx + 1)
            ddr_mem[ddr_idx] = 32'hdeadbeef;
    end

    reg aw_have = 0, w_have = 0, write_committed = 0, read_pending = 0;
    reg [31:0] saved_aw = 0, saved_w = 0;
    reg [3:0]  saved_strb = 0;
    integer aw_count = 0, w_count = 0, b_count = 0, ar_count = 0, r_count = 0;
    integer cu_store_counts [0:3];
    integer cu_load_counts [0:3];
    initial begin
        for (i = 0; i < 4; i = i + 1) begin
            cu_store_counts[i] = 0;
            cu_load_counts[i] = 0;
        end
    end

    assign ax_awready = rstn && !aw_have && !write_committed;
    assign ax_wready  = rstn && !w_have && !write_committed;
    assign ax_arready = rstn && !read_pending;

    always @(posedge clk) if (rstn) begin
        if (ax_awvalid && ax_awready) begin
            if (ax_awaddr < DDR_BASE || ax_awaddr >= DDR_BASE + 32'h1000 || ax_awaddr[1:0] != 2'b00)
                $fatal(1, "AXI AW out of test DDR window: %h", ax_awaddr);
            saved_aw <= ax_awaddr;
            aw_have <= 1'b1;
            aw_count <= aw_count + 1;
        end
        if (ax_wvalid && ax_wready) begin
            if (ax_wstrb !== 4'hf || ax_wlast !== 1'b1)
                $fatal(1, "bad AXI W strobes/last");
            saved_w <= ax_wdata;
            saved_strb <= ax_wstrb;
            w_have <= 1'b1;
            w_count <= w_count + 1;
        end
        if (aw_have && w_have && !write_committed) begin
            ddr_mem[(saved_aw - DDR_BASE) >> 2] <= saved_w;
            write_committed <= 1'b1;
            ax_bvalid <= 1'b1;
        end
        if (ax_bvalid && ax_bready) begin
            ax_bvalid <= 1'b0;
            aw_have <= 1'b0;
            w_have <= 1'b0;
            write_committed <= 1'b0;
            b_count <= b_count + 1;
        end
        if (ax_arvalid && ax_arready) begin
            if (ax_araddr < DDR_BASE || ax_araddr >= DDR_BASE + 32'h1000 || ax_araddr[1:0] != 2'b00)
                $fatal(1, "AXI AR out of test DDR window: %h", ax_araddr);
            ax_rdata <= ddr_mem[(ax_araddr - DDR_BASE) >> 2];
            read_pending <= 1'b1;
            ax_rvalid <= 1'b1;
            ar_count <= ar_count + 1;
        end
        if (ax_rvalid && ax_rready) begin
            ax_rvalid <= 1'b0;
            read_pending <= 1'b0;
            r_count <= r_count + 1;
        end
    end

    integer cycles = 0, fetches = 0, instructions = 0, requests = 0, responses = 0;
    always @(posedge clk) if (rstn) begin
        cycles <= cycles + 1;
        if (cycles > 5000000)
            $fatal(1, "4-CU watchdog timeout cycles=%0d ticks=%0d status=%h", cycles, ticks, status);
        if (protocol_fault)
            $fatal(1, "4-CU shell protocol fault at tick %0d", ticks);
        if (fqvalid && fqready) begin
            fetches <= fetches + 1;
        end
        if (ivalid && iready) begin
            instructions <= instructions + 1;
        end
        if (mqvalid && mqready) begin
            requests <= requests + 1;
            if (mq[103:96] >= 8'd4 || mq[127:120] >= 8'd4)
                $fatal(1, "invalid CU/lane tag in memory request: %h", mq);
            if (mq[128])
                cu_store_counts[mq[103:96]] <= cu_store_counts[mq[103:96]] + 1;
            else
                cu_load_counts[mq[103:96]] <= cu_load_counts[mq[103:96]] + 1;
        end
        if (mrvalid && mrready) responses <= responses + 1;
    end

    // Host AXI4-Lite helper tasks
    task write_csr(input [31:0] offset, input [31:0] data, input [1:0] expected_err);
        begin
            @(negedge clk);
            awaddr = CONTROL_BASE + offset;
            wdata = data;
            wstrb = 4'hf;
            awvalid = 1'b1;
            wvalid = 1'b1;
            fork
                begin
                    do @(posedge clk); while (!awready);
                    @(negedge clk); awvalid = 1'b0;
                end
                begin
                    do @(posedge clk); while (!wready);
                    @(negedge clk); wvalid = 1'b0;
                end
            join
            wait (bvalid);
            if (bresp !== expected_err)
                $fatal(1, "AXI-Lite write %h bresp=%b expected=%b", offset, bresp, expected_err);
            @(negedge clk); bready = 1'b1;
            @(posedge clk);
            @(negedge clk); bready = 1'b0;
        end
    endtask

    reg [31:0] value;
    task read_csr(input [31:0] offset, input [1:0] expected_err);
        begin
            @(negedge clk);
            araddr = CONTROL_BASE + offset;
            arvalid = 1'b1;
            do @(posedge clk); while (!arready);
            @(negedge clk); arvalid = 1'b0;
            wait (rvalid);
            if (rresp !== expected_err)
                $fatal(1, "AXI-Lite read %h rresp=%b expected=%b", offset, rresp, expected_err);
            value = rdata;
            @(negedge clk); rready = 1'b1;
            @(posedge clk);
            @(negedge clk); rready = 1'b0;
        end
    endtask

    reg test_pass = 0;
    integer cu, lane, tid, elem, round_idx;
    reg [31:0] sentinel_prog [0:5];
    reg [31:0] stencil_prog [0:18];
    reg [31:0] xorshift_prog [0:25];
    reg [31:0] rv32im_prog [0:13];
    reg [31:0] hash_val, exp_val;

    initial begin
        // 6-instruction 16-thread parallel sentinel program:
        //   0x00: LUI  x1, 0x60000      (0x600000b7)
        //   0x04: SLLI x2, x3, 2        (0x00219113)
        //   0x08: ADD  x1, x1, x2       (0x002080b3)
        //   0x0c: ADDI x4, x3, 0x500    (0x50018213)
        //   0x10: SW   x4, 0(x1)        (0x0040a023)
        //   0x14: HALT                  (0x0000302b)
        sentinel_prog[0] = 32'h600000b7;
        sentinel_prog[1] = 32'h00219113;
        sentinel_prog[2] = 32'h002080b3;
        sentinel_prog[3] = 32'h50018213;
        sentinel_prog[4] = 32'h0040a023;
        sentinel_prog[5] = 32'h0000302b;

        // 19-instruction 16-thread 64-Element Grid-Stride 1D 3-Tap Stencil program:
        stencil_prog[0]  = 32'h600000b7;
        stencil_prog[1]  = 32'h31008293;
        stencil_prog[2]  = 32'h0002a303;
        stencil_prog[3]  = 32'h0042a383;
        stencil_prog[4]  = 32'h0082a403;
        stencil_prog[5]  = 32'h00018493;
        stencil_prog[6]  = 32'h00249513;
        stencil_prog[7]  = 32'h00a305b3;
        stencil_prog[8]  = 32'h0005a603;
        stencil_prog[9]  = 32'h0045a683;
        stencil_prog[10] = 32'h0085a703;
        stencil_prog[11] = 32'h00169693;
        stencil_prog[12] = 32'h00d607b3;
        stencil_prog[13] = 32'h00e787b3;
        stencil_prog[14] = 32'h00a38833;
        stencil_prog[15] = 32'h00f82023;
        stencil_prog[16] = 32'h01048493;
        stencil_prog[17] = 32'hfc84cae3;
        stencil_prog[18] = 32'h0000302b;

        // 26-instruction 16-thread 64-Element Nested-Loop 4-Round XORShift32/Hash program:
        xorshift_prog[0]  = 32'h600000b7;
        xorshift_prog[1]  = 32'h32008293;
        xorshift_prog[2]  = 32'h0002a303;
        xorshift_prog[3]  = 32'h0042a383;
        xorshift_prog[4]  = 32'h0082a403;
        xorshift_prog[5]  = 32'h00c2a483;
        xorshift_prog[6]  = 32'h00018513;
        xorshift_prog[7]  = 32'h00251593;
        xorshift_prog[8]  = 32'h00b30633;
        xorshift_prog[9]  = 32'h00062683;
        xorshift_prog[10] = 32'h00000713;
        xorshift_prog[11] = 32'h00d69793;
        xorshift_prog[12] = 32'h00f6c6b3;
        xorshift_prog[13] = 32'h0116d793;
        xorshift_prog[14] = 32'h00f6c6b3;
        xorshift_prog[15] = 32'h00569793;
        xorshift_prog[16] = 32'h00f6c6b3;
        xorshift_prog[17] = 32'h009686b3;
        xorshift_prog[18] = 32'h00170713;
        xorshift_prog[19] = 32'hfe8740e3;
        xorshift_prog[20] = 32'h00b38833;
        xorshift_prog[21] = 32'h00d82023;
        xorshift_prog[22] = 32'h01050513;
        xorshift_prog[23] = 32'h04000893;
        xorshift_prog[24] = 32'hfb154ee3;
        xorshift_prog[25] = 32'h0000302b;

        // 14-instruction 16-thread RV32M (MUL, DIVU, REMU) + SW.COND program:
        rv32im_prog[0]  = 32'h600000b7; // LUI  x1, 0x60000
        rv32im_prog[1]  = 32'h00718213; // ADDI x4, x3, 7
        rv32im_prog[2]  = 32'h01d00293; // ADDI x5, x0, 29
        rv32im_prog[3]  = 32'h02520333; // MUL  x6, x4, x5
        rv32im_prog[4]  = 32'h00500393; // ADDI x7, x0, 5
        rv32im_prog[5]  = 32'h02735433; // DIVU x8, x6, x7
        rv32im_prog[6]  = 32'h027374b3; // REMU x9, x6, x7
        rv32im_prog[7]  = 32'h00940533; // ADD  x10, x8, x9
        rv32im_prog[8]  = 32'h0011f593; // ANDI x11, x3, 1
        rv32im_prog[9]  = 32'h00219613; // SLLI x12, x3, 2
        rv32im_prog[10] = 32'h00c08633; // ADD  x12, x1, x12
        rv32im_prog[11] = 32'h02c586b3; // MUL  x13, x11, x12
        rv32im_prog[12] = 32'h00a6a02b; // SW.COND x10, 0(x13)
        rv32im_prog[13] = 32'h0000302b; // HALT

        repeat (10) @(negedge clk);
        rstn = 1'b1;
        wait (ticks > 0);

        // Verify discovery registers
        read_csr(32'h000, 2'b00); if (value !== 32'h4D435301) $fatal(1, "ID mismatch: %h", value);
        read_csr(32'h004, 2'b00); if (value !== 32'h00010004) $fatal(1, "VERSION mismatch: %h", value);
        read_csr(32'h008, 2'b00); if (value !== 32'h0004000F) $fatal(1, "CAPS mismatch: %h", value);
        read_csr(32'h100, 2'b00); if (value !== 32'h4C445231) $fatal(1, "Loader ID mismatch: %h", value);

        // ====================================================================
        // TEST 1: 16-Thread Parallel Sentinel Store across all 4 CUs
        // ====================================================================
        write_csr(32'h11c, 32'd0, 2'b00); // Loader BEGIN
        for (i = 0; i < 6; i = i + 1) begin
            write_csr(32'h110, i * 4, 2'b00);
            write_csr(32'h114, sentinel_prog[i], 2'b00);
            write_csr(32'h11c, 32'd1, 2'b00); // Loader WRITE
        end
        write_csr(32'h110, 32'd0, 2'b00);
        write_csr(32'h118, 32'd6, 2'b00);
        write_csr(32'h11c, 32'd2, 2'b00); // Loader COMMIT

        // Seed x3 (gp) for all 4 CUs x 4 lanes = 16 threads via manual CSR writes
        for (cu = 0; cu < 4; cu = cu + 1) begin
            write_csr(32'h040, cu, 2'b00);     // CFG_CU
            write_csr(32'h048, 32'd3, 2'b00);  // CFG_REG = x3 (gp)
            for (lane = 0; lane < 4; lane = lane + 1) begin
                write_csr(32'h044, lane, 2'b00);             // CFG_LANE
                write_csr(32'h04c, cu * 4 + lane, 2'b00);    // CFG_DATA (executes config tick)
            end
        end

        // Configure and launch all 4 CUs (WORK = 15 -> all 4 CUs, all 4 lanes active)
        write_csr(32'h010, 32'd1, 2'b00);  // ENABLE = 1
        write_csr(32'h024, 32'd0, 2'b00);  // PC_LO = 0
        write_csr(32'h028, 32'd0, 2'b00);  // PC_HI = 0
        write_csr(32'h02c, 32'd15, 2'b00); // WORK = 15
        write_csr(32'h01c, 32'd15, 2'b00); // IRQ_MASK = 15
        write_csr(32'h014, (32'd1 << 16) | 32'd1, 2'b00); // COMMAND = START (seq 1)

        // Wait for all 4 CUs to halt and assert DONE IRQ
        wait (irq && cu_done == 4'hF);
        read_csr(32'h00c, 2'b00);
        if (value[0] !== 1'b0 || value[1] !== 1'b1 || value[11:8] !== 4'hF || value[15:12] !== 4'h0)
            $fatal(1, "Test 1 final STATUS mismatch: %h", value);

        // Verify per-CU retired instruction counts (6 each) and total SNAPSHOT (24)
        for (cu = 0; cu < 4; cu = cu + 1) begin
            read_csr(32'h070 + cu * 4, 2'b00);
            if (value !== 32'd6)
                $fatal(1, "Test 1 CU%0d retired=%0d expected 6 (status=%h)", cu, value, status[cu*128 +: 128]);
            if (cu_store_counts[cu] !== 4)
                $fatal(1, "Test 1 CU%0d stores=%0d expected 4", cu, cu_store_counts[cu]);
        end
        write_csr(32'h014, (32'd2 << 16) | 32'd6, 2'b00); // COMMAND = SNAPSHOT (seq 2)
        read_csr(32'h030, 2'b00);
        if (value !== 32'd24) $fatal(1, "Test 1 SNAP_LO=%0d expected 24", value);
        read_csr(32'h038, 2'b00);
        if (value !== 32'd2) $fatal(1, "Test 1 SNAP_SEQ=%0d expected 2", value);

        // Verify all 16 thread stores in DDR
        for (tid = 0; tid < 16; tid = tid + 1) begin
            if (ddr_mem[tid] !== (32'h500 + tid))
                $fatal(1, "Test 1 DDR[%0d]=%h expected %h", tid, ddr_mem[tid], 32'h500 + tid);
        end
        write_csr(32'h020, 32'hF, 2'b00); // Clear IRQ_PENDING
        $display("TEST1_16THREAD_SENTINEL_PASS: cycles=%0d ticks=%0d fetches=%0d stores=%0d total_retired=24",
                 cycles, ticks, fetches, b_count);

        // ====================================================================
        // TEST 2: 16-Thread Real Compiled CUDA vector_add Kernel across 4 CUs
        // ====================================================================
        write_csr(32'h014, (32'd3 << 16) | 32'd5, 2'b00); // COMMAND = SOFTRESET (seq 3)
        read_csr(32'h00c, 2'b00);
        if (value !== 32'd0) $fatal(1, "STATUS not cleared after SOFTRESET: %h", value);

        // Initialize DDR parameter block at 0x60000300 and 16-element vectors A, B, C
        //   0x60000300: A_ptr = 0x60000400
        //   0x60000304: B_ptr = 0x60000500
        //   0x60000308: C_ptr = 0x60000600
        //   0x6000030c: n     = 16
        ddr_mem[32'h300 >> 2] = 32'h60000400;
        ddr_mem[32'h304 >> 2] = 32'h60000500;
        ddr_mem[32'h308 >> 2] = 32'h60000600;
        ddr_mem[32'h30c >> 2] = 32'd16;
        for (tid = 0; tid < 16; tid = tid + 1) begin
            ddr_mem[(32'h400 >> 2) + tid] = 32'd1000 + tid * 3;
            ddr_mem[(32'h500 >> 2) + tid] = 32'd2000 + tid * 7;
            ddr_mem[(32'h600 >> 2) + tid] = 32'hdeadbeef;
        end

        // Load 24-word compiled CUDA vector_add kernel into shared program store
        write_csr(32'h11c, 32'd0, 2'b00); // Loader BEGIN
        for (i = 0; i < CUDA_WORDS; i = i + 1) begin
            write_csr(32'h110, i * 4, 2'b00);
            write_csr(32'h114, cuda_rom[i], 2'b00);
            write_csr(32'h11c, 32'd1, 2'b00); // Loader WRITE
        end
        write_csr(32'h110, 32'd0, 2'b00);
        write_csr(32'h118, CUDA_WORDS, 2'b00);
        write_csr(32'h11c, 32'd2, 2'b00); // Loader COMMIT

        // Seed x3 (gp) = 0..15 across all 4 CUs x 4 lanes in one CSR write via CFG_AUTOSEED
        write_csr(32'h050, 32'd0, 2'b00);

        // Launch all 4 CUs (16 threads in parallel)
        write_csr(32'h010, 32'd1, 2'b00);  // ENABLE = 1
        write_csr(32'h024, 32'd0, 2'b00);  // PC_LO = 0
        write_csr(32'h028, 32'd0, 2'b00);  // PC_HI = 0
        write_csr(32'h02c, 32'h000FFFFF, 2'b00); // Explicit cu_mask=0xF, lane_masks=0xFFFF
        write_csr(32'h01c, 32'd15, 2'b00); // IRQ_MASK = 15
        write_csr(32'h014, (32'd4 << 16) | 32'd1, 2'b00); // COMMAND = START (seq 4)

        // Wait for all 4 CUs to finish 16-element vector_add
        wait (irq && cu_done == 4'hF);
        read_csr(32'h00c, 2'b00);
        if (value[0] !== 1'b0 || value[1] !== 1'b1 || value[11:8] !== 4'hF || value[15:12] !== 4'h0)
            $fatal(1, "Test 2 final STATUS mismatch: %h", value);

        for (cu = 0; cu < 4; cu = cu + 1) begin
            read_csr(32'h070 + cu * 4, 2'b00);
            if (value !== CUDA_WORDS)
                $fatal(1, "Test 2 CU%0d retired=%0d expected %0d", cu, value, CUDA_WORDS);
        end
        write_csr(32'h014, (32'd5 << 16) | 32'd6, 2'b00); // COMMAND = SNAPSHOT (seq 5)
        read_csr(32'h030, 2'b00);
        if (value !== CUDA_WORDS * 4)
            $fatal(1, "Test 2 SNAP_LO=%0d expected %0d", value, CUDA_WORDS * 4);

        // Verify all 16 output elements C[0..15] = A[0..15] + B[0..15]
        for (tid = 0; tid < 16; tid = tid + 1) begin
            if (ddr_mem[(32'h600 >> 2) + tid] !== (32'd3000 + tid * 10))
                $fatal(1, "Test 2 C[%0d]=%0d expected %0d",
                       tid, ddr_mem[(32'h600 >> 2) + tid], 32'd3000 + tid * 10);
        end
        write_csr(32'h020, 32'hF, 2'b00); // Clear IRQ_PENDING
        $display("TEST2_16THREAD_CUDA_VECADD_PASS: cycles=%0d ticks=%0d fetches=%0d requests=%0d total_retired=%0d",
                 cycles, ticks, fetches, requests, CUDA_WORDS * 4);

        // ====================================================================
        // TEST 3: 16-Thread 64-Element Grid-Stride 1D 3-Tap Stencil across 4 CUs
        // ====================================================================
        write_csr(32'h014, (32'd6 << 16) | 32'd5, 2'b00); // COMMAND = SOFTRESET (seq 6)
        read_csr(32'h00c, 2'b00);
        if (value !== 32'd0) $fatal(1, "Test 3 STATUS not cleared after SOFTRESET: %h", value);

        // Initialize DDR parameter block at 0x60000310, IN[0..65] at 0x60000700, OUT[0..63] at 0x60000900
        ddr_mem[32'h310 >> 2] = 32'h60000700;
        ddr_mem[32'h314 >> 2] = 32'h60000900;
        ddr_mem[32'h318 >> 2] = 32'd64;
        for (elem = 0; elem < 66; elem = elem + 1) begin
            ddr_mem[(32'h700 >> 2) + elem] = 32'd100 + elem * 5 + (elem & 3);
        end
        for (elem = 0; elem < 64; elem = elem + 1) begin
            ddr_mem[(32'h900 >> 2) + elem] = 32'hcafe0000 | elem;
        end

        // Load 19-word Grid-Stride 1D 3-Tap Stencil kernel
        write_csr(32'h11c, 32'd0, 2'b00); // Loader BEGIN
        for (i = 0; i < 19; i = i + 1) begin
            write_csr(32'h110, i * 4, 2'b00);
            write_csr(32'h114, stencil_prog[i], 2'b00);
            write_csr(32'h11c, 32'd1, 2'b00); // Loader WRITE
        end
        write_csr(32'h110, 32'd0, 2'b00);
        write_csr(32'h118, 32'd19, 2'b00);
        write_csr(32'h11c, 32'd2, 2'b00); // Loader COMMIT

        write_csr(32'h050, 32'd0, 2'b00); // CFG_AUTOSEED base=0
        write_csr(32'h010, 32'd1, 2'b00);
        write_csr(32'h024, 32'd0, 2'b00);
        write_csr(32'h028, 32'd0, 2'b00);
        write_csr(32'h02c, 32'h000FFFFF, 2'b00);
        write_csr(32'h01c, 32'd15, 2'b00);
        write_csr(32'h014, (32'd7 << 16) | 32'd1, 2'b00); // COMMAND = START (seq 7)

        wait (irq && cu_done == 4'hF);
        read_csr(32'h00c, 2'b00);
        if (value[0] !== 1'b0 || value[1] !== 1'b1 || value[11:8] !== 4'hF || value[15:12] !== 4'h0)
            $fatal(1, "Test 3 final STATUS mismatch: %h", value);

        for (cu = 0; cu < 4; cu = cu + 1) begin
            read_csr(32'h070 + cu * 4, 2'b00);
            if (value !== 32'd55)
                $fatal(1, "Test 3 CU%0d retired=%0d expected 55", cu, value);
        end
        write_csr(32'h014, (32'd8 << 16) | 32'd6, 2'b00); // COMMAND = SNAPSHOT (seq 8)
        read_csr(32'h030, 2'b00);
        if (value !== 32'd220)
            $fatal(1, "Test 3 SNAP_LO=%0d expected 220", value);

        for (elem = 0; elem < 64; elem = elem + 1) begin
            exp_val = (32'd100 + elem * 5 + (elem & 3)) +
                      2 * (32'd100 + (elem + 1) * 5 + ((elem + 1) & 3)) +
                      (32'd100 + (elem + 2) * 5 + ((elem + 2) & 3));
            if (ddr_mem[(32'h900 >> 2) + elem] !== exp_val)
                $fatal(1, "Test 3 OUT[%0d]=%0d expected %0d",
                       elem, ddr_mem[(32'h900 >> 2) + elem], exp_val);
        end
        write_csr(32'h020, 32'hF, 2'b00);
        $display("TEST3_64ELEM_STENCIL_3TAP_PASS: cycles=%0d ticks=%0d fetches=%0d requests=%0d total_retired=220",
                 cycles, ticks, fetches, requests);

        // ====================================================================
        // TEST 4: 16-Thread 64-Element Nested-Loop 4-Round XORShift32/Hash across 4 CUs
        // ====================================================================
        write_csr(32'h014, (32'd9 << 16) | 32'd5, 2'b00); // COMMAND = SOFTRESET (seq 9)
        read_csr(32'h00c, 2'b00);
        if (value !== 32'd0) $fatal(1, "Test 4 STATUS not cleared after SOFTRESET: %h", value);

        // Initialize DDR parameter block at 0x60000320, IN[0..63] at 0x60000B00, OUT[0..63] at 0x60000D00
        ddr_mem[32'h320 >> 2] = 32'h60000B00;
        ddr_mem[32'h324 >> 2] = 32'h60000D00;
        ddr_mem[32'h328 >> 2] = 32'd4;
        ddr_mem[32'h32c >> 2] = 32'h9e3779b9;
        for (elem = 0; elem < 64; elem = elem + 1) begin
            ddr_mem[(32'hB00 >> 2) + elem] = 32'h13572468 + elem * 32'h00010001;
            ddr_mem[(32'hD00 >> 2) + elem] = 32'hbeef0000 | elem;
        end

        // Load 26-word Nested-Loop XORShift32/Hash kernel
        write_csr(32'h11c, 32'd0, 2'b00); // Loader BEGIN
        for (i = 0; i < 26; i = i + 1) begin
            write_csr(32'h110, i * 4, 2'b00);
            write_csr(32'h114, xorshift_prog[i], 2'b00);
            write_csr(32'h11c, 32'd1, 2'b00); // Loader WRITE
        end
        write_csr(32'h110, 32'd0, 2'b00);
        write_csr(32'h118, 32'd26, 2'b00);
        write_csr(32'h11c, 32'd2, 2'b00); // Loader COMMIT

        write_csr(32'h050, 32'd0, 2'b00); // CFG_AUTOSEED base=0
        write_csr(32'h010, 32'd1, 2'b00);
        write_csr(32'h024, 32'd0, 2'b00);
        write_csr(32'h028, 32'd0, 2'b00);
        write_csr(32'h02c, 32'h000FFFFF, 2'b00);
        write_csr(32'h01c, 32'd15, 2'b00);
        write_csr(32'h014, (32'd10 << 16) | 32'd1, 2'b00); // COMMAND = START (seq 10)

        wait (irq && cu_done == 4'hF);
        read_csr(32'h00c, 2'b00);
        if (value[0] !== 1'b0 || value[1] !== 1'b1 || value[11:8] !== 4'hF || value[15:12] !== 4'h0)
            $fatal(1, "Test 4 final STATUS mismatch: %h", value);

        for (cu = 0; cu < 4; cu = cu + 1) begin
            read_csr(32'h070 + cu * 4, 2'b00);
            if (value !== 32'd188)
                $fatal(1, "Test 4 CU%0d retired=%0d expected 188", cu, value);
        end
        write_csr(32'h014, (32'd11 << 16) | 32'd6, 2'b00); // COMMAND = SNAPSHOT (seq 11)
        read_csr(32'h030, 2'b00);
        if (value !== 32'd752)
            $fatal(1, "Test 4 SNAP_LO=%0d expected 752", value);

        for (elem = 0; elem < 64; elem = elem + 1) begin
            hash_val = 32'h13572468 + elem * 32'h00010001;
            for (round_idx = 0; round_idx < 4; round_idx = round_idx + 1) begin
                hash_val = hash_val ^ (hash_val << 13);
                hash_val = hash_val ^ (hash_val >> 17);
                hash_val = hash_val ^ (hash_val << 5);
                hash_val = hash_val + 32'h9e3779b9;
            end
            if (ddr_mem[(32'hD00 >> 2) + elem] !== hash_val)
                $fatal(1, "Test 4 OUT[%0d]=%h expected %h",
                       elem, ddr_mem[(32'hD00 >> 2) + elem], hash_val);
        end
        write_csr(32'h020, 32'hF, 2'b00);
        $display("TEST4_64ELEM_XORSHIFT32_HASH_PASS: cycles=%0d ticks=%0d fetches=%0d requests=%0d total_retired=752",
                 cycles, ticks, fetches, requests);

        // ====================================================================
        // TEST 5: 16-Thread RV32M (MUL, DIVU, REMU) + SW.COND across 4 CUs
        // ====================================================================
        write_csr(32'h014, (32'd12 << 16) | 32'd5, 2'b00); // COMMAND = SOFTRESET (seq 12)
        read_csr(32'h00c, 2'b00);
        if (value !== 32'd0) $fatal(1, "Test 5 STATUS not cleared after SOFTRESET: %h", value);

        for (tid = 0; tid < 16; tid = tid + 1) begin
            ddr_mem[tid] = 32'h77770000 | tid;
        end

        // Load 14-word RV32M + SW.COND program
        write_csr(32'h11c, 32'd0, 2'b00); // Loader BEGIN
        for (i = 0; i < 14; i = i + 1) begin
            write_csr(32'h110, i * 4, 2'b00);
            write_csr(32'h114, rv32im_prog[i], 2'b00);
            write_csr(32'h11c, 32'd1, 2'b00); // Loader WRITE
        end
        write_csr(32'h110, 32'd0, 2'b00);
        write_csr(32'h118, 32'd14, 2'b00);
        write_csr(32'h11c, 32'd2, 2'b00); // Loader COMMIT

        write_csr(32'h050, 32'd0, 2'b00); // CFG_AUTOSEED base=0
        write_csr(32'h010, 32'd1, 2'b00);
        write_csr(32'h024, 32'd0, 2'b00);
        write_csr(32'h028, 32'd0, 2'b00);
        write_csr(32'h02c, 32'h000FFFFF, 2'b00);
        write_csr(32'h01c, 32'd15, 2'b00);
        write_csr(32'h014, (32'd13 << 16) | 32'd1, 2'b00); // COMMAND = START (seq 13)

        wait (irq && cu_done == 4'hF);
        read_csr(32'h00c, 2'b00);
        if (value[0] !== 1'b0 || value[1] !== 1'b1 || value[11:8] !== 4'hF || value[15:12] !== 4'h0)
            $fatal(1, "Test 5 final STATUS mismatch: %h", value);

        for (cu = 0; cu < 4; cu = cu + 1) begin
            read_csr(32'h070 + cu * 4, 2'b00);
            if (value !== 32'd14)
                $fatal(1, "Test 5 CU%0d retired=%0d expected 14", cu, value);
        end
        write_csr(32'h014, (32'd14 << 16) | 32'd6, 2'b00); // COMMAND = SNAPSHOT (seq 14)
        read_csr(32'h030, 2'b00);
        if (value !== 32'd56)
            $fatal(1, "Test 5 SNAP_LO=%0d expected 56", value);

        for (tid = 0; tid < 16; tid = tid + 1) begin
            exp_val = (tid & 1) ? (((tid + 7) * 29) / 5 + ((tid + 7) * 29) % 5) : (32'h77770000 | tid);
            if (ddr_mem[tid] !== exp_val)
                $fatal(1, "Test 5 DDR[%0d]=%h expected %h", tid, ddr_mem[tid], exp_val);
        end
        write_csr(32'h020, 32'hF, 2'b00);
        $display("TEST5_16THREAD_RV32IM_SWCOND_PASS: cycles=%0d ticks=%0d fetches=%0d requests=%0d total_retired=56",
                 cycles, ticks, fetches, requests);

        test_pass = 1'b1;
        begin
            integer fd;
            fd = $fopen("modular_multi_core.PASS", "w");
            if (fd == 0) $fatal(1, "cannot write PASS marker");
            $fdisplay(fd, "MODULAR_MULTI_CORE_PASS");
            $fclose(fd);
        end
        $display("MODULAR_MULTI_CORE_PASS: cycles=%0d ticks=%0d fetches=%0d instructions=%0d requests=%0d responses=%0d AR=%0d R=%0d AW=%0d W=%0d B=%0d",
                 cycles, ticks, fetches, instructions, requests, responses,
                 ar_count, r_count, aw_count, w_count, b_count);
        $finish;
    end
endmodule
`default_nettype wire
