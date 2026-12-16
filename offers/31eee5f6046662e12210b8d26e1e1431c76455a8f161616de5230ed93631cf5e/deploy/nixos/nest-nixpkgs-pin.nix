# The nixpkgs revision Nest builds Blueprint workstations from. It must equal
# the Nest repository's release/nixpkgs.nix; the Nest build asserts that the
# pinned Manage source carries the same revision before seeding its cache.
# Classroom qualification reads the revision from here, and a backend test ties
# the signed appliance validator's revision to it.
{
  revision = "74cc63f702f7d60a557e152a57b40fb1fd0f72ac";
  url = "https://github.com/NixOS/nixpkgs/archive/74cc63f702f7d60a557e152a57b40fb1fd0f72ac.tar.gz";
  sha256 = "102brk31m46v3p5n630zdl230ni0hjxrigc6n601k10rds8dqyfi";
}
