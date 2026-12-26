# Shared Armdeck menu core (see /Users/mizichao/armdeck/menu/README.md).
LOCAL_DIR := $(GET_LOCAL_DIR)
INCLUDES += -I$(LOCAL_DIR)/include
OBJS += $(LOCAL_DIR)/src/ui_core.o \
	$(LOCAL_DIR)/src/ui_render.o
