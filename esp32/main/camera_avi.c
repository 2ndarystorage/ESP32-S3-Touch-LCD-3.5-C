/* RIFF AVI 1.0: MJPEG video, optional mono 16-bit PCM, disk-backed idx1.
 * Explicit little-endian fields keep this independent of struct packing. */
#include "camera_avi.h"
#include <string.h>

static void bytes(FILE *f, const void *p, size_t n) { if (f) (void)fwrite(p, 1, n, f); }
static void u16(FILE *f, uint16_t v) { uint8_t p[] = {v, v >> 8}; bytes(f, p, 2); }
static void u32(FILE *f, uint32_t v) { uint8_t p[] = {v, v >> 8, v >> 16, v >> 24}; bytes(f, p, 4); }
static void four(FILE *f, const char *s) { bytes(f, s, 4); }
static void zeros(FILE *f, size_t n) { while (n--) (void)fputc(0, f); }
static bool patch(FILE *f, long offset, uint32_t value)
{
    long end = ftell(f);
    if (end < 0 || fseek(f, offset, SEEK_SET)) return false;
    u32(f, value);
    return !ferror(f) && fseek(f, end, SEEK_SET) == 0;
}

static void stream_header(FILE *f, bool audio, int width, int height, int rate)
{
    four(f, "strh"); u32(f, 56);
    four(f, audio ? "auds" : "vids");
    if (audio) u32(f, 0); else four(f, "MJPG");
    u32(f, 0); u16(f, 0); u16(f, 0); u32(f, 0);
    u32(f, audio ? 2 : 100000); /* scale (video patched at finish) */
    u32(f, audio ? (uint32_t)rate * 2 : 1000000);
    u32(f, 0); u32(f, 0); /* start, length */
    u32(f, audio ? 6400 : (uint32_t)width * height * 3);
    u32(f, UINT32_MAX); u32(f, audio ? 2 : 0);
    u16(f, 0); u16(f, 0); u16(f, audio ? 0 : width); u16(f, audio ? 0 : height);
}

bool camera_avi_begin(camera_avi_t *a, FILE *file, FILE *index,
                      int width, int height, int audio_rate)
{
    if (!a || !file || !index || width <= 0 || height <= 0 || audio_rate < 0) return false;
    *a = (camera_avi_t){.file=file, .index=index, .width=width, .height=height, .audio_rate=audio_rate};
    four(file, "RIFF"); u32(file, 0); four(file, "AVI ");
    four(file, "LIST"); long hdrl = ftell(file); u32(file, 0); four(file, "hdrl");
    four(file, "avih"); u32(file, 56); a->main_header = ftell(file);
    u32(file, 100000); u32(file, 0); u32(file, 0); u32(file, audio_rate ? 0x110 : 0x10);
    u32(file, 0); u32(file, 0); u32(file, audio_rate ? 2 : 1); u32(file, 0);
    u32(file, width); u32(file, height); zeros(file, 16);
    four(file, "LIST"); long vs = ftell(file); u32(file, 0); four(file, "strl");
    a->video_header = ftell(file) + 8;
    stream_header(file, false, width, height, 0);
    four(file, "strf"); u32(file, 40); u32(file, 40); u32(file, width); u32(file, height);
    u16(file, 1); u16(file, 24); four(file, "MJPG"); u32(file, (uint32_t)width * height * 3); zeros(file, 16);
    if (!patch(file, vs, (uint32_t)(ftell(file) - vs - 4))) return false;
    if (audio_rate) {
        four(file, "LIST"); long as = ftell(file); u32(file, 0); four(file, "strl");
        a->audio_header = ftell(file) + 8;
        stream_header(file, true, 0, 0, audio_rate);
        four(file, "strf"); u32(file, 16); u16(file, 1); u16(file, 1);
        u32(file, audio_rate); u32(file, audio_rate * 2); u16(file, 2); u16(file, 16);
        if (!patch(file, as, (uint32_t)(ftell(file) - as - 4))) return false;
    }
    if (!patch(file, hdrl, (uint32_t)(ftell(file) - hdrl - 4))) return false;
    four(file, "LIST"); u32(file, 0); a->movi = ftell(file); four(file, "movi");
    a->position = ftell(file);
    return a->position >= 0 && !ferror(file);
}

static bool chunk(camera_avi_t *a, const char *tag, const void *data, uint32_t size, bool video)
{
    if (!a || a->failed || !data || !size) return false;
    /* picolibc ftell flushes buffered output on this target. Track the
     * append position so each small audio chunk does not force an SD write. */
    long start = a->position;
    /* Classic AVI and FAT seek offsets stay below the signed 2 GiB limit. */
    if (start < 0 || (uint64_t)start + size + a->index_bytes + 32 >= 0x7f000000ULL) {
        a->failed = true; return false;
    }
    four(a->file, tag); u32(a->file, size);
    if (fwrite(data, 1, size, a->file) != size) { a->failed = true; return false; }
    if (size & 1) (void)fputc(0, a->file);
    four(a->index, tag); u32(a->index, video ? 0x10 : 0);
    u32(a->index, (uint32_t)(start - a->movi)); u32(a->index, size);
    if (ferror(a->file) || ferror(a->index)) { a->failed = true; return false; }
    a->position += 8 + size + (size & 1);
    a->index_bytes += 16;
    if (video) { a->frames++; if (size > a->max_frame) a->max_frame = size; }
    else a->audio_bytes += size;
    return true;
}

bool camera_avi_video(camera_avi_t *a, const void *jpeg, uint32_t bytes)
{ return chunk(a, "00dc", jpeg, bytes, true); }
bool camera_avi_audio(camera_avi_t *a, const void *pcm, uint32_t bytes)
{ return a && a->audio_rate && !(bytes & 1) && chunk(a, "01wb", pcm, bytes, false); }

bool camera_avi_finish(camera_avi_t *a, uint64_t duration_us)
{
    if (!a || a->failed || !a->frames || !duration_us) return false;
    long movi_end = a->position;
    if (movi_end < 0 || fflush(a->index) || fseek(a->index, 0, SEEK_SET)) return false;
    four(a->file, "idx1"); u32(a->file, a->index_bytes);
    uint8_t buffer[512];
    for (uint32_t left = a->index_bytes; left;) {
        size_t n = left > sizeof(buffer) ? sizeof(buffer) : left;
        if (fread(buffer, 1, n, a->index) != n || fwrite(buffer, 1, n, a->file) != n) return false;
        left -= n;
    }
    long end = ftell(a->file);
    uint64_t frame_us = (duration_us + a->frames / 2) / a->frames;
    if (!frame_us || frame_us > UINT32_MAX || end < 8) return false;
    return patch(a->file, 4, (uint32_t)(end - 8)) &&
        patch(a->file, a->movi - 4, (uint32_t)(movi_end - a->movi)) &&
        patch(a->file, a->main_header, (uint32_t)frame_us) &&
        patch(a->file, a->main_header + 4, (uint32_t)(((uint64_t)end * 1000000) / duration_us)) &&
        patch(a->file, a->main_header + 16, a->frames) &&
        patch(a->file, a->main_header + 28, a->max_frame) &&
        patch(a->file, a->video_header + 20, (uint32_t)frame_us) &&
        patch(a->file, a->video_header + 32, a->frames) &&
        (!a->audio_rate || patch(a->file, a->audio_header + 32, a->audio_bytes / 2)) &&
        fflush(a->file) == 0 && !ferror(a->file);
}
