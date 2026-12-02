#!/bin/sh
# Render every board's screens to PNGs with the desktop simulator (sim.cpp + the real include/ui.h).
#   sim/render.sh                 -> sim/out/<board>/<scenario>.png for all boards
#   sim/render.sh m5stick tdisplay -> only boards whose name contains one of the words
# Needs a C compiler and zlib (both come with Xcode's command line tools on macOS).
set -e
cd "$(dirname "$0")"
ROOT=..
BUILD=build
OUT=out

# LVGL: the copy PlatformIO already downloaded, else a fresh clone of the same version.
LVGL=$(ls -d $ROOT/.pio/libdeps/*/lvgl 2>/dev/null | head -1)
if [ -z "$LVGL" ]; then
  LVGL=$BUILD/lvgl
  [ -d "$LVGL" ] || git clone -q --depth 1 --branch v9.1.0 https://github.com/lvgl/lvgl.git "$LVGL"
fi
mkdir -p $BUILD/obj
CFLAGS="-O1 -w -DLV_CONF_INCLUDE_SIMPLE -I. -I$LVGL -I$LVGL/src"

# LVGL is built once into a static library (only rebuilt if lv_conf.h changes)
if [ ! -f $BUILD/liblvgl.a ] || [ lv_conf.h -nt $BUILD/liblvgl.a ]; then
  echo "building LVGL (one time, ~1 min)..."
  rm -f $BUILD/obj/*.o
  export CFLAGS BUILD
  find "$LVGL/src" -name '*.c' -print0 | xargs -0 -P 8 -n 1 sh -c \
    'o=$BUILD/obj/$(echo "$0" | sed "s|.*/src/||; s|/|_|g; s|\\.c\$|.o|"); cc -c $CFLAGS "$0" -o "$o"'
  rm -f $BUILD/liblvgl.a
  ar rcs $BUILD/liblvgl.a $BUILD/obj/*.o
fi

# the firmware's own fonts (big digits, status icons)
mkdir -p $BUILD/fonts
for f in $ROOT/src/font_*.c; do
  o=$BUILD/fonts/$(basename "$f" .c).o
  [ -f "$o" ] && [ "$o" -nt "$f" ] || cc -c $CFLAGS "$f" -o "$o"
done

# name        W    H    extra defines
BOARDS="
crowpanel-7           800  480
waveshare-p4-5        1280 720
tdisplay-s3           320  170
m5stickc-plus         240  135  -DUI_NO_GRAPH=1 -DHAS_BATTERY=1
m5sticks3             240  135  -DUI_NO_GRAPH=1 -DHAS_BATTERY=1
"
echo "$BOARDS" | while read -r name w h extra; do
  [ -z "$name" ] && continue
  if [ $# -gt 0 ]; then
    match=0; for f in "$@"; do case "$name" in *"$f"*) match=1;; esac; done
    [ $match = 1 ] || continue
  fi
  mkdir -p "$OUT/$name"
  c++ -std=c++17 -O1 -w -DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE -I. -Ishim -I$LVGL -I$ROOT/include \
      -DUI_W=$w -DUI_H=$h -DBOARD_NAME="\"$name\"" $extra \
      sim.cpp $BUILD/fonts/*.o $BUILD/liblvgl.a -lz -o "$BUILD/sim-$name"
  "$BUILD/sim-$name" "$OUT/$name"
done

# one page with everything: open sim/out/index.html
{
  echo '<!doctype html><meta charset=utf-8><title>Glucose display screens</title>'
  echo '<style>body{background:#222;color:#ddd;font:14px system-ui;margin:20px}h2{margin:28px 0 8px}'
  echo 'figure{display:inline-block;margin:0 14px 14px 0;vertical-align:top}img{display:block;border:1px solid #444;image-rendering:pixelated}'
  echo 'figcaption{margin-top:4px;color:#999}</style><h1>Glucose display screens</h1>'
  for d in "$OUT"/*/; do
    b=$(basename "$d")
    echo "<h2>$b</h2>"
    for f in "$d"*.png; do
      n=$(basename "$f" .png)
      w=$(sips -g pixelWidth "$f" 2>/dev/null | awk '/pixelWidth/{print $2}')
      # small panels at 2x so they're readable, big ones at half size
      [ "${w:-0}" -le 320 ] && s=$((w * 2)) || s=$((w / 2))
      echo "<figure><img src=\"$b/$n.png\" width=$s><figcaption>$n</figcaption></figure>"
    done
  done
} > "$OUT/index.html"
echo "gallery: sim/$OUT/index.html"
