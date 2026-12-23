from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class VoicevoxTests(unittest.TestCase):
    def compile_run(self, source):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            file = folder / 'test.c'
            file.write_text(source)
            binary = folder / 'test'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(ROOT / 'main'), str(file), '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)

    def test_nemo_style_ids_and_invalid_values(self):
        self.compile_run(r'''
#include <assert.h>
#include "voicevox_policy.h"
int main(void) {
 int n=-1;
 assert(voicevox_speaker_parse("10005",&n) && n==10005);
 assert(voicevox_speaker_parse("2147483647",&n) && n==INT_MAX);
 assert(voicevox_speaker_parse("0",&n) && n==0);
 const char *bad[]={NULL,"","-1","2147483648","999999999999999999999999999999","3.5","3x"};
 for(unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);++i) {
  n=123;assert(!voicevox_speaker_parse(bad[i],&n) && n==123);
 }
}
''')

    def test_actual_wav_playback_reports_failure_and_resamples(self):
        source = (ROOT / 'main/voicevox.c').read_text()
        section = source[source.index('typedef struct {\n    const uint8_t *pcm;'):
                         source.index('/* Sentence splitting.')]
        self.compile_run(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define MUSE_AUDIO_RATE 16000
#define MUSE_AUDIO_CHUNK 2
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define ESP_OK 0
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
static bool busy,alloc_fail;
static int calls,fail_call=-1;
static size_t written;
static int16_t samples[16];
static bool conversation_active(void) {return busy;}
static void *heap_caps_malloc(size_t n,int caps) {(void)caps;return alloc_fail?NULL:malloc(n);}
static int muse_audio_write(const int16_t *p,size_t n) {
 if(calls++==fail_call) return -1;
 memcpy(samples+written,p,n*2);written+=n;return 0;
}
''' + section + r'''
static void reset(void) {busy=alloc_fail=false;calls=0;fail_call=-1;written=0;}
int main(void) {
 wav_t parsed;unsigned char bad[44]={0};assert(!wav_parse(bad,sizeof(bad),&parsed));
 int16_t pcm[]={0,100,200,300,400,500};
 wav_t w={.pcm=(const uint8_t*)pcm,.pcm_bytes=sizeof(pcm),.rate=24000,.channels=1};
 reset();assert(wav_play(&w) && written==4);
 assert(samples[0]==0 && samples[1]==150 && samples[2]==300 && samples[3]==450);
 reset();fail_call=1;assert(!wav_play(&w) && written==2);
 reset();busy=true;assert(!wav_play(&w) && written==0);
 reset();alloc_fail=true;assert(!wav_play(&w) && written==0);
 reset();w.pcm_bytes=0;assert(!wav_play(&w) && written==0);
}
''')


if __name__ == '__main__':
    unittest.main()
