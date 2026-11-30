#!/usr/bin/env python3
"""Makes the home screen's pictures and copies them to the Vita.

  icons/<TITLEID>.png  128x128, 8-bit paletted (<= 255 colours: the plugin rounds icons through a
                       free palette entry)
  art/<TITLEID>.png    960x544, 8-bit paletted, under 440 KB (the plugin's read buffer; paletted
                       because a full-colour 960x544 picture is 2 MB in PAF and doesn't fit)

Sources, best first:
  icons: drawn stock icons for system apps (stock_icons.py); a square crop of the HexFlow box art
         (github.com/Andiweli/HexFlow-Covers) for games; otherwise the app's own icon is kept.
  art:   Steam "library hero" key art for games that are on Steam; otherwise a blurred, darkened
         background made from the box art or the icon (the PS5 does this for apps without art).

usage: assets.py <vita-ip> [--no-upload]
Reads the app list from the Vita's ur0:shell/db/app.db over vitacompanion's FTP. Uses curl and
ffmpeg. Everything is cached under assets/ next to this tools/ folder (only for this Vita).
"""
import os
import sqlite3
import subprocess
import sys
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(os.path.dirname(HERE), 'assets')
DL, ICONS, ART = (os.path.join(ROOT, d) for d in ('dl', 'icons', 'art'))
REMOTE = 'ux0:/data/mkd-ps5shell'
UA = {'User-Agent': 'Mozilla/5.0'}

# Games on Steam (checked by hand: the search finds look-alikes too).
STEAM = {
    'PCSB00213': 42700,     # Call of Duty: Black Ops
    'PCSE00089': 1262560,   # Need for Speed Most Wanted
    'A3A400001': 1454400,   # Cookie Clicker
    'PCSB00825': 224480,    # Octodad: Dadliest Catch
    'PCSF00570': 49520,     # Borderlands 2
    'PCSE00459': 1419170,   # My Singing Monsters
    'PCSF00105': 3590,      # Plants vs. Zombies
}
HEXFLOW = 'https://raw.githubusercontent.com/Andiweli/HexFlow-Covers/main/Covers/PSVita/{}.png'
STEAM_HERO = ['https://shared.akamai.steamstatic.com/store_item_assets/steam/apps/{}/library_hero.jpg',
              'https://cdn.akamai.steamstatic.com/steam/apps/{}/library_hero.jpg']


def ffmpeg(*args):
    subprocess.run(['ffmpeg', '-loglevel', 'error', '-y', *args], check=True)


def fetch(url, dst):
    """Downloads once (cached); returns the path or None."""
    if os.path.exists(dst):
        return dst if os.path.getsize(dst) else None
    try:
        data = urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=30).read()
    except Exception:
        data = b''
    open(dst, 'wb').write(data)
    return dst if data else None


def paletted(src_filter_args, dst, colors=255, max_bytes=None):
    """Runs an ffmpeg filter chain into an 8-bit paletted PNG, fewer colours until it fits."""
    while True:
        ffmpeg(*src_filter_args[:-1], '-filter_complex',
               f'{src_filter_args[-1]},split[a][b];[a]palettegen=max_colors={colors}:stats_mode=full[p];[b][p]paletteuse=dither=sierra2_4a',
               '-frames:v', '1', dst)
        if not max_bytes or os.path.getsize(dst) <= max_bytes or colors <= 32:
            return
        colors //= 2


def vita_ftp(path):
    return f'ftp://{IP}:1337//{path}'


def load_apps():
    db = os.path.join(DL, 'app.db')
    subprocess.run(['curl', '-sS', '--ftp-method', 'nocwd', '-o', db, vita_ftp('ur0:/shell/db/app.db')], check=True)
    c = sqlite3.connect(f'file:{db}?mode=ro', uri=True)
    return c.execute('select titleId, title, iconPath from tbl_appinfo_icon where titleId is not null').fetchall()


def own_icon(tid, icon_path):
    dst = os.path.join(DL, f'{tid}.icon0.png')
    if not os.path.exists(dst):
        dev, rest = icon_path.split(':', 1)
        subprocess.run(['curl', '-sS', '--ftp-method', 'nocwd', '-o', dst, vita_ftp(f'{dev}:{rest}')])
    return dst if os.path.exists(dst) and os.path.getsize(dst) else None


def make(apps):
    import stock_icons
    os.makedirs(DL, exist_ok=True); os.makedirs(ICONS, exist_ok=True); os.makedirs(ART, exist_ok=True)
    for tid, title, icon_path in apps:
        icon_out, art_out = os.path.join(ICONS, tid + '.png'), os.path.join(ART, tid + '.png')
        cover = None if tid.startswith('NPXS') else fetch(HEXFLOW.format(tid), os.path.join(DL, f'{tid}.cover.png'))
        # icon
        icon_src = None
        if tid in stock_icons.ICONS:
            ops, top, bottom = stock_icons.ICONS[tid]
            icon_src = os.path.join(DL, f'{tid}.stock.png')
            open(icon_src, 'wb').write(stock_icons.draw(ops, top, bottom))
            paletted(['-i', icon_src, '[0]scale=128:128'], icon_out)
            how_icon = 'stock'
        elif cover:
            # the box art below the blue "PS VITA" band, square, clear of the rating box
            paletted(['-i', cover, '[0]crop=214:214:18:36,scale=128:128:flags=lanczos'], icon_out)
            how_icon = 'box art'
        else:
            how_icon = 'own'
        # art
        hero = None
        if tid in STEAM:
            for u in STEAM_HERO:
                hero = fetch(u.format(STEAM[tid]), os.path.join(DL, f'{tid}.hero.{STEAM_HERO.index(u)}.jpg'))
                if hero:
                    break
        if hero:
            paletted(['-i', hero, '[0]scale=-2:544:flags=lanczos,crop=960:544'], art_out, 256, 440_000)
            how_art = 'Steam key art'
        else:
            src = cover or (icon_out if how_icon != 'own' else own_icon(tid, icon_path))
            if not src:
                print(f'{tid:10} {title[:30]:30} icon {how_icon:8} art: none (no source)')
                continue
            if cover:  # blurred box art: the game's scene, softened and darkened
                chain = '[0]scale=960:960:flags=bicubic,crop=960:544,boxblur=28:3,eq=brightness=-0.12:saturation=1.3'
            else:      # an icon would show as a smudge: keep only its colours, as a smooth gradient
                chain = '[0]scale=6:4:flags=area,scale=960:544:flags=neighbor,gblur=sigma=90:steps=3,eq=brightness=-0.20:saturation=1.15'
            paletted(['-i', src, chain], art_out, 256, 440_000)
            how_art = 'blurred ' + ('box art' if cover else 'icon')
        print(f'{tid:10} {title[:30]:30} icon {how_icon:8} art {how_art}')


def avatar():
    """The PSN avatar from ur0:user/00/np/myprofile.dat (its URL is stored there) -> avatar.png."""
    prof = os.path.join(DL, 'myprofile.dat')
    subprocess.run(['curl', '-sS', '--ftp-method', 'nocwd', '-o', prof, vita_ftp('ur0:/user/00/np/myprofile.dat')])
    if not os.path.exists(prof):
        return None
    data = open(prof, 'rb').read()
    start = data.find(b'http')
    if start < 0:
        return None
    url = data[start:data.index(b'\0', start)].decode()
    src = fetch(url.replace('_s.png', '_l.png'), os.path.join(DL, 'avatar_l.png')) or fetch(url, os.path.join(DL, 'avatar_s.png'))
    if not src:
        return None
    out = os.path.join(ROOT, 'avatar.png')
    paletted(['-i', src, '[0]scale=128:128:flags=lanczos'], out)
    print('avatar from', url)
    return out


def upload():
    files = [(os.path.join(d, f), f'{REMOTE}/{sub}/{f}') for sub, d in (('icons', ICONS), ('art', ART)) for f in sorted(os.listdir(d))]
    # one connection for everything (vitacompanion's FTP doesn't like many): MKD the folders first
    args = ['curl', '-sS', '--ftp-method', 'nocwd', '-Q', f'*MKD /{REMOTE}', '-Q', f'*MKD /{REMOTE}/icons', '-Q', f'*MKD /{REMOTE}/art']
    av = os.path.join(ROOT, 'avatar.png')
    if os.path.exists(av):
        files.append((av, f'{REMOTE}/avatar.png'))
    for local, remote in files:
        args += ['-T', local, vita_ftp(remote)]
    subprocess.run(args, check=True)
    print(f'uploaded {len(files)} files to {REMOTE}')


if __name__ == '__main__':
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    IP = sys.argv[1]
    sys.path.insert(0, HERE)
    os.makedirs(DL, exist_ok=True)
    make(load_apps())
    avatar()
    if '--no-upload' not in sys.argv:
        upload()
