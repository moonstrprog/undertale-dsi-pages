#ifndef _BS_DSI_AUDIO_SYSTEM_H_
#define _BS_DSI_AUDIO_SYSTEM_H_

#include "audio_system.h"

typedef struct DsiAudioSystem DsiAudioSystem;

DsiAudioSystem* DsiAudioSystem_create(void);
bool DsiAudioSystem_start(DsiAudioSystem* system);

#endif
