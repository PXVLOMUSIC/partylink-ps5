<p align="center">
  <img src="assets/banner.jpg" alt="PartyLink Banner" width="780" />
</p>

<h1 align="center">PartyLink para PS5</h1>

<p align="center">
  <a href="README.md">English</a> · <strong>Español</strong>
</p>

<p align="center">
  <strong>🚀 La PRIMERA aplicación homebrew nativa de PlayStation 5 del mundo que conecta consolas liberadas y consolas sin liberar (stock) en grupos de voz oficiales de PSN — 100 % autónoma en PS5, con voz en segundo plano mientras juegas, sin vincular tu cuenta a la consola y sin usar Discord.</strong>
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Release-v1.1.1-0070d1?style=for-the-badge" alt="Release v1.1.1" />
  <a href="https://prosperostore.net/app/PPSA99501/"><img src="https://img.shields.io/badge/Prospero_Store-Instalaci%C3%B3n_1_Clic-f59e0b?style=for-the-badge" alt="Prospero Store" /></a>
  <img src="https://img.shields.io/badge/Plataforma-PS5%20Homebrew%20(PPSA99501)-1e293b?style=for-the-badge" alt="PS5 Homebrew" />
  <img src="https://img.shields.io/badge/Voz-Opus%2048%20kHz%20WebRTC-22c55e?style=for-the-badge" alt="Opus 48 kHz" />
  <img src="https://img.shields.io/badge/V%C3%ADdeo-Clips%20HD%20960x540@60fps-38bdf8?style=for-the-badge" alt="Clips HD" />
  <img src="https://img.shields.io/badge/Idiomas-7%20(ES%2FEN%2FFR%2FDE%2FPT%2FAR%2FZH)-a855f7?style=for-the-badge" alt="7 Idiomas" />
  <img src="https://img.shields.io/badge/Licencia-MIT-slate?style=for-the-badge" alt="Licencia MIT" />
</p>

---

## Descripción

**PartyLink** (`PPSA99501`) es una aplicación homebrew nativa de PlayStation 5 con su propio demonio de fondo integrado (`partylink.elf`). Te permite unirte a **grupos de voz oficiales de PlayStation Network**, hablar con amigos que tengan **PS5, PS4 o la PlayStation App sin consola liberada**, ver mensajes y videoclips HD, y **seguir hablando en segundo plano mientras juegas** — todo sin iniciar sesión con tu cuenta de PSN en el perfil del sistema de la consola.

Funciona de forma **100 % autónoma en la PS5** (no hace falta PC en tiempo de ejecución) e incluye un panel web para móvil/PC en `http://<IP-PS5>:8095/`.

> [!IMPORTANT]
> **Qué ES y qué NO es PartyLink**
> PartyLink **NO** es un mod ni un bypass para jugar multijugador online en una PS5 liberada. Es exclusivamente una aplicación social y de grupos de voz para poder hablar y chatear con tus amigos en consolas originales sin depender de Discord.

> [!WARNING]
> **Seguridad de la cuenta, aislamiento técnico y riesgo de baneo**
> Conectarse a servicios de PlayStation Network desde una consola liberada siempre conlleva un riesgo inherente y **nadie puede garantizar un 0 % de riesgo de baneo**.
> - **Cómo funciona por dentro:** el sistema operativo de la PS5 **nunca** inicia sesión en PSN ni vincula tu cuenta al perfil de la consola, así que puedes mantener bloqueadas las actualizaciones de firmware de Sony por DNS como siempre. PartyLink usa su propio cliente HTTPS/WebRTC independiente (`mbedTLS`) que se comunica únicamente con las **APIs móviles de la PlayStation App** mediante OAuth móvil (`npsso`), sin tocar el stack de PSN del sistema, sin enviar nunca tu Console ID (`IDPS`) ni versión de firmware, y sin publicar Share Screen saliente.
> - **Nunca metes tu email ni contraseña en la app:** solo pegas el token `npsso` obtenido desde la web oficial de Sony, que se guarda únicamente en local en tu PS5 (`/data/partylink/config.json`).
> - Usar tu cuenta principal queda estrictamente **bajo tu responsabilidad**. El autor la utiliza personalmente sin problemas hasta la fecha; si algún día ocurriera cualquier incidencia, se avisaría públicamente al instante.

> [!NOTE]
> **Código abierto y transparencia**
> PartyLink es un proyecto gratuito y sin ánimo de lucro creado con desarrollo asistido por IA para resolver un problema real y aportar a la comunidad de PS5. Todo el código fuente está abierto bajo licencia MIT para que cualquiera pueda auditarlo, compilarlo, traducirlo o mejorarlo.

---

## Capturas en PS5

<p align="center">
  <img src="assets/screenshots/04_sala_de_voz.jpg" alt="Sala de voz activa con espectro de micrófono y volumen por amigo" width="780" />
  <br />
  <em>Sala de voz activa — espectro de micrófono en tiempo real, volumen/silencio por amigo y voz mezclada en segundo plano mientras juegas</em>
</p>

| Centro social (Amigos y Grupos) | Ajustes, Temas y Notificaciones Interactivas |
| :---: | :---: |
| <img src="assets/screenshots/01_social.jpg" alt="Centro social" width="420" /> | <img src="assets/screenshots/05_ajustes_notificacion.jpg" alt="Ajustes y notificaciones" width="420" /> |
| **Chat de grupo e imágenes compartidas** | **Previsualización y reproducción de clips HD** |
| <img src="assets/screenshots/02_chats_imagenes.jpg" alt="Imágenes en chat" width="420" /> | <img src="assets/screenshots/03_chats_videoclip.jpg" alt="Videoclip en chat" width="420" /> |

---

## Características principales

- **App nativa de PS5 a 60 fps (`PPSA99501`):** interfaz controlada íntegramente con el DualSense, perfiles de amigos (avatares, biografía, PS Plus y trofeos), acciones sociales (añadir, aceptar/rechazar solicitudes, eliminar, bloquear) y arranque automático del demonio integrado.
- **Voz en grupo en segundo plano (`Opus 48 kHz` por WebRTC):**
  - Captura el micrófono del DualSense o auriculares (`libSceAudioIn`) y mezcla la voz entrante sobre los juegos activos (`libSceAudioOut` mediante `ScePartyDaemon`) — **puedes cerrar PartyLink y abrir cualquier juego sin salir de la llamada**.
  - WebRTC nativo (`ICE` + `DTLS-SRTP` + `Opus 48 kHz` + canal lógico E2E `rtcBridge`) para llamadas estables y de baja latencia.
  - Volumen individual por amigo (`0–200 %`) y silencio guardados entre sesiones, ganancia de micrófono, volumen general, silenciar/ensordecer y selección de salida (**Auriculares / Mando / TV**).
- **WebSocket Push real de Sony (`np-pushpacket`):**
  - Presencia en línea real (tus amigos en PS5 / PlayStation App te ven conectado) y detección de estado en línea en **PS5, PS4, PlayStation App y PC**.
  - Notificaciones interactivas dentro de la app con barra de tiempo animada, duración/sonido personalizables y botones rápidos (**Unirse** / **Contestar**). Al salir de la app, los avisos saltan como notificaciones del sistema.
- **Mensajería y multimedia:**
  - Chat de grupo y mensajes directos en tiempo real, packs de stickers, visor de imágenes, notas de voz y previsualización automática de enlaces de YouTube (miniatura + título).
  - **Reproductor integrado de videoclips HD (`960×540 @ 60 fps` + AAC 48 kHz):** reproduce clips compartidos en los chats directamente en la PS5 con pausa y avance/retroceso, silenciando automáticamente la música del menú.
- **Cambiador de voz en tiempo real, Soundboard y RNNoise:** 8 perfiles de voz (Normal, Demonio, Ardilla, Robot, Walkie-Talkie limpio, Cueva, Narrador, Iglesia) + perfiles propios, 10 sonidos reales con anti-eco automático para el DualSense + subida de `.WAV` propios, supresión de ruido RNNoise y Noise Gate.
- **Visor de Pantalla Compartida (En desarrollo — No disponible todavía):** ver la pantalla compartida de amigos (Share Screen entrante) está todavía en desarrollo y por ahora no funciona de forma estable.
- **Panel Web para móvil/PC (`http://<IP-PS5>:8095/`), Test de red y Actualizador opcional:** controla llamadas, volumen, efectos de voz, sonidos (con los 10 `.WAV` de serie y subida de `.WAV` propios), chat y ajustes desde el móvil sin salir del juego. Incluye **7 idiomas** (`ES`, `EN`, `FR`, `DE`, `PT`, `AR` con soporte RTL completo, `ZH` chino simplificado), **8 temas degradados**, **Test de red/DNS/elfldr integrado** y actualizaciones opcionales desde GitHub verificadas por SHA-256.

---

## Guía de instalación

### Opción A — Instalación en 1 clic desde Prospero Store (Recomendado)
Abre **Prospero Store** en tu PS5, busca **PartyLink (`PPSA99501`)** y pulsa **Instalar** (ficha web: https://prosperostore.net/app/PPSA99501/).

### Requisitos
- Una PlayStation 5 liberada con **`elfldr` activo en el puerto `9021`** (necesario para que PartyLink autolance su demonio `partylink.elf`), **FTP** (`ftpsrv` / `etaHEN`) e **Itemzflow** o **Homebrew Launcher**.
- Conexión a internet activa en la PS5.
- **Compatible con NanoDNS / Nomadic / Al-Azif activado (Bypass DNS automático para PSN):** desde **`v1.1.1`**, puedes **mantener NanoDNS (`62.210.38.117`), Al-Azif o cualquier DNS bloqueador de actualizaciones activado** en tu PS5. Cuando el DNS del sistema bloquea las APIs móviles de PSN (`0.0.0.0`, `127.0.0.1`, etc.), PartyLink resuelve automáticamente solo sus llamadas internas vía UDP (`8.8.8.8` / `1.1.1.1` / `9.9.9.9`) + fallback HTTPS DoH (`8.8.8.8:443`), manteniendo las actualizaciones de firmware de Sony 100 % bloqueadas a nivel de sistema (`UpdDNS:BLK`).
- **Cuenta de PlayStation Network activada:** cualquier cuenta de PSN que haya iniciado sesión **al menos una vez** en una PS4 o PS5 original (aunque luego borraste el usuario local de la consola). *Nota: las cuentas nuevas creadas solo desde web/móvil no pueden crear ni entrar en grupos de Sony hasta iniciar sesión una vez en una PlayStation real.*

> [!IMPORTANT]
> **Compatibilidad de firmware:** confirmado funcionando en **PS5 Firmware 14.00** y **14.23** (¡con NanoDNS activado!). Compilado con el último `ps5-payload-sdk` incluyendo offsets de **14.40 / 14.42**. Si lo pruebas en otro firmware, abre un *Issue* en GitHub con tu versión de FW, `elfldr` y `/data/partylink/last_error.log` o `http://<IP-PS5>:8095/api/log`.

---

### Opción B: Instalación manual (FTP / USB)

1. **Descarga la última versión**
   Ve a la sección [Releases](https://github.com/PXVLOMUSIC/partylink-ps5/releases) y descarga **`PartyLink-v1.1.1-PPSA99501.zip`**.

2. **Descomprime el archivo**
   Obtendrás una carpeta llamada `PPSA99501` con `eboot.bin`, `sce_sys/` y `assets/partylink.elf`.

3. **Copia `PPSA99501` a tu PS5**
   - **Por FTP (recomendado):** conéctate con FileZilla o WinSCP (puerto habitual `2121`) y sube la carpeta `PPSA99501` completa a:
     ```text
     /data/homebrew/PPSA99501
     ```
   - **Por USB:** copia `PPSA99501` a un pendrive y pásala a `/data/homebrew/PPSA99501` con el gestor de archivos de Itemzflow o PS5-Xplorer.

4. **Abre PartyLink**
   - Abre **Itemzflow** (o **Homebrew Launcher**) y lanza **PartyLink**.
   - Al arrancar, PartyLink lanza automáticamente su demonio de fondo (`assets/partylink.elf`). No necesitas enviar ningún payload desde un PC.

---

### Opción B: Solo demonio de fondo (Panel Web en móvil/PC)

Si prefieres no abrir la app en la TV y manejar todo desde el navegador del móvil:

1. Descarga **`partylink.elf`** desde [Releases](https://github.com/PXVLOMUSIC/partylink-ps5/releases).
2. Envíalo a `elfldr` en el puerto `9021`:
   ```bash
   python scripts/deploy_ps5.py <IP-PS5> partylink.elf
   ```
3. Abre `http://<IP-PS5>:8095/` desde cualquier navegador en la misma red local.

---

### Inicio de sesión inicial (Token `npsso`)

PartyLink utiliza el token `npsso` de 64 caracteres de la web oficial de Sony (nunca introduces tu email ni contraseña en la app). Solo tienes que hacerlo **una vez** (la sesión se renueva sola).

1. En el navegador de tu móvil o PC, inicia sesión en **[playstation.com](https://www.playstation.com/)**.
2. En ese mismo navegador, abre:
   ```text
   https://ca.account.sony.com/api/v1/ssocookie
   ```
3. Verás una respuesta corta como esta:
   ```json
   {"npsso":"xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"}
   ```
4. Copia los 64 caracteres que hay entre comillas (sin las comillas).
5. Pégalo en PartyLink usando cualquiera de estas dos formas:
   - **Desde tu móvil/PC (lo más cómodo):** abre `http://<IP-PS5>:8095/`, ve a **Ajustes → Cuenta PSN**, pega el `npsso` y pulsa **Guardar**.
   - **Directamente en la PS5:** abre **PartyLink → Ajustes → Cuenta PSN** e introduce el código.

> [!TIP]
> **Seguir en llamada mientras juegas**
> Si sales de PartyLink al menú de la PS5 o abres un juego **sin pulsar "Salir del grupo"**, tu llamada de voz se mantiene activa en segundo plano. Cuando quieras desconectarte, vuelve a entrar en PartyLink (o en `http://<IP-PS5>:8095/` desde el móvil) y pulsa **Salir del grupo**.

---

## Controles DualSense

| Botón | Acción |
| --- | --- |
| **Cruceta / Stick izquierdo** | Navegar por menús, listas y tarjetas (mantén pulsada la cruceta para desplazamiento rápido) |
| **L1 / R1** | Cambiar de pestaña (**Social**, **Chats**, **Grupo**, **Ajustes**) |
| **Equis (`X`)** | Seleccionar / Abrir perfil / Unirse al grupo / Reproducir o pausar vídeo |
| **Círculo (`O`)** | Volver / Cerrar ventana / Salir del reproductor |
| **L2 / R2** | Retroceder / avanzar en el reproductor de videoclips HD |
| **Options** | Actualizar / acciones rápidas |

---

## Agradecimientos

- **[@Ghassenmega7](https://x.com/Ghassenmega7)** — Muchas gracias por las pruebas reales, los diagnósticos y confirmar el soporte en **PS5 Firmware 14.23** y el bypass automático de **NanoDNS** en `v1.1.1`.

---

## Licencia y aviso legal

Publicado bajo **[Licencia MIT](LICENSE)**.

Este proyecto tiene fines estrictamente educativos y de investigación homebrew en hardware de tu propiedad. No incluye SDKs propietarios ni recursos con derechos de autor de Sony. PlayStation, PS5, DualSense y PlayStation Network son marcas registradas de Sony Interactive Entertainment Inc.
