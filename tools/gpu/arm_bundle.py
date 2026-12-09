"""Shared ARMv7 GLD compiler; invoked only by tools/run-nexus7.sh."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


SOURCES = (
    'userland/tegra30-gpu/Tegra30GLDPlugin.cpp',
    'userland/tegra30-gpu/Tegra30GLDObjects.cpp',
    'userland/tegra30-gpu/Tegra30GLDImage.cpp',
    'userland/tegra30-gpu/Tegra30GLDPixelFormat.cpp',
    'userland/tegra30-gpu/Tegra30GLDPP.cpp',
    'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Tegra30VPE.cpp',
    'userland/tegra30-gpu/Tegra30GLDVertex.cpp',
    'userland/tegra30-gpu/Tegra30GLDVertexData.cpp',
    'userland/tegra30-gpu/Tegra30GLDRaster.cpp',
    'userland/tegra30-gpu/Tegra30GLDFragment.cpp',
    'userland/tegra30-gpu/Tegra30GLDShader.cpp',
    'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Tegra30GPUProgram.cpp',
    'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Tegra30GR3DProgram.cpp',
    'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Tegra30RenderProgram.cpp',
    'userland/tegra30-gpu/Tegra30GLDTransport.cpp',
    'userland/tegra30-gpu/Tegra30GLDProgramTransport.cpp',
    'userland/tegra30-gpu/Tegra30GLDProgramBatchTransport.cpp',
    'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Tegra30GraphicsRequest.cpp',
)


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def build(root, output):
    root, output = Path(root).resolve(), Path(output).resolve()
    output.mkdir(parents=True, exist_ok=True)
    receipt = output / 'arm-bundle-build.json'
    receipt.unlink(missing_ok=True)
    deps = Path(os.environ.get('NEXUS7_DEPS', '/home/xxiao/Projects/Project_iOS2ARM/build'))
    sdk = Path(os.environ.get('NEXUS7_USER_SDK', str(deps / 'sdk/iPhoneOS12.4.kernel.sdk')))
    headers = sdk / 'System/Library/Frameworks/Kernel.framework/Versions/A/Headers'
    if not (sdk / 'usr/include/stdint.h').is_file() or not headers.is_dir():
        raise RuntimeError('Missing ARM32 user bundle SDK: ' + str(sdk))
    nm = Path(os.environ.get('NEXUS7_CCTOOLS', str(deps / 'toolchain/bin'))) / 'arm-apple-darwin11-nm'
    graphics = root / 'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30'
    userland = root / 'userland/tegra30-gpu'
    # Pin headers too: a concurrent source edit must not silently produce a
    # mixed bundle. Objects belong to this invocation's temporary directory.
    inputs = set(root / name for name in SOURCES)
    for directory in (graphics, userland, graphics.parent / 'LCD'):
        inputs.update(directory.glob('*.h'))
    inputs.add(userland / 'Tegra30GLDPlugin.Info.plist')
    before = {str(p.relative_to(root)): sha(p) for p in sorted(inputs)}
    with tempfile.TemporaryDirectory(prefix='arm-bundle-', dir=output) as temporary:
        stage = Path(temporary)
        objects = []
        for name in SOURCES:
            obj = stage / (Path(name).stem + '.o')
            # The wire encoder uses an explicit NEON zero-line reduction.
            # Keep its scalar prefix/tail checks out of SLP's lane-extraction
            # lowering; other sources retain normal vectorization.
            flags = ['-fno-slp-vectorize'] if name.endswith(('/Tegra30GLDProgramTransport.cpp','/Tegra30GLDProgramBatchTransport.cpp')) else []
            subprocess.run([str(root / 'tools/linux/clang-armv7'), '-isysroot', str(sdk),
                '-miphoneos-version-min=6.1', '-I', str(headers), '-I', str(graphics),
                '-I', str(userland), '-O2', '-fno-strict-aliasing', *flags,
                '-fPIC', '-fno-exceptions', '-fno-rtti', '-c',
                str(root / name), '-o', str(obj)], check=True)
            objects.append(str(obj))
        bundle = stage / 'Tegra30GLDriver.bundle'
        bundle.mkdir()
        executable = bundle / 'Tegra30GLDriver'
        subprocess.run([str(root / 'tools/linux/ld-armv7'), '-arch', 'armv7',
            '-iphoneos_version_min', '6.1', '-bundle', '-undefined', 'dynamic_lookup',
            *objects, '-o', str(executable)], check=True)
        shutil.copy2(userland / 'Tegra30GLDPlugin.Info.plist', bundle / 'Info.plist')
        listing = subprocess.run([str(nm), str(executable)], check=True,
                                 capture_output=True, text=True).stdout
        exports = set(re.findall(r' T (_gld[A-Za-z0-9]+)$', listing, re.M))
        header = (userland / 'Tegra30GLDABI.h').read_text()
        expected = {'_' + name for name in re.findall(r'"(gld[A-Za-z0-9]+)"', header)}
        expected.update(('_gldInitializeLibrary', '_gldTerminateLibrary'))
        if len(expected) != 124 or exports != expected:
            raise RuntimeError('GLD export set differs from the 122-entry native table plus lifecycle')
        if before != {name: sha(root / name) for name in before}:
            raise RuntimeError('GLD inputs changed during compilation')
        result = {'compiled': True, 'native_or_hardware_executed': False,
                  'source_sha256': before, 'bundle_sha256': sha(executable),
                  'bundle_info_sha256': sha(bundle / 'Info.plist'),
                  'export_count': len(exports), 'minimum_ios': '6.1'}
        destination = output / bundle.name
        if destination.exists():
            shutil.rmtree(destination)
        shutil.move(str(bundle), destination)
        (output / 'Tegra30GLDriver.exports.txt').write_text(listing)
        receipt.write_text(json.dumps(result, indent=2) + '\n')
    print('ARMv7 GLD bundle:', destination, flush=True)
    return result

