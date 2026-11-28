#pragma once

#include <functional>
#include <string>
#include <vector>

namespace MCMMemory::Menu
{
    struct CaptureKeyList
    {
        CaptureKeyList();

        std::vector<int> codes;

        std::vector<std::string> names;

        std::vector<const char*> items;
    };

    inline const CaptureKeyList& GetCaptureKeyList()
    {
        static const CaptureKeyList keys;
        return keys;
    }

    inline constexpr float CaptureKeyFieldWidth{ 180.0F };

    void RenderAutomation(const std::function<void()>& a_renderCaptureKey);

    void RenderCaptureKeyCombo();
}
