#pragma once

#include "menu/confirm_window.hpp"
#include "profile/activity.hpp"

namespace MCMMemory::Menu
{
    struct ActivityColumn
    {
        std::string_view label;

        float width{};
    };

    // Singleton class that renders the activity menu.
    class ActivityMenu
    {
    public:

        static ActivityMenu* GetSingleton()
        {
            static ActivityMenu singleton;
            return std::addressof(singleton);
        }

        void Render();

    private:

        std::string FormatSummary(const ActivityEntry& a_entry) const;

        std::string FormatRelativeTime(const ActivityEntry& a_entry) const;

        std::string FormatExactTime(const ActivityEntry& a_entry) const;

        bool RenderClearHistory(const std::vector<ActivityEntry>& a_entries);

        bool RemoveEntries(uint64_t a_firstID, uint64_t a_lastID);

        void RenderDetails(const std::vector<ActivityEntry>& a_entries);

        bool BeginModTable(const ActivityEntry& a_entry, const char* a_id, const ActivityColumn* a_columns, size_t a_columnCount) const;

        void RenderModName(const ActivityModResult& a_mod) const;

        void RenderValue(uint32_t a_value) const;

        void RenderStatus(OperationResult a_result) const;

        void RenderBackupMods(const ActivityEntry& a_entry) const;

        void RenderRestoreMods(const ActivityEntry& a_entry) const;

        ConfirmWindow clearWindow;

        uint64_t selectedID{}, clearThroughID{};

        bool detailsOpen{};

        bool deleteFailed{};
    };

    inline void __stdcall RenderActivity()
    {
        ActivityMenu::GetSingleton()->Render();
    }
}
