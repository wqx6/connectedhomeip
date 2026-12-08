/*
 * Copyright (c) 2026 Project CHIP Authors
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <array>

#include <app/clusters/thread-network-diagnostics-server/ThreadNetworkDiagnosticsProvider.h>
#include <platform/ThreadBorderRouterDriver.h>

#include <esp_openthread_ncp_host.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

class NcpThreadBorderRouter final : public chip::DeviceLayer::ThreadBorderRouterDriver,
                                    public chip::app::Clusters::ThreadNetworkDiagnostics::ThreadNetworkDiagnosticsProvider
{
public:
    esp_err_t Start(esp_netif_t * wifi);
    void Restore(bool commissioned);

    void OnStartup(Listener & listener) override;
    void OnShutdown(Listener & listener) override;
    uint16_t GetThreadVersion() override { return mIdentity.thread_version; }
    CHIP_ERROR GetDataset(chip::Thread::OperationalDataset & dataset, DatasetType type) override;
    CHIP_ERROR SetActiveDataset(chip::Thread::OperationalDatasetView dataset, CompletionCallback::Owned onComplete) override;
    CHIP_ERROR ClearActiveDataset(CompletionCallback::Owned onComplete) override;
    bool SupportsSetPendingDataset() override { return true; }
    CHIP_ERROR SetPendingDataset(chip::Thread::OperationalDatasetView dataset, CompletionCallback::Owned onComplete) override;

    CHIP_ERROR ReadAttribute(chip::AttributeId attribute, chip::app::AttributeValueEncoder & encoder) override;
    void ResetCounts() override {}

private:
    enum class Operation : uint8_t
    {
        kActivate,
        kClear,
        kPending,
        kResume,
    };

    struct Request
    {
        Operation operation;
        uint32_t id;
        otOperationalDatasetTlvs dataset;
    };

    struct Dataset
    {
        esp_err_t error = ESP_ERR_INVALID_STATE;
        otOperationalDatasetTlvs tlvs{};
        bool Changed(const Dataset & other) const;
    };

    struct Snapshot
    {
        Dataset active;
        Dataset pending;
        esp_err_t stateError = ESP_ERR_INVALID_STATE;
        esp_openthread_ncp_state_t state{};
        esp_err_t diagnosticsError = ESP_ERR_INVALID_STATE;
        esp_openthread_ncp_diagnostics_t diagnostics{};
        esp_err_t neighborsError = ESP_ERR_INVALID_STATE;
        size_t neighborsCount    = 0;
        std::array<otNeighborInfo, 64> neighbors;
        esp_err_t routersError = ESP_ERR_INVALID_STATE;
        size_t routersCount    = 0;
        std::array<otRouterInfo, 63> routers;
    };

    void Submit(Operation operation, chip::ByteSpan dataset);
    void Worker();
    esp_err_t Execute(const Request & request);
    void ReadState();
    void ReadDiagnostics();
    void Publish(uint32_t completed, CHIP_ERROR error);
    CHIP_ERROR ReadDatasetAttribute(chip::AttributeId attribute, chip::app::AttributeValueEncoder & encoder);

    esp_openthread_ncp_identity_t mIdentity{};
    Listener * mListener = nullptr;
    chip::Callback::TypedCallbackDeque<OnComplete> mCompletion;
    uint32_t mRequestId  = 0;
    bool mRequestPending = false;
    esp_netif_t * mWifi  = nullptr;
    QueueHandle_t mQueue = nullptr;
    StaticQueue_t mQueueControl;
    alignas(Request) uint8_t mQueueStorage[sizeof(Request)];
    Snapshot mVisible{};
    Snapshot mPoll{};
};
