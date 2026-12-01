#include "StarRoot.hpp"
#include "StarIterator.hpp"
#include "StarJsonExtra.hpp"
#include "StarFile.hpp"
#include "StarEncode.hpp"
#include "StarConfiguration.hpp"
#include "StarAssets.hpp"
#include "StarItemDatabase.hpp"
#include "StarMaterialDatabase.hpp"
#include "StarTerrainDatabase.hpp"
#include "StarBiomeDatabase.hpp"
#include "StarLiquidsDatabase.hpp"
#include "StarStatusEffectDatabase.hpp"
#include "StarDamageDatabase.hpp"
#include "StarParticleDatabase.hpp"
#include "StarProjectile.hpp"
#include "StarMonster.hpp"
#include "StarNpc.hpp"
#include "StarObject.hpp"
#include "StarPlant.hpp"
#include "StarPlantDrop.hpp"
#include "StarStagehandDatabase.hpp"
#include "StarVehicleDatabase.hpp"
#include "StarPlayer.hpp"
#include "StarItemDrop.hpp"
#include "StarEffectSourceDatabase.hpp"
#include "StarStoredFunctions.hpp"
#include "StarTreasure.hpp"
#include "StarDungeonGenerator.hpp"
#include "StarTilesetDatabase.hpp"
#include "StarStatisticsDatabase.hpp"
#include "StarEmoteProcessor.hpp"
#include "StarSpeciesDatabase.hpp"
#include "StarImageMetadataDatabase.hpp"
#include "StarLogging.hpp"
#include "StarProjectileDatabase.hpp"
#include "StarPlayerFactory.hpp"
#include "StarObjectDatabase.hpp"
#include "StarEntityFactory.hpp"
#include "StarDirectoryAssetSource.hpp"
#include "StarPackedAssetSource.hpp"
#include "StarJsonBuilder.hpp"
#include "StarJsonIntern.hpp"
#include "StarQuestTemplateDatabase.hpp"
#include "StarAiDatabase.hpp"
#include "StarTechDatabase.hpp"
#include "StarWorkerPool.hpp"
#include "StarCodexDatabase.hpp"
#include "StarBehaviorDatabase.hpp"
#include "StarTenantDatabase.hpp"
#include "StarNameGenerator.hpp"
#include "StarDanceDatabase.hpp"
#include "StarSpawnTypeDatabase.hpp"
#include "StarRadioMessageDatabase.hpp"
#include "StarCollectionDatabase.hpp"
#include "StarAllocProfile.hpp"
#if defined(STAR_USE_RPMALLOC)
#include "rpmalloc.h"
#endif
#include "StarDiagnostics.hpp"
#include "StarMemoryUsage.hpp"

#include <sstream>
#ifdef STAR_SYSTEM_SWITCH
#include <malloc.h>
#endif

namespace Star {

namespace {
  unsigned const RootMaintenanceSleep = 5000;
// Gated on the real mobile-device family, not STAR_PLATFORM_MOBILE: a desktop
// build using the oSBM launcher path (STAR_PC_MOBILE_LAUNCHER) should keep the
// desktop 4-thread asset load, not the single-threaded mobile value.
// The Switch keeps a single loader: its memory pool is tight and boot-stage
// peaks are tuned for it. Phones have the cores (and memory) for some
// parallelism; loading every database serially made a modded boot several
// times slower than the same databases on desktop.
unsigned rootLoadThreads() {
#if defined(STAR_SYSTEM_SWITCH)
  return 1;
#elif STAR_SYSTEM_FAMILY_MOBILE
  return std::clamp(Thread::numberOfProcessors() / 2, 1u, 3u);
#else
  return 4;
#endif
}

  String processMemorySummary() {
#if defined(STAR_SYSTEM_SWITCH)
    // newlib heap view: covers BOTH rpmalloc span growth (engine) and direct
    // newlib users (the mesa/nouveau GL driver). Boot-stage deltas show which
    // load phase eats the ~3GB application pool when a big mod pushes the
    // console toward OOM.
    struct mallinfo mi = mallinfo();
    return strf("newlibUsed={}MB newlibFree={}MB arena={}MB",
        (uint64_t)(unsigned)mi.uordblks >> 20, (uint64_t)(unsigned)mi.fordblks >> 20,
        (uint64_t)(unsigned)mi.arena >> 20);
#elif defined(STAR_SYSTEM_ANDROID)
    try {
      auto status = File::readFileString("/proc/self/status");
      std::istringstream stream(status.utf8());
      std::string line;
      StringList interesting;
      while (std::getline(stream, line)) {
        if (line.rfind("VmPeak:", 0) == 0 || line.rfind("VmSize:", 0) == 0 || line.rfind("VmHWM:", 0) == 0
            || line.rfind("VmRSS:", 0) == 0 || line.rfind("Threads:", 0) == 0) {
          interesting.append(String(line));
        }
      }

      if (!interesting.empty())
        return interesting.join(", ");
    } catch (...) {}
#endif

    return memoryUsageSummary();
  }

  // Fraction of the platform's memory ceiling past which the maintenance
  // thread stops waiting for TTLs and drops every asset nothing else is
  // holding. This is the difference between a reload hitch and an allocation
  // failure that takes the process down, so it fires well before the wall.
  float const LowMemoryReclaimFraction = 0.88f;

  // Past this the process is close enough to death that nothing is worth
  // protecting: purge on every sweep regardless of the interval below.
  float const CriticalMemoryFraction = 0.93f;

  // Minimum seconds between ASSET CACHE purges. Purging costs a reload of
  // everything still in use (SD-card reads on Switch), so doing it on every 5s
  // sweep trades a memory problem for a stutter problem.
  //
  // Deliberately NOT applied to the allocator-cache release: that one is cheap
  // and is the only thing that actually returns memory to the system. An
  // earlier version rate-limited both together, and on hardware that blocked
  // the second reclaim during the 25 seconds in which the process ran from 91%
  // to a fatal 95%.
  double const AssetPurgeInterval = 30.0;

  // Total handed back by the per-sweep release, for the maintenance log.
  uint64_t s_idleReleasedMB = 0;
}

Root* Root::singletonPtr() {
  return dynamic_cast<Root*>(s_singleton.load());
}

Root& Root::singleton() {
  auto ptr = singletonPtr();
  if (!ptr)
    throw RootException("Root::singleton() called with no Root instance available");
  else
    return *ptr;
}

Root::Root(Settings settings) : RootBase() {
  m_settings = std::move(settings);
  if (m_settings.runtimeConfigFile)
    m_runtimeConfigFile = toStoragePath(*m_settings.runtimeConfigFile);

  if (!File::isDirectory(m_settings.storageDirectory))
    File::makeDirectory(m_settings.storageDirectory);

  if (m_settings.logFile) {
    String logFile = File::relativeTo(m_settings.logDirectory.value(m_settings.storageDirectory), *m_settings.logFile);
    String oldLogDirectory = m_settings.logDirectory.value(File::relativeTo(m_settings.storageDirectory, "logs"));
    if (!File::isDirectory(oldLogDirectory))
      File::makeDirectory(oldLogDirectory);

    // Rotation failure must not kill startup: on an in-process relaunch a
    // stale sink (or platform rename semantics -- HOS refuses to overwrite)
    // can make the backup chain fail, and on the Switch startup worker an
    // escaping exception cannot unwind and becomes a process-fatal abort.
    try {
      File::backupFileInSequence(logFile, File::relativeTo(oldLogDirectory, *m_settings.logFile), m_settings.logFileBackups);
    } catch (std::exception const& e) {
      Logger::warn("Root: log rotation failed, continuing with existing log: {}", e.what());
    }
    m_logSink = make_shared<FileLogSink>(logFile, m_settings.logLevel, true);
    Logger::addSink(m_logSink);
  }
  Logger::stdoutSink()->setLevel(m_settings.logLevel);

  if (m_settings.quiet)
    Logger::removeStdoutSink();

  Logger::info("Root: Preparing...");

  m_stopMaintenanceThread = false;
  m_maintenanceThread = Thread::invoke("Root::maintenanceMain", [this]() {
      MutexLocker locker(m_maintenanceStopMutex);
      while (!m_stopMaintenanceThread) {
        // Every sweep below takes the lock its subsystem's readers need, so a
        // slow one stalls the render and sim threads -- exactly the shape of a
        // "the game freezes for a moment every few seconds" report. Timed so
        // that stall is attributable instead of showing up as unexplained
        // frame time.
        double maintenanceStart = Time::monotonicTime();
        double phaseStart = maintenanceStart;
        double objectMs = 0, itemMs = 0, monsterMs = 0, assetsMs = 0, tenantMs = 0, imgMetaMs = 0, configMs = 0;
        auto lapPhase = [&phaseStart](double& out) {
          double now = Time::monotonicTime();
          out = (now - phaseStart) * 1000.0;
          phaseStart = now;
        };

        m_reloadListeners.clearExpiredListeners();

        if (!m_fullyLoading.load()) {
          MutexLocker locker(m_objectDatabaseMutex);
          if (ObjectDatabasePtr objectDb = m_objectDatabase) {
            locker.unlock();
            objectDb->cleanup();
          }
        }
        lapPhase(objectMs);
        if (!m_fullyLoading.load()) {
          MutexLocker locker(m_itemDatabaseMutex);
          if (ItemDatabasePtr itemDb = m_itemDatabase) {
            locker.unlock();
            itemDb->cleanup();
          }
        }
        lapPhase(itemMs);
        if (!m_fullyLoading.load()) {
          MutexLocker locker(m_monsterDatabaseMutex);
          if (MonsterDatabasePtr monsterDb = m_monsterDatabase) {
            locker.unlock();
            monsterDb->cleanup();
          }
        }
        lapPhase(monsterMs);
        if (!m_fullyLoading.load()) {
          MutexLocker locker(m_assetsMutex);
          if (AssetsPtr assets = m_assets) {
            locker.unlock();
            assets->cleanup();

            static double s_lastAssetPurge = 0;
            double nowSeconds = Time::monotonicTime();
            auto usage = memoryUsage();
            float fraction = usage.budget != 0 ? usage.fraction() : 0.0f;

            if (fraction >= LowMemoryReclaimFraction) {
              bool critical = fraction >= CriticalMemoryFraction;
              if (critical || nowSeconds - s_lastAssetPurge >= AssetPurgeInterval) {
                s_lastAssetPurge = nowSeconds;
                assets->clearCache();
                // The Json intern table holds a reference to every distinct
                // value it has seen, so it must not be allowed to grow without
                // bound. Dropping it does not undo the deduplication -- values
                // that were merged stay merged, because they are shared.
                jsonInternClear();
                Logger::warn("Root: low memory ({}{}), purged asset cache",
                    memoryUsageSummary(), critical ? ", CRITICAL" : "");
              }
            }
          }
        }
        lapPhase(assetsMs);
        {
          MutexLocker locker(m_tenantDatabaseMutex);
          if (TenantDatabasePtr tenantDb = m_tenantDatabase) {
            locker.unlock();
            tenantDb->cleanup();
          }
        }
        lapPhase(tenantMs);
        {
          MutexLocker locker(m_imageMetadataDatabaseMutex);
          if (ImageMetadataDatabasePtr imgMetaDb = m_imageMetadataDatabase) {
            locker.unlock();
            imgMetaDb->cleanup();
          }
        }
        lapPhase(imgMetaMs);

        Random::addEntropy();

        {
          MutexLocker locker(m_configurationMutex);
          writeConfig();
        }
        lapPhase(configMs);

        // Logged unconditionally (one line per 5s sweep): a threshold only
        // ever showed the tail, which made it impossible to tell a fix that
        // lowered the whole distribution from one that got a lucky sample.
        // Crash-survivable run state, written after the sweep so it carries
        // fresh memory numbers. Inert unless a heartbeat path was configured.
        diagnosticsWriteHeartbeat();

#ifdef STAR_ALLOC_PROFILE
        // Emitted here rather than from the client render loop so it also
        // works headless -- the dedicated server loads the same databases and
        // worlds, which is the cheapest way to attribute engine memory without
        // a device in the loop.
        {
          char profileBuffer[512];
          allocProfileReport(profileBuffer, sizeof(profileBuffer));
          // The split first: it says whether the memory belongs to the engine
          // (C++) or to something underneath it (the GL driver, libnx, zlib,
          // freetype, Lua), which decides where to look next.
          Logger::info("[perf-allocsplit] cxx={}MB malloc={}MB",
              allocProfileCxxBytes() / (1024 * 1024), allocProfileMallocBytes() / (1024 * 1024));
          Logger::info("[perf-allocprof]{}", (char const*)profileBuffer);

        }
#endif

#if defined(STAR_USE_RPMALLOC) && ENABLE_STATISTICS
        {
          // Live bytes against span bytes held, per size class. Says whether the
          // memory a departed world left behind is still referenced or is
          // stranded in spans that cannot be returned.
          char occupancyBuffer[512];
          rpmalloc_occupancy_report(occupancyBuffer, sizeof(occupancyBuffer));
          Logger::info("[perf-occupancy]{}", (char const*)occupancyBuffer);
        }
#endif

        double maintenanceMs = (Time::monotonicTime() - maintenanceStart) * 1000.0;
        {
          Logger::info("[perf-maint] sweep {:.1f}ms obj={:.1f} item={:.1f} mon={:.1f} assets={:.1f} tenant={:.1f} imgmeta={:.1f} config={:.1f} ({}) jsonintern={} hit={} miss={}",
              maintenanceMs, objectMs, itemMs, monsterMs, assetsMs, tenantMs, imgMetaMs, configMs, memoryUsageSummary(),
              jsonInternSize(), jsonInternHits(), jsonInternMisses());
        Logger::info("[perf-reclaim] idleReleasedMB={}", s_idleReleasedMB);
        }

        m_maintenanceStopCondition.wait(m_maintenanceStopMutex, RootMaintenanceSleep);
      }
    });

  Logger::info("Root: Done preparing Root.");
}

Root::~Root() {
  Logger::info("Root: Shutting down Root");
  // The file sink must not outlive the Root that opened it: on an in-process
  // relaunch (mobile launcher) a leftover sink keeps the log file open and
  // duplicates output, and the next Root's log rotation then renames a file
  // this process still has open. Removed via deferred flag so the remaining
  // teardown below still logs to the file; see end of this destructor.

  {
    MutexLocker locker(m_maintenanceStopMutex);
    m_stopMaintenanceThread = true;
    m_maintenanceStopCondition.signal();
  }
  m_maintenanceThread.finish();

  m_reloadListeners.clearAllListeners();

  writeConfig();

  if (m_logSink) {
    Logger::removeSink(m_logSink);
    m_logSink.reset();
  }

  s_singleton.store(nullptr);
}

void Root::reload() {
  Logger::info("Root: Reloading from disk");

  {
    // We need to lock all the mutexes to reset everything to cause it to be
    // reloaded, but whenever we lock individual members we should always do it
    // in the same order (well, the same order*ing* not necessarily the same
    // order) to avoid deadlocks.  This means that we need to enumerate the
    // finicky, implicit dependency order that we have due to each member's
    // constructor referencing root recursively.  We could avoid doing this
    // explicitly with C++11's std::lock (if c++11 threading primitives were
    // finally reliable on all targets), or some other equivalent deadlock
    // avoidance algorithm.

    // Entity factory depends on all the entity databases and the versioning
    // database.
    MutexLocker entityFactoryLock(m_entityFactoryMutex);

    // Species database depends on the item database.
    MutexLocker speciesDatabaseLock(m_speciesDatabaseMutex);

    // Item database depends on object database and codex database
    MutexLocker itemDatabaseLock(m_itemDatabaseMutex);

    // These databases depend on various things below, but not the item database
    MutexLocker objectDatabaseLock(m_objectDatabaseMutex);
    MutexLocker playerFactoryLock(m_playerFactoryMutex);
    MutexLocker npcDatabaseLock(m_npcDatabaseMutex);
    MutexLocker stagehandDatabaseLock(m_stagehandDatabaseMutex);
    MutexLocker vehicleDatabaseLock(m_vehicleDatabaseMutex);
    MutexLocker monsterDatabaseLock(m_monsterDatabaseMutex);
    MutexLocker plantDatabaseLock(m_plantDatabaseMutex);
    MutexLocker projectileDatabaseLock(m_projectileDatabaseMutex);

    // Biome database depends on liquids, materials, and stored function
    // databases.
    MutexLocker biomeDatabaseLock(m_biomeDatabaseMutex);

    // Dungeon definitions database depends on the material and liquids database
    MutexLocker dungeonDefinitionsLock(m_dungeonDefinitionsMutex);
    MutexLocker tilesetDatabaseLock(m_tilesetDatabaseMutex);

    MutexLocker statisticsDatabaseLock(m_statisticsDatabaseMutex);

    // Liquids database depends on the materials database
    MutexLocker liquidsDatabaseLock(m_liquidsDatabaseMutex);

    // Material database depends on particle database
    MutexLocker materialDatabaseLock(m_materialDatabaseMutex);

    // Databases that depend on functions database.
    MutexLocker damageDatabaseLock(m_damageDatabaseMutex);
    MutexLocker effectSourceDatabaseLock(m_effectSourceDatabaseMutex);
    MutexLocker statusEffectDatabaseLock(m_statusEffectDatabaseMutex);
    MutexLocker treasureDatabaseLock(m_treasureDatabaseMutex);

    // Databases that don't depend on anything other than assets
    MutexLocker codexDatabaseLock(m_codexDatabaseMutex);
    MutexLocker behaviorDatabaseMutex(m_behaviorDatabaseMutex);
    MutexLocker techDatabaseLock(m_techDatabaseMutex);
    MutexLocker aiDatabaseLock(m_aiDatabaseMutex);
    MutexLocker questTemplateDatabaseLock(m_questTemplateDatabaseMutex);
    MutexLocker emoteProcessorLock(m_emoteProcessorMutex);
    MutexLocker terrainDatabaseLock(m_terrainDatabaseMutex);
    MutexLocker particleDatabaseLock(m_particleDatabaseMutex);
    MutexLocker versioningDatabaseLock(m_versioningDatabaseMutex);
    MutexLocker functionDatabaseLock(m_functionDatabaseMutex);
    MutexLocker imageMetadataDatabaseLock(m_imageMetadataDatabaseMutex);
    MutexLocker tenantDatabaseLock(m_tenantDatabaseMutex);
    MutexLocker nameGeneratorLock(m_nameGeneratorMutex);
    MutexLocker danceDatabaseLock(m_danceDatabaseMutex);
    MutexLocker spawnTypeDatabaseLock(m_spawnTypeDatabaseMutex);
    MutexLocker radioMessageDatabaseLock(m_radioMessageDatabaseMutex);
    MutexLocker collectionDatabaseLock(m_collectionDatabaseMutex);

    // Configuration and Assets are at the very bottom of the hierarchy.
    MutexLocker configurationLock(m_configurationMutex);
    MutexLocker assetsLock(m_assetsMutex);

    writeConfig();

    m_entityFactory.reset();
    m_speciesDatabase.reset();
    m_itemDatabase.reset();
    m_objectDatabase.reset();
    m_playerFactory.reset();
    m_stagehandDatabase.reset();
    m_vehicleDatabase.reset();
    m_npcDatabase.reset();
    m_monsterDatabase.reset();
    m_plantDatabase.reset();
    m_projectileDatabase.reset();
    m_biomeDatabase.reset();
    m_dungeonDefinitions.reset();
    m_tilesetDatabase.reset();
    m_statisticsDatabase.reset();
    m_liquidsDatabase.reset();
    m_materialDatabase.reset();
    m_damageDatabase.reset();
    m_effectSourceDatabase.reset();
    m_statusEffectDatabase.reset();
    m_treasureDatabase.reset();
    m_codexDatabase.reset();
    m_behaviorDatabase.reset();
    m_techDatabase.reset();
    m_aiDatabase.reset();
    m_questTemplateDatabase.reset();
    m_emoteProcessor.reset();
    m_terrainDatabase.reset();
    m_particleDatabase.reset();
    m_versioningDatabase.reset();
    m_functionDatabase.reset();
    m_imageMetadataDatabase.reset();
    m_tenantDatabase.reset();
    m_nameGenerator.reset();
    m_danceDatabase.reset();
    m_spawnTypeDatabase.reset();
    m_radioMessageDatabase.reset();
    m_collectionDatabase.reset();
    m_assets.reset();
    m_configuration.reset();
  }

  m_reloadListeners.trigger();
}

void Root::loadMods(StringList modDirectories, bool _reload) {
  // Need to clear mod directories because there was an update for UGC, which have been added already as it assumes an update isn't needed.  
  if (_reload)
    m_modDirectories.clear();

  MutexLocker locker(m_modsMutex);
  m_modDirectories = std::move(modDirectories);
  
  if (_reload)
    reload();
}

void Root::fullyLoad() {
  unsigned const RootLoadThreads = rootLoadThreads();
  Logger::info("Root: Loading everything with {} worker thread(s)", RootLoadThreads);
  Logger::info("Root: Memory before fullyLoad: {}", processMemorySummary());
  m_fullyLoading.store(true);
  auto workerPool = WorkerPool("Root::fullyLoad", RootLoadThreads);
  List<WorkerPoolHandle> loaders;

  loaders.reserve(40);

  loaders.append(workerPool.addWork(swallow(bind(&Root::assets, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::configuration, this))));
  // Longest first, so no loader thread idles at the end. Items are the
  // longest chain and wait on objects, so both start first and the object
  // scan runs beside the item scan instead of inside it.
  loaders.append(workerPool.addWork(swallow(bind(&Root::objectDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::itemDatabase, this))));
  // Large and independent.
  loaders.append(workerPool.addWork(swallow(bind(&Root::monsterDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::damageDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::dungeonDefinitions, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::projectileDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::biomeDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::plantDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::statusEffectDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::npcDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::codexDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::behaviorDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::techDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::aiDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::questTemplateDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::emoteProcessor, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::terrainDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::particleDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::versioningDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::functionDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::imageMetadataDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::tenantDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::nameGenerator, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::danceDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::spawnTypeDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::radioMessageDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::statisticsDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::speciesDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::stagehandDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::effectSourceDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::materialDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::vehicleDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::playerFactory, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::entityFactory, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::liquidsDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::tilesetDatabase, this))));
  // These wait on items (and collections on monsters). Queued earlier, they
  // held a loader thread blocked for most of a modded load.
  loaders.append(workerPool.addWork(swallow(bind(&Root::treasureDatabase, this))));
  loaders.append(workerPool.addWork(swallow(bind(&Root::collectionDatabase, this))));

  auto startSeconds = Time::monotonicTime();
  for (auto& loader : loaders)
    loader.finish();
  Logger::info("Root: Loaded everything in {} seconds", Time::monotonicTime() - startSeconds);
  Logger::info("Root: Memory after fullyLoad: {}", processMemorySummary());

  {
    MutexLocker locker(m_assetsMutex);
    if (m_assets)
      m_assets->clearCache();
  }
  jsonInternClear();
  // Unmap while maintenance still skips Assets::cleanup (m_fullyLoading).
  // Clearing the flag first let the maintenance thread walk the cache
  // while this thread unmapped those spans -- instruction abort to NULL
  // inside Assets::cleanup().
  if (uint64_t released = memoryReleaseAllocatorCaches())
    Logger::info("Root: released {}MB of allocator cache after fullyLoad", released / (1024 * 1024));
  Logger::info("Root: Memory after asset cache clear: {}", processMemorySummary());
  m_fullyLoading.store(false);
}

void Root::reclaimAfterWorldUnload() {
  {
    MutexLocker locker(m_assetsMutex);
    if (m_assets)
      m_assets->clearCache();
  }
  jsonInternClear();
  // Only this thread's empty span cache. The global cache cannot be drained
  // while world threads allocate -- that race was the data abort in
  // _rpmalloc_deallocate_huge / Assets::cleanup.
  if (uint64_t released = memoryReleaseThreadCaches())
    Logger::info("Root: released {}MB of thread allocator cache after world unload",
        released / (1024 * 1024));
}

void Root::registerReloadListener(ListenerWeakPtr reloadListener) {
  m_reloadListeners.addListener(std::move(reloadListener));
}

void Root::hotReload() {
  assets()->hotReload();
  m_reloadListeners.trigger();
}

String Root::toStoragePath(String const& path) const {
  return File::relativeTo(m_settings.storageDirectory, File::convertDirSeparators(path));
}

AssetsConstPtr Root::assets() {
  return loadMemberFunction<Assets>(m_assets, m_assetsMutex, "Assets", [this]() {
      StringList assetDirectories = m_settings.assetDirectories;
      assetDirectories.appendAll(m_modDirectories);
      StringList assetSources = scanForAssetSources(assetDirectories, m_settings.assetSources);

      auto assets = make_shared<Assets>(m_settings.assetsSettings, assetSources);
      Logger::info("Assets digest is {}", hexEncode(assets->digest()));
      return assets;
    });
}

ConfigurationPtr Root::configuration() {
  return loadMemberFunction<Configuration>(m_configuration, m_configurationMutex, "Configuration", [this]() {
      Json currentConfig;

      if (m_runtimeConfigFile) {
        if (!File::isFile(*m_runtimeConfigFile)) {
          Logger::info("Root: no runtime config file, creating new default runtime config");
          currentConfig = m_settings.defaultConfiguration;
        } else {
          try {
            Json jConfig = Json::parseJson(File::readFileString(*m_runtimeConfigFile));
            if (!jConfig.isType(Json::Type::Object))
              throw ConfigurationException("User config is not of JSON type Object");

            if (jConfig.get("configurationVersion", {}) != m_settings.defaultConfiguration.get("configurationVersion", {}))
              throw ConfigurationException("User config version does not match default config version");

            auto config = jConfig.toObject();
            for (auto& entry : *m_settings.defaultConfiguration.objectPtr()) {
              if (!config.contains(entry.first))
                config.insert(entry.first, entry.second);
            }

            currentConfig = config;
          } catch (std::exception const& e) {
            Logger::warn("Root: Failed to load user configuration file {}, resetting user config: {}", *m_runtimeConfigFile, outputException(e, false));
            currentConfig = m_settings.defaultConfiguration;
            File::rename(*m_runtimeConfigFile, *m_runtimeConfigFile + ".old");
          }
        }
      } else {
        currentConfig = m_settings.defaultConfiguration;
      }

      return make_shared<Configuration>(m_settings.defaultConfiguration, currentConfig);
    });
}

ObjectDatabaseConstPtr Root::objectDatabase() {
  return loadMember(m_objectDatabase, m_objectDatabaseMutex, "ObjectDatabase");
}

PlantDatabaseConstPtr Root::plantDatabase() {
  return loadMember(m_plantDatabase, m_plantDatabaseMutex, "PlantDatabase");
}

ProjectileDatabaseConstPtr Root::projectileDatabase() {
  return loadMember(m_projectileDatabase, m_projectileDatabaseMutex, "ProjectileDatabase");
}

MonsterDatabaseConstPtr Root::monsterDatabase() {
  return loadMember(m_monsterDatabase, m_monsterDatabaseMutex, "MonsterDatabase");
}

NpcDatabaseConstPtr Root::npcDatabase() {
  return loadMember(m_npcDatabase, m_npcDatabaseMutex, "NpcDatabase");
}

StagehandDatabaseConstPtr Root::stagehandDatabase() {
  return loadMember(m_stagehandDatabase, m_stagehandDatabaseMutex, "StagehandDatabase");
}

VehicleDatabaseConstPtr Root::vehicleDatabase() {
  return loadMember(m_vehicleDatabase, m_vehicleDatabaseMutex, "VehicleDatabase");
}

PlayerFactoryConstPtr Root::playerFactory() {
  return loadMember(m_playerFactory, m_playerFactoryMutex, "PlayerFactory");
}

EntityFactoryConstPtr Root::entityFactory() {
  return loadMember(m_entityFactory, m_entityFactoryMutex, "EntityFactory");
}

PatternedNameGeneratorConstPtr Root::nameGenerator() {
  return loadMember(m_nameGenerator, m_nameGeneratorMutex, "NameGenerator");
}

ItemDatabaseConstPtr Root::itemDatabase() {
  return loadMember(m_itemDatabase, m_itemDatabaseMutex, "ItemDatabase");
}

MaterialDatabaseConstPtr Root::materialDatabase() {
  return loadMember(m_materialDatabase, m_materialDatabaseMutex, "MaterialDatabase");
}

TerrainDatabaseConstPtr Root::terrainDatabase() {
  return loadMember(m_terrainDatabase, m_terrainDatabaseMutex, "TerrainDatabase");
}

BiomeDatabaseConstPtr Root::biomeDatabase() {
  return loadMember(m_biomeDatabase, m_biomeDatabaseMutex, "BiomeDatabase");
}

LiquidsDatabaseConstPtr Root::liquidsDatabase() {
  return loadMember(m_liquidsDatabase, m_liquidsDatabaseMutex, "LiquidsDatabase");
}

StatusEffectDatabaseConstPtr Root::statusEffectDatabase() {
  return loadMember(m_statusEffectDatabase, m_statusEffectDatabaseMutex, "StatusEffectDatabase");
}

DamageDatabaseConstPtr Root::damageDatabase() {
  return loadMember(m_damageDatabase, m_damageDatabaseMutex, "DamageDatabase");
}

ParticleDatabaseConstPtr Root::particleDatabase() {
  return loadMember(m_particleDatabase, m_particleDatabaseMutex, "ParticleDatabase");
}

EffectSourceDatabaseConstPtr Root::effectSourceDatabase() {
  return loadMember(m_effectSourceDatabase, m_effectSourceDatabaseMutex, "EffectSourceDatabase");
}

FunctionDatabaseConstPtr Root::functionDatabase() {
  return loadMember(m_functionDatabase, m_functionDatabaseMutex, "FunctionDatabase");
}

TreasureDatabaseConstPtr Root::treasureDatabase() {
  return loadMember(m_treasureDatabase, m_treasureDatabaseMutex, "TreasureDatabase");
}

DungeonDefinitionsConstPtr Root::dungeonDefinitions() {
  return loadMember(m_dungeonDefinitions, m_dungeonDefinitionsMutex, "DungeonDefinitions");
}

TilesetDatabaseConstPtr Root::tilesetDatabase() {
  return loadMember(m_tilesetDatabase, m_tilesetDatabaseMutex, "TilesetDatabase");
}

StatisticsDatabaseConstPtr Root::statisticsDatabase() {
  return loadMember(m_statisticsDatabase, m_statisticsDatabaseMutex, "StatisticsDatabase");
}

EmoteProcessorConstPtr Root::emoteProcessor() {
  return loadMember(m_emoteProcessor, m_emoteProcessorMutex, "EmoteProcessor");
}

SpeciesDatabaseConstPtr Root::speciesDatabase() {
  return loadMember(m_speciesDatabase, m_speciesDatabaseMutex, "SpeciesDatabase");
}

ImageMetadataDatabaseConstPtr Root::imageMetadataDatabase() {
  return loadMember(m_imageMetadataDatabase, m_imageMetadataDatabaseMutex, "ImageMetadataDatabase");
}

VersioningDatabaseConstPtr Root::versioningDatabase() {
  return loadMember(m_versioningDatabase, m_versioningDatabaseMutex, "VersioningDatabase");
}

QuestTemplateDatabaseConstPtr Root::questTemplateDatabase() {
  return loadMember(m_questTemplateDatabase, m_questTemplateDatabaseMutex, "QuestTemplateDatabase");
}

AiDatabaseConstPtr Root::aiDatabase() {
  return loadMember(m_aiDatabase, m_aiDatabaseMutex, "AiDatabase");
}

TechDatabaseConstPtr Root::techDatabase() {
  return loadMember(m_techDatabase, m_techDatabaseMutex, "TechDatabase");
}

CodexDatabaseConstPtr Root::codexDatabase() {
  return loadMember(m_codexDatabase, m_codexDatabaseMutex, "CodexDatabase");
}

BehaviorDatabaseConstPtr Root::behaviorDatabase() {
  return loadMember(m_behaviorDatabase, m_behaviorDatabaseMutex, "BehaviorDatabase");
}

TenantDatabaseConstPtr Root::tenantDatabase() {
  return loadMember(m_tenantDatabase, m_tenantDatabaseMutex, "TenantDatabase");
}

DanceDatabaseConstPtr Root::danceDatabase() {
  return loadMember(m_danceDatabase, m_danceDatabaseMutex, "DanceDatabase");
}

SpawnTypeDatabaseConstPtr Root::spawnTypeDatabase() {
  return loadMember(m_spawnTypeDatabase, m_spawnTypeDatabaseMutex, "SpawnTypeDatabase");
}

RadioMessageDatabaseConstPtr Root::radioMessageDatabase() {
  return loadMember(m_radioMessageDatabase, m_radioMessageDatabaseMutex, "RadioMessageDatabase");
}

CollectionDatabaseConstPtr Root::collectionDatabase() {
  return loadMember(m_collectionDatabase, m_collectionDatabaseMutex, "CollectionDatabase");
}

Root::Settings& Root::settings() {
  return m_settings;
}

StringList Root::scanForAssetSources(StringList const& directories, StringList const& manual) {
  struct AssetSource {
    String path;
    Maybe<String> name;
    Maybe<String> version;
    float priority;
    StringList requires_;
    StringList includes;
  };
  List<shared_ptr<AssetSource>> assetSources;
  StringMap<shared_ptr<AssetSource>> namedSources;

  auto processEntry = [&](String const& sourcePath, bool isDirectory) -> bool {
    AssetSourcePtr source;
    auto name = File::baseName(sourcePath);
    if (name.beginsWith(".") || name.beginsWith("_"))
      Logger::info("Root: Skipping hidden '{}' in asset directory", name);
    else if (isDirectory)
      source = make_shared<DirectoryAssetSource>(sourcePath);
    else if (sourcePath.endsWith(".pak"))
      source = make_shared<PackedAssetSource>(sourcePath);
    else
      Logger::warn("Root: Unrecognized file in asset directory '{}', skipping", name);

    if (!source)
      return false;

    auto metadata = source->metadata();

    auto assetSource = make_shared<AssetSource>();
    assetSource->path = sourcePath;
    assetSource->name = metadata.maybe("name").apply(mem_fn(&Json::toString));
    assetSource->version = metadata.maybe("version").apply(mem_fn(&Json::printString));
    assetSource->priority = metadata.value("priority", 0.0f).toFloat();
    assetSource->requires_ = jsonToStringList(metadata.value("requires", JsonArray{}));
    assetSource->includes = jsonToStringList(metadata.value("includes", JsonArray{}));

    if (assetSource->name.value() == "opensb_base" && assetSource->version.value() != OpenStarVersionString) {
      throw AssetSourceException(strf("\n\nOpenStarbound assets version mismatch!\nOpenStarbound v{}, but opensb.pak is v{}\n",
        OpenStarVersionString, assetSource->version.value()), false);
    }

    if (assetSource->name) {
      if (auto oldAssetSource = namedSources.value(*assetSource->name)) {
        if (oldAssetSource->priority <= assetSource->priority) {
          Logger::warn("Root: Overriding duplicate asset source '{}' named '{}' with higher or equal priority source '{}",
              oldAssetSource->path, *assetSource->name, assetSource->path);
          *oldAssetSource = *assetSource;
        } else {
          Logger::warn("Root: Skipping duplicate asset source '{}' named '{}', previous source '{}' has higher priority",
              assetSource->path, *assetSource->name, oldAssetSource->priority);
        }
      } else {
        namedSources[*assetSource->name] = assetSource;
        assetSources.append(std::move(assetSource));
      }
    } else {
      assetSources.append(std::move(assetSource));
    }

    return true;
  };

  // Scan for assets in each given directory, the first-level ordering of asset
  // sources comes from the scanning order here, and then alphabetically by the
  // file / directory name

  for (auto const& directory : directories) {
    if (!File::isDirectory(directory)) {
      Logger::info("Root: Skipping asset directory '{}', directory not found", directory);
      continue;
    }

    Logger::info("Root: Scanning for asset sources in directory '{}'", directory);
    for (auto& entry : File::dirList(directory, true).sorted())
      processEntry(File::relativeTo(directory, entry.first), entry.second);
  }

  // Take in any manual asset source paths

  for (auto& path : manual)
    processEntry(path, File::isDirectory(path));

  // Then, order asset sources so that lower priority assets come before higher
  // priority ones

  assetSources.sort([](auto const& a, auto const& b) {
      return 
        a->priority == b->priority ? 
          a->name.value(a->path) < b->name.value(b->path) : 
          a->priority < b->priority;
    });

  // Finally, sort asset sources so that sources that have dependencies come
  // after their dependencies.

  HashSet<shared_ptr<AssetSource>> workingSet;
  OrderedHashSet<shared_ptr<AssetSource>> dependencySortedSources;

  function<void(shared_ptr<AssetSource>)> dependencySortVisit;
  dependencySortVisit = [&](shared_ptr<AssetSource> source) {
    if (workingSet.contains(source))
      throw AssetSourceException("Asset dependencies form a cycle");

    if (dependencySortedSources.contains(source))
      return;

    workingSet.add(source);

    for (auto const& includeName : source->includes) {
      if (auto include = namedSources.ptr(includeName))
        dependencySortVisit(*include);
    }

    for (auto const& requirementName : source->requires_) {
      if (auto requirement = namedSources.ptr(requirementName))
        dependencySortVisit(*requirement);
      else
        throw AssetSourceException(strf("Asset source '{}' is missing dependency '{}'{}", source->name ? *source->name : "<unnamed>", requirementName,
          requirementName != "base" ? "" :
            "\n\nThe base Starbound asset package could not be found, please copy it from another Starbound install!\n"
            "(Locate 'packed.pak' in vanilla Starbound's assets folder, then copy it to OpenStarbound's assets folder.)\n"), false);
    }

    workingSet.remove(source);

    dependencySortedSources.add(std::move(source));
  };

  for (auto source : assetSources)
    dependencySortVisit(std::move(source));

  StringList sourcePaths;
  for (auto const& source : dependencySortedSources) {
    auto path = File::convertDirSeparators(source->path);
    if (source->name)
      Logger::info("Root: Detected asset source named '{}'{} at '{}'", *source->name, source->version ? strf(" version '{}'", *source->version) : "", path);
    else
      Logger::info("Root: Detected unnamed asset source at '{}'", path);
    sourcePaths.append(path);
  }

  return sourcePaths;
}

void Root::writeConfig() {
  if (m_configuration) {
    auto currentConfig = m_configuration->currentConfiguration();
    if (m_lastRuntimeConfig != currentConfig) {
      if (m_runtimeConfigFile) {
        Logger::info("Root: Writing runtime configuration to '{}'", *m_runtimeConfigFile);
        File::overwriteFileWithRename(m_configuration->printConfiguration(), *m_runtimeConfigFile);
      }
      m_lastRuntimeConfig = currentConfig;
    }
  }
}

template <typename T, typename... Params>
shared_ptr<T> Root::loadMember(shared_ptr<T>& ptr, Mutex& mutex, char const* name, Params&&... params) {
  return loadMemberFunction<T>(ptr, mutex, name, [&]() {
      return make_shared<T>(forward<Params>(params)...);
    });
}

template <typename T>
shared_ptr<T> Root::loadMemberFunction(shared_ptr<T>& ptr, Mutex& mutex, char const* name, function<shared_ptr<T>()> loadFunction) {
  MutexLocker locker(mutex);
  if (!ptr) {
    auto startSeconds = Time::monotonicTime();
#if STAR_SYSTEM_FAMILY_MOBILE
    Logger::info("Root: Loading {}... ({})", name, processMemorySummary());
#endif
    try {
      ptr = loadFunction();
    } catch (...) {
#if STAR_SYSTEM_FAMILY_MOBILE
      Logger::error("Root: Failed loading {} after {} seconds ({})", name, Time::monotonicTime() - startSeconds, processMemorySummary());
#endif
      throw;
    }
    Logger::info("Root: Loaded {} in {} seconds", name, Time::monotonicTime() - startSeconds);
    // Not gated to mobile: the per-database delta is how you decide which
    // databases are worth deferring, and that is measured on the desktop server.
    Logger::info("Root: Memory after {}: {}", name, processMemorySummary());
  }
  return ptr;
}

}
