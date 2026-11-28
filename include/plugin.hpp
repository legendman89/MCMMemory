#pragma once

#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>
#include <Windows.h>

#ifdef GetObject
#undef GetObject
#endif

#include <array>
#include <mutex>
#include <format>
#include <memory>
#include <thread>
#include <string>
#include <atomic>
#include <chrono>
#include <vector>
#include <cstdint>
#include <utility>
#include <fstream>
#include <optional>
#include <algorithm>
#include <functional>
#include <filesystem>
#include <string_view>
#include <unordered_map>
#include <nlohmann/json.hpp>

using namespace std::literals;

namespace logger = SKSE::log;

namespace MCMMemory
{
    using uchar_t = unsigned char;

    inline std::atomic<bool> gameLoaded{};

    inline bool IsGameLoaded()
    {
        return gameLoaded.load(std::memory_order_relaxed);
    }

    inline void SetGameLoaded(bool a_loaded)
    {
        gameLoaded.store(a_loaded, std::memory_order_relaxed);
    }

    inline std::filesystem::path GetGameDataPath()
    {
        auto executable = std::filesystem::path(REL::Module::get().filename());
        return executable.parent_path() / "Data";
    }

    inline std::filesystem::path GetPluginDataPath()
    {
        return GetGameDataPath() / "SKSE" / "Plugins" / PRODUCT_NAME;
    }
}
