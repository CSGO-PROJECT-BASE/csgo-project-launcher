# Reads the game's floor files.

import struct, sys, math
class R:
    def __init__(s,b): s.b=b; s.p=0
    def u8(s): v=s.b[s.p]; s.p+=1; return v
    def u16(s): v=struct.unpack_from('<H',s.b,s.p)[0]; s.p+=2; return v
    def u32(s): v=struct.unpack_from('<I',s.b,s.p)[0]; s.p+=4; return v
    def f(s): v=struct.unpack_from('<f',s.b,s.p)[0]; s.p+=4; return v
    def v3(s): return (s.f(),s.f(),s.f())
# Reads the game's floor file of a map.
def parse(path, extra=None):
    r=R(open(path,'rb').read())
    magic=r.u32(); ver=r.u32(); sub=r.u32(); bsp=r.u32(); analyzed=r.u8()
    places=[]
    n=r.u16()
    for _ in range(n):
        l=r.u16(); places.append(r.b[r.p:r.p+l].rstrip(b'\0').decode('latin1')); r.p+=l
    unnamed=r.u8()
    count=r.u32()
    areas=[]
    for i in range(count):
        a={}
        a['id']=r.u32(); a['flags']=r.u32()
        a['nw']=r.v3(); a['se']=r.v3(); a['neZ']=r.f(); a['swZ']=r.f()
        a['conn']=[]
        for d in range(4):
            c=r.u32(); a['conn'].append([r.u32() for _ in range(c)])
        hs=r.u8(); a['hide']=[]
        for _ in range(hs):
            hid=r.u32(); pos=r.v3(); fl=r.u8(); a['hide'].append((pos,fl))
        ep=r.u32()
        for _ in range(ep):
            r.u32(); r.u8(); r.u32(); r.u8(); sc=r.u8()
            for _ in range(sc): r.u32(); r.u8()
        a['place']=r.u16()
        for d in range(2):
            c=r.u32(); [r.u32() for _ in range(c)]
        a['occ']=(r.f(),r.f())
        a['light']=[r.f() for _ in range(4)]
        vc=r.u32(); a['vis']=[]
        for _ in range(vc):
            vid=r.u32(); att=r.u8(); a['vis'].append(vid)
        a['inherit']=r.u32()
        cc=r.u8(); r.p+=cc*14
        areas.append(a)
    return ver,places,areas,extra,r.p,len(r.b)
if __name__=='__main__':
    ver,places,areas,extra,p,l=parse(sys.argv[1])
    print('ver',ver,'places',len(places),'areas',len(areas),'extra',extra,'end',p,'of',l)
    print(places)
    ids=[a['id'] for a in areas[:8]]; print('first ids',ids)
    print('hiding spots',sum(len(a['hide']) for a in areas),'vis avg',sum(len(a['vis']) for a in areas)/len(areas))
