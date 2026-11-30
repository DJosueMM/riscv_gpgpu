# Standalone mock-endpoint qualification; no integration/synthesis claim.
set root [file normalize [file join [file dirname [info script]] ../..]]
set out [file join $root build modular_host_backend]
file mkdir $out
cd $out
proc qualify {root out} {
    set simdir [file join $out project modular_host_backend.sim sim_1 behav xsim]
    set marker [file join $simdir modular_host_backend.PASS]
    file delete -force $marker
    create_project -force modular_host_backend [file join $out project] -part xck26-sfvc784-2LV-c
    add_files -norecurse [file join $root fpga rtl modular_host_backend.v]
    add_files -fileset sim_1 -norecurse [file join $root tests rtl modular_host_backend_tb.sv]
    set_property top modular_host_backend [get_filesets sources_1]
    set_property top modular_host_backend_tb [get_filesets sim_1]
    set_property xsim.simulate.runtime 0ns [get_filesets sim_1]
    launch_simulation -simset sim_1 -mode behavioral
    log_wave -r /modular_host_backend_tb/*
    run all
    if {[get_value -radix unsigned /modular_host_backend_tb/test_pass] ne "1"} {
        error "test_pass not set (fatal/watchdog/early finish)"
    }
    if {![file exists $marker]} { error "fresh PASS marker missing" }
    set fd [open $marker r]; set text [string trim [read $fd]]; close $fd
    if {$text ne "MODULAR_HOST_BACKEND_PASS"} { error "invalid PASS marker" }
    puts "MODULAR_HOST_BACKEND_TCL_PASS: standalone behavioral simulation only; WDB/logs in $simdir"
    close_sim
    close_project
}
if {[catch {qualify $root $out} message options]} {
    puts stderr "MODULAR_HOST_BACKEND_TCL_FAIL: $message"
    if {[dict exists $options -errorinfo]} { puts stderr [dict get $options -errorinfo] }
    catch {close_sim}; catch {close_project}
    exit 1
}
exit 0