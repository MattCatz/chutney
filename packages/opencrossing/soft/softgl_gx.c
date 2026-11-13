/* The GX draw: what the port's vertex shader and generated fragment shaders
 * compute, taken straight from g_gx. Transform, per-vertex lighting and
 * texgen happen here; the TEV setup is handed to the rasteriser as is. */
#include "softgl_internal.h"

#define TEXMTX0 30
#define TEXMTX_IDENTITY 60
#define TG_NRM 1

static SglVert vbuf[PC_GX_MAX_VERTS];

static int tex_mtx_slot(int id)
{
    if (id == TEXMTX_IDENTITY) return -1;
    if (id >= 0 && id < 10) return id;
    if (id >= TEXMTX0 && id < TEXMTX_IDENTITY) return (id - TEXMTX0) / 3;
    return -1;
}

static inline int to255(float f) { return (int)lrintf(f * 255.0f); }

static void konst(const PCGXTevStage* ts, int out[4])
{
    int cs = ts->k_color_sel, as = ts->k_alpha_sel, k;
    if (cs <= 7) {
        out[0] = out[1] = out[2] = (8 - cs) * 255 / 8;
    } else if (cs <= 11) {
        out[0] = out[1] = out[2] = 0;
    } else if (cs <= 15) {
        for (k = 0; k < 3; k++) out[k] = to255(g_gx.tev_k_colors[cs - 12][k]);
    } else {
        out[0] = out[1] = out[2] = to255(g_gx.tev_k_colors[(cs - 16) & 3][((cs - 16) >> 2) & 3]);
    }
    if (as <= 7) out[3] = (8 - as) * 255 / 8;
    else if (as <= 15) out[3] = 0;
    else out[3] = to255(g_gx.tev_k_colors[(as - 16) & 3][((as - 16) >> 2) & 3]);
}

static void setup(SglDraw* d)
{
    int ns = g_gx.num_tev_stages, s, k;
    if (ns > PC_GX_MAX_TEV_STAGES) ns = PC_GX_MAX_TEV_STAGES;
    if (ns < 0) ns = 0;
    d->nstages = ns;
    for (s = 0; s < 4; s++)
        for (k = 0; k < 4; k++) d->reg[s][k] = to255(g_gx.tev_colors[s][k]);
    for (s = 0; s < ns; s++) {
        const PCGXTevStage* ts = &g_gx.tev_stages[s];
        SglStage* st = &d->st[s];
        const PCGXTevSwapTable* tsw = &g_gx.tev_swap_table[ts->tex_swap & 3];
        const PCGXTevSwapTable* rsw = &g_gx.tev_swap_table[ts->ras_swap & 3];
        int tc = (ts->tex_coord >= 0 && ts->tex_coord < 8) ? ts->tex_coord : s;

        st->cin[0] = ts->color_a; st->cin[1] = ts->color_b; st->cin[2] = ts->color_c; st->cin[3] = ts->color_d;
        st->ain[0] = ts->alpha_a; st->ain[1] = ts->alpha_b; st->ain[2] = ts->alpha_c; st->ain[3] = ts->alpha_d;
        st->cop = ts->color_op; st->cbias = ts->color_bias; st->cscale = ts->color_scale;
        st->cclamp = ts->color_clamp; st->cout = ts->color_out;
        st->aop = ts->alpha_op; st->abias = ts->alpha_bias; st->ascale = ts->alpha_scale;
        st->aclamp = ts->alpha_clamp; st->aout = ts->alpha_out;
        konst(ts, st->kon);
        st->tex = NULL;
        if (ts->tex_map >= 0 && ts->tex_map < 8 && g_gx.gl_textures[ts->tex_map])
            st->tex = sgl_tex(g_gx.gl_textures[ts->tex_map]);
        st->tc = tc == 0 ? 0 : 1;
        st->tswap[0] = tsw->r; st->tswap[1] = tsw->g; st->tswap[2] = tsw->b; st->tswap[3] = tsw->a;
        st->rswap[0] = rsw->r; st->rswap[1] = rsw->g; st->rswap[2] = rsw->b; st->rswap[3] = rsw->a;
    }
    d->acomp0 = g_gx.alpha_comp0; d->aref0 = g_gx.alpha_ref0; d->aop = g_gx.alpha_op;
    d->acomp1 = g_gx.alpha_comp1; d->aref1 = g_gx.alpha_ref1;
    d->fog = g_gx.fog_type != 0;
    for (k = 0; k < 3; k++) d->fogc[k] = to255(g_gx.fog_color[k]);
}

static void light_vertex(const float* eye, const float* n, float* acc)
{
    unsigned mask = (unsigned)g_gx.chan_ctrl_light_mask[0];
    int diff_fn = g_gx.chan_ctrl_diff_fn[0], attn_fn = g_gx.chan_ctrl_attn_fn[0], i;
    for (i = 0; i < 8; i++) {
        float lx, ly, lz, dist, diff = 1.0f, atten = 1.0f;
        if (!(mask & (1u << i))) continue;
        lx = g_gx.lights[i].pos[0] - eye[0];
        ly = g_gx.lights[i].pos[1] - eye[1];
        lz = g_gx.lights[i].pos[2] - eye[2];
        dist = sqrtf(lx * lx + ly * ly + lz * lz);
        if (dist > 0.0001f) { lx /= dist; ly /= dist; lz /= dist; }
        else { lx = 0; ly = 0; lz = 1; }
        if (diff_fn) {
            diff = n[0] * lx + n[1] * ly + n[2] * lz;
            if (diff_fn == 2 && diff < 0) diff = 0;
        }
        if (attn_fn == 2) {
            const float* ld = g_gx.lights[i].dir;
            float len = sqrtf(ld[0] * ld[0] + ld[1] * ld[1] + ld[2] * ld[2]);
            if (len > 0.0001f) {
                float ca = (lx * ld[0] + ly * ld[1] + lz * ld[2]) / len;
                float spot = g_gx.lights[i].a0 + g_gx.lights[i].a1 * ca + g_gx.lights[i].a2 * ca * ca;
                float dk = g_gx.lights[i].k0 + g_gx.lights[i].k1 * dist + g_gx.lights[i].k2 * dist * dist;
                if (dk > 0.0001f) {
                    atten = spot / dk;
                    atten = atten < 0 ? 0 : atten > 1 ? 1 : atten;
                }
            }
        }
        acc[0] += g_gx.lights[i].color[0] * diff * atten;
        acc[1] += g_gx.lights[i].color[1] * diff * atten;
        acc[2] += g_gx.lights[i].color[2] * diff * atten;
    }
}

static void transform(int count, int fog_on)
{
    float (*mv)[4] = g_gx.pos_mtx[g_gx.current_mtx];
    float (*nm)[3] = g_gx.nrm_mtx[g_gx.current_mtx];
    float (*pr)[4] = g_gx.projection_mtx;
    int lit = g_gx.num_chans > 0 && g_gx.chan_ctrl_enable[0];
    int lights = lit && g_gx.chan_ctrl_light_mask[0];
    int tg_slot[2], tg_nrm[2], need_n, i, k, t;
    float fog_scale = g_gx.fog_end - g_gx.fog_start;

    fog_scale = 1.0f / (fog_scale > 1e-6f ? fog_scale : 1e-6f);
    for (t = 0; t < 2; t++) {
        tg_slot[t] = tex_mtx_slot(g_gx.tex_gen_mtx[t]);
        tg_nrm[t] = g_gx.tex_gen_src[t] == TG_NRM;
    }
    need_n = lights || tg_nrm[0] || tg_nrm[1];

    for (i = 0; i < count; i++) {
        const PCGXVertex* in = &g_gx.vertex_buffer[i];
        SglVert* o = &vbuf[i];
        float eye[3], n[3] = { 0, 0, 1 }, vc[4];

        for (k = 0; k < 3; k++)
            eye[k] = mv[k][0] * in->position[0] + mv[k][1] * in->position[1] + mv[k][2] * in->position[2] + mv[k][3];
        o->x = pr[0][0] * eye[0] + pr[0][1] * eye[1] + pr[0][2] * eye[2] + pr[0][3];
        o->y = pr[1][0] * eye[0] + pr[1][1] * eye[1] + pr[1][2] * eye[2] + pr[1][3];
        o->z = pr[2][0] * eye[0] + pr[2][1] * eye[1] + pr[2][2] * eye[2] + pr[2][3];
        o->w = pr[3][0] * eye[0] + pr[3][1] * eye[1] + pr[3][2] * eye[2] + pr[3][3];
        o->fog = fog_on ? (-eye[2] - g_gx.fog_start) * fog_scale : 0.0f;

        if (need_n) {
            float len;
            for (k = 0; k < 3; k++)
                n[k] = nm[k][0] * in->normal[0] + nm[k][1] * in->normal[1] + nm[k][2] * in->normal[2];
            len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (len > 1e-12f) { n[0] /= len; n[1] /= len; n[2] /= len; }
        }

        for (k = 0; k < 4; k++) vc[k] = in->color0[k] * (1.0f / 255.0f);
        if (g_gx.num_chans == 0) {
            o->c[0] = o->c[1] = o->c[2] = o->c[3] = 255.0f;
        } else {
            const float* mat = g_gx.chan_ctrl_mat_src[0] ? vc : g_gx.chan_mat_color[0];
            float mat_a = g_gx.chan_ctrl_mat_src[1] ? vc[3] : g_gx.chan_mat_color[0][3];
            if (lit) {
                const float* amb = g_gx.chan_ctrl_amb_src[0] ? vc : g_gx.chan_amb_color[0];
                float acc[3] = { 0, 0, 0 };
                if (lights) light_vertex(eye, n, acc);
                for (k = 0; k < 3; k++) {
                    float l = amb[k] + acc[k];
                    o->c[k] = mat[k] * (l < 0 ? 0 : l > 1 ? 1 : l) * 255.0f;
                }
            } else {
                for (k = 0; k < 3; k++) o->c[k] = mat[k] * 255.0f;
            }
            o->c[3] = (g_gx.chan_ctrl_enable[1] ? mat_a * g_gx.chan_amb_color[0][3] : mat_a) * 255.0f;
        }

        for (t = 0; t < 2; t++) {
            float s4[4];
            if (tg_nrm[t]) { s4[0] = n[0]; s4[1] = n[1]; s4[2] = n[2]; }
            else { s4[0] = in->texcoord[0][0]; s4[1] = in->texcoord[0][1]; s4[2] = 0; }
            s4[3] = 1;
            if (tg_slot[t] >= 0) {
                float (*tm)[4] = g_gx.tex_mtx[tg_slot[t]];
                o->uv[t][0] = tm[0][0] * s4[0] + tm[0][1] * s4[1] + tm[0][2] * s4[2] + tm[0][3] * s4[3];
                o->uv[t][1] = tm[1][0] * s4[0] + tm[1][1] * s4[1] + tm[1][2] * s4[2] + tm[1][3] * s4[3];
            } else {
                o->uv[t][0] = s4[0];
                o->uv[t][1] = s4[1];
            }
        }
    }
}

void sgl_gx_draw(SglTarget* tg, const SglState* gs, GLenum mode, int count, const GLushort* idx,
                 int nidx)
{
    SglDraw d;
    if (count <= 0) return;
    if (count > PC_GX_MAX_VERTS) count = PC_GX_MAX_VERTS;
    setup(&d);
    transform(count, d.fog);
    sgl_draw(tg, gs, &d, vbuf, count, mode, idx, nidx);
}
