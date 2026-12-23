#!/bin/sh
# HiDPI check on headless Sway: for each output scale the overlay must use the
# xdg-output logical size (viewport destination + pointer extent) and a buffer
# at native pixels. Usage: sh tests/wayland/scale.sh [scale ...] (from repo root)
set -u
fail=0
for scale in ${@:-1 1.5 2}; do
  runtime=$(mktemp -d)
  export XDG_RUNTIME_DIR="$runtime" WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1
  printf 'xwayland disable\noutput * scale %s\n' "$scale" >"$runtime/sway.conf"
  sway -c "$runtime/sway.conf" >"$runtime/c.log" 2>&1 &
  sp=$!
  i=0
  until ls "$runtime" | grep -q '^wayland-[0-9]$'; do i=$((i + 1)); [ $i -lt 50 ] || break; sleep 0.1; done
  WAYLAND_DISPLAY=$(ls "$runtime" | grep '^wayland-[0-9]$' | head -1)
  export WAYLAND_DISPLAY
  CURUK_BACKEND=wayland WAYLAND_DEBUG=1 ./curuk >"$runtime/u.log" 2>&1 &
  cp=$!
  sleep 1
  ./curuk panel
  sleep 0.8
  wtype -s 200 q -k Return
  sleep 0.8
  ./curuk quit
  sleep 0.3
  kill $cp $sp 2>/dev/null
  wait $cp $sp 2>/dev/null
  l=$(grep -o 'logical_size([0-9]*, [0-9]*)' "$runtime/u.log" | head -1 | tr -dc '0-9 ' )
  m=$(grep -o 'wl_output#[0-9]*\.mode([0-9]*, [0-9]*, [0-9]*' "$runtime/u.log" | head -1 | sed 's/.*(//' | tr -dc '0-9 ')
  b=$(grep -o 'create_buffer(new id wl_buffer#[0-9]*, 0, [0-9]*, [0-9]*' "$runtime/u.log" | tail -1 | sed 's/.*, 0, //' | tr -dc '0-9 ')
  d=$(grep -o 'set_destination([0-9]*, [0-9]*)' "$runtime/u.log" | tail -1 | tr -dc '0-9 ')
  e=$(grep -o 'motion_absolute([0-9]*, [0-9]*, [0-9]*, [0-9]*, [0-9]*)' "$runtime/u.log" | tail -1 | sed 's/.*(//' | tr -dc '0-9 ')
  # Buffer = round(logical * scale) per fractional-scale-v1; Sway floors
  # logical sizes, so at 3x 1280 px gives 426 logical and a 1278 px buffer.
  ok=$(echo "$l|$m|$b|$d|$e" | awk -F'|' -v s="$scale" '{
    split($1,L," "); split($2,M," "); split($3,B," "); split($4,D," "); split($5,E," ")
    print (L[1] > 0 && B[1] == int(L[1] * s + 0.5) && B[2] == int(L[2] * s + 0.5) && B[1] <= M[2] && D[1] == L[1] && D[2] == L[2] && E[4] == L[1] && E[5] == L[2]) ? "ok" : "bad" }')
  echo "scale=$scale logical=$l mode=$m buffer=$b dest=$d motion=$e $ok"
  [ "$ok" = ok ] || { fail=1; tail -5 "$runtime/c.log"; }
  rm -rf "$runtime"
done
exit $fail
