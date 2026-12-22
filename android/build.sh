#!/bin/bash
# Builds and signs the APK with the unpacked SDK tools; no Gradle needed.
set -e
cd "$(dirname "$0")"; T=${TOOLCHAIN:-../../toolchain}; BT=$T/bt/android-16; JAR=$T/platform/android-36/android.jar
JH=$(ls -d $T/jdk/*/); export JAVA_HOME="$(cygpath -w "$(realpath "$JH")")"; J=$JH/bin
rm -rf out; mkdir -p out/classes
"$BT/aapt2.exe" compile --dir res -o out/res.zip
"$BT/aapt2.exe" link -o out/base.apk out/res.zip -I $JAR --manifest AndroidManifest.xml
"$J/javac.exe" -nowarn -encoding UTF-8 -source 17 -target 17 -classpath $JAR -d out/classes src/dev/usbdisplay/*.java
"$J/java.exe" -cp $BT/lib/d8.jar com.android.tools.r8.D8 --release --min-api 30 --lib $JAR --output out $(find out/classes -name '*.class')
"$J/jar.exe" uf out/base.apk -C out classes.dex
"$BT/zipalign.exe" -f 4 out/base.apk out/aligned.apk
[ -f debug.keystore ] || "$J/keytool.exe" -genkeypair -keystore debug.keystore -storepass android -keypass android -alias debug -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Android Debug" 2>/dev/null
"$J/java.exe" -jar $BT/lib/apksigner.jar sign --ks debug.keystore --ks-pass pass:android --out out/usbdisplay.apk out/aligned.apk
mkdir -p ../dist; cp out/usbdisplay.apk ../dist/USBDisplay-tablet.apk; ls -la out/usbdisplay.apk
