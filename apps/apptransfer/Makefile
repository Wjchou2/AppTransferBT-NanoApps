APP_NAME := apptransfer
SRCS := apptransfer.c \
    ../../sdk/hb_ble.c \
    ../../sdk/hb_classic.c \
    ../../sdk/hb_classic_pair_capture.S \
    ../../sdk/hb_classic_ui.c
EXTRA_CFLAGS += -DHB_CLASSIC_RAW
LV_SURFACE := 1
include ../../sdk/hb_app.mk
