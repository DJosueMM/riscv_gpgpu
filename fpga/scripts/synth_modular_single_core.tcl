# Non-project, host-neutral OOC qualification of the actual reusable shell.
# Default: synthesis only. Optional Tcl argument: -implement.
# Run under an external 900-second timeout; no board XDC or bitstream.
set implement 0
if {$argc == 1 && [lindex $argv 0] eq "-implement"} {
    set implement 1
} elseif {$argc != 0} {
    puts stderr "Usage: vivado ... -source synth_modular_single_core.tcl ?-tclargs -implement?"
    exit 2
}
set root [file normalize [file join [file dirname [info script]] ../..]]
set out [file join $root build modular_single_core_synth]
file mkdir $out
cd $out
# Invalidate previous evidence before even checking prerequisites. Logs/journals
# are owned by the caller; everything below is owned by this script.
foreach pattern {*.rpt *.dcp *.xdc *.PASS *summary.txt inputs.sha256 sources *.dat} {
    foreach old [glob -nocomplain [file join $out $pattern]] { file delete -force $old }
}
set summary [dict create phase SYNTH_ONLY result IN_PROGRESS synthesis_mode out_of_context top modular_single_core_top \
    part xck26-sfvc784-2LV-c clock_period_ns 10.000 PROGRAM_WORDS 256 \
    BASE_PC 0 MEMORY_BASE_ADDR 0 MEMORY_LIMIT_ADDR 4294967295 \
    parameter_policy {RTL defaults; only PROGRAM_WORDS=256 explicitly supplied} \
    input_delay_max_ns 2.000 input_delay_min_ns 0.500 \
    output_delay_max_ns 2.000 output_delay_min_ns 0.500 \
    external_interfaces {Illustrative synchronous platform contract; not measured board timing; no pins or I/O standards} \
    reset_policy {aresetn intentionally has no input delay; no exceptions; recovery/removal visible but external arrival unqualified} \
    implementation [expr {$implement ? "REQUESTED" : "NOT_RUN"}]]
proc save_summary {{name summary.txt}} {
    global out summary
    set fd [open [file join $out $name] w]
    dict for {key value} $summary { puts $fd "$key=$value" }
    close $fd
}
save_summary
# Generate complete evidence before applying qualification gates. Prefixes keep
# synthesis and routed artifacts distinct, including their summary snapshots.
proc stage_reports {prefix} {
    global out summary
    write_checkpoint -force [file join $out ${prefix}modular_single_core_top.dcp]
    write_xdc -force [file join $out ${prefix}synthesis_constraints.xdc]
    report_utilization -file [file join $out ${prefix}utilization.rpt]
    report_utilization -hierarchical -file [file join $out ${prefix}utilization_hierarchical.rpt]
    report_methodology -file [file join $out ${prefix}methodology.rpt]
    set timing [report_timing_summary -delay_type min_max -report_unconstrained -check_timing_verbose \
        -max_paths 10 -return_string -file [file join $out ${prefix}timing_summary.rpt]]
    # The Design Timing Summary has twelve numeric columns (setup, hold, pulse).
    if {![regexp -line {^\s*(-?[0-9]+\.[0-9]+)\s+(-?[0-9]+\.[0-9]+)\s+([0-9]+)\s+([0-9]+)\s+(-?[0-9]+\.[0-9]+)\s+(-?[0-9]+\.[0-9]+)\s+([0-9]+)\s+([0-9]+)\s+(-?[0-9]+\.[0-9]+)\s+(-?[0-9]+\.[0-9]+)\s+([0-9]+)\s+([0-9]+)\s*$} \
        $timing match wns tns setup_fail setup_total whs ths hold_fail hold_total wpws tpws pulse_fail pulse_total]} {
        # Current Vivado uses twelve columns, including pulse width totals.
        error "Cannot extract Design Timing Summary; inspect ${prefix}timing_summary.rpt"
    }
    foreach key {wns tns setup_fail setup_total whs ths hold_fail hold_total wpws tpws pulse_fail pulse_total} {
        dict set summary ${prefix}${key} [set $key]
    }
    check_timing -verbose -file [file join $out ${prefix}check_timing.rpt]
    set fd [open [file join $out ${prefix}check_timing.rpt] r]; set checks [read $fd]; close $fd
    foreach {check expected} {no_clock 0 constant_clock 0 unconstrained_internal_endpoints 0 no_input_delay 1 no_output_delay 0 multiple_clock 0 generated_clocks 0 loops 0 partial_input_delay 0 partial_output_delay 0 latch_loops 0} {
        if {![regexp [format {checking %s \(([0-9]+)\)} $check] $checks match count]} { error "Missing timing check: $check" }
        dict set summary ${prefix}check_${check} $count
        if {$count != $expected} { error "Unexpected timing check: $check=$count (expected $expected); inspect ${prefix}check_timing.rpt" }
    }
    if {![regexp -line {^aresetn\s*$} $checks]} { error "Expected only asynchronous aresetn to lack an input delay" }
    report_drc -file [file join $out ${prefix}drc.rpt]
    report_clocks -file [file join $out ${prefix}clocks.rpt]
    report_clock_interaction -file [file join $out ${prefix}clock_interaction.rpt]
    report_exceptions -file [file join $out ${prefix}exceptions.rpt]
    set fatal {}
    set findings {}
    foreach violation [get_drc_violations -quiet] {
        lappend findings "[get_property NAME $violation]:[get_property SEVERITY $violation]"
        if {[get_property SEVERITY $violation] eq "Error"} { lappend fatal $violation }
    }
    dict set summary ${prefix}drc_findings $findings
    dict set summary ${prefix}drc_errors $fatal
    set registers [all_registers -clock [get_clocks aclk]]
    dict set summary ${prefix}aclk_registers [llength $registers]
    dict set summary ${prefix}clocks [get_clocks *]
    if {[llength [get_clocks *]] != 1 || ![llength $registers]} { error "Expected one aclk domain and clocked registers" }
    foreach {kind metric} {max setup min hold} {
        set paths [get_timing_paths -from $registers -to $registers -delay_type $kind -max_paths 1 -nworst 1]
        if {[llength $paths] != 1} { error "Missing internal $kind timing path" }
        set path [lindex $paths 0]
        set slack [get_property SLACK $path]
        if {![string is double -strict $slack]} { error "Nonnumeric $kind slack: $slack" }
        foreach property {SLACK DATAPATH_DELAY LOGIC_LEVELS STARTPOINT_PIN ENDPOINT_PIN} {
            dict set summary ${prefix}internal_${metric}_[string tolower $property] [get_property $property $path]
        }
        report_timing -from $registers -to $registers -delay_type $kind -max_paths 10 \
            -path_type full_clock_expanded -file [file join $out ${prefix}internal_reg_to_reg_${kind}.rpt]
    }
    # Device-accounted resources, not raw LUT primitive counts.
    set fd [open [file join $out ${prefix}utilization.rpt] r]; set utilization [read $fd]; close $fd
    foreach {key label} {clb_luts {CLB LUTs\*?} clb_registers {CLB Registers} block_ram_tiles {Block RAM Tile} dsps DSPs bonded_iobs {Bonded IOB}} {
        if {![regexp [format {\| %s +\| +([0-9.]+) +\|} $label] $utilization match count]} { error "Cannot extract $key" }
        dict set summary ${prefix}${key} $count
    }
    foreach {key filter} {bram18_primitives {REF_NAME =~ RAMB18*} bram36_primitives {REF_NAME =~ RAMB36*}} {
        dict set summary ${prefix}${key} [llength [get_cells -quiet -hierarchical -filter $filter]]
    }
    save_summary
}
proc qualify {} {
    global root out summary implement
    set summary_tool [version -short]
    dict set summary vivado_version $summary_tool
    set_param general.maxThreads 4
    set generated [file join $root build modular_smoke system solution1 syn verilog]
    set checker [file join $root scripts modular_rtl_manifest.py]
    # Do not load Vivado's bundled Python/shared libraries into host Python.
    puts [exec env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I $checker --check]
    set physical {}
    foreach name {modular_axil_bridge modular_host_backend modular_system_adapter modular_program_store modular_axi_memory modular_single_core_top} {
        set path [file join $root fpga rtl ${name}.v]
        if {![file isfile $path]} { error "Missing physical RTL: $path" }
        lappend physical $path
    }
    set verilog [lsort [glob [file join $generated *.v]]]
    set data [lsort [glob -nocomplain [file join $generated *.dat]]]
    file mkdir [file join $out sources generated] [file join $out sources physical]
    foreach path $verilog { file copy $path [file join $out sources generated [file tail $path]] }
    foreach path $physical { file copy $path [file join $out sources physical [file tail $path]] }
    foreach path $data {
        # Generated $readmemh("./...dat", ...) resolves from the working dir.
        file copy $path [file join $out [file tail $path]]
    }
    file copy [file join $root build modular_smoke system rtl_manifest.json] [file join $out sources rtl_manifest.json]
    # Capture exact staged input bytes and verify copies against checked sources.
    set hashes [exec env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I -c {
import hashlib, pathlib, sys
root, out = map(pathlib.Path, sys.argv[1:])
for p in sorted((out / 'sources').rglob('*')) + sorted(out.glob('*.dat')):
    if not p.is_file():
        continue
    rel = p.relative_to(out)
    if p.suffix == '.dat':
        original = root / 'build/modular_smoke/system/solution1/syn/verilog' / p.name
    elif p.parent.name == 'generated':
        original = root / 'build/modular_smoke/system/solution1/syn/verilog' / p.name
    elif p.parent.name == 'physical':
        original = root / 'fpga/rtl' / p.name
    else:
        original = root / 'build/modular_smoke/system/rtl_manifest.json'
    payload = p.read_bytes()
    if payload != original.read_bytes():
        raise SystemExit('Input changed during staging: ' + str(original))
    print(hashlib.sha256(payload).hexdigest(), str(rel))
for rel in ('fpga/scripts/synth_modular_single_core.tcl', 'scripts/modular_rtl_manifest.py'):
    print(hashlib.sha256((root / rel).read_bytes()).hexdigest(), 'repo:' + rel)
    } $root $out]
    set fd [open [file join $out inputs.sha256] w]; puts $fd $hashes; close $fd
    puts [exec env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I $checker --check]
    dict set summary generated_verilog_files [llength $verilog]
    dict set summary generated_dat_files [llength $data]
    dict set summary physical_verilog_files [llength $physical]
    save_summary
    read_verilog [lsort [glob [file join $out sources generated *.v]]]
    foreach path $physical { read_verilog [file join $out sources physical [file tail $path]] }
    # Preserve real instance boundaries so missing/pruned core is a hard failure.
    synth_design -mode out_of_context -top modular_single_core_top -part xck26-sfvc784-2LV-c \
        -flatten_hierarchy none -generic PROGRAM_WORDS=256
    create_clock -name aclk -period 10.000 [get_ports aclk]
    set data_inputs [get_ports -filter {DIRECTION == IN && NAME != aclk && NAME != aresetn}]
    set outputs [get_ports -filter {DIRECTION == OUT}]
    set_input_delay -clock aclk -max 2.000 $data_inputs
    set_input_delay -clock aclk -min 0.500 $data_inputs
    set_output_delay -clock aclk -max 2.000 $outputs
    set_output_delay -clock aclk -min 0.500 $outputs
    dict set summary budgeted_input_bits [llength $data_inputs]
    dict set summary budgeted_output_bits [llength $outputs]
    stage_reports ""

    set ports [get_ports *]
    set logical {}
    foreach port $ports { lappend logical [regsub {\[[0-9]+\]$} $port {}] }
    dict set summary port_bits [llength $ports]
    dict set summary logical_ports [llength [lsort -unique $logical]]
    set blackboxes [get_cells -quiet -hierarchical -filter {IS_BLACKBOX == 1}]
    dict set summary blackboxes [llength $blackboxes]
    set core [get_cells -quiet system_adapter/core]
    set core_leaves [get_cells -quiet -hierarchical -filter {NAME =~ system_adapter/core/* && IS_PRIMITIVE == 1}]
    dict set summary core_primitive_cells [llength $core_leaves]
    dict set summary lut_primitives [llength [get_cells -quiet -hierarchical -filter {IS_PRIMITIVE == 1 && REF_NAME =~ LUT*}]]
    dict set summary ff_primitives [llength [get_cells -quiet -hierarchical -filter {IS_PRIMITIVE == 1 && REF_NAME =~ FD*}]]
    set bram18 [llength [get_cells -quiet -hierarchical -filter {REF_NAME =~ RAMB18*}]]
    set bram36 [llength [get_cells -quiet -hierarchical -filter {REF_NAME =~ RAMB36*}]]
    dict set summary bram18_primitives $bram18
    dict set summary bram36_primitives $bram36
    dict set summary bram_36k_tile_equivalents [expr {$bram36 + 0.5 * $bram18}]
    save_summary
    if {[llength $blackboxes]} { error "Black boxes: $blackboxes" }
    # Vivado get_ports enumerates bus bits: 63 ANSI declarations, 554 bits.
    if {[llength $ports] != 554 || [dict get $summary logical_ports] != 63} { error "Top port contract changed or empty" }
    if {[llength $core] != 1 || ![llength $core_leaves]} { error "Actual generated core absent or pruned" }
    if {[llength [dict get $summary drc_errors]]} { error "Synthesis DRC errors: [dict get $summary drc_errors]" }
    dict set summary synthesis_status PASS
    dict set summary internal_setup_status DIAGNOSTIC_SYNTH_ESTIMATE_ONLY
    dict set summary internal_hold_status DIAGNOSTIC_SYNTH_ESTIMATE_ONLY
    dict set summary timing_closure NOT_ESTABLISHED_SYNTH_ONLY
    dict set summary result PASS_SYNTH_ONLY
    save_summary synthesis_summary.txt
    save_summary
    if {$implement} {
        dict set summary phase ROUTED_OOC
        dict set summary result IN_PROGRESS
        dict set summary implementation IN_PROGRESS
        save_summary
        opt_design
        write_checkpoint -force [file join $out optimized_modular_single_core_top.dcp]
        place_design
        write_checkpoint -force [file join $out placed_modular_single_core_top.dcp]
        phys_opt_design
        write_checkpoint -force [file join $out physical_opt_modular_single_core_top.dcp]
        route_design
        dict set summary implementation ROUTED
        stage_reports routed_
        set route_report [report_route_status -return_string -file [file join $out routed_route_status.rpt]]
        foreach {key label} {routable_nets {routable nets} fully_routed_nets {fully routed nets} routing_errors {nets with routing errors}} {
            if {![regexp [format {# of %s\.+\s*:\s*([0-9]+)} $label] $route_report match count]} { error "Missing route status: $label" }
            dict set summary routed_${key} $count
        }
        dict set summary result FAIL
        dict set summary timing_closure NOT_ESTABLISHED
        save_summary routed_summary.txt
        save_summary
        if {[dict get $summary routed_routable_nets] == 0 ||
            [dict get $summary routed_routable_nets] != [dict get $summary routed_fully_routed_nets] ||
            [dict get $summary routed_routing_errors] != 0} { error "Design not fully routed; inspect routed_route_status.rpt" }
        if {[llength [dict get $summary routed_drc_errors]]} { error "Routed DRC errors: [dict get $summary routed_drc_errors]" }
        foreach key {routed_internal_setup_slack routed_internal_hold_slack routed_wns routed_whs routed_wpws} {
            if {[dict get $summary $key] < 0} { error "Routed timing failed: $key=[dict get $summary $key]ns; inspect routed timing/path reports" }
        }
        dict set summary result PASS_ROUTED_OOC
        dict set summary timing_closure PASS_OOC_ILLUSTRATIVE_CONTRACT_NOT_BOARD
        save_summary routed_summary.txt
    }
    save_summary
    set result [dict get $summary result]
    set fd [open [file join $out ${result}.PASS] w]
    puts $fd $result; close $fd
    puts "MODULAR_SINGLE_CORE_SYNTH_PASS: $result; illustrative platform I/O budgets, not board qualification"
}
if {[catch {qualify} message options]} {
    dict set summary result FAIL
    dict set summary failure $message
    save_summary
    if {[dict get $summary phase] eq "ROUTED_OOC"} {
        save_summary routed_summary.txt
    } else {
        save_summary synthesis_summary.txt
    }
    puts stderr "MODULAR_SINGLE_CORE_SYNTH_FAIL: $message"
    if {[dict exists $options -errorinfo]} { puts stderr [dict get $options -errorinfo] }
    exit 1
}
exit 0