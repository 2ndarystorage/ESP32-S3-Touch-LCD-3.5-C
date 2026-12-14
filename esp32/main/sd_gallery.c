/* USB gallery import: stop-and-wait chunks, size + CRC verification, atomic names. */
#include "sd_gallery.h"
#include "photo_rx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_rom_crc.h"
#include "mbedtls/base64.h"

#define ROOT "/sdcard/SDcard/gallery"
#define NAME_MAXIMUM 120
#define FILE_LIMIT (1024 * 1024)
static FILE *s_file;
static char s_path[192], s_temp[200];
static uint32_t s_size, s_received, s_expected_crc, s_crc;
static char *s_buffer;

static void abort_file(void)
{
    if (s_file) { fclose(s_file); s_file = NULL; unlink(s_temp); }
    s_received = 0;
}
static bool safe_name(const char *name)
{
    size_t n = strlen(name);
    if (!n || n >= NAME_MAXIMUM || name[0] == '.' || strstr(name, "..")) return false;
    for (const char *p=name; *p; ++p) if (!isalnum((unsigned char)*p) && *p!='_' && *p!='-' && *p!='.') return false;
    return !strcmp(name,"catalog.tsv") || (n>4 && !strcmp(name+n-4,".jpg"));
}
static bool existing_matches(uint32_t size, uint32_t crc)
{
    struct stat st;
    if (stat(s_path,&st) || st.st_size != size) return false;
    FILE *f=fopen(s_path,"rb"); if (!f) return false;
    uint8_t block[512]; size_t n; uint32_t actual=0;
    while ((n=fread(block,1,sizeof(block),f))) actual=esp_rom_crc32_le(actual,block,n);
    bool ok=!ferror(f) && actual==crc; fclose(f); return ok;
}
static void begin_file(const char *args)
{
    abort_file();
    char name[NAME_MAXIMUM]; unsigned size,crc; int used=0;
    if (sscanf(args,"%119[^\t]\t%u\t%x%n",name,&size,&crc,&used)!=3 || args[used] ||
        !safe_name(name) || !size || size>FILE_LIMIT) { puts("@gallery error invalid_begin"); return; }
    if (photo_rx_ensure_sd()!=0) { puts("@gallery error sd_mount"); return; }
    mkdir("/sdcard/SDcard",0775);
    if (mkdir(ROOT,0775) && errno!=EEXIST) { puts("@gallery error mkdir"); return; }
    snprintf(s_path,sizeof(s_path),ROOT "/%s",name);
    if (existing_matches(size,crc)) { puts("@gallery skip"); return; }
    struct stat st;
    /* Content-hash image names never replace user files. Only the catalogue is replaceable. */
    if (!strcmp(name,"catalog.tsv")) { /* Swapped after complete validation below. */ }
    else if (!stat(s_path,&st)) { puts("@gallery error exists"); return; }
    snprintf(s_temp,sizeof(s_temp),"%s.part",s_path);
    s_file=fopen(s_temp,"wb");
    if (!s_file) { puts("@gallery error open"); return; }
    if (!s_buffer) s_buffer=heap_caps_malloc(8192,MALLOC_CAP_SPIRAM);
    if (s_buffer) setvbuf(s_file,s_buffer,_IOFBF,8192);
    s_size=size; s_expected_crc=crc; s_crc=0; s_received=0;
    puts("@gallery ready");
}
static void data_file(const char *args)
{
    if (!s_file) { puts("@gallery error no_transfer"); return; }
    char *end; unsigned long offset=strtoul(args,&end,10);
    if (end==args || *end!='\t' || offset!=s_received) { puts("@gallery error offset"); return; }
    uint8_t bytes[672]; size_t n=0;
    if (mbedtls_base64_decode(bytes,sizeof(bytes),&n,(unsigned char *)end+1,strlen(end+1)) || !n ||
        n>s_size-s_received) { puts("@gallery error data"); return; }
    if (fwrite(bytes,1,n,s_file)!=n) { abort_file(); puts("@gallery error write"); return; }
    s_crc=esp_rom_crc32_le(s_crc,bytes,n); s_received+=n;
    printf("@gallery offset %lu\n",(unsigned long)s_received);
}
static void commit_file(void)
{
    if (!s_file || s_received!=s_size || s_crc!=s_expected_crc) {
        abort_file(); puts("@gallery error size_crc"); return;
    }
    bool ok=fflush(s_file)==0;
    if (ok) ok=fsync(fileno(s_file))==0;
    if (fclose(s_file)) ok=false;
    s_file=NULL;
    if (ok) {
        char old[208]; snprintf(old,sizeof(old),"%s.previous",s_path);
        struct stat st; bool exists=!stat(s_path,&st);
        if (exists && rename(s_path,old)) ok=false;
        if (ok && rename(s_temp,s_path)) { ok=false; if (exists) rename(old,s_path); }
        else if (ok && exists) unlink(old);
    }
    if (!ok) { unlink(s_temp); puts("@gallery error commit"); return; }
    printf("@gallery saved %lu %08lx\n",(unsigned long)s_size,(unsigned long)s_crc);
}
bool sd_gallery_console(const char *line)
{
    if (!strncmp(line,"gallery_begin=",14)) begin_file(line+14);
    else if (!strncmp(line,"gallery_data=",13)) data_file(line+13);
    else if (!strcmp(line,"gallery_commit")) commit_file();
    else if (!strcmp(line,"gallery_abort")) { abort_file(); puts("@gallery aborted"); }
    else if (!strcmp(line,"gallery_status")) {
        int count,interval,current,portrait;
        photo_rx_gallery_status(&count,&interval,&current,&portrait);
        printf("@gallery status %d %d %d %d\n",count,interval,current,portrait);
    } else if (!strcmp(line,"gallery_show=10")) {
        puts(photo_rx_gallery_start() ? "@gallery showing" : "@gallery error queue");
    } else return false;
    fflush(stdout); return true;
}
