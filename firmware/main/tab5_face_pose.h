#pragma once
#include <math.h>
#include <stdbool.h>

/* Relative pose proxy, not calibrated 3D angles. Coordinates are upright pixels.
 * ESP-DL MNP order: left eye, left mouth, nose, right eye, right mouth
 * (see dl_feat_image_preprocessor.cpp's canonical template). */
typedef struct { float x, y, roll; } tab5_face_pose_t;
static inline float tab5_face_limit(float x, float limit) {
    return fmaxf(-limit, fminf(limit, x));
}
static inline bool tab5_face_pose(const int k[10], tab5_face_pose_t *pose) {
    float dx = k[6] - k[0], dy = k[7] - k[1];
    float distance = hypotf(dx, dy);
    if (dx <= 2 || distance < 8) return false;
    float ux = dx / distance, uy = dy / distance;
    float ex = (k[0] + k[6]) * .5f, ey = (k[1] + k[7]) * .5f;
    float mx = (k[2] + k[8]) * .5f - ex, my = (k[3] + k[9]) * .5f - ey;
    float height = -mx * uy + my * ux;
    if (height < distance * .25f) return false;
    float nx = k[4] - ex, ny = k[5] - ey;
    pose->x = tab5_face_limit((nx * ux + ny * uy) / distance * 2, 1);
    pose->y = tab5_face_limit(((-nx * uy + ny * ux) / height - .5f) * 2, 1);
    pose->roll = tab5_face_limit(atan2f(dy, dx) * 180.0f / 3.14159265f, 25);
    return isfinite(pose->x) && isfinite(pose->y) && isfinite(pose->roll);
}
static inline void tab5_face_smooth(tab5_face_pose_t *state, tab5_face_pose_t target) {
    state->x += (target.x - state->x) * .25f;
    state->y += (target.y - state->y) * .25f;
    state->roll += (target.roll - state->roll) * .25f;
}
/* Start in the landscape orientation used by the LCD camera preview.
 * During search try one orientation per frame; tolerate brief tracking loss. */
typedef struct { int turn, hold; } tab5_face_search_t;
static inline void tab5_face_update(tab5_face_search_t *search, bool found) {
    if (found) search->hold = 3;
    else if (search->hold) --search->hold;
    else search->turn = (search->turn + 1) % 4;
}

static inline void tab5_face_rotate(const unsigned short *src, int width, int height,
                                    unsigned short *dst, int turn) {
    int w = width / 4, h = height / 4;
    for (int y = 0; y < h; ++y) {
        const unsigned short *row = src + y * 4 * width;
        for (int x = 0; x < w; ++x) {
            int index;
            switch (turn) {
                case 1: index = x * h + h - 1 - y; break;
                case 2: index = (h - 1 - y) * w + w - 1 - x; break;
                case 3: index = (w - 1 - x) * h + y; break;
                default: index = y * w + x; break;
            }
            dst[index] = row[x * 4];
        }
    }
}

/* Fallback when landmarks are unavailable. Use the box centre only, no roll. */
static inline bool tab5_face_center(const int box[4], int width, int height, tab5_face_pose_t *pose) {
    if (width <= 0 || height <= 0 || box[0] < 0 || box[1] < 0 ||
        box[2] >= width || box[3] >= height ||
        box[2] - box[0] < 8 || box[3] - box[1] < 8) return false;
    pose->x = (float)(box[0] + box[2] + 1) / width - 1;
    pose->y = (float)(box[1] + box[3] + 1) / height - 1;
    pose->roll = 0;
    return true;
}

/* Expand little-endian V4L2 RGB565 to the byte order used by ESP-DL RGB888. */
static inline void tab5_rgb888(const unsigned short *src, unsigned char *dst, int count) {
    for (int i = 0; i < count; ++i) {
        unsigned pixel = src[i];
        dst[3*i] = (pixel >> 8) & 248;
        dst[3*i+1] = (pixel >> 3) & 252;
        dst[3*i+2] = (pixel << 3) & 248;
    }
}
