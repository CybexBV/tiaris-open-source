{ pkgs, systemd ? pkgs.systemd }:
let
  config.boot.initrd.systemd.package = systemd;
  cfg.manageSource = ../..;
          package = (pkgs.plymouth.override {
            systemd = config.boot.initrd.systemd.package;
          }).overrideAttrs (old: {
            patches = (old.patches or [ ]) ++ [
              (cfg.manageSource + "/deploy/nixos/tiaris-boot-splash/plymouth-frame-timer.patch")
            ];
          });
in package
