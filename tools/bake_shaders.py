"""Bake the same HLSL programs for both native graphics APIs."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'src'
PROGRAMS = ('ShadowVS', 'PropLightVS', 'WorldVS', 'PropVS', 'HudVS',
            'WorldPS', 'DepthPS', 'ParticlePS', 'PreparePS', 'FinishPS', 'HudPS')


def compiler():
    local = ROOT / 'build/dxc/bin/x64/dxc.exe'
    exe = local if os.name == 'nt' and local.is_file() else shutil.which('dxc')
    if not exe and os.name == 'nt':
        raise SystemExit('Add DXC to PATH.')
    if not exe:
        raise SystemExit('DXC with SPIR-V support is required to bake the shaders.')
    return Path(exe)


def bake(out, vk_only):
    dxc = compiler()
    digest = hashlib.sha256(Path(__file__).read_bytes())
    for path in [dxc, *sorted(SOURCE.glob('*.hlsl*'))]:
        digest.update(path.read_bytes())
    digest.update(bytes([vk_only]))
    key = digest.digest()
    if out.exists():
        with out.open('rb') as previous:
            if previous.read(36) == b'DRS1' + key:
                return
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent) as tmp:
        target = Path(tmp) / 'shaders.bin'
        shader = Path(tmp) / 'compiled'
        with target.open('wb') as file:
            file.write(b'DRS1' + key)
            for vk in (False, True):
                flags = ['-spirv', '-fspv-target-env=vulkan1.3', '-fvk-use-dx-layout',
                         '-fvk-t-shift', '3', '0', '-fvk-s-shift', '9', '0'] if vk else []
                for entry in PROGRAMS:
                    blob = b''
                    if vk or not vk_only:
                        subprocess.run([dxc, '-O3', '-HV', '2018', '-E', entry, '-T',
                                        entry[-2:].lower() + '_6_0', *flags, '-Fo', shader,
                                        SOURCE / 'freehand.hlsl'], check=True)
                        blob = shader.read_bytes()
                    file.write(struct.pack('<I', len(blob)))
                    file.write(blob)
        target.replace(out)


if __name__ == '__main__':
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument('--out', type=Path, default=ROOT / 'build/dr_shaders.bin')
    args.add_argument('--vulkan-only', action='store_true')
    opt = args.parse_args()
    bake(opt.out, opt.vulkan_only)
