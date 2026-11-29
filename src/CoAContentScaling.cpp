/*
 * CoA Universal Content Scaling
 * CoAContentScaling: Implementation of master controller, scripts and hooks.
 */

#include "CoAContentScaling.h"
#include "Chat.h"
#include "AdaptiveEncounterAPI.h"
#include "AllMapScript.h"
#include "CoAContentScalingConfig.h"
#include "CoACreatureScaling.h"
#include "CombatBudgetProfile.h"
#include "Config.h"
#include "ContentPackRegistry.h"
#include "Creature.h"
#include "CreatureData.h"
#include "DBCEnums.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "Field.h"
#include "GameTime.h"
#include "Group.h"
#include "GroupMgr.h"
#include "GeneratedContentCensus.h"
#include "InstanceProfile.h"
#include "InstanceScaleContext.h"
#include "ItemBudgetScaler.h"
#include "LFGMgr.h"
#include "LocalLevelScaling.h"
#include "Log.h"
#include "LootMgr.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ProgressionRewardResolver.h"
#include "QueryResult.h"
#include "QuestDef.h"
#include "ScriptMgr.h"
#include "SoloAssistPolicy.h"
#include "SpellAuraDefines.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "World.h"
#include "WorldPacket.h"
#include <algorithm>
#include <cmath>

void AddCoAContentScalingCommands();

CoAContentScaling* CoAContentScaling::Instance()
{
    static CoAContentScaling instance;
    return &instance;
}

void CoAContentScaling::LoadHealthMultipliers()
{
    auto const read = [](char const* key)
    {
        float const value = sConfigMgr->GetOption<float>(key, 1.0f);
        return std::isfinite(value) ? std::clamp(value, 0.1f, 10.0f) : 1.0f;
    };
    _healthWorldMultiplier = read(CoAContentScalingConfigKeys::HealthWorldMultiplier);
    _healthDungeonMultiplier = read(CoAContentScalingConfigKeys::HealthDungeonMultiplier);
    _healthRaidMultiplier = read(CoAContentScalingConfigKeys::HealthRaidMultiplier);
    _healthTrashMultiplier = read(CoAContentScalingConfigKeys::HealthTrashMultiplier);
    _healthBossMultiplier = read(CoAContentScalingConfigKeys::HealthBossMultiplier);
}

void CoAContentScaling::LoadConfig()
{
    LoadHealthMultipliers();
    _enabled = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::Enable, true);
    _groupScalingEnabled = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::GroupScalingEnable, true);
    _lfgAllowPartialGroups = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::LfgAllowPartialGroups, true);
    _worldLeechEnabled = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::WorldLeechEnable, false);
    float const leechPercent = sConfigMgr->GetOption<float>(CoAContentScalingConfigKeys::WorldLeechPercent, 5.0f);
    _worldLeechPercent = std::isfinite(leechPercent) ? std::clamp(leechPercent, 0.0f, 100.0f) : 5.0f;
    float const configuredDamage = sConfigMgr->GetOption<float>(CoAContentScalingConfigKeys::DamageMultiplier, 1.0f);
    _damageMultiplier = std::isfinite(configuredDamage) ? std::clamp(configuredDamage, 0.25f, 2.0f) : 1.0f;
    _lockOnEncounterStart = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::GroupScalingLockOnEncounterStart, true);
    _allowSoloRaids = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::GroupScalingAllowSoloRaids, true);
    _adaptiveMechanicsEnabled = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::AdaptiveMechanicsEnable, true);
    _removeClassRestrictions = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::RemoveItemClassRestrictions, false);
    _scaleLootCount = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::RewardsScaleLootCount, true);
    _debug = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::Debug, false);

    std::string const rawProgressionMode = sConfigMgr->GetOption<std::string>(CoAContentScalingConfigKeys::ProgressionMode, "Auto");
    _progressionMode = CoAContentScalingConfig::ParseProgressionMode(rawProgressionMode);

    _customClassicEnd = static_cast<uint8>(sConfigMgr->GetOption<uint32>(CoAContentScalingConfigKeys::ProgressionClassicEnd, 0));
    _customTbcEnd = static_cast<uint8>(sConfigMgr->GetOption<uint32>(CoAContentScalingConfigKeys::ProgressionTbcEnd, 0));

    std::string const defaultModeStr = sConfigMgr->GetOption<std::string>(CoAContentScalingConfigKeys::LfgDefaultMode, "BotFill");
    _defaultLfgCompositionMode = CoAContentScalingConfig::ParseLfgCompositionMode(defaultModeStr);

    uint32 const rawChallenge = sConfigMgr->GetOption<uint32>(CoAContentScalingConfigKeys::LfgDefaultChallengeSize, 0);
    if (rawChallenge > 40)
    {
        LOG_WARN("module.coa_content_scaling",
                 "CoAContentScaling: Invalid LFG.DefaultChallengeSize {} (must be 0..40). Falling back to 0 (Adaptive).", rawChallenge);
        _defaultLfgChallengeSize = 0;
    }
    else
    {
        _defaultLfgChallengeSize = rawChallenge;
    }

    std::string const soloMode = sConfigMgr->GetOption<std::string>(CoAContentScalingConfigKeys::SoloAssistMode, "0");
    sSoloAssistPolicy->SetMode(CoAContentScalingConfig::ParseSoloAssistMode(soloMode));
}

void CoAContentScaling::LoadReloadableConfig()
{
    LoadHealthMultipliers();
    _debug = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::Debug, false);
    _groupScalingEnabled = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::GroupScalingEnable, true);
    _lfgAllowPartialGroups = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::LfgAllowPartialGroups, true);
    _worldLeechEnabled = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::WorldLeechEnable, false);
    float const leechPercent = sConfigMgr->GetOption<float>(CoAContentScalingConfigKeys::WorldLeechPercent, 5.0f);
    _worldLeechPercent = std::isfinite(leechPercent) ? std::clamp(leechPercent, 0.0f, 100.0f) : 5.0f;
    float const configuredDamage = sConfigMgr->GetOption<float>(CoAContentScalingConfigKeys::DamageMultiplier, 1.0f);
    _damageMultiplier = std::isfinite(configuredDamage) ? std::clamp(configuredDamage, 0.25f, 2.0f) : 1.0f;
    _lockOnEncounterStart = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::GroupScalingLockOnEncounterStart, true);
    _allowSoloRaids = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::GroupScalingAllowSoloRaids, true);
    _adaptiveMechanicsEnabled = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::AdaptiveMechanicsEnable, true);
    _removeClassRestrictions = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::RemoveItemClassRestrictions, false);
    _scaleLootCount = sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::RewardsScaleLootCount, true);

    std::string const defaultModeStr = sConfigMgr->GetOption<std::string>(CoAContentScalingConfigKeys::LfgDefaultMode, "BotFill");
    _defaultLfgCompositionMode = CoAContentScalingConfig::ParseLfgCompositionMode(defaultModeStr);

    uint32 const rawChallenge = sConfigMgr->GetOption<uint32>(CoAContentScalingConfigKeys::LfgDefaultChallengeSize, 0);
    if (rawChallenge > 40)
    {
        LOG_WARN("module.coa_content_scaling",
                 "CoAContentScaling: Invalid LFG.DefaultChallengeSize {} (must be 0..40). Falling back to 0 (Adaptive).", rawChallenge);
        _defaultLfgChallengeSize = 0;
    }
    else
    {
        _defaultLfgChallengeSize = rawChallenge;
    }

    std::string const soloMode = sConfigMgr->GetOption<std::string>(CoAContentScalingConfigKeys::SoloAssistMode, "0");
    sSoloAssistPolicy->SetMode(CoAContentScalingConfig::ParseSoloAssistMode(soloMode));

    sInstanceScalingMgr->RefreshUnlockedContexts();

    LOG_INFO("module.coa_content_scaling", "CoAContentScaling: Reloaded runtime settings (GroupScaling, AdaptiveMechanics, LFG defaults, SoloAssist, Debug)");
}

void CoAContentScaling::FinalizeAndInitialize()
{
    if (sContentPackRegistry->IsFinalized())
        return;

    // 1. Finalize content pack registrations
    sContentPackRegistry->Finalize();

    if (!_enabled)
    {
        UnregisterLocalLevelScalingHooks();
        return;
    }

    // 2. Compute immutable progression layout
    InitializeLayout();

    if (!_enabled)
    {
        UnregisterLocalLevelScalingHooks();
        return;
    }

    // 3. Load calibrated boss flex profiles
    sInstanceScalingMgr->LoadCalibratedBossFlex();

    // 5. Register production hooks
    RegisterLocalLevelScalingHooks();

    LOG_INFO("server.loading", "CoAContentScaling: Finalized lifecycle and built immutable ProgressionLayout (Cap {})",
             _layout.maxLevel);
}

void CoAContentScaling::RegisterLocalLevelScalingHooks()
{
    bool const enabled = _enabled;
    LocalLevelScaling::FlightUnlockLevel.store(
        enabled ? (_layout.tbcEnabled ? _layout.GetEraRange(ContentEra::TBC).minLevel : 255) : 60, std::memory_order_relaxed);
    LocalLevelScaling::ContentScalingActive.store(enabled, std::memory_order_relaxed);

    if (enabled)
    {
        LocalLevelScaling::QuestBaseLevelOwner.store([](Quest const* quest) -> int32
        {
            return sCoAContentScaling->GetEffectiveQuestLevel(quest);
        }, std::memory_order_relaxed);

        LocalLevelScaling::QuestMinLevelOwner.store([](Quest const* quest) -> uint32
        {
            return sCoAContentScaling->GetEffectiveQuestMinLevel(quest);
        }, std::memory_order_relaxed);

        LocalLevelScaling::CreatureBaseLevelOwner.store([](CreatureTemplate const* cinfo, Creature const* creature) -> uint8
        {
            return sCoAContentScaling->GetEffectiveCreatureLevel(cinfo, creature, cinfo ? cinfo->maxlevel : 1);
        }, std::memory_order_relaxed);

        LocalLevelScaling::CreatureReferenceLevelOwner.store([](Creature const* creature, uint8 authoredLevel) -> uint8
        {
            return sCoAContentScaling->GetEffectiveCreatureLevel(
                creature ? creature->GetCreatureTemplate() : nullptr, creature, authoredLevel);
        }, std::memory_order_relaxed);

        LocalLevelScaling::QuestMoneyMaxLevelOwner.store([](Quest const* quest, uint32 defaultMoney) -> uint32
        {
            if (!quest || !sCoAContentScaling->IsEnabled())
                return defaultMoney;

            auto const& layout = sCoAContentScaling->GetLayout();
            ContentEra const era = sContentPackRegistry->ResolveEraForQuest(
                quest->GetQuestId(), quest->GetZoneOrSort(), 0, static_cast<uint8>(quest->GetQuestLevel()));
            int32 const effLvl = sCoAContentScaling->GetEffectiveQuestLevel(quest);
            uint32 const effXP = sProgressionRewardResolver->ResolveQuestXP(
                quest->XPValue(layout.maxLevel, false), quest->GetQuestLevel(), effLvl, layout, era);
            int32 const money = sProgressionRewardResolver->ResolveMoneyAtCap(effXP, 1.0f);
            return static_cast<uint32>(money);
        }, std::memory_order_relaxed);

        LocalLevelScaling::KillContentLevelOwner.store([](Player const* player, Unit const* victim, uint8 defaultContent) -> uint8
        {
            if (!player || !sCoAContentScaling->IsEnabled())
                return defaultContent;

            auto const& layout = sCoAContentScaling->GetLayout();
            // In cap80 identity with all eras active, preserve stock content level 1:1
            if (layout.IsStockIdentity())
                return defaultContent;

            // In compressed mode, determine content band from effective player level to avoid 580 base XP skew
            uint8 const pLvl = player->GetLevel();
            if (pLvl >= 71)
                return 2; // CONTENT_71_80
            if (pLvl >= 61)
                return 1; // CONTENT_61_70
            return 0;     // CONTENT_1_60
        }, std::memory_order_relaxed);

        LocalLevelScaling::QuestRewardRateOwner.store([](Player const* player, Quest const* quest, float defaultRate) -> float
        {
            if (!player || !quest || !sCoAContentScaling->IsEnabled())
                return defaultRate;

            if (quest->IsDFQuest())
                return sWorld->getRate(RATE_XP_QUEST_DF);

            ContentEra const era = sContentPackRegistry->ResolveEraForQuest(
                quest->GetQuestId(), quest->GetZoneOrSort(), 0, static_cast<uint8>(quest->GetQuestLevel()));

            switch (era)
            {
                case ContentEra::WotLK:
                    return sWorld->getRate(RATE_XP_QUEST_WOTLK);
                case ContentEra::TBC:
                    return sWorld->getRate(RATE_XP_QUEST_TBC);
                case ContentEra::Classic:
                default:
                    return sWorld->getRate(RATE_XP_QUEST);
            }
        }, std::memory_order_relaxed);
    }
    else
    {
        UnregisterLocalLevelScalingHooks();
    }
}

void CoAContentScaling::UnregisterLocalLevelScalingHooks()
{
    LocalLevelScaling::ContentScalingActive.store(false, std::memory_order_relaxed);
    LocalLevelScaling::QuestBaseLevelOwner.store(nullptr, std::memory_order_relaxed);
    LocalLevelScaling::QuestMinLevelOwner.store(nullptr, std::memory_order_relaxed);
    LocalLevelScaling::CreatureBaseLevelOwner.store(nullptr, std::memory_order_relaxed);
    LocalLevelScaling::CreatureReferenceLevelOwner.store(nullptr, std::memory_order_relaxed);
    LocalLevelScaling::QuestMoneyMaxLevelOwner.store(nullptr, std::memory_order_relaxed);
    LocalLevelScaling::KillContentLevelOwner.store(nullptr, std::memory_order_relaxed);
    LocalLevelScaling::QuestRewardRateOwner.store(nullptr, std::memory_order_relaxed);
}

void CoAContentScaling::InitializeLayout()
{
    uint8 const maxPlayerLevel = static_cast<uint8>(sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL));
    bool const tbcActive = _tbcEnabled && sContentPackRegistry->HasPack(ContentEra::TBC);
    bool const wotlkActive = _wotlkEnabled && sContentPackRegistry->HasPack(ContentEra::WotLK);

    if (_progressionMode == "Parallel")
    {
        _layout = ProgressionLayout::Create(
            maxPlayerLevel, tbcActive, wotlkActive, 0, 0, ProgressionMode::Parallel);
    }
    else if (_progressionMode == "Global")
    {
        _layout = ProgressionLayout::Create(
            maxPlayerLevel, tbcActive, wotlkActive, 0, 0, ProgressionMode::Global);
    }
    else if (_progressionMode == "Custom")
    {
        _layout = ProgressionLayout::Create(
            maxPlayerLevel, tbcActive, wotlkActive, _customClassicEnd, _customTbcEnd, ProgressionMode::Custom);
    }
    else
    {
        _layout = ProgressionLayout::Create(maxPlayerLevel, tbcActive, wotlkActive);
    }

    std::string validationError;
    if (!_layout.Validate(validationError))
    {
        LOG_FATAL("server.loading", "CoAContentScaling: Progression layout invalid: {}", validationError);
        _enabled = false;
        return;
    }

    LOG_INFO("server.loading", "UniversalContentScaling: Active layout [Classic {}-{} | TBC: {} | WotLK: {}] Cap: {}",
             _layout.classic.minLevel, _layout.classic.maxLevel,
             _layout.tbc ? std::to_string(_layout.tbc->minLevel) + "-" + std::to_string(_layout.tbc->maxLevel) : "None",
             _layout.wotlk ? std::to_string(_layout.wotlk->minLevel) + "-" + std::to_string(_layout.wotlk->maxLevel) : "None",
             _layout.maxLevel);
}

uint8 CoAContentScaling::GetEffectiveCreatureLevel(CreatureTemplate const* cinfo, Creature const* creature, uint8 authoredLevel) const
{
    if (!_enabled || !cinfo)
        return authoredLevel;

    Map const* map = creature ? creature->GetMap() : nullptr;
    uint32 const mapId = map ? map->GetId() : 0;
    uint32 const areaId = creature ? creature->GetAreaId() : 0;

    if (map && KeepsAuthoredCreatureLevel(sContentPackRegistry->ResolveEraForMap(mapId),
                                          map->IsDungeon() && !map->IsRaid(), map->GetSpawnMode()))
        return authoredLevel;

    ContentEra const era = sContentPackRegistry->ResolveEraForCreature(
        cinfo->Entry, mapId, areaId, cinfo->expansion, authoredLevel);

    uint8 const mappedLevel = _layout.MapAuthoredToEffective(era, authoredLevel);
    uint8 const authoredCap = era == ContentEra::Classic ? 60 : era == ContentEra::TBC ? 70 : 80;
    uint8 const excess = authoredLevel > authoredCap ? authoredLevel - authoredCap : 0;
    return static_cast<uint8>(std::min<unsigned>(255, unsigned(mappedLevel) + excess));
}

int32 CoAContentScaling::GetEffectiveQuestLevel(Quest const* quest) const
{
    if (!_enabled || !quest)
        return quest ? quest->GetQuestLevel() : 0;

    int32 const authoredLevel = quest->GetQuestLevel();
    if (authoredLevel <= 0)
        return authoredLevel;

    ContentEra const era = sContentPackRegistry->ResolveEraForQuest(
        quest->GetQuestId(), quest->GetZoneOrSort(), 0, static_cast<uint8>(authoredLevel));

    if (!_layout.IsEraEnabled(era))
        return 255; // Lock out quest from disabled expansion

    return static_cast<int32>(_layout.MapAuthoredToEffective(era, static_cast<uint8>(authoredLevel)));
}

uint32 CoAContentScaling::GetEffectiveQuestMinLevel(Quest const* quest) const
{
    if (!_enabled || !quest)
        return quest ? quest->GetMinLevel() : 0;

    uint32 const authoredMin = quest->GetMinLevel();
    if (authoredMin <= 1)
        return authoredMin;

    ContentEra const era = sContentPackRegistry->ResolveEraForQuest(
        quest->GetQuestId(), quest->GetZoneOrSort(), 0, static_cast<uint8>(authoredMin));

    if (!_layout.IsEraEnabled(era))
        return 255; // Lock out quest from disabled expansion

    return static_cast<uint32>(_layout.MapAuthoredToEffective(era, static_cast<uint8>(authoredMin)));
}

void RescaleLootDamageRequirement(Creature* creature, uint32 previousMaxHealth)
{
    if (!creature || !previousMaxHealth || creature->GetMaxHealth() >= previousMaxHealth)
        return;
    uint32 const previousRequirement = creature->GetPlayerDamageReq();
    uint32 const requirement = static_cast<uint32>(
        uint64(previousRequirement) * creature->GetMaxHealth() / previousMaxHealth);
    creature->LowerPlayerDamageReq(previousRequirement - requirement, false);
}

bool CoAContentScaling::IsCombatScalable(Creature const* creature)
{
    return creature && !creature->IsPet() && !creature->IsTotem() && !creature->IsCritter() &&
        !creature->IsTrigger() && !creature->IsControlledByPlayer();
}

bool CoAContentScaling::OwnsCombatScaling(Creature const* creature) const
{
    if (!_enabled || !IsCombatScalable(creature))
        return false;

    Map const* map = creature->GetMap();
    return map && (map->IsDungeon() || map->IsRaid());
}

bool CoAContentScaling::BuildsHealthBudget(Creature const* creature) const
{
    return _enabled && IsCombatScalable(creature);
}

void CoAContentScaling::ApplyCombatBudget(CreatureTemplate const* cinfo, Creature* creature,
                                          float groupHealthScale, float groupDamageScale,
                                          float effectivePlayers, EncounterHealthTransferPolicy hpPolicy)
{
    if (!_enabled || !cinfo || !creature)
        return;

    if (!IsCombatScalable(creature))
        return;

    Map* map = creature->GetMap();
    CreatureScaleContext ctx = sCombatBudgetProfile->BuildContext(cinfo, creature, creature->GetLevel());
    ctx.groupHealthScale = groupHealthScale;
    ctx.groupDamageScale = groupDamageScale;

    uint32 calibratedHp = 0;
    if (_groupScalingEnabled && map && map->IsRaid() &&
        sInstanceScalingMgr->HasCalibratedBossHp(cinfo->Entry, map->GetSpawnMode()))
    {
        calibratedHp = sInstanceScalingMgr->GetCalibratedBossHp(
            cinfo->Entry, map->GetSpawnMode(), effectivePlayers);
    }

    CalculatedCombatBudget budget = sCombatBudgetProfile->CalculateBudget(cinfo, ctx);
    if (calibratedHp > 0)
        budget.health = calibratedHp;

    if (_debug)
    {
        LOG_INFO("module.coa_content_scaling",
                 "CoAContentScaling hp: entry={} map={} level={}->{} role={} tier={} modHealth={:.2f} authoredHp={:.0f} "
                 "tierMult={:.2f} groupScale={:.3f} difficultyMult={:.2f} coreAndRateMult={:.2f}{} finalHp={}",
                 cinfo->Entry, map ? map->GetId() : 0, uint32(ctx.authoredLevel), uint32(ctx.effectiveLevel),
                 ctx.boss ? "boss" : "trash", ContentTierToString(ctx.tier).data(), cinfo->ModHealth, budget.authoredHealth,
                 budget.tierHealthMultiplier, ctx.groupHealthScale, budget.difficultyHealthMultiplier,
                 budget.externalHealthMultiplier, calibratedHp > 0 ? " calibratedRaidHp=1" : "", budget.health);
    }

    uint32 const oldMaxHp = creature->GetMaxHealth();
    uint32 const oldCurHp = creature->GetHealth();

    creature->SetCreateHealth(budget.health);
    creature->SetStatFlatModifier(UNIT_MOD_HEALTH, BASE_VALUE, float(budget.health));
    creature->UpdateMaxHealth();

    uint32 const newMaxHp = creature->GetMaxHealth();
    uint32 newCurHp = newMaxHp;
    if (hpPolicy == EncounterHealthTransferPolicy::FULL_ON_PULL)
    {
        if (oldMaxHp == newMaxHp && creature->IsInCombat() && !creature->IsInEvadeMode() && oldCurHp > 0 && oldCurHp < oldMaxHp)
            newCurHp = oldCurHp;
        else
            newCurHp = newMaxHp;
    }
    else if (hpPolicy == EncounterHealthTransferPolicy::PRESERVE_PERCENT)
    {
        if (oldMaxHp == 0 || oldCurHp >= oldMaxHp)
            newCurHp = newMaxHp;
        else
            newCurHp = std::max<uint32>(1, static_cast<uint32>(std::round(double(oldCurHp) * double(newMaxHp) / double(oldMaxHp))));
    }
    else if (hpPolicy == EncounterHealthTransferPolicy::PRESERVE_ABSOLUTE)
    {
        newCurHp = std::min<uint32>(oldCurHp, newMaxHp);
        if (newCurHp == 0 && oldCurHp > 0)
            newCurHp = 1;
    }

    creature->SetHealth(newCurHp);
    if (creature->IsInEvadeMode() || (!creature->IsInCombat() && (oldMaxHp == 0 || oldCurHp >= oldMaxHp)))
        creature->ResetPlayerDamageReq();
    else
        RescaleLootDamageRequirement(creature, oldMaxHp);

    if (budget.mana > 0)
    {
        uint32 const oldMaxMana = creature->GetMaxPower(POWER_MANA);
        uint32 const oldCurMana = creature->GetPower(POWER_MANA);

        creature->SetCreateMana(budget.mana);
        creature->SetStatFlatModifier(UNIT_MOD_MANA, BASE_VALUE, float(budget.mana));
        creature->UpdateMaxPower(POWER_MANA);

        uint32 const newMaxMana = creature->GetMaxPower(POWER_MANA);
        if (creature->IsInEvadeMode() || !creature->IsInCombat() || oldMaxMana == 0 || oldCurMana >= oldMaxMana)
            creature->SetPower(POWER_MANA, newMaxMana);
        else
            creature->SetPower(POWER_MANA, static_cast<uint32>(std::round(double(oldCurMana) * double(newMaxMana) / double(oldMaxMana))));
    }

    creature->SetStatFlatModifier(UNIT_MOD_ARMOR, BASE_VALUE, budget.armor);
    creature->UpdateArmor();

    creature->SetStatFlatModifier(UNIT_MOD_ATTACK_POWER, BASE_VALUE, float(budget.attackPower));
    creature->UpdateAttackPowerAndDamage();

    creature->SetBaseWeaponDamage(BASE_ATTACK, MINDAMAGE, budget.minDamage);
    creature->SetBaseWeaponDamage(BASE_ATTACK, MAXDAMAGE, budget.maxDamage);
    creature->SetBaseWeaponDamage(OFF_ATTACK, MINDAMAGE, budget.minDamage);
    creature->SetBaseWeaponDamage(OFF_ATTACK, MAXDAMAGE, budget.maxDamage);
    creature->SetBaseWeaponDamage(RANGED_ATTACK, MINDAMAGE, budget.minDamage);
    creature->SetBaseWeaponDamage(RANGED_ATTACK, MAXDAMAGE, budget.maxDamage);

    creature->UpdateDamagePhysical(BASE_ATTACK);
    creature->UpdateDamagePhysical(OFF_ATTACK);
    creature->UpdateDamagePhysical(RANGED_ATTACK);
}

void CoAContentScaling::ApplyCreatureScaling(CreatureTemplate const* cinfo, Creature* creature)
{
    if (!_enabled || !cinfo || !creature)
        return;

    float groupHealthScale = 1.0f;
    float groupDamageScale = 1.0f;
    float effectivePlayers = 1.0f;

    Map* map = creature->GetMap();
    if (_groupScalingEnabled && map && map->IsDungeon())
    {
        InstanceScaleContext const instCtx = sInstanceScalingMgr->GetOrCreateContext(map);
        groupHealthScale = instCtx.healthScale;
        groupDamageScale = instCtx.damageScale;
        effectivePlayers = instCtx.effectivePlayers;
    }

    EncounterHealthTransferPolicy const hpPolicy =
        creature->IsInEvadeMode()
            ? EncounterHealthTransferPolicy::FULL_ON_PULL
            : EncounterHealthTransferPolicy::PRESERVE_PERCENT;

    ApplyCombatBudget(cinfo, creature, groupHealthScale, groupDamageScale, effectivePlayers, hpPolicy);
}

void CoAContentScaling::RecalculateEncounterCombatStats(Creature* boss, EncounterScaleSnapshot const& snapshot,
                                                        EncounterHealthTransferPolicy hpPolicy)
{
    if (!_enabled || !boss)
        return;

    CreatureTemplate const* cinfo = boss->GetCreatureTemplate();
    if (!cinfo)
        return;

    Map* map = boss->GetMap();
    if (!map || !map->IsDungeon())
        return;

    float const groupHealthScale = _groupScalingEnabled ? snapshot.healthScale : 1.0f;
    float const groupDamageScale = _groupScalingEnabled ? snapshot.damageScale : 1.0f;
    float const effectivePlayers = _groupScalingEnabled ? snapshot.effectivePlayers : 1.0f;

    ApplyCombatBudget(cinfo, boss, groupHealthScale, groupDamageScale, effectivePlayers, hpPolicy);
}

void CoAContentScaling::RefreshDungeonCreatures(Map* map)
{
    if (!_enabled || !map || !map->IsDungeon())
        return;

    InstanceScaleContext const instCtx = sInstanceScalingMgr->GetOrCreateContext(map);
    if (instCtx.encounterLocked)
        return;

    float const groupHealthScale = _groupScalingEnabled ? instCtx.healthScale : 1.0f;
    float const groupDamageScale = _groupScalingEnabled ? instCtx.damageScale : 1.0f;
    float const effectivePlayers = _groupScalingEnabled ? instCtx.effectivePlayers : 1.0f;

    auto& creatures = map->GetObjectsStore().GetElements()._elements._element;
    for (auto const& [guid, creature] : creatures)
    {
        if (!creature || !creature->IsInWorld() || !creature->IsAlive() || creature->IsInCombat())
            continue;

        EncounterHealthTransferPolicy const hpPolicy =
            creature->IsInEvadeMode()
                ? EncounterHealthTransferPolicy::FULL_ON_PULL
                : EncounterHealthTransferPolicy::PRESERVE_PERCENT;

        ApplyCombatBudget(creature->GetCreatureTemplate(), creature,
                          groupHealthScale, groupDamageScale, effectivePlayers, hpPolicy);
    }
}

bool CoAContentScaling::CanPlayerEnterMap(Player const* player, uint32 mapId, uint8 difficulty) const
{
    if (!_enabled || !player || player->IsGameMaster())
        return true;

    // Battlegrounds and Arenas manage their own team matching, brackets and instance rules.
    MapEntry const* mapEntry = sMapStore.LookupEntry(mapId);
    if (mapEntry && (mapEntry->IsBattleground() || mapEntry->IsBattleArena()))
        return true;

    // Scripted private instances (e.g. Manastorm) use dedicated dynamic scaling and must not be level/era gated.
    if (player->GetScriptedPrivateInstanceId() != 0 && player->GetScriptedPrivateMapId() == mapId)
        return true;

    // Corpse / ghost re-entry safety: dead players retrieving corpse in their instance must NEVER be locked out
    if (!player->IsAlive() && player->HasCorpse())
    {
        uint32 corpseMap = player->GetCorpseLocation().GetMapId();
        do
        {
            if (corpseMap == mapId)
                return true;

            InstanceTemplate const* corpseInstance = sObjectMgr->GetInstanceTemplate(corpseMap);
            corpseMap = corpseInstance ? corpseInstance->Parent : 0;
        } while (corpseMap);
    }

    ContentEra const era = sContentPackRegistry->ResolveEraForMap(mapId);
    if (!_layout.IsEraEnabled(era))
        return false;

    // Check difficulty-specific instance access profile and tier unlock level
    auto const* accessProf = FindGeneratedAccessProfile(mapId, difficulty);
    if (!accessProf && difficulty != 0)
        accessProf = FindGeneratedAccessProfile(mapId, 0);

    auto const* instProf = FindGeneratedInstanceProfile(mapId, difficulty);
    if (!instProf && difficulty != 0)
        instProf = FindGeneratedInstanceProfile(mapId, 0);

    if (accessProf || instProf)
    {
        uint8 const authoredMin = accessProf ? accessProf->authoredMin : 0;
        ContentTier const tier = instProf ? instProf->tier : ContentTier::DUNGEON_NORMAL;

        uint8 const effectiveMin = sProgressionRewardResolver->ResolveDungeonEntryMin(
            era, tier, authoredMin, _layout);

        if (effectiveMin > 0 && player->GetLevel() < effectiveMin)
            return false;
    }

    return true;
}

uint8 CoAContentScaling::ResolveLfgRewardLevel(Player const* /*player*/, uint32 dungeonId, uint8 playerLevel) const
{
    if (!_enabled)
        return playerLevel;

    // Look up census profile for dungeon to determine target era
    auto const* lfgProf = FindGeneratedLfgProfile(dungeonId);
    ContentEra era = ContentEra::Classic;
    if (lfgProf)
    {
        era = lfgProf->era;
    }
    else
    {
        // Fallback: check map era if dungeon not directly profiled
        if (lfg::LFGDungeonData const* dungeon = sLFGMgr->GetLFGDungeon(dungeonId))
            era = sContentPackRegistry->ResolveEraForMap(dungeon->map);
    }

    return sProgressionRewardResolver->ResolveLfgRewardLevel(era, playerLevel, _layout);
}

void CoAContentScaling::SetPlayerLfgMode(ObjectGuid guid, lfg::LfgCompositionMode mode)
{
    {
        std::lock_guard<std::mutex> lock(_lfgSettingsLock);
        _playerLfgSettings[guid].compositionMode = mode;
    }
    if (Player* player = ObjectAccessor::FindPlayer(guid))
    {
        SavePlayerLfgSettings(player);

        if (Map* map = player->FindMap(); map && map->IsDungeon())
        {
            Group const* group = player->GetGroup();
            if (!group || group->GetLeaderGUID() == guid)
            {
                sInstanceScalingMgr->SetCompositionMode(map->GetId(), map->GetInstanceId(), mode);
                RefreshDungeonCreatures(map);
            }
        }
    }
}

lfg::LfgCompositionMode CoAContentScaling::GetPlayerLfgMode(ObjectGuid guid) const
{
    std::lock_guard<std::mutex> lock(_lfgSettingsLock);
    auto it = _playerLfgSettings.find(guid);
    return (it != _playerLfgSettings.end()) ? it->second.compositionMode : _defaultLfgCompositionMode;
}

bool CoAContentScaling::SetPlayerLfgChallenge(ObjectGuid guid, uint32 challengeSize)
{
    if (challengeSize > 40)
        return false;

    {
        std::lock_guard<std::mutex> lock(_lfgSettingsLock);
        _playerLfgSettings[guid].challengeSize = challengeSize;
    }
    if (Player* player = ObjectAccessor::FindPlayer(guid))
    {
        SavePlayerLfgSettings(player);

        if (Map* map = player->FindMap(); map && map->IsDungeon())
        {
            Group const* group = player->GetGroup();
            if (!group || group->GetLeaderGUID() == guid)
            {
                sInstanceScalingMgr->SetChallengeSize(map->GetId(), map->GetInstanceId(), challengeSize);
                RefreshDungeonCreatures(map);
            }
        }
    }

    return true;
}

uint32 CoAContentScaling::GetPlayerLfgChallenge(ObjectGuid guid) const
{
    std::lock_guard<std::mutex> lock(_lfgSettingsLock);
    auto it = _playerLfgSettings.find(guid);
    return (it != _playerLfgSettings.end()) ? it->second.challengeSize : _defaultLfgChallengeSize;
}

void CoAContentScaling::LoadPlayerLfgSettings(Player* player)
{
    if (!player)
        return;

    ObjectGuid const guid = player->GetGUID();
    QueryResult result = CharacterDatabase.Query(
        "SELECT composition_mode, challenge_size FROM character_coa_lfg_settings WHERE guid = {}",
        guid.GetCounter());

    std::lock_guard<std::mutex> lock(_lfgSettingsLock);
    if (result)
    {
        Field* fields = result->Fetch();
        uint8 const modeVal = fields[0].Get<uint8>();
        uint32 const challenge = fields[1].Get<uint32>();

        PlayerLfgSettings settings;
        if (modeVal <= static_cast<uint8>(lfg::LfgCompositionMode::CURRENT_PARTY))
            settings.compositionMode = static_cast<lfg::LfgCompositionMode>(modeVal);
        else
            settings.compositionMode = _defaultLfgCompositionMode;

        if (challenge <= 40)
            settings.challengeSize = challenge;
        else
            settings.challengeSize = _defaultLfgChallengeSize;

        _playerLfgSettings[guid] = settings;
    }
    else
    {
        PlayerLfgSettings settings;
        settings.compositionMode = _defaultLfgCompositionMode;
        settings.challengeSize = _defaultLfgChallengeSize;
        _playerLfgSettings[guid] = settings;
    }
}

void CoAContentScaling::SavePlayerLfgSettings(Player* player)
{
    if (!player)
        return;

    ObjectGuid const guid = player->GetGUID();
    PlayerLfgSettings settings;
    {
        std::lock_guard<std::mutex> lock(_lfgSettingsLock);
        auto it = _playerLfgSettings.find(guid);
        if (it != _playerLfgSettings.end())
            settings = it->second;
        else
        {
            settings.compositionMode = _defaultLfgCompositionMode;
            settings.challengeSize = _defaultLfgChallengeSize;
        }
    }

    CharacterDatabase.Execute(
        "REPLACE INTO character_coa_lfg_settings (guid, composition_mode, challenge_size) VALUES ({}, {}, {})",
        guid.GetCounter(), static_cast<uint8>(settings.compositionMode), settings.challengeSize);
}

void CoAContentScaling::OnPlayerLogout(Player* player)
{
    if (!player)
        return;

    SavePlayerLfgSettings(player);

    ObjectGuid const guid = player->GetGUID();
    {
        std::lock_guard<std::mutex> lock(_lfgSettingsLock);
        _playerLfgSettings.erase(guid);
    }
    {
        std::lock_guard<std::mutex> pLock(_pendingPolicyLock);
        auto pIt = _pendingPlayerPolicies.find(guid);
        if (pIt != _pendingPlayerPolicies.end())
        {
            uint64 const gen = pIt->second.generation;
            ObjectGuid const grpGuid = pIt->second.groupGuid;

            // Purge player alias
            _pendingPlayerPolicies.erase(pIt);

            // If player was in a group associated with this pending policy, check if group policy should also be cleaned
            // (e.g. If player is group leader or no remaining members in pending map)
            if (grpGuid)
            {
                Group* grp = player->GetGroup();
                if (!grp || grp->GetLeaderGUID() == guid || grp->GetMembersCount() <= 1)
                {
                    auto gIt = _pendingInstancePolicies.find(grpGuid);
                    if (gIt != _pendingInstancePolicies.end() && gIt->second.generation == gen)
                    {
                        _pendingInstancePolicies.erase(gIt);
                    }
                }
            }
        }
    }
}

void CoAContentScaling::OnResolveLfgQueuePolicy(ObjectGuid const& guid, lfg::LfgQueuePolicy& policy)
{
    if (!_enabled)
        return;

    Group* grp = nullptr;
    Player* player = nullptr;
    ObjectGuid settingsGuid = guid;

    if (guid.IsGroup())
    {
        grp = sGroupMgr->GetGroupByGUID(guid.GetCounter());
        if (grp)
        {
            settingsGuid = grp->GetLeaderGUID();
            player = ObjectAccessor::FindPlayer(settingsGuid);
        }
    }
    else
    {
        player = ObjectAccessor::FindPlayer(guid);
        if (player)
            grp = player->GetGroup();
    }

    PlayerLfgSettings settings;
    {
        std::lock_guard<std::mutex> lock(_lfgSettingsLock);
        auto it = _playerLfgSettings.find(settingsGuid);
        if (it != _playerLfgSettings.end())
            settings = it->second;
        else
        {
            settings.compositionMode = _defaultLfgCompositionMode;
            settings.challengeSize = _defaultLfgChallengeSize;
        }
    }

    // Scaling permits immediate entry with the current party, independently of bot availability.
    if (_groupScalingEnabled && _lfgAllowPartialGroups && settings.compositionMode == lfg::LfgCompositionMode::MATCHMAKING)
        settings.compositionMode = lfg::LfgCompositionMode::CURRENT_PARTY;

    // Only BotFill depends on a provider. Without scaling, retain standard matchmaking.
    if (settings.compositionMode == lfg::LfgCompositionMode::BOT_FILL && !sScriptMgr->HasLfgAutoFillProvider())
    {
        LOG_WARN("module.coa_content_scaling",
                 "CoAContentScaling: Player {} has no bot fill provider available. Falling back to the scaling-aware queue policy.",
                 guid.ToString());
        settings.compositionMode = _groupScalingEnabled ? lfg::LfgCompositionMode::CURRENT_PARTY : lfg::LfgCompositionMode::MATCHMAKING;
    }

    policy.compositionMode = settings.compositionMode;
    policy.challengeSize = settings.challengeSize;

    switch (settings.compositionMode)
    {
        case lfg::LfgCompositionMode::MATCHMAKING:
            policy.bypassMatchmaking = false;
            policy.requireStandardRoles = true;
            policy.minPlayers = 5;
            policy.targetPlayers = 5;
            break;

        case lfg::LfgCompositionMode::BOT_FILL:
            policy.bypassMatchmaking = false;
            policy.requireStandardRoles = true;
            policy.minPlayers = 5;
            policy.targetPlayers = 5;
            break;

        case lfg::LfgCompositionMode::CURRENT_PARTY:
        {
            policy.bypassMatchmaking = true;
            policy.requireStandardRoles = false;
            uint8 const currentPartySize = grp ? grp->GetMembersCount() : 1;
            policy.minPlayers = currentPartySize;
            policy.targetPlayers = currentPartySize;
            break;
        }
    }
}

void CoAContentScaling::OnLfgProposalMadeGroup(lfg::LfgProposal const& proposal, Group* group)
{
    if (!_enabled || !group)
        return;

    lfg::LFGDungeonData const* dungeon = sLFGMgr->GetLFGDungeon(proposal.dungeonId);
    if (!dungeon)
        return;

    std::lock_guard<std::mutex> lock(_pendingPolicyLock);
    ++_pendingPolicyGeneration;

    PendingInstanceScalePolicy pendingPolicy;
    pendingPolicy.mapId = dungeon->map;
    pendingPolicy.groupGuid = group->GetGUID();
    pendingPolicy.challengeSize = proposal.policy.challengeSize;
    pendingPolicy.compositionMode = proposal.policy.compositionMode;
    pendingPolicy.generation = _pendingPolicyGeneration;
    pendingPolicy.createdAt = GameTime::GetGameTime().count();

    _pendingInstancePolicies[group->GetGUID()] = pendingPolicy;

    for (auto const& pair : proposal.players)
    {
        _pendingPlayerPolicies[pair.first] = pendingPolicy;
    }
}

std::optional<PendingInstanceScalePolicy> CoAContentScaling::ConsumePendingInstancePolicy(
    uint32 mapId, ObjectGuid groupGuid, ObjectGuid playerGuid)
{
    std::lock_guard<std::mutex> lock(_pendingPolicyLock);
    PurgeExpiredPendingPolicies();

    PendingInstanceScalePolicy policy;
    bool found = false;

    // Check group pending policy first
    if (groupGuid)
    {
        auto it = _pendingInstancePolicies.find(groupGuid);
        if (it != _pendingInstancePolicies.end() && it->second.mapId == mapId)
        {
            policy = it->second;
            found = true;
        }
    }

    // Check player pending policy fallback
    if (!found && playerGuid)
    {
        auto it = _pendingPlayerPolicies.find(playerGuid);
        if (it != _pendingPlayerPolicies.end() && it->second.mapId == mapId)
        {
            policy = it->second;
            found = true;
        }
    }

    if (!found)
        return std::nullopt;

    // Atomically erase matching group entry and all player aliases that share this generation
    uint64 const targetGeneration = policy.generation;

    if (policy.groupGuid)
    {
        auto gIt = _pendingInstancePolicies.find(policy.groupGuid);
        if (gIt != _pendingInstancePolicies.end() && gIt->second.generation == targetGeneration)
        {
            _pendingInstancePolicies.erase(gIt);
        }
    }

    for (auto it = _pendingPlayerPolicies.begin(); it != _pendingPlayerPolicies.end();)
    {
        if (it->second.generation == targetGeneration)
        {
            it = _pendingPlayerPolicies.erase(it);
        }
        else
        {
            ++it;
        }
    }

    return policy;
}

void CoAContentScaling::PurgeExpiredPendingPolicies()
{
    // 5 minutes (300 seconds) TTL
    constexpr uint32 PENDING_POLICY_TTL_SEC = 300;
    uint32 const now = GameTime::GetGameTime().count();

    for (auto it = _pendingInstancePolicies.begin(); it != _pendingInstancePolicies.end();)
    {
        if (now > it->second.createdAt && (now - it->second.createdAt) > PENDING_POLICY_TTL_SEC)
            it = _pendingInstancePolicies.erase(it);
        else
            ++it;
    }

    for (auto it = _pendingPlayerPolicies.begin(); it != _pendingPlayerPolicies.end();)
    {
        if (now > it->second.createdAt && (now - it->second.createdAt) > PENDING_POLICY_TTL_SEC)
            it = _pendingPlayerPolicies.erase(it);
        else
            ++it;
    }
}

size_t CoAContentScaling::GetPendingGroupPoliciesCount() const
{
    std::lock_guard<std::mutex> lock(_pendingPolicyLock);
    return _pendingInstancePolicies.size();
}

size_t CoAContentScaling::GetPendingPlayerPoliciesCount() const
{
    std::lock_guard<std::mutex> lock(_pendingPolicyLock);
    return _pendingPlayerPolicies.size();
}

std::vector<PendingInstanceScalePolicy> CoAContentScaling::GetAllPendingPolicies() const
{
    std::lock_guard<std::mutex> lock(_pendingPolicyLock);
    std::vector<PendingInstanceScalePolicy> result;
    result.reserve(_pendingInstancePolicies.size());
    for (auto const& pair : _pendingInstancePolicies)
    {
        result.push_back(pair.second);
    }
    return result;
}

void CoAContentScaling::OnInstanceMapCreated(InstanceMap* instanceMap, Player* player)
{
    if (!_enabled || !instanceMap)
        return;

    uint32 const mapId = instanceMap->GetId();
    uint32 const instanceId = instanceMap->GetInstanceId();

    ObjectGuid groupGuid;
    ObjectGuid playerGuid;

    if (player)
    {
        playerGuid = player->GetGUID();
        if (Group* group = player->GetGroup())
            groupGuid = group->GetGUID();
    }

    std::optional<PendingInstanceScalePolicy> policyOpt = ConsumePendingInstancePolicy(mapId, groupGuid, playerGuid);
    if (policyOpt)
    {
        sInstanceScalingMgr->SetCompositionMode(mapId, instanceId, policyOpt->compositionMode);

        if (policyOpt->challengeSize > 0)
        {
            sInstanceScalingMgr->SetChallengeSize(mapId, instanceId, policyOpt->challengeSize);
            LOG_INFO("module.coa_content_scaling",
                     "CoAContentScaling: Applied pending LFG challenge size {} to instance (mapId: {}, instanceId: {})",
                     policyOpt->challengeSize, mapId, instanceId);
        }
    }
    else if (player)
    {
        ObjectGuid settingsGuid = playerGuid;
        if (Group* group = player->GetGroup())
            settingsGuid = group->GetLeaderGUID();

        sInstanceScalingMgr->SetCompositionMode(mapId, instanceId, GetPlayerLfgMode(settingsGuid));

        uint32 const challengeSize = GetPlayerLfgChallenge(settingsGuid);
        if (challengeSize > 0)
            sInstanceScalingMgr->SetChallengeSize(mapId, instanceId, challengeSize);
    }
}

// =============================================================================
// Script Hooks Integration
// =============================================================================

namespace
{
    class coa_content_scaling_world : public WorldScript
    {
    public:
        coa_content_scaling_world() : WorldScript("coa_content_scaling_world") { }

        void OnAfterConfigLoad(bool reload) override
        {
            if (reload && sContentPackRegistry->IsFinalized())
            {
                LOG_WARN("module.coa_content_scaling",
                         "UniversalContentScaling: Progression layout, expansion packs and MaxPlayerLevel cannot be changed at runtime! Server restart required.");
                sCoAContentScaling->LoadReloadableConfig();
                return;
            }

            sCoAContentScaling->LoadConfig();
        }

        void OnLoadCustomDatabaseTable() override
        {
            sCoAContentScaling->FinalizeAndInitialize();
        }

        void OnStartup() override
        {
            if (sCoAContentScaling->IsEnabled() &&
                sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::ScaleItems, true))
                sItemBudgetScaler->ScaleAllItems(sCoAContentScaling->GetLayout());
            auto const& layout = sCoAContentScaling->GetLayout();
            if (!sCoAContentScaling->IsEnabled() || layout.IsStockIdentity())
                return;
            for (auto const& profile : sGeneratedLfgProfiles)
            {
                auto* dungeon = const_cast<lfg::LFGDungeonData*>(sLFGMgr->GetLFGDungeon(profile.dungeonId));
                if (!dungeon)
                    continue;
                auto const* access = FindGeneratedAccessProfile(profile.mapId, profile.difficulty);
                dungeon->minlevel = sProgressionRewardResolver->ResolveDungeonEntryMin(
                    profile.era, profile.tier, access ? access->authoredMin : profile.authoredMin, layout);
                dungeon->maxlevel = sProgressionRewardResolver->ResolveEffectiveAccessMax(
                    profile.era, profile.authoredMax, layout);
            }
            if (!sConfigMgr->GetOption<bool>(CoAContentScalingConfigKeys::ScaleItems, true))
                return;
            for (auto const& profile : sGeneratedAccessProfiles)
            {
                auto* access = const_cast<DungeonProgressionRequirements*>(
                    sObjectMgr->GetAccessRequirement(profile.mapId, Difficulty(profile.difficulty)));
                if (!access || !access->reqItemLevel)
                    continue;
                auto const* instance = FindGeneratedInstanceProfile(profile.mapId, profile.difficulty);
                ItemScalingContext context;
                context.era = profile.era;
                context.tier = instance ? instance->tier : ContentTier::WORLD;
                ItemTemplate item{};
                item.ItemLevel = access->reqItemLevel;
                access->reqItemLevel = sItemBudgetScaler->CalculateItemBudget(&item, layout, context).effectiveItemLevel;
            }
        }
    };

    class coa_content_scaling_global : public GlobalScript
    {
    public:
        coa_content_scaling_global() : GlobalScript("coa_content_scaling_global") { }

        void OnResolveLfgQueuePolicy(ObjectGuid const& guid, lfg::LfgQueuePolicy& policy) override
        {
            sCoAContentScaling->OnResolveLfgQueuePolicy(guid, policy);
        }

        void OnInitializeLockedDungeons(Player* player, uint8& /*level*/, uint32& lockData, lfg::LFGDungeonData const* dungeon) override
        {
            if (!sCoAContentScaling->IsEnabled() || !player || !dungeon)
                return;

            auto const* lfgProf = FindGeneratedLfgProfile(dungeon->id);
            if (!lfgProf)
                return;

            // Check if era is disabled
            if ((lfgProf->era == ContentEra::TBC && !sCoAContentScaling->IsTbcEnabled()) ||
                (lfgProf->era == ContentEra::WotLK && !sCoAContentScaling->IsWotlkEnabled()))
            {
                lockData = lfg::LFG_LOCKSTATUS_INSUFFICIENT_EXPANSION;
                return;
            }

            // Compute effective min and max levels
            auto const& layout = sCoAContentScaling->GetLayout();
            ContentTier const tier = lfgProf->tier;
            auto const* access = FindGeneratedAccessProfile(lfgProf->mapId, lfgProf->difficulty);
            uint8 const effMin = sProgressionRewardResolver->ResolveDungeonEntryMin(
                lfgProf->era, tier, access && !layout.IsStockIdentity() ? access->authoredMin : lfgProf->authoredMin, layout);
            uint8 effMax = sProgressionRewardResolver->ResolveEffectiveAccessMax(
                lfgProf->era, lfgProf->authoredMax, layout);

            if (effMax > 0 && effMax < effMin)
                effMax = std::max(effMin, layout.maxLevel);

            uint8 const playerLevel = player->GetLevel();

            if (playerLevel < effMin)
            {
                lockData = lfg::LFG_LOCKSTATUS_TOO_LOW_LEVEL;
            }
            else if (playerLevel > effMax)
            {
                lockData = lfg::LFG_LOCKSTATUS_TOO_HIGH_LEVEL;
            }
            else
            {
                // If level requirement is satisfied under effective progression, clear level locks
                if (lockData == lfg::LFG_LOCKSTATUS_TOO_LOW_LEVEL || lockData == lfg::LFG_LOCKSTATUS_TOO_HIGH_LEVEL)
                    lockData = 0;
            }
        }

        void OnLfgProposalMadeGroup(lfg::LfgProposal const& proposal, Group* group) override
        {
            sCoAContentScaling->OnLfgProposalMadeGroup(proposal, group);
        }

        void OnInstanceMapCreated(InstanceMap* instanceMap, Player* player) override
        {
            if (sCoAContentScaling->IsEnabled())
            {
                sCoAContentScaling->OnInstanceMapCreated(instanceMap, player);
            }
        }

        void OnBeforeSetBossState(uint32 id, EncounterState newState, EncounterState /*oldState*/, Map* instance) override
        {
            if (!sCoAContentScaling->IsEnabled() || !instance || !instance->IsDungeon())
                return;

            if (newState == IN_PROGRESS)
            {
                if (!sCoAContentScaling->IsGroupScalingEnabled() && !sCoAContentScaling->IsAdaptiveMechanicsEnabled())
                    return;

                sInstanceScalingMgr->BeginEncounter(
                    instance,
                    EncounterLifecycleSource::INSTANCE_SCRIPT,
                    EncounterKey{EncounterKeyType::INSTANCE_ENCOUNTER, id},
                    nullptr);
            }
            else if (newState == DONE)
            {
                sInstanceScalingMgr->EndEncounter(
                    instance,
                    EncounterLifecycleSource::INSTANCE_SCRIPT,
                    EncounterKey{EncounterKeyType::INSTANCE_ENCOUNTER, id},
                    EncounterLockState::COMPLETED);
            }
            else if (newState == FAIL || newState == NOT_STARTED)
            {
                sInstanceScalingMgr->EndEncounter(
                    instance,
                    EncounterLifecycleSource::INSTANCE_SCRIPT,
                    EncounterKey{EncounterKeyType::INSTANCE_ENCOUNTER, id},
                    EncounterLockState::RESETTING);
            }
        }
    };

    class coa_content_scaling_creature : public AllCreatureScript
    {
    public:
        coa_content_scaling_creature() : AllCreatureScript("coa_content_scaling_creature") { }

        void OnBeforeCreatureSelectLevel(CreatureTemplate const* cinfo, Creature* creature, uint8& level) override
        {
            if (!sCoAContentScaling->IsEnabled())
                return;

            level = sCoAContentScaling->GetEffectiveCreatureLevel(cinfo, creature, level);
        }

        void OnCreatureSelectLevel(CreatureTemplate const* cinfo, Creature* creature) override
        {
            if (!sCoAContentScaling->IsEnabled())
                return;

            sCoAContentScaling->ApplyCreatureScaling(cinfo, creature);
        }
    };

    class coa_content_scaling_unit : public UnitScript
    {
    public:
        coa_content_scaling_unit() : UnitScript("coa_content_scaling_unit") { }

        void OnDamage(Unit* attacker, Unit* victim, uint32& damage) override
        {
            if (!sCoAContentScaling->IsEnabled() || !sCoAContentScaling->IsWorldLeechEnabled() || !damage ||
                !attacker || !attacker->IsPlayer() || !attacker->IsAlive() || !victim || attacker == victim ||
                !victim->IsAlive() || !victim->IsCreature() || victim->IsControlledByPlayer() ||
                victim->ToCreature()->IsEvadingAttacks() || victim->IsInFlight() ||
                !attacker->GetMap() || attacker->GetMap() != victim->GetMap() || !attacker->GetMap()->IsWorldMap())
                return;

            // Damage is already mitigated here. Overkill cannot generate extra healing.
            uint32 const effectiveDamage = std::min(damage, victim->GetHealth());
            uint32 const missingHealth = attacker->GetMaxHealth() - attacker->GetHealth();
            uint32 const healing = static_cast<uint32>(std::min<double>(missingHealth,
                effectiveDamage * static_cast<double>(sCoAContentScaling->GetWorldLeechPercent()) / 100.0));
            if (healing)
                Unit::DealHeal(attacker, attacker, std::min<uint32>(healing, 0x7fffffff));
        }

        void ModifyMeleeDamage(Unit* target, Unit* attacker, uint32& damage) override
        {
            if (!sCoAContentScaling->IsEnabled() || !sCoAContentScaling->IsGroupScalingEnabled() || damage == 0)
                return;

            if (!attacker || !attacker->IsCreature() || !attacker->GetMap() || !attacker->GetMap()->IsDungeon())
                return;

            InstanceScaleContext const ctx = sInstanceScalingMgr->GetOrCreateContext(attacker->GetMap());
            bool const isSolo = (ctx.effectivePlayers <= 1.0f);
            float const soloMitigation = sSoloAssistPolicy->GetDamageMitigationMultiplier(isSolo, true);

            float const difficulty = target && target->IsControlledByPlayer() && !attacker->IsControlledByPlayer()
                ? sCoAContentScaling->GetDamageMultiplier() : 1.0f;
            damage = static_cast<uint32>(std::ceil(float(damage) * ctx.damageScale * soloMitigation * difficulty));
        }

        void ModifySpellDamageTaken(Unit* target, Unit* attacker, int32& damage, SpellInfo const* spellInfo) override
        {
            if (!sCoAContentScaling->IsEnabled() || !sCoAContentScaling->IsGroupScalingEnabled() || damage <= 0)
                return;

            if (!attacker || !attacker->IsCreature() || !attacker->GetMap() || !attacker->GetMap()->IsDungeon())
                return;

            // Instakill and extreme script damage mechanic protection
            if (damage >= 10000000)
                return;

            if (spellInfo)
            {
                if (spellInfo->HasAttribute(SPELL_ATTR0_CU_AURA_CC))
                    return;

                for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
                {
                    if (spellInfo->Effects[i].Effect == SPELL_EFFECT_INSTAKILL)
                        return;
                    if (spellInfo->Effects[i].ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE_PERCENT)
                        return;
                }
            }

            InstanceScaleContext const ctx = sInstanceScalingMgr->GetOrCreateContext(attacker->GetMap());
            bool const isSolo = (ctx.effectivePlayers <= 1.0f);
            float const soloMitigation = sSoloAssistPolicy->GetDamageMitigationMultiplier(isSolo, true);

            float const difficulty = target && target->IsControlledByPlayer() && !attacker->IsControlledByPlayer()
                ? sCoAContentScaling->GetDamageMultiplier() : 1.0f;
            damage = static_cast<int32>(std::ceil(float(damage) * ctx.damageScale * soloMitigation * difficulty));
        }

        void ModifyPeriodicDamageAurasTick(Unit* target, Unit* attacker, uint32& damage, SpellInfo const* spellInfo) override
        {
            if (!sCoAContentScaling->IsEnabled() || !sCoAContentScaling->IsGroupScalingEnabled() || damage == 0)
                return;

            if (!attacker || !attacker->IsCreature() || !attacker->GetMap() || !attacker->GetMap()->IsDungeon())
                return;

            InstanceScaleContext const ctx = sInstanceScalingMgr->GetOrCreateContext(attacker->GetMap());
            float difficulty = target && target->IsControlledByPlayer() && !attacker->IsControlledByPlayer()
                ? sCoAContentScaling->GetDamageMultiplier() : 1.0f;
            // Preserve scripted lethal and percentage-health mechanics, as in the direct spell hook.
            if (damage >= 10000000)
                difficulty = 1.0f;
            if (spellInfo)
                for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
                    if (spellInfo->Effects[i].Effect == SPELL_EFFECT_INSTAKILL ||
                        spellInfo->Effects[i].ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE_PERCENT)
                        difficulty = 1.0f;
            damage = static_cast<uint32>(std::ceil(float(damage) * ctx.damageScale * difficulty));
        }

        void ModifyHealReceived(Unit* target, Unit* healer, uint32& heal, SpellInfo const* /*spellInfo*/) override
        {
            if (!sCoAContentScaling->IsEnabled() || !sCoAContentScaling->IsGroupScalingEnabled() || heal == 0)
                return;

            if (!target || !target->IsCreature() || !target->GetMap() || !target->GetMap()->IsDungeon())
                return;

            InstanceScaleContext const ctx = sInstanceScalingMgr->GetOrCreateContext(target->GetMap());
            heal = static_cast<uint32>(std::ceil(float(heal) * ctx.healingScale));
        }

        void OnAfterAuraEffectCalculateAmount(AuraEffect const* effect, Unit* caster, int32& amount) override
        {
            if (!sCoAContentScaling->IsEnabled() || !sCoAContentScaling->IsGroupScalingEnabled() || amount <= 0)
                return;

            if (!caster || !caster->IsCreature() || !caster->GetMap() || !caster->GetMap()->IsDungeon())
                return;

            if (effect && (effect->GetAuraType() == SPELL_AURA_SCHOOL_ABSORB ||
                           effect->GetAuraType() == SPELL_AURA_MANA_SHIELD))
            {
                InstanceScaleContext const ctx = sInstanceScalingMgr->GetOrCreateContext(caster->GetMap());
                amount = static_cast<int32>(std::ceil(float(amount) * ctx.absorbScale));
            }
        }

        void OnUnitEnterCombat(Unit* unit, Unit* /*victim*/) override
        {
            if (!sCoAContentScaling->IsEnabled() || !unit)
                return;

            if (!sCoAContentScaling->IsGroupScalingEnabled() && !sCoAContentScaling->IsAdaptiveMechanicsEnabled())
                return;

            Creature* creature = unit->ToCreature();
            if (!creature || !creature->GetMap() || !creature->GetMap()->IsDungeon())
                return;

            CreatureTemplate const* cinfo = creature->GetCreatureTemplate();
            // Authoritative encounter start: only bosses lock the encounter snapshot! Trash never locks.
            if (CombatBudgetProfile::IsBossTemplate(cinfo))
            {
                sInstanceScalingMgr->BeginEncounter(
                    creature->GetMap(),
                    EncounterLifecycleSource::CREATURE_FALLBACK,
                    EncounterKey{EncounterKeyType::CREATURE_ENTRY, creature->GetEntry()},
                    creature);
            }
        }

        void OnUnitExitCombat(Unit* unit) override
        {
            if (!sCoAContentScaling->IsEnabled() || !unit)
                return;

            Creature* creature = unit->ToCreature();
            if (!creature || !creature->GetMap() || !creature->GetMap()->IsDungeon())
                return;

            CreatureTemplate const* cinfo = creature->GetCreatureTemplate();
            if (CombatBudgetProfile::IsBossTemplate(cinfo))
            {
                sInstanceScalingMgr->EndEncounter(
                    creature->GetMap(),
                    EncounterLifecycleSource::CREATURE_FALLBACK,
                    EncounterKey{EncounterKeyType::CREATURE_ENTRY, creature->GetEntry()},
                    EncounterLockState::RESETTING,
                    creature->GetGUID());
            }
        }

        void OnUnitDeath(Unit* unit, Unit* /*killer*/) override
        {
            if (!sCoAContentScaling->IsEnabled() || !unit)
                return;

            Creature* creature = unit->ToCreature();
            if (!creature || !creature->GetMap() || !creature->GetMap()->IsDungeon())
                return;

            CreatureTemplate const* cinfo = creature->GetCreatureTemplate();
            if (CombatBudgetProfile::IsBossTemplate(cinfo))
            {
                sInstanceScalingMgr->EndEncounter(
                    creature->GetMap(),
                    EncounterLifecycleSource::CREATURE_FALLBACK,
                    EncounterKey{EncounterKeyType::CREATURE_ENTRY, creature->GetEntry()},
                    EncounterLockState::COMPLETED,
                    creature->GetGUID());
            }
        }
    };

    class coa_content_scaling_player : public PlayerScript
    {
    public:
        coa_content_scaling_player() : PlayerScript("coa_content_scaling_player") { }

        bool OnPlayerCanUseChat(Player* player, uint32 type, uint32 language,
                                std::string& message, Player* receiver) override
        {
            if (type == CHAT_MSG_WHISPER && language == LANG_ADDON && player == receiver &&
                (message == "COASCALE\tMODE:BOTS" || message == "COASCALE\tMODE:SOLO"))
            {
                bool const bots = message == "COASCALE\tMODE:BOTS" && sScriptMgr->HasLfgAutoFillProvider();
                sCoAContentScaling->SetPlayerLfgMode(player->GetGUID(),
                    bots ? lfg::LfgCompositionMode::BOT_FILL : lfg::LfgCompositionMode::CURRENT_PARTY);
                return false;
            }
            if (type != CHAT_MSG_WHISPER || language != LANG_ADDON || player != receiver ||
                message != "COASCALE\tREQUEST")
                return true;
            uint32 const now = getMSTime();
            auto const found = _profileRequests.find(player->GetGUID());
            if (found != _profileRequests.end() && getMSTimeDiff(found->second, now) < 5000)
                return false;
            _profileRequests[player->GetGUID()] = now;
            auto send = [player](std::string const& body)
            {
                WorldPacket packet;
                ChatHandler::BuildChatPacket(packet, CHAT_MSG_WHISPER, LANG_ADDON,
                    player->GetGUID(), player->GetGUID(), "COASCALE\t" + body,
                    0, player->GetName(), player->GetName(), 0, false);
                player->SendDirectMessage(&packet);
            };
            auto const& layout = sCoAContentScaling->GetLayout();
            if (!sCoAContentScaling->IsEnabled() || layout.IsStockIdentity())
            {
                send("OFF");
                return false;
            }
            send("BEGIN:" + std::to_string(layout.maxLevel));
            for (auto const& profile : sGeneratedLfgProfiles)
            {
                auto const* dungeon = sLFGMgr->GetLFGDungeon(profile.dungeonId);
                if (!dungeon)
                    continue;
                ContentTier const tier = profile.tier;
                auto const* access = FindGeneratedAccessProfile(profile.mapId, profile.difficulty);
                uint8 const min = sProgressionRewardResolver->ResolveDungeonEntryMin(
                    profile.era, tier, access ? access->authoredMin : profile.authoredMin, layout);
                uint8 const max = sProgressionRewardResolver->ResolveEffectiveAccessMax(
                    profile.era, profile.authoredMax, layout);
                send("D:" + std::to_string(profile.dungeonId) + ":" + std::to_string(min) + ":" +
                    std::to_string(max) + ":" + std::to_string(dungeon->type));
            }
            send("END");
            return false;
        }

        bool OnPlayerCanEnterMap(Player* player, MapEntry const* entry, InstanceTemplate const* /*instance*/,
                                 MapDifficulty const* /*mapDiff*/, bool /*loginCheck*/) override
        {
            if (!sCoAContentScaling->IsEnabled() || !player || !entry)
                return true;

            Difficulty const diff = player->GetDifficulty(entry->IsRaid());
            return sCoAContentScaling->CanPlayerEnterMap(player, entry->MapID, static_cast<uint8>(diff));
        }

        bool OnPlayerCanTakeQuest(Player const* /*player*/, Quest const* quest) override
        {
            if (!sCoAContentScaling->IsEnabled() || !quest)
                return true;

            ContentEra const era = sContentPackRegistry->ResolveEraForQuest(
                quest->GetQuestId(), quest->GetZoneOrSort(), 0, static_cast<uint8>(quest->GetQuestLevel()));

            if (!sCoAContentScaling->GetLayout().IsEraEnabled(era))
                return false;

            return true;
        }

        void OnPlayerQuestComputeXP(Player* /*player*/, Quest const* quest, uint32& xpValue) override
        {
            if (!sCoAContentScaling->IsEnabled() || !quest || xpValue == 0)
                return;

            ContentEra const era = sContentPackRegistry->ResolveEraForQuest(
                quest->GetQuestId(), quest->GetZoneOrSort(), 0, static_cast<uint8>(quest->GetQuestLevel()));
            auto const& layout = sCoAContentScaling->GetLayout();

            int32 const effectiveLevel = sCoAContentScaling->GetEffectiveQuestLevel(quest);
            xpValue = sProgressionRewardResolver->ResolveQuestXP(
                xpValue, quest->GetQuestLevel(), effectiveLevel, layout, era);
        }

        void OnPlayerGetQuestRate(Player* /*player*/, float& /*result*/) override
        {
            // Note: expansion rate resolution is preserved by authored quest era
        }

        void OnResolveDungeonAccessLevels(Player const* player, uint32 mapId, Difficulty difficulty, uint8& minLevel, uint8& maxLevel) override
        {
            if (!sCoAContentScaling->IsEnabled() || !player)
                return;

            // Corpse / ghost re-entry safety: dead players retrieving corpse in their instance must NEVER be locked out
            if (!player->IsAlive() && player->HasCorpse())
            {
                uint32 corpseMap = player->GetCorpseLocation().GetMapId();
                do
                {
                    if (corpseMap == mapId)
                    {
                        minLevel = 0;
                        maxLevel = 0;
                        return;
                    }

                    InstanceTemplate const* corpseInstance = sObjectMgr->GetInstanceTemplate(corpseMap);
                    corpseMap = corpseInstance ? corpseInstance->Parent : 0;
                } while (corpseMap);
            }

            uint8 const diff = static_cast<uint8>(difficulty);
            if (sCoAContentScaling->GetLayout().IsStockIdentity())
                return;
            auto const* accessProf = FindGeneratedAccessProfile(mapId, diff);
            if (!accessProf && diff != 0)
                accessProf = FindGeneratedAccessProfile(mapId, 0);

            if (!accessProf)
                return;

            // Check if era is disabled
            if ((accessProf->era == ContentEra::TBC && !sCoAContentScaling->IsTbcEnabled()) ||
                (accessProf->era == ContentEra::WotLK && !sCoAContentScaling->IsWotlkEnabled()))
            {
                minLevel = 255; // Lock out
                maxLevel = 255;
                return;
            }

            auto const& layout = sCoAContentScaling->GetLayout();
            auto const* instProf = FindGeneratedInstanceProfile(mapId, diff);
            if (!instProf && diff != 0)
                instProf = FindGeneratedInstanceProfile(mapId, 0);

            ContentTier const tier = instProf ? instProf->tier : ContentTier::DUNGEON_NORMAL;

            minLevel = sProgressionRewardResolver->ResolveDungeonEntryMin(
                accessProf->era, tier, accessProf->authoredMin, layout);

            if (maxLevel > 0)
            {
                maxLevel = sProgressionRewardResolver->ResolveEffectiveAccessMax(
                    accessProf->era, accessProf->authoredMax, layout);

                if (maxLevel < minLevel)
                    maxLevel = std::max(minLevel, layout.maxLevel);
            }
        }

        void OnResolveLfgRewardLevel(Player const* player, uint32 dungeonId, uint8& level) override
        {
            if (!sCoAContentScaling->IsEnabled() || !player)
                return;

            level = sCoAContentScaling->ResolveLfgRewardLevel(player, dungeonId, level);
        }

        void OnPlayerLogin(Player* player) override
        {
            if (!sCoAContentScaling->IsEnabled())
                return;
            sCoAContentScaling->LoadPlayerLfgSettings(player);
        }

        void OnPlayerLogout(Player* player) override
        {
            _profileRequests.erase(player->GetGUID());
            if (!sCoAContentScaling->IsEnabled())
                return;
            sCoAContentScaling->OnPlayerLogout(player);
        }
    private:
        std::unordered_map<ObjectGuid, uint32> _profileRequests;
    };

    class coa_content_scaling_map : public AllMapScript
    {
    public:
        coa_content_scaling_map() : AllMapScript("coa_content_scaling_map") { }

        void OnPlayerEnterAll(Map* map, Player* /*player*/) override
        {
            if (!sCoAContentScaling->IsEnabled() || !map || !map->IsDungeon())
                return;

            if (sCoAContentScaling->IsGroupScalingEnabled())
                sCoAContentScaling->RefreshDungeonCreatures(map);
        }

        void OnPlayerLeaveAll(Map* map, Player* /*player*/) override
        {
            if (!sCoAContentScaling->IsEnabled() || !map || !map->IsDungeon())
                return;

            sInstanceScalingMgr->ResetEncounterLockIfMapEmpty(map);
            if (sCoAContentScaling->IsGroupScalingEnabled())
                sCoAContentScaling->RefreshDungeonCreatures(map);
        }

        void OnDestroyMap(Map* map) override
        {
            sInstanceScalingMgr->RemoveMapContext(map->GetId(), map->GetInstanceId());
        }

        void OnResolveEncounterMechanic(Map* map, uint32 encounterId, uint32 mechanicId, uint8 mechanicType, uint32 authoredValue, uint32& resolvedValue) override
        {
            if (!sCoAContentScaling->IsEnabled() || !sCoAContentScaling->IsAdaptiveMechanicsEnabled() || !map)
                return;

            EncounterContext ctx = sInstanceScalingMgr->BuildEncounterContext(map, encounterId);
            resolvedValue = sAdaptiveEncounterMgr->ResolveMechanic(
                map->GetId(), encounterId, mechanicId, static_cast<EncounterMechanicType>(mechanicType), authoredValue, ctx);
        }
    };
}

void RegisterCuratedEncounterAdapters();

void AddCoAContentScalingScripts()
{
    RegisterCuratedEncounterAdapters();
    // One explicit authority decision for dungeon and raid combat scaling (see CoAContentScaling::OwnsCombatScaling).
    CreatureScaling::SetCombatAuthority([](Creature const* creature) { return sCoAContentScaling->OwnsCombatScaling(creature); });
    CreatureScaling::SetHealthBudgetAuthority([](Creature const* creature) { return sCoAContentScaling->BuildsHealthBudget(creature); });
    new coa_content_scaling_world();
    new coa_content_scaling_global();
    new coa_content_scaling_creature();
    new coa_content_scaling_unit();
    new coa_content_scaling_player();
    new coa_content_scaling_map();
    AddCoAContentScalingCommands();
}
