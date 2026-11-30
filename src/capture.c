#define _GNU_SOURCE
#include "capture.h"
#include "x11util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <stdint.h>
#include <limits.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <xcb/shm.h>
#include <xcb/xproto.h>
#include <X11/Xutil.h>
#include <X11/Xlib-xcb.h>
#include <X11/extensions/Xfixes.h>

/* Stream resolution in pixels, set from settings at capture_start (and by
   the server for capture-less modes). Defaults to the GamePad-native size. */
int wup_stream_w = 854;
int wup_stream_h = 480;

/* WUP_V912_CAPTURE_OPTIMIZATION: monotonic stages, per successful grab. */
static double capture_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* ---------- aspect geometry ---------- */

static void aspect_geom(int sw, int sh, int aspect,
                        int *tw, int *th, int *ox, int *oy) {
    *ox = *oy = 0;
    if (aspect == ASPECT_STRETCH) {
        *tw = wup_stream_w; *th = wup_stream_h;
        return;
    }
    double sx = (double)wup_stream_w / sw, sy = (double)wup_stream_h / sh;
    if (aspect == ASPECT_LETTERBOX) {
        double k = sx < sy ? sx : sy;
        *tw = (int)(sw * k); *th = (int)(sh * k);
        if (*tw > wup_stream_w) *tw = wup_stream_w;
        if (*th > wup_stream_h) *th = wup_stream_h;
        *ox = (wup_stream_w - *tw) / 2; *oy = (wup_stream_h - *th) / 2;
    } else {
        double k = sx > sy ? sx : sy;
        *tw = (int)(sw * k + 0.5); *th = (int)(sh * k + 0.5);
        if (*tw < wup_stream_w) *tw = wup_stream_w;
        if (*th < wup_stream_h) *th = wup_stream_h;
    }
}

/* ---------- shm image setup (XCB MIT-SHM, same path as ffmpeg x11grab) ---------- */

static void shm_cleanup(capture_t *c) {
    if (c->use_shm) {
        xcb_shm_detach(c->xcb, c->shmseg);
        xcb_flush(c->xcb);
    }
    if (c->shmaddr && c->shmaddr != (void *)-1) shmdt(c->shmaddr);
    if (c->shmid >= 0) shmctl(c->shmid, IPC_RMID, NULL);
    c->shmaddr = NULL; c->shmid = -1; c->use_shm = 0; c->shmseg = 0;
}

/* WUP_STRICT_CAPTURE_BACKEND: never silently change capture method. */
static int setup_image(capture_t *c) {
    int w = c->src_w, h = c->src_h;
    const char *reason = "invalid capture geometry";
    if (w <= 0 || h <= 0 || w > UINT16_MAX || h > UINT16_MAX ||
        c->cap_x < INT16_MIN || c->cap_x > INT16_MAX ||
        c->cap_y < INT16_MIN || c->cap_y > INT16_MAX ||
        (size_t)w > (SIZE_MAX - 4096) / 4 / (size_t)h) goto error;
    c->use_shm = 0;
    c->shmaddr = NULL; c->shmid = -1; c->shmseg = 0;
    c->xcb = XGetXCBConnection(c->dpy);
    reason = "XCB connection unavailable";
    if (!c->xcb || xcb_connection_has_error(c->xcb)) goto error;
    if (c->capture_backend == 1) {
        fprintf(stderr, "[capture] XCB GetImage selected (no fallback)\n");
        return 0;
    }
    reason = "invalid backend selection";
    if (c->capture_backend != 0) goto error;
    const xcb_query_extension_reply_t *ext =
        xcb_get_extension_data(c->xcb, &xcb_shm_id);
    reason = "MIT-SHM extension unavailable";
    if (!ext || !ext->present) goto error;
    size_t need = (size_t)w * h * 4 + 4096;
    c->shmid = shmget(IPC_PRIVATE, need, IPC_CREAT | 0600);
    reason = "shmget failed";
    if (c->shmid < 0) goto error;
    c->shmaddr = shmat(c->shmid, NULL, 0);
    reason = "shmat failed";
    if (c->shmaddr == (void *)-1) goto error;
    c->shmseg = xcb_generate_id(c->xcb);
    xcb_void_cookie_t ck = xcb_shm_attach_checked(c->xcb, c->shmseg, c->shmid, 0);
    xcb_generic_error_t *err = xcb_request_check(c->xcb, ck);
    if (err) {
        fprintf(stderr, "[capture] MIT-SHM attach X11 error %u\n", (unsigned)err->error_code);
        free(err);
        reason = "MIT-SHM attach rejected";
        goto error;
    }
    reason = "XCB connection lost during MIT-SHM attach";
    if (xcb_connection_has_error(c->xcb)) goto error;
    c->shm_size = need;
    c->use_shm = 1;
    fprintf(stderr, "[capture] XCB MIT-SHM attached successfully (no fallback)\n");
    return 0;
error:
    fprintf(stderr, "[capture] backend %d failed: %s (no fallback)\n",
            c->capture_backend, reason);
    shm_cleanup(c);
    return -1;
}

static void teardown_image(capture_t *c) {
    shm_cleanup(c);
}

static int setup_scaler(capture_t *c) {
    if (c->sws) { sws_freeContext(c->sws); c->sws = NULL; }
    free(c->tmp); c->tmp = NULL;
    int tw, th, ox, oy;
    aspect_geom(c->src_w, c->src_h, c->aspect, &tw, &th, &ox, &oy);
    c->tmp_w = tw; c->tmp_h = th;
    c->out_x = ox; c->out_y = oy; c->out_w = tw; c->out_h = th;
    c->sws = sws_getContext(c->src_w, c->src_h, AV_PIX_FMT_BGR0,
                            tw, th, AV_PIX_FMT_BGR0,
                            SWS_FAST_BILINEAR, NULL, NULL, NULL);
    if (!c->sws) return -1;
    /* The normal path scales directly into the final 854x480 BGRA frame.
     * An intermediate image is needed ONLY for center crop. */
    if (c->aspect != ASPECT_CROP) return 0;
    if (tw <= 0 || th <= 0 || (size_t)tw > SIZE_MAX / 4 / (size_t)th)
        return -1;
    c->tmp = malloc((size_t)tw * (size_t)th * 4);
    return c->tmp ? 0 : -1;
}

/* The streamed cursor hides after 10 s without pointer activity so idle
   desktops stay clean; any motion or button change brings it back. */
#define CURSOR_IDLE_S 10.0
#define CURSOR_POLL_S 0.2
static int cursor_idle(capture_t *c) {
    double now = capture_seconds();
    if (now - c->cursor_poll_s >= CURSOR_POLL_S) {
        c->cursor_poll_s = now;
        Window root, child;
        int rx, ry, wx, wy;
        unsigned mask;
        if (XQueryPointer(c->dpy, DefaultRootWindow(c->dpy), &root, &child,
                          &rx, &ry, &wx, &wy, &mask) &&
            (rx != c->cursor_rx || ry != c->cursor_ry || mask != c->cursor_rmask)) {
            c->cursor_rx = rx; c->cursor_ry = ry; c->cursor_rmask = mask;
            c->cursor_active_s = now;
        }
    }
    return now - c->cursor_active_s > CURSOR_IDLE_S;
}

/* X11 GetImage and MIT-SHM return drawable pixels only: the X server cursor
 * is a separate sprite. Composite XFixes' premultiplied ARGB cursor after
 * scaling so its position, hotspot and size follow the streamed geometry. */
static void composite_cursor(capture_t *c, unsigned char *out) {
    if (!c->cursor_visible || !c->cursor_available || !out || cursor_idle(c))
        return;
    XFixesCursorImage *ci = XFixesGetCursorImage(c->dpy);
    if (!ci || !ci->pixels || !ci->width || !ci->height) {
        if (ci) XFree(ci);
        return;
    }

    int origin_x = c->is_window ? c->last_x : c->cap_x;
    int origin_y = c->is_window ? c->last_y : c->cap_y;
    int cursor_x = ci->x - ci->xhot - origin_x;
    int cursor_y = ci->y - ci->yhot - origin_y;
    int base_x = c->out_x, base_y = c->out_y;
    if (c->aspect == ASPECT_CROP) {
        base_x -= (c->tmp_w - wup_stream_w) / 2;
        base_y -= (c->tmp_h - wup_stream_h) / 2;
    }

    int x0 = base_x + (int)((long long)cursor_x * c->tmp_w / c->src_w);
    int y0 = base_y + (int)((long long)cursor_y * c->tmp_h / c->src_h);
    int x1 = base_x + (int)(((long long)(cursor_x + (int)ci->width) * c->tmp_w +
                              c->src_w - 1) / c->src_w);
    int y1 = base_y + (int)(((long long)(cursor_y + (int)ci->height) * c->tmp_h +
                              c->src_h - 1) / c->src_h);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > wup_stream_w) x1 = wup_stream_w;
    if (y1 > wup_stream_h) y1 = wup_stream_h;

    for (int y = y0; y < y1; y++) {
        int sy = (int)((long long)(y - base_y) * c->src_h / c->tmp_h) - cursor_y;
        if (sy < 0 || sy >= (int)ci->height) continue;
        for (int x = x0; x < x1; x++) {
            int sx = (int)((long long)(x - base_x) * c->src_w / c->tmp_w) - cursor_x;
            if (sx < 0 || sx >= (int)ci->width) continue;
            uint32_t pixel = (uint32_t)ci->pixels[(size_t)sy * ci->width + sx];
            unsigned int alpha = pixel >> 24;
            if (!alpha) continue;
            unsigned char *dst = out + ((size_t)y * wup_stream_w + x) * 4;
            for (int channel = 0; channel < 3; channel++) {
                unsigned int cursor = (pixel >> (channel * 8)) & 0xff;
                unsigned int mixed = cursor + (dst[channel] * (255 - alpha) + 127) / 255;
                dst[channel] = (unsigned char)(mixed > 255 ? 255 : mixed);
            }
        }
    }
    XFree(ci);
}

/* ---------- public ---------- */

int capture_start(capture_t *c, const settings_t *s) {
    memset(c, 0, sizeof *c);
    wup_stream_w = s->stream_w > 0 ? s->stream_w : 854;
    wup_stream_h = s->stream_h > 0 ? s->stream_h : 480;
    c->aspect = s->aspect;
    c->capture_backend = s->capture_backend;
    c->cursor_visible = s->cursor_visible;
    c->shmid = -1;
    c->dpy = XOpenDisplay(NULL);
    if (!c->dpy) return -1;
    int xfixes_event = 0, xfixes_error = 0;
    c->cursor_available = XFixesQueryExtension(c->dpy, &xfixes_event, &xfixes_error);
    if (c->cursor_visible && !c->cursor_available)
        fprintf(stderr, "[capture] XFixes unavailable; cursor will not be visible\n");
    c->cursor_rx = -1;
    c->cursor_poll_s = c->cursor_active_s = capture_seconds();
    Window root = DefaultRootWindow(c->dpy);

    if (s->source_type == SRC_SCREEN) {
        screen_t *sc = find_screen(s->source.output);
        if (!sc) goto fail;
        c->drawable = root;
        c->cap_x = sc->x; c->cap_y = sc->y;
        c->src_w = sc->w; c->src_h = sc->h;
    } else if (s->source_type == SRC_REGION) {
        if (s->source.w <= 0 || s->source.h <= 0) goto fail;
        c->drawable = root;
        c->cap_x = s->source.x; c->cap_y = s->source.y;
        c->src_w = s->source.w; c->src_h = s->source.h;
    } else {
        if (!s->source.window_id) goto fail;
        c->drawable = s->source.window_id;
        c->is_window = 1;
        c->win_id = s->source.window_id;
        int x, y, w, h;
        if (!get_window_geom(c->dpy, c->win_id, &x, &y, &w, &h)) goto fail;
        c->cap_x = 0; c->cap_y = 0;
        c->src_w = w; c->src_h = h;
        c->last_w = w; c->last_h = h; c->last_x = x; c->last_y = y;
    }

    if (c->capture_backend >= 2) {
        if (c->is_window) {
            fprintf(stderr, "[capture] KMS requires a screen or visible region (no fallback)\n");
            goto fail;
        }
        screen_t screens[32];
        int n = list_screens(screens, 32), found = -1;
        for (int i = 0; i < n && i < 32; i++) {
            if (c->cap_x >= screens[i].x && c->cap_y >= screens[i].y &&
                (long)c->cap_x + c->src_w <= (long)screens[i].x + screens[i].w &&
                (long)c->cap_y + c->src_h <= (long)screens[i].y + screens[i].h) {
                if (s->source_type == SRC_SCREEN && strcmp(screens[i].name, s->source.output) && s->source.output[0]) continue;
                found = i; break;
            }
        }
        if (found < 0) goto fail;
        screen_t *sc = &screens[found];
        c->kms = wup_kms_open(sc->name, sc->w, sc->h, sc->x, sc->y,
                             c->cap_x-sc->x, c->cap_y-sc->y,
                             c->src_w, c->src_h, c->capture_backend == 3);
        if (!c->kms || (c->capture_backend == 2 && setup_scaler(c) != 0)) goto fail;
        if (c->capture_backend == 3 && c->cursor_visible)
            fprintf(stderr, "[capture] KMS EGL has no BGRA cursor composition stage\n");
        return 0;
    }
    if (setup_image(c) != 0 || setup_scaler(c) != 0) goto fail;
    return 0;

fail:
    capture_stop(c);
    return -1;
}

int capture_grab(capture_t *c, unsigned char *out) {
    const uint8_t *src_data;
    int src_stride;
    xcb_get_image_reply_t *xcb_img = NULL;
    double x11_beg = capture_seconds();

    if (c->capture_backend == 3) {
        int tw, th, ox, oy;
        aspect_geom(c->src_w, c->src_h, c->aspect, &tw, &th, &ox, &oy);
        if (c->aspect == ASPECT_CROP) { ox = -(tw-wup_stream_w)/2; oy = -(th-wup_stream_h)/2; }
        int ret = wup_kms_egl(c->kms, out, ox, oy, tw, th);
        c->last_x11_ms = (capture_seconds()-x11_beg)*1000.0;
        c->last_scale_ms = 0;
        return ret;
    } else if (c->capture_backend == 2) {
        if (wup_kms_cpu(c->kms, &src_data, &src_stride) != 0) return -1;
    } else if (c->capture_backend == 0) {
        if (!c->use_shm) return -1;
        /* XCB MIT-SHM get_image: pixels land directly in our shm segment */
        xcb_shm_get_image_cookie_t ck = xcb_shm_get_image(
            c->xcb, c->drawable, c->cap_x, c->cap_y,
            c->src_w, c->src_h, (uint32_t)~0u,
            XCB_IMAGE_FORMAT_Z_PIXMAP, c->shmseg, 0);
        xcb_generic_error_t *gerr = NULL;
        xcb_shm_get_image_reply_t *rep = xcb_shm_get_image_reply(c->xcb, ck, &gerr);
        if (gerr || !rep) {
            fprintf(stderr, "[capture] MIT-SHM get_image failed (X11 error %u)\n",
                    gerr ? (unsigned)gerr->error_code : 0u);
            free(gerr); free(rep);
            return -1;
        }
        free(rep);
        src_data = (const uint8_t *)c->shmaddr;
        src_stride = c->src_w * 4;
    } else if (c->capture_backend == 1) {
        /* Core X11 request; the reply owns the pixel storage until scaling ends. */
        if (c->cap_x < INT16_MIN || c->cap_x > INT16_MAX ||
            c->cap_y < INT16_MIN || c->cap_y > INT16_MAX ||
            c->src_w <= 0 || c->src_w > UINT16_MAX ||
            c->src_h <= 0 || c->src_h > UINT16_MAX) return -1;
        const xcb_setup_t *setup = xcb_get_setup(c->xcb);
        if (!setup || setup->image_byte_order != XCB_IMAGE_ORDER_LSB_FIRST)
            return -1;
        xcb_get_image_cookie_t ck = xcb_get_image(
            c->xcb, XCB_IMAGE_FORMAT_Z_PIXMAP, c->drawable,
            c->cap_x, c->cap_y, c->src_w, c->src_h, UINT32_MAX);
        xcb_generic_error_t *err = NULL;
        xcb_img = xcb_get_image_reply(c->xcb, ck, &err);
        if (err || !xcb_img) {
            fprintf(stderr, "[capture] XCB GetImage failed (X11 error %u)\n",
                    err ? (unsigned)err->error_code : 0u);
            free(err); free(xcb_img); return -1;
        }
        /* Existing scaler expects little-endian BGR0, four bytes per pixel. */
        int format_ok = 0;
        for (xcb_format_iterator_t it = xcb_setup_pixmap_formats_iterator(setup);
             it.rem; xcb_format_next(&it)) {
            if (it.data->depth == xcb_img->depth &&
                it.data->bits_per_pixel == 32 && it.data->scanline_pad == 32 &&
                (xcb_img->depth == 24 || xcb_img->depth == 32)) {
                format_ok = 1; break;
            }
        }
        size_t need = (size_t)c->src_w * c->src_h * 4;
        if (!format_ok || need > INT_MAX ||
            xcb_get_image_data_length(xcb_img) != (int)need) {
            free(xcb_img); return -1;
        }
        src_data = xcb_get_image_data(xcb_img);
        src_stride = c->src_w * 4;
    } else {
        return -1;
    }

    c->last_x11_ms = (capture_seconds() - x11_beg) * 1000.0;
    double scale_beg = capture_seconds();
    uint8_t *src_planes[4] = { (uint8_t *)src_data, NULL, NULL, NULL };
    int src_strides[4] = { src_stride, 0, 0, 0 };
    /* sws_scale supports destination row pitch; direct output avoids
     * copying every 854x480 row from an intermediate image. */
    if (c->aspect == ASPECT_LETTERBOX)
        memset(out, 0, (size_t)wup_stream_w * wup_stream_h * 4);
    uint8_t *dst = c->aspect == ASPECT_CROP ? c->tmp :
                   out + ((size_t)c->out_y * wup_stream_w + c->out_x) * 4;
    uint8_t *dst_planes[4] = { dst, NULL, NULL, NULL };
    int dst_strides[4] = { (c->aspect == ASPECT_CROP ? c->tmp_w : wup_stream_w) * 4, 0, 0, 0 };
    int scaled = sws_scale(c->sws, (const uint8_t *const *)src_planes, src_strides,
                           0, c->src_h, dst_planes, dst_strides);
    free(xcb_img);
    if (c->capture_backend == 2) wup_kms_release(c->kms);
    if (scaled != c->tmp_h) return -1;
    if (c->aspect == ASPECT_CROP) {
        int sx = (c->tmp_w - wup_stream_w) / 2, sy = (c->tmp_h - wup_stream_h) / 2;
        for (int y = 0; y < wup_stream_h; y++)
            memcpy(out + (size_t)y * wup_stream_w * 4,
                   c->tmp + ((size_t)(sy + y) * c->tmp_w + sx) * 4,
                   (size_t)wup_stream_w * 4);
    }
    composite_cursor(c, out);
    c->last_scale_ms = (capture_seconds() - scale_beg) * 1000.0;
    return 0;
}

int capture_follow(capture_t *c, const settings_t *s) {
    (void)s;
    if (!c->is_window || !c->win_id || !c->dpy) return 0;
    int x, y, w, h;
    if (!get_window_geom(c->dpy, c->win_id, &x, &y, &w, &h)) return -1;
    c->last_x = x; c->last_y = y;
    if (w != c->last_w || h != c->last_h) {
        c->last_w = w; c->last_h = h;
        c->src_w = w; c->src_h = h;
        teardown_image(c);
        if (setup_image(c) != 0 || setup_scaler(c) != 0) return -1;
        return 1;
    }
    return 0;
}

void capture_stop(capture_t *c) {
    wup_kms_close(c->kms); c->kms = NULL;
    if (c->sws) { sws_freeContext(c->sws); c->sws = NULL; }
    free(c->tmp); c->tmp = NULL;
    if (c->dpy) {
        teardown_image(c);
        XCloseDisplay(c->dpy);
        c->dpy = NULL;
    }
}

/* root-window rect of what is currently streamed (for touch->mouse mapping) */
void capture_target_rect(const capture_t *c, int *x, int *y, int *w, int *h) {
    if (c->is_window) {
        *x = c->last_x; *y = c->last_y; *w = c->last_w; *h = c->last_h;
    } else {
        *x = c->cap_x; *y = c->cap_y; *w = c->src_w; *h = c->src_h;
    }
}
