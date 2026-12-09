export MakeInc_cmd=${SRCROOT}/makedefs/MakeInc.cmd
export MakeInc_def=${SRCROOT}/makedefs/MakeInc.def
export MakeInc_rule=${SRCROOT}/makedefs/MakeInc.rule
export MakeInc_dir=${SRCROOT}/makedefs/MakeInc.dir
include $(MakeInc_cmd)
include $(MakeInc_def)
INSTALL_MI_LIST = $(notdir $(wildcard $(SOURCE)/*.h))
EXPORT_MI_LIST = $(INSTALL_MI_LIST)
INSTALL_MI_DIR = IOKit/network
EXPORT_MI_DIR = IOKit/network
include $(MakeInc_rule)
include $(MakeInc_dir)
