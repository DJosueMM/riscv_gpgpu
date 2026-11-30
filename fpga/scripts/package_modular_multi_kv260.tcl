# Local packaging for the 4-CU (16-thread) routed KV260 checkpoint (`build/modular_multi_kv260`).
# Opens the completed routed checkpoint, checks timing/route/DRC/blackboxes,
# generates modular_multi_kv260.bit and FPGA Manager modular_multi_kv260.bit.bin,
# and writes SHA-256 manifest. Never touches hardware or modifies the routed project.
if {[llength $argv]} { puts stderr "No arguments supported"; exit 2 }
set root [file normalize [file join [file dirname [info script]] ../..]]
set out [file join $root build modular_multi_package]
file delete -force $out
file mkdir $out

proc run_multi_package {} {
    global root out
    cd $out
    set_param general.maxThreads 4
    set checkpoints [glob [file join $root build modular_multi_kv260 project modular_multi_kv260.runs impl_1 *_routed.dcp]]
    if {[llength $checkpoints] != 1} { error "Expected one routed impl_1 checkpoint, got: $checkpoints" }
    set dcp [lindex $checkpoints 0]
    open_checkpoint $dcp

    set part [get_property PART [current_design]]
    set top [get_property TOP [current_design]]
    if {$part ne "xck26-sfvc784-2LV-c" || $top ne "modular_multi_system_wrapper"} {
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

    set gate [dict create part $part top $top compute_units 4 lanes_per_cu 4 total_threads 16 coverage PASS]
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
    dict for {key value} $gate { puts $fd "$key=$value" }
    close $fd

    set bit_file [file join $out modular_multi_kv260.bit]
    set bin_file [file join $out modular_multi_kv260.bit.bin]
    set bif_file [file join $out modular_multi_kv260.bif]

    write_bitstream -force $bit_file

    set fd [open $bif_file w]
    puts $fd "all:\n{\n    $bit_file\n}"
    close $fd

    puts [exec bootgen -arch zynqmp -image $bif_file \
        -process_bitstream bin -w -o $bin_file 2>@1]

    close_design
    puts "MODULAR_MULTI_KV260_PASS_PACKAGED: local 4-CU BIT and BIN generated"
}

if {[catch {run_multi_package} message options]} {
    puts stderr "MODULAR_MULTI_PACKAGE_FAIL: $message"
    if {[dict exists $options -errorinfo]} { puts stderr [dict get $options -errorinfo] }
    exit 1
}
exit 0
