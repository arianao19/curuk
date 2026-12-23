#!/bin/sh
# Audit the single panel-open keybinding.

set -eu

CONFIG_PATH="${1:-./example.toml}"
OS="$(uname -s)"

if [ ! -f "$CONFIG_PATH" ]; then
	printf 'error: config not found: %s\n' "$CONFIG_PATH" >&2
	exit 1
fi

section=""
open_key=""
open_set=0
retired=""
while IFS= read -r line || [ -n "$line" ]; do
	line="$(printf '%s' "$line" | sed 's/#.*$//')"
	trim="$(printf '%s' "$line" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')"
	[ -n "$trim" ] || continue
	case "$trim" in
	\[*\])
		section="$(printf '%s' "$trim" | sed 's/^\[//;s/\]$//')"
		continue
		;;
	esac
	case "$trim" in
	*=*) ;;
	*) continue ;;
	esac
	key="$(printf '%s' "$trim" | sed 's/=.*//;s/^[[:space:]]*//;s/[[:space:]]*$//')"
	val="$(printf '%s' "$trim" | sed 's/^[^=]*=[[:space:]]*//;s/[[:space:]]*$//;s/^"//;s/"$//')"
	if [ "$section" = "keybindings" ]; then
		case "$key" in
		open) open_key="$val"; open_set=1 ;;
		activate|grid|grid_recursive|hints|marks|scroll|quit) retired="$retired $section.$key" ;;
		esac
	fi
done < "$CONFIG_PATH"

if [ "$open_set" -eq 0 ]; then
	open_key="alt+;"
	open_state="default (unset)"
elif [ -z "$open_key" ]; then
	open_state="disabled (explicit empty; use curuk panel)"
else
	open_state="configured"
fi
norm="$(printf '%s' "$open_key" | tr '[:upper:]' '[:lower:]' | tr -d '[:space:]')"
norm="${norm%\"}"
norm="${norm#\"}"

printf '== curuk keybinding audit ==\n'
printf 'config: %s\n' "$CONFIG_PATH"
printf 'open: %s [%s]\n' "$open_key" "$open_state"
if [ -n "$retired" ]; then
	printf 'note: retired settings ignored:%s\n' "$retired"
fi

fail=0
warn=0
if [ "$open_set" -eq 1 ] && [ -z "$norm" ]; then
	printf 'note: daemon global hotkey disabled; `curuk panel` or an OS shortcut stays available\n'
else
	case "$norm" in
	*+*+*+*) printf 'WARN: more than two modifiers on open hotkey (%s); likely to conflict\n' "$open_key"; warn=1 ;;
	esac
fi

case "$OS" in
Darwin)
	case "$norm" in
	cmd+space|command+space|ctrl+space)
		printf 'WARN: open hotkey conflicts with macOS Spotlight/input source (%s)\n' "$open_key"
		warn=1
		;;
	opt+space|option+space)
		printf 'WARN: open hotkey overlaps the VoiceOver Control+Option+Space chord (%s)\n' "$open_key"
		warn=1
		;;
	ctrl+alt+space|ctrl+option+space|control+alt+space|control+option+space|alt+ctrl+space|option+ctrl+space)
		printf 'note: if VoiceOver is on, its Control+Option+Space wins; set [keybindings] open = "" and bind an OS shortcut to `curuk panel`\n'
		;;
	esac
	;;
Linux|FreeBSD|OpenBSD|NetBSD)
	case "$norm" in
	alt+space|mod1+space|ctrl+space)
		printf 'WARN: open hotkey may conflict with common WM bindings (%s)\n' "$open_key"
		warn=1
		;;
	esac
	;;
esac

printf 'scope: single panel-open hotkey; grid keys are local to the panel\n'
if [ "$fail" -ne 0 ]; then
	printf 'result: FAIL\n'
	exit 2
fi
if [ "$warn" -ne 0 ]; then
	printf 'result: PASS with warnings\n'
	exit 0
fi
printf 'result: PASS\n'
