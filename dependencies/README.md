# Go and Rust Dependency Sources

This directory holds the verified, deduplicated Go vendor sources and Rust Cargo
crates used by the modified GPLv3/LGPLv3 workstation packages (`authd` core,
OIDC brokers, `authd` NSS, `libhimmelblau`, and `Himmelblau`).

These archives cover the package versions in the tables below on the following NixOS releases.

- NixOS `26.11` (`current`): nixpkgs `ddb397fda8b255035d717e1d2b9170f57a8edfc7`
- NixOS `26.05` (`previous`): nixpkgs `74cc63f702f7d60a557e152a57b40fb1fd0f72ac`

Releases with Himmelblau 3.1.10 use the [earlier collection](himmelblau-3.1.10/README.md). The
Himmelblau package file in your version's folder under [offers](../offers/) names its version.

## 1. Verification

From the `dependencies` directory, check every archive against `SHA256SUMS`.

```bash
sha256sum -c SHA256SUMS
```

- **Go vendor hashes:** Unpacking either `go/*.tar.xz` archive produces a directory
  whose Nix NAR hash (`nix --extra-experimental-features nix-command hash path --type sha256 <dir>`) matches the exact
  `vendorHash` in `deploy/nixos/tiaris-authd-packages.nix`. See `modules.txt` for the module list.
- **Cargo crate hashes** come from the Nix dependency directories. Each
  `.cargo-checksum.json` records the package SHA-256 from the corresponding
  `Cargo.lock`. Nix leaves the individual file checksum map empty. Use
  `SHA256SUMS` to verify the complete archive.
  All three `Cargo.lock` SHA-256 digests and all crate hashes are listed in
  [PROVENANCE.json](PROVENANCE.json).
- **Crates from git** (`rsa-0.10.0`) have no package hash.
  PROVENANCE.json names the commit, and the Nix expression pins its content.

## 2. Package-to-archive mapping

### Go vendor archives (2 distinct `vendorHash`)

| Package(s) | Upstream | `modRoot` | Fixed `vendorHash` | Modules | Archive |
| --- | --- | --- | --- | --- | --- |
| `tiaris-authd-core` | `authd 0.6.4` | `.` | `sha256-Ugli5IdktIPtL5sgsCXX45p7dAHH5ytwCN270cVl76o=` | 59 vendored (59 in `modules.txt`) | `go/authd-core-0.6.4-go-vendor.tar.xz` (4.36 MiB) |
| `tiaris-authd-google`, `tiaris-authd-msentraid` | `authd 0.6.4` | `authd-oidc-brokers` | `sha256-s7LYHLNMVXMOS38OZy2IkHepkGaPeCrlIr68a8LWIqw=` | 59 vendored (60 in `modules.txt`) | `go/authd-oidc-brokers-0.6.4-go-vendor.tar.xz` (7.42 MiB) |

### Rust Cargo dependencies (3 `Cargo.lock` files, deduplicated)

Across 3 lockfiles, `232` crates appear more than once. We include each crate
once in the `1030`-crate archive
`cargo/cargo-vendor-crates.tar.xz.part00`, `cargo/cargo-vendor-crates.tar.xz.part01` (reassemble to `cargo/cargo-vendor-crates.tar.xz`, 97.78 MiB).

| Package | Upstream | `Cargo.lock` path | `Cargo.lock` SHA-256 | External crates |
| --- | --- | --- | --- | --- |
| `tiaris-authd-nss` | authd 0.6.4 | `Cargo.lock` | `f9e691f0b7ec7fc0…` | 181 |
| `tiaris-libhimmelblau` | authd 0.6.4 (`libhimmelblau 0.8.13`) | `authd-oidc-brokers/third_party/libhimmelblau/Cargo.lock` | `52c2813a3fa78012…` | 522 |
| `tiaris-himmelblau` | himmelblau 4.0.11 | `Cargo.lock` | `bf64069f4fe78d48…` | 586 |

## 3. Licence locations

The archives preserve the licence and notice files that upstream includes.
See [PROVENANCE.json](PROVENANCE.json) for the list of detected files.

- **Go modules:** Indexed under `go_vendors[].modules[].license_files`.
  Vendored module(s) with no standalone licence file (1): `authd-core:github.com/mattn/go-localereader`.
- **Cargo crates (1030 total):** See the licence
  expression in `Cargo.toml` (indexed under `cargo.crates[].license` and `license_files`).
  984 crates include standalone licence/notice
  files. For the other 46, consult `Cargo.toml`.
- **Top Cargo SPDX expressions:** `MIT OR Apache-2.0` (496), `MIT` (184), `Apache-2.0 OR MIT` (122), `MIT/Apache-2.0` (43), `MPL-2.0` (27), `Apache-2.0` (23), `Unicode-3.0` (20), `Apache-2.0 WITH LLVM-exception OR Apache-2.0 OR MIT` (13).
- **Archive contents** exclude Linux ELF binaries and symlinks. The crates retain
  their upstream cross-platform/test files (such as Windows import libraries or test
  fixtures) so `Cargo.lock` and `.cargo-checksum.json` verification stays exact.

## 4. Using the local dependency sources

Use the [Nix instructions](../BUILD.md) for the Tiaris packages. To inspect the upstream
projects with local Go and Cargo dependencies, start at the repository root with a matching
toolchain and native build dependencies installed. These examples use the NixOS 26.11 archives.

```bash
tar xf upstream/ddb397fda8b255035d717e1d2b9170f57a8edfc7/authd-0.6.4.tar.xz
tar xf upstream/ddb397fda8b255035d717e1d2b9170f57a8edfc7/himmelblau-4.0.11.tar.xz

# Go (authd-core)
tar xf dependencies/go/authd-core-0.6.4-go-vendor.tar.xz
mv authd-core-0.6.4-go-vendor authd-0.6.4/vendor
(cd authd-0.6.4 && go list -mod=vendor ./cmd/authd ./cmd/authctl)

# Go (authd-oidc-brokers)
tar xf dependencies/go/authd-oidc-brokers-0.6.4-go-vendor.tar.xz
mv authd-oidc-brokers-0.6.4-go-vendor authd-0.6.4/authd-oidc-brokers/vendor
(cd authd-0.6.4/authd-oidc-brokers && go list -mod=vendor -tags withgoogle ./cmd/authd-oidc)

# Rust projects share one directory of vendored sources.
cat dependencies/cargo/cargo-vendor-crates.tar.xz.part* > dependencies/cargo/cargo-vendor-crates.tar.xz
tar xf dependencies/cargo/cargo-vendor-crates.tar.xz
export CARGO_VENDOR="$PWD/cargo-vendor-crates"
cp authd-0.6.4/Cargo.lock authd-0.6.4/nss/Cargo.lock
cd authd-0.6.4/nss
cargo metadata --format-version 1 --offline --locked \
  --config 'source.crates-io.replace-with="vendored-sources"' \
  --config "source.vendored-sources.directory=\"$CARGO_VENDOR\""
```

Cargo finds a crate from git in the same directory once its configuration has the
lines of that crate's `.cargo-config`.
