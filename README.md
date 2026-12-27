<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/logo-dark.svg">
    <img src="assets/logo.svg" alt="FaceLogon logo" width="128" height="128">
  </picture>
</p>

<h1 align="center">FaceLogon</h1>

<p align="center"><b>Face unlock for Windows with the webcam you already have.</b></p>

<p align="center">
  <a href="https://github.com/El1yeff1/FaceLogon/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/El1yeff1/FaceLogon?label=release&color=000"></a>
  <a href="https://github.com/El1yeff1/FaceLogon/releases"><img alt="Downloads" src="https://img.shields.io/github/downloads/El1yeff1/FaceLogon/total?color=000"></a>
  <a href="https://github.com/El1yeff1/FaceLogon/actions/workflows/core-tests.yml"><img alt="Core tests" src="https://github.com/El1yeff1/FaceLogon/actions/workflows/core-tests.yml/badge.svg"></a>
  <a href="LICENSE"><img alt="License: MIT" src="https://img.shields.io/badge/license-MIT-000"></a>
  <img alt="Windows 10 / 11" src="https://img.shields.io/badge/platform-Windows%2010%20%7C%2011-000?logo=windows">
  <img alt="C++17" src="https://img.shields.io/badge/C%2B%2B-17-000?logo=cplusplus">
  <img alt="OpenCV 4.10" src="https://img.shields.io/badge/OpenCV-4.10-000?logo=opencv">
</p>

<p align="center">
  <a href="https://github.com/El1yeff1/FaceLogon/releases/latest"><img alt="Download for Windows" src="https://img.shields.io/badge/Download-FaceLogon%20for%20Windows-000?style=for-the-badge&logo=windows&logoColor=white"></a>
</p>

FaceLogon adds a **Face unlock** tile to the Windows 10 and 11 sign-in and lock screens. It works with an ordinary RGB webcam, so laptops without a Windows Hello infrared camera can unlock with a glance too. Your password and PIN keep working exactly as before.

## Features

- **Face unlock** on the sign-in and lock screens, typically within a couple of seconds.
- **Multi-layer anti-spoofing (v1.3.0)**: two MiniFASNet models, an additional face crop, natural 3D movement, blink and smile detection, partial phone-border detection, periodic screen-pattern detection, comparison of face and surrounding movement, and brightness checks.
- **Comfortable sign-in**: look at the camera normally. FaceLogon accepts natural small movements, a blink, or a slight smile. The default mode does not ask you to turn your head.
- **10 second scan limit**: the camera turns off after 10 seconds without a match. Click the tile to try again.
- **Up to 3 face samples** per account, for example with and without glasses.
- **Verification view**: shows the same liveness checks used for sign-in, with up to 150 actual points tracked on the face and the current status of each check.
- **Scan animation**: a small panel slides down from the top of the screen while the scan runs and shows a check or a cross.
- **Your password always works**: FaceLogon never hides the password or PIN tiles.
- **Protected storage**: the Windows password is kept as an LSA secret that only SYSTEM can read. Face data is readable only by SYSTEM and administrators.

## How it works

```mermaid
flowchart LR
    A[Webcam] --> B
    subgraph B [FaceLogonHelper.exe]
        direction LR
        B1[YuNet<br/>face detection] --> B2[MiniFASNet x2<br/>anti-spoofing]
        B2 --> B3[Optical flow<br/>depth check]
        B3 --> B4[SFace<br/>face embedding]
    end
    B --> C[Credential Provider<br/>FaceLogonCredProv.dll]
    C --> D[Windows sign-in]
```

1. When you choose the Face unlock tile, the credential provider starts a small helper process. The camera work happens there, so a camera or driver problem cannot crash the sign-in screen.
2. The helper finds your face with **YuNet**. Two **MiniFASNet** networks score whether it is a live face or a print or screen. Additional checks look for screens and photos. The scan also needs natural 3D movement, a blink, or a slight smile. **SFace** turns the face into a 128-number embedding.
3. The credential provider compares the embedding with your enrolled samples. On a match it hands the stored password to Windows, which signs you in.

## Built with

<p>
  <img alt="C++" src="https://skillicons.dev/icons?i=cpp">
  <img alt="Windows" src="https://skillicons.dev/icons?i=windows">
  <img alt="OpenCV" src="https://skillicons.dev/icons?i=opencv">
  <img alt="CMake" src="https://skillicons.dev/icons?i=cmake">
  <img alt="PowerShell" src="https://skillicons.dev/icons?i=powershell">
</p>
<p>
  <img alt="Win32 / COM" src="https://img.shields.io/badge/Win32%20%2F%20COM-Credential%20Provider-0078D4?logo=windows">
  <img alt="ONNX" src="https://img.shields.io/badge/ONNX-models-005CED?logo=onnx">
  <img alt="NSIS" src="https://img.shields.io/badge/NSIS-installer-555">
</p>

## Install

1. Download **FaceLogon-1.3.0-x64-setup.exe** from the [latest release](https://github.com/El1yeff1/FaceLogon/releases/latest).
2. Run it and approve the administrator prompt.
3. Open **FaceLogon** from the Start menu (setup can open it for you).
4. Type your Windows password and click **Enroll face**. Look at the camera for a few seconds.
5. Press **Win + L** and choose **Face unlock**.

Requirements: 64-bit Windows 10 or 11, a webcam, and camera access for desktop apps (Settings, Privacy & security, Camera).

> [!NOTE]
> The setup program is not code-signed, so Windows SmartScreen may show "Windows protected your PC". Click **More info**, then **Run anyway**.

For a Microsoft account, type the account password, not the PIN. A passwordless Microsoft account cannot be enrolled.

In the FaceLogon window:

- **Verification view** opens a resizable real-time window showing the tracked face points, liveness checks, and SFace match score and L2 distance.
- **Test recognition** runs a scan and shows the match score and the liveness result, with the same scan animation as the sign-in screen.
- **Add face sample** stores another sample (up to 3). **Clear extra samples** keeps only the first one.
- **Update password** replaces the stored password after you change your Windows password.
- **Disable face unlock** hides the tile for every account on the PC.

## Upgrade

Run the new installer over the existing installation. Enrolled faces and existing settings are preserved. Uninstalling FaceLogon removes enrolled faces.

See `RELEASE_NOTES.md` for the changes in this version.

## Uninstall

Open **Settings, Apps, Installed apps**, select **FaceLogon** and uninstall it, or run `C:\Program Files\FaceLogon\Uninstall.exe`. This removes the credential provider, the program files, all enrolled faces and the stored secrets. Password and PIN sign-in are not changed.

## If you cannot sign in

Use the **password** or **PIN** tile. They always stay on the sign-in screen.

To turn face unlock off from a desktop, in an elevated command prompt:

```bat
reg add HKLM\SOFTWARE\FaceLogon /v Enabled /t REG_DWORD /d 0 /f
```

**Safe Mode** may still load third-party credential providers, so do not count on it. The guaranteed way out is the **Windows Recovery Environment (WinRE)**:

1. On the sign-in screen hold **Shift** and choose **Restart** (or boot from Windows installation media and choose **Repair your computer**).
2. Open **Troubleshoot, Advanced options, Command Prompt**.
3. Find the Windows drive (the one that contains `Windows\System32\config\SOFTWARE`; in WinRE it is often `D:`), then run:

```bat
reg load HKLM\OFFLINE D:\Windows\System32\config\SOFTWARE
reg delete "HKLM\OFFLINE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{4E3B5415-FC12-4650-8388-18F321682AC9}" /f
reg delete "HKLM\OFFLINE\Classes\CLSID\{4E3B5415-FC12-4650-8388-18F321682AC9}" /f
reg unload HKLM\OFFLINE
```

Restart. The Face unlock tile is gone and password sign-in is unchanged.

## Settings

All values are optional DWORDs under `HKLM\SOFTWARE\FaceLogon`. Missing or out-of-range values use the defaults.

| Value | Default | Meaning |
| --- | --- | --- |
| `Enabled` | 1 | `0` hides the tile |
| `ThresholdMilli` | 363 | Face match threshold (cosine similarity × 1000) |
| `ScanTimeoutSeconds` | 10 | Longest time one scan may run (3–60) |
| `RequireLiveness` | 1 | `0` turns off all anti-spoofing checks (not recommended) |
| `ChallengeMode` | 3 | Default `3`: natural movement, blinking or smiling, without head-turn prompts. `0`: never ask for head movement. `1`: legacy adaptive mode. `2`: always ask for head movement. |
| `ShowScanAnimation` | 1 | `0` hides the scan animation |
| `CameraIndex` | 0 | Which camera to use |
| `CameraMirrored` | 0 | `1` if left and right come out swapped |
| `LivenessDebug` | 0 | `1` logs every frame's scores to `%ProgramData%\FaceLogon\facelogon.log` |

<details>
<summary>Advanced liveness values</summary>

| Value | Default | Meaning |
| --- | --- | --- |
| `LivenessRealMeanMilli` | 900 | Average anti-spoofing score the scan needs (× 1000) |
| `LivenessRealFloorMilli` | 650 | Lowest normal score for a frame (× 1000). The default mode can recover from a few isolated low frames if the remaining frames are strong. Each model also has its own minimum, `LivenessMinModelMilli` = 750. |
| `LivenessRealMilli` / `LivenessRealFrames` | 850 / 5 | Score and run of frames that count as live |
| `LivenessSpoofMilli` / `LivenessSpoofFrames` | 300 / 8 | Score and run of frames that end the scan as a spoof |
| `LivenessPassiveWindowMs` | 1200 | Time before the app suggests a natural blink or smile in the default mode |
| `LivenessPassiveDepthHits` | 2 | Depth readings needed without a head movement |
| `LivenessParallaxMilli` / `LivenessNoiseRatioMilli` | 18 / 2200 | Depth check limits (plus `LivenessMaxFaceHeightMilli` = 620, `LivenessMoireMilli` = 350) |
| `LivenessChallengeTimeMs` | 7000 | Time allowed for the head movement |
| `LivenessScreenFrame` | 1 | `1` rejects a face inside a phone, tablet or photo edge |
| `TimeoutSec` | 12 | How long enrollment waits for a face |

</details>

## Security

Please read this before you rely on it.

- **An RGB webcam is not an infrared Face ID camera.** Version 1.3.0 fixes a weakness that allowed a phone photo held close to the camera to unlock the computer when the anti-spoofing models gave it high scores. FaceLogon now requires additional evidence of a live face. A high-quality replay, a well-made 3D mask, or other presentation attacks may still get through. Use it for convenience, not for high-security accounts.
- FaceLogon stores your Windows password so it can sign you in. It is an LSA private secret named `L$FaceLogon-<account SID>` that only SYSTEM can read. Anyone who is already an administrator on the PC can read or replace what SYSTEM can.
- Face embeddings are stored in `%ProgramData%\FaceLogon\users`, readable only by SYSTEM and administrators.
- One person cannot enroll as another without that person's Windows password.
- FaceLogon never registers a credential provider filter, so the password and PIN tiles are always available.

## Build from source

Requirements: Windows 10/11 x64, Visual Studio 2022 (or Build Tools) with **Desktop development with C++**, and internet access on the first build.

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

The script downloads OpenCV 4.10.0, the ONNX models (checked by SHA-256) and NSIS 3.10, builds and runs the unit tests, builds the Release binaries, and writes:

- `release\FaceLogon-1.3.0-x64-setup.exe`, the installer
- `release\FaceLogon-1.3.0-x64.zip`, a portable copy that installs with `install.ps1` from an elevated PowerShell

Optional offline image tests use locally supplied images and do not open the camera:

```powershell
.\build\Release\facelogon_image_tests.exe C:\path\to\models C:\path\to\images
```

The image directory must contain `image_T1.jpg` (a live sample) and `image_F1.jpg` and `image_F2.jpg` (spoof samples).

The credential provider and the enrollment app link the static C runtime and only Windows libraries, so nothing heavy is loaded into the sign-in screen. All camera and OpenCV work runs in `FaceLogonHelper.exe`.

## Credits

- [OpenCV](https://opencv.org) and the [OpenCV Zoo](https://github.com/opencv/opencv_zoo) YuNet and SFace models (Apache 2.0)
- [Silent-Face-Anti-Spoofing](https://github.com/minivision-ai/Silent-Face-Anti-Spoofing) MiniFASNetV2 and MiniFASNetV1SE by minivision-ai (Apache 2.0), with ONNX exports from [garciafido](https://huggingface.co/garciafido/minifasnet-v2-anti-spoofing-onnx) and [deepface_models](https://github.com/serengil/deepface_models) (MIT)
- [NSIS](https://nsis.sourceforge.io) for the installer

See [NOTICE](NOTICE) for the full attributions.

## License

FaceLogon is released under the [MIT License](LICENSE). The bundled models and OpenCV keep their own licenses (see [NOTICE](NOTICE)).

Made by **Nuran Eliyev**.

