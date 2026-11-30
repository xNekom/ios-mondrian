# Handoff a un portátil macOS

Este paquete existe para continuar el trabajo en un equipo con macOS, donde
`hdiutil` puede montar la imagen HFS+ del root y se puede parchear el dyld
shared cache de CoreAudio.

## Qué contiene

- `ios-mondrian/`: árbol completo rastreado por git (fuentes, `xnu/patches-mondrian`,
  skills en `.github/skills`, agents en `.opencode/agents`, `dtb`, docs) y su `.git`
  con todas las ramas `feat/*`, `fix/*`, `docs/*` y `chore/*`.
- `UniXNU-mondrian-ios27/`: el otro repo, también con su `.git`.
- `extras/skills/reverse-engineer-anything/`: la skill de REA instalada en este
  equipo (no vive en ninguno de los dos repos).
- `extras/plans/`: los planes de OpenCode que puede ser útil conservar.
- `setup-macos.command`: al abrirlo con doble clic copia los repos a
  `~/Documents/GitHub`, instala skills y agents en los directorios habituales,
  comprueba herramientas y ejecuta las verificaciones del repo.

No se incluyen `out/`, `backup/`, los árboles de compilación de `xnu/`, volcados
del dispositivo ni credenciales. El token del tracker y las credenciales de git
deben configurarse en el portátil.

En macOS `git push` usa el helper `osxkeychain`, así que una rama se publica
desde el propio portátil; solo el `git` de WSL carece de credenciales y necesita
el desvío por PowerShell.

Si macOS bloquea el `.command` al abrirlo por venir de un zip descargado:

    xattr -d com.apple.quarantine setup-macos.command

Los parches numerados hasta `0521` están en el árbol de la rama actual; los
siguientes (`0522`–`0544`) viven en ramas `feat/*`. El `.git` incluye todas las
ramas listadas en `MANIFEST.txt`: cambia con `git checkout <rama>` para verlos.

## Puntos de partida

- Estado del tracker: 5/18 áreas en `works` (boot, touch, battery, bluetooth,
  keyboard); 7 parciales y 6 rotas. Ver `NOTES.md` y `docs/MONDIAN_PORT.md`.
- Puerta de audio: `HALS_System::_CopyDeviceManagerList` en el dyld shared cache;
  el plug-in ya registra sus devices y `PropertiesChanged` es aceptado.
- Wi-Fi: PBL del QCA6490 detenido en autenticación; ver `docs/MONDIAN_WIRELESS.md`.
- Vídeo: `docs/MONDIAN_VIDEO.md`; Venus llega a HFI pero los buffers raw están vacíos.
- Cámara: `docs/MONDIAN_CAMERA.md`; ningún sensor responde en CCI.
- PMIC GLINK: `docs/MONDIAN_POWER.md`; canal arriba pero BATTMGR no responde.

## Comandos útiles en macOS

    python3 tools/check-agent.py
    python3 tools/validate-repo.py
    bash tools/check-patches.sh
    IOS_SDK=<sdk> bash tools/build-mondrian-ui-hook.sh out/mondrian-ui-hook.dylib
    bash tools/install-ui-hook.sh <root.img> <dylib>

## MCP / REA

La configuración del servidor MCP es del cliente, no del repo: en el portátil
hay que registrarlo con `npx -y rea-agents@6.8.0 setup --client opencode` y
verificar con `npx -y rea-agents@6.8.0 doctor --client opencode --json`.
La skill incluida en `extras/skills/` es la misma que se usó aquí.
