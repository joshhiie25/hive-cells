# Licencias de las cells

El código de este repositorio (los adaptadores, los scripts y el CI) es MIT (`LICENSE`). **Cada cell compilada es un adaptador unido a un emulador, y esa unión
sigue la licencia del emulador**, no la MIT. Al distribuir una cell hay que cumplir la licencia de su fila.

| Cell | Licencia del emulador | Upstream |
|---|---|---|
| mgba_libretro | `MPL-2.0` | mGBA 0.10.5 (https://github.com/mgba-emu/mgba) |

- Las MPL-2.0 obligan a ofrecer el código fuente de los archivos de mGBA que se distribuyen: el submódulo de este repositorio fija el commit exacto.
- Las licencias de las cells anteriores (incluidas las dos no comerciales, FBNeo y Genesis Plus GX) están en `THIRD-PARTY.md` de la rama `main`.
