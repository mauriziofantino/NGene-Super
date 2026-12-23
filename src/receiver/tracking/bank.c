/** @file bank.c @brief One receiver slot pool shared by all acquisition strategies. */
#include "receiver/tracking/bank.h"
#include "receiver/tracking/assistance.h"
#include "receiver/tracking/egnos.h"
#include "receiver/core/channel_dispatch.h"
#include "common/platform/platform.h"
#include <stdlib.h>
#include <string.h>
#include <limits.h>

/** Spread tracking over nominal 1 ms windows. Integration boundaries remain
 * channel-local. Avoid concentrating four windows at one worker barrier. */
#define NG_BANK_BATCH_MS 1u

/** One immutable input epoch per worker. Only the worker touches estimator
 * history between publication and completion. No sample buffer is retained. */
typedef struct {
    TNgThread thread;               /**< Joined before the owner releases the cache. */
    TNgMutex mutex;                 /**< Protects handoff flags only, never held during PVT. */
    TNgCondition wake;              /**< One consumer and a shutdown-only completion waiter. */
    int started, stop, ready, done; /**< Lifecycle and handoff, protected by mutex after startup. */
    uint64_t generation;            /**< Local gap serial, even if a source reuses its epoch. */
    uint64_t epoch, expected;       /**< Exact common sample in the source generation. */
    double hostUnix;                /**< Uncorrected reference used for acquisition predictions. */
    double sampleRate, now;   /**< Sample rate and live cache timestamp, zero time in replay. */
    TNgTrackingConfig config; /**< Frozen profile. */
    const TNgAssistance *assistance; /**< Owner pins the cache while the job is in flight. */
    TNgTrackingSnapshot slots[64];   /**< Snapshot after the worker barrier. */
    TNgTrackingSnapshot aided[64];   /**< Private candidate copy. */
    TNgSbasCorrections sbas;         /**< Copy of corrections valid at submission. */
    unsigned egnosPrn;               /**< Augmentation assignment at submission. */
    int haveSbas;                    /**< A correction bank was available. */
    TNgCodeWindows code[2];          /**< RF-derived C/A and E1 search bounds. */
    TNgPvtEstimator estimator;       /**< Worker-private filter history. */
    TNgCodeHistory codeHistory;      /**< Worker-private ambiguity and motion history. */
    TNgPvtSnapshot solution;         /**< Published only for the current generation. */
} TNgPvtJob;

/** Receiver-owned pool. All allocation/assignment happens outside DSP jobs. */
typedef struct {
    TNgEgnos *egnos;           /**< Optional GPS L1 augmentation channel. */
    TNgPvtJob navigation;      /**< One bounded PVT worker per linked pool. */
    int inFlight;              /**< Only the owner changes submission state. */
    uint64_t generation;       /**< Incremented on every continuity loss. */
    TNgPvtSnapshot pvt;        /**< Last published solution. */
    TNgAssistance assistance;  /**< Pinned until the job completes. */
    double sampleRate;         /**< Actual source pairs per second. */
    double searchOffsetHz;     /**< First common L1/E1 error estimated in this continuity epoch. */
    int haveSearchOffset;      /**< Only one centre adjustment per continuous startup. */
    uint64_t lastPvtSample;    /**< Last periodic solver invocation. */
    TNgTrackingConfig config;  /**< Frozen total capacity and reservations. */
    TNgTracking *tracking[64]; /**< One reusable private workspace per receiver slot. */
    TNgChannel jobs[64];       /**< Stable identities independent of constellation. */
    TNgTrackingSnapshot slots[64]; /**< Copied observation state. */
    unsigned reservation[64];      /**< 0 shared, 1 GPS, 2 Galileo. */
    TNgChannel
        captures[NG_CONSTELLATION_COUNT]; /**< Borrowed original acquisition registrations. */
    TNgAcquisition *acquisition[NG_CONSTELLATION_COUNT]; /**< Borrowed workers. */
    TNgAcquisitionResult accepted[NG_CONSTELLATION_COUNT]
                                 [NG_SATELLITE_MAX_PRN]; /**< Consumed seeds. */
    TNgBroadcast broadcast
        [NG_CONSTELLATION_COUNT]
        [NG_SATELLITE_MAX_PRN];   /**< Classic satellite cache survives slot reacquisition. */
    TNgChannelDispatch *dispatch; /**< One fixed pool for all slots. */
    uint64_t epoch, firstSample, expected; /**< Common-window identity. */
    size_t count;                          /**< Last window sample count. */
    int haveWindow;                        /**< A frame has been processed. */
    unsigned observedChannel; /**< Optional tap interest; receiver-owner writes only. */
    double trackingLoad;      /**< Signal-time EMA of mandatory dispatch wall time / window. */
    uint64_t budgetSamples;   /**< Sample timing only once per ten milliseconds of signal. */
    int catchingUp;           /**< Hysteresis while foreground processing recovers. */
    TNgBlockMeta lastInput;   /**< Deduplicate GPS/Galileo subscriptions before batching. */
    int haveInput;
    unsigned char batch[20000u * 4u * NG_BANK_BATCH_MS]; /**< One batch, allocated before RX. */
    TNgIqView pending; /**< Owned batch geometry; no ring pointer retained. */
    size_t batchLimit; /**< NG_BANK_BATCH_MS * ceil(actual sample rate / 1000). */
    size_t order[64];  /**< Dispatch claim order, costliest slots first. */
} TNgChannelPool;

/** A light signal subscriber points to the same shared pool after linking. */
struct TNgTrackingBank {
    TNgChannelPool *pool; /**< Shared receiver pool. */
    unsigned system;      /**< Subscription index, GPS 0 or Galileo 1. */
    int ownsPool;         /**< Destroy pool only through its owner. */
};

/** Run an exclusive channel workspace on the borrowed common samples. */
static int Track(void *context, const TNgChannelId *id, TNgChannelState state,
                 const TNgIqView *window, TNgChannelState *next, TNgError *error)
{
    TNgTrackingSnapshot snapshot;
    int result;
    (void)id;
    result = NgTrackingProcess(context, window, error);
    NgTrackingRead(context, &snapshot);
    if (snapshot.active) {
        *next = snapshot.holdover ? NG_CHANNEL_HOLDOVER : NG_CHANNEL_TRACKING;
    } else if (state == NG_CHANNEL_HOLDOVER) {
        *next = NG_CHANNEL_FAST_REACQUISITION;
    } else {
        *next = state == NG_CHANNEL_TRACKING ? NG_CHANNEL_HOLDOVER : state;
    }
    return result;
}

/** Native signed formats retain their ADC levels. */
static const TNgChannelOps trackOps = {
    Track, (1u << NG_FORMAT_CI8) | (1u << NG_FORMAT_CI16) | (1u << NG_FORMAT_SC16_Q11), NULL,
    1 /* An ACQUISITION-state slot holds no active tracking: nothing to do. */};

/** Copy worker-owned results after the barrier, preserving stable slot identity. */
static void Refresh(TNgChannelPool *pool)
{
    unsigned k;
    for (k = 0; k < pool->config.channelCount; ++k) {
        NgTrackingRead(pool->tracking[k], &pool->slots[k]);
        if (NgSatellitePrnValid((TNgConstellation)pool->slots[k].constellation,
                                pool->slots[k].prn)) {
            const TNgBroadcast *b = &pool->slots[k].navigation.broadcast;
            if (pool->slots[k].gpsSignal == NG_GPS_L1_CA &&
                (b->subframe1Received || b->subframe2Received || b->subframe3Received)) {
                pool->broadcast[pool->slots[k].constellation - 1][pool->slots[k].prn - 1] = *b;
            }
        }
        if (!pool->slots[k].active) {
            memset(&pool->slots[k], 0, sizeof(pool->slots[k]));
            /* The receiver owner releases this assignment after the worker barrier. */
            pool->jobs[k].state = NG_CHANNEL_ACQUISITION;
        }
        pool->slots[k].channelId = k + 1;
        pool->slots[k].reservation = pool->reservation[k];
        pool->slots[k].state = pool->slots[k].holdover ? 3u : pool->slots[k].active ? 2u : 0u;
        pool->jobs[k].id.satellite = pool->slots[k].prn;
        pool->jobs[k].id.constellation = pool->slots[k].constellation;
    }
}

/** Prefer this signal's reserved slots, then the shared slots; never borrow another reservation. */
static unsigned FreeSlot(const TNgChannelPool *pool, unsigned system, int forDisplay)
{
    unsigned pass, k;
    for (pass = 0; pass < 2; ++pass) {
        for (k = 0; k < pool->config.channelCount; ++k) {
            if (!pool->slots[k].active && (!forDisplay || pool->slots[k].state == 0) &&
                pool->reservation[k] == (pass == 0 ? system : 0u)) {
                return k;
            }
        }
    }
    return pool->config.channelCount;
}

/** Process the common interval once, then admit confirmed results in completion order. */
static int Frame(TNgChannelPool *pool, const TNgIqView *window, TNgError *error)
{
    TNgAcquisitionSnapshot searches[NG_CONSTELLATION_COUNT];
    TNgAcquisitionResult beidouResults[NG_SATELLITE_MAX_PRN];
    uint64_t mask[NG_CONSTELLATION_COUNT] = {0};
    unsigned k, system, active = 0;
    if (pool->haveWindow && pool->epoch == window->meta.epoch &&
        pool->firstSample == window->meta.firstSample && pool->count == window->meta.count) {
        return NG_OK;
    }
    if (pool->haveWindow &&
        (pool->epoch != window->meta.epoch || pool->expected != window->meta.firstSample ||
         (window->meta.flags & NG_BLOCK_GAP))) {
        /* Active slots see the gap in this window and stop themselves (TRACKING to
         * HOLDOVER); Refresh then returns them to ACQUISITION after the barrier. */
        ++pool->generation;
        memset(&pool->pvt, 0, sizeof(pool->pvt));
        pool->lastPvtSample = 0;
        pool->haveSearchOffset = 0;
        pool->searchOffsetHz = 0;
        const TNgCodeWindows empty = {0};
        for (unsigned bank = 0; bank < 2; ++bank) {
            NgAcquisitionCodeWindows(pool->acquisition[bank], &empty);
        }
    }
    for (k = 0; k < pool->config.channelCount; ++k) {
        if (pool->slots[k].active) {
            ++active;
        }
    }
    for (k = 0; k < pool->config.channelCount; ++k) {
        NgTrackingObserve(pool->tracking[k], pool->observedChannel == k + 1);
    }
    {
        /* Galileo integrations cost more per sample: start them first so that the barrier
         * does not wait for a long job claimed last. */
        unsigned n = 0, pass;
        for (pass = 0; pass < 3; ++pass) {
            for (k = 0; k < pool->config.channelCount; ++k) {
                unsigned rank = !pool->slots[k].active              ? 2u
                                : pool->slots[k].constellation == 2 ? 0u
                                                                    : 1u;
                if (rank == pass) {
                    pool->order[n++] = k;
                }
            }
        }
    }
    {
        int measure;
        double started = 0;
        double duration = (double)window->meta.count / pool->sampleRate;
        pool->budgetSamples += window->meta.count;
        measure = (double)pool->budgetSamples >= pool->sampleRate * 0.01;
        if (measure) {
            started = NgMonotonicSeconds();
        }
        if (active && NgChannelDispatchProcess(pool->dispatch, window, error) != NG_OK) {
            return NG_ERROR;
        }
        if (measure && duration > 0) {
            double finished = NgMonotonicSeconds();
            double weight = (double)pool->budgetSamples / pool->sampleRate / 0.1;
            if (weight > 1) {
                weight = 1;
            }
            if (active) {
                pool->trackingLoad +=
                    weight * ((finished - started) / duration - pool->trackingLoad);
            } else {
                pool->trackingLoad = 0;
            }
            pool->budgetSamples = 0;
        }
    }
    pool->epoch = window->meta.epoch;
    pool->firstSample = window->meta.firstSample;
    pool->count = window->meta.count;
    pool->expected = window->meta.firstSample + window->meta.count;
    if (NgEgnosProcess(pool->egnos, window, !pool->catchingUp && pool->trackingLoad < 0.85,
                       error) != NG_OK) {
        return NG_ERROR;
    }
    pool->haveWindow = 1;
    Refresh(pool);
    for (system = 0; system < NG_CONSTELLATION_COUNT; ++system) {
        NgAcquisitionRead(pool->acquisition[system], &searches[system]);
    }
    NgAcquisitionReadResults(pool->acquisition[NG_CONSTELLATION_BEIDOU - 1], beidouResults);
    for (k = 0; k < pool->config.channelCount; ++k) {
        if (pool->slots[k].active) {
            mask[pool->slots[k].constellation - 1] |= UINT64_C(1) << (pool->slots[k].prn - 1);
        }
    }
    for (;;) {
        const TNgAcquisitionResult *best = NULL;
        unsigned bestSystem = 0, bestSlot = 0, prn;
        for (system = 0; system < NG_CONSTELLATION_COUNT; ++system) {
            unsigned slot = FreeSlot(pool, system + 1, 0);
            if (slot == pool->config.channelCount) {
                continue;
            }
            const int beidou = system + 1 == NG_CONSTELLATION_BEIDOU;
            const unsigned lastPrn = beidou ? NG_SATELLITE_MAX_PRN : NG_LEGACY_MAX_PRN;
            const TNgAcquisitionResult *results = beidou ? beidouResults : searches[system].results;
            for (prn = 1; prn <= lastPrn; ++prn) {
                const TNgAcquisitionResult *seed = &results[prn - 1];
                const TNgAcquisitionResult *used = &pool->accepted[system][prn - 1];
                if (!seed->confirmed || seed->epoch != window->meta.epoch ||
                    seed->firstSample > window->meta.firstSample ||
                    (mask[system] & (UINT64_C(1) << (prn - 1))) ||
                    (used->confirmed && used->epoch == seed->epoch &&
                     used->firstSample >= seed->firstSample)) {
                    continue;
                }
                int preferred =
                    pool->reservation[slot] == 0 && pool->config.autoPriority == system + 1;
                int previousPreferred = best && pool->reservation[bestSlot] == 0 &&
                                        pool->config.autoPriority == bestSystem + 1;
                if (!best || (preferred != previousPreferred
                                  ? preferred
                                  : seed->completedSeconds < best->completedSeconds)) {
                    best = seed;
                    bestSystem = system;
                    bestSlot = slot;
                }
            }
        }
        if (!best) {
            break;
        }
        if (NgTrackingSetSignal(pool->tracking[bestSlot], bestSystem + 1, error) != NG_OK ||
            NgTrackingSeed(pool->tracking[bestSlot], best, error) != NG_OK) {
            return NG_ERROR;
        }
        pool->jobs[bestSlot].state = NG_CHANNEL_TRACKING;
        if (best->gpsSignal == NG_GPS_L1_CA) {
            NgTrackingRestoreBroadcast(pool->tracking[bestSlot],
                                       &pool->broadcast[bestSystem][best->prn - 1]);
        }
        pool->accepted[bestSystem][best->prn - 1] = *best;
        mask[bestSystem] |= UINT64_C(1) << (best->prn - 1);
        Refresh(pool);
    }
    active = 0;
    for (k = 0; k < pool->config.channelCount; ++k) {
        if (pool->slots[k].active) {
            ++active;
        }
    }
    for (system = 0; system < NG_CONSTELLATION_COUNT; ++system) {
        unsigned slot = FreeSlot(pool, system + 1, 1);
        unsigned quota = 0, totalLimit = pool->config.channelCount - active;
        unsigned capacity = searches[system].parallelCapacity;
        unsigned budget = capacity;
        /* Signal-time CPU budget: acquisition receives a fixed share of CPU per second of
         * signal, independent of the number of cores and tracking workers. */
        unsigned budgeted = NgAcquisitionAdvanceSignal(pool->acquisition[system], pool->epoch,
                                                       pool->expected, pool->sampleRate);
        for (k = 0; k < pool->config.channelCount; ++k) {
            if (!pool->slots[k].active &&
                (pool->reservation[k] == 0 || pool->reservation[k] == system + 1)) {
                ++quota;
            }
        }
        if (budgeted) {
            budget = budgeted;
        } else if (active && capacity) {
            double headroom = 1.0 - pool->trackingLoad / 0.85;
            budget = headroom > 0 ? (unsigned)((double)capacity * headroom) : 0;
            if (headroom > 0 && !budget) {
                budget = 1;
            }
            if (totalLimit > budget) {
                totalLimit = budget;
            }
        }
        if (pool->catchingUp) {
            budget = totalLimit = 0;
        }
        NgAcquisitionSetParallelism(pool->acquisition[system], totalLimit, quota, budget);
        unsigned delay = !active || budgeted         ? 0u
                         : pool->trackingLoad > 0.95 ? 20u
                         : pool->trackingLoad > 0.75 ? 4u
                         : pool->trackingLoad > 0.55 ? 1u
                                                     : 0u;
        NgAcquisitionSetBudget(pool->acquisition[system], delay);
        NgAcquisitionSetAdmissionMask(pool->acquisition[system], mask[system],
                                      slot == pool->config.channelCount);
        for (unsigned lane = 0; lane < NG_ACQUISITION_MAX_PARALLEL; ++lane) {
            unsigned prn = searches[system].currentPrns[lane];
            slot = FreeSlot(pool, system + 1, 1);
            if (!prn || slot == pool->config.channelCount ||
                (mask[system] & (UINT64_C(1) << (prn - 1)))) {
                continue;
            }
            pool->slots[slot].state = 1;
            pool->slots[slot].constellation = system + 1;
            if (system + 1 == NG_CONSTELLATION_GPS && searches[system].gpsMode == NG_GPS_PURE_L1C) {
                pool->slots[slot].gpsSignal = NG_GPS_L1C_PILOT;
            }
            pool->slots[slot].searchAssisted =
                (searches[system].activeAiding & (UINT64_C(1) << (prn - 1))) != 0;
            pool->slots[slot].prn = prn;
            pool->slots[slot].epoch = window->meta.epoch;
        }
    }
    return NG_OK;
}

/** Amortize worker barriers for small source windows without changing a single sample. */
static int Accumulate(TNgChannelPool *pool, const TNgIqView *window, TNgError *error)
{
    size_t offset = 0, stride = NgSampleBytes(window->format);
    if (pool->haveInput && pool->lastInput.epoch == window->meta.epoch &&
        pool->lastInput.firstSample == window->meta.firstSample &&
        pool->lastInput.count == window->meta.count) {
        return NG_OK;
    }
    int discontinuity = (window->meta.flags & NG_BLOCK_GAP) ||
                        (pool->haveInput && (pool->lastInput.epoch != window->meta.epoch ||
                                             pool->lastInput.firstSample + pool->lastInput.count !=
                                                 window->meta.firstSample));
    if (discontinuity && pool->pending.meta.count) {
        /* The batch before a discontinuity is contiguous signal: process it, then restart. */
        if (Frame(pool, &pool->pending, error) != NG_OK) {
            return NG_ERROR;
        }
        pool->pending.meta.count = 0;
    }
    pool->lastInput = window->meta;
    pool->haveInput = 1;
    while (offset < window->meta.count) {
        if (!pool->pending.meta.count && window->meta.count - offset >= pool->batchLimit) {
            TNgIqView direct = *window;
            direct.samples = (const TNgIq8 *)(const void *)((const unsigned char *)(const void *)
                                                                window->samples +
                                                            offset * stride);
            direct.meta.firstSample += offset;
            direct.meta.count -= offset;
            if (offset) {
                direct.meta.flags &= ~(unsigned)NG_BLOCK_GAP;
            }
            if (direct.meta.flags & NG_BLOCK_HARDWARE_TIME) {
                direct.meta.hardwareTimestamp += offset;
            }
            return Frame(pool, &direct, error);
        }
        if (!pool->pending.meta.count) {
            pool->pending = *window;
            pool->pending.samples = (const TNgIq8 *)(const void *)pool->batch;
            pool->pending.meta.firstSample += offset;
            pool->pending.meta.count = 0;
            if (offset) {
                pool->pending.meta.flags &= ~(unsigned)NG_BLOCK_GAP;
            }
            if (pool->pending.meta.flags & NG_BLOCK_HARDWARE_TIME) {
                pool->pending.meta.hardwareTimestamp += offset;
            }
        }
        size_t take = pool->batchLimit - pool->pending.meta.count;
        if (take > window->meta.count - offset) {
            take = window->meta.count - offset;
        }
        memcpy(pool->batch + pool->pending.meta.count * stride,
               (const unsigned char *)(const void *)window->samples + offset * stride,
               take * stride);
        pool->pending.meta.count += take;
        offset += take;
        /* A discontinuity is handled at once, so slots stop on the first gap window. */
        if (pool->pending.meta.count == pool->batchLimit ||
            (window->meta.flags & NG_BLOCK_PARTIAL) || discontinuity) {
            if (Frame(pool, &pool->pending, error) != NG_OK) {
                return NG_ERROR;
            }
            pool->pending.meta.count = 0;
        }
    }
    return NG_OK;
}

/** Solve one common sample using the selected tracking observations and live corrections. */
static void ComputePoolPvt(TNgPvtJob *job)
{
    const TNgAssistance *assistance = job->assistance;
    const int assisted = assistance->path[0] && job->config.startMode != NG_START_COLD &&
                         !job->config.assistanceRadioOrbitOnly;
    const TNgTrackingSnapshot *channels = job->slots;
    const TNgSbasCorrections *corrections = job->haveSbas ? &job->sbas : NULL;
    TNgPvtSnapshot *solution = &job->solution;
    if (assisted) {
        memcpy(job->aided, job->slots, sizeof(job->aided));
        NgAssistanceApplyBroadcast(assistance, job->aided, job->epoch, job->now);
        NgAssistanceApplyIono(assistance, job->aided, job->now);
        channels = job->aided;
    }
    NgPvtComputeConfigured(&job->estimator, job->config.pvtMethod, &job->config.pvtProcessNoise,
                           channels, job->epoch, job->expected, job->sampleRate,
                           job->config.broadcastIonosphere, job->config.preferGpsL1c, corrections,
                           solution);
    NgAssistanceValidateCodes(&job->codeHistory, job->slots, job->sampleRate, solution);
    if (assisted && !solution->available) {
        NgAssistanceResolveCodes(assistance, &job->codeHistory, job->aided, &job->config,
                                 job->sampleRate, job->now, corrections, solution);
    }
    for (unsigned slot = 0; slot < job->config.channelCount; ++slot) {
        const TNgTrackingSnapshot *channel = &job->slots[slot];
        if (channel->active && channel->pll && !channel->holdover && channel->epoch == job->epoch) {
            ++solution->lockedChannels;
            solution->timedChannels += channel->navigation.towValid != 0;
        }
    }
    if (assistance->path[0] && job->config.startMode != NG_START_COLD) {
        solution->boundedPosition = NgAssistanceBoundedPosition(assistance, job->now) != NULL;
        solution->assistanceDopplerHz = job->config.assistanceDopplerHz;
        if (job->config.startMode == NG_START_ASSISTED && solution->assistanceDopplerHz > 0) {
            solution->haveSearchOffset = NgAssistanceCarrierOffset(
                assistance, job->slots, job->epoch, job->expected, job->sampleRate, job->hostUnix,
                &solution->searchOffsetHz);
        }
        const TNgAssistTime *clock = &assistance->clock;
        const double age = job->now - clock->offsetSeconds - clock->measuredUnix;
        if (age >= 0 && age < clock->validSeconds) {
            solution->utcMeasured = clock->measuredUnix;
            solution->utcUncertainty = clock->uncertaintySeconds;
        }
        for (unsigned system = 1; system <= NG_CONSTELLATION_COUNT; ++system) {
            const unsigned last = NgConstellationPrnLimit((TNgConstellation)system);
            for (unsigned prn = 1; prn <= last; ++prn) {
                solution->searchOnlyCache[system - 1] +=
                    NgAssistanceSearchOnly(assistance, system, prn, job->now) != 0;
                solution->validCache[system - 1] +=
                    NgAssistanceBroadcast(assistance, system, prn, NG_GPS_L1_CA, job->now) != NULL;
            }
        }
    }
    if (assisted) {
        NgAssistanceCodeWindows(assistance, solution, job->now, job->code);
    }
    solution->egnosPrn = job->egnosPrn;
    solution->egnosFrames = corrections ? corrections->frameCount : 0;
}

/** Keep NeQuick integration, QR and temporal estimation off the tracking barrier. */
static void PvtWorker(void *context)
{
    TNgPvtJob *job = context;
    NgMutexLock(&job->mutex);
    for (;;) {
        while (!job->ready && !job->stop) {
            NgConditionWait(&job->wake, &job->mutex, UINT_MAX);
        }
        if (job->stop) {
            NgMutexUnlock(&job->mutex);
            return;
        }
        job->ready = 0;
        NgMutexUnlock(&job->mutex);
        ComputePoolPvt(job);
        NgMutexLock(&job->mutex);
        job->done = 1;
        NgConditionSignal(&job->wake);
    }
}

/** Allocate the handoff once before processing any RF samples. */
static int StartPvt(TNgPvtJob *job)
{
    if (NgMutexInit(&job->mutex) != 0) {
        return 0;
    }
    if (NgConditionInit(&job->wake) != 0) {
        NgMutexDestroy(&job->mutex);
        return 0;
    }
    if (NgThreadStart(&job->thread, PvtWorker, job) != 0) {
        NgConditionDestroy(&job->wake);
        NgMutexDestroy(&job->mutex);
        return 0;
    }
    job->started = 1;
    return 1;
}

/** Schedule visible satellites and publish their uncertainty-aware first-pass bounds. */
static void ApplyAcquisitionAssistance(TNgChannelPool *pool, double hostUnix, int recentered)
{
    for (unsigned system = 1; system <= NG_CONSTELLATION_COUNT; ++system) {
        uint64_t visible = 0;
        double dopplerHz[NG_SATELLITE_MAX_PRN] = {0};
        double rangeMetres[NG_SATELLITE_MAX_PRN] = {0};
        double halfWidthHz[NG_SATELLITE_MAX_PRN] = {0};
        const unsigned limit = NgConstellationPrnLimit((TNgConstellation)system);
        for (unsigned prn = 1; prn <= limit; ++prn) {
            const unsigned index = prn - 1;
            if (NgAssistancePredictWindow(&pool->assistance, system, prn, NG_GPS_L1_CA, hostUnix,
                                          pool->config.assistanceDopplerHz, &dopplerHz[index],
                                          &rangeMetres[index], &halfWidthHz[index])) {
                if (system == NG_CONSTELLATION_GPS || system == NG_CONSTELLATION_GALILEO) {
                    dopplerHz[index] += pool->searchOffsetHz;
                }
                visible |= UINT64_C(1) << index;
            }
        }
        const double *ranking = pool->config.assistanceNaturalOrder ? NULL : rangeMetres;
        if (recentered && system != NG_CONSTELLATION_BEIDOU) {
            NgAcquisitionRecenterWindows(pool->acquisition[system - 1], visible, dopplerHz, ranking,
                                         halfWidthHz);
        } else {
            NgAcquisitionAssistWindows(pool->acquisition[system - 1], visible, dopplerHz, ranking,
                                       halfWidthHz);
        }
    }
}

/** Publish a complete result on the owner thread. A discontinuity cancels
 * publication and invalidates worker history before the next submission. */
static void CollectPvt(TNgChannelPool *pool, int drain)
{
    TNgPvtJob *job = &pool->navigation;
    if (!pool->inFlight) {
        return;
    }
    if (drain) {
        NgMutexLock(&job->mutex);
        while (!job->done) {
            NgConditionWait(&job->wake, &job->mutex, UINT_MAX);
        }
    } else if (!NgMutexTryLock(&job->mutex)) {
        return;
    }
    const int done = job->done;
    NgMutexUnlock(&job->mutex);
    if (!done) {
        return;
    }
    pool->inFlight = 0;
    if (job->generation != pool->generation) {
        return;
    }
    TNgPvtSnapshot *result = &job->solution;
    result->publishedSeconds = NgMonotonicSeconds();
    int refresh = 0;
    const int recentered = !pool->haveSearchOffset && result->haveSearchOffset;
    if (recentered) {
        pool->searchOffsetHz = result->searchOffsetHz;
        pool->haveSearchOffset = 1;
        refresh = 1;
    }
    result->searchOffsetHz = pool->searchOffsetHz;
    result->haveSearchOffset = pool->haveSearchOffset;
    if (NgPvtCodeQualified(result)) {
        result->qualifiedSample = result->sample;
        result->qualifiedPosition[0] = result->latitude;
        result->qualifiedPosition[1] = result->longitude;
        result->qualifiedPosition[2] = result->height;
    } else {
        result->qualifiedSample = pool->pvt.qualifiedSample;
        memcpy(result->qualifiedPosition, pool->pvt.qualifiedPosition,
               sizeof(result->qualifiedPosition));
    }
    pool->pvt = *result;
    if (!drain && pool->config.startMode != NG_START_COLD && pool->assistance.path[0]) {
        for (unsigned bank = 0; bank < 2; ++bank) {
            NgAcquisitionCodeWindows(pool->acquisition[bank], &job->code[bank]);
        }
    }
    if (NgPvtCodeQualified(&pool->pvt) && pool->assistance.path[0]) {
        const int hadLivePosition = pool->assistance.livePosition;
        NgAssistanceUpdate(&pool->assistance, NULL, &pool->pvt, job->now);
        refresh |= !hadLivePosition && pool->config.startMode != NG_START_COLD;
    }
    if (!drain && refresh) {
        ApplyAcquisitionAssistance(pool, NgAssistanceHostTime(), recentered);
    }
}

/** Poll at 5 Hz during Assisted startup, then return to 1 Hz. Never queue work behind
 * a stalled solver. The provider only writes its private feed until our next poll. */
static void SchedulePvt(TNgChannelPool *pool)
{
    CollectPvt(pool, 0);
    const int starting = pool->config.startMode == NG_START_ASSISTED && pool->assistance.path[0] &&
                         !pool->pvt.available && !pool->pvt.qualifiedSample;
    const double interval = starting ? 0.2 * pool->sampleRate : pool->sampleRate;
    if (!pool->haveWindow || pool->inFlight ||
        (pool->lastPvtSample && pool->expected >= pool->lastPvtSample &&
         (double)(pool->expected - pool->lastPvtSample) < interval)) {
        return;
    }
    TNgPvtJob *job = &pool->navigation;
    if (!NgMutexTryLock(&job->mutex)) {
        return;
    }
    if (job->generation != pool->generation) {
        memset(&job->estimator, 0, sizeof(job->estimator));
        memset(&job->codeHistory, 0, sizeof(job->codeHistory));
    }
    const double hostUnix = pool->assistance.path[0] ? NgAssistanceHostTime() : 0;
    job->hostUnix = hostUnix;
    if (pool->assistance.path[0] && pool->config.startMode != NG_START_COLD &&
        NgAssistancePollFeed(&pool->assistance)) {
        ApplyAcquisitionAssistance(pool, hostUnix, 0);
    }
    job->now = NgAssistanceNow(&pool->assistance, hostUnix);
    NgAssistanceUpdate(&pool->assistance, pool->slots, NULL, job->now);
    job->assistance = &pool->assistance;
    job->config = pool->config;
    job->epoch = pool->epoch;
    job->generation = pool->generation;
    job->expected = pool->expected;
    job->sampleRate = pool->sampleRate;
    memcpy(job->slots, pool->slots, sizeof(job->slots));
    job->egnosPrn = NgEgnosPrn(pool->egnos);
    const TNgSbasCorrections *corrections = NgEgnosCorrections(pool->egnos);
    job->haveSbas = corrections != NULL;
    if (corrections) {
        job->sbas = *corrections;
    }
    pool->inFlight = 1;
    pool->lastPvtSample = pool->expected;
    job->ready = 1;
    job->done = 0;
    NgConditionSignal(&job->wake);
    NgMutexUnlock(&job->mutex);
}

/** Wait only after the last receiver window, before the final status copy. */
void NgTrackingBankFinishPvt(TNgTrackingBank *bank)
{
    if (bank) {
        CollectPvt(bank->pool, 1);
    }
}

/** Every signal observes one common frame, followed by its own bounded capture copy. */
static int Process(void *context, const TNgChannelId *id, TNgChannelState state,
                   const TNgIqView *window, TNgChannelState *next, TNgError *error)
{
    TNgTrackingBank *bank = context;
    TNgChannel *capture = &bank->pool->captures[bank->system];
    if (Accumulate(bank->pool, window, error) != NG_OK) {
        return NG_ERROR;
    }
    SchedulePvt(bank->pool);
    return capture->ops->process(capture->context, id, state, window, next, error);
}

/** Shared stream subscription operations. */
static const TNgChannelOps bankOps = {
    Process, (1u << NG_FORMAT_CI8) | (1u << NG_FORMAT_CI16) | (1u << NG_FORMAT_SC16_Q11), NULL, 0};

/** Reuse the local cache before attempting provider refresh for non-cold live starts. */
void NgTrackingBankAssistance(TNgTrackingBank *bank, const char *profileDirectory)
{
    if (!bank || !bank->ownsPool || !profileDirectory || !*profileDirectory) {
        return;
    }
    TNgChannelPool *pool = bank->pool;
    const int usePrevious = pool->config.startMode != NG_START_COLD;
    NgAssistanceOpen(&pool->assistance, profileDirectory, usePrevious);
    if (usePrevious) {
        NgAssistanceSetPosition(&pool->assistance, &pool->config);
        NgAssistanceStartFeed(&pool->assistance, profileDirectory, pool->config.startMode);
        ApplyAcquisitionAssistance(pool, NgAssistanceHostTime(), 0);
    }
}

/** Join the pool before releasing any private state. */
static void DestroyPool(TNgChannelPool *pool)
{
    if (!pool) {
        return;
    }
    TNgPvtJob *job = &pool->navigation;
    if (job->started) {
        CollectPvt(pool, 1);
        NgMutexLock(&job->mutex);
        job->stop = 1;
        NgConditionSignal(&job->wake);
        NgMutexUnlock(&job->mutex);
        NgThreadJoin(job->thread);
        NgConditionDestroy(&job->wake);
        NgMutexDestroy(&job->mutex);
    }
    NgAssistanceStopFeed(&pool->assistance);
    if (pool->config.startMode == NG_START_COLD) {
        NgAssistanceKeepDiskCache(&pool->assistance);
    }
    if (NgAssistanceSave(&pool->assistance) != 0) {
        fprintf(stderr, "NGene: unable to save navigation cache %s\n", pool->assistance.path);
    }
    unsigned k;
    NgEgnosDestroy(pool->egnos);
    NgChannelDispatchDestroy(pool->dispatch);
    for (k = 0; k < pool->config.channelCount; ++k) {
        NgTrackingDestroy(pool->tracking[k]);
    }
    free(pool);
}

/** Prepare one pool; Link merges signal subscribers before reception starts. */
int NgTrackingBankCreate(const TNgTrackingConfig *config, const TNgStreamInfo *stream,
                         TNgAcquisition *acquisition, TNgChannel *channel, TNgTrackingBank **out,
                         TNgError *error)
{
    TNgTrackingBank *bank;
    TNgChannelPool *pool;
    unsigned k;
    *out = NULL;
    if (!acquisition) {
        return NG_OK;
    }
    if (NgTrackingValidate(config, error) != NG_OK) {
        return NG_ERROR;
    }
    bank = calloc(1, sizeof(*bank));
    pool = calloc(1, sizeof(*pool));
    if (!bank || !pool) {
        free(bank);
        free(pool);
        return NgFail(error, "Cannot allocate receiver slots");
    }
    bank->pool = pool;
    bank->ownsPool = 1;
    bank->system = channel->id.constellation - 1;
    pool->config = *config;
    if (bank->system == 0 && config->egnosEnabled &&
        NgEgnosCreate(stream, config, &pool->egnos, error) != NG_OK) {
        NgTrackingBankDestroy(bank);
        return NG_ERROR;
    }
    pool->sampleRate = stream->sampleRateHz;
    pool->batchLimit = (size_t)((stream->sampleRateHz + 999u) / 1000u) * NG_BANK_BATCH_MS;
    pool->captures[bank->system] = *channel;
    pool->acquisition[bank->system] = acquisition;
    for (k = 0; k < config->channelCount; ++k) {
        pool->reservation[k] =
            k < config->gpsChannels                                                      ? 1u
            : k < config->gpsChannels + config->galileoChannels                          ? 2u
            : k < config->gpsChannels + config->galileoChannels + config->beidouChannels ? 3u
                                                                                         : 0u;
        if (NgTrackingCreate(config, stream, 1, &pool->tracking[k], error) != NG_OK) {
            NgTrackingBankDestroy(bank);
            return NG_ERROR;
        }
        pool->jobs[k].ops = &trackOps;
        pool->jobs[k].context = pool->tracking[k];
        pool->jobs[k].state = NG_CHANNEL_ACQUISITION;
        pool->jobs[k].id.instanceId = k + 1;
    }
    if (NgChannelDispatchCreate(pool->jobs, config->channelCount, config->workers, &pool->dispatch,
                                error) != NG_OK) {
        NgTrackingBankDestroy(bank);
        return NG_ERROR;
    }
    for (k = 0; k < config->channelCount; ++k) {
        pool->order[k] = k;
    }
    if (!StartPvt(&pool->navigation)) {
        NgTrackingBankDestroy(bank);
        return NgFail(error, "Could not start the navigation worker");
    }
    NgChannelDispatchSetOrder(pool->dispatch, pool->order);
    Refresh(pool);
    channel->ops = &bankOps;
    channel->context = bank;
    *out = bank;
    return NG_OK;
}

/** Copy the first half for older internal consumers. */
void NgTrackingBankRead(TNgTrackingBank *bank, TNgTrackingSnapshot snapshots[32])
{
    memset(snapshots, 0, sizeof(*snapshots) * 32);
    if (bank) {
        memcpy(snapshots, bank->pool->slots, sizeof(*snapshots) * 32);
    }
}

/** Publish one unified array, independent of signal subscriber order. */
void NgTrackingBankReadAll(TNgTrackingBank *bank, TNgTrackingSnapshot snapshots[64])
{
    memset(snapshots, 0, sizeof(*snapshots) * 64);
    if (bank) {
        memcpy(snapshots, bank->pool->slots, sizeof(*snapshots) * 64);
    }
}

void NgTrackingBankReadEgnos(TNgTrackingBank *bank, TNgTrackingSnapshot *snapshot)
{
    NgEgnosRead(bank ? bank->pool->egnos : NULL, snapshot);
}

void NgTrackingBankObserve(TNgTrackingBank *bank, unsigned channelId)
{
    if (bank) {
        bank->pool->observedChannel = channelId;
        NgEgnosObserve(bank->pool->egnos, channelId == NG_TRACKING_EGNOS_CHANNEL);
    }
}

int NgTrackingBankBackgroundAllowed(TNgTrackingBank *bank)
{
    return !bank || (!bank->pool->catchingUp && bank->pool->trackingLoad < 0.85);
}

void NgTrackingBankBackpressure(TNgTrackingBank *bank, int available, double occupancyPercent)
{
    if (!bank) {
        return;
    }
    if (!available) {
        bank->pool->catchingUp = 0;
    } else if (occupancyPercent >= 75) {
        bank->pool->catchingUp = 1;
    } else if (occupancyPercent <= 50) {
        bank->pool->catchingUp = 0;
    }
}

/** PVT snapshots contain values only and share the receiver-thread publication barrier. */
void NgTrackingBankReadPvt(TNgTrackingBank *bank, TNgPvtSnapshot *snapshot)
{
    memset(snapshot, 0, sizeof(*snapshot));
    if (bank) {
        const TNgChannelPool *pool = bank->pool;
        *snapshot = pool->pvt;
        snapshot->submittedSample = pool->lastPvtSample;
        if (snapshot->sample && pool->expected >= snapshot->sample) {
            snapshot->signalAge = (double)(pool->expected - snapshot->sample) / pool->sampleRate;
        }
        if (snapshot->qualifiedSample && pool->expected >= snapshot->qualifiedSample) {
            snapshot->qualifiedAge =
                (double)(pool->expected - snapshot->qualifiedSample) / pool->sampleRate;
        }
    }
}

/** Only the owner frees shared slots; non-owner subscribers retain no resources. */
void NgTrackingBankDestroy(TNgTrackingBank *bank)
{
    if (!bank) {
        return;
    }
    if (bank->ownsPool) {
        DestroyPool(bank->pool);
    }
    free(bank);
}

/** Merge both strategies into the same total slot capacity and fixed worker budget. */
int NgTrackingBankLink(TNgTrackingBank *gps, TNgTrackingBank *galileo, TNgError *error)
{
    if (!gps || !galileo || gps->pool == galileo->pool) {
        return NG_OK;
    }
    if (gps->pool->config.channelCount != galileo->pool->config.channelCount ||
        gps->pool->config.gpsChannels != galileo->pool->config.gpsChannels ||
        gps->pool->config.galileoChannels != galileo->pool->config.galileoChannels ||
        gps->pool->config.beidouChannels != galileo->pool->config.beidouChannels ||
        gps->pool->config.autoPriority != galileo->pool->config.autoPriority) {
        return NgFail(error, "Both signal subscribers must share the receiver channel allocation");
    }
    const unsigned target = galileo->system;
    if (gps->pool->acquisition[target]) {
        return NgFail(error, "Duplicate signal subscriber");
    }
    if (NgAcquisitionLink(gps->pool->acquisition[gps->system], galileo->pool->acquisition[target],
                          error) != NG_OK) {
        return NG_ERROR;
    }
    gps->pool->captures[target] = galileo->pool->captures[target];
    gps->pool->acquisition[target] = galileo->pool->acquisition[target];
    DestroyPool(galileo->pool);
    galileo->pool = gps->pool;
    galileo->ownsPool = 0;
    return NG_OK;
}
