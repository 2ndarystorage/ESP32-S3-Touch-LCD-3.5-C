"""Gravity-derived roll, wrap smoothing, and bounded fixed-point image rotation."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT = Path(__file__).resolve().parents[1]

class PhotoLevelTests(unittest.TestCase):
    def test_gravity_and_pixel_rotation(self):
        with tempfile.TemporaryDirectory() as folder:
            p = Path(folder) / 'level.c'
            p.write_text('''#include <assert.h>
#include <string.h>
#include "photo_level_math.h"
int main(void) {
    float a;
    assert(photo_level_gravity(0,-1000,0,&a) && fabsf(a)<.01f);
    assert(photo_level_gravity(-500,-866,0,&a) && fabsf(a+30.f)<.1f);
    assert(photo_level_gravity(707,-707,0,&a) && fabsf(a-45.f)<.1f);
    assert(photo_level_gravity(1000,0,0,&a) && fabsf(a-90.f)<.1f);
    assert(!photo_level_gravity(20,30,999,&a)); /* flat: preserve previous angle */
    assert(!photo_level_gravity(0,-2000,0,&a)); /* shock, not a valid tilt */
    assert(fabsf(photo_level_filter(179.f,-179.f)-179.6f)<.01f);
    assert(fabsf(photo_level_filter(-179.f,179.f)+179.6f)<.01f);
    const uint16_t src[]={1,2,3,4,5,6,7,8,9};
    uint16_t out[9];
    photo_level_rotate(src,out,3,3,0); assert(!memcmp(src,out,sizeof(src)));
    photo_level_rotate(src,out,3,3,90);
    const uint16_t cw[]={7,4,1,8,5,2,9,6,3}; assert(!memcmp(cw,out,sizeof(out)));
    photo_level_rotate(src,out,3,3,-90);
    const uint16_t ccw[]={3,6,9,2,5,8,1,4,7}; assert(!memcmp(ccw,out,sizeof(out)));
    uint16_t source[77]; for(int i=0;i<77;i++) source[i]=i+1;
    struct { uint16_t before; uint16_t pixels[77]; uint16_t after; } guard={1234,{0},5678};
    for(int angle=-180;angle<180;angle++) {
        photo_level_rotate(source,guard.pixels,11,7,angle);
        assert(guard.before==1234 && guard.after==5678);
        for(int i=0;i<77;i++) assert(guard.pixels[i]<=77);
    }
}
''')
            subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'main'),
                            str(p), '-o', str(p.with_suffix('')), '-lm'], check=True)
            subprocess.run([str(p.with_suffix(''))], check=True)

if __name__ == '__main__': unittest.main()
