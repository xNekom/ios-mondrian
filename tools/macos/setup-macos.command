#!/bin/bash
# Doble clic en Finder (o: bash setup-macos.command)
# Prepara un portátil macOS para continuar el trabajo de ios-mondrian.
set -uo pipefail

SESSION_DIR="$(cd "$(dirname "$0")" && pwd)"
DEST="${MONDRIAN_DEST:-$HOME/Documents/GitHub}"
mkdir -p "$DEST"

# El script funciona desde la raíz del zip o desde tools/macos del repo.
SRC=""
for candidate in "$SESSION_DIR" "$SESSION_DIR/repos" "$(cd "$SESSION_DIR/../.." 2>/dev/null && pwd)"; do
	if [ -d "$candidate/ios-mondrian/.git" ]; then SRC="$candidate"; break; fi
done
if [ -z "$SRC" ]; then
	echo "ERROR: no se encontró ios-mondrian junto a este script."
	exit 1
fi

install_repo() {
	name="$1"
	src="$SRC/$name"
	dst="$DEST/$name"
	if [ ! -d "$src" ]; then echo "-- falta $src (se omite)"; return 0; fi
	if [ -e "$dst" ]; then
		echo "== $dst ya existe; no se modifica"
	else
		echo "== copiando $name a $dst"
		cp -a "$src" "$dst"
	fi
}

echo "== instalando repositorios en $DEST"
install_repo ios-mondrian
install_repo UniXNU-mondrian-ios27

echo "== instalando skills y agents"
for d in "$SRC/ios-mondrian/.github/skills/"* "$SESSION_DIR/extras/skills/"*; do
	[ -d "$d" ] || continue
	for home in "$HOME/.agents/skills" "$HOME/.claude/skills" "$HOME/.config/opencode/skills"; do
		mkdir -p "$home"
		cp -a "$d" "$home/" 2>/dev/null || true
	done
done

mkdir -p "$HOME/.config/opencode/agents" "$HOME/.config/opencode/commands"
for f in "$SRC/ios-mondrian/.opencode/agents/"*.md; do
	[ -f "$f" ] && cp -f "$f" "$HOME/.config/opencode/agents/" 2>/dev/null || true
done
for f in "$SRC/ios-mondrian/.opencode/commands/"*.md; do
	[ -f "$f" ] && cp -f "$f" "$HOME/.config/opencode/commands/" 2>/dev/null || true
done

echo "== comprobando herramientas"
for t in git python3; do
	if command -v "$t" >/dev/null 2>&1; then echo "   $t: OK"; else echo "   $t: FALTA (instala Xcode Command Line Tools)"; fi
done
if command -v brew >/dev/null 2>&1; then
	echo "   brew: OK"
	if ! command -v ipsw >/dev/null 2>&1; then
		echo "   ipsw: opcional -> brew install blacktop/tap/ipsw"
	fi
else
	echo "   brew: no instalado (opcional; instala Homebrew si necesitas ipsw)"
fi

REPO="$DEST/ios-mondrian"
if [ -f "$REPO/tools/check-agent.py" ]; then
	echo "== verificando el repo (puede tardar unos minutos)"
	cd "$REPO" || exit 1
	python3 tools/check-agent.py | tail -3
	python3 tools/validate-repo.py | tail -3
	echo "   para verificar los 536 parches: bash tools/check-patches.sh"
else
	echo "== $REPO no tiene tools/check-agent.py; saltan verificaciones"
fi

echo
echo "== estado de git"
if [ -d "$REPO/.git" ]; then
	cd "$REPO" || exit 1
	git status --porcelain
	git log --oneline -3
	git remote -v | head -2
fi

echo
echo "== siguientes pasos"
echo " 1. Inicia sesión en GitHub (Git Credential Manager) para poder hacer push."
echo " 2. Configura el token del tracker: export TRACKER_TOKEN=... (NO está en el zip)."
echo " 3. Lee TRANSFER-README.md y docs/HANDOFF_MACOS.md."
echo " 4. El trabajo sigue en las ramas feat/* y fix/*; mondrian es la base."
if command -v open >/dev/null 2>&1; then
	open "$SESSION_DIR/TRANSFER-README.md" 2>/dev/null || true
fi
