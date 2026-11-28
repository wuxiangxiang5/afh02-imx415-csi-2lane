#!/usr/bin/env python3
from pathlib import Path
import subprocess,sys,re,shutil,datetime
if len(sys.argv)!=2:sys.exit('Usage: sudo python3 配置相机引脚.py <Linux_for_Tegra>')
pkg=Path(__file__).resolve().parent;root=Path(sys.argv[1]).resolve()
for script in ['修正J30时钟pinmux.py','修正J26引脚.py']:
 subprocess.run([sys.executable,str(pkg/script),str(root)],check=True)
f=root/'bootloader/tegra234-mb1-bct-gpio-p3767-dp-a03.dtsi';old=f.read_text()
new,n=re.subn(r'(?m)^[ \t]*TEGRA234_MAIN_GPIO\(Q,[ \t]*5\)[ \t]*\r?\n','',old)
if n>1:sys.exit('Duplicate Q5 GPIO entries; inspect before continuing.')
if n:
 shutil.copy2(f,str(f)+'.bak-q5-'+datetime.datetime.now().strftime('%Y%m%d-%H%M%S'));f.write_text(new)
print('Configured J30/J26 clock pads; Q5/Q6 removed from GPIO defaults. Reflash required for MB1 changes.')
