#include "dsi_audio_system.h"

#ifdef ARM9

#include "log.h"
#include "stb_ds.h"
#include <math.h>
#include <nds.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define DSI_AUDIO_VOICE_COUNT 16
#define DSI_AUDIO_INSTANCE_BASE 100000
#define DSI_AUDIO_MAX_SAMPLE_BYTES (512u * 1024u)

typedef struct {
    bool prepared;
    uint8_t* pcm;
    uint32_t byteCount;
    uint32_t sampleRate;
    uint32_t frameCount;
    uint16_t bitsPerSample;
    float duration;
} DsiAudioSample;

typedef struct {
    bool active;
    bool paused;
    int32_t id;
    int32_t soundIndex;
    int32_t entryIndex;
    int channel;
    float gain;
    float pitch;
    float volume;
    uint32_t sampleRate;
    float position;
    bool loop;
} DsiAudioVoice;

struct DsiAudioSystem {
    AudioSystem base;
    DsiAudioSample* samples;
    DsiAudioVoice voices[DSI_AUDIO_VOICE_COUNT];
    int32_t nextInstanceId;
    float masterGain;
    bool started;
    bool initialized;
};

static AudioSystemVtable dsiAudioVtable;

static uint16_t readLittleEndian16(const uint8_t* data)
{
    return (uint16_t)(data[0] | ((uint16_t)data[1] << 8));
}

static uint32_t readLittleEndian32(const uint8_t* data)
{
    return (uint32_t)data[0] |
           ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) |
           ((uint32_t)data[3] << 24);
}

static bool audioDataIsMapped(const DataWin* dw, const uint8_t* data)
{
    if (dw->mappedFile == NULL || data == NULL) return false;
    uintptr_t base = (uintptr_t)dw->mappedFile;
    uintptr_t address = (uintptr_t)data;
    return address >= base && address - base < dw->fileSize;
}

static DsiAudioVoice* findVoiceById(DsiAudioSystem* system, int32_t id)
{
    for (int i = 0; i < DSI_AUDIO_VOICE_COUNT; i++) {
        if (system->voices[i].active && system->voices[i].id == id) {
            return &system->voices[i];
        }
    }
    return NULL;
}

static DsiAudioVoice* findVoiceByChannel(DsiAudioSystem* system, int channel)
{
    for (int i = 0; i < DSI_AUDIO_VOICE_COUNT; i++) {
        if (system->voices[i].active && system->voices[i].channel == channel) {
            return &system->voices[i];
        }
    }
    return NULL;
}

static void releaseEntryIfUnused(DsiAudioSystem* system, int32_t entryIndex)
{
    if (system->base.dw == NULL || entryIndex < 0 ||
        (uint32_t)entryIndex >= system->base.dw->audo.count) return;
    for (int i = 0; i < DSI_AUDIO_VOICE_COUNT; i++) {
        if (system->voices[i].active && system->voices[i].entryIndex == entryIndex) return;
    }

    AudioEntry* entry = &system->base.dw->audo.entries[entryIndex];
    if (audioDataIsMapped(system->base.dw, entry->data)) return;
    free(entry->data);
    entry->data = NULL;
    if (system->samples != NULL) {
        memset(&system->samples[entryIndex], 0, sizeof(system->samples[entryIndex]));
    }
}

static void releaseVoice(DsiAudioSystem* system, DsiAudioVoice* voice,
                         int32_t protectedEntryIndex)
{
    if (!voice->active) return;
    int32_t entryIndex = voice->entryIndex;
    voice->active = false;
    voice->paused = false;
    if (entryIndex != protectedEntryIndex) releaseEntryIfUnused(system, entryIndex);
}

static bool prepareWaveSample(DsiAudioSystem* system, uint32_t entryIndex)
{
    DataWin* dw = system->base.dw;
    AudioEntry* entry = &dw->audo.entries[entryIndex];
    DsiAudioSample* sample = &system->samples[entryIndex];
    if (sample->prepared) return true;
    if (!entry->present || entry->dataSize == 0) return false;
    if (entry->dataSize > DSI_AUDIO_MAX_SAMPLE_BYTES) {
        logWarn("DSi audio: entry %u is too large for the available memory (%u bytes)\n",
                (unsigned)entryIndex, (unsigned)entry->dataSize);
        return false;
    }

    DataWin_loadAudoIfNeeded(dw, entryIndex);
    if (entry->data == NULL) {
        logWarn("DSi audio: failed to load entry %u\n", (unsigned)entryIndex);
        return false;
    }
    if (entry->dataSize < 12 || memcmp(entry->data, "RIFF", 4) != 0 ||
        memcmp(entry->data + 8, "WAVE", 4) != 0) {
        logWarn("DSi audio: entry %u is not a supported PCM WAVE file\n",
                (unsigned)entryIndex);
        return false;
    }

    uint16_t format = 0;
    uint16_t channels = 0;
    uint16_t bitsPerSample = 0;
    uint16_t blockAlign = 0;
    uint32_t sampleRate = 0;
    uint8_t* pcm = NULL;
    uint32_t pcmBytes = 0;
    size_t cursor = 12;
    while (cursor <= entry->dataSize && entry->dataSize - cursor >= 8) {
        const uint8_t* chunk = entry->data + cursor;
        uint32_t chunkSize = readLittleEndian32(chunk + 4);
        size_t chunkDataOffset = cursor + 8;
        if ((size_t)chunkSize > entry->dataSize - chunkDataOffset) break;

        if (memcmp(chunk, "fmt ", 4) == 0 && chunkSize >= 16) {
            format = readLittleEndian16(entry->data + chunkDataOffset);
            channels = readLittleEndian16(entry->data + chunkDataOffset + 2);
            sampleRate = readLittleEndian32(entry->data + chunkDataOffset + 4);
            blockAlign = readLittleEndian16(entry->data + chunkDataOffset + 12);
            bitsPerSample = readLittleEndian16(entry->data + chunkDataOffset + 14);
        } else if (memcmp(chunk, "data", 4) == 0) {
            pcm = entry->data + chunkDataOffset;
            pcmBytes = chunkSize;
        }

        cursor = chunkDataOffset + chunkSize + (chunkSize & 1);
    }

    if (format != 1 || (channels != 1 && channels != 2) ||
        (bitsPerSample != 8 && bitsPerSample != 16) ||
        sampleRate == 0 || sampleRate > 65535 || pcm == NULL ||
        blockAlign != channels * (bitsPerSample / 8) ||
        pcmBytes == 0 || pcmBytes % blockAlign != 0) {
        logWarn("DSi audio: entry %u has unsupported WAV parameters\n",
                (unsigned)entryIndex);
        return false;
    }

    uint32_t frames = pcmBytes / blockAlign;
    if (channels == 2) {
        if (audioDataIsMapped(dw, entry->data)) {
            logWarn("DSi audio: cannot downmix mapped stereo entry %u\n",
                    (unsigned)entryIndex);
            return false;
        }
        if (bitsPerSample == 16) {
            for (uint32_t frame = 0; frame < frames; frame++) {
                int16_t left;
                int16_t right;
                int16_t mixed;
                memcpy(&left, pcm + frame * 4, sizeof(left));
                memcpy(&right, pcm + frame * 4 + 2, sizeof(right));
                mixed = (int16_t)(((int32_t)left + right) / 2);
                memcpy(pcm + frame * 2, &mixed, sizeof(mixed));
            }
        } else {
            for (uint32_t frame = 0; frame < frames; frame++) {
                pcm[frame] = (uint8_t)(((uint16_t)pcm[frame * 2] +
                                        pcm[frame * 2 + 1]) / 2);
            }
        }
        channels = 1;
        blockAlign = bitsPerSample / 8;
        pcmBytes = frames * blockAlign;
    }

    if (((uintptr_t)pcm & 3u) != 0) {
        logWarn("DSi audio: entry %u has unaligned PCM data\n", (unsigned)entryIndex);
        return false;
    }

    sample->prepared = true;
    sample->pcm = pcm;
    sample->byteCount = pcmBytes;
    sample->sampleRate = sampleRate;
    sample->frameCount = frames;
    sample->bitsPerSample = bitsPerSample;
    sample->duration = (float)frames / (float)sampleRate;
    return true;
}

static void applyVoiceVolume(DsiAudioSystem* system, DsiAudioVoice* voice)
{
    float groupGain = AudioSystem_soundGroupGain(&system->base, voice->soundIndex);
    float volume = voice->volume * voice->gain * system->masterGain * groupGain;
    if (!isfinite(volume) || volume < 0.0f) volume = 0.0f;
    if (volume > 1.0f) volume = 1.0f;
    soundSetVolume(voice->channel, (u8)(volume * 127.0f));
}

static bool dsiAudioEnsureInitialized(DsiAudioSystem* system)
{
    if (system->initialized) return true;
    if (system->base.dw == NULL) return false;
    if (system->base.dw->audo.count > 0) {
        system->samples = (DsiAudioSample*)calloc(
            system->base.dw->audo.count, sizeof(DsiAudioSample));
        if (system->samples == NULL) {
            logWarn("DSi audio: unable to allocate sample metadata\n");
            return false;
        }
    }

    soundInit();
    soundSetAutoUpdate(true);
    soundEnable();
    system->initialized = true;
    logInfo("DSi audio initialized on first PCM playback\n");
    return true;
}

bool DsiAudioSystem_start(DsiAudioSystem* system)
{
    if (system == NULL) return false;
    if (!dsiAudioEnsureInitialized(system)) return false;
    system->started = true;
    return true;
}

static void dsiAudioInit(AudioSystem* base, DataWin* dw, MAYBE_UNUSED FileSystem* fileSystem)
{
    DsiAudioSystem* system = (DsiAudioSystem*)base;
    base->dw = dw;
    arrput(base->audioGroups, dw);
    system->masterGain = 1.0f;
    system->nextInstanceId = DSI_AUDIO_INSTANCE_BASE;
}

static void dsiAudioUpdate(AudioSystem* base, float deltaTime)
{
    DsiAudioSystem* system = (DsiAudioSystem*)base;
    AudioSystem_updateGroupGains(base, deltaTime);
    if (!system->initialized) return;
    unsigned activeChannels = soundGetActiveChannels();
    for (int i = 0; i < DSI_AUDIO_VOICE_COUNT; i++) {
        DsiAudioVoice* voice = &system->voices[i];
        if (!voice->active) continue;
        if (!voice->paused && (activeChannels & (1u << voice->channel)) == 0) {
            releaseVoice(system, voice, -1);
        } else if (!voice->paused) {
            if (isfinite(deltaTime) && deltaTime > 0.0f) {
                voice->position += deltaTime * voice->pitch;
            }
            applyVoiceVolume(system, voice);
        }
    }
}

static int32_t dsiAudioPlaySound(AudioSystem* base, int32_t soundIndex,
                                 MAYBE_UNUSED int32_t priority, bool loop)
{
    DsiAudioSystem* system = (DsiAudioSystem*)base;
    if (!system->started || base->dw == NULL || soundIndex < 0 ||
        (uint32_t)soundIndex >= base->dw->sond.count ||
        base->dw->sond.sounds == NULL) return -1;

    Sound* sound = &base->dw->sond.sounds[soundIndex];
    int32_t entryIndex = sound->audioFile;
    if (!sound->present || entryIndex < 0 ||
        (uint32_t)entryIndex >= base->dw->audo.count) {
        logWarn("DSi audio: sound %s has no playable embedded PCM sample\n",
                sound->name != NULL ? sound->name : "<unnamed>");
        return -1;
    }
    AudioEntry* entry = &base->dw->audo.entries[entryIndex];
    if (!entry->present || entry->dataSize > DSI_AUDIO_MAX_SAMPLE_BYTES) return -1;
    DataWin_loadAudoIfNeeded(base->dw, (uint32_t)entryIndex);
    if (entry->data == NULL) return -1;
    if (entry->dataSize < 12 || memcmp(entry->data, "RIFF", 4) != 0 ||
        memcmp(entry->data + 8, "WAVE", 4) != 0) {
        logWarn("DSi audio: sound %s is not an embedded PCM WAVE\n",
                sound->name != NULL ? sound->name : "<unnamed>");
        releaseEntryIfUnused(system, entryIndex);
        return -1;
    }
    if (!dsiAudioEnsureInitialized(system)) {
        releaseEntryIfUnused(system, entryIndex);
        return -1;
    }
    if (!prepareWaveSample(system, (uint32_t)entryIndex)) {
        releaseEntryIfUnused(system, entryIndex);
        logWarn("DSi audio: sound %s has no playable embedded PCM sample\n",
                sound->name != NULL ? sound->name : "<unnamed>");
        return -1;
    }

    DsiAudioSample* sample = &system->samples[entryIndex];
    float pitch = sound->pitch > 0.0f && isfinite(sound->pitch) ? sound->pitch : 1.0f;
    uint32_t rate = (uint32_t)((float)sample->sampleRate * pitch);
    if (rate == 0 || rate > 65535) rate = sample->sampleRate;
    float volume = sound->volume;
    if (!isfinite(volume) || volume < 0.0f) volume = 0.0f;
    float panValue = sound->pan;
    if (!isfinite(panValue)) panValue = 0.0f;
    if (panValue < -1.0f) panValue = -1.0f;
    if (panValue > 1.0f) panValue = 1.0f;
    u8 pan = (u8)((panValue + 1.0f) * 63.5f);
    SoundFormat format = sample->bitsPerSample == 16
        ? SoundFormat_16Bit
        : SoundFormat_8Bit;
    int channel = soundPlaySample(sample->pcm, format, sample->byteCount,
                                  (u16)rate, 127, pan, loop, 0);
    if (channel < 0 || channel >= DSI_AUDIO_VOICE_COUNT) {
        logWarn("DSi audio: no channel available for sound %s\n",
                sound->name != NULL ? sound->name : "<unnamed>");
        releaseEntryIfUnused(system, entryIndex);
        return -1;
    }

    DsiAudioVoice* previous = findVoiceByChannel(system, channel);
    if (previous != NULL) releaseVoice(system, previous, entryIndex);
    DsiAudioVoice* voice = NULL;
    for (int i = 0; i < DSI_AUDIO_VOICE_COUNT; i++) {
        if (!system->voices[i].active) {
            voice = &system->voices[i];
            break;
        }
    }
    if (voice == NULL) {
        soundKill(channel);
        releaseEntryIfUnused(system, entryIndex);
        return -1;
    }

    int32_t id = system->nextInstanceId++;
    if (system->nextInstanceId < DSI_AUDIO_INSTANCE_BASE) {
        system->nextInstanceId = DSI_AUDIO_INSTANCE_BASE;
    }
    *voice = (DsiAudioVoice){
        .active = true,
        .id = id,
        .soundIndex = soundIndex,
        .entryIndex = entryIndex,
        .channel = channel,
        .gain = 1.0f,
        .pitch = pitch,
        .volume = volume,
        .sampleRate = sample->sampleRate,
        .loop = loop
    };
    applyVoiceVolume(system, voice);
    return id;
}

static int32_t dsiAudioPlayEncoded(MAYBE_UNUSED AudioSystem* audio,
                                   MAYBE_UNUSED const uint8_t* data,
                                   MAYBE_UNUSED size_t bytes,
                                   MAYBE_UNUSED bool loop)
{
    return -1;
}

static void dsiAudioSetSoundSpatial(MAYBE_UNUSED AudioSystem* audio,
                                    MAYBE_UNUSED int32_t instanceId,
                                    MAYBE_UNUSED float x, MAYBE_UNUSED float y,
                                    MAYBE_UNUSED float z, MAYBE_UNUSED float vx,
                                    MAYBE_UNUSED float vy, MAYBE_UNUSED float vz,
                                    MAYBE_UNUSED float ref, MAYBE_UNUSED float max,
                                    MAYBE_UNUSED float factor)
{
}

static void dsiAudioSetListenerPosition(MAYBE_UNUSED AudioSystem* audio,
                                        MAYBE_UNUSED float x,
                                        MAYBE_UNUSED float y,
                                        MAYBE_UNUSED float z)
{
}

static void dsiAudioSetChannelCount(MAYBE_UNUSED AudioSystem* audio,
                                    MAYBE_UNUSED int32_t count)
{
}

static void dsiAudioStopSound(AudioSystem* base, int32_t soundOrInstance)
{
    DsiAudioSystem* system = (DsiAudioSystem*)base;
    if (soundOrInstance >= DSI_AUDIO_INSTANCE_BASE) {
        DsiAudioVoice* voice = findVoiceById(system, soundOrInstance);
        if (voice != NULL) {
            soundKill(voice->channel);
            releaseVoice(system, voice, -1);
        }
        return;
    }
    for (int i = 0; i < DSI_AUDIO_VOICE_COUNT; i++) {
        DsiAudioVoice* voice = &system->voices[i];
        if (voice->active && voice->soundIndex == soundOrInstance) {
            soundKill(voice->channel);
            releaseVoice(system, voice, -1);
        }
    }
}

static void dsiAudioStopAll(AudioSystem* base)
{
    DsiAudioSystem* system = (DsiAudioSystem*)base;
    if (system->initialized) soundStop(0xFFFF);
    for (int i = 0; i < DSI_AUDIO_VOICE_COUNT; i++) {
        releaseVoice(system, &system->voices[i], -1);
    }
}

static bool dsiAudioIsPlaying(AudioSystem* base, int32_t soundOrInstance)
{
    DsiAudioSystem* system = (DsiAudioSystem*)base;
    if (!system->initialized) return false;
    unsigned activeChannels = soundGetActiveChannels();
    for (int i = 0; i < DSI_AUDIO_VOICE_COUNT; i++) {
        DsiAudioVoice* voice = &system->voices[i];
        if (!voice->active || voice->paused ||
            (activeChannels & (1u << voice->channel)) == 0) continue;
        if ((soundOrInstance >= DSI_AUDIO_INSTANCE_BASE && voice->id == soundOrInstance) ||
            (soundOrInstance < DSI_AUDIO_INSTANCE_BASE &&
             voice->soundIndex == soundOrInstance)) return true;
    }
    return false;
}

static void dsiAudioPauseSound(AudioSystem* base, int32_t soundOrInstance)
{
    DsiAudioSystem* system = (DsiAudioSystem*)base;
    for (int i = 0; i < DSI_AUDIO_VOICE_COUNT; i++) {
        DsiAudioVoice* voice = &system->voices[i];
        if (voice->active &&
            ((soundOrInstance >= DSI_AUDIO_INSTANCE_BASE && voice->id == soundOrInstance) ||
             (soundOrInstance < DSI_AUDIO_INSTANCE_BASE &&
              voice->soundIndex == soundOrInstance))) {
            soundPause(voice->channel);
            voice->paused = true;
        }
    }
}

static void dsiAudioResumeSound(AudioSystem* base, int32_t soundOrInstance)
{
    DsiAudioSystem* system = (DsiAudioSystem*)base;
    for (int i = 0; i < DSI_AUDIO_VOICE_COUNT; i++) {
        DsiAudioVoice* voice = &system->voices[i];
        if (voice->active && voice->paused &&
            ((soundOrInstance >= DSI_AUDIO_INSTANCE_BASE && voice->id == soundOrInstance) ||
             (soundOrInstance < DSI_AUDIO_INSTANCE_BASE &&
              voice->soundIndex == soundOrInstance))) {
            soundResume(voice->channel);
            voice->paused = false;
        }
    }
}

static void dsiAudioPauseAll(AudioSystem* base)
{
    DsiAudioSystem* system = (DsiAudioSystem*)base;
    for (int i = 0; i < DSI_AUDIO_VOICE_COUNT; i++) {
        if (system->voices[i].active && !system->voices[i].paused) {
            soundPause(system->voices[i].channel);
            system->voices[i].paused = true;
        }
    }
}

static void dsiAudioResumeAll(AudioSystem* base)
{
    DsiAudioSystem* system = (DsiAudioSystem*)base;
    for (int i = 0; i < DSI_AUDIO_VOICE_COUNT; i++) {
        if (system->voices[i].active && system->voices[i].paused) {
            soundResume(system->voices[i].channel);
            system->voices[i].paused = false;
        }
    }
}

static void dsiAudioSetSoundGain(AudioSystem* base, int32_t soundOrInstance,
                                 float gain, MAYBE_UNUSED uint32_t timeMs)
{
    DsiAudioSystem* system = (DsiAudioSystem*)base;
    for (int i = 0; i < DSI_AUDIO_VOICE_COUNT; i++) {
        DsiAudioVoice* voice = &system->voices[i];
        if (voice->active &&
            ((soundOrInstance >= DSI_AUDIO_INSTANCE_BASE && voice->id == soundOrInstance) ||
             (soundOrInstance < DSI_AUDIO_INSTANCE_BASE &&
              voice->soundIndex == soundOrInstance))) {
            voice->gain = gain;
            applyVoiceVolume(system, voice);
        }
    }
}

static float dsiAudioGetSoundGain(AudioSystem* base, int32_t soundOrInstance)
{
    DsiAudioSystem* system = (DsiAudioSystem*)base;
    DsiAudioVoice* voice = soundOrInstance >= DSI_AUDIO_INSTANCE_BASE
        ? findVoiceById(system, soundOrInstance)
        : NULL;
    return voice != NULL ? voice->gain : 1.0f;
}

static void dsiAudioSetSoundPitch(AudioSystem* base, int32_t soundOrInstance, float pitch)
{
    DsiAudioSystem* system = (DsiAudioSystem*)base;
    if (!isfinite(pitch) || pitch <= 0.0f) return;
    for (int i = 0; i < DSI_AUDIO_VOICE_COUNT; i++) {
        DsiAudioVoice* voice = &system->voices[i];
        if (!voice->active ||
            !((soundOrInstance >= DSI_AUDIO_INSTANCE_BASE && voice->id == soundOrInstance) ||
              (soundOrInstance < DSI_AUDIO_INSTANCE_BASE &&
               voice->soundIndex == soundOrInstance))) continue;
        voice->pitch = pitch;
        uint32_t rate = (uint32_t)((float)voice->sampleRate * pitch);
        if (rate > 0 && rate <= 65535) soundSetFreq(voice->channel, (u16)rate);
    }
}

static float dsiAudioGetSoundPitch(AudioSystem* base, int32_t soundOrInstance)
{
    DsiAudioSystem* system = (DsiAudioSystem*)base;
    DsiAudioVoice* voice = soundOrInstance >= DSI_AUDIO_INSTANCE_BASE
        ? findVoiceById(system, soundOrInstance)
        : NULL;
    return voice != NULL ? voice->pitch : 1.0f;
}

static float dsiAudioGetTrackPosition(AudioSystem* base, int32_t soundOrInstance)
{
    DsiAudioSystem* system = (DsiAudioSystem*)base;
    DsiAudioVoice* voice = soundOrInstance >= DSI_AUDIO_INSTANCE_BASE
        ? findVoiceById(system, soundOrInstance)
        : NULL;
    if (voice == NULL) {
        for (int i = 0; i < DSI_AUDIO_VOICE_COUNT; i++) {
            if (system->voices[i].active &&
                system->voices[i].soundIndex == soundOrInstance) {
                voice = &system->voices[i];
                break;
            }
        }
    }
    return voice != NULL ? voice->position : 0.0f;
}

static void dsiAudioSetTrackPosition(MAYBE_UNUSED AudioSystem* base,
                                     MAYBE_UNUSED int32_t soundOrInstance,
                                     MAYBE_UNUSED float positionSeconds)
{
}

static float dsiAudioGetSoundLength(AudioSystem* base, int32_t soundOrInstance)
{
    DsiAudioSystem* system = (DsiAudioSystem*)base;
    DsiAudioVoice* voice = soundOrInstance >= DSI_AUDIO_INSTANCE_BASE
        ? findVoiceById(system, soundOrInstance)
        : NULL;
    if (voice != NULL && voice->entryIndex >= 0) {
        return system->samples[voice->entryIndex].duration;
    }
    if (soundOrInstance >= 0 && base->dw != NULL &&
        (uint32_t)soundOrInstance < base->dw->sond.count) {
        int32_t entryIndex = base->dw->sond.sounds[soundOrInstance].audioFile;
        if (entryIndex >= 0 && (uint32_t)entryIndex < base->dw->audo.count &&
            system->samples != NULL) {
            return system->samples[entryIndex].duration;
        }
    }
    return 0.0f;
}

static void dsiAudioSetMasterGain(AudioSystem* base, float gain)
{
    DsiAudioSystem* system = (DsiAudioSystem*)base;
    if (!isfinite(gain) || gain < 0.0f) gain = 0.0f;
    system->masterGain = gain;
    dsiAudioUpdate(base, 0.0f);
}

static void dsiAudioSetMasterGainForListener(AudioSystem* base, float gain,
                                             MAYBE_UNUSED int32_t listenerId)
{
    dsiAudioSetMasterGain(base, gain);
}

static void dsiAudioSetGroupGain(AudioSystem* base, int32_t groupIndex,
                                 float gain, uint32_t timeMs)
{
    AudioSystem_setGroupGain(base, groupIndex, gain, timeMs);
}

static void dsiAudioGroupLoad(MAYBE_UNUSED AudioSystem* base,
                              MAYBE_UNUSED int32_t groupIndex)
{
}

static bool dsiAudioGroupIsLoaded(MAYBE_UNUSED AudioSystem* base,
                                  MAYBE_UNUSED int32_t groupIndex)
{
    return true;
}

static int32_t dsiAudioCreateStream(MAYBE_UNUSED AudioSystem* base,
                                    MAYBE_UNUSED const char* filename)
{
    return -1;
}

static bool dsiAudioDestroyStream(MAYBE_UNUSED AudioSystem* base,
                                 MAYBE_UNUSED int32_t streamIndex)
{
    return false;
}

static void dsiAudioDestroy(AudioSystem* base)
{
    DsiAudioSystem* system = (DsiAudioSystem*)base;
    dsiAudioStopAll(base);
    if (base->dw != NULL && system->samples != NULL) {
        for (uint32_t i = 0; i < base->dw->audo.count; i++) {
            releaseEntryIfUnused(system, (int32_t)i);
        }
    }
    if (system->initialized) soundDisable();
    free(system->samples);
    free(base->groupGains);
    arrfree(base->audioGroups);
    free(system);
}

DsiAudioSystem* DsiAudioSystem_create(void)
{
    DsiAudioSystem* system = (DsiAudioSystem*)safeCalloc(1, sizeof(DsiAudioSystem));
    dsiAudioVtable.init = dsiAudioInit;
    dsiAudioVtable.destroy = dsiAudioDestroy;
    dsiAudioVtable.update = dsiAudioUpdate;
    dsiAudioVtable.playSound = dsiAudioPlaySound;
    dsiAudioVtable.setSoundSpatial = dsiAudioSetSoundSpatial;
    dsiAudioVtable.setListenerPosition = dsiAudioSetListenerPosition;
    dsiAudioVtable.stopSound = dsiAudioStopSound;
    dsiAudioVtable.stopAll = dsiAudioStopAll;
    dsiAudioVtable.isPlaying = dsiAudioIsPlaying;
    dsiAudioVtable.pauseSound = dsiAudioPauseSound;
    dsiAudioVtable.resumeSound = dsiAudioResumeSound;
    dsiAudioVtable.pauseAll = dsiAudioPauseAll;
    dsiAudioVtable.resumeAll = dsiAudioResumeAll;
    dsiAudioVtable.suspend = dsiAudioPauseAll;
    dsiAudioVtable.resume = dsiAudioResumeAll;
    dsiAudioVtable.setSoundGain = dsiAudioSetSoundGain;
    dsiAudioVtable.getSoundGain = dsiAudioGetSoundGain;
    dsiAudioVtable.setSoundPitch = dsiAudioSetSoundPitch;
    dsiAudioVtable.getSoundPitch = dsiAudioGetSoundPitch;
    dsiAudioVtable.getTrackPosition = dsiAudioGetTrackPosition;
    dsiAudioVtable.setTrackPosition = dsiAudioSetTrackPosition;
    dsiAudioVtable.getSoundLength = dsiAudioGetSoundLength;
    dsiAudioVtable.setMasterGain = dsiAudioSetMasterGain;
    dsiAudioVtable.setMasterGainForListener = dsiAudioSetMasterGainForListener;
    dsiAudioVtable.setChannelCount = dsiAudioSetChannelCount;
    dsiAudioVtable.setGroupGain = dsiAudioSetGroupGain;
    dsiAudioVtable.groupLoad = dsiAudioGroupLoad;
    dsiAudioVtable.groupIsLoaded = dsiAudioGroupIsLoaded;
    dsiAudioVtable.createStream = dsiAudioCreateStream;
    dsiAudioVtable.destroyStream = dsiAudioDestroyStream;
    dsiAudioVtable.playEncoded = dsiAudioPlayEncoded;
    system->base.vtable = &dsiAudioVtable;
    return system;
}

#endif
