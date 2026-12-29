"""Runs a genuine x86 ucrtbase.dll inside Unicorn, as the reference for math and
formatting. Local only: the DLL comes from Microsoft (Windows SDK, "Universal CRT
Redistributable-x86_en-us.msi") and never enters the repository.

Imports are modelled just far enough for DllMain, the locale and errno. RCPSS is
replaced by the table Intel CPUs use, since Unicorn computes an exact 1/x."""
import os,struct,sys
import numpy as np, pefile, unicorn
from unicorn import x86_const as C
HERE=os.path.dirname(os.path.abspath(__file__))
STK=0x20000000; TEB=0x21000000; TRAP=0x22000000; HEAP=0x30000000; ARR=0x40000000; CODE=0x23000000
ARGS={'HeapAlloc':3,'HeapFree':3,'HeapReAlloc':4,'HeapSize':3,'GetProcessHeap':0,'FlsAlloc':1,'FlsSetValue':2,'FlsGetValue':1,'FlsGetValue2':1,'FlsFree':1,
'TlsAlloc':0,'TlsGetValue':1,'TlsSetValue':2,'TlsFree':1,
'GetLastError':0,'SetLastError':1,'InitializeCriticalSectionEx':3,'InitializeCriticalSectionAndSpinCount':2,'InitializeCriticalSection':1,'EnterCriticalSection':1,'LeaveCriticalSection':1,'DeleteCriticalSection':1,
'GetACP':0,'GetOEMCP':0,'IsValidCodePage':1,'GetCPInfo':2,'GetStringTypeW':4,'LCMapStringW':6,'LCMapStringEx':9,'MultiByteToWideChar':6,'WideCharToMultiByte':8,
'GetStdHandle':1,'GetFileType':1,'GetStartupInfoW':1,'GetCommandLineA':0,'GetCommandLineW':0,'GetEnvironmentStringsW':0,'FreeEnvironmentStringsW':1,
'GetModuleHandleW':1,'GetModuleHandleExW':3,'GetProcAddress':2,'LoadLibraryExW':3,'FreeLibrary':1,'IsProcessorFeaturePresent':1,'GetCurrentThreadId':0,'GetCurrentProcessId':0,'GetCurrentProcess':0,'GetTickCount64':0,
'GetSystemTimeAsFileTime':1,'QueryPerformanceCounter':1,'QueryPerformanceFrequency':1,'GetTimeZoneInformation':1,'GetEnvironmentVariableW':3,'GetUserDefaultLCID':0,'GetLocaleInfoW':4,'GetLocaleInfoEx':4,'SetStdHandle':2,'GetFileInformationByHandle':2,'WriteFile':5,'GetCurrentPackageId':2,'AreFileApisANSI':0,'CompareStringEx':9,'InitializeConditionVariable':1,'HeapCreate':3,'Sleep':1,'GetNLSVersion':3,'CreateEventW':4,'SetConsoleCtrlHandler':2,'GetTickCount':0,'InitializeSListHead':1,'InterlockedFlushSList':1,'InterlockedPushEntrySList':2,'IsDebuggerPresent':0,'SetUnhandledExceptionFilter':1,'UnhandledExceptionFilter':1,'TerminateProcess':2,
'EncodePointer':1,'DecodePointer':1,'GetModuleFileNameW':3,'GetModuleFileNameA':3,'DisableThreadLibraryCalls':1,'RaiseException':4,'OutputDebugStringW':1,'GetVersionExW':1,'AcquireSRWLockExclusive':1,'ReleaseSRWLockExclusive':1,'InitOnceExecuteOnce':4,'VirtualQuery':3,'GetSystemInfo':1,'VirtualProtect':4,'VirtualAlloc':4}
class Ucrt:
    def __init__(s,path,trace=False):
        s.trace=trace
        pe=s.pe=pefile.PE(path); s.base=pe.OPTIONAL_HEADER.ImageBase
        img=bytearray(pe.get_memory_mapped_image()); img+=b'\0'*((-len(img))%4096)
        size=(pe.OPTIONAL_HEADER.SizeOfImage+0xffff)&~0xffff
        uc=s.uc=unicorn.Uc(unicorn.UC_ARCH_X86,unicorn.UC_MODE_32)
        uc.mem_map(s.base,size)
        s.ex={e.name.decode():s.base+e.address for e in pe.DIRECTORY_ENTRY_EXPORT.symbols if e.name}
        s.imp={}; n=0
        for d in pe.DIRECTORY_ENTRY_IMPORT:
            for i in d.imports:
                nm=i.name.decode(); s.imp[TRAP+16*n]=nm
                struct.pack_into('<I',img,i.address-s.base,TRAP+16*n); n+=1
        # RCPSS xmmD,xmmS -> INT 77h + modrm: Unicorn computes 1/x, real CPUs use a table
        s.rcp={}
        for n in ('exp','log','log10','pow','atan'):
            a=s.ex['_libm_sse2_%s_precise'%n]-s.base; k=a
            while True:
                k=img.find(b'\xf3\x0f\x53',k,a+0x1000)
                if k<0: break
                if k not in s.rcp and img[k+3]>=0xc0: s.rcp[s.base+k+2]=img[k+3]; img[k:k+4]=b'\xcd\x77\x90\x90'
                k+=1
        T=[]
        for i in range(2048): T.append((((1<<26)//(4096+2*i+1)+1)>>1)-4096)
        R=[C.UC_X86_REG_XMM0+i for i in range(8)]
        def intr(uc,no,_):
            assert no==0x77
            m=s.rcp[uc.reg_read(C.UC_X86_REG_EIP)]; v=uc.reg_read(R[m&7])&0xffffffff
            assert 0<v>>23<255
            r=((253-(v>>23))<<23)+(T[v>>12&0x7ff]<<11); d=R[m>>3&7]; uc.reg_write(d,uc.reg_read(d)>>32<<32|r)
        uc.hook_add(unicorn.UC_HOOK_INTR,intr)
        uc.mem_write(s.base,bytes(img))
        uc.mem_map(STK,0x100000); uc.mem_map(TEB,0x10000); uc.mem_map(TRAP,0x10000); uc.mem_map(CODE,0x1000); uc.mem_map(HEAP,0x400000)
        uc.mem_write(TRAP,b'\xf4'*0x10000)
        # flat fs via GDT
        gdt=0x24000000; uc.mem_map(gdt,0x1000)
        def ent(b,l,a,f): return (l&0xffff)|(b&0xffffff)<<16|a<<40|((l>>16)&15)<<48|f<<52|(b>>24)<<56
        uc.mem_write(gdt,struct.pack('<QQQQ',0,ent(0,0xfffff,0x9b,0xc),ent(0,0xfffff,0x93,0xc),ent(TEB,0xffff,0x93,4)))
        uc.reg_write(C.UC_X86_REG_GDTR,(0,gdt,0x1f,0))
        for r,v in ((C.UC_X86_REG_CS,8),(C.UC_X86_REG_DS,16),(C.UC_X86_REG_ES,16),(C.UC_X86_REG_SS,16),(C.UC_X86_REG_FS,24)): uc.reg_write(r,v)
        uc.mem_write(TEB,struct.pack('<IIIIIII',0xffffffff,STK+0x100000,STK,0,0,0,TEB)); uc.mem_write(TEB+0x30,struct.pack('<I',TEB+0x1000)); uc.mem_write(TEB+0x2c,struct.pack('<I',TEB+0x3000))
        cr0=uc.reg_read(C.UC_X86_REG_CR0); uc.reg_write(C.UC_X86_REG_CR0,(cr0&~4)|2); uc.reg_write(C.UC_X86_REG_CR4,uc.reg_read(C.UC_X86_REG_CR4)|(3<<9))
        s.reset_fp(); s.hp=HEAP+16; s.fls={}; s.err=0; s.unk=set()
    def reset_fp(s):
        s.uc.reg_write(C.UC_X86_REG_FPCW,0x27f); s.uc.reg_write(C.UC_X86_REG_MXCSR,0x1f80); s.uc.reg_write(C.UC_X86_REG_FPTAG,0xffff); 
    def r32(s,a): return struct.unpack('<I',s.uc.mem_read(a,4))[0]
    def alloc(s,n,al=16):
        p=s.hp; s.uc.mem_write(p-4,struct.pack('<I',n)); s.hp+=((n+15)&~15)+16; return p
    def run(s,start,sp):
        uc=s.uc; uc.reg_write(C.UC_X86_REG_ESP,sp); pc=start
        while True:
            uc.emu_start(pc,0xfffffff0)
            pc=uc.reg_read(C.UC_X86_REG_EIP)
            if TRAP<=pc<TRAP+0x10000:
                t=TRAP+((pc-TRAP)//16)*16; pc=s.api(s.imp[t])
            elif CODE<=pc<CODE+0x1000: return
            else: raise Exception('stopped at %x'%pc)
    def api(s,nm):
        uc=s.uc; sp=uc.reg_read(C.UC_X86_REG_ESP); ret=s.r32(sp); a=[s.r32(sp+4+4*i) for i in range(10)]
        if nm not in ARGS: raise Exception('unmodelled api '+nm)
        if s.trace: print('api',nm,[hex(x) for x in a[:ARGS[nm]]],'ret',hex(ret))
        v=0
        if nm=='HeapAlloc': v=s.alloc(a[2]); uc.mem_write(v,b'\0'*a[2])
        elif nm=='HeapReAlloc': v=s.alloc(a[3]); n=s.r32(a[2]-4); uc.mem_write(v,bytes(uc.mem_read(a[2],min(n,a[3])))+b'\0'*max(0,a[3]-n))
        elif nm=='HeapSize': v=s.r32(a[2]-4)
        elif nm in('HeapFree','IsValidCodePage','InitializeCriticalSectionEx','InitializeCriticalSectionAndSpinCount','GetProcessHeap','DisableThreadLibraryCalls','FreeEnvironmentStringsW','GetCurrentThreadId','GetCurrentProcessId'): v=1
        elif nm in('FlsAlloc','TlsAlloc'): v=len(s.fls)+1; s.fls[v]=0
        elif nm in('FlsSetValue','TlsSetValue'): s.fls[a[0]]=a[1]; v=1
        elif nm in('FlsGetValue','TlsGetValue','FlsGetValue2'): v=s.fls.get(a[0],0)
        elif nm=='GetLastError': v=s.err
        elif nm=='SetLastError': s.err=a[0]
        elif nm=='GetACP': v=1252
        elif nm=='GetOEMCP': v=437
        elif nm=='GetCPInfo': uc.mem_write(a[1],struct.pack('<IH12x',1,0x3f)); v=1
        elif nm=='IsProcessorFeaturePresent': v=1 if a[0] in(6,10,13,17) else 0
        elif nm in('EncodePointer','DecodePointer'): v=a[0]
        elif nm in('GetSystemTimeAsFileTime','QueryPerformanceCounter','QueryPerformanceFrequency'): uc.mem_write(a[0],struct.pack('<Q',0x1d0000000000000)); v=1
        elif nm=='GetStartupInfoW': uc.mem_write(a[0],b'\0'*68)
        elif nm in('GetCommandLineA','GetCommandLineW'): v=s.alloc(16); uc.mem_write(v,b'x\0\0\0')
        elif nm=='GetEnvironmentStringsW': v=s.alloc(16); uc.mem_write(v,b'a\0=\0b\0\0\0\0\0')
        elif nm=='GetStringTypeW':
            for i in range(a[2]): 
                c=s.uc.mem_read(a[1]+2*i,2)[0]; ch=chr(c); t=(1 if ch.isupper() else 0)|(2 if ch.islower() else 0)|(4 if ch.isdigit() else 0)|(8 if ch in ' \t\n\v\f\r' else 0)|(0x80 if ch in '0123456789abcdefABCDEF' else 0)|(0x100 if ch.isalpha() else 0)|(0x20 if c<32 or c==127 else 0)|(0x10 if 32<c<127 and not ch.isalnum() else 0)
                uc.mem_write(a[3]+2*i,struct.pack('<H',t))
            v=1
        elif nm=='MultiByteToWideChar':
            n=a[3]; b=bytes(uc.mem_read(a[2],n if n!=0xffffffff else 256)); 
            if n==0xffffffff: b=b[:b.index(0)+1]
            v=len(b)
            if a[5]: uc.mem_write(a[4],b''.join(struct.pack('<H',c) for c in b))
        elif nm=='WideCharToMultiByte':
            n=a[3]; b=bytes(uc.mem_read(a[2],2*(n if n!=0xffffffff else 256))); u=[b[i] for i in range(0,len(b),2)]
            if n==0xffffffff: u=u[:u.index(0)+1]
            v=len(u)
            if a[5]: uc.mem_write(a[4],bytes(u))
        elif nm in('LCMapStringW','LCMapStringEx'):
            off=0 if nm=='LCMapStringW' else 0
            fl,src,n,dst,dn=a[1:6]; b=bytes(uc.mem_read(src,2*n)); up=fl&0x200
            o=b''.join(struct.pack('<H',ord(chr(b[i]).upper() if up else chr(b[i]).lower())&0xffff if b[i]<128 else b[i]) for i in range(0,2*n,2)); v=n
            if dn: uc.mem_write(dst,o)
        elif nm in('GetModuleHandleW','GetModuleHandleExW','LoadLibraryExW','GetProcAddress','GetStdHandle','GetFileType','GetModuleFileNameW','GetModuleFileNameA'): 
            v=0
            if nm=='LoadLibraryExW': s.err=126
            if nm.startswith('GetModuleFileName'): uc.mem_write(a[1],b'x\0\0\0'); v=1
        elif nm in('RaiseException','TerminateProcess','UnhandledExceptionFilter'): raise Exception(nm)
        uc.reg_write(C.UC_X86_REG_EAX,v); uc.reg_write(C.UC_X86_REG_ESP,sp+4+4*ARGS[nm]); return ret
    def init(s):
        s.uc.mem_write(CODE,b'\xf4'*4096)
        sp=STK+0xf0000; s.uc.mem_write(sp,struct.pack('<IIII',CODE,s.base,1,0))
        s.run(s.base+s.pe.OPTIONAL_HEADER.AddressOfEntryPoint,sp)
        r=s.uc.reg_read(C.UC_X86_REG_EAX); s.reset_fp(); return r
    def vec(s,name,a,b=None,mode='xmm'):
        """a,b float64 arrays -> float64 result bits.  mode xmm | st (_CI*) | dd (cdecl, st0) | ff (cdecl float)"""
        a=np.asarray(a); n=len(a); b=np.zeros_like(a) if b is None else np.asarray(b)
        w=a.dtype.itemsize; inb=np.stack([a,b],1).tobytes(); 
        need=(len(inb)+0xffff)&~0xffff
        if not hasattr(s,'arr') : s.uc.mem_map(ARR,0x4000000); s.arr=1
        assert len(inb)<=0x2000000
        s.uc.mem_write(ARR,inb); f=s.ex[name]
        from struct import pack
        def call(at): return b'\xe8'+pack('<i',f-(CODE+at+5))
        c=b''
        if mode=='xmm': c+=b'\xf3\x0f\x7e\x06'+b'\xf3\x0f\x7e\x4e\x08'; c+=call(len(c)); c+=b'\x66\x0f\xd6\x07'
        elif mode=='st': c+=b'\xdd\x06'+b'\xdd\x46\x08'; c+=call(len(c)); c+=b'\xdd\x1f'
        elif mode=='dd': c+=b'\xff\x76\x0c\xff\x76\x08\xff\x76\x04\xff\x36'; c+=call(len(c)); c+=b'\xdd\x1f\x83\xc4\x10'
        elif mode=='di': c+=b'\xff\x76\x08\xff\x76\x04\xff\x36'; c+=call(len(c)); c+=b'\xdd\x1f\x83\xc4\x0c'
        elif mode=='ff': c+=b'\xff\x76\x04\xff\x36'; c+=call(len(c)); c+=b'\xd9\x1f\x83\xc4\x08'
        c+=b'\x83\xc6'+bytes([2*w])+b'\x83\xc7'+bytes([w])+b'\x4b'; c+=b'\x0f\x85'+pack('<i',-(len(c)+6))+b'\xf4'
        s.uc.mem_write(CODE,c+b'\xf4'*16); s.uc.ctl_remove_cache(CODE,CODE+0x1000)
        s.uc.reg_write(C.UC_X86_REG_ESI,ARR); s.uc.reg_write(C.UC_X86_REG_EDI,ARR+0x2000000); s.uc.reg_write(C.UC_X86_REG_EBX,n)
        s.reset_fp(); s.run(CODE,STK+0xf0000)
        return np.frombuffer(bytes(s.uc.mem_read(ARR+0x2000000,n*w)),dtype=a.dtype)
