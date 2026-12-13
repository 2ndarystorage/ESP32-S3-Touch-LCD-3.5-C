"""Exercise the actual firmware AVI writer with real JPEGs and PCM via ffprobe."""
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which('ffmpeg') and shutil.which('ffprobe'), 'requires ffmpeg')
class CameraAviTests(unittest.TestCase):
    def test_interleaved_video_audio_and_video_only(self):
        with tempfile.TemporaryDirectory() as temp:
            d = Path(temp)
            subprocess.run(['ffmpeg', '-v', 'error', '-f', 'lavfi', '-i',
                            'testsrc=size=640x480:rate=10', '-frames:v', '1',
                            str(d / 'frame.jpg')], check=True)
            (d / 'test.c').write_text(r'''
#include <assert.h>
#include <stdlib.h>
#include "camera_avi.h"
int main(void) {
    FILE *j=fopen("frame.jpg","rb"); assert(j);
    fseek(j,0,SEEK_END); long n=ftell(j); rewind(j);
    unsigned char *p=malloc(n); assert(fread(p,1,n,j)==(size_t)n); fclose(j);
    for(int audio=0;audio<2;audio++) {
        FILE *f=fopen(audio?"audio.avi":"video.avi","w+b"), *idx=tmpfile();
        camera_avi_t a; assert(camera_avi_begin(&a,f,idx,640,480,audio?16000:0));
        short pcm[1600]; for(int k=0;k<1600;k++) pcm[k]=(k%40<20)?1000:-1000;
        assert(!camera_avi_finish(&a,1)); /* no frames must not become a valid movie */
        for(int i=0;i<20;i++) {
            assert(camera_avi_video(&a,p,n));
            if(audio) assert(camera_avi_audio(&a,pcm,sizeof(pcm)));
        }
        assert(camera_avi_finish(&a,2000000)); fclose(f); fclose(idx);
    }
    free(p);
}
''')
            subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'main'),
                            str(d / 'test.c'), str(ROOT / 'main/camera_avi.c'), '-o', str(d / 'test')], check=True)
            subprocess.run([str(d / 'test')], cwd=d, check=True)
            for name, audio in [('video.avi', False), ('audio.avi', True)]:
                data = json.loads(subprocess.check_output(['ffprobe', '-v', 'error', '-count_frames',
                                    '-show_streams', '-show_format', '-of', 'json', str(d / name)]))
                video = data['streams'][0]
                self.assertEqual(video['codec_name'], 'mjpeg')
                self.assertEqual((video['width'], video['height']), (640, 480))
                self.assertEqual(int(video['nb_read_frames']), 20)
                self.assertAlmostEqual(float(video['duration']), 2.0, places=3)
                self.assertEqual(len(data['streams']), 2 if audio else 1)
                if audio:
                    pcm = data['streams'][1]
                    self.assertEqual(pcm['codec_name'], 'pcm_s16le')
                    self.assertEqual(pcm['sample_rate'], '16000')
                    self.assertEqual(pcm['channels'], 1)
                    self.assertEqual(int(pcm['nb_frames']), 32000)
                subprocess.run(['ffmpeg', '-v', 'error', '-i', str(d / name), '-f', 'null', '-'], check=True)


if __name__ == '__main__':
    unittest.main()
