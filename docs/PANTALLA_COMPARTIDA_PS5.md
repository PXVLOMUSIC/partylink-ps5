# Estudio de Viabilidad: Pantalla Compartida (Share Screen) en PS5

## 1. Resumen Ejecutivo
| Funcionalidad | Viabilidad en PS5 (`FW 14.00`) | Complejidad | Fase prevista |
| :--- | :--- | :--- | :--- |
| **Ver pantalla compartida de un amigo** | **Alta (100 % viable)** | Media | Fase 3 |
| **Compartir nuestra pantalla de juego** | **Media-Alta (viable vía `SceShellCore` / `libSceAvCapture`)** | Alta | Fase 4 |

---

## 2. Cómo funciona el receptor (Ver retransmisión de un amigo)
Analizado directamente sobre el protocolo real de PSN (`ShareScreenApi`, `PartySessionClient` y `ProtooClient`):

1. **Detección del streamer en el grupo:**
   - En `GET /api/sessionManager/v2/partySessions?view=v3`, los miembros que retransmiten tienen `isOnShareScreen: true`.
   - Para solicitar el paso de *preview* a emisión real, se envía un paquete binario Miranda (`miranda:12`, `category=1, type=4, payload=2`) vía `POST /v2/partySessions/{id}/customMessage`.
   - El emisor publica en su `customData1` (JSON/Base64) el objeto `broadcastInfo` con `hash`, `sessionID`, `sfuID`, `signalingServerAddress` y `signalingServerPort` (`3443`).
2. **Autorización en `bfe-prod.playstation-cloud.com`:**
   - `GET https://bfe-prod.playstation-cloud.com/v1/broadcast/sessionId` -> `viewerSessionId`.
   - `POST https://bfe-prod.playstation-cloud.com/v3/broadcast/sessions/{viewerSessionId}/authorize/view` con `broadcastInfo`, `partySessionId`, `platform: "MOBILE_APP"` y `userToken` (nuestro JWT) -> devuelve `sessionData`.
3. **Señalización `protoo` + `mediasoup` (WebSocket TLS):**
   - Conexión a `wss://<signalingServerAddress>:<port>/ws?data=<sessionData>` con subprotocolo `protoo`.
   - Secuencia: `getRouterRtpCapabilities` -> `createWebRtcTransport` -> `connectWebRtcTransport` -> `consume` (pistas H.264 vídeo + Opus audio).
4. **Decodificación y salida en PS5:**
   - El transporte DTLS-SRTP reutiliza el mismo motor `mbedTLS` + `psn_srtp` de la Fase 2.4.
   - Salida visual: `libSceVideoOut.so` ya está disponible en `/opt/ps5-payload-sdk/target/lib/libSceVideoOut.so`; se puede renderizar en pantalla nativa de PS5 (decodificando H.264 con `libSceVideodec2.sprx` o un decodificador software ligero) y también reenviar al panel web.

---

## 3. Cómo funciona el emisor (Compartir nuestra pantalla de juego)
1. **Captura de vídeo y audio del juego:**
   - En PS5 (`SceRedisServer`), el proceso del payload no tiene acceso directo al framebuffer del juego.
   - Requiere una *code cave* o módulo en `SceShellCore` / `SceVideoRecording` usando `libSceAvCapture` (`sceAvCaptureOpen` / `sceAvCaptureGetVideoData`), siguiendo el patrón probado en `ps5-discord-ng` (`stream_avcap.c`).
   - El audio del juego se mezcla o captura desde `libSceAudioOut` / `AvCapture` sin interferir con el micrófono de `ScePartyDaemon`.
2. **Codificación H.264 + Publicación `mediasoup`:**
   - Codificación hardware H.264 (`libSceVenc.sprx` o `VideoCore`), publicación como *Producer* en `bfe-prod` (`authorize/broadcast` + `produce` en `protoo`), y publicación de `broadcastInfo` en nuestro `customData1` mediante `PATCH /v2/partySessions/{id}/members/me`.

---

## 4. Conclusión
- **Paso inmediato (Fase 2 - Paso 4):** Terminar el motor **WebRTC `rtcBridge` (ICE/STUN + DTLS-SRTP + Opus 16 kHz)** para hablar y escuchar en los grupos de PSN. Ese mismo motor criptográfico y RTP servirá directamente como base para **ver pantallas compartidas en Fase 3**.
