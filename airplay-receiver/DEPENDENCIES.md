# AirPlay receiver native dependency pins

The NDK build fetches immutable Git commits and checks each checkout before
building. The Android app is x86_64 only. Shairport Sync is built in classic
AirPlay 1 mode with stdout and mbedTLS; discovery is handled by Android NSD.

| Component | Version/tag | Commit | License | Link mode |
| --- | --- | --- | --- | --- |
| Shairport Sync | 4.3.7 | `0b1c4391ffd398e7b145eb4b98416261380adeea` | MIT | executable PIE, packaged as `libshairport.so` |
| mbedTLS | 3.6.8 | `82e69999f91126589a28b70dd75b69fbcabe2711` | Apache-2.0 | static |
| popt | 1.19 (`popt-1.19-release`) | `916e61045d268f7e37ade5ec047eb77e8299e6ad` | MIT | static |
| libconfig | 1.7.3 (`v1.7.3`) | `525922a6b49ca19235cdf307376e7c9c539d1b93` | LGPL-2.1-or-later | shared `libconfig.so`, packaged in the APK |

Sources:

- https://github.com/mikebrady/shairport-sync
- https://github.com/Mbed-TLS/mbedtls
- https://github.com/rpm-software-management/popt
- https://github.com/hyperrealm/libconfig

Only libconfig remains dynamically linked. mbedTLS and popt are static inputs
to the executable. Do not change libconfig to static linking: its LGPL terms
require the app to use the separately replaceable shared library in this
packaging model.
