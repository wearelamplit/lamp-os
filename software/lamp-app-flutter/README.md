# LampOS Flutter app

iOS/Android control app for the lamp fleet. Talks BLE GATT to lamps;
does not directly participate in the ESP-NOW mesh.

## Run

```bash
cd software/lamp-app-flutter
flutter pub get
dart run build_runner build --delete-conflicting-outputs
flutter run
```

## Test

```bash
flutter test
```

## Codegen

After touching any `@Riverpod`, `@freezed`, or `@JsonSerializable` source:

```bash
dart run build_runner build --delete-conflicting-outputs
```

(Or `watch` instead of `build` for continuous regeneration.)

## Publishing to Play internal testing

The Android app ID is `ca.lamplit.lamp`. Play keys the listing to it, so it can
never change after the first upload.

Once per machine, create the upload key, outside the repo:

```bash
"/Applications/Android Studio.app/Contents/jbr/Contents/Home/bin/keytool" \
  -genkey -v -keystore ~/.lamp-app-upload-keystore.jks \
  -keyalg RSA -keysize 2048 -validity 10000 -alias upload
```

That is the `keytool` in Android Studio's JDK on a Mac; a Mac without its own
JDK has only a stub `keytool` that can't run. Back up the keystore and its
passwords: every later upload must be signed with this key.

Then create `android/key.properties` (gitignored, as are `*.jks` and
`*.keystore`):

```properties
storeFile=~/.lamp-app-upload-keystore.jks
storePassword=<keystore password>
keyAlias=upload
keyPassword=<key password>
```

`storeFile` takes an absolute path or one starting `~/`. The build also needs
the Android SDK Command-line Tools (Android Studio > Settings > Languages &
Frameworks > Android SDK > SDK Tools): without them Flutter writes the bundle
but stops with "failed to strip debug symbols". Build the bundle from the repo
root:

```bash
npm run app:bundle
```

It prints the `.aab` path, the version name and the version code. Upload that
file under Testing > Internal testing in the Play Console. The version name is
the root `VERSION`; the version code is `MAJOR*1000000 + MINOR*10000 +
PATCH*100 + REBUILD`, so `1.3.10` is `1031000`. Play takes each version code
once: to upload again without a new `VERSION`, raise `REBUILD` (0 to 99):

```bash
REBUILD=1 npm run app:bundle
```

`app:bundle` refuses to run without `android/key.properties`, when `VERSION`
isn't `MAJOR.MINOR.PATCH`, when `MAJOR` is over 2099 or `MINOR` or `PATCH` over
99 (Play caps the version code at 2100000000), when `REBUILD` is outside 0 to
99, or when the version code would be 0. After the build it refuses a bundle
signed with the debug key. Without `key.properties`, other release builds
(`flutter run --release`) still build, signed with the debug key, which Play
rejects.
