{ pkgs, lib ? pkgs.lib }:

let
  version = "0.6.4";
  src = pkgs.fetchgit {
    url = "https://github.com/canonical/authd.git";
    rev = "3be3d20b0fd55dfe1b90a6550f0aec4c024ca7bd";
    fetchSubmodules = true;
    hash = "sha256-ODOHXpqYXc13AIGdfWRatHNm27g6cz7sxd0NoN467a0=";
  };

  core = pkgs.buildGoModule {
    pname = "tiaris-authd-core";
    inherit version src;
    vendorHash = "sha256-Ugli5IdktIPtL5sgsCXX45p7dAHH5ytwCN270cVl76o=";
    nativeBuildInputs = [ pkgs.pkg-config ];
    buildInputs = [ pkgs.glib pkgs.libpwquality pkgs.linux-pam ];
    subPackages = [ "cmd/authd" "cmd/authctl" ];
    ldflags = [ "-s" "-w" "-X=github.com/canonical/authd/internal/consts.Version=${version}" ];
    doCheck = false;
    postBuild = ''
      go build -tags go_pam_module \
        -ldflags='-extldflags -Wl,-soname,pam_authd.so' \
        -buildmode=c-shared -o pam_authd.so ./pam
    '';
    postInstall = ''
      install -Dm644 pam_authd.so $out/lib/security/pam_authd.so
    '';
  };

  nss = pkgs.rustPlatform.buildRustPackage {
    pname = "tiaris-authd-nss";
    inherit version src;
    cargoRoot = "nss";
    cargoLock.lockFile = "${src}/Cargo.lock";
    nativeBuildInputs = [ pkgs.protobuf ];
    postPatch = ''cp Cargo.lock nss/Cargo.lock'';
    doCheck = false;
    postInstall = ''
      mkdir -p $out/lib
      mv $out/lib/libnss_authd.so $out/lib/libnss_authd.so.2
    '';
  };

  brokerPostPatch = ''
    substituteInPlace authd-oidc-brokers/internal/broker/broker.go \
      --replace-fail $'\t"fmt"\n' $'\t"fmt"\n\t"os"\n'
    substituteInPlace authd-oidc-brokers/internal/broker/broker.go \
      --replace-fail 'layout["renders_qrcode"] == "false"' \
        'layout["renders_qrcode"] == "false" || os.Getenv("TIARIS_AUTHD_SHOW_QR") == "false"'

    # All provider variants are launched by one policy-driven service. Give
    # them one stable D-Bus address so authd does not need a rebuild when an
    # administrator changes the school identity provider.
    for constants in authd-oidc-brokers/internal/consts/google.go \
      authd-oidc-brokers/internal/consts/msentraid.go \
      authd-oidc-brokers/internal/consts/oidc.go; do
      sed -i -E \
        -e 's#DbusName = "[^"]+"#DbusName = "com.tiaris.authd.Directory"#' \
        -e 's#DbusObject = "[^"]+"#DbusObject = "/com/tiaris/authd/Directory"#' \
        "$constants"
    done
  '';

  mkBroker = { pname, tags ? [ ], binaryName }:
    pkgs.buildGoModule {
      inherit pname version src tags;
      modRoot = "authd-oidc-brokers";
      vendorHash = "sha256-s7LYHLNMVXMOS38OZy2IkHepkGaPeCrlIr68a8LWIqw=";
      subPackages = [ "cmd/authd-oidc" ];
      ldflags = [
        "-s"
        "-w"
        "-X=github.com/canonical/authd/authd-oidc-brokers/internal/consts.Version=${version}"
      ];
      doCheck = false;
      postPatch = brokerPostPatch;
      postInstall = ''
        if [ "${binaryName}" != authd-oidc ]; then
          mv $out/bin/authd-oidc $out/bin/${binaryName}
        fi
      '';
    };

  googleBroker = mkBroker {
    pname = "tiaris-authd-google";
    tags = [ "withgoogle" ];
    binaryName = "authd-google";
  };

  himmelblau = pkgs.rustPlatform.buildRustPackage {
    pname = "tiaris-libhimmelblau";
    version = "0.8.13";
    inherit src;
    sourceRoot = "${src.name}/authd-oidc-brokers/third_party/libhimmelblau";
    cargoLock.lockFile = "${src}/authd-oidc-brokers/third_party/libhimmelblau/Cargo.lock";
    nativeBuildInputs = [ pkgs.cargo-c pkgs.pkg-config ];
    buildInputs = [ pkgs.openssl ];
    doCheck = false;
    buildPhase = ''
      runHook preBuild
      cargo cbuild --offline --release --lib \
        --features=broker,changepassword,on_behalf_of
      runHook postBuild
    '';
    installPhase = ''
      runHook preInstall
      library=$(find target -path '*/release/libhimmelblau.so' -print -quit)
      header=$(find target -path '*/release/himmelblau.h' -print -quit)
      test -n "$library"
      test -n "$header"
      install -Dm755 "$library" $out/lib/libhimmelblau.so.0
      ln -s libhimmelblau.so.0 $out/lib/libhimmelblau.so
      install -Dm644 "$header" $out/include/himmelblau.h
      runHook postInstall
    '';
  };

  entraBroker = pkgs.buildGoModule {
    pname = "tiaris-authd-msentraid";
    inherit version src;
    modRoot = "authd-oidc-brokers";
    vendorHash = "sha256-s7LYHLNMVXMOS38OZy2IkHepkGaPeCrlIr68a8LWIqw=";
    subPackages = [ "cmd/authd-oidc" ];
    tags = [ "withmsentraid" "release" ];
    nativeBuildInputs = [ pkgs.pkg-config ];
    buildInputs = [ himmelblau ];
    CGO_CFLAGS = "-I${himmelblau}/include";
    CGO_LDFLAGS = "-L${himmelblau}/lib -lhimmelblau";
    ldflags = [
      "-s"
      "-w"
      "-X=github.com/canonical/authd/authd-oidc-brokers/internal/consts.Version=${version}"
    ];
    doCheck = false;
    postPatch = brokerPostPatch + ''
      cp ${himmelblau}/include/himmelblau.h \
        authd-oidc-brokers/internal/providers/msentraid/himmelblau/himmelblau.h
    '';
    postInstall = ''
      mv $out/bin/authd-oidc $out/bin/authd-msentraid
    '';
  };

  # Ubuntu's GNOME Shell carries the authd login patches. Its release follows
  # the pinned Mutter: NixOS 26.05 has GNOME 50 (Ubuntu 26.04 "resolute",
  # with Ubuntu's gnome-desktop), 26.11 GNOME 51 (Ubuntu 26.10 "tenacious",
  # whose gnome-desktop is Debian's, i.e. the nixpkgs one).
  ubuntu = {
    "50" = {
      shell = { version = "50.1"; rev = "c4e23580aea94ee5a0c297e60151b0c542cbdba7";
        hash = "sha256-obHgi2c1mHsXybieMuMDW67TEoNFIpgToHRSvjccVZE="; };
      desktop = { version = "44.5"; rev = "38d78261c7c0066c3a35cee7c61c0649bcdfa89c";
        hash = "sha256-jRnSQn6B07JPhPNl4VBCviS1+UgdDvzlHDUt3QXNnAM="; };
    };
    "51" = {
      shell = { version = "51.0"; rev = "900a4e984662b34dc1a7063d160ce035dbfb905a";
        hash = "sha256-tlKP9xiHPO0hJvwBRk09zwzZi4a8Zc5F4ffmZX7cl70="; };
      desktop = null;
      # Ubuntu loads the greeter logo in a try block, where nixpkgs'
      # greeter-logo-size.patch no longer applies; postPatch makes its change.
      logoInPostPatch = true;
    };
  }.${lib.versions.major pkgs.gnome-shell.version}
    or (throw "tiaris-authd: no Ubuntu authd GNOME Shell for GNOME ${pkgs.gnome-shell.version}");

  gnomeDesktop = if ubuntu.desktop == null then pkgs.gnome-desktop else pkgs.gnome-desktop.overrideAttrs (old: {
    version = "${ubuntu.desktop.version}-tiaris-authd";
    src = pkgs.fetchgit {
      url = "https://git.launchpad.net/ubuntu/+source/gnome-desktop";
      inherit (ubuntu.desktop) rev hash;
    };
  });

  logoInPostPatch = ubuntu.logoInPostPatch or false;
  gnomeShell = pkgs.gnome-shell.overrideAttrs (old: {
    version = "${ubuntu.shell.version}-tiaris-authd";
    patches = if !logoInPostPatch then old.patches else
      builtins.filter (patch: baseNameOf (toString patch) != "greeter-logo-size.patch") old.patches;
    src = pkgs.fetchgit {
      url = "https://git.launchpad.net/ubuntu/+source/gnome-shell";
      inherit (ubuntu.shell) rev hash;
    };
    nativeBuildInputs = old.nativeBuildInputs ++ [ pkgs.terser ];
    buildInputs = builtins.filter
      (package: (package.pname or "") != "gnome-desktop")
      old.buildInputs ++ [ gnomeDesktop ];
    postPatch = old.postPatch + ''
      # Ubuntu's brown accent extension is unrelated to authd and requires an
      # Ubuntu-only schemas patch. Keep the stock NixOS accent enum instead.
      sed -i '/ST_SYSTEM_ACCENT_COLOR_BROWN/d' src/st/st-settings.h
      sed -i '/case ST_SYSTEM_ACCENT_COLOR_BROWN:/,+4d' src/st/st-theme-context.c
    '' + lib.optionalString logoInPostPatch ''
      # greeter-logo-size.patch: the greeter logo 48 pixels high.
      sed -i -e "/^const _SESSION_TYPE_SECTION_NAME = /a const _LOGO_ICON_HEIGHT = 48;" \
        -e '/^ *this\._logoFile,$/{n;s/^\( *\)-1, -1,$/\1-1, _LOGO_ICON_HEIGHT,/}' js/gdm/loginDialog.js
      test "$(grep -c '_LOGO_ICON_HEIGHT' js/gdm/loginDialog.js)" = 2
    '';
    # Ubuntu's gdm_alternatives patch makes the `gdm` session mode load
    # gdm-{theme,icons}.gresource, which on Ubuntu are dpkg alternatives symlinks
    # (debian/gnome-shell-common.alternatives) rather than build outputs. Without
    # them the greeter throws in init.js and aborts, GDM retries six times and
    # gives up, and the machine sits at a black screen with display-manager
    # still "active". Recreate Ubuntu's default alternatives.
    postInstall = (old.postInstall or "") + ''
      ln -s gnome-shell-theme.gresource $out/share/gnome-shell/gdm-theme.gresource
      ln -s gnome-shell-icons.gresource $out/share/gnome-shell/gdm-icons.gresource
    '';
  });
in
{
  inherit core entraBroker gnomeDesktop gnomeShell googleBroker himmelblau nss src version;
}
