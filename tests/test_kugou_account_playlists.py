"""Host tests for Kugou account playlist JSON parsing and session expiry."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "tools" / "pan"


class KugouAccountPlaylists(unittest.TestCase):
    def test_cloud_playlist_parsers(self):
        deps = Path(os.environ.get("CJSON_DIR", ROOT / "build" / "audio-test-deps"))
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)
            code = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "kugou_cloud_playlist.h"
#include "account_session.h"
int main(void){
 const char *lists =
  "{\"status\":1,\"error_code\":0,\"data\":{\"list_count\":4,\"info\":["
  "{\"name\":\"通勤歌单\",\"listid\":10001,\"count\":12,\"type\":0,\"is_def\":0,\"musiclib_id\":0,\"pic\":\"https://imge.kugou.com/{size}/p.jpg\"},"
  "{\"name\":\"收藏歌单\",\"listid\":20001,\"count\":20,\"type\":1,\"is_def\":0,\"list_create_gid\":\"collection_3_9_1_0\",\"list_create_username\":\"作者\"},"
  "{\"name\":\"我喜欢\",\"listid\":30001,\"count\":9,\"type\":0,\"is_def\":2},"
  "{\"name\":\"收藏专辑\",\"listid\":40001,\"count\":30,\"type\":2,\"musiclib_id\":5},"
  "{\"name\":\"bad\",\"listid\":\"x1\",\"count\":1,\"type\":0}"
  "]}}";
 cJSON *j=cJSON_Parse(lists);assert(j);
 struct kua_playlist p[20];unsigned total=0;
 unsigned n=kua_playlists(j,0,20,p,20,&total);
 assert(n==3&&total==3);
 assert(!strcmp(p[0].id,"10001")&&!strcmp(p[0].name,"通勤歌单")&&!strcmp(p[0].kind,"自建歌单")&&p[0].count==12);
 assert(!strcmp(p[1].id,"20001")&&!strcmp(p[1].kind,"收藏歌单")&&!strcmp(p[1].gid,"collection_3_9_1_0"));
 assert(!strcmp(p[2].id,"30001")&&!strcmp(p[2].kind,"我喜欢"));
 struct kua_playlist one[1];total=0;n=kua_playlists(j,1,1,one,1,&total);
 assert(n==1&&total==3&&!strcmp(one[0].id,"20001"));
 cJSON_Delete(j);
 const char *split =
  "{\"status\":1,\"error_code\":0,\"data\":{\"self_list\":[{\"listname\":\"自建旧字段\",\"id\":\"50001\",\"songcount\":7,\"list_type\":0}],"
  "\"collect_list\":[{\"name\":\"合集\",\"listid\":60001,\"count\":8,\"type\":1}]}}";
 j=cJSON_Parse(split);assert(j);n=kua_playlists(j,0,20,p,20,&total);
 assert(n==2&&total==2&&!strcmp(p[0].id,"50001")&&!strcmp(p[0].kind,"自建歌单")&&!strcmp(p[1].id,"60001"));
 cJSON_Delete(j);

 const char *songs =
  "{\"status\":1,\"error_code\":0,\"data\":{\"count\":3,\"info\":["
  "{\"name\":\"示例歌手 - 示例歌曲.mp3\",\"filename\":\"示例歌手 - 示例歌曲.mp3\","
  "\"hash\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"FileHash\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
  "\"HQFileHash\":\"BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB\",\"SQFileHash\":\"cccccccccccccccccccccccccccccccc\","
  "\"ResFileHash\":\"dddddddddddddddddddddddddddddddd\",\"timelen\":231,\"album_audio_id\":987654321,\"audio_id\":456,"
  "\"singerinfo\":[{\"name\":\"示例歌手\"}],\"albuminfo\":{\"id\":123456,\"name\":\"示例专辑\"},"
  "\"cover\":\"http://imge.kugou.com/{size}/cover.jpg\",\"privilege\":10,\"pay_type\":3,\"album_id\":123456},"
  "{\"name\":\"第二歌手 - 第二首.flac\",\"filename\":\"第二歌手 - 第二首.flac\",\"hash\":\"11111111111111111111111111111111\","
  "\"relate_goods\":[{\"hash\":\"22222222222222222222222222222222\",\"bitrate\":320},{\"hash\":\"33333333333333333333333333333333\",\"bitrate\":999}],"
  "\"timelen\":245000,\"album_audio_id\":0,\"audio_id\":777,\"mixsongid\":888,\"singerinfo\":[{\"name\":\"第二歌手\"},{\"name\":\"客座\"}],"
  "\"albuminfo\":{\"id\":555,\"name\":\"第二专辑\"},\"cover\":\"https://evil.example/x.jpg\",\"album_id\":555},"
  "{\"name\":\"无版权\",\"timelen\":1000,\"audio_id\":999,\"singerinfo\":[],\"cover\":\"\"}"
  "]}}";
 j=cJSON_Parse(songs);assert(j);
 struct kua_song s[20];total=0;n=kua_songs(j,0,s,20,&total);
 assert(n==2&&total==3);
 assert(!strcmp(s[0].id,"987654321")&&!strcmp(s[0].name,"示例歌曲")&&!strcmp(s[0].artist,"示例歌手"));
 assert(!strcmp(s[0].album,"示例专辑")&&!strcmp(s[0].album_id,"123456")&&s[0].duration_ms==231000);
 assert(!strcmp(s[0].hash,"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
 assert(!strcmp(s[0].hash320,"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"));
 assert(!strcmp(s[0].hashflac,"cccccccccccccccccccccccccccccccc"));
 assert(!strcmp(s[0].hashhigh,"dddddddddddddddddddddddddddddddd"));
 assert(!strcmp(s[0].cover,"https://imge.kugou.com/480/cover.jpg"));
 assert(s[0].privilege==10&&s[0].paytype==3);
 assert(!strcmp(s[1].id,"777")&&!strcmp(s[1].name,"第二首")&&!strcmp(s[1].artist,"第二歌手/客座"));
 assert(!strcmp(s[1].hash320,"22222222222222222222222222222222"));
 assert(!strcmp(s[1].hashflac,"33333333333333333333333333333333"));
 assert(s[1].duration_ms==245000&&s[1].cover[0]==0);
 cJSON_Delete(j);
 const char *other =
  "{\"status\":1,\"error_code\":0,\"data\":{\"list_info\":{\"count\":1},\"songs\":["
  "{\"filename\":\"歌手A - 曲名.mp3\",\"hash\":\"44444444444444444444444444444444\",\"timelen\":180000,\"album_audio_id\":1234,"
  "\"singerinfo\":[{\"name\":\"歌手A\"}],\"trans_param\":{\"union_cover\":\"https://imge.kugou.com/{size}/u.jpg\"}}]}}";
 j=cJSON_Parse(other);assert(j);total=0;n=kua_songs(j,0,s,20,&total);
 assert(n==1&&total==1&&!strcmp(s[0].id,"1234")&&!strcmp(s[0].name,"曲名")&&!strcmp(s[0].artist,"歌手A"));
 assert(!strcmp(s[0].cover,"https://imge.kugou.com/480/u.jpg"));
 cJSON_Delete(j);

 struct account_session a={.saved=true,.expired=false};
 char tok[8];assert(!account_token_file("/nonexistent-account-file",tok,sizeof(tok),false));
 account_result(&a,"my-playlist",false,"","error=account_playlist_unavailable");assert(!a.expired);
 account_result(&a,"my-playlist",false,"","error=login_required");assert(a.expired);
 struct account_session b={.saved=false,.expired=false};
 account_result(&b,"my-playlists",false,"","error=login_required");assert(!b.expired);
 puts("PASS: account playlist list/song JSON, filtering, hashes, and expiry mapping");
 return 0;
}
'''
            (p / "test.c").write_text(code, encoding="utf-8")
            src = p / "cJSON.c"
            src.write_bytes((deps / "cJSON.c").read_bytes())
            (p / "cJSON.h").write_bytes((deps / "cJSON.h").read_bytes())
            exe = p / ("test.exe" if os.name == "nt" else "test")
            cmd = shlex.split(os.environ.get("CC", "cc")) + [
                "-std=c11", "-O1", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                "-Wno-misleading-indentation",
                "-I" + str(p), "-I" + str(SRC), "-I" + str(ROOT / "tools" / "native-cloud"),
                str(p / "test.c"), str(src), "-o", str(exe),
            ]
            subprocess.run(cmd, check=True, timeout=120)
            subprocess.run([str(exe)], check=True, timeout=30)


if __name__ == "__main__":
    unittest.main()
