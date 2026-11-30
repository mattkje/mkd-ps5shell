#!/usr/bin/env bash
# Makes the home screen music loop and uploads it: ux0:data/mkd-ps5shell/music.pcm, raw 16-bit
# stereo 48 kHz (the plugin loops it). The source is an hour-long recording of the PS5 login
# screen music; one period of it (110.03575 s, found by autocorrelating the loudness curve and
# refined to the sample) loops seamlessly.
#   tools/music.sh <vita-ip>
set -euo pipefail
IP="${1:?usage: music.sh <vita-ip>}"
D="$(cd "$(dirname "$0")/.." && pwd)/assets/music"
mkdir -p "$D"
[ -f "$D/ps5_home.webm" ] || ~/.local/share/yt-dlp/yt-dlp --no-playlist -f bestaudio -o "$D/ps5_home.%(ext)s" "https://www.youtube.com/watch?v=XT_ADYRv2K8"
ffmpeg -loglevel error -y -i "$D/ps5_home.webm" -af "atrim=start=100:end=210.03575,asetpts=PTS-STARTPTS,aresample=48000" -ac 2 -f s16le "$D/music.pcm"
curl -sS --ftp-method nocwd -Q "*MKD /ux0:/data/mkd-ps5shell" -T "$D/music.pcm" "ftp://$IP:1337//ux0:/data/mkd-ps5shell/music.pcm"
echo "uploaded $(stat -c %s "$D/music.pcm") bytes"
