#ifndef ECD_AUDIO_H
#define ECD_AUDIO_H

/* Start FMODAudioDevice's job: fmodInitJni now, then a thread that pulls
 * FMOD's mix into sceAudioOut once FMOD is up (see audio.c). Game thread,
 * after nativeResume, as UnityPlayer's resume path does. */
void ecd_audio_start(void);

#endif
