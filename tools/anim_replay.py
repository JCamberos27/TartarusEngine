# Replays a saved moment (the animation debug overlay's Ctrl+F10, a .tanim file in %LOCALAPPDATA%\TartarusEngine\AnimMoments)
# in third person and prints the analysis. A moment saved with F10 on plays back its recorded poses (what was seen); one
# without, or TARTARUS_ANIM_REPLAY_MODE=resim, simulates the body again and says how far it strays from the recording.
#   python tools/anim_replay.py <engine exe> <moment.tanim> [--out DIR] [--cams chase,feet] [--no-video] [--label TEXT]
# One --npc-test animreplay run per camera (TARTARUS_ANIM_CAM), hidden and muted, each recording its frames (NPC_TEST_RECORD,
# one image per recorded frame); then one video in the comparison format: the chase camera over the feet camera, labelled,
# with a clock, at real speed and then at 0.25x (60 fps, CRF 16). To compare two builds, run each and put the videos side
# by side. ffmpeg: TARTARUS_FFMPEG, else the imageio-ffmpeg package's.
import argparse
import glob
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

FRAMES = re.compile(r'\[AnimReplay\] .*?: .* (\d+) frames over ([\d.]+) s')
FONT = 'C\\:/Windows/Fonts/arialbd.ttf'


def run(exe, moment, cam, out_dir, timeout):
    frames_dir = os.path.join(out_dir, cam)
    os.makedirs(frames_dir, exist_ok=True)
    for old in glob.glob(os.path.join(frames_dir, '*.jpg')):
        os.remove(old)
    env = dict(os.environ, TARTARUS_MUTE='1', TARTARUS_UNLOCKED_FPS='1', TARTARUS_ANIM_REPLAY=os.path.abspath(moment),
               TARTARUS_ANIM_CAM=cam, NPC_TEST_RECORD=os.path.abspath(frames_dir))
    env.pop('TARTARUS_SHOW', None)
    workdir = os.path.abspath(os.path.join(os.path.dirname(exe), '..', '..'))  # <repo>/<build dir>/Release/TartarusEngine.exe
    log = os.path.join(out_dir, cam + '.log')
    with open(log, 'w', encoding='utf-8', errors='replace') as f:
        try:
            subprocess.run([exe, '--npc-test', 'animreplay'], cwd=workdir, env=env, stdout=f, stderr=subprocess.STDOUT,
                           timeout=timeout)
        except subprocess.TimeoutExpired:
            f.write(f'\n[anim_replay] killed after {timeout} s\n')
    with open(log, encoding='utf-8', errors='replace') as f:
        lines = [l.rstrip() for l in f]
    return cam, frames_dir, lines


def ffmpeg_path():
    path = os.environ.get('TARTARUS_FFMPEG')
    if path:
        return path
    import imageio_ffmpeg
    return imageio_ffmpeg.get_ffmpeg_exe()


def text(s):
    return s.replace('\\', '/').replace(':', '\\:').replace("'", '')


def video(ffmpeg, cams, fps, out, label):
    args = [ffmpeg, '-y', '-loglevel', 'error']
    for _, frames_dir in cams:
        first = sorted(glob.glob(os.path.join(frames_dir, 'game_*.jpg')))[0]
        start = int(re.search(r'game_(\d+)\.jpg$', first).group(1))
        args += ['-framerate', f'{fps:.4f}', '-start_number', str(start), '-i', os.path.join(frames_dir, 'game_%05d.jpg')]
    box = f"fontfile='{FONT}':fontcolor=white:box=1:boxcolor=black@0.6:boxborderw=10"
    parts = []
    for i, (cam, _) in enumerate(cams):
        parts.append(f"[{i}:v]scale=1920:-2,setsar=1,drawtext={box}:fontsize=40:x=24:y=24:text='{cam.upper()}'[v{i}]")
    stack = ''.join(f'[v{i}]' for i in range(len(cams)))
    stack += f'vstack=inputs={len(cams)}' if len(cams) > 1 else 'null'
    stack += (f",drawtext={box}:fontsize=34:x=(w-tw)/2:y=24:text='{text(label)}'"
              f",drawtext={box}:fontsize=40:x=w-tw-24:y=24:text='%{{pts\\:hms}}',split[r][s]")
    parts.append(stack)
    parts.append(f"[r]drawtext={box}:fontsize=40:x=24:y=h-th-34:text='REAL SPEED'[real]")
    parts.append(f"[s]setpts=4*PTS,drawtext={box}:fontsize=40:x=24:y=h-th-34:text='0.25x'[slow]")
    parts.append('[real][slow]concat=n=2:v=1:a=0,fps=60,format=yuv420p[out]')
    args += ['-filter_complex', ';'.join(parts), '-map', '[out]', '-c:v', 'libx264', '-crf', '16', '-preset', 'medium', out]
    subprocess.run(args, check=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('exe')
    ap.add_argument('moment')
    ap.add_argument('--out', help='folder for the logs, frames and video (default anim_replay/<moment name>)')
    ap.add_argument('--cams', default='chase,feet')
    ap.add_argument('--no-video', action='store_true')
    ap.add_argument('--label', help="the video's banner (default the moment's name and the build's git describe)")
    ap.add_argument('--timeout', type=int, default=900)
    a = ap.parse_args()
    exe = os.path.abspath(a.exe)
    stem = os.path.splitext(os.path.basename(a.moment))[0]
    out_dir = os.path.abspath(a.out or os.path.join('anim_replay', stem))
    os.makedirs(out_dir, exist_ok=True)
    cams = [c.strip() for c in a.cams.split(',') if c.strip()]
    with ThreadPoolExecutor(max_workers=min(len(cams), 4)) as pool:
        results = list(pool.map(lambda c: run(exe, a.moment, c, out_dir, a.timeout), cams))

    ok = True
    for i, (cam, _, lines) in enumerate(results):
        print(f'== {cam} ({os.path.join(out_dir, cam + ".log")})')
        for l in lines:
            # The analysis once (the first run); each run's own checks and its distance from the recording.
            if l.startswith('[AnimReplay]') and (i == 0 or ' apart ' in l or 'PLAYBACK:' in l or 'ERROR' in l):
                print('  ' + l)
            if l.startswith('[NpcTest] FAIL'):
                print('  ' + l)
                ok = False
        if not any(l.startswith('[SmokeTest] PASS') for l in lines):
            print(f'  the {cam} run did not pass (see its log)')
            ok = False
    if a.no_video or not ok:
        return 0 if ok else 1

    m = next((FRAMES.search(l) for l in results[0][2] if FRAMES.search(l)), None)
    fps = 60.0
    if m and float(m.group(2)) > 0:
        fps = (int(m.group(1)) - 1) / float(m.group(2))  # the moment's own frame rate: one image per recorded frame
    build = next((l.split(' by ', 1)[1].split(',')[0] for l in results[0][2] if l.startswith('[AnimReplay]') and ' by ' in l), '')
    mode = next((l.split(' mode ', 1)[1].split(' ', 1)[0] for l in results[0][2] if l.startswith('[AnimReplay] mode ')), 'REPLAY')
    label = a.label or f'{stem}  (saved by {build})  {mode}'
    out = os.path.join(out_dir, f'{stem}_replay.mp4')
    video(ffmpeg_path(), [(cam, frames_dir) for cam, frames_dir, _ in results], fps, out, label)
    print(f'video: {out} ({fps:.1f} fps recorded)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
