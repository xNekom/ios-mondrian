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
- Puerta de audio: cerrada. CoreAudio filtraba los `HALS_PlugInDevice` en
  `HALS_System::GetDeviceList`/`GetNumberDevices` (`kind==1`), y
  `tools/dsc-patch.py` la abre en la imagen; medido 2026-11-30, la lista nombra
  Speaker, Hawking, Actuator y Codec. Ver `docs/MONDIAN_AUDIO.md`.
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
    python3 tools/dsc-patch.py <root.img> --check|--apply|--revert
    IOS_SDK=<sdk> LD64_LLD=$(xcrun -f ld) bash tools/build-mondrian-hal.sh out/MondrianAudio.driver
    KERNEL=<kernel.development.mondrian> tools/phone-deploy.sh build
    fastboot boot /tmp/boot-mondrian.img

El kernel no se compila en este Mac: el `iig` de Xcode 16 o posterior emite
`IORPC.kernelContent` y xnu-8796 no lo tiene, y `mondrian_gpu.c` necesita
`mondrian_gmu_fw.h` del blob del vendor. El binario viene del host de Windows o
del CI. `phone-deploy.sh build` sí funciona aquí: usa `mkadt.py` y cabecera v3
(sin DTB), pero necesita `research/ipsw-x/d22ap.adt` copiado del checkout donante
(está en `.gitignore`) y el toolchain `aarch64-elf-` con `lz4`.

## MCP / REA

La configuración del servidor MCP es del cliente, no del repo: en el portátil
hay que registrarlo con `npx -y rea-agents@6.8.0 setup --client opencode` y
verificar con `npx -y rea-agents@6.8.0 doctor --client opencode --json`.
La skill incluida en `extras/skills/` es la misma que se usó aquí.
