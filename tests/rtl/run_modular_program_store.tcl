# Standalone experimental store qualification only: no integration or synthesis.
set root [file normalize [file join [file dirname [info script]] ../..]]
set out [file join $root build modular_program_store]
file mkdir $out
cd $out
proc qualify {root out} {
    set simdir [file join $out project modular_program_store.sim sim_1 behav xsim]
    set marker [file join $simdir modular_program_store.PASS]
    # Invalidate old evidence before project creation/compilation can fail.
    file delete -force $marker
    create_project -force modular_program_store [file join $out project] -part xck26-sfvc784-2LV-c
    add_files -norecurse [file join $root fpga rtl modular_program_store.v]
    add_files -fileset sim_1 -norecurse [file join $root tests rtl modular_program_store_tb.sv]
    set_property top modular_program_store [get_filesets sources_1]
    set_property top modular_program_store_tb [get_filesets sim_1]
    set_property xsim.simulate.runtime 0ns [get_filesets sim_1]
    launch_simulation -simset sim_1 -mode behavioral
    log_wave -r /modular_program_store_tb/*
    run all
    if {[get_value -radix unsigned /modular_program_store_tb/test_pass] ne "1"} {
        error "test_pass not set (fatal/watchdog/early finish)"
    }
    if {![file exists $marker]} { error "fresh PASS marker missing" }
    set fd [open $marker r]; set text [string trim [read $fd]]; close $fd
    if {$text ne "MODULAR_PROGRAM_STORE_PASS"} { error "invalid PASS marker" }
    puts "MODULAR_PROGRAM_STORE_TCL_PASS: behavioral simulation only; WDB/logs in $simdir"
    close_sim
    close_project
}
if {[catch {qualify $root $out} message options]} {
    puts stderr "MODULAR_PROGRAM_STORE_TCL_FAIL: $message"
    if {[dict exists $options -errorinfo]} { puts stderr [dict get $options -errorinfo] }
    catch {close_sim}; catch {close_project}
    exit 1
}
exit 0
