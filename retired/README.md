# Retired Historical Upstream Sources

Original unmodified upstream source archives for historical GPL/LGPL workstation
components that were modified in earlier Tiaris releases and later retired.

All four components correspond to NixOS `26.05` (`NixOS/nixpkgs` revision `74cc63f702f7d60a557e152a57b40fb1fd0f72ac`,
NAR hash `sha256-0XnckG4ZhBmAsYa9mLuEIFowBG0fDGPLHduQGsbMS4A=`). The matching Nixpkgs source tree is
archived at `../upstream/74cc63f702f7d60a557e152a57b40fb1fd0f72ac/nixpkgs-74cc63f702f7.tar.xz`.

## Verify checksums

```bash
sha256sum -c SHA256SUMS
```

## Upstream versions and verified provenance

| Component | Version | Licences (SPDX) | Verified Upstream Source | Nix Fixed Hash (SRI) | Archive | SHA-256 | Historical Tiaris File |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `udpcast` | `20120424` | `GPL-2.0-only`, `BSD-2-Clause` | https://archive.ubuntu.com/ubuntu/pool/universe/u/udpcast/udpcast_20120424.orig.tar.gz | `sha256-zpCQ74C2A1p0SptawzXmHJm6qSw5/1Mncmb7/Lg2RFo=` | `udpcast-20120424.tar.gz` (0.16 MiB) | `ce9090ef80b6035a744a9b5ac335e61c99baa92c39ff53277266fbfcb836445a` | `deploy/nixos/udpcast-pinned.nix` |
| `squid` | `7.6` | `GPL-2.0-or-later` | https://github.com/squid-cache/squid/releases/download/SQUID_7_6/squid-7.6.tar.xz | `sha256-hSF4/cN8WweGqTT8mQx9L//IKs8ZsihL4gm5ZDHSWZI=` | `squid-7.6.tar.xz` (2.32 MiB) | `852178fdc37c5b0786a934fc990c7d2fffc82acf19b2284be209b96431d25992` | `deploy/nixos/tiaris-exam-network.nix` |
| `at-spi2-core` | `2.60.4` | `LGPL-2.1-or-later` | mirror://gnome/sources/at-spi2-core/2.60/at-spi2-core-2.60.4.tar.xz | `sha256-Gh9bqYBZF/QfxqpoI9z4h6KR1gekJ+LVr7a136ZQcMc=` | `at-spi2-core-2.60.4.tar.xz` (0.57 MiB) | `1a1f5ba9805917f41fc6aa6823dcf887a291d607a427e2d5afb6b5dfa65070c7` | `deploy/nixos/tiaris-exam-accessibility.nix` |
| `apparmor` | `5.0.0` | `GPL-2.0-only`, `LGPL-2.1-only` | https://gitlab.com/apparmor/apparmor/-/archive/v5.0.0/apparmor-v5.0.0.tar.gz | `sha256-N0lMNkC67KkwGHm6pvdBJyxXrBIewfw7xCtKJ/W7k74=` | `apparmor-5.0.0.tar.gz` (7.25 MiB) | `37494c3640baeca9301879baa6f741272c57ac121ec1fc3bc42b4a27f5bb93be` | `deploy/nixos/tiaris-exam.nix` |

Note: `mirror://gnome/sources/...` resolves via `https://download.gnome.org/sources/...`.
Full machine-readable metadata is recorded in [PROVENANCE.json](PROVENANCE.json).

## Nixpkgs remote patches

None of these four derivations apply remote `fetchpatch` downloads in nixpkgs `74cc63f702f7` (verified by evaluating `pkgs.squid.patches`, `pkgs.at-spi2-core.patches`, `pkgs.libapparmor.patches` and `pkgs.apparmor-parser.patches`). Local nixpkgs build helpers (such as `pkgs/by-name/ap/apparmor-parser/fix-rc.apparmor.functions.sh`) are already included in the archived nixpkgs source tree.

## Licence file locations

Upstream copyright and licence texts are preserved verbatim inside each archive:

- **`udpcast 20120424`** (GPL-2.0-only, BSD-2-Clause): `COPYING`, `debian/copyright` (upstream `COPYING` reproduces the BSD-2-Clause notice for `fec.c` and references GPL v2; see `../LICENSES/GPL-2.txt` for the full GPL v2 text)
- **`squid 7.6`** (GPL-2.0-or-later): `COPYING`, `errors/COPYRIGHT`, `libltdl/COPYING.LIB`
- **`at-spi2-core 2.60.4`** (LGPL-2.1-or-later): `COPYING`
- **`apparmor 5.0.0`** (GPL-2.0-only, LGPL-2.1-only): `LICENSE`, `changehat/mod_apparmor/COPYING.LGPL`, `changehat/pam_apparmor/COPYING`, `init/COPYING.GPL`, `libraries/libapparmor/COPYING.LGPL`, `parser/COPYING.GPL`
