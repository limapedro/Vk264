// slicetype_parity.cpp -- U16 (slicetype) byte-exact parity driver.
//
// C reference: the DECISION logic of x264-vulkan/encoder/slicetype.c
// (x264_slicetype_analyse, x264_slicetype_decide, slicetype_path,
// slicetype_path_cost, scenecut_internal, scenecut) and the pure decision
// parts of encoder/lookahead.c (x264_lookahead_get_frames non-threaded
// sequencing: decide -> shift bframes+1 -> optional keyframe analyse),
// copied/adapted VERBATIM in control flow (same comparisons, same order)
// with two documented substitutions, because full x264_t/x264_frame_t
// cannot be compiled standalone here:
//
//   1. slicetype_frame_cost(): upstream runs per-MB lowres ME over pixel
//      planes (slicetype_mb_cost) and sums interior-MB costs.  That is
//      U11's (frame-lowres) output.  Here it is replaced by an ORACLE
//      that supplies, per frame b and (d0=b-p0, d1=p1-b):
//        raw_inter_cost[b][d0][d1]  (upstream i_cost_est sum BEFORE bias)
//        intra_cost[b]              (upstream i_cost_est[0][0])
//        intra_mbs[b][d0]           (upstream i_intra_mbs[b-p0])
//      and then applies upstream's exact post-processing, verbatim:
//        if( b != p1 ) i_score = (uint64_t)i_score * 100 / (120 + i_bframe_bias);
//      The oracle caching semantics of upstream (a repeated call returns
//      the stored, already-biased i_cost_est) are reproduced because the
//      oracle is a pure function of (p0,p1,b): recomputation == cache hit.
//
//   2. x264_frame_t / x264_t become flat arrays/structs below; pointer
//      arithmetic `frames+last_nonb` in the FAST path becomes an explicit
//      base offset.  Weights analyse, MB-tree propagation, VBV planning,
//      durations/pic_struct (pic_timing), OpenCL prep and ratecontrol
//      pre-costs inside slicetype_decide are EXCLUDED (see README gaps);
//      none of them affect slice-type decisions except b_stat_read,
//      which is modelled by feeding recorded rc types as input.
//
// Fixtures are synthetic lowres-cost sequences (the U11 input contract):
// flat/static, gradual motion, hard cuts at every position, 1- and
// 2-frame flashes, GOP min/max boundaries, open-GOP/bluray, B-pyramid
// demotions, forced types, ending mid-GOP, keyint infinite (1<<30,
// X264_KEYINT_MAX_INFINITE), intra-refresh, frame-packing scenecut
// suppression, every b-adapt mode, and seeded random fuzz.

#include "../harness/parity_harness.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace {

// ---- upstream constants (x264.h / encoder/me.h / common/frame.h) ----
constexpr int X264_TYPE_AUTO = 0x0000;
constexpr int X264_TYPE_IDR = 0x0001;
constexpr int X264_TYPE_I = 0x0002;
constexpr int X264_TYPE_P = 0x0003;
constexpr int X264_TYPE_BREF = 0x0004;
constexpr int X264_TYPE_B = 0x0005;
constexpr int X264_TYPE_KEYFRAME = 0x0006;
#define IS_X264_TYPE_I(x) ((x) == X264_TYPE_I || (x) == X264_TYPE_IDR || (x) == X264_TYPE_KEYFRAME)
#define IS_X264_TYPE_B(x) ((x) == X264_TYPE_B || (x) == X264_TYPE_BREF)
#define IS_X264_TYPE_AUTO_OR_I(x) ((x) == X264_TYPE_AUTO || IS_X264_TYPE_I(x))
#define IS_X264_TYPE_AUTO_OR_B(x) ((x) == X264_TYPE_AUTO || IS_X264_TYPE_B(x))
constexpr int X264_BFRAME_MAX = 16;
constexpr int X264_LOOKAHEAD_MAX = 250;
constexpr uint64_t COST_MAX64 = (1ULL << 60);
constexpr int X264_B_ADAPT_NONE = 0;
constexpr int X264_B_ADAPT_FAST = 1;
constexpr int X264_B_ADAPT_TRELLIS = 2;
constexpr int X264_B_PYRAMID_NONE = 0;
constexpr int X264_B_PYRAMID_STRICT = 1;
constexpr int X264_B_PYRAMID_NORMAL = 2;
constexpr int X264_KEYINT_MAX_INFINITE = (1 << 30);

constexpr int MAXF = 65;      // frames[0..64] (anchor + up to 64 next)
constexpr int MAXD = 18;      // d0,d1 in 0..17 (bframe+1 <= 17)

// NUM_MBS (slicetype.c): interior MBs only.
constexpr int MB_W = 16, MB_H = 16;
#define NUM_MBS ((MB_W > 2 && MB_H > 2) ? (MB_W - 2) * (MB_H - 2) : MB_W * MB_H)

struct Params {
    int i_bframe, i_bframe_adaptive, i_bframe_pyramid, i_frame_reference;
    int i_keyint_max, i_keyint_min, i_scenecut_threshold, i_bframe_bias;
    int b_open_gop, b_intra_refresh, b_bluray_compat, i_frame_packing;
    int b_mb_tree, b_vbv_lookahead, b_psy, b_stat_read;
    int i_max_search; // host-effective (min(next.size, LOOKAHEAD_MAX), deterministic fold)
};

struct Frame {
    int i_frame;       // poc / frame number
    int i_type;
    int i_forced_type;
    int b_scenecut;    // init 1 (frame.c), cleared by flash logic
    int b_keyframe;
    int b_last_minigop_bframe;
    int i_bframes;     // set by decide on terminating frame of minigop
    int rc_type;       // recorded type, only used when b_stat_read
};

struct Costs {
    int intra_cost[MAXF];                 // i_cost_est[0][0]
    int inter_cost[MAXF][MAXD][MAXD];     // raw sum before B-bias, [b][b-p0][p1-b]
    int intra_mbs[MAXF][MAXD];            // i_intra_mbs[b-p0]
};

// ---- global "h"/frame state for the adapted reference (single case) ----
Params P;
Frame F[MAXF];
Costs C;
int g_last_keyframe;
int g_num_frames_used, g_reset_start, g_early_return;
const char *g_case_name = "";
bool debug_this() { const char *e = std::getenv("ST_DEBUG"); return e && *e && std::strstr(g_case_name, e); }



// slicetype_frame_cost oracle (see header comment).  Returns the biased
// cost exactly as upstream stores/returns it.
static int slicetype_frame_cost(int p0, int p1, int b)
{
    int i_score;
    if (p0 == p1)
        i_score = C.intra_cost[b];
    else
        i_score = C.inter_cost[b][b - p0][p1 - b];
    if (b != p1)
        i_score = (int)((uint64_t)(uint32_t)i_score * 100 / (uint64_t)(120 + P.i_bframe_bias));
    return i_score;
}

// ---- verbatim: slicetype_path_cost (base offset = frames+last_nonb) ----
static uint64_t slicetype_path_cost(const char *path_, uint64_t threshold, int base)
{
    uint64_t cost = 0;
    int loc = 1;
    int cur_nonb = 0;
    const char *path = path_ - 1; /* Since the 1st path element is really the second frame */
    while (path[loc])
    {
        int next_nonb = loc;
        /* Find the location of the next non-B-frame. */
        while (path[next_nonb] == 'B')
            next_nonb++;

        /* Add the cost of the non-B-frame found above */
        if (path[next_nonb] == 'P')
            cost += slicetype_frame_cost(base + cur_nonb, base + next_nonb, base + next_nonb);
        else /* I-frame */
            cost += slicetype_frame_cost(base + next_nonb, base + next_nonb, base + next_nonb);
        /* Early terminate if the cost we have found is larger than the best path cost so far */
        if (cost > threshold)
            break;

        if (P.i_bframe_pyramid && next_nonb - cur_nonb > 2)
        {
            int middle = cur_nonb + (next_nonb - cur_nonb) / 2;
            cost += slicetype_frame_cost(base + cur_nonb, base + next_nonb, base + middle);
            for (int next_b = loc; next_b < middle && cost < threshold; next_b++)
                cost += slicetype_frame_cost(base + cur_nonb, base + middle, base + next_b);
            for (int next_b = middle + 1; next_b < next_nonb && cost < threshold; next_b++)
                cost += slicetype_frame_cost(base + middle, base + next_nonb, base + next_b);
        }
        else
            for (int next_b = loc; next_b < next_nonb && cost < threshold; next_b++)
                cost += slicetype_frame_cost(base + cur_nonb, base + next_nonb, base + next_b);

        loc = next_nonb + 1;
        cur_nonb = next_nonb;
    }
    return cost;
}

// ---- verbatim: slicetype_path (trellis over frames[0..]) ----
static void slicetype_path(int length, char best_paths[][X264_LOOKAHEAD_MAX + 1])
{
    char paths[2][X264_LOOKAHEAD_MAX + 1];
    int num_paths = P.i_bframe + 1 < length ? P.i_bframe + 1 : length;
    uint64_t best_cost = COST_MAX64;
    int best_possible = 0;
    int idx = 0;

    /* Iterate over all currently possible paths */
    for (int path = 0; path < num_paths; path++)
    {
        /* Add suffixes to the current path */
        int len = length - (path + 1);
        memcpy(paths[idx], best_paths[len % (X264_BFRAME_MAX + 1)], len);
        memset(paths[idx] + len, 'B', path);
        strcpy(paths[idx] + len + path, "P");

        int possible = 1;
        for (int i = 1; i <= length; i++)
        {
            int i_type = F[i].i_type;
            if (i_type == X264_TYPE_AUTO)
                continue;
            if (IS_X264_TYPE_B(i_type))
                possible = possible && (i < len || i == length || paths[idx][i - 1] == 'B');
            else
            {
                possible = possible && (i < len || paths[idx][i - 1] != 'B');
                paths[idx][i - 1] = IS_X264_TYPE_I(i_type) ? 'I' : 'P';
            }
        }

        if (possible || !best_possible)
        {
            if (possible && !best_possible)
                best_cost = COST_MAX64;
            /* Calculate the actual cost of the current path */
            uint64_t cost = slicetype_path_cost(paths[idx], best_cost, 0);
            if (cost < best_cost)
            {
                best_cost = cost;
                best_possible = possible;
                idx ^= 1;
            }
        }
    }

    /* Store the best path. */
    memcpy(best_paths[length % (X264_BFRAME_MAX + 1)], paths[idx ^ 1], length);
}

// ---- verbatim: scenecut_internal ----
static int scenecut_internal(int p0, int p1, int real_scenecut)
{
    Frame *frame = &F[p1];

    /* Don't do scenecuts on the right view of a frame-packed video. */
    if (real_scenecut && P.i_frame_packing == 5 && (frame->i_frame & 1))
        return 0;

    slicetype_frame_cost(p0, p1, p1);

    int icost = C.intra_cost[p1];
    int pcost = slicetype_frame_cost(p0, p1, p1);
    float f_bias;
    int i_gop_size = frame->i_frame - g_last_keyframe;
    float f_thresh_max = P.i_scenecut_threshold / 100.0;
    /* magic numbers pulled out of thin air */
    float f_thresh_min = f_thresh_max * 0.25;
    int res;

    if (P.i_keyint_min == P.i_keyint_max)
        f_thresh_min = f_thresh_max;
    if (i_gop_size <= P.i_keyint_min / 4 || P.b_intra_refresh)
        f_bias = f_thresh_min / 4;
    else if (i_gop_size <= P.i_keyint_min)
        f_bias = f_thresh_min * i_gop_size / P.i_keyint_min;
    else
    {
        f_bias = f_thresh_min
                 + (f_thresh_max - f_thresh_min)
                 * (i_gop_size - P.i_keyint_min)
                 / (P.i_keyint_max - P.i_keyint_min);
    }

    res = pcost >= (1.0 - f_bias) * icost;
    if (debug_this() && p0 == 1 && p1 == 2)
    {
        uint32_t bits; std::memcpy(&bits, &f_bias, 4);
        std::fprintf(stderr, "C scenecut(1,2) pcost=%d icost=%d f_bias=0x%08x gop=%d res=%d\n", pcost, icost, bits, i_gop_size, res);
    }
    return res;
}

// ---- verbatim: scenecut ----
static int scenecut(int p0, int p1, int real_scenecut, int num_frames, int i_max_search)
{
    /* Only do analysis during a normal scenecut check. */
    if (real_scenecut && P.i_bframe)
    {
        int origmaxp1 = p0 + 1;
        /* Look ahead to avoid coding short flashes as scenecuts. */
        if (P.i_bframe_adaptive == X264_B_ADAPT_TRELLIS)
            /* Don't analyse any more frames than the trellis would have covered. */
            origmaxp1 += P.i_bframe;
        else
            origmaxp1++;
        int maxp1 = origmaxp1 < num_frames ? origmaxp1 : num_frames;

        for (int curp1 = p1; curp1 <= maxp1; curp1++)
            if (!scenecut_internal(p0, curp1, 0))
                /* Any frame in between p0 and cur_p1 cannot be a real scenecut. */
                for (int i = curp1; i > p0; i--)
                    F[i].b_scenecut = 0;

        for (int curp0 = p0; curp0 <= maxp1; curp0++)
            if (origmaxp1 > i_max_search || (curp0 < maxp1 && scenecut_internal(curp0, maxp1, 0)))
                /* If cur_p0 is the p0 of a scenecut, it cannot be the p1 of a scenecut. */
                F[curp0].b_scenecut = 0;
    }

    /* Ignore frames that are part of a flash, i.e. cannot be real scenecuts. */
    if (!F[p1].b_scenecut)
        return 0;
    return scenecut_internal(p0, p1, real_scenecut);
}

// ---- verbatim decision core of x264_slicetype_analyse(h, 0) ----
// (mb-tree / VBV / OpenCL side effects excluded; see README.)
static void x264_slicetype_analyse_core(int intra_minigop)
{
    int num_frames, orig_num_frames, reset_start;
    int i_max_search = P.i_max_search;
    int b_vbv_lookahead = P.b_vbv_lookahead;
    int keyframe = !!intra_minigop;
    int framecnt = 0;
    g_num_frames_used = 0;
    g_reset_start = -1;
    g_early_return = 0;

    // frames[0] = last_nonb (exists), frames[1..framecnt] = next.list[0..]
    framecnt = i_max_search;
    if (!framecnt)
        return;

    int keyint_limit = P.i_keyint_max - F[0].i_frame + g_last_keyframe - 1;
    orig_num_frames = num_frames = P.b_intra_refresh ? framecnt : (framecnt < keyint_limit ? framecnt : keyint_limit);

    if ((P.b_psy && P.b_mb_tree) || b_vbv_lookahead)
        num_frames = framecnt;
    else if (P.b_open_gop && num_frames < framecnt)
        num_frames++;
    else if (num_frames == 0)
    {
        F[1].i_type = X264_TYPE_I;
        g_num_frames_used = num_frames;
        g_early_return = 1;
        return;
    }

    if (IS_X264_TYPE_AUTO_OR_I(F[1].i_type) &&
        P.i_scenecut_threshold && scenecut(0, 1, 1, orig_num_frames, i_max_search))
    {
        if (F[1].i_type == X264_TYPE_AUTO)
            F[1].i_type = X264_TYPE_I;
        g_num_frames_used = num_frames;
        g_early_return = 2;
        return;
    }

    /* Replace forced keyframes with I/IDR-frames */
    for (int j = 1; j <= num_frames; j++)
    {
        if (F[j].i_type == X264_TYPE_KEYFRAME)
            F[j].i_type = P.b_open_gop ? X264_TYPE_I : X264_TYPE_IDR;
    }

    /* Close GOP at IDR-frames */
    for (int j = 2; j <= num_frames; j++)
    {
        if (F[j].i_type == X264_TYPE_IDR && IS_X264_TYPE_AUTO_OR_B(F[j - 1].i_type))
            F[j - 1].i_type = X264_TYPE_P;
    }

    int num_analysed_frames = num_frames;

    if (P.i_bframe)
    {
        if (P.i_bframe_adaptive == X264_B_ADAPT_TRELLIS)
        {
            if (num_frames > 1)
            {
                char best_paths[X264_BFRAME_MAX + 1][X264_LOOKAHEAD_MAX + 1] = {"", "P"};
                int best_path_index = num_frames % (X264_BFRAME_MAX + 1);

                for (int j = 2; j <= num_frames; j++)
                    slicetype_path(j, best_paths);

                for (int j = 1; j < num_frames; j++)
                {
                    if (best_paths[best_path_index][j - 1] != 'B')
                    {
                        if (IS_X264_TYPE_AUTO_OR_B(F[j].i_type))
                            F[j].i_type = X264_TYPE_P;
                    }
                    else
                    {
                        if (F[j].i_type == X264_TYPE_AUTO)
                            F[j].i_type = X264_TYPE_B;
                    }
                }
            }
        }
        else if (P.i_bframe_adaptive == X264_B_ADAPT_FAST)
        {
            int last_nonb = 0;
            int num_bframes = P.i_bframe;
            char path[X264_LOOKAHEAD_MAX + 1];
            for (int j = 1; j < num_frames; j++)
            {
                if (j - 1 > 0 && IS_X264_TYPE_B(F[j - 1].i_type))
                    num_bframes--;
                else
                {
                    last_nonb = j - 1;
                    num_bframes = P.i_bframe;
                }
                if (!num_bframes)
                {
                    if (IS_X264_TYPE_AUTO_OR_B(F[j].i_type))
                        F[j].i_type = X264_TYPE_P;
                    continue;
                }

                if (F[j].i_type != X264_TYPE_AUTO)
                    continue;

                if (IS_X264_TYPE_B(F[j + 1].i_type))
                {
                    F[j].i_type = X264_TYPE_P;
                    continue;
                }

                int bframes = j - last_nonb - 1;
                memset(path, 'B', bframes);
                strcpy(path + bframes, "PP");
                uint64_t cost_p = slicetype_path_cost(path, COST_MAX64, last_nonb);
                strcpy(path + bframes, "BP");
                uint64_t cost_b = slicetype_path_cost(path, cost_p, last_nonb);

                if (cost_b < cost_p)
                    F[j].i_type = X264_TYPE_B;
                else
                    F[j].i_type = X264_TYPE_P;
            }
        }
        else
        {
            int num_bframes = P.i_bframe;
            for (int j = 1; j <= num_frames; j++)
            {
                if (!num_bframes)
                {
                    if (IS_X264_TYPE_AUTO_OR_B(F[j].i_type))
                        F[j].i_type = X264_TYPE_P;
                }
                else if (F[j].i_type == X264_TYPE_AUTO)
                {
                    if (IS_X264_TYPE_B(F[j + 1].i_type))
                        F[j].i_type = X264_TYPE_P;
                    else
                        F[j].i_type = X264_TYPE_B;
                }
                if (IS_X264_TYPE_B(F[j].i_type))
                    num_bframes--;
                else
                    num_bframes = P.i_bframe;
            }
        }
        if (IS_X264_TYPE_AUTO_OR_B(F[num_frames].i_type))
            F[num_frames].i_type = X264_TYPE_P;

        int num_bframes = 0;
        while (num_bframes < num_frames && IS_X264_TYPE_B(F[num_bframes + 1].i_type))
            num_bframes++;

        /* Check scenecut on the first minigop. */
        for (int j = 1; j < num_bframes + 1; j++)
        {
            if (F[j].i_forced_type == X264_TYPE_AUTO && IS_X264_TYPE_AUTO_OR_I(F[j + 1].i_forced_type) &&
                P.i_scenecut_threshold && scenecut(j, j + 1, 0, orig_num_frames, i_max_search))
            {
                F[j].i_type = X264_TYPE_P;
                num_analysed_frames = j;
                break;
            }
        }

        if (debug_this())
            std::fprintf(stderr, "C at-reset num_bframes=%d num_analysed=%d types:", num_bframes, num_analysed_frames);
        if (debug_this())
            for (int i = 0; i <= num_frames; i++) std::fprintf(stderr, " %d", F[i].i_type);
        if (debug_this())
            std::fprintf(stderr, "\n");
        reset_start = keyframe ? 1 : (num_bframes + 2 < num_analysed_frames + 1 ? num_bframes + 2 : num_analysed_frames + 1);
    }
    else
    {
        for (int j = 1; j <= num_frames; j++)
            if (IS_X264_TYPE_AUTO_OR_B(F[j].i_type))
                F[j].i_type = X264_TYPE_P;
        reset_start = !keyframe + 1;
    }

    /* Enforce keyframe limit. */
    if (!P.b_intra_refresh)
    {
        int last_keyframe = g_last_keyframe;
        int last_possible = 0;
        for (int j = 1; j <= num_frames; j++)
        {
            Frame *frm = &F[j];
            int keyframe_dist = frm->i_frame - last_keyframe;

            if (IS_X264_TYPE_AUTO_OR_I(frm->i_forced_type))
            {
                if (P.b_open_gop || !IS_X264_TYPE_B(F[j - 1].i_forced_type))
                    last_possible = j;
            }
            if (keyframe_dist >= P.i_keyint_max)
            {
                if (last_possible != 0 && last_possible != j)
                {
                    j = last_possible;
                    frm = &F[j];
                    keyframe_dist = frm->i_frame - last_keyframe;
                }
                last_possible = 0;
                if (frm->i_type != X264_TYPE_IDR)
                    frm->i_type = P.b_open_gop ? X264_TYPE_I : X264_TYPE_IDR;
            }
            if (frm->i_type == X264_TYPE_I && keyframe_dist >= P.i_keyint_min)
            {
                if (P.b_open_gop)
                {
                    last_keyframe = frm->i_frame;
                    if (P.b_bluray_compat)
                    {
                        int bframes = 0;
                        while (bframes < j - 1 && IS_X264_TYPE_B(F[j - 1 - bframes].i_type))
                            bframes++;
                        last_keyframe -= bframes;
                    }
                }
                else if (frm->i_forced_type != X264_TYPE_I)
                    frm->i_type = X264_TYPE_IDR;
            }
            if (frm->i_type == X264_TYPE_IDR)
            {
                last_keyframe = frm->i_frame;
                if (j > 1 && IS_X264_TYPE_B(F[j - 1].i_type))
                    F[j - 1].i_type = X264_TYPE_P;
            }
        }
        // upstream: local last_keyframe only; h->lookahead->i_last_keyframe
        // is NOT written back here (only decide updates it).
        (void)last_keyframe;
    }

    /* Restore frametypes for all frames that haven't actually been decided yet. */
    for (int j = reset_start; j <= num_frames; j++)
        F[j].i_type = F[j].i_forced_type;

    g_num_frames_used = num_frames;
    g_reset_start = reset_start;
}

// ---- verbatim decision core of x264_slicetype_decide (types/bframes only) ----
// list[k] == F[k+1] (display order).  Returns bframes via out params and
// coded-order permutation of the first minigop (display indices 0-based
// into list) via coded[].
static void x264_slicetype_decide_core(int next_size, int &out_bframes, int coded[])
{
    int bframes, brefs;
    out_bframes = 0;
    if (!next_size)
        return;

    for (bframes = 0, brefs = 0;; bframes++)
    {
        Frame *frm = &F[bframes + 1];

        if (frm->i_type == X264_TYPE_BREF && P.i_bframe_pyramid < X264_B_PYRAMID_NORMAL &&
            brefs == P.i_bframe_pyramid)
        {
            frm->i_type = X264_TYPE_B;
        }
        else if (frm->i_type == X264_TYPE_BREF && P.i_bframe_pyramid == X264_B_PYRAMID_NORMAL &&
                 brefs && P.i_frame_reference <= (brefs + 3))
        {
            frm->i_type = X264_TYPE_B;
        }

        if (frm->i_type == X264_TYPE_KEYFRAME)
            frm->i_type = P.b_open_gop ? X264_TYPE_I : X264_TYPE_IDR;

        /* Limit GOP size */
        if ((!P.b_intra_refresh || frm->i_frame == 0) && frm->i_frame - g_last_keyframe >= P.i_keyint_max)
        {
            if (frm->i_type == X264_TYPE_AUTO || frm->i_type == X264_TYPE_I)
                frm->i_type = P.b_open_gop && g_last_keyframe >= 0 ? X264_TYPE_I : X264_TYPE_IDR;
            int warn = frm->i_type != X264_TYPE_IDR;
            if (warn && P.b_open_gop)
                warn &= frm->i_type != X264_TYPE_I;
            if (warn)
            {
                frm->i_type = P.b_open_gop && g_last_keyframe >= 0 ? X264_TYPE_I : X264_TYPE_IDR;
            }
        }
        if (frm->i_type == X264_TYPE_I && frm->i_frame - g_last_keyframe >= P.i_keyint_min)
        {
            if (P.b_open_gop)
            {
                g_last_keyframe = frm->i_frame; // Use display order
                if (P.b_bluray_compat)
                    g_last_keyframe -= bframes; // Use bluray order
                frm->b_keyframe = 1;
            }
            else
                frm->i_type = X264_TYPE_IDR;
        }
        if (frm->i_type == X264_TYPE_IDR)
        {
            /* Close GOP */
            g_last_keyframe = frm->i_frame;
            frm->b_keyframe = 1;
            if (bframes > 0)
            {
                bframes--;
                F[bframes + 1].i_type = X264_TYPE_P;
            }
        }

        if (bframes == P.i_bframe ||
            bframes + 1 >= next_size /* !list[bframes+1] sentinel */)
        {
            if (frm->i_type == X264_TYPE_AUTO
                || IS_X264_TYPE_B(frm->i_type))
                frm->i_type = X264_TYPE_P;
        }

        if (frm->i_type == X264_TYPE_BREF)
            brefs++;

        if (frm->i_type == X264_TYPE_AUTO)
            frm->i_type = X264_TYPE_B;

        else if (!IS_X264_TYPE_B(frm->i_type)) break;
    }

    if (bframes)
        F[bframes /*list[bframes-1]*/].b_last_minigop_bframe = 1;
    F[bframes + 1].i_bframes = bframes;

    /* insert a bref into the sequence */
    if (P.i_bframe_pyramid && bframes > 1 && !brefs)
    {
        F[(bframes - 1) / 2 + 1].i_type = X264_TYPE_BREF;
        brefs++;
    }

    /* shift sequence to coded order (permutation only) */
    {
        int idx_list[2] = {brefs + 1, 1};
        for (int i = 0; i < bframes; i++)
        {
            int idx = idx_list[F[i + 1].i_type == X264_TYPE_BREF]++;
            coded[idx] = i;
        }
        coded[0] = bframes;
    }

    out_bframes = bframes;
}

// Pipeline mirroring x264_lookahead_get_frames (non-threaded) + decide gate.
static void run_reference(int next_size, int &out_bframes, int coded[])
{
    for (int i = 0; i <= next_size; i++)
    {
        F[i].i_type = F[i].i_forced_type;
        F[i].b_keyframe = 0;
        F[i].b_last_minigop_bframe = 0;
        F[i].i_bframes = 0;
    }
    g_num_frames_used = 0;
    g_reset_start = -1;
    g_early_return = 0;
    if (P.b_stat_read)
    {
        for (int i = 1; i <= next_size; i++)
            F[i].i_type = F[i].rc_type;
    }
    else if ((P.i_bframe && P.i_bframe_adaptive) || P.i_scenecut_threshold ||
             P.b_mb_tree || (/*vbv*/ P.b_vbv_lookahead))
        x264_slicetype_analyse_core(0);

    if (debug_this())
    {
        std::fprintf(stderr, "C post-analyse reset=%d num=%d early=%d types:", g_reset_start, g_num_frames_used, g_early_return);
        for (int i = 0; i <= next_size; i++) std::fprintf(stderr, " %d", F[i].i_type);
        std::fprintf(stderr, "\n");
    }

    x264_slicetype_decide_core(next_size, out_bframes, coded);
}

// ---------------- fixture generation ----------------
struct Case {
    std::string name;
    Params prm;
    int next_size;              // N: frames[1..N]
    int last_keyframe_init;
    int poc0;                   // F[0].i_frame
    std::vector<int> forced;    // size N+1
    std::vector<int> rc_type;   // size N+1 (stat_read only)
    std::vector<int> scenecut0; // size N+1, init b_scenecut (1 normally)
    Costs costs;
};

void build_costs(Case &cs, int scene_mode, const std::vector<int> &cuts, uint32_t seed)
{
    // scene_mode: 0 flat, 1 gradual motion, 2 noisy similar, 3 mixed cuts handled by cuts list
    std::mt19937 rng(seed);
    int NF = cs.next_size + 1;
    auto is_cut_between = [&](int p0, int b) {
        for (int c : cuts) if (c > p0 && c <= b) return true;
        return false;
    };
    for (int b = 0; b < NF; b++)
    {
        int intra = 800000 + (int)(rng() % 1200000);
        if (scene_mode == 0) intra = 1000000;
        cs.costs.intra_cost[b] = intra;
        for (int d0 = 0; d0 < MAXD; d0++)
        {
            cs.costs.intra_mbs[b][d0] = (int)(rng() % (NUM_MBS + 1));
            for (int d1 = 0; d1 < MAXD; d1++)
            {
                int v;
                if (d0 == 0 && d1 == 0) v = intra;
                else if (scene_mode == 0)
                    v = intra / 20 + 1000 * (d0 + d1);
                else if (scene_mode == 1)
                    v = intra * (28 + 3 * (d0 + (d1 ? d1 : 0))) / 100 + (int)(rng() % 50000);
                else
                    v = intra * (15 + 5 * (d0 + d1)) / 100 + (int)(rng() % 300000);
                if (is_cut_between(b - d0, b) && d0 + d1 > 0)
                    v = intra * 2 + (int)(rng() % 100000);
                if (v > 20000000) v = 20000000;
                cs.costs.inter_cost[b][d0][d1] = v;
            }
        }
    }
}

Case make_case(const std::string &name, int N, uint32_t seed, int mode,
               const std::vector<int> &cuts)
{
    Case cs;
    cs.name = name;
    cs.next_size = N;
    cs.prm = Params{};
    cs.prm.i_bframe = 3;
    cs.prm.i_bframe_adaptive = X264_B_ADAPT_TRELLIS;
    cs.prm.i_bframe_pyramid = X264_B_PYRAMID_NORMAL;
    cs.prm.i_frame_reference = 4;
    cs.prm.i_keyint_max = 250;
    cs.prm.i_keyint_min = 25;
    cs.prm.i_scenecut_threshold = 40;
    cs.prm.i_bframe_bias = 0;
    cs.prm.b_open_gop = 0;
    cs.prm.b_intra_refresh = 0;
    cs.prm.b_bluray_compat = 0;
    cs.prm.i_frame_packing = 0;
    cs.prm.b_mb_tree = 1;
    cs.prm.b_vbv_lookahead = 0;
    cs.prm.b_psy = 0;
    cs.prm.b_stat_read = 0;
    cs.prm.i_max_search = N;
    cs.last_keyframe_init = 0;
    cs.poc0 = 0;
    cs.forced.assign(N + 1, X264_TYPE_AUTO);
    cs.rc_type.assign(N + 1, X264_TYPE_AUTO);
    cs.scenecut0.assign(N + 1, 1);
    build_costs(cs, mode, cuts, seed);
    return cs;
}

std::vector<Case> gen_cases()
{
    std::vector<Case> v;
    auto add = [&](Case cs) { v.push_back(std::move(cs)); };

    // Degenerate sizes / ending mid-GOP
    for (int N : {1, 2, 3, 4, 5, 8, 16, 32})
    {
        char nm[64]; snprintf(nm, sizeof nm, "flat_trellis_N%d", N);
        add(make_case(nm, N, 100 + N, 0, {}));
        snprintf(nm, sizeof nm, "motion_trellis_N%d", N);
        add(make_case(nm, N, 200 + N, 1, {}));
    }
    // Hard cuts at every position (N=12)
    for (int c = 1; c <= 12; c++)
    {
        char nm[64]; snprintf(nm, sizeof nm, "cut_at%d", c);
        add(make_case(nm, 12, 300 + c, 1, {c}));
    }
    // Multiple cuts / flashes
    add(make_case("cuts_4_8", 16, 401, 1, {4, 8}));
    add(make_case("cuts_3_6_9_12", 16, 402, 1, {3, 6, 9, 12}));
    add(make_case("flash1_at4", 14, 403, 1, {4, 5}));       // 1-frame flash
    add(make_case("flash1_at1", 14, 404, 1, {1, 2}));
    add(make_case("flash2_at5", 14, 405, 1, {5, 7}));       // 2-frame flash
    add(make_case("flash3_at5", 14, 406, 1, {5, 8}));
    add(make_case("flash_at_end", 10, 407, 1, {9, 10}));
    add(make_case("cut_at_last", 10, 408, 1, {10}));
    // b-adapt modes x bframe counts
    for (int adapt : {0, 1, 2})
        for (int bf : {0, 1, 2, 3, 5, 8, 16})
        {
            char nm[80]; snprintf(nm, sizeof nm, "adapt%d_bf%d", adapt, bf);
            Case cs = make_case(nm, 20, 500 + adapt * 10 + bf, 1, {});
            cs.prm.i_bframe_adaptive = adapt;
            cs.prm.i_bframe = bf;
            add(cs);
        }
    // b-pyramid variants (trellis + fast)
    for (int pyr : {0, 1, 2})
        for (int refs : {1, 2, 3, 4, 6})
        {
            char nm[80]; snprintf(nm, sizeof nm, "pyr%d_refs%d", pyr, refs);
            Case cs = make_case(nm, 16, 600 + pyr * 10 + refs, 1, {});
            cs.prm.i_bframe_pyramid = pyr;
            cs.prm.i_frame_reference = refs;
            add(cs);
        }
    // bframe bias / scenecut threshold sweeps
    for (int bias : {0, 10, 25, 50, 100})
    {
        char nm[80]; snprintf(nm, sizeof nm, "bias%d", bias);
        Case cs = make_case(nm, 16, 700 + bias, 1, {});
        cs.prm.i_bframe_bias = bias;
        add(cs);
    }
    for (int thr : {0, 5, 10, 25, 40, 60, 100})
    {
        char nm[80]; snprintf(nm, sizeof nm, "thr%d_cut6", thr);
        Case cs = make_case(nm, 14, 800 + thr, 1, {6});
        cs.prm.i_scenecut_threshold = thr;
        add(cs);
        char nm2[80]; snprintf(nm2, sizeof nm, "thr%d_flat", thr);
        Case cs2 = make_case(nm2, 14, 900 + thr, 0, {});
        cs2.prm.i_scenecut_threshold = thr;
        add(cs2);
    }
    // GOP boundaries: keyint_max/min combos, last_keyframe offsets
    for (int kmax : {4, 5, 8, 10, 250})
        for (int kmin : {1, 2, 4, 25})
        {
            if (kmin > kmax && kmax != 250) continue;
            char nm[96]; snprintf(nm, sizeof nm, "gop_max%d_min%d", kmax, kmin);
            Case cs = make_case(nm, 16, 1000 + kmax * 3 + kmin, 1, {});
            cs.prm.i_keyint_max = kmax;
            cs.prm.i_keyint_min = kmin;
            cs.last_keyframe_init = 0;
            add(cs);
        }
    for (int ago : {0, 1, 2, 3, 4, 6, 7}) // ago<kmax=8: upstream anchor invariant (keyint_limit>=0)
    {
        char nm[96]; snprintf(nm, sizeof nm, "gop_ago%d_max8", ago);
        Case cs = make_case(nm, 16, 1100 + ago, 1, {});
        cs.prm.i_keyint_max = 8;
        cs.prm.i_keyint_min = 3;
        cs.last_keyframe_init = -ago; // i_frame of anchor is 0, last keyframe at -ago
        add(cs);
        char nm2[96]; snprintf(nm2, sizeof nm, "gop_ago%d_max8_open", ago);
        Case cs2 = make_case(nm2, 16, 1200 + ago, 1, {});
        cs2.prm.i_keyint_max = 8;
        cs2.prm.i_keyint_min = 3;
        cs2.prm.b_open_gop = 1;
        cs2.last_keyframe_init = -ago;
        add(cs2);
    }
    // keyint_min == keyint_max (scenecut bias branch), infinite keyint
    {
        Case cs = make_case("kmin_eq_kmax8", 16, 1301, 1, {5});
        cs.prm.i_keyint_max = 8; cs.prm.i_keyint_min = 8;
        add(cs);
        Case cs2 = make_case("keyint_infinite", 20, 1302, 1, {7});
        cs2.prm.i_keyint_max = X264_KEYINT_MAX_INFINITE;
        cs2.prm.i_keyint_min = 25;
        cs2.poc0 = 40;
        cs2.last_keyframe_init = 37;
        add(cs2);
        Case cs3 = make_case("keyint_inf_kmin_eq", 20, 1303, 1, {7});
        cs3.prm.i_keyint_max = X264_KEYINT_MAX_INFINITE;
        cs3.prm.i_keyint_min = X264_KEYINT_MAX_INFINITE;
        cs3.poc0 = 40;
        cs3.last_keyframe_init = 37;
        add(cs3);
    }
    // open GOP + bluray
    for (int bluray : {0, 1})
    {
        char nm[96]; snprintf(nm, sizeof nm, "opengop_bluray%d", bluray);
        Case cs = make_case(nm, 20, 1400 + bluray, 1, {9});
        cs.prm.b_open_gop = 1;
        cs.prm.b_bluray_compat = bluray;
        cs.prm.i_keyint_max = 10;
        cs.prm.i_keyint_min = 4;
        add(cs);
    }
    // intra refresh (skips keyframe-limit loops; scenecut low-gop bias branch)
    {
        Case cs = make_case("intra_refresh", 16, 1501, 1, {6});
        cs.prm.b_intra_refresh = 1;
        cs.prm.i_keyint_max = 8;
        add(cs);
        Case cs2 = make_case("intra_refresh_poc0", 16, 1502, 1, {});
        cs2.prm.b_intra_refresh = 1;
        cs2.prm.i_keyint_max = 4;
        cs2.prm.i_keyint_min = 2;
        add(cs2);
    }
    // forced types at assorted positions
    for (int pos : {1, 2, 4, 7})
    {
        const int fts[6] = {X264_TYPE_KEYFRAME, X264_TYPE_I, X264_TYPE_IDR, X264_TYPE_P, X264_TYPE_B, X264_TYPE_BREF};
        const char *ftn[6] = {"KEYFRAME", "I", "IDR", "P", "Bforced", "BREFforced"};
        for (int fi = 0; fi < 6; fi++)
        {
            char nm[96]; snprintf(nm, sizeof nm, "forced_%s_at%d", ftn[fi], pos);
            Case cs = make_case(nm, 14, 1600 + pos * 7 + fts[fi], 1, {});
            cs.forced[pos] = fts[fi];
            add(cs);
        }
    }
    // forced BREFs interacting with pyramid demotion in decide
    {
        Case cs = make_case("bref_forced_pyr0", 12, 1701, 1, {});
        cs.prm.i_bframe_pyramid = 0;
        cs.forced[2] = X264_TYPE_BREF; cs.forced[5] = X264_TYPE_BREF;
        add(cs);
        Case cs2 = make_case("bref_forced_pyr1", 12, 1702, 1, {});
        cs2.prm.i_bframe_pyramid = 1;
        cs2.forced[2] = X264_TYPE_BREF; cs2.forced[5] = X264_TYPE_BREF;
        add(cs2);
        Case cs3 = make_case("bref_forced_pyr2_refs3", 12, 1703, 1, {});
        cs3.prm.i_frame_reference = 3;
        cs3.forced[2] = X264_TYPE_BREF; cs3.forced[5] = X264_TYPE_BREF; cs3.forced[8] = X264_TYPE_BREF;
        add(cs3);
    }
    // frame packing 5: right-view scenecut suppression (odd poc)
    {
        Case cs = make_case("packing5_odd", 12, 1801, 1, {4});
        cs.prm.i_frame_packing = 5;
        cs.poc0 = 1; // anchor poc odd; frames[1] poc=2 even... make cut frame odd below
        add(cs);
        Case cs2 = make_case("packing5_odd2", 12, 1802, 1, {5});
        cs2.prm.i_frame_packing = 5;
        cs2.poc0 = 0;
        add(cs2);
    }
    // anchor poc nonzero / last_keyframe in the past (poc arithmetic)
    {
        Case cs = make_case("poc_offset100", 16, 1901, 1, {8});
        cs.poc0 = 100;
        cs.last_keyframe_init = 93;
        cs.prm.i_keyint_max = 12;
        cs.prm.i_keyint_min = 5;
        add(cs);
    }
    // scenecut disabled (threshold 0) + bframe adapt none: gate off path
    {
        Case cs = make_case("gate_off", 12, 2001, 1, {4});
        cs.prm.i_scenecut_threshold = 0;
        cs.prm.i_bframe_adaptive = X264_B_ADAPT_NONE;
        cs.prm.b_mb_tree = 0;
        add(cs);
        Case cs2 = make_case("gate_off_bf0", 12, 2002, 1, {});
        cs2.prm.i_scenecut_threshold = 0;
        cs2.prm.i_bframe = 0;
        cs2.prm.b_mb_tree = 0;
        add(cs2);
    }
    // stat_read: types from recorded rc types (incl. odd ones)
    {
        Case cs = make_case("stat_read", 12, 2101, 1, {});
        cs.prm.b_stat_read = 1;
        int seq[12] = {5,5,3,5,4,5,3,0,5,5,3,2}; // B B P B BREF B P AUTO B B P I (poc order)
        for (int i = 0; i < 12; i++) cs.rc_type[i + 1] = seq[i];
        add(cs);
    }
    // psy+mbtree / vbv_lookahead: num_frames extension branch
    {
        Case cs = make_case("psy_mbtree", 16, 2201, 1, {});
        cs.prm.b_psy = 1; cs.prm.b_mb_tree = 1;
        cs.prm.i_keyint_max = 6; cs.prm.i_keyint_min = 3;
        add(cs);
        Case cs2 = make_case("vbv_lookahead_ext", 16, 2202, 1, {});
        cs2.prm.b_vbv_lookahead = 1;
        cs2.prm.b_mb_tree = 0;
        cs2.prm.i_keyint_max = 6; cs2.prm.i_keyint_min = 3;
        add(cs2);
    }
    // deterministic-style truncated i_max_search
    {
        Case cs = make_case("max_search3", 16, 2301, 1, {});
        cs.prm.i_max_search = 3;
        add(cs);
        Case cs2 = make_case("max_search1", 16, 2302, 1, {});
        cs2.prm.i_max_search = 1;
        add(cs2);
    }
    // keyint_limit == 0-ish early I return: keyint_max small, last keyframe far past
    {
        Case cs = make_case("keyint_limit0", 8, 2401, 1, {});
        cs.prm.i_keyint_max = 4;
        cs.prm.i_keyint_min = 2;
        cs.last_keyframe_init = -10;
        // keyint_limit = 4 - 0 + (-10) - 1 < 0 -> min(framecnt, negative) <0: num_frames negative?
        // upstream X264_MIN(framecnt, keyint_limit) yields negative; loops skip; scenecut path
        // accesses frames[1] only via AUTO_OR_I check (exists). num_frames==0 branch is
        // `else if(num_frames==0)` after open_gop check; negative falls through with zero
        // loop iterations and frames[num_frames] access in bframe tail... To stay in the
        // well-defined snapshot domain (last_keyframe is always >= -keyint_max and poc of
        // anchor >= last_keyframe + its distance), keep limit >= 0 here:
        cs.last_keyframe_init = -3; // limit = 4 - 0 -3 -1 = 0
        add(cs);
    }
    // Engineered ties / boundaries (random costs almost never hit these):
    // uniform inter costs + bias=-20 (denom=100) make every path cost equal:
    // trellis keeps the first (all-P) path, FAST keeps P (cost_b<cost_p false).
    for (int adapt : {1, 2})
    {
        char nm[80]; snprintf(nm, sizeof nm, "tie_uniform_adapt%d", adapt);
        Case cs = make_case(nm, 10, 2501 + adapt, 0, {});
        cs.prm.i_bframe_adaptive = adapt;
        cs.prm.i_bframe_bias = -20;
        cs.prm.i_scenecut_threshold = 0;
        for (int b = 0; b <= cs.next_size; b++)
        {
            cs.costs.intra_cost[b] = 1000000;
            for (int d0 = 0; d0 < MAXD; d0++)
                for (int d1 = 0; d1 < MAXD; d1++)
                    cs.costs.inter_cost[b][d0][d1] = 500000;
        }
        add(cs);
    }
    // Scenecut boundary: gop==kmin -> f_bias=f_thresh_min=0.1 (thr=40).
    // (1-0.1)*1000000 = 900000 (float) / 899999.98 (double): pcost 900000
    // must cut, 899999 must not, on both sides identically.
    for (int pc : {899999, 900000, 900001})
    {
        char nm[80]; snprintf(nm, sizeof nm, "scenecut_boundary_p%d", pc);
        Case cs = make_case(nm, 6, 2600 + pc % 97, 0, {});
        cs.prm.i_scenecut_threshold = 40;
        cs.prm.i_keyint_min = 25;
        cs.prm.i_keyint_max = 250;
        cs.last_keyframe_init = -24; // frame1 poc=1 -> gop=25 == kmin
        cs.costs.intra_cost[1] = 1000000;
        cs.costs.inter_cost[1][1][0] = pc;
        add(cs);
    }
    // icost == 0: pcost >= (1-bias)*0 is always true in C.
    {
        Case cs = make_case("scenecut_icost0", 6, 2701, 0, {});
        cs.prm.i_scenecut_threshold = 40;
        cs.costs.intra_cost[1] = 0;
        cs.costs.inter_cost[1][1][0] = 0;
        add(cs);
    }
    // random fuzz
    {
        std::mt19937 rng(424242);
        for (int i = 0; i < 220; i++)
        {
            int N = 1 + (int)(rng() % 24);
            Case cs = make_case("fuzz", N, 3000 + i, (int)(rng() % 3), {});
            cs.prm.i_bframe = (int)(rng() % 9);
            cs.prm.i_bframe_adaptive = (int)(rng() % 3);
            cs.prm.i_bframe_pyramid = (int)(rng() % 3);
            cs.prm.i_frame_reference = 1 + (int)(rng() % 8);
            cs.prm.i_scenecut_threshold = (int)(rng() % 5) * 20;
            cs.prm.i_bframe_bias = (int)(rng() % 4) * 10;
            cs.prm.i_keyint_max = (rng() % 4 == 0) ? X264_KEYINT_MAX_INFINITE : (4 + (int)(rng() % 30));
            cs.prm.i_keyint_min = 1 + (int)(rng() % 25);
            if (cs.prm.i_keyint_min > cs.prm.i_keyint_max && cs.prm.i_keyint_max != X264_KEYINT_MAX_INFINITE)
                cs.prm.i_keyint_min = cs.prm.i_keyint_max;
            cs.prm.b_open_gop = (int)(rng() % 2);
            cs.prm.b_bluray_compat = cs.prm.b_open_gop ? (int)(rng() % 2) : 0;
            cs.prm.b_intra_refresh = (int)(rng() % 4 == 0);
            cs.prm.b_mb_tree = (int)(rng() % 2);
            cs.prm.b_psy = (int)(rng() % 2);
            cs.prm.b_vbv_lookahead = (int)(rng() % 4 == 0);
            cs.prm.i_frame_packing = (rng() % 6 == 0) ? 5 : 0;
            cs.poc0 = (int)(rng() % 50);
            int ago = (int)(rng() % 30);
            // Upstream invariant: anchor is before the forced-keyframe
            // deadline, i.e. keyint_limit = kmax-ago-1 >= 0.
            if (cs.prm.i_keyint_max != X264_KEYINT_MAX_INFINITE && ago >= cs.prm.i_keyint_max)
                ago = cs.prm.i_keyint_max - 1;
            cs.last_keyframe_init = cs.poc0 - ago;
            cs.prm.i_max_search = 1 + (int)(rng() % (uint32_t)N);
            // random cuts
            std::vector<int> cuts;
            for (int c = 1; c <= N; c++) if (rng() % 8 == 0) cuts.push_back(c);
            build_costs(cs, (int)(rng() % 3), cuts, 5000 + i);
            // occasional forced types
            for (int j = 1; j <= N; j++)
                if (rng() % 12 == 0) cs.forced[j] = 1 + (int)(rng() % 6);
            char nm[64]; snprintf(nm, sizeof nm, "fuzz%d_N%d", i, N);
            cs.name = nm;
            add(cs);
        }
    }
    return v;
}

// ---------------- GPU buffers ----------------
// push constants (uint32 words):
//  0 i_bframe        1 i_bframe_adaptive  2 i_bframe_pyramid  3 i_frame_reference
//  4 i_keyint_max    5 i_keyint_min       6 i_scenecut_threshold 7 i_bframe_bias
//  8 b_open_gop      9 b_intra_refresh   10 b_bluray_compat  11 i_frame_packing
// 12 b_mb_tree      13 b_vbv_lookahead   14 b_psy            15 b_stat_read
// 16 i_max_search   17 next_size         18 poc0(last? no: F0 poc set in frame buf)
// 19 last_keyframe_init                    20 mode(0=full pipeline)
// bindings:
//  0 frames: stride 6 [poc, forced, type0, b_scenecut0, rc_type, anchor?]
//  1 intra_cost[N+1]
//  2 inter_cost[(N+1)*18*18]  idx ((b*18)+d0)*18+d1
//  3 intra_mbs[(N+1)*18]      idx b*18+d0
//  4 output types stride 4: [i_type, b_keyframe, b_last_minigop, i_bframes] per frame
//  5 output misc: [bframes, last_keyframe, g_num_frames_used, g_reset_start,
//                  g_early_return, coded_perm... (next_size+2 words)]
//  6 scratch: trellis best_paths/paths (17*256 + 2*256) uint32 chars
//  7 unused (dummy)
std::vector<uint32_t> make_push(const Case &cs)
{
    const Params &p = cs.prm;
    return {(uint32_t)p.i_bframe, (uint32_t)p.i_bframe_adaptive, (uint32_t)p.i_bframe_pyramid,
            (uint32_t)p.i_frame_reference, (uint32_t)p.i_keyint_max, (uint32_t)p.i_keyint_min,
            (uint32_t)p.i_scenecut_threshold, (uint32_t)p.i_bframe_bias,
            (uint32_t)p.b_open_gop, (uint32_t)p.b_intra_refresh, (uint32_t)p.b_bluray_compat,
            (uint32_t)p.i_frame_packing, (uint32_t)p.b_mb_tree, (uint32_t)p.b_vbv_lookahead,
            (uint32_t)p.b_psy, (uint32_t)p.b_stat_read, (uint32_t)p.i_max_search,
            (uint32_t)cs.next_size, 0u, (uint32_t)cs.last_keyframe_init, 0u};
}

} // namespace

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        std::fprintf(stderr, "usage: slicetype_parity <slicetype.spv>\n");
        return 2;
    }
    const char *spv = argv[1];
    std::vector<Case> cases = gen_cases();
    byteexact::Gpu gpu;

    long long total_cases = 0, total_frames = 0, mismatches = 0;
    int shown = 0;

    for (const Case &cs : cases)
    {
        int N = cs.next_size;
        int NF = N + 1;
        // --- C reference run ---
        P = cs.prm;
        C = cs.costs;
        for (int i = 0; i < NF; i++)
        {
            F[i].i_frame = cs.poc0 + i;
            F[i].i_type = cs.forced[i];
            F[i].i_forced_type = cs.forced[i];
            F[i].b_scenecut = cs.scenecut0[i];
            F[i].b_keyframe = 0;
            F[i].b_last_minigop_bframe = 0;
            F[i].i_bframes = 0;
            F[i].rc_type = cs.rc_type[i];
        }
        g_last_keyframe = cs.last_keyframe_init;
        g_case_name = cs.name.c_str();
        int coded_ref[MAXF] = {0};
        int bframes_ref = 0;
        run_reference(N, bframes_ref, coded_ref);

        // expected words
        std::vector<uint32_t> expect_misc;
        expect_misc.push_back((uint32_t)bframes_ref);
        expect_misc.push_back((uint32_t)g_last_keyframe);
        expect_misc.push_back((uint32_t)g_num_frames_used);
        expect_misc.push_back((uint32_t)g_reset_start);
        expect_misc.push_back((uint32_t)g_early_return);
        for (int i = 0; i <= bframes_ref && i < MAXF; i++)
            expect_misc.push_back((uint32_t)coded_ref[i]);

        // --- GPU run ---
        std::vector<std::vector<uint32_t>> bufs(8);
        bufs[0].assign(NF * 6, 0);
        for (int i = 0; i < NF; i++)
        {
            bufs[0][i * 6 + 0] = (uint32_t)(cs.poc0 + i);
            bufs[0][i * 6 + 1] = (uint32_t)cs.forced[i];
            bufs[0][i * 6 + 2] = (uint32_t)cs.forced[i]; // type0 == forced (init)
            bufs[0][i * 6 + 3] = (uint32_t)cs.scenecut0[i];
            bufs[0][i * 6 + 4] = (uint32_t)cs.rc_type[i];
            bufs[0][i * 6 + 5] = 0;
        }
        bufs[1].assign(NF, 0);
        for (int i = 0; i < NF; i++) bufs[1][i] = (uint32_t)cs.costs.intra_cost[i];
        bufs[2].assign((size_t)NF * MAXD * MAXD, 0);
        for (int b = 0; b < NF; b++)
            for (int d0 = 0; d0 < MAXD; d0++)
                for (int d1 = 0; d1 < MAXD; d1++)
                    bufs[2][((size_t)b * MAXD + d0) * MAXD + d1] = (uint32_t)cs.costs.inter_cost[b][d0][d1];
        bufs[3].assign((size_t)NF * MAXD, 0);
        for (int b = 0; b < NF; b++)
            for (int d0 = 0; d0 < MAXD; d0++)
                bufs[3][b * MAXD + d0] = (uint32_t)cs.costs.intra_mbs[b][d0];
        bufs[4].assign(NF * 4, 0xdeadbeefu);
        bufs[5].assign(N + 128, 0xdeadbeefu);
        bufs[6].assign(20 * 256, 0);
        bufs[7].assign(1, 0);
        auto push = make_push(cs);
        gpu.run(spv, bufs, push, 1);

        g_case_name = cs.name.c_str();
        if (debug_this())
        {
            std::fprintf(stderr, "case %s bf=%d adapt=%d pyr=%d refs=%d kmax=%d kmin=%d thr=%d bias=%d open=%d intraref=%d bluray=%d pack=%d mbtree=%d vbv=%d psy=%d maxsearch=%d poc0=%d lastkey=%d N=%d\n",
                         cs.name.c_str(), P.i_bframe, P.i_bframe_adaptive, P.i_bframe_pyramid, P.i_frame_reference,
                         P.i_keyint_max, P.i_keyint_min, P.i_scenecut_threshold, P.i_bframe_bias, P.b_open_gop,
                         P.b_intra_refresh, P.b_bluray_compat, P.i_frame_packing, P.b_mb_tree, P.b_vbv_lookahead,
                         P.b_psy, P.i_max_search, cs.poc0, cs.last_keyframe_init, N);
            std::fprintf(stderr, "GPU last-scenecut pcost=%u icost=%u f_bias_bits=0x%08x gop=%u res=%u\n", bufs[5][90], bufs[5][91], bufs[5][92], bufs[5][93], bufs[5][94]);
            std::fprintf(stderr, "GPU at-reset num_bframes=%u num_analysed=%u\n", bufs[5][96], bufs[5][97]);
            std::fprintf(stderr, "GPU post-analyse types:");
            for (int i = 0; i <= N; i++) std::fprintf(stderr, " %u", bufs[5][16 + i]);
            std::fprintf(stderr, "\n  forced:");
            for (int i = 0; i <= N; i++) std::fprintf(stderr, " %d", cs.forced[i]);
            std::fprintf(stderr, "\n");
        }
        // --- compare ---
        total_cases++;
        for (int i = 0; i < NF; i++)
        {
            total_frames++;
            uint32_t wt = bufs[4][i * 4 + 0], wk = bufs[4][i * 4 + 1],
                     wl = bufs[4][i * 4 + 2], wb = bufs[4][i * 4 + 3];
            if ((int32_t)wt != F[i].i_type || (int32_t)wk != F[i].b_keyframe ||
                (int32_t)wl != F[i].b_last_minigop_bframe || (int32_t)wb != F[i].i_bframes)
            {
                mismatches++;
                if (shown < 20)
                {
                    shown++;
                    std::fprintf(stderr, "MISMATCH %s frame %d: type got %u exp %d | key got %u exp %d | lastgot %u exp %d | bf got %u exp %d\n",
                                 cs.name.c_str(), i, wt, F[i].i_type, wk, F[i].b_keyframe, wl,
                                 F[i].b_last_minigop_bframe, wb, F[i].i_bframes);
                }
            }
        }
        for (size_t i = 0; i < expect_misc.size(); i++)
        {
            total_frames++;
            if (bufs[5][i] != expect_misc[i])
            {
                mismatches++;
                if (shown < 20)
                {
                    shown++;
                    std::fprintf(stderr, "MISMATCH %s misc[%zu]: got %u (0x%08x) exp %u (0x%08x)\n",
                                 cs.name.c_str(), i, bufs[5][i], bufs[5][i], expect_misc[i], expect_misc[i]);
                }
            }
        }
    }

    std::printf("slicetype_parity: cases=%lld frames_compared=%lld mismatches=%lld -> %s\n",
                total_cases, total_frames, mismatches, mismatches ? "FAIL" : "PASS");
    return mismatches ? 1 : 0;
}
