# Isolated board-wrapper sentinel qualification. Inputs are CHECKED, never built.
set root [file normalize [file join [file dirname [info script]] ../..]]
set out [file join $root build modular_kv260_sentinel]
file mkdir $out
cd $out
proc qualify {root out} {
    set generated [file join $root build modular_smoke system solution1 syn verilog]
    set artifacts [file join $root build modular_sentinel_ddr]
    set simdir [file join $out project modular_kv260_sentinel.sim sim_1 behav xsim]
    set marker [file join $simdir modular_kv260_sentinel.PASS]
    # Invalidate success BEFORE prerequisites, including on failed --check.
    file delete -force $marker
    puts [exec env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I \
        [file join $root scripts build_modular_sentinel.py] \
        --output-dir $artifacts --data-base 0x60000000 \
        --compiler /usr/bin/clang --linker /usr/bin/ld.lld --check]
    puts [exec env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I \
        [file join $root scripts modular_rtl_manifest.py] --check]
    set values [split [string trim [exec env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I -c {
import json, pathlib, sys
m = json.loads(pathlib.Path(sys.argv[1]).read_text())
assert m["data_base"] == 0x60000000
assert m["memory_addresses"] == [0x60000000, 0x60000004]
assert m["lanes"] == 4 and m["expected_value"] == 0x1123
assert m["expected_memory_requests"] == m["expected_memory_responses"] == 12
assert m["instruction_count"] == m["retired_count"] == m["word_count"]
print(m["word_count"], m["first_store_retired"], m["entry"], m["data_base"])
    } [file join $artifacts metadata.json]]]]
    if {[llength $values] != 4} { error "invalid compiled DDR sentinel metadata tuple" }
    lassign $values words first entry base
    foreach value $values {
        if {![string is integer -strict $value]} { error "noninteger ROM metadata" }
    }
    if {$words < 1 || $words > 256 || $first < 0 || $first >= $words ||
        $entry != 0 || $base != 0x60000000} {
        error "unsupported compiled sentinel bounds/entry/data base"
    }
    if {![file isfile [file join $generated modular_system_tick.v]]} {
        error "Generate modular_system_tick RTL with the HLS smoke runner first"
    }
    set physical [list modular_kv260_wrapper.v modular_single_core_top.v \
        modular_system_adapter.v modular_axil_bridge.v modular_axi_memory.v \
        modular_program_store.v modular_host_backend.v]
    foreach source $physical {
        if {![file isfile [file join $root fpga rtl $source]]} { error "missing physical RTL: $source" }
    }
    file delete -force [file join $out project]
    create_project -force modular_kv260_sentinel [file join $out project] -part xck26-sfvc784-2LV-c
    # Fresh checked HLS RTL + .dat; runtime-relative .dat also staged for XSim.
    set staged [file join $out project generated]
    file mkdir $staged
    foreach asset [concat [glob [file join $generated *.v]] [glob -nocomplain [file join $generated *.dat]]] {
        file copy -force $asset [file join $staged [file tail $asset]]
    }
    add_files -norecurse [glob [file join $staged *.v]]
    foreach source $physical { add_files -norecurse [file join $root fpga rtl $source] }
    add_files -fileset sim_1 -norecurse [file join $root tests rtl modular_kv260_sentinel_tb.sv]
    set_property top modular_kv260_wrapper [get_filesets sources_1]
    set_property top modular_kv260_sentinel_tb [get_filesets sim_1]
    set_property verilog_define [list MODULAR_PROGRAM_WORDS=$words \
        MODULAR_FIRST_STORE_RETIRED=$first MODULAR_ENTRY=$entry \
        MODULAR_DATA_BASE=$base] [get_filesets sim_1]
    set_property xsim.simulate.runtime 0ns [get_filesets sim_1]
    file mkdir $simdir
    foreach asset [glob -nocomplain [file join $staged *.dat]] {
        file copy -force $asset [file join $simdir [file tail $asset]]
    }
    # Host stimulus/scoreboard file, NOT direct instruction-RAM initialization.
    file copy -force [file join $artifacts modular_sentinel.hex] [file join $simdir modular_sentinel.hex]
    launch_simulation -simset sim_1 -mode behavioral
    foreach instance {{} top top/shell top/shell/system_adapter top/shell/bus_bridge top/shell/host_backend top/shell/memory_adapter top/shell/program_store} {
        if {$instance eq ""} { log_wave /modular_kv260_sentinel_tb/* } \
        else { log_wave /modular_kv260_sentinel_tb/$instance/* }
    }
    run all
    if {[get_value -radix unsigned /modular_kv260_sentinel_tb/test_pass] ne "1"} {
        error "test_pass not set (fatal/watchdog/early finish)"
    }
    if {![file isfile $marker]} { error "fresh PASS marker missing" }
    set fd [open $marker r]; set text [string trim [read $fd]]; close $fd
    if {$text ne "MODULAR_KV260_SENTINEL_PASS"} { error "invalid PASS marker" }
    puts "MODULAR_KV260_SENTINEL_TCL_PASS: actual modular_kv260_wrapper + shell + generated HLS RTL; compiled words=$words first_store_retired=$first entry=$entry data_base=$base; WDB in $simdir"
    close_sim
    close_project
}
if {[catch {qualify $root $out} message options]} {
    puts stderr "MODULAR_KV260_SENTINEL_TCL_FAIL: $message"
    if {[dict exists $options -errorinfo]} { puts stderr [dict get $options -errorinfo] }
    catch {close_sim}; catch {close_project}
    exit 1
}
exit 0