/*
 * Link-time declarations for the system module, based on the public
 * AudioIn ABI proposed in ps5-payload-dev/sdk#87. This is not a runtime library.
 */
#define IMPORT(name) __asm__(".global " #name "\n.type " #name " @function\n" #name ":\n")
IMPORT(sceAudioInInit);
IMPORT(sceAudioInOpen);
IMPORT(sceAudioInInput);
IMPORT(sceAudioInGetSilentState);
IMPORT(sceAudioInClose);
