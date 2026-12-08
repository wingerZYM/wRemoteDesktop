# wRD Remote Assistance

English · [简体中文](README_CN.md)

wRD lets two people share and control a desktop across Windows, macOS, and Linux. The person sharing their desktop runs **wRDHost**. The person helping runs **wRDViewer**. Each session starts with a one-time code and requires approval on the Host. Video, keyboard and mouse input, clipboard text, chat, and files travel over WebRTC, with a TURN relay when the network requires one.

## Start a session

1. Extract the client package for each computer. Open the appropriate `.exe` on Windows or `.app` on macOS. On Linux, run `./wRDHost` or `./wRDViewer` in a logged-in graphical session.
2. Open the Host and send its **12-digit assistance code** to the person helping. The Host needs a registration credential issued by the service operator. By default it reads `.wrd-host-grant` from the current user's home directory. The Viewer only needs the assistance code. [Issue and install a Host credential (Chinese)](docs/signaling-public-plan.md#给-host-签发建房凭据)
3. Enter the code in the Viewer and choose **Connect**. On the Host, review the request and choose **Allow sharing**. A code can be claimed once and expires after five minutes if unused.
4. Either person can open **Chat** in a separate window to exchange messages and files. The person at the Host can choose **Stop sharing** at any time. The Viewer can cancel a pending request, disconnect from an active session, and enter a new code in the same window.

| Host platform | First-time setup |
| --- | --- |
| Windows | Approve the request to share a regular desktop. To control elevated windows, choose **Grant full control…** on the Host, complete the Windows UAC prompt, and reconnect with the new code. |
| macOS | Log in and unlock the foreground desktop. Choose **Check permissions…** on the Host to open System Settings and grant Screen Recording and Accessibility access. Reopen the app if macOS asks. |
| Linux | X11 requires Xorg with XTEST support. Wayland requires PipeWire and a desktop portal that supports RemoteDesktop and ScreenCast. After approving the request, select a screen and allow control in the system picker. |

The interface follows the system language by default. On Windows and Linux, switch between English and Simplified Chinese under **Settings → Language / 语言**. On macOS, use the application menu.

## Choose a signaling service

The Host and Viewer default to `wrd.alundra.uk:443` and verify the HTTPS certificate chain and hostname. To use your own service, start both clients with the same `--signaling-server=hostname[:port]`. The port defaults to 443. For example, run `./wRDViewer --signaling-server=assist.example.org` on Linux. The Host credential must be issued for the selected service.

You can also pass `--signaling-config=path` or place a client `signaling.conf` beside the executable (beside the `.app` on macOS). The lookup order is `--signaling-server`, `--signaling-config`, the adjacent configuration file, then the built-in address. A full invitation carries its own endpoint and certificate verification settings.

## Build from source

Place this repository at `src/remote_desktop` in a matching Chromium checkout, alongside `src/remoting`. The `master` release branch tracks desktop Chromium Stable and currently builds against **159.0.8154.100**. Run the following command from the Chromium `src` directory after setting up its build dependencies.

```sh
python3 remote_desktop/tools/build.py --platform linux-x64
```

The same script packages Windows x64, Linux x64, macOS arm64, and macOS x64 clients. A Linux or WSL build host with the cross-toolchains installed can build all four packages in one run. Each client includes the full ICU data. Build the shared signaling service separately from `master`. It can run on a Linux server without a graphical desktop. [Build, package, and verify (Chinese)](docs/build.md)

## Documentation

The following guides are in Simplified Chinese.

- [Desktop guide and troubleshooting](docs/desktop.md) covers permissions, file transfers, clipboard sync, video codecs, and rendering.
- [Self-hosted signaling and TURN](docs/signaling-public-plan.md) covers Host credentials, HTTPS and TURN/TLS on port 443, log rotation, and upgrade checks.
- [Public endpoint monitoring](docs/public-monitoring.md) covers certificates, protocol probes, relay traffic, and capacity alerts.
- [Release roadmap](docs/release-roadmap.md) covers Chromium baselines, interoperability, unattended access, and planned Electron integration.

## License

The original wRD code is copyright © 2026 wingerZYM and is available under the [BSD 3-Clause License](LICENSE). Chromium, WebRTC, and other third-party components retain their respective licenses and copyright notices.

Binary packages include the original project license and third-party notices. See [binary redistribution](docs/binary-distribution.md) for their locations, the self-built OpenH264 encoder and release obligations.
