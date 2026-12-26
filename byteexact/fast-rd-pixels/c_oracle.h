#ifndef BYTEEXACT_FAST_RD_PIXELS_C_ORACLE_H
#define BYTEEXACT_FAST_RD_PIXELS_C_ORACLE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Independent C11 scalar oracles for the new C++ adapter.  The pixel functions
// use visible 16x16 planes with the supplied strides.  Invalid MVD arguments
// return -1; valid costs are nonnegative.
int fast_rd_pixels_c_sad16(const uint8_t* source, int source_stride,
                           const uint8_t* prediction, int prediction_stride);
int fast_rd_pixels_c_satd16(const uint8_t* source, int source_stride,
                            const uint8_t* prediction, int prediction_stride);
int fast_rd_pixels_c_lambda(int qp);
int fast_rd_pixels_c_mvd_component(int qp, int mvd, int mv_range);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // BYTEEXACT_FAST_RD_PIXELS_C_ORACLE_H
