#include "c_oracle.h"

#include <stdio.h>

static uint32_t hash_bytes(const uint8_t* data, size_t size) {
    uint32_t hash = 2166136261u;
    size_t i;
    for (i = 0; i < size; ++i)
        hash = (hash ^ data[i]) * 16777619u;
    return hash;
}

static uint32_t hash_block(const OracleBlock* block) {
    uint32_t hash = 2166136261u;
    int i;
    for (i = 0; i < 16; ++i)
        hash = (hash ^ (uint32_t)block->v[i]) * 16777619u;
    return hash;
}

int main(void) {
    OracleBlock input;
    OracleBlock transformed;
    OracleBlock scanned;
    uint8_t reference[48 * 48];
    uint8_t prediction[16 * 16];
    int i;
    for (i = 0; i < 16; ++i)
        input.v[i] = (i * 29 + 17) % 511 - 255;
    rd_pixels_c_dct4x4(&input, &transformed);
    rd_pixels_c_scan4(&transformed, &scanned);
    (void)rd_pixels_c_quant4x4(&scanned, 26, 0);
    rd_pixels_c_dequant4x4(&scanned, 26, 0);
    for (i = 0; i < 48 * 48; ++i)
        reference[i] = (uint8_t)(i * 37 + 11);
    rd_pixels_c_mc_luma(reference, 32, 32, 48, 8, 5, -3, prediction);
    {
        uint32_t block_hash = hash_block(&scanned);
        uint32_t mc_hash = hash_bytes(prediction, sizeof(prediction));
        printf("rd_pixels_c_oracle: block_hash=%08x mc_hash=%08x\n",
               block_hash, mc_hash);
        return block_hash == 0x0c54fb85u && mc_hash == 0x4fbea55du ? 0 : 1;
    }
}
