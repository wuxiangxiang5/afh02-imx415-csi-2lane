#!/usr/bin/env python3
"""Patch only P3767 PQ5 XCLK pinmux; run on Ubuntu build host."""
from pathlib import Path
import re,sys,datetime,shutil
if len(sys.argv)!=2:sys.exit('Usage: sudo python3 修正J30时钟pinmux.py <Linux_for_Tegra>')
root=Path(sys.argv[1]).resolve();f=root/'bootloader/generic/BCT/tegra234-mb1-bct-pinmux-p3767-dp-a03.dtsi'
s=f.read_text();pat=r'(?m)^\s*soc_gpio32_pq5\s*\{[^{}]*?\};';matches=list(re.finditer(pat,s))
if len(matches)!=1:sys.exit('Expected exactly one soc_gpio32_pq5 block; no files changed.')
m=matches[0];block=m.group();new=block
changes={'function':'"extperiph3"','pull':'<TEGRA_PIN_PULL_NONE>','tristate':'<TEGRA_PIN_DISABLE>','enable-input':'<TEGRA_PIN_DISABLE>'}
for key,val in changes.items():
 new,n=re.subn(r'(nvidia,'+re.escape(key)+r'\s*=\s*)[^;]+;',lambda z:z.group(1)+val+';',new)
 if n!=1:sys.exit('Missing/duplicate property '+key+'; no files changed.')
if new==block:print('Already configured for extperiph3 output; no changes.');sys.exit(0)
backup=f.with_name(f.name+'.bak-j30-'+datetime.datetime.now().strftime('%Y%m%d-%H%M%S'));shutil.copy2(f,backup)
f.write_text(s[:m.start()]+new+s[m.end():]);print('Backup:',backup);print('Updated:',f);print(new)
print('Also inspect GPIO default ownership for Q,5 and later pinctrl overrides. Reflash MB1/QSPI using the confirmed full flash command. No flash was executed by this tool.')
