#ifndef BYTEEXACT_RD_PIXELS_C_ORACLE_H
#define BYTEEXACT_RD_PIXELS_C_ORACLE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OracleBlock {
    int32_t v[16];
} OracleBlock;

void rd_pixels_c_dct4x4(const OracleBlock* input, OracleBlock* output);
void rd_pixels_c_idct4x4(const OracleBlock* input, OracleBlock* output);
void rd_pixels_c_scan4(const OracleBlock* input, OracleBlock* output);
int rd_pixels_c_quant4x4(OracleBlock* block, int qp, int chroma);
void rd_pixels_c_dequant4x4(OracleBlock* block, int qp, int chroma);
int rd_pixels_c_decimate_score(const int32_t* coefficients, int count);

// Plane layout matches rd_pixels::Plane: visible coordinates are translated
// by padding, and stride is in bytes.  Destination is contiguous 16x16/8x8.
void rd_pixels_c_mc_luma(const uint8_t* reference, int width, int height,
                         int stride, int padding, int mvx, int mvy,
                         uint8_t* destination);
void rd_pixels_c_mc_chroma(const uint8_t* reference, int width, int height,
                           int stride, int padding, int mvx, int mvy,
                           uint8_t* destination);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // BYTEEXACT_RD_PIXELS_C_ORACLE_H
