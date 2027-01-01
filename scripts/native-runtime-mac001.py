"""Repack the desktop addon and generate trust from the final signed executables."""
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
core = root / 'core/UniXNU'
scripts = core / 'scripts'
runtime = core / 'out/liuqin/macos-27.3-26C5035r/liuqin_macos27/runtime'
import plistlib
wifi = sys.argv[1:] == ['--wireless']
with_bt = wifi or sys.argv[1:] == ['--bluetooth']
if sys.argv[1:] and not with_bt:
    raise SystemExit('usage: native-runtime-mac001.py [--bluetooth|--wireless]')
out = root / 'migration/build' / ('runtime-wifi' if wifi else 'runtime-bt' if with_bt else 'runtime')
out.mkdir(parents=True, exist_ok=True)
plugin = root / 'migration/build/native-metal-plugin-macos27'
request = json.loads((runtime / 'request.json').read_text())
if request['build'] != '26C5035r' or len(request['trust_modules']) != 3:
    raise ValueError('unexpected IPSW trust inputs')
addon = runpy.run_path(str(scripts / 'addon-add-dir.py'))
tools = runpy.run_path(str(scripts / 'build-boot-runtime.py'))
script = tools['script']
prefix = 'GPUBundles/NativeAdrenoMetal.bundle/'
with tempfile.TemporaryDirectory(dir=out) as tmp:
    work = Path(tmp)
    original = addon['read'](runtime / 'desktop-addon.bin')
    if not any(name.startswith(prefix) for name, _, _ in original):
        raise ValueError('missing original desktop GPU bundle')
    script(root / 'migration/scripts/make-gpu-addon.py', '--publish', '--no-daemon',
           '--allow-no-shader-cache', '--prefix', 'GPUBundles',
           work / 'plugin.bin', env=dict(os.environ, ADRENO_PLUGIN_DIR=str(plugin)))
    replacement = addon['read'](work / 'plugin.bin')
    names = {name for name, _, _ in replacement}
    if prefix + 'Contents/MacOS/NativeAdrenoMetal' not in names:
        raise ValueError('missing native plugin executable')
    legacy = (prefix, 'Applications/Shader Cache.app/', 'Library/LaunchDaemons/org.unixnu.shader-cache.install.plist',
              'GPUBundles/NativeAdrenoMetal.primelist')
    files = [item for item in original if not item[0].startswith(legacy) and item[0] not in names]
    candidate = work / 'desktop-addon.bin'
    addon['write'](candidate, files + replacement)
    if with_bt:
        bt = work / 'bluetooth'
        os_work = work / 'os'
        os_work.mkdir()
        component, = (core / 'out/feeds').glob('QcaBluetooth-*')
        with tools['os_mount'](request['os_image'], os_work) as mount:
            script(root / 'device/scripts/build-bluetooth-userspace.py', bt, 'macos27',
                   '--os-root', mount, '--component', component, '--firmware-source', out.parent / 'qca-cache')
        report = json.loads((bt / 'report.json').read_text())
        dirs = report['directories']
        if dirs != {'sbin':'userland/bin', 'lib':'userland/lib', 'firmware/qca':'firmware/qca'}:
            raise ValueError('unexpected Bluetooth layout')
        combined = work / 'combined.bin'
        script('addon-add-dir.py', candidate, combined, *(v for k,p in dirs.items() for v in (k,bt/p)))
        paths = [n for n,_,_ in addon['read'](combined)]
        required = {'sbin/bluetoothd','sbin/BlueTool','lib/QcaBTType0.dylib','sbin/QcaBluetooth.runtime',
                    'firmware/qca/hpbtfw21.tlv','firmware/qca/hpnv21.bin','firmware/qca/hpnv21g.bin'}
        if not required.issubset(paths) or len(paths) != len(set(paths)):
            raise ValueError(f'incomplete or duplicate Bluetooth addon: {required.difference(paths)}')
        combined.replace(candidate)
    if wifi:
        entries = addon['read'](candidate)
        label = 'org.unixnu.wifi.supplicant'
        job = dict(Label=label, RunAtLoad=True, KeepAlive=True, ThrottleInterval=15,
                   ProgramArguments=['/private/var/ngpu/bin/unixnu-wpa_supplicant','-Dsheng','-ien0',
                                     '-c/private/var/ngpu/etc/wifi/wpa_supplicant.conf',
                                     '-dd','-f/private/var/ngpu/wpa.log'])
        entries.extend([('Library/LaunchDaemons/'+label+'.plist',0o644,plistlib.dumps(job)),
                        ('etc/wifi/wpa_supplicant.conf',0o600,b'ctrl_interface=/private/var/ngpu\nap_scan=1\n')])
        for name in ('unixnu-wpa_supplicant','wpa_cli'):
            entries.append(('bin/'+name,0o755,(out.parent/'mac001-wcn/bin'/name).read_bytes()))
        firmware = {
            'amss.bin': 'vendor-qca6490/amss.bin',
            'amss20.bin': 'vendor-qca6490/amss20.bin',
            'board-2.bin': 'board-2.bin',
            'm3.bin': 'vendor-qca6490/m3.bin',
            'regdb.bin': 'vendor-qca6490/regdb.bin',
            'bdwlan.elf': 'vendor-qca6490/bdwlan.elf',
            'bdwlang.elf': 'vendor-qca6490/bd_m81gf.elf',
        }
        for name, source in firmware.items():
            data = (out.parent/source).read_bytes()
            if len(data)<4096 or data.startswith(b'<'):
                raise ValueError('invalid firmware: '+name)
            entries.append(('firmware/ath11k/WCN6855/hw2.0/'+name,0o644,data))
        if len({e[0] for e in entries}) != len(entries):
            raise ValueError('duplicate wireless entry')
        addon['write'](candidate, entries)
    vpu = root / 'device/.cache/firmware/vpu20_4v.mbn'
    if vpu.is_file():
        checker = work / 'check-vpu'
        package = root / 'device/package'
        subprocess.run(['xcrun', 'clang', '-Wall', '-Werror', '-I', package,
                        root / 'scripts/check-vpu-mac001.c', package / 'QcomMdt.c',
                        '-o', checker], check=True)
        subprocess.run([checker, vpu], check=True)
        name = 'firmware/qcom/sm8475/liuqin/vpu20_4v.mbn'
        entries = [e for e in addon['read'](candidate) if e[0] != name]
        for arch, binary in [('arm64', 'vpu-check-mac001'), ('arm64e', 'vpu-check-e-mac001')]:
            client = work / binary
            subprocess.run(['xcrun', '--sdk', 'macosx', 'clang', '-target', arch+'-apple-macos27.0',
                            '-O2', root / 'scripts/vpu-check-mac001.c', '-framework', 'IOKit',
                            '-framework', 'CoreFoundation', '-framework', 'VideoToolbox',
                            '-framework', 'CoreMedia', '-framework', 'CoreVideo', '-o', client], check=True)
            subprocess.run(['codesign', '-f', '-s', '-', '--pagesize', '16384', client], check=True)
            entries = [e for e in entries if e[0] != 'bin/'+binary]
            entries.append(('bin/'+binary, 0o755, client.read_bytes()))
        def movie_build(dest,*flags):
            subprocess.run(['xcrun','--sdk','macosx','clang','-O2','-fobjc-arc','-Wno-deprecated-declarations',
                            *flags,root/'scripts/movie-mac001.m','-framework','AVFoundation','-framework','Foundation',
                            '-framework','AppKit','-framework','QuartzCore',
                            '-framework','CoreMedia','-framework','CoreVideo','-framework','VideoToolbox','-o',dest],check=True)
        for suffix,variant,sps,pps in [
            ('','SD','2764000dac5230507ec05a8101011856bdef8080','28fe098b'),
            ('-720p','HD','2764001fac523014016ec05a8101011856bdef8080','28fe09cb'),
            ('-1080p','FHD','27640029ac52301e0089f97016a040404615af7be020','28fe09cb'),
            ('-4k','UHD','27640033ac52300f0010fb016a040404615af7be02','28fe09cb'),
        ]:
            movie=work/f'motion{suffix}-mac001.mp4'
            player=work/f'movie{suffix}-mac001'
            flag=f'-DMOVIE_{variant}'
            movie_build(work/'make-movie','-DMAKE_MOVIE',flag)
            config=subprocess.check_output([work/'make-movie',movie],text=True).splitlines()
            if config!=[sps,pps]:
                raise RuntimeError(f'Unexpected {variant} AVC parameter sets: {config}')
            movie_build(work/'check-movie','-DHOST_CHECK',flag)
            subprocess.run([work/'check-movie',movie],check=True)
            movie_build(player,'-target','arm64-apple-macos27.0',flag)
            subprocess.run(['codesign','-f','-s','-','--pagesize','16384',player],check=True)
            for item,mode in [(movie,0o644),(player,0o755)]:
                entries=[e for e in entries if e[0]!='bin/'+item.name]
                entries.append(('bin/'+item.name,mode,item.read_bytes()))
        addon['write'](candidate, entries + [(name, 0o644, vpu.read_bytes())])
    # macOS CoreAudio HAL: build the signed driver bundle and stage it in the addon's /Library/Audio/Plug-Ins/HAL.
    audio = work / 'audio'
    script(root / 'device/scripts/build-sheng-audio-hal.py', audio, 'arm64e-apple-macos27.0')
    bundle = audio / 'ShengAudio.driver'
    if not (bundle / 'Contents/MacOS/ShengAudio').is_file() or not (bundle / 'Contents/Info.plist').is_file():
        raise ValueError('missing macOS audio HAL bundle')
    combined = work / 'combined-audio.bin'
    script('addon-add-dir.py', candidate, combined,
           'Library/Audio/Plug-Ins/HAL/ShengAudio.driver', bundle)
    combined.replace(candidate)
    hashes = tools['addon_hashes'](candidate, work / 'signed')
    script('bundle-ipsw-trust.py', work / 'apple.bundle', *request['trust_modules'])
    script('trust-append-module.py', work / 'apple.bundle', work / 'owner-trust.bundle', *hashes)
    for name in ('desktop-addon.bin', 'owner-trust.bundle'):
        (work / name).replace(out / name)
