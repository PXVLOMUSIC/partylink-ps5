# Diseño del PoC Seguro: Captura H.264 Hardware (`libSceAvcap2`) y Modo Autónomo

## 1. Principio de privacidad y seguridad
- **Cero llamadas a servidores de PlayStation** durante las pruebas de captura local (`avcap_probe`) y empaquetado RTP.
- **Sin reemplazar `SceAvCapture`**: la captura actúa siempre como **cliente** de `libSceAvcap2.sprx`, igual que `SceRemotePlay`, respetando el *ring buffer* de *Save Recent Gameplay*.
- **Perfil conservador**: `1280×720 @ 30 fps`, bitrate `2.5–4.0 Mbps`, *keyframe* cada 1–2 s.

## 2. Símbolos a resolver dinámicamente (`sceKernelDlsym`) en FW 14.00
`libSceAvcap2.sprx` no forma parte de los stubs de `ps5-payload-sdk`; se resuelve en tiempo de ejecución igual que `libSceAudioOut` / `libSceAudioIn`:
- `sceAvcap2Initialize()` / `sceAvcap2Terminate()`
- `sceAvcap2GetVideoOutMode(int *video_out_mode)`
- `sceAvcap2EnableScanInEncode(void)`
- `sceAvcap2OpenVideo(const void *params, int *out_handle)`
- `sceAvcap2Start(int handle)`
- `sceAvcap2SetVideoBitrate(int session, void *rate_block)`
- `sceAvcap2GetNonVclNalUnitStream(int session, void *blob)` *(SPS/PPS)*
- `sceAvcap2RequestKeyFrame(int session)`
- `sceAvcap2ReadVideo(int session, void *buf, size_t max_len, void *meta, ...)`
- `sceAvcap2OpenAudio(const void *audio_params, int *audio_handle)` *(48 kHz estéreo mezcla sistema)*

## 3. Fases de validación (sin tocar la cuenta PSN)
1. **Offline (ya completado):** `psn_h264_packetize` ↔ `psn_h264_depacketize` (RFC 6184 `Single NAL` + `FU-A`, MTU `<= 1200`).
2. **Sondeo en consola (`avcap_probe` read-only):** cargar `libSceAvcap2.sprx` y verificar únicamente qué símbolos resuelven en FW 14.00 y qué devuelve `sceAvcap2GetVideoOutMode`. **No** abrir sesión de vídeo hasta confirmar los símbolos.
3. **Captura local a navegador:** abrir sesión `720p30`, enviar los NAL units por `GET /api/psn/share/video` al `<canvas>` local de `http://<PS5-IP>:8095/`.
4. **Cierre limpio obligatorio:** parar captura al cerrar la sesión y comprobar que *Save Recent Gameplay* sigue grabando clips con normalidad.

## 4. Independencia total del PC
- Ruta en consola: `/data/partylink/partylink.elf` (+ `config.json` y `favorites.json`).
- **Aranque automático idempotente:** antes de lanzar el binario, comprobar que el puerto TCP `:8095` **no** esté escuchando para impedir instancias duplicadas.
- **Lanzador instalable:** usar `assets/icon0.png` (`512×512`) y `assets/pic0.png` (`1920×1080`) ya generados para el acceso directo en el menú de la PS5.
