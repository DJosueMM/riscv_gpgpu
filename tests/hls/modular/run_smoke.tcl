# Isolated csim -> csynth -> Vivado XSim cosim; never rebuilds board IP.
set script_dir [file dirname [file normalize [info script]]]
set repo_root [file normalize "$script_dir/../../.."]
set build_dir "$repo_root/build/modular_smoke"
file mkdir $build_dir
cd $build_dir
foreach unit {stage arbiter lsu core csr router system multi_core} {
    open_project -reset "$build_dir/$unit"
    set_top "modular_${unit}_tick"
    set flags "-I$repo_root/hls/src -I$script_dir -std=c++14"
    if {$unit eq "stage"} { append flags " -DSMOKE_STAGE" }
    if {$unit eq "core"} { append flags " -DCORE_SMOKE_COSIM" }
    if {$unit eq "csr"} { append flags " -DCSR_SMOKE_COSIM" }
    if {$unit eq "stage" || $unit eq "arbiter"} {
        add_files "$script_dir/smoke_tops.cpp" -cflags $flags
        add_files -tb "$script_dir/smoke_tb.cpp" -cflags $flags
    } else {
        add_files "$script_dir/${unit}_smoke_top.cpp" -cflags $flags
        add_files -tb "$script_dir/${unit}_smoke_tb.cpp" -cflags $flags
    }
    open_solution -reset solution1 -flow_target vivado
    set_part xck26-sfvc784-2LV-c
    create_clock -period 10.0 -name clk
    csim_design
    csynth_design
    cosim_design -rtl verilog -tool xsim -trace_level all
    close_project
    puts "PASS: modular $unit csim/csynth/xsim"
}