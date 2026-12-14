"""USB imports must stay inside their gallery directory and accepted file types."""
from pathlib import Path
import subprocess,tempfile,unittest
ROOT=Path(__file__).resolve().parents[1]
class GalleryNameTests(unittest.TestCase):
 def test_actual_import_path_guard(self):
  source=(ROOT/'main/sd_gallery.c').read_text()
  start=source.index('static bool safe_name(')
  end=source.index('\nstatic bool existing_matches(',start)
  code='''#include <assert.h>
#include <stdbool.h>
#include <string.h>
#include <ctype.h>
#define NAME_MAXIMUM 120
'''+source[start:end]+'''
int main(void) {
 assert(safe_name("catalog.tsv")); assert(safe_name("kinako-10__photo_1234abcd.jpg"));
 assert(!safe_name("../image.jpg")); assert(!safe_name("a/../image.jpg"));
 assert(!safe_name("/image.jpg")); assert(!safe_name("a\\\\image.jpg"));
 assert(!safe_name(".hidden.jpg")); assert(!safe_name("firmware.bin"));
 assert(!safe_name("photo.jpg.part")); assert(!safe_name("photo\\t.jpg"));
 char long_name[130]; memset(long_name,'a',sizeof(long_name)); long_name[129]=0;
 assert(!safe_name(long_name));
}
'''
  with tempfile.TemporaryDirectory() as folder:
   p=Path(folder)/'name.c';p.write_text(code)
   subprocess.run(['cc','-Wall','-Wextra','-Werror',str(p),'-o',str(p.with_suffix(''))],check=True)
   subprocess.run([str(p.with_suffix(''))],check=True)
if __name__=='__main__':unittest.main()
