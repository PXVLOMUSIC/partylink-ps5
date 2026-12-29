# Arquitectura del Sistema: PartyLink (PS5)

## Visión general (2 nodos en LAN)
1. **Nodo Consola (`ps5-payload/`, C/C++ `.elf`):**
   - Cargado mediante `elfldr` en el puerto TCP `9021`.
   - Captura micrófono (`libSceAudioIn`) y mezcla voz entrante sobre juegos activos (`libSceAudioOut`).
   - Codifica/decodifica tramas PCM de 20 ms (48 kHz) con `libopus` (Fase 2).
   - Transporte UDP no bloqueante con *jitter buffer* ligero + micro-servidor HTTP local para control (Fase 2).
2. **Nodo Puente (`pc-bridge/`, Python en Windows):**
   - Gestiona la sesión de PSN (Nivel A: audio virtual con PS App; Nivel B: OAuth `npsso` + WebRTC).
   - Retransmite el flujo bidireccional por UDP hacia la IP local de la PS5.

## Mapa de puertos (LAN)
| Puerto | Protocolo | Dirección | Uso | Fase |
|---|---|---|---|---|
| `9021` | TCP | PC → PS5 | Carga de payload `.elf` en `elfldr` y lectura de `stdout` | Fase 1 |
| `9099` | UDP | PS5 → PC | Logs de depuración en tiempo real (`net_log` / `log_listener.py`) | Fase 1 |
| `8095` | TCP | PC/Móvil → PS5 | Panel web embebido de control (IP puente, volumen, mute, stats) | Fase 2 (reservado) |
| Por definir | UDP | Bidireccional | Flujo de audio Opus entre PS5 y Nodo Puente | Fase 2 (reservado) |

## Restricciones técnicas en PS5 (`x86_64-sie-ps5`)
- Enlace dinámico contra `.sprx` del sistema mediante stubs (`libkernel_web.sprx`, `libSceLibcInternal.sprx`, `libSceNet.sprx`).
- El paquete base `ps5-payload-dev/sdk v0.50` incluye `target/lib/libSceAudioOut.so`, pero **no** incluye `libSceAudioIn.so` ni cabeceras `audio*.h`. En **Fase 1 - Paso 2** se analizará cómo resolver `libSceAudioIn` y las firmas exactas (`sceKernelLoadStartModule`/`sceKernelDlsym` o stubs desde `.sprx` descifrados).
- Logger UDP siempre no bloqueante (`MSG_DONTWAIT`, buffer fijo en pila) y manejo explícito de errores para evitar *kernel panics* o bloqueos de red.
