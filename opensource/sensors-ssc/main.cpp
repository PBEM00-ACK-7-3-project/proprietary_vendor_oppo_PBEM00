// SPDX-License-Identifier: Apache-2.0
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <log/log.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <thread>

#include "Registry.h"
#include "Sensors.h"

int main(int argc, char** argv) {
    using pbem00::sensors::Sensors;
    const bool preflight = argc == 2 && std::string_view(argv[1]) == "--preflight";
    if (argc != 1 && !preflight) {
        std::fprintf(stderr, "Usage: %s [--preflight]\n", argv[0]);
        return EXIT_FAILURE;
    }

    // init starts the HAL as soon as the Registry process exists. The first
    // boot snapshot and DSP discovery may still be in flight. Bound retries
    // here, before any FMQ or Binder thread; never publish a partial list.
    namespace ssc = pbem00::sensors::ssc;
    namespace registry = pbem00::sensors::registry;
    const auto start = ssc::nowMs();
    ssc::Endpoint ep;
    int rc;
    do {
        rc = ssc::locate(ep, 3000) ? EXIT_FAILURE : registry::check(ep, registry::Scope::All, preflight);
        if (preflight || !rc || ssc::nowMs() - start >= 5000 ||
            (rc != registry::Empty && rc != registry::AttributeTimeout && rc != registry::Unavailable))
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    } while (true);
    const auto checked = ssc::nowMs();
    if (preflight) std::printf("preflight: registry_rc=%d elapsed_ms=%lld\n", rc, (long long)(checked - start));
    if (rc) {
        ALOGE("PBEM00 Registry not ready (rc=%d); not registering ISensors/default", rc);
        return rc;
    }
    auto service = ndk::SharedRefBase::make<Sensors>();
    if (!service->readyForFramework()) {
        ALOGE("Incomplete PBEM00 sensor discovery; not registering ISensors/default");
        if (preflight) std::fputs("preflight: incomplete sensor list\n", stderr);
        return EXIT_FAILURE;
    }
    if (preflight) {
        std::printf("preflight: all 13 required types present, discovery_ms=%lld; not registering\n",
                    (long long)(ssc::nowMs() - checked));
        return EXIT_SUCCESS;
    }
    if (!ABinderProcess_setThreadPoolMaxThreadCount(2)) {
        ALOGE("Failed to configure the Sensors Binder thread pool");
        return EXIT_FAILURE;
    }
    ABinderProcess_startThreadPool();
    const std::string name = std::string(Sensors::descriptor) + "/default";
    const auto status = AServiceManager_addService(service->asBinder().get(), name.c_str());
    if (status != STATUS_OK) {
        ALOGE("Failed to register %s: %d", name.c_str(), status);
        return EXIT_FAILURE;
    }
    ALOGI("PBEM00 registered %s V%d; Registry and discovery ready after %lld ms",
          name.c_str(), Sensors::version, (long long)(ssc::nowMs() - start));
    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
