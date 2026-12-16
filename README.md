# Tiaris open source downloads

If your school uses Tiaris, you can get the source code for the workstation components listed below free of charge. No account is needed.

[Download the source archive](https://github.com/CybexBV/tiaris-open-source/archive/refs/heads/main.zip) · [Find a release](RELEASES.md) · [Build instructions](BUILD.md) · [Licence texts](LICENSES/)

1. Look up the Manage, Nest or workstation runtime version in the [release list](RELEASES.md). Manage prepares the Blueprint. The workstation runtime supplies the base system. They can come from different releases.
2. Open the linked folder under [offers](offers/). It contains the changes and build files for that version. Versions that share identical files use the same folder.
3. Get the [original source archives](upstream/) for the NixOS version your computer uses. For authd and Himmelblau, the [Go and Rust dependency sources](dependencies/) are also available. Earlier releases also use [sources for retired components](retired/). The [build instructions](BUILD.md) explain how the files fit together.

## What is included

Cybex BV maintains these changes for Tiaris. Each project's original copyright notices and licence terms are in its source archive. The table summarises the main licences. Some files and libraries have additional terms. The dates and versions in the [original publication history](HISTORY.md) identify which changes were distributed together.

| Component | Purpose of the Tiaris changes | Main licences |
| --- | --- | --- |
| Canonical authd, Ubuntu GNOME Shell and GNOME Desktop | Sign in with a school account | GPL v3, GPL v2 or later, LGPL |
| Himmelblau | Sign in with Microsoft Entra ID | GPL v3 or later |
| GNOME Kiosk and the Tiaris exam dock | Run an exam session and open permitted applications | GPL v2 or later |
| Mutter and the Classroom GNOME Shell extension | Manage the student desktop during a lesson | GPL v2 or later |
| Remote Assistance GNOME Shell extension | Show requests and let the user end a session | GPL v2 or later |
| Avahi | Recover from an interrupted start | LGPL v2.1 or later |
| Plymouth | Stop the animation timer when the login screen takes over | GPL v2 or later |
| libnice and GStreamer Bad Plug-ins | Handle remote assistance connections and close them cleanly | LGPL v2.1 or later, libnice also offers MPL v1.1 |
| udpcast | Build the older installer’s file transfer tools | GPL v2 and BSD 2-Clause |
| Classroom student application and Exam launcher | Show the earlier classroom controls and start exam applications | GPL v2 or later |
| Exam network filter and Squid | Apply the earlier exam network rules | GPL v2 for the filter, GPL v2 or later for Squid |
| AT-SPI and AppArmor | Use the earlier exam session’s accessibility and application policies | LGPL v2.1 or later for AT-SPI, GPL v2 and LGPL v2.1 for AppArmor |
| Nixpkgs | Package definitions and build environment | See the licence in each Nixpkgs archive |

## Licences for the changes

The files under `offers/` include Tiaris patches, Python patching scripts and Nix build instructions. The changes to each program follow that program's licence. For example, the changes to GNOME Kiosk and Mutter follow GPL v2 or later, and those to Avahi follow LGPL v2.1 or later. For a build file that covers several components, see the terms for each component it builds. Keep the copyright notices, licence texts and any more specific terms in the individual files. The [licence texts](LICENSES/) and the notices in the [original archives](upstream/) accompany these changes.

Only the components in a particular release and computer configuration apply. The files are provided without warranty to the extent allowed by the applicable licence. For a missing version or a problem using these sources, [open an issue](https://github.com/CybexBV/tiaris-open-source/issues/new) with your version number and the component name. Issues are public. Leave out personal information and computer identifiers.
