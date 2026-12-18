# Like flash.py, for a board already in the bootloader's cmd>> mode (no handshake, no button).
import sys, io, struct, time
src=open(sys.argv[1],encoding="utf-8").read()
ns={"__name__":"rdwr"}; exec(compile(src,"rdwr",'exec'),ns)
hp=ns["ParseHexFile"](sys.argv[3])
phy=ns["phyflasher"](sys.argv[2]); phy._port.baudrate=115200; phy._port.timeout=0.2; phy._port.reset_input_buffer()
assert phy.ReadRevision() and phy.FlashUnlock()
if not phy.tg7100:
    for r in (0x4000f054,0x4000f140,0x4000f144): assert phy.write_reg(r,0)
hp[0][1]=phy.HexfHeader(hp)
assert phy.SpifsInit(); phy.SetAutoErase(True); assert phy.ExpFlashSize()
for a,d,f in hp:
    assert f in (0x2000,0x5000) or 0x5000<f<0x7c000, hex(f)
    print(f"write {f:06x} {len(d)} bytes",flush=True); assert phy.WriteBlockFlash(io.BytesIO(bytes(d)),f,len(d),0)
s=phy._port; s.timeout=0.2; bad=0
for a,d,f in hp:
    d=bytes(d)+b"\xff"*(-len(d)%4)
    for i in range(0,len(d),4):
        for k in range(10):
            s.write(b"rdreg%08x"%(0x11000000+f+i)); r=s.read(17)
            if len(r)==17 and r[:3]==b"=0x": break
            time.sleep(.05); s.reset_input_buffer()
        else: bad+=1; print("no reply",hex(f+i)); continue
        if int(r[1:11],16)!=struct.unpack("<I",d[i:i+4])[0]: bad+=1; print("differs",hex(f+i),r)
print("readback bad words:",bad,flush=True)
if bad: raise SystemExit("readback failed: not reset")
phy.SendResetCmd(); time.sleep(.2); s.baudrate=115200; s.timeout=2; print(s.read(400),flush=True)
