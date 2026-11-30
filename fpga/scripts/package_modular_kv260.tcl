# Local packaging only: open the completed routed checkpoint, never synthesize,
# route, open hardware manager, contact a board, or modify the routed project.
if {[llength $argv]} { puts stderr "No arguments supported"; exit 2 }
set root [file normalize [file join [file dirname [info script]] ../..]]
set out [file join $root build modular_package]
set helper [file join $root scripts package_modular_kv260.py]
proc python_check {mode} {
    global helper root
    puts [exec env -u LD_LIBRARY_PATH -u LD_PRELOAD -u PYTHONPATH -u PYTHONHOME \
        /usr/bin/python3 -B -I $helper $mode --root $root 2>@1]
}
proc run_package {} {
    global root out
    python_check --prepare
    cd $out
    set_param general.maxThreads 4
    set checkpoints [glob [file join $root build modular_kv260 project modular_kv260.runs impl_1 *_routed.dcp]]
    if {[llength $checkpoints] != 1} { error "Expected one routed impl_1 checkpoint" }
    open_checkpoint [lindex $checkpoints 0]
    set part [get_property PART [current_design]]
    # NAME is a checkpoint-session label; TOP is the actual netlist top.
    set top [get_property TOP [current_design]]
    if {$part ne "xck26-sfvc784-2LV-c" || $top ne "modular_system_wrapper"} {
        error "Unexpected checkpoint part/top: $part / $top"
    }
    report_timing_summary -delay_type min_max -report_unconstrained -file [file join $out timing.rpt]
    check_timing -verbose -file [file join $out check_timing.rpt]
    set fd [open [file join $out check_timing.rpt] r]; set checks [read $fd]; close $fd
    foreach check {no_clock constant_clock pulse_width_clock unconstrained_internal_endpoints no_input_delay no_output_delay multiple_clock generated_clocks loops partial_input_delay partial_output_delay latch_loops} {
        set matches [regexp -all -inline [format {checking %s \(([0-9]+)\)} $check] $checks]
        if {![llength $matches]} { error "Missing timing coverage category: $check" }
        foreach {match count} $matches {
            if {$count != 0} { error "Timing coverage gate failed: $check" }
        }
    }
    set gate [dict create part $part top $top coverage PASS]
    foreach {kind metric} {max WNS min WHS} {
        set paths [get_timing_paths -delay_type $kind -max_paths 1]
        if {[llength $paths] != 1} { error "Missing $metric timing path" }
        set slack [get_property SLACK [lindex $paths 0]]
        if {![string is double -strict $slack] || !($slack >= 0 && $slack < 1e9)} { error "$metric failed: $slack" }
        dict set gate $metric $slack
    }
    set route [report_route_status -return_string -file [file join $out route_status.rpt]]
    foreach {key label} {routable_nets {routable nets} fully_routed_nets {fully routed nets} routing_errors {nets with routing errors}} {
        if {![regexp [format {# of %s\.+\s*:\s*([0-9]+)} $label] $route match count]} { error "Missing route status: $label" }
        dict set gate $key $count
    }
    if {[dict get $gate routable_nets] == 0 ||
        [dict get $gate routable_nets] != [dict get $gate fully_routed_nets] ||
        [dict get $gate routing_errors] != 0} { error "Incomplete route" }
    report_drc -file [file join $out drc.rpt]
    set errors 0
    set violations [get_drc_violations -quiet]
    foreach violation $violations {
        if {[get_property SEVERITY $violation] eq "Error"} { incr errors }
    }
    dict set gate drc_errors $errors
    dict set gate drc_findings [llength $violations]
    set boxes [llength [get_cells -quiet -hierarchical -filter {IS_BLACKBOX == 1}]]
    dict set gate blackboxes $boxes
    if {$errors || $boxes} { error "DRC errors=$errors blackboxes=$boxes" }
    report_utilization -file [file join $out utilization.rpt]
    report_clocks -file [file join $out clocks.rpt]
    set fd [open [file join $out gates.txt] w]
    dict for {key value} $gate { puts $fd "$key=$value" }; close $fd
    write_bitstream -force [file join $out modular_kv260.bit]
    # No XSA export: not needed for this local artifact and no extra license assumed.
    puts [exec bootgen -arch zynqmp -image [file join $out modular_kv260.bif] \
        -process_bitstream bin -w -o [file join $out modular_kv260.bit.bin] 2>@1]
    python_check --finalize
    python_check --check
    close_design
    puts "MODULAR_KV260_PASS_PACKAGED: local only; runtime approval=false"
}
if {[catch {run_package} message options]} {
    puts stderr "MODULAR_PACKAGE_FAIL: $message"
    if {[dict exists $options -errorinfo]} { puts stderr [dict get $options -errorinfo] }
    exit 1
}
exit 0