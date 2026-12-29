"""Validate the application directory, including the actual shipping binaries."""
from pathlib import Path
import hashlib, json, subprocess, sys
app=Path(sys.argv[1])
ref=Path(sys.argv[2]) if len(sys.argv)>2 else None
def check(ok,reason):
    if not ok: raise SystemExit(reason)
def inspect(path):
    with path.open('rb') as src:
        check(src.read(4)!=b'\x7fELF',f'{path}: intermediate ELF in distribution directory')
    info=subprocess.check_output(['build/host/ps5-native-tool','self','--inspect','--file',str(path)],text=True)
    values=dict(line.split(': ',1) for line in info.splitlines() if ': ' in line)
    check(values['integrity']=='valid' and values['container']=='signed, plaintext',f'{path}: invalid package')
    return {k:values[k] for k in ('container','program type','authority','app version','firmware version')}
for name in ['eboot.bin','sce_module/libc.prx']:
    info=inspect(app/name)
    if ref: check(info==inspect(ref/name),name+' packaging differs from reference')
check((app/'sce_module/libc.prx').read_bytes()==Path('runtime/libc.prx').read_bytes(),'Different runtime')
if ref:
    for name in ('sce_sys/param.json','sce_module/libc.prx','sce_sys/icon0.png','assets/fonts/font_reg.ttf'):
        check((app/name).read_bytes()==(ref/name).read_bytes(),'Reference mismatch: '+name)
for base in ('assets','sce_sys'):
    for path in Path(base).rglob('*'):
        if path.is_file() and not path.name.endswith('-source.png'):
            check((app/path).read_bytes()==path.read_bytes(),f'Incorrect asset {path}')
check(json.loads((app/'sce_sys/param.json').read_bytes())['titleId']=='PPSA99500','Unexpected title ID')
print('Package OK',hashlib.sha256((app/'eboot.bin').read_bytes()).hexdigest())
