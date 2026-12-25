# wRemoteDesktop

English · [简体中文](README_CN.md)

**wRemoteDesktop** (wRD) is one app for Windows, macOS, and Linux. Both people open the same app. **Get help** starts a Host session to share your screen. **Help someone** starts a Viewer session to control the other computer. Each session runs in a separate process and requires a one-time code and local approval on the Host. Video, input, clipboard text, chat, and files travel over WebRTC, with a TURN relay when needed.

## Start a session

1. Extract the client package for each computer. Open `wRemoteDesktop.exe` on Windows or `wRemoteDesktop.app` on macOS. On Linux, run `./wRemoteDesktop` in a logged-in graphical session.
2. On the computer being shared, choose **Get help → Get code**. Send the **12-digit assistance code** to the person helping. The default public service accepts guests without an account or credential file. Self-hosted services may require an operator-issued credential. [Guest access and managed Hosts (Chinese)](docs/signaling-public-plan.md#免登录访客)
3. Enter the code under **Help someone**, then choose **Connect**. On the computer being shared, review the request and choose **Allow sharing**. A code can be claimed once and expires after five minutes if unused.
4. Either person can open **Chat** in a separate window to exchange messages and files. Each file requires approval. Its card shows confirmed progress, recent speed and the final save result. Choose **Show in folder** to locate a saved file. If no save receipt arrives, check with the recipient before resending. The person at the Host can choose **Stop sharing** at any time. The Viewer can cancel a pending request, disconnect from an active session, and enter a new code in the same window.

| Host platform | First-time setup |
| --- | --- |
| Windows | Approve the request to share a regular desktop. To control elevated windows, choose **Grant full control…** on the Host, complete the Windows UAC prompt, and reconnect with the new code. |
| macOS | Log in and unlock the foreground desktop. Choose **Check permissions…** to grant Screen Recording and Accessibility access to **wRemoteDesktop**. After upgrading from the separate apps, you may need to grant access again. Reopen the app if macOS asks. You can help someone without these sharing permissions. |
| Linux | X11 requires Xorg with XTEST support. Wayland requires PipeWire and a desktop portal that supports RemoteDesktop and ScreenCast. After approving the request, select a screen and allow control in the system picker. |

Sound sharing starts off. Once a compatible Viewer connects, the Host user can select **Share this computer's sound**. Look for it on the sharing screen on macOS and Linux, or under **Assistance options** on Windows. Clearing it stops capture. Selecting it again resumes audio in the same session. Mac capture requires macOS 13 or later. Linux captures the default output monitor through PulseAudio or the PipeWire PulseAudio service. On Wayland, focus the checkbox and press **F12** on the Host to confirm the change.

wRemoteDesktop uses a fixed video bitrate ceiling by default. WebRTC adjusts the actual sending rate to network conditions. Experimental dynamic limits, device adaptation, and the quality menu are off by default.

Open **Menu → Settings / 设置…** on Windows and Linux, or press **⌘,** on macOS. Choose a language, incoming message behavior, audio playback, preferred video codec, receive limit, text clipboard direction and file transfer access. Language follows the system by default and updates on save. Other preferences apply to the next code or connection. To try VP9 when helping someone, choose **Video & network → Preferred video codec → Prefer VP9**. Each side tries hardware acceleration independently and falls back to libvpx when needed. If either side lacks support, the session can use another compatible codec.

On Windows, macOS and Linux X11, the person sharing can open **Details** on the sharing bar to pause or resume remote input. The screen stays visible. Chat, audio, clipboard and file transfer permissions stay the same.

Under **Settings → General → Sharing reminder**, choose 15, 30 (default) or 60 minutes, or **No time limit**. You can override this for a single request. Timed reminders pause remote input while the screen may remain visible. Sharing ends if you do not confirm within five minutes. **No time limit** skips these reminders and their timeout. You still approve each new connection locally and can stop sharing at any time.

The menu provides **About**, offline **Open-source licenses and notices**, live **Connection information**, and **Export diagnostics** with a preview. Diagnostics stay local until you choose to share the saved ZIP. [Menu and diagnostics guide (Chinese)](docs/support-menu.md)

## Choose a signaling service

The Host and Viewer default to `wrd.alundra.uk:443` and verify the HTTPS certificate chain and hostname. To use your own service, start both clients with the same `--signaling-server=hostname[:port]`. The port defaults to 443. For example, run `./wRemoteDesktop --signaling-server=assist.example.org` on Linux. The Host credential must be issued for the selected service.

You can also pass `--signaling-config=path` or place a client `signaling.conf` beside the executable (beside the `.app` on macOS). The lookup order is `--signaling-server`, `--signaling-config`, the adjacent configuration file, then the built-in address. A full invitation carries its own endpoint and certificate verification settings.

## Build from source

Place this repository at `src/remote_desktop` in a matching Chromium checkout, alongside `src/remoting`. The `master` release branch tracks desktop Chromium Stable and currently builds against **159.0.8154.112**. Run the following command from the Chromium `src` directory after setting up its build dependencies.

```sh
python3 remote_desktop/tools/build.py --platform linux-x64
```

The same script packages Windows x64, Linux x64, macOS arm64, and macOS x64 clients. A Linux or WSL build host with the cross-toolchains installed can build all four packages in one run. Each client includes the full ICU data. Build the shared signaling service separately from `master`. It can run on a Linux server without a graphical desktop. [Build, package, and verify (Chinese)](docs/build.md)

## Documentation

The following guides are in Simplified Chinese.

- [Desktop guide and troubleshooting](docs/desktop.md) covers permissions, file transfers, clipboard sync, video codecs, and rendering.
- [Self-hosted signaling and TURN](docs/signaling-public-plan.md) covers Host credentials, HTTPS and TURN/TLS on port 443, log rotation, and upgrade checks.
- [Public endpoint monitoring](docs/public-monitoring.md) covers certificates, protocol probes, relay traffic, and capacity alerts.
- [Desktop and protocol tests](docs/testing.md) cover both roles, consent, interoperability, and video.

## License

The original wRD code is copyright © 2026 wingerZYM and is available under the [BSD 3-Clause License](LICENSE). Chromium, WebRTC, and other third-party components retain their respective licenses and copyright notices.

Binary packages include the original project license and third-party notices. See [binary redistribution](docs/binary-distribution.md) for their locations, the self-built OpenH264 encoder and release obligations.

The application embeds the complete third-party notices for offline reading and export from **About → Open-source licenses and notices**. The package also includes this project’s `LICENSE`.
