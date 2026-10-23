/* fbtest: exercise the SDL3 chutney (KMS) driver on the unit.
 * The white square top-left and the red bar at the bottom make orientation
 * unambiguous. */
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    int seconds = argc > 1 ? atoi(argv[1]) : 10;
    if (!SDL_Init(SDL_INIT_VIDEO)) { fprintf(stderr, "SDL_Init: %s\n", SDL_GetError()); return 1; }
    printf("video driver: %s\n", SDL_GetCurrentVideoDriver());
    SDL_Window *w = SDL_CreateWindow("fbtest", 640, 480, 0);
    if (!w) { fprintf(stderr, "CreateWindow: %s\n", SDL_GetError()); return 1; }
    { int ww, wh, pw, ph; SDL_GetWindowSize(w, &ww, &wh); SDL_GetWindowSizeInPixels(w, &pw, &ph);
      const SDL_DisplayMode *dm = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
      printf("window %dx%d pixels %dx%d desktop %dx%d scale %.2f\n", ww, wh, pw, ph, dm ? dm->w : 0, dm ? dm->h : 0,
             SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay())); }
    if (argc > 2 && argv[2][0] == 'r') {   /* renderer path, as sdl2-compat uses */
        SDL_Renderer *r = SDL_CreateRenderer(w, "software");
        if (!r) { fprintf(stderr, "CreateRenderer: %s\n", SDL_GetError()); return 1; }
        int ow, oh; SDL_GetRenderOutputSize(r, &ow, &oh); printf("renderer %s output %dx%d\n", SDL_GetRendererName(r), ow, oh);
        Uint64 t0 = SDL_GetTicks(); int frames = 0;
        while (SDL_GetTicks() - t0 < (Uint64)seconds * 1000) {
            SDL_Event e; while (SDL_PollEvent(&e)) if (e.type == SDL_EVENT_KEY_DOWN) printf("key scancode=%d\n", e.key.scancode);
            SDL_SetRenderDrawColor(r, 0, 0, 128, 255); SDL_RenderClear(r);
            SDL_FRect sq = { 10, 10, 80, 80 }; SDL_SetRenderDrawColor(r, 255, 255, 255, 255); SDL_RenderFillRect(r, &sq);
            SDL_FRect br = { 560, 400, 70, 70 }; SDL_SetRenderDrawColor(r, 0, 255, 0, 255); SDL_RenderFillRect(r, &br);
            SDL_FRect bar = { 0, 456, 640, 24 }; SDL_SetRenderDrawColor(r, 255, 0, 0, 255); SDL_RenderFillRect(r, &bar);
            SDL_RenderPresent(r); frames++;
        }
        printf("renderer: %d frames in %llu ms\n", frames, (unsigned long long)(SDL_GetTicks() - t0));
        SDL_DestroyRenderer(r); SDL_DestroyWindow(w); SDL_Quit(); return 0;
    }
    SDL_Surface *s = SDL_GetWindowSurface(w);
    if (!s) { fprintf(stderr, "GetWindowSurface: %s\n", SDL_GetError()); return 1; }
    printf("surface %dx%d pitch %d format %s\n", s->w, s->h, s->pitch, SDL_GetPixelFormatName(s->format));
    Uint64 t0 = SDL_GetTicks(); int frames = 0, quit = 0;
    while (!quit && SDL_GetTicks() - t0 < (Uint64)seconds * 1000) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) {
                printf("key %s scancode=%d (%s) keycode=%d\n", e.type == SDL_EVENT_KEY_DOWN ? "down" : "up",
                       e.key.scancode, SDL_GetScancodeName(e.key.scancode), (int)e.key.key);
                if (e.type == SDL_EVENT_KEY_DOWN && SDL_GetTicks() - t0 > 3000) quit = 1;
            } else if (e.type == SDL_EVENT_QUIT) quit = 1;
        }
        Uint32 *p = s->pixels; int shift = frames * 2;
        for (int y = 0; y < s->h; y++)
            for (int x = 0; x < s->w; x++)
                p[y * (s->pitch / 4) + x] = ((x + shift) & 0xff) << 16 | (y & 0xff) << 8 | 0x40;
        SDL_Rect sq = { 10, 10, 80, 80 }; SDL_FillSurfaceRect(s, &sq, 0xffffffff);
        SDL_Rect bar = { 0, s->h - 24, s->w, 24 }; SDL_FillSurfaceRect(s, &bar, 0xffff0000);
        SDL_UpdateWindowSurface(w);
        frames++;
    }
    printf("%d frames in %llu ms (%.1f fps)\n", frames, (unsigned long long)(SDL_GetTicks() - t0),
           frames * 1000.0 / (double)(SDL_GetTicks() - t0));
    SDL_DestroyWindow(w); SDL_Quit();
    return 0;
}
