"""Focused GLD checks and U-Boot installation through run-nexus7.sh."""
from pathlib import Path
import datetime
import hashlib
import importlib
import json
import os
import plistlib
import subprocess
import sys
from arm_bundle import SOURCES


def sha(data):
    return hashlib.sha256(data).hexdigest()


def check(root):
    root=Path(root).resolve()
    graphics=root/'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30'
    output=root/'build/gpu-analysis/gld-focused-check'
    output.mkdir(parents=True,exist_ok=True)
    sources=[root/p for p in SOURCES if not p.endswith('/Tegra30GR3DProgram.cpp')]
    sources += [graphics/'Tegra30SurfaceResources.cpp',graphics/'Analysis/gld_plugin.cpp']
    binary=output/'gld-plugin-test'
    subprocess.run([os.environ.get('HOST_CXX','clang++'),'-std=c++98','-O1','-g',
        '-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-pthread',
        '-I'+str(root/'userland/tegra30-gpu'),'-I'+str(graphics),
        '-I'+str(root/'tools/gpu'),'-I'+str(graphics/'Analysis/Mocks'),
        *map(str,sources),'-o',str(binary)],check=True)
    subprocess.run([str(binary),str(output/'lifecycle.json'),
                    str(root/'tools/gpu/fixtures/pipeline-cache')],check=True)
    subprocess.run([str(binary),'--cpu-client-image',
                    str(root/'tools/gpu/fixtures/ca-client-storage')],check=True)


def install(root,source):
    root=Path(root).resolve();source=Path(source).resolve()
    receipt=json.loads((source/'arm-bundle-build.json').read_text())
    bundle=source/'Tegra30GLDriver.bundle'
    files=[(bundle/'Tegra30GLDriver','Tegra30GLDriver','755','bundle_sha256'),
           (bundle/'Info.plist','Info.plist','644','bundle_info_sha256')]
    if not receipt.get('compiled') or receipt['export_count']!=124:
        raise RuntimeError('GLD build receipt is incomplete')
    for path,_,_,key in files:
        if sha(path.read_bytes())!=receipt[key]:raise RuntimeError('GLD file changed after compilation: '+str(path))
    sys.path.insert(0,str(root/'tools'))
    setup=importlib.import_module('setup-userland')
    mobilefb=importlib.import_module('mobilefb')
    if (setup.OUT/'active-console.json').exists():
        raise RuntimeError('Release the native UART owner and reboot to U-Boot before installing')
    stamp=datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ')
    output=root/'build/gpu-analysis/gld-live-install'/stamp
    output.mkdir(parents=True)
    destination='/System/Library/Extensions/Tegra30GLDriver.bundle/'
    records={}
    with setup.ums() as partition:
        vol=lambda *args:setup.volume(partition,*args)
        version=plistlib.loads(vol('cat','/System/Library/CoreServices/SystemVersion.plist'))
        if version['ProductBuildVersion']!='10B329':raise RuntimeError('GLD targets native10B329')
        originals={name:vol('cat',destination+name)for _,name,_,_ in files}
        for name,data in originals.items():(output/name).write_bytes(data)
        catalog=mobilefb.catalog_backup(partition,[destination+name for _,name,_,_ in files])
        for path,name,mode,key in files:
            data=path.read_bytes()
            if data!=originals[name]:vol('add',path,destination+name)
            vol('chmod',mode,destination+name);vol('chown','0:0',destination+name)
            first=vol('cat',destination+name);second=vol('cat',destination+name)
            if first!=data or second!=data:raise RuntimeError('GLD readback mismatch: '+name)
            records[name]={'before_sha256':sha(originals[name]),'after_sha256':sha(data),
                           'changed':data!=originals[name],'two_readbacks_verified':True}
            print('Verified '+destination+name,flush=True)
    result={'source':str(source),'source_receipt_sha256':sha((source/'arm-bundle-build.json').read_bytes()),
            'files':records,'catalog':catalog,'only_bundle_files_written':True,'native_test_pending':True}
    (output/'installed.json').write_text(json.dumps(result,indent=2)+'\n')
    print('GLD installation record: '+str(output/'installed.json'),flush=True)
    return result
