// SPDX-License-Identifier: GPL-3.0-only
// The driver and stateful animator stay in C. The CUDA stage evaluates the
// full error vector in parallel, without changing the spring integration order.
#include <cstdio>
#include <cstdlib>
#include <cuda_runtime.h>
struct pair {
  double native, upstream;
};

static __global__ void difference(const pair *input, double *errors, int n) {
  int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i < n)
    errors[i] = fabs(input[i].native - input[i].upstream);
}
static void checked(cudaError_t result) {
  if (result != cudaSuccess) {
    std::fprintf(stderr, "CUDA: %s\n", cudaGetErrorString(result));
    std::exit(2);
  }
}
extern "C" void lyric_errors(const pair *input, double *errors, int n) {
  pair *d;
  double *out;
  checked(cudaMalloc(&d, n * sizeof(*d)));
  checked(cudaMalloc(&out, n * sizeof(*out)));
  checked(cudaMemcpy(d, input, n * sizeof(*d), cudaMemcpyHostToDevice));
  difference<<<(n + 127) / 128, 128>>>(d, out, n);
  checked(cudaGetLastError());
  checked(cudaMemcpy(errors, out, n * sizeof(*out), cudaMemcpyDeviceToHost));
  checked(cudaFree(d));
  checked(cudaFree(out));
}
