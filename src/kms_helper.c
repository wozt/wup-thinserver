#define _GNU_SOURCE
#include "kms_wire.h"
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm_fourcc.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <pthread.h>
/* Privileged KMS capture helper: spawned by wup-thinserver with inherited
 * socket/fd pair; exports the scanout framebuffer as DMA-BUFs.
 *
 * The DRM modeset ioctls (GETCRTC/GETFB2) block 16-28 ms while Xorg
 * page-flips at vblank, which used to stall the capture thread on every
 * frame. This helper therefore polls the CRTC on its own thread and
 * serves frame requests from a cache: replies are immediate, and PRIME
 * fds are only re-exported when the scanned framebuffer actually
 * changes. The capture thread never touches a blocking DRM ioctl. */

struct fb_cache {
    pthread_mutex_t mu;
    int valid;
    struct timespec stamp;
    /* kms_reply payload fields */
    uint32_t id, width, height, format, flags, x, y, sw, sh;
    uint32_t pitch[4], offset[4];
    uint64_t modifier;
    int count;
    int fds[4];           /* owned copies; dup'd per reply */
    uint32_t crtc;
    int poll_started;
};

static struct fb_cache g_cache = { .fds = {-1,-1,-1,-1} };
static int g_card = -1;
static volatile int g_stop = 0;

static double now_s(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

/* Export prime fds for every GEM handle of fb into out[]; returns plane
 * count or 0 on failure. Handles are closed locally (export duplicates
 * the reference into the dma-buf fd). */
static int export_planes(int card, drmModeFB2 *fb, int out[4]) {
    for (int i = 0; i < 4; i++) out[i] = -1;
    int count = 0;
    for (int i = 0; i < 4; i++) {
        if (!fb->handles[i]) continue;
        if (drmPrimeHandleToFD(card, fb->handles[i], DRM_CLOEXEC | DRM_RDWR,
                               &out[i])) {
            for (int j = 0; j < 4; j++) if (out[j] >= 0) close(out[j]);
            return 0;
        }
        count++;
    }
    for (int i = 0; i < 4; i++) if (fb->handles[i]) {
        int dup = 0;
        for (int j = 0; j < i; j++)
            if (fb->handles[j] == fb->handles[i]) dup = 1;
        if (!dup) {
            struct drm_gem_close g = {0};
            g.handle = fb->handles[i];
            drmIoctl(card, DRM_IOCTL_GEM_CLOSE, &g);
        }
    }
    return count;
}

static void cache_clear_fds(void) {
    for (int i = 0; i < 4; i++) if (g_cache.fds[i] >= 0) {
        close(g_cache.fds[i]); g_cache.fds[i] = -1;
    }
}

/* One poll iteration: learn the current CRTC state; when the scanned
 * framebuffer id changes, re-export its planes. Runs on the poll thread —
 * blocking ioctls here never stall the capture thread. */
static void poll_once(void) {
    drmModeCrtc *c = drmModeGetCrtc(g_card, g_cache.crtc);
    if (!c || !c->mode_valid || !c->buffer_id) {
        if (c) drmModeFreeCrtc(c);
        return;
    }
    uint32_t fb_id = c->buffer_id;
    /* crtc geometry is cheap to refresh every poll */
    pthread_mutex_lock(&g_cache.mu);
    g_cache.x = c->x; g_cache.y = c->y;
    g_cache.sw = c->width; g_cache.sh = c->height;
    int same = g_cache.valid && g_cache.id == fb_id;
    pthread_mutex_unlock(&g_cache.mu);
    if (c) drmModeFreeCrtc(c);
    if (same) {
        pthread_mutex_lock(&g_cache.mu);
        clock_gettime(CLOCK_MONOTONIC, &g_cache.stamp);
        pthread_mutex_unlock(&g_cache.mu);
        return;
    }
    drmModeFB2 *fb = drmModeGetFB2(g_card, fb_id);
    if (!fb) return;
    if (fb->pixel_format != DRM_FORMAT_XRGB8888 &&
        fb->pixel_format != DRM_FORMAT_ARGB8888) {
        drmModeFreeFB2(fb); return;
    }
    int fds[4];
    int count = export_planes(g_card, fb, fds);
    if (!count) { drmModeFreeFB2(fb); return; }
    pthread_mutex_lock(&g_cache.mu);
    cache_clear_fds();
    for (int i = 0; i < 4; i++) g_cache.fds[i] = fds[i];
    g_cache.id = fb->fb_id; g_cache.width = fb->width;
    g_cache.height = fb->height; g_cache.format = fb->pixel_format;
    g_cache.flags = fb->flags; g_cache.modifier = fb->modifier;
    memcpy(g_cache.pitch, fb->pitches, sizeof g_cache.pitch);
    memcpy(g_cache.offset, fb->offsets, sizeof g_cache.offset);
    g_cache.count = count;
    clock_gettime(CLOCK_MONOTONIC, &g_cache.stamp);
    g_cache.valid = 1;
    pthread_mutex_unlock(&g_cache.mu);
    drmModeFreeFB2(fb);
}

static void *poll_thread(void *arg) {
    (void)arg;
    struct timespec pause = {0, 4 * 1000 * 1000};   /* ~250 Hz attempt rate */
    while (!g_stop) {
        poll_once();
        nanosleep(&pause, NULL);
    }
    return NULL;
}

static void ensure_poller(void) {
    if (g_cache.poll_started) return;
    /* Populate the cache synchronously once: the first client request
     * must not be answered with an empty cache while the poll thread is
     * still inside its first (blocking) modeset ioctl. */
    poll_once();
    g_cache.poll_started = 1;
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &attr, poll_thread, NULL) == 0)
        fprintf(stderr, "[kms-helper] poll thread started (crtc %u)\n",
                g_cache.crtc);
    pthread_attr_destroy(&attr);
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--version")) {
        puts(KMS_HELPER_VERSION);
        return 0;
    }
    if (argc != 1) return 1;
    const int sock = 3, card = 4;
    int type = 0; socklen_t len = sizeof type;
    if (getuid() == 0 || getsockopt(sock, SOL_SOCKET, SO_TYPE, &type, &len) ||
        type != SOCK_SEQPACKET || drmGetNodeTypeFromFd(card) != DRM_NODE_PRIMARY)
        return 1;
    struct ucred peer; len = sizeof peer;
    if (getsockopt(sock, SOL_SOCKET, SO_PEERCRED, &peer, &len) ||
        peer.uid != getuid()) return 1;
    pthread_mutex_init(&g_cache.mu, NULL);
    g_card = card;
    for (;;) {
        struct kms_request q;
        ssize_t n = recv(sock, &q, sizeof q, MSG_TRUNC);
        if (n == 0) return 0;
        if (n != (ssize_t)sizeof q || q.magic != KMS_WIRE_MAGIC) return 1;
        if (!g_cache.crtc) g_cache.crtc = q.crtc;
        ensure_poller();

        struct kms_reply r = { .magic = KMS_WIRE_MAGIC };
        int send_fds[4] = {-1,-1,-1,-1};
        pthread_mutex_lock(&g_cache.mu);
        /* Serve only fresh data: a stalled poll (e.g. modeset lock held
         * for seconds) must not freeze the stream on a dead frame. */
        double age = now_s() - (g_cache.stamp.tv_sec +
                                g_cache.stamp.tv_nsec / 1e9);
        if (g_cache.valid && age < 2.0) {
            r.id = g_cache.id; r.width = g_cache.width;
            r.height = g_cache.height; r.format = g_cache.format;
            r.flags = g_cache.flags; r.modifier = g_cache.modifier;
            r.x = g_cache.x; r.y = g_cache.y;
            r.sw = g_cache.sw; r.sh = g_cache.sh;
            memcpy(r.pitch, g_cache.pitch, sizeof r.pitch);
            memcpy(r.offset, g_cache.offset, sizeof r.offset);
            r.count = g_cache.count;
            for (int i = 0; i < r.count; i++)
                send_fds[i] = dup(g_cache.fds[i]);
        }
        pthread_mutex_unlock(&g_cache.mu);

        union { struct cmsghdr align; char bytes[CMSG_SPACE(4 * sizeof(int))]; } control = {0};
        struct iovec iov = { &r, sizeof r };
        struct msghdr msg = {0};
        msg.msg_iov = &iov; msg.msg_iovlen = 1;
        if (r.count) {
            msg.msg_control = control.bytes;
            msg.msg_controllen = CMSG_SPACE(r.count * sizeof(int));
            struct cmsghdr *h = CMSG_FIRSTHDR(&msg);
            h->cmsg_level = SOL_SOCKET; h->cmsg_type = SCM_RIGHTS;
            h->cmsg_len = CMSG_LEN(r.count * sizeof(int));
            memcpy(CMSG_DATA(h), send_fds, r.count * sizeof(int));
        }
        n = sendmsg(sock, &msg, MSG_NOSIGNAL);
        for (int i = 0; i < 4; i++) if (send_fds[i] >= 0) close(send_fds[i]);
        if (n != (ssize_t)sizeof r) return 1;
    }
}
