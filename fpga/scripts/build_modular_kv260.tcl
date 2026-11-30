# Isolated project build; never opens legacy projects, exports hardware, connects
# to a board or writes a bitstream. Optional: -implement, -test-control.
set implement 0
set test_control 0
foreach arg $argv {
    switch -- $arg {
        -implement { set implement 1 }
        -test-control { set test_control 1 }
        default {
            puts stderr "Usage: build_modular_kv260.tcl ?-implement? ?-test-control? (no bitstream option)"
            exit 2
        }
    }
}
set root [file normalize [file join [file dirname [info script]] ../..]]
set out [file join $root build modular_kv260]
file mkdir $out
cd $out
foreach name {BD.PASS IMPLEMENT.PASS CONTROL.PASS summary.txt} {
    file delete -force [file join $out $name]
}
set summary [dict create result IN_PROGRESS implementation NOT_RUN bitstream NOT_REQUESTED \
    board_access NONE part xck26-sfvc784-2LV-c control_base 0xA0000000 control_range 64K \
    memory_base 0x60000000 memory_limit 0x63ffffff clock_mhz 100]
proc save_summary {} {
    global summary out
    set fd [open [file join $out summary.txt] w]
    dict for {key value} $summary { puts $fd "$key=$value" }
    close $fd
}
proc exactly_one {objects description} {
    if {[llength $objects] != 1} { error "Expected one $description, got: $objects" }
    return [lindex $objects 0]
}
proc verify_control_boundary {rtl} {
    global out summary
    # Generated verification artifact only; no fourth repository source file.
    set tb [file join $out modular_kv260_boundary_tb.sv]
    set fd [open $tb w]
    puts $fd {
`timescale 1ns/1ps
module modular_kv260_boundary_tb;
    reg clk=0; always #5 clk=~clk;
    reg rstn=0;
    reg [31:0] awaddr=0, wdata=0, araddr=0;
    reg [3:0] wstrb=15;
    reg awvalid=0, wvalid=0, bready=0, arvalid=0, rready=0;
    wire awready, wready, bvalid, arready, rvalid;
    wire [1:0] bresp, rresp;
    wire [31:0] rdata;
    wire mem_awvalid, mem_wvalid, mem_arvalid;
    integer reads=0, writes=0;
    modular_kv260_wrapper dut (
        .aclk(clk), .aresetn(rstn),
        .s_axi_awaddr(awaddr), .s_axi_awprot(3'd0), .s_axi_awvalid(awvalid), .s_axi_awready(awready),
        .s_axi_wdata(wdata), .s_axi_wstrb(wstrb), .s_axi_wvalid(wvalid), .s_axi_wready(wready),
        .s_axi_bresp(bresp), .s_axi_bvalid(bvalid), .s_axi_bready(bready),
        .s_axi_araddr(araddr), .s_axi_arprot(3'd0), .s_axi_arvalid(arvalid), .s_axi_arready(arready),
        .s_axi_rdata(rdata), .s_axi_rresp(rresp), .s_axi_rvalid(rvalid), .s_axi_rready(rready),
        .m_axi_awvalid(mem_awvalid), .m_axi_awready(1'b0),
        .m_axi_wvalid(mem_wvalid), .m_axi_wready(1'b0),
        .m_axi_bid(1'b0), .m_axi_bresp(2'd0), .m_axi_bvalid(1'b0),
        .m_axi_arvalid(mem_arvalid), .m_axi_arready(1'b0),
        .m_axi_rid(1'b0), .m_axi_rdata(32'd0), .m_axi_rresp(2'd0), .m_axi_rlast(1'b1), .m_axi_rvalid(1'b0)
    );
    initial begin #2000000; $fatal(1,"boundary test watchdog"); end
    always @(posedge clk) if(rstn && (mem_awvalid || mem_wvalid || mem_arvalid))
        $fatal(1,"unexpected DDR transaction without a launch");
    task automatic read_check(input [31:0] address, input [1:0] response, input [31:0] data);
        begin
            @(negedge clk); araddr=address; arvalid=1;
            do @(posedge clk); while(!arready);
            @(negedge clk); arvalid=0; araddr=32'hdeadbeef;
            wait(rvalid);
            repeat(4) begin
                @(negedge clk);
                if(!rvalid || rresp!==response || rdata!==data)
                    $fatal(1,"read %h got %h/%h expected %h/%h",address,rresp,rdata,response,data);
            end
            rready=1; @(posedge clk); @(negedge clk); rready=0; reads=reads+1;
        end
    endtask
    task automatic send_aw(input [31:0] address);
        begin
            @(negedge clk); awaddr=address; awvalid=1;
            do @(posedge clk); while(!awready);
            @(negedge clk); awvalid=0; awaddr=32'hdeadbeef;
        end
    endtask
    task automatic send_w(input [31:0] data);
        begin
            @(negedge clk); wdata=data; wvalid=1;
            do @(posedge clk); while(!wready);
            @(negedge clk); wvalid=0; wdata=32'hdeadbeef;
        end
    endtask
    task automatic write_check(input [31:0] address, input [31:0] data, input [1:0] response, input bit w_first);
        begin
            if(w_first) begin send_w(data); repeat(5) @(negedge clk); send_aw(address); end
            else begin send_aw(address); repeat(5) @(negedge clk); send_w(data); end
            wait(bvalid);
            repeat(4) begin
                @(negedge clk);
                if(!bvalid || bresp!==response) $fatal(1,"write %h got %h expected %h",address,bresp,response);
            end
            bready=1; @(posedge clk); @(negedge clk); bready=0; writes=writes+1;
        end
    endtask
    initial begin
        repeat(5) @(negedge clk); rstn=1; repeat(20) @(negedge clk);
        read_check(32'ha0000100,0,32'h4c445231);
        read_check(32'h00000100,3,0);
        read_check(32'ha0010100,3,0);
        read_check(32'h9fff0100,3,0);
        read_check(32'hffffffff,3,0);
        read_check(32'ha000ffff,3,0);
        read_check(32'ha0000101,3,0);
        read_check(32'ha0000200,3,0);
        read_check(32'h00000000,3,0);
        write_check(32'ha0000110,32'h12345678,0,0);
        read_check(32'ha0000110,0,32'h12345678);
        write_check(32'h00000110,32'hbad00001,3,1);
        write_check(32'ha0010110,32'hbad00002,3,0);
        write_check(32'h9fff0110,32'hbad00003,3,1);
        write_check(32'h00000000,32'h00000001,3,0);
        write_check(32'ha0000111,32'hbad00004,3,1);
        read_check(32'ha0000110,0,32'h12345678);
        wstrb=4'b0101;
        write_check(32'ha0000110,32'haabbccdd,0,1);
        read_check(32'ha0000110,0,32'h12bb56dd);
        read_check(32'ha0000100,0,32'h4c445231);
        if(reads!=13 || writes!=7) $fatal(1,"test count mismatch");
        $display("MODULAR_KV260_CONTROL_PASS reads=%0d writes=%0d",reads,writes);
        $finish;
    end
endmodule
    }
    close $fd
    puts [exec xvlog -sv {*}$rtl $tb 2>@1]
    puts [exec xelab modular_kv260_boundary_tb -s modular_kv260_boundary -debug typical 2>@1]
    set result [exec xsim modular_kv260_boundary -runall 2>@1]
    puts $result
    set fd [open [file join $out control_simulation.log] w]; puts $fd $result; close $fd
    if {![regexp -line {^MODULAR_KV260_CONTROL_PASS reads=13 writes=7\s*$} $result] ||
        [regexp {Fatal:|ERROR:} $result]} { error "Control boundary simulation failed" }
    dict set summary control_simulation PASS_13_READS_7_WRITES_REAL_HLS
    save_summary
    set fd [open [file join $out CONTROL.PASS] w]; puts $fd PASS; close $fd
}
proc build_modular {} {
    global root out summary implement test_control
    set_param general.maxThreads 4
    dict set summary vivado [version -short]
    save_summary
    # Check existing HLS provenance; do not bless/rewrite the manifest here.
    set checker [file join $root scripts modular_rtl_manifest.py]
    puts [exec env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I $checker --check]
    set generated [file join $root build modular_smoke system solution1 syn verilog]
    set staged [file join $out inputs]
    file delete -force $staged
    file mkdir [file join $staged generated] [file join $staged physical]
    set rtl {}
    foreach path [lsort [glob [file join $generated *.v]]] {
        set dest [file join $staged generated [file tail $path]]
        file copy -force $path $dest
        lappend rtl $dest
    }
    foreach name {modular_axil_bridge modular_host_backend modular_system_adapter modular_program_store modular_axi_memory modular_single_core_top modular_kv260_wrapper} {
        set path [file join $root fpga rtl ${name}.v]
        set dest [file join $staged physical ${name}.v]
        file copy -force $path $dest
        lappend rtl $dest
    }
    set assets {}
    foreach path [lsort [glob -nocomplain [file join $generated *.dat]]] {
        set dest [file join $staged generated [file tail $path]]
        file copy -force $path $dest
        # readmemh relative paths also resolve in non-project/current-dir tools.
        file copy -force $path [file join $out [file tail $path]]
        lappend assets $dest
    }
    file copy -force [file join $root build modular_smoke system rtl_manifest.json] $staged
    puts [exec env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I $checker --check]
    # Staged bytes must still equal checked live inputs. Hash the wrapper/script
    # too: the HLS manifest deliberately does not cover board-specific sources.
    set hashes [exec env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I -c {
import hashlib, pathlib, sys
root, out = map(pathlib.Path, sys.argv[1:])
for p in sorted((out / 'inputs').rglob('*')):
    if not p.is_file():
        continue
    if p.parent.name == 'generated':
        source = root / 'build/modular_smoke/system/solution1/syn/verilog' / p.name
    elif p.parent.name == 'physical':
        source = root / 'fpga/rtl' / p.name
    else:
        source = root / 'build/modular_smoke/system/rtl_manifest.json'
    data = p.read_bytes()
    if data != source.read_bytes():
        raise SystemExit('Input changed during staging: ' + str(source))
    print(hashlib.sha256(data).hexdigest(), p.relative_to(out))
p = root / 'fpga/scripts/build_modular_kv260.tcl'
print(hashlib.sha256(p.read_bytes()).hexdigest(), 'repo:fpga/scripts/build_modular_kv260.tcl')
    } $root $out]
    set fd [open [file join $out inputs.sha256] w]; puts $fd $hashes; close $fd

    create_project -force modular_kv260 [file join $out project] -part xck26-sfvc784-2LV-c
    set_property target_language Verilog [current_project]
    set_property simulator_language Mixed [current_project]
    add_files -norecurse $rtl
    if {[llength $assets]} { add_files -norecurse $assets }
    update_compile_order -fileset sources_1
    create_bd_design modular_system
    create_bd_cell -type ip -vlnv xilinx.com:ip:zynq_ultra_ps_e:* ps
    apply_bd_automation -rule xilinx.com:bd_rule:zynq_ultra_ps_e \
        -config {apply_board_preset "0"} [get_bd_cells ps]
    set_property -dict [list CONFIG.PSU__USE__M_AXI_GP0 {1} \
        CONFIG.PSU__USE__M_AXI_GP2 {0} CONFIG.PSU__USE__S_AXI_GP0 {1} \
        CONFIG.PSU__MAXIGP0__DATA_WIDTH {32} \
        CONFIG.PSU__SAXIGP0__DATA_WIDTH {128} \
        CONFIG.PSU__USE__IRQ0 {1}] [get_bd_cells ps]
    # Existing boot firmware, measured read-only on 2026-10-17:
    # FPD_SLCR afi_fs[9:8]=0 => HPM0 32-bit;
    # AFIFM0 RDCTRL/WRCTRL[1:0]=0 => HPC0 128-bit.
    # PL loading does not execute generated psu_init.c. Never infer PS widths
    # from Vivado defaults or modify static width registers on a live system.
    create_bd_cell -type module -reference modular_kv260_wrapper accelerator
    foreach {intf protocol mode} {S_AXI AXI4LITE Slave M_AXI AXI4 Master} {
        set pin [exactly_one [get_bd_intf_pins -quiet accelerator/$intf] "$intf interface"]
        if {[get_property MODE $pin] ne $mode || [get_property CONFIG.PROTOCOL $pin] ne $protocol} {
            error "Incorrect inferred $intf mode/protocol"
        }
        foreach {key expected} {ADDR_WIDTH 32 DATA_WIDTH 32} {
            if {[get_property CONFIG.$key $pin] != $expected} { error "Incorrect $intf $key" }
        }
    }
    set master [get_bd_intf_pins accelerator/M_AXI]
    if {[get_property CONFIG.ID_WIDTH $master] != 1 || [get_property CONFIG.MAX_BURST_LENGTH $master] != 1} {
        error "Incorrect master ID/burst contract"
    }
    # A single PLLE4 (integer feedback multiplier <=21) cannot realize 33/32.
    # The legacy 100 MHz request silently produces a 1:1 96.97 MHz PLL.
    # Two legal PLLs: 11/8 then 9/12 = 33/32, nominal 100 MHz (~10 ppm low).
    # Vivado uses MMCM_* GUI divider names even for the PLL primitive.
    foreach {name input output mult divide} {
        prepll 96.968727 133.331999 11 8
        pll100 133.331999 99.998999 9 12
    } {
        create_bd_cell -type ip -vlnv xilinx.com:ip:clk_wiz:* $name
        set_property -dict [list CONFIG.PRIMITIVE {PLL} CONFIG.PRIM_IN_FREQ $input \
            CONFIG.CLKOUT1_REQUESTED_OUT_FREQ $output CONFIG.USE_LOCKED {true} \
            CONFIG.USE_RESET {false} CONFIG.PRIM_SOURCE {No_buffer}] [get_bd_cells $name]
        set_property CONFIG.OVERRIDE_MMCM {true} [get_bd_cells $name]
        set_property -dict [list CONFIG.MMCM_CLKFBOUT_MULT_F $mult \
            CONFIG.MMCM_DIVCLK_DIVIDE {1} CONFIG.MMCM_CLKOUT0_DIVIDE_F $divide] [get_bd_cells $name]
    }
    set_property -dict [list CONFIG.USE_RESET {true} CONFIG.RESET_TYPE {ACTIVE_LOW}] [get_bd_cells pll100]
    create_bd_cell -type ip -vlnv xilinx.com:ip:proc_sys_reset:* reset100
    # In 2026.1 both C_EXT_RESET_HIGH and input POLARITY are propagated/read-only.
    # Connect the PS's explicitly ACTIVE_LOW reset source and fail closed below
    # unless source, sink and derived implementation parameter all agree.
    set_property CONFIG.C_AUX_RESET_HIGH {1} [get_bd_cells reset100]
    create_bd_cell -type ip -vlnv xilinx.com:ip:xlconstant:* zero
    set_property -dict [list CONFIG.CONST_WIDTH {1} CONFIG.CONST_VAL {0}] [get_bd_cells zero]
    connect_bd_net [get_bd_pins zero/dout] [get_bd_pins reset100/aux_reset_in] [get_bd_pins reset100/mb_debug_sys_rst]
    connect_bd_net [get_bd_pins ps/pl_clk0] [get_bd_pins prepll/clk_in1]
    connect_bd_net [get_bd_pins prepll/clk_out1] [get_bd_pins pll100/clk_in1]
    connect_bd_net [get_bd_pins prepll/locked] [get_bd_pins pll100/resetn]
    connect_bd_net [get_bd_pins ps/pl_resetn0] [get_bd_pins reset100/ext_reset_in]
    connect_bd_net [get_bd_pins pll100/locked] [get_bd_pins reset100/dcm_locked]
    foreach fabric {control memory} {
        create_bd_cell -type ip -vlnv xilinx.com:ip:smartconnect:* $fabric
        set_property -dict [list CONFIG.NUM_SI {1} CONFIG.NUM_MI {1} CONFIG.NUM_CLKS {1}] [get_bd_cells $fabric]
        connect_bd_net [get_bd_pins pll100/clk_out1] [get_bd_pins $fabric/aclk]
        connect_bd_net [get_bd_pins reset100/interconnect_aresetn] [get_bd_pins $fabric/aresetn]
    }
    connect_bd_net [get_bd_pins pll100/clk_out1] [get_bd_pins accelerator/aclk] \
        [get_bd_pins reset100/slowest_sync_clk] [get_bd_pins ps/maxihpm0_fpd_aclk] [get_bd_pins ps/saxihpc0_fpd_aclk]
    connect_bd_net [get_bd_pins reset100/peripheral_aresetn] [get_bd_pins accelerator/aresetn]
    connect_bd_intf_net [get_bd_intf_pins ps/M_AXI_HPM0_FPD] [get_bd_intf_pins control/S00_AXI]
    connect_bd_intf_net [get_bd_intf_pins control/M00_AXI] [get_bd_intf_pins accelerator/S_AXI]
    connect_bd_intf_net [get_bd_intf_pins accelerator/M_AXI] [get_bd_intf_pins memory/S00_AXI]
    connect_bd_intf_net [get_bd_intf_pins memory/M00_AXI] [get_bd_intf_pins ps/S_AXI_HPC0_FPD]
    create_bd_cell -type ip -vlnv xilinx.com:ip:xlconcat:* irq_concat
    set_property CONFIG.NUM_PORTS {8} [get_bd_cells irq_concat]
    connect_bd_net [get_bd_pins accelerator/irq] [get_bd_pins irq_concat/In0]
    for {set i 1} {$i < 8} {incr i} {
        connect_bd_net [get_bd_pins zero/dout] [get_bd_pins irq_concat/In$i]
    }
    connect_bd_net [get_bd_pins irq_concat/dout] [get_bd_pins ps/pl_ps_irq0]
    set ctrl [exactly_one [get_bd_addr_segs -quiet -of_objects [get_bd_intf_pins accelerator/S_AXI]] "inferred control address segment"]
    set space [exactly_one [get_bd_addr_spaces -quiet -of_objects [get_bd_intf_pins accelerator/M_AXI]] "inferred master address space"]
    set ddr [exactly_one [get_bd_addr_segs -quiet ps/SAXIGP0/HPC0_DDR_LOW] "PS low DDR segment"]
    assign_bd_address -offset 0xA0000000 -range 64K -target_address_space [get_bd_addr_spaces ps/Data] $ctrl
    assign_bd_address -offset 0x00000000 -range 2G -target_address_space $space $ddr
    save_bd_design
    validate_bd_design
    foreach {port width} {M_AXI_HPM0_FPD 32 S_AXI_HPC0_FPD 128} {
        set actual [get_property CONFIG.DATA_WIDTH [get_bd_intf_pins ps/$port]]
        if {$actual != $width} { error "PS $port width $actual does not match boot contract $width" }
    }
    dict set summary ps_hpm0_data_width 32
    dict set summary ps_hpc0_data_width 128
    dict set summary boot_width_contract {afi_fs[9:8]=0; AFIFM0_RDCTRL/WRCTRL[1:0]=0; operator read-only capture}
    # Assert propagated clock and exact assigned apertures, not just a diagram.
    set frequency [get_property CONFIG.FREQ_HZ [get_bd_pins accelerator/aclk]]
    if {$frequency != 99998999} { error "Unexpected accelerator clock: $frequency" }
    if {[get_property CONFIG.C_EXT_RESET_HIGH [get_bd_cells reset100]] != 0 ||
        [get_property CONFIG.POLARITY [get_bd_pins reset100/ext_reset_in]] ne "ACTIVE_LOW" ||
        [get_property CONFIG.POLARITY [get_bd_pins ps/pl_resetn0]] ne "ACTIVE_LOW"} {
        error "PS reset polarity was not implemented active low"
    }
    foreach bus {S_AXI M_AXI} {
        if {[lsearch -exact [split [get_property CONFIG.ASSOCIATED_BUSIF [get_bd_pins accelerator/aclk]] :] $bus] < 0} {
            error "Missing clock association for $bus"
        }
    }
    foreach {address_space expected_offset expected_range} [list ps/Data 0xA0000000 65536 $space 0 2147483648] {
        set seg [exactly_one [get_bd_addr_segs -quiet -of_objects [get_bd_addr_spaces $address_space]] "mapped segment in $address_space"]
        if {[get_property OFFSET $seg] != $expected_offset || [get_property RANGE $seg] != $expected_range} {
            error "Unexpected aperture: $seg"
        }
    }
    if {[llength [get_bd_ports -quiet]] || [llength [get_bd_intf_ports -quiet]]} {
        error "Unexpected external PL/PS ports (no external pins permitted)"
    }
    dict set summary inferred_control_segment $ctrl
    dict set summary inferred_memory_space $space
    dict set summary actual_clock_hz $frequency
    dict set summary pll_chain {11/8 then 9/12; both PLL; ~10ppm below nominal 100MHz}
    dict set summary ps_reset_polarity ACTIVE_LOW_VERIFIED
    dict set summary control_translation CHECKED_A000_HIGH16_ELSE_FFFF_POISON
    dict set summary interrupt {irq -> pl_ps_irq0[0]; bits 7:1 tied zero}
    save_bd_design
    set bd [get_files */modular_system.bd]
    generate_target all $bd
    set wrapper [make_wrapper -files $bd -top]
    add_files -norecurse $wrapper
    set_property top modular_system_wrapper [current_fileset]
    update_compile_order -fileset sources_1
    write_bd_tcl -force [file join $out modular_system.tcl]
    dict set summary result PASS_BD_GENERATED
    save_summary
    set fd [open [file join $out BD.PASS] w]; puts $fd PASS_BD_GENERATED; close $fd
    puts "MODULAR_KV260_BD_PASS: validated, generated, wrapper created; no synthesis/board qualification"
    if {$test_control} { verify_control_boundary $rtl }
    if {$implement} {
        dict set summary implementation IN_PROGRESS
        dict set summary result IN_PROGRESS
        save_summary
        launch_runs synth_1 -jobs 4
        wait_on_run synth_1
        if {[get_property PROGRESS [get_runs synth_1]] ne "100%"} { error "Synthesis failed" }
        launch_runs impl_1 -to_step route_design -jobs 4
        wait_on_run impl_1
        if {[get_property PROGRESS [get_runs impl_1]] ne "100%"} { error "Implementation failed" }
        if {![string match {*route_design Complete*} [get_property STATUS [get_runs impl_1]]]} {
            error "Route did not complete: [get_property STATUS [get_runs impl_1]]"
        }
        open_run impl_1
        report_utilization -file [file join $out routed_utilization.rpt]
        report_timing_summary -delay_type min_max -report_unconstrained -file [file join $out routed_timing.rpt]
        set route [report_route_status -return_string -file [file join $out routed_route_status.rpt]]
        report_drc -file [file join $out routed_drc.rpt]
        report_clocks -file [file join $out routed_clocks.rpt]
        check_timing -verbose -file [file join $out routed_check_timing.rpt]
        set fd [open [file join $out routed_check_timing.rpt] r]; set checks [read $fd]; close $fd
        foreach check {no_clock constant_clock unconstrained_internal_endpoints no_input_delay no_output_delay multiple_clock generated_clocks loops partial_input_delay partial_output_delay latch_loops} {
            if {![regexp [format {checking %s \(([0-9]+)\)} $check] $checks match count] || $count != 0} {
                error "Routed timing coverage check failed: $check"
            }
        }
        foreach {key label} {routable_nets {routable nets} fully_routed_nets {fully routed nets} routing_errors {nets with routing errors}} {
            if {![regexp [format {# of %s\.+\s*:\s*([0-9]+)} $label] $route match count]} {
                error "Missing route status: $label"
            }
            dict set summary $key $count
        }
        if {[dict get $summary routable_nets] == 0 ||
            [dict get $summary routable_nets] != [dict get $summary fully_routed_nets] ||
            [dict get $summary routing_errors] != 0} { error "Design is not fully routed" }
        set primary_clocks [get_clocks -filter {IS_GENERATED == 0}]
        if {[llength $primary_clocks] != 1} { error "Expected only the PS reference primary clock, got $primary_clocks" }
        dict set summary primary_clock $primary_clocks
        dict set summary routed_timing_coverage PASS
        foreach {kind metric} {max WNS min WHS} {
            set path [exactly_one [get_timing_paths -delay_type $kind -max_paths 1] "$metric timing path"]
            set slack [get_property SLACK $path]
            dict set summary $metric $slack
            save_summary
            if {![string is double -strict $slack] || $slack < 0} { error "$metric failed: $slack" }
        }
        set fatal {}
        foreach violation [get_drc_violations -quiet] {
            if {[get_property SEVERITY $violation] eq "Error"} { lappend fatal $violation }
        }
        dict set summary drc_errors [llength $fatal]
        dict set summary drc_findings [llength [get_drc_violations -quiet]]
        if {[llength $fatal]} { error "Routed DRC errors: $fatal" }
        if {[llength [get_cells -quiet -hierarchical -filter {IS_BLACKBOX == 1}]]} { error "Routed design contains black boxes" }
        dict set summary implementation PASS_ROUTED
        dict set summary result PASS_IMPLEMENTED
        save_summary
        set fd [open [file join $out IMPLEMENT.PASS] w]; puts $fd PASS_IMPLEMENTED; close $fd
        puts "MODULAR_KV260_IMPLEMENT_PASS: routed WNS/WHS >= 0 and no DRC errors; no bitstream"
    }
    close_project
}
if {[catch {build_modular} message options]} {
    dict set summary result FAIL
    dict set summary failure $message
    save_summary
    puts stderr "MODULAR_KV260_FAIL: $message"
    if {[dict exists $options -errorinfo]} { puts stderr [dict get $options -errorinfo] }
    exit 1
}
exit 0