/* SPDX-License-Identifier: MIT
 * Kugou Music catalog/cache worker for ZX300.
 *
 * This file keeps the local CLI/JSON contract of the former NetEase worker so
 * the launcher, playback engine, cache and QML layer do not need a second
 * protocol. It talks only to first-party Kugou HTTPS endpoints:
 *   - gateway.kugou.com signed "android" API (search/charts/new songs/profile)
 *   - trackercdn.kugou.com v5/url signed playback URL resolver
 *   - userservice.kugou.com device registration (dfid)
 *   - login-user.kugou.com QR login
 *   - lyrics.kugou.com LRC download
 * The account token never leaves the player's private account directory.
 * No password is captured; no third-party resolver/proxy is used.
 */
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#ifdef _WIN32
#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <io.h>
#include <direct.h>
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_DIRECTORY
#define O_DIRECTORY 0
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 0
#endif
#ifndef lstat
#define lstat stat
#endif
#ifndef sleep_ms
#endif
static int cloud_fsync(int fd){return _commit(fd);}
#define fsync cloud_fsync
#define geteuid() ((uid_t)0)
static int cloud_mkdir(const char *p,int mode){(void)mode;return _mkdir(p);}
#define mkdir(p,m) cloud_mkdir((p),(m))
/* Windows CRT rename() does not replace an existing destination. The POSIX
 * targets (ZX300 Linux) do; only host builds need the replace semantics. */
static int cloud_rename(const char *oldpath,const char *newpath){
    return MoveFileExA(oldpath,newpath,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)?0:-1;
}
#define rename(a,b) cloud_rename((a),(b))
#endif
#include <curl/curl.h>
#include "cJSON.h"
#include "../native-cloud/artwork_file.h"
#include "network_time.h"
#include <math.h>
#include <mbedtls/md5.h>
#include <mbedtls/version.h>
#if MBEDTLS_VERSION_MAJOR < 3
#define mbedtls_md5 mbedtls_md5_ret
#define mbedtls_md5_starts mbedtls_md5_starts_ret
#define mbedtls_md5_update mbedtls_md5_update_ret
#define mbedtls_md5_finish mbedtls_md5_finish_ret
#endif
#include <mbedtls/aes.h>
#include <mbedtls/base64.h>
#include <mbedtls/pk.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include "../native-cloud/quality.h"
#include <mbedtls/platform.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <sys/file.h>
#include <sys/statvfs.h>
#endif
#ifndef CLOUD_HOST_TEST
#include <sys/prctl.h>
#include "pan_download_socket.h"
#endif
#include <time.h>
#include <unistd.h>
#include <signal.h>
#include <stdbool.h>
#include <strings.h>
#include "kugou_cloud_playlist.h"

#ifndef ROOT
#define ROOT "/tmp/zx300-pan-r22"
#endif
#ifndef CACHE
#define CACHE "/contents_ext/.astrapod-zx300/cloud"
#endif
#ifndef ACCOUNT
#define ACCOUNT "/data/rockbox-zx300/cloud-account"
#endif
#define META_MAX (512u * 1024u)
#define AUDIO_MAX CLOUD_AUDIO_MAX
#ifndef CLOUD_HOST_TEST
/* The default working cache and saved-song library live on the microSD card
 * (Sony maps the primary card slot to /contents_ext).  Never create a cache
 * tree on the rootfs mountpoint when the card is absent or unmounted. */
static bool cache_storage_mounted(void){
    struct stat root,ext;
    return !stat("/",&root)&&!stat("/contents_ext",&ext)&&root.st_dev!=ext.st_dev;
}
#endif
/* First-party Kugou protocol constants (mirroring the public client). */
#define KG_GATEWAY "https://gateway.kugou.com"
#define KG_APPID 1005
#define KG_CLIENTVER 20489
#define KG_SRCAPPID 2919
#define KG_UA "Android15-1070-11083-46-0-DiscoveryDRADProtocol-wifi"
#define KG_SALT_ANDROID "OIlwieks28dk2k092lksi2UIkp"
#define KG_SALT_WEB "NVPh5oo715z5DIWAeQlhMDsWXXQV4hwt"
#define KG_SIGNKEY "57ae12eb6890223e355ccfcb74edf70d"
static const char kg_rsa_public[] =
 "-----BEGIN PUBLIC KEY-----\n"
 "MIGfMA0GCSqGSIb3DQEBAQUAA4GNADCBiQKBgQDIAG7QOELSYoIJvTFJhMpe1s/gbjDJX51HBNnEl5HXqTW6lQ7LC8jr9fWZTwusknp+sVGzwd40MwP6U5yDE27M/X1+UR4tvOGOqp94TJtQ1EPnWGWXngpeIW5GxoQGao1rmYWAu6oi1z9XkChrsUdC6DJE5E221wf/4WLFxwAtRQIDAQAB\n"
 "-----END PUBLIC KEY-----\n";

static volatile sig_atomic_t cancelled;
static void stop_request(int sig){(void)sig;cancelled=1;}
static int transfer(void *p,curl_off_t dt,curl_off_t dn,curl_off_t ut,curl_off_t un)
{(void)p;(void)dt;(void)dn;(void)ut;(void)un;return cancelled?1:0;}
static int ui_mode, stream_mode;
static const char *request_post;
static int request_is_post;
static struct curl_slist *request_headers;
static const char *request_user_agent;
static const char *request_referer;
static bool last_download_retryable;
static char stream_path[560], stream_state[600];
static size_t stream_total, stream_ready_at;
static int stream_announced, stream_flac;
static mbedtls_ctr_drbg_context kg_drbg;
static mbedtls_entropy_context kg_entropy;
static int kg_rng_ready;
static const char *err = "request_failed";

/* ------------------------------------------------------------------ */
/* Small allocation / string helpers                                   */
/* ------------------------------------------------------------------ */
static char *xstrdup(const char *s){
    if(!s)return NULL;
    size_t n=strlen(s)+1;char *p=malloc(n);if(p)memcpy(p,s,n);return p;
}
static int is_numeric_id(const char *s){
    size_t n=strlen(s);if(!n||n>18)return 0;
    for(size_t i=0;i<n;i++)if(s[i]<'0'||s[i]>'9')return 0;
    return 1;
}
static void lower_copy(char *dst,size_t cap,const char *src){
    if(!cap)return;size_t i=0;
    if(src)for(;src[i]&&i+1<cap;i++)dst[i]=(char)tolower((unsigned char)src[i]);
    dst[i]=0;
}
static int is_hex32(const char *s){
    if(!s||strlen(s)!=32)return 0;
    for(int i=0;i<32;i++)if(!isxdigit((unsigned char)s[i]))return 0;
    return 1;
}
/* Limits shared with native-cloud/account_session.h: a 255-byte token and
 * a 31-digit numeric Kugou userid. */
#define CLOUD_TOKEN_MAX 255
#define CLOUD_USERID_MAX 31
static int valid_token(const char *s){
    if(!s)return 0;size_t n=strlen(s);
    if(n<1||n>CLOUD_TOKEN_MAX)return 0;
    for(size_t i=0;i<n;i++){unsigned char c=(unsigned char)s[i];if(c<0x21||c>0x7e)return 0;}
    return 1;
}
static int valid_userid(const char *s){
    if(!s)return 0;size_t n=strlen(s);
    if(n<1||n>CLOUD_USERID_MAX)return 0;
    int nonzero=0;
    for(size_t i=0;i<n;i++){unsigned char c=(unsigned char)s[i];if(c<'0'||c>'9')return 0;if(c!='0')nonzero=1;}
    return nonzero;
}
/* Lower-case host (optionally with a numeric :port) ending in a Kugou
 * suffix. Rejects userinfo, whitespace/control bytes and subdomain spoofs. */
static int host_allowed(const char *host,size_t hn,const char *suffix){
    if(!hn||hn>200)return 0;
    char b[208];memcpy(b,host,hn);b[hn]=0;
    char *colon=strchr(b,':');
    if(colon){
        if(colon==b||colon[1]==0||strlen(colon+1)>5)return 0;
        for(const char *q=colon+1;*q;q++)if(*q<'0'||*q>'9')return 0;
        *colon=0;hn=strlen(b);
    }
    if(!hn||b[0]=='.'||b[0]=='-')return 0;
    for(size_t i=0;i<hn;i++){unsigned char c=(unsigned char)b[i];
        if(!((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='.'||c=='-'))return 0;}
    size_t sn=strlen(suffix);
    return hn>sn&&!strcmp(b+hn-sn,suffix);
}
static int url_safe_text(const char *s){
    for(const unsigned char *q=(const unsigned char*)s;*q;q++)if(*q<0x21||*q>=0x7f)return 0;
    return 1;
}
static int rng_bytes(unsigned char *out,size_t n){
    if(kg_rng_ready)return mbedtls_ctr_drbg_random(&kg_drbg,out,n)==0;
    int fd=open("/dev/urandom",O_RDONLY);
    if(fd<0)return 0;
    size_t done=0;while(done<n){ssize_t r=read(fd,out+done,n-done);if(r<=0){close(fd);return 0;}done+=(size_t)r;}
    close(fd);return 1;
}
static void md5_str_hex(const char *s,char out[33]){
    unsigned char d[16];mbedtls_md5_context c;mbedtls_md5_init(&c);mbedtls_md5_starts(&c);
    mbedtls_md5_update(&c,(const unsigned char*)s,strlen(s));mbedtls_md5_finish(&c,d);mbedtls_md5_free(&c);
    for(int i=0;i<16;i++)snprintf(out+i*2,3,"%02x",d[i]);
}
static void bigint_decimal(const unsigned char *in,size_t n,char *out,size_t cap){
    unsigned char tmp[40];if(n>sizeof(tmp))n=sizeof(tmp);memcpy(tmp,in,n);
    char rev[80];size_t rn=0,used=n;
    while(used){
        unsigned rem=0;
        for(size_t i=0;i<used;i++){unsigned cur=rem*256u+tmp[i];tmp[i]=(unsigned char)(cur/10u);rem=cur%10u;}
        rev[rn++]=(char)('0'+rem);
        while(used&&tmp[0]==0){memmove(tmp,tmp+1,--used);}
    }
    if(!rn)rev[rn++]='0';
    if(rn>=cap)rn=cap-1;
    for(size_t i=0;i<rn;i++)out[i]=rev[rn-1-i];
    out[rn]=0;
}
static void url_encode(const char *s,char *out,size_t cap){
    static const char hex[]="0123456789ABCDEF";size_t o=0;
    if(!s)s="";
    for(const unsigned char *p=(const unsigned char*)s;*p&&o+4<cap;p++){
        unsigned c=*p;
        if((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'||c=='~')out[o++]=(char)c;
        else if(c==' '&&o+4<cap){out[o++]='%';out[o++]='2';out[o++]='0';}
        else {out[o++]='%';out[o++]=hex[c>>4];out[o++]=hex[c&15];}
    }
    out[o]=0;
}

/* ------------------------------------------------------------------ */
/* Key/value parameter bags                                            */
/* ------------------------------------------------------------------ */
struct kpair{char *k,*v;};
struct kvs{struct kpair *a;size_t n,cap;};
static void kv_free(struct kvs *p){
    if(!p)return;
    for(size_t i=0;i<p->n;i++){free(p->a[i].k);free(p->a[i].v);}
    free(p->a);p->a=NULL;p->n=p->cap=0;
}
static const char *kv_get(const struct kvs *p,const char *k){
    for(size_t i=0;i<p->n;i++)if(!strcmp(p->a[i].k,k))return p->a[i].v;
    return NULL;
}
static int kv_set(struct kvs *p,const char *k,const char *v){
    if(!k)return 0;if(!v)v="";
    for(size_t i=0;i<p->n;i++)if(!strcmp(p->a[i].k,k)){
        char *nv=xstrdup(v);if(!nv)return 0;free(p->a[i].v);p->a[i].v=nv;return 1;
    }
    if(p->n==p->cap){
        size_t nc=p->cap?p->cap*2:16;
        struct kpair *na=realloc(p->a,nc*sizeof(*na));if(!na)return 0;
        p->a=na;p->cap=nc;
    }
    char *nk=xstrdup(k),*nv=xstrdup(v);if(!nk||!nv){free(nk);free(nv);return 0;}
    p->a[p->n].k=nk;p->a[p->n].v=nv;p->n++;return 1;
}
static int kv_num(struct kvs *p,const char *k,long long v){
    char b[32];snprintf(b,sizeof(b),"%lld",v);return kv_set(p,k,b);
}
static const struct kpair *pair_ptr(const void *x){
    return *(const struct kpair *const *)x;
}
static int pair_key_cmp(const void *a,const void *b){
    return strcmp(pair_ptr(a)->k,pair_ptr(b)->k);
}
/* Sorted "k=v" concatenation used by the Kugou MD5 signature. */
static char *kv_signed_join(const struct kvs *p){
    const struct kpair **idx=malloc((p->n?p->n:1)*sizeof(*idx));if(!idx)return NULL;
    for(size_t i=0;i<p->n;i++)idx[i]=&p->a[i];
    qsort(idx,p->n,sizeof(*idx),pair_key_cmp);
    size_t total=1;for(size_t i=0;i<p->n;i++)total+=strlen(idx[i]->k)+1+strlen(idx[i]->v);
    char *out=malloc(total);if(!out){free(idx);return NULL;}
    size_t o=0;
    for(size_t i=0;i<p->n;i++){size_t kn=strlen(idx[i]->k),vn=strlen(idx[i]->v);memcpy(out+o,idx[i]->k,kn);o+=kn;out[o++]='=';memcpy(out+o,idx[i]->v,vn);o+=vn;}
    out[o]=0;free(idx);return out;
}
static char *kv_encode_query(const struct kvs *p){
    const struct kpair **idx=malloc((p->n?p->n:1)*sizeof(*idx));if(!idx)return NULL;
    for(size_t i=0;i<p->n;i++)idx[i]=&p->a[i];
    qsort(idx,p->n,sizeof(*idx),pair_key_cmp);
    size_t cap=16;for(size_t i=0;i<p->n;i++)cap+=(strlen(idx[i]->k)+strlen(idx[i]->v))*3+2;
    char *out=malloc(cap);if(!out){free(idx);return NULL;}
    size_t o=0;out[0]=0;
    for(size_t i=0;i<p->n;i++){
        char ek[256],ev[4096];url_encode(idx[i]->k,ek,sizeof(ek));
        if(strlen(idx[i]->v)>1000){
            char *big=malloc(strlen(idx[i]->v)*3+4);if(!big)continue;url_encode(idx[i]->v,big,strlen(idx[i]->v)*3+3);
            if(i)out[o++]='&';size_t l=strlen(ek);memcpy(out+o,ek,l);o+=l;out[o++]='=';l=strlen(big);memcpy(out+o,big,l);o+=l;free(big);
            continue;
        }
        url_encode(idx[i]->v,ev,sizeof(ev));
        if(i)out[o++]='&';size_t l=strlen(ek);memcpy(out+o,ek,l);o+=l;out[o++]='=';l=strlen(ev);memcpy(out+o,ev,l);o+=l;
    }
    out[o]=0;free(idx);return out;
}
static char *kv_sign(const struct kvs *p,const char *salt,const char *body){
    char *joined=kv_signed_join(p);if(!joined)return NULL;
    size_t sn=strlen(salt),jn=strlen(joined),bn=body?strlen(body):0;
    char *plain=malloc(sn*2+jn+bn+1);if(!plain){free(joined);return NULL;}
    memcpy(plain,salt,sn);memcpy(plain+sn,joined,jn);
    if(bn)memcpy(plain+sn+jn,body,bn);
    memcpy(plain+sn+jn+bn,salt,sn);plain[sn*2+jn+bn]=0;
    char hex[33];md5_str_hex(plain,hex);free(joined);free(plain);
    return xstrdup(hex);
}

/* ------------------------------------------------------------------ */
/* Account storage (private, never USB storage)                        */
/* ------------------------------------------------------------------ */
static int account_ready(void){
    if(mkdir(ACCOUNT,0700)&&errno!=EEXIST)return 0;
#ifndef _WIN32
    struct stat st;
    if(lstat(ACCOUNT,&st)||!S_ISDIR(st.st_mode)||st.st_uid!=geteuid()||(st.st_mode&077))return 0;
#endif
    return 1;
}
static int private_read(const char *name,char *out,size_t cap){
    if(!cap)return 0;out[0]=0;
    char path[256];snprintf(path,sizeof(path),ACCOUNT "/%s",name);
    int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);if(fd<0)return 0;
    ssize_t n=read(fd,out,cap-1);
    if(n<=0){close(fd);out[0]=0;return 0;}
    char extra=0;ssize_t more=read(fd,&extra,1);close(fd);
    if(more>0){out[0]=0;return 0;}
    out[n]=0;while(n>0&&(out[n-1]=='\n'||out[n-1]=='\r'))out[--n]=0;
    return n>0;
}
static int private_write(const char *name,const char *value){
    if(!account_ready())return 0;
    char path[256],tmp[280];snprintf(path,sizeof(path),ACCOUNT "/%s",name);
    snprintf(tmp,sizeof(tmp),ACCOUNT "/%s.new",name);
    int fd=open(tmp,O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW,0600);if(fd<0)return 0;
    size_t n=strlen(value);int ok=write(fd,value,n)==(ssize_t)n&&!fsync(fd);
    if(close(fd))ok=0;
    if(ok&&!rename(tmp,path))return 1;
    unlink(tmp);return 0;
}
static void private_remove(const char *name){
    char path[256];snprintf(path,sizeof(path),ACCOUNT "/%s",name);unlink(path);
}
static const char *account_quality(void){return cloud_quality_or_default(getenv("ZX300_CLOUD_QUALITY"));}

/* Device identity. GUID is a 32-hex md5-like id; MID is its 128-bit value
 * printed in decimal, matching the reference client derivation. */
static int device_guid(char guid[40]){
    if(private_read("guid",guid,40)&&strlen(guid)==32)return 1;
    unsigned char raw[16];if(!rng_bytes(raw,sizeof(raw)))return 0;
    for(int i=0;i<16;i++)snprintf(guid+i*2,3,"%02x",raw[i]);
    return private_write("guid",guid);
}
static int device_mid(const char guid[40],char mid[64]){
    unsigned char raw[16];
    for(int i=0;i<16;i++){char h[3]={guid[i*2],guid[i*2+1],0};raw[i]=(unsigned char)strtoul(h,NULL,16);}
    bigint_decimal(raw,16,mid,64);return mid[0]!=0;
}
static int device_dev(char dev[32]){
    if(private_read("dev",dev,32)&&strlen(dev)>=8)return 1;
    static const char a[]="ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    unsigned char r[16];if(!rng_bytes(r,sizeof(r)))return 0;
    for(int i=0;i<16;i++)dev[i]=a[r[i]%36];dev[16]=0;
    return private_write("dev",dev);
}
static void kg_defaults(struct kvs *p){
    char guid[40]={0},mid[64]={0},dfid[64]={0},token[CLOUD_TOKEN_MAX+1]={0},userid[CLOUD_USERID_MAX+1]={0};
    device_guid(guid);if(guid[0])device_mid(guid,mid);
    if(!private_read("dfid",dfid,sizeof(dfid)))snprintf(dfid,sizeof(dfid),"-");
    kv_set(p,"dfid",dfid);
    kv_set(p,"mid",mid[0]?mid:"-");
    kv_set(p,"uuid","-");
    kv_num(p,"appid",KG_APPID);
    kv_num(p,"clientver",KG_CLIENTVER);
    kv_num(p,"clienttime",(long long)time(NULL));
    if(private_read("token",token,sizeof(token))&&valid_token(token))kv_set(p,"token",token);
    if(private_read("userid",userid,sizeof(userid))&&valid_userid(userid))kv_set(p,"userid",userid);
}

/* ------------------------------------------------------------------ */
/* Crypto helpers (mbedTLS)                                            */
/* ------------------------------------------------------------------ */
static int aes_cbc_encrypt_b64(const char *plain,size_t plain_len,const char *key16,const char *iv16,char *b64,size_t b64cap){
    size_t padded=(plain_len/16+1)*16;
    unsigned char *buf=malloc(padded);if(!buf)return 0;
    memcpy(buf,plain,plain_len);memset(buf+plain_len,(int)(padded-plain_len),padded-plain_len);
    unsigned char iv[16];memcpy(iv,iv16,16);
    mbedtls_aes_context a;mbedtls_aes_init(&a);
    int ok=!mbedtls_aes_setkey_enc(&a,(const unsigned char*)key16,128)&&
           !mbedtls_aes_crypt_cbc(&a,MBEDTLS_AES_ENCRYPT,padded,iv,buf,buf);
    mbedtls_aes_free(&a);
    size_t olen=0;
    if(ok)ok=!mbedtls_base64_encode((unsigned char*)b64,b64cap,&olen,(unsigned char*)buf,padded);
    free(buf);return ok;
}
static int aes_cbc_decrypt_buf(const unsigned char *cipher,size_t cipher_len,const char *key16,const char *iv16,unsigned char *out,size_t outcap,size_t *outlen){
    if(!cipher_len||(cipher_len%16))return 0;
    if(cipher_len>outcap)return 0;
    unsigned char iv[16];memcpy(iv,iv16,16);
    mbedtls_aes_context a;mbedtls_aes_init(&a);
    int ok=!mbedtls_aes_setkey_dec(&a,(const unsigned char*)key16,128)&&
           !mbedtls_aes_crypt_cbc(&a,MBEDTLS_AES_DECRYPT,cipher_len,iv,(unsigned char*)cipher,out);
    mbedtls_aes_free(&a);
    if(!ok)return 0;
    unsigned pad=out[cipher_len-1];
    if(pad<1||pad>16||pad>cipher_len)return 0;
    for(size_t i=0;i<pad;i++)if(out[cipher_len-1-i]!=pad)return 0;
    *outlen=cipher_len-pad;return 1;
}
static int rsa_encrypt_hex(const char *plain,size_t plain_len,char *hex,size_t hexcap){
    if(!kg_rng_ready||hexcap<258)return 0;
    mbedtls_pk_context pk;mbedtls_pk_init(&pk);
    int ok=!mbedtls_pk_parse_public_key(&pk,(const unsigned char*)kg_rsa_public,strlen(kg_rsa_public)+1);
    unsigned char buf[256];size_t olen=0;
    if(ok)ok=!mbedtls_pk_encrypt(&pk,(const unsigned char*)plain,plain_len,buf,&olen,sizeof(buf),mbedtls_ctr_drbg_random,&kg_drbg);
    mbedtls_pk_free(&pk);
    if(!ok||olen<1||olen*2+1>hexcap)return 0;
    for(size_t i=0;i<olen;i++)snprintf(hex+i*2,3,"%02x",buf[i]);
    return 1;
}
static void base64_decode_text(const char *b64,char **out){
    *out=NULL;if(!b64)return;
    size_t n=strlen(b64);size_t cap=n/4*3+4;unsigned char *buf=malloc(cap);if(!buf)return;
    size_t olen=0;int r=mbedtls_base64_decode(buf,cap,&olen,(const unsigned char*)b64,n);
    if(r) {free(buf);return;}
    buf[olen]=0;*out=(char*)buf;
}

/* ------------------------------------------------------------------ */
/* HTTP layer                                                          */
/* ------------------------------------------------------------------ */
struct sink { char *data; size_t size,max; FILE *file; mbedtls_md5_context *md5;
    size_t resume_at,published; uint64_t published_ms; long http_status; bool range_ok,retryable; };
static uint64_t mono_ms(void){
    struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;
}
/* Publish only after fflush: the decoder must never read sparse/unwritten bytes.
 * The TF card uses exfatfuse, whose rename-over-existing briefly unlinks the
 * destination.  The player polls this tiny file during playback and one missing
 * read aborts audio with cache_state.  Update one fixed-width line in place in
 * a single write (space-padded so old bytes cannot leak into a new record);
 * both the C and Rust readers accept leading/trailing ASCII whitespace. */
#define STREAM_STATE_LEN 29u
static int publish_stream(size_t available,int status){
    if(!stream_ready_at&&available>=10){
        unsigned char header[10];FILE *in=fopen(stream_path,"rb");
        if(!in)return 0;
        size_t got=fread(header,1,sizeof(header),in);fclose(in);
        if(got!=sizeof(header))return 0;
        size_t tag=0;
        if(!memcmp(header,"ID3",3)){
            if((header[6]|header[7]|header[8]|header[9])&128)return 0;
            tag=10+((size_t)header[6]<<21)+((size_t)header[7]<<14)+((size_t)header[8]<<7)+header[9];
            if(tag>=stream_total)return 0;
        }
        stream_ready_at=tag+65536;
    }
    char record[STREAM_STATE_LEN];memset(record,' ',sizeof(record));
    int used=snprintf(record,sizeof(record),"%zu %zu %d",available,stream_total,status);
    if(used<=0||(size_t)used>=sizeof(record)-1)return 0;
    record[used]=' '; /* snprintf's NUL is not whitespace to the Rust parser */
    record[sizeof(record)-1]='\n';
    int fd=open(stream_state,O_WRONLY|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);
    if(fd<0)return 0;
    ssize_t written=0;
    while((size_t)written<sizeof(record)){
        ssize_t n=write(fd,record+(size_t)written,sizeof(record)-(size_t)written);
        if(n>0){written+=n;continue;}
        if(n<0&&errno==EINTR)continue;
        close(fd);return 0;
    }
    if(close(fd))return 0;
    if(!stream_announced&&status>=0&&((stream_ready_at&&available>=stream_ready_at)||available==stream_total)){
        const char *name=strrchr(stream_path,'/');
        printf("/CloudMusic/%s\n",name+1);fflush(stdout);stream_announced=1;
    }
    return 1;
}
/* Coalesce small TLS callbacks into disk-backed chunks. */
static int flush_stream(struct sink *s){
    uint64_t now=mono_ms();
    if(s->size!=s->max&&s->size-s->published<65536&&now-s->published_ms<250)return 1;
    if(fflush(s->file)||!publish_stream(s->size,0))return 0;
    s->published=s->size;s->published_ms=now;return 1;
}
/* Validate the response before appending any CDN bytes to a live stream.
 * A server ignoring Range must never concatenate a second audio header. */
static size_t audio_header(char *data,size_t n,size_t m,void *ctx){
    struct sink *s=ctx;if(n&&m>SIZE_MAX/n)return 0;size_t bytes=n*m;
    if(bytes>=256)return bytes;
    char line[256];memcpy(line,data,bytes);line[bytes]=0;
    long status=0;
    if(sscanf(line,"HTTP/%*s %ld",&status)==1){s->http_status=status;s->range_ok=false;}
    else if(!strncasecmp(line,"Content-Range:",14)){
        unsigned long long start,end,total;char extra;
        s->range_ok=sscanf(line+14," bytes %llu-%llu/%llu %c",&start,&end,&total,&extra)==3&&
            start==s->resume_at&&total==s->max&&end==total-1&&start<=end;
    }
    return bytes;
}
static size_t receive(void *data,size_t n,size_t m,void *ctx){
    struct sink *s=ctx;
    if(cancelled)return 0;
    if(s->file&&s->md5&&(s->resume_at?s->http_status!=206||!s->range_ok:s->http_status!=200)){
        err="audio_range_rejected";return 0;
    }
    if(n&&m>SIZE_MAX/n)return 0;
    size_t bytes=n*m;
    if(bytes>s->max-s->size){err="response_too_large";return 0;}
    if(s->file){
        if(fwrite(data,1,bytes,s->file)!=bytes){err="cache_write_failed";return 0;}
        if(s->md5&&mbedtls_md5_update(s->md5,data,bytes))return 0;
    }else{
        char *p=realloc(s->data,s->size+bytes+1);
        if(!p){err="out_of_memory";return 0;}
        s->data=p;memcpy(p+s->size,data,bytes);p[s->size+bytes]=0;
    }
    s->size+=bytes;
    if(stream_mode&&s->file&&s->md5&&!flush_stream(s)){err="stream_publish_failed";return 0;}
    return bytes;
}
static int fetch(const char *url,struct sink *s,long seconds){
    CURL *c=curl_easy_init();if(!c)return 0;
    s->retryable=false;s->resume_at=s->file&&s->md5?s->size:0;s->http_status=0;s->range_ok=false;
    curl_easy_setopt(c,CURLOPT_URL,url);
#ifndef CLOUD_HOST_TEST
    pan_download_socket(c,s->file&&s->md5);
#endif
    if(request_is_post||request_post){
        curl_easy_setopt(c,CURLOPT_POST,1L);
        curl_easy_setopt(c,CURLOPT_POSTFIELDS,request_post?request_post:"");
    }
    if(request_headers)curl_easy_setopt(c,CURLOPT_HTTPHEADER,request_headers);
    curl_easy_setopt(c,CURLOPT_PROXY,"");
    curl_easy_setopt(c,CURLOPT_PROTOCOLS_STR,"https");
    curl_easy_setopt(c,CURLOPT_REDIR_PROTOCOLS_STR,"https");
    curl_easy_setopt(c,CURLOPT_FOLLOWLOCATION,0L);
    curl_easy_setopt(c,CURLOPT_SSL_VERIFYPEER,1L);
    curl_easy_setopt(c,CURLOPT_SSL_VERIFYHOST,2L);
    curl_easy_setopt(c,CURLOPT_CAINFO,ROOT "/ca.pem");
    curl_easy_setopt(c,CURLOPT_IPRESOLVE,CURL_IPRESOLVE_V4);
    curl_easy_setopt(c,CURLOPT_CONNECTTIMEOUT,15L);
    curl_easy_setopt(c,CURLOPT_TIMEOUT,seconds);
    curl_easy_setopt(c,CURLOPT_LOW_SPEED_LIMIT,512L);
    curl_easy_setopt(c,CURLOPT_LOW_SPEED_TIME,20L);
    curl_easy_setopt(c,CURLOPT_MAXFILESIZE_LARGE,(curl_off_t)s->max);
    curl_easy_setopt(c,CURLOPT_NOSIGNAL,1L);
    curl_easy_setopt(c,CURLOPT_NOPROGRESS,0L);
    curl_easy_setopt(c,CURLOPT_XFERINFOFUNCTION,transfer);
    curl_easy_setopt(c,CURLOPT_USERAGENT,request_user_agent?request_user_agent:"ZX300-PAN/0.1");
    if(request_referer)curl_easy_setopt(c,CURLOPT_REFERER,request_referer);
    curl_easy_setopt(c,CURLOPT_WRITEFUNCTION,receive);
    curl_easy_setopt(c,CURLOPT_WRITEDATA,s);
    if(s->file&&s->md5){
        curl_easy_setopt(c,CURLOPT_HEADERFUNCTION,audio_header);
        curl_easy_setopt(c,CURLOPT_HEADERDATA,s);
        if(s->resume_at)curl_easy_setopt(c,CURLOPT_RESUME_FROM_LARGE,(curl_off_t)s->resume_at);
    }
    CURLcode r=curl_easy_perform(c);
    long status=0;curl_easy_getinfo(c,CURLINFO_RESPONSE_CODE,&status);
    bool status_ok=status==(s->resume_at?206:200);
    s->retryable=!cancelled&&(r==CURLE_OPERATION_TIMEDOUT||r==CURLE_COULDNT_CONNECT||
        r==CURLE_COULDNT_RESOLVE_HOST||r==CURLE_INTERFACE_FAILED||r==CURLE_GOT_NOTHING||r==CURLE_SSL_CONNECT_ERROR||
        r==CURLE_RECV_ERROR||r==CURLE_SEND_ERROR||r==CURLE_PARTIAL_FILE||
        ((r==CURLE_OK||r==CURLE_WRITE_ERROR)&&(status==429||status==502||status==503||status==504)));
    last_download_retryable=s->retryable||(s->file&&s->md5&&(status==401||status==403));
    if(r!=CURLE_OK)fprintf(stderr,"transport=%d %s\n",r,curl_easy_strerror(r));
    else if(!status_ok){err="http_status";fprintf(stderr,"http_status=%ld\n",status);}
    curl_easy_cleanup(c);
    return r==CURLE_OK&&status_ok;
}
static int fetch_audio(const char *url,struct sink *s){
    uint64_t deadline=mono_ms()+(stream_flac?1800000u:240000u);
    unsigned attempts=stream_flac?32:5;
    for(unsigned attempt=0;attempt<attempts&&!cancelled;attempt++){
        long left=(long)((deadline-mono_ms())/1000);if(left<=0)break;
        if(fetch(url,s,left))return 1;
        if(!s->retryable||s->size>=s->max||attempt+1==attempts)return 0;
        fprintf(stderr,"audio_download_retry attempt=%u received=%zu total=%zu\n",attempt+1,s->size,s->max);
        for(unsigned i=0;i<(10u<<(attempt<4?attempt:4))&&!cancelled;i++)usleep(100000);
    }
    err=cancelled?"request_cancelled":"audio_download_timeout";return 0;
}

/* ------------------------------------------------------------------ */
/* Signed Kugou API requests                                           */
/* ------------------------------------------------------------------ */
static int method_is_post(const char *method){return !strcasecmp(method,"POST");}
static char *build_url(const char *base,const char *path,const struct kvs *p){
    char *q=kv_encode_query(p);if(!q)return NULL;
    size_t n=strlen(base)+strlen(path)+strlen(q)+2;
    char *u=malloc(n);if(!u){free(q);return NULL;}
    snprintf(u,n,"%s%s%s%s",base,path,q[0]?"?":"",q);
    free(q);return u;
}
static struct curl_slist *kg_headers(const struct kvs *p,const char *router,const char *tid,const char *content_type){
    struct curl_slist *h=NULL;
    const char *dfid=kv_get(p,"dfid"),*mid=kv_get(p,"mid"),*ct=kv_get(p,"clienttime");
    char line[640];
    snprintf(line,sizeof(line),"dfid: %s",dfid?dfid:"-");h=curl_slist_append(h,line);
    snprintf(line,sizeof(line),"clienttime: %s",ct?ct:"0");h=curl_slist_append(h,line);
    snprintf(line,sizeof(line),"mid: %s",mid?mid:"-");h=curl_slist_append(h,line);
    h=curl_slist_append(h,"kg-rc: 1");
    h=curl_slist_append(h,"kg-thash: 5d816a0");
    h=curl_slist_append(h,"kg-rec: 1");
    h=curl_slist_append(h,"kg-rf: B9EDA08A64250DEFFBCADDEE00F8F25F");
    if(router){snprintf(line,sizeof(line),"x-router: %s",router);h=curl_slist_append(h,line);}
    if(tid){snprintf(line,sizeof(line),"kg-tid: %s",tid);h=curl_slist_append(h,line);}
    if(content_type){snprintf(line,sizeof(line),"Content-Type: %s",content_type);h=curl_slist_append(h,line);}
    /* Device cookies accompany every request like the reference client. */
    char guid[40]={0},dev[32]={0},cookie[512];
    device_guid(guid);device_dev(dev);
    snprintf(cookie,sizeof(cookie),"Cookie: dfid=%s; KUGOU_API_GUID=%s; KUGOU_API_MID=%s; KUGOU_API_DEV=%s",
             dfid?dfid:"-",guid,mid?mid:"-",dev);
    h=curl_slist_append(h,cookie);
    return h;
}
/* Adds the Kugou signature to `p` and performs the request. */
static int kg_api(const char *base,const char *path,const char *method,struct kvs *p,
                  const char *body,const char *salt,const char *router,const char *tid,
                  const char *content_type,struct sink *s,long secs){
    char *sig=kv_sign(p,salt,body);if(!sig)return 0;
    if(!kv_set(p,"signature",sig)){free(sig);return 0;}
    free(sig);
    char *url=build_url(base,path,p);if(!url)return 0;
    struct curl_slist *h=kg_headers(p,router,tid,content_type);
    int post=method_is_post(method);
    const char *old_post=request_post;int old_is_post=request_is_post;
    struct curl_slist *old_headers=request_headers;const char *old_ua=request_user_agent,*old_ref=request_referer;
    request_post=post?(body?body:""):NULL;request_is_post=post;
    request_headers=h;request_user_agent=KG_UA;request_referer=NULL;
    int ok=fetch(url,s,secs);
    request_post=old_post;request_is_post=old_is_post;request_headers=old_headers;
    request_user_agent=old_ua;request_referer=old_ref;
    curl_slist_free_all(h);free(url);return ok;
}
static cJSON *parse_reply(struct sink *s){
    if(!s->data)return NULL;
    return cJSON_ParseWithLength(s->data,s->size);
}
static const char *js(const cJSON *o,const char *k){
    const cJSON *v=cJSON_GetObjectItemCaseSensitive(o,k);
    return cJSON_IsString(v)?v->valuestring:NULL;
}
static int jtext(const cJSON *v,char *out,size_t cap){
    if(cJSON_IsString(v)&&v->valuestring){snprintf(out,cap,"%s",v->valuestring);return out[0]!=0;}
    if(cJSON_IsNumber(v)){snprintf(out,cap,"%.0f",v->valuedouble);return 1;}
    return 0;
}
static double jnum(const cJSON *o,const char *k){
    const cJSON *v=cJSON_GetObjectItemCaseSensitive(o,k);
    if(cJSON_IsNumber(v))return v->valuedouble;
    if(cJSON_IsString(v)&&v->valuestring)return strtod(v->valuestring,NULL);
    return 0;
}
static int kg_try_register(void);
static int device_ensure(int register_now){
    char guid[40]={0};
    if(!device_guid(guid))return 0;
    char tmp[64];
    if(private_read("dfid",tmp,sizeof(tmp))&&strlen(tmp)>=8)return 1;
    return register_now?kg_try_register():1;
}

/* Device registration: AES-CBC(device JSON) + RSA({"aes","uid","token"}). */
static int kg_try_register(void){
    char guid[40]={0},mid[64]={0},token[CLOUD_TOKEN_MAX+1]={0},userid[CLOUD_USERID_MAX+1]={0};
    if(!device_guid(guid)||!device_mid(guid,mid))return 0;
    if(!private_read("token",token,sizeof(token))||!valid_token(token))token[0]=0;
    if(!private_read("userid",userid,sizeof(userid))||!valid_userid(userid))userid[0]=0;
    unsigned char rnd[6];if(!rng_bytes(rnd,sizeof(rnd)))return 0;
    static const char alpha[]="0123456789abcdefghijklmnopqrstuvwxyz";
    char seed[8];for(int i=0;i<6;i++)seed[i]=alpha[rnd[i]%36];seed[6]=0;
    char md[33];md5_str_hex(seed,md);
    char key16[17],iv16[17];memcpy(key16,md,16);key16[16]=0;memcpy(iv16,md+16,16);iv16[16]=0;

    cJSON *dev=cJSON_CreateObject();if(!dev)return 0;
    cJSON_AddNumberToObject(dev,"availableRamSize",4983533568.0);
    cJSON_AddNumberToObject(dev,"availableRomSize",48114719);
    cJSON_AddNumberToObject(dev,"availableSDSize",48114717);
    cJSON_AddStringToObject(dev,"basebandVer","");
    cJSON_AddNumberToObject(dev,"batteryLevel",100);
    cJSON_AddNumberToObject(dev,"batteryStatus",3);
    cJSON_AddStringToObject(dev,"brand","Redmi");
    cJSON_AddStringToObject(dev,"buildSerial","unknown");
    cJSON_AddStringToObject(dev,"device","marble");
    cJSON_AddStringToObject(dev,"imei",guid);
    cJSON_AddStringToObject(dev,"imsi","");
    cJSON_AddStringToObject(dev,"manufacturer","Xiaomi");
    cJSON_AddStringToObject(dev,"uuid",guid);
    const char *sensor_keys[]={"accelerometer","gravity","gyroscope","light","magnetic","orientation","pressure","step_counter","temperature"};
    const char *sensor_vals[]={"accelerometerValue","gravityValue","gyroscopeValue","lightValue","magneticValue","orientationValue","pressureValue","step_counterValue","temperatureValue"};
    for(unsigned i=0;i<sizeof(sensor_keys)/sizeof(sensor_keys[0]);i++){
        cJSON_AddBoolToObject(dev,sensor_keys[i],0);
        cJSON_AddStringToObject(dev,sensor_vals[i],"");
    }
    char *devjson=cJSON_PrintUnformatted(dev);cJSON_Delete(dev);if(!devjson)return 0;
    char b64[8192];int ok=aes_cbc_encrypt_b64(devjson,strlen(devjson),key16,iv16,b64,sizeof(b64));free(devjson);
    if(!ok)return 0;

    cJSON *pobj=cJSON_CreateObject();if(!pobj)return 0;
    cJSON_AddStringToObject(pobj,"aes",seed);
    if(userid[0])cJSON_AddNumberToObject(pobj,"uid",strtod(userid,NULL));else cJSON_AddNumberToObject(pobj,"uid",0);
    cJSON_AddStringToObject(pobj,"token",token);
    char *pplain=cJSON_PrintUnformatted(pobj);cJSON_Delete(pobj);if(!pplain)return 0;
    char phex[300];ok=rsa_encrypt_hex(pplain,strlen(pplain),phex,sizeof(phex));free(pplain);
    if(!ok)return 0;

    struct kvs q={0};kg_defaults(&q);kv_num(&q,"part",1);kv_num(&q,"platid",1);kv_set(&q,"p",phex);
    struct sink s={.max=META_MAX};
    ok=kg_api("https://userservice.kugou.com","/risk/v3/r_register_dev","POST",&q,b64,KG_SALT_ANDROID,NULL,NULL,"application/x-www-form-urlencoded",&s,35);
    kv_free(&q);
    if(!ok){free(s.data);return 0;}
    unsigned char plain[8192];size_t plen=0;cJSON *j=NULL;
    if(s.data&&s.data[0]=='{')j=cJSON_ParseWithLength(s.data,s.size);
    else if(aes_cbc_decrypt_buf((const unsigned char*)s.data,s.size,key16,iv16,plain,sizeof(plain),&plen)){
        plain[plen]=0;j=cJSON_ParseWithLength((const char*)plain,plen);
    }
    free(s.data);
    const char *dfid=j?js(cJSON_GetObjectItemCaseSensitive(j,"data"),"dfid"):NULL;
    ok=j&&jnum(j,"status")==1&&dfid&&strlen(dfid)>=8&&private_write("dfid",dfid);
    if(j)cJSON_Delete(j);
    if(!ok)err="device_register_failed";
    return ok;
}

/* ------------------------------------------------------------------ */
/* Song metadata normalisation                                         */
/* ------------------------------------------------------------------ */
struct song_info {
    char id[32],name[256],artist[256],album[256],cover[640];
    char hash[40],hash320[40],hashflac[40],hashhigh[40],hashsuper[40];
    char album_id[32];
    long duration_ms,privilege,paytype;
};
static void copy_field(char *dst,size_t cap,const char *src){
    if(!src)src="";size_t o=0;
    for(const unsigned char *p=(const unsigned char*)src;*p&&o+1<cap;){
        unsigned c=*p;
        if(c<32){p++;continue;}
        dst[o++]=(char)c;p++;
    }
    dst[o]=0;
    while(o&&dst[o-1]==' ')dst[--o]=0;
}
static void normalize_cover(const char *src,char *out,size_t cap){
    out[0]=0;if(!src||!*src||!url_safe_text(src))return;
    const char *rest=NULL;
    if(!strncmp(src,"https://",8))rest=src+8;
    else if(!strncmp(src,"http://",7))rest=src+7;
    else return;
    const char *slash=strchr(rest,'/');if(!slash)return;
    char host[128];size_t hn=(size_t)(slash-rest);if(!hn||hn>=sizeof(host))return;
    for(size_t i=0;i<hn;i++)host[i]=(char)tolower((unsigned char)rest[i]);host[hn]=0;
    if(!host_allowed(host,hn,".kugou.com")&&!host_allowed(host,hn,".kgimg.com"))return;
    char tmp[1024];int tn=snprintf(tmp,sizeof(tmp),"https://%s",rest);
    if(tn<=0||(size_t)tn>=sizeof(tmp))return;
    size_t o=0;
    for(const char *p=tmp;*p&&o+2<cap;){
        if(!strncmp(p,"{size}",6)){const char *rep="480";size_t rn=3;if(o+rn+1>=cap)break;memcpy(out+o,rep,rn);o+=rn;p+=6;}
        else out[o++]=*p++;
    }
    out[o]=0;
}
static void meta_set_hash(struct song_info *si,const char *s,char *dst,size_t cap){
    (void)si;if(is_hex32(s))lower_copy(dst,cap,s);else dst[0]=0;
}
static const cJSON *first_obj(const cJSON *arr){return cJSON_IsArray(arr)?cJSON_GetArrayItem(arr,0):NULL;}
static void fill_from_search(const cJSON *s,struct song_info *si){
    memset(si,0,sizeof(*si));
    jtext(cJSON_GetObjectItemCaseSensitive(s,"ID"),si->id,sizeof(si->id));
    const char *name=js(s,"SongName");if(!name||!*name)name=js(s,"FileName");
    copy_field(si->name,sizeof(si->name),name);
    copy_field(si->artist,sizeof(si->artist),js(s,"SingerName"));
    copy_field(si->album,sizeof(si->album),js(s,"AlbumName"));
    normalize_cover(js(s,"Image"),si->cover,sizeof(si->cover));
    if(!si->cover[0])normalize_cover(js(s,"AlbumImage"),si->cover,sizeof(si->cover));
    si->duration_ms=(long)(jnum(s,"Duration")*1000.0+0.5);
    meta_set_hash(si,js(s,"FileHash"),si->hash,sizeof(si->hash));
    meta_set_hash(si,js(s,"HQFileHash"),si->hash320,sizeof(si->hash320));
    meta_set_hash(si,js(s,"SQFileHash"),si->hashflac,sizeof(si->hashflac));
    meta_set_hash(si,js(s,"ResFileHash"),si->hashhigh,sizeof(si->hashhigh));
    meta_set_hash(si,js(s,"SuperFileHash"),si->hashsuper,sizeof(si->hashsuper));
    jtext(cJSON_GetObjectItemCaseSensitive(s,"AlbumID"),si->album_id,sizeof(si->album_id));
    si->privilege=(long)jnum(s,"Privilege");si->paytype=(long)jnum(s,"PayType");
}
static void fill_from_newsong(const cJSON *s,struct song_info *si){
    memset(si,0,sizeof(*si));
    jtext(cJSON_GetObjectItemCaseSensitive(s,"album_audio_id"),si->id,sizeof(si->id));
    copy_field(si->name,sizeof(si->name),js(s,"songname"));
    const cJSON *author=first_obj(cJSON_GetObjectItemCaseSensitive(s,"authors"));
    const char *an=author?js(author,"author_name"):NULL;
    if(an&&*an)copy_field(si->artist,sizeof(si->artist),an);
    else{const char *fn=js(s,"filename");const char *dash=fn?strstr(fn," - "):NULL;if(dash)copy_field(si->artist,sizeof(si->artist),"");
        if(dash){size_t n=(size_t)(dash-fn);if(n>=sizeof(si->artist))n=sizeof(si->artist)-1;memcpy(si->artist,fn,n);si->artist[n]=0;}}
    copy_field(si->album,sizeof(si->album),js(s,"album_name"));
    const char *cover=js(s,"album_sizable_cover");if(!cover)cover=js(s,"sizable_cover");if(!cover)cover=js(s,"cover");
    normalize_cover(cover,si->cover,sizeof(si->cover));
    si->duration_ms=(long)jnum(s,"timelength");
    const char *h128=js(s,"hash_128");if(!h128)h128=js(s,"hash");
    meta_set_hash(si,h128,si->hash,sizeof(si->hash));
    meta_set_hash(si,js(s,"hash_320"),si->hash320,sizeof(si->hash320));
    meta_set_hash(si,js(s,"hash_flac"),si->hashflac,sizeof(si->hashflac));
    meta_set_hash(si,js(s,"hash_high"),si->hashhigh,sizeof(si->hashhigh));
    meta_set_hash(si,js(s,"hash_super"),si->hashsuper,sizeof(si->hashsuper));
    jtext(cJSON_GetObjectItemCaseSensitive(s,"album_id"),si->album_id,sizeof(si->album_id));
    si->privilege=(long)jnum(s,"privilege_128");si->paytype=(long)jnum(s,"pay_type_128");
}
static void fill_from_rank(const cJSON *s,struct song_info *si){
    memset(si,0,sizeof(*si));
    jtext(cJSON_GetObjectItemCaseSensitive(s,"album_audio_id"),si->id,sizeof(si->id));
    copy_field(si->name,sizeof(si->name),js(s,"songname"));
    const cJSON *author=first_obj(cJSON_GetObjectItemCaseSensitive(s,"authors"));
    const char *an=author?js(author,"author_name"):NULL;if(!an||!*an)an=js(s,"author_name");
    copy_field(si->artist,sizeof(si->artist),an);
    const cJSON *ai=cJSON_GetObjectItemCaseSensitive(s,"audio_info");
    const cJSON *al=cJSON_GetObjectItemCaseSensitive(s,"album_info");
    copy_field(si->album,sizeof(si->album),al?js(al,"album_name"):NULL);
    const char *cover=al?js(al,"sizable_cover"):NULL;
    if(!cover){const cJSON *tp=cJSON_GetObjectItemCaseSensitive(s,"trans_param");if(tp)cover=js(tp,"union_cover");}
    normalize_cover(cover,si->cover,sizeof(si->cover));
    double dur=jnum(ai,"duration_128");if(dur<=0)dur=jnum(ai,"duration_320");if(dur<=0)dur=jnum(ai,"duration_flac");
    si->duration_ms=(long)dur;
    meta_set_hash(si,ai?js(ai,"hash_128"):NULL,si->hash,sizeof(si->hash));
    meta_set_hash(si,ai?js(ai,"hash_320"):NULL,si->hash320,sizeof(si->hash320));
    meta_set_hash(si,ai?js(ai,"hash_flac"):NULL,si->hashflac,sizeof(si->hashflac));
    meta_set_hash(si,ai?js(ai,"hash_high"):NULL,si->hashhigh,sizeof(si->hashhigh));
    meta_set_hash(si,ai?js(ai,"hash_super"):NULL,si->hashsuper,sizeof(si->hashsuper));
    jtext(cJSON_GetObjectItemCaseSensitive(s,"album_id"),si->album_id,sizeof(si->album_id));
    si->privilege=(long)jnum(s,"privilege");if(!si->privilege&&ai)si->privilege=(long)jnum(ai,"privilege_128");
}
static cJSON *song_meta_json(const struct song_info *si){
    cJSON *m=cJSON_CreateObject();if(!m)return NULL;
    cJSON_AddStringToObject(m,"id",si->id);
    cJSON_AddStringToObject(m,"name",si->name);
    cJSON_AddStringToObject(m,"artist",si->artist);
    cJSON_AddStringToObject(m,"album",si->album);
    cJSON *artists=cJSON_AddArrayToObject(m,"artists");
    cJSON *a=cJSON_CreateObject();if(a){cJSON_AddStringToObject(a,"name",si->artist);cJSON_AddItemToArray(artists,a);}
    cJSON *ar=cJSON_AddArrayToObject(m,"ar");
    a=cJSON_CreateObject();if(a){cJSON_AddStringToObject(a,"name",si->artist);cJSON_AddItemToArray(ar,a);}
    cJSON *al=cJSON_AddObjectToObject(m,"al");if(al){cJSON_AddStringToObject(al,"name",si->album);cJSON_AddStringToObject(al,"picUrl",si->cover);}
    cJSON_AddNumberToObject(m,"duration",(double)si->duration_ms);
    cJSON_AddNumberToObject(m,"dt",(double)si->duration_ms);
    cJSON_AddStringToObject(m,"source","kugou");
    cJSON_AddStringToObject(m,"cover",si->cover);
    cJSON *kg=cJSON_AddObjectToObject(m,"kg");
    if(kg){
        cJSON_AddStringToObject(kg,"hash",si->hash);
        cJSON_AddStringToObject(kg,"hash_320",si->hash320);
        cJSON_AddStringToObject(kg,"hash_flac",si->hashflac);
        cJSON_AddStringToObject(kg,"hash_high",si->hashhigh);
        cJSON_AddStringToObject(kg,"hash_super",si->hashsuper);
        cJSON_AddStringToObject(kg,"album_id",si->album_id);
        cJSON_AddStringToObject(kg,"album_audio_id",si->id);
        cJSON_AddNumberToObject(kg,"privilege",si->privilege);
        cJSON_AddNumberToObject(kg,"pay_type",si->paytype);
    }
    return m;
}

/* ------------------------------------------------------------------ */
/* Text file helpers                                                   */
/* ------------------------------------------------------------------ */
static int save_text(const char *id,const char *ext,const char *text){
    char path[256],tmp[256];snprintf(path,sizeof(path),CACHE "/%s.%s",id,ext);
    snprintf(tmp,sizeof(tmp),CACHE "/%s.%s.new",id,ext);
    int fd=open(tmp,O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW|O_NONBLOCK,0600);
    if(fd<0)return 0;
    FILE *f=fdopen(fd,"wb");if(!f){close(fd);return 0;}
    int ok=fwrite(text,1,strlen(text),f)==strlen(text);
    if(fflush(f)||fsync(fileno(f)))ok=0;
    if(fclose(f))ok=0;
    if(ok&&!rename(tmp,path))return 1;
    unlink(tmp);return 0;
}
static cJSON *load_meta(const char *id){
    if(!is_numeric_id(id))return NULL;
    char path[256];snprintf(path,sizeof(path),CACHE "/%s.json",id);
    int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);if(fd<0)return NULL;
    struct stat st;if(fstat(fd,&st)||st.st_size<=0||st.st_size>131072){close(fd);return NULL;}
    char *buf=malloc((size_t)st.st_size+1);if(!buf){close(fd);return NULL;}
    ssize_t n=read(fd,buf,(size_t)st.st_size);close(fd);
    if(n<=0){free(buf);return NULL;}
    buf[n]=0;cJSON *j=cJSON_ParseWithLength(buf,n);free(buf);return j;
}
static int cached_valid(const char *id){
    char path[256],expected[40]={0};snprintf(path,sizeof(path),CACHE "/%s.md5",id);
    FILE *f=fopen(path,"rb");if(!f)return 0;size_t n=fread(expected,1,32,f);fclose(f);if(n!=32)return 0;
    snprintf(path,sizeof(path),CACHE "/%s.mp3",id);f=fopen(path,"rb");if(!f)return 0;
    mbedtls_md5_context md;mbedtls_md5_init(&md);mbedtls_md5_starts(&md);
    unsigned char buf[8192],digest[16];char hex[33];size_t total=0;
    while((n=fread(buf,1,sizeof(buf),f))){total+=n;if(total>AUDIO_MAX||cancelled)break;mbedtls_md5_update(&md,buf,n);}
    int ok=!ferror(f)&&total>0&&total<=AUDIO_MAX&&!cancelled;fclose(f);mbedtls_md5_finish(&md,digest);mbedtls_md5_free(&md);
    for(int i=0;i<16;i++)snprintf(hex+i*2,3,"%02x",digest[i]);
    if(ok&&!strcmp(expected,hex)){printf("/CloudMusic/%s.mp3\n",id);return 1;}return 0;
}
static void field(const char *s){
    if(!s)s="";
    size_t len=strlen(s);if(len>240){len=240;while(len&&((unsigned char)s[len]&0xc0)==0x80)len--;}
    for(size_t i=0;i<len;i++)putchar((unsigned char)s[i]<32?' ':s[i]);
}

/* ------------------------------------------------------------------ */
/* Playback URL resolution                                             */
/* ------------------------------------------------------------------ */
static const char *kg_level_for(const char *code,const char *ext){
    if(!strcmp(code,"high"))return "hires";
    if(!strcmp(code,"flac"))return !strcmp(ext,"flac")?"lossless":"exhigh";
    if(!strcmp(code,"320"))return "exhigh";
    return "standard";
}
struct resolved {
    char url[2048],ext[12],level[16],md5[40],quality_code[12];
    long long size,duration_ms;
};
static int secure_audio_url(const char *src,char *out,size_t cap){
    if(!src||!*src||!url_safe_text(src))return 0;
    const char *rest;
    if(!strncmp(src,"https://",8))rest=src+8;
    else if(!strncmp(src,"http://",7))rest=src+7;
    else return 0;
    const char *slash=strchr(rest,'/');if(!slash)return 0;
    char host[160];size_t hn=(size_t)(slash-rest);if(!hn||hn>=sizeof(host))return 0;
    for(size_t i=0;i<hn;i++)host[i]=(char)tolower((unsigned char)rest[i]);host[hn]=0;
    if(!host_allowed(host,hn,".kugou.com"))return 0;
    int n=snprintf(out,cap,"https://%s",rest);
    return n>0&&(size_t)n<cap;
}
/* Query the v5 URL resolver for one quality. Caller owns returned JSON. */
static cJSON *kg_song_url(const struct song_info *si,const char *hash,const char *code){
    struct kvs p={0};kg_defaults(&p);
    kv_set(&p,"album_id",si->album_id[0]?si->album_id:"0");
    kv_set(&p,"area_code","1");
    kv_set(&p,"hash",hash);
    kv_set(&p,"ssa_flag","is_fromtrack");
    kv_num(&p,"version",11430);
    kv_set(&p,"page_id","151369488");
    kv_set(&p,"quality",code);
    kv_set(&p,"album_audio_id",si->id[0]?si->id:"0");
    kv_set(&p,"behavior","play");
    kv_set(&p,"pid","2");
    kv_num(&p,"cmd",26);
    kv_num(&p,"pidversion",3001);
    kv_num(&p,"IsFreePart",0);
    kv_set(&p,"ppage_id","463467626,350369493,788954147");
    kv_num(&p,"cdnBackup",1);
    kv_set(&p,"module","");
    kv_num(&p,"clientver",11430);
    char keyin[640],keyhex[33];
    const char *mid=kv_get(&p,"mid"),*uid=kv_get(&p,"userid");
    snprintf(keyin,sizeof(keyin),"%s%s%d%s%s",hash,KG_SIGNKEY,KG_APPID,mid?mid:"-",uid?uid:"0");
    md5_str_hex(keyin,keyhex);kv_set(&p,"key",keyhex);
    struct sink s={.max=META_MAX};
    int ok=kg_api(KG_GATEWAY,"/v5/url","GET",&p,NULL,KG_SALT_ANDROID,"trackercdn.kugou.com",NULL,NULL,&s,35);
    kv_free(&p);
    cJSON *j=ok?parse_reply(&s):NULL;free(s.data);return j;
}
static int resolve_song(const struct song_info *si,const char *requested,struct resolved *out){
    memset(out,0,sizeof(*out));out->duration_ms=si->duration_ms;
    const char *codes[4];int n=0;
    int advanced=!strcmp(requested,"hires")||!strcmp(requested,"jyeffect")||!strcmp(requested,"sky")||!strcmp(requested,"jymaster")||!strcmp(requested,"vivid");
    if(advanced||!strcmp(requested,"hires"))codes[n++]="high";
    if(advanced||!strcmp(requested,"lossless"))codes[n++]="flac";
    if(advanced||!strcmp(requested,"lossless")||!strcmp(requested,"exhigh"))codes[n++]="320";
    codes[n++]="128";
    int got_permission=0;
    for(int i=0;i<n;i++){
        if(!si->hash[0])continue;
        const char *code=codes[i];
        const char *hash=!strcmp(code,"128")?si->hash:!strcmp(code,"320")?si->hash320:!strcmp(code,"flac")?si->hashflac:si->hashhigh;
        if(!hash||!is_hex32(hash))continue;
        cJSON *j=kg_song_url(si,hash,code);if(!j)continue;
        int status=(int)jnum(j,"status");
        const cJSON *urls=cJSON_GetObjectItemCaseSensitive(j,"url");
        const char *u=NULL;if(cJSON_IsArray(urls)){const cJSON *v=cJSON_GetArrayItem(urls,0);if(cJSON_IsString(v))u=v->valuestring;}
        double size=jnum(j,"fileSize");
        const char *ext=js(j,"extName");
        if(status==1&&u&&size>=1&&size<=(double)AUDIO_MAX&&ext&&(!strcmp(ext,"mp3")||!strcmp(ext,"flac"))){
            if(!secure_audio_url(u,out->url,sizeof(out->url))){err="unexpected_audio_host";cJSON_Delete(j);continue;}
            snprintf(out->ext,sizeof(out->ext),"%s",ext);
            snprintf(out->quality_code,sizeof(out->quality_code),"%s",code);
            snprintf(out->level,sizeof(out->level),"%s",kg_level_for(code,ext));
            snprintf(out->md5,sizeof(out->md5),"%s",hash);
            out->size=(long long)size;
            cJSON_Delete(j);return 1;
        }
        if(status==2||jnum(j,"priv_status")==0)got_permission=1;
        cJSON_Delete(j);
    }
    err=got_permission?"song_not_available":"song_url_failed";
    return 0;
}
static int load_song_info(const char *id,struct song_info *si,char **raw_json){
    if(raw_json)*raw_json=NULL;
    cJSON *m=load_meta(id);if(!m)return 0;
    memset(si,0,sizeof(*si));
    snprintf(si->id,sizeof(si->id),"%s",id);
    copy_field(si->name,sizeof(si->name),js(m,"name"));
    copy_field(si->artist,sizeof(si->artist),js(m,"artist"));
    copy_field(si->album,sizeof(si->album),js(m,"album"));
    normalize_cover(js(m,"cover"),si->cover,sizeof(si->cover));
    si->duration_ms=(long)jnum(m,"duration");
    const cJSON *kg=cJSON_GetObjectItemCaseSensitive(m,"kg");
    if(kg){
        meta_set_hash(si,js(kg,"hash"),si->hash,sizeof(si->hash));
        meta_set_hash(si,js(kg,"hash_320"),si->hash320,sizeof(si->hash320));
        meta_set_hash(si,js(kg,"hash_flac"),si->hashflac,sizeof(si->hashflac));
        meta_set_hash(si,js(kg,"hash_high"),si->hashhigh,sizeof(si->hashhigh));
        meta_set_hash(si,js(kg,"hash_super"),si->hashsuper,sizeof(si->hashsuper));
        const char *aid=js(kg,"album_id");if(aid)snprintf(si->album_id,sizeof(si->album_id),"%s",aid);
    }
    if(raw_json){char *t=cJSON_PrintUnformatted(m);if(t)*raw_json=t;}
    cJSON_Delete(m);
    return si->name[0]&&si->hash[0];
}

/* ------------------------------------------------------------------ */
/* Catalog commands                                                    */
/* ------------------------------------------------------------------ */
static int save_song_meta(const struct song_info *si){
    cJSON *m=song_meta_json(si);if(!m)return 0;
    char *text=cJSON_PrintUnformatted(m);cJSON_Delete(m);if(!text)return 0;
    int ok=save_text(si->id,"json",text);free(text);return ok;
}
typedef void (*fill_fn)(const cJSON *s,struct song_info *si);
static int print_song_rows(const cJSON *arr,fill_fn fill){
    if(!cJSON_IsArray(arr))return 0;
    int count=cJSON_GetArraySize(arr);if(count>20)count=20;
    for(int i=0;i<count;i++){
        const cJSON *s=cJSON_GetArrayItem(arr,i);struct song_info si;fill(s,&si);
        if(!is_numeric_id(si.id)||!si.name[0])continue;
        save_song_meta(&si);
        printf("%s\t%ld\t",si.id,si.duration_ms);field(si.name);putchar('\t');field(si.artist);putchar('\n');
    }
    return 1;
}
static int cmd_search(const char *text){
    if(strlen(text)>256||!*text){err="invalid_query";return 0;}
    struct kvs p={0};kg_defaults(&p);
    kv_set(&p,"keyword",text);kv_num(&p,"page",1);kv_num(&p,"pagesize",20);
    kv_set(&p,"platform","AndroidFilter");kv_num(&p,"iscorrection",1);kv_num(&p,"privilegefilter",0);
    kv_num(&p,"area_code",1);kv_num(&p,"dopicfull",1);
    struct sink s={.max=META_MAX};
    int ok=kg_api(KG_GATEWAY,"/v2/search/song","GET",&p,NULL,KG_SALT_ANDROID,"complexsearch.kugou.com",NULL,NULL,&s,35);
    kv_free(&p);
    if(!ok){free(s.data);return 0;}
    cJSON *j=parse_reply(&s);free(s.data);
    if(!j){err="service_response_rejected";return 0;}
    if(jnum(j,"status")!=1){err="service_response_rejected";cJSON_Delete(j);return 0;}
    int ret=0;
    if(ui_mode){
        cJSON *data=cJSON_GetObjectItemCaseSensitive(j,"data");
        cJSON *lists=cJSON_GetObjectItemCaseSensitive(data,"lists");
        if(!cJSON_IsArray(lists))lists=cJSON_GetObjectItemCaseSensitive(data,"info");
        ret=print_song_rows(lists,fill_from_search);
    }else{
        char *out=cJSON_PrintUnformatted(j);if(out){puts(out);free(out);ret=1;}
    }
    cJSON_Delete(j);return ret;
}
static int cmd_daily(const char *arg){
    char *end;unsigned long offset=strtoul(arg,&end,10);
    if(!*arg||*end||offset>100000||offset%20){err="invalid_offset";return 0;}
    long page=(long)(offset/20+1);
    cJSON *body=cJSON_CreateObject();if(!body)return 0;
    cJSON_AddNumberToObject(body,"show_video",1);cJSON_AddNumberToObject(body,"filter_original_remarks",1);
    cJSON_AddNumberToObject(body,"user_id",0);cJSON_AddNumberToObject(body,"page",page);
    cJSON_AddNumberToObject(body,"pagesize",20);cJSON_AddNumberToObject(body,"rank_id",0);
    cJSON_AddStringToObject(body,"area_code","1");
    char *jsbody=cJSON_PrintUnformatted(body);cJSON_Delete(body);if(!jsbody)return 0;
    struct kvs p={0};kg_defaults(&p);
    struct sink s={.max=META_MAX};
    int ok=kg_api(KG_GATEWAY,"/musicadservice/container/v1/newsong_publish","POST",&p,jsbody,KG_SALT_ANDROID,NULL,NULL,"application/json;charset=utf-8",&s,35);
    kv_free(&p);free(jsbody);
    if(!ok){free(s.data);return 0;}
    cJSON *j=parse_reply(&s);free(s.data);
    if(!j){err="service_response_rejected";return 0;}
    if(jnum(j,"error_code")!=0||!cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(j,"data"))){err="daily_request_failed";cJSON_Delete(j);return 0;}
    long total=(long)jnum(j,"total");cJSON *data=cJSON_GetObjectItemCaseSensitive(j,"data");
    int count=cJSON_GetArraySize(data);if(count>20)count=20;
    printf("page\t%lu\t%ld\n",offset,total>0?total:(long)offset+count);
    print_song_rows(data,fill_from_newsong);
    cJSON_Delete(j);return 1;
}
/* Treat Kugou's chart list as the "playlists" the existing UI browses. */
static int cmd_charts_list(const char *arg){
    char *end;unsigned long offset=strtoul(arg,&end,10);
    if(*arg&&(*end||offset>100000)){err="invalid_offset";return 0;}
    struct kvs p={0};kg_defaults(&p);
    kv_num(&p,"plat",2);kv_num(&p,"withsong",1);kv_num(&p,"parentid",0);
    struct sink s={.max=META_MAX};
    int ok=kg_api(KG_GATEWAY,"/ocean/v6/rank/list","GET",&p,NULL,KG_SALT_ANDROID,NULL,NULL,NULL,&s,35);
    kv_free(&p);
    if(!ok){free(s.data);return 0;}
    cJSON *j=parse_reply(&s);free(s.data);
    if(!j){err="service_response_rejected";return 0;}
    cJSON *data=cJSON_GetObjectItemCaseSensitive(j,"data");
    cJSON *info=data?cJSON_GetObjectItemCaseSensitive(data,"info"):NULL;
    if(!cJSON_IsArray(info)){err="charts_request_failed";cJSON_Delete(j);return 0;}
    int total=cJSON_GetArraySize(info);if(total>40)total=40;
    printf("page\t0\t%d\n",total);
    for(int i=0;i<total;i++){
        const cJSON *it=cJSON_GetArrayItem(info,i);
        char id[32]={0};jtext(cJSON_GetObjectItemCaseSensitive(it,"rankid"),id,sizeof(id));
        if(!is_numeric_id(id)||!strcmp(id,"0"))continue;
        long count=(long)jnum(it,"songcount");if(count<=0)count=(long)jnum(it,"song_count");
        const char *name=js(it,"rankname");if(!name)name="酷狗榜单";
        printf("%s\t%ld\t",id,count);field(name);putchar('\t');field("酷狗音乐榜单");putchar('\n');
    }
    cJSON_Delete(j);return 1;
}
static int cmd_rank_songs(const char *arg){
    char *end;unsigned long rankid=strtoul(arg,&end,10);
    if(!*arg||(*end&&*end!=':')||rankid==0){err="invalid_playlist";return 0;}
    unsigned long offset=0;
    if(*end==':'){const char *o=end+1;char *e2;offset=strtoul(o,&e2,10);if(!*o||*e2||offset>100000||offset%20){err="invalid_offset";return 0;}}
    long page=(long)(offset/20+1);
    cJSON *body=cJSON_CreateObject();if(!body)return 0;
    cJSON_AddNumberToObject(body,"show_portrait_mv",1);cJSON_AddNumberToObject(body,"show_type_total",1);
    cJSON_AddNumberToObject(body,"filter_original_remarks",1);cJSON_AddNumberToObject(body,"area_code",1);
    cJSON_AddNumberToObject(body,"pagesize",20);cJSON_AddNumberToObject(body,"rank_cid",0);
    cJSON_AddNumberToObject(body,"type",1);cJSON_AddNumberToObject(body,"page",page);
    cJSON_AddNumberToObject(body,"rank_id",(double)rankid);
    char *jsbody=cJSON_PrintUnformatted(body);cJSON_Delete(body);if(!jsbody)return 0;
    struct kvs p={0};kg_defaults(&p);
    struct sink s={.max=META_MAX};
    int ok=kg_api(KG_GATEWAY,"/openapi/kmr/v2/rank/audio","POST",&p,jsbody,KG_SALT_ANDROID,NULL,"369","application/json;charset=utf-8",&s,35);
    kv_free(&p);free(jsbody);
    if(!ok){free(s.data);return 0;}
    cJSON *j=parse_reply(&s);free(s.data);
    if(!j){err="service_response_rejected";return 0;}
    cJSON *data=cJSON_GetObjectItemCaseSensitive(j,"data");
    cJSON *list=data?cJSON_GetObjectItemCaseSensitive(data,"songlist"):NULL;
    if(!cJSON_IsArray(list)){err="chart_request_failed";cJSON_Delete(j);return 0;}
    long total=(long)jnum(data,"total");if(total<=0)total=(long)jnum(j,"total");
    int count=cJSON_GetArraySize(list);if(count>20)count=20;
    printf("page\t%lu\t%ld\n",offset,total>0?total:(long)offset+count);
    print_song_rows(list,fill_from_rank);
    cJSON_Delete(j);return 1;
}

/* ------------------------------------------------------------------ */
/* Signed-in Kugou account playlists (read-only, appid 1005 session)   */
/* ------------------------------------------------------------------ */
static const char *cloudlist_error(const cJSON *j){
    long code=(long)jnum(j,"error_code");if(!code)code=(long)jnum(j,"errcode");
    if(code==20017||code==20018)return "login_required";
    if(code==20028||code==1002)return "account_playlist_rate_limited";
    return "account_playlist_unavailable";
}
static cJSON *fetch_all_cloud_lists(const char *token,const char *userid){
    cJSON *body=cJSON_CreateObject();if(!body){err="account_playlist_unavailable";return NULL;}
    cJSON_AddStringToObject(body,"userid",userid);
    cJSON_AddStringToObject(body,"token",token);
    cJSON_AddNumberToObject(body,"total_ver",979);
    cJSON_AddNumberToObject(body,"type",2);
    cJSON_AddNumberToObject(body,"page",1);
    cJSON_AddNumberToObject(body,"pagesize",500);
    char *jsbody=cJSON_PrintUnformatted(body);cJSON_Delete(body);
    if(!jsbody){err="account_playlist_unavailable";return NULL;}
    struct kvs p={0};kg_defaults(&p);kv_num(&p,"plat",1);kv_set(&p,"userid",userid);kv_set(&p,"token",token);
    struct sink s={.max=META_MAX};
    int ok=kg_api(KG_GATEWAY,"/v7/get_all_list","POST",&p,jsbody,KG_SALT_ANDROID,"cloudlist.service.kugou.com",
                  NULL,"application/json;charset=utf-8",&s,35);
    kv_free(&p);free(jsbody);
    cJSON *j=ok?parse_reply(&s):NULL;free(s.data);
    if(!ok||!j){if(j)cJSON_Delete(j);err="account_playlist_unavailable";return NULL;}
    if(jnum(j,"status")!=1||jnum(j,"error_code")!=0){err=cloudlist_error(j);cJSON_Delete(j);return NULL;}
    return j;
}
static cJSON *fetch_cloudlist_songs(const char *listid,int type,unsigned offset,const char *token,const char *userid){
    cJSON *body=cJSON_CreateObject();if(!body){err="account_playlist_unavailable";return NULL;}
    cJSON_AddStringToObject(body,"listid",listid);
    cJSON_AddStringToObject(body,"userid",userid);
    cJSON_AddNumberToObject(body,"type",type);
    cJSON_AddNumberToObject(body,"page",(double)(offset/20u+1u));
    cJSON_AddNumberToObject(body,"pagesize",20);
    cJSON_AddNumberToObject(body,"area_code",1);
    cJSON_AddNumberToObject(body,"allplatform",1);
    cJSON_AddNumberToObject(body,"show_cover",1);
    cJSON_AddStringToObject(body,"token",token);
    char *jsbody=cJSON_PrintUnformatted(body);cJSON_Delete(body);
    if(!jsbody){err="account_playlist_unavailable";return NULL;}
    struct kvs p={0};kg_defaults(&p);kv_num(&p,"plat",1);kv_set(&p,"userid",userid);kv_set(&p,"token",token);
    struct sink s={.max=META_MAX};
    int ok=kg_api(KG_GATEWAY,"/v4/get_list_all_file_v3","POST",&p,jsbody,KG_SALT_ANDROID,"cloudlist.service.kugou.com",
                  NULL,"application/json;charset=utf-8",&s,35);
    kv_free(&p);free(jsbody);
    cJSON *j=ok?parse_reply(&s):NULL;free(s.data);
    if(!ok||!j){if(j)cJSON_Delete(j);err="account_playlist_unavailable";return NULL;}
    if(jnum(j,"status")!=1||jnum(j,"error_code")!=0){err=cloudlist_error(j);cJSON_Delete(j);return NULL;}
    return j;
}
static cJSON *fetch_collected_playlist_songs(const char *gid,unsigned offset,const char *token,const char *userid){
    struct kvs p={0};kg_defaults(&p);
    kv_num(&p,"plat",1);kv_num(&p,"area_code",1);kv_num(&p,"begin_idx",(long long)offset);
    kv_num(&p,"type",1);kv_num(&p,"mode",1);kv_num(&p,"personal_switch",1);
    kv_set(&p,"extend_fields","abtags,hot_cmt,popularization");kv_num(&p,"pagesize",20);
    kv_set(&p,"global_collection_id",gid);kv_set(&p,"token",token);kv_set(&p,"userid",userid);
    struct sink s={.max=META_MAX};
    int ok=kg_api(KG_GATEWAY,"/pubsongs/v2/get_other_list_file_nofilt","GET",&p,NULL,KG_SALT_ANDROID,
                  "pubsongs.kugou.com",NULL,NULL,&s,35);
    kv_free(&p);
    cJSON *j=ok?parse_reply(&s):NULL;free(s.data);
    if(!ok||!j){if(j)cJSON_Delete(j);err="account_playlist_unavailable";return NULL;}
    if(jnum(j,"status")!=1||jnum(j,"error_code")!=0){err=cloudlist_error(j);cJSON_Delete(j);return NULL;}
    return j;
}
static int emit_cloud_songs(const struct kua_song *rows,unsigned n){
    for(unsigned i=0;i<n;i++){
        const struct kua_song *r=&rows[i];
        if(!is_numeric_id(r->id)||!r->name[0]||!is_hex32(r->hash))continue;
        struct song_info si;memset(&si,0,sizeof(si));
        snprintf(si.id,sizeof(si.id),"%s",r->id);
        snprintf(si.name,sizeof(si.name),"%s",r->name);
        snprintf(si.artist,sizeof(si.artist),"%s",r->artist[0]?r->artist:"未知歌手");
        snprintf(si.album,sizeof(si.album),"%s",r->album);
        snprintf(si.cover,sizeof(si.cover),"%s",r->cover);
        snprintf(si.hash,sizeof(si.hash),"%s",r->hash);
        snprintf(si.hash320,sizeof(si.hash320),"%s",r->hash320);
        snprintf(si.hashflac,sizeof(si.hashflac),"%s",r->hashflac);
        snprintf(si.hashhigh,sizeof(si.hashhigh),"%s",r->hashhigh);
        snprintf(si.hashsuper,sizeof(si.hashsuper),"%s",r->hashsuper);
        snprintf(si.album_id,sizeof(si.album_id),"%s",r->album_id);
        si.duration_ms=r->duration_ms;si.privilege=r->privilege;si.paytype=r->paytype;
        save_song_meta(&si);
        printf("%s\t%ld\t",si.id,si.duration_ms);field(si.name);putchar('\t');field(si.artist);putchar('\n');
    }
    return 1;
}
static int cmd_my_playlists(const char *arg){
    char *end;unsigned long offset=strtoul(arg,&end,10);
    if(!*arg||*end||offset>100000){err="invalid_offset";return 0;}
    char token[CLOUD_TOKEN_MAX+1]={0},uid[CLOUD_USERID_MAX+1]={0};
    if(!private_read("token",token,sizeof(token))||!valid_token(token)||
       !private_read("userid",uid,sizeof(uid))||!valid_userid(uid)){err="login_required";return 0;}
    cJSON *j=fetch_all_cloud_lists(token,uid);if(!j)return 0;
    struct kua_playlist rows[20];unsigned total=0;
    unsigned n=kua_playlists(j,(unsigned)offset,20,rows,20,&total);
    cJSON_Delete(j);
    printf("page\t%lu\t%u\n",offset,total);
    for(unsigned i=0;i<n;i++){
        /* Prefix collected playlists; detail uses their source GID when available. */
        printf("%s%s\t%ld\t",rows[i].type==1?"c":"",rows[i].id,rows[i].count);
        field(rows[i].name);putchar('\t');field(rows[i].kind);putchar('\n');
    }
    return 1;
}
static int find_collected_gid(const char *token,const char *userid,const char *listid,char *gid,size_t cap){
    gid[0]=0;
    cJSON *j=fetch_all_cloud_lists(token,userid);if(!j)return 0;
    struct kua_playlist rows[500];unsigned total=0;
    unsigned n=kua_playlists(j,0,500,rows,500,&total);cJSON_Delete(j);
    for(unsigned i=0;i<n;i++)if(!strcmp(rows[i].id,listid)&&rows[i].type==1&&rows[i].gid[0]){
        snprintf(gid,cap,"%s",rows[i].gid);return 1;
    }
    return 0;
}
static int cmd_my_playlist(const char *arg){
    char idbuf[32];const char *colon=strchr(arg,':');if(!colon||(size_t)(colon-arg)>=sizeof(idbuf)){err="invalid_playlist";return 0;}
    memcpy(idbuf,arg,(size_t)(colon-arg));idbuf[(size_t)(colon-arg)]=0;
    char *end;unsigned long offset=strtoul(colon+1,&end,10);
    if(!colon[1]||*end||offset>100000||offset%20){err="invalid_offset";return 0;}
    bool collected=idbuf[0]=='c'||idbuf[0]=='C';const char *listid=idbuf+(collected?1:0);
    if(!is_numeric_id(listid)){err="invalid_playlist";return 0;}
    char token[CLOUD_TOKEN_MAX+1]={0},uid[CLOUD_USERID_MAX+1]={0};
    if(!private_read("token",token,sizeof(token))||!valid_token(token)||
       !private_read("userid",uid,sizeof(uid))||!valid_userid(uid)){err="login_required";return 0;}
    struct kua_song rows[20];unsigned n=0,total=0;cJSON *j=NULL;
    if(collected){
        /* App cloud copies usually contain the collected songs directly. */
        j=fetch_cloudlist_songs(listid,1,(unsigned)offset,token,uid);
        if(j){
            n=kua_songs(j,(unsigned)offset,rows,20,&total);cJSON_Delete(j);j=NULL;
            if(n||total==0||(unsigned)offset>=total)goto output;
        }
        /* Some accounts keep an empty local copy: resolve the source GID. */
        char gid[128]={0};
        if(find_collected_gid(token,uid,listid,gid,sizeof(gid))){
            cJSON *c=fetch_collected_playlist_songs(gid,(unsigned)offset,token,uid);
            if(c){
                n=kua_songs(c,(unsigned)offset,rows,20,&total);cJSON_Delete(c);
                if(n||(!total&&offset==0))goto output;
            }
        }
    }else j=fetch_cloudlist_songs(listid,0,(unsigned)offset,token,uid);
    if(!j)return 0;
    n=kua_songs(j,(unsigned)offset,rows,20,&total);cJSON_Delete(j);
output:
    if(!total&&n)total=(unsigned)offset+n;
    printf("page\t%lu\t%u\n",offset,total);
    emit_cloud_songs(rows,n);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Lyrics                                                              */
/* ------------------------------------------------------------------ */
static int cmd_lyrics(const char *id){
    struct song_info si;if(!load_song_info(id,&si,NULL)){err="metadata_missing";return 0;}
    char keyword[560];snprintf(keyword,sizeof(keyword),"%s %s",si.name,si.artist);
    struct kvs q={0};
    kv_num(&q,"ver",1);kv_set(&q,"man","yes");kv_set(&q,"client","mobi");
    kv_set(&q,"keyword",keyword);kv_num(&q,"duration",si.duration_ms);
    kv_set(&q,"hash",si.hash);kv_set(&q,"album_audio_id",si.id);
    char *url=build_url("https://lyrics.kugou.com","/search",&q);kv_free(&q);
    if(!url)return 0;
    struct curl_slist *old_headers=request_headers;const char *old_ua=request_user_agent;
    request_headers=NULL;request_user_agent="Mozilla/5.0";
    struct sink s={.max=META_MAX};int ok=fetch(url,&s,25);
    request_headers=old_headers;request_user_agent=old_ua;free(url);
    if(!ok){free(s.data);return 0;}
    cJSON *j=parse_reply(&s);free(s.data);
    if(!j){err="service_response_rejected";return 0;}
    cJSON *cands=cJSON_GetObjectItemCaseSensitive(j,"candidates");
    const cJSON *best=NULL;double best_score=-1;
    if(cJSON_IsArray(cands)){
        const cJSON *c=NULL;cJSON_ArrayForEach(c,cands){
            const char *cid=js(c,"id"),*ak=js(c,"accesskey");
            if(!cid||!*cid||!ak||!*ak)continue;
            double dur=jnum(c,"duration"),score=0;
            if(si.duration_ms>0&&dur>0){double d=fabs(dur-si.duration_ms);score=d<3000?3:d<8000?2:d<15000?1:0;}
            const char *song=js(c,"song");if(song&&si.name[0]&&!strcmp(song,si.name))score+=1;
            if(score>best_score){best_score=score;best=c;}
        }
    }
    int ret=0;
    if(best){
        char lid[64],lak[256];snprintf(lid,sizeof(lid),"%s",js(best,"id"));snprintf(lak,sizeof(lak),"%s",js(best,"accesskey"));
        struct kvs d={0};
        kv_num(&d,"ver",1);kv_set(&d,"client","pc");kv_set(&d,"id",lid);kv_set(&d,"accesskey",lak);
        kv_set(&d,"fmt","lrc");kv_set(&d,"charset","utf8");
        char *lurl=build_url("https://lyrics.kugou.com","/download",&d);kv_free(&d);
        if(lurl){
            struct sink ls={.max=META_MAX};
            request_headers=NULL;request_user_agent="Mozilla/5.0";
            ok=fetch(lurl,&ls,25);
            request_headers=old_headers;request_user_agent=old_ua;free(lurl);
            if(ok){
                cJSON *lj=parse_reply(&ls);
                if(lj){
                    const char *content=js(lj,"content");
                    char *text=NULL;base64_decode_text(content,&text);
                    if(text){
                        char *p=text;if((unsigned char)p[0]==0xEF&&(unsigned char)p[1]==0xBB&&(unsigned char)p[2]==0xBF)p+=3;
                        size_t n=strlen(p);
                        if(n>0&&n<64000&&strspn(p," \r\n\t")<n){
                            if(ui_mode){save_text(id,"lrc",p);puts(p);ret=1;}
                            else{ret=1;}
                        }else err="no_lyrics";
                        free(text);
                    }else err="no_lyrics";
                    cJSON_Delete(lj);
                }
            }
            free(ls.data);
        }
    }else err="no_lyrics";
    cJSON_Delete(j);return ret;
}

/* ------------------------------------------------------------------ */
/* Artwork                                                             */
/* ------------------------------------------------------------------ */
static int cmd_art(const char *id){
    struct song_info si;if(!load_song_info(id,&si,NULL)){err="metadata_missing";return 0;}
    char path[256];snprintf(path,sizeof(path),CACHE "/%s.jpg",id);
    int fd=artwork_open(path,NULL,NULL);
    if(fd>=0){close(fd);puts(path);return 1;}
    if(!si.cover[0]){err="art_unavailable";return 0;}
    char tmp[280];snprintf(tmp,sizeof(tmp),"%s.new",path);
    int out=open(tmp,O_RDWR|O_CREAT|O_TRUNC|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC,0600);
    if(out<0){err="cache_open_failed";return 0;}
    FILE *f=fdopen(out,"w+b");if(!f){close(out);unlink(tmp);return 0;}
    struct sink s={.max=CLOUD_ART_MAX,.file=f};
    struct curl_slist *old_headers=request_headers;const char *old_ua=request_user_agent,*old_ref=request_referer;
    request_headers=NULL;request_user_agent="Mozilla/5.0 (Windows NT 10.0; Win64; x64)";request_referer=NULL;
    int ok=fetch(si.cover,&s,20);
    request_headers=old_headers;request_user_agent=old_ua;request_referer=old_ref;
    size_t stored=0;
    int flushed=fflush(f);
    int valid=ok&&!flushed?artwork_info(out,&stored,NULL):0;
    ok=ok&&!flushed&&valid&&stored==s.size;
    if(fclose(f))ok=0;
    if(ok&&rename(tmp,path))ok=0;
    if(!ok)unlink(tmp);
    if(ok)puts(path);
    return ok;
}

/* ------------------------------------------------------------------ */
/* Account commands                                                    */
/* ------------------------------------------------------------------ */
static int cmd_login(void){
    if(!device_ensure(1)){err="device_register_failed";return 0;}
    struct kvs p={0};kg_defaults(&p);
    kv_num(&p,"appid",1001);kv_num(&p,"type",1);kv_num(&p,"plat",4);
    kv_set(&p,"qrcode_txt","https://h5.kugou.com/apps/loginQRCode/html/index.html?appid=1005&");
    kv_num(&p,"srcappid",KG_SRCAPPID);
    struct sink s={.max=META_MAX};
    int ok=kg_api("https://login-user.kugou.com","/v2/qrcode","GET",&p,NULL,KG_SALT_WEB,NULL,NULL,NULL,&s,35);
    kv_free(&p);
    if(!ok){free(s.data);return 0;}
    cJSON *j=parse_reply(&s);free(s.data);
    if(!j){err="service_response_rejected";return 0;}
    cJSON *data=cJSON_GetObjectItemCaseSensitive(j,"data");
    const char *key=data?js(data,"qrcode"):NULL;
    if(!key||strlen(key)<8||strlen(key)>160){err="login_request_failed";cJSON_Delete(j);return 0;}
    char url[256];snprintf(url,sizeof(url),"https://h5.kugou.com/apps/loginQRCode/html/index.html?qrcode=%s",key);
    ok=private_write("qr-key",key);
    if(ok)printf("qr\t%s\n",url);
    cJSON_Delete(j);return ok;
}
static int cmd_login_poll(void){
    char key[192]={0};
    if(!private_read("qr-key",key,sizeof(key))||strlen(key)<8){err="qr_expired";return 0;}
    char dev[32]={0};device_dev(dev);
    struct kvs p={0};kg_defaults(&p);
    kv_num(&p,"plat",4);kv_num(&p,"appid",KG_APPID);kv_num(&p,"srcappid",KG_SRCAPPID);
    kv_set(&p,"qrcode",key);kv_set(&p,"dev",dev);
    struct sink s={.max=META_MAX};
    int http_ok=kg_api("https://login-user.kugou.com","/v2/get_userinfo_qrcode","GET",&p,NULL,KG_SALT_WEB,NULL,NULL,NULL,&s,35);
    kv_free(&p);
    if(!http_ok){free(s.data);return 0;}
    cJSON *j=parse_reply(&s);free(s.data);
    if(!j){err="login_request_failed";return 0;}
    cJSON *data=cJSON_GetObjectItemCaseSensitive(j,"data");
    int st=data?(int)jnum(data,"status"):-1;
    int ok=0;
    if(st==4){
        const char *token=js(data,"token");char uid[128]={0};
        jtext(cJSON_GetObjectItemCaseSensitive(data,"userid"),uid,sizeof(uid));
        if(valid_token(token)&&valid_userid(uid)){
            if(private_write("token",token)&&private_write("userid",uid)){
                private_remove("qr-key");puts("login\t803");ok=1;
            }else err="account_storage_failed";
        }else err="login_request_failed";
    }else if(st==2||st==3){puts("login\t802");ok=1;}
    else if(st==0||st==-1||st==5||st==6){private_remove("qr-key");if(st==0)err="qr_expired";puts("login\t800");ok=1;}
    else if(st==1){puts("login\t801");ok=1;}
    else err="login_request_failed";
    cJSON_Delete(j);return ok;
}
static int cmd_logout(void){
    private_remove("token");private_remove("userid");private_remove("qr-key");
    puts("logged_out");return 1;
}
static int cmd_account_profile(void){
    /* Emits exactly "account\t<uid>\t<nick>" because account_session.h keys off it. */
    char token[CLOUD_TOKEN_MAX+1]={0},uid[CLOUD_USERID_MAX+1]={0};
    if(!private_read("token",token,sizeof(token))||!valid_token(token)||
       !private_read("userid",uid,sizeof(uid))||!valid_userid(uid)){err="login_required";return 0;}
    printf("account\t%s\t酷狗音乐用户\n",uid);
    return 1;
}

/* Local favourites ("like" is stored on the player, not synced to Kugou). */
static int likes_load(char ids[][24],int max){
    char buf[4096];int n=0;
    if(!private_read("likes",buf,sizeof(buf)))return 0;
    char *save=NULL,*tok=strtok_r(buf,",\n",&save);
    while(tok&&n<max){while(*tok==' ')tok++;size_t l=strlen(tok);while(l&&tok[l-1]==' ')tok[--l]=0;
        if(is_numeric_id(tok)){snprintf(ids[n],24,"%s",tok);n++;}tok=strtok_r(NULL,",\n",&save);}
    return n;
}
static int likes_save(char ids[][24],int n){
    char buf[4096];size_t o=0;buf[0]=0;
    for(int i=0;i<n&&o+30<sizeof(buf);i++){int k=snprintf(buf+o,sizeof(buf)-o,"%s%s",i?",":"",ids[i]);if(k>0)o+=(size_t)k;}
    return private_write("likes",buf);
}
static int likes_has(const char *id){
    char ids[200][24];int n=likes_load(ids,200);
    for(int i=0;i<n;i++)if(!strcmp(ids[i],id))return 1;return 0;
}
static int cmd_like(const char *id,int add){
    if(!is_numeric_id(id)){err="invalid_song_id";return 0;}
    char ids[200][24];int n=likes_load(ids,200);
    if(add){
        if(likes_has(id)){puts("liked");return 1;}
        if(n>=200){err="likes_full";return 0;}
        snprintf(ids[n++],24,"%s",id);
    }else{
        int w=0;for(int i=0;i<n;i++)if(strcmp(ids[i],id))memcpy(ids[w++],ids[i],24);
        n=w;
    }
    if(!likes_save(ids,n)){err="account_storage_failed";return 0;}
    puts(add?"liked":"unliked");return 1;
}
static int cmd_liked(const char *id){
    if(!is_numeric_id(id)){err="invalid_song_id";return 0;}
    puts(likes_has(id)?"liked":"unliked");return 1;
}
static int cmd_favorites(const char *arg){
    char *end;unsigned long offset=strtoul(arg,&end,10);
    if(!*arg||*end||offset>100000){err="invalid_offset";return 0;}
    char ids[200][24];int n=likes_load(ids,200);
    printf("page\t%lu\t%d\n",offset,n);
    for(int i=(int)offset;i<n&&i<(int)offset+20;i++){
        struct song_info si;
        if(!load_song_info(ids[i],&si,NULL))continue;
        printf("%s\t%ld\t",si.id,si.duration_ms);field(si.name);putchar('\t');field(si.artist);putchar('\n');
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Source info / download                                              */
/* ------------------------------------------------------------------ */
static int write_quality_meta(const char *path,const char *requested,const struct resolved *r,const struct song_info *si){
    cJSON *j=cJSON_CreateObject();if(!j)return 0;
    cJSON_AddStringToObject(j,"requested",requested);
    cJSON_AddStringToObject(j,"level",r->level);
    cJSON_AddStringToObject(j,"format",r->ext);
    long br=0;
    if(si->duration_ms>0)br=(long)((double)r->size*8000.0/(double)si->duration_ms);
    if(br>0)cJSON_AddNumberToObject(j,"br",(double)br);
    cJSON_AddNumberToObject(j,"size",(double)r->size);
    char *data=cJSON_PrintUnformatted(j);cJSON_Delete(j);if(!data)return 0;
    char meta[600];snprintf(meta,sizeof(meta),"%s.quality",path);
    int fd=open(meta,O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW,0600);
    int ok=fd>=0&&write(fd,data,strlen(data))==(ssize_t)strlen(data);
    if(fd>=0){if(fsync(fd))ok=0;if(close(fd))ok=0;}
    free(data);return ok;
}
static int cmd_source_info(const char *id){
    struct song_info si;if(!load_song_info(id,&si,NULL)){err="metadata_missing";return 0;}
    const char *requested=account_quality();
    struct resolved r;int ok=resolve_song(&si,requested,&r);
    cJSON *out=cJSON_CreateObject();if(!out)return 0;
    cJSON_AddStringToObject(out,"requested",requested);
    cJSON_AddStringToObject(out,"level",ok?r.level:"unknown");
    cJSON_AddStringToObject(out,"format",ok?r.ext:"");
    cJSON_AddNumberToObject(out,"code",ok?200:0);
    cJSON_AddBoolToObject(out,"available",ok);
    if(ok){long br=si.duration_ms>0?(long)((double)r.size*8000.0/(double)si.duration_ms):0;if(br>0)cJSON_AddNumberToObject(out,"br",(double)br);cJSON_AddNumberToObject(out,"size",(double)r.size);}
    char *text=cJSON_PrintUnformatted(out);cJSON_Delete(out);
    int ret=0;if(text){puts(text);free(text);ret=1;}
    return ret;
}
#include "range_download.h"
static int emit_json(cJSON *j);
static int cache_song(const char *id){
    if(!stream_mode&&ui_mode&&!strcmp(account_quality(),"default")&&cached_valid(id))return 1;
    struct song_info si;if(!load_song_info(id,&si,NULL)){err="metadata_missing";return 0;}
    const char *requested=account_quality();
    struct resolved r;if(!resolve_song(&si,requested,&r))return 0;
    if(mkdir(CACHE,0700)&&errno!=EEXIST){err="cache_directory_failed";return 0;}
#ifndef _WIN32
    struct statvfs space;
    if(statvfs(CACHE,&space)||(double)space.f_bavail*space.f_frsize<(double)r.size+4u*1024u*1024u){err="insufficient_cache_space";return 0;}
#endif
    char path[560],part[560];snprintf(path,sizeof(path),CACHE "/%s.mp3",id);
    if(stream_mode){
        snprintf(part,sizeof(part),CACHE "/stream-%s-%ld.mp3",id,(long)getpid());
        snprintf(stream_path,sizeof(stream_path),"%s",part);
        snprintf(stream_state,sizeof(stream_state),"%s.state",part);
        stream_total=(size_t)r.size;stream_flac=!strcmp(r.ext,"flac");stream_announced=0;stream_ready_at=0;
    }
    int fd=stream_mode?open(part,O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW,0600):mkstemp(strcpy(part,CACHE "/XXXXXX"));
    if(fd<0){err="cache_open_failed";return 0;}
    FILE *f=NULL;int ok=0;char *write_buffer=NULL;mbedtls_md5_context md5;mbedtls_md5_init(&md5);
    if(stream_mode){
        if(!write_quality_meta(part,requested,&r,&si)||(!stream_flac&&ftruncate(fd,(off_t)stream_total))||!publish_stream(0,0))goto done;
        f=fdopen(fd,"w+b");if(!f){close(fd);goto done;}
        write_buffer=malloc(STREAM_BLOCK);
        if(write_buffer&&setvbuf(f,write_buffer,_IOFBF,STREAM_BLOCK)){free(write_buffer);write_buffer=NULL;}
    }else{
        f=fdopen(fd,"w+b");if(!f){close(fd);goto done;}
    }
    mbedtls_md5_starts(&md5);
    struct sink body={.max=(size_t)r.size,.file=f,.md5=&md5};
    ok=1;
    if(stream_mode){
        if(!fetch_ranges(r.url,f,(size_t)r.size)){ok=0;goto done;}
        if(fflush(f)||fseek(f,0,SEEK_SET)){ok=0;err="cache_flush_failed";goto done;}
        unsigned char block[65536];size_t got;
        while((got=fread(block,1,sizeof(block),f))>0){if(cancelled||mbedtls_md5_update(&md5,block,got)){ok=0;goto done;}body.size+=got;}
        if(ferror(f)){ok=0;goto done;}
    }else{
        if(!fetch_audio(r.url,&body)){ok=0;goto done;}
    }
    if(body.size!=(size_t)r.size){err="incomplete_audio";ok=0;goto done;}
    unsigned char digest[16];char hex[33];mbedtls_md5_finish(&md5,digest);
    for(int i=0;i<16;i++)snprintf(hex+i*2,3,"%02x",digest[i]);
    if(strcmp(hex,r.md5)){err="audio_checksum_mismatch";ok=0;goto done;}
    if(fflush(f)||fsync(fileno(f))){err="cache_flush_failed";ok=0;goto done;}
    if(fclose(f)){f=NULL;ok=0;err="cache_flush_failed";goto done;}f=NULL;
    if(stream_mode){
        if(!publish_stream(stream_total,1)){ok=0;goto done;}
        fprintf(stderr,"stream_complete bytes=%zu\n",stream_total);
        part[0]=0;ok=1;goto done;
    }
    if(rename(part,path)){err="cache_commit_failed";ok=0;goto done;}part[0]=0;
    if(!save_text(id,"md5",hex)){err="cache_metadata_failed";ok=0;goto done;}
    if(ui_mode){printf("/CloudMusic/%s.mp3\n",id);ok=1;goto done;}
    {
        cJSON *result=cJSON_CreateObject();
        cJSON_AddBoolToObject(result,"ok",1);cJSON_AddStringToObject(result,"path",path);
        cJSON_AddStringToObject(result,"song_id",id);cJSON_AddNumberToObject(result,"bytes",(double)body.size);
        cJSON_AddStringToObject(result,"md5",hex);ok=emit_json(result);cJSON_Delete(result);
    }
done:
    if(f)fclose(f);
    free(write_buffer);
    if(stream_mode&&!ok&&*stream_state)publish_stream(0,-1);
    if(part[0]&&!stream_mode)unlink(part);
    mbedtls_md5_free(&md5);
    return ok;
}
static int emit_json(cJSON *j){
    char *text=cJSON_PrintUnformatted(j);if(!text)return 0;
    puts(text);free(text);return 1;
}

/* ------------------------------------------------------------------ */
/* Main                                                                */
/* ------------------------------------------------------------------ */
#ifdef _WIN32
/* Host builds receive argv in the ANSI code page; Kugou expects UTF-8.
 * The device build is UTF-8 natively and never compiles this helper. */
static void win_args_to_utf8(int argc,char **argv){
    for(int i=1;i<argc;i++){
        int wn=MultiByteToWideChar(CP_ACP,0,argv[i],-1,NULL,0);
        if(wn<=0)continue;
        wchar_t *w=malloc((size_t)wn*sizeof(wchar_t));if(!w)continue;
        MultiByteToWideChar(CP_ACP,0,argv[i],-1,w,wn);
        int un=WideCharToMultiByte(CP_UTF8,0,w,-1,NULL,0,NULL,NULL);
        char *u=un>0?malloc((size_t)un):NULL;
        if(u&&WideCharToMultiByte(CP_UTF8,0,w,-1,u,un,NULL,NULL)>0)argv[i]=u;
        free(w);
    }
}
#endif
int main(int argc,char **argv){
#ifdef _WIN32
    /* Host-only: keep open()/fdopen() byte-exact like the Linux device. */
    _set_fmode(_O_BINARY);
    win_args_to_utf8(argc,argv);
#endif
    if(argc==3&&!strncmp(argv[1],"ui-",3)){ui_mode=1;argv[1]+=3;}
    stream_mode=argc==3&&!strcmp(argv[1],"stream");
#ifndef CLOUD_HOST_TEST
    if(stream_mode){
        pid_t parent=getppid();
        if(parent==1||prctl(PR_SET_PDEATHSIG,SIGTERM)||getppid()!=parent)return 1;
    }
#endif
    int account_cmd=argc==3&&(!strcmp(argv[1],"login")||!strcmp(argv[1],"login-poll")||!strcmp(argv[1],"account")||!strcmp(argv[1],"logout")||!strcmp(argv[1],"favorites")||!strcmp(argv[1],"my-playlists")||!strcmp(argv[1],"my-playlist")||!strcmp(argv[1],"daily")||!strcmp(argv[1],"playlists")||!strcmp(argv[1],"playlist")||!strcmp(argv[1],"like")||!strcmp(argv[1],"unlike")||!strcmp(argv[1],"liked")||!strcmp(argv[1],"verify"));
    int is_lyrics=argc==3&&!strcmp(argv[1],"lyrics");
    int is_art=argc==3&&!strcmp(argv[1],"art");
    int is_search=argc==3&&!strcmp(argv[1],"search");
    int is_source=argc==3&&!strcmp(argv[1],"source-info");
    int is_cache=argc==3&&!strcmp(argv[1],"cache");
    int is_probe=argc==3&&!strcmp(argv[1],"probe");
    if(argc!=3||!(account_cmd||is_lyrics||is_art||is_search||is_source||is_cache||is_probe||stream_mode)){
        fprintf(stderr,"usage: cloud-music search TEXT | daily OFFSET | lyrics SONG_ID | cache SONG_ID | stream SONG_ID | probe HTTPS_URL\n");return 2;
    }
    umask(077);
    if(!strcmp(argv[1],"logout"))return cmd_logout()?0:1;
    signal(SIGTERM,stop_request);signal(SIGINT,stop_request);
#ifndef CLOUD_HOST_TEST
    if(!cache_storage_mounted()){
        fprintf(stderr,"error=tf_card_not_mounted\n");return 5;
    }
    mkdir("/contents_ext/.astrapod-zx300",0700);
#endif
    mkdir(CACHE,0700);
#ifndef CLOUD_HOST_TEST
    if(!network_clock_ready(time(NULL))){fprintf(stderr,"clock_needs_sync\n");return 3;}
    if(access(ROOT "/entropy-ready",R_OK)){fprintf(stderr,"entropy_needs_seed\n");return 3;}
    mbedtls_platform_dev_random="/dev/urandom";
#endif
    /* RNG for device registration RSA padding and identity. */
    mbedtls_ctr_drbg_init(&kg_drbg);mbedtls_entropy_init(&kg_entropy);
    {
        static const unsigned char pers[]="zx300-kugou-cloud";
        if(!mbedtls_ctr_drbg_seed(&kg_drbg,mbedtls_entropy_func,&kg_entropy,pers,sizeof(pers)-1))kg_rng_ready=1;
    }
    if(curl_global_init(CURL_GLOBAL_DEFAULT))return 4;
    int ok=0;
    if(!strcmp(argv[1],"verify")){err="verification_not_required";}
    else if(!strcmp(argv[1],"login"))ok=cmd_login();
    else if(!strcmp(argv[1],"login-poll"))ok=cmd_login_poll();
    else if(!strcmp(argv[1],"account"))ok=cmd_account_profile();
    else if(!strcmp(argv[1],"favorites"))ok=cmd_favorites(argv[2]);
    else if(!strcmp(argv[1],"my-playlists"))ok=cmd_my_playlists(argv[2]);
    else if(!strcmp(argv[1],"my-playlist"))ok=cmd_my_playlist(argv[2]);
    else if(!strcmp(argv[1],"daily"))ok=cmd_daily(argv[2]);
    else if(!strcmp(argv[1],"playlists"))ok=cmd_charts_list(argv[2]);
    else if(!strcmp(argv[1],"playlist"))ok=cmd_rank_songs(argv[2]);
    else if(!strcmp(argv[1],"like"))ok=cmd_like(argv[2],1);
    else if(!strcmp(argv[1],"unlike"))ok=cmd_like(argv[2],0);
    else if(!strcmp(argv[1],"liked"))ok=cmd_liked(argv[2]);
    else if(is_probe){
        struct sink s={.max=META_MAX};
        ok=fetch(argv[2],&s,35);
        if(ok)printf("{\"ok\":true,\"bytes\":%zu}\n",s.size);
        free(s.data);
    }
    else if(is_search)ok=cmd_search(argv[2]);
    else if(!is_numeric_id(argv[2]))err="invalid_song_id";
    else if(is_source)ok=cmd_source_info(argv[2]);
    else if(is_art)ok=cmd_art(argv[2]);
    else if(is_lyrics)ok=cmd_lyrics(argv[2]);
    else if(stream_mode||is_cache)ok=cache_song(argv[2]);
    if(!ok){
        fprintf(stderr,"error=%s\n",err);
        if(stream_mode)fprintf(stderr,"download_retryable=%d\n",!cancelled&&last_download_retryable?1:0);
    }
    mbedtls_ctr_drbg_free(&kg_drbg);mbedtls_entropy_free(&kg_entropy);
    curl_global_cleanup();return ok?0:1;
}
