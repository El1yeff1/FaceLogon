#pragma once

// Single source of truth for the product identity.
// install.ps1, uninstall.ps1, and installer/FaceLogon.nsi must repeat these
// exact strings. facelogon_tests checks that they stay in sync.

#define FACELOGON_NAME "FaceLogon"
#define FACELOGON_COMPANY "Nuran Eliyev"
#define FACELOGON_COPYRIGHT "Copyright (c) 2026 Nuran Eliyev"
#define FACELOGON_VERSION_STR "1.0.0"
#define FACELOGON_VERSION_MAJOR 1
#define FACELOGON_VERSION_MINOR 0
#define FACELOGON_VERSION_PATCH 0

// {4E3B5415-FC12-4650-8388-18F321682AC9}
#define FACELOGON_CLSID_STRING "{4E3B5415-FC12-4650-8388-18F321682AC9}"
#define FACELOGON_CLSID_WSTRING L"{4E3B5415-FC12-4650-8388-18F321682AC9}"
#define FACELOGON_CLSID_INIT \
    { 0x4E3B5415, 0xFC12, 0x4650, { 0x83, 0x88, 0x18, 0xF3, 0x21, 0x68, 0x2A, 0xC9 } }

#define FACELOGON_REG_KEY L"SOFTWARE\\FaceLogon"
#define FACELOGON_CP_SUBKEY \
    L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Authentication\\Credential Providers\\" FACELOGON_CLSID_WSTRING
#define FACELOGON_COM_SUBKEY L"SOFTWARE\\Classes\\CLSID\\" FACELOGON_CLSID_WSTRING
