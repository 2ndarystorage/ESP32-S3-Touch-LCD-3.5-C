"""OTA slot protection, image guards, browser integrity, and USB migration ordering."""
from pathlib import Path
import contextlib
import hashlib
import importlib.util
import io
import json
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from unittest.mock import patch

ROOT=Path(__file__).resolve().parents[1]
TOOLS=ROOT.parent/'waveshare-3.5-unified/tools'
sys.path.insert(0,str(TOOLS))
import ota_update
import ota_bootstrap


def firmware():
    data=bytearray(1024)
    data[0]=0xE9;data[1]=1
    struct.pack_into('<H',data,12,9)
    struct.pack_into('<I',data,32,0xABCD5432)
    data[48:54]=b'1.3.17';data[80:91]=b'muse-gadget'
    data[176:208]=bytes(range(32))
    data[400:400+len(ota_update.MARKER)]=ota_update.MARKER
    return bytes(data)


def table(entries):
    payload=b''.join(struct.pack('<HBBII16sI',0x50AA,kind,subtype,address,size,name.encode(),0)
                     for name,kind,subtype,address,size in entries)
    return (payload+b'\xeb\xeb'+b'\xff'*14+hashlib.md5(payload).digest()).ljust(3072,b'\xff')


class OtaPolicyTests(unittest.TestCase):
    def test_actual_c_policy(self):
        with tempfile.TemporaryDirectory() as directory:
            path=Path(directory)/'policy.c'
            path.write_text('''#include <assert.h>
#include <string.h>
#include "waveshare_ota_policy.h"
int main(void) {
 assert(ws35_ota_target(0)==2 && ws35_ota_target(2)==0);
 assert(ws35_ota_target(1)==-1 && ws35_ota_target(-1)==-1);
 assert(ws35_ota_slot_matches(0,0x20000,0x400000));
 assert(ws35_ota_slot_matches(2,0xBE0000,0x400000));
 assert(!ws35_ota_slot_matches(1,0x420000,0x340000));
 assert(!ws35_ota_slot_matches(2,0xBE0000,0x340000));
 assert(!ws35_ota_slot_matches(0,0x420000,0x400000));
 const unsigned char marker[]=WS35_OTA_MARKER;
 for (unsigned split=0;split<sizeof(marker)-1;split++) {
   size_t matched=0;
   assert(!ws35_ota_marker_feed(&matched,marker,split));
   assert(ws35_ota_marker_feed(&matched,marker+split,sizeof(marker)-1-split));
 }
 unsigned char bad[sizeof(marker)]; memcpy(bad,marker,sizeof(marker)); bad[7]='X';
 size_t matched=0;assert(!ws35_ota_marker_feed(&matched,bad,sizeof(bad)-1));
 assert(!ws35_ota_health(true,true,true,29999999,1000,0));
 assert(!ws35_ota_health(true,true,true,30000000,99,0));
 assert(!ws35_ota_health(false,true,true,30000000,1000,0));
 assert(!ws35_ota_health(true,false,true,30000000,1000,0));
 assert(!ws35_ota_health(true,true,false,30000000,1000,0));
 assert(ws35_ota_health(true,true,true,30000000,100,0));
 assert(!ws35_ota_health(true,true,true,30000000,100,1001));
 unsigned char prefix[288]={0}; prefix[0]=0xE9;prefix[1]=1;prefix[12]=9;
 prefix[32]=0x32;prefix[33]=0x54;prefix[34]=0xCD;prefix[35]=0xAB;
 memcpy(prefix+80,"muse-gadget",12);
 assert(ws35_ota_image_prefix(prefix,sizeof(prefix)));
 assert(!ws35_ota_image_prefix(prefix,287));
 prefix[12]=0;assert(!ws35_ota_image_prefix(prefix,sizeof(prefix)));prefix[12]=9;
 prefix[80]='X';assert(!ws35_ota_image_prefix(prefix,sizeof(prefix)));
 unsigned char sha[32]; const char *token="0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
 assert(ws35_ota_sha_parse(token,sha));assert(sha[0]==1 && sha[31]==0xef);
 assert(!ws35_ota_sha_parse("abc",sha));
 assert(ws35_ota_secret_equal(token,token));
 assert(!ws35_ota_secret_equal(token,"1123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"));
 assert(!ws35_ota_secret_equal("", ""));
}
''')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(ROOT/'main'),str(path),'-o',str(path.with_suffix(''))],check=True)
            subprocess.run([str(path.with_suffix(''))],check=True)

    @unittest.skipUnless(shutil.which('node'),'requires Node for browser JavaScript')
    def test_browser_sha256_and_image_preflight(self):
        script=ROOT/'main/waveshare_ota_web.js'
        with tempfile.TemporaryDirectory() as directory:
            binary=Path(directory)/'firmware.bin';binary.write_bytes(firmware())
            test='''const assert=require('node:assert/strict'),crypto=require('node:crypto'),fs=require('node:fs');
const {sha256Bytes,imageInfo}=require(process.argv[1]);
for(const b of [Buffer.alloc(0),Buffer.from('abc'),Buffer.alloc(1000000,97),Buffer.from(Array.from({length:4097},(_,i)=>i%256))])
 assert.equal(sha256Bytes(b),crypto.createHash('sha256').update(b).digest('hex'));
const data=fs.readFileSync(process.argv[2]);assert.equal(imageInfo(data).version,'1.3.17');
const bad=Buffer.from(data);bad[12]=0;assert.throws(()=>imageInfo(bad));
const other=Buffer.from(data);other.fill(0,400,460);assert.throws(()=>imageInfo(other));
'''
            subprocess.run(['node','-e',test,str(script),str(binary)],check=True)


class BootstrapTests(unittest.TestCase):
    def test_layout_preserves_all_original_regions(self):
        old=table(ota_bootstrap.OLD_LAYOUT)
        new=table(ota_bootstrap.OLD_LAYOUT+[ota_bootstrap.NEW_SLOT])
        ota_bootstrap.validate_tables(old,new)
        altered=list(ota_bootstrap.OLD_LAYOUT)
        altered[4]=('ota_1',0,17,0x420000,0x300000)
        with self.assertRaises(ValueError):ota_bootstrap.validate_tables(old,table(altered+[ota_bootstrap.NEW_SLOT]))
        corrupt=bytearray(new);corrupt[50]^=1
        with self.assertRaises(ValueError):ota_bootstrap.partitions(corrupt)
        previous_end=0
        for _,_,_,address,size in ota_bootstrap.partitions(new):
            self.assertGreaterEqual(address,previous_end)
            previous_end=address+size
        self.assertEqual(previous_end,0xFE0000)
        self.assertLessEqual(previous_end,0x1000000)

    def test_installer_backups_first_and_keeps_slot0_bootable_during_migration(self):
        calls=[]
        with tempfile.TemporaryDirectory() as directory:
            folder=Path(directory);binary=folder/'app.bin';binary.write_bytes(firmware())
            replacement=folder/'partition.bin';replacement.write_bytes(table(ota_bootstrap.OLD_LAYOUT+[ota_bootstrap.NEW_SLOT]))
            old=bytearray(b'\xff'*0x1000000)
            old[0x8000:0x8C00]=table(ota_bootstrap.OLD_LAYOUT)
            old[0x9000:0x9010]=b'private settings'
            old[0x20000:0x20120]=firmware()[:288]
            def run(command,**kwargs):
                calls.append(command)
                if 'read-flash' in command:Path(command[-1]).write_bytes(old)
                return subprocess.CompletedProcess(command,0)
            with patch.object(ota_bootstrap,'require_gadget'),patch.object(ota_bootstrap.subprocess,'check_output',return_value='MAC: AA:BB:CC:DD:EE:FF\n'),patch.object(ota_bootstrap.subprocess,'run',side_effect=run),contextlib.redirect_stdout(io.StringIO()):
                ota_bootstrap.install('/dev/fake','AA:BB:CC:DD:EE:FF',binary,replacement,folder/'backup')
            self.assertIn('read-flash',calls[0])
            writes=[c for c in calls if 'write-flash' in c]
            self.assertEqual([c[-2] for c in writes],['0x20000','0x15000','0x8000'])
            self.assertEqual(Path(writes[1][-1]).read_bytes(),b'\xff'*0x2000)
            self.assertEqual(len(list((folder/'backup').rglob('before-ota-full-16MB.bin'))),1)

    def test_wrong_mac_never_writes_flash(self):
        with tempfile.TemporaryDirectory() as directory:
            folder=Path(directory);binary=folder/'app.bin';binary.write_bytes(firmware())
            replacement=folder/'partition.bin';replacement.write_bytes(table(ota_bootstrap.OLD_LAYOUT+[ota_bootstrap.NEW_SLOT]))
            with patch.object(ota_bootstrap,'require_gadget'),patch.object(ota_bootstrap.subprocess,'check_output',return_value='MAC: 11:22:33:44:55:66\n'),patch.object(ota_bootstrap.subprocess,'run') as run:
                with self.assertRaises(ValueError):ota_bootstrap.install('/dev/fake','AA:BB:CC:DD:EE:FF',binary,replacement,folder/'backup')
                run.assert_not_called()


class OtaClientTests(unittest.TestCase):
    def setUp(self):
        self.posts=[]
        posts=self.posts
        self.state={'model':ota_update.MODEL,'mac':'AA:BB:CC:DD:EE:FF','layout_ready':True,'healthy':True,'pending_verify':False,'busy':False,'max_bytes':0x400000}
        state=self.state
        class Handler(BaseHTTPRequestHandler):
            def log_message(self,*args):pass
            def do_GET(self):
                payload=json.dumps(state).encode();self.send_response(200);self.end_headers();self.wfile.write(payload)
            def do_POST(self):
                body=self.rfile.read(int(self.headers['Content-Length']));posts.append((dict(self.headers),body))
                payload=b'{"ok":true,"restarting":true}';self.send_response(200);self.end_headers();self.wfile.write(payload)
        self.server=ThreadingHTTPServer(('127.0.0.1',0),Handler)
        self.thread=threading.Thread(target=self.server.serve_forever,daemon=True);self.thread.start()
        self.url=f'http://127.0.0.1:{self.server.server_port}'
        self.temp=tempfile.TemporaryDirectory();self.binary=Path(self.temp.name)/'app.bin';self.binary.write_bytes(firmware())
    def tearDown(self):
        self.server.shutdown();self.server.server_close();self.thread.join();self.temp.cleanup()
    def test_upload_is_raw_binary_with_target_token_and_digest(self):
        with contextlib.redirect_stdout(io.StringIO()):ota_update.update(self.url,'AA:BB:CC:DD:EE:FF',self.binary,'a'*64,wait=False)
        self.assertEqual(len(self.posts),1)
        headers,data=self.posts[0];headers={k.lower():v for k,v in headers.items()}
        self.assertEqual(data,firmware())
        self.assertEqual(headers['x-ota-target'],'AA:BB:CC:DD:EE:FF')
        self.assertEqual(headers['x-ota-token'],'a'*64)
        self.assertEqual(headers['x-ota-sha256'],hashlib.sha256(data).hexdigest())
    def test_wrong_device_never_receives_binary(self):
        with self.assertRaises(ValueError):ota_update.update(self.url,'11:22:33:44:55:66',self.binary,'a'*64,wait=False)
        self.assertEqual(self.posts,[])
    def test_wrong_board_file_never_reaches_server(self):
        self.binary.write_bytes(b'wrong device firmware'*100)
        with self.assertRaises(ValueError):ota_update.update(self.url,'AA:BB:CC:DD:EE:FF',self.binary,'a'*64,wait=False)
        self.assertEqual(self.posts,[])
    def test_original_layout_requires_usb_first(self):
        self.state['layout_ready']=False
        with self.assertRaises(RuntimeError):ota_update.update(self.url,'AA:BB:CC:DD:EE:FF',self.binary,'a'*64,wait=False)
        self.assertEqual(self.posts,[])


if __name__=='__main__':unittest.main()
