# Licencias de las cells

El código de este repositorio (los adaptadores, los scripts y el CI) es MIT (`LICENSE`). **Cada cell compilada es un adaptador unido a un emulador, y esa unión
sigue la licencia del emulador**, no la MIT. Al distribuir una cell hay que cumplir la licencia de su fila.

| Cell | Licencia del emulador | Upstream |
|---|---|---|
| bsnes | `GPL-3.0-only` |  |
| easyrpg | `GPL-3.0-or-later` |  |
| fbneo | `LicenseRef-FinalBurn-Neo-NonCommercial` |  |
| flycast | `GPL-2.0-only` |  |
| gba_emu | `GPL-3.0-or-later` |  |
| genesis_plus_gx | `LicenseRef-Genesis-Plus-GX-NonCommercial` |  |
| melonds | `GPL-3.0-or-later` |  |
| mesen | `GPL-3.0-only` |  |
| mgba | `MPL-2.0` |  |
| mupen64plus | `GPL-2.0-or-later` |  |
| nestopia | `GPL-2.0-or-later` |  |
| pcsx_rearmed | `GPL-2.0-or-later` |  |
| ppsspp | `GPL-2.0-or-later` |  |
| sameboy | `MIT` |  |
| scummvm | `GPL-3.0-or-later` |  |

- Las dos `LicenseRef-...-NonCommercial` (FBNeo y Genesis Plus GX) prohíben el uso comercial: esas cells solo pueden distribuirse gratis y sin monetizar.
- Las GPL obligan a ofrecer el código fuente de lo que se distribuye: los submódulos de este repositorio fijan el commit exacto de cada emulador.
