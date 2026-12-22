#!/bin/bash
# Builds the Wi-Fi test app with the same tools and key as android/build.sh.
set -e
cd "$(dirname "$0")"; T=../toolchain; BT=$T/bt/android-16; JAR=$T/platform/android-36/android.jar; JH=$(ls -d $T/jdk/*/); export JAVA_HOME="$(cygpath -w "$(realpath "$JH")")"; J=$JH/bin
rm -rf out; mkdir -p out/classes
"$BT/aapt2.exe" link -o out/base.apk -I $JAR --manifest AndroidManifest.xml
"$J/javac.exe" -nowarn -encoding UTF-8 -source 17 -target 17 -classpath $JAR -d out/classes src/dev/usbdisplay/wifitest/*.java
"$J/java.exe" -cp $BT/lib/d8.jar com.android.tools.r8.D8 --release --min-api 30 --lib $JAR --output out $(find out/classes -name '*.class')
"$J/jar.exe" uf out/base.apk -C out classes.dex
"$BT/zipalign.exe" -f 4 out/base.apk out/aligned.apk
"$J/java.exe" -jar $BT/lib/apksigner.jar sign --ks ../android/debug.keystore --ks-pass pass:android --out ../dist/USBDisplay-wifi-test.apk out/aligned.apk
