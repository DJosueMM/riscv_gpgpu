# Connected compiled-image program store; no shared-runner or CSR ABI changes.
set root [file normalize [file join [file dirname [info script]] ../..]]
set out [file join $root build modular_loaded_sentinel]
file mkdir $out
cd $out
proc qualify {root out} {
    set generated [file join $root build modular_smoke system solution1 syn verilog]
    set artifacts [file join $root build modular_sentinel]
    set simdir [file join $out project modular_loaded_sentinel.sim sim_1 behav xsim]
    set marker [file join $simdir modular_loaded_sentinel.PASS]
    # Remove prior evidence before either read-only prerequisite check can fail.
    file delete -force $marker
    # Clean only child environment: preserve Vivado/XSim's vendor libraries.
    puts [exec env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I \
        [file join $root scripts build_modular_sentinel.py] --check]
    puts [exec env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I \
        [file join $root scripts modular_rtl_manifest.py] --check]
    set values [split [string trim [exec env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I -c {
import json, pathlib, sys
m = json.loads(pathlib.Path(sys.argv[1]).read_text())
print(m["word_count"], m["first_store_retired"], m["entry"])
    } [file join $artifacts metadata.json]]]]
    if {[llength $values] != 3} { error "invalid compiled sentinel metadata tuple" }
    lassign $values words first entry
    foreach value $values {
        if {![string is integer -strict $value]} { error "noninteger ROM metadata" }
    }
    if {$words < 1 || $words > 256 || $first < 0 || $first >= $words || $entry != 0} {
        error "unsupported compiled sentinel ROM bounds/entry"
    }
    if {![file exists [file join $generated modular_system_tick.v]]} {
        error "Generate modular_system_tick RTL with the HLS smoke runner first"
    }
    create_project -force modular_loaded_sentinel [file join $out project] -part xck26-sfvc784-2LV-c
    add_files -norecurse [glob [file join $generated *.v]]
    add_files -norecurse [list [file join $root fpga rtl modular_system_adapter.v] \
                             [file join $root fpga rtl modular_axil_bridge.v] \
                             [file join $root fpga rtl modular_axi_memory.v] \
                             [file join $root fpga rtl modular_program_store.v]]
    add_files -fileset sim_1 -norecurse [file join $root tests rtl modular_loaded_sentinel_tb.sv]
    set_property top modular_system_adapter [get_filesets sources_1]
    set_property top modular_loaded_sentinel_tb [get_filesets sim_1]
    set_property verilog_define [list MODULAR_PROGRAM_WORDS=$words \
        MODULAR_FIRST_STORE_RETIRED=$first MODULAR_ENTRY=$entry] [get_filesets sim_1]
    set_property xsim.simulate.runtime 0ns [get_filesets sim_1]
    # Fresh actual HLS RAM assets and compiled hex, never previous sim copies.
    file mkdir $simdir
    foreach asset [glob -nocomplain [file join $generated *.dat]] {
        file copy -force $asset [file join $simdir [file tail $asset]]
    }
    file copy -force [file join $artifacts modular_sentinel.hex] [file join $simdir modular_sentinel.hex]
    launch_simulation -simset sim_1 -mode behavioral
    foreach instance {{} dut bus_bridge memory_adapter program_store} {
        if {$instance eq ""} { log_wave /modular_loaded_sentinel_tb/* } \
        else { log_wave /modular_loaded_sentinel_tb/$instance/* }
    }
    run all
    if {[get_value -radix unsigned /modular_loaded_sentinel_tb/test_pass] ne "1"} {
        error "test_pass not set (fatal/watchdog/early finish)"
    }
    if {![file exists $marker]} { error "fresh PASS marker missing" }
    set fd [open $marker r]; set text [string trim [read $fd]]; close $fd
    if {$text ne "MODULAR_LOADED_SENTINEL_PASS"} { error "invalid PASS marker" }
    puts "MODULAR_LOADED_SENTINEL_TCL_PASS: actual generated HLS RTL + program store; compiled words=$words first_store_retired=$first entry=$entry; WDB in $simdir"
    close_sim
    close_project
}
if {[catch {qualify $root $out} message options]} {
    puts stderr "MODULAR_LOADED_SENTINEL_TCL_FAIL: $message"
    if {[dict exists $options -errorinfo]} { puts stderr [dict get $options -errorinfo] }
    catch {close_sim}; catch {close_project}
    exit 1
}
exit 0