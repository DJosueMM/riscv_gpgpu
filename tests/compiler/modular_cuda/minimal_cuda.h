#ifndef MODULAR_MINIMAL_CUDA_H
#define MODULAR_MINIMAL_CUDA_H

// Freestanding Clang CUDA declarations, NOT an annotation-stripping shim.
#if !defined(__clang__) || !defined(__CUDA__) || !defined(__CUDA_ARCH__)
#error "This checkpoint requires Clang CUDA device compilation"
#endif
#define __global__ __attribute__((global))
#define __device__ __attribute__((device))

// Clang property getters lower standard CUDA .x syntax to NVVM intrinsics.
// Only the x component is exposed; no runtime, vector types, or storage exists.
struct modular_thread_index {
  __declspec(property(get = read_x)) unsigned x;
  static __device__ __attribute__((always_inline)) unsigned read_x() {
    return __nvvm_read_ptx_sreg_tid_x();
  }
  modular_thread_index() = delete;
  modular_thread_index(const modular_thread_index &) = delete;
  void operator=(const modular_thread_index &) = delete;
  const modular_thread_index *operator&() const = delete;
};
struct modular_block_index {
  __declspec(property(get = read_x)) unsigned x;
  static __device__ __attribute__((always_inline)) unsigned read_x() {
    return __nvvm_read_ptx_sreg_ctaid_x();
  }
  modular_block_index() = delete;
  modular_block_index(const modular_block_index &) = delete;
  void operator=(const modular_block_index &) = delete;
  const modular_block_index *operator&() const = delete;
};
struct modular_block_dimension {
  __declspec(property(get = read_x)) unsigned x;
  static __device__ __attribute__((always_inline)) unsigned read_x() {
    return __nvvm_read_ptx_sreg_ntid_x();
  }
  modular_block_dimension() = delete;
  modular_block_dimension(const modular_block_dimension &) = delete;
  void operator=(const modular_block_dimension &) = delete;
  const modular_block_dimension *operator&() const = delete;
};
extern const __device__ __attribute__((weak)) modular_thread_index threadIdx;
extern const __device__ __attribute__((weak)) modular_block_index blockIdx;
extern const __device__ __attribute__((weak)) modular_block_dimension blockDim;

#endif