"""The same orientation predicate used when the SD catalogue is rebuilt."""
from pathlib import Path
import subprocess,tempfile,unittest
ROOT=Path(__file__).resolve().parents[1]
class GalleryImageTests(unittest.TestCase):
 def test_landscape_portrait_and_invalid_sizes(self):
  with tempfile.TemporaryDirectory() as folder:
   p=Path(folder)/'gallery.c'
   p.write_text('''#include <assert.h>
#include "gallery_image.h"
int main(void) {
 assert(gallery_image_matches(480,274,false));
 assert(!gallery_image_matches(480,274,true));
 assert(gallery_image_matches(274,480,true));
 assert(!gallery_image_matches(274,480,false));
 assert(!gallery_image_matches(320,320,true));
 assert(!gallery_image_matches(320,320,false));
 assert(!gallery_image_matches(0,320,true));
 assert(!gallery_image_matches(480,0,false));
}
''')
   subprocess.run(['cc','-Wall','-Wextra','-Werror','-I',str(ROOT/'main'),str(p),'-o',str(p.with_suffix(''))],check=True)
   subprocess.run([str(p.with_suffix(''))],check=True)
if __name__=='__main__':unittest.main()
