# FaceLogon 1.3.0

## Security fixes

- Patched security vulnerabilities in face liveness verification. A phone photo held close to the camera could unlock the computer when the anti-spoofing models reported high scores.
- Sign-in now requires additional evidence of a live face: natural 3D movement, a blink, or a slight smile.
- Added detection for partially visible phone borders, periodic screen patterns, and movement where the face and its surroundings move together.
- Added an anti-spoofing check on a second face crop. Detected screens and photos are rejected even if a blink is present.

## Improvements

- The default sign-in mode no longer asks you to turn your head left, right, or up.
- Improved blink and smile detection for quick or partial blinks, subtle smiles, changing light, glasses, and different distances from the camera.
- The new Verification view shows the actual verification process and up to 150 points tracked on the face.
- Upgrades preserve existing settings and enrolled faces. Password and PIN sign-in remain available.

## Compatibility

FaceLogon continues to work offline with the existing face recognition models. You do not need to enroll your face again.

An ordinary RGB webcam cannot provide the same protection as dedicated depth or infrared hardware. Some presentation attacks may still succeed.

## Download

- `FaceLogon-1.3.0-x64-setup.exe` - Windows installer
- `FaceLogon-1.3.0-x64.zip` - portable package for installation with `install.ps1`
