"""Host tests for fixed-width TF bookmarks and cached-only resume policy."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "tools/native-cloud"


class PlaybackResume(unittest.TestCase):
    def compile_and_run(self, code, td):
        src = Path(td) / "test.c"
        exe = Path(td) / ("test.exe" if os.name == "nt" else "test")
        src.write_text(code, encoding="utf-8")
        cc = shlex.split(os.environ.get("CC", "cc"))
        subprocess.run(cc + [
            "-std=c11", "-D_DEFAULT_SOURCE", "-UNDEBUG", "-O1",
            "-Wall", "-Wextra", "-Werror",
            '-DNCACHE="' + str(td).replace("\\", "/") + '"',
            "-I" + str(SRC), str(src), "-o", str(exe),
        ], check=True, timeout=120)
        subprocess.run([str(exe)], check=True, timeout=90)

    def test_fixed_record_survives_rewrite_and_rejects_damage(self):
        with tempfile.TemporaryDirectory() as td:
            code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define TEST_MKDIR(p) _mkdir(p)
#else
#define TEST_MKDIR(p) mkdir((p),0700)
#endif
#include "cache_resume.h"
static unsigned char *read_all(const char *path, unsigned char *buf, size_t cap, size_t *len){
 FILE *f=fopen(path,"rb");assert(f);*len=fread(buf,1,cap,f);fclose(f);return buf;
}
static void write_all(const char *path, const unsigned char *buf, size_t len){
 FILE *f=fopen(path,"wb");assert(f);assert(fwrite(buf,1,len,f)==len);fclose(f);
}
int main(void){
 char path[540],path2[540],dir[540];
 unsigned pos=777;
 assert(!cache_resume_id_valid("")&&!cache_resume_id_valid("../123")&&!cache_resume_id_valid("123\n"));
 assert(!cache_resume_id_valid("1234567890123456789")&&cache_resume_id_valid("123456789012345678"));
 assert(!cache_resume_write("123",4000)); /* OFFLINE directory does not exist yet. */
 assert(TEST_MKDIR(OFFLINE)==0||errno==EEXIST);
 assert(!cache_resume_read("42",&pos)&&pos==777); /* Missing file leaves output untouched. */
 assert(cache_resume_write("607084607",180250));
 assert(cache_resume_path("607084607",path,sizeof(path)));
 struct stat st;assert(!stat(path,&st)&&st.st_size==(off_t)CACHE_RESUME_LEN);
 unsigned char raw[64];size_t n=0;read_all(path,raw,sizeof(raw),&n);
 assert(n==17&&raw[0]=='R'&&raw[1]=='1'&&raw[2]==' '&&raw[11]==' '&&raw[16]=='\n');
 assert(raw[3]=='0'&&raw[4]=='0'&&raw[5]=='1'&&raw[6]=='8'&&raw[7]=='0'&&raw[8]=='2'&&raw[9]=='5'&&raw[10]=='0');
 for(size_t i=0;i<n;i++)assert(raw[i]!=0&&raw[i]!='\r');
 unsigned parsed=0;assert(cache_resume_parse((const char*)raw,n,&parsed)&&parsed==180250);
 assert(cache_resume_read("607084607",&pos)&&pos==180250);
 /* Rewrites of different widths never leave tail bytes from an older value. */
 assert(cache_resume_write("607084607",CACHE_RESUME_MAX_MS));
 assert(!stat(path,&st)&&st.st_size==17);read_all(path,raw,sizeof(raw),&n);
 assert(cache_resume_read("607084607",&pos)&&pos==CACHE_RESUME_MAX_MS);
 assert(cache_resume_write("607084607",3500));
 assert(!stat(path,&st)&&st.st_size==17);read_all(path,raw,sizeof(raw),&n);
 assert(cache_resume_read("607084607",&pos)&&pos==3500);
 assert(!cache_resume_write("607084607",CACHE_RESUME_MAX_MS+1));
 assert(cache_resume_read("607084607",&pos)&&pos==3500);
 /* A flipped payload digit must fail the checksum. */
 assert(raw[3]=='0'&&raw[4]=='0');raw[4]='1';write_all(path,raw,n);
 pos=555;assert(!cache_resume_read("607084607",&pos)&&pos==555);
 /* Truncated and overlong data are rejected, then one rewrite repairs it. */
 write_all(path,raw,13);assert(!cache_resume_read("607084607",&pos)&&pos==555);
 assert(cache_resume_write("607084607",42000));
 assert(cache_resume_read("607084607",&pos)&&pos==42000);
 read_all(path,raw,sizeof(raw),&n);assert(n==17&&raw[16]=='\n');
 {FILE *f=fopen(path,"ab");assert(f);assert(fwrite("X",1,1,f)==1);fclose(f);}
 assert(!stat(path,&st)&&st.st_size==18);
 pos=555;assert(!cache_resume_read("607084607",&pos)&&pos==555);
 assert(cache_resume_write("607084607",43000));
 assert(!stat(path,&st)&&st.st_size==17);
 assert(cache_resume_read("607084607",&pos)&&pos==43000);
 /* The only new entry is the fixed .pos sidecar (no .next/part/rename churn). */
 assert(snprintf(dir,sizeof(dir),OFFLINE)==(int)strlen(dir));
 DIR *d=opendir(dir);assert(d);int names=0;struct dirent *e;
 while((e=readdir(d))){if(!strcmp(e->d_name,".")||!strcmp(e->d_name,".."))continue;
  assert(!strcmp(e->d_name,"607084607.pos"));names++;}
 closedir(d);assert(names==1);
 assert(snprintf(path2,sizeof(path2),"%s.next",path)>0);
 assert(access(path2,F_OK)!=0);
 for(size_t i=0;i<17;i++)assert(raw[i]!=0);
 assert(cache_resume_clear("607084607"));
 assert(cache_resume_clear("607084607")); /* idempotent */
 pos=999;assert(!cache_resume_read("607084607",&pos)&&pos==999);
 puts("PASS: fixed 17-byte TF bookmark write/read/checksum/repair/clear");
 return 0;
}
'''
            # Include dirent for the directory-entry assertion.
            code = code.replace('#include <sys/stat.h>\n', '#include <sys/stat.h>\n#include <dirent.h>\n')
            self.compile_and_run(code, td)

    def test_only_complete_cached_song_saves_and_restores(self):
        with tempfile.TemporaryDirectory() as td:
            code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define TEST_MKDIR(p) _mkdir(p)
#else
#define TEST_MKDIR(p) mkdir((p),0700)
#endif
#include "cache_resume.h"
typedef int cJSON;
static cJSON fake_song;
static const char *fake_id="42";
static int fake_duration;
static uint64_t fake_now;
static struct {
 bool offline,ended,decoder_error,stream_failed,transport_lost,paused,waiting,buffering,active;
 unsigned elapsed,start_seek;
} native={.active=true};
static uint64_t now(void){return fake_now;}
static cJSON *native_song(void){return &fake_song;}
static int nint(cJSON *song,const char *key){(void)song;assert(!strcmp(key,"duration"));return fake_duration;}
static const char *nstr(cJSON *song,const char *key){(void)song;assert(!strcmp(key,"id"));return fake_id;}
#include "playback_resume.h"
static bool exists(unsigned *ms){
 char path[540];assert(cache_resume_path(fake_id,path,sizeof(path)));
 struct stat st;if(stat(path,&st))return false;assert(st.st_size==17);
 if(ms)assert(cache_resume_read(fake_id,ms));
 return true;
}
static void fresh_mark(void){
 resume_mark.id[0]=0;resume_mark.position=0;resume_mark.attempt_at=0;
}
static void reset(void){
 fresh_mark();
 native.offline=native.ended=native.decoder_error=native.stream_failed=native.transport_lost=false;
 native.paused=native.waiting=native.buffering=false;
 native.active=true;native.elapsed=native.start_seek=0;
 fake_duration=240000;fake_now=100000;
}
int main(void){
 assert(TEST_MKDIR(OFFLINE)==0||errno==EEXIST);
 reset();
 /* Thresholds: not near the beginning or the final three seconds. */
 assert(!native_resume_position_valid(2999,240000));
 assert(native_resume_position_valid(3000,240000));
 assert(native_resume_position_valid(236999,240000));
 assert(!native_resume_position_valid(237000,240000));
 assert(!native_resume_position_valid(240000,240000));
 assert(!native_resume_position_valid(50000,0));
 /* A fully cached song restores and primes the decoder seek. */
 assert(cache_resume_write("42",180250));
 native.offline=true;native_resume_restore("42");
 assert(native.elapsed==180250&&native.start_seek==180250);
 /* The same sidecar must never be read for a streaming song. */
 reset();native_resume_restore("42");
 assert(!native.elapsed&&!native.start_seek);
 /* Streaming/uncached songs never create or update a bookmark, even on stop. */
 reset();assert(cache_resume_clear("42"));native.elapsed=60000;
 assert(!native_resume_commit(true));assert(!exists(NULL));
 /* A stale/corrupt bookmark is cleared, not applied. */
 reset();assert(cache_resume_write("42",1000));native.offline=true;native_resume_restore("42");
 assert(!native.elapsed&&!native.start_seek&&!exists(NULL));
 reset();assert(cache_resume_write("42",238000));native.offline=true;native_resume_restore("42");
 assert(!native.elapsed&&!native.start_seek&&!exists(NULL));
 /* Missing duration never guesses or destroys the bookmark. */
 reset();assert(cache_resume_write("42",60000));native.offline=true;fake_duration=0;native_resume_restore("42");
 assert(!native.elapsed&&!native.start_seek&&exists(NULL));
 /* Completed cached songs save while playing at a throttled cadence. */
 reset();native.offline=true;native.elapsed=50000;
 assert(native_resume_commit(false));unsigned got=0;assert(exists(&got)&&got==50000);
 fake_now+=500;native.elapsed=50500;assert(!native_resume_commit(false));
 fake_now+=1500;assert(native_resume_commit(false));assert(exists(&got)&&got==50500);
 /* Pausing/stopping/seeking commits immediately and pauses periodic writes. */
 fake_now+=100;native.elapsed=51000;native.paused=true;assert(!native_resume_commit(false));
 assert(native_resume_commit(true));assert(exists(&got)&&got==51000);
 fake_now+=10000;assert(!native_resume_commit(false));assert(exists(&got)&&got==51000);
 /* A clean natural EOF removes the bookmark and stop/close must not revive it. */
 native.paused=false;native.elapsed=239900;native.ended=true;
 native_resume_forget();assert(!exists(NULL));
 assert(!native_resume_commit(true));assert(!exists(NULL));
 /* Output/decoder failure still checkpoints for a later manual retry. */
 native.ended=true;native.decoder_error=true;native.elapsed=70000;
 assert(native_resume_commit(true));assert(exists(&got)&&got==70000);
 /* Uncached songs cannot remove or observe a cached song's bookmark. */
 native.offline=false;native.ended=false;native.decoder_error=false;
 native_resume_forget();assert(exists(&got)&&got==70000);
 /* Re-entering cached mode with a fresh natural finish clears it. */
 native.offline=true;native_resume_forget();assert(!exists(NULL));
 puts("PASS: cached-only restore/save/EOF/stream isolation/interval/threshold");
 return 0;
}
'''
            self.compile_and_run(code, td)

    def test_resume_is_wired_only_into_offline_playback_and_cache_removal(self):
        service = (SRC / "playback_service.h").read_text(encoding="utf-8")
        engine = (SRC / "playback_engine.h").read_text(encoding="utf-8")
        recovery = (SRC / "playback_recovery.h").read_text(encoding="utf-8")
        cache = (SRC / "cache.h").read_text(encoding="utf-8")
        delete = (SRC / "cache_delete.h").read_text(encoding="utf-8")
        resume = (SRC / "playback_resume.h").read_text(encoding="utf-8")
        header = (SRC / "cache_resume.h").read_text(encoding="utf-8")
        self.assertIn('if(native.offline){native_drop_prefetch();', service)
        self.assertIn("native_resume_restore(id);", service.split("if(native.offline){native_drop_prefetch();", 1)[1].splitlines()[0])
        self.assertIn("native_resume_commit(false);", service.split("static void native_save_tick(void){", 1)[1].splitlines()[1])
        self.assertIn("native_stop_audio(void){\n native_resume_commit(true);", recovery)
        self.assertIn("native_resume_forget();", engine)
        self.assertIn("native_resume_commit(true);", service.split("native.paused=!native.paused;decoder_control", 1)[1].splitlines()[1])
        self.assertIn("native_resume_forget();", service.split("if(native.offline){", 2)[2].split("}", 1)[0])
        self.assertIn("native_resume_commit(true);", service.split("if(native.offline){", 2)[2].split("}", 1)[0])
        # Streaming inputs can never reach the save hook.
        commit = resume.split("static inline bool native_resume_commit", 1)[1]
        self.assertIn("if(!native.active||!native.offline)return false;", commit)
        self.assertNotIn("cache_resume_write", service)
        self.assertNotIn("cache_resume_read", service)
        # Cache ownership, replacement and explicit deletion cover the sidecar.
        self.assertIn('cache_filename(n,".pos",id)', cache)
        self.assertIn("if(ok)cache_resume_clear(id);", cache)
        self.assertIn('OFFLINE "/%s.pos"', delete)
        self.assertIn("int a=unlink(state),b=unlink(record),c=unlink(position);", delete)
        # Fixed record, in-place write, no rename/O_TRUNC on the hot path.
        self.assertIn("CACHE_RESUME_LEN 17u", header)
        self.assertIn("O_WRONLY|O_CREAT|O_CLOEXEC|O_NOFOLLOW|O_BINARY", header)
        self.assertNotIn("O_WRONLY|O_CREAT|O_TRUNC", header)
        self.assertNotIn("rename(", header)


if __name__ == "__main__":
    unittest.main()
