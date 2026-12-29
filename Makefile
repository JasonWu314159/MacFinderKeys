CXX      := x86_64-w64-mingw32-g++
WINDRES  := x86_64-w64-mingw32-windres

TARGET   := dist/MacFinderKeys.exe
SETUP    := dist/MacFinderKeys-Setup-x64.exe
BUILD    := build

SRCS     := src/main.cpp src/config.cpp src/explorer.cpp src/hook.cpp src/preview.cpp src/tray.cpp src/updater.cpp src/cad_parser.cpp src/cad_ole.cpp src/cad_viewer.cpp src/zip_preview.cpp src/video_player.cpp src/inventor_loader.cpp
OBJS     := $(patsubst src/%.cpp,$(BUILD)/%.o,$(SRCS))
RES_OBJ  := $(BUILD)/app.res

SETUP_OBJ := $(BUILD)/setup.o
SETUP_RES := $(BUILD)/setup.res

CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_WIN32_WINNT=0x0A00
LDFLAGS  := -mwindows -municode -static -static-libgcc -static-libstdc++ -s
LIBS     := -luser32 -lgdi32 -lshell32 -lole32 -loleaut32 -luuid -lshlwapi -lgdiplus -lwindowscodecs -ldwmapi -lwinmm -ladvapi32 -lcomctl32 -lwinhttp -lopengl32 -lbcrypt
SETUP_LIBS := -luser32 -lgdi32 -lshell32 -lole32 -luuid -lshlwapi -ldwmapi -ladvapi32 -lcomctl32

.PHONY: all clean

all: $(TARGET) $(SETUP)

$(BUILD) dist:
	mkdir -p $@

$(BUILD)/%.o: src/%.cpp src/resource.h src/version.h | $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(RES_OBJ): res/app.rc res/app.ico res/app.manifest src/resource.h | $(BUILD)
	$(WINDRES) -c 65001 -I src res/app.rc -O coff -o $@

$(TARGET): $(OBJS) $(RES_OBJ) | dist
	$(CXX) $(OBJS) $(RES_OBJ) -o $@ $(LDFLAGS) $(LIBS)

$(SETUP_OBJ): installer/setup.cpp installer/setup_resource.h | $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(SETUP_RES): installer/setup.rc installer/setup_resource.h $(TARGET) res/app.ico res/app.manifest | $(BUILD)
	$(WINDRES) -c 65001 -I installer installer/setup.rc -O coff -o $@

$(SETUP): $(SETUP_OBJ) $(SETUP_RES) | dist
	$(CXX) $(SETUP_OBJ) $(SETUP_RES) -o $@ $(LDFLAGS) $(SETUP_LIBS)

clean:
	rm -rf $(BUILD) dist
