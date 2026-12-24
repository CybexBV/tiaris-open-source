# Tiaris Workstation Open-Source Upstream Archives & Build Instructions

This directory holds the exact unmodified upstream source archives (plus both pinned
`NixOS/nixpkgs` source trees and any remote `fetchpatch` patches applied by nixpkgs) for
the workstation components listed below.

Each subdirectory is named by the 40-character hexadecimal `NixOS/nixpkgs` commit SHA
it corresponds to, covering both the current NixOS release and the previously distributed
NixOS release still supported by Blueprints.

## 1. Verify integrity

Verify every archive across all collected nixpkgs revisions:

```bash
sha256sum -c SHA256SUMS
```

Or verify a single nixpkgs revision directory:

```bash
cd <40-hex-nixpkgs-revision>
sha256sum -c SHA256SUMS
```

If any archive was split into `.part00`, `.part01`, ... chunks to stay below the 95 MiB
Git file-size limit, reassemble it before unpacking and verify `reassembled_sha256` from
`<revision>/PROVENANCE.json`:

```bash
cat <archive>.part* > <archive>
sha256sum <archive>
```

## 2. Included nixpkgs revisions and component inventory

### NixOS 26.11 — nixpkgs `ddb397fda8b255035d717e1d2b9170f57a8edfc7` (current)

- **Nixpkgs archive:** `nixpkgs-ddb397fda8b2.tar.xz` (38.71 MiB)
- **Nixpkgs licence:** `MIT` (`https://github.com/NixOS/nixpkgs/archive/ddb397fda8b255035d717e1d2b9170f57a8edfc7.tar.gz`)
- **Nixpkgs NAR hash:** `sha256-G8xrdE/SekvMGFcFUBT6yRhWtfuewfq9tCb70HiSy3k=`

| Component | Upstream Version | Licences (SPDX / nixpkgs) | Upstream Source / Commit | Archive(s) |
| --- | --- | --- | --- | --- |
| `authd` | `0.6.4` | `GPL-3.0-only` | https://github.com/canonical/authd.git @ `3be3d20b0fd5` (with submodules) | `authd-0.6.4.tar.xz` (1.41 MiB) |
| `himmelblau` | `4.0.11` | `GPL-3.0-or-later` | https://github.com/himmelblau-idm/himmelblau.git @ `aee89a7c6270` | `himmelblau-4.0.11.tar.xz` (4.39 MiB) |
| `himmelblau` | `3.1.10` | `GPL-3.0-or-later` | https://github.com/himmelblau-idm/himmelblau.git @ `5d5bca33c537` | `himmelblau-3.1.10.tar.xz` (3.96 MiB) |
| `ubuntu-gnome-shell` | `51.0` | `GPL-2.0-or-later` | https://git.launchpad.net/ubuntu/+source/gnome-shell @ `900a4e984662` | `ubuntu-gnome-shell-51.0.tar.xz` (2.46 MiB) |
| `gnome-desktop` | `51.0` | `GPL-2.0-or-later`, `LGPL-2.0-or-later` | mirror://gnome/sources/gnome-desktop/51/gnome-desktop-51.0.tar.xz | `gnome-desktop-51.0.tar.xz` (0.77 MiB) |
| `gnome-kiosk` | `51.0` | `GPL-2.0-or-later` | https://download.gnome.org/sources/gnome-kiosk/51/gnome-kiosk-51.0.tar.xz | `gnome-kiosk-51.0.tar.xz` (96.1 KiB) |
| `mutter` | `51.1` | `GPL-2.0-or-later` | mirror://gnome/sources/mutter/51/mutter-51.1.tar.xz | `mutter-51.1.tar.xz` (8.10 MiB) |
| `plymouth` | `26.134.222` | `GPL-2.0-or-later` | https://gitlab.freedesktop.org/api/v4/projects/plymouth%2Fplymouth/repository/archive.tar.gz?sha=refs%2Ftags%2F26.134.222 @ `refs/tags/26.134.222` | `plymouth-26.134.222.tar.xz` (1.31 MiB) |
| `libnice` | `0.1.24` | `LGPL-2.1-or-later`, `MPL-1.1` | https://gitlab.freedesktop.org/api/v4/projects/libnice%2Flibnice/repository/archive.tar.gz?sha=refs%2Ftags%2F0.1.24 @ `refs/tags/0.1.24` | `libnice-0.1.24.tar.xz` (0.33 MiB) |
| `gst-plugins-bad` | `1.28.9` | `LGPL-2.1-or-later` | https://gstreamer.freedesktop.org/src/gst-plugins-bad/gst-plugins-bad-1.28.9.tar.xz | `gst-plugins-bad-1.28.9.tar.xz` (8.01 MiB) |
| `avahi` | `0.8` | `LGPL-2.1-or-later` | https://github.com/lathiat/avahi/releases/download/v0.8/avahi-0.8.tar.gz | `avahi-0.8.tar.gz` (1.52 MiB); remote patches: `avahi-0.8-nixpkgs-patches.tar.xz` (9.4 KiB) |

### NixOS 26.05 — nixpkgs `74cc63f702f7d60a557e152a57b40fb1fd0f72ac` (previous)

- **Nixpkgs archive:** `nixpkgs-74cc63f702f7.tar.xz` (35.29 MiB)
- **Nixpkgs licence:** `MIT` (`https://github.com/NixOS/nixpkgs/archive/74cc63f702f7d60a557e152a57b40fb1fd0f72ac.tar.gz`)
- **Nixpkgs NAR hash:** `sha256-0XnckG4ZhBmAsYa9mLuEIFowBG0fDGPLHduQGsbMS4A=`

| Component | Upstream Version | Licences (SPDX / nixpkgs) | Upstream Source / Commit | Archive(s) |
| --- | --- | --- | --- | --- |
| `authd` | `0.6.4` | `GPL-3.0-only` | https://github.com/canonical/authd.git @ `3be3d20b0fd5` (with submodules) | `authd-0.6.4.tar.xz` (1.41 MiB) |
| `himmelblau` | `4.0.11` | `GPL-3.0-or-later` | https://github.com/himmelblau-idm/himmelblau.git @ `aee89a7c6270` | `himmelblau-4.0.11.tar.xz` (4.39 MiB) |
| `himmelblau` | `3.1.10` | `GPL-3.0-or-later` | https://github.com/himmelblau-idm/himmelblau.git @ `5d5bca33c537` | `himmelblau-3.1.10.tar.xz` (3.96 MiB) |
| `ubuntu-gnome-shell` | `50.1` | `GPL-2.0-or-later` | https://git.launchpad.net/ubuntu/+source/gnome-shell @ `c4e23580aea9` | `ubuntu-gnome-shell-50.1.tar.xz` (2.39 MiB); remote patches: `ubuntu-gnome-shell-50.1-nixpkgs-patches.tar.xz` (1.3 KiB) |
| `ubuntu-gnome-desktop` | `44.5` | `GPL-2.0-or-later`, `LGPL-2.0-or-later` | https://git.launchpad.net/ubuntu/+source/gnome-desktop @ `38d78261c7c0` | `ubuntu-gnome-desktop-44.5.tar.xz` (0.83 MiB) |
| `gnome-kiosk` | `50.1` | `GPL-2.0-or-later` | https://download.gnome.org/sources/gnome-kiosk/50/gnome-kiosk-50.1.tar.xz | `gnome-kiosk-50.1.tar.xz` (80.3 KiB) |
| `mutter` | `50.2` | `GPL-2.0-or-later` | mirror://gnome/sources/mutter/50/mutter-50.2.tar.xz | `mutter-50.2.tar.xz` (8.07 MiB); remote patches: `mutter-50.2-nixpkgs-patches.tar.xz` (0.9 KiB) |
| `plymouth` | `26.134.222` | `GPL-2.0-or-later` | https://gitlab.freedesktop.org/api/v4/projects/plymouth%2Fplymouth/repository/archive.tar.gz?sha=refs%2Ftags%2F26.134.222 @ `refs/tags/26.134.222` | `plymouth-26.134.222.tar.xz` (1.31 MiB) |
| `libnice` | `0.1.22` | `LGPL-2.1-or-later`, `MPL-1.1` | https://libnice.freedesktop.org/releases/libnice-0.1.22.tar.gz | `libnice-0.1.22.tar.gz` (0.44 MiB) |
| `gst-plugins-bad` | `1.26.11` | `LGPL-2.1-or-later` | https://gstreamer.freedesktop.org/src/gst-plugins-bad/gst-plugins-bad-1.26.11.tar.xz | `gst-plugins-bad-1.26.11.tar.xz` (7.44 MiB) |
| `avahi` | `0.8` | `LGPL-2.1-or-later` | https://github.com/lathiat/avahi/releases/download/v0.8/avahi-0.8.tar.gz | `avahi-0.8.tar.gz` (1.52 MiB); remote patches: `avahi-0.8-nixpkgs-patches.tar.xz` (9.4 KiB) |

## 3. Building the modified components

Follow the [build instructions](../BUILD.md) and choose a folder from the
[release list](../RELEASES.md). Each folder under `offers/` contains the
patches and Nix expressions for that version in `deploy/nixos/`.

## 4. Licences

Full licence texts (`COPYING`, `LICENSE`, `NOTICE`, `debian/copyright`) are preserved
verbatim inside each component's upstream source archive and indexed per component in
`<revision>/PROVENANCE.json` under `license_files`.

- **authd**: GPL-3.0-only (upstream `COPYING`, `COPYING.LESSER`, `debian/copyright`; includes `authd-oidc-brokers` and `third_party/libhimmelblau/LICENSE`)
- **himmelblau**: GPL-3.0-or-later (upstream `LICENSE`, `src/common/LICENSE.md`, `src/pam/LICENSE`)
- **ubuntu-gnome-shell**: GPL-2.0-or-later (upstream `COPYING`, `debian/copyright`)
- **ubuntu-gnome-desktop / gnome-desktop**: GPL-2.0-or-later and LGPL-2.0-or-later (upstream `COPYING`, `COPYING.LIB`)
- **gnome-kiosk**: GPL-2.0-or-later (upstream `COPYING`)
- **mutter**: GPL-2.0-or-later (upstream `COPYING`)
- **plymouth**: GPL-2.0-or-later (upstream `COPYING`)
- **libnice**: LGPL-2.1-or-later or MPL-1.1 (upstream `COPYING`, `COPYING.LGPL`, `COPYING.MPL`)
- **gst-plugins-bad**: LGPL-2.1-or-later (with GPL-2.0-or-later plugins where enabled; upstream `COPYING`)
- **avahi**: LGPL-2.1-or-later (upstream `LICENSE`)
- **nixpkgs**: MIT (upstream `COPYING`)
