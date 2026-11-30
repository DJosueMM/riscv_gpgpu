# Standalone bounded behavioral flow, matching the modular AXI bridge runner.
set root [file normalize [file join [file dirname [info script]] ../..]]
set out [file join $root build modular_tick_adapter]
file mkdir $out
cd $out

proc qualify {root out} {
    create_project -force modular_tick_adapter [file join $out project] -part xck26-sfvc784-2LV-c
    add_files -norecurse [file join $root fpga rtl modular_tick_adapter.v]
    add_files -fileset sim_1 -norecurse [file join $root tests rtl modular_tick_adapter_tb.sv]
    set_property top modular_tick_adapter [get_filesets sources_1]
    set_property top modular_tick_adapter_tb [get_filesets sim_1]
    set_property xsim.simulate.runtime 0ns [get_filesets sim_1]
    set_property xsim.simulate.log_all_signals true [get_filesets sim_1]
    set simdir [file join $out project modular_tick_adapter.sim sim_1 behav xsim]
    set marker [file join $simdir modular_tick_adapter.PASS]
    file delete -force $marker
    launch_simulation -simset sim_1 -mode behavioral
    log_wave -r /*
    run all
    set passed [get_value -radix unsigned /modular_tick_adapter_tb/test_pass]
    if {$passed ne "1"} { error "test_pass is $passed, not 1 (fatal/watchdog/early stop)" }
    if {![file exists $marker]} { error "fresh simulation PASS marker missing" }
    set fd [open $marker r]
    set text [string trim [read $fd]]
    close $fd
    if {$text ne "MODULAR_TICK_ADAPTER_PASS"} { error "invalid PASS marker: $text" }
    close_sim
    puts "MODULAR_TICK_ADAPTER_TCL_PASS: fresh marker and test_pass verified; WDB retained in $simdir"
    close_project
}

if {[catch {qualify $root $out} message options]} {
    puts stderr "MODULAR_TICK_ADAPTER_TCL_FAIL: $message"
    if {[dict exists $options -errorinfo]} { puts stderr [dict get $options -errorinfo] }
    catch {close_sim}
    catch {close_project}
    exit 1
}
exit 0