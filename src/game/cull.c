/* Unity's per-camera culling loop, with NEON.
 *
 * libunity+0x10fff0 (4.7.2f1) goes over every renderer of the scene, for
 * every camera, and keeps those whose bounding box touches the view volume
 * (0x1eca8c, one plane at a time in scalar VFP) and that pass the camera's
 * layer and distance filter (0x11583c). With traffic it took 1.6 ms a
 * frame. This one tests four planes at a time, and looks at the layer
 * first for cameras that draw only a layer or two (the HUD's), which then
 * never touch the boxes. Both tests only reject, so their order does not
 * change the result: the same indices in the same order.
 *
 * Culling parameters (r0): +0x18 planes (float4 each), +0xb8 their count,
 * +0xbc layer mask, +0x1a0 five lists of { AABB *, node *, count } with
 * 24-byte AABBs (centre, extent) and 24-byte nodes (+4 layer).
 * Output (r1): five lists of { int *indices, int count, int }. */
#include "game/cull.h"
#include "platform/log.h"

#include <arm_neon.h>
#include <stdint.h>

typedef struct { float c[3], e[3]; } aabb;
typedef struct { uint32_t w[6]; } node;
typedef struct { const aabb *box; const node *nodes; int count; } in_list;
typedef struct { int *idx; int count; int pad; } out_list;

static unsigned (*s_filter)(const node *n, const aabb *b, const void *params);
static unsigned (*s_inside)(const aabb *b, const float *planes, int count);

#define MAX_GROUPS 8

void ecd_cull_bind(uintptr_t unity_base)
{
    s_filter = (void *)(unity_base + 0x11583c);
    s_inside = (void *)(unity_base + 0x1eca8c);
}

typedef struct { float32x4_t x, y, z, d, ax, ay, az; } planes4;

static inline int inside(const aabb *b, const planes4 *p, int groups)
{
    const float32x4_t lo = vld1q_f32(b->c);               /* cx cy cz ex */
    const float32x2_t hi = vld1_f32(b->e + 1);            /* ey ez */
    for (int g = 0; g < groups; g++, p++) {
        float32x4_t s = vmlaq_lane_f32(p->d, p->x, vget_low_f32(lo), 0);
        s = vmlaq_lane_f32(s, p->y, vget_low_f32(lo), 1);
        s = vmlaq_lane_f32(s, p->z, vget_high_f32(lo), 0);
        s = vmlaq_lane_f32(s, p->ax, vget_high_f32(lo), 1);
        s = vmlaq_lane_f32(s, p->ay, hi, 0);
        s = vmlaq_lane_f32(s, p->az, hi, 1);
        const uint32x4_t neg = vcltq_f32(s, vdupq_n_f32(0.0f));
        const uint32x2_t any = vorr_u32(vget_low_u32(neg), vget_high_u32(neg));
        if (vget_lane_u32(vpmax_u32(any, any), 0)) return 0;
    }
    return 1;
}

void ecd_cull(const uint8_t *params, void *out_lists)
{
    out_list *out = out_lists;
    const float *planes = (const float *)(params + 0x18);
    const int n_planes = *(const int *)(params + 0xb8);
    const uint32_t mask = *(const uint32_t *)(params + 0xbc);
    const in_list *in = (const in_list *)(params + 0x1a0);
    const int layer_first = __builtin_popcount(mask) <= 4;
    const int groups = (n_planes + 3) / 4;
    planes4 pl[MAX_GROUPS];

    if (groups > MAX_GROUPS) { LOGE("cull: %d planes", n_planes); return; }
    for (int g = 0; g < groups; g++) {
        float x[4] = { 0 }, y[4] = { 0 }, z[4] = { 0 }, d[4] = { 0 };
        for (int i = 0; i < 4 && g * 4 + i < n_planes; i++) {
            const float *q = planes + (g * 4 + i) * 4;
            x[i] = q[0]; y[i] = q[1]; z[i] = q[2]; d[i] = q[3];
        }
        pl[g].x = vld1q_f32(x); pl[g].y = vld1q_f32(y); pl[g].z = vld1q_f32(z); pl[g].d = vld1q_f32(d);
        pl[g].ax = vabsq_f32(pl[g].x); pl[g].ay = vabsq_f32(pl[g].y); pl[g].az = vabsq_f32(pl[g].z);
    }

    for (int l = 0; l < 5; l++) {
        const aabb *box = in[l].box;
        const node *nodes = in[l].nodes;
        const int count = in[l].count;
        int *idx = out[l].idx, k = 0;
        for (int i = 0; i < count; i++) {
            if (layer_first) {
                __builtin_prefetch(&nodes[i + 6]);
                if (!(mask >> (nodes[i].w[1] & 31) & 1)) continue;
            } else {
                __builtin_prefetch(&box[i + 6]);
            }
            if (inside(&box[i], pl, groups) && s_filter(&nodes[i], &box[i], params) == 1) idx[k++] = i;
        }
        out[l].count = k;
    }

#ifndef ECD_RELEASE
    /* The first calls, and then one in 256, against the game's own tests. */
    static unsigned calls, checked, wrong;
    if (calls++ < 300 || !(calls & 255)) {
        for (int l = 0; l < 5; l++) {
            int k = 0, bad = 0;
            for (int i = 0; i < in[l].count; i++) {
                if (s_inside(&in[l].box[i], planes, n_planes) != 1 || s_filter(&in[l].nodes[i], &in[l].box[i], params) != 1) continue;
                if (k >= out[l].count || out[l].idx[k] != i) { bad = 1; break; }
                k++;
            }
            if (bad || k != out[l].count) wrong++;
        }
        if (++checked == 300 || !(checked & 63))
            LOGI("cull: %u calls checked, %u lists differ (%d+%d+%d+%d+%d objects, mask %x, %d planes)", checked, wrong,
                 in[0].count, in[1].count, in[2].count, in[3].count, in[4].count, (unsigned)mask, n_planes);
    }
#endif
}
