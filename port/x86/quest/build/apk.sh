#!/bin/bash
# quest/apk.sh: the app for the Quest (repo/port/x86/quest) packed and signed: quest/sm64dsvr.apk. The translated game is not in it; what makes it on the headset is (dev.sh). Khronos' loader comes from Maven, once, as quest/loader; signed with a key for tests, made here. For a release: VERSION=0.3.0 KEY=FILE.jks (its password in FILE.jks.pass, alias release); everybody's next version needs the same key.
set -e; cd "$(dirname "$0")"; [ -e assets/dev.tgz ] || ./dev.sh > /dev/null; NDK=${NDK:-$HOME/Android/Sdk/ndk/27.2.12479018}; SDK=${SDK:-$HOME/Android/Sdk}; B=$SDK/build-tools/36.1.0; q=${PORT:-../repo/port}/x86/quest; rm -rf pack; [ -s assets/LICENSES.txt ] || ./licences.sh > /dev/null; mkdir -p pack/lib/arm64-v8a
./native.sh pack/lib/arm64-v8a dev > /dev/null
mkdir -p pack/java; javac -nowarn -source 11 -target 11 -cp "$SDK/platforms/android-36/android.jar" -d pack/java $q/java/Game.java 2> pack/javac.log || { cat pack/javac.log; exit 1; }; "$B/d8" --release --min-api 29 --lib "$SDK/platforms/android-36/android.jar" --output pack $(find pack/java -name '*.class')
cp loader/jni/arm64-v8a/libopenxr_loader.so pack/lib/arm64-v8a/
"$B/aapt2" link --manifest $q/AndroidManifest.xml -I "$SDK/platforms/android-36/android.jar" -A assets -0 tgz --version-name "${VERSION:-0.0.1}" --version-code "$(IFS=.; set -- ${VERSION:-0.0.1}; echo $(($1 * 10000 + $2 * 100 + $3)))" --replace-version -o pack/app.apk
(cd pack && zip -q -r app.apk lib classes.dex); "$B/zipalign" -f -P 16 4 pack/app.apk sm64dsvr.apk
[ -e test.jks ] || { keytool -genkeypair -keystore test.jks -storepass android -keypass android -alias test -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=test" 2> /dev/null; printf android > test.jks.pass; }
k=${KEY:-test.jks}; "$B/apksigner" sign --ks "$k" --ks-pass "file:$k.pass" sm64dsvr.apk && rm -rf pack && ls -la sm64dsvr.apk
