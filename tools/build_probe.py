"""Recompile the game and build the boot probe (finding 006).

usage: python tools/build_probe.py [--run] [--trace] [--cc gcc] [-j N]
Runs tools/recomp.py, compiles build/recomp/*.c and runtime/{rr_runtime,boot_probe}.c into
build/obj/, links build/boot_probe(.exe). --run runs it on disc/SLUS_201.74 (20 s limit).
"""
import argparse, glob, os, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
B = os.path.join(ROOT, 'build')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--run', action='store_true')
    ap.add_argument('--cc', default='gcc')
    ap.add_argument('-j', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--trace', action='store_true',
                    help='build boot_probe_trace with RR_TRACE: RR_TRACE_FIELD=N lists the calls of field N')
    a = ap.parse_args()
    subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'recomp.py')], check=True)
    obj = os.path.join(B, 'obj_trace' if a.trace else 'obj')
    os.makedirs(obj, exist_ok=True)
    for o in glob.glob(os.path.join(obj, '*.o')):
        os.remove(o)
    srcs = sorted(glob.glob(os.path.join(B, 'recomp', '*.c'))) + \
        [os.path.join(ROOT, 'runtime', f) for f in ('rr_runtime.c', 'hle_sif.c', 'hle_audio.c', 'hle_pad.c', 'hle_mc.c', 'hle_cdvd.c', 'hle_movie.c', 'kernel.c', 'vu.c', 'vif.c', 'boot_probe.c')]
    flags = ['-O1', '-Wall', '-Wno-unused-label', '-Wno-unused-variable', '-Wno-misleading-indentation',
             '-I' + os.path.join(ROOT, 'runtime'), '-I' + os.path.join(B, 'recomp')]
    if a.trace:
        flags.append('-DRR_TRACE')

    def cc(src):
        out = os.path.join(obj, os.path.splitext(os.path.basename(src))[0] + '.o')
        r = subprocess.run([a.cc, '-c', *flags, src, '-o', out], capture_output=True, text=True)
        return src, r.returncode, r.stderr

    errors = 0
    with ThreadPoolExecutor(a.j) as ex:
        for src, rc, err in ex.map(cc, srcs):
            if rc or err.strip():
                print(f'{os.path.basename(src)}: exit {rc}\n{err[:2000]}')
            errors += rc != 0
    if errors:
        raise SystemExit(f'{errors} files failed to compile')
    exe = os.path.join(B, ('boot_probe_trace' if a.trace else 'boot_probe') + ('.exe' if os.name == 'nt' else ''))
    subprocess.run([a.cc, '-o', exe, *sorted(glob.glob(os.path.join(obj, '*.o')))], check=True)
    print(f'compiled {len(srcs)} files, linked {exe}')
    if a.run:
        try:
            subprocess.run([exe, os.path.join(ROOT, 'disc', 'SLUS_201.74')], timeout=20)
        except subprocess.TimeoutExpired:
            print('(stopped after 20 s: the game is spinning, waiting on something the HLE must provide)')


if __name__ == '__main__':
    main()
