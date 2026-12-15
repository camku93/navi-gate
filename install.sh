#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

set -eu
cd "$(dirname "$0")"

LIB=/var/lib/navi-gate
CACHE=/var/cache/navi-gate
SHARE=/usr/share/navi-gate
CONF=/etc/greetd/config.toml
PKGS="greetd xorg-server xorg-xinit xorg-xauth xorg-setxkbmap libx11 libxft libxinerama fontconfig ttf-jetbrains-mono-nerd polkit make gcc pkgconf"

say() { printf '%s\n' "$*"; }
die() { printf 'navi-gate: %s\n' "$*" >&2; exit 1; }

S6_DEFAULT=/etc/s6/adminsv/default/contents.d
DMS="sddm lightdm gdm lxdm ly xdm display-manager displaymanager greetd"

init_system() {
	if [ -d /run/systemd/system ]; then echo systemd
	elif command -v rc-update >/dev/null 2>&1; then echo openrc
	elif command -v sv >/dev/null 2>&1; then echo runit
	elif command -v dinitctl >/dev/null 2>&1; then echo dinit
	elif command -v s6-rc >/dev/null 2>&1; then echo s6
	else echo unknown
	fi
}

runit_dir() {
	for d in /run/runit/service /etc/runit/runsvdir/default /var/service; do
		[ -d "$d" ] && { echo "$d"; return; }
	done
}

current_dm() {
	case $(init_system) in
	systemd)
		l=$(readlink -f /etc/systemd/system/display-manager.service 2>/dev/null || true)
		[ -n "$l" ] && [ -e "$l" ] && basename "$l" .service || echo none ;;
	openrc)
		for s in $DMS; do
			rc-update show default 2>/dev/null | grep -qw "$s" && { echo "$s"; return; }
		done
		echo none ;;
	runit)
		d=$(runit_dir)
		for s in $DMS; do
			[ -n "$d" ] && { [ -e "$d/$s" ] || [ -L "$d/$s" ]; } && { echo "$s"; return; }
		done
		echo none ;;
	dinit)
		for s in $DMS; do
			[ -e "/etc/dinit.d/boot.d/$s" ] && { echo "$s"; return; }
		done
		echo none ;;
	s6)
		for s in $DMS; do
			s6_enabled "$s" && { echo "$s"; return; }
		done
		echo none ;;
	*) echo none ;;
	esac
}

pretty() {
	case $1 in
	sddm) echo "SDDM" ;; lightdm) echo "LightDM" ;; gdm) echo "GDM" ;; ly) echo "ly" ;;
	greetd) echo "greetd" ;; none) echo "the plain console login" ;; *) echo "$1" ;;
	esac
}

service_off() {
	[ "$2" = none ] && return 0
	case $1 in
	systemd) sudo systemctl disable "$2.service" ;;
	openrc) sudo rc-update del "$2" default ;;
	runit) sudo rm -f "$(runit_dir)/$2" ;;
	dinit) sudo rm -f "/etc/dinit.d/boot.d/$2" ;;
	s6) s6_off "$2" ;;
	esac
}

service_on() {
	[ "$2" = none ] && return 0
	case $1 in
	systemd) sudo systemctl enable "$2.service" ;;
	openrc) sudo rc-update add "$2" default ;;
	runit) sudo ln -sfn "/etc/runit/sv/$2" "$(runit_dir)/$2" ;;
	dinit) sudo ln -sfn "/etc/dinit.d/$2" "/etc/dinit.d/boot.d/$2" ;;
	s6) s6_on "$2" ;;
	esac
}

s6_new() {
	command -v s6 >/dev/null 2>&1 && sudo s6 set status >/dev/null 2>&1
}

s6_state() {
	sudo s6 set status 2>/dev/null | grep -m1 -e "^$1/" -e "^$1-srv/" | cut -d/ -f2
}

s6_enabled() {
	if s6_new; then
		[ "$(s6_state "$1")" = active ]
	else
		[ -e "$S6_DEFAULT/$1" ]
	fi
}

s6_reload() {
	if s6_new; then
		sudo s6 repository sync >/dev/null && sudo s6 set commit >/dev/null && sudo s6 live install >/dev/null
	else
		sudo s6-db-reload >/dev/null
	fi
}

s6_on() {
	if s6_new; then
		sudo s6 repository sync >/dev/null
		[ -n "$(s6_state "$1")" ] || return 1
		sudo s6 set enable "$1" >/dev/null
	else
		sudo s6-rc-db list all 2>/dev/null | grep -qx "$1" || sudo s6-db-reload >/dev/null
		sudo s6-rc-db list all 2>/dev/null | grep -qx "$1" || return 1
		sudo mkdir -p "$S6_DEFAULT" && sudo touch "$S6_DEFAULT/$1"
	fi
	s6_reload
}

s6_off() {
	if s6_new; then
		sudo s6 set disable "$1" >/dev/null
	else
		sudo rm -f "$S6_DEFAULT/$1"
	fi
	s6_reload
}

runit_swap() {
	d=$(runit_dir)
	off=$1 on=$2
	[ "$off" = none ] && off=
	[ "$on" = none ] && on=
	sudo setsid -f sh -c "sleep 3; [ -z '$off' ] || rm -f '$d/$off'; sleep 2; [ -z '$on' ] || ln -sfn '/etc/runit/sv/$on' '$d/$on'" </dev/null >/dev/null 2>&1
}

own_file() {
	[ -e "$1" ] && ! pacman -Qqo "$1" >/dev/null 2>&1
}

undo() {
	[ -f "$LIB/previous" ] || die "navi-gate isn't installed, so there's nothing to undo."
	read -r init prev < "$LIB/previous"
	say "Putting back $(pretty "$prev")."
	if [ "$init" != runit ]; then
		service_off "$init" greetd || true
		service_on "$init" "$prev"
	fi
	if [ -f "$LIB/config.toml.backup" ]; then
		sudo install -m644 "$LIB/config.toml.backup" "$CONF"
	fi
	sudo rm -f /usr/bin/navi-gate /usr/bin/navi-gate-session /etc/polkit-1/rules.d/50-navi-gate.rules
	own_file /etc/init.d/greetd && sudo rm -f /etc/init.d/greetd
	own_file /etc/runit/sv/greetd/run && sudo rm -rf /etc/runit/sv/greetd
	own_file /etc/dinit.d/greetd && sudo rm -f /etc/dinit.d/greetd
	sudo rm -rf "$SHARE" "$CACHE" "$LIB" /usr/lib/navi-gate
	if [ "$init" = runit ]; then
		say "Done. $(pretty "$prev") comes back in a few seconds; this session will close."
		runit_swap greetd "$prev"
		return
	fi
	say "Done. Reboot to get your old login screen back."
	if own_file /etc/s6/adminsv/greetd/run; then
		say "Removing greetd's service. If you're in a navi-gate session, the screen may go blank; that's expected."
		sudo rm -rf /etc/s6/adminsv/greetd
		s6_reload
	fi
}

install_gate() {
	command -v pacman >/dev/null 2>&1 || die "this installer needs pacman (Arch Linux and Arch-based systems)."
	[ "$(id -u)" -ne 0 ] || die "run this as your own user, not root. It asks for your password when it needs it."
	init=$(init_system)
	[ "$init" != unknown ] || die "couldn't tell whether this system uses systemd, OpenRC, runit, dinit or s6."
	[ "$init" != runit ] || [ -n "$(runit_dir)" ] || die "couldn't find runit's service folder."
	prev=$(current_dm)

	say "navi-gate replaces your login screen."
	say "Right now you have: $(pretty "$prev")."
	[ "$prev" = greetd ] && say "greetd is already set up; navi-gate will become its greeter."
	printf 'Switch to navi-gate? [y/N] '
	read -r answer
	case $answer in [Yy]*) ;; *) say "Nothing was changed."; exit 0 ;; esac

	say "Installing what navi-gate needs..."
	pkgs=$PKGS
	if [ "$init" != systemd ]; then
		pkgs="$pkgs elogind"
		pacman -Si "elogind-$init" >/dev/null 2>&1 && pkgs="$pkgs elogind-$init"
	fi
	need=
	for p in $pkgs; do
		[ -n "$(pacman -T "$p")" ] && need="$need $p"
	done
	if [ -n "$need" ]; then
		# shellcheck disable=SC2086
		sudo pacman -S --needed --noconfirm $need
	fi
	if [ "$init" != systemd ] && pacman -Si "greetd-$init" >/dev/null 2>&1; then
		sudo pacman -S --needed --noconfirm "greetd-$init" >/dev/null 2>&1 ||
			say "Using navi-gate's own startup file for greetd."
	fi
	if ! id greeter >/dev/null 2>&1; then
		sudo useradd -r -M -d /var/lib/greetd -s /usr/bin/nologin -G video greeter ||
			die "couldn't create greetd's greeter user."
	fi

	say "Building navi-gate..."
	make -s clean
	make -s

	sudo install -Dm755 navi-gate /usr/bin/navi-gate
	sudo install -Dm755 navi-gate-session /usr/bin/navi-gate-session
	sudo install -Dm755 x-session /usr/lib/navi-gate/x-session
	sudo install -Dm644 navi-gate.rules /etc/polkit-1/rules.d/50-navi-gate.rules
	sudo install -d "$SHARE/themes"
	sudo install -m644 themes/* "$SHARE/themes/"
	sudo install -d -o greeter -g greeter -m700 "$CACHE"
	sudo install -d -m755 "$LIB"
	if [ ! -f "$LIB/settings" ]; then
		tmp=$(mktemp)
		sudo install -o "$(id -un)" -g "$(id -gn)" -m644 "$tmp" "$LIB/settings"
		rm -f "$tmp"
	fi
	[ -x "$HOME/.local/bin/navi-gate-sync" ] && "$HOME/.local/bin/navi-gate-sync"
	if [ ! -f "$LIB/previous" ]; then
		printf '%s %s\n' "$init" "$prev" | sudo tee "$LIB/previous" >/dev/null
		[ -f "$CONF" ] && sudo cp "$CONF" "$LIB/config.toml.backup"
	fi

	if [ "$init" = openrc ] && [ ! -e /etc/init.d/greetd ]; then
		sudo install -m755 greetd.openrc /etc/init.d/greetd
	fi
	if [ "$init" = runit ] && [ ! -e /etc/runit/sv/greetd/run ]; then
		sudo install -Dm755 greetd.runit /etc/runit/sv/greetd/run
	fi
	if [ "$init" = dinit ] && [ ! -e /etc/dinit.d/greetd ]; then
		sudo install -Dm644 greetd.dinit /etc/dinit.d/greetd
	fi
	if [ "$init" = s6 ] && [ ! -e /etc/s6/sv/greetd ] && [ ! -e /etc/s6/adminsv/greetd ]; then
		sudo install -Dm644 greetd.s6/type /etc/s6/adminsv/greetd/type
		sudo install -Dm755 greetd.s6/run /etc/s6/adminsv/greetd/run
		sudo install -Dm644 /dev/null /etc/s6/adminsv/greetd/dependencies.d/elogind
	fi
	if [ "$init" != systemd ]; then
		service_on "$init" dbus 2>/dev/null || true
		service_on "$init" elogind 2>/dev/null || true
	fi
	tmp=$(mktemp)
	printf '[terminal]\nvt = 7\n\n[default_session]\ncommand = "/usr/bin/navi-gate-session"\nuser = "greeter"\n' > "$tmp"
	sudo install -Dm644 "$tmp" "$CONF"
	rm -f "$tmp"

	say ""
	if [ "$init" = runit ]; then
		say "navi-gate is set up and starts in a few seconds; this session will close."
	else
		[ "$prev" = greetd ] || service_off "$init" "$prev"
		service_on "$init" greetd
		say "navi-gate is set up. Reboot to see it."
	fi
	say "If anything goes wrong: press Ctrl+Alt+F3, log in there, and run"
	say "  $(pwd)/install.sh --undo"
	say "to get $(pretty "$prev") back."
	if [ "$init" = runit ]; then
		if [ "$prev" = greetd ]; then
			sudo sv restart greetd >/dev/null 2>&1 || true
		else
			runit_swap "$prev" greetd
		fi
	fi
}

case ${1:-} in
--undo) undo ;;
"") install_gate ;;
*) say "Usage: ./install.sh [--undo]"; exit 1 ;;
esac
