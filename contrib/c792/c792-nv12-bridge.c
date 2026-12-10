/* SPDX-License-Identifier: AGPL-3.0-only */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <linux/videodev2.h>
#include <libyuv/convert.h>
#include <libyuv/scale.h>

enum {
    WIDTH = 1920, HEIGHT = 1080, FPS = 30, BUFFER_COUNT = 4,
    LUMA_SIZE = WIDTH * HEIGHT, FRAME_SIZE = LUMA_SIZE * 3 / 2,
    FRAME_NS = 1000000000 / FPS,
    PROBE_NS = 250000000, STALE_NS = 500000000,
};

static const uint8_t no_signal_glyphs[][7] = {
    {17,25,21,19,17,17,17}, {14,17,17,17,17,17,14}, {0,0,0,0,0,0,0},
    {15,16,16,14,1,1,30}, {31,4,4,4,4,4,31}, {14,17,16,23,17,17,15},
    {17,25,21,19,17,17,17}, {14,17,17,31,17,17,17}, {16,16,16,16,16,16,31},
};

struct buffer {
    void *data;
    size_t size;
};

struct capture {
    int fd;
    struct buffer buffers[BUFFER_COUNT];
    unsigned count;
    unsigned width, height, stride;
    struct v4l2_bt_timings timing;
    uint64_t last_frame;
};

static int ioctl_retry(int fd, unsigned long request, void *arg)
{
    int result;
    do {
        result = ioctl(fd, request, arg);
    } while (result < 0 && errno == EINTR);
    return result;
}

static uint64_t now_ns(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (uint64_t)time.tv_sec * 1000000000 + time.tv_nsec;
}

static void wait_until(uint64_t deadline)
{
    struct timespec time = {
        .tv_sec = deadline / 1000000000,
        .tv_nsec = deadline % 1000000000,
    };
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &time, NULL) == EINTR) {}
}

static void make_placeholder(uint8_t *frame)
{
    enum { SCALE = 10, GLYPHS = sizeof(no_signal_glyphs) / sizeof(*no_signal_glyphs) };
    const int left = (WIDTH - (GLYPHS * 6 - 1) * SCALE) / 2;
    const int top = (HEIGHT - 7 * SCALE) / 2;

    memset(frame, 24, LUMA_SIZE);
    memset(frame + LUMA_SIZE, 128, FRAME_SIZE - LUMA_SIZE);
    for (int glyph = 0; glyph < GLYPHS; glyph++) {
        for (int row = 0; row < 7; row++) {
            for (int col = 0; col < 5; col++) {
                if (!(no_signal_glyphs[glyph][row] & (1 << (4 - col)))) continue;
                for (int y = 0; y < SCALE; y++) {
                    const int x = left + (glyph * 6 + col) * SCALE;
                    memset(frame + (top + row * SCALE + y) * WIDTH + x, 200, SCALE);
                }
            }
        }
    }
}

static int init_output(const char *path)
{
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;

    struct v4l2_format format = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT };
    format.fmt.pix = (struct v4l2_pix_format){
        .width = WIDTH, .height = HEIGHT, .pixelformat = V4L2_PIX_FMT_NV12,
        .field = V4L2_FIELD_NONE, .bytesperline = WIDTH, .sizeimage = FRAME_SIZE,
        .colorspace = V4L2_COLORSPACE_SMPTE170M,
        .ycbcr_enc = V4L2_YCBCR_ENC_601,
        .quantization = V4L2_QUANTIZATION_LIM_RANGE,
    };
    struct v4l2_streamparm rate = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT };
    rate.parm.output.timeperframe = (struct v4l2_fract){ 1, FPS };
    if (ioctl_retry(fd, VIDIOC_S_FMT, &format) == 0 &&
        format.fmt.pix.width == WIDTH && format.fmt.pix.height == HEIGHT &&
        format.fmt.pix.pixelformat == V4L2_PIX_FMT_NV12 &&
        format.fmt.pix.bytesperline == WIDTH && format.fmt.pix.sizeimage == FRAME_SIZE &&
        ioctl_retry(fd, VIDIOC_S_PARM, &rate) == 0) return fd;

    close(fd);
    return -1;
}

static void close_capture(struct capture *capture)
{
    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (capture->fd >= 0) ioctl_retry(capture->fd, VIDIOC_STREAMOFF, &type);
    for (unsigned index = 0; index < capture->count; index++) {
        struct buffer *buffer = &capture->buffers[index];
        munmap(buffer->data, buffer->size);
    }
    if (capture->fd >= 0) close(capture->fd);
    *capture = (struct capture){ .fd = -1 };
}

static int query_timings(int fd, struct v4l2_dv_timings *timings)
{
    return ioctl_retry(fd, VIDIOC_QUERY_DV_TIMINGS, timings) == 0 &&
        timings->type == V4L2_DV_BT_656_1120 && timings->bt.width && timings->bt.height;
}

static int same_mode(const struct v4l2_bt_timings *a, const struct v4l2_bt_timings *b)
{
    return a->width == b->width && a->height == b->height &&
        a->interlaced == b->interlaced && a->pixelclock == b->pixelclock &&
        a->polarities == b->polarities && a->hfrontporch == b->hfrontporch &&
        a->hsync == b->hsync && a->hbackporch == b->hbackporch &&
        a->vfrontporch == b->vfrontporch && a->vsync == b->vsync &&
        a->vbackporch == b->vbackporch;
}

static int start_capture(struct capture *capture, const char *path)
{
    capture->fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (capture->fd < 0) return -1;
    struct v4l2_dv_timings detected = {0};
    if (!query_timings(capture->fd, &detected)) return -1;
    const unsigned w = detected.bt.width, h = detected.bt.height;
    if (w < 2 || h < 2 || w > WIDTH || h > HEIGHT || ((w | h) & 1) ||
        detected.bt.interlaced) return -1;

    struct v4l2_dv_timings current = {0};
    if ((ioctl_retry(capture->fd, VIDIOC_G_DV_TIMINGS, &current) < 0 ||
         current.type != detected.type || !same_mode(&current.bt, &detected.bt)) &&
        ioctl_retry(capture->fd, VIDIOC_S_DV_TIMINGS, &detected) < 0) return -1;

    struct v4l2_format format = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE };
    format.fmt.pix.width = w;
    format.fmt.pix.height = h;
    format.fmt.pix.pixelformat = V4L2_PIX_FMT_UYVY;
    format.fmt.pix.field = V4L2_FIELD_NONE;
    if (ioctl_retry(capture->fd, VIDIOC_S_FMT, &format) < 0 ||
        format.fmt.pix.width != w || format.fmt.pix.height != h ||
        format.fmt.pix.pixelformat != V4L2_PIX_FMT_UYVY ||
        format.fmt.pix.bytesperline < w * 2 ||
        format.fmt.pix.bytesperline > WIDTH * 4) return -1;

    struct v4l2_requestbuffers request = {
        .count = BUFFER_COUNT, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .memory = V4L2_MEMORY_MMAP,
    };
    if (ioctl_retry(capture->fd, VIDIOC_REQBUFS, &request) < 0 ||
        request.count < 2 || request.count > BUFFER_COUNT) return -1;
    for (unsigned index = 0; index < request.count; index++) {
        struct v4l2_buffer b = { .index = index, .type = request.type, .memory = request.memory };
        if (ioctl_retry(capture->fd, VIDIOC_QUERYBUF, &b) < 0) return -1;
        void *mapping = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED,
                             capture->fd, b.m.offset);
        if (mapping == MAP_FAILED) return -1;
        capture->buffers[capture->count++] = (struct buffer){ mapping, b.length };
        if (ioctl_retry(capture->fd, VIDIOC_QBUF, &b) < 0) return -1;
    }

    enum v4l2_buf_type type = request.type;
    if (ioctl_retry(capture->fd, VIDIOC_STREAMON, &type) < 0) return -1;
    capture->timing = detected.bt;
    capture->width = w;
    capture->height = h;
    capture->stride = format.fmt.pix.bytesperline;
    capture->last_frame = now_ns();
    return 0;
}

static int convert_frame(const struct capture *capture, const uint8_t *input,
                         uint8_t *scaled, uint8_t *scratch)
{
    unsigned w = capture->width, h = capture->height;
    if (w == WIDTH && h == HEIGHT)
        return UYVYToNV12(input, capture->stride, scaled, WIDTH, scaled + LUMA_SIZE,
                          WIDTH, WIDTH, HEIGHT);

    if (UYVYToNV12(input, capture->stride, scratch, w, scratch + w*h, w, w, h))
        return -1;
    unsigned dst_w = WIDTH, dst_h = HEIGHT;
    if (w * HEIGHT > h * WIDTH)
        dst_h = (h * WIDTH / w) & ~1u;
    else
        dst_w = (w * HEIGHT / h) & ~1u;
    const unsigned x = ((WIDTH - dst_w) / 2) & ~1u;
    const unsigned y = ((HEIGHT - dst_h) / 2) & ~1u;
    if (!dst_w || !dst_h) return -1;
    memset(scaled, 16, LUMA_SIZE);
    memset(scaled + LUMA_SIZE, 128, FRAME_SIZE - LUMA_SIZE);
    return NV12Scale(scratch, w, scratch + w*h, w, w, h,
                     scaled + y*WIDTH + x, WIDTH,
                     scaled + LUMA_SIZE + (y/2)*WIDTH + x, WIDTH,
                     dst_w, dst_h, kFilterBilinear);
}

static int capture_frame(struct capture *capture, uint8_t *frame, uint8_t *scratch)
{
    int updated = 0;
    for (unsigned count = 0; count < capture->count; count++) {
        struct v4l2_buffer b = {
            .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP,
        };
        if (ioctl_retry(capture->fd, VIDIOC_DQBUF, &b) < 0)
            return errno == EAGAIN ? updated : -1;
        if (b.index >= capture->count) return -1;
        const struct buffer *buffer = &capture->buffers[b.index];
        if (!(b.flags & V4L2_BUF_FLAG_ERROR) && b.bytesused <= buffer->size &&
            b.bytesused >= (size_t)capture->stride * capture->height) {
            if (convert_frame(capture, buffer->data, frame, scratch)) return -1;
            updated = 1;
        }
        if (ioctl_retry(capture->fd, VIDIOC_QBUF, &b) < 0) return -1;
    }
    return updated;
}

int main(int argc, char **argv)
{
    if (argc != 3 || !strcmp(argv[1], argv[2])) {
        fprintf(stderr, "Usage: %s CAPTURE_DEVICE LOOPBACK_DEVICE\n", argv[0]);
        return EXIT_FAILURE;
    }
    int out = init_output(argv[2]);
    uint8_t *placeholder = malloc(FRAME_SIZE);
    uint8_t *frame = malloc(FRAME_SIZE);
    uint8_t *scratch = malloc(FRAME_SIZE);
    if (out < 0 || !placeholder || !frame || !scratch) {
        fprintf(stderr, "Could not initialize the loopback video writer\n");
        return EXIT_FAILURE;
    }
    make_placeholder(placeholder);

    struct capture capture = { .fd = -1 };
    uint64_t deadline = now_ns(), next_probe = deadline;
    int live = 0;
    fprintf(stderr, "C792 bridge: fixed 1920x1080 NV12 at 30 fps, awaiting HDMI\n");
    for (;;) {
        const uint64_t now = now_ns();
        if (now >= next_probe) {
            next_probe = now + PROBE_NS;
            if (capture.fd < 0) {
                if (start_capture(&capture, argv[1]) < 0) close_capture(&capture);
            } else {
                struct v4l2_dv_timings detected = {0};
                if (!query_timings(capture.fd, &detected) ||
                    !same_mode(&capture.timing, &detected.bt)) close_capture(&capture);
            }
        }
        int next_live = live;
        if (capture.fd >= 0) {
            int updated = capture_frame(&capture, frame, scratch);
            if (updated > 0) {
                capture.last_frame = now_ns();
                next_live = 1;
            } else if (updated < 0 || now_ns() - capture.last_frame > STALE_NS) {
                close_capture(&capture);
            }
        }
        if (capture.fd < 0) next_live = 0;
        if (next_live != live)
            fprintf(stderr, "C792 bridge: HDMI %s\n", next_live ? "live" : "unavailable");
        live = next_live;

        ssize_t size;
        do {
            size = write(out, live ? frame : placeholder, FRAME_SIZE);
        } while (size < 0 && errno == EINTR);
        if (size != FRAME_SIZE) {
            fprintf(stderr, "Loopback frame write failed or was incomplete\n");
            return EXIT_FAILURE;
        }
        deadline += FRAME_NS;
        const uint64_t after = now_ns();
        if (deadline < after) deadline = after + FRAME_NS;
        wait_until(deadline);
    }
}
