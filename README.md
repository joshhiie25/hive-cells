# hive-cells

Pipeline de CI y adaptadores de emulador (cells). Compila los tags de cada proyecto upstream como cell, la firma y publica `index.json` firmado.

## Catálogo inicial (Nintendo)

| Fase | Cell candidata | Sistemas |
|---|---|---|
| 1 | mGBA (multiplataforma) y GBA.emu / GBC.emu (nativos, ligeros): varias cells por sistema | GB, GBC, GBA |
| 2 | Nestopia (NES) y bsnes (SNES), núcleos independientes: NES.emu ya no encaja y Snes9x tiene licencia no comercial | NES, SNES |
| 3 | Dolphin | GC, Wii |

Cada cell declara en su manifest qué sistemas atiende y cada sistema declara su compañía.

## Lista upstream

`upstream/emuladores.csv` es la lista de emuladores y repositorios aportada por el usuario (copia sin cambios).
Las URLs y licencias no están verificadas todavía: comprobar cada una antes de fijar el submódulo.
Los emuladores GBA.emu, GBC.emu, NES.emu, Snes9x EX+, MD.emu y NEO.emu salen del mismo repositorio (`emu-ex-plus-alpha`).

## Reglas

- Los upstream se fijan por tag (submódulo). Los parches propios deben ser mínimos.
- Si un parche no se aplica sobre un tag nuevo, el CI avisa; no se resuelve en automático.
- Las claves de firma no se guardan en el repositorio.
- Revisar la licencia de cada upstream antes de redistribuir binarios.

## Estado

- `cells/mgba`: primera cell (GB, GBC, GBA) sobre mGBA 0.10.5 (submódulo fijado al tag, licencia MPL-2.0). Compila en Windows (MSVC) y Android arm64 (NDK). La prueba de humo (`tests/smoke_host.c`) pasa en ambos, usando una ROM sintética: carga por descriptor, fotogramas, audio, estados, reset y recarga. La prueba corre para `gba`, `gb` y `gbc` (`smoke_host <cell> <dir> mgba <sistema>`; `ctest` ejecuta los tres), con una ROM sintética de cada sistema.
- `cells/gba_emu`: segunda cell para GBA, sobre GBA.emu (`emu-ex-plus-alpha`). Va fijada a un **commit** (`1c12fac`, versión `2026.12.14`), porque ese repo no tiene releases; `build_android.py` lo comprueba y el vigilante de upstream la salta. El submódulo es un checkout *sparse* (`GBA.emu`, `imagine/include`, `EmuFramework/include`; lista en `cells/gba_emu/sparse`): hay que hacer `git -C cells/gba_emu/upstream sparse-checkout set GBA.emu imagine/include EmuFramework/include` en el CI. El núcleo VBA-M de GBA.emu se compila **sin tocar el upstream**: `cmake/patch_core.cmake` copia `src/core` al build cambiando solo las líneas `import ...;` (C++ modules), `src/shim` imita lo poco que el núcleo usa de Imagine, y `src/hive_gbaemu.cc` reemplaza `Main.cc` y `VbamApi.cc` (portados casi tal cual, con su licencia). Usa el núcleo en C portable (`C_CORE`), no el ensamblador x86. Licencia GPL-3.0-or-later (la tabla del CSV decía GPLv2: la cabecera del código dice GPLv3+; confirmar `COPYING.GPL` antes de redistribuir). Pasa la misma prueba de humo en el Thor (Android 13) y, con la misma ROM, dibuja píxel por píxel igual que mGBA. Probada en el Thor con una ROM comercial real (Megaman Zero 1): título, menú, entrada por mando (Start/A) y la intro de una partida nueva, a ~60 fps con el audio como reloj, y con el mismo resultado que mGBA. Ojo: tras pulsar Start ese juego tarda ~10 s en pasar del título al menú, no es un fallo. Sin probar: el sonido audible, save states entre versiones, guardado de batería con un juego real, GB/GBC (esta cell es solo GBA), cheats (no soportados), BIOS real (`gba_bios.bin` opcional) y rendimiento con juegos pesados.
- `tools/publish.py` arma el árbol de releases y firma el índice (ver abajo). Probado de punta a punta con Hive en un AYN Thor.
- GB/GBC: probado con la ROM sintética (Windows y Thor) y con un Pokémon Plata real en el Thor (color, menú, mando, 61 fps). Hallazgo: un núcleo GB sin ROM cargada informa 256x224 (marco de Super Game Boy), no 160x144; la cell desactiva `sgb.borders` para que el tamaño sea siempre 160x144. Un juego con soporte SGB se ve sin ese marco. Sin probar: guardado en juego de GB/GBC (incluido el reloj RTC de Pokémon) y sonido audible.
- `cells/nestopia`: NES / Famicom sobre Nestopia 2.0.0 (submódulo fijado al tag, GPL-2.0-or-later). El núcleo `source/core` (~94 000 líneas, sin dependencias de frontend) se compila entero, sin zlib, y el adaptador `src/hive_nestopia.cc` usa su API pública (`Emulator`, `Machine`, `Video`, `Sound`, `Input`, `User`). Biblioteca de 2,3 MB (sin símbolos). Pasa la prueba de humo con una ROM iNES sintética en Windows y en el Thor (`smoke_host <cell> <dir> nestopia nes`), y corre Super Mario Bros real en el Thor: título, Start, mundo 1-1, d-pad, ~60 fps.
  - Audio: Nestopia es mono; la cell lo duplica a estéreo. Vídeo 256x240 sin filtro, píxeles cuadrados.
  - Batería: Nestopia entrega la RAM al descargar el cartucho (`<save_dir>/battery.sav`); un cierre brusco del proceso la pierde (`shortcut` en `cell_flush_saves`).
  - Sin probar: guardado de batería con un juego real, estados con un juego real, sonido audible, mando físico, PAL, FDS, y la base de datos de cartuchos (`NstDatabase.xml`, no incluida: sin ella los mapeadores dudosos pueden fallar).
  - ZIP: la cell no descomprime (`NST_NO_ZLIB`); lo hace Hive antes de lanzar (ver README de `hive-core`). Probado: Super Mario Bros (E).zip desde Comb en el Thor.
- `cells/bsnes`: SNES / Super Famicom sobre bsnes v115 (GPL-3.0-only). Va fijada al **commit** del tag `v115` (`8e80d2f`), con versión `115.0.0` porque el esquema exige `X.Y.Z` y el tag no lo es; `build_android.py` lo comprueba y el vigilante de upstream la salta. El submódulo es el repo completo. El CMake compila las mismas unidades que el makefile de bsnes (`emulator`, `sfc/*`, `processor/{arm7tdmi,spc700,wdc65816}`, libco y el núcleo SameBoy que usa para Super Game Boy), sin la interfaz, sin filtros, sin lzma y sin OpenMP; `gsu`, `hg51b` y `upd96050` los incluyen las unidades de `sfc`, así que compilarlos aparte da símbolos duplicados. El adaptador `src/hive_bsnes.cc` sigue `target-libretro/program.cpp` (heurísticas de cartucho, manifiesto, ROM de arranque y base de placas desde `resources.hpp`) pero sin libretro. Biblioteca de 2,2 MB sin símbolos, alineada a 16 KB.
  - Vídeo: bsnes entrega fotogramas de 256 o 512 de ancho y 240 o 480 de alto; la cell recorta el overscan y reescala siempre a 512x448 (RGBX8888). Aspecto 8:7 de píxel (1,306 NTSC, 1,584 PAL); `GameActivity` solo usa el NTSC (`shortcut`).
  - Probado: prueba de humo con una ROM LoROM sintética en el Thor (512x448, 132 cuadros, audio, estados, reset, recarga), y con ROMs reales en `.zip` desde Comb: F-ZERO (Mode 7), Super Mario Kart (DSP-1, por HLE), Yoshi's Island (SuperFX2), Super Mario RPG (SA-1), Megaman X3 (Cx4) y Secret of Mana, todos a ~60 fps con el audio como reloj. El d-pad y Start mueven el menú de F-ZERO.
  - Sin probar: sonido audible, mando físico, guardado de batería y estados con un juego real, PAL, MSU-1, RTC, Super Game Boy, BS-X y los chips con firmware (DSP-n y ST-010 van por HLE, activado en `cell_init`). No se portaron los ajustes por título de `Program::load` (unos 15 juegos). Sin prueba en Windows: el `ctest` está registrado solo para compiladores no MSVC y no lo he compilado con clang.
- `cells/mupen64plus`: N64 sobre mupen64plus-core 2.6.0, rsp-hle 2.6.0 y GLideN64 (fijado por commit `a04081a`, sin tags; checkout parcial: solo `src`, `ini` y `licenses`), tres submódulos (`core` es el principal: `"source_dir": "core"` en `cell.json`, que `build_android.py` entiende y `publish.py` quita del manifest). **Hito 3 de 4: ya dibuja.** Solo Android arm64: usa el dynarec ARM64 del núcleo (`cmake` falla en otra ABI). Biblioteca de 3,0 MB sin símbolos, alineada a 16 KB, que solo exporta `hive_cell_entry`. Licencia efectiva: GPL-2.0 (GLideN64 es "versión 2", el núcleo "2 o posterior"); `cell.json` solo declara el núcleo, a revisar antes de redistribuir.
  - Cómo encaja: el núcleo exige SDL2 y carga plugins con `dlopen`; aquí no. `src/sdl_shim*` (hilos/mutex/tiempo con pthreads) sustituye a SDL; `src/core_stubs.c` reemplaza `eventloop.c`, `screenshot.c` y `vidext.c`; `src/hive_plugins.c` convierte los plugins en tablas de símbolos (`osal_dynlib_getproc` busca en ellas): rsp-hle (compilado con los símbolos renombrados `rsp_*`), un plugin de audio propio (remuestrea el DMA de la AI a 48 kHz estéreo), uno de mando (un controlador desde `set_pad()`, mapeo provisional) y uno de vídeo que reutiliza el *dummy* del núcleo. `gen_asm_defines.py` genera `asm_defines_gas.h` para el ensamblador del dynarec (el núcleo lo hace con bash y awk).
  - Reloj de cuadros: `M64CMD_EXECUTE` bloquea, así que el núcleo corre en su hilo y `run_frame()` se sincroniza con él. El reloj es `gfx.UpdateScreen()` (una vez por interrupción vertical): `new_frame()` no sirve, el núcleo solo lo llama cuando el juego manda una lista de dibujo. GLideN64 va detrás del mismo gancho (`g_update_screen` llama a `gl_UpdateScreen` y luego al gancho). El hilo del núcleo arranca en el primer `run_frame()`, no en `load()`: el plugin de vídeo necesita ya la ventana.
  - Prueba de humo (`tests/smoke_n64.c`, ROM z64 sintética con un IPL3 que programa el VI; se compila con `-DHIVE_N64_GFX=dummy`, el vídeo ficticio del núcleo, porque un ejecutable de `adb shell` no tiene ventana): pasa en el Thor con el intérprete puro, el intérprete con caché y el dynarec. Dos trampas del núcleo que costaron la depuración: solo arma la interrupción vertical si `V_INTR < V_SYNC` (arranca en 1023), y un bucle de una sola instrucción no hace avanzar su contador de ciclos.
  - **Vídeo (hito 3):** GLideN64 se compila con la lista de fuentes de Android de su CMake (sin Qt, sin el filtro de texturas, sin OSD) y sus funciones exportadas renombradas `gl_*`, igual que rsp-hle; también los nombres que define y que el núcleo define (`Config*`, `osal_*`). `src/hive_vidext.c` implementa la extensión de vídeo del núcleo (`CoreOverrideVidExt`) con EGL/GLES3 sobre la ventana que Hive entrega por `set_surface()`: todo el EGL corre en el hilo del núcleo (que es dueño del contexto); el otro hilo solo apunta la ventana y un contador, y el hilo del núcleo reengancha la superficie en el siguiente `SwapBuffers`. El tamaño de salida es el de la ventana (`Video-General/ScreenWidth/Height`). Sin ventana, la cell espera sin avanzar el núcleo. `mupen64plus.ini` y `GLideN64.custom.ini` van dentro de la biblioteca (`src/hive_data.c`, `.incbin`) y se escriben en la carpeta del sistema al iniciar: sin el primero GLideN64 se cae (`ConfigGetSharedDataFilepath` devuelve NULL) y el núcleo no conoce el tipo de guardado. Android no tiene `$HOME`: `XDG_DATA_HOME/CACHE_HOME/CONFIG_HOME` apuntan a carpetas de la cell, o `ConfigGetUserDataPath` devuelve NULL.
  - **Probado en el Thor (cell de desarrollo, no instalada):** Mario Kart 64 (tu ROM `.z64`): intro, menús y una carrera 3D completa a 61 fps con el audio como reloj, 4:3 en la pantalla superior, y el mando (Start y A) responde. El núcleo creó `.eep` y `.mpk` en `saves/n64/<sha1>/` (borrados después).
  - **Estados (hito 4):** `save_state`/`load_state` encolan el trabajo del núcleo (formato mupen64plus) y esperan su callback de fin: la carga se ejecuta en la siguiente interrupción, pero el guardado lo escribe la cola de trabajo del núcleo en otro hilo, así que contar cuadros no basta (espera hasta 3 s por intento). La prueba de humo guarda, comprueba el archivo (>1000 bytes), sigue corriendo, carga y rechaza un archivo inexistente. **Sin probar con un juego real** ni desde Hive: Hive aún no tiene botones de estado. Trampa de la ROM sintética: con un bucle de 3 instrucciones la interrupción siempre caía en el hueco de salto y el núcleo se saltaba el trabajo; se usa un bucle de 7.
  - **Sin hacer:** audio audible (el log marca muestras, no lo oí), mando físico y mapeo definitivo (C-buttons provisionales), PAL a 60 fps, tamaño de ventana que cambia con el juego en marcha, más de un mando, instalar la cell desde Comb (solo probé la carga por `com.hive.extra.LIB`), el CI de esta cell (los workflows no inicializan estos submódulos), y el rendimiento con juegos pesados. Los guardados siguen la convención del núcleo (`.eep/.sra/.fla/.mpk` en `save_dir`), no `battery.sav`. `build_android.py` solo comprueba el tag de `core`, no el de `rsp-hle` ni el commit de GLideN64. Si Android suspende la pantalla, la actividad se pausa y el juego se cierra: el Thor tenía la pantalla apagada y eso parecía un fallo de la cell.
- Sin probar: el audio audible y el CI en GitHub (los workflows están escritos pero aún no corrieron: no hay remoto).

## Compilar y probar mGBA

```
cmake -S cells/mgba -B build/mgba -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/mgba
ctest --test-dir build/mgba --output-on-failure
```

Android: añadir `-DCMAKE_TOOLCHAIN_FILE=<ndk>/build/cmake/android.toolchain.cmake -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-26`,
subir `libhive_mgba.so` y `smoke_host` a `/data/local/tmp/hive` con `adb push` y ejecutar `./smoke_host ./libhive_mgba.so ./smoke`.
Con CMake 4 el CMakeLists ya fija `CMAKE_POLICY_VERSION_MINIMUM`, porque mGBA 0.10.5 declara una versión mínima antigua.

## Publicar cells (firma e índice)

El árbol que descarga Hive es estático: `index.json` (firmado) + `cells/<id>/<versión>/{manifest.json, librería}`. Cadena de confianza: firma ed25519 → `index.json` → `manifest_sha256` → `manifest.json` → `sha256` de la librería. Las versiones son inmutables: `add` rechaza republicar una versión con otros bytes.

```powershell
pip install -r tools/requirements.txt
python tools/publish.py key                  # crea ~/.hive/dev-signing.pem si no existe e imprime la clave pública (base64)
python tools/publish.py add --cell cells/mgba/cell.json --version 0.10.5+hive.1 --lib <libhive_mgba.so>
python tools/publish.py index                # escribe out/index.json + out/index.json.sig (opcional: --stable mgba=<versión>)
```

- Hay dos claves en `~/.hive/`, fuera de todos los repositorios: `dev-signing.pem` (pruebas locales) y `prod-signing.pem` (producción). Sus claves públicas están fijadas por tipo de build en `hive-core/app/build.gradle.kts` (`ROOT_KEY`): debug confía en la de desarrollo y release en la de producción, así que un índice firmado con una no lo acepta el build de la otra.
- `catalog.json` define compañías y sistemas del índice; `cells/<id>/cell.json` los metadatos de cada cell.
- La versión se fija al compilar: `-DHIVE_CELL_VERSION=0.10.5+hive.2`. Con `-DHIVE_TEST_CRASH=ON` sale una cell que se cae en el primer cuadro, solo para probar el rollback automático; nunca publicarla.
- `out/` está en `.gitignore`. Para probar con un dispositivo: `python -m http.server 8765 --bind 127.0.0.1 --directory out` y `adb reverse tcp:8765 tcp:8765` (los builds debug de Hive buscan ahí).

## Opciones de las cells

`cell.json` puede llevar `options` (esquema en `hive-abi`); `publish.py add` lo valida y `check_options` rechaza claves repetidas o valores por defecto ilegales. La cell las recibe en `set_option`: mgba `idle_optimization` (GBA); mupen64plus `cpu_mode`, y con GLideN64 `render_scale`, `bilinear`, `msaa`, `fxaa`, `anisotropy`, `hw_lighting`, `lod`, `fb_emulation` y `halos`; pcsx_rearmed `hires`, `hires_no_main`, `tex_adjust`, `interlace`, `interpolation` y `reverb`; ppsspp `resolution`, `cpu_core`, `language`, `tex_filtering`, `anisotropy` y `frameskip`; melonds `screen_layout`; sameboy `color_correction` y `dmg_palette`; mesen `region` y `sprite_limit`. Las demás cells aún no declaran ninguna. **Por qué no todas:** una opción solo vale si el núcleo la relee con el juego en marcha o antes del primer cuadro, y `set_option` llega después de `load()`. Quedaron fuera a propósito la región de Mega Drive (el núcleo la decide al cargar la ROM), el filtro de audio y el límite de sprites de Genesis Plus GX (los aplica el frontend libretro, no el núcleo), los dip switches de FBNeo (son por juego y el manifest declara opciones fijas) y el modelo de Game Boy de mGBA (también se decide al cargar). `publish.py`, `build_android.py` y `upstream_check.py` leen los JSON como UTF-8 (en Windows el valor por defecto rompía los acentos).

## CI (GitHub Actions)

- `.github/workflows/cells.yml`: en cada push y PR compila el host de prueba, pasa el smoke test y compila la cell para Android arm64 (artefacto adjunto). Con **Run workflow** (manual) además elige la siguiente versión libre (`publish.py next`), compila, publica y firma el índice, y sube el árbol a la rama `gh-pages`, que es el servidor de cells de Hive.
- `.github/workflows/upstream-watch.yml`: cada lunes compara el tag fijado en `cell.json` con el último tag estable de upstream y abre un issue si hay uno nuevo. No cambia nada: pasar a otro tag es decisión humana (actualizar el submódulo, ver que los parches aplican, subir `upstream.tag`).
- `tools/build_android.py` es lo que corre el CI y también sirve en local. Se niega a compilar si la versión no empieza por el tag de `cell.json` o si el submódulo no está en ese tag. Fuerza alineación de 16 KB (comprobado: segmentos `0x4000`).

Para activarlo:
1. Subir `hive-abi` y `hive-cells` al mismo propietario en GitHub (el workflow clona `<propietario>/hive-abi` como hermano; si es privado hace falta un token).
2. Crear la rama `gh-pages` vacía (`git checkout --orphan gh-pages && git rm -rf . && git commit --allow-empty -m init && git push origin gh-pages`) y activar Pages sobre ella.
3. Guardar el contenido de `~/.hive/prod-signing.pem` como secreto `HIVE_SIGNING_KEY` del repositorio (la clave pública ya está fijada en el build release de hive-core). La clave de desarrollo no debe usarse aquí; la copia de seguridad de `prod-signing.pem` es cosa tuya: sin ella no se pueden publicar más cells que los Hive ya instalados acepten.
4. Apuntar `CELL_SERVER` del build release de hive-core a la URL de Pages.

Límites: cada versión se guarda en git (unos 4,7 MB por cell y revisión), así que `gh-pages` crece rápido; cuando pese, pasar a otro almacenamiento. Solo se prueba de verdad el host Linux; la cell Android se compila pero no se ejecuta en el CI. Un push no publica nunca: publicar es siempre manual. Hive rechaza un índice con `generated_at` anterior al último que aceptó, así que nunca hay que republicar un índice viejo: vuelve a generarlo con `publish.py index`.

## Cell de prueba del modo superficie

`tests/surface_cell` no es una cell real y no se publica: dibuja con EGL/GLES2 (un cuadro que se mueve sobre un color que cambia, blanco mientras se pulsa A) y empuja 1/60 s de silencio por cuadro para que el audio marque el ritmo. Sirve para validar el modo superficie de Hive antes de la cell de N64 (`HIVE_VIDEO_SURFACE`). Compilar con el NDK como las demás (`cmake -S tests/surface_cell ... -DANDROID_ABI=arm64-v8a`) y lanzar con la extensión de depuración `com.hive.extra.LIB` (ver README de `hive-core`). Una cell debe copiar el `hive_host` en `init()`: el puntero solo vale durante esa llamada (mi primera versión guardaba el puntero y se cayó en el Thor con SIGBUS).

## Cell `melonds` (Nintendo DS)

melonDS 1.1 (commit `b86390e`, GPL-3.0-or-later) como submódulo en `cells/melonds/upstream`. Solo se compila el núcleo (`upstream/src`), sin Qt ni SDL; el adaptador (`src/hive_melonds.cpp`) implementa también la capa `Platform` de melonDS (archivos, hilos, tiempo).

- **Sin BIOS ni firmware:** usa FreeBIOS y un firmware generado, y arranca el juego en modo directo. Sin DSi, Wi-Fi, cámara ni micrófono.
- **Dos pantallas en un cuadro:** una sobre otra (256x384, por defecto) o lado a lado (512x192), con la opción `screen_layout`. El tamaño puede cambiar tras `load()`, así que Hive vuelve a pedir `av_info` después de aplicar las opciones.
- **Táctil:** usa `set_pointer` del contrato; solo cuenta lo que cae sobre la pantalla de abajo.
- **Guardados y estados:** `battery.sav` (se escribe en cada cambio y al descargar) y estados con `Savestate`.
- **Rechaza ROMs falsas:** melonDS acepta cualquier bytes como cartucho y se cae después, así que la cell comprueba antes que las cabeceras de ARM9 y ARM7 caben en el archivo.
- **Prueba de humo** (`tests/smoke_nds.c`): ROM sintética que pinta un degradado en la pantalla de arriba; recorre las dos disposiciones, el puntero, estados, reset y recarga. Pasa en el Thor. En Windows no compila (melonDS pide GCC o clang y `dirent.h`), así que `ctest` no la corre allí.
- **Probada en el Thor** con dos ROMs reales (Thundercats y Digimon Story X-Blue): se ven las dos pantallas, el mando táctil responde y un toque en la pantalla de abajo ("START ADVENTURE") arranca el juego, a ~60 fps.
- **Límites:** solo intérprete, sin JIT (shortcut: añadir `ARMJIT_A64` cuando se pruebe la memoria en Android); renderizador 3D por software; sin trucos; sin probar sonido, juegos pesados ni la disposición lado a lado en el dispositivo.

## Cell `genesis_plus_gx` (Sega Mega Drive / Genesis, Master System, Game Gear)

Genesis Plus GX (`ekeeke/Genesis-Plus-GX`), fijado por commit `2499cd3…` (el repo no tiene tags: versión `2026.11.11`, la fecha del commit). Compila `core/` entero más cuatro archivos de libretro-common que pide `osd.h`; no se usa `libretro.c`: `src/hive_genesis.c` hace de capa del anfitrión (configuración por defecto, `load_archive` sobre la ROM en memoria, entrada, audio, guardados). Librería de 5,9 MB (sin símbolos).

- **Licencia: no comercial.** El texto del autor prohíbe usar el código en un producto o actividad comercial. El proyecto la acepta porque es no comercial; si Hive llegara a venderse o monetizarse, esta cell debe salir. `cell.json` lleva `LicenseRef-Genesis-Plus-GX-NonCommercial`.
- **Master System y Game Gear (versión .2):** sistemas `mastersystem` (`.sms`) y `gamegear` (`.gg`), mismo catálogo `sega`. El núcleo elige el hardware por la extensión del nombre (la cell le pasa los últimos 3 caracteres, como libretro). Imagen 256x192 en 4:3 (SMS) y 160x144 en 10:9 (GG). Probados en el Thor con ROMs sintéticas (smoke test por sistema y lanzados con Hive a 60 fps); el overlay lleva los botones 1 y 2 y Start. **Sin probar:** ninguna ROM real, la pausa de la SMS, ni un cartucho de 32 KiB: mi imagen sintética de 32 KiB no arrancó en SMS (sí en GG), por eso el test usa 64 KiB; si un juego real de 32 KiB falla, empezar por ahí. No hay iconos de Game Gear en `images` (Comb no dibuja nada); el de Master System sí.
- **Sistema nuevo:** `genesis` (compañía `sega`, extensiones `.md .gen .smd`; no `.bin`, demasiado ambigua). El id coincide con la carpeta `genesis/` de tus ROMs para los `.zip`; la carpeta `megadrive/` no se reconoce.
- **Guardado:** RAM de batería cruda en `<save_dir>/battery.sav` (hasta el último byte distinto de 0xFF, como el puerto de libretro). Estados: siempre `STATE_SIZE` (1 036 288 bytes).
- **Probado:** smoke test en el Thor (ROM sintética: vídeo, audio, estados, reset, rechazo de basura y recarga), instalada desde Comb y lanzada con Hive: 256x224 en 4:3 a 60 fps, con el overlay A/B/C.
- **Sin probar:** ninguna ROM real (no hay ROMs de Mega Drive en el Thor), sonido audible, mando físico, PAL (50 fps, aspecto sin verificar), guardado de batería con un juego real, X/Y/Z del mando de 6 botones (la cell los mapea a L/X/R, el overlay no los dibuja), `ctest` en Windows (no compilé la cell allí).
- **Shortcut:** SG-1000 y Sega CD están en el núcleo pero la cell los rechaza (`HIVE_ERR_CONTENT`): sin BIOS, sin opciones, sin pistola, ratón, paddle ni trucos. Sin opciones declaradas (región, filtros, sin límite de sprites).
- **Validación de ROM:** el núcleo acepta cualquier byte como cartucho, así que la cell exige que el vector de arranque del 68000 apunte dentro del archivo (salvo `.smd` entrelazados).

## Cell `pcsx_rearmed` (Sony PlayStation)

PCSX-ReARMed `r26` (GPL-2.0-or-later; fijada por commit `56fef01`, versión `26.0.0` porque `r26` no es X.Y.Z). **Sin libretro**: `src/hive_pcsx.c` sustituye a `frontend/libretro.c` y maneja el núcleo con su propia API (`EmuInit`, `LoadPlugins`, `psxCpu->Execute`, `SaveState`…). Del upstream se compilan `libpcsxcore`, el dinarec `ari64` para arm64, `gpu_neon` (vídeo por software), `dfsound` y `main.c`/`plugin.c`; el CMake lleva la lista de fuentes explícita (`libretro-common` no se usa). Solo Android arm64: el dinarec es ARM.

- **Submódulo con dependencias:** `cells/pcsx_rearmed/upstream` trae submódulos propios (`lightrec`, `libchdr`…); el CI debe usar `git submodule update --init --recursive`.
- **Discos:** `.cue` (con su `.bin` al lado), `.chd` (libchdr de `deps/`, compilado estático con su lzma y zstd), `.pbp` y `.bin`/`.img`/`.iso` sueltos. Un `.cue` nombra sus pistas por ruta relativa, así que Hive pasa ahora la ruta del archivo (`hive_content.path`; si solo hay descriptor, la cell lo resuelve por `/proc/self/fd`). Un PS-X EXE suelto también corre (lo usa el smoke test).
- **BIOS:** opcional. Si en la carpeta de sistema hay un `.bin` de 512 KiB con firma de BIOS PS1, se usa (región por contenido); si no, el reemplazo HLE del núcleo, que corre la mayoría de juegos con algunos problemas. Chrono Cross arranca con HLE.
- **Guardados:** la memory card 1 es un archivo (`card1.mcd`) en la carpeta compartida del sistema (`saves/psx/shared/`, `hive_init_params.shared_dir`), así que todos los discos y juegos usan la misma tarjeta, como en una consola; si el host no da `shared_dir`, cae en la carpeta del juego. La 2 está desactivada. El núcleo la reescribe en cada escritura, sin `flush`. Una tarjeta que ya estuviera en la carpeta de un juego no se migra. Estados: `SaveState`/`LoadState` (~1,4 MB).
- **Mando:** un pad DualShock (analógico) en el puerto 0: ✕=B, ○=A, □=Y, △=X, L1/R1=L/R, L2/R2=ZL/ZR, L3/R3, sticks por los ejes. Overlay táctil digital con ✕○□△, L1/R1/L2/R2, Start y Select.
- **Prueba de humo** (`tests/smoke_psx.c`, PS-X EXE sintético que llena la pantalla de magenta, sin BIOS ni juego): pasa en el Thor (carga por descriptor, 320x240, audio, estado, reset, rechazo de basura y recarga). No hay `ctest` en Windows.
- **Probado en el Thor:** Chrono Cross (Disc 1, español) desde un `.cue` de la SD: créditos, título con el fondo FMV animado y el menú "Nuevo Juego / Continuar", a ~60 fps con el dinarec; Start y ✕ del overlay responden; guardar y cargar estado desde el menú de Hive.
- **Sin probar:** jugar de verdad (3D, batallas, FMV largos), rendimiento en juegos pesados, sonido audible, mando físico y sticks, BIOS real, PAL, guardar en la memory card.
- **Límites:** los estados siguen siendo por disco (el id del juego es el hash del `.cue`, de 102 bytes); el puerto 2 y el multitap no están conectados; sin hilos de CDROM/GPU/SPU (los `USE_ASYNC_*` del upstream están apagados); gpu_neon sin mejora de resolución; el caso raro de línea de vídeo que da la vuelta a la VRAM no se corrige.
- **Probado con .chd:** un CHD v5 sin compresión que armé a partir del disco 1 (script de prueba, ya borrado) abre y corre igual que el .cue (créditos a 60 fps). **Los códecs de compresión (cdlz, cdzs, cdfl) no se probaron**: son código de libchdr compilado tal cual, pero ningún CHD comprimido real pasó por la cell. Un .chd corrupto se rechaza.
- **Memory card compartida, probada:** los discos 1 y 2 de Chrono Cross dejaron un único saves/psx/shared/card1.mcd y ninguna tarjeta en sus carpetas. No probé guardar partida en ella.
- **Varios discos:** un .m3u lista una imagen por línea (ruta relativa a la carpeta del playlist o absoluta; # comenta; hasta 8; las que no existen se saltan; uno sin ningún disco válido se rechaza). La cell carga el primero y ofrece 
ext_disc (miembro opcional del contrato): abre la tapa emulada, mete la siguiente imagen, cierra la tapa (la tapa queda 2 s abierta, como en el frontend libretro del núcleo) y da la vuelta al llegar al final. Hive muestra **Cambiar de disco** en su menú solo para cells que lo definen.
- **Cambio de disco, probado:** un .m3u con los dos discos de Chrono Cross: el menú cambió al disco 2 (aviso "Disco 2 de 2", el log pasa de SLUS01041 a SLUS01080 y el juego sigue a 60 fps) y otra vez al disco 1 (vuelta al principio).
- **Sin probar:** que el juego pida el disco 2 y lo acepte durante una partida real (solo vi el cambio en la intro), estados de guardado entre discos y .m3u con .chd.

## Cell `fbneo` (SNK Neo Geo y arcade: CPS1/2/3, Cave, Konami, Toaplan...)

- **Upstream:** FinalBurn Neo, fijado por commit (`7d214ca`, 2026-12-14; su último tag, `v1.0.0.2`, es viejo) en `cells/fbneo/upstream`. Compila el núcleo entero con **su frontend `headless`** (`src/burner/headless`, el que tiene API en C y ninguna interfaz); `src/hive_fbneo.c` adapta esa API a `hive_cell_api`. No usa libretro.
- **Licencia, léela antes de compartir Hive:** uso, modificación y redistribución permitidos, pero **no se puede vender ni pedir donativos** por ningún proyecto que use su código, y hay que publicar los cambios. Si Hive llegara a monetizarse, esta cell debe salir. `cell.json` la declara como `LicenseRef-FinalBurn-Neo-NonCommercial`.
- **Cómo se compila:** el Makefile de FBNeo genera varias cabeceras con scripts de Perl y tres programas de anfitrión. `tools/gen_sources.py` saca la lista de fuentes de su `makefile.headless` (`sources.cmake`, ya generado, 1231 archivos) y `tools/gen_headers.py --out <dir>` genera las cabeceras (necesita Perl; sin compilador de anfitrión compila los tres programas con el NDK y los ejecuta en un móvil por adb, atajo de PC de desarrollo). Se pasa como `--define FBNEO_GEN=<dir>` a `build_android.py`. Hay que repetir ambos scripts al subir el upstream. En el CI, `cells.yml` ejecuta `gen_headers.py` con el compilador del runner (sin `--ndk`) cuando la cell lo trae, y salta la prueba de anfitrión de `fbneo` y `pcsx_rearmed` (son cells para Android). **Ese camino del CI no se ha ejecutado**: en el PC no hay compilador de anfitrión, así que solo probé la variante con `--ndk`.
- **Juego:** un **set de ROMs `.zip`** nombrado como su driver (`aof.zip`, `sf2.zip`). Hive detecta el sistema por el nombre de la carpeta: `neogeo/` o `arcade/` (el `.zip` se pasa entero, no se descomprime). Los sets de BIOS (`neogeo.zip`) se buscan en la carpeta del juego, en la carpeta de sistema de Hive y en las carpetas hermanas `mame`, `fbneo`, `arcade` y `neogeo`. Atajo: falta importar BIOS desde Hive.
- **Entrada:** B/A/Y/X/L/R son los botones 1-6, Select es COIN y Start es Start. Overlay de 4 botones más hombros, con COIN.
- **Vídeo:** software, 304x224 en Neo Geo, con los juegos verticales ya girados por FBNeo. La cell cambia rojo y azul antes de entregar el cuadro (FBNeo da 0x00RRGGBB y el puente pinta bytes R,G,B,X).
- **Tamaño:** 44 MB (con las relocalizaciones empaquetadas con `--pack-dyn-relocs=android`; la cell pide Android 9). Casi todo es código de los drivers.
- **Probado en el Thor:** Art of Fighting, Metal Slug, Stakes Winner (Neo Geo) y Street Fighter II (CPS1) a ~60 fps, con colores correctos, monedas y Start del overlay, estados guardados y cargados, y la cell instalada desde Comb (`2026.12.14+hive.2`). El smoke test (`tests/smoke_fbneo.c`) pasa en el Thor sin set (rechaza basura) y con `aof.zip` (300 fotogramas, estado, reset y recarga).
- **Sin probar:** sonido audible, mando físico, juegos verticales, CPS2/CPS3/Cave, juegos con varios discos o CD, la batería/NVRAM de FBNeo con una partida real, y los romsets de `mame/` que no coincidan con la versión de FBNeo (el núcleo avisa con `could not start this set`). No hay opciones declaradas (dip switches, región, modo test) y `neogeo.zip` ausente da el mismo error genérico.

## Cell `sameboy` (Game Boy y Game Boy Color, segunda opción junto a mGBA)

- **Upstream:** SameBoy v1.0.5 (commit `ea667ad`), licencia **MIT**, sin restricciones para compartir ni monetizar. Compila los 13 archivos de `Core/` (los mismos que su build de libretro, pero sin libretro) con depurador, trucos y rebobinado apagados; la hora real sí queda activa para el reloj de Pokémon Oro/Plata. La librería pesa 200 KB.
- **Por qué dos cells para el mismo sistema:** mGBA es el estándar completo y SameBoy es el más exacto en GB/GBC (colores de la pantalla original, temporizaciones). El botón `Cell:` del detalle de un juego en Comb alterna entre ambas.
- **Boot ROMs:** SameBoy no arranca sin ellas, y las suyas son de código abierto (MIT, escritas por el autor): `upstream/BootROMs/*.asm`. Van incrustadas en `src/boot_roms.c` (DMG y CGB rápida, 2,5 KB), generado por `tools/gen_boot_roms.py`. Hay que repetirlo al subir el upstream: compilar `.asm` con RGBDS (probado con 1.0.4: `rgbgfx -Z -u -c embedded` el logo, `pb12.c` para comprimirlo, `rgbasm` + `rgblink -x`) y pasar la carpeta al script. Atajo: ese paso no está en el CI; el `.c` va commiteado.
- **Hardware:** un `.gbc`, o un `.gb` con la bandera de color (byte `0x143`), corre como Game Boy Color (CGB-E); el resto como Game Boy original (DMG-B). Sin el marco de Super Game Boy (160x144).
- **Opciones:** `color_correction` (ninguna, equilibrada por defecto, más contraste, fiel a la pantalla) y `dmg_palette` (grises, verde DMG, Pocket, Light; solo para juegos de Game Boy sin color). Se aplican al abrir el juego.
- **Guardado:** `battery.sav` en la carpeta del juego, en el formato VBA (RAM más RTC). **mGBA y SameBoy comparten esa carpeta y archivo**, y un juego sin reloj funciona con ambos, pero el RTC (Pokémon Oro/Plata/Cristal) lo guarda cada cell a su manera: no cambies de cell a mitad de partida con un juego de reloj sin probar. Los estados son por cell (`state-sameboy-N.sav`, 116 KB).
- **Probado en el Thor:** el smoke test de GB y GBC (ROM sintética, 160x144, estados, reset, recarga) y tu Pokémon Plata, instalada desde Comb (`1.0.5+hive.1`): intro en color, menú, "Juego nuevo" y el diálogo del profesor a ~60 fps, y un estado guardado y cargado devuelve el diálogo anterior.
- **Sin probar:** sonido audible, mando físico, guardar partida en el juego (el `battery.sav` y el RTC con un juego real), cartuchos con cámara, infrarrojos, MBC raros, y Windows (no hay `ctest`).

## Cell `mesen` (NES, segunda opción junto a Nestopia)

- **Núcleo:** Mesen 0.9.9 (GPL-3.0), solo NES/Famicom. Es de 2019 y ya no recibe versiones; se eligió por exactitud (más preciso que Nestopia) y por traer FDS y VS System. Mesen2, su sucesor, tiene el núcleo pegado a su interfaz y no se separa con poco trabajo.
- **Sin libretro:** `src/hive_mesen.cpp` conecta un dispositivo de vídeo, uno de audio y un gestor de teclas a `Console` de Mesen, igual que hace su adaptador de libretro pero hablando hive-abi. Los píxeles se convierten de ARGB a R,G,B,X.
- **Compilación:** el `CMakeLists.txt` lee la lista de fuentes de `upstream/Libretro/Makefile.common` (155 archivos), así que sigue el pin sin copiarla. La base de datos de juegos (`MesenDB.inc`) va incrustada: sin ella no elige bien mapper ni mandos.
- **Opciones:** `region` (automática, NTSC, PAL, Dendy) y `sprite_limit` (original o quitado).
- **FDS:** L inserta el siguiente disco y R lo da vuelta. Necesita `disksys.rom` (declarado en `system_files`) en la carpeta de sistema.
- **Probado en el Thor:** smoke test (256x240, audio, estados), instalada desde Comb como `0.9.9+hive.1`, Super Mario Bros 3 a 60 fps con colores correctos, Start y A del overlay, y guardar/cargar estado (volvió del cambio de pantalla al título).
- **Sin probar:** sonido audible, mando físico, un juego con batería (guardado real), FDS y VS System, PAL, cartuchos con mappers raros, Windows (sin `ctest`) y las dos opciones.
- **Tamaño:** 3,9 MB la librería (sin símbolos).

## Cell `ppsspp` (PlayStation Portable)

PPSSPP v2.0 (`30ac244`, GPL-2.0-or-later; FFmpeg 3.0.2 vendored, LGPL) sobre su propia API, sin libretro. Vídeo en modo superficie: la cell crea su contexto EGL/GLES3 y PPSSPP dibuja en la ventana de Hive; la CPU de la PSP corre en su hilo y el GL en el hilo de emulación de Hive.

- **Compilar:** `CMakeLists.txt` lee la lista de fuentes del `libretro/Makefile.common` del upstream con el `make` del NDK (886 fuentes, menos los 7 archivos del frontend de libretro) y compila FFmpeg aparte. **GNU make no tolera espacios ni acentos en la ruta**: compilar desde un enlace sin ellos (`C:\hive-work`). `build_android.py` resuelve la ruta real y falla en este PC; en el CI no hay problema. Librería: 21 MB recortada.
- **Assets incrustados:** `tools/gen_assets.py` empaqueta `compat.ini`, el atlas de PPGe, `langregion.ini` y las fuentes `flash0` (5,7 MB comprimido) y la cell los escribe en `<system_dir>/PPSSPP` al arrancar, una vez por versión. No hay que instalar nada a mano.
- **Contenido:** abre el disco por ruta (ISO, CSO, PBP, ELF). No admite `.zip`. Hive reconoce `.iso` y `.cso` como PSP.
- **Opciones:** `resolution` (x1 a x4, por defecto x2) y `cpu_core` (dinarec, IR, intérprete).
- **Probado en el Thor (Patapon 1, instalada desde Comb):** arranca, dibuja con la tipografía del juego, menú y escena de introducción, overlay con stick y ✕○□△, estados guardados y cargados en la escena de introducción.
- **Sin probar:** sonido audible; mando físico; rendimiento en juegos 3D pesados (Hive marcó ~30 fps en Patapon con la CPU casi ociosa, probablemente porque el juego es de 30 fps, sin confirmar); guardado de partida del juego (memory stick en `saves/psp/<id>/PSP`); estados entre versiones de la cell; `.zip`; PBP; Vulkan; CI.
- **Opciones:** además de `resolution` y `cpu_core`, `language` (solo vale antes de arrancar el juego: se elige al abrirlo), `tex_filtering`, `anisotropy` y `frameskip`. Probado en el Thor con Patapon: con `language=3` los diálogos salieron en español; filtro y anisotrópico aplicados sin fallos. **Sin probar:** que el filtrado y el salto de cuadros cambien la imagen con juegos 3D, y la región.
## Cell `flycast` (Sega Dreamcast)

Flycast v2.7 (`5aa091f`, GPL-2.0-only) sobre su propio núcleo, sin libretro. Vídeo en modo superficie: la cell crea el contexto EGL/GLES3 de Flycast sobre la `ANativeWindow` de Hive y `run_frame` es una vuelta de su bucle de render; el SH4 corre en su hilo propio.

- **Cómo se compila:** el `CMakeLists.txt` incluye el proyecto Android de Flycast como subproyecto y sustituye solo el shell JNI por `src/hive_flycast.cpp` (anula `add_subdirectory` para saltar `android-studio` y filtra `SWAPPY`). Vulkan, Breakpad, Lua y Discord apagados; solo GLES.
- **Lo que hace el adaptador:** audio por `AudioBackend` propio (slug `hive`), mando por un `GamepadDevice` (A/B/X/Y en las posiciones de la Dreamcast, L/R como gatillos analógicos), estados con `dc_serialize` (~36 MB por estado, sin comprimir) y los 16 símbolos de plataforma que antes daba `Android.cpp` (red, locale, almacenamiento...) como vacíos.
- **Discos:** `.gdi` y `.cdi` (el `.cue` va a PS1, no a Dreamcast). Necesita la ruta del archivo, así que un zip no sirve: Comb no lista zips de `dreamcast/`. Sin `dc_boot.bin` Flycast usa su BIOS de reemplazo (REIOS) y arranca casi todo.
- **Opciones:** `resolution` (480, 720, 960, 1440).
- **Probado en el Thor:** Crazy Taxi desde su `.gdi` a 60 fps con colores correctos, mando (el botón A avanza los menús) y guardar/cargar estado desde el menú de Hive.
- **Sin probar:** sonido audible, mando físico, juegos 3D pesados (rendimiento), discos PAL (se pacen a 60 Hz), `.chd` y `.cdi`, VMU compartida entre juegos, Naomi/Atomiswave (no están en el catálogo) y la BIOS real de `dc_boot.bin`.

## Cell `scummvm` (aventuras gráficas: ScummVM 2026.4.0, GPL-3.0)

ScummVM es un programa, no una librería: `scummvm_main()` no vuelve hasta que acaba el juego. La cell lo corre en su propio hilo con un backend de Hive (`src/hive_scummvm.cpp`, sustituye al backend `null` de ScummVM) y `run_frame` hace de puente: escala la última imagen (más cursor y GUI) a un cuadro fijo de 640x480, pide al mezclador exactamente un cuadro de audio (44,1 kHz) y traduce el mando y el toque a eventos de ratón y teclado.

- **Un juego** es un archivo de texto `.scummvm` dentro de su carpeta, con el id del juego en la primera línea (por ejemplo `queen`); la carpeta del archivo es la ruta del juego. Un `.scummvm` sin id válido deja que ScummVM detecte el juego.
- **Compilación:** ScummVM no tiene CMake. Se corre su `configure` con el NDK (`--backend=null`, motores scumm, sky, queen, sci, agi, kyra, lure y drascula) y su `make`, y el `CMakeLists.txt` de la cell enlaza esos objetos con el backend. Los datos de los motores (`dists/engine-data`, 4,5 MB) van dentro de la librería y se escriben en la caché al iniciar.
- **Entrada:** un toque en la imagen es el ratón (la cell implementa `set_pointer`); A es clic izquierdo, B clic derecho, X es Esc, Y salta diálogo y Start abre el menú de ScummVM. Guardar partida se hace con ese menú (carpeta de guardados del juego); los estados de Hive no se soportan.
- **Probado en el Thor** con *Flight of the Amazon Queen* (juego libre de scummvm.org): intro, título y créditos a 60 fps con los colores correctos, menú de ScummVM y clic en "Resume" con un toque.
- **Sin probar:** audio audible, guardar y cargar partida, el mando físico, los demás motores, juegos de 640x400 o en color de 16 bits, y la compilación en el CI (los objetos de ScummVM se generan aparte, como las cabeceras de `fbneo`).
- **Límites conocidos:** la GUI de ScummVM usa su tema integrado y sale pequeña dentro del cuadro; la cadena de versión que imprime la cell dice `hive.0` porque no se pasó `HIVE_CELL_VERSION` al compilar.

## Cell `easyrpg` (RPG Maker 2000/2003)

EasyRPG Player 0.8.1.1 (GPL-3.0-or-later) with its own libraries, all pinned as submodules in `cells/easyrpg/` (`upstream` = the Player, `deps/` = liblcf, libpng, fmt, pixman, expat, freetype, ogg, vorbis, inih).

- **Build:** `tools/build_deps.py --ndk <ndk> --cmake-bin <cmake dir> --out <dir>` builds the libraries (static, arm64, API 26) into `<dir>/prefix`; then `cmake -DEASYRPG_DEPS=<dir>/prefix ...` builds the cell. The Player's own CMake is not used: its source list is read from it, so a submodule bump follows by itself. pixman and inih ship meson only, so `tools/pixman` and `tools/inih` rebuild them from their sources (pixman without NEON: plain C).
- **Platform layer:** `src/hive_easyrpg.cpp` is the Player's platform for Hive (`HiveUi`, audio, pad, files), written against the Player's own classes, no libretro. `src/hive_ui.h` is force-included (`-include`) and does two jobs without touching upstream: it replaces the Player's clock with a counter that `run_frame` advances one frame at a time, and declares `HiveUi` for `-DPLAYER_UI=HiveUi`. The Player's Android code needs SDL and JNI, so `filesystem_root.cpp` and `filefinder_rtp.cpp` are built with `-U__ANDROID__` (and `setenv("HOME")`, a stub registry reader and the three `EpAndroid` globals fill the gaps that creates). **Fragile on purpose:** a new Player version can break these stubs; the build fails loudly when it does.
- **Games:** a game is a folder with `RPG_RT.ldb`. Put an empty `<anything>.easyrpg` file in that folder: Comb lists it as one game and Hive gives the cell the real path (the cell reads the folder around it). Saves go to the game's save dir, the game folder is never written. Argument 0 of the Player's command line is skipped by the Player, so the cell passes a dummy one.
- **Not done:** no ICU (liblcf only decodes windows-1252: Western games; Japanese or Cyrillic games show broken text), no mp3 (mpg123), no Opus, no libsndfile, no external soundfont (the built-in synthesiser plays MIDI), no touch pointer, no options, no state slots (the games have their own save menu), no CI step for the libraries.
- **Tested** on the AYN Thor with *Generica* (freeware, from the Internet Archive EasyRPG_Games collection): title, menu, new game and the name entry screen at 60 fps, started from Comb with the cell installed by the cell manager. Not tested: audio you can hear, the physical pad, saving a game, a widescreen game.

## Licencia

El código de este repositorio (adaptadores, scripts y CI) es MIT (`LICENSE`). Cada cell compilada sigue la licencia de su emulador, que puede ser GPL o no comercial: ver `THIRD-PARTY.md`.

- El índice firmado lleva, por cada cell, la lista `systems` de su versión estable (la sacan de su manifiesto), para que un frontend pueda elegir cell para una consola antes de instalar ninguna. Es opcional en el esquema: un índice sin ella sigue siendo válido.
