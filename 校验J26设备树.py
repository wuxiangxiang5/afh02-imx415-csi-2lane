#!/usr/bin/env python3
"""Validate merged DTB using BSP fdtget; fail on duplicate active sensors."""
import subprocess,sys
f=sys.argv[1]
def run(*a):return subprocess.run(['fdtget',*a],capture_output=True,text=True)
def prop(path,key):
 r=run('-t','s',f,path,key)
 if r.returncode:raise RuntimeError('Missing '+path+'/'+key)
 return r.stdout.strip()
c='/bus@0/i2c@3180000';mux=c+'/i2c-mux@70';p=mux+'/i2c@1/imx415_a@1a'
assert prop('/', 'afh02-camera-topology')=='j26-u92-ch1'
assert prop(c,'status')=='okay'
assert prop(mux,'status')=='okay'
assert prop(mux,'compatible')=='nxp,pca9548'
assert run('-t','x',f,mux,'reg').stdout.strip()=='70'
assert prop(c+'/imx415_a@1a','status')=='disabled'
for q in (c+'/i2c-mux@74','/bus@0/cam_i2cmux'):assert prop(q,'status')=='disabled'
assert prop(p,'status')=='okay'
assert prop(p,'compatible')=='nvidia,imx415'
assert prop(p+'/mode0','num_lanes')=='2'
assert prop(p+'/mode0','line_length')=='5280'
assert prop(p+'/mode0','tegra_sinterface')=='serial_d'
assert prop('/tegra-camera-platform/modules/module0/drivernode0','sysfs-device-tree')=='/sys/firmware/devicetree/base'+p
assert 'i2c-mux,deselect-on-exit' in run('-p',f,mux).stdout.split()
assert 'i2c-mux,deselect-on-exit' in run('-p',f,mux+'/i2c@1').stdout.split(), 'Missing NVIDIA camera channel marker'
active=[]
def walk(path,enabled=True):
 s=run('-t','s',f,path,'status');enabled=enabled and (s.returncode!=0 or s.stdout.strip() in ('okay','ok'))
 if not enabled:return
 cs=run('-t','s',f,path,'compatible').stdout.split()
 if 'nvidia,imx415' in cs:active.append(path)
 for child in run('-l',f,path).stdout.split():walk(path.rstrip('/')+'/'+child,enabled)
walk('/')
assert active==[p], 'Unexpected active sensors: '+str(active)
print('PASS: U92 enabled, J26 channel1 unique active IMX415, direct path disabled, timing and Argus path match.')
