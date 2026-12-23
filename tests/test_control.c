/** @file test_control.c @brief Lifecycle, persistence and independent recording contracts. */
#include "ngene/control.h"
#include "fixtures.h"
#include "common/platform/platform.h"
#include "common/platform/files.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define NG_TEST_REMOVE_DIRECTORY _rmdir
#else
#include <unistd.h>
#define NG_TEST_REMOVE_DIRECTORY rmdir
#endif
#define CHECK(e)                                                                                   \
    do {                                                                                           \
        if (!(e)) {                                                                                \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #e);                                   \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

/**
 * @brief Verify wait state behaviour.
 *
 * @details
 * Test-only helper exercising the named contract with deterministic inputs. Caller owns
 * fixture/context storage; assertion failures abort the test.
 *
 * @param control Caller-owned controller fixture.
 * @param state Test parameter controlling this contract scenario.
 * @param recording Test parameter controlling this contract scenario.
 * @param snapshot Caller-owned storage reused for each poll.
 */
static void WaitState(TNgControl *control, TNgRunState state, TNgRecordState recording,
                      TNgControlStatus *snapshot)
{
    for (unsigned pollIndex = 0; pollIndex < 500; ++pollIndex) {
        NgControlSnapshot(control, snapshot);
        if (snapshot->state == state && snapshot->recordingState == recording &&
            snapshot->completedCommandId == snapshot->commandId) {
            return;
        }
        NgSleepMs(10);
    }
    fprintf(stderr, "Timeout: state=%d record=%d message=%s\n", snapshot->state,
            snapshot->recordingState, snapshot->message);
    exit(1);
}

/**
 * @brief Verify remove capture behaviour.
 *
 * @details
 * Test-only helper exercising the named contract with deterministic inputs. Caller owns
 * fixture/context storage; assertion failures abort the test.
 *
 * @param context Borrowed test fixture passed through the callback interface.
 * @param name Read-only test input; retained by the fixture owner.
 * @param bytes Test parameter controlling this contract scenario.
 */
static void RemoveCapture(void *context, const char *name, uint64_t bytes)
{
    char path[1024];
    (void)bytes;
    CHECK(snprintf(path, sizeof(path), "%s/%s", (const char *)context, name) < (int)sizeof(path));
    CHECK(remove(path) == 0);
}

/**
 * @brief Run the C contract test executable.
 *
 * @details
 * Assertions abort with a nonzero process status on contract failures. This executable is
 * development tooling, not receiver runtime.
 *
 * @return Zero if every contract assertion passes.
 */
int main(void)
{
    TNgConfig cfg;
    TNgConfig saved;
    TNgControl *c = NULL;
    TNgControlStatus s;
    TNgError error = {{0}};
    uint64_t revision;
    uint64_t id;
    uint64_t before;
    uint64_t bytes;
    unsigned k;
    unsigned char random[4];
    char directory[100];
    char path[sizeof(saved.replayPath)];
    char firstRecording[160];
    FILE *file;
    CHECK(NgRandomBytes(random, sizeof(random)) == 0);
    snprintf(directory, sizeof(directory), "ngene_control_test_%02x%02x%02x%02x", random[0],
             random[1], random[2], random[3]);
    NgConfigDefaults(&cfg);
    cfg.sampleRateHz = 2400000;
    cfg.windowSamples = 2400;
    cfg.runSeconds = 0;
    snprintf(cfg.replayPath, sizeof(cfg.replayPath), "%s_input.cs8", directory);
    CHECK(NgTestWriteTone(cfg.replayPath, 50000, cfg.sampleRateHz) == NG_OK);
    cfg.replayLoop = 1;
    cfg.replayRealtime = 1;
    cfg.tracking.pvtMethod = NG_PVT_FACTOR_GRAPH;
    cfg.tracking.pvtProcessNoise = (TNgPvtProcessNoise){0.0007, 1.5, 0.25};
    cfg.recordingEnabled = 0;
    strcpy(cfg.recordingPrefix, "test");
    CHECK(NgControlCreate(&cfg, directory, &c, &error) == NG_OK);
    NgControlSnapshot(c, &s);
    CHECK(s.analysis.config.spectrumEnabled == cfg.analysis.spectrumEnabled);
    CHECK(s.analysis.config.histogramEnabled == cfg.analysis.histogramEnabled);
    NgControlConfig(c, &saved, &revision);
    CHECK(revision == 1);
    const char *navigationFiles[] = {"navigation-cache.txt", "navigation-import.txt",
                                     ".navigation-import-fixture.tmp"};
    for (size_t fileIndex = 0; fileIndex < sizeof(navigationFiles) / sizeof(navigationFiles[0]);
         ++fileIndex) {
        snprintf(path, sizeof(path), "%s/%s", directory, navigationFiles[fileIndex]);
        file = fopen(path, "w");
        CHECK(file != NULL);
        fclose(file);
    }
    CHECK(NgControlClearNavigation(c, 0, &error) == NG_ERROR);
    CHECK(NgRegularFile(path, &bytes) == 0);
    CHECK(NgControlClearNavigation(c, revision, &error) == NG_OK);
    CHECK(NgControlClearNavigation(c, revision, &error) == NG_OK);
    for (size_t fileIndex = 0; fileIndex < sizeof(navigationFiles) / sizeof(navigationFiles[0]);
         ++fileIndex) {
        snprintf(path, sizeof(path), "%s/%s", directory, navigationFiles[fileIndex]);
        CHECK(NgRegularFile(path, &bytes) != 0);
    }
    CHECK(NgControlConfigure(c, &cfg, 0, &error) == NG_ERROR);
    CHECK(NgControlConfigure(c, &cfg, revision, &error) == NG_OK);
    NgControlConfig(c, &saved, &revision);
    CHECK(revision == 2);
    snprintf(path, sizeof(path), "%s/receiver.ini", directory);
    const int loadResult = NgConfigLoad(path, &saved, &error);
    if (loadResult != NG_OK) {
        fprintf(stderr, "Cannot reload saved controller profile: %s\n", error.message);
    }
    CHECK(loadResult == NG_OK);
    CHECK(saved.sampleRateHz == cfg.sampleRateHz && saved.runSeconds == 0);
    file = tmpfile();
    CHECK(file != NULL);
    CHECK(NgConfigWrite(file, &saved, &error) == NG_OK);
    rewind(file);
    CHECK(NgConfigRead(file, &saved, &error) == NG_OK);
    CHECK(saved.tracking.pvtMethod == NG_PVT_FACTOR_GRAPH);
    CHECK(saved.tracking.pvtProcessNoise.staticPositionDensity == 0.0007);
    CHECK(saved.tracking.pvtProcessNoise.dynamicAccelerationDensity == 1.5);
    CHECK(saved.tracking.pvtProcessNoise.graphAccelerationDensity == 0.25);
    fclose(file);
    CHECK(NgControlRequest(c, NG_CMD_START, revision - 1, &id, &error) == NG_ERROR);
    CHECK(NgControlRequest(c, NG_CMD_START, revision, &id, &error) == NG_OK);
    WaitState(c, NG_RUNNING, NG_REC_OFF, &s);
    CHECK(NgControlClearNavigation(c, revision, &error) == NG_ERROR);
    CHECK(NgControlRequest(c, NG_CMD_START, revision, &id, &error) == NG_ERROR);
    CHECK(NgControlRequest(c, NG_CMD_RECORD_START, revision, &id, &error) == NG_OK);
    WaitState(c, NG_RUNNING, NG_REC_ACTIVE, &s);
    /* Save a future receiver profile while capture keeps using its run configuration. */
    saved = cfg;
    saved.tracking.startMode = NG_START_ASSISTED;
    saved.analysis.histogramEnabled = !cfg.analysis.histogramEnabled;
    CHECK(NgControlConfigure(c, &saved, revision, &error) == NG_OK);
    CHECK(NgControlConfigure(c, &cfg, revision, &error) == NG_ERROR);
    NgControlConfig(c, &saved, &revision);
    CHECK(saved.tracking.startMode == NG_START_ASSISTED);
    CHECK(NgConfigLoad(path, &saved, &error) == NG_OK);
    CHECK(saved.tracking.startMode == NG_START_ASSISTED);
    NgControlSnapshot(c, &s);
    CHECK(s.state == NG_RUNNING && s.recordingState == NG_REC_ACTIVE);
    CHECK(s.analysis.config.histogramEnabled == cfg.analysis.histogramEnabled);
    for (k = 0; k < 300; ++k) {
        NgControlSnapshot(c, &s);
        if (s.recording.samples >= 3000) {
            break;
        }
        NgSleepMs(10);
    }
    CHECK(s.recording.samples >= 3000);
    strcpy(firstRecording, s.recordingName);
    CHECK(NgControlRequest(c, NG_CMD_RECORD_STOP, revision, &id, &error) == NG_OK);
    WaitState(c, NG_RUNNING, NG_REC_OFF, &s);
    before = s.receiver.processedSamples;
    CHECK(s.recording.samples > 0 && s.totalWrittenSamples == s.recording.samples);
    snprintf(path, sizeof(path), "%s/%s_000000.cs8", directory, firstRecording);
    CHECK(NgRegularFile(path, &bytes) == 0);
    CHECK(bytes == s.recording.samples * sizeof(TNgIq8));
    for (k = 0; k < 300; ++k) {
        NgControlSnapshot(c, &s);
        if (s.receiver.processedSamples > before + 10000) {
            break;
        }
        NgSleepMs(10);
    }
    CHECK(s.state == NG_RUNNING && s.receiver.processedSamples > before + 10000);
    CHECK(NgControlRequest(c, NG_CMD_RECORD_START, revision, &id, &error) == NG_OK);
    WaitState(c, NG_RUNNING, NG_REC_ACTIVE, &s);
    CHECK(strcmp(firstRecording, s.recordingName) != 0);
    CHECK(NgControlRequest(c, NG_CMD_STOP, revision, &id, &error) == NG_OK);
    WaitState(c, NG_STOPPED, NG_REC_OFF, &s);
    CHECK(s.commandOk);
    /* Restart GNSS with a saved profile while the same stream and recorder run. */
    CHECK(NgControlRequest(c, NG_CMD_RECEIVER_ON, revision, &id, &error) == NG_OK);
    WaitState(c, NG_RUNNING, NG_REC_OFF, &s);
    const uint64_t streamRunId = s.runId;
    CHECK(s.receiverActive && s.activeStartMode == NG_START_ASSISTED);
    CHECK(NgControlRequest(c, NG_CMD_RECORD_START, revision, &id, &error) == NG_OK);
    WaitState(c, NG_RUNNING, NG_REC_ACTIVE, &s);
    saved.tracking.startMode = NG_START_COLD;
    CHECK(NgControlConfigure(c, &saved, revision, &error) == NG_OK);
    NgControlConfig(c, &saved, &revision);
    NgControlSnapshot(c, &s);
    CHECK(s.activeStartMode == NG_START_ASSISTED && s.configuredStartMode == NG_START_COLD);
    CHECK(NgControlRequest(c, NG_CMD_RECEIVER_OFF, revision, &id, &error) == NG_OK);
    WaitState(c, NG_RUNNING, NG_REC_ACTIVE, &s);
    CHECK(!s.receiverActive && s.runId == streamRunId);
    CHECK(NgControlRequest(c, NG_CMD_RECORD_STOP, revision, &id, &error) == NG_OK);
    WaitState(c, NG_RUNNING, NG_REC_OFF, &s);
    const uint64_t streamSamples = s.receiver.processedSamples;
    CHECK(NgControlRequest(c, NG_CMD_RECEIVER_ON, revision, &id, &error) == NG_OK);
    WaitState(c, NG_RUNNING, NG_REC_OFF, &s);
    CHECK(s.receiverActive && s.activeStartMode == NG_START_COLD && s.runId == streamRunId);
    CHECK(s.receiver.processedSamples >= streamSamples);
    CHECK(NgControlRequest(c, NG_CMD_STOP, revision, &id, &error) == NG_OK);
    WaitState(c, NG_STOPPED, NG_REC_OFF, &s);
    /* Immediate cancellation is legal before or during frontend startup. */
    for (k = 0; k < 8; ++k) {
        CHECK(NgControlRequest(c, NG_CMD_START, revision, &id, &error) == NG_OK);
        CHECK(NgControlRequest(c, NG_CMD_STOP, revision, &id, &error) == NG_OK);
        WaitState(c, NG_STOPPED, NG_REC_OFF, &s);
    }
    cfg.replaySampleLimit = 3500;
    cfg.replayLoop = 0;
    cfg.recordingEnabled = 1;
    CHECK(NgControlConfigure(c, &cfg, revision, &error) == NG_OK);
    NgControlConfig(c, &saved, &revision);
    CHECK(NgControlRequest(c, NG_CMD_START, revision, &id, &error) == NG_OK);
    WaitState(c, NG_STOPPED, NG_REC_OFF, &s);
    CHECK(s.commandOk && s.receiver.processedSamples == 3500 && s.recording.samples == 3500);
    /* A failure after native startup must release the common worker and allow
     * another Start. Invalid Q11 exercises the live conversion failure path,
     * rather than only a missing file rejected before the worker starts. */
    snprintf(path, sizeof(path), "%s/invalid.sc16q11", directory);
    file = fopen(path, "wb");
    {
        const unsigned char invalidQ11[4] = {0, 8, 0, 0}; /* I=2048, outside Q11. */
        CHECK(file != NULL && fwrite(invalidQ11, 1, 4, file) == 4 && fclose(file) == 0);
    }
    saved = cfg;
    saved.recordingEnabled = 0;
    saved.replayFormat = NG_FORMAT_SC16_Q11;
    snprintf(saved.replayPath, sizeof(saved.replayPath), "%s", path);
    CHECK(NgControlConfigure(c, &saved, revision, &error) == NG_OK);
    NgControlConfig(c, &saved, &revision);
    for (k = 0; k < 2; ++k) {
        CHECK(NgControlRequest(c, NG_CMD_START, revision, &id, &error) == NG_OK);
        WaitState(c, NG_FAILED, NG_REC_OFF, &s);
        CHECK(!s.commandOk && strstr(s.message, "conversion") != NULL);
    }
    cfg.recordingEnabled = 0;
    CHECK(NgControlConfigure(c, &cfg, revision, &error) == NG_OK);
    NgControlConfig(c, &saved, &revision);
    CHECK(NgControlRequest(c, NG_CMD_START, revision, &id, &error) == NG_OK);
    WaitState(c, NG_STOPPED, NG_REC_OFF, &s);
    CHECK(s.commandOk && s.receiver.processedSamples == 3500);
    /* Runtime switches also need authoritative metadata while the worker is absent. */
    NgControlConfig(c, &saved, &revision);
    saved.analysis.spectrumEnabled = 0;
    CHECK(NgControlAnalysisConfigure(c, &saved.analysis, revision, &error) == NG_OK);
    NgControlSnapshot(c, &s);
    CHECK(s.analysis.config.spectrumEnabled == 0 && s.analysis.sequence == 0);
    saved.analysis.spectrumEnabled = 1;
    CHECK(NgControlAnalysisConfigure(c, &saved.analysis, s.revision, &error) == NG_OK);
    NgControlSnapshot(c, &s);
    CHECK(s.analysis.config.spectrumEnabled == 1 && s.analysis.sequence == 0);
    NgControlDestroy(c);
    CHECK(remove(cfg.replayPath) == 0);
    CHECK(NgDirectoryFiles(directory, RemoveCapture, directory) == 0);
    CHECK(NG_TEST_REMOVE_DIRECTORY(directory) == 0);
    puts("Controller lifecycle, revision guard, recording and EOF: PASS");
    return 0;
}
