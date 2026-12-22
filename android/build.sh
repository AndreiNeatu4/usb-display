#!/bin/bash
# Builds and signs the APK with the unpacked SDK tools; no Gradle needed.
# "build.sh dev" builds "USB Display Dev", a separate app that installs next to the normal one.
set -e
cd "$(dirname "$0")"; T=${TOOLCHAIN:-../toolchain}; BT=$T/bt/android-16; JAR=$T/platform/android-36/android.jar
JH=$(ls -d $T/jdk/*/); export JAVA_HOME="$(cygpath -w "$(realpath "$JH")")"; J=$JH/bin
rm -rf out; mkdir -p out/classes; cp -r res AndroidManifest.xml out/; NAME=USBDisplay-tablet; RENAME=
if [ "$1" = dev ]; then NAME=USBDisplay-tablet-dev; RENAME="--rename-manifest-package dev.usbdisplay.dev"; sed -i 's/label="USB Display"/label="USB Display Dev"/' out/AndroidManifest.xml; sed -i 's/manufacturer="UsbDisplay"/manufacturer="UsbDisplayDev"/' out/res/xml/accessory.xml; fi
"$BT/aapt2.exe" compile --dir out/res -o out/res.zip
"$BT/aapt2.exe" link -o out/base.apk out/res.zip -I $JAR --manifest out/AndroidManifest.xml $RENAME
"$J/javac.exe" -nowarn -encoding UTF-8 -source 17 -target 17 -classpath $JAR -d out/classes src/dev/usbdisplay/*.java
"$J/java.exe" -cp $BT/lib/d8.jar com.android.tools.r8.D8 --release --min-api 30 --lib $JAR --output out $(find out/classes -name '*.class')
"$J/jar.exe" uf out/base.apk -C out classes.dex
"$BT/zipalign.exe" -f 4 out/base.apk out/aligned.apk
[ -f debug.keystore ] || "$J/keytool.exe" -genkeypair -keystore debug.keystore -storepass android -keypass android -alias debug -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Android Debug" 2>/dev/null
"$J/java.exe" -jar $BT/lib/apksigner.jar sign --ks debug.keystore --ks-pass pass:android --out out/usbdisplay.apk out/aligned.apk
mkdir -p ../dist; cp out/usbdisplay.apk ../dist/$NAME.apk; ls -la out/usbdisplay.apk
