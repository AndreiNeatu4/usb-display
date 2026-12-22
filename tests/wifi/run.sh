#!/bin/bash
# Builds the tablet's Wi-Fi code and the PC's, lets them talk on this PC's local-only address, and tries to break in.
cd "$(dirname "$0")/../.." || exit 1
J=$(ls -d "${TOOLCHAIN:-toolchain}"/jdk/*/bin | head -1); O=tests/wifi/out; mkdir -p $O; CODE=K7MPQ2WXYZ34
cmd //c "tests\\wifi\\test.bat" || exit 1
"$J/javac.exe" -d $O/j android/src/dev/usbdisplay/WifiLink.java tests/wifi/Host.java || exit 1
"$J/java.exe" -cp $O/j dev.usbdisplay.Host 27999 $CODE > $O/host.txt 2>&1 & H=$!; trap 'kill $H' EXIT
for i in $(seq 20); do grep -q ready $O/host.txt && break; sleep 0.5; done
timeout 60 $O/test.exe 27999 $CODE
