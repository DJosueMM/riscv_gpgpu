#include "minimal_cuda.h"

static_assert(sizeof(unsigned) == 4, "vector elements must be unsigned32");

// First bridge contract: one block, exactly four threads, n == 4.
// Every CUDA thread computes one element; no serial-loop substitute.
extern "C" __global__ void vector_add(const unsigned *A, const unsigned *B,
                                     unsigned *C, unsigned n) {
  unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i < n)
    C[i] = A[i] + B[i];
}