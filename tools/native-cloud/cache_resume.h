/* SPDX-License-Identifier: MIT
 * Per-song resume checkpoint for a complete offline cache entry.
 *
 * The card is exfatfuse: replacing a file by rename briefly removes the
 * destination.  Keep one fixed, checksummed record and overwrite it in place.
 * A torn or corrupt record is rejected and playback starts from the beginning.
 */
#ifndef ZX300_CACHE_RESUME_H
#define ZX300_CACHE_RESUME_H
#ifndef NCACHE
#define NCACHE "/contents_ext/.astrapod-zx300/cloud"
#endif
#ifndef OFFLINE
#define OFFLINE NCACHE "/offline"
#endif
#define CACHE_RESUME_LEN 17u
#define CACHE_RESUME_MAX_MS 86400000u
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#ifndef O_BINARY
#define O_BINARY 0
#endif

static inline bool cache_resume_id_valid(const char *id) {
 size_t n=id?strlen(id):0;
 return n>0&&n<=18&&strspn(id,"0123456789")==n;
}

static inline bool cache_resume_path(const char *id,char *path,size_t cap) {
 if(!cache_resume_id_valid(id))return false;
 int n=snprintf(path,cap,OFFLINE "/%s.pos",id);
 return n>0&&(size_t)n<cap;
}

static inline unsigned cache_resume_hash(const unsigned char *data,size_t len) {
 uint32_t h=2166136261u;
 for(size_t i=0;i<len;i++){h^=data[i];h*=16777619u;}
 return (h^(h>>16))&0xffffu;
}

static inline int cache_resume_hex(unsigned char c) {
 if(c>='0'&&c<='9')return c-'0';
 if(c>='a'&&c<='f')return c-'a'+10;
 return -1;
}

/* "R1 %08u %04x\n": magic, zero-padded milliseconds and FNV-1a/16 checksum. */
static inline bool cache_resume_parse(const char *record,size_t len,unsigned *position) {
 if(len!=CACHE_RESUME_LEN||memcmp(record,"R1 ",3)||record[11]!=' '||record[16]!='\n')return false;
 unsigned value=0;
 for(unsigned i=3;i<11;i++){
  unsigned char c=(unsigned char)record[i];
  if(c<'0'||c>'9')return false;
  value=value*10u+(unsigned)(c-'0');
 }
 if(value>CACHE_RESUME_MAX_MS)return false;
 unsigned sum=cache_resume_hash((const unsigned char *)record,11);
 for(unsigned i=12;i<16;i++){
  int digit=cache_resume_hex((unsigned char)record[i]);
  if(digit<0||(unsigned)digit!=((sum>>((15-i)*4))&15u))return false;
 }
 if(position)*position=value;
 return true;
}

/* Returns false for absent/corrupt/stale-format data and never changes *position
 * on failure. Callers start at zero rather than failing audio playback. */
static inline bool cache_resume_read(const char *id,unsigned *position) {
 char path[540];
 if(!cache_resume_path(id,path,sizeof(path)))return false;
 int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_BINARY);
 if(fd<0)return false;
 char record[CACHE_RESUME_LEN+1];
 ssize_t n;
 do {n=read(fd,record,sizeof(record));}while(n<0&&errno==EINTR);
 int saved=errno;close(fd);errno=saved;
 unsigned value=0;
 if(n!=(ssize_t)CACHE_RESUME_LEN||!cache_resume_parse(record,(size_t)n,&value))return false;
 if(position)*position=value;
 return true;
}

/* One record write at offset zero, without O_TRUNC or rename: readers never
 * see an unlinked name.  Older/longer stray data is trimmed only afterwards. */
static inline bool cache_resume_write(const char *id,unsigned position) {
 if(position>CACHE_RESUME_MAX_MS)return false;
 char digits[12],path[540];
 if(!cache_resume_path(id,path,sizeof(path)))return false;
 int n=snprintf(digits,sizeof(digits),"R1 %08u",position);
 if(n!=11)return false;
 unsigned sum=cache_resume_hash((const unsigned char *)digits,11);
 char record[CACHE_RESUME_LEN+1];
 n=snprintf(record,sizeof(record),"%s %04x\n",digits,sum);
 if(n!=(int)CACHE_RESUME_LEN)return false;
 int fd=open(path,O_WRONLY|O_CREAT|O_CLOEXEC|O_NOFOLLOW|O_BINARY,0600);
 if(fd<0)return false;
 struct stat st;
 if(fstat(fd,&st)||!S_ISREG(st.st_mode)){close(fd);return false;}
 ssize_t written;
 do {written=write(fd,record,CACHE_RESUME_LEN);}while(written<0&&errno==EINTR);
 bool ok=written==(ssize_t)CACHE_RESUME_LEN;
 if(ok&&st.st_size>0&&st.st_size!=(off_t)CACHE_RESUME_LEN&&ftruncate(fd,(off_t)CACHE_RESUME_LEN))ok=false;
 if(close(fd))ok=false;
 return ok;
}

static inline bool cache_resume_clear(const char *id) {
 char path[540];
 if(!cache_resume_path(id,path,sizeof(path)))return false;
 return unlink(path)==0||errno==ENOENT;
}
#endif
