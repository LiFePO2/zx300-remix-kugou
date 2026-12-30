"""Keep the Kugou cache and saved-song defaults on the microSD mount."""
import unittest
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
OLD_CACHE = "/contents/.astrapod-zx300/cloud"
OLD_MUSIC = "/contents/MUSIC"
NEW_CACHE = "/contents_ext/.astrapod-zx300/cloud"
NEW_MUSIC = "/contents_ext/MUSIC"


class KugouTfCacheDefaults(unittest.TestCase):
    def read(self, name):
        return (ROOT / name).read_text(encoding="utf-8")

    def test_launcher_and_player_share_tf_roots(self):
        service = self.read("tools/native-cloud/service.h")
        self.assertIn('#define NCACHE "' + NEW_CACHE + '"', service)
        self.assertIn('#define NETEASE_MUSIC_ROOT "' + NEW_MUSIC + '"', service)
        player = self.read("tools/native-cloud/player.c")
        self.assertIn('#define OFFLINE "' + NEW_CACHE + '/offline"', player)
        self.assertIn('#define NETEASE_MUSIC_ROOT "' + NEW_MUSIC + '"', player)
        self.assertIn('prefix="' + NEW_CACHE + '/stream-"', player)
        self.assertNotIn(OLD_CACHE, service + player)
        self.assertNotIn(OLD_MUSIC, service + player)

    def test_worker_requires_mounted_tf_before_creating_cache(self):
        worker = self.read("tools/pan/cloud_music.c")
        self.assertIn('#define CACHE "' + NEW_CACHE + '"', worker)
        self.assertIn("root.st_dev!=ext.st_dev", worker)
        self.assertIn("cache_storage_mounted()", worker)
        self.assertIn('"error=tf_card_not_mounted', worker)
        self.assertIn('mkdir("/contents_ext/.astrapod-zx300",0700)', worker)
        self.assertNotIn(OLD_CACHE, worker)
        self.assertNotIn('mkdir("' + OLD_MUSIC, worker)

    def test_stream_state_uses_in_place_record_for_exfat(self):
        worker = self.read("tools/pan/cloud_music.c")
        self.assertIn("#define STREAM_STATE_LEN 29u", worker)
        self.assertIn("record[used]=' ';", worker)
        self.assertIn("record[sizeof(record)-1]='\\n'", worker)
        self.assertIn("open(stream_state,O_WRONLY|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600)", worker)
        self.assertNotIn("rename(tmp,stream_state)", worker)
        self.assertNotIn('snprintf(tmp,sizeof(tmp),"%s.next",stream_state)', worker)
        player = self.read("tools/native-cloud/player.c")
        self.assertIn("for(unsigned attempt=0;attempt<8;attempt++)", player)
        self.assertIn("usleep(10000)", player)

    @unittest.skipUnless(shutil.which("cc"), "host C compiler unavailable")
    def test_fixed_width_state_record_is_rust_parser_safe(self):
        """Compile the exact record formatting and assert only ASCII spaces."""
        source = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
int main(int argc,char **argv){
 (void)argc;
#ifdef _WIN32
 _setmode(_fileno(stdout),_O_BINARY);
#endif
 char record[29];memset(record,' ',sizeof(record));
 unsigned long available=strtoul(argv[1],0,10),total=strtoul(argv[2],0,10);
 int status=atoi(argv[3]);
 int used=snprintf(record,sizeof(record),"%lu %lu %d",available,total,status);
 if(used<=0||(size_t)used>=sizeof(record)-1)return 2;
 record[used]=' ';
 record[sizeof(record)-1]='\n';
 for(int i=0;i<28;i++)if(record[i]!=' '&&record[i]!='-'&&(record[i]<'0'||record[i]>'9'))return 3;
 unsigned long a,b;int c;
 if(sscanf(record,"%lu %lu %d",&a,&b,&c)!=3||a!=available||b!=total||c!=status)return 4;
 /* Rust publication(): line <32 bytes, ASCII whitespace split, 3 exact tokens. */
 fwrite(record,1,sizeof(record),stdout);return 0;
}'''
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "record.c"
            exe = Path(td) / ("record.exe" if __import__("os").name == "nt" else "record")
            src.write_text(source, encoding="ascii")
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)], check=True)
            for a, b, status in [(0, 1, 0), (65536, 3498590, 0), (3225677, 3225677, 1), (3225677, 3225677, -1)]:
                out = subprocess.run([str(exe), str(a), str(b), str(status)], capture_output=True, check=True).stdout
                self.assertEqual(len(out), 29)
                self.assertNotIn(b"\0", out)
                self.assertEqual(out[-1:], b"\n")
                tokens = out.split(b"\n")[0].split()
                self.assertEqual(tokens, [str(a).encode(), str(b).encode(), str(status).encode()])
                self.assertLess(len(out.split(b"\n")[0]), 32)

    def test_launcher_prepares_only_mounted_tf(self):
        launcher = self.read("tools/zx300_launcher.c")
        self.assertIn("prepare_tf_cache_dirs", launcher)
        self.assertIn('stat("/contents_ext", &ext)', launcher)
        self.assertIn('mkdir("/contents_ext/.astrapod-zx300/cloud", 0700)', launcher)
        self.assertIn('mkdir("/contents_ext/MUSIC", 0700)', launcher)

    def test_shell_and_payload_use_tf_cache(self):
        ctl = self.read("tools/pan/networkctl.sh")
        self.assertIn('grep -q " /contents_ext " /proc/mounts', ctl)
        self.assertIn("mkdir -p " + NEW_CACHE, ctl)
        run = self.read("tools/zx300_run.sh")
        self.assertIn(NEW_CACHE + "/stream-[0-9]*-[0-9]*.mp3", run)
        self.assertIn("test -d " + NEW_MUSIC, run)
        pack = self.read("scripts/package_first_install.py")
        self.assertIn("'root/CloudMusic':'" + NEW_CACHE + "'", pack)
        self.assertIn("m.linkname=links[n]", pack)
        qml = self.read("resources/sony-cloud/NativeCloud.qml")
        self.assertIn("TF 卡 MUSIC/Kugou", qml)
        self.assertNotIn("完整歌曲保存在 MUSIC/Kugou", qml)


if __name__ == "__main__":
    unittest.main()
