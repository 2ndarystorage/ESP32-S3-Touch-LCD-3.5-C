"""Check the actual board hook against the schematic's EXIO7 amplifier enable."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class AmplifierPowerTest(unittest.TestCase):
    def test_p7_enable_preserves_other_outputs(self):
        board = (ROOT / "components/muse/boards/board_waveshare_s3_lcd_35.c").read_text()
        start = board.index("static void audio_power(")
        end = board.index("/* One ES8311", start)
        source = r'''
#include <stdbool.h>
#include <stdint.h>
#include <assert.h>
#define ESP_OK 0
#define EXP_PA_EN (1 << 7)
#define EXP_REG_OUT 1
#define TAG "test"
#define ESP_LOGE(...) ((void)0)
typedef int esp_err_t;
static int s_exp;
static uint8_t output = 2;
static int fail_read, writes;
static int reg_read(int dev, int reg, uint8_t *value) {
    (void)dev; (void)reg; *value = output; return fail_read;
}
static int reg_write(int dev, int reg, uint8_t value) {
    (void)dev; (void)reg; output = value; writes++; return 0;
}
'''.replace('#define EXP_PA_EN (1 << 7)',
            next(line for line in board.splitlines() if line.startswith('#define EXP_PA_EN'))) + board[start:end] + r'''
int main(void) {
    audio_power(true); assert(output == 0x82);
    audio_power(false); assert(output == 2);
    output = 0x6e; audio_power(true); assert(output == 0xee);
    audio_power(false); assert(output == 0x6e);
    fail_read = 1;
    int before = writes;
    audio_power(true); assert(writes == before);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "amp.c"
            path.write_text(source)
            subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", str(path),
                            "-o", str(path.with_suffix(""))], check=True)
            subprocess.run([str(path.with_suffix(""))], check=True)


if __name__ == "__main__":
    unittest.main()
