# MatonOS AirPlay receiver

`org.matonos.airplay` is an unprivileged API 37 app that receives classic
AirPlay 1 audio. Shairport Sync 4.3.7 handles RAOP and writes 44.1 kHz, 16-bit
stereo PCM to stdout; Java sends those bytes to an `AudioTrack`. AirPlay 2,
metadata, remote control, and other Shairport audio backends are not built.

The service uses Android `NsdManager` for `_raop._tcp`. Shairport Sync's
AirPlay 1 instance name is not the raw six-byte hardware address: in the
pinned 4.3.7 source it is the first six bytes of MD5 over UTF-8 device name
plus its eight-byte hardware-address field (six address bytes and two zero
bytes), rendered uppercase, then `@<device name>`. The app persists a random
locally administered unicast address and computes that same name. Its TXT
records match `MDNS_RECORD_WITHOUT_METADATA` in the pinned `mdns.h`. The
app-local patches add the no-op `none` mDNS backend, configure
`general.hw_addr` so the protocol name uses that persisted identifier, and
skip separate `librt`/`libpthread` configure probes on bionic.
The app-local `native/android-pthread-cancel.c` layer implements cooperative
cancellation at interrupted blocking calls and timed condition waits, then
routes thread cleanup through the platform's `pthread_exit`, keeping
Shairport Sync's cleanup handlers.

The app is off by default. Its activity is opened from Settings → Audio →
AirPlay; it is not a launcher app. Once enabled, a connected-device foreground
service holds a multicast lock, advertises the RAOP service, starts Shairport,
handles audio focus and keeps the foreground notification current. The IDLE
watchdog releases audio output and focus after two seconds without PCM. A
Shairport crash is logged with its exit code and recent stderr, then retried
after five seconds. The boot receiver restarts the service only if the user
left it enabled.

## Build

The build script uses the configured Android NDK API 37 toolchain. Host builds
need CMake, Autoconf/Automake/Libtool, `autopoint`, pkg-config, make, git, curl,
and the usual C build tools:

```sh
tools/build-airplay-native.sh
tools/build-airplay-native.sh  # second unchanged run should skip
```

Native dependencies and immutable revisions are listed in
[`DEPENDENCIES.md`](DEPENDENCIES.md). Outputs are generated under
`app/src/main/jniLibs/x86_64/` and ignored by Git. Build the release APK with
the configured Gradle 9.x installation:

```sh
cd audio/airplay-receiver
"$HOME/Documents/gradle-9.4.1/bin/gradle" :app:assembleRelease
unzip -l app/build/outputs/apk/release/app-release.apk | grep 'lib/x86_64/'
```

Set `MATON_SIGNING_STORE_FILE`, `MATON_SIGNING_STORE_PASSWORD`,
`MATON_SIGNING_KEY_ALIAS`, and `MATON_SIGNING_KEY_PASSWORD` to sign with the
per-app key. The image app registry stages the APK as `MatonAirPlay.apk`.

## Verification

The native output must be an x86_64 ELF PIE. Inspect it with the NDK
`llvm-readelf -h` and `llvm-readelf -d`; `libshairport.so` should need
`libconfig.so` and Android system libraries only. The APK must contain both
`lib/x86_64/libshairport.so` and `lib/x86_64/libconfig.so`.

## Real hardware checks

1. Install a freshly built image on the Ryzen 5800X / RX 6600 PC and boot it
   without attaching any extra hardware. Confirm normal boot and audio output.
2. Open Settings → Audio → AirPlay, enable receiving, and allow notifications.
   Confirm the foreground notification names the receiver and that the
   receiver stays available after a reboot.
3. From an iPhone or Mac on the same LAN, choose the MatonOS receiver in the
   AirPlay audio output list and play music. Confirm the notification changes
   to “Playing from AirPlay”, audio comes from the selected MatonOS output,
   and the output/focus return to idle after stopping playback.
4. Repeat with Intel HDA, the Realtek output, and the Surface Pro 3 Intel HDA.
   Confirm the receiver stays enabled with no Bluetooth or Wi-Fi adapter; a
   network connection is required for AirPlay discovery and streaming.
5. Check logcat for `MatonAirPlay` startup, NSD registration, focus transitions,
   audio start/idle, and any Shairport restart/error details.

## Open issues

- QEMU has no iPhone/Mac AirPlay client in the current test workflow, so the
  end-to-end discovery and audio test requires real hardware and an Apple
  sender.
- The bionic pthread-cancellation compatibility layer cross-compiles, but
  cancellation and stream teardown still need a real-device test. Check
  sender disconnect, reconnect, and receiver shutdown during hardware testing.
- Android 17 API 37 SDK stubs are not present in this checkout's AOSP SDK
  staging (which currently has API 35 and 36). The local Android SDK platform
  37.0 is installed, and `tools/build-apps.sh` installs it when missing.
