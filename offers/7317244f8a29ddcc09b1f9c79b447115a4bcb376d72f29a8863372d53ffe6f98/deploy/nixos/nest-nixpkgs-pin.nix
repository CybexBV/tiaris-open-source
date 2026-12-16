# The nixpkgs revision Nest builds Blueprint workstations from. It must equal
# the Nest repository's release/nixpkgs.nix; the Nest build asserts that the
# pinned Manage source carries the same revision before seeding its cache.
# Classroom qualification reads the revision from here, and Manage accepts
# signed Nest appliance releases built on this revision or a `previous` one
# (src/nest_appliance/nixos_contract.rs).
{
  revision = "74cc63f702f7d60a557e152a57b40fb1fd0f72ac";
  url = "https://github.com/NixOS/nixpkgs/archive/74cc63f702f7d60a557e152a57b40fb1fd0f72ac.tar.gz";
  sha256 = "102brk31m46v3p5n630zdl230ni0hjxrigc6n601k10rds8dqyfi";
  # The NixOS release of `revision` and its commit time, `lastModified` of
  # `nix flake metadata github:NixOS/nixpkgs/<revision> --json`.
  release = "26.05";
  lastModified = 1783549019;
  # Pins of an earlier NixOS release Nests still build Blueprints on while
  # Tiaris moves organizations to `release`, one per line:
  #   { revision = "<40 hex>"; release = "26.05"; lastModified = <seconds>; }
  # Empty outside a move. docs/software-updates.md, "A new NixOS release".
  previous = [
  ];
}
