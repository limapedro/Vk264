#ifndef BYTEEXACT_RD_PIXELS_INTERNAL_HPP
#define BYTEEXACT_RD_PIXELS_INTERNAL_HPP

// Test-only entry points for side-by-side comparison with c_oracle.c.  These
// are deliberately separate from the high-level producer API.

#include <array>
#include <cstdint>

#include "rd_pixels.hpp"

namespace rd_pixels::detail {

using Block16 = std::array<std::int32_t, 16>;

Block16 dct4x4_oracle(const Block16& input);
Block16 idct4x4_oracle(const Block16& input);
Block16 scan4_oracle(const Block16& input);
bool quant4x4_oracle(Block16& block, int qp, bool chroma);
void dequant4x4_oracle(Block16& block, int qp, bool chroma);
int decimate_score_oracle(const std::int32_t* coefficients, int count);

void mc_luma_oracle(const Plane& reference, MV mv, Plane& destination);
void mc_chroma_oracle(const Plane& reference, MV mv, Plane& destination);

} // namespace rd_pixels::detail

#endif // BYTEEXACT_RD_PIXELS_INTERNAL_HPP
