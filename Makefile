# Mouselet - DESIGN.md section 8.
SHELL := /bin/bash
CC    := /usr/bin/clang
# Release builds pass VERSION=<tag without the v>; it goes into --version and Info.plist.
VERSION ?= 0.3.3

CFLAGS  := -Oz -flto -std=c99 -Wall -Wextra -Wno-unused-parameter \
           -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables \
           -fvisibility=hidden -fno-common -arch arm64 -mmacosx-version-min=13.0 \
           -DML_VERSION='"$(VERSION)"'
OBJCFLAGS := $(filter-out -std=c99,$(CFLAGS)) -fobjc-arc
LDFLAGS := -flto -arch arm64 -mmacosx-version-min=13.0 \
           -Wl,-dead_strip -Wl,-dead_strip_dylibs -Wl,-x \
           -Wl,-no_function_starts -Wl,-no_data_in_code_info -Wl,-no_data_const \
           -Wl,-rename_section,__TEXT,__cstring,__DATA,__cstring \
           -Wl,-rename_section,__TEXT,__const,__DATA,__tconst \
           -Wl,-objc_stubs_small -Wl,-no_compact_unwind \
           -framework CoreFoundation -framework IOKit -lobjc

BUNDLE_ID := com.mouselet.Mouselet
AGENT     := com.mouselet.daemon
APP       := build/Mouselet.app
EXE       := $(APP)/Contents/MacOS/Mouselet
PLIST     := $(APP)/Contents/Info.plist
SIGNATURE := $(APP)/Contents/_CodeSignature/CodeResources
OBJS      := build/main.o build/config.o build/daemon.o build/actions.o build/ui.o
# Budget: code ~59 KB + Developer ID signature (certificate chain, timestamp) ~18 KB.
MAX_SIZE  := 80000
ALLOWED_LIBS := CoreFoundation.framework/Versions/A/CoreFoundation IOKit.framework/Versions/A/IOKit \
                /usr/lib/libobjc.A.dylib /usr/lib/libSystem.B.dylib

# Signing identity, first found: SIGN_ID from the command line or environment, a "Developer ID
# Application" certificate (release builds: hardened runtime + secure timestamp, ready for notarizing),
# the self-signed "Mouselet Local Signing" from `make cert`, else ad-hoc ("-"). Section 8.4.
SIGN_ID ?= $(shell /usr/bin/security find-identity -v -p codesigning 2>/dev/null | \
             sed -n 's/.*"\(Developer ID Application: [^"]*\)".*/\1/p' | head -1)
ifeq ($(SIGN_ID),)
SIGN_ID := $(shell /usr/bin/security find-identity -p codesigning 2>/dev/null | grep -q '"Mouselet Local Signing"' && echo 'Mouselet Local Signing' || echo -)
endif
# Notarizing: a notarytool keychain profile (local), or NOTARY_KEY/NOTARY_KEY_ID/NOTARY_ISSUER (CI).
NOTARY_PROFILE ?= mouselet

# --signature-size 1 on the ad-hoc path: some codesign versions otherwise reserve about 18 KB of
# padding for a certificate chain that an ad-hoc signature does not have.
define SIGN_CMDS
@id='$(SIGN_ID)'; \
if [ "$$id" = - ]; then \
  echo "codesign: ad-hoc"; \
  /usr/bin/codesign -f -s - --signature-size 1 -i $(BUNDLE_ID) $(APP); \
elif [[ "$$id" == "Developer ID Application:"* ]]; then \
  echo "codesign: $$id (hardened runtime)"; \
  /usr/bin/codesign -f -s "$$id" --options runtime --timestamp -i $(BUNDLE_ID) $(APP); \
else \
  echo "codesign: $$id"; \
  /usr/bin/codesign -f -s "$$id" --timestamp=none --signature-size 4096 -i $(BUNDLE_ID) $(APP); \
fi
/usr/bin/codesign -v $(APP)
/usr/bin/codesign -d -r- $(APP)
@touch $(SIGNATURE)
endef

.PHONY: all sign size icon dmg notarize install uninstall cert clean

all: $(SIGNATURE)

build:
	@mkdir -p build

build/%.o: src/%.c src/mouselet.h | build
	$(CC) $(CFLAGS) -c $< -o $@

build/%.o: src/%.m src/mouselet.h | build
	$(CC) $(OBJCFLAGS) -c $< -o $@

$(EXE): $(OBJS)
	@mkdir -p $(@D)
	$(CC) $(LDFLAGS) $(OBJS) -o $@

$(PLIST): Info.plist
	@mkdir -p $(@D)
	/usr/bin/sed 's/@VERSION@/$(VERSION)/g' Info.plist | /usr/bin/plutil -convert binary1 -o $@ -

ICON := $(APP)/Contents/Resources/Mouselet.icns
$(ICON): res/Mouselet.icns
	@mkdir -p $(@D)
	/bin/cp $< $@

# Redraw res/Mouselet.icns from scripts/make-icon.m (only needed when the drawing changes).
icon:
	@/bin/rm -rf build/icon && mkdir -p build/icon/Mouselet.iconset
	$(CC) -fobjc-arc -framework Cocoa scripts/make-icon.m -o build/icon/mkicon
	build/icon/mkicon build/icon/Mouselet.iconset
	/usr/bin/iconutil -c icns build/icon/Mouselet.iconset -o res/Mouselet.icns

# The signature is up to date when CodeResources is newer than the executable and the plist
# (SIGN_CMDS touches it last, because codesign rewrites the executable after CodeResources).
$(SIGNATURE): $(EXE) $(PLIST) $(ICON)
	$(SIGN_CMDS)

sign: $(EXE) $(PLIST) $(ICON)
	$(SIGN_CMDS)

size: all
	@/bin/ls -l $(EXE)
	@/usr/bin/size -m $(EXE)
	@/usr/bin/otool -L $(EXE)
	@bad=$$(/usr/bin/otool -L $(EXE) | tail -n +2 | awk '{print $$1}' | while read -r l; do \
	    ok=; for a in $(ALLOWED_LIBS); do [[ "$$l" == *"$$a" ]] && ok=1; done; [ -n "$$ok" ] || echo "$$l"; \
	  done); \
	if [ -n "$$bad" ]; then echo "FAIL: libraries not allowed: $$bad"; exit 1; fi
	@n=$$(/usr/bin/stat -f %z $(EXE)); \
	if [ $$n -gt $(MAX_SIZE) ]; then echo "FAIL: $$n B > $(MAX_SIZE) B budget"; exit 1; fi; \
	echo "OK: $$n B <= $(MAX_SIZE) B budget"

# Disk image for releases: the app plus a shortcut to /Applications.
dmg: all
	@/bin/rm -rf build/dmg build/Mouselet.dmg && mkdir -p build/dmg
	/usr/bin/ditto $(APP) build/dmg/Mouselet.app
	/bin/ln -s /Applications build/dmg/Applications
	/usr/bin/hdiutil create -quiet -volname Mouselet -srcfolder build/dmg -fs HFS+ -format ULMO build/Mouselet.dmg
	@/bin/rm -rf build/dmg
	@id='$(SIGN_ID)'; if [[ "$$id" == "Developer ID Application:"* ]]; then \
	  /usr/bin/codesign -s "$$id" --timestamp build/Mouselet.dmg; fi
	@/bin/ls -l build/Mouselet.dmg

# Send the signed disk image to Apple's notary service, wait for the verdict, then staple the ticket
# so it opens without a network check. Needs a Developer ID signature (see SIGN_ID).
notarize: dmg
	@case '$(SIGN_ID)' in "Developer ID Application:"*) ;; *) echo "FAIL: notarizing needs a Developer ID Application certificate"; exit 1;; esac
	@if [ -n "$$NOTARY_KEY" ]; then \
	  /usr/bin/xcrun notarytool submit build/Mouselet.dmg --key "$$NOTARY_KEY" --key-id "$$NOTARY_KEY_ID" \
	    --issuer "$$NOTARY_ISSUER" --wait; \
	else \
	  /usr/bin/xcrun notarytool submit build/Mouselet.dmg --keychain-profile $(NOTARY_PROFILE) --wait; \
	fi | tee build/notary.log; grep -q 'status: Accepted' build/notary.log
	/usr/bin/xcrun stapler staple build/Mouselet.dmg
	/usr/sbin/spctl -a -t open --context context:primary-signature -v build/Mouselet.dmg

install: all
	/usr/bin/ditto $(APP) /Applications/Mouselet.app
	@if /bin/launchctl print gui/$$(id -u)/$(AGENT) >/dev/null 2>&1; then \
	  /bin/launchctl kickstart -k gui/$$(id -u)/$(AGENT); fi

uninstall:
	-@/bin/launchctl bootout gui/$$(id -u)/$(AGENT) 2>/dev/null
	rm -f "$$HOME/Library/LaunchAgents/$(AGENT).plist"
	rm -rf /Applications/Mouselet.app
	rm -rf "$$HOME/Library/Application Support/Mouselet"

cert:
	/bin/bash scripts/make-cert.sh

clean:
	rm -rf build
