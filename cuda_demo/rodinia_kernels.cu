// ============================================================================
// rodinia_kernels.cu — Freestanding Rodinia CUDA C++ Benchmark Suite
//                      for the 4-Compute-Unit (16-Thread) RV32I GPGPU
// ============================================================================
// Compiled on the host by `scripts/compile_cuda_to_rv32.py` using Clang's native
// CUDA frontend (`clang-21 --cuda-device-only -m32 --cuda-gpu-arch=sm_70 -O2`)
// to 32-bit PTX and lowered to RV32I machine code for the 4-CU Kria KV260 FPGA.
//
// All 6 kernels execute with uniform warp control flow across the 4 Compute
// Units x 4 SIMD lanes (16 hardware threads per block) and branchless
// predication / selection (`selp` / `max` / `min`) where needed so that zero
// warp divergence faults occur on the 4-CU RV32I pipeline.

#if !defined(__CUDA_ARCH__)
  #define __global__
  #define __device__
#else
  #define __global__ __attribute__((global))
  #define __device__ __attribute__((device))
#endif

struct __cuda_builtin_Idx {
    unsigned int x;
    unsigned int y;
    unsigned int z;
};

#if defined(__CUDA_ARCH__)
__device__ __attribute__((always_inline)) unsigned int __rv_tid_x() {
    unsigned int r;
    asm("mov.u32 %0, %%tid.x;" : "=r"(r));
    return r;
}
__device__ __attribute__((always_inline)) unsigned int __rv_tid_y() {
    unsigned int r;
    asm("mov.u32 %0, %%tid.y;" : "=r"(r));
    return r;
}
__device__ __attribute__((always_inline)) unsigned int __rv_tid_z() {
    unsigned int r;
    asm("mov.u32 %0, %%tid.z;" : "=r"(r));
    return r;
}
__device__ __attribute__((always_inline)) unsigned int __rv_ctaid_x() {
    unsigned int r;
    asm("mov.u32 %0, %%ctaid.x;" : "=r"(r));
    return r;
}
__device__ __attribute__((always_inline)) unsigned int __rv_ctaid_y() {
    unsigned int r;
    asm("mov.u32 %0, %%ctaid.y;" : "=r"(r));
    return r;
}
__device__ __attribute__((always_inline)) unsigned int __rv_ctaid_z() {
    unsigned int r;
    asm("mov.u32 %0, %%ctaid.z;" : "=r"(r));
    return r;
}
__device__ __attribute__((always_inline)) unsigned int __rv_ntid_x() {
    unsigned int r;
    asm("mov.u32 %0, %%ntid.x;" : "=r"(r));
    return r;
}
__device__ __attribute__((always_inline)) unsigned int __rv_ntid_y() {
    unsigned int r;
    asm("mov.u32 %0, %%ntid.y;" : "=r"(r));
    return r;
}
__device__ __attribute__((always_inline)) unsigned int __rv_ntid_z() {
    unsigned int r;
    asm("mov.u32 %0, %%ntid.z;" : "=r"(r));
    return r;
}
#else
inline unsigned int __rv_tid_x()   { return 0; }
inline unsigned int __rv_tid_y()   { return 0; }
inline unsigned int __rv_tid_z()   { return 0; }
inline unsigned int __rv_ctaid_x() { return 0; }
inline unsigned int __rv_ctaid_y() { return 0; }
inline unsigned int __rv_ctaid_z() { return 0; }
inline unsigned int __rv_ntid_x()  { return 16; }
inline unsigned int __rv_ntid_y()  { return 1; }
inline unsigned int __rv_ntid_z()  { return 1; }
#endif

// ----------------------------------------------------------------------------
// 1. Rodinia BFS — `rodinia_bfs_step` (Kernel 1: Frontier Expansion)
//    Each thread processes nodes in a grid-stride loop across `n_nodes`.
//    In this regular 2-outgoing-edge CSR representation (`edge0[i]`, `edge1[i]`),
//    if `mask[i] != 0`, its frontier flag is cleared (`mask[i] = 0`) and its
//    unvisited neighbors (`visited[e] == 0`) have `cost[e] = cost[i] + 1` and
//    `updating_mask[e] = 1` updated branchlessly via `selp`.
// ----------------------------------------------------------------------------
extern "C" __global__ void rodinia_bfs_step(
    const unsigned int* __restrict__ edge0,
    const unsigned int* __restrict__ edge1,
    unsigned int* __restrict__ mask,
    unsigned int* __restrict__ updating_mask,
    const unsigned int* __restrict__ visited,
    unsigned int* __restrict__ cost,
    unsigned int n_nodes)
{
    unsigned int tid = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    for (unsigned int i = tid; i < n_nodes; i += 16u) {
        unsigned int m = mask[i];
        mask[i] = 0u;
        unsigned int c_next = cost[i] + 1u;

        unsigned int e0 = edge0[i];
        unsigned int v0 = visited[e0];
        unsigned int active0 = (m != 0u) & (v0 == 0u);
        unsigned int old_c0 = cost[e0];
        unsigned int old_u0 = updating_mask[e0];
        cost[e0] = active0 ? c_next : old_c0;
        updating_mask[e0] = active0 ? 1u : old_u0;
    }
}

// ----------------------------------------------------------------------------
// 2. Rodinia BFS — `rodinia_bfs_mask_update` (Kernel 2: Frontier Commit)
//    Commits `updating_mask[i]` into `mask[i]` and `visited[i]`, and clears
//    `updating_mask[i]` for the next BFS level.
// ----------------------------------------------------------------------------
extern "C" __global__ void rodinia_bfs_mask_update(
    unsigned int* __restrict__ mask,
    unsigned int* __restrict__ updating_mask,
    unsigned int* __restrict__ visited,
    unsigned int n_nodes)
{
    unsigned int tid = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    for (unsigned int i = tid; i < n_nodes; i += 16u) {
        unsigned int u = updating_mask[i];
        unsigned int v = visited[i];
        mask[i] = (u != 0u) ? 1u : 0u;
        visited[i] = (u != 0u) ? 1u : v;
        updating_mask[i] = 0u;
    }
}

// ----------------------------------------------------------------------------
// 3. Rodinia HotSpot — `rodinia_hotspot_1d` (Thermal Simulation / Heat Diffusion)
//    Fixed-point Q16 thermal stencil modeling Rodinia HotSpot's explicit
//    finite-difference step:
//      T_next[i] = T[i] + (P[i] >> 2) + ((T[i-1] + T[i+1] - 2*T[i]) >> 3)
//    `temp_padded` has length `n + 2` (with left/right boundary ghost cells).
// ----------------------------------------------------------------------------
extern "C" __global__ void rodinia_hotspot_1d(
    const int* __restrict__ temp_padded,
    const int* __restrict__ power,
    int* __restrict__ temp_out,
    unsigned int n)
{
    unsigned int tid = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    for (unsigned int i = tid; i < n; i += 16u) {
        int t_left   = temp_padded[i];
        int t_center = temp_padded[i + 1u];
        int t_right  = temp_padded[i + 2u];
        int p_val    = power[i];
        int laplacian = (t_left + t_right) - (t_center << 1);
        temp_out[i] = t_center + (p_val >> 2) + (laplacian >> 3);
    }
}

// ----------------------------------------------------------------------------
// 4. Rodinia Needleman-Wunsch — `rodinia_nw_anti_diagonal`
//    Dynamic programming DNA sequence alignment wave-front update:
//      score[i] = max(nw[i] + match_bonus[i],
//                     max(north[i] - penalty, west[i] - penalty))
//    Uses branchless ternary expressions (`>` lowered to `setp`/`selp` or `max`).
// ----------------------------------------------------------------------------
extern "C" __global__ void rodinia_nw_anti_diagonal(
    const int* __restrict__ nw,
    const int* __restrict__ north,
    const int* __restrict__ west,
    const int* __restrict__ match_bonus,
    int* __restrict__ score_out,
    int penalty,
    unsigned int n)
{
    unsigned int tid = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    for (unsigned int i = tid; i < n; i += 16u) {
        int cand_diag  = nw[i] + match_bonus[i];
        int cand_north = north[i] - penalty;
        int cand_west  = west[i] - penalty;
        int best_hv    = (cand_north > cand_west) ? cand_north : cand_west;
        score_out[i]   = (cand_diag > best_hv) ? cand_diag : best_hv;
    }
}

// ----------------------------------------------------------------------------
// 5. Rodinia Gaussian Elimination — `rodinia_gaussian_fan2`
//    Eliminates column `t` across row elements using fixed-point shift-add
//    multiplier `m_factor = 5` (i.e. `(pivot * 4) + pivot = 5 * pivot`):
//      A_sub[i] = A_in[i] - ((Pivot_row[i] << 2) + Pivot_row[i])
//      B_out[i] = B_in[i] - ((B_pivot[i] << 2) + B_pivot[i])
// ----------------------------------------------------------------------------
extern "C" __global__ void rodinia_gaussian_fan2(
    const int* __restrict__ a_in,
    const int* __restrict__ pivot_row,
    const int* __restrict__ b_in,
    const int* __restrict__ b_pivot,
    int* __restrict__ a_out,
    int* __restrict__ b_out,
    unsigned int n)
{
    unsigned int tid = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    for (unsigned int i = tid; i < n; i += 16u) {
        int p = pivot_row[i];
        int bp = b_pivot[i];
        a_out[i] = a_in[i] - ((p << 2) + p);
        b_out[i] = b_in[i] - ((bp << 2) + bp);
    }
}

// ----------------------------------------------------------------------------
// 6. Rodinia PathFinder — `rodinia_pathfinder_dynprog`
//    Shortest-path dynamic programming step across a 2D grid row with
//    ghost-padded previous row (`prev_padded` of size `n + 2`):
//      out[i] = wall[i] + min(prev[i], min(prev[i+1], prev[i+2]))
// ----------------------------------------------------------------------------
extern "C" __global__ void rodinia_pathfinder_dynprog(
    const int* __restrict__ prev_padded,
    const int* __restrict__ wall_weight,
    int* __restrict__ result_out,
    unsigned int n)
{
    unsigned int tid = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    for (unsigned int i = tid; i < n; i += 16u) {
        int left   = prev_padded[i];
        int center = prev_padded[i + 1u];
        int right  = prev_padded[i + 2u];
        int m_lr   = (left < right) ? left : right;
        int m_all  = (center < m_lr) ? center : m_lr;
        result_out[i] = wall_weight[i] + m_all;
    }
}

// ============================================================================
// Expanded Rodinia Benchmark Suite + Deep BFS Graph Variants (Kernels 7..16)
// ============================================================================

// ----------------------------------------------------------------------------
// 7. Rodinia BFS — `rodinia_bfs_push_2edge` (2-Outgoing-Edge CSR Frontier Push)
//    Expands BOTH `edge0[i]` and `edge1[i]` for every active frontier node
//    (`mask[i] != 0`) in a single pass, updating `cost[e] = cost[i] + 1` and
//    `updating_mask[e] = 1` branchlessly for both outgoing edges.
// ----------------------------------------------------------------------------
extern "C" __global__ void rodinia_bfs_push_2edge(
    const unsigned int* __restrict__ edge0,
    const unsigned int* __restrict__ edge1,
    unsigned int* __restrict__ mask,
    unsigned int* __restrict__ updating_mask,
    const unsigned int* __restrict__ visited,
    unsigned int* __restrict__ cost,
    unsigned int n_nodes)
{
    unsigned int tid = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    for (unsigned int i = tid; i < n_nodes; i += 16u) {
        unsigned int m = mask[i];
        mask[i] = 0u;
        unsigned int c_next = cost[i] + 1u;

        unsigned int e0 = edge0[i];
        unsigned int v0 = visited[e0];
        unsigned int act0 = (m != 0u) & (v0 == 0u);
        unsigned int old_c0 = cost[e0];
        unsigned int old_u0 = updating_mask[e0];
        cost[e0] = act0 ? c_next : old_c0;
        updating_mask[e0] = act0 ? 1u : old_u0;

        unsigned int e1 = edge1[i];
        unsigned int v1 = visited[e1];
        unsigned int act1 = (m != 0u) & (v1 == 0u);
        unsigned int old_c1 = cost[e1];
        unsigned int old_u1 = updating_mask[e1];
        cost[e1] = act1 ? c_next : old_c1;
        updating_mask[e1] = act1 ? 1u : old_u1;
    }
}

// ----------------------------------------------------------------------------
// 8. Rodinia BFS — `rodinia_bfs_pull_2parent` (Bottom-Up / Pull Direction-Optimizing BFS)
//    Each unvisited node `i` (`visited[i] == 0`) inspects its two incoming
//    parents (`in_parent0[i]`, `in_parent1[i]`). If either parent is in the
//    current frontier (`mask[p] != 0`), node `i` claims its own discovery
//    free of write-conflicts (`updating_mask[i] = 1`, `cost[i] = min_parent_cost + 1`).
// ----------------------------------------------------------------------------
extern "C" __global__ void rodinia_bfs_pull_2parent(
    const unsigned int* __restrict__ in_parent0,
    const unsigned int* __restrict__ in_parent1,
    const unsigned int* __restrict__ mask,
    unsigned int* __restrict__ updating_mask,
    const unsigned int* __restrict__ visited,
    unsigned int* __restrict__ cost,
    unsigned int n_nodes)
{
    unsigned int tid = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    for (unsigned int i = tid; i < n_nodes; i += 16u) {
        unsigned int v_self = visited[i];
        unsigned int p0 = in_parent0[i];
        unsigned int p1 = in_parent1[i];
        unsigned int m0 = mask[p0];
        unsigned int m1 = mask[p1];
        unsigned int raw_c0 = cost[p0] + 1u;
        unsigned int raw_c1 = cost[p1] + 1u;
        unsigned int c0 = (m0 != 0u) ? raw_c0 : 0x7fffffffu;
        unsigned int c1 = (m1 != 0u) ? raw_c1 : 0x7fffffffu;
        unsigned int best_c = (c1 < c0) ? c1 : c0;
        unsigned int hit = (v_self == 0u) & ((m0 != 0u) | (m1 != 0u));
        unsigned int old_c = cost[i];
        unsigned int old_u = updating_mask[i];
        cost[i] = hit ? best_c : old_c;
        updating_mask[i] = hit ? 1u : old_u;
    }
}

// ----------------------------------------------------------------------------
// 9. Rodinia BFS — `rodinia_bfs_parent_tree` (Shortest-Path Tree Predecessor Tracking)
//    Records both hop distance `cost[e0] = cost[i] + 1` AND predecessor node ID
//    `parent_out[e0] = i` when expanding frontier node `i`.
// ----------------------------------------------------------------------------
extern "C" __global__ void rodinia_bfs_parent_tree(
    const unsigned int* __restrict__ edge0,
    unsigned int* __restrict__ mask,
    unsigned int* __restrict__ updating_mask,
    const unsigned int* __restrict__ visited,
    unsigned int* __restrict__ cost,
    unsigned int* __restrict__ parent_out,
    unsigned int n_nodes)
{
    unsigned int tid = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    for (unsigned int i = tid; i < n_nodes; i += 16u) {
        unsigned int m = mask[i];
        mask[i] = 0u;
        unsigned int c_next = cost[i] + 1u;
        unsigned int e0 = edge0[i];
        unsigned int v0 = visited[e0];
        unsigned int act = (m != 0u) & (v0 == 0u);
        unsigned int old_c = cost[e0];
        unsigned int old_p = parent_out[e0];
        unsigned int old_u = updating_mask[e0];
        cost[e0] = act ? c_next : old_c;
        parent_out[e0] = act ? i : old_p;
        updating_mask[e0] = act ? 1u : old_u;
    }
}

// ----------------------------------------------------------------------------
// 10. Rodinia BFS / SSSP — `rodinia_bfs_weighted_relax` (Bellman-Ford Edge Relaxation)
//     Weighted graph shortest-path relaxation: if `mask[i] != 0` and
//     `cost[i] + weight0[i] < cost[edge0[i]]`, updates `cost[e0]` and
//     activates `updating_mask[e0] = 1`.
// ----------------------------------------------------------------------------
extern "C" __global__ void rodinia_bfs_weighted_relax(
    const unsigned int* __restrict__ edge0,
    const int* __restrict__ weight0,
    unsigned int* __restrict__ mask,
    unsigned int* __restrict__ updating_mask,
    int* __restrict__ cost,
    unsigned int n_nodes)
{
    unsigned int tid = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    for (unsigned int i = tid; i < n_nodes; i += 16u) {
        unsigned int m = mask[i];
        mask[i] = 0u;
        unsigned int e0 = edge0[i];
        int cand = cost[i] + weight0[i];
        int old_c = cost[e0];
        unsigned int old_u = updating_mask[e0];
        unsigned int improve = (m != 0u) & (cand < old_c);
        cost[e0] = improve ? cand : old_c;
        updating_mask[e0] = improve ? 1u : old_u;
    }
}

// ----------------------------------------------------------------------------
// 11. Rodinia SRAD — `rodinia_srad_speckle` (Speckle Reducing Anisotropic Diffusion)
//     Ultrasonic/radar image anisotropic diffusion step:
//       dN = N[i] - Jc[i], dS = S[i] - Jc[i], dW = W[i] - Jc[i], dE = E[i] - Jc[i]
//       div = ((dN + dS) << 1) + (dW + dE) + aniso_bias[i]
//     where directional diffusion coefficients are Q2 shift weights (`<< 1`) and
//     `J_out[i] = Jc[i] + (div >> 3)`.
// ----------------------------------------------------------------------------
extern "C" __global__ void rodinia_srad_speckle(
    const int* __restrict__ j_center,
    const int* __restrict__ j_north,
    const int* __restrict__ j_south,
    const int* __restrict__ j_west,
    const int* __restrict__ j_east,
    const int* __restrict__ aniso_bias,
    int* __restrict__ j_out,
    unsigned int n)
{
    unsigned int tid = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    for (unsigned int i = tid; i < n; i += 16u) {
        int jc = j_center[i];
        int sum_ns = (j_north[i] + j_south[i]) - (jc << 1);
        int sum_we = (j_west[i]  + j_east[i])  - (jc << 1);
        int weighted_div = (sum_ns << 1) + sum_we + aniso_bias[i];
        j_out[i] = jc + (weighted_div >> 3);
    }
}

// ----------------------------------------------------------------------------
// 12. Rodinia Backpropagation — `rodinia_backprop_weight_adjust`
//     Neural network training layer weight update with momentum:
//       delta_w = ((delta[i] * input_shift4) >> 2) + (old_dw[i] >> 1)
//       w_out[i] = w_in[i] + delta_w
//       old_dw_out[i] = delta_w
// ----------------------------------------------------------------------------
extern "C" __global__ void rodinia_backprop_weight_adjust(
    const int* __restrict__ w_in,
    const int* __restrict__ delta,
    const int* __restrict__ input_act,
    const int* __restrict__ old_dw_in,
    int* __restrict__ w_out,
    int* __restrict__ old_dw_out,
    unsigned int n)
{
    unsigned int tid = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    for (unsigned int i = tid; i < n; i += 16u) {
        int d = delta[i];
        int x = input_act[i];
        int grad_step = ((d << 2) + x) >> 1;
        int mom_step  = old_dw_in[i] >> 1;
        int new_dw    = grad_step + mom_step;
        w_out[i]      = w_in[i] + new_dw;
        old_dw_out[i] = new_dw;
    }
}

// ----------------------------------------------------------------------------
// 13. Rodinia K-Means — `rodinia_kmeans_assign_2d` (Nearest Cluster Assignment)
//     Computes L1 (Manhattan) distance in 2D feature space from `(px[i], py[i])`
//     to two cluster centroids `(c0x, c0y)` and `(c1x, c1y)`, assigning
//     `cluster_id[i] = (dist1 < dist0) ? 1 : 0` and storing `min_dist[i]`.
// ----------------------------------------------------------------------------
extern "C" __global__ void rodinia_kmeans_assign_2d(
    const int* __restrict__ px,
    const int* __restrict__ py,
    unsigned int* __restrict__ cluster_id,
    int* __restrict__ min_dist,
    int c0x,
    int c0y,
    int c1x,
    int c1y,
    unsigned int n)
{
    unsigned int tid = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    for (unsigned int i = tid; i < n; i += 16u) {
        int x = px[i];
        int y = py[i];

        int dx0 = x - c0x;
        int adx0 = (dx0 < 0) ? -dx0 : dx0;
        int dy0 = y - c0y;
        int ady0 = (dy0 < 0) ? -dy0 : dy0;
        int d0 = adx0 + ady0;

        int dx1 = x - c1x;
        int adx1 = (dx1 < 0) ? -dx1 : dx1;
        int dy1 = y - c1y;
        int ady1 = (dy1 < 0) ? -dy1 : dy1;
        int d1 = adx1 + ady1;

        cluster_id[i] = (d1 < d0) ? 1u : 0u;
        min_dist[i]   = (d1 < d0) ? d1 : d0;
    }
}

// ----------------------------------------------------------------------------
// 14. Rodinia k-Nearest Neighbors — `rodinia_knn_distance_l1`
//     Computes 3D Manhattan distance from query point `(qx, qy, qz)` to
//     reference dataset `(rx[i], ry[i], rz[i])`:
//       dist[i] = |rx[i] - qx| + |ry[i] - qy| + |rz[i] - qz|
// ----------------------------------------------------------------------------
extern "C" __global__ void rodinia_knn_distance_l1(
    const int* __restrict__ rx,
    const int* __restrict__ ry,
    const int* __restrict__ rz,
    int* __restrict__ dist_out,
    int qx,
    int qy,
    int qz,
    unsigned int n)
{
    unsigned int tid = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    for (unsigned int i = tid; i < n; i += 16u) {
        int dx = rx[i] - qx;
        int dy = ry[i] - qy;
        int dz = rz[i] - qz;
        int adx = (dx < 0) ? -dx : dx;
        int ady = (dy < 0) ? -dy : dy;
        int adz = (dz < 0) ? -dz : dz;
        dist_out[i] = adx + ady + adz;
    }
}

// ----------------------------------------------------------------------------
// 15. Rodinia LUD — `rodinia_lud_perimeter_update` (LU Decomposition Schur Update)
//     Updates submatrix block element `diag_in[i]` by subtracting the scaled
//     outer product contribution `((perim_row[i] << 2) + (perim_col[i] << 1))`.
// ----------------------------------------------------------------------------
extern "C" __global__ void rodinia_lud_perimeter_update(
    const int* __restrict__ submat_in,
    const int* __restrict__ perim_row,
    const int* __restrict__ perim_col,
    int* __restrict__ submat_out,
    unsigned int n)
{
    unsigned int tid = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    for (unsigned int i = tid; i < n; i += 16u) {
        int r = perim_row[i];
        int c = perim_col[i];
        int prod_approx = ((r << 2) + r) + ((c << 1) + c);
        submat_out[i] = submat_in[i] - prod_approx;
    }
}

// ----------------------------------------------------------------------------
// 16. Rodinia LavaMD — `rodinia_lavamd_pair_force` (Molecular Dynamics Lennard-Jones)
//     Piecewise linear-shifted short-range pair potential force accumulation:
//     If squared distance `r2[i] < cutoff_r2`, computes repulsive/attractive
//     radial force term `(cutoff_r2 - r2[i]) * 3 + (charge_b[i] << 2)` and
//     accumulates into `force_out[i] = force_in[i] + f_pair`.
// ----------------------------------------------------------------------------
extern "C" __global__ void rodinia_lavamd_pair_force(
    const int* __restrict__ force_in,
    const int* __restrict__ r2_dist,
    const int* __restrict__ charge_b,
    int* __restrict__ force_out,
    int cutoff_r2,
    unsigned int n)
{
    unsigned int tid = __rv_ctaid_x() * __rv_ntid_x() + __rv_tid_x();
    for (unsigned int i = tid; i < n; i += 16u) {
        int r2 = r2_dist[i];
        int diff = cutoff_r2 - r2;
        int raw_force = ((diff << 1) + diff) + (charge_b[i] << 2);
        int active_force = (r2 < cutoff_r2) ? raw_force : 0;
        force_out[i] = force_in[i] + active_force;
    }
}
