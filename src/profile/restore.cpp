#include "menu/hud.hpp"
#include "profile/restore.hpp"
#include "session.hpp"

#include "mcm/mcm_support.hpp"
#include "mcm/mcm_messages.hpp"
#include "utils/helper.hpp"
#include "utils/time.hpp"

namespace MCMMemory
{
    bool Restore::Install()
    {
        std::lock_guard lock(restoreMutex);
        if (installed) {
            return true;
        }

        auto* modEvents = SKSE::GetModCallbackEventSource();
        auto* ui = RE::UI::GetSingleton();
        if (!modEvents || !ui) {
            logger::error("Persistent profile restore could not find its event sources");
            return false;
        }

        modEvents->AddEventSink(static_cast<RE::BSTEventSink<SKSE::ModCallbackEvent>*>(this));
        ui->AddEventSink<RE::MenuOpenCloseEvent>(static_cast<RE::BSTEventSink<RE::MenuOpenCloseEvent>*>(this));
        installed = true;
        logger::info("Persistent profile restore events are successfully installed");
        return true;
    }

    void Restore::Clear()
    {
        // Leave the event sink installed, but discard everything from the previous restore.
        callWatch.Release();
        firstActionIndex = 0;
        pendingActionIndex = static_cast<size_t>(-1);
        mcmFailed = false;
        configLoaded = false;
        configValid = false;
        started = false;
        restoring = false;
        MCMMessages::SetRestoreActive(false);
        waitingForCharacterCreation = false;
        registryCheckQueued = false;
        currentActionIndex = 0;
        activeMCMIndex = 0;
        registryWait.Reset();
        stats.Reset();
        mcmStats.Reset();
        scheduledTaskID = 0;
        operationMode = OperationMode::Automatic;
        status = OperationStatus::Idle;
        requestFailed = false;
        journalMenuOpen = false;
        characterCreationOpen = false;
        mcmStarted = false;
        mcmOpen = false;
        mcmStatsRecorded = false;
        restoreMCMs.clear();
        actions.clear();
        activityMods.clear();
        mcmFilter.clear();
    }

    bool Restore::Begin(MCMFilter a_filter)
    {
        std::lock_guard lock(restoreMutex);
        if (status != OperationStatus::Idle) {
            logger::warn("Persistent profile restoration is already running");
            return false;
        }

        // A new session number makes callbacks from an older restore harmless.
        ++loadedGameSession;
        Clear();
        operationMode = OperationMode::Manual;
        mcmFilter = std::move(a_filter);
        configLoaded = true;
        configValid = LoadProfile();
        if (!configValid) {
            HUD::GetSingleton()->ShowFailure("HUD.Failure.RestoreFailed", "HUD.Failure.ProfileLoadFailed");
            return false;
        }

        status = OperationStatus::Running;
        HUD::GetSingleton()->ShowRestoreStarted();

        const auto kickerStatus = MCMKickerSupport::GetSingleton()->GetStatus();
        if (kickerStatus == MCMKickerSupport::Status::Waiting || kickerStatus == MCMKickerSupport::Status::Failed) {
            QueueRegistryCheck();
            logger::info("Manual persistent profile restoration is checking MCM Kicker registration");
            return status == OperationStatus::Running;
        }

        if (MCMRegistry::UsesCachedRegistry()) {
            // MCM registration may have been forced by user since the management table was opened.
            MCMRegistry::Refresh();
            QueueRegistryCheck(GetSettings().actionTrialDelaySeconds);
            logger::info("Manual persistent profile restoration is waiting for the external MCM registry");
            return status == OperationStatus::Running;
        }

        const auto registeredMCMs = MCMRegistry().ReadRegisteredMCMs();
        if (registeredMCMs.empty()) {
            HUD::GetSingleton()->ShowFailure("HUD.Failure.RestoreFailed", "HUD.Failure.NoRegisteredMCMs");
            logger::warn("Manual persistent profile restoration found no registered MCMs");
            status = OperationStatus::Idle;
            return false;
        }

        MatchRegisteredMCMs(registeredMCMs);
        StartRestore();
        logger::info("Manual persistent profile restoration started from {} registered MCMs", registeredMCMs.size());
        return status == OperationStatus::Running;
    }

    bool Restore::Cancel()
    {
        std::lock_guard lock(restoreMutex);
        if (status != OperationStatus::Running) {
            return false;
        }

        status = OperationStatus::Stopping;
        MCMMessages::SetRestoreActive(false);
        started = true;
        callWatch.Cancel();
        if (!restoring) {
            // Registration cancellation does not depend on the next registry event.
            QueueNextAction(0.0F);
        }
        logger::info("Persistent profile restoration cancellation requested");
        return true;
    }

    bool Restore::QueueWatch()
    {
        if (Scheduler::GetSingleton()->ScheduleAfterSeconds(MCMWatchTask<Restore>{ this, loadedGameSession }, mcmWatchIntervalSeconds)) {
            return true;
        }
        logger::error("Persistent profile restore could not schedule its watchdog");
        FinishCancellation(OperationResult::Failed, callWatch.HasCall() || mcmOpen);
        return false;
    }

    void Restore::CheckCalls(uint64_t a_loadedGameSession)
    {
        std::lock_guard lock(restoreMutex);
        if (a_loadedGameSession != loadedGameSession || status == OperationStatus::Idle) {
            return;
        }
        const auto callStatus = callWatch.Check();
        if (callStatus == MCMCallStatus::Expired) {
            HandleExpiredCall();
            if (status != OperationStatus::Idle) {
                QueueWatch();
            }
            return;
        }
        if (callStatus == MCMCallStatus::Completed || (status == OperationStatus::Stopping && callStatus == MCMCallStatus::None)) {
            auto* tasks = SKSE::GetTaskInterface();
            if (tasks) {
                tasks->AddTask(RestoreTask{ loadedGameSession, scheduledTaskID });
            }
        }
        QueueWatch();
    }

    void Restore::Reset(bool a_autoRestoreAllowed)
    {
        std::lock_guard lock(restoreMutex);
        // Cancel old tasks and wait for MCM registration again.
        ++loadedGameSession;
        Clear();
        autoRestoreAllowed = a_autoRestoreAllowed;
        waitingForCharacterCreation = a_autoRestoreAllowed;
        HUD::GetSingleton()->HideMenuWarning();
        logger::info("Persistent profile restore event reset; automatic restore allowed: {}", autoRestoreAllowed);
    }

    RE::BSEventNotifyControl Restore::ProcessEvent(const SKSE::ModCallbackEvent* a_event, RE::BSTEventSource<SKSE::ModCallbackEvent>*)
    {
        // SkyUI sends this after its config manager has started registering MCMs.
        if (!a_event || a_event->eventName != "SKICP_configManagerReady") {
            return RE::BSEventNotifyControl::kContinue;
        }

        CheckAutomaticRestore();
        return RE::BSEventNotifyControl::kContinue;
    }

    void Restore::CheckAutomaticRestore()
    {
        std::lock_guard lock(restoreMutex);
        if (started || !autoRestoreAllowed || !GetSettings().autoRestore) {
            return;
        }
        if (!configLoaded) {
            configLoaded = true;
            configValid = LoadProfile();
        }
        if (!configValid) {
            return;
        }
        if (!registryCheckQueued) {
            status = OperationStatus::Running;
            QueueRegistryCheck();
            if (!registryCheckQueued) {
                status = OperationStatus::Idle;
            }
        }
    }

    RE::BSEventNotifyControl Restore::ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*)
    {
        if (!a_event) {
            return RE::BSEventNotifyControl::kContinue;
        }

        const std::string_view menuName{ a_event->menuName.c_str() };
        const bool mainMenu = menuName == RE::MainMenu::MENU_NAME;
        const bool journalMenu = !HostBridge::Present() && menuName == RE::JournalMenu::MENU_NAME;
        const bool characterMenu = menuName == RE::RaceSexMenu::MENU_NAME;
        
        if (mainMenu && a_event->opening) {
            GameSession::GetSingleton()->End();
            return RE::BSEventNotifyControl::kContinue;
        }

        if (!journalMenu && !characterMenu) {
            return RE::BSEventNotifyControl::kContinue;
        }

        if (characterMenu && a_event->opening && REL::Module::IsVR() && !IsGameLoaded()) {
            GameSession::GetSingleton()->Start(true, "VR character creation");
            CheckAutomaticRestore();
        }

        std::lock_guard lock(restoreMutex);
        if (characterMenu) {
            characterCreationOpen = a_event->opening;
            if (restoring) {
                if (characterCreationOpen) {
                    logger::info("Character creation opened; MCM restore actions are paused");
                }
                else {
                    logger::info("Character creation closed; MCM restore actions are resuming");
                }
            }
            else if (!started) {
                registryWait.Reset();
                if (characterCreationOpen) {
                    logger::info("Character creation opened; MCM registry checks are paused");
                }
                else {
                    waitingForCharacterCreation = false;
                    logger::info("Character creation closed; MCM registry stability will be checked again");
                }
                if (!characterCreationOpen && configValid && !registryCheckQueued) {
                    QueueRegistryCheck();
                }
            }
            return RE::BSEventNotifyControl::kContinue;
        }

        journalMenuOpen = a_event->opening;
        if (journalMenuOpen && restoring) {
            CloseJournalMenu();
        }

        return RE::BSEventNotifyControl::kContinue;
    }

    void Restore::CheckRegistry(uint64_t a_loadedGameSession)
    {
        std::lock_guard lock(restoreMutex);
        if (a_loadedGameSession != loadedGameSession) {
            return;
        }

        registryCheckQueued = false;
        if (status == OperationStatus::Stopping) {
            FinishCancellation();
            return;
        }
        if (started || !configValid || (operationMode == OperationMode::Automatic && (!autoRestoreAllowed || !GetSettings().autoRestore))) {
            return;
        }

        auto* ui = RE::UI::GetSingleton();
        const bool characterMenuOpen = ui && ui->IsMenuOpen(RE::RaceSexMenu::MENU_NAME);
        if (operationMode == OperationMode::Automatic && waitingForCharacterCreation) {
            if (characterMenuOpen) {
                characterCreationOpen = true;
            }
            else if (characterCreationOpen) {
                characterCreationOpen = false;
                waitingForCharacterCreation = false;
                registryWait.Reset();
                logger::info("Character creation has closed; starting the MCM registry stability check");
            }

            if (waitingForCharacterCreation) {
                QueueRegistryCheck(registryCheckDelaySeconds);
                return;
            }
        }
        if (characterMenuOpen) {
            if (!characterCreationOpen) {
                logger::info("Character creation is open; MCM registry checks are paused");
            }
            characterCreationOpen = true;
            registryWait.Reset();
            QueueRegistryCheck(registryCheckDelaySeconds);
            return;
        }
        if (characterCreationOpen) {
            characterCreationOpen = false;
            registryWait.Reset();
            logger::info("Character creation has closed; restarting the MCM registry stability check");
        }

        const auto kickerStatus = MCMKickerSupport::GetSingleton()->GetStatus();
        if (kickerStatus == MCMKickerSupport::Status::Waiting) {
            QueueRegistryCheck(registryCheckDelaySeconds);
            return;
        }
        if (kickerStatus == MCMKickerSupport::Status::Failed) {
            started = true;
            status = OperationStatus::Idle;
            HUD::GetSingleton()->ShowFailure("HUD.Failure.RestoreFailed", "HUD.Failure.RegistrationIncomplete");
            logger::error("Persistent profile restoration stopped because MCM Kicker registration was not confirmed");
            return;
        }
        if (!HostBridge::Present() && kickerStatus == MCMKickerSupport::Status::Ready && ui && ui->IsMenuOpen(RE::JournalMenu::MENU_NAME)) {
            // A registration window belongs to the other mod, not to our operation.
            QueueRegistryCheck(registryCheckDelaySeconds);
            return;
        }

        // The ready event can arrive before every MCM is registered, so wait for an unchanged list.
        auto registeredMCMs = MCMRegistry().ReadRegisteredMCMs();
        if (MCMRegistry::IsRefreshing()) {
            logger::debug("Persistent profile restore is waiting for the external MCM registry query");
            QueueRegistryCheck(operationMode == OperationMode::Manual ? GetSettings().actionTrialDelaySeconds : registryCheckDelaySeconds);
            return;
        }

        if (operationMode == OperationMode::Manual || kickerStatus == MCMKickerSupport::Status::Ready) {
            if (!registeredMCMs.empty()) {
                MatchRegisteredMCMs(registeredMCMs);
                StartRestore();
                return;
            }

            const auto result = registryWait.Update(registeredMCMs);
            if (result == RegistryWaitResult::Expired) {
                logger::error("Persistent profile restoration found no registered MCMs after waiting");
                HUD::GetSingleton()->ShowFailure("HUD.Failure.RestoreFailed", "HUD.Failure.NoRegisteredMCMs");
                status = OperationStatus::Idle;
                return;
            }

            MCMRegistry::Refresh();
            QueueRegistryCheck(GetSettings().actionTrialDelaySeconds);
            return;
        }

        const auto result = registryWait.Update(registeredMCMs);
        if (result == RegistryWaitResult::Ready) {
            MatchRegisteredMCMs(registeredMCMs);
            StartRestore();
            return;
        }
        if (result == RegistryWaitResult::Expired) {
            configValid = false;
            logger::error("Persistent profile restore stopped because the MCM registry did not become stable");
            HUD::GetSingleton()->ShowFailure("HUD.Failure.RestoreFailed", "HUD.Failure.RegistrationIncomplete");
            status = OperationStatus::Idle;
            return;
        }
        if (result == RegistryWaitResult::Empty) {
            logger::info("Persistent profile restore is waiting for MCM registry entries (check {})", registryWait.checkCount);
        }
        else if (result == RegistryWaitResult::Changed) {
            logger::info("Persistent profile restore caught {} registered MCMs and is waiting for registration to settle", registeredMCMs.size());
        }
        else {
            logger::info("Persistent profile restore registry is unchanged (quiet check {} of {})", registryWait.quietCheckCount, requiredStableRegistryChecks);
        }

        MCMRegistry::Refresh();
        QueueRegistryCheck(registryCheckDelaySeconds);
    }

    void Restore::StartRestore()
    {
        if (!callWatch.Acquire(true)) {
            started = true;
            status = OperationStatus::Idle;
            HUD::GetSingleton()->ShowFailure("HUD.Failure.RestoreStopped", "HUD.Failure.ScriptBusy");
            return;
        }
        // Build the per-MCM actions queue.
        BuildActionQueue();
        started = true;
        currentActionIndex = 0;
        if (actions.empty()) {
            callWatch.Release();
            logger::warn("Persistent profile restoration has no actions after finding available MCMs");
            if (operationMode == OperationMode::Manual) {
                HUD::GetSingleton()->ShowFailure("HUD.Failure.RestoreStopped", "HUD.Failure.NoMatchingMCMs");
            }
            status = OperationStatus::Idle;
            return;
        }

        restoring = true;
        MCMMessages::SetRestoreActive(true);

        if (operationMode == OperationMode::Automatic) {
            HUD::GetSingleton()->ShowRestoreStarted();
        }
        if (auto* ui = RE::UI::GetSingleton()) {
            journalMenuOpen = !HostBridge::Present() && ui->IsMenuOpen(RE::JournalMenu::MENU_NAME);
        }
        if (journalMenuOpen) {
            CloseJournalMenu();
        }
        logger::info("Starting persistent profile restoration with {} actions", actions.size());
        if (!QueueWatch()) {
            return;
        }
        QueueNextAction(0.0F);
    }

    void Restore::FinishRestore()
    {
        MCMMessages::SetRestoreActive(false);
        callWatch.Release();
        restoring = false;
        status = OperationStatus::Idle;
        HUD::GetSingleton()->HideMenuWarning();
        logger::info("Persistent profile restoration completed: {} applied, {} unchanged, {} skipped", stats.appliedSettingCount, stats.unchangedSettingCount, stats.skippedSettingCount);
        const auto result = MCMResultsStatus(activityMods);
        Activity::GetSingleton()->RecordRestore(operationMode, stats, activityMods, result);
        if (result == OperationResult::Completed) {
            HUD::GetSingleton()->ShowRestoreSummary(stats);
        }
        else {
            HUD::GetSingleton()->ShowFailure("HUD.Failure.RestoreStopped", "HUD.Failure.RestoreIncomplete");
        }
    }

    void Restore::FinishMCMStats(size_t a_mcmIndex, OperationResult a_result)
    {
        if (a_mcmIndex >= restoreMCMs.size()) {
            return;
        }

        // Keep one short result for the MCM and add it to the final result.
        mcmStats.MCMCount = 1;
        const auto& identity = restoreMCMs[a_mcmIndex].identity;
        UpdateMCMResult(activityMods, ActivityModResult(identity, mcmStats, a_result), &ActivityModResult::restoreStats, stats);

        if (a_result == OperationResult::Completed) {
            HUD::GetSingleton()->ShowRestoreMCM(identity.modName, mcmStats, operationMode);
        }
        mcmStatsRecorded = true;
        logger::info("Recorded '{}' restore result '{}': {} applied, {} unchanged, {} skipped", identity.modName, OperationResultName(a_result), mcmStats.appliedSettingCount, mcmStats.unchangedSettingCount, mcmStats.skippedSettingCount);
        mcmStats.Reset();
    }

    void Restore::HandleExpiredCall()
    {
        callWatch.TracePending();
        callWatch.Abandon();
        ++scheduledTaskID;
        pendingActionIndex = static_cast<size_t>(-1);
        mcmOpen = false;
        if (status == OperationStatus::Stopping) {
            FinishCancellation();
            return;
        }
        if (!mcmStarted || activeMCMIndex >= restoreMCMs.size()) {
            FinishCancellation(OperationResult::Failed);
            return;
        }

        mcmFailed = true;
        requestFailed = false;
        const size_t closeIndex = FindMCMClose();
        currentActionIndex = std::min(closeIndex + 1, actions.size());
        logger::error("Persistent profile restore is abandoning '{}' and continuing with the remaining MCMs", restoreMCMs[activeMCMIndex].identity.modID);
        CompleteMCM();
        QueueNextAction(0.0F);
    }

    size_t Restore::FindMCMClose() const
    {
        size_t index = firstActionIndex;
        while (index < actions.size() && (actions[index].type != RestoreActionType::CloseConfig || actions[index].reopenStep)) {
            ++index;
        }
        return index;
    }

    void Restore::FailMCM()
    {
        mcmFailed = true;
        requestFailed = false;
        const size_t closeIndex = FindMCMClose();
        // Never run more settings on a page whose preparation failed.
        currentActionIndex = closeIndex;
        if (!mcmOpen) {
            currentActionIndex = std::min(closeIndex + 1, actions.size());
            CompleteMCM();
        }
    }

    void Restore::CompleteMCM()
    {
        auto& mcm = restoreMCMs[activeMCMIndex];
        const size_t closeIndex = FindMCMClose();
        const bool canRetry = !MCMCallWatch::IsUnavailable(mcm.identity.modID);
        if (mcmFailed && canRetry && !mcm.retryQueued && closeIndex < actions.size()) {
            // Append once, after the remaining MCMs. Finished settings keep their flag.
            std::vector<RestoreAction> retry(actions.begin() + firstActionIndex, actions.begin() + closeIndex + 1);
            actions.insert(actions.end(), retry.begin(), retry.end());
            mcm.retryQueued = true;
            logger::warn("Profile restore queued '{}' for one final attempt after the remaining MCMs", mcm.identity.modID);
        }
        else if (mcmFailed) {
            for (size_t index = firstActionIndex; index < closeIndex; ++index) {
                if (IsRestoreApplyAction(actions[index].type) && !actions[index].completed) {
                    ++mcmStats.skippedSettingCount;
                }
            }
        }
        mcm.previousStats = mcmStats;
        FinishMCMStats(activeMCMIndex, mcmFailed ? OperationResult::Failed : OperationResult::Completed);
        mcmStarted = false;
        callWatch.EndRecovery();
    }

    void Restore::CloseJournalMenu()
    {
        if (!RequestJournalMenuClose()) {
            logger::error("Persistent profile restore could not close the Journal Menu");
            return;
        }

        HUD::GetSingleton()->ShowMenuWarning("HUD.Warning.Restore.Detail");
        logger::warn("Journal Menu opened during profile restore and was closed");
    }

    void Restore::RunNextAction(uint64_t a_loadedGameSession, uint64_t a_taskID)
    {
        std::lock_guard lock(restoreMutex);
        // Ignore callbacks from an older loaded game or an action that has already been replaced.
        if (a_loadedGameSession != loadedGameSession || a_taskID != scheduledTaskID || status == OperationStatus::Idle) {
            return;
        }
        const auto callStatus = callWatch.Check();
        if (callStatus == MCMCallStatus::Waiting) {
            return;
        }
        if (callStatus == MCMCallStatus::Expired) {
            HandleExpiredCall();
            return;
        }
        ++scheduledTaskID;
        if (callStatus == MCMCallStatus::Completed) {
            const bool closing = callWatch.IsClosing();
            const bool timedOut = callWatch.TimedOut();
            const bool confirmationDeclined = callWatch.ConfirmationDeclined();
            bool activationClose{};
            bool reopenClose{};
            callWatch.Consume();
            if (confirmationDeclined && activeMCMIndex < restoreMCMs.size()) {
                restoreMCMs[activeMCMIndex].confirmationRequired = true;
            }
            if (pendingActionIndex < actions.size()) {
                auto& completedAction = actions[pendingActionIndex];
                activationClose = completedAction.activationStep && completedAction.type == RestoreActionType::CloseConfig;
                reopenClose = completedAction.reopenStep && completedAction.type == RestoreActionType::CloseConfig;
                if (completedAction.type == RestoreActionType::ActivateMCM && completedAction.mcmIndex < restoreMCMs.size()) {
                    restoreMCMs[completedAction.mcmIndex].activationPending = true;
                }
                if (completedAction.type == RestoreActionType::ApplyClicks) {
                    CompleteClicksAction(completedAction, status != OperationStatus::Stopping && !timedOut && !confirmationDeclined);
                }
                else if (completedAction.type == RestoreActionType::ApplyCycle) {
                    CompleteCycleAction(completedAction, status != OperationStatus::Stopping && !timedOut && !confirmationDeclined);
                }
                else if (IsRestoreApplyAction(completedAction.type)) {
                    if (timedOut && completedAction.command) {
                        ++mcmStats.skippedSettingCount;
                        logger::warn("Command '{}' timed out; it will not be clicked again automatically", completedAction.optionLabel);
                    }
                    else if (confirmationDeclined) {
                        ++mcmStats.skippedSettingCount;
                        logger::warn("Restore of '{}' in '{}' needs user confirmation and was skipped", completedAction.DisplayName(), restoreMCMs[completedAction.mcmIndex].identity.modID);
                    }
                    else {
                        ++mcmStats.appliedSettingCount;
                    }
                    completedAction.completed = true;
                }
                else if (completedAction.type == RestoreActionType::NotifySettingChanged) {
                    completedAction.completed = true;
                }
            }
            pendingActionIndex = static_cast<size_t>(-1);
            if (closing) {
                mcmOpen = false;
            }
            if (status != OperationStatus::Stopping) {
                if (timedOut || confirmationDeclined) {
                    mcmFailed = true;
                }
                // A reopen close is followed by the OpenConfig that continues with the same MCM.
                if (closing && (!reopenClose || mcmFailed)) {
                    if (activationClose && !mcmFailed) {
                        auto& mcm = restoreMCMs[activeMCMIndex];
                        mcm.activationWaitEndsAt = TimeAfter(std::chrono::steady_clock::now(), GetSettings().scriptCallTimeoutSeconds + mcmActivationDelaySeconds);
                        if (mcm.activationPending) {
                            logger::info("MCM '{}' is starting; its settings will continue after a {} second delay", mcm.identity.modID, mcmActivationDelaySeconds);
                            QueueNextAction(mcmActivationDelaySeconds);
                            return;
                        }
                    }
                    else {
                        CompleteMCM();
                    }
                }
                else if (timedOut || confirmationDeclined) {
                    FailMCM();
                }
            }
        }
        if (status == OperationStatus::Stopping) {
            ContinueCancellation();
            return;
        }
        if (currentActionIndex >= actions.size()) {
            FinishRestore();
            return;
        }
        if (auto* ui = RE::UI::GetSingleton()) {
            journalMenuOpen = !HostBridge::Present() && ui->IsMenuOpen(RE::JournalMenu::MENU_NAME);
            characterCreationOpen = ui->IsMenuOpen(RE::RaceSexMenu::MENU_NAME);
        }
        if (characterCreationOpen) {
            QueueNextAction(GetSettings().actionTrialDelaySeconds);
            return;
        }
        if (journalMenuOpen) {
            CloseJournalMenu();
            QueueNextAction(GetSettings().actionTrialDelaySeconds);
            return;
        }

        auto& action = actions[currentActionIndex];
        // During Bridge restores, wait until the next refresh of a disabled text control.
        if (callWatch.UsesHost() && action.type == RestoreActionType::ApplyClicks && action.refreshingCycle && action.hostControlNextCheck != TimePoint{}) {
            const auto remaining = std::chrono::duration<float>(action.hostControlNextCheck - std::chrono::steady_clock::now()).count();
            if (remaining > 0.0F) {
                QueueNextAction(remaining);
                return;
            }
            action.hostControlNextCheck = {};
        }
        if (action.type == RestoreActionType::OpenConfig && !action.reopenStep) {
            auto& mcm = restoreMCMs[action.mcmIndex];
            // Each MCM gets its own applied, unchanged and skipped counts.
            mcmStats = mcm.previousStats;
            firstActionIndex = currentActionIndex;
            mcmFailed = mcm.confirmationRequired;
            activeMCMIndex = action.mcmIndex;
            mcmStarted = true;
            mcmStatsRecorded = false;
            if (action.activationStep) {
                mcm.activationPending = true;
                mcm.activationWaitEndsAt = TimeAfter(std::chrono::steady_clock::now(), GetSettings().scriptCallTimeoutSeconds);
            }
        }

        // SkyUI may still be closing this MCM from the journal, 
        // restore the other MCMs first through the final retry,
        // and wait only if it's still closing by then.
        if (action.type == RestoreActionType::OpenConfig && MCMCloseWatch::GetSingleton()->IsClosing(restoreMCMs[action.mcmIndex].mcmScript)) {
            if (!restoreMCMs[action.mcmIndex].retryQueued && !action.activationStep) {
                logger::info("'{}' is still closing from the Journal Menu; restoring it after the remaining MCMs", restoreMCMs[action.mcmIndex].identity.modID);
                FailMCM();
                QueueNextAction(0.0F);
            }
            else {
                QueueNextAction(GetSettings().actionTrialDelaySeconds);
            }
            return;
        }

        auto& activeMCM = restoreMCMs[action.mcmIndex];
        if (action.type == RestoreActionType::ActivateMCM && activeMCM.activation) {
            const auto enabled = MCMActivationSupport::IsEnabled(MCMScript(activeMCM.mcmScript), *activeMCM.activation);
            // Already enabled.
            if (enabled && *enabled) {
                action.completed = true;
                activeMCM.activationPending = false;
                logger::info("MCM '{}' is already enabled", activeMCM.identity.modID);
            }
            // Not yet, wo we retry again after a delay.
            else if (!enabled && std::chrono::steady_clock::now() < activeMCM.activationWaitEndsAt && currentActionIndex > 0) {
                if (activeMCM.activation->selection.pageIndex >= 0) {
                    --currentActionIndex;
                }
                QueueNextAction(GetSettings().actionTrialDelaySeconds);
                return;
            }
        }
        // Check if MCM is safely enabled before restoring its saved settings.
        if (action.type == RestoreActionType::VerifyMCM && activeMCM.activation) {
            const auto enabled = MCMActivationSupport::IsEnabled(MCMScript(activeMCM.mcmScript), *activeMCM.activation);
            if (enabled && *enabled) {
                action.completed = true;
                activeMCM.activationPending = false;
                ++currentActionIndex;
                logger::info("MCM '{}' is enabled; restoring its saved settings", activeMCM.identity.modID);
                QueueNextAction(0.0F);
                return;
            }
            if (activeMCM.activationPending) {
                action.completed = true;
                activeMCM.activationPending = false;
                ++currentActionIndex;
                logger::info("MCM '{}' completed its activation request; restoring its saved settings", activeMCM.identity.modID);
                QueueNextAction(0.0F);
                return;
            }
            if (std::chrono::steady_clock::now() < activeMCM.activationWaitEndsAt && currentActionIndex > 0) {
                if (activeMCM.activation->selection.pageIndex >= 0) {
                    --currentActionIndex;
                }
                QueueNextAction(GetSettings().actionTrialDelaySeconds);
                return;
            }

            mcmFailed = true;
            logger::error("MCM '{}' did not expose its enabled state before the activation wait expired", activeMCM.identity.modID);
            FailMCM();
            QueueNextAction(0.0F);
            return;
        }

        // Some settings need one call to prepare their data and another call to apply the value.
        const bool applyAction = IsRestoreApplyAction(action.type);
        const bool requestAction = action.controlType != ControlType::Unknown && !applyAction;
        const bool validAction = action.completed || IsActionValid(action) || ResolveMovedControl(action);
        bool directRequestUnneeded{};
        if (requestAction && currentActionIndex + 1 < actions.size()) {
            // A menu used to be excluded here because its value could only 
            // be read from the dialog data. Saving the shown text with the index gives it a
            // value that can be read directly from the page, so the call can be skipped too.
            auto& nextAction = actions[currentActionIndex + 1];
            if (validAction && action.type == RestoreActionType::RequestInputDialogData && nextAction.type == RestoreActionType::SetInputText) {
                // Compare and write the same input that the request will open.
                nextAction.optionIndex = action.optionIndex;
            }
            const bool readableValue = action.controlType != ControlType::Menu || !nextAction.valueText.empty();
            directRequestUnneeded = nextAction.completed || (readableValue && !IsActionNeeded(nextAction));
        }
        bool runAction = true;
        if (action.completed || directRequestUnneeded) {
            // The current value already matches, so its preparation call is unnecessary.
            runAction = false;
        }
        else if (applyAction && requestFailed) {
            // Never apply a value when the call that prepared its control data failed.
            runAction = false;
            requestFailed = false;
            ++mcmStats.skippedSettingCount;
            logger::warn("Skipping '{}' because its data request failed", action.DisplayName());
        }
        else if (!validAction) {
            // A page still being rebuilt reports the wrong control, so wait before giving up.
            if (action.settleChecks < maximumSettleChecks && !IsActionPageReady(action)) {
                ++action.settleChecks;
                logger::debug("Waiting for page {} of '{}' before restoring '{}' (check {})", action.pageIndex, restoreMCMs[action.mcmIndex].identity.modID, action.DisplayName(), action.settleChecks);
                QueueNextAction(GetSettings().actionTrialDelaySeconds);
                return;
            }
            // The option index may now belong to another control after a mod update.
            runAction = false;
            if (requestAction) {
                requestFailed = true;
            }
            if (applyAction) {
                ++mcmStats.skippedSettingCount;
                logger::warn("Skipping changed or missing control '{}' in '{}'", action.DisplayName(), restoreMCMs[action.mcmIndex].identity.modID);
            }
        }
        else if (applyAction && !IsActionNeeded(action)) {
            // Avoid triggering the MCM callback when the saved value is up to date.
            runAction = false;
            ++mcmStats.unchangedSettingCount;
            logger::debug("Profile setting '{}' already matches", action.DisplayName());
        }

        bool dispatched{};
        uint64_t continuationTaskID{};
        if (runAction) {
            // A successful Papyrus call queues the next action through this callback.
            continuationTaskID = ++scheduledTaskID;
            pendingActionIndex = currentActionIndex;
            dispatched = RunAction(action, RestoreTask{ loadedGameSession, continuationTaskID });
            if (!dispatched) {
                pendingActionIndex = static_cast<size_t>(-1);
                logger::error("Profile restore action {} ({}) failed; this MCM needs recovery", currentActionIndex, RestoreActionFunctionName(action.type));
                if (action.type == RestoreActionType::CloseConfig && !action.reopenStep) {
                    FinishCancellation(OperationResult::Failed, true);
                    return;
                }
                FailMCM();
                QueueNextAction(0.0F);
                return;
            }
            if (action.type == RestoreActionType::OpenConfig && dispatched) {
                mcmOpen = true;
            }
        }

        if (applyAction) {
            // A failed request only belongs to the apply action immediately after it.
            requestFailed = false;
        }
        if (applyAction && !dispatched) {
            action.completed = true;
        }

        ++currentActionIndex;
        if (currentActionIndex >= actions.size()) {
            if (!dispatched) {
                FinishRestore();
            }
            return;
        }

        if (!dispatched) {
            // Skipped and failed calls have no Papyrus callback to continue the queue.
            QueueNextAction(0.0F);
        }
    }

    void Restore::ContinueCancellation()
    {
        // Close an open MCM through the same callback queue before stopping.
        if (mcmOpen && activeMCMIndex < restoreMCMs.size()) {
            const uint64_t continuationTaskID = ++scheduledTaskID;
            pendingActionIndex = static_cast<size_t>(-1);
            if (CallMCMFunction(activeMCMIndex, "CloseConfig", RE::MakeFunctionArguments(), RestoreTask{ loadedGameSession, continuationTaskID })) {
                logger::info("Persistent profile restore is closing '{}' before cancellation", restoreMCMs[activeMCMIndex].identity.modID);
                return;
            }
            logger::warn("Persistent profile restore could not close '{}' during cancellation", restoreMCMs[activeMCMIndex].identity.modID);
            FinishCancellation(OperationResult::Cancelled, true);
            return;
        }

        FinishCancellation();
    }

    void Restore::FinishCancellation(OperationResult a_result, bool a_unsafe)
    {
        MCMMessages::SetRestoreActive(false);
        // Values already applied remain changed, so record the interrupted result.
        if (mcmStarted && !mcmStatsRecorded) {
            FinishMCMStats(activeMCMIndex, a_result);
        }

        ++scheduledTaskID;
        restoring = false;
        registryCheckQueued = false;
        status = OperationStatus::Idle;
        callWatch.Release(a_unsafe);
        mcmOpen = false;
        HUD::GetSingleton()->HideMenuWarning();
        Activity::GetSingleton()->RecordRestore(operationMode, stats, activityMods, a_result);
        if (a_unsafe || a_result == OperationResult::Failed) {
            HUD::GetSingleton()->ShowFailure("HUD.Failure.RestoreStopped", a_unsafe ? "HUD.Failure.ScriptBusy" : "HUD.Failure.RestoreIncomplete");
        }
        else {
            HUD::GetSingleton()->ShowRestoreCancelled(stats);
        }
        logger::info("Persistent profile restoration ended ({}): {} settings changed in {} MCMs", OperationResultName(a_result), stats.appliedSettingCount, stats.MCMCount);
    }
}
