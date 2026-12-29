# Arquitectura Autónoma Nativa en PS5 (`PartyLink`)

## 1. Visión General (Sin PC en Tiempo de Ejecución)
El sistema corre íntegramente en la PS5 (`FW 14.00`) como un demonio nativo con panel web embebido (`http://<IP_PS5>:8095/`) accesible desde cualquier navegador (iPhone, Android o PC en la misma red local) y futura interfaz homebrew instalable.

- **Nodo único en PS5 (`partylink.elf`)**:
  - **Subsistema de Audio (`ScePartyDaemon` cave + SPSC rings)**: Captura micrófono (`libSceAudioIn`, 48 kHz / fallback 16 kHz mono 256 muestras) y reproduce voz en el puerto `VOICE` (`libSceAudioOut`, 48 kHz estéreo) sin suspenderse al abrir juegos.
  - **Códec Opus (`libopus 1.5.2` estático)**: Codificación/decodificación a 16 kHz / 40 kbps (CELT/VOIP) y remuestreo 48↔16 kHz.
  - **Persistencia (`/data/partylink/config.json`)**: Almacena `npsso`, `duid` (122 hex generado una vez), `volume_pct`, `muted`, `deafened`, `audio_mode` y `web_port`.
  - **Servidor Web Embebido (`:8095`)**: UI móvil/PC y API REST (`/api/status`, `/api/audio`, `/api/config`, `/api/stop`).

---

## 2. Flujo de Autenticación y Sesión PSN (Siguiente Paso: Fase 2.3)
Basado en las referencias analizadas (`CrossParty`, `voxchat`) y librerías disponibles en `ps5-payload-sdk` (`libSceSsl.so`, `libSceHttp.so`, `libSceNet.so`):

1. **Token `npsso` + `duid` -> `access_token` (OAuth 2.0)**
   - El usuario introduce su cookie `npsso` (64 caracteres) desde el panel web (`POST /api/config`), guardándose localmente con permisos `0600` (nunca se expone en logs ni en `GET /api/status`).
   - Intercambio inicial:
     - `GET https://ca.account.sony.com/api/authz/v3/oauth/authorize` (con cookie `npsso=...`, `duid`, `client_id=09515159-7237-4370-9b40-3806e67c0891`, `scope=psn:mobile.v2.core psn:clientapp`, `redirect_uri=com.scee.psxandroid.scecompcall://redirect`) -> obtiene `code`.
     - `POST https://ca.account.sony.com/api/authz/v3/oauth/token` -> devuelve `access_token` y `refresh_token`.
2. **Lista de Amigos y Presencia**
   - `GET https://m.np.playstation.com/api/userProfile/v1/internal/users/me/friends` (paginado + perfiles/presencia).
3. **Grupos de Voz (`sessionManager` v2)**
   - Listar grupos activos / crear o unirse a un grupo:
     - `GET / POST https://m.np.playstation.com/api/sessionManager/v2/partySessions`
     - `POST https://m.np.playstation.com/api/sessionManager/v2/partySessions/{sessionId}/members`

---

## 3. Voz WebRTC en Tiempo Real (Fase 2.4)
- **Señalización PSN (`rtcBridge`)**:
  - `POST https://m.np.playstation.com/api/rtcBridge/v1/bridges` -> creación del puente ICE/DTLS-SRTP.
  - `POST https://m.np.playstation.com/api/rtcBridge/v1/bridges/{bridgeId}/peers` -> intercambio SDP Offer/Answer.
- **Transporte Multimedia en PS5**:
  - ICE-Lite / STUN + DTLS 1.2 + SRTP (AES-CM-HMAC-SHA1-80) + SCTP DataChannel `"bridge"` (para señalización de estado de voz/hablantes).
  - Audio Opus: 16 kHz / 40 kbps conectado directamente a `mic_ring` y `spk_ring` de `audio_cave` mediante `psn_opus`.

---

## 4. Hoja de Ruta de Pantalla Compartida (Share Screen - Fase 3+)
1. **Receptor (Ver pantalla de amigos en PS5)**:
   - Señalización sobre `wss://bfe-prod.playstation-cloud.com` usando protocolo `protoo` + `mediasoup` (consumidor RTP H.264 + Opus).
   - Decodificación H.264 por hardware (`libSceVideodec2`) y renderizado en ventana/overlay (`libSceVideoOut.so`).
2. **Emisor (Compartir pantalla de juego desde PS5)**:
   - Captura de framebuffer del juego mediante `libSceAvCapture` / `SceVideoRecording` y publicación por `mediasoup` hacia `bfe-prod`.
