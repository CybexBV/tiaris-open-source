{ pkgs, systemd ? pkgs.systemd }:
let
  config.boot.initrd.systemd.package = systemd;
  cfg.manageSource = ../..;
          package = (pkgs.plymouth.override {
            systemd = config.boot.initrd.systemd.package;
          }).overrideAttrs (old: {
            # By content and a fixed name, like the splash's files: a path
            # into the signed source made this build depend on the whole
            # source, so every runtime compiled Plymouth again and the Nest's
            # cache seed (tiaris-workstation-cache-seeds.nix) never matched.
            patches = (old.patches or [ ]) ++ [
              (builtins.path {
                path = cfg.manageSource + "/deploy/nixos/tiaris-boot-splash/plymouth-frame-timer.patch";
                name = "plymouth-frame-timer.patch";
              })
            ];
          });
in package
