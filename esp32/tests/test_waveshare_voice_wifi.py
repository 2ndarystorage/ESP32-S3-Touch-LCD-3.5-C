"""Board voice mode and scanned-AP authentication compatibility."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class VoiceWifiTests(unittest.TestCase):
    def test_legacy_wpa_is_limited_to_the_selected_scanned_auth_mode(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            (folder / 'esp_wifi_types.h').write_text('''
typedef enum {WIFI_AUTH_OPEN, WIFI_AUTH_WEP, WIFI_AUTH_WPA_PSK,
 WIFI_AUTH_WPA2_PSK, WIFI_AUTH_WPA_WPA2_PSK, WIFI_AUTH_ENTERPRISE,
 WIFI_AUTH_WPA3_PSK, WIFI_AUTH_WPA2_WPA3_PSK, WIFI_AUTH_MAX} wifi_auth_mode_t;
''')
            source = folder / 'auth.c'
            source.write_text('#include <assert.h>\n#include "wifi_auth_policy.h"\n' + '''
int main(void) {
 assert(wifi_auth_threshold(true,WIFI_AUTH_WPA_PSK)==WIFI_AUTH_WPA_PSK);
 for (int mode=0;mode<=WIFI_AUTH_MAX;mode++) {
  assert(wifi_auth_threshold(false,mode)==WIFI_AUTH_OPEN);
  if (mode!=WIFI_AUTH_WPA_PSK)
   assert(wifi_auth_threshold(true,mode)==WIFI_AUTH_WPA2_PSK);
 }
}
''')
            binary = folder / 'auth'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(folder), '-I', str(ROOT / 'main'),
                            str(source), '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)

    def test_push_to_talk_uses_voice_calls_only_on_enabled_supported_boards(self):
        text = (ROOT / 'components/muse/muse_voice.c').read_text()
        function = re.search(r'bool muse_voice_ptt_enabled\(void\)\n\{.*?\n\}', text, re.S).group()
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            for board in ('WAVESHARE_S3_LCD_35', 'M5STACK_STOPWATCH_FAMILY', 'OTHER'):
                for enabled in (0, 1):
                    with self.subTest(board=board, realtime=enabled):
                        supported = board != 'OTHER' and enabled
                        source = folder / 'voice.c'
                        source.write_text('#include <stdbool.h>\n#include <assert.h>\n'
                            + f'#define CONFIG_MUSE_BOARD_{board} 1\n#define CONFIG_MUSE_REALTIME_VOICE {enabled}\n'
                            + 'bool notes; bool muse_settings_voice_notes(void) {return notes;}\n'
                            + function + '\nint main(void) {notes=false;assert(muse_voice_ptt_enabled()=='
                            + str(int(bool(supported)))
                            + ');notes=true;assert(!muse_voice_ptt_enabled());}\n')
                        binary = folder / 'voice'
                        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                                        str(source), '-o', str(binary)], check=True)
                        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    unittest.main()
