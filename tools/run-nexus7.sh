#!/usr/bin/env bash
# Single rootfs/build/package/test entry point.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
export NEXUS7_UART_PHYS=0x70006000
export NEXUS7_SERIAL=${NEXUS7_SERIAL:-015d483b881bee16}
export NEXUS7_OBJROOT=${NEXUS7_OBJROOT:-$root/build/obj-nexus7-uarta}
out="$root/build/nexus7-run"
export NEXUS7_PORT=${NEXUS7_PORT:-/dev/serial/by-id/usb-FTDI_FT232R_USB_UART_A5069RR4-if00-port0}
port="$NEXUS7_PORT"
attempts=${NEXUS7_ATTEMPTS:-1}
mkdir -p "$out"
action=${1:-test}
user_darwin=${NEXUS7_USER_DARWIN:-${NEXUS7_ABI_DEFAULT:-13}}
memory_mib=${NEXUS7_MEMORY_MIB:-1024}
[[ $user_darwin == 13 || $user_darwin == 14 ]] || {
    echo 'NEXUS7_USER_DARWIN must be 13 or 14' >&2; exit 2;
}
case "$action" in
    keystore-check|keystore-build|keystore-provision)
        python3 "$root/tools/keystore.py" "$action" "${@:2}"
        exit 0
        ;;
    activation-build|activation-check|activation-install|activation-restore|activation-test)
        activation_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$activation_python" ]] || activation_python=python3
        "$activation_python" "$root/tools/activation.py" "$action" "${@:2}"
        exit 0
        ;;
    gpu-snapshot-check)
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        "$graphics_python" "$root/tools/tests/test-lcd-snapshot.py"
        exit 0
        ;;
    abi-analyze|abi-check|abi-payload|abi-linked-check|abi-build|abi-audit)
        abi_python=${NEXUS7_ABI_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$abi_python" ]] || abi_python=python3
        [[ $# == 1 ]] || { echo "Usage: $0 $action" >&2; exit 2; }
        "$abi_python" "$root/tools/ios_abi.py" "$action"
        exit 0
        ;;
    gpu-fragment-oracle-check)
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        "$graphics_python" - "$root" "${@:2}" <<'PYORACLE'
from pathlib import Path
import json,sys
root=Path(sys.argv[1]);sys.path.insert(0,str(root/'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Analysis'))
from verify_apple_transport import fragment_evidence,masked_clear_fragment
if sys.argv[2:] not in ([],['--regenerate'],['--clear-mask']):raise ValueError('gpu-fragment-oracle-check accepts --regenerate or --clear-mask')
if sys.argv[2:]==['--clear-mask']:
    out=root/'build/gpu-analysis/current-userland';original=(out/'shader-clear-fragment.stage.bin').read_bytes()
    for mask in range(15):masked_clear_fragment(out,original,mask)
    print(json.dumps({'masks':15,'exact_binary_color_pairs_per_mask':128,'production_transform_matches_pinned_assembler':True,'hardware_tested':False},indent=2))
else:print(json.dumps(fragment_evidence(root/'build/gpu-analysis',regenerate=bool(sys.argv[2:])),indent=2))
PYORACLE
        exit 0
        ;;
    gpu-uboot-console)
        python3 - "$root" "${@:2}" <<'PYUBOOTCONSOLE'
from pathlib import Path
import sys
root=Path(sys.argv[1]);sys.path.insert(0,str(root/'tools/gpu'))
from device_debug import uboot_console
if len(sys.argv)!=3:raise ValueError("Usage: tools/run-nexus7.sh gpu-uboot-console 'command'")
uboot_console(root,sys.argv[2])
PYUBOOTCONSOLE
        exit 0
        ;;
    gpu-board-inspect)
        python3 - "$root" <<'PYBOARD'
from pathlib import Path
import sys
root=Path(sys.argv[1]);sys.path.insert(0,str(root/'tools/gpu'))
from device_debug import inspect_board_power
inspect_board_power(root)
PYBOARD
        exit 0
        ;;
    gpu-vertex-window-check)
        python3 - "$root" <<'PYVERTEXWINDOW'
from pathlib import Path
import sys
root=Path(sys.argv[1]);sys.path.insert(0,str(root/'tools/gpu'))
from program_batch import vertex_window_check
vertex_window_check(root)
PYVERTEXWINDOW
        exit 0
        ;;
    gpu-batch-check|gpu-batch-payload|gpu-batch-test)
        python3 - "$root" "$action" "${@:2}" <<'PYBATCH'
from pathlib import Path
import sys
root=Path(sys.argv[1]);sys.path.insert(0,str(root/'tools/gpu'))
from program_batch import check,build_payload,run_payload
if sys.argv[2] in ('gpu-batch-payload','gpu-batch-test'):
    sys.path.insert(0,str(root/'tools'))
    import mobilefb
    mobilefb.payload()
    if sys.argv[2]=='gpu-batch-test':
        if set(sys.argv[3:])-{'--installed','--queued','--large','--packed','--registered'}:raise ValueError('gpu-batch-test accepts --installed, --queued, --large, --packed and --registered')
        run_payload(root,queued='--queued' in sys.argv[3:],large='--large' in sys.argv[3:],packed='--packed' in sys.argv[3:],registered='--registered' in sys.argv[3:])
    else:
        if len(sys.argv)!=3:raise ValueError('gpu-batch-payload takes no arguments')
        build_payload(root)
else:
    if len(sys.argv)>4:raise ValueError('gpu-batch-check accepts one optional fixture path')
    check(root,sys.argv[3] if len(sys.argv)==4 else None)
PYBATCH
        exit 0
        ;;
    gpu-startup-capture)
        python3 - "$root" <<'PYSTARTUP'
from pathlib import Path
import sys
root=Path(sys.argv[1]);sys.path.insert(0,str(root/'tools/gpu'))
from startup_capture import capture
capture(root)
PYSTARTUP
        exit 0
        ;;
    gpu-eagl-record-check)
        [[ $# == 2 ]] || { echo "Usage: $0 gpu-eagl-record-check <retained native lifecycle JSON>" >&2; exit 2; }
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        "$graphics_python" - "$root" "$2" <<'PYRECORD'
from pathlib import Path
import json,sys
sys.path.insert(0,str(Path(sys.argv[1])/'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Analysis'))
from eagl_object_lifecycle import verify_native
record=json.loads(Path(sys.argv[2]).read_text())
services=list(record['native_registry_service_rights'])
assert len(services)==1
verify_native(record,quartz=True,service=int(services[0],16))
print('PASS: retained native lifecycle evidence; no new ARM execution or hardware test')
PYRECORD
        exit 0
        ;;
    gpu-wire-check)
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        "$graphics_python" "$root/tools/gpu/program_wire.py"
        exit 0
        ;;
    gpu-vpe-check)
        vpe_sources="$root/xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30"
        vpe_output="$root/build/gpu-analysis/vpe-focused"
        mkdir -p "$vpe_output"
        "${HOST_CXX:-clang++}" -std=c++98 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
            "$vpe_sources/Tegra30VPE.cpp" "$vpe_sources/Analysis/vpe_encode.cpp" \
            -o "$vpe_output/vpe-encode-test"
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        "$graphics_python" - "$vpe_sources/Analysis" "$vpe_output" <<'PYVPE'
from pathlib import Path
import sys
sys.path.insert(0,sys.argv[1])
from verify_apple_transport import vpe_evidence
vpe_evidence(Path(sys.argv[2]))
PYVPE
        exit 0
        ;;
    gpu-program-check)
        [[ $# == 2 ]] || { echo "Usage: $0 gpu-program-check <shader fixture prefix>" >&2; exit 2; }
        program_tools=${NEXUS7_GPU_HOST_TOOLS:-$root/build/gpu-analysis}
        program_output="$program_tools/program-focused/$(basename "$2")"
        mkdir -p "$program_output"
        "$program_tools/shader-compile-test" --upload "$2-vertex.stage.bin" "$2-fragment.stage.bin" \
            "$2-vertex.uniform-bindings.bin" "$2-fragment.uniform-bindings.bin" "$program_output/upload.bin"
        "$program_tools/program-quad-test" "$2-vertex.stage.bin" "$2-fragment.stage.bin" \
            "$2-vertex.uniform-bindings.bin" "$2-fragment.uniform-bindings.bin" \
            "$program_output/upload.bin" "$program_output/quad.bin"
        for program_test in graphics-imports-test render-queue-test gld-transport-test; do
            "$program_tools/$program_test" --program "$2-vertex.stage.bin" "$2-fragment.stage.bin" \
                "$2-vertex.uniform-bindings.bin" "$2-fragment.uniform-bindings.bin"
        done
        exit 0
        ;;
    memory-inspect)
        mkdir -p "$root/build/memory"
        python3 "$root/tools/uboot-xnu.py" inspect-memory --port "$port" --interrupt \
            --log "$root/build/memory/uboot-inspection.log"
        exit 0
        ;;
    memory-check)
        python3 "$root/tools/tests/test-arm-boot-memory.py"
        python3 "$root/tools/tests/test-arm-hibernate.py"
        python3 "$root/tools/tests/test-arm-pmap-valid-page.py"
        python3 "$root/tools/tests/test-arm-pmap-cache-sync.py"
        python3 "$root/tools/tests/test-arm-pmap-cache-attributes.py"
        python3 "$root/tools/tests/test-vm-contiguous-free-list.py"
        python3 "$root/tools/tests/test-arm-pmap-enter.py"
        python3 "$root/tools/test-xnu-shim.py" \
            --kernel "${NEXUS7_MEMORY_TEST_KERNEL:-$root/build/gpu-device/candidate/kernel/output/mach_kernel.sys}"
        exit 0
        ;;
    memory-pmap-linked-check)
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        export ARM_KERNEL="${ARM_KERNEL:-$root/build/gpu-device/candidate/objects/DEVELOPMENT_ARM_TEGRA30_NEXUS7/mach_kernel.sys}"
        "$graphics_python" "$root/tools/tests/test-arm-pmap-extract-linked.py"
        "$graphics_python" "$root/tools/tests/test-arm-pmap-map-linked.py"
        "$graphics_python" "$root/tools/tests/test-arm-pmap-map-block-linked.py"
        exit 0
        ;;
    memory-linked-check)
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        ARM_KERNEL="$root/build/gpu-device/candidate/objects/DEVELOPMENT_ARM_TEGRA30_NEXUS7/mach_kernel.sys" \
            "$graphics_python" "$root/tools/tests/test-arm-memory-linked.py"
        exit 0
        ;;
    gpu-cache-linked-check)
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        "$graphics_python" "$root/tools/tests/test-buffer-cache.py"
        "$graphics_python" "$root/tools/tests/test-arm-cache-ranges.py" --objroot "$root/build/gpu-device/candidate/objects"
        "$graphics_python" "$root/tools/tests/test-arm-cache-all.py" --objroot "$root/build/gpu-device/candidate/objects"
        exit 0
        ;;
    gpu-ssh-install|gpu-ssh-start|gpu-ssh|gpu-console)
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        "$graphics_python" - "$root" "$action" "${@:2}" <<'PYSSH'
from pathlib import Path
import sys
root=Path(sys.argv[1]);sys.path.insert(0,str(root/'tools/gpu'))
from usb_ssh import install,start,run
if sys.argv[2]=='gpu-console':
    if len(sys.argv)!=4:raise ValueError("Usage: tools/run-nexus7.sh gpu-console 'shell command'")
    import importlib
    sys.path.insert(0,str(root/'tools'))
    from screen_capture import execute
    log=root/'build/gpu-analysis/console-command.log'
    log.parent.mkdir(parents=True,exist_ok=True)
    data=execute(importlib.import_module('setup-userland'),[sys.argv[3]],log)
    print(data.decode(errors='replace'),end='')
    import re
    setup=importlib.import_module('setup-userland')
    if setup.is_reboot_command(sys.argv[3]):
        if not setup.U.PROMPT.search(data):raise RuntimeError('Reboot did not reach U-Boot: '+str(log))
    else:
        statuses=re.findall(rb'N7_SETUP_DONE_\d+ status=(\d+)(?:[\r\n]|$)',data)
        if not statuses or statuses[-1]!=b'0':raise RuntimeError('Console command did not confirm success: '+str(log))
elif sys.argv[2]=='gpu-ssh-install':install(root)
elif sys.argv[2]=='gpu-ssh-start':start(root)
else:
    arguments=sys.argv[3:];source=None
    if arguments[:1]==['--stdin-file']:
        if len(arguments)!=3:raise ValueError("Usage: tools/run-nexus7.sh gpu-ssh --stdin-file path 'shell command'")
        source=Path(arguments[1]).resolve(strict=True);arguments=arguments[2:]
    if len(arguments)>1:raise ValueError("Usage: tools/run-nexus7.sh gpu-ssh [--stdin-file path] 'shell command'")
    run(root,arguments[0] if arguments else 'printf "N7_USB_SSH_OK\\n"',stdin_file=source)
PYSSH
        exit 0
        ;;
    gpu-screen-wake|gpu-display-profile)
        python3 - "$root" "$action" "${@:2}" <<'PYWAKE'
from pathlib import Path
import sys
root=Path(sys.argv[1]);sys.path.insert(0,str(root/'tools/gpu'))
from display_sync import wake,profile
(wake if sys.argv[2]=='gpu-screen-wake' else profile)(root,sys.argv[3:])
PYWAKE
        exit 0
        ;;
    gpu-display-check|gpu-display-build|gpu-display-audit)
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        "$graphics_python" - "$root" "$action" <<'PYDISPLAY'
from pathlib import Path
import sys
root=Path(sys.argv[1]);sys.path.insert(0,str(root/'tools/gpu'))
if sys.argv[2]=='gpu-display-audit':
    from framework_audit import audit
    audit(root)
else:
    from display_sync import check
    check(root)
    import subprocess
    subprocess.run([sys.executable,str(root/'tools/tests/test-lcd-snapshot.py')],check=True)
    subprocess.run([sys.executable,str(root/'tools/tests/test-lcd-composite.py')],check=True)
    if sys.argv[2]=='gpu-display-build':
        from device_build import build
        build(root)
PYDISPLAY
        exit 0
        ;;
    power-analyze|power-check|power-build|power-probe-build|power-linked-check)
        python3 "$root/tools/power.py" "$action" "${@:2}"
        exit 0
        ;;
    gpu-ui-layout-build|gpu-ui-layout-install)
        python3 - "$root" "$action" <<'PYLAYOUT'
from pathlib import Path
import sys
root=Path(sys.argv[1]);sys.path.insert(0,str(root/'tools/gpu'))
from ui_layout import build,install
(build if sys.argv[2]=='gpu-ui-layout-build' else install)(root)
PYLAYOUT
        exit 0
        ;;
    gpu-ui-boot)
        if [[ ${NEXUS7_SETUP_TRANSPORT:-fastboot} != fastboot ]]; then
            echo 'gpu-ui-boot requires USB fastboot; serial upload and automatic serial fallback are disabled.' >&2
            exit 2
        fi
        export NEXUS7_SETUP_TRANSPORT=fastboot
        export NEXUS7_SETUP_BUNDLE=${NEXUS7_SETUP_BUNDLE:-$root/build/gpu-device/candidate/boot}
        export NEXUS7_SETUP_BOOT_CPUS=${NEXUS7_SETUP_BOOT_CPUS:-1}
        python3 "$root/tools/setup-userland.py" setup-test "${@:2}"
        exit 0
        ;;
    gpu-screen-capture)
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        "$graphics_python" - "$root" "${@:2}" <<'PYSCREEN'
from pathlib import Path
import sys
root=Path(sys.argv[1]);sys.path.insert(0,str(root/'tools/gpu'))
from screen_capture import capture
capture(root,sys.argv[2:])
PYSCREEN
        exit 0
        ;;
    gpu-probe-shaders)
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        "$graphics_python" - "$root" <<'PYPROBE'
from pathlib import Path
import sys
root=Path(sys.argv[1])
sys.path.insert(0,str(root/'tools/gpu'))
from probe_shaders import capture
capture(root)
PYPROBE
        exit 0
        ;;
    transport-check)
        python3 "$root/tools/tests/test-uboot-xnu.py"
        exit 0
        ;;
    buttons-analyze|buttons-check|buttons-build|buttons-probe-build|buttons-inspect|buttons-device-build|buttons-install|buttons-boot|buttons-test|buttons-read|buttons-clean)
        buttons_python=${NEXUS7_BUTTONS_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$buttons_python" ]] || buttons_python=python3
        "$buttons_python" "$root/tools/buttons.py" "$action" "${@:2}"
        exit 0
        ;;
    setup-ui-test)
        python3 "$root/tools/ui-stability.py"
        exit 0
        ;;
    audio-analyze|audio-check|audio-build|audio-payload|audio-device-build|audio-current-build|audio-inspect|audio-boot|audio-install|audio-test|audio-hardware-read|audio-volume-check|audio-reflash)
        audio_python=${NEXUS7_AUDIO_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$audio_python" ]] || audio_python=python3
        "$audio_python" "$root/tools/audio.py" "$action" "${@:2}"
        exit 0
        ;;
    wifi-analyze|wifi-fetch|wifi-payload|wifi-check|wifi-build|wifi-device-build|wifi-probe-build)
        wifi_python=${WIFI_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$wifi_python" ]] || wifi_python=python3
        "$wifi_python" "$root/tools/wifi.py" "$action" "${@:2}"
        exit 0
        ;;
    battery-analyze|battery-check|battery-build|battery-probe-build)
        python3 "$root/tools/battery.py" "$action" "${@:2}"
        exit 0
        ;;
    gyro-analyze|gyro-check|gyro-audit|gyro-build|gyro-probe-build)
        gyro_python=${NEXUS7_GYRO_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$gyro_python" ]] || gyro_python=python3
        "$gyro_python" "$root/tools/gyro.py" "$action" "${@:2}"
        exit 0
        ;;
    touch-analyze|touch-check|touch-audit|touch-build|touch-probe-build)
        touch_python=${NEXUS7_TOUCH_PYTHON:-python3}
        if [[ $action == touch-audit && -z ${NEXUS7_TOUCH_PYTHON:-} ]]; then
            touch_python="$root/../analysis/iphone5-7.1.2/venv/bin/python"
            [[ -x "$touch_python" ]] || touch_python=python3
        fi
        "$touch_python" "$root/tools/touch.py" "$action" "${@:2}"
        exit 0
        ;;
    usb-analyze|usb-check|usb-build|usb-probe-build|usb-probe-install|usb-identity-install|usb-inspect|usb-device-build|usb-boot|usb-host-check|usb-service-check|usb-ptp-check|usb-test|usb-idevice-check)
        usb_python=${NEXUS7_USB_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$usb_python" ]] || usb_python=python3
        "$usb_python" "$root/tools/usb.py" "$action" "${@:2}"
        exit 0
        ;;
    mobilefb-check|mobilefb-build|mobilefb-install|mobilefb-test|mobilefb-boot|mobilefb-reboot)
        python3 "$root/tools/mobilefb.py" "$action"
        exit 0
        ;;
    gpu-surface-copy-check)
        python3 - "$root" <<'PYSURFACECOPY'
from pathlib import Path
import sys
root=Path(sys.argv[1]);sys.path.insert(0,str(root/'tools/gpu'))
from surface_copy_check import check
check(root)
PYSURFACECOPY
        exit 0
        ;;
    gpu-surface-check|gpu-surface-build)
        python3 - "$root" <<'PY'
from pathlib import Path
import sys
root=Path(sys.argv[1])
sys.path.insert(0,str(root/'tools/gpu'))
from surface_port_check import check
check(root)
PY
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        "$graphics_python" "$root/xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Analysis/firmware_interfaces.py" \
            --root "$root" --out "$root/build/gpu-analysis/current-userland" \
            --host-tools "$root/build/gpu-analysis" --surface-only
        if [[ $action == gpu-surface-build ]]; then
            export NEXUS7_OBJROOT=${NEXUS7_GRAPHICS_OBJROOT:-$root/build/obj-nexus7-graphics}
            export NEXUS7_BUILD_ROOT="$root/build/graphics-offline"
            mkdir -p "$NEXUS7_BUILD_ROOT"
            "$root/tools/build-nexus7.sh" > "$NEXUS7_BUILD_ROOT/build-console.log" 2>&1
            echo "Offline IOSurface kernel: $NEXUS7_BUILD_ROOT/output/mach_kernel"
        fi
        exit 0
        ;;
    lcd-analyze|lcd-check|lcd-build|lcd-test|lcd-inspect)
        lcd_python=${NEXUS7_LCD_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$lcd_python" ]] || lcd_python=python3
        "$lcd_python" "$root/tools/lcd.py" "$action"
        exit 0
        ;;
    setup-inspect|setup-build|setup-install|setup-test|setup-command|setup-stop|setup-reference|setup-collect|setup-clean|setup-reboot|setup-retry-migration|setup-default-services|setup-volume-check|setup-volume-repair|setup-payload-install|setup-restore-migration-cache|setup-profile-install|setup-debugger-reboot|setup-gpu-trace)
        python3 "$root/tools/setup-userland.py" "$action" "${@:2}"
        exit 0
        ;;
    gpu-window-check)
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        "$graphics_python" "$root/xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Analysis/firmware_interfaces.py" \
            --root "$root" --out "$root/build/gpu-analysis/current-userland" \
            --host-tools "$root/build/gpu-analysis" --window-only
        exit 0
        ;;
    gpu-eagl-plan|gpu-eagl-overlay)
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        "$graphics_python" - "$root" "$action" <<'PY'
from pathlib import Path
import sys
root=Path(sys.argv[1])
sys.path.insert(0,str(root/'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Analysis'))
if sys.argv[2]=='gpu-eagl-overlay':
    from eagl_cache_overlay import prepare
else:
    from eagl_color_bootstrap import prepare
prepare(root,root/'build/gpu-analysis/tegra-userland')
PY
        exit 0
        ;;
    gpu-device-payload|gpu-device-install|gpu-device-reset|gpu-device-ram-check|gpu-device-usb-check|gpu-device-usb-upload-check|gpu-device-usb-recover|gpu-device-usb-fix|gpu-device-usb-reset-fix|gpu-device-uboot-build|gpu-device-uboot-boot|gpu-device-uboot-package|gpu-device-uboot-flash)
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        "$graphics_python" - "$root" "$action" <<'PYHARDWARE'
from pathlib import Path
import sys
root=Path(sys.argv[1])
sys.path.insert(0,str(root/'tools/gpu'))
from device_debug import payload,install,reboot_bootloader,check_ram,check_usb_reads,check_usb_upload,recover_usb,fix_uboot_bot,fix_uboot_reset,build_uboot_usb,boot_uboot_usb,package_uboot_usb,flash_uboot_usb
{'gpu-device-payload':payload,'gpu-device-install':install,'gpu-device-reset':reboot_bootloader,
 'gpu-device-ram-check':check_ram,'gpu-device-usb-check':check_usb_reads,
 'gpu-device-usb-upload-check':check_usb_upload,
 'gpu-device-usb-recover':recover_usb,
 'gpu-device-usb-fix':fix_uboot_bot,'gpu-device-usb-reset-fix':fix_uboot_reset,
 'gpu-device-uboot-build':build_uboot_usb,
 'gpu-device-uboot-boot':boot_uboot_usb,
 'gpu-device-uboot-package':package_uboot_usb,'gpu-device-uboot-flash':flash_uboot_usb}[sys.argv[2]](root)
PYHARDWARE
        exit 0
        ;;
    gpu-gld-check|gpu-gld-install)
        python3 - "$root" "$action" "${@:2}" <<'PYGLDDEVICE'
from pathlib import Path
import sys
root=Path(sys.argv[1]).resolve()
sys.path.insert(0,str(root/'tools/gpu'))
from gld_device import check,install
if sys.argv[2]=='gpu-gld-check' and len(sys.argv)==3:
    check(root)
elif sys.argv[2]=='gpu-gld-install' and len(sys.argv)==4:
    install(root,sys.argv[3])
else:
    raise ValueError('Use gpu-gld-check or gpu-gld-install build/output-directory')
PYGLDDEVICE
        exit 0
        ;;
    gpu-gld-build)
        [[ $# == 2 ]] || { echo 'Usage: tools/run-nexus7.sh gpu-gld-build build/output-directory' >&2; exit 2; }
        python3 - "$root" "$2" <<'PYGLDBUILD'
from pathlib import Path
import sys
root=Path(sys.argv[1]).resolve()
output=Path(sys.argv[2]).resolve()
output.relative_to(root/'build')
sys.path.insert(0,str(root/'tools/gpu'))
from arm_bundle import build
build(root,output)
PYGLDBUILD
        exit 0
        ;;
    gpu-device-build)
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        "$graphics_python" - "$root" "${@:2}" <<'PYDEVICE'
from pathlib import Path
import sys
root=Path(sys.argv[1])
sys.path.insert(0,str(root/'tools/gpu'))
from device_build import build
args=sys.argv[2:]
if args and (len(args)!=2 or args[0]!='--reuse-kernel'):
    raise ValueError('Usage: tools/run-nexus7.sh gpu-device-build [--reuse-kernel archive-directory]')
build(root,args[1] if args else None)
PYDEVICE
        exit 0
        ;;
    gpu-inspect)
        python3 - "$root" "$port" <<'PY'
from pathlib import Path
import datetime, importlib, json, re, sys, time
root,port=Path(sys.argv[1]),sys.argv[2]
sys.path.insert(0,str(root/'tools'))
u=importlib.import_module('uboot-xnu')
out=root/'build/gpu-device'/datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ-inspect')
out.mkdir(parents=True,exist_ok=False)
with (out/'serial.log').open('wb') as log:
    c=importlib.import_module('setup-userland').Console(port,log)
    try:
        data=c.read(1);c.write(b'\r')
        end=time.monotonic()+5
        while time.monotonic()<end:
            data+=c.read(0.2)
            if u.PROMPT.search(data) or b'nexus7# ' in data:break
        print(data.decode(errors='replace'),flush=True)
        if u.PROMPT.search(data):
            mode='uboot'
            for command in ('version','bdinfo','printenv bootcmd bootdelay boot_targets','mmc list','part list mmc 0'):
                print(c.command(command).decode(errors='replace'),flush=True)
            # Capture the cold GPU handoff inputs without changing clocks,
            # resets, channels or the live display configuration.
            for address,count in ((0x60006004,1),(0x60006010,1),(0x60006050,1),
                                  (0x600060a0,1),(0x60006358,3),(0x7000e438,1),
                                  (0x7000f010,4),(0x7000f200,2),(0x7000f238,19),
                                  (0x50003080,8)):
                print(c.command(f'md.l {address:x} {count:x}').decode(errors='replace'),flush=True)
            for channel in range(8):
                base=0x50000000+channel*0x4000
                for offset,count in ((0,1),(0x14,5)):
                    print(c.command(f'md.l {base+offset:x} {count:x}').decode(errors='replace'),flush=True)
        elif b'nexus7# ' in data:
            mode='userland'
            for command in ('uname -a','cat /System/Library/CoreServices/SystemVersion.plist',
                            'ps -ax','ls /System/Library/LaunchDaemons',
                            '/usr/sbin/ioreg -r -c IOAcceleratorES -l'):
                c.line(command);reply=b'';end=time.monotonic()+15
                while time.monotonic()<end:
                    reply+=c.read(0.2)
                    if re.search(rb'(?:^|[\r\n])nexus7# $',reply):break
                print(reply.decode(errors='replace'),flush=True)
                if not re.search(rb'(?:^|[\r\n])nexus7# $',reply):
                    raise RuntimeError('Userland command did not return to its prompt')
        else:
            raise RuntimeError('No recognized console prompt; inspect serial.log before changing device state')
        (out/'results.json').write_text(json.dumps({'mode':mode,'port':port,
            'device_files_modified':False,'serial_log':str(out/'serial.log')},indent=2)+'\n')
        print('GPU device inspection:',out,flush=True)
    finally:c.close()
PY
        exit 0
        ;;
    smp-check|smp-build|smp-setup-build|smp-test|smp-clean)
        python3 "$root/tools/smp.py" "$action"
        exit 0
        ;;
    watchdog-check|watchdog-offline-build|watchdog-build|watchdog-test|watchdog-clean)
        python3 "$root/tools/watchdog.py" "$action"
        exit 0
        ;;
    userland-build|userland-test|userland-clean|userland-report)
        userland_out="$root/build/userland"
        mkdir -p "$userland_out"
        if [[ $action == userland-clean ]]; then
            python3 "$root/tools/storage-workload.py" remove --kind userland \
                --out "$userland_out/workload" --port "$port"
            exit 0
        fi
        if [[ $action != userland-report ]]; then
            "$root/tools/build-nexus7.sh" > "$userland_out/build-console.log" 2>&1
            SHIM_PLATFORM=nexus7 SHIM_UART_PHYS=$NEXUS7_UART_PHYS SHIM_OUT="$userland_out/shim" \
                "$root/tools/build-xnu-shim.sh"
            python3 "$root/tools/storage-workload.py" build --kind userland --out "$userland_out/workload"
        fi
        python3 - "$root" "$userland_out" "$port" "$action" "$NEXUS7_OBJROOT" "$attempts" <<'PY'
from pathlib import Path
import hashlib, json, os, subprocess, sys
root,out,port,action,obj,attempts=sys.argv[1:]
root,out,obj=Path(root),Path(out),Path(obj)
attempts=int(attempts)
watchdog=int(os.environ.get('NEXUS7_WATCHDOG_SECONDS','45'))
if not 1<=attempts<=10 or not 1<=watchdog<=255: raise ValueError('invalid attempts/watchdog')
def run(*argv,**kw): return subprocess.run([str(a) for a in argv],check=True,**kw)
def workload(action):
    run(sys.executable,root/'tools/storage-workload.py',action,'--kind','userland',
        '--out',out/'workload','--port',port)
kernel=obj/'DEVELOPMENT_ARM_TEGRA30_NEXUS7/mach_kernel'
cases=[]
memories=[int(v) for v in os.environ.get('NEXUS7_USERLAND_MEMORY_MIB','128').split(',')]
if not memories or len(set(memories))!=len(memories) or any(m not in (64,128) for m in memories):
    raise ValueError('NEXUS7_USERLAND_MEMORY_MIB must list distinct values from 64,128')
for memory in memories:
    directory=out/str(memory); directory.mkdir(exist_ok=True)
    bootargs='debug=0x8 keepsyms=1 serial=1 rd=disk0s2 init=/usr/libexec/nexus7-userland-probe nexus7_user_darwin=13 n7g=0'
    if action!='userland-report': run(sys.executable,root/'tools/package-xnu-boot.py','--kernel',kernel,
        '--shim',out/'shim/xnu-shim.bin','--kernel-uart','UARTA',
        '--memory-mib',memory,'--bootargs',bootargs,'--out',directory/'bundle')
    cases.append((memory,directory))
if action=='userland-build':
    print('Userland bundles:',out); raise SystemExit(0)
if not (root/'build/rootfs/installed.json').is_file(): raise RuntimeError('Installed rootfs required')
if action=='userland-report' and (out/'workload/workload-installed.json').exists():
    raise RuntimeError('Workload is still installed; finish the test or run userland-clean first')
(out/'results.json').unlink(missing_ok=True)
results=[]
try:
    if action!='userland-report': workload('install')
    for memory,directory in cases:
        if action=='userland-report':
            previous=json.loads((directory/'results.json').read_text())
            assert previous['memory_mib']==memory, 'Memory configuration changed'
            assert hashlib.sha256((directory/'serial.log').read_bytes()).hexdigest()==previous['serial_sha256'], 'Serial evidence changed'
            assert json.loads((directory/'bundle/manifest.json').read_text())['files']==previous['files'], 'Bundle evidence changed'
            attempts=previous['attempts']; status=0 if previous['checks']['transport_completed'] else 1
        else:
            (directory/'serial.log').write_text('')
            (directory/'results.json').unlink(missing_ok=True)
            print(f'Testing original launchd, {memory} MiB, {attempts} boots',flush=True)
            with (directory/'hardware.log').open('w') as log:
                completed=subprocess.run([sys.executable,str(root/'tools/uboot-xnu.py'),'debug',
                '--bundle',str(directory/'bundle'),'--port',port,'--interrupt',
                '--transport','fastboot','--force-upload','--attempts',str(attempts),
                '--watchdog-seconds',str(watchdog),'--log',str(directory/'serial.log')],
                    stdout=log,stderr=subprocess.STDOUT)
            status=completed.returncode
        serial=(directory/'serial.log').read_text(errors='replace')
        hardware=(directory/'hardware.log').read_text(errors='replace')
        checks={
            'transport_completed':status==0,
            'fastboot_uploaded':'through fastboot to RAM only' in hardware,
            'watchdog_recovered':serial.count('Reset cause: WATCHDOG')==attempts,
            'root_mounted':serial.count('BSD root: disk0s2')==attempts,
            'static_pid1':serial.count('[userland] pid=1\n')==attempts,
            'cpu_query':serial.count('[userland] query_cpu=1\n')==attempts,
            'subtype_query':serial.count('[userland] query_subtype=1\n')==attempts,
            'hardware_armv7':serial.count('[userland] subtype=9\n')==attempts,
            'root_writable':serial.count('[userland] remount_rw=0\n')==attempts,
            'launchd_attempted':serial.count('[userland] exec=/sbin/launchd\n')==attempts,
            'launchd_rejected_ebadarch':serial.count('[userland] exec_errno=-86\n')==attempts,
            'no_panic':not any(s in serial for s in ('panic(cpu','Fatal exception:','Debugger called:')),
        }
        for path in ('/sbin/launchd','/usr/lib/dyld','/usr/sbin/notifyd','/usr/sbin/syslogd','/usr/libexec/xpcd'):
            checks[path+'_armv7s']=serial.count(f'[userland] image={path} bytes=28 macho=1 cpu=12 subtype=11\n')==attempts
        manifest=json.loads((directory/'bundle/manifest.json').read_text())
        early_panic=serial.count('assertion failed: m_total(MC_BIGCL) == 0 && m_minlimit(MC_BIGCL) != 0')==attempts and '[userland] pid=' not in serial
        transport_ok=all(checks[k] for k in ('transport_completed','fastboot_uploaded','watchdog_recovered'))
        result={'assessment_complete':all(checks.values()) or (transport_ok and early_panic),
                'stop_reason':'mbuf initialization assertion before PID 1' if early_panic else
                              'launchd EBADARCH' if checks['launchd_rejected_ebadarch'] else 'undetermined',
                'memory_mib':memory,'attempts':attempts,
                'checks':checks,'launchd_exec_succeeded':False if checks['launchd_rejected_ebadarch'] else None,
                'daemon_startup':'not reached: kernel initialization panic' if early_panic else
                                 'not reached: PID 1 exec rejected' if checks['launchd_rejected_ebadarch'] else 'undetermined',
                'files':manifest['files'],'serial_sha256':hashlib.sha256((directory/'serial.log').read_bytes()).hexdigest()}
        (directory/'results.json').write_text(json.dumps(result,indent=2)+'\n')
        results.append(result)
        print(json.dumps(result,indent=2),flush=True)
finally:
    if action!='userland-report': workload('remove')
audit=json.loads((out/'workload/installed-rootfs-audit.json').read_text())
result={'assessment_complete':all(r['assessment_complete'] for r in results),
        'transport':'real Nexus7 / U-Boot / fastboot stage+continue / UART',
        'results':results,'installed_rootfs':audit,
        'workload_removed':not (out/'workload/workload-installed.json').exists(),
        'cleanup':json.loads((out/'workload/cleanup.json').read_text()),
        'conclusion':[{ 'memory_mib':r['memory_mib'],'stop_reason':r['stop_reason']} for r in results]}
(out/'results.json').write_text(json.dumps(result,indent=2)+'\n')
if not result['assessment_complete']: raise SystemExit('Userland assessment incomplete; inspect per-case logs')
print('Userland boundary verified; temporary workload removed:',out/'results.json')
PY
        exit 0
        ;;
    cpu-check|cpu-build|cpu-test|cpu-clean)
        python3 "$root/tools/cpu-platform.py" "$action"
        exit 0
        ;;
    storage-clean)
        # Recover only workload files whose ownership/hash was recorded by us.
        while IFS= read -r -d '' state; do
            python3 "$root/tools/storage-workload.py" remove --out "$(dirname "$state")" --port "$port"
        done < <(find "$root/build" -path '*/workload/workload-installed.json' -print0)
        exit 0
        ;;
    gpu-analyze|gpu-build|gpu-interfaces|gpu-kernel-check|gpu-host-check|gpu-eagl-check|gpu-cpu-image-check|gpu-legacy-check)
        if [[ $action == gpu-build ]]; then
            graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
            [[ -x "$graphics_python" ]] || graphics_python=python3
            "$graphics_python" - "$root" <<'PY'
from pathlib import Path
import sys
root=Path(sys.argv[1])
sys.path.insert(0,str(root/'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Analysis'))
from eagl_cache_overlay import build_start
build_start(root,root/'build/gpu-analysis/tegra-userland')
PY
        fi
        graphics_sources="$root/xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30"
        gld_sources="$root/userland/tegra30-gpu"
        python3 - "$root" <<'PY'
from pathlib import Path
import sys
root=Path(sys.argv[1])
sys.path.insert(0,str(root/'tools/gpu'))
from surface_port_check import check
check(root)
PY
        mkdir -p "$root/build/gpu-analysis"
        "${HOST_CXX:-clang++}" -std=c++98 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
            "$root/tools/tests/tegra30-l2.cpp" -o "$root/build/gpu-analysis/tegra30-l2-test"
        "$root/build/gpu-analysis/tegra30-l2-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$graphics_sources/Analysis/gld_frame_scratch.cpp" \
            -o "$root/build/gpu-analysis/gld-frame-scratch-test"
        "$root/build/gpu-analysis/gld-frame-scratch-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$graphics_sources/Tegra30MC.cpp" \
            "$graphics_sources/Tegra30DMA.cpp" "$graphics_sources/Tegra30SMMUDomain.cpp" \
            "$graphics_sources/Analysis/mc_plan.cpp" -o "$root/build/gpu-analysis/mc-plan-test"
        "$root/build/gpu-analysis/mc-plan-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$graphics_sources/Tegra30DMA.cpp" \
            "$graphics_sources/Tegra30SMMUDomain.cpp" "$graphics_sources/Analysis/smmu_domain.cpp" \
            -o "$root/build/gpu-analysis/smmu-domain-test"
        "$root/build/gpu-analysis/smmu-domain-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$graphics_sources/Tegra30DMA.cpp" \
            "$graphics_sources/Analysis/dma_policy.cpp" -o "$root/build/gpu-analysis/dma-policy-test"
        "$root/build/gpu-analysis/dma-policy-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$graphics_sources/Tegra30Host1x.cpp" \
            "$graphics_sources/Tegra30GR3D.cpp" \
            "$graphics_sources/Analysis/host1x_transport.cpp" \
            -o "$root/build/gpu-analysis/host1x-transport-test"
        "$root/build/gpu-analysis/host1x-transport-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$graphics_sources/Tegra30GPUControl.cpp" \
            "$graphics_sources/Tegra30MCSharedOwnership.cpp" \
            "$graphics_sources/Tegra30MC.cpp" "$graphics_sources/Tegra30SMMUDomain.cpp" \
            "$graphics_sources/Tegra30DMA.cpp" "$graphics_sources/Tegra30Host1x.cpp" \
            "$graphics_sources/Tegra30GR3D.cpp" "$graphics_sources/Analysis/gpu_control.cpp" \
            -o "$root/build/gpu-analysis/gpu-control-test"
        "$root/build/gpu-analysis/gpu-control-test" "$root/build/gpu-analysis/gpu-control-results.json"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$graphics_sources/Tegra30GR3D.cpp" \
            "$graphics_sources/Analysis/gr3d_quad.cpp" \
            -o "$root/build/gpu-analysis/gr3d-quad-test"
        "$root/build/gpu-analysis/gr3d-quad-test" "$root/build/gpu-analysis/gr3d-copy.bin"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$graphics_sources/Tegra30GR3DProgram.cpp" \
            "$graphics_sources/Tegra30ProgramChannel.cpp" "$graphics_sources/Tegra30GR3D.cpp" \
            "$graphics_sources/Tegra30GPUProgram.cpp" "$graphics_sources/Tegra30VPE.cpp" \
            "$graphics_sources/Tegra30Host1x.cpp" "$graphics_sources/Tegra30GraphicsResources.cpp" \
            "$graphics_sources/Tegra30RenderProgram.cpp" \
            "$gld_sources/Tegra30GLDShader.cpp" "$gld_sources/Tegra30GLDVertex.cpp" \
            "$gld_sources/Tegra30GLDFragment.cpp" "$gld_sources/Tegra30GLDPP.cpp" \
            "$graphics_sources/Analysis/program_quad.cpp" -o "$root/build/gpu-analysis/program-quad-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$graphics_sources/Tegra30GraphicsResources.cpp" \
            "$graphics_sources/Analysis/graphics_resources.cpp" \
            -o "$root/build/gpu-analysis/graphics-resources-test"
        "$root/build/gpu-analysis/graphics-resources-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined -I "$graphics_sources/Analysis/Mocks" \
            "$graphics_sources/Tegra30GraphicsImports.cpp" "$graphics_sources/Tegra30GraphicsResources.cpp" \
            "$graphics_sources/Tegra30ProgramImports.cpp" "$graphics_sources/Tegra30ProgramChannel.cpp" \
            "$graphics_sources/Tegra30GR3DProgram.cpp" "$graphics_sources/Tegra30GR3D.cpp" \
            "$graphics_sources/Tegra30GPUProgram.cpp" "$graphics_sources/Tegra30VPE.cpp" \
            "$graphics_sources/Tegra30Host1x.cpp" \
            "$graphics_sources/Tegra30IOVA.cpp" \
            "$graphics_sources/Tegra30SMMUDomain.cpp" "$graphics_sources/Tegra30DMA.cpp" \
            "$graphics_sources/Analysis/graphics_imports.cpp" \
            -o "$root/build/gpu-analysis/graphics-imports-test"
        "$root/build/gpu-analysis/graphics-imports-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined -I "$graphics_sources/Analysis/Mocks" \
            "$graphics_sources/Tegra30RenderQueue.cpp" "$graphics_sources/Tegra30ProgramQueue.cpp" \
            "$graphics_sources/Tegra30ProgramInput.cpp" "$gld_sources/Tegra30GLDVertexData.cpp" \
            "$gld_sources/Tegra30GLDShader.cpp" "$gld_sources/Tegra30GLDPP.cpp" \
            "$gld_sources/Tegra30GLDVertex.cpp" "$gld_sources/Tegra30GLDFragment.cpp" \
            "$graphics_sources/Tegra30RenderProgram.cpp" "$graphics_sources/Tegra30GPUProgram.cpp" \
            "$graphics_sources/Tegra30VPE.cpp" "$graphics_sources/Tegra30GR3DProgram.cpp" \
            "$graphics_sources/Tegra30ProgramChannel.cpp" "$graphics_sources/Tegra30ProgramImports.cpp" \
            "$graphics_sources/Tegra30GraphicsImports.cpp" "$graphics_sources/Tegra30DisplaySnapshot.cpp" \
            "$graphics_sources/Tegra30SurfaceResources.cpp" \
            "$graphics_sources/Tegra30GraphicsResources.cpp" "$graphics_sources/Tegra30IOVA.cpp" \
            "$graphics_sources/Tegra30Host1x.cpp" "$graphics_sources/Tegra30GR3D.cpp" \
            "$graphics_sources/Tegra30MC.cpp" "$graphics_sources/Tegra30SMMUDomain.cpp" \
            "$graphics_sources/Tegra30DMA.cpp" "$graphics_sources/Analysis/render_queue.cpp" \
            -o "$root/build/gpu-analysis/render-queue-test"
        "$root/build/gpu-analysis/render-queue-test" "$root/build/gpu-analysis/render-queue-results.json"
        if [[ $action == gpu-kernel-check ]]; then
            python3 - "$root" <<'PYKERNEL'
from pathlib import Path
import sys
root=Path(sys.argv[1]);sys.path.insert(0,str(root/'tools/gpu'))
from display_sync import program_input_checks
program_input_checks(root)
PYKERNEL
            exit 0
        fi
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$graphics_sources/Tegra30IOVA.cpp" \
            "$graphics_sources/Analysis/iova.cpp" -o "$root/build/gpu-analysis/iova-test"
        "$root/build/gpu-analysis/iova-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$graphics_sources/Tegra30GraphicsRequest.cpp" \
            "$graphics_sources/Analysis/graphics_request.cpp" \
            -o "$root/build/gpu-analysis/graphics-request-test"
        "$root/build/gpu-analysis/graphics-request-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined -I "$graphics_sources/Analysis/Mocks" \
            "$graphics_sources/Tegra30DataBuffers.cpp" "$graphics_sources/Tegra30GraphicsRequest.cpp" \
            "$graphics_sources/Analysis/data_buffers.cpp" -o "$root/build/gpu-analysis/data-buffers-test"
        "$root/build/gpu-analysis/data-buffers-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$graphics_sources/Tegra30GraphicsUser.cpp" \
            "$graphics_sources/Tegra30GR3D.cpp" "$graphics_sources/Analysis/graphics_user.cpp" \
            -o "$root/build/gpu-analysis/graphics-user-test"
        "$root/build/gpu-analysis/graphics-user-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -I "$root/tools/gpu" -I "$graphics_sources/Analysis/Mocks" -fsanitize=address,undefined -pthread "$gld_sources/Tegra30GLDPlugin.cpp" \
            "$graphics_sources/Tegra30SurfaceResources.cpp" \
            "$gld_sources/Tegra30GLDObjects.cpp" "$gld_sources/Tegra30GLDPixelFormat.cpp" \
            "$gld_sources/Tegra30GLDImage.cpp" \
            "$gld_sources/Tegra30GLDTransport.cpp" \
            "$gld_sources/Tegra30GLDProgramTransport.cpp" "$gld_sources/Tegra30GLDProgramBatchTransport.cpp" \
            "$graphics_sources/Tegra30RenderProgram.cpp" \
            "$graphics_sources/Tegra30GPUProgram.cpp" "$gld_sources/Tegra30GLDVertexData.cpp" \
            "$gld_sources/Tegra30GLDRaster.cpp" \
            "$graphics_sources/Tegra30GraphicsRequest.cpp" \
            "$gld_sources/Tegra30GLDShader.cpp" "$gld_sources/Tegra30GLDPP.cpp" \
            "$graphics_sources/Tegra30VPE.cpp" "$gld_sources/Tegra30GLDVertex.cpp" \
            "$gld_sources/Tegra30GLDFragment.cpp" \
            "$graphics_sources/Analysis/gld_plugin.cpp" \
            -o "$root/build/gpu-analysis/gld-plugin-test"
        "$root/build/gpu-analysis/gld-plugin-test" "$root/build/gpu-analysis/gld-lifecycle-results.json" "$root/tools/gpu/fixtures/pipeline-cache"
        "$root/build/gpu-analysis/gld-plugin-test" --cpu-client-image "$root/tools/gpu/fixtures/ca-client-storage"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$gld_sources/Tegra30GLDTransport.cpp" \
            "$gld_sources/Tegra30GLDProgramTransport.cpp" "$graphics_sources/Tegra30RenderProgram.cpp" \
            "$graphics_sources/Tegra30GPUProgram.cpp" "$graphics_sources/Tegra30VPE.cpp" \
            "$graphics_sources/Tegra30GraphicsRequest.cpp" \
            "$graphics_sources/Analysis/gld_transport.cpp" \
            -o "$root/build/gpu-analysis/gld-transport-test"
        "$root/build/gpu-analysis/gld-transport-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$gld_sources/Tegra30GLDPP.cpp" \
            "$graphics_sources/Analysis/pp_decode.cpp" \
            -o "$root/build/gpu-analysis/pp-decode-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$gld_sources/Tegra30GLDVertexData.cpp" \
            "$graphics_sources/Analysis/vertex_data.cpp" -o "$root/build/gpu-analysis/vertex-data-test"
        "$root/build/gpu-analysis/vertex-data-test" --client-constants "$root/tools/gpu/fixtures/indexed-client-constants"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror -fsanitize=address,undefined \
            "$gld_sources/Tegra30GLDRaster.cpp" "$graphics_sources/Analysis/raster_state.cpp" \
            -o "$root/build/gpu-analysis/raster-state-test"
        "$root/build/gpu-analysis/raster-state-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$graphics_sources/Tegra30VPE.cpp" \
            "$graphics_sources/Analysis/vpe_encode.cpp" \
            -o "$root/build/gpu-analysis/vpe-encode-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$gld_sources/Tegra30GLDPP.cpp" \
            "$graphics_sources/Tegra30VPE.cpp" "$gld_sources/Tegra30GLDVertex.cpp" \
            "$graphics_sources/Analysis/vertex_compile.cpp" \
            -o "$root/build/gpu-analysis/vertex-compile-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$gld_sources/Tegra30GLDPP.cpp" \
            "$gld_sources/Tegra30GLDFragment.cpp" \
            "$graphics_sources/Analysis/fragment_compile.cpp" \
            -o "$root/build/gpu-analysis/fragment-compile-test"
        "${HOST_CXX:-clang++}" -I "$gld_sources" -I "$graphics_sources" -std=c++98 -Wall -Wextra -Werror \
            -fsanitize=address,undefined "$gld_sources/Tegra30GLDShader.cpp" \
            "$graphics_sources/Tegra30GPUProgram.cpp" \
            "$gld_sources/Tegra30GLDPP.cpp" "$graphics_sources/Tegra30VPE.cpp" \
            "$gld_sources/Tegra30GLDVertex.cpp" "$gld_sources/Tegra30GLDFragment.cpp" \
            "$graphics_sources/Analysis/shader_compile.cpp" \
            -o "$root/build/gpu-analysis/shader-compile-test"
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        if [[ $action == gpu-host-check ]]; then
            exit 0
        fi
        if [[ $action == gpu-interfaces ]]; then
            "$graphics_python" "$graphics_sources/Analysis/firmware_interfaces.py" \
                --root "$root" --out "$root/build/gpu-analysis/current-userland" \
                --host-tools "$root/build/gpu-analysis"
            exit 0
        fi
        if [[ $action == gpu-build || $action == gpu-eagl-check || $action == gpu-cpu-image-check || $action == gpu-legacy-check ]]; then
            bundle_dir="$root/build/gpu-analysis/Tegra30GLDriver.bundle"
            bundle="$bundle_dir/Tegra30GLDriver"
            "$graphics_python" - "$root" <<'PYBUNDLE'
from pathlib import Path
import sys
root=Path(sys.argv[1])
sys.path.insert(0,str(root/'tools/gpu'))
from arm_bundle import build
build(root,root/'build/gpu-analysis')
PYBUNDLE
        fi
        if [[ $action == gpu-legacy-check ]]; then
            "$graphics_python" "$graphics_sources/Analysis/firmware_interfaces.py" \
                --root "$root" --out "$root/build/gpu-analysis/current-userland" \
                --host-tools "$root/build/gpu-analysis" --bundle "$bundle" --legacy-only
            exit 0
        fi
        if [[ $action == gpu-cpu-image-check ]]; then
            "$graphics_python" "$graphics_sources/Analysis/firmware_interfaces.py" \
                --root "$root" --out "$root/build/gpu-analysis/current-userland" \
                --host-tools "$root/build/gpu-analysis" --bundle "$bundle" --cpu-image-only
            "$root/build/gpu-analysis/gld-plugin-test" --cpu-images "$root/build/gpu-analysis/current-userland"
            exit 0
        fi
        if [[ $action == gpu-eagl-check ]]; then
            "$graphics_python" "$graphics_sources/Analysis/firmware_interfaces.py" \
                --root "$root" --out "$root/build/gpu-analysis/current-userland" \
                --host-tools "$root/build/gpu-analysis" --bundle "$bundle" --eagl-only
            exit 0
        fi
        graphics_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$graphics_python" ]] || graphics_python=python3
        "$graphics_python" "$root/xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Analysis/apple_graphics.py" \
            --cache "${NEXUS7_DISPLAY_CACHE:-$root/build/display-analysis/dyld_shared_cache_armv7s}" \
            --out "$root/build/gpu-analysis"
        bundle_validation=()
        if [[ $action == gpu-build ]]; then bundle_validation=(--bundle "$bundle"); fi
        shader_builtins=${NEXUS7_GLSL_BUILTINS:-$root/build/gpu-analysis/GLSLBuiltins.ES2.glpa}
        if [[ ! -f "$shader_builtins" ]]; then
            shader_hfs=${NEXUS7_HFSPLUS:-/home/xxiao/Projects/Project_5C_6/build/xpwn/hfs/hfsplus}
            shader_image="$root/build/rootfs/pristine.hfs"
            [[ -x "$shader_hfs" && -f "$shader_image" ]] || {
                echo 'Offline GLSL check needs original 10B329 GLSLBuiltins.ES2.glpa (NEXUS7_GLSL_BUILTINS) or pristine.hfs and hfsplus' >&2; exit 1;
            }
            "$shader_hfs" "$shader_image" extract \
                /System/Library/Frameworks/OpenGLES.framework/GLSLBuiltins.ES2.glpa "$shader_builtins"
        fi
        "$graphics_python" "$root/xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Analysis/verify_apple_transport.py" \
            --cache "${NEXUS7_DISPLAY_CACHE:-$root/build/display-analysis/dyld_shared_cache_armv7s}" \
            --out "$root/build/gpu-analysis" --shader-builtins "$shader_builtins" "${bundle_validation[@]}"
        "$graphics_python" "$graphics_sources/Analysis/firmware_interfaces.py" \
            --root "$root" --out "$root/build/gpu-analysis/current-userland" \
            --host-tools "$root/build/gpu-analysis" "${bundle_validation[@]}"
        if [[ $action == gpu-build ]]; then
            bundle_nm="$root/build/gpu-analysis/Tegra30GLDriver.exports.txt"
            while IFS= read -r symbol; do
                grep -q " T _$symbol$" "$bundle_nm" || {
                    echo "Missing native loader table export: $symbol" >&2; exit 1;
                }
            done < "$root/build/gpu-analysis/gld-symbols.txt"
        fi
        [[ $action != gpu-analyze ]] || exit 0
        export NEXUS7_OBJROOT=${NEXUS7_GRAPHICS_OBJROOT:-$root/build/obj-nexus7-graphics}
        export NEXUS7_BUILD_ROOT="$root/build/graphics-offline"
        mkdir -p "$NEXUS7_BUILD_ROOT"
        "$root/tools/build-nexus7.sh" > "$NEXUS7_BUILD_ROOT/build-console.log" 2>&1
        if [[ $action == gpu-build ]]; then
            "$graphics_python" - "$root" <<'PY'
from pathlib import Path
import sys
root=Path(sys.argv[1])
sys.path.insert(0,str(root/'xnu/iokit/Drivers/KernelBuiltIn/ARM/Tegra30/Analysis'))
from eagl_cache_overlay import build_finish
build_finish(root,root/'build/gpu-analysis/tegra-userland')
PY
        fi
        echo "Offline graphics kernel: $NEXUS7_BUILD_ROOT/output/mach_kernel"
        echo "GPU backend and GLD rendering plugin are still incomplete; no installation or hardware execution."
        exit 0
        ;;
    clock-check)
        python3 "$root/tools/tests/test-arm-rtclock.py"
        python3 "$root/tools/tests/test-arm-system-time.py"
        exit 0
        ;;
    clock-linked-check)
        clock_python=${NEXUS7_DELAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$clock_python" ]] || clock_python=python3
        export ARM_KERNEL=${ARM_KERNEL:-$root/build/gpu-device/candidate/kernel/output/mach_kernel.sys}
        "$clock_python" "$root/tools/tests/test-arm-timer-linked.py"
        exit 0
        ;;
    delay-check)
        delay_python=${NEXUS7_DELAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$delay_python" ]] || delay_python=python3
        "$delay_python" "$root/tools/tests/test-arm-delay-spin.py"
        exit 0
        ;;
    storage-check|storage-build|storage-test|storage-perf-build|storage-perf-test|storage-large-build|storage-large-test|delay-build|delay-test)
        delay_bootargs=
        storage_prefix=storage-hardware
        storage_init=/usr/libexec/nexus7-init
        storage_bench=0
        storage_bytes=1048576
        storage_watchdog=${NEXUS7_WATCHDOG_SECONDS:-90}
        if [[ $action == storage-perf-* ]]; then
            storage_prefix=storage-perf-hardware
            storage_init=/usr/libexec/nexus7-storage-bench
            storage_bench=1
        fi
        if [[ $action == storage-large-* ]]; then
            storage_prefix=storage-large-hardware
            storage_init=/usr/libexec/nexus7-storage-bench
            storage_bench=1
            storage_bytes=${NEXUS7_STORAGE_BYTES:-67108864}
            storage_watchdog=${NEXUS7_WATCHDOG_SECONDS:-180}
            # Exercise a full ADMA table and filesystem requests larger than
            # the controller burst in the normal large-file test.
            storage_default_largeio=1
        fi
        if [[ $action == delay-* ]]; then
            delay_python=${NEXUS7_DELAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
            [[ -x "$delay_python" ]] || delay_python=python3
            "$delay_python" "$root/tools/tests/test-arm-delay-spin.py"
            delay_bootargs=nexus7_delay_probe=1
            storage_prefix=delay-hardware
        fi
        python3 "$root/tools/tests/test-tegra30-storage.py"
        [[ $action != storage-check ]] || exit 0
        storage_single=${NEXUS7_STORAGE_SINGLE:-0}
        [[ $storage_single == 0 || $storage_single == 1 ]] || {
            echo 'NEXUS7_STORAGE_SINGLE must be 0 or 1' >&2; exit 2;
        }
        storage_mhz=${NEXUS7_STORAGE_MHZ:-52}
        [[ $storage_mhz == 6 || $storage_mhz == 12 || $storage_mhz == 24 || $storage_mhz == 48 || $storage_mhz == 52 ]] || {
            echo 'NEXUS7_STORAGE_MHZ must be 6, 12, 24, 48 or 52' >&2; exit 2;
        }
        storage_dma=${NEXUS7_STORAGE_DMA:-1}
        [[ $storage_dma == 0 || $storage_dma == 1 ]] || {
            echo 'NEXUS7_STORAGE_DMA must be 0 or 1' >&2; exit 2;
        }
        storage_direct=${NEXUS7_STORAGE_DIRECT:-1}
        storage_busyspin=${NEXUS7_STORAGE_BUSYSPIN:-1}
        storage_normaldma=${NEXUS7_STORAGE_NORMALDMA:-1}
        [[ $storage_direct =~ ^[01]$ && $storage_busyspin =~ ^[01]$ && $storage_normaldma =~ ^[01]$ ]] || {
            echo 'NEXUS7_STORAGE_DIRECT, NEXUS7_STORAGE_BUSYSPIN and NEXUS7_STORAGE_NORMALDMA must be 0 or 1' >&2; exit 2;
        }
        storage_prefix="$storage_prefix-direct-$storage_direct-spin-$storage_busyspin-normal-$storage_normaldma"
        storage_engine=${NEXUS7_STORAGE_ENGINE:-auto}
        case "$storage_engine" in
            auto) storage_selection=0; storage_expected=auto ;;
            sdma) storage_selection=1; storage_expected=SDMA ;;
            adma) storage_selection=2; storage_expected=ADMA2 ;;
            *) echo 'NEXUS7_STORAGE_ENGINE must be auto, sdma or adma' >&2; exit 2 ;;
        esac
        storage_scatter=${NEXUS7_STORAGE_SG:-1}
        [[ $storage_scatter =~ ^[01]$ ]] || exit 2
        storage_prefix="$storage_prefix-engine-$storage_engine-sg-$storage_scatter"
        storage_burst=${NEXUS7_STORAGE_BURST_KIB:-512}
        storage_largeio=${NEXUS7_STORAGE_LARGEIO:-${storage_default_largeio:-0}}
        [[ $storage_burst == 64 || $storage_burst == 256 || $storage_burst == 512 ]] && [[ $storage_largeio =~ ^[01]$ ]] || exit 2
        storage_workload_options=()
        [[ $storage_largeio == 0 ]] || storage_workload_options+=(--large-io)
        # Storage measurements must not race experimental GR3D ownership work.
        storage_burst_args="n7d=$storage_selection n7g=0"
        [[ $storage_scatter == 1 ]] || storage_burst_args+=" n7s=0"
        storage_policy_args=
        [[ $storage_direct == 1 ]] || storage_policy_args+=" nexus7_emmc_direct=$storage_direct"
        [[ $storage_busyspin == 1 ]] || storage_policy_args+=" nexus7_emmc_busyspin=$storage_busyspin"
        [[ $storage_normaldma == 1 ]] || storage_policy_args+=" nexus7_emmc_normaldma=$storage_normaldma"
        if [[ $storage_burst != 64 || $storage_largeio != 0 ]]; then
            storage_prefix="$storage_prefix-burst-$storage_burst-large-$storage_largeio"
        fi
        # Omit the normal value so hardware testing also covers driver defaults.
        [[ $storage_burst == 512 ]] || storage_burst_args+=" n7b=$storage_burst"
        storage_memory_mib=${NEXUS7_MEMORY_MIB:-128}
        [[ $storage_memory_mib == 128 ]] || {
            echo 'Current storage-test shim requires NEXUS7_MEMORY_MIB=128' >&2; exit 2;
        }
        storage_out="$root/build/$storage_prefix/mode-$storage_single/mhz-$storage_mhz/dma-$storage_dma"
        mkdir -p "$storage_out"
        rm -f "$storage_out/results.json" "$storage_out/../comparison.json"
        if [[ $storage_bench == 1 ]]; then
            storage_python=${NEXUS7_STORAGE_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
            [[ -x "$storage_python" ]] || storage_python=python3
            # Exercise the same payload's success/failure paths at 1 MiB;
            # the full configured size is checked on hardware below.
            python3 "$root/tools/storage-workload.py" build --out "$storage_out/workload-check" "${storage_workload_options[@]}"
            "$storage_python" "$root/tools/tests/test-storage-workload.py" "$storage_out/workload-check/nexus7-storage-bench" "$storage_largeio"
            python3 "$root/tools/storage-workload.py" build --out "$storage_out/workload" --bytes "$storage_bytes" "${storage_workload_options[@]}"
        fi
        storage_kernel=${NEXUS7_STORAGE_REUSE_KERNEL:-}
        if [[ -n $storage_kernel ]]; then
            [[ $storage_kernel == /* && -f $storage_kernel ]] || {
                echo 'NEXUS7_STORAGE_REUSE_KERNEL requires an existing absolute kernel path' >&2; exit 2;
            }
        else
            NEXUS7_BUILD_ROOT="$storage_out" "$root/tools/build-nexus7.sh" > "$storage_out/build-console.log" 2>&1
            storage_kernel="$NEXUS7_OBJROOT/DEVELOPMENT_ARM_TEGRA30_NEXUS7/mach_kernel"
        fi
        python3 "$root/tools/tests/test-tegra30-storage.py" --arm-object \
            "$NEXUS7_OBJROOT/DEVELOPMENT_ARM_TEGRA30_NEXUS7/iokit/DEVELOPMENT/Tegra30EMMC.cpo"
        if [[ $action == delay-* ]]; then
            "$delay_python" "$root/tools/tests/test-arm-delay-spin.py" \
                --kernel "$NEXUS7_OBJROOT/DEVELOPMENT_ARM_TEGRA30_NEXUS7/mach_kernel.sys"
        fi
        SHIM_PLATFORM=nexus7 SHIM_UART_PHYS=$NEXUS7_UART_PHYS SHIM_OUT="$storage_out/shim" \
            "$root/tools/build-xnu-shim.sh"
        python3 "$root/tools/package-xnu-boot.py" \
            --kernel "$storage_kernel" \
            --shim "$storage_out/shim/xnu-shim.bin" --kernel-uart UARTA \
            --memory-mib "$storage_memory_mib" \
            --bootargs "debug=0x8 keepsyms=1 serial=1 rd=disk0s2 init=$storage_init nexus7_user_darwin=$user_darwin nexus7_emmc_single=$storage_single nexus7_emmc_mhz=$storage_mhz nexus7_emmc_dma=$storage_dma ${storage_policy_args} nexus7_emmc_probe=1 $storage_burst_args $delay_bootargs ${NEXUS7_EXTRA_BOOTARGS:-}" \
            --out "$storage_out/bundle"
        [[ $action != storage-build && $action != delay-build && $action != storage-perf-build && $action != storage-large-build ]] || { echo "Offline bundle: $storage_out/bundle"; exit 0; }
        [[ -f "$root/build/rootfs/installed.json" ]] || {
            echo 'storage-test requires an already installed rootfs' >&2; exit 1;
        }
        if [[ $storage_bench == 1 ]]; then
            storage_installer=(python3)
            if [[ ${NEXUS7_STORAGE_ADMIN:-0} == 1 ]]; then
                storage_installer=(pkexec "$(command -v python3)")
            fi
            trap '"${storage_installer[@]}" "$root/tools/storage-workload.py" remove --out "$storage_out/workload" --port "$port"' EXIT
            "${storage_installer[@]}" "$root/tools/storage-workload.py" install --out "$storage_out/workload" --port "$port"
        fi
        : > "$storage_out/serial.log"
        storage_transport=0
        python3 "$root/tools/uboot-xnu.py" debug --bundle "$storage_out/bundle" \
            --port "$port" --interrupt --transport fastboot --force-upload --attempts "$attempts" \
            --watchdog-seconds "$storage_watchdog" \
            --log "$storage_out/serial.log" > "$storage_out/hardware.log" 2>&1 || storage_transport=$?
        if [[ $storage_bench == 1 ]]; then
            "${storage_installer[@]}" "$root/tools/storage-workload.py" remove --out "$storage_out/workload" --port "$port"
            trap - EXIT
        fi
        python3 "$root/tools/tests/test-tegra30-storage.py" --hardware-log "$storage_out/serial.log" \
            --attempts "$attempts" --single "$storage_single" --transport-status "$storage_transport" --bench "$storage_bench" --mhz "$storage_mhz" --dma "$storage_dma" --bytes "$storage_bytes" --direct "$storage_direct" --busyspin "$storage_busyspin" --normaldma "$storage_normaldma" --burst "$storage_burst" --largeio "$storage_largeio" --engine "$storage_expected" --sg "$storage_scatter"
        if [[ $action == delay-test ]]; then
            "$delay_python" "$root/tools/tests/test-arm-delay-spin.py" \
                --hardware-log "$storage_out/serial.log" --attempts "$attempts"
        fi
        exit 0
        ;;
    display-check|display-build)
        display_out="$root/build/display-offline"
        mkdir -p "$display_out"
        display_python=${NEXUS7_DISPLAY_PYTHON:-$root/../analysis/iphone5-7.1.2/venv/bin/python}
        [[ -x "$display_python" ]] || display_python=python3
        "$display_python" "$root/tools/tests/test-tegra30-display.py"
        [[ $action != display-check ]] || exit 0
        # Isolated objects and outputs: no rootfs edits, serial, fastboot or UMS.
        export NEXUS7_OBJROOT=${NEXUS7_DISPLAY_OBJROOT:-$root/build/obj-nexus7-display}
        export NEXUS7_BUILD_ROOT="$display_out"
        "$root/tools/build-nexus7.sh" > "$display_out/build-console.log" 2>&1
        SHIM_PLATFORM=nexus7 SHIM_UART_PHYS=$NEXUS7_UART_PHYS SHIM_OUT="$display_out/shim" \
            "$root/tools/build-xnu-shim.sh"
        python3 "$root/tools/package-xnu-boot.py" \
            --kernel "$NEXUS7_OBJROOT/DEVELOPMENT_ARM_TEGRA30_NEXUS7/mach_kernel" \
            --shim "$display_out/shim/xnu-shim.bin" --kernel-uart UARTA \
            --bootargs "debug=0x8 keepsyms=1 serial=1 rd=disk0s2 init=/usr/libexec/nexus7-init nexus7_display=0 nexus7_lcd=1 nexus7_mobilefb=1 ${NEXUS7_EXTRA_BOOTARGS:-}" \
            --out "$display_out/bundle"
        echo "Offline display bundle: $display_out/bundle"
        echo "Manual probe (not installed or executed): $display_out/nexus7-display-probe"
        exit 0
        ;;
    prepare|all)
        python3 "$root/tools/rootfs-nexus7.py" prepare
        [[ $action != prepare ]] || exit 0
        ;;
    flash|update|debug-tools|build|test) ;;
    *) echo "Usage: $0 [abi-analyze|abi-check|abi-payload|abi-linked-check|abi-build|abi-audit|gyro-analyze|gyro-check|gyro-audit|gyro-build|gyro-probe-build|setup-build|setup-profile-install|setup-ui-test|setup-debugger-reboot|audio-analyze|audio-check|audio-build|audio-payload|audio-device-build|audio-inspect|audio-boot|audio-install|audio-test|keystore-check|keystore-build|keystore-provision|wifi-analyze|wifi-fetch|wifi-payload|wifi-check|wifi-build|wifi-device-build|wifi-probe-build|battery-analyze|battery-check|battery-build|battery-probe-build|power-analyze|power-check|power-build|power-probe-build|power-linked-check|prepare|flash|update|debug-tools|build|test|all|userland-build|userland-test|userland-clean|userland-report|cpu-check|cpu-build|cpu-test|cpu-clean|gpu-vpe-check|gpu-wire-check|gpu-snapshot-check|gpu-cache-linked-check|gpu-display-check|gpu-display-build|gpu-display-audit|gpu-display-profile|gpu-analyze|gpu-build|gpu-interfaces|gpu-kernel-check|gpu-host-check|gpu-program-check|gpu-vertex-window-check|gpu-inspect|gpu-ui-boot|gpu-ssh-install|gpu-ssh-start|gpu-ssh|gpu-screen-wake|gpu-screen-capture|gpu-device-build|gpu-device-payload|gpu-device-install|gpu-device-reset|gpu-device-ram-check|gpu-device-usb-check|gpu-device-usb-upload-check|gpu-device-usb-recover|gpu-device-usb-fix|gpu-device-usb-reset-fix|gpu-device-uboot-build|gpu-device-uboot-boot|gpu-device-uboot-package|gpu-eagl-plan|gpu-eagl-overlay|gpu-eagl-check|gpu-eagl-record-check|gpu-cpu-image-check|gpu-legacy-check|gpu-window-check|gpu-surface-check|gpu-surface-build|display-check|display-build|lcd-analyze|lcd-check|lcd-build|lcd-test|lcd-inspect|mobilefb-check|mobilefb-build|mobilefb-install|mobilefb-test|mobilefb-boot|mobilefb-reboot|storage-clean|storage-check|storage-build|storage-test|storage-perf-build|storage-perf-test|storage-large-build|storage-large-test|clock-check|clock-linked-check|delay-check|delay-build|delay-test|smp-check|smp-build|smp-setup-build|smp-test|smp-clean|watchdog-check|watchdog-offline-build|watchdog-build|watchdog-test|watchdog-clean]" >&2; exit 2 ;;
esac
if [[ $action == update || $action == debug-tools ]]; then
    python3 "$root/tools/rootfs-nexus7.py" "$action" --port "$port"
    exit 0
fi
if [[ $action == flash || $action == all ]]; then
    install_action=install
    [[ ${NEXUS7_FLASH_TRANSPORT:-fastboot} != fastboot ]] || install_action=install-fastboot
    python3 "$root/tools/rootfs-nexus7.py" "$install_action" \
        --ums-device "${NEXUS7_UMS_DEVICE:-/dev/sda}" --port "$port"
    [[ $action != flash ]] || exit 0
fi
if [[ $action != build ]]; then
    python3 - "$root/build/rootfs" <<'PY'
from pathlib import Path
import hashlib, json, os, sys
out=Path(sys.argv[1])
installed=json.loads((out/'installed.json').read_text())
prepared=json.loads((out/'manifest.json').read_text())
assert installed['readback_verified'] and not installed.get('file_update_pending'), 'Incomplete rootfs update'
assert installed.get('image_sha256',installed.get('base_image_sha256'))==prepared['sha256'], 'Flash the prepared rootfs first'
if 'file_update' in installed:
    overlay=installed['file_update']
    assert overlay['readback_verified']
    for name,expected in ([] if os.environ.get('NEXUS7_USE_INSTALLED_PAYLOAD')=='1' else overlay['payload_source_sha256'].items()):
        assert hashlib.sha256((out.parents[1]/'tools/payload'/name).read_bytes()).hexdigest()==expected, 'Run update after changing payload sources'
    for path,record in ([] if os.environ.get('NEXUS7_USE_INSTALLED_PAYLOAD')=='1' else overlay['files'].items()):
        assert record['readback_verified']
        assert hashlib.sha256(Path(record.get('source',out/Path(path).name)).read_bytes()).hexdigest()==record['sha256'], 'Run update after changing payload files'
assert prepared['product']=='iPad2,5' and installed['ipsw_sha256']==prepared['ipsw_sha256'], 'Wrong installed firmware'
PY
    rm -f "$out/results.json"
fi
for check in test-arm-pmap-enter.py test-arm-pmap-cache-sync.py \
             test-arm-commpage-sharing.py test-arm-vfp-undef.py \
             test-arm-abort-metadata.py test-arm-asid-lifecycle.py test-ipc-kernel-message-copy.py; do
    python3 "$root/tools/tests/$check"
done
"$root/tools/build-nexus7.sh" > "$out/build.log" 2>&1
SHIM_PLATFORM=nexus7 SHIM_UART_PHYS=$NEXUS7_UART_PHYS SHIM_OUT="$out/shim" \
    "$root/tools/build-xnu-shim.sh"
python3 "$root/tools/test-xnu-shim.py" \
    --kernel "$NEXUS7_OBJROOT/DEVELOPMENT_ARM_TEGRA30_NEXUS7/mach_kernel"
python3 "$root/tools/package-xnu-boot.py" \
    --kernel "$NEXUS7_OBJROOT/DEVELOPMENT_ARM_TEGRA30_NEXUS7/mach_kernel" \
    --shim "$out/shim/xnu-shim.bin" --kernel-uart UARTA \
    --memory-mib "$memory_mib" \
    --bootargs "-v debug=0x8 keepsyms=1 serial=6 rd=disk0s2 init=/usr/libexec/nexus7-init nexus7_user_darwin=$user_darwin launchctl_enforce_codesign=0 ${NEXUS7_EXTRA_BOOTARGS:-}" --out "$out/bundle"
[[ $action != build ]] || exit 0
: > "$out/serial.log"
transport_status=0
console_args=()
[[ ${NEXUS7_CONSOLE_TEST:-1} != 1 ]] || console_args=(--console-test)
console_commands="${NEXUS7_CONSOLE_COMMANDS:-$out/console-commands.json}"
printf '[]\n' > "$console_commands"
console_args+=(--console-commands "$console_commands")
python3 "$root/tools/uboot-xnu.py" debug "${console_args[@]}" --bundle "$out/bundle" \
    --port "$port" --interrupt --transport fastboot --force-upload --attempts "$attempts" \
    --watchdog-seconds "${NEXUS7_WATCHDOG_SECONDS:-30}" \
    --log "$out/serial.log" 2>&1 | tee "$out/hardware.log" || transport_status=$?
python3 - "$out" "$attempts" "$transport_status" <<'PY'
from pathlib import Path
import hashlib
import json
import sys
out, attempts = Path(sys.argv[1]), int(sys.argv[2])
log = (out / 'serial.log').read_text(errors='replace')
import re
service_runs=[]
for block in log.split('[nexus7-services] OBSERVATION_BEGIN\n')[1:]:
    block=block.split('[nexus7-services] SERVICES_')[0]
    services={}
    for name,path in (('notifyd','/usr/sbin/notifyd'),('syslogd','/usr/sbin/syslogd'),('xpcd','/usr/libexec/xpcd')):
        pattern=r'\[nexus7-services\] sample name='+name+r' elapsed=(\d+) matches=(\d+) pid=(\d+) ppid=(\d+) state=(\d+) start=(\d+\.\d+) path=(\S+) stable=(\d+)'
        samples=[dict(zip(('elapsed','matches','pid','ppid','state','start','path','stable'),m)) for m in re.findall(pattern,block)]
        elapsed=[int(x['elapsed']) for x in samples]
        services[name]={'samples':samples,'passed':bool(samples) and len(samples)>=30 and elapsed[0]==0 and elapsed[-1]>=180 and all(0<b-a<=10 for a,b in zip(elapsed,elapsed[1:])) and len({(x['pid'],x['start']) for x in samples})==1 and all(x['matches']=='1' and x['ppid']=='1' and x['state'] in ('2','3') and x['path']==path and x['stable']=='1' for x in samples)}
    for name,path in (('notifyd','/usr/sbin/notifyd'),('syslogd','/usr/sbin/syslogd'),('xpcd','/usr/libexec/xpcd')):
        pattern=r'\[nexus7-services\] summary name='+name+r' pid=(\d+) ppid=(\d+) start=(\d+\.\d+) path=(\S+) elapsed=(\d+) samples=(\d+) max_gap=(\d+) stable=(\d+)'
        rows=re.findall(pattern,block)
        if rows:
            values=dict(zip(('pid','ppid','start','path','elapsed','samples','max_gap','stable'),rows[-1]))
            values['passed']=len(rows)==1 and int(values['pid'])>1 and values['ppid']=='1' and values['path']==path and int(values['elapsed'])>=180 and int(values['samples'])>=30 and 0<int(values['max_gap'])<=10 and values['stable']=='1'
            services[name]=values
    service_runs.append(services)
installed=json.loads((out.parent/'rootfs/installed.json').read_text())
native=installed.get('file_update',{})
checks = {
    'serial_bash_and_tools': ('/bin/bash' not in native.get('files',{})) or all(re.search(r'(?m)^\[nexus7-debug\] '+marker+r'\s*$',log) for marker in ('SERIAL_INPUT_OK','TOOLS_PASS','SERIAL_ROUNDTRIP_OK')) and '[nexus7-debug] TOOLS_FAIL' not in log,
    'native_firmware_images_verified': len(native.get('native_firmware_images',{}))==5 and all(x['readback_verified'] for x in native.get('native_firmware_images',{}).values()),
    'native_service_plists_verified': len(native.get('native_service_plists',{}))==3 and all(x['readback_verified'] for x in native.get('native_service_plists',{}).values()),
    'transport_completed': int(sys.argv[3]) == 0,
    # IOLog calls can interleave inside the online status line. Identification
    # plus a mounted BSD root verifies the disk independently of that line.
    'emmc_online': log.count('[tegra-emmc] EXT_CSD rev=') == attempts and log.count('BSD root: disk0s2') == attempts,
    'platform_started': log.count('AppleARMPE::start: Welcome') == attempts,
    'cpu_initialized': log.count('we are here to serve!') == attempts,
    'arm_io_started': log.count('AppleARMIO::start: Publishing device tree') == attempts,
    'bsd_started': log.count('bsd_autoconf: calling kminit') == attempts,
    'no_emmc_failure': '[tegra-emmc] init failed' not in log and '[tegra-emmc] status error' not in log,
    'no_devfs_name_collision': 'name slot allocation failed' not in log,
    'no_panic': not any(marker in log for marker in ('panic(cpu', 'Fatal exception:', 'Debugger called:')),
    'no_hfs_corruption': not any(marker in log for marker in ('hfs_swap_BTNode:', 'Runtime corruption', 'runtime corruption')),
    'watchdog_recovered': log.count('Reset cause: WATCHDOG') == attempts,
    'fastboot_uploaded': 'through fastboot to RAM only' in (out / 'hardware.log').read_text(errors='replace'),
    'no_storage_test_client': '[tegra-emmc-test]' not in log,
    'root_device': log.count('BSD root: disk0s2') == attempts,
    'static_usermode': sum(line.strip() == '[nexus7-user] pid=1' for line in log.splitlines()) == attempts,
    'system_data_same_volume': log.count('[nexus7-user] system_data_same_volume=1') >= attempts,
    'rootfs_write_readback': log.count('[nexus7-user] write_readback=1') >= attempts,
    'init_probe_passed': log.count('[nexus7-user] INIT_PASS') == attempts,
    'mach_vm64_user_probe': log.count('[nexus7-user] mach_vm64=1') >= attempts * 2,
    'launchd_child_executed': log.count('[nexus7-user] LAUNCHD_CHILD_PASS') == attempts,
    'launchd_child_parent': log.count('[nexus7-user] launchd_parent=1') == attempts,
    'native_services_sustained': len(service_runs)==attempts and all(all(s['passed'] for s in run.values()) for run in service_runs),
    'native_services_monitor_passed': log.count('[nexus7-services] SERVICES_PASS')==attempts and '[nexus7-services] SERVICES_FAIL' not in log,
}
result = {'passed': all(checks.values()), 'checks': checks,
          'native_services':service_runs, 'observation_seconds':180,
          'transport': 'fastboot stage/continue', 'attempts': attempts,
          'serial_sha256': hashlib.sha256((out / 'serial.log').read_bytes()).hexdigest(),
          'bootargs': json.loads((out / 'bundle/manifest.json').read_text())['bootargs'],
          'memory_mib': json.loads((out / 'bundle/manifest.json').read_text())['memory_mib'],
          'retained_services': json.loads((out.parent / 'rootfs/manifest.json').read_text())['retained_services'],
          'rootfs': json.loads((out.parent / 'rootfs/installed.json').read_text()),
          'files': json.loads((out / 'bundle/manifest.json').read_text())['files']}
(out / 'results.json').write_text(json.dumps(result, indent=2) + '\n')
print(json.dumps(result, indent=2))
if not result['passed']:
    sys.exit('Nexus7 run verification failed; see serial.log')
PY
