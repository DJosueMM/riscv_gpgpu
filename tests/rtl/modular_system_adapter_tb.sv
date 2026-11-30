`timescale 1ns/1ps
module modular_system_adapter_tb;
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
    wire fqvalid, fqready, ivalid, iready, ifault;
    wire [31:0] fqaddr, ins;
    wire mqvalid,mqready,mrvalid,mrready;
    wire [159:0] mq;
    wire [127:0] mr, status;
    wire irq, protocol_fault;
    wire [3:0] pending;
    wire [63:0] ticks;
    reg test_pass=0;
    integer cycles=0, fetches=0, requests=0, responses=0;
    integer fetch_delay=0, mem_delay=0;
    reg fetch_busy=0, mem_busy=0, ins_valid=0, rsp_valid=0;
    reg [31:0] ins_data=0;
    reg [127:0] rsp_data=0;
    reg hold_memory=1;
    reg [31:0] word0=32'hdeadbeef,word1=32'hdeadbeef;
    integer launch=0;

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
    assign fqready = rstn && !fetch_busy && cycles%7==0;
    assign ivalid=ins_valid;
    assign ins=ins_data;
    assign ifault=0;
    assign mqready=rstn && !mem_busy && cycles%11==0;
    assign mrvalid=rsp_valid;
    assign mr=rsp_data;

    function [31:0] rom(input [31:0] pc);
        case(pc)
            0: rom=32'h000010b7; // LUI x1,1
            4: rom=32'h12308113; // ADDI x2,x1,0x123
            8: rom=32'h0020a023; // SW x2,0(x1)
            12: rom=32'h0000a183; // LW x3,0(x1)
            16: rom=32'h0030a223; // SW x3,4(x1)
            20: rom=32'h0000302b; // custom HALT
            default: rom=0;
        endcase
    endfunction

    always @(posedge clk) if (rstn) begin
        cycles <= cycles+1;
        if(cycles>500000) $fatal(1,"system watchdog status=%h ticks=%d",status,ticks);
        if(protocol_fault) $fatal(1,"generated HLS output protocol fault seen=%h",dut.seen);
        if(fqvalid && fqready) begin
            if(fqaddr !== (fetches%6)*4) $fatal(1,"duplicate/out-of-order fetch %h index=%d",fqaddr,fetches);
            fetches<=fetches+1; fetch_busy<=1;
            ins_data<=rom(fqaddr); fetch_delay<=13;
        end
        if(fetch_busy && !ins_valid) begin
            if(fetch_delay==0) ins_valid<=1;
            else fetch_delay<=fetch_delay-1;
        end
        if(ins_valid && iready) begin ins_valid<=0; fetch_busy<=0; end
        if(mqvalid && mqready) begin
            if(mq[31:0] !== (requests%12>=8 ? 32'h1004:32'h1000) ||
               mq[134:129] !== 6'b101111 || mq[159:135] !== 0 ||
               mq[103:96] !== 0 || mq[119:104] !== 0 ||
               mq[127:120] !== requests%4 || mq[95:80] !== launch ||
               mq[79:64] !== requests%12)
                $fatal(1,"bad memory address/tag/format index=%d packet=%h",requests,mq);
            if(mq[128] !== (requests%12<4 || requests%12>=8)) $fatal(1,"wrong load/store");
            if(mq[128]) begin
                if(mq[63:32] !== 32'h1123) $fatal(1,"bad ALU/load/store data %h",mq);
                if(mq[31:0]==32'h1000) word0<=mq[63:32];
                else word1<=mq[63:32];
            end
            rsp_data <= {28'b0,4'b0,mq[127:120],mq[119:104],mq[103:96],
                         mq[95:80],mq[79:64],mq[128] ? 32'b0:word0};
            requests<=requests+1; mem_busy<=1; mem_delay<=37;
        end
        if(mem_busy && !rsp_valid && !hold_memory) begin
            if(mem_delay==0) rsp_valid<=1;
            else mem_delay<=mem_delay-1;
        end
        if(rsp_valid && mrready) begin
            rsp_valid<=0; mem_busy<=0; responses<=responses+1;
        end
    end

    // Continuous physical-clock ready/valid stability assertions.
    reg mf=0,ff=0,rf=0,cf=0;
    reg [159:0] prev_m;
    reg [31:0] prev_f;
    reg [127:0] prev_r;
    reg [33:0] prev_c;
    always @(posedge clk) if(rstn) begin
        if(mf && (!mqvalid || mq!==prev_m)) $fatal(1,"memory request changed under stall");
        if(ff && (!fqvalid || fqaddr!==prev_f)) $fatal(1,"fetch changed under stall");
        if(rf && (!mrvalid || mr!==prev_r)) $fatal(1,"memory response changed under stall");
        if(cf && (!crvalid || {crerror,crdata}!==prev_c)) $fatal(1,"CSR response changed under stall");
        mf<=mqvalid&&!mqready; prev_m<=mq;
        ff<=fqvalid&&!fqready; prev_f<=fqaddr;
        rf<=mrvalid&&!mrready; prev_r<=mr;
        cf<=crvalid&&!crready; prev_c<={crerror,crdata};
    end

    task write_csr(input [31:0] address,input [31:0] data,input [1:0] error);
        begin
            @(negedge clk); awaddr=address; awvalid=1;
            do @(posedge clk); while(!awready);
            @(negedge clk); awvalid=0;
            repeat(5) @(negedge clk); // AW and W deliberately separated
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
    integer n;
    initial begin
        repeat(10) @(negedge clk); rstn=1;
        wait(dut.initialized);
        read_csr(32'h10000000,2'b11); // high address bits must not alias
        read_csr(8,0); if(value!==15) $fatal(1,"capabilities advertise unsupported controls");
        for(n=1;n<=2;n=n+1) begin
            launch=n; hold_memory=1;
            write_csr(16,1,0); // ENABLE
            write_csr(36,0,0); write_csr(40,0,0); write_csr(44,15,0);
            write_csr(28,15,0); // IRQ mask
            write_csr(20,(n*4-3)*65536+1,0); // START
            wait(requests==(n-1)*12+1 && status[11]);
            // The first accepted write has NO ACK. CSR traffic must still run.
            read_csr(12,0); if(!value[0]) $fatal(1,"engine not busy while memory blocked");
            write_csr(20,(n*4-2)*65536+6,0); // SNAPSHOT
            read_csr(56,0); if(value!==(n*4-2)) $fatal(1,"snapshot sequence under memory stall");
            read_csr(48,0); if(value!==2) $fatal(1,"store retired before ACK snapshot=%d",value);
            write_csr(20,(n*4-1)*65536+5,2); // busy SOFTRESET rejected
            if(requests!==(n-1)*12+1 || responses!==(n-1)*12 || !status[0])
                $fatal(1,"control traffic lost/reset stalled transaction");
            hold_memory=0;
            wait(status[1]);
            if(status[5:2]!==0 || status[127:64]!==6 || word1!==32'h1123 ||
               requests!==n*12 || responses!==n*12 || fetches!==n*6)
                $fatal(1,"final architectural/count mismatch status=%h req=%d rsp=%d fetch=%d",status,requests,responses,fetches);
            read_csr(32,0); if(!value[0] || !irq) $fatal(1,"DONE IRQ missing");
            write_csr(32,15,0); if(irq) $fatal(1,"IRQ W1C failed");
            write_csr(20,(n*4)*65536+5,0); // drained soft reset, epoch preserved
        end
        if(dut.fetch_owned || mem_busy || dut.response_full || dut.memory_valid)
            $fatal(1,"undrained endpoint at completion");
        test_pass=1;
        begin integer fd; fd=$fopen("modular_system_adapter.PASS","w");
            $fdisplay(fd,"MODULAR_SYSTEM_ADAPTER_PASS"); $fclose(fd); end
        $display("MODULAR_SYSTEM_ADAPTER_PASS cycles=%d ticks=%d requests=%d responses=%d fetches=%d",
                 cycles,ticks,requests,responses,fetches);
        $finish;
    end
endmodule