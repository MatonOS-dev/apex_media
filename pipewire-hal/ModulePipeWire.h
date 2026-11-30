#pragma once

#include <map>
#include <mutex>
#include <set>
#include <string>

#include <pipewire/extensions/metadata.h>
#include <pipewire/pipewire.h>
#include <spa/utils/hook.h>

#include "core-impl/Module.h"

namespace aidl::android::hardware::audio::core {

class ModulePipeWire final : public Module {
  public:
    explicit ModulePipeWire(std::unique_ptr<Configuration>&& config);
    ~ModulePipeWire() override;

  protected:
    ndk::ScopedAStatus createInputStream(
            StreamContext&& context,
            const ::aidl::android::hardware::audio::common::SinkMetadata& sinkMetadata,
            const std::vector<::aidl::android::media::audio::common::MicrophoneInfo>& microphones,
            std::shared_ptr<StreamIn>* result) override;
    ndk::ScopedAStatus createOutputStream(
            StreamContext&& context,
            const ::aidl::android::hardware::audio::common::SourceMetadata& sourceMetadata,
            const std::optional<::aidl::android::media::audio::common::AudioOffloadInfo>&
                    offloadInfo,
            std::shared_ptr<StreamOut>* result) override;
    std::unique_ptr<Configuration> initializeConfig() override;
    ndk::ScopedAStatus populateConnectedDevicePort(
            ::aidl::android::media::audio::common::AudioPort* audioPort,
            int32_t nextPortId) override;

  private:
    struct DeviceNode {
        uint32_t nodeId;
        std::string identity;
        std::string name;
        std::string portName;
        bool input;
    };
    static void onRegistryGlobal(void* userData, uint32_t id, uint32_t permissions,
                                 const char* type, uint32_t version, const spa_dict* props);
    static void onRegistryGlobalRemove(void* userData, uint32_t id);
    static void onCoreError(void* userData, uint32_t id, int seq, int result,
                            const char* message);
    static void onRetryTimer(void* userData, uint64_t expirations);
    // A network speaker sink (AirPlay/Snapcast) waits here until the loader in
    // the PipeWire daemon flags it usable, so apps never see a dead speaker.
    struct NetworkNode {
        std::string nodeName;
        std::string name;
    };
    static int onMetadataProperty(void* userData, uint32_t subject, const char* key,
                                  const char* type, const char* value);
    void handleNode(uint32_t id, const spa_dict* props);
    bool publishNode(uint32_t id, const std::string& nodeName, const std::string& name,
                     bool input);
    void removeNode(uint32_t id);
    void setUsable(const std::string& nodeName, bool usable);
    void bindSpeakerMetadata(uint32_t id);
    void dropSpeakerMetadata();
    void scheduleRetry();
    bool connectDiscovery();
    void dropDiscoveryNodes();

    pw_thread_loop* mDiscoveryLoop = nullptr;
    pw_context* mDiscoveryContext = nullptr;
    pw_core* mDiscoveryCore = nullptr;
    pw_registry* mRegistry = nullptr;
    spa_source* mRetryTimer = nullptr;
    spa_hook mCoreListener{};
    spa_hook mRegistryListener{};
    bool mDiscoveryStarted = false;
    bool mCoreListenerInstalled = false;
    bool mRegistryListenerInstalled = false;
    bool mDiscoveryConnected = false;
    std::mutex mDeviceMutex;
    std::map<uint32_t, DeviceNode> mNodes;
    // Discovery-loop thread only.
    pw_metadata* mSpeakerMetadata = nullptr;
    uint32_t mSpeakerMetadataId = SPA_ID_INVALID;
    spa_hook mSpeakerMetadataListener{};
    std::map<uint32_t, NetworkNode> mNetworkNodes;
    std::set<std::string> mUsable;
};

}  // namespace aidl::android::hardware::audio::core
