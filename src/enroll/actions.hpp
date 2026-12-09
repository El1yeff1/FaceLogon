#pragma once

#include "win/auth.hpp"

#include <atomic>
#include <functional>
#include <string>

struct ActionResult {
    bool ok = false;
    std::wstring message;
};

using ProgressFn = std::function<void(const std::wstring&)>;

ActionResult RunEnroll(const facelogon::win::AccountInfo& account, const std::wstring& password, ProgressFn progress,
                       const std::atomic<bool>* cancel);
ActionResult RunAddSample(const facelogon::win::AccountInfo& account, const std::wstring& password, ProgressFn progress,
                          const std::atomic<bool>* cancel);
ActionResult RunClearSamples(const facelogon::win::AccountInfo& account);
ActionResult RunTest(const facelogon::win::AccountInfo& account, ProgressFn progress, const std::atomic<bool>* cancel);
ActionResult RunUpdatePassword(const facelogon::win::AccountInfo& account, const std::wstring& password);
ActionResult RunSetEnabled(bool enabled);

int RunRepairAcl();
int RunPurge();
int RunSetEnabledCommand(bool enabled);
int RunElevatedWorker(const std::wstring& pipeName);
