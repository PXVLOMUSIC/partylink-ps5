# Análisis Técnico de Referencias Open-Source (FASE 1 - PASO 2)

Fuentes analizadas directamente:
- **Smoke (`kaziko.tech/smoke`):** `ps5/src/smoke_audio_ps5.c`, `ps5/src/main.c`, `ps5/PS5.md`, `ps5/Makefile`.
- **ps5-discord-ng (`geodox/ps5-discord-ng`):** `caves/discord_cave.c`, `caves/party_cave.c`, `stream/stream_avcap.c`, `src/main.c`.
- **`ps5-payload-dev/sdk v0.50`:** `target/lib/libSceAudioOut.so`, `target/lib/libSceUserService.so`, `target/lib/libkernel_web.so`, `samples/hello_dlfcn/main.c`.

---

## 1. Salida de audio en segundo plano (`libSceAudioOut.so`, presente en SDK `v0.50`)

- **Prototipos C:**
  ```c
  int sceAudioOutInit(void);
  int sceAudioOutOpen(int32_t user_id, int32_t type, int32_t index,
                      uint32_t len, uint32_t freq, uint32_t param);
  int sceAudioOutOutput(int32_t handle, const void *ptr);
  int sceAudioOutSetVolume(int32_t handle, uint32_t flag, int32_t *vol);
  int sceAudioOutClose(int32_t handle);
  ```
- **Selección de puerto en cascada** (patrón de *Smoke*, confirmado por el hook de *ps5-discord-ng* en `discord_cave.c:509`):
  1. `type = 2` (`VOICE`, prioridad 1: se mezcla sobre juegos activos y menú sin suspenderse).
  2. `type = 1` (`BGM`, fallback).
  3. `type = 0` (`MAIN`, último recurso).
- **Parámetros:**
  - `freq = 48000u`
  - `param = 1u` (`S16_STEREO`, sin activar el bit `0x00010000` `SCE_AUDIO_OUT_PARAM_ATTR_RESTRICTED`)
  - `len`: múltiplo de `256` (`512` o `768` frames)
  - Volumen inicial: `int32_t vol[8]` con `0x8000` (0 dB) en los 8 canales (`flag = 0xffu`) mediante `sceAudioOutSetVolume`.

---

## 2. Resolución de usuario (`libSceUserService.so`, presente en SDK `v0.50`)

- Inicializar con `sceUserServiceInitialize(NULL)` al arrancar el daemon.
- Cascada `resolve_ps5_user_id()`:
  1. `sceUserServiceGetLoginUserIdList(int32_t ids[4])` (primer ID válido distinto de `-1` y `0`).
  2. `sceUserServiceGetInitialUser(&uid)`.
  3. `sceUserServiceGetForegroundUser(&uid)`.
  4. Fallback `0xff` (`SCE_USER_SERVICE_USER_ID_EVERYONE`, también usado como segundo intento al abrir `sceAudioOutOpen` / `sceAudioInOpen`).

---

## 3. Captura de micrófono y carga dinámica (`libSceAudioIn.sprx`)

El paquete base de `ps5-payload-dev/sdk v0.50` **no** incluye `libSceAudioIn.so` ni cabeceras `audio*.h`. Se resolverá en tiempo de ejecución usando el mecanismo oficial del SDK (`samples/hello_dlfcn/main.c`):

- **Carga de módulo:**
  1. `dlopen("libSceAudioIn.sprx", RTLD_LAZY)` + `dlsym(...)`.
  2. Fallback a `dlopen("/system/common/lib/libSceAudioIn.sprx", RTLD_LAZY)`.
  3. Fallback a `sceKernelLoadStartModule` + `sceKernelDlsym` (`libkernel_web.so` / `libkernel.so`).
- **Símbolos exactos:**
  ```c
  int sceAudioInInit(void);
  int sceAudioInOpen(int32_t user_id, int32_t type, int32_t index,
                     uint32_t len, uint32_t freq, uint32_t param);
  int sceAudioInInput(int32_t handle, void *ptr);
  int sceAudioInClose(int32_t handle);
  ```
- **Estrategia de frecuencia para el Paso 3 (Eco Local):**
  1. Intentar primero **48 kHz mono S16** (`type = 0` `VOICE_CHAT`, `param = 0`, `len = 512` o `768`).
  2. Si el firmware rechaza 48 kHz, caer automáticamente a **16 kHz mono S16** (`len = 256`, como *Smoke*) con *upsampling* lineal ×3 hacia 48 kHz estéreo.
- **Mute físico del DualSense:** detectar secuencias consecutivas de frames con pico exacto `0` (~3 s de ceros continuos, como en *Smoke*).

---

## 4. Estabilidad en PS5 (anti-panic y persistencia sobre juegos)

- **Hilos `pthread` dedicados:** separar captura (micrófono) y reproducción (altavoces/auriculares) con pila explícita de `128 KB` (`pthread_attr_setstacksize`).
- **Buffer y mezcla:** *ring buffer* potencia de 2 con recorte de latencia (*trim*) si supera el umbral de cola, más *soft-clipper* `int16_t` para evitar saturación.
- **Recuperación automática:** ante cualquier retorno `< 0` en `sceAudioInInput` o `sceAudioOutOutput`, cerrar el handle, esperar brevemente y reabrir (soporta cambios de auriculares/HDMI y transiciones menú ↔ juego).
- **Restricción de puertos para Fase 2:** el firmware PS5 reserva TCP `43000–43999` devolviendo `EACCES`; nuestro panel web en `:8095` queda fuera de ese rango.
