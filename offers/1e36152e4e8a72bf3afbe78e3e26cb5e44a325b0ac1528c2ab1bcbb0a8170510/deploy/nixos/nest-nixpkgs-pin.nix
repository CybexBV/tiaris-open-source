# The nixpkgs revision Nest builds Blueprint workstations from. It must equal
# the Nest repository's release/nixpkgs.nix; the Nest build asserts that the
# pinned Manage source carries the same revision before seeding its cache.
# Classroom qualification reads the revision from here. Manage accepts signed
# Nest appliance releases built on this revision, a `previous` one, or an
# earlier appliance pin it keeps itself (EARLIER_APPLIANCE_PINS in
# src/nest_appliance/nixos_contract.rs), so emptying `previous` never strands
# a Nest that still needs a stepping stone built on that pin.
{
  revision = "ddb397fda8b255035d717e1d2b9170f57a8edfc7";
  url = "https://github.com/NixOS/nixpkgs/archive/ddb397fda8b255035d717e1d2b9170f57a8edfc7.tar.gz";
  sha256 = "0yfbj9wd1yr6njyzmhcyzfsmc669z8a501ap3364nynj9xs6pk0v";
  # The NixOS release of `revision` and its commit time, `lastModified` of
  # `nix flake metadata github:NixOS/nixpkgs/<revision> --json`.
  release = "26.11";
  lastModified = 1796208495;
  # Pins of an earlier NixOS release Nests still build Blueprints on while
  # Tiaris moves organizations to `release`, one per line:
  #   { revision = "<40 hex>"; release = "26.05"; lastModified = <seconds>; }
  # Empty outside a move. docs/software-updates.md, "A new NixOS release".
  previous = [
    { revision = "74cc63f702f7d60a557e152a57b40fb1fd0f72ac"; release = "26.05"; lastModified = 1783549019; }
  ];
}
