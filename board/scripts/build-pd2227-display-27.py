#!/usr/bin/env python3
"""Build PD2227 (vivo X90 Pro+) M3a iPadOS 27 display, KeyStore, HID, buttons, and Synaptics TCM touch archive.

Binds GopFramebuffer (NativeLegacyDisplay + NativeGOPPresenter), AppleKeyStoreState, ShengHidInput,
SM8550 ButtonProbe (PMK8550 PON + PM8550 GPIO6), and PD2227 Synaptics TCM over GENI SPI6 into
build/native-legacy-display/libNativeLegacyDisplay.late.a without pulling in Xiaomi-only drivers.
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
import sys
import tomllib
from kernel_target import ARCH, IOS_VERSION, TRIPLE

_parser = argparse.ArgumentParser(add_help=False)
_parser.add_argument('--pagesize', default=os.environ.get('UNIXNU_PAGE_SIZE') or '16384')
_cli_args, _ = _parser.parse_known_args()
PAGE_SIZE = int(_cli_args.pagesize)
if PAGE_SIZE not in (4096, 16384):
    raise SystemExit(f'Unsupported --pagesize {PAGE_SIZE}')

BUILD = os.environ.get('UNIXNU_IPSW_BUILD') or '24A446'
MACOS = os.environ.get('UNIXNU_XNU_TARGET') == 'macosx'
if ARCH != 'arm64e' or IOS_VERSION.split('.')[0] != '27' or BUILD != '24A446' or MACOS:
    raise SystemExit('build-pd2227-display-27.py currently targets arm64e iPadOS 27 (24A446).')

ROOT = Path(__file__).resolve().parents[1]
KITS = ROOT / 'kits/pd2227'
if not KITS.is_dir():
    KITS = ROOT / 'package'
OUT = ROOT / 'build/native-legacy-display'
OUT.mkdir(parents=True, exist_ok=True)
sys.path.insert(0, str(ROOT / 'kits/XnuPrelink'))

def select_abi_json(prefix, build_id):
    """Select the ABI JSON matching the active OS profile's kernelcache_sha256 (iPadOS or iPhone iOS)."""
    script_dir = Path(__file__).resolve().parent
    wanted_sha = None
    profile_env = os.environ.get('UNIXNU_OS_PROFILE', '')
    if profile_env and Path(profile_env).is_file():
        wanted_sha = tomllib.loads(Path(profile_env).read_text()).get('kernel', {}).get('prelink', {}).get('kernelcache_sha256')
    if wanted_sha:
        for cand in sorted(script_dir.glob(f'{prefix}-{build_id}*.json')):
            if json.loads(cand.read_text()).get('kernelcache_sha256') == wanted_sha:
                print(f'Selected {cand.name} for kernelcache_sha256={wanted_sha[:12]}...')
                return cand
    return script_dir / f'{prefix}-{build_id}.json'


ABI_PATH = select_abi_json('legacy-display', BUILD)
HID_ABI_PATH = select_abi_json('hid-device', BUILD)
abi = json.loads(ABI_PATH.read_text())
BASE = abi.get('base_slots', 168)
slide = int(abi['collection_slide'], 16)
slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
D, R = abi['display'], abi['request']


def run(cmd, **kw):
    return subprocess.check_output([str(x) for x in cmd], timeout=300, **kw)


def require(v, why):
    if not v:
        raise SystemExit(why)


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def discriminator(name):
    """clang ptrauth_string_discriminator: SipHash-2-4 with fixed key, modulo 0xffff, plus one."""
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask  # noqa: E731
    key = bytes([0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79, 0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4])
    k0, k1 = struct.unpack('<2Q', key)
    v = [0x736f6d6570736575 ^ k0, 0x646f72616e646f6d ^ k1, 0x6c7967656e657261 ^ k0, 0x7465646279746573 ^ k1]

    def rounds(n):
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask; v[1] = rotl(v[1], 13) ^ v[0]; v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask; v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask; v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask; v[1] = rotl(v[1], 17) ^ v[2]; v[2] = rotl(v[2], 32)

    data = name.encode()
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from('<Q', data, i)[0]
        v[3] ^= m; rounds(2); v[0] ^= m
    b = len(data) << 56 & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b; rounds(2); v[0] ^= b; v[2] ^= 0xff; rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xffff + 1


def macho(data):
    magic, cpu, _, _, count = struct.unpack_from('<5I', data)
    require(magic == 0xfeedfacf and cpu == 0x100000c, 'arm64 Mach-O object')
    commands, segments, offset = [], [], 32
    for _ in range(count):
        command, size = struct.unpack_from('<2I', data, offset)
        commands.append((command, offset, size))
        if command == 0x19:
            nsects = struct.unpack_from('<I', data, offset + 64)[0]
            sections = []
            for i in range(nsects):
                at = offset + 72 + 80 * i
                va, length, fileoff = struct.unpack_from('<QQI', data, at + 32)
                sections.append({'name': data[at:at + 16].rstrip(b'\0').decode(), 'va': va, 'size': length,
                                 'fileoff': fileoff, 'command_offset': at})
            segments.append({'sections': sections})
        offset += size
    return {'commands': commands, 'segments': segments}


def object_symbols(data):
    commands = macho(data)['commands']
    st = next(p for c, p, _ in commands if c == 2)
    sy, count, strings, _ = struct.unpack_from('<4I', data, st + 8)
    found = []
    for i in range(count):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', data, sy + i * 16)
        found.append((data[strings + ix:data.index(b'\0', strings + ix)].decode(), va, kind))
    return found


def object_vtable(data, found, name, count):
    va = next(v for n, v, _ in found if n == name)
    entries = {}
    for segment in macho(data)['segments']:
        for sec in segment['sections']:
            if sec['va'] <= va < sec['va'] + sec['size']:
                ro, rc = struct.unpack_from('<2I', data, sec['command_offset'] + 56)
                for i in range(rc):
                    offset, bits = struct.unpack_from('<2I', data, ro + i * 8)
                    if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                        entries[sec['va'] + offset] = (found[bits & 0xffffff][0],
                                                       struct.unpack_from('<Q', data, sec['fileoff'] + offset)[0])
    return [entries.get(va + 16 + i * 8) for i in range(count)]


# 1. Generate OriginalLegacyFramebufferABI.h and compile NativeLegacyDisplay
PROTOTYPES = {
    'isMainDisplay': 'bool isMainDisplay()', 'getDotPitch': 'IOReturn getDotPitch(uint32_t *)',
    'supportedFrameInfo': 'IOReturn supportedFrameInfo(uint32_t,uint32_t *,char *,uint32_t *)=0',
    'getDisplayDimensions': 'void getDisplayDimensions(uint32_t *,uint32_t *)', 'startHardware': 'bool startHardware()',
    'kickSwapQueue': 'void kickSwapQueue()', 'completeCurrentSwap': 'void completeCurrentSwap()',
    'validateSwap': 'bool validateSwap(const OriginalLegacySwapRequest *)',
    'getRefreshAttributes': 'bool getRefreshAttributes(uint64_t *,bool)',
    'collectCompletionReports': 'IOReturn collectCompletionReports(uint32_t,void *,uint32_t *,uint32_t)=0',
    'applyStateRequest': 'int applyStateRequest(OriginalLegacyStateRequest *,bool)',
    'cancelSwapsAfterTimeout': 'bool cancelSwapsAfterTimeout()',
    'create_default_fb_surface': 'void create_default_fb_surface()',
    'protectionBits': 'uint64_t protectionBits()',
}
PROTOTYPES = abi.get('prototypes', PROTOTYPES)
by_slot = {slot: name for name, slot in abi['methods'].items()}
PURE_TARGET = int(abi['pure_target'], 16) if 'pure_target' in abi else slots[214][0]
pure = {i for i, (t, _) in enumerate(slots) if t == PURE_TARGET}
renames = []
for base, (name, suffix) in abi['names'].items():
    mangled = f'_ZN25IOMobileFramebufferLegacy{len(name)}{name}{suffix}'
    slot = abi['methods'].get(base) or int(base[len('opaque'):])
    require(discriminator(mangled) == slots[slot][1], f'Reviewed name {name} matches diversity of slot {slot}')
    renames.append(f'#define {base} {name}\n')
leaves = ' '.join(f'LEAF({i})' for i in abi['leaves'])
PROTECTION_DEFINE = '#define NATIVE_LEGACY_PROTECTION_BITS 1\n' if 'protectionBits' in abi['methods'] else ''

header = f'''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Generated by build-pd2227-display-27.py from {ABI_PATH.name}.
#pragma once
#include <IOKit/IOService.h>
#include <libkern/libkern.h>
extern "C" OSObject *native_legacy_default_surface_create(OSObject *,uint32_t,uint32_t);
struct OriginalLegacySwapRequest;
struct OriginalLegacyStateRequest {{uint32_t skipRequested,requested,skipPowered,powered;uint8_t changed;uint8_t pad[11];}};
static constexpr unsigned kLegacyVsyncClients={D['vsync_clients']};
static constexpr unsigned kRequestRect0={R['rect0']},kRequestRect1={R['rect1']},kRequestMasks={R['masks']},kRequestOptions={R['options']},kRequestDims={R['dims']},kRequestSurfaces={R['surfaces']},kRequestNext={R['next']};
#define NATIVE_LEGACY_LEAVES(LEAF) {leaves}
#define NATIVE_LEGACY_DEFAULT_SURFACE 1
#define NATIVE_LEGACY_CANCEL_SWAPS 1
{PROTECTION_DEFINE}static constexpr unsigned kLegacyDefaultSurface={D['default_surface']};
{''.join(renames)}class IOMobileFramebufferLegacy : public IOService {{
 OSDeclareAbstractStructors(IOMobileFramebufferLegacy)
 unsigned char originalPrivate[{abi['instance_size']}-sizeof(IOService)];
public:
 bool installDefaultSurface(uint32_t width,uint32_t height) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  OSObject *root=nullptr,*surface=nullptr;
  memcpy(&surface,self+kLegacyDefaultSurface,sizeof(surface));
  if(surface)return true;
  memcpy(&root,self+{D['surface_root']},sizeof(root));
  if(!root)return false;
  surface=native_legacy_default_surface_create(root,width,height);
  if(!surface)return false;
  memcpy(self+kLegacyDefaultSurface,&surface,sizeof(surface));
  return true;
 }}
 void installBootDimensions(uint32_t width,uint32_t height) {{
  memcpy(reinterpret_cast<unsigned char *>(this)+{D['width']},&width,4);memcpy(reinterpret_cast<unsigned char *>(this)+{D['height']},&height,4);
 }}
 const OriginalLegacySwapRequest *pendingSwapRequest() const {{
  const OriginalLegacySwapRequest *request=nullptr;
  memcpy(&request,reinterpret_cast<const unsigned char *>(this)+{D['head']},sizeof(request));return request;
 }}
 const OriginalLegacySwapRequest *queuedAfter(const OriginalLegacySwapRequest *request) const {{
  if(!request)return nullptr;
  const OriginalLegacySwapRequest *next=nullptr;
  memcpy(&next,reinterpret_cast<const unsigned char *>(request)+kRequestNext,sizeof(next));return next;
 }}
 bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *request) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  auto bytes=reinterpret_cast<const unsigned char *>(request);
  const void *current=nullptr,*head=nullptr,*tail=nullptr,*next=nullptr,*previous=nullptr;
  memcpy(&current,self+{D['current']},8);memcpy(&head,self+{D['head']},8);memcpy(&tail,self+{D['tail']},8);
  if(!request || current || head!=request)return false;
  memcpy(&next,bytes+{R['next']},8);memcpy(&previous,bytes+{R['prev']},8);
  if(previous!=self+{D['head']})return false;
  if(next) {{
   const void *link=self+{D['head']};
   memcpy(const_cast<unsigned char *>(reinterpret_cast<const unsigned char *>(next))+{R['prev']},&link,8);
  }} else if(tail!=bytes+{R['next']})return false;
  memcpy(self+{D['current']},&request,8);
  if(next) {{memcpy(self+{D['head']},&next,8);}}
  else {{const void *empty=nullptr,*emptyTail=self+{D['head']};memcpy(self+{D['head']},&empty,8);memcpy(self+{D['tail']},&emptyTail,8);}}
  return true;
 }}
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 void systemWillShutdown(IOOptionBits) override;
 IOService *probe(IOService *,SInt32 *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn newUserClient(task_t,void *,UInt32,IOUserClient **) override;
 IOReturn setPowerState(unsigned long,IOService *) override;
'''
for i in range(BASE, len(slots)):
    if i in by_slot:
        header += f' virtual {PROTOTYPES[by_slot[i]]};\n'
    elif i in pure:
        header += f' virtual __attribute__((noreturn)) void opaque{i}()=0;\n'
    else:
        header += f' virtual __attribute__((deprecated("Unclassified ABI: never call from source"))) void opaque{i}();\n'
header += f'}};\nstatic_assert(sizeof(IOMobileFramebufferLegacy)=={abi["instance_size"]},"Actual original instance extent");\n'
(OUT / 'OriginalLegacyFramebufferABI.h').write_text(header)
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeLegacyDisplay'], text=True), end='')

obj = OUT / 'NativeLegacyDisplay.o'
raw = obj.read_bytes()
symbols = object_symbols(raw)
compiled = object_vtable(raw, symbols, '__ZTV19NativeLegacyDisplay', len(slots))
require(all(compiled), f'Exact owned {len(slots)}-entry vtable')
for i, (name, word) in enumerate(compiled):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
            f'Slot {i} ({name}) diversity mismatch')

legacy_family = range(*(int(x, 16) for x in abi['family_text'])) if 'family_text' in abi else range(0xfffffe000a27c000, 0xfffffe000a29a000)
bindings = {name: int(va, 16) + slide for name, va in abi['bindings'].items()}
owned, native = [], []
for i, (name, _) in enumerate(compiled):
    if name.startswith(('__ZN19NativeLegacyDisplay', '__ZNK19NativeLegacyDisplay')):
        owned.append(i)
    elif '25IOMobileFramebufferLegacy' in name:
        require(i not in pure, f'Unresolved abstract slot {i}')
        bindings[name] = slots[i][0] + slide
    else:
        require(i < BASE and slots[i][0] not in legacy_family, f'Slot {i} ({name}) inherited')
        native.append(i)
require(pure <= set(owned), 'Every abstract slot implemented')
undefined = {n for n, _, k in symbols if k == 1 and 'IOMobileFramebufferLegacy' in n}
require(undefined <= set(bindings), 'Unbound original imports: ' + ', '.join(sorted(undefined - set(bindings))))

DATA = {'__ZN25IOMobileFramebufferLegacy10gMetaClassE', '__ZTV25IOMobileFramebufferLegacy'}
text, addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(bindings.items()):
    if name in DATA:
        addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(OUT / 'original-bindings.S').write_text(text)
(OUT / 'original-addresses.S').write_text(addresses)
sdk = run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / 'original-bindings.S', '-o', OUT / 'original-bindings.o'])
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / 'original-addresses.S', '-o', OUT / 'original-addresses.o'])
llvm = Path(run(['brew', '--prefix', 'llvm'], text=True).strip()) / 'bin'
late = OUT / 'NativeLegacyDisplay.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeLegacyDisplay.cpp', obj, late])

# 2. Kernel C/C++ compile helpers
r = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))


def compile_cpp(src, dst, extra=()):
    cmd, args, i = [], r['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == r['file']:
            cmd.append(str(src))
        elif value == '-o':
            cmd += ['-o', str(dst)]
            i += 1
        elif value in ('-MF', '-MT', '-MJ'):
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Os', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier',
            '-Wno-c99-designator', '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
            '-I', str(ROOT / '.cache/xnu-work/osfmk'), '-I', str(KITS), *extra]
    run(cmd, cwd=r['directory'])


def compile_c(src, dst, recipe='osfmk/DEVELOPMENT/startup.o.json', extra=()):
    rc = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837' / recipe).read_text().strip().rstrip(','))
    cmd, args, i = [], rc['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == rc['file']:
            cmd.append(str(src))
        elif value in ('-o', '-MF', '-MT', '-MJ'):
            if value == '-o':
                cmd += ['-o', str(dst)]
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Os', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-mgeneral-regs-only',
            '-I', str(ROOT / '.cache/xnu-work/osfmk'), '-I', str(KITS), *extra]
    run(cmd, cwd=rc['directory'])


# 3. Display probe, support glue, KeyStore, and GOP presenter
compile_cpp(KITS / 'LegacyDisplayProbe.cpp', OUT / 'LegacyDisplayProbe.o')
support = OUT / 'LegacyDisplaySupport27.cpp'
support.write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <sys/types.h>
extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);
extern "C" OSObject *native_legacy_surface_create(OSObject *,void *,OSDictionary *);
extern "C" IOReturn native_legacy_surface_allocate(OSObject *);
extern "C" uint64_t native_legacy_surface_width(OSObject *),native_legacy_surface_height(OSObject *);
extern "C" uint64_t native_legacy_surface_stride(OSObject *);
extern "C" uint32_t native_legacy_surface_format(OSObject *),native_legacy_surface_planes(OSObject *);
extern "C" OSObject *native_legacy_default_surface_create(OSObject *root,uint32_t width,uint32_t height) {
    if(!root || !width || !height || width>16384 || height>16384)return nullptr;
    const uint64_t stride=(uint64_t(width)*4+127)&~uint64_t(127);
    const uint64_t bytes=(stride*height+16383)&~uint64_t(16383);
    OSDictionary *properties=OSDictionary::withCapacity(6);
    if(!properties)return nullptr;
    const char *keys[]={"IOSurfaceWidth","IOSurfaceHeight","IOSurfaceBytesPerRow",
                        "IOSurfaceBytesPerElement","IOSurfacePixelFormat","IOSurfaceAllocSize"};
    const uint64_t values[]={width,height,stride,4,0x42475241,bytes};
    bool valid=true;
    for(unsigned i=0;i<6 && valid;++i) {
        OSNumber *number=OSNumber::withNumber(values[i],64);
        valid=number && properties->setObject(keys[i],number);
        if(number)number->release();
    }
    OSObject *surface=valid?native_legacy_surface_create(root,nullptr,properties):nullptr;
    properties->release();
    if(!surface){printf("pd2227-fb: default surface factory failed\\n");return nullptr;}
    IOReturn status=native_legacy_surface_allocate(surface);
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
    valid=status==kIOReturnSuccess && memory && memory->getLength()>=bytes &&
          native_legacy_surface_width(surface)==width && native_legacy_surface_height(surface)==height &&
          native_legacy_surface_stride(surface)==stride && native_legacy_surface_format(surface)==0x42475241 &&
          native_legacy_surface_planes(surface)==0;
    printf("pd2227-fb: default surface %p status 0x%x valid %u %ux%u stride %llu bytes %llu\\n",
           surface,status,valid,width,height,stride,bytes);
    if(!valid){surface->release();return nullptr;}
    return surface;
}
extern "C" uint64_t native_legacy_surface_allocation(OSObject *surface) {
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);return memory?memory->getLength():0;
}
extern "C" {char boot_progress_ext[8][48]; char boot_progress_ext_wide[2][112];}
extern "C" int boot_progress_prepare_scanout(void) {return 1;}
extern "C" void boot_progress_cancel_scanout(void) {}
extern "C" void boot_progress_stage(const char *) {}
extern "C" int boot_progress_pulse_anchor(uintptr_t,uint64_t,unsigned,unsigned,unsigned) {return 0;}
// Weak hidden stubs for optional board probes not yet enabled in M3b (overridden when strong definitions link in;
// keeps LC_DYLD_CHAINED_FIXUPS imports == 0 on arm64e static kernel links).
extern "C" {
__attribute__((weak, visibility("hidden"))) void sheng_cpufreq_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_thermal_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_thermal_level_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_board_clock_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_video_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_camera_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_wifi_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_bluetooth_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_usb_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_adsp_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_battery_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_audio_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_backlight_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_backlight_display(bool) {}
__attribute__((weak, visibility("hidden"))) void sheng_keyboard_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_sleep_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_fingerprint_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_dpu9_backend_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_dpu_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_display_standby_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_dp_probe(void) {}
__attribute__((weak, visibility("hidden"))) void sheng_external_display_static_init(void) __asm__("__GLOBAL__sub_I_ShengExternalDisplay.cpp");
__attribute__((weak, visibility("hidden"))) void sheng_external_display_static_init(void) {}
__attribute__((weak, visibility("hidden"))) void *sheng_external_display_allocate(void) {return nullptr;}
__attribute__((weak, visibility("hidden"))) int boot_kthread_report_nth(const char *, unsigned, char *, unsigned, char *, unsigned) {return -1;}
__attribute__((weak, visibility("hidden"))) void *native_hid_power_key_allocate(void) {return nullptr;}
__attribute__((weak, visibility("hidden"))) volatile uint32_t native_keyboard_lid_closed = 0;
__attribute__((weak, visibility("hidden"))) volatile int32_t native_keyboard_hid_stats[6] = {0};
__attribute__((weak, visibility("hidden"))) volatile uint32_t native_thermal_info[9] = {0};
__attribute__((weak, visibility("hidden"))) volatile int32_t native_thermal_now[8] = {0};
__attribute__((weak, visibility("hidden"))) volatile uint32_t sheng_bright_save = 0;
__attribute__((weak, visibility("hidden"))) volatile uint32_t sheng_power_mode = 0;
__attribute__((weak, visibility("hidden"))) volatile uint32_t sheng_pm_settings_mask = 0;
__attribute__((weak, visibility("hidden"))) volatile uint32_t sheng_charge_limit_pct = 0;
__attribute__((weak, visibility("hidden"))) volatile uint32_t sheng_kb_backlight_level = 0;
__attribute__((weak, visibility("hidden"))) volatile uint32_t sheng_led_mode = 0;
__attribute__((weak, visibility("hidden"))) volatile int32_t sheng_power_policy_stats[4] = {0};
__attribute__((weak, visibility("hidden"))) int boot_latency_enabled(void) {return 0;}
__attribute__((weak, visibility("hidden"))) void boot_latency_record(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {}
__attribute__((weak, visibility("hidden"))) uint32_t ml_outside_memory_pages = 0;
__attribute__((weak, visibility("hidden"))) volatile uint32_t sheng_thermal_pressure_level = 0;
__attribute__((weak, visibility("hidden"))) bool sheng_thermal_boost_snapshot(void *) {return false;}
__attribute__((weak, visibility("hidden"))) void sheng_sched_note_gpu_client_thread(void) {}
__attribute__((weak, visibility("hidden"))) int boot_log_export_put(uint32_t, uint32_t, uint32_t, const void *, uint32_t) {return 0;}
// Weak hidden stubs for optional DPU/GPU weak_import hooks
__attribute__((weak, visibility("hidden"))) int sheng_dpu_vblank_register(void (*)(void *), void *) {return -1;}
__attribute__((weak, visibility("hidden"))) void sheng_dpu_vblank_arm(bool) {}
__attribute__((weak, visibility("hidden"))) uint64_t sheng_dpu_vblank_last_abs(void) {return 0;}
__attribute__((weak, visibility("hidden"))) bool native_adreno_both_rings_fences(uint32_t *, uint32_t *, uint32_t *, uint32_t *) {return false;}
__attribute__((weak, visibility("hidden"))) bool native_adreno_fences(uint32_t *, uint32_t *) {return false;}
__attribute__((weak, visibility("hidden"))) bool native_adreno_fences_detail(uint32_t *, uint32_t *, uint32_t *) {return false;}
__attribute__((weak, visibility("hidden"))) bool native_adreno_surface_fence(uint64_t, uint64_t, uint64_t, void *) {return false;}
__attribute__((weak, visibility("hidden"))) void native_adreno_register_display_wake(void (*)(void *), void *) {}
__attribute__((weak, visibility("hidden"))) void native_adreno_arm_display_watch(uint32_t, uint32_t, uint32_t, bool) {}
__attribute__((weak, visibility("hidden"))) void native_adreno_disarm_display_watch(void) {}
__attribute__((weak, visibility("hidden"))) bool native_adreno_ring_done_lockfree(uint32_t[2], uint32_t *) {return false;}
__attribute__((weak, visibility("hidden"))) void native_adreno_scanout_released(void) {}
__attribute__((weak, visibility("hidden"))) bool native_dpu_ubwc_ready(void) {return false;}
__attribute__((weak, visibility("hidden"))) void native_dpu_set_scanout_slot(unsigned, uint64_t) {}
__attribute__((weak, visibility("hidden"))) bool native_dpu_retain_ubwc_companion(uint64_t, void **, uint32_t *, uint32_t *, uint32_t *, uint32_t *) {return false;}
__attribute__((weak, visibility("hidden"))) bool native_dpu_ubwc_companion_matches(uint64_t, const void *, bool) {return false;}
__attribute__((weak, visibility("hidden"))) void sheng_display_standby_notify(bool) {}
__attribute__((weak, visibility("hidden"))) void sheng_display_standby_wait_awake(void) {}
__attribute__((weak, visibility("hidden"))) uint32_t native_ufs_dpu_map(unsigned, const uint64_t *, unsigned) {return 0;}
__attribute__((weak, visibility("hidden"))) volatile uint32_t native_ufs_dpu_state = 0;
__attribute__((weak, visibility("hidden"))) int native_gpu_trace_enabled(void) {return 0;}
__attribute__((weak, visibility("hidden"))) void native_gpu_trace_record(uint32_t, uint32_t, const uint64_t *, uint32_t) {}
__attribute__((weak, visibility("hidden"))) volatile dev_t native_owner_data_device = 0;
__attribute__((weak, visibility("hidden"))) volatile int native_owner_data_stage = 0;
__attribute__((weak, visibility("hidden"))) volatile int native_owner_data_status = 0;
__attribute__((weak, visibility("hidden"))) int native_dpu_register_backend(const void *) {return -1;}
__attribute__((weak, visibility("hidden"))) void native_dpu_unregister_backend(const void *) {}
__attribute__((weak, visibility("hidden"))) const void *native_dpu_active_backend(void) {return nullptr;}
__attribute__((weak, visibility("hidden"))) bool native_dpu_scanout_busy(uint64_t) {return false;}
__attribute__((weak, visibility("hidden"))) void native_dpu_scanout_released(void) {}
}
''')
compile_cpp(support, OUT / 'LegacyDisplaySupport27.o')
compile_c(KITS / 'LegacyDisplaySupport27.c', OUT / 'LegacyDisplaySupport27C.o')

compile_cpp(KITS / 'KeyStoreProbe.cpp', OUT / 'KeyStoreProbe.o', ('-I', str(ROOT / 'drivers/AppleKeyStoreState')))
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeKeyStoreEvents'], text=True), end='')
keyevents_late = ROOT / 'build/apple-key-store-state/NativeKeyStoreEvents.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
     '--globalize-symbol=__GLOBAL__sub_I_NativeKeyStoreEvents.cpp',
     ROOT / 'build/apple-key-store-state/NativeKeyStoreEvents.o', keyevents_late])

print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeGOPPresenter'], text=True), end='')
gop_late = ROOT / 'build/native-gop-presenter/NativeGOPPresenter.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
     '--globalize-symbol=__GLOBAL__sub_I_NativeGOPPresenter.cpp',
     ROOT / 'build/native-gop-presenter/NativeGOPPresenter.o', gop_late])

# 4. ShengHidInput (compiled directly against refer/IOHIDFamily headers) + PD2227 Synaptics TCM Touch + Buttons
hid_inc = OUT / 'hid-headers/include'
hid_src = ROOT / 'refer/IOHIDFamily'
for src_dir, rel in ((hid_src / 'IOHIDFamily', 'IOKit/hid'), (hid_src / 'IOHIDSystem/IOKit/hidsystem', 'IOKit/hidsystem')):
    dst_dir = hid_inc / rel
    dst_dir.mkdir(parents=True, exist_ok=True)
    for hdr in sorted(src_dir.glob('*.h')):
        shutil.copyfile(hdr, dst_dir / hdr.name)

macosx_sdk = Path(run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip())
shutil.copyfile(macosx_sdk / 'usr/include/TargetConditionals.h', hid_inc / 'TargetConditionals.h')
sdk_kernel = macosx_sdk / 'System/Library/Frameworks/Kernel.framework/Versions/A/Headers'

hid_obj = OUT / 'NativeHidInput.o'
compile_cpp(ROOT / 'drivers/ShengHidInput/NativeHidInput.cpp', hid_obj,
            ('-DNATIVE_HID_SOURCE_API=1', '-I', str(hid_inc), '-idirafter', str(sdk_kernel)))

hid_abi = json.loads(HID_ABI_PATH.read_text())
hid_slots = [(int(t, 16), int(d, 16)) for t, d in hid_abi['slots']]
hid_pure = {i for i, (t, _) in enumerate(hid_slots) if t == PURE_TARGET}
hid_bindings = {n: int(v, 16) + slide for n, v in hid_abi['bindings'].items()}
by_diversity = {}
for i, (_, d) in enumerate(hid_slots):
    by_diversity.setdefault(d, []).append(i)

hid_raw = hid_obj.read_bytes()
hid_found = object_symbols(hid_raw)
vtables = [n for n, _, k in hid_found if n.startswith('__ZTV') and k != 1 and '9MetaClassE' not in n]
slot_of = {}
for vt_name in vtables:
    for i, entry in enumerate(object_vtable(hid_raw, hid_found, vt_name, len(hid_slots))):
        if entry and '11IOHIDDevice' in entry[0]:
            require(slot_of.setdefault(entry[0], i) == i, f'{entry[0]}: one slot')
for name in sorted({n for n, _, k in hid_found if k == 1 and '11IOHIDDevice' in n} - set(hid_bindings)):
    if name in slot_of:
        slot = slot_of[name]
    else:
        matches = by_diversity.get(discriminator(name[1:]), [])
        require(len(matches) == 1, f'{name}: unique IOHIDDevice slot')
        slot = matches[0]
    require(slot not in hid_pure, f'{name}: abstract slot')
    hid_bindings[name] = hid_slots[slot][0] + slide
for vt_name in vtables:
    entries = object_vtable(hid_raw, hid_found, vt_name, len(hid_slots))
    require(all(entries), f'{vt_name}: complete vtable')
    for i, (name, word) in enumerate(entries):
        require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == hid_slots[i][1],
                f'{vt_name} slot {i} ({name}) diversity mismatch')

HID_DATA = {'__ZN11IOHIDDevice10gMetaClassE', '__ZTV11IOHIDDevice'}
hid_text, hid_addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(hid_bindings.items()):
    if name in HID_DATA:
        hid_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        hid_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        hid_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(OUT / 'hid-bindings.S').write_text(hid_text)
(OUT / 'hid-addresses.S').write_text(hid_addresses)
for stem in ('hid-bindings', 'hid-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / (stem + '.S'), '-o', OUT / (stem + '.o')])
hid_late = OUT / 'NativeHidInput.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
     '--globalize-symbol=__GLOBAL__sub_I_NativeHidInput.cpp', hid_obj, hid_late])

compile_cpp(KITS / 'HidInputProbe.cpp', OUT / 'HidInputProbe.o')
compile_cpp(KITS / 'ButtonProbe.cpp', OUT / 'ButtonProbe.o')
compile_c(ROOT / 'drivers/QcomGeniSpi/GeniSpi.c', OUT / 'GeniSpi.o',
          extra=('-I', str(ROOT / 'drivers/QcomGeniSpi')))
compile_c(KITS / 'SynaTcmProtocol.c', OUT / 'SynaTcmProtocol.o')
compile_cpp(KITS / 'Pd2227TouchProbe.cpp', OUT / 'Pd2227TouchProbe.o',
            ('-I', str(ROOT / 'drivers/QcomGeniSpi'),))
compile_c(ROOT / 'kits/Sm8550Platform/Sm8550Gcc.c', OUT / 'Sm8550Gcc.o',
          extra=('-I', str(ROOT / 'kits/Sm8550Platform'), '-I', str(ROOT / '.cache/xnu-work/iokit')))
compile_cpp(KITS / 'GpuMemoryPool.cpp', OUT / 'GpuMemoryPool.o')
compile_c(KITS / 'ShengScm.c', OUT / 'ShengScm.o')
compile_cpp(KITS / 'GpuPowerProbe.cpp', OUT / 'GpuPowerProbe.o',
            tuple(x for d in ('drivers/Adreno740', 'kits/ArmSmmu4K', 'kits/AdrenoFirmware',
                              'kits/AdrenoPM4', 'kits/Sm8550Platform') for x in ('-I', str(ROOT / d))))

archive = OUT / 'libNativeLegacyDisplay.late.a'
archive.unlink(missing_ok=True)
objects = [
    late, OUT / 'original-bindings.o', OUT / 'original-addresses.o',
    OUT / 'LegacyDisplayProbe.o', OUT / 'LegacyDisplaySupport27.o', OUT / 'LegacyDisplaySupport27C.o',
    gop_late,
    OUT / 'KeyStoreProbe.o', keyevents_late,
    hid_late, OUT / 'hid-bindings.o', OUT / 'hid-addresses.o', OUT / 'HidInputProbe.o',
    OUT / 'ButtonProbe.o', OUT / 'GeniSpi.o', OUT / 'SynaTcmProtocol.o', OUT / 'Pd2227TouchProbe.o',
    OUT / 'Sm8550Gcc.o',
    OUT / 'GpuMemoryPool.o', OUT / 'ShengScm.o', OUT / 'GpuPowerProbe.o',
]
run(['xcrun', 'ar', 'rcs', archive, *objects])


def source_name(path):
    try:
        return str(path.relative_to(ROOT))
    except ValueError:
        return str(path)


report_sources = [
    ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp',
    ROOT / 'drivers/GopFramebuffer/NativeGOPPresenter.cpp',
    ROOT / 'drivers/AppleKeyStoreState/NativeKeyStoreEvents.cpp',
    ROOT / 'drivers/ShengHidInput/NativeHidInput.cpp',
    ROOT / 'drivers/QcomGeniSpi/GeniSpi.c',
    ROOT / 'kits/Sm8550Platform/Sm8550Gcc.c',
    KITS / 'LegacyDisplayProbe.cpp',
    KITS / 'LegacyDisplaySupport27.c',
    KITS / 'KeyStoreProbe.cpp',
    KITS / 'HidInputProbe.cpp',
    KITS / 'ButtonProbe.cpp',
    KITS / 'Pd2227TouchBoard.h',
    KITS / 'SynaTcmProtocol.h',
    KITS / 'SynaTcmProtocol.c',
    KITS / 'Pd2227TouchProbe.cpp',
    KITS / 'GpuMemoryPool.cpp',
    KITS / 'ShengScm.c',
    KITS / 'GpuPowerProbe.cpp',
    ROOT / 'scripts' / ABI_PATH.name,
    ROOT / 'scripts' / HID_ABI_PATH.name,
]
(OUT / 'build-report.json').write_text(json.dumps(dict(
    page_size=PAGE_SIZE,
    source_sha256={source_name(p): sha(p) for p in report_sources},
    generated_abi_sha256=sha(OUT / 'OriginalLegacyFramebufferABI.h'),
    kernelcache_sha256=abi['kernelcache_sha256'],
    compiled_object_sha256=sha(obj),
    archive_sha256=sha(archive),
    bindings={n: hex(v) for n, v in bindings.items()},
    virtual_entries=len(slots),
    owned_entries=owned,
    inherited_native_entries=native,
    original_bindings='fixed-collection-addresses',
    original_instructions_modified=False,
), indent=2) + '\n')
print(f'PASS: Built PD2227 M3b display+keystore+hid+buttons+synaptics-touch+adreno740-probe archive ({len(objects)} objects)')
