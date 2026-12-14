#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef struct {
    FILE *file, *index;
    long main_header, video_header, audio_header, movi, position;
    uint32_t frames, audio_bytes, index_bytes, max_frame;
    int width, height, audio_rate;
    bool failed;
} camera_avi_t;

bool camera_avi_begin(camera_avi_t *avi, FILE *file, FILE *index,
                      int width, int height, int audio_rate);
bool camera_avi_video(camera_avi_t *avi, const void *jpeg, uint32_t bytes);
bool camera_avi_audio(camera_avi_t *avi, const void *pcm, uint32_t bytes);
bool camera_avi_finish(camera_avi_t *avi, uint64_t duration_us);
