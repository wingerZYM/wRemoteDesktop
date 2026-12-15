# Redistributing the desktop binaries

Each client embeds the complete redistribution texts. Open **About → Open-source licenses and notices** to read them offline, search them, or export the original `LICENSE`, `THIRD_PARTY_NOTICES.txt` and `RUST_LIBRARY_NOTICES.html` in a ZIP. The package also keeps the project `LICENSE` at its top level. On macOS the notices are inside the signed executable. See the [menu guide](support-menu.md).

The build queries GN for the transitive dependencies of `wRemoteDesktop` on Windows, Linux and macOS, checks Ninja inputs for sources compiled outside their component directories, reads Chromium's component metadata and includes notices for embedded data and runtimes. A target's combined notice may also name build-time dependencies. It names more components than any one executable necessarily contains. The package contains the texts that were present when it was built and can be read offline.

## OpenH264 in the 159 packages

The Windows, macOS and Linux Hosts compile OpenH264 v2.7.0 from the Chromium checkout and link it as their software H.264 encoder. Selecting AV1 by default or using hardware H.264 during a session leaves this encoder in the distributed executable. [Host encoder build target](../host/codec/BUILD.gn)

* **Copyright.** BSD-2-Clause allows source and binary redistribution, including commercial distribution. A binary distribution must reproduce the applicable copyright notice, conditions and disclaimer in its documentation or other accompanying materials. The notices generator includes the vendored `third_party/openh264/src/LICENSE` in full. [OpenH264 source license](https://github.com/cisco/openh264/blob/v2.7.0/LICENSE)
* **AVC patents.** The publisher of a source-built encoder is responsible for any applicable AVC patent licensing and fees. Cisco does not cover this distribution under its AVC patent-pool arrangement. Before uploading these binaries to Releases, determine the coverage needed for the intended markets and distribution, including for a free download. [Cisco FAQ](https://www.openh264.org/faq.html)
* **Cisco-provided module.** Using Cisco's arrangement would require changing the integration. The end user's device must download the official module separately from Cisco. The user must be able to enable, disable and re-enable it, the control must display Cisco's prescribed attribution, and the licensing area or EULA must reproduce the prescribed text. Mirroring the module on GitHub or adding its binary license to a self-build does not provide this coverage. [Cisco binary terms](https://www.openh264.org/BINARY_LICENSE.txt)

## Preparing a Release

Record the public wRD source revision, Chromium tag, matching DEPS revisions, build options and any downstream changes for the binaries being uploaded. Preserve the corresponding source and build instructions. The 159 link inputs include FFmpeg static libraries. When a binary includes LGPL-covered code, review the applicable corresponding-source and relinking requirements and make the required materials available with the release. A notice alone does not satisfy those requirements. Review source-availability obligations for any MPL-covered components included in the binary as well. [FFmpeg distribution guidance](https://ffmpeg.org/legal.html) · [LGPL 2.1, sections 4–6](https://www.gnu.org/licenses/old-licenses/lgpl-2.1.en.html) · [MPL 2.0, section 3.2](https://www.mozilla.org/en-US/MPL/2.0/)

To check the actual archives against the matching checkout, run from Chromium's `src` directory on a shell that expands wildcards:

```sh
python3 remote_desktop/tests/verify_package_notices.py --src-root . \
  --build-dir out/wrd-build/win-x64 remote_desktop/out/dist/wRD-*-159-win-x64.zip
```
