# Kria Deployment Report

- Date: 2026-09-07 00:00 UTC
- Source commit: `fc2703867056e2d06cff69bef3dc0feeb5f00b22`
- Source tree: DIRTY
- Board: ubuntu@kria
- Model: ZynqMP KV260 revB
- Kernel: Linux kria 5.15.0-1027-xilinx-zynqmp #31-Ubuntu SMP Wed Feb 21 04:33:09 UTC 2024 aarch64 aarch64 aarch64 GNU/Linux
- Command line:  root=LABEL=writable rootwait earlycon console=ttyPS1,115200 console=tty1 clk_ignore_unused uio_pdrv_genirq.of_id=generic-uio xilinx_tsn_ep.st_pcp=4 cma=1000M 
- Bitstream: gpgpu_system_wrapper.bit.bin
- Bitstream SHA-256: `bc57970e19d00e2d192a7c5d4d9b17c4f35eccb56960f1b8a64fdecedbf88835`
- Kernel ELF: kria_sentinel_multi_nomem_ddr.elf
- Kernel SHA-256: `a2a5cf889fea24371eeb9b8f35876c233a0780db6e1293c95af04d6a4277dd78`
- Test: kria_first_kernel_test
- Test SHA-256: `e1821840edb4c1cf8a1a23e9b68451aa3ecc41d7a61a34d04f0ca533ac9ba3c4`
- Hardware metadata: gpgpu_system.hwh
- Hardware metadata SHA-256: `5cf1a53d24da6a68f2654a11bc7295f27315d22288a5f837ae7fb59523312261`
- Required marker: `PASS: KRIA_FIRST_KERNEL`
- Result: **FAILED**

## Test output

```
Time taken to load BIN is 136.000000 Milli Seconds
BIN FILE loaded through FPGA manager successfully
KRIA_FIRST_KERNEL region=ddr physical_base=0x60000000 result_offset=0x00010000
mapped scheduler-control [0xa0000000,0xa0001000)
mapped scheduler-pointers [0xa0010000,0xa0011000)
mapped memory-control [0xa0020000,0xa0021000)
mapped scheduler-status [0xa0030000,0xa0031000)
mapped ddr [0x60000000,0x64000000)
PT_LOAD vaddr=0x60000000 filesz=20 memsz=20 readback=OK
program=0x60000000 words=5 regs=0x60100000 result=0x60010000 poison=0xdeadbeef
control after launch scheduler_ap=0x00000001 start_r=0x00000001 memory_ap=0x00000081 status=0x0989fff2
status ready_seen=0 busy_seen=0 done=1 fault=0 elapsed_ms=1 actual=0xdeadbeef final_status=0x0989fff2
FAIL: KRIA_FIRST_KERNEL expected=0x47504750 actual=0xdeadbeef done=1 fault=0
Connection to 192.168.0.83 closed.
```
