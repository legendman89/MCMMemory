#include "settings.hpp"
#include "utils/json.hpp"
#include "utils/helper.hpp"

namespace MCMMemory
{
    uint32_t GetCaptureScanCode(int a_key)
    {
        using Key = RE::BSKeyboardDevice::Key;
        switch (a_key) {
            case VK_PAUSE: return Key::kPause;
            case VK_SNAPSHOT: return Key::kPrintScreen;
            case VK_NUMLOCK: return Key::kNumLock;
        }
        const auto scan = MapVirtualKeyW(a_key, MAPVK_VK_TO_VSC_EX);
        if (!scan) {
            return 0;
        }
        // DirectInput uses the high bit for extended keys. Some layouts return unprefixed navigation codes.
        const bool extended = (scan >> 8) == 0xE0 || (a_key >= VK_PRIOR && a_key <= VK_DOWN) || a_key == VK_INSERT || a_key == VK_DELETE;
        return (scan & 0x7F) | (extended ? 0x80 : 0);
    }

    std::string GetCaptureKeyName(int a_key)
    {
        // Use either side of a modifier, as with the original Ctrl binding.
        switch (a_key) {
            case VK_CONTROL: return "Ctrl";
            case VK_SHIFT: return "Shift";
            case VK_MENU: return "Alt";
            case VK_CLEAR: return "Clear";
            case VK_PAUSE: return "Pause";
            case VK_SNAPSHOT: return "Print Screen";
        }

        if (a_key < VK_BACK || a_key > VK_OEM_102 ||
            (a_key >= VK_LSHIFT && a_key < VK_OEM_1) ||
            (a_key > VK_OEM_3 && a_key < VK_OEM_4)) {
            return {};
        }

        const auto scan = GetCaptureScanCode(a_key);
        if (!scan) {
            return {};
        }

        const bool extended = (scan & 0x80) != 0 || a_key == VK_NUMLOCK;
        const LONG keyData = ((scan & 0x7F) << 16) | (extended ? 1 << 24 : 0);

        wchar_t name[64]{};
        const int length = GetKeyNameTextW(keyData, name, static_cast<int>(std::size(name)));
        if (length <= 0) {
            return {};
        }

        auto label = SKSE::stl::utf16_to_utf8(std::wstring_view(name, length)).value_or("");
        if (a_key == VK_OEM_102 && !label.empty()) {
            label += " (ISO)";
        }

        return label;
    }

    void SetCaptureKey(int a_key)
    {
        if (GetSettings().captureKey != a_key) {
            GetSettings().captureKey = a_key;
            if (!SettingsStorage::Save()) {
                logger::error("Could not save the MCM capture key");
            }
        }
    }

    bool SettingsStorage::Save()
    {
        nlohmann::json document;
        document["activeProfile"] = GetSettings().activeProfile;
        document["autoRestoreExcludedMCMs"] = GetSettings().autoRestoreExcludedMCMs;
#define WRITE_SETTING(type, name, defaultValue, ...) document[#name] = GetSettings().name;
        FOREACH_SETTING(WRITE_SETTING)
#undef WRITE_SETTING

        return JSON::WriteFile(Path(), document);
    }

    bool SettingsStorage::Load()
    {
        Settings settings;
        std::error_code error;
        bool exists = std::filesystem::exists(Path(), error);
        if (error) {
            logger::error("Failed to check settings file {}: {}", ToUTF8(Path()), error.message());
            return false;
        }
        if (!exists) {
            GetSettings() = settings;
            logger::info("Settings file does not exist at {}; using defaults", ToUTF8(Path()));
            return true;
        }

        std::ifstream stream(Path());
        if (!stream) {
            logger::error("Failed to open settings file {}", ToUTF8(Path()));
            return false;
        }

        try {
            auto document = JSON::DecodeDocumentText(nlohmann::json::parse(stream));
            JSON::ReadValue(document, "activeProfile", settings.activeProfile);
            JSON::ReadValue(document, "autoRestoreExcludedMCMs", settings.autoRestoreExcludedMCMs);
#define READ_SETTING(type, name, defaultValue, ...) JSON::ReadValue(document, #name, settings.name);
            FOREACH_SETTING(READ_SETTING)
#undef READ_SETTING
            if (!document.contains("skipCaptureWithKey")) {
                JSON::ReadValue(document, "skipCaptureWithCtrl", settings.skipCaptureWithKey);
            }
            if (!document.contains("captureOnlyWithKey")) {
                JSON::ReadValue(document, "captureOnlyWithCtrl", settings.captureOnlyWithKey);
            }
        }
        catch (const std::exception& exception) {
            logger::error("Failed to read settings file {}: {}", ToUTF8(Path()), exception.what());
            return false;
        }

        // Prefer skipping if a hand edited file enables both modes.
        if (settings.skipCaptureWithKey) {
            settings.captureOnlyWithKey = false;
        }
        if (GetCaptureKeyName(settings.captureKey).empty()) {
            settings.captureKey = VK_CONTROL;
        }

        auto excluded = settings.autoRestoreExcludedMCMs.begin();
        while (excluded != settings.autoRestoreExcludedMCMs.end()) {
            if (excluded->empty()) {
                excluded = settings.autoRestoreExcludedMCMs.erase(excluded);
            }
            else {
                ++excluded;
            }
        }
        std::sort(settings.autoRestoreExcludedMCMs.begin(), settings.autoRestoreExcludedMCMs.end());
        settings.autoRestoreExcludedMCMs.erase(std::unique(settings.autoRestoreExcludedMCMs.begin(), settings.autoRestoreExcludedMCMs.end()), settings.autoRestoreExcludedMCMs.end());

        if (settings.actionTrialDelaySeconds < 0.05F || settings.actionTrialDelaySeconds > 10.0F) {
            logger::error("actionTrialDelaySeconds {} is outside the supported range 0.05 through 10.0", settings.actionTrialDelaySeconds);
            return false;
        }
        if (!(settings.scriptCallTimeoutSeconds >= 1.0F && settings.scriptCallTimeoutSeconds <= 300.0F)) {
            logger::error("scriptCallTimeoutSeconds must be between 1 and 300 seconds");
            return false;
        }
#define VALIDATE_HUD_SETTING(type, settingName, defaultValue, optionName, minimum, maximum, label, format) \
        if (settings.settingName < minimum || settings.settingName > maximum) { \
            logger::error(#settingName " {} is outside the supported range {} through {}", settings.settingName, minimum, maximum); \
            return false; \
        }
        FOREACH_HUD_SETTING(VALIDATE_HUD_SETTING)
#undef VALIDATE_HUD_SETTING

        GetSettings() = settings;

#define LOG_FORMATTER(type, name, defaultValue, ...) " {:<35s} : {}\n"
#define LOG_SETTING(type, name, defaultValue, ...) , #name, settings.name
        logger::info(
            "Loaded Settings:\n"
            FOREACH_SETTING(LOG_FORMATTER)
            " {:<35s} : {}\n"
            " {:<35s} : {}\n"
            FOREACH_SETTING(LOG_SETTING)
            , "Auto restore exclusions", settings.autoRestoreExcludedMCMs.size()
            , "Active profile", settings.activeProfile
        );
#undef LOG_SETTING
#undef LOG_FORMATTER

        return true;
    }
}
