#!/usr/bin/env sh
set -eu
python3 - <<'PY'
from pathlib import Path
w,h=64,48
palette=((221,32,48),(30,190,62),(38,66,220),(207,186,42))
wrong=((17,18,19),)*4
Path('source.rgb').write_bytes(bytes(v for colors in (palette,wrong) for y in range(h) for x in range(w) for v in colors[2*(y>=h//2)+(x>=w//2)]))
PY
ffmpeg -hide_banner -loglevel error -y -f rawvideo -pixel_format rgb24 -video_size 64x48 -framerate 2 -i source.rgb -frames:v 2 -an -c:v libx264 -pix_fmt yuv420p -preset slow -crf 14 -threads 1 -color_range tv -colorspace bt709 -color_primaries bt709 -color_trc bt709 -vf 'scale=out_color_matrix=bt709' -movflags +faststart -map_metadata -1 first-frame-colors.mp4
