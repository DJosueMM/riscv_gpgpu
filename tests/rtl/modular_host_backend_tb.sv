`timescale 1ns/1ps
`default_nettype none
module modular_host_backend_tb;
    reg aclk=0;
    always #5 aclk=~aclk;
    reg aresetn=0, test_pass=0;
    reg backend_req_valid=0, backend_req_write=0;
    wire backend_req_ready;
    reg [31:0] backend_req_address=0, backend_req_data=0;
    reg [3:0] backend_req_strb=0;
    wire backend_rsp_valid;
    reg backend_rsp_ready=0;
    wire [31:0] backend_rsp_data;
    wire [1:0] backend_rsp_error;
    wire system_req_valid, system_req_write, system_rsp_ready;
    reg system_req_ready=0, system_rsp_valid=0;
    wire [31:0] system_req_address, system_req_data;
    wire [3:0] system_req_strb;
    reg [31:0] system_rsp_data=0;
    reg [1:0] system_rsp_error=0;
    wire load_valid, load_rsp_ready;
    reg load_ready=0, load_rsp_valid=0;
    wire [1:0] load_opcode;
    wire [31:0] load_address, load_data, load_words;
    reg [1:0] load_rsp_error=0;
    reg image_valid=0, engine_busy=0;
    reg [31:0] entry_pc=0, image_words=0;
    modular_host_backend dut (.*);

    integer cycles=0, host_requests=0, host_responses=0;
    integer system_requests=0, system_responses=0;
    integer load_requests=0, load_responses=0;
    integer expected_host=0, expected_system=0, expected_load=0;
    integer request_stalls=0, response_stalls=0;
    reg sys_held=0, load_held=0, host_held=0;
    reg [68:0] sys_previous;
    reg [97:0] load_previous;
    reg [33:0] host_previous;

    // Edge-based accounting and protocol checks are independent of task checks.
    always @(posedge aclk) begin
        cycles=cycles+1;
        if (cycles>30000) $fatal(1,"watchdog");
        if (aresetn) begin
            if (system_req_valid && load_valid) $fatal(1,"two destinations");
            if (backend_req_ready && (backend_rsp_valid || system_req_valid || load_valid ||
                                     system_rsp_ready || load_rsp_ready))
                $fatal(1,"slot released before host retirement");
            if (sys_held && (!system_req_valid ||
                {system_req_write,system_req_address,system_req_data,system_req_strb} !== sys_previous))
                $fatal(1,"system request changed under stall");
            if (load_held && (!load_valid ||
                {load_opcode,load_address,load_data,load_words} !== load_previous))
                $fatal(1,"loader request changed under stall");
            if (host_held && (!backend_rsp_valid ||
                {backend_rsp_data,backend_rsp_error} !== host_previous))
                $fatal(1,"host response changed under stall");
            sys_held=system_req_valid && !system_req_ready;
            load_held=load_valid && !load_ready;
            host_held=backend_rsp_valid && !backend_rsp_ready;
            sys_previous={system_req_write,system_req_address,system_req_data,system_req_strb};
            load_previous={load_opcode,load_address,load_data,load_words};
            host_previous={backend_rsp_data,backend_rsp_error};
            if (sys_held || load_held) request_stalls=request_stalls+1;
            if (host_held) response_stalls=response_stalls+1;
            if (backend_req_valid && backend_req_ready) host_requests=host_requests+1;
            if (backend_rsp_valid && backend_rsp_ready) host_responses=host_responses+1;
            if (system_req_valid && system_req_ready) system_requests=system_requests+1;
            if (system_rsp_valid && system_rsp_ready) system_responses=system_responses+1;
            if (load_valid && load_ready) load_requests=load_requests+1;
            if (load_rsp_valid && load_rsp_ready) load_responses=load_responses+1;
            if (host_responses>host_requests || system_responses>system_requests ||
                load_responses>load_requests) $fatal(1,"unowned response");
        end
    end

    function automatic [31:0] merged(input [31:0] old_v, new_v, input [3:0] mask);
        reg [31:0] expanded;
        begin
            expanded={{8{mask[3]}},{8{mask[2]}},{8{mask[1]}},{8{mask[0]}}};
            merged=(old_v & ~expanded) | (new_v & expanded);
        end
    endfunction

    // Called on a falling edge. Mutate ALL live inputs immediately after the
    // handshake, and present another request while the old one owns the slot.
    task automatic issue(input bit wr, input [31:0] addr, data, input [3:0] strb);
        begin
            if (!backend_req_ready) $fatal(1,"host not idle");
            expected_host=expected_host+1;
            backend_req_valid=1; backend_req_write=wr;
            backend_req_address=addr; backend_req_data=data; backend_req_strb=strb;
            @(posedge aclk);
            if (!backend_req_ready) $fatal(1,"request not accepted");
            @(negedge aclk);
            backend_req_write=~wr; backend_req_address=32'hffff011c;
            backend_req_data=~data; backend_req_strb=~strb;
        end
    endtask

    task automatic finish_response(input [31:0] data, input [1:0] error);
        integer k;
        begin
            while (!backend_rsp_valid) @(negedge aclk);
            for (k=0;k<5;k=k+1) begin
                if (backend_rsp_data !== data || backend_rsp_error !== error)
                    $fatal(1,"response #%0d got %h/%h expected %h/%h",
                           expected_host,backend_rsp_data,backend_rsp_error,data,error);
                if (backend_req_ready || system_req_valid || load_valid ||
                    system_rsp_ready || load_rsp_ready) $fatal(1,"retained ownership");
                // Live status changes cannot corrupt an already retained reply.
                image_valid=~image_valid; entry_pc=entry_pc ^ 32'h10203040;
                image_words=image_words ^ 32'h55667788;
                @(negedge aclk);
            end
            backend_req_valid=0; backend_rsp_ready=1;
            @(negedge aclk);
            backend_rsp_ready=0;
            if (backend_rsp_valid || !backend_req_ready) $fatal(1,"retirement");
            if (host_requests!=expected_host || host_responses!=expected_host ||
                system_requests!=expected_system || system_responses!=expected_system ||
                load_requests!=expected_load || load_responses!=expected_load)
                $fatal(1,"transaction counts / duplicate or side effect at host #%0d",expected_host);
        end
    endtask

    task automatic local_access(input bit wr, input [31:0] addr, data,
                                input [3:0] strb, input [31:0] result,
                                input [1:0] error);
        begin
            issue(wr,addr,data,strb);
            finish_response(result,error);
        end
    endtask

    // Independent system endpoint: request and response availability are
    // separately controlled. Some responses assert before request acceptance
    // and remain valid until the router's later WAIT handshake.
    task automatic system_access(input bit wr, input [31:0] addr, data,
                                 input [3:0] strb, input [1:0] error,
                                 input bit early);
        integer k;
        reg [31:0] result;
        begin
            expected_system=expected_system+1;
            result=data ^ addr ^ 32'hb7c85a69;
            issue(wr,addr,data,strb);
            while (!system_req_valid) @(negedge aclk);
            // Wrong endpoint's unsolicited response must not win routing.
            load_rsp_valid=1; load_rsp_error=3;
            for (k=0;k<4;k=k+1) begin
                if ({system_req_write,system_req_address,system_req_data,system_req_strb}
                    !== {wr,addr,data,strb}) $fatal(1,"system payload not opaque");
                if (load_valid || load_rsp_ready || backend_rsp_valid || system_rsp_ready)
                    $fatal(1,"system request stalled routing");
                @(negedge aclk);
            end
            system_req_ready=1;
            system_rsp_data=result; system_rsp_error=error;
            system_rsp_valid=early;
            @(negedge aclk);
            system_req_ready=0;
            if (!early) begin
                for (k=0;k<7;k=k+1) begin
                    if (backend_rsp_valid || system_req_valid || load_rsp_ready)
                        $fatal(1,"premature system response / duplicate request");
                    @(negedge aclk);
                end
                system_rsp_valid=1;
            end
            if (!system_rsp_ready) $fatal(1,"system response not owned");
            @(negedge aclk);
            system_rsp_valid=0; load_rsp_valid=0;
            finish_response(result,error);
        end
    endtask

    // Loader mock intentionally models only handshake-time busy rejection,
    // not program RAM semantics. Error injection proves eventual rsp routing.
    task automatic command(input [1:0] opcode, input [31:0] addr, data, words,
                           input [1:0] injected_error, input integer busy_change,
                           input bit early);
        integer k;
        reg [1:0] result;
        begin
            expected_load=expected_load+1;
            issue(1,32'h11c,{30'd0,opcode},15);
            while (!load_valid) @(negedge aclk);
            system_rsp_valid=1; system_rsp_data=32'hbadbad00; system_rsp_error=3;
            for (k=0;k<5;k=k+1) begin
                if ({load_opcode,load_address,load_data,load_words} !== {opcode,addr,data,words})
                    $fatal(1,"captured loader payload");
                if (system_req_valid || system_rsp_ready || load_rsp_ready || backend_rsp_valid)
                    $fatal(1,"loader request stalled routing");
                // A busy change during SEND must not cancel or mutate it.
                if (k==2 && busy_change!=0) engine_busy=(busy_change==1);
                @(negedge aclk);
            end
            result=engine_busy ? 2'd2 : injected_error;
            load_ready=1; load_rsp_error=result; load_rsp_valid=early;
            @(negedge aclk);
            load_ready=0;
            if (!early) begin
                for (k=0;k<9;k=k+1) begin
                    if (backend_rsp_valid || load_valid || system_rsp_ready)
                        $fatal(1,"ACK before eventual loader response / duplicate command");
                    @(negedge aclk);
                end
                load_rsp_valid=1;
            end
            if (!load_rsp_ready) $fatal(1,"loader response not owned");
            @(negedge aclk);
            load_rsp_valid=0; system_rsp_valid=0;
            finish_response(0,result);
        end
    endtask

    integer i,j,k,fd;
    reg [31:0] model [0:2];
    reg [31:0] value,addr;
    initial begin
        repeat (4) @(negedge aclk);
        if (backend_req_ready || backend_rsp_valid || system_req_valid || system_rsp_ready ||
            load_valid || load_rsp_ready) $fatal(1,"reset handshake leakage");
        aresetn=1;
        @(negedge aclk);
        for (j=0;j<3;j=j+1) begin
            model[j]=0;
            local_access(0,32'h110+j*4,0,0,0,0);
        end
        local_access(0,32'h100,0,0,32'h4c445231,0);
        for (i=0;i<4;i=i+1) begin
            image_valid=i[0]; engine_busy=i[1];
            local_access(0,32'h104,0,15,i,0);
        end
        engine_busy=0; entry_pc=32'h89abcdef;
        local_access(0,32'h108,0,0,32'h89abcdef,0);
        image_words=32'hfedcba98;
        local_access(0,32'h10c,0,0,32'hfedcba98,0);

        // All 64 aligned system addresses, all 16 strobes in both directions,
        // all four raw response codes (including reserved 01, passed opaque).
        for (i=0;i<64;i=i+1)
            system_access(i[4],i*4,32'hc301ff80 ^ (i*32'h1020304),i[3:0],i[1:0],i[0]);

        // Every byte mask at each staging register; reset byte patterns before
        // each case so every selected/unselected byte has an observable effect.
        for (j=0;j<3;j=j+1) begin
            addr=32'h110+j*4;
            for (i=0;i<16;i=i+1) begin
                model[j]=32'h11223344;
                local_access(1,addr,model[j],15,0,0);
                value=32'ha1b2c3d4 ^ (j*32'h01010101);
                local_access(1,addr,value,i[3:0],0,0);
                model[j]=merged(model[j],value,i[3:0]);
                local_access(0,addr,32'hffffffff,15,model[j],0);
            end
        end
        // Busy: all nonzero masks fail without partial mutation; zero is OKAY.
        engine_busy=1;
        for (j=0;j<3;j=j+1)
            for (i=0;i<16;i=i+1) begin
                local_access(1,32'h110+j*4,~model[j],i[3:0],0,(i==0)?0:2);
                local_access(0,32'h110+j*4,0,0,model[j],0);
            end

        // Directions are rejected even with zero strobes and while busy.
        for (i=0;i<4;i=i+1) begin
            local_access(1,32'h100+i*4,32'hffffffff,0,0,2);
            local_access(1,32'h100+i*4,0,15,0,2);
        end
        local_access(0,32'h11c,0,15,0,2);
        engine_busy=0;
        local_access(0,32'h11c,0,0,0,2);
        for (i=0;i<4;i=i+1) local_access(1,32'h100+i*4,0,15,0,2);
        // COMMAND requires all lanes, exact op 0..2, and every upper bit zero.
        for (i=0;i<15;i=i+1) local_access(1,32'h11c,1,i[3:0],0,2);
        local_access(1,32'h11c,3,15,0,2);
        for (i=2;i<32;i=i+1) local_access(1,32'h11c,32'h1 << i,15,0,2);
        local_access(1,32'h11c,32'hffffffff,15,0,2);

        // Every loader byte misalignment, system byte misalignment, unmapped
        // holes, and each individual high address bit: none may cause effects.
        for (i=1;i<4;i=i+1) begin
            local_access(0,i,0,0,0,3);
            local_access(1,32'hfc+i,0,15,0,3);
            for (j=0;j<8;j=j+1) begin
                local_access(0,32'h100+j*4+i,0,0,0,3);
                local_access(1,32'h100+j*4+i,0,15,0,3);
            end
        end
        for (i=32'h120;i<32'h140;i=i+4) begin
            local_access(0,i,0,0,0,3); local_access(1,i,0,15,0,3);
        end
        for (i=8;i<32;i=i+1) begin
            // A high bit on a system address must never wrap into that CSR.
            local_access(0,(32'h1 << i)|32'hfc,0,0,0,3);
            local_access(1,(32'h1 << i)|32'hfc,0,15,0,3);
            // Bit 8 is already part of the loader aperture: use 0x200 there.
            value=(i==8) ? 32'h200 : (32'h1 << i);
            for (j=0;j<8;j=j+1) begin
                local_access(0,(32'h100+j*4)|value,0,0,0,3);
                local_access(1,(32'h100+j*4)|value,1,15,0,3);
            end
        end
        local_access(0,32'hfffffffc,0,0,0,3);
        local_access(1,32'hffffffff,0,0,0,3);
        // No rejected access changed staging.
        for (j=0;j<3;j=j+1) local_access(0,32'h110+j*4,0,0,model[j],0);

        for (i=0;i<3;i=i+1)
            for (k=0;k<4;k=k+1)
                command(i[1:0],model[0],model[1],model[2],k[1:0],0,k[0]);
        engine_busy=1;
        command(0,model[0],model[1],model[2],0,0,0);
        command(1,model[0],model[1],model[2],0,0,1);
        command(2,model[0],model[1],model[2],0,0,0);
        engine_busy=0;
        command(1,model[0],model[1],model[2],0,1,0); // rises while stalled -> rejected
        command(2,model[0],model[1],model[2],0,2,1); // falls while stalled -> accepted
        for (j=0;j<3;j=j+1) local_access(0,32'h110+j*4,0,0,model[j],0);
        // Drained shared reset clears staging and response state.
        aresetn=0;
        repeat (3) @(negedge aclk);
        aresetn=1;
        @(negedge aclk);
        for (j=0;j<3;j=j+1) local_access(0,32'h110+j*4,0,0,0,0);
        repeat (5) @(negedge aclk);
        if (system_requests!=64 || load_requests!=17 || request_stalls==0 || response_stalls==0)
            $fatal(1,"coverage counts");
        $display("MODULAR_HOST_BACKEND_PASS host=%0d/%0d system=%0d/%0d load=%0d/%0d request_stalls=%0d host_rsp_stalls=%0d clocks=%0d",
                 host_requests,host_responses,system_requests,system_responses,
                 load_requests,load_responses,request_stalls,response_stalls,cycles);
        fd=$fopen("modular_host_backend.PASS","w");
        if (!fd) $fatal(1,"cannot create PASS marker");
        $fdisplay(fd,"MODULAR_HOST_BACKEND_PASS"); $fclose(fd);
        test_pass=1;
        $finish;
    end
endmodule
`default_nettype wire