/* port/x86/quest/sound.h -- on Android: included before everything else (-include). SDL's sound wants SDL's Java there, which the app has not; these are the same functions on AAudio (sound.c). */
#define SDL_OpenAudioDevice quest_OpenAudioDevice
#define SDL_CloseAudioDevice quest_CloseAudioDevice
#define SDL_PauseAudioDevice quest_PauseAudioDevice
#define SDL_LockAudioDevice quest_LockAudioDevice
#define SDL_UnlockAudioDevice quest_UnlockAudioDevice
#define SDL_QueueAudio quest_QueueAudio
#define SDL_GetQueuedAudioSize quest_GetQueuedAudioSize
#define SDL_GetNumAudioDevices quest_GetNumAudioDevices
#define SDL_GetAudioDeviceName quest_GetAudioDeviceName
