#!/usr/bin/env python3
"""Run on the Jetson board; preserve old entries and append a U92-channel0 entry."""
import sys,os,re,shutil,datetime
from pathlib import Path
if os.geteuid()!=0:sys.exit('Run with sudo python3 安装J26启动项.py <dtb>')
if len(sys.argv)!=2:sys.exit('Usage: sudo python3 安装J26启动项.py <dtb>')
src=Path(sys.argv[1]).resolve();conf=Path(os.environ.get('AFH_ROOTFS','/') )/'boot/extlinux/extlinux.conf';text=conf.read_text()
if not src.is_file() or src.read_bytes()[:4]!=bytes.fromhex('d00dfeed'):sys.exit('Invalid DTB')
label='imx415-j26-u92'
if re.search(r'^\s*LABEL\s+'+label+r'\s*$',text,re.M):sys.exit('Boot entry already exists; inspect its FDT before changing anything.')
default=re.search(r'^\s*DEFAULT\s+(\S+)',text,re.M)
blocks=re.findall(r'^\s*LABEL\s+(\S+)[^\n]*\n(.*?)(?=^\s*LABEL\s+|\Z)',text,re.M|re.S)
if not blocks:sys.exit('No existing boot entry')
chosen=next((b for n,b in blocks if default and n==default.group(1)),None)
if chosen is None:sys.exit('Cannot identify DEFAULT entry; select source entry manually.')
props={}
for key in ('LINUX','INITRD','APPEND'):
 m=re.search(r'^\s*'+key+r'\s+(.+)$',chosen,re.M)
 if m:props[key]=m.group(1)
if not all(k in props for k in ('LINUX','APPEND')):sys.exit('Source entry missing LINUX or APPEND')
stamp=datetime.datetime.now().strftime('%Y%m%d-%H%M%S');shutil.copy2(conf,str(conf)+'.bak-direct-'+stamp)
dest=Path(os.environ.get('AFH_ROOTFS','/'))/'boot/dtb-imx415-j26-u92.dtb'
if dest.exists():shutil.copy2(dest,str(dest)+'.bak-'+stamp)
shutil.copy2(src,dest)
entry='\nLABEL '+label+'\n      MENU LABEL AFH02 J26 U92 channel 1\n'
for key in ('LINUX','INITRD'):
 if key in props:entry+='      '+key+' '+props[key]+'\n'
entry+='      FDT /boot/dtb-imx415-j26-u92.dtb\n      APPEND '+props['APPEND']+'\n'
# Intentionally no FDTOVERLAYS inheritance: old camera overlays must not reintroduce mux topology.
new=re.sub(r'^(\s*DEFAULT\s+)\S+',lambda m:m.group(1)+label,text,count=1,flags=re.M)+entry
tmp=conf.with_name('extlinux.conf.direct-new');tmp.write_text(new);shutil.copymode(conf,tmp);os.replace(tmp,conf)
print('Installed U92 DTB and selected '+label+'. Old boot entries preserved.')
print('Backup: '+str(conf)+'.bak-direct-'+stamp)
print('Run sync; reboot. Use serial boot menu to select the previous entry if needed.')
