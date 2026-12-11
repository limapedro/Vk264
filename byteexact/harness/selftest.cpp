// Harness self-test: proves byteexact/harness/parity_harness.hpp dispatches
// a shader and reads results back correctly. Usage: selftest <selftest.spv>

#include "parity_harness.hpp"

#include <iostream>
#include <random>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: selftest <selftest.spv>\n";
        return 2;
    }
    constexpr std::uint32_t n = 1000;
    std::mt19937 rng(1234);
    std::vector<std::uint32_t> a(n), b(n), c(n, 0xdeadbeefu);
    for (auto& v : a) v = rng();
    for (auto& v : b) v = rng();

    byteexact::Gpu gpu;
    std::vector<std::vector<std::uint32_t>> buffers{a, b, c};
    gpu.run(argv[1], buffers, {n}, (n + 63) / 64);

    for (std::uint32_t i = 0; i < n; ++i) {
        if (buffers[2][i] != a[i] + b[i]) {
            std::cerr << "selftest mismatch at " << i << ": got " << buffers[2][i]
                      << " expected " << a[i] + b[i] << "\n";
            return 1;
        }
    }
    std::cout << "selftest passed (" << n << " elements)\n";
    return 0;
}
