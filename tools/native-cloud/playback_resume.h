/* SPDX-License-Identifier: MIT
 * Resume bookmarks apply only to a complete, quality-matched offline file.
 * Streamed/partial songs never read or write these records.  The bookmark is
 * kept in milliseconds and refreshed at most every two seconds, immediately
 * on manual seek/pause and (forced) whenever playback stops or the app closes.
 */
#ifndef ZX300_PLAYBACK_RESUME_H
#define ZX300_PLAYBACK_RESUME_H
#define NATIVE_RESUME_MIN_MS 3000u
#define NATIVE_RESUME_END_GUARD_MS 3000u
#define NATIVE_RESUME_INTERVAL_MS 2000u

static struct native_resume_mark {
 char id[20];
 unsigned position;
 uint64_t attempt_at;
} resume_mark;

static inline bool native_resume_position_valid(unsigned position,int duration) {
 if(duration<=0)return false;
 if(position<NATIVE_RESUME_MIN_MS)return false;
 if(position>=(unsigned)duration)return false;
 return (unsigned)duration-position>NATIVE_RESUME_END_GUARD_MS;
}

static inline void native_resume_restore(const char *id) {
 if(!native.offline||!cache_resume_id_valid(id))return;
 cJSON *song=native_song();
 if(!song)return;
 int duration=nint(song,"duration");
 if(duration<=0)return; /* Without metadata, never guess a safe resume point. */
 unsigned position=0;
 if(!cache_resume_read(id,&position))return;
 if(!native_resume_position_valid(position,duration)){
  cache_resume_clear(id);
  resume_mark.id[0]=0;resume_mark.position=0;resume_mark.attempt_at=0;
  return;
 }
 native.elapsed=position;
 native.start_seek=position; /* decoder_launch primes the decoder with "seek". */
}

static inline bool native_resume_commit(bool force) {
 if(!native.active||!native.offline)return false;
 if(native.ended&&!native.decoder_error&&!native.stream_failed&&!native.transport_lost)return false;
 if(!force&&(native.paused||native.waiting||native.buffering))return false;
 cJSON *song=native_song();
 if(!song)return false;
 const char *id=nstr(song,"id");
 unsigned position=native.elapsed;
 if(!native_resume_position_valid(position,nint(song,"duration")))return false;
 uint64_t t=now();
 if(!force&&resume_mark.attempt_at&&t-resume_mark.attempt_at<NATIVE_RESUME_INTERVAL_MS)return false;
 resume_mark.attempt_at=t;
 if(!cache_resume_write(id,position))return false;
 snprintf(resume_mark.id,sizeof(resume_mark.id),"%s",id);
 resume_mark.position=position;
 resume_mark.attempt_at=now();
 return true;
}

static inline void native_resume_forget(void) {
 if(!native.offline)return;
 cJSON *song=native_song();
 if(song){
  const char *id=nstr(song,"id");
  if(cache_resume_id_valid(id)){
   cache_resume_clear(id);
   if(!strcmp(resume_mark.id,id)){resume_mark.id[0]=0;resume_mark.position=0;resume_mark.attempt_at=0;}
  }
 }
}
#endif
