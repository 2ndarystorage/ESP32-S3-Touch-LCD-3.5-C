"""Camera mount correction and exact pixel maps for all four orientations."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class CameraImageTests(unittest.TestCase):
    def test_rotation_and_pixel_coordinates(self):
        with tempfile.TemporaryDirectory() as folder:
            p = Path(folder) / 'image.c'
            p.write_text('''#include <assert.h>
#include "camera_image.h"
int main(void) {
    assert(camera_image_rotation(0) == 90);
    assert(camera_image_rotation(90) == 0);
    assert(camera_image_rotation(180) == 270);
    assert(camera_image_rotation(270) == 180);
    const int expected[4][6]={{1,2,3,4,5,6},{5,3,1,6,4,2},{6,5,4,3,2,1},{2,4,6,1,3,5}};
    for(int q=0;q<4;q++) {
        int out[6]={0};
        for(int y=0;y<3;y++) for(int x=0;x<2;x++) {
            int ox,oy; camera_image_point(x,y,2,3,q*90,&ox,&oy);
            int w=q%2?3:2, h=q%2?2:3;
            assert(ox>=0 && ox<w && oy>=0 && oy<h);
            out[oy*w+ox]=y*2+x+1;
        }
        for(int i=0;i<6;i++) assert(out[i]==expected[q][i]);
    }
}
''')
            subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'main'),
                            str(p), '-o', str(p.with_suffix(''))], check=True)
            subprocess.run([str(p.with_suffix(''))], check=True)


if __name__ == '__main__':
    unittest.main()
