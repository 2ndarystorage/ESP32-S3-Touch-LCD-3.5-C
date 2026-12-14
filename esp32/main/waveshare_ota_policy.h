#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define WS35_OTA_MODEL "ESP32-S3-Touch-LCD-3.5-C"
#define WS35_OTA_MARKER "WS35-OTA-V1:ESP32-S3-Touch-LCD-3.5-C:slots=0,2"
#define WS35_OTA_SLOT_SIZE 0x400000u
#define WS35_OTA_SLOT0_OFFSET 0x20000u
#define WS35_OTA_SLOT2_OFFSET 0xBE0000u
#define WS35_OTA_PREFIX_BYTES 288u
#define WS35_OTA_TOKEN_BYTES 64u

static inline int ws35_ota_target(int running_slot)
{
    return running_slot == 0 ? 2 : running_slot == 2 ? 0 : -1;
}
static inline bool ws35_ota_slot_matches(int slot, uint32_t address, uint32_t size)
{
    return size == WS35_OTA_SLOT_SIZE &&
        ((slot == 0 && address == WS35_OTA_SLOT0_OFFSET) ||
         (slot == 2 && address == WS35_OTA_SLOT2_OFFSET));
}
static inline uint32_t ws35_ota_u32(const uint8_t *p)
{ return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24; }
static inline bool ws35_ota_image_prefix(const uint8_t *p, size_t n)
{
    /* ESP image header (24) + first segment header (8) + app descriptor (256).
     * chip_id 9 is ESP32-S3. The descriptor's project starts at byte 80. */
    return n >= WS35_OTA_PREFIX_BYTES && p[0] == 0xE9 && p[1] > 0 && p[1] <= 16 &&
        p[12] == 9 && p[13] == 0 && ws35_ota_u32(p+32) == 0xABCD5432u &&
        memchr(p+80, 0, 32) && !strncmp((const char *)p+80, "muse-gadget", 32);
}
static inline int ws35_ota_hex_digit(unsigned char c)
{
    return c >= '0' && c <= '9' ? c-'0' : c >= 'a' && c <= 'f' ? c-'a'+10 :
           c >= 'A' && c <= 'F' ? c-'A'+10 : -1;
}
static inline bool ws35_ota_sha_parse(const char *text, uint8_t out[32])
{
    if (!text || strlen(text) != 64) return false;
    for (int i=0; i<32; ++i) {
        int a=ws35_ota_hex_digit(text[i*2]), b=ws35_ota_hex_digit(text[i*2+1]);
        if (a<0 || b<0) return false;
        out[i]=(uint8_t)((a<<4)|b);
    }
    return true;
}
static inline bool ws35_ota_secret_equal(const char *expected, const char *supplied)
{
    if (!expected || !supplied || strlen(expected)!=64 || strlen(supplied)!=64) return false;
    unsigned diff=0;
    for (int i=0; i<64; ++i) diff |= (unsigned char)expected[i] ^ (unsigned char)supplied[i];
    return diff == 0;
}
/* Streaming search also finds the board marker across receive boundaries. */
static inline bool ws35_ota_marker_feed(size_t *matched, const uint8_t *p, size_t n)
{
    const char *marker=WS35_OTA_MARKER;
    for (size_t i=0; i<n; ++i) {
        if (p[i] == (uint8_t)marker[*matched]) ++*matched;
        else *matched = p[i] == (uint8_t)marker[0] ? 1 : 0;
        if (*matched == sizeof(WS35_OTA_MARKER)-1) { *matched=0; return true; }
    }
    return false;
}
static inline bool ws35_ota_health(bool ui_ready, bool server_ready, bool layout_ready,
                                   uint64_t stable_us, uint32_t frame_delta, uint32_t frame_age_ms)
{
    return ui_ready && server_ready && layout_ready && stable_us >= 30000000 && frame_delta >= 100 && frame_age_ms <= 1000;
}
