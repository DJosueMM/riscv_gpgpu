`timescale 1ns/1ps
`default_nettype none
// Isolated sibling of modular_compiled_sentinel_tb: actual program-store fetch.
// Metadata defines are mandatory; direct loader commands are bench-only, not CSRs.
module modular_loaded_sentinel_tb;
    localparam integer PROGRAM_WORDS = `MODULAR_PROGRAM_WORDS;
    localparam integer FIRST_STORE_RETIRED = `MODULAR_FIRST_STORE_RETIRED;
    localparam [31:0] ENTRY = `MODULAR_ENTRY;
    reg [31:0] rom_words [0:PROGRAM_WORDS-1];
    integer rom_index;
    initial begin
        if(PROGRAM_WORDS<=0 || PROGRAM_WORDS>256 || ENTRY!==0 ||
           FIRST_STORE_RETIRED<0 || FIRST_STORE_RETIRED>=PROGRAM_WORDS)
            $fatal(1,"invalid compiled ROM metadata");
        $readmemh("modular_sentinel.hex", rom_words);
        for(rom_index=0;rom_index<PROGRAM_WORDS;rom_index=rom_index+1)
            if((^rom_words[rom_index])===1'bx)
                $fatal(1,"missing/unknown compiled ROM word %0d",rom_index);
    end
    reg clk=0; always #5 clk=~clk;
    reg rstn=0;
    reg [31:0] awaddr=0, wdata=0, araddr=0;
    reg [3:0] wstrb=15;
    reg awvalid=0, wvalid=0, bready=0, arvalid=0, rready=0;
    wire awready,wready,bvalid,arready,rvalid;
    wire [1:0] bresp,rresp;
    wire [31:0] rdata;
    wire cqvalid,cqready,cqwrite,crvalid,crready;
    wire [31:0] cqaddr,cqdata,crdata;
    wire [3:0] cqstrb;
    wire [1:0] crerror;
    wire fqvalid,fqready,ivalid,iready,ifault;
    wire [31:0] fqaddr,ins;
    wire mqvalid,mqready,mrvalid,mrready;
    wire [159:0] mq;
    wire [127:0] mr,status;
    wire irq,protocol_fault,memory_fault;
    wire [3:0] pending;
    wire [63:0] ticks;
    reg test_pass=0;
    integer cycles=0,fetches=0,instructions=0,requests=0,responses=0,launch=0;
    reg fetch_pending=0;
    reg [31:0] expected_instruction=0;
    integer instruction_stalls=0;
    reg hold_memory=1;
    // Finite retained memory: only these two aligned absolute words exist.
    reg [31:0] word0=32'hdeadbeef,word1=32'hdeadbeef;

    modular_axil_bridge bus_bridge (
        .aclk(clk),.aresetn(rstn),
        .s_axi_awaddr(awaddr),.s_axi_awprot(3'b0),.s_axi_awvalid(awvalid),.s_axi_awready(awready),
        .s_axi_wdata(wdata),.s_axi_wstrb(wstrb),.s_axi_wvalid(wvalid),.s_axi_wready(wready),
        .s_axi_bresp(bresp),.s_axi_bvalid(bvalid),.s_axi_bready(bready),
        .s_axi_araddr(araddr),.s_axi_arprot(3'b0),.s_axi_arvalid(arvalid),.s_axi_arready(arready),
        .s_axi_rdata(rdata),.s_axi_rresp(rresp),.s_axi_rvalid(rvalid),.s_axi_rready(rready),
        .backend_req_valid(cqvalid),.backend_req_ready(cqready),.backend_req_write(cqwrite),
        .backend_req_address(cqaddr),.backend_req_data(cqdata),.backend_req_strb(cqstrb),
        .backend_rsp_valid(crvalid),.backend_rsp_ready(crready),
        .backend_rsp_data(crdata),.backend_rsp_error(crerror)
    );
    modular_system_adapter dut (
        .aclk(clk),.aresetn(rstn),
        .csr_req_valid(cqvalid),.csr_req_ready(cqready),.csr_req_write(cqwrite),
        .csr_req_address(cqaddr),.csr_req_data(cqdata),.csr_req_strb(cqstrb),
        .csr_rsp_valid(crvalid),.csr_rsp_ready(crready),.csr_rsp_data(crdata),.csr_rsp_error(crerror),
        .fetch_req_valid(fqvalid),.fetch_req_ready(fqready),.fetch_req_address(fqaddr),
        .instruction_valid(ivalid),.instruction_ready(iready),.instruction(ins),.instruction_fault(ifault),
        .memory_valid(mqvalid),.memory_ready(mqready),.memory_request(mq),
        .response_valid(mrvalid),.response_ready(mrready),.response(mr),
        .irq(irq),.irq_pending(pending),.status(status),.protocol_fault(protocol_fault),.ticks(ticks)
    );

    reg load_valid=0,load_rsp_ready=0;
    reg [1:0] load_opcode=0;
    reg [31:0] load_address=0,load_data=0,load_words=0;
    wire load_ready,load_rsp_valid,image_valid;
    wire [1:0] load_rsp_error;
    wire [31:0] entry_pc,image_words;
    wire engine_busy=status[0] || dut.fetch_owned;
    integer loader_commands=0,loader_responses=0,loader_stalls=0;
    integer busy_rejections=0,missing_rejections=0,images_loaded=0;
    modular_program_store #(.WORDS(256),.BASE_PC(32'd0)) program_store (
        .aclk(clk),.aresetn(rstn),.engine_busy(engine_busy),
        .load_valid(load_valid),.load_ready(load_ready),.load_opcode(load_opcode),
        .load_address(load_address),.load_data(load_data),.load_words(load_words),
        .load_rsp_valid(load_rsp_valid),.load_rsp_ready(load_rsp_ready),.load_rsp_error(load_rsp_error),
        .fetch_req_valid(fqvalid),.fetch_req_ready(fqready),.fetch_req_address(fqaddr),
        .instruction_valid(ivalid),.instruction_ready(iready),.instruction(ins),.instruction_fault(ifault),
        .image_valid(image_valid),.entry_pc(entry_pc),.image_words(image_words)
    );

    wire [0:0] ax_awid,ax_arid;
    wire [31:0] ax_awaddr,ax_wdata,ax_araddr;
    wire [7:0] ax_awlen,ax_arlen;
    wire [2:0] ax_awsize,ax_awprot,ax_arsize,ax_arprot;
    wire [1:0] ax_awburst,ax_arburst;
    wire ax_awlock,ax_arlock;
    wire [3:0] ax_awcache,ax_awqos,ax_wstrb,ax_arcache,ax_arqos;
    wire ax_awvalid,ax_awready,ax_wlast,ax_wvalid,ax_wready,ax_bready;
    wire ax_arvalid,ax_arready,ax_rready;
    reg ax_bvalid=0,ax_rvalid=0;
    reg [31:0] ax_rdata=0;
    modular_axi_memory #(.BASE_ADDR(64'h1000),.LIMIT_ADDR(64'h1007)) memory_adapter (
        .aclk(clk),.aresetn(rstn),
        .memory_valid(mqvalid),.memory_ready(mqready),.memory_request(mq),
        .response_valid(mrvalid),.response_ready(mrready),.response(mr),.protocol_fault(memory_fault),
        .m_axi_awid(ax_awid),.m_axi_awaddr(ax_awaddr),.m_axi_awlen(ax_awlen),
        .m_axi_awsize(ax_awsize),.m_axi_awburst(ax_awburst),.m_axi_awlock(ax_awlock),
        .m_axi_awcache(ax_awcache),.m_axi_awprot(ax_awprot),.m_axi_awqos(ax_awqos),
        .m_axi_awvalid(ax_awvalid),.m_axi_awready(ax_awready),
        .m_axi_wdata(ax_wdata),.m_axi_wstrb(ax_wstrb),.m_axi_wlast(ax_wlast),
        .m_axi_wvalid(ax_wvalid),.m_axi_wready(ax_wready),
        .m_axi_bid(1'b0),.m_axi_bresp(2'b00),.m_axi_bvalid(ax_bvalid),.m_axi_bready(ax_bready),
        .m_axi_arid(ax_arid),.m_axi_araddr(ax_araddr),.m_axi_arlen(ax_arlen),
        .m_axi_arsize(ax_arsize),.m_axi_arburst(ax_arburst),.m_axi_arlock(ax_arlock),
        .m_axi_arcache(ax_arcache),.m_axi_arprot(ax_arprot),.m_axi_arqos(ax_arqos),
        .m_axi_arvalid(ax_arvalid),.m_axi_arready(ax_arready),
        .m_axi_rid(1'b0),.m_axi_rdata(ax_rdata),.m_axi_rresp(2'b00),
        .m_axi_rlast(1'b1),.m_axi_rvalid(ax_rvalid),.m_axi_rready(ax_rready)
    );

    integer aw_count=0,w_count=0,b_count=0,ar_count=0,r_count=0,commits=0;
    integer aw_wait=0,w_wait=0,ar_wait=0,b_delay=0,r_delay=0;
    integer aw_first=0,w_first=0,aw_stalls=0,w_stalls=0,ar_stalls=0;
    reg aw_have=0,w_have=0,write_committed=0,read_pending=0;
    reg [31:0] saved_aw=0,saved_w=0;
    reg [3:0] saved_strb=0;
    // Alternating unequal delays guarantee both AW-before-W and W-before-AW.
    // hold_memory does NOT gate request/AW/W acceptance or the actual write.
    assign ax_awready=rstn && !aw_have && !write_committed && aw_wait>=(b_count%2 ? 8:2);
    assign ax_wready=rstn && !w_have && !write_committed && w_wait>=(b_count%2 ? 2:8);
    assign ax_arready=rstn && !read_pending && ar_wait>=7;

    // The responder captures AW and W independently, then updates retained
    // memory on a later edge using ONLY captured payloads. B follows the write.
    always @(posedge clk) if(rstn) begin
        if(ax_awvalid && !ax_awready) begin aw_wait<=aw_wait+1; aw_stalls<=aw_stalls+1; end
        if(ax_wvalid && !ax_wready) begin w_wait<=w_wait+1; w_stalls<=w_stalls+1; end
        if(ax_arvalid && !ax_arready) begin ar_wait<=ar_wait+1; ar_stalls<=ar_stalls+1; end
        if(ax_awvalid && ax_awready) begin
            if({ax_awid,ax_awlen,ax_awsize,ax_awburst,ax_awlock,ax_awcache,ax_awprot,ax_awqos}
               !== {1'b0,8'b0,3'd2,2'b01,1'b0,4'b0,3'b0,4'b0} ||
               ax_awaddr !== (aw_count%8<4 ? 32'h1000:32'h1004))
                $fatal(1,"bad AXI AW address/attributes");
            if(!w_have) aw_first<=aw_first+1;
            saved_aw<=ax_awaddr; aw_have<=1; aw_count<=aw_count+1;
        end
        if(ax_wvalid && ax_wready) begin
            if(ax_wdata!==32'h1123 || ax_wstrb!==15 || ax_wlast!==1)
                $fatal(1,"bad AXI W payload");
            if(!aw_have) w_first<=w_first+1;
            saved_w<=ax_wdata; saved_strb<=ax_wstrb; w_have<=1; w_count<=w_count+1;
        end
        if(aw_have && w_have && !write_committed) begin
            if(saved_strb!==15) $fatal(1,"incomplete captured write strobes");
            if(saved_aw==32'h1000) word0<=saved_w;
            else if(saved_aw==32'h1004) word1<=saved_w;
            else $fatal(1,"write outside finite memory");
            write_committed<=1; commits<=commits+1; b_delay<=37;
        end
        if(write_committed && !ax_bvalid) begin
            if(b_delay!=0) b_delay<=b_delay-1;
            else if(!hold_memory) ax_bvalid<=1;
        end
        if(ax_bvalid && (!write_committed || !aw_have || !w_have))
            $fatal(1,"B before captured/committed write");
        if(ax_bvalid && ax_bready) begin
            ax_bvalid<=0; aw_have<=0; w_have<=0; write_committed<=0;
            aw_wait<=0; w_wait<=0; b_count<=b_count+1;
        end
        if(ax_arvalid && ax_arready) begin
            if({ax_arid,ax_arlen,ax_arsize,ax_arburst,ax_arlock,ax_arcache,ax_arprot,ax_arqos}
               !== {1'b0,8'b0,3'd2,2'b01,1'b0,4'b0,3'b0,4'b0} || ax_araddr!==32'h1000)
                $fatal(1,"bad AXI AR address/attributes");
            ax_rdata<=word0; read_pending<=1; r_delay<=19; ar_count<=ar_count+1;
        end
        if(read_pending && !ax_rvalid) begin
            if(r_delay!=0) r_delay<=r_delay-1;
            else ax_rvalid<=1;
        end
        if(ax_rvalid && ax_rready) begin
            ax_rvalid<=0; read_pending<=0; ar_wait<=0; r_count<=r_count+1;
        end
    end

    reg transaction_pending=0;
    reg [127:0] expected_response=0;
    always @(posedge clk) if(rstn) begin
        cycles<=cycles+1;
        if(cycles>500000) $fatal(1,"loaded sentinel watchdog status=%h ticks=%d",status,ticks);
        if(protocol_fault || memory_fault) $fatal(1,"adapter protocol fault");
        if(fqvalid && fqready) begin
            if(!image_valid || image_words!==PROGRAM_WORDS || entry_pc!==ENTRY ||
               (^fqaddr)===1'bx || fqaddr[1:0]!==2'b00 || fqaddr>=PROGRAM_WORDS*4)
                $fatal(1,"program-store image/PC invalid: %h",fqaddr);
            if(fqaddr !== ENTRY+(fetches%PROGRAM_WORDS)*4 || fetch_pending)
                $fatal(1,"duplicate/out-of-order compiled fetch");
            fetches<=fetches+1; fetch_pending<=1;
            expected_instruction<=rom_words[fqaddr>>2];
        end
        if(ivalid) begin
            if(!fetch_pending || ifault!==0 || ins!==expected_instruction)
                $fatal(1,"program-store instruction/fault mismatch got=%h fault=%b expected=%h",ins,ifault,expected_instruction);
            if(!iready) instruction_stalls<=instruction_stalls+1;
        end
        if(ivalid && iready) begin fetch_pending<=0; instructions<=instructions+1; end
        if(load_valid && load_ready) loader_commands<=loader_commands+1;
        if(load_rsp_valid && load_rsp_ready) loader_responses<=loader_responses+1;
        if(load_rsp_valid && !load_rsp_ready) loader_stalls<=loader_stalls+1;
        // Observe the real internal160 handshake, not inferred AXI traffic.
        if(mqvalid && mqready) begin
            if(transaction_pending || requests!=responses) $fatal(1,"multiple internal requests outstanding");
            if(mq[31:0] !== (requests%12>=8 ? 32'h1004:32'h1000) ||
               mq[134:129] !== 6'b101111 || mq[159:135] !== 0 ||
               mq[103:96] !== 0 || mq[119:104] !== 0 ||
               mq[127:120] !== requests%4 || mq[95:80] !== launch ||
               mq[79:64] !== requests%12 ||
               mq[128] !== (requests%12<4 || requests%12>=8))
                $fatal(1,"bad internal address/tag/format index=%d packet=%h",requests,mq);
            if(mq[128] && mq[63:32]!==32'h1123) $fatal(1,"bad ALU/load/store data");
            expected_response<={32'b0,mq[127:64],mq[128] ? 32'b0:32'h1123};
            transaction_pending<=1; requests<=requests+1;
        end
        if(mrvalid) begin
            if(!transaction_pending || mr!==expected_response)
                $fatal(1,"bad tagged response got=%h expected=%h",mr,expected_response);
            if(b_count+r_count!=requests)
                $fatal(1,"internal response before external B/R ACK");
        end
        if(mrvalid && mrready) begin transaction_pending<=0; responses<=responses+1; end
        if(hold_memory && write_committed && (ax_bvalid || mrvalid))
            $fatal(1,"held store ACK escaped");
    end

    // Physical-clock stable VALID + complete payload checks on data/control outputs.
    reg mf=0,ff=0,rf=0,cf=0,af=0,wf=0,arf=0,bf=0,rrf=0,lbf=0,lrf=0,inf=0,ldf=0;
    reg [159:0] prev_m;
    reg [127:0] prev_r;
    reg [31:0] prev_f;
    reg [32:0] prev_i;
    reg [33:0] prev_c,prev_lr;
    reg [57:0] prev_aw,prev_ar;
    reg [36:0] prev_w;
    reg [1:0] prev_lb,prev_ld;
    reg [35:0] prev_rr;
    always @(posedge clk) if(rstn) begin
        if(mf && (!mqvalid || mq!==prev_m)) $fatal(1,"memory request changed under stall");
        if(ff && (!fqvalid || fqaddr!==prev_f)) $fatal(1,"fetch changed under stall");
        if(inf && (!ivalid || {ifault,ins}!==prev_i)) $fatal(1,"instruction changed under stall");
        if(ldf && (!load_rsp_valid || load_rsp_error!==prev_ld)) $fatal(1,"loader response changed under stall");
        if(rf && (!mrvalid || mr!==prev_r)) $fatal(1,"memory response changed under stall");
        if(cf && (!crvalid || {crerror,crdata}!==prev_c)) $fatal(1,"CSR response changed under stall");
        if(af && (!ax_awvalid || {ax_awid,ax_awaddr,ax_awlen,ax_awsize,ax_awburst,ax_awlock,ax_awcache,ax_awprot,ax_awqos}!==prev_aw)) $fatal(1,"AW changed under stall");
        if(wf && (!ax_wvalid || {ax_wdata,ax_wstrb,ax_wlast}!==prev_w)) $fatal(1,"W changed under stall");
        if(arf && (!ax_arvalid || {ax_arid,ax_araddr,ax_arlen,ax_arsize,ax_arburst,ax_arlock,ax_arcache,ax_arprot,ax_arqos}!==prev_ar)) $fatal(1,"AR changed under stall");
        if(bf && !ax_bvalid) $fatal(1,"B changed under stall"); // BID/BRESP tied to zero
        if(rrf && (!ax_rvalid || {1'b0,ax_rdata,2'b00,1'b1}!==prev_rr)) $fatal(1,"R changed under stall");
        if(lbf && (!bvalid || bresp!==prev_lb)) $fatal(1,"AXI-lite B changed under stall");
        if(lrf && (!rvalid || {rresp,rdata}!==prev_lr)) $fatal(1,"AXI-lite R changed under stall");
        mf<=mqvalid&&!mqready; prev_m<=mq;
        ff<=fqvalid&&!fqready; prev_f<=fqaddr;
        inf<=ivalid&&!iready; prev_i<={ifault,ins};
        ldf<=load_rsp_valid&&!load_rsp_ready; prev_ld<=load_rsp_error;
        rf<=mrvalid&&!mrready; prev_r<=mr;
        cf<=crvalid&&!crready; prev_c<={crerror,crdata};
        af<=ax_awvalid&&!ax_awready; prev_aw<={ax_awid,ax_awaddr,ax_awlen,ax_awsize,ax_awburst,ax_awlock,ax_awcache,ax_awprot,ax_awqos};
        wf<=ax_wvalid&&!ax_wready; prev_w<={ax_wdata,ax_wstrb,ax_wlast};
        arf<=ax_arvalid&&!ax_arready; prev_ar<={ax_arid,ax_araddr,ax_arlen,ax_arsize,ax_arburst,ax_arlock,ax_arcache,ax_arprot,ax_arqos};
        bf<=ax_bvalid&&!ax_bready;
        rrf<=ax_rvalid&&!ax_rready; prev_rr<={1'b0,ax_rdata,2'b00,1'b1};
        lbf<=bvalid&&!bready; prev_lb<=bresp;
        lrf<=rvalid&&!rready; prev_lr<={rresp,rdata};
    end

    task write_csr(input [31:0] address,input [31:0] data,input [1:0] error);
        begin
            @(negedge clk); awaddr=address; awvalid=1;
            do @(posedge clk); while(!awready);
            @(negedge clk); awvalid=0;
            repeat(5) @(negedge clk);
            wdata=data; wvalid=1;
            do @(posedge clk); while(!wready);
            @(negedge clk); wvalid=0;
            wait(bvalid); repeat(9) @(negedge clk);
            if(!bvalid || bresp!==error) $fatal(1,"CSR write %h response=%h expected=%h",address,bresp,error);
            bready=1; @(posedge clk); @(negedge clk); bready=0;
        end
    endtask
    reg [31:0] value;
    task read_csr(input [31:0] address,input [1:0] error);
        reg [31:0] saved;
        begin
            @(negedge clk); araddr=address; arvalid=1;
            do @(posedge clk); while(!arready);
            @(negedge clk); arvalid=0;
            wait(rvalid); saved=rdata; repeat(11) @(negedge clk);
            if(!rvalid || rresp!==error || rdata!==saved) $fatal(1,"CSR read %h response/stability",address);
            value=rdata; rready=1; @(posedge clk); @(negedge clk); rready=0;
        end
    endtask

    // Every command deliberately retains its response for nine physical clocks.
    task load_command(input [1:0] opcode,input [31:0] address,input [31:0] data,
                      input [31:0] words,input [1:0] error);
        begin
            @(negedge clk); load_opcode=opcode; load_address=address;
            load_data=data; load_words=words; load_valid=1;
            do @(posedge clk); while(!load_ready);
            @(negedge clk); load_valid=0;
            wait(load_rsp_valid);
            repeat(9) @(negedge clk);
            if(!load_rsp_valid || load_rsp_error!==error || load_ready!==0)
                $fatal(1,"loader opcode=%d response=%h expected=%h",opcode,load_rsp_error,error);
            load_rsp_ready=1; @(posedge clk); @(negedge clk); load_rsp_ready=0;
            if(load_rsp_valid || !load_ready) $fatal(1,"loader response did not drain");
        end
    endtask
    task check_image;
        integer i;
        begin
            if(image_valid!==1 || entry_pc!==ENTRY || image_words!==PROGRAM_WORDS)
                $fatal(1,"committed image metadata changed");
            for(i=0;i<PROGRAM_WORDS;i=i+1)
                if(program_store.ram[i]!==rom_words[i] || program_store.word_valid[i]!==1)
                    $fatal(1,"compiled image changed at word %0d",i);
        end
    endtask
    task load_image(input integer check_missing);
        integer i;
        begin
            if(engine_busy || dut.fetch_owned || fetch_pending || ivalid)
                $fatal(1,"reload before engine/fetch drain");
            load_command(0,0,0,0,0); // BEGIN, including after drained soft reset
            if(image_valid!==0 || entry_pc!==0 || image_words!==0)
                $fatal(1,"BEGIN did not invalidate old image");
            if(check_missing) begin
                // A nonempty requested prefix with no written words must fail.
                load_command(2,ENTRY,0,PROGRAM_WORDS,2);
                if(image_valid!==0 || entry_pc!==0 || image_words!==0)
                    $fatal(1,"missing-word COMMIT published an image");
                missing_rejections=missing_rejections+1;
            end
            for(i=0;i<PROGRAM_WORDS;i=i+1) begin
                load_command(1,i*4,rom_words[i],0,0);
                if(image_valid!==0) $fatal(1,"WRITE published an uncommitted image");
            end
            load_command(2,ENTRY,0,PROGRAM_WORDS,0);
            check_image(); images_loaded=images_loaded+1;
        end
    endtask
    task reject_busy_load(input [1:0] opcode);
        begin
            if(!status[0] || !engine_busy || !hold_memory || !write_committed)
                $fatal(1,"busy loader test outside held first-store B");
            // WRITE would corrupt the entry instruction; BEGIN would invalidate;
            // COMMIT would attempt a different count. All must be no-ops.
            load_command(opcode,ENTRY,~rom_words[ENTRY>>2],PROGRAM_WORDS+1,2);
            check_image(); busy_rejections=busy_rejections+1;
            if(!status[0] || !write_committed || ax_bvalid || mrvalid ||
               requests!==(launch-1)*12+1 || responses!==(launch-1)*12 ||
               b_count!==(launch-1)*8)
                $fatal(1,"busy loader command disturbed active transaction");
        end
    endtask

    integer n;
    initial begin
        repeat(10) @(negedge clk); rstn=1;
        wait(dut.initialized);
        if(image_valid!==0) $fatal(1,"startup image unexpectedly valid");
        read_csr(32'h10000000,2'b11); // high bus address must not alias
        write_csr(32'h10000010,1,2'b11);
        read_csr(16,0); if(value!==0) $fatal(1,"high address write aliased ENABLE");
        read_csr(8,0); if(value!==15) $fatal(1,"unsupported capabilities");
        for(n=1;n<=2;n=n+1) begin
            @(negedge clk); launch=n; hold_memory=1;
            load_image(n==2);
            write_csr(16,1,0);
            write_csr(36,entry_pc,0); write_csr(40,0,0); write_csr(44,15,0);
            write_csr(28,15,0);
            write_csr(20,(n*4-3)*65536+1,0);
            wait(requests==(n-1)*12+1 && write_committed && status[11]);
            if(word0!==32'h1123 || b_count!==(n-1)*8 || aw_count!==(n-1)*8+1 ||
               w_count!==(n-1)*8+1) $fatal(1,"held B did not follow captured committed write");
            reject_busy_load(0); reject_busy_load(1); reject_busy_load(2);
            read_csr(12,0); if(!value[0]) $fatal(1,"not busy with held store ACK");
            write_csr(20,(n*4-2)*65536+6,0);
            read_csr(56,0); if(value!==(n*4-2)) $fatal(1,"snapshot sequence under held B");
            read_csr(48,0); if(value!==FIRST_STORE_RETIRED) $fatal(1,"store retired before B ACK");
            read_csr(52,0); if(value!==0) $fatal(1,"snapshot high word");
            write_csr(20,(n*4-1)*65536+5,2);
            if(requests!==(n-1)*12+1 || responses!==(n-1)*12 || !status[0] ||
               b_count!==(n-1)*8 || !write_committed)
                $fatal(1,"busy reset/control traffic lost held transaction");
            @(negedge clk); hold_memory=0;
            wait(status[1]);
            if(status[5:2]!==0 || status[127:64]!==PROGRAM_WORDS || word1!==32'h1123 ||
               requests!==n*12 || responses!==n*12 || fetches!==n*PROGRAM_WORDS ||
               instructions!==n*PROGRAM_WORDS || ar_count!==n*4 || r_count!==n*4 ||
               aw_count!==n*8 || w_count!==n*8 || b_count!==n*8 || commits!==n*8)
                $fatal(1,"final architectural/count mismatch status=%h req=%d rsp=%d fetch=%d",status,requests,responses,fetches);
            check_image();
            read_csr(32,0); if(!value[0] || !irq) $fatal(1,"DONE IRQ missing");
            write_csr(32,15,0); if(irq || pending!==0) $fatal(1,"IRQ W1C failed");
            write_csr(20,(n*4)*65536+5,0); // preserve epoch, reset transaction counter
            if(status[0] || status[1]) $fatal(1,"drained soft reset failed");
            check_image(); // CSR soft reset must not reset the instruction store
            $display("MODULAR_LOADED_SENTINEL_LAUNCH_PASS launch=%0d epoch=%0d requests=%0d responses=%0d fetches=%0d instructions=%0d retired=%0d first_store_retired=%0d AR=%0d AW=%0d W=%0d B=%0d R=%0d busy_rejections=%0d word1=%h",n,n,requests,responses,fetches,instructions,PROGRAM_WORDS,FIRST_STORE_RETIRED,ar_count,aw_count,w_count,b_count,r_count,busy_rejections,word1);
        end
        if(dut.fetch_owned || fetch_pending || ivalid || dut.response_full || dut.memory_valid ||
           transaction_pending || aw_have || w_have || write_committed || read_pending ||
           ax_bvalid || ax_rvalid || mrvalid || !mqready || load_valid || load_rsp_valid)
            $fatal(1,"undrained endpoint at completion");
        if(aw_first!=8 || w_first!=8 || aw_stalls==0 || w_stalls==0 || ar_stalls==0 ||
              loader_stalls<9*loader_commands ||
           images_loaded!=2 || busy_rejections!=6 || missing_rejections!=1 ||
           loader_commands!=2*(PROGRAM_WORDS+2)+7 || loader_responses!=loader_commands)
            $fatal(1,"AXI/loader/fetch coverage missing AWfirst=%0d Wfirst=%0d stalls=%0d/%0d/%0d instruction_stalls=%0d loader_stalls=%0d commands=%0d responses=%0d images=%0d busy_rejections=%0d missing_rejections=%0d",aw_first,w_first,aw_stalls,w_stalls,ar_stalls,instruction_stalls,loader_stalls,loader_commands,loader_responses,images_loaded,busy_rejections,missing_rejections);
        test_pass=1;
        begin integer fd; fd=$fopen("modular_loaded_sentinel.PASS","w");
            if(fd==0) $fatal(1,"cannot write PASS marker");
            $fdisplay(fd,"MODULAR_LOADED_SENTINEL_PASS"); $fclose(fd); end
        $display("MODULAR_LOADED_SENTINEL_PASS cycles=%0d ticks=%0d requests=%0d responses=%0d fetches=%0d instructions=%0d retired_per_launch=%0d first_store_retired=%0d AR=%0d AW=%0d W=%0d B=%0d R=%0d commits=%0d AWfirst=%0d Wfirst=%0d AWstalls=%0d Wstalls=%0d ARstalls=%0d loader_commands=%0d loader_responses=%0d loader_stalls=%0d instruction_stalls=%0d images_loaded=%0d busy_rejections=%0d missing_rejections=%0d word1=%h",
                 cycles,ticks,requests,responses,fetches,instructions,PROGRAM_WORDS,FIRST_STORE_RETIRED,ar_count,aw_count,w_count,b_count,r_count,commits,aw_first,w_first,aw_stalls,w_stalls,ar_stalls,loader_commands,loader_responses,loader_stalls,instruction_stalls,images_loaded,busy_rejections,missing_rejections,word1);
        $finish;
    end
endmodule
`default_nettype wire