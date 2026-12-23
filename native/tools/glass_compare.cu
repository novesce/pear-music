// SPDX-License-Identifier: GPL-3.0-only
// Offline image comparison. No CUDA dependency in the player.
// nvcc -O3 -arch=native tools/glass_compare.cu -lpng -o build/glass-compare
#include <cuda_runtime.h>
#include <png.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

static void check(cudaError_t status) {
    if (status != cudaSuccess) {
        std::fprintf(stderr, "CUDA: %s\n", cudaGetErrorString(status));
        std::exit(1);
    }
}

static uchar4 *load(const char *path, int &w, int &h) {
    png_image img{};
    img.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_file(&img, path) || img.width > 8192 || img.height > 8192) {
        std::fprintf(stderr, "Cannot read %s (maximum 8192 by 8192)\n", path);
        std::exit(1);
    }
    img.format = PNG_FORMAT_RGBA;
    w = img.width;
    h = img.height;
    std::vector<uchar4> pixels(size_t(w) * h);
    if (!png_image_finish_read(&img, nullptr, pixels.data(), 0, nullptr)) {
        std::fprintf(stderr, "%s: %s\n", path, img.message);
        std::exit(1);
    }
    png_image_free(&img);
    uchar4 *dev;
    check(cudaMalloc(&dev, pixels.size() * sizeof(uchar4)));
    check(cudaMemcpy(dev, pixels.data(), pixels.size() * sizeof(uchar4), cudaMemcpyHostToDevice));
    return dev;
}

struct Tile {
    double ssim;
    unsigned error, peak, differing, beyond_one;
};

// One 8x8 block per window. SSIM uses Rec.709 luma, population moments,
// K1=.01 and K2=.03 for 8-bit samples. Weight partial windows by area.
__global__ void compare(const uchar4 *ref, const uchar4 *test, int stride, int w, int h, Tile *out) {
    int tid = threadIdx.x, x = blockIdx.x * 8 + tid % 8, y = blockIdx.y * 8 + tid / 8;
    __shared__ double moments[5][64];
    __shared__ unsigned error[64], peak[64], differing[64], beyond_one[64];
    bool valid = x < w && y < h;
    uchar4 a = valid ? ref[y * stride + x] : uchar4{};
    uchar4 b = valid ? test[y * stride + x] : uchar4{};
    double u = .2126 * a.x + .7152 * a.y + .0722 * a.z;
    double v = .2126 * b.x + .7152 * b.y + .0722 * b.z;
    moments[0][tid] = u;
    moments[1][tid] = v;
    moments[2][tid] = u * u;
    moments[3][tid] = v * v;
    moments[4][tid] = u * v;
    int r = abs(a.x - b.x), g = abs(a.y - b.y), blue = abs(a.z - b.z);
    error[tid] = r * r + g * g + blue * blue;
    peak[tid] = max(max(r, g), blue);
    differing[tid] = peak[tid] != 0;
    beyond_one[tid] = peak[tid] > 1;
    __syncthreads();
    for (int d = 32; d; d >>= 1) {
        if (tid < d) {
            for (int k = 0; k < 5; ++k) moments[k][tid] += moments[k][tid + d];
            error[tid] += error[tid + d];
            differing[tid] += differing[tid + d];
            beyond_one[tid] += beyond_one[tid + d];
            peak[tid] = max(peak[tid], peak[tid + d]);
        }
        __syncthreads();
    }
    if (!tid) {
        double n = min(w - x, 8) * min(h - y, 8);
        double m = moments[0][0] / n, p = moments[1][0] / n;
        double var = (moments[2][0] + moments[3][0]) / n - m * m - p * p;
        double cov = moments[4][0] / n - m * p;
        double s = (2 * m * p + 6.5025) * (2 * cov + 58.5225) /
                   ((m * m + p * p + 6.5025) * (var + 58.5225));
        out[blockIdx.y * gridDim.x + blockIdx.x] = {s * n, error[0], peak[0], differing[0], beyond_one[0]};
    }
}

int main(int argc, char **argv) {
    if (argc != 3 && argc != 7) {
        std::fprintf(stderr, "Usage: glass-compare reference.png candidate.png [x y width height]\n");
        return 2;
    }
    int w, h, tw, th;
    auto a = load(argv[1], w, h);
    auto b = load(argv[2], tw, th);
    int x = 0, y = 0, stride = w;
    if (w != tw || h != th) {
        std::fprintf(stderr, "Image dimensions differ\n");
        return 2;
    }
    if (argc == 7) {
        x = std::atoi(argv[3]);
        y = std::atoi(argv[4]);
        w = std::atoi(argv[5]);
        h = std::atoi(argv[6]);
        if (x < 0 || y < 0 || w <= 0 || h <= 0 || x > tw - w || y > th - h) {
            std::fprintf(stderr, "Invalid comparison bounds\n");
            return 2;
        }
    }
    dim3 blocks((w + 7) / 8, (h + 7) / 8);
    std::vector<Tile> host(blocks.x * blocks.y);
    Tile *tiles;
    check(cudaMalloc(&tiles, host.size() * sizeof(Tile)));
    int start = y * stride + x;
    compare<<<blocks, 64>>>(a + start, b + start, stride, w, h, tiles);
    check(cudaGetLastError());
    check(cudaMemcpy(host.data(), tiles, host.size() * sizeof(Tile), cudaMemcpyDeviceToHost));
    double error = 0, ssim = 0;
    unsigned peak = 0, differing = 0, beyond_one = 0;
    int worst_x = x, worst_y = y;
    for (const auto &t : host) {
        error += t.error;
        ssim += t.ssim;
        differing += t.differing;
        beyond_one += t.beyond_one;
        if (t.peak > peak) {
            peak = t.peak;
            size_t block = &t - host.data();
            worst_x = x + 8 * (block % blocks.x);
            worst_y = y + 8 * (block / blocks.x);
        }
    }
    double n = w * h, mse = error / (3 * n);
    std::printf("%dx%d  SSIM %.7f  PSNR %.2f dB  RGB RMSE %.3f  max %u\n", w, h, ssim / n,
                mse ? 10 * std::log10(65025. / mse) : INFINITY, std::sqrt(mse), peak);
    std::printf("RGB mismatches %u/%u, over 1 code value %u", differing, unsigned(n), beyond_one);
    if (peak) std::printf(", peak in 8x8 tile at (%d,%d)", worst_x, worst_y);
    std::printf("\n");
    check(cudaFree(tiles));
    check(cudaFree(a));
    check(cudaFree(b));
}
