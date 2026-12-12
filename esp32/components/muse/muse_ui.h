/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "sdkconfig.h"

/*
 * Bring up the display and build the UI: the avatar on the main tile,
 * settings one swipe left, and optional Latest reply one swipe right. Also owns screen sleep and brightness.
 */
esp_err_t muse_ui_start(void);

/* From any task: the screen has gone dark for sleep (and not yet woken). */
bool muse_ui_dark(void);

/* From any task: the brightness a running app asks for, 1 to 100, or 0 for
 * the person's own setting again. */
void muse_ui_app_brightness(int pct);

/* From any task: the face tile is the currently visible tile. */
bool muse_ui_face_active(void);
/* From any task: a vertical volume drag owns the current touch (no hold PTT). */
bool muse_ui_volume_swiping(void);

/* The functions below run in the LVGL task (or with the display lock held). */

/* Slide back to the face (e.g. when a talk starts). */
void muse_ui_show_face(void);
/* Settings sub-pages turn off the tile swipe so they can use horizontal gestures. */
void muse_ui_set_swipe_enabled(bool enabled);

/* Rotate the whole display to the current hold: 0/90/180/270 degrees
 * clockwise from the board's native frame. Applied by the LVGL task;
 * touch input rotates with the display. */
void muse_ui_set_display_rotation(int degrees);
/* Temporarily applies a brightness while a slider is dragged. */
void muse_ui_preview_brightness(int pct);
/* Whether this screen's replies follow the Text size setting: a bigger
 * screen's reading page, or a small one's full-screen reply. */
bool muse_ui_text_size_applies(void);

/*
 * display.draw_url, from any task. An image covers the face until a tap, a
 * talk, the menu or muse_ui_image_hide(). Pixels are RGB565, high byte first.
 * The size is false without PSRAM for the image. Before the UI is up, the
 * LVGL UI already gives the board's size, so display.* can be listed early;
 * draws fail until the UI starts.
 */
bool muse_ui_image_size(int *w, int *h);
/* What the panel shows of those pixels: 16 (colour), or 2 on a four-gray e-paper. */
int muse_ui_image_bits(void);
/* The image is complete: a four-gray e-paper dithers it to its grays. */
void muse_ui_image_done(void);
bool muse_ui_image_draw(int x, int y, int w, int h, const uint16_t *pixels);
void muse_ui_image_hide(void);

/*
 * Photo frame button, from any task. A small button in the bottom-left
 * corner, on the top layer: above the tiles and a drawn image, under
 * the sleep cover, so it stays put across tile swipes and floats over
 * a full-screen photo. It is shown while the face tile is up or an
 * image covers the screen, and hidden over Settings, the menu and the
 * pairing card. The tap callback runs in the LVGL task; it must only
 * hand the tap on (post a message), never do slow work. Register with
 * an icon and a callback; a NULL callback hides the button.
 */
typedef void (*muse_ui_frame_button_cb_t)(void);
typedef enum {
    MUSE_UI_FRAME_BUTTON_ENTER,   /* image glyph: enter the photo frame */
    MUSE_UI_FRAME_BUTTON_MUSE,    /* "Muse" text: back to the Muse screen */
} muse_ui_frame_button_icon_t;
void muse_ui_frame_button_set(muse_ui_frame_button_icon_t icon,
                              muse_ui_frame_button_cb_t on_tap);

/*
 * Photo frame list button, from any task. The frame button's twin in
 * the bottom-right corner, with the same layering and lifetime rules,
 * but shown only while an image covers the screen. Its glyph is a 2x2
 * grid (open the photo list) or a play triangle (back to the
 * slideshow). A NULL callback hides the button.
 */
typedef enum {
    MUSE_UI_FRAME_LIST_BUTTON_GRID,   /* grid glyph: open the photo list */
    MUSE_UI_FRAME_LIST_BUTTON_PLAY,   /* play glyph: back to the slideshow */
} muse_ui_frame_list_button_icon_t;
void muse_ui_frame_list_button_set(muse_ui_frame_list_button_icon_t icon,
                                   muse_ui_frame_button_cb_t on_tap);

/*
 * Tap overlay for the photo frame, from any task. While registered, a
 * transparent full-screen sheet sits on the top layer above a drawn
 * image (below the corner buttons and the sleep cover) and reports
 * the coordinates of each tap on it. It is shown only while an image
 * covers the screen and neither the menu nor the pairing card is up.
 * The callback runs in the LVGL task; it must only hand the tap on
 * (post a message), never do slow work. A NULL callback hides the
 * sheet, and taps go back to the image underneath (tap to dismiss).
 */
typedef void (*muse_ui_tap_overlay_cb_t)(int x, int y);
void muse_ui_tap_overlay_set(muse_ui_tap_overlay_cb_t on_tap);

/*
 * News panel (waveshare-gadget-media project), from any task. A "NEWS"
 * corner button (bottom-left, above the photo frame button, with the
 * same visibility rules) opens a full-screen panel on the top layer:
 * a header (back button, title, close button) over a scrollable list
 * or text page, rendered with the CJK-capable caption font so Japanese
 * headlines display. The data side (main/news_view.c) registers one
 * event callback and pushes content with the show_* calls; the LVGL
 * task applies them. The event callback runs in the LVGL task; it
 * must only hand the event on (post a message), never do slow work.
 */
typedef enum {
    MUSE_UI_NEWS_EV_OPEN = 1,   /* the NEWS corner button was tapped */
    MUSE_UI_NEWS_EV_CLOSE,      /* the panel's close button was tapped */
    MUSE_UI_NEWS_EV_BACK,       /* the panel's back button was tapped */
    MUSE_UI_NEWS_EV_ITEM,       /* list row `index` was tapped */
    MUSE_UI_NEWS_EV_SPEAK,      /* the panel's speaker button was tapped */
} muse_ui_news_event_t;
typedef void (*muse_ui_news_cb_t)(muse_ui_news_event_t event, int index);
void muse_ui_news_set_callback(muse_ui_news_cb_t cb);
/* Replace the panel content with a scrollable list of rows (at most
 * 24, copied). Opens the panel when closed. */
void muse_ui_news_show_list(const char *title, const char *const *items,
                            int count, bool can_back);
/* Replace the panel content with one wrapped text page (copied, at
 * most 3 KB). Opens the panel when closed. */
void muse_ui_news_show_text(const char *title, const char *body,
                            bool can_back);
/* Hide the panel from the data side. */
void muse_ui_news_close(void);

/*
 * Apps hub panel (waveshare-gadget-media project), from any task.
 * One "APPS" corner button (bottom-left, above the NEWS button, with
 * the same visibility rules) opens a full-screen panel on the top
 * layer: a root list of the registered features (camera, photo
 * folder, music, video, hourglass timer, text reader, translator),
 * then the chosen
 * feature's own list, with a header (back button, title, stop
 * button, close button). Each feature in main/ registers one event
 * callback (events arrive in the LVGL task; hand them on, never do
 * slow work there) and pushes its list with
 * muse_ui_media_show_list() while it is the panel's active owner.
 * Only one owner is active at a time; the back button returns to
 * the root list (EV_BACK), the close button hides the panel
 * (EV_CLOSE).
 */
typedef enum {
    MUSE_UI_MEDIA_MUSIC = 1,
    MUSE_UI_MEDIA_VIDEO,
    MUSE_UI_MEDIA_TIMER,
    MUSE_UI_MEDIA_READER,
    MUSE_UI_MEDIA_TRANSLATE,
    MUSE_UI_MEDIA_CAMERA,
    MUSE_UI_MEDIA_PHOTOS,
} muse_ui_media_owner_t;
typedef enum {
    MUSE_UI_MEDIA_EV_OPEN = 1,  /* the owner's root row was tapped */
    MUSE_UI_MEDIA_EV_CLOSE,     /* the panel's close button was tapped */
    MUSE_UI_MEDIA_EV_BACK,      /* back to the root list from this owner */
    MUSE_UI_MEDIA_EV_STOP,      /* the panel's stop button was tapped */
    MUSE_UI_MEDIA_EV_ITEM,      /* list row `index` was tapped */
} muse_ui_media_event_t;
typedef void (*muse_ui_media_cb_t)(muse_ui_media_event_t event, int index);
void muse_ui_media_set_callback(muse_ui_media_owner_t owner,
                                muse_ui_media_cb_t cb);
/* Replace the panel content with the owner's list (at most 24 rows,
 * copied). Opens the panel for that owner when closed. */
void muse_ui_media_show_list(muse_ui_media_owner_t owner, const char *title,
                             const char *const *items, int count);
/* Replace the panel content with one wrapped text page (copied, at
 * most 3 KB) for the owner. */
void muse_ui_media_show_text(muse_ui_media_owner_t owner, const char *title,
                             const char *body);
/* Hide the media panel from the data side. */
void muse_ui_media_close(void);
/* True while a full-screen panel (news, media or photo AI) is open. */
bool muse_ui_panel_open(void);

/*
 * Photo AI button and text entry (waveshare-gadget-media project).
 * Registering a callback arms an "AI" button over the full-screen
 * photo preview. Tapping it opens a Japanese kana / ABC / symbol
 * keyboard; Enter calls the callback in the LVGL task with the typed
 * text (empty for an image-only send), so the callback must only hand
 * the text on. Registering NULL disarms the button and closes the
 * entry panel. The status call reports a send failure without losing
 * the typed text. All three may be called from any task.
 */
typedef void (*muse_ui_photo_ai_cb_t)(const char *text);
void muse_ui_photo_ai_set_callback(muse_ui_photo_ai_cb_t cb);
void muse_ui_photo_ai_status(const char *status);

/* Watcher camera mode: shows an on-screen shutter hint over the live image. */
void muse_ui_camera_hint(bool visible);

/* Bench testing, from any task: streams the screen over USB serial. */
void muse_ui_request_snapshot(void);
#if CONFIG_LV_USE_SNAPSHOT
/* Bench-only, from any task: select the touch tile without pretending a/s
 * are touch-menu navigation. No effect on non-touch boards. */
void muse_ui_bench_page(bool settings);
/* Display-only demo name for privacy-safe screenshots; no provisioning changes. */
void muse_ui_bench_demo(bool enabled);
#endif
