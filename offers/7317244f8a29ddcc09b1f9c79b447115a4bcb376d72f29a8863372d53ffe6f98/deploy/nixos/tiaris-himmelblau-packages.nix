{ pkgs, lib ? pkgs.lib }:

# Himmelblau: Microsoft Entra ID workstation login through himmelblaud.
#
# Kept separate from tiaris-authd-packages.nix on purpose. The two share no
# upstream, no build system, and no license lineage, and each is inlined into
# the self-contained Nest desktop module by an exact string substitution --
# one file per substitution keeps that mapping legible.
#
# GPL-3.0-or-later. The derivation below is adapted from upstream's own
# nix/packages/himmelblau.nix at this tag, which makes it a derived work of a
# GPL expression: it belongs in the source-offer repo alongside the binaries we
# convey. See docs/gpl-source-offer.md in the Manage repository.
#
# We build only the login path. Upstream's package also builds the SSO broker,
# the O365 launchers, and the QR greeter, which drag in nodejs and
# teams-for-linux for functionality no Tiaris workstation uses.

let
  version = "3.1.10";
  src = pkgs.fetchgit {
    url = "https://github.com/himmelblau-idm/himmelblau.git";
    # Tag 3.1.10. No .gitmodules at this rev, so no fetchSubmodules; the SSSD
    # idmap C sources are vendored in-tree under src/idmap.
    rev = "5d5bca33c5372d8193ecab60c572111745303fee";
    hash = "sha256-90agkKpNffoA93nzRnp6bzbJYINtN6unuYb8CpVuKi8=";
  };

  himmelblau = pkgs.rustPlatform.buildRustPackage ({
    pname = "tiaris-himmelblau";
    inherit version src;

    # Cargo.lock at this rev has no git sources, so allowBuiltinFetchGit is not
    # needed. If a later pin bump fails the vendor step, that is the reason.
    cargoLock.lockFile = "${src}/Cargo.lock";

    nativeBuildInputs = [
      pkgs.pkg-config
      # src/idmap/build.rs runs bindgen over the vendored sss_idmap headers.
      pkgs.rustPlatform.bindgenHook
      # src/common/build.rs shells out to scripts/gen_param_code.py to generate
      # the config parser from docs-xml/himmelblauconf.
      pkgs.python3
    ];

    # Not derivable by inspection: talloc, tevent, ding-libs, libunistring,
    # pcre2, and ldb are all pulled in by the vendored SSSD idmap C code rather
    # than by any Rust dependency.
    buildInputs = [
      pkgs.talloc
      pkgs.tevent
      pkgs.ding-libs
      pkgs.libunistring
      pkgs.sqlite.dev
      pkgs.openssl.dev
      pkgs.libcap.dev
      pkgs.ldb.dev
      pkgs.krb5.dev
      pkgs.pcre2.dev
      pkgs.pam
      pkgs.dbus.dev
      pkgs.udev.dev
    ];

    # src/daemon depends on himmelblau-selinux, whose build fails without
    # checkpolicy and semodule-utils. NixOS carries no SELinux policy, so the
    # module pins selinux = false at runtime as well.
    env.HIMMELBLAU_ALLOW_MISSING_SELINUX = "1";

    cargoBuildFlags = [
      "--package" "himmelblaud"
      "--package" "aad-tool"
      "--package" "pam_himmelblau"
      "--package" "nss_himmelblau"
    ];

    doCheck = false;

    postInstall = ''
      # glibc dlopens libnss_<service>.so.2; cargo emits the unversioned name.
      # Same rename as the authd NSS module.
      ln -s libnss_himmelblau.so $out/lib/libnss_himmelblau.so.2

      # Upstream leaves the PAM module at $out/lib/libpam_himmelblau.so and its
      # own NixOS module references that path, while Debian installs it as
      # pam_himmelblau.so under lib/security. Provide both so either spelling
      # in a PAM stack resolves.
      install -Dm755 $out/lib/libpam_himmelblau.so $out/lib/security/pam_himmelblau.so
      ln -s pam_himmelblau.so $out/lib/security/libpam_himmelblau.so

      install -Dm644 man/man1/aad-tool.1 $out/share/man/man1/aad-tool.1
      install -Dm644 man/man5/himmelblau.conf.5 $out/share/man/man5/himmelblau.conf.5
      install -Dm644 man/man8/himmelblaud.8 $out/share/man/man8/himmelblaud.8
      install -Dm644 man/man8/himmelblaud_tasks.8 $out/share/man/man8/himmelblaud_tasks.8
      install -Dm644 man/man8/pam_himmelblau.8 $out/share/man/man8/pam_himmelblau.8
    '';

    meta = {
      description = "Microsoft Entra ID authentication for Tiaris workstations";
      homepage = "https://github.com/himmelblau-idm/himmelblau";
      license = lib.licenses.gpl3Plus;
      platforms = lib.platforms.linux;
    };
  } // lib.optionalAttrs (lib.versionAtLeast pkgs.rustc.version "1.96") {
    # Rust 1.96 and later (NixOS 26.11) flag bindgen's malloc/realloc
    # declarations (c_ulong for size_t, the same type on Linux) through
    # suspicious_runtime_symbol_definitions, which idmap's deny(warnings)
    # makes an error. Older compilers build the unchanged derivation.
    postPatch = ''
      substituteInPlace src/idmap/src/lib.rs --replace-fail '#![deny(warnings)]' \
        '#![deny(warnings)]
      #![allow(unknown_lints, suspicious_runtime_symbol_definitions)]'
    '';
  });
in
{
  inherit himmelblau src version;
}
