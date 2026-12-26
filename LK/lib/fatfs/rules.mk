LOCAL_DIR := $(GET_LOCAL_DIR)

INCLUDES += -I$(LOCAL_DIR)/include

OBJS += \
	$(LOCAL_DIR)/ff.o \
	$(LOCAL_DIR)/ffunicode.o \
	$(LOCAL_DIR)/diskio_lk.o
