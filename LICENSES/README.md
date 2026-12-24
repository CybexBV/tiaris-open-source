# Licence texts and dependency notices

Use each project's own notices and terms in the original archives. The files here include the main licence texts for the workstation components, plus [SPDX reference copies](https://github.com/spdx/license-list-data/tree/8ef412df51e71cd92dafdf837676973375627222/text) of the additional licences and exception named by the Rust dependencies. Reference texts can have placeholders for the author and date. They do not replace the original copyright notices.

The [dependency inventory](../dependencies/PROVENANCE.json) (for older releases [this one](../dependencies/himmelblau-3.1.10/PROVENANCE.json)) lists the versions, checksums and included licence files. Some published packages declare a licence but omit a separate licence file. These additional notices come from the upstream commits recorded in the Rust packages. The QR Code generator notice is the licence section of its upstream readme.

| Rust packages | Notice | Original |
| --- | --- | --- |
| asn1-rs-impl-0.2.0 | [Notice](notices/rusticata-asn1-rs.txt) | [Source](https://github.com/rusticata/asn1-rs/blob/a20e5f7319c896737ad0f2557037817b91ad854f/LICENSE-MIT) |
| binrw-0.15.0, binrw_derive-0.15.0 | [Notice](notices/jam1garner-binrw.txt) | [Source](https://github.com/jam1garner/binrw/blob/841f2bd17d8f15c2e5711484ca0a80c7a37e80b3/LICENSE) |
| binrw-0.15.2, binrw_derive-0.15.2 | [Notice](notices/jam1garner-binrw.txt) | [Source](https://github.com/jam1garner/binrw/blob/db9ef7bece9525057001edd260439fa2748287df/LICENSE) |
| bluez-async-0.8.2 | [Notice](notices/bluez-rs-bluez-async.txt) | [Source](https://github.com/bluez-rs/bluez-async/blob/6c0204b0e28804cc8b4937eec43cba9c72e0bfd5/LICENSE-MIT) |
| bluez-generated-0.4.0 | [Notice](notices/bluez-rs-bluez-async.txt) | [Source](https://github.com/bluez-rs/bluez-async/blob/0162fe1f036e7ceef218db49e8d034692b80f8ca/LICENSE-MIT) |
| browser-window-c-0.3.2 | [Notice](notices/bamilab-browser-window.txt) | [Source](https://github.com/bamilab/browser-window/blob/3ea05e6ee4493dc34d2f0ae073c0b7f3d81740c8/LICENSE) |
| keyutils-raw-0.4.0 | [Notice](notices/mathstuf-rust-keyutils.txt) | [Source](https://github.com/mathstuf/rust-keyutils/blob/fa2ebbd7e72e7827ab82bb894afcd26388691c74/LICENSE) |
| qrcodegen-1.8.0 | [Notice](notices/nayuki-QR-Code-generator.txt) | [Source](https://github.com/nayuki/QR-Code-generator/blob/720f62bddb7226106071d4728c292cb1df519ceb/Readme.markdown) |
| tonic-prost-0.14.2, tonic-prost-build-0.14.2 | [Notice](notices/hyperium-tonic.txt) | [Source](https://github.com/hyperium/tonic/blob/03894a2708c562d6b31c155b1ddc850510ed6c0e/LICENSE) |
| valuable-0.1.1 | [Notice](notices/tokio-rs-valuable.txt) | [Source](https://github.com/tokio-rs/valuable/blob/9efc29b6e58cef28f6566a47aa7e142a55fead77/LICENSE) |

For `ctap-types-0.4.0`, `qrcodegen-image-1.5.0` and `tracing-forest-0.3.1`, see their author and MIT licence declarations in the archived Cargo manifests and the [MIT text](MIT.txt). The [go-localereader v0.0.1 readme](https://github.com/mattn/go-localereader/blob/v0.0.1/README.md) in the authd core vendor archive names Yasuhiro Matsumoto and declares the MIT licence.
