#include "ngene/frontend.h"
#include "ngene/capture.h"
#include "ngene/receiver.h"
#include "ngene/conditioning.h"
#include "common/frontend/sige.h"
#include "common/platform/platform.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x);                                        \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

static void Conversion(void)
{
    unsigned char raw[131076], out[131076];
    TNgIqView in = {0}, view = {0};
    size_t n, k;
    unsigned f, t;
    const TNgSampleFormat formats[] = {NG_FORMAT_CI8, NG_FORMAT_CU8, NG_FORMAT_SC16_Q11,
                                       NG_FORMAT_CI16};
    in.samples = (const TNgIq8 *)(const void *)raw;
    for (f = 0; f < 4; f++) {
        for (t = 0; t < 2; t++) {
            for (n = 1; n <= 32769; n = n < 65 ? n + 1 : n + 997) {
                int limit = formats[f] == NG_FORMAT_CI16       ? 32768
                            : formats[f] == NG_FORMAT_SC16_Q11 ? 2048
                                                               : 128;
                TNgSampleFormat target = t ? NG_FORMAT_CI16 : NG_FORMAT_CI8;
                in.format = formats[f];
                in.meta.count = n;
                for (k = 0; k < 2 * n; k++) {
                    NgIqStore(raw, in.format, k / 2, (unsigned)(k % 2),
                              (int)(k * 271u % (unsigned)(2 * limit)) - limit);
                }
                CHECK(NgIqConvert(out, target, &in) == NG_OK);
                view.samples = (const TNgIq8 *)(const void *)out;
                view.format = target;
                for (k = 0; k < 2 * n; k++) {
                    int x = NgIqComponent(&in, k / 2, (unsigned)(k % 2)), expected = x;
                    if (target == NG_FORMAT_CI16 && in.format != NG_FORMAT_CI16) {
                        expected *= in.format == NG_FORMAT_SC16_Q11 ? 16 : 256;
                    }
                    if (target == NG_FORMAT_CI8 && NgSampleBytes(in.format) == 4) {
                        int divisor = in.format == NG_FORMAT_SC16_Q11 ? 16 : 256,
                            half = divisor / 2;
                        expected = x >= 0 ? (x + half) / divisor : -((-x + half) / divisor);
                        if (expected > 127) {
                            expected = 127;
                        }
                        if (expected < -128) {
                            expected = -128;
                        }
                    }
                    CHECK(NgIqComponent(&view, k / 2, (unsigned)(k % 2)) == expected);
                }
            }
        }
    }
    in.format = NG_FORMAT_SC16_Q11;
    in.meta.count = 17;
    memset(raw, 0, sizeof(raw));
    NgIqStore(raw, NG_FORMAT_SC16_Q11, 0, 0, 2048);
    CHECK(NgIqConvert(out, NG_FORMAT_CI16, &in) == NG_ERROR);
    CHECK(NgIqConvert(out, NG_FORMAT_CI8, &in) == NG_ERROR);
    /* Slot alignment must survive odd-sized windows and head/tail wrap. */
    {
        TNgRing *ring;
        TNgError error = {{0}};
        in.format = NG_FORMAT_CU8;
        in.meta.count = 17;
        CHECK(NgRingCreateFormat(3, 17, NG_FORMAT_CI16, &ring, &error) == NG_OK);
        for (k = 0; k < 30; k++) {
            in.meta.firstSample = k * 17;
            CHECK(NgRingPushConverted(ring, &in) == NG_OK);
            CHECK(NgRingAcquire(ring, &view, 0) == NG_OK);
            CHECK(((uintptr_t)view.samples & 63u) == 0);
            CHECK(view.meta.firstSample == in.meta.firstSample);
            NgRingRelease(ring);
        }
        NgRingDestroy(ring);
    }
}

static void Decoder(void)
{
    unsigned char raw[2050];
    TNgIq8 iq[1025];
    size_t split, k, n, total;
    TNgSigeDecoder state;
    for (k = 0; k < sizeof(raw); k++) {
        raw[k] = (unsigned char)((k % 2 ? 0 : 2) | (k / 2 % 2));
    }
    for (split = 1; split < sizeof(raw); split++) {
        memset(&state, 0, sizeof(state));
        CHECK(NgSigeDecode(&state, raw, split, iq, 1025, &n) == NG_OK);
        total = n;
        CHECK(NgSigeDecode(&state, raw + split, sizeof(raw) - split, iq + total, 1025 - total,
                           &n) == NG_OK);
        total += n;
        CHECK(total == 1025 && !state.pending);
        for (k = 0; k < total; k++) {
            CHECK(iq[k].i == (k % 2 ? -1 : 1) && iq[k].q == (k % 2 ? -1 : 1));
        }
    }
    memset(&state, 0, sizeof(state));
    CHECK(NgSigeDecode(&state, raw + 1, 17, iq, 1025, &n) == NG_OK && state.gap && n == 8);
    memset(&state, 0, sizeof(state));
    raw[9] |= 2;
    CHECK(NgSigeDecode(&state, raw, 32, iq, 1025, &n) == NG_ERROR);
}

typedef struct {
    unsigned n, limit;
    int started, stopped;
    unsigned char samples[34];
} Fake;

static int Start(void *c, TNgError *e)
{
    Fake *s = c;
    (void)e;
    s->started = 1;
    return NG_OK;
}

static int Acquire(void *c, TNgIqView *v, unsigned timeout, TNgError *e)
{
    Fake *s = c;
    unsigned k;
    (void)timeout;
    (void)e;
    if (s->n == s->limit) {
        return NG_END;
    }
    for (k = 0; k < 34; k++) {
        s->samples[k] = (unsigned char)(k + s->n);
    }
    memset(v, 0, sizeof(*v));
    v->samples = (const TNgIq8 *)(const void *)s->samples;
    v->format = NG_FORMAT_CU8;
    v->meta.count = 17;
    v->meta.firstSample = s->n * 17;
    v->meta.hardwareTimestamp = 1000 + s->n * 17;
    v->meta.flags = NG_BLOCK_HARDWARE_TIME;
    if (s->n == 3) {
        v->meta.flags |= NG_BLOCK_GAP;
        v->meta.missingKnown = 0;
    }
    ++s->n;
    return NG_OK;
}

static void Release(void *c)
{
    (void)c;
}

static int Stop(void *c, TNgError *e)
{
    Fake *s = c;
    (void)e;
    s->stopped = 1;
    return NG_OK;
}

static void Stats(void *c, TNgFrontendStats *v)
{
    Fake *s = c;
    memset(v, 0, sizeof(*v));
    v->receivedSamples = s->n * 17;
    v->ingress.overflowEvents = 7;
    v->ingressAvailable = 1;
    v->ingress.capacityBlocks = 13;
    v->ingress.highWaterBlocks = 9;
    v->droppedSamples = 21;
}

static void Destroy(void *c)
{
    (void)c;
}

static const TNgFrontendOps ops = {Start, Acquire, Release, Stop, Stats, Destroy};

static void WorkerTest(TNgSampleFormat target, int overflow)
{
    Fake fake = {0};
    TNgConfig config;
    TNgFrontend source = {0};
    TNgIqView view;
    TNgError error = {{0}};
    unsigned n = 0;
    int rc;
    NgConfigDefaults(&config);
    config.windowSamples = 17;
    if (overflow == 3) {
        config.frontend = NG_FRONTEND_HACKRF;
    }
    config.ingressBlocks = 2;
    config.streamFormat = target;
    fake.limit = overflow == 1 ? 100 : 8;
    source.ops = &ops;
    source.context = &fake;
    source.info.format = NG_FORMAT_CU8;
    source.info.sampleRateHz = 100000;
    source.info.sourceName = overflow ? "fixture" : "file";
    CHECK(NgFrontendCommon(&config, &source, &error) == NG_OK);
    CHECK(source.info.format == target && source.info.nativeFormat == NG_FORMAT_CU8);
    CHECK(source.ops->start(source.context, &error) == NG_OK);
    if (overflow) {
        /* Mode 2 is a finite transport burst followed by a brief scheduling
         * delay, not a stalled consumer. It must drain without losing data. */
        NgSleepMs(overflow == 1 ? 120 : 5);
    }
    while ((rc = source.ops->acquire(source.context, &view, 100, &error)) == NG_OK ||
           rc == NG_TIMEOUT) {
        if (rc == NG_TIMEOUT) {
            continue;
        }
        CHECK(((uintptr_t)view.samples & 63u) == 0);
        CHECK(view.meta.firstSample == n * 17 && view.meta.hardwareTimestamp == 1000 + n * 17);
        CHECK(NgIqComponent(&view, 0, 0) == ((int)n - 128) * (target == NG_FORMAT_CI16 ? 256 : 1));
        if (n == 3) {
            CHECK((view.meta.flags & NG_BLOCK_GAP) && !view.meta.missingKnown);
        }
        ++n;
        source.ops->release(source.context);
    }
    if (overflow == 3) {
        TNgFrontendStats stats;
        CHECK(rc == NG_ERROR && n == 3);
        CHECK(strstr(error.message, "RF continuity lost at pair 51") != NULL);
        source.ops->stats(source.context, &stats);
        CHECK(stats.ingress.overflowEvents == 7 && stats.droppedSamples == 21);
        CHECK(stats.nativeIngressAvailable && stats.commonIngressAvailable);
        CHECK(stats.nativeIngress.capacityBlocks == 13 && stats.nativeIngress.highWaterBlocks == 9);
        CHECK(stats.nativeIngress.overflowEvents == 7 && stats.nativeDroppedSamples == 21);
        CHECK(stats.commonIngress.capacityBlocks == 2 && stats.commonIngress.overflowEvents == 0);
        CHECK(stats.commonDroppedSamples == 0);
        CHECK(source.ops->stop(source.context, &error) == NG_ERROR && fake.stopped);
        NgFrontendDestroy(&source);
        return;
    }
    CHECK(rc == (overflow == 1 ? NG_ERROR : NG_END));
    if (overflow != 1) {
        CHECK(n == 8);
    }
    CHECK(source.ops->stop(source.context, &error) == (overflow == 1 ? NG_ERROR : NG_OK) &&
          fake.stopped);
    NgFrontendDestroy(&source);
}

/** @brief Script two accepted blocks, a full-ring burst and two recovery blocks. */
typedef struct {
    const TNgBlockMeta *blocks; /**< Immutable scripted metadata. */
    size_t blockCount;          /**< Number of scripted blocks. */
    size_t recoveryIndex;       /**< First block after the consumer frees space. */
    size_t nextBlock;           /**< Index owned by the native reader. */
    TNgAtomicInt ready;         /**< The full-ring burst has been consumed by the worker. */
    TNgAtomicInt proceed;       /**< The consumer has released both accepted blocks. */
    TNgIq8 samples[17];         /**< Immutable payload for every block. */
} TNgGapFixture;

/** @brief Wait for a fixture phase with a deadline to expose deadlocks. */
static void WaitForGapFixture(TNgAtomicInt *flag)
{
    double deadline = NgMonotonicSeconds() + 5.0;
    while (!NgAtomicGet(flag)) {
        CHECK(NgMonotonicSeconds() < deadline);
        NgSleepMs(1);
    }
}

/** @brief Return a scripted view, pausing immediately before recovery. */
static int AcquireGapFixture(void *context, TNgIqView *view, unsigned timeoutMs, TNgError *error)
{
    TNgGapFixture *fixture = context;
    size_t blockIndex = fixture->nextBlock;
    (void)timeoutMs;
    (void)error;
    if (blockIndex == fixture->recoveryIndex) {
        NgAtomicSet(&fixture->ready, 1);
        WaitForGapFixture(&fixture->proceed);
    }
    if (blockIndex == fixture->blockCount) {
        return NG_END;
    }
    ++fixture->nextBlock;
    view->samples = fixture->samples;
    view->format = NG_FORMAT_CI8;
    view->meta = fixture->blocks[blockIndex];
    view->meta.count = 17;
    return NG_OK;
}

/** @brief This fixture owns no transport resources. */
static int StartGapFixture(void *context, TNgError *error)
{
    (void)context;
    (void)error;
    return NG_OK;
}

/** @brief Continuity cases at the common ring boundary. */
typedef enum {
    NG_TEST_SOFTWARE_DROP,
    NG_TEST_UNKNOWN_GAP,
    NG_TEST_KNOWN_GAP,
    NG_TEST_CONSECUTIVE_GAPS,
    NG_TEST_NEW_EPOCH,
    NG_TEST_GAP_OVERFLOW,
    NG_TEST_INDEX_JUMP,
    NG_TEST_GAP_CASES
} TNgGapCase;

/** @brief Check the loss report independently of the software discard counter. */
static void CommonGapTest(TNgGapCase scenario)
{
    static const TNgFrontendOps operations = {
        StartGapFixture, AcquireGapFixture, Release, StartGapFixture, NULL, Destroy};
    TNgBlockMeta blocks[6] = {{0}};
    TNgGapFixture fixture = {0};
    TNgConfig config;
    TNgFrontend source = {0};
    TNgIqView view = {0};
    TNgError error = {{0}};
    TNgFrontendStats stats = {0};
    size_t dropCount =
        scenario == NG_TEST_CONSECUTIVE_GAPS || scenario == NG_TEST_NEW_EPOCH ? 2 : 1;
    uint64_t expectedMissing = 17;
    int expectedKnown = 1;

    fixture.blocks = blocks;
    fixture.recoveryIndex = 2 + dropCount;
    fixture.blockCount = fixture.recoveryIndex + 2;
    for (size_t blockIndex = 0; blockIndex < fixture.blockCount; ++blockIndex) {
        blocks[blockIndex].firstSample = 17 * blockIndex;
    }
    if (scenario == NG_TEST_UNKNOWN_GAP || scenario == NG_TEST_KNOWN_GAP ||
        scenario == NG_TEST_CONSECUTIVE_GAPS || scenario == NG_TEST_GAP_OVERFLOW) {
        blocks[2].flags = NG_BLOCK_GAP;
        blocks[2].missingKnown = scenario != NG_TEST_UNKNOWN_GAP;
        blocks[2].missingBefore = scenario == NG_TEST_GAP_OVERFLOW  ? UINT64_MAX
                                  : scenario == NG_TEST_UNKNOWN_GAP ? 0
                                                                    : 5;
    }
    if (scenario == NG_TEST_UNKNOWN_GAP || scenario == NG_TEST_NEW_EPOCH) {
        expectedKnown = 0;
        expectedMissing = 0;
    }
    if (scenario == NG_TEST_KNOWN_GAP || scenario == NG_TEST_CONSECUTIVE_GAPS ||
        scenario == NG_TEST_INDEX_JUMP) {
        for (size_t blockIndex = 2; blockIndex < fixture.blockCount; ++blockIndex) {
            blocks[blockIndex].firstSample += 5;
        }
        expectedMissing = 5 + 17 * dropCount;
    }
    if (scenario == NG_TEST_CONSECUTIVE_GAPS) {
        blocks[3].flags = NG_BLOCK_GAP;
        blocks[3].missingKnown = 1;
        blocks[3].missingBefore = 7;
        blocks[4].flags = NG_BLOCK_GAP | NG_BLOCK_HARDWARE_TIME;
        blocks[4].missingKnown = 1;
        blocks[4].missingBefore = 3;
        blocks[4].hardwareTimestamp = 900;
        blocks[3].firstSample += 7;
        blocks[4].firstSample += 10;
        blocks[5].firstSample += 10;
        expectedMissing += 10;
    }
    if (scenario == NG_TEST_NEW_EPOCH) {
        for (size_t blockIndex = 3; blockIndex < fixture.blockCount; ++blockIndex) {
            blocks[blockIndex].epoch = 1;
            blocks[blockIndex].firstSample = 17 * (blockIndex - 3);
        }
    }

    NgConfigDefaults(&config);
    config.frontend = NG_FRONTEND_HACKRF;
    config.windowSamples = 17;
    config.ingressBlocks = 2;
    config.overflowPolicy = NG_OVERFLOW_DROP_NEWEST;
    source.ops = &operations;
    source.context = &fixture;
    source.info.format = NG_FORMAT_CI8;
    source.info.sampleRateHz = 4000000;
    source.info.sourceName = "gap fixture";
    CHECK(NgFrontendCommon(&config, &source, &error) == NG_OK);
    CHECK(source.ops->start(source.context, &error) == NG_OK);

    if (scenario != NG_TEST_GAP_OVERFLOW) {
        WaitForGapFixture(&fixture.ready);
    }
    for (size_t blockIndex = 0; blockIndex < 2; ++blockIndex) {
        /* The overflow case must also fill the ring before the third acquire. */
        if (scenario == NG_TEST_GAP_OVERFLOW && blockIndex == 0) {
            double deadline = NgMonotonicSeconds() + 5.0;
            do {
                source.ops->stats(source.context, &stats);
                CHECK(NgMonotonicSeconds() < deadline);
                if (stats.ingress.overflowEvents == 0) {
                    NgSleepMs(1);
                }
            } while (stats.ingress.overflowEvents == 0);
        }
        CHECK(source.ops->acquire(source.context, &view, 1000, &error) == NG_OK);
        CHECK(view.meta.firstSample == 17 * blockIndex);
        source.ops->release(source.context);
    }
    NgAtomicSet(&fixture.proceed, 1);
    if (scenario == NG_TEST_GAP_OVERFLOW) {
        CHECK(source.ops->acquire(source.context, &view, 1000, &error) == NG_ERROR);
        CHECK(strstr(error.message, "Common stream gap overflow") != NULL);
        CHECK(source.ops->stop(source.context, &error) == NG_ERROR);
    } else {
        const TNgBlockMeta *recovery = &blocks[fixture.recoveryIndex];
        CHECK(source.ops->acquire(source.context, &view, 1000, &error) == NG_OK);
        CHECK(view.meta.firstSample == recovery->firstSample && view.meta.epoch == recovery->epoch);
        CHECK(view.meta.flags == (recovery->flags | NG_BLOCK_GAP));
        CHECK(view.meta.hardwareTimestamp == recovery->hardwareTimestamp);
        CHECK(view.meta.missingKnown == expectedKnown &&
              view.meta.missingBefore == expectedMissing);
        source.ops->release(source.context);
        CHECK(source.ops->acquire(source.context, &view, 1000, &error) == NG_OK);
        CHECK(view.meta.flags == 0 && view.meta.missingBefore == 0 && !view.meta.missingKnown);
        source.ops->release(source.context);
        CHECK(source.ops->acquire(source.context, &view, 1000, &error) == NG_END);
        CHECK(source.ops->stop(source.context, &error) == NG_OK);
    }
    source.ops->stats(source.context, &stats);
    CHECK(stats.droppedSamples == 17 * dropCount && stats.ingress.overflowEvents == dropCount);
    CHECK(!stats.nativeIngressAvailable && stats.nativeDroppedSamples == 0);
    CHECK(stats.commonIngressAvailable && stats.commonIngress.overflowEvents == dropCount);
    CHECK(stats.commonDroppedSamples == 17 * dropCount && stats.commonIngress.pendingSamples == 0);
    NgFrontendDestroy(&source);
}

static void Recording(void)
{
    char prefix[64];
    char input[sizeof(prefix) + sizeof(".input")];
    char recorded[sizeof(prefix) + sizeof("_000000.ci16")];
    char path[sizeof(recorded) + sizeof(".meta.ini")];
    unsigned char raw[52], actual[52];
    TNgConfig config, replay;
    TNgFrontend source;
    TNgError error = {{0}};
    TNgReceiverStats stats;
    TNgCaptureMetadata metadata;
    TNgConditioner bypass = NgConditionerBypass();
    FILE *file;
    unsigned k;
    NgConfigDefaults(&config);
    snprintf(prefix, sizeof(prefix), "ngene_common_%llu",
             (unsigned long long)(NgMonotonicSeconds() * 1000000));
    snprintf(config.recordingPrefix, sizeof(config.recordingPrefix), "%s", prefix);
    snprintf(input, sizeof(input), "%s.input", prefix);
    for (k = 0; k < 26; k++) {
        NgIqStore(raw, NG_FORMAT_SC16_Q11, k / 2, k % 2, (int)k * 157 - 2048);
    }
    file = fopen(input, "wb");
    CHECK(file && fwrite(raw, 4, 13, file) == 13 && fclose(file) == 0);
    snprintf(config.replayPath, sizeof(config.replayPath), "%s", input);
    config.replayFormat = NG_FORMAT_SC16_Q11;
    config.windowSamples = 7;
    config.recordingEnabled = 1;
    config.replayRealtime = 0;
    CHECK(NgFrontendOpen(&config, &source, &error) == NG_OK &&
          source.info.format == NG_FORMAT_CI16);
    CHECK(NgReceiverRun(&config, &source, &bypass, NULL, 0, NULL, NULL, &stats, &error) == NG_OK);
    NgFrontendDestroy(&source);
    snprintf(recorded, sizeof(recorded), "%s_000000.ci16", prefix);
    file = fopen(recorded, "rb");
    CHECK(file && fread(actual, 4, 13, file) == 13 && fclose(file) == 0);
    {
        TNgIqView view = {0};
        view.samples = (const TNgIq8 *)(const void *)actual;
        view.format = NG_FORMAT_CI16;
        for (k = 0; k < 26; k++) {
            CHECK(NgIqComponent(&view, k / 2, k % 2) == ((int)k * 157 - 2048) * 16);
        }
    }
    NgConfigDefaults(&replay);
    CHECK(NgReplayConfigure(recorded, &replay, &metadata, &error) == NG_OK);
    CHECK(replay.replayFormat == NG_FORMAT_CI16 && metadata.samples == 13 && metadata.complete &&
          metadata.sourceAdcBits == 12);
    CHECK(NgFrontendOpen(&replay, &source, &error) == NG_OK && source.info.adcBits == 12);
    NgFrontendDestroy(&source);
    CHECK(remove(input) == 0 && remove(recorded) == 0);
    snprintf(path, sizeof(path), "%s.meta.ini", recorded);
    CHECK(remove(path) == 0);
    snprintf(path, sizeof(path), "%s.meta.ini", prefix);
    {
        char line[256];
        int foundCommon = 0;
        file = fopen(path, "r");
        CHECK(file);
        while (fgets(line, sizeof(line), file)) {
            CHECK(strstr(line, "source_native_dropped_samples=") == NULL);
            if (strcmp(line, "source_common_dropped_samples=0\n") == 0) {
                foundCommon = 1;
            }
        }
        CHECK(fclose(file) == 0 && foundCommon);
    }
    CHECK(remove(path) == 0);
    snprintf(path, sizeof(path), "%s.index.csv", prefix);
    CHECK(remove(path) == 0);
}

int main(void)
{
    TNgConfig config;
    TNgError error = {{0}};
    Conversion();
    Decoder();
    WorkerTest(NG_FORMAT_CI8, 0);
    WorkerTest(NG_FORMAT_CI16, 0);
    WorkerTest(NG_FORMAT_CI8, 1);
    WorkerTest(NG_FORMAT_CI8, 2);
    WorkerTest(NG_FORMAT_CI16, 2);
    WorkerTest(NG_FORMAT_CI8, 3);
    for (TNgGapCase scenario = NG_TEST_SOFTWARE_DROP; scenario < NG_TEST_GAP_CASES; ++scenario) {
        CommonGapTest(scenario);
    }
    Recording();
    NgConfigDefaults(&config);
    NgConfigSige(&config);
    CHECK(NgConfigValidate(&config, &error) == NG_OK);
    config.sampleRateHz++;
    CHECK(NgConfigValidate(&config, &error) == NG_ERROR);
    puts("PASS: all common format conversions/tails, aligned ring wrap, native SiGe marker splits, "
         "worker lifetime/backpressure/overflow and immutable hardware profile.");
    return 0;
}
