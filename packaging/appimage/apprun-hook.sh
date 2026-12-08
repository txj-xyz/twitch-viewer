# Sourced by the AppImage's AppRun before twitch-viewer starts.
# The bundled libva looks for VA-API drivers where Ubuntu keeps them; point it at the host's.
if [ -z "${LIBVA_DRIVERS_PATH:-}" ]; then
  for d in /usr/lib/x86_64-linux-gnu/dri /usr/lib64/dri /usr/lib/dri; do
    if ls "$d"/*_drv_video.so >/dev/null 2>&1; then
      export LIBVA_DRIVERS_PATH="$d"
      break
    fi
  done
fi
