#!/usr/bin/env python3
"""Cross-compile build/gen/*.cpp + src/game/glue.cpp into libsa2b_game.so (arm64-v8a)."""
import argparse
import concurrent.futures
import os
from pathlib import Path
import subprocess
import sys
import time


def compile_one(args):
    src, obj, cmd, env = args
    t0 = time.monotonic()
    res = subprocess.run(cmd, env=env, capture_output=True, text=True)
    dt = time.monotonic() - t0
    if res.returncode != 0:
        return False, src, dt, (res.stdout or '') + (res.stderr or '')
    return True, src, dt, ''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--gen', type=Path, required=True)
    p.add_argument('--main-lib', type=Path, required=True)
    p.add_argument('--ndk', type=Path, required=True)
    p.add_argument('--out', type=Path, required=True)
    p.add_argument('--obj-dir', type=Path, default=Path('build/android-game-obj'))
    p.add_argument('--jobs', type=int, default=2)
    p.add_argument('--memory-mb', type=int, default=2048)
    args = p.parse_args()

    root = Path(__file__).resolve().parent.parent
    gen_dir = args.gen.resolve()
    main_lib = args.main_lib.resolve()
    ndk = args.ndk.resolve()
    out_so = args.out.resolve()
    obj_dir = args.obj_dir.resolve()
    obj_dir.mkdir(parents=True, exist_ok=True)
    out_so.parent.mkdir(parents=True, exist_ok=True)

    toolchain_bin = ndk / 'toolchains/llvm/prebuilt/linux-x86_64/bin'
    clangxx = toolchain_bin / 'aarch64-linux-android28-clang++'
    llvm_nm = toolchain_bin / 'llvm-nm'
    llvm_readelf = toolchain_bin / 'llvm-readelf'
    limiter = root / 'scripts/limited-compiler.py'

    if not clangxx.is_file():
        raise SystemExit(f'NDK compiler not found: {clangxx}')
    if not main_lib.is_file():
        raise SystemExit(f'libmain.so not found: {main_lib}')

    sources = sorted(gen_dir.glob('*.cpp'), key=lambda x: x.stat().st_size, reverse=True)
    glue = root / 'src/game/glue.cpp'
    if not sources:
        raise SystemExit(f'No generated .cpp files in {gen_dir}')
    sources.append(glue)

    header_deps = [
        root / 'src/runtime/ctx.h',
        root / 'src/runtime/modules.h',
        root / 'src/runtime/abi.h',
    ]
    newest_hdr = max(h.stat().st_mtime for h in header_deps)

    # Also consider generated headers in gen_dir
    gen_hdrs = list(gen_dir.glob('*.h'))
    if gen_hdrs:
        newest_hdr = max(newest_hdr, max(h.stat().st_mtime for h in gen_hdrs))

    base_flags = [
        '-std=c++20',
        '-O2',
        '-g0',
        '-fPIC',
        '-fvisibility=hidden',
        '-fno-exceptions',
        '-fno-rtti',
        '-DSA2B_GAME_DLL',
        f'-I{root / "src"}',
        f'-I{gen_dir}',
        '-Wno-unused-label',
        '-Wno-unused-variable',
        '-Wno-unused-but-set-variable',
        '-Wno-parentheses-equality',
        '-Wno-shift-count-overflow',
    ]

    env = os.environ.copy()
    env['SA2B_COMPILER_MEMORY_MB'] = str(args.memory_mb)

    tasks = []
    objs = []
    skipped = 0
    for src in sources:
        obj_name = src.stem + '.o' if src != glue else 'sa2b_game_glue.o'
        obj = obj_dir / obj_name
        objs.append(obj)
        if obj.is_file() and obj.stat().st_mtime >= max(src.stat().st_mtime, newest_hdr):
            skipped += 1
            continue
        cmd = [
            sys.executable,
            str(limiter),
            str(clangxx),
            *base_flags,
            '-c',
            str(src),
            '-o',
            str(obj),
        ]
        tasks.append((src, obj, cmd, env))

    total = len(sources)
    print(f'[module] {total} sources ({skipped} cached, {len(tasks)} to compile), jobs={args.jobs}, cap={args.memory_mb} MiB')
    sys.stdout.flush()

    done = skipped
    t_start = time.monotonic()
    failed = []
    if tasks:
        with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as ex:
            futs = [ex.submit(compile_one, t) for t in tasks]
            for fut in concurrent.futures.as_completed(futs):
                ok, src, dt, err = fut.result()
                done += 1
                if not ok:
                    failed.append((src, err))
                    print(f'[module] FAIL [{done}/{total}] {src.name} ({dt:.1f}s)\n{err}', flush=True)
                elif done % 10 == 0 or done == total or dt >= 15.0:
                    elapsed = time.monotonic() - t_start
                    print(f'[module] [{done}/{total}] {src.name} ({dt:.1f}s, elapsed {elapsed:.0f}s)', flush=True)

    if failed:
        raise SystemExit(f'{len(failed)} file(s) failed to compile')

    # Single-threaded link without tight 2 GiB cap so 273 object files link cleanly.
    rsp = obj_dir / 'objects.rsp'
    rsp.write_text('\n'.join(f'"{o}"' for o in objs) + '\n')
    link_cmd = [
        str(clangxx),
        '-shared',
        '-fuse-ld=lld',
        '-Wl,-z,max-page-size=16384',
        '-Wl,-soname,libsa2b_game.so',
        f'-L{main_lib.parent}',
        '-lmain',
        '-lm',
        '-lc',
        '-o',
        str(out_so),
        f'@{rsp}',
    ]
    print(f'[module] linking {len(objs)} objects -> {out_so}', flush=True)
    t_link = time.monotonic()
    res = subprocess.run(link_cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stdout, file=sys.stderr)
        print(res.stderr, file=sys.stderr)
        raise SystemExit('Link failed')
    print(f'[module] linked in {time.monotonic() - t_link:.1f}s ({out_so.stat().st_size / (1024 * 1024):.1f} MiB)', flush=True)

    # Verify ABI/exports/alignment
    nm = subprocess.run([str(llvm_nm), '-D', '--defined-only', str(out_so)], capture_output=True, text=True, check=True)
    if 'sa2b_game_module' not in nm.stdout:
        raise SystemExit('Verification failed: sa2b_game_module not exported!')
    dyns = nm.stdout.strip().splitlines()
    print(f'[module] exported symbols: {len(dyns)} (sa2b_game_module present)', flush=True)

    dyn = subprocess.run([str(llvm_readelf), '-d', str(out_so)], capture_output=True, text=True, check=True)
    if 'libmain.so' not in dyn.stdout:
        raise SystemExit('Verification failed: DT_NEEDED libmain.so missing!')
    ph = subprocess.run([str(llvm_readelf), '-l', str(out_so)], capture_output=True, text=True, check=True)
    for line in ph.stdout.splitlines():
        if 'LOAD' in line:
            print(f'[module] {line.strip()}', flush=True)


if __name__ == '__main__':
    main()
