# hive-cells

Pipeline de CI y paquetes que Hive descarga: compila un núcleo, lo firma y publica `index.json` firmado en la rama `gh-pages`.

**Desde diciembre de 2026 los núcleos son de libretro.** Hive carga el `.so` de un núcleo de libretro como si fuera una cell (ver "Núcleos de libretro" en el README de `hive-core`), así que aquí ya no hay adaptadores propios por emulador: cada cell es el núcleo de libretro de un emulador, compilado desde su código fuente con el NDK y fijado a un tag.

Las cells propias anteriores (mGBA, GBA.emu, Nestopia, bsnes, Mesen, SameBoy, Genesis Plus GX, melonDS, Mupen64Plus, PCSX-ReARMed, PPSSPP, Flycast, FBNeo, ScummVM y EasyRPG, cada una con su adaptador de `hive-abi`) siguen en la rama `main` de este repositorio, con todo su historial y sus notas de prueba. Esta rama (`libretro`) las quita.

## Estado

| Cell | Sistemas | Upstream | Estado |
|---|---|---|---|
| `mgba_libretro` | GB, GBC, GBA | mGBA 0.10.5, MPL-2.0, núcleo `mgba_libretro` | Probada en el AYN Thor con Megaman Zero 1: vídeo, audio, mando y ~60 fps. Sin probar: estados, guardado de batería al salir, mando físico, cambio de disco y opciones del núcleo. |

`catalog.json` solo lista los sistemas que tienen una cell (GB, GBC, GBA): el esquema del índice exige que cada sistema apunte a una cell real. Al añadir un núcleo se añade su sistema (las entradas anteriores están en `main`).

Límites del anfitrión de Hive hoy: solo núcleos con dibujo por software; los que piden GL/Vulkan (N64, PSP, Dreamcast, PS1 acelerado) aún no se pueden cargar.

## Cómo es una cell

```
cells/<id>/
  cell.json        metadatos: id, nombre, "kind": "libretro", sistemas, upstream (tag y licencia), artefacto
  CMakeLists.txt   compila el núcleo desde ./upstream (submódulo fijado al tag)
  upstream/        el emulador, sin tocar
```

`cell.json` puede llevar `"source_dir"` (por defecto `upstream`) si el repositorio principal está en otro submódulo.

## Compilar

Se necesita el NDK 28 y CMake 3.31 con Ninja:

```powershell
python tools/build_android.py --cell cells/mgba_libretro/cell.json --version 0.10.5+hive.1 --build build/android
```

La versión debe empezar por el tag de `cell.json`; `build_android.py` se niega si el submódulo no está en ese tag. Fuerza alineación de 16 KB.

## Publicar (firma e índice)

El árbol que descarga Hive es estático: `index.json` (firmado) + `cells/<id>/<versión>/{manifest.json, librería}`. Cadena de confianza: firma ed25519 → `index.json` → `manifest_sha256` → `manifest.json` → `sha256` de la librería. Las versiones son inmutables.

```powershell
pip install -r tools/requirements.txt
python tools/publish.py key
python tools/publish.py add --cell cells/mgba_libretro/cell.json --version 0.10.5+hive.1 --lib <mgba_libretro.so>
python tools/publish.py index
```

- Hay dos claves en `~/.hive/`, fuera de todos los repositorios: `dev-signing.pem` (pruebas locales) y `prod-signing.pem` (producción). Sus claves públicas están fijadas por tipo de build en `hive-core/app/build.gradle.kts` (`ROOT_KEY`): un índice firmado con una no lo acepta el build de la otra.
- Para probar con un dispositivo: `python -m http.server 8765 --bind 127.0.0.1 --directory out` y `adb reverse tcp:8765 tcp:8765` (los builds debug de Hive buscan ahí).
- `out/` está en `.gitignore`. Un índice viejo no se republica: Hive rechaza uno con `generated_at` anterior al último que aceptó; se vuelve a generar con `publish.py index`.

## CI (GitHub Actions)

- `.github/workflows/cells.yml`: en cada push y PR compila el núcleo en Linux y para Android arm64. Con **Run workflow** (manual) además elige la siguiente versión libre, la publica y firma el índice en `gh-pages`, que sirve Pages. Usa el secreto `HIVE_SIGNING_KEY`.
- `.github/workflows/upstream-watch.yml`: cada lunes compara el tag fijado con el último tag estable de upstream y abre un issue si hay uno nuevo. No cambia nada: subir de versión es decisión humana.
- Sin comprobar: que el workflow corra en GitHub con esta cell (el último run verificado es de `main`).

## Reglas

- Los upstream se fijan por tag (submódulo). No se parchean.
- Las claves de firma no se guardan en el repositorio.
- Revisar la licencia de cada upstream antes de redistribuir binarios (ver `THIRD-PARTY.md`).

## Licencia

MIT para el código de este repositorio (`LICENSE`); cada cell sigue la licencia de su emulador.
