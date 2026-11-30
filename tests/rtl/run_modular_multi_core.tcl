# 4-Compute-Unit (4-CU) connected KV260 wrapper + shell + generated HLS IP XSim runner.
set root [file normalize [file join [file dirname [info script]] ../..]]
set out [file join $root build modular_multi_core_sim]
file mkdir $out
cd $out

proc qualify {root out} {
    set generated [file join $root build modular_smoke multi_core solution1 syn verilog]
    set cuda_ptx_dir [file join $root build modular_cuda_32]
    set cuda_rv32_dir [file join $root build modular_cuda_rv32]
    set simdir [file join $out project modular_multi_core.sim sim_1 behav xsim]
    set marker [file join $simdir modular_multi_core.PASS]
    file delete -force $marker

    # Ensure compiled CUDA vector_add.hex exists
    if {![file isfile [file join $cuda_rv32_dir vector_add.hex]]} {
        puts [exec env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I \
            [file join $root scripts build_modular_cuda.py] \
            --address-bits 32 --output-dir $cuda_ptx_dir]
        puts [exec env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I \
            [file join $root scripts build_modular_cuda_rv32.py] \
            [file join $cuda_ptx_dir vector_add.ptx] --output-dir $cuda_rv32_dir]
    }

    if {![file isfile [file join $generated modular_multi_core_tick.v]]} {
        error "Generate modular_multi_core_tick RTL first in $generated"
    }

    set physical [list \
        modular_multi_kv260_wrapper.v \
        modular_multi_core_top.v \
        modular_multi_core_adapter.v \
        modular_axil_bridge.v \
        modular_axi_memory.v \
        modular_program_store.v \
        modular_host_backend.v]
    foreach source $physical {
        if {![file isfile [file join $root fpga rtl $source]]} {
            error "missing physical RTL: $source"
        }
    }

    file delete -force [file join $out project]
    create_project -force modular_multi_core [file join $out project] -part xck26-sfvc784-2LV-c

    set staged [file join $out project generated]
    file mkdir $staged
    foreach asset [concat [glob [file join $generated *.v]] [glob -nocomplain [file join $generated *.dat]]] {
        file copy -force $asset [file join $staged [file tail $asset]]
    }

    add_files -norecurse [glob [file join $staged *.v]]
    foreach source $physical {
        add_files -norecurse [file join $root fpga rtl $source]
    }
    add_files -fileset sim_1 -norecurse [file join $root tests rtl modular_multi_core_tb.sv]

    set_property top modular_multi_kv260_wrapper [get_filesets sources_1]
    set_property top modular_multi_core_tb [get_filesets sim_1]
    set_property xsim.simulate.runtime 0ns [get_filesets sim_1]

    file mkdir $simdir
    foreach asset [glob -nocomplain [file join $staged *.dat]] {
        file copy -force $asset [file join $simdir [file tail $asset]]
    }
    file copy -force [file join $cuda_rv32_dir vector_add.hex] [file join $simdir vector_add.hex]

    launch_simulation -simset sim_1 -mode behavioral
    run all

    if {[get_value -radix unsigned /modular_multi_core_tb/test_pass] ne "1"} {
        error "test_pass not set (fatal/watchdog/early finish)"
    }
    if {![file isfile $marker]} {
        error "fresh PASS marker missing"
    }
    set fd [open $marker r]
    set text [string trim [read $fd]]
    close $fd
    if {$text ne "MODULAR_MULTI_CORE_PASS"} {
        error "invalid PASS marker: $text"
    }
    puts "MODULAR_MULTI_CORE_TCL_PASS: 4-CU modular_multi_kv260_wrapper + shell + generated HLS IP passed 16-thread sentinel & 16-thread compiled CUDA vector_add"
    close_sim
    close_project
}

if {[catch {qualify $root $out} message options]} {
    puts stderr "MODULAR_MULTI_CORE_TCL_FAIL: $message"
    if {[dict exists $options -errorinfo]} {
        puts stderr [dict get $options -errorinfo]
    }
    catch {close_sim}
    catch {close_project}
    exit 1
}
exit 0
