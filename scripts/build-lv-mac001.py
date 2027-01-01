from pathlib import Path
import plistlib, subprocess, tempfile

root = Path(__file__).resolve().parents[1]
src = root/'scripts/lv-mac001.c'
out = root/'logs/lv-mac001.zip'
cc = ['xcrun','clang','-O2','-arch','arm64','-arch','x86_64','-mmacosx-version-min=12.0',src]
run = subprocess.check_call
with tempfile.TemporaryDirectory(dir=root/'logs') as tmp:
    work = Path(tmp)
    folder = work/'lv-mac001'
    lib = work/'libProbe.dylib'
    run(cc+['-dynamiclib','-DPROBE_LIBRARY','-Wl,-install_name,@rpath/libProbe.dylib','-o',lib])
    run(['codesign','-f','-s','-',lib])
    for name in ('Plain','Sandbox','PiliProfile'):
        app = folder/(name+'.app')
        contents = app/'Contents'
        exe = contents/'MacOS'/name
        exe.parent.mkdir(parents=True)
        (contents/'Frameworks').mkdir()
        run(['cp','-X',lib,contents/'Frameworks'/lib.name])
        (contents/'Info.plist').write_bytes(plistlib.dumps(dict(CFBundleExecutable=name,
            CFBundleIdentifier='local.mac001.lv.'+name, CFBundlePackageType='APPL',
            CFBundleName=name,CFBundleVersion='1',LSMinimumSystemVersion='12.0')))
        run(cc+[f'-DPROBE_NAME="{name}"','-o',exe])
        sign=['codesign','-f','-s','-']
        if name!='Plain':
            keys=['app-sandbox']
            if name=='PiliProfile':
                keys+=['files.user-selected.read-write','network.client','get-task-allow']
            ent=work/(name+'.plist')
            ent.write_bytes(plistlib.dumps({'com.apple.security.'+k:True for k in keys}))
            sign+=['--entitlements',ent]
        run(sign+[app])
        run(['codesign','--verify','--deep','--strict','--all-architectures',app])
        subprocess.run([exe],check=False)
    run(['ditto','-c','-k','--keepParent',folder,out])
