#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
# Existing local cross tools; override to relocate the toolchain.
deps=${NEXUS7_DEPS:-/home/xxiao/Projects/Project_iOS2ARM/build}
tools=${NEXUS7_CCTOOLS:-$deps/toolchain/bin}
mig=${NEXUS7_MIG:-$root/build/host-mig}
helpers="$root/tools/linux"
obj=${NEXUS7_OBJROOT:-$root/build/obj-nexus7}
build_out=${NEXUS7_BUILD_ROOT:-$root/build}
mkdir -p "$build_out"
export NEXUS7_CCTOOLS="$tools"
jobs=${JOBS:-8}
uart=${NEXUS7_UART_PHYS:-0x70006300}
abi_default=${NEXUS7_ABI_DEFAULT:-13}
[[ $abi_default == 13 || $abi_default == 14 ]] || {
    echo 'NEXUS7_ABI_DEFAULT must be 13 (iOS 6) or 14 (iOS 7)' >&2; exit 2;
}
[[ $uart == 0x70006000 || $uart == 0x70006300 ]] || {
    echo 'NEXUS7_UART_PHYS must be 0x70006000 (UARTA) or 0x70006300 (UARTD)' >&2; exit 1;
}
[[ -x "$mig/libexec/migcom" ]] || "$root/tools/bootstrap-host-mig.sh"
for path in "$tools/arm-apple-darwin11-ld" "$tools/arm-apple-darwin11-nm" \
    "$deps/deps/unifdef/usr/bin/unifdef" "$deps/deps/tcsh/usr/bin/tcsh"; do
    [[ -x "$path" ]] || { echo "Missing build prerequisite: $path" >&2; exit 1; }
done
if [[ $# == 0 ]]; then set -- all; fi
log="$build_out/build.log"
target="$obj/DEVELOPMENT_ARM_TEGRA30_NEXUS7"

# Make does not track command-line flag changes. Refuse to reuse unknown or
# differently configured objects; selecting a fresh OBJROOT is non-destructive.
mkdir -p "$obj"
signature="$obj/nexus7-uart.txt"
compiler_signature="$obj/nexus7-compiler.sha256"
abi_signature="$obj/nexus7-user-abi-default.txt"
if [[ -d "$target" && $(cat "$abi_signature" 2>/dev/null || echo 13) != "$abi_default" ]]; then
    echo 'Default user ABI changed: choose a fresh NEXUS7_OBJROOT to rebuild all objects' >&2; exit 1
fi
printf '%s\n' "$abi_default" > "$abi_signature"
compiler_hash=$(sha256sum "$helpers/clang-armv7" | cut -d ' ' -f 1)
if [[ -d "$target" ]] && { [[ ! -f "$compiler_signature" ]] || [[ $(cat "$compiler_signature") != "$compiler_hash" ]]; }; then
    echo 'Compiler wrapper changed or is unknown: choose a fresh NEXUS7_OBJROOT to rebuild all objects' >&2; exit 1
fi
if [[ -f "$signature" ]]; then
    [[ $(cat "$signature") == "$uart" ]] || {
        echo 'UART changed: choose a fresh NEXUS7_OBJROOT to rebuild all objects' >&2; exit 1;
    }
elif [[ -d "$target" ]]; then
    echo 'Existing OBJROOT has no UART signature: choose a fresh NEXUS7_OBJROOT' >&2; exit 1
fi
printf '%s\n' "$uart" > "$signature"
printf '%s\n' "$compiler_hash" > "$compiler_signature"

# config regenerates Makefiles without making existing objects depend on their
# new IDENT flags. Recompile a component when its conf selection changes.
python3 - "$root/xnu" "$target" <<'PYCONF'
from pathlib import Path
import hashlib, sys
source, target = map(Path, sys.argv[1:])
for conf in sorted(source.glob('*/conf')):
    inputs = sorted(p for p in conf.iterdir()
                    if p.is_file() and p.name.startswith(('MASTER', 'files', 'Makefile')))
    digest = hashlib.sha256()
    for path in inputs:
        digest.update(path.name.encode() + b'\0' + path.read_bytes())
    signature = digest.hexdigest()
    component = target / conf.parent.name
    stamp = component / 'nexus7-conf.sha256'
    generated = component / 'DEVELOPMENT/Makefile'
    # A matching signature cannot repair an older cached doconf input copy.
    # In particular, the historical osfmk rule omitted the SoC MASTER dependency.
    selected = ('MASTER', 'MASTER.arm', 'MASTER.arm.tegra30_nexus7',
                'Makefile.template', 'Makefile.arm', 'files', 'files.arm')
    stale_copy = generated.exists() and any(
        (conf / name).is_file() and
        (not (component / 'conf' / name).is_file() or
         (conf / name).read_bytes() != (component / 'conf' / name).read_bytes())
        for name in selected)
    if stamp.exists() and stamp.read_text().strip() == signature and not stale_copy:
        continue
    # Force doconf to recopy every prerequisite, even if the source's timestamp
    # predates a generated Makefile from a newer but stale build.
    generated.unlink(missing_ok=True)
    count = 0
    for path in component.rglob('*'):
        if path.is_file() and path.suffix in ('.o', '.cpo', '.po', '.d', '.d~'):
            path.unlink()
            count += 1
    component.mkdir(parents=True, exist_ok=True)
    stamp.write_text(signature + '\n')
    if count:
        print('Conf selection changed: rebuilding', conf.parent.name, count, 'outputs', flush=True)
PYCONF

# Regenerate only objects whose pre-migration dependencies point at GLD files
# now outside the kernel tree. Keep all unrelated incremental dependencies.
python3 - "$root" "$target/iokit/DEVELOPMENT" <<'PYDEP'
from pathlib import Path
import re, sys
root, directory = map(Path, sys.argv[1:])
makedep = directory / 'Makedep'
if makedep.is_file():
    prefix = str(root / 'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Tegra30GLD')
    lines = makedep.read_text().splitlines(keepends=True)
    stale = set()
    for line in lines:
        if line.startswith('#') or ': ' not in line:
            continue
        name, dependency = line.rstrip().split(': ', 1)
        if dependency.startswith(prefix) and not Path(dependency).exists():
            if not re.fullmatch(r'Tegra30[A-Za-z0-9_]+[.]cpo', name):
                raise ValueError('Unexpected owner of migrated GLD dependency: ' + name)
            stale.add(name)
    if stale:
        makedep.write_text(''.join(line for line in lines
            if line.split(':', 1)[0] not in stale and
            line.rstrip() not in {'# Dependencies for File: ' + name + ':' for name in stale}))
        for name in stale:
            obj = directory / name
            for path in (obj, obj.with_suffix('.d'), obj.with_suffix('.d~')):
                path.unlink(missing_ok=True)
        print('Regenerating migrated GLD dependencies for %d kernel objects' % len(stale), flush=True)
PYDEP

# Source restores can preserve timestamps older than the objects. Make alone
# cannot detect them; compare the contents of its recorded dependencies too.
python3 "$helpers/check-input-cache.py" "$target"

export PATH="$deps/deps/tcsh/usr/bin:$helpers:$PATH"
# doconf is an upstream tcsh script with an absolute /bin/tcsh shebang.
# Use a build-local copy so the source tree stays portable.
mkdir -p "$build_out/setup"
sed '1c#!/usr/bin/env tcsh' "$root/xnu/SETUP/config/doconf" > "$build_out/setup/doconf"
chmod +x "$build_out/setup/doconf"
sed 's|arch=`/usr/sbin/arch`|arch=armv7|' "$mig/bin/mig" > "$build_out/setup/mig"
chmod +x "$build_out/setup/mig"
make -C "$root/xnu" -j"${JOBS:-8}" \
 MACHINE_FLAGS_TEGRA30_NEXUS7="-DCONFIG_EMBEDDED=1 -DNO_KEXTD=1 -DNEXUS7_UART_PHYS=$uart -DARM_USER_DARWIN_DEFAULT=$abi_default" \
 TARGET_CONFIGS="DEVELOPMENT ARM TEGRA30_NEXUS7" ARCH_CONFIGS=ARM MACHINE_CONFIG=TEGRA30_NEXUS7 MAKEJOBS="-j$jobs" \
 XCRUN="$helpers/xcrun" SDKROOT=/ SDKROOT_RESOLVED=/ HOST_SDKROOT=/ \
 CC="$helpers/clang-armv7" CXX="$helpers/clang-armv7" MIGCC="$helpers/clang-armv7" \
 LD="$helpers/ld-armv7" AS="$tools/arm-apple-darwin11-as" \
 MIG="$build_out/setup/mig" MIGCOM="$mig/libexec/migcom" \
 STRIP="$tools/arm-apple-darwin11-strip" LIPO="$tools/arm-apple-darwin11-lipo" \
 LIBTOOL="$tools/arm-apple-darwin11-libtool" NM="$tools/arm-apple-darwin11-nm" \
 NMEDIT="$tools/arm-apple-darwin11-nmedit" \
 UNIFDEF="$deps/deps/unifdef/usr/bin/unifdef" \
 HOST_CC="$helpers/host-cc" HOST_FLEX=/usr/bin/flex HOST_BISON=/usr/bin/bison \
 HOST_CODESIGN=/usr/bin/true NEWVERS="$root/xnu/config/newvers.pl" \
 SEG_HACK="$helpers/setsegname" KEXT_CREATE_SYMBOL_SET=/usr/bin/false DOCONF="$build_out/setup/doconf" \
 OBJROOT="$obj" DSTROOT="$build_out/dst" SYMROOT="$build_out/sym" \
 BUILD_LTO=0 NO_DTRACE_SYMS=YES BUILD_WERROR=0 LD_KERNEL_LIBS= CONFIG_SUBDIRS_ARM= \
 "$@" 2>&1 | tee "$log"
python3 "$root/tools/verify-kernel.py" "$target/mach_kernel.sys" \
    --nm "$tools/arm-apple-darwin11-nm" --filelist "$target/link.filelist" \
    --log "$log" --output "$build_out/verification.json"
python3 "$helpers/check-input-cache.py" "$target" --commit
mkdir -p "$build_out/output"
cp "$target/mach_kernel" "$build_out/output/mach_kernel"
cp "$target/mach_kernel.sys" "$build_out/output/mach_kernel.sys"
cp "$build_out/verification.json" "$build_out/output/verification.json"
sha256sum "$build_out/output/mach_kernel" "$build_out/output/mach_kernel.sys" > "$build_out/output/SHA256SUMS"
printf '{"uart_phys":"%s","platform":"TEGRA30_NEXUS7","user_darwin_default":%s}\n' "$uart" "$abi_default" > "$build_out/output/build-config.json"
