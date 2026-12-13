"""Compile the actual hold classifier without ESP-IDF or a device."""
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]


class OrientationTests(unittest.TestCase):
    def test_holds_and_dead_zones(self):
        source = r'''
#include <assert.h>
#include "orientation_math.h"
int main(void) {
    const int gravity[4][3] = {
        {200, 950, 0}, {950, 200, 0}, {-950, 200, 0}, {200, -950, 0}
    };
    /* Measured pose: normal landscape was incorrectly rendered at 180. */
    assert(orientation_rotation(orientation_classify_sensor(1, -974, -87,
           ORIENT_UPSIDE_DOWN)) == 0);
    assert(orientation_rotation(orientation_classify_sensor(-1, 974, 87,
           ORIENT_LANDSCAPE)) == 180);
    /* The portrait mapping must retain its existing direction. */
    assert(orientation_rotation(orientation_classify_sensor(-974, 1, -87,
           ORIENT_LANDSCAPE)) == 270);
    assert(orientation_rotation(orientation_classify_sensor(974, 1, -87,
           ORIENT_LANDSCAPE)) == 90);
    for (int old = 0; old < 4; ++old) {
        for (int hold = 0; hold < 4; ++hold)
            assert(orientation_classify(gravity[hold][0], gravity[hold][1],
                                       gravity[hold][2], old) == (orient_t)hold);
        assert(orientation_classify(650, 650, 0, old) == (orient_t)old);
        assert(orientation_classify(10, 30, 990, old) == (orient_t)old);
        assert(orientation_classify(0, 0, 0, old) == (orient_t)old);
        assert(orientation_classify(20, 40, 0, old) == (orient_t)old);
        assert(orientation_classify(700, 500, 200, old) == ORIENT_PORTRAIT_A);
        assert(orientation_classify(500, 700, 200, old) == ORIENT_LANDSCAPE);
    }
}
'''
        with tempfile.TemporaryDirectory() as d:
            path = pathlib.Path(d)
            (path / "test.c").write_text(source)
            subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "main"),
                            str(path / "test.c"), "-o", str(path / "test")], check=True)
            subprocess.run([str(path / "test")], check=True)


if __name__ == "__main__":
    unittest.main()
