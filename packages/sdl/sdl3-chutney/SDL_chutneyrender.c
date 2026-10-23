/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2025 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/

/*
  The "chutney" renderer: SDL 3.2's software renderer
  (src/render/software/SDL_render_sw.c), altered. Textures of 128x128 and up
  live in MMA, and the commands the MI GFX 2D engine can do go to it: copies
  go to it.

  Footguns:
  - Textures are cached mappings and the DRM pages write-combined. An
    invalidate drops lines the CPU dirtied since the last clean: every CPU
    write goes through CHUTNEY_CPU* first.
    buffers it wrote flushed; before the CPU touches a buffer, CHUTNEY_CPU*
    engine wrote.
  - A texture the app updates every frame waits for the engine to finish
    the previous frame's copy of it: such an app alternates two textures.
  - MMA textures are never RLE-encoded: the engine reads the pixels raw.
*/
#include "SDL_internal.h"

#if defined(SDL_VIDEO_DRIVER_CHUTNEY) && defined(SDL_VIDEO_RENDER_SW)

#include "../../render/SDL_sysrender.h"

#include "../../render/software/SDL_draw.h"
#include "../../render/software/SDL_blendfillrect.h"
#include "../../render/software/SDL_blendline.h"
#include "../../render/software/SDL_blendpoint.h"
#include "../../render/software/SDL_drawline.h"
#include "../../render/software/SDL_drawpoint.h"
#include "../../render/software/SDL_rotate.h"
#include "../../render/software/SDL_triangle.h"
#include "../SDL_pixels_c.h"
#include "SDL_chutneyvideo.h"

#define CHUTNEY_RENDERER_NAME "chutney"
#define CHUTNEY_ENGINE_MIN_AREA (128 * 128)   /* smaller is cheaper on the CPU than an engine round trip */

typedef struct
{
    const SDL_Rect *viewport;
    const SDL_Rect *cliprect;
    bool surface_cliprect_dirty;
    SDL_Color color;
} SW_DrawStateCache;

typedef struct
{
    SDL_Surface *surface;
    MI_PHY phy;          /* 0: heap memory, CPU only */
    MI_U32 size;
    bool dirty;          /* CPU writes not yet flushed for the engine */
    bool engine_wrote;   /* the engine drew into it since the CPU last invalidated it */
    Uint64 op;           /* the last engine operation on it, and its fence */
    MI_U16 fence;
} CHUTNEY_TextureData;

typedef struct
{
    SDL_Surface *surface;
    SDL_Surface *window;
    CHUTNEY_TextureData *target;   /* the render target texture, NULL for the window */
    MI_U16 fence;                  /* the last operation's */
    Uint64 ops;                    /* operations handed to the engine */
    Uint64 done;                   /* operations known finished */
    Uint64 window_op;              /* the last on the window's page, and its fence */
    MI_U16 window_fence;
    bool window_engine_wrote;
} SW_RenderData;

typedef struct CopyExData
{
    SDL_Rect srcrect;
    SDL_Rect dstrect;
    double angle;
    SDL_FPoint center;
    SDL_FlipMode flip;
    float scale_x;
    float scale_y;
} CopyExData;

static SDL_Surface *TexSurface(SDL_Texture *texture)
{
    return ((CHUTNEY_TextureData *)texture->internal)->surface;
}

static void CHUTNEY_Sync(SW_RenderData *data)
{
    if (data->done != data->ops) {
        MI_GFX_WaitAllDone(TRUE, data->fence);
        data->done = data->ops;
    }
}

/* Operation op finished, and with it every one before (the engine works in
   order). Fences are 16 bits: one from long ago may have come round again. */
static void CHUTNEY_WaitOp(SW_RenderData *data, Uint64 op, MI_U16 fence)
{
    if (op <= data->done) {
        return;
    }
    if (data->ops - op > 0x4000) {
        CHUTNEY_Sync(data);
        return;
    }
    MI_GFX_WaitAllDone(FALSE, fence);
    data->done = op;
}

/* Before the CPU reads or writes a texture. */
static void CHUTNEY_CPUTexture(SW_RenderData *data, CHUTNEY_TextureData *tex)
{
    if (!tex->phy) {
        return;
    }
    CHUTNEY_WaitOp(data, tex->op, tex->fence);
    if (tex->engine_wrote) {
        MI_SYS_FlushInvCache(tex->surface->pixels, tex->size);
        tex->engine_wrote = false;
    }
}

static void CHUTNEY_DrainCPU(void)
{
#if defined(__arm__) || defined(__aarch64__)
    __asm__ __volatile__("dsb" ::: "memory");
#else
    SDL_MemoryBarrierRelease();
#endif
}

static bool CHUTNEY_MIFormat(SDL_PixelFormat format, MI_GFX_ColorFmt_e *out)
{
    switch (format) {
    case SDL_PIXELFORMAT_XRGB8888:
    case SDL_PIXELFORMAT_ARGB8888:
        *out = E_MI_GFX_FMT_ARGB8888;
        return true;
    case SDL_PIXELFORMAT_XBGR8888:
    case SDL_PIXELFORMAT_ABGR8888:
        *out = E_MI_GFX_FMT_ABGR8888;
        return true;
    case SDL_PIXELFORMAT_RGB565:
        *out = E_MI_GFX_FMT_RGB565;
        return true;
    case SDL_PIXELFORMAT_XRGB1555:
    case SDL_PIXELFORMAT_ARGB1555:
        *out = E_MI_GFX_FMT_ARGB1555;
        return true;
    case SDL_PIXELFORMAT_XRGB4444:
    case SDL_PIXELFORMAT_ARGB4444:
        *out = E_MI_GFX_FMT_ARGB4444;
        return true;
    default:
        return false;
    }
}

/* The target as the engine sees it; false when it cannot reach it. */
static bool CHUTNEY_TargetSurface(SDL_Renderer *renderer, SDL_Surface *surface, MI_GFX_Surface_t *mi, bool *cached)
{
    SW_RenderData *data = (SW_RenderData *)renderer->internal;
    MI_PHY phy;

    if (data->target) {
        if (!data->target->phy) {
            return false;
        }
        phy = data->target->phy;
        *cached = true;
    } else if (!renderer->window || !CHUTNEY_GetFramebufferAddress(renderer->window, surface->pixels, &phy, cached)) {
        return false;
    }
    SDL_zerop(mi);
    if (!CHUTNEY_MIFormat(surface->format, &mi->eColorFmt)) {
        return false;
    }
    mi->phyAddr = phy;
    mi->u32Width = surface->w;
    mi->u32Height = surface->h;
    mi->u32Stride = surface->pitch;
    return true;
}

/* Before the engine reads or writes: the CPU's writes in memory, no cache
   line of a cached buffer left to land on top of the engine's output. */
static void CHUTNEY_PrepareEngine(SW_RenderData *data, SDL_Surface *target, bool target_cached, CHUTNEY_TextureData *src)
{
    if (src && src->dirty) {
        MI_SYS_FlushInvCache(src->surface->pixels, src->size);
        src->dirty = false;
    }
    if (data->target) {
        if (data->target->dirty) {
            MI_SYS_FlushInvCache(target->pixels, data->target->size);
            data->target->dirty = false;
        }
    } else if (target_cached) {
        MI_SYS_FlushInvCache(target->pixels, (MI_U32)target->pitch * (MI_U32)target->h);
    }
    CHUTNEY_DrainCPU();
}

/* An operation handed to the engine (its fence in data->fence). */
static void CHUTNEY_Submitted(SW_RenderData *data, CHUTNEY_TextureData *src)
{
    const Uint64 op = ++data->ops;

    if (src) {
        src->op = op;
        src->fence = data->fence;
    }
    if (data->target) {
        data->target->op = op;
        data->target->fence = data->fence;
        data->target->engine_wrote = true;
    } else {
        data->window_op = op;
        data->window_fence = data->fence;
        data->window_engine_wrote = true;
    }
}

static bool CHUTNEY_EngineFill(SDL_Renderer *renderer, SDL_Surface *surface, const SDL_Rect *rect, SDL_Color c)
{
    SW_RenderData *data = (SW_RenderData *)renderer->internal;
    MI_GFX_Surface_t dst;
    MI_GFX_Rect_t r;
    bool cached;

    if (rect->w * rect->h < CHUTNEY_ENGINE_MIN_AREA) {
        return false;
    }
    /* QuickFill takes an ARGB8888 value: only 32-bit targets of that layout */
    if (SDL_PIXELLAYOUT(surface->format) != SDL_PACKEDLAYOUT_8888 ||
        (SDL_PIXELORDER(surface->format) != SDL_PACKEDORDER_ARGB && SDL_PIXELORDER(surface->format) != SDL_PACKEDORDER_XRGB)) {
        return false;
    }
    if (!CHUTNEY_TargetSurface(renderer, surface, &dst, &cached)) {
        return false;
    }
    CHUTNEY_PrepareEngine(data, surface, cached, NULL);
    r.s32Xpos = rect->x;
    r.s32Ypos = rect->y;
    r.u32Width = rect->w;
    r.u32Height = rect->h;
    if (MI_GFX_QuickFill(&dst, &r, ((Uint32)c.a << 24) | ((Uint32)c.r << 16) | ((Uint32)c.g << 8) | c.b, &data->fence) != 0) {
        return false;
    }
    CHUTNEY_Submitted(data, NULL);
    return true;
}

/* A copy the engine can do exactly, inside the clip rect: the texture's
   pixels replace the target's (no blending, no modulation), or, for
   SDL_BLENDMODE_BLEND of a texture with alpha onto a target without, are
   blended by their alpha times the alpha modulation. dstrect is the
   texture's rect before turning; on screen it covers onscreen, which is
   dstrect itself unless a quarter turn swaps its sides. */
static bool CHUTNEY_EngineBlit(SDL_Renderer *renderer, SDL_Surface *surface, const SDL_RenderCommand *cmd,
                               const SW_DrawStateCache *drawstate, const SDL_Rect *srcrect, const SDL_Rect *dstrect,
                               const SDL_Rect *onscreen, MI_GFX_Rotate_e rotate, MI_GFX_Mirror_e mirror)
{
    static int logged;
    SW_RenderData *data = (SW_RenderData *)renderer->internal;
    CHUTNEY_TextureData *tex = (CHUTNEY_TextureData *)cmd->data.draw.texture->internal;
    SDL_Surface *src = tex->surface;
    const SDL_BlendMode blend = cmd->data.draw.blend;
    const SDL_Rect *clip = &surface->clip_rect;
    const Uint8 alpha = drawstate->color.a;
    bool blending = false;
    MI_GFX_Surface_t s, d;
    MI_GFX_Rect_t sr, dr;
    MI_GFX_Opt_t opt;
    bool cached;
    MI_S32 rc;

    if (!tex->phy || dstrect->w <= 0 || dstrect->h <= 0 || dstrect->w * dstrect->h < CHUTNEY_ENGINE_MIN_AREA) {
        return false;
    }
    if ((drawstate->color.r & drawstate->color.g & drawstate->color.b) != 0xFF) {
        return false;
    }
    if (blend == SDL_BLENDMODE_BLEND && SDL_ISPIXELFORMAT_ALPHA(src->format) && !SDL_ISPIXELFORMAT_ALPHA(surface->format)) {
        blending = true;
    } else if (alpha != 0xFF) {
        return false;
    } else if (blend != SDL_BLENDMODE_NONE &&
               !((blend == SDL_BLENDMODE_BLEND || blend == SDL_BLENDMODE_BLEND_PREMULTIPLIED) && !SDL_ISPIXELFORMAT_ALPHA(src->format))) {
        return false;
    }
    /* an opaque source has no alpha to give an alpha target */
    if (SDL_ISPIXELFORMAT_ALPHA(surface->format) && !SDL_ISPIXELFORMAT_ALPHA(src->format)) {
        return false;
    }
    if (onscreen->x < clip->x || onscreen->y < clip->y || onscreen->x + onscreen->w > clip->x + clip->w ||
        onscreen->y + onscreen->h > clip->y + clip->h) {
        return false;
    }
    if (srcrect->w <= 0 || srcrect->h <= 0 || srcrect->x < 0 || srcrect->y < 0 ||
        srcrect->x + srcrect->w > src->w || srcrect->y + srcrect->h > src->h) {
        return false;
    }
    if (!CHUTNEY_TargetSurface(renderer, surface, &d, &cached)) {
        return false;
    }
    SDL_zero(s);
    if (!CHUTNEY_MIFormat(src->format, &s.eColorFmt)) {
        return false;
    }
    s.phyAddr = tex->phy;
    s.u32Width = src->w;
    s.u32Height = src->h;
    s.u32Stride = src->pitch;
    sr.s32Xpos = srcrect->x;
    sr.s32Ypos = srcrect->y;
    sr.u32Width = srcrect->w;
    sr.u32Height = srcrect->h;
    /* The engine places a turned copy by its corner on screen but takes its
       size before turning */
    dr.s32Xpos = onscreen->x;
    dr.s32Ypos = onscreen->y;
    dr.u32Width = dstrect->w;
    dr.u32Height = dstrect->h;
    SDL_zero(opt);
    opt.eSrcDfbBldOp = E_MI_GFX_DFB_BLD_ONE;
    opt.eRotate = rotate;
    opt.eMirror = mirror;
    if (blending) {
        /* the engine premultiplies the source and adds the target times
           (1 - alpha), the alpha modulation as the global source color's
           alpha in the texture's format */
        if (alpha == 0) {
            return true;
        }
        opt.eDstDfbBldOp = E_MI_GFX_DFB_BLD_INVSRCALPHA;
        opt.eDFBBlendFlag = E_MI_GFX_DFB_BLEND_SRC_PREMULTIPLY;
        if (alpha != 0xFF) {
            const SDL_PixelFormatDetails *f = SDL_GetPixelFormatDetails(src->format);
            if (!f) {
                return false;
            }
            opt.u32GlobalSrcConstColor = ((Uint32)(alpha >> (8 - f->Abits)) << f->Ashift) & f->Amask;
            opt.eDFBBlendFlag = (MI_Gfx_DfbBlendFlags_e)(E_MI_GFX_DFB_BLEND_SRC_PREMULTIPLY |
                                                         E_MI_GFX_DFB_BLEND_COLORALPHA |
                                                         E_MI_GFX_DFB_BLEND_ALPHACHANNEL);
        }
    }

    CHUTNEY_PrepareEngine(data, surface, cached, tex);
    if (srcrect->w != dstrect->w || srcrect->h != dstrect->h) {
        CHUTNEY_SetGEFilter(cmd->data.draw.texture_scale_mode == SDL_SCALEMODE_NEAREST);
    }
    rc = MI_GFX_BitBlit(&s, &sr, &d, &dr, &opt, &data->fence);
    if (rc != 0) {
        if (logged++ < 3) {
            SDL_LogWarn(SDL_LOG_CATEGORY_RENDER, "chutney: BitBlit %dx%d -> %dx%d rotate %d mirror %d failed (0x%x), on the CPU",
                        srcrect->w, srcrect->h, dstrect->w, dstrect->h, (int)rotate, (int)mirror, (unsigned)rc);
        }
        return false;
    }
    CHUTNEY_Submitted(data, tex);
    return true;
}

static bool CHUTNEY_EngineCopy(SDL_Renderer *renderer, SDL_Surface *surface, const SDL_RenderCommand *cmd,
                               const SW_DrawStateCache *drawstate, const SDL_Rect *srcrect, const SDL_Rect *dstrect)
{
    return CHUTNEY_EngineBlit(renderer, surface, cmd, drawstate, srcrect, dstrect, dstrect,
                              E_MI_GFX_ROTATE_0, E_MI_GFX_MIRROR_NONE);
}

/* SDL_RenderTextureRotated by whole quarter turns (clockwise, about the
   center), or mirrored without turning. A mirror and a turn together stay on
   the CPU: which the engine applies first is unknown. */
static bool CHUTNEY_EngineCopyEx(SDL_Renderer *renderer, SDL_Surface *surface, const SDL_RenderCommand *cmd,
                                 const SW_DrawStateCache *drawstate, const CopyExData *copy)
{
    double angle = SDL_fmod(copy->angle, 360.0);
    const SDL_Rect *d = &copy->dstrect;
    MI_GFX_Rotate_e rotate;
    float cx, cy, minx, miny, maxx, maxy;
    SDL_Rect onscreen;
    int i;

    if (copy->scale_x != 1.0f || copy->scale_y != 1.0f) {
        return false;
    }
    if (angle < 0.0) {
        angle += 360.0;
    }
    if (angle == 0.0) {
        rotate = E_MI_GFX_ROTATE_0;
    } else if (angle == 90.0) {
        rotate = E_MI_GFX_ROTATE_90;
    } else if (angle == 180.0) {
        rotate = E_MI_GFX_ROTATE_180;
    } else if (angle == 270.0) {
        rotate = E_MI_GFX_ROTATE_270;
    } else {
        return false;
    }
    if (rotate != E_MI_GFX_ROTATE_0 && copy->flip != SDL_FLIP_NONE) {
        return false;
    }

    /* the corners of dstrect turned about the center, in screen coordinates
       (y down: a clockwise quarter turn takes (x, y) to (-y, x)) */
    cx = (float)d->x + copy->center.x;
    cy = (float)d->y + copy->center.y;
    minx = miny = maxx = maxy = 0.0f;
    for (i = 0; i < 4; i++) {
        const float px = (float)(d->x + ((i & 1) ? d->w : 0)) - cx;
        const float py = (float)(d->y + ((i & 2) ? d->h : 0)) - cy;
        float x, y;
        switch (rotate) {
        case E_MI_GFX_ROTATE_90:  x = -py; y = px;  break;
        case E_MI_GFX_ROTATE_180: x = -px; y = -py; break;
        case E_MI_GFX_ROTATE_270: x = py;  y = -px; break;
        default:                  x = px;  y = py;  break;
        }
        if (i == 0) {
            minx = maxx = x + cx;
            miny = maxy = y + cy;
        }
        minx = SDL_min(minx, x + cx);
        miny = SDL_min(miny, y + cy);
        maxx = SDL_max(maxx, x + cx);
        maxy = SDL_max(maxy, y + cy);
    }
    onscreen.x = (int)SDL_roundf(minx);
    onscreen.y = (int)SDL_roundf(miny);
    onscreen.w = (int)SDL_roundf(maxx) - onscreen.x;
    onscreen.h = (int)SDL_roundf(maxy) - onscreen.y;

    return CHUTNEY_EngineBlit(renderer, surface, cmd, drawstate, &copy->srcrect, d, &onscreen, rotate,
                              (MI_GFX_Mirror_e)(copy->flip & (SDL_FLIP_HORIZONTAL | SDL_FLIP_VERTICAL)));
}

/* ---- the software renderer, on CHUTNEY_TextureData ---- */

static SDL_Surface *SW_ActivateRenderer(SDL_Renderer *renderer)
{
    SW_RenderData *data = (SW_RenderData *)renderer->internal;

    if (!data->surface) {
        data->surface = data->window;
    }
    if (!data->surface) {
        SDL_Surface *surface = SDL_GetWindowSurface(renderer->window);
        if (surface) {
            data->surface = data->window = surface;
        }
    }
    return data->surface;
}

static void SW_WindowEvent(SDL_Renderer *renderer, const SDL_WindowEvent *event)
{
    SW_RenderData *data = (SW_RenderData *)renderer->internal;

    if (event->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
        CHUTNEY_Sync(data);
        data->surface = NULL;
        data->window = NULL;
    }
}

static bool SW_GetOutputSize(SDL_Renderer *renderer, int *w, int *h)
{
    SW_RenderData *data = (SW_RenderData *)renderer->internal;

    if (data->surface) {
        if (w) {
            *w = data->surface->w;
        }
        if (h) {
            *h = data->surface->h;
        }
        return true;
    }

    if (renderer->window) {
        SDL_GetWindowSizeInPixels(renderer->window, w, h);
        return true;
    }

    return SDL_SetError("Software renderer doesn't have an output surface");
}

static bool SW_CreateTexture(SDL_Renderer *renderer, SDL_Texture *texture, SDL_PropertiesID create_props)
{
    CHUTNEY_TextureData *tex = (CHUTNEY_TextureData *)SDL_calloc(1, sizeof(*tex));
    SDL_Surface *surface = NULL;
    MI_GFX_ColorFmt_e mifmt;
    Uint8 r, g, b, a;

    if (!tex) {
        return false;
    }
    if (texture->w * texture->h >= CHUTNEY_ENGINE_MIN_AREA && CHUTNEY_MIFormat(texture->format, &mifmt)) {
        const int pitch = (texture->w * SDL_BYTESPERPIXEL(texture->format) + 15) & ~15;
        const MI_U32 size = ((MI_U32)pitch * (MI_U32)texture->h + 4095) & ~4095U;
        void *vir = NULL;
        if (MI_SYS_MMA_Alloc(NULL, size, &tex->phy) == 0) {
            if (MI_SYS_Mmap(tex->phy, size, &vir, TRUE) == 0) {
                surface = SDL_CreateSurfaceFrom(texture->w, texture->h, texture->format, vir, pitch);
                if (!surface) {
                    MI_SYS_Munmap(vir, size);
                }
            }
            if (!surface) {
                MI_SYS_MMA_Free(tex->phy);
                tex->phy = 0;
            } else {
                tex->size = size;
                SDL_memset(vir, 0, size);
                tex->dirty = true;
            }
        }
    }
    if (!surface) {
        surface = SDL_CreateSurface(texture->w, texture->h, texture->format);
    }
    if (!SDL_SurfaceValid(surface)) {
        SDL_free(tex);
        return SDL_SetError("Cannot create surface");
    }
    tex->surface = surface;
    texture->internal = tex;
    r = (Uint8)SDL_roundf(SDL_clamp(texture->color.r, 0.0f, 1.0f) * 255.0f);
    g = (Uint8)SDL_roundf(SDL_clamp(texture->color.g, 0.0f, 1.0f) * 255.0f);
    b = (Uint8)SDL_roundf(SDL_clamp(texture->color.b, 0.0f, 1.0f) * 255.0f);
    a = (Uint8)SDL_roundf(SDL_clamp(texture->color.a, 0.0f, 1.0f) * 255.0f);
    SDL_SetSurfaceColorMod(surface, r, g, b);
    SDL_SetSurfaceAlphaMod(surface, a);
    SDL_SetSurfaceBlendMode(surface, texture->blendMode);

    /* Only RLE encode textures without an alpha channel since the RLE coder
     * discards the color values of pixels with an alpha value of zero.
     */
    if (!tex->phy && texture->access == SDL_TEXTUREACCESS_STATIC && !SDL_ISPIXELFORMAT_ALPHA(surface->format)) {
        SDL_SetSurfaceRLE(surface, 1);
    }

    return true;
}

static bool SW_UpdateTexture(SDL_Renderer *renderer, SDL_Texture *texture,
                            const SDL_Rect *rect, const void *pixels, int pitch)
{
    CHUTNEY_TextureData *tex = (CHUTNEY_TextureData *)texture->internal;
    SDL_Surface *surface = tex->surface;
    Uint8 *src, *dst;
    int row;
    size_t length;

    CHUTNEY_CPUTexture((SW_RenderData *)renderer->internal, tex);
    if (SDL_MUSTLOCK(surface)) {
        if (!SDL_LockSurface(surface)) {
            return false;
        }
    }
    src = (Uint8 *)pixels;
    dst = (Uint8 *)surface->pixels +
          rect->y * surface->pitch +
          rect->x * surface->fmt->bytes_per_pixel;
    length = (size_t)rect->w * surface->fmt->bytes_per_pixel;
    for (row = 0; row < rect->h; ++row) {
        SDL_memcpy(dst, src, length);
        src += pitch;
        dst += surface->pitch;
    }
    if (SDL_MUSTLOCK(surface)) {
        SDL_UnlockSurface(surface);
    }
    tex->dirty = true;
    return true;
}

static bool SW_LockTexture(SDL_Renderer *renderer, SDL_Texture *texture,
                          const SDL_Rect *rect, void **pixels, int *pitch)
{
    CHUTNEY_TextureData *tex = (CHUTNEY_TextureData *)texture->internal;
    SDL_Surface *surface = tex->surface;

    CHUTNEY_CPUTexture((SW_RenderData *)renderer->internal, tex);
    *pixels =
        (void *)((Uint8 *)surface->pixels + rect->y * surface->pitch +
                 rect->x * surface->fmt->bytes_per_pixel);
    *pitch = surface->pitch;
    return true;
}

static void SW_UnlockTexture(SDL_Renderer *renderer, SDL_Texture *texture)
{
    ((CHUTNEY_TextureData *)texture->internal)->dirty = true;
}

static bool SW_SetRenderTarget(SDL_Renderer *renderer, SDL_Texture *texture)
{
    SW_RenderData *data = (SW_RenderData *)renderer->internal;

    if (texture) {
        data->target = (CHUTNEY_TextureData *)texture->internal;
        data->surface = data->target->surface;
    } else {
        data->target = NULL;
        data->surface = data->window;
    }
    return true;
}

static bool SW_QueueNoOp(SDL_Renderer *renderer, SDL_RenderCommand *cmd)
{
    return true; // nothing to do in this backend.
}

static bool SW_QueueDrawPoints(SDL_Renderer *renderer, SDL_RenderCommand *cmd, const SDL_FPoint *points, int count)
{
    SDL_Point *verts = (SDL_Point *)SDL_AllocateRenderVertices(renderer, count * sizeof(SDL_Point), 0, &cmd->data.draw.first);
    int i;

    if (!verts) {
        return false;
    }

    cmd->data.draw.count = count;

    for (i = 0; i < count; i++, verts++, points++) {
        verts->x = (int)points->x;
        verts->y = (int)points->y;
    }

    return true;
}

static bool SW_QueueFillRects(SDL_Renderer *renderer, SDL_RenderCommand *cmd, const SDL_FRect *rects, int count)
{
    SDL_Rect *verts = (SDL_Rect *)SDL_AllocateRenderVertices(renderer, count * sizeof(SDL_Rect), 0, &cmd->data.draw.first);
    int i;

    if (!verts) {
        return false;
    }

    cmd->data.draw.count = count;

    for (i = 0; i < count; i++, verts++, rects++) {
        verts->x = (int)rects->x;
        verts->y = (int)rects->y;
        verts->w = SDL_max((int)rects->w, 1);
        verts->h = SDL_max((int)rects->h, 1);
    }

    return true;
}

static bool SW_QueueCopy(SDL_Renderer *renderer, SDL_RenderCommand *cmd, SDL_Texture *texture,
                        const SDL_FRect *srcrect, const SDL_FRect *dstrect)
{
    SDL_Rect *verts = (SDL_Rect *)SDL_AllocateRenderVertices(renderer, 2 * sizeof(SDL_Rect), 0, &cmd->data.draw.first);

    if (!verts) {
        return false;
    }

    cmd->data.draw.count = 1;

    verts->x = (int)srcrect->x;
    verts->y = (int)srcrect->y;
    verts->w = (int)srcrect->w;
    verts->h = (int)srcrect->h;
    verts++;

    verts->x = (int)dstrect->x;
    verts->y = (int)dstrect->y;
    verts->w = (int)dstrect->w;
    verts->h = (int)dstrect->h;

    return true;
}

static bool SW_QueueCopyEx(SDL_Renderer *renderer, SDL_RenderCommand *cmd, SDL_Texture *texture,
                          const SDL_FRect *srcrect, const SDL_FRect *dstrect,
                          const double angle, const SDL_FPoint *center, const SDL_FlipMode flip, float scale_x, float scale_y)
{
    CopyExData *verts = (CopyExData *)SDL_AllocateRenderVertices(renderer, sizeof(CopyExData), 0, &cmd->data.draw.first);

    if (!verts) {
        return false;
    }

    cmd->data.draw.count = 1;

    verts->srcrect.x = (int)srcrect->x;
    verts->srcrect.y = (int)srcrect->y;
    verts->srcrect.w = (int)srcrect->w;
    verts->srcrect.h = (int)srcrect->h;
    verts->dstrect.x = (int)dstrect->x;
    verts->dstrect.y = (int)dstrect->y;
    verts->dstrect.w = (int)dstrect->w;
    verts->dstrect.h = (int)dstrect->h;
    verts->angle = angle;
    SDL_copyp(&verts->center, center);
    verts->flip = flip;
    verts->scale_x = scale_x;
    verts->scale_y = scale_y;

    return true;
}

static bool Blit_to_Screen(SDL_Surface *src, SDL_Rect *srcrect, SDL_Surface *surface, SDL_Rect *dstrect,
                          float scale_x, float scale_y, SDL_ScaleMode scaleMode)
{
    bool result;
    // Renderer scaling, if needed
    if (scale_x != 1.0f || scale_y != 1.0f) {
        SDL_Rect r;
        r.x = (int)((float)dstrect->x * scale_x);
        r.y = (int)((float)dstrect->y * scale_y);
        r.w = (int)((float)dstrect->w * scale_x);
        r.h = (int)((float)dstrect->h * scale_y);
        result = SDL_BlitSurfaceScaled(src, srcrect, surface, &r, scaleMode);
    } else {
        result = SDL_BlitSurface(src, srcrect, surface, dstrect);
    }
    return result;
}

static bool SW_RenderCopyEx(SDL_Renderer *renderer, SDL_Surface *surface, SDL_Texture *texture,
                            const SDL_Rect *srcrect, const SDL_Rect *final_rect,
                            const double angle, const SDL_FPoint *center, const SDL_FlipMode flip, float scale_x, float scale_y, const SDL_ScaleMode scaleMode)
{
    SDL_Surface *src = TexSurface(texture);
    SDL_Rect tmp_rect;
    SDL_Surface *src_clone, *src_rotated, *src_scaled;
    SDL_Surface *mask = NULL, *mask_rotated = NULL;
    bool result = true;
    SDL_BlendMode blendmode;
    Uint8 alphaMod, rMod, gMod, bMod;
    int applyModulation = false;
    int blitRequired = false;
    int isOpaque = false;

    if (!SDL_SurfaceValid(surface)) {
        return false;
    }

    tmp_rect.x = 0;
    tmp_rect.y = 0;
    tmp_rect.w = final_rect->w;
    tmp_rect.h = final_rect->h;

    /* It is possible to encounter an RLE encoded surface here and locking it is
     * necessary because this code is going to access the pixel buffer directly.
     */
    if (SDL_MUSTLOCK(src)) {
        if (!SDL_LockSurface(src)) {
            return false;
        }
    }

    /* Clone the source surface but use its pixel buffer directly.
     * The original source surface must be treated as read-only.
     */
    src_clone = SDL_CreateSurfaceFrom(src->w, src->h, src->format, src->pixels, src->pitch);
    if (!src_clone) {
        if (SDL_MUSTLOCK(src)) {
            SDL_UnlockSurface(src);
        }
        return false;
    }

    SDL_GetSurfaceBlendMode(src, &blendmode);
    SDL_GetSurfaceAlphaMod(src, &alphaMod);
    SDL_GetSurfaceColorMod(src, &rMod, &gMod, &bMod);

    // SDLgfx_rotateSurface only accepts 32-bit surfaces with a 8888 layout. Everything else has to be converted.
    if (src->fmt->bits_per_pixel != 32 || SDL_PIXELLAYOUT(src->format) != SDL_PACKEDLAYOUT_8888 || !SDL_ISPIXELFORMAT_ALPHA(src->format)) {
        blitRequired = true;
    }

    // If scaling and cropping is necessary, it has to be taken care of before the rotation.
    if (!(srcrect->w == final_rect->w && srcrect->h == final_rect->h && srcrect->x == 0 && srcrect->y == 0)) {
        blitRequired = true;
    }

    // srcrect is not selecting the whole src surface, so cropping is needed
    if (!(srcrect->w == src->w && srcrect->h == src->h && srcrect->x == 0 && srcrect->y == 0)) {
        blitRequired = true;
    }

    // The color and alpha modulation has to be applied before the rotation when using the NONE, MOD or MUL blend modes.
    if ((blendmode == SDL_BLENDMODE_NONE || blendmode == SDL_BLENDMODE_MOD || blendmode == SDL_BLENDMODE_MUL) && (alphaMod & rMod & gMod & bMod) != 255) {
        applyModulation = true;
        SDL_SetSurfaceAlphaMod(src_clone, alphaMod);
        SDL_SetSurfaceColorMod(src_clone, rMod, gMod, bMod);
    }

    // Opaque surfaces are much easier to handle with the NONE blend mode.
    if (blendmode == SDL_BLENDMODE_NONE && !SDL_ISPIXELFORMAT_ALPHA(src->format) && alphaMod == 255) {
        isOpaque = true;
    }

    /* The NONE blend mode requires a mask for non-opaque surfaces. This mask will be used
     * to clear the pixels in the destination surface. The other steps are explained below.
     */
    if (blendmode == SDL_BLENDMODE_NONE && !isOpaque) {
        mask = SDL_CreateSurface(final_rect->w, final_rect->h, SDL_PIXELFORMAT_ARGB8888);
        if (!mask) {
            result = false;
        } else {
            SDL_SetSurfaceBlendMode(mask, SDL_BLENDMODE_MOD);
        }
    }

    /* Create a new surface should there be a format mismatch or if scaling, cropping,
     * or modulation is required. It's possible to use the source surface directly otherwise.
     */
    if (result && (blitRequired || applyModulation)) {
        SDL_Rect scale_rect = tmp_rect;
        src_scaled = SDL_CreateSurface(final_rect->w, final_rect->h, SDL_PIXELFORMAT_ARGB8888);
        if (!src_scaled) {
            result = false;
        } else {
            SDL_SetSurfaceBlendMode(src_clone, SDL_BLENDMODE_NONE);
            result = SDL_BlitSurfaceScaled(src_clone, srcrect, src_scaled, &scale_rect, scaleMode);
            SDL_DestroySurface(src_clone);
            src_clone = src_scaled;
            src_scaled = NULL;
        }
    }

    // SDLgfx_rotateSurface is going to make decisions depending on the blend mode.
    SDL_SetSurfaceBlendMode(src_clone, blendmode);

    if (result) {
        SDL_Rect rect_dest;
        double cangle, sangle;

        SDLgfx_rotozoomSurfaceSizeTrig(tmp_rect.w, tmp_rect.h, angle, center,
                                       &rect_dest, &cangle, &sangle);
        src_rotated = SDLgfx_rotateSurface(src_clone, angle,
                                           (scaleMode == SDL_SCALEMODE_NEAREST) ? 0 : 1, flip & SDL_FLIP_HORIZONTAL, flip & SDL_FLIP_VERTICAL,
                                           &rect_dest, cangle, sangle, center);
        if (!src_rotated) {
            result = false;
        }
        if (result && mask) {
            // The mask needed for the NONE blend mode gets rotated with the same parameters.
            mask_rotated = SDLgfx_rotateSurface(mask, angle,
                                                false, 0, 0,
                                                &rect_dest, cangle, sangle, center);
            if (!mask_rotated) {
                result = false;
            }
        }
        if (result) {

            tmp_rect.x = final_rect->x + rect_dest.x;
            tmp_rect.y = final_rect->y + rect_dest.y;
            tmp_rect.w = rect_dest.w;
            tmp_rect.h = rect_dest.h;

            /* The NONE blend mode needs some special care with non-opaque surfaces.
             * Other blend modes or opaque surfaces can be blitted directly.
             */
            if (blendmode != SDL_BLENDMODE_NONE || isOpaque) {
                if (applyModulation == false) {
                    // If the modulation wasn't already applied, make it happen now.
                    SDL_SetSurfaceAlphaMod(src_rotated, alphaMod);
                    SDL_SetSurfaceColorMod(src_rotated, rMod, gMod, bMod);
                }
                // Renderer scaling, if needed
                result = Blit_to_Screen(src_rotated, NULL, surface, &tmp_rect, scale_x, scale_y, scaleMode);
            } else {
                /* The NONE blend mode requires three steps to get the pixels onto the destination surface.
                 * First, the area where the rotated pixels will be blitted to get set to zero.
                 * This is accomplished by simply blitting a mask with the NONE blend mode.
                 * The colorkey set by the rotate function will discard the correct pixels.
                 */
                SDL_Rect mask_rect = tmp_rect;
                SDL_SetSurfaceBlendMode(mask_rotated, SDL_BLENDMODE_NONE);
                // Renderer scaling, if needed
                result = Blit_to_Screen(mask_rotated, NULL, surface, &mask_rect, scale_x, scale_y, scaleMode);
                if (result) {
                    /* The next step copies the alpha value. This is done with the BLEND blend mode and
                     * by modulating the source colors with 0. Since the destination is all zeros, this
                     * will effectively set the destination alpha to the source alpha.
                     */
                    SDL_SetSurfaceColorMod(src_rotated, 0, 0, 0);
                    mask_rect = tmp_rect;
                    // Renderer scaling, if needed
                    result = Blit_to_Screen(src_rotated, NULL, surface, &mask_rect, scale_x, scale_y, scaleMode);
                    if (result) {
                        /* The last step gets the color values in place. The ADD blend mode simply adds them to
                         * the destination (where the color values are all zero). However, because the ADD blend
                         * mode modulates the colors with the alpha channel, a surface without an alpha mask needs
                         * to be created. This makes all source pixels opaque and the colors get copied correctly.
                         */
                        SDL_Surface *src_rotated_rgb = SDL_CreateSurfaceFrom(src_rotated->w, src_rotated->h, src_rotated->format, src_rotated->pixels, src_rotated->pitch);
                        if (!src_rotated_rgb) {
                            result = false;
                        } else {
                            SDL_SetSurfaceBlendMode(src_rotated_rgb, SDL_BLENDMODE_ADD);
                            // Renderer scaling, if needed
                            result = Blit_to_Screen(src_rotated_rgb, NULL, surface, &tmp_rect, scale_x, scale_y, scaleMode);
                            SDL_DestroySurface(src_rotated_rgb);
                        }
                    }
                }
                SDL_DestroySurface(mask_rotated);
            }
            if (src_rotated) {
                SDL_DestroySurface(src_rotated);
            }
        }
    }

    if (SDL_MUSTLOCK(src)) {
        SDL_UnlockSurface(src);
    }
    if (mask) {
        SDL_DestroySurface(mask);
    }
    if (src_clone) {
        SDL_DestroySurface(src_clone);
    }
    return result;
}

typedef struct GeometryFillData
{
    SDL_Point dst;
    SDL_Color color;
} GeometryFillData;

typedef struct GeometryCopyData
{
    SDL_Point src;
    SDL_Point dst;
    SDL_Color color;
} GeometryCopyData;

static bool SW_QueueGeometry(SDL_Renderer *renderer, SDL_RenderCommand *cmd, SDL_Texture *texture,
                            const float *xy, int xy_stride, const SDL_FColor *color, int color_stride, const float *uv, int uv_stride,
                            int num_vertices, const void *indices, int num_indices, int size_indices,
                            float scale_x, float scale_y)
{
    int i;
    int count = indices ? num_indices : num_vertices;
    void *verts;
    size_t sz = texture ? sizeof(GeometryCopyData) : sizeof(GeometryFillData);
    const float color_scale = cmd->data.draw.color_scale;

    verts = SDL_AllocateRenderVertices(renderer, count * sz, 0, &cmd->data.draw.first);
    if (!verts) {
        return false;
    }

    cmd->data.draw.count = count;
    size_indices = indices ? size_indices : 0;

    if (texture) {
        GeometryCopyData *ptr = (GeometryCopyData *)verts;
        for (i = 0; i < count; i++) {
            int j;
            float *xy_;
            SDL_FColor col_;
            float *uv_;
            if (size_indices == 4) {
                j = ((const Uint32 *)indices)[i];
            } else if (size_indices == 2) {
                j = ((const Uint16 *)indices)[i];
            } else if (size_indices == 1) {
                j = ((const Uint8 *)indices)[i];
            } else {
                j = i;
            }

            xy_ = (float *)((char *)xy + j * xy_stride);
            col_ = *(SDL_FColor *)((char *)color + j * color_stride);

            uv_ = (float *)((char *)uv + j * uv_stride);

            ptr->src.x = (int)(uv_[0] * texture->w);
            ptr->src.y = (int)(uv_[1] * texture->h);

            ptr->dst.x = (int)(xy_[0] * scale_x);
            ptr->dst.y = (int)(xy_[1] * scale_y);
            trianglepoint_2_fixedpoint(&ptr->dst);

            ptr->color.r = (Uint8)SDL_roundf(SDL_clamp(col_.r * color_scale, 0.0f, 1.0f) * 255.0f);
            ptr->color.g = (Uint8)SDL_roundf(SDL_clamp(col_.g * color_scale, 0.0f, 1.0f) * 255.0f);
            ptr->color.b = (Uint8)SDL_roundf(SDL_clamp(col_.b * color_scale, 0.0f, 1.0f) * 255.0f);
            ptr->color.a = (Uint8)SDL_roundf(SDL_clamp(col_.a, 0.0f, 1.0f) * 255.0f);

            ptr++;
        }
    } else {
        GeometryFillData *ptr = (GeometryFillData *)verts;

        for (i = 0; i < count; i++) {
            int j;
            float *xy_;
            SDL_FColor col_;
            if (size_indices == 4) {
                j = ((const Uint32 *)indices)[i];
            } else if (size_indices == 2) {
                j = ((const Uint16 *)indices)[i];
            } else if (size_indices == 1) {
                j = ((const Uint8 *)indices)[i];
            } else {
                j = i;
            }

            xy_ = (float *)((char *)xy + j * xy_stride);
            col_ = *(SDL_FColor *)((char *)color + j * color_stride);

            ptr->dst.x = (int)(xy_[0] * scale_x);
            ptr->dst.y = (int)(xy_[1] * scale_y);
            trianglepoint_2_fixedpoint(&ptr->dst);

            ptr->color.r = (Uint8)SDL_roundf(SDL_clamp(col_.r * color_scale, 0.0f, 1.0f) * 255.0f);
            ptr->color.g = (Uint8)SDL_roundf(SDL_clamp(col_.g * color_scale, 0.0f, 1.0f) * 255.0f);
            ptr->color.b = (Uint8)SDL_roundf(SDL_clamp(col_.b * color_scale, 0.0f, 1.0f) * 255.0f);
            ptr->color.a = (Uint8)SDL_roundf(SDL_clamp(col_.a, 0.0f, 1.0f) * 255.0f);

            ptr++;
        }
    }
    return true;
}

static void PrepTextureForCopy(const SDL_RenderCommand *cmd, SW_DrawStateCache *drawstate)
{
    const Uint8 r = drawstate->color.r;
    const Uint8 g = drawstate->color.g;
    const Uint8 b = drawstate->color.b;
    const Uint8 a = drawstate->color.a;
    const SDL_BlendMode blend = cmd->data.draw.blend;
    SDL_Texture *texture = cmd->data.draw.texture;
    SDL_Surface *surface = TexSurface(texture);
    const bool colormod = ((r & g & b) != 0xFF);
    const bool alphamod = (a != 0xFF);
    const bool blending = ((blend == SDL_BLENDMODE_ADD) || (blend == SDL_BLENDMODE_MOD) || (blend == SDL_BLENDMODE_MUL));

    if (colormod || alphamod || blending) {
        SDL_SetSurfaceRLE(surface, 0);
    }

    // !!! FIXME: we can probably avoid some of these calls.
    SDL_SetSurfaceColorMod(surface, r, g, b);
    SDL_SetSurfaceAlphaMod(surface, a);
    SDL_SetSurfaceBlendMode(surface, blend);
}

static void SetDrawState(SDL_Surface *surface, SW_DrawStateCache *drawstate)
{
    if (drawstate->surface_cliprect_dirty) {
        const SDL_Rect *viewport = drawstate->viewport;
        const SDL_Rect *cliprect = drawstate->cliprect;
        SDL_assert_release(viewport != NULL); // the higher level should have forced a SDL_RENDERCMD_SETVIEWPORT

        if (cliprect && viewport) {
            SDL_Rect clip_rect;
            clip_rect.x = cliprect->x + viewport->x;
            clip_rect.y = cliprect->y + viewport->y;
            clip_rect.w = cliprect->w;
            clip_rect.h = cliprect->h;
            SDL_GetRectIntersection(viewport, &clip_rect, &clip_rect);
            SDL_SetSurfaceClipRect(surface, &clip_rect);
        } else {
            SDL_SetSurfaceClipRect(surface, drawstate->viewport);
        }
        drawstate->surface_cliprect_dirty = false;
    }
}

static void SW_InvalidateCachedState(SDL_Renderer *renderer)
{
    // SW_DrawStateCache only lives during SW_RunCommandQueue, so nothing to do here!
}

/* Before the CPU reads the target. */
static void CHUTNEY_CPUTarget(SDL_Renderer *renderer, SDL_Surface *surface)
{
    SW_RenderData *data = (SW_RenderData *)renderer->internal;
    MI_PHY phy;
    bool cached;

    if (data->target) {
        CHUTNEY_CPUTexture(data, data->target);
        return;
    }
    CHUTNEY_WaitOp(data, data->window_op, data->window_fence);
    if (data->window_engine_wrote) {
        if (renderer->window && CHUTNEY_GetFramebufferAddress(renderer->window, surface->pixels, &phy, &cached) && cached) {
            MI_SYS_FlushInvCache(surface->pixels, (MI_U32)surface->pitch * (MI_U32)surface->h);
        }
        data->window_engine_wrote = false;
    }
}

/* Before the CPU draws into the target, from tex if not NULL: the engine
   done with both, and a render target texture marked for flushing before
   the engine next reads it. */
static void CHUTNEY_CPUDraw(SDL_Renderer *renderer, SDL_Surface *surface, SDL_Texture *tex)
{
    SW_RenderData *data = (SW_RenderData *)renderer->internal;

    CHUTNEY_CPUTarget(renderer, surface);
    if (tex) {
        CHUTNEY_CPUTexture(data, (CHUTNEY_TextureData *)tex->internal);
    }
    if (data->target) {
        data->target->dirty = true;
    }
}

static bool SW_RunCommandQueue(SDL_Renderer *renderer, SDL_RenderCommand *cmd, void *vertices, size_t vertsize)
{
    SDL_Surface *surface = SW_ActivateRenderer(renderer);
    SW_DrawStateCache drawstate;

    if (!SDL_SurfaceValid(surface)) {
        return false;
    }

    drawstate.viewport = NULL;
    drawstate.cliprect = NULL;
    drawstate.surface_cliprect_dirty = true;
    drawstate.color.r = 0;
    drawstate.color.g = 0;
    drawstate.color.b = 0;
    drawstate.color.a = 0;

    while (cmd) {
        switch (cmd->command) {
        case SDL_RENDERCMD_SETDRAWCOLOR:
        {
            drawstate.color.r = (Uint8)SDL_roundf(SDL_clamp(cmd->data.color.color.r * cmd->data.color.color_scale, 0.0f, 1.0f) * 255.0f);
            drawstate.color.g = (Uint8)SDL_roundf(SDL_clamp(cmd->data.color.color.g * cmd->data.color.color_scale, 0.0f, 1.0f) * 255.0f);
            drawstate.color.b = (Uint8)SDL_roundf(SDL_clamp(cmd->data.color.color.b * cmd->data.color.color_scale, 0.0f, 1.0f) * 255.0f);
            drawstate.color.a = (Uint8)SDL_roundf(SDL_clamp(cmd->data.color.color.a, 0.0f, 1.0f) * 255.0f);
            break;
        }

        case SDL_RENDERCMD_SETVIEWPORT:
        {
            drawstate.viewport = &cmd->data.viewport.rect;
            drawstate.surface_cliprect_dirty = true;
            break;
        }

        case SDL_RENDERCMD_SETCLIPRECT:
        {
            drawstate.cliprect = cmd->data.cliprect.enabled ? &cmd->data.cliprect.rect : NULL;
            drawstate.surface_cliprect_dirty = true;
            break;
        }

        case SDL_RENDERCMD_CLEAR:
        {
            SDL_Color c;
            SDL_Rect all = { 0, 0, surface->w, surface->h };
            c.r = (Uint8)SDL_roundf(SDL_clamp(cmd->data.color.color.r * cmd->data.color.color_scale, 0.0f, 1.0f) * 255.0f);
            c.g = (Uint8)SDL_roundf(SDL_clamp(cmd->data.color.color.g * cmd->data.color.color_scale, 0.0f, 1.0f) * 255.0f);
            c.b = (Uint8)SDL_roundf(SDL_clamp(cmd->data.color.color.b * cmd->data.color.color_scale, 0.0f, 1.0f) * 255.0f);
            c.a = (Uint8)SDL_roundf(SDL_clamp(cmd->data.color.color.a, 0.0f, 1.0f) * 255.0f);
            if (!CHUTNEY_EngineFill(renderer, surface, &all, c)) {
                CHUTNEY_CPUDraw(renderer, surface, NULL);
                // By definition the clear ignores the clip rect
                SDL_SetSurfaceClipRect(surface, NULL);
                SDL_FillSurfaceRect(surface, NULL, SDL_MapSurfaceRGBA(surface, c.r, c.g, c.b, c.a));
            }
            drawstate.surface_cliprect_dirty = true;
            break;
        }

        case SDL_RENDERCMD_DRAW_POINTS:
        {
            const Uint8 r = drawstate.color.r;
            const Uint8 g = drawstate.color.g;
            const Uint8 b = drawstate.color.b;
            const Uint8 a = drawstate.color.a;
            const int count = (int)cmd->data.draw.count;
            SDL_Point *verts = (SDL_Point *)(((Uint8 *)vertices) + cmd->data.draw.first);
            const SDL_BlendMode blend = cmd->data.draw.blend;
            CHUTNEY_CPUDraw(renderer, surface, NULL);
            SetDrawState(surface, &drawstate);

            // Apply viewport
            if (drawstate.viewport && (drawstate.viewport->x || drawstate.viewport->y)) {
                int i;
                for (i = 0; i < count; i++) {
                    verts[i].x += drawstate.viewport->x;
                    verts[i].y += drawstate.viewport->y;
                }
            }

            if (blend == SDL_BLENDMODE_NONE) {
                SDL_DrawPoints(surface, verts, count, SDL_MapSurfaceRGBA(surface, r, g, b, a));
            } else {
                SDL_BlendPoints(surface, verts, count, blend, r, g, b, a);
            }
            break;
        }

        case SDL_RENDERCMD_DRAW_LINES:
        {
            const Uint8 r = drawstate.color.r;
            const Uint8 g = drawstate.color.g;
            const Uint8 b = drawstate.color.b;
            const Uint8 a = drawstate.color.a;
            const int count = (int)cmd->data.draw.count;
            SDL_Point *verts = (SDL_Point *)(((Uint8 *)vertices) + cmd->data.draw.first);
            const SDL_BlendMode blend = cmd->data.draw.blend;
            CHUTNEY_CPUDraw(renderer, surface, NULL);
            SetDrawState(surface, &drawstate);

            // Apply viewport
            if (drawstate.viewport && (drawstate.viewport->x || drawstate.viewport->y)) {
                int i;
                for (i = 0; i < count; i++) {
                    verts[i].x += drawstate.viewport->x;
                    verts[i].y += drawstate.viewport->y;
                }
            }

            if (blend == SDL_BLENDMODE_NONE) {
                SDL_DrawLines(surface, verts, count, SDL_MapSurfaceRGBA(surface, r, g, b, a));
            } else {
                SDL_BlendLines(surface, verts, count, blend, r, g, b, a);
            }
            break;
        }

        case SDL_RENDERCMD_FILL_RECTS:
        {
            const Uint8 r = drawstate.color.r;
            const Uint8 g = drawstate.color.g;
            const Uint8 b = drawstate.color.b;
            const Uint8 a = drawstate.color.a;
            const int count = (int)cmd->data.draw.count;
            SDL_Rect *verts = (SDL_Rect *)(((Uint8 *)vertices) + cmd->data.draw.first);
            const SDL_BlendMode blend = cmd->data.draw.blend;
            int i;
            SetDrawState(surface, &drawstate);

            // Apply viewport
            if (drawstate.viewport && (drawstate.viewport->x || drawstate.viewport->y)) {
                for (i = 0; i < count; i++) {
                    verts[i].x += drawstate.viewport->x;
                    verts[i].y += drawstate.viewport->y;
                }
            }

            if (blend == SDL_BLENDMODE_NONE) {
                for (i = 0; i < count; i++) {
                    SDL_Rect clipped;
                    if (!SDL_GetRectIntersection(&verts[i], &surface->clip_rect, &clipped)) {
                        continue;
                    }
                    if (!CHUTNEY_EngineFill(renderer, surface, &clipped, drawstate.color)) {
                        CHUTNEY_CPUDraw(renderer, surface, NULL);
                        SDL_FillSurfaceRect(surface, &clipped, SDL_MapSurfaceRGBA(surface, r, g, b, a));
                    }
                }
            } else {
                CHUTNEY_CPUDraw(renderer, surface, NULL);
                SDL_BlendFillRects(surface, verts, count, blend, r, g, b, a);
            }
            break;
        }

        case SDL_RENDERCMD_COPY:
        {
            SDL_Rect *verts = (SDL_Rect *)(((Uint8 *)vertices) + cmd->data.draw.first);
            const SDL_Rect *srcrect = verts;
            SDL_Rect *dstrect = verts + 1;
            SDL_Texture *texture = cmd->data.draw.texture;
            SDL_Surface *src = TexSurface(texture);

            SetDrawState(surface, &drawstate);

            // Apply viewport
            if (drawstate.viewport && (drawstate.viewport->x || drawstate.viewport->y)) {
                dstrect->x += drawstate.viewport->x;
                dstrect->y += drawstate.viewport->y;
            }

            if (CHUTNEY_EngineCopy(renderer, surface, cmd, &drawstate, srcrect, dstrect)) {
                break;
            }
            CHUTNEY_CPUDraw(renderer, surface, texture);
            PrepTextureForCopy(cmd, &drawstate);

            if (srcrect->w == dstrect->w && srcrect->h == dstrect->h) {
                SDL_BlitSurface(src, srcrect, surface, dstrect);
            } else {
                /* If scaling is ever done, permanently disable RLE (which doesn't support scaling)
                 * to avoid potentially frequent RLE encoding/decoding.
                 */
                SDL_SetSurfaceRLE(surface, 0);

                // Prevent to do scaling + clipping on viewport boundaries as it may lose proportion
                if (dstrect->x < 0 || dstrect->y < 0 || dstrect->x + dstrect->w > surface->w || dstrect->y + dstrect->h > surface->h) {
                    SDL_Surface *tmp = SDL_CreateSurface(dstrect->w, dstrect->h, src->format);
                    // Scale to an intermediate surface, then blit
                    if (tmp) {
                        SDL_Rect r;
                        SDL_BlendMode blendmode;
                        Uint8 alphaMod, rMod, gMod, bMod;

                        SDL_GetSurfaceBlendMode(src, &blendmode);
                        SDL_GetSurfaceAlphaMod(src, &alphaMod);
                        SDL_GetSurfaceColorMod(src, &rMod, &gMod, &bMod);

                        r.x = 0;
                        r.y = 0;
                        r.w = dstrect->w;
                        r.h = dstrect->h;

                        SDL_SetSurfaceBlendMode(src, SDL_BLENDMODE_NONE);
                        SDL_SetSurfaceColorMod(src, 255, 255, 255);
                        SDL_SetSurfaceAlphaMod(src, 255);

                        SDL_BlitSurfaceScaled(src, srcrect, tmp, &r, cmd->data.draw.texture_scale_mode);

                        SDL_SetSurfaceColorMod(tmp, rMod, gMod, bMod);
                        SDL_SetSurfaceAlphaMod(tmp, alphaMod);
                        SDL_SetSurfaceBlendMode(tmp, blendmode);

                        SDL_BlitSurface(tmp, NULL, surface, dstrect);
                        SDL_DestroySurface(tmp);
                        // No need to set back r/g/b/a/blendmode to 'src' since it's done in PrepTextureForCopy()
                    }
                } else {
                    SDL_BlitSurfaceScaled(src, srcrect, surface, dstrect, cmd->data.draw.texture_scale_mode);
                }
            }
            break;
        }

        case SDL_RENDERCMD_COPY_EX:
        {
            CopyExData *copydata = (CopyExData *)(((Uint8 *)vertices) + cmd->data.draw.first);
            SetDrawState(surface, &drawstate);

            // Apply viewport
            if (drawstate.viewport && (drawstate.viewport->x || drawstate.viewport->y)) {
                copydata->dstrect.x += drawstate.viewport->x;
                copydata->dstrect.y += drawstate.viewport->y;
            }

            if (CHUTNEY_EngineCopyEx(renderer, surface, cmd, &drawstate, copydata)) {
                break;
            }
            CHUTNEY_CPUDraw(renderer, surface, cmd->data.draw.texture);
            PrepTextureForCopy(cmd, &drawstate);

            SW_RenderCopyEx(renderer, surface, cmd->data.draw.texture, &copydata->srcrect,
                            &copydata->dstrect, copydata->angle, &copydata->center, copydata->flip,
                            copydata->scale_x, copydata->scale_y, cmd->data.draw.texture_scale_mode);
            break;
        }

        case SDL_RENDERCMD_GEOMETRY:
        {
            int i;
            SDL_Rect *verts = (SDL_Rect *)(((Uint8 *)vertices) + cmd->data.draw.first);
            const int count = (int)cmd->data.draw.count;
            SDL_Texture *texture = cmd->data.draw.texture;
            const SDL_BlendMode blend = cmd->data.draw.blend;

            CHUTNEY_CPUDraw(renderer, surface, texture);
            SetDrawState(surface, &drawstate);

            if (texture) {
                SDL_Surface *src = TexSurface(texture);

                GeometryCopyData *ptr = (GeometryCopyData *)verts;

                PrepTextureForCopy(cmd, &drawstate);

                // Apply viewport
                if (drawstate.viewport && (drawstate.viewport->x || drawstate.viewport->y)) {
                    SDL_Point vp;
                    vp.x = drawstate.viewport->x;
                    vp.y = drawstate.viewport->y;
                    trianglepoint_2_fixedpoint(&vp);
                    for (i = 0; i < count; i++) {
                        ptr[i].dst.x += vp.x;
                        ptr[i].dst.y += vp.y;
                    }
                }

                for (i = 0; i < count; i += 3, ptr += 3) {
                    SDL_SW_BlitTriangle(
                        src,
                        &(ptr[0].src), &(ptr[1].src), &(ptr[2].src),
                        surface,
                        &(ptr[0].dst), &(ptr[1].dst), &(ptr[2].dst),
                        ptr[0].color, ptr[1].color, ptr[2].color,
                        cmd->data.draw.texture_address_mode);
                }
            } else {
                GeometryFillData *ptr = (GeometryFillData *)verts;

                // Apply viewport
                if (drawstate.viewport && (drawstate.viewport->x || drawstate.viewport->y)) {
                    SDL_Point vp;
                    vp.x = drawstate.viewport->x;
                    vp.y = drawstate.viewport->y;
                    trianglepoint_2_fixedpoint(&vp);
                    for (i = 0; i < count; i++) {
                        ptr[i].dst.x += vp.x;
                        ptr[i].dst.y += vp.y;
                    }
                }

                for (i = 0; i < count; i += 3, ptr += 3) {
                    SDL_SW_FillTriangle(surface, &(ptr[0].dst), &(ptr[1].dst), &(ptr[2].dst), blend, ptr[0].color, ptr[1].color, ptr[2].color);
                }
            }
            break;
        }

        case SDL_RENDERCMD_NO_OP:
            break;
        }

        cmd = cmd->next;
    }

    return true;
}

static SDL_Surface *SW_RenderReadPixels(SDL_Renderer *renderer, const SDL_Rect *rect)
{
    SDL_Surface *surface = SW_ActivateRenderer(renderer);
    void *pixels;

    if (!SDL_SurfaceValid(surface)) {
        return NULL;
    }

    /* NOTE: The rect is already adjusted according to the viewport by
     * SDL_RenderReadPixels.
     */

    if (rect->x < 0 || rect->x + rect->w > surface->w ||
        rect->y < 0 || rect->y + rect->h > surface->h) {
        SDL_SetError("Tried to read outside of surface bounds");
        return NULL;
    }

    CHUTNEY_CPUTarget(renderer, surface);
    pixels = (void *)((Uint8 *)surface->pixels +
                      rect->y * surface->pitch +
                      rect->x * surface->fmt->bytes_per_pixel);

    return SDL_DuplicatePixels(rect->w, rect->h, surface->format, SDL_COLORSPACE_SRGB, pixels, surface->pitch);
}

/* A page goes up once the engine is done with it, and the CPU moves on to
   the next one, which the engine finished with before it was last shown.
   A window surface of another size is the source of the video driver's own
   blit, which the app draws into again as soon as it returns. */
static bool SW_RenderPresent(SDL_Renderer *renderer)
{
    SW_RenderData *data = (SW_RenderData *)renderer->internal;
    SDL_Window *window = renderer->window;
    MI_PHY phy;
    bool cached;

    if (!window) {
        return false;
    }
    if (data->window && CHUTNEY_GetFramebufferAddress(window, data->window->pixels, &phy, &cached) && !cached) {
        if (data->window_op > data->done) {
            CHUTNEY_SetPresentFence(window, data->window_fence);
        }
    } else {
        CHUTNEY_Sync(data);
    }
    data->window_op = 0;
    data->window_engine_wrote = false;
    return SDL_UpdateWindowSurface(window);
}

static void SW_DestroyTexture(SDL_Renderer *renderer, SDL_Texture *texture)
{
    CHUTNEY_TextureData *tex = (CHUTNEY_TextureData *)texture->internal;

    if (!tex) {
        return;
    }
    CHUTNEY_WaitOp((SW_RenderData *)renderer->internal, tex->op, tex->fence);
    if (tex->phy) {
        void *vir = tex->surface->pixels;
        SDL_DestroySurface(tex->surface);   /* SDL_CreateSurfaceFrom: the pixels stay ours */
        MI_SYS_Munmap(vir, tex->size);
        MI_SYS_MMA_Free(tex->phy);
    } else {
        SDL_DestroySurface(tex->surface);
    }
    SDL_free(tex);
    texture->internal = NULL;
}

static void SW_DestroyRenderer(SDL_Renderer *renderer)
{
    SDL_Window *window = renderer->window;
    SW_RenderData *data = (SW_RenderData *)renderer->internal;

    CHUTNEY_Sync(data);
    if (window) {
        SDL_DestroyWindowSurface(window);
    }
    SDL_free(data);
}

static void SW_SelectBestFormats(SDL_Renderer *renderer, SDL_PixelFormat format)
{
    // Prefer the format used by the framebuffer by default.
    SDL_AddSupportedTextureFormat(renderer, format);

    switch (format) {
    case SDL_PIXELFORMAT_XRGB4444:
        SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_ARGB4444);
        break;
    case SDL_PIXELFORMAT_XBGR4444:
        SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_ABGR4444);
        break;
    case SDL_PIXELFORMAT_ARGB4444:
        SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_XRGB4444);
        break;
    case SDL_PIXELFORMAT_ABGR4444:
        SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_XBGR4444);
        break;

    case SDL_PIXELFORMAT_XRGB1555:
        SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_ARGB1555);
        break;
    case SDL_PIXELFORMAT_XBGR1555:
        SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_ABGR1555);
        break;
    case SDL_PIXELFORMAT_ARGB1555:
        SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_XRGB1555);
        break;
    case SDL_PIXELFORMAT_ABGR1555:
        SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_XBGR1555);
        break;

    case SDL_PIXELFORMAT_XRGB8888:
        SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_ARGB8888);
        break;
    case SDL_PIXELFORMAT_RGBX8888:
        SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_RGBA8888);
        break;
    case SDL_PIXELFORMAT_XBGR8888:
        SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_ABGR8888);
        break;
    case SDL_PIXELFORMAT_BGRX8888:
        SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_BGRA8888);
        break;
    case SDL_PIXELFORMAT_ARGB8888:
        SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_XRGB8888);
        break;
    case SDL_PIXELFORMAT_RGBA8888:
        SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_RGBX8888);
        break;
    case SDL_PIXELFORMAT_ABGR8888:
        SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_XBGR8888);
        break;
    case SDL_PIXELFORMAT_BGRA8888:
        SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_BGRX8888);
        break;
    default:
        break;
    }

    /* Ensure that we always have a SDL_PACKEDLAYOUT_8888 format. Having a matching component order increases the
     * chances of getting a fast path for blitting.
     */
    if (SDL_ISPIXELFORMAT_PACKED(format)) {
        if (SDL_PIXELLAYOUT(format) != SDL_PACKEDLAYOUT_8888) {
            switch (SDL_PIXELORDER(format)) {
            case SDL_PACKEDORDER_BGRX:
            case SDL_PACKEDORDER_BGRA:
                SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_BGRX8888);
                SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_BGRA8888);
                break;
            case SDL_PACKEDORDER_RGBX:
            case SDL_PACKEDORDER_RGBA:
                SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_RGBX8888);
                SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_RGBA8888);
                break;
            case SDL_PACKEDORDER_XBGR:
            case SDL_PACKEDORDER_ABGR:
                SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_XBGR8888);
                SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_ABGR8888);
                break;
            case SDL_PACKEDORDER_XRGB:
            case SDL_PACKEDORDER_ARGB:
            default:
                SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_XRGB8888);
                SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_ARGB8888);
                break;
            }
        }
    } else {
        SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_XRGB8888);
        SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_ARGB8888);
    }
}

static bool CHUTNEY_CreateRendererForSurface(SDL_Renderer *renderer, SDL_Surface *surface, SDL_PropertiesID create_props)
{
    SW_RenderData *data;

    if (!SDL_SurfaceValid(surface)) {
        return SDL_InvalidParamError("surface");
    }

    /* SDL's software paths: lines as lines, rect-shaped geometry as copies,
       vsync forwarded to the window */
    renderer->software = true;

    data = (SW_RenderData *)SDL_calloc(1, sizeof(*data));
    if (!data) {
        return false;
    }
    data->surface = surface;
    data->window = surface;

    renderer->WindowEvent = SW_WindowEvent;
    renderer->GetOutputSize = SW_GetOutputSize;
    renderer->CreateTexture = SW_CreateTexture;
    renderer->UpdateTexture = SW_UpdateTexture;
    renderer->LockTexture = SW_LockTexture;
    renderer->UnlockTexture = SW_UnlockTexture;
    renderer->SetRenderTarget = SW_SetRenderTarget;
    renderer->QueueSetViewport = SW_QueueNoOp;
    renderer->QueueSetDrawColor = SW_QueueNoOp;
    renderer->QueueDrawPoints = SW_QueueDrawPoints;
    renderer->QueueDrawLines = SW_QueueDrawPoints; // lines and points queue vertices the same way.
    renderer->QueueFillRects = SW_QueueFillRects;
    renderer->QueueCopy = SW_QueueCopy;
    renderer->QueueCopyEx = SW_QueueCopyEx;
    renderer->QueueGeometry = SW_QueueGeometry;
    renderer->InvalidateCachedState = SW_InvalidateCachedState;
    renderer->RunCommandQueue = SW_RunCommandQueue;
    renderer->RenderReadPixels = SW_RenderReadPixels;
    renderer->RenderPresent = SW_RenderPresent;
    renderer->DestroyTexture = SW_DestroyTexture;
    renderer->DestroyRenderer = SW_DestroyRenderer;
    renderer->internal = data;
    SW_InvalidateCachedState(renderer);

    renderer->name = CHUTNEY_RENDERER_NAME;

    SW_SelectBestFormats(renderer, surface->format);
    /* the engine converts these as it copies; SDL would otherwise convert
       every update to an 8888 texture on the CPU */
    SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_RGB565);
    SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_XRGB1555);
    SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_ARGB1555);
    SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_XRGB4444);
    SDL_AddSupportedTextureFormat(renderer, SDL_PIXELFORMAT_ARGB4444);

    SDL_SetupRendererColorspace(renderer, create_props);

    if (renderer->output_colorspace != SDL_COLORSPACE_SRGB) {
        return SDL_SetError("Unsupported output colorspace");
    }

    return true;
}

static bool CHUTNEY_CreateRenderer(SDL_Renderer *renderer, SDL_Window *window, SDL_PropertiesID create_props)
{
    const char *driver = SDL_GetCurrentVideoDriver();

    if (!driver || SDL_strcmp(driver, CHUTNEY_DRIVER_NAME) != 0) {
        return SDL_SetError("The chutney renderer needs the chutney video driver");
    }

    // Set the vsync hint based on our flags, if it's not already set
    const char *hint = SDL_GetHint(SDL_HINT_RENDER_VSYNC);
    const bool no_hint_set = (!hint || !*hint);

    if (no_hint_set) {
        if (SDL_GetBooleanProperty(create_props, SDL_PROP_RENDERER_CREATE_PRESENT_VSYNC_NUMBER, 0)) {
            SDL_SetHint(SDL_HINT_RENDER_VSYNC, "1");
        } else {
            SDL_SetHint(SDL_HINT_RENDER_VSYNC, "0");
        }
    }

    SDL_Surface *surface = SDL_GetWindowSurface(window);

    // Reset the vsync hint if we set it above
    if (no_hint_set) {
        SDL_SetHint(SDL_HINT_RENDER_VSYNC, "");
    }

    if (!SDL_SurfaceValid(surface)) {
        return false;
    }

    return CHUTNEY_CreateRendererForSurface(renderer, surface, create_props);
}

SDL_RenderDriver CHUTNEY_RenderDriver = {
    CHUTNEY_CreateRenderer, CHUTNEY_RENDERER_NAME
};

#endif // SDL_VIDEO_DRIVER_CHUTNEY && SDL_VIDEO_RENDER_SW
