# Mac window app. Plain make: `make` builds build/GameSaveSync.app
CXX      ?= clang++
CORE     := $(wildcard ../../core/src/*.cpp)
UISRC    := $(wildcard ../../ui/src/*.cpp)
FLAGS    := -std=c++17 -O2 -Wall -Wextra -fobjc-arc -I../../ui/include -I../../core/include -I../../ui/src
APP      := build/GameSaveSync.app

$(APP)/Contents/MacOS/GameSaveSync: main.mm ../desktop/platform.cpp $(UISRC) $(CORE) $(wildcard ../../ui/include/gssui/*.hpp) Info.plist
	@mkdir -p $(APP)/Contents/MacOS $(APP)/Contents/Resources/recipes
	$(CXX) $(FLAGS) -x objective-c++ main.mm -x c++ ../desktop/platform.cpp $(UISRC) $(CORE) -o $@ \
	  -framework Cocoa -framework IOKit -lcurl -lz -pthread
	cp Info.plist $(APP)/Contents/Info.plist
	cp ../../recipes/draft/*.json $(APP)/Contents/Resources/recipes/
	-cp ../../dist/knulli/GameSaveSync/cacert.pem $(APP)/Contents/Resources/ 2>/dev/null

.PHONY: clean
clean:
	rm -rf build
