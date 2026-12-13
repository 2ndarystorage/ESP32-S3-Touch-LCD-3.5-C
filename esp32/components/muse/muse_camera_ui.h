#pragma once
#include <stdbool.h>
typedef enum { MUSE_CAMERA_PHOTO, MUSE_CAMERA_RECORD, MUSE_CAMERA_FILES, MUSE_CAMERA_CLOSE } muse_camera_action_t;
typedef void (*muse_camera_cb_t)(muse_camera_action_t action);
void muse_ui_camera_callback(muse_camera_cb_t cb);
void muse_ui_camera_view(bool visible, bool recording, const char *status);
