/* The fb (GOP) layer sits on top with alpha blending off, so it is blanked
 * for the run and restored on exit.
 *
 * disptest [rgb565|yuyv|nv12|argb8888] [src_w src_h] [x y w h] [seconds] [L]
 * L also binds/sizes/enables video layer 0 (the firmware leaves it 0x0). */
#include <fcntl.h>
#include <linux/fb.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <mi_sys.h>
#include <mi_disp.h>

static volatile int stop;
static void on_sig(int s) { (void)s; stop = 1; }

static double now(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void show_proc(const char *path, const char *key) {
    char line[256]; FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) if (strstr(line, key)) fputs(line, stdout);
    fclose(f);
}

static void pattern(int x, int y, int w, int h, int n, int *r, int *g, int *b) {
    static const int bars[8][3] = { {255,255,255}, {255,255,0}, {0,255,255}, {0,255,0},
                                    {255,0,255}, {255,0,0}, {0,0,255}, {0,0,0} };
    int bx = (n * 2) % (w - 16);   /* moving square: tearing check */
    if (y >= h / 2 && y < h / 2 + 16 && x >= bx && x < bx + 16) { *r = *g = *b = 255; return; }
    if (y < h / 2) {               /* top: colour bars */
        const int *c = bars[x * 8 / w]; *r = c[0]; *g = c[1]; *b = c[2]; return;
    }
    int v;
    if (x < w / 3)          v = ((x + y) & 1) ? 255 : 0;      /* 1px checker */
    else if (x < 2 * w / 3) v = (x & 1) ? 255 : 0;            /* 1px columns */
    else                    v = (x - 2 * w / 3) * 255 / (w / 3); /* ramp */
    *r = *g = *b = v;
}

static void fill(MI_SYS_FrameData_t *fd, MI_SYS_PixelFormat_e fmt, int w, int h, int n) {
    int r, g, b;
    for (int y = 0; y < h; y++) {
        unsigned char *row = (unsigned char *)fd->pVirAddr[0] + y * fd->u32Stride[0];
        for (int x = 0; x < w; x++) {
            pattern(x, y, w, h, n, &r, &g, &b);
            int Y = (66 * r + 129 * g + 25 * b + 128) / 256 + 16;
            int U = (-38 * r - 74 * g + 112 * b + 128) / 256 + 128;
            int V = (112 * r - 94 * g - 18 * b + 128) / 256 + 128;
            switch (fmt) {
            case E_MI_SYS_PIXEL_FRAME_RGB565:
                ((unsigned short *)row)[x] = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3); break;
            case E_MI_SYS_PIXEL_FRAME_ARGB8888:
                ((unsigned int *)row)[x] = 0xff000000u | (r << 16) | (g << 8) | b; break;
            case E_MI_SYS_PIXEL_FRAME_YUV422_YUYV:
                row[x * 2] = Y; row[x * 2 + 1] = (x & 1) ? V : U; break;
            default: /* NV12 */
                row[x] = Y;
                if (!(y & 1) && !(x & 1)) {
                    unsigned char *uv = (unsigned char *)fd->pVirAddr[1] + (y / 2) * fd->u32Stride[1];
                    uv[x] = U; uv[x + 1] = V;
                }
            }
        }
    }
}

int main(int argc, char **argv) {
    const char *fs = argc > 1 ? argv[1] : "rgb565";
    MI_SYS_PixelFormat_e fmt =
        !strcmp(fs, "yuyv") ? E_MI_SYS_PIXEL_FRAME_YUV422_YUYV :
        !strcmp(fs, "nv12") ? E_MI_SYS_PIXEL_FRAME_YUV_SEMIPLANAR_420 :
        !strcmp(fs, "argb8888") ? E_MI_SYS_PIXEL_FRAME_ARGB8888 : E_MI_SYS_PIXEL_FRAME_RGB565;
    int sw = argc > 3 ? atoi(argv[2]) : 240, sh = argc > 3 ? atoi(argv[3]) : 160;
    MI_DISP_InputPortAttr_t want = { { 0, 27, 640, 426 }, sw, sh };
    if (argc > 7) { want.stDispWin.u16X = atoi(argv[4]); want.stDispWin.u16Y = atoi(argv[5]);
                    want.stDispWin.u16Width = atoi(argv[6]); want.stDispWin.u16Height = atoi(argv[7]); }
    int secs = argc > 8 ? atoi(argv[8]) : 10;
    int setup_layer = argc > 9 && argv[9][0] == 'L';

    signal(SIGINT, on_sig); signal(SIGTERM, on_sig);
    printf("format %s, src %dx%d -> win %d,%d %dx%d for %ds\n", fs, sw, sh, want.stDispWin.u16X,
           want.stDispWin.u16Y, want.stDispWin.u16Width, want.stDispWin.u16Height, secs);

    MI_S32 e;
    if ((e = MI_SYS_Init())) { printf("MI_SYS_Init %#x\n", e); return 1; }

    MI_DISP_VideoLayerAttr_t la; memset(&la, 0, sizeof la);
    e = MI_DISP_GetVideoLayerAttr(0, &la);
    printf("layer0 %#x: win %d,%d %dx%d size %ux%u fmt %d\n", e, la.stVidLayerDispWin.u16X,
           la.stVidLayerDispWin.u16Y, la.stVidLayerDispWin.u16Width, la.stVidLayerDispWin.u16Height,
           la.stVidLayerSize.u16Width, la.stVidLayerSize.u16Height, la.ePixFormat);
    if (setup_layer) {
        MI_DISP_VideoLayerAttr_t nl = { { 0, 0, 640, 480 }, { 640, 480 }, E_MI_SYS_PIXEL_FRAME_YUV_MST_420 };
        printf("bind %#x ", MI_DISP_BindVideoLayer(0, 0));
        printf("setattr %#x ", MI_DISP_SetVideoLayerAttr(0, &nl));
        printf("enable %#x\n", MI_DISP_EnableVideoLayer(0));
    }

    MI_DISP_InputPortAttr_t saved; memset(&saved, 0, sizeof saved);
    e = MI_DISP_GetInputPortAttr(0, 0, &saved);
    printf("port0 %#x: src %dx%d win %d,%d %dx%d\n", e, saved.u16SrcWidth, saved.u16SrcHeight,
           saved.stDispWin.u16X, saved.stDispWin.u16Y, saved.stDispWin.u16Width, saved.stDispWin.u16Height);
    printf("disable %#x ", MI_DISP_DisableInputPort(0, 0));
    printf("setattr %#x ", MI_DISP_SetInputPortAttr(0, 0, &want));
    printf("enable %#x ", MI_DISP_EnableInputPort(0, 0));
    printf("freerun %#x\n", MI_DISP_SetInputPortSyncMode(0, 0, E_MI_DISP_SYNC_MODE_FREE_RUN));

    int fb = open("/dev/fb0", O_RDWR);
    printf("fb blank %d\n", fb >= 0 ? ioctl(fb, FBIOBLANK, FB_BLANK_NORMAL) : -1);
    show_proc("/proc/mi_modules/fb/mi_fb0", "Visible State");

    MI_SYS_ChnPort_t port = { E_MI_MODULE_ID_DISP, 0, 0, 0 };
    MI_SYS_BufConf_t conf; memset(&conf, 0, sizeof conf);
    conf.eBufType = E_MI_SYS_BUFDATA_FRAME;
    conf.u32Flags = MI_SYS_MAP_VA;
    conf.stFrameCfg.u16Width = sw; conf.stFrameCfg.u16Height = sh;
    conf.stFrameCfg.eFormat = fmt;
    conf.stFrameCfg.eFrameScanMode = E_MI_SYS_FRAME_SCAN_MODE_PROGRESSIVE;

    int frames = 0, fails = 0; double t_get = 0, t_fill = 0, t_put = 0, t0 = now();
    while (!stop && now() - t0 < secs) {
        MI_SYS_BufInfo_t bi; MI_SYS_BUF_HANDLE h; memset(&bi, 0, sizeof bi);
        double a = now();
        e = MI_SYS_ChnInputPortGetBuf(&port, &conf, &bi, &h, 100);
        double b = now();
        if (e) { if (fails++ < 5) printf("GetBuf %#x\n", e); usleep(16000); continue; }
        if (!frames) printf("buf fmt %d %dx%d stride %u/%u size %u phy %#llx va %p\n",
            bi.stFrameData.ePixelFormat, bi.stFrameData.u16Width, bi.stFrameData.u16Height,
            bi.stFrameData.u32Stride[0], bi.stFrameData.u32Stride[1], bi.stFrameData.u32BufSize,
            (unsigned long long)bi.stFrameData.phyAddr[0], bi.stFrameData.pVirAddr[0]);
        fill(&bi.stFrameData, fmt, sw, sh, frames);
        MI_SYS_FlushInvCache(bi.stFrameData.pVirAddr[0], bi.stFrameData.u32BufSize);
        double c = now();
        e = MI_SYS_ChnInputPortPutBuf(h, &bi, FALSE);
        double d = now();
        if (e && fails++ < 5) printf("PutBuf %#x\n", e);
        t_get += b - a; t_fill += c - b; t_put += d - c; frames++;
        double next = t0 + frames / 60.0 - now();
        if (next > 0) usleep(next * 1e6);
    }
    double el = now() - t0;
    printf("%d frames in %.2fs (%.1f fps), %d errors; per frame get %.3fms fill %.3fms put %.3fms\n",
           frames, el, frames / el, fails, t_get * 1e3 / (frames ? frames : 1),
           t_fill * 1e3 / (frames ? frames : 1), t_put * 1e3 / (frames ? frames : 1));
    show_proc("/proc/mi_modules/mi_disp/mi_disp0", "         0         1 ");

    MI_DISP_ClearInputPortBuffer(0, 0, TRUE);
    MI_DISP_DisableInputPort(0, 0);
    MI_DISP_SetInputPortAttr(0, 0, &saved);
    MI_DISP_EnableInputPort(0, 0);
    if (fb >= 0) { ioctl(fb, FBIOBLANK, FB_BLANK_UNBLANK); close(fb); }
    show_proc("/proc/mi_modules/fb/mi_fb0", "Visible State");
    MI_SYS_Exit();
    return 0;
}
