// ============================================================================
// rv32im_kernels.cu — Freestanding RV32IM + SW.COND + Sub-Word CUDA Kernels
//                     for the 4-Compute-Unit (16-Thread) RISC-V GPGPU
// ============================================================================
// Showcases:
//   - P1: 1024-word Program Store capacity
//   - P2: Native hardware RV32M integer multiply/divide/remainder
//         (MUL, MULH, MULHU, DIV, DIVU, REM, REMU)
//   - P3: Per-lane predicated global store SW.COND (0x2B, funct3=2) via
//         PTX `@%p st.global.u32` (eliminating inactive-lane RMW races)
//   - P7: Sub-word scalar/global sign/zero extension (`cvt.*`, `ld.param.s16`)
//
// Compile with:
//   python3 scripts/compile_cuda_to_rv32.py cuda_demo/rv32im_kernels.cu \
//       --march rv32im --all-kernels -o build/cuda_fpga_run

#if !defined(__CUDA_ARCH__)
  #define __global__
  #define __device__
#else
  #define __global__ __attribute__((global))
  #define __device__ __attribute__((device))
#endif

#if defined(__CUDA_ARCH__)
__device__ __attribute__((always_inline)) unsigned int __rv_tid_x() {
    unsigned int r;
    asm("mov.u32 %0, %%tid.x;" : "=r"(r));
    return r;
}
__device__ __attribute__((always_inline)) unsigned int __rv_ctaid_x() {
    unsigned int r;
    asm("mov.u32 %0, %%ctaid.x;" : "=r"(r));
    return r;
}
__device__ __attribute__((always_inline)) unsigned int __rv_ntid_x() {
    unsigned int r;
    asm("mov.u32 %0, %%ntid.x;" : "=r"(r));
    return r;
}
__device__ __attribute__((always_inline)) void __rv_pred_store_u32(
    unsigned int cond_nonzero,
    unsigned int* addr,
    unsigned int val)
{
    asm volatile(
        "setp.ne.u32 %%p_st0, %0, 0;\n\t"
        "@%%p_st0 st.global.u32 [%1], %2;"
        :
        : "r"(cond_nonzero), "r"(addr), "r"(val)
        : "memory"
    );
}
#else
inline unsigned int __rv_tid_x()   { return 0; }
inline unsigned int __rv_ctaid_x() { return 0; }
inline unsigned int __rv_ntid_x()  { return 16; }
inline void __rv_pred_store_u32(unsigned int cond_nonzero, unsigned int* addr, unsigned int val) {
    if (cond_nonzero != 0u) {
        *addr = val;
    }
}
#endif

// ----------------------------------------------------------------------------
// 1. `rv32im_int32_gemv_row`
//    4-tap dense integer matrix-vector dot-product / row accumulation using
//    dynamic `a[i] * x[i]` (`MUL` / `MAD.LO`) and signed 16-bit `alpha_s16`
//    (`P7` `ld.param.s16` / `cvt`) across a 64-element multi-block launch:
//      y_out[i] = (a0[i]*x0[i] + a1[i]*x1[i] + a2[i]*x2[i] + a3[i]*x3[i]) * (int)alpha_s16 + bias[i]
// ----------------------------------------------------------------------------
extern "C" __global__ void rv32im_int32_gemv_row(
    const int* __restrict__ a0,
    const int* __restrict__ x0,
    const int* __restrict__ a1,
    const int* __restrict__ x1,
    const int* __restrict__ a2,
    const int* __restrict__ x2,
    const int* __restrict__ a3,
    const int* __restrict__ x3,
    const int* __restrict__ bias,
    int* __restrict__ y_out,
    short alpha_s16,
    unsigned int n)
{
    unsigned int i = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    if (i < n) {
        int dot = a0[i] * x0[i]
                + a1[i] * x1[i]
                + a2[i] * x2[i]
                + a3[i] * x3[i];
        int alpha = (int)alpha_s16;
        y_out[i] = dot * alpha + bias[i];
    }
}

// ----------------------------------------------------------------------------
// 2. `rv32im_euclidean_knn_3d`
//    True 3D Euclidean squared distance (`dx*dx + dy*dy + dz*dz`) using native
//    RV32M `MUL` instructions (replacing L1 Manhattan approximations).
// ----------------------------------------------------------------------------
extern "C" __global__ void rv32im_euclidean_knn_3d(
    const int* __restrict__ px,
    const int* __restrict__ py,
    const int* __restrict__ pz,
    int* __restrict__ dist2_out,
    int qx,
    int qy,
    int qz,
    unsigned int n)
{
    unsigned int i = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    if (i < n) {
        int dx = px[i] - qx;
        int dy = py[i] - qy;
        int dz = pz[i] - qz;
        dist2_out[i] = dx * dx + dy * dy + dz * dz;
    }
}

// ----------------------------------------------------------------------------
// 3. `rv32im_hash_divrem_mix`
//    Exercises signed and unsigned RV32M integer division (`DIV`, `DIVU`),
//    remainder (`REM`, `REMU`), and dynamic multiplication (`MUL`) across 64
//    elements in a single launch.
// ----------------------------------------------------------------------------
extern "C" __global__ void rv32im_hash_divrem_mix(
    const int* __restrict__ in_s32,
    const int* __restrict__ div_s32,
    const unsigned int* __restrict__ in_u32,
    const unsigned int* __restrict__ div_u32,
    int* __restrict__ out_sdiv,
    int* __restrict__ out_srem,
    unsigned int* __restrict__ out_udiv,
    unsigned int* __restrict__ out_urem,
    unsigned int* __restrict__ out_mix,
    unsigned int n)
{
    unsigned int i = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    if (i < n) {
        int sv = in_s32[i];
        int sd = div_s32[i];
        unsigned int uv = in_u32[i];
        unsigned int ud = div_u32[i];

        int sq = sv / sd;
        int sr = (sv * 3) % (sd + 1);
        unsigned int uq = uv / ud;
        unsigned int ur = (uv * 5u) % (ud + 3u);

        out_sdiv[i] = sq;
        out_srem[i] = sr;
        out_udiv[i] = uq;
        out_urem[i] = ur;
        out_mix[i]  = ((unsigned int)(sq * sr) ^ (uq * ur)) + (uv * 2654435761u);
    }
}

// ----------------------------------------------------------------------------
// 4. `rv32im_bfs_predicated_push`
//    True multi-edge BFS frontier expansion using inline PTX predicated stores
//    (`@%p st.global.u32`) lowered to `SW.COND` (`0x2B, f3=2`).
//    Inactive nodes/edges perform a hardware no-op store (address masked to 0),
//    completely eliminating Read-Modify-Write races even when multiple active
//    or inactive threads point to the same neighbor!
// ----------------------------------------------------------------------------
extern "C" __global__ void rv32im_bfs_predicated_push(
    const unsigned int* __restrict__ edge0,
    const unsigned int* __restrict__ edge1,
    unsigned int* __restrict__ mask,
    unsigned int* __restrict__ updating_mask,
    const unsigned int* __restrict__ visited,
    unsigned int* __restrict__ cost,
    unsigned int n_nodes)
{
    unsigned int i = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    if (i < n_nodes) {
        asm volatile(".reg .pred %p_st<2>;");
        unsigned int m = mask[i];
        __rv_pred_store_u32(m, &mask[i], 0u);
        unsigned int c_next = cost[i] + 1u;

        unsigned int e0 = edge0[i];
        unsigned int act0 = (m != 0u) & (visited[e0] == 0u);
        __rv_pred_store_u32(act0, &cost[e0], c_next);
        __rv_pred_store_u32(act0, &updating_mask[e0], 1u);

        unsigned int e1 = edge1[i];
        unsigned int act1 = (m != 0u) & (visited[e1] == 0u);
        __rv_pred_store_u32(act1, &cost[e1], c_next);
        __rv_pred_store_u32(act1, &updating_mask[e1], 1u);
    }
}

#if defined(__CUDA_ARCH__)
__device__ __attribute__((always_inline)) unsigned int __rv_tid_y() {
    unsigned int r;
    asm("mov.u32 %0, %%tid.y;" : "=r"(r));
    return r;
}
__device__ __attribute__((always_inline)) unsigned int __rv_ctaid_y() {
    unsigned int r;
    asm("mov.u32 %0, %%ctaid.y;" : "=r"(r));
    return r;
}
__device__ __attribute__((always_inline)) unsigned int __rv_ntid_y() {
    unsigned int r;
    asm("mov.u32 %0, %%ntid.y;" : "=r"(r));
    return r;
}
#else
inline unsigned int __rv_tid_y()   { return 0; }
inline unsigned int __rv_ctaid_y() { return 0; }
inline unsigned int __rv_ntid_y()  { return 1; }
#endif

// ----------------------------------------------------------------------------
// 5. `rv32im_subword_2d_conv_quant`
//    Exercises P7 sub-word global loads (`ld.global.u8`, `ld.global.s8`,
//    `ld.global.u16`, `ld.global.s16`), P7 2D thread/block indexing
//    (`tid.y`, `ctaid.y`, `ntid.y`), P2 hardware `MUL`, `DIV`, `REM`, and
//    P3 predicated `SW.COND` outlier flagging.
//    Note: Since the 4-CU AXI4 memory controller performs 32-bit word-aligned
//    reads (`addr[1:0] == 0`), each `unsigned char` / `signed char` /
//    `unsigned short` / `short` element is stored at a 4-byte-strided slot
//    (`i * 4` bytes) and loaded via a sub-word pointer (`const signed char*`),
//    forcing Clang/PTX to emit `ld.global.s8` / `ld.global.u8` / `ld.global.s16`
//    / `ld.global.u16` and verifying hardware sign/zero extension!
// ----------------------------------------------------------------------------
extern "C" __global__ void rv32im_subword_2d_conv_quant(
    const unsigned char* __restrict__ pix_u8_strided4,
    const signed char* __restrict__   k0_s8_strided4,
    const signed char* __restrict__   k1_s8_strided4,
    const short* __restrict__         bias_s16_strided4,
    const unsigned short* __restrict__ scale_u16_strided4,
    int* __restrict__                 out_quant,
    unsigned int* __restrict__        outlier_flags,
    int quant_div,
    int outlier_thresh,
    unsigned int n)
{
    unsigned int row = __rv_ctaid_y() * __rv_ntid_y() + __rv_tid_y();
    unsigned int col = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    unsigned int i   = row * 64u + col;
    if (i < n) {
        asm volatile(".reg .pred %p_st<2>;");
        unsigned int idx8  = i * 4u;
        unsigned int idx16 = i * 2u;

        int p0 = (int)pix_u8_strided4[idx8];
        int p1 = (int)pix_u8_strided4[idx8 + 4u];
        int w0 = (int)k0_s8_strided4[idx8];
        int w1 = (int)k1_s8_strided4[idx8];
        int b  = (int)bias_s16_strided4[idx16];
        int sc = (int)scale_u16_strided4[idx16];

        int acc = (p0 * w0 + p1 * w1) * sc + b;
        int q   = acc / quant_div;
        int r   = acc % quant_div;
        int res = q * 16 + r;
        out_quant[i] = res;

        unsigned int is_outlier = (q > outlier_thresh) | (q < -outlier_thresh);
        __rv_pred_store_u32(is_outlier, &outlier_flags[i], (unsigned int)(q ^ 0xA5A50000u));
    }
}

// ----------------------------------------------------------------------------
// 6. `rv32im_mega_pipeline_stress`
//    Exercises P1 (1,024-word Program Store capacity > 256 words) together with
//    P2 (`MUL`, `DIV`, `DIVU`, `REM`, `REMU`) and P3 (`SW.COND`).
//    Unrolls 12 distinct stages of nonlinear mixed-radix modular arithmetic,
//    polynomial evaluation, signed/unsigned division/remainder, and conditional
//    thresholding to produce a >320-instruction single-pass kernel (exceeding
//    the legacy 256-word / 1 KB limit).
// ----------------------------------------------------------------------------
#define MEGA_STAGE(STEP, C_MUL, C_ADD, C_MOD, C_SDIV)                          \
    do {                                                                       \
        u_acc = (u_acc * (unsigned int)(C_MUL)) + (unsigned int)(C_ADD) + tid; \
        unsigned int u_q = u_acc / (unsigned int)(C_MOD);                      \
        unsigned int u_r = u_acc % (unsigned int)(C_MOD);                      \
        u_acc = (u_q * 31u + u_r * 17u) ^ (u_acc >> 3);                        \
        s_acc = (s_acc * (int)((STEP) + 3)) - (int)(u_r);                      \
        int s_q = s_acc / (int)(C_SDIV);                                       \
        int s_r = s_acc % (int)(C_SDIV);                                       \
        s_acc = (s_q * 7) + (s_r * 13) + (int)(u_q & 0xFFu);                   \
    } while (0)

extern "C" __global__ void rv32im_mega_pipeline_stress(
    const unsigned int* __restrict__ seed_u32,
    const int* __restrict__          seed_s32,
    unsigned int* __restrict__       out_u32,
    int* __restrict__                out_s32,
    unsigned int* __restrict__       pred_audit,
    unsigned int n)
{
    unsigned int tid = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    if (tid < n) {
        asm volatile(".reg .pred %p_st<2>;");
        unsigned int u_acc = seed_u32[tid];
        int          s_acc = seed_s32[tid];

        MEGA_STAGE(1,  2654435761u, 1013904223u, 97u,  -13);
        MEGA_STAGE(2,  1664525u,    1013904223u, 89u,   17);
        MEGA_STAGE(3,  22695477u,   1u,          83u,  -19);
        MEGA_STAGE(4,  1103515245u, 12345u,      79u,   23);
        MEGA_STAGE(5,  134775813u,  1u,          73u,  -29);
        MEGA_STAGE(6,  214013u,     2531011u,    71u,   31);
        MEGA_STAGE(7,  48271u,      0u,          67u,  -37);
        MEGA_STAGE(8,  69069u,      1u,          61u,   41);
        MEGA_STAGE(9,  16807u,      0u,          59u,  -43);
        MEGA_STAGE(10, 2891336453u, 747796405u,  53u,   47);
        MEGA_STAGE(11, 32310901u,   1729u,       47u,  -53);
        MEGA_STAGE(12, 747796405u,  2891336453u, 43u,   59);

        out_u32[tid] = u_acc;
        out_s32[tid] = s_acc;

        unsigned int odd_sum = (u_acc + (unsigned int)s_acc) & 1u;
        __rv_pred_store_u32(odd_sum, &pred_audit[tid], u_acc ^ (unsigned int)s_acc);
    }
}
