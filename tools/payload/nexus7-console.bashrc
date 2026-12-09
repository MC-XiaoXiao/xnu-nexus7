# The serial debug shell is a launchd job, including during system shutdown.
# Interactive bash otherwise ignores SIGTERM and delays reboot until SIGKILL.
trap 'exit 0' TERM HUP
HISTFILE=/dev/null
