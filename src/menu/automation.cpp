#include "menu/ui.hpp"
#include "menu/translate.hpp"
#include "menu/automation.hpp"

#include "settings.hpp"

namespace MCMMemory::Menu
{
    CaptureKeyList::CaptureKeyList()
    {
        for (int key = VK_BACK; key <= VK_OEM_102; ++key) {
            auto name = GetCaptureKeyName(key);
            if (!name.empty()) {
                codes.push_back(key);
                names.push_back(std::move(name));
            }
        }
        for (const auto& name : names) {
            items.push_back(name.c_str());
        }
    }

    void RenderAutomation(const std::function<void()>& a_renderCaptureKey)
    {
        auto& settings = GetSettings();
        bool changed{};
        if (GUI::Checkbox(Trans::Tr("Profile.Automation.Backup").c_str(), std::addressof(settings.autoBackup))) {
            changed = true;
        }
        GUI::HelpMarker(Trans::Tr("Profile.Automation.Backup.Tooltip").c_str());

        GUI::SameLine(0.0F, 20.0F);

        const float restoreColumnX = GUI::GetCursorPosX();
        if (GUI::Checkbox(Trans::Tr("Profile.Automation.Restore").c_str(), std::addressof(settings.autoRestore))) {
            changed = true;
        }
        GUI::HelpMarker(Trans::Tr("Profile.Automation.Restore.Tooltip").c_str());

        GUI::Spacing();

        // Recording needs automatic backup running; there is no interaction order to monitor without it.
        GUI::BeginDisabled(!settings.autoBackup);
        if (GUI::Checkbox(Trans::Tr("Profile.Automation.Record").c_str(), std::addressof(settings.recordActions))) {
            changed = true;
        }
        GUI::EndDisabled();
        GUI::HelpMarker(Trans::Tr("Profile.Automation.Record.Tooltip").c_str());

        GUI::SameLine(restoreColumnX);

        if (GUI::Checkbox(Trans::Tr("Profile.Automation.Messages").c_str(), std::addressof(settings.dismissRestoreMessages))) {
            changed = true;
        }
        GUI::HelpMarker(Trans::Tr("Profile.Automation.Messages.Tooltip").c_str());

        GUI::Spacing();

        if (GUI::BeginTable("##CaptureControls", 2, GUI::ImGuiTableFlags_NoSavedSettings)) {
            const float keyWidth = CaptureKeyFieldWidth + GUI::MeasureText(Trans::Tr("Profile.Automation.CaptureKey").c_str()).width + GUI::GetFrameHeight();
            GUI::TableSetupColumn("Key", GUI::ImGuiTableColumnFlags_WidthFixed, keyWidth);
            GUI::TableSetupColumn("Modes", GUI::ImGuiTableColumnFlags_WidthStretch);
            GUI::TableNextRow();
            GUI::TableSetColumnIndex(0);
            a_renderCaptureKey();

            GUI::TableSetColumnIndex(1);
            GUI::BeginDisabled(settings.captureOnlyWithKey);
            if (GUI::Checkbox(Trans::Tr("Profile.Automation.SkipWithKey").c_str(), std::addressof(settings.skipCaptureWithKey))) {
                changed = true;
            }
            GUI::EndDisabled();
            GUI::HelpMarker(Trans::Tr("Profile.Automation.SkipWithKey.Tooltip").c_str());

            GUI::BeginDisabled(settings.skipCaptureWithKey);
            if (GUI::Checkbox(Trans::Tr("Profile.Automation.OnlyWithKey").c_str(), std::addressof(settings.captureOnlyWithKey))) {
                changed = true;
            }
            GUI::EndDisabled();
            GUI::HelpMarker(Trans::Tr("Profile.Automation.OnlyWithKey.Tooltip").c_str());
            GUI::EndTable();
        }

        if (changed && !SettingsStorage::Save()) {
            logger::error("MCM Memory menu could not save its automation settings");
        }
    }

    void RenderCaptureKeyCombo()
    {
        auto& key = GetSettings().captureKey;
        const auto& keys = GetCaptureKeyList();
        const auto current = std::find(keys.codes.begin(), keys.codes.end(), key);
        int selected = current == keys.codes.end() ? -1 : static_cast<int>(current - keys.codes.begin());
        GUI::SetNextItemWidth(CaptureKeyFieldWidth);
        if (GUI::Combo(Trans::Tr("Profile.Automation.CaptureKey").c_str(), &selected, keys.items.data(), static_cast<int>(keys.items.size()))) {
            SetCaptureKey(keys.codes[selected]);
        }
    }
}
