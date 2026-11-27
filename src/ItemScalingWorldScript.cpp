/*
 * Copyright (C) 2026+ Turtle WoW Module Contributors
 * mod-twow-item-level-scaling
 */

#include "ItemScalingWorldScript.h"
#include "ItemScalingConfig.h"
#include "ItemScalingEquipSpell.h"
#include "ItemScalingRegistry.h"
#include "ItemScalingLive.h"
#include "Log.h"

ItemScalingWorldScript::ItemScalingWorldScript()
    : WorldScript("ItemScalingWorldScript", {
        WORLDHOOK_ON_BEFORE_WORLD_INITIALIZED,
        WORLDHOOK_ON_LOAD_CUSTOM_DATABASE_TABLE,
        WORLDHOOK_ON_AFTER_CONFIG_LOAD,
        WORLDHOOK_ON_UPDATE,
        WORLDHOOK_ON_SHUTDOWN
    })
{
}

void ItemScalingWorldScript::OnLoadCustomDatabaseTable()
{
    sItemScalingConfig->Load();
    if (!sItemScalingRegistry->IsDbSynchronized())
    {
        sItemScalingRegistry->OnLoadCustomDatabaseTable();
    }
}

void ItemScalingWorldScript::OnBeforeWorldInitialized()
{
    sLog.outString(">> Initializing mod-twow-item-level-scaling...");

    if (!sItemScalingConfig->Enable)
    {
        sLog.outString(">> mod-twow-item-level-scaling is disabled in configuration.");
        return;
    }

    ItemScalingEquipSpell::Initialize();
    sItemScalingRegistry->Initialize();
    sItemScalingLive->Initialize();
}

void ItemScalingWorldScript::OnUpdate(uint32 diff)
{
    sItemScalingLive->Update(diff);
    sItemScalingRegistry->ProcessPersistenceQueue();
}

void ItemScalingWorldScript::OnShutdown()
{
    sItemScalingRegistry->OnShutdown();
}

void ItemScalingWorldScript::OnAfterConfigLoad(bool reload)
{
    if (reload)
    {
        sLog.outString("[ItemScaling] Configuration changes take effect after a worldserver restart.");
        return;
    }

    sItemScalingConfig->Load();
    sItemScalingRegistry->OnLoadCustomDatabaseTable();
}

void AddItemScalingWorldScripts()
{
    new ItemScalingWorldScript();
}
