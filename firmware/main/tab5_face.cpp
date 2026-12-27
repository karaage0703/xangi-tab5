#include "tab5_face.h"
#include <atomic>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <unistd.h>
#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_video_init.h"
#include "esp_video_device.h"
#include "esp_video_ioctl.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "human_face_detect.hpp"

static portMUX_TYPE status_lock = portMUX_INITIALIZER_UNLOCKED;
static tab5_face_status_t status;
static std::atomic<bool> running, stop_requested;
static void publish(tab5_face_state_t state, tab5_face_pose_t pose = {}) {
    portENTER_CRITICAL(&status_lock);
    status.state = state;
    status.pose = pose;
    portEXIT_CRITICAL(&status_lock);
}
tab5_face_status_t tab5_face_status(void) {
    portENTER_CRITICAL(&status_lock);
    auto copy = status;
    portEXIT_CRITICAL(&status_lock);
    return copy;
}
void tab5_face_stop(void) { stop_requested = true; }

static void stage(unsigned value) {
    portENTER_CRITICAL(&status_lock);
    status.stage = value;
    portEXIT_CRITICAL(&status_lock);
}

static void camera_task(void *) {
    int fd = -1;
    void *buffers[3] = {};
    size_t lengths[3] = {};
    uint16_t *small = nullptr;
    uint8_t *rgb = nullptr;
    HumanFaceDetect *detector = nullptr, *box_detector = nullptr;
    bool initialized = false, streaming = false, failed = true;
    v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    tab5_face_pose_t origin = {}, filtered = {};
    tab5_face_search_t search = {};
    int calibrated_turn = -1;
    bool previous_box = false;
    bool calibrated = false;
    int64_t last_found = 0;
    do {
        stage(1);
        if (bsp_camera_start(nullptr) != ESP_OK) break;
        initialized = true;
        stage(2);
        fd = open(BSP_CAMERA_DEVICE, O_RDONLY);
        if (fd < 0) break;
        v4l2_format fmt = {};
        fmt.type = type;
        stage(3);
        if (ioctl(fd, VIDIOC_G_FMT, &fmt) != 0) break;
        stage(4);
        if (fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_RGB565) {
            // Only pass the requested size and pixel format back to the ISP.
            v4l2_format target = {};
            target.type = type;
            target.fmt.pix.width = fmt.fmt.pix.width;
            target.fmt.pix.height = fmt.fmt.pix.height;
            target.fmt.pix.pixelformat = V4L2_PIX_FMT_RGB565;
            if (ioctl(fd, VIDIOC_S_FMT, &target) != 0 || ioctl(fd, VIDIOC_G_FMT, &fmt) != 0) break;
        }
        if (fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_RGB565 ||
            !fmt.fmt.pix.width || !fmt.fmt.pix.height ||
            fmt.fmt.pix.width % 4 || fmt.fmt.pix.height % 4 ||
            (fmt.fmt.pix.bytesperline && fmt.fmt.pix.bytesperline != fmt.fmt.pix.width * 2)) break;
        stage(5);
        timeval timeout = {.tv_sec = 0, .tv_usec = 500000};
        if (ioctl(fd, VIDIOC_S_DQBUF_TIMEOUT, &timeout) != 0) break;
        stage(6);
        v4l2_requestbuffers req = {};
        req.count = 3; req.type = type; req.memory = V4L2_MEMORY_MMAP;
        if (ioctl(fd, VIDIOC_REQBUFS, &req) != 0 || req.count < 2 || req.count > 3) break;
        stage(7);
        bool mapped = true;
        for (unsigned i = 0; i < req.count; ++i) {
            v4l2_buffer b = {};
            b.type = type; b.memory = V4L2_MEMORY_MMAP; b.index = i;
            if (ioctl(fd, VIDIOC_QUERYBUF, &b) != 0) { mapped = false; break; }
            lengths[i] = b.length;
            buffers[i] = mmap(nullptr, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, b.m.offset);
            if (!buffers[i] || buffers[i] == MAP_FAILED || ioctl(fd, VIDIOC_QBUF, &b) != 0) { mapped = false; break; }
        }
        if (!mapped) break;
        int width = fmt.fmt.pix.width, height = fmt.fmt.pix.height;
        stage(8);
        small = static_cast<uint16_t *>(heap_caps_malloc(width * height / 8, MALLOC_CAP_SPIRAM));
        rgb = static_cast<uint8_t *>(heap_caps_malloc(width * height / 16 * 3, MALLOC_CAP_SPIRAM));
        if (!small || !rgb) break;
        stage(9);
        detector = new(std::nothrow) HumanFaceDetect(HumanFaceDetect::MSRMNP_S8_V1, false);
        if (!detector || stop_requested) { failed = !detector; break; }
        box_detector = new(std::nothrow) HumanFaceDetect(HumanFaceDetect::ESPDET_PICO_224_224_FACE, false);
        if (!box_detector) break;
        stage(10);
        if (ioctl(fd, VIDIOC_STREAMON, &type) != 0) break;
        stage(11);
        streaming = true;
        publish(TAB5_FACE_SEARCHING);
        int misses = 0;
        failed = false;
        while (!stop_requested) {
            v4l2_buffer b = {};
            b.type = type; b.memory = V4L2_MEMORY_MMAP;
            if (ioctl(fd, VIDIOC_DQBUF, &b) != 0) {
                if (++misses >= 4) { failed = true; break; }
                publish(TAB5_FACE_SEARCHING);
                continue;
            }
            misses = 0;
            if (b.index >= req.count || lengths[b.index] < static_cast<unsigned>(width * height * 2) || b.bytesused < static_cast<unsigned>(width * height * 2)) {
                failed = true; break;
            }
            const auto *src = static_cast<const uint16_t *>(buffers[b.index]);
            if (bsp_display_lock(5)) {
                tab5_face_preview(src, width, height);
                bsp_display_unlock();
            }
            tab5_face_rotate(src, width, height, small, search.turn);
            if (ioctl(fd, VIDIOC_QBUF, &b) != 0) { failed = true; break; }
            tab5_rgb888(small, rgb, width * height / 16);
            bool sideways = search.turn % 2;
            dl::image::img_t image = {
                .data = rgb,
                .width = static_cast<uint16_t>((sideways ? height : width) / 4),
                .height = static_cast<uint16_t>((sideways ? width : height) / 4),
                .pix_type = dl::image::DL_IMAGE_PIX_TYPE_RGB888};
            auto &faces = detector->run(image);
            const dl::detect::result_t *best = nullptr;
            tab5_face_pose_t pose = {};
            for (auto &face : faces) {
                tab5_face_pose_t candidate = {};
                if (face.keypoint.size() == 10 && (!best || face.box_area() > best->box_area()) &&
                    tab5_face_pose(face.keypoint.data(), &candidate)) {
                    best = &face;
                    pose = candidate;
                }
            }
            // A second model can track a face even when landmarks are missing.
            bool candidate_seen = !faces.empty();
            bool box_only = !best;
            if (box_only && !stop_requested) {
                auto &boxes = box_detector->run(image);
                candidate_seen |= !boxes.empty();
                for (auto &face : boxes) {
                    tab5_face_pose_t candidate = {};
                    if (face.box.size() == 4 && (!best || face.box_area() > best->box_area()) &&
                        tab5_face_center(face.box.data(), image.width, image.height, &candidate)) {
                        best = &face;
                        pose = candidate;
                    }
                }
            }
            bool found = best != nullptr;
            portENTER_CRITICAL(&status_lock);
            ++status.frames;
            status.rotation = search.turn * 90;
            if (candidate_seen) ++status.candidates;
            if (found) {
                ++status.detections;
                status.box_only = box_only;
            }
            portEXIT_CRITICAL(&status_lock);
            if (found) {
                if (!calibrated || calibrated_turn != search.turn || previous_box != box_only) {
                    previous_box = box_only;
                    calibrated_turn = search.turn;
                    origin = pose;
                    filtered = {};
                    calibrated = true;
                }
                pose.x = tab5_face_limit(pose.x - origin.x, 1);
                pose.y = tab5_face_limit(pose.y - origin.y, 1);
                pose.roll = tab5_face_limit(pose.roll - origin.roll, 25);
                if (fabsf(pose.x) < .06f) pose.x = 0;
                if (fabsf(pose.y) < .06f) pose.y = 0;
                tab5_face_smooth(&filtered, pose);
                last_found = esp_timer_get_time();
            } else if (esp_timer_get_time() - last_found > 700000) {
                tab5_face_smooth(&filtered, {});
            }
            tab5_face_update(&search, found);
            publish(found || search.hold ? TAB5_FACE_FOUND : TAB5_FACE_SEARCHING, filtered);
            vTaskDelay(pdMS_TO_TICKS(80));
        }
    } while (false);
    publish(TAB5_FACE_STOPPING);
    if (streaming) ioctl(fd, VIDIOC_STREAMOFF, &type);
    for (int i = 0; i < 3; ++i)
        if (buffers[i] && buffers[i] != MAP_FAILED) munmap(buffers[i], lengths[i]);
    if (fd >= 0) close(fd);
    if (initialized) esp_video_deinit();
    bsp_feature_enable(BSP_FEATURE_CAMERA, false);
    delete box_detector;
    delete detector;
    free(small);
    free(rgb);
    publish(failed && !stop_requested ? TAB5_FACE_ERROR : TAB5_FACE_OFF);
    running = false;
    vTaskDelete(nullptr);
}
bool tab5_face_start(void) {
    bool expected = false;
    if (!running.compare_exchange_strong(expected, true)) return false;
    stop_requested = false;
    portENTER_CRITICAL(&status_lock);
    status = {}; status.state = TAB5_FACE_STARTING;
    portEXIT_CRITICAL(&status_lock);
    if (xTaskCreate(camera_task, "tab5_face", 16384, nullptr, 3, nullptr) != pdPASS) {
        publish(TAB5_FACE_ERROR); running = false; return false;
    }
    return true;
}
