#!/usr/bin/env python3
"""Build PD2227 Adreno 740 kits and embed GMU + SQE + vivo PD2227 OEM-signed a740_zap.mbn."""
import base64
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tomllib
from pathlib import Path
from kernel_target import TRIPLE

ROOT = Path(__file__).resolve().parents[1]
PD2227_ZAP_BYTES = 12088
PD2227_ZAP_SHA256 = 'ec1bdc6b0608516e76f5d113b9cf7be3be536a28e7cc9c8a5c4948f119ef821e'

c_recipe = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/bsd_init.o.json').read_text().strip().rstrip(','))
cxx_recipe = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
out = ROOT / 'build/adreno740'
out.mkdir(parents=True, exist_ok=True)

sources = [ROOT / 'kits/Sm8550Platform' / name for name in ('ShengGmu.c', 'ShengGmuCommandDb.c')]
sources += [ROOT / 'kits/pd2227/ShengGmuVotes.c']
sources += [ROOT / 'kits/AdrenoFirmware' / name for name in
            ('AdrenoHfi.c', 'AdrenoHfiStartup.c', 'AdrenoHfiVotes.c', 'AdrenoFirmware.c')]
sources += sorted(p for p in (ROOT / 'kits/ArmSmmu4K').glob('ArmSmmu4K*.c'))
sources += [ROOT / 'kits/AdrenoPM4/AdrenoPM4.c']

objects = []
trace_hash = hashlib.sha256()
for path in sorted((ROOT / 'drivers/Adreno740').glob('Native*')):
    if path.is_file():
        trace_hash.update(path.name.encode())
        trace_hash.update(path.read_bytes())
trace_id = trace_hash.hexdigest()[:16]
(out / 'gpu-trace-build.json').write_text(json.dumps({
    'source_sha256': trace_hash.hexdigest(),
    'trace_source_id': trace_id,
    'target': TRIPLE,
}, indent=2) + '\n')

sources += sorted(p for p in (ROOT / 'drivers/Adreno740').glob('NativeAdreno*.cpp')
                  if p.name not in ('NativeAdrenoClient.cpp', 'NativeAdrenoService.cpp', 'NativeAdrenoAccelerator.cpp'))

for source in sources:
    recipe = c_recipe if source.suffix == '.c' else cxx_recipe
    obj = out / (source.stem + ('.kit.o' if source.suffix == '.c' else '.o'))
    command, i = [], 0
    while i < len(recipe['arguments']):
        value = recipe['arguments'][i]
        if value == recipe['file']:
            command.append(str(source))
        elif value == '-o':
            command += ['-o', str(obj)]
            i += 1
        elif value in ('-MF', '-MJ'):
            i += 1
        elif value == '-Xclang' and recipe['arguments'][i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W') and value not in ('-MD', '-MP'):
            command.append(value)
        i += 1
    command += [
        '-I', str(ROOT / 'kits/pd2227'),
        '-I', str(ROOT / 'kits/Sm8550Platform'),
        '-I', str(ROOT / 'kits/AdrenoFirmware'),
        '-I', str(ROOT / 'build/sheng-gmu'),
        '-I', str(ROOT / 'build/sheng-gpu-smmu'),
        '-I', str(ROOT / 'kits/AdrenoPM4'),
        '-I', str(ROOT / 'kits/ArmSmmu4K'),
        '-I', str(ROOT / '.cache/xnu-work/osfmk'),
        '-DNATIVE_GPU_BUILD_ID=0x' + trace_id + 'ULL',
        '-I', str(ROOT / 'drivers/Adreno740'),
        '-I', str(ROOT / 'build/adreno740/include'),
        '-Wall', '-Wextra', '-Werror',
        '-Wno-unused-parameter', '-Wno-incompatible-sysroot', '-Wno-c99-designator',
        '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
        '-Wno-unnecessary-virtual-specifier',
    ]
    result = subprocess.run(command, cwd=recipe['directory'], capture_output=True, text=True)
    if result.returncode:
        sys.exit(str(source) + ':\n' + result.stderr[-2500:])
    objects.append(obj)

# Resolve vivo PD2227 OEM-signed a740_zap.mbn from local cache or CI secret PD2227_A740_ZAP_B64
# (never committed to the public git repository).
zap_candidates = [
    ROOT / '.cache/firmware/pd2227-gpu/a740_zap.mbn',
    (ROOT / 'kits/pd2227').resolve().parent / '.cache/firmware/pd2227-gpu/a740_zap.mbn',
    out / 'pd2227_a740_zap.mbn',
]
zap_path = next((p for p in zap_candidates if p.is_file()), None)
if zap_path is None:
    b64 = os.environ.get('PD2227_A740_ZAP_B64', '').strip()
    if b64:
        zap_path = out / 'pd2227_a740_zap.mbn'
        zap_path.write_bytes(base64.b64decode(b64))
if zap_path is None or not zap_path.is_file():
    sys.exit('vivo PD2227 a740_zap.mbn missing: extract /vendor/firmware/a740_zap.mbn to board/.cache/firmware/pd2227-gpu/ or set PD2227_A740_ZAP_B64')
zap_blob = zap_path.read_bytes()
if len(zap_blob) != PD2227_ZAP_BYTES or hashlib.sha256(zap_blob).hexdigest() != PD2227_ZAP_SHA256:
    sys.exit(f'PD2227 a740_zap.mbn mismatch: len={len(zap_blob)} sha256={hashlib.sha256(zap_blob).hexdigest()}')

pins = json.loads((ROOT / 'scripts/data/adreno-inputs.json').read_text())['firmware']['files']
local = ROOT / '.cache/firmware/sheng-gpu'
embedded = [
    ('_native_adreno_firmware_image', local / 'qcom/gmu_gen70200.bin', pins['qcom/gmu_gen70200.bin']['bytes'], pins['qcom/gmu_gen70200.bin']['sha256']),
    ('_native_adreno_sqe_firmware_image', local / 'qcom/a740_sqe.fw', pins['qcom/a740_sqe.fw']['bytes'], pins['qcom/a740_sqe.fw']['sha256']),
    ('_native_adreno_zap_image', zap_path, PD2227_ZAP_BYTES, PD2227_ZAP_SHA256),
]
assembly = ['.section __DATA_CONST,__const']
for label, path, exp_bytes, exp_sha in embedded:
    blob = path.read_bytes() if path.is_file() else b''
    if len(blob) != exp_bytes or hashlib.sha256(blob).hexdigest() != exp_sha:
        sys.exit(f'firmware {path} missing or sha256 mismatch')
    assembly += [
        '.p2align 12', '.globl ' + label, label + ':',
        '.incbin ' + json.dumps(str(path)),
        label + '_end:',
        '.p2align 3', '.globl ' + label + '_size', label + '_size:',
        '.quad ' + label + '_end-' + label,
    ]
(out / 'firmware.S').write_text('\n'.join(assembly) + '\n')
subprocess.run(['xcrun', 'clang', '-target', TRIPLE, '-Wno-incompatible-sysroot', '-c', str(out / 'firmware.S'),
                '-o', str(out / 'firmware.o')], check=True)
objects.append(out / 'firmware.o')

archive = out / 'libAdreno740.a'
subprocess.run(['xcrun', 'ar', 'rcs', str(archive), *[str(o) for o in objects]], check=True)
defined = subprocess.run(['xcrun', 'nm', '-g', str(archive)], capture_output=True, text=True).stdout
missing = [s for s in ('_ShengGmuColdStart', '_ShengGmuBuildStartup',
                       '_ShengGmuCommandDbInputs', '_AdrenoFirmwarePlanGmu',
                       '_ArmSmmu4KAttachStreams', '_ArmSmmu4KBindMmio', '_AdrenoPM4Type7',
                       '_NativeAdrenoGmuContextBringup', '_native_adreno_zap_image')
           if (' T ' + s) not in defined and (' S ' + s) not in defined and (' D ' + s) not in defined]
if missing:
    sys.exit('Required kit definitions absent: ' + ', '.join(missing))
print(f'PASS: {len(objects)} PD2227 Adreno740 kit objects archived (with vivo PD2227 a740_zap.mbn)')

# If building against a custom OS profile (e.g. real iPhone ios-27.0.1-24A446), stage its matching
# IOAcceleratorES base ABI JSON for build-adreno740-accelerator.py.
profile_env = os.environ.get('UNIXNU_OS_PROFILE', '')
if profile_env and Path(profile_env).is_file():
    kc_sha = tomllib.loads(Path(profile_env).read_text()).get('kernel', {}).get('prelink', {}).get('kernelcache_sha256')
    build_id = os.environ.get('UNIXNU_IPSW_BUILD') or '24A446'
    script_dir = Path(__file__).resolve().parent
    for cand in sorted(script_dir.glob(f'ioaccelerator-base-abi-{build_id}*.json')):
        if json.loads(cand.read_text()).get('kernelcache_sha256') == kc_sha:
            dst = ROOT / f'build/gpu-analysis/ioaccelerator-base-abi-{build_id}.json'
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(cand, dst)
            print(f'Staged {cand.name} -> {dst}')
            break
