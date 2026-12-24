# Building the workstation components

Start with a clone of this repository or extract the [complete download](https://github.com/CybexBV/tiaris-open-source/archive/refs/heads/main.zip). Run the commands from its top folder. You need Nix on x86-64 Linux, standard archive tools and internet access for build dependencies. These instructions build individual packages. Building them does not install an operating system or change a managed computer.

## Choose the files

Use [the release list](RELEASES.md) to find your folder under `offers`. Set `OFFER` to that folder's name. Take the original source files from [upstream](upstream/) for the NixOS version on the computer.

| NixOS | Nixpkgs revision | GNOME |
| --- | --- | --- |
| 26.05 | `74cc63f702f7d60a557e152a57b40fb1fd0f72ac` | 50 |
| 26.11 | `ddb397fda8b255035d717e1d2b9170f57a8edfc7` | 51 |

The earlier releases use 26.05. During the transition, a Blueprint can use the earlier version even when the Nest itself uses 26.11. The package definitions select the appropriate patches based on the package versions. The Nixpkgs archive contains the original build definitions, including any patches already applied by NixOS.

## Check and unpack the archives

See the [component versions, checksums and licences](upstream/BUILD.md). For example, to use the 26.11 files, start at the top of the repository and run

```sh
(cd upstream && sha256sum -c SHA256SUMS)
tar xf upstream/ddb397fda8b255035d717e1d2b9170f57a8edfc7/nixpkgs-ddb397fda8b2.tar.xz
export NIXPKGS="$PWD/nixpkgs-ddb397fda8b2"
```

For 26.05 use the archive in the other revision folder and set `NIXPKGS` to the extracted `nixpkgs-74cc63f702f7` folder. When a component is listed in two versions, the package file in your folder under `offers` names the one it uses. Each `PROVENANCE.json` records the source hash, upstream release or commit and licence files. Files ending in `-nixpkgs-patches.tar.xz` contain additional patches fetched by Nixpkgs. Nix applies the patches when it builds the package.

For authd, its brokers, NSS, libhimmelblau and Himmelblau, see the [Go and Rust dependency sources](dependencies/README.md). The guide lists the matching archives, module versions and checksums. The Nix build can still fetch tools, libraries and other inputs.

## Build one component

Set `NIXPKGS` to the absolute path of the unpacked Nixpkgs directory containing `default.nix`. Choose a command for a component present in your release. The expressions use fixed source hashes and can download the corresponding originals. The original source is also included in this repository so you can inspect and edit it locally.

```sh
cd "offers/$OFFER/deploy/nixos"
export NIX_PATH="nixpkgs=$NIXPKGS"
nix-build -E 'let pkgs = import <nixpkgs> {}; in import ./tiaris-authd-packages.nix { inherit pkgs; }' -A googleBroker
nix-build -E 'let pkgs = import <nixpkgs> {}; in import ./tiaris-himmelblau-packages.nix { inherit pkgs; }' -A himmelblau
nix-build -E 'let pkgs = import <nixpkgs> {}; in pkgs.callPackage ./exam-kiosk/package.nix {}'
nix-build -E 'let pkgs = import <nixpkgs> {}; in pkgs.callPackage ./exam-session/dock.nix {}'
nix-build -E 'import <nixpkgs> { overlays = [ (import ./classroom-desktop/overlay.nix) ]; }' -A mutter
nix-build -E 'import ./avahi.nix { pkgs = import <nixpkgs> {}; }'
nix-build -E 'import ./plymouth.nix { pkgs = import <nixpkgs> {}; }'
nix-build -E 'import ./remote-assistance/gstreamer.nix { pkgs = import <nixpkgs> {}; }'
```

For the older Cybex releases use the file names starting with `cybex-` in place of `tiaris-`. The authd expression also exposes `core`, `nss`, `entraBroker`, `gnomeShell` and `gnomeDesktop`. The latter two include the Ubuntu login changes where needed. For releases using a separate patched libnice, add `-A libnice` to the GStreamer command. Changes made inside the Nix expressions are part of the build, so read the expression as well as any separate patch files.

## GNOME Shell extensions

The JavaScript is the editable source and runs directly in GNOME Shell. Copy the files in `remote-assistance/gnome/` to a directory named `assist-prompt@tiaris.com`. Copy the files in `classroom-desktop/gnome/` to `classroom-input@tiaris.com`. When the Classroom extension includes `assist.js`, also copy `prompt.js` and `logic.js` from the Remote Assistance extension to the Classroom directory as `assist-prompt.js` and `assist-logic.js`. GNOME Shell looks for those directories under `share/gnome-shell/extensions/`. The extensions require the matching desktop session and local Tiaris services to operate.

## Components in earlier releases

For the earlier installer, Classroom and Exam programs, start at the repository root with the matching `OFFER` from the [release list](RELEASES.md). Use the [original archives for retired components](retired/README.md) with NixOS 26.05. Run only the commands for files in your version's folder.

```sh
(cd retired && sha256sum -c SHA256SUMS)
tar xf upstream/74cc63f702f7d60a557e152a57b40fb1fd0f72ac/nixpkgs-74cc63f702f7.tar.xz
export NIX_PATH="nixpkgs=$PWD/nixpkgs-74cc63f702f7"
cd "offers/$OFFER/deploy/nixos"
nix-build -E 'import ./udpcast-pinned.nix { pkgs = import <nixpkgs> {}; }'
nix-build -E 'let pkgs = import <nixpkgs> {}; in pkgs.callPackage ./tiaris-classroom-student.nix {}'
nix-build -E 'import ./exam-launcher.nix { pkgs = import <nixpkgs> {}; }'
nix-build -E 'import ./exam-egress.nix { pkgs = import <nixpkgs> {}; }' -A egressObject -A connectObjects
nix-build -E 'import ./exam-egress.nix { pkgs = import <nixpkgs> {}; browserManaged = false; }' -A egressObject -A connectObjects
nix-build -E 'import ./exam-squid.nix { pkgs = import <nixpkgs> {}; }'
nix-build -E 'import ./exam-at-spi2-core.nix { pkgs = import <nixpkgs> {}; }'
nix-build -E 'import ./exam-apparmor.nix { pkgs = import <nixpkgs> {}; }' -A apparmor-parser
```

- The udpcast recipe adds the missing system header. The Classroom recipe compiles the student window from `classroom-desktop/student.c`.
- The launcher recipe installs the GNOME extension from `exam/launcher/`. Manage 0.1.201 and 0.1.202 and Nest 0.2.57 copied the files with a hash prefix in their names. The recipes preserve that behaviour.
- The two network filter commands compile `exam/egress.bpf.c` for different exam settings. Use the first for a managed browser with the local proxy on port 3128. Use the second for an exam without a managed browser.
- The Squid recipe includes the patch in `exam-connect-denial.patch`. The AT-SPI recipe changes the accessibility bus policy and points the launcher at the new file.
- The AppArmor recipe builds the parser against libapparmor 5.0.0. Replace `-A apparmor-parser` with `-A libapparmor` for the library or `-A apparmorAbi` for the ABI file.
