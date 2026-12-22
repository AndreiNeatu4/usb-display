"""Streams video-sized data and matches pauses with Windows Wi-Fi scans. Usage: python soak.py <tablet address> <seconds> <quiet|normal>"""
import ctypes, socket, struct, sys, threading, time, datetime
ctypes.windll.winmm.timeBeginPeriod(1); now=time.perf_counter; N=60*int(sys.argv[2]); size=int(30e6/8/60)

from ctypes import wintypes as W
class GUID(ctypes.Structure): _fields_=[("b",ctypes.c_ubyte*16)]
class IF(ctypes.Structure): _fields_=[("g",GUID),("d",ctypes.c_wchar*256),("s",ctypes.c_int)]
class LST(ctypes.Structure): _fields_=[("n",W.DWORD),("i",W.DWORD),("a",IF*16)]
class ND(ctypes.Structure): _fields_=[("src",W.DWORD),("code",W.DWORD),("g",GUID),("size",W.DWORD),("p",ctypes.c_void_p)]
w=ctypes.windll.wlanapi; h=W.HANDLE(); v=W.DWORD(); print("wlan open",w.WlanOpenHandle(2,None,ctypes.byref(v),ctypes.byref(h)))
ev=[]; CB=ctypes.WINFUNCTYPE(None,ctypes.POINTER(ND),ctypes.c_void_p); cb=CB(lambda p,_: ev.append((time.perf_counter(),p.contents.src,p.contents.code)))
prev=W.DWORD(); print("listen for scans",w.WlanRegisterNotification(h,0xFFFF,False,cb,None,None,ctypes.byref(prev)))
lp=ctypes.POINTER(LST)(); w.WlanEnumInterfaces(h,None,ctypes.byref(lp))
if sys.argv[3]=="quiet":
    for k in range(lp.contents.n):
        x=lp.contents.a[k]; r=[]
        for op,val in ((2,0),(3,1)): b=W.BOOL(val); r.append(w.WlanSetInterface(h,ctypes.byref(x.g),op,4,ctypes.byref(b),None))
        print("adapter",x.d,"state",x.s,"pause scanning:",r[0],"streaming mode:",r[1])
c=socket.create_connection((sys.argv[1],27290),5); c.setsockopt(6,1,1); c.settimeout(8); f=c.makefile("rb"); c.sendall(struct.pack("!I",0x55445754)+b"\1\1"); assert f.read(1)==b"\1"
sent={}; d=[None]*N; body=bytes(size)
def rx():
    for _ in range(N):
        i=struct.unpack("!q",f.read(9)[1:])[0]; d[i]=(now()-sent[i])*1000
t=threading.Thread(target=rx); t.start(); start=now(); wall=datetime.datetime.now()
for i in range(N):
    while (start+i/60-now())>0: time.sleep(max(0,start+i/60-now()-.002))
    sent[i]=start+i/60; c.sendall(struct.pack("!BqI",2,i,size)+body)
t.join(); r=sorted(d); print(""+sys.argv[2]+" s at 30 Mbit/s: median %.1f p95 %.1f p99 %.1f max %.1f ms, over 30 ms: %.2f%%, over 100 ms: %.2f%%"%(r[N//2],r[N*95//100],r[N*99//100],r[-1],100*sum(x>30 for x in r)/N,100*sum(x>100 for x in r)/N))
run=None
for i in range(N+1):
    slow=i<N and d[i]>30
    if slow: run=[run[0] if run else i,i]
    elif run and (i==N or i-run[1]>30): print("  pause at %s (%.1f s in), lasting %.2f s, worst %.0f ms"%((wall+datetime.timedelta(seconds=run[0]/60)).strftime("%H:%M:%S"),run[0]/60,(run[1]-run[0]+1)/60,max(d[run[0]:run[1]+1]))); run=None
c.close()
names={7:"scan complete",8:"scan failed",26:"scan list refresh"}
print("  Windows Wi-Fi events:", ", ".join("%.1f s %s"%(t-start,names.get(k,"%d/%d"%(o,k))) for t,o,k in ev if t>=start) or "none")
w.WlanCloseHandle(h,None)
