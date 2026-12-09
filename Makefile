CROSS ?= x86_64-w64-mingw32-
WIN_CXX = $(CROSS)g++
WINDRES = $(CROSS)windres
HOST_CXX ?= c++
BUILD_DIR ?= artifacts/native-win-x64

WIN_FLAGS = -std=c++20 -O2 -flto -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0a00 \
            -Wall -Wextra -ffunction-sections -fdata-sections -finput-charset=UTF-8
WIN_LIBS = -luser32 -lgdi32 -lgdiplus -ldwmapi -lshcore -lcomctl32 -lcomdlg32 -limm32 \
           -lshell32 -lole32 -loleaut32 -lwindowscodecs -lmfuuid -luuid
SOURCES = main tray_menu settings desktop_ui selector capture output editor scroll record encoder pin
OBJECTS = $(addprefix $(BUILD_DIR)/,$(addsuffix .o,$(SOURCES)))

.PHONY: all check
all: $(BUILD_DIR)/Pastepin.exe

$(BUILD_DIR):
	mkdir -p "$@"

$(BUILD_DIR)/%.o: native/%.cpp | $(BUILD_DIR)
	$(WIN_CXX) $(WIN_FLAGS) -MMD -MP -c "$<" -o "$@"

$(BUILD_DIR)/resources.o: native/Pastepin.rc native/Pastepin.ico native/app.manifest native/resource.h | $(BUILD_DIR)
	$(WINDRES) --codepage=65001 -i "$<" -o "$@"

$(BUILD_DIR)/Pastepin.exe: $(OBJECTS) $(BUILD_DIR)/resources.o
	$(WIN_CXX) -O2 -flto -municode -mwindows -static -Wl,--gc-sections -s $^ $(WIN_LIBS) -o "$@"

check: $(BUILD_DIR)/native_checks
	"$<"

$(BUILD_DIR)/native_checks: tests/native_checks.cpp native/scroll_stitch.hpp native/geometry.hpp native/editor_layout.hpp | $(BUILD_DIR)
	$(HOST_CXX) -std=c++20 -O2 -Wall -Wextra -Werror "$<" -o "$@"

-include $(OBJECTS:.o=.d)
