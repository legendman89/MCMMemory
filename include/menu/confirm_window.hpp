#pragma once

#include <string>
#include <string_view>

namespace MCMMemory::Menu
{
    struct ConfirmWindow
    {
        bool Render(std::string_view a_id, std::string_view a_titleKey, const std::string& a_message, bool a_confirmEnabled);

        std::string error;

        bool open{};
    };
}
