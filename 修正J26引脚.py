#!/usr/bin/env python3
from pathlib import Path
import sys,re,shutil,datetime
root=Path(sys.argv[1]);pin=root/'bootloader/generic/BCT/tegra234-mb1-bct-pinmux-p3767-dp-a03.dtsi';gpio=root/'bootloader/tegra234-mb1-bct-gpio-p3767-dp-a03.dtsi'
text=pin.read_text();g=gpio.read_text();stamp=datetime.datetime.now().strftime('%Y%m%d-%H%M%S')
for node,func in [('soc_gpio33_pq6','extperiph4'),('soc_gpio39_pn1','rsvd1')]:
 pattern=r'(?m)^\s*'+node+r'\s*\{[^{}]*?\};';ms=list(re.finditer(pattern,text))
 if len(ms)!=1:sys.exit('Expected one '+node+' block; nothing written.')
 m=ms[0];part=m.group()
 for k,v in {'function':'"'+func+'"','pull':'<TEGRA_PIN_PULL_NONE>','tristate':'<TEGRA_PIN_DISABLE>','enable-input':'<TEGRA_PIN_DISABLE>'}.items():
  part,n=re.subn(r'(nvidia,'+k+r'\s*=\s*)[^;]+;',lambda z:z.group(1)+v+';',part)
  if n!=1:sys.exit('Missing/duplicate '+node+'/'+k+'; nothing written.')
 text=text[:m.start()]+part+text[m.end():]
newg,n=re.subn(r'(?m)^[ \t]*TEGRA234_MAIN_GPIO\(Q,[ \t]*6\)[ \t]*\r?\n','',g)
if n>1:sys.exit('Duplicate Q6 entries; nothing written.')
for path,old,new in [(pin,pin.read_text(),text),(gpio,g,newg)]:
 if old!=new:
  backup=str(path)+'.bak-j26-'+stamp;shutil.copy2(path,backup);path.write_text(new);print('Updated:',path,'Backup:',backup)
 else:print('Already configured:',path)
print('PQ6 extperiph4 output; PN1 GPIO reset output pad; Q6 removed from default GPIO list. PQ5/J30 unchanged. Reflash required.')
