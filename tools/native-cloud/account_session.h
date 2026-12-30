/* SPDX-License-Identifier: MIT
 * Keep Kugou's token/userid in the worker's private directory. Only a local
 * hint survives an offline open; only the account command can confirm it. */
#ifndef ZX_ACCOUNT_SESSION_H
#define ZX_ACCOUNT_SESSION_H
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#ifdef _WIN32
/* Windows host tests compile the same helper; mode/owner bits are not
 * meaningful on that platform, and the device build never uses this path. */
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#endif

#define ACCOUNT_TOKEN_MAX 255
#define ACCOUNT_USERID_MAX 31

struct account_session { bool saved, expired; };

/* Kugou keeps login state in two private files instead of a cookie jar.
 * Accept only a regular, owner-only file with a non-empty value; a numeric
 * flag requires an all-digit user id. */
static bool account_token_file(const char *path,char *out,size_t cap,bool numeric)
{
    if(!cap)return false;
    out[0]=0;
    int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if(fd<0)return false;
    struct stat st;
    bool regular=!fstat(fd,&st)&&S_ISREG(st.st_mode);
#ifndef _WIN32
    regular=regular&&st.st_uid==geteuid()&&!(st.st_mode&077);
#endif
    if(!regular){close(fd);return false;}
    ssize_t n=read(fd,out,cap-1);
    if(n<=0){close(fd);out[0]=0;return false;}
    char extra;ssize_t more=read(fd,&extra,1);close(fd);
    if(more>0){out[0]=0;return false;}
    out[n]=0;
    while(n>0&&(out[n-1]=='\n'||out[n-1]=='\r'))out[--n]=0;
    if(!n)return false;
    if(numeric){if(n>ACCOUNT_USERID_MAX)return false;for(ssize_t i=0;i<n;i++)if(out[i]<'0'||out[i]>'9')return false;}
    else if(n>ACCOUNT_TOKEN_MAX)return false;
    return true;
}

static void account_result(struct account_session *s,const char *kind,bool ok,
                           const char *result,const char *error)
{
    if(!ok){
        /* The daily worker checks the current profile. Only an explicit
         * rejection of a saved login counts as expiry, never an outage. */
        if((!strcmp(kind,"account")||(s->saved&&(!strcmp(kind,"daily")||!strcmp(kind,"my-playlists")||!strcmp(kind,"my-playlist"))))&&
           strstr(error,"error=login_required"))s->expired=true;
        return;
    }
    if(!strcmp(kind,"logout")||(!strcmp(kind,"account")&&!strncmp(result,"login\t8821",10))){
        s->saved=false;s->expired=false;
    }else if((!strcmp(kind,"account")&&!strncmp(result,"account\t",8))||
             (!strcmp(kind,"login-poll")&&!strncmp(result,"login\t803",9))){
        s->saved=true;s->expired=false;
    }
}
#endif
