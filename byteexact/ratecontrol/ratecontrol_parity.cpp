// SPDX-License-Identifier: GPL-2.0-or-later
// Parity driver for byteexact/ratecontrol/ratecontrol.comp
// C reference functions below are copied verbatim (or, where marked, with
// only the documented fixture simplifications: 1 thread, no lookahead, no
// zones, no AQ/mbtree, no row-MB RC) from x264-vulkan/encoder/ratecontrol.c
// (upstream snapshot in this repo). Types are the minimal x264_t stubs
// needed to run those bodies unchanged.
#include "../harness/parity_harness.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

// ---- minimal stubs (common/base.h, common/common.h, encoder/ratecontrol.h)
#define QP_BD_OFFSET 0
#define QP_MAX 51
#define BASE_FRAME_DURATION (0.04f)
#define MIN_FRAME_DURATION (0.01f)
#define MAX_FRAME_DURATION (1.00f)
#define FILLER_OVERHEAD 6 // common.h: NALU_OVERHEAD(5)+1
enum { SLICE_TYPE_P = 0, SLICE_TYPE_B = 1, SLICE_TYPE_I = 2 };
enum { X264_RC_CQP = 0, X264_RC_CRF = 1, X264_RC_ABR = 2 };
template<class T> static T XMIN(T a, T b){ return a<b?a:b; }
template<class T> static T XMAX(T a, T b){ return a>b?a:b; }
static inline double clip3f_(double v,double lo,double hi){ return v<lo?lo:(v>hi?hi:v); } // x264_clip3f
static inline int clip3_(int v,int lo,int hi){ return v<lo?lo:(v>hi?hi:v); }              // x264_clip3
// common/osdep.h: log2f macro
#define x264_log2f_macro(x) (logf(x)/0.693147180559945f)
#define CLIP_DURATION_(f) clip3f_((f),MIN_FRAME_DURATION,MAX_FRAME_DURATION)

typedef struct { float coeff_min, coeff, count, decay, offset; } predictor_t;
typedef struct { int tex_bits, mv_bits, misc_bits; } rce_min_t; // for qscale2bits (2pass only; unused in 1pass fixtures except B planned in 2pass branch)

typedef struct {
    int pict_type;
    double qscale;
    int tex_bits, mv_bits, misc_bits;
    double blurred_complexity;
    int i_count;
    int64_t i_duration;
} ratecontrol_entry_t;

typedef struct {
    // constants
    int b_abr, b_2pass, b_vbv, b_vbv_min_rate;
    double fps, bitrate, rate_tolerance, qcompress;
    int nmb;
    int qp_constant[3];
    // current frame
    float qpm, qpa_rc, qp_novbv;
    // VBV
    double buffer_size;
    int64_t buffer_fill_final, buffer_fill_final_min;
    double buffer_fill, buffer_rate, vbv_max_rate;
    predictor_t pred[3];
    predictor_t pred_b_from_p;
    int single_frame_vbv;
    float rate_factor_max_increment;
    // ABR
    int last_satd;
    double last_rceq, cplxr_sum;
    int64_t filler_bits_sum;
    double wanted_bits_window, cbr_decay, short_term_cplxsum, short_term_cplxcount;
    double rate_factor_constant, ip_offset, pb_offset;
    // 2pass-era shared state used by 1pass paths
    double last_qscale, last_qscale_for[3];
    int last_non_b_pict_type;
    double accum_p_qp, accum_p_norm, last_accum_p_norm;
    double lmin[3], lmax[3], lstep;
    double frame_size_planned, frame_size_estimated, frame_size_maximum;
    int bframes, bframe_bits;
} Rc;

// ---- verbatim: ratecontrol.c lines 203-223 ---------------------------------
static inline float qp2qscale( float qp )
{
    return 0.85f * powf( 2.0f, ( qp - (12.0f + QP_BD_OFFSET) ) / 6.0f );
}
static inline float qscale2qp( float qscale )
{
    return (12.0f + QP_BD_OFFSET) + 6.0f * log2f( qscale/0.85f );
}
static inline double qscale2bits( ratecontrol_entry_t *rce, double qscale )
{
    if( qscale<0.1 )
        qscale = 0.1;
    return (rce->tex_bits + .1) * pow( rce->qscale / qscale, 1.1 )
           + rce->mv_bits * pow( XMAX(rce->qscale, 1.) / XMAX(qscale, 1.), 0.5 )
           + rce->misc_bits;
}

// ---- verbatim: lines 2109-2134 ---------------------------------------------
static float predict_size( predictor_t *p, float q, float var )
{
    return (p->coeff*var + p->offset) / (q*p->count);
}
static void update_predictor( predictor_t *p, float q, float var, float bits )
{
    float range = 1.5;
    if( var < 10 )
        return;
    float old_coeff = p->coeff / p->count;
    float old_offset = p->offset / p->count;
    float new_coeff = XMAX( (bits*q - old_offset) / var, p->coeff_min );
    float new_coeff_clipped = clip3f_( new_coeff, old_coeff/range, old_coeff*range );
    float new_offset = bits*q - new_coeff_clipped * var;
    if( new_offset >= 0 )
        new_coeff = new_coeff_clipped;
    else
        new_offset = 0;
    p->count  *= p->decay;
    p->coeff  *= p->decay;
    p->offset *= p->decay;
    p->count  ++;
    p->coeff  += new_coeff;
    p->offset += new_offset;
}

// ---- fixture frame (stands in for h->fenc/h->fref/h->sh fields) ------------
struct FrameIn {
    int pict_type;      // SLICE_TYPE_*
    int satd;           // x264_rc_analyse_slice() result (last_satd)
    int bits;           // actual encoded bits (ratecontrol_end argument)
    int cpb_duration;   // fenc->i_cpb_duration
    float f_duration;   // fenc->f_duration
    double frame_size_maximum; // computed by start() MinCR formula (driver)
    int overhead;       // ratecontrol_start overhead argument
    int force_qp;       // i_force_qp (0 = X264_QP_AUTO)
    int i_bframes;      // fenc->i_bframes
    // B-frame reference inputs (fref_nearest stubs)
    float b_q0, b_q1; int b_dt0, b_dt1; int b_flags; // 1:i0I 2:i1I 4:ref0BREF 8:ref1BREF 16:kept 32:last_minigop
    int ref_satd;       // fref[1][last]->i_satd
    float planned_dur[16]; // f_planned_cpb_duration[]
};
struct Config {
    std::string name;
    int rc_method;
    int fps_num, fps_den;
    int i_bitrate_kb;
    float rate_tolerance;
    float qcompress;
    int nmb;
    int qp_constant;
    int qp_min, qp_max, qp_step;
    float ip_factor, pb_factor;
    int has_bframe; // for CRF base_cplx (120 vs 80)
    float rf_constant;
    float rf_max_increment; // already resolved (f_rf_constant_max - f_rf_constant if >0)
    int vbv_max_kb, vbv_buf_kb; // 0 = no VBV
    float vbv_buffer_init;
    int filler;
    int avcintra_class;
    int annexb;
    int keyint_max;
    int time_scale, num_units;
    int level_idc;
    int mincr;
    double mbps;
};
struct Ctx {
    Rc rc;
    Config cfg;
    int i_frame_out; // h->i_frame (encode order index in fixtures)
    int64_t stat_bytes; // 8* inverse: sum of frame sizes in bytes
    int dbg_under=0, dbg_over=0, dbg_filler_frames=0;
    // resolved VBV params (init_reconfigurable, non-HRD)
    int vbv_buffer_size_kb, vbv_max_bitrate_kb, bitrate_unscaled, cpb_size_unscaled;
};

// ---- verbatim init snippets: ratecontrol_new (744-818 subset) +
//      init_reconfigurable (638-741 subset, b_init=1, i_nal_hrd=0, no mbtree)
static void rc_init(Ctx& c){
    Rc& rc = c.rc; const Config& p = c.cfg;
    memset(&rc,0,sizeof(rc));
    rc.b_abr = p.rc_method != X264_RC_CQP; // && !b_stat_read
    rc.b_2pass = 0;
    rc.fps = (float)p.fps_num / p.fps_den;
    rc.qcompress = p.qcompress; // b_mb_tree=0 path
    rc.bitrate = p.i_bitrate_kb * 1000.;
    rc.rate_tolerance = p.rate_tolerance;
    rc.nmb = p.nmb;
    rc.last_non_b_pict_type = -1;
    rc.cbr_decay = 1.0;
    if(rc.rate_tolerance < 0.01) rc.rate_tolerance = 0.01;

    // init_reconfigurable
    if(p.rc_method == X264_RC_CRF){
        double base_cplx = p.nmb * (p.has_bframe ? 120 : 80);
        double mbtree_offset = 0; // b_mb_tree=0
        rc.rate_factor_constant = pow( base_cplx, 1 - rc.qcompress )
                                 / qp2qscale( p.rf_constant + (float)mbtree_offset + QP_BD_OFFSET );
    }
    if(p.vbv_max_kb > 0 && p.vbv_buf_kb > 0){
        c.vbv_max_bitrate_kb = p.vbv_max_kb;
        c.vbv_buffer_size_kb = p.vbv_buf_kb;
        if(c.vbv_buffer_size_kb < (int)(p.vbv_max_kb / rc.fps)){
            c.vbv_buffer_size_kb = (int)(p.vbv_max_kb / rc.fps);
        }
        int kilobit_size = p.avcintra_class ? 1024 : 1000;
        int vbv_buffer_size = c.vbv_buffer_size_kb * kilobit_size;
        int vbv_max_bitrate = c.vbv_max_bitrate_kb * kilobit_size;
        c.bitrate_unscaled = vbv_max_bitrate;
        c.cpb_size_unscaled = vbv_buffer_size;
        rc.buffer_rate = vbv_max_bitrate / rc.fps;
        rc.vbv_max_rate = vbv_max_bitrate;
        rc.buffer_size = vbv_buffer_size;
        rc.single_frame_vbv = rc.buffer_rate * 1.1 > rc.buffer_size;
        if(rc.b_abr && p.rc_method == X264_RC_ABR)
            rc.cbr_decay = 1.0 - rc.buffer_rate / rc.buffer_size
                          * 0.5 * XMAX(0., 1.5 - rc.buffer_rate * rc.fps / rc.bitrate);
        rc.rate_factor_max_increment = p.rf_max_increment;
        float vbi = p.vbv_buffer_init;
        if(vbi > 1.) vbi = (float)clip3f_( vbi / p.vbv_buf_kb, 0, 1 );
        vbi = (float)clip3f_( XMAX( (double)vbi, rc.buffer_rate / rc.buffer_size ), 0, 1);
        rc.buffer_fill_final = rc.buffer_fill_final_min = (int64_t)(rc.buffer_size * vbi * p.time_scale);
        rc.b_vbv = 1;
        rc.b_vbv_min_rate = !rc.b_2pass && p.rc_method == X264_RC_ABR && p.vbv_max_kb <= p.i_bitrate_kb;
    }
    if(rc.b_abr){
#define ABR_INIT_QP_F (( p.rc_method == X264_RC_CRF ? p.rf_constant : 24 ) + QP_BD_OFFSET)
        rc.accum_p_norm = .01;
        rc.accum_p_qp = ABR_INIT_QP_F * rc.accum_p_norm;
        rc.cplxr_sum = .01 * pow( 7.0e5, rc.qcompress ) * pow( p.nmb, 0.5 );
        rc.wanted_bits_window = 1.0 * rc.bitrate / rc.fps;
        rc.last_non_b_pict_type = SLICE_TYPE_I;
    }
    rc.ip_offset = 6.0 * x264_log2f_macro( p.ip_factor );
    rc.pb_offset = 6.0 * x264_log2f_macro( p.pb_factor );
    rc.qp_constant[SLICE_TYPE_P] = p.qp_constant;
    rc.qp_constant[SLICE_TYPE_I] = clip3_( (int)( p.qp_constant - rc.ip_offset + 0.5 ), 0, QP_MAX );
    rc.qp_constant[SLICE_TYPE_B] = clip3_( (int)( p.qp_constant + rc.pb_offset + 0.5 ), 0, QP_MAX );
    rc.lstep = pow( 2, p.qp_step / 6.0 );
    rc.last_qscale = qp2qscale( 26 + QP_BD_OFFSET );
    static const float pred_coeff_table[3] = { 1.0, 1.0, 1.5 };
    for(int i=0;i<3;i++){
        rc.last_qscale_for[i] = qp2qscale( ABR_INIT_QP_F );
        rc.lmin[i] = qp2qscale( p.qp_min );
        rc.lmax[i] = qp2qscale( p.qp_max );
        rc.pred[i].coeff_min = pred_coeff_table[i] / 2;
        rc.pred[i].coeff = pred_coeff_table[i];
        rc.pred[i].count = 1.0;
        rc.pred[i].decay = 0.5;
        rc.pred[i].offset = 0.0;
    }
    rc.pred_b_from_p.coeff_min = 0.5 / 2;
    rc.pred_b_from_p.coeff = 0.5;
    rc.pred_b_from_p.count = 1.0;
    rc.pred_b_from_p.decay = 0.5;
    rc.pred_b_from_p.offset = 0.0;
    c.i_frame_out = 0;
    c.stat_bytes = 0;
}

// accumulator update: verbatim lines 1410-1420 (h->sh.i_type from frame)
static void accum_p_qp_update(Rc* rc, float qp, int slice_type){
    rc->accum_p_qp   *= .95;
    rc->accum_p_norm *= .95;
    rc->accum_p_norm += 1;
    if( slice_type == SLICE_TYPE_I )
        rc->accum_p_qp += qp + rc->ip_offset;
    else
        rc->accum_p_qp += qp;
}

// ---- verbatim get_qscale non-mbtree branch: lines 2003-2035 (zone=nil) -----
static double get_qscale_ref(Ctx& c, ratecontrol_entry_t *rce, double rate_factor, int pict_type_for_fallback){
    Rc* rcc = &c.rc;
    double q;
    q = pow( rce->blurred_complexity, 1 - rcc->qcompress );
    if( !std::isfinite(q) || rce->tex_bits + rce->mv_bits == 0 )
        q = rcc->last_qscale_for[pict_type_for_fallback];
    else
    {
        rcc->last_rceq = q;
        q /= rate_factor;
        rcc->last_qscale = q;
    }
    return q;
}

// ---- verbatim clip_qscale 1-pass branch: lines 2242-2263 -------------------
static double clip_qscale_ref(Ctx& c, int pict_type, double q){
    Rc* rcc = &c.rc;
    double lmin = rcc->lmin[pict_type];
    double lmax = rcc->lmax[pict_type];
    if( rcc->rate_factor_max_increment )
        lmax = XMIN( lmax, (double)qp2qscale( rcc->qp_novbv + rcc->rate_factor_max_increment ) );
    if( lmin==lmax )
        return lmin;
    else
        return clip3f_( q, lmin, lmax );
}

// ---- verbatim vbv_pass1 no-lookahead branch: lines 2266-2397 (i_lookahead=0,
//      h->sh.i_type == pict_type, single thread) ------------------------------
static double vbv_pass1_ref(Ctx& c, int pict_type, double q, const FrameIn& f){
    Rc* rcc = &c.rc;
    if( rcc->b_vbv && rcc->last_satd > 0 )
    {
        double q0 = q;
        double fenc_cpb_duration = (double)f.cpb_duration * c.cfg.num_units / c.cfg.time_scale;
        if( ( pict_type == SLICE_TYPE_P ||
            ( pict_type == SLICE_TYPE_I && rcc->last_non_b_pict_type == SLICE_TYPE_I ) ) &&
            rcc->buffer_fill/rcc->buffer_size < 0.5 )
        {
            q /= clip3f_( 2.0*rcc->buffer_fill/rcc->buffer_size, 0.5, 1.0 );
        }
        double bits = predict_size( &rcc->pred[pict_type], (float)q, rcc->last_satd );
        double max_fill_factor = c.vbv_buffer_size_kb >= 5*c.vbv_max_bitrate_kb / rcc->fps ? 2 : 1;
        double min_fill_factor = rcc->single_frame_vbv ? 1 : 2;
        if( bits > rcc->buffer_fill/max_fill_factor )
        {
            double qf = clip3f_( rcc->buffer_fill/(max_fill_factor*bits), 0.2, 1.0 );
            q /= qf;
            bits *= qf;
        }
        if( bits < rcc->buffer_rate/min_fill_factor )
        {
            double qf = clip3f_( bits*min_fill_factor/rcc->buffer_rate, 0.001, 1.0 );
            q *= qf;
        }
        q = XMAX( q0, q );
        if( pict_type == SLICE_TYPE_P && !rcc->single_frame_vbv )
        {
            int nb = rcc->bframes;
            double bits2 = predict_size( &rcc->pred[pict_type], (float)q, rcc->last_satd );
            double pbbits = bits2;
            double bbits = predict_size( &rcc->pred_b_from_p, (float)(q * c.cfg.pb_factor), rcc->last_satd );
            double bframe_cpb_duration = 0;
            for( int i = 0; i < nb; i++ )
                bframe_cpb_duration += f.planned_dur[i];
            if( bbits * nb > bframe_cpb_duration * rcc->vbv_max_rate )
            {
                nb = 0;
                bframe_cpb_duration = 0;
            }
            pbbits += nb * bbits;
            double minigop_cpb_duration = bframe_cpb_duration + fenc_cpb_duration;
            double space = rcc->buffer_fill + minigop_cpb_duration*rcc->vbv_max_rate - rcc->buffer_size;
            if( pbbits < space )
            {
                q *= XMAX( pbbits / space, bits2 / (0.5 * rcc->buffer_size) );
            }
            q = XMAX( q0/2, q );
        }
        if( !rcc->b_vbv_min_rate )
            q = XMAX( q0, q );
    }
    return clip_qscale_ref( c, pict_type, q );
}

// ---- verbatim rate_estimate_qscale 1-pass + B: lines 2400-2662
//      (single-thread: predicted_bits=total_bits; stat from Ctx) --------------
static float rate_estimate_ref(Ctx& c, const FrameIn& f){
    Rc* rcc = &c.rc;
    ratecontrol_entry_t rce = {0};
    int pict_type = f.pict_type;
    int64_t total_bits = 8*c.stat_bytes - rcc->filler_bits_sum;
    if( pict_type == SLICE_TYPE_B )
    {
        int i0 = (f.b_flags&1)!=0; int i1 = (f.b_flags&2)!=0;
        int dt0 = f.b_dt0, dt1 = f.b_dt1;
        float q0 = f.b_q0, q1 = f.b_q1;
        if( f.b_flags&4 ) q0 -= rcc->pb_offset/2;
        if( f.b_flags&8 ) q1 -= rcc->pb_offset/2;
        float q;
        if( i0 && i1 ) q = (q0 + q1) / 2 + rcc->ip_offset;
        else if( i0 ) q = q1;
        else if( i1 ) q = q0;
        else q = (q0*dt1 + q1*dt0) / (dt0 + dt1);
        if( f.b_flags&16 ) q += rcc->pb_offset/2;
        else q += rcc->pb_offset;
        rcc->qp_novbv = q;
        q = qp2qscale( q );
        rcc->frame_size_planned = predict_size( &rcc->pred_b_from_p, q, f.ref_satd );
        if( rcc->b_vbv )
        {
            double frame_size_maximum = XMIN( rcc->frame_size_maximum, XMAX( rcc->buffer_fill, 0.001 ) );
            if( rcc->frame_size_planned > frame_size_maximum )
            {
                q *= rcc->frame_size_planned / frame_size_maximum;
                rcc->frame_size_planned = frame_size_maximum;
            }
        }
        rcc->frame_size_estimated = rcc->frame_size_planned;
        rcc->last_satd = f.satd;
        return q;
    }
    else
    {
        double abr_buffer = 2 * rcc->rate_tolerance * rcc->bitrate;
        double predicted_bits = total_bits;
        double q;
        double wanted_bits, overflow = 1;
        rcc->last_satd = f.satd;
        rcc->short_term_cplxsum *= 0.5;
        rcc->short_term_cplxcount *= 0.5;
        rcc->short_term_cplxsum += rcc->last_satd / (CLIP_DURATION_(f.f_duration) / BASE_FRAME_DURATION);
        rcc->short_term_cplxcount ++;
        rce.tex_bits = rcc->last_satd;
        rce.blurred_complexity = rcc->short_term_cplxsum / rcc->short_term_cplxcount;
        rce.mv_bits = 0;
        rce.qscale = 1;
        rce.pict_type = pict_type;
        if( c.cfg.rc_method == X264_RC_CRF )
        {
            q = get_qscale_ref( c, &rce, rcc->rate_factor_constant, pict_type );
        }
        else
        {
            q = get_qscale_ref( c, &rce, rcc->wanted_bits_window / rcc->cplxr_sum, pict_type );
            if( !rcc->b_vbv_min_rate && rcc->last_satd )
            {
                int i_frame_done = c.i_frame_out;
                double time_done = i_frame_done / rcc->fps;
                wanted_bits = time_done * rcc->bitrate;
                if( wanted_bits > 0 )
                {
                    abr_buffer *= XMAX( 1., sqrt( time_done ) );
                    overflow = clip3f_( 1.0 + (predicted_bits - wanted_bits) / abr_buffer, .5, 2 );
                    q *= overflow;
                }
            }
        }
        if( pict_type == SLICE_TYPE_I && c.cfg.keyint_max > 1
            && rcc->last_non_b_pict_type != SLICE_TYPE_I )
        {
            q = qp2qscale( (float)(rcc->accum_p_qp / rcc->accum_p_norm) );
            q /= c.cfg.ip_factor;
        }
        else if( c.i_frame_out > 0 )
        {
            if( c.cfg.rc_method != X264_RC_CRF )
            {
                double lmin = rcc->last_qscale_for[pict_type] / rcc->lstep;
                double lmax = rcc->last_qscale_for[pict_type] * rcc->lstep;
                if( overflow > 1.1 && c.i_frame_out > 3 )
                    lmax *= rcc->lstep;
                else if( overflow < 0.9 )
                    lmin /= rcc->lstep;
                q = clip3f_(q, lmin, lmax);
            }
        }
        else if( c.cfg.rc_method == X264_RC_CRF && rcc->qcompress != 1 )
        {
            float abr_init_qp = (c.cfg.rc_method == X264_RC_CRF ? c.cfg.rf_constant : 24) + QP_BD_OFFSET;
            q = qp2qscale( abr_init_qp ) / c.cfg.ip_factor;
        }
        rcc->qp_novbv = qscale2qp( (float)q );
        q = vbv_pass1_ref( c, pict_type, q, f );
        rcc->last_qscale_for[pict_type] = rcc->last_qscale = q;
        if( c.i_frame_out == 0 )
            rcc->last_qscale_for[SLICE_TYPE_P] = q * c.cfg.ip_factor;
        rcc->frame_size_planned = predict_size( &rcc->pred[pict_type], (float)q, rcc->last_satd );
        if( rcc->b_vbv )
        {
            double frame_size_maximum = XMIN( rcc->frame_size_maximum, XMAX( rcc->buffer_fill, 0.001 ) );
            if( rcc->frame_size_planned > frame_size_maximum )
            {
                q *= rcc->frame_size_planned / frame_size_maximum;
                rcc->frame_size_planned = frame_size_maximum;
            }
            if( rcc->single_frame_vbv )
                rcc->frame_size_planned = XMIN( rcc->buffer_rate, frame_size_maximum );
        }
        rcc->frame_size_estimated = rcc->frame_size_planned;
        return (float)q;
    }
}

// ---- verbatim update_vbv_plan single-thread: lines 2217-2239 ----------------
static void update_vbv_plan_ref(Ctx& c, const FrameIn& f){
    Rc* rcc = &c.rc;
    rcc->buffer_fill = (double)rcc->buffer_fill_final_min / c.cfg.time_scale;
    rcc->buffer_fill = XMIN( rcc->buffer_fill, rcc->buffer_size );
    rcc->buffer_fill -= f.overhead;
}

// ---- verbatim update_vbv: lines 2137-2192 (rct==rcc single thread) ----------
static int update_vbv_ref(Ctx& c, int bits, const FrameIn& f){
    int filler = 0;
    int bitrate = c.bitrate_unscaled;
    Rc* rcc = &c.rc;
    int64_t buffer_size = (int64_t)c.cpb_size_unscaled * c.cfg.time_scale;
    if( rcc->last_satd >= rcc->nmb )
        update_predictor( &rcc->pred[f.pict_type], qp2qscale( rcc->qpa_rc ), rcc->last_satd, bits );
    if( !rcc->b_vbv )
        return filler;
    uint64_t buffer_diff = (uint64_t)bits * c.cfg.time_scale;
    rcc->buffer_fill_final -= buffer_diff;
    rcc->buffer_fill_final_min -= buffer_diff;
    if( rcc->buffer_fill_final_min < 0 ){
        c.dbg_under++;
        rcc->buffer_fill_final = rcc->buffer_fill_final_min = 0;
    }
    if( c.cfg.avcintra_class )
        buffer_diff = buffer_size;
    else
        buffer_diff = (uint64_t)bitrate * c.cfg.num_units * f.cpb_duration;
    rcc->buffer_fill_final += buffer_diff;
    rcc->buffer_fill_final_min += buffer_diff;
    if( rcc->buffer_fill_final > buffer_size )
    {
        c.dbg_over++;
        if( c.cfg.filler )
        {
            int64_t scale = (int64_t)c.cfg.time_scale * 8;
            filler = (int)((rcc->buffer_fill_final - buffer_size + scale - 1) / scale);
            int bits_out = c.cfg.avcintra_class ? filler * 8 : XMAX( (FILLER_OVERHEAD - c.cfg.annexb), filler ) * 8;
            buffer_diff = (uint64_t)bits_out * c.cfg.time_scale;
            rcc->buffer_fill_final -= buffer_diff;
            rcc->buffer_fill_final_min -= buffer_diff;
        }
        else
        {
            rcc->buffer_fill_final = XMIN( rcc->buffer_fill_final, buffer_size );
            rcc->buffer_fill_final_min = XMIN( rcc->buffer_fill_final_min, buffer_size );
        }
    }
    return filler;
}

struct RefOut {
    int qp_int; float qpm, qp_novbv, qscale_ret;
    int64_t bff, bffmin; int filler;
    double cplxr, last_rceq, buffer_fill, fsp, wanted;
};

// ---- x264_ratecontrol_start + _end subsets: lines 1432-1538, 1915-1948 -----
//      (no 2pass, no zones, no row-MB RC: qpa_rc = qpm*nmb/nmb as documented)
static RefOut run_frame_ref(Ctx& c, const FrameIn& f){
    Rc* rc = &c.rc;
    rc->frame_size_maximum = f.frame_size_maximum;
    if(rc->b_vbv){
        rc->buffer_rate = (double)f.cpb_duration * rc->vbv_max_rate * c.cfg.num_units / c.cfg.time_scale;
        update_vbv_plan_ref(c,f);
    }
    if(f.pict_type != SLICE_TYPE_B) rc->bframes = f.i_bframes;
    float q, qscale_ret = 0;
    if(rc->b_abr){
        qscale_ret = rate_estimate_ref(c,f);
        q = qscale2qp( qscale_ret );
    } else {
        if(f.pict_type == SLICE_TYPE_B && (f.b_flags&16))
            q = ( rc->qp_constant[SLICE_TYPE_B] + rc->qp_constant[SLICE_TYPE_P] ) / 2;
        else
            q = rc->qp_constant[f.pict_type];
    }
    if(f.force_qp != 0) q = f.force_qp - 1;
    q = (float)clip3f_( q, c.cfg.qp_min, c.cfg.qp_max );
    rc->qpm = q;
    rc->qpa_rc = q * rc->nmb; // no row RC: constant qpm
    accum_p_qp_update(rc, rc->qpm, f.pict_type);
    if(f.pict_type != SLICE_TYPE_B) rc->last_non_b_pict_type = f.pict_type;
    int qp_int = clip3_( (int)(rc->qpm + 0.5f), c.cfg.qp_min, c.cfg.qp_max );

    // end
    rc->qpa_rc /= rc->nmb;
    if(rc->b_abr){
        if(f.pict_type != SLICE_TYPE_B)
            rc->cplxr_sum += f.bits * qp2qscale( rc->qpa_rc ) / rc->last_rceq;
        else
            rc->cplxr_sum += f.bits * qp2qscale( rc->qpa_rc ) / (rc->last_rceq * c.cfg.pb_factor);
        rc->cplxr_sum *= rc->cbr_decay;
        rc->wanted_bits_window += f.f_duration * rc->bitrate;
        rc->wanted_bits_window *= rc->cbr_decay;
    }
    if(rc->b_vbv && f.pict_type == SLICE_TYPE_B){ // b_variable_qp = b_vbv (aq=0)
        rc->bframe_bits += f.bits;
        if(f.b_flags&32){
            update_predictor( &rc->pred_b_from_p, qp2qscale( rc->qpa_rc ), f.ref_satd, (float)(rc->bframe_bits / rc->bframes) );
            rc->bframe_bits = 0;
        }
    }
    int filler = update_vbv_ref(c, f.bits, f);
    rc->filler_bits_sum += filler * 8;
    c.stat_bytes += f.bits;
    c.i_frame_out++;

    RefOut o; o.qp_int=qp_int; o.qpm=rc->qpm; o.qp_novbv=rc->qp_novbv; o.qscale_ret=qscale_ret;
    o.bff=rc->buffer_fill_final; o.bffmin=rc->buffer_fill_final_min; o.filler=filler;
    o.cplxr=rc->cplxr_sum; o.last_rceq=rc->last_rceq; o.buffer_fill=rc->buffer_fill;
    o.fsp=rc->frame_size_planned; o.wanted=rc->wanted_bits_window;
    return o;
}

// ---- GPU state encoding ------------------------------------------------------
// word map shared with ratecontrol.comp (see README)
static uint32_t fbits(float f){ uint32_t u; memcpy(&u,&f,4); return u; }
static float ffrom(uint32_t u){ float f; memcpy(&f,&u,4); return f; }
static void put_ds(std::vector<uint32_t>& s, int idx, double d){
    float hi = (float)d; float lo = (float)(d - (double)hi);
    s[idx]=fbits(hi); s[idx+1]=fbits(lo);
}
static double get_ds(const std::vector<uint32_t>& s, int idx){ return (double)ffrom(s[idx]) + (double)ffrom(s[idx+1]); }

std::vector<uint32_t> build_state(const Ctx& c){
    std::vector<uint32_t> s(160,0);
    const Rc& rc=c.rc; const Config& p=c.cfg;
    s[0]=rc.b_abr; s[1]=rc.b_vbv; s[2]=rc.b_vbv_min_rate; s[3]=p.rc_method;
    s[4]=p.qp_min; s[5]=p.qp_max; s[6]=p.qp_step; s[7]=p.nmb;
    s[8]=rc.qp_constant[0]; s[9]=rc.qp_constant[1]; s[10]=rc.qp_constant[2];
    s[11]=fbits(p.ip_factor); s[12]=fbits(p.pb_factor);
    put_ds(s,13,rc.ip_offset); put_ds(s,15,rc.pb_offset);
    put_ds(s,17,rc.fps); put_ds(s,19,rc.bitrate); put_ds(s,21,rc.rate_tolerance);
    put_ds(s,23,rc.qcompress); put_ds(s,25,rc.cbr_decay);
    put_ds(s,27,rc.buffer_size); put_ds(s,29,rc.vbv_max_rate); put_ds(s,31,rc.buffer_rate);
    s[33]=rc.single_frame_vbv; put_ds(s,34,rc.rate_factor_constant);
    s[36]=fbits(rc.rate_factor_max_increment);
    for(int i=0;i<3;i++){ put_ds(s,37+i*2,rc.lmin[i]); put_ds(s,43+i*2,rc.lmax[i]); }
    put_ds(s,49,rc.lstep);
    s[51]=p.time_scale; s[52]=p.num_units; s[53]=c.bitrate_unscaled; s[54]=c.cpb_size_unscaled;
    s[55]=p.filler; s[56]=p.avcintra_class; s[57]=p.annexb;
    s[58]=c.vbv_buffer_size_kb; s[59]=c.vbv_max_bitrate_kb;
    s[60]=rc.b_vbv; s[61]=p.keyint_max;
    float abr_init_qp = (p.rc_method==X264_RC_CRF ? p.rf_constant : 24) + QP_BD_OFFSET;
    s[62]=fbits(abr_init_qp); s[63]=fbits(p.rf_constant);
    put_ds(s,64,rc.cplxr_sum); put_ds(s,66,rc.wanted_bits_window); put_ds(s,68,rc.last_rceq);
    put_ds(s,70,rc.short_term_cplxsum); put_ds(s,72,rc.short_term_cplxcount);
    put_ds(s,74,rc.last_qscale);
    for(int i=0;i<3;i++) put_ds(s,76+i*2,rc.last_qscale_for[i]);
    put_ds(s,82,rc.accum_p_qp); put_ds(s,84,rc.accum_p_norm);
    s[86]=(uint32_t)rc.last_non_b_pict_type; s[87]=rc.bframes; s[88]=rc.bframe_bits; s[89]=rc.last_satd;
    s[90]=fbits(rc.qp_novbv); s[91]=fbits(rc.qpm); s[92]=fbits(rc.qpa_rc);
    put_ds(s,93,rc.buffer_fill); put_ds(s,95,rc.frame_size_planned); put_ds(s,97,rc.frame_size_maximum);
    s[99]=(uint32_t)(rc.filler_bits_sum & 0xffffffffu); s[100]=(uint32_t)((uint64_t)rc.filler_bits_sum>>32);
    int64_t sb = c.stat_bytes;
    s[101]=(uint32_t)(sb & 0xffffffffu); s[102]=(uint32_t)((uint64_t)sb>>32);
    s[103]=(uint32_t)(rc.buffer_fill_final & 0xffffffffu); s[104]=(uint32_t)((uint64_t)rc.buffer_fill_final>>32);
    s[105]=(uint32_t)(rc.buffer_fill_final_min & 0xffffffffu); s[106]=(uint32_t)((uint64_t)rc.buffer_fill_final_min>>32);
    // 107/108 buffer_size_scaled computed by shader (initScaled=1)
    auto put_pred=[&](int base, const predictor_t& pr){
        s[base]=fbits(pr.coeff_min); s[base+1]=fbits(pr.coeff); s[base+2]=fbits(pr.count);
        s[base+3]=fbits(pr.decay); s[base+4]=fbits(pr.offset);
    };
    for(int i=0;i<3;i++) put_pred(109+i*5, rc.pred[i]);
    put_pred(124, rc.pred_b_from_p);
    return s;
}

std::vector<uint32_t> build_frames(const std::vector<FrameIn>& fs){
    std::vector<uint32_t> v; v.reserve(fs.size()*48);
    for(auto& f: fs){
        uint32_t w[48]={0};
        w[0]=f.pict_type; w[1]=f.satd; w[2]=f.bits; w[3]=f.cpb_duration; w[4]=fbits(f.f_duration);
        float hi=(float)f.frame_size_maximum; float lo=(float)(f.frame_size_maximum-(double)hi);
        w[5]=fbits(hi); w[6]=fbits(lo);
        w[7]=f.overhead; w[8]=f.force_qp; w[9]=f.i_bframes;
        w[10]=fbits(f.b_q0); w[11]=fbits(f.b_q1); w[12]=f.b_dt0; w[13]=f.b_dt1; w[14]=f.b_flags; w[15]=f.ref_satd;
        for(int i=0;i<16;i++) w[16+i]=fbits(f.planned_dur[i]);
        v.insert(v.end(), w, w+48);
    }
    return v;
}

// ---- fixture generation ------------------------------------------------------
struct Lcg { uint32_t s; uint32_t next(){ s=s*1664525u+1013904223u; return s; }
    int range(int lo,int hi){ return lo + (int)(next() % (uint32_t)(hi-lo+1)); } };

double fsm_for(const Config& cfg, const FrameIn& f, int idx){
    // start() MinCR formula, level_idc<60 branch constants (fr=1/172), BIT_DEPTH=8
    double fr = 1.0/172.0;
    int pic = cfg.nmb;
    if(idx==0) return 384.0*8*XMAX((double)pic, fr*cfg.mbps)/cfg.mincr;
    return 384.0*8*((double)f.cpb_duration*cfg.num_units/cfg.time_scale)*cfg.mbps/cfg.mincr;
}

std::vector<FrameIn> gen(const Config& cfg, int n, int kind, uint32_t seed){
    Lcg rng{seed};
    std::vector<FrameIn> fs; fs.reserve(n);
    double fps = (double)cfg.fps_num/cfg.fps_den;
    int cpb = (int)llround((double)cfg.time_scale*cfg.num_units/fps);
    int scenecut_next = 40;
    for(int i=0;i<n;i++){
        FrameIn f{}; memset(&f,0,sizeof(f));
        f.cpb_duration = cpb;
        f.f_duration = (float)(1.0/fps);
        f.overhead = 6;
        f.b_dt0 = rng.range(1,3); f.b_dt1 = rng.range(1,3);
        f.b_q0 = 22.0f + 0.1f*rng.range(0,80); f.b_q1 = f.b_q0 + rng.range(-8,8)*0.25f;
        f.ref_satd = 20000;
        for(int k=0;k<16;k++) f.planned_dur[k] = (float)(1.0/fps);
        int pict = SLICE_TYPE_P;
        if(kind==6){ // B-heavy
            int ph = i%4;
            pict = (ph==0)?SLICE_TYPE_P:SLICE_TYPE_B;
            f.i_bframes = (ph==0)?3:0;
            if(ph==3) f.b_flags |= 32; // last minigop B
            if(f.b_flags&32) f.i_bframes = 3;
            if(pict==SLICE_TYPE_P) f.i_bframes = 3;
            f.b_flags |= (rng.range(0,1)?1:0) | (rng.range(0,1)?2:0) | (rng.range(0,1)?4:0) | (i%8==3?16:0);
        } else if(kind==3){ // CQP mixed
            int ph=i%5;
            pict = (ph==0)?SLICE_TYPE_I:(ph==1||ph==2)?SLICE_TYPE_B:SLICE_TYPE_P;
            f.b_flags |= (i%10==6)?16:0;
            if(ph==1) f.b_flags |= ((i/5)%2)?2:1;
            if(i%37==0) f.force_qp = rng.range(1,52);
            f.i_bframes = 2;
        } else {
            pict = (i%50==0)?SLICE_TYPE_I:SLICE_TYPE_P;
            if(kind==5 && i>0 && i%50!=0) pict = SLICE_TYPE_P;
        }
        f.pict_type = pict;
        // satd profile by kind
        int base = cfg.nmb*60;
        int satd;
        if(kind==4){ // VBV edges: calm, huge spike, near-zero
            int ph=i%60;
            if(ph==30) satd = base*14;
            else if(ph==31) satd = base*14/2;
            else if(ph==45) satd = 0;
            else if(ph==46) satd = 3;
            else satd = base + rng.range(-base/4, base/4);
        } else if(kind==5){ // filler overflow: tiny satd stretches
            int ph=i%70;
            satd = (ph>20&&ph<55)? rng.range(0,50) : base + rng.range(-base/3, base/3);
            if(i==0) satd = base;
        } else if(i==scenecut_next){ satd = base*9; scenecut_next += 53; }
        else if(kind!=6 && i%97==96) satd = 0;
        else satd = base + rng.range(-base/3, base*2/3) + (i%29)*37;
        if(i==0 && satd==0) satd = base; // avoid C last_rceq==0 div in end (see README)
        f.satd = satd;
        // scripted actual bits (independent of QP, as fixture contract states)
        int bits;
        if(kind==4 && i%60==30) bits = cfg.nmb*2200;
        else if(kind==4 && i%60==45) bits = 25;
        else if(kind==5 && i%70>20 && i%70<55) bits = 30;
        else if(pict==SLICE_TYPE_B) bits = 1000 + satd/40 + rng.range(0,900);
        else if(pict==SLICE_TYPE_I) bits = 4000 + satd/3 + rng.range(0,4000);
        else bits = 2000 + satd/5 + rng.range(0,6000);
        if(bits<1) bits=1;
        f.bits = bits;
        if(pict==SLICE_TYPE_P && i>0){
            int nb = (kind==6)?3:0;
            f.i_bframes = nb;
        }
        fs.push_back(f);
    }
    for(int i=0;i<n;i++) fs[i].frame_size_maximum = fsm_for(cfg, fs[i], i);
    return fs;
}

} // namespace

int main(int argc, char** argv){
    if(argc<2){ std::cerr<<"usage: ratecontrol_parity <spv>\n"; return 2; }
    struct Scen { Config cfg; int kind; uint32_t seed; int n; };
    std::vector<Scen> scens;
    Config base{};
    base.fps_num=25; base.fps_den=1; base.i_bitrate_kb=800; base.rate_tolerance=1.0f;
    base.qcompress=0.6f; base.nmb=360; base.qp_constant=28; base.qp_min=0; base.qp_max=51; base.qp_step=4;
    base.ip_factor=1.4f; base.pb_factor=1.3f; base.has_bframe=0; base.rf_constant=23.0f; base.rf_max_increment=0;
    base.vbv_max_kb=0; base.vbv_buf_kb=0; base.vbv_buffer_init=0.9f; base.filler=1; base.avcintra_class=0; base.annexb=1;
    base.keyint_max=250; base.time_scale=60000; base.num_units=1; base.level_idc=40; base.mincr=10; base.mbps=360*25;
    { Config c=base; c.name="ABR-steady-novbv"; c.rc_method=X264_RC_ABR; scens.push_back({c,0,111,260}); }
    { Config c=base; c.name="ABR-VBV-steady"; c.rc_method=X264_RC_ABR; c.vbv_max_kb=1200; c.vbv_buf_kb=2000; c.fps_num=30; c.fps_den=1; c.mbps=360*30; scens.push_back({c,1,222,300}); }
    { Config c=base; c.name="CRF-VBV-clamps"; c.rc_method=X264_RC_CRF; c.qp_min=10; c.qp_max=40; c.vbv_max_kb=900; c.vbv_buf_kb=600; c.rf_max_increment=4.0f; c.rf_constant=28.0f; scens.push_back({c,2,333,260}); }
    { Config c=base; c.name="CQP-mixed-force"; c.rc_method=X264_RC_CQP; c.qp_constant=30; scens.push_back({c,3,444,240}); }
    { Config c=base; c.name="ABR-VBV-edges-nofiller"; c.rc_method=X264_RC_ABR; c.vbv_max_kb=500; c.vbv_buf_kb=100; c.filler=0; scens.push_back({c,4,555,260}); }
    { Config c=base; c.name="ABR-VBV-filler-overflow"; c.rc_method=X264_RC_ABR; c.vbv_max_kb=700; c.vbv_buf_kb=300; c.filler=1; c.annexb=0; scens.push_back({c,5,666,260}); }
    { Config c=base; c.name="ABR-VBV-Bheavy"; c.rc_method=X264_RC_ABR; c.has_bframe=1; c.vbv_max_kb=1500; c.vbv_buf_kb=2500; scens.push_back({c,6,777,300}); }
    { Config c=base; c.name="CRF-qcompress1-novbv"; c.rc_method=X264_RC_CRF; c.qcompress=1.0f; c.rf_constant=24.0f; c.has_bframe=1; scens.push_back({c,7,888,250}); }
    { Config c=base; c.name="ABR-VBV-minrate"; c.rc_method=X264_RC_ABR; c.i_bitrate_kb=2000; c.vbv_max_kb=1000; c.vbv_buf_kb=1500; scens.push_back({c,8,999,260}); }
    { Config c=base; c.name="CQP-VBV-forced0-51"; c.rc_method=X264_RC_CQP; c.qp_constant=0; c.pb_factor=1.4f; c.vbv_max_kb=800; c.vbv_buf_kb=800; scens.push_back({c,3,1010,240}); } // pb=1.4 => qp_const[B]=3, odd (B+P) sum exercises C int/int truncation

    byteexact::Gpu gpu;
    long total_frames=0, total_int_mismatch=0;
    double max_qpm_abs=0, max_qscale_rel=0, max_cplxr_rel=0, max_novbv_abs=0, max_wanted_rel=0;
    for(auto& sc: scens){
        Ctx c; c.cfg=sc.cfg; rc_init(c);
        // snapshot initial state for GPU (before any frame runs)
        std::vector<uint32_t> state = build_state(c);
        auto frames = gen(sc.cfg, sc.n, sc.kind, sc.seed);
        // C reference run (fresh ctx identical init)
        Ctx cref; cref.cfg=sc.cfg; rc_init(cref);
        std::vector<RefOut> refs;
        for(auto& f: frames) refs.push_back(run_frame_ref(cref,f));
        // GPU run
        std::vector<uint32_t> frbuf = build_frames(frames);
        std::vector<uint32_t> outbuf((size_t)sc.n*20, 0);
        std::vector<std::vector<uint32_t>> bufs{state, frbuf, outbuf};
        gpu.run(argv[1], bufs, {(uint32_t)sc.n, 1u}, 1);
        const std::vector<uint32_t>& O = bufs[2];
        long mism=0;
        for(int i=0;i<sc.n;i++){
            const RefOut& r = refs[i];
            const uint32_t* o = &O[(size_t)i*20];
            int g_qp = (int)o[0];
            int64_t g_bff = (int64_t)(((uint64_t)o[5]<<32)|o[4]);
            int64_t g_bffmin = (int64_t)(((uint64_t)o[7]<<32)|o[6]);
            int g_filler = (int)o[8];
            if(g_qp!=r.qp_int || g_bff!=r.bff || g_bffmin!=r.bffmin || g_filler!=r.filler){
                if(mism<5) std::printf("  MISMATCH %s frame %d type=%d satd=%d bits=%d: qp gpu=%d ref=%d bff gpu=%lld ref=%lld bffmin gpu=%lld ref=%lld filler gpu=%d ref=%d\n",
                    sc.cfg.name.c_str(), i, frames[i].pict_type, frames[i].satd, frames[i].bits,
                    g_qp, r.qp_int, (long long)g_bff,(long long)r.bff,(long long)g_bffmin,(long long)r.bffmin,g_filler,r.filler);
                mism++;
            }
            float g_qpm=ffrom(o[1]), g_nov=ffrom(o[2]), g_qs=ffrom(o[3]);
            max_qpm_abs = std::max(max_qpm_abs, (double)std::fabs(g_qpm - r.qpm));
            max_novbv_abs = std::max(max_novbv_abs, (double)std::fabs(g_nov - r.qp_novbv));
            if(r.qscale_ret!=0 && std::isfinite(r.qscale_ret))
                max_qscale_rel = std::max(max_qscale_rel, (double)std::fabs(g_qs-r.qscale_ret)/std::fabs(r.qscale_ret));
            double g_cplxr = get_ds(O, i*20+9);
            if(r.cplxr!=0 && std::isfinite(r.cplxr))
                max_cplxr_rel = std::max(max_cplxr_rel, std::fabs(g_cplxr-r.cplxr)/std::fabs(r.cplxr));
            double g_wanted = get_ds(O, i*20+17);
            if(r.wanted!=0 && std::isfinite(r.wanted))
                max_wanted_rel = std::max(max_wanted_rel, std::fabs(g_wanted-r.wanted)/std::fabs(r.wanted));
        }
        int clamp_lo=0, clamp_hi=0, satd0=0;
        for(int i=0;i<sc.n;i++){ if(refs[i].qp_int==sc.cfg.qp_min) clamp_lo++; if(refs[i].qp_int==sc.cfg.qp_max) clamp_hi++; if(frames[i].satd==0) satd0++; if(refs[i].filler>0) cref.dbg_filler_frames++; }
        std::printf("[%s] frames=%d int_mismatches=%ld qp_clamp_lo=%d hi=%d satd0=%d vbv_underflow=%d vbv_overflow=%d filler_frames=%d\n",
            sc.cfg.name.c_str(), sc.n, mism, clamp_lo, clamp_hi, satd0, cref.dbg_under, cref.dbg_over, cref.dbg_filler_frames);
        total_frames += sc.n; total_int_mismatch += mism;
    }
    std::printf("TOTAL frames=%ld scenarios=%zu integer_mismatches=%ld\n", total_frames, scens.size(), total_int_mismatch);
    std::printf("FLOAT divergence (max over all frames): qpm_abs=%.6g qp_novbv_abs=%.6g qscale_rel=%.6g cplxr_rel=%.6g wanted_rel=%.6g\n",
        max_qpm_abs, max_novbv_abs, max_qscale_rel, max_cplxr_rel, max_wanted_rel);
    if(total_int_mismatch>0){ std::printf("FAIL\n"); return 1; }
    std::printf("PASS (integer-exact; see float divergence above)\n");
    return 0;
}
