"""Read SocratesPerfV1 from a paired iOS device on macOS."""
import ctypes as c, signal, re, socket, struct, plistlib, os, time, sys
import argparse
parser=argparse.ArgumentParser()
parser.add_argument('-n','--count',type=int,default=1,help='samples, 0 = continuous')
parser.add_argument('--json',action='store_true')
args=parser.parse_args()
if args.count<0:parser.error('count must be non-negative')
os.umask(0o077)
signal.alarm(35)
def usb_id():
 with socket.socket(socket.AF_UNIX) as s:
  s.settimeout(3); s.connect('/var/run/usbmuxd')
  p=plistlib.dumps(dict(MessageType='ListDevices',ClientVersionString='1.0',ProgName='logcheck',kLibUSBMuxVersion=3))
  s.sendall(struct.pack('<4I',len(p)+16,1,8,1)+p)
  n=struct.unpack('<4I',s.recv(16,socket.MSG_WAITALL))[0]
  devices=[d['DeviceID'] for d in plistlib.loads(s.recv(n-16,socket.MSG_WAITALL))['DeviceList'] if d['Properties'].get('ConnectionType')=='USB']
  if len(devices)!=1:sys.exit('Expected one USB phone')
  return devices[0]
target=usb_id()
md=c.CDLL('/Library/Apple/System/Library/PrivateFrameworks/MobileDevice.framework/MobileDevice')
cf=c.CDLL('/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation')
P,I,U=c.c_void_p,c.c_int,c.c_uint
def fn(lib,name,result,*args):
 f=getattr(lib,name);f.argtypes=args;f.restype=result;return f
def call(name,*args):return fn(md,name,I,*args)
def string(b):return fn(cf,'CFStringCreateWithCString',P,P,c.c_char_p,U)(None,b,0x8000100)
class Event(c.Structure):_fields_=[('device',P),('msg',U)]
Callback=c.CFUNCTYPE(None,c.POINTER(Event),P)
device=None
@Callback
def notice(p,_):
 global device
 if p.contents.msg==1 and call('AMDeviceGetConnectionID',P)(p.contents.device)==target:
  device=fn(md,'AMDeviceRetain',P,P)(p.contents.device)
def check(label,code):
 if code:sys.exit('%s error 0x%08x'%(label,code&0xffffffff))
sub=P()
check('subscribe',call('AMDeviceNotificationSubscribe',Callback,U,U,P,P)(notice,0,0,None,c.byref(sub)))
run=fn(cf,'CFRunLoopRunInMode',I,P,c.c_double,c.c_bool)
mode=P.in_dll(cf,'kCFRunLoopDefaultMode')
until=time.monotonic()+5
while not device and time.monotonic()<until:run(mode,0.25,True)
if not device:sys.exit('No matching phone')
check('connect',call('AMDeviceConnect',P)(device))
if not call('AMDeviceIsPaired',P)(device):sys.exit('Not paired')
check('validate',call('AMDeviceValidatePairing',P)(device))
check('session',call('AMDeviceStartSession',P)(device))
conn=P()
check('diagnostics_relay',call('AMDeviceSecureStartService',P,P,P,P)(device,string(b'com.apple.mobile.diagnostics_relay'),None,c.byref(conn)))
send=call('AMDServiceConnectionSend',P,P,U)
recv=call('AMDServiceConnectionReceive',P,P,U)
def read(n):
 assert n<64000000
 b=c.create_string_buffer(n)
 i=0
 while i<n:
  k=recv(conn,c.byref(b,i),n-i)
  assert k>0,k
  i+=k
 return b.raw
def request(d):
 b=plistlib.dumps(d)
 pkt=struct.pack('>I',len(b))+b
 r=send(conn,pkt,len(pkt))
 assert r in [0,len(pkt)],r
 return plistlib.loads(read(struct.unpack('>I',read(4))[0]))
from perf_decode import read_memory,show_memory,memory_bcm,show_bcm,epss,show_epss,tasks,show_tasks,clocks,show_clocks,rail,show_rail,memlat,show_memlat,decode, render, detail, show_detail, vblank, show_vblank
import json
prev=None
try:
 i=0
 while not args.count or i<args.count:
  signal.alarm(10)
  result=request(dict(Request='IORegistry',EntryClass='AppleARMBacklight'))
  if result.get('Status')!='Success':sys.exit('IORegistry request failed')
  blob=result.get('Diagnostics',{}).get('IORegistry',{}).get('SocratesPerfV1')
  if not blob:sys.exit('未发现 SocratesPerfV1。请确认运行包含性能快照支持的内核，并亮屏至少 2 秒。')
  row=decode(blob)
  row.update(detail(result['Diagnostics']['IORegistry'].get('SocratesPerfDetail'),row['seq']))
  row.update(vblank(result['Diagnostics']['IORegistry'].get('SocratesVBlank'),row['seq']))
  row.update(memlat(result["Diagnostics"]["IORegistry"].get("SocratesMemlat"),row["seq"]))
  rail_data=rail(result["Diagnostics"]["IORegistry"].get("SocratesRail"),row['seq'])
  row.update(rail_data)
  clock_data=clocks(result["Diagnostics"]["IORegistry"].get("SocratesClocks"),row["seq"])
  row.update(clock_data)
  task_data=tasks(result["Diagnostics"]["IORegistry"].get("SocratesTasks"),row["seq"])
  row.update(task_data)
  ep_data=epss(result["Diagnostics"]["IORegistry"].get("SocratesEPSS"),row["seq"])
  row.update(ep_data)
  bcm_data=memory_bcm(result["Diagnostics"]["IORegistry"].get("SocratesMemoryBCM"),row["seq"])
  row.update(bcm_data)
  mr=read_memory(result["Diagnostics"]["IORegistry"].get("SocratesMemRead"),row["seq"],prev)
  row.update(mr)
  print(json.dumps(row) if args.json else render(row,prev)+show_detail(row)+show_vblank(row)+show_memlat(row)+show_rail(rail_data)+show_clocks(clock_data)+show_tasks(task_data)+show_epss(ep_data)+show_bcm(bcm_data)+show_memory(mr),flush=True)
  prev=row
  i+=1
  if not args.count or i<args.count:time.sleep(1.1)
except KeyboardInterrupt:pass
finally:
 signal.alarm(4)
 call('AMDServiceConnectionInvalidate',P)(conn)
 call('AMDeviceStopSession',P)(device)
 call('AMDeviceDisconnect',P)(device)
