PROJECT_ROOT := $(abspath ../../..)
SHORT_NAME := FF
FULL_NAME := Fighting Force
CONFIG ?= Release
USE_NET ?= 1
APP_SOURCES := $(filter-out $(PROJECT_ROOT)/src/card_storage.c,$(wildcard $(PROJECT_ROOT)/src/*.c))
APP_DEFINES := -DWND_TITLE='"Fighting Force (xport)"' -DWND_WIDTH=960 -DWND_HEIGHT=720 -DFIELD_RATE=60
WEB_EXCLUDE_FILES := DATA/LOGO.FMV DATA/FFNEW7.FMV


# avoid the Binaryen post-emscripten/fpcast-emu signature regression
APP_LINK_FLAGS := -sBINARYEN_EXTRA_PASSES=--skip-pass=post-emscripten

include ../../../../xport/src/platform/web/Makefile
