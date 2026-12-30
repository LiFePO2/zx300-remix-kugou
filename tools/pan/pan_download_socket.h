/* SPDX-License-Identifier: MIT. Per-connection tuning for the ZX300 PAN. */
#ifndef ZX300_PAN_DOWNLOAD_SOCKET_H
#define ZX300_PAN_DOWNLOAD_SOCKET_H
#include <curl/curl.h>
#ifndef _WIN32
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#endif

/* 960 data bytes keep one TCP segment (IPv4 + TCP timestamps + compressed
 * BNEP + L2CAP) inside the controller's 1021-byte ACL packet. Device
 * benchmarks on MiPhone 13 PAN: 960 sustained ~218-226 kB/s; default/no MSS,
 * 512, 768, 1200 and 1460 were slower, and extra SO_RCVBUF had no gain.
 * Apply the hint to every audio transfer, not only FLAC. It remains a hint:
 * a kernel rejecting it must not interrupt the download or retry. */
#define ZX_PAN_AUDIO_MSS 960

#ifdef TCP_MAXSEG
static int pan_audio_sockopt(void *unused,curl_socket_t fd,curlsocktype purpose) {
    (void)unused;
    if (purpose==CURLSOCKTYPE_IPCXN) {
        const int mss=ZX_PAN_AUDIO_MSS;
        (void)setsockopt(fd,IPPROTO_TCP,TCP_MAXSEG,&mss,sizeof(mss));
    }
    return CURL_SOCKOPT_OK;
}
#endif

static inline void pan_download_socket(CURL *c,int audio_transfer) {
    if (curl_easy_setopt(c,CURLOPT_INTERFACE,"bnep0")!=CURLE_OK) return;
#ifdef TCP_MAXSEG
    if (audio_transfer) (void)curl_easy_setopt(c,CURLOPT_SOCKOPTFUNCTION,pan_audio_sockopt);
#else
    (void)audio_transfer;
#endif
}
#endif
