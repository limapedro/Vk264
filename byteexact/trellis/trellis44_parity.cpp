// Parity driver for byteexact/rdo-trellis.
// C reference: quant_trellis_cabac() and helpers copied from
// x264-vulkan/encoder/rdo.c (scalar, non-asm path; psy disabled),
// with minimal stubs for h->quantf / cabac state slices (see README).
// Tables in rdo_tables.h copied verbatim (values) from common/tables.c,
// common/macroblock.h, common/bitstream.h.
#include "../harness/parity_harness.hpp"
#include "../rdo-trellis/rdo_tables.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <vector>

typedef int dctcoef;
typedef uint32_t udctcoef;
#define ALWAYS_INLINE inline
#define NOINLINE
#define X264_MIN(a,b) ((a)<(b)?(a):(b))
#define SIGN(x,y) ((x^(y >> 31))-(y >> 31))
#define COPY2_IF_LT(a,b,c,d) if((b)<(a)){(a)=(b);(c)=(d);}
#ifndef M32
static inline uint32_t M32(const void*p){uint32_t v;memcpy(&v,p,4);return v;}
static inline void M32w(void*p,uint32_t v){memcpy(p,&v,4);}
#endif

static uint8_t x264_cabac_transition_unary[15][128];
static uint16_t x264_cabac_size_unary[15][128];
#define CABAC_SIZE_BITS 8
#define LAMBDA_BITS 4
#define TRELLIS_SCORE_MAX (~0ULL)
#define TRELLIS_SCORE_BIAS (1ULL<<60)

static inline int x264_cabac_size_decision2(uint8_t *state, long b){
    int i_state = *state; *state = x264_cabac_transition_flat[i_state*2+b];
    return x264_cabac_entropy[i_state^b]; }
static inline int x264_cabac_size_decision_noup2(uint8_t *state, long b){
    return x264_cabac_entropy[*state^b]; }
static inline int bs_size_ue_big(unsigned int val){
    if(val < 255) return x264_ue_size_tab[val+1];
    return x264_ue_size_tab[(val+1)>>8] + 16; }

// x264_rdo_init() from rdo.c (unary part only; 5ones tables unused by trellis-cabac)
static void x264_rdo_init_unary(void){
    for(int i_prefix=0;i_prefix<15;i_prefix++)
        for(int i_ctx=0;i_ctx<128;i_ctx++){
            int f8_bits=0; uint8_t ctx=i_ctx;
            for(int i=1;i<i_prefix;i++) f8_bits += x264_cabac_size_decision2(&ctx,1);
            if(i_prefix>0 && i_prefix<14) f8_bits += x264_cabac_size_decision2(&ctx,0);
            f8_bits += 1<<CABAC_SIZE_BITS;
            x264_cabac_size_unary[i_prefix][i_ctx]=f8_bits;
            x264_cabac_transition_unary[i_prefix][i_ctx]=ctx; } }

// QUANT_ONE / quant_4x4 / quant_8x8 / quant_4x4_dc / quant_2x2_dc from common/quant.c
#define QUANT_ONE( coef, mf, f ) { \
    if( (coef) > 0 ) (coef) = ((f) + (uint32_t)(coef)) * (mf) >> 16; \
    else (coef) = -(int32_t)(((f) + (uint32_t)(-coef)) * (mf) >> 16); \
    nz |= (coef); }
static int quant_8x8_c(dctcoef dct[64], udctcoef mf[64], udctcoef bias[64]){int nz=0;for(int i=0;i<64;i++)QUANT_ONE(dct[i],mf[i],bias[i]);return !!nz;}
static int quant_4x4_c(dctcoef dct[16], udctcoef mf[16], udctcoef bias[16]){int nz=0;for(int i=0;i<16;i++)QUANT_ONE(dct[i],mf[i],bias[i]);return !!nz;}
static int quant_4x4_dc_c(dctcoef dct[16], int mf, int bias){int nz=0;for(int i=0;i<16;i++)QUANT_ONE(dct[i],mf,bias);return !!nz;}
static int quant_2x2_dc_c(dctcoef dct[4], int mf, int bias){int nz=0;QUANT_ONE(dct[0],mf,bias);QUANT_ONE(dct[1],mf,bias);QUANT_ONE(dct[2],mf,bias);QUANT_ONE(dct[3],mf,bias);return !!nz;}
// coeff_last from quant.c (generic scan from b_ac)
static int coeff_last_from(dctcoef *l,int b_ac,int num){int i=num-1;while(i>=b_ac&&l[i]==0)i--;return i;}

typedef struct { uint64_t score; int level_idx; uint8_t cabac_state[4]; } trellis_node_t;
typedef struct { uint16_t next; uint16_t abs_level; } trellis_level_t;
// (upstream uses a C compound literal here; field stores are identical and MSVC-portable)
static int g_max_levels = 0;
#define SET_LEVEL(ndst, nsrc, l) { if(levels_used>g_max_levels)g_max_levels=levels_used; level_tree[levels_used].next=(uint16_t)nsrc.level_idx; level_tree[levels_used].abs_level=(uint16_t)(l); ndst.level_idx=levels_used; levels_used++; }

static int trellis_dc_shortcut( int sign_coef, int quant_coef, int unquant_mf, int coef_weight, int lambda2, uint8_t *cabac_state, int cost_sig ){
    uint64_t bscore = TRELLIS_SCORE_MAX; int ret = 0; int q = abs( quant_coef );
    for( int abs_level = q-1; abs_level <= q; abs_level++ ){
        int unquant_abs_level = (unquant_mf * abs_level + 128) >> 8;
        int d = sign_coef - ((SIGN(unquant_abs_level, sign_coef) + 8)&~15);
        uint64_t score = (int64_t)d*d * coef_weight;
        if( abs_level ){
            unsigned f8_bits = cost_sig; int prefix = X264_MIN( abs_level - 1, 14 );
            f8_bits += x264_cabac_size_decision_noup2( cabac_state+1, prefix > 0 );
            f8_bits += x264_cabac_size_unary[prefix][cabac_state[5]];
            if( abs_level >= 15 ) f8_bits += bs_size_ue_big( abs_level - 15 ) << CABAC_SIZE_BITS;
            score += (uint64_t)f8_bits * lambda2 >> ( CABAC_SIZE_BITS - LAMBDA_BITS ); }
        COPY2_IF_LT( bscore, score, ret, abs_level ); }
    return SIGN(ret, sign_coef); }

static int trellis_coef( int j, int const_level, int abs_level, int prefix, int suffix_cost,
                  int node_ctx, int level1_ctx, int levelgt1_ctx, uint64_t ssd, int cost_siglast[3],
                  trellis_node_t *nodes_cur, trellis_node_t *nodes_prev,
                  trellis_level_t *level_tree, int levels_used, int lambda2, uint8_t *level_state ){
    uint64_t score = nodes_prev[j].score + ssd;
    unsigned f8_bits = cost_siglast[ j ? 1 : 2 ];
    uint8_t level1_state = (j >= 3) ? nodes_prev[j].cabac_state[level1_ctx>>2] : level_state[level1_ctx];
    f8_bits += x264_cabac_entropy[level1_state ^ (const_level > 1)];
    uint8_t levelgt1_state = 0;
    if( const_level > 1 ){
        levelgt1_state = j >= 6 ? nodes_prev[j].cabac_state[levelgt1_ctx-6] : level_state[levelgt1_ctx];
        f8_bits += x264_cabac_size_unary[prefix][levelgt1_state] + suffix_cost; }
    else f8_bits += 1 << CABAC_SIZE_BITS;
    score += (uint64_t)f8_bits * lambda2 >> ( CABAC_SIZE_BITS - LAMBDA_BITS );
    if( score < nodes_cur[node_ctx].score ){
        nodes_cur[node_ctx].score = score;
        if( j == 2 || (j <= 3 && node_ctx == 4) ) M32w(nodes_cur[node_ctx].cabac_state, M32(level_state+12));
        else if( j >= 3 ) M32w(nodes_cur[node_ctx].cabac_state, M32(nodes_prev[j].cabac_state));
        if( j >= 3 ) nodes_cur[node_ctx].cabac_state[level1_ctx>>2] = x264_cabac_transition_flat[level1_state*2+(const_level > 1)];
        if( const_level > 1 && node_ctx == 7 ) nodes_cur[node_ctx].cabac_state[levelgt1_ctx-6] = x264_cabac_transition_unary[prefix][levelgt1_state];
        nodes_cur[node_ctx].level_idx = nodes_prev[j].level_idx;
        SET_LEVEL( nodes_cur[node_ctx], nodes_prev[j], abs_level ); }
    return levels_used; }

static int trellis_coef0_0( uint64_t ssd0, trellis_node_t *nodes_cur, trellis_node_t *nodes_prev,
                     trellis_level_t *level_tree, int levels_used ){
    nodes_cur[0].score = nodes_prev[0].score + ssd0; nodes_cur[0].level_idx = nodes_prev[0].level_idx;
    for( int j = 1; j < 4 && (int64_t)nodes_prev[j].score >= 0; j++ ){
        nodes_cur[j].score = nodes_prev[j].score;
        if( j >= 3 ) M32w(nodes_cur[j].cabac_state, M32(nodes_prev[j].cabac_state));
        SET_LEVEL( nodes_cur[j], nodes_prev[j], 0 ); }
    return levels_used; }
static int trellis_coef0_1( uint64_t ssd0, trellis_node_t *nodes_cur, trellis_node_t *nodes_prev,
                     trellis_level_t *level_tree, int levels_used ){
    (void)ssd0;
    for( int j = 1; j < 8; j++ ) if( (int64_t)nodes_prev[j].score >= 0 ){
        nodes_cur[j].score = nodes_prev[j].score;
        if( j >= 3 ) M32w(nodes_cur[j].cabac_state, M32(nodes_prev[j].cabac_state));
        SET_LEVEL( nodes_cur[j], nodes_prev[j], 0 ); }
    return levels_used; }
#define COEF(const_level, ctx_hi, j, ...) \
    if( !j || (int64_t)nodes_prev[j].score >= 0 ) \
        levels_used = trellis_coef( j, const_level, abs_level, prefix, suffix_cost, __VA_ARGS__, j?ssd1:ssd0, cost_siglast, nodes_cur, nodes_prev, level_tree, levels_used, lambda2, level_state ); \
    else if( !ctx_hi ) return levels_used;
static int trellis_coef1_0( uint64_t ssd0, uint64_t ssd1, int cost_siglast[3], trellis_node_t *nodes_cur, trellis_node_t *nodes_prev, trellis_level_t *level_tree, int levels_used, int lambda2, uint8_t *level_state ){
    int abs_level = 1, prefix = 1, suffix_cost = 0;
    COEF( 1, 0, 0, 1, 1, 0 ); COEF( 1, 0, 1, 2, 2, 0 ); COEF( 1, 0, 2, 3, 3, 0 ); COEF( 1, 0, 3, 3, 4, 0 );
    return levels_used; }
static int trellis_coef1_1( uint64_t ssd0, uint64_t ssd1, int cost_siglast[3], trellis_node_t *nodes_cur, trellis_node_t *nodes_prev, trellis_level_t *level_tree, int levels_used, int lambda2, uint8_t *level_state ){
    int abs_level = 1, prefix = 1, suffix_cost = 0;
    COEF( 1, 1, 1, 2, 2, 0 ); COEF( 1, 1, 2, 3, 3, 0 ); COEF( 1, 1, 3, 3, 4, 0 ); COEF( 1, 1, 4, 4, 0, 0 );
    COEF( 1, 1, 5, 5, 0, 0 ); COEF( 1, 1, 6, 6, 0, 0 ); COEF( 1, 1, 7, 7, 0, 0 );
    return levels_used; }
static int trellis_coefn_0( int abs_level, uint64_t ssd0, uint64_t ssd1, int cost_siglast[3], trellis_node_t *nodes_cur, trellis_node_t *nodes_prev, trellis_level_t *level_tree, int levels_used, int lambda2, uint8_t *level_state, int levelgt1_ctx ){
    int prefix = X264_MIN( abs_level-1, 14 );
    int suffix_cost = abs_level >= 15 ? bs_size_ue_big( abs_level - 15 ) << CABAC_SIZE_BITS : 0;
    COEF( 2, 0, 0, 4, 1, 5 ); COEF( 2, 0, 1, 4, 2, 5 ); COEF( 2, 0, 2, 4, 3, 5 ); COEF( 2, 0, 3, 4, 4, 5 );
    return levels_used; }
static int trellis_coefn_1( int abs_level, uint64_t ssd0, uint64_t ssd1, int cost_siglast[3], trellis_node_t *nodes_cur, trellis_node_t *nodes_prev, trellis_level_t *level_tree, int levels_used, int lambda2, uint8_t *level_state, int levelgt1_ctx ){
    int prefix = X264_MIN( abs_level-1, 14 );
    int suffix_cost = abs_level >= 15 ? bs_size_ue_big( abs_level - 15 ) << CABAC_SIZE_BITS : 0;
    COEF( 2, 1, 1, 4, 2, 5 ); COEF( 2, 1, 2, 4, 3, 5 ); COEF( 2, 1, 3, 4, 4, 5 ); COEF( 2, 1, 4, 5, 0, 6 );
    COEF( 2, 1, 5, 6, 0, 7 ); COEF( 2, 1, 6, 7, 0, 8 ); COEF( 2, 1, 7, 7, 0, levelgt1_ctx );
    return levels_used; }

// quant_trellis_cabac() scalar path from rdo.c, with stubbed h:
//  - cabac_state_sig/last/level are slices starting at the upstream
//    offset bases (x264_*_offset tables only select the base pointer).
//  - i_psy_trellis == 0 (subset), so psy branches are compiled but dead.
//  - asm fast path (#if HAVE_MMX) omitted: this is the C fallback.
struct TrellisCtx {
    uint8_t *sig; uint8_t *last; uint8_t *level; // slices, >=64/64/10 bytes
    int b_interlaced;
};
static int quant_trellis_cabac_ref( dctcoef *dct,
                         udctcoef *quant_mf, udctcoef *quant_bias, const int *unquant_mf,
                         const uint8_t *zigzag, int lambda2, int b_ac,
                         int b_chroma, int dc, int num_coefs, TrellisCtx *tc ){
    dctcoef orig_coefs[64]; dctcoef quant_coefs[64];
    const uint32_t *coef_weight2 = num_coefs == 64 ? x264_dct8_weight2_tab : x264_dct4_weight2_tab;
    const int b_interlaced = tc->b_interlaced;
    uint8_t *cabac_state_sig = tc->sig;
    uint8_t *cabac_state_last = tc->last;
    int levelgt1_ctx = b_chroma && dc ? 8 : 9;
    const int i_psy_trellis = 0;
    if( dc ){
        if( num_coefs == 16 ){
            memcpy( orig_coefs, dct, sizeof(dctcoef)*16 );
            if( !quant_4x4_dc_c( dct, quant_mf[0] >> 1, quant_bias[0] << 1 ) ) return 0;
            for(int i=0;i<16;i++) quant_coefs[i]=dct[zigzag[i]];
        } else {
            memcpy( orig_coefs, dct, sizeof(dctcoef)*num_coefs );
            int nz = quant_2x2_dc_c( &dct[0], quant_mf[0] >> 1, quant_bias[0] << 1 );
            if( num_coefs == 8 ) nz |= quant_2x2_dc_c( &dct[4], quant_mf[0] >> 1, quant_bias[0] << 1 );
            if( !nz ) return 0;
            for( int i = 0; i < num_coefs; i++ ) quant_coefs[i] = dct[zigzag[i]];
        }
    } else {
        if( num_coefs == 64 ){
            memcpy( orig_coefs, dct, sizeof(dctcoef)*64 );
            if( !quant_8x8_c( dct, quant_mf, quant_bias ) ) return 0;
            for(int i=0;i<64;i++) quant_coefs[i]=dct[zigzag[i]];
        } else {
            memcpy( orig_coefs, dct, sizeof(dctcoef)*16 );
            if( !quant_4x4_c( dct, quant_mf, quant_bias ) ) return 0;
            for(int i=0;i<16;i++) quant_coefs[i]=dct[zigzag[i]];
        }
    }
    int last_nnz = coeff_last_from( quant_coefs+b_ac, 0, num_coefs-b_ac )+b_ac;
    uint8_t *cabac_state = tc->level;
    if( last_nnz == 0 && !dc ){
        int cost_sig = x264_cabac_size_decision_noup2( &cabac_state_sig[0], 1 )
                     + x264_cabac_size_decision_noup2( &cabac_state_last[0], 1 );
        dct[0] = trellis_dc_shortcut( orig_coefs[0], quant_coefs[0], unquant_mf[0], coef_weight2[0], lambda2, cabac_state, cost_sig );
        return !!dct[0]; }
    trellis_level_t level_tree[64*8*2]; int levels_used = 1;
    trellis_node_t nodes[2][8] = {0}; trellis_node_t *nodes_cur = nodes[0]; trellis_node_t *nodes_prev = nodes[1]; trellis_node_t *bnode;
    for( int j = 1; j < 8; j++ ) nodes_cur[j].score = TRELLIS_SCORE_MAX;
    nodes_cur[0].score = TRELLIS_SCORE_BIAS; nodes_cur[0].level_idx = 0;
    level_tree[0].abs_level = 0; level_tree[0].next = 0;
    uint8_t level_state[16]; memcpy( level_state, cabac_state, 10 );
    level_state[12] = cabac_state[0]; level_state[13] = cabac_state[4]; level_state[14] = cabac_state[8]; level_state[15] = cabac_state[9];
    int i = last_nnz;
#define TRELLIS_LOOP(ctx_hi)\
    for( ; i >= b_ac; i-- )\
    {\
        if( !quant_coefs[i] )\
        {\
            if( !ctx_hi )\
            {\
                int sigindex = !dc && num_coefs == 64 ? x264_significant_coeff_flag_offset_8x8_flat[b_interlaced*64+i] :\
                               b_chroma && dc && num_coefs == 8 ? x264_coeff_flag_offset_chroma_422_dc[i<6?i:6] : i;\
                uint64_t cost_sig0 = x264_cabac_size_decision_noup2( &cabac_state_sig[sigindex], 0 )\
                                   * (uint64_t)lambda2 >> ( CABAC_SIZE_BITS - LAMBDA_BITS );\
                nodes_cur[0].score -= cost_sig0;\
            }\
            for( int j = 1; j < (ctx_hi?8:4); j++ )\
                SET_LEVEL( nodes_cur[j], nodes_cur[j], 0 );\
            continue;\
        }\
        int sign_coef = orig_coefs[zigzag[i]];\
        int abs_coef = abs( sign_coef );\
        int q = abs( quant_coefs[i] );\
        int cost_siglast[3];\
        { trellis_node_t *tmp=nodes_cur; nodes_cur=nodes_prev; nodes_prev=tmp; }\
        for( int j = ctx_hi; j < 8; j++ ) nodes_cur[j].score = TRELLIS_SCORE_MAX;\
        if( i < num_coefs-1 || ctx_hi )\
        {\
            int sigindex  = !dc && num_coefs == 64 ? x264_significant_coeff_flag_offset_8x8_flat[b_interlaced*64+i] :\
                            b_chroma && dc && num_coefs == 8 ? x264_coeff_flag_offset_chroma_422_dc[i<6?i:6] : i;\
            int lastindex = !dc && num_coefs == 64 ? x264_last_coeff_flag_offset_8x8[i] :\
                            b_chroma && dc && num_coefs == 8 ? x264_coeff_flag_offset_chroma_422_dc[i<6?i:6] : i;\
            cost_siglast[0] = x264_cabac_size_decision_noup2( &cabac_state_sig[sigindex], 0 );\
            int cost_sig1   = x264_cabac_size_decision_noup2( &cabac_state_sig[sigindex], 1 );\
            cost_siglast[1] = x264_cabac_size_decision_noup2( &cabac_state_last[lastindex], 0 ) + cost_sig1;\
            if( !ctx_hi ) cost_siglast[2] = x264_cabac_size_decision_noup2( &cabac_state_last[lastindex], 1 ) + cost_sig1;\
        } else { cost_siglast[0] = cost_siglast[1] = cost_siglast[2] = 0; }\
        uint64_t ssd0[2], ssd1[2];\
        for( int k = 0; k < 2; k++ )\
        {\
            int abs_level = q-1+k;\
            int unquant_abs_level = (((dc?unquant_mf[0]<<1:unquant_mf[zigzag[i]]) * abs_level + 128) >> 8);\
            int d = abs_coef - unquant_abs_level;\
            if( i_psy_trellis && i && !dc && !b_chroma ) { /* dead in subset */ ssd1[k]=0; }\
            else ssd1[k] = (int64_t)d*d * (dc?256:coef_weight2[zigzag[i]]);\
            ssd0[k] = ssd1[k];\
            if( !i && !dc && !ctx_hi )\
            {\
                d = sign_coef - ((SIGN(unquant_abs_level, sign_coef) + 8)&~15);\
                ssd0[k] = (int64_t)d*d * coef_weight2[zigzag[i]];\
            }\
        }\
        switch( q )\
        {\
        case 1:\
            ssd1[0] += (uint64_t)cost_siglast[0] * lambda2 >> ( CABAC_SIZE_BITS - LAMBDA_BITS );\
            levels_used = trellis_coef0_##ctx_hi( ssd0[0]-ssd1[0], nodes_cur, nodes_prev, level_tree, levels_used );\
            levels_used = trellis_coef1_##ctx_hi( ssd0[1]-ssd1[0], ssd1[1]-ssd1[0], cost_siglast, nodes_cur, nodes_prev, level_tree, levels_used, lambda2, level_state );\
            goto next##ctx_hi;\
        case 2:\
            levels_used = trellis_coef1_##ctx_hi( ssd0[0], ssd1[0], cost_siglast, nodes_cur, nodes_prev, level_tree, levels_used, lambda2, level_state );\
            levels_used = trellis_coefn_##ctx_hi( q, ssd0[1], ssd1[1], cost_siglast, nodes_cur, nodes_prev, level_tree, levels_used, lambda2, level_state, levelgt1_ctx );\
            goto next1;\
        default:\
            levels_used = trellis_coefn_##ctx_hi( q-1, ssd0[0], ssd1[0], cost_siglast, nodes_cur, nodes_prev, level_tree, levels_used, lambda2, level_state, levelgt1_ctx );\
            levels_used = trellis_coefn_##ctx_hi( q, ssd0[1], ssd1[1], cost_siglast, nodes_cur, nodes_prev, level_tree, levels_used, lambda2, level_state, levelgt1_ctx );\
            goto next1;\
        }\
        next##ctx_hi:;\
    }\
    bnode = &nodes_cur[ctx_hi];\
    for( int j = ctx_hi+1; j < (ctx_hi?8:4); j++ )\
        if( nodes_cur[j].score < bnode->score ) bnode = &nodes_cur[j];
    TRELLIS_LOOP(0);
    if( bnode == &nodes_cur[0] ){
        if( num_coefs == 16 && !dc ) memset( dct, 0, 16 * sizeof(dctcoef) );
        return 0; }
    if( 0 ){ TRELLIS_LOOP(1); }
    int level = bnode->level_idx;
    for( i = b_ac; i <= last_nnz; i++ ){
        dct[zigzag[i]] = SIGN(level_tree[level].abs_level, dct[zigzag[i]]);
        level = level_tree[level].next; }
    return 1;
}

// ---------------- fixtures / driver ----------------
static int failures = 0;
static long total_blocks = 0;

struct Config { int num_coefs, b_ac, b_chroma, dc, b_interlaced, qp; int lambda2_override; const char* name; };

static const uint8_t zigzag2x2[4]={0,1,2,3};
static const uint8_t zigzag2x4[8]={0,2,1,4,6,3,5,7};
static std::vector<uint8_t> get_zigzag(const Config&c){
    std::vector<uint8_t> z(64,0);
    if(c.dc && c.num_coefs==8) for(int i=0;i<8;i++)z[i]=zigzag2x4[i];
    else if(c.dc && c.num_coefs==4) for(int i=0;i<4;i++)z[i]=zigzag2x2[i];
    else if(c.num_coefs==64) for(int i=0;i<64;i++)z[i]=x264_zigzag_scan8_flat[c.b_interlaced*64+i];
    else for(int i=0;i<16;i++)z[i]=x264_zigzag_scan4_flat[c.b_interlaced*16+i];
    return z; }

// Real x264 set.c flat-CQM tables for the given qp (mirrors the formulas
// used in shaders/residual.comp): mf=SHIFT(base,qp/6-1), bias0=(1<<15)/mf,
// unquant=(1<<(qp/6+23))/base. Supplied identically to C ref and GPU.
static void qp_tables(int qp, int out_i, uint32_t mf[64], uint32_t bias[64], int32_t unq[64]){
    static const uint16_t qscale[6][3] = {
        {13107,8066,5243},{11916,7490,4660},{10082,6554,4194},
        {9362,5825,3647},{8192,5243,3355},{7282,4559,2893}};
    (void)out_i;
    for(int i=0;i<64;i++){
        int cat = (i&1) + ((i>>2)&1);
        int base = qscale[qp%6][cat<3?cat:2];
        int s = qp/6 - 1;
        int j = s<=0 ? (base << -s) : ((base + (1<<(s-1))) >> s);
        mf[i]=(uint32_t)j;
        bias[i]=(uint32_t)((1<<15)/j);
        unq[i]=int32_t((1u << (qp/6+23)) / uint32_t(base));
    }
}

static void run_config(byteexact::Gpu&gpu, const char* spv, const Config&cfg, int nblocks, uint32_t seed){
    std::mt19937 rng(seed);
    auto zig = get_zigzag(cfg);
    int lambda2 = cfg.lambda2_override>0 ? cfg.lambda2_override
        : x264_trellis_lambda2_tab_flat[(cfg.qp>=0?cfg.qp:26)]; // inter row, qp index
    std::vector<std::vector<uint32_t>> bufs(7);
    bufs[0].assign(nblocks*64,0); bufs[1].assign(nblocks*64,0); bufs[2].assign(nblocks*64,0);
    bufs[3].assign(nblocks*64,0); bufs[4].assign(nblocks*36,0);
    bufs[5].assign(nblocks*64,0); bufs[6].assign(nblocks,0xdeadbeefu);
    struct BlockIn{ int32_t dct[64]; uint32_t mf[64],bias[64]; int32_t unq[64]; uint8_t sig[64],last[64],lvl[16]; };
    std::vector<BlockIn> ins(nblocks);
    for(int b=0;b<nblocks;b++){
        BlockIn &in = ins[b]; memset(&in,0,sizeof(in));
        uint32_t mf[64],bias[64]; int32_t unq[64]; qp_tables(cfg.qp,0,mf,bias,unq);
        memcpy(in.mf,mf,sizeof(mf)); memcpy(in.bias,bias,sizeof(bias)); memcpy(in.unq,unq,sizeof(unq));
        int pattern = b % 8;
        for(int i=0;i<cfg.num_coefs;i++){
            int v=0;
            switch(pattern){
                case 0: v = int(rng()%4001)-2000; break;                 // random small
                case 1: v = int(rng()%40001)-20000; break;                // random large
                case 2: v = 0; break;                                     // all zero
                case 3: v = (i==0)? (int(rng()%20001)-10000) : 0; break;  // DC only
                case 4: v = (i==cfg.num_coefs/2)? 15000 : (i==cfg.num_coefs-1? -12000:0); break; // sparse
                case 5: v = ((i%2)?-1:1) * (9000 + int(rng()%11000)); break; // saturated
                case 6: v = (i>0 && i%5==0)? int(rng()%601)-300 : 0; break; // AC sparse small
                case 7: v = int(rng()%81)-40; break;                      // tiny (quantizes to 0/1/2)
            }
            if(cfg.dc && cfg.b_ac==0 && i>0 && pattern==3) v=0;
            in.dct[i]=v;
        }
        for(int i=0;i<64;i++){ in.sig[i]=rng()%128; in.last[i]=rng()%128; }
        for(int i=0;i<16;i++) in.lvl[i]=rng()%128;
        for(int i=0;i<64;i++){ bufs[0][b*64+i]=uint32_t(in.dct[i]); bufs[1][b*64+i]=mf[i]; bufs[2][b*64+i]=bias[i]; bufs[3][b*64+i]=uint32_t(unq[i]); }
        for(int i=0;i<64;i++) bufs[4][b*36 + i/4] |= uint32_t(in.sig[i]) << ((i%4)*8);
        for(int i=0;i<64;i++) bufs[4][b*36 + 16 + i/4] |= uint32_t(in.last[i]) << ((i%4)*8);
        for(int i=0;i<16;i++) bufs[4][b*36 + 32 + i/4] |= uint32_t(in.lvl[i]) << ((i%4)*8);
    }
    std::vector<uint32_t> push = {uint32_t(nblocks), uint32_t(cfg.num_coefs), uint32_t(cfg.b_ac),
        uint32_t(cfg.b_chroma), uint32_t(cfg.dc), 0, uint32_t(cfg.b_interlaced), uint32_t(lambda2)};
    gpu.run(spv, bufs, push, uint32_t(nblocks));
    // C reference
    for(int b=0;b<nblocks;b++){
        BlockIn &in = ins[b];
        dctcoef dct[64]; memcpy(dct,in.dct,sizeof(dct));
        TrellisCtx tc{ in.sig, in.last, in.lvl, cfg.b_interlaced };
        int nz = quant_trellis_cabac_ref(dct, in.mf, in.bias, in.unq, zig.data(), lambda2, cfg.b_ac, cfg.b_chroma, cfg.dc, cfg.num_coefs, &tc);
        total_blocks++;
        uint32_t gpu_nz = bufs[6][b];
        if(int(gpu_nz)!=nz){ std::cerr<<"FAIL "<<cfg.name<<" block "<<b<<" nz gpu="<<gpu_nz<<" ref="<<nz<<"\n"; failures++; continue; }
        for(int i=0;i<64;i++){
            int32_t gv = int32_t(bufs[5][b*64+i]);
            int32_t ev = i<cfg.num_coefs ? dct[i] : 0;
            if(gv!=ev){
                std::cerr<<"FAIL "<<cfg.name<<" block "<<b<<" coef "<<i<<" gpu="<<gv<<" ref="<<ev<<" (in="<<in.dct[i]<<")\n";
                if(failures<2){
                    std::cerr<<" in: "; for(int t=0;t<16;t++) std::cerr<<in.dct[t]<<(t<15?",":"\n");
                    std::cerr<<" mf: "; for(int t=0;t<16;t++) std::cerr<<in.mf[t]<<(t<15?",":"\n");
                    std::cerr<<" bias: "; for(int t=0;t<16;t++) std::cerr<<in.bias[t]<<(t<15?",":"\n");
                    std::cerr<<" unq: "; for(int t=0;t<16;t++) std::cerr<<in.unq[t]<<(t<15?",":"\n");
                    std::cerr<<" gpu: "; for(int t=0;t<16;t++) std::cerr<<int32_t(bufs[5][b*64+t])<<(t<15?",":"\n");
                    std::cerr<<" ref: "; for(int t=0;t<16;t++) std::cerr<<dct[t]<<(t<15?",":"\n");
                    std::cerr<<" sig: "; for(int t=0;t<16;t++) std::cerr<<int(in.sig[t])<<(t<15?",":"\n");
                    std::cerr<<" last: "; for(int t=0;t<16;t++) std::cerr<<int(in.last[t])<<(t<15?",":"\n");
                    std::cerr<<" lvl: "; for(int t=0;t<10;t++) std::cerr<<int(in.lvl[t])<<(t<9?",":"\n");
                }
                failures++; break;
            }
        }
    }
    std::cout<<"config "<<cfg.name<<" qp="<<cfg.qp<<" lambda2="<<lambda2<<" blocks="<<nblocks<<" done\n";
}

int main(int argc,char**argv){
    if(argc<2){ std::cerr<<"usage: rdo_trellis_parity <spv>\n"; return 2; }
    x264_rdo_init_unary();
    byteexact::Gpu gpu;
    const int NB = 64;
    uint32_t seed = 1000;
    // 4x4 only (production trellisQuantize44 scope), real QP tables
    for(int qp : {17,26,30,38}){
        run_config(gpu,argv[1],{16,1,0,0,0,qp,-1,"4x4-luma-ac"},NB,seed++);
        run_config(gpu,argv[1],{16,0,0,0,0,qp,-1,"4x4-luma"},NB,seed++);
        run_config(gpu,argv[1],{16,1,1,0,0,qp,-1,"4x4-chroma-ac"},NB,seed++);
    }
    std::cout<<"max levels_used (C level_tree capacity 1024)="<<g_max_levels<<"\n";
    std::cout<<"total blocks="<<total_blocks<<" failures="<<failures<<"\n";
    if(failures){ std::cout<<"FAIL\n"; return 1; }
    std::cout<<"PASS ("<<total_blocks<<" blocks)\n";
    return 0;
}
