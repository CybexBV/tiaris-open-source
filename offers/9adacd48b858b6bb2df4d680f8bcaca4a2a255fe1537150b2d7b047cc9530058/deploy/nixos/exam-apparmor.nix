{ pkgs }:
let
  inherit (pkgs) lib;
  apparmorSource = pkgs.fetchurl {
    url = "https://gitlab.com/apparmor/apparmor/-/archive/v5.0.0/apparmor-v5.0.0.tar.gz";
    hash = "sha256-N0lMNkC67KkwGHm6pvdBJyxXrBIewfw7xCtKJ/W7k74=";
  };
  apparmorLibrary = pkgs.libapparmor.overrideAttrs {
    version = "5.0.0";
    src = apparmorSource;
    sourceRoot = "apparmor-v5.0.0/libraries/libapparmor";
  };
  apparmorParser = pkgs.apparmor-parser;
  newerParser = parser: (parser.override { libapparmor = apparmorLibrary; }).overrideAttrs (old: {
    # AppArmor 5 compresses policy caches with zstd; 4.1's package inputs
    # predate that required header and linker dependency.
    buildInputs = (old.buildInputs or [ ]) ++ [ pkgs.zstd ];
    # Upstream 5 moved the loader helpers out of parser/. Preserve the
    # nixpkgs path fixes and the helper consumed by aa-teardown.
    postPatch = lib.replaceStrings [ "rc.apparmor.functions" ] [ "../init/rc.apparmor.functions" ] old.postPatch;
    # Bison's C skeleton calls the variadic yyerror with its message as a
    # format string. Generate it first, then pass that message as data.
    # Preserve format-security hardening and all upstream parser tests.
    preBuild = (old.preBuild or "") + ''
      make USE_SYSTEM=1 INCLUDEDIR=${apparmorLibrary}/include parser_yacc.c
      substituteInPlace parser_yacc.c \
        --replace-fail 'yyerror (yymsgp);' 'yyerror ("%s", yymsgp);'
    '';
    postInstall = (old.postInstall or "") + ''
      install -Dm755 ../init/rc.apparmor.functions "$out/lib/apparmor/rc.apparmor.functions"
    '';
  });
  apparmorAbi = pkgs.runCommand "tiaris-exam-apparmor-abi-5.0" { } ''
    tar -xOf ${apparmorSource} apparmor-v5.0.0/profiles/apparmor.d/abi/5.0 > "$out"
  '';
in {
  libapparmor = apparmorLibrary;
  apparmor-parser = newerParser pkgs.apparmor-parser;
  inherit apparmorAbi;
}
