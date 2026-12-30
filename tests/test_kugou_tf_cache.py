"""Keep the Kugou cache and saved-song defaults on the microSD mount."""
import unittest
from pathlib import Path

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
        self.assertIn("record[sizeof(record)-1]='\\n'", worker)
        self.assertIn("open(stream_state,O_WRONLY|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600)", worker)
        self.assertNotIn("rename(tmp,stream_state)", worker)
        self.assertNotIn('snprintf(tmp,sizeof(tmp),"%s.next",stream_state)', worker)
        player = self.read("tools/native-cloud/player.c")
        self.assertIn("for(unsigned attempt=0;attempt<8;attempt++)", player)
        self.assertIn("usleep(10000)", player)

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
