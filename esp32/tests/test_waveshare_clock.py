"""RTC calendar validation and JST rollover, using the firmware helpers."""
import datetime
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def run_c(source):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "clock.c"
        path.write_text(source)
        subprocess.run(["cc", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra", "-Werror",
                        "-I", str(ROOT / "main"), "-I", str(ROOT / "components/muse"),
                        str(path), "-o", str(path.with_suffix(""))], check=True)
        subprocess.run([str(path.with_suffix(""))], check=True)


class ClockTests(unittest.TestCase):
    def test_jst_date_weekday_and_midnight(self):
        utc = datetime.timezone.utc
        cases = [(datetime.datetime(2026, 12, 12, 14, 59, tzinfo=utc), "12月12日(土) 23:59"),
                 (datetime.datetime(2026, 12, 12, 15, 0, tzinfo=utc), "12月13日(日) 00:00"),
                 (datetime.datetime(2028, 2, 28, 15, 0, tzinfo=utc), "2月29日(火) 00:00"),
                 (datetime.datetime(2026, 12, 31, 15, 0, tzinfo=utc), "1月1日(金) 00:00")]
        checks = "\n".join(f'assert(muse_clock_format({int(t.timestamp())}LL, text, sizeof(text)));'
                           f'assert(!strcmp(text, "{expected}"));' for t, expected in cases)
        run_c('''#include <assert.h>
#include <string.h>
#include <stdlib.h>
#include "muse_clock_format.h"
int main(void) {
    char text[48];
    setenv("TZ", "America/Los_Angeles", 1); tzset();
    assert(!muse_clock_format(0, text, sizeof(text)));
    assert(!strcmp(text, "--月--日(-) --:--"));
''' + checks + '\n}\n')

    def test_rtc_bcd_and_calendar(self):
        epoch = int(datetime.datetime(2026, 12, 12, 12, 34, 56,
                                     tzinfo=datetime.timezone.utc).timestamp())
        run_c('''#include <assert.h>
#include "pcf85063_calendar.h"
int main(void) {
    int64_t epoch;
    uint8_t r[] = {0x56, 0x34, 0x12, 0x12, 6, 0x12, 0x26};
    assert(pcf85063_decode(r, &epoch));
''' + f'assert(epoch == {epoch}LL);' + '''
    r[0] |= 0x80; assert(!pcf85063_decode(r, &epoch)); r[0] &= 0x7f;
    r[1] = 0x6a; assert(!pcf85063_decode(r, &epoch)); r[1] = 0;
    r[3] = 0x29; r[5] = 2; r[6] = 0x26;
    assert(!pcf85063_decode(r, &epoch));
    r[6] = 0x28; assert(pcf85063_decode(r, &epoch));
    r[5] = 0; assert(!pcf85063_decode(r, &epoch));
}
''')


if __name__ == "__main__":
    unittest.main()
