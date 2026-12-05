// The setup's work: detect, install / update / repair / downgrade, uninstall. See SetupEngine.h.
#include "setup/SetupEngine.h"

#include "app/Autostart.h"
#include "app/Updater.h"
#include "core/I18n.h"
#include "core/Http.h"
#include "core/Log.h"
#include "core/Utf.h"
#include "setup/Payload.h"

#include <windows.h>
#include <shlobj.h>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <format>
#include <iterator>
#include <fstream>
#include <vector>

namespace st::setup {

namespace fs = std::filesystem;
namespace installer = app::installer;
namespace updater = app::updater;

namespace {

bool iequals(std::wstring_view a, std::wstring_view b) {
    return a.size() == b.size() &&
           CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

bool samePath(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    return fs::equivalent(a, b, ec) || iequals(a.lexically_normal().wstring(), b.lexically_normal().wstring());
}

fs::path knownFolder(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    fs::path result;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &raw)) && raw)
        result = raw;
    if (raw) CoTaskMemFree(raw);
    return result;
}

fs::path nearestExisting(fs::path p) {
    std::error_code ec;
    p = fs::absolute(p, ec);
    while (!p.empty() && !fs::exists(p, ec)) {
        if (p == p.parent_path()) return {};
        p = p.parent_path();
    }
    return p;
}

// A unique staging folder under %TEMP% (removed again by run()).
fs::path stagingFolder() {
    std::error_code ec;
    return fs::temp_directory_path(ec) / std::format(L"ShadeTubeSetup-{}-{}", GetCurrentProcessId(), GetTickCount64());
}

// The single-instance mutex of an exiting app goes a moment after its windows: wait for it (bounded).
void waitForMutex(DWORD ms) {
    const ULONGLONG until = GetTickCount64() + ms;
    while (installer::instanceMutexHeld() && GetTickCount64() < until) Sleep(100);
}

// An install moved to another folder: the old folder's own files go (anything else in it stays), the folder too when
// that leaves it empty. Files still in use are deleted once they are free (deleteAfterExit's retry loop).
void removeOldFolder(const fs::path& dir) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return;
    std::vector<fs::path> later;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (installer::isOwnFile(e.path()) && !DeleteFileW(e.path().c_str())) later.push_back(e.path());
    if (fs::is_empty(dir, ec)) fs::remove(dir, ec);
    else if (!later.empty()) installer::deleteAfterExit(later);
    ST_LOG_INFO("setup", "previous install folder {} cleared", toUtf8(dir.wstring()));
}


fs::path spotifyExecutable() {
    const std::vector<fs::path> candidates = {
        knownFolder(FOLDERID_RoamingAppData) / L"Spotify" / L"Spotify.exe",
        knownFolder(FOLDERID_LocalAppData) / L"Spotify" / L"Spotify.exe",
        knownFolder(FOLDERID_LocalAppData) / L"Programs" / L"Spotify" / L"Spotify.exe",
        knownFolder(FOLDERID_ProgramFiles) / L"Spotify" / L"Spotify.exe",
        knownFolder(FOLDERID_ProgramFilesX86) / L"Spotify" / L"Spotify.exe"
    };
    std::error_code ec;
    for (const auto& path : candidates)
        if (!path.empty() && fs::is_regular_file(path, ec)) return path;

    // Some Spotify Desktop releases register their final path through App Paths instead of the
    // default per-user folder. Read only the executable path; never run a value from the registry.
    constexpr const wchar_t* appPaths[] = {
        L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\Spotify.exe",
        L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\App Paths\\Spotify.exe"
    };
    for (HKEY hive : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        for (const wchar_t* key : appPaths) {
            DWORD bytes = 0;
            if (RegGetValueW(hive, key, nullptr, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS ||
                bytes < sizeof(wchar_t) || bytes > 32768 * sizeof(wchar_t))
                continue;
            std::wstring value(bytes / sizeof(wchar_t), L'\0');
            if (RegGetValueW(hive, key, nullptr, RRF_RT_REG_SZ, nullptr, value.data(), &bytes) != ERROR_SUCCESS)
                continue;
            value.resize(wcsnlen(value.c_str(), value.size()));
            if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"')
                value = value.substr(1, value.size() - 2);
            const fs::path path(value);
            if (fs::is_regular_file(path, ec)) return path;
        }
    }
    return {};
}

bool setupSandboxActive() {
    wchar_t value[8]{};
    return GetEnvironmentVariableW(L"SHADETUBE_SETUP_SANDBOX", value, static_cast<DWORD>(std::size(value))) > 0;
}

std::wstring quoteWindowsArgument(std::wstring_view value) {
    std::wstring result = L"\"";
    size_t backslashes = 0;
    for (const wchar_t ch : value) {
        if (ch == L'\\') {
            ++backslashes;
        } else if (ch == L'"') {
            result.append(backslashes * 2 + 1, L'\\');
            result.push_back(ch);
            backslashes = 0;
        } else {
            result.append(backslashes, L'\\');
            result.push_back(ch);
            backslashes = 0;
        }
    }
    result.append(backslashes * 2, L'\\');
    result.push_back(L'"');
    return result;
}

void runSparseIdentityAction(const fs::path& appDir, const wchar_t* action) {
    const fs::path msix = appDir / L"ShadeTube.Identity.msix";
    const fs::path certificate = appDir / L"ShadeTube.Developer.cer";
    const fs::path script = appDir / L"register-sparse-package.ps1";
    std::error_code ec;
    const bool haveMsix = fs::is_regular_file(msix, ec);
    ec.clear();
    const bool haveCertificate = fs::is_regular_file(certificate, ec);
    ec.clear();
    const bool haveScript = fs::is_regular_file(script, ec);

    // Builds without sparse identity metadata keep the traditional unpackaged install flow.
    if (!haveMsix && !haveCertificate && !haveScript) return;
    if (!haveMsix || !haveCertificate || !haveScript)
        throw std::runtime_error("ShadeTube's Windows media-control identity payload is incomplete.");

    wchar_t systemDirectory[MAX_PATH]{};
    const UINT length = GetSystemDirectoryW(systemDirectory, MAX_PATH);
    if (!length || length >= MAX_PATH)
        throw std::runtime_error("Could not locate Windows PowerShell for package identity registration.");

    const fs::path powershell = fs::path(systemDirectory) / L"WindowsPowerShell" / L"v1.0" / L"powershell.exe";
    if (!fs::is_regular_file(powershell, ec))
        throw std::runtime_error("Windows PowerShell is required to register ShadeTube's media-control identity.");

    std::wstring command = quoteWindowsArgument(powershell.wstring());
    command += L" -NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -File ";
    command += quoteWindowsArgument(script.wstring());
    command += L" -Action ";
    command += action;
    command += L" -AppDirectory ";
    command += quoteWindowsArgument(appDir.wstring());

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(powershell.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, appDir.c_str(), &startup, &process)) {
        throw std::runtime_error(std::format("Could not start the Windows package identity helper (error {}).",
                                             GetLastError()));
    }
    CloseHandle(process.hThread);
    const DWORD wait = WaitForSingleObject(process.hProcess, 120000);
    if (wait != WAIT_OBJECT_0) {
        TerminateProcess(process.hProcess, 1);
        CloseHandle(process.hProcess);
        throw std::runtime_error("Timed out while registering ShadeTube's Windows media-control identity.");
    }
    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hProcess);
    if (exitCode != 0)
        throw std::runtime_error(std::format("Windows package identity helper failed (exit code {}).", exitCode));

    ST_LOG_INFO("setup", "sparse media-control identity {} for {}", action, toUtf8(appDir.wstring()));
}

std::wstring certificateName(PCCERT_CONTEXT cert, LPCSTR oid) {
    const DWORD chars = CertGetNameStringW(cert, CERT_NAME_ATTR_TYPE, 0, const_cast<LPSTR>(oid), nullptr, 0);
    if (chars <= 1) return {};
    std::wstring value(chars, L'\0');
    const DWORD written = CertGetNameStringW(cert, CERT_NAME_ATTR_TYPE, 0, const_cast<LPSTR>(oid), value.data(), chars);
    if (written <= 1) return {};
    value.resize(written - 1);
    return value;
}

// Verify both the Authenticode trust chain and the leaf publisher. A valid signature from an
// unrelated, trusted company is not sufficient for an installer fetched as Spotify Desktop.
void verifySpotifyPublisher(const fs::path& file) {
    WINTRUST_FILE_INFO fileInfo{};
    fileInfo.cbStruct = sizeof(fileInfo);
    fileInfo.pcwszFilePath = file.c_str();

    WINTRUST_DATA trust{};
    trust.cbStruct = sizeof(trust);
    trust.dwUIChoice = WTD_UI_NONE;
    trust.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
    trust.dwUnionChoice = WTD_CHOICE_FILE;
    trust.dwStateAction = WTD_STATEACTION_VERIFY;
    trust.pFile = &fileInfo;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG status = WinVerifyTrust(reinterpret_cast<HWND>(INVALID_HANDLE_VALUE), &action, &trust);
    trust.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(reinterpret_cast<HWND>(INVALID_HANDLE_VALUE), &action, &trust);
    if (status != ERROR_SUCCESS)
        throw std::runtime_error(std::format("Spotify installer Authenticode verification failed (0x{:08X})",
                                             static_cast<unsigned long>(status)));

    HCERTSTORE store = nullptr;
    HCRYPTMSG message = nullptr;
    PCCERT_CONTEXT signerCert = nullptr;
    struct Cleanup {
        HCERTSTORE& store;
        HCRYPTMSG& message;
        PCCERT_CONTEXT& cert;
        ~Cleanup() {
            if (cert) CertFreeCertificateContext(cert);
            if (message) CryptMsgClose(message);
            if (store) CertCloseStore(store, 0);
        }
    } cleanup{store, message, signerCert};

    DWORD encoding = 0, contentType = 0, formatType = 0;
    if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE, file.c_str(), CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
                          CERT_QUERY_FORMAT_FLAG_BINARY, 0, &encoding, &contentType, &formatType, &store, &message, nullptr))
        throw std::runtime_error("Spotify installer signature certificate could not be read");

    DWORD signerBytes = 0;
    if (!CryptMsgGetParam(message, CMSG_SIGNER_INFO_PARAM, 0, nullptr, &signerBytes) || !signerBytes)
        throw std::runtime_error("Spotify installer has no readable Authenticode signer");
    std::vector<BYTE> signerData(signerBytes);
    if (!CryptMsgGetParam(message, CMSG_SIGNER_INFO_PARAM, 0, signerData.data(), &signerBytes))
        throw std::runtime_error("Spotify installer signer information is incomplete");

    const auto* signer = reinterpret_cast<const CMSG_SIGNER_INFO*>(signerData.data());
    CERT_INFO find{};
    find.Issuer = signer->Issuer;
    find.SerialNumber = signer->SerialNumber;
    signerCert = CertFindCertificateInStore(store, encoding, 0, CERT_FIND_SUBJECT_CERT, &find, nullptr);
    if (!signerCert) throw std::runtime_error("Spotify installer publisher certificate was not found");

    const std::wstring organization = certificateName(signerCert, szOID_ORGANIZATION_NAME);
    const std::wstring commonName = certificateName(signerCert, szOID_COMMON_NAME);
    if (!iequals(organization, L"Spotify AB") && !iequals(commonName, L"Spotify AB"))
        throw std::runtime_error("Downloaded installer is not signed by Spotify AB");
}

void installSpotifyDesktop(const fs::path& staging) {
    std::error_code stagingError;
    fs::create_directories(staging, stagingError);
    if (stagingError)
        throw std::runtime_error("Could not create the Spotify installer staging directory");

    constexpr std::string_view url = "https://download.scdn.co/SpotifySetup.exe";
    http::Limits limits;
    limits.maxBytes = 128u * 1024u * 1024u;
    limits.timeout = std::chrono::minutes(5);
    limits.allowUrl = [](const std::string& target) {
        std::string lower = target;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        // The first URL is pinned to Spotify's official download page. Redirects may use a public
        // CDN host, but every hop must remain HTTPS and must not resolve to a private/local address.
        return lower.starts_with("https://") && http::publicUrl(target);
    };

    ST_LOG_INFO("setup", "Spotify Desktop is absent; downloading the official installer");
    const http::HttpResponse response = http::getLimited(std::string(url), limits);
    if (!response.isSuccessStatusCode())
        throw std::runtime_error(std::format("Official Spotify download returned HTTP {}", response.statusCode));
    if (response.body.size() < 64u * 1024u || response.body.size() > limits.maxBytes ||
        response.body[0] != 'M' || response.body[1] != 'Z')
        throw std::runtime_error("The official Spotify download is not a valid Windows installer");

    const fs::path installerFile = staging / L"SpotifySetup.exe";
    {
        std::ofstream out(installerFile, std::ios::binary | std::ios::trunc);
        if (!out || !out.write(response.body.data(), static_cast<std::streamsize>(response.body.size())))
            throw std::runtime_error("Could not save the downloaded Spotify installer");
    }
    verifySpotifyPublisher(installerFile);

    // No undocumented silent flags are passed. Spotify's own installer is shown to the user.
    std::wstring commandLine = L"\"" + installerFile.wstring() + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(installerFile.c_str(), commandLine.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        staging.c_str(), &startup, &process)) {
        const DWORD error = GetLastError();
        throw std::runtime_error(std::format("Could not launch the verified Spotify installer (Windows {})", error));
    }
    CloseHandle(process.hThread);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(8);
    fs::path installed;
    std::string lastVerifyError;
    bool installedVerified = false;
    while (std::chrono::steady_clock::now() < deadline) {
        installed = spotifyExecutable();
        if (!installed.empty() && !installedVerified) {
            try {
                verifySpotifyPublisher(installed);
                installedVerified = true;
            } catch (const std::exception& e) {
                lastVerifyError = e.what();
            }
        }

        // Keep the temporary installer in place until Spotify's own bootstrapper exits. A child may
        // still be reading adjacent files after the app executable has appeared on disk.
        const DWORD wait = WaitForSingleObject(process.hProcess, 250);
        if (wait == WAIT_FAILED) break;
        if (wait == WAIT_OBJECT_0 && installedVerified) {
            CloseHandle(process.hProcess);
            ST_LOG_INFO("setup", "verified Spotify Desktop installation at {}", toUtf8(installed.wstring()));
            return;
        }
        if (wait == WAIT_OBJECT_0) Sleep(250);
    }
    DWORD exitCode = STILL_ACTIVE;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hProcess);
    if (!lastVerifyError.empty())
        throw std::runtime_error("Spotify appeared, but its installed executable could not be verified: " + lastVerifyError);
    throw std::runtime_error(std::format("Spotify Desktop was not detected after running its official installer (exit {})", exitCode));
}

} // namespace

fs::path defaultFolder() { return installer::locations().dir; }

fs::path folderFor(const fs::path& picked) {
    std::error_code ec;
    fs::path p = fs::absolute(picked, ec).lexically_normal();
    while (p.has_relative_path() && p.filename().empty()) p = p.parent_path();   // "D:\Apps\" -> "D:\Apps"
    if (!iequals(p.filename().wstring(), L"ShadeTube")) p /= L"ShadeTube";
    return p;
}

bool writable(const fs::path& dir) {
    const fs::path base = nearestExisting(dir);
    if (base.empty()) return false;
    const fs::path probe = base / std::format(L".shadetube-setup-{}.tmp", GetCurrentProcessId());
    const HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
                                 nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

int64_t freeSpace(const fs::path& dir) {
    const fs::path base = nearestExisting(dir);
    ULARGE_INTEGER avail{};
    if (base.empty() || !GetDiskFreeSpaceExW(base.c_str(), &avail, nullptr, nullptr)) return -1;
    return static_cast<int64_t>(avail.QuadPart);
}

Existing detect() {
    Existing e;
    const installer::Locations loc = installer::locations();
    const installer::Registration reg = installer::readRegistration();
    e.dir = loc.dir;
    if (reg.exists && !reg.installLocation.empty()) {
        e.installed = true;
        e.dir = reg.installLocation;
    }
    e.exe = e.dir / L"ShadeTube.exe";
    e.spotifyInstalled = !spotifyExecutable().empty();
    std::error_code ec;
    if (e.installed) {
        e.exeMissing = !fs::is_regular_file(e.exe, ec);
        if (!e.exeMissing) e.version = updater::normalizeVersion(updater::fileProductVersion(e.exe));
        e.startMenu = installer::shortcutPointsAt(loc.shortcut, e.exe);
        e.desktop = installer::shortcutPointsAt(loc.desktopShortcut, e.exe);
    }
    // "Windows ile başlat" belongs to every copy (settings.json is shared): the app's setting and its Run value.
    const auto run = app::autostart::read();
    e.autostart = installer::startWithWindowsSetting() && run.has_value();
    e.running = installer::runningInstances();
    return e;
}

Action actionFor(const Existing& e, std::string_view setupVersion) {
    if (!e.installed) return Action::Install;
    if (e.exeMissing || e.version.empty()) return Action::Repair;
    const int c = updater::compareVersions(e.version, setupVersion);
    return c < 0 ? Action::Update : c == 0 ? Action::Repair : Action::Downgrade;
}

Result run(const Plan& plan, std::string_view payloadData, const ProgressFn& progress) {
    Result r;
    auto report = [&](Step s, float f) {
        if (progress) progress(s, std::clamp(f, 0.f, 1.f));
    };
    const fs::path staging = stagingFolder();
    try {
        if (plan.action == Action::Uninstall) {
            const Existing now = detect();
            if (!now.installed) {
                // Nothing registered: still clear an identity-package registration left by an interrupted setup.
                if (!setupSandboxActive()) runSparseIdentityAction(now.dir, L"Unregister");
                // Nothing registered: still clear what an aborted run may have left (shortcuts, the key).
                installer::unregister();
                r.ok = true;
                report(Step::Done, 1);
                return r;
            }
            // The copy running from the install folder keeps it in use and has to go; copies running from anywhere
            // else only matter when the shared data folder is deleted too.
            report(Step::Close, 0);
            std::vector<installer::Instance> inDir, others;
            for (auto& i : now.running) (!i.image.empty() && samePath(i.image.parent_path(), now.dir) ? inDir : others).push_back(std::move(i));
            if (!inDir.empty()) {
                if (!installer::closeInstances(inDir)) {
                    r.stillRunning = true;
                    throw std::runtime_error(toUtf8(tr(L"ShadeTube kapatılamadı. Uygulamayı kapatıp yeniden dene.")));
                }
                r.steps.push_back(L"closed");
            }
            bool removeData = plan.removeData;
            if (removeData && ((!others.empty() && !installer::closeInstances(others)) || (waitForMutex(3000), installer::instanceMutexHeld()))) {
                ST_LOG_WARN("setup", "another ShadeTube is still running: user data kept");
                removeData = false;
                r.dataKept = true;
            }
            if (!setupSandboxActive()) runSparseIdentityAction(now.dir, L"Unregister");
            report(Step::Remove, 0.4f);
            installer::uninstall(removeData);
            r.steps.push_back(removeData ? L"uninstalled+data" : L"uninstalled");
            r.ok = true;
            report(Step::Done, 1);
            ST_LOG_INFO("setup", "uninstalled ({})", removeData ? "user data removed" : "user data kept");
            return r;
        }

        // Install / update / repair / downgrade.
        report(Step::Verify, 0);
        if (payloadData.empty()) throw std::runtime_error(toUtf8(tr(L"Kurulum paketi bozuk. ShadeTube'u yeniden indir.")));
        const payload::Info info = payload::read(payloadData);   // the seal: nothing is trusted before it matches
        report(Step::Verify, 0.08f);

        const Existing before = detect();
        const bool sandbox = setupSandboxActive();
        const bool spotifyStepShown = !before.spotifyInstalled;
        if (!before.spotifyInstalled && sandbox) {
            // setup_test deliberately keeps every operation inside its sandbox; it must never install external apps.
            ST_LOG_INFO("setup", "Spotify installation skipped inside the setup test sandbox");
            r.steps.push_back(L"spotify-skipped-sandbox");
        } else if (!before.spotifyInstalled) {
            if (!plan.allowInteractiveSpotifyInstaller)
                throw std::runtime_error("Spotify Desktop is missing. Install it from spotify.com before using ShadeTubeSetup.exe /S.");
            report(Step::Spotify, 0.10f);
            installSpotifyDesktop(staging);
            r.steps.push_back(L"spotify-installed");
            report(Step::Spotify, 0.13f);
        }
        // Every running ShadeTube quits first (each saves its settings, library and queue on the way out): the files
        // are replaced, and the settings it would write at its exit are shared by every copy.
        if (!before.running.empty()) {
            report(Step::Close, spotifyStepShown ? 0.13f : 0.08f);
            if (!installer::closeInstances(before.running)) {
                // Not fatal: the installed exe is renamed away (install() -> swapExe) and the new one is in place for
                // the next start; the parked file is removed then.
                r.stillRunning = true;
                ST_LOG_WARN("setup", "a ShadeTube did not quit; its exe is replaced by renaming");
            } else {
                waitForMutex(5000);
                r.steps.push_back(L"closed");
            }
        }
        report(Step::Unpack, 0.15f);
        const auto files = payload::unpack(payloadData, staging, [&](uint64_t done, uint64_t total) {
            report(Step::Unpack, 0.15f + 0.6f * static_cast<float>(static_cast<double>(done) / static_cast<double>(std::max<uint64_t>(total, 1))));
        });
        const fs::path stagedExe = staging / L"ShadeTube.exe";
        // The app inside: a 64-bit Windows GUI exe named ShadeTube, of the version the setup was built for.
        updater::verifyExe(stagedExe, info.version);
        report(Step::Copy, 0.78f);

        installer::InstallOptions o;
        o.dir = plan.dir.empty() ? defaultFolder() : plan.dir;
        o.startMenuShortcut = plan.startMenu;
        o.desktopShortcut = plan.desktop;
        for (const auto& f : files)
            if (!iequals(f.filename().wstring(), L"ShadeTube.exe")) o.extraFiles.push_back(f);
        installer::install(stagedExe, o);
        r.exe = o.dir / L"ShadeTube.exe";
        r.steps.push_back(L"files");
        report(Step::Register, 0.9f);
        if (!sandbox) runSparseIdentityAction(o.dir, L"Register");
        if (before.installed && !samePath(before.dir, o.dir)) {
            // Moved: the old folder's files go, and a shortcut still starting the old exe was not asked for again.
            removeOldFolder(before.dir);
            const installer::Locations loc = installer::locations();
            for (const auto& lnk : {loc.shortcut, loc.desktopShortcut})
                if (installer::shortcutPointsAt(lnk, before.exe)) DeleteFileW(lnk.c_str());
        }
        if (plan.autostart && *plan.autostart != before.autostart) installer::setStartWithWindows(*plan.autostart, r.exe);
        else if (before.autostart) app::autostart::sync(true, r.exe);   // keep it pointing at this exe
        r.steps.push_back(L"registered");
        r.ok = true;
        ST_LOG_INFO("setup", "{} {} into {}", plan.action == Action::Install ? "installed" : plan.action == Action::Update ? "updated to" : "reinstalled",
                    info.version, toUtf8(o.dir.wstring()));
    } catch (const std::exception& e) {
        r.ok = false;
        r.error = toWide(e.what());
        ST_LOG_ERROR("setup", "failed: {}", e.what());
    }
    std::error_code ec;
    fs::remove_all(staging, ec);
    if (r.ok) report(Step::Done, 1);
    return r;
}

} // namespace st::setup
