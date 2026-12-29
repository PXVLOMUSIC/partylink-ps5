# Estado del Proyecto: PartyLink (PS5) — v1.0.0

## Resumen de la versión 1.0.0

**PartyLink** (`PPSA99500`) es una aplicación homebrew nativa de PlayStation 5 (BigApp + demonio de fondo `partylink.elf`) que permite conectarse a grupos de voz de PlayStation Network, lista de amigos, mensajería, clips de vídeo y pantalla compartida en consolas liberadas sin vincular la cuenta de PSN al perfil del sistema.

## Componentes actuales

- **`ps5-bigapp/` (`PPSA99500`)**: Interfaz nativa a 60 fps para PS5 con control completo con DualSense, notificaciones integradas estilo PlayStation, reproductor HD de videoclips (`960×540@60fps` + AAC 48 kHz), previsualización de imágenes, notas de voz y enlaces de YouTube, y arranque automático del demonio embebido `assets/partylink.elf`.
- **`ps5-payload/` (`partylink.elf`)**: Demonio autónomo en C con audio en segundo plano (`ScePartyDaemon` + `libSceAudioIn`/`libSceAudioOut`), WebRTC nativo (`ICE` + `DTLS-SRTP` + `Opus 48 kHz` + canal lógico E2E `rtcBridge`), cliente Sony Push WebSocket (`np-pushpacket`) para presencia real y notificaciones instantáneas, y servidor web embebido (`:8095`) multiidioma.
- **Almacenamiento en consola:** `/data/partylink/` (`config.json`, `favorites.json`, `peer_prefs.json`).
