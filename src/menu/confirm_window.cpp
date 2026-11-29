#include "menu/menu.hpp"
#include "menu/translate.hpp"
#include "menu/confirm_window.hpp"

namespace MCMMemory::Menu
{
    bool ConfirmWindow::Render(std::string_view a_id, std::string_view a_titleKey, const std::string& a_message, bool a_confirmEnabled)
    {
        if (!open) {
            return false;
        }

        bool confirmed{};
        const auto title = std::format("{}###{}", Trans::Tr(a_titleKey), a_id);
        const float messageWidth = GUI::MeasureText(a_message.c_str()).width;
        const float windowWidth = std::max(520.0F, messageWidth + 80.0F);
        if (GUI::BeginWindow(title.c_str(), std::addressof(open), windowWidth, 170.0F, true)) {
            GUI::CenterNextItem(messageWidth);
            GUI::TextUnformatted(a_message.c_str());
            GUI::Spacing();

            const auto confirmLabel = Trans::Tr("Common.Action.Yes");
            const auto cancelLabel = Trans::Tr("Common.Action.Cancel");
            const auto confirmSize = MeasureCTAButton(confirmLabel.c_str());
            const auto cancelSize = MeasureCTAButton(cancelLabel.c_str());
            const float buttonWidth = std::max(confirmSize.x, cancelSize.x);
            const float buttonHeight = std::max(confirmSize.y, cancelSize.y);
            const auto actualConfirmSize = GUI::MeasureButton(confirmLabel.c_str(), buttonWidth, buttonHeight);
            const auto actualCancelSize = GUI::MeasureButton(cancelLabel.c_str(), buttonWidth, buttonHeight);
            constexpr float buttonSpacing{ 14.0F };
            GUI::CenterNextItem(actualConfirmSize.width + actualCancelSize.width + buttonSpacing);
            confirmed = CTAButton(confirmLabel.c_str(), a_confirmEnabled, Color::kCancelButtonColors, GUI::ImVec2{ buttonWidth, buttonHeight });

            GUI::SameLine(0.0F, buttonSpacing);

            if (CTAButton(cancelLabel.c_str(), true, Color::kNeutralButtonColors, GUI::ImVec2{ buttonWidth, buttonHeight })) {
                open = false;
            }

            // The caller sets this after the prompt is drawn, so a failure shows on the next frame.
            if (!error.empty()) {
                GUI::Spacing();
                GUI::TextWrapped("%s", Trans::Tr(error).c_str());
            }

            GUI::Spacing();
        }
        GUI::EndWindow();
        return confirmed;
    }
}
