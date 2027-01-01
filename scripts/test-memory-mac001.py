"""Host simulation of ABL filling the stock DTB; never accesses device memory."""
import ctypes as c
import pathlib
import struct
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[1]
stock = subprocess.check_output(['dtc','-qqq','-I','dtb','-O','dts',root/'firmware/liuqin-abl.dtb'])
mark = b'memory {\n\t\tdevice_type = "memory";\n\t\treg = <0x00 0x00 0x00 0x00>;'
assert stock.count(mark)==1
with tempfile.TemporaryDirectory() as tmp:
    lib = pathlib.Path(tmp)/'fdt.dylib'
    subprocess.run(['xcrun','clang','-O2','-dynamiclib',root/'shim/fdt.c','-o',lib],check=True)
    extend = c.CDLL(str(lib)).liuqin_extend_memory
    extend.argtypes = [c.c_void_p,c.c_void_p,c.c_uint64,c.c_uint64,c.c_uint64]
    extend.restype = None
    def test(size, expected, conflict=False, initrd=0xc0000000, main=0x40000000, low='', grants=(0,0), loader=(0,0), guard=False, release=False, rd_size=0x100000, mpss=False, overlap=False):
        reg = f'memory {{ device_type="memory"; reg=<8 0 0 {size} 8 {size+0x600000} 0 0x1e00000 8 0x40000000 1 {main} {low}>;'
        data = stock.replace(mark,reg.encode())
        if conflict:
            data = data.replace(b'hyp_region@80000000 {',b'guard@830000000 { reg=<8 0x30000000 0 0x4000>; }; hyp_region@80000000 {',1)
        if guard:
            data=data.replace(b'hyp_region@80000000 {',b'guard@b1000000 { reg=<0 0xb1000000 0 0x4000>; }; hyp_region@80000000 {',1)
        if mpss:
            data=data.replace(b'mpss_region@8bc00000 {',b'mpss_region@8bc00000 { status="disabled";',1)
        if overlap:
            data=data.replace(b'hyp_region@80000000 {',b'guard@90000000 { reg=<0 0x90000000 0 0x4000>; }; hyp_region@80000000 {',1)
        dt = subprocess.check_output(['dtc','-qqq','-I','dts','-O','dtb','-f'],input=data)
        for length,trial in ((16,0),(48,0),(48,32),(48,48),(48,64),(48,80),(48,112),(48,128)):
            prop = struct.pack('<32sIQQ',b'darwinboot-memory-outside',length,0x800000000,0x30000000)+bytes(length-16)
            if length==48:
                prop+=struct.pack('<32sI256x',b'liuqin-abl-banks',256)
            if trial:
                prop+=struct.pack('<32sI',b'liuqin-low-runs',trial)+bytes(trial)
            if release and trial>=48:
                prop+=struct.pack('<32sI16x',b'liuqin-boot-source',16)
            adt = c.create_string_buffer(prop)
            extend(dt,adt,len(prop),initrd,initrd+rd_size)
            assert adt.raw[:52]==prop[:52]
            if trial:
                x,y,z,w=struct.unpack_from('<4Q',adt.raw,412)
                assert (y>>20,w>>20)==grants,(x,y,z,w)
                assert x==(0xe5700000 if y else 0) and z==(0xf1400000 if w else 0)
                if trial>=48:
                    assert struct.unpack_from('<QQ',adt.raw,444)==loader
                    if release:
                        assert struct.unpack_from('<QQ',adt.raw,448+trial)==(initrd,initrd+rd_size)
                if trial>=64:
                    a,b=struct.unpack_from('<QQ',adt.raw,460)
                    if initrd==0xb0000000 and loader[1]:
                        assert (a,b)==(0xb0200000,126<<20)
                    else:
                        assert (a,b)==(0,0)
                if trial>=112:
                    gaps=struct.unpack_from('<4Q',adt.raw,492)
                    assert gaps==((0xa4000000,32<<20,0xbac00000,4<<20) if grants==(49,108) else (0,0,0,0))
                if trial==128:
                    assert struct.unpack_from('<QQ',adt.raw,524)==((0x8bc00000,306<<20) if mpss and not overlap else (0,0))
                if trial>=80:
                    a,b=struct.unpack_from('<QQ',adt.raw,476)
                    if not loader[1]:
                        assert not a and not b
                    elif initrd==0xc0000000:
                        assert (a,b)==(0xc0200000,346<<20)
                    elif initrd==0xd5a00000:
                        assert (a,b)==(0xc0000000,346<<20)
                    else:
                        assert (a,b)==(0xc0000000,348<<20)
            if length==48:
                assert struct.unpack_from('<QQ',adt.raw,120)==(0x800000000,size)
                a,n,b,m=struct.unpack_from('<4Q',adt.raw,52)
                assert (n>>20,m>>20)==expected,(a,n,b,m)
                assert (not n or a==0x830000000) and (not m or b==0x800600000+size)
    test(0x39700000,(151,30))
    test(0x3af00000,(175,30))
    test(0x39700000,(0,30),conflict=True)
    test(0x39700000,(151,0),initrd=0x839d00000)
    test(0x39700000,(0,0),main=0x80000000)
    test(0x40000000,(0,0))
    banks='0 0x80000000 0 0x6a000000 0 0xf1400000 0 0xec00000'
    test(0x39700000,(151,30),low=banks,grants=(49,108),loader=(0xa8000000,0x10000000))
    for overlap in (False,True):
        test(0x39700000,(151,30),low=banks,grants=(49,108),loader=(0xa8000000,0x10000000),mpss=True,overlap=overlap)
    test(0x39700000,(151,30),low=banks,grants=(49,108),loader=(0xa8000000,0x10000000),initrd=0xd5a00000,release=True)
    test(0x39700000,(151,30),low=banks,grants=(49,108),guard=True)
    test(0x39700000,(151,30),low=banks,grants=(49,108),initrd=0xa8100000,loader=(0xa8200000,0xfe00000))
    test(0x39700000,(151,30),low=banks,grants=(49,108),initrd=0xb0000000,loader=(0xa8000000,0x8000000))
    for release in (False,True):
        test(0x39700000,(151,30),low=banks,grants=(49,108),initrd=0xad200000,rd_size=174<<20,
             loader=(0xa8000000,(256 if release else 82)<<20),release=release)
    test(0x39700000,(151,30),low=banks,grants=(49,108),initrd=0xad200000,rd_size=174<<20,
         loader=(0xa8000000,82<<20),release=True,guard=True)
    test(0x39700000,(151,30),low=banks,initrd=0xe5800000,grants=(0,108))
    test(0x39700000,(151,30),low=banks,initrd=0xf7400000,grants=(49,0))
    test(0x3af00000,(175,30),low=banks)
    print('PASS: stock DTB simulation, both 8G maps, reserved-memory, initrd, unknown layout, baseline')
