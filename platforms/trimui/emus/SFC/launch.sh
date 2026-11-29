#!/bin/sh
# The stock desktop hands the ROM over as a bare path and expects the emulator
# to exit once the player leaves the game, which is exactly what the player
# does with a ROM argument. No RetroArch in the middle.
SDCARD=${SDCARD_PATH:-/mnt/SDCARD}

# The pak folder may be renamed (MRG.pak, MRG-Player.pak, ...). MainUI keeps
# this forwarder at a fixed path, so find the installed pak by its package id
# instead of spelling its folder.
for pak in "$SDCARD"/Apps/*; do
  [ -f "$pak/config.json" ] || continue
  if grep -q '"package"[[:space:]]*:[[:space:]]*"com.mrg.player"' "$pak/config.json" 2>/dev/null; then
    exec /bin/sh "$pak/launch.sh" "$*"
  fi
done

# A card installed before the package field existed, or one where the folder is
# still the old default.
if [ -f "$SDCARD/Apps/MRG.pak/launch.sh" ]; then
  exec /bin/sh "$SDCARD/Apps/MRG.pak/launch.sh" "$*"
fi

echo "MRG Player: no installed pak found under $SDCARD/Apps" >&2
exit 1
