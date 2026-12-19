// Editor environment preparation: cancelling a cook from the activity bar
// (running and queued), the cancelled cook staying cancelled until its
// settings change or the user retries, a DDC cook shared by several requests
// stopping only when all of them stop, and the batched convolution loop
// producing the same bytes as the serial one.
#include "assets/environment/AssetEnvironmentPreparationService.h"
#include "assets/environment/EnvironmentConvolution.h"
#include "core/tasks/TaskSystem.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

    using namespace Iridium;
    using namespace std::chrono_literals;

    Tasks::TaskSystem* testTasks = nullptr;

    #define CHECK(condition) \
        do { \
            if (!(condition)) { \
                std::cerr << "  check failed: " #condition \
                    " (line " << __LINE__ << ")\n"; \
                return false; \
            } \
        } while (false)

    struct TemporaryDirectory {
        std::filesystem::path path =
            std::filesystem::temp_directory_path() /
            ("iridium-environment-preparation-" + createAssetGuidV7().toString());

        TemporaryDirectory() { std::filesystem::create_directories(path); }
        ~TemporaryDirectory() {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    };

    CookTarget editorTarget() {
        return {
            .platform = "windows-x64",
            .profile = "editor",
            .qualityPolicy = "reference",
            .artifactContainerVersion = kCookedArtifactContainerVersion,
            .materialSchemaVersion = 2,
        };
    }

    // A small flat (uncompressed) Radiance RGBE image.
    void writeHdr(const std::filesystem::path& path) {
        constexpr int Width = 64;
        constexpr int Height = 32;
        std::ofstream out(path, std::ios::binary);
        out << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y " << Height
            << " +X " << Width << "\n";
        for (int y = 0; y < Height; ++y) {
            for (int x = 0; x < Width; ++x) {
                const unsigned char pixel[4]{
                    static_cast<unsigned char>(64 + 2 * x),
                    static_cast<unsigned char>(96 + 3 * y),
                    static_cast<unsigned char>(128 + x + y),
                    static_cast<unsigned char>(128 + (x == 20 && y == 8 ? 6 : 0)),
                };
                out.write(reinterpret_cast<const char*>(pixel), 4);
            }
        }
    }

    // `slow` is large enough to still be cooking when the test cancels it;
    // the fast recipe finishes in well under a second.
    void writeMetadata(const std::filesystem::path& path, AssetGuid guid, bool slow) {
        const std::string size = slow ? "512" : "32";
        const std::string samples = slow ? "4096" : "16";
        std::ofstream out(path, std::ios::binary);
        out << "{\n  \"schemaVersion\": 1,\n  \"assetGuid\": \"" << guid.toString()
            << "\",\n  \"assetType\": \"iridium.environment\",\n"
               "  \"importer\": { \"id\": \"iridium.environment.hdri\", \"version\": 3 },\n"
               "  \"settings\": {\n    \"schemaVersion\": 1,\n    \"values\": {\n"
               "      \"brdf_lut_size\": 32,\n      \"brdf_samples\": " << samples
            << ",\n      \"irradiance_size\": 32,\n      \"prefiltered_samples\": "
            << samples << ",\n      \"prefiltered_size\": " << size
            << ",\n      \"radiance_scale\": 1.0,\n      \"radiance_size\": " << size
            << ",\n      \"source_primaries\": \"linear_rec709_d65\"\n    }\n  },\n"
               "  \"subassets\": [],\n  \"tags\": []\n}\n";
    }

    struct Fixture {
        TemporaryDirectory temporary;
        AssetActivityTracker activity;
        std::shared_ptr<LocalDerivedDataCache> cache =
            std::make_shared<LocalDerivedDataCache>(temporary.path / "ddc", *testTasks);
        AssetEnvironmentPreparationService service{
            *testTasks, temporary.path, cache, editorTarget() };

        Fixture() { service.setActivityTracker(&activity); }

        AssetCatalogRecord add(const std::string& name, bool slow) {
            const AssetGuid guid = createAssetGuidV7();
            writeHdr(temporary.path / name);
            writeMetadata(temporary.path / (name + ".iridium.meta"), guid, slow);
            return AssetCatalogRecord{
                .guid = guid,
                .assetType = "iridium.environment",
                .assetRoot = "project",
                .sourcePath = name,
                .metadataPath = name + ".iridium.meta",
                .status = AssetCatalogStatus::Ready,
            };
        }

        std::vector<PreparedCatalogEnvironment> waitForResults(size_t count = 1) {
            std::vector<PreparedCatalogEnvironment> results;
            const auto deadline = std::chrono::steady_clock::now() + 120s;
            while (results.size() < count &&
                std::chrono::steady_clock::now() < deadline) {
                for (PreparedCatalogEnvironment& result : service.takeResults()) {
                    results.push_back(std::move(result));
                }
                std::this_thread::sleep_for(1ms);
            }
            return results;
        }

        // The id of the environment cook once its convolution is running.
        uint64_t waitForRunningCook(const AssetCatalogRecord& record) {
            const auto deadline = std::chrono::steady_clock::now() + 60s;
            while (std::chrono::steady_clock::now() < deadline) {
                for (const AssetActivity& running : activity.snapshot().running) {
                    if (running.kind == AssetActivityKind::EnvironmentCook &&
                        running.sourcePath == record.sourcePath &&
                        running.cancellable && running.stage == "importer") {
                        return running.id;
                    }
                }
                std::this_thread::sleep_for(1ms);
            }
            return 0;
        }
    };

    bool cancelsRunningCookAndStaysCancelled() {
        Fixture fixture;
        const AssetCatalogRecord record = fixture.add("sky.hdr", true);
        CHECK(fixture.service.request(record));
        const uint64_t id = fixture.waitForRunningCook(record);
        CHECK(id != 0);
        // Let the convolution get into its long loops.
        std::this_thread::sleep_for(200ms);

        const auto cancelledAt = std::chrono::steady_clock::now();
        CHECK(fixture.activity.requestCancel(id));
        const std::vector<PreparedCatalogEnvironment> results = fixture.waitForResults();
        const double latencyMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - cancelledAt).count();
        std::cout << "  cancel latency " << latencyMs << " ms\n";
        CHECK(results.size() == 1);
        CHECK(results[0].assetGuid == record.guid);
        CHECK(results[0].cancelled && !results[0].succeeded);
        CHECK(!results[0].artifact && !results[0].product);
        CHECK(results[0].diagnostic.find("cancelled") != std::string::npos);
        // The slow recipe needs minutes of CPU; the stop must not wait for it.
        CHECK(latencyMs < 10'000.0);

        {
            const AssetActivitySnapshot snapshot = fixture.activity.snapshot();
            CHECK(snapshot.running.empty() && snapshot.queued.empty());
            CHECK(snapshot.recent.size() == 1);
            CHECK(snapshot.recent[0].state == AssetActivityState::Cancelled);
            CHECK(snapshot.recent[0].retryable);
        }

        // The same cook does not start again, however often the scene asks.
        CHECK(!fixture.service.pending(record.guid));
        CHECK(fixture.service.cancelled(record.guid));
        CHECK(!fixture.service.request(record));
        std::this_thread::sleep_for(600ms);   // past the file-time recheck interval
        CHECK(!fixture.service.request(record));
        CHECK(fixture.service.takeResults().empty());
        CHECK(fixture.activity.snapshot().running.empty());

        // Lowering the quality (a changed sidecar) lifts the cancellation.
        writeMetadata(fixture.temporary.path / record.metadataPath, record.guid, false);
        std::this_thread::sleep_for(600ms);
        CHECK(fixture.service.request(record));
        CHECK(!fixture.service.cancelled(record.guid));
        const std::vector<PreparedCatalogEnvironment> cooked = fixture.waitForResults();
        CHECK(cooked.size() == 1);
        CHECK(cooked[0].succeeded && !cooked[0].cancelled);
        CHECK(cooked[0].artifact && cooked[0].product);
        return true;
    }

    bool retryLiftsCancellation() {
        Fixture fixture;
        const AssetCatalogRecord record = fixture.add("sky.hdr", true);
        CHECK(fixture.service.request(record));
        const uint64_t id = fixture.waitForRunningCook(record);
        CHECK(id != 0);
        // The service API cancels like the activity bar does.
        CHECK(fixture.service.cancel(record.guid));
        std::vector<PreparedCatalogEnvironment> results = fixture.waitForResults();
        CHECK(results.size() == 1 && results[0].cancelled);
        CHECK(!fixture.service.cancel(record.guid));   // nothing pending now
        CHECK(!fixture.service.request(record));

        CHECK(fixture.activity.requestRetry(id));
        CHECK(!fixture.service.cancelled(record.guid));
        CHECK(fixture.service.request(record));
        // The retried cook is the same slow one: cancel it again to finish.
        const uint64_t retried = fixture.waitForRunningCook(record);
        CHECK(retried != 0 && retried != id);
        CHECK(fixture.activity.requestCancel(retried));
        results = fixture.waitForResults();
        CHECK(results.size() == 1 && results[0].cancelled);
        return true;
    }

    bool cancelsQueuedRequests() {
        Fixture fixture;
        const AssetCatalogRecord first = fixture.add("first.hdr", true);
        const AssetCatalogRecord second = fixture.add("second.hdr", true);
        CHECK(fixture.service.request(first));
        CHECK(fixture.service.request(second));
        // `second` is queued behind `first` or already preparing; either way
        // it ends cancelled, and so does `first`.
        CHECK(fixture.service.cancel(second.guid));
        CHECK(fixture.service.cancel(first.guid));
        const std::vector<PreparedCatalogEnvironment> results = fixture.waitForResults(2);
        CHECK(results.size() == 2);
        CHECK(results[0].cancelled && results[1].cancelled);
        CHECK(!fixture.service.pending(first.guid));
        CHECK(!fixture.service.pending(second.guid));
        CHECK(!fixture.service.request(first));
        CHECK(!fixture.service.request(second));
        CHECK(!fixture.service.cancel(createAssetGuidV7()));
        return true;
    }

    // One DDC cook shared by two requests stops only when both have stopped.
    bool sharedCookStopsWhenEveryRequesterStopped() {
        TemporaryDirectory temporary;
        LocalDerivedDataCache cache(temporary.path / "ddc", *testTasks);
        struct Probe {
            std::atomic<bool> started{ false };
            std::atomic<bool> release{ false };
            std::atomic<bool> stopSeen{ false };
        };
        const auto builder = [](Probe& probe) {
            return [&probe](std::stop_token token) -> CookedArtifactBlob {
                probe.started = true;
                while (!probe.release.load() && !token.stop_requested()) {
                    std::this_thread::sleep_for(1ms);
                }
                probe.stopSeen = token.stop_requested();
                // Not a stop: the cook ran to its (failing) end.
                throw std::runtime_error("test builder finished");
            };
        };
        const auto waitFor = [](const std::atomic<bool>& flag) {
            const auto deadline = std::chrono::steady_clock::now() + 30s;
            while (!flag.load() && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(1ms);
            }
            return flag.load();
        };

        {
            // One of two requesters cancels: the cook keeps running.
            Probe probe;
            std::stop_source first;
            std::stop_source second;
            std::atomic<int> completions{ 0 };
            const std::string key(64, 'a');
            const auto firstResult = cache.request(key, first.get_token(), builder(probe),
                [&](const DdcRequestResult&) { ++completions; });
            const auto secondResult = cache.request(key, second.get_token(),
                builder(probe), [&](const DdcRequestResult&) { ++completions; });
            CHECK(waitFor(probe.started));
            first.request_stop();
            std::this_thread::sleep_for(100ms);
            CHECK(firstResult.wait_for(0ms) != std::future_status::ready);
            probe.release = true;
            CHECK(firstResult.get().status == DdcRequestStatus::Failed);
            CHECK(secondResult.get().status == DdcRequestStatus::Failed);
            CHECK(!probe.stopSeen.load());
            CHECK(completions.load() == 2);
        }
        {
            // Both cancel: the cook stops.
            Probe probe;
            std::stop_source first;
            std::stop_source second;
            const std::string key(64, 'b');
            const auto firstResult = cache.request(key, first.get_token(), builder(probe));
            const auto secondResult = cache.request(key, second.get_token(),
                builder(probe));
            CHECK(waitFor(probe.started));
            first.request_stop();
            second.request_stop();
            CHECK(firstResult.get().status == DdcRequestStatus::Cancelled);
            CHECK(secondResult.get().status == DdcRequestStatus::Cancelled);
            CHECK(probe.stopSeen.load());
        }
        {
            // A requester that can never stop keeps the cook alive.
            Probe probe;
            std::stop_source first;
            const std::string key(64, 'c');
            const auto firstResult = cache.request(key, first.get_token(), builder(probe));
            const auto secondResult = cache.request(key, std::stop_token{},
                builder(probe));
            CHECK(waitFor(probe.started));
            first.request_stop();
            std::this_thread::sleep_for(50ms);
            probe.release = true;
            CHECK(secondResult.get().status == DdcRequestStatus::Failed);
            CHECK(!probe.stopSeen.load());
        }
        {
            // A single requester that already stopped never builds.
            Probe probe;
            std::stop_source only;
            only.request_stop();
            const std::string key(64, 'd');
            const auto result = cache.request(key, only.get_token(), builder(probe));
            CHECK(result.get().status == DdcRequestStatus::Cancelled);
            CHECK(!probe.started.load());
        }
        return true;
    }

    // The batched task-system loop and the serial loop compute the same bytes.
    bool batchedConvolutionMatchesSerial() {
        EnvironmentFloatImage source;
        source.width = 64;
        source.height = 32;
        source.pixels.resize(static_cast<size_t>(source.width) * source.height);
        for (uint32_t y = 0; y < source.height; ++y) {
            for (uint32_t x = 0; x < source.width; ++x) {
                const float sun = x == 20 && y == 8 ? 400.0f : 0.0f;
                source.pixels[static_cast<size_t>(y) * source.width + x] = glm::vec4(
                    0.1f + 0.01f * static_cast<float>(x) + sun,
                    0.2f + 0.02f * static_cast<float>(y) + sun,
                    0.3f + 0.25f * std::sin(0.3f * static_cast<float>(x + y)) + sun,
                    1.0f);
            }
        }
        const EnvironmentConvolutionSettings settings{
            .radianceSize = 64,
            .irradianceSize = 32,
            .prefilteredSize = 64,
            .brdfLutSize = 32,
            .prefilteredSamples = 32,
            .brdfSamples = 32,
        };
        // A thread the task system does not run: the serial loop.
        ConvolvedEnvironment serial;
        std::thread([&] {
            serial = convolveEnvironmentReference(source, settings);
        }).join();
        // The main thread is a task-system thread: the batched loop.
        CHECK(Tasks::TaskSystem::forCurrentThread() == testTasks);
        const ConvolvedEnvironment batched =
            convolveEnvironmentReference(source, settings);

        const auto sameCube = [](const EnvironmentFloatCube& a,
            const EnvironmentFloatCube& b) {
            if (a.baseSize != b.baseSize || a.mips.size() != b.mips.size()) return false;
            for (size_t mip = 0; mip < a.mips.size(); ++mip) {
                if (a.mips[mip].size() != b.mips[mip].size() ||
                    std::memcmp(a.mips[mip].data(), b.mips[mip].data(),
                        a.mips[mip].size() * sizeof(a.mips[mip][0])) != 0) {
                    return false;
                }
            }
            return true;
        };
        CHECK(sameCube(serial.radiance, batched.radiance));
        CHECK(sameCube(serial.irradiance, batched.irradiance));
        CHECK(sameCube(serial.prefilteredSpecular, batched.prefilteredSpecular));
        CHECK(serial.brdfLutSize == batched.brdfLutSize);
        CHECK(serial.brdfLut.size() == batched.brdfLut.size());
        CHECK(std::memcmp(serial.brdfLut.data(), batched.brdfLut.data(),
            serial.brdfLut.size() * sizeof(serial.brdfLut[0])) == 0);
        return true;
    }

} // namespace

int main() {
    Iridium::Tasks::TaskSystem tasks(Iridium::Tasks::TaskSystemConfig{
        .workerThreadCount = 6, .reservedFrameWorkers = 2 });
    testTasks = &tasks;
    struct Test {
        const char* name;
        bool (*function)();
    };
    const std::vector<Test> tests{
        { "cancel a running cook; it stays cancelled",
            cancelsRunningCookAndStaysCancelled },
        { "retry lifts a cancellation", retryLiftsCancellation },
        { "cancel queued requests", cancelsQueuedRequests },
        { "a shared DDC cook stops when every requester stopped",
            sharedCookStopsWhenEveryRequesterStopped },
        { "batched convolution matches the serial bytes",
            batchedConvolutionMatchesSerial },
    };
    size_t failures = 0;
    for (const Test& test : tests) {
        try {
            const bool passed = test.function();
            std::cout << (passed ? "[PASS] " : "[FAIL] ") << test.name << '\n';
            if (!passed) ++failures;
        }
        catch (const std::exception& exception) {
            std::cerr << "[FAIL] " << test.name << ": " << exception.what() << '\n';
            ++failures;
        }
    }
    return failures == 0 ? 0 : 1;
}
