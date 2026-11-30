# Isolated behavioral qualification only. No shared project/runners modified.
set root [file normalize [file join [file dirname [info script]] ../..]]
set out [file join $root build modular_axil]
file mkdir $out
cd $out

proc qualify {root out} {
    create_project -force modular_axil [file join $out project] -part xck26-sfvc784-2LV-c
    add_files -norecurse [file join $root fpga rtl modular_axil_bridge.v]
    add_files -fileset sim_1 -norecurse [file join $root tests rtl modular_axil_bridge_tb.sv]
    set_property top modular_axil_bridge [get_filesets sources_1]
    set_property top modular_axil_bridge_tb [get_filesets sim_1]
    set_property xsim.simulate.runtime 0ns [get_filesets sim_1]
    set_property xsim.simulate.log_all_signals true [get_filesets sim_1]
    set simdir [file join $out project modular_axil.sim sim_1 behav xsim]
    set marker [file join $simdir modular_axil.PASS]
    # A stale pass from an earlier execution must never qualify this run.
    file delete -force $marker
    launch_simulation -simset sim_1 -mode behavioral
    log_wave -r /*
    run all
    # Some XSim versions return normally to Tcl after $fatal/$finish. Require
    # BOTH an in-memory completion flag and a freshly written exact marker.
    set passed [get_value -radix unsigned /modular_axil_bridge_tb/test_pass]
    if {$passed ne "1"} { error "test_pass is $passed, not 1 (fatal/watchdog/early stop)" }
    if {![file exists $marker]} { error "fresh simulation PASS marker missing" }
    set fd [open $marker r]
    set text [string trim [read $fd]]
    close $fd
    if {$text ne "MODULAR_AXIL_PASS"} { error "invalid PASS marker: $text" }
    close_sim
    puts "MODULAR_AXIL_TCL_PASS: fresh marker and test_pass verified; WDB retained in $simdir"
    close_project
}

if {[catch {qualify $root $out} message options]} {
    puts stderr "MODULAR_AXIL_TCL_FAIL: $message"
    if {[dict exists $options -errorinfo]} { puts stderr [dict get $options -errorinfo] }
    catch {close_sim}
    catch {close_project}
    exit 1
}
exit 0