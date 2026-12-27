#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "tab5_face_pose.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef enum { TAB5_FACE_OFF, TAB5_FACE_STARTING, TAB5_FACE_SEARCHING,
               TAB5_FACE_FOUND, TAB5_FACE_STOPPING, TAB5_FACE_ERROR } tab5_face_state_t;
typedef struct {
    tab5_face_state_t state;
    tab5_face_pose_t pose;
    bool box_only;
    uint32_t frames, detections, stage, candidates, rotation;
} tab5_face_status_t;
/* Caller holds the display lock. The source is valid only during this call. */
void tab5_face_preview(const uint16_t *src, int width, int height);
bool tab5_face_start(void);
void tab5_face_stop(void);
tab5_face_status_t tab5_face_status(void);
#ifdef __cplusplus
}
#endif
