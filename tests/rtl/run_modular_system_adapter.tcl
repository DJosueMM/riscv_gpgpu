# Requires fresh HLS generated Verilog from the shared modular smoke flow.
set root [file normalize [file join [file dirname [info script]] ../..]]
set out [file join $root build modular_system_adapter]
file mkdir $out
cd $out
proc qualify {root out} {
    puts [exec env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I \
        [file join $root scripts modular_rtl_manifest.py] --check]
    set generated [file join $root build modular_smoke system solution1 syn verilog]
    if {![file exists [file join $generated modular_system_tick.v]]} {
        error "Generate modular_system_tick RTL with the HLS smoke runner first"
    }
    create_project -force modular_system_adapter [file join $out project] -part xck26-sfvc784-2LV-c
    add_files -norecurse [glob [file join $generated *.v]]
    add_files -norecurse [list [file join $root fpga rtl modular_system_adapter.v] \
                             [file join $root fpga rtl modular_axil_bridge.v]]
    add_files -fileset sim_1 -norecurse [file join $root tests rtl modular_system_adapter_tb.sv]
    set_property top modular_system_adapter [get_filesets sources_1]
    set_property top modular_system_adapter_tb [get_filesets sim_1]
    set_property xsim.simulate.runtime 0ns [get_filesets sim_1]
    set simdir [file join $out project modular_system_adapter.sim sim_1 behav xsim]
    set marker [file join $simdir modular_system_adapter.PASS]
    file mkdir $simdir
    foreach asset [glob -nocomplain [file join $generated *.dat]] {
        file copy -force $asset [file join $simdir [file tail $asset]]
    }
    file delete -force $marker
    launch_simulation -simset sim_1 -mode behavioral
    # Shell and external channels, not all HLS arithmetic internals.
    log_wave /modular_system_adapter_tb/*
    log_wave /modular_system_adapter_tb/dut/*
    run all
    if {[get_value -radix unsigned /modular_system_adapter_tb/test_pass] ne "1"} {
        error "test_pass not set (fatal/watchdog/early finish)"
    }
    if {![file exists $marker]} { error "fresh PASS marker missing" }
    set fd [open $marker r]; set text [string trim [read $fd]]; close $fd
    if {$text ne "MODULAR_SYSTEM_ADAPTER_PASS"} { error "invalid PASS marker" }
    puts "MODULAR_SYSTEM_ADAPTER_TCL_PASS: actual generated HLS RTL connected; WDB in $simdir"
    close_sim
    close_project
}
if {[catch {qualify $root $out} message options]} {
    puts stderr "MODULAR_SYSTEM_ADAPTER_TCL_FAIL: $message"
    if {[dict exists $options -errorinfo]} { puts stderr [dict get $options -errorinfo] }
    catch {close_sim}; catch {close_project}
    exit 1
}
exit 0