// Freestanding CUDA C++ Kernels for the 4-Compute-Unit (16-Thread) RISC-V GPGPU.
// Compile to PTX32 and RV32I with:
//   python3 scripts/compile_cuda_to_rv32.py cuda_demo/gpgpu_kernels.cu --kernel <name> -o <out_dir>
#include "../tests/compiler/modular_cuda/minimal_cuda.h"

extern "C" __global__ void vector_add(const unsigned *A, const unsigned *B,
                                      unsigned *C, unsigned n) {
  unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i < n) {
    C[i] = A[i] + B[i];
  }
}

extern "C" __global__ void saxpy_grid_stride(const unsigned *X,
                                             const unsigned *Y,
                                             unsigned *Out,
                                             unsigned n) {
  for (unsigned i = threadIdx.x; i < n; i += 16) {
    Out[i] = (X[i] << 2) + Y[i];
  }
}

extern "C" __global__ void stencil_3tap_grid_stride(const unsigned *In,
                                                    unsigned *Out,
                                                    unsigned n) {
  for (unsigned i = threadIdx.x; i < n; i += 16) {
    Out[i] = In[i] + (In[i + 1] << 1) + In[i + 2];
  }
}

extern "C" __global__ void xorshift32_grid_stride(const unsigned *In,
                                                  unsigned *Out,
                                                  unsigned key,
                                                  unsigned n) {
  for (unsigned i = threadIdx.x; i < n; i += 16) {
    unsigned x = In[i];
    #pragma unroll
    for (int r = 0; r < 4; ++r) {
      x ^= x << 13;
      x ^= x >> 17;
      x ^= x << 5;
      x += key;
    }
    Out[i] = x;
  }
}
