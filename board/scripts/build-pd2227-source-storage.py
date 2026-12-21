#!/usr/bin/env python3
"""Build PD2227 arm64e source UFS runtime (unixnu-only safety guard) + RamBlock + VerifiedRoot.

Safety invariant for vivo X90 Pro+ (PD2227) dual-boot with Android Evolution X 17:
- Rewrites ShengUfs RootLayout.h at build time so GPT discovery ONLY targets partition "unixnu"
  (never Android's "userdata"). Hard-fails if the replacement does not match exactly once.
- Keeps the archive lean by omitting Xiaomi-specific BootLog/BootDiagExport/WifiFirmware/BluetoothFirmware
  and providing weak hidden stubs for optional boot_log_* hooks.
"""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def helper(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def prepare_pd2227_safe_ufs(src_dir: Path, dst_dir: Path) -> Path:
    dst_dir.mkdir(parents=True, exist_ok=True)
    for item in src_dir.iterdir():
        if item.is_file() and item.suffix in ('.h', '.hpp', '.c', '.cpp'):
            shutil.copyfile(item, dst_dir / item.name)
    root_layout = dst_dir / 'RootLayout.h'
    text = root_layout.read_text()
    old = 'static const char wanted[] = "userdata";'
    new = 'static const char wanted[] = "unixnu";'
    if text.count(old) != 1:
        raise SystemExit(f'PD2227 UFS safety guard failed: expected 1 occurrence of {old!r} in RootLayout.h, found {text.count(old)}')
    text = text.replace(old, new, 1)
    text = text.replace('userdata partition', 'unixnu partition')
    root_layout.write_text(text)

    native_ufs = dst_dir / 'NativeUfs.cpp'
    ufs_text = native_ufs.read_text()
    ufs_text = ufs_text.replace('in userdata (status', 'in unixnu (status')
    native_ufs.write_text(ufs_text)
    print(f'PD2227 UFS safety guard: RootLayout.h locked to GPT partition "unixnu" ({dst_dir})')
    return native_ufs


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=ROOT)
    parser.add_argument('--device', type=Path)
    parser.add_argument('--storage-source', type=Path)
    parser.add_argument('--policy-dir', type=Path)
    args = parser.parse_args()

    tree = args.tree.resolve()
    device = (args.device or tree).resolve()
    storage = (args.storage_source or tree / 'refer/IOStorageFamily').resolve()
    build_id = os.environ.get('UNIXNU_IPSW_BUILD') or '24A446'

    policies = args.policy_dir or (tree / f'build/verified-root-{build_id}')
    if not args.policy_dir and not policies.is_dir():
        shipped = sorted(tree.glob(f'scripts/policies/*{build_id}'))
        if len(shipped) != 1:
            parser.error(f'no policy directory for {build_id}: expected scripts/policies/*{build_id}')
        policies = shipped[0]
    policies = policies.resolve()

    package_dirs = [tree / 'kits/pd2227', device / 'package', tree / 'package']
    def device_source(relative):
        for directory in package_dirs:
            candidate = directory / relative
            if candidate.is_file():
                return candidate
        parser.error(f'{relative} not found in {package_dirs}')

    os.environ['UNIXNU_XNU_ARCH'] = 'arm64e'
    build = helper('source_compile', ROOT / 'scripts/build-sheng-source-drivers.py')
    headers = helper('source_headers', ROOT / 'scripts/prepare-storage-headers.py')
    target = helper('source_target', ROOT / 'scripts/kernel_target.py')

    out = tree / 'build/sheng-source-storage'
    out.mkdir(parents=True, exist_ok=True)
    header_report = headers.prepare(storage, '7edb88fbae296fb7c8ce2f64e115e116e566d51c', out / 'headers')

    tables_in_userdata = os.environ.get('XNU_SOURCE_STORAGE_TABLES', '') == 'userdata'
    default_policies = 'OS,SystemOS,App' if (policies / 'App').is_dir() else 'OS,SystemOS'
    selected = [name.strip() for name in os.environ.get('UNIXNU_SOURCE_STORAGE_POLICIES', default_policies).split(',')
                if name.strip() in ('OS', 'SystemOS', 'App')]
    if not selected:
        parser.error('no valid storage policies selected')

    key = (policies / f'{selected[0]}/trusted-key.bin').read_bytes()
    if len(key) != 395 or any(key != (policies / f'{name}/trusted-key.bin').read_bytes() for name in selected[1:]):
        parser.error('policy trusted keys missing or mismatched')

    manifests = []
    for name in selected:
        header_file = policies / name / 'manifest.header.bin'
        full_file = policies / name / 'manifest.bin'
        chosen = header_file if (tables_in_userdata and header_file.is_file()) else full_file
        if not chosen.is_file():
            chosen = header_file if header_file.is_file() else full_file
        if not chosen.is_file():
            parser.error(f'missing policy manifest for {name} in {policies / name}')
        manifests.append(chosen.read_bytes())

    cursor = 0
    table = b''
    for data in manifests:
        table += struct.pack('<QQ', cursor, len(data))
        cursor += len(data)
    bundle = struct.pack('<8sQQQ', b'VROOTB01', 1, len(manifests), cursor) + table + b''.join(manifests)
    (out / 'root-policies.bin').write_bytes(bundle)

    anchor = out / 'RootAnchor.c'
    anchor.write_text('#include <stdint.h>\nconst uint8_t verified_root_key[395] = {' +
                      ','.join(str(b) for b in key) + '};\n')

    stubs = out / 'Pd2227StorageStubs.c'
    stubs.write_text('''#include <stdint.h>
__attribute__((weak, visibility("hidden"))) void boot_log_tick(unsigned now) { (void)now; }
__attribute__((weak, visibility("hidden"))) void boot_log_checkpoint(const char *tag) { (void)tag; }
__attribute__((weak, visibility("hidden"))) void boot_log_flush_now(void) {}
__attribute__((weak, visibility("hidden"))) volatile uint32_t boot_log_state = 0;
__attribute__((weak, visibility("hidden"))) volatile uint32_t boot_log_rounds = 0;
__attribute__((weak, visibility("hidden"))) volatile uint32_t boot_log_errors = 0;
__attribute__((weak, visibility("hidden"))) const char *volatile boot_log_open_refusal = 0;
__attribute__((weak, visibility("hidden"))) int sheng_boot_watchdog_policy(void *p, uint64_t scratch) { (void)p; (void)scratch; return 0; }
''')

    base = out / 'IOBlockStorageDevice.cpp'
    original = (storage / 'IOBlockStorageDevice.cpp').read_text()
    macro = 'OSDefineMetaClassAndAbstractStructors(IOBlockStorageDevice,IOService)'
    if original.count(macro) != 1:
        parser.error('Pinned IOBlockStorageDevice registration macro changed')
    base.write_text(original.replace(macro, '''
extern "C" const OSMetaClass *native_source_storage_parent(void);
OSDefineMetaClassWithInit(IOBlockStorageDevice, IOService, )
IOBlockStorageDevice::MetaClass::MetaClass()
    : OSMetaClass("UniXNUBlockStorageDevice", native_source_storage_parent(), sizeof(IOBlockStorageDevice)) {}
OSDefineAbstractStructors(IOBlockStorageDevice, IOService)
OSDefineOperatorMethods(IOBlockStorageDevice)
'''))

    safe_ufs_dir = out / 'pd2227-ufs'
    safe_ufs_cpp = prepare_pd2227_safe_ufs(tree / 'drivers/ShengUfs', safe_ufs_dir)

    obj = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837'
    cpp = json.loads((obj / 'iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
    c = json.loads((obj / 'osfmk/DEVELOPMENT/startup.o.json').read_text().strip().rstrip(','))

    includes = [
        '-I', str(safe_ufs_dir),
        '-I', str(out / 'headers/include'),
        '-I', str(tree / 'kits/VerifiedRoot/include'),
        '-I', str(tree / 'drivers/VirtioMmioBlock'),
        '-I', str(tree / 'kits/pd2227'),
        '-I', str(tree / '.cache/xnu-work/osfmk'),
    ]
    flags = [
        '-DNATIVE_UFS_SOURCE_API=1',
        '-DNATIVE_VERIFIED_BLOCK=1',
        '-DNATIVE_VERIFIED_BLOCK_MULTI_POLICY=1',
        '-DNATIVE_VERIFIED_POLICY_HANDOFF=1',
    ]

    sources = [
        base,
        safe_ufs_cpp,
        tree / 'drivers/RamBlock/NativeRamBlock.cpp',
        device_source('SourceStorage.cpp'),
        device_source('SourceRootPolicies.cpp'),
        device_source('SourceRootBinding.cpp'),
        device_source('BootReset.c'),
        tree / 'kits/VerifiedRoot/src/verified_root.c',
        tree / 'kits/VerifiedRoot/adapters/xnu_crypto.c',
        anchor,
        stubs,
    ]

    objects = []
    inputs = {}
    late_symbols = {
        'IOBlockStorageDevice.cpp': '__GLOBAL__sub_I_IOBlockStorageDevice.cpp',
        'NativeUfs.cpp': '__GLOBAL__sub_I_NativeUfs.cpp',
        'NativeRamBlock.cpp': '__GLOBAL__sub_I_NativeRamBlock.cpp',
    }
    llvm_objcopy = Path(subprocess.check_output(['brew', '--prefix', 'llvm'], text=True).strip()) / 'bin/llvm-objcopy'
    if not llvm_objcopy.is_file():
        llvm_objcopy = Path(shutil.which('llvm-objcopy') or 'llvm-objcopy')

    for src in sources:
        recipe = c if src.suffix == '.c' else cpp
        dst = out / (src.stem + '.o')
        extra = list(includes) + list(flags)
        if src.name == 'NativeUfs.cpp':
            extra.append('-mgeneral-regs-only')
        cmd, i = [], 0
        args_list = recipe['arguments']
        while i < len(args_list):
            v = args_list[i]
            if v == recipe['file']:
                cmd.append(str(src))
            elif v == '-o':
                cmd += ['-o', str(dst)]
                i += 1
            elif v in ('-MF', '-MJ'):
                i += 1
            elif v == '-Xclang' and i + 1 < len(args_list) and args_list[i + 1].startswith('-W'):
                i += 1
            elif not v.startswith('-W') and v not in ('-MD', '-MP'):
                cmd.append(v)
            i += 1
        cmd += extra + [
            '-Wall', '-Wextra', '-Werror',
            '-Wno-unused-parameter', '-Wno-c99-designator',
            '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
            '-Wno-unnecessary-virtual-specifier', '-Wno-incompatible-sysroot',
            '-Wno-missing-field-initializers',
        ]
        res = subprocess.run(cmd, cwd=recipe['directory'], capture_output=True, text=True)
        if res.returncode != 0:
            raise SystemExit(f'compile failed for {src}:\n{res.stderr[-3000:]}')
        inputs[src.name] = build.sha(src)
        if src.name in late_symbols:
            late = out / (src.stem + '.late.o')
            subprocess.run([
                str(llvm_objcopy),
                '--remove-section=__DATA,__mod_init_func',
                f'--globalize-symbol={late_symbols[src.name]}',
                str(dst), str(late)
            ], check=True)
            objects.append(late)
        else:
            objects.append(dst)

    archive = out / 'libShengSourceStorage.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', str(archive), *[str(o) for o in objects]], check=True)
    catalog_output = tree / 'build/sheng-ufs/libShengUfs.a'
    catalog_output.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(archive, catalog_output)

    report = dict(
        archive=str(archive),
        archive_sha256=build.sha(archive),
        sources=inputs,
        headers=header_report,
        target=target.TRIPLE,
        partition_target='unixnu',
        policy_bundle_sha256=build.sha(out / 'root-policies.bin'),
        trusted_key_sha256=hashlib.sha256(key).hexdigest(),
    )
    (out / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'PASS: {archive} (unixnu-only PD2227 UFS + RamBlock + VerifiedRoot)')


if __name__ == '__main__':
    main()
